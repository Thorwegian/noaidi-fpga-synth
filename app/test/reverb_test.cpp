// reverb_test.cpp — the FFT-convolution plate reverb on the host (24 kHz)
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
//   1. the generated response: a value at every sample, each the
//      envelope's size, 60 dB down across the decay window, the same noise
//      whatever the decay, its top dying sooner than its bottom
//   2. the wet equals the direct convolution with what the plate is made
//      of (the taps for the response's first blocks, the generated
//      response after them), the send decimated by two and the wet
//      interpolated back, with no latency
//   7. the transform of real samples by half as many complex points
//      equals the complex transform of the same samples, there and back
//   3. the response's tone: little of the band around 60 Hz, 1 kHz through
//   4. silence in, silence out
//   5. the tone corners move the wet: a lower low-pass takes the band
//      around 6 kHz down, a higher high-pass the band around 100 Hz
//   6. a new tone corner empties the plate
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

// The plate's whole response for a decay, at the level the Reverb gives it.
std::vector<float>
plate_response(float decay,
               float lowpass = effects::PlateResponse::default_lowpass) {
    effects::PlateResponse response(
            decay, effects::PlateResponse::default_highpass, lowpass);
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

// The level the Reverb gives the plate: the raw response's energy is one.
float plate_level(float decay) {
    effects::PlateResponse response(decay);
    for (std::size_t i = 0; i < response.length(); i++) {
        response.next();
    }
    return 1.0f / std::sqrt(response.energy());
}

// The wet's RMS over the last second of two, for a send of sixteen sines
// `step` Hz apart from `first`: one sine alone meets one random bin of the
// plate, sixteen meet its average.
float wet_rms_of_band(
        float first, float step,
        float highpass_hz = effects::PlateResponse::default_highpass,
        float lowpass_hz  = effects::Reverb::default_lowpass) {
    const std::size_t n = 96000; // two seconds at 48 kHz
    effects::Reverb plate;
    plate.set_response(0.5f, highpass_hz, lowpass_hz);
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
        // The response's bottom and top, a one-pole apart: under 700 Hz
        // and over 3 kHz.
        effects::LowPass under, over;
        under.set_coefficient(
                effects::LowPass::coefficient(700.0f, effects::reverb_rate));
        over.set_coefficient(
                effects::LowPass::coefficient(3000.0f, effects::reverb_rate));
        double energy    = 0.0;
        double bottom[2] = {0.0, 0.0}, top[2] = {0.0, 0.0};
        for (std::size_t i = 0; i < window; i++) {
            energy += static_cast<double>(ir[i]) * ir[i];
            if (ir[i] != 0.0f) {
                nonzero++;
            }
            const double low  = under.process(ir[i]);
            const double high = ir[i] - over.process(ir[i]);
            // the first tenth of the window, and the tenth before its
            // middle
            if (i < window / 10 || (i >= 4 * window / 10 && i < window / 2)) {
                const int part = i < window / 10 ? 0 : 1;
                bottom[part] += low * low;
                top[part] += high * high;
            }
        }
        check(nonzero > window - window / 100,
              "the response has a value at every sample");
        // The envelope is 60 dB down at the window's end; between the
        // middles of the first and the last twentieth that is 57 dB. It
        // is read off the noise with the tone filters out of the way: no
        // high-pass, and a low-pass that stays above the band.
        effects::PlateResponse raw(decay, 0.0f, 1e9f);
        double early = 0.0, late = 0.0;
        for (std::size_t i = 0; i < window; i++) {
            const double value = raw.next();
            if (i < edge) {
                early += value * value;
            } else if (i >= window - edge) {
                late += value * value;
            }
        }
        const double fall = 10.0 * std::log10(late / early);
        std::printf("  response: energy %.4f, the last twentieth %.1f dB "
                    "under the first\n",
                    energy, fall);
        check(fall < -55.0 && fall > -59.0,
              "the envelope falls 60 dB across the decay window");
        check(energy > 0.02 && energy < 0.95,
              "the tone filters take their share of the unit energy");
        // The low-pass's corner falls six octaves across the window: from
        // the first tenth to the tenth before the middle, the envelope
        // takes 24 dB off both and the corner, by then near 500 Hz, more
        // off the top.
        const double bottom_fall = 10.0 * std::log10(bottom[1] / bottom[0]);
        const double top_fall    = 10.0 * std::log10(top[1] / top[0]);
        std::printf("  response: to the tenth before the middle, under "
                    "700 Hz %.1f dB, over 3 kHz %.1f dB\n",
                    bottom_fall, top_fall);
        check(top_fall < bottom_fall - 6.0,
              "the top of the response dies sooner than its bottom");

        // Signs of one size: the noise's energy under the envelope is the
        // envelope's own, the sum of its squares.
        effects::PlateResponse signs(decay);
        double envelope_energy = 0.0;
        double envelope        = 1.0;
        const double step = std::exp(-6.9078 / static_cast<double>(window));
        for (std::size_t i = 0; i < window; i++) {
            signs.next();
            envelope_energy += envelope * envelope;
            envelope *= step;
        }
        check(std::fabs(signs.energy() / envelope_energy - 1.0) < 0.001,
              "every sample is the envelope's size");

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

    // 2. the wet equals the direct convolution with the taps and the
    //    response, with the short block and with the long one, at the
    //    default high cut and at another
    struct Setting {
        float decay, lowpass;
    };
    for (const Setting setting :
         {Setting{0.5f, effects::Reverb::default_lowpass},
          Setting{3.5f, 8000.0f}}) {
        const float decay   = setting.decay;
        const float lowpass = setting.lowpass;
        effects::Reverb rv;
        rv.set_response(decay, effects::PlateResponse::default_highpass,
                        lowpass);
        const std::vector<float> ir  = plate_response(decay, lowpass);
        const std::size_t block      = rv.block();
        const std::size_t early_span = effects::Reverb::early_blocks * block;
        std::printf("  decay %.1f s, high cut %.0f Hz: blocks of %zu\n", decay,
                    lowpass, block);
        check(rv.decay() == decay, "the plate takes the decay");
        check(block == effects::Reverb::block_for(decay),
              "the block follows the decay");
        check(rv.partitions() == (ir.size() + block - 1) / block,
              "the response is partitioned into blocks of the FFT's block "
              "size");

        const std::size_t n = 12 * block; // 48 kHz samples: six blocks
        // The reference chain: the impulse, the decimator's low-pass, every
        // second sample.
        effects::LowPass dec;
        dec.set_coefficient(effects::LowPass::coefficient(
                effects::Reverb::decimator_corner));
        std::vector<float> x24;
        x24.reserve(n / 2);
        for (std::size_t i = 0; i < n; i++) {
            const float v = dec.process(i == 0 ? 1.0f : 0.0f);
            if ((i & 1) == 0) {
                x24.push_back(v);
            }
        }
        // Direct convolution at 24 kHz: the taps on the send after the
        // plate's high-pass and the high cut's pole for the response's
        // first blocks, and the response itself from there on.
        const auto taps =
                effects::Reverb::early_response(decay, plate_level(decay));
        effects::LowPass high_cut;
        high_cut.set_coefficient(
                effects::LowPass::coefficient(lowpass, effects::reverb_rate));
        effects::HighPass highpass;
        highpass.set_coefficient(effects::LowPass::coefficient(
                effects::PlateResponse::default_highpass,
                effects::reverb_rate));
        check(taps.count == early_span / effects::Reverb::early_cell,
              "a tap a cell of the blocks the taps carry");
        std::vector<float> y24(x24.size() + ir.size(), 0.0f);
        for (std::size_t i = 0; i < x24.size(); i++) {
            const float send = high_cut.process(highpass.process(x24[i]));
            for (std::size_t k = 0; k < taps.count; k++) {
                y24[i + taps.tap[k].delay] += send * taps.tap[k].gain;
            }
            // The impulse through the decimator dies to nothing within a
            // few hundred samples, and nothing times the response is left
            // out.
            if (x24[i] == 0.0f) {
                continue;
            }
            for (std::size_t j = early_span; j < ir.size(); j++) {
                y24[i + j] += x24[i] * ir[j];
            }
        }
        // Interpolate back to 48 kHz: the midpoint between two 24 kHz
        // samples, then the later of the two.
        std::vector<float> ref(n, 0.0f);
        for (std::size_t i = 0; i < x24.size(); i++) {
            ref[2 * i] = 0.5f * (y24[i] + (i == 0 ? 0.0f : y24[i - 1]));
            if (2 * i + 1 < n) {
                ref[2 * i + 1] = y24[i];
            }
        }

        std::vector<float> in_l(n, 0.0f), in_r(n, 0.0f), out_l(n, 0.0f),
                out_r(n, 0.0f);
        in_l[0] = 1.0f;
        rv.process(in_l.data(), in_r.data(), out_l.data(), out_r.data(), n);

        // The taps are few and large, so the convolved part is held to
        // its own peak: from 64 samples past the taps' span, where their
        // high-pass has rung out.
        const std::size_t late = 2 * early_span + 64;
        float peak = 0.0f, worst = 0.0f, late_peak = 0.0f, late_worst = 0.0f;
        for (std::size_t i = 0; i < n; i++) {
            const float error = std::fabs(out_l[i] - ref[i]);
            peak              = std::fmax(peak, std::fabs(ref[i]));
            worst             = std::fmax(worst, error);
            if (i >= late) {
                late_peak  = std::fmax(late_peak, std::fabs(ref[i]));
                late_worst = std::fmax(late_worst, error);
            }
        }
        std::printf("  impulse response: peak %.4f, worst error %.1f dB of "
                    "it; past the taps: peak %.4f, worst error %.1f dB of "
                    "it\n",
                    peak, 20.0f * std::log10(worst / peak + 1e-12f), late_peak,
                    20.0f * std::log10(late_worst / late_peak + 1e-12f));
        check(out_l[0] != 0.0f, "the wet starts with the send");
        check(late_peak > 0.0f && late_worst < 0.02f * late_peak,
              "past the taps the wet equals the direct convolution with the "
              "response");
        // The step to 48 kHz is a straight line between the 24 kHz
        // samples: every sample between two of them is their mean.
        float bend = 0.0f;
        for (std::size_t i = 2; i + 1 < n; i += 2) {
            bend = std::fmax(
                    bend,
                    std::fabs(out_l[i] - 0.5f * (out_l[i - 1] + out_l[i + 1])));
        }
        std::printf("  step to 48 kHz: worst distance from the line %.2e\n",
                    bend);
        check(bend < 1e-6f * peak,
              "the 48 kHz samples between two 24 kHz samples are their mean");
        check(worst < 0.001f * peak,
              "the wet equals the direct convolution with the taps and the "
              "response");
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

    // 5. the tone corners move the wet
    {
        const float high_default = effects::PlateResponse::default_highpass;
        const float low_default  = effects::Reverb::default_lowpass;
        const float dark = wet_rms_of_band(5970.0f, 4.0f, high_default, 500.0f);
        const float open =
                wet_rms_of_band(5970.0f, 4.0f, high_default, 20000.0f);
        const float full = wet_rms_of_band(70.0f, 4.0f, 20.0f, low_default);
        const float thin = wet_rms_of_band(70.0f, 4.0f, 2000.0f, low_default);
        std::printf("  wet RMS around 6 kHz: low-pass at 500 Hz %.4f, at "
                    "20 kHz %.4f; around 100 Hz: high-pass at 20 Hz %.4f, "
                    "at 2 kHz %.4f\n",
                    dark, open, full, thin);
        check(open > 4.0f * dark,
              "a low-pass at 500 Hz takes the band around 6 kHz down");
        check(full > 4.0f * thin,
              "a high-pass at 2 kHz takes the band around 100 Hz down");
    }

    // 6. a new tone corner empties the plate
    {
        const std::size_t period = 2 * effects::Reverb::short_block;
        auto peak_after          = [period](bool move_lowpass) {
            effects::Reverb plate;
            std::vector<float> in(3 * period, 0.0f), out_l(3 * period, 0.0f),
                    out_r(3 * period, 0.0f);
            in[0] = 1.0f;
            plate.process(in.data(), in.data(), out_l.data(), out_r.data(),
                                   2 * period);
            if (move_lowpass) {
                plate.set_response(effects::Reverb::default_decay,
                                            effects::PlateResponse::default_highpass,
                                            500.0f);
            } else {
                plate.set_response(effects::Reverb::default_decay, 2000.0f);
            }
            plate.process(in.data() + 2 * period, in.data() + 2 * period,
                                   out_l.data() + 2 * period, out_r.data() + 2 * period,
                                   period);
            float peak = 0.0f;
            for (std::size_t i = 2 * period; i < 3 * period; i++) {
                peak = std::fmax(peak, std::fabs(out_l[i]));
            }
            return peak;
        };
        check(peak_after(true) == 0.0f, "a new low-pass empties the plate");
        check(peak_after(false) == 0.0f, "a new high-pass empties the plate");
    }

    // 7. the real transform against the complex one, at both block sizes
    {
        const RealFft real(effects::Reverb::long_block);
        for (const std::size_t points :
             {effects::Reverb::short_block, effects::Reverb::long_block}) {
            std::vector<float> samples(2 * points), full(4 * points, 0.0f),
                    bins(2 * points + 2), back(2 * points);
            uint32_t noise = 12345;
            for (std::size_t i = 0; i < 2 * points; i++) {
                noise      = noise * 1664525u + 1013904223u;
                samples[i] = static_cast<float>(noise >> 8) / 8388608.0f - 1.0f;
                full[2 * i] = samples[i];
                bins[i]     = samples[i];
            }
            fft_complex(full.data(), static_cast<int>(2 * points));
            real.forward(bins.data(), points);
            float largest = 0.0f, apart = 0.0f, round_trip = 0.0f;
            for (std::size_t k = 0; k <= points; k++) {
                largest = std::fmax(largest,
                                    std::hypot(full[2 * k], full[2 * k + 1]));
                apart   = std::fmax(
                        apart, std::hypot(bins[2 * k] - full[2 * k],
                                            bins[2 * k + 1] - full[2 * k + 1]));
            }
            real.inverse(bins.data(), back.data(), points);
            for (std::size_t i = 0; i < 2 * points; i++) {
                round_trip =
                        std::fmax(round_trip,
                                  std::fabs(back[i] / static_cast<float>(points)
                                            - samples[i]));
            }
            std::printf("  real transform of %zu samples: %.1f dB of the "
                        "largest bin from the complex one, there and back "
                        "%.1f dB of full scale\n",
                        2 * points, 20.0f * std::log10(apart / largest),
                        20.0f * std::log10(round_trip));
            check(apart < 1e-5f * largest,
                  "the real transform's bins are the complex transform's");
            check(round_trip < 1e-5f,
                  "the real transform there and back gives the samples");
        }
    }

    std::printf("\n");
    if (errors == 0) {
        std::printf("reverb: ALL PASS\n");
        return 0;
    }
    std::printf("%d FAILURE(S)\n", errors);
    return 1;
}
