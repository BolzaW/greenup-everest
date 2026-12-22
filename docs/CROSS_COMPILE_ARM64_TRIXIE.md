# Retour d'expérience — Cross-compilation ARM64 (Debian 13 Trixie) sous WSL

<!-- SPDX-License-Identifier: Apache-2.0 -->

Ce document consigne les **temps réels mesurés**, l'ensemble des **erreurs et pièges rencontrés** lors de la cross-compilation d'`everest-core` et de `greenup-everest` pour **Raspberry Pi 3B+ (Raspberry Pi OS 64-bit / Debian 13 Trixie)** sous WSL2 **sans Docker**, ainsi que les **pistes d'optimisation** pour les prochains builds.

---

## 1. Docker aurait-il été plus rapide ?

**Ça dépend du mode Docker :**

- **Docker `--platform linux/arm64` (émulation QEMU)** — *tel que décrit initialement dans [TEST_PLAN_HIL_058001.md](TEST_PLAN_HIL_058001.md)* : **Non, bien au contraire.** QEMU émule chaque instruction ARM64 du compilateur sur un CPU x86_64, ce qui ralentit une compilation C++ lourde d'un facteur **~5× à 10×**. Sur un Core i5-7300HQ, un build complet `everest-core` sous QEMU prendrait plusieurs heures.
- **Cross-compilation native x86_64 → `aarch64-linux-gnu` (méthode utilisée ici)** : **Beaucoup plus rapide que QEMU**, car `clang-18` et `ninja` tournent nativement en x86_64 dans le système de fichiers WSL (`ext4`, hors `/mnt/c/`).
- **Docker `--platform linux/amd64` avec `debian:trixie` + `g++-aarch64-linux-gnu` (`crossbuild-essential-arm64`)** : **Le meilleur compromis** si Docker est disponible. On garde la vitesse native x86_64 (zéro QEMU), tout en utilisant le compilateur GCC exact et le sysroot Trixie officiel (ce qui évite les patches Clang décrits en section 3).

### Ce qui est incompressible vs ce qui ne l'est pas

