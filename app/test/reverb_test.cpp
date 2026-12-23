// reverb_test.cpp — the FFT-convolution plate reverb on the host (24 kHz)
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
//   1. the generated plate: 400 taps over the window, unit energy, decaying
//   2. the convolution equals the direct convolution with the generated IR,
//      the send decimated by two and the wet interpolated back (one block
//      of latency, 2048 samples at 48 kHz)
//   3. load_ir: a loaded impulse response convolves like the generated one
//   4. the input's band: 50 Hz mostly gone, 1 kHz through
//   5. silence in, silence out
//------------------------------------------------------------------------
#include <cmath>
#include <cstdio>
#include <vector>

#include "effects_core.hpp"
#include "reverb_core.hpp"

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
    // 1. the generated plate
    {
        const float decay     = 1.5f;
        const int taps        = 400;
        std::vector<float> ir = effects::make_plate_ir(decay, taps);
        const std::size_t window =
                static_cast<std::size_t>(decay * effects::reverb_rate);
        check(ir.size() == window, "the IR is as long as the decay window");
        float energy = 0.0f, early = 0.0f, late = 0.0f;
        int nonzero = 0;
        for (std::size_t i = 0; i < ir.size(); i++) {
            energy += ir[i] * ir[i];
            if (ir[i] != 0.0f) {
                nonzero++;
            }
            if (i < window / 4) {
                early += ir[i] * ir[i];
            } else if (i >= window * 3 / 4) {
                late += ir[i] * ir[i];
            }
        }
        check(nonzero <= taps && nonzero > taps / 2,
              "the IR is made of the taps placed in the window");
        std::printf("  generated IR energy %.4f\n", energy);
        check(std::fabs(energy - 1.0f) < 0.02f,
              "the IR's energy is normalised to one");
        check(early > 4.0f * late,
              "the early quarter carries more energy than the late quarter");
    }

    // 2. the convolution equals the direct convolution with the generated IR
    {
        const float decay = 0.5f;
        const int taps    = 100;
        effects::Reverb rv;
        rv.set_tone(1.0f, 12000.0f);
        rv.build(decay, taps);
        const std::size_t ir_len =
                static_cast<std::size_t>(decay * effects::reverb_rate);
        check(rv.decay() == decay && rv.tap_count() == taps,
              "build keeps the decay and the tap count");
        check(rv.partitions()
                      == (ir_len + effects::Reverb::block - 1)
                                 / effects::Reverb::block,
              "the IR is partitioned into blocks of the FFT's block size");

        const std::vector<float> ir = effects::make_plate_ir(decay, taps);
        const std::size_t n = 6 * effects::Reverb::period; // 48 kHz samples
        // The reference chain: the impulse, the tone filters, the
        // decimator's low-pass, every second sample.
        std::vector<float> x(n, 0.0f);
        x[0] = 1.0f;
        effects::HighPass hp;
        effects::LowPass lp;
        effects::LowPass dec;
        hp.set_corner(1.0f);
        lp.set_corner(12000.0f);
        dec.set_corner(10000.0f);
        std::vector<float> x24;
        x24.reserve(n / 2);
        for (std::size_t i = 0; i < n; i++) {
            const float v = dec.process(lp.process(hp.process(x[i])));
            if ((i & 1) == 0) {
                x24.push_back(v);
            }
        }
        // Direct convolution at 24 kHz.
        std::vector<float> y24(x24.size() + ir.size(), 0.0f);
        for (std::size_t i = 0; i < x24.size(); i++) {
            for (std::size_t j = 0; j < ir.size(); j++) {
                y24[i + j] += x24[i] * ir[j];
            }
        }
        // Interpolate back to 48 kHz.
        std::vector<float> ref(n, 0.0f);
        for (std::size_t i = 0; i < x24.size(); i++) {
            ref[2 * i] = y24[i];
            if (2 * i + 1 < n) {
                ref[2 * i + 1] = 0.5f * (y24[i] + (i == 0 ? 0.0f : y24[i - 1]));
            }
        }

        std::vector<float> in_l(n, 0.0f), in_r(n, 0.0f), out_l(n, 0.0f),
                out_r(n, 0.0f);
        in_l[0] = 1.0f;
        rv.process(in_l.data(), in_r.data(), out_l.data(), out_r.data(), n);

        const std::size_t latency = effects::Reverb::period;
        float peak = 0.0f, worst = 0.0f;
        bool quiet_before = true;
        for (std::size_t i = 0; i < n; i++) {
            const float want = i >= latency ? ref[i - latency] : 0.0f;
            peak             = std::fmax(peak, std::fabs(want));
            worst            = std::fmax(worst, std::fabs(out_l[i] - want));
            if (i < latency && out_l[i] != 0.0f) {
                quiet_before = false;
            }
        }
        std::printf("  impulse response: peak %.4f, worst error %.5f "
                    "(%.1f dB of peak)\n",
                    peak, worst, 20.0f * std::log10(worst / peak + 1e-12f));
        check(quiet_before, "the wet is silent until the first block is due");
        check(worst < 0.02f * peak,
              "the wet equals the direct convolution with the IR");
        float right = 0.0f;
        for (float v : out_r) {
            right = std::fmax(right, std::fabs(v));
        }
        check(right == 0.0f, "a silent right channel gives a silent wet");
    }

    // 3. load_ir: a loaded impulse response (a one at sample 100)
    {
        effects::Reverb rv;
        rv.set_tone(1.0f, 12000.0f);
        std::vector<float> ir(effects::Reverb::block, 0.0f);
        ir[100] = 1.0f;
        rv.load_ir(ir.data(), ir.size());
        check(rv.partitions() == 1, "a one-block IR is one partition");
        const std::size_t n = 4 * effects::Reverb::period;
        std::vector<float> in_l(n, 0.0f), in_r(n, 0.0f), out_l(n, 0.0f),
                out_r(n, 0.0f);
        in_l[0] = 1.0f;
        rv.process(in_l.data(), in_r.data(), out_l.data(), out_r.data(), n);
        std::size_t at = 0;
        float peak     = 0.0f;
        for (std::size_t i = 0; i < n; i++) {
            if (std::fabs(out_l[i]) > peak) {
                peak = std::fabs(out_l[i]);
                at   = i;
            }
        }
        const std::size_t want_at = effects::Reverb::period + 200;
        std::printf("  loaded IR: peak %.4f at %zu (want about %zu)\n", peak,
                    at, want_at);
        check(std::fabs(static_cast<float>(at) - want_at) < 4.0f
                      && peak > 0.05f,
              "the loaded response comes out one block later, at its offset");
    }

    // 4. the input's band: a 50 Hz tone vs a 1 kHz tone
    {
        const std::size_t n = 48000; // a second at 48 kHz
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
            const std::size_t from = n / 2;
            double sum             = 0.0;
            for (std::size_t i = from; i < n; i++) {
                sum += static_cast<double>(out_l[i]) * out_l[i];
            }
            const float rms = static_cast<float>(std::sqrt(sum / (n - from)));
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
        std::vector<float> zeros(4096, 0.0f);
        std::vector<float> out_l(4096, 0.0f), out_r(4096, 0.0f);
        idle.process(zeros.data(), zeros.data(), out_l.data(), out_r.data(),
                     4096);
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
