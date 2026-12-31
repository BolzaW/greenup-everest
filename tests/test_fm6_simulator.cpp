// SPDX-License-Identifier: Apache-2.0

#include "BoardWorker.hpp"
#include "Fm6BoardEngine.hpp"
#include "GreenupController.hpp"
#include "RfidUsbEmulator.hpp"
#include "SimControlServer.hpp"
#include "UsbAcmRfidReader.hpp"

#include <algorithm>
#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <mutex>
#include <poll.h>
#include <string>
#include <sys/socket.h>
#include <sys/un.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {

using namespace std::chrono_literals;

std::string send_unix_json_line(const std::string& socket_path, const std::string& json_line) {
    const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        return {};
    }
    struct sockaddr_un addr {};
    addr.sun_family = AF_UNIX;
    std::snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", socket_path.c_str());
    if (::connect(fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) != 0) {
        ::close(fd);
        return {};
    }

    const std::string payload = json_line + "\n";
    size_t sent = 0;
    while (sent < payload.size()) {
        const ssize_t w = ::write(fd, payload.data() + sent, payload.size() - sent);
        if (w <= 0) {
            break;
        }
        sent += static_cast<size_t>(w);
    }

    std::string reply;
    struct pollfd pfd {};
    pfd.fd = fd;
    pfd.events = POLLIN;
    while (::poll(&pfd, 1, 2000) > 0) {
        char buf[1024];
        const ssize_t n = ::read(fd, buf, sizeof(buf));
        if (n <= 0) {
            break;
        }
        reply.append(buf, static_cast<size_t>(n));
        if (reply.find('\n') != std::string::npos) {
            break;
        }
    }
    ::close(fd);
    while (!reply.empty() && (reply.back() == '\n' || reply.back() == '\r')) {
        reply.pop_back();
    }
    return reply;
}

bool has_line(const std::vector<std::string>& lines, const std::string& exact) {
    for (const auto& l : lines) {
        if (l == exact) {
            return true;
        }
    }
    return false;
}

bool has_prefix(const std::vector<std::string>& lines, const std::string& prefix) {
    for (const auto& l : lines) {
        if (l.rfind(prefix, 0) == 0) {
            return true;
        }
    }
    return false;
}

TEST(Fm6SimulatorEngineTest, Fm6ProvisioningResetAndDlmRulesMatchFirmware) {
    greenup::sim::BoardConfig cfg;
    cfg.reference = "058001";
    cfg.initial_fm = 1;
    cfg.bt_enabled = true;
    cfg.modbus_ema = true;
    cfg.modbus_dlma = true;
    cfg.ccs = 25;
    cfg.ccel = 16;

    greenup::sim::Fm6BoardEngine engine(cfg);
    std::vector<std::string> tx;
    engine.set_callbacks([&](const std::string& line) { tx.push_back(line); }, nullptr);

    engine.process_command("RaspberryPiMode?");
    EXPECT_TRUE(has_line(tx, "RaspberryPiMode:0"));
    tx.clear();
    engine.process_command("FM?");
    EXPECT_TRUE(tx.empty()); // Commands before handshake are ignored

    engine.process_command("RaspberryPiModeOK");
    EXPECT_FALSE(has_line(tx, "Side:49"));
    EXPECT_TRUE(has_line(tx, "DIP1:1"));
    EXPECT_TRUE(has_line(tx, "DIP2:0"));
    EXPECT_TRUE(has_line(tx, "Initialized:0"));
    tx.clear();
    engine.process_command("RaspberryPiModeOK");
    EXPECT_TRUE(has_line(tx, "Side:49"));
    EXPECT_TRUE(has_line(tx, "DIP1:1"));
    EXPECT_TRUE(has_line(tx, "DIP2:0"));

    tx.clear();
    engine.process_command("FM:6");
    EXPECT_TRUE(has_line(tx, "FM:6"));
    EXPECT_TRUE(has_line(tx, "ModbusDLMA:0"));

    auto snap = engine.snapshot();
    EXPECT_EQ(snap.fm, 6);
    EXPECT_EQ(snap.fm_eeprom, 6);
    EXPECT_FALSE(snap.modbus_dlma);
    EXPECT_FALSE(snap.bt_enabled);
    EXPECT_FALSE(snap.t2s_charge_auth);

    // Enabling DLM after FM:6 works until a reset/BTNOK
    engine.process_command("ModbusDLMA:1");
    EXPECT_TRUE(engine.snapshot().modbus_dlma);

    // BTNOK resets EEPROM FM -> 0xFF and CCEl -> CCS; Reset reloads EEPROM
    tx.clear();
    engine.process_command("BTNOK");
    snap = engine.snapshot();
    EXPECT_EQ(snap.fm_eeprom, 0xFF);
    EXPECT_EQ(snap.ccel, 25);
    engine.process_command("Reset");
    snap = engine.snapshot();
    EXPECT_EQ(snap.fm, 1);
}

