#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Unit and loopback protocol tests for tools/ocpp_bench.py."""

import base64
import hashlib
import json
import os
import socket
import struct
import sys
import tempfile
import threading
import unittest

REPO_ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
if REPO_ROOT not in sys.path:
    sys.path.insert(0, REPO_ROOT)

from tools.ocpp_bench import (  # noqa: E402
    OPCODE_CONT,
    OPCODE_PING,
    OPCODE_PONG,
    OPCODE_TEXT,
    OcppBenchClient,
    OcppBenchServer,
    WS_GUID,
)


def _ws_mask_frame(opcode: int, payload: bytes, fin: bool = True) -> bytes:
    mask_key = os.urandom(4)
    hdr = bytearray([(0x80 if fin else 0x00) | (opcode & 0x0F)])
    n = len(payload)
    if n < 126:
        hdr.append(0x80 | n)
    elif n < 65536:
        hdr.append(0x80 | 126)
        hdr.extend(struct.pack("!H", n))
    else:
        hdr.append(0x80 | 127)
        hdr.extend(struct.pack("!Q", n))
    hdr.extend(mask_key)
    masked = bytes(b ^ mask_key[i & 3] for i, b in enumerate(payload))
    return bytes(hdr) + masked


def _recv_exact(sock: socket.socket, n: int) -> bytes:
    buf = bytearray()
    while len(buf) < n:
        chunk = sock.recv(n - len(buf))
        if not chunk:
            raise EOFError("Socket closed early")
        buf.extend(chunk)
    return bytes(buf)


def _ws_recv_frame(sock: socket.socket):
    hdr = _recv_exact(sock, 2)
    b0, b1 = hdr[0], hdr[1]
    opcode = b0 & 0x0F
    masked = bool(b1 & 0x80)
    length = b1 & 0x7F
    if length == 126:
        length = struct.unpack("!H", _recv_exact(sock, 2))[0]
    elif length == 127:
        length = struct.unpack("!Q", _recv_exact(sock, 8))[0]
    mask_key = _recv_exact(sock, 4) if masked else b""
    payload = _recv_exact(sock, length) if length > 0 else b""
    if masked:
        payload = bytes(b ^ mask_key[i & 3] for i, b in enumerate(payload))
    return opcode, payload


