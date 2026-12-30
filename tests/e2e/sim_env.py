#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""End-to-end simulation harness orchestrating Mosquitto, greenup-fm6-sim, OcppBenchServer, and EVerest."""

from __future__ import annotations

import copy
import json
import os
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import time
from typing import Any, Callable, Dict, List, Optional

import yaml

REPO_ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
if REPO_ROOT not in sys.path:
    sys.path.insert(0, REPO_ROOT)

from tools.ocpp_bench import OcppBenchServer  # noqa: E402


def find_free_tcp_port(host: str = "127.0.0.1") -> int:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
        s.bind((host, 0))
        return int(s.getsockname()[1])


def wait_for_tcp_port(host: str, port: int, timeout: float = 10.0) -> None:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        try:
            with socket.create_connection((host, port), timeout=0.25):
                return
        except OSError:
            time.sleep(0.05)
    raise TimeoutError(f"Timed out waiting for TCP {host}:{port}")


def resolve_everest_dist() -> str:
    candidates = [
        os.environ.get("EVEREST_CORE_DIST_DIR", ""),
        "/workspace/everest-core/build/dist",
        os.path.abspath(os.path.join(REPO_ROOT, "..", "everest-core", "build", "dist")),
    ]
    for path in candidates:
        if path and os.path.isfile(os.path.join(path, "bin", "manager")):
            return path
    raise FileNotFoundError("Could not locate EVerest dist/bin/manager (set EVEREST_CORE_DIST_DIR)")


def resolve_sim_binary() -> str:
    candidates = [
        os.environ.get("GREENUP_FM6_SIM_BIN", ""),
        os.path.join(REPO_ROOT, "build", "tools", "greenup-fm6-sim", "greenup-fm6-sim"),
        os.path.join(REPO_ROOT, "build-tests", "greenup_fm6_sim", "greenup-fm6-sim"),
    ]
    for path in candidates:
        if path and os.access(path, os.X_OK):
            return path
    raise FileNotFoundError("Could not locate greenup-fm6-sim executable")


def resolve_mosquitto_binary() -> str:
    env_bin = os.environ.get("MOSQUITTO_BIN", "")
    if env_bin and os.access(env_bin, os.X_OK):
        return env_bin
    in_path = shutil.which("mosquitto")
    if in_path:
        return in_path
    for path in (
        "/usr/sbin/mosquitto",
        "/usr/local/sbin/mosquitto",
        os.path.join(REPO_ROOT, "build", "_mosquitto", "src", "mosquitto"),
    ):
        if os.access(path, os.X_OK):
            return path
    raise FileNotFoundError(
        "Could not locate mosquitto broker binary (install mosquitto or build build/_mosquitto/src/mosquitto)"
    )


def is_hil_real_timings_enabled() -> bool:
    return os.environ.get("GREENUP_HIL_REAL_TIMINGS", "0") in ("1", "true", "TRUE")


