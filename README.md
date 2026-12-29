# greenup-everest

<!-- SPDX-License-Identifier: Apache-2.0 -->

Native **C++17** hardware driver modules for [**EVerest**](https://github.com/EVerest/everest-core) supporting **Legrand Green'up Premium** EV charging stations, licensed under **Apache 2.0**.

> [!CAUTION]
> ### Electrical Safety Warning & Disclaimer
>
> **Mains Voltage Danger (230 V / 400 V — up to 32 A):**
> Lethal electrical currents are present inside the charging station. Any physical intervention, opening of the enclosure, or internal USB/GPIO wiring **MUST be performed with the upstream circuit breaker switched OFF** and absence of voltage verified.
>
> **Disclaimer & Trademarks:**
> `greenup-everest` is an independent open-source community project provided **"AS IS"** under the [Apache 2.0 License](LICENSE), without warranty of any kind. It is **not affiliated with, sponsored by, or endorsed by Legrand**. "Legrand" and "Green'up" are registered trademarks of their respective owners, referenced solely to identify hardware compatibility.

---

## Why This Project?

This project started when I wanted to integrate my own Legrand Green'up Premium charger into home automation through [`greenup-link`](https://github.com/BolzaW/greenup-link), because Legrand's stock software stack fell short of my needs (no local API, no MQTT, and a buggy OCPP implementation).

While building `greenup-link`, I learned Legrand's internal USB serial protocol and how the charger's ATmega2560 power board interacts with the communication kit. That closer look made something clear: the official **Legrand 059056 communication kit** (which is based on a Raspberry Pi) is surprisingly fragile in production — its SD card has a limited lifespan, and the stock software stack piles up bugs and heavy disk writes that only accelerate wear.

For **condominiums (HOAs) and businesses** relying on **OCPP**, **Modbus MID metering**, and **RFID access control**, a lightweight home-automation gateway is not enough: keeping these stations alive long-term calls for a solid, professional-grade stack. That is why I turned to [**EVerest**](https://github.com/EVerest/everest-core) and wrote this dedicated native driver.

If you own a Legrand Green'up Premium charging station, your SD card has failed, or you simply want a cleaner, long-lasting software solution, this project is made for you — check if your model and firmware are supported in the [Hardware Compatibility Matrix](docs/COMPATIBLE_HARDWARE.md).

---

## Overview

`greenup-everest` turns the **Legrand 059056 communication kit** (a Raspberry Pi connected to the internal USB serial bus of a Legrand Green'up Premium charger) into a full **EVerest** charge point supporting **OCPP 1.6J / 2.0.1**, **Smart Charging**, **RFID**, **MID RS485 metering**, **Dynamic Load Management (DLM)**, **single- and dual-point stations**, and optional **domestic 2P+T (Schuko) sockets**.

It provides two native EVerest C++17 modules:

1. **`GreenupPremiumBSP`** ([module docs](modules/GreenupPremiumBSP/docs/index.rst), [FM:6 serial protocol](docs/LEGRAND_SERIAL_PROTOCOL.md)) — One instance per ATmega2560 power board (automatic `right` / `left` side matching on dual-point stations):
   - `board_support` (`evse_board_support`): Type 2S Control Pilot state machine, PWM/current modulation (`CC:%02d`), contactor state, and hardware/RCD fault reporting (including 6 mA DC RDC-DD).
   - `powermeter` (`powermeter`): prioritizes external RS485 MID meter telemetry (`Ener:`, `Volt:`, `Freq:`, `MP:`) with automatic fallback to monotonic trapezoidal energy integration from onboard current measurements (`CCI:`).
   - `connector_lock` (`connector_lock`): motorized Type 2S lock control including OCPP `UnlockConnector`.
   - `dom_board_support`, `dom_powermeter`, `grid_powermeter` *(optional)*: auxiliary 2P+T socket supervision (with hardware T2S preemption) and building/head DLM meter (`DLMCI:`).
   - `auth` *(optional subscriber)*: drives the ATmega front-panel RFID LED animations (`RFIDA:5/1/0/3`) and arms the T2S lock on authorization.
2. **`GreenupRfidReader`** ([module docs](modules/GreenupRfidReader/docs/index.rst)) — One instance per station:
   - `token_provider` (`auth_token_provider`): auto-detects Legrand **V02 USB CDC** (`/dev/ttyACM0`, `9600 8N1`) and **V01 Wiegand-34 GPIO** (`libgpiod` v1 & v2, BCM GPIO `17`/`18`) RFID readers with configurable UID byte-order normalization and debouncing. Runs cleanly idle on stations without a physical RFID reader.

---

## Features

`greenup-everest` exposes the OCPP, metering, and load-management capabilities of Legrand Green'up Premium stations within EVerest:

- **Dedicated ATmega2560 OCPP mode (`FM:6`)** supervision with fail-closed behavior (`CAU = 0` at boot).
- **OCPP protocol support** (OCPP 1.6J / 2.0.1 via EVerest `OCPPmulti`).
- **Dynamic charging control** (Smart Charging current modulation, pause at `0 A`, and resume).
- **RFID badge management** (`GreenupRfidReader` supporting Legrand V02 USB CDC and V01 Wiegand-34 GPIO readers).
- **Optional RFID operation** — works cleanly on stations without a physical RFID reader (e.g., `RemoteStartTransaction`).
- **Modbus MID RS485 metering** support (plus building/head DLM meter integration and fallback current integration).
- **Dual-point (2-side) station support** with automatic USB discovery and `right`/`left` board matching.
- **Auxiliary domestic socket (2P+T / Schuko) support** with hardware Type 2S preemption.
- **Single-phase and three-phase station support** (with hardware auto-detection via `Reference?`).

> **Out of scope:** Legrand's *direct charging* and *external signal* operating modes are **not** managed by this project. If you are looking for simple local control or home automation (Home Assistant, MQTT, REST API, EVCC without OCPP), consider using [`greenup-link`](https://github.com/BolzaW/greenup-link) instead.

---

## Design Choices

- **100% stock official firmware (`V01.X.X`)**: Designed to operate directly on unmodified Legrand ATmega2560 firmware with zero custom firmware requirement.
- **OCPP fail-closed mode (`FM:6`)**:
  - Enforces `FM:6` + `RFIDEOK` + `RFIDUMOK` at handshake (`CAU = 0` at boot — no unauthenticated free charging before EVerest authorization).
  - Disables Bluetooth (`BTNOK`) by default in supervised deployments.
  - **Zero EEPROM wear during charging sessions**: once provisioned, all session control (`CAUOK`/`CAUNOK`, `CC:%02d`, `RFIDA:`, `RFIDId:`, `Unlock`) runs purely in RAM. Subsequent restarts issue zero EEPROM writes.
- **Anti-sequestration before authorization**: Plugging in a Type 2 cable before authorization keeps the ATmega in `State:A` (`OCPPStatus:Preparing-T2S`) with the cable **unlocked** and reports `Preparing` (never `SuspendedEVSE`).
- **Strict pause vs. stop distinction**:
  - Smart Charging / DLM pause (`0 A` / `cp_state_X1`): sends `CAUNOK` only — opens the contactor while keeping the cable locked (`SuspendedEVSE`).
  - Transaction stop (including from `State:I` / `SuspendedEV`): sends `CAUNOK` + `RFIDA:3` to release cleanly back to `State:A`.
  - Forced unlock (`UnlockConnector`): sends `Unlock`.
- **Hot-boot & availability resynchronization**: Queries `State?`, `CP?`, `PP?`, and `DOM?` during handshake and replays cached BSP state whenever `EvseManager` enables the connector (`enable(true)`), ensuring already-plugged vehicles are detected immediately on restart or `Inoperative -> Operative` transitions.
- **Bootloader & link resilience**: Automatically detects STK500v2 bootloader ESC (`0x1B`), sends the exit sequence, recovers cleanly from USB disconnects without TX queue deadlocks, and keeps 1 Hz telemetry frames at `DEBUG` level to avoid log spam.
- **Official safety current floors**: `8 A` default in single-phase (configurable down to `7 A`), `13 A` in three-phase, `16 A` fixed on domestic 2P+T.

---

## Built-In Simulator, OCPP Test Bench & Test Suite

`greenup-everest` ships with a full Software-in-the-Loop (SIL) and Hardware-in-the-Loop (HIL) toolchain so every scenario can be tested without touching a real charger:

- **`tools/greenup-fm6-sim`** — Standalone C++17 ATmega2560 `FM:6` hardware simulator over Linux PTYs (`/tmp/.../ttyUSB0`, `ttyUSB1`, `ttyACM0`) with a Unix control socket, single/dual board emulation, MID/DLM telemetry, DOM 2P+T preemption, bootloader ESC injection, and fault injection.
- **`tools/ocpp_bench.py`** — Interactive **OCPP 1.6J / 2.0.1 CSMS test bench** written in pure Python stdlib (zero `pip` dependencies, runs on Linux/WSL and Windows). Supports `remote_start`, `remote_stop`, `limit`, `unlock`, `availability`, `trigger`, `reset`, `auth_tag`, `--protocol ocpp2.0.1`, and full JSON frame logging.
- **`scripts/run_sim_env.sh`** — One-command launcher that spins up Mosquitto, `greenup-fm6-sim`, `everest-core` (`manager`), and `ocpp_bench.py` in an isolated workspace.
- **Automated tests**:
  - **59 C++ unit & PTY integration tests** (`tests/`, GoogleTest + `ctest`) covering protocol parsing, `FM:6` handshake, state machine, MID/fallback energy integration, RFID USB/Wiegand decoding, and the 5-scenario regression matrix, plus `OcppBenchTest` for the OCPP 1.6J / 2.0.1 test bench.
  - **Full-stack E2E tests** (`tests/e2e/`) exercising real `everest-core` + `OCPPmulti` (both **OCPP 1.6J** and **OCPP 2.0.1**) + `EvseManager` + `Auth` + `EnergyManager` + `GreenupPremiumBSP` + `GreenupRfidReader` against `greenup-fm6-sim` and `ocpp_bench.py`.
- **HIL validation**: Validated **14 / 14** on a real Legrand Green'up Premium `0 580 01` with a **059056 communication kit** (Raspberry Pi 3B+) running Debian 13 Trixie 64-bit — see [docs/TEST_PLAN_HIL_058001.md](docs/TEST_PLAN_HIL_058001.md) and archived logs in [docs/logs/hil_058001_2026-12-22.txt](docs/logs/hil_058001_2026-12-22.txt).

---

## How to Build

### 1. Native Linux / WSL2 Build (`x86_64`) & Tests

**Prerequisites**: an installed `everest-core` distribution (`EVEREST_CORE_DIST_DIR`), `ev-cli >= 0.8.1`, CMake ≥ 3.16, Ninja, C++17 compiler, Boost (`filesystem`, `log`, `program_options`, `thread`), and `libgpiod-dev` (optional, v1 or v2; Wiegand GPIO is enabled when present).

```bash
cmake -S . -B build -G Ninja \
  -DEVEREST_CORE_DIST_DIR=/path/to/everest-core/build/dist \
  -DEV_CLI=/path/to/everest-core/build/venv/bin/ev-cli

cmake --build build -j$(nproc)
ctest --test-dir build --output-on-failure
```

To install the modules into your `everest-core` `dist/` and run the full E2E test suite (requires `mosquitto` and `python3` + `PyYAML`):

```bash
cmake --install build --prefix /path/to/everest-core/build/dist

EVEREST_CORE_DIST_DIR=/path/to/everest-core/build/dist \
GREENUP_SIM_BIN="$PWD/build/tools/greenup-fm6-sim/greenup-fm6-sim" \
  python3 -m unittest discover -s tests/e2e -p 'test_*.py' -v
```

### 2. Cross-Compiling for the 059056 Communication Kit (`aarch64`, Debian 13 Trixie)

Cross-compiling natively on `x86_64` with `aarch64-linux-gnu-g++` and `ccache` is far faster than compiling directly on the 059056 communication kit (Raspberry Pi 3B+) or using QEMU emulation.

1. **Install cross-build tools on the host** (Ubuntu / Debian / WSL2):
   ```bash
   sudo apt update && sudo apt install -y \
     g++-aarch64-linux-gnu ccache cmake ninja-build pkg-config
   ```
2. **Prepare a Debian 13 Trixie `arm64` sysroot** (either from a `debian:trixie` multiarch setup or extracted `.deb` packages containing `libc6-dev`, `libstdc++-14-dev`, `libgcc-14-dev`, `linux-libc-dev`, `libboost-*-dev` 1.83, `libgpiod-dev` v2, `libssl-dev`, `libsqlite3-dev`, `libcurl4-openssl-dev`, `libsystemd-dev`, `libcap-dev`, `zlib1g-dev`, plus `ln -sfn usr/lib "$SYSROOT/lib"` if extracted manually).
3. **Create a CMake toolchain file (`aarch64-trixie-gcc.cmake`)**:
   ```cmake
   set(CMAKE_SYSTEM_NAME Linux)
   set(CMAKE_SYSTEM_PROCESSOR aarch64)
   set(CMAKE_SYSROOT "/path/to/trixie-arm64-sysroot")
   set(CMAKE_C_COMPILER /usr/bin/aarch64-linux-gnu-gcc)
   set(CMAKE_CXX_COMPILER /usr/bin/aarch64-linux-gnu-g++)
   set(CMAKE_C_COMPILER_LAUNCHER ccache)
   set(CMAKE_CXX_COMPILER_LAUNCHER ccache)
   set(CMAKE_FIND_ROOT_PATH "${CMAKE_SYSROOT}")
   set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
   set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
   set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
   set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE BOTH)
   ```
4. **Build minimal `everest-core` (only the 8 required modules) and `greenup-everest`**:
   ```bash
   export PKG_CONFIG_SYSROOT_DIR=/path/to/trixie-arm64-sysroot
   export PKG_CONFIG_LIBDIR="$PKG_CONFIG_SYSROOT_DIR/usr/lib/aarch64-linux-gnu/pkgconfig:$PKG_CONFIG_SYSROOT_DIR/usr/share/pkgconfig"

   cmake -S /path/to/everest-core -B /path/to/everest-core/build-arm64 -G Ninja \
     -DCMAKE_TOOLCHAIN_FILE=/path/to/aarch64-trixie-gcc.cmake \
     -DCMAKE_BUILD_TYPE=Release \
     -DCMAKE_INSTALL_PREFIX=/path/to/everest-core/build-arm64/dist \
     -DBUILD_TESTING=OFF -DEVEREST_BUILD_DOCS=OFF \
     -DEVEREST_BUILD_APPLICATIONS=OFF -DEVEREST_BUILD_MODULE_EEBUS=OFF \
     -DEVEREST_ENABLE_PY_SUPPORT=OFF -DEVEREST_ENABLE_JS_SUPPORT=OFF -DEVEREST_ENABLE_RS_SUPPORT=OFF \
     -DEVEREST_DEPENDENCY_ENABLED_LIBOCPP=ON -DEVEREST_DEPENDENCY_ENABLED_LIBCURL=ON \
     -DEVEREST_INCLUDE_MODULES="Auth;EnergyManager;EnergyNode;EvseManager;EvseSecurity;OCPPmulti;PersistentStore;System" \
     -DEV_CLI=/path/to/everest-core/build/venv/bin/ev-cli
   cmake --build /path/to/everest-core/build-arm64 -j$(nproc)
   cmake --install /path/to/everest-core/build-arm64

   cmake -S . -B build-arm64 -G Ninja \
     -DCMAKE_TOOLCHAIN_FILE=/path/to/aarch64-trixie-gcc.cmake \
     -DCMAKE_EXE_LINKER_FLAGS="-Wl,-rpath-link,/path/to/everest-core/build-arm64/dist/lib" \
     -DCMAKE_SHARED_LINKER_FLAGS="-Wl,-rpath-link,/path/to/everest-core/build-arm64/dist/lib" \
     -DCMAKE_BUILD_TYPE=Release \
     -DEVEREST_CORE_DIST_DIR=/path/to/everest-core/build-arm64/dist \
     -DEV_CLI=/path/to/everest-core/build/venv/bin/ev-cli \
     -DBUILD_TESTING=OFF -DBUILD_SIMULATOR=OFF
   cmake --build build-arm64 -j$(nproc)
   cmake --install build-arm64 --prefix /path/to/everest-core/build-arm64/dist
   ```

---

## How to Deploy

> [!WARNING]
> **Back up your original SD card first:** Before modifying anything, make a full raw disk image backup of the original microSD card containing Legrand's factory software stack. Without a backup, it will be impossible to reinstall or restore the original Legrand software later.

### 0. Prepare the SD Card

Depending on its manufacturing generation, the official **Legrand 059056 communication kit** is a **Raspberry Pi Model 3B or 3B+**.

Flash a new microSD card with a clean **Raspberry Pi OS** image with **SSH access enabled** — preferably **Raspberry Pi OS 64-bit Lite (Debian 13 Trixie)**, which is the version tested and validated in HIL (other Raspberry Pi OS releases are also supported as long as you compile against their matching sysroot).

### 1. Get the Bundle (Prebuilt Release or Self-Built)

**Option A — Prebuilt GitHub Release archive (recommended for Debian 13 Trixie `arm64`):**

On **Raspberry Pi OS 64-bit Lite (Debian 13 Trixie)**, you do not need to compile anything. Download the prebuilt `trixie-arm64` archive and `SHA256SUMS.txt` from [GitHub Releases](https://github.com/BolzaW/greenup-everest/releases) directly onto the Pi (replace `v0.1.0` with the desired tag):
```bash
VERSION=v0.1.0
ARCHIVE="greenup-everest-${VERSION}-trixie-arm64.tar.gz"
curl -fsSLO "https://github.com/BolzaW/greenup-everest/releases/download/${VERSION}/${ARCHIVE}"
curl -fsSLO "https://github.com/BolzaW/greenup-everest/releases/download/${VERSION}/SHA256SUMS.txt"
sha256sum -c --ignore-missing SHA256SUMS.txt
mv "${ARCHIVE}" /tmp/
```
The release archive already bundles `everest-core` (minimal 8 modules), `greenup-everest`, the ready-to-use configs in `etc/everest/`, and relocatable `$ORIGIN` RPATHs (plus `BUILD_INFO.txt`).

**Option B — Package your own cross-compiled build:**
```bash
cp config/config-greenup-pro-*.yaml config/ocpp-16-config.json \
  /path/to/everest-core/build-arm64/dist/etc/everest/

tar -C /path/to/everest-core/build-arm64/dist -czf /tmp/everest-greenup-trixie-arm64.tar.gz .
scp /tmp/everest-greenup-trixie-arm64.tar.gz pi@<KIT_IP>:/tmp/
```

### 2. Install Runtime Dependencies on the 059056 Communication Kit (Debian 13 Trixie)
```bash
sudo apt update && sudo apt install -y \
  mosquitto libboost-filesystem1.83.0 libboost-log1.83.0 \
  libboost-program-options1.83.0 libboost-thread1.83.0 \
  libgpiod3 libssl3t64 libsqlite3-0 libcurl4t64

sudo systemctl enable --now mosquitto
sudo usermod -aG dialout "$USER"   # log out and back in to apply

# Replace the filename below if using a self-built archive from Option B
ARCHIVE=/tmp/greenup-everest-v0.1.0-trixie-arm64.tar.gz
sudo mkdir -p /opt/everest
sudo tar -xzf "${ARCHIVE}" -C /opt/everest
sudo chown -R "$USER:$USER" /opt/everest
rm "${ARCHIVE}"

# Optional when using the prebuilt release archive (RPATHs use $ORIGIN), recommended for custom builds
echo "/opt/everest/lib" | sudo tee /etc/ld.so.conf.d/everest.conf
sudo ldconfig
```

### 3. Pick & Tune Your Configuration

Ready-to-use EVerest configurations are provided in [`config/`](config/) (see [docs/COMPATIBLE_HARDWARE.md](docs/COMPATIBLE_HARDWARE.md) for which model maps to each file, and [docs/OCPP_201_AND_TLS.md](docs/OCPP_201_AND_TLS.md) for OCPP 2.0.1 / 2.1 and TLS setup):

| Config file | Station topology |
| :--- | :--- |
| [`config/config-greenup-pro-single.yaml`](config/config-greenup-pro-single.yaml) | Single-point Type 2S (`0 580 01`, `0 580 02`, etc.) + RFID auto + **OCPP 1.6J** |
| [`config/config-greenup-pro-single-ocpp201.yaml`](config/config-greenup-pro-single-ocpp201.yaml) | Single-point Type 2S (`0 580 01`, `0 580 02`, etc.) + RFID auto + **OCPP 2.0.1 / 2.1** (`config/ocpp-201/custom/`) |
| [`config/config-greenup-pro-metal-1pt.yaml`](config/config-greenup-pro-metal-1pt.yaml) | Metal Pro 1-point (Type 2S + supervised 2P+T Schuko) + RFID + **OCPP 1.6J** |
| [`config/config-greenup-pro-dual.yaml`](config/config-greenup-pro-dual.yaml) | Metal Pro 2-point (2× Type 2S + 2× 2P+T, `right`/`left` auto-matching) + shared RFID + DLM + **OCPP 1.6J** |

Key parameters to adjust before first run:

1. **OCPP CSMS URL & Security**:
   - **OCPP 1.6J**: edit `/opt/everest/etc/everest/ocpp-16-config.json` (`"CentralSystemURI"`, e.g. `"ws://<CSMS_IP>:9000/GREENUP_058001"` or `"wss://..."`); the YAML configs already resolve `ChargePointConfigPath` to `<prefix>/etc/everest/ocpp-16-config.json`.
   - **OCPP 2.0.1 / 2.1**: edit `/opt/everest/etc/everest/ocpp-201/custom/NetworkConfiguration_1.json` (`OcppCsmsUrl`), `SecurityCtrlr.json` (`Identity`, `BasicAuthPassword`, `SecurityProfile`), and `ChargingStation.json` (`SupplyPhases`: `1` for 1P, `3` for 3P) — see [docs/OCPP_201_AND_TLS.md](docs/OCPP_201_AND_TLS.md) for full OCPP 2.x and **TLS (`EvseSecurity`)** instructions.
2. **Cable unlock behavior**:
   - In `ocpp-16-config.json`, `"StopTransactionOnEVSideDisconnect": true` and `"UnlockConnectorOnEVSideDisconnect": true` automatically stop the session and unlock the T2S cable when unplugged from the vehicle side (no re-badging required).
   - In the YAML config, `unlock_when_deauthorized: true` unlocks automatically on `RemoteStopTransaction` (convenient for home/private setups; set to `false` if a public operator requires re-badging to release the cable).
3. **Hardware options in `greenup_bsp`**:
   - `three_phase`: `false` (1P) or `true` (3P; automatically overridden when `Reference?` is recognized).
   - `min_current_A`: `8` by default (`7` allowed on single-phase, `13` minimum enforced in three-phase).
   - `dom_socket_mode`: `disabled`, `evse`, or `unmanaged`.
   - `modbus_meter_mode`: `auto` (read-only), `disabled`, `mid_meter`, or `dlm_meter`.

### 4. Start EVerest
Verify `/dev/ttyUSB0` is visible, then launch `manager`:
```bash
ls -l /dev/ttyUSB*
/opt/everest/bin/manager \
  --prefix /opt/everest \
  --config /opt/everest/etc/everest/config-greenup-pro-single.yaml
```

For unattended 24/7 operation, install the ready-to-use `systemd` unit ([`config/everest-greenup.service`](config/everest-greenup.service), bundled in `/opt/everest/etc/everest/`):
```bash
sudo cp /opt/everest/etc/everest/everest-greenup.service /etc/systemd/system/
# Optional: override config file or prefix without editing the unit file
echo 'EVEREST_CONFIG=/opt/everest/etc/everest/config-greenup-pro-single.yaml' | sudo tee /etc/default/everest-greenup
# Adjust User= in the unit file if your Pi account is not "pi" (must own /opt/everest)
sudo systemctl daemon-reload
sudo systemctl enable --now everest-greenup.service
journalctl -u everest-greenup.service -f
```

> [!NOTE]
> **Using your own Raspberry Pi instead of the 059056 kit:** Because the official 059056 communication kit is a standard Raspberry Pi, you can substitute the official hardware with any off-the-shelf Raspberry Pi (such as a **Raspberry Pi Zero 2 W**, Pi 4, or any other model) using a bit of custom power/USB wiring (which is outside the scope of this project).

---

## Ecosystem

`greenup-everest` is part of an independent community ecosystem for Legrand Green'up Premium charging stations:

- **`greenup-everest`** *(this repo)*: Native **EVerest** C++17 drivers (`GreenupPremiumBSP` & `GreenupRfidReader`) for OCPP 1.6J / 2.0.1, Smart Charging, RFID, MID RS485 metering, and single/dual charge points on stock Legrand firmware.
- **[`greenup-flash`](https://github.com/BolzaW/greenup-flash)**: Safe backup, patching, and flashing utility for the **ATmega2560** power board of Legrand Green'up Premium chargers (supports official firmware upgrades/downgrades, backups, emergency bootloader rescue, and optional custom firmware).
- **[`greenup-link`](https://github.com/BolzaW/greenup-link)**: Lightweight Rust gateway oriented toward **home automation** (local Web UI, REST API, Home Assistant MQTT Auto-Discovery, and EVCC integration without OCPP).

> [!NOTE]
> All three projects are **completely independent**: `greenup-everest` does **not** require `greenup-flash` or `greenup-link` and works out of the box on stock official Legrand firmware. However, `greenup-flash` can be handy to back up or update your ATmega2560 firmware, and `greenup-link` is a great lightweight alternative if you prefer direct Home Assistant / domotics integration over OCPP/EVerest.

---

## Call for Testers

I only own a **Legrand Green'up Premium `0 580 01`** (single-phase 7.4 kW Type 2S, without domestic 2P+T socket or physical RFID reader), so that is the only variant validated end-to-end on real hardware so far.

If you own another hardware configuration — **three-phase (11–22 kW)**, **domestic 2P+T (Schuko) socket**, **dual-point (2-side) station**, **physical RFID reader (V02 USB / V01 Wiegand-34)**, or **external MID RS485 / DLM meter** — your real-world feedback and logs are very welcome! Please open a GitHub issue using the **Hardware Compatibility Report (HIL)** template to share your test results and help promote those models in the [Hardware Compatibility Matrix](docs/COMPATIBLE_HARDWARE.md) (see also [CONTRIBUTING.md](CONTRIBUTING.md)).

---

## License

Licensed under the [Apache License, Version 2.0](LICENSE).
