# The USB audio interface

The synth is a composite USB device on its `USB` socket: a MIDI 1.0 port,
a CDC-NCM network adapter and a stereo sound card. This document is the
sound card: what a host sees, how audio reaches the outputs and the
capture stream, why it stays in step with the host without a feedback
endpoint, and what measurements say. The surrounding firmware is in
[firmware_architecture.md](firmware_architecture.md); the TDM slot map and
the gateware paths are in [design.md](design.md), "Audio outputs".

## What the host sees

- USB Audio 2.0 function, stereo, 16 bits, 48 kHz each way. One
  isochronous OUT endpoint and one isochronous IN endpoint; the maximum
  packet is 196 bytes (49 frames of four bytes), the nominal packet 192
  bytes (48 frames).
- One fixed 48 kHz clock source. The host can read its frequency, its
  range and its validity, and may set it to the value it already has.
- No Feature Unit: no USB volume or mute control. A host mixer scales in
  software, or runs at full scale in an exclusive path.
- No Latency Control, like most USB sound cards (the control header's
  `bmControls` is zero). The physical path lengths are documented and
  shown on the console, not advertised over USB.
- No feedback endpoint. The playback stream is adaptive, the capture
  stream asynchronous with its rate trimmed to the host's own; see below.

The descriptors are in `app/main/usb_device.cpp`; the class requests and
the stream handling in `app/main/usb_audio.cpp`.

## Scope and limits

- Full Speed USB (12 Mbit/s), 1 ms frames; the controller has no
  High-Speed PHY. 48 kHz, 16-bit stereo each way; no 24-bit format and no
  other sample rate.
- The five transmit FIFOs are spent on MIDI, the network's two IN
  endpoints, capture and control, so there is no room for a feedback
  endpoint. Playback is adaptive and capture trims to the host in
  firmware instead.
- No hardware volume or mute (no Feature Unit) and no Latency Control
  (no terminal advertises it).
- The linear interpolator leaves the 28 kHz image at 20 kHz playback;
  it is above 20 kHz and filtered by normal 48 kHz recording ADCs.
- Tested as a class-compliant device on macOS and Linux; Windows is not
  tested.

## The two paths

```mermaid
flowchart LR
    H[Host playback packets] --> P[96-frame hold + PlaybackPacer]
    P --> R[48-frame return ring]
    R --> T[FPGA TDM return slots 1/3]
    T --> I[Linear interpolation to 96 kHz]
    I --> O[Outputs: added after master limiter]
    S[Clean limited mix] --> B[Half-band send 96 to 48 kHz]
    B --> C[FPGA TDM line 1 slots 1/3]
    C --> D[ESP32 RX DMA, 4 x 16 frames]
    D --> F[Capture FIFO, aim 65 frames]
    F --> Q[CaptureSlide trim]
    Q --> U[Host capture packets]
```

The computer's playback and the synth's own mix never meet on the way
in. The effects return occupies the return line's slots 0 and 2; the
computer's playback uses slots 1 and 3 in the output's format (the
16-bit sample in the top 16 bits, zeros below). The capture pair is on
output line 1's slots 1 and 3: the limited mix without the computer's
playback. So a host can record the instrument without recording its own
playback, and computer playback is neither limited nor captured.

On the 48 kHz output the playback is added raw after the half-band
resampler. On the 96 kHz outputs it is linearly interpolated between two
neighbouring 48 kHz samples, registered, and added after the master
limiter, saturating to 24-bit full scale. The left playback word is held
one 48 kHz frame to meet the right, whose TDM slot arrives one bit clock
after the sample tick. The half-band resampler remains one instance, for
the effects sends and return; the playback interpolation costs one add
and a shift per 96 kHz sample (`rtl/top.sv`).

## Staying in step without a feedback endpoint

The computer's frame clock is the reference. Playback follows it by
steering a fill level, and capture is trimmed to it in firmware.

- **Playback hold and slides.** Playback waits in a FIFO held at 96
  frames. The controller measures a smoothed fill over 128 chunks (43
  ms). When the fill is more than two frames from the mark, a slide
  reads between neighbouring frames over 256 frames (5.3 ms), making up
  or losing one frame; there is no step in the sound. One slide after
  another mends 187 frames a second, enough for a host at the 500 ppm
  limit of USB. At the start the bus waits for the mark and discards
  what is over. The pacer and slide are `PlaybackPacer` and `Slide` in
  `app/main/usb_audio_core.hpp`.
- **Capture trim.** The capture source is the synth's clock, some parts
  in a million away from the host's. `CaptureSlide` trims its phase
  continuously, steered by the TinyUSB flow-control packet size: a
  47-frame packet when the FIFO is low and a 49-frame packet when high,
  2 ppm per packet, clamped to 1000 ppm. Packets stay nominal 48
  frames and the recorded stream stays on the computer's rate.
- **Capture FIFO.** It holds sixteen packets (784 frames) for host
  stalls and aims at 65 frames, one packet plus one 16-frame TDM chunk.
  Before the computer's first packet it is held at the aim by discarding
  the oldest frames. A full FIFO discards its oldest frames when a chunk
  arrives. The console `usbaudio` counts the packets by size, frames
  pushed out and the trim in ppm.

Measured over 60.9 s of a continuous loopback click track, the residual
wander after the trim was -3 to +3 samples with a net -1 sample. The old
fixed-rate capture drifted 12.4 ppm on the same path.

## What the paths measure

Counted in 48 kHz frames (20.833 us each); 96 kHz samples are half a
frame. The constants are in `app/main/usb_audio_core.hpp`.

Capture from the clean limited mix to the host's IN packet:

