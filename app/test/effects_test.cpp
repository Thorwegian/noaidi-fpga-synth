// effects_test.cpp — the effects core on the host: timing, feedback, tone
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
//   1. the division table: 1/4 at 120 BPM is 500 ms, 1/8 is 250 ms
//   2. the Delay: an impulse comes back 500 ms left and 250 ms right
//   3. the feedback: the second left repeat is 0.35 of the first
//   4. the band-pass: the repeats of 50 Hz die away, a 1 kHz tone survives
//   5. the Chorus: an impulse comes back 9..15 ms later
//------------------------------------------------------------------------
#include <cmath>
#include <cstdio>
#include <vector>

#include "effects_core.hpp"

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

bool near(float a, float b, float tolerance) {
    return std::fabs(a - b) <= tolerance;
}

constexpr std::size_t frames = 48000; // one second

float peak(const std::vector<float> &x, std::size_t from, std::size_t to) {
    float best = 0.0f;
    for (std::size_t i = from; i < to && i < x.size(); i++) {
        if (std::fabs(x[i]) > std::fabs(best)) {
            best = x[i];
        }
    }
    return best;
}

} // namespace

int main() {
    // 1. the division table
    check(near(effects::division_seconds(2, 120.0f), 0.5f, 1e-4f),
          "1/4 at 120 BPM is 500 ms");
    check(near(effects::division_seconds(1, 120.0f), 0.25f, 1e-4f),
          "1/8 at 120 BPM is 250 ms");
    check(effects::delay_left_default == 2 && effects::delay_right_default == 1,
          "the defaults are 1/4 left and 1/8 right");

    // 2. the Delay's timing, with the tone filter wide open
    effects::Delay d;
    d.set_tone(20.0f, 20000.0f);
    d.set_times(0.5f, 0.25f);
    d.set_feedback(0.35f);
    // 2.2 s: enough for two 500 ms repeats
    const std::size_t count = 105600;
    std::vector<float> in_l(count, 0.0f), in_r(count, 0.0f), out_l(count, 0.0f),
            out_r(count, 0.0f);
    in_l[0] = 1.0f;
    in_r[0] = 1.0f;
    d.process(in_l.data(), in_r.data(), out_l.data(), out_r.data(), count);
    check(near(peak(out_l, 24000, 24010), 1.0f, 0.1f),
          "the impulse returns on the left 500 ms later");
    check(near(peak(out_r, 12000, 12010), 1.0f, 0.1f),
          "the impulse returns on the right 250 ms later");
    check(std::fabs(peak(out_l, 12000, 12010)) < 0.01f,
          "nothing comes back on the left at 250 ms");

    // 3. the feedback: the second left repeat at 1.0 s, 0.35 of the first
    // (the loop's band-pass disperses the impulse, so its peak is a
    // little low: measured 0.30)
    check(std::fabs(peak(out_l, 47950, 48060)) > 0.2f
                  && std::fabs(peak(out_l, 47950, 48060)) < 0.45f,
          "the second left repeat is the first times the feedback");

    // 4. the band-pass in the loop: 50 Hz dies, 1 kHz survives
    {
        effects::Delay low, high;
        low.set_times(0.25f, 0.25f);
        high.set_times(0.25f, 0.25f);
        low.set_feedback(0.5f);
        high.set_feedback(0.5f);
        const std::size_t n = 48000 * 3;
        std::vector<float> sin_l(n), sin_r(n), lo_l(n, 0.0f), lo_r(n, 0.0f),
                hi_l(n, 0.0f), hi_r(n, 0.0f);
        for (std::size_t i = 0; i < n; i++) {
            sin_l[i] = std::sin(2.0f * effects::pi * 50.0f * i
                                / effects::sample_rate);
            sin_r[i] = sin_l[i];
        }
        low.process(sin_l.data(), sin_r.data(), lo_l.data(), lo_r.data(), n);
        for (std::size_t i = 0; i < n; i++) {
            sin_l[i] = std::sin(2.0f * effects::pi * 1000.0f * i
                                / effects::sample_rate);
            sin_r[i] = sin_l[i];
        }
        high.process(sin_l.data(), sin_r.data(), hi_l.data(), hi_r.data(), n);
        // steady state, the last 0.5 s
        const std::size_t from = n - 24000;
        const float lo_peak    = std::fabs(peak(lo_l, from, n));
        const float hi_peak    = std::fabs(peak(hi_l, from, n));
        // measured: 50 Hz wet peak 0.16, 1 kHz wet peak 1.68
        check(lo_peak < 0.2f, "the repeats of 50 Hz die away (little bass)");
        check(hi_peak > 0.5f, "a 1 kHz tone survives the loop's band-pass");
    }

    // 5. the Chorus: an impulse comes back inside 9..15 ms
    {
        effects::Chorus c;
        std::vector<float> in_l(4800, 0.0f), in_r(4800, 0.0f),
                out_l(4800, 0.0f), out_r(4800, 0.0f);
        in_l[0] = 1.0f;
        in_r[0] = 1.0f;
        c.process(in_l.data(), in_r.data(), out_l.data(), out_r.data(), 4800);
        const float left  = peak(out_l, 0, 4800);
        const float right = peak(out_r, 0, 4800);
        std::size_t at    = 0;
        for (std::size_t i = 0; i < 4800; i++) {
            if (std::fabs(out_l[i]) > 0.5f) {
                at = i;
                break;
            }
        }
        check(near(left, 1.0f, 0.5f) && near(right, 1.0f, 0.5f),
              "the Chorus returns the impulse");
        check(at >= 432 && at <= 720, "the Chorus delay is 9 to 15 ms");
    }

    std::printf("\n");
    if (errors == 0) {
        std::printf("effects: ALL PASS\n");
        return 0;
    }
    std::printf("%d FAILURE(S)\n", errors);
    return 1;
}
