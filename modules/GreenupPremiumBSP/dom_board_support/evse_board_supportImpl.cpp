// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include "evse_board_supportImpl.hpp"

#include <everest/logging.hpp>

namespace module {
namespace dom_board_support {

void evse_board_supportImpl::init() {
}

void evse_board_supportImpl::ready() {
    if (mod->dom_socket_mode() != greenup::DomSocketMode::Evse) {
        return;
    }

    types::evse_board_support::HardwareCapabilities caps{};
    caps.max_current_A_import = 16.0f;
    caps.min_current_A_import = 16.0f;
    caps.max_phase_count_import = 1;
    caps.min_phase_count_import = 1;
    caps.max_current_A_export = 0.0f;
    caps.min_current_A_export = 0.0f;
    caps.max_phase_count_export = 1;
    caps.min_phase_count_export = 1;
    caps.supports_changing_phases_during_charging = false;
    caps.supports_cp_state_E = false;
    caps.connector_type = types::evse_board_support::Connector_type::IEC62196Type2Socket;

    publish_capabilities(caps);
    publish_ac_nr_of_phases_available(1);
}

void evse_board_supportImpl::shutdown() {
}

void evse_board_supportImpl::handle_enable(bool& value) {
    mod->state_mapper().dom_enable(value);
}

void evse_board_supportImpl::handle_pwm_on(double& value) {
    mod->state_mapper().dom_pwm_on(value);
}

void evse_board_supportImpl::handle_cp_state_X1() {
    mod->state_mapper().dom_cp_state_x1();
}

void evse_board_supportImpl::handle_cp_state_F() {
    mod->state_mapper().dom_cp_state_f();
}

void evse_board_supportImpl::handle_cp_state_E() {
    EVLOG_warning << "dom_board_support: cp_state_E requested, falling back to cp_state_X1";
    mod->state_mapper().dom_cp_state_e();
}

void evse_board_supportImpl::handle_allow_power_on(types::evse_board_support::PowerOnOff& value) {
    mod->state_mapper().dom_allow_power_on(value.allow_power_on);
}

void evse_board_supportImpl::handle_ac_switch_three_phases_while_charging(bool& /*value*/) {
    EVLOG_warning << "dom_board_support: ignoring ac_switch_three_phases_while_charging on 1P Schuko socket";
}

void evse_board_supportImpl::handle_ac_set_overcurrent_limit_A(double& /*value*/) {
    // Hardware overcurrent protection on 2P+T is fixed at 19.2A for 8s (E:0011)
}

} // namespace dom_board_support
} // namespace module
