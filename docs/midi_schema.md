# MIDI Control Schema

Copyright © 2026 Thor H. Linløkken <thj@thj.no>
License: CERN-OHL-S v2

This schema maps the synth's live parameters onto MIDI CCs and
SysEx, entirely in the synth model (firmware). The FPGA continues to know nothing of MIDI
([design.md](design.md) topology).

**Framing: the MIDI/user side is CONVENTIONAL.**
The FPGA sound generator is ultra-flexible and unconventional, but
what the ESP32 presents right now is a fairly conventional virtual
analog synthesizer — "a virtual analog synth with a massive sound."
Player-facing behavior follows synth-panel convention everywhere;
the unconventional machinery stays under the hood.

## Principles

- **Perceptual linearity.** A knob's law is laid out by ear: equal ratios
  a step for what is heard as a ratio (times, rates, Q, the pulse's low
  time). What a law gives is the preset's field in the field's own unit
  (seconds, Hz, semitones, percent, dB, Q:
  [storage_format.md](storage_format.md)); the laws are
  `app/main/cc_map.cpp`'s, each with its inverse.
- **All musical mapping lives in the synth model** — the FPGA sees
  only parameter/DMEM/instruction writes through the engine link
  ([firmware_architecture.md](firmware_architecture.md)).
- **Everything is live** — SysEx is a bulk transport for
  configuration, not a separate edit mode. A preset is the stored form
  of the same parameters ([storage_format.md](storage_format.md)).

## Channel policy

The synth is omni: every MIDI channel plays the sound engine's first
channel. Nothing in this schema assumes omni: the sound engine has a
preset, a bend and a wheel for each of its 16 channels, and a note on takes
its channel ([firmware_architecture.md](firmware_architecture.md)); under
multi-timbrality a MIDI channel is one of them.

## CC map

Each setting of a part is on a CC here; the numbers are standard or
quasi-standard where they exist and the MIDI undefined block (20–31,
102–119) for the rest, the map having been made when there was no panel.
A control added since goes on a CC where one has a standard MIDI use and
the control is played (performance: the wheel, the pedal, the play mode,
portamento); a preset-only setting without such a CC travels by SysEx and
is on the web panel. All 7-bit unless a fine partner is listed. Discrete
selectors take a small integer value; continuous params scale in the CC's
law (the preset's units are [storage_format.md](storage_format.md)'s).

