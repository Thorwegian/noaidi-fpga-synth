#!/usr/bin/env python3
# Copyright © 2026 Thor H. Linløkken <thj@thj.no>
# License: CERN-OHL-S v2
"""The baseline recording: a fixed MIDI sequence played on a chosen preset and
recorded from the S/PDIF input, so that two builds of the synth can be compared
by ear and by numbers.

The sequence (2026-10-17), at 60 BPM:
  - a C major scale an octave above middle C, C5 … C6, eight quarter notes
    (one second each), the last note held a full bar (four seconds);
  - a bar of silence;
  - a C major triad an octave below, C4 E4 G4, held four beats and released;
  - the recording runs on while the envelope fades.

usage: baseline_recording.py <out.wav> [--bank N] [--program N[,N...]]
                             [--transpose SEMITONES] [--port CLIENT:PORT]
                             [--device hw:1,0] [--tail SECONDS]

The preset is chosen as a player's controller would choose it, by Bank Select
and a Program Change (app/storage/banks.toml: bank 136 is Factory/Pads, 0
Supersaw, 1 Galaxy; the lab's baselines are the Tests bank's programs,
baselines.py);
several programs, comma-separated, play
the sequence once each in one recording, a Program Change before each walk
(a listening test of the preset change itself); --transpose moves every note
of the sequence (a bass is played two octaves down, -24); the MIDI goes out through `aseqsend` to
the ALSA sequencer port the synth's USB MIDI interface has (held open by a
subscription for the run: the kernel opens a USB MIDI port's device only
while some client is subscribed to it, and drops a direct event to an
unsubscribed port without an error, so `aseqsend` alone plays nothing when
nothing else happens to be connected), the audio comes in through `arecord`
from the ALSA capture device the S/PDIF receiver has.
The file is 48 kHz, 16-bit, stereo; the summary printed at the end gives the
level of each note so that a recording can be checked without listening.
"""
import argparse
import subprocess
import sys
import threading
import time
import wave

import numpy as np

import capture_card
from baselines import PADS_BANK, bank_select
from synth_port import find_synth_port

BPM = 60.0
BEAT = 60.0 / BPM
SCALE = [72, 74, 76, 77, 79, 81, 83, 84]          # C5 … C6
TRIAD = [60, 64, 67]                              # C4 E4 G4
VELOCITY = 0x64


def main():
    parser = argparse.ArgumentParser(description="the baseline recording")
    parser.add_argument("out", help="the WAV file to write")
    parser.add_argument("--bank", type=int, default=PADS_BANK,
                        help="the bank the programs are of (Bank Select goes out before every Program Change): %d is Factory/Pads, 0 is General MIDI's" % PADS_BANK)
    parser.add_argument("--program", default="1",
                        help="MIDI program (Factory/Pads: 0 Supersaw, 1 Galaxy), or several comma-separated, the sequence once each; "
                             "negative sends no Program Change (the preset loaded already)")
    parser.add_argument("--transpose", type=int, default=0, help="semitones added to every note of the sequence")
    parser.add_argument("--port", default=None, help="the ALSA sequencer port of the synth (default: the Noaidi client)")
    parser.add_argument("--device", default="hw:1,0", help="the ALSA capture device of the S/PDIF input")
    parser.add_argument("--tail", type=float, default=8.0, help="seconds recorded after the triad's release")
    parser.add_argument("--no-keepalive", action="store_true",
                        help="send no Active Sensing between the notes (a DIN input of the firmware resets its parser "
                             "after half a second of silence and drops the next message; a keyboard keeps it alive)")
    args = parser.parse_args()
    if args.port is None:
        args.port = find_synth_port()
        if args.port is None:
            raise SystemExit("no %s client on the sequencer; pass --port" % "Noaidi")
        print("synth port: %s" % args.port)
    capture_card.prepare(args.device)

    def midi(*messages):
        for message in messages:
            subprocess.run(["aseqsend", "-p", args.port, message], check=True)

    # Subscribe Midi Through to the port for the run (nothing flows through
    # it): a kernel rawmidi port on the sequencer opens its device only while
    # it has a subscriber, and `aseqsend`'s direct events to an unsubscribed
    # port are dropped silently. A port already subscribed from elsewhere
    # makes this a no-op with a complaint, which is fine.
    subprocess.run(["aconnect", "14:0", args.port], capture_output=True)
    try:
        return walk_and_record(args, midi)
    finally:
        subprocess.run(["aconnect", "-d", "14:0", args.port], capture_output=True)


