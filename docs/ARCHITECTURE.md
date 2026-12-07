# Architecture & Spécification Pro — `greenup-everest`

<!-- SPDX-License-Identifier: Apache-2.0 -->

> **Cible logicielle** : `everest-core` ≥ `2026.10.0` (C++17, licence Apache 2.0)  
> **Positionnement** : Exploitation **Pro / Tertiaire / Parc d'entreprise / Advenir** (OCPP 1.6J / 2.0.1, RFID, comptage certifié MID RS485, bornes simples & doubles Métal Pro, prise 2P+T)  
> **Cible matérielle** : Carte de puissance Legrand Green'up Premium (**ATmega2560**, **100 % firmware constructeur officiel `V01.X.X`** non modifié)  
> **Sources de vérité croisées** :
> - `../greenup-heart` (firmware ATmega2560 `V01.19.02` décompilé octet pour octet : `charge_state_a.cpp`, `supervisor_commands.cpp`, `product_config.cpp`, `current_monitor.cpp`, `fault_handlers.cpp`, `main_loop.cpp`)
> - `../src20` & `../folder_archi` (KitCom Pro officiel Legrand : `ComPortUSB.java`, `SerialEventHandler.java`, `CurrentManagement.java`, `rfid/SerialManagement.java`, `rfid/UsageManagment.java`, `WieagandTest/wiegand.c`)
> - `../greenup-link/docs/` (`LEGRAND_SERIAL_PROTOCOL.md`, `STATE_MACHINE.md`)
> - `everest-core` (`interfaces/evse_board_support.yaml`, `interfaces/powermeter.yaml`, `interfaces/connector_lock.yaml`, `interfaces/auth_token_provider.yaml`, `interfaces/auth.yaml`, `errors/*.yaml`, `modules/EVSE/EvseManager/`)

---

## 1. Vue d'ensemble & Architecture Système Pro

### 1.1 Remplacement natif du KitCom Legrand sur firmware officiel `V01.X.X`

Sur les bornes Legrand Green'up Premium, la carte de puissance **ATmega2560** exécute de façon autonome la boucle de sécurité IEC 61851-1 (génération PWM 1 kHz `Timer3`, lecture CP/PP, moteur de verrouillage T2S, contacteurs de puissance `PL7`/`PL6`, autotest RDC-DD 6 mA DC `PE4`, bobine à émission MX `PC6`) et expose sa machine à états propriétaire (`State:A..Z`) sur `USART1` (`115200 bauds, 8N1`).

Pour répondre aux exigences d'une infrastructure **Pro** (authentification OCPP stricte, badgeuse RFID multi-générations, facturation certifiée MID, bornes doubles et prise 2P+T supervisée), l'architecture repose sur **deux modules EVerest C++17 complémentaires** exploitant nativement le mode **`FM:6`** du firmware officiel :

```mermaid
flowchart LR
    subgraph Hardware["Matériel Borne Green'up Premium"]
        RFID_HW["Lecteur RFID\nV02 USB (/dev/ttyACM0)\nou V01 Wiegand-34 (GPIO 17/18)"]
        AT1["ATmega2560 Voie Droite\n(Side:49, /dev/ttyUSB*)"]
        AT2["ATmega2560 Voie Gauche\n(Side:48, option borne double)"]
        MID["Compteur MID RS485\n(Modbus addr 5 -> Serial3)"]
        MID <-->|"RS485"| AT1
    end

    subgraph EVerest["Stack EVerest (Linux / Raspberry Pi)"]
        RFID_MOD["GreenupRfidReader\n(token_provider)"]
        BSP1["GreenupPremiumBSP #1\n(target_side: right)"]
        BSP2["GreenupPremiumBSP #2\n(target_side: left, opt.)"]
        AUTH["Auth & LocalAuthList"]
        EVSE1["EvseManager #1 (T2S)"]
        EVSE1_DOM["EvseManager #2 (2P+T, opt.)"]
        EVSE2["EvseManager #3 (T2S G, opt.)"]
        EM["EnergyManager (DLM)"]
        OCPP["OCPP 1.6J / 2.0.1"]
    end

    RFID_HW -->|"9600 8N1 ou IRQ GPIO"| RFID_MOD
    RFID_MOD -->|"auth_token_provider"| AUTH
    AUTH <-->|"token_validation_status (LEDs)"| BSP1
    AUTH <-->|"token_validation_status (LEDs)"| BSP2
    AT1 <-->|"USB Série 115200 8N1"| BSP1
    AT2 <-->|"USB Série 115200 8N1"| BSP2
    BSP1 <-->|"board_support / powermeter / connector_lock"| EVSE1
    BSP1 <-->|"dom_board_support / dom_powermeter"| EVSE1_DOM
    BSP1 -->|"grid_powermeter (DLMCI:)"| EM
    BSP2 <--> EVSE2
    EM <--> EVSE1
    EM <--> EVSE1_DOM
    EM <--> EVSE2
    AUTH <--> OCPP
    EVSE1 <--> OCPP
    EVSE1_DOM <--> OCPP
    EVSE2 <--> OCPP
```

### 1.2 Pourquoi le mode `FM:6` (*OCPP Pro*) plutôt que `FM:1` ?

L'analyse croisée de `greenup-heart` et du KitCom officiel (`src20`) démontre que **`FM:6` (`g_ocpp_mode_0dab = 1`)** est conçu spécifiquement pour la supervision OCPP professionnelle :

1. **Comportement *fail-closed* natif** : dès l'entrée en `FM:6` (et à chaque démarrage avec `FM:6` enregistré), `CAU = 0` (`g_t2s_charge_auth_02f1 = 0`, `g_dom_charge_auth_02f2 = 0`). Si le Raspberry Pi reboote ou plante, aucune énergie gratuite ne peut être délivrée à un nouvel arrivant.
2. **Coupure matérielle du Bluetooth (`BTNOK`)** : `FM:6` désactive automatiquement le module BLE u-blox (`g_module_enabled_02fe = 0`) pour empêcher tout tiers d'appairer ou piloter la borne via l'application mobile Legrand sur un parking public/entreprise.
3. **Anti-contournement façade** : en `FM:6`, l'appui long bouton de façade ne déclenche ni départ différé (`Dec:`) ni dérogation (`DOK`) non autorisée.
4. **Anti-séquestration du câble Type 2 (`charge_state_a.cpp:317`)** : lorsque `RFIDEOK` + `RFIDUMOK` + `FM:6` sont actifs, le branchement d'un véhicule sans badge préalable **ne verrouille pas mécaniquement le câble dans le socle T2S**, tout en émettant `OCPPStatus:Preparing-T2S` vers le superviseur. L'utilisateur reste libre de retirer son câble si son badge est refusé ; le verrouillage mécanique n'intervient qu'après autorisation (`RFIDA:1` + `RFIDId:<uid>`).
5. **Déverrouillage OCPP propre (`UnlockConnector`)** : en `FM:6`, `Unlock` déverrouille et émet `RFIDAF:3` + `State:A` **sans** auto-redémarrer une session en boucle si le câble reste branché.
6. **Stabilité en défaut (`main_loop.cpp:554`)** : en `FM:6`, l'entrée en `State:R` ne déclenche pas de reboot watchdog intempestif toutes les 5 s, préservant la trace du défaut jusqu'à acquittement (`Reset` OCPP ou retrait du câble).

