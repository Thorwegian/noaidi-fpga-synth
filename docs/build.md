# Build and run

Copyright © 2026 Thor H. Linløkken <thj@thj.no>
License: CERN-OHL-S v2

Everything runs from the repo root (the tools it needs are listed in
[dependencies.md](dependencies.md); `make tools` fetches the CAD suite):

```bash
make sim         # full gateware sim suite in Verilator (make -j4 sim to parallelize)
make pack        # synthesize + place/route -> rtl/pack.fs
make sram        # load bitstream into FPGA SRAM (volatile, fast)
make flash       # write bitstream to FPGA flash (persistent)
make fpga-clock  # set and store the FPGA module's clock (a new board, once)
make fw          # build the ESP32 firmware
make fw-flash    # build + flash the firmware (port must be free)
make fw-monitor  # attach the IDF serial monitor (boot log, crash decoding)
make fw-console  # attach the console with screen (console.md)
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

After any gateware load (`sram`/`flash`), restart the ESP32
(`make fw-flash` or its reset button) so the engine link rewrites the
full parameter image — the FPGA boots with the boot image, not your
live state.

## First time

A new board needs two things once.

**The Tang Nano's clock.** The MS5351 must be programmed or pin 10 runs
at the wrong frequency — everything then *seems* to work except
audio rates, and SPDIF shows carrier-but-no-lock; a gateware PLL is
never the workaround. `make fpga-clock` sets it and stores it, then
restart the ESP32. By hand: connect to the BL616
CLI at 115200 baud (Ctrl+X Ctrl+C Enter) and run the command below.
The value must be whole kilohertz — an `M` suffix with a decimal
point is invalid syntax for this command — and `-s` is what makes it
survive power cycles; without it the clock silently reverts on the
next blip (symptom: SPDIF carrier present but no lock, everything
else apparently fine).

```
pll_clk O0=73728K -s
```

**The preset storage.** A new board needs `make fw-storage-flash` once, after
`make fw-flash` ([storage_format.md](storage_format.md), "From a computer").

## USB

The socket marked `USB` is the chip's USB-OTG controller, its PHY assigned to
it by eFuse
([docs/yd_esp32_s3.md](https://github.com/Thorwegian/noaidi-fpga-synth-kicad/blob/main/docs/yd_esp32_s3.md)
in the board's repository), and the firmware presents the synth
there as one device with three functions. The console and the flashing path are
on the socket marked `COM` and do not move.

- **A MIDI 1.0 port.** A computer sees **Model 1**, sends notes and
  controllers to it, and reads its parameter feedback and preset dump back on
  the same cable.
- **A network adapter** (CDC-NCM; Linux, macOS and Windows 11 have the
  driver). The synth is at `10.98.76.54` and gives the computer
  `10.98.76.53` by DHCP. It offers no router and no DNS server, so the
  computer's own network and Internet access are left as they were.
  `http://10.98.76.54/` in a browser is the synth's control panel, served
  from the storage's `Web` folder, and
  `ws://10.98.76.54/midi` is the synth's MIDI port for a panel in a browser:
  binary frames of whole MIDI messages, four panels at once
  (`tools/lab/websocket_midi_pass.py` is the pass over it).
- **A sound card** (USB Audio 1.0, the class driver every system has): two
  channels of 16 bits at 48 kHz each way. Recording from it gives the synth's
  output; what is played to it comes out of the synth's outputs with the
  synth's own sound, through the master limiter. The synth's sample clock
  and the computer's are two clocks: the playback stays in step by making
  up or losing a frame at a time, with no step in the sound, and the
  console's `usbaudio` counts the frames. The playback holds 112 frames
  between the two clocks, which is what the bus's rules let a packet come
  late by and no more; its output latency, from a frame's arrival to the
  synth's outputs, is 3.7 ms, and its descriptor states a delay of 4
  frames of the bus.

The synth presents as `Model 1` under `cafe:4015`, TinyUSB's example vendor
and a made-up product number: a prototype identity, so that nobody mistakes
it for a registered one while the vendor ID is still being discussed. The
product's own pair is decided before anything ships.

## Control panel

![The Open Stage Control panel: a tab for each part down the left side, and the selected part's oscillators, mix and unison, filter, the two envelopes and the effects sends in one row, LFOs and global controls](images/open-stage-control.png)

The development control surface: an [Open Stage
Control](https://openstagecontrol.ammd.net/) panel in the browser, every
CC of [midi_schema.md](midi_schema.md) as a knob or selector with
its real range and default, labelled with its controller number.
The sixteen tabs down the left side are the sixteen parts: a tab's
controls send on the MIDI channel of its number and follow the CCs that
come back on it, so each part keeps knob positions of its own.
`tools/osc_panel/gen_panel.py` generates the panel from its table (the
panel is the CC map rendered as knobs: a new parameter is one line there,
and the layout exists once, as a fragment every tab embeds),
and `tools/osc_panel/run.sh` regenerates it and serves it headless on
port 8080 of the dev host. Transport is MIDI over BLE, both ways: the
knobs go to the synth, and the synth's state comes back as the same CCs,
so a Program Change (or the console's `sync`) moves the knobs;
`tools/osc_panel/runner.py` keeps the BLE port alive across board
resets. The panel opens showing the boot preset.
