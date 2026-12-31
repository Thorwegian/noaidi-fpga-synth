# Noaidi — Consolidated Design Document

Copyright © 2026 Thor H. Linløkken <thj@thj.no>
License: CERN-OHL-S v2

The single reference for the synth's architecture. The SPI/BSRAM
control plane and the sink words are detailed in
[memory_map.md](memory_map.md), the modulation model (the CSP) in
[csp2_isa.md](csp2_isa.md) (the instruction set) and
[csp2_architecture.md](csp2_architecture.md) (the machine). For numeric
constants the code is the source of truth: `rtl/synth_pkg.sv` and the
generators in `scripts/`.

## At a glance

```
MIDI in ──► ESP32-S3 ──SPI master──► Tang Nano 20K (GW2AR-18C)
            (MIDI parse, voice        └─ 256 time-multiplexed
             allocation, CC/SysEx        partials: osc → 2× SVF →
             mapping, effects —         stereo gain, behind the CSP:
             "firmware")                 a processor that computes
                                         every control signal
                                         ("gateware")
                                         ──► I2S @ 96 kHz ──► DAC module ──► line out
                                         ──► S/PDIF @ 96 kHz, coaxial
                                         ──► S/PDIF @ 48 kHz, the lab's optical capture
                                         ◄──► TDM audio @ 48 kHz with the ESP32: the
                                              output and two stereo effects sends go
                                              out, the effects return comes back
```

- **Gateware** (SystemVerilog, `rtl/`): a time-division-multiplexed
  partial pipeline on a 768-slot timebase at 73.728 MHz
  (= 768 × 96 kHz) computes 256 partials per sample, two cycles each —
  oscillator (saw/pulse/tri/sine), two TPT/ZDF SVFs, stereo panning. A
  partial is ten pointers into the **sink area**, which the **CSP** (the
  Control Signal Processor, `rtl/csp`) publishes: a pipelined processor
  that runs its program every fourth sample, a pass of 3072 cycles at
  24 kHz ([csp2_architecture.md](csp2_architecture.md) section 5),
  and computes envelopes, LFOs, pitch, cutoff, gain and pulse width from
  the registers the firmware writes. The program is a DSP graph the
  firmware's sound
  engine wires at boot with everything a knob reaches
  (`app/main/sound_engine.cpp`), so that no knob and no preset change
  loads another; the graph lays it out
  and builds the rows (`app/main/csp/dsp_graph.hpp`).
  The instruction set is [csp2_isa.md](csp2_isa.md), the
  machine [csp2_architecture.md](csp2_architecture.md).
