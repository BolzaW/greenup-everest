// SPDX-License-Identifier: Apache-2.0

#include "Fm6BoardEngine.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace greenup::sim {

namespace {

std::string format_error_code(int code) {
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%04d", std::clamp(code, 0, 9999));
    return std::string(buf);
}

std::string format_two_digits(int value) {
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%02d", std::clamp(value, 0, 99));
    return std::string(buf);
}

std::string format_float2(double value) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.2f", value);
    return std::string(buf);
}

bool is_t2s_active_charge(ChargerState st) {
    return st == ChargerState::D || st == ChargerState::E;
}

bool is_dom_active_charge(ChargerState st) {
    return st == ChargerState::G || st == ChargerState::H;
}

bool is_cc_immediate_recompute_state(ChargerState st) {
    return st == ChargerState::C || st == ChargerState::D || st == ChargerState::E || st == ChargerState::I;
}

/// Parses the two characters preceding CR (single-digit inputs yield 0 on stock firmware).
int parse_last_two_digits(const std::string& arg) {
    if (arg.size() < 2) {
        return 0;
    }
    return std::atoi(arg.substr(arg.size() - 2, 2).c_str());
}

} // namespace

Fm6BoardEngine::Fm6BoardEngine(BoardConfig config) :
    config_(std::move(config)),
    in_bootloader_(config_.start_in_bootloader),
    fm_eeprom_(config_.initial_fm),
    ccel_(config_.ccel),
    bt_enabled_(config_.bt_enabled),
    modbus_ema_(config_.modbus_ema),
    modbus_dlma_(config_.modbus_dlma),
    modbus_baud_index_(std::clamp(config_.modbus_baud_index, 0, 8)),
    modbus_parity_(std::clamp(config_.modbus_parity, 0, 2)),
    fm_(config_.initial_fm),
    ocppcto_ms_(config_.ocppcto_ms),
    t2c_enabled_(config_.t2c_enabled),
    dom_enabled_(config_.dom_enabled),
    ccs_(std::clamp(config_.ccs, 16, 32)),
    cp_voltage_(config_.initial_cp_voltage),
    pp_ampacity_(config_.initial_pp_ampacity),
    dom_present_(config_.initial_dom_present),
    error_code_(config_.initial_error_code),
    car_limit_a_(config_.car_limit_a) {
    topo_ = decode_product_reference(config_.reference);
    if (topo_.valid) {
        ccs_ = std::clamp(config_.ccs, 16, topo_.max_rated_A);
    }
    const auto now = std::chrono::steady_clock::now();
    last_physics_ts_ = now;
    last_1s_ts_ = now;
    reset_ram_from_eeprom_locked(/*emit_prompt=*/false);
}

void Fm6BoardEngine::set_callbacks(TxLineCallback on_tx_line, TxRawCallback on_tx_raw) {
    std::lock_guard<std::mutex> lock(mutex_);
    on_tx_line_ = std::move(on_tx_line);
    on_tx_raw_ = std::move(on_tx_raw);
}

void Fm6BoardEngine::reset_ram_from_eeprom_locked(bool emit_prompt) {
    // Catalog reference defaults matching Legrand Green'up Premium models
    fm_ = (fm_eeprom_ == 0xFF || fm_eeprom_ < 1 || fm_eeprom_ > 6) ? 1 : fm_eeprom_;
    ocpp_mode_ = (fm_ == 6);
    supervisor_mode_ = (fm_ == 5 || fm_ == 6);
    if (ocpp_mode_) {
        rfid_enabled_ = true;
        rfid_usage_mode_ = true;
        rfida_ = 2;
        // Stock V01.19.02 leaves T2S/DOM charge authorization enabled in RAM when cold-booting directly in FM:6
        // (unlike an explicit FM:6 command, which clears both flags).
        t2s_charge_auth_ = true;
        dom_charge_auth_ = true;
        bt_enabled_ = false;
    } else if (fm_ == 5) {
        rfid_enabled_ = false;
        rfid_usage_mode_ = false;
        rfida_ = 2;
        t2s_charge_auth_ = false;
        dom_charge_auth_ = false;
        bt_enabled_ = false;
    } else {
        rfid_enabled_ = false;
        rfid_usage_mode_ = false;
        rfida_ = 2;
        t2s_charge_auth_ = true;
        dom_charge_auth_ = true;
    }
    if (topo_.valid && topo_.is_dual_point) {
        // Dual-point catalog references clear ModbusDLMA on boot
        modbus_dlma_ = false;
    }
    rfid_inhibit_unlock_ = false;
    ocpp_pac_ = false;
    pending_rfid_reject_feedback_ = false;
    reset_badge_locked();

    ccco_ = ccs_;
    if (ccel_ > ccs_) {
        // On boot, hardware clamps the stored EEPROM current limit down to the board/DIP rating (CCS)
        ccel_ = ccs_;
        ++eeprom_writes_;
    }
    cp_direct_request_ = false;
    recompute_cc_locked(/*emit_cc=*/false);

    state_ = ChargerState::A;
    cable_locked_ = false;
    t2s_contactor_closed_ = false;
    dom_contactor_closed_ = false;
    t2s_session_active_ = false;
    dom_session_active_ = false;
    t2s_switch_pending_ = true;
    cph_logged_ = false;
    cph_sec_count_ = 0;
    overcurrent_sec_count_ = 0;
    single_phase_detected_ = !topo_.three_phase || config_.car_single_phase;
    auto_clear_state_r_ = false;
    if (emit_prompt) {
        error_code_ = 0;
    }
    update_ev_plugged_locked();
    ramp_purpose_ = RampPurpose::None;
    last_ocpp_status_.clear();

    if (emit_prompt) {
        emit_line_locked("RaspberryPi?");
    }
}

void Fm6BoardEngine::reset_badge_locked() {
    badge_read_ = false;
    badge_anim_ = false;
    badge_pending_ = false;
    badge_accepted_ = false;
    waiting_for_badge_t2s_ = false;
    waiting_for_badge_dom_ = false;
}

void Fm6BoardEngine::update_ev_plugged_locked() {
    const bool plugged = (cp_voltage_ == 9 || cp_voltage_ == 6 || cp_voltage_ == 3);
    if (!ev_plugged_) {
        cp_direct_request_ = (cp_voltage_ == 6);
    }
    ev_plugged_ = plugged;
}

void Fm6BoardEngine::emit_line_locked(const std::string& line) {
    tx_frames_.push_back(line);
    if (tx_frames_.size() > 512) {
        tx_frames_.erase(tx_frames_.begin(), tx_frames_.begin() + 256);
    }
    if (on_tx_line_) {
        on_tx_line_(line);
    }
}

void Fm6BoardEngine::feed_bytes(const uint8_t* data, size_t len) {
    if (data == nullptr || len == 0) {
        return;
    }
    std::vector<std::string> ready_lines;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (in_bootloader_) {
            bootloader_buf_.insert(bootloader_buf_.end(), data, data + len);
            bool matched = false;
            if (bootloader_buf_.size() >= kBootloaderExitSequence.size()) {
                for (size_t i = 0; i + kBootloaderExitSequence.size() <= bootloader_buf_.size(); ++i) {
                    if (std::memcmp(bootloader_buf_.data() + i, kBootloaderExitSequence.data(),
                                    kBootloaderExitSequence.size()) == 0) {
                        matched = true;
                        break;
                    }
                }
            }
            if (matched) {
                in_bootloader_ = false;
                bootloader_buf_.clear();
                rx_line_buf_.clear();
                reset_ram_from_eeprom_locked(/*emit_prompt=*/true);
            } else if (on_tx_raw_) {
                const uint8_t esc = kBootloaderEscByte;
                on_tx_raw_(&esc, 1);
            }
            return;
        }

        for (size_t i = 0; i < len; ++i) {
            const char c = static_cast<char>(data[i]);
            if (c == '\r' || c == '\n') {
                if (!rx_line_buf_.empty()) {
                    ready_lines.push_back(rx_line_buf_);
                    rx_line_buf_.clear();
                }
            } else {
                rx_line_buf_.push_back(c);
            }
        }
    }

    for (const auto& line : ready_lines) {
        process_command(line);
    }
}

