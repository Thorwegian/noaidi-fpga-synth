# ESP32 Firmware Architecture

Copyright © 2026 Thor H. Linløkken <thj@thj.no>
License: CERN-OHL-S v2

Four modules in a row behind the event bus: the synth model plays the
sound engine, the sound engine sends through the engine link, the one owner
of SPI and the page-swap discipline; one output goes back to the surfaces.

```
din1/2 ─► midi_in ──event bus──► synth model ──► sound engine ──► engine link ──SPI──► FPGA
BLE   ──► ble_midi               (presets,       (parameters,     (transport + swap)
                                  MIDI)           events, voices)
                     └──► midi_log, display, ... (other subscribers)
                                 └──► midi_out ──► BLE notifications (the surfaces)
```

Every event on the bus carries its **source** (`din1` or `din2`, the two
DIN inputs; `ble`; or the firmware itself). The synth model sends a CC that edited
the preset back out through `midi_out` to every surface but the one it
came from, so a knob moved on one surface moves on the others and none
hears itself (the transport; the whole preset on a Program
Change). A note is sent on to the panels, whose channel strips show what is
played, and to no other output: how MIDI is passed from an input to an
output is not built.

## midi_in

Parses the UART byte stream into MIDI events and publishes them on the
event bus. Knows nothing about voices or the FPGA. Two UART ports (DIN,
the panel), each with its own parser and its own silence rule: a message
half-received before a 50 ms gap is dropped; and once a port has seen
Active Sensing (FE), 500 ms without a byte — the standard's 300 plus 200 of
tolerance — is a broken link, so that port's notes come off through the
CC 123 path, its running status is cancelled, and silence is harmless
again until the next FE. A source that never sends FE is never judged by
silence, and the UART is never flushed (a flush dropped the first
message after a pause). BLE MIDI has its own parser and no silence rule;
the link's disconnect is its equivalent.

## midi_out

The outputs. One queue and a task at priority 3 (below the inputs and
the synth model, above the console): what the model queues is framed as
MIDI 1.0 over BLE, as many messages a packet as the negotiated MTU
holds, and sent as a notification on the MIDI characteristic once a
central has subscribed; without one the messages are consumed, not
kept. A producer never blocks: a full queue drops and counts. A free
UART's TX pin is the wired MIDI OUT when the board has the driver, a
second output on the same queue.

A SysEx frame of the synth's own is a few bytes and travels in the queue;
a longer one, a File Dump packet, is a block in the PSRAM that the queue
carries by its address and the task frees. The USB MIDI port's FIFO is 64
bytes, sixteen packets of three MIDI bytes, so a longer message is written
piece by piece as the host takes it, and the task waits for a host that
reads. One that does not, a port no program has open, is waited for once,
20 ms, and then loses what does not fit until it reads again.

Every message is queued with who it is for (`midi_recipients_t`,
`midi_out.h`). A change of state is for every output but the one it came
through, so a surface never hears itself. A reply is for the output of the
surface that asked, alone: a state request is answered to its sender, and
the other surfaces hear nothing of it. A note is for the panels but the one
that played it: the WebSocket port is the synth's own to fill, and what a
panel is shown is chosen for it.

## synth model

`voice_alloc.cpp`. Subscribes to MIDI events and plays the sound engine with
them. It owns what is MIDI's and the presets': the CCs' laws and the pairing
of a coarse and a fine CC (`cc_map`), the RPN mechanism, each channel's
bank and program, the sustain pedal, panic, and the feedback to the
surfaces. A CC that edits the preset sets its value on the
engine's tree; a note on or off is the engine's event.

- **Omni.** Every MIDI channel plays the engine's first channel, and that
  channel's part of the engine's tree is the active preset.
- **One task.** The model's task alone sets the engine's parameters, commits
  and sends its events; the library and the console hand their presets
  to it through its queue, so a commit never sends another task's half-set
  values.
- **Commits.** CC edits and the wheel are committed at most 66 times a
  second, whatever the CC rate, so a controller sweep cannot flood the link.
  A pitch bend, a loaded preset and a change of play mode are committed at
  once.
- **Play modes.** CC 126/127 and 68 edit the part's `mode`. A change of
  mode is committed at once and releases the channel's held notes (CC 126
  and 127 as the standard says), so the next key already plays under the
  new mode's rule.
- **Sustain pedal** (CC 64): while it is down, a note off is held back,
  counted by its note, and the engine's voice stays held, its envelopes
  where they are. Pedal up sends every note off it held back; a key struck
  again while the pedal holds its last strike gets a voice of its own, and
  the note offs release the strikes oldest first. A mono part's pedal is
  the engine's: the note offs go through and the engine's key stack holds
  the key.

## sound engine

`SoundEngine` (`sound_engine.hpp`): the sound engine as one class, between
the synth model and the engine link. Nothing above it names a word of the
CSP's memory or holds a voice number.

- **Parameters.** A tree of `float`s in musical units that follows the
  preset file's tables: `engine.channel[0].lfo[1].rate`. A channel's part of
  the tree is a `preset_t` with the performance's state beside it (the bend
  in semitones, the wheel from 0 to 1), so loading a preset is an
  assignment. The wheel moves the one parameter its preset routes it to:
  the engine adds the wheel's part where it converts that parameter, so
  the wheel takes no word and no row of the control program. What is set
  on the tree takes effect on `commit()`: the engine
  compares each channel with what it committed last, converts what changed
  to words and hands them to the link as one batch, which is one swap.
- **Events.** `note_on(channel, note, velocity)`, `note_off(channel, note)`,
  `sustain_pedal(channel, down)`, `all_notes_off(channel)` and
  `all_sound_off(channel)`. An event is sent at once, with the parameters
  last committed.
- **Voices.** The engine keeps the voices (Voice lifecycle, below): it picks
  the voice for a note, pairs a note off with its note on, gates the
  envelopes, moves the voice's wire to its channel, points its partials at
  that channel's sinks, and strokes the note-on into the pipeline
  (`STROKE`, memory_map.md) so the voice starts with no filter or limiter
  state of the last note it carried. In Legato and Mono a channel plays on
  one voice (the one that last played it, held or releasing) and keeps a
  stack of its held keys, newest last, last-note priority: an overlapping
  key in Legato writes the new note without the attack, the stroke or the
  fades, while Mono starts them again on every key; releasing the top key
  returns to the next held one.
