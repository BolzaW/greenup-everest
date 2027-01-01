// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include "GreenupPremiumBSP.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <everest/logging.hpp>

namespace module {

namespace {

types::board_support_common::Event to_everest_bsp_event(greenup::BspEventKind ev) {
    using Ev = types::board_support_common::Event;
    switch (ev) {
    case greenup::BspEventKind::A:
        return Ev::A;
    case greenup::BspEventKind::B:
        return Ev::B;
    case greenup::BspEventKind::C:
        return Ev::C;
    case greenup::BspEventKind::D:
        return Ev::D;
    case greenup::BspEventKind::E:
        return Ev::E;
    case greenup::BspEventKind::F:
        return Ev::F;
    case greenup::BspEventKind::PowerOn:
        return Ev::PowerOn;
    case greenup::BspEventKind::PowerOff:
        return Ev::PowerOff;
    case greenup::BspEventKind::Disconnected:
        return Ev::Disconnected;
    }
    return Ev::F;
}

types::board_support_common::Ampacity to_everest_ampacity(greenup::PpAmpacity pp) {
    using Amp = types::board_support_common::Ampacity;
    switch (pp) {
    case greenup::PpAmpacity::A_13:
        return Amp::A_13;
    case greenup::PpAmpacity::A_20:
        return Amp::A_20;
    case greenup::PpAmpacity::A_32:
        return Amp::A_32;
    case greenup::PpAmpacity::A_63_3ph_70_1ph:
        return Amp::A_63_3ph_70_1ph;
    case greenup::PpAmpacity::None:
    default:
        return Amp::None;
    }
}

void log_from_driver(greenup::LogLevel level, const std::string& message) {
    switch (level) {
    case greenup::LogLevel::Verbose:
        EVLOG_verbose << message;
        break;
    case greenup::LogLevel::Debug:
        EVLOG_debug << message;
        break;
    case greenup::LogLevel::Info:
        EVLOG_info << message;
        break;
    case greenup::LogLevel::Warning:
        EVLOG_warning << message;
        break;
    case greenup::LogLevel::Error:
        EVLOG_error << message;
        break;
    }
}

std::string current_utc_rfc3339() {
    const auto now = std::chrono::system_clock::now();
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()) % 1000;
    const std::time_t t = std::chrono::system_clock::to_time_t(now);
    struct tm utc_tm {};
    ::gmtime_r(&t, &utc_tm);
    char buf[96];
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02dT%02d:%02d:%02d.%03dZ", utc_tm.tm_year + 1900, utc_tm.tm_mon + 1,
                  utc_tm.tm_mday, utc_tm.tm_hour, utc_tm.tm_min, utc_tm.tm_sec, static_cast<int>(ms.count()));
    return std::string(buf);
}

types::powermeter::Powermeter to_everest_powermeter(const greenup::MeterSnapshot& snap) {
    types::powermeter::Powermeter pm{};
    pm.timestamp = current_utc_rfc3339();
    pm.meter_id = snap.meter_id;

    pm.energy_Wh_import.total = static_cast<float>(snap.energy_wh_import);
    if (snap.energy_wh_export > 0.0) {
        types::units::Energy exp{};
        exp.total = static_cast<float>(snap.energy_wh_export);
        pm.energy_Wh_export = exp;
    }

    types::units::Power p{};
    p.total = static_cast<float>(snap.power_w_total);
    p.L1 = static_cast<float>(snap.power_w_l1);
    if (snap.three_phase) {
        p.L2 = static_cast<float>(snap.power_w_l2);
        p.L3 = static_cast<float>(snap.power_w_l3);
    }
    pm.power_W = p;

    if (snap.has_reactive_power) {
        types::units::ReactivePower q{};
        q.total = static_cast<float>(snap.var_total);
        q.L1 = static_cast<float>(snap.var_l1);
        if (snap.three_phase) {
            q.L2 = static_cast<float>(snap.var_l2);
            q.L3 = static_cast<float>(snap.var_l3);
        }
        pm.VAR = q;
    }

    types::units::Voltage v{};
    v.L1 = static_cast<float>(snap.voltage_v_l1);
    if (snap.three_phase) {
        v.L2 = static_cast<float>(snap.voltage_v_l2);
        v.L3 = static_cast<float>(snap.voltage_v_l3);
    }
    pm.voltage_V = v;

    types::units::Current c{};
    c.L1 = static_cast<float>(snap.current_a_l1);
    if (snap.three_phase) {
        c.L2 = static_cast<float>(snap.current_a_l2);
        c.L3 = static_cast<float>(snap.current_a_l3);
    }
    pm.current_A = c;

    types::units::Frequency f{};
    f.L1 = static_cast<float>(snap.frequency_hz);
    if (snap.three_phase) {
        f.L2 = static_cast<float>(snap.frequency_hz);
        f.L3 = static_cast<float>(snap.frequency_hz);
    }
    pm.frequency_Hz = f;

    return pm;
}

} // namespace

