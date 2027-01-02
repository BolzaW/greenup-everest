// SPDX-License-Identifier: Apache-2.0

#include "GreenupController.hpp"
#include "GreenupEnergyIntegrator.hpp"
#include "GreenupStateMapper.hpp"
#include "SimBoardFixture.hpp"
#include "UsbAcmRfidReader.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <gtest/gtest.h>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace greenup::test {
namespace {

template <typename Predicate> bool wait_until(Predicate&& pred, int timeout_ms = 2500) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        if (pred()) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return pred();
}

struct SilRig {
    SimBoardFixture sim;
    std::unique_ptr<GreenupController> ctrl;
    std::unique_ptr<GreenupStateMapper> mapper;
    std::unique_ptr<GreenupEnergyIntegrator> energy;

    std::mutex mtx;
    std::vector<std::pair<TargetSlot, BspEventKind>> events;
    std::vector<PpAmpacity> pp_events;
    std::vector<ErrorDescriptor> raised_errors;
    std::vector<ErrorDescriptor> cleared_errors;
    std::atomic<int> connect_count{0};
    std::atomic<int> disconnect_count{0};

    explicit SilRig(greenup::sim::BoardConfig sim_cfg = {}, DomSocketMode dom_mode = DomSocketMode::Disabled) :
        sim(std::move(sim_cfg)) {
        EXPECT_TRUE(sim.start());

        EnergyIntegratorConfig ecfg{};
        ecfg.dom_mode = dom_mode;
        energy = std::make_unique<GreenupEnergyIntegrator>(ecfg);

        StateMapperActions actions{};
        actions.emit_bsp_event = [this](TargetSlot slot, BspEventKind ev) {
            std::lock_guard<std::mutex> lock(mtx);
            events.emplace_back(slot, ev);
        };
        actions.emit_pp_ampacity = [this](PpAmpacity pp) {
            std::lock_guard<std::mutex> lock(mtx);
            pp_events.push_back(pp);
        };
        actions.raise_error = [this](const ErrorDescriptor& err) {
            std::lock_guard<std::mutex> lock(mtx);
            raised_errors.push_back(err);
        };
        actions.clear_error = [this](const ErrorDescriptor& err) {
            std::lock_guard<std::mutex> lock(mtx);
            cleared_errors.push_back(err);
        };
        actions.send_command = [this](std::string cmd, bool coalesce) {
            if (ctrl) {
                ctrl->enqueue_command(std::move(cmd), coalesce);
            }
        };
        mapper = std::make_unique<GreenupStateMapper>(std::move(actions), dom_mode);

        ControllerConfig ccfg{};
        ccfg.serial_port = sim.port_path();
        ccfg.dom_socket_mode = dom_mode;
        ccfg.command_timeout_ms = 300;
        ccfg.bootloader_wait_ms = 50;
        ccfg.reconnect_delay_ms = 50;

        ControllerCallbacks cbs{};
        cbs.on_connected = [this](const ChargerIdentity& id) {
            energy->on_connected(id);
            mapper->on_connected(id);
            ++connect_count;
        };
        cbs.on_disconnected = [this](const std::string& reason) {
            energy->on_disconnected();
            mapper->on_disconnected(reason);
            ++disconnect_count;
        };
        cbs.on_frame = [this](const ParsedFrame& f) {
            mapper->on_frame(f);
            energy->on_frame(f);
        };

        ctrl = std::make_unique<GreenupController>(ccfg, cbs);
        ctrl->start();
    }

    ~SilRig() {
        if (ctrl) {
            ctrl->stop();
        }
        sim.stop();
    }
};

