// SPDX-License-Identifier: Apache-2.0

#include "BoardWorker.hpp"
#include "Fm6BoardEngine.hpp"
#include "GreenupProtocol.hpp"
#include "RfidUsbEmulator.hpp"
#include "SimControlServer.hpp"

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace {

std::atomic<bool> g_stop{false};

void signal_handler(int) {
    g_stop.store(true);
}

void print_usage(const char* argv0) {
    std::cout << "Usage: " << argv0 << " [options]\n"
              << "\n"
              << "Options:\n"
              << "  --model <ref>            Legrand product reference (default: 058001)\n"
              << "  --dual                   Spawn two boards (Side:49 Right + Side:48 Left)\n"
              << "  --swap-sides             With --dual, bind Side:48 to port1 and Side:49 to port2\n"
              << "  --port1 <path>           PTY symlink path for board 1 (default: /tmp/greenup-sim/ttyUSB0)\n"
              << "  --port2 <path>           PTY symlink path for board 2 in --dual mode (default: "
                 "/tmp/greenup-sim/ttyUSB1)\n"
              << "  --rfid-port <path>       PTY symlink path for virtual V02 RFID reader (default: "
                 "/tmp/greenup-sim/ttyACM0)\n"
              << "  --no-rfid                Disable virtual USB RFID reader\n"
              << "  --fm <1..6>              Initial EEPROM functioning mode (default: 6)\n"
              << "  --bt                     Initial BT=1 in EEPROM (default: 0)\n"
              << "  --ccel <A>               Initial EEPROM CCEl current limit (default: model rated current)\n"
              << "  --ccs <A>                Simulated DIP switch CCS max current 16/20/25/32 (default: model rated "
                 "current)\n"
              << "  --mid                    Enable external RS485 MID meter telemetry (ModbusEMA=1)\n"
              << "  --dlm                    Enable grid DLM telemetry (ModbusDLMA=1, implies --mid)\n"
              << "  --dom                    Enable 2P+T domestic socket (default: auto from --model)\n"
              << "  --no-dom                 Disable 2P+T domestic socket\n"
              << "  --bootloader             Start ATmega2560 in bootloader mode (needs 7-byte exit sequence)\n"
              << "  --fast-timings           Use 50 ms State:W ramp and 1500 ms OCPPPCTO (default)\n"
              << "  --real-timings           Use 6100 ms State:W ramp and 30000 ms OCPPPCTO\n"
              << "  --control-socket <path>  Unix socket path for JSON-line control API (default: "
                 "/tmp/greenup-sim/control.sock)\n"
              << "  --no-control-socket      Disable Unix control socket\n"
              << "  --no-repl                Run daemonized without reading stdin\n"
              << "  -h, --help               Show this help\n";
}

void print_repl_help() {
    std::cout << "REPL commands (append ' left|right|48|49' to target a side in --dual mode):\n"
              << "  status [side]                  Print board snapshot & last frames\n"
              << "  plug [pp_amps] [side]          Plug T2S cable (PP = 13/20/32/63, default 32)\n"
              << "  charge [side]                  EV requests charge (CP -> 6V)\n"
              << "  ev-suspend [side]              EV opens S2 (CP -> 9V, State:I/B)\n"
              << "  ev-resume [side]               EV closes S2 (CP -> 6V)\n"
              << "  vent [side]                    EV requests ventilation (CP -> 3V, State:N)\n"
              << "  unplug [side]                  Unplug T2S cable (CP -> 12V, PP -> 0)\n"
              << "  dom-plug [side]                Plug domestic 2P+T load\n"
              << "  dom-unplug [side]              Unplug domestic 2P+T load\n"
              << "  badge <HEX_UID>                Swipe RFID badge on virtual /dev/ttyACM0\n"
              << "  car-limit <amps> [side]        Set EV max draw per phase\n"
              << "  stop-button [side]             Press physical stop button\n"
              << "  fault <code> [S|R] [side]      Inject fault code\n"
              << "  clear-fault [side]             Clear injected fault\n"
              << "  usb-drop [side]                Simulate USB unplug (remove PTY symlink)\n"
              << "  usb-attach [side]              Re-attach USB PTY symlink\n"
              << "  reboot [side]                  Soft-reboot ATmega2560\n"
              << "  bootloader [side]              Enter ATmega2560 bootloader\n"
              << "  help                           Show commands\n"
              << "  quit / exit                    Stop simulator\n";
}

std::shared_ptr<greenup::sim::BoardWorker>
pick_board(const std::vector<std::shared_ptr<greenup::sim::BoardWorker>>& boards, const std::string& token) {
    if (boards.empty()) {
        return nullptr;
    }
    if (token.empty()) {
        return boards[0];
    }
    int wanted_side = 0;
    if (token == "left" || token == "48") {
        wanted_side = 48;
    } else if (token == "right" || token == "49") {
        wanted_side = 49;
    } else {
        return nullptr;
    }
    for (const auto& b : boards) {
        if (b && b->engine().snapshot().side == wanted_side) {
            return b;
        }
    }
    return nullptr;
}

void print_board_status(const greenup::sim::BoardWorker& worker) {
    const auto s = worker.engine().snapshot();
    std::cout << "[Side:" << s.side << " | " << s.reference << " | " << worker.device_path()
              << (worker.is_attached() ? " (attached)" : " (detached)") << "]\n"
              << "  State=" << greenup::state_to_string(s.state) << " CP=" << s.cp_voltage << "V"
              << " PP=" << s.pp_ampacity << "A" << " Lock=" << (s.cable_locked ? "1" : "0")
              << " T2S_K=" << (s.t2s_contactor_closed ? "1" : "0") << " DOM_K=" << (s.dom_contactor_closed ? "1" : "0")
              << " Boot=" << (s.in_bootloader ? "1" : "0") << "\n"
              << "  FM=" << s.fm << " (EEPROM=" << s.fm_eeprom << ")" << " BT=" << (s.bt_enabled ? "1" : "0")
              << " T2C=" << (s.t2c_enabled ? "1" : "0") << " DOM=" << (s.dom_enabled ? "1" : "0")
              << " RFIDA=" << s.rfida << " EMA=" << (s.modbus_ema ? "1" : "0")
              << " DLMA=" << (s.modbus_dlma ? "1" : "0") << "\n"
              << "  CCS=" << s.ccs << "A" << " CCEl=" << s.ccel << "A" << " CCCO=" << s.ccco << "A" << " CC=" << s.cc
              << "A" << " Error=" << s.error_code << " EEPROM_Writes=" << s.eeprom_writes << "\n"
              << std::fixed << std::setprecision(2) << "  CCI=(" << s.cci[0] << ", " << s.cci[1] << ", " << s.cci[2]
              << ") A" << " Energy=" << s.energy_wh << " Wh\n";
}

} // namespace

