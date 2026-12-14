# Environnement de simulation `FM:6` & tests End-to-End (E2E)

<!-- SPDX-License-Identifier: Apache-2.0 -->

`greenup-everest` inclut un environnement complet de simulation matérielle, RFID et OCPP 1.6J permettant de tester l'ensemble de la chaîne logicielle EVerest avant tout déploiement sur une borne réelle :

```text
[greenup-fm6-sim] (ATmega2560 FM:6 fidèle à greenup-heart + RFID V02 virtuel)
   │  PTY POSIX non-bloquants (<workdir>/tty/ttyUSB0, ttyUSB1, ttyACM0)
   │  + Socket Unix JSON-line (<workdir>/sim_control.sock)
   ▼
[EVerest manager] (GreenupPremiumBSP + GreenupRfidReader + EvseManager + Auth + OCPPmulti)
   │  MQTT v5 (<mosquitto> isolé) & WebSocket OCPP 1.6J
   ▼
[tools/ocpp_bench.py] (CSMS OCPP 1.6J pur Python stdlib, zéro dépendance externe)
```

---

## 1. Prérequis (WSL / Linux Ubuntu)

- `greenup-everest` compilé et installé dans `everest-core/build/dist` :
  ```bash
  cmake -S . -B build -DEVEREST_CORE_DIST_DIR=/workspace/everest-core/build/dist
  cmake --build build -j
  cmake --install build --prefix /workspace/everest-core/build/dist
  ```
- Broker MQTT `mosquitto` disponible dans `$PATH`, `/usr/sbin/mosquitto` ou compilé localement dans `build/_mosquitto/src/mosquitto` (utilisé automatiquement par les scripts).
- Python 3.10+ avec `PyYAML` (aucune dépendance `websockets`, `ocpp` ou `pytest` requise).

---

## 2. Exécution des tests automatisés

### 2.1 Suite unitaire & SIL (`ctest` — 46 tests)

```bash
# Build complet (EVerest + simulateur + tests)
ctest --test-dir build --output-on-failure

# Ou build autonome sans everest-core (tests unitaires + simulateur + ocpp_bench)
cmake -S tests -B build-tests
cmake --build build-tests -j
ctest --test-dir build-tests --output-on-failure
```

### 2.2 Suite E2E complète avec `manager` EVerest réel (7 scénarios)

```bash
python3 -m unittest discover -s tests/e2e -p "test_*.py" -v
```

Couverture des scénarios dans `tests/e2e/` :
- `test_smoke_e2e.py` : cycle complet `058001` (`BootNotification`, `Preparing` anti-séquestration, `RemoteStartTransaction`, `Charging`, `RemoteStopTransaction`, déverrouillage et `Available`).
- `test_hil_058001_matrix.py` : bascule forcée `FM:1 / BT:1 / CCEl:16 → FM:6 / BT:0 / CCEl:32`, **zéro réécriture EEPROM** au redémarrage, reprise à chaud câble branché, hygiène des logs, `MeterValues`, Smart Charging (`CC:08`, pause `0 A` `SuspendedEVSE`, reprise `16 A`), arrêt depuis `State:I` (`SuspendedEV`), `UnlockConnector` et `ChangeAvailability`.
- `test_rfid_and_dom_e2e.py` : lecteur RFID USB virtuel `/dev/ttyACM0` (badge refusé `Blocked` → `RFIDA:0` et câble libre ; badge accepté → charge + arrêt par re-badge) et prise 2P+T `058011` (`connectorId=2`, préemption matérielle `T2S > DOM`).
- `test_dual_mid_dlm_faults_resilience.py` : borne double `058048` avec ports USB inversés (`Side:48` sur `ttyUSB0`, `Side:49` sur `ttyUSB1`), sortie bootloader sur les 2 cartes, `dlm_meter`, charges simultanées indépendantes, défauts (`E:0007`, `E:0009`, `E:0015`), coupure/reconnexion USB et reboot ATmega (`State:X`).

---

## 3. Simulation interactive (`scripts/run_sim_env.sh`)

Permet de piloter manuellement la borne virtuelle ou le serveur OCPP depuis le terminal :

```bash
# Borne simple 058001 (REPL OCPP au premier plan)
./scripts/run_sim_env.sh --profile single --model 058001 --interactive ocpp

# Borne double 058048 avec ports inversés, bootloader et compteur DLM (REPL simulateur au premier plan)
./scripts/run_sim_env.sh --profile dual --model 058048 --swap-sides --bootloader --dlm --interactive sim
```

### Commandes principales du REPL simulateur (`greenup-fm6-sim`)

| Commande | Effet simulé sur l'ATmega2560 |
| :--- | :--- |
| `status [left\|right]` | Affiche l'état complet (FSM, CP, PP, verrou, contacteurs, FM, EEPROM, courants, énergie) |
| `plug [pp] [side]` | Branche un câble T2S (`PP = 13/20/32/63`, défaut `32`, `CP = 9V`) |
| `charge [side]` / `ev-resume [side]` | EV ferme S2 (`CP = 6V`) |
| `ev-suspend [side]` | EV ouvre S2 (`CP = 9V`, passe en `State:I` si en charge) |
| `unplug [side]` | Débranche le câble T2S (`CP = 12V`, `PP = 0`) |
| `dom-plug [side]` / `dom-unplug [side]` | Branche / débranche la prise domestique 2P+T |
| `badge <HEX_UID>` | Présente un badge hexadécimal sur `/dev/ttyACM0` virtuel |
| `fault <code> [S\|R]` / `clear-fault` | Injecte ou efface un défaut matériel (`7`, `9`, `15`…) |
| `usb-drop [side]` / `usb-attach [side]` | Simule une déconnexion / reconnexion du câble USB |
| `reboot [side]` / `bootloader [side]` | Déclenche un reboot (`State:X`) ou bascule en bootloader |

---

## 4. Banc de test OCPP 1.6J autonome (`tools/ocpp_bench.py`)

Utilisable indifféremment en E2E simulé **et** sur un PC Windows pour piloter une vraie borne :

```bash
# Exemple sur PC Windows (test HIL réel sur port 9000)
python tools/ocpp_bench.py --host 0.0.0.0 --port 9000
```

Commandes REPL disponibles : `status`, `tx`, `history [n] [action]`, `remote_start <idTag> [conn]`, `remote_stop [txId] [conn]`, `limit <valeur> [conn] [A|W] [purpose]`, `clear_profile [conn] [purpose]`, `unlock [conn]`, `availability <Operative|Inoperative> [conn]`, `trigger <Message> [conn]`, `reset <Soft|Hard>`, `get_config [keys...]`, `set_config <key> <val>`, `auth_default <status>`, `auth_tag <idTag> <status|clear>`, `raw <Action> <JSON>`.
