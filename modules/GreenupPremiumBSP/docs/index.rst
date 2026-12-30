.. _everest_modules_handwritten_GreenupPremiumBSP:

.. *****************
.. GreenupPremiumBSP
.. *****************

The ``GreenupPremiumBSP`` module is a native EVerest board support, powermeter,
and connector lock driver for **Legrand Green'up Premium** AC EV charging
stations running stock official ATmega2560 firmware (``V01.X.X``) in supervised
OCPP fail-closed mode (``FM:6``).

Hardware Connection & Serial Protocol
=====================================

The host controller (e.g., Raspberry Pi) connects to the internal ATmega2560
power board over USB serial (FTDI) at **115200 bps, 8N1**, using CR-terminated
ASCII frames.

On dual-point stations (two independent ATmega2560 boards connected via
``/dev/ttyUSB*``), each ``GreenupPremiumBSP`` instance automatically discovers
and locks onto its assigned board by querying ``Side?`` (``Side:49`` for
``right``, ``Side:48`` for ``left``) according to the ``target_side``
configuration option.

Startup Handshake & Fail-Closed Mode (``FM:6``)
===============================================

During connection initialization, the driver executes a deterministic handshake:

1. **Supervisor mode entry & bootloader recovery**: sends
   ``RaspberryPiModeOK``. If the ATmega2560 is held in its STK500v2 bootloader
   (emitting ``0x1B`` or silent), the driver automatically transmits the 7-byte
   bootloader exit sequence and retries.
2. **Hardware identification**: queries ``Side?``, ``SoftwareVersion?``,
   ``HardwareVersion?``, ``Reference?``, ``SerialNumber?``, and ``CCS?`` to
   determine the station topology (single- or three-phase, maximum current
   rating, and socket layout).
3. **Fail-closed provisioning**: verifies ``FM?``, ``BT?``, and ``CCEl?`` and
   writes EEPROM settings *only* if they differ from the target ``FM:6``
   configuration (zero EEPROM writes on subsequent restarts). Enforces
   ``RFIDEOK``, ``RFIDUMOK``, ``OCPPCTO:<ms>``, and connector enable states
   (``T2COK`` / ``2PCOK`` / ``2PCNOK``).
4. **Hot-boot state resynchronization**: queries ``E?``, ``State?``, ``PP?``,
   ``CP?``, and ``DOM?`` to detect any vehicle or domestic plug already
   connected at boot. Whenever ``EvseManager`` enables a connector
   (``enable(true)``), the driver replays the cached BSP event and PP ampacity
   so pre-enable events are never lost.

Provided & Required Interfaces
==============================

Provided
--------

- ``board_support`` (``evse_board_support``): main Type 2S IEC 61851-1 Control
  Pilot interface, PWM/current modulation (strict two-digit ``CC:%02d``),
  contactor state (``PowerOn`` / ``PowerOff``), and hardware/RCD fault mapping
  (including 6 mA DC ``ac_rcd/DC``).
- ``powermeter`` (``powermeter``): Type 2S metering. Prioritizes external RS485
  MID meter telemetry (``Ener:``, ``Volt:``, ``Freq:``, ``MP:``) when available,
  with automatic fallback to monotonic trapezoidal energy integration based on
  onboard current measurements (``CCI:``) and ``nominal_voltage_V``.
- ``connector_lock`` (``connector_lock``): motorized Type 2S lock control.
  Distinguishes between session pause (``cp_state_X1`` -> ``CAUNOK`` only,
  cable remains locked), transaction stop (``CAUNOK`` + ``RFIDA:3``), and
  forced unlock (``Unlock``).
- ``dom_board_support`` (``evse_board_support``, optional): auxiliary 2P+T
  domestic socket supervision when ``dom_socket_mode`` is set to ``evse``
  (including hardware T2S preemption handling).
- ``dom_powermeter`` (``powermeter``, optional): metering for the auxiliary
  2P+T socket.
- ``grid_powermeter`` (``powermeter``, optional): building/head RS485 DLM
  current telemetry (``DLMCI:``) when ``ModbusEMA:1`` and ``ModbusDLMA:1`` are
  active.

