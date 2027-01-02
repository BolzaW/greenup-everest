#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""E2E tests for Legrand V02 USB RFID badge flows and 2P+T domestic socket + T2S preemption."""

import os
import sys
import time
import unittest

REPO_ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
if REPO_ROOT not in sys.path:
    sys.path.insert(0, REPO_ROOT)

from tests.e2e.sim_env import SimEnvironment  # noqa: E402


class RfidAndDomesticE2ETest(unittest.TestCase):
    def test_rfid_accepted_and_rejected_badges_over_virtual_ttyacm(self):
        """Virtual V02 RFID reader: Accepted badge unlocks & charges; Blocked badge emits RFIDA:0 and stays unlocked."""
        with SimEnvironment(
            profile="single",
            model="058001",
            no_rfid=False,
            extra_ocpp_config={"Core": {"MeterValueSampleInterval": 2}},
        ) as env:
            assert env.sim is not None and env.ocpp is not None
            env.sim.wait_for(lambda s: s.get("fm") == 6, desc="FM:6 ready")
            env.ocpp.set_auth_policy(tag="BAD00001", tag_status="Blocked")
            env.ocpp.set_auth_policy(tag="A00D0001", tag_status="Accepted")

            # Plug T2S cable (remains unlocked in State:A)
            env.sim.plug(pp=32)
            env.ocpp.wait_for_status(1, "Preparing", cp_id=env.cp_id, timeout=15.0)
            self.assertFalse(env.sim.status()["cable_locked"])

            # Swipe rejected badge -> Authorize(BAD00001)=Blocked -> RFIDA:0 -> stays unlocked in State:A
            env.sim.badge("BAD00001")
            env.ocpp.wait_for_message(
                "Authorize",
                predicate=lambda m: m["payload"].get("idTag") == "BAD00001",
                timeout=15.0,
            )
            env.sim.wait_for(
                lambda s: any(cmd == "RFIDA:0" for cmd in s.get("rx_commands", [])),
                desc="ATmega receives RFIDA:0 LED rejection feedback",
            )
            self.assertEqual(env.sim.status()["state"], "A")
            self.assertFalse(env.sim.status()["cable_locked"])
            self.assertEqual(len(env.ocpp.status()["transactions"]), 0)

            # Swipe accepted badge -> Authorize(A00D0001)=Accepted -> RFIDA:1 + RFIDId:A00D0001 -> locked State:B -> Charging
            env.sim.badge("A00D0001")
            env.sim.wait_for(lambda s: s.get("cable_locked") is True, desc="cable locked after A00D0001 badge")
            env.sim.charge()
            tx = env.ocpp.wait_for_transaction(connector_id=1, active=True, timeout=15.0)
            self.assertEqual(tx.id_tag, "A00D0001")
            env.ocpp.wait_for_status(1, "Charging", cp_id=env.cp_id, timeout=15.0)

            # Stop via re-swiping same badge (wait debounce >2s then swipe)
            time.sleep(2.2)
            env.sim.badge("A00D0001")
            env.ocpp.wait_for_transaction(connector_id=1, active=False, timeout=15.0)
            env.sim.wait_for(lambda s: s.get("cable_locked") is False, desc="unlocked after stop swipe")
            env.sim.unplug()
            env.ocpp.wait_for_status(1, "Available", cp_id=env.cp_id, timeout=15.0)

    def test_domestic_2pt_charge_and_t2s_hardware_preemption(self):
        """Model 058012 (metal-1pt): DOM 2P+T connector 2 remote start/stop + hardware T2S preemption."""
        with SimEnvironment(
            profile="metal-1pt",
            model="058012",
            no_rfid=False,
            dom_socket_mode="evse",
            extra_ocpp_config={"Core": {"MeterValueSampleInterval": 2}},
        ) as env:
            assert env.sim is not None and env.ocpp is not None
            env.sim.wait_for(lambda s: s.get("fm") == 6 and s.get("dom_enabled") is True, desc="FM:6 DOM enabled")
            env.ocpp.wait_for_status(1, "Available", cp_id=env.cp_id, timeout=15.0)
            env.ocpp.wait_for_status(2, "Available", cp_id=env.cp_id, timeout=15.0)

            # 1. Plug DOM 2P+T -> connector 2 Preparing -> RemoteStart(connector 2) -> State:H
            env.sim.dom_plug()
            env.ocpp.wait_for_status(2, "Preparing", cp_id=env.cp_id, timeout=15.0)
            rstart = env.ocpp.remote_start(id_tag="DOM_USER", connector_id=2)
            self.assertEqual(rstart["payload"]["status"], "Accepted")
            env.sim.wait_for(
                lambda s: s.get("state") == "H" and s.get("dom_contactor_closed") is True,
                desc="ATmega State:H DOM contactor closed",
            )
            tx_dom = env.ocpp.wait_for_transaction(connector_id=2, active=True, timeout=15.0)
            env.ocpp.wait_for_status(2, "Charging", cp_id=env.cp_id, timeout=15.0)

            # 2. RemoteStop DOM -> opens DOM contactor back to State:A -> Preparing/Available
            rstop = env.ocpp.remote_stop(transaction_id=tx_dom.transaction_id)
            self.assertEqual(rstop["payload"]["status"], "Accepted")
            env.ocpp.wait_for_transaction(connector_id=2, active=False, timeout=15.0)
            env.sim.wait_for(
                lambda s: s.get("dom_contactor_closed") is False,
                desc="DOM contactor opened on RemoteStop",
            )

            # 3. Unplug & re-plug DOM -> Preparing -> start DOM, then plug T2S + RemoteStart -> hardware T2S > DOM preemption
            env.ocpp.wait_for_status(2, "Finishing", cp_id=env.cp_id, timeout=15.0)
            env.sim.dom_unplug()
            env.ocpp.wait_for_status(2, "Available", cp_id=env.cp_id, timeout=15.0)
            env.sim.dom_plug()
            env.ocpp.wait_for_status(2, "Preparing", cp_id=env.cp_id, timeout=15.0)

            # 3b. DOM 2P+T hot-boot: restart EVerest while DOM plug remains inserted -> fresh Preparing on conn 2
            hist = env.ocpp.history()
            prev_seq = hist[-1]["seq"] if hist else 0
            env.restart_everest(wait_boot=False)
            env.ocpp.wait_for_message("BootNotification", min_seq=prev_seq, timeout=20.0)
            env.ocpp.wait_for_status(2, "Preparing", cp_id=env.cp_id, min_seq=prev_seq, timeout=20.0)

            rstart_dom2 = env.ocpp.remote_start(id_tag="DOM_USER2", connector_id=2)
            self.assertEqual(rstart_dom2["payload"]["status"], "Accepted")
            env.sim.wait_for(lambda s: s.get("dom_contactor_closed") is True, timeout=20.0, desc="DOM restarted")
            tx_dom2 = env.ocpp.wait_for_transaction(connector_id=2, active=True, timeout=15.0)

            # Preempt DOM with T2S plug + RemoteStart on connector 1
            env.sim.plug(pp=32)
            env.ocpp.wait_for_status(1, "Preparing", cp_id=env.cp_id, timeout=15.0)
            rstart_t2s = env.ocpp.remote_start(id_tag="T2S_USER", connector_id=1)
            self.assertEqual(rstart_t2s["payload"]["status"], "Accepted")
            env.sim.wait_for(
                lambda s: s.get("dom_contactor_closed") is False and s.get("cable_locked") is True,
                desc="T2S preemption opened DOM contactor and locked T2S",
            )
            env.ocpp.wait_for_transaction(
                connector_id=2, active=False, transaction_id=tx_dom2.transaction_id, timeout=15.0
            )
            self.assertFalse(tx_dom2.active)


if __name__ == "__main__":
    unittest.main(verbosity=2)
