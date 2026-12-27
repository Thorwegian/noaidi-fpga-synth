# The lab: driving the board from a shell

Copyright © 2026 Thor H. Linløkken <thj@thj.no>
License: CERN-OHL-S v2

What a new agent (or a new pair of hands) needs to know before touching the
prototype, so none of it has to be rediscovered by grepping. The scripts below
each carry their own docstring; this is the index and the facts around them.

## Where things are

```mermaid
flowchart LR
    host[the computer the board is plugged into<br/>this checkout, the tools]
    host -- CH343 (by-id) 115200<br/>console, firmware flash --> esp[ESP32-S3<br/>firmware]
    host -- /dev/ttyUSB0 and 1<br/>FTDI: openFPGALoader, BL616 CLI --> fpga[Tang Nano 20K<br/>GW2AR-18C gateware]
    host -- ALSA "Model 1"<br/>USB MIDI, both ways --> esp
    osc[Open Stage Control] -- BLE MIDI<br/>the synth's single connection --> esp
    fpga -- S/PDIF --> cap[USB sound card hw:1,0<br/>the capture]
```

- **These tools run on the computer the board is plugged into**: the board's
  three USB roles and the capture card are on that machine. `placement_sweep.sh`
  is the one tool that sends work to another host, over ssh (`LAB`).
- **Three USB roles, and the console's name moves.** The ESP32's console and
  firmware port is the CH343 in the module's socket marked `COM`, UART0: it is
  `/dev/serial/by-id/usb-1a86_USB_Single_Serial_*-if00`, which `console_port.py`
  resolves for the tools; by name it is `ttyACM0` only while the socket marked
  `USB` is empty, and `ttyACM1` when the synth's own USB device is cabled too.
  The second role is that device: the synth as a MIDI port on the socket marked
  `USB`. `/dev/ttyUSB0`/`1` are the FPGA's FTDI: gateware loads (`make sram`
  volatile, `make flash` persistent) and the BL616 clock CLI (`board_clock.py`).
  Loading gateware does not touch the console port.
