// lfo.hpp — an LFO's rate and its delay as the CSP program wants them
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// The LFO (sound_engine.cpp) adds a dword step to a dword phase once a pass
// (24 kHz, #268); a cycle is the phase's whole 36-bit range. A voice's fade
// for an LFO rises by a dword step a pass, from nothing at its note on to
// 1.0 when the LFO's delay has passed; the voice takes the LFO by its
// square.

#pragma once

#include <cstdint>

#include "csp.hpp"

namespace csp {

// The raw dword step of an LFO at this many cycles a second, to the nearest.
constexpr int64_t lfo_rate(float hertz) {
    const double cycles_a_pass = static_cast<double>(hertz) / pass_rate;
    return static_cast<int64_t>(
            cycles_a_pass * static_cast<double>(int64_t{1} << dword_bits)
            + 0.5);
}

// The raw dword step of a fade that takes this many seconds from nothing to
// 1.0, to the nearest. A delay shorter than a pass is all of it at once.
constexpr int64_t fade_step(float seconds) {
    const double passes = static_cast<double>(seconds) * pass_rate;
    const double step   = passes > 1.0 ? 1.0 / passes : 1.0;
    return static_cast<int64_t>(
            step * static_cast<double>(int64_t{1} << wide_fraction_bits) + 0.5);
}

} // namespace csp
