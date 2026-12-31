// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "GreenupProtocol.hpp"

#include <chrono>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace greenup::sim {

/// Fault injection flags simulating ATmega2560 hardware fault checks.
struct FaultInjectionFlags {
    bool lock_jam{false};             ///< Causes `E:0001` on lock() or `E:0002` on unlock()
    bool contactor_weld{false};       ///< Causes `E:0007` + `State:S` when opening the T2S contactor
    bool contactor_close_fail{false}; ///< Causes `E:0008` + `State:R` when closing the T2S contactor
    bool rcd_selftest_fail{false};    ///< Causes `E:0015` + `State:S` during the pre-charge 6 mA DC RCD self-test
    bool diode_fault{false};          ///< Causes `E:0009` + `State:R` in `State:C`
};

/// Configuration for `Fm6BoardEngine`.
struct BoardConfig {
    std::string reference{"058001"};
    std::string software_version{"V01.19.02"};
    std::string hardware_version{"V02.01.00"};
    std::string serial_number{"123456"};
    int side{49};      ///< 49 = Right, 48 = Left
    int ccs{32};       ///< DIP switch max current (16, 20, 25, 32)
    int ccel{32};      ///< EEPROM calendar/limit current
    int initial_fm{6}; ///< Initial functioning mode (1, 2, 4, 5, 6)
    bool bt_enabled{false};
    bool modbus_ema{false};
    bool modbus_dlma{false};
    int modbus_baud_index{4}; ///< EEPROM RS485 baud index (`4` = 19200 bps Legrand default)
    int modbus_parity{1};     ///< EEPROM RS485 parity (`0` = none, `1` = even default, `2` = odd)
    bool t2c_enabled{true};
    bool dom_enabled{false};
    bool start_in_bootloader{false};
    int initial_error_code{0};
    int initial_cp_voltage{12};
    int initial_pp_ampacity{0};
    bool initial_dom_present{false};
    double nominal_voltage_v{230.0};
    double car_limit_a{32.0};                  ///< Simulated EV onboard charger max draw per phase
    double car_tau_s{0.0};                     ///< Optional EV OBC ramp-down time constant in seconds (0 = instant)
    bool car_single_phase{false};              ///< Simulate a 1-phase EV plugged on a 3-phase charger
    double grid_base_load_a[3]{8.5, 4.0, 3.2}; ///< Background building load for DLMCI when modbus_dlma=1
    int ocppcto_ms{30000};
    int ramp_w_ms{50};           ///< State:W ramp duration (50 ms fast mode, 6100 ms real FW)
    int rfid_reject_delay_ms{0}; ///< Optional delay between RFIDA:0 echo and RFIDAF:2 (0 = instant)
};

/// Snapshot of the simulated ATmega2560 state for REPL dashboard and automated E2E assertions.
struct BoardSnapshot {
    std::string reference;
    std::string serial_number;
    int side{49};
    ChargerState state{ChargerState::A};
    int cp_voltage{12};
    int pp_ampacity{0};
    bool dom_present{false};
    bool cable_locked{false};
    bool t2s_contactor_closed{false};
    bool dom_contactor_closed{false};
    bool in_bootloader{false};
    bool usb_attached{true};

    int fm{6};
    int fm_eeprom{6};
    bool bt_enabled{false};
    bool rfid_enabled{true};
    bool rfid_usage_mode{true};
    int rfida{2};
    bool badge_read{false};
    bool badge_anim{false};
    bool badge_pending{false};
    bool badge_accepted{false};
    bool t2c_enabled{true};
    bool dom_enabled{false};
    bool t2s_charge_auth{false};
    bool dom_charge_auth{false};
    bool modbus_ema{false};
    bool modbus_dlma{false};
    int modbus_baud_index{4};
    int modbus_parity{1};
    bool ocpp_pac{false};

    int ccs{32};
    int ccel{32};
    int ccco{32};
    int cc{32};
    bool three_phase{false};
    int error_code{0};
    int eeprom_writes{0};

    double cci[3]{0.0, 0.0, 0.0};
    double energy_wh{0.0};
    double dlmci[3]{0.0, 0.0, 0.0};

    std::vector<std::string> rx_commands;
    std::vector<std::string> tx_frames;
};

/// ATmega2560 `FM:6` state-machine and UART protocol simulation engine.
class Fm6BoardEngine {
public:
    using TxLineCallback = std::function<void(const std::string& line)>;
    using TxRawCallback = std::function<void(const uint8_t* data, size_t len)>;

    explicit Fm6BoardEngine(BoardConfig config = {});

    void set_callbacks(TxLineCallback on_tx_line, TxRawCallback on_tx_raw);

    /// Handles raw bytes arriving from the host (`GreenupController`).
    void feed_bytes(const uint8_t* data, size_t len);

    /// Handles a complete supervisor ASCII command line (without trailing `\r`/`\n`).
    void process_command(const std::string& cmd_line);

    /// Periodic 1 Hz / timer tick (State:W ramp, OCPPPCTO timeout, energy integration, 1 Hz telemetry).
    void tick(std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now());

    /// Forces an immediate 1 Hz telemetry burst (`CPh:`, `CCI:`, and MID `Freq`/`Volt`/`DLMCI`/`Ener`/`MP`).
    void emit_telemetry_now();

