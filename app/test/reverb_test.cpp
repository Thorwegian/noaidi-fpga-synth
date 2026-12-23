// reverb_test.cpp — the FFT-convolution plate reverb on the host (24 kHz)
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
//   1. the generated response: a value at every sample, 60 dB down across
//      the decay window, the same noise whatever the decay
//   2. the convolution equals the direct convolution with the generated
//      response, the send decimated by two and the wet interpolated back
//      (one block of latency)
//   3. the response's tone: little of the band around 60 Hz, 1 kHz through
//   4. silence in, silence out
//   5. the three kinds of noise: a sign a sample is one size under the
//      envelope, velvet noise is one pulse a frame, and the wet of a band
//      of sines has the same level whichever the plate is built from
//------------------------------------------------------------------------
#include <algorithm>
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

// The plate's whole response for a decay, at the level the Reverb gives it.
std::vector<float> plate_response(float decay) {
    effects::PlateResponse response(decay);
    std::vector<float> ir(response.length());
    for (float &v : ir) {
        v = response.next();
    }
    const float scale = 1.0f / std::sqrt(response.energy());
    for (float &v : ir) {
        v *= scale;
    }
    return ir;
}

// The wet's RMS over the last second of two, for a send of sixteen sines
// `step` Hz apart from `first`: one sine alone meets one random bin of the
// plate, sixteen meet its average.
float wet_rms_of_band(float first, float step,
                      effects::Noise noise = effects::Noise::uniform) {
    const std::size_t n = 96000; // two seconds at 48 kHz
    effects::Reverb plate;
    plate.set_decay(0.5f, noise);
    std::vector<float> in(n, 0.0f), out_l(n, 0.0f), out_r(n, 0.0f);
    for (int tone = 0; tone < 16; tone++) {
        const float hz = first + step * static_cast<float>(tone);
        for (std::size_t i = 0; i < n; i++) {
            in[i] += std::sin(2.0f * effects::pi * hz * static_cast<float>(i)
                              / effects::sample_rate)
                     / 16.0f;
        }
    }
    plate.process(in.data(), in.data(), out_l.data(), out_r.data(), n);
    double sum = 0.0;
    for (std::size_t i = n / 2; i < n; i++) {
        sum += static_cast<double>(out_l[i]) * out_l[i];
    }
    return static_cast<float>(std::sqrt(sum / (n / 2)));
}

} // namespace

