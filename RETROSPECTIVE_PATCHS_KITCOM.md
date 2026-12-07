# Rétrospective — Analyse a posteriori des 13 patchs Java du KitCom Legrand (`V01.17.27` & `V02.01.14`)

> **Contexte :** En août–septembre 2026, avant la création de `greenup-link` et de `greenup-everest`, une série de 13 patchs cumulatifs (`patched` → `patched13`) a été appliquée sur le démon Java officiel `SoftwareCommunication-V01;17;27.jar` du Kit de Communication Legrand (`0 590 56`) pour le rendre compatible avec **EVCC** (OCPP 1.6J) sur une borne mono-connecteur (`0 580 01`) dépourvue de lecteur RFID (`0 590 59`).
>
> Avec la décompilation complète du firmware ATmega2560 (`../greenup-heart`), la cartographie du protocole série (`../greenup-link/docs/`) et l'analyse du JAR **Gen2** (`../src20`, `SoftwareCommunication-V02;01;14.jar`), il devient possible de relire toute l'histoire de ces 13 patchs — et d'en tirer des leçons directes pour `greenup-everest`.

---

## 1. La révélation du rétroviseur : l'effet domino du Patch 1 (`RFID`)

Lors des travaux initiaux de septembre 2026 ([`../docs/CHANGELOG.md`](../docs/CHANGELOG.md)), le **Patch 1 (`patched`)** avait neutralisé `ocpp/InitManagement.checkAndActiveRFID(boolean)` parce que le forçage de `Com.csv` (lignes 2 et 4 à `1`) provoquait des exceptions en rafale en l'absence de lecteur RFID sur `/dev/ttyACM0`.

La lecture croisée de `../src17` et `../greenup-heart` révèle aujourd'hui ce que le code Legrand faisait réellement des deux côtés du port série :

### 1.1 Pourquoi le Java plantait sans lecteur RFID physique

Dans `../src17/rfid/RFIDThread.java` (lignes 28–30), tant que `RFIDActivation` vaut `true`, la boucle appelle toutes les 100 ms `RFIDVariables.getSerialManagement().checkSerialConnection()`, qui délègue à `activeRFIDReaderNewVersion()` (`../src17/rfid/SerialManagement.java`, lignes 51–65) :

```java
if (!RFIDThread.RFIDVariables.getSerialPortRFID().isOpen()) {
```

Or `getSerialPortRFID()` est `null` lorsqu'aucun lecteur USB n'est détecté. Le code ne vérifie jamais `!= null` : le thread RFID lève une `NullPointerException` en boucle (10 fois/seconde), simplement attrapée et journalisée par le `catch (Exception)`.

### 1.2 Pourquoi `RFIDE:1` et `RFIDUM:1` sont indispensables au mode OCPP (`FM:6`) de l'ATmega

Dans le firmware ATmega2560 (`../greenup-heart/src/board_setup.cpp`, lignes 528–531), lorsque la borne démarre en mode OCPP (`op_mode == 5`, soit `FM:6`), le microcontrôleur initialise lui-même :

```cpp
g_ocpp_mode_0dab = 1;
g_rfid_enabled_0d91 = 1;     // équivalent RFIDE:1
g_rfid_online_0c69 = 1;      // équivalent RFIDUM:1
g_rfid_auth_state_02f8 = 2;  // repos (Idle)
```

Legrand n'a pas conçu le protocole série OCPP indépendamment du RFID : **l'ATmega réutilise la machine d'états RFID comme verrou d'autorisation du mode `FM:6`** :

