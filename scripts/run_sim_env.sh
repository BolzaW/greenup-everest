#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Launches a complete isolated local simulation environment:
#   Mosquitto + greenup-fm6-sim (ATmega2560 PTY + RFID PTY) + OcppBenchServer + EVerest manager.

set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
PROFILE="single"
MODEL="058001"
FM="6"
MID_FLAG=""
DLM_FLAG=""
BOOTLOADER_FLAG=""
SWAP_SIDES_FLAG=""
NO_RFID_FLAG=""
INTERACTIVE="ocpp"   # ocpp | sim | none
OCPP_PORT="9000"
MQTT_PORT="11883"
CTL_TCP="127.0.0.1:9001"

usage() {
  cat <<EOF
Usage: $0 [options]

Options:
  --profile <single|metal-1pt|dual>   EVerest profile to run (default: single)
  --model <ref>                       Legrand product reference (default: 058001)
  --fm <1..6>                         Initial ATmega FM mode (default: 6)
  --mid                               Enable RS485 MID meter telemetry
  --dlm                               Enable grid DLM telemetry (implies --mid)
  --bootloader                        Start ATmega in bootloader mode
  --swap-sides                        With dual profile, swap Left/Right USB enumeration
  --no-rfid                           Disable virtual /dev/ttyACM0 RFID reader
  --interactive <ocpp|sim|none>       Which foreground REPL to open (default: ocpp)
  --ocpp-port <port>                  OCPP 1.6J WebSocket port (default: 9000)
  --mqtt-port <port>                  Isolated Mosquitto TCP port (default: 11883)
  -h, --help                          Show this help
EOF
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --profile) PROFILE="$2"; shift 2 ;;
    --model) MODEL="$2"; shift 2 ;;
    --fm) FM="$2"; shift 2 ;;
    --mid) MID_FLAG="--mid"; shift ;;
    --dlm) DLM_FLAG="--dlm"; shift ;;
    --bootloader) BOOTLOADER_FLAG="--bootloader"; shift ;;
    --swap-sides) SWAP_SIDES_FLAG="--swap-sides"; shift ;;
    --no-rfid) NO_RFID_FLAG="--no-rfid"; shift ;;
    --interactive) INTERACTIVE="$2"; shift 2 ;;
    --ocpp-port) OCPP_PORT="$2"; shift 2 ;;
    --mqtt-port) MQTT_PORT="$2"; shift 2 ;;
    -h|--help) usage; exit 0 ;;
    *) echo "Unknown option: $1" >&2; usage; exit 2 ;;
  esac
done

EVEREST_DIST="${EVEREST_CORE_DIST_DIR:-/workspace/everest-core/build/dist}"
if [[ ! -x "${EVEREST_DIST}/bin/manager" ]]; then
  echo "EVerest manager not found under ${EVEREST_DIST}" >&2
  exit 1
fi

SIM_BIN="${GREENUP_FM6_SIM_BIN:-${REPO_ROOT}/build/tools/greenup-fm6-sim/greenup-fm6-sim}"
if [[ ! -x "${SIM_BIN}" ]]; then
  SIM_BIN="${REPO_ROOT}/build-tests/greenup_fm6_sim/greenup-fm6-sim"
fi
if [[ ! -x "${SIM_BIN}" ]]; then
  echo "greenup-fm6-sim binary not found. Build build/ or build-tests/ first." >&2
  exit 1
fi

MOSQUITTO_BIN="${MOSQUITTO_BIN:-$(command -v mosquitto || true)}"
if [[ -z "${MOSQUITTO_BIN}" && -x "/usr/sbin/mosquitto" ]]; then
  MOSQUITTO_BIN="/usr/sbin/mosquitto"
fi
if [[ -z "${MOSQUITTO_BIN}" && -x "${REPO_ROOT}/build/_mosquitto/src/mosquitto" ]]; then
  MOSQUITTO_BIN="${REPO_ROOT}/build/_mosquitto/src/mosquitto"
fi
if [[ -z "${MOSQUITTO_BIN}" ]]; then
  echo "mosquitto broker binary not found." >&2
  exit 1
fi

