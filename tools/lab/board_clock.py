#!/usr/bin/env python3
# Copyright © 2026 Thor H. Linløkken <thj@thj.no>
# License: CERN-OHL-S v2
"""The board's system clock, set without a rebuild: the Tang Nano 20K's BL616
has a CLI on the board's second serial port whose `pll_clk O0=<kHz>K`
reprograms the clock generator the FPGA runs on, at once, and stores it. The
design's clock is 73.728 MHz: a new board needs it set once (docs/build.md),
and every measurement at another clock ends by restoring it
(docs/gowin_oss_notes.md section 3): `chip_check.py --khz` does so itself.

usage: board_clock.py KHZ [--port PORT]
       board_clock.py --design [--port PORT]      (`make fpga-clock`)
       board_clock.py --command "<BL616 CLI line>" [--port PORT]

Prints the CLI's reply (the `O0:` line carries the clock it set). --design
sets the design's clock and fails unless the CLI says it stored it. From
Python, `set_clock(khz)` does the same as KHZ. The port is found by what it
is, the second interface of the module's debugger, whichever module is
attached.
"""
import argparse
import glob
import re
import sys
import time

import serial

# The BL616's CLI: the second interface of the Tang Nano's debugger; the
# serial number in the name is the module's own.
BL616_BY_ID = "/dev/serial/by-id/usb-SIPEED_USB_Debugger_*-if01-port0"
DESIGN_KHZ = 73728
STORED = "save success"
ANSI = re.compile(r"\x1b\[[0-9;]*m")


def find_cli():
    """The CLI's device path, or the usual name as a fallback."""
    for path in sorted(glob.glob(BL616_BY_ID)):
        return path
    return "/dev/ttyUSB1"


def open_cli(port=None):
    """The BL616's CLI, with its line editor cleared (Ctrl-X, Ctrl-C, CR)."""
    cli = serial.Serial(port or find_cli(), 115200, timeout=0.3, dsrdtr=False, rtscts=False)
    cli.dtr = True
    cli.rts = True
    time.sleep(0.3)
    for key in (b"\x18", b"\x03", b"\r"):
        cli.write(key)
        time.sleep(0.15)
    time.sleep(0.5)
    cli.read(1000)
    return cli


def command(cli, line, wait=1.0):
    """One CLI line, a character at a time (the CLI drops bytes sent at once)."""
    cli.reset_input_buffer()
    for byte in line.encode() + b"\r":
        cli.write(bytes([byte]))
        time.sleep(0.01)
    time.sleep(wait)
    return ANSI.sub("", cli.read(4000).decode("utf-8", "replace")).strip()


def set_clock(khz, port=None):
    """Sets the system clock to `khz` and returns the CLI's reply."""
    cli = open_cli(port)
    try:
        # -s stores it, so the BL616 re-applies it at the next power-up; the
        # bare command leaves the FPGA unclocked after a cycle, which reads as
        # a dead design rather than an unset clock.
        return command(cli, "pll_clk O0=%dK -s" % khz)
    finally:
        cli.close()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("khz", nargs="?", type=int, help="the system clock to set, in kHz")
    parser.add_argument("--design", action="store_true", help="the design's clock, %d kHz, stored" % DESIGN_KHZ)
    parser.add_argument("--command", help="any BL616 CLI line instead")
    parser.add_argument("--port", help="the CLI's serial port; found by its by-id name without it")
    args = parser.parse_args()
    if args.design:
        reply = set_clock(DESIGN_KHZ, args.port)
        print(reply)
        if STORED not in reply:
            sys.exit("the BL616 did not say it stored the clock: is the FPGA module's USB cabled?")
    elif args.command:
        cli = open_cli(args.port)
        try:
            print(command(cli, args.command))
        finally:
            cli.close()
    elif args.khz:
        print(set_clock(args.khz, args.port))
    else:
        parser.error("a clock in kHz, --design or --command")


if __name__ == "__main__":
    main()
