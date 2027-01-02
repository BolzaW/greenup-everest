// SPDX-License-Identifier: Apache-2.0

#include "GreenupController.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace greenup {

namespace {

std::optional<int> parse_cc_command_amps(const std::string& command) {
    if (command.rfind("CC:", 0) != 0 || command.size() < 4) {
        return std::nullopt;
    }
    char* end = nullptr;
    const long val = std::strtol(command.c_str() + 3, &end, 10);
    if (end == command.c_str() + 3 || *end != '\0' || val < 0 || val > 99) {
        return std::nullopt;
    }
    return static_cast<int>(val);
}

int compute_safe_ramp_down_step(int current_a, int target_a) {
    if (target_a >= current_a) {
        return target_a;
    }
    // Keep current_a <= 1.15 * next_step (strictly below the ATmega 1.20x overcurrent trip threshold)
    int next_a = static_cast<int>(std::ceil(static_cast<double>(current_a) / 1.15));
    if (next_a >= current_a) {
        next_a = current_a - 1;
    }
    return std::max(target_a, next_a);
}

bool is_auto_clearing_state_r_error(int error_code) {
    // E:0001 (lock failure from State:A) and E:0009 (EV diode fault) auto-clear on cable unplug
    return error_code == 1 || error_code == 9;
}

} // namespace

GreenupController::GreenupController(ControllerConfig config, ControllerCallbacks callbacks) :
    config_(std::move(config)), callbacks_(std::move(callbacks)) {
}

GreenupController::~GreenupController() {
    stop();
}

void GreenupController::start() {
    if (running_.exchange(true)) {
        return;
    }
    stop_requested_.store(false);
    io_thread_ = std::thread(&GreenupController::io_loop, this);
}

void GreenupController::stop() {
    if (!running_.exchange(false)) {
        return;
    }
    stop_requested_.store(true);
    queue_cv_.notify_all();
    if (io_thread_.joinable()) {
        io_thread_.join();
    }
    transport_.close();
    fail_all_pending_commands();
    connected_.store(false);
}

ChargerIdentity GreenupController::identity() const {
    std::lock_guard<std::mutex> lock(identity_mutex_);
    return identity_;
}

bool GreenupController::enqueue_command(std::string command, bool coalesce_current) {
    if (!connected_.load() || stop_requested_.load()) {
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(queue_mutex_);
        if (coalesce_current) {
            for (auto it = tx_queue_.rbegin(); it != tx_queue_.rend(); ++it) {
                if (it->is_current_setpoint && !it->promise) {
                    it->command = std::move(command);
                    queue_cv_.notify_one();
                    return true;
                }
            }
        }
        QueuedCommand item{};
        item.command = std::move(command);
        item.is_current_setpoint = coalesce_current;
        tx_queue_.push_back(std::move(item));
    }
    queue_cv_.notify_one();
    return true;
}

std::optional<ParsedFrame> GreenupController::send_command_sync(std::string command, FrameType expected_reply,
                                                                int timeout_ms) {
    if (!connected_.load() || stop_requested_.load()) {
        return std::nullopt;
    }
    auto promise = std::make_shared<std::promise<std::optional<ParsedFrame>>>();
    auto future = promise->get_future();
    {
        std::lock_guard<std::mutex> lock(queue_mutex_);
        QueuedCommand item{};
        item.command = std::move(command);
        item.expected_reply = expected_reply;
        item.timeout_ms = (timeout_ms > 0) ? timeout_ms : config_.command_timeout_ms;
        item.promise = promise;
        tx_queue_.push_back(std::move(item));
    }
    queue_cv_.notify_one();

    const int wait_ms = ((timeout_ms > 0) ? timeout_ms : config_.command_timeout_ms) + 500;
    if (future.wait_for(std::chrono::milliseconds(wait_ms)) != std::future_status::ready) {
        return std::nullopt;
    }
    return future.get();
}

bool GreenupController::set_current_limit(int amps) {
    int min_safe = 0;
    int max_ccs = 0;
    {
        std::lock_guard<std::mutex> lock(identity_mutex_);
        min_safe = identity_.min_safe_current_A;
        max_ccs = identity_.hardware_max_current_A;
    }
    return enqueue_command(format_set_current(amps, min_safe, max_ccs), /*coalesce_current=*/true);
}

bool GreenupController::set_charge_authorization(bool authorized) {
    return enqueue_command(std::string(authorized ? cmd::kChargeAuthOk : cmd::kChargeAuthNok));
}

bool GreenupController::set_t2s_enabled(bool enabled) {
    return enqueue_command(std::string(enabled ? cmd::kT2sEnableOk : cmd::kT2sDisable));
}

bool GreenupController::set_dom_enabled(bool enabled) {
    return enqueue_command(std::string(enabled ? cmd::kDomEnableOk : cmd::kDomDisable));
}

bool GreenupController::send_rfid_processing(std::string_view uid) {
    return enqueue_command(format_rfid_id_lp(uid)) && enqueue_command(format_rfid_auth(5));
}

bool GreenupController::send_rfid_accepted(std::string_view uid) {
    return enqueue_command(format_rfid_auth(1)) && enqueue_command(format_rfid_id(uid));
}

bool GreenupController::send_rfid_rejected(std::string_view uid) {
    return enqueue_command(format_rfid_id_lp(uid)) && enqueue_command(format_rfid_auth(0));
}

bool GreenupController::send_rfid_cancel() {
    return enqueue_command(format_rfid_auth(3));
}

bool GreenupController::send_rfid_remote_start() {
    return enqueue_command(format_rfid_id_lp("REMOTE")) && enqueue_command(format_rfid_auth(1)) &&
           enqueue_command(format_rfid_id("REMOTE"));
}

