// SPDX-License-Identifier: Apache-2.0

#include "BoardWorker.hpp"
#include "GreenupController.hpp"
#include "SimBoardFixture.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <gtest/gtest.h>
#include <mutex>
#include <pty.h>
#include <termios.h>
#include <unistd.h>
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

template <typename Predicate> bool wait_until(Predicate&& pred, int timeout_ms = 2000) {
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
    greenup::sim::BoardConfig sim_cfg{};
    sim_cfg.initial_fm = 1;       // Legacy FM:1 -> must switch to FM:6
    sim_cfg.ccel = 16;            // Legacy EEPROM limit -> must unlock to CCEl:32
    sim_cfg.bt_enabled = true;    // Bluetooth ON -> must send BTNOK
    sim_cfg.reference = "059049"; // 3P 32A 2-point with 2P+T
    sim_cfg.side = 49;
    sim_cfg.ccs = 32;

    SimBoardFixture sim(sim_cfg);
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

    auto cfg = make_fast_config(sim.port_path());
    cfg.min_current_A = 8; // Must be raised to 13A because Reference 059049 is 3-phase!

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

    const auto cmds = sim.snapshot().rx_commands;
    auto has_cmd = [&](const std::string& target) { return std::find(cmds.begin(), cmds.end(), target) != cmds.end(); };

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
    greenup::sim::BoardConfig sim_cfg{};
    sim_cfg.initial_fm = 6;
    sim_cfg.ccel = 32;
    sim_cfg.bt_enabled = false;
    sim_cfg.modbus_ema = true;
    sim_cfg.modbus_dlma = false;

    SimBoardFixture sim(sim_cfg);
    ASSERT_TRUE(sim.start());

    auto cfg = make_fast_config(sim.port_path());
    cfg.modbus_meter_mode = ModbusMeterMode::Auto;

    GreenupController ctrl(cfg, {});
    ctrl.start();

    ASSERT_TRUE(wait_until([&]() { return ctrl.is_connected(); }));

    const auto id = ctrl.identity();
    EXPECT_TRUE(id.modbus_ema);
    EXPECT_FALSE(id.modbus_dlma);
    EXPECT_EQ(sim.snapshot().eeprom_writes, 0);
    // Fail-closed RAM guard: handshake sends CAUNOK when idle in State:A with zero EEPROM wear
    const auto cmds = sim.snapshot().rx_commands;
    EXPECT_NE(std::find(cmds.begin(), cmds.end(), "CAUNOK"), cmds.end());
    EXPECT_FALSE(sim.snapshot().t2s_charge_auth);
    EXPECT_FALSE(sim.snapshot().dom_charge_auth);

    ctrl.stop();
    sim.stop();
}

TEST(GreenupHandshakeFm6Test, ProvisionsModbusMeterWhenExplicitlyConfigured) {
    greenup::sim::BoardConfig sim_cfg{};
    sim_cfg.initial_fm = 6;
    sim_cfg.ccel = 32;
    sim_cfg.bt_enabled = false;
    sim_cfg.modbus_ema = false;
    sim_cfg.modbus_dlma = false;

    SimBoardFixture sim(sim_cfg);
    ASSERT_TRUE(sim.start());

    auto cfg = make_fast_config(sim.port_path());
    cfg.modbus_meter_mode = ModbusMeterMode::DlmMeter;

    GreenupController ctrl(cfg, {});
    ctrl.start();

    ASSERT_TRUE(wait_until([&]() { return ctrl.is_connected(); }));

    const auto id = ctrl.identity();
    EXPECT_TRUE(id.modbus_ema);
    EXPECT_TRUE(id.modbus_dlma);
    EXPECT_EQ(sim.snapshot().eeprom_writes, 2);

    ctrl.stop();
    sim.stop();
}

TEST(GreenupHandshakeFm6Test, SwitchFromFm1WithDlmMeterPreservesModbusDlma) {
    greenup::sim::BoardConfig sim_cfg{};
    sim_cfg.initial_fm = 1;
    sim_cfg.ccel = 16;
    sim_cfg.bt_enabled = true;
    sim_cfg.modbus_ema = false;
    sim_cfg.modbus_dlma = false;

    SimBoardFixture sim(sim_cfg);
    ASSERT_TRUE(sim.start());

    auto cfg = make_fast_config(sim.port_path());
    cfg.modbus_meter_mode = ModbusMeterMode::DlmMeter;

    GreenupController ctrl(cfg, {});
    ctrl.start();

    ASSERT_TRUE(wait_until([&]() { return ctrl.is_connected(); }));

    const auto id = ctrl.identity();
    EXPECT_EQ(id.functioning_mode, 6);
    EXPECT_EQ(sim.snapshot().fm_eeprom, 6);
    EXPECT_EQ(sim.snapshot().ccel, 32);
    EXPECT_FALSE(id.bluetooth_enabled);
    EXPECT_TRUE(id.modbus_ema);
    EXPECT_TRUE(id.modbus_dlma);

    ctrl.stop();
    sim.stop();
}