### 1.3 Règles d'or matérielles en exploitation Pro

1. **Zéro écriture EEPROM en cours de session** : en exploitation normale, toutes les commandes de modulation et d'autorisation sont **100 % RAM** (`CC:%02d`, `CAUOK`/`CAUNOK`, `RFIDA:`, `RFIDIdLP:`, `RFIDId:`, `T2COK`/`T2CNOK`, `2PCOK`/`2PCNOK`). Les écritures EEPROM (`FM:6`, `CCEl:32`, `BTNOK`, `ModbusEMA:`, `ModbusDLMA:`) ne sont exécutées qu'à l'initialisation et uniquement si l'état lu diffère de la cible.
2. **Formatage strict sur 2 chiffres (`CC:%02d`)** : le parseur ATmega (`supervisor_commands.cpp:609`) lit `substring(len - 3, len - 1)` avant `\r`. Toute consigne `< 10 A` doit impérativement être envoyée sur 2 chiffres (`CC:08\r`), sous peine d'être interprétée comme `0 A` et de provoquer `E:0010`.
3. **Plancher matériel officiel `V01.X.X`** : conformément à `CurrentManagement.java:12`, le plancher est fixé à **`8 A` en monophasé** (configurable à `7 A` minimum, jamais `< 7 A` à cause de la butée basse PWM à `7,2 A`), **`13 A` en triphasé** (butée PWM à `13,2 A`), et **`16 A` fixe sur prise 2P+T**.
4. **Interdiction absolue de `CAU?` et des modes usine (`State:Z`, `prodModeOK`, `service`)** : `CAU?` réinitialise les autorisations et coupe la charge si les flags T2S/2P+T diffèrent ; les modes usine désactivent le watchdog et les sécurités IEC 61851-1.
5. **Hygiène des logs & protection microSD** : les trames périodiques 1 Hz (`CCI:`, `Ener:`, `Volt:`, `MP:`, `DLMCI:`) et les `ping`/`pong` keepalive doivent être journalisés exclusivement en `EVLOG_debug` / `EVLOG_verbose`, réservant `EVLOG_info` aux transitions d'état, sessions, badges et commandes.

---

## 2. Périmètre des modules et interfaces EVerest

### 2.1 Module `GreenupPremiumBSP` (1 instance par carte ATmega2560)

| Direction | Slot | Interface EVerest | Rôle Pro |
| :--- | :--- | :--- | :--- |
| `provides` | **`board_support`** | `evse_board_support` | Prise principale Type 2S : signalisation CP (`A..F`), confirmation contacteur (`PowerOn`/`PowerOff`), calibre PP (`ac_pp_ampacity`), `capabilities`, bouton Stop façade (`request_stop_transaction`), défauts matériels & RCD. |
| `provides` | **`powermeter`** | `powermeter` | Comptage voie T2S : priorité au compteur **MID RS485** (`Ener:`, `Volt:`, `Freq:`, `MP:`, `CCI:`), repli monotone `CCI: × V_nom`. |
| `provides` | **`connector_lock`** | `connector_lock` | Verrou motorisé prise T2S : support natif `UnlockConnector` OCPP et erreurs `/errors/connector_lock`. |
| `provides` | **`dom_board_support`** | `evse_board_support` | *(Optionnel, `dom_socket_mode: evse`)* Prise auxiliaire domestique 2P+T / Schuko exposée comme connecteur OCPP indépendant (`16 A` mono fixe, `IEC62196Type2Socket` / sans modulation). |
| `provides` | **`dom_powermeter`** | `powermeter` | *(Optionnel)* Compteur d'énergie dédié à la prise 2P+T (index Wh séparés de la voie T2S). |
| `provides` | **`grid_powermeter`** | `powermeter` | *(Optionnel, `ModbusEMA:1` + `ModbusDLMA:1`)* Compteur général d'installation pour l'`EnergyManager` EVerest (`DLMCI:`, `Volt:`, `MP:`). |
| `requires` | **`auth`** | `auth` (`0..1`) | Réception de `token_validation_status` pour animer les LEDs de façade (`RFIDA:5/1/0/3`) et libérer le verrou T2S (`RFIDId:`). |

> **Intégration RCD 6 mA DC (`E:0015`) sans slot `ac_rcd` séparé** : la carte ATmega exécute l'autotest 6 mA à chaque transition `C → D/E` et déclenche la bobine à émission MX sur défaut (`State:S` + `E:0015`), sans lecture analogique mA ni réarmement logiciel. Comme `evse_board_support.yaml` inclut déjà nativement `/errors/ac_rcd`, `board_support` lève directement `ac_rcd/DC` et `ac_rcd/MREC2GroundFailure`.

### 2.2 Module `GreenupRfidReader` (1 instance par borne)

| Direction | Slot | Interface EVerest | Rôle Pro |
| :--- | :--- | :--- | :--- |
| `provides` | **`token_provider`** | `auth_token_provider` | Émet `ProvidedIdToken` (`id_token.type = ISO14443`, `authorization_type = RFID`) lors du passage d'un badge sur le lecteur physique Legrand. |

#### Spécification des deux générations de lecteurs RFID Legrand (`src20/rfid/` & `wiegand.c`)

1. **Lecteur V02 — Port série USB CDC (`/dev/ttyACM0`, `9600 bauds, 8N1`)** :
   - Émet une ligne ASCII terminée par `\r\n` ou `\n` contenant l'UID hexadécimal du badge (ex. `04A1B2C3`).
   - Le driver applique `clear` DTR/RTS/Break si nécessaire, nettoie les caractères non alphanumériques et publie l'UID normalisé en majuscules.
2. **Lecteur V01 — Bus Wiegand-34 sur GPIO Raspberry Pi (`libgpiod`)** :
   - Broches matérielles vérifiées dans `WieagandTest/wiegand.c` : **WiringPi 0 = `BCM GPIO 17` (`DATA0`)**, **WiringPi 1 = `BCM GPIO 18` (`DATA1`)**, fronts descendants (`EDGE_FALLING`), timeout fin de trame `10 ms` (`WIEGANDTIMEOUT = 10000000 ns`).
   - Trame valide : exactement **34 bits** reçus.
   - Extraction 32 bits utiles : suppression du bit de parité de fin (`data >>= 1`) et masquage sur 32 bits (`uint32_t`, supprimant le bit de parité initial, identique à `wiegand.c:55,127`).
   - **Compatibilité UID historique Legrand (`wiegand_reverse_uid_bytes = true`)** : conformément à `UsageManagment.java:80-85`, l'entier non signé 32 bits est converti en hexadécimal sur 8 caractères majuscules (`0`-paddé à gauche) puis inversé par octet (*little-endian* `B3B2B1B0 → B0B1B2B3`), garantissant la **reconnaissance immédiate des badges déjà enregistrés dans les CSMS / `RFIDList.csv` existants**.

