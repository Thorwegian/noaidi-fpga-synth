#!/usr/bin/env python3
# Copyright © 2026 Thor H. Linløkken <thj@thj.no>
# License: CERN-OHL-S v2
"""A take of the effects sends, each put on the outputs in the mix's place,
recorded from the S/PDIF input and judged by level.

usage: sends_take.py <out.wav> [--program N] [--port CLIENT:PORT] [--device hw:1,0]

Two parts hold a note each for the whole take: channel 1 panned hard left,
channel 2 hard right, so the left side of anything recorded is the first
part's and the right side the second's. The first part sends to send 1 alone
(CC 91) and the second to send 2 alone (CC 93). The console's
`csp monitor mix|send1|send2` then puts each sum on the outputs in turn, and
every step is one second of the held notes read as a level a side:

    the mix                 the first part left, the second right: the reference
    send 1                  the first part left, 24.08 dB under it; silence right
    send 2                  silence left; the second part right, 24.08 dB under
    send 1, CC 91 at 114    6.21 dB under send 1 (the CC's law, send_of)
    send 1, CC 91 at 0      silence on both sides: the send is off
    the mix, CC 91 at 0     the reference again: a send's amount is not the mix's

The last step is the control that must not move, and the fourth the known
value that must be right. The 24.08 dB are the monitor's: a send's sample
has its full scale at the sum's 8.0 where the mix's is at 0.5, sixteen
times. A send goes round the master limiter and the mix through it, so the
levels compare only while the mix is under the limiter's threshold (−6 dBFS):
the take says so if it is not. The capture keeps 16 bits, so a send 24 dB
down is read with about nine: a level, not a judgement of the sound.

The patch is the program's with what would move a level taken out: two plain
oscillators with the balance hard on the first, the filter open and flat, the
sustain at the top, both LFOs and the wheel at nothing. MIDI goes out through
`aseqsend`, held open by a subscription for the run (tools/lab/README.md);
the console is the CH343's port, which nothing else may hold. The file is
48 kHz, 16-bit, stereo; the exit status is non-zero when a level is wrong.
"""
import argparse
import subprocess
import sys
import threading
import time
import wave

import numpy as np
import serial

import capture_card
import midi_wire
from baselines import PADS_BANK, bank_select
from console_port import find_console
from synth_port import find_synth_port

NOTES     = (48, 54)      # C3 on channel 1, F#3 on channel 2
PAN       = (0, 127)      # hard left, hard right
SEND_CC   = (91, 93)      # each part's own send
# two plain oscillators, the balance on the first, the filter open and flat,
# the sustain at the top, the wheel and both LFOs' depths at nothing
PATCH     = [(26, 0), (24, 0), (74, 127), (71, 0), (79, 127), (1, 0),
             (77, 0), (115, 0), (110, 0), (116, 0)]
HALF      = 114           # CC 91's value for 13 steps under the top
HALF_DB   = -60.206 * (127 - HALF) / 126
MONITOR_DB = -20 * np.log10(16.0)   # a send's full scale over the mix's, 8.0 to 0.5
STEP      = 2.4           # seconds a step is held
SETTLE    = 0.9           # of them left alone before the level is read
READ      = 1.0           # and the seconds read
SILENT_DB = -85.0         # a side under this is silent
MATCH_DB  = 0.5           # two levels within this are the same
LIMIT_DB  = -7.0          # the mix's peak must stay under the limiter's threshold


def main():
    parser = argparse.ArgumentParser(description="the effects sends' take")
    parser.add_argument("out", help="the WAV file to write")
    parser.add_argument("--program", type=int, default=0,
                        help="MIDI program in the Factory/Pads bank, for both parts")
    parser.add_argument("--port", default=None,
                        help="the ALSA sequencer port of the synth (default: the Noaidi client)")
    parser.add_argument("--device", default="hw:1,0",
                        help="the ALSA capture device of the S/PDIF input")
    args = parser.parse_args()
    if args.port is None:
        args.port = find_synth_port()
        if args.port is None:
            raise SystemExit("no Noaidi client on the sequencer; pass --port")
        print("synth port: %s" % args.port)
    capture_card.prepare(args.device)
    console = serial.Serial(find_console(), 115200, timeout=0.1)

    def midi(*messages):
        for message in messages:
            subprocess.run(["aseqsend", "-p", args.port, message], check=True)

    def monitor(what):
        console.reset_input_buffer()
        console.write(("csp monitor %s\r" % what).encode())
        answer = b""
        until  = time.monotonic() + 0.4
        while time.monotonic() < until:
            answer += console.read(256)
        if ("monitor %s" % what).encode() not in answer.replace(b"csp monitor", b""):
            raise SystemExit("the console did not answer `csp monitor %s`: %r" % (what, answer[-80:]))

    stop = threading.Event()

    def keepalive():
        while not stop.is_set():
            subprocess.run(["aseqsend", "-p", args.port, "FE"])
            stop.wait(0.25)

    before = midi_wire.tx_bytes()
    with midi_wire.subscribed(args.port):
        threading.Thread(target=keepalive, daemon=True).start()
        try:
            steps = take(args, midi, monitor)
        finally:
            # the notes off, and the program again: only a reload puts the
            # controllers back
            for channel in range(len(NOTES)):
                midi("B%X 7B 00" % channel, *program_change(channel, args.program))
            monitor("mix")
            stop.set()
    midi_wire.require_moved(before, args.port)
    return judge(args.out, steps)


