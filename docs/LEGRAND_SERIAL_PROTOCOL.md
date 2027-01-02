# Legrand Serial Protocol — `FM:6` (OCPP) Reference for `greenup-everest`

<!-- SPDX-License-Identifier: Apache-2.0 -->

> **Firmware Target:** Stock official Legrand **ATmega2560** firmware **`V01.19.02`** (theoretically compatible down to `V01.17.27`, see [Hardware Compatibility Matrix](COMPATIBLE_HARDWARE.md)).  
> **Physical Interface:** USB serial (FTDI) at **115200 bps, 8N1**.  
> **Framing:** Host commands (TX) are terminated with a single Carriage Return (`\r`, `0x0D`); `\n` is ignored. Board replies and spontaneous notifications (RX) are terminated with `\r\n` (CRLF). Unrecognized commands return `Default:<Command>`.

This document describes the **subset of the Legrand ATmega2560 serial protocol used by `greenup-everest` in supervised OCPP fail-closed mode (`FM:6`)**. For operating modes outside `greenup-everest`'s scope (direct charging, dry contacts, Linky TIC, weekly calendar, BLE control, diagnostic `*TM` modes, and factory bench commands), see the general reference in [`greenup-link`](https://github.com/BolzaW/greenup-link/blob/main/docs/LEGRAND_SERIAL_PROTOCOL.md).

---

## 1. Physical Link, Dual-Point Discovery & Bootloader Recovery

- **Line discipline:** `115200 bps`, 8 data bits, no parity, 1 stop bit (`8N1`). Commands end with `?` for queries or have no `?` for setters/actions.
- **Dual-point station discovery:** Dual-point stations expose two independent ATmega2560 boards over separate `/dev/ttyUSB*` devices. Each `GreenupPremiumBSP` instance queries `Side?` during handshake and matches `target_side` against the ASCII decimal reply:
  - `Side:48` (`'0'`) → `left`
  - `Side:49` (`'1'`) → `right`
- **Bootloader recovery:** If the ATmega2560 is held in its bootloader at startup (emitting ESC byte `0x1B` or staying silent in response to `RaspberryPiModeOK`), the driver transmits the 7-byte exit sequence, waits briefly, flushes input, and retries the handshake:

  ```text
  1B 01 00 01 0E 11 04
  ```

---

## 2. Deterministic Startup Handshake (`FM:6`, Zero EEPROM Wear)

`GreenupController` executes the following sequence on connection. Provisioning commands that write EEPROM are issued **only when the queried value differs from the target**, so normal restarts perform zero EEPROM writes.