1. **Branchement T2S en `FM:6` (`g_rfid_enabled_0d91 == 1`)** : dans `../greenup-heart/src/charge_state_a.cpp` (lignes 317 et 427–441), comme `g_rfid_auth_state_02f8` vaut `2` (et non `1`), l'ATmega **reste en `State:A`**, ne verrouille pas la prise et émet spontanément `OCPPStatus:Preparing-T2S` (ou `Preparing-DOM`).
2. **Autorisation distante (`RemoteStartTransaction` / `Authorize`)** : côté Java, `AuthorizeCharge.authoriseCharge()` (`../src17/ocpp/ocpp1x/authorize/Shared/AuthorizeCharge.java`, lignes 22–24) renseigne `lastIdAuthorize` puis envoie **`RFIDA:1`** à la carte.
3. **Passage en `State:B` et attente d'identifiant** : en recevant `RFIDA:1`, `charge_state_a.cpp` (lignes 319–322) émet `State:B` et entre dans `WAIT_FOR_BADGE()` (fenêtre de 30 s quand `g_ocpp_mode_0dab == 1`).
4. **Démarrage de transaction** : le Java voit `State:B` alors que son statut interne vaut déjà `Preparing` et que `lastIdAuthorize` est déjà renseigné. `StartTransactionManagment` envoie `StartTransaction` au CSMS, et à la réception du `StartTransactionConf(Accepted)`, `startTransactionPushInfoSide()` (`../src17/ocpp/ocpp1x/starttransaction/StartTransactionManagment.java`, ligne 377) envoie **`RFIDId:<tagId>`** à l'ATmega.
5. **Verrouillage et charge** : `supervisor_commands.cpp` (ligne 1316) passe `g_badge_accepted_0d8d = 1` à la réception de `RFIDId:<hex>`, ce qui fait sortir `WAIT_FOR_BADGE()`, verrouille la prise T2S et lance la session de charge.
6. **Fin de charge / arrêt** : `FinishChargebyStopTransactionorTimeOutConnectionManagement.stopChargePoint()` (`../src17/ocpp/ocpp1x/endtransaction/FinishChargebyStopTransactionorTimeOutConnectionManagement.java`, ligne 52) envoie **`RFIDA:3`** pour clôturer côté ATmega et revenir en `State:A`, déclenchant l'émission spontanée de `OCPPStatus:Available` (`charge_state_a.cpp`, lignes 445–467).

### 1.3 La cascade de 6 patchs déclenchée par `RFIDENOK`

En neutralisant `checkAndActiveRFID()` dans `patched`, le Java laissait `Com.csv` ligne 2 à `0` et envoyait `RFIDENOK` (`g_rfid_enabled_0d91 = 0`). La carte sortait du protocole nominal `FM:6` de l'ATmega, ce qui a directement provoqué la moitié des blocages résolus ensuite en Java :

| Patch (`CHANGELOG.md`) | Symptôme observé sur borne | Cause réelle dans le firmware ATmega (`greenup-heart`) |
|---|---|---|
| **`patched5` (Patch C v2)** & **`patched6` (Patch C v3)** | Au branchement, la carte passe aussitôt en `State:B` et répond `OCPPStatus:SuspendedEVSE` à `OCPPPS?`, sans jamais émettre `Preparing`. | Dans `charge_state_a.cpp:317`, la condition `!g_rfid_enabled_0d91` contourne l'attente `State:A` et bascule immédiatement en `State:B`. L'émission de `OCPPStatus:Preparing-T2S` (L.428) exige `g_rfid_enabled_0d91 == 1` ; une fois en `State:B`, `OCPPPS?` retourne en dur `SuspendedEVSE` (`supervisor_commands.cpp:475`). |
| **`patched7` — volet D1 (`idTag` vide)** | Course entre `StartTransaction` et `RemoteStartTransaction` : le Java émet `StartTransaction` avec `"idTag":""` 61 ms après `Preparing`. | En passant en `State:B` dès le branchement (avant `RFIDA:1`), l'ATmega déclenchait `stateThatShouldStartTransaction` avant que `AuthorizeCharge` n'ait écrit `lastIdAuthorize`. |
| **`patched8` (`recoverStaleSessionState`)** | Au débranchement, la carte ne renvoyait pas `OCPPStatus:Available`, laissant `transactionId` et le statut bloqués pour la session suivante. | L'émission spontanée de `OCPPStatus:Available` au retour en `State:A` (`charge_state_a.cpp:445-467`) est elle aussi conditionnée par `g_rfid_enabled_0d91 && g_rfid_online_0c69 && g_ocpp_mode_0dab`. |
| **`patched11` (reprise depuis `SuspendedEV`)** | Après arrêt de la transaction en `State:I`, la carte ne revenait pas en `State:A` et repartait de `I → B`, empêchant un nouveau `StartTransaction`. | À l'arrêt, Java envoie `RFIDA:3`, mais `charge_stop_t2s_finish()` (`charge_stop.cpp:229`) exécute `if (!g_rfid_enabled_0d91 \|\| g_rfid_auth_state_02f8 == 1) return;` — avec `RFIDE:0`, la clôture côté ATmega court-circuitait et maintenait l'état courant. |
| **`patched12` (`OCPPPAC: 1` en `Available`)** | La trame `OCPPPAC:1` arrivait alors que le statut interne Java valait encore `"Available"`. | Conséquence directe de l'absence de `OCPPStatus:Preparing-T2S` en `State:A`. |

