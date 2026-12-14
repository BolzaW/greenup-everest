# Plan de développement — `greenup-everest`

Suite de drivers natifs **EVerest** (**C++17**, licence **Apache 2.0**) pour les bornes de recharge **Legrand Green'up Premium** à destination d'exploitations **professionnelles (OCPP 1.6J / 2.0.1, RFID, comptage MID RS485, bornes simples & doubles, prise 2P+T)**.

---

## Décisions d'architecture

- **Positionnement matériel** : **100 % firmware Legrand officiel non modifié (`V01.X.X`)** — aucune dépendance ni support spécifique pour firmware custom (`V00.X.X`).
- **Mode de fonctionnement ATmega** : **`FM:6` (Supervision OCPP *fail-closed*)** :
  - `CAU = 0` par défaut au boot / après reset (aucune charge gratuite possible avant autorisation EVerest) ;
  - Bluetooth coupé (`BTNOK`) ;
  - forçage par bouton de façade désactivé ;
  - **`FM:6` + `RFIDE:1` + `RFIDUM:1` indissociables** : en `FM:6`, ne **jamais** envoyer `RFIDENOK` (même sans lecteur RFID physique) — l'ATmega utilise `g_rfid_enabled_0d91` pour l'attente `State:A` + `OCPPStatus:Preparing-T2S`, l'émission `OCPPStatus:Available` au débranchement et la clôture `charge_stop_t2s_finish()` (`RFIDA:3`) depuis `State:I`.
  - câble Type 2 non séquestré avant autorisation (`OCPPStatus:Preparing-T2S`) ;
  - reprise à chaud au boot : si `State == A` au handshake, lecture `CP?`, `PP?` et `DOM?` pour détecter un véhicule déjà branché (sans jamais s'appuyer sur `OCPPPS?`) ;
  - distinction stricte : **pause en session** (`CAUNOK` seul), **clôture de transaction** (`CAUNOK` + `RFIDA:3`), **déverrouillage forcé** (`Unlock`) ;
  - maintien propre en `State:R` sur défaut récupérable sans reboot intempestif ;
  - hygiène des logs (trames 1 Hz `CCI:`/`Ener:`/`ping` en `EVLOG_debug`, jamais en `INFO` par défaut) ;
  - pilotage en session **100 % RAM** via `CAUOK`/`CAUNOK`, `CC:%02d` et commandes RFID (`RFIDA:`, `RFIDIdLP:`, `RFIDId:`) — zéro usure EEPROM.
- **Planchers de sécurité officiels** : `8 A` par défaut en monophasé (configurable à `7 A`, conforme `MINIMAL_CURRENT_T2S_MONO = 8` du KitCom officiel), `13 A` en triphasé, `16 A` fixe sur prise 2P+T.
- **Langage & Licence** : **C++17** natif `everest-core`, licence **Apache 2.0**.
- **Architecture à 2 modules EVerest** :
  1. **`GreenupPremiumBSP`** (1 instance par carte ATmega2560, auto-découverte `Side:48`/`49`) :
     - `provides` : `board_support` (`evse_board_support`), `powermeter`, `connector_lock`, et optionnellement `dom_board_support` (`evse_board_support`), `dom_powermeter` (`powermeter`), `grid_powermeter` (`powermeter`).
     - `requires` : `auth` (`auth`, optionnel `0..1`) pour piloter les animations LEDs RFID de façade et l'armement du verrou T2S.
  2. **`GreenupRfidReader`** (1 instance par borne) :
     - `provides` : `token_provider` (`auth_token_provider`) pour les lecteurs Legrand **V02 USB (`/dev/ttyACM0`, 9600 8N1)** et **V01 Wiegand-34 (GPIO `17`/`18` via `libgpiod`)** avec encodage UID compatible Legrand.
- **Références techniques** (`..`) : `../greenup-heart`, `../src20`, `../folder_archi` et `../greenup-link`.

---

## Étapes et jalons de validation

### Étape 0 — Fondations du dépôt & Squelette EVerest *(Validée)*
- Licence `LICENSE` (Apache 2.0), `.gitignore`, CI GitHub Actions, `CMakeLists.txt`, `tests/`.
- Génération des squelettes C++17 EVerest (`GreenupPremiumBSP` et `GreenupRfidReader`) via `ev-cli` et compilation validée sous WSL.

### Étape 1 — Spécification formelle Pro (`docs/ARCHITECTURE.md`)
- Documenter l'architecture complète à 2 modules (`GreenupPremiumBSP` + `GreenupRfidReader`), le mode `FM:6` *fail-closed*, l'auto-appariement `Side?`, la sortie bootloader `0x1B`, la cinématique RFID/LEDs, la gestion T2S + 2P+T + DLM/MID RS485, la table complète des 26 états `State:A..Z` + `OCPPStatus:` et des 16 codes d'erreur `E:0000..E:0015`.
- **Critère de validation** : couverture à 100 % des états, commandes d'interfaces et erreurs EVerest vérifiée automatiquement contre les schémas YAML d'`everest-core`.

### Étape 2 — Couche transport & protocole série ATmega (`libgreenup_driver`)
- Implémenter le transport POSIX `termios` (`115200 8N1`), scan `/dev/ttyUSB*` + appariement `Side:48`/`49`, détection & sortie automatique du bootloader (`0x1B` → séquence `{27, 1, 0, 1, 14, 17, 4}` + `RaspberryPiModeOK`), handshake `FM:6` + `BTNOK` + `RFIDEOK` + `RFIDUMOK` + `OCPPCTO:`.
- Reprise à chaud au démarrage : interroger `State?`, `CP?`, `PP?`, `DOM?` pour détecter immédiatement un véhicule déjà branché en `State:A` (sans dépendre d'`OCPPPS?`).
- Parser l'intégralité des trames RX : `State:`, `E:`, `OCPPStatus:`, `RFIDAF:`, `Unlock`, `CCCa:`, `CCS:`, `CC:`, `CCI:`, `CPh:`, `Ener:`, `Volt:`, `Freq:`, `MP:`, `DLMCI:`, `SBF:`, `WT:`.
- Respecter la politique de logs (trames périodiques 1 Hz et `ping`/`pong` en `DEBUG`/`VERBOSE`, transitions et défauts en `INFO`/`WARNING`/`ERROR`).
- **Critère de validation** : tests unitaires sur PTY / mock série + dialogue validé contre `greenup-simulator` (`../greenup-link`).

### Étape 3 — Implémentation `evse_board_support`, `connector_lock` & animations RFID (`GreenupPremiumBSP`)
- Implémenter `board_support` (T2S) + `connector_lock` (`Unlock\r` en `FM:6`) + `dom_board_support` (2P+T optionnelle avec gestion de la préemption T2S).
- Distinguer **pause en session** (`cp_state_X1` → `CAUNOK` seul) et **clôture de transaction** (`CAUNOK` + `RFIDA:3`, notamment depuis `State:I`).
- Implémenter le souscripteur `auth` (`token_validation_status` → `RFIDIdLP:`, `RFIDA:0/1/3/5`, `RFIDId:`, + jeton synthétique `REMOTE` sur `RemoteStartTransaction` / FreeCharging).
- Lever/effacer tous les défauts `E:0001..0015` (y compris `ac_rcd/DC` sur `E:0015` et `CommunicationFault`).
- **Critère de validation (SIL)** : cycle complet avec `EvseManager` + `Auth` (`RemoteStart` sans lecteur RFID physique, badge accepté/refusé, arrêt/relance depuis `State:I` `SuspendedEV`, reprise à chaud VE déjà branché, `UnlockConnector`, bascule 2P+T/T2S, injection de défauts `E:xxxx`).

### Étape 4 — Comptage MID RS485 (`powermeter`) & Lecteur RFID (`GreenupRfidReader`)
- Implémenter `powermeter` (T2S), `dom_powermeter` (2P+T) et `grid_powermeter` (DLM installation) avec priorité aux trames MID RS485 (`Ener:`, `Volt:`, `Freq:`, `MP:`, `DLMCI:`) et repli sur intégration monotone `CCI: × V_nom`.
- Implémenter `GreenupRfidReader` : lecteur USB CDC `/dev/ttyACM0` (`9600 8N1`) + lecteur Wiegand-34 sur GPIO (`libgpiod`, `GPIO 17`/`18`, stripping parité + inversion *little-endian* 4 octets) publiant sur `auth_token_provider`.
- **Critère de validation** : tests unitaires de décodage MID/Wiegand (trames réelles `src20`/`wiegand.c`) et cohérence des index Wh dans `EvseManager`.

### Étape 5 — Intégration EVerest Pro complète (SIL + OCPP 1.6J / 2.0.1)
- Fournir des configurations prêtes à l'emploi dans `config/` :
  - Borne simple T2S + RFID + OCPP (`config-greenup-pro-single.yaml`) ;
  - Borne Métal Pro 1 pt (T2S + 2P+T) + RFID + OCPP (`config-greenup-pro-metal-1pt.yaml`) ;
  - Borne Métal Pro 2 pts (2×T2S + 2×2P+T, appariement `right`/`left`) + RFID partagé + `EnergyManager` DLM + OCPP (`config-greenup-pro-dual.yaml`).
- **Critère de validation (Matrice de non-régression « Zéro bug KitCom »)** :
  1. Borne mono-connecteur sans lecteur RFID (`0 580 01` + EVCC OCPP 1.6J) : zéro erreur sans `/dev/ttyACM0`, `Preparing` (jamais `SuspendedEVSE`) au branchement, `RemoteStartTransaction` fonctionnel ;
  2. Arrêt et relance depuis `State:I` (`SuspendedEV`) via `RFIDA:3` → `State:A` sans débranchement ;
  3. Smart Charging EVCC sans champ `duration` (`SetChargingProfile` maintenu, modulation `CC:%02d` + pause `CAUNOK` à `0 A`) ;
  4. Boot / redémarrage avec VE déjà branché (`State?` + `CP?` + `PP?` + `DOM?`) ;
  5. Résilience coupure USB / WebSocket / `CallError` sans deadlock de file TX.

### Étape 5 bis — Environnement de simulation `FM:6` & Suite E2E complète *(Validée)*
- Migration des configurations vers `OCPPmulti` (`Mode: Only1.6`, `config/ocpp-16-config.json`), découverte `auto:<dir>`, `INSTALL_RPATH "$ORIGIN/../../../lib"`, `unlock_when_deauthorized: true` et typage DOM `IEC62196Type2Cable` / `sCEE-7_7`.
- Développement du simulateur haute-fidélité ATmega2560 `FM:6` (`tools/greenup-fm6-sim`, calé sur `../greenup-heart/src/`), du lecteur RFID USB CDC virtuel et du banc WebSocket OCPP 1.6J autonome (`tools/ocpp_bench.py`).
- **Critère de validation** : **46/46 tests CTest** + **7/7 scénarios E2E** contre `manager` EVerest réel (`058001`, RFID, `058011` 2P+T, double-point inversé `058048` + bootloader + DLM, défauts `E:0007/0009/0015`, coupure USB & reboot).

### Étape 6 — Validation sur borne réelle (HIL) & Packaging déploiement
- Campagne progressive sur borne Legrand sous firmware officiel `V01.19.02` :
  1. Handshake `FM:6` + lecture MID/télémétrie seule (sans véhicule).
  2. Passage badge RFID USB/Wiegand (animations LEDs `RFIDA:5/1/0`, anti-séquestration câble avant auth).
  3. Session de charge réelle complète + modulation OCPP + `UnlockConnector` + reprise après coupure USB/secteur.
- Documentation de déploiement Raspberry Pi OS 64-bit / Docker EVerest et mise à jour finale du `README.md`.
- **Critère de validation** : exploitation OCPP + RFID + MID nominale stable, zéro écriture EEPROM en session.
