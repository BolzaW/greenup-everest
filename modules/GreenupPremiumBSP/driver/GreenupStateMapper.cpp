// SPDX-License-Identifier: Apache-2.0

#include "GreenupStateMapper.hpp"

#include <algorithm>

namespace greenup {

namespace {

bool is_t2s_locked_state(ChargerState st) {
    return st == ChargerState::B || st == ChargerState::C || st == ChargerState::D || st == ChargerState::E ||
           st == ChargerState::I || st == ChargerState::J || st == ChargerState::K;
}

bool is_t2s_energized_state(ChargerState st) {
    return st == ChargerState::D || st == ChargerState::E;
}

bool is_dom_energized_state(ChargerState st) {
    return st == ChargerState::G || st == ChargerState::H;
}

bool is_dom_active_state(ChargerState st) {
    return st == ChargerState::F || st == ChargerState::G || st == ChargerState::H;
}

bool is_fault_state(ChargerState st) {
    return st == ChargerState::R || st == ChargerState::S || st == ChargerState::T || st == ChargerState::U ||
           st == ChargerState::V;
}

} // namespace

GreenupStateMapper::GreenupStateMapper(StateMapperActions actions, DomSocketMode dom_mode) :
    actions_(std::move(actions)), dom_mode_(dom_mode) {
    dom_enabled_ = (dom_mode_ == DomSocketMode::Evse || dom_mode_ == DomSocketMode::Unmanaged);
}

ChargerState GreenupStateMapper::current_state() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return state_;
}

bool GreenupStateMapper::t2s_relay_on() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return t2s_relay_on_;
}

bool GreenupStateMapper::dom_relay_on() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return dom_relay_on_;
}

PpAmpacity GreenupStateMapper::map_pp_ampacity(int raw_pp) {
    switch (raw_pp) {
    case 13:
        return PpAmpacity::A_13;
    case 20:
        return PpAmpacity::A_20;
    case 32:
        return PpAmpacity::A_32;
    case 63:
    case 70:
        return PpAmpacity::A_63_3ph_70_1ph;
    default:
        return PpAmpacity::None;
    }
}

std::vector<ErrorDescriptor> GreenupStateMapper::descriptors_for_error_code(int code) {
    switch (code) {
    case 1:
        return {
            {TargetSlot::BoardSupport, "evse_board_support/MREC20PartialInsertion",
             "T2S connector lock failed to engage (E:0001)"},
            {TargetSlot::ConnectorLock, "connector_lock/ConnectorLockFailedLock", "T2S motor lock failed (E:0001)"},
            {TargetSlot::ConnectorLock, "connector_lock/MREC1ConnectorLockFailure",
             "T2S connector lock failure (E:0001)"},
        };
    case 2:
        return {
            {TargetSlot::BoardSupport, "evse_board_support/MREC25BrokenLatch",
             "T2S connector lock failed to unlock (E:0002)"},
            {TargetSlot::ConnectorLock, "connector_lock/ConnectorLockFailedUnlock", "T2S motor unlock failed (E:0002)"},
            {TargetSlot::ConnectorLock, "connector_lock/MREC1ConnectorLockFailure",
             "T2S connector unlock failure (E:0002)"},
        };
    case 3:
        return {
            {TargetSlot::BoardSupport, "evse_board_support/MREC14PilotFault",
             "Control Pilot short-circuit 0V detected (E:0003)"},
        };
    case 4:
        return {
            {TargetSlot::BoardSupport, "evse_board_support/MREC14PilotFault",
             "Internal Control Pilot hardware fault (E:0004)"},
            {TargetSlot::BoardSupport, "evse_board_support/PermanentFault",
             "Latched Control Pilot internal fault (E:0004)"},
        };
    case 5:
        return {
            {TargetSlot::DomBoardSupport, "evse_board_support/MREC17EVSEContactorFault",
             "Domestic 2P+T contactor welded/open failure (E:0005)"},
        };
    case 6:
        return {
            {TargetSlot::DomBoardSupport, "evse_board_support/MREC17EVSEContactorFault",
             "Domestic 2P+T contactor close failure (E:0006)"},
        };
    case 7:
        return {
            {TargetSlot::BoardSupport, "evse_board_support/MREC17EVSEContactorFault",
             "T2S contactor welded / failed to open, MX tripped (E:0007)"},
            {TargetSlot::BoardSupport, "evse_board_support/MREC24ConnectorVoltageHigh",
             "Voltage detected on open T2S contactor (E:0007)"},
        };
    case 8:
        return {
            {TargetSlot::BoardSupport, "evse_board_support/MREC17EVSEContactorFault",
             "T2S contactor failed to close (E:0008)"},
        };
    case 9:
        return {
            {TargetSlot::BoardSupport, "evse_board_support/DiodeFault",
             "EV diode fault or missing on CP negative cycle (E:0009)"},
        };
    case 10:
        return {
            {TargetSlot::BoardSupport, "evse_board_support/MREC4OverCurrentFailure",
             "T2S overcurrent fault >120% CC for 8s (E:0010)"},
        };
    case 11:
        return {
            {TargetSlot::DomBoardSupport, "evse_board_support/MREC4OverCurrentFailure",
             "Domestic 2P+T overcurrent fault >=19.2A (E:0011)"},
        };
    case 12:
        return {
            {TargetSlot::BoardSupport, "evse_board_support/MREC15PowerLoss",
             "Mains 230V AC supply loss detected (E:0012)"},
            {TargetSlot::BoardSupport, "evse_board_support/MREC6UnderVoltage", "Mains undervoltage / outage (E:0012)"},
        };
    case 13:
        return {
            {TargetSlot::BoardSupport, "evse_board_support/CommunicationFault",
             "Internal serial/bootloader fault (E:0013)"},
            {TargetSlot::Powermeter, "powermeter/CommunicationFault", "Internal serial/bootloader fault (E:0013)"},
        };
    case 14:
        return {
            {TargetSlot::BoardSupport, "evse_board_support/VendorError", "Reserved Legrand fault code (E:0014)"},
        };
    case 15:
        return {
            {TargetSlot::BoardSupport, "ac_rcd/DC",
             "6 mA DC residual current / RDC-DD self-test fault, MX tripped (E:0015)"},
            {TargetSlot::BoardSupport, "ac_rcd/MREC2GroundFailure", "Ground / 6 mA DC fault on T2S (E:0015)"},
        };
    default:
        return {};
    }
}

