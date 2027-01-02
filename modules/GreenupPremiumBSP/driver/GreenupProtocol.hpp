// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace greenup {

/// ATmega2560 firmware state machine letters (A..Z) plus internal sentinels.
enum class ChargerState : uint8_t {
    A = 'A',
    B = 'B',
    C = 'C',
    D = 'D',
    E = 'E',
    F = 'F',
    G = 'G',
    H = 'H',
    I = 'I',
    J = 'J',
    K = 'K',
    L = 'L',
    M = 'M',
    N = 'N',
    O = 'O',
    P = 'P',
    Q = 'Q',
    R = 'R',
    S = 'S',
    T = 'T',
    U = 'U',
    V = 'V',
    W = 'W',
    X = 'X',
    Y = 'Y',
    Z = 'Z',
    Unknown = 0,
    Disconnected = 1,
};

/// Dual-point charger side reported by `Side?` (`49` = Right, `48` = Left).
enum class ChargerSide : uint8_t {
    Unknown = 0,
    Left = 48,  ///< ASCII '0' — Left side (OCPP connectors 3/4)
    Right = 49, ///< ASCII '1' — Right side (OCPP connectors 1/2)
};

/// Target side filter from module configuration.
enum class TargetSideFilter : uint8_t {
    Auto = 0,
    Right = 1,
    Left = 2,
};

/// External RS485 MID/DLM meter provisioning mode.
enum class ModbusMeterMode : uint8_t {
    Auto = 0,     ///< Read-only auto-detect (`ModbusEMA?` / `ModbusDLMA?`)
    Disabled = 1, ///< Enforce `ModbusEMA:0` + `ModbusDLMA:0`
    MidMeter = 2, ///< Enforce `ModbusEMA:1` + `ModbusDLMA:0` (billing MID)
    DlmMeter = 3, ///< Enforce `ModbusEMA:1` + `ModbusDLMA:1` (grid DLM)
};

/// Optional RS485 baud rate index for ATmega `ModbusB` (`Auto` leaves EEPROM untouched).
enum class ModbusBaudRate : int8_t {
    Auto = -1,
    Baud1200 = 0,
    Baud2400 = 1,
    Baud4800 = 2,
    Baud9600 = 3,
    Baud19200 = 4,
    Baud28800 = 5,
    Baud38400 = 6,
    Baud57600 = 7,
    Baud115200 = 8,
};

/// Optional RS485 parity mode for ATmega `ModbusP` (`Auto` leaves EEPROM untouched).
enum class ModbusParity : int8_t {
    Auto = -1,
    None = 0,
    Even = 1,
    Odd = 2,
};

/// Domestic 2P+T socket handling mode.
enum class DomSocketMode : uint8_t {
    Disabled = 0,  ///< Enforce `2PCNOK`
    Evse = 1,      ///< Enforce `2PCOK` and supervise as secondary EVSE
    Unmanaged = 2, ///< Enforce `2PCOK` without secondary EVSE supervision
};

/// Parsed value of `OCPPStatus:<value>` frames emitted in FM:6.
enum class OcppStatusKind : uint8_t {
    Unknown = 0,
    Available,
    Preparing,
    PreparingT2S,
    PreparingDOM,
    Charging,
    SuspendedEV,
    SuspendedEVSE,
    Finishing,
    Faulted,
    Unavailable,
};

/// Hardware topology decoded from the `Reference?` frame.
struct ProductTopology {
    bool valid{false};
    bool three_phase{false};
    bool has_domestic_socket{false};
    bool is_dual_point{false};
    int max_rated_A{32};
    int min_safe_A{8};
};

/// Current measurement (`CCI:` or `DLMCI:`).
struct PhaseCurrents {
    double l1_A{0.0};
    double l2_A{0.0};
    double l3_A{0.0};
    int phase_count{1};
};

/// External MID RS485 energy registers (`Ener:<Wh_imp>;<Wh_exp>;<varh_imp>;<varh_exp>`).
struct MidEnergyReading {
    double wh_import{0.0};
    double wh_export{0.0};
    double varh_import{0.0};
    double varh_export{0.0};
};

/// External MID RS485 voltages (`Volt:<V1>` or `<V1>;<V2>;<V3>;<U12>;<U23>;<U31>`).
struct MidVoltageReading {
    double v1_V{0.0};
    double v2_V{0.0};
    double v3_V{0.0};
    double u12_V{0.0};
    double u23_V{0.0};
    double u31_V{0.0};
    bool three_phase{false};
};

/// External MID RS485 active/reactive/apparent powers (`MP:`).
struct MidPowerReading {
    double p1_W{0.0};
    double q1_var{0.0};
    double s1_VA{0.0};
    double p2_W{0.0};
    double q2_var{0.0};
    double s2_VA{0.0};
    double p3_W{0.0};
    double q3_var{0.0};
    double s3_VA{0.0};
    bool three_phase{false};
};