---

## 3. Initialisation, Auto-appariement `Side?`, Sortie Bootloader & Capacités

### 3.1 Détection et sortie automatique du bootloader ATmega (`0x1B`)

Conformément à `ComPortUSB.java:82,770-816`, si l'ATmega est resté bloqué dans son bootloader STK500v2/custom (réception de l'octet `ESC` = `0x1B` sur la ligne série, ou absence de réponse aux requêtes d'initialisation) :
1. Le driver envoie la séquence binaire brute de sortie bootloader : `{0x1B, 0x01, 0x00, 0x01, 0x0E, 0x11, 0x04}` (7 octets).
2. Il patiente `2000 ms` le temps du saut vers l'application et relance `RaspberryPiModeOK\r`.
3. En cas d'échec persistant après tentatives répétées, il lève `evse_board_support/CommunicationFault` et `powermeter/CommunicationFault`.

### 3.2 Auto-appariement Gauche / Droite (`Side?`) sur bornes doubles

Sur les bornes Métal Pro 2 points (`058011..059049`), Linux peut permuter `/dev/ttyUSB0` et `/dev/ttyUSB1` entre deux démarrages :
- Si `serial_port == "auto"` ou `target_side != "auto"`, le driver ouvre les candidats `/dev/ttyUSB*`, exécute `RaspberryPiModeOK` + `Side?` et compare :
  - `Side:49` (`'1'` = **Droite**) → associé à `target_side: "right"` (Connecteurs OCPP historiques 1=T2S, 2=2P+T).
  - `Side:48` (`'0'` = **Gauche**) → associé à `target_side: "left"` (Connecteurs OCPP historiques 3=T2S, 4=2P+T).

### 3.3 Séquence complète de démarrage (`115200 8N1`)

| Étape | Commande TX (`\r`) | Réponse RX (`\r\n`) | Action & Justification Pro |
| :---: | :--- | :--- | :--- |
| 1 | `RaspberryPiModeOK` | `DIP1..4` + `Initialized:` / `Side:` | Active la supervision série (`0x0DB0 = 1`) et lit les micro-interrupteurs DIP. |
| 2 | `SoftwareVersion?` | `SoftwareVersion:Vxx.yy.zz` | Vérifie que le firmware est officiel (`V01.X.X`). |
| 3 | `HardwareVersion?` | `HardwareVersion:Vxx.yy.zz` | Enregistre la révision matérielle de la carte. |
| 4 | `Reference?` | `Reference:<6 chiffres>` | Décode topologie (1P/3P), plage de courant, présence prise 2P+T et simple/double point (`product_config.cpp`). |
| 5 | `SerialNumber?` | `SerialNumber:<6 chiffres>` | Construit les `meter_id` (`LEGRAND-<SN>-R/L-T2S`, `-DOM`, `-GRID`). |
| 6 | `Side?` | `Side:<48\|49>` | Confirme le côté (`left` / `right`) et valide `target_side`. |
| 7 | `CCS?` | `CCS:<16\|20\|25\|32>` | Lit la limite maximale matérielle issue des DIP switches 3 & 4. |
| 8 | `CCEl?` | `CCEl:<XX>` | **Si et seulement si** `CCEl < 32`, écrit une unique fois `CCEl:32` pour lever tout bridage EEPROM hérité. |
| 9 | `ModbusEMA?`, `ModbusDLMA?` | `ModbusEMA:<0\|1>`, `ModbusDLMA:<0\|1>` | Détecte la présence d'un compteur externe MID RS485 (`ModbusEMA:1`) et du mode DLM (`ModbusDLMA:1`). |
| 10 | `FM?` | `FM:<1..6>` | **Si et seulement si** `FM != 6`, envoie `FM:6` pour engager le mode OCPP *fail-closed* (coupe TIC, arme `CAU = 0`). |
| 11 | `BT?` → `BTNOK` | `BT:<0\|1>` → `BT:0` | Si `disable_bluetooth == true` et `BT == 1`, envoie `BTNOK` pour verrouiller la radio BLE. |
| 12 | `OCPPCTO:<ms>` | `OCPPCTO:<ms>` | Configure le timeout badge-vers-branchement (`ocpp_connection_timeout_s * 1000`). |
| 13 | **`RFIDEOK` + `RFIDUMOK`** *(toujours)* | `RFIDE:1`, `RFIDUM:1` | **Invariant absolu en `FM:6`** (même sans lecteur RFID physique !). Maintient l'attente `State:A` + `OCPPStatus:Preparing-T2S`, l'émission `OCPPStatus:Available` au débranchement et la clôture `RFIDA:3` depuis `State:I`. *(Ne jamais envoyer `RFIDENOK` en `FM:6`.)* |
| 14 | `T2COK` + `2PCOK`/`2PCNOK` | `T2C:1`, `2PC:<0\|1>` | Active T2S ; active `2PCOK` uniquement si `dom_socket_mode != "disabled"`, sinon `2PCNOK`. |
| 15 | `E?`, `State?`, `PP?`, `CP?`, `DOM?` | `E:xxxx`, `State:X`, `PP:xx`, `CP:xx`, `DOM:<0\|1>` | **Reprise à chaud au boot** : si `State == A` et `CP ∈ {9, 6, 3}` (avec `T2C == 1`), synthétise immédiatement `Preparing-T2S` (`BspEvent::B` + `ac_pp_ampacity`) ; si `DOM == 1` (avec `2PC == 1`), synthétise `Preparing-DOM`. *(Ne jamais utiliser `OCPPPS?`.)* |

### 3.4 Décodage produit (`Reference?`) et `HardwareCapabilities`

| Suffixe `Reference[4..5]` | Topologie | Plage courant | Prise 2P+T | Points | Plancher T2S (`V01.X.X`) |
| :--- | :---: | :---: | :---: | :---: | :---: |
| `00`, `05` | Monophasé `1P+N` | 16–20 A | Non | 1 | **8 A** *(config min 7 A)* |
| `01`, `06` | Monophasé `1P+N` | 16–32 A | Non | 1 | **8 A** *(config min 7 A)* |
| `02`, `07` | **Triphasé `3P+N`** | 16–32 A | Non | 1 | **13 A** |
| `03`, `08`, `30`, `70` | Monophasé `1P+N` | 16–20 A | **Oui** | 1 | **8 A** *(config min 7 A)* |
| `04`, `09`, `35`, `71` | Monophasé `1P+N` | 16–32 A | **Oui** | 1 | **8 A** *(config min 7 A)* |
| `10`, `41` *(1 pt)* / `11`, `42` *(2 pts)* | Monophasé `1P+N` | 16–20 A | **Oui** | 1 / 2 | **8 A** *(config min 7 A)* |
| `12`, `43` *(1 pt)* / `13`, `44` *(2 pts)* | Monophasé `1P+N` | 16–32 A | **Oui** | 1 / 2 | **8 A** *(config min 7 A)* |
| `14`, `48` *(1 pt)* / `15`, `49` *(2 pts)* | **Triphasé `3P+N`** | 16–32 A | **Oui** | 1 / 2 | **13 A** |