| Step | Command (TX) | Purpose & Ordering Constraint |
| :---: | :--- | :--- |
| 1 | `RaspberryPiModeOK` | Enters supervisor mode (triggers bootloader exit recovery if `0x1B` or silent). |
| 2 | `Side?` | Early side check for dual-point port matching (`48` = `left`, `49` = `right`). |
| 3 | `SoftwareVersion?` | Reads firmware version (`Vxx.yy.zz`). |
| 4 | `HardwareVersion?` | Reads hardware board revision (`Vxx.yy.zz`). |
| 5 | `Reference?` | Reads 6-digit commercial reference to determine topology (1P/3P, domestic socket, max rated current, safety floor). |
| 6 | `SerialNumber?` | Reads 6-digit serial number. |
| 7 | `CCS?` | Reads boot-time DIP-switch hardware max current limit (16–32 A). |
| 8 | `FM?` → `FM:6` | Enforces `FM:6` **only if `FM != 6`**. **Must run before `ModbusDLMA`** because switching to `FM:6` resets `ModbusDLMA` to `0`. |
| 9 | `BT?` → `BTNOK` | Sent **only if `disable_bluetooth` is enabled and `BT == 1`**. Because `BTNOK` triggers a factory EEPROM reset, the driver immediately re-enforces `FM:6` right after. |
| 10 | `CCEl?` → `CCEl:<CCS>` | Unlocks any legacy EEPROM current limit up to the board hardware rating (`CCS`, clamped `[8, 32]`) **only if `CCEl < CCS`**, preventing EEPROM wear ping-pong on 20 A or DIP-limited boards. Runs after `BTNOK`/`FM:6`. |
| 11 | `ModbusEMA?` / `ModbusDLMA?` *(+ optional `ModbusB?` / `ModbusP?`)* | Queries (and, outside `auto` mode, provisions) RS485 MID/DLM meter flags and optional serial baud/parity settings. Runs **after `FM:6`** so `ModbusDLMA` is not cleared. |
| 12 | `OCPPCTO:<ms>` | Sets the badge-to-plug authorization timeout in milliseconds (clamped from 10–300 s). |
| 13 | `RFIDE?` → `RFIDEOK` *(if `0`)* + `RFIDUM?` → `RFIDUMOK` *(if `0`)* + `OCPPPACNOK`/`OCPPPACOK` | **Mandatory `FM:6` invariant** (even on stations without a physical RFID reader): delegates authorization control to the supervisor, and configures optional front-panel button OCPP notifications in RAM (`OCPPPACNOK` by default). Querying first avoids resetting `RFIDA` to `2` during a hot-boot reconnect mid-charge. |
| 14 | `T2COK` + `2PCOK` / `2PCNOK` | Enables Type 2S connector and enables/disables the auxiliary 2P+T socket according to `dom_socket_mode`. |
| 15 | `E?`, `State?`, `CAUNOK` *(if `State:A`)*, `PP?`, `CP?`, `DOM?` | Hot-boot state resynchronization + fail-closed cold-boot guard (`CAUNOK` in RAM only when idle in `State:A`). If `State:A`, the driver synthesizes `Preparing-T2S`, `Preparing-DOM`, or `Available` from `CP?` and `DOM?` rather than relying on `OCPPPS?`. |

---

## 3. Commands Used by `greenup-everest`

### 3.1 Identification & Link Supervision

| Command (TX) | Expected Reply (RX) | Notes |
| :--- | :--- | :--- |
| `RaspberryPiModeOK` | `DIP1:`..`DIP4:` + `Initialized:<0\|1>` (1st call)<br>`Side:<48\|49>` + `DIP1:`..`DIP4:` (subsequent calls) | Declares the supervisor online and unlocks the full supervisor command API. `DIP1`..`DIP4` are reported in reverse order of the physical switches (Switch 4 = `DIP1` … Switch 1 = `DIP4`). |
| `Side?` | `Side:<48\|49>` | Socket side identifier (`48` = `left`, `49` = `right`). |
| `SoftwareVersion?` | `SoftwareVersion:Vxx.yy.zz` | Application firmware version (e.g., `SoftwareVersion:V01.19.02`). |
| `HardwareVersion?` | `HardwareVersion:Vxx.yy.zz` | Power board hardware revision. |
| `Reference?` | `Reference:<6 digits>` | 6-digit Legrand catalog reference (e.g., `Reference:058001`). |
| `SerialNumber?` | `SerialNumber:<6 digits>` | 6-digit production serial number. |
| `CCS?` | `CCS:<XX>` | Hardware maximum current limit initialized at boot from DIP switches 3 & 4 (`16`, `20`, `25`, or `32` A). |
| `ping` | `pong` | Periodic keepalive probe (logged at `DEBUG` level only). |
| `Reset` | `State:X` | Software reboot of the ATmega2560; re-runs self-tests and emits `RaspberryPi?` when ready. |

### 3.2 Provisioning & Mode Configuration