void GreenupStateMapper::flush_callbacks(const PendingCallbacks& cb) {
    for (const auto& [cmd, coalesce] : cb.commands) {
        if (actions_.send_command) {
            actions_.send_command(cmd, coalesce);
        }
    }
    if (cb.pp_ampacity.has_value() && actions_.emit_pp_ampacity) {
        actions_.emit_pp_ampacity(*cb.pp_ampacity);
    }
    for (const auto& err : cb.errors_to_clear) {
        if (actions_.clear_error) {
            actions_.clear_error(err);
        }
    }
    for (const auto& err : cb.errors_to_raise) {
        if (actions_.raise_error) {
            actions_.raise_error(err);
        }
    }
    for (const auto& [slot, ev] : cb.bsp_events) {
        if (actions_.emit_bsp_event) {
            actions_.emit_bsp_event(slot, ev);
        }
    }
    for (const auto slot : cb.local_stops) {
        if (actions_.emit_local_stop_request) {
            actions_.emit_local_stop_request(slot);
        }
    }
}

void GreenupStateMapper::set_t2s_relay_locked(bool on, PendingCallbacks& cb) {
    if (t2s_relay_on_ != on) {
        t2s_relay_on_ = on;
        cb.bsp_events.emplace_back(TargetSlot::BoardSupport, on ? BspEventKind::PowerOn : BspEventKind::PowerOff);
    }
}

void GreenupStateMapper::set_dom_relay_locked(bool on, PendingCallbacks& cb) {
    if (dom_mode_ != DomSocketMode::Evse) {
        dom_relay_on_ = on;
        return;
    }
    if (dom_relay_on_ != on) {
        dom_relay_on_ = on;
        cb.bsp_events.emplace_back(TargetSlot::DomBoardSupport, on ? BspEventKind::PowerOn : BspEventKind::PowerOff);
    }
}

void GreenupStateMapper::emit_t2s_cp_locked(BspEventKind ev, PendingCallbacks& cb) {
    if (!last_t2s_cp_.has_value() || *last_t2s_cp_ != ev) {
        last_t2s_cp_ = ev;
        cb.bsp_events.emplace_back(TargetSlot::BoardSupport, ev);
    }
}

void GreenupStateMapper::emit_dom_cp_locked(BspEventKind ev, PendingCallbacks& cb) {
    if (dom_mode_ != DomSocketMode::Evse) {
        return;
    }
    if (!last_dom_cp_.has_value() || *last_dom_cp_ != ev) {
        last_dom_cp_ = ev;
        cb.bsp_events.emplace_back(TargetSlot::DomBoardSupport, ev);
    }
}

void GreenupStateMapper::emit_pp_ampacity_locked(PpAmpacity pp, PendingCallbacks& cb) {
    last_pp_ampacity_ = pp;
    cb.pp_ampacity = pp;
}

void GreenupStateMapper::raise_error_locked(TargetSlot slot, const std::string& type, const std::string& msg,
                                            PendingCallbacks& cb) {
    auto exists = std::any_of(active_state_errors_.begin(), active_state_errors_.end(),
                              [&](const ErrorDescriptor& d) { return d.slot == slot && d.error_type == type; });
    if (!exists) {
        ErrorDescriptor desc{slot, type, msg};
        active_state_errors_.push_back(desc);
        cb.errors_to_raise.push_back(std::move(desc));
    }
}

void GreenupStateMapper::clear_state_error_locked(const std::string& type, TargetSlot slot, PendingCallbacks& cb) {
    for (auto it = active_state_errors_.begin(); it != active_state_errors_.end();) {
        if (it->slot == slot && it->error_type == type) {
            cb.errors_to_clear.push_back(*it);
            it = active_state_errors_.erase(it);
        } else {
            ++it;
        }
    }
}

void GreenupStateMapper::clear_error_code_group_locked(PendingCallbacks& cb) {
    for (const auto& desc : active_code_errors_) {
        cb.errors_to_clear.push_back(desc);
    }
    active_code_errors_.clear();
    active_error_code_ = 0;
}

bool GreenupStateMapper::badge_sequence_in_flight_locked() const {
    return t2s_badge_armed_ || t2s_remote_badge_pending_ || dom_remote_badge_pending_;
}

void GreenupStateMapper::on_connected(const ChargerIdentity& identity) {
    PendingCallbacks cb;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        connected_ = true;
        identity_ = identity;
        t2s_last_sent_amps_.reset();
        t2s_remote_badge_pending_ = false;
        t2s_preempt_from_dom_pending_ = false;
        dom_remote_badge_pending_ = false;
        rfid_lp_sent_ = false;
        rfida1_echoed_ = false;

        if (comm_fault_raised_) {
            comm_fault_raised_ = false;
            cb.errors_to_clear.push_back({TargetSlot::BoardSupport, "evse_board_support/CommunicationFault", ""});
            cb.errors_to_clear.push_back({TargetSlot::Powermeter, "powermeter/CommunicationFault", ""});
            if (dom_mode_ == DomSocketMode::Evse) {
                cb.errors_to_clear.push_back(
                    {TargetSlot::DomBoardSupport, "evse_board_support/CommunicationFault", ""});
            }
        }

        // Apply error code observed during Step 15 of handshake
        handle_error_code_locked(identity.initial_error_code, cb);

        // Reset last CP event so initial hot-boot state is guaranteed to be published
        last_t2s_cp_.reset();
        last_dom_cp_.reset();
        last_pp_ampacity_.reset();
        handle_state_transition_locked(identity.initial_state, cb);

        if (identity.initial_state == ChargerState::A && identity.synthesized_ocpp_status != OcppStatusKind::Unknown) {
            if (identity.synthesized_ocpp_status == OcppStatusKind::PreparingT2S) {
                emit_pp_ampacity_locked(map_pp_ampacity(identity.initial_pp_ampacity), cb);
            }
            handle_ocpp_status_locked(identity.synthesized_ocpp_status, cb);
        }

        // Apply cached enable flags if EVerest already called enable(false) before serial connected
        if (!t2s_enabled_ && identity.initial_state == ChargerState::A) {
            cb.commands.emplace_back(std::string(cmd::kT2sDisable), false);
        }
        if (dom_mode_ == DomSocketMode::Evse && !dom_enabled_ && identity.initial_state == ChargerState::A) {
            cb.commands.emplace_back(std::string(cmd::kDomDisable), false);
        }
    }
    flush_callbacks(cb);
}

