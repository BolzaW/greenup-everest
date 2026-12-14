# Plan de test HIL — Borne `0 580 01` (Raspberry Pi 64-bit Lite + PC Windows)

<!-- SPDX-License-Identifier: Apache-2.0 -->

Ce document décrit le protocole complet de compilation ARM64, de déploiement sur **Raspberry Pi OS 64-bit Lite** (`aarch64`) et de validation **Hardware-in-the-Loop (HIL)** sur une borne **Legrand Green'up Premium `0 580 01`** (monophasée 32 A, socle Type 2S seul, sans prise domestique 2P+T, sans lecteur RFID physique) pilotée par un **test bench OCPP 1.6J indépendant** depuis un **PC Windows**.

---

## 1. Architecture du banc de test

```text
[Borne Legrand 0 580 01 (FW V01.X.X, FM:6)]
        │  USB Série 115200 8N1 (/dev/ttyUSB0)
        ▼
[Raspberry Pi OS 64-bit Lite (aarch64)]
  ├── mosquitto (broker MQTT local EVerest)
  └── EVerest manager + GreenupPremiumBSP + GreenupRfidReader (auto/idle)
        │  WebSocket OCPP 1.6J (ws://<IP_PC_WINDOWS>:9000/GREENUP_058001)
        ▼
[PC Windows]
  ├── Cross-compilation ARM64 (Docker buildx linux/arm64 / WSL)
  └── Test bench OCPP 1.6J interactif (commandes à la demande)
```

---

## 2. Préparation côté PC Windows (Cross-compilation ARM64)

Raspberry Pi OS 64-bit Lite est basé sur **Debian 12 (Bookworm) `aarch64`**. Pour éviter de compiler `everest-core` sur le Raspberry Pi, la méthode recommandée depuis Windows (Docker Desktop + WSL2) est un build dans un conteneur `debian:bookworm` `linux/arm64` :

### 2.1 Prérequis sur le PC Windows
- **Docker Desktop** avec support `buildx` / QEMU `linux/arm64` activé.
- **Accès SSH** vers le Raspberry Pi (`ssh pi@<IP_RPI>`).
- **Pare-feu Windows** : autoriser le port TCP `9000` en entrée sur le réseau local (pour que le Raspberry Pi puisse joindre le test bench OCPP du PC).

### 2.2 Build `linux/arm64` (`everest-core` + `greenup-everest`)
1. Lancer un conteneur Debian Bookworm ARM64 avec les dépôts montés :
   ```powershell
   docker run --rm -it --platform linux/arm64 `
     -v C:\Users\rapha\Desktop\Maj borne legrand\retro_ingenierie\legrand:/work `
     debian:bookworm bash
   ```
2. Dans le conteneur, installer les dépendances de build EVerest et compiler `everest-core` puis `greenup-everest` :
   ```bash
   apt-get update && apt-get install -y \
     build-essential cmake ninja-build pkg-config git python3-venv \
     libboost-all-dev libgpiod-dev libssl-dev libsqlite3-dev \
     libcurl4-openssl-dev mosquitto

   # 1) Build everest-core (si non déjà compilé en arm64)
   cmake -S /work/everest-core -B /work/everest-core/build-arm64 -G Ninja \
     -DCMAKE_BUILD_TYPE=Release \
     -DCMAKE_INSTALL_PREFIX=/work/everest-core/build-arm64/dist
   cmake --build /work/everest-core/build-arm64 -j$(nproc)
   cmake --install /work/everest-core/build-arm64

   # 2) Build & install greenup-everest dans le même dist/
   cmake -S /work/greenup-everest -B /work/greenup-everest/build-arm64 -G Ninja \
     -DEVEREST_CORE_DIST_DIR=/work/everest-core/build-arm64/dist \
     -DEV_CLI=/work/everest-core/build-arm64/venv/bin/ev-cli
   cmake --build /work/greenup-everest/build-arm64 -j$(nproc)
   ctest --test-dir /work/greenup-everest/build-arm64 --output-on-failure
   cmake --install /work/greenup-everest/build-arm64 \
     --prefix /work/everest-core/build-arm64/dist
   ```
