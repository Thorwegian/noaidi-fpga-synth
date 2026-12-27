// save_sound.hpp — a storage write's hold on the save sound
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// A write to the flash stops the bus task, and the return would repeat its
// last 64 frames as a zip. The return carries a soft tone over the write
// instead, and the USB sound card's capture is silent for as long
// (save_sound_core.hpp). This is how a writer asks for it.
//
// Whatever writes the storage holds a Hold while it does: the bank edits
// (library.cpp), a file that comes by File Dump (file_dump.cpp), and the
// console's save, rm, mkdir and rmdir (cli.cpp). One deed is one Hold,
// however many files it writes, so that it is one sound.

#pragma once

namespace save_sound {

// While one lives, the return carries the tone and the effects stand
// still. Its constructor waits until the tone stands in the whole of the
// return's ring: 25 ms from rest, 145 ms while a computer records over
// USB, and at most `wait_ms`. The tone is not there while the bus does
// not move, and the write goes ahead without it. A Hold taken before the
// bus is up (listen()) asks for nothing: what is written while the synth
// starts has no sound.
class Hold {
public:
    static constexpr unsigned wait_ms = 200;

    Hold();
    ~Hold();
    Hold(const Hold &)            = delete;
    Hold &operator=(const Hold &) = delete;

private:
    bool sounding_;
};

// For the bus task (tdm_link.cpp). The bus is up: a Hold sounds from here
// on.
void listen();
// Whether a Hold lives.
bool wanted();
// Tells the waiting Holds whether the tone stands.
void stands(bool standing);

} // namespace save_sound