Sur un **Intel Core i5-7300HQ** (4 cœurs / 4 threads, mobile 7e gén.) :
- **Temps incompressible (build à froid d'`everest-core` minimal, 779 cibles)** : **~31 min** (`libocpp`, `libiso15118`, `EvseManager`, `OCPPmulti`, etc.).
- **Temps perdu évitable lors de cette session** : **~2 h 50** cumulés à cause de :
  1. la compilation initiale des **2213 cibles** au lieu des **779 cibles** réellement utiles ;
  2. les arrêts/reprises liés à **4 incompatibilités Clang 18 / `-Werror`** dans `everest-core` ;
  3. les reconstructions complètes déclenchées par la modification de headers ou la régénération de `build.ninja`.
- **Recompilation de `greenup-everest` seul** (une fois `everest-core` déjà installé en `arm64`) : **~2 min 22 s** (29 cibles).

---

## 2. Temps de compilation mesurés (session du 22/12/2026)

Machine hôte : Windows + WSL2 `Ubuntu 24.04` (4 vCPU, 9,7 Gio RAM, i5-7300HQ), builds stockés dans `~/checkout/...` et `~/arm64-build/` (`ext4` natif).

| Étape | Cibles | Durée | Résultat |
| :--- | :---: | :---: | :--- |
| Build + `ctest` `greenup-everest` (`x86_64`) | 51 | **2 min 11 s** (+14,5 s tests) | ✅ 50/50 tests passés |
| Sysroot Bookworm `arm64` (102 paquets `.deb`) | — | **22 s** | ℹ️ Remplacé par Trixie |
| Sysroot **Trixie** `arm64` (124 paquets `.deb`) | — | **24 s** | ✅ Prêt (`~/arm64-build/sysroot`) |
| Configure `everest-core` Trixie (tentative 1) | — | **2 min 27 s** | ❌ `ev-cli 0.7.3` < `0.8.1` |
| Configure `everest-core` Trixie (`ev-cli 0.8.1`) | — | **15 s** | ❌ `libevent` / `libpcap` manquants |
| Configure `everest-core` (`-EvseV2G;-PacketSniffer`) | — | **24 s** | ✅ Configuré |
| Build `everest-core` complet (tentative 1) | 2213 | **48 min 56 s** | ❌ `YetiSimulator` à `1319/2213` |
| Build `everest-core` (sans `YetiSimulator`) | 1688 | **58 min 03 s** | ❌ `manager.cpp` à `1000/1688` |
| Build `everest-core` (après patch `manager.cpp`) | 1641 | **57 min 29 s** | ❌ `mdns.cpp` à `994/1641` |
| Configure `everest-core` minimal (8 modules) | — | **19 s** | ❌ `everest::ocpp_conversions` manquant |
| Build `everest-core` minimal (`+libocpp`, `+libcurl`) | 779 | **14 min 36 s** | ❌ `tls_client_socket.hpp` à `299/779` |
| Build `everest-core` minimal (sans `-Werror` sur `everest_io`) | 779 | **16 min 49 s** | ❌ `tls_client_socket.hpp` dans `iso15118` à `504/779` |
| **Build + install `everest-core` minimal final** | **779** | **31 min 27 s** | **✅ Installé** |
| Configure + build `greenup-everest` `arm64` (tentative 1) | 29 | **1 min 35 s** | ❌ `-rpath-link` manquant au link |
| **Build + install `greenup-everest` `arm64` final** | **29** | **2 min 22 s** | **✅ Installé** |
| Empaquetage `everest-greenup-trixie-arm64.tar.gz` | — | **< 10 s** | ✅ 47 Mo → **12 Mo** |

---

## 3. Erreurs et problèmes rencontrés (à ne plus reproduire)

### 3.1 Divergence OS cible : Debian 12 Bookworm vs Debian 13 Trixie
- **Symptôme / Risque** : [TEST_PLAN_HIL_058001.md](TEST_PLAN_HIL_058001.md) ciblait Bookworm (`libboost1.74`, `libgpiod2`, `glibc 2.36`). Le Raspberry Pi tourne en réalité sous **Debian 13 Trixie** (`libboost1.83`, `libgpiod3` v2, `glibc 2.41`, transition `t64` : `libssl3t64`, `libcurl4t64`).
- **Règle** : toujours vérifier `/etc/os-release` sur le Pi cible **avant** de construire le sysroot.
- **Piège `usrmerge` sous Trixie** : l'extraction manuelle de `.deb` via `dpkg-deb -x` ne crée pas le lien symbolique `/lib -> usr/lib`. Le linker échoue avec :
  ```text
  cannot find /lib/aarch64-linux-gnu/libm.so.6 inside .../sysroot
  ```
  **Correctif obligatoire** :
  ```bash
  ln -sfn usr/lib "$SYSROOT/lib"
  ```

### 3.2 `sudo` non disponible / `g++-aarch64-linux-gnu` absent
- `gcc-aarch64-linux-gnu`, `binutils-aarch64-linux-gnu` et `clang-18` étaient déjà présents dans WSL, mais pas `g++-aarch64-linux-gnu`.
- Le contournement via `clang++-18 --target=aarch64-linux-gnu --sysroot=... -fuse-ld=/usr/bin/aarch64-linux-gnu-ld` fonctionne **sans `sudo`**, mais expose aux divergences Clang vs GCC ci-dessous.

### 3.3 Mauvaise version d'`ev-cli` dans le `PATH`
- **Erreur** : `ev-cli version 0.8.1 or higher is required. However your ev-cli version is '0.7.3'`.
- **Cause** : `~/.venvs/everest/bin/ev-cli` était en `0.7.3`, alors que `~/checkout/everest-workspace/everest-core/build/venv/bin/ev-cli` est en **`0.8.1`**.
- **Correctif** : placer le `venv/bin` d'`everest-core` en tête de `PATH` et passer explicitement `-DEV_CLI=.../ev-cli`.

### 3.4 Compilation de modules inutiles & dépendances implicites
- Sans filtre, `everest-core` compile **2213 cibles** (`API`, `BringUp`, `EV`, `HardwareDrivers`, `Simulation`, `OCPP201`, `libnfc-nci`, `ftxui`, etc.).
- Les configs `config/config-greenup-pro-*.yaml` n'utilisent que **8 modules** `everest-core` :
  `Auth;EnergyManager;EnergyNode;EvseManager;EvseSecurity;OCPPmulti;PersistentStore;System`.
- **Piège** : activer `EVEREST_INCLUDE_MODULES` seul désactive automatiquement `libocpp` et `libcurl` (`everest::ocpp_conversions` introuvable).
- **Correctif** : toujours combiner avec :
  ```cmake
  -DEVEREST_BUILD_APPLICATIONS=OFF
  -DEVEREST_BUILD_MODULE_EEBUS=OFF
  -DEVEREST_DEPENDENCY_ENABLED_LIBOCPP=ON
  -DEVEREST_DEPENDENCY_ENABLED_LIBCURL=ON
  -DEVEREST_INCLUDE_MODULES="Auth;EnergyManager;EnergyNode;EvseManager;EvseSecurity;OCPPmulti;PersistentStore;System"
  ```
- De même, exclure `EvseV2G` et `PacketSniffer` évite d'avoir à ajouter `libevent-dev` et `libpcap-dev` au sysroot.

### 3.5 Incompatibilités Clang 18 / `-Werror` dans `everest-core`
`everest-core` est principalement validé sous GCC. Sous `clang++-18`, **4 points** ont bloqué le build (à ne plus subir si on utilise GCC `g++-aarch64-linux-gnu`) :

1. **`YetiSimulator` (`modules/Simulation/.../evse_board_supportImpl.cpp`)** : erreur `-Wc++11-narrowing` (`double` → `float` dans une *initializer list*). Évité en excluant le module.
2. **`lib/everest/framework/src/manager.cpp`** : ambiguïté entre `namespace Everest` et `class Everest::Everest`.
   - **Correctif local appliqué** : préfixer `Everest::api`, `Everest::config` et `Everest::ManagerConfig` par `::Everest::`.
3. **`lib/everest/io/src/mdns/mdns.cpp`** : Clang définit `__GNUC__=4` (`< 12`), ce qui active `#pragma GCC diagnostic ignored "-Wstringop-overread"` et échoue sous `-Werror` (`-Wunknown-warning-option`).
   - **Correctif local appliqué** : entourer le pragma avec `#if defined(__GNUC__) && !defined(__clang__)`.
4. **`lib/everest/io/include/everest/io/tls/tls_client_socket.hpp`** : `-Wdefaulted-function-deleted` sur le move constructor / move assignment (car `m_tcp` contient un `unique_fd`), déclenché sous `-Werror` dans `everest_io` **et** dans `iso15118`.
   - **Correctif local appliqué** : passer `= default;` à `= delete;` sur ces deux déclarations (et `-Werror` commenté dans `lib/everest/io/src/CMakeLists.txt`).

> [!NOTE]
> Ces 4 correctifs ont été appliqués uniquement dans le checkout local `~/checkout/everest-workspace/everest-core`. Ils seront inutiles si vous cross-compilez avec `g++-aarch64-linux-gnu`.

### 3.6 Cross-compilation CMake de `greenup-everest`
Deux réglages obligatoires dans le toolchain / commande CMake :
1. **`set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE BOTH)`** : avec `ONLY`, CMake réécrit `PATHS "${EVEREST_CORE_DIST_DIR}"` dans le sysroot et ne trouve pas `dist/lib/cmake/fmt/fmt-config.cmake`.
2. **`-Wl,-rpath-link,$DIST/lib`** dans `CMAKE_EXE_LINKER_FLAGS` et `CMAKE_SHARED_LINKER_FLAGS` : sinon `aarch64-linux-gnu-ld` ne résout pas les dépendances transitives de `libframework.so` (`libeverest_io.so`, `libdate-tz.so`).

### 3.7 Pièges PowerShell 5.1 → WSL & relances Ninja
- **PowerShell 5.1** : `&&` / `||` ne fonctionnent pas, et les variables `$PATH` / `$HOME` ainsi que `\n` dans `wsl bash -c "..."` sont interprétés par PowerShell.
  - **Règle** : toujours écrire un script `.sh` dédié (ou `.py`) et l'exécuter via `wsl bash /mnt/c/.../script.sh`.
- **Relances Ninja longues** : une fois `everest-core/build-arm64` reconfiguré avec `cmake -S ...` ou un header commun (`tls_client_socket.hpp`) modifié, Ninja a relancé la quasi-totalité des cibles (`1/1641`, `1/779`). Penser à activer **`ccache`** et à éviter de modifier un header commun en cours de route.

### 3.8 Paquets runtime Trixie (et non Bookworm)
Sur le Raspberry Pi 3B+ sous **Debian 13 Trixie** :
```bash
sudo apt update && sudo apt install -y \
  mosquitto libboost-filesystem1.83.0 libboost-log1.83.0 \
  libboost-program-options1.83.0 libboost-thread1.83.0 \
  libgpiod3 libssl3t64 libsqlite3-0 libcurl4t64
```

### 3.9 Dépôt Git (`git fetch` SSH bloqué dans WSL)
- `git fetch origin` via SSH (`git@github.com:...`) a bloqué en attente d'authentification (`Permission denied (publickey)` en mode `BatchMode`).
- Le fetch en HTTPS (`https://github.com/BolzaW/greenup-everest.git`) a fonctionné immédiatement.

---

## 4. Pistes pour compiler beaucoup plus vite la prochaine fois

| Piste | Gain estimé | Détail |
| :--- | :---: | :--- |
| **Compiler sur le serveur Intel Core i3-14100** | **~3× à 4×** | 4P/8T Raptor Lake (~4,7 GHz) vs i5-7300HQ mobile 4C/4T (~3,1–3,5 GHz). Build minimal estimé à **~8–10 min** (encore mieux sous Linux natif). |
| **Filtrer `EVEREST_INCLUDE_MODULES` dès le départ** | **~3×** | `779` cibles au lieu de `2213`. |
| **Utiliser `g++-aarch64-linux-gnu` dans un conteneur `debian:trixie` (`linux/amd64`)** *(ou en WSL avec `sudo apt install g++-aarch64-linux-gnu`)* | **Élimine ~2 h d'échecs/patches** | Compilateur officiel aligné avec la CI `everest-core`, zéro erreur Clang 18 / `-Werror`, et pas de QEMU. |
| **Activer `ccache`** (`-DCMAKE_C_COMPILER_LAUNCHER=ccache -DCMAKE_CXX_COMPILER_LAUNCHER=ccache`) | **~10× à 30×** sur rebuilds | Une reconfiguration CMake ou un changement de flag ne fait plus repartir à zéro. |
| **Conserver `everest-core/build-arm64/dist` intact** | **Rebuilds en ~2 min** | Pour tout changement dans `greenup-everest` uniquement, seul `greenup-everest` (`29` cibles) est recompilé et réinstallé dans `dist/`. |
| **Désactiver `libiso15118` si non requis** | **~20–30 %** | Vérifier si `EvseManager` accepte la désactivation de `EVEREST_DEPENDENCY_ENABLED_LIBISO15118` dans cette version d'`everest-core` (non testé ici). |
| **Exporter `CPM_SOURCE_CACHE=$HOME/.cache/CPM`** | Évite les téléchargements | Déjà exploité sur ce build. |
| **Utiliser `mold` ou `lld`** (au lieu de `ld.bfd`) | Gain au link | Accélère la phase finale de liaison des exécutables (`manager`, `OCPPmulti`, `EvseManager`). |
| **Lancer la compilation directement via `-j$(nproc)`** | Optimise l'i3-14100 | Sur le serveur 8 threads, `-j8` (ou `-j6` si RAM < 8 Go) au lieu de `-j4`. |

---

## 5. Artefacts produits lors de cette session

- **Sysroot Debian 13 Trixie `arm64`** : `~/arm64-build/sysroot` (124 paquets `.deb` en cache dans `~/arm64-build/debs-trixie`).
- **Build & `dist/` `everest-core` `arm64`** : `~/checkout/everest-workspace/everest-core/build-arm64/dist` (`47 Mo`).
- **Build `greenup-everest` `arm64`** : `~/arm64-build/greenup-everest-build` (installé dans le même `dist/`).
- **Archive de déploiement prête pour le Pi** : `~/arm64-build/everest-greenup-trixie-arm64.tar.gz` (**`12 Mo`**).
- **Vérification ELF** : `manager`, `GreenupPremiumBSP`, `GreenupRfidReader`, `OCPPmulti` et `EvseManager` confirmés `ELF 64-bit LSB pie executable, ARM aarch64`, liés à `libboost_*.so.1.83.0` et `libgpiod.so.3`, avec `RUNPATH` relatif `$ORIGIN/../../../lib`.
