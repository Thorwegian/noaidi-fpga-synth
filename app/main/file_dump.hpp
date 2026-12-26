// file_dump.hpp — files to and from the storage over MIDI
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// MIDI's File Dump (file_dump_core.hpp has the protocol) between the
// storage and whatever is at the other end of a MIDI port: a file is asked
// for by its path and comes in checked packets, and a file that is sent is
// stored when all of it has come. One transfer at a time, in a task of its
// own, since a file is read and written at the flash's pace.
//
// A path is from the storage's root, and every file there may be read and
// written: nothing of the storage is kept from MIDI, and a file is a file,
// a preset or not. What a name may be is the file system's to say.

#pragma once

#include <cstdint>
#include <span>

namespace file_dump {

// The queue and the task. After the storage is mounted and the MIDI outputs
// exist.
void init();

// A SysEx frame's payload (the bytes between F0 and F7) that came through
// `source` (a midi_source_t). True when it is a message of File Dump's, a
// handshake among them, and so nobody else's; the task has it then.
bool received(std::span<const uint8_t> payload, uint8_t source);

} // namespace file_dump