| Command (TX) | Expected Reply (RX) | Notes |
| :--- | :--- | :--- |
| `FM?` | `FM:<1\|2\|4\|5\|6>` | Queries the active operating mode. |
| `FM:6` | `FM:6` *(+ `ModbusDLMA:0`)* | Activates OCPP fail-closed mode and writes it to EEPROM. Side effects: forces `CAU = 0` (fail-closed), disables Bluetooth (`BT = 0` in EEPROM), switches RS485 bus to Modbus mode, resets `CCCo = CCS` and `CCTIC = CCS`, and **resets `ModbusDLMA = 0` in EEPROM** while **preserving `ModbusEMA`**. |
| `BT?` | `BT:<0\|1>` | Queries Bluetooth transceiver state. |
| `BTNOK` | `BT:0` | Powers off Bluetooth and saves `BT = 0` in EEPROM. **Side effect:** triggers a factory EEPROM reset (erases operating mode, schedule, pairing data, and resets `CCEl` to `CCS`). |
| `CCEl?` | `CCEl:<XX>` | Queries the persistent EEPROM current limit (legacy cap). |
| `CCEl:%02d` | `CCEl:<XX>` | Raises the persistent EEPROM cap up to the board's `CCS` rating (clamped `[8, 32]`, requires 2-digit zero-padded format `XX`). **Never used for dynamic Smart Charging** to avoid EEPROM wear. |
| `ModbusEMA?` / `ModbusEMA:<0\|1>` | `ModbusEMA:<0\|1>` | Queries or enables/disables polling of an external RS485 MID meter (fixed Modbus address `5`). Stored in EEPROM. Disabling also clears `ModbusDLMA` to `0`. |
| `ModbusDLMA?` / `ModbusDLMA:<0\|1>` | `ModbusDLMA:<0\|1>` | Queries or enables/disables Dynamic Load Management (DLM) meter interpretation on the external RS485 meter. Stored in EEPROM. |
| `ModbusB?` / `ModbusB:<0..8>` | `ModbusB:<0..8>` | Optional RS485 baud rate index for external MID/DLM meter (`0`=1200, `1`=2400, `2`=4800, `3`=9600, `4`=19200 default, `5`=28800, `6`=38400, `7`=57600, `8`=115200). Stored in EEPROM; only queried/written when `modbus_baud_rate != "auto"`. |
| `ModbusP?` / `ModbusP:<0..2>` | `ModbusP:<0..2>` | Optional RS485 parity for external MID/DLM meter (`0`=none, `1`=even default, `2`=odd). Stored in EEPROM; only queried/written when `modbus_parity != "auto"`. |
| `RFIDEOK` | `RFIDE:1` then `RFIDAF:2` | Enables supervisor-controlled RFID/session workflow. **Required invariant in `FM:6`** even without a physical reader. |
| `RFIDUMOK` | `RFIDUM:1` | Delegates authorization decisions to the supervisor (online OCPP mode). |
| `OCPPPACOK` / `OCPPPACNOK` | *(no reply)* | Enables or disables front-panel button OCPP notifications in RAM (`OCPPPAC:0` during an active session, `OCPPPAC:1` in idle/Preparing, plus button LED blinking while `Preparing`). Opt-in via `enable_front_button_ocpp`. |
| `OCPPCTO:<ms>` | `OCPPCTO:<ms>` | Sets badge-to-plug connection timeout in **milliseconds** (driver clamps input to 10–300 s → `10000`–`300000` ms). |
| `T2COK` / `T2CNOK` | `T2C:1` / `T2C:0` | Enables or inhibits the Type 2S connector. |
| `2PCOK` / `2PCNOK` | `2PC:1` / `2PC:0` | Enables or inhibits the auxiliary domestic 2P+T (Schuko) socket. Type 2S always preempts 2P+T in hardware. |

### 3.3 Real-Time Charge, Current & Authorization Control

All runtime control commands below operate **strictly in RAM** (zero EEPROM wear during charging sessions).