greenup::GreenupStateMapper& GreenupPremiumBSP::state_mapper() {
    return *mapper_;
}

void GreenupPremiumBSP::init() {
    dom_mode_ = greenup::parse_dom_socket_mode(config.dom_socket_mode);

    greenup::StateMapperActions actions{};
    actions.emit_bsp_event = [this](greenup::TargetSlot slot, greenup::BspEventKind ev) { handle_bsp_event(slot, ev); };
    actions.emit_pp_ampacity = [this](greenup::PpAmpacity pp) { handle_pp_ampacity(pp); };
    actions.emit_local_stop_request = [this](greenup::TargetSlot slot) { handle_local_stop(slot); };
    actions.raise_error = [this](const greenup::ErrorDescriptor& err) { handle_raise_error(err); };
    actions.clear_error = [this](const greenup::ErrorDescriptor& err) { handle_clear_error(err); };
    actions.send_command = [this](std::string command, bool coalesce_current) {
        if (controller_) {
            controller_->enqueue_command(std::move(command), coalesce_current);
        }
    };

    mapper_ = std::make_unique<greenup::GreenupStateMapper>(std::move(actions), dom_mode_);

    greenup::EnergyIntegratorConfig energy_cfg{};
    energy_cfg.nominal_voltage_V = config.nominal_voltage_V;
    energy_cfg.three_phase_fallback = config.three_phase;
    energy_cfg.dom_mode = dom_mode_;
    energy_integrator_ = std::make_unique<greenup::GreenupEnergyIntegrator>(energy_cfg);

    greenup::ControllerConfig ctrl_cfg{};
    ctrl_cfg.serial_port = config.serial_port;
    ctrl_cfg.target_side = greenup::parse_target_side_filter(config.target_side);
    ctrl_cfg.baud_rate = config.baud_rate;
    ctrl_cfg.min_current_A = config.min_current_A;
    ctrl_cfg.three_phase_fallback = config.three_phase;
    ctrl_cfg.dom_socket_mode = dom_mode_;
    ctrl_cfg.ocpp_connection_timeout_s = config.ocpp_connection_timeout_s;
    ctrl_cfg.disable_bluetooth = config.disable_bluetooth;
    ctrl_cfg.enable_front_button_ocpp = config.enable_front_button_ocpp;
    ctrl_cfg.modbus_meter_mode = greenup::parse_modbus_meter_mode(config.modbus_meter_mode);
    ctrl_cfg.modbus_baud_rate = greenup::parse_modbus_baud_rate(config.modbus_baud_rate);
    ctrl_cfg.modbus_parity = greenup::parse_modbus_parity(config.modbus_parity);
    ctrl_cfg.smart_charging_ramp_step_ms = config.smart_charging_ramp_step_ms;
    ctrl_cfg.state_r_auto_reset_delay_ms = config.state_r_auto_reset_delay_s * 1000;

    greenup::ControllerCallbacks ctrl_cbs{};
    ctrl_cbs.on_connected = [this](const greenup::ChargerIdentity& id) {
        publish_capabilities_for_identity(id);
        energy_integrator_->on_connected(id);
        mapper_->on_connected(id);
        publish_powermeter_snapshots();
    };
    ctrl_cbs.on_disconnected = [this](const std::string& reason) {
        energy_integrator_->on_disconnected();
        mapper_->on_disconnected(reason);
        publish_powermeter_snapshots();
    };
    ctrl_cbs.on_frame = [this](const greenup::ParsedFrame& frame) {
        mapper_->on_frame(frame);
        energy_integrator_->on_frame(frame);
        if (frame.type == greenup::FrameType::CurrentMeasurement || frame.type == greenup::FrameType::MidEnergy ||
            frame.type == greenup::FrameType::MidPower || frame.type == greenup::FrameType::DlmCurrentMeasurement ||
            frame.type == greenup::FrameType::State) {
            publish_powermeter_snapshots();
        }
    };
    ctrl_cbs.on_log = &log_from_driver;

    controller_ = std::make_unique<greenup::GreenupController>(std::move(ctrl_cfg), std::move(ctrl_cbs));

    invoke_init(*p_board_support);
    invoke_init(*p_powermeter);
    invoke_init(*p_connector_lock);
    invoke_init(*p_dom_board_support);
    invoke_init(*p_dom_powermeter);
    invoke_init(*p_grid_powermeter);

    subscribe_auth_status();
}

