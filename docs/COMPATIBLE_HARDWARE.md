# Hardware Compatibility Matrix

<!-- SPDX-License-Identifier: Apache-2.0 -->

This document lists the **Legrand Green'up Premium** AC charging stations and **ATmega2560** power board firmware versions compatible with `greenup-everest`.

---

## Support Levels

| Level | Description |
| :--- | :--- |
| **Validated** | Tested end-to-end on real hardware with `everest-core` and OCPP 1.6J (full HIL matrix passed). |
| **Expected compatible** | Shares the validated single-phase Type 2S architecture; not yet tested on this exact catalog reference. |
| **Experimental** | Implemented and covered by automated unit and E2E simulation tests (`greenup-fm6-sim`), but **not yet validated on physical hardware** (domestic 2P+T socket, three-phase 11–22 kW, and dual-point stations). |

---

## Recommended EVerest Configuration

| Station topology | Configuration file |
| :--- | :--- |
| Single-point Type 2S (no domestic socket) | [`config/config-greenup-pro-single.yaml`](../config/config-greenup-pro-single.yaml) |
| Metal Pro 1-point (Type 2S + 2P+T socket) | [`config/config-greenup-pro-metal-1pt.yaml`](../config/config-greenup-pro-metal-1pt.yaml) |
| Metal Pro 2-point (2× Type 2S + 2× 2P+T, dual ATmega) | [`config/config-greenup-pro-dual.yaml`](../config/config-greenup-pro-dual.yaml) |

---

## Charging Station Reference Matrix

### 1. Plastic Wallbox — Single Charge Point (Without Kit)

| Model | Legrand Ref. | Power Range | Grid | T2S | 2P+T | Status | Config | Notes |
| :--- | :--- | :--- | :--- | :---: | :---: | :--- | :--- | :--- |
| Green'up Premium 3.7–4.6 kW T2 | **0 580 00** | 3.7–4.6 kW | 1P | 1 | 0 | Expected compatible | `single` | Same single-phase T2S architecture as `0 580 01` |
| Green'up Premium 3.7–7.4 kW T2 | **0 580 01** | 3.7–7.4 kW | 1P | 1 | 0 | **Validated** | `single` | HIL matrix 14/14 passed (2026-12-22) |
| Green'up Premium 11–22 kW T2 | **0 580 02** | 11–22 kW | 3P | 1 | 0 | Experimental | `single` | Three-phase supported (`13 A` min floor) |
| Green'up Premium 3.7–4.6 kW T2 + Schuko | **0 580 03** | 3.7–4.6 kW | 1P | 1 | 1 | Experimental | `metal-1pt` | Supervised 2P+T with T2S preemption |
| Green'up Premium 3.7–7.4 kW T2 + Schuko | **0 580 04** | 3.7–7.4 kW | 1P | 1 | 1 | Experimental | `metal-1pt` | Supervised 2P+T with T2S preemption |
| Green'up Premium 3.7–4.6 kW T2 + Schuko (Intl) | **0 580 30** | 3.7–4.6 kW | 1P | 1 | 1 | Experimental | `metal-1pt` | Export variant (no TIC input) |
| Green'up Premium 3.7–7.4 kW T2 + Schuko (Intl) | **0 580 35** | 3.7–7.4 kW | 1P | 1 | 1 | Experimental | `metal-1pt` | Export variant (no TIC input) |

### 2. Plastic Wallbox — Single Charge Point (Factory Bundled with 059056 Kit)