void Fm6BoardEngine::process_command(const std::string& cmd_line) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (in_bootloader_) {
        return;
    }
    rx_commands_.push_back(cmd_line);
    if (rx_commands_.size() > 512) {
        rx_commands_.erase(rx_commands_.begin(), rx_commands_.begin() + 256);
    }

    const auto now = std::chrono::steady_clock::now();

    // Before supervisor mode is active, only RaspberryPiModeOK and RaspberryPiMode? are accepted.
    if (!supervisor_mode_) {
        if (cmd_line == "RaspberryPiModeOK") {
            supervisor_mode_ = true;
            const int dip1 = (ccs_ == 25 || ccs_ == 16) ? 1 : 0;
            const int dip2 = (ccs_ == 20 || ccs_ == 16) ? 1 : 0;
            emit_line_locked("DIP1:" + std::to_string(dip1));
            emit_line_locked("DIP2:" + std::to_string(dip2));
            emit_line_locked("DIP3:1");
            emit_line_locked("DIP4:1");
            emit_line_locked("Initialized:" + std::to_string(initialized_));
            initialized_ = 0;
        } else if (cmd_line == "RaspberryPiMode?") {
            emit_line_locked("RaspberryPiMode:0");
        }
        return;
    }

    if (cmd_line.find('?') != std::string::npos) {
        handle_query_locked(cmd_line, now);
        return;
    }

    if (cmd_line == "RaspberryPiModeOK") {
        emit_line_locked("Side:" + std::to_string(config_.side));
        const int dip1 = (ccs_ == 25 || ccs_ == 16) ? 1 : 0;
        const int dip2 = (ccs_ == 20 || ccs_ == 16) ? 1 : 0;
        emit_line_locked("DIP1:" + std::to_string(dip1));
        emit_line_locked("DIP2:" + std::to_string(dip2));
        emit_line_locked("DIP3:1");
        emit_line_locked("DIP4:1");
        return;
    }

    if (cmd_line == "ping") {
        emit_line_locked("pong");
        return;
    }

    if (cmd_line == "T2COK") {
        t2c_enabled_ = true;
        emit_line_locked("T2C:1");
        step_fsm_locked(now);
        return;
    }
    if (cmd_line == "T2CNOK") {
        t2c_enabled_ = false;
        emit_line_locked("T2C:0");
        step_fsm_locked(now);
        return;
    }
    if (cmd_line == "2PCOK") {
        dom_enabled_ = true;
        emit_line_locked("2PC:1");
        step_fsm_locked(now);
        return;
    }
    if (cmd_line == "2PCNOK") {
        dom_enabled_ = false;
        emit_line_locked("2PC:0");
        step_fsm_locked(now);
        return;
    }

    if (cmd_line == "CAUOK") {
        dom_charge_auth_ = true;
        t2s_charge_auth_ = true;
        emit_line_locked("CAU:1");
        step_fsm_locked(now);
        return;
    }
    if (cmd_line == "CAUNOK") {
        dom_charge_auth_ = false;
        t2s_charge_auth_ = false;
        emit_line_locked("CAU:0");
        step_fsm_locked(now);
        return;
    }

    if (cmd_line.rfind("CC:", 0) == 0) {
        ccco_ = parse_last_two_digits(cmd_line.substr(3));
        if (is_cc_immediate_recompute_state(state_)) {
            recompute_cc_locked(/*emit_cc=*/true);
        } else {
            emit_line_locked("CC:" + format_two_digits(ccco_));
        }
        return;
    }

    if (cmd_line.rfind("CCS:", 0) == 0) {
        const int parsed = parse_last_two_digits(cmd_line.substr(4));
        ccs_ = std::clamp(parsed, 0, 32);
        emit_line_locked("CCS:" + format_two_digits(ccs_));
        if (is_cc_immediate_recompute_state(state_)) {
            recompute_cc_locked(/*emit_cc=*/true);
        }
        return;
    }

    if (cmd_line.rfind("CCEl:", 0) == 0) {
        const int parsed = parse_last_two_digits(cmd_line.substr(5));
        ccel_ = std::clamp(parsed, 0, 32);
        ++eeprom_writes_;
        emit_line_locked("CCEl:" + format_two_digits(ccel_));
        if (is_cc_immediate_recompute_state(state_)) {
            recompute_cc_locked(/*emit_cc=*/true);
        }
        return;
    }

    if (cmd_line == "BTOK") {
        // Stock firmware resets EEPROM operating mode and calendar current limit on BT toggle
        bt_enabled_ = true;
        fm_eeprom_ = 0xFF;
        ccel_ = ccs_;
        ++eeprom_writes_;
        emit_line_locked("BT:1");
        return;
    }
    if (cmd_line == "BTNOK") {
        // Stock firmware resets EEPROM operating mode and calendar current limit on BT toggle
        bt_enabled_ = false;
        fm_eeprom_ = 0xFF;
        ccel_ = ccs_;
        ++eeprom_writes_;
        emit_line_locked("BT:0");
        return;
    }

    if (cmd_line.rfind("FM:", 0) == 0) {
        const int target_fm = std::atoi(cmd_line.c_str() + 3);
        ++eeprom_writes_;
        if (target_fm == 6) {
            fm_ = 6;
            fm_eeprom_ = 6;
            ocpp_mode_ = true;
            t2s_charge_auth_ = false;
            dom_charge_auth_ = false;
            bt_enabled_ = false;
            modbus_dlma_ = false;
            ccco_ = ccs_;
            recompute_cc_locked(/*emit_cc=*/false);
            emit_line_locked("FM:6");
            emit_line_locked("ModbusDLMA:0");
        } else if (target_fm == 5 || target_fm == 4 || target_fm == 2 || target_fm == 1) {
            fm_ = target_fm;
            fm_eeprom_ = target_fm;
            ocpp_mode_ = false;
            t2s_charge_auth_ = (target_fm != 5);
            dom_charge_auth_ = (target_fm != 5);
            if (target_fm == 5) {
                bt_enabled_ = false;
                modbus_ema_ = false;
                modbus_dlma_ = false;
            }
            emit_line_locked("FM:" + std::to_string(fm_));
            if (target_fm == 5) {
                emit_line_locked("ModbusEMA:0");
                emit_line_locked("ModbusDLMA:0");
            }
        } else {
            fm_ = 1;
            fm_eeprom_ = 1;
            ocpp_mode_ = false;
            t2s_charge_auth_ = true;
            dom_charge_auth_ = true;
            emit_line_locked("FM:1");
        }
        return;
    }

    if (cmd_line == "ModbusEMA:1" || cmd_line == "ModbusEMA:0") {
        modbus_ema_ = (cmd_line.back() == '1');
        ++eeprom_writes_;
        emit_line_locked(modbus_ema_ ? "ModbusEMA:1" : "ModbusEMA:0");
        if (!modbus_ema_) {
            modbus_dlma_ = false;
            emit_line_locked("ModbusDLMA:0");
        }
        return;
    }

    if (cmd_line == "ModbusDLMA:1" || cmd_line == "ModbusDLMA:0") {
        modbus_dlma_ = (cmd_line.back() == '1');
        ++eeprom_writes_;
        emit_line_locked(modbus_dlma_ ? "ModbusDLMA:1" : "ModbusDLMA:0");
        return;
    }

    if (cmd_line.rfind("ModbusB:", 0) == 0) {
        const int raw = std::atoi(cmd_line.c_str() + 8);
        modbus_baud_index_ = (raw >= 0 && raw <= 8) ? raw : 3;
        ++eeprom_writes_;
        emit_line_locked("ModbusB:" + std::to_string(modbus_baud_index_));
        return;
    }

    if (cmd_line.rfind("ModbusP:", 0) == 0) {
        const int raw = std::atoi(cmd_line.c_str() + 8);
        modbus_parity_ = (raw >= 0 && raw <= 2) ? raw : 1;
        ++eeprom_writes_;
        emit_line_locked("ModbusP:" + std::to_string(modbus_parity_));
        return;
    }

    if (cmd_line == "OCPPPACOK") {
        ocpp_pac_ = true;
        return;
    }
    if (cmd_line == "OCPPPACNOK") {
        ocpp_pac_ = false;
        return;
    }

    if (cmd_line.rfind("OCPPCTO:", 0) == 0) {
        ocppcto_ms_ = std::max(1000, std::atoi(cmd_line.c_str() + 8));
        emit_line_locked("OCPPCTO:" + std::to_string(ocppcto_ms_));
        return;
    }

    if (cmd_line == "RFIDEOK") {
        rfid_enabled_ = true;
        rfid_inhibit_unlock_ = false;
        reset_badge_locked();
        rfida_ = 2;
        emit_line_locked("RFIDE:1");
        emit_line_locked("RFIDAF:2");
        return;
    }
    if (cmd_line == "RFIDENOK") {
        rfid_enabled_ = false;
        rfid_inhibit_unlock_ = false;
        reset_badge_locked();
        rfida_ = 2;
        emit_line_locked("RFIDE:0");
        emit_line_locked("RFIDAF:2");
        step_fsm_locked(now);
        return;
    }
    if (cmd_line == "RFIDUMOK") {
        rfid_usage_mode_ = true;
        emit_line_locked("RFIDUM:1");
        return;
    }
    if (cmd_line == "RFIDUMNOK") {
        rfid_usage_mode_ = false;
        emit_line_locked("RFIDUM:0");
        return;
    }

    if (cmd_line.rfind("RFIDIdLP:", 0) == 0) {
        const std::string uid = cmd_line.substr(9);
        emit_line_locked("RFIDIdLP:" + uid);
        if (emit_residual_rfidaf2_next_lp_) {
            emit_residual_rfidaf2_next_lp_ = false;
            emit_line_locked("RFIDAF:2");
        }
        if (uid.size() >= 3 && state_ == ChargerState::A && !badge_read_) {
            badge_read_ = true;
            badge_anim_ = true;
            badge_pending_ = false;
        }
        return;
    }

    if (cmd_line.rfind("RFIDA:", 0) == 0) {
        const int v = std::atoi(cmd_line.c_str() + 6);
        rfida_ = v;
        if (state_ == ChargerState::A) {
            emit_line_locked("RFIDA:" + std::to_string(rfida_));
            if (v == 0 || v == 2 || v == 3) {
                const bool had_badge = badge_read_;
                if (v == 2 || v == 3) {
                    rfid_inhibit_unlock_ = false;
                }
                reset_badge_locked();
                rfida_ = 2;
                // On stock firmware, RFIDA:2/3 in State:A clears badge state silently; only RFIDA:0 after a badge
                // read emits RFIDAF:2 once its rejection animation finishes.
                if (v == 0 && had_badge) {
                    if (config_.rfid_reject_delay_ms > 0) {
                        pending_rfid_reject_feedback_ = true;
                        rfid_reject_feedback_at_ = now + std::chrono::milliseconds(config_.rfid_reject_delay_ms);
                    } else {
                        emit_line_locked("RFIDAF:2");
                    }
                }
            } else if (v == 1) {
                badge_time_ = now;
                badge_pending_ = true;
                emit_ocpp_status_if_changed_locked();
                step_fsm_locked(now);
            }
        } else if (v == 4) {
            rfid_inhibit_unlock_ = true;
            emit_line_locked("RFIDAF:4");
        } else {
            rfid_inhibit_unlock_ = false;
            reset_badge_locked();
            rfida_ = 3;
            emit_line_locked("RFIDAF:3");
            step_fsm_locked(now);
        }
        return;
    }

    if (cmd_line.rfind("RFIDId:", 0) == 0) {
        const std::string uid = cmd_line.substr(7);
        emit_line_locked("RFIDId:" + uid);
        if (uid.size() < 3 && rfid_usage_mode_) {
            reset_badge_locked();
            rfida_ = 2;
            emit_line_locked("RFIDAF:2");
        } else {
            badge_accepted_ = true;
            step_fsm_locked(now);
        }
        return;
    }

    if (cmd_line == "Unlock") {
        // Stop active charge ramp if needed, emit session summary, unlock T2S, and return to State:A
        if (state_ == ChargerState::D || state_ == ChargerState::E) {
            t2s_contactor_closed_ = false;
            emit_line_locked("State:W");
            if (fault_flags_.contactor_weld) {
                trigger_fault_locked(ChargerState::S, 7);
                return;
            }
        }
        if (state_ == ChargerState::B || state_ == ChargerState::C || state_ == ChargerState::D ||
            state_ == ChargerState::E || state_ == ChargerState::I || state_ == ChargerState::J ||
            state_ == ChargerState::K) {
            if (t2s_session_active_) {
                emit_session_summary_locked(/*is_domestic=*/false, now);
            }
            if (fault_flags_.lock_jam) {
                trigger_fault_locked(ChargerState::R, 2);
                return;
            }
            cable_locked_ = false;
            t2s_session_active_ = false;
            t2s_charge_auth_ = false;
            dom_charge_auth_ = false;
            emit_line_locked("Unlock");
            enter_state_a_locked(now);
        }
        if (ocpp_mode_) {
            reset_badge_locked();
            rfida_ = 3;
            emit_line_locked("RFIDAF:3");
        }
        return;
    }

    if (cmd_line == "SOK") {
        emit_line_locked("Slp:1");
        t2s_contactor_closed_ = false;
        dom_contactor_closed_ = false;
        cable_locked_ = false;
        state_ = ChargerState::Y;
        emit_line_locked("State:Y");
        return;
    }

    if (cmd_line == "SNOK") {
        emit_line_locked("Slp:0");
        if (state_ == ChargerState::Y) {
            enter_state_a_locked(now);
        }
        return;
    }

    if (cmd_line == "Reset") {
        emit_line_locked("State:X");
        reset_ram_from_eeprom_locked(/*emit_prompt=*/true);
        return;
    }

    emit_line_locked("Default:" + cmd_line);
}

