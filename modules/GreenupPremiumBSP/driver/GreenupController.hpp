// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "GreenupProtocol.hpp"
#include "GreenupSerialTransport.hpp"

#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <future>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace greenup {

/// Log severity passed to the injectable logger (keeps `libgreenup_driver` EVerest-free).
enum class LogLevel : uint8_t {
    Verbose = 0,
    Debug,
    Info,
    Warning,
    Error,
};

using LogCallback = std::function<void(LogLevel, const std::string&)>;

/// Runtime configuration for `GreenupController`.
struct ControllerConfig {
    std::string serial_port{"/dev/ttyUSB0"};
    std::vector<std::string> candidate_ports_override;
    TargetSideFilter target_side{TargetSideFilter::Auto};
    int baud_rate{115200};
    int min_current_A{8};
    bool three_phase_fallback{false};
    DomSocketMode dom_socket_mode{DomSocketMode::Disabled};
    int ocpp_connection_timeout_s{30};
    bool disable_bluetooth{true};
    bool enable_front_button_ocpp{false};
    ModbusMeterMode modbus_meter_mode{ModbusMeterMode::Auto};
    ModbusBaudRate modbus_baud_rate{ModbusBaudRate::Auto};
    ModbusParity modbus_parity{ModbusParity::Auto};

    // Timing parameters (overridable in unit tests for fast deterministic execution)
    int command_timeout_ms{1500};
    int unlock_timeout_ms{8000};
    int bootloader_wait_ms{2000};
    int keepalive_interval_ms{5000};
    int reconnect_delay_ms{1500};
    int max_missed_pongs{3};

    /// Minimum interval between intermediate Smart Charging step-down `CC:` commands while charging
    /// (`0` disables ramping and sends target current immediately; recommended `1500` ms in production
    /// to stay below the ATmega 1.2x overcurrent threshold while slow EV OBCs ramp down).
    int smart_charging_ramp_step_ms{0};

    /// Delay before issuing `Reset` when stuck in recoverable `State:R` (e.g. `E:0010`/`E:0011`/`E:0008`/`E:0002`,
    /// excluding auto-clearing `E:0001`/`E:0009` and never applied to critical `State:S`). `0` disables auto-reset.
    int state_r_auto_reset_delay_ms{0};

    /// Maximum consecutive `State:R` auto-resets before latching until the board returns cleanly to `State:A`
    /// (`E:0000`).
    int state_r_max_auto_resets{3};
};

/// Identity and initial state snapshot populated at the end of the 15-step FM:6 handshake.
struct ChargerIdentity {
    std::string device_path;
    std::string software_version;
    std::string hardware_version;
    std::string reference;
    std::string serial_number;
    ChargerSide side{ChargerSide::Unknown};
    ProductTopology topology{};
    int hardware_max_current_A{32};
    int min_safe_current_A{8};
    bool three_phase{false};
    bool modbus_ema{false};
    bool modbus_dlma{false};
    int modbus_baud_index{-1};
    int modbus_parity{-1};
    bool bluetooth_enabled{false};
    int functioning_mode{0};
    bool rfid_enabled{false};
    bool rfid_usage_mode{false};
    bool ocpp_front_button_enabled{false};
    bool t2s_enabled{false};
    bool dom_enabled{false};

    // Hot-boot resync snapshot (Step 15: E?, State?, PP?, CP?, DOM?)
    ChargerState initial_state{ChargerState::Unknown};
    int initial_error_code{0};
    int initial_cp_voltage{12};
    int initial_pp_ampacity{0};
    bool initial_dom_present{false};
    OcppStatusKind synthesized_ocpp_status{OcppStatusKind::Unknown};
};

/// Event callbacks invoked by `GreenupController` from its I/O thread.
struct ControllerCallbacks {
    std::function<void(const ChargerIdentity&)> on_connected;
    std::function<void(const std::string& reason)> on_disconnected;
    std::function<void(const ParsedFrame&)> on_frame;
    LogCallback on_log;
};

/// Thread-safe supervisor for a single Legrand ATmega2560 power board in Pro `FM:6` mode.
class GreenupController {
public:
    GreenupController(ControllerConfig config, ControllerCallbacks callbacks);
    ~GreenupController();

    GreenupController(const GreenupController&) = delete;
    GreenupController& operator=(const GreenupController&) = delete;

    /// Starts the background I/O & connection management thread.
    void start();

    /// Stops the background thread and closes the serial port.
    void stop();

    /// Returns true once the 15-step FM:6 handshake has succeeded and the link is alive.
    bool is_connected() const {
        return connected_.load();
    }

    /// Returns the last negotiated charger identity (thread-safe copy).
    ChargerIdentity identity() const;

    /// Enqueues a raw ATmega command (non-blocking).
    /// When `coalesce_current` is true, replaces any previously queued `CC:` command.
    bool enqueue_command(std::string command, bool coalesce_current = false);

    /// Sends a command and waits for a reply matching `expected_reply` (blocking).
    /// Returns `std::nullopt` on timeout, disconnect, or shutdown.
    std::optional<ParsedFrame> send_command_sync(std::string command, FrameType expected_reply, int timeout_ms = -1);

    // High-level Pro FM:6 RAM commands (zero EEPROM wear)
    bool set_current_limit(int amps);
    bool set_charge_authorization(bool authorized);
    bool set_t2s_enabled(bool enabled);
    bool set_dom_enabled(bool enabled);
    bool send_rfid_processing(std::string_view uid);
    bool send_rfid_accepted(std::string_view uid);
    bool send_rfid_rejected(std::string_view uid);
    bool send_rfid_cancel();
    bool send_rfid_remote_start();
    bool send_stop_and_release_transaction();
    bool send_unlock();
    bool send_reset();

private:
    struct QueuedCommand {
        std::string command;
        bool is_current_setpoint{false};
        std::optional<FrameType> expected_reply;
        int timeout_ms{0};
        std::shared_ptr<std::promise<std::optional<ParsedFrame>>> promise;
    };

    void io_loop();
    bool connect_and_handshake(ChargerIdentity& out_identity, size_t attempt);
    bool probe_and_handshake_port(const std::string& port, ChargerIdentity& out_identity);
    bool enter_raspberry_pi_mode(bool& recovered_from_bootloader);
    std::optional<ParsedFrame> query_during_handshake(std::string_view command, FrameType expected_type, int timeout_ms,
                                                      bool& disconnected_out);
    void run_connected_loop();
    void dispatch_frame(const ParsedFrame& frame);
    void fail_all_pending_commands();
    bool sleep_interruptible(int duration_ms);
    void log(LogLevel level, const std::string& message) const;

    ControllerConfig config_;
    ControllerCallbacks callbacks_;
    GreenupSerialTransport transport_;

    std::atomic<bool> running_{false};
    std::atomic<bool> stop_requested_{false};
    std::atomic<bool> connected_{false};
    std::thread io_thread_;

    mutable std::mutex identity_mutex_;
    ChargerIdentity identity_{};

    std::mutex queue_mutex_;
    std::condition_variable queue_cv_;
    std::deque<QueuedCommand> tx_queue_;
    int consecutive_state_r_auto_resets_{0};
};

} // namespace greenup