WORKDIR="$(mktemp -d /tmp/greenup-sim-env.XXXXXX)"
TTY_DIR="${WORKDIR}/tty"
mkdir -p "${TTY_DIR}" "${WORKDIR}/user-config"
SIM_SOCK="${WORKDIR}/sim_control.sock"
CP_ID="GREENUP_${MODEL}"

PIDS=()
cleanup() {
  for pid in "${PIDS[@]:-}"; do
    if kill -0 "${pid}" 2>/dev/null; then
      kill -TERM "${pid}" 2>/dev/null || true
    fi
  done
  wait 2>/dev/null || true
  rm -rf "${WORKDIR}"
}
trap cleanup EXIT INT TERM

# 1. Start isolated Mosquitto
cat > "${WORKDIR}/mosquitto.conf" <<EOF
listener ${MQTT_PORT} 127.0.0.1
allow_anonymous true
persistence false
log_type error
EOF
"${MOSQUITTO_BIN}" -c "${WORKDIR}/mosquitto.conf" > "${WORKDIR}/mosquitto.log" 2>&1 &
PIDS+=("$!")

# 2. Generate EVerest settings, OCPP config & YAML config
python3 - "${REPO_ROOT}" "${WORKDIR}" "${PROFILE}" "${MODEL}" "${CP_ID}" "${OCPP_PORT}" "${MQTT_PORT}" <<'PYEOF'
import copy, json, os, sys, yaml

repo_root, workdir, profile, model, cp_id, ocpp_port, mqtt_port = sys.argv[1:]
tty_dir = os.path.join(workdir, "tty")

with open(os.path.join(workdir, "settings.yaml"), "w", encoding="utf-8") as fh:
    yaml.safe_dump({
        "mqtt_broker_host": "127.0.0.1",
        "mqtt_broker_port": int(mqtt_port),
        "mqtt_everest_prefix": "everest",
        "mqtt_external_prefix": "",
        "validate_schema": False,
    }, fh, sort_keys=False)

with open(os.path.join(repo_root, "config", "ocpp-16-config.json"), "r", encoding="utf-8") as fh:
    ocpp_cfg = copy.deepcopy(json.load(fh))

conns = {"single": 1, "metal-1pt": 2, "dual": 4}[profile]
ocpp_cfg["Internal"]["ChargePointId"] = cp_id
ocpp_cfg["Internal"]["CentralSystemURI"] = f"127.0.0.1:{ocpp_port}/{cp_id}"
ocpp_cfg["Core"]["NumberOfConnectors"] = conns
dst_ocpp = os.path.join(workdir, "ocpp-16-config.json")
with open(dst_ocpp, "w", encoding="utf-8") as fh:
    json.dump(ocpp_cfg, fh, indent=2)

with open(os.path.join(repo_root, "config", f"config-greenup-pro-{profile}.yaml"), "r", encoding="utf-8") as fh:
    ev_cfg = yaml.safe_load(fh)

active = ev_cfg["active_modules"]
if "persistent_store" in active:
    active["persistent_store"].setdefault("config_module", {})["sqlite_db_file_path"] = os.path.join(
        workdir, "persistent_store.db"
    )
for _, mod_def in active.items():
    if mod_def.get("module") == "GreenupPremiumBSP":
        cm = mod_def.setdefault("config_module", {})
        cm["serial_port"] = f"auto:{tty_dir}" if profile == "dual" else os.path.join(tty_dir, "ttyUSB0")
    elif mod_def.get("module") == "GreenupRfidReader":
        cm = mod_def.setdefault("config_module", {})
        cm["serial_port"] = os.path.join(tty_dir, "ttyACM0")

if "ocpp" in active:
    ocm = active["ocpp"].setdefault("config_module", {})
    ocm["ChargePointConfigPath"] = dst_ocpp
    ocm["DatabasePath"] = os.path.join(workdir, "ocpp_1_6_db")
    ocm["CoreDatabasePath"] = os.path.join(workdir, "ocpp_2_0_1_db")
    ocm["DeviceModelDatabasePath"] = os.path.join(workdir, "device_model.db")
    ocm["UserConfigPath"] = os.path.join(workdir, "ocpp_user_config.json")
    ocm["MessageLogPath"] = os.path.join(workdir, "ocpp_messages")