3. Transférer le dossier `dist/` et les configurations sur le Raspberry Pi :
   ```bash
   rsync -avz --delete /work/everest-core/build-arm64/dist/ pi@<IP_RPI>:/opt/everest/
   scp /work/greenup-everest/config/config-greenup-pro-single.yaml pi@<IP_RPI>:/opt/everest/etc/everest/
   ```

---

## 3. Préparation côté Raspberry Pi 64-bit Lite

1. Installer uniquement les paquets runtime nécessaires :
   ```bash
   sudo apt update && sudo apt install -y \
     mosquitto libboost-filesystem1.74.0 libboost-log1.74.0 \
     libboost-program-options1.74.0 libboost-thread1.74.0 \
     libgpiod2 libssl3 libsqlite3-0 libcurl4
   sudo systemctl enable --now mosquitto
   sudo usermod -aG dialout "$USER"
   ```
   *(Se reconnecter pour appliquer le groupe `dialout`.)*

2. Créer `/opt/everest/etc/everest/ocpp-config.json` en pointant vers le PC Windows :
   ```json
   {
     "Internal": {
       "ChargePointId": "GREENUP_058001",
       "CentralSystemURI": "ws://<IP_PC_WINDOWS>:9000/GREENUP_058001",
       "ChargeBoxSerialNumber": "GREENUP058001",
       "ChargePointModel": "Greenup Premium 058001",
       "ChargePointVendor": "Legrand",
       "SupportedMeasurands": "Energy.Active.Import.Register,Current.Import,Power.Active.Import,Voltage"
     },
     "Core": {
       "NumberOfConnectors": 1,
       "HeartbeatInterval": 30,
       "MeterValueSampleInterval": 10,
       "LocalAuthorizeOffline": false,
       "AllowOfflineTxForUnknownId": false
     }
   }
   ```
   *(Adapter `ChargePointConfigPath` dans `config-greenup-pro-single.yaml` vers `/opt/everest/etc/everest/ocpp-config.json`.)*

3. Vérifier la détection du câble USB de la borne :
   ```bash
   ls -l /dev/ttyUSB*
   ```

4. Démarrer EVerest :
   ```bash
   /opt/everest/bin/manager \
     --prefix /opt/everest \
     --config /opt/everest/etc/everest/config-greenup-pro-single.yaml
   ```

---

## 4. Test bench OCPP 1.6J indépendant (PC Windows)

Le dépôt fournit [tools/ocpp_bench.py](../tools/ocpp_bench.py), un serveur CSMS OCPP 1.6J interactif écrit en **Python stdlib pure** (aucun paquet `pip` requis sous Windows ou Linux) journalisant toutes les trames entrantes/sortantes et permettant d'envoyer des commandes à la demande :

```powershell
python tools\ocpp_bench.py --host 0.0.0.0 --port 9000
```

| Commande test bench | Action OCPP 1.6J envoyée | Usage dans le plan de test |
| :--- | :--- | :--- |
| `remote_start <idTag> 1` | `RemoteStartTransaction(connectorId=1, idTag=...)` | Démarrer une charge sans lecteur RFID |
| `remote_stop <txId>` | `RemoteStopTransaction(transactionId=...)` | Arrêter une charge en cours ou depuis `SuspendedEV` |
| `limit <A> 1` | `SetChargingProfile` (`TxProfile`, `limit=<A>`) | Tester la modulation `CC:%02d` et la pause `0 A` |
| `unlock 1` | `UnlockConnector(connectorId=1)` | Tester le déverrouillage forcé |
| `availability <Operative\|Inoperative> 1` | `ChangeAvailability(connectorId=1, type=...)` | Tester `T2COK` / `T2CNOK` |
| `trigger <StatusNotification\|MeterValues> 1` | `TriggerMessage` | Vérifier la télémétrie et l'état à la demande |
| `reset <Soft\|Hard>` | `Reset` | Tester le redémarrage et la reconnexion |