TEST(Fm6SimulatorEngineTest, CurrentSetpointTwoDigitFormattingAndFloors) {
    greenup::sim::BoardConfig cfg;
    cfg.reference = "058001";
    cfg.ccs = 32;
    cfg.ccel = 32;
    greenup::sim::Fm6BoardEngine engine(cfg);
    std::vector<std::string> tx;
    engine.set_callbacks([&](const std::string& line) { tx.push_back(line); }, nullptr);

    // Zero-padded CC:08 succeeds
    engine.process_command("CC:08");
    EXPECT_EQ(engine.snapshot().ccco, 8);
    EXPECT_TRUE(has_line(tx, "CC:08"));

    // Non-zero-padded CC:8 / CCS:8 / CCEl:8 parse substring ":8" -> 0 on stock firmware
    tx.clear();
    engine.process_command("CC:8");
    EXPECT_EQ(engine.snapshot().ccco, 0);
    engine.process_command("CCS:8");
    EXPECT_EQ(engine.snapshot().ccs, 0);
    engine.process_command("CCEl:8");
    EXPECT_EQ(engine.snapshot().ccel, 0);
    engine.process_command("CCS:32");
    engine.process_command("CCEl:32");
    engine.process_command("CC:16");
    // Outside charging states, CC:xx echoes CCCo without recalculating CC from cable limit
    engine.plug_t2s(13);
    tx.clear();
    engine.process_command("CC:20");
    EXPECT_TRUE(has_line(tx, "CC:20"));
    EXPECT_EQ(engine.snapshot().ccco, 20);

    // Three-phase 058048 supports CC:06 in register while PWM clamps to 13.2 A floor
    greenup::sim::BoardConfig cfg3p;
    cfg3p.reference = "058048";
    cfg3p.dom_enabled = true;
    greenup::sim::Fm6BoardEngine engine3p(cfg3p);
    std::vector<std::string> tx3p;
    engine3p.set_callbacks([&](const std::string& line) { tx3p.push_back(line); }, nullptr);
    engine3p.plug_t2s(32);
    engine3p.process_command("CC:06");
    EXPECT_EQ(engine3p.snapshot().ccco, 6);
    EXPECT_TRUE(engine3p.snapshot().three_phase);
    // Outside charging states (C/D/E/I), CC is not recomputed from CCCo
    EXPECT_EQ(engine3p.snapshot().cc, 32);
    // Single-phase CC:00 sets ccco=0 cleanly
    engine.process_command("CC:00");
    EXPECT_EQ(engine.snapshot().ccco, 0);
}

