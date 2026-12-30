// SPDX-License-Identifier: Apache-2.0

#include "GreenupProtocol.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

namespace greenup {

namespace {

std::string_view trim_ascii(std::string_view sv) {
    while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t' || sv.front() == '\r' || sv.front() == '\n')) {
        sv.remove_prefix(1);
    }
    while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t' || sv.back() == '\r' || sv.back() == '\n')) {
        sv.remove_suffix(1);
    }
    return sv;
}

bool parse_int(std::string_view sv, int& out) {
    sv = trim_ascii(sv);
    if (sv.empty()) {
        return false;
    }
    std::string tmp(sv);
    char* end = nullptr;
    long val = std::strtol(tmp.c_str(), &end, 10);
    if (end == tmp.c_str() || *end != '\0') {
        return false;
    }
    out = static_cast<int>(val);
    return true;
}

bool parse_double(std::string_view sv, double& out) {
    sv = trim_ascii(sv);
    if (sv.empty()) {
        return false;
    }
    std::string tmp(sv);
    char* end = nullptr;
    double val = std::strtod(tmp.c_str(), &end);
    if (end == tmp.c_str() || *end != '\0' || !std::isfinite(val)) {
        return false;
    }
    out = val;
    return true;
}

std::vector<std::string_view> split_delim(std::string_view sv, char delim) {
    std::vector<std::string_view> parts;
    size_t start = 0;
    while (start <= sv.size()) {
        size_t pos = sv.find(delim, start);
        if (pos == std::string_view::npos) {
            parts.push_back(trim_ascii(sv.substr(start)));
            break;
        }
        parts.push_back(trim_ascii(sv.substr(start, pos - start)));
        start = pos + 1;
    }
    return parts;
}

std::vector<std::string_view> split_semicolon(std::string_view sv) {
    return split_delim(sv, ';');
}

std::string sanitize_uid(std::string_view uid) {
    std::string out;
    out.reserve(std::max<size_t>(uid.size(), 4));
    for (unsigned char ch : uid) {
        if (std::isalnum(ch) || ch == '-' || ch == '_') {
            out.push_back(static_cast<char>(std::toupper(ch)));
        }
    }
    // The ATmega2560 ignores RFIDIdLP and aborts RFIDId when the payload is shorter than 3 characters.
    if (out.size() < 4) {
        out.insert(0, 4 - out.size(), '0');
    }
    return out;
}

OcppStatusKind parse_ocpp_status(std::string_view value) {
    value = trim_ascii(value);
    if (value == "Available") {
        return OcppStatusKind::Available;
    }
    if (value == "Preparing") {
        return OcppStatusKind::Preparing;
    }
    if (value == "Preparing-T2S") {
        return OcppStatusKind::PreparingT2S;
    }
    if (value == "Preparing-DOM") {
        return OcppStatusKind::PreparingDOM;
    }
    if (value == "Charging") {
        return OcppStatusKind::Charging;
    }
    if (value == "SuspendedEV") {
        return OcppStatusKind::SuspendedEV;
    }
    if (value == "SuspendedEVSE") {
        return OcppStatusKind::SuspendedEVSE;
    }
    if (value == "Finishing") {
        return OcppStatusKind::Finishing;
    }
    if (value == "Faulted") {
        return OcppStatusKind::Faulted;
    }
    if (value == "Unavailable") {
        return OcppStatusKind::Unavailable;
    }
    return OcppStatusKind::Unknown;
}

bool parse_phase_currents(std::string_view val, PhaseCurrents& out) {
    auto parts = split_semicolon(val);
    if (parts.empty()) {
        return false;
    }
    double l1 = 0.0;
    if (!parse_double(parts[0], l1)) {
        return false;
    }
    out.l1_A = l1;
    if (parts.size() >= 3) {
        double l2 = 0.0;
        double l3 = 0.0;
        if (!parse_double(parts[1], l2) || !parse_double(parts[2], l3)) {
            return false;
        }
        out.l2_A = l2;
        out.l3_A = l3;
        out.phase_count = 3;
    } else {
        out.l2_A = 0.0;
        out.l3_A = 0.0;
        out.phase_count = 1;
    }
    return true;
}

} // namespace

