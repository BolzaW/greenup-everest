#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Stage 4 E2E smoke test: full EVerest stack <-> greenup-fm6-sim <-> OcppBenchServer."""

import os
import sys
import unittest

REPO_ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
if REPO_ROOT not in sys.path:
    sys.path.insert(0, REPO_ROOT)

from tests.e2e.sim_env import SimEnvironment  # noqa: E402


class SmokeE2ETest(unittest.TestCase):
    def test_single_058001_boot_remote_charge_meter_and_stop(self):
        with SimEnvironment(profile="single", model="058001", no_rfid=True) as env:
            assert env.ocpp is not None and env.sim is not None

            # 1. Board must be provisioned in FM:6 with DOM disabled and T2S enabled
            snap = env.sim.wait_for(lambda s: s.get("fm") == 6, desc="ATmega FM:6 handshake")
            self.assertEqual(snap["reference"], "058001")
            self.assertFalse(snap["dom_enabled"])
            self.assertTrue(snap["t2c_enabled"])
            self.assertTrue(snap["rfid_enabled"])
            self.assertTrue(snap["rfid_usage_mode"])
            self.assertEqual(snap["state"], "A")

            # 2. BootNotification details check
            boot_msg = env.ocpp.wait_for_message("BootNotification")
            self.assertEqual(boot_msg["payload"]["chargePointVendor"], "Legrand")

            # 3. Plug T2S cable -> anti-sequestration stays unlocked in State:A, OCPP Preparing
            env.sim.plug(pp=32)
            env.ocpp.wait_for_status(1, "Preparing", cp_id=env.cp_id, timeout=15.0)
            snap = env.sim.status()
            self.assertFalse(snap["cable_locked"])
            self.assertEqual(snap["state"], "A")

            # 4. OCPP RemoteStartTransaction -> cable locks, EV closes S2 -> Charging
            rstart = env.ocpp.remote_start(id_tag="HIL_TAG_01", connector_id=1)
            self.assertTrue(rstart["ok"])
            self.assertEqual(rstart["payload"]["status"], "Accepted")

            env.sim.wait_for(lambda s: s.get("cable_locked") is True, desc="T2S cable locked")
            env.sim.charge()
            env.sim.wait_for(lambda s: s.get("state") == "E", desc="ATmega State:E")
            tx = env.ocpp.wait_for_transaction(connector_id=1, active=True, timeout=15.0)
            env.ocpp.wait_for_status(1, "Charging", cp_id=env.cp_id, timeout=15.0)

            # 5. Force 1 Hz telemetry tick so EVerest emits current/energy cleanly, then RemoteStopTransaction
            env.sim.tick_telemetry()
            rstop = env.ocpp.remote_stop(transaction_id=tx.transaction_id)
            self.assertTrue(rstop["ok"])
            self.assertEqual(rstop["payload"]["status"], "Accepted")

            tx_done = env.ocpp.wait_for_transaction(connector_id=1, active=False, timeout=15.0)
            self.assertEqual(tx_done.transaction_id, tx.transaction_id)
            env.sim.wait_for(lambda s: s.get("cable_locked") is False, desc="cable unlocked on stop")

            # 6. Unplug -> OCPP Available again
            env.sim.unplug()
            env.ocpp.wait_for_status(1, "Available", cp_id=env.cp_id, timeout=15.0)

            # 7. Verify CPh:Mono and WT:... session summary frames were received and parsed
            log_text = env.read_everest_log()
            self.assertIn("Detected charge phase mode: Mono (1P)", log_text)
            self.assertIn("Session summary (EVplug):", log_text)

    def test_front_button_ocpp_stop_and_rs485_provisioning(self):
        with SimEnvironment(
            profile="single",
            model="058001",
            no_rfid=True,
            extra_bsp_config={
                "enable_front_button_ocpp": True,
                "modbus_baud_rate": "9600",
                "modbus_parity": "none",
            },
        ) as env:
            assert env.ocpp is not None and env.sim is not None

            snap = env.sim.wait_for(lambda s: s.get("fm") == 6 and s.get("ocpp_pac") is True, desc="OCPPPACOK handshake")
            self.assertEqual(snap["modbus_baud_index"], 3)
            self.assertEqual(snap["modbus_parity"], 0)

            # Plug in -> Preparing, pressing front button emits OCPPPAC:1 which must remain fail-closed
            env.sim.plug(pp=32)
            env.ocpp.wait_for_status(1, "Preparing", cp_id=env.cp_id, timeout=15.0)
            env.sim.stop_button()
            self.assertFalse(env.sim.status()["cable_locked"])

            # RemoteStart -> Charging, then pressing front button emits OCPPPAC:0 -> local StopTransaction
            rstart = env.ocpp.remote_start(id_tag="BTN_TAG_01", connector_id=1)
            self.assertTrue(rstart["ok"])
            env.sim.wait_for(lambda s: s.get("cable_locked") is True, desc="T2S cable locked")
            env.sim.charge()
            tx = env.ocpp.wait_for_transaction(connector_id=1, active=True, timeout=15.0)
            env.ocpp.wait_for_status(1, "Charging", cp_id=env.cp_id, timeout=15.0)

            env.sim.stop_button()
            tx_done = env.ocpp.wait_for_transaction(connector_id=1, active=False, timeout=15.0)
            self.assertEqual(tx_done.transaction_id, tx.transaction_id)
            self.assertEqual(tx_done.stop_reason, "Local")
            env.sim.wait_for(lambda s: s.get("cable_locked") is False, desc="cable unlocked after front-button stop")


if __name__ == "__main__":
    unittest.main(verbosity=2)
