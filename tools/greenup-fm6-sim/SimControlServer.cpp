// SPDX-License-Identifier: Apache-2.0

#include "SimControlServer.hpp"

#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <optional>
#include <poll.h>
#include <sstream>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

namespace greenup::sim {

namespace {

std::string json_escape(const std::string& in) {
    std::string out;
    out.reserve(in.size() + 8);
    for (char c : in) {
        switch (c) {
        case '\\':
            out += "\\\\";
            break;
        case '"':
            out += "\\\"";
            break;
        case '\b':
            out += "\\b";
            break;
        case '\f':
            out += "\\f";
            break;
        case '\n':
            out += "\\n";
            break;
        case '\r':
            out += "\\r";
            break;
        case '\t':
            out += "\\t";
            break;
        default: {
            const auto uc = static_cast<unsigned char>(c);
            if (uc < 0x20) {
                char buf[7];
                std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned int>(uc));
                out += buf;
            } else {
                out.push_back(c);
            }
            break;
        }
        }
    }
    return out;
}

std::optional<std::string> extract_json_string(const std::string& json, const std::string& key) {
    const std::string pattern = "\"" + key + "\"";
    const size_t key_pos = json.find(pattern);
    if (key_pos == std::string::npos) {
        return std::nullopt;
    }
    const size_t colon = json.find(':', key_pos + pattern.size());
    if (colon == std::string::npos) {
        return std::nullopt;
    }
    size_t i = colon + 1;
    while (i < json.size() && std::isspace(static_cast<unsigned char>(json[i]))) {
        ++i;
    }
    if (i >= json.size() || json[i] != '"') {
        return std::nullopt;
    }
    ++i;
    std::string val;
    while (i < json.size()) {
        char c = json[i++];
        if (c == '\\' && i < json.size()) {
            char next = json[i++];
            if (next == 'n')
                val.push_back('\n');
            else if (next == 'r')
                val.push_back('\r');
            else if (next == 't')
                val.push_back('\t');
            else
                val.push_back(next);
        } else if (c == '"') {
            return val;
        } else {
            val.push_back(c);
        }
    }
    return std::nullopt;
}

std::optional<double> extract_json_number(const std::string& json, const std::string& key) {
    const std::string pattern = "\"" + key + "\"";
    const size_t key_pos = json.find(pattern);
    if (key_pos == std::string::npos) {
        return std::nullopt;
    }
    const size_t colon = json.find(':', key_pos + pattern.size());
    if (colon == std::string::npos) {
        return std::nullopt;
    }
    size_t i = colon + 1;
    while (i < json.size() && std::isspace(static_cast<unsigned char>(json[i]))) {
        ++i;
    }
    if (i >= json.size()) {
        return std::nullopt;
    }
    char* end = nullptr;
    const double val = std::strtod(json.c_str() + i, &end);
    if (end == json.c_str() + i) {
        return std::nullopt;
    }
    return val;
}

std::optional<bool> extract_json_bool(const std::string& json, const std::string& key) {
    const std::string pattern = "\"" + key + "\"";
    const size_t key_pos = json.find(pattern);
    if (key_pos == std::string::npos) {
        return std::nullopt;
    }
    const size_t colon = json.find(':', key_pos + pattern.size());
    if (colon == std::string::npos) {
        return std::nullopt;
    }
    size_t i = colon + 1;
    while (i < json.size() && std::isspace(static_cast<unsigned char>(json[i]))) {
        ++i;
    }
    if (json.compare(i, 4, "true") == 0) {
        return true;
    }
    if (json.compare(i, 5, "false") == 0) {
        return false;
    }
    return std::nullopt;
}

std::string serialize_string_array(const std::vector<std::string>& items) {
    std::ostringstream oss;
    oss << '[';
    for (size_t i = 0; i < items.size(); ++i) {
        if (i > 0)
            oss << ',';
        oss << '"' << json_escape(items[i]) << '"';
    }
    oss << ']';
    return oss.str();
}

std::string serialize_snapshot(const BoardSnapshot& s, const std::string& device_path) {
    std::ostringstream oss;
    oss << "{" << "\"ok\":true," << "\"device_path\":\"" << json_escape(device_path) << "\"," << "\"reference\":\""
        << json_escape(s.reference) << "\"," << "\"serial_number\":\"" << json_escape(s.serial_number) << "\","
        << "\"side\":" << s.side << "," << "\"state\":\"" << state_to_string(s.state) << "\","
        << "\"cp_voltage\":" << s.cp_voltage << "," << "\"pp_ampacity\":" << s.pp_ampacity << ","
        << "\"dom_present\":" << (s.dom_present ? "true" : "false") << ","
        << "\"cable_locked\":" << (s.cable_locked ? "true" : "false") << ","
        << "\"t2s_contactor_closed\":" << (s.t2s_contactor_closed ? "true" : "false") << ","
        << "\"dom_contactor_closed\":" << (s.dom_contactor_closed ? "true" : "false") << ","
        << "\"in_bootloader\":" << (s.in_bootloader ? "true" : "false") << ","
        << "\"usb_attached\":" << (s.usb_attached ? "true" : "false") << "," << "\"fm\":" << s.fm << ","
        << "\"fm_eeprom\":" << s.fm_eeprom << "," << "\"bt_enabled\":" << (s.bt_enabled ? "true" : "false") << ","
        << "\"rfid_enabled\":" << (s.rfid_enabled ? "true" : "false") << ","
        << "\"rfid_usage_mode\":" << (s.rfid_usage_mode ? "true" : "false") << "," << "\"rfida\":" << s.rfida << ","
        << "\"badge_read\":" << (s.badge_read ? "true" : "false") << ","
        << "\"badge_anim\":" << (s.badge_anim ? "true" : "false") << ","
        << "\"badge_pending\":" << (s.badge_pending ? "true" : "false") << ","
        << "\"badge_accepted\":" << (s.badge_accepted ? "true" : "false") << ","
        << "\"t2c_enabled\":" << (s.t2c_enabled ? "true" : "false") << ","
        << "\"dom_enabled\":" << (s.dom_enabled ? "true" : "false") << ","
        << "\"t2s_charge_auth\":" << (s.t2s_charge_auth ? "true" : "false") << ","
        << "\"dom_charge_auth\":" << (s.dom_charge_auth ? "true" : "false") << ","
        << "\"modbus_ema\":" << (s.modbus_ema ? "true" : "false") << ","
        << "\"modbus_dlma\":" << (s.modbus_dlma ? "true" : "false") << ","
        << "\"modbus_baud_index\":" << s.modbus_baud_index << "," << "\"modbus_parity\":" << s.modbus_parity << ","
        << "\"ocpp_pac\":" << (s.ocpp_pac ? "true" : "false") << "," << "\"ccs\":" << s.ccs << ","
        << "\"ccel\":" << s.ccel << "," << "\"ccco\":" << s.ccco << "," << "\"cc\":" << s.cc << ","
        << "\"three_phase\":" << (s.three_phase ? "true" : "false") << "," << "\"error_code\":" << s.error_code << ","
        << "\"eeprom_writes\":" << s.eeprom_writes << "," << "\"cci\":[" << s.cci[0] << "," << s.cci[1] << ","
        << s.cci[2] << "]," << "\"dlmci\":[" << s.dlmci[0] << "," << s.dlmci[1] << "," << s.dlmci[2] << "],"
        << "\"energy_wh\":" << s.energy_wh << "," << "\"rx_commands\":" << serialize_string_array(s.rx_commands) << ","
        << "\"tx_frames\":" << serialize_string_array(s.tx_frames) << "}";
    return oss.str();
}

} // namespace