`HardwareCapabilities` publiées au démarrage :
- **`board_support` (T2S)** :
  - `max_current_A_import = CCS` (`16..32 A`), `min_current_A_import = max(min_current_A, 13 si 3P sinon 7)`
  - `max_phase_count_import = min_phase_count_import = 3` (tri) ou `1` (mono)
  - `max_current_A_export = 0.0`, `min_current_A_export = 0.0`, `max_phase_count_export = min_phase_count_export = 1`
  - `supports_changing_phases_during_charging = false`, `supports_cp_state_E = false`, `connector_type = IEC62196Type2Socket`
- **`dom_board_support` (2P+T, si `dom_socket_mode == "evse"`)** :
  - `max_current_A_import = 16.0`, `min_current_A_import = 16.0` (ou `6.0` nominale sans modulation), `max_phase_count_import = min_phase_count_import = 1`
  - `supports_changing_phases_during_charging = false`, `supports_cp_state_E = false`, `connector_type = IEC62196Type2Socket`

---

## 4. Cinématique RFID, Anti-séquestration du câble & Animations LEDs

Le module `GreenupRfidReader` émet les badges sur `auth_token_provider` vers `Auth` d'EVerest. En parallèle, `GreenupPremiumBSP` s'abonne à `r_auth->subscribe_token_validation_status(...)` pour synchroniser l'IHM lumineuse et le verrouillage matériel de l'ATmega :

### 4.1 Traduction `TokenValidationStatus` (`auth`) → Commandes ATmega