- half-band send filter, 31 samples at 96 kHz: 15.5 frames, 0.323 ms
- ESP32 RX DMA ring, 4 x 16 frames: 64 frames, 1.333 ms
- capture FIFO aim, one packet plus one chunk: 65 frames, 1.354 ms
- one 48 kHz TDM frame: 1 frame, 0.021 ms
- total: **145.5 frames = 3.03 ms** (reported 3033 us)

Playback from the host's OUT packet to the 96 kHz digital outputs:

- playback hold: 96 frames, 2.000 ms
- return ring: 48 frames, 1.000 ms
- TDM slot alignment, left held one frame: 1 frame, 0.021 ms
- linear interpolation and output register, 5 samples at 96 kHz: 2.5
  frames, 0.052 ms
- total: **146.5 frames = 3.05 ms** (reported 3052 us, 147 frames)

The 48 kHz output path is 145 frames = 3.02 ms. The analog DAC's own
filter delay is outside these figures.

Checks of the figures:

- **Old loopback:** while playback was still captured, a lab loopback
  measured 305.9 samples (6.37 ms), against the reported 160 frames of
  playback plus 146 frames of capture, 306 frames; the counting agrees
  with measurement within 0.1 frame. Capture excludes playback now, so
  the new playback figure is calculated from the RTL and checked
  indirectly by the tests below.
- **Bit-exact separation:** on the lab board, a 3 s 48 kHz file (1 kHz
  left, 500 Hz right, -12 dBFS) played to Model 1 while S/PDIF and the
  USB capture recorded: S/PDIF matched the input sample for sample on
  both channels, and USB capture was exactly zero.
- **MIDI to capture:** USB MIDI to the first captured sample measured
  3.55 ms with a Snare preset on the lab board (`usbmon`), leaving
  0.52 ms for USB MIDI receipt, parsing, voice start and the limiter
  after the 3.03 ms capture path.
- **CoreAudio and Logic Pro:** with no Latency Control advertised,
  macOS reads its minimum offsets (input `inLat 74` frames, `inSafe 74`;
  output `outLat 50`, `outSafe 50`). At a 128-sample buffer, Logic Pro
  shows 4.8 ms output and 10.5 ms round trip. A recorded Snare take lands
  36 samples (0.75 ms) after the Scarlett 18i20 channel of a dual-channel
  take on the same grid; a 48 kHz analog pulse lands 41 to 43 samples
  (about 0.88 ms) early against the grid. Logic Pro runs at a 32-sample
  buffer without dropouts.

## The 96 kHz playback image

Linear interpolation from 48 to 96 kHz leaves the 48 kHz sampling
images. For a tone at f the nearest sits at 48 kHz - f, so the image is
always at or above 24 kHz; for 20 kHz it is 28 kHz. The interpolator's
response falls as cos^2(pi f / 96 kHz): 0.629 at 20 kHz and 0.370 at
28 kHz, a predicted image 4.6 dB below the fundamental.

Measured through the analog output: a 20 kHz sine at 48 kHz played over
USB, recorded from the DAC output into Focusrite inputs 7/8 at 192 kHz
(2 s inside the tone, both channels agree):

- 20 kHz fundamental: -12.4 dBFS at the capture
- 28 kHz image: -16.8 dBFS, 4.4 dB below the fundamental
- 68 kHz: -78.1 dBFS; 76 kHz: -81.5 dBFS, suppressed by the PCM5102A
- signal RMS -11.2 dBFS, peak 0.55

![Spectrum of the analog output while a 20 kHz sine plays over USB, captured at 192 kHz](images/usb-audio-20k-image.png)

The 28 kHz component is below the 48 kHz Nyquist of the 96 kHz DAC and
passes it; the 68 and 76 kHz images are above it and the DAC's
reconstruction filter removes them. A second half-band FIR would remove
the 28 kHz image but does not fit the device's place-and-route budget;
a one-pole reconstruction cannot separate 20 kHz from 28 kHz (at most
2.9 dB of relative change, at the cost of the fundamental), and a
31-tap half-band improves it only to about -17 dB. The 63-tap half-band
is the filter that would. The image is ultrasonic and does not appear in
48 kHz recordings; see the next section.

## The image into a 48 kHz ADC

A 48 kHz ADC has a 24 kHz Nyquist, so the 28 kHz image folds to 20 kHz
unless its anti-alias filter removes it. The lab capture card
(ICUSBAUDIO7D) analog Line input took the same tone at 44.1 kHz, where
the 28 kHz image would land at 16.1 kHz and the 76 kHz image at
12.2 kHz, separate from the 20 kHz fundamental. The safe take ran with
the tone 24 dB lower and the card's Line capture volume at 10% (peak
1492 of 32767 counts, no clipping):

- 20 kHz fundamental: -35.5 dBFS
- 16.1 kHz: below -111 dBFS (quiet floor about -120 dBFS)
- no alias peak at 12.2 or 16.1 kHz

At 48 kHz sampling the image folds onto 20 kHz and cannot be separated;
the 20 kHz level was steady at -32.1 dBFS. The capture card's ADC
anti-alias filter rejects the 28 kHz image well enough that this input
does not alias it; its weak point is overload, not the filter. A
96/192 kHz recording faithfully shows the 28 kHz image as a real analog
component.

![Lab capture card Line input at 44.1 kHz while a 20 kHz sine plays, with the frequencies where the 28 and 76 kHz images would alias](images/usb-audio-lab-alias.png)

## To a DAW

On macOS and Linux it is a class-compliant 48 kHz stereo card with no
driver, no feedback endpoint and clean separation between what is
recorded and what is played. The synth records at 3.03 ms and plays the
computer's audio after the limiter at 3.05 ms; Logic Pro runs it at a
32-sample buffer without dropouts.