SimControlServer::SimControlServer(std::string socket_path, std::vector<std::shared_ptr<BoardWorker>> boards,
                                   std::shared_ptr<RfidUsbEmulator> rfid) :
    socket_path_(std::move(socket_path)), boards_(std::move(boards)), rfid_(std::move(rfid)) {
}

SimControlServer::~SimControlServer() {
    stop();
}

bool SimControlServer::start() {
    if (socket_path_.empty() || running_.exchange(true)) {
        return true;
    }

    std::error_code ec;
    const std::filesystem::path sock_p(socket_path_);
    if (sock_p.has_parent_path()) {
        std::filesystem::create_directories(sock_p.parent_path(), ec);
    }
    std::filesystem::remove(sock_p, ec);

    listen_fd_ = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (listen_fd_ < 0) {
        running_.store(false);
        return false;
    }

    struct sockaddr_un addr {};
    addr.sun_family = AF_UNIX;
    if (socket_path_.size() >= sizeof(addr.sun_path)) {
        ::close(listen_fd_);
        listen_fd_ = -1;
        running_.store(false);
        return false;
    }
    std::snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", socket_path_.c_str());

    if (::bind(listen_fd_, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) != 0 ||
        ::listen(listen_fd_, 8) != 0) {
        ::close(listen_fd_);
        listen_fd_ = -1;
        running_.store(false);
        return false;
    }

    thread_ = std::thread(&SimControlServer::accept_loop, this);
    return true;
}

