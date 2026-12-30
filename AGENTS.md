# Rules

- Seeds are a diagnostic of the tool, never part of the build. The seed sweep is a monitor, not a gate: it starts after the board take.

- The AAC litmus test: anything that would get lost in a 128 kbps stereo AAC-LC encode of an exposed note is insignificant to the sound of the synth. It does not cover what costs headroom (DC offset, sub-20 Hz): inaudible, and still a defect.

- Agents never source ESP-IDF's `export.sh`.

- Agents use Numpy, Scipy and Essentia for audio analysis. Essentia is the agent's ear, not the human's: an agent hears nothing, so a description of the recording is all it has to judge a sound by. Reach for the perceptual descriptions first (log attack time, sensory dissonance, inharmonicity, tristimulus, EBU R128 loudness), which say what the sound is like, and the signal's own (pitch per frame, centroid, envelope) after them, which say only that the output is as expected.

- Suspect the measurement before the design: a silent take or a wrong value is the capture path, the flashed build or the MIDI parser until each is ruled out.

- Every take carries a control that must not move and a known value that must be right.

- Plot what a run gave and look at the picture, the same one the human gets. A plot shows a mistake; it does not say how something sounds.

- Agents write canonical C++ with the STL, *never* janky C hacks (C-style buffer juggling, sentinel values). C++ where it protects (RAII, std::string/std::string_view, std::optional, strong types, no raw buffers); a libc or POSIX call where it is the precise tool for the job (strcasestr, fsync, rename): chip (newlib) and host (glibc) are both POSIX. C code that does not conform goes on the agent's task list: agents *will* port C modules to C++ at every chance (dependencies excepted).

- Check what the processor does before using a function. The ESP32-S3's FPU has no transcendental functions (sine, cosine, exponential, power, logarithm): none where samples, chunks or messages are processed.

- Check the Espressif DSP library (esp-dsp) for a function before writing one.

- No coefficient is computed in a tight loop.

- A reboot under load says the code needs improving. No workaround that hides it.

- Avoid `double`; the ESP32-S3 has no double FPU: "These calculations are emulated in software and are very slow" (https://docs.espressif.com/projects/esp-idf/en/stable/esp32s3/api-guides/performance/speed.html).

- Code in C-like languages is formatted in the style of the Oracle Java API Documentation.

- Agents *always* write canonical SystemVerilog, never janky Verilog hacks, and *will* change Verilog constructs to canonical SystemVerilog at every chance (dependencies excepted).

- When designing an IP core (such as the CSP), rely mostly on Berkley, Princeton and Stanford research.

- The SPI bus between the ESP32 and the APU:
  - Two parties, one narrow channel. The ESP32 has the connections to the outside world, and the APU has the arithmetic. SPI between them is a necessary evil.
  - Say as little as possible. The ESP32 sends a setting once, and only when it changes. Whatever changes from pass to pass is computed on the CSP's side.
  - The ESP32 instructs, the CSP decides. A value takes effect when the CSP takes it out of the queue in its own write window, not when it is sent.
  - Nothing is sent in vain. The ESP32 counts what it has queued and commits before the 511 are full. A refused value is a fault to fix, never ordinary traffic.

- Apply principles of universal design in user interfaces (and user-adjacent interfaces such as MIDI).

- B-SRAM blocks can be used as a large LUT with 10 inputs and 18 outputs to replace complex logic.

- All source files shall carry the following copyright notice:

```
Copyright © 2026 Thor H. Linløkken <thj@thj.no>
License: CERN-OHL-S v2
```

# Finding your feet

## The words

- `docs/glossary.md` defines every term the project uses in its own sense.

## The instrument

- `README.md`: what it is, how to build it, where the documents are.
- `docs/build.md`, `docs/console.md`, `docs/dependencies.md`: building and running it, the console, what to install.
- `docs/design.md`: the single architecture reference. It links the rest:
  - `memory_map.md`: control plane, sink words.
  - `csp2_isa.md`, `csp2_architecture.md`: the CSP.
  - `firmware_architecture.md`.
  - `midi_schema.md`, `param_conventions.md`, `control_map.md`: the player's surface.
  - `storage_format.md`: preset files.

## The tools

- `tools/README.md` says what lives where by what it needs.
- `tools/lab/README.md` is the guide to driving the board.
- The build finds ESP-IDF and the CAD suite itself. `tools/esp_idf.sh idf.py …` runs any idf.py command.
- `tools/lab/placement_sweep.sh` is the seed sweep. Its heading says how it runs and where its verdict goes.

## The craft

- How these instruments are played and programmed, in other people's words: Gordon Reid's *Synth Secrets* (Sound On Sound, 63 parts, <https://www.soundonsound.com/series/synth-secrets-sound-sound>); the Nord Lead 2 manual's "About Subtractive Synthesis" (<https://www.nordkeyboards.com/wt/documents/217/Nord%20Lead%202%20English%20User%20Manual%20v1.0.pdf>); the ARP 2600 owner's manual (<https://cdn.korg.com/us/support/download/files/cb766ad31ea603642fe01f107abe7d86.pdf>); the JP-8000 Basic Synthesis notes `param_conventions.md` cites (<https://cdn.roland.com/assets/media/pdf/JP8000_Basic_Synthesis.pdf>).
- Guidance, not rules. They describe other instruments, and no two models overlap: read them for what a sound needs and why, then translate to our controls ([param_conventions.md](docs/param_conventions.md) says what ours do). Do not stop at a field a guide names that we do not have.

## You are deaf

- Judge a sound by the take, never by a plot.

# Paradigms

- A synthesiser is a 3D renderer for music. A raytracer that traces no rays has failed, however green its tests: a sample is to a sound what a pixel is to a picture.

- A method proven in one domain is a candidate in another, the eye and the ear above all: the two senses share their machinery (a logarithmic response, masking, a common-and-difference split). A candidate is tried against what it would replace, in simulation or on the instrument, before it is believed. Reminders, as pairs:
  - Luma and chroma; mid and side.
  - Supersampling a picture; oversampling an oscillator.
  - A mipmap; the size of an FFT, a wavetable band-limited per octave.
  - GLSL's `mix` and `smoothstep`; a crossfade, a curve eased at both ends.
  - CIE XYZ and CIELAB, a colour as three numbers on an even scale; a sound's spectral shape and envelope (tristimulus, the mel scale).
  - A slow serial port's FIFO; the buffer between two stages of a DSP pipeline.

- The goal is what the player hears, not exactness. Where the ear takes the level and the outline and not the detail, a stand-in of the right texture serves as well as the exact thing, and costs less: it will measure wrong as a waveform and sound right. Check it on the ear's terms (energy per band, the envelope over time, the attack, loudness) before it goes to the human, whose ear is the last check. The reverb's tail is noise under an envelope; Vorbis keeps a band's energy when its detail is lost; AV1 strips film grain and has the decoder paint new grain.

- What an agent can check for itself is checked before a recording goes to the human. The human's ear is the last check, never the first.

- A voice is a little monophonic synthesiser of its own that just happens to be controlled by the same channel as the others: they meet at the channel and nowhere else.

- A channel is a little polyphonic synthesiser of its own that just happens to draw on the shared voice pool, just happens to share the MIDI cable with the synths beside it, and just happens to be plugged into the same mixing desk: they meet at those three and nowhere else, and nothing beyond the channel sets what it sounds like.

- The player hears no mechanism: MIDI messages (via cable or keybed) are the trigger for the synthesis engine, and the sound is the engine, the cabinet and the room.
