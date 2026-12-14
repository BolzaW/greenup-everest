// SPDX-License-Identifier: Apache-2.0

#include "AtmegaFm6Simulator.hpp"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <pty.h>
#include <termios.h>
#include <unistd.h>

namespace greenup::test {

AtmegaFm6Simulator::AtmegaFm6Simulator(SimulatorConfig config)
    : config_(std::move(config)),
      in_bootloader_(config_.start_in_bootloader),
      fm_(config_.fm),
      fm_eeprom_(config_.fm),
      bt_enabled_(config_.bt_enabled),
      ccel_(config_.ccel),
      modbus_ema_(config_.modbus_ema),
      modbus_dlma_(config_.modbus_dlma),
      rfid_enabled_(config_.rfid_enabled),
      rfid_usage_mode_(config_.rfid_usage_mode),
      t2c_enabled_(config_.t2c_enabled),
      dom_enabled_(config_.dom_enabled),
      ocppcto_ms_(config_.ocppcto_ms),
      state_(config_.initial_state),
      error_code_(config_.initial_error_code),
      cp_voltage_(config_.initial_cp_voltage),
      pp_ampacity_(config_.initial_pp_ampacity),
      dom_present_(config_.initial_dom_present) {}

AtmegaFm6Simulator::~AtmegaFm6Simulator() {
    stop();
}

bool AtmegaFm6Simulator::start() {
    if (running_.exchange(true)) {
        return true;
    }

    char slave_name[256] = {};
    if (::openpty(&master_fd_, &slave_fd_, slave_name, nullptr, nullptr) != 0) {
        running_.store(false);
        return false;
    }

    struct termios tty {};
    if (::tcgetattr(master_fd_, &tty) == 0) {
        ::cfmakeraw(&tty);
        ::tcsetattr(master_fd_, TCSANOW, &tty);
    }
    if (::tcgetattr(slave_fd_, &tty) == 0) {
        ::cfmakeraw(&tty);
        ::tcsetattr(slave_fd_, TCSANOW, &tty);
    }

    const int flags = ::fcntl(master_fd_, F_GETFL, 0);
    if (flags >= 0) {
        ::fcntl(master_fd_, F_SETFL, flags | O_NONBLOCK);
    }

    slave_path_ = slave_name;
    thread_ = std::thread(&AtmegaFm6Simulator::run_loop, this);
    return true;
}

void AtmegaFm6Simulator::stop() {
    if (!running_.exchange(false)) {
        return;
    }
    if (thread_.joinable()) {
        thread_.join();
    }
    if (master_fd_ >= 0) {
        ::close(master_fd_);
        master_fd_ = -1;
    }
    if (slave_fd_ >= 0) {
        ::close(slave_fd_);
        slave_fd_ = -1;
    }
}

void AtmegaFm6Simulator::write_raw_bytes(const uint8_t* data, size_t len) {
    if (master_fd_ < 0 || data == nullptr || len == 0) {
        return;
    }
    size_t sent = 0;
    while (sent < len) {
        const ssize_t n = ::write(master_fd_, data + sent, len - sent);
        if (n > 0) {
            sent += static_cast<size_t>(n);
        } else if (n < 0 && errno == EINTR) {
            continue;
        } else {
            break;
        }
    }
}

void AtmegaFm6Simulator::write_line_locked(const std::string& line) {
    const std::string framed = line + "\r\n";
    write_raw_bytes(reinterpret_cast<const uint8_t*>(framed.data()), framed.size());
}

void AtmegaFm6Simulator::send_unsolicited_line(const std::string& line) {
    std::lock_guard<std::mutex> lock(state_mutex_);
    write_line_locked(line);
}

void AtmegaFm6Simulator::simulate_t2s_plug_in(int pp_ampacity) {
    std::lock_guard<std::mutex> lock(state_mutex_);
    cp_voltage_ = 9;
    pp_ampacity_ = pp_ampacity;
    if (fm_ == 6 && rfid_enabled_ && rfid_usage_mode_ && !badge_accepted_) {
        // Anti-sequestration: stay in State:A, cable NOT locked, emit OCPPStatus:Preparing-T2S
        state_ = ChargerState::A;
        cable_locked_ = false;
        write_line_locked("OCPPStatus:Preparing-T2S");
    } else {
        cable_locked_ = true;
        state_ = ChargerState::B;
        write_line_locked("CCCa:" + std::to_string(pp_ampacity_));
        write_line_locked("CCS:" + std::to_string(config_.ccs));
        write_line_locked("SBF:1");
        write_line_locked("Start");
        write_line_locked("State:B");
    }
}

void AtmegaFm6Simulator::simulate_dom_plug_in() {
    std::lock_guard<std::mutex> lock(state_mutex_);
    dom_present_ = true;
    if (fm_ == 6 && rfid_enabled_ && rfid_usage_mode_ && !badge_accepted_) {
        state_ = ChargerState::A;
        write_line_locked("OCPPStatus:Preparing-DOM");
    } else if (dom_enabled_) {
        state_ = ChargerState::F;
        write_line_locked("SBF:1");
        write_line_locked("Start");
        write_line_locked("State:F");
    }
}

void AtmegaFm6Simulator::simulate_ev_suspend() {
    std::lock_guard<std::mutex> lock(state_mutex_);
    state_ = ChargerState::I;
    cp_voltage_ = 9;
    write_line_locked("State:I");
}

void AtmegaFm6Simulator::simulate_fault(ChargerState fault_state, int error_code) {
    std::lock_guard<std::mutex> lock(state_mutex_);
    state_ = fault_state;
    error_code_ = error_code;
    char buf[16];
    std::snprintf(buf, sizeof(buf), "E:%04d", error_code);
    write_line_locked(buf);
    write_line_locked("State:" + std::string(state_to_string(fault_state)));
}

void AtmegaFm6Simulator::simulate_reboot() {
    std::lock_guard<std::mutex> lock(state_mutex_);
    state_ = ChargerState::X;
    write_line_locked("State:X");
    state_ = ChargerState::A;
    cau_ = false;
    cable_locked_ = false;
    badge_accepted_ = false;
    write_line_locked("RaspberryPi?");
}

void AtmegaFm6Simulator::emit_telemetry_burst() {
    std::lock_guard<std::mutex> lock(state_mutex_);
    write_line_locked("CCI:15.80;0.00;0.00");
    if (modbus_ema_) {
        write_line_locked("Ener:12345.6;0.0;120.0;0.0");
        write_line_locked("Volt:231.5");
        write_line_locked("Freq:50.01");
        write_line_locked("MP:3650.0;45.0;3650.3");
        if (modbus_dlma_) {
            write_line_locked("DLMCI:24.5;12.0;10.2");
        }
    }
}

std::vector<std::string> AtmegaFm6Simulator::received_commands() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return rx_commands_;
}

