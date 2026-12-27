#!/usr/bin/env python3
# Copyright © 2026 Thor H. Linløkken <thj@thj.no>
# License: CERN-OHL-S v2
"""websocket_goodbye_pass.py -- what the synth's server does when panels say
goodbye, as a page that reloads does: the old page's close frame arrives
while the new page's files are being asked for.

    websocket_goodbye_pass.py [--host 10.98.76.54] [--rounds 20]

Requires the synth's socket marked USB cabled to this computer. Plays no
note and writes nothing. It runs in the places of the WebSocket MIDI port
that are free when it starts, and needs one.

- A file asked for while the server is busy with another arrives whole when
  no panel says goodbye in that time: the control.
- It arrives whole when a panel does. The connection that asks is then the
  next the server accepts after the goodbye, the one a close meant for the
  panel's connection would hit.
- The synth answers a goodbye with a close frame and closes the connection
  itself, also for a panel that does not close its own.
- Every panel saying goodbye at once, ten times over, leaves the server
  answering and every place free.

Exit code 0 when the whole pass holds.
"""
import argparse
import socket
import sys
import time

from websocket_midi_pass import CLOSE, Refused, WebSocket, fetch, free_places

fails = 0


def check(what, ok, detail=""):
    global fails
    fails += not ok
    print("%s %s%s" % ("OK  " if ok else "FAIL", what, "   " + detail if detail else ""))


def ask(host, name):
    """A connection that has asked for a file and not yet read it."""
    link = socket.create_connection((host, 80), timeout=5)
    link.sendall(("GET /%s HTTP/1.1\r\nHost: %s\r\n\r\n" % (name, host)).encode())
    return link


def ending(link):
    """How a file's connection ended: "whole", or what went wrong and after
    how many bytes."""
    got = b""
    try:
        while True:
            data = link.recv(65536)
            if not data:
                break
            got += data
    except OSError as error:
        return "%s after %d bytes" % (type(error).__name__, len(got))
    finally:
        link.close()
    if got.startswith(b"HTTP/1.1 200") and got.endswith(b"0\r\n\r\n"):
        return "whole"
    return "cut short after %d bytes" % len(got)


def files_beside_a_goodbye(host, rounds, goodbye):
    """The endings, other than whole, of panel.js asked for while the server
    is in panel.css's handler, with a panel's close frame sent in that time
    or not."""
    spoilt = []
    for _ in range(rounds):
        panel = WebSocket(host)
        panel.bytes(0.3)
        busy = ask(host, "panel.css")
        time.sleep(0.01)  # the server is in panel.css's handler by now
        if goodbye:
            panel.send(b"\x03\xe9", CLOSE)
        script = ask(host, "panel.js")
        ending(busy)
        how = ending(script)
        if how != "whole":
            spoilt.append(how)
        panel.close()
        time.sleep(0.2)
    return spoilt


def closed_by_the_synth(host):
    """Whether a panel that says goodbye and keeps its socket open gets a
    close frame back and then the end of the connection, and how long the
    end took."""
    panel = WebSocket(host)
    panel.bytes(0.3)
    began = time.perf_counter()
    panel.send(b"\x03\xe9", CLOSE)
    got, ended = panel.buffer, False
    panel.socket.settimeout(2.0)
    try:
        while not ended:
            data = panel.socket.recv(4096)
            ended = data == b""
            got += data
    except OSError:
        pass
    took = (time.perf_counter() - began) * 1000
    panel.socket.close()
    # A close frame with nothing in it, the last thing sent.
    return got.endswith(bytes([0x80 | CLOSE, 0])), ended, took


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--host", default="10.98.76.54")
    parser.add_argument("--rounds", type=int, default=20)
    args = parser.parse_args()

    try:
        places = free_places(args.host)
    except OSError as error:
        raise SystemExit("no WebSocket at ws://%s/midi: %r" % (args.host, error))
    if places < 1:
        raise SystemExit("every place of the port is taken")
    print("%d places are free" % places)

    spoilt = files_beside_a_goodbye(args.host, args.rounds, goodbye=False)
    check("a file asked for while the server is busy arrives whole",
          not spoilt, "%d of %d did not%s" % (
              len(spoilt), args.rounds, ": " + spoilt[0] if spoilt else ""))
    spoilt = files_beside_a_goodbye(args.host, args.rounds, goodbye=True)
    check("and when a panel says goodbye in that time",
          not spoilt, "%d of %d did not%s" % (
              len(spoilt), args.rounds, ": " + spoilt[0] if spoilt else ""))

    answered, ended, took = closed_by_the_synth(args.host)
    check("a goodbye is answered with a close frame", answered)
    check("and the synth closes the connection itself", ended, "%.0f ms" % took)

    opened = True
    for _ in range(10):
        panels = []
        try:
            for _ in range(places):
                panels.append(WebSocket(args.host))
        except Refused:
            opened = False
        for panel in panels:
            panel.send(b"\x03\xe9", CLOSE)
        for panel in panels:
            panel.socket.close()
        time.sleep(0.3)
    check("every place opens again after all said goodbye at once, ten times",
          opened, "%d panels" % places)
    check("the web server answers after that", fetch(args.host, "panel.css"))
    after = free_places(args.host)
    check("and every place is free", after == places, "%d of %d" % (after, places))

    print("\n=== %d failed ===" % fails)
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