void GreenupStateMapper::on_disconnected(const std::string& reason) {
    PendingCallbacks cb;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        connected_ = false;
        state_ = ChargerState::Disconnected;
        t2s_badge_armed_ = false;
        t2s_remote_badge_pending_ = false;
        t2s_preempt_from_dom_pending_ = false;
        dom_remote_badge_pending_ = false;
        t2s_preparing_ = false;
        dom_preparing_ = false;
        rfid_lp_sent_ = false;
        rfida1_echoed_ = false;

        set_t2s_relay_locked(false, cb);
        emit_t2s_cp_locked(BspEventKind::F, cb);

        if (dom_mode_ == DomSocketMode::Evse) {
            set_dom_relay_locked(false, cb);
            emit_dom_cp_locked(BspEventKind::F, cb);
        }

        if (!comm_fault_raised_) {
            comm_fault_raised_ = true;
            const std::string msg = reason.empty() ? "ATmega serial connection lost" : reason;
            cb.errors_to_raise.push_back({TargetSlot::BoardSupport, "evse_board_support/CommunicationFault", msg});
            cb.errors_to_raise.push_back({TargetSlot::Powermeter, "powermeter/CommunicationFault", msg});
            if (dom_mode_ == DomSocketMode::Evse) {
                cb.errors_to_raise.push_back(
                    {TargetSlot::DomBoardSupport, "evse_board_support/CommunicationFault", msg});
            }
        }
    }
    flush_callbacks(cb);
}

void GreenupStateMapper::on_frame(const ParsedFrame& frame) {
    PendingCallbacks cb;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        switch (frame.type) {
        case FrameType::State:
            handle_state_transition_locked(frame.state, cb);
            break;
        case FrameType::ErrorCode:
            handle_error_code_locked(frame.int_value, cb);
            break;
        case FrameType::OcppStatus:
            handle_ocpp_status_locked(frame.ocpp_status, cb);
            break;
        case FrameType::RfidAuthEcho:
            if (frame.int_value == 1) {
                rfida1_echoed_ = true;
            }
            break;
        case FrameType::RfidAuthFeedback:
            // When a pre-plug badge expires after OCPPCTO (or is released back to idle), the ATmega emits RFIDAF:2/3
            // in State:A without re-emitting OCPPStatus:Available. Clear in-flight badge flags so subsequent badges
            // and RemoteStart commands are never blocked.
            // However, a residual RFIDAF:2 emitted before the current badge's RFIDA:1 echo cannot be an OCPPCTO
            // timeout; ignoring it prevents duplicate RFIDA:1 emissions that abort sessions in State:B.
            if (state_ == ChargerState::A && (frame.int_value == 2 || frame.int_value == 3)) {
                if (frame.int_value == 2 && (rfid_lp_sent_ || badge_sequence_in_flight_locked()) && !rfida1_echoed_) {
                    break;
                }
                rfid_lp_sent_ = false;
                t2s_badge_armed_ = false;
                rfida1_echoed_ = false;
                t2s_remote_badge_pending_ = false;
                dom_remote_badge_pending_ = false;
            }
            break;
        case FrameType::ProximityPilotAmpacity:
        case FrameType::CableAmpacity:
            emit_pp_ampacity_locked(map_pp_ampacity(frame.int_value), cb);
            break;
        case FrameType::ControlPilotVoltage:
            // Under FM:6 (RFIDE=1), the ATmega does not refresh T2S plug detection while
            // running a DOM 2P+T session (State:F/G/H), so react to polled CP? responses.
            if (is_dom_active_state(state_)) {
                const bool cp_plugged = (frame.int_value == 9 || frame.int_value == 6 || frame.int_value == 3);
                if (cp_plugged) {
                    t2s_preparing_ = true;
                    emit_t2s_cp_locked(BspEventKind::B, cb);
                    if (connected_ && (!last_pp_ampacity_.has_value() || *last_pp_ampacity_ == PpAmpacity::None)) {
                        cb.commands.emplace_back(std::string(cmd::kPpQuery), false);
                    }
                } else if (frame.int_value == 12 && t2s_preparing_ && !t2s_preempt_from_dom_pending_) {
                    t2s_preparing_ = false;
                    emit_t2s_cp_locked(BspEventKind::A, cb);
                    emit_pp_ampacity_locked(PpAmpacity::None, cb);
                }
            }
            break;
        case FrameType::StopButtonFlag:
            // Short front-panel Stop press (`SBF:0`) outside a driver-initiated stop
            if (!frame.bool_value && !driver_initiated_t2s_stop_ &&
                (state_ == ChargerState::C || state_ == ChargerState::D || state_ == ChargerState::E ||
                 state_ == ChargerState::I || state_ == ChargerState::J || state_ == ChargerState::M)) {
                cb.local_stops.push_back(TargetSlot::BoardSupport);
            }
            break;
        case FrameType::OcppFrontButton:
            // Front-panel button press in FM:6 with RFIDE=1 + OCPPPACOK:
            // - OCPPPAC:0 during an active session triggers an EVerest local stop request.
            // - OCPPPAC:1 in idle/Preparing (State:A) is intentionally ignored to keep FM:6 fail-closed.
            if (!frame.bool_value) {
                if (!driver_initiated_t2s_stop_ &&
                    (state_ == ChargerState::B || state_ == ChargerState::C || state_ == ChargerState::D ||
                     state_ == ChargerState::E || state_ == ChargerState::I || state_ == ChargerState::J ||
                     state_ == ChargerState::M)) {
                    cb.local_stops.push_back(TargetSlot::BoardSupport);
                } else if (dom_mode_ == DomSocketMode::Evse && !driver_initiated_dom_stop_ &&
                           (state_ == ChargerState::F || state_ == ChargerState::G || state_ == ChargerState::H ||
                            state_ == ChargerState::P)) {
                    cb.local_stops.push_back(TargetSlot::DomBoardSupport);
                }
            }
            break;
        default:
            break;
        }
    }
    flush_callbacks(cb);
}

