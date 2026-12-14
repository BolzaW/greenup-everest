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
  - [config-greenup-pro-single.yaml](config/config-greenup-pro-single.yaml) — Borne simple T2S + RFID `auto` + `OCPPmulti` 1.6J
  - [config-greenup-pro-metal-1pt.yaml](config/config-greenup-pro-metal-1pt.yaml) — Borne Métal Pro 1 point (T2S + 2P+T `sCEE-7_7`) + RFID + `OCPPmulti` 1.6J
  - [config-greenup-pro-dual.yaml](config/config-greenup-pro-dual.yaml) — Borne Métal Pro 2 points (`Side:49/48`) + RFID partagé + DLM `grid_powermeter` + `OCPPmulti` 1.6J
  - [ocpp-16-config.json](config/ocpp-16-config.json) — Configuration OCPP 1.6J par défaut pour `OCPPmulti` (`Mode: Only1.6`)

## Compilation & Tests (Linux / WSL Ubuntu)

### Build complet (modules EVerest + simulateur `FM:6` + tests)

```bash
cmake -S . -B build \
  -DEVEREST_CORE_DIST_DIR="/workspace/everest-core/build/dist" \
  -DEV_CLI="/workspace/everest-core/build/venv/bin/ev-cli"
cmake --build build -j
ctest --test-dir build --output-on-failure
```

### Build autonome des tests unitaires & simulateur (sans `everest-core`)

```bash
cmake -S tests -B build-tests
cmake --build build-tests -j
ctest --test-dir build-tests --output-on-failure
```

La suite comprend **46 tests `ctest`** (parseur protocole, transport PTY dont `auto:<dir>`, handshake `FM:6`, machine à états, intégrateur MID/CCI, codec RFID USB/Wiegand, matrice « Zéro bug KitCom », simulateur matériel `greenup-fm6-sim` et banc WebSocket `ocpp_bench.py`) ainsi que **7 scénarios E2E complets** contre `manager` EVerest réel :

```bash
python3 -m unittest discover -s tests/e2e -p "test_*.py" -v
```

### Simulation interactive & Banc de test OCPP 1.6J

- Lancer tout l'environnement simulé en 1 commande : `./scripts/run_sim_env.sh --profile single --model 058001`
- Lancer uniquement le banc OCPP 1.6J (pour tests HW depuis Windows/Linux) : `python3 tools/ocpp_bench.py --host 0.0.0.0 --port 9000`

## Documentation

- [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) — Spécification formelle complète (26 états `State:A..Z`, 16 codes d'erreur `E:0000..0015`, protocole `FM:6`, MID, RFID).
- [docs/SIMULATION_E2E.md](docs/SIMULATION_E2E.md) — Guide complet du simulateur `greenup-fm6-sim`, du banc `ocpp_bench.py` et des tests E2E.
- [docs/DEPLOYMENT_HIL.md](docs/DEPLOYMENT_HIL.md) — Guide de déploiement Raspberry Pi & campagne progressive de validation HIL sur borne réelle.
- [docs/TEST_PLAN_HIL_058001.md](docs/TEST_PLAN_HIL_058001.md) — Plan de test HIL complet pour borne `0 580 01` sur Raspberry Pi 64-bit Lite + PC Windows.
- [PLAN.md](PLAN.md) — Plan de développement et jalons de validation.
- [RETROSPECTIVE_PATCHS_KITCOM.md](RETROSPECTIVE_PATCHS_KITCOM.md) — Analyse rétrospective des défauts du KitCom officiel Legrand corrigés par `greenup-everest`.

## Licence

Distribué sous licence **Apache 2.0** — voir [LICENSE](LICENSE).
