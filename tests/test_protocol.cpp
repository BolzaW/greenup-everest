// SPDX-License-Identifier: Apache-2.0

#include "GreenupProtocol.hpp"

#include <gtest/gtest.h>

namespace greenup {
namespace {

TEST(GreenupProtocolTest, ParsesAllTwentySixStates) {
    for (char c = 'A'; c <= 'Z'; ++c) {
        const std::string line = std::string("State:") + c + "\r\n";
        const ParsedFrame frame = parse_frame(line);
        EXPECT_EQ(frame.type, FrameType::State);
        EXPECT_EQ(frame.state, char_to_state(c));
        EXPECT_EQ(state_to_string(frame.state), std::string(1, c));
    }
    EXPECT_EQ(parse_frame("State:a").type, FrameType::Unknown);
    EXPECT_EQ(parse_frame("State:AB").type, FrameType::Unknown);
    EXPECT_EQ(state_to_string(ChargerState::Disconnected), "DISCONNECTED");
}

TEST(GreenupProtocolTest, DecodesProductReferences) {
    // 1P 20A without 2P+T
    auto t00 = decode_product_reference("059000");
    EXPECT_TRUE(t00.valid);
    EXPECT_FALSE(t00.three_phase);
    EXPECT_FALSE(t00.has_domestic_socket);
    EXPECT_FALSE(t00.is_dual_point);
    EXPECT_EQ(t00.max_rated_A, 20);
    EXPECT_EQ(t00.min_safe_A, 8);

    // 3P 32A without 2P+T
    auto t07 = decode_product_reference("059007");
    EXPECT_TRUE(t07.valid);
    EXPECT_TRUE(t07.three_phase);
    EXPECT_FALSE(t07.has_domestic_socket);
    EXPECT_EQ(t07.max_rated_A, 32);
    EXPECT_EQ(t07.min_safe_A, 13);

    // 1P 32A Metal Pro 2-point with 2P+T
    auto t44 = decode_product_reference("059044");
    EXPECT_TRUE(t44.valid);
    EXPECT_FALSE(t44.three_phase);
    EXPECT_TRUE(t44.has_domestic_socket);
    EXPECT_TRUE(t44.is_dual_point);
    EXPECT_EQ(t44.max_rated_A, 32);
    EXPECT_EQ(t44.min_safe_A, 8);

    // 3P 32A Metal Pro 2-point with 2P+T
    auto t49 = decode_product_reference("059049");
    EXPECT_TRUE(t49.valid);
    EXPECT_TRUE(t49.three_phase);
    EXPECT_TRUE(t49.has_domestic_socket);
    EXPECT_TRUE(t49.is_dual_point);
    EXPECT_EQ(t49.max_rated_A, 32);
    EXPECT_EQ(t49.min_safe_A, 13);

    // Unknown / malformed
    EXPECT_FALSE(decode_product_reference("123").valid);
    EXPECT_FALSE(decode_product_reference("059099").valid);
}

TEST(GreenupProtocolTest, FormatsStrictTwoDigitCurrentWithSafetyFloors) {
    // Below 10 A MUST be zero-padded (`CC:08`, never `CC:8`)
    EXPECT_EQ(format_set_current(8, 8, 32), "CC:08");
    EXPECT_EQ(format_set_current(6, 8, 32), "CC:08");
    // Hard 8A single-phase floor even if caller passes 6 or 7
    EXPECT_EQ(format_set_current(6, 7, 32), "CC:08");
    EXPECT_EQ(format_set_current(6, 6, 32), "CC:08");
    // Three-phase 13A floor
    EXPECT_EQ(format_set_current(10, 13, 32), "CC:13");
    // Upper clamp to hardware CCS
    EXPECT_EQ(format_set_current(32, 8, 20), "CC:20");
    EXPECT_EQ(format_set_current(40, 8, 32), "CC:32");
}

TEST(GreenupProtocolTest, ConvertsIec61851DutyCycleToCurrent) {
    // 5% HLC probe ignored
    EXPECT_FALSE(duty_cycle_to_current_A(5.0, 8, 32).has_value());
    EXPECT_FALSE(duty_cycle_to_current_A(7.9, 8, 32).has_value());
    EXPECT_FALSE(duty_cycle_to_current_A(98.0, 8, 32).has_value());

    // 13.33% -> 8A
    EXPECT_EQ(duty_cycle_to_current_A(13.33, 8, 32), 8);
    // 26.67% -> 16A
    EXPECT_EQ(duty_cycle_to_current_A(26.67, 8, 32), 16);
    // 53.33% -> 32A
    EXPECT_EQ(duty_cycle_to_current_A(53.33, 8, 32), 32);
    // Upper branch (>85%) clamped to CCS
    EXPECT_EQ(duty_cycle_to_current_A(90.0, 8, 32), 32);
    // Three-phase floor
    EXPECT_EQ(duty_cycle_to_current_A(16.67, 13, 32), 13);
}

TEST(GreenupProtocolTest, ParsesErrorOcppRfidAndIdentityFrames) {
    auto err = parse_frame("E:0015");
    EXPECT_EQ(err.type, FrameType::ErrorCode);
    EXPECT_EQ(err.int_value, 15);

    auto prep_t2s = parse_frame("OCPPStatus:Preparing-T2S");
    EXPECT_EQ(prep_t2s.type, FrameType::OcppStatus);
    EXPECT_EQ(prep_t2s.ocpp_status, OcppStatusKind::PreparingT2S);

    auto prep_dom = parse_frame("OCPPStatus:Preparing-DOM");
    EXPECT_EQ(prep_dom.type, FrameType::OcppStatus);
    EXPECT_EQ(prep_dom.ocpp_status, OcppStatusKind::PreparingDOM);

    auto avail = parse_frame("OCPPStatus:Available");
    EXPECT_EQ(avail.type, FrameType::OcppStatus);
    EXPECT_EQ(avail.ocpp_status, OcppStatusKind::Available);

    auto side_r = parse_frame("Side:49");
    EXPECT_EQ(side_r.type, FrameType::Side);
    EXPECT_EQ(side_r.side, ChargerSide::Right);
    EXPECT_TRUE(side_matches_filter(side_r.side, TargetSideFilter::Right));
    EXPECT_FALSE(side_matches_filter(side_r.side, TargetSideFilter::Left));

    auto side_l = parse_frame("Side:48");
    EXPECT_EQ(side_l.type, FrameType::Side);
    EXPECT_EQ(side_l.side, ChargerSide::Left);

    EXPECT_EQ(parse_frame("Unlock").type, FrameType::UnlockAck);
    EXPECT_EQ(parse_frame("Start").type, FrameType::StartAck);
    EXPECT_EQ(parse_frame("pong").type, FrameType::Pong);
    EXPECT_EQ(parse_frame("RaspberryPi?").type, FrameType::RaspberryPiPrompt);
}

TEST(GreenupProtocolTest, ParsesTelemetryAndMidFramesAndClassifiesLogHygiene) {
    auto cci_3p = parse_frame("CCI:15.90;15.85;15.80");
    EXPECT_EQ(cci_3p.type, FrameType::CurrentMeasurement);
    EXPECT_EQ(cci_3p.currents.phase_count, 3);
    EXPECT_NEAR(cci_3p.currents.l1_A, 15.90, 1e-6);
    EXPECT_NEAR(cci_3p.currents.l2_A, 15.85, 1e-6);
    EXPECT_NEAR(cci_3p.currents.l3_A, 15.80, 1e-6);
    EXPECT_TRUE(is_high_frequency_telemetry(cci_3p.type));

    auto ener = parse_frame("Ener:12345.6;1.2;234.5;0.0");
    EXPECT_EQ(ener.type, FrameType::MidEnergy);
    EXPECT_NEAR(ener.mid_energy.wh_import, 12345.6, 1e-6);
    EXPECT_NEAR(ener.mid_energy.wh_export, 1.2, 1e-6);
    EXPECT_NEAR(ener.mid_energy.varh_import, 234.5, 1e-6);
    EXPECT_TRUE(is_high_frequency_telemetry(ener.type));

    auto volt_3p = parse_frame("Volt:230.1;231.2;229.8;400.1;401.2;399.5");
    EXPECT_EQ(volt_3p.type, FrameType::MidVoltage);
    EXPECT_TRUE(volt_3p.mid_voltage.three_phase);
    EXPECT_NEAR(volt_3p.mid_voltage.v2_V, 231.2, 1e-6);
    EXPECT_NEAR(volt_3p.mid_voltage.u12_V, 400.1, 1e-6);
    EXPECT_TRUE(is_high_frequency_telemetry(volt_3p.type));

    auto mp_1p = parse_frame("MP:3680.5;12.0;3680.6");
    EXPECT_EQ(mp_1p.type, FrameType::MidPower);
    EXPECT_FALSE(mp_1p.mid_power.three_phase);
    EXPECT_NEAR(mp_1p.mid_power.p1_W, 3680.5, 1e-6);
    EXPECT_TRUE(is_high_frequency_telemetry(mp_1p.type));

    auto dlm = parse_frame("DLMCI:24.5;10.0;12.3");
    EXPECT_EQ(dlm.type, FrameType::DlmCurrentMeasurement);
    EXPECT_NEAR(dlm.currents.l3_A, 12.3, 1e-6);
    EXPECT_TRUE(is_high_frequency_telemetry(dlm.type));

    EXPECT_TRUE(is_high_frequency_telemetry(FrameType::Pong));
    EXPECT_FALSE(is_high_frequency_telemetry(FrameType::State));
    EXPECT_FALSE(is_high_frequency_telemetry(FrameType::ErrorCode));
}

TEST(GreenupProtocolTest, ParsesChargePhaseAndSessionSummaryFrames) {
    auto cph_mono = parse_frame("CPh:Mono\r\n");
    EXPECT_EQ(cph_mono.type, FrameType::CurrentPhase);
    EXPECT_EQ(cph_mono.text_value, "Mono");
    EXPECT_EQ(cph_mono.int_value, 1);
    EXPECT_FALSE(is_high_frequency_telemetry(cph_mono.type));

    auto cph_tri = parse_frame("CPh:Tri");
    EXPECT_EQ(cph_tri.type, FrameType::CurrentPhase);
    EXPECT_EQ(cph_tri.text_value, "Tri");
    EXPECT_EQ(cph_tri.int_value, 3);

    // Legacy numeric / invalid values must be rejected
    EXPECT_EQ(parse_frame("CPh:1").type, FrameType::Unknown);
    EXPECT_EQ(parse_frame("CPh:Dual").type, FrameType::Unknown);
    EXPECT_EQ(parse_frame("CPh:").type, FrameType::Unknown);

    // Real HIL capture from 0 580 01 (2026-12-22)
    auto wt_ev = parse_frame("WT:0:1:43:CT:0:3:1:EVplug:3089.62:0.00:\r\n");
    EXPECT_EQ(wt_ev.type, FrameType::WaitingTime);
    EXPECT_EQ(wt_ev.text_value, "EVplug");
    EXPECT_EQ(wt_ev.int_value, 103);
    EXPECT_EQ(wt_ev.session_summary.waiting_time_s, 103);
    EXPECT_EQ(wt_ev.session_summary.charging_time_s, 181);
    EXPECT_FALSE(wt_ev.session_summary.is_domestic);
    EXPECT_NEAR(wt_ev.session_summary.hp_power_W, 3089.62, 1e-6);
    EXPECT_NEAR(wt_ev.session_summary.hc_power_W, 0.0, 1e-6);
    EXPECT_FALSE(is_high_frequency_telemetry(wt_ev.type));

    // DOMplug without trailing colon and with non-zero HP/HC
    auto wt_dom = parse_frame("WT:0:0:5:CT:1:2:3:DOMplug:1200.50:2300.25");
    EXPECT_EQ(wt_dom.type, FrameType::WaitingTime);
    EXPECT_EQ(wt_dom.text_value, "DOMplug");
    EXPECT_EQ(wt_dom.session_summary.waiting_time_s, 5);
    EXPECT_EQ(wt_dom.session_summary.charging_time_s, 3723);
    EXPECT_TRUE(wt_dom.session_summary.is_domestic);
    EXPECT_NEAR(wt_dom.session_summary.hp_power_W, 1200.50, 1e-6);
    EXPECT_NEAR(wt_dom.session_summary.hc_power_W, 2300.25, 1e-6);

    // Legacy integer-only / malformed WT frames must be rejected
    EXPECT_EQ(parse_frame("WT:123").type, FrameType::Unknown);
    EXPECT_EQ(parse_frame("WT:0:1:43:BAD:0:3:1:EVplug:3089.62:0.00:").type, FrameType::Unknown);
    EXPECT_EQ(parse_frame("WT:0:60:0:CT:0:3:1:EVplug:3089.62:0.00:").type, FrameType::Unknown);
    EXPECT_EQ(parse_frame("WT:0:1:43:CT:0:3:60:EVplug:3089.62:0.00:").type, FrameType::Unknown);
    EXPECT_EQ(parse_frame("WT:-1:0:0:CT:0:3:1:EVplug:3089.62:0.00:").type, FrameType::Unknown);
    EXPECT_EQ(parse_frame("WT:0:1:43:CT:0:3:1:Other:3089.62:0.00:").type, FrameType::Unknown);
    EXPECT_EQ(parse_frame("WT:0:1:43:CT:0:3:1:EVplug:-5.0:0.00:").type, FrameType::Unknown);
    EXPECT_EQ(parse_frame("WT:0:1:43:CT:0:3:1:EVplug:abc:0.00:").type, FrameType::Unknown);
}

TEST(GreenupProtocolTest, SanitizesRfidUidsAndFormatsCommands) {
    EXPECT_EQ(format_rfid_id_lp("04a1b2c3\r\n"), "RFIDIdLP:04A1B2C3");
    EXPECT_EQ(format_rfid_id("dead-beef "), "RFIDId:DEAD-BEEF");
    // Short UIDs (< 4 chars) are left-padded with '0' so the ATmega never rejects them (< 3 chars)
    EXPECT_EQ(format_rfid_id_lp("1"), "RFIDIdLP:0001");
    EXPECT_EQ(format_rfid_id("ab"), "RFIDId:00AB");
    EXPECT_EQ(format_rfid_id(""), "RFIDId:0000");
    EXPECT_EQ(format_ocpp_connection_timeout(30), "OCPPCTO:30000");
    EXPECT_EQ(format_ocpp_connection_timeout(5), "OCPPCTO:10000");
    EXPECT_EQ(format_modbus_ema(true), "ModbusEMA:1");
    EXPECT_EQ(format_modbus_dlma(false), "ModbusDLMA:0");
}

TEST(GreenupProtocolTest, ParsesStandaloneOcppPreparingStatus) {
    auto preparing = parse_frame("OCPPStatus:Preparing");
    EXPECT_EQ(preparing.type, FrameType::OcppStatus);
    EXPECT_EQ(preparing.ocpp_status, OcppStatusKind::Preparing);

    auto prep_t2s = parse_frame("OCPPStatus:Preparing-T2S");
    EXPECT_EQ(prep_t2s.type, FrameType::OcppStatus);
    EXPECT_EQ(prep_t2s.ocpp_status, OcppStatusKind::PreparingT2S);

    auto prep_dom = parse_frame("OCPPStatus:Preparing-DOM");
    EXPECT_EQ(prep_dom.type, FrameType::OcppStatus);
    EXPECT_EQ(prep_dom.ocpp_status, OcppStatusKind::PreparingDOM);
}

TEST(GreenupProtocolTest, ParsesAndFormatsOcppFrontButtonAndRs485Params) {
    auto pac_stop = parse_frame("OCPPPAC:0");
    EXPECT_EQ(pac_stop.type, FrameType::OcppFrontButton);
    EXPECT_FALSE(pac_stop.bool_value);
    EXPECT_EQ(pac_stop.int_value, 0);

    auto pac_idle = parse_frame("OCPPPAC:1");
    EXPECT_EQ(pac_idle.type, FrameType::OcppFrontButton);
    EXPECT_TRUE(pac_idle.bool_value);
    EXPECT_EQ(pac_idle.int_value, 1);

    auto baud = parse_frame("ModbusB:4");
    EXPECT_EQ(baud.type, FrameType::ModbusBaudIndex);
    EXPECT_EQ(baud.int_value, 4);

    auto parity = parse_frame("ModbusP:2");
    EXPECT_EQ(parity.type, FrameType::ModbusParityMode);
    EXPECT_EQ(parity.int_value, 2);

    EXPECT_EQ(parse_modbus_baud_rate("auto"), ModbusBaudRate::Auto);
    EXPECT_EQ(parse_modbus_baud_rate("9600"), ModbusBaudRate::Baud9600);
    EXPECT_EQ(parse_modbus_baud_rate("19200"), ModbusBaudRate::Baud19200);
    EXPECT_EQ(parse_modbus_baud_rate("115200"), ModbusBaudRate::Baud115200);
    EXPECT_EQ(parse_modbus_baud_rate("invalid"), ModbusBaudRate::Auto);

    EXPECT_EQ(parse_modbus_parity("auto"), ModbusParity::Auto);
    EXPECT_EQ(parse_modbus_parity("none"), ModbusParity::None);
    EXPECT_EQ(parse_modbus_parity("even"), ModbusParity::Even);
    EXPECT_EQ(parse_modbus_parity("odd"), ModbusParity::Odd);
    EXPECT_EQ(parse_modbus_parity("invalid"), ModbusParity::Auto);

    EXPECT_EQ(format_modbus_baud_index(ModbusBaudRate::Auto), "");
    EXPECT_EQ(format_modbus_baud_index(ModbusBaudRate::Baud9600), "ModbusB:3");
    EXPECT_EQ(format_modbus_baud_index(ModbusBaudRate::Baud19200), "ModbusB:4");
    EXPECT_EQ(format_modbus_parity(ModbusParity::Auto), "");
    EXPECT_EQ(format_modbus_parity(ModbusParity::None), "ModbusP:0");
    EXPECT_EQ(format_modbus_parity(ModbusParity::Even), "ModbusP:1");
    EXPECT_EQ(format_modbus_parity(ModbusParity::Odd), "ModbusP:2");
}

} // namespace
} // namespace greenup