void Fm6BoardEngine::handle_query_locked(const std::string& q, std::chrono::steady_clock::time_point now) {
    if (q == "SoftwareVersion?") {
        emit_line_locked("SoftwareVersion:" + config_.software_version);
    } else if (q == "HardwareVersion?") {
        emit_line_locked("HardwareVersion:" + config_.hardware_version);
    } else if (q == "Reference?") {
        emit_line_locked("Reference:" + config_.reference);
    } else if (q == "SerialNumber?") {
        emit_line_locked("SerialNumber:" + config_.serial_number);
    } else if (q == "Side?") {
        emit_line_locked("Side:" + std::to_string(config_.side));
    } else if (q == "CCS?") {
        emit_line_locked("CCS:" + format_two_digits(ccs_));
    } else if (q == "CCEl?") {
        emit_line_locked("CCEl:" + format_two_digits(ccel_));
    } else if (q == "CCCa?") {
        emit_line_locked("CCCa:" + format_two_digits(pp_ampacity_));
    } else if (q == "CC?") {
        emit_line_locked("CC:" + format_two_digits(cc_ == 0 ? ccs_ : cc_));
    } else if (q == "CCCo?") {
        emit_line_locked("CCCo:" + std::to_string(ccco_));
    } else if (q == "KitCom?") {
        emit_line_locked(supervisor_mode_ ? "KitCom:1" : "KitCom:0");
    } else if (q == "Initialized?") {
        emit_line_locked("Initialized:" + std::to_string(initialized_));
        initialized_ = 0;
    } else if (q == "CAU?") {
        bool mutated = false;
        if (dom_charge_auth_ != t2s_charge_auth_) {
            dom_charge_auth_ = false;
            t2s_charge_auth_ = false;
            mutated = true;
        }
        emit_line_locked(t2s_charge_auth_ ? "CAU:1" : "CAU:0");
        if (mutated) {
            step_fsm_locked(now);
        }
    } else if (q == "BT?") {
        emit_line_locked(bt_enabled_ ? "BT:1" : "BT:0");
    } else if (q == "FM?") {
        emit_line_locked("FM:" + std::to_string(fm_));
    } else if (q == "ModbusEMA?") {
        emit_line_locked(modbus_ema_ ? "ModbusEMA:1" : "ModbusEMA:0");
    } else if (q == "ModbusDLMA?") {
        emit_line_locked(modbus_dlma_ ? "ModbusDLMA:1" : "ModbusDLMA:0");
    } else if (q == "ModbusB?") {
        emit_line_locked("ModbusB:" + std::to_string(modbus_baud_index_));
    } else if (q == "ModbusP?") {
        emit_line_locked("ModbusP:" + std::to_string(modbus_parity_));
    } else if (q == "RFIDE?") {
        emit_line_locked(rfid_enabled_ ? "RFIDE:1" : "RFIDE:0");
    } else if (q == "RFIDUM?") {
        emit_line_locked(rfid_usage_mode_ ? "RFIDUM:1" : "RFIDUM:0");
    } else if (q == "RFIDA?") {
        emit_line_locked("RFIDA:" + std::to_string(rfida_));
    } else if (q == "T2C?") {
        emit_line_locked(t2c_enabled_ ? "T2C:1" : "T2C:0");
    } else if (q == "2PC?") {
        emit_line_locked(dom_enabled_ ? "2PC:1" : "2PC:0");
    } else if (q == "E?") {
        emit_line_locked("E:" + format_error_code(error_code_));
    } else if (q == "State?") {
        emit_line_locked("State:" + std::string(state_to_string(state_)));
    } else if (q == "PP?") {
        emit_line_locked("PP:" + std::to_string(pp_ampacity_));
    } else if (q == "CP?") {
        emit_line_locked("CP:" + std::to_string(cp_voltage_));
    } else if (q == "DOM?") {
        emit_line_locked(dom_present_ ? "DOM:1" : "DOM:0");
    } else if (q == "Slp?") {
        emit_line_locked(state_ == ChargerState::Y ? "Slp:1" : "Slp:0");
    } else if (q == "OCPPPS?") {
        std::string status = "Faulted";
        const bool t2s_plugged = (cp_voltage_ == 9 || cp_voltage_ == 6 || cp_voltage_ == 3);
        if (((t2s_plugged && t2c_enabled_) || (dom_present_ && dom_enabled_)) && state_ == ChargerState::A) {
            status = (t2s_plugged && t2c_enabled_) ? "Preparing-T2S" : "Preparing-DOM";
        } else if (state_ == ChargerState::A) {
            status = "Available";
        } else if (state_ == ChargerState::B || state_ == ChargerState::F || state_ == ChargerState::J) {
            status = "SuspendedEVSE";
        } else if (state_ == ChargerState::C || state_ == ChargerState::I) {
            status = "SuspendedEV";
        } else if (state_ == ChargerState::D || state_ == ChargerState::G || state_ == ChargerState::E ||
                   state_ == ChargerState::H) {
            status = "Charging";
        } else if (state_ == ChargerState::Y) {
            status = "Unavailable";
        }
        emit_line_locked("OCPPStatus:" + status);
    } else {
        const std::string key = q.substr(0, q.size() - 1);
        emit_line_locked("Default:" + key);
    }
}

