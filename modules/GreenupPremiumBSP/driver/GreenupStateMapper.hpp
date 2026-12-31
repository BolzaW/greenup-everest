// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "GreenupController.hpp"
#include "GreenupProtocol.hpp"

#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace greenup {

/// Target EVerest interface slot for events and error notifications.
enum class TargetSlot : uint8_t {
    BoardSupport = 0,    ///< `board_support` (Type 2S)
    DomBoardSupport = 1, ///< `dom_board_support` (2P+T Schuko)
    ConnectorLock = 2,   ///< `connector_lock` (T2S motorized lock)
    Powermeter = 3,      ///< `powermeter` (CommunicationFault)
};

/// Logical BSP event emitted toward EVerest (`board_support` or `dom_board_support`).
enum class BspEventKind : uint8_t {
    A = 0,
    B,
    C,
    D,
    E,
    F,
    PowerOn,
    PowerOff,
    Disconnected,
};

/// Proximity Pilot ampacity enum matching `types::board_support_common::Ampacity`.
enum class PpAmpacity : uint8_t {
    None = 0,
    A_13,
    A_20,
    A_32,
    A_63_3ph_70_1ph,
};

/// Concrete error descriptor raised or cleared on a specific EVerest slot.
struct ErrorDescriptor {
    TargetSlot slot{TargetSlot::BoardSupport};
    std::string error_type; ///< e.g. "evse_board_support/MREC17EVSEContactorFault" or "ac_rcd/DC"
    std::string message;
};

/// Abstract side-effect sink invoked outside internal mutex locks.
struct StateMapperActions {
    std::function<void(TargetSlot, BspEventKind)> emit_bsp_event;
    std::function<void(PpAmpacity)> emit_pp_ampacity;
    std::function<void(TargetSlot)> emit_local_stop_request;
    std::function<void(const ErrorDescriptor&)> raise_error;
    std::function<void(const ErrorDescriptor&)> clear_error;
    std::function<void(std::string command, bool coalesce_current)> send_command;
};

/// Pure C++17 state machine & command mapper between Legrand ATmega2560 `FM:6` and EVerest
/// (`board_support`, `dom_board_support`, `connector_lock`, and `auth` LED feedback).
class GreenupStateMapper {
public:
    explicit GreenupStateMapper(StateMapperActions actions, DomSocketMode dom_mode = DomSocketMode::Disabled);

    /// Updates driver configuration/identity after a successful handshake and emits initial hot-boot events.
    void on_connected(const ChargerIdentity& identity);

    /// Marks the serial link disconnected, drops power if active, emits `F`, and raises `CommunicationFault`.
    void on_disconnected(const std::string& reason);

    /// Processes any parsed RX frame emitted by `GreenupController`.
    void on_frame(const ParsedFrame& frame);

    // Commands from `board_support` (`evse_board_support` Type 2S)
    void t2s_enable(bool enabled);
    void t2s_pwm_on(double duty_percent);
    void t2s_cp_state_x1();
    void t2s_cp_state_f();
    void t2s_cp_state_e();
    void t2s_allow_power_on(bool allow);

    // Commands from `connector_lock`
    void t2s_lock();
    void t2s_unlock();

    // Commands from `dom_board_support` (`evse_board_support` 2P+T)
    void dom_enable(bool enabled);
    void dom_pwm_on(double duty_percent);
    void dom_cp_state_x1();
    void dom_cp_state_f();
    void dom_cp_state_e();
    void dom_allow_power_on(bool allow);

    // Feedback from `auth` (`token_validation_status`)
    void on_auth_processing(std::string_view uid);
    void on_auth_accepted(std::string_view uid, bool target_is_this_charger);
    void on_auth_rejected(std::string_view uid);
    void on_auth_cancelled();
    void on_auth_used_to_start(std::string_view uid);
    void on_auth_used_to_stop();

    // Accessors for testing and diagnostics
    ChargerState current_state() const;
    bool t2s_relay_on() const;
    bool dom_relay_on() const;

private:
    struct PendingCallbacks {
        std::vector<std::pair<TargetSlot, BspEventKind>> bsp_events;
        std::optional<PpAmpacity> pp_ampacity;
        std::vector<TargetSlot> local_stops;
        std::vector<ErrorDescriptor> errors_to_raise;
        std::vector<ErrorDescriptor> errors_to_clear;
        std::vector<std::pair<std::string, bool>> commands;
    };

    void flush_callbacks(const PendingCallbacks& cb);
    void handle_state_transition_locked(ChargerState new_state, PendingCallbacks& cb);
    void handle_ocpp_status_locked(OcppStatusKind status, PendingCallbacks& cb);
    void handle_error_code_locked(int code, PendingCallbacks& cb);
    void set_t2s_relay_locked(bool on, PendingCallbacks& cb);
    void set_dom_relay_locked(bool on, PendingCallbacks& cb);
    void emit_t2s_cp_locked(BspEventKind ev, PendingCallbacks& cb);
    void emit_dom_cp_locked(BspEventKind ev, PendingCallbacks& cb);
    void emit_pp_ampacity_locked(PpAmpacity pp, PendingCallbacks& cb);
    void raise_error_locked(TargetSlot slot, const std::string& type, const std::string& msg, PendingCallbacks& cb);
    void clear_error_code_group_locked(PendingCallbacks& cb);
    void clear_state_error_locked(const std::string& type, TargetSlot slot, PendingCallbacks& cb);
    bool badge_sequence_in_flight_locked() const;
    static PpAmpacity map_pp_ampacity(int raw_pp);
    static std::vector<ErrorDescriptor> descriptors_for_error_code(int code);

    StateMapperActions actions_;
    DomSocketMode dom_mode_;

    mutable std::mutex mutex_;
    bool connected_{false};
    ChargerIdentity identity_{};
    ChargerState state_{ChargerState::Disconnected};
    int active_error_code_{0};
    std::vector<ErrorDescriptor> active_code_errors_;
    std::vector<ErrorDescriptor> active_state_errors_;
    bool comm_fault_raised_{false};

    // T2S tracking & command cache
    bool t2s_enabled_{true};
    bool t2s_relay_on_{false};
    std::optional<BspEventKind> last_t2s_cp_;
    std::optional<PpAmpacity> last_pp_ampacity_;
    bool t2s_pwm_running_{false};
    std::optional<double> t2s_cached_duty_;
    bool t2s_allow_power_on_{false};
    bool t2s_preparing_{false};
    bool t2s_badge_armed_{false};
    bool t2s_rfida1_echoed_{false};
    bool t2s_remote_badge_pending_{false};
    bool t2s_preempt_from_dom_pending_{false};
    bool rfid_lp_sent_{false};
    std::optional<int> t2s_pending_amps_;
    std::optional<int> t2s_last_sent_amps_;
    bool t2s_pending_disable_{false};
    bool driver_initiated_t2s_stop_{false};

    // DOM (2P+T) tracking & command cache
    bool dom_enabled_{false};
    bool dom_relay_on_{false};
    std::optional<BspEventKind> last_dom_cp_;
    bool dom_pwm_running_{false};
    std::optional<double> dom_cached_duty_;
    bool dom_allow_power_on_{false};
    bool dom_preparing_{false};
    bool dom_remote_badge_pending_{false};
    bool dom_pending_disable_{false};
    bool driver_initiated_dom_stop_{false};
};

} // namespace greenup