TEST(GreenupHandshakeFm6Test, BtnokInFm6ReEnforcesFm6EepromAndUnlocksCcel) {
    greenup::sim::BoardConfig sim_cfg{};
    sim_cfg.initial_fm = 6;
    sim_cfg.ccel = 16;
    sim_cfg.bt_enabled = true;

    SimBoardFixture sim(sim_cfg);
    ASSERT_TRUE(sim.start());

    auto cfg = make_fast_config(sim.port_path());
    cfg.disable_bluetooth = true;

    GreenupController ctrl(cfg, {});
    ctrl.start();

    ASSERT_TRUE(wait_until([&]() { return ctrl.is_connected(); }));

    const auto cmds = sim.snapshot().rx_commands;
    auto btnok_it = std::find(cmds.begin(), cmds.end(), "BTNOK");
    // FM:6 resets bt_enabled=false at boot in Fm6BoardEngine; verify FM:6 + CCEl:32 invariants
    EXPECT_EQ(sim.snapshot().fm_eeprom, 6);
    EXPECT_EQ(sim.snapshot().ccel, 32);
    EXPECT_FALSE(ctrl.identity().bluetooth_enabled);
    if (btnok_it != cmds.end()) {
        EXPECT_NE(std::find(btnok_it, cmds.end(), "FM:6"), cmds.end());
    }

    ctrl.stop();
    sim.stop();
}

TEST(GreenupHandshakeFm6Test, RecoversFromBootloaderEscAndCompletesHandshake) {
    greenup::sim::BoardConfig sim_cfg{};
    sim_cfg.start_in_bootloader = true;

    SimBoardFixture sim(sim_cfg);
    ASSERT_TRUE(sim.start());
    ASSERT_TRUE(sim.snapshot().in_bootloader);

    auto cfg = make_fast_config(sim.port_path());
    GreenupController ctrl(cfg, {});
    ctrl.start();

    ASSERT_TRUE(wait_until([&]() { return ctrl.is_connected(); }, 3000));
    EXPECT_FALSE(sim.snapshot().in_bootloader);
    EXPECT_EQ(ctrl.identity().functioning_mode, 6);

    ctrl.stop();
    sim.stop();
}

TEST(GreenupHandshakeFm6Test, DualPointAutoDiscoveryMatchesTargetSideLeft) {
    greenup::sim::BoardConfig right_cfg{};
    right_cfg.side = 49;
    right_cfg.serial_number = "RIGHT01";
    SimBoardFixture sim_right(right_cfg);
    ASSERT_TRUE(sim_right.start());

    greenup::sim::BoardConfig left_cfg{};
    left_cfg.side = 48;
    left_cfg.serial_number = "LEFT02";
    SimBoardFixture sim_left(left_cfg);
    ASSERT_TRUE(sim_left.start());

    auto cfg = make_fast_config("auto");
    cfg.candidate_ports_override = {sim_right.port_path(), sim_left.port_path()};
    cfg.target_side = TargetSideFilter::Left;

    GreenupController ctrl(cfg, {});
    ctrl.start();

    ASSERT_TRUE(wait_until([&]() { return ctrl.is_connected(); }, 3000));

    const auto id = ctrl.identity();
    EXPECT_EQ(id.side, ChargerSide::Left);
    EXPECT_EQ(id.serial_number, "LEFT02");
    EXPECT_EQ(id.device_path, sim_left.port_path());

    ctrl.stop();
    sim_left.stop();
    sim_right.stop();
}

TEST(GreenupHandshakeFm6Test, HotBootDetectsAlreadyPluggedVehicleWithoutOcpppsQuery) {
    greenup::sim::BoardConfig sim_cfg{};
    sim_cfg.initial_cp_voltage = 9;
    sim_cfg.initial_pp_ampacity = 32;

    SimBoardFixture sim(sim_cfg);
    ASSERT_TRUE(sim.start());

    auto cfg = make_fast_config(sim.port_path());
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
    greenup::sim::BoardConfig sim_cfg{};
    sim_cfg.modbus_ema = true;

    SimBoardFixture sim(sim_cfg);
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

    auto cfg = make_fast_config(sim.port_path());
    GreenupController ctrl(cfg, cbs);
    ctrl.start();

    ASSERT_TRUE(wait_until([&]() { return ctrl.is_connected(); }));

    // 1. User plugs T2S cable before badging -> anti-sequestration (unlocked, State:A, Preparing-T2S)
    sim.engine().plug_t2s(32);
    ASSERT_TRUE(wait_until([&]() {
        std::lock_guard<std::mutex> lock(mtx);
        return std::any_of(frames.begin(), frames.end(), [](const ParsedFrame& f) {
            return f.type == FrameType::OcppStatus && f.ocpp_status == OcppStatusKind::PreparingT2S;
        });
    }));
    EXPECT_FALSE(sim.snapshot().cable_locked);
    EXPECT_EQ(sim.snapshot().state, ChargerState::A);

    // 2. Auth Accepted -> RFIDA:1 + RFIDId: -> locks cable and enters State:B
    ASSERT_TRUE(ctrl.send_rfid_accepted("04A1B2C3"));
    ASSERT_TRUE(wait_until([&]() { return sim.snapshot().state == ChargerState::B && sim.snapshot().cable_locked; }));

    // 3. Set current 16A + CAUOK + EV closes S2 -> State:E (charging)
    ASSERT_TRUE(ctrl.set_current_limit(16));
    ASSERT_TRUE(ctrl.set_charge_authorization(true));
    sim.engine().ev_request_charge();
    ASSERT_TRUE(wait_until([&]() { return sim.snapshot().state == ChargerState::E; }));
    EXPECT_EQ(sim.snapshot().cc, 16);

    // 4. Emit 1 Hz telemetry + MID burst -> verify frames parsed AND logged strictly at Debug (Log Hygiene!)
    sim.engine().emit_telemetry_now();
    ASSERT_TRUE(wait_until([&]() {
        std::lock_guard<std::mutex> lock(mtx);
        return std::any_of(frames.begin(), frames.end(),
                           [](const ParsedFrame& f) { return f.type == FrameType::MidEnergy; });
    }));

    {
        std::lock_guard<std::mutex> lock(mtx);
        for (const auto& [lvl, msg] : logs) {
            if (msg.find("CCI:") != std::string::npos || msg.find("Ener:") != std::string::npos ||
                msg.find("Volt:") != std::string::npos || msg.find("MP:") != std::string::npos) {
                EXPECT_LE(static_cast<int>(lvl), static_cast<int>(LogLevel::Debug))
                    << "High-frequency telemetry logged above DEBUG: " << msg;
            }
        }
    }

    // 5. Temporary pause (CAUNOK only) -> State:W -> State:B, cable remains LOCKED
    ASSERT_TRUE(ctrl.set_charge_authorization(false));
    ASSERT_TRUE(wait_until([&]() { return sim.snapshot().state == ChargerState::B; }));
    EXPECT_TRUE(sim.snapshot().cable_locked);

    // 6. Resume -> EV suspends (State:I) -> End transaction (CAUNOK + RFIDA:3) -> clean return to State:A unlocked!
    ASSERT_TRUE(ctrl.set_charge_authorization(true));
    ASSERT_TRUE(wait_until([&]() { return sim.snapshot().state == ChargerState::E; }));
    sim.engine().ev_suspend_charge();
    ASSERT_TRUE(wait_until([&]() { return sim.snapshot().state == ChargerState::I; }));

    ASSERT_TRUE(ctrl.send_stop_and_release_transaction());
    ASSERT_TRUE(wait_until([&]() { return sim.snapshot().state == ChargerState::A; }));
    EXPECT_FALSE(sim.snapshot().cable_locked);

    ctrl.stop();
    sim.stop();
}

