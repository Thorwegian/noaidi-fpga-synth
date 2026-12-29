# Noaidi — FPGA Polyphonic Synthesizer

![The board on a workbench, switched on and waiting for you with a hug of sound: the keyboard's cable is in, and a small light answers each note you play](docs/images/board-on-the-bench.jpg)

![Three built Noaidi boards on a desk: the one on the left is switched on with its cables in, and two more lie beside it with their modules fitted](docs/images/three-boards.jpg)

<a href="https://noaidi.no/"><img src="docs/images/button-website-v5.png" width="177" height="48" alt="Official website"></a>

A hardware **virtual analog synthesizer with a massive sound**, built
from a [Sipeed Tang Nano 20K](https://wiki.sipeed.com/tang-nano-20k)
FPGA (GW2AR-18C) doing all audio synthesis and an ESP32 doing all
musical thinking, on a
[circuit board](https://github.com/Thorwegian/noaidi-fpga-synth-kicad)
of their own. An audio bus joins the two chips as well: the mix and two
stereo effects sends travel to the ESP32, and the effects return comes
back into the mix before the master limiter. Playable today:
32-voice polyphony, 8 detuned unison partials per voice, per-voice
ADSR amp envelopes in gateware, 96 kHz synthesis, out as an analog
line signal through an I2S DAC module and as 96 kHz S/PDIF on a
coaxial socket.

The board is going into a clear acrylic enclosure, lit from inside. The
picture below is a 3D render of the board in that enclosure.

![A 3D render of the board in a clear acrylic enclosure on a dark surface, lit from inside in magenta, amber and cyan](docs/images/enclosure-left-bottom-low.jpg)

## Build it

```bash
git clone --recurse-submodules https://github.com/Thorwegian/noaidi-fpga-synth
cd noaidi-fpga-synth
make tools       # fetch and build the pinned FPGA tools into .tools/
make flash       # build the gateware and write it to the Tang Nano's flash
make fw-flash    # build the firmware and write it to the ESP32-S3
```

What must be installed first is in
[docs/dependencies.md](docs/dependencies.md). A new board also needs its
clock set and its preset storage written, once each:
[docs/build.md](docs/build.md), "First time".

![The control panel in a web browser, on the page for one of the sixteen parts: knobs for two oscillators, the mix and unison, a filter, two envelopes drawn as curves, two LFOs, the mod wheel and velocity](docs/images/panel-part.png)

![The control panel's mixer page: sixteen channel strips, each with two send knobs, a pan knob and a volume fader, and the settings of the two send effects beside them](docs/images/panel-mixer.png)

![The control panel's preset manager, open over a part page: the banks in one list, the presets of the chosen bank in another, buttons to load, save, rename, cut, copy and paste, and the keyboard shortcuts beside them](docs/images/panel-manager.png)

## Where things are

- [docs/build.md](docs/build.md): every `make` target, a new board's
  first-time setup, the USB socket and the control panel.
- [docs/console.md](docs/console.md): the firmware's console, with its
  commands, keys and log.
- [docs/dependencies.md](docs/dependencies.md): the tools to install,
  and how the build finds them.
- [docs/design.md](docs/design.md): the architecture, and the single
  reference for it. It links the rest:
  - [memory_map.md](docs/memory_map.md): the SPI link between the two
    chips, with its protocol, addresses and words.
  - [csp2_isa.md](docs/csp2_isa.md) and
    [csp2_architecture.md](docs/csp2_architecture.md): the CSP, the
    processor that computes every control signal.
  - [firmware_architecture.md](docs/firmware_architecture.md): the
    firmware's modules.
  - [usb_audio.md](docs/usb_audio.md): the USB sound card, its clocks and
    its measurements.
  - [midi_schema.md](docs/midi_schema.md),
    [control_map.md](docs/control_map.md) and
    [param_conventions.md](docs/param_conventions.md): the player's
    side.
  - [storage_format.md](docs/storage_format.md): presets and settings as
    files, and how a computer reaches them.
- [docs/glossary.md](docs/glossary.md): the project's own words.
- [docs/gowin_oss_notes.md](docs/gowin_oss_notes.md) and
  [docs/gowin_primitives.md](docs/gowin_primitives.md): the FPGA under
  the open-source tools.
- [tools/README.md](tools/README.md): the tools in this repository.
  [tools/lab/README.md](tools/lab/README.md): driving the board on the
  bench.

Elsewhere:

- The circuit board:
  [noaidi-fpga-synth-kicad](https://github.com/Thorwegian/noaidi-fpga-synth-kicad).
- The instrument: [noaidi.no](https://noaidi.no/).
- Sipeed's pages for the Tang Nano 20K: [about](https://wiki.sipeed.com/hardware/en/tang/tang-nano-20k/nano-20k.html), [instructions](https://wiki.sipeed.com/hardware/en/tang/tang-nano-20k/example/unbox.html), [code examples](https://github.com/sipeed/TangNano-20K-example/).

## Questions

Questions and bug reports are welcome in the issues, or by email to
[noaidi@thj.no](mailto:noaidi@thj.no), and we answer them.

## License

[CERN-OHL-S v2](LICENSE.txt)