- **Firmware** (ESP-IDF, `app/`): MIDI in on two DIN inputs and BLE, an event bus,
  the synth model (presets, banks, the CCs' laws), the sound engine
  (`SoundEngine`: a tree of parameters in musical units that take effect on
  a commit, note events, and the voices, a voice = 8 detuned partials with a
  keystroke-instance lifecycle), and the
  engine link — sole owner of the SPI bus: it loads the control program and
  sends what changed, committed by one swap. See
  [firmware_architecture.md](firmware_architecture.md).
- The FPGA has no concept of notes, MIDI or CCs. Every musical
  decision is firmware. Control plane ABI:
  [memory_map.md](memory_map.md); MIDI/user mapping (in
  design): [midi_schema.md](midi_schema.md).
- **Boards:** a Sipeed Tang Nano 20K (GW2AR-18C) and an ESP32-S3
  module in the ESP32-S3-DevKitC-1's shape, with an ESP32-S3R8 (8 MB of
  PSRAM) and 16 MB of flash
  ([docs/yd_esp32_s3.md](https://github.com/Thorwegian/noaidi-fpga-synth-kicad/blob/main/docs/yd_esp32_s3.md)
  in the board's repository). The firmware's
  partition table (`app/partitions.csv`) uses the first 6 MB of the
  flash.

## Terminology

The project's own words (partial, issue slot, voice, the scope ladder,
source and sink, preset and patch, the sizes, the CSP's and the lab's
terms) are defined in one place, [glossary.md](glossary.md).


## Vision

A hardware synthesizer with a **house sound** — a characteristic,
identifiable sonic character in the tradition of the Minimoog, rather
than the anonymous cleanliness of most software. Inspirations: Clavia
Nord Lead, Roland JP-8000, Sequential Prophet, EMU10K1 (for its DSP —
SoundFont is Creative's format, consulted only as a rare written spec
of parameter mappings); on the software side Sylenth1 and Surge XT.

- **Behave like a SoundFont player for run-of-the-mill behavior,
  where applicable**: SF players "handle things in
  a reasonable way. If our synth behaves a bit like that, it won't
  surprise anybody." The SF2 spec's value is that it is WRITTEN —
  most synthesizers never wrote theirs down. Where SF2's
  sample-playback worldview diverges from VA practice, VA wins.
- **"A controllable machine"**: every
  contribution to the sound — velocity, wheel,
  envelopes, LFOs — becomes a parameter with a true zero, so each can
  be isolated when testing and nothing is hardwired. Once the amount
  each contributes is controllable, a range that is off can be
  pinpointed.

- **The overall design goal is a TABLETOP synthesizer**.
- **The direction: "a virtual analog synth with a massive sound"**.
  The FPGA sound generator is ultra-flexible and
  unconventional; what the ESP32 presents to the player is a fairly
  conventional virtual analog synthesizer. User-facing behavior
  follows synth convention; the unconventional machinery stays under
  the hood.
- **The narrative: "plugins won" — and we're proving it wrong**.
  Very few hardware synthesizers on the market
  have the capabilities being implemented here.

### Control surface

The physical control surface (motorized faders) is a co-processor
project of its own. It speaks the same CC/SysEx schema as MIDI, so
it connects without firmware changes. Motorized faders display
*recalled* state, so they depend on a stored-configuration structure.

**Dev-time control surface:** an
Open Stage Control browser panel on the dev host — every CC as a
labeled knob with its real range and default, a tab of them for each
of the sixteen parts, generated from the CC schema, so the panel file
doubles as living documentation of
`midi_schema.md` and becomes the spec the motorized-fader panel
later implements. Context: modern DAWs/plugin formats have largely
dropped external-MIDI-out (the DAW and hardware ecosystems split), so
development knobs come from our own panel. **Transport**: MIDI over
BLE, both ways: the panel's knobs go to the synth and the
synth's state comes back as the same CCs (parameter feedback, so a
Program Change moves the knobs; `midi_schema.md` "Parameter
feedback"). BlueZ's MIDI plugin on the dev host exposes the connected
Noaidi as one ALSA port, which `tools/osc_panel/run.sh` gives Open
Stage Control as input and output. The two wired MIDI inputs, `din1`
(UART1 on GPIO18, `midi_din1_init(18)`) and `din2` (UART2 on GPIO1,
`midi_din2_init(1)`), each have a parser instance of their own on the
same event bus. On the lab bench a CH345 USB-MIDI adapter in `din1`
belongs to the test scripts and the keyboard is in `din2`, so panel
traffic and test traffic never contend.

### Default voice

The power-on timbre is the factory preset `Pads/Supersaw.toml`
(`app/storage/`, loaded through `system.toml`'s startup preset;
[storage_format.md](storage_format.md)), a **7+1 supersaw with a sine
sub**: osc1 is the 7-voice supersaw, osc2 a pure sine one octave below
(fattens the saws without muddying the mid), through a **24 dB/oct**
lowpass. CC 74/106 addresses the cutoff as a note, a semitone a coarse
step to note 128 at the top. The mod wheel deepens the preset's slow
vibrato by up to ±50 cents; what a wheel moves is its preset's to say
([storage_format.md](storage_format.md), `[wheel]`). The startup
preset's cutoff sits on middle C, so at 100 % key tracking the filter
follows the note it plays.

## System topology

```
MIDI in ──► ESP32-S3 ──SPI master──► Tang Nano 20K (GW2AR-18C)
            (MIDI parse, display,     └─ all audio synthesis
             voice allocation,           ──► SPDIF + I2S out
             effects)               ◄──► TDM audio bus: the output and two
                                         effects sends to the ESP32, the
                                         effects return back to the mix
```

- **ESP32-S3**: MIDI (two DIN inputs at 31250 baud, and BLE), future display, every
  *musical* decision — voice allocation, unison grouping, CC mapping — and the
  effects on its end of the TDM audio bus (Audio outputs, below).
  Talks to the FPGA as SPI master (the link and its measurements:
  `memory_map.md`).
- **Tang Nano 20K**: a dumb-but-fast 256-partial synthesis engine. It has
  no concept of notes, MIDI or CCs.
- **Audio outputs: two S/PDIF streams of one mix.** The 96 kHz stream on
  pin 27, through the consumer-level divider to the Focusrite, is the
  listening path; the 48 kHz stream on pin 86, a TOSLINK into the lab
  computer's ICUSBAUDIO7D optical input, is the lab's bit-perfect capture
  (tone −0.0 dBFS on the exact FFT bin, tone-off capture bit-exact zeros).
  **Everything inside the FPGA runs at 96 kHz.** What leaves it at
  48 kHz (this tap, and the bus to the ESP32) comes down by 2, and the
  effects return, which arrives at 48 kHz, goes up by 2, all through one
  63-tap half-band FIR (`rtl/dsp/halfband_resampler.sv`): flat to
  20 kHz, 78 dB down from 28 kHz, computed serially with one multiplier
  and the words' histories in one block RAM. A pass through it delays by
  31 samples at 96 kHz. The USB playback does not pass through it: it is
  interpolated and added after the limiter, five 96 kHz samples from the
  return word to the 96 kHz outputs (`rtl/top.sv`, `usb_audio_core.hpp`). A plainer change of rate (a
  pair's average on the way down, a repeat or a mean on the way up) is
  only a few dB down at 24 kHz, so the upper partials fold back into the
  band as inharmonic mirrors, or stand above it as images.
- Sample rate **96 kHz**; SYSCLK **73.728 MHz = 768 × 96 kHz**, from
  the board's MS5351 CLK0 on FPGA package pin 10.
- Per-board one-time setup, `make fpga-clock`: `pll_clk O0=73728K -s` (whole kHz only —
  decimal-M is invalid syntax; the `-s` is load-bearing: without it
  the setting reverts on the next power blip) on the BL616
  console (Ctrl+X Ctrl+C Enter at 115200). A board without this has
  pin 10 alive at the WRONG frequency: everything frequency-agnostic
  works, audio rates are all wrong, and SPDIF shows the classic
  carrier-present-but-no-lock.
- **Why not ~100 MHz**: five ear-verified
  silicon timing failures that STA passed — the fabric has no margin
  for the filter's 36×36 DSP cascades at 98.304 MHz, and each fix
  found a new marginal path. 768 slots at 73.728 MHz keeps 96 kHz
  exactly, gives every path 33% more settling time, and still leaves
  ~500 idle slots per sample.
- **A gateware PLL is never a valid workaround.** A wrong-frequency
  pin 10 means the clock chip wasn't programmed (or lost its `-s`) —
  fix the board setup, not the gateware.
- **One timebase**: one 768-slot counter (`timebase.sv`) yields the sample tick, the 256 issue slots, the SPDIF cell tick
  (every 6 slots; 768 = 128 cells × 6), and their
  half-rate twins for the 48 kHz output (sample every 1536 sysclk,
  cell every 12; same counters, so the 48 kHz frame boundary sits on
  the 48 kHz cell grid by construction). No other audio-rate counter
  exists in the design.

## Number formats

| Quantity | Format | Notes |
|---|---|---|
| Audio transport | Q4.14 (18-bit) | Gowin DSP register width. The filter-output clamp of ±8.0 gives +12 dB of resonance headroom; zero-resonance loudness is unchanged (the mix shift compensates); 14 fraction bits ≈ 86 dB per-partial SNR, under the analog floor |
| Filter states | Q8.28 (36-bit) | Gowin DSP register width |
| Pitch / cutoff | UQ4.10 log₂ | 4-bit octave + 10-bit fraction; linearized via BSRAM LUTs (24-bit phase-delta LUT, 16-bit compressed cutoff-coefficient LUT `svf_fc_lut`), recycled per octave via barrel shifts |
| Resonance | UQ4.10 log₂ | octaves of Q above Butterworth ("break with convention"); q1 = √2·2⁻ʳ via 17-bit q1_lut + barrel shift; 0 = Butterworth, top of range = self-oscillation |
| Phase accumulators | UQ0.24 | |
| Gains | Q4.14 linear | a partial's gain on each side is its voice's word × its channel's, signed; the voice's word is 1.0 at the most, so the product stays in the channel's ±8.0; the preset's gain and the channel's volume, in dB, and what the pan and the voicing take off them are turned into linear words in firmware (`sound_engine.cpp`) |
| Envelope rates | Q4.32 | the fraction of the distance left that a pass covers; the preset holds a segment's time in seconds, and `csp::envelope_rate` makes the program's dword rate of its time constant |

## The partial pipeline

The partial pipeline is a time-division-multiplexed (TDM) pipeline:
one datapath, 256 partials, one per clock. 768 sysclk per sample
period; a partial enters the pipeline on each of time slots 0–255.

**Partial budget**: 32 voices of polyphony × up to 8 partials per
keystroke = 256. The pipeline groups nothing and holds no voice state:
the one trace of a voice is the note-on stroke's five-bit field, which
names a run of consecutive partials (a voice's, `p[7:3]`). Unison is a
firmware convention.

**The note-on stroke** (`partial_pipeline.sv`): the one event the
pipeline takes besides its slots. The firmware writes `{toggle, voice}`
(system word `0x001`) at a note-on; two flops bring it in and a change
against the value last consumed is one note-on, so the SPI clock needs no
handshake. The struck voice's slots write their filter state at zero and
their limiter's gain at unity at each slot's next visit, so a
re-struck voice starts with nothing of the last note's tail; the stroke is
positioned by voice, so it reaches a voice whose partials the same note-on
re-points. A repeated value is nothing, and the toggle makes a re-strike
on one voice a new word.

**Why it looks like this**: the pipeline is a general sound engine, not
a polysynth's voice card. Every partial is one oscillator → filter →
gain unit that takes all its parameters from the sink area, and what
instrument 256 of them make is decided by the control program (the
CSP) and the sink layout, not by the gateware. An entirely different
instrument — a drawbar organ, an additive engine, a drum machine, a
bank of resonators — is a different control program on the same
bitstream. The same machinery also synthesises what a fixed polysynth
cannot: any partial can be any waveform through any filter at any
pitch, retuned and regrouped every pass. On paper the compute is far
beyond a polysynth's needs; spending it is the control program's job.

**Per-partial chain** (26 stages): state/param RAM read → LUT reads
→ oscillator (saw, pulse, triangle, sine, noise; pitch, duty, phase reset) →
the resonance limiter's gain →
SVF 1 → SVF 2 (shared type/cutoff/resonance; 12 dB/oct single section or
24 dB/oct cascade — a separate filter per partial costs nothing in cycles) →
stereo log attenuation (independent L/R, the mono→stereo point) → mix
accumulate (32-bit Q18.14, eight times what 256 partials at their largest
can reach, so the sum cannot overflow) + state write-back. The pipeline
publishes the stereo sum at the sample tick, clamped to the 26 bits the
master limiter takes. Two stages on are the effects sends: the partial's
left and right, after its gains, times its channel's two send amounts, each
send a stereo sum of its own in the mix's format, published with it. A
send has no effect behind it and no way out of the chip but in the mix's
place, round the limiter (`CTRL[8:7]`, [memory_map.md](memory_map.md)). Noise is a waveform like
the other four, with no stage or state of its own: one free-running
generator (`rtl/dsp/noise_source.sv`, a 32-bit maximal LFSR stepped 16
bits a clock) hands every slot a fresh word, and a noise partial plays it
through its filter, envelope and pan as a saw would, at the saw's level.

**The resonance limiter** (`partial_pipeline.sv`, section L): a
feedback limiter per partial in the master's form, with the filter inside
the loop. The filter sees the oscillator at its nominal level (the voice's
gain comes after it), so whatever its output has over the oscillator's
full scale is resonance; the detector reads the output after the filter,
before its saturation (the cascade's word up to the ±96 state clamp, so a
railed ring is seen for what it is), the gain reduction is applied to the
oscillator before the filter, and the threshold holds resonance to at
most +6 dB (twice the oscillator's full scale of 0.5, a constant: a
designer's number, not a performer's). The gain state is one UQ0.32 word
per partial in a block RAM of its own, read at S3B and written back 24
clocks later. The attack is the master's, `gain -= gain × overshoot >>
ATTACK_SH`, with the shift matched to the partial's filter from the two
log-domain words the pipeline holds: `ATTACK_SH = 26 + log2(Q) − log2(fc)`
in octaves (22 at the least), so the attack's time constant tracks the
filter's ring-up (Q / (π·fc)) on every partial, and the gain is never
taken below what the resonance could have added (Q² for the cascade, Q
for the section), which keeps the integrator from winding up while a
railed ring decays. The release, exponential at `2^-(ATTACK_SH − 13)` a
sample (the filter's own pace: 1.5 to 3 dB per filter time constant),
runs only while the resonator is quiet: the filter's two integrator
states stand in quadrature at resonance, so a ring over 0.707 of the
threshold keeps one of them over the oscillator's level at every sample,
and between that and the threshold the gain holds, so the attack and the
release never balance against each other. It replaced `reso_att_lut`, an
attenuation by the resonance code alone.

**The post-mix chain** (`top.sv`): blocks that each take and
publish a stereo sample at the tick, an insert chain. First the output
low-pass on the voices' mix (Audio outputs, below), then the effects
return joins, and last the master
limiter with the output clip (`master_limiter.sv`), so that its ceiling
holds at the outputs: a feedback peak limiter with a two-pole gain,
stereo-linked, the ratio infinite, the threshold −6 dBFS. It has two
gain states. The first is the loop's: the loop hears the sum at that
gain (max of |L|, |R|) and steps it so that its log integrates the
overshoot (`first -= first × overshoot >> 16`), which makes the attack's
loop gain the same at every signal level, a time constant of 16 samples
(0.17 ms) on the last dB and faster on the first ones of a big hit; its
release is an RC toward unity in amplitude, 16 384 samples (171 ms). A
comparator with a fixed step was tried first and limit-cycles. The
second state is the gain the sound is given: it follows the first a
pole behind, 16 samples on the way down and 16 384 on the way up. The
first state follows the rectified waveform inside a low note's cycle,
and applied to the sound that movement is a growl on a loud low chord;
the second state's way up starts flat, so it stays where the peaks put
it. The loop does not hear the second state: with the second pole
inside the loop the gain dives past where it settles. The first samples
of a step over the threshold reach the clip (`sat24`, the guaranteed
catch: 32 samples from 16 dB over). All four time constants are
parameters until the firmware sets them.

The limiter takes the sum as Q12.24, whose full scale is a half, so a
step of it is a step of the outputs' 24-bit word: at unity the sum goes
out bit for bit, and under it the word is the whole product of the sum
and the gain, rounded. `top.sv` gives it the mix's 14 bits of fraction
with ten zeros under them, the place of the bits a finer mix will
bring. One 36 × 26 multiplier does a sample's five products in turn.
Then the half-band tap. The second state is published linear on
`DIAG_LIMITER`; the firmware takes the log for its health line and the
console's meter.

**State RAM**: semi dual-ported BSRAM. A state is read at the stage
that uses it and written at the stage that makes it, so that no stage
carries a word it does not work on; the reads are a fixed number of
clocks ahead of the write, so the two never meet on a row. The memories
are built on that: no logic settles what a read of the row being written
would return (`no_rw_check`), and the simulations check on every clock
that there is none (`rtl/dsp/partial_pipeline.sv`, its heading).

**Parameter smoothing**: articulation comes from the control program's
envelopes, updating every pass (24 kHz, every fourth sample; the pass is
[csp2_architecture.md](csp2_architecture.md) section 5) with no SPI
timing in the loop, so
nothing audible needs a smoother. Firmware-written registers (wheel, bend)
are not smoothed; they reach the CSP together, between two passes.

## Control plane — SPI + BSRAM

Authoritative detail: [memory_map.md](memory_map.md). Key stances:

- **The wire is in nines.** Every block RAM on the chip is 9, 18 or 36
  bits wide, so the link is too: an 18-bit address that counts dwords,
  then 36-bit payload dwords, nothing straddling a boundary.
- Transaction: the command nonet (`[8]` R/W, `[7]` auto-increment), two
  address nonets, then dwords of four nonets each, streaming while CS
  stays low. MISO's first nonet is always the ID nonet, a link check on
  every frame. The format and the address map are memory_map.md's.
- CDC: solved structurally, once — dual-clock semi dual-port BSRAM
  (write sclk, read sysclk; true dual-port does not infer on this
  toolchain) for the write queue, the program and the pointers. The
  CSP's registers are written by the CSP, in the system clock.
- The CSP's results are paged (ping-pong: active page and shadow page
  of the sink area), flipped at the end of every pass. The firmware's
  writes are queued and committed by one swap, which the CSP applies at
  the end of its next pass: **every change is effected through a swap**.
  Atomicity is the swap's job — BSRAM does not give read-during-write
  coherency.

## Modulation

**Each part computes at its own time.**

| Part | Its time | What it computes |
|---|---|---|
| the firmware (ESP32) | **MIDI time**: at a message (a key, a knob, a bend, a preset) | the values the message changes, each written once to the register or sink it belongs to |
| the CSP (FPGA) | **modulation time**: once a pass, 24 kHz | what moves between two messages: the envelopes, the LFOs, each voice's fade into its LFOs, and its pitch, cutoff, gain and pulse widths, which are made of them |
| the partial pipeline (FPGA) | **sample time**: every sample, 96 kHz | the sound itself: every partial's oscillator, filter and gain, and the mix |

Every value the firmware writes crosses the SPI link (Control plane, above),
so it writes a value once, at the value's own scope (the scope ladder,
[glossary.md](glossary.md)): a key's values to its voice's registers, a
bend's or a knob's to its channel's. From a channel to its voices the
control program does the arithmetic, once a pass, so the firmware never
writes a channel's value again for every voice: the bend is one register of
the channel, added to each voice's pitch, and key tracking is one register
of the channel, multiplied by each voice's note and by the channel's bend.

**Codified as [csp2_isa.md](csp2_isa.md)** (the instruction set) and
[csp2_architecture.md](csp2_architecture.md) (the machine). In brief:
partials are dumb sinks — a waveform, a filter type and ten pointers into the
sink area. Every dynamic value is computed by the CSP, a processor with 3072
registers running its program once per pass (3072 cycles, 24 kHz): the
envelopes (RC, one step a pass), the LFOs (four shapes), and each voice's
pitch (note + bend + pitch LFOs + tune), cutoff (envelope + key tracking +
cutoff knob + cutoff LFOs), gain (envelope × velocity × volume, less an
amplitude LFO's dip) and pulse widths, each LFO weighed by the voice's
fade. A partial's effective
pitch is its voice's word plus its channel's (detune), its cutoff likewise,
its gain the product of its voice's and its channel's, each saturating into
the parameter's legal range; the extremes clamp, nothing wraps. One format
(signed Q4.14 words; octaves for pitch, cutoff and resonance, linear for
gain). Velocity and other per-note values are firmware writes to a voice's
registers. The firmware's side is `app/main/sound_engine.cpp`; the chip-level bench
(`make -C rtl sim-top`, `rtl/tb/tb_top.sv`) plays bus writes on the Verilated
chip.

### Modulation authority rule

**Any amount that modulates pitch/cutoff must be able to drive the
destination rail to rail.** The cutoff code is UQ4.10 = 16 encoded
octaves (~11 audibly useful); an amount CC that can't span that is
wrong by definition — "if the CC for MOD→CUTOFF is the only input,
it has to span the full range." Over-authority is safe: base + modulation
saturates at the 0..0x3FFF clamp, like an env-amount knob pinning.
CC 107 has full authority (square-law taper, ±16 octaves at the
rails; the CSP's word holds ±8, and with the cutoff knob's ±8 the sum still
pins both rails); the same rule applies to
every future pitch/cutoff amount. 7-bit resolution at full span is
0.25 oct/step — acceptable for depths; the MIDI fine-pair convention
(as CC 74/106) is the fix if stepping ever becomes audible.

### Velocity routing

**Velocity is a source with per-destination sensitivity amounts**
(vel→amp, vel→MOD-env depth), preset fields with
CCs; zero = off, which isolates it when testing. **Velocity scales the
MOD envelope's depth multiplicatively** (the DX7-through-modern-VA
convention: soft note = shallower sweep, same shape) — firmware
scales the MOD envelope's per-voice velocity word at note-on, no gateware
change. The amp path is already multiplicative-equivalent (log-domain
subtract = linear scaling) and just gains a sensitivity amount.

## Audio outputs

- **SPDIF**: pin 86 carries the 48 kHz stream (channel status 48 kHz),
  pin 27 the 96 kHz stream; biphase-mark, M/W/B preambles,
  valid channel status (consumer PCM / 24-bit). What a receiver requires and
  why is documented in `spdif_tx.sv`.
- **I2S** (pins 54–56): self-clocked master, BCLK = sysclk/12.
- Both latch the same stereo mix on the timebase's sample tick.
- **The TDM bus to the ESP32** (`rtl/tdm/tdm_transceiver.sv`): the output
  and the two effects sends go to the ESP32, and an effects return comes
  back. The FPGA makes the bit clock (pin 31, sysclk/12 = 6.144 MHz) and
  the word select (pin 30, 48 kHz, half a frame low and half high). A
  frame is one 48 kHz sample: four 32-bit slots a line, MSB first, in I2S
  timing, which is the Philips format of ESP-IDF's TDM mode. The words
  are the resampler's, each one 48 kHz sample on its way, down or up.

  | Slot | 0 | 1 | 2 | 3 |
  |---|---|---|---|---|
  | `tdm_apu_d[0]`, pin 77, out | output left | send 1 left | output right | send 1 right |
  | `tdm_apu_d[1]`, pin 74, out | send 2 left | capture left | send 2 right | capture right |
  | `tdm_esp_d0`, pin 73, in | return left | playback left | return right | playback right |

  A pair has its left word in the frame's first half and its right in the
  second, in the two slots an I2S receiver reads, so each line is also an
  I2S stream of its first pair. The output is the sample the 48 kHz
  S/PDIF output carries, its 24 bits at the top of the slot and the
  filter's own fraction in the 8 below. A send is its
  sum as it stands, Q18.14 in 32 bits, and the return has the same format.
  The playback pair has the output's format: the 16-bit sample in the top
  16 bits of the slot, with zeros below. The capture pair is the output's
  limited mix without the sound card's playback, for the USB sound card's
  capture. The return
  (slots 0 and 2) joins the mix at the master limiter's input: the mix
  (Q4.14 + guard) and the return (Q18.14) share the 14 fraction bits, so
  they add as they stand and the limiter takes the sum with the dry mix.
  The return line carries the ESP32's effects output on slots 0 and 2 and
  the computer's playback on slots 1 and 3; the mix is never on it. The
  return's right word arrives one bit clock after the sample tick, so the
  playback's left word is held one 48 kHz frame to meet it. The
  half-band resampler converts the output pair and sends from 96 to
  48 kHz and the return pair from 48 to 96 kHz. On the FPGA the playback
  joins the 96 kHz outputs after the limiter by linear interpolation
  between two neighbouring 48 kHz samples, saturating, so it is neither
  limited nor in the capture; the 48 kHz output path gets it raw after
  the resampler, while capture reads the clean 48 kHz pair before that add.
  `CTRL[8:7]` = 3 puts the return alone on the outputs
  (`memory_map.md`). The line in is pulled down, so it reads zeros while
  nothing drives it. On the ESP32 (`tdm_link.cpp`) the bus is two I2S
  controllers as slaves of these clocks: I2S0 full duplex (line 0 in, the
  return out) and I2S1 receiving line 1, four 32-bit slots in Philips TDM.
  The return carries the effects' wet sum (`effects.cpp`): the two sends
  through the scene's effects at 48 kHz, the bus's own rate. Over a write
  to the storage it carries the save sound instead, a soft 750 Hz tone
  36 dB under full scale, cross-faded in and out, while the effects stand
  still and the USB sound card's capture is silent
  ([firmware_architecture.md](firmware_architecture.md), "The save
  sound"). The Reverb is an impulse convolution at 24 kHz: the send is
  decimated by two behind a one-pole 10 kHz low-pass and the wet
  interpolated back. The convolution is a uniform partitioned overlap-add
  FFT (esp-dsp), in blocks of 2048 for a decay up to 3.0 s and of 4096
  above it, to 8.0 s: the multiply-accumulate's cost goes as the decay over
  the block. A transform of two blocks of real samples is an FFT of one
  block's worth of complex points (`fft_complex.hpp`), which keeps its
  working buffer in the chip's own RAM at the size a block of 2048 needs.
  The partitions' spectra are stored 16-bit in the PSRAM (one response
  table, one history a channel). The response's first two blocks are not
  convolved: taps on a delay line of the send stand in for them as early
  reflections, one every 256 samples (16 of them, or 32), so the wet
  starts with the send, and every partition that is convolved meets a
  block already in hand: the transforms and the products for the next wet
  block are done in steps while that block's input arrives. The impulse
  response is exponentially decaying white noise (a random sign at every
  sample, every sample the envelope's size), 60 dB down at the decay time,
  with the plate's high-pass (a parameter of the Reverb, 350 Hz as it
  loads) and its low-pass (a parameter too, 3.5 kHz as it loads) applied to
  the response as it is generated. The low-pass is one pole whose corner
  falls six octaves across the decay, from the corner that is set to a
  sixty-fourth of it, so the top of the tail dies before its bottom, as a
  room's does; the taps take the high-pass and one pole at the set corner.
  A new decay, high-pass or low-pass is built once the three have been
  still for 250 ms, and the wet is silent while it is built (0.15 s at a
  decay of 2 s, 0.38 s at 6 s, 0.51 s at 8 s, on the board); every other
  effect parameter follows at once. The bring-up sources still answer to the console:
  `tdm echo send1|send2|off|probe`, delayed by `tdm delay <ms>` (0 to
  1000).
- **Output low-pass** (`output_lpf.sv`): a one-pole 6 dB/oct lowpass on the
  voices' mix, `out += (in − out) >>> 3` at 96 kHz → corner ≈ 2 kHz — the
  warm/vintage stop. The shift is ear-tuned: `>>> 4` (~950 Hz) is too
  dark, `>>> 2` (~4.4 kHz) too bright. It sits ahead of the master
  limiter, in the mix's own word (Q4.14 + guard), and the effects return
  joins after it: the ESP32 puts the same corner on its effects' wet sum
  (`effects_engine.hpp`, a one-pole at 48 kHz, within 0.5 dB of this one
  to 10 kHz and 2 dB brighter at 20 kHz), and what a computer plays to
  the USB sound card is not filtered. The test tone replaces the outputs'
  pair after the limiter, so the purity reference is unfiltered.

## Planned work

Planned work is not listed here. The
[issues](https://github.com/Thorwegian/noaidi-fpga-synth/issues) are for
questions and bug reports.