> **Le « et si » de l'analyse :** Si `checkAndActiveRFID()` avait été conservé (`RFIDE:1` / `RFIDUM:1`) en ajoutant simplement une garde `if (RFIDThread.RFIDVariables.getSerialPortRFID() != null)` dans `rfid/SerialManagement.java` pour stopper les `NullPointerException`, **les patchs 1, 5, 6, 7-D1, 8, 11 et 12 n'auraient pas eu lieu d'être**.

---

## 2. Les bugs structurels purs du client Java (indépendants du RFID)

Même avec `RFIDE:1` intact, le JAR officiel Legrand restait inutilisable avec EVCC à cause de défauts purement logiciels dans sa couche OCPP :

### 2.1 Démarrage sur borne mono-connecteur & statut initial (`patched2`)
- **Bug A (`StatusNotificationInitManagement.statusNotificationInit`, `src17` L.87 / `src20` L.86) :** La condition finale exige `isStatusNotificationConnectorDOMInit()` et `isStatusNotificationConnectorEVInit()` sur `ComPort2USB` sans garde `!GeneralVariable.isTwoSide()`. Sur toute borne mono-connecteur (`0 580 01`), `isStatusNotification()` reste bloqué à `false`.
- **Bug B (`occupiedEVplugChargePointState`, `src17` L.186–190 / `src20` L.181–189) :** Au boot avec véhicule déjà branché, la méthode envoie le statut interne non initialisé (`"Available"`) sans tenir compte de l'état de la carte.
- **Bug bonus découvert à la relecture (`idleChargePointState`, `src17` L.147–160 / `src20` L.142–155) :** Même avec `RFIDE:1`, si la carte répond `OCPPStatus:Preparing-T2S` au démarrage, le code exécute `setStatus("Preparing")` à la ligne 149 (`src20` L.144) puis teste immédiatement `getStatus().contains("T2S")` et `.contains("DOM")` aux lignes 150 et 156 (`src20` L.145 et 151) — deux conditions devenues **toujours fausses** après l'écrasement.

### 2.2 Smart Charging & chaîne NTP (`patched3`)
- **`SmartChargingManagement.clearExpiredProfiles` (`src17` / `src20` L.105–120) :** EVCC n'envoie pas le champ optionnel `duration` dans `SetChargingProfile`. Désérialisé en `int` Java à `0`, `clearExpiredProfiles` calcule `startSchedule + 0 s` et supprime immédiatement les profils EVCC dès leur réception (< 60 ms), contrairement à `ProfilesManager.canAbsoluteScheduleExecute()` qui vérifie `duration != 0`.
- **`TimeManagement.tryDateParse` (`src20` L.93–98) :** Le `DateTimeFormatterBuilder` avec toutes les sections optionnelles fait échouer `ZonedDateTime.parse(...)` par exception au lieu de rendre `null`, rendant `tryDateParseGMT()` inatteignable.
- **`NTPSynchronisation.clockSynchronisationNTPProcessResponse` (`src20` L.64–85) :** Enchaîne un aller-retour sur format `yyyy:MM:dd:HH:mm:ss` illisible par `timeParseFormatString` et appelle `Runtime.exec("sudo date -s '...'")` (découpage naïf sur les espaces, dépendance à la locale).