class FakeOcppChargePoint:
    """Minimal RFC 6455 OCPP 1.6J client for testing OcppBenchServer."""

    def __init__(self, host: str, port: int, cp_id: str = "GREENUP_058001"):
        self.sock = socket.create_connection((host, port), timeout=5.0)
        key = base64.b64encode(os.urandom(16)).decode("ascii")
        req = (
            f"GET /{cp_id} HTTP/1.1\r\n"
            f"Host: {host}:{port}\r\n"
            "Upgrade: websocket\r\n"
            "Connection: Upgrade\r\n"
            f"Sec-WebSocket-Key: {key}\r\n"
            "Sec-WebSocket-Protocol: ocpp2.0.1, ocpp1.6\r\n"
            "Sec-WebSocket-Version: 13\r\n\r\n"
        ).encode("ascii")
        self.sock.sendall(req)

        raw = b""
        while b"\r\n\r\n" not in raw:
            raw += self.sock.recv(1024)
        header_text = raw.split(b"\r\n\r\n", 1)[0].decode("ascii")
        assert "101 Switching Protocols" in header_text, header_text
        expected_accept = base64.b64encode(
            hashlib.sha1((key + WS_GUID).encode("ascii")).digest()
        ).decode("ascii")
        assert expected_accept in header_text
        assert "Sec-WebSocket-Protocol: ocpp1.6" in header_text

        self.received_calls = []
        self._responses = {}
        self._lock = threading.Lock()
        self._cv = threading.Condition(self._lock)
        self._stop = False
        self._rx_thread = threading.Thread(target=self._rx_loop, daemon=True)
        self._rx_thread.start()

    def close(self) -> None:
        self._stop = True
        try:
            self.sock.close()
        except OSError:
            pass
        self._rx_thread.join(timeout=2.0)

    def _rx_loop(self) -> None:
        while not self._stop:
            try:
                opcode, payload = _ws_recv_frame(self.sock)
            except (OSError, EOFError):
                break
            if opcode == OPCODE_PONG:
                with self._cv:
                    self._responses["__PONG__"] = payload
                    self._cv.notify_all()
                continue
            if opcode != OPCODE_TEXT:
                continue
            frame = json.loads(payload.decode("utf-8"))
            if frame[0] == 3 or frame[0] == 4:
                with self._cv:
                    self._responses[str(frame[1])] = frame
                    self._cv.notify_all()
            elif frame[0] == 2:
                msg_id, action, req_payload = str(frame[1]), frame[2], frame[3]
                with self._cv:
                    self.received_calls.append((action, req_payload))
                    self._cv.notify_all()
                if action == "UnlockConnector":
                    reply = [3, msg_id, {"status": "Unlocked"}]
                elif action == "Reset":
                    reply = [4, msg_id, "NotSupported", "No hard reset", {}]
                else:
                    reply = [3, msg_id, {"status": "Accepted"}]
                self.sock.sendall(_ws_mask_frame(OPCODE_TEXT, json.dumps(reply).encode("utf-8")))

    def send_call(self, msg_id: str, action: str, payload: dict, fragmented: bool = False):
        raw = json.dumps([2, msg_id, action, payload]).encode("utf-8")
        if fragmented and len(raw) > 10:
            mid = len(raw) // 2
            self.sock.sendall(_ws_mask_frame(OPCODE_TEXT, raw[:mid], fin=False))
            self.sock.sendall(_ws_mask_frame(OPCODE_CONT, raw[mid:], fin=True))
        else:
            self.sock.sendall(_ws_mask_frame(OPCODE_TEXT, raw, fin=True))
        with self._cv:
            assert self._cv.wait_for(lambda: msg_id in self._responses, timeout=5.0)
            return self._responses.pop(msg_id)

    def send_ping(self, payload: bytes = b"hello") -> bytes:
        self.sock.sendall(_ws_mask_frame(OPCODE_PING, payload, fin=True))
        with self._cv:
            assert self._cv.wait_for(lambda: "__PONG__" in self._responses, timeout=5.0)
            return self._responses.pop("__PONG__")


