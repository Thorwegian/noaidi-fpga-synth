#!/usr/bin/env python3
# Copyright © 2026 Thor H. Linløkken <thj@thj.no>
# License: CERN-OHL-S v2
"""Copy the synth's storage partition to and from a folder.

    storage_image.py read   <folder>          synth -> folder (over serial)
    storage_image.py write  <folder>          folder -> synth
    storage_image.py pack   <folder> <image>  folder -> image file
    storage_image.py unpack <image>  <folder> image file -> folder

Every command replaces its destination: write and pack replace the
whole partition, read and unpack replace the folder. A folder is only
replaced when it is empty or holds a storage copy (system.toml or
Presets at its top), so a mistyped path cannot wipe unrelated files.

read and write talk to the ESP32 through ESP-IDF's parttool; set ESPPORT
to pick the serial port, otherwise esptool finds it, and ESPBAUD for
another speed than 460800 baud.

The partition (docs/storage_format.md) is LittleFS. Its image is built
and read by littlefs_image.cpp, which runs the firmware's own copy of the
library (the esp_littlefs component the build fetches) against a RAM
disk, with the component's settings from the app's sdkconfig. This script
compiles it on each use.

ESP-IDF's location and its Python, and the component, come from the
firmware build (app/build, app/managed_components), so run "make fw" once
first; $IDF_PATH overrides ESP-IDF's location. Any Python 3 runs this
script; $CC and $CXX pick the compilers.
"""

import json
import os
import re
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
PARTITIONS = os.path.join(REPO, 'app', 'partitions.csv')
SDKCONFIG = os.path.join(REPO, 'app', 'sdkconfig')
BUILD = os.path.join(REPO, 'app', 'build')
LITTLEFS = os.path.join(REPO, 'app', 'managed_components',
                        'joltwallet__littlefs', 'src', 'littlefs')

# What esp_littlefs_init() makes the file system's geometry of.
GEOMETRY = ('CONFIG_LITTLEFS_READ_SIZE', 'CONFIG_LITTLEFS_WRITE_SIZE',
            'CONFIG_LITTLEFS_CACHE_SIZE', 'CONFIG_LITTLEFS_LOOKAHEAD_SIZE',
            'CONFIG_LITTLEFS_BLOCK_CYCLES')


def partition_size(name='storage'):
    with open(PARTITIONS) as f:
        for line in f:
            fields = [x.strip() for x in line.split('#')[0].split(',')]
            if fields[0] == name:
                return int(fields[4], 0)
    sys.exit(f'storage_image: no "{name}" partition in {PARTITIONS}')


def sdkconfig_values():
    values = {}
    with open(SDKCONFIG) as f:
        for line in f:
            m = re.match(r'(CONFIG_\w+)=(.*)', line.strip())
            if m:
                v = m.group(2)
                values[m.group(1)] = '1' if v == 'y' else v
    return values


def idf_path():
    """$IDF_PATH, else the ESP-IDF the firmware was last built with."""
    if os.environ.get('IDF_PATH'):
        return os.environ['IDF_PATH']
    try:
        with open(os.path.join(BUILD, 'project_description.json')) as f:
            return json.load(f)['idf_path']
    except (OSError, KeyError, ValueError):
        sys.exit('storage_image: ESP-IDF not found; build the firmware first '
                 '(make fw) or set IDF_PATH')


def idf_python():
    """The ESP-IDF Python the firmware was last built with (it has esptool)."""
    try:
        with open(os.path.join(BUILD, 'CMakeCache.txt')) as f:
            for line in f:
                m = re.match(r'PYTHON(?::\w+)?=(.+)', line.strip())
                if m:
                    return m.group(1)
    except OSError:
        pass
    sys.exit('storage_image: ESP-IDF Python not found; build the firmware '
             'first (make fw)')