bool GreenupController::send_stop_and_release_transaction() {
    return enqueue_command(std::string(cmd::kChargeAuthNok)) && enqueue_command(format_rfid_auth(3));
}

bool GreenupController::send_unlock() {
    return enqueue_command(std::string(cmd::kUnlock));
}

bool GreenupController::send_reset() {
    return enqueue_command(std::string(cmd::kReset));
}

void GreenupController::io_loop() {
    size_t connect_attempt = 0;
    while (!stop_requested_.load()) {
        ChargerIdentity new_identity{};
        if (!connect_and_handshake(new_identity, connect_attempt++)) {
            if (stop_requested_.load()) {
                break;
            }
            int retry_ms = config_.reconnect_delay_ms;
            if (config_.target_side == TargetSideFilter::Left) {
                // Break lockstep probe symmetry with the Right controller on dual-point stations
                retry_ms += std::max(50, config_.reconnect_delay_ms / 4);
            }
            sleep_interruptible(retry_ms);
            continue;
        }
        connect_attempt = 0;

        {
            std::lock_guard<std::mutex> lock(identity_mutex_);
            identity_ = new_identity;
        }
        connected_.store(true);

        log(LogLevel::Info, "Connected to Green'up ATmega2560 on " + new_identity.device_path +
                                " (SW=" + new_identity.software_version + ", Ref=" + new_identity.reference +
                                ", SN=" + new_identity.serial_number +
                                ", Side=" + std::string(side_to_string(new_identity.side)) +
                                ", CCS=" + std::to_string(new_identity.hardware_max_current_A) + "A" +
                                ", FM=" + std::to_string(new_identity.functioning_mode) +
                                ", State=" + std::string(state_to_string(new_identity.initial_state)) + ")");

        if (callbacks_.on_connected) {
            callbacks_.on_connected(new_identity);
        }

        run_connected_loop();

        const bool was_connected = connected_.exchange(false);
        transport_.close();
        fail_all_pending_commands();

        if (was_connected && !stop_requested_.load() && callbacks_.on_disconnected) {
            callbacks_.on_disconnected("Serial link lost or ATmega rebooted");
        }

        if (!stop_requested_.load()) {
            sleep_interruptible(config_.reconnect_delay_ms);
        }
    }
}

bool GreenupController::connect_and_handshake(ChargerIdentity& out_identity, size_t attempt) {
    std::vector<std::string> candidates = config_.candidate_ports_override;
    if (candidates.empty()) {
        candidates = GreenupSerialTransport::discover_serial_candidates(config_.serial_port);
    }

    if (candidates.empty()) {
        log(LogLevel::Warning, "No serial port candidates found for '" + config_.serial_port + "'");
        return false;
    }

    if (candidates.size() > 1) {
        if (config_.target_side == TargetSideFilter::Left) {
            std::reverse(candidates.begin(), candidates.end());
        }
        const size_t shift = attempt % candidates.size();
        if (shift > 0) {
            std::rotate(candidates.begin(), candidates.begin() + static_cast<std::ptrdiff_t>(shift), candidates.end());
        }
    }

    for (const auto& port : candidates) {
        if (stop_requested_.load()) {
            return false;
        }
        if (probe_and_handshake_port(port, out_identity)) {
            return true;
        }
        transport_.close();
    }

    return false;
}

bool GreenupController::enter_raspberry_pi_mode(bool& recovered_from_bootloader) {
    recovered_from_bootloader = false;

    auto try_enter = [&](bool& saw_bootloader) -> bool {
        saw_bootloader = false;
        if (!transport_.write_line(cmd::kRaspberryPiModeOk)) {
            return false;
        }

        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(config_.command_timeout_ms);
        bool got_ack = false;

        while (!stop_requested_.load()) {
            const auto now = std::chrono::steady_clock::now();
            const int remaining =
                static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
            if (remaining <= 0) {
                break;
            }

            std::string line;
            const ReadStatus st = transport_.read_line(line, std::min(remaining, 100));
            if (st == ReadStatus::BootloaderEsc) {
                saw_bootloader = true;
                return false;
            }
            if (st == ReadStatus::Disconnected || st == ReadStatus::Error) {
                return false;
            }
            if (st == ReadStatus::Timeout) {
                if (got_ack) {
                    return true;
                }
                continue;
            }

            const ParsedFrame frame = parse_frame(line);
            if (frame.type == FrameType::DipSwitch || frame.type == FrameType::Initialized ||
                frame.type == FrameType::Side || frame.type == FrameType::State) {
                got_ack = true;
            }
        }
        return got_ack;
    };

    bool saw_bootloader = false;
    if (try_enter(saw_bootloader)) {
        return true;
    }

    if (stop_requested_.load()) {
        return false;
    }

    // Bootloader recovery: triggered on 0x1B or silent port
    log(LogLevel::Warning, std::string(saw_bootloader ? "ATmega bootloader ESC (0x1B) detected on "
                                                      : "No response to RaspberryPiModeOK on ") +
                               transport_.device_path() + "; sending 7-byte bootloader exit sequence");

    if (!transport_.send_bootloader_exit()) {
        return false;
    }
    if (!sleep_interruptible(config_.bootloader_wait_ms)) {
        return false;
    }
    // Terminate any partial command line if the 7-byte bootloader exit sequence hit a running app,
    // so the following RaspberryPiModeOK starts cleanly at column 0.
    static constexpr uint8_t kCr = '\r';
    (void)transport_.write_raw(&kCr, 1);
    if (!sleep_interruptible(50)) {
        return false;
    }
    transport_.flush_input();

    bool saw_bootloader_again = false;
    if (try_enter(saw_bootloader_again)) {
        recovered_from_bootloader = true;
        log(LogLevel::Info, "ATmega exited bootloader successfully on " + transport_.device_path());
        return true;
    }

    return false;
}