std::string_view state_to_string(ChargerState state) {
    switch (state) {
    case ChargerState::A:
        return "A";
    case ChargerState::B:
        return "B";
    case ChargerState::C:
        return "C";
    case ChargerState::D:
        return "D";
    case ChargerState::E:
        return "E";
    case ChargerState::F:
        return "F";
    case ChargerState::G:
        return "G";
    case ChargerState::H:
        return "H";
    case ChargerState::I:
        return "I";
    case ChargerState::J:
        return "J";
    case ChargerState::K:
        return "K";
    case ChargerState::L:
        return "L";
    case ChargerState::M:
        return "M";
    case ChargerState::N:
        return "N";
    case ChargerState::O:
        return "O";
    case ChargerState::P:
        return "P";
    case ChargerState::Q:
        return "Q";
    case ChargerState::R:
        return "R";
    case ChargerState::S:
        return "S";
    case ChargerState::T:
        return "T";
    case ChargerState::U:
        return "U";
    case ChargerState::V:
        return "V";
    case ChargerState::W:
        return "W";
    case ChargerState::X:
        return "X";
    case ChargerState::Y:
        return "Y";
    case ChargerState::Z:
        return "Z";
    case ChargerState::Disconnected:
        return "DISCONNECTED";
    case ChargerState::Unknown:
    default:
        return "UNKNOWN";
    }
}

ChargerState char_to_state(char c) {
    if (c >= 'A' && c <= 'Z') {
        return static_cast<ChargerState>(static_cast<uint8_t>(c));
    }
    return ChargerState::Unknown;
}

std::string_view side_to_string(ChargerSide side) {
    switch (side) {
    case ChargerSide::Right:
        return "right";
    case ChargerSide::Left:
        return "left";
    case ChargerSide::Unknown:
    default:
        return "unknown";
    }
}

TargetSideFilter parse_target_side_filter(std::string_view value) {
    value = trim_ascii(value);
    if (value == "right") {
        return TargetSideFilter::Right;
    }
    if (value == "left") {
        return TargetSideFilter::Left;
    }
    return TargetSideFilter::Auto;
}

ModbusMeterMode parse_modbus_meter_mode(std::string_view value) {
    value = trim_ascii(value);
    if (value == "disabled") {
        return ModbusMeterMode::Disabled;
    }
    if (value == "mid_meter") {
        return ModbusMeterMode::MidMeter;
    }
    if (value == "dlm_meter") {
        return ModbusMeterMode::DlmMeter;
    }
    return ModbusMeterMode::Auto;
}

ModbusBaudRate parse_modbus_baud_rate(std::string_view value) {
    value = trim_ascii(value);
    if (value == "1200") {
        return ModbusBaudRate::Baud1200;
    }
    if (value == "2400") {
        return ModbusBaudRate::Baud2400;
    }
    if (value == "4800") {
        return ModbusBaudRate::Baud4800;
    }
    if (value == "9600") {
        return ModbusBaudRate::Baud9600;
    }
    if (value == "19200") {
        return ModbusBaudRate::Baud19200;
    }
    if (value == "28800") {
        return ModbusBaudRate::Baud28800;
    }
    if (value == "38400") {
        return ModbusBaudRate::Baud38400;
    }
    if (value == "57600") {
        return ModbusBaudRate::Baud57600;
    }
    if (value == "115200") {
        return ModbusBaudRate::Baud115200;
    }
    return ModbusBaudRate::Auto;
}

ModbusParity parse_modbus_parity(std::string_view value) {
    value = trim_ascii(value);
    if (value == "none") {
        return ModbusParity::None;
    }
    if (value == "even") {
        return ModbusParity::Even;
    }
    if (value == "odd") {
        return ModbusParity::Odd;
    }
    return ModbusParity::Auto;
}

