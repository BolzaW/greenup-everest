#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""E2E tests for dual-point swapped-sides + bootloader + MID/DLM + hardware faults + USB/reboot resilience."""

import os
import sys
import time
import unittest

REPO_ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
if REPO_ROOT not in sys.path:
    sys.path.insert(0, REPO_ROOT)

from tests.e2e.sim_env import SimEnvironment  # noqa: E402


class DualMidDlmFaultsResilienceE2ETest(unittest.TestCase):
    def test_dual_point_swapped_sides_bootloader_dlm_and_concurrent_sessions(self):
        """Dual 058049 with swapped ttyUSB0/1 + bootloader + FM:1->FM:6 + dlm_meter + isolated Right/Left charges."""
        with SimEnvironment(
            profile="dual",
            model="058049",
            swap_sides=True,
            bootloader=True,
            initial_fm=1,
            mid=True,
            dlm=True,
            modbus_meter_mode="dlm_meter",
            dom_socket_mode="evse",
            no_rfid=True,
            extra_ocpp_config={"Core": {"MeterValueSampleInterval": 2}},
        ) as env:
            assert env.sim is not None and env.ocpp is not None

            # Both boards exit bootloader, switch to FM:6, and re-enable ModbusEMA/ModbusDLMA
            from tests.e2e.sim_env import is_hil_real_timings_enabled

            boot_wait_s = 45.0 if is_hil_real_timings_enabled() else 20.0
            snap_r = env.sim.wait_for(
                lambda s: (
                    not s.get("in_bootloader")
                    and s.get("fm") == 6
                    and s.get("modbus_ema") is True
                    and s.get("modbus_dlma") is True
                ),
                side="right",
                timeout=boot_wait_s,
                desc="Right board (Side:49) bootloader recovery & DLM provisioning",
            )
            snap_l = env.sim.wait_for(
                lambda s: (
                    not s.get("in_bootloader")
                    and s.get("fm") == 6
                    and s.get("modbus_ema") is True
                    and s.get("modbus_dlma") is True
                ),
                side="left",
                timeout=boot_wait_s,
                desc="Left board (Side:48) bootloader recovery & DLM provisioning",
            )
            # Confirm side swap discovery worked: Side:49 is ttyUSB1, Side:48 is ttyUSB0
            self.assertEqual(snap_r["side"], 49)
            self.assertTrue(snap_r["three_phase"])
            self.assertEqual(snap_l["side"], 48)
            self.assertTrue(snap_l["three_phase"])
            self.assertTrue(snap_r["device_path"].endswith("/ttyUSB1"))
            self.assertTrue(snap_l["device_path"].endswith("/ttyUSB0"))
            self.assertNotEqual(snap_r["device_path"], snap_l["device_path"])

            # All 4 OCPP connectors become Available
            for conn_id in (1, 2, 3, 4):
                env.ocpp.wait_for_status(conn_id, "Available", cp_id=env.cp_id, timeout=15.0)

            # Start concurrent T2S charges on Right (connector 1) and Left (connector 3)
            env.sim.plug(pp=32, side="right")
            env.ocpp.wait_for_status(1, "Preparing", cp_id=env.cp_id, timeout=15.0)
            env.sim.plug(pp=32, side="left")
            env.ocpp.wait_for_status(3, "Preparing", cp_id=env.cp_id, timeout=15.0)

            rs_r = env.ocpp.remote_start(id_tag="DUAL_RIGHT", connector_id=1)
            self.assertEqual(rs_r["payload"]["status"], "Accepted")
            env.sim.wait_for(lambda s: s.get("cable_locked") is True, side="right", desc="Right locked")
            env.sim.charge(side="right")
            tx_r = env.ocpp.wait_for_transaction(connector_id=1, active=True, timeout=15.0)
            env.ocpp.wait_for_status(1, "Charging", cp_id=env.cp_id, timeout=15.0)

            rs_l = env.ocpp.remote_start(id_tag="DUAL_LEFT", connector_id=3)
            self.assertEqual(rs_l["payload"]["status"], "Accepted")
            env.sim.wait_for(lambda s: s.get("cable_locked") is True, side="left", desc="Left locked")
            env.sim.charge(side="left")
            tx_l = env.ocpp.wait_for_transaction(connector_id=3, active=True, timeout=15.0)
            env.ocpp.wait_for_status(3, "Charging", cp_id=env.cp_id, timeout=15.0)

            # Force MID/DLM telemetry bursts
            env.sim.tick_telemetry(side="right")
            env.sim.tick_telemetry(side="left")
            env.ocpp.wait_for_message("MeterValues", timeout=15.0)

            # Stopping Right (connector 1) must NOT interrupt Left (connector 3)
            stop_r = env.ocpp.remote_stop(transaction_id=tx_r.transaction_id)
            self.assertEqual(stop_r["payload"]["status"], "Accepted")
            env.ocpp.wait_for_transaction(
                connector_id=1, active=False, transaction_id=tx_r.transaction_id, timeout=15.0
            )
            env.sim.wait_for(lambda s: s.get("cable_locked") is False, side="right", desc="Right unlocked")
            self.assertEqual(env.sim.status(side="left")["state"], "E")
            self.assertTrue(tx_l.active)

            # Now stop Left (connector 3)
            stop_l = env.ocpp.remote_stop(transaction_id=tx_l.transaction_id)
            self.assertEqual(stop_l["payload"]["status"], "Accepted")
            env.ocpp.wait_for_transaction(
                connector_id=3, active=False, transaction_id=tx_l.transaction_id, timeout=15.0
            )
            env.sim.wait_for(lambda s: s.get("cable_locked") is False, side="left", desc="Left unlocked")

    def test_faults_and_usb_reboot_resilience(self):
        """Hardware fault reporting (E:0007/E:0009/E:0015), USB drop/reattach, and ATmega reboot recovery."""
        with SimEnvironment(
            profile="single",
            model="058001",
            no_rfid=True,
            extra_ocpp_config={"Core": {"MeterValueSampleInterval": 2}},
        ) as env:
            assert env.sim is not None and env.ocpp is not None
            env.sim.wait_for(lambda s: s.get("fm") == 6, desc="FM:6 ready")

            # 1. Fault E:0007 (contactor weld, State:S) -> OCPP Faulted -> clear -> Available
            # Real hardware latches critical State:S faults until reboot/reset.
            from tests.e2e.sim_env import is_hil_real_timings_enabled

            env.sim.fault(code=7, state="S")
            env.ocpp.wait_for_status(1, "Faulted", cp_id=env.cp_id, timeout=15.0)
            env.sim.clear_fault()
            if is_hil_real_timings_enabled():
                env.sim.reboot()
            env.ocpp.wait_for_status(1, "Available", cp_id=env.cp_id, timeout=15.0)
            # Let EvseManager's Charger loop finish its error-shutdown tick before the next plug-in
            time.sleep(0.5)

            # 2. Diode fault E:0009 during start -> OCPP Faulted -> clear + unplug -> Available
            env.sim.plug(pp=32)
            env.ocpp.wait_for_status(1, "Preparing", cp_id=env.cp_id, timeout=15.0)
            env.sim.inject_flag(diode_fault=True)
            rs_diode = env.ocpp.remote_start(id_tag="FAULT_DIODE", connector_id=1)
            self.assertEqual(rs_diode["payload"]["status"], "Accepted")
            env.sim.wait_for(lambda s: s.get("cable_locked") is True, desc="locked before charge")
            env.sim.charge()
            env.sim.wait_for(lambda s: s.get("error_code") == 9, desc="ATmega diode fault E:0009")
            env.ocpp.wait_for_status(1, "Faulted", cp_id=env.cp_id, timeout=15.0)
            env.sim.inject_flag(diode_fault=False)
            env.sim.clear_fault()
            env.sim.unplug()
            env.ocpp.wait_for_status(1, "Available", cp_id=env.cp_id, timeout=15.0)
            time.sleep(0.5)

            # 3. RCD self-test fail E:0015 on contactor close -> Faulted -> clear + unplug -> Available
            env.sim.plug(pp=32)
            env.ocpp.wait_for_status(1, "Preparing", cp_id=env.cp_id, timeout=15.0)
            env.sim.inject_flag(rcd_selftest_fail=True)
            rs_rcd = env.ocpp.remote_start(id_tag="FAULT_RCD", connector_id=1)
            self.assertEqual(rs_rcd["payload"]["status"], "Accepted")
            env.sim.wait_for(lambda s: s.get("cable_locked") is True, desc="locked before RCD trip")
            env.sim.charge()
            env.sim.wait_for(lambda s: s.get("error_code") == 15, desc="ATmega RCD selftest E:0015")
            env.ocpp.wait_for_status(1, "Faulted", cp_id=env.cp_id, timeout=15.0)
            env.sim.inject_flag(rcd_selftest_fail=False)
            env.sim.clear_fault()
            if is_hil_real_timings_enabled():
                env.sim.reboot()
            env.sim.unplug()
            env.ocpp.wait_for_status(1, "Available", cp_id=env.cp_id, timeout=15.0)
            time.sleep(0.5)

            # 4. USB drop -> Faulted/Disconnected -> USB re-attach -> reconnect -> Available
            env.sim.usb_drop()
            env.ocpp.wait_for_status(1, "Faulted", cp_id=env.cp_id, timeout=20.0)
            env.sim.usb_attach()
            env.ocpp.wait_for_status(1, "Available", cp_id=env.cp_id, timeout=20.0)

            # 5. ATmega soft reboot (State:X) -> auto-resync -> new session succeeds
            hist_reboot = env.ocpp.history()
            seq_before_reboot = hist_reboot[-1]["seq"] if hist_reboot else 0
            env.sim.reboot()
            env.ocpp.wait_for_status(1, "Available", cp_id=env.cp_id, min_seq=seq_before_reboot, timeout=20.0)

            env.sim.plug(pp=32)
            env.ocpp.wait_for_status(1, "Preparing", cp_id=env.cp_id, timeout=15.0)
            rs_ok = env.ocpp.remote_start(id_tag="POST_RECOVERY", connector_id=1)
            self.assertEqual(rs_ok["payload"]["status"], "Accepted")
            env.sim.wait_for(lambda s: s.get("cable_locked") is True, desc="post-recovery lock")
            env.sim.charge()
            tx_ok = env.ocpp.wait_for_transaction(connector_id=1, active=True, timeout=15.0)
            env.ocpp.wait_for_status(1, "Charging", cp_id=env.cp_id, timeout=15.0)

            stop_ok = env.ocpp.remote_stop(transaction_id=tx_ok.transaction_id)
            self.assertEqual(stop_ok["payload"]["status"], "Accepted")
            env.ocpp.wait_for_transaction(
                connector_id=1, active=False, transaction_id=tx_ok.transaction_id, timeout=15.0
            )
            env.sim.unplug()
            env.ocpp.wait_for_status(1, "Available", cp_id=env.cp_id, timeout=15.0)


if __name__ == "__main__":
    unittest.main(verbosity=2)