| Model | Legrand Ref. | Power Range | Grid | T2S | 2P+T | Status | Config | Notes |
| :--- | :--- | :--- | :--- | :---: | :---: | :--- | :--- | :--- |
| Green'up Premium 3.7–4.6 kW T2 with kit | **0 590 00** | 3.7–4.6 kW | 1P | 1 | 0 | Expected compatible | `single` | Includes `0 590 56` kit |
| Green'up Premium 3.7–7.4 kW T2 with kit | **0 590 01** | 3.7–7.4 kW | 1P | 1 | 0 | Expected compatible | `single` | Includes `0 590 56` kit |
| Green'up Premium 11–22 kW T2 with kit | **0 590 02** | 11–22 kW | 3P | 1 | 0 | Experimental | `single` | Three-phase supported (`13 A` min floor) |
| Green'up Premium 3.7–4.6 kW T2 + Schuko with kit | **0 590 03** | 3.7–4.6 kW | 1P | 1 | 1 | Experimental | `metal-1pt` | Includes `0 590 56` kit |
| Green'up Premium 3.7–7.4 kW T2 + Schuko with kit | **0 590 04** | 3.7–7.4 kW | 1P | 1 | 1 | Experimental | `metal-1pt` | Includes `0 590 56` kit |
| Green'up Premium 3.7–4.6 kW T2 with kit | **0 590 05** | 3.7–4.6 kW | 1P | 1 | 0 | Expected compatible | `single` | Includes `0 590 56` kit |
| Green'up Premium 3.7–7.4 kW T2 with kit | **0 590 06** | 3.7–7.4 kW | 1P | 1 | 0 | Expected compatible | `single` | Equivalent to `0 580 01` + `0 590 56` |
| Green'up Premium 11–22 kW T2 with kit | **0 590 07** | 11–22 kW | 3P | 1 | 0 | Experimental | `single` | Three-phase supported (`13 A` min floor) |
| Green'up Premium 3.7–4.6 kW T2 + Schuko with kit | **0 590 08** | 3.7–4.6 kW | 1P | 1 | 1 | Experimental | `metal-1pt` | Includes `0 590 56` kit |
| Green'up Premium 3.7–7.4 kW T2 + Schuko with kit | **0 590 09** | 3.7–7.4 kW | 1P | 1 | 1 | Experimental | `metal-1pt` | Includes `0 590 56` kit |
| Green'up Premium 3.7–4.6 kW T2 + Schuko with kit (Intl) | **0 590 30** | 3.7–4.6 kW | 1P | 1 | 1 | Experimental | `metal-1pt` | Export variant |
| Green'up Premium 3.7–7.4 kW T2 + Schuko with kit (Intl) | **0 590 35** | 3.7–7.4 kW | 1P | 1 | 1 | Experimental | `metal-1pt` | Export variant |
| Green'up Premium 3.7–4.6 kW T2 + Schuko (no breaker) | **0 590 70** | 3.7–4.6 kW | 1P | 1 | 1 | Experimental | `metal-1pt` | Variant without integrated breaker |
| Green'up Premium 3.7–7.4 kW T2 + Schuko (no breaker) | **0 590 71** | 3.7–7.4 kW | 1P | 1 | 1 | Experimental | `metal-1pt` | Variant without integrated breaker |

### 3. Metal Pro Wallbox — Single Charge Point (1 Point)

| Model | Legrand Ref. | Power Range | Grid | T2S | 2P+T | Status | Config | Notes |
| :--- | :--- | :--- | :--- | :---: | :---: | :--- | :--- | :--- |
| Green'up Premium Metal 3.7–4.6 kW 1 pt | **0 580 10** / **0 590 10** | 3.7–4.6 kW | 1P | 1 | 1 | Experimental | `metal-1pt` | `0 590 10` bundled with `0 590 56` kit |
| Green'up Premium Metal 3.7–7.4 kW 1 pt | **0 580 12** / **0 590 12** | 3.7–7.4 kW | 1P | 1 | 1 | Experimental | `metal-1pt` | `0 590 12` bundled with `0 590 56` kit |
| Green'up Premium Metal 11–22 kW 1 pt | **0 580 14** / **0 590 14** | 11–22 kW | 3P | 1 | 1 | Experimental | `metal-1pt` | Three-phase + supervised 2P+T |
| Green'up Premium Metal 3.7–4.6 kW 1 pt EV | **0 580 41** / **0 590 41** | 3.7–4.6 kW | 1P | 1 | 1 | Experimental | `metal-1pt` | EV variant |
| Green'up Premium Metal 3.7–7.4 kW 1 pt EV | **0 580 43** / **0 590 43** | 3.7–7.4 kW | 1P | 1 | 1 | Experimental | `metal-1pt` | EV variant |
| Green'up Premium Metal 11–22 kW 1 pt EV | **0 580 48** / **0 590 48** | 11–22 kW | 3P | 1 | 1 | Experimental | `metal-1pt` | Three-phase EV variant |

### 4. Metal Pro Wallbox — Dual Charge Points (2 Points, Dual ATmega2560)

