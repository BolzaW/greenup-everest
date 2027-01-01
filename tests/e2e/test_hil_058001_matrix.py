#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""E2E validation matrix for Legrand Green'up Premium 058001 (FM:6 Pro, no RFID, no DOM)."""

import os
import sys
import unittest

REPO_ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
if REPO_ROOT not in sys.path:
    sys.path.insert(0, REPO_ROOT)

from tests.e2e.sim_env import SimEnvironment  # noqa: E402


class Hil058001MatrixE2ETest(unittest.TestCase):
    def test_a1_a2_fm6_enforcement_zero_eeprom_rewrite_and_hot_boot(self):
        """Phases A1/A2/B3: Force FM:6 from FM:1/BT:1/CCEl:16, zero EEPROM writes on restart, hot-boot Preparing."""
        with SimEnvironment(
            profile="single",
            model="058001",
            initial_fm=1,
            bt_enabled=True,
            ccel=16,
            no_rfid=True,
            extra_ocpp_config={"Core": {"MeterValueSampleInterval": 2}},
        ) as env:
            assert env.sim is not None and env.ocpp is not None

            # A1: Handshake forced FM:6, BT=0, CCEl=32, T2C=1, 2PC=0
            snap = env.sim.wait_for(lambda s: s.get("fm") == 6, desc="FM:6 switch")
            self.assertEqual(snap["fm_eeprom"], 6)
            self.assertFalse(snap["bt_enabled"])
            self.assertEqual(snap["ccel"], 32)
            self.assertTrue(snap["t2c_enabled"])
            self.assertFalse(snap["dom_enabled"])
            self.assertFalse(snap["modbus_dlma"])
            writes_after_initial_provision = snap["eeprom_writes"]
            # FM:6 clears BT automatically -> FM:6 (+1) + CCEl:32 (+1) = 2 writes
            self.assertGreaterEqual(writes_after_initial_provision, 2)

            # Plug cable -> anti-sequestration stays unlocked in State:A + OCPP Preparing
            env.sim.plug(pp=32)
            env.ocpp.wait_for_status(1, "Preparing", cp_id=env.cp_id, timeout=15.0)
            self.assertFalse(env.sim.status()["cable_locked"])

            # A2 + B3: Restart EVerest manager with cable STILL plugged (hot-boot!)
            # Verify ZERO additional EEPROM writes after restart and a FRESH StatusNotification(Preparing)
            # received AFTER the restart (min_seq=prev_seq prevents matching stale pre-restart state).
            hist = env.ocpp.history()
            prev_seq = hist[-1]["seq"] if hist else 0
            env.restart_everest(wait_boot=False)
            env.ocpp.wait_for_message("BootNotification", min_seq=prev_seq, timeout=20.0)
            # Wait for a FRESH Preparing after reconnect (hot-boot resync on enable(true))
            env.ocpp.wait_for_status(1, "Preparing", cp_id=env.cp_id, min_seq=prev_seq, timeout=20.0)
            snap2 = env.sim.status()
            self.assertEqual(snap2["fm"], 6)
            self.assertEqual(
                snap2["eeprom_writes"],
                writes_after_initial_provision,
                "Expected zero EEPROM writes on subsequent restarts once already in FM:6",
            )

            # Log hygiene check: high-frequency CCI: / pong must NOT be emitted as INFO
            log_text = env.read_everest_log()
            for line in log_text.splitlines():
                if "[INFO]" in line and "greenup_bsp:" in line:
                    self.assertNotIn("RX <- pong", line)
                    self.assertNotIn("TX -> ping", line)

    def test_c_d_charge_pause_smart_charging_unlock_and_availability(self):
        """Phases C & D: Charge, MeterValues, SuspendedEV stop, 0A pause/resume, UnlockConnector, ChangeAvailability."""
        with SimEnvironment(
            profile="single",
            model="058001",
            no_rfid=True,
            extra_ocpp_config={"Core": {"MeterValueSampleInterval": 1}},
        ) as env:
            assert env.sim is not None and env.ocpp is not None

            snap0 = env.sim.wait_for(lambda s: s.get("fm") == 6, desc="FM:6 ready")
            eeprom_before_session = snap0["eeprom_writes"]

            # Plug & RemoteStart -> State:E -> MeterValues
            env.sim.plug(pp=32)
            env.ocpp.wait_for_status(1, "Preparing", cp_id=env.cp_id, timeout=15.0)
            rstart = env.ocpp.remote_start(id_tag="PRO_USER_1", connector_id=1)
            self.assertEqual(rstart["payload"]["status"], "Accepted")
            env.sim.wait_for(lambda s: s.get("cable_locked") is True, desc="cable locked")
            env.sim.charge()
            env.sim.wait_for(lambda s: s.get("state") == "E", desc="State:E charging")
            tx1 = env.ocpp.wait_for_transaction(connector_id=1, active=True, timeout=15.0)
            env.ocpp.wait_for_status(1, "Charging", cp_id=env.cp_id, timeout=15.0)

            env.sim.tick_telemetry()
            mv_msg = env.ocpp.wait_for_message("MeterValues", timeout=15.0)
            self.assertGreaterEqual(len(mv_msg["payload"].get("meterValue", [])), 1)

            # D1: SmartCharging 8 A -> CC:08 (zero-padded; stepped down safely via smart_charging_ramp_step_ms)
            prof8 = env.ocpp.set_charging_profile(limit=8.0, connector_id=1, unit="A", transaction_id=tx1.transaction_id)
            self.assertEqual(prof8["payload"]["status"], "Accepted")
            snap_8a = env.sim.wait_for(lambda s: s.get("cc") == 8, desc="CC:08 applied", timeout=30.0)
            self.assertEqual(snap_8a["ccel"], 32)  # EEPROM CCEl untouched

            # D2: SmartCharging 0 A -> pause CAUNOK -> SuspendedEVSE (contactor open, cable stays locked)
            prof0 = env.ocpp.set_charging_profile(limit=0.0, connector_id=1, unit="A", transaction_id=tx1.transaction_id)
            self.assertEqual(prof0["payload"]["status"], "Accepted")
            env.sim.wait_for(
                lambda s: s.get("t2s_contactor_closed") is False and s.get("cable_locked") is True,
                desc="0 A pause opens contactor while keeping cable locked",
            )
            env.ocpp.wait_for_status(1, "SuspendedEVSE", cp_id=env.cp_id, timeout=15.0)

            # Resume SmartCharging 16 A -> Charging again
            prof16 = env.ocpp.set_charging_profile(limit=16.0, connector_id=1, unit="A", transaction_id=tx1.transaction_id)
            self.assertEqual(prof16["payload"]["status"], "Accepted")
            env.sim.wait_for(
                lambda s: s.get("state") == "E" and s.get("cc") == 16,
                desc="resume 16A charging",
            )
            env.ocpp.wait_for_status(1, "Charging", cp_id=env.cp_id, timeout=15.0)

            # C2/C3: EV suspends (CP=9V -> State:I -> SuspendedEV), then RemoteStopTransaction from SuspendedEV
            env.sim.ev_suspend()
            env.sim.wait_for(lambda s: s.get("state") == "I", desc="State:I SuspendedEV")
            env.ocpp.wait_for_status(1, "SuspendedEV", cp_id=env.cp_id, timeout=15.0)

            rstop = env.ocpp.remote_stop(transaction_id=tx1.transaction_id)
            self.assertEqual(rstop["payload"]["status"], "Accepted")
            env.ocpp.wait_for_transaction(connector_id=1, active=False, timeout=15.0)
            env.sim.wait_for(lambda s: s.get("cable_locked") is False, desc="unlock after stop from State:I")

            # D3: Re-plug after Finishing -> Preparing -> session 2 -> UnlockConnector while charging!
            env.ocpp.wait_for_status(1, "Finishing", cp_id=env.cp_id, timeout=15.0)
            env.sim.unplug()
            env.ocpp.wait_for_status(1, "Available", cp_id=env.cp_id, timeout=15.0)
            env.sim.plug(pp=32)
            env.ocpp.wait_for_status(1, "Preparing", cp_id=env.cp_id, timeout=15.0)

            rstart2 = env.ocpp.remote_start(id_tag="PRO_USER_2", connector_id=1)
            self.assertEqual(rstart2["payload"]["status"], "Accepted")
            env.sim.wait_for(lambda s: s.get("cable_locked") is True, desc="re-lock session 2")
            env.sim.charge()
            tx2 = env.ocpp.wait_for_transaction(connector_id=1, active=True, timeout=15.0)
            self.assertNotEqual(tx2.transaction_id, tx1.transaction_id)
            env.ocpp.wait_for_status(1, "Charging", cp_id=env.cp_id, timeout=15.0)

            ulock = env.ocpp.unlock_connector(connector_id=1)
            self.assertIn(ulock["payload"]["status"], ("Unlocked", "UnlockFailed"))
            env.ocpp.wait_for_transaction(connector_id=1, active=False, timeout=15.0)
            env.sim.wait_for(lambda s: s.get("cable_locked") is False, desc="forced UnlockConnector unlocks cable")

            # Unplug -> Available, then ChangeAvailability Inoperative/Operative
            env.sim.unplug()
            env.ocpp.wait_for_status(1, "Available", cp_id=env.cp_id, timeout=15.0)

            avail_off = env.ocpp.change_availability(connector_id=1, availability_type="Inoperative")
            self.assertEqual(avail_off["payload"]["status"], "Accepted")
            env.sim.wait_for(lambda s: s.get("t2c_enabled") is False, desc="T2CNOK sent")
            env.ocpp.wait_for_status(1, "Unavailable", cp_id=env.cp_id, timeout=15.0)

            avail_on = env.ocpp.change_availability(connector_id=1, availability_type="Operative")
            self.assertEqual(avail_on["payload"]["status"], "Accepted")
            env.sim.wait_for(lambda s: s.get("t2c_enabled") is True, desc="T2COK sent")
            env.ocpp.wait_for_status(1, "Available", cp_id=env.cp_id, timeout=15.0)

            # Re-enable while vehicle is already plugged: Inoperative -> plug -> Operative -> Preparing
            avail_off2 = env.ocpp.change_availability(connector_id=1, availability_type="Inoperative")
            self.assertEqual(avail_off2["payload"]["status"], "Accepted")
            env.sim.wait_for(lambda s: s.get("t2c_enabled") is False, desc="T2CNOK sent before plug")
            env.ocpp.wait_for_status(1, "Unavailable", cp_id=env.cp_id, timeout=15.0)
            env.sim.plug(pp=32)
            hist_avail = env.ocpp.history()
            seq_before_op = hist_avail[-1]["seq"] if hist_avail else 0
            avail_on2 = env.ocpp.change_availability(connector_id=1, availability_type="Operative")
            self.assertEqual(avail_on2["payload"]["status"], "Accepted")
            env.ocpp.wait_for_status(1, "Preparing", cp_id=env.cp_id, min_seq=seq_before_op, timeout=15.0)
            env.sim.unplug()
            env.ocpp.wait_for_status(1, "Available", cp_id=env.cp_id, min_seq=seq_before_op, timeout=15.0)

            # Verify zero EEPROM writes throughout entire charging/smart-charging/unlock lifecycle
            # (Real hardware timings mode updates internal session counters in EEPROM during session start/stop.)
            from tests.e2e.sim_env import is_hil_real_timings_enabled

            if not is_hil_real_timings_enabled():
                self.assertEqual(env.sim.status()["eeprom_writes"], eeprom_before_session)


if __name__ == "__main__":
    unittest.main(verbosity=2)