| Statut reçu d'`Auth` | Séquence série envoyée à l'ATmega | Effet visuel & matériel (`charge_state_a.cpp`) |
| :--- | :--- | :--- |
| **`Processing`** | `RFIDIdLP:<uid>` puis `RFIDA:5` | Chenillard blanc de validation en cours auprès du CSMS OCPP. |
| **`Accepted`** | `RFIDA:1` puis `RFIDId:<uid>` | 2 flashs verts de validation + arme `g_badge_accepted_0d8d = 1` (débloque le verrouillage T2S à l'entrée en `State:B`). En borne double, l'EVSE inactif restant en `State:A` reçoit `RFIDA:2`. |
| **`Rejected`** | `RFIDIdLP:<uid>` puis `RFIDA:0` | 4 flashs rouges de refus ; remet le lecteur au repos sans verrouiller la prise. |
| **`TimedOut`** / **`Withdrawn`** | `RFIDA:3` *(ou `RFIDA:2`)* | Annule l'animation d'attente, réinitialise les compteurs badge (`RFIDAF:2`), retour voyant blanc fixe. |
| **`UsedToStart`** | `RFIDA:1` + `RFIDId:<uid>` *(si pas déjà armé)* | Confirme le démarrage sur l'EVSE qui a consommé le jeton. |
| **`UsedToStop`** | *(aucune action directe ; `EvseManager` stoppe la charge)* | L'ATmega déverrouille et repasse en `State:A` via `CAUNOK` + `Unlock`. |

### 4.2 Cas du démarrage sans badge physique (`RemoteStartTransaction` / FreeCharging)

Si `EvseManager` appelle `pwm_on(duty)` alors que l'ATmega est encore en `State:A` avec `OCPPStatus:Preparing-T2S` (ou `Preparing-DOM`) en attente de badge (ex. `RemoteStartTransaction` depuis le CSMS OCPP ou mode libre sans RFID) :
- Si `g_rfid_enabled_0d91 == 1` et `g_rfid_online_0c69 == 1`, `charge_state_a.cpp:317` attend `g_rfid_auth_state_02f8 == 1 && g_badge_accepted_0d8d == 1` pour verrouiller le câble et passer en `State:B`.
- `GreenupPremiumBSP` injecte alors automatiquement le jeton synthétique :
  `RFIDIdLP:REMOTE\r` → `RFIDA:1\r` → `RFIDId:REMOTE\r`
- L'ATmega verrouille immédiatement la prise T2S, émet `Start` + `State:B`, puis le driver applique `CC:%02d` + `CAUOK`, faisant transiter la borne vers `State:C` puis `State:D/E`.

---

## 5. Table exhaustive des états (`State:A..Z` + `OCPPStatus:` + `DISCONNECTED`)

### 5.1 Règles de routage T2S vs 2P+T & émission de `BspEvent`

- **`board_support` (voie T2S)** et **`dom_board_support` (voie 2P+T)** émettent chacun uniquement les événements de leur connecteur physique :
  - **Côté T2S** : `B`, `C`, `D`, `E`, `I`, `J`, `K`, `M`, `N`, et `OCPPStatus:Preparing-T2S`.
  - **Côté 2P+T** : `F`, `G`, `H`, `O`, `P`, et `OCPPStatus:Preparing-DOM`.
- **Préemption matérielle absolue T2S > 2P+T** : dans le firmware ATmega, l'insertion d'un câble T2S coupe immédiatement toute session 2P+T en cours (`charge_states.cpp:150`). Si une session était active sur `dom_board_support` lors d'un passage vers T2S (`State:B` ou `Preparing-T2S`), le driver émet immédiatement `PowerOff` + `BspEvent::A` sur `dom_board_support` pour que `EvseManager #2` clôture proprement sa transaction OCPP.
- **`PowerOn` / `PowerOff`** : émis uniquement à l'entrée (`D/E` pour T2S, `G/H` pour 2P+T) et à la sortie d'un état à contacteur fermé, jamais deux fois de suite.

### 5.2 Table complète des 26 lettres (`A` à `Z`) + états OCPP et transport

| État ATmega | Signification matérielle (`greenup-heart` / `FM:6`) | Contacteur | Verrou T2S | `BspEvent` T2S (`board_support`) | `BspEvent` 2P+T (`dom_board_support`) | Traitement & Notes Pro |
| :---: | :--- | :---: | :---: | :--- | :--- | :--- |
| **`A`** *(avec `OCPPStatus:Available` ou sans `OCPPStatus`)* | Repos, aucun véhicule branché (`CP = +12 V`, `DOM = 0`) | Non | Libre | **`A`** *(+ `PowerOff` si relais ON)* | **`A`** *(+ `PowerOff` si relais ON)* | Réarme l'état repos, publie `ac_pp_ampacity = None`, remet `CAU = 0` (`CAUNOK` hors charge). |
| **`A`** *(avec `OCPPStatus:Preparing-T2S`)* | **Câble T2S branché en attente d'autorisation RFID/OCPP** (non verrouillé, anti-séquestration) | Non | **Libre** | **`B`** | **`A`** | Signale immédiatement `Preparing` à `EvseManager` sans verrouiller le câble de l'usager. Repasse à `A` sur `OCPPStatus:Available` si retrait avant auth. |
| **`A`** *(avec `OCPPStatus:Preparing-DOM`)* | **Fiche 2P+T insérée en attente d'autorisation RFID/OCPP** | Non | Libre | **`A`** | **`B`** *(si `dom_socket_mode == evse`)* | Signale `Preparing` sur l'EVSE domestique. Repasse à `A` sur `OCPPStatus:Available`. |
| **`B`** | Prise T2S occupée et **verrouillée**, attente `CAUOK` (`CP = +9 V` fixe) | Non | Verrouillé | **`B`** *(+ `PowerOff` si relais ON)* | **`A`** | Si 2P+T était occupée, clôture 2P+T (préemption T2S). |
| **`C`** | Consigne PWM active sur T2S (`CP = 9 V` PWM), attente demande véhicule (`6 V`) | Non | Verrouillé | **`B`** | — | État IEC `B2`. Si `EvseManager` n'a pas autorisé (`!pwm_running`), `CAUNOK` est maintenu. |
| **`D`** | **Charge T2S active** (variante conditionnement contact) | **Oui (C1)** | Verrouillé | **`C`** puis **`PowerOn`** | — | Flux 1 Hz `CCI:` (et `Ener:`/`MP:` si MID). |
| **`E`** | **Charge T2S active** (mode nominal) | **Oui (C1)** | Verrouillé | **`C`** puis **`PowerOn`** | — | Flux 1 Hz `CCI:` (et `Ener:`/`MP:` si MID). |
| **`F`** | Prise domestique 2P+T occupée et autorisée, attente `CAUOK` | Non | Libre | **`A`** | **`B`** *(si `evse`)* + `PowerOff` | Attente fermeture Contacteur 2 (`PL6`). |
| **`G`** | **Charge prise domestique 2P+T active** (variante conditionnement) | **Oui (C2)** | Libre | **`A`** | **`C`** puis **`PowerOn`** *(si `evse`)* | Mesure sur tore Phase 1 / compteur MID ; pas de modulation PWM. |
| **`H`** | **Charge prise domestique 2P+T active** (mode nominal) | **Oui (C2)** | Libre | **`A`** | **`C`** puis **`PowerOn`** *(si `evse`)* | Mesure sur tore Phase 1 / compteur MID ; pas de modulation PWM. |
| **`I`** | Charge T2S **suspendue par le véhicule** (`CP` remonté à `9 V` ; `FCS:1` après 20 min) | Non | Verrouillé | **`PowerOff`** puis **`B`** | — | `EvseManager` passe proprement en `SuspendedEV`. |
| **`J`** | Charge T2S **suspendue par la borne** depuis `State:I` (`CAUNOK`, PWM coupée) | Non | Verrouillé | **`PowerOff`** puis **`B`** | — | `EvseManager` maintient `SuspendedEVSE`. |
| **`K`** | Fin de charge T2S sous mode RFID avec câble maintenu verrouillé (`RFIDA:4`) | Non | Verrouillé | **`PowerOff`** puis **`B`** | — | Déverrouillable par `Unlock` (`connector_lock`). |
| **`L`** | **Véhicule débranché** (`CP = +12 V`), clôture de session en cours (transitoire → `A`) | Non | Déverrouillage | **`PowerOff`** puis **`A`** | — | Déclenche `CarUnplugged` immédiatement sans attendre `WT:`. |
| **`M`** | **Arrêt local T2S** (appui court bouton façade `SBF:0` ou `SBNOK`), prise T2S déverrouillée | Non | Libre | **`PowerOff`** puis **`B`** | — | Si non initié par le driver, publie `request_stop_transaction(Local)`. |
| **`N`** | **Ventilation demandée** par le véhicule (`CP = +3 V`, non supporté ; PWM coupée) | Non | Verrouillé | **`PowerOff`** puis **`D`** | — | Lève `evse_board_support/VentilationNotAvailable`. |
| **`O`** | Fin de charge prise domestique 2P+T sous RFID | Non | Libre | — | **`PowerOff`** puis **`B`** *(si `evse`)* | Équivalent 2P+T de `State:K`. |
| **`P`** | Arrêt local / clôture en cours sur prise domestique 2P+T | Non | Libre | — | **`PowerOff`** puis **`B`** *(si `evse`)* | Équivalent 2P+T de `State:M`. |
| **`Q`** | *Lettre inutilisée dans `V01.19.02`* (`default` → `State:X` reboot) | Non | — | **`PowerOff`** puis **`E`** | **`PowerOff`** puis **`E`** | Lève `evse_board_support/VendorWarning`. |
| **`R`** | **Défaut matériel récupérable** (`E:0001`, `0002`, `0008`, `0009`, `0010`, `0011`) — en `FM:6`, maintenu sans boucle de reboot | Non | Déverrouillé *(sauf E:0002)* | **`PowerOff`** puis **`E`** | **`PowerOff`** puis **`E`** | Interroge `E?` si code non reçu, lève l'erreur EVerest correspondante (Section 8). |
| **`S`** | **Défaut matériel critique verrouillé** (`E:0004`, `E:0007` contacteur collé, `E:0015` 6 mA DC + bobine MX) | Ouvert / Indét. | Déverrouillé | **`PowerOff`** puis **`F`** | **`PowerOff`** puis **`F`** | Lève l'erreur critique (`MREC17EVSEContactorFault` ou `ac_rcd/DC`). |
| **`T`** | **Défaut ligne Control Pilot** (`E:0003`, court-circuit `0 V`) | Non | Libre / Verr. | **`PowerOff`** puis **`E`** | — | Lève `MREC14PilotFault`. Auto-effacé au retour en `A` (`E:0000`). |
| **`U`** | **Coupure secteur 230 V** confirmée (`> 400 ms`, `E:0012`) en charge | Non | Déverrouillage | **`PowerOff`** puis **`F`** | **`PowerOff`** puis **`F`** | Lève `MREC15PowerLoss` + `MREC6UnderVoltage`. |
| **`V`** | **Perte secteur fatale** (`E:0012`) avant extinction / reset | Non | Libre | **`PowerOff`** puis **`F`** | **`PowerOff`** puis **`F`** | Maintient `MREC15PowerLoss` jusqu'au retour secteur et re-handshake. |
| **`W`** | **Rampe d'arrêt** (PWM → `+12 V`, attente $\le 6,1\text{ s}$ que le VE relâche `6 V` avant ouverture contacteur) | **Oui** *(transitoire)* | Verrouillé | *(maintenu jusqu'à sortie de `W`)* | — | `PowerOff` est émis exactement à la sortie de `State:W` vers `B`, `M`, `A` ou `R`. |
| **`X`** | **Reboot ATmega2560** (`Reset` OCPP ou logiciel) | Non | — | **`PowerOff`** puis **`F`** | **`PowerOff`** puis **`F`** | Attend `RaspberryPi?` (ou 3 s) et relance le handshake Pro (Section 3.3). |
| **`Y`** | **Veille profonde** (`Slp:1` ou verrouillage au boot après 4 défauts `g_fault_count >= 4`) | Non | Libre | **`PowerOff`** puis **`F`** | **`PowerOff`** puis **`F`** | Si non demandée, lève `evse_board_support/PermanentFault`. |
| **`Z`** | **Mode banc de test usine** (`prodModeOK`) — sécurités IEC et watchdog coupés | Dangereux | — | **`PowerOff`** puis **`F`** | **`PowerOff`** puis **`F`** | Lève immédiatement `evse_board_support/VendorError` critique. |
| *`DISCONNECTED`* | *Sentinelle interne* : port `/dev/ttyUSBx` perdu, bootloader bloqué ou 3× `ping` sans `pong` | Inconnu (`false`) | Inconnu | **`PowerOff`** puis **`F`** | **`PowerOff`** puis **`F`** | Lève `evse_board_support/CommunicationFault` et `powermeter/CommunicationFault`, boucle de reconnexion. |