int AtmegaFm6Simulator::eeprom_write_count() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return eeprom_writes_;
}

bool AtmegaFm6Simulator::cable_locked() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return cable_locked_;
}

bool AtmegaFm6Simulator::in_bootloader() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return in_bootloader_;
}

ChargerState AtmegaFm6Simulator::current_state() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return state_;
}

int AtmegaFm6Simulator::current_setpoint_A() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return cc_amps_;
}

bool AtmegaFm6Simulator::charge_authorized() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return cau_;
}

int AtmegaFm6Simulator::fm_eeprom() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return fm_eeprom_;
}

int AtmegaFm6Simulator::ccel_value() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return ccel_;
}

bool AtmegaFm6Simulator::badge_read() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return badge_read_;
}

bool AtmegaFm6Simulator::badge_anim() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return badge_anim_;
}

void AtmegaFm6Simulator::run_loop() {
    std::string line_buf;
    std::vector<uint8_t> raw_buf;

    while (running_.load()) {
        struct pollfd pfd {};
        pfd.fd = master_fd_;
        pfd.events = POLLIN;

        const int pr = ::poll(&pfd, 1, 20);
        if (pr <= 0) {
            continue;
        }
        if (!(pfd.revents & POLLIN)) {
            continue;
        }

        uint8_t chunk[128];
        const ssize_t n = ::read(master_fd_, chunk, sizeof(chunk));
        if (n <= 0) {
            continue;
        }

        bool boot_mode = false;
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            boot_mode = in_bootloader_;
        }

        if (boot_mode) {
            raw_buf.insert(raw_buf.end(), chunk, chunk + n);
            // Check if exact 7-byte bootloader exit sequence was received
            bool matched = false;
            if (raw_buf.size() >= kBootloaderExitSequence.size()) {
                for (size_t i = 0; i + kBootloaderExitSequence.size() <= raw_buf.size(); ++i) {
                    if (std::memcmp(raw_buf.data() + i,
                                    kBootloaderExitSequence.data(),
                                    kBootloaderExitSequence.size()) == 0) {
                        matched = true;
                        break;
                    }
                }
            }
            if (matched) {
                std::lock_guard<std::mutex> lock(state_mutex_);
                in_bootloader_ = false;
                raw_buf.clear();
                line_buf.clear();
            } else {
                // Emit 0x1B ESC byte as ATmega bootloader does when poked
                const uint8_t esc = kBootloaderEscByte;
                write_raw_bytes(&esc, 1);
            }
            continue;
        }

        for (ssize_t i = 0; i < n; ++i) {
            const char c = static_cast<char>(chunk[i]);
            if (c == '\r' || c == '\n') {
                if (!line_buf.empty()) {
                    handle_command(line_buf);
                    line_buf.clear();
                }
            } else {
                line_buf.push_back(c);
            }
        }
    }
}