| Command (TX) | Expected Reply (RX) | Notes |
| :--- | :--- | :--- |
| `CC:%02d` | `CC:<effective>` | Sets the volatile RAM supervisor current limit (`CCCo`). **2-digit zero-padded format is mandatory** (e.g., `CC:08`, not `CC:8`). When charging/waiting (`C`/`D`/`E`/`I`), recalculates the Control Pilot PWM immediately and emits the effective `CC:<val>`. |
| `CAUOK` / `CAUNOK` | `CAU:1` / `CAU:0` | Sets charge authorization. `CAUNOK` pauses charging cleanly (PWM off, contactor opened off-load via `State:W`) while keeping the Type 2S cable locked (`SuspendedEVSE`). `CAUOK` authorizes/resumes contactor closure. |
| `RFIDA:<0..5>` | `RFIDA:<val>` *(in `State:A`)*<br>`RFIDAF:<3\|4>` *(other states)* | Controls RFID authorization state & front-panel LED animation:<br>• `0`: Refused<br>• `1`: Accepted (arms T2S lock upon plug-in)<br>• `2`: Idle<br>• `3`: Reset / cancel<br>• `4`: Inhibit unlock (stop with cable kept locked, `State:K`/`State:O`)<br>• `5`: Pending authorization animation<br>Outside `State:A`, only `RFIDA:4` returns `RFIDAF:4`; any other value clears the RFID session and forces `RFIDAF:3`. |
| `RFIDIdLP:<hex>` | `RFIDIdLP:<hex>` | Declares a badge UID presented in `State:A` (e.g., real badge UID or `REMOTE` for `RemoteStartTransaction`). Ignored if shorter than 3 characters. |
| `RFIDId:<hex>` | `RFIDId:<hex>` *(or `RFIDAF:2` if `< 3` chars)* | Stores the accepted badge UID for the active session. With `RFIDUM=1`, a UID shorter than 3 characters cancels the badge and emits `RFIDAF:2`. |
| `Unlock` | `Unlock` then `State:A` *(+ `RFIDAF:3` in `FM:6`)*<br>or `E:0002` + `State:R` | Cleanly stops an active charge if needed (CP to +12 V, `State:W`, waits up to 6.1 s for the EV to drop 6 V, opens contactor), pulses the lock motor to release the T2S cable, and emits `Unlock`, `State:A`, and `RFIDAF:3`. |

> **Effective current formula & PWM floor (supervised mode):**  
> The ATmega computes the effective setpoint as:  
> `CC = min(CCS, CCCa, CCTIC_if_enabled, CCEl, CCCo)` *(capped to 16 A if the EV requests immediate charge on plug-in)*.  
> In hardware, the Control Pilot PWM output is floored to **~7.2 A in single-phase** and **~13.2 A in three-phase** (`greenup-everest` enforces `min_current_A`, default `8 A` in 1P and `13 A` in 3P).

### 3.4 Runtime Status Queries

| Command (TX) | Expected Reply (RX) | Notes |
| :--- | :--- | :--- |
| `State?` | `State:<A..Z>` | Queries current FSM state letter. |
| `E?` | `E:<0000..0015>` | Queries active/last error code (see Section 5). |
| `CP?` | `CP:<volts>` | Measures and returns peak Control Pilot voltage (`12`, `9`, `6`, `3`, or `0`). |
| `PP?` | `PP:<amps>` | Measures and returns Proximity Pilot cable ampacity (`0`, `13`, `20`, `32`, or `63`). |
| `DOM?` | `DOM:<0\|1>` | Reads the domestic 2P+T socket presence micro-switch (`1` = plugged). |

### 3.5 Pitfalls & Commands to Avoid in `FM:6`

| Command / Pattern | Why to avoid |
| :--- | :--- |
| `CAU?` | **Do not use.** If the internal T2S and domestic authorization flags differ, `CAU?` resets both to `0` and **abruptly cuts off an active charge**. |
| `OCPPPS?` | Not used for hot-boot resync in `greenup-everest`: it never returns `Finishing` (states `K`, `M`, `O`, `P` are reported as `Faulted` on query). |
| `CC:8` / `CCEl:8` / `CCS:8` | Single-digit values are parsed incorrectly (`":8"` → `0 A`). Always send 2 digits (`CC:08`). |
| `CCEl:<val>` in loop | Writes to EEPROM (~100 k cycle endurance). Use volatile `CC:%02d` for dynamic Smart Charging / DLM. |
| `BTNOK` / `BTOK` unconditionally | Triggers a factory EEPROM reset; only send when `BT?` returns `1`, and immediately re-send `FM:6`. |
| `Side:<0\|1>` in supervisor mode | Supervisor mode parses an integer ASCII code (`48` or `49`). Sending literal `0` silently falls back to `49` (`right`). |
| `ModbusAddr:` / `ModbusSB:` | `ModbusAddr` only configures the charger's own Modbus RTU slave address (`FM:5`; external MID meter is hardcoded to address `5`). `ModbusSB:` has a stock `V01.19.02` firmware parsing bug (`substring(8)` instead of `substring(9)`), so stop bits must not be written via serial. |

