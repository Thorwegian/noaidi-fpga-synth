// library.hpp — the banks of presets: loading a program, and telling a
// surface what the banks and their programs are called
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// docs/storage_format.md "Banks" and docs/midi_schema.md "The library".
// Everything here reads banks.toml, tens of milliseconds from the flash, so
// it runs on a task of its own, below the voice task: a caller only posts
// its request. On the voice task those reads held every note-off behind
// them while the event bus dropped what the queue could not take: a stuck
// note on a preset change under held keys.
//
//   - A Program Change loads the preset that the channel's bank has at that
//     program, or the init sound where the row is empty, and hands it to
//     the voice task (voice_alloc.h), which applies it between two MIDI
//     events. Of a storm of changes only the last is loaded.
//   - A surface's banks request and programs request (library_core.hpp) are
//     answered to that surface alone.
//   - When it starts, the task takes in what was changed in the storage by
//     hand (bank_edit.hpp, scan).

#pragma once

#include <cstdint>
#include <span>

namespace library {

// The queue and the task. After storage_init() and voice_alloc_init().
void init();

// A Program Change on `channel` (0..15), whose bank was `bank` at that
// moment, came through `source` (a midi_source_t). Never blocks.
void program_change(int bank, uint8_t program, uint8_t channel, uint8_t source);

// A SysEx frame's payload (the bytes between F0 and F7) from `source`.
// False if it is none of the library's requests; otherwise it is taken.
// Never blocks.
bool received(std::span<const uint8_t> payload, uint8_t source);

// listener, if set, is called from the library's task after each Program
// Change that loads a sound: with the preset's path, or with nullptr where
// the row was empty and the init sound was loaded.
void set_preset_listener(void (*listener)(const char *path));

} // namespace library
