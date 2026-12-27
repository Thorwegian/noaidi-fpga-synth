// limiter_meter_core.hpp — the master limiter's meter, the part that needs
// no chip
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// The meter is the master limiter's gain reduction. The gateware gives the
// gain it applies (DIAG_LIMITER, docs/memory_map.md); the firmware reads it
// sixty times a second (engine_link.cpp) and tells two readers. The
// surfaces that asked for it are sent the gain as it was read, each
// reading that differs from the last (midi_sysex.h, ops 0x60 and 0x61): a
// surface has a logarithm of its own, and draws finer than a column. The
// console's status bar is given the logarithm, in codes of 0.375 dB, a
// column each: the deepest of each three readings, twenty times a second.
//
// Here are the logarithm, the pace, the console's share and the list of
// the surfaces that asked. Nothing here touches the chip, so the host
// tests cover all of it (app/test/limiter_meter_test.cpp).
#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace limiter_meter {

// The limiter's applied gain is linear, UQ0.18: unity is this.
inline constexpr uint32_t unity = 0x40000;

// A code is a sixteenth of an octave of gain reduction, 0.375 dB.
inline constexpr int codes_an_octave = 16;

// The code of no gain at all. A gain of one count is 288 codes, 108 dB.
inline constexpr int codes_silent = 300;

// The gains at which a code gives way to the next within an octave:
// floor(unity × 2^-((j + 0.5) / 16)) for j = 0 … 15. A gain at or under
// the j-th is at least j + 1 codes down.
inline constexpr std::array<uint32_t, codes_an_octave> code_edges = {
        256526, 245650, 235236, 225262, 215712, 206566, 197809, 189422,
        181391, 173701, 166337, 159284, 152531, 146064, 139872, 133942};

// The gain the limiter applies, from the low 19 bits of DIAG_LIMITER:
// unity at the most.
constexpr uint32_t applied_gain(uint32_t word) {
    const uint32_t gain = word & 0x7FFFF;
    return gain < unity ? gain : unity;
}

// A gain's reduction in codes, to the nearest: 16 × log2(unity / gain).
// Whole-number arithmetic: the octaves are a shift, and the sixteenths
// within one a count of the edges passed. (The chip's FPU has no
// logarithm, and this runs sixty times a second.)
constexpr int reduction_codes(uint32_t gain) {
    if (gain >= unity) {
        return 0;
    }
    if (gain == 0) {
        return codes_silent;
    }
    int codes = 0;
    for (; gain < unity / 2; gain <<= 1) {
        codes += codes_an_octave;
    }
    for (const uint32_t edge : code_edges) {
        codes += gain <= edge ? 1 : 0;
    }
    return codes;
}

// The waits between readings, in milliseconds: sixty readings a second,
// three to every fiftieth of a second.
inline constexpr std::array<uint32_t, 3> waits_ms = {17, 17, 16};

// The console's bar is drawn twenty times a second: once for every three
// readings.
inline constexpr int readings_a_column = static_cast<int>(waits_ms.size());

// The deepest of each `Count` readings: what a slower reader is given, so
// that the readings it is not shown cost it no reduction.
template <int Count>
class Deepest {
public:
    // A reading taken in: the deepest of the last `Count`, when this was
    // the last of them.
    constexpr std::optional<int> take(int codes) {
        deepest_ = codes > deepest_ ? codes : deepest_;
        if (++taken_ < Count) {
            return std::nullopt;
        }
        const int found = deepest_;
        deepest_        = 0;
        taken_          = 0;
        return found;
    }

private:
    int deepest_ = 0;
    int taken_   = 0;
};

// The surfaces that asked for the meter, by their sources (a
// midi_source_t each, of which there are fewer than 32). Asked and
// forgotten from the tasks the MIDI inputs run on, read from the meter's.
class Listeners {
public:
    void set(uint8_t source, bool listening) {
        if (listening) {
            sources_.fetch_or(bit(source), std::memory_order_relaxed);
        } else {
            sources_.fetch_and(~bit(source), std::memory_order_relaxed);
        }
    }

    bool has(uint8_t source) const {
        return (sources_.load(std::memory_order_relaxed) & bit(source)) != 0;
    }

    // Each listening source, in the order of their numbers.
    template <typename Visit>
    void each(Visit &&visit) const {
        const uint32_t sources = sources_.load(std::memory_order_relaxed);
        for (uint8_t source = 0; source < 32; ++source) {
            if ((sources & bit(source)) != 0) {
                visit(source);
            }
        }
    }

private:
    static constexpr uint32_t bit(uint8_t source) {
        return source < 32 ? uint32_t{1} << source : 0;
    }

    std::atomic<uint32_t> sources_{0};
};

// The gain as a frame carries it: three septets, the highest first.
constexpr std::array<uint8_t, 3> septets(uint32_t gain) {
    return {static_cast<uint8_t>((gain >> 14) & 0x7F),
            static_cast<uint8_t>((gain >> 7) & 0x7F),
            static_cast<uint8_t>(gain & 0x7F)};
}

} // namespace limiter_meter