- **Wiring.** The engine builds the DSP graph (`csp/dsp_graph.hpp`) with
  loops, and the synth's sizes are its: 16 channels, 32 voices of 8
  partials. A graph is wired for a set of paths (`Wiring::Paths`: what a
  channel's LFOs move), and its program spends no cycle on another. A knob
  loads no program: what a knob reaches is wired whatever the tree holds,
  and only a path no knob reaches follows the tree. An LFO's depth, shape
  and destination are knobs, so the tree's program has every path: each of
  a channel's two LFOs is a record of its own, moving all five
  destinations, and its four waves are all computed at its phase with the
  shape's word choosing among them. Every channel is wired alike and every
  voice alike, and the graph loops over them. A channel's LFO is its own in
  everything: its rate, its depths, its shape, and a phase that runs free
  and is zero when the program loads, nothing writing it again. The channel
  computes each LFO's swing of each destination and leaves them apart in
  its record; a voice adds them into its own sinks, each weighed by the
  voice's fade for that LFO.
- **The fade.** An LFO's delay is the program's to run. A voice's fade for
  an LFO is a dword the program keeps: it rises by a step a pass, and the
  voice takes the LFO by the square of the lesser of it and 1.0, so the
  LFO comes in slowly at first, is all there when the delay has passed,
  and stays. The step is the channel's, 1.0 over the delay's
  passes, set with the LFO's other words. The engine writes a voice's fades
  to nothing at its note-on, with the attack, and nothing after: a delay
  turned under a held note changes the slope from where the fade is.
- **The glide.** The pitch's slide is the program's too. The firmware
  writes the start pitch word at every note on, from the pitch the voice
  was sounding (a running glide's position comes from the audio clock, the
  TDM frames extrapolated from the last chunk), and the target note word.
  A dword state advances by the channel's step, its high word reading 0 …
  the word maximum over the glide time; the program evaluates a soft-knee
  curve's linear part and curvature from four per-voice words, so the
  pitch's slope is zero at both ends and constant through the middle (the
  knee's share of the glide is capped at 35% so its squared distance fits
  a word on the shortest settings).
  Pitch and key tracking both read the glided note. The progress's write
  is forced, as an envelope's level's, because the CSP has moved it since.
- **Rewire and reload.** The first commit, and a commit of a tree with
  other paths than the wired ones, wires a graph for the tree's paths, has
  it build its program and loads it with every word the engine owns: a
  graph lays its memory out for itself, so no word is where the last
  program had it. Every voice is silent and idle after it. The engine goes
  on with the graph it has until the new one has built. With every path on
  a knob the first commit's program is the only one: no knob and no preset
  change loads another. A change of an LFO's shape writes the shape word of
  the channel's own record.
- **The link.** The words and the program go out through
  `SoundEngine::Link`, which the engine link implements and a host test
  records (`make fw-test`). The link also answers the audio clock
  (`audio_frames`): the TDM task's frame count, anchored to the system
  timer on each chunk and extrapolated between them, so the engine can place
  an event in audio time.

## engine link

The **single owner** of the SPI bus and of the shadow-page discipline.
Nothing else in the firmware may call `fpga_word_write`/`fpga_swap`
once `engine_link_init()` has run (`main.c`'s boot SPI self-test
writes directly before that).

- Starts only when there is a gateware to talk to. Switched on, the ESP32
  is ready before the FPGA has loaded its gateware from flash, and the
  self-test and the program are written once. `main.c` therefore waits
  (`spi_link_await_gateware`) until the link answers with the ID nonet and
  the pass counter counts, and logs how long that took. A board with no
  programmed FPGA waits ten seconds, logs it, and boots on to the console.
- Holds the CSP at boot and runs the self-test. The CSP stays held until the
  sound engine's first commit hands the link a program.
- Loads a program the sound engine hands it, with the words that go with
  it, while the CSP is held: the registers are cleared, the rows and the
  decode ROM written and read back, the words sent, and the CSP let go. The
  boot's load reads every register back before that. The synth model's log
  has what the commit took (the time, each heap's free bytes, the stack
  left), the link's what it loaded and how long the CSP was held.
- Keeps a full RAM image of the parameter space. The engine's writes change
  the image; the link writes dirty words to the shadow page and swaps.
