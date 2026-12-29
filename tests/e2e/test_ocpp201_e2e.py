#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Full-stack OCPP 2.0.1 E2E test: EVerest OCPPmulti (Mode: Only2) <-> greenup-fm6-sim <-> OcppBenchServer."""

import os
import sys
import unittest

REPO_ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
if REPO_ROOT not in sys.path:
    sys.path.insert(0, REPO_ROOT)

from tests.e2e.sim_env import SimEnvironment  # noqa: E402


class Ocpp201E2ETest(unittest.TestCase):
    def test_single_058001_ocpp201_boot_remote_charge_smart_charging_and_stop(self):
        """OCPP 2.0.1 full lifecycle: BootNotification, plug-in, RequestStartTransaction, Smart Charging, RequestStopTransaction."""
        with SimEnvironment(profile="single", model="058001", no_rfid=True, ocpp_version="2.0.1") as env:
            assert env.ocpp is not None and env.sim is not None

            # 1. Verify negotiated WebSocket subprotocol is ocpp2.0.1 and BootNotification reports Legrand Green'up
            cp_status = env.ocpp.status(cp_id=env.cp_id)["charge_points"][env.cp_id]
            self.assertEqual(cp_status["protocol"], "ocpp2.0.1")

            boot_msg = env.ocpp.wait_for_message("BootNotification")
            cs = boot_msg["payload"]["chargingStation"]
            self.assertEqual(cs["vendorName"], "Legrand")
            self.assertEqual(cs["model"], "Green'up Premium")

            # 2. Board provisioned in FM:6
            snap = env.sim.wait_for(lambda s: s.get("fm") == 6, desc="ATmega FM:6 handshake")
            self.assertEqual(snap["state"], "A")
            self.assertFalse(snap["cable_locked"])

            # 3. Plug T2S cable -> anti-sequestration keeps cable unlocked in State:A, OCPP 2.0.1 Occupied
            env.sim.plug(pp=32)
            env.ocpp.wait_for_status(1, "Occupied", cp_id=env.cp_id, timeout=15.0)
            snap = env.sim.status()
            self.assertFalse(snap["cable_locked"])
            self.assertEqual(snap["state"], "A")

            # 4. OCPP 2.0.1 RequestStartTransaction -> cable locks, EV closes S2 -> Charging + TransactionEvent(Started)
            rstart = env.ocpp.remote_start(id_tag="OCPP201_TAG", connector_id=1)
            self.assertTrue(rstart["ok"])
            self.assertEqual(rstart["payload"]["status"], "Accepted")

            env.sim.wait_for(lambda s: s.get("cable_locked") is True, desc="T2S cable locked")
            env.sim.charge()
            env.sim.wait_for(lambda s: s.get("state") == "E", desc="ATmega State:E")
            tx = env.ocpp.wait_for_transaction(connector_id=1, active=True, timeout=15.0)
            self.assertIsInstance(tx.transaction_id, str)
            self.assertTrue(len(tx.transaction_id) > 0)

            # 5. Smart Charging modulation (10 A -> 0 A pause keeping cable locked -> 16 A resume)
            # OCPP 2.0.1 K01.FR.49 defaults omitted numberPhases to 3; single-phase SupplyPhases=1 requires numberPhases=1.
            p10 = env.ocpp.set_charging_profile(
                limit=10.0, connector_id=1, unit="A", charging_profile_id=101, number_phases=1
            )
            self.assertTrue(p10["ok"])
            self.assertEqual(p10["payload"]["status"], "Accepted")
            env.sim.wait_for(lambda s: s.get("cc") == 10, desc="OCPP 2.0.1 10A current limit", timeout=15.0)

            p0 = env.ocpp.set_charging_profile(
                limit=0.0, connector_id=1, unit="A", charging_profile_id=102, stack_level=1, number_phases=1
            )
            self.assertTrue(p0["ok"])
            self.assertEqual(p0["payload"]["status"], "Accepted")
            env.sim.wait_for(
                lambda s: s.get("t2s_contactor_closed") is False and s.get("cable_locked") is True,
                desc="OCPP 2.0.1 0A pause (contactor open, cable stays locked)",
                timeout=15.0,
            )

            p16 = env.ocpp.set_charging_profile(
                limit=16.0, connector_id=1, unit="A", charging_profile_id=102, stack_level=1, number_phases=1
            )
            self.assertTrue(p16["ok"])
            self.assertEqual(p16["payload"]["status"], "Accepted")
            env.sim.wait_for(
                lambda s: s.get("t2s_contactor_closed") is True and s.get("cc") == 16,
                desc="OCPP 2.0.1 16A resume",
                timeout=15.0,
            )

            # 6. OCPP 2.0.1 RequestStopTransaction -> TransactionEvent(Ended) -> cable unlocked
            env.sim.tick_telemetry()
            rstop = env.ocpp.remote_stop(transaction_id=tx.transaction_id)
            self.assertTrue(rstop["ok"])
            self.assertEqual(rstop["payload"]["status"], "Accepted")

            tx_done = env.ocpp.wait_for_transaction(connector_id=1, active=False, timeout=15.0)
            self.assertEqual(tx_done.transaction_id, tx.transaction_id)
            env.sim.wait_for(lambda s: s.get("cable_locked") is False, desc="cable unlocked on stop", timeout=15.0)

            # 7. Unplug -> Available again
            env.sim.unplug()
            env.ocpp.wait_for_status(1, "Available", cp_id=env.cp_id, timeout=15.0)


if __name__ == "__main__":
    unittest.main(verbosity=2)