**Global / performance**
| CC | Target | Notes |
|---|---|---|
| 7 | channel volume | standard Channel Volume → the volume of the channel's strip, which no preset holds: square-law amplitude taper, dB = 40·log10(cc/100): unity (0 dB) at 100, +4.15 dB at 127, −15.9 dB at 40; 0 is off |
| 119 | preset gain | the sound's own level, saved with the preset and apart from the channel's volume → the part's `gain`, with the volume's taper. The two add: with both at 100 one oscillator alone, its filter open, is at 0 dBFS, 6 dB into the master limiter. A sound of many partials is turned down here by whoever makes the preset, and the volume is left for the mix. The number is the one the instruments of midi.guide's list that name a "Patch Gain" beside Channel Volume use (Modal's) |
| 10 | pan | the strip's, as the volume is: per-side log-gain attenuation baked into the partial L/R GAIN words, by up to 23.7 dB; full deflection mutes the far side |
| 91 | effects send 1 | standard "Effects 1 Depth", by default the reverb send level (MMA RP-023) → the strip's first send, in dB under the channel's level after its volume and pan, with the volume's taper: dB = 40·log10(cc/100), unity at 100, 0 is off (`send_of`) |
| 93 | effects send 2 | standard "Effects 3 Depth", by default the chorus send level (MMA RP-023) → the strip's second send, the same law |
| 0 / 32 | Bank Select MSB / LSB | sets the channel's bank, MSB × 128 + LSB, for its next Program Change; no sound changes until then ([storage_format.md](storage_format.md) "Banks") |
| Program Change | load a program | loads the channel's current bank's program from `banks.toml`; sounding notes switch at once. A row that holds no preset loads the init sound. A file that does not read is logged and changes nothing |
| 64 | sustain (damper) pedal | ≥64 = down. A note-off while the pedal is down keeps the voice sounding (no release); pedal up releases every voice the pedal was holding. A key struck again while sustained gets a new voice. Omni for now |
| 5 | portamento time | `part.glide`, 0 = off; 1 … 127 an equal-ratio law from 31.25 ms (a 1/64 note at 120 BPM) to 10 s: 0.03125 × 320^((val − 1)/126) s, 4.68 % a step, every position the same ratio. At 120 BPM a beat is CC 62 (510 ms), a bar CC 92, four bars CC 122. The time to come within a thousandth of the interval (ln(1000) time constants). Legato and Mono only: Poly has no glide |
| 65 | portamento auto | `part.glide_auto`: ≤63 Auto off, ≥64 Auto on. Auto glides only when a key arrives while another is held |
| 126 / 127 | Mono Mode On / Poly Mode On | 126, any value → Mono; 127 at 0 → Poly. A change of play mode releases the part's held notes; 126 and 127 also carry All Notes Off as the standard says |
| 68 | Legato Footswitch | ≥64 → Legato; ≤63 returns to the mode before Legato (remembered per channel) |
| 1 | mod wheel | moves the one parameter the preset routes it to (CC 3), by the preset's amount at the wheel's top (CC 9), on top of what the preset has there; at rest the preset is as written. Performance, not preset state |
| 3 | mod wheel destination | 4-way, `val >> 5` (0, 32, 64, 96 on the panel): LFO 1's depth / LFO 2's depth / the cutoff / the pitch of oscillator 2. On an LFO's depth the wheel adds to whatever that LFO moves (vibrato with LFO 1 on the pitch), and its part waits for that LFO's delay with the preset's (CC 78, CC 89): the wheel sets how deep the LFO is once it is in |
| 9 | mod wheel amount | what the wheel's top adds, in the destination's unit. SQUARE LAW to the destination's top, top × (`val`/127)², so the knob's lower half holds the small amounts: on an LFO's depth the top is where that LFO's own depth knobs end (just under 16 semitones on either pitch, just under 4 octaves on the cutoff, just under 25 points of pulse width, the whole level on the amplitude), on the cutoff 5 octaves (60 semitones), on oscillator 2's pitch one octave. A change of the destination (CC 3), or of the destination of the LFO the wheel is on (CC 114, CC 112), works the amount out again from the knob's last position |
| RPN 0/0 | pitch-bend range | CC 101/100 select, CC 6 sets 1–12 semitones (clamped), NRPN/null deselects; CC 38 (cents) ignored |
| 86 | vel→amp-env AMOUNT | OB-8 "Vol": scales the amp ADSR's velocity word at note-on by `g(vel) = 1 − (amt/127)·(1 − vel/127)`. One-sided, no neutral point — full velocity = full amount, softer = proportionally **smaller excursion** from the same silent floor, so a soft note also has a shorter perceived attack. **0 = velocity OFF**, every note gets the full preset amount (isolation testing) |
| 87 | vel→MOD-env AMOUNT | OB-8 "Filt": scales the MOD env's velocity word at note-on by the same `g(vel)`, so velocity sets how far the MOD envelope travels in octaves rather than offsetting where it starts. **0 = OFF**; a voice has no cutoff offset of its own |
| 120/123 | all sound off / all notes off | panic: 123 releases every held voice (sustained ones included) and lifts the sustain pedal, 120 hard-mutes immediately |

**Oscillators**
| CC | Target | Notes |
|---|---|---|
| 20 | osc 1 waveform | discrete, 5 of them, the code value × 5 / 128 (0, 32, 64, 96, 127 on the panel): 0 saw / 1 pulse / 2 tri / 3 sine, a full-wave table in block RAM read with the phase (`scripts/gen_sine_lut.py`) / 4 noise, white, one generator shared by every partial (`rtl/dsp/noise_source.sv`), at the saw's level. None are bandlimited |
| 21 | osc 2 waveform | discrete |
| 14 | osc 1 coarse (interval) | ±12 semitones in whole-semitone steps, center 64; same mapping as CC 22. Coarse and fine both edit the oscillator's one pitch offset (`tune`): coarse sets the whole semitones and keeps the fine part |
| 15 | osc 1 fine | full travel ±0.5 semitone, center 64; sets the part of `tune` beyond the whole semitones |
| 22 | osc 2 coarse (interval) | ±12 semitones in whole-semitone steps, center 64, ~5 CC steps/semitone |
| 23 | osc 2 fine | full travel ±0.5 semitone, center 64 |
| 24 | osc mix / balance | osc1↔osc2; at the rails (0/127) the disfavored oscillator is hard-MUTED (the log-gain mix term alone tops out at ~23.6 dB) |
| 25 | osc 1 pulse width / duty | UNIPOLAR log taper (the bipolar halves sound identical): 0 = square (50%), 127 = 5% pulse, equal duty ratio per step, never the degenerate 0/100%. Pulse only (saw/tri/sine ignore duty) |
| 85 | osc 2 pulse width / duty | same mapping as CC 25, for osc 2 |
| 26 | voice/unison mode | discrete: 2-plain / 7+1 / 4+4 |
| 27 | unison detune | spread within a unison group: 0 … 0.37 semitone between neighbours, `val × 3/1024` |
| 28 | unison stereo spread | CONTINUOUS: 0 = centred; the far side of each leaning partial is down by 23.7 dB × `val/127` (0.19 dB per CC step), and at 127 muted: hard pan (the default) |

