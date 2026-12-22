// reverb_test.cpp — the plate reverb on the host: the tap set, its decay
// and its tone
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
//   1. the tap set: sorted, inside the window, unit energy
//   2. the envelope: the early taps carry more energy than the late ones
//   3. an impulse comes out at the taps' delays and dies away
//   4. the input's band: 50 Hz mostly gone, 1 kHz through
//------------------------------------------------------------------------
#include <cmath>
#include <cstdio>
#include <vector>

#include "reverb_core.hpp"
#include "effects_state.hpp"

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

} // namespace

int main() {
    effects::Reverb rv;
    const float window = effects::Reverb::default_decay * effects::sample_rate;

    // 1. the tap set
    check(rv.tap_count() == effects::Reverb::default_taps,
          "the default build draws 400 taps");
    bool sorted  = true;
    bool inside  = true;
    float energy = 0.0f;
    float early  = 0.0f;
    float late   = 0.0f;
    for (int t = 0; t < rv.tap_count(); t++) {
        const effects::Tap &tap = rv.tap(t);
        if (t > 0 && tap.delay < rv.tap(t - 1).delay) {
            sorted = false;
        }
        if (tap.delay == 0 || tap.delay >= static_cast<uint32_t>(window)) {
            inside = false;
        }
        energy += tap.gain * tap.gain;
        if (tap.delay < static_cast<uint32_t>(window / 4)) {
            early += tap.gain * tap.gain;
        } else if (tap.delay >= static_cast<uint32_t>(window * 3 / 4)) {
            late += tap.gain * tap.gain;
        }
    }
    check(sorted, "the taps are sorted by delay");
    check(inside, "every tap is inside the decay window");
    check(std::fabs(energy - 1.0f) < 1e-3f,
          "the taps' energy is normalised to one");
    check(early > 4.0f * late,
          "the early quarter carries more energy than the late quarter");

    // 3. an impulse at sample 0: the wet is the impulse response
    {
        effects::Reverb wide;
        wide.build(0.5f, 100);
        wide.set_tone(1.0f, 24000.0f);
        std::vector<float> in_l(48000, 0.0f), in_r(48000, 0.0f),
                out_l(48000, 0.0f), out_r(48000, 0.0f);
        in_l[0] = 1.0f;
        in_r[0] = 1.0f;
        wide.process(in_l.data(), in_r.data(), out_l.data(), out_r.data(),
                     48000);
        const effects::Tap &first = wide.tap(0);
        float early_energy = 0.0f, late_energy = 0.0f;
        for (std::size_t i = 0; i < 48000; i++) {
            if (i < 12000) {
                early_energy += out_l[i] * out_l[i];
            } else {
                late_energy += out_l[i] * out_l[i];
            }
        }
        std::printf("  first tap at %u, gain %.4f; out there %.4f\n",
                    first.delay, first.gain, out_l[first.delay]);
        check(std::fabs(out_l[first.delay]) > 0.0f,
              "the impulse comes out at the first tap's delay");
        check(early_energy > 4.0f * late_energy,
              "the impulse response dies away");
        check(out_r == out_l, "both channels carry the same impulse response");
    }

    // 4. the input's band: a 50 Hz tone vs a 1 kHz tone
    {
        const std::size_t n = 48000 * 2;
        float lo = 0.0f, hi = 0.0f;
        for (int pass = 0; pass < 2; pass++) {
            effects::Reverb band;
            band.build(0.5f, 400);
            const float hz = pass == 0 ? 50.0f : 1000.0f;
            std::vector<float> in(n), out_l(n, 0.0f), out_r(n, 0.0f);
            for (std::size_t i = 0; i < n; i++) {
                in[i] = std::sin(2.0f * effects::pi * hz * i
                                 / effects::sample_rate);
            }
            band.process(in.data(), in.data(), out_l.data(), out_r.data(), n);
            double sum = 0.0;
            for (std::size_t i = n - 4800; i < n; i++) {
                sum += static_cast<double>(out_l[i]) * out_l[i];
            }
            const float rms = static_cast<float>(std::sqrt(sum / 4800.0));
            if (pass == 0) {
                lo = rms;
            } else {
                hi = rms;
            }
        }
        std::printf("  wet RMS: 50 Hz %.4f, 1 kHz %.4f\n", lo, hi);
        check(hi > 4.0f * lo, "the wet keeps little of 50 Hz");
        check(hi > 0.02f, "the 1 kHz wet is not silent");
    }

    // 5. silence in, silence out
    {
        effects::Reverb idle;
        std::vector<float> zeros(1024, 0.0f);
        std::vector<float> out_l(1024, 0.0f), out_r(1024, 0.0f);
        idle.process(zeros.data(), zeros.data(), out_l.data(), out_r.data(),
                     1024);
        bool silent = true;
        for (float v : out_l) {
            silent = silent && v == 0.0f;
        }
        check(silent, "silence in, silence out");
    }

    std::printf("\n");
    if (errors == 0) {
        std::printf("reverb: ALL PASS\n");
        return 0;
    }
    std::printf("%d FAILURE(S)\n", errors);
    return 1;
}
