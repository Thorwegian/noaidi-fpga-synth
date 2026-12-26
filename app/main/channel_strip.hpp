// channel_strip.hpp — what a channel's strip on the mixer sets
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// A channel's level in the mix, its place between the two sides and what it
// sends to the effects. These are the performance's, not a sound's: no
// preset holds them, and a preset loaded into a channel leaves them as they
// stand. The sound's own level is the preset's gain (preset.h).

#pragma once

#include <array>
#include <limits>

#include "preset.h"

struct ChannelStrip {
    float volume = 0.0f; // dB, 0 is unity; −infinity is off
    float pan    = 0.0f; // percent: −100 is left, +100 right
    // each effects send's level in dB under the channel's own, after its
    // volume and pan: 0 is all of it; −infinity is off, where it starts
    std::array<float, PRESET_NUM_SENDS> send = [] {
        std::array<float, PRESET_NUM_SENDS> off;
        off.fill(-std::numeric_limits<float>::infinity());
        return off;
    }();
};