- The mirror-both-pages rule ("after a swap the new shadow page is
  one write batch behind") is implemented here, in exactly one place:
  after a swap, the link re-writes the words dirtied by the previous
  write batch. Callers never think about pages.
- Runs on a **fixed 1 kHz tick** (matches MIDI's practical event
  ceiling): each tick sends the image's pending words, at most 480 of
  them, and commits them with one swap if there were any. Bounded swap
  rate, natural batching, at most 1 ms of tick latency.

## Voice lifecycle

The voices are the sound engine's (`SoundEngine::Voice`).

**A voice is an instance of a keystroke, not a key.** Hitting the
same key again does NOT deallocate or recycle the voice still
sounding that key's previous strike — every note-on allocates a
fresh voice and prior tails keep ringing underneath.

Three voice states, because "key held" and "voice in use" are
different facts:

| State | Meaning |
|---|---|
| `held` | key down (or its note off held back by the sustain pedal), the voice's envelopes started and not yet released |
| `releasing` | key up, the envelopes in their release segment; available again, the longest released first |
| `idle` | never struck, or silenced (CC 120) — free for allocation |

- **Allocation preference** (note-on): least-recently-used idle →
  the releasing voice whose key came up earliest → steal oldest held.
- **Tail end**: the firmware does not estimate it. The sound's
  end is the pipeline's: the voice's gain word is the envelope's level,
  a linear gain that falls at a constant number of dB a second
  and is silent at zero and below. A released voice is simply ranked by
  the order of its key-up, a fact; when all 32 are in use the one
  released longest ago is reused, and its new attack starts from
  whatever level its tail is at — the normal poly-synth steal.
- **Note-off pairing**: FIFO — release the oldest held voice carrying
  that note on that channel. A stolen voice carries a new note and is
  skipped; its orphaned note-off finds nothing, unless the same key is
  held again by then, whose voice it releases.
- **The envelopes' stages are the firmware's**: a note-on writes
  attack to both of a voice's envelopes, a note-off writes release, and
  the CSP owns only the attack's end at full scale. There is no
  level-sensitive gate, so a voice stolen while held gets a new attack
  like any other, from the level it is at, whichever preset or channel
  takes it.
- **Legato and Mono.** In these two play modes a channel has one voice and
  a stack of its held keys (newest last, as deep as the voice pool),
  last-note priority. A key pressed while another is held pushes onto the
  stack and plays the channel's voice: Legato writes the new note and
  leaves the envelopes, the fades and the first key's velocity; Mono writes
  the attack and the fades, strokes the voice and takes the new velocity.
  A note-off of a key below the top only removes it; the top key's off
  settles on the next key still held, the same way (Mono with a new attack
  and its stored velocity, Legato without), or releases the voice when the
  stack is empty. While the sustain pedal is down a note-off leaves its key
  in the stack, held by the pedal; on pedal up the keys the pedal let go
  fall out and the voice settles once, on the newest key still down or in
  release. A change of play mode clears the stack and releases the held
  voices.

## Preset storage

`storage` mounts the LittleFS partition at `/storage` and loads
`system.toml`'s startup preset at boot; `preset_file` and `preset_units`
read, write and save preset files ([storage_format.md](storage_format.md)).
`banks` maps Bank Select and Program Change onto preset files through
`banks.toml`, and `bank_edit` is what is done to that table (a save, a
clear, a move). The console's `bank` command and a surface's SysEx edits
are two fronts to it, both through `library::edit()`, which does one edit
at a time, puts a saving channel on the program it saved, and tells every
surface that the table changed; `voice_alloc`
keeps each channel's bank and the program it holds. Whatever reads `banks.toml` runs on the **library** task
(`library.cpp`), not the voice task. At a Program Change the voice task
posts `{bank, program}` to a short queue and goes on to the next event; the
library reads banks.toml and the preset file (tens of milliseconds from
the flash), coalesces a storm of changes to the last one, and hands the
finished preset back through `voice_alloc_set_program()`, applied between
two MIDI events — so a change under held keys never delays their note-offs
or overflows the event queue. The same task answers a surface that asks
what the banks and their programs are called
([midi_schema.md](midi_schema.md), "The library"), with frames that
`library_core.hpp` builds.
A preset reaches the synth model through `voice_alloc_set_preset()`,
which queues it with the MIDI events, so a load lands between two
events, never in the middle of one; `voice_alloc_get_preset()` copies the
active preset out the same way. A channel holds a program when a Program
Change loaded its preset or its sound was saved as one, and none when the
preset came another way.

`file_dump` is MIDI's File Dump between the storage and a MIDI port
([midi_schema.md](midi_schema.md), "File Dump"): a task of its own, since
a file is read and written at the flash's pace, fed by a queue that every
MIDI input's SysEx frames of that kind go to. The file is whole in the
PSRAM while it travels. The rule a name on the storage keeps is in
`storage_name.hpp`, for the console's saves and for the files that come
this way.

## The two kinds of RAM

The ESP32-S3 has its own RAM and, on the module, 8 MB of PSRAM. They are one
heap to `malloc()` and two to the firmware, because they run out apart:

- **The chip's own RAM** is fast and scarce. Some things can come from
  nowhere else: a task's stack (unless the task never touches the flash),
  FreeRTOS's queues and semaphores, the Bluetooth controller, the USB
  controller's buffers, lwIP's sockets. When it is gone the heap still shows
  megabytes free and those are what fails: a connection is refused, a
  Bluetooth packet finds no buffer.
- **The PSRAM** is large and slower: every access goes through the data
  cache. Reading or writing it from one end to the other costs little,
  because a cache line serves many bytes in a row; jumping about in it costs
  a miss a jump.

So the rule for what goes where is by how often a thing is touched, not by
whose it is. Small data that a computation works on (state variables, the
array a transform runs in) stays in the chip's own RAM. Large data that is
read or written now and then, or from one end to the other (buffers, queues,
histories, a program's image), goes to the PSRAM. What is touched
very rarely could go to the file system, and does not while the PSRAM has
room.

A task's stack is sized from what the task has used: the deepest use `tasks`
has shown after the passes and the soaks of `tools/lab` have run in one boot,
plus at least 1 KiB, rounded up to half a KiB. A stack that would gain less
than 1 KiB by it keeps its size. So does one whose deep paths have not all
been run (TinyUSB's task, with the sound card's streams open), and so do
ESP-IDF's own tasks.

What tells the two apart on a running synth:

- `mem` on the console prints them on a line each: what is free, the least
  that has been free since boot, and the largest block left in one piece.
- `mem start` prints what each step of the start took of each. `app_main()`
  marks every step as it ends (`ram_ledger.hpp`; the ledger itself is
  `ram_ledger_core.hpp`, tested on the host), and a mark prints and
  allocates nothing.
- `tasks` prints each task's stack: its size and how much of it has never
  been used.
- `mem` and `tasks` cost audio while they run (see "The TDM bus").
- `tools/lab/ram_profile.py` reads all three and adds what happens after the
  start and under use: the free RAM once a second, and after a page load,
  open panels, a state request, a chord and a preset load.

## Tasks and their priorities

One rule sets the order, and `app/main/task_priority.h` holds every number:
a task with a deadline it cannot miss runs above every task that can wait a
few milliseconds. Among those that can wait, what carries a note runs above
what carries a packet, and what carries a packet above what is only read or
looked at. Every task is on core 0 but the effects, which have core 1 to
themselves.

| Priority | Task | What it must keep |
|---|---|---|
| 23 | `btController` (ESP-IDF) | the radio's timing |
| 22 | `tdm_link`, with `esp_timer` (ESP-IDF) | a chunk of 16 frames on the TDM bus every 333 us, both ways: a late chunk is a gap in the sound |
| 21, 20 | `nimble_host`, `sys_evt` (ESP-IDF) | nothing to the millisecond: Bluetooth's host and the event loop |
| 10 | `effects` (core 1) | a chunk's wet return within the chunk |
| 7 | `TinyUSB` | the sound card's packets, one a millisecond each way; the MIDI port and the network adapter ride the same task |
| 6 | `engine_link` | the 1 kHz tick to the FPGA, which may lag a millisecond or two unheard |
| 5 | `midi_din1`, `midi_din2`, `ble_rx`, `voice_alloc` | notes: a few milliseconds |
| 4 | `tcpip` (lwIP) | packets |
| 3 | `midi_out`, `websocket_midi`, `httpd`, `library`, `file_dump` | what the surfaces are told, what the network serves, a preset's reads from the flash, a file's way to and from it over MIDI |
| 2 | `console`, `midi_log` | what is read at a terminal |
| 1 | `case_light`, `engine_meter` | what is looked at |

ESP-IDF sets its own tasks' priorities (`esp_task.h`), and two of them that
can wait, Bluetooth's host and the event loop, sit near the top. The bus
task is therefore given the timer task's priority, above both and under the
Bluetooth controller, which ESP-IDF wants among the highest on its core
(its guide's "Built-in Task Priorities"). The bus task runs for about a
fifth of each chunk, so it keeps nothing below it from the core.

## Console

`console` owns the firmware's console channel: UART0 at 115200, the module's
CH343 bridge in the socket marked `COM`. On a VT100 terminal it splits the
screen like an IRC client: a scroll region for
everything printed, a status bar, and an input line with a line
editor, history and Tab completion. Until a terminal has answered its
size query it draws no layout, and a script reading the port gets plain
lines. `stdout`, `stderr` and so ESP_LOG
print through it, from any task, without breaking the line being
typed. It keeps the last 80 KB of printed lines, paged with PgUp/PgDn;
Return on an empty line redraws the screen from them. The scrollback, the
history and Tab's candidates are in the PSRAM: they are written once and
read when someone asks (`console_core.hpp`, tested on the host). `cli`,
`cli_banks` and `cli_system` register the commands:
files, presets, banks, and system state. Commands run in the console
task. The status bar's right end is a meter the engine link feeds
(`engine_meter`, priority 1): one column per 0.375 dB of the master
limiter's gain reduction. The task reads `DIAG_LIMITER` sixty times a
second. Each reading that differs from the last goes, the gain as it was
read, to the surfaces that asked for the meters (`midi_sysex.cpp`;
`midi_schema.md`, "Meters"), through `midi_out`'s queue as any frame does.
For the status bar the task takes the log of the gain in whole numbers
(`limiter_meter_core.hpp`, tested on the host) and gives it the deepest of
each three readings, twenty times a second.

**The UARTs.** UART0 is the console's and the flashing path's: the
module's CH343 on GPIO43 and GPIO44, the socket marked `COM`, where the
ROM prints its boot lines. UART1 receives MIDI in 1 (`U1RXD`,
GPIO18) and UART2 the panel port's input, both receive-only through an
optocoupler. The carrier's J12 header carries `PANEL_UART_TX` and
`PANEL_UART_RX` on GPIO15 and GPIO16 for the front panel board
(noaidi-fpga-synth-kicad); a controller's receive half is one pin,
so a two-way link there means the panel port's optocoupler no longer
drives UART2's.

**The USB device.** `usb_device` puts the synth on the socket marked `USB` as
one device with three functions, TinyUSB under esp_tinyusb (`usb_device.cpp`):
a MIDI 1.0 port and a network adapter (CDC-NCM), each with a 64-byte bulk
endpoint each way, and a stereo sound card (Audio 2.0) with an isochronous
endpoint each way. The device is installed before the engine link is built, so
a host sees it in the first second whatever state the gateware is in.

The controller sets two limits, and the three functions sit at both. It has
five transmit FIFOs, so four IN endpoints beside the control endpoint: MIDI,
the network's two and the sound card's capture. And the receive FIFO and all
transmit FIFOs share one memory of 256 words, of which TinyUSB's allocator
gives out 241 of the 242 it has (the sum is in `usb_device.cpp`).

`usb_midi` is the MIDI function. The host's bytes go through a parser instance
of their own — running status belongs to a stream, and the DIN inputs' silence
rules do not apply here, since a USB stream has no Active Sensing to send and
no half message crosses a packet boundary — and are published as
`MIDI_SOURCE_USB`. Its output is the same queue the BLE surface reads
(`midi_out`), which is what makes a preset read-back observable on the cable
that asked for it.

**The sound card.** `usb_audio` is the audio function: two channels of 16
bits at 48 kHz each way. Its own document is [usb_audio.md](usb_audio.md).
What the computer records is the synth's clean
limited mix, the capture pair on line 1's slots 1 and 3, without the
computer's playback. What it plays enters the outputs after the master
limiter: the return line's slots 1 and 3 carry it to the FPGA, where it is
added raw to the 48 kHz output and linearly interpolated to 96 kHz for the
other outputs, saturating. It is neither limited nor captured. A full-scale
sample from the computer is the output's full scale there. The TDM task is
the one caller of both directions, a chunk of 16 frames at a time: the bus's
clock is the audio's.

The capture endpoint is asynchronous and the playback endpoint adaptive, the
pair a class driver takes without a feedback endpoint, for which the
controller has no transmit FIFO left. Playback follows the computer's clock
and capture's source is the synth's, some parts in a million away; the two
would drift apart in a recording. Capture is therefore resampled to the
computer's rate (`CaptureSlide` in `usb_audio_core.hpp`): its phase is
trimmed as TinyUSB's flow control sends a packet of 47 frames (FIFO low) or
49 (high), 2 ppm a packet, so every packet lands at the nominal 48 frames
and the recorded stream stays on the computer's clock. Its FIFO holds
sixteen packets and aims at one and a chunk, 65 frames; before the
computer's first packet the FIFO is held at that aim, discarding the oldest
frames as they arrive. When the FIFO is full a chunk written to it pushes
its oldest frames out. `usbaudio` counts the packets by size, the frames
pushed out and the trim in parts per million. The capture reads the clean
output pair on line 1's slots 1 and 3, the limited mix without the
computer's playback; the playback arrives on the return line's slots 1
and 3, is linearly interpolated to 96 kHz and joins the outputs after
the limiter; the 48 kHz output pair gets it raw after the half-band
resampler.

Playback arrives at the computer's rate, which is some parts in a million
off the synth's, so the frames that wait would slowly run out or pile up.
They are held at a set number instead, 96, by making up or losing one
frame at a time (`PlaybackPacer` and `Slide` in `usb_audio_core.hpp`, tested
on the host):

- **The fill** is what the pacer steers by: the frames in the FIFO and,
  beside them, what the computer has made of its next packet since the last
  one landed, from the two times. A packet brings 48 frames at once and the
  bus takes 16 at a time, so the frames in the FIFO alone move in steps of
  16; the fill moves by fractions of a frame.
- **A slide** starts when the fill, smoothed over 128 chunks (43 ms), is
  more than 2 frames from the mark and no slide is under way. For 256 frames
  (5.3 ms) the playback is read between two neighbouring frames, a 256th
  further along at every frame, and at the end it is a whole frame behind
  (one frame fewer was read) or ahead (one more). There is no step in the
  sound, and between slides the computer's frames pass as they are. One
  slide after another mends 187 frames a second; a clock at the limit of
  what USB allows (500 parts in a million) asks for 24.
- **The start** is on the mark: the bus waits until the fill reaches it and
  throws away what is over.
- **What a slide cannot mend** is left as it was: with less than a chunk
  and a frame waiting the bus falls silent and starts over, and with more
  than the FIFO can hold two packets beyond, a chunk is thrown away. Each is
  heard.

The 96 frames are the playback's buffer and the delay it adds, as a pro
audio interface counts them: the computer sends its packet at the fixed
place in its frame, and no allowance is made for a packet that slips to the
other end of its frame. Just before a packet lands all but a packet's worth
of the fill is in the FIFO, and it still has to be the chunk and the frame
the bus takes, and the 3 frames by which the fewest waiting was measured
under its place while the instrument was played: 48 + 17 + 3 = 68; with the 8-frame dip a
storage write leaves behind and some room, held as 96, which is six chunks. A packet that stays away altogether or lands far
from its place is beyond that: by where in the bus's chunk it was due, its
frames are made up or the playback runs out once.

The output latency, from a frame's arrival to the synth's outputs, is those
frames and what follows them: the return's ring, which the task fills three
chunks (1 ms) before the bus sends them, and the playback route in the
gateware: one 48 kHz frame meeting the right's TDM slot and three 96 kHz
samples of linear interpolation, 0.05 ms. That is 3.05 ms. USB Audio 2.0 carries no delay field in the streaming
descriptors: the control interface holds one fixed 48 kHz internal clock
source, and the computer reads that frequency from the clock source entity
and may set it to the same value. The control interface advertises no
Latency Control; hosts use their own offsets for the device, as they do for
interfaces that omit it.

The capture path's delay, from the clean sample to the packet, is 3.03 ms:
the half-band send filter (31 samples at 96 kHz, 0.32 ms), the RX DMA ring
(4 × 16 frames, 1.33 ms), the capture FIFO aim (65 frames, 1.35 ms) and one
48 kHz TDM frame (0.02 ms). Playback to the 96 kHz outputs is 3.05 ms: hold 96
frames (2.00 ms), return ring 48 (1.00 ms), one 48 kHz frame for the TDM
slot alignment (0.02 ms) and 5 samples at 96 kHz of interpolation and
output register (0.05 ms). The 48 kHz output path is 3.02 ms.

The console's `usbaudio` counts the frames lost and made up, the times the
playback ran out and the chunks thrown away. It also shows what
the computer delivers, which is what the window has to take up: the
playback's packets by size, the fewest and the most frames that waited when
the bus took a chunk, the packets that came more than a frame and a half
after the one before them and the longest time between two. The class
writes a packet into the FIFO in the USB interrupt, where the packet is
counted and timed too.

**The network.** `usb_network` makes the cable a network of its own,
10.98.76.48/29, with the synth at 10.98.76.54: an lwIP interface with a fixed
address, whose frames the network function carries. The firmware's DHCP server
(`dhcp_server_core.hpp`, tested on the host) gives the computer 10.98.76.53,
and the four addresses below it to further stations when the computer bridges
the adapter. Its replies carry the address, the subnet mask and the lease
time. They name no router and no DNS server, so a computer learns a route to
these eight addresses and nothing else, and does not take the synth for a way
to the Internet. ESP-IDF's own DHCP server always names a DNS server (itself,
when it is given none), which is why the firmware does not use it. The server
keeps no clock: when all five addresses are bound, a new client takes the one
whose client has been silent the longest.

The range is one a computer is unlikely to meet elsewhere: in a count of the
LAN addresses of 1.8 million home storage devices
(<https://blog.benjojo.co.uk/post/picking-unused-rfc1918-ip-space>) none was
on 10.98.76.0/24. The prefix is as long as five clients allow, so that it
shadows as little as possible of any network that does use the range.

Both ends of the link have one of the chip's own universally administered
hardware addresses. Linux names a USB network adapter `usbN` when its address
is locally administered and `ethN` when it is not, and Android before
version 15 uses only the `ethN` names.

`http_server` is ESP-IDF's HTTP server on that interface. It serves the files
of the storage's `Web` folder ([storage_format.md](storage_format.md)):
`http://10.98.76.54/` is that folder's `index.html`, the control panel. Which
file an address means, and the type it is sent as, is `web_files_core.hpp`,
tested on the host: no address leaves the folder. A file is sent in pieces of
2 KiB as it is read, with `Cache-Control: no-cache`, so the page is the one on
the synth now. The connection closes behind each file: a browser otherwise
holds on to the six or so it fetched a page over, and the server has seven
sockets in all, which the MIDI port's connections need. The synth closes its
half (`shutdown()`), and the client closes the connection on that.
`httpd_sess_trigger_close()` is not used for it: ESP-IDF queues that close by
the session's place in the server's table, and a client that has closed first
leaves the place to its next connection, which the late close then resets.

When all seven sockets are taken, a new connection takes the place of the
one that has asked for nothing the longest (`lru_purge_enable`): a client
that never closed, or a panel in a tab that was forgotten, which connects
again by itself when there is room. `CONFIG_HTTPD_QUEUE_WORK_BLOCKING` makes
the server close that one at once and not by a queued close.

**The control panel** is three files, `app/storage/Web/index.html` (the
layout, one template a kind of control), `panel.css` (the look) and `panel.js`
(the CC map as tables, and the MIDI). It is `midi_schema.md` drawn as controls:
one page of a part's controls, which serves all sixteen channels, and a mixer
with a strip a channel and the two sends' effects. The part's page holds what
a preset's sound is made of, its gain among it; a strip holds only what
belongs to the performance, the scene: the sends, the pan and the volume
(`channel_strip.hpp`, kept with the channel and in no preset). No setting of
the preset's sound goes on a strip. A strip's meter shows that its channel
is played, not how loud it is: it stands at the velocity of the newest note
while a key is down, from the notes the synth passes on to its panels.
At the right hand of both pages stands the master limiter's meter, which
gains and volumes are set by: the panel asks for the synth's meters when
the port opens, and shows the gain reduction falling from the top of a slot
of 24 dB, with the deepest of the last second and a half held and printed.
A meter wears the colours every meter has, green, orange and red, and not
the panel's own. Every graphic is drawn by
the browser and nothing is loaded from outside the synth. The page speaks to
the synth through the MIDI port below and nothing else: it asks for the state
when the port opens and shows what comes back, and it sends the latest value
of each control that is moved, in at most fifty frames a second.

The **presets' manager** (the header's Presets button) is the banks as the
tables they are (`storage_format.md`, "Banks"): a section's 128 bank rows
beside the 128 rows of the bank that is chosen there, the empty rows too,
each by its MIDI number. It edits them as a spreadsheet's rows are edited,
and every edit is one of the library's edit frames (`midi_schema.md`,
"Editing"), the ones the console's `bank` command makes; the manager shows
what the synth then says the tables are, and says a refused edit in the
synth's words. A section's banks and a bank's rows are each a sheet of
their own: a sheet starts at its top and keeps where it was scrolled to
and the row the keys were last on. Every edit has a button in the toolbar,
and a legend lists the keys, with the Command key in Ctrl's place on an
Apple computer:

- **Save here** puts the channel's sound at the row under the name typed
  there, and a double click or F2 names a cell where it stands: a rename,
  a new bank at an empty bank row, a save at an empty row of a bank.
- **Cut**, **Copy** and **Paste** move or copy a preset to another row,
  of any bank, and move a bank to another bank row; **Insert** pastes
  before the row and pushes on what is there. A drag does the same within
  the table shown: it moves, copies with the copying key held (Ctrl;
  Option on an Apple computer) and inserts with Shift held.
- **Clear** empties a row and deletes its file, or a bank and its folder.
- **Load** puts the row's preset on the channel.

What would replace or delete something asks first. The header's **Save**
puts the channel's sound back on the preset it holds, after the same
question; a channel that holds none is sent to the manager for a row. The
Tests section is the lab's and is not shown.

A channel's program is a bank menu and a preset menu in the header, each
with a pair of arrows beside it, the two joined as one two-sided button, as
a synth has its bank and program buttons.
The menus are filled from the library's messages (`midi_schema.md`, "The
library"): the banks when the port opens and whenever the synth says they
were edited, and each bank's rows as soon as the bank is heard of. Whatever is chosen is sent as Bank Select and a
Program Change:

- A preset from the menu is that program.
- A bank, from the menu or by its arrows, is that bank's first preset. The
  bank arrows go round from the last bank to the first.
- The preset arrows step to the next and the previous preset, and past a
  bank's last or first preset to the first preset of the bank after or
  the last of the bank before, round the ends.

A bank is a folder of its section's (`storage_format.md`, "Banks"), printed
as its Bank Select's two halves and its name, `1/8 Factory/Pads`. Its rows
may be empty: the menu lists the rows that hold a preset and the arrows
pass over the others. A bank without presets is not offered: there is
nothing in it to choose. Nor are the banks of the Tests section, which is
the lab's. The menus show
the program the synth says the channel holds, which another surface may
have chosen, and "no bank" and "no program" for a channel whose preset came
another way.

**The MIDI port over a WebSocket.** `websocket_midi` offers the synth's MIDI
port at `ws://10.98.76.54/midi`, for a panel that a browser loads from the
synth itself: such a page cannot use Web MIDI, which browsers keep for secure
contexts, and `http://10.98.76.54/` is not one. A binary frame carries whole
MIDI 1.0 messages end to end, each with its status byte, which are the bytes
Web MIDI's `send()` takes and its `midimessage` event gives: a panel written
for the one runs on the other. A frame stands alone, so no running status and
no half message crosses from one to the next.

To the firmware each connection is a MIDI port like the others. It has a
parser of its own and publishes under a source of its own
(`MIDI_SOURCE_WEBSOCKET` and the three after it: four panels at once, a fifth
is refused before the handshake). `midi_out` hands every message that leaves
to the port, which queues a change for every connection but the one it came
through, so two panels follow each other and neither hears itself. A panel
asks for the whole state as any surface does, with the SysEx state request
(`midi_schema.md`), and the answer is queued for that panel's connection
alone.

What leaves for a connection gathers until the next tick and goes as one
frame, the network's own pace of a frame a millisecond: a state sync, 848
controllers, is a few frames, not a frame a controller, and a File Dump
packet leaves a tick after it is asked for. The port sets no slower pace
of its own. How often a swept knob or fader sends is its surface's to
limit, as a MIDI control surface does, and the panel's page sends the
latest value of each control at most fifty times a second (`panel.js`).

The frames are written on the server's task, which the port's sender task
asks through `httpd_queue_work()`. That queue holds six
(`CONFIG_LWIP_UDP_RECVMBOX_SIZE`), a request waits for room in it
(`CONFIG_HTTPD_QUEUE_WORK_BLOCKING`), and the server's task alone empties
it, one request a turn of its loop. ESP-IDF queues there itself, from the
server's own task, the close of every WebSocket connection that ends
(`httpd_req_cleanup`). Were the queue full at that moment the server would
wait for itself and answer nothing more, so the port keeps it from
filling:

- The port takes the WebSocket control frames itself
  (`handle_ws_control_frames`). It answers a panel's close frame and leaves
  the connection for the queued close to end, with the server kept off its
  socket until then (the connection is marked as held by a request begun
  for another task, `httpd_req_async_handler_begin`): one queued request
  for a connection that ends. Left to ESP-IDF, a connection that has said
  goodbye queues its close anew every turn of the loop in which its socket
  can be read, and four panels that close together fill the queue.
- The connection is not closed at the close frame itself, by failing the
  request. The queued close names the connection's place in the server's
  table: were the place freed at once, the next connection the server
  accepts would take it and be closed by the queued close, and a page that
  reloads would lose one of its files. ESP-IDF's queued close names the
  session from its commit `60cf4a744e` on, which no release up to 6.0.3
  and 6.1.1 has.
- A connection keeps its place among the port's four until the server
  closes it, so no more closes wait than there are places.
- The sender has one request with the server at a time.
- A connection whose frame cannot be sent is ended with `shutdown()`, on
  which the server closes it, and not with `httpd_sess_trigger_close()`,
  which queues from the server's task.

At the most that is four ending connections and the sender's request,
five of the six. When a held request is given back as its connection
closes, ESP-IDF sends the server one message more through the same queue
(`httpd_req_async_handler_complete`), which the count of six does not
know of: each close that is taken out puts one in, so four panels closing
together stay at five. Two more panels that connect and say goodbye
within those turns of the loop would overfill the queue, and a message
would be lost.
The connections and their gathering frames are `websocket_midi_core.hpp`,
tested on the host. A frame's bytes live in the PSRAM
(`ExternalAllocator` in `external_heap.hpp`): they are filled and sent end
to end, and an open panel then costs the internal RAM its socket alone.

A panel has no use for more than about fifty changes a second: the synth
applies edits at most 66 times a second, whatever the rate they arrive at
(`voice_alloc.cpp`). Measured on the board (`tools/lab/websocket_midi_pass.py`),
a second panel follows a lone change in 11 ms and a knob swept at fifty
changes a second within 18 ms at the median and 40 ms at the worst. At 200 a
second the synth does not keep up: nothing is lost, and the second panel
falls behind, by as much as two seconds after two.

lwIP's task runs at priority 4 and the HTTP server's at 3, both on core 0 and
below every task that carries a note or a sample: the network is served from
what the sound leaves over. Priority does not cover the caches, which the two
cores share: the instruction cache and the data cache are at their largest
(32 KiB and 64 KiB, `sdkconfig.defaults`), because at ESP-IDF's defaults of
half that the effects on core 1 take a quarter longer over a chunk while
core 0 handles packets, and the reverb's wet return arrives late.

lwIP's task rests until the next tick after each frame it sends
(`usb_network.cpp`). All of the network's work passes through that task, so
this is the network's pace: at most a frame a millisecond leaves, and the
rest of each tick goes to the tasks below it on core 0, the console and the
idle task among them. Without the rest, a computer that fetches the page as
fast as it can keeps core 0 from idling and the task watchdog restarts the
chip.

## Case light

`case_light` drives the base board's four RGBW pixels (SKC6812RGBW, a chain
on GPIO21 through a 5 V buffer) and reads the power socket's rail, divided
down onto GPIO2, as a voltage: 1.60 V on the pin at 5.0 V lies between a
digital input's thresholds. The pixels and the buffer run from that rail
alone, so a frame is sent only while the rail reads above 4.0 V; between
frames the line rests low, which feeds nothing into a dead buffer. It starts
right after the console, ahead of the FPGA and the engine.

