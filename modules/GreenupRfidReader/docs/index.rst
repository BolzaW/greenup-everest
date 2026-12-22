.. _everest_modules_handwritten_GreenupRfidReader:

.. *****************
.. GreenupRfidReader
.. *****************

The ``GreenupRfidReader`` module is a native EVerest ``auth_token_provider``
driver for the physical RFID badge readers shipped with **Legrand Green'up
Premium** communication kits.

Supported Hardware Backends
===========================

1. **V02 USB CDC Reader (``usb_acm``)**:
   Connects over a USB ACM serial interface (default ``/dev/ttyACM0``,
   ``9600 8N1``) and reads ASCII hexadecimal badge UIDs.
2. **V01 Wiegand-34 GPIO Reader (``wiegand_gpio``)**:
   Reads 34-bit Wiegand frames directly from two Raspberry Pi GPIO lines via
   Linux ``libgpiod`` (supports both ``libgpiod`` v1 and v2 APIs; default
   ``gpiochip0``, BCM ``GPIO 17`` for ``DATA0`` and ``GPIO 18`` for ``DATA1``).
   Strips leading/trailing parity bits and optionally reverses the 4-byte
   little-endian UID (``wiegand_reverse_uid_bytes: true``) to match the
   standard Legrand OCPP ``idTag`` format.
3. **Auto-Detection (``auto``, default)**:
   Probes ``serial_port`` first (V02 USB), then ``gpio_chip`` (V01 Wiegand-34).
   If neither hardware interface is present (for example on single-point
   stations without a physical RFID reader), the module stays cleanly idle
   without raising errors.

Provided Interfaces
===================

- ``token_provider`` (``auth_token_provider``): publishes validated badge reads
  as ``ProvidedIdToken`` messages (``IdTokenType::ISO14443``,
  ``AuthorizationType::RFID``) with configurable per-UID debouncing.

Configuration
=============

- ``reader_type`` *(enum: ``auto``, ``usb_acm``, ``wiegand_gpio``,
  ``disabled``, default ``auto``)*: selects or auto-detects the physical reader
  backend.
- ``serial_port`` *(string, default ``/dev/ttyACM0``)*: USB CDC device path for
  the V02 reader.
- ``baud_rate`` *(integer, default ``9600``)*: serial baud rate for the V02
  reader.
- ``gpio_chip`` *(string, default ``gpiochip0``)*: ``libgpiod`` character
  device for the V01 Wiegand-34 reader.
- ``wiegand_d0_gpio`` *(integer, default ``17``)*: BCM GPIO line number for
  Wiegand ``DATA0``.
- ``wiegand_d1_gpio`` *(integer, default ``18``)*: BCM GPIO line number for
  Wiegand ``DATA1``.
- ``wiegand_reverse_uid_bytes`` *(boolean, default ``true``)*: reverse the
  4-byte Wiegand-34 UID to match the legacy Legrand ``idTag`` byte order.
- ``debounce_ms`` *(integer, default ``2000``)*: minimum interval in
  milliseconds before re-publishing the same badge UID.