DomSocketMode parse_dom_socket_mode(std::string_view value) {
    value = trim_ascii(value);
    if (value == "evse") {
        return DomSocketMode::Evse;
    }
    if (value == "unmanaged") {
        return DomSocketMode::Unmanaged;
    }
    return DomSocketMode::Disabled;
}

bool side_matches_filter(ChargerSide side, TargetSideFilter filter) {
    switch (filter) {
    case TargetSideFilter::Auto:
        return true;
    case TargetSideFilter::Right:
        return side == ChargerSide::Right;
    case TargetSideFilter::Left:
        return side == ChargerSide::Left;
    }
    return false;
}

ProductTopology decode_product_reference(std::string_view reference) {
    ProductTopology topo{};
    reference = trim_ascii(reference);
    if (reference.size() < 6) {
        return topo;
    }
    const std::string_view suffix = reference.substr(4, 2);

    // Official Legrand Green'up Premium catalog reference mapping
    if (suffix == "00" || suffix == "05") {
        topo = {true, false, false, false, 20, 8};
    } else if (suffix == "01" || suffix == "06") {
        topo = {true, false, false, false, 32, 8};
    } else if (suffix == "02" || suffix == "07") {
        topo = {true, true, false, false, 32, 13};
    } else if (suffix == "03" || suffix == "08" || suffix == "30" || suffix == "70") {
        topo = {true, false, true, false, 20, 8};
    } else if (suffix == "04" || suffix == "09" || suffix == "35" || suffix == "71") {
        topo = {true, false, true, false, 32, 8};
    } else if (suffix == "10" || suffix == "41") {
        topo = {true, false, true, false, 20, 8};
    } else if (suffix == "11" || suffix == "42") {
        topo = {true, false, true, true, 20, 8};
    } else if (suffix == "12" || suffix == "43") {
        topo = {true, false, true, false, 32, 8};
    } else if (suffix == "13" || suffix == "44") {
        topo = {true, false, true, true, 32, 8};
    } else if (suffix == "14" || suffix == "48") {
        topo = {true, true, true, false, 32, 13};
    } else if (suffix == "15" || suffix == "49") {
        topo = {true, true, true, true, 32, 13};
    }
    return topo;
}

bool is_high_frequency_telemetry(FrameType type) {
    switch (type) {
    case FrameType::CurrentMeasurement:
    case FrameType::MidEnergy:
    case FrameType::MidVoltage:
    case FrameType::MidFrequency:
    case FrameType::MidPower:
    case FrameType::DlmCurrentMeasurement:
    case FrameType::Pong:
        return true;
    default:
        return false;
    }
}