TEST(Fm6SimulatorEngineTest, AntiSequestrationT2sLifecyclePauseAndPreemption) {
    greenup::sim::BoardConfig cfg;
    cfg.reference = "058011"; // 058011 has T2S + DOM 2P+T
    cfg.dom_enabled = true;
    cfg.modbus_ema = true;
    cfg.modbus_dlma = true;
    cfg.ramp_w_ms = 20;
    cfg.ocppcto_ms = 200;

    greenup::sim::Fm6BoardEngine engine(cfg);
    std::vector<std::string> tx;
    engine.set_callbacks([&](const std::string& line) { tx.push_back(line); }, nullptr);
    engine.process_command("RaspberryPiModeOK");
    engine.process_command("FM:6");
    // FM:6 intentionally resets ModbusDLMA=0 on stock firmware; re-enable explicitly after FM:6
    engine.process_command("ModbusDLMA:1");
    tx.clear();

    // 1. Plug T2S while unauthorized -> State:A -> Preparing-T2S -> unlocked!
    engine.plug_t2s(32);
    auto snap = engine.snapshot();
    EXPECT_EQ(snap.state, greenup::ChargerState::A);
    EXPECT_FALSE(snap.cable_locked);
    EXPECT_TRUE(has_line(tx, "OCPPStatus:Preparing-T2S"));

    // 2. Badge read flow: RFIDIdLP -> RFIDA:1 -> RFIDId -> State:B (locked)
    tx.clear();
    engine.process_command("RFIDIdLP:DEADBEEF");
    engine.process_command("RFIDA:1");
    engine.process_command("RFIDId:DEADBEEF");
    snap = engine.snapshot();
    EXPECT_EQ(snap.state, greenup::ChargerState::B);
    EXPECT_TRUE(snap.cable_locked);
    EXPECT_TRUE(has_line(tx, "RFIDId:DEADBEEF"));
    EXPECT_TRUE(snap.badge_accepted);

    // 3. EV requests charge + OCPP RemoteStart CAUOK -> State:C -> State:E (direct contactor close)
    tx.clear();
    engine.ev_request_charge();
    engine.process_command("CAUOK");
    snap = engine.snapshot();
    EXPECT_EQ(snap.state, greenup::ChargerState::E);
    EXPECT_TRUE(snap.t2s_contactor_closed);
    engine.process_command("OCPPPS?");
    EXPECT_TRUE(has_line(tx, "OCPPStatus:Charging"));

    // 4. Telemetry includes CCI + MID registers + DLMCI
    tx.clear();
    engine.emit_telemetry_now();
    EXPECT_TRUE(has_prefix(tx, "CPh:Mono"));
    EXPECT_TRUE(has_prefix(tx, "CCI:"));
    EXPECT_TRUE(has_prefix(tx, "Volt:"));
    EXPECT_TRUE(has_prefix(tx, "Freq:"));
    EXPECT_TRUE(has_prefix(tx, "DLMCI:"));
    EXPECT_TRUE(has_prefix(tx, "Ener:"));
    EXPECT_TRUE(has_prefix(tx, "MP:"));

    // Under FM:6 (RFIDE=1), front-panel Stop button emits OCPP count and does NOT stop charge
    tx.clear();
    engine.press_stop_button();
    EXPECT_TRUE(has_prefix(tx, "OCPP count:"));
    EXPECT_FALSE(has_line(tx, "SBF:0"));
    EXPECT_EQ(engine.snapshot().state, greenup::ChargerState::E);

    // 5. EV suspends (CP=9V) -> State:I + OCPPPS? reports SuspendedEV
    tx.clear();
    engine.ev_suspend_charge();
    snap = engine.snapshot();
    EXPECT_EQ(snap.state, greenup::ChargerState::I);
    EXPECT_FALSE(snap.t2s_contactor_closed);
    EXPECT_TRUE(snap.cable_locked);
    engine.process_command("OCPPPS?");
    EXPECT_TRUE(has_line(tx, "OCPPStatus:SuspendedEV"));

    // 6. Transaction stop via CAUNOK + RFIDA:3 -> emits WT: then unlocks back to State:A
    tx.clear();
    engine.process_command("CAUNOK");
    engine.process_command("RFIDA:3");
    snap = engine.snapshot();
    EXPECT_EQ(snap.state, greenup::ChargerState::A);
    EXPECT_FALSE(snap.cable_locked);
    EXPECT_TRUE(has_prefix(tx, "WT:"));
    EXPECT_TRUE(has_line(tx, "State:A"));

    // 7. Unplug returns Available; badge accepted before plug-in emits OCPPStatus:Preparing
    tx.clear();
    engine.unplug_t2s();
    EXPECT_TRUE(has_line(tx, "OCPPStatus:Available"));
    tx.clear();
    engine.process_command("RFIDA:2");
    EXPECT_FALSE(has_line(tx, "RFIDAF:2")); // No badge read -> silent
    engine.process_command("RFIDIdLP:CAFEBABE");
    engine.process_command("RFIDA:1");
    EXPECT_TRUE(has_line(tx, "OCPPStatus:Preparing"));
    tx.clear();
    engine.process_command("RFIDA:3");
    EXPECT_TRUE(has_line(tx, "RFIDA:3"));
    EXPECT_FALSE(has_line(tx, "RFIDAF:2")); // RFIDA:2/3 in State:A clears silently on stock firmware
    tx.clear();
    engine.process_command("RFIDIdLP:CAFEBABE");
    engine.process_command("RFIDA:0");
    EXPECT_TRUE(has_line(tx, "RFIDAF:2")); // RFIDA:0 after badge read emits RFIDAF:2
}

