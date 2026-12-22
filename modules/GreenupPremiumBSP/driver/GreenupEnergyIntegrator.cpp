// SPDX-License-Identifier: Apache-2.0

#include "GreenupEnergyIntegrator.hpp"

#include <algorithm>

namespace greenup {

namespace {

constexpr double kMaxIntegrationDtSeconds = 10.0;

bool is_t2s_charging(ChargerState st) {
    return st == ChargerState::D || st == ChargerState::E;
}

bool is_dom_charging(ChargerState st) {
    return st == ChargerState::G || st == ChargerState::H;
}

std::string build_meter_id(const ChargerIdentity& id, const char* suffix) {
    const std::string sn = id.serial_number.empty() ? "UNKNOWN" : id.serial_number;
    const char* side_tag = (id.side == ChargerSide::Left) ? "L" : "R";
    return "LEGRAND-" + sn + "-" + side_tag + "-" + suffix;
}

} // namespace

GreenupEnergyIntegrator::GreenupEnergyIntegrator(EnergyIntegratorConfig config) :
    config_(config), three_phase_(config.three_phase_fallback) {
    meas_v1_ = config_.nominal_voltage_V;
    meas_v2_ = config_.nominal_voltage_V;
    meas_v3_ = config_.nominal_voltage_V;

    t2s_.meter_id = "LEGRAND-UNKNOWN-R-T2S";
    t2s_.voltage_v_l1 = config_.nominal_voltage_V;
    t2s_.three_phase = three_phase_;

    dom_.meter_id = "LEGRAND-UNKNOWN-R-DOM";
    dom_.voltage_v_l1 = config_.nominal_voltage_V;
    dom_.three_phase = false;

    grid_.meter_id = "LEGRAND-UNKNOWN-R-GRID";
    grid_.voltage_v_l1 = config_.nominal_voltage_V;
    grid_.three_phase = three_phase_;
}

void GreenupEnergyIntegrator::on_connected(const ChargerIdentity& identity) {
    std::lock_guard<std::mutex> lock(mutex_);
    state_ = identity.initial_state;
    mains_loss_ = (identity.initial_error_code == 12);
    three_phase_ = identity.three_phase;
    modbus_ema_ = identity.modbus_ema;
    modbus_dlma_ = identity.modbus_dlma;

    const bool has_billing_mid = (modbus_ema_ && !modbus_dlma_);
    const bool has_grid = (modbus_ema_ && modbus_dlma_);

    t2s_.meter_id = build_meter_id(identity, "T2S");
    t2s_.three_phase = three_phase_;
    t2s_.has_mid_meter = has_billing_mid;
    t2s_.valid = true;

    dom_.meter_id = build_meter_id(identity, "DOM");
    dom_.three_phase = false;
    dom_.has_mid_meter = has_billing_mid;
    dom_.valid = (config_.dom_mode == DomSocketMode::Evse);

    grid_.meter_id = build_meter_id(identity, "GRID");
    grid_.three_phase = three_phase_;
    grid_.has_mid_meter = has_grid;
    grid_.valid = has_grid;

    t2s_last_ts_.reset();
    t2s_last_power_w_ = 0.0;
    dom_last_ts_.reset();
    dom_last_power_w_ = 0.0;
    last_mid_wh_import_.reset();
    last_mid_wh_export_.reset();
}

void GreenupEnergyIntegrator::on_disconnected() {
    std::lock_guard<std::mutex> lock(mutex_);
    state_ = ChargerState::Disconnected;
    const auto now = std::chrono::steady_clock::now();
    zero_t2s_instantaneous_locked(now);
    zero_dom_instantaneous_locked(now);
    t2s_last_ts_.reset();
    dom_last_ts_.reset();
}

double GreenupEnergyIntegrator::effective_voltage_l1_locked() const {
    if (mains_loss_) {
        return 0.0;
    }
    return has_measured_voltage_ ? meas_v1_ : config_.nominal_voltage_V;
}

double GreenupEnergyIntegrator::effective_voltage_l2_locked() const {
    if (mains_loss_) {
        return 0.0;
    }
    return has_measured_voltage_ ? meas_v2_ : config_.nominal_voltage_V;
}

double GreenupEnergyIntegrator::effective_voltage_l3_locked() const {
    if (mains_loss_) {
        return 0.0;
    }
    return has_measured_voltage_ ? meas_v3_ : config_.nominal_voltage_V;
}

void GreenupEnergyIntegrator::integrate_t2s_fallback_locked(double new_power_w,
                                                            std::chrono::steady_clock::time_point now) {
    if (t2s_last_ts_.has_value()) {
        const double dt_s = std::chrono::duration<double>(now - *t2s_last_ts_).count();
        if (dt_s > 0.0 && dt_s <= kMaxIntegrationDtSeconds) {
            const double avg_w = 0.5 * (t2s_last_power_w_ + new_power_w);
            if (avg_w > 0.0) {
                t2s_.energy_wh_import += avg_w * (dt_s / 3600.0);
            }
        }
    }
    t2s_last_ts_ = now;
    t2s_last_power_w_ = new_power_w;
}

void GreenupEnergyIntegrator::integrate_dom_fallback_locked(double new_power_w,
                                                            std::chrono::steady_clock::time_point now) {
    if (dom_last_ts_.has_value()) {
        const double dt_s = std::chrono::duration<double>(now - *dom_last_ts_).count();
        if (dt_s > 0.0 && dt_s <= kMaxIntegrationDtSeconds) {
            const double avg_w = 0.5 * (dom_last_power_w_ + new_power_w);
            if (avg_w > 0.0) {
                dom_.energy_wh_import += avg_w * (dt_s / 3600.0);
            }
        }
    }
    dom_last_ts_ = now;
    dom_last_power_w_ = new_power_w;
}

void GreenupEnergyIntegrator::zero_t2s_instantaneous_locked(std::chrono::steady_clock::time_point now) {
    if (!t2s_.has_mid_meter && t2s_last_ts_.has_value()) {
        integrate_t2s_fallback_locked(0.0, now);
    }
    t2s_last_ts_.reset();
    t2s_last_power_w_ = 0.0;
    t2s_.current_a_l1 = 0.0;
    t2s_.current_a_l2 = 0.0;
    t2s_.current_a_l3 = 0.0;
    t2s_.power_w_l1 = 0.0;
    t2s_.power_w_l2 = 0.0;
    t2s_.power_w_l3 = 0.0;
    t2s_.power_w_total = 0.0;
    t2s_.var_l1 = 0.0;
    t2s_.var_l2 = 0.0;
    t2s_.var_l3 = 0.0;
    t2s_.var_total = 0.0;
}

void GreenupEnergyIntegrator::zero_dom_instantaneous_locked(std::chrono::steady_clock::time_point now) {
    if (!dom_.has_mid_meter && dom_last_ts_.has_value()) {
        integrate_dom_fallback_locked(0.0, now);
    }
    dom_last_ts_.reset();
    dom_last_power_w_ = 0.0;
    dom_.current_a_l1 = 0.0;
    dom_.power_w_l1 = 0.0;
    dom_.power_w_total = 0.0;
    dom_.var_l1 = 0.0;
    dom_.var_total = 0.0;
}

void GreenupEnergyIntegrator::on_frame(const ParsedFrame& frame, std::chrono::steady_clock::time_point now) {
    std::lock_guard<std::mutex> lock(mutex_);

    const bool billing_mid = (modbus_ema_ && !modbus_dlma_);
    const bool grid_dlm = (modbus_ema_ && modbus_dlma_);

    switch (frame.type) {
    case FrameType::State: {
        const ChargerState prev = state_;
        state_ = frame.state;
        if (is_t2s_charging(prev) && !is_t2s_charging(state_)) {
            zero_t2s_instantaneous_locked(now);
        }
        if (is_dom_charging(prev) && !is_dom_charging(state_)) {
            zero_dom_instantaneous_locked(now);
        }
        break;
    }

    case FrameType::ErrorCode: {
        mains_loss_ = (frame.int_value == 12);
        const double v1 = effective_voltage_l1_locked();
        const double v2 = effective_voltage_l2_locked();
        const double v3 = effective_voltage_l3_locked();
        t2s_.voltage_v_l1 = v1;
        if (three_phase_) {
            t2s_.voltage_v_l2 = v2;
            t2s_.voltage_v_l3 = v3;
        }
        dom_.voltage_v_l1 = v1;
        break;
    }

    case FrameType::MidVoltage: {
        has_measured_voltage_ = true;
        meas_v1_ = frame.mid_voltage.v1_V;
        if (frame.mid_voltage.three_phase) {
            meas_v2_ = frame.mid_voltage.v2_V;
            meas_v3_ = frame.mid_voltage.v3_V;
        } else {
            meas_v2_ = meas_v1_;
            meas_v3_ = meas_v1_;
        }

        const double v1 = effective_voltage_l1_locked();
        const double v2 = effective_voltage_l2_locked();
        const double v3 = effective_voltage_l3_locked();

        t2s_.voltage_v_l1 = v1;
        if (three_phase_) {
            t2s_.voltage_v_l2 = v2;
            t2s_.voltage_v_l3 = v3;
        }
        dom_.voltage_v_l1 = v1;
        if (grid_dlm) {
            grid_.voltage_v_l1 = v1;
            if (three_phase_ || frame.mid_voltage.three_phase) {
                grid_.three_phase = true;
                grid_.voltage_v_l2 = v2;
                grid_.voltage_v_l3 = v3;
            }
            grid_.valid = true;
        }
        break;
    }

    case FrameType::MidFrequency: {
        meas_freq_ = frame.double_value;
        t2s_.frequency_hz = meas_freq_;
        dom_.frequency_hz = meas_freq_;
        if (grid_dlm) {
            grid_.frequency_hz = meas_freq_;
        }
        break;
    }

    case FrameType::MidEnergy: {
        const double wh_imp = std::max(0.0, frame.mid_energy.wh_import);
        const double wh_exp = std::max(0.0, frame.mid_energy.wh_export);

        if (grid_dlm) {
            grid_.energy_wh_import = std::max(grid_.energy_wh_import, wh_imp);
            grid_.energy_wh_export = std::max(grid_.energy_wh_export, wh_exp);
            grid_.valid = true;
            break;
        }

        if (billing_mid) {
            if (!last_mid_wh_import_.has_value()) {
                last_mid_wh_import_ = wh_imp;
                last_mid_wh_export_ = wh_exp;
                // When DOM EVSE is disabled, seed T2S directly with the real hardware MID register
                if (config_.dom_mode != DomSocketMode::Evse && t2s_.energy_wh_import == 0.0) {
                    t2s_.energy_wh_import = wh_imp;
                    t2s_.energy_wh_export = wh_exp;
                }
            } else {
                const double delta_imp = std::max(0.0, wh_imp - *last_mid_wh_import_);
                const double prev_exp = last_mid_wh_export_.value_or(wh_exp);
                const double delta_exp = std::max(0.0, wh_exp - prev_exp);
                last_mid_wh_import_ = wh_imp;
                last_mid_wh_export_ = wh_exp;

                if (is_dom_charging(state_) && config_.dom_mode == DomSocketMode::Evse) {
                    dom_.energy_wh_import += delta_imp;
                    dom_.energy_wh_export += delta_exp;
                } else {
                    t2s_.energy_wh_import += delta_imp;
                    t2s_.energy_wh_export += delta_exp;
                }
            }
            t2s_.has_mid_meter = true;
            t2s_.valid = true;
        }
        break;
    }

    case FrameType::MidPower: {
        const auto& mp = frame.mid_power;
        const double p_tot = mp.three_phase ? (mp.p1_W + mp.p2_W + mp.p3_W) : mp.p1_W;
        const double q_tot = mp.three_phase ? (mp.q1_var + mp.q2_var + mp.q3_var) : mp.q1_var;

        auto assign_mp = [&](MeterSnapshot& target) {
            target.power_w_l1 = mp.p1_W;
            target.var_l1 = mp.q1_var;
            if (mp.three_phase) {
                target.power_w_l2 = mp.p2_W;
                target.power_w_l3 = mp.p3_W;
                target.var_l2 = mp.q2_var;
                target.var_l3 = mp.q3_var;
                target.three_phase = true;
            }
            target.power_w_total = p_tot;
            target.var_total = q_tot;
            target.has_reactive_power = true;
            target.valid = true;
        };

        if (grid_dlm) {
            assign_mp(grid_);
        } else if (billing_mid) {
            if (is_dom_charging(state_) && config_.dom_mode == DomSocketMode::Evse) {
                assign_mp(dom_);
            } else {
                assign_mp(t2s_);
            }
        }
        break;
    }

    case FrameType::DlmCurrentMeasurement: {
        if (grid_dlm) {
            grid_.current_a_l1 = frame.currents.l1_A;
            if (frame.currents.phase_count >= 3) {
                grid_.three_phase = true;
                grid_.current_a_l2 = frame.currents.l2_A;
                grid_.current_a_l3 = frame.currents.l3_A;
            }
            grid_.voltage_v_l1 = effective_voltage_l1_locked();
            if (grid_.three_phase) {
                grid_.voltage_v_l2 = effective_voltage_l2_locked();
                grid_.voltage_v_l3 = effective_voltage_l3_locked();
            }
            grid_.frequency_hz = meas_freq_;
            grid_.valid = true;
        }
        break;
    }

    case FrameType::CurrentMeasurement: {
        const double v1 = effective_voltage_l1_locked();
        const double v2 = effective_voltage_l2_locked();
        const double v3 = effective_voltage_l3_locked();

        if (is_dom_charging(state_)) {
            const double i1 = std::max(0.0, frame.currents.l1_A);
            dom_.current_a_l1 = i1;
            dom_.voltage_v_l1 = v1;
            dom_.frequency_hz = meas_freq_;
            if (!billing_mid) {
                const double p1 = v1 * i1;
                dom_.power_w_l1 = p1;
                dom_.power_w_total = p1;
                integrate_dom_fallback_locked(p1, now);
            }
            dom_.valid = (config_.dom_mode == DomSocketMode::Evse);
        } else if (is_t2s_charging(state_)) {
            const double i1 = std::max(0.0, frame.currents.l1_A);
            const double i2 = three_phase_ ? std::max(0.0, frame.currents.l2_A) : 0.0;
            const double i3 = three_phase_ ? std::max(0.0, frame.currents.l3_A) : 0.0;

            t2s_.current_a_l1 = i1;
            t2s_.voltage_v_l1 = v1;
            t2s_.frequency_hz = meas_freq_;
            if (three_phase_) {
                t2s_.current_a_l2 = i2;
                t2s_.current_a_l3 = i3;
                t2s_.voltage_v_l2 = v2;
                t2s_.voltage_v_l3 = v3;
            }
            if (!billing_mid) {
                const double p1 = v1 * i1;
                const double p2 = three_phase_ ? (v2 * i2) : 0.0;
                const double p3 = three_phase_ ? (v3 * i3) : 0.0;
                const double p_tot = p1 + p2 + p3;
                t2s_.power_w_l1 = p1;
                if (three_phase_) {
                    t2s_.power_w_l2 = p2;
                    t2s_.power_w_l3 = p3;
                }
                t2s_.power_w_total = p_tot;
                integrate_t2s_fallback_locked(p_tot, now);
            }
            t2s_.valid = true;
        } else {
            zero_t2s_instantaneous_locked(now);
            zero_dom_instantaneous_locked(now);
            t2s_.voltage_v_l1 = v1;
            if (three_phase_) {
                t2s_.voltage_v_l2 = v2;
                t2s_.voltage_v_l3 = v3;
            }
            dom_.voltage_v_l1 = v1;
        }
        break;
    }

    default:
        break;
    }
}

MeterSnapshot GreenupEnergyIntegrator::t2s_snapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return t2s_;
}

MeterSnapshot GreenupEnergyIntegrator::dom_snapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return dom_;
}

MeterSnapshot GreenupEnergyIntegrator::grid_snapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return grid_;
}

bool GreenupEnergyIntegrator::has_grid_meter() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return modbus_ema_ && modbus_dlma_;
}

} // namespace greenup