TEST(GreenupHandshakeFm6Test, AutoReconnectsAfterAtmegaRebootStateX) {
    SimBoardFixture sim{};
    ASSERT_TRUE(sim.start());

    std::atomic<int> connect_count{0};
    std::atomic<int> disconnect_count{0};

    ControllerCallbacks cbs{};
    cbs.on_connected = [&](const ChargerIdentity&) { ++connect_count; };
    cbs.on_disconnected = [&](const std::string&) { ++disconnect_count; };

    auto cfg = make_fast_config(sim.port_path());
    GreenupController ctrl(cfg, cbs);
    ctrl.start();

    ASSERT_TRUE(wait_until([&]() { return connect_count.load() == 1; }));

    // Trigger ATmega reboot (State:X -> RaspberryPi?)
    sim.engine().reboot();

    ASSERT_TRUE(wait_until([&]() { return disconnect_count.load() >= 1 && connect_count.load() >= 2; }, 3000));
    EXPECT_TRUE(ctrl.is_connected());

    ctrl.stop();
    sim.stop();
}

TEST(GreenupHandshakeFm6Test, SyncCommandTimeoutAndCoalescedCurrentCommands) {
    SimBoardFixture sim{};
    ASSERT_TRUE(sim.start());

    auto cfg = make_fast_config(sim.port_path());
    GreenupController ctrl(cfg, {});
    ctrl.start();
    ASSERT_TRUE(wait_until([&]() { return ctrl.is_connected(); }));

    // Coalesce multiple rapid CC commands & exercise helper methods
    EXPECT_TRUE(ctrl.enqueue_command("CC:20", true));
    EXPECT_TRUE(ctrl.enqueue_command("CC:16", true));
    EXPECT_TRUE(ctrl.send_rfid_remote_start());

    // Waiting for a reply type that will never arrive returns nullopt cleanly on timeout
    const auto timed_out = ctrl.send_command_sync("ping", FrameType::ErrorCode, 60);
    EXPECT_FALSE(timed_out.has_value());

    // send_reset triggers State:X and automatic reconnect
    EXPECT_TRUE(ctrl.send_reset());
    ASSERT_TRUE(wait_until([&]() { return ctrl.is_connected(); }, 3000));

    ctrl.stop();
    sim.stop();
}