// Matrix 1: Mono-connector charger (0 580 01) WITHOUT physical RFID reader + EVCC RemoteStart
TEST(KitComZeroBugRegressionMatrix, Scenario1_NoPhysicalRfidAndRemoteStart) {
    // Probing absent /dev/ttyACM99 must return false cleanly without exceptions
    EXPECT_FALSE(rfid::UsbAcmRfidReader::probe_device("/dev/nonexistent_greenup_ttyACM99"));

    greenup::sim::BoardConfig sim_cfg{};
    sim_cfg.reference = "058001"; // 1P 32A mono, no domestic socket
    sim_cfg.side = 49;
    SilRig rig(sim_cfg);

    ASSERT_TRUE(wait_until([&]() { return rig.connect_count.load() == 1; }));

    // Verify RFIDE=1 + RFIDUM=1 invariant enforced, NEVER RFIDENOK
    const auto snap = rig.sim.snapshot();
    EXPECT_TRUE(snap.rfid_enabled);
    EXPECT_TRUE(snap.rfid_usage_mode);
    const auto cmds = snap.rx_commands;
    EXPECT_NE(std::find(cmds.begin(), cmds.end(), "RFIDE?"), cmds.end());
    EXPECT_NE(std::find(cmds.begin(), cmds.end(), "RFIDUM?"), cmds.end());
    EXPECT_EQ(std::find(cmds.begin(), cmds.end(), "RFIDENOK"), cmds.end());

    // Plug EV -> stays unlocked in State:A, emits Preparing-T2S -> BspEvent::B
    rig.sim.engine().plug_t2s(32);
    ASSERT_TRUE(wait_until([&]() {
        std::lock_guard<std::mutex> lock(rig.mtx);
        return !rig.events.empty() && rig.events.back().second == BspEventKind::B;
    }));
    EXPECT_FALSE(rig.sim.snapshot().cable_locked);
    EXPECT_EQ(rig.sim.snapshot().state, ChargerState::A);

    // OCPP RemoteStartTransaction -> EvseManager calls pwm_on(26.67%) [16A] + EV closes S2
    rig.mapper->t2s_pwm_on(26.67);
    ASSERT_TRUE(wait_until([&]() { return rig.sim.snapshot().cable_locked; }));
    rig.sim.engine().ev_request_charge();
    ASSERT_TRUE(wait_until([&]() { return rig.mapper->t2s_relay_on(); }));
    EXPECT_EQ(rig.sim.snapshot().state, ChargerState::E);
    EXPECT_EQ(rig.sim.snapshot().cc, 16);
    EXPECT_TRUE(rig.sim.snapshot().cable_locked);
}

// Matrix 2: Stop & clean restart from State:I (SuspendedEV) without unplugging cable
TEST(KitComZeroBugRegressionMatrix, Scenario2_StopAndRestartFromStateISuspendedEV) {
    SilRig rig{};
    ASSERT_TRUE(wait_until([&]() { return rig.connect_count.load() == 1; }));

    // Session 1: plug -> RemoteStart -> charging -> EV suspends (State:I)
    rig.sim.engine().plug_t2s(32);
    ASSERT_TRUE(wait_until([&]() {
        std::lock_guard<std::mutex> lock(rig.mtx);
        return !rig.events.empty() && rig.events.back().second == BspEventKind::B;
    }));
    rig.mapper->t2s_pwm_on(26.67);
    ASSERT_TRUE(wait_until([&]() { return rig.sim.snapshot().cable_locked; }));
    rig.sim.engine().ev_request_charge();
    ASSERT_TRUE(wait_until([&]() { return rig.mapper->t2s_relay_on(); }));

    rig.sim.engine().ev_suspend_charge();
    ASSERT_TRUE(
        wait_until([&]() { return rig.sim.snapshot().state == ChargerState::I && !rig.mapper->t2s_relay_on(); }));

    // End transaction from State:I -> CAUNOK + RFIDA:3 -> cleanly back to State:A unlocked
    rig.mapper->t2s_cp_state_x1();
    rig.mapper->t2s_unlock();
    ASSERT_TRUE(
        wait_until([&]() { return rig.sim.snapshot().state == ChargerState::A && !rig.sim.snapshot().cable_locked; }));

    // Session 2 (cable still plugged -> Preparing-T2S -> new RemoteStart at 10A)
    rig.sim.engine().plug_t2s(32);
    ASSERT_TRUE(wait_until([&]() {
        std::lock_guard<std::mutex> lock(rig.mtx);
        return !rig.events.empty() && rig.events.back().second == BspEventKind::B;
    }));
    rig.mapper->t2s_pwm_on(16.67); // 10A
    ASSERT_TRUE(wait_until([&]() { return rig.sim.snapshot().cable_locked; }));
    rig.sim.engine().ev_request_charge();
    ASSERT_TRUE(wait_until([&]() { return rig.mapper->t2s_relay_on(); }));
    EXPECT_EQ(rig.sim.snapshot().state, ChargerState::E);
    EXPECT_EQ(rig.sim.snapshot().cc, 10);
}