class OcppBenchTest(unittest.TestCase):
    def test_full_ocpp16_loopback_and_control_api(self):
        with tempfile.TemporaryDirectory() as tmp:
            sock_path = os.path.join(tmp, "ocpp_ctl.sock")
            log_path = os.path.join(tmp, "ocpp.jsonl")
            bench = OcppBenchServer(
                host="127.0.0.1",
                port=0,
                control_socket=sock_path,
                log_json_path=log_path,
            )
            bench.set_auth_policy(tag="BAD_TAG", tag_status="Blocked")
            bench.start()
            try:
                cp = FakeOcppChargePoint("127.0.0.1", bench.bound_port, "GREENUP_058001")
                try:
                    self.assertEqual(bench.wait_for_connected(timeout=5.0), "GREENUP_058001")
                    self.assertEqual(cp.send_ping(b"hb1"), b"hb1")

                    # Fragmented large BootNotification (>126 bytes to cover extended payload + continuation)
                    boot_resp = cp.send_call(
                        "b1",
                        "BootNotification",
                        {
                            "chargePointVendor": "Legrand",
                            "chargePointModel": "Greenup Premium 058001 " + ("X" * 120),
                            "firmwareVersion": "V01.19.02",
                        },
                        fragmented=True,
                    )
                    self.assertEqual(boot_resp[2]["status"], "Accepted")

                    cp.send_call("h1", "Heartbeat", {})
                    cp.send_call(
                        "s1",
                        "StatusNotification",
                        {"connectorId": 1, "errorCode": "NoError", "status": "Available"},
                    )
                    self.assertEqual(bench.wait_for_status(1, "Available")["status"], "Available")

                    # Authorize allowed vs blocked tag
                    auth_ok = cp.send_call("a1", "Authorize", {"idTag": "DEADBEEF"})
                    self.assertEqual(auth_ok[2]["idTagInfo"]["status"], "Accepted")
                    auth_bad = cp.send_call("a2", "Authorize", {"idTag": "BAD_TAG"})
                    self.assertEqual(auth_bad[2]["idTagInfo"]["status"], "Blocked")

                    # CSMS -> CP RemoteStartTransaction via Unix JSON-line control client
                    ctl = OcppBenchClient(sock_path)
                    rstart = ctl.request({"cmd": "remote_start", "id_tag": "DEADBEEF", "connector_id": 1})
                    self.assertTrue(rstart["ok"])
                    self.assertEqual(rstart["payload"]["status"], "Accepted")

                    # CP starts transaction -> MeterValues -> CSMS SetChargingProfile injects txId
                    tx_resp = cp.send_call(
                        "t1",
                        "StartTransaction",
                        {
                            "connectorId": 1,
                            "idTag": "DEADBEEF",
                            "meterStart": 1000,
                            "timestamp": "2026-12-14T13:00:00Z",
                        },
                    )
                    tx_id = tx_resp[2]["transactionId"]
                    self.assertGreater(tx_id, 0)
                    cp.send_call(
                        "m1",
                        "MeterValues",
                        {
                            "connectorId": 1,
                            "transactionId": tx_id,
                            "meterValue": [
                                {
                                    "timestamp": "2026-12-14T13:00:05Z",
                                    "sampledValue": [{"value": "1050", "measurand": "Energy.Active.Import.Register"}],
                                }
                            ],
                        },
                    )

                    prof_res = ctl.request({"cmd": "limit", "limit": 16, "connector_id": 1, "unit": "A"})
                    self.assertTrue(prof_res["ok"])
                    last_action, last_payload = cp.received_calls[-1]
                    self.assertEqual(last_action, "SetChargingProfile")
                    self.assertEqual(last_payload["csChargingProfiles"]["transactionId"], tx_id)
                    self.assertEqual(
                        last_payload["csChargingProfiles"]["chargingSchedule"]["chargingSchedulePeriod"][0]["limit"],
                        16.0,
                    )

                    # RemoteStopTransaction without explicit transaction_id resolves active tx automatically
                    rstop = ctl.request({"cmd": "remote_stop", "connector_id": 1})
                    self.assertTrue(rstop["ok"])
                    self.assertEqual(cp.received_calls[-1], ("RemoteStopTransaction", {"transactionId": tx_id}))

                    stop_resp = cp.send_call(
                        "t2",
                        "StopTransaction",
                        {
                            "transactionId": tx_id,
                            "meterStop": 1450,
                            "timestamp": "2026-12-14T13:05:00Z",
                            "reason": "Remote",
                        },
                    )
                    self.assertEqual(stop_resp[2]["idTagInfo"]["status"], "Accepted")
                    tx_done = bench.wait_for_transaction(1, active=False)
                    self.assertEqual(tx_done.meter_stop, 1450)
                    self.assertEqual(tx_done.stop_reason, "Remote")

                    # Unlock + Reset (CallError propagation)
                    ulock = ctl.request({"cmd": "unlock", "connector_id": 1})
                    self.assertTrue(ulock["ok"])
                    self.assertEqual(ulock["payload"]["status"], "Unlocked")

                    rst = ctl.request({"cmd": "reset", "type": "Hard"})
                    self.assertFalse(rst["ok"])
                    self.assertEqual(rst["message_type"], 4)
                    self.assertEqual(rst["errorCode"], "NotSupported")

                    # JSONL trace file recorded
                    self.assertTrue(os.path.exists(log_path))
                    with open(log_path, "r", encoding="utf-8") as fh:
                        lines = [json.loads(line) for line in fh if line.strip()]
                    self.assertTrue(any(e["action"] == "StartTransaction" for e in lines))
                finally:
                    cp.close()
            finally:
                bench.stop()

    def test_ocpp201_subprotocol_transaction_event_and_csms_calls(self):
        bench = OcppBenchServer(host="127.0.0.1", port=0, protocol="ocpp2.0.1")
        bench.start()
        try:
            sock = socket.create_connection(("127.0.0.1", bench.bound_port), timeout=5.0)
            try:
                key = base64.b64encode(os.urandom(16)).decode("ascii")
                req = (
                    f"GET /GREENUP_201 HTTP/1.1\r\n"
                    f"Host: 127.0.0.1:{bench.bound_port}\r\n"
                    "Upgrade: websocket\r\n"
                    "Connection: Upgrade\r\n"
                    f"Sec-WebSocket-Key: {key}\r\n"
                    "Sec-WebSocket-Protocol: ocpp2.1, ocpp2.0.1\r\n"
                    "Sec-WebSocket-Version: 13\r\n\r\n"
                ).encode("ascii")
                sock.sendall(req)
                raw = b""
                while b"\r\n\r\n" not in raw:
                    raw += sock.recv(1024)
                header_text = raw.split(b"\r\n\r\n", 1)[0].decode("ascii")
                self.assertIn("101 Switching Protocols", header_text)
                self.assertIn("Sec-WebSocket-Protocol: ocpp2.0.1", header_text)

                def send_and_recv(frame_obj):
                    sock.sendall(_ws_mask_frame(OPCODE_TEXT, json.dumps(frame_obj).encode("utf-8")))
                    op, payload = _ws_recv_frame(sock)
                    self.assertEqual(op, OPCODE_TEXT)
                    return json.loads(payload.decode("utf-8"))

                boot = send_and_recv(
                    [
                        2,
                        "b1",
                        "BootNotification",
                        {"reason": "PowerUp", "chargingStation": {"vendorName": "Legrand", "model": "Green'up Premium"}},
                    ]
                )
                self.assertEqual(boot[0], 3)
                self.assertEqual(boot[2]["status"], "Accepted")

                st = send_and_recv(
                    [
                        2,
                        "s1",
                        "StatusNotification",
                        {"timestamp": "2026-12-29T00:00:00Z", "connectorStatus": "Occupied", "evseId": 1, "connectorId": 1},
                    ]
                )
                self.assertEqual(st[0], 3)
                bench.wait_for_status(1, "Occupied", cp_id="GREENUP_201")

                tx_start = send_and_recv(
                    [
                        2,
                        "tx1",
                        "TransactionEvent",
                        {
                            "eventType": "Started",
                            "timestamp": "2026-12-29T00:01:00Z",
                            "triggerReason": "Authorized",
                            "seqNo": 0,
                            "transactionInfo": {"transactionId": "tx-uuid-1", "chargingState": "Charging"},
                            "evse": {"id": 1, "connectorId": 1},
                            "idToken": {"idToken": "TAG201", "type": "ISO14443"},
                            "meterValue": [{"timestamp": "2026-12-29T00:01:00Z", "sampledValue": [{"value": 100}]}],
                        },
                    ]
                )
                self.assertEqual(tx_start[2]["idTokenInfo"]["status"], "Accepted")
                active_tx = bench.wait_for_transaction(1, active=True)
                self.assertEqual(active_tx.transaction_id, "tx-uuid-1")

                # Verify CSMS outgoing RequestStopTransaction uses OCPP 2.0.1 schema
                received = []

                def responder():
                    op, payload = _ws_recv_frame(sock)
                    self.assertEqual(op, OPCODE_TEXT)
                    msg = json.loads(payload.decode("utf-8"))
                    received.append(msg)
                    sock.sendall(_ws_mask_frame(OPCODE_TEXT, json.dumps([3, msg[1], {"status": "Accepted"}]).encode("utf-8")))

                t = threading.Thread(target=responder, daemon=True)
                t.start()
                stop_res = bench.remote_stop(cp_id="GREENUP_201", connector_id=1)
                t.join(timeout=3.0)
                self.assertTrue(stop_res["ok"])
                self.assertEqual(received[0][2], "RequestStopTransaction")
                self.assertEqual(received[0][3], {"transactionId": "tx-uuid-1"})
            finally:
                sock.close()
        finally:
            bench.stop()


if __name__ == "__main__":
    unittest.main()