### 2.3 Deadlocks WebSocket & `CallError` (`patched7` D2 & `patched10`)
- **`MessageHandlerImpl1x.errorManagmentMessage` (`src17` / `src20` L.282–297) :** Lorsqu'un CSMS renvoie un `CallError` (`[4,...]`) sur un `StartTransaction` ou `StopTransaction` en ligne (`!isBooleanMessageToSendAfterOffLinePeriod()`), ni `REQAvailable` ni `CONFAvailable` ne sont libérés. Le thread d'envoi reste bloqué jusqu'à expiration des tentatives, ferme la WebSocket, passe le message en file hors-ligne et le rejoue en boucle à la reconnexion.
- **`WebsocketClientEndpoint.onClose` (`src20` L.127–130) :** À la coupure réseau ou au redémarrage d'EVCC, `onClose` ne réinitialise pas `setCONFAvailable(true)` et `setREQAvailable(true)`. Si un jeton était pris au moment de la coupure, toutes les requêtes entrantes du CSMS (`TriggerMessage`, `RemoteStartTransaction`, etc.) sont silencieusement ignorées après reconnexion.

### 2.4 Outillage, logs & maintenance (`patched4`, `patched9`, `patched13`)
- **`Shared/Logger` (`src17` / `src20`) :** `InitIf()` réimpose `Configuration.LOG_LEVEL` (`INFO`) à chaque appel (`patched4` ajoute le pilotage à chaud via `LogLevel.txt`). De plus, `doCleanOldLogs()` (`src17` L.168–215 / `src20` L.137–179) itère directement sur `listFiles()` sans vérifier `!= null` (`patched13`), provoquant une `NullPointerException` qui interrompt le nettoyage dès qu'un répertoire attendu n'existe pas.
- **Verbosité (`patched9`, `patched13`) :** `CommonMethod` et les classes de com journalisaient ~56 000 à 125 000 lignes `INFO`/jour (notamment les cycles `TriggerMessage(MeterValues)` toutes les 10 s et les `pong` toutes les 3 min).

---

## 3. Comparatif `src17` (`V01.17.27`, Gen1) vs `src20` (`V02.01.14`, Gen2)

L'inspection directe des sources décompilées de **Gen2 (`V02.01.14`, compilée le 09/07/2026)** dans `../src20` confirme que **Legrand n'a corrigé aucun de ces bugs** malgré la refonte système majeure (LUKS `/etc/kitcom/conf`, Argon2id, RMI, SDK Azure Blob Storage portant le JAR de 5,7 Mo à 26,2 Mo) :

| Bug identifié | `src17` (`V01.17.27`) | `src20` (`V02.01.14`) | Référence vérifiée dans `../src20` |
|---|---|---|---|
| NPE `SerialManagement` sans lecteur RFID USB | Présent | **Non corrigé** | `rfid/SerialManagement.java:54` (`getSerialPortRFID().isOpen()` sans test `null`) |
| Forçage RFID au démarrage OCPP | Présent | **Non corrigé** + **régression** | `ocpp/InitManagement.java:91-110` ; `initOCPPStatusNotificationFile()` (L.74-77) pointe encore vers `/home/pi/Desktop/Java/` au lieu de `/etc/kitcom/` |
| Mono-connecteur bloqué (`isTwoSide()`) + bug `Preparing-T2S` | Présent | **Non corrigé** | `ocpp/ocpp1x/status/StatusNotificationInitManagement.java:86, 144-155` |
| Purge des profils SmartCharging sans `duration` | Présent | **Non corrigé** | `ocpp/ocpp1x/smartcharging/SmartChargingManagement.java:105-120` |
| `tryDateParse()` lève au lieu de rendre `null` | Présent | **Non corrigé** | `ocpp/ocpp1x/shared/time/TimeManagement.java:93-98` |
| Crash NTP `clockSynchronisationNTPProcessResponse` | Présent | **Non corrigé** | `Main/NTPSynchronisation.java:64-85` |
| `CallError` sans libération `REQAvailable` | Présent | **Non corrigé** | `ocpp/ocpp1x/messagereception/MessageHandlerImpl1x.java:282-297` |
| Deadlock jetons `CONFAvailable`/`REQAvailable` dans `onClose` | *(corrigé dans `src17` L.146-147 par Patch 10)* | **Non corrigé** | `ocpp/websocket/WebsocketClientEndpoint.java:127-130` |
| `PlugAndChargeManagement` refuse `"Available"` | Présent | **Non corrigé** | `ocpp/ocpp1x/plugandcharge/PlugAndChargeManagement.java:59` |
| NPE `listFiles()` dans `doCleanOldLogs()` | Présent | **Non corrigé** | `Shared/Logger.java:137-179` & `Shared/SecurityLogger.java:110-120` |