TEST(GreenupHandshakeFm6Test, KeepaliveTimeoutAndMidSessionBootloaderEscRecover) {
    int master_fd = -1;
    int slave_fd = -1;
    char slave_name[256]{};
    ASSERT_EQ(::openpty(&master_fd, &slave_fd, slave_name, nullptr, nullptr), 0);

    struct termios tio {};
    ASSERT_EQ(::tcgetattr(slave_fd, &tio), 0);
    ::cfmakeraw(&tio);
    ::tcsetattr(slave_fd, TCSANOW, &tio);
    ::fcntl(master_fd, F_SETFL, O_NONBLOCK);

    std::atomic<bool> stop_peer{false};
    std::atomic<bool> suppress_pong{false};
    std::atomic<bool> inject_esc{false};
    std::atomic<int> saw_ping{0};

    std::thread peer([&]() {
        std::string rx_buf;
        std::string raw_buf;
        while (!stop_peer.load()) {
            if (inject_esc.exchange(false)) {
                const uint8_t esc = 0x1B;
                (void)::write(master_fd, &esc, 1);
            }
            char buf[256];
            const ssize_t n = ::read(master_fd, buf, sizeof(buf));
            if (n > 0) {
                for (ssize_t i = 0; i < n; ++i) {
                    const char ch = buf[i];
                    raw_buf.push_back(ch);
                    if (raw_buf.size() >= 7 && static_cast<uint8_t>(raw_buf[raw_buf.size() - 7]) == 27 &&
                        static_cast<uint8_t>(raw_buf[raw_buf.size() - 1]) == 4) {
                        const char* ack = "boot_exit\r\n";
                        (void)::write(master_fd, ack, std::strlen(ack));
                        raw_buf.clear();
                        rx_buf.clear();
                        continue;
                    }
                    if (ch == '\r' || ch == '\n') {
                        if (!rx_buf.empty()) {
                            auto reply = [&](const std::string& s) {
                                const std::string f = s + "\r\n";
                                (void)::write(master_fd, f.data(), f.size());
                            };
                            if (rx_buf == "RaspberryPiModeOK")
                                reply("Side:49");
                            else if (rx_buf == "SoftwareVersion?")
                                reply("SoftwareVersion:V01.19.02");
                            else if (rx_buf == "HardwareVersion?")
                                reply("HardwareVersion:V02.01.00");
                            else if (rx_buf == "Reference?")
                                reply("Reference:058001");
                            else if (rx_buf == "SerialNumber?")
                                reply("SerialNumber:SN0001");
                            else if (rx_buf == "FM?")
                                reply("FM:6");
                            else if (rx_buf == "BT?")
                                reply("BT:0");
                            else if (rx_buf == "CCEl?")
                                reply("CCEl:32");
                            else if (rx_buf == "ModbusEMA?")
                                reply("ModbusEMA:0");
                            else if (rx_buf == "ModbusDLMA?")
                                reply("ModbusDLMA:0");
                            else if (rx_buf == "RFIDE?")
                                reply("RFIDE:1");
                            else if (rx_buf == "RFIDUM?")
                                reply("RFIDUM:1");
                            else if (rx_buf == "T2COK")
                                reply("T2C:1");
                            else if (rx_buf == "2PCNOK")
                                reply("2PC:0");
                            else if (rx_buf == "E?")
                                reply("E:0000");
                            else if (rx_buf == "State?")
                                reply("State:A");
                            else if (rx_buf == "PP?")
                                reply("PP:0");
                            else if (rx_buf == "CP?")
                                reply("CP:12");
                            else if (rx_buf == "DOM?")
                                reply("DOM:0");
                            else if (rx_buf == "ping") {
                                ++saw_ping;
                                if (!suppress_pong.load()) {
                                    reply("pong");
                                }
                            }
                            rx_buf.clear();
                        }
                    } else {
                        rx_buf.push_back(ch);
                    }
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    });

    std::atomic<int> connects{0};
    std::atomic<int> disconnects{0};
    std::mutex log_mtx;
    std::vector<std::string> logs;

    auto cfg = make_fast_config(slave_name);
    cfg.keepalive_interval_ms = 60;
    cfg.max_missed_pongs = 1;
    cfg.reconnect_delay_ms = 40;

    GreenupController ctrl(cfg, {
                                    [&](const ChargerIdentity&) { ++connects; },
                                    [&](const std::string&) { ++disconnects; },
                                    nullptr,
                                    [&](LogLevel, const std::string& msg) {
                                        std::lock_guard<std::mutex> lk(log_mtx);
                                        logs.push_back(msg);
                                    },
                                });
    ctrl.start();

    ASSERT_TRUE(wait_until([&]() { return connects.load() == 1 && saw_ping.load() >= 1; }, 3000));

    // 1. Mid-session bootloader ESC (0x1B) triggers disconnect + 7-byte recovery + reconnect
    inject_esc.store(true);
    ASSERT_TRUE(wait_until([&]() { return disconnects.load() >= 1 && connects.load() >= 2; }, 3000));

    // 2. Keepalive silence triggers keepalive timeout disconnect + reconnect
    const int d_before = disconnects.load();
    suppress_pong.store(true);
    ASSERT_TRUE(wait_until([&]() { return disconnects.load() > d_before; }, 3000));
    suppress_pong.store(false);
    ASSERT_TRUE(wait_until([&]() { return ctrl.is_connected() && connects.load() >= 3; }, 3000));

    ctrl.stop();
    stop_peer.store(true);
    peer.join();
    ::close(master_fd);
    ::close(slave_fd);

    std::lock_guard<std::mutex> lk(log_mtx);
    EXPECT_TRUE(std::any_of(logs.begin(), logs.end(), [](const std::string& m) {
        return m.find("Bootloader ESC (0x1B) received mid-session") != std::string::npos;
    }));
    EXPECT_TRUE(std::any_of(logs.begin(), logs.end(), [](const std::string& m) {
        return m.find("ATmega keepalive timeout") != std::string::npos;
    }));
}

TEST(GreenupHandshakeFm6Test, ProvisionsOcppFrontButtonAndOptionalRs485WithZeroUnnecessaryEepromWrites) {
    // 1. Defaults: OCPPPACNOK sent, ModbusB?/ModbusP? skipped, zero EEPROM writes
    {
        greenup::sim::BoardConfig sim_cfg{};
        sim_cfg.initial_fm = 6;
        sim_cfg.modbus_baud_index = 4; // 19200
        sim_cfg.modbus_parity = 1;     // even

        SimBoardFixture sim(sim_cfg);
        ASSERT_TRUE(sim.start());

        std::atomic<bool> connected{false};
        ChargerIdentity captured_id{};
        auto cfg = make_fast_config(sim.port_path());
        GreenupController ctrl(cfg, {
                                        [&](const ChargerIdentity& id) {
                                            captured_id = id;
                                            connected.store(true);
                                        },
                                        nullptr,
                                        nullptr,
                                        nullptr,
                                    });
        ctrl.start();
        ASSERT_TRUE(wait_until([&]() { return connected.load(); }));
        ctrl.stop();

        const auto snap = sim.snapshot();
        EXPECT_FALSE(captured_id.ocpp_front_button_enabled);
        EXPECT_FALSE(snap.ocpp_pac);
        EXPECT_EQ(captured_id.modbus_baud_index, -1);
        EXPECT_EQ(captured_id.modbus_parity, -1);
        EXPECT_EQ(snap.eeprom_writes, 0);
        EXPECT_NE(std::find(snap.rx_commands.begin(), snap.rx_commands.end(), "OCPPPACNOK"), snap.rx_commands.end());
        EXPECT_EQ(std::find(snap.rx_commands.begin(), snap.rx_commands.end(), "ModbusB?"), snap.rx_commands.end());
        EXPECT_EQ(std::find(snap.rx_commands.begin(), snap.rx_commands.end(), "ModbusP?"), snap.rx_commands.end());
    }

    // 2. Explicit opt-in: OCPPPACOK + matching RS485 params -> zero EEPROM writes
    {
        greenup::sim::BoardConfig sim_cfg{};
        sim_cfg.initial_fm = 6;
        sim_cfg.modbus_baud_index = 4; // 19200
        sim_cfg.modbus_parity = 1;     // even

        SimBoardFixture sim(sim_cfg);
        ASSERT_TRUE(sim.start());

        std::atomic<bool> connected{false};
        ChargerIdentity captured_id{};
        auto cfg = make_fast_config(sim.port_path());
        cfg.enable_front_button_ocpp = true;
        cfg.modbus_baud_rate = ModbusBaudRate::Baud19200;
        cfg.modbus_parity = ModbusParity::Even;
        GreenupController ctrl(cfg, {
                                        [&](const ChargerIdentity& id) {
                                            captured_id = id;
                                            connected.store(true);
                                        },
                                        nullptr,
                                        nullptr,
                                        nullptr,
                                    });
        ctrl.start();
        ASSERT_TRUE(wait_until([&]() { return connected.load(); }));
        ctrl.stop();

        const auto snap = sim.snapshot();
        EXPECT_TRUE(captured_id.ocpp_front_button_enabled);
        EXPECT_TRUE(snap.ocpp_pac);
        EXPECT_EQ(captured_id.modbus_baud_index, 4);
        EXPECT_EQ(captured_id.modbus_parity, 1);
        EXPECT_EQ(snap.eeprom_writes, 0);
    }

    // 3. Explicit differing RS485 params -> provisions ModbusB and ModbusP once
    {
        greenup::sim::BoardConfig sim_cfg{};
        sim_cfg.initial_fm = 6;
        sim_cfg.modbus_baud_index = 4; // 19200 -> change to 9600 (3)
        sim_cfg.modbus_parity = 1;     // even  -> change to none (0)

        SimBoardFixture sim(sim_cfg);
        ASSERT_TRUE(sim.start());

        std::atomic<bool> connected{false};
        ChargerIdentity captured_id{};
        auto cfg = make_fast_config(sim.port_path());
        cfg.modbus_baud_rate = ModbusBaudRate::Baud9600;
        cfg.modbus_parity = ModbusParity::None;
        GreenupController ctrl(cfg, {
                                        [&](const ChargerIdentity& id) {
                                            captured_id = id;
                                            connected.store(true);
                                        },
                                        nullptr,
                                        nullptr,
                                        nullptr,
                                    });
        ctrl.start();
        ASSERT_TRUE(wait_until([&]() { return connected.load(); }));
        ctrl.stop();

        const auto snap = sim.snapshot();
        EXPECT_EQ(captured_id.modbus_baud_index, 3);
        EXPECT_EQ(captured_id.modbus_parity, 0);
        EXPECT_EQ(snap.modbus_baud_index, 3);
        EXPECT_EQ(snap.modbus_parity, 0);
        EXPECT_EQ(snap.eeprom_writes, 2);
        EXPECT_NE(std::find(snap.rx_commands.begin(), snap.rx_commands.end(), "ModbusB:3"), snap.rx_commands.end());
        EXPECT_NE(std::find(snap.rx_commands.begin(), snap.rx_commands.end(), "ModbusP:0"), snap.rx_commands.end());
    }
}

TEST(GreenupHandshakeFm6Test, SmartChargingStepDownRampStaysBelowOvercurrentMargin) {
    greenup::sim::BoardConfig sim_cfg{};
    sim_cfg.initial_fm = 6;
    sim_cfg.ccs = 32;
    sim_cfg.ccel = 32;

    SimBoardFixture sim(sim_cfg);
    ASSERT_TRUE(sim.start());

    auto cfg = make_fast_config(sim.port_path());
    cfg.smart_charging_ramp_step_ms = 25;

    GreenupController ctrl(cfg, {});
    ctrl.start();
    ASSERT_TRUE(wait_until([&]() { return ctrl.is_connected(); }));

    // Enter active T2S charging (State:E) at 32 A
    sim.engine().plug_t2s(32);
    ASSERT_TRUE(ctrl.send_rfid_remote_start());
    ASSERT_TRUE(wait_until([&]() { return sim.snapshot().state == ChargerState::B; }));
    ASSERT_TRUE(ctrl.set_current_limit(32));
    ASSERT_TRUE(ctrl.set_charge_authorization(true));
    sim.engine().ev_request_charge();
    ASSERT_TRUE(wait_until([&]() { return sim.snapshot().state == ChargerState::E && sim.snapshot().cc == 32; }));

    const size_t cmds_before = sim.snapshot().rx_commands.size();

    // Abrupt Smart Charging drop: 32 A -> 8 A while charging -> must ramp down in safe steps (prev <= 1.2 * next)
    ASSERT_TRUE(ctrl.set_current_limit(8));
    ASSERT_TRUE(wait_until([&]() { return sim.snapshot().cc == 8; }, 2000));

    const auto cmds = sim.snapshot().rx_commands;
    std::vector<int> cc_steps;
    for (size_t i = cmds_before; i < cmds.size(); ++i) {
        if (cmds[i].rfind("CC:", 0) == 0) {
            cc_steps.push_back(std::atoi(cmds[i].c_str() + 3));
        }
    }
    ASSERT_GE(cc_steps.size(), 5U);
    EXPECT_EQ(cc_steps.back(), 8);
    int prev = 32;
    for (int step : cc_steps) {
        EXPECT_LT(step, prev);
        EXPECT_LE(static_cast<double>(prev), static_cast<double>(step) * 1.20 + 1e-6)
            << "Step-down jump " << prev << " -> " << step << " exceeds 1.2x overcurrent margin";
        prev = step;
    }

    // Ramp UP (8 A -> 32 A) must apply immediately in a single CC:32 command
    const size_t cmds_before_up = sim.snapshot().rx_commands.size();
    ASSERT_TRUE(ctrl.set_current_limit(32));
    ASSERT_TRUE(wait_until([&]() { return sim.snapshot().cc == 32; }, 1000));
    const auto cmds_after_up = sim.snapshot().rx_commands;
    int up_count = 0;
    for (size_t i = cmds_before_up; i < cmds_after_up.size(); ++i) {
        if (cmds_after_up[i].rfind("CC:", 0) == 0) {
            ++up_count;
            EXPECT_EQ(cmds_after_up[i], "CC:32");
        }
    }
    EXPECT_EQ(up_count, 1);

    ctrl.stop();
    sim.stop();
}

TEST(GreenupHandshakeFm6Test, StateRAutoResetRecoversLatchedOvercurrentAndSkipsAutoClearAndStateS) {
    greenup::sim::BoardConfig sim_cfg{};
    sim_cfg.initial_fm = 6;

    SimBoardFixture sim(sim_cfg);
    ASSERT_TRUE(sim.start());

    std::atomic<int> connect_count{0};
    ControllerCallbacks cbs{};
    cbs.on_connected = [&](const ChargerIdentity&) { ++connect_count; };

    auto cfg = make_fast_config(sim.port_path());
    cfg.state_r_auto_reset_delay_ms = 80;
    cfg.state_r_max_auto_resets = 2;

    GreenupController ctrl(cfg, cbs);
    ctrl.start();
    ASSERT_TRUE(wait_until([&]() { return connect_count.load() == 1; }));

    // 1. E:0009 (diode fault in State:R while plugged) auto-clears on cable unplug -> must NOT trigger Reset
    sim.engine().plug_t2s(32);
    sim.engine().inject_fault(9, ChargerState::R);
    std::this_thread::sleep_for(std::chrono::milliseconds(160));
    EXPECT_EQ(connect_count.load(), 1);
    EXPECT_EQ(sim.snapshot().state, ChargerState::R);
    sim.engine().unplug_t2s();
    ASSERT_TRUE(wait_until([&]() { return sim.snapshot().state == ChargerState::A; }));

    // 2. E:0015 (6mA RCD fault in State:S) is critical -> must NEVER trigger Reset
    sim.engine().inject_fault(15, ChargerState::S);
    std::this_thread::sleep_for(std::chrono::milliseconds(160));
    EXPECT_EQ(connect_count.load(), 1);
    EXPECT_EQ(sim.snapshot().state, ChargerState::S);
    sim.engine().clear_fault();
    ASSERT_TRUE(wait_until([&]() { return sim.snapshot().state == ChargerState::A; }));

    // 3. E:0010 (overcurrent in State:R) latches in FM:6 -> must trigger Reset up to state_r_max_auto_resets (2)
    //    and then stop auto-resetting even though each reboot returns through idle State:A + E:0000.
    sim.engine().inject_fault(10, ChargerState::R);
    ASSERT_TRUE(
        wait_until([&]() { return connect_count.load() == 2 && sim.snapshot().state == ChargerState::A; }, 3000));
    EXPECT_EQ(sim.snapshot().error_code, 0);

    // Second consecutive fault without a sustained healthy charging session -> attempt 2/2
    sim.engine().inject_fault(10, ChargerState::R);
    ASSERT_TRUE(
        wait_until([&]() { return connect_count.load() == 3 && sim.snapshot().state == ChargerState::A; }, 3000));
    EXPECT_EQ(sim.snapshot().error_code, 0);

    // Third consecutive fault -> cap reached (2/2), MUST stay latched in State:R without sending another Reset
    sim.engine().inject_fault(10, ChargerState::R);
    std::this_thread::sleep_for(std::chrono::milliseconds(220));
    EXPECT_EQ(connect_count.load(), 3);
    EXPECT_EQ(sim.snapshot().state, ChargerState::R);
    EXPECT_EQ(sim.snapshot().error_code, 10);

    const auto cmds = sim.snapshot().rx_commands;
    EXPECT_EQ(std::count(cmds.begin(), cmds.end(), "Reset"), 2);

    ctrl.stop();
    sim.stop();
}

TEST(GreenupHandshakeFm6Test, HotBootActiveChargeStillRampsFirstSmartChargingStepDown) {
    greenup::sim::BoardConfig sim_cfg{};
    sim_cfg.initial_fm = 6;
    sim_cfg.ccs = 32;
    sim_cfg.ccel = 32;

    SimBoardFixture sim(sim_cfg);
    ASSERT_TRUE(sim.start());

    // Bring board into an active State:E charging session at 32 A before GreenupController connects (hot-boot)
    sim.engine().process_command("RaspberryPiModeOK");
    sim.engine().process_command("RFIDEOK");
    sim.engine().process_command("RFIDUMOK");
    sim.engine().process_command("T2COK");
    sim.engine().plug_t2s(32);
    sim.engine().process_command("RFIDIdLP:REMOTE");
    sim.engine().process_command("RFIDA:1");
    sim.engine().process_command("RFIDId:REMOTE");
    sim.engine().process_command("CC:32");
    sim.engine().process_command("CAUOK");
    sim.engine().ev_request_charge();
    ASSERT_TRUE(wait_until([&]() { return sim.snapshot().state == ChargerState::E && sim.snapshot().cc == 32; }));

    auto cfg = make_fast_config(sim.port_path());
    cfg.smart_charging_ramp_step_ms = 25;

    GreenupController ctrl(cfg, {});
    ctrl.start();
    ASSERT_TRUE(wait_until([&]() { return ctrl.is_connected(); }));

    const size_t cmds_before = sim.snapshot().rx_commands.size();
    ASSERT_TRUE(ctrl.set_current_limit(8));
    ASSERT_TRUE(wait_until([&]() { return sim.snapshot().cc == 8; }, 2000));

    const auto cmds = sim.snapshot().rx_commands;
    std::vector<int> cc_steps;
    for (size_t i = cmds_before; i < cmds.size(); ++i) {
        if (cmds[i].rfind("CC:", 0) == 0) {
            cc_steps.push_back(std::atoi(cmds[i].c_str() + 3));
        }
    }
    ASSERT_GE(cc_steps.size(), 5U);
    EXPECT_EQ(cc_steps.back(), 8);
    int prev = 32;
    for (int step : cc_steps) {
        EXPECT_LT(step, prev);
        EXPECT_LE(static_cast<double>(prev), static_cast<double>(step) * 1.20 + 1e-6);
        prev = step;
    }

    ctrl.stop();
    sim.stop();
}

TEST(GreenupHandshakeFm6Test, UnlocksCcelToHardwareRatingWithoutEepromPingPong) {
    // 20 A board (CCS=20) with legacy CCEl=16: unlocks to CCEl:20 (NOT CCEl:32), then re-handshake writes 0 bytes.
    greenup::sim::BoardConfig sim_cfg{};
    sim_cfg.reference = "058000";
    sim_cfg.initial_fm = 6;
    sim_cfg.ccs = 20;
    sim_cfg.ccel = 16;

    SimBoardFixture sim(sim_cfg);
    ASSERT_TRUE(sim.start());

    std::atomic<int> connects{0};
    auto cfg = make_fast_config(sim.port_path());
    GreenupController ctrl(cfg, {
                                    [&](const ChargerIdentity&) { ++connects; },
                                    nullptr,
                                    nullptr,
                                    nullptr,
                                });
    ctrl.start();
    ASSERT_TRUE(wait_until([&]() { return connects.load() == 1; }));

    auto snap1 = sim.snapshot();
    EXPECT_EQ(snap1.ccel, 20);
    EXPECT_EQ(snap1.eeprom_writes, 1);
    EXPECT_NE(std::find(snap1.rx_commands.begin(), snap1.rx_commands.end(), "CCEl:20"), snap1.rx_commands.end());
    EXPECT_EQ(std::find(snap1.rx_commands.begin(), snap1.rx_commands.end(), "CCEl:32"), snap1.rx_commands.end());

    // Reboot board and let driver re-handshake: CCEl already equals CCS (20), so zero extra EEPROM writes occur.
    const int writes_before_reboot = snap1.eeprom_writes;
    sim.engine().reboot();
    ASSERT_TRUE(wait_until([&]() { return connects.load() >= 2; }, 3000));

    auto snap2 = sim.snapshot();
    EXPECT_EQ(snap2.ccel, 20);
    EXPECT_EQ(snap2.eeprom_writes, writes_before_reboot);

    ctrl.stop();
    sim.stop();
}

TEST(GreenupHandshakeFm6Test, WaitsForDelayedRfidaf2AfterRfida0BeforeSendingNextCommand) {
    greenup::sim::BoardConfig sim_cfg{};
    sim_cfg.initial_fm = 6;
    sim_cfg.rfid_reject_delay_ms = 220;

    SimBoardFixture sim(sim_cfg);
    ASSERT_TRUE(sim.start());

    std::atomic<bool> saw_rfidaf2{false};
    std::atomic<bool> sent_next_lp_before_rfidaf2{false};
    std::atomic<int> bad_lp_count{0};
    ControllerCallbacks cbs{};
    cbs.on_frame = [&](const ParsedFrame& f) {
        if (f.type == FrameType::RfidAuthFeedback && f.int_value == 2) {
            saw_rfidaf2.store(true);
        } else if (f.type == FrameType::RfidIdLpEcho && f.text_value == "A00D0001") {
            if (!saw_rfidaf2.load()) {
                sent_next_lp_before_rfidaf2.store(true);
            }
        } else if (f.type == FrameType::RfidIdLpEcho && f.text_value == "BAD00001") {
            bad_lp_count.fetch_add(1);
        }
    };

    auto cfg = make_fast_config(sim.port_path());
    GreenupController ctrl(cfg, cbs);
    ctrl.start();
    ASSERT_TRUE(wait_until([&]() { return ctrl.is_connected(); }));

    sim.engine().plug_t2s(32);
    const auto t0 = std::chrono::steady_clock::now();
    ASSERT_TRUE(ctrl.send_rfid_processing("BAD00001"));
    ASSERT_TRUE(ctrl.send_rfid_rejected("BAD00001"));
    ASSERT_TRUE(ctrl.send_rfid_processing("A00D0001"));
    ASSERT_TRUE(ctrl.send_rfid_accepted("A00D0001"));

    ASSERT_TRUE(wait_until([&]() { return sim.snapshot().state == ChargerState::B; }, 3000));
    const auto elapsed_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();

    EXPECT_TRUE(saw_rfidaf2.load());
    EXPECT_FALSE(sent_next_lp_before_rfidaf2.load());
    EXPECT_EQ(bad_lp_count.load(), 2);
    EXPECT_GE(elapsed_ms, 180);

    ctrl.stop();
    sim.stop();
}

TEST(GreenupHandshakeFm6Test, DualPointConcurrentDiscoveryIsolatesPortsViaFlock) {
    const auto tmp_dir =
        std::filesystem::temp_directory_path() /
        ("greenup_flock_dual_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(tmp_dir);
    const std::string port0 = (tmp_dir / "ttyUSB0").string();
    const std::string port1 = (tmp_dir / "ttyUSB1").string();

    greenup::sim::BoardConfig cfg_left{};
    cfg_left.reference = "058049";
    cfg_left.serial_number = "FLOCK_L";
    cfg_left.side = 48; // Left on ttyUSB0 (truly swapped relative to default Right=0/Left=1)
    cfg_left.initial_fm = 6;

    greenup::sim::BoardConfig cfg_right{};
    cfg_right.reference = "058049";
    cfg_right.serial_number = "FLOCK_R";
    cfg_right.side = 49; // Right on ttyUSB1 (truly swapped relative to default Right=0/Left=1)
    cfg_right.initial_fm = 6;

    greenup::sim::BoardWorker worker_l(cfg_left, port0);
    greenup::sim::BoardWorker worker_r(cfg_right, port1);
    ASSERT_TRUE(worker_l.start());
    ASSERT_TRUE(worker_r.start());

    std::atomic<bool> right_ok{false};
    std::atomic<bool> left_ok{false};
    ChargerIdentity id_r{};
    ChargerIdentity id_l{};

    auto cfg_r_ctrl = make_fast_config("auto:" + tmp_dir.string());
    cfg_r_ctrl.target_side = TargetSideFilter::Right;
    auto cfg_l_ctrl = make_fast_config("auto:" + tmp_dir.string());
    cfg_l_ctrl.target_side = TargetSideFilter::Left;

    GreenupController ctrl_r(cfg_r_ctrl, {
                                             [&](const ChargerIdentity& id) {
                                                 id_r = id;
                                                 right_ok.store(true);
                                             },
                                             nullptr,
                                             nullptr,
                                             nullptr,
                                         });
    GreenupController ctrl_l(cfg_l_ctrl, {
                                             [&](const ChargerIdentity& id) {
                                                 id_l = id;
                                                 left_ok.store(true);
                                             },
                                             nullptr,
                                             nullptr,
                                             nullptr,
                                         });
    ctrl_r.start();
    ctrl_l.start();

    ASSERT_TRUE(wait_until([&]() { return right_ok.load() && left_ok.load(); }, 5000));
    EXPECT_EQ(id_r.side, ChargerSide::Right);
    EXPECT_EQ(id_r.serial_number, "FLOCK_R");
    EXPECT_EQ(id_r.device_path, port1);
    EXPECT_EQ(id_l.side, ChargerSide::Left);
    EXPECT_EQ(id_l.serial_number, "FLOCK_L");
    EXPECT_EQ(id_l.device_path, port0);

    ctrl_r.stop();
    ctrl_l.stop();
    worker_l.stop();
    worker_r.stop();
    std::filesystem::remove_all(tmp_dir);
}

} // namespace
} // namespace greenup::test