What the chain shows is a mode's to say (`light_modes.hpp`). A mode hears
every MIDI message, which `case_light` takes from the event bus, and draws a
frame fifty times a second from what it has heard, the time gone by and the
colour the console holds. It is plain arithmetic with no knowledge of the
chip, so `make fw-test` runs it on the host. A further way of showing MIDI
is a further class there and an entry in its list of modes; the console's
`light <name>` chooses one, and every mode hears the stream whether it is
chosen or not, so one switched to in the middle of a chord knows which keys
are down.

- `hands`, the mode the light starts in: the notes below middle C light the
  chain's first pixel and every second one after it, the notes from middle C
  up the others. A note's pitch class is its hue: the colour wheel laid
  once round the octave, red at C, yellow at D, green at E, cyan at F sharp,
  blue at G sharp, magenta at A sharp and red again at the next C. The
  twelve colours are a table of die levels, computed on paper in three
  steps. The wheel is a screen's, so its levels are turned into light with
  sRGB's exponent of 2.2. The dice are not equally strong, and their
  balance is set by eye on the pixels: red 255, green 96 and blue 40
  together look white, so a mix is a mix in those proportions. And a die
  alone does not look as bright as another: by eye, green at 72 and blue at
  180 each look as bright as red at 255, so every colour is scaled, mix
  untouched, to red's brightness at full. C is red at 255, C sharp red at
  198 with green at 16, D red at 109 with green at 41, E green at 72 and
  G sharp blue at 180. A
  note's velocity is its brightness (squared, for the
  eye); it holds while its key is down and falls to 1/e in 0.3 s once it is
  up. Notes on one pixel add. The white die stays at the console's colour's
  level, which is dark to start with: white under a note's colour takes
  from its saturation.