with open(os.path.join(workdir, "config.yaml"), "w", encoding="utf-8") as fh:
    yaml.safe_dump(ev_cfg, fh, sort_keys=False)
PYEOF

DUAL_ARG=""
if [[ "${PROFILE}" == "dual" ]]; then
  DUAL_ARG="--dual"
fi

SIM_ARGS=(
  --model "${MODEL}"
  --port1 "${TTY_DIR}/ttyUSB0"
  --port2 "${TTY_DIR}/ttyUSB1"
  --rfid-port "${TTY_DIR}/ttyACM0"
  --fm "${FM}"
  --control-socket "${SIM_SOCK}"
)
[[ -n "${DUAL_ARG}" ]] && SIM_ARGS+=("${DUAL_ARG}")
[[ -n "${MID_FLAG}" ]] && SIM_ARGS+=("${MID_FLAG}")
[[ -n "${DLM_FLAG}" ]] && SIM_ARGS+=("${DLM_FLAG}")
[[ -n "${BOOTLOADER_FLAG}" ]] && SIM_ARGS+=("${BOOTLOADER_FLAG}")
[[ -n "${SWAP_SIDES_FLAG}" ]] && SIM_ARGS+=("${SWAP_SIDES_FLAG}")
[[ -n "${NO_RFID_FLAG}" ]] && SIM_ARGS+=("${NO_RFID_FLAG}")

echo "[env] Workdir       : ${WORKDIR}"
echo "[env] Profile/Model : ${PROFILE} / ${MODEL} (CP ID: ${CP_ID})"
echo "[env] Sim socket    : ${SIM_SOCK}"
echo "[env] OCPP control  : ${CTL_TCP} (WS on 127.0.0.1:${OCPP_PORT})"
echo "[env] EVerest log   : ${WORKDIR}/everest.log"

start_everest() {
  MQTT_SERVER_ADDRESS="127.0.0.1" \
  MQTT_SERVER_PORT="${MQTT_PORT}" \
  "${EVEREST_DIST}/bin/manager" \
    --prefix "${EVEREST_DIST}" \
    --config "${WORKDIR}/config.yaml" \
    --settings "${WORKDIR}/settings.yaml" \
    --user-config "${WORKDIR}/user-config/config.yaml" \
    > "${WORKDIR}/everest.log" 2>&1 &
  PIDS+=("$!")
}

if [[ "${INTERACTIVE}" == "sim" ]]; then
  python3 "${REPO_ROOT}/tools/ocpp_bench.py" \
    --host 127.0.0.1 --port "${OCPP_PORT}" \
    --control-tcp "${CTL_TCP}" \
    --log-json "${WORKDIR}/ocpp_frames.jsonl" \
    --quiet --no-repl > "${WORKDIR}/ocpp_bench.log" 2>&1 &
  PIDS+=("$!")
  start_everest
  "${SIM_BIN}" "${SIM_ARGS[@]}"
elif [[ "${INTERACTIVE}" == "ocpp" ]]; then
  "${SIM_BIN}" "${SIM_ARGS[@]}" --no-repl > "${WORKDIR}/sim.log" 2>&1 &
  PIDS+=("$!")
  sleep 0.3
  start_everest
  python3 "${REPO_ROOT}/tools/ocpp_bench.py" \
    --host 127.0.0.1 --port "${OCPP_PORT}" \
    --control-tcp "${CTL_TCP}" \
    --log-json "${WORKDIR}/ocpp_frames.jsonl"
else
  "${SIM_BIN}" "${SIM_ARGS[@]}" --no-repl > "${WORKDIR}/sim.log" 2>&1 &
  PIDS+=("$!")
  python3 "${REPO_ROOT}/tools/ocpp_bench.py" \
    --host 127.0.0.1 --port "${OCPP_PORT}" \
    --control-tcp "${CTL_TCP}" \
    --log-json "${WORKDIR}/ocpp_frames.jsonl" \
    --no-repl > "${WORKDIR}/ocpp_bench.log" 2>&1 &
  PIDS+=("$!")
  sleep 0.3
  start_everest
  wait
fi
