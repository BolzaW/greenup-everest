// SPDX-License-Identifier: Apache-2.0

#include "AtmegaFm6Simulator.hpp"
#include "GreenupController.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <gtest/gtest.h>
#include <mutex>
#include <vector>

namespace greenup::test {
namespace {

ControllerConfig make_fast_config(const std::string& port) {
    ControllerConfig cfg{};
    cfg.serial_port = port;
    cfg.command_timeout_ms = 300;
    cfg.unlock_timeout_ms = 1000;
    cfg.bootloader_wait_ms = 50;
    cfg.keepalive_interval_ms = 2000;
    cfg.reconnect_delay_ms = 50;
    cfg.max_missed_pongs = 2;
    return cfg;
}

template <typename Predicate>
bool wait_until(Predicate&& pred, int timeout_ms = 2000) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        if (pred()) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return pred();
}

TEST(GreenupHandshakeFm6Test, FullHandshakeSwitchesToFm6AndNeverSendsForbiddenCommands) {
    SimulatorConfig sim_cfg{};
    sim_cfg.fm = 1;           // Legacy FM:1 -> must switch to FM:6
    sim_cfg.ccel = 16;        // Legacy EEPROM limit -> must unlock to CCEl:32
    sim_cfg.bt_enabled = true;  // Bluetooth ON -> must send BTNOK
    sim_cfg.reference = "059049";  // 3P 32A 2-point with 2P+T
    sim_cfg.side = 49;
    sim_cfg.ccs = 32;

    AtmegaFm6Simulator sim(sim_cfg);
    ASSERT_TRUE(sim.start());

    std::atomic<bool> connected{false};
    ChargerIdentity captured_id{};
    std::mutex id_mtx;

    ControllerCallbacks cbs{};
    cbs.on_connected = [&](const ChargerIdentity& id) {
        std::lock_guard<std::mutex> lock(id_mtx);
        captured_id = id;
        connected.store(true);
    };

    auto cfg = make_fast_config(sim.slave_path());
    cfg.min_current_A = 8;  // Must be raised to 13A because Reference 059049 is 3-phase!

    GreenupController ctrl(cfg, cbs);
    ctrl.start();

    ASSERT_TRUE(wait_until([&]() { return connected.load(); }));

    {
        std::lock_guard<std::mutex> lock(id_mtx);
        EXPECT_EQ(captured_id.software_version, "V01.19.02");
        EXPECT_EQ(captured_id.reference, "059049");
        EXPECT_EQ(captured_id.serial_number, "123456");
        EXPECT_EQ(captured_id.side, ChargerSide::Right);
        EXPECT_TRUE(captured_id.three_phase);
        EXPECT_EQ(captured_id.hardware_max_current_A, 32);
        EXPECT_EQ(captured_id.min_safe_current_A, 13);
        EXPECT_EQ(captured_id.functioning_mode, 6);
        EXPECT_FALSE(captured_id.bluetooth_enabled);
        EXPECT_TRUE(captured_id.rfid_enabled);
        EXPECT_TRUE(captured_id.rfid_usage_mode);
        EXPECT_TRUE(captured_id.t2s_enabled);
        EXPECT_FALSE(captured_id.dom_enabled);
        EXPECT_EQ(captured_id.initial_state, ChargerState::A);
        EXPECT_EQ(captured_id.synthesized_ocpp_status, OcppStatusKind::Available);
    }

    const auto cmds = sim.received_commands();
    auto has_cmd = [&](const std::string& target) {
        return std::find(cmds.begin(), cmds.end(), target) != cmds.end();
    };

    // Mandatory Pro FM:6 invariants
    EXPECT_TRUE(has_cmd("FM:6"));
    EXPECT_TRUE(has_cmd("CCEl:32"));
    EXPECT_TRUE(has_cmd("RFIDEOK"));
    EXPECT_TRUE(has_cmd("RFIDUMOK"));
    EXPECT_TRUE(has_cmd("T2COK"));
    EXPECT_TRUE(has_cmd("2PCNOK"));

    // Strictly forbidden commands (KitCom zero-bug invariants)
    EXPECT_FALSE(has_cmd("RFIDENOK"));
    EXPECT_FALSE(has_cmd("CAU?"));
    EXPECT_FALSE(has_cmd("OCPPPS?"));
    EXPECT_FALSE(has_cmd("prodModeOK"));

    ctrl.stop();
    sim.stop();
}

TEST(GreenupHandshakeFm6Test, ZeroEepromWritesWhenBoardAlreadyConfiguredAndModbusAuto) {
    SimulatorConfig sim_cfg{};
    sim_cfg.fm = 6;
    sim_cfg.ccel = 32;
    sim_cfg.bt_enabled = false;
    sim_cfg.modbus_ema = true;
    sim_cfg.modbus_dlma = false;

    AtmegaFm6Simulator sim(sim_cfg);
    ASSERT_TRUE(sim.start());

    auto cfg = make_fast_config(sim.slave_path());
    cfg.modbus_meter_mode = ModbusMeterMode::Auto;

    GreenupController ctrl(cfg, {});
    ctrl.start();

    ASSERT_TRUE(wait_until([&]() { return ctrl.is_connected(); }));

    const auto id = ctrl.identity();
    EXPECT_TRUE(id.modbus_ema);
    EXPECT_FALSE(id.modbus_dlma);
    EXPECT_EQ(sim.eeprom_write_count(), 0);

    ctrl.stop();
    sim.stop();
}

TEST(GreenupHandshakeFm6Test, ProvisionsModbusMeterWhenExplicitlyConfigured) {
    SimulatorConfig sim_cfg{};
    sim_cfg.fm = 6;
    sim_cfg.ccel = 32;
    sim_cfg.bt_enabled = false;
    sim_cfg.modbus_ema = false;
    sim_cfg.modbus_dlma = false;

    AtmegaFm6Simulator sim(sim_cfg);
    ASSERT_TRUE(sim.start());

    auto cfg = make_fast_config(sim.slave_path());
    cfg.modbus_meter_mode = ModbusMeterMode::DlmMeter;

    GreenupController ctrl(cfg, {});
    ctrl.start();

    ASSERT_TRUE(wait_until([&]() { return ctrl.is_connected(); }));

    const auto id = ctrl.identity();
    EXPECT_TRUE(id.modbus_ema);
    EXPECT_TRUE(id.modbus_dlma);
    EXPECT_EQ(sim.eeprom_write_count(), 2);

    ctrl.stop();
    sim.stop();
}

TEST(GreenupHandshakeFm6Test, SwitchFromFm1WithDlmMeterPreservesModbusDlma) {
    SimulatorConfig sim_cfg{};
    sim_cfg.fm = 1;
    sim_cfg.ccel = 16;
    sim_cfg.bt_enabled = true;
    sim_cfg.modbus_ema = false;
    sim_cfg.modbus_dlma = false;

    AtmegaFm6Simulator sim(sim_cfg);
    ASSERT_TRUE(sim.start());

    auto cfg = make_fast_config(sim.slave_path());
    cfg.modbus_meter_mode = ModbusMeterMode::DlmMeter;

    GreenupController ctrl(cfg, {});
    ctrl.start();

    ASSERT_TRUE(wait_until([&]() { return ctrl.is_connected(); }));

    const auto id = ctrl.identity();
    EXPECT_EQ(id.functioning_mode, 6);
    EXPECT_EQ(sim.fm_eeprom(), 6);
    EXPECT_EQ(sim.ccel_value(), 32);
    EXPECT_FALSE(id.bluetooth_enabled);
    EXPECT_TRUE(id.modbus_ema);
    EXPECT_TRUE(id.modbus_dlma);

    ctrl.stop();
    sim.stop();
}

TEST(GreenupHandshakeFm6Test, BtnokInFm6ReEnforcesFm6EepromAndUnlocksCcel) {
    SimulatorConfig sim_cfg{};
    sim_cfg.fm = 6;
    sim_cfg.ccel = 16;
    sim_cfg.bt_enabled = true;

    AtmegaFm6Simulator sim(sim_cfg);
    ASSERT_TRUE(sim.start());

    auto cfg = make_fast_config(sim.slave_path());
    cfg.disable_bluetooth = true;

    GreenupController ctrl(cfg, {});
    ctrl.start();

    ASSERT_TRUE(wait_until([&]() { return ctrl.is_connected(); }));

    const auto cmds = sim.received_commands();
    auto btnok_it = std::find(cmds.begin(), cmds.end(), "BTNOK");
    ASSERT_NE(btnok_it, cmds.end());
    auto fm6_it = std::find(btnok_it, cmds.end(), "FM:6");
    EXPECT_NE(fm6_it, cmds.end());
    EXPECT_EQ(sim.fm_eeprom(), 6);
    EXPECT_EQ(sim.ccel_value(), 32);
    EXPECT_FALSE(ctrl.identity().bluetooth_enabled);

    ctrl.stop();
    sim.stop();
}

TEST(GreenupHandshakeFm6Test, RecoversFromBootloaderEscAndCompletesHandshake) {
    SimulatorConfig sim_cfg{};
    sim_cfg.start_in_bootloader = true;

    AtmegaFm6Simulator sim(sim_cfg);
    ASSERT_TRUE(sim.start());
    ASSERT_TRUE(sim.in_bootloader());

    auto cfg = make_fast_config(sim.slave_path());
    GreenupController ctrl(cfg, {});
    ctrl.start();

    ASSERT_TRUE(wait_until([&]() { return ctrl.is_connected(); }, 3000));
    EXPECT_FALSE(sim.in_bootloader());
    EXPECT_EQ(ctrl.identity().functioning_mode, 6);

    ctrl.stop();
    sim.stop();
}

TEST(GreenupHandshakeFm6Test, DualPointAutoDiscoveryMatchesTargetSideLeft) {
    SimulatorConfig right_cfg{};
    right_cfg.side = 49;
    right_cfg.serial_number = "RIGHT01";
    AtmegaFm6Simulator sim_right(right_cfg);
    ASSERT_TRUE(sim_right.start());

    SimulatorConfig left_cfg{};
    left_cfg.side = 48;
    left_cfg.serial_number = "LEFT02";
    AtmegaFm6Simulator sim_left(left_cfg);
    ASSERT_TRUE(sim_left.start());

    auto cfg = make_fast_config("auto");
    cfg.candidate_ports_override = {sim_right.slave_path(), sim_left.slave_path()};
    cfg.target_side = TargetSideFilter::Left;

    GreenupController ctrl(cfg, {});
    ctrl.start();

    ASSERT_TRUE(wait_until([&]() { return ctrl.is_connected(); }, 3000));

    const auto id = ctrl.identity();
    EXPECT_EQ(id.side, ChargerSide::Left);
    EXPECT_EQ(id.serial_number, "LEFT02");
    EXPECT_EQ(id.device_path, sim_left.slave_path());

    ctrl.stop();
    sim_left.stop();
    sim_right.stop();
}

TEST(GreenupHandshakeFm6Test, HotBootDetectsAlreadyPluggedVehicleWithoutOcpppsQuery) {
    SimulatorConfig sim_cfg{};
    sim_cfg.initial_state = ChargerState::A;
    sim_cfg.initial_cp_voltage = 9;
    sim_cfg.initial_pp_ampacity = 32;

    AtmegaFm6Simulator sim(sim_cfg);
    ASSERT_TRUE(sim.start());

    auto cfg = make_fast_config(sim.slave_path());
    GreenupController ctrl(cfg, {});
    ctrl.start();

    ASSERT_TRUE(wait_until([&]() { return ctrl.is_connected(); }));

    const auto id = ctrl.identity();
    EXPECT_EQ(id.initial_state, ChargerState::A);
    EXPECT_EQ(id.initial_cp_voltage, 9);
    EXPECT_EQ(id.initial_pp_ampacity, 32);
    EXPECT_EQ(id.synthesized_ocpp_status, OcppStatusKind::PreparingT2S);

    ctrl.stop();
    sim.stop();
}

TEST(GreenupHandshakeFm6Test, ProSessionPauseStopFromStateIAndLogHygiene) {
    SimulatorConfig sim_cfg{};
    sim_cfg.modbus_ema = true;

    AtmegaFm6Simulator sim(sim_cfg);
    ASSERT_TRUE(sim.start());

    std::mutex mtx;
    std::vector<ParsedFrame> frames;
    std::vector<std::pair<LogLevel, std::string>> logs;

    ControllerCallbacks cbs{};
    cbs.on_frame = [&](const ParsedFrame& f) {
        std::lock_guard<std::mutex> lock(mtx);
        frames.push_back(f);
    };
    cbs.on_log = [&](LogLevel lvl, const std::string& msg) {
        std::lock_guard<std::mutex> lock(mtx);
        logs.emplace_back(lvl, msg);
    };

    auto cfg = make_fast_config(sim.slave_path());
    GreenupController ctrl(cfg, cbs);
    ctrl.start();

    ASSERT_TRUE(wait_until([&]() { return ctrl.is_connected(); }));

    // 1. User plugs T2S cable before badging -> anti-sequestration (unlocked, State:A, Preparing-T2S)
    sim.simulate_t2s_plug_in(32);
    ASSERT_TRUE(wait_until([&]() {
        std::lock_guard<std::mutex> lock(mtx);
        return std::any_of(frames.begin(), frames.end(), [](const ParsedFrame& f) {
            return f.type == FrameType::OcppStatus && f.ocpp_status == OcppStatusKind::PreparingT2S;
        });
    }));
    EXPECT_FALSE(sim.cable_locked());
    EXPECT_EQ(sim.current_state(), ChargerState::A);

    // 2. Auth Accepted -> RFIDA:1 + RFIDId: -> locks cable and enters State:B
    ASSERT_TRUE(ctrl.send_rfid_accepted("04A1B2C3"));
    ASSERT_TRUE(wait_until([&]() { return sim.current_state() == ChargerState::B; }));
    EXPECT_TRUE(sim.cable_locked());

    // 3. Set current 16A + CAUOK -> State:E (charging)
    ASSERT_TRUE(ctrl.set_current_limit(16));
    ASSERT_TRUE(ctrl.set_charge_authorization(true));
    ASSERT_TRUE(wait_until([&]() { return sim.current_state() == ChargerState::E; }));
    EXPECT_EQ(sim.current_setpoint_A(), 16);

    // 4. Emit 1 Hz telemetry + MID burst -> verify frames parsed AND logged strictly at Debug (Log Hygiene!)
    sim.emit_telemetry_burst();
    ASSERT_TRUE(wait_until([&]() {
        std::lock_guard<std::mutex> lock(mtx);
        return std::any_of(frames.begin(), frames.end(), [](const ParsedFrame& f) {
            return f.type == FrameType::MidEnergy;
        });
    }));

    {
        std::lock_guard<std::mutex> lock(mtx);
        for (const auto& [lvl, msg] : logs) {
            if (msg.find("CCI:") != std::string::npos ||
                msg.find("Ener:") != std::string::npos ||
                msg.find("Volt:") != std::string::npos ||
                msg.find("MP:") != std::string::npos) {
                EXPECT_LE(static_cast<int>(lvl), static_cast<int>(LogLevel::Debug))
                    << "High-frequency telemetry logged above DEBUG: " << msg;
            }
        }
    }

    // 5. Temporary pause (CAUNOK only) -> State:B, cable remains LOCKED
    ASSERT_TRUE(ctrl.set_charge_authorization(false));
    ASSERT_TRUE(wait_until([&]() { return sim.current_state() == ChargerState::B; }));
    EXPECT_TRUE(sim.cable_locked());

    // 6. Resume -> EV suspends (State:I) -> End transaction (CAUNOK + RFIDA:3) -> clean return to State:A unlocked!
    ASSERT_TRUE(ctrl.set_charge_authorization(true));
    ASSERT_TRUE(wait_until([&]() { return sim.current_state() == ChargerState::E; }));
    sim.simulate_ev_suspend();
    ASSERT_TRUE(wait_until([&]() { return sim.current_state() == ChargerState::I; }));

    ASSERT_TRUE(ctrl.send_stop_and_release_transaction());
    ASSERT_TRUE(wait_until([&]() { return sim.current_state() == ChargerState::A; }));
    EXPECT_FALSE(sim.cable_locked());

    ctrl.stop();
    sim.stop();
}

TEST(GreenupHandshakeFm6Test, AutoReconnectsAfterAtmegaRebootStateX) {
    AtmegaFm6Simulator sim{};
    ASSERT_TRUE(sim.start());

    std::atomic<int> connect_count{0};
    std::atomic<int> disconnect_count{0};

    ControllerCallbacks cbs{};
    cbs.on_connected = [&](const ChargerIdentity&) { ++connect_count; };
    cbs.on_disconnected = [&](const std::string&) { ++disconnect_count; };

    auto cfg = make_fast_config(sim.slave_path());
    GreenupController ctrl(cfg, cbs);
    ctrl.start();

    ASSERT_TRUE(wait_until([&]() { return connect_count.load() == 1; }));

    // Trigger ATmega reboot (State:X -> RaspberryPi?)
    sim.simulate_reboot();

    ASSERT_TRUE(wait_until([&]() { return disconnect_count.load() >= 1 && connect_count.load() >= 2; }, 3000));
    EXPECT_TRUE(ctrl.is_connected());

    ctrl.stop();
    sim.stop();
}

}  // namespace
}  // namespace greenup::test
