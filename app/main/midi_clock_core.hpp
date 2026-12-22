// midi_clock_core.hpp — the tempo clock's state, pure and host-testable
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// One tempo for the firmware: the internal BPM, or MIDI clock (F8, 24
// ticks a quarter note) from any input. In external mode the tempo is the
// mean of the last quarter note of ticks; when the ticks stop for longer
// than the timeout the clock falls back to the internal BPM on its own,
// and locks to the ticks again when they come back.
#pragma once

#include <cstdint>

namespace midi_clock {

using Microseconds = uint64_t;

enum class Source : uint8_t { internal = 0, external = 1 };

struct Clock {
    static constexpr uint32_t ticks_per_quarter = 24; // MIDI clock's 24 PPQN
    static constexpr Microseconds external_timeout_us =
            1'500'000; // silence: fall back

    static constexpr float min_bpm   = 20.0f;
    static constexpr float max_bpm   = 300.0f;
    static constexpr float start_bpm = 120.0f;

    Source source      = Source::internal;
    float internal_bpm = start_bpm;
    float measured_bpm =
            0.0f; // from the last full window of ticks; 0 until one has filled

    bool have_tick             = false;
    Microseconds last_tick_us  = 0;
    Microseconds period_sum_us = 0;
    uint32_t period_count      = 0;

    bool running = false; // Start/Continue seen, Stop not since

    // One System Real-Time byte (F8, FA, FB, FC, ...) seen at now_us.
    void feed(uint8_t status, Microseconds now_us) {
        switch (status) {
        case 0xF8: // clock tick
            if (have_tick && now_us > last_tick_us
                && now_us - last_tick_us <= external_timeout_us) {
                period_sum_us += now_us - last_tick_us;
                period_count += 1;
                if (period_count == ticks_per_quarter) {
                    // One quarter note is period_sum_us long.
                    measured_bpm =
                            60'000'000.0f / static_cast<float>(period_sum_us);
                    period_sum_us = 0;
                    period_count  = 0;
                }
            } else {
                // First tick, or after a gap: the window starts over.
                period_sum_us = 0;
                period_count  = 0;
            }
            have_tick    = true;
            last_tick_us = now_us;
            break;
        case 0xFA: // Start
        case 0xFB: // Continue
            running = true;
            break;
        case 0xFC: // Stop
            running = false;
            break;
        default:
            break;
        }
    }

    bool external_alive(Microseconds now_us) const {
        return have_tick && now_us >= last_tick_us
               && now_us - last_tick_us <= external_timeout_us;
    }

    // True when the scene asked for external and the ticks are arriving.
    bool using_external(Microseconds now_us) const {
        return source == Source::external && external_alive(now_us);
    }

    // The tempo in use now.
    float bpm(Microseconds now_us) const {
        if (using_external(now_us) && measured_bpm > 0.0f) {
            return measured_bpm;
        }
        return internal_bpm;
    }
};

} // namespace midi_clock
