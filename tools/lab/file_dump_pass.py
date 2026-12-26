#!/usr/bin/env python3
# Copyright © 2026 Thor H. Linløkken <thj@thj.no>
# License: CERN-OHL-S v2
"""file_dump_pass.py -- files to and from the synth's storage, on the board.

What a librarian or a developer's tool does with MIDI's File Dump
(file_dump.py), and what the synth must refuse: files are read and compared
with the repository's, a preset is written and read back, a packet is spoilt
on the way, a file that is no preset is written beside the presets and one
at the storage's root, and every name the storage's rule refuses is tried.
What it writes goes in a folder of its own under Presets/User and in one
file at the root, which the console removes at the end.

Requires the synth's socket marked USB cabled and the console's serial port
free; the storage as the repository has it (make fw-storage-write).
    file_dump_pass.py [--websocket 10.98.76.54] [--port hw:0,0,0]

Exit code 0 when the whole pass holds.
"""
import argparse
import os
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import file_dump  # noqa: E402
from file_dump import Failed, get, put  # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))
BOARD = os.path.join(HERE, "board.py")
STORAGE = os.path.join(HERE, "..", "..", "app", "storage")
FOLDER = "Presets/User/File Dump Pass"
POLYSYNTH = "Presets/Factory/Keys/Polysynth.toml"


def console(*commands):
    result = subprocess.run([sys.executable, BOARD, *commands],
                            capture_output=True, text=True)
    return result.stdout


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--port", help="the synth's rawmidi port (hw:C,D,S)")
    parser.add_argument("--websocket", metavar="HOST",
                        help="over the panel's WebSocket port instead")
    args = parser.parse_args()
    port = (file_dump.WebSocketMidi(args.websocket) if args.websocket
            else file_dump.UsbMidi(args.port))

    fails = 0

    def check(what, ok, detail=""):
        nonlocal fails
        fails += 0 if ok else 1
        print(f"{'OK  ' if ok else 'FAIL'} {what}" + (f"   {detail}" if detail else ""),
              flush=True)

    def repository(path):
        with open(os.path.join(STORAGE, path), "rb") as source:
            return source.read()

    def refused(action, *arguments, **options):
        """Whether the synth turns the transfer down, and why it says so."""
        try:
            action(port, *arguments, **options)
        except Failed as failure:
            return True, str(failure)
        return False, "it went through"

    # ---- reading ---------------------------------------------------------
    for path in ("banks.toml", POLYSYNTH, "Web/panel.js"):
        began = time.perf_counter()
        try:
            stored = get(port, path)
        except Failed as failure:
            check(f"{path} is read as the repository has it", False, str(failure))
            continue
        seconds = time.perf_counter() - began
        check(f"{path} is read as the repository has it",
              stored == repository(path),
              f"{len(stored)} bytes in {seconds:.2f} s, "
              f"{len(stored) / seconds / 1000:.1f} kB/s")

    for path, why in (("Presets/User/No Such Preset.toml", "a file that is not there"),
                      ("Presets", "a folder"),
                      ("../banks.toml", "a path out of the storage"),
                      ("Presets/../banks.toml", "a path with a step back")):
        check(f"{why} is not given", *refused(get, path))

    # ---- writing ---------------------------------------------------------
    preset = repository(POLYSYNTH)
    other = preset + b"# another\n"
    named = f"{FOLDER}/Bl\u00e5 is 100%.toml"
    plain = f"{FOLDER}/Arctic.toml"

    def written(what, path, stored, **options):
        try:
            began = time.perf_counter()
            sent = put(port, path, stored, **options)
            seconds = time.perf_counter() - began
            back = get(port, path)
        except Failed as failure:
            check(what, False, str(failure))
            return 0
        check(what, back == stored,
              f"{len(stored)} bytes in {sent} packets, {seconds:.2f} s")
        return sent

    written("a preset is written into a folder that was not there, and reads "
            "back the same", plain, preset)
    written("a name outside ASCII, with a per cent sign in it", named, preset)
    written("another text under the name takes its place", plain, other)
    whole = written("written again, it is the same file", plain, preset)
    mended = written("a packet spoilt on the way is sent again, and the file "
                     "is whole", plain, preset, spoil={2})
    check("in one packet more", mended == whole + 1, f"{mended} against {whole}")

    check("the same packet spoilt three times ends the transfer",
          *refused(put, plain, other, spoil={2, 3, 4}))
    try:
        check("and the preset that was there stays", get(port, plain) == preset)
    except Failed as failure:
        check("and the preset that was there stays", False, str(failure))

    note = b"not a preset\n"
    aside = f"{FOLDER}/note.txt"
    at_root = "File Dump Pass.txt"
    written("a file that is no preset is written beside the presets", aside, note)
    written("and one at the storage's root", at_root, note)

    for path, why in (
            ("Presets", "a folder's name"),
            (f"{FOLDER}/what?.toml", "a name with a question mark"),
            (f"{FOLDER}/../../Factory/x.toml", "a path with a step back"),
            (f"{FOLDER}/trailing .toml", "a name that ends with a space"),
            (f"{FOLDER}/{'a' * 65}.toml", "a name of 65 characters"),
            (f"{FOLDER}/arctic.toml", "a name a letter case from another's")):
        check(f"{why} is not taken", *refused(put, path, preset))
    check("a file longer than a transfer carries is refused at its header",
          *refused(put, f"{FOLDER}/Long.toml", preset, promised=(1 << 20) + 1))

    # ---- what the synth makes of it --------------------------------------
    loaded = console(f'load "/{plain}"')
    check("the console loads the preset that was written",
          "loaded" in loaded, loaded.strip().splitlines()[-1] if loaded.strip() else "")

    removed = console(f'rm "/{plain}"', f'rm "/{named}"', f'rm "/{aside}"',
                      f'rm "/{at_root}"', f'rmdir "/{FOLDER}"',
                      f"load /{POLYSYNTH}")
    check("what was written is removed again",
          all(refused(get, path)[0] for path in (plain, named, aside, at_root)),
          " | ".join(removed.strip().splitlines()[-4:]))

    port.close()
    print(f"=== {fails} failed ===")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