- `steady`: every pixel the console's colour.

When the pixels first have power, at the start or once the power socket's
rail is in, every pixel's white die is lit once and falls to nothing in a
second (`light::Flash`), over whatever the mode draws: it shows that each
pixel works.

A frame that differs from the last is sent at once; an unchanged one is sent
again four times a second, when the rail is read, so a pixel that lost its
supply for a moment gets its colour back and a light at rest keeps its data
line quiet.

## The TDM bus

`tdm_link` (`tdm_link.cpp`) is the ESP32's end of the bus to the FPGA that
carries the output and the two effects sends ([design.md](design.md), "Audio
outputs"). The FPGA is the clock master and this chip is its slave. Each I2S
controller carries one data line, so the bus is two of them: I2S0 full
duplex (line 0 in on GPIO40, the return out on GPIO42) and I2S1 receive only
(line 1 on GPIO41), both slave to the same BCLK (GPIO38) and WS (GPIO39). A
frame is four 32-bit slots in Philips timing, which is `tdm_transceiver.sv`'s:
the MSB one bit clock after the word select, a slot a word, a frame a
48 kHz sample. The slave's internal clock is `bclk_div` times the bit clock
(6.144 MHz), 18 times it from PLL_240M; the default 160 MHz source is too slow
for the driver's check and the division shortens the lag of the return line.

One task reads a chunk of 16 frames (a DMA descriptor) from each line,
builds the return chunk and writes it back. The return's chunk goes straight
into one of the driver's four DMA buffers, each handed to the task by the
driver's interrupt as the bus leaves it, and not through
`i2s_channel_write()`: the task has to know which buffer of the ring it
fills ("The save sound" below), and the driver's write keeps that to itself.
Which words go into the return's
slots is plain arithmetic (`tdm_slots.hpp`), so `make fw-test` runs it on the
host. For now the return is the echo the first bring-up needs: the send the
console names (`tdm echo send1|send2|off`) goes back in the return's slots,
in the sends' own format. The delay line (`DelayLine`) holds up to a second
of stereo frames in the PSRAM and the console's `tdm delay <ms>` sets it (0
passes the frame straight through); `tdm echo probe` returns two fixed words
for reading the path's alignment. The console's `tdm` prints the frames read, the
failed reads and the last frame's words from both lines.

