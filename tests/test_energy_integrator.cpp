// SPDX-License-Identifier: Apache-2.0

#include "GreenupEnergyIntegrator.hpp"

#include <chrono>
#include <gtest/gtest.h>

namespace greenup::test {
namespace {

ChargerIdentity make_meter_identity(bool three_phase, bool ema, bool dlma, ChargerSide side = ChargerSide::Right) {
    ChargerIdentity id{};
    id.serial_number = "654321";
    id.side = side;
    id.three_phase = three_phase;
    id.modbus_ema = ema;
    id.modbus_dlma = dlma;
    id.initial_state = ChargerState::A;
    return id;
}

TEST(GreenupEnergyIntegratorTest, MidRs485SeparatesT2sAndDomBillingIndexes) {
    EnergyIntegratorConfig cfg{};
    cfg.nominal_voltage_V = 230.0;
    cfg.dom_mode = DomSocketMode::Evse;

    GreenupEnergyIntegrator integrator(cfg);
    integrator.on_connected(make_meter_identity(/*3p=*/false, /*ema=*/true, /*dlma=*/false));

    EXPECT_EQ(integrator.t2s_snapshot().meter_id, "LEGRAND-654321-R-T2S");
    EXPECT_EQ(integrator.dom_snapshot().meter_id, "LEGRAND-654321-R-DOM");
    EXPECT_FALSE(integrator.has_grid_meter());

    // Initial MID baseline register (10000 Wh)
    integrator.on_frame(parse_frame("Ener:10000.0;0.0;50.0;0.0"));
    integrator.on_frame(parse_frame("Volt:231.5"));
    integrator.on_frame(parse_frame("Freq:50.02"));

    // 1. T2S charging (State:E) -> +250.5 Wh goes to T2S only
    integrator.on_frame(parse_frame("State:E"));
    integrator.on_frame(parse_frame("MP:3680.0;20.0;3680.1"));
    integrator.on_frame(parse_frame("CCI:16.00;0.00;0.00"));
    integrator.on_frame(parse_frame("Ener:10250.5;0.0;55.0;0.0"));

    auto t2s = integrator.t2s_snapshot();
    auto dom = integrator.dom_snapshot();
    EXPECT_NEAR(t2s.energy_wh_import, 250.5, 1e-6);
    EXPECT_NEAR(t2s.power_w_total, 3680.0, 1e-6);
    EXPECT_NEAR(t2s.voltage_v_l1, 231.5, 1e-6);
    EXPECT_NEAR(t2s.frequency_hz, 50.02, 1e-6);
    EXPECT_NEAR(t2s.current_a_l1, 16.0, 1e-6);
    EXPECT_NEAR(dom.energy_wh_import, 0.0, 1e-6);

    // 2. Stop T2S -> start DOM 2P+T (State:H) -> +120.0 Wh goes to DOM only
    integrator.on_frame(parse_frame("State:A"));
    EXPECT_DOUBLE_EQ(integrator.t2s_snapshot().power_w_total, 0.0);
    EXPECT_DOUBLE_EQ(integrator.t2s_snapshot().current_a_l1, 0.0);

    integrator.on_frame(parse_frame("State:H"));
    integrator.on_frame(parse_frame("MP:2300.0;10.0;2300.0"));
    integrator.on_frame(parse_frame("CCI:10.00;0.00;0.00"));
    integrator.on_frame(parse_frame("Ener:10370.5;0.0;58.0;0.0"));

    EXPECT_NEAR(integrator.t2s_snapshot().energy_wh_import, 250.5, 1e-6);
    EXPECT_NEAR(integrator.dom_snapshot().energy_wh_import, 120.0, 1e-6);
    EXPECT_NEAR(integrator.dom_snapshot().power_w_total, 2300.0, 1e-6);
}

TEST(GreenupEnergyIntegratorTest, FallbackTrapezoidalIntegrationIsMonotonicAcrossSessions) {
    EnergyIntegratorConfig cfg{};
    cfg.nominal_voltage_V = 230.0;
    cfg.dom_mode = DomSocketMode::Disabled;

    GreenupEnergyIntegrator integrator(cfg);
    integrator.on_connected(make_meter_identity(/*3p=*/true, /*ema=*/false, /*dlma=*/false, ChargerSide::Left));
    EXPECT_EQ(integrator.t2s_snapshot().meter_id, "LEGRAND-654321-L-T2S");

    const auto t0 = std::chrono::steady_clock::now();
    integrator.on_frame(parse_frame("State:E"), t0);

    // 3-phase 16A * 230V * 3 = 11040 W for 10 seconds -> 11040 * (10 / 3600) = 30.6667 Wh
    integrator.on_frame(parse_frame("CCI:16.0;16.0;16.0"), t0);
    integrator.on_frame(parse_frame("CCI:16.0;16.0;16.0"), t0 + std::chrono::seconds(10));

    const double expected_wh = 11040.0 * (10.0 / 3600.0);
    EXPECT_NEAR(integrator.t2s_snapshot().energy_wh_import, expected_wh, 1e-4);
    EXPECT_NEAR(integrator.t2s_snapshot().power_w_total, 11040.0, 1e-4);

    // End session & reconnect -> monotonic counter MUST NOT reset!
    integrator.on_frame(parse_frame("State:A"), t0 + std::chrono::seconds(10));
    EXPECT_DOUBLE_EQ(integrator.t2s_snapshot().power_w_total, 0.0);
    EXPECT_NEAR(integrator.t2s_snapshot().energy_wh_import, expected_wh, 1e-4);

    integrator.on_disconnected();
    integrator.on_connected(make_meter_identity(/*3p=*/true, /*ema=*/false, /*dlma=*/false, ChargerSide::Left));
    EXPECT_NEAR(integrator.t2s_snapshot().energy_wh_import, expected_wh, 1e-4);

    // Mains loss E:0012 drops reported voltage to 0V; E:0000 restores nominal voltage
    integrator.on_frame(parse_frame("E:0012"), t0 + std::chrono::seconds(12));
    EXPECT_DOUBLE_EQ(integrator.t2s_snapshot().voltage_v_l1, 0.0);
    integrator.on_frame(parse_frame("E:0000"), t0 + std::chrono::seconds(14));
    EXPECT_DOUBLE_EQ(integrator.t2s_snapshot().voltage_v_l1, 230.0);
}

TEST(GreenupEnergyIntegratorTest, GridDlmMeterRoutesToGridPowermeterSlot) {
    GreenupEnergyIntegrator integrator{};
    integrator.on_connected(make_meter_identity(/*3p=*/true, /*ema=*/true, /*dlma=*/true));

    EXPECT_TRUE(integrator.has_grid_meter());
    EXPECT_EQ(integrator.grid_snapshot().meter_id, "LEGRAND-654321-R-GRID");

    integrator.on_frame(parse_frame("Volt:230.0;231.0;229.0;400.0;401.0;399.0"));
    integrator.on_frame(parse_frame("Freq:49.98"));
    integrator.on_frame(parse_frame("MP:5000.0;100.0;5001.0;3000.0;50.0;3000.4;2000.0;20.0;2000.1"));
    integrator.on_frame(parse_frame("DLMCI:22.0;13.0;8.7"));

    const auto grid = integrator.grid_snapshot();
    EXPECT_TRUE(grid.valid);
    EXPECT_TRUE(grid.three_phase);
    EXPECT_NEAR(grid.power_w_total, 10000.0, 1e-4);
    EXPECT_NEAR(grid.var_total, 170.0, 1e-4);
    EXPECT_NEAR(grid.current_a_l1, 22.0, 1e-4);
    EXPECT_NEAR(grid.current_a_l2, 13.0, 1e-4);
    EXPECT_NEAR(grid.current_a_l3, 8.7, 1e-4);
    EXPECT_NEAR(grid.voltage_v_l2, 231.0, 1e-4);
    EXPECT_NEAR(grid.frequency_hz, 49.98, 1e-4);
}

}  // namespace
}  // namespace greenup::test