void GreenupStateMapper::handle_error_code_locked(int code, PendingCallbacks& cb) {
    if (code == 0) {
        clear_error_code_group_locked(cb);
        return;
    }
    if (code == active_error_code_) {
        return;
    }

    clear_error_code_group_locked(cb);
    active_error_code_ = code;
    auto list = descriptors_for_error_code(code);
    for (const auto& desc : list) {
        if (desc.slot == TargetSlot::DomBoardSupport && dom_mode_ != DomSocketMode::Evse) {
            continue;
        }
        active_code_errors_.push_back(desc);
        cb.errors_to_raise.push_back(desc);
    }
}

void GreenupStateMapper::handle_ocpp_status_locked(OcppStatusKind status, PendingCallbacks& cb) {
    switch (status) {
    case OcppStatusKind::Preparing:
        // Standalone Preparing is emitted when a badge is presented before any plug is inserted.
        break;
    case OcppStatusKind::PreparingT2S:
        t2s_preparing_ = true;
        dom_preparing_ = false;
        // T2S preemption over 2P+T
        if (dom_relay_on_ || (last_dom_cp_.has_value() && *last_dom_cp_ != BspEventKind::A)) {
            set_dom_relay_locked(false, cb);
            emit_dom_cp_locked(BspEventKind::A, cb);
        }
        if (state_ == ChargerState::A || state_ == ChargerState::F || state_ == ChargerState::G ||
            state_ == ChargerState::H) {
            emit_t2s_cp_locked(BspEventKind::B, cb);
            emit_dom_cp_locked(BspEventKind::A, cb);
            if (connected_ && (!last_pp_ampacity_.has_value() || *last_pp_ampacity_ == PpAmpacity::None)) {
                cb.commands.emplace_back(std::string(cmd::kPpQuery), false);
            }
        }
        break;
    case OcppStatusKind::PreparingDOM:
        if (t2s_remote_badge_pending_) {
            // Ignore transient Preparing-DOM emitted right after stopping DOM for a T2S preemption.
            break;
        }
        dom_preparing_ = true;
        t2s_preparing_ = false;
        if (state_ == ChargerState::A) {
            emit_t2s_cp_locked(BspEventKind::A, cb);
            emit_dom_cp_locked(BspEventKind::B, cb);
        }
        break;
    case OcppStatusKind::Available:
        if (t2s_remote_badge_pending_) {
            break;
        }
        t2s_preparing_ = false;
        dom_preparing_ = false;
        rfid_lp_sent_ = false;
        rfida1_echoed_ = false;
        t2s_badge_armed_ = false;
        t2s_remote_badge_pending_ = false;
        dom_remote_badge_pending_ = false;
        if (state_ == ChargerState::A) {
            set_t2s_relay_locked(false, cb);
            emit_t2s_cp_locked(BspEventKind::A, cb);
            emit_pp_ampacity_locked(PpAmpacity::None, cb);
            set_dom_relay_locked(false, cb);
            emit_dom_cp_locked(BspEventKind::A, cb);
        }
        break;
    default:
        break;
    }
}

