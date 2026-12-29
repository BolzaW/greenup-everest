#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""
Standalone OCPP 1.6J / 2.0.1 CSMS test bench (pure Python standard library).

Serves both:
  1. Interactive HIL hardware testing on Windows / Linux (`python3 tools/ocpp_bench.py`)
  2. Automated E2E simulation tests (importable `OcppBenchServer` + JSON-line control socket/TCP)
"""

from __future__ import annotations

import argparse
import asyncio
import base64
from dataclasses import dataclass, field
from datetime import datetime, timezone
import hashlib
import json
import os
import shlex
import signal
import socket
import struct
import sys
import threading
import time
from typing import Any, Callable, Dict, List, Optional, Tuple
import uuid

WS_GUID = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"

OPCODE_CONT = 0x0
OPCODE_TEXT = 0x1
OPCODE_BINARY = 0x2
OPCODE_CLOSE = 0x8
OPCODE_PING = 0x9
OPCODE_PONG = 0xA


def utc_now_iso() -> str:
    return datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%S.%f")[:-3] + "Z"


def _unmask(payload: bytes, mask_key: bytes) -> bytes:
    if not payload:
        return b""
    return bytes(b ^ mask_key[i & 3] for i, b in enumerate(payload))


def _encode_ws_frame(opcode: int, payload: bytes) -> bytes:
    header = bytearray([0x80 | (opcode & 0x0F)])
    length = len(payload)
    if length < 126:
        header.append(length)
    elif length < 65536:
        header.append(126)
        header.extend(struct.pack("!H", length))
    else:
        header.append(127)
        header.extend(struct.pack("!Q", length))
    return bytes(header) + payload


class WebSocketError(Exception):
    pass


class WebSocketConnection:
    """Minimal RFC 6455 server-side WebSocket transport over asyncio streams."""

    def __init__(self, reader: asyncio.StreamReader, writer: asyncio.StreamWriter, path: str, subprotocol: str):
        self.reader = reader
        self.writer = writer
        self.path = path
        self.subprotocol = subprotocol
        self.closed = False
        self._write_lock = asyncio.Lock()

    @classmethod
    async def accept(
        cls,
        reader: asyncio.StreamReader,
        writer: asyncio.StreamWriter,
        preferred_protocol: Optional[str] = None,
    ) -> "WebSocketConnection":
        raw_req = await asyncio.wait_for(reader.readuntil(b"\r\n\r\n"), timeout=10.0)
        lines = raw_req.decode("latin-1", errors="replace").split("\r\n")
        if not lines or " " not in lines[0]:
            raise WebSocketError("Malformed HTTP request line")
        parts = lines[0].split(" ")
        path = parts[1] if len(parts) >= 2 else "/"

        headers: Dict[str, str] = {}
        for line in lines[1:]:
            if ":" in line:
                k, v = line.split(":", 1)
                headers[k.strip().lower()] = v.strip()

        ws_key = headers.get("sec-websocket-key")
        if not ws_key:
            writer.write(b"HTTP/1.1 400 Bad Request\r\nContent-Length: 0\r\n\r\n")
            await writer.drain()
            raise WebSocketError("Missing Sec-WebSocket-Key")

        accept_raw = hashlib.sha1((ws_key + WS_GUID).encode("ascii")).digest()
        accept_b64 = base64.b64encode(accept_raw).decode("ascii")

        requested_protos = [
            p.strip() for p in headers.get("sec-websocket-protocol", "").split(",") if p.strip()
        ]
        chosen_proto = ""
        if preferred_protocol and preferred_protocol != "auto":
            if preferred_protocol in requested_protos:
                chosen_proto = preferred_protocol
            elif requested_protos:
                chosen_proto = requested_protos[0]
        elif "ocpp1.6" in requested_protos:
            chosen_proto = "ocpp1.6"
        elif "ocpp2.0.1" in requested_protos:
            chosen_proto = "ocpp2.0.1"
        elif requested_protos:
            chosen_proto = requested_protos[0]

        resp_lines = [
            "HTTP/1.1 101 Switching Protocols",
            "Upgrade: websocket",
            "Connection: Upgrade",
            f"Sec-WebSocket-Accept: {accept_b64}",
        ]
        if chosen_proto:
            resp_lines.append(f"Sec-WebSocket-Protocol: {chosen_proto}")
        resp_bytes = ("\r\n".join(resp_lines) + "\r\n\r\n").encode("ascii")
        writer.write(resp_bytes)
        await writer.drain()
        return cls(reader, writer, path, chosen_proto)

    async def send_text(self, text: str) -> None:
        if self.closed:
            raise WebSocketError("Connection closed")
        frame = _encode_ws_frame(OPCODE_TEXT, text.encode("utf-8"))
        async with self._write_lock:
            self.writer.write(frame)
            await self.writer.drain()

    async def send_ping(self, payload: bytes = b"ping") -> None:
        if self.closed:
            return
        frame = _encode_ws_frame(OPCODE_PING, payload)
        async with self._write_lock:
            self.writer.write(frame)
            await self.writer.drain()

    async def close(self, code: int = 1000, reason: str = "") -> None:
        if self.closed:
            return
        self.closed = True
        payload = struct.pack("!H", code) + reason.encode("utf-8")[:123]
        try:
            async with self._write_lock:
                self.writer.write(_encode_ws_frame(OPCODE_CLOSE, payload))
                await self.writer.drain()
        except OSError:
            pass
        try:
            self.writer.close()
            await self.writer.wait_closed()
        except OSError:
            pass

    async def _read_single_frame(self) -> Tuple[bool, int, bytes]:
        hdr = await self.reader.readexactly(2)
        b0, b1 = hdr[0], hdr[1]
        fin = bool(b0 & 0x80)
        opcode = b0 & 0x0F
        masked = bool(b1 & 0x80)
        length = b1 & 0x7F
        if length == 126:
            length = struct.unpack("!H", await self.reader.readexactly(2))[0]
        elif length == 127:
            length = struct.unpack("!Q", await self.reader.readexactly(8))[0]
        mask_key = await self.reader.readexactly(4) if masked else b""
        payload = await self.reader.readexactly(length) if length > 0 else b""
        if masked:
            payload = _unmask(payload, mask_key)
        return fin, opcode, payload

    async def recv_text(self) -> Optional[str]:
        """Reads next complete text message, answering PINGs/CLOSE transparently."""
        frag_buf = bytearray()
        in_fragmented = False
        while True:
            try:
                fin, opcode, payload = await self._read_single_frame()
            except (asyncio.IncompleteReadError, ConnectionResetError, EOFError, OSError):
                self.closed = True
                return None

            if opcode == OPCODE_PING:
                try:
                    async with self._write_lock:
                        self.writer.write(_encode_ws_frame(OPCODE_PONG, payload))
                        await self.writer.drain()
                except OSError:
                    self.closed = True
                    return None
                continue
            if opcode == OPCODE_PONG:
                continue
            if opcode == OPCODE_CLOSE:
                await self.close(1000, "")
                return None

            if opcode in (OPCODE_TEXT, OPCODE_BINARY):
                if fin:
                    return payload.decode("utf-8", errors="replace")
                frag_buf = bytearray(payload)
                in_fragmented = True
            elif opcode == OPCODE_CONT and in_fragmented:
                frag_buf.extend(payload)
                if fin:
                    return bytes(frag_buf).decode("utf-8", errors="replace")
            else:
                raise WebSocketError(f"Unexpected WebSocket opcode 0x{opcode:02x}")


@dataclass
class OcppLogEntry:
    seq: int
    timestamp: str
    monotonic_s: float
    charge_point_id: str
    direction: str  # "IN" or "OUT"
    message_type: int  # 2=Call, 3=CallResult, 4=CallError
    message_id: str
    action: str
    payload: Any

    def to_dict(self) -> Dict[str, Any]:
        return {
            "seq": self.seq,
            "timestamp": self.timestamp,
            "monotonic_s": self.monotonic_s,
            "charge_point_id": self.charge_point_id,
            "direction": self.direction,
            "message_type": self.message_type,
            "message_id": self.message_id,
            "action": self.action,
            "payload": self.payload,
        }


@dataclass
class TransactionRecord:
    transaction_id: Any
    connector_id: int
    id_tag: str
    meter_start: int
    start_timestamp: str
    active: bool = True
    meter_stop: Optional[int] = None
    stop_timestamp: Optional[str] = None
    stop_reason: Optional[str] = None
    stop_id_tag: Optional[str] = None
    charging_state: Optional[str] = None

    def to_dict(self) -> Dict[str, Any]:
        return {
            "transaction_id": self.transaction_id,
            "connector_id": self.connector_id,
            "id_tag": self.id_tag,
            "meter_start": self.meter_start,
            "start_timestamp": self.start_timestamp,
            "active": self.active,
            "meter_stop": self.meter_stop,
            "stop_timestamp": self.stop_timestamp,
            "stop_reason": self.stop_reason,
            "stop_id_tag": self.stop_id_tag,
            "charging_state": self.charging_state,
        }


@dataclass
class ChargePointState:
    charge_point_id: str
    connected: bool = False
    remote_addr: str = ""
    protocol: str = "ocpp1.6"
    boot_info: Dict[str, Any] = field(default_factory=dict)
    connectors: Dict[int, Dict[str, Any]] = field(default_factory=dict)
    active_transactions: Dict[int, Any] = field(default_factory=dict)
    meter_values: List[Dict[str, Any]] = field(default_factory=list)
    last_heartbeat: Optional[str] = None
    ws: Optional[WebSocketConnection] = None
    pending_calls: Dict[str, asyncio.Future] = field(default_factory=dict)

    def to_public_dict(self) -> Dict[str, Any]:
        return {
            "charge_point_id": self.charge_point_id,
            "connected": self.connected,
            "remote_addr": self.remote_addr,
            "protocol": self.protocol,
            "boot_info": self.boot_info,
            "connectors": self.connectors,
            "active_transactions": self.active_transactions,
            "last_heartbeat": self.last_heartbeat,
            "meter_values_count": len(self.meter_values),
        }


class OcppBenchServer:
    """Thread-safe OCPP 1.6J / 2.0.1 CSMS test bench running an asyncio WebSocket server in a worker thread."""

    def __init__(
        self,
        host: str = "0.0.0.0",
        port: int = 9000,
        protocol: str = "auto",
        heartbeat_interval: int = 30,
        default_auth_status: str = "Accepted",
        boot_status: str = "Accepted",
        control_tcp: Optional[str] = None,
        control_socket: Optional[str] = None,
        log_json_path: Optional[str] = None,
        on_event: Optional[Callable[[OcppLogEntry], None]] = None,
    ):
        self.host = host
        self.port = port
        self.protocol = protocol
        self.heartbeat_interval = heartbeat_interval
        self.default_auth_status = default_auth_status
        self.boot_status = boot_status
        self.control_tcp = control_tcp
        self.control_socket = control_socket
        self.log_json_path = log_json_path
        self.on_event = on_event

        self.auth_tags: Dict[str, str] = {}
        self._next_tx_id = 100
        self._next_remote_start_id = 1
        self._seq = 0

        self._lock = threading.RLock()
        self._cv = threading.Condition(self._lock)
        self._charge_points: Dict[str, ChargePointState] = {}
        self._history: List[OcppLogEntry] = []
        self._transactions: Dict[Any, TransactionRecord] = {}

        self._loop: Optional[asyncio.AbstractEventLoop] = None
        self._thread: Optional[threading.Thread] = None
        self._ready = threading.Event()
        self._stop_requested = threading.Event()
        self._bound_port: int = port
        self._start_error: Optional[BaseException] = None

    @property
    def bound_port(self) -> int:
        return self._bound_port

    def start(self, timeout: float = 5.0) -> None:
        if self._thread and self._thread.is_alive():
            return
        self._ready.clear()
        self._stop_requested.clear()
        self._start_error = None
        self._thread = threading.Thread(target=self._run_thread, name="ocpp-bench", daemon=True)
        self._thread.start()
        if not self._ready.wait(timeout=timeout):
            raise TimeoutError("Timed out starting OcppBenchServer")
        if self._start_error is not None:
            raise self._start_error

    def stop(self) -> None:
        self._stop_requested.set()
        if self._loop and not self._loop.is_closed():
            self._loop.call_soon_threadsafe(self._loop.stop)
        if self._thread and self._thread.is_alive():
            self._thread.join(timeout=3.0)
        if self.control_socket and os.path.exists(self.control_socket):
            try:
                os.unlink(self.control_socket)
            except OSError:
                pass

    def _run_thread(self) -> None:
        loop = asyncio.new_event_loop()
        asyncio.set_event_loop(loop)
        self._loop = loop
        ws_server = None
        tcp_ctl_server = None
        unix_ctl_server = None
        try:
            async def setup_servers() -> Tuple[Any, Any, Any]:
                ws_srv = await asyncio.start_server(self._handle_ws_client, self.host, self.port)
                if ws_srv.sockets:
                    self._bound_port = ws_srv.sockets[0].getsockname()[1]

                t_srv = None
                if self.control_tcp:
                    c_host, c_port_s = self.control_tcp.rsplit(":", 1)
                    t_srv = await asyncio.start_server(
                        self._handle_control_stream, c_host, int(c_port_s)
                    )

                u_srv = None
                if self.control_socket and hasattr(asyncio, "start_unix_server"):
                    parent = os.path.dirname(self.control_socket)
                    if parent:
                        os.makedirs(parent, exist_ok=True)
                    if os.path.exists(self.control_socket):
                        os.unlink(self.control_socket)
                    u_srv = await asyncio.start_unix_server(
                        self._handle_control_stream, self.control_socket
                    )
                return ws_srv, t_srv, u_srv

            ws_server, tcp_ctl_server, unix_ctl_server = loop.run_until_complete(setup_servers())
            self._ready.set()
            loop.run_forever()
        except BaseException as exc:  # noqa: BLE001
            self._start_error = exc
            self._ready.set()
        finally:
            async def shutdown_async() -> None:
                for cp in list(self._charge_points.values()):
                    if cp.ws and not cp.ws.closed:
                        await cp.ws.close(1001, "Server shutdown")
                for srv in (ws_server, tcp_ctl_server, unix_ctl_server):
                    if srv is not None:
                        srv.close()
                        await srv.wait_closed()

            try:
                if not loop.is_closed():
                    loop.run_until_complete(shutdown_async())
                    pending = asyncio.all_tasks(loop)
                    for task in pending:
                        task.cancel()
                    if pending:
                        loop.run_until_complete(asyncio.gather(*pending, return_exceptions=True))
            except Exception:  # noqa: BLE001
                pass
            loop.close()

    def _record_entry(
        self,
        cp_id: str,
        direction: str,
        message_type: int,
        message_id: str,
        action: str,
        payload: Any,
    ) -> OcppLogEntry:
        with self._cv:
            self._seq += 1
            entry = OcppLogEntry(
                seq=self._seq,
                timestamp=utc_now_iso(),
                monotonic_s=time.monotonic(),
                charge_point_id=cp_id,
                direction=direction,
                message_type=message_type,
                message_id=message_id,
                action=action,
                payload=payload,
            )
            self._history.append(entry)
            if len(self._history) > 2000:
                self._history = self._history[-1000:]
            if self.log_json_path:
                parent = os.path.dirname(self.log_json_path)
                if parent:
                    os.makedirs(parent, exist_ok=True)
                with open(self.log_json_path, "a", encoding="utf-8") as fh:
                    fh.write(json.dumps(entry.to_dict(), ensure_ascii=False) + "\n")
            self._cv.notify_all()
        if self.on_event is not None:
            try:
                self.on_event(entry)
            except Exception:  # noqa: BLE001
                pass
        return entry

    def _resolve_id_tag_status(self, id_tag: str) -> str:
        with self._lock:
            return self.auth_tags.get(id_tag, self.default_auth_status)

    def _extract_cp_id(self, path: str, peer: str) -> str:
        clean = path.split("?", 1)[0].strip("/")
        if clean:
            return clean.split("/")[-1]
        return f"cp_{peer.replace(':', '_')}"

    async def _handle_ws_client(
        self, reader: asyncio.StreamReader, writer: asyncio.StreamWriter
    ) -> None:
        peer_info = writer.get_extra_info("peername")
        peer_str = f"{peer_info[0]}:{peer_info[1]}" if peer_info else "unknown"
        ws: Optional[WebSocketConnection] = None
        cp_id = ""
        try:
            ws = await WebSocketConnection.accept(reader, writer, preferred_protocol=self.protocol)
            cp_id = self._extract_cp_id(ws.path, peer_str)
            with self._cv:
                cp = self._charge_points.get(cp_id)
                if cp is None:
                    cp = ChargePointState(charge_point_id=cp_id)
                    self._charge_points[cp_id] = cp
                elif cp.ws and cp.ws is not ws and not cp.ws.closed:
                    # Drop stale connection on reconnect
                    old_ws = cp.ws
                    self._loop.create_task(old_ws.close(1000, "Replaced by new connection"))  # type: ignore[union-attr]
                cp.ws = ws
                cp.connected = True
                cp.remote_addr = peer_str
                cp.protocol = ws.subprotocol or "ocpp1.6"
                self._cv.notify_all()

            self._record_entry(
                cp_id,
                "IN",
                0,
                "",
                "WebSocketConnected",
                {"remote": peer_str, "path": ws.path, "protocol": ws.subprotocol},
            )

            while True:
                msg_text = await ws.recv_text()
                if msg_text is None:
                    break
                await self._dispatch_ocpp_message(cp_id, ws, msg_text)
        except Exception as exc:  # noqa: BLE001
            if cp_id:
                self._record_entry(cp_id, "IN", 0, "", "WebSocketError", {"error": str(exc)})
        finally:
            if cp_id:
                with self._cv:
                    cp = self._charge_points.get(cp_id)
                    if cp and cp.ws is ws:
                        cp.connected = False
                        cp.ws = None
                        for fut in cp.pending_calls.values():
                            if not fut.done():
                                fut.set_exception(ConnectionError("ChargePoint disconnected"))
                        cp.pending_calls.clear()
                    self._cv.notify_all()
                self._record_entry(cp_id, "IN", 0, "", "WebSocketDisconnected", {"remote": peer_str})
            if ws and not ws.closed:
                await ws.close(1000, "")

    async def _dispatch_ocpp_message(
        self, cp_id: str, ws: WebSocketConnection, raw_text: str
    ) -> None:
        try:
            frame = json.loads(raw_text)
        except json.JSONDecodeError as exc:
            self._record_entry(cp_id, "IN", 0, "", "MalformedJson", {"raw": raw_text, "error": str(exc)})
            return

        if not isinstance(frame, list) or len(frame) < 3:
            self._record_entry(cp_id, "IN", 0, "", "MalformedFrame", {"frame": frame})
            return

        msg_type = frame[0]
        msg_id = str(frame[1])

        if msg_type == 2 and len(frame) >= 4:
            action = str(frame[2])
            payload = frame[3] if isinstance(frame[3], dict) else {}
            self._record_entry(cp_id, "IN", 2, msg_id, action, payload)
            resp_payload = self._handle_incoming_call(cp_id, action, payload)
            out_frame = json.dumps([3, msg_id, resp_payload])
            await ws.send_text(out_frame)
            self._record_entry(cp_id, "OUT", 3, msg_id, action, resp_payload)
        elif msg_type == 3:
            payload = frame[2] if len(frame) >= 3 else {}
            with self._lock:
                cp = self._charge_points.get(cp_id)
                fut = cp.pending_calls.pop(msg_id, None) if cp else None
            self._record_entry(cp_id, "IN", 3, msg_id, "CallResult", payload)
            if fut and not fut.done():
                fut.set_result({"ok": True, "message_type": 3, "payload": payload})
        elif msg_type == 4:
            err_code = str(frame[2]) if len(frame) >= 3 else "GenericError"
            err_desc = str(frame[3]) if len(frame) >= 4 else ""
            err_details = frame[4] if len(frame) >= 5 else {}
            err_obj = {"errorCode": err_code, "errorDescription": err_desc, "errorDetails": err_details}
            with self._lock:
                cp = self._charge_points.get(cp_id)
                fut = cp.pending_calls.pop(msg_id, None) if cp else None
            self._record_entry(cp_id, "IN", 4, msg_id, "CallError", err_obj)
            if fut and not fut.done():
                fut.set_result({"ok": False, "message_type": 4, **err_obj})

    def _handle_incoming_call(self, cp_id: str, action: str, payload: Dict[str, Any]) -> Dict[str, Any]:
        now_iso = utc_now_iso()
        if action == "BootNotification":
            with self._cv:
                cp = self._charge_points[cp_id]
                cp.boot_info = dict(payload)
                status = self.boot_status
                interval = self.heartbeat_interval
                self._cv.notify_all()
            return {"status": status, "currentTime": now_iso, "interval": interval}

        if action == "Heartbeat":
            with self._cv:
                self._charge_points[cp_id].last_heartbeat = now_iso
                self._cv.notify_all()
            return {"currentTime": now_iso}

        if action == "StatusNotification":
            if "connectorStatus" in payload or "evseId" in payload:
                # OCPP 2.0.1 StatusNotification
                evse_id = int(payload.get("evseId", 1))
                with self._cv:
                    cp = self._charge_points[cp_id]
                    cp.connectors[evse_id] = {
                        "status": payload.get("connectorStatus", "Unknown"),
                        "connectorId": int(payload.get("connectorId", 1)),
                        "evseId": evse_id,
                        "errorCode": "NoError",
                        "timestamp": payload.get("timestamp", now_iso),
                    }
                    self._cv.notify_all()
                return {}
            conn_id = int(payload.get("connectorId", 0))
            with self._cv:
                cp = self._charge_points[cp_id]
                cp.connectors[conn_id] = {
                    "status": payload.get("status", "Unknown"),
                    "errorCode": payload.get("errorCode", "NoError"),
                    "info": payload.get("info", ""),
                    "vendorId": payload.get("vendorId", ""),
                    "vendorErrorCode": payload.get("vendorErrorCode", ""),
                    "timestamp": payload.get("timestamp", now_iso),
                }
                self._cv.notify_all()
            return {}

        if action == "Authorize":
            if "idToken" in payload and isinstance(payload["idToken"], dict):
                # OCPP 2.0.1 Authorize
                id_token = str(payload["idToken"].get("idToken", ""))
                return {"idTokenInfo": {"status": self._resolve_id_tag_status(id_token)}}
            id_tag = str(payload.get("idTag", ""))
            return {"idTagInfo": {"status": self._resolve_id_tag_status(id_tag)}}

        if action == "TransactionEvent":
            # OCPP 2.0.1 TransactionEvent (Started / Updated / Ended)
            event_type = str(payload.get("eventType", ""))
            tx_info = payload.get("transactionInfo") or {}
            tx_id_str = str(tx_info.get("transactionId", ""))
            evse_obj = payload.get("evse") or {}
            evse_id = int(evse_obj.get("id", 1))
            ts = str(payload.get("timestamp", now_iso))
            id_token_obj = payload.get("idToken")
            id_token_val = str(id_token_obj.get("idToken", "")) if isinstance(id_token_obj, dict) else ""
            meter_wh = 0
            meter_vals = payload.get("meterValue") or []
            if meter_vals:
                for mv in meter_vals:
                    for sv in mv.get("sampledValue") or []:
                        if sv.get("measurand", "Energy.Active.Import.Register") == "Energy.Active.Import.Register":
                            try:
                                meter_wh = int(round(float(sv.get("value", 0))))
                            except (TypeError, ValueError):
                                pass

            with self._cv:
                cp = self._charge_points[cp_id]
                if meter_vals:
                    cp.meter_values.append(payload)
                    if len(cp.meter_values) > 500:
                        cp.meter_values = cp.meter_values[-250:]
                tx = self._transactions.get(tx_id_str)
                if event_type == "Started" or tx is None:
                    tx = TransactionRecord(
                        transaction_id=tx_id_str,
                        connector_id=evse_id,
                        id_tag=id_token_val,
                        meter_start=meter_wh,
                        start_timestamp=ts,
                        active=(event_type != "Ended"),
                        charging_state=tx_info.get("chargingState"),
                    )
                    self._transactions[tx_id_str] = tx
                if id_token_val and not tx.id_tag:
                    tx.id_tag = id_token_val
                if "chargingState" in tx_info:
                    tx.charging_state = str(tx_info["chargingState"])
                if event_type == "Ended":
                    tx.active = False
                    tx.meter_stop = meter_wh
                    tx.stop_timestamp = ts
                    if "stoppedReason" in tx_info:
                        tx.stop_reason = str(tx_info["stoppedReason"])
                    elif "triggerReason" in payload:
                        tx.stop_reason = str(payload["triggerReason"])
                    if id_token_val:
                        tx.stop_id_tag = id_token_val
                    for c_id, active_id in list(cp.active_transactions.items()):
                        if active_id == tx_id_str:
                            del cp.active_transactions[c_id]
                else:
                    tx.active = True
                    cp.active_transactions[evse_id] = tx_id_str
                self._cv.notify_all()
            if id_token_val:
                return {"idTokenInfo": {"status": self._resolve_id_tag_status(id_token_val)}}
            return {}

        if action == "StartTransaction":
            conn_id = int(payload.get("connectorId", 1))
            id_tag = str(payload.get("idTag", ""))
            meter_start = int(payload.get("meterStart", 0))
            start_ts = str(payload.get("timestamp", now_iso))
            tag_status = self._resolve_id_tag_status(id_tag)
            with self._cv:
                self._next_tx_id += 1
                tx_id = self._next_tx_id
                self._transactions[tx_id] = TransactionRecord(
                    transaction_id=tx_id,
                    connector_id=conn_id,
                    id_tag=id_tag,
                    meter_start=meter_start,
                    start_timestamp=start_ts,
                    active=(tag_status == "Accepted"),
                )
                if tag_status == "Accepted":
                    self._charge_points[cp_id].active_transactions[conn_id] = tx_id
                self._cv.notify_all()
            return {"transactionId": tx_id, "idTagInfo": {"status": tag_status}}

        if action == "StopTransaction":
            tx_id = int(payload.get("transactionId", 0))
            meter_stop = int(payload.get("meterStop", 0))
            stop_ts = str(payload.get("timestamp", now_iso))
            reason = payload.get("reason")
            stop_id_tag = payload.get("idTag")
            with self._cv:
                tx = self._transactions.get(tx_id)
                if tx is not None:
                    tx.active = False
                    tx.meter_stop = meter_stop
                    tx.stop_timestamp = stop_ts
                    tx.stop_reason = str(reason) if reason is not None else None
                    tx.stop_id_tag = str(stop_id_tag) if stop_id_tag is not None else None
                cp = self._charge_points[cp_id]
                for c_id, active_id in list(cp.active_transactions.items()):
                    if active_id == tx_id:
                        del cp.active_transactions[c_id]
                self._cv.notify_all()
            resp_status = (
                self._resolve_id_tag_status(str(stop_id_tag)) if stop_id_tag else "Accepted"
            )
            return {"idTagInfo": {"status": resp_status}}

        if action == "MeterValues":
            with self._cv:
                cp = self._charge_points[cp_id]
                cp.meter_values.append(payload)
                if len(cp.meter_values) > 500:
                    cp.meter_values = cp.meter_values[-250:]
                self._cv.notify_all()
            return {}

        if action == "DataTransfer":
            return {"status": "Accepted"}

        if action in (
            "DiagnosticsStatusNotification",
            "FirmwareStatusNotification",
            "SecurityEventNotification",
            "SignedFirmwareStatusNotification",
            "LogStatusNotification",
            "NotifyEvent",
            "NotifyReport",
            "NotifyMonitoringReport",
            "ClearedChargingLimit",
            "ReportChargingProfiles",
        ):
            return {}

        return {}

    # ------------------------------------------------------------------
    # Thread-safe inspection & wait helpers for E2E tests / CLI
    # ------------------------------------------------------------------

    def resolve_cp_id(self, cp_id: Optional[str] = None) -> str:
        with self._lock:
            if cp_id:
                if cp_id not in self._charge_points:
                    raise KeyError(f"Unknown charge point '{cp_id}'")
                return cp_id
            connected_ids = [cid for cid, cp in self._charge_points.items() if cp.connected]
            if len(connected_ids) == 1:
                return connected_ids[0]
            if connected_ids:
                return connected_ids[0]
            if self._charge_points:
                return next(iter(self._charge_points))
            raise RuntimeError("No ChargePoint connected yet")

    def status(self, cp_id: Optional[str] = None) -> Dict[str, Any]:
        with self._lock:
            cps = (
                {cp_id: self._charge_points[cp_id].to_public_dict()}
                if cp_id and cp_id in self._charge_points
                else {cid: cp.to_public_dict() for cid, cp in self._charge_points.items()}
            )
            return {
                "ok": True,
                "bound_port": self._bound_port,
                "default_auth_status": self.default_auth_status,
                "boot_status": self.boot_status,
                "auth_tags": dict(self.auth_tags),
                "charge_points": cps,
                "transactions": {tid: tx.to_dict() for tid, tx in self._transactions.items()},
                "history_len": len(self._history),
            }

    def history(
        self,
        limit: Optional[int] = None,
        action: Optional[str] = None,
        direction: Optional[str] = None,
        cp_id: Optional[str] = None,
    ) -> List[Dict[str, Any]]:
        with self._lock:
            items = [
                e.to_dict()
                for e in self._history
                if (action is None or e.action == action)
                and (direction is None or e.direction == direction)
                and (cp_id is None or e.charge_point_id == cp_id)
            ]
            if limit is not None and limit > 0:
                items = items[-limit:]
            return items

    def clear_history(self) -> None:
        with self._cv:
            self._history.clear()
            self._cv.notify_all()

    def set_auth_policy(
        self,
        default_status: Optional[str] = None,
        tag: Optional[str] = None,
        tag_status: Optional[str] = None,
    ) -> Dict[str, Any]:
        with self._cv:
            if default_status is not None:
                self.default_auth_status = default_status
            if tag is not None:
                if tag_status is None:
                    self.auth_tags.pop(tag, None)
                else:
                    self.auth_tags[tag] = tag_status
            self._cv.notify_all()
            return {"ok": True, "default_auth_status": self.default_auth_status, "auth_tags": dict(self.auth_tags)}

    def wait_until(self, predicate: Callable[[], Any], timeout: float = 10.0, desc: str = "condition") -> Any:
        deadline = time.monotonic() + timeout
        with self._cv:
            while True:
                res = predicate()
                if res:
                    return res
                remaining = deadline - time.monotonic()
                if remaining <= 0:
                    raise TimeoutError(f"Timed out waiting for {desc} after {timeout:.1f}s")
                self._cv.wait(timeout=remaining)

    def wait_for_connected(self, cp_id: Optional[str] = None, timeout: float = 15.0) -> str:
        def _check() -> Optional[str]:
            if cp_id:
                cp = self._charge_points.get(cp_id)
                return cp_id if (cp and cp.connected) else None
            for cid, cp in self._charge_points.items():
                if cp.connected:
                    return cid
            return None

        return self.wait_until(_check, timeout=timeout, desc="ChargePoint connection")

    def wait_for_status(
        self,
        connector_id: int,
        expected_status: str,
        cp_id: Optional[str] = None,
        min_seq: Optional[int] = None,
        timeout: float = 15.0,
    ) -> Dict[str, Any]:
        if min_seq is not None:
            msg = self.wait_for_message(
                "StatusNotification",
                min_seq=min_seq,
                predicate=lambda m: (
                    (cp_id is None or m.get("charge_point_id") == cp_id)
                    and m["payload"].get("connectorId") == connector_id
                    and m["payload"].get("status") == expected_status
                ),
                timeout=timeout,
            )
            return msg["payload"]

        def _check() -> Optional[Dict[str, Any]]:
            for cid, cp in self._charge_points.items():
                if cp_id and cid != cp_id:
                    continue
                conn = cp.connectors.get(connector_id)
                if conn and conn.get("status") == expected_status:
                    return conn
            return None

        return self.wait_until(
            _check, timeout=timeout, desc=f"connector {connector_id} status={expected_status}"
        )

    def wait_for_transaction(
        self,
        connector_id: int = 1,
        active: bool = True,
        transaction_id: Optional[int] = None,
        timeout: float = 15.0,
    ) -> TransactionRecord:
        def _check() -> Optional[TransactionRecord]:
            for tx in reversed(list(self._transactions.values())):
                if transaction_id is not None and tx.transaction_id != transaction_id:
                    continue
                if tx.connector_id == connector_id and tx.active == active:
                    return tx
            return None

        return self.wait_until(
            _check,
            timeout=timeout,
            desc=f"transaction connector={connector_id} active={active} tx_id={transaction_id}",
        )

    def wait_for_message(
        self,
        action: str,
        min_seq: int = 0,
        predicate: Optional[Callable[[Dict[str, Any]], bool]] = None,
        timeout: float = 15.0,
    ) -> Dict[str, Any]:
        def _check() -> Optional[Dict[str, Any]]:
            for e in self._history:
                if e.seq <= min_seq or e.action != action:
                    continue
                d = e.to_dict()
                if predicate is None or predicate(d):
                    return d
            return None

        return self.wait_until(_check, timeout=timeout, desc=f"OCPP message {action}")

    # ------------------------------------------------------------------
    # Outgoing CSMS -> ChargePoint RPC commands
    # ------------------------------------------------------------------

    async def _send_call_async(
        self, cp_id: str, action: str, payload: Dict[str, Any], timeout: float
    ) -> Dict[str, Any]:
        with self._lock:
            cp = self._charge_points.get(cp_id)
            if not cp or not cp.connected or not cp.ws:
                raise ConnectionError(f"ChargePoint '{cp_id}' is not connected")
            ws = cp.ws
            msg_id = uuid.uuid4().hex[:16]
            fut: asyncio.Future = self._loop.create_future()  # type: ignore[union-attr]
            cp.pending_calls[msg_id] = fut

        frame_str = json.dumps([2, msg_id, action, payload])
        await ws.send_text(frame_str)
        self._record_entry(cp_id, "OUT", 2, msg_id, action, payload)

        try:
            return await asyncio.wait_for(fut, timeout=timeout)
        except asyncio.TimeoutError as exc:
            with self._lock:
                cp2 = self._charge_points.get(cp_id)
                if cp2:
                    cp2.pending_calls.pop(msg_id, None)
            raise TimeoutError(f"OCPP call {action} ({msg_id}) timed out after {timeout:.1f}s") from exc

    def send_call(
        self,
        action: str,
        payload: Optional[Dict[str, Any]] = None,
        cp_id: Optional[str] = None,
        timeout: float = 10.0,
    ) -> Dict[str, Any]:
        if not self._loop or self._loop.is_closed():
            raise RuntimeError("OcppBenchServer is not running")
        target_cp = self.resolve_cp_id(cp_id)
        cfut = asyncio.run_coroutine_threadsafe(
            self._send_call_async(target_cp, action, payload or {}, timeout), self._loop
        )
        return cfut.result(timeout=timeout + 2.0)

    def _is_ocpp2(self, cp_id: Optional[str] = None) -> bool:
        target_cp = self.resolve_cp_id(cp_id)
        with self._lock:
            cp = self._charge_points.get(target_cp)
            proto = cp.protocol if cp else self.protocol
        return proto.startswith("ocpp2")

    def remote_start(
        self,
        id_tag: str = "E2E_TAG",
        connector_id: int = 1,
        charging_profile: Optional[Dict[str, Any]] = None,
        cp_id: Optional[str] = None,
        timeout: float = 10.0,
    ) -> Dict[str, Any]:
        target_cp = self.resolve_cp_id(cp_id)
        if self._is_ocpp2(target_cp):
            with self._lock:
                rs_id = self._next_remote_start_id
                self._next_remote_start_id += 1
            payload_v2: Dict[str, Any] = {
                "evseId": connector_id,
                "remoteStartId": rs_id,
                "idToken": {"idToken": id_tag, "type": "ISO14443"},
            }
            if charging_profile is not None:
                payload_v2["chargingProfile"] = charging_profile
            return self.send_call("RequestStartTransaction", payload_v2, cp_id=target_cp, timeout=timeout)
        payload: Dict[str, Any] = {"connectorId": connector_id, "idTag": id_tag}
        if charging_profile is not None:
            payload["chargingProfile"] = charging_profile
        return self.send_call("RemoteStartTransaction", payload, cp_id=target_cp, timeout=timeout)

    def remote_stop(
        self,
        transaction_id: Optional[Any] = None,
        connector_id: Optional[int] = None,
        cp_id: Optional[str] = None,
        timeout: float = 10.0,
    ) -> Dict[str, Any]:
        target_cp = self.resolve_cp_id(cp_id)
        tx_id = transaction_id
        if tx_id is None:
            with self._lock:
                cp = self._charge_points[target_cp]
                if connector_id is not None and connector_id in cp.active_transactions:
                    tx_id = cp.active_transactions[connector_id]
                elif cp.active_transactions:
                    tx_id = next(reversed(list(cp.active_transactions.values())))
                elif self._transactions:
                    tx_id = next(reversed(list(self._transactions.keys())))
        if tx_id is None:
            raise RuntimeError("No active transaction found to stop")
        if self._is_ocpp2(target_cp):
            return self.send_call(
                "RequestStopTransaction", {"transactionId": str(tx_id)}, cp_id=target_cp, timeout=timeout
            )
        return self.send_call(
            "RemoteStopTransaction", {"transactionId": int(tx_id)}, cp_id=target_cp, timeout=timeout
        )

    def set_charging_profile(
        self,
        limit: float,
        connector_id: int = 1,
        unit: str = "A",
        purpose: str = "TxProfile",
        stack_level: int = 0,
        transaction_id: Optional[Any] = None,
        charging_profile_id: int = 1,
        number_phases: Optional[int] = None,
        cp_id: Optional[str] = None,
        timeout: float = 10.0,
    ) -> Dict[str, Any]:
        target_cp = self.resolve_cp_id(cp_id)
        norm_unit = "W" if unit.upper().startswith("W") or unit.lower() == "power" else "A"
        period: Dict[str, Any] = {"startPeriod": 0, "limit": limit}
        if number_phases is not None:
            period["numberPhases"] = number_phases
        if self._is_ocpp2(target_cp):
            v2_purpose = purpose
            if v2_purpose == "ChargePointMaxProfile":
                v2_purpose = "ChargingStationMaxProfile"
            profile_v2: Dict[str, Any] = {
                "id": charging_profile_id,
                "stackLevel": stack_level,
                "chargingProfilePurpose": v2_purpose,
                "chargingProfileKind": "Relative" if v2_purpose == "TxProfile" else "Absolute",
                "chargingSchedule": [
                    {
                        "id": 1,
                        "chargingRateUnit": norm_unit,
                        "chargingSchedulePeriod": [period],
                    }
                ],
            }
            if v2_purpose == "TxProfile":
                tx_id = transaction_id
                if tx_id is None:
                    with self._lock:
                        tx_id = self._charge_points[target_cp].active_transactions.get(connector_id)
                if tx_id is not None:
                    profile_v2["transactionId"] = str(tx_id)
            return self.send_call(
                "SetChargingProfile",
                {"evseId": connector_id, "chargingProfile": profile_v2},
                cp_id=target_cp,
                timeout=timeout,
            )
        profile: Dict[str, Any] = {
            "chargingProfileId": charging_profile_id,
            "stackLevel": stack_level,
            "chargingProfilePurpose": purpose,
            "chargingProfileKind": "Relative" if purpose == "TxProfile" else "Absolute",
            "chargingSchedule": {
                "chargingRateUnit": norm_unit,
                "chargingSchedulePeriod": [period],
            },
        }
        if purpose == "TxProfile":
            tx_id = transaction_id
            if tx_id is None:
                with self._lock:
                    tx_id = self._charge_points[target_cp].active_transactions.get(connector_id)
            if tx_id is not None:
                profile["transactionId"] = tx_id
        return self.send_call(
            "SetChargingProfile",
            {"connectorId": connector_id, "csChargingProfiles": profile},
            cp_id=target_cp,
            timeout=timeout,
        )

    def clear_charging_profile(
        self,
        profile_id: Optional[int] = None,
        connector_id: Optional[int] = None,
        purpose: Optional[str] = None,
        stack_level: Optional[int] = None,
        cp_id: Optional[str] = None,
        timeout: float = 10.0,
    ) -> Dict[str, Any]:
        target_cp = self.resolve_cp_id(cp_id)
        if self._is_ocpp2(target_cp):
            payload_v2: Dict[str, Any] = {}
            if profile_id is not None:
                payload_v2["chargingProfileId"] = profile_id
            criteria: Dict[str, Any] = {}
            if connector_id is not None:
                criteria["evseId"] = connector_id
            if purpose is not None:
                criteria["chargingProfilePurpose"] = purpose
            if stack_level is not None:
                criteria["stackLevel"] = stack_level
            if criteria:
                payload_v2["chargingProfileCriteria"] = criteria
            return self.send_call("ClearChargingProfile", payload_v2, cp_id=target_cp, timeout=timeout)
        payload: Dict[str, Any] = {}
        if profile_id is not None:
            payload["id"] = profile_id
        if connector_id is not None:
            payload["connectorId"] = connector_id
        if purpose is not None:
            payload["chargingProfilePurpose"] = purpose
        if stack_level is not None:
            payload["stackLevel"] = stack_level
        return self.send_call("ClearChargingProfile", payload, cp_id=target_cp, timeout=timeout)

    def unlock_connector(
        self, connector_id: int = 1, cp_id: Optional[str] = None, timeout: float = 10.0
    ) -> Dict[str, Any]:
        target_cp = self.resolve_cp_id(cp_id)
        if self._is_ocpp2(target_cp):
            return self.send_call(
                "UnlockConnector", {"evseId": connector_id, "connectorId": 1}, cp_id=target_cp, timeout=timeout
            )
        return self.send_call(
            "UnlockConnector", {"connectorId": connector_id}, cp_id=target_cp, timeout=timeout
        )

    def change_availability(
        self,
        connector_id: int = 1,
        availability_type: str = "Operative",
        cp_id: Optional[str] = None,
        timeout: float = 10.0,
    ) -> Dict[str, Any]:
        target_cp = self.resolve_cp_id(cp_id)
        if self._is_ocpp2(target_cp):
            payload_v2: Dict[str, Any] = {"operationalStatus": availability_type}
            if connector_id > 0:
                payload_v2["evse"] = {"id": connector_id}
            return self.send_call("ChangeAvailability", payload_v2, cp_id=target_cp, timeout=timeout)
        return self.send_call(
            "ChangeAvailability",
            {"connectorId": connector_id, "type": availability_type},
            cp_id=target_cp,
            timeout=timeout,
        )

    def trigger_message(
        self,
        requested_message: str = "StatusNotification",
        connector_id: Optional[int] = None,
        cp_id: Optional[str] = None,
        timeout: float = 10.0,
    ) -> Dict[str, Any]:
        payload: Dict[str, Any] = {"requestedMessage": requested_message}
        if connector_id is not None:
            payload["connectorId"] = connector_id
        return self.send_call("TriggerMessage", payload, cp_id=cp_id, timeout=timeout)

    def reset(
        self, reset_type: str = "Soft", cp_id: Optional[str] = None, timeout: float = 10.0
    ) -> Dict[str, Any]:
        return self.send_call("Reset", {"type": reset_type}, cp_id=cp_id, timeout=timeout)

    def get_configuration(
        self, keys: Optional[List[str]] = None, cp_id: Optional[str] = None, timeout: float = 10.0
    ) -> Dict[str, Any]:
        payload = {"key": keys} if keys else {}
        return self.send_call("GetConfiguration", payload, cp_id=cp_id, timeout=timeout)

    def change_configuration(
        self, key: str, value: str, cp_id: Optional[str] = None, timeout: float = 10.0
    ) -> Dict[str, Any]:
        return self.send_call(
            "ChangeConfiguration", {"key": key, "value": value}, cp_id=cp_id, timeout=timeout
        )

    def reserve_now(
        self,
        connector_id: int,
        expiry_date: str,
        id_tag: str,
        reservation_id: int = 1,
        parent_id_tag: Optional[str] = None,
        cp_id: Optional[str] = None,
        timeout: float = 10.0,
    ) -> Dict[str, Any]:
        payload: Dict[str, Any] = {
            "connectorId": connector_id,
            "expiryDate": expiry_date,
            "idTag": id_tag,
            "reservationId": reservation_id,
        }
        if parent_id_tag:
            payload["parentIdTag"] = parent_id_tag
        return self.send_call("ReserveNow", payload, cp_id=cp_id, timeout=timeout)

    def cancel_reservation(
        self, reservation_id: int = 1, cp_id: Optional[str] = None, timeout: float = 10.0
    ) -> Dict[str, Any]:
        return self.send_call(
            "CancelReservation", {"reservationId": reservation_id}, cp_id=cp_id, timeout=timeout
        )

    # ------------------------------------------------------------------
    # JSON-line control server (TCP / Unix socket)
    # ------------------------------------------------------------------

    async def _handle_control_stream(
        self, reader: asyncio.StreamReader, writer: asyncio.StreamWriter
    ) -> None:
        try:
            while True:
                raw_line = await reader.readline()
                if not raw_line:
                    break
                line = raw_line.decode("utf-8", errors="replace").strip()
                if not line:
                    continue
                reply = await asyncio.to_thread(self.handle_control_request, line)
                writer.write((reply + "\n").encode("utf-8"))
                await writer.drain()
        except (OSError, ConnectionResetError):
            pass
        finally:
            try:
                writer.close()
                await writer.wait_closed()
            except OSError:
                pass

    def handle_control_request(self, json_line: str) -> str:
        try:
            req = json.loads(json_line)
        except json.JSONDecodeError as exc:
            return json.dumps({"ok": False, "error": f"invalid json: {exc}"})

        cmd = req.get("cmd")
        cp_id = req.get("cp_id")
        timeout = float(req.get("timeout", 10.0))

        try:
            if cmd == "status":
                return json.dumps(self.status(cp_id))
            if cmd == "history":
                return json.dumps(
                    {
                        "ok": True,
                        "history": self.history(
                            limit=req.get("limit"),
                            action=req.get("action"),
                            direction=req.get("direction"),
                            cp_id=cp_id,
                        ),
                    }
                )
            if cmd == "clear_history":
                self.clear_history()
                return json.dumps({"ok": True})
            if cmd == "set_auth":
                res = self.set_auth_policy(
                    default_status=req.get("default_status"),
                    tag=req.get("tag"),
                    tag_status=req.get("tag_status"),
                )
                return json.dumps(res)
            if cmd == "wait_connected":
                cid = self.wait_for_connected(cp_id=cp_id, timeout=timeout)
                return json.dumps({"ok": True, "charge_point_id": cid})
            if cmd == "wait_status":
                conn_id = int(req.get("connector_id", 1))
                st = str(req["status"])
                conn = self.wait_for_status(conn_id, st, cp_id=cp_id, timeout=timeout)
                return json.dumps({"ok": True, "connector": conn})
            if cmd == "wait_tx":
                conn_id = int(req.get("connector_id", 1))
                active = bool(req.get("active", True))
                tx = self.wait_for_transaction(conn_id, active=active, timeout=timeout)
                return json.dumps({"ok": True, "transaction": tx.to_dict()})
            if cmd == "wait_message":
                action = str(req["action"])
                min_seq = int(req.get("min_seq", 0))
                entry = self.wait_for_message(action, min_seq=min_seq, timeout=timeout)
                return json.dumps({"ok": True, "message": entry})
            if cmd == "remote_start":
                return json.dumps(
                    self.remote_start(
                        id_tag=str(req.get("id_tag", "E2E_TAG")),
                        connector_id=int(req.get("connector_id", 1)),
                        charging_profile=req.get("charging_profile"),
                        cp_id=cp_id,
                        timeout=timeout,
                    )
                )
            if cmd == "remote_stop":
                return json.dumps(
                    self.remote_stop(
                        transaction_id=req.get("transaction_id"),
                        connector_id=req.get("connector_id"),
                        cp_id=cp_id,
                        timeout=timeout,
                    )
                )
            if cmd == "limit":
                return json.dumps(
                    self.set_charging_profile(
                        limit=float(req["limit"]),
                        connector_id=int(req.get("connector_id", 1)),
                        unit=str(req.get("unit", "A")),
                        purpose=str(req.get("purpose", "TxProfile")),
                        stack_level=int(req.get("stack_level", 0)),
                        transaction_id=req.get("transaction_id"),
                        charging_profile_id=int(req.get("charging_profile_id", 1)),
                        number_phases=req.get("number_phases"),
                        cp_id=cp_id,
                        timeout=timeout,
                    )
                )
            if cmd == "clear_profile":
                return json.dumps(
                    self.clear_charging_profile(
                        profile_id=req.get("id"),
                        connector_id=req.get("connector_id"),
                        purpose=req.get("purpose"),
                        stack_level=req.get("stack_level"),
                        cp_id=cp_id,
                        timeout=timeout,
                    )
                )
            if cmd == "unlock":
                return json.dumps(
                    self.unlock_connector(
                        connector_id=int(req.get("connector_id", 1)), cp_id=cp_id, timeout=timeout
                    )
                )
            if cmd == "availability":
                return json.dumps(
                    self.change_availability(
                        connector_id=int(req.get("connector_id", 1)),
                        availability_type=str(req.get("type", "Operative")),
                        cp_id=cp_id,
                        timeout=timeout,
                    )
                )
            if cmd == "trigger":
                return json.dumps(
                    self.trigger_message(
                        requested_message=str(req.get("requested_message", "StatusNotification")),
                        connector_id=req.get("connector_id"),
                        cp_id=cp_id,
                        timeout=timeout,
                    )
                )
            if cmd == "reset":
                return json.dumps(
                    self.reset(reset_type=str(req.get("type", "Soft")), cp_id=cp_id, timeout=timeout)
                )
            if cmd == "get_config":
                return json.dumps(
                    self.get_configuration(keys=req.get("keys"), cp_id=cp_id, timeout=timeout)
                )
            if cmd == "set_config":
                return json.dumps(
                    self.change_configuration(
                        key=str(req["key"]), value=str(req["value"]), cp_id=cp_id, timeout=timeout
                    )
                )
            if cmd == "raw":
                return json.dumps(
                    self.send_call(
                        action=str(req["action"]),
                        payload=req.get("payload", {}),
                        cp_id=cp_id,
                        timeout=timeout,
                    )
                )
            return json.dumps({"ok": False, "error": f"unknown cmd '{cmd}'"})
        except Exception as exc:  # noqa: BLE001
            return json.dumps({"ok": False, "error": str(exc)})


class OcppBenchClient:
    """Synchronous JSON-line client for controlling a remote/daemon `ocpp_bench.py` process."""

    def __init__(self, endpoint: str):
        self.endpoint = endpoint

    def request(self, payload: Dict[str, Any], timeout: float = 15.0) -> Dict[str, Any]:
        if ":" in self.endpoint and not self.endpoint.startswith("/"):
            host, port_s = self.endpoint.rsplit(":", 1)
            sock = socket.create_connection((host, int(port_s)), timeout=timeout)
        else:
            sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            sock.settimeout(timeout)
            sock.connect(self.endpoint)
        with sock:
            sock.sendall((json.dumps(payload) + "\n").encode("utf-8"))
            chunks: List[bytes] = []
            while True:
                data = sock.recv(4096)
                if not data:
                    break
                chunks.append(data)
                if b"\n" in data:
                    break
            raw = b"".join(chunks).decode("utf-8", errors="replace").splitlines()[0]
            return json.loads(raw)


def _print_repl_help() -> None:
    print(
        """OCPP 1.6J Test Bench commands:
  status                                  Show connected ChargePoint(s), connectors, active txs
  history [n] [action]                    Show last N OCPP messages (default 20)
  tx                                      Show all recorded transactions
  remote_start <idTag> [connectorId=1]    Send RemoteStartTransaction (alias: start)
  remote_stop [txId] [connectorId]        Send RemoteStopTransaction (alias: stop)
  limit <value> [conn=1] [A|W] [purpose]  Send SetChargingProfile (default TxProfile, A)
  clear_profile [conn] [purpose]          Send ClearChargingProfile
  unlock [connectorId=1]                  Send UnlockConnector
  availability <Operative|Inoperative> [conn=1]  Send ChangeAvailability (alias: avail)
  trigger <Message> [conn]                Send TriggerMessage (StatusNotification, MeterValues...)
  reset [Soft|Hard]                       Send Reset
  get_config [key1 key2...]               Send GetConfiguration
  set_config <key> <value>                Send ChangeConfiguration
  auth_default <Accepted|Blocked|...>     Set default Authorize / StartTransaction status
  auth_tag <idTag> <Status|clear>         Override authorization status for a specific idTag
  raw <Action> <JSON_Payload>             Send arbitrary OCPP 1.6J Call frame
  clear_history                           Clear logged OCPP history
  help                                    Show this help
  quit / exit                             Stop server"""
    )


def _format_event_line(entry: OcppLogEntry) -> str:
    arrow = "<<" if entry.direction == "IN" else ">>"
    kind = {0: "EVT", 2: "CALL", 3: "RESP", 4: "ERR"}.get(entry.message_type, "MSG")
    payload_s = json.dumps(entry.payload, ensure_ascii=False)
    if len(payload_s) > 220:
        payload_s = payload_s[:217] + "..."
    return f"[{entry.timestamp}] {arrow} {entry.charge_point_id} {kind} {entry.action} {payload_s}"


def _run_repl(bench: OcppBenchServer) -> None:
    _print_repl_help()
    while True:
        try:
            raw = input("ocpp> ")
        except (EOFError, KeyboardInterrupt):
            print()
            break
        raw = raw.strip()
        if not raw:
            continue
        try:
            parts = shlex.split(raw)
        except ValueError as exc:
            print(f"Parse error: {exc}")
            continue
        cmd = parts[0].lower()
        args = parts[1:]

        try:
            if cmd in ("quit", "exit"):
                break
            if cmd == "help":
                _print_repl_help()
            elif cmd == "status":
                print(json.dumps(bench.status(), indent=2, ensure_ascii=False))
            elif cmd == "tx":
                print(json.dumps(bench.status()["transactions"], indent=2, ensure_ascii=False))
            elif cmd == "history":
                limit = int(args[0]) if args else 20
                action = args[1] if len(args) >= 2 else None
                for item in bench.history(limit=limit, action=action):
                    print(json.dumps(item, ensure_ascii=False))
            elif cmd == "clear_history":
                bench.clear_history()
                print("History cleared.")
            elif cmd in ("remote_start", "start"):
                id_tag = args[0] if args else "TEST_TAG"
                conn = int(args[1]) if len(args) >= 2 else 1
                print(json.dumps(bench.remote_start(id_tag=id_tag, connector_id=conn), indent=2))
            elif cmd in ("remote_stop", "stop"):
                tx_id = int(args[0]) if args else None
                conn = int(args[1]) if len(args) >= 2 else None
                print(json.dumps(bench.remote_stop(transaction_id=tx_id, connector_id=conn), indent=2))
            elif cmd == "limit":
                if not args:
                    print("Usage: limit <value> [connectorId=1] [A|W] [TxProfile|TxDefaultProfile|ChargePointMaxProfile]")
                    continue
                val = float(args[0])
                conn = int(args[1]) if len(args) >= 2 else 1
                unit = args[2] if len(args) >= 3 else "A"
                purpose = args[3] if len(args) >= 4 else "TxProfile"
                print(
                    json.dumps(
                        bench.set_charging_profile(
                            limit=val, connector_id=conn, unit=unit, purpose=purpose
                        ),
                        indent=2,
                    )
                )
            elif cmd == "clear_profile":
                conn = int(args[0]) if args else None
                purpose = args[1] if len(args) >= 2 else None
                print(
                    json.dumps(
                        bench.clear_charging_profile(connector_id=conn, purpose=purpose), indent=2
                    )
                )
            elif cmd == "unlock":
                conn = int(args[0]) if args else 1
                print(json.dumps(bench.unlock_connector(connector_id=conn), indent=2))
            elif cmd in ("availability", "avail"):
                if not args:
                    print("Usage: availability <Operative|Inoperative> [connectorId=1]")
                    continue
                avail = args[0]
                conn = int(args[1]) if len(args) >= 2 else 1
                print(
                    json.dumps(
                        bench.change_availability(connector_id=conn, availability_type=avail),
                        indent=2,
                    )
                )
            elif cmd == "trigger":
                msg = args[0] if args else "StatusNotification"
                conn = int(args[1]) if len(args) >= 2 else None
                print(
                    json.dumps(
                        bench.trigger_message(requested_message=msg, connector_id=conn), indent=2
                    )
                )
            elif cmd == "reset":
                rtype = args[0] if args else "Soft"
                print(json.dumps(bench.reset(reset_type=rtype), indent=2))
            elif cmd == "get_config":
                keys = args if args else None
                print(json.dumps(bench.get_configuration(keys=keys), indent=2))
            elif cmd == "set_config":
                if len(args) < 2:
                    print("Usage: set_config <key> <value>")
                    continue
                print(json.dumps(bench.change_configuration(args[0], args[1]), indent=2))
            elif cmd == "auth_default":
                if not args:
                    print("Usage: auth_default <Accepted|Blocked|Expired|Invalid|ConcurrentTx>")
                    continue
                print(json.dumps(bench.set_auth_policy(default_status=args[0]), indent=2))
            elif cmd == "auth_tag":
                if len(args) < 2:
                    print("Usage: auth_tag <idTag> <Accepted|Blocked|...|clear>")
                    continue
                tag_st = None if args[1].lower() == "clear" else args[1]
                print(json.dumps(bench.set_auth_policy(tag=args[0], tag_status=tag_st), indent=2))
            elif cmd == "raw":
                if not args:
                    print("Usage: raw <Action> [JSON_Payload]")
                    continue
                action = args[0]
                payload = json.loads(" ".join(args[1:])) if len(args) >= 2 else {}
                print(json.dumps(bench.send_call(action, payload), indent=2))
            else:
                print(f"Unknown command '{cmd}' (type 'help')")
        except Exception as exc:  # noqa: BLE001
            print(f"[ERROR] {exc}")


def main(argv: Optional[List[str]] = None) -> int:
    parser = argparse.ArgumentParser(description="Standalone OCPP 1.6J / 2.0.1 CSMS test bench")
    parser.add_argument("--host", default="0.0.0.0", help="WebSocket bind host (default: 0.0.0.0)")
    parser.add_argument("--port", type=int, default=9000, help="WebSocket port (default: 9000)")
    parser.add_argument(
        "--protocol",
        choices=("auto", "ocpp1.6", "ocpp2.0.1"),
        default="auto",
        help="Preferred OCPP WebSocket subprotocol (default: auto)",
    )
    parser.add_argument("--heartbeat-interval", type=int, default=30, help="BootNotification interval (s)")
    parser.add_argument("--boot-status", default="Accepted", help="BootNotification status")
    parser.add_argument("--default-auth", default="Accepted", help="Default idTag status")
    parser.add_argument("--auth-allow", action="append", default=[], help="Allow specific idTag")
    parser.add_argument("--auth-deny", action="append", default=[], help="Block specific idTag")
    parser.add_argument("--control-tcp", default=None, help="Optional JSON-line TCP control host:port")
    parser.add_argument("--control-socket", default=None, help="Optional JSON-line Unix control socket")
    parser.add_argument("--log-json", default=None, help="Append every OCPP frame as JSONL to file")
    parser.add_argument("--quiet", action="store_true", help="Do not print live OCPP frames to stdout")
    parser.add_argument("--no-repl", action="store_true", help="Run non-interactively (daemon mode)")
    args = parser.parse_args(argv)

    def event_printer(entry: OcppLogEntry) -> None:
        if not args.quiet:
            print(f"\n{_format_event_line(entry)}", flush=True)

    bench = OcppBenchServer(
        host=args.host,
        port=args.port,
        protocol=args.protocol,
        heartbeat_interval=args.heartbeat_interval,
        default_auth_status=args.default_auth,
        boot_status=args.boot_status,
        control_tcp=args.control_tcp,
        control_socket=args.control_socket,
        log_json_path=args.log_json,
        on_event=event_printer,
    )
    for tag in args.auth_allow:
        bench.set_auth_policy(tag=tag, tag_status="Accepted")
    for tag in args.auth_deny:
        bench.set_auth_policy(tag=tag, tag_status="Blocked")

    bench.start()
    print(
        f"[ocpp_bench] Listening on ws://{args.host}:{bench.bound_port}/<ChargePointId>"
        + (f" | ctl_tcp={args.control_tcp}" if args.control_tcp else "")
        + (f" | ctl_sock={args.control_socket}" if args.control_socket else ""),
        flush=True,
    )

    stop_evt = threading.Event()

    def _sig_handler(signum: int, frame: Any) -> None:  # noqa: ARG001
        stop_evt.set()

    signal.signal(signal.SIGINT, _sig_handler)
    signal.signal(signal.SIGTERM, _sig_handler)

    try:
        if args.no_repl:
            while not stop_evt.is_set():
                stop_evt.wait(timeout=0.25)
        else:
            _run_repl(bench)
    finally:
        bench.stop()
    return 0


if __name__ == "__main__":
    sys.exit(main())
