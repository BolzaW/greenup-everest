// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "GreenupProtocol.hpp"

#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace greenup::test {

/// Configuration for the lightweight ATmega2560 `FM:6` PTY simulator.
struct SimulatorConfig {
    std::string software_version{"V01.19.02"};
    std::string hardware_version{"V02.01.00"};
    std::string reference{"059044"};      ///< 1P 32A Metal Pro 2-point with 2P+T
    std::string serial_number{"123456"};
    int side{49};                         ///< 49 = Right, 48 = Left
    int ccs{32};
    int ccel{32};
    int fm{6};
    bool bt_enabled{false};
    bool modbus_ema{false};
    bool modbus_dlma{false};
    bool rfid_enabled{false};
    bool rfid_usage_mode{false};
    bool t2c_enabled{true};
    bool dom_enabled{false};
    int ocppcto_ms{30000};
    ChargerState initial_state{ChargerState::A};
    int initial_error_code{0};
    int initial_cp_voltage{12};
    int initial_pp_ampacity{0};
    bool initial_dom_present{false};
    bool start_in_bootloader{false};
    bool auto_transition_to_charging{true};  ///< On CAUOK in State:B, transition C -> E
};

/// Lightweight POSIX PTY simulator emulating a Legrand ATmega2560 board in `FM:6`.
class AtmegaFm6Simulator {
public:
    explicit AtmegaFm6Simulator(SimulatorConfig config = {});
    ~AtmegaFm6Simulator();

    AtmegaFm6Simulator(const AtmegaFm6Simulator&) = delete;
    AtmegaFm6Simulator& operator=(const AtmegaFm6Simulator&) = delete;

    /// Opens the PTY pair and starts the simulator thread.
    bool start();

    /// Stops the simulator thread and closes the PTY fds.
    void stop();

    /// Path to the slave PTY (`/dev/pts/X`) to pass to `GreenupController` / `GreenupSerialTransport`.
    const std::string& slave_path() const { return slave_path_; }

    /// Injects an unsolicited raw line into the serial stream (appends `\r\n`).
    void send_unsolicited_line(const std::string& line);

    /// Simulates plugging a T2S cable in `FM:6` (anti-sequestration: stays in State:A unlocked, emits Preparing-T2S).
    void simulate_t2s_plug_in(int pp_ampacity = 32);

    /// Simulates plugging a 2P+T domestic plug in `FM:6` (stays in State:A, emits Preparing-DOM).
    void simulate_dom_plug_in();

    /// Simulates EV suspending charge (`State:E` -> `State:I`).
    void simulate_ev_suspend();

    /// Simulates a hardware fault (`E:xxxx` + `State:R/S/T/U`).
    void simulate_fault(ChargerState fault_state, int error_code);

    /// Simulates ATmega reboot (`State:X` then `RaspberryPi?`).
    void simulate_reboot();

    /// Emits a 1 Hz telemetry burst (`CCI:` + optional MID `Ener:`/`Volt:`/`Freq:`/`MP:`/`DLMCI:`).
    void emit_telemetry_burst();

    // Inspection helpers for assertions
    std::vector<std::string> received_commands() const;
    int eeprom_write_count() const;
    bool cable_locked() const;
    bool in_bootloader() const;
    ChargerState current_state() const;
    int current_setpoint_A() const;
    bool charge_authorized() const;
    int fm_eeprom() const;
    int ccel_value() const;
    bool badge_read() const;
    bool badge_anim() const;

private:
    void run_loop();
    void handle_command(const std::string& cmd_line);
    void write_line_locked(const std::string& line);
    void write_raw_bytes(const uint8_t* data, size_t len);

    SimulatorConfig config_;
    int master_fd_{-1};
    int slave_fd_{-1};
    std::string slave_path_;

    std::atomic<bool> running_{false};
    std::thread thread_;

    mutable std::mutex state_mutex_;
    bool in_bootloader_{false};
    int fm_{6};
    int fm_eeprom_{6};
    bool bt_enabled_{false};
    int ccel_{32};
    bool modbus_ema_{false};
    bool modbus_dlma_{false};
    bool rfid_enabled_{false};
    bool rfid_usage_mode_{false};
    bool t2c_enabled_{true};
    bool dom_enabled_{false};
    int ocppcto_ms_{30000};
    ChargerState state_{ChargerState::A};
    int error_code_{0};
    int cp_voltage_{12};
    int pp_ampacity_{0};
    bool dom_present_{false};
    bool badge_read_{false};
    bool badge_anim_{false};
    bool badge_accepted_{false};
    bool cable_locked_{false};
    bool cau_{false};
    int cc_amps_{16};
    int eeprom_writes_{0};
    std::vector<std::string> rx_commands_;
};

}  // namespace greenup::test