void GreenupStateMapper::handle_state_transition_locked(ChargerState new_state, PendingCallbacks& cb) {
    const ChargerState prev = state_;
    state_ = new_state;

    // Clear state-scoped errors when leaving N / Y / Z
    if (prev == ChargerState::N && new_state != ChargerState::N) {
        clear_state_error_locked("evse_board_support/VentilationNotAvailable", TargetSlot::BoardSupport, cb);
    }
    if (prev == ChargerState::Y && new_state != ChargerState::Y) {
        clear_state_error_locked("evse_board_support/PermanentFault", TargetSlot::BoardSupport, cb);
    }
    if (prev == ChargerState::Z && new_state != ChargerState::Z) {
        clear_state_error_locked("evse_board_support/VendorError", TargetSlot::BoardSupport, cb);
    }

    switch (new_state) {
    case ChargerState::A:
        dom_preparing_ = false;
        dom_remote_badge_pending_ = false;
        driver_initiated_t2s_stop_ = false;
        driver_initiated_dom_stop_ = false;
        t2s_last_sent_amps_.reset();

        set_dom_relay_locked(false, cb);
        emit_dom_cp_locked(BspEventKind::A, cb);

        if (t2s_preempt_from_dom_pending_) {
            // Complete DOM -> T2S preemption without pulsing T2S CP back to A.
            t2s_preempt_from_dom_pending_ = false;
            t2s_preparing_ = true;
            t2s_remote_badge_pending_ = true;
            rfid_lp_sent_ = false;
            t2s_badge_armed_ = false;
            rfida1_echoed_ = false;
            if (dom_pending_disable_ && !dom_enabled_ && dom_mode_ == DomSocketMode::Evse) {
                dom_pending_disable_ = false;
                cb.commands.emplace_back(std::string(cmd::kDomDisable), false);
            }
            cb.commands.emplace_back(format_rfid_id_lp("REMOTE"), false);
            cb.commands.emplace_back(format_rfid_auth(1), false);
            cb.commands.emplace_back(format_rfid_id("REMOTE"), false);
            break;
        }

        t2s_preparing_ = false;
        rfid_lp_sent_ = false;
        t2s_badge_armed_ = false;
        rfida1_echoed_ = false;
        t2s_remote_badge_pending_ = false;

        set_t2s_relay_locked(false, cb);
        emit_t2s_cp_locked(BspEventKind::A, cb);
        emit_pp_ampacity_locked(PpAmpacity::None, cb);

        // Some fault auto-recovery paths return to State:A without resetting the board's RFID state.
        if (connected_ && is_fault_state(prev)) {
            cb.commands.emplace_back(format_rfid_auth(3), false);
        }

        if (t2s_pending_disable_ && !t2s_enabled_) {
            t2s_pending_disable_ = false;
            cb.commands.emplace_back(std::string(cmd::kT2sDisable), false);
        }
        if (dom_pending_disable_ && !dom_enabled_ && dom_mode_ == DomSocketMode::Evse) {
            dom_pending_disable_ = false;
            cb.commands.emplace_back(std::string(cmd::kDomDisable), false);
        }
        break;

    case ChargerState::B:
        t2s_preparing_ = false;
        t2s_badge_armed_ = true;
        // Hardware preemption: T2S immediately pre-empts any DOM session
        set_dom_relay_locked(false, cb);
        emit_dom_cp_locked(BspEventKind::A, cb);

        // Emit PowerOff BEFORE CP B when dropping from energized state or State:W ramp
        set_t2s_relay_locked(false, cb);
        emit_t2s_cp_locked(BspEventKind::B, cb);

        // Flush pending RemoteStart / cached PWM upon arriving in State:B
        if (t2s_remote_badge_pending_ || (t2s_enabled_ && t2s_pwm_running_)) {
            t2s_remote_badge_pending_ = false;
            if (t2s_pending_amps_.has_value()) {
                const std::string cc_cmd = format_set_current(*t2s_pending_amps_, identity_.min_safe_current_A,
                                                              identity_.hardware_max_current_A);
                cb.commands.emplace_back(cc_cmd, true);
                t2s_last_sent_amps_ = t2s_pending_amps_;
            }
            cb.commands.emplace_back(std::string(cmd::kChargeAuthOk), false);
        }
        break;

    case ChargerState::C:
        t2s_badge_armed_ = true;
        set_t2s_relay_locked(false, cb);
        emit_t2s_cp_locked(BspEventKind::B, cb);
        break;

    case ChargerState::D:
    case ChargerState::E:
        t2s_badge_armed_ = true;
        emit_t2s_cp_locked(BspEventKind::C, cb);
        set_t2s_relay_locked(true, cb);
        break;

    case ChargerState::F:
        // During DOM -> T2S preemption, real hardware routes H -> F -> A before completing the handoff.
        // Keep T2S Preparing intact and do not re-authorize DOM while exiting State:F.
        if (!t2s_preempt_from_dom_pending_) {
            set_t2s_relay_locked(false, cb);
            emit_t2s_cp_locked(BspEventKind::A, cb);
        }
        set_dom_relay_locked(false, cb);
        emit_dom_cp_locked(BspEventKind::B, cb);

        if (!t2s_preempt_from_dom_pending_ && !t2s_preparing_ &&
            (dom_remote_badge_pending_ || (dom_enabled_ && dom_pwm_running_))) {
            dom_remote_badge_pending_ = false;
            cb.commands.emplace_back(std::string(cmd::kChargeAuthOk), false);
        }
        break;

    case ChargerState::G:
    case ChargerState::H:
        if (!t2s_preempt_from_dom_pending_) {
            set_t2s_relay_locked(false, cb);
            emit_t2s_cp_locked(BspEventKind::A, cb);
        }
        emit_dom_cp_locked(BspEventKind::C, cb);
        set_dom_relay_locked(true, cb);
        break;

    case ChargerState::I:
    case ChargerState::J:
    case ChargerState::K:
        set_t2s_relay_locked(false, cb);
        emit_t2s_cp_locked(BspEventKind::B, cb);
        break;

    case ChargerState::L:
        set_t2s_relay_locked(false, cb);
        emit_t2s_cp_locked(BspEventKind::A, cb);
        emit_pp_ampacity_locked(PpAmpacity::None, cb);
        break;

    case ChargerState::M:
        set_t2s_relay_locked(false, cb);
        emit_t2s_cp_locked(BspEventKind::B, cb);
        if (!driver_initiated_t2s_stop_ && prev != ChargerState::M) {
            cb.local_stops.push_back(TargetSlot::BoardSupport);
        }
        break;

    case ChargerState::N:
        set_t2s_relay_locked(false, cb);
        emit_t2s_cp_locked(BspEventKind::D, cb);
        raise_error_locked(TargetSlot::BoardSupport, "evse_board_support/VentilationNotAvailable",
                           "EV requested ventilation (CP=3V) which is unsupported (State:N)", cb);
        break;

    case ChargerState::O:
    case ChargerState::P:
        set_dom_relay_locked(false, cb);
        emit_dom_cp_locked(BspEventKind::B, cb);
        if (new_state == ChargerState::P && !driver_initiated_dom_stop_ && prev != ChargerState::P) {
            cb.local_stops.push_back(TargetSlot::DomBoardSupport);
        }
        break;

    case ChargerState::Q:
        set_t2s_relay_locked(false, cb);
        emit_t2s_cp_locked(BspEventKind::E, cb);
        set_dom_relay_locked(false, cb);
        emit_dom_cp_locked(BspEventKind::E, cb);
        raise_error_locked(TargetSlot::BoardSupport, "evse_board_support/VendorWarning",
                           "Unexpected unused firmware state Q", cb);
        break;

    case ChargerState::R:
    case ChargerState::T:
        set_t2s_relay_locked(false, cb);
        emit_t2s_cp_locked(BspEventKind::E, cb);
        set_dom_relay_locked(false, cb);
        emit_dom_cp_locked(BspEventKind::E, cb);
        if (active_error_code_ == 0) {
            cb.commands.emplace_back(std::string(cmd::kErrorQuery), false);
        }
        break;

    case ChargerState::S:
    case ChargerState::U:
    case ChargerState::V:
        set_t2s_relay_locked(false, cb);
        emit_t2s_cp_locked(BspEventKind::F, cb);
        set_dom_relay_locked(false, cb);
        emit_dom_cp_locked(BspEventKind::F, cb);
        if (active_error_code_ == 0) {
            cb.commands.emplace_back(std::string(cmd::kErrorQuery), false);
        }
        break;

    case ChargerState::W:
        // Transient stop ramp (<= 6.1s waiting for EV to leave 6V): hold PowerOn until leaving State:W!
        break;

    case ChargerState::X:
        set_t2s_relay_locked(false, cb);
        emit_t2s_cp_locked(BspEventKind::F, cb);
        set_dom_relay_locked(false, cb);
        emit_dom_cp_locked(BspEventKind::F, cb);
        break;

    case ChargerState::Y:
        set_t2s_relay_locked(false, cb);
        emit_t2s_cp_locked(BspEventKind::F, cb);
        set_dom_relay_locked(false, cb);
        emit_dom_cp_locked(BspEventKind::F, cb);
        raise_error_locked(TargetSlot::BoardSupport, "evse_board_support/PermanentFault",
                           "ATmega entered deep fault lock / sleep state (State:Y)", cb);
        break;

    case ChargerState::Z:
        set_t2s_relay_locked(false, cb);
        emit_t2s_cp_locked(BspEventKind::F, cb);
        set_dom_relay_locked(false, cb);
        emit_dom_cp_locked(BspEventKind::F, cb);
        raise_error_locked(TargetSlot::BoardSupport, "evse_board_support/VendorError",
                           "ATmega in unsafe factory testbench mode (State:Z)", cb);
        break;

    case ChargerState::Unknown:
    case ChargerState::Disconnected:
        break;
    }
}