TEST(Fm6SimulatorEngineTest, DomesticChargeAndT2sPreemptionAndFaults) {
    greenup::sim::BoardConfig cfg;
    cfg.reference = "058011";
    cfg.dom_enabled = true;
    cfg.ramp_w_ms = 20;

    greenup::sim::Fm6BoardEngine engine(cfg);
    std::vector<std::string> tx;
    engine.set_callbacks([&](const std::string& line) { tx.push_back(line); }, nullptr);
    engine.process_command("RaspberryPiModeOK");
    engine.process_command("FM:6");
    // FM:6 intentionally resets ModbusDLMA=0 on stock firmware; re-enable explicitly after FM:6
    engine.process_command("ModbusDLMA:1");
    tx.clear();

    // Plug DOM -> Preparing-DOM, authorize (RFIDA:1 + RFIDId + CAUOK) -> State:F -> State:W -> State:H
    engine.plug_dom();
    EXPECT_TRUE(has_line(tx, "OCPPStatus:Preparing-DOM"));
    engine.process_command("RFIDA:1");
    engine.process_command("RFIDId:REMOTE01");
    engine.process_command("CAUOK");
    std::this_thread::sleep_for(35ms);
    engine.tick();
    auto snap = engine.snapshot();
    EXPECT_EQ(snap.state, greenup::ChargerState::H);
    EXPECT_TRUE(snap.dom_contactor_closed);

    // With RFIDE=1 (FM:6), EVPlugged is NOT refreshed in State:H -> plugging T2S does NOT preempt DOM
    engine.plug_t2s(32);
    snap = engine.snapshot();
    EXPECT_TRUE(snap.dom_contactor_closed);
    EXPECT_EQ(snap.state, greenup::ChargerState::H);

    // With RFIDE=0, T2S cable plugged during DOM charge preempts DOM in hardware
    engine.process_command("RFIDENOK");
    engine.plug_dom();
    engine.process_command("CAUOK");
    engine.plug_t2s(32);
    snap = engine.snapshot();
    EXPECT_FALSE(snap.dom_contactor_closed);
    EXPECT_EQ(snap.state, greenup::ChargerState::C);

    // Diode fault checked in State:C -> State:R + E:0009, auto-clears to State:A + E:0000 on unplug
    greenup::sim::FaultInjectionFlags flags;
    flags.diode_fault = true;
    engine.set_fault_flags(flags);
    engine.tick();
    snap = engine.snapshot();
    EXPECT_EQ(snap.state, greenup::ChargerState::R);
    EXPECT_EQ(snap.error_code, 9);
    EXPECT_FALSE(snap.t2s_contactor_closed);
    EXPECT_FALSE(snap.cable_locked);

    flags.diode_fault = false;
    engine.set_fault_flags(flags);
    engine.unplug_dom();
    engine.unplug_t2s();
    EXPECT_EQ(engine.snapshot().error_code, 0);
    EXPECT_EQ(engine.snapshot().state, greenup::ChargerState::A);

    // Re-enable RFIDE=1 for FM:6 checks, then verify RFIDA:4 inhibits unlock (State:K) and E:0012 -> State:V
    engine.process_command("RFIDEOK");
    engine.plug_t2s(32);
    engine.process_command("RFIDA:1");
    engine.process_command("RFIDId:REMOTE02");
    engine.process_command("CAUOK");
    engine.ev_request_charge();
    EXPECT_EQ(engine.snapshot().state, greenup::ChargerState::E);
    engine.process_command("RFIDA:4");
    engine.process_command("CAUNOK");
    engine.ev_suspend_charge();
    EXPECT_EQ(engine.snapshot().state, greenup::ChargerState::K);
    EXPECT_TRUE(engine.snapshot().cable_locked);
    engine.process_command("RFIDA:3");
    EXPECT_EQ(engine.snapshot().state, greenup::ChargerState::A);
    EXPECT_FALSE(engine.snapshot().cable_locked);
    engine.inject_fault(12);
    EXPECT_EQ(engine.snapshot().state, greenup::ChargerState::V);
    engine.clear_fault();

    // Contactor weld fault during State:E stop -> State:W -> State:S + E:0007
    engine.plug_t2s(32);
    engine.process_command("RFIDA:1");
    engine.process_command("RFIDId:REMOTE03");
    engine.process_command("CAUOK");
    engine.ev_request_charge();
    EXPECT_EQ(engine.snapshot().state, greenup::ChargerState::E);
    flags.contactor_weld = true;
    engine.set_fault_flags(flags);
    engine.ev_suspend_charge();
    snap = engine.snapshot();
    EXPECT_EQ(snap.state, greenup::ChargerState::S);
    EXPECT_EQ(snap.error_code, 7);
}

