#!/usr/bin/env python3
# Copyright © 2026 Thor H. Linløkken <thj@thj.no>
# License: CERN-OHL-S v2
"""websocket_midi_pass.py -- what a panel sends over the WebSocket MIDI port,
and what comes back.

The port (app/main/websocket_midi.hpp) is at ws://10.98.76.54/midi, on the
network the synth is on its socket marked USB. A binary frame carries whole
MIDI messages. Each connection is a MIDI source of its own: a change made on
one panel reaches the others and never comes back to its own, the answer to
a state request goes to the panel that asked and to nobody else, and what
leaves for a panel within a millisecond leaves as one frame. The
panel's page is served by the same server, and its files must arrive whole
while panels are busy.

As in usb_midi_pass.py, the link is proven by the firmware's own voice table
and by the bytes that return, and the cases that could wedge the port are
followed by a note.

Requires the synth's socket marked USB cabled to this computer, and `amidi`
(alsa-utils) for the two cases that cross to the USB MIDI port:
    websocket_midi_pass.py [--host 10.98.76.54] [--port hw:0,0,0]

A panel that is open elsewhere (a browser's tab) holds one of the port's
four places. The pass counts the places that are free when it starts, says
how many are taken, and runs in those; it needs three.

Exit code 0 when the whole pass holds.
"""
import argparse
import base64
import hashlib
import os
import socket
import statistics
import struct
import subprocess
import sys
import threading
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from synth_port import find_synth_rawmidi  # noqa: E402

BOARD = os.path.join(os.path.dirname(os.path.abspath(__file__)), "board.py")

CONNECTIONS = 4      # MIDI_WEBSOCKET_CONNECTIONS (app/main/event_bus.h)
SWEEP_RATE = 50      # changes a second from a swept control of the panel's page (panel.js)
RESONANCE = 71       # a preset CC (docs/midi_schema.md): it is fed back
STATE_REQUEST = bytes([0xF0, 0x7D, 0x4E, 0x4F, 0x10, 0xF7])
BINARY, TEXT, CLOSE = 2, 1, 8


class Refused(Exception):
    """The synth did not answer the handshake."""


