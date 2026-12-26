#!/usr/bin/env python3
# Copyright © 2026 Thor H. Linløkken <thj@thj.no>
# License: CERN-OHL-S v2
"""ram_profile.py -- the synth's RAM, read from its console.

    ram_profile.py [--reset] [--watch SECONDS] [--panels N] [--no-use]
                   [--out FILE.json]

Four readings, each from the console's `mem` and `tasks` (docs/console.md):

  the start        what each step of the start took (`mem start`)
  after the start  the free RAM once a second for --watch seconds, with a
                   line wherever the chip's own RAM moved by half a
                   kilobyte or more and what the console logged meanwhile
  in use           the free RAM after each thing a player's surfaces do: a
                   page loaded, panels opened, a state request, a chord, a
                   preset loaded
  the stacks       each task's stack: its size and how much of it was never
                   used

The chip's own RAM is the scarce one, so it leads every line; "lowest ever"
is since boot. --reset restarts the ESP32 first, which a reading of the
start's aftermath needs. --out keeps the readings as JSON, to set one
firmware against another.

It plays a chord and loads a preset: nobody should be playing the synth.
"""
import argparse
import json
import os
import re
import subprocess
import sys
import time
import urllib.request

import serial

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from console_port import find_console  # noqa: E402
from synth_port import find_synth_rawmidi  # noqa: E402
import websocket_midi_pass  # noqa: E402

SYNTH = "10.98.76.54"
PRESET = "/Presets/Factory/Keys/Polysynth.toml"
STATE_REQUEST = bytes([0xF0, 0x7D, 0x4E, 0x4F, 0x10, 0xF7])
RAM_LINE = re.compile(r"(heap|internal|PSRAM)\s+(\d+) (?:bytes )?free"
                      r"(?: of \d+ bytes)?, lowest ever (\d+), "
                      r"largest block (\d+)")
TASK_LINE = re.compile(r"^\s*(\S+)\s+(run|ready|block|susp|del|\?)\s+(\d+)"
                       r"\s+(\d+)\s+(\d+)\s+[\d.]+%")
ESCAPES = re.compile(r"\x1b\[[0-9;?]*[A-Za-z]|\x1b[78]")


class Console:
    """The ESP32's console: a command in, the lines that follow out."""

    def __init__(self):
        self.port = serial.Serial(find_console(), 115200, timeout=0.05)

    def read(self, seconds):
        end, raw = time.time() + seconds, b""
        while time.time() < end:
            try:
                raw += self.port.read(4096)
            except serial.SerialException:
                time.sleep(0.05)  # the reset's glitch on the line
        text = ESCAPES.sub("\n", raw.decode("utf8", "replace"))
        return [line.rstrip() for line in text.splitlines() if line.strip()]

    def reset(self):
        self.port.dtr = False
        self.port.rts = True
        time.sleep(0.2)
        self.port.rts = False

    def ask(self, command, seconds=0.6):
        self.port.write(command.encode() + b"\r")
        return [line for line in self.read(seconds)
                if not line.strip().endswith(command)]


def ram(console):
    """`mem` as {kind: {free, lowest, largest}} and the other lines.

    `mem` and `tasks` keep the synth's interrupts off long enough for its
    audio to skip: not to be asked while a recording runs."""
    found, others = {}, []
    for line in console.ask("mem"):
        match = RAM_LINE.search(line)
        if match:
            kind, free, lowest, largest = match.groups()
            found[kind] = {"free": int(free), "lowest": int(lowest),
                           "largest": int(largest)}
        else:
            others.append(line.strip())
    return found, others


def describe(reading):
    internal, external = reading.get("internal"), reading.get("PSRAM")
    if not internal or not external:
        return "no answer"
    return ("internal %7d free, lowest ever %6d, largest block %6d | "
            "PSRAM %8d free" % (internal["free"], internal["lowest"],
                                internal["largest"], external["free"]))


def watch(console, seconds):
    print("== after the start: the free RAM once a second for %d s" % seconds)
    samples, shown, logged = [], None, []
    began = time.time()
    while time.time() - began < seconds:
        reading, others = ram(console)
        logged += others
        if "internal" in reading:
            at = time.time() - began
            free = reading["internal"]["free"]
            samples.append({"at": round(at, 1), **reading})
            if shown is None or abs(free - shown) >= 512:
                change = "" if shown is None else "  (%+d)" % (free - shown)
                print("  %5.1f s  %s%s" % (at, describe(reading), change))
                for line in logged[-6:]:
                    print("             | " + line[:150])
                shown, logged = free, []
        time.sleep(max(0.0, 1.0 - (time.time() - began) % 1.0))
    if samples:
        print("  %5.1f s  %s  (the last)" % (samples[-1]["at"],
                                             describe(samples[-1])))
    return samples