void GreenupStateMapper::t2s_enable(bool enabled) {
    PendingCallbacks cb;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        t2s_enabled_ = enabled;
        if (!connected_) {
            return;
        }
        if (enabled) {
            t2s_pending_disable_ = false;
            cb.commands.emplace_back(std::string(cmd::kT2sEnableOk), false);
            // Re-publish cached BSP state so EvseManager never misses hot-boot or
            // re-enable events that arrived while the BSP was still disabled.
            if (last_pp_ampacity_.has_value()) {
                cb.pp_ampacity = last_pp_ampacity_;
            }
            if (last_t2s_cp_.has_value()) {
                cb.bsp_events.emplace_back(TargetSlot::BoardSupport, *last_t2s_cp_);
            }
            if (t2s_relay_on_) {
                cb.bsp_events.emplace_back(TargetSlot::BoardSupport, BspEventKind::PowerOn);
            }
            if (t2s_cached_duty_.has_value()) {
                auto amps_opt = duty_cycle_to_current_A(*t2s_cached_duty_, identity_.min_safe_current_A,
                                                        identity_.hardware_max_current_A);
                if (amps_opt.has_value()) {
                    t2s_pwm_running_ = true;
                    t2s_pending_amps_ = amps_opt;
                    const std::string cc_cmd =
                        format_set_current(*amps_opt, identity_.min_safe_current_A, identity_.hardware_max_current_A);
                    cb.commands.emplace_back(cc_cmd, true);
                    t2s_last_sent_amps_ = amps_opt;
                    cb.commands.emplace_back(std::string(cmd::kChargeAuthOk), false);
                }
            }
        } else {
            t2s_pwm_running_ = false;
            t2s_cached_duty_.reset();
            t2s_pending_amps_.reset();
            t2s_preempt_from_dom_pending_ = false;
            driver_initiated_t2s_stop_ = true;
            cb.commands.emplace_back(std::string(cmd::kChargeAuthNok), false);
            if (state_ == ChargerState::A) {
                t2s_pending_disable_ = false;
                cb.commands.emplace_back(std::string(cmd::kT2sDisable), false);
            } else {
                t2s_pending_disable_ = true;
            }
        }
    }
    flush_callbacks(cb);
}

void GreenupStateMapper::t2s_pwm_on(double duty_percent) {
    PendingCallbacks cb;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        t2s_cached_duty_ = duty_percent;
        auto amps_opt =
            duty_cycle_to_current_A(duty_percent, identity_.min_safe_current_A, identity_.hardware_max_current_A);
        if (!amps_opt.has_value()) {
            // Out-of-range (e.g. 5% HLC probe): ignore PWM modulation for ATmega
            t2s_pwm_running_ = false;
            return;
        }
        t2s_pwm_running_ = true;
        t2s_pending_amps_ = amps_opt;
        if (!connected_ || !t2s_enabled_) {
            return;
        }

        // Case 1: RemoteStart / FreeCharging while ATmega still sits in State:A Preparing-T2S
        if (state_ == ChargerState::A && !t2s_badge_armed_) {
            if (!badge_sequence_in_flight_locked()) {
                t2s_remote_badge_pending_ = true;
                rfida1_echoed_ = false;
                cb.commands.emplace_back(format_rfid_id_lp("REMOTE"), false);
                cb.commands.emplace_back(format_rfid_auth(1), false);
                cb.commands.emplace_back(format_rfid_id("REMOTE"), false);
            }
            flush_callbacks(cb);
            return;
        }

        // Case 1b: Preempt an active DOM 2P+T session after polled CP? detected T2S plug-in
        if (is_dom_active_state(state_) && t2s_preparing_) {
            if (!t2s_preempt_from_dom_pending_) {
                t2s_preempt_from_dom_pending_ = true;
                driver_initiated_dom_stop_ = true;
                cb.commands.emplace_back(std::string(cmd::kChargeAuthNok), false);
                cb.commands.emplace_back(format_rfid_auth(3), false);
            }
            flush_callbacks(cb);
            return;
        }

        // Case 2: Already past State:A (B, C, D, E, I, J)
        if (!t2s_last_sent_amps_.has_value() || *t2s_last_sent_amps_ != *amps_opt) {
            const std::string cc_cmd =
                format_set_current(*amps_opt, identity_.min_safe_current_A, identity_.hardware_max_current_A);
            cb.commands.emplace_back(cc_cmd, true);
            t2s_last_sent_amps_ = amps_opt;
        }
        cb.commands.emplace_back(std::string(cmd::kChargeAuthOk), false);
    }
    flush_callbacks(cb);
}