void Fm6BoardEngine::recompute_cc_locked(bool emit_cc) {
    int cur = ccs_;
    if (pp_ampacity_ > 0) {
        cur = std::min(cur, pp_ampacity_);
    }
    if (cp_direct_request_ && cur > 16) {
        cur = 16;
    }
    cc_ = std::min(cur, std::min(ccel_, ccco_));

    if (emit_cc) {
        emit_line_locked("CC:" + format_two_digits(cc_));
    }
}

void Fm6BoardEngine::enter_state_a_locked(std::chrono::steady_clock::time_point /*now*/) {
    state_ = ChargerState::A;
    t2s_contactor_closed_ = false;
    dom_contactor_closed_ = false;
    cable_locked_ = false;
    t2s_session_active_ = false;
    dom_session_active_ = false;
    ramp_purpose_ = RampPurpose::None;
    reset_badge_locked();
    emit_line_locked("State:A");
    emit_ocpp_status_if_changed_locked(/*force=*/true);
}

void Fm6BoardEngine::emit_ocpp_status_if_changed_locked(bool force) {
    if (state_ != ChargerState::A || !rfid_enabled_ || !rfid_usage_mode_ || !ocpp_mode_) {
        return;
    }
    std::string target = "Available";
    if (ev_plugged_ && t2c_enabled_) {
        target = "Preparing-T2S";
    } else if (dom_present_ && dom_enabled_) {
        target = "Preparing-DOM";
    } else if (!ev_plugged_ && !dom_present_ && rfida_ == 1 && badge_read_) {
        target = "Preparing";
    }
    if (force || target != last_ocpp_status_) {
        last_ocpp_status_ = target;
        emit_line_locked("OCPPStatus:" + target);
    }
}

void Fm6BoardEngine::trigger_fault_locked(ChargerState fault_state, int code) {
    const ChargerState prev = state_;
    t2s_contactor_closed_ = false;
    dom_contactor_closed_ = false;
    overcurrent_sec_count_ = 0;
    ramp_purpose_ = RampPurpose::None;
    if (code != 2 && code != 1 && cable_locked_) {
        cable_locked_ = false;
    }
    state_ = fault_state;
    error_code_ = code;
    auto_clear_state_r_ = (fault_state == ChargerState::R) && (code == 9 || (code == 1 && prev == ChargerState::A));
    emit_line_locked("E:" + format_error_code(code));
    emit_line_locked("State:" + std::string(state_to_string(fault_state)));
    if (rfid_enabled_ && (fault_state == ChargerState::R || fault_state == ChargerState::S ||
                          fault_state == ChargerState::T || fault_state == ChargerState::V)) {
        reset_badge_locked();
        rfida_ = 3;
        emit_line_locked("RFIDAF:3");
    }
}

void Fm6BoardEngine::close_t2s_finish_locked(std::chrono::steady_clock::time_point now) {
    if (t2c_enabled_ && (!rfid_enabled_ || rfida_ == 1)) {
        return;
    }
    t2s_contactor_closed_ = false;
    state_ = ChargerState::M;
    if (t2s_session_active_) {
        emit_session_summary_locked(/*is_domestic=*/false, now);
        t2s_session_active_ = false;
    }
    if (rfid_inhibit_unlock_) {
        state_ = ChargerState::K;
        emit_line_locked("State:K");
        return;
    }
    if (fault_flags_.lock_jam) {
        trigger_fault_locked(ChargerState::R, 2);
        return;
    }
    cable_locked_ = false;
    enter_state_a_locked(now);
}

void Fm6BoardEngine::close_t2s_during_charge_locked(std::chrono::steady_clock::time_point now) {
    // Enter transient State:W stop ramp before opening contactor and unlocking
    if (t2c_enabled_ && (!rfid_enabled_ || rfida_ == 1)) {
        return;
    }
    if (state_ != ChargerState::W) {
        state_ = ChargerState::W;
        ramp_purpose_ = RampPurpose::StopToFinish;
        ramp_start_ = now;
        emit_line_locked("State:W");
    }
}

void Fm6BoardEngine::close_dom_contactor_locked(std::chrono::steady_clock::time_point now) {
    if (dom_enabled_ && (!rfid_enabled_ || rfida_ == 1)) {
        return;
    }
    dom_contactor_closed_ = false;
    if (dom_session_active_) {
        emit_session_summary_locked(/*is_domestic=*/true, now);
    }
    dom_session_active_ = false;
    if (rfid_enabled_ && rfida_ != 1) {
        if (rfid_inhibit_unlock_) {
            state_ = ChargerState::O;
            emit_line_locked("State:O");
        } else {
            // Hardware routes active DOM shutdown through State:F before returning to State:A.
            if (state_ == ChargerState::G || state_ == ChargerState::H) {
                state_ = ChargerState::F;
                emit_line_locked("State:F");
            }
            enter_state_a_locked(now);
        }
    } else {
        state_ = ChargerState::P;
        emit_line_locked("State:P");
    }
}

