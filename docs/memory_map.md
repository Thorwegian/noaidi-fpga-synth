# SPI Memory Map — Noaidi Synth

Copyright © 2026 Thor H. Linløkken <thj@thj.no>
License: CERN-OHL-S v2

The ESP32-S3 ↔ FPGA SPI control interface: wire protocol, address map, and
what the words mean. The map is in `rtl/synth_pkg.sv` and
`app/main/fpga_map.hpp`; the decoder is `rtl/spi/spi_bus.sv`, and
`rtl/tb/tb_spi_bus.sv` is its bench.

## Architecture stance

The FPGA is a dumb-but-fast synthesis engine: 256 independent partials, each
an oscillator, a filter and a gain, behind a processor that computes every
control signal. It has no concept of notes, unison, polyphony, MIDI or CCs —
all of that is ESP32 firmware territory (think 256 Minimoog voice cards behind
a MIDI-to-CV converter). Consequences:

- ESP32 does voice allocation, unison grouping, CC→parameter mapping and
  velocity scaling, and expresses the results as **register and sink-word
  writes** to the CSP (`app/main/sound_engine.cpp`).
- **Envelopes, LFOs, pitch and cutoff arithmetic run in the FPGA**, as the
  control program the CSP executes once per pass (four samples, 24 kHz — #268):
  the firmware generates it from the DSP graph
  (`app/main/csp/dsp_graph.hpp`, wired in `app/main/sound_engine.cpp` with
  everything a knob reaches) and the engine link loads it at boot; no knob
  and no preset change loads another. A program lays the
  registers out for itself: where a value's word lives is that program's
  graph's to say, and a load brings every word the firmware owns with it.
  The instruction set is
  [csp2_isa.md](csp2_isa.md), the machine
  [csp2_architecture.md](csp2_architecture.md).
- A partial is **pointers only**: ten pointers into the **sink area**, which
  the CSP publishes. A voice's partials point at the voice's sinks (pitch,
  oscillator 2's pitch, cutoff, gain, each oscillator's pulse width) and at
  their channel's (detune, the gain on each side, resonance, mode, the
  effects sends' amounts).
  Which sink a partial reads is wiring, set when the voice layout changes.
- Note-on/off is a handful of writes to a voice's registers (its note, the
  amounts its velocity sets, its envelopes' stages: attack at note-on,
  release at note-off); the CSP steps the envelopes and ends an attack at
  full scale. The note-on also strokes the pipeline (`STROKE`, `0x001`), so
  a re-struck voice begins with no filter or limiter state of the last note.

## Block diagram

```mermaid
flowchart TD
    MIDI["MIDI source / .mid file"] --> ESP["ESP32-S3 firmware<br/>MIDI parse · voice allocation<br/>preset → registers and sinks"]
    ESP -- "SPI (10–40 MHz)" --> BUS["spi_bus"]
    subgraph FG["Tang Nano 20K"]
        BUS --> Q["write FIFO<br/>511 dwords of 36 bits"]
        BUS --> PGM["IMEM: 1024 qword rows<br/>four word slices<br/>decode ROM 1024 × 18"]
        BUS --> PTR["pointer RAM<br/>256 × 10 pointers"]
        Q --> CSP["CSP: the control program,<br/>once per 3072 cycles"]
        PGM --> CSP
        CSP --> SINKS["sink area<br/>1024 words × 2 pages"]
        PTR --> PIPE["Partial pipeline — 256 partials,<br/>one per two cycles:<br/>osc → SVF → SVF → gain → mix"]
        SINKS --> PIPE
        PIPE --> LIM["master limiter + clip"]
        LIM --> LPF["output low-pass"]
        LPF --> OUT96["96 kHz S/PDIF + I2S master"]
        LPF --> DEC["half-band decimator ÷ 2"]
        DEC --> OUT48["48 kHz S/PDIF (pin 86, the lab's TOSLINK)"]
        STREAM["data stream (CTRL[3])"] --> OUT48
    end
```

## Conventions