TEST(Fm6SimulatorIntegrationTest, DualBoardSwappedSidesBootloaderControlServerAndRfid) {
    const auto tmp_dir = std::filesystem::temp_directory_path() / "greenup_fm6_sim_test";
    std::filesystem::remove_all(tmp_dir);
    std::filesystem::create_directories(tmp_dir);

    const std::string port1 = (tmp_dir / "ttyUSB0").string();
    const std::string port2 = (tmp_dir / "ttyUSB1").string();
    const std::string rfid_port = (tmp_dir / "ttyACM0").string();
    const std::string sock_path = (tmp_dir / "control.sock").string();

    // Intentionally swap sides on ports AND put Side:49 in bootloader initially
    greenup::sim::BoardConfig cfg1;
    cfg1.reference = "058048";
    cfg1.serial_number = "DUAL_L";
    cfg1.side = 48;
    cfg1.dom_enabled = true;
    cfg1.ramp_w_ms = 20;

    greenup::sim::BoardConfig cfg2;
    cfg2.reference = "058048";
    cfg2.serial_number = "DUAL_R";
    cfg2.side = 49;
    cfg2.dom_enabled = true;
    cfg2.start_in_bootloader = true;
    cfg2.ramp_w_ms = 20;

    auto w1 = std::make_shared<greenup::sim::BoardWorker>(cfg1, port1);
    auto w2 = std::make_shared<greenup::sim::BoardWorker>(cfg2, port2);
    auto rfid = std::make_shared<greenup::sim::RfidUsbEmulator>(rfid_port);

    ASSERT_TRUE(w1->start());
    ASSERT_TRUE(w2->start());
    ASSERT_TRUE(rfid->start());

    greenup::sim::SimControlServer server(sock_path, {w1, w2}, rfid);
    ASSERT_TRUE(server.start());

    // Start UsbAcmRfidReader against virtual ttyACM0
    std::mutex uid_mtx;
    std::condition_variable uid_cv;
    std::string received_uid;
    greenup::rfid::UsbAcmConfig rfid_cfg;
    rfid_cfg.serial_port = rfid_port;
    rfid_cfg.reconnect_delay_ms = 100;
    greenup::rfid::UsbAcmRfidReader reader(rfid_cfg, [&](const std::string& uid) {
        std::lock_guard<std::mutex> lk(uid_mtx);
        received_uid = uid;
        uid_cv.notify_all();
    });
    reader.start();

    // Start GreenupController targeting Side:49 (Right) with auto:<tmp_dir> discovery
    std::mutex ctrl_mtx;
    std::condition_variable ctrl_cv;
    bool connected = false;
    greenup::ChargerIdentity ident;

    greenup::ControllerConfig ctrl_cfg;
    ctrl_cfg.serial_port = "auto:" + tmp_dir.string();
    ctrl_cfg.target_side = greenup::TargetSideFilter::Right;
    ctrl_cfg.dom_socket_mode = greenup::DomSocketMode::Evse;
    ctrl_cfg.command_timeout_ms = 300;
    ctrl_cfg.bootloader_wait_ms = 50;
    ctrl_cfg.reconnect_delay_ms = 100;

    greenup::GreenupController controller(ctrl_cfg, {
                                                        [&](const greenup::ChargerIdentity& id) {
                                                            std::lock_guard<std::mutex> lk(ctrl_mtx);
                                                            ident = id;
                                                            connected = true;
                                                            ctrl_cv.notify_all();
                                                        },
                                                        nullptr,
                                                        nullptr,
                                                        nullptr,
                                                    });
    controller.start();

    {
        std::unique_lock<std::mutex> lk(ctrl_mtx);
        ASSERT_TRUE(ctrl_cv.wait_for(lk, 12s, [&] { return connected; }));
    }
    EXPECT_EQ(ident.side, greenup::ChargerSide::Right);
    EXPECT_EQ(ident.serial_number, "DUAL_R");
    EXPECT_EQ(ident.functioning_mode, 6);

    // Control socket commands: swipe badge -> reader receives UID; plug -> status shows pp=32
    const auto badge_res = send_unix_json_line(sock_path, R"({"cmd":"badge","uid":"A1B2C3D4"})");
    EXPECT_NE(badge_res.find("\"ok\":true"), std::string::npos);

    {
        std::unique_lock<std::mutex> lk(uid_mtx);
        ASSERT_TRUE(uid_cv.wait_for(lk, 3s, [&] { return !received_uid.empty(); }));
    }
    EXPECT_EQ(received_uid, "A1B2C3D4");

    EXPECT_NE(send_unix_json_line(sock_path, R"({"cmd":"plug","side":"right","pp":32})").find("\"ok\":true"),
              std::string::npos);
    const auto status_res = send_unix_json_line(sock_path, R"({"cmd":"status","side":"right"})");
    EXPECT_NE(status_res.find("\"pp_ampacity\":32"), std::string::npos);
    EXPECT_NE(status_res.find("\"side\":49"), std::string::npos);

    // Control characters (e.g. bootloader exit bytes arriving after timeout) must be JSON-escaped
    w2->engine().process_command(std::string("\x1b\x01\x04", 3) + "RaspberryPiModeOK");
    const auto escaped_res = server.handle_request(R"({"cmd":"status","side":"right"})");
    EXPECT_NE(escaped_res.find(R"(\u001b\u0001\u0004RaspberryPiModeOK)"), std::string::npos);
    for (unsigned char ch : escaped_res) {
        EXPECT_GE(ch, 0x20U);
    }

    controller.stop();
    reader.stop();
    server.stop();
    rfid->stop();
    w1->stop();
    w2->stop();
    std::filesystem::remove_all(tmp_dir);
}