void Fm6BoardEngine::complete_state_w_locked(std::chrono::steady_clock::time_point now) {
    t2s_contactor_closed_ = false;
    if (fault_flags_.contactor_weld) {
        trigger_fault_locked(ChargerState::S, 7);
        return;
    }

    const RampPurpose purpose = ramp_purpose_;
    ramp_purpose_ = RampPurpose::None;

    if (purpose == RampPurpose::PauseToB) {
        state_ = ChargerState::B;
        emit_line_locked("SBF:1");
        emit_line_locked("State:B");
        return;
    }
    if (purpose == RampPurpose::VentilationToN) {
        state_ = ChargerState::N;
        emit_line_locked("State:N");
        return;
    }
    if (purpose == RampPurpose::StopToFinish || purpose == RampPurpose::UnlockToA) {
        if (t2s_session_active_) {
            emit_session_summary_locked(/*is_domestic=*/false, now);
            t2s_session_active_ = false;
        }
        if (purpose == RampPurpose::StopToFinish && rfid_inhibit_unlock_) {
            state_ = ChargerState::K;
            emit_line_locked("State:K");
            return;
        }
        if (fault_flags_.lock_jam) {
            trigger_fault_locked(ChargerState::R, 2);
            return;
        }
        cable_locked_ = false;
        enter_state_a_locked(now);
        return;
    }
}

