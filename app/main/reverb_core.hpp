// reverb_core.hpp — the plate reverb: a feedback delay network
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// An 8-line feedback delay network at 48 kHz: primed line lengths, a
// Hadamard feedback matrix, one-pole damping per line, decay set as an RT60,
// four series allpass diffusers per input (full echo density), a slow small
// modulation of the line lengths (no metallic modes), stereo taps. The send
// passes a one-pole high-pass (default 350 Hz) and low-pass (14 kHz) first.
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "effects_core.hpp"

#if defined(ESP_PLATFORM)
#include "esp_timer.h"
#endif

namespace effects {

inline int64_t now_us() {
#if defined(ESP_PLATFORM)
    return esp_timer_get_time();
#else
    return 0;
#endif
}

inline constexpr float reverb_rate = 48000.0f;

class Reverb {
public:
    static constexpr float max_decay_seconds = 6.0f;
    static constexpr float min_decay_seconds = 0.3f;
    static constexpr int max_taps            = 1000;
    static constexpr int default_taps        = 400;
    static constexpr float default_decay     = 1.5f;
    static constexpr float default_highpass  = 350.0f;
    static constexpr float default_lowpass   = 14000.0f;
    static constexpr int lines               = 8;
    static constexpr float default_damping   = 0.22f;

    // Where a finalise's time goes (the console prints them if set).
    inline static std::atomic<uint32_t> stat_finalises{0};
    inline static std::atomic<uint64_t> stat_fft_us{0};
    inline static std::atomic<uint64_t> stat_mac_us{0};

    Reverb() {
        for (int i = 0; i < lines; i++) {
            buf_[i].assign(static_cast<std::size_t>(base_[i]) + 16, 0.0f);
            lfo_rate_[i] = 0.31f + 0.05f * static_cast<float>(i);
        }
        for (int ch = 0; ch < 2; ch++) {
            for (int a = 0; a < ap_count; a++) {
                ap_[ch][a].buf.assign(ap_len[a] + 4, 0.0f);
            }
        }
        set_tone(default_highpass, default_lowpass);
        build(default_decay, default_taps);
    }

    Reverb(const Reverb &)            = delete;
    Reverb &operator=(const Reverb &) = delete;

    void build(float decay_seconds, int taps) {
        if (decay_seconds < min_decay_seconds) {
            decay_seconds = min_decay_seconds;
        }
        if (decay_seconds > max_decay_seconds) {
            decay_seconds = max_decay_seconds;
        }
        decay_             = decay_seconds;
        tap_               = taps < 1 ? 1 : (taps > max_taps ? max_taps : taps);
        const float ln1000 = 6.907755f;
        for (int i = 0; i < lines; i++) {
            const float L = static_cast<float>(base_[i]);
            gain_[i]      = std::exp(-ln1000 * L
                                     / (decay_ * static_cast<float>(reverb_rate)));
        }
        reset();
    }

    void set_tone(float highpass_hz, float lowpass_hz) {
        hp_l_.set_corner(highpass_hz);
        hp_r_.set_corner(highpass_hz);
        lp_l_.set_corner(lowpass_hz);
        lp_r_.set_corner(lowpass_hz);
    }

    void set_damping(float d) {
        damping_ = std::max(0.0f, std::min(0.9f, d));
    }

    float decay() const {
        return decay_;
    }
    int tap_count() const {
        return tap_;
    }

    void reset() {
        for (int i = 0; i < lines; i++) {
            std::fill(buf_[i].begin(), buf_[i].end(), 0.0f);
            w_[i]     = 0;
            z_[i]     = 0.0f;
            phase_[i] = 0.1f * static_cast<float>(i);
        }
        for (int ch = 0; ch < 2; ch++) {
            for (int a = 0; a < ap_count; a++) {
                std::fill(ap_[ch][a].buf.begin(), ap_[ch][a].buf.end(), 0.0f);
                ap_[ch][a].w = 0;
            }
        }
        hp_l_.reset();
        hp_r_.reset();
        lp_l_.reset();
        lp_r_.reset();
    }

