// midi_clock_test.cpp — the tempo clock's state, driven by tick times
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
//   1. the defaults: internal 120 BPM, external not alive
//   2. 24 ticks at 120 BPM in external mode: measured 120
//   3. another tempo (90): measured follows after one quarter of ticks
//   4. ticks stop for longer than the timeout: fall back to the internal BPM
//   5. ticks come back: external again, the gap does not poison the window
//   6. Start/Continue/Stop drive the running flag
//------------------------------------------------------------------------
#include <cmath>
#include <cstdio>

#include "midi_clock_core.hpp"

using midi_clock::Clock;

namespace {

int errors = 0;

void check(bool ok, const char *what) {
    if (!ok) {
        std::printf("FAIL: %s\n", what);
        errors++;
    } else {
        std::printf("ok: %s\n", what);
    }
}

bool near(float a, float b) {
    return std::fabs(a - b) < 0.05f;
}

// One quarter note of ticks at the given tempo, starting after `from_us`;
// returns the time of the last tick.
midi_clock::Microseconds feed_quarter(Clock &c, float bpm,
                                      midi_clock::Microseconds from_us) {
    const auto period = static_cast<midi_clock::Microseconds>(
            60'000'000.0
            / (static_cast<double>(bpm) * Clock::ticks_per_quarter));
    midi_clock::Microseconds now = from_us;
    for (uint32_t i = 0; i < Clock::ticks_per_quarter; i++) {
        now += period;
        c.feed(0xF8, now);
    }
    return now;
}

} // namespace

int main() {
    Clock c;
    check(near(c.bpm(0), 120.0f), "default tempo is the internal 120 BPM");
    check(!c.external_alive(0) && !c.using_external(0),
          "no tick has arrived: external is not alive");

    c.source = midi_clock::Source::external;
    check(near(c.bpm(0), 120.0f),
          "external asked for, no ticks yet: internal BPM");

    // 2. a quarter note of ticks at 120 BPM, after a first tick at t=0
    c.feed(0xF8, 0);
    midi_clock::Microseconds last = feed_quarter(c, 120.0f, 0);
    check(near(c.measured_bpm, 120.0f), "24 ticks at 120 BPM measure 120");
    check(c.using_external(last),
          "external drives the tempo while ticks arrive");
    check(near(c.bpm(last), 120.0f), "bpm is the measured external tempo");

    // 3. the tempo moves to 90
    last = feed_quarter(c, 90.0f, last);
    check(near(c.bpm(last), 90.0f), "24 ticks at 90 BPM measure 90");

    // 4. the ticks stop: after the timeout the internal BPM is back
    c.internal_bpm   = 100.0f;
    const auto later = last + Clock::external_timeout_us + 1;
    check(!c.using_external(later), "silence past the timeout drops external");
    check(near(c.bpm(later), 100.0f), "the fallback tempo is the internal BPM");

    // 5. ticks return after the gap at 140: the gap is not a period
    c.feed(0xF8, later);
    last = feed_quarter(c, 140.0f, later);
    check(near(c.bpm(last), 140.0f), "after a gap the window starts over: 140");

    // 6. Start/Continue/Stop
    c.feed(0xFA, last + 1);
    check(c.running, "Start sets running");
    c.feed(0xFC, last + 2);
    check(!c.running, "Stop clears running");
    c.feed(0xFB, last + 3);
    check(c.running, "Continue sets running");
    c.feed(0xFE, last + 4); // active sensing changes nothing
    check(c.running, "active sensing leaves the clock alone");

    std::printf("\n");
    if (errors == 0) {
        std::printf("midi clock: ALL PASS\n");
        return 0;
    }
    std::printf("%d FAILURE(S)\n", errors);
    return 1;
}
