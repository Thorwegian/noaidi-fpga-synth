# Storage format

Copyright © 2026 Thor H. Linløkken <thj@thj.no>
License: CERN-OHL-S v2

How the synth stores presets and settings in its own flash, so a
computer can back up, inspect, edit and restore them. Everything on
the device is plain text in a LittleFS file system.

## File system

| Property | Value |
|---|---|
| Partition | `storage`, type `data`, subtype `littlefs`, in a custom partition table |
| File system | [LittleFS](https://github.com/littlefs-project/littlefs), through the [`joltwallet/littlefs`](https://github.com/joltwallet/esp_littlefs) component, in 4096-byte blocks, one flash sector each |
| Filenames | UTF-8, up to 255 bytes per name, compared byte for byte: letter case tells two names apart |
| File times | none: the synth has no clock (`CONFIG_LITTLEFS_USE_MTIME` off) |
| Mount point | `/storage` |

On the ESP32-S3 module's 16 MB flash the partition table is:

| Name | Type | Subtype | Offset | Size |
|---|---|---|---|---|
| `nvs` | data | nvs | `0x9000` | `0x6000` |
| `otadata` | data | ota | `0xF000` | `0x2000` |
| `phy_init` | data | phy | `0x11000` | `0x1000` |
| `ota_0` | app | ota_0 | `0x20000` | `0x300000` (3 MB) |
| `ota_1` | app | ota_1 | `0x320000` | `0x300000` (3 MB) |
| `storage` | data | littlefs | `0x620000` | `0x9E0000` (10.4 MB) |

The table fills the flash. The two app slots and `otadata` are what
ESP-IDF's over-the-air update needs: a new firmware is written to the
slot that is not running, and `otadata` says which slot boots. The
firmware has no such update yet; the slots are there because the table
itself cannot be changed safely once a synth is out of reach of a serial
cable. A serial flash writes `ota_0` and leaves `otadata` blank, and the
bootloader then boots `ota_0`. The storage format does not depend on the
partition size.

**Capacity.** LittleFS keeps a file of up to 512 bytes inside its
folder's own blocks. A larger file takes whole 4096-byte blocks, and a
folder takes at least two. A preset file is 750 to 1,050 bytes: one
block. Of the partition's 2,528 blocks, the factory storage and the
folders the firmware makes at mount take 90. Into the rest the image tool
fits 2,294 presets of 1,047 bytes spread over the twelve User categories,
or 2,266 in one folder (measured with
`tools/storage/storage_image.py pack`). The file system writes a change
to a free block before it lets the old one go, so it needs room to work
in: count on about 2,200 presets, seventeen banks of 128.

**Why LittleFS.** It is made for flash without a controller of its own.
- **A save is one erase.** Storing a 1,047-byte preset erases one flash
  sector, the file's own block, and takes 51 to 76 ms (measured on the
  board with ESP-IDF's flash counters). The same save through FAT on
  ESP-IDF's wear-levelling layer, in its power-safe mode with 512-byte
  sectors, took 51 erases and 3.4 s.
- **A write that is cut short loses only itself.** A file's new contents
  are committed when the file is closed, and a rename or a removal either
  happens or does not, through a power loss or a restart (littlefs's
  README: "All POSIX operations, such as remove and rename, are atomic,
  even in event of power-loss"). Of FAT, Espressif's guide to its file
  systems says "the biggest weakness is its low resilience against sudden
  power-off events".
- **It levels the wear itself,** so there is no layer under it.

The price is the block size: a preset takes 4096 bytes of flash, where
512-byte clusters would give it 1024 or 1536.

### Reaching the files from a computer
- **Over serial:** `make fw-storage-read DIR=folder` reads
  the partition and unpacks it into a folder;
  `make fw-storage-write DIR=folder` packs a folder and writes it back.
  Both use `tools/storage/storage_image.py`. That tool compiles the
  firmware's own copy of LittleFS for the computer and runs it against a
  RAM disk, with the firmware's settings. It therefore reads whatever the
  synth has written, and writes what the synth could have written itself.
- **As a USB drive:** not implemented. The ESP32-S3's USB OTG can present
  the partition to the computer as a drive, the firmware unmounting it
  while the computer has it.

## Layout

```
/storage
├── system.toml
├── banks.toml
├── Presets
│   ├── GM
│   │   └── Melodic
│   │       └── FrenchHorn.toml
│   ├── Factory
│   │   ├── Arps
│   │   ├── Basses
│   │   │   └── Jamiro Buzz.toml
│   │   ├── Bells
│   │   ├── Brass
│   │   ├── FX
│   │   ├── Keys
│   │   ├── Leads
│   │   │   └── RnB Whistle.toml
│   │   ├── Organs
│   │   ├── Pads
│   │   │   └── Arctic Ice.toml
│   │   ├── Percussion
│   │   ├── Plucks
│   │   └── Strings
│   ├── User
│   │   └── (the same category folders)
│   └── Tests
│       └── Lab
├── Performances
└── Web
    ├── index.html
    ├── panel.css
    └── panel.js
```

- **`Web`** holds the files the synth's HTTP server gives a browser, as
  they are: `http://10.98.76.54/` is its `index.html`, the control panel
  ([firmware_architecture.md](firmware_architecture.md), "The control
  panel"). A file put here is served under its own name, and a file whose
  name starts with a dot is not. The synth never writes here.
- **`Presets`** holds a folder for each section, in it a folder for each
  bank, and in that the bank's presets, one to a file ("Banks" below):
  - **`GM`** holds General MIDI's programs.
  - **`Factory`** holds the presets shipped with the firmware.
  - **`User`** holds the player's presets.
  - **`Tests`** holds the lab's. `Tests/Lab` has the presets the acceptance
    on the board plays against recorded benchmarks
    (`tools/lab/baselines.py`): Galaxy, a copy of the pad, and SawBass, one
    saw of the PowerBass. A preset of a category is voiced and moves; these
    do not, and a change to one re-records its benchmark.
- **Category folders:** the twelve under `Factory`. At mount, the firmware
  creates any of them that are missing under `User`. Any other folder of a
  section is a bank too, so a player can add one from a computer.
- **Preset files:** one preset per file, directly inside a bank's folder.
  A preset file elsewhere on the storage is no bank's: it is loaded by its
  path, at the console.
- **`Performances`** is reserved. Its contents are not specified yet.

## Names

A preset's name is its filename without `.toml`; the file does not
repeat it. A bank's name is its folder's.

A name:
- is UTF-8, 1 to 64 characters;
- contains none of `\ / : * ? " < > |` and no control characters;
- does not start or end with a space, and does not end with a dot;
- differs from every other name in the same folder by more than
  letter case. The synth's file system would tell two such names apart,
  but a player would not, and neither would a computer whose file system
  ignores letter case once the presets are copied there.

A name in `banks.toml`, and a path that names a file (in `system.toml`,
at the console, over MIDI), is exact, letter case included.

The firmware applies the rule when it saves a new preset and when it
names a preset or a bank: a name it refuses is not written, and the
console says which rule the name broke.
A file the storage already holds is not judged, so it is listed and
loaded under the name it has; nor is a file that is transferred to the
storage as a file (File Dump), whatever it holds.

## Text files

Every file is [TOML v1.0.0](https://toml.io/en/v1.0.0), encoded as
UTF-8.
- **Line endings:** the synth writes LF and accepts CRLF.
- **Byte-order mark:** the synth writes none and accepts one.
- **Comments:** a computer may add `#` comments. The synth ignores
  them, and a save from the synth does not keep them.

The first key of every file is `format`, an integer. This document
describes format 1.
- **Adding keys:** this never changes `format`, because older firmware
  ignores keys it does not know.
- **Changing an existing key:** `format` goes up only when the meaning
  or unit of an existing key changes.

## Values and precision

Files hold musical units, and so does the firmware: the preset in memory
(`preset_t`, `app/main/preset.h`) has the file's tables and keys, and
every number in it is a `float` in the key's unit. Nothing is converted
between a file and the preset in memory, and the sound engine
(`app/main/sound_engine.cpp`) makes the CSP's words straight from the units.

- **Load:** a number becomes the nearest `float`.
  - A value outside a key's range is clamped to the range. The ranges
    are what the engine can practically do, not what a MIDI controller
    reaches; the CCs cover only part of several of them. `attack = 0`
    therefore loads as the fastest attack the envelope has.
  - `inf` and `-inf` are values of their own for the keys that list
    them, and are clamped like any other number for the rest. `nan` is
    no number: the key takes the init preset's value.
- **Save:** a field is written as the shortest decimal that loads back
  to that same `float`. A hand-typed `cutoff = 1000` therefore stays
  `1000` after a load and a save. A field outside its key's range (a
  controller reaches past some of them) is written as what it would
  load as.
- **Exactness:** load → save → load returns the same preset, so no
  number of load/save cycles changes one. A host test checks this with
  presets drawn over every key's range.
- **Precision:** a `float` holds seven significant digits. A value typed
  with more is written back with the digits the `float` holds.
- **Number types:** any numeric key accepts a TOML integer or a float;
  `24` and `24.0` mean the same.
- **Integer keys:** `slope` and `bend_range` take whole numbers only: a
  value between two loads as the nearer, an exact tie as the one further
  from zero.
- **Names:** keys that hold a name take a lowercase string from the
  list given for that key.

Pitch and modulation amounts are in semitones, 12 to the octave, with
decimals for the cents. Hz values use A4 (MIDI note 69) = 440 Hz.

## Preset files

A preset file holds the sound: every field of `preset_t`. A missing key
takes the value of the
**init preset** (`preset_init`): one saw, an open 24 dB/oct lowpass with
no key tracking, an
organ envelope (fastest attack, full sustain, 9 ms release), velocity
off, its gain at 0 dB, so that the saw is at full scale,
no modulation until the wheel is moved: the wheel brings in LFO 1
as a vibrato of ±50 cents at 3 Hz. The init preset is also the sound
when no stored preset loads.

### `[voice]`

| Key | Unit | Range |
|---|---|---|
| `structure` | name: `"1+1"`, `"7+1"`, `"4+4"` | |
| `osc_mix` | percent, −100 = osc 1 only, +100 = osc 2 only | −100 … +100 |
| `unison_detune` | semitones per spread step | 0 … 1 |
| `unison_stereo` | percent | 0 … 100 |

`osc_mix` turns the other oscillator down, by up to 23.7 dB just short
of an end; at −100 and +100 it is muted. `unison_stereo` does the same
to the far side of each partial of a unison group, which lean left and
right in turn: 0 is every partial in the centre, 100 each on its own
side alone.

### `[[osc]]` (twice: osc 1, then osc 2)

| Key | Unit | Range |
|---|---|---|
| `wave` | name: `"saw"`, `"pulse"`, `"triangle"`, `"sine"`, `"noise"` | |
| `tune` | semitones, decimals for the fine part | −48 … +48 |
| `pulse_width` | percent of the cycle the pulse is high | 0 … 100 |

The pulse is DC-free at every width, so a width below 50 % sounds the
same as its mirror above 50 %. Both are allowed, so a modulated width
can sit on either side. 0 % and 100 % are silent.

`tune` replaces the coarse/fine pair. Coarse and fine are two ways the
CCs edit one pitch offset, so the file holds the sum: `-12.07` is an
octave down and 7 cents flat.

### `[filter]`

| Key | Unit | Range |
|---|---|---|
| `type` | name: `"lowpass"`, `"bandpass"`, `"highpass"` | |
| `slope` | dB/octave | 12 or 24 |
| `cutoff` | Hz, for MIDI note 60 (C4) | 8.18 … 14 388 |
| `resonance` | Q, or `inf` | 0.707 … 32, or `inf` |
| `key_track` | percent | 0 … 200 |

**Cutoff.** The filter tracks the final pitch, not just the key. For a
partial, the filter's frequency is

    cutoff × 2^((partial_pitch − 60 + pitch_modulation) / 12 × key_track / 100)

where `partial_pitch` is the partial's own pitch as a MIDI note number
(the note + the oscillator's `tune` + its unison detune) and
`pitch_modulation` is the pitch bend plus the pitch LFOs, in semitones.
So at 100 %, an octave of pitch from any source moves the filter an
octave. `cutoff` is the filter's frequency for note 60 with `tune` 0
and no modulation.

C4 is the reference that key tracking pivots on, so at 0 % key
tracking `cutoff` is the frequency for every note, tuning and bend.

The gateware clamps the cutoff at `FC_MAX` (14.4 kHz), its
measured-clean limit, so `cutoff` stops there. The range starts at MIDI
note 0.

**Resonance** is the filter's Q. 0.707 is Butterworth, no resonance,
and 32 the sharpest stable setting, the top CC 71 reaches. `inf` is
the filter with no damping at all: it self-oscillates. The Qs in
between, where the filter is barely damped, are left out.

### `[amp_env]` and `[mod_env]`

| Key | Unit | Range |
|---|---|---|
| `attack` | seconds, zero to full scale | 0.001 … 32 |
| `decay` | seconds, for 60 dB of the way to the sustain | 0.0047 … 151 |
| `sustain` (`amp_env`) | dB, relative to the peak | −60.206 … 0 |
| `sustain` (`mod_env`) | percent of the depth | 0 … 100 |
| `release` | seconds, for a fall of 60 dB | 0.0047 … 151 |
| `velocity` | percent: how far a soft note scales the envelope's amount | 0 … 100 |

`[mod_env]` also has:

| Key | Unit | Range |
|---|---|---|
| `depth` | semitones of cutoff | −129 … +129 |
| `pitch` | semitones of pitch | −48 … +48 |

**Envelope times.** The CSP's envelope (`app/main/sound_engine.cpp`) is a one-pole RC
with a wide level: once a pass, at 24 kHz, a segment moves its level
toward the target by the fraction `RATE` of the distance left. The step
is `D × RATE` in 2⁻³² — there
is no floor, no rounding worth a word: a segment is the exponential and
nothing else, and its speed is the exponential's time constant τ
(`csp::envelope_rate`):

    RATE = 1 − e^(−1 / (24000 × τ))

A time in a file is a number of time constants.

**Decay and release** end when the remaining distance to the target
is 60 dB below where it started (0.1 %), which for an exponential is
the same time from any distance:

    seconds = ln(1000) × τ

so a `decay` does not depend on the sustain it falls to, and a
`release` means 60 dB down in that many seconds from wherever it
starts. The amp envelope's level is the voice's linear gain, so a
release is a straight line in dB: −60 dB over its time.

**Attack** charges toward 1.3 × full scale and ends at full scale, with
0.3 / 1.3 of the way left:

    seconds = ln(1.3 / 0.3) × τ

**Amp envelope sustain.** The amp envelope's level is the voice's
linear gain, and the sustain is the gain the decay ends at, in dB below
the peak, at full velocity. The range ends at −84.3 dB (the knob's value 1);
the floor value is zero.

**Velocity.** At 0 % every note has the envelope's full amount. The amp
envelope's peak is 60.2 dB × `velocity` / 100 lower for the softest
note than for the hardest, in proportion in between. The mod envelope's
depth is scaled by the velocity once at 50 % and twice at 100 %, so a
hard note opens the filter further.

### `[[lfo]]` (twice: LFO 1, then LFO 2)

| Key | Unit | Range |
|---|---|---|
| `shape` | name: `"saw"`, `"pulse"`, `"triangle"`, `"sine"` | |
| `rate` | Hz | 0.0029 … 187 |
| `destination` | name, see below | |
| `depth` | the destination's unit, peak | see below |
| `delay` | seconds | 0 … 10 |

| `destination` | What it moves | `depth` unit | `depth` range |
|---|---|---|---|
| `"pulse_width"` | the pulse width of both oscillators | percentage points of pulse width, to one side | −50 … +50 |
| `"osc2_pitch"` | the pitch of oscillator 2 alone | semitones | −48 … +48 |
| `"pitch"` | the pitch of both oscillators | semitones | −48 … +48 |
| `"cutoff"` | the filter's cutoff | semitones | −129 … +129 |
| `"amplitude"` | the note's level | percent of the level | 0 … 100 |

`depth` is the peak: the LFO swings its destination by ±`depth` around
where the preset has it. Two destinations go to one side only, and there
`depth` is the whole way:

- **Pulse width:** the width moves between the oscillator's own
  `pulse_width` and `depth` points beyond it, towards 100 for a positive
  depth and towards 0 for a negative one. A width and its mirror in the
  square (30 and 70) sound alike, so a swing to both sides of a square
  would be heard as no modulation; from the square, any depth is heard.
  A width the LFO carries past 0 or 100 stops there, where a pulse is
  silent.
- **Amplitude:** the level moves between what the note's envelope gives
  it and `depth` percent below that, so at 100 the bottom of each cycle
  is silence and no note is louder with the LFO than without.

With no LFO, or before an LFO's delay has let it in, both are where the
preset has them.

`delay` is the time from a key going down until the LFO has its full
depth on that note. The depth rises from nothing as the square of the
time, slowly at first: a quarter of it is there at half the delay. Each
note counts its own time, and a note struck while others sound starts
from nothing beside them. At 0 the LFO is at full depth from the
start. The LFO itself runs on: the delay holds back its depth, not its
phase.

- **Destinations:** both LFOs take any of the five.
- **Reading order:** the loader reads `destination` before `depth`,
  whose range is the destination's.

### `[wheel]`

What the modulation wheel (CC 1) moves, and how far.

| Key | Unit | Range |
|---|---|---|
| `destination` | name, see below | |
| `amount` | the destination's unit | see below |

| `destination` | What the wheel moves | `amount` unit | `amount` range |
|---|---|---|---|
| `"lfo1_depth"` | the `depth` of LFO 1, on whatever LFO 1 moves | that of LFO 1's `depth` | that of LFO 1's `depth` |
| `"lfo2_depth"` | the `depth` of LFO 2, likewise | that of LFO 2's `depth` | that of LFO 2's `depth` |
| `"cutoff"` | the filter's cutoff | semitones | −129 … +129 |
| `"osc2_pitch"` | the pitch of oscillator 2 alone | semitones | −48 … +48 |

`amount` is what the wheel adds at its top, in proportion below it, on
top of what the preset has there: with the wheel at rest the preset is
as written. An amount below zero takes away: it closes the filter,
lowers the oscillator, or makes an LFO shallower where that LFO's depth
has a sign.

- **An LFO's depth:** the depth with the wheel's part stays within the
  range of that LFO's `depth`. The wheel's part waits for the LFO's
  `delay` as the preset's does: the delay is the LFO's, and the wheel
  sets how deep the LFO is once it is in. With LFO 1 on `"pitch"` and
  no depth of its own, the wheel is a vibrato.
- **Oscillator 2's pitch:** the filter stays where it is, as it does for
  the oscillator's `tune`: a voice has one cutoff.
- **Reading order:** the loader reads the LFOs' destinations and the
  wheel's `destination` before `amount`, whose range is theirs.

### `[part]`

What the sound asks of the part that plays it.

| Key | Unit | Range |
|---|---|---|
| `gain` | dB, the sound's own level: at 0, with the channel's volume at 0, a partial is at its full scale and one oscillator alone reaches 0 dBFS; `-inf` = off | −77.5 … +18, or `-inf` |
| `bend_range` | semitones, whole | 0 … 48 |
| `mode` | name: `"poly"`, `"legato"`, `"mono"` | |
| `glide` | seconds, 0 = off | 0 … 10 |
| `glide_auto` | boolean: true = glide only when a key arrives while another is held | |

`mode` is how the part plays the keys: `"poly"` is the 32-voice pool;
`"legato"` and `"mono"` play on one voice with last-note priority over the
held keys, Legato holding the envelopes over an overlapping key and Mono
starts them again on every key. `glide` is the slide's time, from the
envelopes' ln(1000) time constants (a thousandth of the interval left),
the same seconds whatever the interval (fixed time); it is used in Legato
and Mono only, where CC 5's law reaches from 31.25 ms to 10 s
([midi_schema.md](midi_schema.md)). `glide_auto` glides only between
overlapping keys. A change of play mode releases the part's held notes.

The gain is the preset maker's: a sound of many partials, or one that plays
chords, is turned down by it until it sits where it should against the
master limiter (threshold −6 dBFS). Eight partials at −18 dB of gain can
peak as high as a single partial does at 0.

A channel's volume, its pan and its two effects sends are not in a preset.
They are the channel's, set on the mixer's strip ([midi_schema.md](midi_schema.md),
CC 7, 10, 91 and 93), and a preset loaded into the channel leaves them as
they stand. The gain and the channel's volume add. A file that holds
`volume`, `pan`, `send_1` or `send_2` under `[part]` loads all the same:
the keys are passed over, as every unknown key is.

### Example: the factory preset `Pads/Supersaw.toml`

```toml
format = 1

[voice]
structure = "7+1"
osc_mix = 0
unison_detune = 0.070312
unison_stereo = 100

[[osc]]
wave = "saw"
tune = 0
pulse_width = 50

[[osc]]
wave = "sine"
tune = -12
pulse_width = 50

[filter]
type = "lowpass"
slope = 24
cutoff = 261.63
resonance = 1
key_track = 100

[amp_env]
attack = 0.041702
sustain = -3.7077
decay = 3.018
release = 8.8766
velocity = 61.417

[mod_env]
attack = 0.041702
sustain = 93.75
decay = 3.018
release = 25.15
velocity = 100
depth = 24
pitch = 0

[[lfo]]
shape = "triangle"
rate = 1.0014
destination = "pitch"
depth = 0.09375
delay = 0

[[lfo]]
shape = "triangle"
rate = 3
destination = "pulse_width"
depth = 0
delay = 0

[wheel]
destination = "lfo1_depth"
amount = 0.5

[part]
gain = -18.0618
bend_range = 2
mode = "poly"
glide = 0
glide_auto = false
```

## `system.toml`

Settings that belong to the instrument rather than to a sound.

```toml
format = 1

startup_preset = "Presets/Factory/Pads/Supersaw.toml"
```

| Key | Meaning |
|---|---|
| `startup_preset` | the preset loaded at power-on, as a path from the root; absent or missing file = the init preset |

New instrument-wide settings are added here as keys.

## Banks

What MIDI numbers is what the storage holds:

| MIDI | The storage |
|---|---|
| Bank Select MSB (CC 0): a **section** | a folder of `Presets` |
| Bank Select LSB (CC 32): a **bank** of the section | a folder of the section's |
| Program Change: a **preset** of the bank | a file of the bank's |

A section has 128 rows for banks and a bank has 128 rows for presets. A
row may be empty. `banks.toml` holds which bank and which preset is at
which row, by name:

```toml
format = 2

[bank.0]
name = "Melodic"
60 = "FrenchHorn"

[bank.136]
name = "Pads"
0 = "Supersaw"
1 = "Galaxy"

[bank.264]
name = "Pads"
```

| Key | Meaning |
|---|---|
| `[bank.<n>]` | the bank at Bank Select value *n*, 0 … 16383: its section × 128 + its row |
| `name` | the bank's name, which is its folder's in its section's folder |
| `<p>` | the preset at program *p*, 0 … 127: its name, which is its file's without `.toml` |

Bank 136 is section 1, row 8. It is shown as `Factory/Pads` and its folder
is `Presets/Factory/Pads`; its program 1 is the file
`Presets/Factory/Pads/Galaxy.toml`.

| Bank Select MSB (CC 0) | Section | What it holds |
|---|---|---|
| 0 | `GM` | General MIDI's programs, at the standard's numbers |
| 1 | `Factory` | the presets shipped with the firmware |
| 2 | `User` | the player's own |
| 127 | `Tests` | the lab's, which its scripts choose by number; a surface need not show it |

The sections are the firmware's (`app/main/banks.hpp`). The banks and the
presets are the storage's. As shipped, `Factory` has the twelve categories
at rows 0 … 11 in the order of their names (Arps, Basses, Bells, Brass, FX,
Keys, Leads, Organs, Pads, Percussion, Plucks, Strings) and `Drums` at 12,
and `User` has the twelve at the same rows, empty. General MIDI 2 divides
Bank Select the same way: the MSB is the kind of sound and the LSB the
variation bank.

- **A number is a row.** Nothing renumbers by itself: emptying a row moves
  no other row, so a song keeps addressing the same sound.
- **An empty row is the init sound.** A Program Change to a row that holds
  no preset loads the init preset: a row of a bank, a row of a bank that is
  not there, a section that is not there.
- **Banks are per channel.** Each MIDI channel has a current bank, 0
  at power-on. Bank Select alone changes no sound: CC 0 (MSB) and
  CC 32 (LSB) each set their half of the channel's bank number, and the
  bank applies at the next Program Change on that channel, as the MIDI
  specification has it.
- **Program Change** on a channel loads that channel's current bank's
  program into the part playing the channel. Notes already sounding
  switch to the new preset at once. A file that does not read is reported
  and changes nothing.
- **Reading:** `banks.toml` is read when a Program Change needs it.
  A missing file means there are no banks. A file that does not read, or
  is of another format, is reported, and a Program Change then changes
  nothing.
- **The GM section** has one bank, `GM/Melodic`, bank 0. Its programs are
  at the numbers the specification gives them, less one, so a GM file's
  Bank Select 0 and Program Change reach the sound it means: GM's French
  Horn is its 61 and Program Change value 60. A GM program not yet made is
  an empty row.
- **The Tests section** has one bank, `Tests/Lab`, bank 16383, the highest
  number there is (Bank Select MSB 127, LSB 127). The lab's acceptance
  loads its presets by Bank Select and Program Change.

### Editing the banks

A bank's presets, and a section's banks, are edited as a spreadsheet's
rows are (`app/main/bank_edit.hpp`). Each edit changes the files, the
folders and `banks.toml` together.

| Edit | A preset | A bank |
|---|---|---|
| **save** | the channel's sound goes to a row under a name, as a file in the bank's folder; what was at the row is replaced, its file deleted | |
| **new** | | an empty bank at an empty row, and its folder |
| **clear** | the row is emptied and the file deleted | the row is emptied and the folder deleted with what is in it |
| **rename** | the file is renamed | the folder is renamed |
| **move** | to another row, of the same bank or another; to another bank the file moves | to another row, of the same section or another; to another section the folder moves |
| **copy** | a copy of the file at another row, under the preset's name, or with a number after it where the bank has that name: `Galaxy 2` | |

A move or a copy **replaces** what is at the row it lands on, or
**inserts**: what is at the row, and what follows it without a gap, then
moves one row. Within one table the rows move toward the row the moved one
left, which takes the last of them, so the others keep their numbers;
otherwise they move down, and the edit is refused where no row below is
empty.

A name follows "Names" above, and a table holds a name once whatever its
letter case: a bank its presets', a section its banks'.

The console's `bank` command does all of these ([console.md](console.md)).

### Changes made by hand

The storage can be changed as files, from a computer or at the console.
When the synth starts, and at the console's `bank scan`, it takes in what
it finds, in the order of the names:

- a folder of a section's that is no bank's becomes the bank at the
  section's first empty row;
- a preset file in a bank's folder that is at no row takes the bank's
  first empty row;
- a row whose file is gone is emptied.

A bank whose folder is gone stays, with no presets.

## Loading

- **Unknown keys and tables:** ignored.
- **Missing keys:** take the init preset's value.
- **Out-of-range values:** clamped to the range.
- **Unknown names:** the key takes the init preset's value.
- **Arrays:** extra `[[osc]]` or `[[lfo]]` entries are ignored; missing
  ones take the defaults.
- **Unreadable files:** a file that is not valid TOML, or whose
  `format` is newer than the firmware's, is not loaded. The active
  preset stays as it was, the error is reported, and the file is left
  untouched.

## Saving

`banks.toml` and preset files are saved the same way.

To save `Name.toml`, the synth:

1. writes the new preset to `Name.toml.new` and closes it, which commits
   it to the flash;
2. renames `Name.toml.new` to `Name.toml`, which takes the place of the
   old preset in one step.

`Name.toml` is therefore the old preset or the new one, whole, whenever
the power is lost: the file system keeps both promises through a power
loss ("File system" above). The host test `app/test/safe_file_test.cpp`
runs these steps on the firmware's own LittleFS and cuts the power before
and in the middle of every flash operation of several hundred saves.

What a power loss can leave is a `Name.toml.new`. The next mount removes
it.

A save is heard: while the storage is written, the effects stand still
and a soft tone takes their place; a recording over the USB sound card
fades to a short silence there and back
([firmware_architecture.md](firmware_architecture.md), "The save sound").

The preset is not written straight to `Name.toml`: a new file gets its
entry in the folder when it is created, so a power loss during the first
save of a name would leave an empty preset under it.

Over MIDI a file travels as a File Dump
([midi_schema.md](midi_schema.md), "File Dump"), to any place on the
storage, and is saved as above. Nothing on the storage is protected from
a surface or from the console.

A preset saved in a section other than `User` starts with the copyright
notice every source file carries:

```
# Copyright © 2026 Thor H. Linløkken <thj@thj.no>
# License: CERN-OHL-S v2
```

Those presets are source, so a preset voiced on the board, saved
there and read out with `make fw-storage-read` is committed as it is.
`User` presets are the player's data and get no notice. A preset that is
moved or copied keeps the file it has.

## From a computer

A computer reaches the files over the console's port, the socket marked
`COM`:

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
- **A new control panel on a synth in use:** the panel's files are in the
  storage too, so a firmware update does not bring them. Read the storage
  into a folder, replace that folder's `Web` with `app/storage/Web`, and
  write the folder back: the presets come through untouched.
- **Requirements:** the commands find ESP-IDF through the firmware
  build, so run `make fw` once first. They need the serial port, so
  leave the console (`Ctrl-A K`) before running them. `ESPPORT=/dev/...` picks the
  serial port if esptool doesn't find it, and `ESPBAUD=...` another speed
  than 460800 baud, at which the partition takes about a minute each way.
- **Reset:** the synth reads its storage at boot. esptool resets it
  after every command, so it boots with what was just written.

## Factory content

The factory presets, the default `system.toml` and the control panel's
page (`Web`) live in the repo
under `app/storage/`, mirroring the root above. The sound the synth
starts with is `Presets/Factory/Pads/Supersaw.toml`: `system.toml`
names it as the startup preset, and `banks.toml` has it at program 0 of
bank 136, `Factory/Pads`. `make fw-test` checks that
every preset and `banks.toml` read and are already in the
writer's own form, so they read back exactly, that every
preset starts with the copyright notice, and that `banks.toml` and the
folders say the same: every row's preset is a file of its bank's folder
and every preset file is at a row.

A firmware update never writes the `storage` partition, so it cannot
overwrite user presets. `make fw-storage-flash` packs `app/storage/`
and writes it; first-time setup uses it, and it erases all user
presets. If the partition does not mount, the synth reports it, runs
on the init preset, and never formats the partition on its own.