> **Rappel sécurité (`../docs/ANALYSE_KITCOM_V02_01_14.md`) :** En `V02.01.14`, le servlet `/Upload_ZIPfile` lance toujours le thread de mise à jour avant de vérifier la session, et le nouveau calcul de digest `Version.txt` (`genCertDigest()`) appelle `MessageDigest.digest(byte[])` avant `digestToString()` (qui rappelle `digest()` sur un état réinitialisé), comparant de fait l'empreinte à `SHA-512("")`.

---

## 4. Enseignements directs pour `greenup-everest`

Contrairement à `greenup-link` (qui pilote l'ATmega en `FM:1`/`FM:2` via `FM2` + `DOK`/`DNOK` + `CC:`), **`greenup-everest` cible explicitement le mode matériel `FM:6` (*fail-closed*)** avec support optionnel du lecteur RFID (`GreenupRfidReader`) — voir [`README.md`](README.md). Cette rétrospective met en évidence les invariants critiques à respecter côté `GreenupPremiumBSP` :

1. **En `FM:6`, ne pas désactiver `RFIDE` sans le vouloir :**
   - `FM:6` arme automatiquement `g_rfid_enabled_0d91 = 1` et `g_rfid_online_0c69 = 1` sur l'ATmega.
   - Avec `RFIDE:1` actif, la borne reste en `State:A` au branchement, garde le câble déverrouillé et émet `OCPPStatus:Preparing-T2S` / `Preparing-DOM` jusqu'à réception de `RFIDA:1` puis `RFIDId:<hex>`.
   - Si une configuration `greenup-everest` tourne **sans lecteur RFID physique** (mode *Plug & Charge* ou démarrage distant OCPP uniquement), le driver C++ devra soit piloter explicitement la séquence `RFIDA:1` → `RFIDId:<tag>` → `RFIDA:3` en `FM:6`, soit basculer volontairement vers `RFIDENOK` (ou `FM:1`/`FM:2` + `CAUOK`/`CAUNOK`) en assumant la perte de l'attente en `State:A` et de la séquence `Preparing-T2S` de l'ATmega.
2. **Ne jamais réutiliser le hack `StatusOCPPManagment` ni `OCPPPS?` en boucle :**
   - En `State:B`/`F`/`J`, `OCPPPS?` retourne `SuspendedEVSE` en dur dans le firmware officiel (`supervisor_commands.cpp:475`), et non `Preparing`. La traduction d'état doit s'appuyer sur `State:A..Z` + l'état interne de session EVerest.
3. **Rester vigilant sur les deux cas d'arrêt (`RFIDA:3` vs `CAUNOK`/`Unlock`) :**
   - En fin de charge sous `RFIDE:1`, l'ATmega attend la séquence complète de clôture (`RFIDA:3` / débranchement) pour revenir proprement en `State:A` et réinitialiser `g_badge_accepted_0d8d` et `g_rfid_auth_state_02f8 = 2`.
4. **Conserver l'autonomie sécurité de l'ATmega :**
   - Le remplacement intégral du démon Java par EVerest (C++17) élimine d'un bloc le bus CSV par polling, la NPE `ttyACM0`, les deadlocks OCPP 1.6J maison, et les failles de mise à jour du KitCom, tout en préservant l'ATmega2560 et ses sécurités matérielles intactes.