TEST(Fm6SimulatorTest, FrontButtonEmitsOcppPacWhenEnabledAndNothingWhenDisabled) {
    greenup::sim::BoardConfig cfg{};
    cfg.initial_fm = 6;
    greenup::sim::Fm6BoardEngine engine(cfg);
    std::vector<std::string> tx;
    engine.set_callbacks([&](const std::string& line) { tx.push_back(line); }, nullptr);

    engine.process_command("RaspberryPiModeOK");
    engine.process_command("RFIDEOK");
    engine.process_command("RFIDUMOK");
    engine.plug_t2s(32);

    // Default OCPPPAC=0: pressing button emits OCPP count only, no OCPPPAC:*
    tx.clear();
    engine.press_stop_button();
    EXPECT_EQ(std::find(tx.begin(), tx.end(), "OCPPPAC:1"), tx.end());
    EXPECT_EQ(std::find(tx.begin(), tx.end(), "OCPPPAC:0"), tx.end());

    // Enable OCPPPACOK (no reply line on real ATmega) -> press in State:A emits OCPPPAC:1
    tx.clear();
    engine.process_command("OCPPPACOK");
    EXPECT_TRUE(tx.empty());
    EXPECT_TRUE(engine.snapshot().ocpp_pac);

    engine.press_stop_button();
    EXPECT_NE(std::find(tx.begin(), tx.end(), "OCPPPAC:1"), tx.end());

    // Enter active session -> press emits OCPPPAC:0
    engine.process_command("RFIDIdLP:AABBCCDD");
    engine.process_command("RFIDA:1");
    engine.process_command("RFIDId:AABBCCDD");
    engine.process_command("CAUOK");
    engine.ev_request_charge();
    ASSERT_EQ(engine.snapshot().state, greenup::ChargerState::E);

    tx.clear();
    engine.press_stop_button();
    EXPECT_NE(std::find(tx.begin(), tx.end(), "OCPPPAC:0"), tx.end());

    // Disable OCPPPACNOK -> no OCPPPAC:* emitted
    engine.process_command("OCPPPACNOK");
    EXPECT_FALSE(engine.snapshot().ocpp_pac);
    tx.clear();
    engine.press_stop_button();
    EXPECT_EQ(std::find(tx.begin(), tx.end(), "OCPPPAC:0"), tx.end());
}