Each direction has a ring of four chunks, 1.3 ms of bus. A task kept from
its core for longer than that loses chunks: the driver drops what was
received and not read, and the return has nothing new to send. A chunk lost
on a line is lost to the effects (the sends never arrive) and to the USB
sound card; the DAC and the S/PDIF output carry the FPGA's own mix and lose
only the effects' return. The driver reports a receive ring's overflow in
its interrupt, the return's interrupt counts the times it had no room for
another buffer to fill, and `tdm` prints the three counts.

The task comes for a buffer of the return once it has read and worked a
chunk. Finding none waiting, it waits for the interrupt and
fills the buffer the bus has just left, three chunks before that buffer is
sent again. After a stall the receive rings hold chunks the task has not
read, and it works through them without waiting. How many buffers of the
return wait once it has is where the stall left it: the task takes one for
each chunk it reads, so the count stays, and it has been seen at none, one,
two and three for minutes each. A task that finds buffers waiting fills the
oldest: with three waiting that is the buffer the bus enters
next, and a fill that comes a little late sends it as it was, four chunks
old, with no other count of it. `tdm` prints how often the task found none,
one, two and three waiting since it was last asked.

The driver's interrupt hands over one chunk, the last that finished. While
the core's interrupts are off the DMA goes on round the ring, and the one
interrupt that follows stands for every chunk that finished meanwhile: all
but the last are never read, and no overflow is reported. The return's ring
goes round the same way, and sends again what it sent four chunks before.
So whatever keeps the interrupts off for longer than a chunk, 333 µs, is
heard: as a skip in a recording over the USB sound card, in the effects,
and in what a computer plays through the synth. `tdm` counts those chunks
for line 0 and for the return from the times of their interrupts
(`MissedChunks` in `tdm_slots.hpp`), and prints the longest time between two
interrupts of each since it was last asked.