---

## 5. Matrice de tests HIL (`0 580 01`)

### Phase A — Handshake `FM:6`, zéro écriture EEPROM & état au repos

| ID | Précondition | Action | Résultat attendu (Borne / Logs / CSMS) | Statut |
| :---: | :--- | :--- | :--- | :---: |
| **A1** | Borne `0 580 01` alimentée, aucun câble branché | Démarrer `manager` sur le Pi | Ouverture `/dev/ttyUSB0`, `Reference:058001`, `three_phase=false`, `FM:6`, `RFIDE:1`, `RFIDUM:1`, `T2C:1`, `2PC:0`. `GreenupRfidReader` reste silencieux sans `/dev/ttyACM0`. CSMS reçoit `BootNotification` + `StatusNotification(connectorId=1, Available)`. | [ ] |
| **A2** | Borne déjà initialisée en **A1** | Redémarrer `manager` (`Ctrl+C` puis relance) | Aucune écriture EEPROM envoyée (`FM:6`, `CCEl:32`, `BTNOK` non réémis). Les trames 1 Hz (`CCI:`, `ping`/`pong`) n'apparaissent **pas** au niveau `INFO`. | [ ] |

### Phase B — Branchement câble, anti-séquestration & reprise à chaud

| ID | Précondition | Action | Résultat attendu (Borne / Logs / CSMS) | Statut |
| :---: | :--- | :--- | :--- | :---: |
| **B1** | Borne en `Available` | Brancher le câble T2S / véhicule sans autorisation | ATmega reste en `State:A`, **câble déverrouillé** (retrait libre possible), émet `OCPPStatus:Preparing-T2S`. CSMS reçoit `StatusNotification(Preparing)` — **jamais** `SuspendedEVSE`. | [ ] |
| **B2** | Câble branché (**B1**) | Débrancher le câble avant autorisation | ATmega émet `OCPPStatus:Available`. CSMS repasse à `StatusNotification(Available)`. | [ ] |
| **B3** | Câble déjà branché (`State:A`) | Redémarrer `manager` sur le Pi (reprise à chaud) | Au handshake (`State?`, `CP?`, `PP?`), détection immédiate du véhicule sans `OCPPPS?`, publication de `StatusNotification(Preparing)` sur le CSMS. | [ ] |

### Phase C — Charge nominale via `RemoteStartTransaction`

| ID | Précondition | Action | Résultat attendu (Borne / Logs / CSMS) | Statut |
| :---: | :--- | :--- | :--- | :---: |
| **C1** | Véhicule branché en `Preparing` (**B1**) | Depuis le test bench : `remote_start TEST_TAG 1` | Driver envoie `RFIDIdLP:REMOTE` → `RFIDA:1` → `RFIDId:REMOTE`. Prise T2S se verrouille, `State:B` → `CC:32` + `CAUOK` → `State:C` → autotest 6 mA DC OK → `State:E` (`PowerOn`). CSMS reçoit `StartTransaction` puis `StatusNotification(Charging)`. | [ ] |
| **C2** | Charge en cours (`State:E`) | Laisser charger 30–60 s | Les `MeterValues` reçues sur le CSMS progressent de façon monotone (index `Wh`, courant `CCI:` / `Ener:`, tension ~230 V). | [ ] |

### Phase D — Smart Charging OCPP (`SetChargingProfile`)