### 5.3 Mapping Proximity Pilot (`PP?` / `CCCa:`) → `ac_pp_ampacity`

| Valeur `PP?` / `CCCa:` | Enum `types::board_support_common::Ampacity` |
| :---: | :--- |
| `0` *(ou `State:A`)* | `Ampacity::None` |
| `13` | `Ampacity::A_13` |
| `20` | `Ampacity::A_20` |
| `32` | `Ampacity::A_32` |
| `63` | `Ampacity::A_63_3ph_70_1ph` |

---

## 6. Traduction des commandes EVerest → Séquences série Legrand (`FM:6`)

### 6.1 Commandes `evse_board_support` (voie T2S `board_support` et voie 2P+T `dom_board_support`)

> **Règle de cache EVerest** : lorsque `enabled == false`, `pwm_on`, `cp_state_X1`, `cp_state_F` et `cp_state_E` mettent à jour la consigne en cache sans autoriser la puissance, puis l'appliquent dès `enable(true)`.

| Commande EVerest | Arguments / Contexte | Séquence ATmega (`board_support` T2S) | Séquence ATmega (`dom_board_support` 2P+T) |
| :--- | :--- | :--- | :--- |
| **`enable`** | `value = true` | `T2COK` + application consigne CP en cache (`pwm_on` ou `CAUNOK`) | `2PCOK` *(si `dom_socket_mode == "evse"`)* + application cache |
| **`enable`** | `value = false` *(ex. OCPP `ChangeAvailability: Inoperative`)* | `CAUNOK` (arrêt propre via `State:W`), puis `T2CNOK` dès `State:A` (bloque prise et bascule `Unavailable`) | `CAUNOK`, puis `2PCNOK` dès `State:A` |
| **`pwm_on`** | `duty < 8.0%` ou `duty > 97.0%` *(probe 5% HLC)* | Ignoré pour l'ATmega (`CAUNOK` maintenu, log debug — pas de PLC ISO 15118) | Ignoré |
| **`pwm_on`** | `8.0% <= duty <= 97.0%` (`enabled == true`) | 1. Calcul $I = f(\text{duty})$, borné $[I_{\min}, \text{CCS}]$, format `CC:%02d`<br>2. Si `State:A` + `Preparing-T2S` (sans badge physique) : `RFIDIdLP:REMOTE` + `RFIDA:1` + `RFIDId:REMOTE`<br>3. Envoi `CC:%02d` *(si modifié)* + **`CAUOK`** | 1. Si `State:A` + `Preparing-DOM` : `RFIDIdLP:REMOTE` + `RFIDA:1` + `RFIDId:REMOTE`<br>2. Envoi **`CAUOK`** *(2P+T fixe 16 A)* |
| **`cp_state_X1`** | Coupure PWM : **pause en session** vs **clôture de transaction** | • **Pause temporaire en session** (ex. délestage `0 A`, `allow_power_on` ou profil OCPP) : **`CAUNOK` seul** (rampe `State:W`, ouvre contacteur hors charge, reste en `State:B`/`J` câble verrouillé).<br>• **Fin de transaction** (arrêt local, `RemoteStop`, retrait badge, ou arrêt depuis `State:I` `SuspendedEV`) : **`CAUNOK` + `RFIDA:3`** (exécute `charge_stop_t2s_finish()`, déverrouille T2S, réinitialise `g_badge_accepted_0d8d` et revient proprement en `State:A`). | **`CAUNOK`** *(+ **`RFIDA:3`** en fin de transaction)* |
| **`cp_state_F`** | Signalisation erreur EVSE / indisponibilité | **`CAUNOK`**, puis `T2CNOK` en `State:A` *(si indisponibilité persistante)* | **`CAUNOK`**, puis `2PCNOK` en `State:A` |
| **`cp_state_E`** | Non supporté (`supports_cp_state_E = false`) | Repli sur `cp_state_X1()` (`CAUNOK`) + log warning | Repli sur `cp_state_X1()` (`CAUNOK`) |
| **`allow_power_on`** | `allow_power_on = true` | Mémorise `power_on_allowed = true` ; confirme `CAUOK` si `pwm_running` | Mémorise `power_on_allowed = true` |
| **`allow_power_on`** | `allow_power_on = false` | Mémorise `power_on_allowed = false` ; si contacteur fermé sans PWM active : **`CAUNOK`** | Idem (`CAUNOK`) |
| **`ac_switch_three_phases_while_charging`** | `value` (`bool`) | **No-op** + log warning (`supports_changing_phases_during_charging = false`) | **No-op** |
| **`ac_set_overcurrent_limit_A`** | `value` (`double`) | **Ignoré pour la PWM** (seuil matériel couplé en dur à $1,2 \times \text{CC}$ pendant 8 s) | Ignoré |

Formule de conversion IEC 61851-1 (`duty` → `CC:%02d`) :
$$I_{\text{brut}} = \begin{cases} \text{duty} \times 0,6 & 8,0\% \le \text{duty} \le 85,0\% \\ (\text{duty} - 64,0) \times 2,5 & 85,0\% < \text{duty} \le 97,0\% \end{cases}, \qquad I_{\text{CC}} = \text{clamp}\big(\lfloor I_{\text{brut}} + 0,05 \rfloor,\; I_{\min},\; \text{CCS}\big)$$

### 6.2 Commandes `connector_lock` et `powermeter`

