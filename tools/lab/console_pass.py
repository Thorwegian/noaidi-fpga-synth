#!/usr/bin/env python3
# Copyright © 2026 Thor H. Linløkken <thj@thj.no>
# License: CERN-OHL-S v2
"""console_pass.py -- the serial console's line editor and screen, on the board.

    console_pass.py

Types at the console as a person would and reads what comes back: commands
and their echo, Tab completion of a command's name and of a path, the list
Tab prints when candidates differ, the history, the editing keys, a
two-byte character, an argument in double quotes; then answers the
console's size query as a terminal does and reads the screen it paints from
the scrollback, a page back and live again.

The ESP32 is restarted first and last: the console draws a terminal's
layout from the moment one has answered, and only a restart ends that. It
loads the Polysynth preset on the way. The exit status is the number of
checks that failed.
"""
import re
import sys
import time

import serial

from console_port import find_console

PRESET = "/Presets/Factory/Keys/Polysynth.toml"
ROWS, COLUMNS = 40, 100
PAGE = ROWS - 2
PAINTED = re.compile(r"\x1b\[(\d+);1H\x1b\[2K([^\x1b]*)")
failed = 0


def check(ok, what, detail=""):
    global failed
    failed += not ok
    print("%-4s %s%s" % ("OK" if ok else "FAIL", what,
                         "   " + detail if detail else ""))


class Console:
    def __init__(self):
        self.port = serial.Serial(find_console(), 115200, timeout=0.05)

    def reset(self, seconds):
        self.port.dtr = False
        self.port.rts = True
        time.sleep(0.2)
        self.port.rts = False
        self.read(seconds)

    def read(self, seconds):
        end, raw = time.time() + seconds, b""
        while time.time() < end:
            try:
                raw += self.port.read(4096)
            except serial.SerialException:
                time.sleep(0.05)  # the reset's glitch on the line
        return raw.decode("utf8", "replace")

    def type(self, keys, seconds=0.7):
        self.port.reset_input_buffer()
        self.port.write(keys.encode())
        return self.read(seconds)


def painted(screen):
    """The rows a screen draw painted, as {row: text}."""
    return {int(row): text for row, text in PAINTED.findall(screen)}


def main():
    console = Console()
    console.reset(9.0)

    answer = console.type("uptime\r")
    check("$ uptime" in answer and "up 0 d" in answer,
          "a command runs and its line is echoed with the prompt")
    answer = console.type("upt\t\r")
    check("$ uptime" in answer and "up 0 d" in answer,
          "Tab completes a command's name")
    answer = console.type("m\t")
    check(re.search(r"\bmem  ", answer) and re.search(r"\bmkdir  ", answer),
          "Tab lists the candidates when they differ")
    answer = console.type("\x03\x1b[A\r")
    check("$ uptime" in answer and "up 0 d" in answer,
          "Ctrl-C clears the line and the up arrow recalls the last command")
    answer = console.type("info\r\x1b[A\x1b[A\x1b[B\r", 1.2)
    check(answer.count("$ info") == 2,
          "up twice and down once is the newest command again")

    answer = console.type("ptimeX\x7f\x01u\r")
    check("$ uptime" in answer and "up 0 d" in answer,
          "backspace, Ctrl-A and a character typed at the start")
    answer = console.type("junk\x15uptime junk\x17\r")
    check("$ uptime" in answer and "up 0 d" in answer,
          "Ctrl-U removes the line and Ctrl-W a word")
    answer = console.type("uptimX\x1b[D\x1b[3~e\r")
    check("$ uptime" in answer and "up 0 d" in answer,
          "the left arrow and Delete remove the character at the cursor")
    answer = console.type("blå\x7f\r")
    check('unknown command "bl"' in answer,
          "backspace removes a two-byte character whole")

    answer = console.type('ls "/Presets/Factory"\r', 1.2)
    check("Keys" in answer and "Pads" in answer,
          "an argument in double quotes reaches its command without them")
    answer = console.type("load /Presets/Factory/K\tPol\t\r", 5.0)
    check("loaded " + PRESET in answer,
          "Tab completes a path, a folder and then a file",
          answer.strip().splitlines()[-1][:80] if answer.strip() else "")

    # A terminal: an empty line asks for the size, and the answer makes
    # the console paint its screen from the scrollback.
    # The answer goes out with the empty line: the console waits 300 ms
    # for it.
    console.type("uptime\r")
    screen = console.type("\r\x1b[%d;%dR" % (ROWS, COLUMNS), 1.5)
    check("\x1b[6n" in screen, "an empty line asks the terminal for its size")
    rows = painted(screen)
    check("\x1b[1;%dr" % PAGE in screen and len(rows) >= PAGE,
          "the answer makes it paint a scroll region of %d rows" % PAGE,
          "%d rows painted" % len(rows))
    check("up 0 d" in rows.get(PAGE, "") and "$ uptime" in rows.get(PAGE - 1, ""),
          "the newest line is on the bottom row and the one before it above",
          repr(rows.get(PAGE, ""))[:60])
    live = dict(rows)

    back = console.type("\x1b[5~", 1.5)
    rows = painted(back)
    said = re.search(r"(\d+) lines back", back)
    lines_back = int(said.group(1)) if said else 0
    check(0 < lines_back <= PAGE,
          "PgUp goes back and the status bar says how far",
          "%d lines" % lines_back)
    # Less than a page back, the bottom row is a line the live screen
    # showed further up; a whole page back, it is the line above them all.
    expected = live.get(PAGE - lines_back) if lines_back < PAGE else None
    check(rows.get(PAGE) != live.get(PAGE)
          and (expected is None or rows.get(PAGE) == expected),
          "and the bottom row is the line that many lines older",
          repr(rows.get(PAGE, ""))[:60])
    forward = console.type("\x1b[6~", 1.5)
    rows = painted(forward)
    check("lines back" not in forward and rows.get(PAGE) == live.get(PAGE),
          "PgDn returns to the live output")

    console.reset(9.0)
    answer = console.type("uptime\r")
    check(not PAINTED.search(answer) and "up 0 d" in answer,
          "after a restart the console is plain again")
    print("\n=== %d failed ===" % failed)
    return failed


if __name__ == "__main__":
    sys.exit(main())
