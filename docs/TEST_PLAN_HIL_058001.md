# HIL Test Plan — Legrand Green'up Premium `0 580 01` (Raspberry Pi 64-bit Lite + Host PC)

<!-- SPDX-License-Identifier: Apache-2.0 -->

This document describes the ARM64 cross-compilation workflow, deployment on **Raspberry Pi OS 64-bit Lite** (`aarch64`, **Debian 13 Trixie**), and **Hardware-in-the-Loop (HIL)** validation matrix for a **Legrand Green'up Premium `0 580 01`** charger (single-phase 32 A, Type 2S socket only, no domestic 2P+T socket, no physical RFID reader) driven by an independent **OCPP 1.6J test bench** from a **Windows/Linux host PC**.

> **Tested `everest-core` version (2026-12-22 HIL run)**: commit [`727cf617db4c5c8a42138b69b797f714cb5f7f00`](https://github.com/EVerest/everest-core/commit/727cf617db4c5c8a42138b69b797f714cb5f7f00) on `main` (2026-12-13). Subsequent official releases pin the latest stable `everest-core` release tag (starting with `2026.10.1`).

---

## 1. Test Bench Architecture

```text
[Legrand Green'up Premium 0 580 01 (ATmega2560, FM:6)]
        │  USB Serial 115200 8N1 (/dev/ttyUSB0)
        ▼
[Raspberry Pi 3B+ — Raspberry Pi OS 64-bit Lite (aarch64, Debian 13 Trixie)]
  ├── mosquitto (local EVerest MQTT broker)
  └── EVerest manager + GreenupPremiumBSP + GreenupRfidReader (auto/idle)
        │  OCPP 1.6J WebSocket (ws://<HOST_PC_IP>:9000/GREENUP_058001)
        ▼
[Host PC (Windows / WSL2)]
  ├── ARM64 cross-compilation (aarch64-linux-gnu-g++ + ccache + Trixie sysroot)
  └── Interactive OCPP 1.6J test bench (tools/ocpp_bench.py)
```

---

## 2. Host PC Preparation (ARM64 Cross-Compilation)

Raspberry Pi OS 64-bit Lite is based on **Debian 13 (Trixie) `aarch64`** (`glibc 2.41`, `libboost1.83`, `libgpiod3` v2, `t64` transition packages). To avoid compiling `everest-core` directly on a Raspberry Pi 3B+, cross-compile natively on `x86_64` (without QEMU) using `aarch64-linux-gnu-g++` + `ccache` against a Debian Trixie `arm64` sysroot (either in WSL2 or in a `linux/amd64` `debian:trixie` container).

### 2.1 Prerequisites
- **SSH access** to the Raspberry Pi (`ssh pi@<RPI_IP>`).
- **Host firewall**: allow inbound TCP port `9000` on the local network so the Raspberry Pi can reach the OCPP test bench.
- **Cross-toolchain** (on Ubuntu/Debian host): `g++-aarch64-linux-gnu`, `ccache`, `cmake`, `ninja-build`, `pkg-config`, and a Debian Trixie `arm64` sysroot containing:
  `libc6-dev`, `libstdc++-14-dev`, `libgcc-14-dev`, `linux-libc-dev`, `libboost-*-dev` (1.83), `libgpiod-dev` (v2), `libssl-dev`, `libsqlite3-dev`, `libcurl4-openssl-dev`, `libsystemd-dev`, `libcap-dev`, `zlib1g-dev`.
  *(If extracting `.deb` packages manually with `dpkg-deb -x`, add the `usrmerge` symlink `ln -sfn usr/lib "$SYSROOT/lib"`.)*

### 2.2 Build `aarch64` (`everest-core` minimal + `greenup-everest`)
Only the **8 `everest-core` modules** required by `config/config-greenup-pro-*.yaml` need to be built:

```bash
# 1) Configure, build & install everest-core (minimal, aarch64)
cmake -S /path/to/everest-core -B /path/to/everest-core/build-arm64 -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE=/path/to/aarch64-trixie-gcc.cmake \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_INSTALL_PREFIX=/path/to/everest-core/build-arm64/dist \
  -DBUILD_TESTING=OFF \
  -DEVEREST_BUILD_DOCS=OFF \
  -DEVEREST_BUILD_APPLICATIONS=OFF \
  -DEVEREST_BUILD_MODULE_EEBUS=OFF \
  -DEVEREST_ENABLE_PY_SUPPORT=OFF \
  -DEVEREST_ENABLE_JS_SUPPORT=OFF \
  -DEVEREST_ENABLE_RS_SUPPORT=OFF \
  -DEVEREST_DEPENDENCY_ENABLED_LIBOCPP=ON \
  -DEVEREST_DEPENDENCY_ENABLED_LIBCURL=ON \
  -DEVEREST_INCLUDE_MODULES="Auth;EnergyManager;EnergyNode;EvseManager;EvseSecurity;OCPPmulti;PersistentStore;System" \
  -DEV_CLI=/path/to/everest-core/build/venv/bin/ev-cli
cmake --build /path/to/everest-core/build-arm64 -j$(nproc)
cmake --install /path/to/everest-core/build-arm64

# 2) Configure, build & install greenup-everest into the same dist/
cmake -S /path/to/greenup-everest -B /path/to/greenup-everest-build -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE=/path/to/aarch64-trixie-gcc.cmake \
  -DCMAKE_EXE_LINKER_FLAGS="-Wl,-rpath-link,/path/to/everest-core/build-arm64/dist/lib" \
  -DCMAKE_SHARED_LINKER_FLAGS="-Wl,-rpath-link,/path/to/everest-core/build-arm64/dist/lib" \
  -DCMAKE_BUILD_TYPE=Release \
  -DEVEREST_CORE_DIST_DIR=/path/to/everest-core/build-arm64/dist \
  -DEV_CLI=/path/to/everest-core/build/venv/bin/ev-cli \
  -DBUILD_TESTING=OFF \
  -DBUILD_SIMULATOR=OFF
cmake --build /path/to/greenup-everest-build -j$(nproc)
cmake --install /path/to/greenup-everest-build \
  --prefix /path/to/everest-core/build-arm64/dist
```

### 2.3 Package & Transfer to the Raspberry Pi
```bash
cp config/config-greenup-pro-*.yaml config/ocpp-16-config.json \
  /path/to/everest-core/build-arm64/dist/etc/everest/
tar -C /path/to/everest-core/build-arm64/dist \
  -czf everest-greenup-trixie-arm64.tar.gz .
scp everest-greenup-trixie-arm64.tar.gz pi@<RPI_IP>:/tmp/
ssh pi@<RPI_IP> "sudo mkdir -p /opt/everest && sudo tar -xzf /tmp/everest-greenup-trixie-arm64.tar.gz -C /opt/everest && rm /tmp/everest-greenup-trixie-arm64.tar.gz"
```

---

## 3. Raspberry Pi 64-bit Lite Setup (Debian 13 Trixie)

1. Install only the required runtime packages:
   ```bash
   sudo apt update && sudo apt install -y \
     mosquitto libboost-filesystem1.83.0 libboost-log1.83.0 \
     libboost-program-options1.83.0 libboost-thread1.83.0 \
     libgpiod3 libssl3t64 libsqlite3-0 libcurl4t64
   sudo systemctl enable --now mosquitto
   sudo usermod -aG dialout "$USER"
   ```
   *(Log out and back in to apply the `dialout` group.)*

2. Register `/opt/everest/lib` with the dynamic linker (or pass `LD_LIBRARY_PATH=/opt/everest/lib`):
   ```bash
   echo "/opt/everest/lib" | sudo tee /etc/ld.so.conf.d/everest.conf
   sudo ldconfig
   ```

3. Update `/opt/everest/etc/everest/ocpp-16-config.json` so `CentralSystemURI` points to the host PC:
   ```json
   "CentralSystemURI": "ws://<HOST_PC_IP>:9000/GREENUP_058001"
   ```
   And ensure `ChargePointConfigPath` in `/opt/everest/etc/everest/config-greenup-pro-single.yaml` uses the absolute path:
   ```bash
   sudo sed -i 's|ChargePointConfigPath: ocpp-16-config.json|ChargePointConfigPath: /opt/everest/etc/everest/ocpp-16-config.json|' \
     /opt/everest/etc/everest/config-greenup-pro-single.yaml
   ```

4. Verify the charger USB serial adapter is detected:
   ```bash
   ls -l /dev/ttyUSB*
   ```

5. Start EVerest:
   ```bash
   /opt/everest/bin/manager \
     --prefix /opt/everest \
     --config /opt/everest/etc/everest/config-greenup-pro-single.yaml
   ```

---

## 4. Independent OCPP 1.6J Test Bench (Host PC)

The repository provides [tools/ocpp_bench.py](../tools/ocpp_bench.py), an interactive OCPP 1.6J CSMS server written in **pure Python stdlib** (no `pip` dependencies required on Windows or Linux):

```powershell
python tools\ocpp_bench.py --host 0.0.0.0 --port 9000
```

| Bench command | OCPP 1.6J action sent | Purpose |
| :--- | :--- | :--- |
| `remote_start <idTag> 1` | `RemoteStartTransaction(connectorId=1, idTag=...)` | Start charging without a physical RFID reader |
| `remote_stop <txId>` | `RemoteStopTransaction(transactionId=...)` | Stop an active session or from `SuspendedEV` |
| `limit <A> 1` | `SetChargingProfile` (`TxProfile`, `limit=<A>`) | Test `CC:%02d` current modulation and `0 A` pause |
| `unlock 1` | `UnlockConnector(connectorId=1)` | Test forced connector unlock |
| `availability <Operative\|Inoperative> 1` | `ChangeAvailability(connectorId=1, type=...)` | Test `T2COK` / `T2CNOK` |
| `trigger <StatusNotification\|MeterValues> 1` | `TriggerMessage` | Request telemetry or connector status on demand |
| `reset <Soft\|Hard>` | `Reset` | Test reset and reconnection |

---

## 5. HIL Test Matrix (`0 580 01`)

> **Validation run — 2026-12-22**: Executed on real Legrand Green'up Premium `0 580 01` (`SN=015184`, `Side=right`, `CCS=32A`, `SW=V00.11.91`) connected to a Raspberry Pi 3B+ running Raspberry Pi OS 64-bit Lite (Debian 13 Trixie, `libgpiod3` v2, `libboost1.83`). **Result: 14 / 14 passed.**

### Phase A — `FM:6` Handshake, Zero EEPROM Writes & Idle State

| ID | Precondition | Action | Expected Result (Charger / Logs / CSMS) | Status |
| :---: | :--- | :--- | :--- | :---: |
| **A1** | Charger `0 580 01` powered, no cable plugged | Start `manager` on the Pi | Opens `/dev/ttyUSB0`, switches `FM:1 → FM:6`, `Ref=058001`, `three_phase=false`, `T2C:1`, `Wiegand-34` active via `libgpiod3` v2 without error. CSMS receives `BootNotification` + `StatusNotification(connectorId=1, Available)`. | [x] |
| **A2** | Charger already provisioned in **A1** | Restart `manager` (`Ctrl+C` then relaunch) | No EEPROM rewrite (`FM:6`, `CCEl:32`, `BTNOK` not re-issued). Periodic 1 Hz frames (`CCI:`, `ping`/`pong`) do **not** appear at `INFO` level. | [x] |

### Phase B — Cable Plug-In, Anti-Sequestration & Hot-Boot

| ID | Precondition | Action | Expected Result (Charger / Logs / CSMS) | Status |
| :---: | :--- | :--- | :--- | :---: |
| **B1** | Charger in `Available` | Plug in T2S cable / EV without authorization | ATmega remains in `State:A`, **cable unlocked** (free removal), emits `OCPPStatus:Preparing-T2S`. CSMS receives `StatusNotification(Preparing)` — **never** `SuspendedEVSE`. | [x] |
| **B2** | Cable plugged (**B1**) | Unplug cable before authorization | ATmega emits `OCPPStatus:Available`. CSMS transitions back to `StatusNotification(Available)`. | [x] |
| **B3** | Cable already plugged (`State:A`) | Restart `manager` on the Pi (hot-boot) | On initial boot, `GreenupPremiumBSP` re-emits cached `BspEvent` + `PP ampacity` when `EvseManager` calls `enable(true)`, publishing `StatusNotification(connectorId=1, Preparing)`. *(Initial HIL run exposed a startup race where pre-enable events were ignored by `EvseManager`; fixed in `GreenupStateMapper::t2s_enable`/`dom_enable` and re-validated on real hardware.)* | [x] |

### Phase C — Nominal Charging via `RemoteStartTransaction`

| ID | Precondition | Action | Expected Result (Charger / Logs / CSMS) | Status |
| :---: | :--- | :--- | :--- | :---: |
| **C1** | EV plugged in `Preparing` (**B1**) | From test bench: `remote_start TEST_TAG 1` | Driver sends `RFIDIdLP:REMOTE` → `RFIDA:1` → `RFIDId:REMOTE`. T2S locks, `State:B` → `CC:32` + `CAUOK` → `State:C` → 6 mA DC self-test OK → `State:E` (`PowerOn`). CSMS receives `StartTransaction` (`tx=101`) and `StatusNotification(Charging)`. | [x] |
| **C2** | Charging in progress (`State:E`) | Let charge run for 30–60 s | `MeterValues` progress monotonically (`5.49 → 19.01 → 39.66 → 60.21 Wh`, ~20.5 Wh / 10 s ≈ 31 A). | [x] |

### Phase D — OCPP Smart Charging (`SetChargingProfile`)

| ID | Precondition | Action | Expected Result (Charger / Logs / CSMS) | Status |
| :---: | :--- | :--- | :--- | :---: |
| **D1** | Charging at `32 A` | Send `limit 16 1`, then `limit 8 1` | `SetChargingProfile` accepted; driver sends `CC:16` (measured rate dropped to ~10.3 Wh / 10 s ≈ 16 A) then strictly zero-padded `CC:08`. | [x] |
| **D2** | Charging in progress | Send `limit 0 1` (DLM / Smart Charging pause) | Driver sends `CAUNOK` only (without `RFIDA:3`). Contactor opens, **cable stays locked**, energy frozen at `101.45 Wh`. CSMS transitions to `SuspendedEVSE`. | [x] |
| **D3** | Paused at `0 A` (**D2**) | Send `limit 12 1` | Driver sends `CC:12` + `CAUOK`. Charging resumes (measured rate ~7.7 Wh / 10 s ≈ 12 A), CSMS returns to `Charging`. | [x] |

### Phase E — EV Pause (`State:I` `SuspendedEV`), Stop & Restart

| ID | Precondition | Action | Expected Result (Charger / Logs / CSMS) | Status |
| :---: | :--- | :--- | :--- | :---: |
| **E1** | Charging in progress (`State:E`) | Pause charging on EV side | ATmega enters `State:I`. CSMS receives `StatusNotification(SuspendedEV)`. | [x] |
| **E2** | Charger in `State:I` (`SuspendedEV`) | Send `remote_stop 101` from test bench | Driver sends `CAUNOK` + `RFIDA:3` (`t2s_unlock` triggered via `unlock_when_deauthorized: true`). Cable unlocks cleanly. CSMS receives `StopTransaction(Accepted)` → `Finishing` → `Available` → `Preparing`. | [x] |
| **E3** | Cable unplugged and replugged after **E2** | Unplug, replug, send `remote_start TEST_TAG 1` | New transaction (`tx=102`, `meterStart=154`) starts cleanly with seamless energy continuity. | [x] |

### Phase F — `UnlockConnector`, `ChangeAvailability` & Resilience

| ID | Precondition | Action | Expected Result (Charger / Logs / CSMS) | Status |
| :---: | :--- | :--- | :--- | :---: |
| **F1** | Charging in progress (`State:E`) | Send `unlock 1` from test bench | Driver sends `Unlock`. Contactor opens, cable unlocks cleanly, CSMS receives `StopTransaction(Accepted)` → `Finishing` → `Available` → `Preparing` with no spontaneous restart. | [x] |
| **F2** | Charger idle (`State:A`) | Send `availability Inoperative 1`, then `Operative 1` | Driver sends `T2CNOK` then `T2COK`. CSMS reflects `Unavailable` then `Available`. | [x] |
| **F3** | Charger connected | Unbind/rebind USB `ftdi_sio` interface for 5 s via `sysfs` | Driver raises `CommunicationFault` (`Faulted`), then automatically reconnects (`FM=6, State=A`), clears all errors, and returns to `Available` without TX queue deadlock. | [x] |
| **F4** | Idle or active session | Stop OCPP test bench for 10 s and restart it | EVerest reconnects WebSocket automatically and resynchronizes `StatusNotification(0, Available)` and `StatusNotification(1, Available)`. | [x] |

---

## 6. Pre-PR Validation Criteria for `everest-core`

- [x] All HIL cases **A1 → F4** validated on real `0 580 01` hardware (Raspberry Pi 3B+, Debian 13 Trixie 64-bit).
- [x] Verify `.clang-format` formatting and `clang-tidy` static analysis against `everest-core`.
- [x] Write `modules/GreenupPremiumBSP/docs/index.rst` and `modules/GreenupRfidReader/docs/index.rst` in English (clean-room).
- [ ] Sign commits with DCO (`git commit -s`) in the `everest-core` fork.