/// End-of-session summary ticket (`WT:<h>:<m>:<s>:CT:<h>:<m>:<s>:<EVplug|DOMplug>:<HP_W>:<HC_W>:`).
struct SessionSummary {
    int waiting_time_s{0};
    int charging_time_s{0};
    bool is_domestic{false};
    double hp_power_W{0.0};
    double hc_power_W{0.0};
};

/// Discriminator for all recognized ATmega2560 RX frames.
enum class FrameType : uint8_t {
    Unknown = 0,
    State,
    ErrorCode,
    OcppStatus,
    RfidAuthFeedback,
    RfidAuthEcho,
    RfidIdLpEcho,
    RfidIdEcho,
    RfidEnabled,
    RfidUsageMode,
    UnlockAck,
    StartAck,
    CableAmpacity,
    HardwareMaxCurrent,
    CurrentSetpoint,
    EepromCurrentLimit,
    ChargeAuth,
    T2sConnectorEnabled,
    DomConnectorEnabled,
    CurrentMeasurement,
    CurrentPhase,
    MidEnergy,
    MidVoltage,
    MidFrequency,
    MidPower,
    DlmCurrentMeasurement,
    StopButtonFlag,
    WaitingTime,
    DipSwitch,
    Side,
    Reference,
    SoftwareVersion,
    HardwareVersion,
    SerialNumber,
    FunctioningMode,
    BluetoothEnabled,
    OcppConnectionTimeout,
    OcppFrontButton,
    ModbusExternalMeter,
    ModbusDlmMeter,
    ModbusBaudIndex,
    ModbusParityMode,
    ControlPilotVoltage,
    ProximityPilotAmpacity,
    DomesticSocketState,
    Pong,
    RaspberryPiPrompt,
    Initialized,
    DefaultError,
};

/// Parsed representation of one ASCII line received from the ATmega2560.
struct ParsedFrame {
    FrameType type{FrameType::Unknown};
    std::string raw_line;
    std::string text_value;

    ChargerState state{ChargerState::Unknown};
    ChargerSide side{ChargerSide::Unknown};
    OcppStatusKind ocpp_status{OcppStatusKind::Unknown};

    int int_value{0};
    int dip_index{0}; ///< 1..4 for `FrameType::DipSwitch`
    bool bool_value{false};
    double double_value{0.0};

    PhaseCurrents currents{};
    MidEnergyReading mid_energy{};
    MidVoltageReading mid_voltage{};
    MidPowerReading mid_power{};
    SessionSummary session_summary{};
};

/// 7-byte binary sequence to exit the ATmega2560 bootloader.
inline constexpr std::array<uint8_t, 7> kBootloaderExitSequence = {0x1B, 0x01, 0x00, 0x01, 0x0E, 0x11, 0x04};

/// ESC byte emitted when the ATmega2560 is stuck in its bootloader.
inline constexpr uint8_t kBootloaderEscByte = 0x1B;

/// Official Pro `FM:6` command constants (no `\r` suffix; transport appends `\r`).
/// Note: `CAU?` (mutates charge authorization when T2S/DOM flags diverge) and `OCPPPS?` are intentionally omitted.
namespace cmd {
inline constexpr std::string_view kRaspberryPiModeOk = "RaspberryPiModeOK";
inline constexpr std::string_view kSoftwareVersionQuery = "SoftwareVersion?";
inline constexpr std::string_view kHardwareVersionQuery = "HardwareVersion?";
inline constexpr std::string_view kReferenceQuery = "Reference?";
inline constexpr std::string_view kSerialNumberQuery = "SerialNumber?";
inline constexpr std::string_view kSideQuery = "Side?";
inline constexpr std::string_view kHardwareMaxCurrentQuery = "CCS?";
inline constexpr std::string_view kEepromCurrentLimitQuery = "CCEl?";
inline constexpr std::string_view kModbusEmaQuery = "ModbusEMA?";
inline constexpr std::string_view kModbusDlmaQuery = "ModbusDLMA?";
inline constexpr std::string_view kModbusBaudQuery = "ModbusB?";
inline constexpr std::string_view kModbusParityQuery = "ModbusP?";
inline constexpr std::string_view kFunctioningModeQuery = "FM?";
inline constexpr std::string_view kFunctioningModeOcpp = "FM:6";
inline constexpr std::string_view kBluetoothQuery = "BT?";
inline constexpr std::string_view kBluetoothDisable = "BTNOK";
inline constexpr std::string_view kRfidEnableQuery = "RFIDE?";
inline constexpr std::string_view kRfidEnableOk = "RFIDEOK";
inline constexpr std::string_view kRfidUsageModeQuery = "RFIDUM?";
inline constexpr std::string_view kRfidUsageModeOk = "RFIDUMOK";
inline constexpr std::string_view kOcppPacOk = "OCPPPACOK";
inline constexpr std::string_view kOcppPacNok = "OCPPPACNOK";
inline constexpr std::string_view kT2sEnableOk = "T2COK";
inline constexpr std::string_view kT2sDisable = "T2CNOK";
inline constexpr std::string_view kDomEnableOk = "2PCOK";
inline constexpr std::string_view kDomDisable = "2PCNOK";
inline constexpr std::string_view kChargeAuthOk = "CAUOK";
inline constexpr std::string_view kChargeAuthNok = "CAUNOK";
inline constexpr std::string_view kUnlock = "Unlock";
inline constexpr std::string_view kReset = "Reset";
inline constexpr std::string_view kErrorQuery = "E?";
inline constexpr std::string_view kStateQuery = "State?";
inline constexpr std::string_view kPpQuery = "PP?";
inline constexpr std::string_view kCpQuery = "CP?";
inline constexpr std::string_view kDomQuery = "DOM?";
inline constexpr std::string_view kPing = "ping";
} // namespace cmd

