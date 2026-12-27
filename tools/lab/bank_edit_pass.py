#!/usr/bin/env python3
# Copyright © 2026 Thor H. Linløkken <thj@thj.no>
# License: CERN-OHL-S v2
"""The edits of the banks on the board, over both MIDI ports.

    bank_edit_pass.py [--port hw:C,D,S] [--host 10.98.76.54]

Requires the synth's socket marked USB cabled to this computer. Writes the
storage: it makes a bank of its own in the User section, saves channel 1's
sound into it, renames, copies, moves and clears there, and removes the bank
again. Plays no note. Channel 1 ends on the last program it was saved as,
whose file is then gone: load a preset afterwards.

- Each edit sent over one port is answered there with its outcome, and the
  other port is told that the banks changed.
- After each edit the bank's rows, as the synth tells them, are what the
  edit should leave.
- A save tells the other port the program the channel now holds.
- Edits that must be refused are, with the fault they should have.
"""
import argparse
import sys

import file_dump
import library
from library_pass import channel_messages, program_told

SECTION = 2                     # User
BANK = SECTION << 7 | 100       # a row no shipped bank is at
CHANNEL = 0

fails = 0


def check(what, ok, detail=""):
    global fails
    fails += not ok
    print("%s %s%s" % ("OK  " if ok else "FAIL", what, "   " + detail if detail else ""))


def changed(port, seconds=1.0):
    """Whether a changed frame is among what the port hears."""
    heard = port.everything(seconds)
    return bytes([0xF0, *library.SIGNATURE, library.CHANGED, 0xF7]) in heard, heard


def rows(port):
    return {number: name for number, (name, _) in library.programs(port, BANK)[1].items()}


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--port", help="the synth's rawmidi port (hw:C,D,S)")
    parser.add_argument("--host", default="10.98.76.54")
    args = parser.parse_args()
    usb = file_dump.UsbMidi(args.port)
    web = file_dump.WebSocketMidi(args.host)
    usb.everything(0.3)
    web.everything(0.3)

    def done(what, asked, other, op, *fields, name=None, expect=0):
        outcome = library.edit(asked, op, *fields, name=name)
        told, heard = changed(other)
        check(what, outcome[0] == expect and told == (expect == 0),
              "fault %d%s%s" % (outcome[0], " (%s)" % outcome[1] if outcome[1] else "",
                                "" if told == (expect == 0) else
                                ", the other port %s told" % ("was" if told else "was not")))
        return heard

    try:
        if BANK in library.banks(usb):
            library.edit(usb, library.CLEAR_BANK, *library.septets(BANK))
            usb.everything(0.5)
            web.everything(0.5)

        done("a new bank, over the WebSocket", web, usb,
             library.NEW_BANK, *library.septets(BANK), name="Lab pass")
        check("the banks have it, with its section's name and no presets",
              library.banks(usb).get(BANK) == ("User/Lab pass", 0))
        done("a bank at a row that has one is refused", web, usb,
             library.NEW_BANK, *library.septets(BANK), name="Other", expect=6)

        heard = done("a save of channel 1's sound", web, usb,
                     library.SAVE, CHANNEL, *library.row(BANK, 5), name="One")
        check("its row has the name", rows(usb) == {5: "One"}, str(rows(usb)))
        told = program_told(channel_messages(heard))
        check("the other port is told the program the channel holds now",
              told is not None and told[:2] == (BANK, 5), str(told))
        done("a save under a name another row has is refused", web, usb,
             library.SAVE, CHANNEL, *library.row(BANK, 6), name="one", expect=8)
        done("and under a name the rule refuses", web, usb,
             library.SAVE, CHANNEL, *library.row(BANK, 6), name="a/b", expect=7)

        done("a copy that inserts at its own row", web, usb,
             library.COPY, library.INSERT, *library.row(BANK, 5), *library.row(BANK, 5))
        check("the copy has a number after the name, and the preset is a row down",
              rows(usb) == {5: "One 2", 6: "One"}, str(rows(usb)))
        done("a rename, over USB MIDI", usb, web,
             library.RENAME, *library.row(BANK, 6), name="Blå timen")
        done("a move that replaces nothing", usb, web,
             library.MOVE, library.REPLACE, *library.row(BANK, 6), *library.row(BANK, 0))
        check("the rows are as the edits leave them",
              rows(web) == {0: "Blå timen", 5: "One 2"}, str(rows(web)))
        done("a clear", usb, web, library.CLEAR, *library.row(BANK, 5))
        done("a clear of an empty row is refused", usb, web,
             library.CLEAR, *library.row(BANK, 5), expect=5)
        check("one preset is left", rows(web) == {0: "Blå timen"}, str(rows(web)))

        done("a bank's rename", usb, web,
             library.RENAME_BANK, *library.septets(BANK), name="Lab pass 2")
        done("a bank's move to the row after", usb, web,
             library.MOVE_BANK, library.REPLACE, *library.septets(BANK),
             *library.septets(BANK + 1))
        check("the banks have it at the new row under the new name, with its preset",
              library.banks(web).get(BANK + 1) == ("User/Lab pass 2", 1)
              and BANK not in library.banks(web))
        done("a scan", web, usb, library.SCAN)
        done("the bank's clear", web, usb,
             library.CLEAR_BANK, *library.septets(BANK + 1))
        check("the bank is gone", BANK + 1 not in library.banks(usb))
    except (library.Failed, file_dump.Failed) as failure:
        check("the synth answers", False, str(failure))

    usb.close()
    web.close()
    print("bank edits: %s" % ("%d FAIL" % fails if fails else "0 FAIL"))
    sys.exit(1 if fails else 0)


if __name__ == "__main__":
    main()