std::optional<ParsedFrame> GreenupController::query_during_handshake(std::string_view command, FrameType expected_type,
                                                                     int timeout_ms, bool& disconnected_out) {
    disconnected_out = false;
    if (!transport_.write_line(command)) {
        disconnected_out = true;
        return std::nullopt;
    }

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);

    while (!stop_requested_.load()) {
        const auto now = std::chrono::steady_clock::now();
        const int remaining =
            static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
        if (remaining <= 0) {
            return std::nullopt;
        }

        std::string line;
        const ReadStatus st = transport_.read_line(line, std::min(remaining, 100));
        if (st == ReadStatus::Timeout) {
            continue;
        }
        if (st == ReadStatus::Disconnected || st == ReadStatus::Error || st == ReadStatus::BootloaderEsc) {
            disconnected_out = true;
            return std::nullopt;
        }

        ParsedFrame frame = parse_frame(line);
        if (frame.type == expected_type) {
            return frame;
        }
    }

    return std::nullopt;
}

bool GreenupController::probe_and_handshake_port(const std::string& port, ChargerIdentity& out_identity) {
    if (!transport_.open(port, config_.baud_rate)) {
        log(LogLevel::Debug, "Could not open serial port " + port);
        return false;
    }

    // Step 1: Enter Raspberry Pi supervisor mode (with 0x1B bootloader exit recovery)
    bool recovered_from_bootloader = false;
    if (!enter_raspberry_pi_mode(recovered_from_bootloader)) {
        log(LogLevel::Warning, "Failed to enter RaspberryPiModeOK on " + port);
        return false;
    }

    out_identity = ChargerIdentity{};
    out_identity.device_path = port;
    bool disc = false;
    const int tmo = config_.command_timeout_ms;

    // Step 6 (early check for dual-point port matching): Side?
    if (auto side_frame = query_during_handshake(cmd::kSideQuery, FrameType::Side, tmo, disc)) {
        out_identity.side = side_frame->side;
        if (!side_matches_filter(out_identity.side, config_.target_side)) {
            log(LogLevel::Info, "Skipping " + port + " (Side=" + std::string(side_to_string(out_identity.side)) +
                                    " does not match target_side filter)");
            return false;
        }
    } else if (disc) {
        return false;
    } else if (config_.target_side != TargetSideFilter::Auto) {
        log(LogLevel::Warning, "Side? timed out on " + port + " while target_side filter is active");
        return false;
    }

    // Step 2: SoftwareVersion?
    if (auto sw = query_during_handshake(cmd::kSoftwareVersionQuery, FrameType::SoftwareVersion, tmo, disc)) {
        out_identity.software_version = sw->text_value;
    } else if (disc) {
        return false;
    }

    // Step 3: HardwareVersion?
    if (auto hw = query_during_handshake(cmd::kHardwareVersionQuery, FrameType::HardwareVersion, tmo, disc)) {
        out_identity.hardware_version = hw->text_value;
    } else if (disc) {
        return false;
    }

    // Step 4: Reference? -> ProductTopology
    if (auto ref = query_during_handshake(cmd::kReferenceQuery, FrameType::Reference, tmo, disc)) {
        out_identity.reference = ref->text_value;
        out_identity.topology = decode_product_reference(ref->text_value);
    } else if (disc) {
        return false;
    }

    out_identity.three_phase =
        out_identity.topology.valid ? out_identity.topology.three_phase : config_.three_phase_fallback;
    const int firmware_floor = out_identity.three_phase ? 13 : 8;
    out_identity.min_safe_current_A = std::max(config_.min_current_A, firmware_floor);

    // Step 5: SerialNumber?
    if (auto sn = query_during_handshake(cmd::kSerialNumberQuery, FrameType::SerialNumber, tmo, disc)) {
        out_identity.serial_number = sn->text_value;
    } else if (disc) {
        return false;
    }

    // Step 7: CCS? (hardware DIP switch max current)
    if (auto ccs = query_during_handshake(cmd::kHardwareMaxCurrentQuery, FrameType::HardwareMaxCurrent, tmo, disc)) {
        out_identity.hardware_max_current_A = std::clamp(ccs->int_value, 16, 32);
    } else if (disc) {
        return false;
    }

    // Step 8: FM? -> enforce FM:6 ONLY if FM != 6 (must run BEFORE ModbusEMA/DLMA because FM:6 resets ModbusDLMA=0)
    if (auto fm = query_during_handshake(cmd::kFunctioningModeQuery, FrameType::FunctioningMode, tmo, disc)) {
        out_identity.functioning_mode = fm->int_value;
        if (fm->int_value != 6) {
            log(LogLevel::Info,
                "Switching ATmega from FM:" + std::to_string(fm->int_value) + " to FM:6 (OCPP fail-closed)");
            if (auto fm6 = query_during_handshake(cmd::kFunctioningModeOcpp, FrameType::FunctioningMode, tmo, disc)) {
                out_identity.functioning_mode = fm6->int_value;
            } else if (disc) {
                return false;
            }
        }
    } else if (disc) {
        return false;
    }

    // Step 9: BT? -> BTNOK ONLY if disable_bluetooth && BT == 1
    // Note: BTNOK triggers an internal EEPROM factory reset (resetting FM and CCEl to defaults), so we immediately
    // re-enforce FM:6 and handle CCEl? afterwards.
    if (auto bt = query_during_handshake(cmd::kBluetoothQuery, FrameType::BluetoothEnabled, tmo, disc)) {
        out_identity.bluetooth_enabled = bt->bool_value;
        if (config_.disable_bluetooth && bt->bool_value) {
            log(LogLevel::Info, "Disabling ATmega Bluetooth module (BTNOK) and re-enforcing FM:6");
            if (auto bt0 = query_during_handshake(cmd::kBluetoothDisable, FrameType::BluetoothEnabled, tmo, disc)) {
                out_identity.bluetooth_enabled = bt0->bool_value;
            } else if (disc) {
                return false;
            }
            if (auto fm6 = query_during_handshake(cmd::kFunctioningModeOcpp, FrameType::FunctioningMode, tmo, disc)) {
                out_identity.functioning_mode = fm6->int_value;
            } else if (disc) {
                return false;
            }
        }
    } else if (disc) {
        return false;
    }

    // Step 10: CCEl? -> unlock to the board hardware rating (CCS, clamped [8, 32]) ONLY if < target
    // (avoids EEPROM wear ping-pong on 20A models and DIP-limited boards that clamp CCEl <= CCS on reboot;
    // runs after BTNOK/FM:6).
    if (auto ccel = query_during_handshake(cmd::kEepromCurrentLimitQuery, FrameType::EepromCurrentLimit, tmo, disc)) {
        const int target_ccel_a = std::clamp(out_identity.hardware_max_current_A, 8, 32);
        if (ccel->int_value < target_ccel_a) {
            const std::string ccel_cmd = format_eeprom_current_limit(target_ccel_a);
            log(LogLevel::Info, "Unlocking legacy EEPROM current limit CCEl=" + std::to_string(ccel->int_value) +
                                    "A -> " + std::to_string(target_ccel_a) + "A");
            query_during_handshake(ccel_cmd, FrameType::EepromCurrentLimit, tmo, disc);
            if (disc) {
                return false;
            }
        }
    } else if (disc) {
        return false;
    }

    // Step 11: ModbusEMA? & ModbusDLMA? (runs AFTER FM:6 so FM:6 never resets ModbusDLMA back to 0)
    if (auto ema = query_during_handshake(cmd::kModbusEmaQuery, FrameType::ModbusExternalMeter, tmo, disc)) {
        out_identity.modbus_ema = ema->bool_value;
    } else if (disc) {
        return false;
    }
    if (auto dlma = query_during_handshake(cmd::kModbusDlmaQuery, FrameType::ModbusDlmMeter, tmo, disc)) {
        out_identity.modbus_dlma = dlma->bool_value;
    } else if (disc) {
        return false;
    }

    if (config_.modbus_meter_mode != ModbusMeterMode::Auto) {
        const bool target_ema = (config_.modbus_meter_mode == ModbusMeterMode::MidMeter ||
                                 config_.modbus_meter_mode == ModbusMeterMode::DlmMeter);
        const bool target_dlma = (config_.modbus_meter_mode == ModbusMeterMode::DlmMeter);
        if (out_identity.modbus_ema != target_ema) {
            log(LogLevel::Info, "Provisioning " + format_modbus_ema(target_ema));
            if (auto r =
                    query_during_handshake(format_modbus_ema(target_ema), FrameType::ModbusExternalMeter, tmo, disc)) {
                out_identity.modbus_ema = r->bool_value;
            } else if (disc) {
                return false;
            }
        }
        if (out_identity.modbus_dlma != target_dlma) {
            log(LogLevel::Info, "Provisioning " + format_modbus_dlma(target_dlma));
            if (auto r =
                    query_during_handshake(format_modbus_dlma(target_dlma), FrameType::ModbusDlmMeter, tmo, disc)) {
                out_identity.modbus_dlma = r->bool_value;
            } else if (disc) {
                return false;
            }
        }
    }

    // Optional RS485 serial parameters (ModbusB / ModbusP) — query & write EEPROM ONLY when explicitly configured
    if (config_.modbus_baud_rate != ModbusBaudRate::Auto) {
        const int target_baud_idx = static_cast<int>(config_.modbus_baud_rate);
        if (auto mb = query_during_handshake(cmd::kModbusBaudQuery, FrameType::ModbusBaudIndex, tmo, disc)) {
            out_identity.modbus_baud_index = mb->int_value;
            if (mb->int_value != target_baud_idx) {
                const std::string cmd_str = format_modbus_baud_index(config_.modbus_baud_rate);
                log(LogLevel::Info, "Provisioning RS485 baud rate (" + cmd_str + ")");
                if (auto r = query_during_handshake(cmd_str, FrameType::ModbusBaudIndex, tmo, disc)) {
                    out_identity.modbus_baud_index = r->int_value;
                } else if (disc) {
                    return false;
                }
            }
        } else if (disc) {
            return false;
        }
    }
    if (config_.modbus_parity != ModbusParity::Auto) {
        const int target_parity = static_cast<int>(config_.modbus_parity);
        if (auto mp = query_during_handshake(cmd::kModbusParityQuery, FrameType::ModbusParityMode, tmo, disc)) {
            out_identity.modbus_parity = mp->int_value;
            if (mp->int_value != target_parity) {
                const std::string cmd_str = format_modbus_parity(config_.modbus_parity);
                log(LogLevel::Info, "Provisioning RS485 parity (" + cmd_str + ")");
                if (auto r = query_during_handshake(cmd_str, FrameType::ModbusParityMode, tmo, disc)) {
                    out_identity.modbus_parity = r->int_value;
                } else if (disc) {
                    return false;
                }
            }
        } else if (disc) {
            return false;
        }
    }

    // Step 12: OCPPCTO:<ms>
    const std::string cto_cmd = format_ocpp_connection_timeout(config_.ocpp_connection_timeout_s);
    query_during_handshake(cto_cmd, FrameType::OcppConnectionTimeout, tmo, disc);
    if (disc) {
        return false;
    }

    // Step 13: ABSOLUTE FM:6 INVARIANT — ALWAYS enforce RFIDE=1 + RFIDUM=1 (NEVER RFIDENOK!).
    // Query RFIDE? / RFIDUM? first and only issue RFIDEOK / RFIDUMOK when not already enabled:
    // RFIDEOK unconditionally resets RFIDA=2 on the ATmega, which would abort an active charging session
    // on hot-boot reconnect.
    if (auto re_q = query_during_handshake(cmd::kRfidEnableQuery, FrameType::RfidEnabled, tmo, disc)) {
        out_identity.rfid_enabled = re_q->bool_value;
        if (!re_q->bool_value) {
            if (auto re = query_during_handshake(cmd::kRfidEnableOk, FrameType::RfidEnabled, tmo, disc)) {
                out_identity.rfid_enabled = re->bool_value;
            } else if (disc) {
                return false;
            }
        }
    } else if (disc) {
        return false;
    }
    if (auto rum_q = query_during_handshake(cmd::kRfidUsageModeQuery, FrameType::RfidUsageMode, tmo, disc)) {
        out_identity.rfid_usage_mode = rum_q->bool_value;
        if (!rum_q->bool_value) {
            if (auto rum = query_during_handshake(cmd::kRfidUsageModeOk, FrameType::RfidUsageMode, tmo, disc)) {
                out_identity.rfid_usage_mode = rum->bool_value;
            } else if (disc) {
                return false;
            }
        }
    } else if (disc) {
        return false;
    }

    // Step 13b: Front-panel button OCPP notifications (RAM-only, fire-and-forget — ATmega sends no reply)
    {
        const std::string_view pac_cmd = config_.enable_front_button_ocpp ? cmd::kOcppPacOk : cmd::kOcppPacNok;
        log(LogLevel::Info, "TX -> " + std::string(pac_cmd));
        if (!transport_.write_line(pac_cmd)) {
            return false;
        }
        out_identity.ocpp_front_button_enabled = config_.enable_front_button_ocpp;
    }

    // Step 14: T2COK + 2PCOK / 2PCNOK
    if (auto t2c = query_during_handshake(cmd::kT2sEnableOk, FrameType::T2sConnectorEnabled, tmo, disc)) {
        out_identity.t2s_enabled = t2c->bool_value;
    } else if (disc) {
        return false;
    }
    const std::string_view dom_cmd =
        (config_.dom_socket_mode == DomSocketMode::Disabled) ? cmd::kDomDisable : cmd::kDomEnableOk;
    if (auto domc = query_during_handshake(dom_cmd, FrameType::DomConnectorEnabled, tmo, disc)) {
        out_identity.dom_enabled = domc->bool_value;
    } else if (disc) {
        return false;
    }

    // Step 15: Hot-boot resync (E?, State?, PP?, CP?, DOM?) — NEVER use OCPPPS?!
    if (auto err = query_during_handshake(cmd::kErrorQuery, FrameType::ErrorCode, tmo, disc)) {
        out_identity.initial_error_code = err->int_value;
    } else if (disc) {
        return false;
    }
    if (auto st = query_during_handshake(cmd::kStateQuery, FrameType::State, tmo, disc)) {
        out_identity.initial_state = st->state;
    } else if (disc) {
        return false;
    }
    // Fail-closed guard: when cold-booting directly in FM:6, the power board leaves charge authorization enabled in
    // RAM until explicitly cleared. Force CAUNOK (RAM-only, zero EEPROM wear) when idle in State:A without disturbing
    // an already-active charging session on hot-boot.
    if (out_identity.initial_state == ChargerState::A) {
        if (!query_during_handshake(cmd::kChargeAuthNok, FrameType::ChargeAuth, tmo, disc) && disc) {
            return false;
        }
    }
    if (auto pp = query_during_handshake(cmd::kPpQuery, FrameType::ProximityPilotAmpacity, tmo, disc)) {
        out_identity.initial_pp_ampacity = pp->int_value;
    } else if (disc) {
        return false;
    }
    if (auto cp = query_during_handshake(cmd::kCpQuery, FrameType::ControlPilotVoltage, tmo, disc)) {
        out_identity.initial_cp_voltage = cp->int_value;
    } else if (disc) {
        return false;
    }
    if (auto dom = query_during_handshake(cmd::kDomQuery, FrameType::DomesticSocketState, tmo, disc)) {
        out_identity.initial_dom_present = dom->bool_value;
    } else if (disc) {
        return false;
    }

    // Synthesize OCPPStatus on hot-boot when ATmega is in State:A with a vehicle already plugged in
    if (out_identity.initial_state == ChargerState::A) {
        const bool cp_plugged = (out_identity.initial_cp_voltage == 9 || out_identity.initial_cp_voltage == 6 ||
                                 out_identity.initial_cp_voltage == 3);
        if (cp_plugged && out_identity.t2s_enabled) {
            out_identity.synthesized_ocpp_status = OcppStatusKind::PreparingT2S;
        } else if (out_identity.initial_dom_present && out_identity.dom_enabled) {
            out_identity.synthesized_ocpp_status = OcppStatusKind::PreparingDOM;
        } else {
            out_identity.synthesized_ocpp_status = OcppStatusKind::Available;
        }
    }

    return true;
}