def walk_and_record(args, midi):

    # Active Sensing every quarter second, as a keyboard sends it, so that
    # the synth's MIDI parser never sees the line as silent between notes.
    stop = threading.Event()
    def keepalive():
        while not stop.is_set():
            subprocess.run(["aseqsend", "-p", args.port, "FE"])
            stop.wait(0.25)
    if not args.no_keepalive:
        threading.Thread(target=keepalive, daemon=True).start()
    # The first message after a silence can be lost (a DIN input's
    # silence reset flushes the UART; tools/lab/README.md), and the keepalive
    # thread's first FE races the first message below: send one FE now and
    # let it land before anything that matters.
    midi("FE")
    time.sleep(0.3)

    # One walk: 8 beats of scale, the last note held (3 more beats), a bar of
    # silence, 4 beats of triad, the tail; plus a beat of lead-in. Several
    # programs walk in turn, each after its Program Change and a settle.
    programs = [int(p) for p in args.program.split(",")]
    scale    = [note + args.transpose for note in SCALE]
    triad    = [note + args.transpose for note in TRIAD]
    walk     = BEAT * (1 + 8 + 3 + 4 + 4) + args.tail
    settle   = 2.0                                # a Program Change reloads the preset; let it settle
    length   = len(programs) * walk + (len(programs) - 1) * settle
    if programs[0] >= 0:
        midi(*bank_select(args.bank), "C0 %02X" % programs[0])
        time.sleep(settle)
    recorder = subprocess.Popen(["arecord", "-q", "-D", args.device, "-f", "S16_LE", "-r", "48000", "-c", "2",
                                 "-d", str(int(round(length)) + 1), args.out])
    t0 = time.monotonic()

    events = []                                   # (beat, [notes on], [notes off])
    for i, note in enumerate(scale[:-1]):
        events.append((i, [note], [scale[i - 1]] if i else []))
    events.append((7, [scale[-1]], [scale[-2]]))   # the last note, held a full bar
    events.append((11, [], [scale[-1]]))           # released at the end of its bar; a bar of silence follows
    events.append((15, triad, []))                 # the triad, four beats
    events.append((19, [], triad))                 # released; the envelope fades
    for n, program in enumerate(programs):
        base = t0 + n * (walk + settle)
        if n and program >= 0:
            # the change itself is in the take, in the tail before
            midi(*bank_select(args.bank), "C0 %02X" % program)
        for beat, on, off in events:
            delay = base + BEAT * (1 + beat) - time.monotonic()
            if delay > 0:
                time.sleep(delay)
            midi(*["80 %02X 00" % k for k in off], *["90 %02X %02X" % (k, VELOCITY) for k in on])
    recorder.wait()
    stop.set()

    w = wave.open(args.out)
    x = np.frombuffer(w.readframes(w.getnframes()), dtype=np.int16).reshape(-1, 2) / 32768.0
    level = lambda a: 20 * np.log10(np.sqrt(np.mean(a ** 2)) + 1e-12)
    second = lambda s: x[int(s * 48000):int((s + 0.8) * 48000), 0]
    print("baseline %s: program(s) %s, %.1f s" % (args.out, args.program, len(x) / 48000.0))
    print("  lead-in        %6.1f dBFS" % level(second(0.1)))
    for i, note in enumerate(scale):
        print("  note %3d       %6.1f dBFS" % (note, level(second(1 + BEAT * i + 0.1))))
    print("  held, 4th s    %6.1f dBFS" % level(second(1 + BEAT * 10 + 0.1)))
    print("  silence        %6.1f dBFS" % level(second(1 + BEAT * 13 + 0.1)))
    print("  triad          %6.1f dBFS" % level(second(1 + BEAT * 16 + 0.1)))
    print("  release + 2 s  %6.1f dBFS" % level(second(1 + BEAT * 19 + 2.0)))
    print("  release + 6 s  %6.1f dBFS" % level(second(1 + BEAT * 19 + 6.0)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