int main() {
    // 1. the generated response
    {
        const float decay = 1.5f;
        const std::size_t window =
                static_cast<std::size_t>(decay * effects::reverb_rate);
        const std::vector<float> ir = plate_response(decay);
        check(ir.size() == window,
              "the response is as long as the decay window");
        const std::size_t edge = window / 20;
        std::size_t nonzero    = 0;
        double energy = 0.0, early = 0.0, late = 0.0;
        for (std::size_t i = 0; i < window; i++) {
            const double square = static_cast<double>(ir[i]) * ir[i];
            energy += square;
            if (ir[i] != 0.0f) {
                nonzero++;
            }
            if (i < edge) {
                early += square;
            } else if (i >= window - edge) {
                late += square;
            }
        }
        check(nonzero > window - window / 100,
              "the response has a value at every sample");
        // The envelope is 60 dB down at the window's end; between the
        // middles of the first and the last twentieth that is 57 dB.
        const double fall = 10.0 * std::log10(late / early);
        std::printf("  response: energy %.4f, the last twentieth %.1f dB "
                    "under the first\n",
                    energy, fall);
        check(fall < -55.0 && fall > -59.0,
              "the envelope falls 60 dB across the decay window");
        check(energy > 0.5 && energy <= 1.0,
              "the tone filters take their share of the unit energy");

        // The same noise under a longer envelope: the two responses' first
        // 200 samples differ by their envelopes only.
        const std::vector<float> longer = plate_response(4.0f * decay);
        double dot = 0.0, a = 0.0, b = 0.0;
        for (std::size_t i = 0; i < 200; i++) {
            dot += static_cast<double>(ir[i]) * longer[i];
            a += static_cast<double>(ir[i]) * ir[i];
            b += static_cast<double>(longer[i]) * longer[i];
        }
        check(dot / std::sqrt(a * b) > 0.999,
              "a longer decay is the same noise under a longer envelope");
    }

    // 2. the convolution equals the direct convolution with the response
    {
        const float decay = 0.5f;
        effects::Reverb rv;
        rv.set_decay(decay);
        const std::vector<float> ir = plate_response(decay);
        check(rv.decay() == decay, "the plate takes the decay");
        check(rv.partitions()
                      == (ir.size() + effects::Reverb::block - 1)
                                 / effects::Reverb::block,
              "the response is partitioned into blocks of the FFT's block "
              "size");

        const std::size_t n = 6 * effects::Reverb::period; // 48 kHz samples
        // The reference chain: the impulse, the decimator's low-pass, every
        // second sample.
        effects::LowPass dec;
        dec.set_corner(10000.0f);
        std::vector<float> x24;
        x24.reserve(n / 2);
        for (std::size_t i = 0; i < n; i++) {
            const float v = dec.process(i == 0 ? 1.0f : 0.0f);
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
              "the wet equals the direct convolution with the response");
        float right = 0.0f;
        for (float v : out_r) {
            right = std::fmax(right, std::fabs(v));
        }
        check(right == 0.0f, "a silent right channel gives a silent wet");
    }

    // 3. the response's tone: the band around 60 Hz against 1 kHz
    {
        const float lo = wet_rms_of_band(30.0f, 4.0f);
        const float hi = wet_rms_of_band(970.0f, 4.0f);
        std::printf("  wet RMS: 30..90 Hz %.4f, 970..1030 Hz %.4f\n", lo, hi);
        check(hi > 3.0f * lo, "the wet keeps little of the band under 100 Hz");
        check(hi > 0.02f, "the band around 1 kHz comes through");
    }

    // 4. silence in, silence out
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

    // 5. the three kinds of noise
    {
        const effects::Noise kinds[] = {effects::Noise::uniform,
                                        effects::Noise::sign,
                                        effects::Noise::velvet};
        float energy[3];
        float level[3];
        for (int k = 0; k < 3; k++) {
            effects::PlateResponse response(1.5f, kinds[k]);
            for (std::size_t i = 0; i < response.length(); i++) {
                response.next();
            }
            energy[k] = response.energy();
            // sixteen sines 60 Hz apart, each on a bin of its own
            level[k] = wet_rms_of_band(500.0f, 60.0f, kinds[k]);
        }
        std::printf("  noise energy under the envelope: uniform %.1f, sign "
                    "%.1f, velvet %.1f; wet rms %.5f, %.5f, %.5f\n",
                    energy[0], energy[1], energy[2], level[0], level[1],
                    level[2]);
        // Values spread evenly over -1 to 1 have a third of a sign's power.
        check(energy[1] / energy[0] > 2.8f && energy[1] / energy[0] < 3.2f,
              "a sign a sample is one size: three times the uniform energy");
        const float frame =
                static_cast<float>(effects::PlateResponse::velvet_frame);
        check(energy[1] / energy[2] > 0.9f * frame
                      && energy[1] / energy[2] < 1.1f * frame,
              "velvet noise is one pulse of that size a frame");
        const float low  = std::min({level[0], level[1], level[2]});
        const float high = std::max({level[0], level[1], level[2]});
        check(20.0f * std::log10(high / low) < 2.0f,
              "the wet has the same level from each kind, within 2 dB");
    }

    std::printf("\n");
    if (errors == 0) {
        std::printf("reverb: ALL PASS\n");
        return 0;
    }
    std::printf("%d FAILURE(S)\n", errors);
    return 1;
}