def use(console, panels):
    print("== in use")
    steps, previous = [], [None]

    def after(what):
        reading, _ = ram(console)
        free = reading.get("internal", {}).get("free")
        change = ("" if None in (free, previous[0])
                  else "  (%+d)" % (free - previous[0]))
        previous[0] = free
        print("  %-44s %s%s" % (what, describe(reading), change))
        steps.append({"step": what, **reading})

    after("at rest")
    answered = 0
    for name in ("", "panel.css", "panel.js"):
        try:
            with urllib.request.urlopen("http://%s/%s" % (SYNTH, name),
                                        timeout=5) as page:
                answered += page.status == 200
        except OSError:
            pass
    after("the panel's page loaded (%d of 3 files)" % answered)

    opened = []
    for number in range(1, panels + 1):
        try:
            opened.append(websocket_midi_pass.WebSocket(SYNTH))
            time.sleep(0.3)
            after("%d panel%s open" % (number, "" if number == 1 else "s"))
        except (websocket_midi_pass.Refused, OSError):
            after("panel %d REFUSED" % number)
    if opened:
        began = time.perf_counter()
        opened[0].send(STATE_REQUEST)
        quiet, size = 0, 0
        while quiet < 2 and time.perf_counter() - began < 15:
            data = opened[0].bytes(0.4)
            quiet, size = (0, size + len(data)) if data else (quiet + 1, size)
        seconds = time.perf_counter() - began - 0.8
        after("a state request (%d bytes in %.1f s)" % (size, seconds))
    for panel in opened:
        panel.close()
    time.sleep(2)
    after("the panels closed")

    port = find_synth_rawmidi()
    if port:
        subprocess.run(["amidi", "-p", port, "-S",
                        "90 3C 64 90 40 64 90 43 64 90 48 64"], check=False)
        time.sleep(1.0)
        after("a chord of four notes held")
        subprocess.run(["amidi", "-p", port, "-S", "B0 7B 00"], check=False)
        time.sleep(0.5)
    else:
        print("  (no USB MIDI port: the chord is left out)")
    console.ask("load " + PRESET, 4.0)
    after("a preset loaded from the console")
    return steps


def stacks(console):
    print("== the stacks, by what was never used")
    tasks = []
    for line in console.ask("tasks", 1.0):
        match = TASK_LINE.match(line)
        if match:
            name, _, _, unused, size = match.groups()
            tasks.append({"task": name, "size": int(size),
                          "never_used": int(unused)})
    tasks.sort(key=lambda task: -task["never_used"])
    for task in tasks:
        print("  %-16s %6d of %6d never used" % (task["task"],
                                                 task["never_used"],
                                                 task["size"]))
    print("  %-16s %6d of %6d" % ("all %d tasks" % len(tasks),
                                  sum(task["never_used"] for task in tasks),
                                  sum(task["size"] for task in tasks)))
    return tasks


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--reset", action="store_true",
                        help="restart the ESP32 first")
    parser.add_argument("--watch", type=int, default=60, metavar="SECONDS")
    parser.add_argument("--panels", type=int, default=2, metavar="N")
    parser.add_argument("--no-use", action="store_true",
                        help="leave the surfaces' part out")
    parser.add_argument("--out", metavar="FILE.json")
    args = parser.parse_args()

    console = Console()
    readings = {}
    if args.reset:
        console.reset()
        boot = console.read(8.0)
        readings["boot"] = [line for line in boot if "noaidi fw" in line
                            or "heap_init: At" in line]
        for line in readings["boot"]:
            print("  " + line.strip()[:120])
    info = console.ask("info")
    readings["firmware"] = next((line.split("firmware", 1)[1].strip()
                                 for line in info if "firmware" in line), "?")
    print("== the start, on " + readings["firmware"])
    readings["start"] = [line for line in console.ask("mem start", 1.0)]
    for line in readings["start"]:
        print(line)
    readings["after"] = watch(console, args.watch)
    if not args.no_use:
        readings["use"] = use(console, args.panels)
    readings["stacks"] = stacks(console)
    uptime = console.ask("uptime")
    print("== " + " ".join(line.strip() for line in uptime if "up " in line))
    if args.out:
        with open(args.out, "w") as out:
            json.dump(readings, out, indent=1)


if __name__ == "__main__":
    main()