| Interface | Commande | Implémentation Pro |
| :--- | :--- | :--- |
| **`connector_lock`** | `lock()` | **No-op** (le verrouillage T2S est assuré automatiquement par `charge_state_a.cpp` après autorisation badge/OCPP). |
| **`connector_lock`** | `unlock()` | Envoie **`Unlock\r`** si le câble est verrouillé (`State` ∈ `{B, C, D, E, I, J, K}`) et qu'un déverrouillage réel est demandé (fin de transaction ou `OCPP UnlockConnector`). En `FM:6` (`CAU = 0`), `Unlock` déverrouille, émet `Unlock` + `RFIDAF:3` + `State:A` **sans** redémarrer automatiquement une charge ; si `E:0002` est reçu, lève `connector_lock/ConnectorLockFailedUnlock` + `connector_lock/MREC1ConnectorLockFailure`. |
| **`powermeter`** | `start_transaction(value)` | Retourne `TransactionRequestStatus::NOT_SUPPORTED` *(Eichrecht / OCMF non géré par le compteur Legrand)*. |
| **`powermeter`** | `stop_transaction(transaction_id)` | Retourne `TransactionRequestStatus::NOT_SUPPORTED`. |

---

## 7. Diagramme de séquence Pro (Branchement → Badge RFID → Charge MID → `UnlockConnector`)

```mermaid
sequenceDiagram
    autonumber
    participant User as Usager / VE
    participant RFID as GreenupRfidReader
    participant Auth as Auth + OCPP CSMS
    participant EM as EvseManager
    participant BSP as GreenupPremiumBSP
    participant AT as ATmega2560 (FM:6)

    User->>AT: Branche le câble T2S (pas encore de badge)
    AT-->>BSP: OCPPStatus:Preparing-T2S\r\n
    Note over AT: Câble NON verrouillé (anti-séquestration)
    BSP->>EM: publish_event(B)

    User->>RFID: Présente badge RFID (USB /dev/ttyACM0 ou Wiegand-34)
    RFID->>Auth: publish_provided_token(id_token)
    Auth->>BSP: token_validation_status(Processing)
    BSP->>AT: RFIDIdLP:<uid>\r + RFIDA:5\r
    Note over AT: Chenillard blanc d'attente CSMS

    Auth-->>Auth: Authorize.conf(Accepted)
    Auth->>BSP: token_validation_status(Accepted)
    BSP->>AT: RFIDA:1\r + RFIDId:<uid>\r
    AT->>AT: 2 flashs verts + Verrouille prise T2S
    AT-->>BSP: CCCa:32\r\n CCS:32\r\n SBF:1\r\n Start\r\n State:B\r\n

    EM->>BSP: handle_pwm_on(26.67%) [16 A]
    BSP->>AT: CC:16\r + CAUOK\r
    AT-->>BSP: CC:16\r\n CAU:1\r\n State:C\r\n

    User->>AT: VE abaisse CP à 6 V
    AT->>AT: Autotest 6 mA DC OK → Ferme Contacteur 1
    AT-->>BSP: State:E\r\n Ener:...\r\n MP:...\r\n CCI:15.90;0.00;0.00\r\n
    BSP->>EM: publish_event(C) + publish_event(PowerOn)
    BSP->>EM: publish_powermeter(index Wh MID réel, W, V, A, Hz)

    Note over Auth,AT: Fin de session (re-badge ou OCPP RemoteStop / UnlockConnector)
    EM->>BSP: handle_cp_state_X1() [fin de transaction]
    BSP->>AT: CAUNOK\r + RFIDA:3\r
    AT-->>BSP: State:W\r\n RFIDAF:2\r\n State:A\r\n OCPPStatus:Available\r\n
    BSP->>EM: publish_event(PowerOff) + publish_event(A)
```

---

## 8. Mapping exhaustif des codes d'erreur (`E:0000`..`E:0015` & Transport)

| Code ATmega | État FSM | Origine matérielle vérifiée (`greenup-heart` / `src20`) | Comportement matériel en `FM:6` | Erreur(s) EVerest levée(s) (`raise_error`) | Effacement (`clear_error`) |
| :---: | :---: | :--- | :--- | :--- | :--- |
| **`E:0000`** | `A` | Aucun défaut actif | Nominal | *(Efface toutes les erreurs `E:0001..0015` actives)* | Immédiat sur `E:0000` |
| **`E:0001`** | `R` | Échec verrouillage moteur prise T2S (`ADC A2 < 301`) | Maintien en `State:R` sans reboot auto (`!g_ocpp_mode_0dab`) | `evse_board_support/MREC20PartialInsertion`<br>+ `connector_lock/ConnectorLockFailedLock`<br>+ `connector_lock/MREC1ConnectorLockFailure` | Réception `E:0000` (retrait câble ou `Reset`) |
| **`E:0002`** | `R` | Échec déverrouillage moteur prise T2S | Maintien en `State:R` | `evse_board_support/MREC25BrokenLatch`<br>+ `connector_lock/ConnectorLockFailedUnlock`<br>+ `connector_lock/MREC1ConnectorLockFailure` | Réception `E:0000` |
| **`E:0003`** | `T` | Court-circuit Control Pilot `0 V` côté prise/câble/VE | Coupe PWM, boucle en `State:T` | `evse_board_support/MREC14PilotFault` | Retour `State:A` + `E:0000` |
| **`E:0004`** | `S` | Défaut interne Control Pilot côté carte de puissance | Coupe PWM (`0`), verrouille `State:S` | `evse_board_support/MREC14PilotFault` + `evse_board_support/PermanentFault` | `E:0000` après cycle secteur |
| **`E:0005`** | `R`/`S` | Défaut d'ouverture contacteur 2 (prise 2P+T collée) | Bloque voie 2P+T | `evse_board_support/MREC17EVSEContactorFault` *(sur `dom_board_support`)* | Réception `E:0000` |
| **`E:0006`** | `R` | Défaut de fermeture contacteur 2 (prise 2P+T) | Abandonne charge 2P+T | `evse_board_support/MREC17EVSEContactorFault` *(sur `dom_board_support`)* | Réception `E:0000` |
| **`E:0007`** | `S` | **Contacteur 1 (T2S) collé / défaut ouverture** (broche 39) | **Impulsion 100 ms bobine MX** (disjoncte l'amont), verrouille `State:S` | `evse_board_support/MREC17EVSEContactorFault` + `evse_board_support/MREC24ConnectorVoltageHigh` | `E:0000` après intervention |
| **`E:0008`** | `R` | Défaut de fermeture contacteur 1 (T2S) | Coupe PWM, déverrouille T2S, `State:R` | `evse_board_support/MREC17EVSEContactorFault` | Réception `E:0000` |
| **`E:0009`** | `R`/`T` | **Absence ou court-circuit diode VE** sur alternance négative CP | Refuse charge, déverrouille T2S | `evse_board_support/DiodeFault` | Débranchement VE (`E:0000`) |
| **`E:0010`** | `R` | **Surintensité prise T2S** ($I \ge 1,2 \times \text{CC}$ pendant 8 s) | Coupe PWM, ouvre C1, déverrouille T2S, `State:R` | `evse_board_support/MREC4OverCurrentFailure` | Réception `E:0000` |
| **`E:0011`** | `R` | **Surintensité prise 2P+T** ($I \ge 19,2\text{ A}$ pendant 8 s) | Ouvre C2, `State:R` | `evse_board_support/MREC4OverCurrentFailure` *(sur `dom_board_support`)* | Réception `E:0000` |
| **`E:0012`** | `U`→`V` | **Perte secteur 230 V** (`> 400 ms`, broche 30) | Arrêt sur réserve capacitive (`U`→`V`), déverrouille T2S | `evse_board_support/MREC15PowerLoss` + `evse_board_support/MREC6UnderVoltage` | `E:0000` après retour secteur |
| **`E:0013`** | `S`/`R` | **Défaut liaison série interne / bootloader** (`SerialEventHandler.java:58`) | Repli communication | `evse_board_support/CommunicationFault` + `powermeter/CommunicationFault` | Reconnexion & handshake OK |
| **`E:0014`** | *(Rés.)* | Code réservé non émis dans `V01.19.02` | — | `evse_board_support/VendorError` | Réception `E:0000` |
| **`E:0015`** | `S` | **Fuite 6 mA DC (RDC-DD) / échec autotest / arrêt d'urgence** (`PE4`) | **Impulsion 100 ms bobine MX** (disjoncte l'amont), verrouille `State:S` | `ac_rcd/DC` + `ac_rcd/MREC2GroundFailure` *(levés sur `board_support`)* | `E:0000` après réarmement |