**Filter**
| CC | Target | Notes |
|---|---|---|
| 74 | cutoff — COARSE | the note the filter sits on: 128 units a semitone from note 0 (8.18 Hz), so one coarse step is a semitone and the pair's top is note 128, 13.27 kHz. Key tracking (CC 31) moves the cutoff from this base with the key; a mod wheel routed to the cutoff and the MOD envelope's cut amount reach past the top |
| 106 | cutoff — FINE | fine 7 bits (74+32, the MIDI coarse/fine pairing): the 128ths of a semitone above the coarse note, 0.78 cents each, of which the filter's word resolves 1.172; optional |
| 71 | resonance | Q = 2^(5.5 × `val/127`) / √2: 0 = Butterworth, 127 = 5.5 octaves of Q above it (Q 32, sharp but stable), equal Q ratio per step; drives the channel's resonance register |
| 29 | filter type | discrete: 3 types only — LP/BP/HP (RTL S6/S9 case; any 4th code falls into the LP default). CC maps `(val*3)>>7` → 0..2 |
| 30 | filter 12/24 dB | discrete: single section (12 dB/oct) / cascade (two 2-pole sections, 24 dB/oct) |
| 31 | key tracking amount | 0..200% with CENTER 64 = 100% (the default); 0 = cutoff fixed at the C4 reference; above center overtracks (convention). Tracks the note and the pitch bend, so at 100 % an octave of either is an octave of cutoff. A voice has one cutoff: the oscillators' tune and the unison detune do not move it |

**Envelopes** — the amp envelope (standard sound-controller CCs) and
the MOD envelope (undefined block; standard CCs only ever covered one envelope).
All four ADSR CCs per envelope invert — knob up = longer/louder
(panel convention). The times walk a ladder of speeds, two rungs a CC
step and sixteen rungs to the octave, with a straight line between an
octave's ends (`cc_map.cpp`, `time_constant_of_rung`); the fastest eight
CC values share the top rung, 21 of them for the amp envelope's D and R.
| CC | Target | Notes |
|---|---|---|
| 73 / 75 / 72 | amp env A / D / R | times, knob up = longer: A 1 ms … 32 s; D and R start 25 rungs up the ladder (3× faster), 4.7 ms … 48 s: the gain is linear, so a fall is a straight line in dB and the knob's position gives the shape it gave under the old dB decode down to −45 dB |
| 79 | amp env S | square-law amplitude taper, dB = 40·log10(cc/128): 0 dB at the top (127 ≈ 0 dB), −20.2 dB at 40, 0 is off (zero) — sustain is a LEVEL (higher = louder), NOT inverted |
| 102 / 103 / 105 | MOD env A / D / R | the same ladder: A 1 ms … 32 s, D and R 4.7 ms … 151 s |
| 104 | MOD env S | `cc/128` of the depth (a level, not inverted) |
| 107 | MOD CUT AMT | BIPOLAR: centre 64 = off, SQUARE-LAW taper, d·\|d\|·3/64 semitones of cutoff with d = `cc − 64`: ~±1 oct at quarter turn, ±4 at half, ±16 at the rails (the authority rule) |
| 108 | MOD PIT AMT | the same taper over the pitch amount's ±48 semitones: d·\|d\|/84, so ±47 at the rails, ±12 at half travel, ±3 at a quarter turn. One envelope and one velocity amount (CC 87) drive both amounts |