- **The board and its modules are different things.** The *base board*
  ([noaidi-fpga-synth-kicad](https://github.com/Thorwegian/noaidi-fpga-synth-kicad))
  is the carrier: it holds the Tang Nano 20K, the ESP32-S3 *module* and the DAC
  module on headers, the two DIN inputs and the S/PDIF output. "The board" in
  these notes means the whole assembly on the bench, and nothing narrower. Which
  pin carries which signal is in that repository's `docs/pins.md`.
- **Both USB leads are power leads.** `COM` (the CH343) and `USB` (the OTG
  socket) each carry 5 V into the board, so unplugging one does not necessarily
  power it down: the other keeps it alive. That is the shape of the trap — pull
  `COM` and the console goes silent while the board is still running, which
  looks like a dead bench and is only a lost console. A true power cycle means
  **both** leads out.
- **The gateware lives in the FPGA's own configuration flash, which it reads at
  power-up, so a power cycle does not empty it.** `make flash` writes that flash
  and is what the bench runs; `make sram` loads a build into SRAM for the inner
  dev loop, and that copy is lost with the power. An FPGA loaded only by `make
  sram` comes back empty, and `THE CHIP DOES NOT DO WHAT THE MODEL SAYS` in the
  log is the firmware resending its boot image to a gateware that is not there.
  The firmware waits for the gateware before it sends anything
  (`spi_link: the gateware runs: waited … ms for it`), so a board switched on
  cold plays without a reset; `no gateware after … ms` is the empty FPGA.
  Flashed, the cycle costs the firmware's boot image alone — about 7 s in
  `engine_link` — and then the synth's USB device installs.
- **Wait for the device's own line, not a fixed sleep.** The synth's USB device
  installs about 902 ms after a reset, and `usb_device` logs `host attached the
  bus` when the host enumerates it. That line is what a script should wait for:
  a presence check that sleeps and then looks can pass on a device that has not
  arrived yet, and it did while the engine link was retried ahead of the device.
- **Check the checkout before blaming the gateware.** A link that answers
  `no ID nonet` after a fresh build usually means the tree is behind the
  firmware: `git status -sb` on the checkout first, then rebuild.
  Silence after a power cycle is just an empty FPGA, and a stale tree only
  looks like a design fault.
- **The capture is the 48 kHz tap, a measuring port.** The card records the
  TOSLINK stream on pin 86 (`spdif48_out` in `rtl/constraints.cst`), not the
  96 kHz stream on pin 27, which is the listening path. The tap is there to
  measure what the engine computes, and that is why it halves
  the rate through a half-band filter (`rtl/dsp/halfband_resampler.sv`; its
  figures are in `docs/design.md`): a product that the halving folded back
  would stand in the measurement as if the engine had made it.
- **The capture card must be told which input to use.** The saved ALSA state
  is applied only to a card that is up at boot, so a card that dies and
  re-enumerates on its own keeps the driver's defaults: the capture switches
  off and the source off the S/PDIF input, and it records exact zeros while the
  board streams. `capture_card.py` selects `IEC958 In` and unmutes capture;
  every script here that records calls it before `arecord`, and a manual
  capture should too.
- **The console port must be free.** `make fw-console` (screen) and
  `make fw-monitor` hold it; `board.py`, `make fw-flash` and the storage
  targets need it. `lsof /dev/ttyACM0` says who has it. Kill the screen that
  holds it — `screen -ls`, then `screen -S <pid> -X quit` — since detaching
  leaves the screen holding the device; never `fuser -k` (it kills your own
  session).

## Talking to the console

`python3 tools/lab/board.py "cmd" ["cmd" ...]` sends console commands and
prints the replies (each gets a two-second window). The commands that matter
for diagnosis, with what their output does and does not mean:

| command | gives | caveat |
|---|---|---|
| `csp diag` | passes, queue, limiter, `dropped`, stream frames | `passes ÷ 48000` is the FPGA's uptime in seconds since the bitstream loaded: it dates the last gateware load (the counter runs held or not, 32-bit, wraps at 24.9 h, survives ESP32 resets). `dropped` counts only writes refused at a full queue door. |
| `csp voices` | the firmware's voice table | a stuck note showing **HELD** never got its note-off (firmware side); all **idle** while the chip still sounds is a chip-side loss. |
| `csp verify` | registers whose chip value differs from the firmware's image, each with whose it is, and how many are the firmware's own | it compares **program-owned** words too (a sounding voice's envelope levels and stages), which legitimately move; after any note it reports dozens. It lists only the first **24** by address; the count of the firmware's own covers all. Read it through `verify_filter.py`. |
| `csp peek <reg> [count]` | register pairs, `0x000–0x7FF` and `0xC00–0xFFF` | the sinks `0x800–0xBFF` **cannot be read back** at all; a peek there returns nothing. |

`csp help` lists every op. The console carries only the ops a tool under
`tools/` sends; the write trap's and the image resend's console
commands went with that, and the gateware's trap (system dword 0x7)
has no console front today.

Storage: `make fw-storage-read DIR=x` pulls the storage partition (presets,
banks) into a folder, `fw-storage-write` the other way; both need the console
port. The synth's own preset saves are bare TOML without the copyright header,
so port values rather than overwriting a Factory file.

## MIDI into the synth

- **A velocity is the player's effort, not the wire's range.** The scripts play at
  100, meaning as hard as a keyboard is played in normal playing; above that is
  extraordinarily hard, and 127 is the cable's ceiling rather than a level
  anyone reaches. Controllers differ — one tops out near 90, another near 117 —
  so a take is read for what it does, not for the number it was played at. The
  bench keyboard is a Yamaha PSR-1500, whose manual (with the MIDI
  implementation chart) is
  [thirdparty/Yamaha_PSR-3000_1500_Owners_Manual.pdf](../../docs/thirdparty/Yamaha_PSR-3000_1500_Owners_Manual.pdf).
  It runs the **Master KBD** MIDI template and splits itself at **note 48**:
  below that it transmits on **channel 2**, from 48 up on **channel 1**, so one
  keyboard arrives as two parts. The manual lists that template and the rest
  (`All Parts`, `KBD & STYLE`, `Song`, …) on page 202 without saying which
  channel any of them assigns; the split point and the two channels are the
  instrument's own, measured on the bench.

- **The synth's own USB port (use this).** The socket marked `USB` presents the
  synth to the lab computer as a MIDI device, ALSA client `Model 1`, one
  cable in both directions: notes and controllers in, the synth's parameter
  feedback and preset dump back out on the same wire. The CH345 adapter it
  replaces is retired from the bench.
- **A preset read-back needs no second path.** A Program Change over that cable
  returns the whole preset as CCs on the same cable, which is why the old
  "observe it over BLE" detour is gone.
- **The CH345 adapter, while it is still around.** It is ALSA `16:0`,
  cabled into the first DIN input (UART1; the trace names its source `din1`);
  the keyboard is in the second, `din2`. **The adapter drops what a one-shot sender
  queues:** the kernel bridge opens the USB device only while a client is
  subscribed to the port, and `aseqsend` subscribes, writes and unsubscribes
  within a millisecond, so its bytes die with the close and nothing reaches
  the synth. A script sends through an ALSA port of its own that stays
  connected to the CH345 (`alsa_midi`, `port.connect_to(...)`, as
  `midi_tx_check.py` does); for an ad-hoc `aseqsend` session first
  `aconnect 14:0 16:0` (Midi Through → CH345) and `aconnect -d 14:0 16:0`
  after.
  `aseqsend -p 16:0 "90 3C 64"` — the hex bytes are the
  **positional** argument; `-s` means "send this *file*". Several messages may
  go in one call as one byte stream. Send Active Sensing (`FE`) every quarter
  second during a session, as a keyboard does. Once the synth has seen `FE`
  on a port, 500 ms without a byte turns that port's notes off (the MIDI
  Active Sensing rule) — so a script that sends `FE` must keep sending
  it, or stop it only after its last note-off. After any test
  that plays notes, read `csp voices`. `baseline_recording.py` is the model.
- **A script that sends refuses to report success when the port took
  nothing.** `midi_wire.subscribed` holds the `aconnect 14:0 <port>` for the
  run and `midi_wire.require_moved` compares the raw MIDI transmit counters
  (`/proc/asound/card*/midi*`) across it; when none moved the script exits
  non-zero, because a soak that played nothing otherwise reads as a soak the
  firmware survived. It proves bytes left the port, not that they were
  the right ones.
- **BLE is Open Stage Control's.** The synth accepts one BLE connection; the
  BLE-era scripts in `tools/lab/ble/` (`ble_midi_fuzz.py`, `hil.py`, the
  `*_check.py` tests that import it) take it over and must disconnect *and
  untrust* afterwards. Do not
  use them while OSC is connected. They need `alsa_midi` and `pyserial`, and
  the O.S.C. runner needs `alsa_midi` too: run them with a Python that has
  them (a virtual environment of your own), and `PYTHON=...` points `run.sh`
  at it. The BLE scripts find the board by the name it advertises (`Noaidi`);
  with several on the air, set `NOAIDI_MAC` to the address in its boot log
  (`BLE_INIT: Bluetooth MAC`).
- **Never drive MIDI into the synth while anyone is playing it** — it plays
  over them and moves their controllers. Controllers cannot be read back, so
  the only true restore is a Program Change that reloads the preset
  (`midi_soak.py --program N`; `baseline_recording.py` uses program 1).

## The baselines

The acceptance plays the lab's baselines (`baselines.py`): SawBass two
octaves down, then Galaxy, each against its benchmark (`benchmark/`).

- **The presets are the storage's `Presets/Tests/Lab`**, kept for
  the lab, and the programs of bank 16383, "Tests/Lab" (`app/storage/banks.toml`,
  `docs/storage_format.md`). The acceptance loads one as a controller would,
  Bank Select 127/127 and a Program Change over the wire, and records only
  when the console shows it loaded: the firmware's `bank 16383 program <p>:
  <file>` line, and `preset` printing the file's every table and key as the
  checkout's `app/storage` has them. A board whose file differs fails there.
- **A board needs the bank in its storage.**
  `make fw-storage-flash` writes it with everything else and erases the
  user's presets. On a board whose presets are to stay, the console makes
  it from the two presets its baselines come from. Galaxy is a copy; SawBass
  is the PowerBass with the voice structure at `1+1` and the mix at
  oscillator 1, which two CCs set (CC 26 = 0, CC 24 = 0; `aconnect 14:0
  16:0` first, as above):

  ```
  bank new 127/127 Lab
  load /Presets/Factory/Pads/Galaxy.toml
  bank save 127/127/0 Galaxy
  load /Presets/Factory/Basses/PowerBass.toml
  ```
  ```
  aseqsend -p 16:0 "B0 1A 00"
  aseqsend -p 16:0 "B0 18 00"
  ```
  ```
  bank save 127/127/1 SawBass
  ```

  `bank new` makes the bank and its folder, and each `bank save` puts the
  part's sound at the program it names: Galaxy 0, SawBass 1. The
  acceptance's own check then says whether the two files are
  the checkout's.
- **The acceptance leaves the channel's bank at 0.** A Program Change sent
  without a Bank Select is of the bank the channel had last, and stays there
  until the ESP32 restarts.

## The scripts

Board, acceptance and measurement (`tools/lab/`):

| script | what |
|---|---|
| `board.py` | console commands in, replies out (above) |
| `acceptance.py` | the three acceptances of a bitstream on the board, as one run: the boot's self-test, `csp verify`, and each baseline loaded by Bank Select and Program Change, checked on the console and recorded; the limiter's reduction polled through each take and reported for the triad |
| `chip_check.py` | the chip check's board half: the co-simulation's method on silicon |
| `board_clock.py` | the board's system clock from the BL616 CLI (the FPGA module's second serial port, found by its by-id name), no rebuild; `make fpga-clock` is its `--design` |
| `file_dump.py` | a file from the synth's storage or to it, over MIDI's File Dump: `get <path> [local]` and `put <local> <path>`, over the USB MIDI port or, with `--websocket`, the panel's; no restart |
| `file_dump_pass.py` | the pass over File Dump on the board: files read and compared with the repository's, a preset written and read back, a spoilt packet, and every path MIDI is kept out of |
| `library.py` | the banks and their programs as the synth tells a surface that asks, printed; over the USB MIDI port or, with `--websocket`, the panel's |
| `bank_edit_pass.py` | the edits of the banks on the board, over both ports: a bank of its own made in the User section, a save, a copy, a rename, a move and a clear in it, each answered with its outcome and told to the other port, the refusals refused, and the bank removed again. Writes the storage; plays no note |
| `library_pass.py` | the library on the board: the banks' and programs' names over both ports against `app/storage/banks.toml`, and a channel's program told by Bank Select and Program Change (to the other surfaces at a change, in a state response, not after a `load` by path) |
| `usb_midi_pass.py` | the whole pass over the USB cable: every message a player sends, the wedge cases, and the round trip |
| `websocket_midi_pass.py` | the whole pass over the WebSocket MIDI port (`ws://10.98.76.54/midi`): notes, the state request, two panels following each other, the USB MIDI port and the panels hearing each other, the fifty frames a second, the round trip, and what is not a panel's |
| `websocket_goodbye_pass.py` | what the server does when panels say goodbye, as a page that reloads does: a file asked for while a panel's close frame arrives must come whole, the synth closes the connection itself, and all panels closing at once ten times over leave the server answering and every place free; plays no note |
| `limiter_meter_pass.py` | the master limiter's meter as a surface is sent it: told to the one that asks and to no other, and no more to one that has stopped asking or that takes the place of a panel that left; with `--sound` it plays one note for a second and checks that the reduction is sent while it moves, at no more than sixty frames a second, and comes back to nothing |
| `console_pass.py` | the console's line editor and screen on the board: commands and their echo, Tab completion of a name and of a path, the history, the editing keys, a two-byte character, an argument in double quotes; then a terminal's size answer and the screen painted from the scrollback, a page back and live again. Restarts the ESP32 first and last |
| `ram_profile.py` | the synth's RAM from its console: what each step of the start took, the free RAM once a second after it, the free RAM after each thing a player's surfaces do (a page load, panels, a state request, a chord, a preset load), and each task's stack against what it has used; `--reset` restarts the ESP32 first, `--out` keeps the readings as JSON |
| `lfo_probe.py` | what an LFO does to the pitch: a sine, one note near a kilohertz, the shape named and the swing in semitones; `--plot` draws it |
| `esp32s3_probe/` | an ESP-IDF probe for ESP32-S3 boards: chip, memory, pin scan, PSRAM speed, Wi-Fi, the RGB LED (`docs/yd_esp32_s3.md` in noaidi-fpga-synth-kicad) |
| `baselines.py` | the lab's baselines: each one's program in the Tests bank, its preset file, its transposition and its benchmark |
| `baseline_recording.py` | the fixed scales-and-triad MIDI sequence on a chosen preset, at a chosen transposition, recorded over S/PDIF |
| `parts_take.py` | a melody whose notes jump MIDI channels, each channel on its own part's preset, recorded over S/PDIF; the per-note levels and the shapes they fall on say whether the routing holds |
| `sends_take.py` | the effects sends' take: two parts panned apart, each on a send of its own, and the console's `csp monitor` putting the mix and each send on the outputs in turn, recorded over S/PDIF; a level a side says whether a send carries its own part and no other, follows CC 91's law and is silent when off, and whether the mix stays as it was |
| `parts_stack_take.py` | the parts in octaves: one note on each channel, an octave apart and on very different presets, alone in turn and then all together, recorded over S/PDIF |
| `baseline_check.py` | that recording against what it should hold, with Essentia |
| `benchmark_compare.py` | a baseline recording against its baseline's benchmark take |
| `release_tail.py` | the triad's release tail from a recording's envelope CSV: held level, levels after the release, slopes, time to 60 dB down — the shape that tells a dB release from a linear one |
| `zipper_take.py` | the control-stepping stimulus: fast attack and release, resonant sweep, five notes, recorded over S/PDIF |
| `resonance_take.py` | the resonance limiter's take: resonance at the top of the knob, the cutoff on the fundamental, the cascade then the single section, two notes and a triad, recorded over S/PDIF; what to listen for is in its docstring |
| `noise_take.py` | the noise waveform's take: noise alone through the resonant low-pass sweep (2-plain, the balance hard at osc 1), then `7+1` with osc 2 on noise, recorded over S/PDIF; what to listen for is in its docstring |
| `zipper_compare.py` | two takes of that stimulus against each other: the energy and flatness above 10 kHz and in 4–10 kHz, the loudest high-band frame — step noise, if any |
| `spdif_capture.py` | the S/PDIF output as a data pipe: capture and judge bit-exactness |
| `capture_card.py` | the capture card's input and switches, set before a take (the scripts that record call it) |
| `alias_measure.py` | a held note's non-harmonic peaks on the 48 kHz path, each classified as a harmonic, the oscillator's 96 kHz folding, a 48 kHz product or a 24 kHz sideband (the CSP's pass); the probe is `init` at MIDI 120 |
| `placement_sweep.sh` | `make timing-sweep` on another host's cores (`LAB=user@host`, `LABREPO` that host's checkout of this repository): ships `rtl/yosys.json` and `rtl/constraints.cst` over ssh, places `SEEDS` there `JOBS` at a time on the host's pinned nextpnr, brings the logs and reports back to `rtl/obj_dir/sweep/`. A monitor, not a gate: after an rtl PR's board take, `REPORT=1 LAB=user@host nohup tools/lab/placement_sweep.sh > rtl/obj_dir/sweep/sweep.log 2>&1 &` places four random draws in the background and posts the verdict as a commit status on the swept commit (context `sweep`; `success` with `sweep: 4 of 4, floor 86.9 MHz`, `failure` with `sweep WARNING:` a draw failed to place or route or the floor is under `WARN_MHZ`, 85, or `sweep FAIL:` a draw misses the clock); a warning or failure also opens an issue with the per-seed lines and the summary. One sweep places at a time on the host; a second waits and says so; the placements run at `nice 19`, so a take or a synthesis started on top of a sweep gets the cores first; every nextpnr has a CPU-time limit, `PNR_CPU_SECONDS` 720 (a placement that ends has taken 2 to 8 CPU-minutes, a choking legaliser 35: at 12 the kill is the verdict, `gave up after 12 CPU-minutes`; the same limit in `rtl/Makefile`'s `pnr.json`) |
| `console_logger.sh` | the always-on console witness: logs `/dev/ttyACM*` to a file |
| `encode_capture.sh` | encode a capture as a 320 kbps MP3 next to it, to send over chat (listening review on a phone) |

The analysis stages of `acceptance.py` import Essentia, which a machine's
system Python usually lacks: run the acceptance with a Python that has it
installed (a virtual environment), or the two `baseline_check` and
`benchmark_compare` stages fail on the import and the verdict reads as audio
failure when nothing was analysed.

The netlist gates and inspections (`pin_audit`, `check_timing`,
`synth_report`, `pin_distance`, `placement_check`) are not lab tools and live
in `tools/netlist/`; `tools/README.md` has the rule that decides a folder.

Hunting a silent write loss:

| script | what |
|---|---|
| `verify_filter.py` | `csp verify` read by owner, which the firmware prints from the graph's layout; only firmware-owned differences are real drift (exit 2). Re-read a hit after two seconds: a word caught mid-flight clears, a loss persists. |
| `midi_soak.py` | random chords and knob walks with ~150-CC sweep bursts over USB→DIN, every delay jittered (a fixed-timing bench hides timing faults), seed printed to replay; `--program N` restores the preset |
| `monitor.sh` | `verify_filter.py` on a loop while a soak plays, re-reading any real hit |

Hardware checks over BLE and the audio captures (`tools/lab/ble/` — written
during BLE development, dormant since, kept for when they are useful again):
`hil.py` (the harness), `ble_midi_fuzz.py`, `shakedown_check.py`, `voice_cycle_check.py`,
`lfo_cutoff_check.py`, `vel_amount_check.py`, `vel_modenv_check.py`,
`modenv_uniformity_check.py`, `bus_source_check.py`, `mash_check.py`,
`filter_pain_check.py`, `pain_capture.py`, `hil_filter_imd.py`,
`hil_limiter_rms.py`, `audio_level_meter.py`, `audio_purity_check.py`,
`spdif48_first_light.py`. Each says what it measures in its docstring.

## Pitfalls that have cost a night

- A wait loop of the form `while pgrep -f "soak|monitor"` matches **its own
  shell** and never exits. Test the PIDs (`kill -0`) or anchor the pattern.
- Do not run the Verilator cosim and an ESP-IDF build at once on the lab
  computer: together they exceed its RAM, and the thrash breaks the USB
  passthrough before anything else. Swap only makes it slower.
- GitHub comment bodies go through a quoted file (`-F body=@file`), never an
  unquoted heredoc: backticks get command-substituted and vanish.
- Background a long remote job with its stdin and stdout detached
  (`nohup … </dev/null >log 2>&1 &`), or the SSH session waits on it.
