#!/usr/bin/env python3
# Copyright © 2026 Thor H. Linløkken <thj@thj.no>
# License: CERN-OHL-S v2
"""The library on the board: the banks' names as the synth tells them, and a
channel's program told the standard way.

    library_pass.py [--port hw:C,D,S] [--host 10.98.76.54]

Requires the synth's socket marked USB cabled to this computer, the console
free, and the storage as the repository has it (app/storage). Changes the
program of channel 1 and puts the Polysynth back on it.

- The banks and their programs over the USB MIDI port and over the WebSocket
  port, against app/storage/banks.toml.
- A Program Change sent over the WebSocket port: the USB MIDI port is told
  the bank and the program, the WebSocket port that sent it is not.
- A state response says the program ahead of the channel's CCs; after the
  console has loaded a preset by its path it says none.
"""
import argparse
import os
import subprocess
import sys
import time
import tomllib

import file_dump
import library

HERE = os.path.dirname(os.path.abspath(__file__))
BOARD = os.path.join(HERE, "board.py")
STORAGE = os.path.join(HERE, "..", "..", "app", "storage")
POLYSYNTH = "Presets/Factory/Keys/Polysynth.toml"
SECTIONS = {0: "GM", 1: "Factory", 2: "User", 127: "Tests"}   # app/main/banks.hpp
USERS_SECTION = 2
STATE_REQUEST = bytes([0xF0, 0x7D, 0x4E, 0x4F, 0x10, 0xF7])
CHANNEL = 0

fails = 0


def check(what, ok, detail=""):
    global fails
    fails += not ok
    print("%s %s%s" % ("OK  " if ok else "FAIL", what, "   " + detail if detail else ""))


def console(*commands):
    return subprocess.run([sys.executable, BOARD, *commands],
                          capture_output=True, text=True).stdout


def channel_messages(data):
    """The channel messages in a stream, SysEx frames left out."""
    messages, at = [], 0
    while at < len(data):
        status = data[at]
        if status == 0xF0:
            at = data.index(0xF7, at) + 1
        elif status & 0xF0 in (0xC0, 0xD0):
            messages.append(bytes(data[at:at + 2]))
            at += 2
        elif status & 0x80:
            messages.append(bytes(data[at:at + 3]))
            at += 3
        else:
            at += 1
    return messages


def program_told(messages, channel=CHANNEL):
    """(bank, program, how many of the channel's messages came before it)
    from Bank Select and Program Change, or None."""
    msb = lsb = None
    before = 0
    for message in messages:
        if message[0] & 0x0F != channel:
            continue
        if message[0] & 0xF0 == 0xB0 and message[1] == 0:
            msb = message[2]
        elif message[0] & 0xF0 == 0xB0 and message[1] == 32:
            lsb = message[2]
        elif message[0] & 0xF0 == 0xC0:
            return (None if msb is None or lsb is None else msb * 128 + lsb,
                    message[1], before)
        else:
            before += 1
    return None


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--port", help="the synth's rawmidi port (hw:C,D,S)")
    parser.add_argument("--host", default="10.98.76.54")
    args = parser.parse_args()
    # banks.toml as docs/storage_format.md has it: a bank's name is shown
    # with its section's, and its keys that are numbers are its rows.
    with open(os.path.join(STORAGE, "banks.toml"), "rb") as source:
        repository = {
            int(number): {"name": "%s/%s" % (SECTIONS[int(number) >> 7], bank["name"]),
                          "programs": {int(row): preset for row, preset in bank.items()
                                       if row != "name"}}
            for number, bank in tomllib.load(source)["bank"].items()}
    usb = file_dump.UsbMidi(args.port)
    web = file_dump.WebSocketMidi(args.host)

    # ---- the names -------------------------------------------------------
    for port, way in ((usb, "USB MIDI"), (web, "the WebSocket")):
        try:
            began = time.perf_counter()
            told = library.banks(port)
            check("over %s: the banks, their names and their counts" % way,
                  told == {number: (bank["name"], len(bank["programs"]))
                           for number, bank in repository.items()},
                  "%d banks in %.0f ms" % (len(told), (time.perf_counter() - began) * 1000))
            for number, bank in sorted(repository.items()):
                began = time.perf_counter()
                name, listed = library.programs(port, number)
                expected = {row: (preset, number >> 7 == USERS_SECTION)
                            for row, preset in bank["programs"].items()}
                check("over %s: bank %d, %s, every program's name" % (way, number, bank["name"]),
                      name == bank["name"] and listed == expected,
                      "%d programs in %.0f ms" % (len(listed), (time.perf_counter() - began) * 1000))
            absent = next(number for number in range(1 << 14)
                          if number not in repository)
            check("over %s: a bank that is not there has no programs and no name" % way,
                  library.programs(port, absent) == ("", {}))
        except library.Failed as failure:
            check("over %s: the library answers" % way, False, str(failure))

    # ---- a channel's program, the standard way ---------------------------
    def path(bank, preset):
        return "Presets/%s/%s.toml" % (bank["name"], preset)

    bank, program = next((number, row)
                         for number, bank in sorted(repository.items())
                         for row, preset in sorted(bank["programs"].items())
                         if path(bank, preset) != POLYSYNTH)
    home = next((number, row)
                for number, bank in sorted(repository.items())
                for row, preset in bank["programs"].items()
                if path(bank, preset) == POLYSYNTH)

    def change(port, to):
        port.send(bytes([0xB0 | CHANNEL, 0, to[0] >> 7, 0xB0 | CHANNEL, 32, to[0] & 0x7F,
                         0xC0 | CHANNEL, to[1]]))

    usb.everything(0.3)
    web.everything(0.3)
    change(web, (bank, program))
    heard = channel_messages(usb.everything(1.5))
    echoed = channel_messages(web.everything(0.2))
    told = program_told(heard)
    check("a Program Change over the WebSocket: USB MIDI is told the bank and "
          "program, then the preset",
          told == (bank, program, 0) and len(heard) > 20,
          "bank %d program %d, then %d of the preset's messages"
          % (bank, program, len(heard) - 3) if told else "%d messages, no program" % len(heard))
    check("the port that sent it is told the preset and not the program",
          len(echoed) > 20 and program_told(echoed) is None, "%d messages" % len(echoed))

    usb.send(STATE_REQUEST)
    state = program_told(channel_messages(usb.everything(1.5)))
    check("a state response says the program, ahead of the channel's CCs",
          state == (bank, program, 0), str(state))

    console("load /" + POLYSYNTH)
    usb.everything(0.5)
    usb.send(STATE_REQUEST)
    check("after the console loads a preset by its path, it says none",
          program_told(channel_messages(usb.everything(1.5))) is None)

    web.everything(0.3)
    change(usb, home)
    heard = program_told(channel_messages(web.everything(1.5)))
    check("the Polysynth back by its program, over USB MIDI: the WebSocket is told",
          heard == (*home, 0), str(heard))
    usb.close()
    web.close()
    print("=== %d failed ===" % fails)
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