/// Converts a `ChargerState` to a printable label (`"A"`..`"Z"`, `"UNKNOWN"`, `"DISCONNECTED"`).
std::string_view state_to_string(ChargerState state);

/// Parses a single state letter (`'A'..'Z'`).
ChargerState char_to_state(char c);

/// Converts a `ChargerSide` to `"right"`, `"left"`, or `"unknown"`.
std::string_view side_to_string(ChargerSide side);

/// Parses a config string (`"auto"`, `"right"`, `"left"`).
TargetSideFilter parse_target_side_filter(std::string_view value);

/// Parses a config string (`"auto"`, `"disabled"`, `"mid_meter"`, `"dlm_meter"`).
ModbusMeterMode parse_modbus_meter_mode(std::string_view value);

/// Parses a config string (`"auto"`, `"1200"`, `"2400"`, ..., `"115200"`).
ModbusBaudRate parse_modbus_baud_rate(std::string_view value);

/// Parses a config string (`"auto"`, `"none"`, `"even"`, `"odd"`).
ModbusParity parse_modbus_parity(std::string_view value);

/// Parses a config string (`"disabled"`, `"evse"`, `"unmanaged"`).
DomSocketMode parse_dom_socket_mode(std::string_view value);

/// Returns true if `side` matches the configured `filter`.
bool side_matches_filter(ChargerSide side, TargetSideFilter filter);

/// Decodes the 6-digit Legrand product `Reference?` into hardware topology & safety floors.
ProductTopology decode_product_reference(std::string_view reference);

/// Returns true for 1 Hz telemetry / keepalive frames that must only be logged at DEBUG/VERBOSE.
bool is_high_frequency_telemetry(FrameType type);

/// Parses one trimmed or untrimmed ASCII line received from the ATmega2560.
ParsedFrame parse_frame(std::string_view raw_line);

/// Clamps `amps` to `[max(min_safe_A, 8), min(max_ccs_A, 32)]` and formats strictly as `CC:%02d`.
std::string format_set_current(int amps, int min_safe_A, int max_ccs_A);

/// Clamps `amps` to `[8, 32]` and formats strictly as `CCEl:%02d`.
std::string format_eeprom_current_limit(int amps);

/// Converts an IEC 61851-1 PWM duty cycle (percent) to a clamped integer current in Amperes.
/// Returns `std::nullopt` for out-of-range duties (`< 8.0%` such as 5% HLC probe, or `> 97.0%`).
std::optional<int> duty_cycle_to_current_A(double duty_percent, int min_safe_A, int max_ccs_A);

/// Formats `OCPPCTO:<ms>` from seconds (clamped to `[10, 300]` seconds).
std::string format_ocpp_connection_timeout(int timeout_seconds);

/// Formats `RFIDA:<code>` (`0..5`).
std::string format_rfid_auth(int code);

/// Formats `RFIDIdLP:<sanitized_uid>`.
std::string format_rfid_id_lp(std::string_view uid);

/// Formats `RFIDId:<sanitized_uid>`.
std::string format_rfid_id(std::string_view uid);

/// Formats `ModbusEMA:<0|1>`.
std::string format_modbus_ema(bool enabled);

/// Formats `ModbusDLMA:<0|1>`.
std::string format_modbus_dlma(bool enabled);

/// Formats `ModbusB:<0..8>` (returns empty string for `Auto`).
std::string format_modbus_baud_index(ModbusBaudRate baud);

/// Formats `ModbusP:<0..2>` (returns empty string for `Auto`).
std::string format_modbus_parity(ModbusParity parity);

} // namespace greenup