**LFOs** (2)
| CC | Target | Notes |
|---|---|---|
| 76 | LFO 1 rate | standard "vibrato rate". EXPONENTIAL map: 0.03 Hz .. 30 Hz, one equal freq ratio per CC step (`lfo_rate_of`) |
| 77 | LFO 1 depth, coarse | standard "vibrato depth". LINEAR in the span, with Fine (CC 115) on top (`lfo_depth_of`): Coarse counts whole units of the span from low to high, Fine the 128ths between; the preset's `depth` is the peak, half the span. On PITCH the unit is a SEMITONE, four knob steps each: span = (coarse >> 2) + fine/128 semitones, so 48 = one octave, 96 = two, 127 = 31 semitones (Coarse and Fine both at the top: just under 32). On PITCH of oscillator 2 the same. On CUTOFF the unit is an OCTAVE, sixteen knob steps each: span = (coarse >> 4) + fine/128 octaves, so 16 = one octave of span, 127 = just under eight (±4 octaves of swing). On pulse width the unit is 25/128 of a percentage point, a knob step each: span = (coarse + fine/128) × 25/128, just under 25 points at the top, all of it to one side: from the oscillator's own width (CC 25, CC 85) towards the narrower pulse, and the preset's `depth` is the span. On the AMPLITUDE the two knobs together run from no dip to a dip of the whole level: depth = (coarse × 128 + fine) / 16383 × 100 %. A destination change (CC 114) works the depth out again from both knobs' last positions |
| 115 | LFO 1 depth, fine | the steps between Coarse's: on either pitch 0…127/128 of a semitone of span (vibrato lives here, Coarse at 0), on cutoff 0…127/128 of an octave, on pulse width and amplitude 0…127/128 of a Coarse step |
| 113 | LFO 1 shape | discrete (saw/pulse/tri/sine), `val >> 5` |
| 114 | LFO 1 destination | 5-way, the value × 5 / 128 (0, 32, 64, 96, 127 on the panel), as CC 112: pulse width / pitch of oscillator 2 / PITCH of both / **CUTOFF** / amplitude |
| 109 | LFO 2 rate | same exponential 0.03–30 Hz map as CC 76 |
| 110 | LFO 2 depth, coarse | as CC 77: whole semitones of span on either pitch, whole octaves on cutoff, 25/128 of a percentage point a step on pulse width, 128/16383 of the level's dip a step on amplitude; worked out again on a CC 112 change |
| 116 | LFO 2 depth, fine | as CC 115 |
| 78 | LFO 1 delay | standard "vibrato delay" (MMA RP-021, Sound Controller 9). SQUARE LAW: 10 s × (`val`/127)², so 0 = no delay, 64 ≈ 2.5 s, 127 = 10 s, the short delays spread over the knob's lower half. The time from a note-on until the LFO has its full depth on that note |
| 89 | LFO 2 delay | the same law as CC 78 |
| 111 | LFO 2 shape | discrete, `val >> 5` |
| 112 | LFO 2 destination | 5-way, the value × 5 / 128: pulse width / pitch of oscillator 2 / PITCH of both / **CUTOFF** / amplitude. Each is a voice's own sum in the control program, so the delay (CC 78, CC 89) fades it note by note. Both LFOs on one destination sum (dual vibrato on pitch) |

**Arp / step sequencer**
| CC | Target | Notes |
|---|---|---|
| 117 | arp/seq on/off | NOT IMPLEMENTED (ignored) |
| 118 | arp mode | NOT IMPLEMENTED (ignored); discrete: up/down/updown/random/pattern/chord |
| — | rate | follows the clock (Auto/Internal); step rate is a division, not a free CC |

Not mapped: source→destination routing beyond the wheel's four
destinations and the env/LFO destinations above.

**Play modes and glide.** A part plays in Poly, Legato or Mono
(`part.mode`, `[part]` in the preset file). Poly is the 32-voice pool.
Legato is monophonic with last-note priority: a key pressed while another
is held changes the pitch without restarting the envelopes, and releasing
the top key returns to the held one the same way. Mono is monophonic with
last-note priority too, but every key starts the envelopes again, the
return to a held key included. Glide slides the pitch in Legato and Mono
only: the firmware writes the glide's start pitch word from where the voice
was sounding and the control program runs a soft-knee curve to the note,
linear through the middle with a quadratic bend at each end (a knee of up
to 15.625 ms, capped at 35% of the shortest glides), its time the preset's
`glide` in seconds, the same seconds whatever
the interval. Auto (CC 65) glides only between
overlapping keys. A mono part's sustain pedal holds a released key in the
engine's stack and, up, settles once on the newest key still down or
releases. A change of play mode releases the part's held notes.

Amp-envelope CCs are committed as the channel's envelope rows (one page swap);
nothing in the firmware times a tail from them.

**Cutoff resolution.** CC 74 (coarse, high 7
bits) + CC 106 (fine, low 7 bits) make 14 bits, 1024 steps to the
octave, per the MIDI
coarse/fine convention, centred on 370 Hz for middle C: the half octave
above the note that puts its cutoff above its pitch when the tracking is
100 %. Fine is
optional — coarse alone (≈1/8 octave steps) is already musical, and
a controller that only sends 74 still works. The other knobs are
7-bit.

## Parameter feedback

The schema reads both ways (`app/main/cc_map.cpp`): the synth
sends its own state as these CCs, so a surface follows the instrument
the way a hardware synth's panel does.