class SimBoardClient:
    """Synchronous JSON-line client talking to `greenup-fm6-sim` Unix control socket."""

    def __init__(self, socket_path: str):
        self.socket_path = socket_path

    def request(self, payload: Dict[str, Any], timeout: float = 5.0) -> Dict[str, Any]:
        with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as sock:
            sock.settimeout(timeout)
            sock.connect(self.socket_path)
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

    def status(self, side: str = "default") -> Dict[str, Any]:
        return self.request({"cmd": "status", "side": side})

    def plug(self, pp: int = 32, side: str = "default") -> Dict[str, Any]:
        return self.request({"cmd": "plug", "pp": pp, "side": side})

    def charge(self, side: str = "default") -> Dict[str, Any]:
        return self.request({"cmd": "charge", "side": side})

    def ev_resume(self, side: str = "default") -> Dict[str, Any]:
        return self.request({"cmd": "ev_resume", "side": side})

    def ev_suspend(self, side: str = "default") -> Dict[str, Any]:
        return self.request({"cmd": "ev_suspend", "side": side})

    def ventilation(self, side: str = "default") -> Dict[str, Any]:
        return self.request({"cmd": "ventilation", "side": side})

    def unplug(self, side: str = "default") -> Dict[str, Any]:
        return self.request({"cmd": "unplug", "side": side})

    def dom_plug(self, side: str = "default") -> Dict[str, Any]:
        return self.request({"cmd": "dom_plug", "side": side})

    def dom_unplug(self, side: str = "default") -> Dict[str, Any]:
        return self.request({"cmd": "dom_unplug", "side": side})

    def badge(self, uid: str) -> Dict[str, Any]:
        return self.request({"cmd": "badge", "uid": uid})

    def car_limit(self, amps: float, side: str = "default") -> Dict[str, Any]:
        return self.request({"cmd": "car_limit", "amps": amps, "side": side})

    def stop_button(self, side: str = "default") -> Dict[str, Any]:
        return self.request({"cmd": "stop_button", "side": side})

    def fault(self, code: int, state: Optional[str] = None, side: str = "default") -> Dict[str, Any]:
        req: Dict[str, Any] = {"cmd": "fault", "code": code, "side": side}
        if state:
            req["state"] = state
        return self.request(req)

    def clear_fault(self, side: str = "default") -> Dict[str, Any]:
        return self.request({"cmd": "clear_fault", "side": side})

    def inject_flag(self, side: str = "default", **flags: bool) -> Dict[str, Any]:
        req: Dict[str, Any] = {"cmd": "inject_flag", "side": side}
        req.update(flags)
        return self.request(req)

    def usb_drop(self, side: str = "default") -> Dict[str, Any]:
        return self.request({"cmd": "usb_drop", "side": side})

    def usb_attach(self, side: str = "default") -> Dict[str, Any]:
        return self.request({"cmd": "usb_attach", "side": side})

    def reboot(self, side: str = "default") -> Dict[str, Any]:
        return self.request({"cmd": "reboot", "side": side})

    def enter_bootloader(self, side: str = "default") -> Dict[str, Any]:
        return self.request({"cmd": "enter_bootloader", "side": side})

    def tick_telemetry(self, side: str = "default") -> Dict[str, Any]:
        return self.request({"cmd": "tick_telemetry", "side": side})

    def wait_for(
        self,
        predicate: Callable[[Dict[str, Any]], bool],
        side: str = "default",
        timeout: float = 10.0,
        desc: str = "board condition",
    ) -> Dict[str, Any]:
        eff_timeout = max(timeout, 25.0) if is_hil_real_timings_enabled() else timeout
        deadline = time.monotonic() + eff_timeout
        last: Dict[str, Any] = {}
        while time.monotonic() < deadline:
            last = self.status(side=side)
            if last.get("ok") and predicate(last):
                return last
            time.sleep(0.05)
        raise TimeoutError(
            f"Timed out waiting for {desc} (side={side}, last_state={last.get('state')}, fm={last.get('fm')})"
        )


def _terminate_proc(
    proc: Optional[subprocess.Popen], log_fh: Any = None, name: str = "proc", timeout: float = 4.0
) -> None:
    if proc is None:
        return
    try:
        if proc.poll() is None:
            proc.send_signal(signal.SIGTERM)
            try:
                proc.wait(timeout=timeout)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait(timeout=2.0)
    except OSError:
        pass
    finally:
        if log_fh is not None:
            try:
                log_fh.close()
            except OSError:
                pass