def program_change(channel, program):
    """Bank 1 and the program, on a channel, as aseqsend's hex."""
    return ["B%X %s" % (channel, message[3:]) for message in bank_select(PADS_BANK)] + ["C%X %02X" % (channel, program)]


def take(args, midi, monitor):
    midi("FE")
    time.sleep(0.3)
    for channel in range(len(NOTES)):
        midi(*program_change(channel, args.program))
    time.sleep(1.0)
    for channel in range(len(NOTES)):
        midi(*("B%X %02X %02X" % (channel, cc, value) for cc, value in PATCH),
             "B%X 0A %02X" % (channel, PAN[channel]),
             *("B%X %02X %02X" % (channel, cc, 127 if cc == SEND_CC[channel] else 0) for cc in SEND_CC))
    monitor("mix")
    time.sleep(0.5)

    recorder = subprocess.Popen(["arecord", "-q", "-D", args.device, "-f", "S16_LE",
                                 "-r", "48000", "-c", "2", args.out])
    started = time.monotonic()
    time.sleep(1.5)                        # the capture's own start
    for channel, note in enumerate(NOTES):
        midi("9%X %02X 64" % (channel, note))
    time.sleep(1.0)

    # each step: what it is called, the monitor, CC 91 on the first part, and
    # the seconds into the recording at which it was in place
    steps = []
    for name, what, send in (("the mix", "mix", 127), ("send 1", "send1", 127), ("send 2", "send2", 127),
                             ("send 1 at CC %d" % HALF, "send1", HALF), ("send 1 at CC 0", "send1", 0),
                             ("the mix at CC 0", "mix", 0)):
        midi("B0 %02X %02X" % (SEND_CC[0], send))
        monitor(what)
        steps.append((name, time.monotonic() - started))
        time.sleep(STEP)
    for channel, note in enumerate(NOTES):
        midi("8%X %02X 40" % (channel, note))
    time.sleep(1.5)
    recorder.terminate()
    recorder.wait()
    return steps


def decibels(samples):
    return 20 * np.log10(np.sqrt(np.mean(samples ** 2)) + 1e-12)


def judge(path, steps):
    with wave.open(path) as recording:
        audio = np.frombuffer(recording.readframes(recording.getnframes()), dtype=np.int16).reshape(-1, 2) / 32768.0
    levels = {}
    for name, at in steps:
        window = audio[int((at + SETTLE) * 48000):int((at + SETTLE + READ) * 48000)]
        levels[name] = (decibels(window[:, 0]), decibels(window[:, 1]), 20 * np.log10(np.abs(window).max() + 1e-12))
        print("  %-18s left %7.2f dBFS  right %7.2f dBFS" % ((name,) + levels[name][:2]))

    faults = []

    def same(what, level, reference):
        if abs(level - reference) > MATCH_DB:
            faults.append("%s: %.2f dBFS where %.2f was expected" % (what, level, reference))

    def silent(what, level):
        if level > SILENT_DB:
            faults.append("%s: %.2f dBFS where silence was expected" % (what, level))

    left, right, peak = levels["the mix"]
    if left < -60 or right < -60:
        faults.append("the mix: a part is not sounding (%.1f, %.1f dBFS)" % (left, right))
    if peak > LIMIT_DB:
        faults.append("the mix peaks at %.1f dBFS: over the limiter's threshold, the levels do not compare" % peak)
    same("send 1 left, the first part", levels["send 1"][0], left + MONITOR_DB)
    silent("send 1 right, the second part", levels["send 1"][1])
    silent("send 2 left, the first part", levels["send 2"][0])
    same("send 2 right, the second part", levels["send 2"][1], right + MONITOR_DB)
    same("send 1 at CC %d, left" % HALF, levels["send 1 at CC %d" % HALF][0], left + MONITOR_DB + HALF_DB)
    silent("send 1 at CC 0, left", levels["send 1 at CC 0"][0])
    silent("send 1 at CC 0, right", levels["send 1 at CC 0"][1])
    same("the mix at CC 0, left (the control)", levels["the mix at CC 0"][0], left)
    same("the mix at CC 0, right (the control)", levels["the mix at CC 0"][1], right)

    for fault in faults:
        print("FAIL %s" % fault)
    print("sends take %s: %s" % (path, "%d fault(s)" % len(faults) if faults else "every level as expected"))
    return 1 if faults else 0


if __name__ == "__main__":
    sys.exit(main())
