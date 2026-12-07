# Guide de déploiement Raspberry Pi & Validation HIL — `greenup-everest`

<!-- SPDX-License-Identifier: Apache-2.0 -->

Ce guide décrit le déploiement des modules EVerest **`GreenupPremiumBSP`** et **`GreenupRfidReader`** sur un Raspberry Pi (OS 64-bit / Linux) raccordé à une borne **Legrand Green'up Premium** sous **firmware constructeur officiel `V01.X.X`** (validé sur `V01.19.02`), ainsi que le protocole progressif de validation sur borne réelle (**HIL — Hardware-in-the-Loop**).

---

## 1. Prérequis matériels & système (Raspberry Pi OS 64-bit / Ubuntu)

### 1.1 Dépendances système

```bash
sudo apt update
sudo apt install -y \
  build-essential cmake ninja-build pkg-config git \
  libboost-all-dev libgpiod-dev gpiod mosquitto
```

### 1.2 Permissions série & GPIO

Ajouter l'utilisateur exécutant EVerest aux groupes `dialout` (accès `/dev/ttyUSB*`, `/dev/ttyACM*`) et `gpio` (accès `/dev/gpiochip0` pour Wiegand-34) :

```bash
sudo usermod -aG dialout,gpio "$USER"
```

*(Se reconnecter pour que l'appartenance aux groupes prenne effet.)*

### 1.3 Raccordement matériel

- **Carte de puissance ATmega2560** : liaison USB série native (`115200 bauds, 8N1`) → `/dev/ttyUSB0` (et `/dev/ttyUSB1` sur borne double Métal Pro).
  - En borne double (`config-greenup-pro-dual.yaml`), laisser `serial_port: auto` : le driver apparie automatiquement `Side:49` (`target_side: right`) et `Side:48` (`target_side: left`), indépendamment de l'ordre d'énumération Linux.
- **Lecteur RFID (optionnel)** :
  - **KitCom V02 / DIY USB CDC** : `/dev/ttyACM0` (`9600 8N1`, ligne ASCII hex `\r\n`).
  - **KitCom V01 / DIY Wiegand-34** : `DATA0` → `BCM GPIO 17`, `DATA1` → `BCM GPIO 18`, `GND` → `GND` (**avec adaptation de niveau 5 V → 3,3 V obligatoire** sur `DATA0`/`DATA1`, par ex. résistance 330 Ω + diode Zener 3,3 V ou level-shifter).
  - **Sans lecteur physique** (ex. `0 580 01` pilotée par EVCC / CSMS OCPP) : laisser `reader_type: auto` (ou `disabled`) ; le module démarre proprement sans aucune erreur.

---

## 2. Compilation & installation hors-arbre (`everest-core`)

En supposant `everest-core` (`≥ 2026.10.0`) compilé dans `$EVEREST_DIST` (par ex. `~/checkout/everest-workspace/everest-core/build/dist`) :

```bash
cmake -S . -B build -G Ninja \
  -DEVEREST_CORE_DIST_DIR="$EVEREST_DIST" \
  -DEV_CLI="$EVEREST_DIST/../venv/bin/ev-cli"

cmake --build build
ctest --test-dir build --output-on-failure
```

Les binaires générés sont :
- `build/modules/GreenupPremiumBSP/GreenupPremiumBSP`
- `build/modules/GreenupRfidReader/GreenupRfidReader`

---

## 3. Choix de la configuration EVerest (`config/`)

| Profil matériel | Fichier de configuration | Connecteurs OCPP |
| :--- | :--- | :--- |
| Borne simple Type 2S (ex. `0 580 01`, `0 590 01`) | [`config/config-greenup-pro-single.yaml`](../config/config-greenup-pro-single.yaml) | 1 (`T2S`) |
| Borne Métal Pro 1 point (`T2S` + prise `2P+T` supervisée) | [`config/config-greenup-pro-metal-1pt.yaml`](../config/config-greenup-pro-metal-1pt.yaml) | 2 (`1=T2S`, `2=2P+T`) |
| Borne Métal Pro 2 points (`Side:49/48` + DLM `grid_powermeter`) | [`config/config-greenup-pro-dual.yaml`](../config/config-greenup-pro-dual.yaml) | 4 (`1/2=Droite`, `3/4=Gauche`) |

Adapter `ocpp.config_module.ChargePointConfigPath` pour pointer vers votre fichier `ocpp-config.json` (URL WebSocket du CSMS OCPP 1.6J / EVCC, `ChargePointId`, etc.).

---

## 4. Campagne progressive de validation sur borne réelle (HIL)

Exécuter les 3 phases dans l'ordre, en observant les logs EVerest (`INFO` pour les transitions, `DEBUG` pour la télémétrie 1 Hz).

### Phase 1 — Handshake `FM:6` & télémétrie seule (sans véhicule)

1. Démarrer EVerest avec la configuration choisie (aucun véhicule branché).
2. Vérifier dans les logs `INFO` :
   - Ouverture de `/dev/ttyUSB0` et réponse à `RaspberryPiModeOK`.
   - Lecture `SoftwareVersion:V01.XX.XX`, `Reference:`, `SerialNumber:`, `Side:48|49`, `CCS:16..32`.
   - Passage / maintien en `FM:6`, `BTNOK`, `RFIDE:1`, `RFIDUM:1`, `T2C:1`, `2PC:0|1`.
   - Aucune écriture EEPROM au second redémarrage si la borne est déjà en `FM:6` et `CCEl:32`.
   - Si compteur MID RS485 raccordé (`ModbusEMA:1`) : vérifier les valeurs `Volt:`, `Freq:`, `Ener:` publiées sur `powermeter` (et `DLMCI:` sur `grid_powermeter` si `ModbusDLMA:1`).
   - Vérifier que les trames 1 Hz (`CCI:`, `Ener:`, `Volt:`, `MP:`) et `ping`/`pong` n'apparaissent **pas** au niveau `INFO`.

### Phase 2 — Cinématique RFID & anti-séquestration du câble (sans contacteur)

1. **Branchement sans badge** : brancher un câble Type 2 / véhicule.
   - Vérifier `OCPPStatus:Preparing-T2S` → statut OCPP `Preparing` (jamais `SuspendedEVSE`).
   - Vérifier que **le câble reste déverrouillé** (retrait libre possible si badge refusé).
2. **Badge refusé** : présenter un badge inconnu du CSMS.
   - Vérifier l'animation **4 flashs rouges** (`RFIDA:0`), câble toujours déverrouillé.
3. **Badge accepté** : présenter un badge autorisé (ou déclencher `RemoteStartTransaction` sans lecteur physique).
   - Vérifier les **2 flashs verts** (`RFIDA:1` + `RFIDId:`), verrouillage mécanique du socle T2S et passage en `State:B`.
4. **Reprise à chaud** : redémarrer EVerest alors que le véhicule est déjà branché en `State:A`.
   - Vérifier que `CP?`/`PP?` détectent immédiatement le véhicule et republient `Preparing`.

### Phase 3 — Charge réelle, Smart Charging OCPP, `State:I` & résilience

1. **Charge nominale** : laisser le véhicule fermer `S2` (`CP = 6 V`) → autotest 6 mA DC OK → fermeture contacteur (`State:E`, `PowerOn`).
   - Vérifier la progression monotone des `MeterValues` (`Wh` MID ou `CCI: × V_nom`) côté CSMS.
2. **Modulation Smart Charging (`SetChargingProfile`)** :
   - Appliquer `16 A` → `10 A` → `8 A` (vérifier `CC:08` strict en monophasé ; `13 A` plancher en triphasé).
   - Appliquer une pause `0 A` (`CAUNOK` seul) : vérifier le passage `State:W` → `State:B` avec **câble maintenu verrouillé**, puis la reprise propre à `12 A`.
3. **Arrêt depuis `State:I` (`SuspendedEV`)** :
   - Mettre la charge en pause côté véhicule (`State:I`), puis envoyer `RemoteStopTransaction` (ou re-badger).
   - Vérifier `CAUNOK` + `RFIDA:3` → déverrouillage et retour propre en `State:A` + `Available`, puis redémarrage d'une nouvelle session sans débrancher le câble.
4. **Déverrouillage forcé (`UnlockConnector`)** :
   - Tester `UnlockConnector` depuis le CSMS : vérifier le déverrouillage (`Unlock` / `RFIDA:3`) et le retour stable en `State:A` sans redémarrage spontané.
5. **Résilience** :
   - Débrancher / rebrancher l'adaptateur USB série : vérifier la levée de `CommunicationFault`, la reconnexion automatique et l'effacement propre du défaut.