ParsedFrame parse_frame(std::string_view raw_line) {
    ParsedFrame frame{};
    const std::string_view line = trim_ascii(raw_line);
    frame.raw_line = std::string(line);
    if (line.empty()) {
        return frame;
    }

    // Bare tokens without ':'
    if (line == "pong") {
        frame.type = FrameType::Pong;
        return frame;
    }
    if (line == "RaspberryPi?") {
        frame.type = FrameType::RaspberryPiPrompt;
        return frame;
    }
    if (line == "Unlock") {
        frame.type = FrameType::UnlockAck;
        return frame;
    }
    if (line == "Start") {
        frame.type = FrameType::StartAck;
        return frame;
    }

    const size_t colon = line.find(':');
    if (colon == std::string_view::npos) {
        return frame;
    }

    const std::string_view key = trim_ascii(line.substr(0, colon));
    const std::string_view val = trim_ascii(line.substr(colon + 1));

    if (key == "State") {
        if (val.size() == 1) {
            const ChargerState st = char_to_state(val[0]);
            if (st != ChargerState::Unknown) {
                frame.type = FrameType::State;
                frame.state = st;
            }
        }
        return frame;
    }
    if (key == "E") {
        int code = 0;
        if (parse_int(val, code) && code >= 0 && code <= 9999) {
            frame.type = FrameType::ErrorCode;
            frame.int_value = code;
        }
        return frame;
    }
    if (key == "OCPPStatus") {
        frame.type = FrameType::OcppStatus;
        frame.text_value = std::string(val);
        frame.ocpp_status = parse_ocpp_status(val);
        return frame;
    }
    if (key == "RFIDAF") {
        int code = 0;
        if (parse_int(val, code)) {
            frame.type = FrameType::RfidAuthFeedback;
            frame.int_value = code;
        }
        return frame;
    }
    if (key == "RFIDA") {
        int code = 0;
        if (parse_int(val, code)) {
            frame.type = FrameType::RfidAuthEcho;
            frame.int_value = code;
        }
        return frame;
    }
    if (key == "RFIDIdLP") {
        frame.type = FrameType::RfidIdLpEcho;
        frame.text_value = std::string(val);
        return frame;
    }
    if (key == "RFIDId") {
        frame.type = FrameType::RfidIdEcho;
        frame.text_value = std::string(val);
        return frame;
    }
    if (key == "RFIDE") {
        int v = 0;
        if (parse_int(val, v)) {
            frame.type = FrameType::RfidEnabled;
            frame.int_value = v;
            frame.bool_value = (v != 0);
        }
        return frame;
    }
    if (key == "RFIDUM") {
        int v = 0;
        if (parse_int(val, v)) {
            frame.type = FrameType::RfidUsageMode;
            frame.int_value = v;
            frame.bool_value = (v != 0);
        }
        return frame;
    }
    if (key == "CCCa") {
        int v = 0;
        if (parse_int(val, v)) {
            frame.type = FrameType::CableAmpacity;
            frame.int_value = v;
        }
        return frame;
    }
    if (key == "CCS") {
        int v = 0;
        if (parse_int(val, v)) {
            frame.type = FrameType::HardwareMaxCurrent;
            frame.int_value = v;
        }
        return frame;
    }
    if (key == "CC") {
        int v = 0;
        if (parse_int(val, v)) {
            frame.type = FrameType::CurrentSetpoint;
            frame.int_value = v;
        }
        return frame;
    }
    if (key == "CCEl") {
        int v = 0;
        if (parse_int(val, v)) {
            frame.type = FrameType::EepromCurrentLimit;
            frame.int_value = v;
        }
        return frame;
    }
    if (key == "CAU") {
        int v = 0;
        if (parse_int(val, v)) {
            frame.type = FrameType::ChargeAuth;
            frame.int_value = v;
            frame.bool_value = (v != 0);
        }
        return frame;
    }
    if (key == "T2C") {
        int v = 0;
        if (parse_int(val, v)) {
            frame.type = FrameType::T2sConnectorEnabled;
            frame.int_value = v;
            frame.bool_value = (v != 0);
        }
        return frame;
    }
    if (key == "2PC") {
        int v = 0;
        if (parse_int(val, v)) {
            frame.type = FrameType::DomConnectorEnabled;
            frame.int_value = v;
            frame.bool_value = (v != 0);
        }
        return frame;
    }
    if (key == "CCI") {
        if (parse_phase_currents(val, frame.currents)) {
            frame.type = FrameType::CurrentMeasurement;
        }
        return frame;
    }
    if (key == "DLMCI") {
        if (parse_phase_currents(val, frame.currents)) {
            frame.type = FrameType::DlmCurrentMeasurement;
        }
        return frame;
    }
    if (key == "CPh") {
        if (val == "Mono") {
            frame.type = FrameType::CurrentPhase;
            frame.text_value = "Mono";
            frame.int_value = 1;
        } else if (val == "Tri") {
            frame.type = FrameType::CurrentPhase;
            frame.text_value = "Tri";
            frame.int_value = 3;
        }
        return frame;
    }
    if (key == "Ener") {
        auto parts = split_semicolon(val);
        if (parts.size() >= 4) {
            double wh_imp = 0.0, wh_exp = 0.0, varh_imp = 0.0, varh_exp = 0.0;
            if (parse_double(parts[0], wh_imp) && parse_double(parts[1], wh_exp) && parse_double(parts[2], varh_imp) &&
                parse_double(parts[3], varh_exp)) {
                frame.type = FrameType::MidEnergy;
                frame.mid_energy = {wh_imp, wh_exp, varh_imp, varh_exp};
            }
        }
        return frame;
    }
    if (key == "Volt") {
        auto parts = split_semicolon(val);
        if (parts.size() == 1) {
            double v1 = 0.0;
            if (parse_double(parts[0], v1)) {
                frame.type = FrameType::MidVoltage;
                frame.mid_voltage.v1_V = v1;
                frame.mid_voltage.three_phase = false;
            }
        } else if (parts.size() >= 6) {
            double v1 = 0.0, v2 = 0.0, v3 = 0.0, u12 = 0.0, u23 = 0.0, u31 = 0.0;
            if (parse_double(parts[0], v1) && parse_double(parts[1], v2) && parse_double(parts[2], v3) &&
                parse_double(parts[3], u12) && parse_double(parts[4], u23) && parse_double(parts[5], u31)) {
                frame.type = FrameType::MidVoltage;
                frame.mid_voltage = {v1, v2, v3, u12, u23, u31, true};
            }
        } else if (parts.size() >= 3) {
            double v1 = 0.0, v2 = 0.0, v3 = 0.0;
            if (parse_double(parts[0], v1) && parse_double(parts[1], v2) && parse_double(parts[2], v3)) {
                frame.type = FrameType::MidVoltage;
                frame.mid_voltage = {v1, v2, v3, 0.0, 0.0, 0.0, true};
            }
        }
        return frame;
    }
    if (key == "Freq") {
        double hz = 0.0;
        if (parse_double(val, hz)) {
            frame.type = FrameType::MidFrequency;
            frame.double_value = hz;
        }
        return frame;
    }
    if (key == "MP") {
        auto parts = split_semicolon(val);
        if (parts.size() == 3) {
            double p1 = 0.0, q1 = 0.0, s1 = 0.0;
            if (parse_double(parts[0], p1) && parse_double(parts[1], q1) && parse_double(parts[2], s1)) {
                frame.type = FrameType::MidPower;
                frame.mid_power.p1_W = p1;
                frame.mid_power.q1_var = q1;
                frame.mid_power.s1_VA = s1;
                frame.mid_power.three_phase = false;
            }
        } else if (parts.size() >= 9) {
            double p1 = 0.0, q1 = 0.0, s1 = 0.0;
            double p2 = 0.0, q2 = 0.0, s2 = 0.0;
            double p3 = 0.0, q3 = 0.0, s3 = 0.0;
            if (parse_double(parts[0], p1) && parse_double(parts[1], q1) && parse_double(parts[2], s1) &&
                parse_double(parts[3], p2) && parse_double(parts[4], q2) && parse_double(parts[5], s2) &&
                parse_double(parts[6], p3) && parse_double(parts[7], q3) && parse_double(parts[8], s3)) {
                frame.type = FrameType::MidPower;
                frame.mid_power = {p1, q1, s1, p2, q2, s2, p3, q3, s3, true};
            }
        }
        return frame;
    }
    if (key == "SBF") {
        int v = 0;
        if (parse_int(val, v)) {
            frame.type = FrameType::StopButtonFlag;
            frame.int_value = v;
            frame.bool_value = (v != 0);
        }
        return frame;
    }
    if (key == "WT") {
        // Format: WT:<h>:<m>:<s>:CT:<h>:<m>:<s>:<EVplug|DOMplug>:<HP_W>:<HC_W>:
        auto parts = split_delim(val, ':');
        if (!parts.empty() && parts.back().empty()) {
            parts.pop_back();
        }
        if (parts.size() == 10 && parts[3] == "CT" && (parts[7] == "EVplug" || parts[7] == "DOMplug")) {
            int wt_h = 0, wt_m = 0, wt_s = 0;
            int ct_h = 0, ct_m = 0, ct_s = 0;
            double hp_w = 0.0, hc_w = 0.0;
            if (parse_int(parts[0], wt_h) && parse_int(parts[1], wt_m) && parse_int(parts[2], wt_s) &&
                parse_int(parts[4], ct_h) && parse_int(parts[5], ct_m) && parse_int(parts[6], ct_s) &&
                parse_double(parts[8], hp_w) && parse_double(parts[9], hc_w) && wt_h >= 0 && wt_m >= 0 && wt_m < 60 &&
                wt_s >= 0 && wt_s < 60 && ct_h >= 0 && ct_m >= 0 && ct_m < 60 && ct_s >= 0 && ct_s < 60 &&
                hp_w >= 0.0 && hc_w >= 0.0) {
                const int wait_total = wt_h * 3600 + wt_m * 60 + wt_s;
                const int charge_total = ct_h * 3600 + ct_m * 60 + ct_s;
                frame.type = FrameType::WaitingTime;
                frame.text_value = std::string(parts[7]);
                frame.int_value = wait_total;
                frame.session_summary = {wait_total, charge_total, parts[7] == "DOMplug", hp_w, hc_w};
            }
        }
        return frame;
    }
    if (key == "DIP1" || key == "DIP2" || key == "DIP3" || key == "DIP4") {
        int v = 0;
        if (parse_int(val, v)) {
            frame.type = FrameType::DipSwitch;
            frame.dip_index = key[3] - '0';
            frame.int_value = v;
            frame.bool_value = (v != 0);
        }
        return frame;
    }
    if (key == "Side") {
        int v = 0;
        if (parse_int(val, v)) {
            frame.type = FrameType::Side;
            frame.int_value = v;
            if (v == 48) {
                frame.side = ChargerSide::Left;
            } else if (v == 49) {
                frame.side = ChargerSide::Right;
            }
        }
        return frame;
    }
    if (key == "Reference") {
        frame.type = FrameType::Reference;
        frame.text_value = std::string(val);
        return frame;
    }
    if (key == "SoftwareVersion") {
        frame.type = FrameType::SoftwareVersion;
        frame.text_value = std::string(val);
        return frame;
    }
    if (key == "HardwareVersion") {
        frame.type = FrameType::HardwareVersion;
        frame.text_value = std::string(val);
        return frame;
    }
    if (key == "SerialNumber") {
        frame.type = FrameType::SerialNumber;
        frame.text_value = std::string(val);
        return frame;
    }
    if (key == "FM") {
        int v = 0;
        if (parse_int(val, v)) {
            frame.type = FrameType::FunctioningMode;
            frame.int_value = v;
        }
        return frame;
    }
    if (key == "BT") {
        int v = 0;
        if (parse_int(val, v)) {
            frame.type = FrameType::BluetoothEnabled;
            frame.int_value = v;
            frame.bool_value = (v != 0);
        }
        return frame;
    }
    if (key == "OCPPCTO") {
        int v = 0;
        if (parse_int(val, v)) {
            frame.type = FrameType::OcppConnectionTimeout;
            frame.int_value = v;
        }
        return frame;
    }
    if (key == "OCPPPAC") {
        int v = 0;
        if (parse_int(val, v)) {
            frame.type = FrameType::OcppFrontButton;
            frame.int_value = v;
            frame.bool_value = (v != 0);
        }
        return frame;
    }
    if (key == "ModbusEMA") {
        int v = 0;
        if (parse_int(val, v)) {
            frame.type = FrameType::ModbusExternalMeter;
            frame.int_value = v;
            frame.bool_value = (v != 0);
        }
        return frame;
    }
    if (key == "ModbusDLMA") {
        int v = 0;
        if (parse_int(val, v)) {
            frame.type = FrameType::ModbusDlmMeter;
            frame.int_value = v;
            frame.bool_value = (v != 0);
        }
        return frame;
    }
    if (key == "ModbusB") {
        int v = 0;
        if (parse_int(val, v)) {
            frame.type = FrameType::ModbusBaudIndex;
            frame.int_value = v;
        }
        return frame;
    }
    if (key == "ModbusP") {
        int v = 0;
        if (parse_int(val, v)) {
            frame.type = FrameType::ModbusParityMode;
            frame.int_value = v;
        }
        return frame;
    }
    if (key == "CP") {
        int v = 0;
        if (parse_int(val, v)) {
            frame.type = FrameType::ControlPilotVoltage;
            frame.int_value = v;
        }
        return frame;
    }
    if (key == "PP") {
        int v = 0;
        if (parse_int(val, v)) {
            frame.type = FrameType::ProximityPilotAmpacity;
            frame.int_value = v;
        }
        return frame;
    }
    if (key == "DOM") {
        int v = 0;
        if (parse_int(val, v)) {
            frame.type = FrameType::DomesticSocketState;
            frame.int_value = v;
            frame.bool_value = (v != 0);
        }
        return frame;
    }
    if (key == "Initialized") {
        frame.type = FrameType::Initialized;
        frame.text_value = std::string(val);
        return frame;
    }
    if (key == "Default") {
        frame.type = FrameType::DefaultError;
        frame.text_value = std::string(val);
        return frame;
    }

    return frame;
}