void GreenupPremiumBSP::ready() {
    invoke_ready(*p_board_support);
    invoke_ready(*p_powermeter);
    invoke_ready(*p_connector_lock);
    invoke_ready(*p_dom_board_support);
    invoke_ready(*p_dom_powermeter);
    invoke_ready(*p_grid_powermeter);

    if (controller_) {
        controller_->start();
    }
}

void GreenupPremiumBSP::shutdown() {
    if (controller_) {
        controller_->stop();
    }

    invoke_shutdown(*p_board_support);
    invoke_shutdown(*p_powermeter);
    invoke_shutdown(*p_connector_lock);
    invoke_shutdown(*p_dom_board_support);
    invoke_shutdown(*p_dom_powermeter);
    invoke_shutdown(*p_grid_powermeter);
}

void GreenupPremiumBSP::subscribe_auth_status() {
    if (!config.enable_rfid_led_feedback || r_auth.empty() || !r_auth[0]) {
        return;
    }

    r_auth[0]->subscribe_token_validation_status([this](const types::authorization::TokenValidationStatusMessage& msg) {
        if (!mapper_) {
            return;
        }
        const std::string& uid = msg.token.id_token.value;
        bool target_is_this_charger = true;
        if (msg.token.connectors.has_value() && !msg.token.connectors->empty() && info.mapping.has_value()) {
            const int base_evse = info.mapping->evse;
            const auto& conns = *msg.token.connectors;
            target_is_this_charger = std::find(conns.begin(), conns.end(), base_evse) != conns.end() ||
                                     (dom_mode_ == greenup::DomSocketMode::Evse &&
                                      std::find(conns.begin(), conns.end(), base_evse + 1) != conns.end());
        }
        using Status = types::authorization::TokenValidationStatus;
        switch (msg.status) {
        case Status::Processing:
            mapper_->on_auth_processing(uid);
            break;
        case Status::Accepted:
            mapper_->on_auth_accepted(uid, target_is_this_charger);
            break;
        case Status::Rejected:
            mapper_->on_auth_rejected(uid);
            break;
        case Status::TimedOut:
        case Status::Withdrawn:
            mapper_->on_auth_cancelled();
            break;
        case Status::UsedToStart:
            if (target_is_this_charger) {
                mapper_->on_auth_used_to_start(uid);
            }
            break;
        case Status::UsedToStop:
        case Status::UsedToReauthorize:
            // EvseManager stops only the targeted connector via cp_state_X1() + unlock();
            // never broadcast-stop here to avoid interrupting the other side on dual-point stations.
            break;
        }
    });
}

void GreenupPremiumBSP::publish_capabilities_for_identity(const greenup::ChargerIdentity& id) {
    const int phases = id.three_phase ? 3 : 1;

    types::evse_board_support::HardwareCapabilities t2s_caps{};
    t2s_caps.max_current_A_import = static_cast<float>(id.hardware_max_current_A);
    t2s_caps.min_current_A_import = static_cast<float>(id.min_safe_current_A);
    t2s_caps.max_phase_count_import = phases;
    t2s_caps.min_phase_count_import = phases;
    t2s_caps.max_current_A_export = 0.0f;
    t2s_caps.min_current_A_export = 0.0f;
    t2s_caps.max_phase_count_export = 1;
    t2s_caps.min_phase_count_export = 1;
    t2s_caps.supports_changing_phases_during_charging = false;
    t2s_caps.supports_cp_state_E = false;
    t2s_caps.connector_type = types::evse_board_support::Connector_type::IEC62196Type2Socket;

    p_board_support->publish_capabilities(t2s_caps);
    p_board_support->publish_ac_nr_of_phases_available(phases);

    if (dom_mode_ == greenup::DomSocketMode::Evse) {
        types::evse_board_support::HardwareCapabilities dom_caps{};
        dom_caps.max_current_A_import = 16.0f;
        dom_caps.min_current_A_import = 16.0f;
        dom_caps.max_phase_count_import = 1;
        dom_caps.min_phase_count_import = 1;
        dom_caps.max_current_A_export = 0.0f;
        dom_caps.min_current_A_export = 0.0f;
        dom_caps.max_phase_count_export = 1;
        dom_caps.min_phase_count_export = 1;
        dom_caps.supports_changing_phases_during_charging = false;
        dom_caps.supports_cp_state_E = false;
        dom_caps.connector_type = types::evse_board_support::Connector_type::IEC62196Type2Cable;

        p_dom_board_support->publish_capabilities(dom_caps);
        p_dom_board_support->publish_ac_nr_of_phases_available(1);
    }
}