class WebSocket:
    """A WebSocket client, as much of RFC 6455 as a panel uses."""

    def __init__(self, host, path="/midi"):
        self.socket = socket.create_connection((host, 80), timeout=3)
        # As a browser's socket is (Chromium: TCPSocketPosix::
        # SetDefaultOptionsForClient). With Nagle's algorithm left on, a
        # small frame waits here for the synth to acknowledge the one
        # before it, and the synth's TCP acknowledges a lone frame on a
        # 250 ms timer: the wait would be this client's, not the port's.
        self.socket.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        key = base64.b64encode(os.urandom(16)).decode()
        self.socket.sendall((
            f"GET {path} HTTP/1.1\r\nHost: {host}\r\nUpgrade: websocket\r\n"
            f"Connection: Upgrade\r\nSec-WebSocket-Key: {key}\r\n"
            "Sec-WebSocket-Version: 13\r\n\r\n").encode())
        answer = b""
        while b"\r\n\r\n" not in answer:
            try:
                received = self.socket.recv(4096)
            except OSError:
                received = b""
            if not received:
                self.socket.close()
                raise Refused()
            answer += received
        head, self.buffer = answer.split(b"\r\n\r\n", 1)
        accept = base64.b64encode(hashlib.sha1(
            (key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").encode()).digest())
        if b" 101 " not in head.split(b"\r\n")[0] or accept not in head:
            self.socket.close()
            raise Refused()

    def send(self, payload, opcode=BINARY):
        mask = os.urandom(4)
        head = bytes([0x80 | opcode])
        if len(payload) < 126:
            head += bytes([0x80 | len(payload)])
        else:
            head += bytes([0x80 | 126]) + struct.pack(">H", len(payload))
        self.socket.sendall(head + mask + bytes(
            byte ^ mask[i % 4] for i, byte in enumerate(payload)))

    def _frame(self):
        """The first whole frame in the buffer, or None."""
        if len(self.buffer) < 2:
            return None
        opcode, length, at = self.buffer[0] & 0x0F, self.buffer[1] & 0x7F, 2
        if length == 126:
            if len(self.buffer) < 4:
                return None
            length, at = struct.unpack(">H", self.buffer[2:4])[0], 4
        if len(self.buffer) < at + length:
            return None
        payload = self.buffer[at:at + length]
        self.buffer = self.buffer[at + length:]
        return opcode, payload

    def frames(self, seconds, until=None):
        """The binary frames that arrive within `seconds`, each with the time
        it arrived; stops early once `until(frames)` holds. A closed
        connection ends it with a (time, None)."""
        deadline = time.perf_counter() + seconds
        found = []
        while True:
            frame = self._frame()
            while frame is not None:
                if frame[0] == BINARY:
                    found.append((time.perf_counter(), frame[1]))
                elif frame[0] == CLOSE:
                    found.append((time.perf_counter(), None))
                    return found
                frame = self._frame()
            left = deadline - time.perf_counter()
            if left <= 0 or (until is not None and until(found)):
                return found
            self.socket.settimeout(left)
            try:
                received = self.socket.recv(65536)
            except socket.timeout:
                return found
            except OSError:
                received = b""
            if not received:
                found.append((time.perf_counter(), None))
                return found
            self.buffer += received

    def bytes(self, seconds, until=None):
        return b"".join(payload for _, payload in self.frames(seconds, until)
                        if payload is not None)

    def close(self):
        try:
            self.send(b"", CLOSE)
        except OSError:
            pass
        self.socket.close()


def messages(data):
    """The MIDI messages in a frame's bytes, or None when they are not whole
    messages end to end, each with its status byte."""
    found, at = [], 0
    while at < len(data):
        status = data[at]
        if status == 0xF0:
            end = data.find(0xF7, at)
            if end < 0:
                return None
            found.append(data[at:end + 1])
            at = end + 1
            continue
        if status < 0x80 or status >= 0xF0:
            return None
        length = 2 if status & 0xF0 in (0xC0, 0xD0) else 3
        message = data[at:at + length]
        if len(message) < length or any(byte & 0x80 for byte in message[1:]):
            return None
        found.append(message)
        at += length
    return found


def sweep(sender, listener, values, rate):
    """Send a resonance change for each value, `rate` a second, while the
    listener reads. Returns the values heard, each one's time from the
    sender's write to the listener's read in ms, the number of frames they
    came in and the seconds from the first write to the last read."""
    sent_at, heard = [], []

    def listen():
        heard.extend(listener.frames(len(values) / rate + 4.0, until=lambda found: sum(
            len(payload or b"") for _, payload in found) >= 3 * len(values)))

    reader = threading.Thread(target=listen)
    reader.start()
    start = time.perf_counter()
    for step, value in enumerate(values):
        sent_at.append(time.perf_counter())
        sender.send(bytes([0xB0, RESONANCE, value]))
        time.sleep(max(0.0, start + (step + 1) / rate - time.perf_counter()))
    reader.join()
    arrived = [(when, message) for when, payload in heard if payload
               for message in (messages(payload) or [])]
    lags = [(when - sent_at[step]) * 1000.0
            for step, (when, _) in enumerate(arrived[:len(sent_at)])]
    frames = len([frame for frame in heard if frame[1]])
    seconds = (heard[-1][0] - start) if heard else 0.0
    return [message[2] for _, message in arrived], lags, frames, seconds


def usb_midi_heard(port, seconds, during=None):
    """The bytes the USB MIDI port gives in `seconds`, as hex pairs;
    `during` is called once the port is listened to."""
    reader = subprocess.Popen(["amidi", "-p", port, "-d"],
                              stdout=subprocess.PIPE, text=True)
    time.sleep(0.3)
    if during:
        during()
    time.sleep(seconds)
    reader.terminate()
    return reader.communicate()[0].split()


def fetch(host, name):
    """A file of the panel's page as a browser takes it, the connection
    closed as soon as the last chunk has come: whether it came whole."""
    try:
        with socket.create_connection((host, 80), timeout=5) as link:
            link.sendall(("GET /%s HTTP/1.1\r\nHost: %s\r\n\r\n"
                          % (name, host)).encode())
            got = b""
            while not got.endswith(b"0\r\n\r\n"):
                data = link.recv(65536)
                if not data:
                    return False
                got += data
            return got.startswith(b"HTTP/1.1 200")
    except OSError:
        return False


def held_voices():
    """The firmware's own count of notes sounding."""
    result = subprocess.run([sys.executable, BOARD, "csp voices"],
                            capture_output=True, text=True)
    return sum(1 for line in result.stdout.splitlines() if "HELD" in line)


def free_places(host):
    """How many of the port's places are free: the connections that open at
    once, closed again."""
    opened = []
    try:
        while len(opened) <= CONNECTIONS:
            opened.append(WebSocket(host))
    except Refused:
        pass
    for panel in opened:
        panel.close()
    time.sleep(0.5)
    return len(opened)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--host", default="10.98.76.54")
    parser.add_argument("--port", help="the synth's rawmidi port (synth_port.py)")
    args = parser.parse_args()

    fails = 0

    def check(what, ok, detail=""):
        nonlocal fails
        fails += 0 if ok else 1
        print(("OK   " if ok else "FAIL ") + what + (("   " + detail) if detail else ""))

    try:
        places = free_places(args.host)
        one = WebSocket(args.host)
    except (Refused, OSError) as error:
        raise SystemExit("no WebSocket at ws://%s/midi: %r" % (args.host, error))
    check("the port answers the handshake", True)
    if places < CONNECTIONS:
        print("     %d of the port's %d places are taken by panels open elsewhere"
              % (CONNECTIONS - places, CONNECTIONS))
    if places < 3:
        raise SystemExit("the pass needs three free places, and %d are" % places)

    # Notes: the firmware's voice table says what arrived.
    one.send(bytes([0xB0, 0x7B, 0x00]))
    time.sleep(0.5)
    base = held_voices()
    one.send(bytes([0x90, 0x3C, 0x64, 0x90, 0x40, 0x64, 0x90, 0x43, 0x64]))
    time.sleep(0.4)
    check("a three-note chord in one frame", held_voices() - base == 3,
          "+%d" % (held_voices() - base))
    one.send(bytes([0xB0, 0x7B, 0x00]))
    time.sleep(0.5)
    check("all-notes-off empties the table", held_voices() == 0,
          "%d held" % held_voices())

    # The state, as a surface asks for it.
    one.send(STATE_REQUEST)
    started = time.perf_counter()
    sync = [frame for frame in one.frames(3.0) if frame[1] is not None]
    state = b"".join(payload for _, payload in sync)
    parsed = messages(state)
    check("a state request is answered with whole messages",
          parsed is not None and len(parsed) > 0,
          "%d bytes in %d frames" % (len(state), len(sync)))
    controllers = [m for m in (parsed or []) if m[0] & 0xF0 == 0xB0]
    check("every part's preset is in it",
          len({m[0] & 0x0F for m in controllers}) == 16,
          "%d controllers on %d channels" %
          (len(controllers), len({m[0] & 0x0F for m in controllers})))
    check("each frame of it starts a message and ends one",
          all(messages(payload) is not None for _, payload in sync))
    if sync:
        # What leaves gathers for a tick, the network's pace.
        seconds = sync[-1][0] - started
        check("in a few frames, no more than one a millisecond",
              len(sync) <= seconds * 1000 + 1 and len(sync) < len(controllers) / 10,
              "%d frames in %.0f ms" % (len(sync), seconds * 1000))
    resonances = [m[2] for m in controllers if m[0] == 0xB0 and m[1] == RESONANCE]
    resonance = resonances[-1] if resonances else 64

    # Two panels follow each other.
    two = WebSocket(args.host)
    two.bytes(0.3)

    # A note is passed on to the other panels, whose strips show it, and
    # what ends a channel's notes with it.
    one.send(bytes([0x90, 0x3C, 0x64]))
    shown = messages(two.bytes(0.5)) or []
    check("a panel's note is told to the other panel",
          shown == [bytes([0x90, 0x3C, 0x64])], repr(shown))
    check("and not back to the panel that played it",
          one.bytes(0.3) == b"")
    one.send(bytes([0x80, 0x3C, 0x00, 0xB0, 0x7B, 0x00]))
    shown = messages(two.bytes(0.5)) or []
    check("its end and an all-notes-off are told too",
          [message[:2] for message in shown]
          == [bytes([0x80, 0x3C]), bytes([0xB0, 0x7B])], repr(shown))
    one.bytes(0.3)
    first, second = (resonance + 20) % 128, (resonance + 40) % 128
    one.send(bytes([0xB0, RESONANCE, first]))
    check("a change on one panel reaches the other",
          two.bytes(0.5) == bytes([0xB0, RESONANCE, first]))
    check("and does not come back to its own", one.bytes(0.3) == b"")
    two.send(bytes([0xB0, RESONANCE, second]))
    check("the same the other way",
          one.bytes(0.5) == bytes([0xB0, RESONANCE, second])
          and two.bytes(0.3) == b"")

    one.send(bytes([RESONANCE, first]))
    check("a frame stands alone: data bytes without a status change nothing",
          two.bytes(0.4) == b"")

    # The panel's round trip: one panel's byte out to the other's byte in.
    round_trips = []
    for step in range(10):
        value = (resonance + 50 + step) % 128
        start = time.perf_counter()
        one.send(bytes([0xB0, RESONANCE, value]))
        arrived = two.frames(0.5, until=lambda found: len(found) > 0)
        if not arrived or arrived[0][1] != bytes([0xB0, RESONANCE, value]):
            break
        round_trips.append((arrived[0][0] - start) * 1000.0)
        time.sleep(0.1)
    check("ten changes a tenth of a second apart all arrive",
          len(round_trips) == 10)
    if round_trips:
        print("     panel to panel: min %.1f ms, median %.1f ms, max %.1f ms" %
              (min(round_trips), statistics.median(round_trips), max(round_trips)))
        check("a lone change is with the other panel within 20 ms",
              statistics.median(round_trips) < 20.0,
              "median %.1f ms" % statistics.median(round_trips))

    # A knob swept at the rate the panel's page sends at, fifty changes a
    # second: the other panel follows it closely.
    values, lags, frames, seconds = sweep(
        one, two, [(resonance + 1 + step) % 128 for step in range(100)], SWEEP_RATE)
    check("a sweep of fifty changes a second arrives whole and in order",
          values == [(resonance + 1 + step) % 128 for step in range(100)],
          "%d of 100" % len(values))
    if lags:
        print("     the other panel lags it by: median %.0f ms, worst %.0f ms" %
              (statistics.median(lags), max(lags)))
        check("and the other panel is never a tenth of a second behind",
              max(lags) < 100, "worst %.0f ms" % max(lags))

    # Four times that, which is more than the synth keeps up with: the other
    # panel falls behind, and still nothing is lost or out of order.
    burst = [(resonance + 1 + step) % 128 for step in range(200)]
    values, lags, frames, seconds = sweep(one, two, burst, 200)
    check("200 changes in a second arrive whole and in order", values == burst,
          "%d of %d, the last %.0f ms behind" %
          (len(values), len(burst), lags[-1] if lags else 0))

    # A reply is for the one that asked.
    one.bytes(0.3)
    two.bytes(0.3)
    one.send(STATE_REQUEST)
    answer = one.bytes(3.0)
    check("a state request's answer goes to the panel that asked",
          len(answer) == len(state), "%d bytes" % len(answer))
    unasked = two.bytes(0.3)
    check("and not to the other panel", unasked == b"",
          "%d bytes" % len(unasked))

    # The other surfaces.
    port = args.port or find_synth_rawmidi()
    if port is None:
        print("SKIP the USB MIDI port: no synth on the sequencer")
    else:
        # What the earlier changes sent to the port waits there until it
        # is read: read it away first.
        usb_midi_heard(port, 0.5)
        heard = usb_midi_heard(port, 3.0, lambda: one.send(STATE_REQUEST))
        one.bytes(0.5)
        check("nor to the USB MIDI port", not heard,
              "%d bytes: %s" % (len(heard), " ".join(heard[:12])))
        reader = subprocess.Popen(["amidi", "-p", port, "-d"],
                                  stdout=subprocess.PIPE, text=True)
        time.sleep(0.3)
        one.send(bytes([0xB0, RESONANCE, first]))
        time.sleep(0.4)
        reader.terminate()
        heard = reader.communicate()[0].split()
        check("a change on a panel reaches the USB MIDI port",
              "".join(heard).upper().endswith("B0%02X%02X" % (RESONANCE, first)),
              " ".join(heard[-3:]))
        heard = usb_midi_heard(
            port, 1.0, lambda: one.send(bytes([0x90, 0x3C, 0x64, 0x80, 0x3C, 0x00])))
        two.bytes(0.3)
        check("a panel's note does not: notes go to the panels alone",
              not heard, " ".join(heard[:12]))
        two.bytes(0.2)
        subprocess.run(["amidi", "-p", port, "-S",
                        "B0 %02X %02X" % (RESONANCE, second)], check=True)
        check("a change on the USB MIDI port reaches both panels",
              one.bytes(0.5) == bytes([0xB0, RESONANCE, second])
              and two.bytes(0.5) == bytes([0xB0, RESONANCE, second]))

    # What is not a panel's.
    one.send(b"hello", TEXT)
    one.send(bytes([0x90, 0x3C, 0x40]))
    time.sleep(0.4)
    check("a frame of text is ignored and the port plays on", held_voices() == 1,
          "%d held" % held_voices())
    one.send(bytes([0xB0, 0x7B, 0x00]))

    more = []
    try:
        while len(more) < places - 2:
            more.append(WebSocket(args.host))
        check("every free place opens at once", True, "%d panels" % places)
    except Refused:
        check("every free place opens at once", False,
              "%d of %d" % (2 + len(more), places))
    try:
        WebSocket(args.host).close()
        check("one more is refused", False)
    except Refused:
        check("one more is refused", True)

    more[-1].send(bytes(2000))
    ended = more[-1].frames(2.0)
    check("a frame too long for a panel closes its connection",
          bool(ended) and ended[-1][1] is None)
    more.pop().socket.close()
    time.sleep(0.3)
    try:
        more.append(WebSocket(args.host))
        check("and its place is free again", True)
    except Refused:
        check("and its place is free again", False)

    # The page beside the port: its files while one panel sweeps and
    # another asks for the state, over and over.
    busy = threading.Event()
    busy.set()

    def sweep_on():
        value = 0
        while busy.is_set():
            one.send(bytes([0xB0, RESONANCE, 20 + value % 100]))
            value += 1
            time.sleep(0.02)

    def ask_on():
        while busy.is_set():
            two.send(STATE_REQUEST)
            two.bytes(0.4)

    traffic = [threading.Thread(target=sweep_on),
               threading.Thread(target=ask_on)]
    for thread in traffic:
        thread.start()
    time.sleep(0.5)
    files = ("", "panel.css", "panel.js")
    whole = 0
    for _ in range(6):
        whole += sum(fetch(args.host, name) for name in files)
        time.sleep(0.5)
    busy.clear()
    for thread in traffic:
        thread.join()
    two.bytes(0.5)
    check("the page's files arrive whole beside two busy panels",
          whole == 6 * len(files), "%d of %d" % (whole, 6 * len(files)))

    one.send(bytes([0x90, 0x3C, 0x40]))
    time.sleep(0.4)
    check("the port plays on after all that", held_voices() == 1,
          "%d held" % held_voices())
    one.send(bytes([0xB0, 0x7B, 0x00]))
    one.send(bytes([0xB0, RESONANCE, resonance]))  # as it was found

    for panel in [one, two] + more:
        panel.close()
    time.sleep(0.5)
    again = []
    try:
        for _ in range(places):
            again.append(WebSocket(args.host))
        check("closed panels leave their places free", True, "%d" % places)
    except Refused:
        check("closed panels leave their places free", False,
              "%d of %d" % (len(again), places))
    for panel in again:
        panel.close()
    time.sleep(0.5)
    check("the web server answers after they have all said goodbye at once",
          fetch(args.host, "panel.css"), "%d panels" % places)

    print("\n=== %d failed ===" % fails)
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
