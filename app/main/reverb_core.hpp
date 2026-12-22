// reverb_core.hpp — the plate reverb: a sparse random-tap impulse response
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// The plate (Thor, 22 December 2026: "hundreds of decaying taps at random
// intervals ... sounded very smooth") is a finite impulse response of a
// few hundred taps: positions drawn uniformly across the decay window,
// exponential envelope falling 60 dB across it, random signs, the sum of
// the squares normalised to one. The input passes a one-pole high-pass
// (default 350 Hz) and low-pass (14 kHz) first, so the wet has little bass
// and stays bright. The taps are sparse, so the work is N multiply-adds a
// sample a channel (N ~ 400 by default) and the line has no block latency.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "effects_core.hpp"

namespace effects {

struct Tap {
    uint32_t delay; // in samples
    float gain;
};

class Reverb {
public:
    static constexpr int max_taps            = 1024;
    static constexpr float max_decay_seconds = 2.0f;
    static constexpr float min_decay_seconds = 0.3f;
    static constexpr std::size_t ring_size   = 1u
                                             << 17; // 131072: 2.73 s at 48 kHz
    // (a power of two, so the read index is a mask, not a remainder)
    static constexpr float default_decay    = 1.5f;
    static constexpr int default_taps       = 400;
    static constexpr float default_highpass = 350.0f;
    static constexpr float default_lowpass  = 14000.0f;
    static constexpr uint32_t default_seed  = 0x9E3779B9u;

    Reverb() : left_(ring_size, 0.0f), right_(ring_size, 0.0f) {
        set_tone(default_highpass, default_lowpass);
        build(default_decay, default_taps);
    }

    // Draws the impulse response: `taps` taps at random positions across
    // `decay_seconds`, the envelope falling 60 dB across the window.
    void build(float decay_seconds, int taps) {
        if (decay_seconds < min_decay_seconds) {
            decay_seconds = min_decay_seconds;
        }
        if (decay_seconds > max_decay_seconds) {
            decay_seconds = max_decay_seconds;
        }
        taps       = taps < 1 ? 1 : (taps > max_taps ? max_taps : taps);
        decay_     = decay_seconds;
        tap_count_ = taps;
        const uint32_t window =
                static_cast<uint32_t>(decay_seconds * sample_rate);
        uint32_t state    = default_seed;
        const auto random = [&state]() {
            state ^= state << 13;
            state ^= state >> 17;
            state ^= state << 5;
            return state;
        };
        float energy = 0.0f;
        for (int t = 0; t < taps; t++) {
            const uint32_t position = random() % window;
            const float env =
                    std::exp(-6.9078f * static_cast<float>(position) / window);
            const float sign = (random() & 1u) ? -1.0f : 1.0f;
            const float magnitude =
                    0.25f
                    + 0.75f * static_cast<float>(random() & 0xFFFFu) / 65535.0f;
            const uint32_t delay = position == 0 ? 1 : position;
            taps_[t]             = Tap{delay, sign * env * magnitude};
            energy += taps_[t].gain * taps_[t].gain;
        }
        std::sort(taps_.begin(), taps_.begin() + tap_count_,
                  [](const Tap &a, const Tap &b) {
                      return a.delay < b.delay;
                  });
        // Normalise so white noise in and the wet have the same power.
        const float scale = energy > 0.0f ? 1.0f / std::sqrt(energy) : 0.0f;
        for (int t = 0; t < tap_count_; t++) {
            taps_[t].gain *= scale;
        }
    }

    void set_tone(float highpass_hz, float lowpass_hz) {
        hp_l_.set_corner(highpass_hz);
        hp_r_.set_corner(highpass_hz);
        lp_l_.set_corner(lowpass_hz);
        lp_r_.set_corner(lowpass_hz);
    }

    float decay() const {
        return decay_;
    }
    int tap_count() const {
        return tap_count_;
    }
    const Tap &tap(int index) const {
        return taps_[index];
    }

    // Adds the wet signal to out_l/out_r and advances the lines.
    void process(const float *in_l, const float *in_r, float *out_l,
                 float *out_r, std::size_t frames) {
        constexpr std::size_t mask = ring_size - 1;
        for (std::size_t i = 0; i < frames; i++) {
            const float l  = lp_l_.process(hp_l_.process(in_l[i]));
            const float r  = lp_r_.process(hp_r_.process(in_r[i]));
            left_[write_]  = l;
            right_[write_] = r;
            float acc_l    = 0.0f;
            float acc_r    = 0.0f;
            for (int t = 0; t < tap_count_; t++) {
                const std::size_t at = (write_ - taps_[t].delay) & mask;
                acc_l += taps_[t].gain * left_[at];
                acc_r += taps_[t].gain * right_[at];
            }
            out_l[i] += acc_l;
            out_r[i] += acc_r;
            write_ = (write_ + 1) & mask;
        }
    }

    void reset() {
        std::fill(left_.begin(), left_.end(), 0.0f);
        std::fill(right_.begin(), right_.end(), 0.0f);
        write_ = 0;
        hp_l_.reset();
        hp_r_.reset();
        lp_l_.reset();
        lp_r_.reset();
    }

private:
    std::array<Tap, max_taps> taps_{};
    int tap_count_ = 0;
    float decay_   = default_decay;
    std::vector<float> left_, right_;
    std::size_t write_ = 0;
    HighPass hp_l_, hp_r_;
    LowPass lp_l_, lp_r_;
};

} // namespace effects