Autres défauts levés par le driver :
- `State:N` → `evse_board_support/VentilationNotAvailable`
- `State:Y` non sollicitée (4 défauts consécutifs au boot) → `evse_board_support/PermanentFault`
- `State:Z` (mode banc usine) → `evse_board_support/VendorError`
- Déconnexion lecteur RFID USB `/dev/ttyACM0` (si configuré en `usb_acm` strict) → `auth_token_provider` : `generic/CommunicationFault` (si défini) ou log `ERROR` + reconnexion automatique.

---

## 9. Spécification du comptage Pro (`powermeter`, `dom_powermeter`, `grid_powermeter`)

### 9.1 Priorité 1 : Compteur externe certifié MID RS485 (`ModbusEMA:1`)

Lorsqu'un compteur MID RS485 est détecté (`ModbusEMA:1`, `ModbusDLMA:0`), l'ATmega diffuse chaque seconde (`SerialEventHandler.java:451-547`) :
- `Ener:<Wh_imp>;<Wh_exp>;<varh_imp>;<varh_export>` → **index matériel cumulé exact** (`energy_Wh_import.total`, `energy_Wh_export.total`).
- `Volt:<V1>` *(mono)* ou `<V1>;<V2>;<V3>;<U12>;<U23>;<U31>` *(tri)* → `voltage_V.L1..L3`.
- `Freq:<Hz>` → `frequency_Hz.L1..L3`.
- `MP:<P1>;<Q1>;<S1>` *(mono)* ou `<P1>;<Q1>;<S1>;<P2>;<Q2>;<S2>;<P3>;<Q3>;<S3>` *(tri)* → `power_W` (`L1..L3` + `total`), `VAR` (`L1..L3` + `total`).
- `CCI:<I1>[;<I2>;<I3>]` → `current_A.L1..L3`.

**Séparation étanche T2S vs 2P+T** :
- Le delta d'énergie $\Delta E = E_{\text{MID}}(t_n) - E_{\text{MID}}(t_{n-1})$ est accumulé dans l'index monotone de **`powermeter`** lorsque la borne est en charge T2S (`State:D/E`), et dans **`dom_powermeter`** lorsque la borne est en charge 2P+T (`State:G/H`), garantissant une facturation OCPP distincte par connecteur.

### 9.2 Priorité 2 : Repli sur capteurs internes (`ModbusEMA:0`)

En l'absence de compteur MID RS485 :
- `current_A` depuis `CCI:` (`0.0` hors charge), `voltage_V = nominal_voltage_V` (`230.0 V`, ou `0.0` sur `E:0012`), `frequency_Hz = 50.0 Hz`, $P_{L_k} = V_{\text{nom}} \times I_{L_k}$.
- **Intégration trapézoïdale monotone de `energy_Wh_import.total`** sur `std::chrono::steady_clock` ($\Delta t \le 10\text{ s}$), **jamais remise à zéro entre sessions** pour respecter le calcul différentiel $E_{\text{stop}} - E_{\text{start}}$ d'OCPP/`EvseManager`.

### 9.3 Compteur tête d'installation DLM (`ModbusEMA:1` + `ModbusDLMA:1`)

En mode DLM bâtiment, les trames `MP:` représentent la puissance totale du tableau électrique général et `DLMCI:<I1>;<I2>;<I3>` les courants d'installation : ces grandeurs sont publiées sur le slot dédié **`grid_powermeter`** afin d'alimenter directement le nœud racine de l'`EnergyManager` EVerest.

---

## 10. Architecture interne C++17 des modules (`modules/` & `tests/`)

```text
modules/
├── CMakeLists.txt
├── GreenupPremiumBSP/
│   ├── manifest.yaml
│   ├── CMakeLists.txt
│   ├── GreenupPremiumBSP.hpp / .cpp          # Cycle de vie, orchestration T2S/2P+T/MID/Auth
│   ├── board_support/                        # evse_board_supportImpl (T2S)
│   ├── dom_board_support/                    # evse_board_supportImpl (2P+T)
│   ├── powermeter/                           # powermeterImpl (T2S)
│   ├── dom_powermeter/                       # powermeterImpl (2P+T)
│   ├── grid_powermeter/                      # powermeterImpl (DLM tête d'installation)
│   ├── connector_lock/                       # connector_lockImpl (T2S UnlockConnector)
│   └── driver/                               # Bibliothèque C++17 pure (sans dépendance EVerest)
│       ├── GreenupProtocol.hpp / .cpp        # Commandes RAM (FM:6), parseur State/E/OCPPStatus/MID/CCI
│       ├── GreenupSerialTransport.hpp / .cpp # POSIX termios 115200 8N1, scan Side?, sortie bootloader 0x1B
│       ├── GreenupStateMapper.hpp / .cpp     # Tables A..Z, OCPPStatus, E:0000..0015, Reference -> Caps
│       ├── GreenupEnergyIntegrator.hpp /.cpp # Aiguillage MID RS485 / CCI + intégrateur monotone Wh
│       └── GreenupController.hpp / .cpp      # Supervision thread-safe, file TX, keepalive ping
└── GreenupRfidReader/
    ├── manifest.yaml
    ├── CMakeLists.txt
    ├── GreenupRfidReader.hpp / .cpp          # Cycle de vie EVerest
    ├── token_provider/                       # auth_token_providerImpl
    └── reader/                               # Bibliothèque C++17 pure (100 % testable sous CTest)
        ├── RfidUidCodec.hpp / .cpp           # Normalisation USB hex + décodage Wiegand-34 (inversion LE 4 octets)
        ├── UsbAcmRfidReader.hpp / .cpp       # Lecteur série /dev/ttyACM0 9600 8N1
        └── WiegandGpioReader.hpp / .cpp      # Lecteur Wiegand-34 via libgpiod (BCM GPIO 17/18)
```