void GreenupStateMapper::t2s_cp_state_x1() {
    PendingCallbacks cb;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        t2s_pwm_running_ = false;
        t2s_cached_duty_.reset();
        t2s_pending_amps_.reset();
        t2s_preempt_from_dom_pending_ = false;
        if (!connected_) {
            return;
        }
        // Pause in session = CAUNOK only (keeps T2S cable locked in State:B / State:J)
        if (state_ != ChargerState::A && state_ != ChargerState::L && state_ != ChargerState::M) {
            cb.commands.emplace_back(std::string(cmd::kChargeAuthNok), false);
        }
    }
    flush_callbacks(cb);
}

void GreenupStateMapper::t2s_cp_state_f() {
    PendingCallbacks cb;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        t2s_pwm_running_ = false;
        t2s_cached_duty_.reset();
        t2s_pending_amps_.reset();
        t2s_preempt_from_dom_pending_ = false;
        driver_initiated_t2s_stop_ = true;
        if (!connected_) {
            return;
        }
        cb.commands.emplace_back(std::string(cmd::kChargeAuthNok), false);
    }
    flush_callbacks(cb);
}

void GreenupStateMapper::t2s_cp_state_e() {
    t2s_cp_state_x1();
}

void GreenupStateMapper::t2s_allow_power_on(bool allow) {
    PendingCallbacks cb;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        t2s_allow_power_on_ = allow;
        if (!connected_ || !t2s_enabled_) {
            return;
        }
        if (allow && t2s_pwm_running_) {
            cb.commands.emplace_back(std::string(cmd::kChargeAuthOk), false);
        } else if (!allow && !t2s_pwm_running_ && is_t2s_energized_state(state_)) {
            cb.commands.emplace_back(std::string(cmd::kChargeAuthNok), false);
        }
    }
    flush_callbacks(cb);
}

void GreenupStateMapper::t2s_lock() {
    // No-op: T2S motor lock is automatically engaged by the ATmega upon RFIDA:1 + RFIDId
}

void GreenupStateMapper::t2s_unlock() {
    PendingCallbacks cb;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!connected_) {
            return;
        }
        driver_initiated_t2s_stop_ = true;
        t2s_pwm_running_ = false;
        t2s_cached_duty_.reset();
        t2s_pending_amps_.reset();
        t2s_remote_badge_pending_ = false;
        t2s_preempt_from_dom_pending_ = false;

        if (state_ == ChargerState::B || state_ == ChargerState::I || state_ == ChargerState::J ||
            state_ == ChargerState::K) {
            // Cleanly closes the active T2S session on the ATmega without touching EEPROM
            cb.commands.emplace_back(std::string(cmd::kChargeAuthNok), false);
            cb.commands.emplace_back(format_rfid_auth(3), false);
        } else if (is_t2s_locked_state(state_)) {
            // Forced unlock while still active (e.g. OCPP UnlockConnector)
            cb.commands.emplace_back(std::string(cmd::kUnlock), false);
        }
    }
    flush_callbacks(cb);
}

void GreenupStateMapper::dom_enable(bool enabled) {
    PendingCallbacks cb;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (dom_mode_ != DomSocketMode::Evse) {
            return;
        }
        dom_enabled_ = enabled;
        if (!connected_) {
            return;
        }
        if (enabled) {
            dom_pending_disable_ = false;
            cb.commands.emplace_back(std::string(cmd::kDomEnableOk), false);
            // Re-publish cached DOM BSP state so EvseManager catches hot-boot / re-enable plug-ins.
            if (last_dom_cp_.has_value()) {
                cb.bsp_events.emplace_back(TargetSlot::DomBoardSupport, *last_dom_cp_);
            }
            if (dom_relay_on_) {
                cb.bsp_events.emplace_back(TargetSlot::DomBoardSupport, BspEventKind::PowerOn);
            }
            if (dom_cached_duty_.has_value()) {
                dom_pwm_running_ = true;
                cb.commands.emplace_back(std::string(cmd::kChargeAuthOk), false);
            }
        } else {
            dom_pwm_running_ = false;
            dom_cached_duty_.reset();
            driver_initiated_dom_stop_ = true;
            const bool t2s_owns_board = t2s_preempt_from_dom_pending_ || t2s_remote_badge_pending_ ||
                                        is_t2s_locked_state(state_) || (t2s_preparing_ && t2s_pwm_running_);
            if (!t2s_owns_board) {
                cb.commands.emplace_back(std::string(cmd::kChargeAuthNok), false);
            }
            if (state_ == ChargerState::A && !t2s_owns_board) {
                dom_pending_disable_ = false;
                cb.commands.emplace_back(std::string(cmd::kDomDisable), false);
            } else {
                dom_pending_disable_ = true;
            }
        }
    }
    flush_callbacks(cb);
}

void GreenupStateMapper::dom_pwm_on(double duty_percent) {
    PendingCallbacks cb;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (dom_mode_ != DomSocketMode::Evse) {
            return;
        }
        dom_cached_duty_ = duty_percent;
        if (duty_percent < 8.0 || duty_percent > 97.0) {
            dom_pwm_running_ = false;
            return;
        }
        dom_pwm_running_ = true;
        if (!connected_ || !dom_enabled_) {
            return;
        }
        if (state_ == ChargerState::A && dom_preparing_) {
            if (!badge_sequence_in_flight_locked()) {
                dom_remote_badge_pending_ = true;
                rfida1_echoed_ = false;
                cb.commands.emplace_back(format_rfid_id_lp("REMOTE"), false);
                cb.commands.emplace_back(format_rfid_auth(1), false);
                cb.commands.emplace_back(format_rfid_id("REMOTE"), false);
            }
            flush_callbacks(cb);
            return;
        }
        cb.commands.emplace_back(std::string(cmd::kChargeAuthOk), false);
    }
    flush_callbacks(cb);
}