void SimControlServer::stop() {
    if (!running_.exchange(false)) {
        return;
    }
    if (listen_fd_ >= 0) {
        ::shutdown(listen_fd_, SHUT_RDWR);
    }
    if (thread_.joinable()) {
        thread_.join();
    }
    if (listen_fd_ >= 0) {
        ::close(listen_fd_);
        listen_fd_ = -1;
    }
    if (!socket_path_.empty()) {
        std::error_code ec;
        std::filesystem::remove(socket_path_, ec);
    }
}

std::shared_ptr<BoardWorker> SimControlServer::resolve_board(const std::string& side_arg) const {
    if (boards_.empty()) {
        return nullptr;
    }
    if (side_arg.empty() || side_arg == "default") {
        return boards_[0];
    }
    const int target_side = (side_arg == "left" || side_arg == "48" || side_arg == "2") ? 48 : 49;
    for (const auto& b : boards_) {
        if (b && b->engine().snapshot().side == target_side) {
            return b;
        }
    }
    return nullptr;
}

std::string SimControlServer::handle_request(const std::string& json_line) {
    const auto cmd_opt = extract_json_string(json_line, "cmd");
    if (!cmd_opt.has_value()) {
        return "{\"ok\":false,\"error\":\"missing cmd\"}";
    }
    const std::string& cmd = *cmd_opt;
    const std::string side = extract_json_string(json_line, "side").value_or("default");

    if (cmd == "badge") {
        const auto uid = extract_json_string(json_line, "uid");
        if (!uid.has_value() || !rfid_) {
            return "{\"ok\":false,\"error\":\"rfid not available or missing uid\"}";
        }
        const bool ok = rfid_->swipe_badge(*uid);
        return ok ? "{\"ok\":true}" : "{\"ok\":false,\"error\":\"failed to write to rfid pty\"}";
    }

    auto board = resolve_board(side);
    if (!board) {
        return "{\"ok\":false,\"error\":\"unknown board side\"}";
    }

    if (cmd == "status") {
        return serialize_snapshot(board->engine().snapshot(), board->device_path());
    }
    if (cmd == "plug") {
        const int pp = static_cast<int>(extract_json_number(json_line, "pp").value_or(32.0));
        board->engine().plug_t2s(pp);
        return "{\"ok\":true}";
    }
    if (cmd == "charge" || cmd == "ev_resume") {
        board->engine().ev_request_charge();
        return "{\"ok\":true}";
    }
    if (cmd == "ev_suspend") {
        board->engine().ev_suspend_charge();
        return "{\"ok\":true}";
    }
    if (cmd == "ventilation") {
        board->engine().ev_request_ventilation();
        return "{\"ok\":true}";
    }
    if (cmd == "unplug") {
        board->engine().unplug_t2s();
        return "{\"ok\":true}";
    }
    if (cmd == "dom_plug") {
        board->engine().plug_dom();
        return "{\"ok\":true}";
    }
    if (cmd == "dom_unplug") {
        board->engine().unplug_dom();
        return "{\"ok\":true}";
    }
    if (cmd == "car_limit") {
        const double amps = extract_json_number(json_line, "amps").value_or(32.0);
        board->engine().set_car_limit_a(amps);
        return "{\"ok\":true}";
    }
    if (cmd == "stop_button") {
        board->engine().press_stop_button();
        return "{\"ok\":true}";
    }
    if (cmd == "fault") {
        const int code = static_cast<int>(extract_json_number(json_line, "code").value_or(10.0));
        std::optional<ChargerState> st_opt;
        if (auto st_str = extract_json_string(json_line, "state")) {
            if (!st_str->empty()) {
                const ChargerState parsed = char_to_state((*st_str)[0]);
                if (parsed != ChargerState::Unknown) {
                    st_opt = parsed;
                }
            }
        }
        board->engine().inject_fault(code, st_opt);
        return "{\"ok\":true}";
    }
    if (cmd == "clear_fault") {
        board->engine().clear_fault();
        return "{\"ok\":true}";
    }
    if (cmd == "inject_flag") {
        FaultInjectionFlags flags{};
        flags.lock_jam = extract_json_bool(json_line, "lock_jam").value_or(false);
        flags.contactor_weld = extract_json_bool(json_line, "contactor_weld").value_or(false);
        flags.contactor_close_fail = extract_json_bool(json_line, "contactor_close_fail").value_or(false);
        flags.rcd_selftest_fail = extract_json_bool(json_line, "rcd_selftest_fail").value_or(false);
        flags.diode_fault = extract_json_bool(json_line, "diode_fault").value_or(false);
        board->engine().set_fault_flags(flags);
        return "{\"ok\":true}";
    }
    if (cmd == "usb_drop") {
        board->usb_drop();
        return "{\"ok\":true}";
    }
    if (cmd == "usb_attach") {
        return board->usb_attach() ? "{\"ok\":true}" : "{\"ok\":false,\"error\":\"usb_attach failed\"}";
    }
    if (cmd == "reboot") {
        board->engine().reboot();
        return "{\"ok\":true}";
    }
    if (cmd == "enter_bootloader") {
        board->engine().enter_bootloader();
        return "{\"ok\":true}";
    }
    if (cmd == "tick_telemetry") {
        board->engine().emit_telemetry_now();
        return "{\"ok\":true}";
    }

    return "{\"ok\":false,\"error\":\"unknown command\"}";
}