---

## 4. Spontaneous Frames & Telemetry (RX)

### 4.1 Session, State & RFID Events

| Frame (RX) | Trigger | Description |
| :--- | :--- | :--- |
| `RaspberryPi?` | End of boot | Ready prompt emitted after power-up or `Reset`. |
| `CCCa:<amps>` / `CCS:<amps>` | T2S plug-in (`State:A`) | Cable ampacity and station max limit emitted just before `SBF:1` / `Start`. |
| `SBF:1` / `SBF:0` | Session start / stop / button | Signals session flag change (`1` = armed/active, `0` = cleared). |
| `Start` | Session open | Emitted when entering `State:B` (T2S) or `State:F` (2P+T). |
| `State:<A..Z>` | FSM transition | Emitted immediately on every state transition. |
| `CC:<amps>` | Limit update | Effective charging current setpoint applied to the CP PWM signal. |
| `OCPPStatus:<status>` | `FM:6` + `RFIDEOK` + `RFIDUMOK` | Values: `Available`, `Preparing` *(badge accepted before plug-in)*, `Preparing-T2S`, `Preparing-DOM`, `Charging`, `SuspendedEVSE`, `SuspendedEV`, `Faulted`, `Unavailable`. |
| `OCPPPAC:<0\|1>` | `FM:6` + `RFIDEOK` + `OCPPPACOK` | Front-panel button long press while a plug is connected: `0` outside `State:A` (triggers local stop request in `greenup-everest`), `1` in `State:A` (logged only to preserve fail-closed authorization). |
| `RFIDAF:<2\|3\|4>` | RFID state update | Asynchronous feedback (`2` = idle/cleared/timeout, `3` = reset/unlock finished, `4` = unlock inhibited). |
| `Unlock` | Unlock complete | Emitted once the T2S lock pin has retracted successfully. |
| `WT:<h>:<m>:<s>:CT:<h>:<m>:<s>:<EVplug\|DOMplug>:<HP_W>:<HC_W>:` | Session close | End-of-session summary ticket (waiting time, charging time, socket type, average peak/off-peak powers). |
| `E:<code4>` | Boot / fault event | Emitted on boot (`E:0000`) and when a hardware fault occurs or clears. |

### 4.2 High-Frequency Telemetry (1 Hz)

These frames are emitted once per second and logged strictly at `DEBUG` level in `greenup-everest`:

- **Onboard current measurement (active charge):**
  - `CPh:Mono` or `CPh:Tri` — emitted on the 1st second of charge and repeated every 60 s.
  - `CCI:<L1>` (single-phase) or `CCI:<L1>;<L2>;<L3>` (three-phase) — instantaneous RMS current in Amperes (also emitted during 2P+T charge on Phase 1).
- **External RS485 MID / DLM meter (only when `ModbusEMA:1` and meter at address `5` responds):**
  - `Freq:<Hz>` — grid frequency.
  - `Volt:<V1>` (single-phase) or `Volt:<V1>;<V2>;<V3>;<U12>;<U23>;<U31>` (three-phase) — phase and line voltages in V.
  - `DLMCI:<I1>;<I2>;<I3>` — DLM currents in A *(only emitted when `ModbusDLMA:1`; each phase reports `0` if its active power is `<= 0`)*.
  - `Ener:<Wh_imp>;<Wh_exp>;<varh_imp>;<varh_exp>` — cumulative energy registers.
  - `MP:<P1>;<Q1>;<S1>` (single-phase) or `MP:<P1>;<Q1>;<S1>;<P2>;<Q2>;<S2>;<P3>;<Q3>;<S3>` (three-phase) — active (W), reactive (var), and apparent (VA) powers.

---

## 5. Error Codes Emitted by `V01.19.02`

Only the following `E:00xx` codes are emitted by stock `V01.19.02` firmware (`0005`, `0006`, `0013`, and `0014` are not emitted):