void GreenupPremiumBSP::handle_bsp_event(greenup::TargetSlot slot, greenup::BspEventKind ev) {
    types::board_support_common::BspEvent msg{};
    msg.event = to_everest_bsp_event(ev);

    if (slot == greenup::TargetSlot::BoardSupport && p_board_support) {
        p_board_support->publish_event(msg);
    } else if (slot == greenup::TargetSlot::DomBoardSupport && dom_mode_ == greenup::DomSocketMode::Evse &&
               p_dom_board_support) {
        p_dom_board_support->publish_event(msg);
    }
}

void GreenupPremiumBSP::handle_pp_ampacity(greenup::PpAmpacity pp) {
    if (p_board_support) {
        types::board_support_common::ProximityPilot msg{};
        msg.ampacity = to_everest_ampacity(pp);
        p_board_support->publish_ac_pp_ampacity(msg);
    }
}

void GreenupPremiumBSP::handle_local_stop(greenup::TargetSlot slot) {
    types::evse_manager::StopTransactionRequest req{};
    req.reason = types::evse_manager::StopTransactionReason::Local;

    if (slot == greenup::TargetSlot::BoardSupport && p_board_support) {
        p_board_support->publish_request_stop_transaction(req);
    } else if (slot == greenup::TargetSlot::DomBoardSupport && dom_mode_ == greenup::DomSocketMode::Evse &&
               p_dom_board_support) {
        p_dom_board_support->publish_request_stop_transaction(req);
    }
}

void GreenupPremiumBSP::handle_raise_error(const greenup::ErrorDescriptor& err) {
    auto raise_on = [&](auto& impl) {
        if (impl && impl->error_factory && impl->error_manager) {
            impl->raise_error(impl->error_factory->create_error(err.error_type, "", err.message));
        }
    };

    switch (err.slot) {
    case greenup::TargetSlot::BoardSupport:
        raise_on(p_board_support);
        break;
    case greenup::TargetSlot::DomBoardSupport:
        if (dom_mode_ == greenup::DomSocketMode::Evse) {
            raise_on(p_dom_board_support);
        }
        break;
    case greenup::TargetSlot::ConnectorLock:
        raise_on(p_connector_lock);
        break;
    case greenup::TargetSlot::Powermeter:
        raise_on(p_powermeter);
        break;
    }
}

void GreenupPremiumBSP::handle_clear_error(const greenup::ErrorDescriptor& err) {
    auto clear_on = [&](auto& impl) {
        if (impl && impl->error_manager) {
            impl->clear_error(err.error_type);
        }
    };

    switch (err.slot) {
    case greenup::TargetSlot::BoardSupport:
        clear_on(p_board_support);
        break;
    case greenup::TargetSlot::DomBoardSupport:
        if (dom_mode_ == greenup::DomSocketMode::Evse) {
            clear_on(p_dom_board_support);
        }
        break;
    case greenup::TargetSlot::ConnectorLock:
        clear_on(p_connector_lock);
        break;
    case greenup::TargetSlot::Powermeter:
        clear_on(p_powermeter);
        break;
    }
}

void GreenupPremiumBSP::publish_powermeter_snapshots() {
    if (!energy_integrator_) {
        return;
    }

    if (p_powermeter) {
        const auto t2s = energy_integrator_->t2s_snapshot();
        if (t2s.valid) {
            p_powermeter->publish_powermeter(to_everest_powermeter(t2s));
        }
    }

    if (dom_mode_ == greenup::DomSocketMode::Evse && p_dom_powermeter) {
        const auto dom = energy_integrator_->dom_snapshot();
        if (dom.valid) {
            p_dom_powermeter->publish_powermeter(to_everest_powermeter(dom));
        }
    }

    if (energy_integrator_->has_grid_meter() && p_grid_powermeter) {
        const auto grid = energy_integrator_->grid_snapshot();
        if (grid.valid) {
            p_grid_powermeter->publish_powermeter(to_everest_powermeter(grid));
        }
    }
}

} // namespace module