void GreenupController::run_connected_loop() {
    auto last_rx = std::chrono::steady_clock::now();
    auto last_ping = std::chrono::steady_clock::now();
    // Echo-based flow control for async ATmega commands: real hardware can block for several seconds
    // (e.g. RFIDA:0 rejection LED animation before emitting RFIDAF:2) and overflow its 64-byte Serial1 RX ring.
    constexpr int kAsyncEchoTimeoutMs = 5000;
    constexpr int kCpPollIntervalMs = 500;
    constexpr int kHealthySessionClearMs = 15000;
    auto last_cp_poll = std::chrono::steady_clock::now() - std::chrono::milliseconds(kCpPollIntervalMs);
    const auto id_snapshot = identity();
    ChargerState current_state = id_snapshot.initial_state;
    int current_error_code = id_snapshot.initial_error_code;
    std::optional<int> last_applied_cc_a;
    if (current_state == ChargerState::C || current_state == ChargerState::D || current_state == ChargerState::E ||
        current_state == ChargerState::I) {
        // On hot-boot into an active T2S session, seed the upper bound so the very first
        // Smart Charging step-down still ramps safely instead of jumping straight to a low floor.
        last_applied_cc_a = id_snapshot.hardware_max_current_A;
    }
    std::optional<int> ramp_target_cc_a;
    std::chrono::steady_clock::time_point next_ramp_step_at{};
    std::optional<std::chrono::steady_clock::time_point> state_r_entered_at;
    std::optional<std::chrono::steady_clock::time_point> healthy_charging_since;
    bool state_r_reset_handled = false;
    int missed_pongs = 0;

    std::optional<QueuedCommand> active_sync;
    std::chrono::steady_clock::time_point active_sync_deadline{};
    std::optional<FrameType> awaiting_echo_primary;
    std::optional<FrameType> awaiting_echo_alt;
    std::string awaiting_echo_cmd;
    std::chrono::steady_clock::time_point awaiting_echo_deadline{};

    auto set_async_echo_expectation = [&](const std::string& command) {
        awaiting_echo_primary.reset();
        awaiting_echo_alt.reset();
        awaiting_echo_cmd.clear();
        if (command.rfind("RFIDIdLP:", 0) == 0) {
            awaiting_echo_primary = FrameType::RfidIdLpEcho;
        } else if (command.rfind("RFIDId:", 0) == 0) {
            awaiting_echo_primary = FrameType::RfidIdEcho;
        } else if (command == "RFIDA:0") {
            // In State:A, RFIDA:0 echoes immediately then blocks for ~3.5s before emitting RFIDAF:2.
            // Wait for RFIDAF so subsequent commands never hit the blocked 64-byte Serial1 RX buffer.
            awaiting_echo_primary = FrameType::RfidAuthFeedback;
        } else if (command.rfind("RFIDA:", 0) == 0) {
            awaiting_echo_primary = FrameType::RfidAuthEcho;
            awaiting_echo_alt = FrameType::RfidAuthFeedback;
        } else if (command == cmd::kChargeAuthOk || command == cmd::kChargeAuthNok) {
            awaiting_echo_primary = FrameType::ChargeAuth;
        } else if (command.rfind("CC:", 0) == 0) {
            // Both outside and inside C/D/E/I (via immediate PWM recompute), the ATmega emits CC:<xx>.
            awaiting_echo_primary = FrameType::CurrentSetpoint;
        }
        if (awaiting_echo_primary.has_value()) {
            awaiting_echo_cmd = command;
            awaiting_echo_deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(kAsyncEchoTimeoutMs);
        }
    };

    while (!stop_requested_.load()) {
        // 1. Drain outbound TX queue (if no sync command or async echo is pending)
        if (!active_sync.has_value() && !awaiting_echo_primary.has_value()) {
            std::optional<QueuedCommand> next_cmd;
            {
                std::lock_guard<std::mutex> lock(queue_mutex_);
                if (!tx_queue_.empty()) {
                    next_cmd = std::move(tx_queue_.front());
                    tx_queue_.pop_front();
                }
            }
            if (next_cmd.has_value()) {
                const bool charging_t2s = (current_state == ChargerState::D || current_state == ChargerState::E);
                if (next_cmd->is_current_setpoint) {
                    if (auto target_a = parse_cc_command_amps(next_cmd->command)) {
                        const int target_val = *target_a;
                        if (charging_t2s && config_.smart_charging_ramp_step_ms > 0 && last_applied_cc_a.has_value() &&
                            *last_applied_cc_a > target_val &&
                            static_cast<double>(*last_applied_cc_a) > static_cast<double>(target_val) * 1.15) {
                            const int step_a = compute_safe_ramp_down_step(*last_applied_cc_a, target_val);
                            char buf[16];
                            std::snprintf(buf, sizeof(buf), "CC:%02d", step_a);
                            next_cmd->command = buf;
                            last_applied_cc_a = step_a;
                            if (step_a > target_val) {
                                ramp_target_cc_a = target_a;
                                next_ramp_step_at = std::chrono::steady_clock::now() +
                                                    std::chrono::milliseconds(config_.smart_charging_ramp_step_ms);
                            } else {
                                ramp_target_cc_a.reset();
                            }
                        } else {
                            last_applied_cc_a = target_a;
                            ramp_target_cc_a.reset();
                        }
                    }
                } else if (next_cmd->command == cmd::kChargeAuthNok || next_cmd->command == cmd::kUnlock ||
                           next_cmd->command == cmd::kReset || next_cmd->command.rfind("RFIDA:", 0) == 0) {
                    ramp_target_cc_a.reset();
                }

                log(LogLevel::Info, "TX -> " + next_cmd->command);
                if (!transport_.write_line(next_cmd->command)) {
                    if (next_cmd->promise) {
                        next_cmd->promise->set_value(std::nullopt);
                    }
                    return;
                }
                if (next_cmd->promise && next_cmd->expected_reply.has_value()) {
                    active_sync_deadline =
                        std::chrono::steady_clock::now() + std::chrono::milliseconds(next_cmd->timeout_ms);
                    active_sync = std::move(next_cmd);
                } else {
                    set_async_echo_expectation(next_cmd->command);
                }
            }
        }

        // 1b. Emit next Smart Charging step-down ramp step while actively charging
        if (ramp_target_cc_a.has_value()) {
            const bool charging_t2s = (current_state == ChargerState::D || current_state == ChargerState::E);
            if (!charging_t2s || !last_applied_cc_a.has_value() || *last_applied_cc_a <= *ramp_target_cc_a) {
                ramp_target_cc_a.reset();
            } else if (!active_sync.has_value() && !awaiting_echo_primary.has_value() &&
                       std::chrono::steady_clock::now() >= next_ramp_step_at) {
                const int step_a = compute_safe_ramp_down_step(*last_applied_cc_a, *ramp_target_cc_a);
                char buf[16];
                std::snprintf(buf, sizeof(buf), "CC:%02d", step_a);
                log(LogLevel::Info, std::string("TX -> ") + buf + " (Smart Charging step-down ramp)");
                if (!transport_.write_line(buf)) {
                    return;
                }
                set_async_echo_expectation(buf);
                last_applied_cc_a = step_a;
                if (step_a <= *ramp_target_cc_a) {
                    ramp_target_cc_a.reset();
                } else {
                    next_ramp_step_at = std::chrono::steady_clock::now() +
                                        std::chrono::milliseconds(config_.smart_charging_ramp_step_ms);
                }
            }
        }

        // 2. Check active sync command timeout and async echo timeout
        if (active_sync.has_value() && std::chrono::steady_clock::now() >= active_sync_deadline) {
            log(LogLevel::Warning, "Timeout waiting for reply to '" + active_sync->command + "'");
            active_sync->promise->set_value(std::nullopt);
            active_sync.reset();
        }
        if (awaiting_echo_primary.has_value() && std::chrono::steady_clock::now() >= awaiting_echo_deadline) {
            log(LogLevel::Warning, "Timeout waiting for echo of '" + awaiting_echo_cmd + "'");
            awaiting_echo_primary.reset();
            awaiting_echo_alt.reset();
            awaiting_echo_cmd.clear();
        }

        // 3. Keepalive ping/pong (logged strictly at Verbose/Debug)
        const auto now = std::chrono::steady_clock::now();
        if (std::chrono::duration_cast<std::chrono::milliseconds>(now - last_ping).count() >=
            config_.keepalive_interval_ms) {
            if (std::chrono::duration_cast<std::chrono::milliseconds>(now - last_rx).count() >=
                config_.keepalive_interval_ms) {
                ++missed_pongs;
                if (missed_pongs > config_.max_missed_pongs) {
                    log(LogLevel::Error, "ATmega keepalive timeout (" + std::to_string(config_.max_missed_pongs) +
                                             " missed pongs) — disconnecting");
                    if (active_sync.has_value()) {
                        active_sync->promise->set_value(std::nullopt);
                        active_sync.reset();
                    }
                    return;
                }
            }
            log(LogLevel::Verbose, "TX -> ping");
            if (!transport_.write_line(cmd::kPing)) {
                if (active_sync.has_value()) {
                    active_sync->promise->set_value(std::nullopt);
                    active_sync.reset();
                }
                return;
            }
            last_ping = now;
        }

        // 3b. Read-only CP? polling while in DOM 2P+T states (F/G/H) so T2S plug-in is
        // detected under FM:6 (RFIDE=1) where the ATmega does not refresh EVPlugged.
        const bool in_dom_state =
            (current_state == ChargerState::F || current_state == ChargerState::G || current_state == ChargerState::H);
        if (in_dom_state && !active_sync.has_value() && !awaiting_echo_primary.has_value() &&
            std::chrono::duration_cast<std::chrono::milliseconds>(now - last_cp_poll).count() >= kCpPollIntervalMs) {
            log(LogLevel::Verbose, "TX -> CP?");
            if (!transport_.write_line(cmd::kCpQuery)) {
                return;
            }
            last_cp_poll = now;
        }

        // Only clear the consecutive State:R auto-reset budget once an energized charging session
        // has been sustained cleanly past the overcurrent detection window (not merely upon rebooting
        // back to idle State:A + E:0000).
        const bool in_healthy_charging =
            (current_error_code == 0) && (current_state == ChargerState::D || current_state == ChargerState::E ||
                                          current_state == ChargerState::G || current_state == ChargerState::H);
        if (in_healthy_charging) {
            if (!healthy_charging_since.has_value()) {
                healthy_charging_since = now;
            } else if (consecutive_state_r_auto_resets_ > 0 &&
                       std::chrono::duration_cast<std::chrono::milliseconds>(now - *healthy_charging_since).count() >=
                           kHealthySessionClearMs) {
                consecutive_state_r_auto_resets_ = 0;
            }
        } else {
            healthy_charging_since.reset();
        }

        // 3c. Controlled auto-recovery for latched recoverable State:R faults in FM:6
        // In FM:6, the ATmega inhibits its autonomous 5s watchdog reboot in State:R. Issue Reset after the
        // configured delay for non-auto-clearing State:R faults (e.g. E:0010/E:0011/E:0002/E:0008), up to
        // state_r_max_auto_resets consecutive attempts. Critical State:S faults are NEVER auto-reset.
        if (config_.state_r_auto_reset_delay_ms > 0 && current_state == ChargerState::R &&
            !is_auto_clearing_state_r_error(current_error_code)) {
            if (!state_r_entered_at.has_value()) {
                state_r_entered_at = now;
                state_r_reset_handled = false;
            }
            if (!state_r_reset_handled && !active_sync.has_value() &&
                std::chrono::duration_cast<std::chrono::milliseconds>(now - *state_r_entered_at).count() >=
                    config_.state_r_auto_reset_delay_ms) {
                state_r_reset_handled = true;
                if (consecutive_state_r_auto_resets_ < config_.state_r_max_auto_resets) {
                    ++consecutive_state_r_auto_resets_;
                    log(LogLevel::Warning, "Latched recoverable State:R (E:" + std::to_string(current_error_code) +
                                               ") — issuing Reset (attempt " +
                                               std::to_string(consecutive_state_r_auto_resets_) + "/" +
                                               std::to_string(config_.state_r_max_auto_resets) + ")");
                    if (!transport_.write_line(cmd::kReset)) {
                        return;
                    }
                } else {
                    log(LogLevel::Error, "Latched State:R auto-reset limit reached (" +
                                             std::to_string(config_.state_r_max_auto_resets) +
                                             ") — manual intervention or external Reset required");
                }
            }
        } else {
            state_r_entered_at.reset();
            state_r_reset_handled = false;
        }

        // 4. Poll RX with a short slice (25 ms) so TX commands remain responsive
        std::string line;
        const ReadStatus st = transport_.read_line(line, 25);
        if (st == ReadStatus::Timeout) {
            continue;
        }
        if (st == ReadStatus::Disconnected || st == ReadStatus::Error) {
            if (active_sync.has_value()) {
                active_sync->promise->set_value(std::nullopt);
                active_sync.reset();
            }
            return;
        }
        if (st == ReadStatus::BootloaderEsc) {
            log(LogLevel::Warning, "Bootloader ESC (0x1B) received mid-session — triggering reconnect");
            if (active_sync.has_value()) {
                active_sync->promise->set_value(std::nullopt);
                active_sync.reset();
            }
            return;
        }

        last_rx = std::chrono::steady_clock::now();
        missed_pongs = 0;

        const ParsedFrame frame = parse_frame(line);
        if (is_high_frequency_telemetry(frame.type) || frame.type == FrameType::ControlPilotVoltage) {
            log(LogLevel::Debug, "RX <- " + frame.raw_line);
        } else {
            log(LogLevel::Info, "RX <- " + frame.raw_line);
        }

        if (frame.type == FrameType::State) {
            const bool was_dom = (current_state == ChargerState::F || current_state == ChargerState::G ||
                                  current_state == ChargerState::H);
            current_state = frame.state;
            const bool is_dom = (current_state == ChargerState::F || current_state == ChargerState::G ||
                                 current_state == ChargerState::H);
            if (!was_dom && is_dom) {
                last_cp_poll = std::chrono::steady_clock::now() - std::chrono::milliseconds(kCpPollIntervalMs);
            }
            if (current_state != ChargerState::D && current_state != ChargerState::E) {
                ramp_target_cc_a.reset();
            }
            if (current_state == ChargerState::A) {
                last_applied_cc_a.reset();
            }
        } else if (frame.type == FrameType::ErrorCode) {
            current_error_code = frame.int_value;
        } else if (frame.type == FrameType::CurrentSetpoint && !last_applied_cc_a.has_value()) {
            last_applied_cc_a = frame.int_value;
        }

        if (frame.type == FrameType::CurrentPhase) {
            log(LogLevel::Info,
                "Detected charge phase mode: " + frame.text_value + " (" + std::to_string(frame.int_value) + "P)");
        } else if (frame.type == FrameType::WaitingTime) {
            const auto& s = frame.session_summary;
            char buf[160];
            std::snprintf(buf, sizeof(buf), "Session summary (%s): wait=%ds charge=%ds hp_W=%.2f hc_W=%.2f",
                          frame.text_value.c_str(), s.waiting_time_s, s.charging_time_s, s.hp_power_W, s.hc_power_W);
            log(LogLevel::Info, buf);
        } else if (frame.type == FrameType::OcppFrontButton) {
            if (frame.bool_value) {
                log(LogLevel::Info, "Front-panel button pressed in idle/Preparing state (OCPPPAC:1) — ignored to "
                                    "preserve FM:6 fail-closed authorization");
            } else {
                log(LogLevel::Info, "Front-panel button stop requested (OCPPPAC:0)");
            }
        }

        if (active_sync.has_value() && frame.type == *active_sync->expected_reply) {
            active_sync->promise->set_value(frame);
            active_sync.reset();
        }
        if (awaiting_echo_primary.has_value() &&
            (frame.type == *awaiting_echo_primary ||
             (awaiting_echo_alt.has_value() && frame.type == *awaiting_echo_alt))) {
            awaiting_echo_primary.reset();
            awaiting_echo_alt.reset();
            awaiting_echo_cmd.clear();
        }

        dispatch_frame(frame);

        // ATmega rebooted (`State:X` or `RaspberryPi?` prompt): trigger clean re-handshake
        if ((frame.type == FrameType::State && frame.state == ChargerState::X) ||
            frame.type == FrameType::RaspberryPiPrompt) {
            log(LogLevel::Warning, "ATmega reboot detected (" + frame.raw_line + ") — re-handshaking");
            if (active_sync.has_value()) {
                active_sync->promise->set_value(std::nullopt);
                active_sync.reset();
            }
            return;
        }
    }

    if (active_sync.has_value()) {
        active_sync->promise->set_value(std::nullopt);
    }
}

void GreenupController::dispatch_frame(const ParsedFrame& frame) {
    if (callbacks_.on_frame) {
        callbacks_.on_frame(frame);
    }
}

void GreenupController::fail_all_pending_commands() {
    std::lock_guard<std::mutex> lock(queue_mutex_);
    while (!tx_queue_.empty()) {
        auto item = std::move(tx_queue_.front());
        tx_queue_.pop_front();
        if (item.promise) {
            item.promise->set_value(std::nullopt);
        }
    }
}

bool GreenupController::sleep_interruptible(int duration_ms) {
    std::unique_lock<std::mutex> lock(queue_mutex_);
    return !queue_cv_.wait_for(lock, std::chrono::milliseconds(std::max(0, duration_ms)),
                               [this]() { return stop_requested_.load(); });
}

void GreenupController::log(LogLevel level, const std::string& message) const {
    if (callbacks_.on_log) {
        callbacks_.on_log(level, message);
    }
}

} // namespace greenup