| ID | Précondition | Action | Résultat attendu (Borne / Logs / CSMS) | Statut |
| :---: | :--- | :--- | :--- | :---: |
| **D1** | Charge en cours à `32 A` | Envoyer `limit 16 1`, puis `limit 8 1` (et tester `limit 6 1`) | Driver envoie `CC:16` puis **`CC:08`** (strictement sur 2 chiffres). Une consigne `< 8 A` (ou `< 7 A` selon config) est bornée au plancher de sécurité (`CC:08`) ou mise en pause proprement. | [ ] |
| **D2** | Charge en cours | Envoyer `limit 0 1` (pause DLM / Smart Charging) | Driver envoie `CAUNOK` seul (sans `RFIDA:3`). ATmega passe `State:W` → `State:B`, ouvre le contacteur, **maintient le câble verrouillé**. CSMS passe en `SuspendedEVSE`. | [ ] |
| **D3** | Borne en pause `0 A` (**D2**) | Envoyer `limit 12 1` | Driver envoie `CC:12` + `CAUOK`. La charge reprend (`State:E`), CSMS repasse en `Charging`. | [ ] |

### Phase E — Pause véhicule (`State:I` `SuspendedEV`) & arrêt / relance

| ID | Précondition | Action | Résultat attendu (Borne / Logs / CSMS) | Statut |
| :---: | :--- | :--- | :--- | :---: |
| **E1** | Charge en cours (`State:E`) | Mettre la charge en pause côté véhicule (ou ouvrir S2) | ATmega passe en `State:I`. Driver émet `PowerOff` + `BspEvent::B`. CSMS reçoit `StatusNotification(SuspendedEV)`. | [ ] |
| **E2** | Borne en `State:I` (`SuspendedEV`) | Envoyer `remote_stop <txId>` depuis le test bench | Driver envoie `CAUNOK` + `RFIDA:3` (`t2s_unlock` déclenché grâce à `unlock_when_deauthorized: true`). ATmega exécute la clôture, déverrouille le câble, revient en `State:A` + `OCPPStatus:Available`. CSMS reçoit `StopTransaction` + `Finishing` (ou `Available` après retrait). | [ ] |
| **E3** | Câble débranché puis rebranché après **E2** | Débrancher le câble (`Available`) puis rebrancher (`Preparing`) et lancer `remote_start TEST_TAG 1` | Une nouvelle transaction démarre proprement (`State:B` → `State:E`). | [ ] |

### Phase F — `UnlockConnector`, `ChangeAvailability` & Résilience

| ID | Précondition | Action | Résultat attendu (Borne / Logs / CSMS) | Statut |
| :---: | :--- | :--- | :--- | :---: |
| **F1** | Véhicule en charge (`State:E`) | Envoyer `unlock 1` depuis le test bench | Driver envoie `Unlock`. ATmega ouvre le contacteur (`State:W`), déverrouille, émet `Unlock` + `RFIDAF:3` + `State:A` **sans** redémarrer spontanément une charge. CSMS reçoit `StopTransaction` + `UnlockConnector(Unlocked)`. | [ ] |
| **F2** | Borne au repos (`State:A`) | Envoyer `availability Inoperative 1`, puis `Operative 1` | Driver envoie `T2CNOK` puis `T2COK`. CSMS reflète `Unavailable` puis `Available`. | [ ] |
| **F3** | Borne connectée | Débrancher le câble USB `/dev/ttyUSB0` 5 s puis le rebrancher | Driver lève `CommunicationFault` (`Faulted`), puis se reconnecte automatiquement (`FM:6`, resync `State?`/`CP?`/`PP?`) et efface `CommunicationFault` sans blocage de file TX. | [ ] |
| **F4** | Session ou veille active | Couper le test bench OCPP 10 s puis le relancer | EVerest reconnecte la WebSocket OCPP proprement et resynchronise le statut du connecteur `1`. | [ ] |

---

## 6. Critères de validation avant soumission PR `everest-core`

- [ ] Tous les cas **A1 → F4** validés sur la borne `0 580 01` réelle (logs `manager` + captures OCPP archivés).
- [ ] Vérification du formatage `.clang-format` et analyse statique `clang-tidy` d'`everest-core`.
- [ ] Rédaction en anglais de `modules/GreenupPremiumBSP/docs/index.rst` et `modules/GreenupRfidReader/docs/index.rst` (*clean-room*, sans référence aux fichiers décompilés).
- [ ] Commits signés DCO (`git commit -s`) dans le fork `everest-core`.
