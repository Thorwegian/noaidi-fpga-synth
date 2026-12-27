#!/usr/bin/env python3
# Copyright © 2026 Thor H. Linløkken <thj@thj.no>
# License: CERN-OHL-S v2
"""The synth's banks and their programs, as it tells a surface that asks.

    library.py [--port hw:C,D,S | --websocket HOST]

Prints every bank with its programs. The frames are docs/midi_schema.md's,
"The library": a banks request (0x40) and a programs request (0x42) for each
bank, answered with bank (0x41), programs (0x43) and banks end (0x44)
frames, whose names are UTF-8 packed seven bytes into eight. edit() sends
one of the edits (0x45 … 0x4E) and returns its outcome (0x4F).
"""
import argparse
import time

import file_dump

SIGNATURE = bytes([0x7D, 0x4E, 0x4F])
BANKS_REQUEST, BANK, PROGRAMS_REQUEST, PROGRAMS, BANKS_END = 0x40, 0x41, 0x42, 0x43, 0x44
(SAVE, CLEAR, RENAME, MOVE, COPY, NEW_BANK, CLEAR_BANK, RENAME_BANK, MOVE_BANK,
 SCAN, OUTCOME, CHANGED) = range(0x45, 0x51)
REPLACE, INSERT = 0, 1      # how a move or a copy lands
USERS = 0x01


class Failed(Exception):
    pass


def frame(op, *fields):
    return bytes([0xF0]) + SIGNATURE + bytes([op, *fields]) + bytes([0xF7])


def septets(number):
    return (number >> 7) & 0x7F, number & 0x7F


def number_at(payload, at):
    return payload[at] << 7 | payload[at + 1]


def answers(port, until, seconds=3.0):
    """The library's frames as (op, fields) up to and with the first that
    `until` says ends the answer."""
    deadline = time.perf_counter() + seconds
    while True:
        payload = port.receive(max(0.0, deadline - time.perf_counter()))
        if payload is None:
            raise Failed("the synth's answer does not come, or does not end")
        if payload[:3] != SIGNATURE or not BANK <= payload[3] <= BANKS_END:
            continue   # other frames: a surface is told things
        yield payload[3], payload[4:]
        if until(payload[3], payload[4:]):
            return


def banks(port):
    """{number: (name, programs)} for every bank."""
    port.send(frame(BANKS_REQUEST))
    found = {}
    for op, fields in answers(port, lambda op, _: op == BANKS_END):
        if op == BANK:
            found[number_at(fields, 0)] = (
                file_dump.decode(fields[4:]).decode("utf-8"), number_at(fields, 2))
        elif op == BANKS_END and number_at(fields, 0) != len(found):
            raise Failed("%d banks came and the end says %d"
                         % (len(found), number_at(fields, 0)))
    return found


def programs(port, bank):
    """(name, {program: (preset's name, whether it is the user's)}) for a
    bank: its rows that hold a preset."""
    port.send(frame(PROGRAMS_REQUEST, *septets(bank)))
    name, count, listed = None, None, {}

    def complete(op, fields):
        return count is not None and len(listed) >= count

    for op, fields in answers(port, complete):
        if number_at(fields, 0) != bank:
            continue
        if op == BANK:
            name = file_dump.decode(fields[4:]).decode("utf-8")
            count = number_at(fields, 2)
        elif op == PROGRAMS:
            number, entries = fields[2], file_dump.decode(fields[3:])
            # An entry is a byte of flags, which may be zero, then the name
            # up to its zero byte.
            at = 0
            while at < len(entries):
                end = entries.index(0, at + 1)
                if end > at + 1:   # a row with no name is empty
                    listed[number] = (entries[at + 1:end].decode("utf-8"),
                                      bool(entries[at] & USERS))
                number, at = number + 1, end + 1
    if len(listed) != count:
        raise Failed("bank %d: programs %s came, of %d" % (bank, sorted(listed), count))
    return name, listed


def row(bank, program):
    """A row's fields: its bank and its program."""
    return (*septets(bank), program)


def edit(port, op, *fields, name=None, seconds=5.0):
    """Sends an edit and returns its outcome, (fault, words): fault 0 when it
    was done. `name` is packed to the frame's end."""
    packed = file_dump.encode(name.encode("utf-8")) if name is not None else b""
    port.send(frame(op, *fields, *packed))
    deadline = time.perf_counter() + seconds
    while True:
        payload = port.receive(max(0.0, deadline - time.perf_counter()))
        if payload is None:
            raise Failed("the outcome of edit 0x%02X does not come" % op)
        if payload[:3] == SIGNATURE and payload[3:5] == bytes([OUTCOME, op]):
            return payload[5], file_dump.decode(payload[6:]).decode("utf-8")


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--port", help="the synth's rawmidi port (hw:C,D,S)")
    parser.add_argument("--websocket", metavar="HOST",
                        help="the panel's WebSocket port in place of USB MIDI")
    args = parser.parse_args()
    port = (file_dump.WebSocketMidi(args.websocket) if args.websocket
            else file_dump.UsbMidi(args.port))
    for bank in sorted(banks(port)):
        name, listed = programs(port, bank)
        print("bank %d  %s  (%d programs)" % (bank, name, len(listed)))
        for number, (program, users) in sorted(listed.items()):
            print("  %3d  %s%s" % (number, program, "  (user's)" if users else ""))
    port.close()


if __name__ == "__main__":
    main()