// Matrix 3: EVCC Smart Charging dynamic modulation (CC:%02d) + 0A pause (CAUNOK) + zero EEPROM wear
TEST(KitComZeroBugRegressionMatrix, Scenario3_SmartChargingModulationZeroAPauseZeroEepromWear) {
    greenup::sim::BoardConfig sim_cfg{};
    sim_cfg.initial_fm = 6;
    sim_cfg.ccel = 32;
    sim_cfg.bt_enabled = false;
    SilRig rig(sim_cfg);
    ASSERT_TRUE(wait_until([&]() { return rig.connect_count.load() == 1; }));

    rig.sim.engine().plug_t2s(32);
    ASSERT_TRUE(wait_until([&]() {
        std::lock_guard<std::mutex> lock(rig.mtx);
        return !rig.events.empty() && rig.events.back().second == BspEventKind::B;
    }));

    // Start at 32A -> step down to 8A (strict 2-digit CC:08!)
    rig.mapper->t2s_pwm_on(53.33); // 32A
    ASSERT_TRUE(wait_until([&]() { return rig.sim.snapshot().cable_locked; }));
    rig.sim.engine().ev_request_charge();
    ASSERT_TRUE(wait_until([&]() { return rig.sim.snapshot().state == ChargerState::E; }));
    EXPECT_EQ(rig.sim.snapshot().cc, 32);

    rig.mapper->t2s_pwm_on(13.33); // 8A
    ASSERT_TRUE(wait_until([&]() { return rig.sim.snapshot().cc == 8; }));
    const auto cmds = rig.sim.snapshot().rx_commands;
    EXPECT_NE(std::find(cmds.begin(), cmds.end(), "CC:08"), cmds.end());

    // 0A DLM pause -> cp_state_X1 -> CAUNOK only -> State:W -> State:B with cable STILL LOCKED
    rig.mapper->t2s_cp_state_x1();
    ASSERT_TRUE(wait_until([&]() { return rig.sim.snapshot().state == ChargerState::B; }));
    EXPECT_TRUE(rig.sim.snapshot().cable_locked);
    EXPECT_FALSE(rig.mapper->t2s_relay_on());

    // Resume at 12A
    rig.mapper->t2s_pwm_on(20.0); // 12A
    ASSERT_TRUE(wait_until([&]() { return rig.sim.snapshot().state == ChargerState::E; }));
    EXPECT_EQ(rig.sim.snapshot().cc, 12);

    // Zero EEPROM writes during entire session!
    EXPECT_EQ(rig.sim.snapshot().eeprom_writes, 0);
}

// Matrix 4: Hot-boot with EV already plugged in (State? + CP? + PP? + DOM?, NEVER OCPPPS?)
TEST(KitComZeroBugRegressionMatrix, Scenario4_HotBootWithEvAlreadyPlugged) {
    greenup::sim::BoardConfig sim_cfg{};
    sim_cfg.initial_cp_voltage = 9;
    sim_cfg.initial_pp_ampacity = 32;
    SilRig rig(sim_cfg);

    ASSERT_TRUE(wait_until([&]() { return rig.connect_count.load() == 1; }));

    {
        std::lock_guard<std::mutex> lock(rig.mtx);
        ASSERT_FALSE(rig.events.empty());
        EXPECT_EQ(rig.events.back(), std::make_pair(TargetSlot::BoardSupport, BspEventKind::B));
        ASSERT_FALSE(rig.pp_events.empty());
        EXPECT_EQ(rig.pp_events.back(), PpAmpacity::A_32);
    }

    const auto cmds = rig.sim.snapshot().rx_commands;
    EXPECT_EQ(std::find(cmds.begin(), cmds.end(), "OCPPPS?"), cmds.end());
}

// Matrix 5: ATmega reboot / link drop resilience without TX queue deadlock
TEST(KitComZeroBugRegressionMatrix, Scenario5_LinkDropAndRebootResilienceNoDeadlock) {
    SilRig rig{};
    ASSERT_TRUE(wait_until([&]() { return rig.connect_count.load() == 1; }));

    // Trigger ATmega reboot (State:X -> RaspberryPi?)
    rig.sim.engine().reboot();

    // Wait for disconnect + CommunicationFault raised + automatic reconnect + CommunicationFault cleared
    ASSERT_TRUE(wait_until([&]() { return rig.disconnect_count.load() >= 1 && rig.connect_count.load() >= 2; }, 3000));

    {
        std::lock_guard<std::mutex> lock(rig.mtx);
        EXPECT_TRUE(std::any_of(rig.raised_errors.begin(), rig.raised_errors.end(),
                                [](const auto& e) { return e.error_type == "evse_board_support/CommunicationFault"; }));
        EXPECT_TRUE(std::any_of(rig.cleared_errors.begin(), rig.cleared_errors.end(),
                                [](const auto& e) { return e.error_type == "evse_board_support/CommunicationFault"; }));
    }

    // Verify TX queue is completely responsive after reconnect
    auto pong = rig.ctrl->send_command_sync("ping", FrameType::Pong, 500);
    ASSERT_TRUE(pong.has_value());
    EXPECT_EQ(pong->type, FrameType::Pong);
}

} // namespace
} // namespace greenup::test
