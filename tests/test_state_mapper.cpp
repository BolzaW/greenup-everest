// SPDX-License-Identifier: Apache-2.0

#include "GreenupController.hpp"
#include "GreenupStateMapper.hpp"
#include "SimBoardFixture.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <gtest/gtest.h>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

namespace greenup::test {
namespace {

struct RecordedActions {
    std::mutex mtx;
    std::vector<std::pair<TargetSlot, BspEventKind>> events;
    std::vector<PpAmpacity> pp_events;
    std::vector<TargetSlot> local_stops;
    std::vector<ErrorDescriptor> raised_errors;
    std::vector<ErrorDescriptor> cleared_errors;
    std::vector<std::pair<std::string, bool>> commands;

    StateMapperActions make_callbacks(GreenupController* ctrl = nullptr) {
        StateMapperActions a{};
        a.emit_bsp_event = [this](TargetSlot slot, BspEventKind ev) {
            std::lock_guard<std::mutex> lock(mtx);
            events.emplace_back(slot, ev);
        };
        a.emit_pp_ampacity = [this](PpAmpacity pp) {
            std::lock_guard<std::mutex> lock(mtx);
            pp_events.push_back(pp);
        };
        a.emit_local_stop_request = [this](TargetSlot slot) {
            std::lock_guard<std::mutex> lock(mtx);
            local_stops.push_back(slot);
        };
        a.raise_error = [this](const ErrorDescriptor& err) {
            std::lock_guard<std::mutex> lock(mtx);
            raised_errors.push_back(err);
        };
        a.clear_error = [this](const ErrorDescriptor& err) {
            std::lock_guard<std::mutex> lock(mtx);
            cleared_errors.push_back(err);
        };
        a.send_command = [this, ctrl](std::string cmd, bool coalesce) {
            {
                std::lock_guard<std::mutex> lock(mtx);
                commands.emplace_back(cmd, coalesce);
            }
            if (ctrl != nullptr) {
                ctrl->enqueue_command(std::move(cmd), coalesce);
            }
        };
        return a;
    }

    void clear_records() {
        std::lock_guard<std::mutex> lock(mtx);
        events.clear();
        pp_events.clear();
        local_stops.clear();
        raised_errors.clear();
        cleared_errors.clear();
        commands.clear();
    }

    bool has_command(const std::string& cmd) const {
        return std::any_of(commands.begin(), commands.end(), [&](const auto& pair) { return pair.first == cmd; });
    }

    bool has_raised(TargetSlot slot, const std::string& type) const {
        return std::any_of(raised_errors.begin(), raised_errors.end(),
                           [&](const auto& e) { return e.slot == slot && e.error_type == type; });
    }

    bool has_cleared(TargetSlot slot, const std::string& type) const {
        return std::any_of(cleared_errors.begin(), cleared_errors.end(),
                           [&](const auto& e) { return e.slot == slot && e.error_type == type; });
    }

