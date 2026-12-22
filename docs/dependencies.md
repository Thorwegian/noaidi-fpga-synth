# External dependencies

Copyright © 2026 Thor H. Linløkken <thj@thj.no>
License: CERN-OHL-S v2

Install these on every machine that builds or drives the board. Apart from
the CAD suite (`make tools`) and the tomlc17 submodule, the repository does
not fetch them.

- **[OSS CAD Suite](https://github.com/yosyshq/oss-cad-suite-build)**
  — yosys / nextpnr-himbaechel / gowin_pack / openFPGALoader /
  Verilator, pinned in `tools/oss-cad-suite.version` so every machine
  builds with the same tools: `make tools` fetches that release into
  `.tools/` (gitignored, checksum verified; the gateware targets prefer it
  and fall back to `/opt/oss-cad-suite`, or set `CAD_SUITE`).
  `make tools-check` looks for a newer release, `make tools-upgrade` pins
  it (then re-run `make sim` and a placement sweep (`tools/lab/placement_sweep.sh`), and re-check `PLACER_BETA` in `rtl/Makefile`:
  the place-and-route result belongs to the tool version). The bitstream
  itself is written by the `gowin_pack` of a second, newer release pinned
  in `tools/oss-cad-suite-pack.version` (fetched by the same `make tools`
  into `.tools/oss-cad-suite-pack`, or set `PACK_SUITE`): its Apicula
  ties off unused wires in the logic tiles, which the board needs at
  73.728 MHz, while its nextpnr cannot place the design
  (`docs/gowin_oss_notes.md`). The place-and-route itself runs on the
  project's **nextpnr fork** ([HermesOracle/nextpnr](https://github.com/HermesOracle/nextpnr)),
  pinned by commit in `tools/nextpnr.version` and built from source by the
  same `make tools` into `.tools/nextpnr` (`scripts/nextpnr.sh`; needs
  cmake, g++, Boost, Eigen3 and python3-dev, for the Python hooks the
  path walks use): it times the DSP cells, the block RAM's
  port B address and the LUT1..3 cells the suite's nextpnr leaves untimed,
  which is the difference between a report of 119 MHz on a bitstream the
  chip runs to 82 and a report of 72 to 82 on one it runs to 110, and it
  keeps a MULT18X18 out of a MULTALU36X18's DSP macro, the cause of the
  seed-dependent router failures. Without the
  fork the gateware targets fall back to the suite's nextpnr (or set
  `NEXTPNR`). The simulations need
  Verilator 5 with `--timing` and a C++20 compiler (clang, or gcc 10+);
  tested with Verilator 5.053
- **Gowin's simulation models** for `make sim`: only
  `IDE/simlib/gw2a/prim_sim.v` from Gowin EDA, pointed to by `GOWIN_SIM`
  (default `/opt/gowin-eda/IDE/simlib/gw2a/prim_sim.v`)
- **ESP-IDF v6** for the ESP32-S3 firmware
- **Python 3** with **NumPy** for the LUT/boot-image generators
  (`scripts/`); the lab tools (`tools/lab`) also need **Matplotlib**,
  **pySerial**, for the BLE checks and the O.S.C. runner **alsa-midi**
  (`pip install alsa-midi`), and, for the audio checks, **Essentia**
  (those in a virtual environment of your own; the tools are run with that
  environment's Python)
- **clang-format 18**, installed system-wide: `apt install clang-format-18`
  (Ubuntu 24.04 and 26.04 both carry it). `make fw`, `fw-test` and
  `csp-test` run `make format-check` first, and it fails the build on any
  unformatted source, a missing clang-format, or another major version
  (which formats some constructs differently). The Makefile runs
  `clang-format-18` by name (`CLANG_FORMAT=` overrides it). Our C and C++
  follow the Java Code Conventions, set out in `.clang-format`
- **Node.js** with `npm install --no-save mermaid jsdom` in the repository's
  root, for `tools/docs/mermaid_check.mjs` (parses the Mermaid graphs in the
  docs before a commit)
- **The tomlc17 submodule** — `app/lib/tomlc17` is the TOML parser the
  firmware links ([cktan/tomlc17](https://github.com/cktan/tomlc17)),
  vendored as a git submodule. Clone with `--recurse-submodules`, or
  after a plain clone run `git submodule update --init`; `make fw` needs
  its headers and fails without it.

**Never source `export.sh` by hand.** `tools/esp_idf.sh` finds ESP-IDF
itself — `idf.py` on the `PATH` if the shell is activated, otherwise the
newest Espressif activation script under `$IDF_TOOLS_PATH` or
`~/.espressif/tools`, `$IDF_PATH/export.sh`, or the newest checkout under
`~/.espressif/v*/esp-idf` or `~/esp/esp-idf*` — and sources it in a subshell
of its own, so nothing leaks into your shell. The firmware targets (`make fw`,
`fw-flash`, `fw-monitor`) run `idf.py` through it; so can you:
`tools/esp_idf.sh idf.py menuconfig`, `tools/esp_idf.sh --where` to see which
ESP-IDF it found, `tools/esp_idf.sh --shell` for an activated shell.
`IDF=...` overrides the detection with any command that runs `idf.py`; with
no ESP-IDF found, the script says so and stops.