| Code | Meaning | State |
| :--- | :--- | :---: |
| `E:0000` | No fault / fault cleared | `A` |
| `E:0001` | T2S connector lock failed to engage | `R` |
| `E:0002` | T2S connector lock failed to release | `R` |
| `E:0003` | Control Pilot short-circuit / 0 V detected | `T` |
| `E:0004` | Internal Control Pilot hardware fault | — |
| `E:0007` | T2S contactor welded / failed to open (shunt trip MX activated) | `S` |
| `E:0008` | T2S contactor failed to close | `R` |
| `E:0009` | EV diode fault / missing diode on CP negative cycle | — |
| `E:0010` | T2S overcurrent (`>= 120% CC` for 8 s) | `R` |
| `E:0011` | Domestic 2P+T overcurrent (`>= 19.2 A` for 8 s) | `R` |
| `E:0012` | Mains 230 V AC power loss / undervoltage | `V` |
| `E:0015` | 6 mA DC residual current (RDC-DD) fault (shunt trip MX activated) | `S` |

---

## 6. Key `FM:6` Sequences in `greenup-everest`

### 6.1 Plug-In Before Authorization (Anti-Sequestration)

```mermaid
sequenceDiagram
    participant EV as Vehicle (T2S)
    participant MCU as ATmega2560 (FM:6)
    participant DRV as GreenupPremiumBSP
    participant EVR as EVerest / OCPP

    EV->>MCU: Plugs cable (CP = 9 V, unlocked)
    Note over MCU: CAU=0, RFIDE=1, RFIDUM=1
    MCU-->>DRV: OCPPStatus:Preparing-T2S
    DRV-->>EVR: Event::CarPluggedIn (cable unlocked, Preparing)
    EVR->>DRV: Authorize (RFID or RemoteStart)
    DRV->>MCU: RFIDIdLP:<uid> / RFIDA:1 / RFIDId:<uid>
    Note over MCU: Engages motor lock
    MCU-->>DRV: CCCa:<A>, CCS:<A>, SBF:1, Start, State:B
    EVR->>DRV: allow_power_on(true) + PWM duty
    DRV->>MCU: CC:%02d + CAUOK
    MCU-->>DRV: State:D (or State:C / State:I if EV pauses)
```

### 6.2 Pause vs. Stop vs. Forced Unlock

| Action | Commands Sent by `greenup-everest` | Resulting Behavior |
| :--- | :--- | :--- |
| **Smart Charging / DLM Pause** (`0 A` / `cp_state_X1`) | `CAUNOK` only | Opens contactor cleanly (`State:W` → `State:B` / `SuspendedEVSE`). **Cable remains locked.** |
| **Resume from Pause** | `CC:%02d` + `CAUOK` | Re-applies current limit and closes contactor when EV requests charge. |
| **Normal Transaction Stop** (from `B`/`C`/`D`/`E`/`I`/`J`/`K`) | `CAUNOK` + `RFIDA:3` | Opens contactor (if closed), releases T2S lock, and returns cleanly to `State:A` without touching EEPROM. |
| **Forced Unlock** (`UnlockConnector`) | `Unlock` | Stops active charge if needed (up to 6.1 s deceleration), retracts T2S lock, emits `Unlock`, `State:A`, and `RFIDAF:3`. |

### 6.3 Domestic 2P+T Preemption by Type 2S

When `dom_socket_mode: evse` (`2PCOK`) is active, plugging a vehicle into the Type 2S socket while a domestic 2P+T charge is running (`State:G` / `State:H`) causes the ATmega2560 to **always prioritize Type 2S** in hardware: the 2P+T contactor is opened and the station switches to the Type 2S session.

---

## See Also

- [`modules/GreenupPremiumBSP/docs/index.rst`](../modules/GreenupPremiumBSP/docs/index.rst) — EVerest module configuration and interfaces
- [`docs/COMPATIBLE_HARDWARE.md`](COMPATIBLE_HARDWARE.md) — Supported Legrand references and firmware versions
- [`greenup-link` — Full `LEGRAND_SERIAL_PROTOCOL.md`](https://github.com/BolzaW/greenup-link/blob/main/docs/LEGRAND_SERIAL_PROTOCOL.md) — Exhaustive reference covering non-OCPP modes (`FM:1`, `FM:2`, `FM:4`, `FM:5`, Linky TIC, BLE, diagnostic `*TM` modes, and factory bench commands)