- **The wire is in nines.** Every block RAM on the chip is 9, 18 or 36 bits
  wide, so the link is too: a command nonet, two address nonets (18 bits)
  and 36-bit payload dwords, MSB first, nothing straddling a boundary. The
  ESP32's SPI master clocks any number of bits per transfer; the slave counts
  to nine.
- **A dword is 36 bits**: a register or sink write is one dword (`[35:24]` the
  12-bit address, `[23:6]` the 18-bit word, `[5:0]` spare); a register pair is
  two dwords, the pair's halves; an instruction row is two dwords; a decode ROM
  row is one dword with the upper half unused; a status or probe word reads
  back as one dword, 18 or 36 wide as it is.
- **Address width: 18 bits**, in dwords.
- **Transaction format**: the command nonet, the address nonet, then dwords
  while CS is low (a burst: the address increments by one dword). Command:
  `[8] R/W` (1 = read), `[7] auto-increment`, `[6:0] reserved`. A read has one
  dummy turnaround dword before the data. MISO's first nonet is always the ID
  nonet (`0x0A5`), a link check on every frame.
- **Writes outside the ranges below are dropped, reads return zero**: no
  aliasing. The ranges cannot overlap; `spi_bus` checks that at elaboration.
- **Atomicity.** A register or sink write waits in the **write queue** until
  the CTRL swap commits everything queued so far; the CSP then applies the
  committed writes at the end of its next pass, at most 48 a pass, so a
  program never sees a register change under it and a group of writes (a
  note-on) lands together. A partial's pointers are written whole, on the
  SPI clock edge that completes the entry.
- **CDC via BSRAM ports**: the SPI side writes on the sclk-clocked port and
  the system clock reads on the other; the dual-clock BSRAM *is* the
  clock-domain crossing for the pointer RAM, IMEM, the ROM and the write
  FIFO — on the one condition that the two ports are never on the same row
  at the same time (UG285-1.4E p6 and p24, note 1; `csp2_architecture.md`
  rule 2), which each of them meets by construction: the FIFO by its
  pointers, IMEM and the ROM by being loaded with the CSP held, the pointer
  RAM by a whole entry written on one SPI clock edge.

## Top-level map

Addresses are in 36-bit dwords.

