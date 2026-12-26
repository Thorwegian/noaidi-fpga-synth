#!/usr/bin/env python3
# Copyright © 2026 Thor H. Linløkken <thj@thj.no>
# License: CERN-OHL-S v2
"""file_dump.py -- a file to or from the synth's storage, over MIDI.

MIDI's own File Dump (MIDI 1.0 Detailed Specification 4.2.1, pages 41 to 46;
app/main/file_dump_core.hpp is the firmware's side and says what is the
synth's own in it): a file is asked for by its path from the storage's root
and comes in checked packets, and a file that is sent is on the storage when
its last packet is acknowledged. No restart, and the same over every MIDI
port; this speaks it over the USB MIDI port, or over the panel's WebSocket
port with --websocket.

    file_dump.py get banks.toml                    # to ./banks.toml
    file_dump.py get Web/panel.js /tmp/panel.js
    file_dump.py put Lead.toml "Presets/User/Leads/Lead.toml"
    file_dump.py put app/storage/Web/panel.js Web/panel.js   # no storage write
    file_dump.py --websocket 10.98.76.54 get banks.toml -   # to the terminal

A path is from the storage's root, and the synth takes a file anywhere
there, so a file of the repository is put on the board without writing the
whole storage. Its folders and its name keep the storage's rule for names
(docs/storage_format.md, "Names").
"""
import argparse
import os
import select
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from synth_port import find_synth_rawmidi  # noqa: E402

UNIVERSAL_NON_REAL_TIME = 0x7E
FILE_DUMP = 0x07
HEADER, DATA_PACKET, REQUEST = 0x01, 0x02, 0x03
END_OF_FILE, WAIT, CANCEL, NAK, ACK = 0x7B, 0x7C, 0x7D, 0x7E, 0x7F
SYNTH = 0x00      # the synth's device ID (app/main/file_dump.cpp)
COMPUTER = 0x01   # this end's
BINARY = b"BIN "
PACKET_STORED = 112   # a packet's 128 bytes on the wire
ERROR_LIMIT = 3
PATIENCE = 5.0        # seconds of silence before the synth is taken to be gone


class Failed(Exception):
    """The transfer did not come through."""


# ---- the data's seven bits ---------------------------------------------------

def encode(stored):
    """Seven of the file's bytes as eight: their top bits, the first byte's
    highest, then the seven without them."""
    wire = bytearray()
    for at in range(0, len(stored), 7):
        group = stored[at:at + 7]
        wire.append(sum((byte >> 7) << (6 - i) for i, byte in enumerate(group)))
        wire.extend(byte & 0x7F for byte in group)
    return bytes(wire)


def decode(wire):
    stored = bytearray()
    for at in range(0, len(wire), 8):
        group = wire[at:at + 8]
        stored.extend(byte | (((group[0] >> (6 - i)) & 1) << 7)
                      for i, byte in enumerate(group[1:]))
    return bytes(stored)


def checksum(payload):
    result = 0
    for byte in payload:
        result ^= byte
    return result


def name_of(path):
    """A path as a message's name: printable ASCII, the rest and the per cent
    sign as %XX (RFC 3986, section 2.1)."""
    return "".join(chr(byte) if 0x20 <= byte <= 0x7E and byte != 0x25
                   else "%%%02X" % byte for byte in path.encode()).encode()


# ---- the messages ------------------------------------------------------------

def frame(*parts):
    payload = b"".join(bytes([part]) if isinstance(part, int) else bytes(part)
                       for part in parts)
    return b"\xF0" + payload + b"\xF7"


def flag(handshake, number=0, to=SYNTH):
    return frame(UNIVERSAL_NON_REAL_TIME, to, handshake, number)


def septets(length):
    return bytes((length >> (7 * i)) & 0x7F for i in range(4))


def header(path, length, to=SYNTH):
    return frame(UNIVERSAL_NON_REAL_TIME, to, FILE_DUMP, HEADER, COMPUTER,
                 BINARY, septets(length), name_of(path))


def request(path, to=SYNTH):
    return frame(UNIVERSAL_NON_REAL_TIME, to, FILE_DUMP, REQUEST, COMPUTER,
                 BINARY, name_of(path))