class SimEnvironment:
    """
    Isolated E2E simulation environment:
      - Eclipse Mosquitto broker on a free ephemeral localhost port
      - greenup-fm6-sim PTY simulator + optional virtual RFID reader
      - OcppBenchServer CSMS on a free ephemeral localhost port
      - EVerest manager running GreenupPremiumBSP + GreenupRfidReader + EvseManager + Auth + OCPPmulti
    """

    def __init__(
        self,
        profile: str = "single",
        model: str = "058001",
        cp_id: Optional[str] = None,
        dual: Optional[bool] = None,
        swap_sides: bool = False,
        initial_fm: int = 6,
        bt_enabled: bool = False,
        ccel: Optional[int] = None,
        ccs: Optional[int] = None,
        mid: bool = False,
        dlm: bool = False,
        dom: Optional[bool] = None,
        bootloader: bool = False,
        no_rfid: bool = False,
        modbus_meter_mode: str = "auto",
        dom_socket_mode: Optional[str] = None,
        ocpp_connection_timeout_s: int = 30,
        fast_timings: Optional[bool] = None,
        keep_workdir: bool = False,
        graceful_shutdown: Optional[bool] = None,
        extra_ocpp_config: Optional[Dict[str, Any]] = None,
        extra_bsp_config: Optional[Dict[str, Any]] = None,
        ocpp_version: str = "1.6",
    ):
        if profile not in ("single", "metal-1pt", "dual"):
            raise ValueError(f"Unsupported profile '{profile}'")
        if ocpp_version not in ("1.6", "2.0.1"):
            raise ValueError(f"Unsupported ocpp_version '{ocpp_version}'")
        self.profile = profile
        self.ocpp_version = ocpp_version
        self.model = model
        self.cp_id = cp_id or f"GREENUP_{model}"
        self.dual = (profile == "dual") if dual is None else dual
        self.swap_sides = swap_sides
        self.initial_fm = initial_fm
        self.bt_enabled = bt_enabled
        self.ccel = ccel
        self.ccs = ccs
        self.mid = mid
        self.dlm = dlm
        self.dom = dom
        self.bootloader = bootloader
        self.no_rfid = no_rfid
        self.modbus_meter_mode = modbus_meter_mode
        self.dom_socket_mode = dom_socket_mode
        self.ocpp_connection_timeout_s = ocpp_connection_timeout_s
        self.fast_timings = (not is_hil_real_timings_enabled()) if fast_timings is None else fast_timings
        self.keep_workdir = keep_workdir
        self.graceful_shutdown = (
            (os.environ.get("EVEREST_GRACEFUL_SHUTDOWN", "0") in ("1", "true", "TRUE"))
            if graceful_shutdown is None
            else graceful_shutdown
        )
        self.extra_ocpp_config = extra_ocpp_config or {}
        self.extra_bsp_config = extra_bsp_config or {}

        self.everest_dist = resolve_everest_dist()
        self.sim_bin = resolve_sim_binary()
        self.mosquitto_bin = resolve_mosquitto_binary()

        self.workdir: str = ""
        self.tty_dir: str = ""
        self.sim_sock_path: str = ""
        self.mqtt_port: int = 0
        self.ocpp_port: int = 0

        self.ocpp: Optional[OcppBenchServer] = None
        self.sim: Optional[SimBoardClient] = None

        self._mosquitto_proc: Optional[subprocess.Popen] = None
        self._mosquitto_log: Any = None
        self._sim_proc: Optional[subprocess.Popen] = None
        self._sim_log: Any = None
        self._everest_proc: Optional[subprocess.Popen] = None
        self._everest_log: Any = None

    def __enter__(self) -> "SimEnvironment":
        self.start()
        return self

    def __exit__(self, exc_type: Any, exc_val: Any, exc_tb: Any) -> None:
        self.stop()

    def start(self, wait_boot: bool = True, timeout: float = 25.0) -> None:
        self.workdir = tempfile.mkdtemp(prefix="greenup_e2e_")
        self.tty_dir = os.path.join(self.workdir, "tty")
        os.makedirs(self.tty_dir, exist_ok=True)
        self.sim_sock_path = os.path.join(self.workdir, "sim_control.sock")

        self.mqtt_port = find_free_tcp_port()
        self.ocpp_port = find_free_tcp_port()

        try:
            # 1. Start OCPP 1.6J / 2.0.1 CSMS bench
            self.ocpp = OcppBenchServer(
                host="127.0.0.1",
                port=self.ocpp_port,
                protocol="ocpp2.0.1" if self.ocpp_version == "2.0.1" else "ocpp1.6",
                heartbeat_interval=30,
                log_json_path=os.path.join(self.workdir, "ocpp_frames.jsonl"),
            )
            self.ocpp.start(timeout=5.0)

            # 2. Start isolated Mosquitto broker
            self._start_mosquitto()

            # 3. Start greenup-fm6-sim ATmega2560 + optional RFID PTY simulator
            self._start_sim()

            # 4. Generate isolated EVerest config + OCPP 1.6 config + settings
            self._write_everest_configs()

            # 5. Start EVerest manager
            self._start_everest()

            if wait_boot:
                boot_tmo = max(timeout, 40.0) if not self.fast_timings else timeout
                self.ocpp.wait_for_connected(cp_id=self.cp_id, timeout=boot_tmo)
                self.ocpp.wait_for_message("BootNotification", timeout=boot_tmo)
                self.ocpp.wait_for_status(1, "Available", cp_id=self.cp_id, timeout=boot_tmo)
        except Exception:
            ev_log = self.everest_log_path()
            if os.path.exists(ev_log):
                try:
                    with open(ev_log, "r", encoding="utf-8", errors="replace") as fh:
                        tail = fh.readlines()[-80:]
                    sys.stderr.write("\n=== everest.log tail on startup failure ===\n")
                    sys.stderr.writelines(tail)
                    sys.stderr.write("=== end everest.log tail ===\n")
                    sys.stderr.flush()
                except OSError:
                    pass
            self.stop()
            raise

    def stop(self) -> None:
        ev_wait = 10.0 if self.graceful_shutdown else 4.0
        _terminate_proc(self._everest_proc, self._everest_log, "everest", timeout=ev_wait)
        self._everest_proc = None
        self._everest_log = None

        _terminate_proc(self._sim_proc, self._sim_log, "sim")
        self._sim_proc = None
        self._sim_log = None

        _terminate_proc(self._mosquitto_proc, self._mosquitto_log, "mosquitto")
        self._mosquitto_proc = None
        self._mosquitto_log = None

        if self.ocpp is not None:
            try:
                self.ocpp.stop()
            except Exception:  # noqa: BLE001
                pass
            self.ocpp = None

        if self.workdir and not self.keep_workdir:
            shutil.rmtree(self.workdir, ignore_errors=True)

    def restart_everest(self, wait_boot: bool = True, timeout: float = 25.0) -> None:
        """Restarts EVerest manager against the already-running ATmega simulator & Mosquitto."""
        prev_seq = 0
        if self.ocpp:
            hist = self.ocpp.history()
            if hist:
                prev_seq = int(hist[-1]["seq"])
        ev_wait = 10.0 if self.graceful_shutdown else 4.0
        _terminate_proc(self._everest_proc, self._everest_log, "everest", timeout=ev_wait)
        self._everest_proc = None
        self._everest_log = None
        self._start_everest()
        if wait_boot and self.ocpp is not None:
            boot_tmo = max(timeout, 40.0) if not self.fast_timings else timeout
            self.ocpp.wait_for_message("BootNotification", min_seq=prev_seq, timeout=boot_tmo)
            self.ocpp.wait_for_status(1, "Available", cp_id=self.cp_id, timeout=boot_tmo)

    def everest_log_path(self) -> str:
        return os.path.join(self.workdir, "everest.log")

    def read_everest_log(self) -> str:
        path = self.everest_log_path()
        if not os.path.isfile(path):
            return ""
        with open(path, "r", encoding="utf-8", errors="replace") as fh:
            return fh.read()

    def wait_for_log(self, substring: str, timeout: float = 10.0) -> str:
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            text = self.read_everest_log()
            if substring in text:
                return text
            time.sleep(0.1)
        raise TimeoutError(f"Timed out waiting for log substring {substring!r}")

    def _start_mosquitto(self) -> None:
        conf_path = os.path.join(self.workdir, "mosquitto.conf")
        with open(conf_path, "w", encoding="utf-8") as fh:
            fh.write(
                f"listener {self.mqtt_port} 127.0.0.1\n"
                "allow_anonymous true\n"
                "persistence false\n"
                "log_type error\n"
                "log_type warning\n"
            )
        log_path = os.path.join(self.workdir, "mosquitto.log")
        self._mosquitto_log = open(log_path, "w", encoding="utf-8")
        self._mosquitto_proc = subprocess.Popen(
            [self.mosquitto_bin, "-c", conf_path],
            stdout=self._mosquitto_log,
            stderr=subprocess.STDOUT,
        )
        wait_for_tcp_port("127.0.0.1", self.mqtt_port, timeout=10.0)

    def _start_sim(self) -> None:
        port1 = os.path.join(self.tty_dir, "ttyUSB0")
        port2 = os.path.join(self.tty_dir, "ttyUSB1")
        rfid_port = os.path.join(self.tty_dir, "ttyACM0")
        cmd: List[str] = [
            self.sim_bin,
            "--model",
            self.model,
            "--port1",
            port1,
            "--port2",
            port2,
            "--rfid-port",
            rfid_port,
            "--fm",
            str(self.initial_fm),
            "--control-socket",
            self.sim_sock_path,
            "--no-repl",
        ]
        if self.dual:
            cmd.append("--dual")
        if self.swap_sides:
            cmd.append("--swap-sides")
        if self.bt_enabled:
            cmd.append("--bt")
        if self.ccel is not None:
            cmd.extend(["--ccel", str(self.ccel)])
        if self.ccs is not None:
            cmd.extend(["--ccs", str(self.ccs)])
        if self.mid:
            cmd.append("--mid")
        if self.dlm:
            cmd.append("--dlm")
        if self.dom is True:
            cmd.append("--dom")
        elif self.dom is False:
            cmd.append("--no-dom")
        if self.bootloader:
            cmd.append("--bootloader")
        if self.no_rfid:
            cmd.append("--no-rfid")
        cmd.append("--fast-timings" if self.fast_timings else "--real-timings")

        log_path = os.path.join(self.workdir, "sim.log")
        self._sim_log = open(log_path, "w", encoding="utf-8")
        self._sim_proc = subprocess.Popen(
            cmd,
            stdout=self._sim_log,
            stderr=subprocess.STDOUT,
        )

        self.sim = SimBoardClient(self.sim_sock_path)
        sim_boot_tmo = 30.0 if not self.fast_timings else 10.0
        deadline = time.monotonic() + sim_boot_tmo
        while time.monotonic() < deadline:
            if self._sim_proc.poll() is not None:
                raise RuntimeError(f"greenup-fm6-sim exited early with code {self._sim_proc.returncode}")
            if os.path.exists(self.sim_sock_path):
                try:
                    res = self.sim.status()
                    if res.get("ok"):
                        return
                except OSError:
                    pass
            time.sleep(0.05)
        raise TimeoutError("Timed out waiting for greenup-fm6-sim Unix control socket")

    def _write_everest_configs(self) -> None:
        settings_path = os.path.join(self.workdir, "settings.yaml")
        with open(settings_path, "w", encoding="utf-8") as fh:
            yaml.safe_dump(
                {
                    "mqtt_broker_host": "127.0.0.1",
                    "mqtt_broker_port": self.mqtt_port,
                    "mqtt_everest_prefix": "everest",
                    "mqtt_external_prefix": "",
                    "validate_schema": False,
                },
                fh,
                sort_keys=False,
            )

        # Copy & patch OCPP 1.6 config
        src_ocpp_json = os.path.join(REPO_ROOT, "config", "ocpp-16-config.json")
        with open(src_ocpp_json, "r", encoding="utf-8") as fh:
            ocpp_cfg = json.load(fh)

        connectors_by_profile = {"single": 1, "metal-1pt": 2, "dual": 4}
        ocpp_cfg = copy.deepcopy(ocpp_cfg)
        ocpp_cfg["Internal"]["ChargePointId"] = self.cp_id
        ocpp_cfg["Internal"]["CentralSystemURI"] = f"127.0.0.1:{self.ocpp_port}/{self.cp_id}"
        ocpp_cfg["Core"]["NumberOfConnectors"] = connectors_by_profile[self.profile]
        for section, kv in self.extra_ocpp_config.items():
            if isinstance(kv, dict) and isinstance(ocpp_cfg.get(section), dict):
                ocpp_cfg[section].update(kv)
            else:
                ocpp_cfg[section] = kv

        dst_ocpp_json = os.path.join(self.workdir, "ocpp-16-config.json")
        with open(dst_ocpp_json, "w", encoding="utf-8") as fh:
            json.dump(ocpp_cfg, fh, indent=2)

        # Copy & patch EVerest YAML config
        if self.ocpp_version == "2.0.1" and self.profile == "single":
            src_yaml = os.path.join(REPO_ROOT, "config", "config-greenup-pro-single-ocpp201.yaml")
        else:
            src_yaml = os.path.join(REPO_ROOT, "config", f"config-greenup-pro-{self.profile}.yaml")
        with open(src_yaml, "r", encoding="utf-8") as fh:
            ev_cfg = yaml.safe_load(fh)

        active = ev_cfg["active_modules"]

        # Stage isolated OCPP 2.0.1 device model overrides when running in 2.0.1 mode
        dst_dm_dir = None
        if self.ocpp_version == "2.0.1":
            dst_dm_dir = os.path.join(self.workdir, "ocpp-201")
            dst_custom_dir = os.path.join(dst_dm_dir, "custom")
            os.makedirs(dst_custom_dir, exist_ok=True)
            std_src = os.path.join(
                self.everest_dist, "share", "everest", "modules", "OCPP201", "component_config", "standardized"
            )
            os.symlink(std_src, os.path.join(dst_dm_dir, "standardized"))

            def _set_actual(doc: Dict[str, Any], prop_key: str, val: Any) -> None:
                prop = doc.get("properties", {}).get(prop_key)
                if not prop:
                    return
                for attr in prop.get("attributes", []):
                    if attr.get("type") == "Actual":
                        attr["value"] = val
                        return
                prop.setdefault("attributes", []).append({"type": "Actual", "value": val})

            # Apply repo overrides on top of the active everest-core standardized schemas
            # so E2E stays compatible across everest-core releases (e.g. 2026.10.1 vs main).
            src_custom_dir = os.path.join(REPO_ROOT, "config", "ocpp-201", "custom")
            for fname in os.listdir(src_custom_dir):
                if not fname.endswith(".json"):
                    continue
                std_file = os.path.join(std_src, fname)
                custom_file = os.path.join(src_custom_dir, fname)
                base_file = std_file if os.path.exists(std_file) else custom_file
                with open(base_file, "r", encoding="utf-8") as fh:
                    doc = json.load(fh)
                with open(custom_file, "r", encoding="utf-8") as fh:
                    override_doc = json.load(fh)
                for prop_key, prop_val in override_doc.get("properties", {}).items():
                    for attr in prop_val.get("attributes", []):
                        if attr.get("type") == "Actual" and "value" in attr:
                            _set_actual(doc, prop_key, attr["value"])
                if fname == "NetworkConfiguration_1.json":
                    _set_actual(doc, "OcppCsmsUrl", f"ws://127.0.0.1:{self.ocpp_port}")
                elif fname == "SecurityCtrlr.json":
                    _set_actual(doc, "SecurityCtrlrIdentity", self.cp_id)
                elif fname == "InternalCtrlr.json":
                    _set_actual(doc, "ChargeBoxSerialNumber", self.cp_id)
                    _set_actual(
                        doc,
                        "NetworkConnectionProfiles",
                        json.dumps(
                            [
                                {
                                    "configurationSlot": 1,
                                    "connectionData": {
                                        "messageTimeout": 60,
                                        "ocppCsmsUrl": f"ws://127.0.0.1:{self.ocpp_port}",
                                        "ocppInterface": "Any",
                                        "ocppTransport": "JSON",
                                        "ocppVersion": "OCPP20",
                                        "securityProfile": 1,
                                    },
                                }
                            ]
                        ),
                    )
                with open(os.path.join(dst_custom_dir, fname), "w", encoding="utf-8") as fh:
                    json.dump(doc, fh, indent=2)

        # PersistentStore isolated SQLite DB
        if "persistent_store" in active:
            active["persistent_store"].setdefault("config_module", {})
            active["persistent_store"]["config_module"]["sqlite_db_file_path"] = os.path.join(
                self.workdir, "persistent_store.db"
            )

        # GreenupPremiumBSP instances -> isolated PTYs + options
        for mod_id, mod_def in active.items():
            if mod_def.get("module") == "GreenupPremiumBSP":
                cm = mod_def.setdefault("config_module", {})
                if self.dual:
                    cm["serial_port"] = f"auto:{self.tty_dir}"
                else:
                    cm["serial_port"] = os.path.join(self.tty_dir, "ttyUSB0")
                cm["modbus_meter_mode"] = self.modbus_meter_mode
                cm["ocpp_connection_timeout_s"] = self.ocpp_connection_timeout_s
                if self.dom_socket_mode is not None:
                    cm["dom_socket_mode"] = self.dom_socket_mode
                cm.update(self.extra_bsp_config)
            elif mod_def.get("module") == "GreenupRfidReader":
                cm = mod_def.setdefault("config_module", {})
                cm["serial_port"] = os.path.join(self.tty_dir, "ttyACM0")

        # OCPPmulti isolated DBs & config path
        if "ocpp" in active:
            ocm = active["ocpp"].setdefault("config_module", {})
            ocm["ChargePointConfigPath"] = dst_ocpp_json
            ocm["DatabasePath"] = os.path.join(self.workdir, "ocpp_1_6_db")
            ocm["CoreDatabasePath"] = os.path.join(self.workdir, "ocpp_2_0_1_db")
            ocm["DeviceModelDatabasePath"] = os.path.join(self.workdir, "device_model.db")
            ocm["EverestDeviceModelDatabasePath"] = os.path.join(self.workdir, "everest_device_model.db")
            ocm["UserConfigPath"] = os.path.join(self.workdir, "ocpp_user_config.json")
            ocm["MessageLogPath"] = os.path.join(self.workdir, "ocpp_messages")
            if self.ocpp_version == "2.0.1" and dst_dm_dir is not None:
                ocm["Mode"] = "Only2"
                ocm["DeviceModelConfigPath"] = dst_dm_dir
                ocm.pop("EnableLegacyConfigMigration", None)
                ocm.pop("ChargePointConfigPath", None)

        dst_yaml = os.path.join(self.workdir, "config.yaml")
        with open(dst_yaml, "w", encoding="utf-8") as fh:
            yaml.safe_dump(ev_cfg, fh, sort_keys=False)

    def _start_everest(self) -> None:
        manager_bin = os.path.join(self.everest_dist, "bin", "manager")
        config_path = os.path.join(self.workdir, "config.yaml")
        settings_path = os.path.join(self.workdir, "settings.yaml")
        user_cfg_dir = os.path.join(self.workdir, "user-config")
        os.makedirs(user_cfg_dir, exist_ok=True)
        user_cfg_path = os.path.join(user_cfg_dir, "config.yaml")

        env = os.environ.copy()
        env["MQTT_SERVER_ADDRESS"] = "127.0.0.1"
        env["MQTT_SERVER_PORT"] = str(self.mqtt_port)
        lib_dir = os.path.join(self.everest_dist, "lib")
        env["LD_LIBRARY_PATH"] = (
            f"{lib_dir}:{env['LD_LIBRARY_PATH']}" if env.get("LD_LIBRARY_PATH") else lib_dir
        )

        self._everest_log = open(self.everest_log_path(), "a", encoding="utf-8")
        help_out = ""
        try:
            help_res = subprocess.run(
                [manager_bin, "--help"],
                env=env,
                capture_output=True,
                text=True,
                timeout=5.0,
                check=False,
            )
            help_out = (help_res.stdout or "") + (help_res.stderr or "")
        except OSError:
            help_out = ""

        cmd = [
            manager_bin,
            "--prefix",
            self.everest_dist,
            "--config",
            config_path,
        ]
        if "--settings" in help_out:
            cmd.extend(["--settings", settings_path])
        elif "--dontvalidateschema" in help_out:
            cmd.append("--dontvalidateschema")
        if "--user-config" in help_out:
            cmd.extend(["--user-config", user_cfg_path])
        if self.graceful_shutdown and "--graceful-shutdown" in help_out:
            cmd.append("--graceful-shutdown")
        self._everest_proc = subprocess.Popen(
            cmd,
            cwd=self.workdir,
            env=env,
            stdout=self._everest_log,
            stderr=subprocess.STDOUT,
        )