Required
--------

- ``auth`` (``auth``, optional ``0..1``): subscribes to
  ``token_validation_status`` to drive the ATmega front-panel RFID LED
  animations (``RFIDIdLP:``, ``RFIDA:5/1/0/3``, ``RFIDId:``) and arm the T2S
  lock on authorization. When no physical RFID reader is attached, remote start
  sessions synthesize a ``REMOTE`` authorization sequence automatically.

Configuration
=============

- ``serial_port`` *(string, default ``/dev/ttyUSB0``)*: serial device path,
  ``auto`` to scan ``/dev/ttyUSB*``, or ``auto:<dir>`` for custom directories.
- ``target_side`` *(enum: ``auto``, ``right``, ``left``, default ``auto``)*:
  board side filter for dual-point stations.
- ``baud_rate`` *(integer, default ``115200``)*: UART baud rate.
- ``min_current_A`` *(integer, default ``8``)*: minimum safe charging current
  in Amperes (enforces ``>= 8 A`` in single-phase and ``>= 13 A`` in
  three-phase).
- ``nominal_voltage_V`` *(number, default ``230.0``)*: fallback phase-to-neutral
  RMS voltage when no MID RS485 meter is present.
- ``three_phase`` *(boolean, default ``false``)*: fallback phase configuration
  (automatically overridden when ``Reference?`` identifies the hardware model).
- ``dom_socket_mode`` *(enum: ``disabled``, ``evse``, ``unmanaged``, default
  ``disabled``)*: operating mode of the auxiliary 2P+T socket.
- ``enable_rfid_led_feedback`` *(boolean, default ``true``)*: forward ``auth``
  validation states to the front-panel LEDs.
- ``ocpp_connection_timeout_s`` *(integer, default ``30``)*: badge-to-plug
  timeout configured via ``OCPPCTO:<ms>``.
- ``disable_bluetooth`` *(boolean, default ``true``)*: disable Bluetooth
  pairing via ``BTNOK`` on startup.
- ``enable_front_button_ocpp`` *(boolean, default ``false``)*: opt-in ATmega
  front-panel button notifications in ``FM:6`` (``OCPPPACOK``). When enabled,
  ``OCPPPAC:0`` during an active session requests an EVerest local stop while
  ``OCPPPAC:1`` in idle/Preparing is logged only to preserve fail-closed mode.
- ``modbus_meter_mode`` *(enum: ``auto``, ``disabled``, ``mid_meter``,
  ``dlm_meter``, default ``auto``)*: external RS485 MID/DLM meter mode.
- ``modbus_baud_rate`` *(enum: ``auto``, ``1200``..``115200``, default
  ``auto``)*: optional RS485 baud rate provisioned via ``ModbusB:`` only when
  explicitly configured and different from EEPROM.
- ``modbus_parity`` *(enum: ``auto``, ``none``, ``even``, ``odd``, default
  ``auto``)*: optional RS485 parity provisioned via ``ModbusP:`` only when
  explicitly configured and different from EEPROM.
- ``smart_charging_ramp_step_ms`` *(integer, ``0``..``5000``, default
  ``1500``)*: minimum interval between intermediate Smart Charging step-down
  ``CC:`` commands during active charging (``0`` disables ramping). Keeps each
  step within the ATmega 1.2x overcurrent margin while slow EV onboard chargers
  ramp down. For particularly slow onboard chargers (response time constant
  ``>= 3 s``), increase this interval to ``2500``--``3500`` ms.
- ``state_r_auto_reset_delay_s`` *(integer, ``0``..``300``, default ``10``)*:
  delay before issuing a ``Reset`` when latched in a non-auto-clearing
  recoverable ``State:R`` fault in ``FM:6`` (e.g. ``E:0010``/``E:0011``/
  ``E:0008``/``E:0002``; ``0`` disables auto-reset). Auto-clearing faults
  (``E:0001``/``E:0009``) and critical ``State:S`` faults are never auto-reset.