void Fm6BoardEngine::step_fsm_locked(std::chrono::steady_clock::time_point now) {
    const bool t2s_plugged = (cp_voltage_ == 9 || cp_voltage_ == 6 || cp_voltage_ == 3);

    // Handle active transient State:W completion if ramp finished or CP left the waited level
    if (state_ == ChargerState::W) {
        const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - ramp_start_).count();
        const int waited_cp = (ramp_purpose_ == RampPurpose::VentilationToN) ? 3 : 6;
        if (cp_voltage_ != waited_cp || elapsed_ms >= config_.ramp_w_ms) {
            complete_state_w_locked(now);
        } else {
            return;
        }
    }

    // Iterate transitions until settled (bounded loop)
    for (int iter = 0; iter < 8; ++iter) {
        const ChargerState before = state_;

        switch (state_) {
        case ChargerState::A: {
            update_ev_plugged_locked();
            if (rfid_enabled_ && badge_pending_ && rfid_usage_mode_) {
                const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(now - badge_time_).count();
                if (elapsed >= ocppcto_ms_) {
                    const bool had_wait = waiting_for_badge_t2s_ || waiting_for_badge_dom_;
                    reset_badge_locked();
                    rfida_ = 2;
                    if (had_wait) {
                        emit_line_locked("State:A");
                    }
                    emit_line_locked("RFIDAF:2");
                }
            }

            if (ev_plugged_ && (!rfid_enabled_ || (rfid_usage_mode_ && rfida_ == 1)) && t2c_enabled_) {
                if (rfid_enabled_ && rfid_usage_mode_ && rfida_ == 1 && !badge_accepted_) {
                    if (!waiting_for_badge_t2s_) {
                        waiting_for_badge_t2s_ = true;
                        emit_line_locked("State:B");
                    }
                    break;
                }
                if (fault_flags_.lock_jam) {
                    trigger_fault_locked(ChargerState::R, 1);
                    break;
                }
                waiting_for_badge_t2s_ = false;
                cable_locked_ = true;
                t2s_session_active_ = true;
                recompute_cc_locked(/*emit_cc=*/false);
                emit_line_locked("CCCa:" + std::to_string(pp_ampacity_ > 0 ? pp_ampacity_ : ccs_));
                emit_line_locked("CCS:" + std::to_string(ccs_));
                emit_line_locked("SBF:1");
                emit_line_locked("Start");
                state_ = ChargerState::B;
                last_ocpp_status_.clear();
                emit_line_locked("State:B");
            } else if (dom_present_ && (!rfid_enabled_ || (rfid_usage_mode_ && rfida_ == 1)) && dom_enabled_) {
                if (rfid_enabled_ && rfid_usage_mode_ && rfida_ == 1 && !badge_accepted_) {
                    if (!waiting_for_badge_dom_) {
                        waiting_for_badge_dom_ = true;
                        emit_line_locked("State:F");
                    }
                    break;
                }
                waiting_for_badge_dom_ = false;
                dom_session_active_ = true;
                emit_line_locked("SBF:1");
                emit_line_locked("Start");
                state_ = ChargerState::F;
                last_ocpp_status_.clear();
                emit_line_locked("State:F");
            } else {
                waiting_for_badge_t2s_ = false;
                waiting_for_badge_dom_ = false;
                emit_ocpp_status_if_changed_locked();
            }
            break;
        }

        case ChargerState::B: {
            if (!t2c_enabled_ || (rfid_enabled_ && rfida_ != 1)) {
                close_t2s_finish_locked(now);
                break;
            }
            if (!t2s_plugged) {
                state_ = ChargerState::L;
                emit_line_locked("State:L");
                break;
            }
            if (t2s_charge_auth_) {
                recompute_cc_locked(/*emit_cc=*/true);
                state_ = ChargerState::C;
                emit_line_locked("State:C");
            }
            break;
        }

        case ChargerState::C: {
            if (!t2c_enabled_ || (rfid_enabled_ && rfida_ != 1)) {
                close_t2s_finish_locked(now);
                break;
            }
            if (!t2s_charge_auth_) {
                state_ = ChargerState::B;
                emit_line_locked("State:B");
                break;
            }
            if (fault_flags_.diode_fault) {
                emit_line_locked("E:0009");
                error_code_ = 9;
                if (fault_flags_.lock_jam) {
                    trigger_fault_locked(ChargerState::R, 2);
                } else {
                    cable_locked_ = false;
                    auto_clear_state_r_ = true;
                    state_ = ChargerState::R;
                    emit_line_locked("State:R");
                }
                break;
            }
            if (!t2s_plugged) {
                state_ = ChargerState::L;
                emit_line_locked("State:L");
                break;
            }
            if (cp_voltage_ == 3) {
                state_ = ChargerState::N;
                emit_line_locked("State:N");
                break;
            }
            if (cp_voltage_ == 6) {
                recompute_cc_locked(/*emit_cc=*/true);
                if (fault_flags_.rcd_selftest_fail) {
                    trigger_fault_locked(ChargerState::S, 15);
                    break;
                }
                if (fault_flags_.contactor_close_fail) {
                    trigger_fault_locked(ChargerState::R, 8);
                    break;
                }
                t2s_contactor_closed_ = true;
                cph_logged_ = false;
                cph_sec_count_ = 0;
                overcurrent_sec_count_ = 0;
                session_start_ts_ = now;
                session_last_power_w_ = 0.0;
                state_ = ChargerState::E;
                emit_line_locked("State:E");
            }
            break;
        }

        case ChargerState::D:
        case ChargerState::E: {
            if (!t2c_enabled_ || (rfid_enabled_ && rfida_ != 1)) {
                close_t2s_during_charge_locked(now);
                break;
            }
            if (!t2s_charge_auth_) {
                state_ = ChargerState::W;
                ramp_purpose_ = RampPurpose::PauseToB;
                ramp_start_ = now;
                emit_line_locked("State:W");
                break;
            }
            if (cp_voltage_ == 9) {
                t2s_contactor_closed_ = false;
                if (fault_flags_.contactor_weld) {
                    trigger_fault_locked(ChargerState::S, 7);
                    break;
                }
                state_ = ChargerState::I;
                emit_line_locked("State:I");
                break;
            }
            if (cp_voltage_ == 3) {
                state_ = ChargerState::W;
                ramp_purpose_ = RampPurpose::VentilationToN;
                ramp_start_ = now;
                emit_line_locked("State:W");
                break;
            }
            if (!t2s_plugged) {
                t2s_contactor_closed_ = false;
                if (fault_flags_.contactor_weld) {
                    trigger_fault_locked(ChargerState::S, 7);
                    break;
                }
                state_ = ChargerState::L;
                emit_line_locked("State:L");
            }
            break;
        }

        case ChargerState::F: {
            if (!dom_enabled_ || (rfid_enabled_ && rfida_ != 1)) {
                close_dom_contactor_locked(now);
                if (state_ != ChargerState::F) {
                    break;
                }
            }
            if (!dom_present_) {
                if (dom_session_active_) {
                    emit_session_summary_locked(/*is_domestic=*/true, now);
                }
                dom_session_active_ = false;
                enter_state_a_locked(now);
                break;
            }
            if (!rfid_enabled_) {
                update_ev_plugged_locked();
            }
            // Hardware preemption: T2S > DOM only uses EVPlugged (refreshed only when RFIDE == 0)
            if (ev_plugged_ && t2s_switch_pending_ && t2c_enabled_) {
                if (!rfid_enabled_ || (rfid_usage_mode_ && rfida_ == 1 && badge_accepted_)) {
                    if (fault_flags_.lock_jam) {
                        trigger_fault_locked(ChargerState::R, 1);
                        break;
                    }
                    cable_locked_ = true;
                    t2s_session_active_ = true;
                    state_ = ChargerState::B;
                    emit_line_locked("State:B");
                    break;
                }
            }
            if (dom_charge_auth_) {
                if (fault_flags_.rcd_selftest_fail) {
                    trigger_fault_locked(ChargerState::S, 15);
                    break;
                }
                dom_contactor_closed_ = true;
                cph_logged_ = false;
                cph_sec_count_ = 0;
                overcurrent_sec_count_ = 0;
                session_start_ts_ = now;
                session_last_power_w_ = 0.0;
                state_ = ChargerState::H;
                emit_line_locked("State:H");
            }
            break;
        }

        case ChargerState::G:
        case ChargerState::H: {
            if (!dom_enabled_ || (rfid_enabled_ && rfida_ != 1)) {
                close_dom_contactor_locked(now);
                if (state_ != ChargerState::G && state_ != ChargerState::H) {
                    break;
                }
            }
            if (!dom_charge_auth_) {
                dom_contactor_closed_ = false;
                state_ = ChargerState::F;
                emit_line_locked("SBF:1");
                emit_line_locked("State:F");
                break;
            }
            if (!dom_present_) {
                dom_contactor_closed_ = false;
                if (dom_session_active_) {
                    emit_session_summary_locked(/*is_domestic=*/true, now);
                }
                dom_session_active_ = false;
                enter_state_a_locked(now);
                break;
            }
            if (!rfid_enabled_) {
                update_ev_plugged_locked();
            }
            // Hardware preemption: T2S > DOM only uses EVPlugged (refreshed only when RFIDE == 0)
            if (ev_plugged_ && t2s_switch_pending_ && t2c_enabled_) {
                if (!rfid_enabled_ || (rfid_usage_mode_ && rfida_ == 1 && badge_accepted_)) {
                    dom_contactor_closed_ = false;
                    if (fault_flags_.lock_jam) {
                        trigger_fault_locked(ChargerState::R, 1);
                        break;
                    }
                    cable_locked_ = true;
                    t2s_session_active_ = true;
                    state_ = ChargerState::B;
                    emit_line_locked("State:B");
                    break;
                }
            }
            break;
        }

        case ChargerState::I: {
            if (!t2c_enabled_ || (rfid_enabled_ && rfida_ != 1)) {
                close_t2s_finish_locked(now);
                break;
            }
            if (!t2s_plugged) {
                state_ = ChargerState::L;
                emit_line_locked("State:L");
                break;
            }
            if (!t2s_charge_auth_) {
                state_ = ChargerState::J;
                emit_line_locked("State:J");
                break;
            }
            if (cp_voltage_ == 6) {
                state_ = ChargerState::B;
                emit_line_locked("State:B");
            } else if (cp_voltage_ == 3) {
                state_ = ChargerState::N;
                emit_line_locked("State:N");
            }
            break;
        }

        case ChargerState::J: {
            if (!t2c_enabled_ || (rfid_enabled_ && rfida_ != 1)) {
                close_t2s_finish_locked(now);
                break;
            }
            if (!t2s_plugged) {
                state_ = ChargerState::L;
                emit_line_locked("State:L");
                break;
            }
            if (t2s_charge_auth_) {
                recompute_cc_locked(/*emit_cc=*/true);
                state_ = ChargerState::I;
                emit_line_locked("State:I");
                break;
            }
            if (cp_voltage_ == 6) {
                state_ = ChargerState::B;
                emit_line_locked("State:B");
            }
            break;
        }

        case ChargerState::K: {
            if (!t2s_plugged || !rfid_inhibit_unlock_) {
                emit_line_locked("SBF:0");
                if (fault_flags_.lock_jam) {
                    trigger_fault_locked(ChargerState::R, 2);
                    break;
                }
                cable_locked_ = false;
                t2s_session_active_ = false;
                enter_state_a_locked(now);
            }
            break;
        }

        case ChargerState::L: {
            emit_line_locked("SBF:0");
            if (t2s_session_active_) {
                emit_session_summary_locked(/*is_domestic=*/false, now);
                t2s_session_active_ = false;
            }
            if (fault_flags_.lock_jam) {
                trigger_fault_locked(ChargerState::R, 2);
                break;
            }
            cable_locked_ = false;
            enter_state_a_locked(now);
            break;
        }

        case ChargerState::M: {
            if (!t2c_enabled_) {
                enter_state_a_locked(now);
                break;
            }
            if (!t2s_plugged) {
                if (dom_present_) {
                    dom_session_active_ = true;
                    state_ = ChargerState::P;
                    emit_line_locked("State:P");
                } else {
                    enter_state_a_locked(now);
                }
            }
            break;
        }

        case ChargerState::N: {
            if (!t2c_enabled_ || (rfid_enabled_ && rfida_ != 1)) {
                close_t2s_finish_locked(now);
                break;
            }
            if (cp_voltage_ != 3) {
                state_ = ChargerState::B;
                emit_line_locked("State:B");
            }
            break;
        }

        case ChargerState::O: {
            if (!dom_present_ || !rfid_inhibit_unlock_) {
                enter_state_a_locked(now);
                if (!ev_plugged_) {
                    emit_line_locked("SBF:0");
                }
            }
            break;
        }

        case ChargerState::P: {
            update_ev_plugged_locked();
            if (!dom_enabled_) {
                dom_session_active_ = false;
                enter_state_a_locked(now);
                break;
            }
            if (!dom_present_) {
                dom_session_active_ = false;
                if (ev_plugged_) {
                    state_ = ChargerState::M;
                    emit_line_locked("State:M");
                } else {
                    enter_state_a_locked(now);
                }
            }
            break;
        }

        case ChargerState::R: {
            if (auto_clear_state_r_) {
                update_ev_plugged_locked();
                if (!ev_plugged_) {
                    auto_clear_state_r_ = false;
                    error_code_ = 0;
                    emit_line_locked("E:0000");
                    enter_state_a_locked(now);
                }
            }
            break;
        }

        default:
            break;
        }

        if (state_ == before) {
            break;
        }
    }
}