Two console commands do that, measured on the board: `tasks` keeps the
interrupts off for about 1.9 ms while FreeRTOS reads every task's stack, and
loses four chunks each time; `mem` for about 0.9 ms while ESP-IDF walks the
heaps for their largest blocks, and loses one chunk on some of its runs.
Both are tools for the bench and are left as they are; a test that records
asks them before and after the take, not during it.

### The save sound

A write to the flash is the longest such time. No code that lives in the
flash runs while it is written, on either core, and no interrupt that lives
there: one file saved keeps the bus task still for about a tenth of a
second, in two stretches of some 40 ms. With the effects on the return, the
ring gone round by itself is a zip at 750 Hz, the ring's 64 frames again and
again.

A storage write is therefore given a sound of its own, made to be heard
(`save_sound_core.hpp`). Whatever writes the storage holds a
`save_sound::Hold` while it does (`save_sound.hpp`): a bank edit, a file
that comes by File Dump, the console's `save`, `rm`, `mkdir` and `rmdir`.
One deed is one hold, however many files it writes. While a hold lives:

1. While a computer has the USB sound card's capture stream open, the
   capture is faded to silence over 120 ms. Its frames pass through the bus
   task, so the write is a hole in its stream, which the computer fills
   with silence in pieces: the hole is made to fall in silence, and the
   capture stays silent for the whole of the tone. With nobody recording
   this stage has no length.
