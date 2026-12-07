# Règles de travail — `greenup-everest`

## Environnement d'exécution obligatoire : WSL

- **Toujours travailler dans WSL (`Ubuntu`)** pour toutes les opérations de build, de compilation, de tests, d'outillage EVerest (`cmake`, `ninja`, `edm`, `ev-cli`, `ctest`, `mosquitto`) et d'exécution de scripts Linux.
- Depuis un shell Windows, préfixer les commandes avec `wsl` (ou `wsl bash -c "..."`) en utilisant le chemin monté sous `/mnt/c/...` (par exemple `/mnt/c/Users/rapha/Desktop/Maj borne legrand/retro_ingenierie/legrand/greenup-everest`).
- Ne pas tenter de compiler le code C++17 des drivers EVerest avec des outils Windows natifs (MSVC, MinGW, etc.).

## Contexte technique du projet

- **Positionnement** : Cible **Pro / Tertiaire / Parc d'entreprise / Advenir**, sur **firmware Legrand officiel (`V01.X.X`)** en mode **`FM:6` (OCPP *fail-closed*)**, sans dépendance à un firmware custom (`V00.X.X`).
- **Langage** : C++17 (modules natifs EVerest `GreenupPremiumBSP` et `GreenupRfidReader`).
- **Licence** : Apache 2.0 (`SPDX-License-Identifier: Apache-2.0` sur les nouveaux fichiers sources).
- **Dépôts de référence** (dans le répertoire parent `..`) :
  - `../greenup-heart` : code source 100 % décompilé du firmware ATmega2560 des bornes Legrand Green'up Premium (`V01.19.02`).
  - `../src20` & `../folder_archi` : référence du KitCom Pro officiel Legrand (OCPP 1.6, lecteur RFID USB `/dev/ttyACM0` et Wiegand-34 GPIO, compteur MID RS485, connecteurs T2S / 2P+T, sortie bootloader).
  - `../greenup-link` : documentation bas niveau du protocole série (`docs/LEGRAND_SERIAL_PROTOCOL.md`), machine à états (`docs/STATE_MACHINE.md`) et simulateur (`crates/greenup-simulator`).
- **Plan du projet** : suivre les jalons définis dans `PLAN.md`.