void Fm6BoardEngine::update_currents_and_energy_locked(double dt_s) {
    if (dt_s <= 0.0 || dt_s > 10.0) {
        return;
    }

    if (is_t2s_active_charge(state_)) {
        const bool active_3p = topo_.three_phase && !config_.car_single_phase;
        const double pwm_floor_a = (topo_.three_phase && !single_phase_detected_) ? 13.2 : 7.2;
        const double offered_a = std::max(static_cast<double>(cc_), pwm_floor_a);
        const double target_draw = forced_draw_a_.has_value() ? *forced_draw_a_ : std::min(offered_a, car_limit_a_);
        double i_draw = target_draw;
        if (config_.car_tau_s > 0.0 && cci_[0] > 0.0 && !forced_draw_a_.has_value()) {
            const double alpha = 1.0 - std::exp(-dt_s / config_.car_tau_s);
            i_draw = cci_[0] + (target_draw - cci_[0]) * alpha;
        }
        cci_[0] = i_draw;
        cci_[1] = active_3p ? i_draw : 0.0;
        cci_[2] = active_3p ? i_draw : 0.0;
        single_phase_detected_ = !(cci_[0] > 0.0 && cci_[1] > 0.0 && cci_[2] > 0.0);
        const double p_w = config_.nominal_voltage_v * (cci_[0] + cci_[1] + cci_[2]);
        session_last_power_w_ = p_w;
        energy_wh_ += p_w * (dt_s / 3600.0);
    } else if (is_dom_active_charge(state_)) {
        const double i_draw = forced_draw_a_.has_value() ? *forced_draw_a_ : std::min(16.0, car_limit_a_);
        cci_[0] = i_draw;
        cci_[1] = 0.0;
        cci_[2] = 0.0;
        single_phase_detected_ = true;
        const double p_w = config_.nominal_voltage_v * i_draw;
        session_last_power_w_ = p_w;
        energy_wh_ += p_w * (dt_s / 3600.0);
    } else {
        cci_[0] = 0.0;
        cci_[1] = 0.0;
        cci_[2] = 0.0;
    }

    dlmci_[0] = config_.grid_base_load_a[0] + cci_[0];
    dlmci_[1] = config_.grid_base_load_a[1] + cci_[1];
    dlmci_[2] = config_.grid_base_load_a[2] + cci_[2];
}

void Fm6BoardEngine::check_overcurrent_1s_locked(std::chrono::steady_clock::time_point now) {
    if (is_t2s_active_charge(state_)) {
        const double threshold = static_cast<double>(cc_) * 1.2;
        if (cci_[0] >= threshold || cci_[1] >= threshold || cci_[2] >= threshold) {
            ++overcurrent_sec_count_;
        } else {
            overcurrent_sec_count_ = 0;
        }
        if (overcurrent_sec_count_ >= 8) {
            overcurrent_sec_count_ = 0;
            t2s_contactor_closed_ = false;
            cable_locked_ = false;
            trigger_fault_locked(ChargerState::R, 10);
            if (t2s_session_active_) {
                emit_session_summary_locked(/*is_domestic=*/false, now);
                t2s_session_active_ = false;
            }
        }
    } else if (is_dom_active_charge(state_)) {
        if (cci_[0] >= 19.2) {
            ++overcurrent_sec_count_;
        } else {
            overcurrent_sec_count_ = 0;
        }
        if (overcurrent_sec_count_ >= 8) {
            overcurrent_sec_count_ = 0;
            dom_contactor_closed_ = false;
            trigger_fault_locked(ChargerState::R, 11);
            if (dom_session_active_) {
                emit_session_summary_locked(/*is_domestic=*/true, now);
                dom_session_active_ = false;
            }
        }
    } else {
        overcurrent_sec_count_ = 0;
    }
}

void Fm6BoardEngine::emit_session_summary_locked(bool is_domestic, std::chrono::steady_clock::time_point now) {
    int charge_s = 0;
    if (session_start_ts_.time_since_epoch().count() > 0 && now > session_start_ts_) {
        charge_s = static_cast<int>(std::chrono::duration_cast<std::chrono::seconds>(now - session_start_ts_).count());
    }
    const int ct_h = charge_s / 3600;
    const int ct_m = (charge_s % 3600) / 60;
    const int ct_s = charge_s % 60;
    const char* plug = is_domestic ? "DOMplug" : "EVplug";
    emit_line_locked("WT:0:0:0:CT:" + std::to_string(ct_h) + ":" + std::to_string(ct_m) + ":" + std::to_string(ct_s) +
                     ":" + plug + ":" + format_float2(session_last_power_w_) + ":0.00:");
    if (supervisor_mode_ && rfid_enabled_ && !rfid_inhibit_unlock_) {
        reset_badge_locked();
        rfida_ = 2;
        emit_line_locked("RFIDAF:2");
    }
    session_start_ts_ = {};
    session_last_power_w_ = 0.0;
}

void Fm6BoardEngine::emit_telemetry_locked() {
    // 1 Hz charge current and external RS485 meter telemetry frames
    if (is_t2s_active_charge(state_) || is_dom_active_charge(state_)) {
        if (!cph_logged_) {
            emit_line_locked(
                std::string("CPh:") +
                (topo_.three_phase && !single_phase_detected_ && is_t2s_active_charge(state_) ? "Tri" : "Mono"));
            cph_logged_ = true;
            cph_sec_count_ = 0;
        }
        if (++cph_sec_count_ >= 60) {
            cph_logged_ = false;
            cph_sec_count_ = 0;
        }
        if (topo_.three_phase) {
            emit_line_locked("CCI:" + format_float2(cci_[0]) + ";" + format_float2(cci_[1]) + ";" +
                             format_float2(cci_[2]));
        } else {
            emit_line_locked("CCI:" + format_float2(cci_[0]));
        }
    }

    if (modbus_ema_) {
        emit_line_locked("Freq:50.00");
        if (topo_.three_phase) {
            const double v = config_.nominal_voltage_v;
            const double u = v * 1.73205;
            emit_line_locked("Volt:" + format_float2(v) + ";" + format_float2(v) + ";" + format_float2(v) + ";" +
                             format_float2(u) + ";" + format_float2(u) + ";" + format_float2(u));
        } else {
            emit_line_locked("Volt:" + format_float2(config_.nominal_voltage_v));
        }

        if (modbus_dlma_) {
            emit_line_locked("DLMCI:" + format_float2(dlmci_[0]) + ";" + format_float2(dlmci_[1]) + ";" +
                             format_float2(dlmci_[2]));
        }

        emit_line_locked("Ener:" + format_float2(energy_wh_) + ";0.00;" + format_float2(energy_varh_) + ";0.00");

        if (topo_.three_phase) {
            const double p1 = (modbus_dlma_ ? dlmci_[0] : cci_[0]) * config_.nominal_voltage_v;
            const double p2 = (modbus_dlma_ ? dlmci_[1] : cci_[1]) * config_.nominal_voltage_v;
            const double p3 = (modbus_dlma_ ? dlmci_[2] : cci_[2]) * config_.nominal_voltage_v;
            emit_line_locked("MP:" + format_float2(p1) + ";0.00;" + format_float2(p1) + ";" + format_float2(p2) +
                             ";0.00;" + format_float2(p2) + ";" + format_float2(p3) + ";0.00;" + format_float2(p3));
        } else {
            const double p1 = (modbus_dlma_ ? dlmci_[0] : cci_[0]) * config_.nominal_voltage_v;
            emit_line_locked("MP:" + format_float2(p1) + ";0.00;" + format_float2(p1));
        }
    }
}

void Fm6BoardEngine::tick(std::chrono::steady_clock::time_point now) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (in_bootloader_ || !usb_attached_) {
        last_physics_ts_ = now;
        last_1s_ts_ = now;
        return;
    }

    const double dt_s = std::chrono::duration<double>(now - last_physics_ts_).count();
    last_physics_ts_ = now;
    update_currents_and_energy_locked(dt_s);

    if (pending_rfid_reject_feedback_ && now >= rfid_reject_feedback_at_) {
        pending_rfid_reject_feedback_ = false;
        emit_line_locked("RFIDAF:2");
    }

    step_fsm_locked(now);

    if (std::chrono::duration_cast<std::chrono::milliseconds>(now - last_1s_ts_).count() >= 1000) {
        last_1s_ts_ = now;
        check_overcurrent_1s_locked(now);
        emit_telemetry_locked();
    }
}

