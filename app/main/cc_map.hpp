// cc_map.hpp — the CC schema (docs/midi_schema.md) as one table that reads both ways
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// Every CC that edits the preset, and the four of a channel's strip, which
// no preset holds (channel_strip.hpp), is one entry here, with its law in both
// directions: a controller's value into the preset's field, in the field's
// own unit (apply), and the field back into the value a controller would
// show (dump). The second
// direction is parameter feedback: the synth tells the surfaces its
// state as the CCs they already speak, so a Program Change moves their knobs.
// Built for the host too: the test round-trips every value of every CC.
//
// Two CCs make one field twice over: the cutoff's coarse and fine (CC 74 and
// 106, the MIDI pairing) and each LFO's depth, Coarse and Fine (CC 77/115,
// 110/116). The knobs' last positions are kept beside the preset (Knobs), so
// moving one knob keeps the other's part; a loaded preset implies them. The
// wheel's amount (CC 9) is one knob whose unit is its destination's, and its
// position is kept the same way: a change of what the wheel moves works the
// amount out again from where the knob stands.
//
// A knob has 128 positions and a field is a float, so a field a file or
// another surface set reads back as the value whose law lands nearest it, the
// field's own value when one does: applying what dump() says gives a preset
// the knobs made back exactly, which is what the test checks.
#pragma once

#include <cstdint>
#include <optional>

#include "channel_strip.hpp"
#include "preset.h"

namespace cc_map {

// An LFO's depth knobs. Unknown until one is moved or the preset is read back.
struct DepthKnobs {
    uint8_t coarse = 0;
    uint8_t fine   = 0;
    bool known     = false;
};

// The knob positions that are not preset fields.
struct Knobs {
    uint8_t cutoff_msb = 60; // CC 74: the note the filter sits on
    uint8_t cutoff_lsb = 0;  // CC 106: the 128ths of a semitone above it
    DepthKnobs lfo_depth[PRESET_NUM_LFO];
    // CC 9: none until it is moved or the preset is read back.
    std::optional<uint8_t> wheel_amount;
    // CC 68: the mode the legato switch returns to when it goes off.
    play_mode_t legato_return = PLAY_POLY;
};

// A CC into the preset and the knobs. False when it is not a preset CC: the
// wheel itself, the pedal, RPN and panic are the caller's.
bool apply(preset_t &preset, Knobs &knobs, uint8_t cc, uint8_t value);

// The knobs a preset implies: the cutoff pair from its cutoff, each LFO's
// depth knobs from its depth and destination, the wheel's amount knob from
// its amount and what it moves.
Knobs knobs_of(const preset_t &preset);

// Every preset CC once, with the value that reads the preset back. Coarse
// before fine; a destination before the depth or the amount it scales; the
// bend range as its RPN sequence (CC 101, 100, 6, then the null select).
using Emit = void (*)(uint8_t cc, uint8_t value, void *user);
void dump(const preset_t &preset, const Knobs &knobs, Emit emit, void *user);

// The messages a dump emits, the same number whatever the preset.
inline constexpr int dump_messages = 54;

// The CCs of a channel's strip, which are no preset's: the volume (7), the
// pan (10) and the two effects sends (91, 93). A CC into the strip, false
// when it is not one of them; and the strip back as its CCs.
bool apply(ChannelStrip &strip, uint8_t cc, uint8_t value);
void dump(const ChannelStrip &strip, Emit emit, void *user);
inline constexpr int strip_messages = 4;

} // namespace cc_map