def data_packet(number, stored, to=SYNTH):
    wire = encode(stored)
    payload = bytes([UNIVERSAL_NON_REAL_TIME, to, FILE_DUMP, DATA_PACKET,
                     number, len(wire) - 1]) + wire
    return frame(payload, checksum(payload))


# ---- the ports ---------------------------------------------------------------

class Port:
    """A MIDI port as SysEx frames: send(frame), and receive(seconds) for the
    next whole frame's payload (the bytes between F0 and F7), or None."""

    def __init__(self):
        self._stream = bytearray()

    def _read(self, seconds):
        raise NotImplementedError

    def receive(self, seconds):
        deadline = time.perf_counter() + seconds
        while True:
            start = self._stream.find(0xF0)
            end = self._stream.find(0xF7, start + 1) if start >= 0 else -1
            if end >= 0:
                payload = bytes(self._stream[start + 1:end])
                del self._stream[:end + 1]
                return payload
            if start < 0:
                self._stream.clear()   # channel messages: the panel's feedback
            left = deadline - time.perf_counter()
            if left <= 0:
                return None
            self._stream += self._read(left)

    def everything(self, seconds):
        """All the bytes that arrive in `seconds`, channel messages too."""
        deadline = time.perf_counter() + seconds
        while (left := deadline - time.perf_counter()) > 0:
            self._stream += self._read(left)
        arrived = bytes(self._stream)
        self._stream.clear()
        return arrived


class UsbMidi(Port):
    """The synth's USB MIDI port, as the raw device ALSA gives it."""

    def __init__(self, port=None):
        super().__init__()
        port = port or find_synth_rawmidi()
        if port is None:
            raise SystemExit("no synth among the MIDI ports; is the USB socket cabled?")
        card, device, _ = port.removeprefix("hw:").split(",")
        self._device = os.open(f"/dev/snd/midiC{card}D{device}",
                               os.O_RDWR | os.O_NONBLOCK)

    def send(self, message):
        while message:
            select.select([], [self._device], [])
            message = message[os.write(self._device, message):]

    def _read(self, seconds):
        if not select.select([self._device], [], [], seconds)[0]:
            return b""
        return os.read(self._device, 4096)

    def close(self):
        os.close(self._device)


class WebSocketMidi(Port):
    """The panel's WebSocket port."""

    def __init__(self, host):
        super().__init__()
        from websocket_midi_pass import WebSocket
        self._socket = WebSocket(host)

    def send(self, message):
        self._socket.send(message)

    def _read(self, seconds):
        return self._socket.bytes(seconds, until=bool)

    def close(self):
        self._socket.close()


# ---- the two transfers -------------------------------------------------------

def _answer(port, seconds):
    """The synth's next File Dump message as (kind, payload), a handshake's
    kind being its own number; None when none comes."""
    deadline = time.perf_counter() + seconds
    while True:
        payload = port.receive(max(0.0, deadline - time.perf_counter()))
        if payload is None:
            return None
        if len(payload) < 4 or payload[0] != UNIVERSAL_NON_REAL_TIME:
            continue   # the synth's own frames: a panel is told things
        if payload[2] >= END_OF_FILE:
            return payload[2], payload
        if payload[2] == FILE_DUMP:
            return payload[3], payload