void Fm6BoardEngine::emit_telemetry_now() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (in_bootloader_ || !usb_attached_) {
        return;
    }
    const auto now = std::chrono::steady_clock::now();
    const double dt_s = std::chrono::duration<double>(now - last_physics_ts_).count();
    last_physics_ts_ = now;
    update_currents_and_energy_locked(dt_s);
    check_overcurrent_1s_locked(now);
    emit_telemetry_locked();
}

void Fm6BoardEngine::plug_t2s(int pp_ampacity) {
    std::lock_guard<std::mutex> lock(mutex_);
    pp_ampacity_ = pp_ampacity;
    cp_voltage_ = 9;
    recompute_cc_locked(/*emit_cc=*/false);
    step_fsm_locked(std::chrono::steady_clock::now());
}

void Fm6BoardEngine::ev_request_charge() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (cp_voltage_ == 12) {
        return;
    }
    cp_voltage_ = 6;
    step_fsm_locked(std::chrono::steady_clock::now());
}

void Fm6BoardEngine::ev_suspend_charge() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (cp_voltage_ == 12) {
        return;
    }
    cp_voltage_ = 9;
    step_fsm_locked(std::chrono::steady_clock::now());
}

void Fm6BoardEngine::ev_request_ventilation() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (cp_voltage_ == 12) {
        return;
    }
    cp_voltage_ = 3;
    step_fsm_locked(std::chrono::steady_clock::now());
}

void Fm6BoardEngine::unplug_t2s() {
    std::lock_guard<std::mutex> lock(mutex_);
    cp_voltage_ = 12;
    pp_ampacity_ = 0;
    step_fsm_locked(std::chrono::steady_clock::now());
}

void Fm6BoardEngine::plug_dom() {
    std::lock_guard<std::mutex> lock(mutex_);
    dom_present_ = true;
    step_fsm_locked(std::chrono::steady_clock::now());
}

void Fm6BoardEngine::unplug_dom() {
    std::lock_guard<std::mutex> lock(mutex_);
    dom_present_ = false;
    step_fsm_locked(std::chrono::steady_clock::now());
}

void Fm6BoardEngine::set_car_limit_a(double amps) {
    std::lock_guard<std::mutex> lock(mutex_);
    car_limit_a_ = std::max(0.0, amps);
}

void Fm6BoardEngine::set_forced_draw_a(std::optional<double> amps) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (amps.has_value()) {
        forced_draw_a_ = std::max(0.0, *amps);
    } else {
        forced_draw_a_.reset();
    }
}

void Fm6BoardEngine::press_stop_button() {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto now = std::chrono::steady_clock::now();
    if (rfid_enabled_) {
        if (ocpp_mode_) {
            if (ocpp_pac_ && (ev_plugged_ || dom_present_)) {
                emit_line_locked(state_ == ChargerState::A ? "OCPPPAC:1" : "OCPPPAC:0");
            }
            emit_line_locked("OCPP count: 15000");
        }
        return;
    }
    if (state_ == ChargerState::C || state_ == ChargerState::D || state_ == ChargerState::E ||
        state_ == ChargerState::I || state_ == ChargerState::J) {
        emit_line_locked("SBF:0");
        if (is_t2s_active_charge(state_)) {
            t2s_contactor_closed_ = false;
            emit_line_locked("State:W");
        }
        cable_locked_ = false;
        t2s_session_active_ = false;
        state_ = ChargerState::M;
        emit_line_locked("State:M");
        if (!rfid_enabled_ || rfida_ != 1) {
            enter_state_a_locked(now);
        }
    } else if (state_ == ChargerState::F || state_ == ChargerState::G || state_ == ChargerState::H) {
        emit_line_locked("SBF:0");
        dom_contactor_closed_ = false;
        dom_session_active_ = false;
        state_ = ChargerState::P;
        emit_line_locked("State:P");
    }
}

void Fm6BoardEngine::inject_fault(int code, std::optional<ChargerState> target_state) {
    std::lock_guard<std::mutex> lock(mutex_);
    ChargerState st = ChargerState::R;
    if (target_state.has_value()) {
        st = *target_state;
    } else if (code == 4 || code == 7 || code == 15) {
        st = ChargerState::S;
    } else if (code == 3) {
        st = ChargerState::T;
        cp_voltage_ = 0;
    } else if (code == 12) {
        st = ChargerState::V;
    }
    trigger_fault_locked(st, code);
}

void Fm6BoardEngine::clear_fault() {
    std::lock_guard<std::mutex> lock(mutex_);
    error_code_ = 0;
    if (cp_voltage_ == 0) {
        cp_voltage_ = 12;
        pp_ampacity_ = 0;
    }
    emit_line_locked("E:0000");
    if (state_ == ChargerState::R || state_ == ChargerState::S || state_ == ChargerState::T ||
        state_ == ChargerState::U || state_ == ChargerState::V) {
        enter_state_a_locked(std::chrono::steady_clock::now());
    }
}

void Fm6BoardEngine::inject_residual_rfidaf2_next_lp() {
    std::lock_guard<std::mutex> lock(mutex_);
    emit_residual_rfidaf2_next_lp_ = true;
}

void Fm6BoardEngine::set_fault_flags(const FaultInjectionFlags& flags) {
    std::lock_guard<std::mutex> lock(mutex_);
    fault_flags_ = flags;
}

void Fm6BoardEngine::reboot() {
    std::lock_guard<std::mutex> lock(mutex_);
    emit_line_locked("State:X");
    reset_ram_from_eeprom_locked(/*emit_prompt=*/true);
}

void Fm6BoardEngine::enter_bootloader() {
    std::lock_guard<std::mutex> lock(mutex_);
    in_bootloader_ = true;
    bootloader_buf_.clear();
}

void Fm6BoardEngine::set_usb_attached(bool attached) {
    std::lock_guard<std::mutex> lock(mutex_);
    usb_attached_ = attached;
}

BoardSnapshot Fm6BoardEngine::snapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    BoardSnapshot s{};
    s.reference = config_.reference;
    s.serial_number = config_.serial_number;
    s.side = config_.side;
    s.state = state_;
    s.cp_voltage = cp_voltage_;
    s.pp_ampacity = pp_ampacity_;
    s.dom_present = dom_present_;
    s.cable_locked = cable_locked_;
    s.t2s_contactor_closed = t2s_contactor_closed_;
    s.dom_contactor_closed = dom_contactor_closed_;
    s.in_bootloader = in_bootloader_;
    s.usb_attached = usb_attached_;
    s.fm = fm_;
    s.fm_eeprom = fm_eeprom_;
    s.bt_enabled = bt_enabled_;
    s.rfid_enabled = rfid_enabled_;
    s.rfid_usage_mode = rfid_usage_mode_;
    s.rfida = rfida_;
    s.badge_read = badge_read_;
    s.badge_anim = badge_anim_;
    s.badge_pending = badge_pending_;
    s.badge_accepted = badge_accepted_;
    s.t2c_enabled = t2c_enabled_;
    s.dom_enabled = dom_enabled_;
    s.t2s_charge_auth = t2s_charge_auth_;
    s.dom_charge_auth = dom_charge_auth_;
    s.modbus_ema = modbus_ema_;
    s.modbus_dlma = modbus_dlma_;
    s.modbus_baud_index = modbus_baud_index_;
    s.modbus_parity = modbus_parity_;
    s.ocpp_pac = ocpp_pac_;
    s.ccs = ccs_;
    s.ccel = ccel_;
    s.ccco = ccco_;
    s.cc = cc_;
    s.three_phase = topo_.three_phase;
    s.error_code = error_code_;
    s.eeprom_writes = eeprom_writes_;
    s.cci[0] = cci_[0];
    s.cci[1] = cci_[1];
    s.cci[2] = cci_[2];
    s.energy_wh = energy_wh_;
    s.dlmci[0] = dlmci_[0];
    s.dlmci[1] = dlmci_[1];
    s.dlmci[2] = dlmci_[2];
    s.rx_commands = rx_commands_;
    s.tx_frames = tx_frames_;
    return s;
}

} // namespace greenup::sim