Dual-point stations contain **two independent ATmega2560 power boards** connected over two separate USB serial links. `GreenupPremiumBSP` uses automatic port discovery and `Side?` (`Side:49` = `right`, `Side:48` = `left`) to bind each module instance deterministically.

| Model | Legrand Ref. | Power Range | Grid | T2S | 2P+T | Status | Config | Notes |
| :--- | :--- | :--- | :--- | :---: | :---: | :--- | :--- | :--- |
| Green'up Premium Metal 3.7–4.6 kW 2 pts | **0 580 11** / **0 590 11** | 3.7–4.6 kW | 1P | 2 | 2 | Experimental | `dual` | Dual ATmega2560 + shared RFID |
| Green'up Premium Metal 3.7–4.6 kW 2 pts EV | **0 580 42** / **0 590 42** | 3.7–4.6 kW | 1P | 2 | 2 | Experimental | `dual` | EV variant |
| Green'up Premium Metal 3.7–7.4 kW 2 pts | **0 580 13** / **0 590 13** | 3.7–7.4 kW | 1P | 2 | 2 | Experimental | `dual` | Dual ATmega2560 + shared RFID |
| Green'up Premium Metal 3.7–7.4 kW 2 pts EV | **0 580 44** / **0 590 44** | 3.7–7.4 kW | 1P | 2 | 2 | Experimental | `dual` | EV variant |
| Green'up Premium Metal 11–22 kW 2 pts | **0 580 15** / **0 590 15** | 11–22 kW | 3P | 2 | 2 | Experimental | `dual` | Dual three-phase ATmega2560 |
| Green'up Premium Metal 11–22 kW 2 pts EV | **0 580 49** / **0 590 49** | 11–22 kW | 3P | 2 | 2 | Experimental | `dual` | Dual three-phase EV variant |

---

## Communication Hardware & RFID Readers

- **Host controller**: Legrand **0 590 56** IP Communication Kit (Raspberry Pi 3B / 3B+). Running a clean **Raspberry Pi OS 64-bit Lite (Debian 13 Trixie)** image on a fresh industrial microSD card is strongly recommended over the unmaintained factory OS.
- **RFID readers** (optional):
  - **V02 USB CDC** reader (`/dev/ttyACM0`, `9600 8N1`).
  - **V01 Wiegand-34 GPIO** reader (`gpiochip0`, BCM `GPIO 17`/`18`, supported via `libgpiod` v1 and v2).
  - Stations without a physical RFID reader operate normally with `reader_type: auto`.

---

## ATmega2560 Power Board Firmware Compatibility

> [!IMPORTANT]
> `greenup-everest` is **designed and officially targeted to run on stock Legrand firmware `V01.19.02`**. It is theoretically compatible with the three earlier official releases down to `V01.17.27`, though those older versions are not validated against this driver.

| Firmware Version | File Reference | Support Status | Notes |
| :--- | :--- | :--- | :--- |
| **`V01.19.02`** | `FirmwareBoardA-V01;19;02.hex` | **Supported (Primary target)** | Recommended stock official firmware |
| **`V01.18.10`** | `FirmwareBoardA-V01;18;10.hex` | Theoretically compatible | Older official release; untested with `greenup-everest` |
| **`V01.18.04`** | `FirmwareBoardA-V01;18;04.hex` | Theoretically compatible | Older official release; untested with `greenup-everest` |
| **`V01.17.27`** | `FirmwareBoardA-V01;17;27.hex` | Theoretically compatible | Minimum compatible official release; untested with `greenup-everest` |

If your ATmega2560 power board is running an older firmware version and you wish to upgrade it to `V01.19.02`, you can use the independent companion utility [`greenup-flash`](https://github.com/BolzaW/greenup-flash) (which also provides safe Flash backups and bootloader recovery).

---

## Call for Testers

Only reference **`0 580 01`** (single-phase 7.4 kW, Type 2S only, no physical RFID reader) is available to the author and has been validated end-to-end on real hardware.

Real-world feedback, logs, and validation reports are warmly welcome for any other variant listed above — especially **three-phase stations**, **models with a domestic 2P+T socket**, **dual-point stations**, **physical RFID readers (V02 USB / V01 Wiegand-34)**, **external MID RS485 / DLM meters**, and **earlier ATmega2560 firmware versions (`V01.17.27`–`V01.18.10`)**. Please open a GitHub issue to share your results.