    // Physical environment / user actions
    void plug_t2s(int pp_ampacity = 32);
    void ev_request_charge();      ///< CP -> 6V (S2 closed)
    void ev_suspend_charge();      ///< CP -> 9V (S2 opened while plugged)
    void ev_request_ventilation(); ///< CP -> 3V (State:N)
    void unplug_t2s();             ///< CP -> 12V, PP -> 0
    void plug_dom();
    void unplug_dom();
    void set_car_limit_a(double amps);
    void set_forced_draw_a(std::optional<double> amps); ///< Override drawn current (e.g. overcurrent fault tests)
    void press_stop_button();
    void inject_fault(int code, std::optional<ChargerState> target_state = std::nullopt);
    void clear_fault();
    void inject_residual_rfidaf2_next_lp();
    void set_fault_flags(const FaultInjectionFlags& flags);
    void reboot();
    void enter_bootloader();
    void set_usb_attached(bool attached);

    BoardSnapshot snapshot() const;

private:
    void reset_ram_from_eeprom_locked(bool emit_prompt);
    void update_ev_plugged_locked();
    void step_fsm_locked(std::chrono::steady_clock::time_point now);
    void enter_state_a_locked(std::chrono::steady_clock::time_point now);
    void emit_ocpp_status_if_changed_locked(bool force = false);
    void close_t2s_finish_locked(std::chrono::steady_clock::time_point now);
    void close_t2s_during_charge_locked(std::chrono::steady_clock::time_point now);
    void close_dom_contactor_locked(std::chrono::steady_clock::time_point now);
    void recompute_cc_locked(bool emit_cc);
    void update_currents_and_energy_locked(double dt_s);
    void check_overcurrent_1s_locked(std::chrono::steady_clock::time_point now);
    void emit_telemetry_locked();
    void emit_session_summary_locked(bool is_domestic, std::chrono::steady_clock::time_point now);
    void emit_line_locked(const std::string& line);
    void handle_query_locked(const std::string& q, std::chrono::steady_clock::time_point now);
    void reset_badge_locked();
    void trigger_fault_locked(ChargerState fault_state, int code);
    void complete_state_w_locked(std::chrono::steady_clock::time_point now);

    BoardConfig config_;
    ProductTopology topo_{};
    TxLineCallback on_tx_line_;
    TxRawCallback on_tx_raw_;

    mutable std::mutex mutex_;
    std::string rx_line_buf_;
    std::vector<uint8_t> bootloader_buf_;

    bool usb_attached_{true};
    bool in_bootloader_{false};

    // EEPROM-backed settings
    int fm_eeprom_{6};
    int ccel_{32};
    bool bt_enabled_{false};
    bool modbus_ema_{false};
    bool modbus_dlma_{false};
    int modbus_baud_index_{4};
    int modbus_parity_{1};
    int eeprom_writes_{0};

    // Volatile RAM runtime registers
    bool supervisor_mode_{true};
    int initialized_{0};
    int fm_{6};
    bool ocpp_mode_{true};
    bool rfid_enabled_{true};
    bool rfid_usage_mode_{true};
    bool ocpp_pac_{false};
    int rfida_{2};
    bool rfid_inhibit_unlock_{false};
    bool badge_read_{false};
    bool badge_anim_{false};
    bool badge_pending_{false};
    bool badge_accepted_{false};
    bool waiting_for_badge_t2s_{false};
    bool waiting_for_badge_dom_{false};
    std::chrono::steady_clock::time_point badge_time_{};
    bool pending_rfid_reject_feedback_{false};
    bool emit_residual_rfidaf2_next_lp_{false};
    std::chrono::steady_clock::time_point rfid_reject_feedback_at_{};
    int ocppcto_ms_{30000};

    bool t2c_enabled_{true};
    bool dom_enabled_{false};
    bool t2s_charge_auth_{false};
    bool dom_charge_auth_{false};

    int ccs_{32};
    int ccco_{32};
    int cc_{32};
    bool cp_direct_request_{false};

    ChargerState state_{ChargerState::A};
    int cp_voltage_{12};
    int pp_ampacity_{0};
    bool ev_plugged_{false};
    bool dom_present_{false};
    bool cable_locked_{false};
    bool t2s_contactor_closed_{false};
    bool dom_contactor_closed_{false};
    bool t2s_session_active_{false};
    bool dom_session_active_{false};
    bool t2s_switch_pending_{true};
    bool cph_logged_{false};
    int cph_sec_count_{0};
    std::chrono::steady_clock::time_point session_start_ts_{};
    double session_last_power_w_{0.0};
    int error_code_{0};
    bool auto_clear_state_r_{false};
    int overcurrent_sec_count_{0};
    bool single_phase_detected_{true};
    std::string last_ocpp_status_;

    // Transient State:W ramp tracking
    enum class RampPurpose : uint8_t {
        None = 0,
        PauseToB,
        StopToFinish,
        UnlockToA,
        VentilationToN,
    };
    RampPurpose ramp_purpose_{RampPurpose::None};
    std::chrono::steady_clock::time_point ramp_start_{};

    FaultInjectionFlags fault_flags_{};

    // Physics / telemetry state
    double car_limit_a_{32.0};
    std::optional<double> forced_draw_a_;
    double cci_[3]{0.0, 0.0, 0.0};
    double dlmci_[3]{0.0, 0.0, 0.0};
    double energy_wh_{0.0};
    double energy_varh_{0.0};
    std::chrono::steady_clock::time_point last_physics_ts_{};
    std::chrono::steady_clock::time_point last_1s_ts_{};

    std::vector<std::string> rx_commands_;
    std::vector<std::string> tx_frames_;
};

} // namespace greenup::sim