    bool has_event(TargetSlot slot, BspEventKind ev) const {
        return std::any_of(events.begin(), events.end(),
                           [&](const auto& pair) { return pair.first == slot && pair.second == ev; });
    }
};

ChargerIdentity make_default_identity(ChargerState st = ChargerState::A) {
    ChargerIdentity id{};
    id.device_path = "/dev/ttyUSB0";
    id.software_version = "V01.19.02";
    id.hardware_max_current_A = 32;
    id.min_safe_current_A = 8;
    id.three_phase = false;
    id.t2s_enabled = true;
    id.rfid_enabled = true;
    id.rfid_usage_mode = true;
    id.functioning_mode = 6;
    id.initial_state = st;
    return id;
}

TEST(GreenupStateMapperTest, HotBootPreparingT2SAndRemoteStartFlow) {
    RecordedActions rec;
    GreenupStateMapper mapper(rec.make_callbacks(), DomSocketMode::Disabled);

    auto id = make_default_identity(ChargerState::A);
    id.initial_cp_voltage = 9;
    id.initial_pp_ampacity = 32;
    id.synthesized_ocpp_status = OcppStatusKind::PreparingT2S;
    mapper.on_connected(id);

    // Hot-boot emits A then B + PP 32A
    ASSERT_FALSE(rec.events.empty());
    EXPECT_EQ(rec.events.back(), std::make_pair(TargetSlot::BoardSupport, BspEventKind::B));
    ASSERT_FALSE(rec.pp_events.empty());
    EXPECT_EQ(rec.pp_events.back(), PpAmpacity::A_32);

    rec.clear_records();

    // EvseManager starts via RemoteStart while ATmega is in State:A Preparing-T2S
    mapper.t2s_pwm_on(26.67); // 16A
    ASSERT_EQ(rec.commands.size(), 3U);
    EXPECT_EQ(rec.commands[0].first, "RFIDIdLP:REMOTE");
    EXPECT_EQ(rec.commands[1].first, "RFIDA:1");
    EXPECT_EQ(rec.commands[2].first, "RFIDId:REMOTE");

    // 5% HLC probe is ignored
    rec.clear_records();
    mapper.t2s_pwm_on(5.0);
    EXPECT_TRUE(rec.commands.empty());

    // Re-apply 16A duty before State:B arrives
    mapper.t2s_pwm_on(26.67);
    rec.clear_records();

    // ATmega transitions to State:B -> mapper immediately flushes CC:16 + CAUOK
    mapper.on_frame(parse_frame("State:B"));
    ASSERT_EQ(rec.commands.size(), 2U);
    EXPECT_EQ(rec.commands[0].first, "CC:16");
    EXPECT_TRUE(rec.commands[0].second); // coalesce enabled
    EXPECT_EQ(rec.commands[1].first, "CAUOK");

    // State:C -> B, State:E -> C then PowerOn
    rec.clear_records();
    mapper.on_frame(parse_frame("State:E"));
    EXPECT_TRUE(mapper.t2s_relay_on());
    ASSERT_EQ(rec.events.size(), 2U);
    EXPECT_EQ(rec.events[0], std::make_pair(TargetSlot::BoardSupport, BspEventKind::C));
    EXPECT_EQ(rec.events[1], std::make_pair(TargetSlot::BoardSupport, BspEventKind::PowerOn));

    // State:D right after State:E must NOT emit duplicate PowerOn or C
    rec.clear_records();
    mapper.on_frame(parse_frame("State:D"));
    EXPECT_TRUE(rec.events.empty());

    // State:W ramp holds PowerOn until exit to State:B
    mapper.on_frame(parse_frame("State:W"));
    EXPECT_TRUE(mapper.t2s_relay_on());
    EXPECT_TRUE(rec.events.empty());

    mapper.on_frame(parse_frame("State:B"));
    EXPECT_FALSE(mapper.t2s_relay_on());
    ASSERT_EQ(rec.events.size(), 2U);
    EXPECT_EQ(rec.events[0], std::make_pair(TargetSlot::BoardSupport, BspEventKind::PowerOff));
    EXPECT_EQ(rec.events[1], std::make_pair(TargetSlot::BoardSupport, BspEventKind::B));
}

TEST(GreenupStateMapperTest, PauseVsUnlockFromStateIAndForcedUnlockFromE) {
    RecordedActions rec;
    GreenupStateMapper mapper(rec.make_callbacks(), DomSocketMode::Disabled);
    mapper.on_connected(make_default_identity(ChargerState::E));

    // 1. Temporary pause (cp_state_X1): sends CAUNOK ONLY (keeps cable locked!)
    rec.clear_records();
    mapper.t2s_cp_state_x1();
    ASSERT_EQ(rec.commands.size(), 1U);
    EXPECT_EQ(rec.commands[0].first, "CAUNOK");

    // 2. Vehicle suspends -> State:I -> PowerOff then B
    rec.clear_records();
    mapper.on_frame(parse_frame("State:I"));
    EXPECT_FALSE(mapper.t2s_relay_on());
    ASSERT_EQ(rec.events.size(), 2U);
    EXPECT_EQ(rec.events[0], std::make_pair(TargetSlot::BoardSupport, BspEventKind::PowerOff));
    EXPECT_EQ(rec.events[1], std::make_pair(TargetSlot::BoardSupport, BspEventKind::B));

    // 3. Transaction stop / unlock from State:I -> CAUNOK + RFIDA:3
    rec.clear_records();
    mapper.t2s_unlock();
    ASSERT_EQ(rec.commands.size(), 2U);
    EXPECT_EQ(rec.commands[0].first, "CAUNOK");
    EXPECT_EQ(rec.commands[1].first, "RFIDA:3");

    // Transition to State:M after driver-initiated stop must NOT emit Local stop request
    rec.clear_records();
    mapper.on_frame(parse_frame("State:M"));
    EXPECT_TRUE(rec.local_stops.empty());

    // 4. Forced UnlockConnector while still charging (State:E) -> sends Unlock directly
    mapper.on_frame(parse_frame("State:E"));
    rec.clear_records();
    mapper.t2s_unlock();
    ASSERT_EQ(rec.commands.size(), 1U);
    EXPECT_EQ(rec.commands[0].first, "Unlock");

    // 5. Unsolicited physical front-panel stop button -> emits Local stop request
    mapper.on_frame(parse_frame("State:A"));
    mapper.on_frame(parse_frame("State:E"));
    rec.clear_records();
    mapper.on_frame(parse_frame("SBF:0"));
    mapper.on_frame(parse_frame("State:M"));
    EXPECT_EQ(rec.local_stops.size(), 2U);
}

TEST(GreenupStateMapperTest, T2sPreemptsActiveDomesticSocket) {
    RecordedActions rec;
    GreenupStateMapper mapper(rec.make_callbacks(), DomSocketMode::Evse);

    auto id = make_default_identity(ChargerState::A);
    id.dom_enabled = true;
    mapper.on_connected(id);

    // 2P+T enters State:G (charging)
    mapper.on_frame(parse_frame("State:G"));
    EXPECT_TRUE(mapper.dom_relay_on());

    rec.clear_records();
    // User plugs Type 2S cable -> ATmega emits Preparing-T2S or State:B -> DOM immediately drops!
    mapper.on_frame(parse_frame("OCPPStatus:Preparing-T2S"));
    EXPECT_FALSE(mapper.dom_relay_on());
    ASSERT_GE(rec.events.size(), 3U);
    EXPECT_EQ(rec.events[0], std::make_pair(TargetSlot::DomBoardSupport, BspEventKind::PowerOff));
    EXPECT_EQ(rec.events[1], std::make_pair(TargetSlot::DomBoardSupport, BspEventKind::A));
    EXPECT_EQ(rec.events[2], std::make_pair(TargetSlot::BoardSupport, BspEventKind::B));
}

TEST(GreenupStateMapperTest, MapsAllFaultCodesRcdAndDisconnectAndClearsOnE0000) {
    RecordedActions rec;
    GreenupStateMapper mapper(rec.make_callbacks(), DomSocketMode::Evse);
    mapper.on_connected(make_default_identity(ChargerState::E));

    // E:0015 (6mA DC RCD fault + MX trip) -> State:S
    rec.clear_records();
    mapper.on_frame(parse_frame("E:0015"));
    mapper.on_frame(parse_frame("State:S"));
    EXPECT_FALSE(mapper.t2s_relay_on());
    EXPECT_TRUE(rec.has_raised(TargetSlot::BoardSupport, "ac_rcd/DC"));
    EXPECT_TRUE(rec.has_raised(TargetSlot::BoardSupport, "ac_rcd/MREC2GroundFailure"));
    EXPECT_TRUE(rec.has_event(TargetSlot::BoardSupport, BspEventKind::F));
    EXPECT_TRUE(rec.has_event(TargetSlot::DomBoardSupport, BspEventKind::F));

    // E:0000 clears RCD errors
    rec.clear_records();
    mapper.on_frame(parse_frame("E:0000"));
    EXPECT_TRUE(rec.has_cleared(TargetSlot::BoardSupport, "ac_rcd/DC"));
    EXPECT_TRUE(rec.has_cleared(TargetSlot::BoardSupport, "ac_rcd/MREC2GroundFailure"));

    // E:0007 (welded T2S contactor)
    rec.clear_records();
    mapper.on_frame(parse_frame("E:0007"));
    EXPECT_TRUE(rec.has_raised(TargetSlot::BoardSupport, "evse_board_support/MREC17EVSEContactorFault"));
    EXPECT_TRUE(rec.has_raised(TargetSlot::BoardSupport, "evse_board_support/MREC24ConnectorVoltageHigh"));

    // E:0002 (connector lock unlock failure)
    rec.clear_records();
    mapper.on_frame(parse_frame("E:0002"));
    EXPECT_TRUE(rec.has_raised(TargetSlot::BoardSupport, "evse_board_support/MREC25BrokenLatch"));
    EXPECT_TRUE(rec.has_raised(TargetSlot::ConnectorLock, "connector_lock/ConnectorLockFailedUnlock"));
    EXPECT_TRUE(rec.has_raised(TargetSlot::ConnectorLock, "connector_lock/MREC1ConnectorLockFailure"));

    // E:0011 routed to DomBoardSupport
    rec.clear_records();
    mapper.on_frame(parse_frame("E:0011"));
    EXPECT_TRUE(rec.has_raised(TargetSlot::DomBoardSupport, "evse_board_support/MREC4OverCurrentFailure"));

    // State:N -> VentilationNotAvailable -> cleared on leaving N
    rec.clear_records();
    mapper.on_frame(parse_frame("State:N"));
    EXPECT_TRUE(rec.has_raised(TargetSlot::BoardSupport, "evse_board_support/VentilationNotAvailable"));
    mapper.on_frame(parse_frame("State:B"));
    EXPECT_TRUE(rec.has_cleared(TargetSlot::BoardSupport, "evse_board_support/VentilationNotAvailable"));

    // Disconnect -> CommunicationFault on BoardSupport, Powermeter, DomBoardSupport + State F
    rec.clear_records();
    mapper.on_disconnected("USB removed");
    EXPECT_TRUE(rec.has_raised(TargetSlot::BoardSupport, "evse_board_support/CommunicationFault"));
    EXPECT_TRUE(rec.has_raised(TargetSlot::Powermeter, "powermeter/CommunicationFault"));
    EXPECT_TRUE(rec.has_raised(TargetSlot::DomBoardSupport, "evse_board_support/CommunicationFault"));

    // Reconnect clears CommunicationFault
    rec.clear_records();
    mapper.on_connected(make_default_identity(ChargerState::A));
    EXPECT_TRUE(rec.has_cleared(TargetSlot::BoardSupport, "evse_board_support/CommunicationFault"));
    EXPECT_TRUE(rec.has_cleared(TargetSlot::Powermeter, "powermeter/CommunicationFault"));
    EXPECT_TRUE(rec.has_cleared(TargetSlot::DomBoardSupport, "evse_board_support/CommunicationFault"));
}

TEST(GreenupStateMapperTest, TranslatesAuthValidationFeedbackToAtmegaLedCommands) {
    RecordedActions rec;
    GreenupStateMapper mapper(rec.make_callbacks(), DomSocketMode::Disabled);
    mapper.on_connected(make_default_identity(ChargerState::A));

    rec.clear_records();
    mapper.on_auth_processing("04a1b2c3");
    ASSERT_EQ(rec.commands.size(), 2U);
    EXPECT_EQ(rec.commands[0].first, "RFIDIdLP:04A1B2C3");
    EXPECT_EQ(rec.commands[1].first, "RFIDA:5");

    rec.clear_records();
    mapper.on_auth_rejected("04a1b2c3");
    ASSERT_EQ(rec.commands.size(), 2U);
    EXPECT_EQ(rec.commands[0].first, "RFIDIdLP:04A1B2C3");
    EXPECT_EQ(rec.commands[1].first, "RFIDA:0");

    rec.clear_records();
    mapper.on_auth_cancelled();
    ASSERT_EQ(rec.commands.size(), 1U);
    EXPECT_EQ(rec.commands[0].first, "RFIDA:3");

    rec.clear_records();
    mapper.on_auth_accepted("04a1b2c3", true);
    ASSERT_EQ(rec.commands.size(), 3U);
    EXPECT_EQ(rec.commands[0].first, "RFIDIdLP:04A1B2C3");
    EXPECT_EQ(rec.commands[1].first, "RFIDA:1");
    EXPECT_EQ(rec.commands[2].first, "RFIDId:04A1B2C3");

    // When Processing preceded Accepted, RFIDIdLP is not duplicated
    mapper.on_connected(make_default_identity(ChargerState::A));
    rec.clear_records();
    mapper.on_auth_processing("DEADBEEF");
    mapper.on_auth_accepted("DEADBEEF", true);
    ASSERT_EQ(rec.commands.size(), 4U);
    EXPECT_EQ(rec.commands[0].first, "RFIDIdLP:DEADBEEF");
    EXPECT_EQ(rec.commands[1].first, "RFIDA:5");
    EXPECT_EQ(rec.commands[2].first, "RFIDA:1");
    EXPECT_EQ(rec.commands[3].first, "RFIDId:DEADBEEF");

    // Non-targeted charger in dual-point station receives RFIDA:2 idle
    mapper.on_connected(make_default_identity(ChargerState::A));
    rec.clear_records();
    mapper.on_auth_accepted("DEADBEEF", false);
    ASSERT_EQ(rec.commands.size(), 1U);
    EXPECT_EQ(rec.commands[0].first, "RFIDA:2");
}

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

TEST(GreenupStateMapperTest, EndToEndPtyRemoteStartChargeStateIStopAndFaultRecovery) {
    SimBoardFixture sim{};
    ASSERT_TRUE(sim.start());

    RecordedActions rec;
    std::unique_ptr<GreenupController> ctrl;

    // Wire mapper actions dynamically to controller once constructed
    StateMapperActions live_actions{};
    live_actions.emit_bsp_event = [&](TargetSlot slot, BspEventKind ev) {
        std::lock_guard<std::mutex> lock(rec.mtx);
        rec.events.emplace_back(slot, ev);
    };
    live_actions.emit_pp_ampacity = [&](PpAmpacity pp) {
        std::lock_guard<std::mutex> lock(rec.mtx);
        rec.pp_events.push_back(pp);
    };
    live_actions.raise_error = [&](const ErrorDescriptor& err) {
        std::lock_guard<std::mutex> lock(rec.mtx);
        rec.raised_errors.push_back(err);
    };
    live_actions.clear_error = [&](const ErrorDescriptor& err) {
        std::lock_guard<std::mutex> lock(rec.mtx);
        rec.cleared_errors.push_back(err);
    };
    live_actions.send_command = [&](std::string cmd, bool coalesce) {
        if (ctrl) {
            ctrl->enqueue_command(std::move(cmd), coalesce);
        }
    };

    GreenupStateMapper live_mapper(std::move(live_actions), DomSocketMode::Disabled);

    ControllerConfig cfg{};
    cfg.serial_port = sim.port_path();
    cfg.command_timeout_ms = 300;
    cfg.bootloader_wait_ms = 50;
    cfg.reconnect_delay_ms = 50;

    std::atomic<bool> connected{false};
    ControllerCallbacks cbs{};
    cbs.on_connected = [&](const ChargerIdentity& id) {
        live_mapper.on_connected(id);
        connected.store(true);
    };
    cbs.on_disconnected = [&](const std::string& reason) { live_mapper.on_disconnected(reason); };
    cbs.on_frame = [&](const ParsedFrame& f) { live_mapper.on_frame(f); };

    ctrl = std::make_unique<GreenupController>(cfg, cbs);
    ctrl->start();

    ASSERT_TRUE(wait_until([&]() { return connected.load(); }));

    // 1. User plugs EV (unlocked Preparing-T2S)
    sim.engine().plug_t2s(32);
    ASSERT_TRUE(wait_until([&]() {
        std::lock_guard<std::mutex> lock(rec.mtx);
        return !rec.events.empty() && rec.events.back().second == BspEventKind::B;
    }));
    EXPECT_FALSE(sim.snapshot().cable_locked);

    // 2. RemoteStart (EvseManager calls pwm_on(26.67%) = 16A) + EV closes S2 -> State:E
    live_mapper.t2s_pwm_on(26.67);
    ASSERT_TRUE(wait_until([&]() { return sim.snapshot().cable_locked; }));
    sim.engine().ev_request_charge();
    ASSERT_TRUE(wait_until([&]() { return live_mapper.t2s_relay_on(); }));
    EXPECT_EQ(sim.snapshot().state, ChargerState::E);
    EXPECT_EQ(sim.snapshot().cc, 16);
    EXPECT_TRUE(sim.snapshot().cable_locked);

    // 3. EV suspends (State:I) -> PowerOff + B
    sim.engine().ev_suspend_charge();
    ASSERT_TRUE(wait_until([&]() { return !live_mapper.t2s_relay_on(); }));

    // 4. Stop & unlock from State:I -> returns cleanly to State:A (unlocked)
    live_mapper.t2s_cp_state_x1();
    live_mapper.t2s_unlock();
    ASSERT_TRUE(wait_until([&]() { return sim.snapshot().state == ChargerState::A && !sim.snapshot().cable_locked; }));

    // 5. RCD 6 mA DC fault -> State:S + E:0015 -> ac_rcd/DC raised -> cleared on E:0000
    sim.engine().inject_fault(15, ChargerState::S);
    ASSERT_TRUE(wait_until([&]() {
        std::lock_guard<std::mutex> lock(rec.mtx);
        return rec.has_raised(TargetSlot::BoardSupport, "ac_rcd/DC");
    }));
    sim.engine().clear_fault();
    ASSERT_TRUE(wait_until([&]() {
        std::lock_guard<std::mutex> lock(rec.mtx);
        return rec.has_cleared(TargetSlot::BoardSupport, "ac_rcd/DC");
    }));

    ctrl->stop();
    sim.stop();
}

TEST(GreenupStateMapperTest, DomesticSocketRemoteStartAndRemoteStopReleasesToStateA) {
    greenup::sim::BoardConfig sim_cfg{};
    sim_cfg.reference = "059044";
    sim_cfg.dom_enabled = true;
    SimBoardFixture sim(sim_cfg);
    ASSERT_TRUE(sim.start());

    RecordedActions rec;
    std::unique_ptr<GreenupController> ctrl;

    StateMapperActions live_actions{};
    live_actions.emit_bsp_event = [&](TargetSlot slot, BspEventKind ev) {
        std::lock_guard<std::mutex> lock(rec.mtx);
        rec.events.emplace_back(slot, ev);
    };
    live_actions.send_command = [&](std::string cmd, bool coalesce) {
        if (ctrl) {
            ctrl->enqueue_command(std::move(cmd), coalesce);
        }
    };

    GreenupStateMapper live_mapper(std::move(live_actions), DomSocketMode::Evse);

    ControllerConfig cfg{};
    cfg.serial_port = sim.port_path();
    cfg.dom_socket_mode = DomSocketMode::Evse;
    cfg.command_timeout_ms = 300;
    cfg.bootloader_wait_ms = 50;
    cfg.reconnect_delay_ms = 50;

    std::atomic<bool> connected{false};
    ControllerCallbacks cbs{};
    cbs.on_connected = [&](const ChargerIdentity& id) {
        live_mapper.on_connected(id);
        connected.store(true);
    };
    cbs.on_frame = [&](const ParsedFrame& f) { live_mapper.on_frame(f); };

    ctrl = std::make_unique<GreenupController>(cfg, cbs);
    ctrl->start();
    ASSERT_TRUE(wait_until([&]() { return connected.load(); }));

    // 1. Plug in 2P+T -> Preparing-DOM -> DomBoardSupport emits B
    sim.engine().plug_dom();
    ASSERT_TRUE(wait_until([&]() {
        std::lock_guard<std::mutex> lock(rec.mtx);
        return rec.has_event(TargetSlot::DomBoardSupport, BspEventKind::B);
    }));

    // 2. RemoteStart on DOM -> dom_pwm_on(50%) -> State:F -> CAUOK -> State:H (dom_relay_on)
    live_mapper.dom_pwm_on(50.0);
    ASSERT_TRUE(wait_until([&]() { return live_mapper.dom_relay_on(); }));
    EXPECT_EQ(sim.snapshot().state, ChargerState::H);

    // 3. RemoteStop on DOM (dom_cp_state_x1 without connector_lock) -> CAUNOK + RFIDA:3 -> State:A
    live_mapper.dom_cp_state_x1();
    ASSERT_TRUE(wait_until([&]() { return sim.snapshot().state == ChargerState::A && !live_mapper.dom_relay_on(); }));

    ctrl->stop();
    sim.stop();
}

TEST(GreenupStateMapperTest, CoversRemainingStatesPpAmpacityAndEnableControl) {
    RecordedActions rec{};
    GreenupStateMapper mapper(rec.make_callbacks(), DomSocketMode::Evse);
    auto id = make_default_identity(ChargerState::A);
    id.hardware_max_current_A = 32;
    id.min_safe_current_A = 8;
    mapper.on_connected(id);
    EXPECT_EQ(mapper.current_state(), ChargerState::A);

    // PpAmpacity variants (13, 20, 63) + State:L from State:E -> Event::A + PpAmpacity::None
    mapper.on_connected(make_default_identity(ChargerState::E));
    rec.clear_records();
    mapper.on_frame(parse_frame("PP:13"));
    mapper.on_frame(parse_frame("PP:20"));
    mapper.on_frame(parse_frame("PP:63"));
    mapper.on_frame(parse_frame("State:L"));
    ASSERT_EQ(rec.pp_events.size(), 4U);
    EXPECT_EQ(rec.pp_events[0], PpAmpacity::A_13);
    EXPECT_EQ(rec.pp_events[1], PpAmpacity::A_20);
    EXPECT_EQ(rec.pp_events[2], PpAmpacity::A_63_3ph_70_1ph);
    EXPECT_EQ(rec.pp_events[3], PpAmpacity::None);
    EXPECT_TRUE(rec.has_event(TargetSlot::BoardSupport, BspEventKind::A));

    // State:N (unsupported ventilation), State:O/P (DOM local stop), State:Q/Y/Z
    rec.clear_records();
    mapper.on_frame(parse_frame("State:N"));
    EXPECT_TRUE(rec.has_event(TargetSlot::BoardSupport, BspEventKind::D));
    EXPECT_TRUE(rec.has_raised(TargetSlot::BoardSupport, "evse_board_support/VentilationNotAvailable"));

    mapper.on_frame(parse_frame("State:O"));
    mapper.on_frame(parse_frame("State:P"));
    EXPECT_TRUE(rec.has_event(TargetSlot::DomBoardSupport, BspEventKind::B));
    ASSERT_EQ(rec.local_stops.size(), 1U);
    EXPECT_EQ(rec.local_stops[0], TargetSlot::DomBoardSupport);

    mapper.on_frame(parse_frame("State:Q"));
    EXPECT_TRUE(rec.has_raised(TargetSlot::BoardSupport, "evse_board_support/VendorWarning"));
    mapper.on_frame(parse_frame("State:Y"));
    EXPECT_TRUE(rec.has_raised(TargetSlot::BoardSupport, "evse_board_support/PermanentFault"));
    mapper.on_frame(parse_frame("State:Z"));
    EXPECT_TRUE(rec.has_raised(TargetSlot::BoardSupport, "evse_board_support/VendorError"));

    // t2s_enable(false) deferred when not in State:A, flushed upon returning to State:A
    mapper.on_connected(make_default_identity(ChargerState::C));
    rec.clear_records();
    mapper.t2s_lock();
    mapper.t2s_enable(false);
    EXPECT_TRUE(rec.has_command("CAUNOK"));
    EXPECT_FALSE(rec.has_command("T2CNOK"));
    mapper.on_frame(parse_frame("State:A"));
    EXPECT_TRUE(rec.has_command("T2CNOK"));

    // Re-enabling T2S with cached PWM duty replays T2COK + CC + CAUOK
    mapper.t2s_pwm_on(50.0); // 30A cached while disabled
    rec.clear_records();
    mapper.t2s_enable(true);
    EXPECT_TRUE(rec.has_command("T2COK"));
    EXPECT_TRUE(rec.has_command("CC:30"));
    EXPECT_TRUE(rec.has_command("CAUOK"));

    // Deferred dom_enable(false) + t2s/dom cp_state_f, cp_state_e, allow_power_on, on_auth_used_to_start
    mapper.on_connected(make_default_identity(ChargerState::F));
    rec.clear_records();
    mapper.dom_enable(false);
    EXPECT_TRUE(rec.has_command("CAUNOK"));
    EXPECT_FALSE(rec.has_command("2PCNOK"));
    mapper.on_frame(parse_frame("State:A"));
    EXPECT_TRUE(rec.has_command("2PCNOK"));

    rec.clear_records();
    mapper.dom_pwm_on(50.0);
    mapper.dom_enable(true);
    EXPECT_TRUE(rec.has_command("2PCOK"));
    EXPECT_TRUE(rec.has_command("CAUOK"));

    mapper.on_connected(make_default_identity(ChargerState::E));
    rec.clear_records();
    mapper.t2s_cp_state_e();
    mapper.t2s_cp_state_f();
    mapper.t2s_allow_power_on(false);
    EXPECT_TRUE(rec.has_command("CAUNOK"));

    mapper.on_connected(make_default_identity(ChargerState::H));
    rec.clear_records();
    mapper.dom_cp_state_e();
    mapper.dom_cp_state_f();
    mapper.dom_allow_power_on(false);
    EXPECT_TRUE(rec.has_command("CAUNOK"));
    EXPECT_TRUE(rec.has_command("RFIDA:3"));

    mapper.on_connected(make_default_identity(ChargerState::A));
    rec.clear_records();
    mapper.on_auth_used_to_start("AABBCCDD");
    ASSERT_EQ(rec.commands.size(), 3U);
    EXPECT_EQ(rec.commands[0].first, "RFIDIdLP:AABBCCDD");
    EXPECT_EQ(rec.commands[1].first, "RFIDA:1");
    EXPECT_EQ(rec.commands[2].first, "RFIDId:AABBCCDD");
    // Repeated call while already armed does not duplicate commands
    rec.clear_records();
    mapper.on_auth_used_to_start("AABBCCDD");
    EXPECT_EQ(rec.commands.size(), 0U);
}

TEST(GreenupStateMapperTest, ReEmitsCachedBspStateOnEnableForHotBootAndReEnable) {
    RecordedActions rec;
    GreenupStateMapper mapper(rec.make_callbacks(), DomSocketMode::Evse);

    // 1. T2S hot-boot: serial connects and reports Preparing-T2S BEFORE EvseManager calls t2s_enable(true)
    ChargerIdentity t2s_hot = make_default_identity(ChargerState::A);
    t2s_hot.initial_cp_voltage = 9;
    t2s_hot.initial_pp_ampacity = 32;
    t2s_hot.synthesized_ocpp_status = OcppStatusKind::PreparingT2S;
    mapper.on_connected(t2s_hot);
    EXPECT_FALSE(rec.has_command("PP?")); // Already known from handshake

    // Simulate EvseManager having dropped pre-enable events, then calling enable(true)
    rec.clear_records();
    mapper.t2s_enable(true);
    EXPECT_TRUE(rec.has_command("T2COK"));
    EXPECT_TRUE(rec.has_event(TargetSlot::BoardSupport, BspEventKind::B));
    ASSERT_FALSE(rec.pp_events.empty());
    EXPECT_EQ(rec.pp_events.back(), PpAmpacity::A_32);

    // 2. Runtime Preparing-T2S without prior PP: queries PP? automatically
    mapper.on_frame(parse_frame("OCPPStatus:Available"));
    rec.clear_records();
    mapper.on_frame(parse_frame("OCPPStatus:Preparing-T2S"));
    EXPECT_TRUE(rec.has_event(TargetSlot::BoardSupport, BspEventKind::B));
    EXPECT_TRUE(rec.has_command("PP?"));

    // 3. DOM 2P+T hot-boot: serial connects with Preparing-DOM BEFORE EvseManager calls dom_enable(true)
    ChargerIdentity dom_hot = make_default_identity(ChargerState::A);
    dom_hot.dom_enabled = true;
    dom_hot.initial_dom_present = true;
    dom_hot.synthesized_ocpp_status = OcppStatusKind::PreparingDOM;
    mapper.on_connected(dom_hot);

    rec.clear_records();
    mapper.dom_enable(true);
    EXPECT_TRUE(rec.has_command("2PCOK"));
    EXPECT_TRUE(rec.has_event(TargetSlot::DomBoardSupport, BspEventKind::B));
}

TEST(GreenupStateMapperTest, HandlesStandalonePreparingAndResetsRfidAfterFaultRecovery) {
    RecordedActions rec;
    GreenupStateMapper mapper(rec.make_callbacks(), DomSocketMode::Disabled);
    mapper.on_connected(make_default_identity(ChargerState::A));

    // Standalone OCPPStatus:Preparing must be ignored without altering CP state
    rec.clear_records();
    mapper.on_frame(parse_frame("OCPPStatus:Preparing"));
    EXPECT_TRUE(rec.events.empty());
    EXPECT_TRUE(rec.commands.empty());

    // Fault state R (e.g. E:0009 diode fault) auto-recovering to State:A emits RFIDA:3
    mapper.on_frame(parse_frame("State:R"));
    mapper.on_frame(parse_frame("E:0009"));
    rec.clear_records();
    mapper.on_frame(parse_frame("E:0000"));
    mapper.on_frame(parse_frame("State:A"));
    EXPECT_TRUE(rec.has_command("RFIDA:3"));
}

TEST(GreenupStateMapperTest, PreemptsActiveDomSessionViaPolledCpVoltage) {
    RecordedActions rec;
    GreenupStateMapper mapper(rec.make_callbacks(), DomSocketMode::Evse);
    auto id = make_default_identity(ChargerState::A);
    id.dom_enabled = true;
    mapper.on_connected(id);

    // Enter active DOM charging (State:H)
    mapper.on_frame(parse_frame("State:F"));
    mapper.on_frame(parse_frame("State:H"));
    EXPECT_TRUE(mapper.dom_relay_on());

    // Polled CP:9 detects T2S plug-in during DOM session without stopping DOM yet
    rec.clear_records();
    mapper.on_frame(parse_frame("CP:9"));
    EXPECT_TRUE(rec.has_event(TargetSlot::BoardSupport, BspEventKind::B));
    EXPECT_TRUE(rec.has_command("PP?"));
    EXPECT_FALSE(rec.has_event(TargetSlot::DomBoardSupport, BspEventKind::A));
    EXPECT_TRUE(mapper.dom_relay_on());

    // Unplugging before start (CP:12) returns T2S to A cleanly
    rec.clear_records();
    mapper.on_frame(parse_frame("CP:12"));
    EXPECT_TRUE(rec.has_event(TargetSlot::BoardSupport, BspEventKind::A));
    EXPECT_TRUE(mapper.dom_relay_on());

    // Re-plug (CP:9) then start T2S -> stops DOM with CAUNOK + RFIDA:3
    mapper.on_frame(parse_frame("CP:9"));
    rec.clear_records();
    mapper.t2s_pwm_on(26.7); // ~16A
    ASSERT_EQ(rec.commands.size(), 2U);
    EXPECT_EQ(rec.commands[0].first, "CAUNOK");
    EXPECT_EQ(rec.commands[1].first, "RFIDA:3");

    // When ATmega returns to State:A (followed by stale Preparing-DOM), T2S stays Preparing
    // and REMOTE badge sequence is issued immediately
    rec.clear_records();
    mapper.on_frame(parse_frame("State:A"));
    mapper.on_frame(parse_frame("OCPPStatus:Preparing-DOM"));
    EXPECT_TRUE(rec.has_event(TargetSlot::DomBoardSupport, BspEventKind::PowerOff));
    EXPECT_TRUE(rec.has_event(TargetSlot::DomBoardSupport, BspEventKind::A));
    EXPECT_FALSE(rec.has_event(TargetSlot::BoardSupport, BspEventKind::A));
    ASSERT_EQ(rec.commands.size(), 3U);
    EXPECT_EQ(rec.commands[0].first, "RFIDIdLP:REMOTE");
    EXPECT_EQ(rec.commands[1].first, "RFIDA:1");
    EXPECT_EQ(rec.commands[2].first, "RFIDId:REMOTE");

    // Arrival in State:B flushes CC: + CAUOK
    rec.clear_records();
    mapper.on_frame(parse_frame("State:B"));
    ASSERT_EQ(rec.commands.size(), 2U);
    EXPECT_EQ(rec.commands[0].first, "CC:16");
    EXPECT_EQ(rec.commands[1].first, "CAUOK");
}

TEST(GreenupStateMapperTest, PreventsDuplicateRfidAuth1AcrossAuthAndPwmRace) {
    RecordedActions rec;
    GreenupStateMapper mapper(rec.make_callbacks(), DomSocketMode::Evse);
    auto id = make_default_identity(ChargerState::A);
    id.dom_enabled = true;

    // 1. DOM race: on_auth_accepted arrives before dom_pwm_on while board is still in State:A
    mapper.on_connected(id);
    mapper.on_frame(parse_frame("OCPPStatus:Preparing-DOM"));
    rec.clear_records();
    mapper.on_auth_accepted("DOM_USER", true);
    mapper.dom_pwm_on(50.0);
    ASSERT_EQ(rec.commands.size(), 3U);
    EXPECT_EQ(rec.commands[0].first, "RFIDIdLP:DOM_USER");
    EXPECT_EQ(rec.commands[1].first, "RFIDA:1");
    EXPECT_EQ(rec.commands[2].first, "RFIDId:DOM_USER");
    rec.clear_records();
    mapper.on_frame(parse_frame("State:F"));
    ASSERT_EQ(rec.commands.size(), 1U);
    EXPECT_EQ(rec.commands[0].first, "CAUOK");

    // 2. DOM reverse race: dom_pwm_on arrives before on_auth_accepted / on_auth_used_to_start
    mapper.on_connected(id);
    mapper.on_frame(parse_frame("OCPPStatus:Preparing-DOM"));
    rec.clear_records();
    mapper.dom_pwm_on(50.0);
    mapper.on_auth_processing("DOM_USER");
    mapper.on_auth_accepted("DOM_USER", true);
    mapper.on_auth_used_to_start("DOM_USER");
    ASSERT_EQ(rec.commands.size(), 3U);
    EXPECT_EQ(rec.commands[0].first, "RFIDIdLP:REMOTE");
    EXPECT_EQ(rec.commands[1].first, "RFIDA:1");
    EXPECT_EQ(rec.commands[2].first, "RFIDId:REMOTE");
    rec.clear_records();
    mapper.on_frame(parse_frame("State:F"));
    ASSERT_EQ(rec.commands.size(), 1U);
    EXPECT_EQ(rec.commands[0].first, "CAUOK");

    // 3. T2S reverse race: t2s_pwm_on arrives before on_auth_processing / on_auth_accepted / on_auth_used_to_start
    mapper.on_connected(id);
    mapper.on_frame(parse_frame("OCPPStatus:Preparing-T2S"));
    rec.clear_records();
    mapper.t2s_pwm_on(26.7);
    mapper.on_auth_processing("T2S_USER");
    mapper.on_auth_accepted("T2S_USER", true);
    mapper.on_auth_used_to_start("T2S_USER");
    ASSERT_EQ(rec.commands.size(), 3U);
    EXPECT_EQ(rec.commands[0].first, "RFIDIdLP:REMOTE");
    EXPECT_EQ(rec.commands[1].first, "RFIDA:1");
    EXPECT_EQ(rec.commands[2].first, "RFIDId:REMOTE");
    rec.clear_records();
    mapper.on_frame(parse_frame("State:B"));
    ASSERT_EQ(rec.commands.size(), 2U);
    EXPECT_EQ(rec.commands[0].first, "CC:16");
    EXPECT_EQ(rec.commands[1].first, "CAUOK");
}

TEST(GreenupStateMapperTest, HandlesOcppFrontButtonStopAndIgnoresIdlePress) {
    RecordedActions rec;
    GreenupStateMapper mapper(rec.make_callbacks(), DomSocketMode::Evse);
    auto id = make_default_identity(ChargerState::A);
    id.dom_enabled = true;
    mapper.on_connected(id);

    // 1. In State:A (Preparing), OCPPPAC:1 must be ignored to keep FM:6 fail-closed
    mapper.on_frame(parse_frame("OCPPStatus:Preparing-T2S"));
    rec.clear_records();
    mapper.on_frame(parse_frame("OCPPPAC:1"));
    EXPECT_TRUE(rec.local_stops.empty());
    EXPECT_TRUE(rec.commands.empty());

    // 2. During an active T2S session (State:E), OCPPPAC:0 requests a local stop on BoardSupport
    mapper.on_frame(parse_frame("State:B"));
    mapper.on_frame(parse_frame("State:E"));
    rec.clear_records();
    mapper.on_frame(parse_frame("OCPPPAC:0"));
    ASSERT_EQ(rec.local_stops.size(), 1U);
    EXPECT_EQ(rec.local_stops[0], TargetSlot::BoardSupport);

    // 3. During an active DOM session (State:H), OCPPPAC:0 requests a local stop on DomBoardSupport
    mapper.on_frame(parse_frame("State:A"));
    mapper.on_frame(parse_frame("State:F"));
    mapper.on_frame(parse_frame("State:H"));
    rec.clear_records();
    mapper.on_frame(parse_frame("OCPPPAC:0"));
    ASSERT_EQ(rec.local_stops.size(), 1U);
    EXPECT_EQ(rec.local_stops[0], TargetSlot::DomBoardSupport);
}

TEST(GreenupStateMapperTest, RfidAuthFeedbackClearsArmedBadgeAfterOcppctoTimeout) {
    RecordedActions rec;
    GreenupStateMapper mapper(rec.make_callbacks(), DomSocketMode::Disabled);
    mapper.on_connected(make_default_identity(ChargerState::A));

    // 1. Tap-first badge accepted before any vehicle is plugged in -> arms t2s_badge_armed_
    rec.clear_records();
    mapper.on_auth_processing("DEADBEEF");
    mapper.on_auth_accepted("DEADBEEF", true);
    mapper.on_frame(parse_frame("OCPPStatus:Preparing"));

    // While armed, a duplicate processing/accepted event is suppressed
    rec.clear_records();
    mapper.on_auth_processing("CAFEBABE");
    EXPECT_TRUE(rec.commands.empty());

    // 2. Stale RFIDAF:2 arriving before RFIDA:1 echo must NOT disarm the badge or allow duplicate RFIDA:1
    mapper.on_frame(parse_frame("RFIDAF:2"));
    rec.clear_records();
    mapper.on_auth_used_to_start("DEADBEEF");
    EXPECT_TRUE(rec.commands.empty());

    // 3. Once RFIDA:1 is echoed, OCPPCTO expiration emits RFIDAF:2 in State:A WITHOUT re-emitting OCPPStatus:Available
    mapper.on_frame(parse_frame("RFIDA:1"));
    mapper.on_frame(parse_frame("RFIDAF:2"));

    // 4. Subsequent badge or RemoteStart MUST now be accepted immediately
    rec.clear_records();
    mapper.on_auth_processing("CAFEBABE");
    ASSERT_EQ(rec.commands.size(), 2U);
    EXPECT_EQ(rec.commands[0].first, "RFIDIdLP:CAFEBABE");
    EXPECT_EQ(rec.commands[1].first, "RFIDA:5");

    // 4. RFIDAF:3 in State:A also clears in-flight badge state so RemoteStart works
    mapper.on_frame(parse_frame("RFIDAF:3"));
    mapper.on_frame(parse_frame("OCPPStatus:Preparing-T2S"));
    rec.clear_records();
    mapper.t2s_pwm_on(26.67);
    ASSERT_EQ(rec.commands.size(), 3U);
    EXPECT_EQ(rec.commands[0].first, "RFIDIdLP:REMOTE");
    EXPECT_EQ(rec.commands[1].first, "RFIDA:1");
    EXPECT_EQ(rec.commands[2].first, "RFIDId:REMOTE");
}

TEST(GreenupStateMapperTest, DomTeardownDoesNotAbortPreemptingOrActiveT2sSession) {
    RecordedActions rec;
    GreenupStateMapper mapper(rec.make_callbacks(), DomSocketMode::Evse);
    mapper.on_connected(make_default_identity(ChargerState::A));
    mapper.t2s_enable(true);
    mapper.dom_enable(true);

    // Start DOM session in State:H, then detect T2S plug-in via polled CP:9
    mapper.on_frame(parse_frame("State:H"));
    mapper.on_frame(parse_frame("CP:9"));

    // Preempt DOM with T2S PWM -> emits CAUNOK + RFIDA:3 once to stop DOM
    rec.clear_records();
    mapper.t2s_pwm_on(53.33);
    ASSERT_EQ(rec.commands.size(), 2U);
    EXPECT_EQ(rec.commands[0].first, "CAUNOK");
    EXPECT_EQ(rec.commands[1].first, "RFIDA:3");

    // Intermediate State:F on H -> F -> A MUST NOT drop T2S CP back to A or re-send CAUOK
    rec.clear_records();
    mapper.on_frame(parse_frame("State:F"));
    EXPECT_TRUE(rec.commands.empty());
    for (const auto& ev : rec.events) {
        EXPECT_FALSE(ev.first == TargetSlot::BoardSupport && ev.second == BspEventKind::A);
    }

    // Board returns to State:A -> completes preemption (queues REMOTE badge for T2S)
    rec.clear_records();
    mapper.on_frame(parse_frame("State:A"));
    ASSERT_EQ(rec.commands.size(), 3U);
    EXPECT_EQ(rec.commands[0].first, "RFIDIdLP:REMOTE");
    EXPECT_EQ(rec.commands[1].first, "RFIDA:1");
    EXPECT_EQ(rec.commands[2].first, "RFIDId:REMOTE");

    // A residual RFIDAF:2 arriving before RFIDA:1 echo must NOT clear t2s_remote_badge_pending_
    // or allow a duplicate RFIDA:1 sequence from a concurrent auth callback.
    rec.clear_records();
    mapper.on_frame(parse_frame("RFIDAF:2"));
    mapper.on_auth_used_to_start("T2S_USER");
    EXPECT_TRUE(rec.commands.empty());

    // Late DOM teardown calls arriving before or after State:B MUST NOT emit global CAUNOK / RFIDA:3
    rec.clear_records();
    mapper.dom_cp_state_x1();
    mapper.dom_cp_state_f();
    mapper.dom_allow_power_on(false);
    mapper.dom_enable(false);
    EXPECT_TRUE(rec.commands.empty());

    mapper.on_frame(parse_frame("State:B"));
    rec.clear_records();
    mapper.dom_cp_state_x1();
    mapper.dom_cp_state_f();
    mapper.dom_allow_power_on(false);
    mapper.dom_enable(false);
    EXPECT_TRUE(rec.commands.empty());
}

TEST(GreenupStateMapperTest, ParsesRfidEchoFramesForFlowControl) {
    const auto lp = parse_frame("RFIDIdLP:A00D0001");
    EXPECT_EQ(lp.type, FrameType::RfidIdLpEcho);
    EXPECT_EQ(lp.text_value, "A00D0001");

    const auto id = parse_frame("RFIDId:REMOTE");
    EXPECT_EQ(id.type, FrameType::RfidIdEcho);
    EXPECT_EQ(id.text_value, "REMOTE");
}

} // namespace
} // namespace greenup::test