def get(port, path):
    """The file at `path` on the synth's storage."""
    port.send(request(path))
    answer = _answer(port, PATIENCE)
    if answer is None:
        raise Failed(f"{path}: the synth does not answer")
    kind, payload = answer
    if kind == CANCEL:
        raise Failed(f"{path}: the synth has no such file to give")
    if kind != HEADER:
        raise Failed(f"{path}: 0x{kind:02X} where a header was expected")
    sender = payload[4]
    length = sum(septet << (7 * i) for i, septet in enumerate(payload[9:13]))
    port.send(flag(ACK, 0, sender))
    stored = bytearray()
    expected, errors = 0, 0
    while True:
        answer = _answer(port, PATIENCE)
        if answer is None:
            raise Failed(f"{path}: the synth fell silent at packet {expected}")
        kind, payload = answer
        if kind == END_OF_FILE:
            break
        if kind == CANCEL:
            raise Failed(f"{path}: the synth gave up at packet {expected}")
        if kind != DATA_PACKET:
            continue
        wire = payload[6:-1]
        if (len(payload) < 8 or len(wire) != payload[5] + 1
                or checksum(payload[:-1]) != payload[-1]):
            errors += 1
            if errors == ERROR_LIMIT:
                port.send(flag(CANCEL, expected, sender))
                raise Failed(f"{path}: packet {expected} came spoilt "
                             f"{ERROR_LIMIT} times")
            port.send(flag(NAK, expected, sender))
            continue
        if payload[4] != expected:
            port.send(flag(CANCEL, expected, sender))
            raise Failed(f"{path}: packet {payload[4]} where {expected} was due")
        errors = 0
        stored += decode(wire)
        port.send(flag(ACK, expected, sender))
        expected = (expected + 1) & 0x7F
    if length and len(stored) != length:
        raise Failed(f"{path}: {len(stored)} bytes of the header's {length}")
    return bytes(stored)


def put(port, path, stored, spoil=(), promised=None):
    """A file to `path` on the synth's storage. `spoil` is for the tests: the
    packets, by their place among all that are sent, that go with a bit
    changed. `promised` is the length the header gives, the file's own when
    it is not said."""
    port.send(header(path, len(stored) if promised is None else promised))

    def answered(what, number):
        """Waits out the synth's word on what was sent: True for an ACK,
        False for a NAK."""
        while True:
            answer = _answer(port, PATIENCE)
            if answer is None:
                raise Failed(f"{path}: the synth does not answer {what}")
            kind, payload = answer
            if kind == CANCEL:
                raise Failed(f"{path}: the synth refuses {what}")
            if kind == ACK and (number is None or payload[3] == number):
                return True
            if kind == NAK and payload[3] == number:
                return False
            # A wait: the synth is writing, and says more when it has.

    answered("the header", None)
    sent = 0
    for number, at in enumerate(range(0, len(stored), PACKET_STORED)):
        errors = 0
        while True:
            packet = bytearray(data_packet(number & 0x7F,
                                           stored[at:at + PACKET_STORED]))
            if sent in spoil:
                packet[8] ^= 0x01
            sent += 1
            port.send(bytes(packet))
            if answered(f"packet {number}", number & 0x7F):
                break
            errors += 1
            if errors == ERROR_LIMIT:
                port.send(flag(CANCEL, number & 0x7F))
                raise Failed(f"{path}: packet {number} refused "
                             f"{ERROR_LIMIT} times")
    port.send(flag(END_OF_FILE))
    return sent


def main():
    parser = argparse.ArgumentParser(
        description="A file to or from the synth's storage, over MIDI.")
    parser.add_argument("--port", help="the synth's rawmidi port (hw:C,D,S)")
    parser.add_argument("--websocket", metavar="HOST",
                        help="over the panel's WebSocket port instead")
    actions = parser.add_subparsers(dest="action", required=True)
    getting = actions.add_parser("get", help="a file from the synth")
    getting.add_argument("path", help="from the storage's root")
    getting.add_argument("local", nargs="?",
                         help="where it goes; - for the terminal")
    putting = actions.add_parser("put", help="a file to the synth")
    putting.add_argument("local")
    putting.add_argument("path", help="from the storage's root")
    args = parser.parse_args()

    port = WebSocketMidi(args.websocket) if args.websocket else UsbMidi(args.port)
    began = time.perf_counter()
    try:
        if args.action == "get":
            stored = get(port, args.path)
            local = args.local or os.path.basename(args.path)
            if local == "-":
                sys.stdout.buffer.write(stored)
            else:
                with open(local, "wb") as out:
                    out.write(stored)
        else:
            with open(args.local, "rb") as source:
                stored = source.read()
            put(port, args.path, stored)
    except Failed as failure:
        raise SystemExit(str(failure))
    finally:
        port.close()
    seconds = time.perf_counter() - began
    print(f"{args.path}: {len(stored)} bytes in {seconds:.2f} s",
          file=sys.stderr)


if __name__ == "__main__":
    main()
