# OCPP 2.0.1 / 2.1 & TLS (`EvseSecurity`) Deployment Guide

<!-- SPDX-License-Identifier: Apache-2.0 -->

`greenup-everest` uses EVerest's combined **`OCPPmulti`** module, which supports **OCPP 1.6J**, **OCPP 2.0.1**, and **OCPP 2.1** using the exact same `GreenupPremiumBSP` and `GreenupRfidReader` drivers.

---

## 1. Ready-to-Use OCPP 2.0.1 Configuration

For single-point stations (`0 580 01`, `0 580 02`, etc.), start from [`config/config-greenup-pro-single-ocpp201.yaml`](../config/config-greenup-pro-single-ocpp201.yaml) together with the Green'up Device Model overrides in [`config/ocpp-201/custom/`](../config/ocpp-201/custom/):

| File | Key settings to customize |
| :--- | :--- |
| `NetworkConfiguration_1.json` | `OcppCsmsUrl` (e.g. `ws://<CSMS_IP>:9000` or `wss://<CSMS_HOST>:443` — **without** trailing `/<Identity>`), `SecurityProfile` (`1`, `2`, or `3`), `OcppInterface` (`Any`), `OcppVersion` (`OCPP201`) |
| `SecurityCtrlr.json` | `SecurityCtrlrIdentity` (your station ID, e.g. `GREENUP_058001`), `BasicAuthPassword` (16–40 characters), `OrganizationName`, `SecurityProfile` (must match or be `<=` the slot's profile) |
| `ChargingStation.json` | `ChargingStationSupplyPhases` (`1` for single-phase `0 580 01`, change to `3` for three-phase `0 580 02` / `0 590 02`), `ChargingStationVendorName`, `ChargingStationModel` |
| `InternalCtrlr.json` | `ChargePointVendor`, `ChargePointModel`, `ChargeBoxSerialNumber`, `FirmwareVersion`, `SupportedOcppVersions` (`ocpp2.0.1,ocpp2.1` — remove `ocpp2.1` if your CSMS strictly requires `ocpp2.0.1` only) |

> [!TIP]
> **Single-phase Smart Charging (`SupplyPhases = 1`):** Under OCPP 2.0.1 (K01.FR.49), a `ChargingSchedulePeriod` that omits `numberPhases` defaults to `3` phases, which `libocpp` filters out against `ChargingStationSupplyPhases = 1`. Ensure your CSMS sets `numberPhases: 1` for single-phase chargers (or, if a legacy CSMS always omits `numberPhases`, verify its behavior against your station profile).

> [!IMPORTANT]
> **SQLite Device Model Persistence:** On first startup, `OCPPmulti` seeds `DeviceModelDatabasePath` (e.g. `/tmp/ocpp201_device_model.db` in the example config; change to a persistent directory writable by the service user, such as `/var/lib/everest/ocpp201_device_model.db`, in production) from `DeviceModelConfigPath`. Always set `EverestDeviceModelDatabasePath` explicitly as well (e.g. `/var/lib/everest/ocpp201_everest_device_model.db`) so it does not write into `share/everest/modules/OCPP201/`. If you edit `OcppCsmsUrl`, `Identity`, or `SecurityProfile` after the database already exists, delete the SQLite DB file while `manager` is stopped so initial values are re-seeded cleanly (or update them via the CSMS).

### Switching `metal-1pt` or `dual` Configurations to OCPP 2.0.1

You can switch [`config/config-greenup-pro-metal-1pt.yaml`](../config/config-greenup-pro-metal-1pt.yaml) or [`config/config-greenup-pro-dual.yaml`](../config/config-greenup-pro-dual.yaml) to OCPP 2.0.1 by replacing the `ocpp:` block's `config_module` with:

```yaml
  ocpp:
    module: OCPPmulti
    config_module:
      Mode: Only2
      DeviceModelConfigPath: ../../../../etc/everest/ocpp-201
      DeviceModelDatabasePath: /var/lib/everest/ocpp201_device_model.db
      EverestDeviceModelDatabasePath: /var/lib/everest/ocpp201_everest_device_model.db
      CoreDatabasePath: /var/lib/everest/ocpp201
```

In EVerest, each `EvseManager` instance maps to its own OCPP 2.0.1 EVSE (`evse_id: "1"`, `"2"`, `"3"`, `"4"`), each exposing connector `1` to the CSMS automatically.

---

## 2. Launching OCPP 2.0.1 on the 059056 Kit

In prebuilt release archives (or after staging `etc/everest/ocpp-201/`), the `standardized/` symlink already points to `share/everest/modules/OCPP201/component_config/standardized`:

```bash
/opt/everest/bin/manager \
  --prefix /opt/everest \
  --config /opt/everest/etc/everest/config-greenup-pro-single-ocpp201.yaml
```

For local testing against the built-in test bench:

```bash
python3 tools/ocpp_bench.py --protocol ocpp2.0.1 --port 9000
```

---

## 3. Enabling TLS (`SecurityProfile` 2 or 3) with `EvseSecurity`

For production networks, avoid cleartext `ws://` (`SecurityProfile: 0` or `1`) and enable TLS (`wss://`):

- **`SecurityProfile: 2`**: TLS server certificate verification + HTTP Basic Auth (`Identity` + `BasicAuthPassword`).
- **`SecurityProfile: 3`**: Mutual TLS (mTLS — server certificate + charging station client certificate).

### Steps (OCPP 2.0.1)

1. **Install CA and (for Profile 3) client certificates** under `/opt/everest/etc/everest/certs/` (default `EvseSecurity` paths):
   - CSMS root CA bundle: `ca/csms/CSMS_ROOT_CA.pem`
   - Client cert & key (Profile 3): `client/csms/CSMS_LEAF.pem` and `client/csms/CSMS_LEAF.key` (set `chmod 600` on private keys).
   - You can customize certificate paths under `evse_security.config_module` (`csms_ca_bundle`, `csms_leaf_cert_directory`, `csms_leaf_key_directory`, `private_key_password`) in your YAML configuration.
2. **Update `NetworkConfiguration_1.json`**:
   - Set `OcppCsmsUrl` to `wss://<CSMS_HOST>:<PORT>` (without `/<Identity>`).
   - Set `SecurityProfile` to `2` or `3`.
3. **Update `SecurityCtrlr.json`**:
   - Set `SecurityProfile` to `2` or `3` (matching the slot).
   - Set a strong 16–40 character `BasicAuthPassword` (for Profile 2) and restrict file permissions (`chmod 600`).
4. **Reset the Device Model DB** (if previously initialized with Profile 1) and restart `manager`.

### Steps (OCPP 1.6J)

In `ocpp-16-config.json`:
- Set `"CentralSystemURI"` to `"wss://<CSMS_HOST>:<PORT>/<ChargePointId>"`.
- Set `"Security": { "SecurityProfile": 2, "AuthorizationKey": "<16..40-char-secret>" }` (or `3` for mTLS with `EvseSecurity` certificates).

---

## 4. Hardware Scope Reminder

OCPP 2.0.1 / 2.1 on Legrand Green'up Premium supports **Core provisioning, RFID authorization (`ISO14443`), remote start/stop, Smart Charging limits & pause/resume, `UnlockConnector`, `ChangeAvailability`, and MID/fallback metering**. Features requiring dedicated PLC or signed-meter hardware — **ISO 15118 Plug & Charge, V2G/V2H, and Eichrecht/OCMF signed metering** — are not supported by Legrand Green'up Premium hardware.
