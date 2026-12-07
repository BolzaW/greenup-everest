# greenup-everest

<!-- SPDX-License-Identifier: Apache-2.0 -->

Driver natif **EVerest** (**C++17**, licence **Apache 2.0**) pour les bornes de recharge **Legrand Green'up Premium**, conçu pour les déploiements **professionnels, tertiaires, parcs d'entreprise et Advenir** sur **firmware ATmega2560 constructeur non modifié (`V01.X.X`)**.

## Objectif

Remplacer la pile logicielle historique du Kit de Communication Legrand (`059056` / Raspberry Pi) par une intégration **EVerest** moderne, sécurisée et open-source, tout en conservant l'intégralité des fonctionnalités professionnelles d'origine de la borne :

- **Supervision OCPP 1.6J / 2.0.1 native** en mode matériel **`FM:6` (*fail-closed*)** :
  - Démarrage sécurisé hors autorisation (`CAU = 0`), zéro écriture EEPROM en session ;
  - Désactivation automatique du Bluetooth (`BTNOK`) ;
  - Anti-contournement par le bouton de façade ;
  - Anti-séquestration du câble Type 2 avant autorisation OCPP/badge (`OCPPStatus:Preparing-T2S` avec `RFIDEOK` + `RFIDUMOK` toujours actifs) ;
  - Reprise à chaud au démarrage avec véhicule déjà branché (`State?` + `CP?` + `PP?` + `DOM?`, sans `OCPPPS?`).
- **Lecteur de badges RFID Legrand natif** (`GreenupRfidReader` → `auth_token_provider`) :
  - Support des 2 générations du KitCom officiel : **V02 USB CDC** (`/dev/ttyACM0`, `9600 8N1`) et **V01 Wiegand-34** sur GPIO Raspberry Pi (`libgpiod`, `BCM GPIO 17/18`, inversion *little-endian* 4 octets compatible `RFIDList` / OCPP), ainsi que les lecteurs DIY équivalents ;
  - Fonctionnement sans erreur en l'absence de lecteur physique (`reader_type: auto` + démarrage distant `RemoteStartTransaction`) ;
  - Animations lumineuses de façade pilotées sur l'ATmega (`RFIDA:0/1/3/5`, `RFIDIdLP:`, `RFIDId:`).
- **Comptage certifié MID RS485 (`ModbusEMA:1`) & DLM bâtiment (`ModbusDLMA:1`)** :
  - Exploitation prioritaire des trames temps réel du compteur MID RS485 (`Ener:`, `Volt:`, `Freq:`, `MP:`) avec séparation stricte des index Wh entre T2S (`powermeter`) et 2P+T (`dom_powermeter`) ;
  - Compteur tête d'installation DLM exposé sur `grid_powermeter` (`DLMCI:`, `MP:`) ;
  - Repli automatique monotone sur capteurs internes (`CCI: × V_nom`) en l'absence de compteur MID.
- **Bornes simple et double point, prise T2S & prise domestique 2P+T** :
  - Prise principale Type 2S (`board_support`, `powermeter`, `connector_lock`) ;
  - Prise auxiliaire domestique 2P+T supervisée optionnelle (`dom_board_support`, `dom_powermeter`, préemption matérielle `T2S > 2P+T`) ;
  - Auto-appariement Gauche / Droite (`Side:48` / `Side:49`) sur bornes doubles Métal Pro (`serial_port: auto`).

## Architecture modulaire

Le dépôt fournit deux modules natifs EVerest C++17 dans `modules/` et trois configurations prêtes à l'emploi dans `config/` :

- **`modules/GreenupPremiumBSP`** : pilote une carte ATmega2560 (1 instance par voie série ; 2 instances en borne double) et sa bibliothèque C++17 autonome `libgreenup_driver` (`GreenupProtocol`, `GreenupSerialTransport`, `GreenupController`, `GreenupStateMapper`, `GreenupEnergyIntegrator`).
- **`modules/GreenupRfidReader`** : pilote les lecteurs RFID V02 USB / V01 Wiegand-34 (`libgreenup_rfid`) et publie des `ProvidedIdToken` sur `auth_token_provider`.
- **Configurations EVerest Pro (`config/`)** :
  - [config-greenup-pro-single.yaml](config/config-greenup-pro-single.yaml) — Borne simple T2S + RFID `auto` + OCPP 1.6J
  - [config-greenup-pro-metal-1pt.yaml](config/config-greenup-pro-metal-1pt.yaml) — Borne Métal Pro 1 point (T2S + 2P+T) + RFID + OCPP 1.6J
  - [config-greenup-pro-dual.yaml](config/config-greenup-pro-dual.yaml) — Borne Métal Pro 2 points (`Side:49/48`) + RFID partagé + DLM `grid_powermeter` + OCPP 1.6J

## Compilation & Tests (Linux / WSL Ubuntu)

### Build complet (modules EVerest + tests GoogleTest)

```bash
cmake -S . -B build -G Ninja \
  -DEVEREST_CORE_DIST_DIR="$HOME/checkout/everest-workspace/everest-core/build/dist" \
  -DEV_CLI="$HOME/checkout/everest-workspace/everest-core/build/venv/bin/ev-cli"
cmake --build build
ctest --test-dir build --output-on-failure
```

### Build autonome des tests unitaires & SIL (sans `everest-core`)

```bash
cmake -S tests -B build-tests -G Ninja
cmake --build build-tests
ctest --test-dir build-tests --output-on-failure
```

La suite comprend **36 tests GoogleTest** (parseur protocole, transport PTY, handshake `FM:6`, machine à états, intégrateur MID/CCI, codec RFID USB/Wiegand et matrice de non-régression SIL « Zéro bug KitCom »).

## Documentation

- [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) — Spécification formelle complète (26 états `State:A..Z`, 16 codes d'erreur `E:0000..0015`, protocole `FM:6`, MID, RFID).
- [docs/DEPLOYMENT_HIL.md](docs/DEPLOYMENT_HIL.md) — Guide de déploiement Raspberry Pi & campagne progressive de validation HIL sur borne réelle.
- [PLAN.md](PLAN.md) — Plan de développement et jalons de validation.
- [RETROSPECTIVE_PATCHS_KITCOM.md](RETROSPECTIVE_PATCHS_KITCOM.md) — Analyse rétrospective des défauts du KitCom officiel Legrand corrigés par `greenup-everest`.

## Licence

Distribué sous licence **Apache 2.0** — voir [LICENSE](LICENSE).