2. The return is cross-faded over 20 ms from what it carries (the effects'
   wet and what a computer plays) to a soft tone, 36 dB under the output's
   full scale.
3. The effects' feed is closed over 5 ms and the effects stand still: they
   are sent nothing and nothing is taken from them, so they take up where
   they stopped, and what the bus loses during the write never reaches a
   reverb's tail.
4. The hold's maker is let through once every buffer of the return's ring
   holds the tone at its level, and writes: 25 ms after it asked, or 145 ms
   while a computer records. It waits 200 ms at most: with the bus not
   moving there is no tone, and the write goes ahead without it.

When the last hold ends the same path is walked back: the feed opens, the
return is cross-faded to the effects, and the capture fades in. The lengths
are chosen by ear. A cross-fade shorter than 20 ms is heard as a glitch. The
capture loses its whole signal, and that fade is heard as meant only from
about 120 ms, near the length a broadcast radio takes to fade out when its
signal goes. A hold taken before the bus is up asks for nothing, so what the
synth writes while it starts has no sound.

One cycle of the tone is the ring's 64 frames, and each buffer holds its own
quarter of the cycle, by its place in the ring. The ring gone round by the
hardware alone is then the tone going on, and whatever the task writes when
it runs again is in step with what the ring holds, with no seam. The
buffer's place is read off the interrupts (`RingOrder` in `tdm_slots.hpp`):
the driver names a buffer by its address alone, and two interrupts a chunk
apart are for two buffers that follow each other.

The tone's cycle is a pulse of 6 frames summed over 8 frames twice, less its
mean: a bump of three parabolas on a flat floor, whole numbers made by
additions. It is above nought for 14 of its 64 frames, an asymmetric wave
with strong even harmonics, chosen by ear. The DAC and the S/PDIF output
carry the tone; a recording over the USB sound card has a silence there
instead, with a fade of 120 ms either side.

`make fw-test` runs the wave, the path and a ring of four buffers through a
write of every length on the host (`app/test/save_sound_test.cpp`).

## Sequencers / arpeggiators

A sequencer or arpeggiator is just another source of notes for the sound
engine, through the synth model's queue. Producers own their timing
(esp_timer); the engine link stays a dumb, fast executor. No special path.

## What the sound engine sends

- A batch of `SoundEngine::Write {address, raw, force}`: a register or a
  sink word of the CSP (0x000–0xBFF) and its raw value. The engine link
  drops a write of the value its image already holds, unless the write is
  forced: an envelope's stage and level are the CSP's to change, so the
  image is only as good as the last write.
- A partial's ten sink pointers (`SoundEngine::Pointers`), which go
  straight to the FPGA: it takes the whole entry atomically.
- A program (`csp::ProgramBuilder::Built`, the graph's through
  `csp::ProgramBuilder`) and the batch of writes that goes with it: the
  words the program starts from and the whole of the tree, at the addresses
  that program's graph laid out.
