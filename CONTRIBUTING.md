# Contributing to `greenup-everest`

<!-- SPDX-License-Identifier: Apache-2.0 -->

Contributions, bug reports, and real-world Hardware-in-the-Loop (HIL) test reports are very welcome!

## Ways to Contribute

1. **Test on real hardware (HIL)**:
   If you own a three-phase (`0 580 02`, `0 590 02`, …), domestic 2P+T (`0 580 04`, Metal Pro 1-point), dual-point Metal Pro, physical RFID reader (V01 Wiegand-34 / V02 USB), or external RS485 MID/DLM meter, open an issue using the **Hardware Compatibility Report (HIL)** template.
2. **Report bugs or suggest improvements**:
   Open a GitHub issue with logs, your station reference/firmware, and steps to reproduce.
3. **Submit Pull Requests**:
   Fork the repository, create a focused branch, add/update tests, and open a PR against `main`.

## Development & Verification Checklist

Before opening a pull request, please verify locally:

```bash
# 1. Build and run C++ unit & PTY simulator tests
cmake -S . -B build -G Ninja \
  -DEVEREST_CORE_DIST_DIR=/path/to/everest-core/build/dist \
  -DEV_CLI=/path/to/everest-core/build/venv/bin/ev-cli
cmake --build build -j$(nproc)
ctest --test-dir build --output-on-failure

# 2. Check C++ formatting (clang-format)
find modules tools tests -type f \( -name '*.cpp' -o -name '*.hpp' \) \
  -exec clang-format --dry-run --Werror {} +

# 3. Run full-stack E2E tests (when everest-core + mosquitto are available)
cmake --install build --prefix /path/to/everest-core/build/dist
EVEREST_CORE_DIST_DIR=/path/to/everest-core/build/dist \
GREENUP_FM6_SIM_BIN="$PWD/build/tools/greenup-fm6-sim/greenup-fm6-sim" \
  python3 -m unittest discover -s tests/e2e -p 'test_*.py' -v
```

## Coding & Licensing Guidelines

- Keep `libgreenup_driver` and `libgreenup_rfid_reader` free of EVerest runtime dependencies so they remain fast to unit-test standalone.
- Maintain **zero EEPROM writes during normal charging sessions** in `FM:6` (RAM-only runtime control; EEPROM provisioning only on startup mismatch).
- Include `// SPDX-License-Identifier: Apache-2.0` (or `# SPDX-License-Identifier: Apache-2.0`) headers in new source and configuration files.
- All contributions are licensed under the [Apache License, Version 2.0](LICENSE). Signing commits with `git commit -s` (DCO) is appreciated.