def parttool(*args):
    cmd = [idf_python(), os.path.join(idf_path(), 'components', 'partition_table',
                                      'parttool.py')]
    if os.environ.get('ESPPORT'):
        cmd += ['--port', os.environ['ESPPORT']]
    # idf.py's own default for a flash. Left to esptool it is 115200 baud,
    # at which the partition takes five minutes each way.
    cmd += ['--baud', os.environ.get('ESPBAUD', '460800')]
    subprocess.run(cmd + list(args), check=True)


def build_littlefs_image(workdir):
    if not os.path.isfile(os.path.join(LITTLEFS, 'lfs.c')):
        sys.exit(f'storage_image: no LittleFS sources in {LITTLEFS}; build '
                 'the firmware first (make fw)')
    cfg = sdkconfig_values()
    missing = [name for name in GEOMETRY if name not in cfg]
    if missing:
        sys.exit(f'storage_image: {SDKCONFIG} lacks {", ".join(missing)}; '
                 'build the firmware first (make fw)')
    objects = []
    for name in ('lfs', 'lfs_util'):
        objects.append(os.path.join(workdir, name + '.o'))
        subprocess.run([os.environ.get('CC', 'cc'), '-O2', '-w', '-c',
                        '-o', objects[-1], os.path.join(LITTLEFS, name + '.c')],
                       check=True)
    exe = os.path.join(workdir, 'littlefs_image')
    subprocess.run([os.environ.get('CXX', 'c++'), '-std=c++20', '-O2', '-Wall',
                    '-Wextra', '-I', LITTLEFS]
                   + [f'-D{name}={cfg[name]}' for name in GEOMETRY]
                   + ['-o', exe, os.path.join(HERE, 'littlefs_image.cpp')]
                   + objects, check=True)
    return exe


# ── pack ───────────────────────────────────────────────────────────────

def pack(folder, image):
    size = partition_size()
    with tempfile.TemporaryDirectory() as work:
        exe = build_littlefs_image(work)
        subprocess.run([exe, 'pack', image, str(size), folder], check=True)
    print(f'{image}: {folder} packed into {size} bytes')


# ── unpack ─────────────────────────────────────────────────────────────

def replaceable(folder):
    """Missing, empty, or a previous storage copy."""
    if not os.path.exists(folder):
        return True
    if not os.path.isdir(folder):
        return False
    entries = os.listdir(folder)
    return not entries or 'system.toml' in entries or 'Presets' in entries


def unpack(image, folder):
    if not replaceable(folder):
        sys.exit(f'storage_image: {folder} is not empty and holds no storage copy '
                 '(system.toml or Presets); not replacing it')
    with tempfile.TemporaryDirectory() as work:
        exe = build_littlefs_image(work)
        out = os.path.join(work, 'out')
        subprocess.run([exe, 'unpack', image, out], check=True)
        # Replace, not merge: files deleted on the synth must not survive
        # in the folder.
        if os.path.exists(folder):
            shutil.rmtree(folder)
        shutil.move(out, folder)
    print(f'{folder}: replaced with the contents of {image}')


# ── read / write: the synth over serial ──────────────────────────────

def read(folder):
    if not replaceable(folder):
        sys.exit(f'storage_image: {folder} is not empty and holds no storage copy '
                 '(system.toml or Presets); not replacing it')
    with tempfile.TemporaryDirectory() as work:
        image = os.path.join(work, 'storage.img')
        parttool('read_partition', '--partition-name', 'storage', '--output', image)
        unpack(image, folder)


def write(folder):
    with tempfile.TemporaryDirectory() as work:
        image = os.path.join(work, 'storage.img')
        pack(folder, image)
        parttool('write_partition', '--partition-name', 'storage', '--input', image)


def main():
    args = sys.argv[1:]
    if len(args) == 3 and args[0] == 'pack':
        pack(args[1], args[2])
    elif len(args) == 3 and args[0] == 'unpack':
        unpack(args[1], args[2])
    elif len(args) == 2 and args[0] == 'read':
        read(args[1])
    elif len(args) == 2 and args[0] == 'write':
        write(args[1])
    else:
        sys.exit(__doc__)


if __name__ == '__main__':
    main()
