# Noaidi — FPGA Polyphonic Synthesizer

![The fabricated board on a bench in dim light, switched on: a case-light LED lit green beside the DIN MIDI sockets with a MIDI cable in, the ESP32-S3 module and the Tang Nano 20K with their own LEDs on, the DAC module and the RCA socket](docs/images/board-on-the-bench.jpg)

<a href="https://thj.no/synth/"><img src="docs/images/button-website-v5.png" width="177" height="48" alt="Official website"></a>

A hardware **virtual analog synthesizer with a massive sound**, built
from a [Sipeed Tang Nano 20K](https://wiki.sipeed.com/tang-nano-20k)
FPGA (GW2AR-18C) doing all audio synthesis and an ESP32 doing all
musical thinking, on a
[circuit board](https://github.com/Thorwegian/noaidi-fpga-synth-kicad)
of their own. Playable today: 32-voice polyphony, 8 detuned
unison partials per voice, per-voice ADSR amp envelopes in gateware,
96 kHz synthesis, out as an analog line signal through an I2S DAC
module and as 96 kHz S/PDIF on a coaxial socket, plus a 48 kHz S/PDIF
stream for the lab's optical capture.

The photograph at the top shows a fabricated board on the bench,
switched on, a case-light LED lit by the note it is playing. It is going
into a clear acrylic enclosure, lit from inside. The two pictures below
are 3D renders: the board in an enclosure, and the board alone.

![A 3D render of the board in a clear acrylic enclosure on a dark surface, lit from inside in magenta, amber and cyan](docs/images/enclosure-left-bottom-low.jpg)

![A 3D render of the circuit board: the ESP32-S3 module, the Tang Nano 20K and the I2S DAC module on their headers, two DIN MIDI inputs, the RCA socket and two USB-C sockets](docs/images/pcb-iso.jpg)

## Architecture

```
MIDI in ──► ESP32-S3 ──SPI master──► Tang Nano 20K (GW2AR-18C)
            (MIDI parse, voice        └─ 256 time-multiplexed
             allocation, CC/SysEx        partials: osc → 2× SVF →
             mapping — "firmware")       stereo gain, behind the CSP:
                                         a processor that computes
                                         every control signal
                                         ("gateware")
                                         ──► I2S @ 96 kHz ──► DAC module ──► line out
                                         ──► S/PDIF @ 96 kHz, coaxial
                                         ──► S/PDIF @ 48 kHz, the lab's optical capture
```

- **Gateware** (SystemVerilog, `rtl/`): a time-division-multiplexed
  partial pipeline on a 768-slot timebase at 73.728 MHz
  (= 768 × 96 kHz) computes 256 partials per sample, two cycles each —
  oscillator (saw/pulse/tri/sine), two TPT/ZDF SVFs, stereo panning. A
  partial is ten pointers into the **sink area**, which the **CSP** (the
  Control Signal Processor, `rtl/csp`) publishes: a pipelined processor
  that runs its program every fourth sample, a pass of 3072 cycles at
  24 kHz ([docs/csp2_architecture.md](docs/csp2_architecture.md) section 5),
  and computes envelopes, LFOs, pitch, cutoff and gain from the registers
  the firmware writes. The program is a DSP graph the firmware's sound
  engine wires at boot with everything a knob reaches
  (`app/main/sound_engine.cpp`), so that no knob and no preset change
  loads another; the graph lays it out
  and builds the rows (`app/main/csp/dsp_graph.hpp`).
  The instruction set is [docs/csp2_isa.md](docs/csp2_isa.md), the
  machine [docs/csp2_architecture.md](docs/csp2_architecture.md).
- **Firmware** (ESP-IDF, `app/`): MIDI in on two DIN inputs and BLE, an event bus,
  the synth model (presets, banks, the CCs' laws), the sound engine
  (`SoundEngine`: a tree of parameters in musical units that take effect on
  a commit, note events, and the voices, a voice = 8 detuned partials with a
  keystroke-instance lifecycle), and the
  engine link — sole owner of the SPI bus: it loads the control program and
  sends what changed, committed by one swap. See
  [docs/firmware_architecture.md](docs/firmware_architecture.md).
- The FPGA has no concept of notes, MIDI or CCs. Every musical
  decision is firmware. Control plane ABI:
  [docs/memory_map.md](docs/memory_map.md); MIDI/user mapping (in
  design): [docs/midi_schema.md](docs/midi_schema.md); consolidated
  design: [docs/design.md](docs/design.md).
- **Boards:** a Sipeed Tang Nano 20K (GW2AR-18C) and an ESP32-S3
  module in the ESP32-S3-DevKitC-1's shape, with an ESP32-S3R8 (8 MB of
  PSRAM) and 16 MB of flash
  ([docs/yd_esp32_s3.md](https://github.com/Thorwegian/noaidi-fpga-synth-kicad/blob/main/docs/yd_esp32_s3.md)
  in the board's repository). The firmware's
  partition table (`app/partitions.csv`) uses the first 6 MB of the
  flash.

## Console

![The firmware console's help screen: file, preset, bank and system commands, then the CSP lab commands](docs/images/firmware-console.png)

`make fw-console` attaches `screen` to the console's port, the module's
CH343 USB-to-UART bridge in the socket marked `COM` (`ESPPORT` overrides
the port it finds). **Press Return** to bring up
the layout: output scrolls above a status bar and an input line. The
layout is drawn only once a terminal has answered the console's size
query; a script or a logger reading the port gets plain lines.

```
I (2041) storage: /storage/Presets/Factory/Pads/Supersaw.toml loaded in 11 ms
/Presets $ cd User/Pads
/Presets/User/Pads $ save "Arctic Ice.toml"
saved /Presets/User/Pads/Arctic Ice.toml
 noaidi … | /Presets/User/Pads/Arctic Ice.toml
/Presets/User/Pads $ load ../../Factory/Pads/Supersaw.toml█
```

The status bar's right end is the master limiter's meter: a gap in the
bar grows leftwards by one column per 0.375 dB of gain reduction, twenty
readings a second of the limiter's gain (`DIAG_LIMITER`,
[memory_map.md](docs/memory_map.md)), over the text if the limiter is
working that hard.

- **Files:** `cd [folder]`, `pwd`, `ls [folder]`, `mkdir`, `rmdir`,
  `rm <file>`.
- **Presets:** `load <file>`, `save <file>` (anywhere: this is a
  developer's shell; a save under `Presets/Factory` starts with the
  copyright notice), `init` (the init preset), `preset` (print the active
  preset as a file).
- **Banks:** `bank` lists the banks, `bank <n>` a bank's programs;
  `bank add|insert|rm|new|del|build` edit `banks.toml` (see
  [storage_format.md](docs/storage_format.md) "Banks").
- **System:** `info` (firmware, gateware, chip, MAC, reset reason), `mem` (heap),
  `tasks` (FreeRTOS tasks: state, priority, stack headroom, CPU),
  `uptime`, `df` (storage space), `log <tag|*> <level>`, `reboot`,
  `ble`, `sync` (send the preset as CCs to the surfaces, as a Program
  Change does), `help`.
- **The case light:** `light` prints its mode, its colour and the power
  socket's voltage; `light <red> <green> <blue> <white>` sets the colour,
  0 to 255 each; `light hands` and `light steady` choose what it shows.
  In `hands`, the mode it starts in, the notes below middle C light the
  first pixel and the notes from it up the second (and so on down the
  chain, alternating): a note's pitch class is its hue, the colour wheel
  laid once round the octave from red at C, its velocity its brightness,
  and it fades when the key is let go; the
  colour's white level stays on underneath. `steady` shows the colour and
  nothing else. The pixels run from the power socket alone, so the light
  is on only while a charger is in it.
- **Paths:** absolute from the storage root (`/Presets/User`) or
  relative to the working folder in the prompt, with `.` and `..`,
  taken literally (extensions included). Quote names with spaces, or let
  Tab complete them.
- **Keys:** ↑/↓ recall earlier commands; ←/→, Home/End, Ctrl-A/E/U/W
  edit; Ctrl-C clears the line. **Return on an empty line** redraws the
  screen: after attaching, or after resizing the window.
- **Scrollback:** the console keeps the last 1000 lines (at most 80 KB).
  **PgUp/PgDn** page through them; the status bar shows how far back
  you are, and PgDn past the newest line returns to live output.
- **Exiting:** `Ctrl-A K` leaves `screen`.
- **Log:** everything the console receives is written to
  `app/build/console.log`, overwritten on every run (`less -R` shows it
  with its escape sequences). For a crash, `make fw-monitor` is better:
  it decodes the panic backtrace into source lines.

## Control panel

![The Open Stage Control panel: oscillators, mix and unison, filter, the two envelopes, LFOs and global controls](docs/images/open-stage-control.png)

The development control surface: an [Open Stage
Control](https://openstagecontrol.ammd.net/) panel in the browser, every
CC of [midi_schema.md](docs/midi_schema.md) as a knob or selector with
its real range and default, labelled with its controller number.
`tools/osc_panel/gen_panel.py` generates the panel from its table (the
panel is the CC map rendered as knobs: a new parameter is one line there),
and `tools/osc_panel/run.sh` regenerates it and serves it headless on
port 8080 of the dev host. Transport is MIDI over BLE, both ways: the
knobs go to the synth, and the synth's state comes back as the same CCs,
so a Program Change (or the console's `sync`) moves the knobs;
`tools/osc_panel/runner.py` keeps the BLE port alive across board
resets. The panel opens showing the boot preset.

## Build & run

Everything runs from the repo root (the tools it needs are listed under
"External dependencies" below; `make tools` fetches the CAD suite):

```bash
make sim         # full gateware sim suite in Verilator (make -j4 sim to parallelize)
make pack        # synthesize + place/route -> rtl/pack.fs
make sram        # load bitstream into FPGA SRAM (volatile, fast)
make flash       # write bitstream to FPGA flash (persistent)
make fw          # build the ESP32 firmware
make fw-flash    # build + flash the firmware (port must be free)
make fw-monitor  # attach the IDF serial monitor (boot log, crash decoding)
make fw-console  # attach the console with screen (see Console above)
make fw-test     # host tests of preset files and banks (about a minute)
make csp-test    # host tests of the CSP reference model, the assembler (tools/csp), the DSP graph and the Noaidi's wiring by its formulas
make format      # reformat our C and C++ sources (.clang-format)
make format-check  # fail on unformatted sources (fw, fw-test, csp-test run it)
```

`make sim` starts every variable that has no initial value at a random
value, with a new seed on each run; the seed is the first line of each
`rtl/tb/sim-*.out`, and `make sim SIM_SEED=<n>` repeats a run exactly.
It also checks what the benches cover (`tools/netlist/bench_coverage.py`,
`rtl/tb/sim-coverage.out`): an RTL source no bench verilates, a bench no
target builds, or an output port no bench reads fails the run with the
name of the gap, so a module or a port cannot fall out of the suite
unnoticed.

## USB

The socket marked `USB` is the chip's USB-OTG controller, its PHY assigned to
it by eFuse
([docs/yd_esp32_s3.md](https://github.com/Thorwegian/noaidi-fpga-synth-kicad/blob/main/docs/yd_esp32_s3.md)
in the board's repository), and the firmware presents the synth
there as a MIDI 1.0 device: a computer sees **Model 1**, sends notes and
controllers to it, and reads its parameter feedback and preset dump back on
the same cable. The console and the flashing path are on the socket marked
`COM` and do not move.

The synth presents as `Model 1` under `cafe:4015`, TinyUSB's example vendor
and a made-up product number: a prototype identity, so that nobody mistakes
it for a registered one while the vendor ID is still being discussed. The
product's own pair is decided before anything ships.

## Preset storage

The synth keeps its presets and settings as TOML files on a FAT
partition in the ESP32's flash
([docs/storage_format.md](docs/storage_format.md)). A computer reaches
them over the console's port, the socket marked `COM`:

```bash
make fw-storage-read DIR=~/noaidi     # synth → folder
#   ... edit, add or delete files in ~/noaidi ...
make fw-storage-write DIR=~/noaidi    # folder → synth
make fw-storage-flash                 # app/storage → synth: the factory content
```

- **Every command replaces its destination.** `fw-storage-read`
  replaces the folder with the synth's storage, so files that are no
  longer on the synth disappear from the folder too.
  `fw-storage-write` and `fw-storage-flash` replace the whole storage
  partition, user presets included.
- **The folder is protected:** `fw-storage-read` only replaces a folder
  that is empty or already holds a storage copy (`system.toml` or
  `Presets` at its top), so a mistyped path cannot wipe other files.
- **First-time setup:** a new board needs `make fw-storage-flash` once,
  after `make fw-flash`. Firmware updates never touch the storage
  partition.
- **Requirements:** the commands find ESP-IDF through the firmware
  build, so run `make fw` once first. They need the serial port, so
  leave the console (`Ctrl-A K`) before running them. `ESPPORT=/dev/...` picks the
  serial port if esptool doesn't find it.
- **Reset:** the synth reads its storage at boot. esptool resets it
  after every command, so it boots with what was just written.

After any gateware load (`sram`/`flash`), restart the ESP32
(`make fw-flash` or its reset button) so the engine link rewrites the
full parameter image — the FPGA boots with the boot image, not your
live state.

## External dependencies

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
- **Python 3** for the LUT/boot-image generators (`scripts/`); the lab
  tools (`tools/lab`) also need **NumPy**, **Matplotlib**, **pySerial**
  and, for the audio checks, **Essentia**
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

## Wiring

![The prototype's veroboard: the Tang Nano 20K, the socket made for an ESP32-C3 Super Mini with a ten-wire jumper cable to the ESP32-S3 module, two DIN MIDI inputs through 6N138 optocouplers, the coaxial S/PDIF output, the LED of the optical output and a slide potentiometer](docs/images/veroboard-wiring.svg)

The first prototype is a veroboard that carries the Tang Nano 20K and a
socket made for an ESP32-C3 Super Mini; the ESP32-S3 module sits beside
it on a jumper cable plugged into that socket. The earliest mention of
the board in this repository is commit `1d14326` of 29 August 2026,
where a new Tang Nano "sits in the same veroboard slot with unchanged
wiring": the board is older than its first mention.
`tools/docs/veroboard_wiring.py` draws the picture.

The ESP32-S3's pins are the ones the base board gives the same signals
(`docs/pins.md` in
[noaidi-fpga-synth-kicad](https://github.com/Thorwegian/noaidi-fpga-synth-kicad)),
so the prototype and the base board run one firmware.

**Inter-board SPI** (ESP32-S3 master ↔ Tang Nano 20K slave, Mode 0,
10 MHz):

| Signal | ESP32-S3 GPIO | Tang Nano 20K pin |
|---|---|---|
| MOSI | 11 | 26 |
| MISO | 13 | 29 |
| SCLK | 12 | 25 |
| CS (active low) | 10 | 28 |

(These four are SPI2's own IO_MUX pins on the ESP32-S3, so the link
does not pass through the GPIO matrix. The firmware drives MOSI, SCLK
and CS at about 10 mA, one step under the chip's default: at the
default the edges ring on the prototype's cable, `docs/memory_map.md`,
"SPI speed budget".)

**ESP32-S3 peripherals:**

| Signal | GPIO | Description |
|---|---|---|
| MIDI in, `din1` | 18 | UART1 RX, 31250 baud, from the first DIN socket through a standard optocoupler input circuit |
| MIDI in, `din2` | 1 | UART2 RX, 31250 baud, from the second DIN socket through an optocoupler of its own |

The console's MIDI trace names each message's source: `din1`, `din2` or
`ble`. On the lab bench the dev host's CH345 USB-MIDI adapter is in
`din1`, for the test scripts, and the keyboard is in `din2` (the panel
talks over BLE; see "Control panel").

**Tang Nano 20K** (full list in `rtl/constraints.cst`):

| Signal | Pin | Description |
|---|---|---|
| sysclk | 10 | 73.728 MHz from the board's MS5351 CLK0 |
| spdif48_out | 86 | SPDIF 48 kHz — lab test audio path |
| spdif_out | 27 | SPDIF 96 kHz — the coaxial output |
| i2s_data | 54 | I2S serial data |
| i2s_lrclk | 55 | I2S word select |
| i2s_bclk | 56 | I2S bit clock |
| rst | 87 | reset button |
| led[5:0] | 20–15 | status LEDs |

One-time clock setup (the MS5351 must be programmed or pin 10 runs
at the wrong frequency — everything then *seems* to work except
audio rates, and SPDIF shows carrier-but-no-lock; a gateware PLL is
never the workaround): connect to the BL616
CLI at 115200 baud (Ctrl+X Ctrl+C Enter) and run the command below.
The value must be whole kilohertz — an `M` suffix with a decimal
point is invalid syntax for this command — and `-s` is what makes it
survive power cycles; without it the clock silently reverts on the
next blip (symptom: SPDIF carrier present but no lock, everything
else apparently fine).

```
pll_clk O0=73728K -s
```

## Official Sipeed docs for Tang Nano 20K

- [About](https://wiki.sipeed.com/hardware/en/tang/tang-nano-20k/nano-20k.html)
- [Instructions](https://wiki.sipeed.com/hardware/en/tang/tang-nano-20k/example/unbox.html)
- [Code examples](https://github.com/sipeed/TangNano-20K-example/)

## License

[CERN-OHL-S v2](LICENSE.txt)