TEST(Fm6SimulatorEngineTest, OvercurrentE0010AndE0011TripAfterEightSecondsAndCphMonoOnThreePhase) {
    // 1. T2S overcurrent >= 1.2 * CC for 8 consecutive 1 Hz ticks -> E:0010 + State:R + RFIDAF:3
    {
        greenup::sim::BoardConfig cfg{};
        cfg.reference = "058048"; // 3P 32A with 2P+T
        cfg.dom_enabled = true;
        cfg.car_single_phase = true; // 1-phase EV on 3-phase charger -> CPh:Mono
        greenup::sim::Fm6BoardEngine engine(cfg);
        std::vector<std::string> tx;
        engine.set_callbacks([&](const std::string& line) { tx.push_back(line); }, nullptr);
        engine.process_command("RaspberryPiModeOK");
        engine.process_command("FM:6");
        engine.plug_t2s(32);
        engine.process_command("RFIDIdLP:11223344");
        engine.process_command("RFIDA:1");
        engine.process_command("RFIDId:11223344");
        engine.process_command("CC:10");
        engine.process_command("CAUOK");
        engine.ev_request_charge();
        ASSERT_EQ(engine.snapshot().state, greenup::ChargerState::E);

        tx.clear();
        engine.set_forced_draw_a(12.5); // >= 1.2 * 10 = 12.0 A
        for (int i = 0; i < 7; ++i) {
            engine.emit_telemetry_now();
            EXPECT_EQ(engine.snapshot().state, greenup::ChargerState::E);
        }
        EXPECT_TRUE(has_line(tx, "CPh:Mono"));
        engine.emit_telemetry_now(); // 8th consecutive second -> trips E:0010
        EXPECT_EQ(engine.snapshot().state, greenup::ChargerState::R);
        EXPECT_EQ(engine.snapshot().error_code, 10);
        EXPECT_FALSE(engine.snapshot().t2s_contactor_closed);
        EXPECT_FALSE(engine.snapshot().cable_locked);
        EXPECT_TRUE(has_line(tx, "E:0010"));
        EXPECT_TRUE(has_line(tx, "State:R"));
        EXPECT_TRUE(has_line(tx, "RFIDAF:3"));
    }

    // 2. DOM 2P+T overcurrent >= 19.2 A for 8 consecutive 1 Hz ticks -> E:0011 + State:R
    {
        greenup::sim::BoardConfig cfg{};
        cfg.reference = "058010";
        cfg.dom_enabled = true;
        greenup::sim::Fm6BoardEngine engine(cfg);
        std::vector<std::string> tx;
        engine.set_callbacks([&](const std::string& line) { tx.push_back(line); }, nullptr);
        engine.process_command("RaspberryPiModeOK");
        engine.process_command("FM:6");
        engine.plug_dom();
        engine.process_command("RFIDIdLP:55667788");
        engine.process_command("RFIDA:1");
        engine.process_command("RFIDId:55667788");
        engine.process_command("CAUOK");
        ASSERT_EQ(engine.snapshot().state, greenup::ChargerState::H);

        tx.clear();
        engine.set_forced_draw_a(19.5);
        for (int i = 0; i < 7; ++i) {
            engine.emit_telemetry_now();
            EXPECT_EQ(engine.snapshot().state, greenup::ChargerState::H);
        }
        engine.emit_telemetry_now(); // 8th second -> E:0011
        EXPECT_EQ(engine.snapshot().state, greenup::ChargerState::R);
        EXPECT_EQ(engine.snapshot().error_code, 11);
        EXPECT_FALSE(engine.snapshot().dom_contactor_closed);
        EXPECT_TRUE(has_line(tx, "E:0011"));
        EXPECT_TRUE(has_line(tx, "State:R"));
    }
}

TEST(Fm6SimulatorEngineTest, Fm6BootAuthBugSingleWtInStateKAndAutoClearE0001AndStateN) {
    // 1. Cold boot in FM:6 on dual-point 20A ref (058011): CAU starts true in RAM, CCS clamped to 20A, DLMA reset
    greenup::sim::BoardConfig cfg{};
    cfg.reference = "058011";
    cfg.initial_fm = 6;
    cfg.ccs = 32;
    cfg.modbus_dlma = true;
    cfg.ramp_w_ms = 10;
    greenup::sim::Fm6BoardEngine engine(cfg);
    auto snap = engine.snapshot();
    EXPECT_TRUE(snap.t2s_charge_auth);
    EXPECT_TRUE(snap.dom_charge_auth);
    EXPECT_EQ(snap.ccs, 20);
    EXPECT_FALSE(snap.modbus_dlma);

    std::vector<std::string> tx;
    engine.set_callbacks([&](const std::string& line) { tx.push_back(line); }, nullptr);
    engine.process_command("CAUNOK");
    EXPECT_FALSE(engine.snapshot().t2s_charge_auth);

    // 2. E:0001 lock failure from State:A auto-clears to E:0000 + State:A on unplug
    greenup::sim::FaultInjectionFlags flags{};
    flags.lock_jam = true;
    engine.set_fault_flags(flags);
    engine.plug_t2s(32);
    engine.process_command("RFIDIdLP:AABBCCDD");
    engine.process_command("RFIDA:1");
    engine.process_command("RFIDId:AABBCCDD");
    EXPECT_EQ(engine.snapshot().state, greenup::ChargerState::R);
    EXPECT_EQ(engine.snapshot().error_code, 1);
    flags.lock_jam = false;
    engine.set_fault_flags(flags);
    engine.unplug_t2s();
    EXPECT_EQ(engine.snapshot().state, greenup::ChargerState::A);
    EXPECT_EQ(engine.snapshot().error_code, 0);

    // 3. Single WT: summary across State:K inhibit-unlock lifecycle (no duplicate WT on exit)
    engine.plug_t2s(32);
    engine.process_command("RFIDIdLP:AABBCCDD");
    engine.process_command("RFIDA:1");
    engine.process_command("RFIDId:AABBCCDD");
    engine.process_command("CAUOK");
    engine.ev_request_charge();
    ASSERT_EQ(engine.snapshot().state, greenup::ChargerState::E);
    tx.clear();
    engine.process_command("RFIDA:4");
    engine.ev_suspend_charge();
    engine.process_command("CAUNOK");
    ASSERT_EQ(engine.snapshot().state, greenup::ChargerState::K);
    engine.process_command("RFIDA:3");
    EXPECT_EQ(engine.snapshot().state, greenup::ChargerState::A);
    int wt_count = 0;
    for (const auto& l : tx) {
        if (l.rfind("WT:", 0) == 0) {
            ++wt_count;
        }
    }
    EXPECT_EQ(wt_count, 1);
    EXPECT_TRUE(has_line(tx, "SBF:0"));

    // 4. Unplug from State:N routes through State:B -> State:L -> State:A
    engine.process_command("RFIDIdLP:AABBCCDD");
    engine.process_command("RFIDA:1");
    engine.process_command("RFIDId:AABBCCDD");
    engine.process_command("CAUOK");
    engine.ev_request_ventilation();
    ASSERT_EQ(engine.snapshot().state, greenup::ChargerState::N);
    tx.clear();
    engine.unplug_t2s();
    EXPECT_EQ(engine.snapshot().state, greenup::ChargerState::A);
    EXPECT_TRUE(has_line(tx, "State:B"));
    EXPECT_TRUE(has_line(tx, "State:L"));
    EXPECT_TRUE(has_line(tx, "State:A"));
}