void GreenupStateMapper::dom_cp_state_x1() {
    PendingCallbacks cb;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (dom_mode_ != DomSocketMode::Evse) {
            return;
        }
        dom_pwm_running_ = false;
        dom_cached_duty_.reset();
        if (!connected_) {
            return;
        }
        const bool t2s_owns_board = t2s_preempt_from_dom_pending_ || t2s_remote_badge_pending_ ||
                                    is_t2s_locked_state(state_) || (t2s_preparing_ && t2s_pwm_running_);
        if (!t2s_owns_board &&
            (state_ == ChargerState::F || is_dom_energized_state(state_) || state_ == ChargerState::O)) {
            driver_initiated_dom_stop_ = true;
            cb.commands.emplace_back(std::string(cmd::kChargeAuthNok), false);
            cb.commands.emplace_back(format_rfid_auth(3), false);
        }
    }
    flush_callbacks(cb);
}

void GreenupStateMapper::dom_cp_state_f() {
    PendingCallbacks cb;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (dom_mode_ != DomSocketMode::Evse) {
            return;
        }
        dom_pwm_running_ = false;
        dom_cached_duty_.reset();
        driver_initiated_dom_stop_ = true;
        if (!connected_) {
            return;
        }
        const bool t2s_owns_board = t2s_preempt_from_dom_pending_ || t2s_remote_badge_pending_ ||
                                    is_t2s_locked_state(state_) || (t2s_preparing_ && t2s_pwm_running_);
        if (t2s_owns_board) {
            return;
        }
        cb.commands.emplace_back(std::string(cmd::kChargeAuthNok), false);
        if (state_ == ChargerState::F || is_dom_energized_state(state_) || state_ == ChargerState::O) {
            cb.commands.emplace_back(format_rfid_auth(3), false);
        }
    }
    flush_callbacks(cb);
}

void GreenupStateMapper::dom_cp_state_e() {
    dom_cp_state_x1();
}

void GreenupStateMapper::dom_allow_power_on(bool allow) {
    PendingCallbacks cb;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (dom_mode_ != DomSocketMode::Evse) {
            return;
        }
        dom_allow_power_on_ = allow;
        if (!connected_ || !dom_enabled_) {
            return;
        }
        const bool t2s_owns_board = t2s_preempt_from_dom_pending_ || t2s_remote_badge_pending_ ||
                                    is_t2s_locked_state(state_) || (t2s_preparing_ && t2s_pwm_running_);
        if (allow && dom_pwm_running_ && !t2s_owns_board) {
            cb.commands.emplace_back(std::string(cmd::kChargeAuthOk), false);
        } else if (!allow && !dom_pwm_running_ && !t2s_owns_board && is_dom_energized_state(state_)) {
            cb.commands.emplace_back(std::string(cmd::kChargeAuthNok), false);
        }
    }
    flush_callbacks(cb);
}

void GreenupStateMapper::on_auth_processing(std::string_view uid) {
    PendingCallbacks cb;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!connected_ || state_ != ChargerState::A || badge_sequence_in_flight_locked()) {
            return;
        }
        rfid_lp_sent_ = true;
        rfida1_echoed_ = false;
        cb.commands.emplace_back(format_rfid_id_lp(uid), false);
        cb.commands.emplace_back(format_rfid_auth(5), false);
    }
    flush_callbacks(cb);
}

void GreenupStateMapper::on_auth_accepted(std::string_view uid, bool target_is_this_charger) {
    PendingCallbacks cb;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!connected_ || state_ != ChargerState::A) {
            return;
        }
        if (target_is_this_charger) {
            if (badge_sequence_in_flight_locked()) {
                return;
            }
            t2s_badge_armed_ = true;
            rfida1_echoed_ = false;
            if (!rfid_lp_sent_) {
                cb.commands.emplace_back(format_rfid_id_lp(uid), false);
            }
            rfid_lp_sent_ = false;
            cb.commands.emplace_back(format_rfid_auth(1), false);
            cb.commands.emplace_back(format_rfid_id(uid), false);
        } else {
            rfid_lp_sent_ = false;
            cb.commands.emplace_back(format_rfid_auth(2), false);
        }
    }
    flush_callbacks(cb);
}

void GreenupStateMapper::on_auth_rejected(std::string_view uid) {
    PendingCallbacks cb;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!connected_ || state_ != ChargerState::A) {
            return;
        }
        rfid_lp_sent_ = false;
        cb.commands.emplace_back(format_rfid_id_lp(uid), false);
        cb.commands.emplace_back(format_rfid_auth(0), false);
    }
    flush_callbacks(cb);
}

void GreenupStateMapper::on_auth_cancelled() {
    PendingCallbacks cb;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!connected_ || state_ != ChargerState::A) {
            return;
        }
        rfid_lp_sent_ = false;
        cb.commands.emplace_back(format_rfid_auth(3), false);
    }
    flush_callbacks(cb);
}

void GreenupStateMapper::on_auth_used_to_start(std::string_view uid) {
    PendingCallbacks cb;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!connected_) {
            return;
        }
        if (state_ == ChargerState::A && !badge_sequence_in_flight_locked()) {
            t2s_badge_armed_ = true;
            rfida1_echoed_ = false;
            if (!rfid_lp_sent_) {
                cb.commands.emplace_back(format_rfid_id_lp(uid), false);
            }
            rfid_lp_sent_ = false;
            cb.commands.emplace_back(format_rfid_auth(1), false);
            cb.commands.emplace_back(format_rfid_id(uid), false);
        }
    }
    flush_callbacks(cb);
}

void GreenupStateMapper::on_auth_used_to_stop() {
    PendingCallbacks cb;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!connected_) {
            return;
        }
        if (state_ != ChargerState::A) {
            driver_initiated_t2s_stop_ = true;
            driver_initiated_dom_stop_ = true;
            cb.commands.emplace_back(std::string(cmd::kChargeAuthNok), false);
            cb.commands.emplace_back(format_rfid_auth(3), false);
        }
    }
    flush_callbacks(cb);
}

} // namespace greenup
