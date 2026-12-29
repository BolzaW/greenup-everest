# Security Policy

<!-- SPDX-License-Identifier: Apache-2.0 -->

## Electrical Safety Reminder

`greenup-everest` controls high-power AC EV charging equipment (230 V / 400 V, up to 32 A). The ATmega2560 power board enforces hardware-level electrical safety protections (RCD/RDC-DD 6 mA DC, welded contactor detection, overcurrent cutoff, and mains loss detection). **Never bypass hardware safety protections**, and always disconnect upstream mains power before opening the charging station enclosure.

## Reporting a Vulnerability

If you discover a security vulnerability in `greenup-everest` (for example, unauthorized charging bypass, unsafe command injection over serial/OCPP, or credential leakage):

- **Do not** disclose sensitive exploit details in a public GitHub issue before a fix is available.
- Use GitHub **Private Vulnerability Reporting** (under the repository's **Security → Advisories** tab) if enabled, or contact the maintainer privately via GitHub to coordinate disclosure.

Please include:
- A clear description of the issue and affected component (`GreenupPremiumBSP`, `GreenupRfidReader`, configuration templates, or release bundle).
- Steps to reproduce (using `greenup-fm6-sim` if possible).
- Potential impact and any suggested mitigation.

## Deployment Security Best Practices

- Use **OCPP TLS** (`SecurityProfile` 2 or 3 via `EvseSecurity`) rather than cleartext `ws://` (`SecurityProfile: 0`) on untrusted networks.
- Keep `disable_bluetooth: true` enabled on public or shared stations.
- Restrict permissions on OCPP configuration files containing `AuthorizationKey` or `BasicAuthPassword` (e.g., `chmod 600`).