int main(int argc, char** argv) {
    greenup::sim::BoardConfig base_cfg;
    bool dual = false;
    bool swap_sides = false;
    std::string port1 = "/tmp/greenup-sim/ttyUSB0";
    std::string port2 = "/tmp/greenup-sim/ttyUSB1";
    std::string rfid_port = "/tmp/greenup-sim/ttyACM0";
    bool enable_rfid = true;
    std::string control_socket = "/tmp/greenup-sim/control.sock";
    bool no_repl = false;

    bool has_ccs_override = false;
    bool has_ccel_override = false;
    bool has_dom_override = false;

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        auto need_val = [&](const char* flag) -> std::string {
            if (i + 1 >= argc) {
                std::cerr << "Missing value for " << flag << "\n";
                std::exit(2);
            }
            return argv[++i];
        };

        if (arg == "--model") {
            base_cfg.reference = need_val("--model");
        } else if (arg == "--dual") {
            dual = true;
        } else if (arg == "--swap-sides") {
            swap_sides = true;
        } else if (arg == "--port1") {
            port1 = need_val("--port1");
        } else if (arg == "--port2") {
            port2 = need_val("--port2");
        } else if (arg == "--rfid-port") {
            rfid_port = need_val("--rfid-port");
        } else if (arg == "--no-rfid") {
            enable_rfid = false;
        } else if (arg == "--fm") {
            base_cfg.initial_fm = std::atoi(need_val("--fm").c_str());
        } else if (arg == "--bt") {
            base_cfg.bt_enabled = true;
        } else if (arg == "--ccel") {
            base_cfg.ccel = std::atoi(need_val("--ccel").c_str());
            has_ccel_override = true;
        } else if (arg == "--ccs") {
            base_cfg.ccs = std::atoi(need_val("--ccs").c_str());
            has_ccs_override = true;
        } else if (arg == "--mid") {
            base_cfg.modbus_ema = true;
        } else if (arg == "--dlm") {
            base_cfg.modbus_ema = true;
            base_cfg.modbus_dlma = true;
        } else if (arg == "--dom") {
            base_cfg.dom_enabled = true;
            has_dom_override = true;
        } else if (arg == "--no-dom") {
            base_cfg.dom_enabled = false;
            has_dom_override = true;
        } else if (arg == "--bootloader") {
            base_cfg.start_in_bootloader = true;
        } else if (arg == "--fast-timings") {
            base_cfg.ramp_w_ms = 50;
            base_cfg.ocppcto_ms = 1500;
        } else if (arg == "--real-timings") {
            base_cfg.ramp_w_ms = 6100;
            base_cfg.ocppcto_ms = 30000;
        } else if (arg == "--control-socket") {
            control_socket = need_val("--control-socket");
        } else if (arg == "--no-control-socket") {
            control_socket.clear();
        } else if (arg == "--no-repl") {
            no_repl = true;
        } else if (arg == "-h" || arg == "--help") {
            print_usage(argv[0]);
            return 0;
        } else {
            std::cerr << "Unknown option: " << arg << "\n";
            print_usage(argv[0]);
            return 2;
        }
    }

    const auto topo = greenup::decode_product_reference(base_cfg.reference);
    if (topo.valid) {
        if (!has_ccs_override) {
            base_cfg.ccs = topo.max_rated_A;
        }
        if (!has_ccel_override) {
            base_cfg.ccel = topo.max_rated_A;
        }
        if (!has_dom_override) {
            base_cfg.dom_enabled = topo.has_domestic_socket;
        }
        if (topo.is_dual_point && !dual) {
            dual = true;
        }
    }

    std::signal(SIGINT, signal_handler);
    std::signal(SIGTERM, signal_handler);

    std::vector<std::shared_ptr<greenup::sim::BoardWorker>> boards;
    if (dual) {
        auto cfg1 = base_cfg;
        cfg1.side = swap_sides ? 48 : 49;
        auto cfg2 = base_cfg;
        cfg2.side = swap_sides ? 49 : 48;
        boards.push_back(std::make_shared<greenup::sim::BoardWorker>(cfg1, port1));
        boards.push_back(std::make_shared<greenup::sim::BoardWorker>(cfg2, port2));
    } else {
        boards.push_back(std::make_shared<greenup::sim::BoardWorker>(base_cfg, port1));
    }

    for (const auto& b : boards) {
        if (!b->start()) {
            std::cerr << "Failed to start board PTY at " << b->device_path() << "\n";
            return 1;
        }
        std::cout << "[sim] Board Side:" << b->engine().snapshot().side << " (" << b->engine().snapshot().reference
                  << ")" << " ready at " << b->device_path() << "\n";
    }

    std::shared_ptr<greenup::sim::RfidUsbEmulator> rfid;
    if (enable_rfid) {
        rfid = std::make_shared<greenup::sim::RfidUsbEmulator>(rfid_port);
        if (!rfid->start()) {
            std::cerr << "Failed to start virtual RFID PTY at " << rfid_port << "\n";
            return 1;
        }
        std::cout << "[sim] Virtual V02 RFID reader ready at " << rfid->device_path() << "\n";
    }

    greenup::sim::SimControlServer ctl(control_socket, boards, rfid);
    if (!control_socket.empty()) {
        if (!ctl.start()) {
            std::cerr << "Failed to start Unix control socket at " << control_socket << "\n";
            return 1;
        }
        std::cout << "[sim] Control socket ready at " << control_socket << "\n";
    }

    if (no_repl) {
        while (!g_stop.load()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
    } else {
        print_repl_help();
        std::string line;
        while (!g_stop.load() && std::cout << "sim> " && std::getline(std::cin, line)) {
            std::istringstream iss(line);
            std::string cmd;
            if (!(iss >> cmd)) {
                continue;
            }
            if (cmd == "quit" || cmd == "exit") {
                break;
            }
            if (cmd == "help") {
                print_repl_help();
                continue;
            }
            if (cmd == "badge") {
                std::string uid;
                if (!(iss >> uid)) {
                    std::cout << "Usage: badge <HEX_UID>\n";
                    continue;
                }
                if (!rfid || !rfid->swipe_badge(uid)) {
                    std::cout << "RFID reader unavailable\n";
                } else {
                    std::cout << "Swiped badge " << uid << "\n";
                }
                continue;
            }

            std::vector<std::string> args;
            std::string tok;
            while (iss >> tok) {
                args.push_back(tok);
            }

            std::shared_ptr<greenup::sim::BoardWorker> target = boards[0];
            if (!args.empty()) {
                if (auto side_match = pick_board(boards, args.back())) {
                    target = side_match;
                    args.pop_back();
                }
            }
            if (!target) {
                std::cout << "Unknown board target\n";
                continue;
            }

            if (cmd == "status") {
                for (const auto& b : boards) {
                    print_board_status(*b);
                }
            } else if (cmd == "plug") {
                const int pp = args.empty() ? 32 : std::atoi(args[0].c_str());
                target->engine().plug_t2s(pp);
            } else if (cmd == "charge" || cmd == "ev-resume") {
                target->engine().ev_request_charge();
            } else if (cmd == "ev-suspend") {
                target->engine().ev_suspend_charge();
            } else if (cmd == "vent") {
                target->engine().ev_request_ventilation();
            } else if (cmd == "unplug") {
                target->engine().unplug_t2s();
            } else if (cmd == "dom-plug") {
                target->engine().plug_dom();
            } else if (cmd == "dom-unplug") {
                target->engine().unplug_dom();
            } else if (cmd == "car-limit") {
                const double amps = args.empty() ? 32.0 : std::atof(args[0].c_str());
                target->engine().set_car_limit_a(amps);
            } else if (cmd == "stop-button") {
                target->engine().press_stop_button();
            } else if (cmd == "fault") {
                const int code = args.empty() ? 10 : std::atoi(args[0].c_str());
                std::optional<greenup::ChargerState> st_opt;
                if (args.size() >= 2 && !args[1].empty()) {
                    const auto parsed = greenup::char_to_state(args[1][0]);
                    if (parsed != greenup::ChargerState::Unknown) {
                        st_opt = parsed;
                    }
                }
                target->engine().inject_fault(code, st_opt);
            } else if (cmd == "clear-fault") {
                target->engine().clear_fault();
            } else if (cmd == "usb-drop") {
                target->usb_drop();
            } else if (cmd == "usb-attach") {
                target->usb_attach();
            } else if (cmd == "reboot") {
                target->engine().reboot();
            } else if (cmd == "bootloader") {
                target->engine().enter_bootloader();
            } else {
                std::cout << "Unknown command: " << cmd << " (type 'help')\n";
            }
        }
    }

    ctl.stop();
    if (rfid) {
        rfid->stop();
    }
    for (const auto& b : boards) {
        b->stop();
    }
    return 0;
}