- **When.** The whole preset, and the channel's strip with it, on a Program
  Change, on a console `load` or `sync`, and when a surface asks for it (the
  SysEx state request, op `0x10` below: a surface that joins or comes back
  after a board reset asks). A Program Change and a `load` leave the strip
  as it stands: the volume, the pan and the sends (CC 7, 10, 91, 93) are the
  channel's and no preset's.
  Nothing is sent on connect. A preset's CC or a strip's that
  arrived from one surface goes out to every other surface after it was
  applied; the wheel's position (CC 1), the pedal, notes and panic are
  performance, not state, and are not sent on to the other surfaces (a
  surface never hears itself). The notes alone go to the panels on the
  WebSocket port, each but the one that played them, where a channel's
  strip shows them. What the wheel moves and by how much (CC 3, CC 9)
  is the preset's, and is sent.
- **Where.** A change of state goes to every MIDI output the synth has but
  the one it came through: MIDI over BLE, the USB MIDI port and each
  connection of the MIDI port over a WebSocket
  (`firmware_architecture.md`); the wired MIDI OUT on a free UART's TX pin
  when the board has it. A reply goes to the output of the surface that
  asked, alone: the answer to a state request is for the one that sent it,
  and the others, which did not ask, hear nothing of it.
- **What a value reads back as.** Each CC's law inverted: the knob value
  whose law lands nearest the field, the exact one where it exists (a
  7-bit knob into a 4-way switch reads back as the switch's position,
  0/32/64/96; a three-way as 0/64/127). The coarse and fine pairs (cutoff
  CC 74/106, each LFO's depth 77/115 and 110/116) and the wheel's amount
  (CC 9) read back as the knob positions last moved, or the ones the
  preset implies. The bend range goes as its RPN sequence (101 = 0,
  100 = 0, 6 = range, then 101 = 127, 100 = 127). Coarse before fine, a
  destination before the depth or the amount it scales, and the wheel
  after the LFOs. `app/test/cc_map_test.cpp` round-trips all 128 values
  of every preset CC and of the strip's four: apply, dump, apply, the same
  preset and the same strip. The play mode reads back as the mode behind
  Legato — Poly Mode On (CC 127, 0) or Mono Mode On (CC 126, 0) — and then
  CC 68 on for Legato or off, so a replay lands on the same mode and the
  same return mode.
- **What belongs to no part.** The effects scene and the test tone have no
  CC, so they travel as the SysEx frames that set them (ops `0x20`, `0x21`,
  `0x30` below): after the CCs in every state response, and whenever a
  surface or the console changes one of them. A surface that shows them reads
  those frames.
- **Which program a channel holds.** The standard way: Bank Select (CC 0,
  then CC 32) and a Program Change on the channel. They go out when a
  Program Change has loaded a preset, to every surface but the one it came
  from (sent back to that one, it would load the preset again), and in a
  state response ahead of the channel's CCs, so that the response played
  back into the synth loads the program and then makes the edits. A channel
  whose preset came another way (the startup preset, the console's `load`)
  holds no program, and nothing is sent for it. What the numbers are called
  a surface asks for ("The library" below).
- **Not sent.** Arp CCs (not implemented).

## SysEx

The frame, the state request, the effect ops (0x20, 0x21), the test tone
(0x30), the library's ops (0x40 to 0x50) and the meters (0x60, 0x61) are
implemented; the raw ops are decided, not implemented.

Frame: `F0 7D 4E 4F <op> <payload…> F7` — `7D` is the
educational/non-commercial manufacturer ID, `4E 4F` = "NO" as a
device signature. All payload bytes 7-bit; 32-bit words packed as 5
septets, MSB-first.

The op set (the raw escape hatch — everything the
engine link can do, addressable from a sequencer):

| op | Payload | Meaning |
|---|---|---|
| 0x01 | partial, word, w32 | partial parameter write (rides the page swap) |
| 0x02 | register, w32 | register or sink-word write (queued, applied at the swap) |
| 0x03 | pc, w36 | CSP program word write (while the CSP is held) |
| 0x10 | — | **state request** (implemented): the synth answers the surface that asked, on the output the request came through and no other, with every part's preset and its channel's strip as CCs ("Parameter feedback" above), then the effects scene as `0x20` and `0x21` frames and the test tone as a `0x30` frame (they belong to no part, so no CC carries them); the O.S.C. runner sends it after it links, the panel's SYNC button too |
| 0x20 | send (1..2), effect (0..3) | **effect select**: the send's slot runs the effect — 0 off, 1 delay, 2 reverb, 3 chorus; selecting loads the effect's defaults (Delay: 1/4 left, 1/8 right, feedback 0.35; Reverb: decay 1.51 s; Chorus: 0.60 Hz). There is one Reverb: a send that selects it takes it from the send that has it, whose slot goes off. The synth then sends the whole effects scene, both sends' `0x20` and `0x21` frames, to every surface, the asking one too: the defaults and the other send's slot are news to all of them |
| 0x21 | send (1..2), param (0..7), value (0..127) | **effect parameter**: Delay 0 time left, 1 time right (division index 0..9), 2 feedback (0..127 → 0..0.95), 3 low-pass and 4 high-pass of its loop; Reverb 0 decay (0.3..8.0 s), 1 low-pass (where the tail's low-pass starts; it falls six octaves across the decay), 2 high-pass; a low-pass is 500 Hz..20 kHz and a high-pass 20 Hz..2 kHz, both logarithmic; Chorus 0 rate (0..127 → 0.05..2.0 Hz). The synth sends the frame on to every other surface |
| 0x30 | on (0..1) | **test tone**: 1 puts the gateware's full-scale 1500 Hz sine on both outputs in place of everything the synth plays, 0 takes it off (64-sample period at 96 kHz — midband so coupling caps don't skew it; lands exactly on bin 32 of a 1024-pt FFT at 48 kHz). Test infrastructure, not a musical control. The synth sends the frame on to every other surface, and it is part of a state response |
| 0x40 | — | **banks request** (implemented): answered to the surface that asked with a `0x41` for each bank and a `0x44` ("The library" below) |
| 0x41 | bank (2 septets), programs (2 septets), name (packed) | **bank**: its number, how many presets it holds, and its name |
| 0x42 | bank (2 septets) | **programs request** (implemented): answered to the surface that asked with the bank's `0x41` and then its programs as `0x43` frames |
| 0x43 | bank (2 septets), first (0..127), names (packed) | **programs**: the names of the bank's rows from number `first` on; a row with no name is empty |
| 0x44 | banks (2 septets) | **banks end**: every bank has been sent, and this is how many there are |
| 0x45 | channel (0..15), row, name (packed) | **save** (implemented): the channel's sound to the row, under the name |
| 0x46 | row | **clear** (implemented): the row is emptied and its file deleted |
| 0x47 | row, name (packed) | **rename** (implemented) |
| 0x48 | landing (0..1), row, row | **move** (implemented): a preset from the first row to the second |
| 0x49 | landing (0..1), row, row | **copy** (implemented): a copy of the first row's preset at the second |
| 0x4A | bank (2 septets), name (packed) | **new bank** (implemented): an empty bank at the number |
| 0x4B | bank (2 septets) | **clear bank** (implemented): the bank's row is emptied, and its folder deleted with its presets |
| 0x4C | bank (2 septets), name (packed) | **rename bank** (implemented) |
| 0x4D | landing (0..1), bank (2 septets), bank (2 septets) | **move bank** (implemented): from the first number to the second |
| 0x4E | — | **scan** (implemented): takes in what was changed in the storage by hand |
| 0x4F | op, fault, words (packed) | **outcome**: what an edit (`0x45` … `0x4E`) came to, to the surface that sent it |
| 0x50 | — | **changed**: an edit was done, to every surface; one that shows the banks asks for them anew |
| 0x60 | on (0..1) | **meters** (implemented): 1 asks for the synth's meters, 0 ends it ("Meters" below) |
| 0x61 | gain (3 septets) | **limiter**: the gain the master limiter applies, linear, unity `0x40000`, to a surface that asked for the meters |
| 0x7F | — | identity request → reply with the firmware build name (branch@commit, the boot banner's string) |

The raw ops reach everything the engine link can write. Structured
configuration (whole-timbre dumps, mod-routing setups, step-sequencer
pattern data, per-step events, chord-mode config) does not fit the raw
partial/DMEM/instruction writes and is a separate structured SysEx layer,
designed together with the sequencer and the stored-configuration
structure.

SysEx parsing lives in `midi_parser`, of which every MIDI input has one:
a frame is collected into a buffer of 255 bytes and delivered whole at F7;
a frame that outgrows the buffer, or is cut short by another status byte,
is dropped. `midi_sysex.cpp` hands a message of File Dump's to its task
(below), and checks the signature of any other and runs its op.

## The library

A surface learns which program a channel holds from Bank Select and Program
Change ("Parameter feedback" above). Those are numbers. What they are called
it asks the synth, with frames small enough for any MIDI cable: the preset
files and `banks.toml` are the synth's own way of keeping its presets
([storage_format.md](storage_format.md)), and no surface has to read them.

- **Banks request**, `F0 7D 4E 4F 40 F7`. The answer is a **bank** frame
  for each bank, in the order of their numbers, and a **banks end**.
- **Programs request**, `F0 7D 4E 4F 42 <bank> F7`. The answer is the
  bank's **bank** frame and then its **programs** frames, which between
  them have every row up to the last that holds a preset. A bank that is
  not there answers with a bank frame of no programs and no name.
- **Bank**, `F0 7D 4E 4F 41 <bank> <programs> <name> F7`. `<programs>` is
  how many presets the bank holds, its empty rows not counted, and
  `<name>` the bank's with its section's before it: `Factory/Pads`.
- **Programs**, `F0 7D 4E 4F 43 <bank> <first> <names> F7`: the names of
  the rows from number `<first>` on, as many as the frame holds. A row
  with no name is empty. A bank of 128 presets with names of some twenty
  letters takes 14 frames.
- **Banks end**, `F0 7D 4E 4F 44 <banks> F7`.

`<bank>`, `<programs>` and `<banks>` are 14-bit numbers as two septets, the
higher first. `<name>` is UTF-8. `<names>` is one entry after the other,
each a byte of flags, the name in UTF-8 and a zero byte; bit 0 of the flags
says that the preset is the user's (under `Presets/User`), and the rest are
zero. `<name>` and `<names>` are packed seven bytes into eight, as File
Dump's data is ("File Dump" below). A program's name is its preset file's
name without `.toml`. A name that a frame has no room for (216 bytes for a
bank's, 215 for a program's) is cut at a character's boundary.

The answers go to the surface that asked, and to no other.

### Editing

A surface edits the banks with the frames `0x45` to `0x4E`, one edit to a
frame. They are the edits of [storage_format.md](storage_format.md),
"Editing the banks", which the console's `bank` command does too.

- **Save**, `F0 7D 4E 4F 45 <channel> <row> <name> F7`. The channel then
  holds the program it was saved as, which every surface is told the
  standard way, by Bank Select and Program Change.
- **Clear**, `F0 7D 4E 4F 46 <row> F7`, and **rename**,
  `F0 7D 4E 4F 47 <row> <name> F7`.
- **Move**, `F0 7D 4E 4F 48 <landing> <row> <row> F7`, and **copy**, the
  same with `49`: from the first row to the second.
- **New bank**, `F0 7D 4E 4F 4A <bank> <name> F7`; **clear bank**,
  `F0 7D 4E 4F 4B <bank> F7`; **rename bank**,
  `F0 7D 4E 4F 4C <bank> <name> F7`; **move bank**,
  `F0 7D 4E 4F 4D <landing> <bank> <bank> F7`.
- **Scan**, `F0 7D 4E 4F 4E F7`.

`<row>` is a `<bank>` and then a program, 0 … 127. `<channel>` is 0 … 15.
`<landing>` is 0 where the move or the copy replaces what is at the row it
goes to, and 1 where it inserts and pushes it on. `<name>` is UTF-8, packed
as above, and runs to the frame's end. A frame that lacks a field, or has
more than its fields, is no edit and is not answered.

The synth answers the surface that sent the edit with an **outcome**,
`F0 7D 4E 4F 4F <op> <fault> <words> F7`: the op it answers, the fault,
and the fault in words (UTF-8, packed), which a surface may show as they
are.

| Fault | |
|---|---|
| 0 | the edit was done |
| 1 | the storage: a file, a folder or `banks.toml` did not read or write |
| 2 | the number is no section's |
| 3 | no bank is at the number |
| 4 | a row is 0 … 127 |
| 5 | nothing is at the row |
| 6 | a bank is at the row already |
| 7 | the rule of names refuses the name |
| 8 | the bank, or the section, has the name at another row |
| 9 | no row is empty to push down into |

When an edit is done, a surface's or the console's, every surface is sent
a **changed**, `F0 7D 4E 4F 50 F7`, ahead of the outcome. It says no more
than that the table is another: a surface that shows the banks asks for
them anew.

`app/main/library_core.hpp` builds and reads the frames;
`app/test/library_test.cpp` reads them back.

## Meters

A meter is what the synth measures of its own sound. It is no state: no
preset or scene holds it, a state response does not carry it, and a surface
is sent it only while it has asked, so that a sequencer recording the port
is sent nothing it did not ask for. Any surface can ask, over any
transport.

`F0 7D 4E 4F 60 01 F7` asks, and `… 60 00 F7` ends it. A panel's asking
ends with its connection; over a cable it stands until it is ended or the
synth restarts.

There is one meter, the master limiter's: how far the limiter pulls the
mix down. `F0 7D 4E 4F 61 <g2> <g1> <g0> F7` carries the gain the limiter
applies, as the gateware gives it: a linear number of 19 bits in three
septets, the highest first, with unity at `0x40000`. The reduction in dB is
20 × log10(`0x40000` / gain), which is the surface's to take: half the
number is 6 dB down, and a meter drawn from it moves as finely as the
limiter does. The synth reads the gain sixty times a second and sends each
reading that differs from the one before it: nine bytes sixty times a
second at the most, and nothing while the limiter rests at unity. A surface
that asks is first told where the gain stands.

## File Dump

A file on the synth's storage is read and written with MIDI's own File
Dump (MIDI 1.0 Detailed Specification 4.2.1, "File Dump", pages 41 to 46,
with the handshakes of "Generic Handshaking Messages", page 36). It is
Universal System Exclusive, so it is the same over every MIDI port, and
no HTTP method of the panel's does what it does.

| Message | Bytes |
|---|---|
| request | `F0 7E <to> 07 03 <from> <type> <name> F7` |
| header | `F0 7E <to> 07 01 <from> <type> <length> <name> F7` |
| data packet | `F0 7E <to> 07 02 <number> <count> <data> <checksum> F7` |
| handshake | `F0 7E <to> <7B end of file, 7C wait, 7D cancel, 7E NAK, 7F ACK> <number> F7` |

`<type>` is four ASCII characters, `<length>` the file's bytes in four
septets, the lowest first, `<number>` a packet's count from 0, wrapping
after 127, `<count>` the data's bytes less one, and `<checksum>` the XOR of
every byte after `F0` and before itself. `<data>` is up to 112 of the
file's bytes, seven at a time as eight: their top bits in one byte, the
first byte's highest, then the seven without them.

- **Reading.** A request is answered with the file's header and then its
  packets, each when the one before is acknowledged; to an end that says
  nothing they go at the specification's pace, 200 ms after the header and
  50 ms apart. An end of file closes it. A file that is not there is
  answered with a cancel.
- **Writing.** A header is acknowledged, and then each packet; a packet
  whose checksum or length is wrong is answered with a NAK and sent again,
  and the third NAK for the same packet in a row is a cancel instead. The
  file is stored when the bytes its header promised have come, before the
  last packet is answered: the synth says wait, writes, and then
  acknowledges, so the last ACK is the file on the storage, and a cancel in
  its place is a file that was not stored. A file whose header gives no
  length is stored at its end of file, to which the specification has no
  answer.
- **The synth's device ID** is 0, and it takes what is sent to 0 or to
  `7F`, every device. `<type>` is not looked at, and a header carries the
  request's.
- **A name is a path** from the storage's root, its folders parted by `/`:
  `Presets/User/Pads/Arctic Ice.toml`. The specification allows printable
  ASCII alone, so every other byte of the UTF-8 path, and `%` itself, is
  `%` and its two hex digits (RFC 3986, section 2.1): `Blå.toml` is
  `Bl%C3%A5.toml`. A message is 255 bytes between `F0` and `F7` at the
  most, which leaves a header's name 242.
- **What is read and written** is any file on the storage: a path is from
  its root, and nothing there is kept from MIDI. It is a file transfer, and
  a preset is a file like any other to it: a developer's tool puts a
  changed panel file or factory preset on the synth this way, without
  writing the whole storage. A folder that is not there is made, and the
  file is saved as every file is ([storage_format.md](storage_format.md),
  "Saving"). A path that leaves the root is answered with a cancel, and so
  is a file the file system does not take. The rule for a preset's name is
  not applied here; it belongs to what names presets. There is no access
  control: which parts a surface may write is to be settled before a
  firmware is released.
- **One transfer at a time**, of a file of 1 MiB at the most. A header or a
  request that comes during a transfer is answered with a cancel, and
  5 seconds of silence from the other end ends one.
- **Over Bluetooth** a packet travels only when the link's packet holds a
  whole SysEx frame, which the smallest does not.

`app/main/file_dump_core.hpp` is the protocol, tested on the host
(`app/test/file_dump_test.cpp`); `file_dump.cpp` is the task.
`tools/lab/file_dump.py` gets and puts a file from a computer, and
`tools/lab/file_dump_pass.py` is the pass on the board.

## Out of scope

Gateware changes of any kind; NRPN; MIDI 2.0 / MPE; velocity
curves. Per-channel timbres / layering belong to channel awareness
([control_map.md](control_map.md) decision 5).