std::string format_set_current(int amps, int min_safe_A, int max_ccs_A) {
    const int lower = std::max(min_safe_A, 8);
    const int upper = std::max(lower, std::min(max_ccs_A, 32));
    const int clamped = std::clamp(amps, lower, upper);
    char buf[16];
    std::snprintf(buf, sizeof(buf), "CC:%02d", clamped);
    return std::string(buf);
}

std::string format_eeprom_current_limit(int amps) {
    const int clamped = std::clamp(amps, 8, 32);
    char buf[16];
    std::snprintf(buf, sizeof(buf), "CCEl:%02d", clamped);
    return std::string(buf);
}

std::optional<int> duty_cycle_to_current_A(double duty_percent, int min_safe_A, int max_ccs_A) {
    if (!std::isfinite(duty_percent) || duty_percent < 8.0 || duty_percent > 97.0) {
        return std::nullopt;
    }
    double raw_amps = 0.0;
    if (duty_percent <= 85.0) {
        raw_amps = duty_percent * 0.6;
    } else {
        raw_amps = (duty_percent - 64.0) * 2.5;
    }
    const int rounded = static_cast<int>(std::floor(raw_amps + 0.05));
    const int lower = std::max(min_safe_A, 8);
    const int upper = std::max(lower, std::min(max_ccs_A, 32));
    return std::clamp(rounded, lower, upper);
}