| Address | Section | Size |
|---|---|---|
| `0x00000–0x00011` | System registers (read back) | 18 dwords |
| `0x02000–0x05FFF` | Partial pointers (256 × 64) | 16K dwords |
| `0x06000` | The CSP's write FIFO's door: a dword carries its own register or sink address | 1 dword |
| `0x08000–0x087FF` | IMEM: 1024 instruction rows, two dwords a row; a program loads only its own rows, which end with `END` (#271) | 2048 dwords |
| `0x09000–0x090FF` | The decode ROM: the 256 rows an op can name, one dword a row (the block has 1024; the last is where the decode parks) | 256 dwords |

Everything else is reserved. The regions' bases are the first revision's,
widened; the map's rule stands — firm, and landscaped where the chip asks.

## System registers — `0x0000–0x0011`

| Offset | Register | Contents |
|---|---|---|
| `0x000` | `ID` | reserved (the ID byte rides MISO byte 0 of every frame) |
| `0x001` | `STROKE` | written: `{toggle, voice[4:0]}`, the note-on stroke. A change of the word is one note-on to the partial pipeline and a repeated value is nothing; the toggle alternates with every note-on, so a second note on the same voice is a new word. Reads back what was last written |
| `0x002` | `CTRL` | `[0]` commit the write queue (an event: write 1 to commit), `[1]` hold the CSP in reset, `[2]` replace the output with the test tone, `[3]` the data stream on the 48 kHz output, `[6:4]` its source, `[8:7]` the sum the outputs carry (0 the mix, 1 and 2 the effects sends, 3 the effects return) |
| `0x003–0x006` | scratch | read back what was written |
| `0x007` | `TRAP` | written: `[10:0]` the CSP register, or with `[11]` set the sink word by index, that the write trap watches (0: none); read: what it caught — `[35:30]` the hits (mod 64), `[29]` the last was the pass's (the window's or the sink area's), `[28:18]` its cycle in the pass, `[17:0]` its word. The lab's instrument for a write nobody asked for (#238) |
| `0x008` | `DIAG_PASS` | read-only. `[17:0]` passes the CSP has run since reset (two reads a few ms apart must differ, or the CSP has stopped) |
| `0x009` | `DIAG_QUEUE` | read-only. `[9:0]` the write queue's read pointer, Gray-coded; `[10]` the queue is full |
| `0x00A` | `DIAG_LIMITER` | read-only. `[18:0]` the master limiter's applied gain, linear, UQ0.18 (unity `0x40000`; the top 19 bits of its UQ0.24 state). The limiter is a feedback one (`master_limiter.sv`, [design.md](design.md) "The post-mix chain"). The firmware takes the log (`engine_link.cpp` `reduction_codes`, 16 codes of 0.375 dB an octave) for its health line and the console's meter, which reads it twenty times a second, one column per code |
| `0x00B` | `DIAG_DROPPED` | read-only. `[15:0]` writes dropped because the queue was full (saturating) |
| `0x00C` | `PROBE_ADDRESS` | `[11:0]` the CSP register (an aligned pair, in either file of DMEM) the probe reads once a pass; at power-up the pair at `0x05E`, in the inputs, which nothing writes |
| `0x00D` | `DIAG_PROBE_EVEN` | read-only. `[17:0]` the even register of the probed pair, as of the last pass |
| `0x00E` | `DIAG_PROBE_ODD` | read-only. `[17:0]` the odd register of the probed pair |
| `0x00F` | `DIAG_STREAM` | read-only. `[15:0]` the data stream's frames sent since reset |
| `0x010` | `BUILD_TIME` | read-only. `[31:0]` the synthesis's time, seconds since the epoch, UTC (#596) |
| `0x011` | `BUILD_HASH` | read-only. `[31:0]` the low 32 bits of the source commit the synthesis read; 0 when the sources were modified (#596) |

The diagnostic words cross from the system clock through two flip-flops and are not coherent across bits; read twice.

A build's identity is the gateware's, and it travels with the bitstream: the
firmware's banner names its own file, so a take names the machine it ran on
by these two words, which the firmware prints at boot and `info` and
`csp diag` repeat. A synthesis of a modified tree writes no hash, since its commit no
longer describes what was built; the time still names the build.

`STROKE` is the partial pipeline's event input (#624), and it is not a word
of the CSP's address space: the firmware writes it outside the write queue,
at the note-on it belongs to, because the pipeline acts on it at once where
a queued word waits for a swap and a pass. On a change of the word the
pipeline clears the struck voice's per-partial state at the next visit of
each of its slots and no other voice's: both sections of its filter to zero
and its resonance limiter's gain to unity (#623). The stroke is positioned
by voice, not by slot, so a note-on that re-points a voice's partials
reaches them whatever their layout. The toggle makes a re-strike of the same
voice a new word, since a value the pipeline has already consumed is not an
event.

`CTRL[1]` is 1 at power-up: the CSP runs no program until the firmware has
loaded one and written `CTRL = 0`. A held CSP applies every committed write in
the pass it is committed in. `CTRL` reads back its last value without the
commit bit. Every `CTRL` write sets every level: pass the hold, the test
tone, the stream and the monitor along with a swap.

`CTRL[8:7]` puts an effects send on the outputs in place of the mix, for the
lab: a send has no other way to the ear. It goes round the master
limiter, which a send never meets: the sample's full scale is the sum's
8.0, clipped there, then through the same low-pass, DAC and S/PDIF. The
mix's full scale is 0.5, so a send is heard 24 dB under its part in the mix.
The effects return, the pair the TDM bus brings in (`design.md`, Audio
outputs), joins the mix before the master limiter; 3 puts it alone on
the outputs the same way as a send.

## Program — IMEM `0x08000–0x087FF`, the decode ROM `0x09000–0x090FF`

An instruction is a qword ([csp2_isa.md](csp2_isa.md) section 2), held as
four word slices of one row in four blocks of 1024 × 18. A row is two
dwords: the first carries bits `[71:36]`, one word to each of the
upper two blocks, the second bits `[35:0]` to the lower two; row `pc` is
at `0x08000 + 2 pc`. The decode ROM's rows (a block of 1024 × 18 of which the row's eight-bit `op`
reaches the first 256; the operations as `csp2_isa.md` section 4 lists them) are
one dword each at `0x09000 + op`, the upper half of the dword unused. The last
row is not written: the decode parks on it while the CSP is held. Both are loaded as one image with the
CSP held: the memories take writes only then, so a pass never runs half an
old program and half a new, and instructions past the end of the program
are zero, which is `NOP`.

## Write FIFO — the door at `0x06000`

A dword written to the door queues a write of its 18-bit word (`[23:6]`) to
the register or sink word its top 12 bits (`[35:24]`) name (`0x000–0xFFF`),
as the CSP's address space has it ([csp2_isa.md](csp2_isa.md), the register
map); a batch is one frame of dwords to the door without auto-increment, in
any order of addresses, and the dword is the FIFO's entry as it is, the block
in its 512 × 36 configuration:

| `a` | What |
|---|---|
| `0x001–0x03F` | free: constants are immediates in the row, and the graph lays nothing here |
| `0x040–0x05F` | inputs (read only; a write is dropped) |
| `0x060–0x7FF` | the graph's: a source the firmware sets, an operator's output, a record |
| `0x800–0x8FF` | voice sinks (the CSP's): 32 × 8 |
| `0x900–0xBFF` | channel sinks (the firmware's): 16 × 48 |
| `0xC00–0xFFF` | the graph's, DMEM's high file: a loop's records |

DMEM is two files of registers, the low one below the sink area and the high
one above it. Where a word of them lives is the graph's to say
(`app/main/csp/dsp_graph.hpp`): a direct operand reaches the first 1024
words, and a loop's copies lie in records of one layout from the top of the
high file down, and from the top of the low file when the high file has no
room for them. The sink area's layout is `app/main/sound_engine.hpp`'s. Sink words the
firmware writes land on the sink area's shadow page, like the CSP's own, and
are taken over at the page flip; a partial never reads a page being written
(`csp2_architecture.md` rule 2). The CSP's own sink words are written every
pass by the program, and the firmware must not write them: a voice's block
is the program's, with what an LFO moves in it (the pitches, the cutoff, the
gain, the pulse widths), and a channel's block is the firmware's.

The FIFO holds 511 dwords (its 512th row is the one the parked reader sits
on), so a batch larger than that needs a swap and a wait between chunks. The write window applies 48 a pass, a pass being 20.8 µs:
a 1 kHz tick can send 480 and the FIFO is empty again before the next.

## The data stream — the 48 kHz S/PDIF output as a pipe

With `CTRL[3]` set, the 48 kHz S/PDIF output carries data instead of audio:
one 32-bit word a sample, the left channel's top 16 bits its high half and
the right channel's its low half, straight onto the transmitter (no
decimation average). The dev box's receiver keeps exactly those bits
(`tools/lab/spdif_capture.py`, measured bit-perfect on #233). The words
come in frames of 64 (`rtl/spdif/spdif_stream.sv`):

| word | contents |
|---|---|
| 0 | the sync word `0xB7E15A3C` |
| 1 | `[31:16]` the frame's sequence number, `[1:0]` the source |
| 2–62 | the payload, 61 words |
| 63 | the CRC-32 of words 0–62: IEEE 802.3's polynomial `0x04C11DB7`, MSB first, initial all ones, no final inversion |

The source (`CTRL[6:4]`) is taken at the sync word and holds for the frame:
0 is a 32-bit maximal LFSR (`x^32 + x^22 + x^2 + x + 1`, seed 1, stepped 32
times after every word of positions 0–62, whichever source is sent), 1 is
the pass counter, 2 is the probe's pair (its even word on the frame's even
positions, its odd word on the odd ones, 18 bits each), 3 is the engine's
view — the sink word at the probe address's low ten bits, as the partials
read it, in `[31:14]`, and the mix's top 14 bits in `[13:0]`, the left
channel on even positions and the right on odd ones: the S/PDIF output as
the debug port; 4 is DMEM — the probe walks its two files a register a
pass, each word the register's address in `[31:20]` and its word in `[17:0]`,
the whole of it in a little over 3072 passes (the probe holds its register while the word two samples on would be a header's, so none is missed), held or running, which is how
`chip_check.py --stream` reads a frozen chip back. A receiver that lost or repeated a sample fails
the frame's CRC and re-synchronises on the next sync word; the sequence
number says how many frames went. `DIAG_STREAM` (dword `0xF`) counts the
frames sent.

## Partial pointers — `0x2000 + 64 p`

Partial `p` (0–255) takes four dwords, 30 bits of each used: three 10-bit pointers to a
word (the first at the dword's bottom). The fourth dword completes the entry:
the pointers, ten in all, become the partial's together.

| Dword | Bits `[9:0]` | `[19:10]` | `[29:20]` |
|---|---|---|---|
| `+0` | pitch (voice) | pitch (channel: detune) | cutoff (voice) |
| `+1` | gain (voice) | gain left (channel) | gain right (channel) |
| `+2` | duty | resonance | mode |
| `+3` | sends (channel: the first send's amount) | — | — |

A pointer is an index into the sink area (0–1023, the address minus
`0x800`). Every pointer is at the sink area's last word (`0xBFF`, which nobody
writes: zero) at power-up, so a partial nobody has pointed is silent.

The sends' pointer names two words: the first send's amount and, in the word
after it, the second's. So a partial reads eleven words (all Q4.14):

| Sink | Word | Effective value |
|---|---|---|
| pitch | voice + channel | octaves from middle C, plus the pipeline's reference (`0x1400`, UQ4.10): note, bend and pitch LFOs, tune and unison detune. Oscillator 2's partials read a voice word of their own, which an LFO onto that oscillator's pitch moves alone |
| cutoff | voice | octaves from middle C, plus the same reference, clamped to the flat `FC_MAX`: one cutoff a voice, whatever its oscillators' tune and unison detune |
| resonance | one | octaves of Q above Butterworth, never below zero |
| duty | one, the voice's for the partial's oscillator | pulse width, 1.0 being the rail (`2^23`) |
| gain | voice × (left, right) | all linear (#176): the voice's word is the gain itself (the envelope's level × the velocity's amount, less an amplitude LFO's dip), clamped at unity, silent at zero and below; the channel's left and right are linear; the product signed, and within the channel's word. Loudness laws (velocity, sustain) are the firmware's, computed once |
| mode | one | `[2:0]` waveform (0 saw, 1 pulse, 2 triangle, 3 sine, 4 noise; 5 to 7 unassigned, read as the sine), `[3]` cascade (24 dB/oct), `[5:4]` filter type (0 LP, 1 BP, 2 HP) |
| sends | two, side by side | each the share of the partial's left and right, after its gains, that goes to that effects send: linear, 1.0 at the most, which the firmware keeps (the pipeline multiplies by the word as it stands). The partial's output is clamped to ±8.0 on the way into the send's multiplier, the one clamp between a partial and a sum; a send's sum is a stereo pair in the mix's format, 32-bit Q18.14, which 256 partials cannot overflow |

The partial pipeline takes two cycles a partial (512 of the sample's 768
cycles) because it reads all eleven words through the sink area's six read
ports.

## Firmware conventions

- The firmware's image of the registers and sinks is `engine_link`'s: a write
  of the value already there is dropped, and what changed goes out in bursts
  of consecutive addresses, committed by one swap.
- The image is read back after boot: every register the image knows, through
  the probe, against what was sent, and the image is sent again (at most
  three times) when they differ — the write queue has lost words of the boot
  image on some boots (issue #222: the constant ONE among them, the synth
  silent for it with every self-test passing). The console logs the count
  either way, and `csp verify` does the read-back by hand. The sinks
  (`0x800` on) cannot be read back.
- An envelope's times are seconds in the preset; firmware makes the
  envelope program's rate of a segment's time constant
  (`csp::envelope_rate`).
- Velocity scales the amp envelope's amount in dB (a soft note is as many dB
  down as the preset's sensitivity says: a 60 dB span, which the firmware
  takes as an amplitude, the gain being linear) and the mod
  envelope's depth linearly. Key tracking follows each partial's own pitch
  (note, tune, unison detune) and the channel's bend and pitch LFOs.
- Controllers are one register write per event; a "global" control is a
  channel register many voices read.

## SPI speed budget

- Firmware default: **10 MHz**, one CS frame per transaction
  (`spi_link::init`'s rate).
- **Measured on hardware with the wire in nines (#233, 2026-10-18), an
  ESP32-C3 as the master: clean at
  10, 20, 26.7 and 40 MHz** — a thousand rounds of five scratch dwords each,
  singly and in a burst, at every rate: no dword wrong and the ID nonet on
  every frame. (The ESP32 divides its 80 MHz: 30 asked gives 26.7.)
- **Measured earlier with the first revision's 32-bit wire and the same
  master: clean at
  every rate from 1 MHz to 40 MHz.** 88/88 transactions correct — write four registers, burst-read
  them back, check the ID byte and all four values, ×8 repetitions at each
  of 11 rates. 40 MHz is the ESP32-C3's ceiling for SPI2 through the GPIO
  matrix (its pins were not the IOMUX ones), not a limit of the
  link: nothing had started to degrade. The jumper wiring, suspected here
  as the likely limiter, is not one.
- **The ESP32-S3 as the master, on SPI2's own IO_MUX pins, through the
  prototype's jumper cable (2026-11-19): the link depends on the pads'
  drive, not on the rate.** Four scratch dwords written singly and read
  back, a thousand rounds at 10 MHz and a hundred at 1 MHz, with MOSI,
  SCLK and CS at each of the chip's four drive strengths (about 5, 10, 20
  and 40 mA: ESP32-S3 datasheet, the pin table's DRV column):

  | drive | wrong at 10 MHz, of 4000 | wrong at 1 MHz, of 400 |
  |---|---|---|
  | 40 mA | 4000 | 400 |
  | 20 mA, the chip's default | 3838 | 7 |
  | 10 mA | 0 | 0 |
  | 5 mA | 434 | 93 |

  The wrong dwords are shifted by a bit from some point on: the edges ring
  on the cable, and the slave, clocked by SCLK itself, takes the ringing
  for clock edges. `spi_link::init` therefore sets the three pads to
  10 mA. One step either way fails, so this cable has no margin to spare.
  At 10 mA a thousand rounds are also clean at 5 and at 20 MHz; at 40 MHz
  48 of 4000 dwords are wrong with every ID nonet right, so the limit
  there is the read's timing, not ringing.
- **2026-11-21, the same board after a power cycle and a cable reseat: 10 MHz
  no longer answers, 8 MHz does.** `csp diag` passes every check at 8 MHz and
  at 5 MHz; at 10 MHz the ID nonet never comes back and the reads are zeros,
  with the pads at 10 mA as above and at the chip's 20 mA default alike. The
  cable is unchanged, so this is the margin that the table above says it does
  not have: the ceiling has moved down to somewhere between 8 and 10 MHz, and
  the firmware asks for 8 MHz until the lead and its contacts are reworked.
  Swept from the console with `csp rate <hz>` (the link re-clocked in place and
  every check run at each rate), the same board, one boot:

  | rate | fails of the link's checks |
  |---|---|
  | 20.0 MHz | 4 |
  | 16.0 MHz | 3 |
  | 13.3 MHz | 4 |
  | 11.4 MHz | 4 |
  | 10.0 MHz | 4 |
  | 8.9 MHz | 4 |
  | 8.0 MHz | 0 |
  | 7.3 MHz | 0 |
  | 6.7 MHz | 0 |
  | 5.0 MHz | 0 |

  The ceiling is sharp between 8.9 and 8.0 MHz, which is what a cable-limited
  link looks like; there is nothing gradual in it.
- **8 MHz is a stopgap for this prototype's leads, not a rate the link needs.**
  The master is not the constraint (nextpnr closes the domain at 230–269 MHz)
  and the design has run clean at 10, 20 and 40 MHz on better wiring; the
  ceiling here is the hanging jumper leads and their contacts. The board being
  ordered in place of this one gets its ceiling measured with `csp rate <hz>`,
  and the firmware's default set from that measurement.
- nextpnr reports the `u_spi.sclk` domain closing at 230–269 MHz, so the
  slave has enormous margin; the master is the constraint at every rate.
- Raising the firmware default is therefore a free change whenever the
  traffic justifies it.
- Traffic: a note-on is a handful of words; a commit of the preset is the
  words that changed; envelopes, LFOs, pitch and cutoff cost no SPI traffic.
  The boot is the program (two dwords a row) and the decode ROM (one a row),
  the wiring (a word for each source, pointer and stage the firmware sets),
  and 256 pointer entries.

## Known limits vs a full polysynth

- **One oscillator per partial.** Two-oscillator features (hard sync,
  osc-level FM/ring mod) would need a second phase accumulator (pipeline +3–4
  stages). Cross-*voice* modulation is impossible in the time-division-multiplexed
  (TDM) partial pipeline — voices never see each other's state.
- **Long effects delays need external memory**: total FPGA BSRAM is
  828 kbit. A 1 s stereo delay at 96 kHz/24-bit is ~4.6 Mbit.
- Everything else standard (glide, key tracking, pan, unison detune and
  spread, velocity curves, splits/layers, arpeggiator, chord memory,
  damper/sostenuto) is firmware-side and fully supported by this map.

## BSRAM — measured

Tested on the real toolchain (yosys 0.67, nextpnr-himbaechel,
gowin_pack, GW2AR-LV18QN88C8/I7).

| Pattern | Result |
|---|---|
| Semi dual-port, 2 clocks (write sclk / read sysclk), 2048 × 36 | **4 × `DPX9B`** — inferred, packed, bitstream emitted |
| True dual-port, 2 clocks, both ports read **and** write | **fails**: `ERROR: no valid mapping found for memory` |
| True dual-port, one clock, both ports read and write (the sink area's active block: two reads) | **not inferred**: yosys sends it to 18432 flip-flops |
| One write and two reads on one memory | two blocks, each fully written: yosys copies the memory |
| 256 × 36 | 0 blocks — yosys picks LUT-RAM below roughly a block's worth |

So a block with two read ports is **instantiated by hand**: the sink area is
six `DPX9B` (`rtl/csp/csp_sink_area.sv`), three pairs of pages, every block
reading on both ports and a write taking port A of the block it lands in for
one clock (the shadow page's at any time, since nothing listens to it; the
active page's only in the pass's window, when the partials' ports are
parked), as the multiply-add dword's DSP is. Everything else is inferred as
a semi dual-port block, one write and one read.

Place-and-route of the whole design (`make pack`): the blocks and their
ports are `csp2_architecture.md` section 2, the flow its section 4, and the
measured rules `gowin_oss_notes.md`.

### Simulation

The open-source flow's BSRAM primitives are blackboxes
(`cells_xtra_gw2a.v`): a post-synthesis simulation does not elaborate. The
benches simulate the source RTL instead, and the hand-instantiated blocks
(`DPX9B`, `MULTALU36X18`) with the vendor's behavioural models, shipped with
the Gowin IDE (`rtl/Makefile`, `GOWIN_SIM`). A plain array in a bench is not
what gets built, so a memory that is inferred still rests on "it builds" for
its mapping.

- **The 64-word per-partial stride is address space, not RAM.** Four words of
  the stride are used, in a pointer RAM of 256 entries of 100 bits.
  Instantiating the whole stride would consume most of the part's BSRAM; the
  address map's generous reservations cost nothing as long as nobody builds
  an array to match them.