void SimControlServer::accept_loop() {
    while (running_.load()) {
        struct pollfd pfd {};
        pfd.fd = listen_fd_;
        pfd.events = POLLIN;
        const int pr = ::poll(&pfd, 1, 100);
        if (pr <= 0) {
            continue;
        }

        const int client_fd = ::accept(listen_fd_, nullptr, nullptr);
        if (client_fd < 0) {
            continue;
        }

        std::string req_buf;
        char chunk[512];
        while (running_.load()) {
            const ssize_t n = ::read(client_fd, chunk, sizeof(chunk));
            if (n <= 0) {
                break;
            }
            req_buf.append(chunk, static_cast<size_t>(n));
            size_t eol = std::string::npos;
            while ((eol = req_buf.find('\n')) != std::string::npos) {
                const std::string line = req_buf.substr(0, eol);
                req_buf.erase(0, eol + 1);
                if (line.empty()) {
                    continue;
                }
                const std::string reply = handle_request(line) + "\n";
                size_t sent = 0;
                while (sent < reply.size()) {
                    const ssize_t w = ::write(client_fd, reply.data() + sent, reply.size() - sent);
                    if (w > 0) {
                        sent += static_cast<size_t>(w);
                    } else {
                        break;
                    }
                }
            }
        }
        ::close(client_fd);
    }
}

} // namespace greenup::sim
