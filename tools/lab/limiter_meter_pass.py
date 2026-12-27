#!/usr/bin/env python3
# Copyright © 2026 Thor H. Linløkken <thj@thj.no>
# License: CERN-OHL-S v2
"""limiter_meter_pass.py -- the master limiter's meter as the synth sends it
to a surface that asks (docs/midi_schema.md, "Meters").

    limiter_meter_pass.py [--host 10.98.76.54] [--sound]

Requires the synth's socket marked USB cabled to this computer, and two
free places of the WebSocket MIDI port. Writes nothing. Without --sound it
plays no note:

- A surface that asks is told where the limiter stands, at once, and no
  other surface is.
- One that has stopped asking, and one that takes the place of a panel that
  left while asking, are told nothing.

With --sound it plays on channel 1, some seven seconds in all, and checks
what only sound can show:

- One note for a second: the gain is sent while it moves, sixty frames a
  second and no more, to the surface that asked and to no other, and it
  comes back to unity when the note has ended. How long the first frame
  takes from the key, and the longest wait between two frames, are printed.
- The same short note ten times: the deepest reduction each one shows is
  printed, with how far the ten are apart.

Exit code 0 when the whole pass holds.
"""
import argparse
import sys
import time

import file_dump
import math

from library import SIGNATURE, frame

METERS, LIMITER = 0x60, 0x61
UNITY = 0x40000
READINGS_A_SECOND = 60

fails = 0


def check(what, ok, detail=""):
    global fails
    fails += not ok
    print("%s %s%s" % ("OK  " if ok else "FAIL", what, "   " + detail if detail else ""))


def decibels(gain):
    """A gain's reduction in dB; no gain at all as the least there is."""
    return 20 * math.log10(UNITY / max(gain, 1))


def readings(port, seconds):
    """The limiter frames that arrive in `seconds`, as (when, gain)."""
    found = []
    deadline = time.perf_counter() + seconds
    while (left := deadline - time.perf_counter()) > 0:
        payload = port.receive(left)
        if payload is None:
            break
        if payload[:3] == SIGNATURE and payload[3] == LIMITER and len(payload) == 7:
            found.append((time.perf_counter(), payload[4] << 14 | payload[5] << 7 | payload[6]))
    return found


def silent(host):
    asking, other = file_dump.WebSocketMidi(host), file_dump.WebSocketMidi(host)
    check("a surface that has not asked is told nothing", not readings(asking, 0.5))
    sent = time.perf_counter()
    asking.send(frame(METERS, 1))
    told = readings(asking, 0.5)
    check("one that asks is told where the limiter stands", len(told) >= 1,
          "%s, the first after %.0f ms" % (["0x%05x" % gain for _, gain in told[:4]], (told[0][0] - sent) * 1e3)
          if told else "")
    check("and the other surface is not", not readings(other, 0.3))
    asking.send(frame(METERS))   # too short: neither on nor off
    asking.send(frame(METERS, 0))
    check("one that has stopped asking is told nothing", not readings(asking, 0.5))
    asking.send(frame(METERS, 1))
    readings(asking, 0.3)
    asking.close()               # a panel that leaves while it is asking
    time.sleep(0.5)
    heir = file_dump.WebSocketMidi(host)
    check("nor is the one that takes the place of a panel that left asking",
          not readings(heir, 0.5))
    heir.close()
    other.close()


def played(port, seconds, rest):
    """One note of `seconds` and the `rest` after it: when the key went
    down, and the frames that came."""
    down = time.perf_counter()
    port.send(bytes([0x90, 60, 100]))
    told = readings(port, seconds)
    port.send(bytes([0x80, 60, 0]))
    return down, told + readings(port, rest)


def sounding(host):
    asking, other = file_dump.WebSocketMidi(host), file_dump.WebSocketMidi(host)
    asking.send(frame(METERS, 1))
    readings(asking, 0.3)
    down, told = played(asking, 1.0, 3.0)
    unasked = readings(other, 0.2)
    deepest = max((decibels(gain) for _, gain in told), default=0.0)
    check("a note moves the limiter, and the surface that asked is told",
          deepest > 0, "%d frames, the deepest %.2f dB" % (len(told), deepest))
    if told:
        print("     from the key to the first frame: %.0f ms" % ((told[0][0] - down) * 1e3))
    busiest = max((sum(1 for when, _ in told if start <= when < start + 1.0)
                   for start, _ in told), default=0)
    check("at no more than sixty frames in any second",
          busiest <= READINGS_A_SECOND + 6, "%d" % busiest)   # a tenth for frames that arrive bunched
    # While the note is held and while it dies away the gain moves at every
    # reading, so the frames show the readings' own pace.
    gaps = sorted(second[0] - first[0] for first, second in zip(told, told[1:]))
    if gaps:
        median = gaps[len(gaps) // 2] * 1e3
        check("a frame every sixtieth of a second while the gain moves",
              14.0 <= median <= 19.5,
              "median %.1f ms between two, shortest %.1f ms, longest %.1f ms; %d of %d over 25 ms"
              % (median, gaps[0] * 1e3, gaps[-1] * 1e3, sum(gap > 0.025 for gap in gaps), len(gaps)))
    check("no frame says what the one before it said",
          all(first[1] != second[1] for first, second in zip(told, told[1:])))
    check("it is back at unity when the note has ended",
          bool(told) and told[-1][1] == UNITY,
          "%.1f s after the key went down" % (told[-1][0] - down) if told else "")
    check("the surface that did not ask was told nothing", not unasked)

    peaks, waits = [], []
    for _ in range(10):
        down, told = played(asking, 0.08, 0.6)
        moved = [(when, gain) for when, gain in told if gain < UNITY]
        if moved:
            peaks.append(max(decibels(gain) for _, gain in moved))
            waits.append((moved[0][0] - down) * 1e3)
    check("each of ten short notes shows on the meter", len(peaks) == 10, "%d" % len(peaks))
    if peaks:
        print("     their deepest reductions: %s dB" % " ".join("%.2f" % peak for peak in peaks))
        print("     %.2f dB between the deepest and the shallowest of them" % (max(peaks) - min(peaks)))
        print("     from the key to the first frame: %s ms" % " ".join("%.0f" % wait for wait in waits))
    asking.send(frame(METERS, 0))
    asking.close()
    other.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--host", default="10.98.76.54")
    parser.add_argument("--sound", action="store_true",
                        help="play notes, some seven seconds in all, and check the meter moves")
    args = parser.parse_args()
    silent(args.host)
    if args.sound:
        sounding(args.host)
    print("\n=== %d failed ===" % fails)
    sys.exit(1 if fails else 0)


if __name__ == "__main__":
    main()