void AtmegaFm6Simulator::handle_command(const std::string& cmd_line) {
    std::lock_guard<std::mutex> lock(state_mutex_);
    rx_commands_.push_back(cmd_line);

    if (cmd_line == "RaspberryPiModeOK") {
        write_line_locked("DIP1:0");
        write_line_locked("DIP2:0");
        write_line_locked("DIP3:1");
        write_line_locked("DIP4:1");
        write_line_locked("Initialized:OK");
        return;
    }
    if (cmd_line == "SoftwareVersion?") {
        write_line_locked("SoftwareVersion:" + config_.software_version);
        return;
    }
    if (cmd_line == "HardwareVersion?") {
        write_line_locked("HardwareVersion:" + config_.hardware_version);
        return;
    }
    if (cmd_line == "Reference?") {
        write_line_locked("Reference:" + config_.reference);
        return;
    }
    if (cmd_line == "SerialNumber?") {
        write_line_locked("SerialNumber:" + config_.serial_number);
        return;
    }
    if (cmd_line == "Side?") {
        write_line_locked("Side:" + std::to_string(config_.side));
        return;
    }
    if (cmd_line == "CCS?") {
        write_line_locked("CCS:" + std::to_string(config_.ccs));
        return;
    }
    if (cmd_line == "CCEl?") {
        write_line_locked("CCEl:" + std::to_string(ccel_));
        return;
    }
    if (cmd_line.rfind("CCEl:", 0) == 0) {
        ccel_ = std::atoi(cmd_line.c_str() + 5);
        ++eeprom_writes_;
        write_line_locked("CCEl:" + std::to_string(ccel_));
        return;
    }
    if (cmd_line == "ModbusEMA?") {
        write_line_locked(modbus_ema_ ? "ModbusEMA:1" : "ModbusEMA:0");
        return;
    }
    if (cmd_line == "ModbusEMA:0" || cmd_line == "ModbusEMA:1") {
        modbus_ema_ = (cmd_line.back() == '1');
        ++eeprom_writes_;
        write_line_locked(modbus_ema_ ? "ModbusEMA:1" : "ModbusEMA:0");
        return;
    }
    if (cmd_line == "ModbusDLMA?") {
        write_line_locked(modbus_dlma_ ? "ModbusDLMA:1" : "ModbusDLMA:0");
        return;
    }
    if (cmd_line == "ModbusDLMA:0" || cmd_line == "ModbusDLMA:1") {
        modbus_dlma_ = (cmd_line.back() == '1');
        ++eeprom_writes_;
        write_line_locked(modbus_dlma_ ? "ModbusDLMA:1" : "ModbusDLMA:0");
        return;
    }
    if (cmd_line == "FM?") {
        write_line_locked("FM:" + std::to_string(fm_));
        return;
    }
    if (cmd_line.rfind("FM:", 0) == 0) {
        fm_ = std::atoi(cmd_line.c_str() + 3);
        fm_eeprom_ = fm_;
        ++eeprom_writes_;
        if (fm_ == 6) {
            cau_ = false;
            bt_enabled_ = false;
            modbus_dlma_ = false;
        }
        write_line_locked("FM:" + std::to_string(fm_));
        return;
    }
    if (cmd_line == "BT?") {
        write_line_locked(bt_enabled_ ? "BT:1" : "BT:0");
        return;
    }
    if (cmd_line == "BTNOK") {
        // Real ATmega BTNOK calls factoryResetEEPROM(): wipes EEAddrOpMode to 0xFF and resets CCEl to CCS!
        bt_enabled_ = false;
        fm_eeprom_ = 0xFF;
        ccel_ = config_.ccs;
        ++eeprom_writes_;
        write_line_locked("BT:0");
        return;
    }
    if (cmd_line.rfind("OCPPCTO:", 0) == 0) {
        ocppcto_ms_ = std::atoi(cmd_line.c_str() + 8);
        write_line_locked("OCPPCTO:" + std::to_string(ocppcto_ms_));
        return;
    }
    if (cmd_line == "RFIDEOK") {
        rfid_enabled_ = true;
        write_line_locked("RFIDE:1");
        return;
    }
    if (cmd_line == "RFIDUMOK") {
        rfid_usage_mode_ = true;
        write_line_locked("RFIDUM:1");
        return;
    }
    if (cmd_line == "T2COK") {
        t2c_enabled_ = true;
        write_line_locked("T2C:1");
        return;
    }
    if (cmd_line == "T2CNOK") {
        t2c_enabled_ = false;
        write_line_locked("T2C:0");
        return;
    }
    if (cmd_line == "2PCOK") {
        dom_enabled_ = true;
        write_line_locked("2PC:1");
        return;
    }
    if (cmd_line == "2PCNOK") {
        dom_enabled_ = false;
        write_line_locked("2PC:0");
        return;
    }
    if (cmd_line == "E?") {
        char buf[16];
        std::snprintf(buf, sizeof(buf), "E:%04d", error_code_);
        write_line_locked(buf);
        return;
    }
    if (cmd_line == "State?") {
        write_line_locked("State:" + std::string(state_to_string(state_)));
        return;
    }
    if (cmd_line == "PP?") {
        write_line_locked("PP:" + std::to_string(pp_ampacity_));
        return;
    }
    if (cmd_line == "CP?") {
        write_line_locked("CP:" + std::to_string(cp_voltage_));
        return;
    }
    if (cmd_line == "DOM?") {
        write_line_locked(dom_present_ ? "DOM:1" : "DOM:0");
        return;
    }
    if (cmd_line == "ping") {
        write_line_locked("pong");
        return;
    }
    if (cmd_line.rfind("CC:", 0) == 0) {
        cc_amps_ = std::atoi(cmd_line.c_str() + 3);
        char buf[16];
        std::snprintf(buf, sizeof(buf), "CC:%02d", cc_amps_);
        write_line_locked(buf);
        return;
    }
    if (cmd_line == "CAUOK") {
        cau_ = true;
        write_line_locked("CAU:1");
        if (state_ == ChargerState::B) {
            state_ = ChargerState::C;
            write_line_locked("State:C");
            if (config_.auto_transition_to_charging) {
                cp_voltage_ = 6;
                state_ = ChargerState::E;
                write_line_locked("State:E");
            }
        } else if (state_ == ChargerState::F && dom_enabled_) {
            state_ = ChargerState::G;
            write_line_locked("State:G");
        }
        return;
    }
    if (cmd_line == "CAUNOK") {
        cau_ = false;
        write_line_locked("CAU:0");
        if (state_ == ChargerState::D || state_ == ChargerState::E) {
            state_ = ChargerState::W;
            write_line_locked("State:W");
            state_ = ChargerState::B;
            write_line_locked("State:B");
        } else if (state_ == ChargerState::C) {
            state_ = ChargerState::B;
            write_line_locked("State:B");
        } else if (state_ == ChargerState::I) {
            state_ = ChargerState::J;
            write_line_locked("State:J");
        } else if (state_ == ChargerState::G || state_ == ChargerState::H) {
            state_ = ChargerState::F;
            write_line_locked("State:F");
        }
        return;
    }
    if (cmd_line.rfind("RFIDIdLP:", 0) == 0) {
        if (state_ == ChargerState::A && !badge_read_) {
            badge_read_ = true;
            badge_anim_ = true;
        }
        write_line_locked(cmd_line);
        return;
    }
    if (cmd_line == "RFIDA:1") {
        badge_accepted_ = true;
        write_line_locked("RFIDA:1");
        return;
    }
    if (cmd_line.rfind("RFIDId:", 0) == 0) {
        if (badge_accepted_ && state_ == ChargerState::A && (cp_voltage_ == 9 || cp_voltage_ == 6)) {
            cable_locked_ = true;
            state_ = ChargerState::B;
            write_line_locked("CCCa:" + std::to_string(pp_ampacity_ > 0 ? pp_ampacity_ : 32));
            write_line_locked("CCS:" + std::to_string(config_.ccs));
            write_line_locked("SBF:1");
            write_line_locked("Start");
            write_line_locked("State:B");
        } else if (badge_accepted_ && state_ == ChargerState::A && dom_present_ && dom_enabled_) {
            state_ = ChargerState::F;
            write_line_locked("SBF:1");
            write_line_locked("Start");
            write_line_locked("State:F");
        }
        return;
    }
    if (cmd_line == "RFIDA:3") {
        // Real FM:6 + RFIDE:1 charge_stop_t2s_finish() / charge_stop_dom_contactor() behavior
        badge_read_ = false;
        badge_anim_ = false;
        badge_accepted_ = false;
        cau_ = false;
        cable_locked_ = false;
        write_line_locked("RFIDAF:2");
        state_ = ChargerState::A;
        write_line_locked("State:A");
        write_line_locked("OCPPStatus:Available");
        return;
    }
    if (cmd_line == "Unlock") {
        cau_ = false;
        badge_accepted_ = false;
        cable_locked_ = false;
        write_line_locked("Unlock");
        write_line_locked("RFIDAF:3");
        state_ = ChargerState::A;
        write_line_locked("State:A");
        return;
    }
    if (cmd_line == "Reset") {
        state_ = ChargerState::X;
        write_line_locked("State:X");
        state_ = ChargerState::A;
        cau_ = false;
        cable_locked_ = false;
        badge_accepted_ = false;
        write_line_locked("RaspberryPi?");
        return;
    }
}

}  // namespace greenup::test
