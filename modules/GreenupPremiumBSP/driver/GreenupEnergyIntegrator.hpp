// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "GreenupController.hpp"
#include "GreenupProtocol.hpp"

#include <chrono>
#include <mutex>
#include <optional>
#include <string>

namespace greenup {

/// Configuration for `GreenupEnergyIntegrator`.
struct EnergyIntegratorConfig {
    double nominal_voltage_V{230.0};
    bool three_phase_fallback{false};
    DomSocketMode dom_mode{DomSocketMode::Disabled};
};

/// EVerest-agnostic powermeter snapshot for T2S, DOM (2P+T), or Grid (DLM) slots.
struct MeterSnapshot {
    std::string meter_id;
    double energy_wh_import{0.0};
    double energy_wh_export{0.0};
    double power_w_total{0.0};
    double power_w_l1{0.0};
    double power_w_l2{0.0};
    double power_w_l3{0.0};
    double var_total{0.0};
    double var_l1{0.0};
    double var_l2{0.0};
    double var_l3{0.0};
    double voltage_v_l1{230.0};
    double voltage_v_l2{0.0};
    double voltage_v_l3{0.0};
    double current_a_l1{0.0};
    double current_a_l2{0.0};
    double current_a_l3{0.0};
    double frequency_hz{50.0};
    bool three_phase{false};
    bool has_mid_meter{false};
    bool has_reactive_power{false};
    bool valid{false};
};

/// Routes MID RS485 telemetry (`Ener:`, `Volt:`, `Freq:`, `MP:`, `DLMCI:`) and internal CT
/// fallback (`CCI:` trapezoidal integration) into separate monotonic Wh registers for T2S,
/// 2P+T (`dom_powermeter`), and building head DLM (`grid_powermeter`).
class GreenupEnergyIntegrator {
public:
    explicit GreenupEnergyIntegrator(EnergyIntegratorConfig config = {});

    /// Applies charger identity (SN, Side, 3P, ModbusEMA, ModbusDLMA) while preserving monotonic Wh counters.
    void on_connected(const ChargerIdentity& identity);

    /// Zeroes instantaneous power/current on disconnect while preserving monotonic Wh counters.
    void on_disconnected();

    /// Feeds a parsed ATmega RX frame into the integrator.
    void on_frame(const ParsedFrame& frame,
                  std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now());

    /// Returns the latest snapshot for the main Type 2S `powermeter` slot.
    MeterSnapshot t2s_snapshot() const;

    /// Returns the latest snapshot for the auxiliary 2P+T `dom_powermeter` slot.
    MeterSnapshot dom_snapshot() const;

    /// Returns the latest snapshot for the building/head DLM `grid_powermeter` slot.
    MeterSnapshot grid_snapshot() const;

    /// Returns true if an external building DLM meter (`ModbusEMA:1` + `ModbusDLMA:1`) is active.
    bool has_grid_meter() const;

private:
    void integrate_t2s_fallback_locked(double new_power_w, std::chrono::steady_clock::time_point now);
    void integrate_dom_fallback_locked(double new_power_w, std::chrono::steady_clock::time_point now);
    void zero_t2s_instantaneous_locked(std::chrono::steady_clock::time_point now);
    void zero_dom_instantaneous_locked(std::chrono::steady_clock::time_point now);
    double effective_voltage_l1_locked() const;
    double effective_voltage_l2_locked() const;
    double effective_voltage_l3_locked() const;

    EnergyIntegratorConfig config_;
    mutable std::mutex mutex_;

    ChargerState state_{ChargerState::Disconnected};
    bool mains_loss_{false};
    bool three_phase_{false};
    bool modbus_ema_{false};
    bool modbus_dlma_{false};

    // Measured voltage/frequency from MID/DLM meter if present
    bool has_measured_voltage_{false};
    double meas_v1_{230.0};
    double meas_v2_{230.0};
    double meas_v3_{230.0};
    double meas_freq_{50.0};

    // Previous raw MID register for delta separation between T2S and DOM
    std::optional<double> last_mid_wh_import_;
    std::optional<double> last_mid_wh_export_;

    // Fallback trapezoidal integration state
    std::optional<std::chrono::steady_clock::time_point> t2s_last_ts_;
    double t2s_last_power_w_{0.0};
    std::optional<std::chrono::steady_clock::time_point> dom_last_ts_;
    double dom_last_power_w_{0.0};

    MeterSnapshot t2s_{};
    MeterSnapshot dom_{};
    MeterSnapshot grid_{};
};

}  // namespace greenup