std::string format_ocpp_connection_timeout(int timeout_seconds) {
    const int clamped_s = std::clamp(timeout_seconds, 10, 300);
    return "OCPPCTO:" + std::to_string(clamped_s * 1000);
}

std::string format_rfid_auth(int code) {
    const int clamped = std::clamp(code, 0, 5);
    return "RFIDA:" + std::to_string(clamped);
}

std::string format_rfid_id_lp(std::string_view uid) {
    return "RFIDIdLP:" + sanitize_uid(uid);
}

std::string format_rfid_id(std::string_view uid) {
    return "RFIDId:" + sanitize_uid(uid);
}

std::string format_modbus_ema(bool enabled) {
    return enabled ? "ModbusEMA:1" : "ModbusEMA:0";
}

std::string format_modbus_dlma(bool enabled) {
    return enabled ? "ModbusDLMA:1" : "ModbusDLMA:0";
}

std::string format_modbus_baud_index(ModbusBaudRate baud) {
    if (baud == ModbusBaudRate::Auto) {
        return {};
    }
    return "ModbusB:" + std::to_string(static_cast<int>(baud));
}

std::string format_modbus_parity(ModbusParity parity) {
    if (parity == ModbusParity::Auto) {
        return {};
    }
    return "ModbusP:" + std::to_string(static_cast<int>(parity));
}

} // namespace greenup