    // Adds the wet signal to out_l/out_r, at 48 kHz, `frames` a call.
    void process(const float *in_l, const float *in_r, float *out_l,
                 float *out_r, std::size_t frames) {
        for (std::size_t n = 0; n < frames; n++) {
            const float xl = lp_l_.process(hp_l_.process(in_l[n]));
            const float xr = lp_r_.process(hp_r_.process(in_r[n]));
            float dl = xl, dr = xr;
            for (int a = 0; a < ap_count; a++) {
                dl = allpass(ap_[0][a], dl);
                dr = allpass(ap_[1][a], dr);
            }
            float y[lines];
            for (int i = 0; i < lines; i++) {
                phase_[i] += two_pi * lfo_rate_[i] / reverb_rate;
                if (phase_[i] > two_pi) {
                    phase_[i] -= two_pi;
                }
                const float d = static_cast<float>(base_[i])
                                + mod_depth * std::sin(phase_[i]);
                const std::size_t size = buf_[i].size();
                float wp               = static_cast<float>(w_[i]) - d;
                while (wp < 0.0f) {
                    wp += static_cast<float>(size);
                }
                const std::size_t i0 = static_cast<std::size_t>(wp) % size;
                const std::size_t i1 = (i0 + 1) % size;
                const float frac     = wp - std::floor(wp);
                const float rd =
                        buf_[i][i0] * (1.0f - frac) + buf_[i][i1] * frac;
                y[i]  = rd;
                z_[i] = rd + damping_ * (z_[i] - rd);
            }
            // Hadamard 8 butterfly (1/sqrt(8)).
            float h[lines];
            for (int i = 0; i < lines; i++) {
                h[i] = z_[i];
            }
            for (int step = 1; step < lines; step <<= 1) {
                for (int i = 0; i < lines; i += 2 * step) {
                    for (int j = 0; j < step; j++) {
                        const float a   = h[i + j];
                        const float b   = h[i + j + step];
                        h[i + j]        = a + b;
                        h[i + j + step] = a - b;
                    }
                }
            }
            const float mix = 1.0f / std::sqrt(static_cast<float>(lines));
            for (int i = 0; i < lines; i++) {
                const float inj = 0.5f * (sign_a[i] * dl + sign_b[i] * dr);
                const float v   = inj + gain_[i] * mix * h[i];
                buf_[i][w_[i]]  = v;
                w_[i]           = (w_[i] + 1) % buf_[i].size();
            }
            const float ol =
                    mix
                    * (y[0] - y[1] + y[2] + y[3] - y[4] + y[5] - y[6] - y[7]);
            const float orr =
                    mix
                    * (y[0] + y[1] - y[2] + y[3] + y[4] - y[5] + y[6] - y[7]);
            out_l[n] += ol;
            out_r[n] += orr;
        }
        stat_finalises.fetch_add(1, std::memory_order_relaxed);
    }

private:
    struct Allpass {
        std::vector<float> buf;
        std::size_t w = 0;
    };
    float allpass(Allpass &ap, float x) {
        const float d = ap.buf[ap.w];
        const float g = 0.65f;
        ap.buf[ap.w]  = x + g * d;
        ap.w          = (ap.w + 1) % ap.buf.size();
        return d - g * x;
    }

    static constexpr int ap_count    = 4;
    static constexpr float two_pi    = 6.28318530718f;
    static constexpr float mod_depth = 3.5f;
    std::vector<float> buf_[lines];
    std::size_t w_[lines]  = {};
    float z_[lines]        = {};
    float phase_[lines]    = {};
    float lfo_rate_[lines] = {};
    float gain_[lines]     = {};
    const int base_[lines] = {1427, 1619, 1879, 2137, 2411, 2689, 2971, 3253};
    const int ap_len[ap_count] = {211, 367, 541, 787};
    const int sign_a[lines]    = {1, 1, 1, 1, -1, -1, -1, -1};
    const int sign_b[lines]    = {1, 1, -1, -1, 1, -1, 1, -1};
    Allpass ap_[2][ap_count];
    HighPass hp_l_, hp_r_;
    LowPass lp_l_, lp_r_;
    float decay_   = default_decay;
    int tap_       = default_taps;
    float damping_ = default_damping;
};

} // namespace effects
