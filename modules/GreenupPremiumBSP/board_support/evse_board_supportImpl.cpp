// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include "evse_board_supportImpl.hpp"

#include <algorithm>
#include <everest/logging.hpp>

namespace module {
namespace board_support {

void evse_board_supportImpl::init() {
}

void evse_board_supportImpl::ready() {
    const int phases = mod->config.three_phase ? 3 : 1;
    const int min_safe = std::max(mod->config.min_current_A, phases == 3 ? 13 : 7);

    types::evse_board_support::HardwareCapabilities caps{};
    caps.max_current_A_import = 32.0f;
    caps.min_current_A_import = static_cast<float>(min_safe);
    caps.max_phase_count_import = phases;
    caps.min_phase_count_import = phases;
    caps.max_current_A_export = 0.0f;
    caps.min_current_A_export = 0.0f;
    caps.max_phase_count_export = 1;
    caps.min_phase_count_export = 1;
    caps.supports_changing_phases_during_charging = false;
    caps.supports_cp_state_E = false;
    caps.connector_type = types::evse_board_support::Connector_type::IEC62196Type2Socket;

    publish_capabilities(caps);
    publish_ac_nr_of_phases_available(phases);
}

void evse_board_supportImpl::shutdown() {
}

void evse_board_supportImpl::handle_enable(bool& value) {
    mod->state_mapper().t2s_enable(value);
}

void evse_board_supportImpl::handle_pwm_on(double& value) {
    mod->state_mapper().t2s_pwm_on(value);
}

void evse_board_supportImpl::handle_cp_state_X1() {
    mod->state_mapper().t2s_cp_state_x1();
}

void evse_board_supportImpl::handle_cp_state_F() {
    mod->state_mapper().t2s_cp_state_f();
}

void evse_board_supportImpl::handle_cp_state_E() {
    EVLOG_warning << "board_support: cp_state_E requested, falling back to cp_state_X1 (supports_cp_state_E=false)";
    mod->state_mapper().t2s_cp_state_e();
}

void evse_board_supportImpl::handle_allow_power_on(types::evse_board_support::PowerOnOff& value) {
    mod->state_mapper().t2s_allow_power_on(value.allow_power_on);
}

void evse_board_supportImpl::handle_ac_switch_three_phases_while_charging(bool& value) {
    EVLOG_warning << "board_support: ignoring ac_switch_three_phases_while_charging("
                  << (value ? "true" : "false") << ") — not supported by Legrand hardware";
}

void evse_board_supportImpl::handle_ac_set_overcurrent_limit_A(double& /*value*/) {
    // Hardware overcurrent protection on ATmega2560 is hardcoded at 1.2 * CC for 8s
}

} // namespace board_support
} // namespace module
