# Console

Copyright © 2026 Thor H. Linløkken <thj@thj.no>
License: CERN-OHL-S v2

![The firmware console's help screen: file, preset, bank and system commands, then the CSP lab commands](images/firmware-console.png)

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
bar grows leftwards by one column per 0.375 dB of gain reduction, over the
text if the limiter is working that hard. It is drawn twenty times a
second, each time with the deepest of three readings of the limiter's gain
(`DIAG_LIMITER`, [memory_map.md](memory_map.md)): the readings are the
sixty a second that a surface's meter is sent
([midi_schema.md](midi_schema.md), "Meters").

- **Files:** `cd [folder]`, `pwd`, `ls [folder]`, `mkdir`, `rmdir`,
  `rm <file>`.
- **Presets:** `load <file>`, `save <file>` (anywhere: this is a
  developer's shell; a save under `Presets`, outside `Presets/User`,
  starts with the copyright notice), `init` (the init preset), `preset`
  (print the active preset as a file).
- **Banks:** `bank` lists the banks and `bank <bank>` a bank's presets. A
  bank is written as its section and its row, the two halves of its Bank
  Select, and a preset's row as the bank and the program: `1/8` is
  `Factory/Pads`, and `1/8/3` its program 3. The edits are those of
  [storage_format.md](storage_format.md), "Editing the banks":
  - `bank new <bank> <name>`: an empty bank at the row.
  - `bank save <row> <name>`: the part's sound to the row, under the name.
    What was at the row is replaced.
  - `bank clear <bank>|<row>`: the row is emptied. The preset's file, or
    the bank's folder with its presets, is deleted.
  - `bank rename <bank>|<row> <name>`.
  - `bank move <from> <to> [insert]`: a preset or a bank to another row.
  - `bank copy <from> <to> [insert]`: a preset to another row.
  - `bank scan`: takes in what was changed in the file system by hand.

  A move or a copy replaces what is at `<to>`; with `insert` it pushes it
  on instead.
- **System:** `info` (firmware, gateware, chip, MAC, reset reason), `mem`
  (the RAM: the whole heap, then the chip's own RAM and the PSRAM apart,
  each with what is free, the least that has been free since boot and the
  largest block left in one piece), `mem start` (what each step of the
  start took of the two, see
  [firmware_architecture.md](firmware_architecture.md) "The two kinds of
  RAM"), `tasks` (FreeRTOS tasks: state, priority, the stack that was never
  used and the stack's size, CPU),
  `uptime`, `df` (storage space), `log <tag|*> <level>`, `reboot`,
  `ble`, `sync` (send the preset and the channel's strip as CCs to the surfaces, as a Program
  Change does, and the effects scene as SysEx), `help`. `mem` and `tasks`
  are for the bench, not for playing: each keeps a core's interrupts off
  for longer than a chunk of the TDM bus, and the effects and the USB sound
  card skip there
  ([firmware_architecture.md](firmware_architecture.md) "The TDM bus").
- **The case light:** `light` prints its mode, its colour and the power
  socket's voltage; `light <red> <green> <blue> <white>` sets the colour,
  0 to 255 each; `light hands` and `light steady` choose what it shows.
  In `hands`, the mode it starts in, the notes below middle C light the
  first pixel and the notes from it up the second (and so on down the
  chain, alternating): a note's pitch class is its hue, the colour wheel
  laid once round the octave from red at C, its velocity its brightness,
  and it fades when the key is let go; the
  colour's white level stays on underneath. `steady` shows the colour and
  nothing else. The colour starts dark. The pixels run from the power
  socket alone, so the light is on only while a charger is in it; when
  they first have power, every pixel flashes white once.
- **The TDM bus:** `tdm` prints the frames read from the FPGA, the failed
  reads, the chunks either line lost because the task did not read them in
  time and the times the return had nothing new to send, how many of the
  return's buffers waited to be filled each time the task came for one
  (with three waiting, the one it fills is the next the bus sends), the
  chunks of line 0 and of the return that no interrupt came for and the
  longest time
  between two interrupts of each since `tdm` was last asked, the last
  frame's words on both lines, what the return carries and its delay;
  `tdm echo effects|send1|send2|off|probe` names what the return
  line carries back (`effects` is the normal path, the sends through the
  scene's effects; `probe`: two fixed words to read the path's alignment)
  and `tdm delay <ms>` (0 to 1000) how much later the echo modes go.
- **The USB sound card:** `usbaudio` prints which of the two streams the
  computer has open, the frames each has carried, how many frames of
  playback wait, and the playback's underruns and drops: the times it ran
  out and fell silent, and the times it threw a chunk away because the FIFO
  was nearly full. It prints how many frames the playback holds between
  the computer's clock and the bus, and how many it has lost and made up,
  one at a time, to stay in step with the computer.
  `usbaudio buffer <frames>` sets how many it holds (a multiple of 16 from
  80 to 544; 256 as the synth comes), prints the output latency that
  gives, tells the panels and stores the setting in `system.toml`. For
  each stream it prints the packets by their size (empty, 47, 48 or 49
  frames, another size) and the fewest and the most frames its FIFO held
  since `usbaudio` was last asked; for the capture also the frames its FIFO
  lost because it was full, and for the playback the packets that came more
  than a frame and a half after the one before them and the longest time
  between two, both since it was last asked.
- **The tempo clock:** `tempo` shows the tempo in use, which source drives
  it (the internal BPM, or MIDI clock from any input, falling back to the
  internal BPM after 1.5 s of silence) and running or stopped;
  `tempo <bpm>` (20 to 300) sets the internal tempo, `tempo internal` or
  `tempo external` picks the source.
- **The effects:** `effects` shows each send's effect and parameters, and
  how long the effects take over a chunk of samples (the mean and the worst,
  against the 333 us a chunk lasts): since boot, and since the command was
  last given, which is how a load's cost is read (ask, apply the load, ask);
  `effects <1|2> <off|delay|reverb|chorus>` selects the send's effect (its
  defaults load with it; there is one Reverb, and a send that selects it
  takes it from the send that has it); `effects <1|2> <param 0..7> <value 0..127>` sets
  a parameter (Delay: 0 time left, 1 time right, 2 feedback, 3 low-pass,
  4 high-pass; Reverb: 0 decay, 1 low-pass, 2 high-pass; Chorus: 0 rate).
- **Paths:** absolute from the storage root (`/Presets/User`) or
  relative to the working folder in the prompt, with `.` and `..`,
  taken literally (extensions included). Quote names with spaces, or let
  Tab complete them.
- **Keys:** ↑/↓ recall earlier commands; ←/→, Home/End, Ctrl-A/E/U/W
  edit; Ctrl-C clears the line. **Return on an empty line** redraws the
  screen: after attaching, or after resizing the window.
- **Scrollback:** the console keeps the last 80 KB of printed lines (about
  a thousand lines of 76 characters).
  **PgUp/PgDn** page through them; the status bar shows how far back
  you are, and PgDn past the newest line returns to live output.
- **Exiting:** `Ctrl-A K` leaves `screen`.
- **Log:** everything the console receives is written to
  `app/build/console.log`, overwritten on every run (`less -R` shows it
  with its escape sequences). For a crash, `make fw-monitor` is better:
  it decodes the panic backtrace into source lines.