TEST(Fm6SimulatorEngineTest, RebootClampsCcelDownToCcs) {
    greenup::sim::BoardConfig cfg{};
    cfg.reference = "058000";
    cfg.initial_fm = 6;
    cfg.ccs = 20;
    cfg.ccel = 32; // exceeds hardware rating -> must be clamped to 20 on boot
    greenup::sim::Fm6BoardEngine engine(cfg);
    EXPECT_EQ(engine.snapshot().ccel, 20);
    EXPECT_EQ(engine.snapshot().eeprom_writes, 1);

    // Simulating a host sending CCEl:32 on a 20A board followed by reboot -> clamped back to 20 with an EEPROM write
    engine.process_command("RaspberryPiModeOK");
    engine.process_command("CCEl:32");
    EXPECT_EQ(engine.snapshot().ccel, 32);
    const int writes_before = engine.snapshot().eeprom_writes;
    engine.reboot();
    EXPECT_EQ(engine.snapshot().ccel, 20);
    EXPECT_EQ(engine.snapshot().eeprom_writes, writes_before + 1);
}

TEST(Fm6SimulatorEngineTest, DomStopRoutesThroughStateFAndSupportsResidualRfidaf2) {
    greenup::sim::BoardConfig cfg{};
    cfg.reference = "058012";
    cfg.initial_fm = 6;
    cfg.dom_enabled = true;
    greenup::sim::Fm6BoardEngine engine(cfg);
    std::vector<std::string> tx;
    engine.set_callbacks([&](const std::string& line) { tx.push_back(line); }, nullptr);

    engine.process_command("RaspberryPiModeOK");
    engine.plug_dom();
    engine.process_command("RFIDIdLP:DOM_TEST");
    engine.process_command("RFIDA:1");
    engine.process_command("RFIDId:DOM_TEST");
    engine.process_command("CAUOK");
    ASSERT_EQ(engine.snapshot().state, greenup::ChargerState::H);

    // Stopping DOM via RFIDA:3 from State:H routes through State:F before State:A
    tx.clear();
    engine.process_command("RFIDA:3");
    EXPECT_EQ(engine.snapshot().state, greenup::ChargerState::A);
    const auto it_f = std::find(tx.begin(), tx.end(), "State:F");
    const auto it_a = std::find(tx.begin(), tx.end(), "State:A");
    ASSERT_NE(it_f, tx.end());
    ASSERT_NE(it_a, tx.end());
    EXPECT_LT(it_f, it_a);

    // One-shot residual RFIDAF:2 right after RFIDIdLP echo
    tx.clear();
    engine.inject_residual_rfidaf2_next_lp();
    engine.process_command("RFIDIdLP:NEXT_TAG");
    EXPECT_TRUE(has_line(tx, "RFIDIdLP:NEXT_TAG"));
    EXPECT_TRUE(has_line(tx, "RFIDAF:2"));

    // Subsequent RFIDIdLP does NOT emit another residual RFIDAF:2
    tx.clear();
    engine.process_command("RFIDIdLP:NEXT_TAG2");
    EXPECT_TRUE(has_line(tx, "RFIDIdLP:NEXT_TAG2"));
    EXPECT_FALSE(has_line(tx, "RFIDAF:2"));
}

} // namespace
