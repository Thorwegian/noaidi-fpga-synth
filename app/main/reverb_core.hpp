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
#include "esp_heap_caps.h"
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

    inline static bool tank_internal = false;
    inline static std::atomic<uint32_t> stat_finalises{0};
    inline static std::atomic<uint32_t> sec_filter{0}, sec_ap{0}, sec_line{0},
            sec_had{0}, sec_out{0}, sec_chunks{0};
    inline static std::atomic<uint64_t> stat_fft_us{0};
    inline static std::atomic<uint64_t> stat_mac_us{0};

    Reverb() {
        init_sine_table();
        std::size_t total = 0;
        for (int i = 0; i < lines; i++) {
            total += base_[i] + 16;
        }
        for (int ch = 0; ch < 2; ch++) {
            for (int a = 0; a < ap_count; a++) {
                total += ap_len[a] + 4;
            }
        }
        tank_internal  = false;
        tank_          = alloc_block(total, tank_internal);
        std::size_t at = 0;
        for (int i = 0; i < lines; i++) {
            buf_[i] = tank_ + at;
            at += base_[i] + 16;
        }
        for (int ch = 0; ch < 2; ch++) {
            for (int a = 0; a < ap_count; a++) {
                ap_buf_[ch][a] = tank_ + at;
                at += ap_len[a] + 4;
            }
        }
        for (int i = 0; i < lines; i++) {
            lfo_inc_[i] = static_cast<uint32_t>(
                    (0.31f + 0.05f * static_cast<float>(i)) / reverb_rate
                    * 4294967296.0);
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
            const float g = std::exp(
                    -ln1000 * L / (decay_ * static_cast<float>(reverb_rate)));
            gain15_[i] = static_cast<int32_t>(g * 32768.0f);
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
        damping15_ = static_cast<int32_t>(std::max(0.0f, std::min(0.9f, d))
                                          * 32768.0f);
    }

    float decay() const {
        return decay_;
    }
    int tap_count() const {
        return tap_;
    }

    void reset() {
        for (int i = 0; i < lines; i++) {
            std::fill(buf_[i], buf_[i] + base_[i] + 16, int16_t{0});
        }
        for (int i = 0; i < lines; i++) {
            w_[i]  = 0;
            z_[i]  = 0;
            ph_[i] = 0;
        }
        for (int ch = 0; ch < 2; ch++) {
            for (int a = 0; a < ap_count; a++) {
                std::fill(ap_buf_[ch][a], ap_buf_[ch][a] + ap_len[a] + 4,
                          int16_t{0});
            }
        }
        for (int ch = 0; ch < 2; ch++) {
            for (int a = 0; a < ap_count; a++) {
                ap_w_[ch][a] = 0;
            }
        }
        hp_l_.reset();
        hp_r_.reset();
        lp_l_.reset();
        lp_r_.reset();
    }

    static inline int16_t sat16(int32_t v) {
        if (v > 32767) {
            return 32767;
        }
        if (v < -32768) {
            return -32768;
        }
        return static_cast<int16_t>(v);
    }
    // Arithmetic right shift with symmetric rounding: no DC bias, so the
    // feedback tank has no steady-state offset.
    static inline int32_t rshift(int32_t v, int shift) {
        const int32_t sign = v >> 31;
        const int32_t mag  = (v ^ sign) - sign;
        const int32_t r    = (mag + (1 << (shift - 1))) >> shift;
        return (r ^ sign) - sign;
    }
    // Q15 multiply with symmetric rounding (no DC bias into the feedback).
    static inline int32_t qmul(int32_t a, int32_t b) {
        return rshift(a * b, 15);
    }

    // Adds the wet signal to out_l/out_r, at 48 kHz, `frames` a call.
    void process(const int32_t *in_l, const int32_t *in_r, int32_t *out_l,
                 int32_t *out_r, std::size_t frames) {
#if defined(ESP_PLATFORM)
        uint32_t a_filter = 0, a_ap = 0, a_line = 0, a_had = 0, a_out = 0;
#endif
        for (std::size_t n = 0; n < frames; n++) {
#if defined(ESP_PLATFORM)
            const int64_t t0 = esp_timer_get_time();
#endif
            // Q18.14 words to the tank's Q12 (16384 -> 2048, shift 3: 6 dB of headroom).
            int32_t dl =
                    sat16(rshift(lp_l_.process(hp_l_.process(in_l[n])), 3));
            int32_t dr =
                    sat16(rshift(lp_r_.process(hp_r_.process(in_r[n])), 3));
#if defined(ESP_PLATFORM)
            const int64_t t1 = esp_timer_get_time();
#endif
            for (int a = 0; a < ap_count; a++) {
                dl = allpass(0, a, dl);
                dr = allpass(1, a, dr);
            }
#if defined(ESP_PLATFORM)
            const int64_t t2 = esp_timer_get_time();
#endif
            int32_t y[lines];
            for (int i = 0; i < lines; i++) {
                ph_[i] += lfo_inc_[i];
                const int32_t s  = sine_table[ph_[i] >> 22];
                const int32_t d8 = (base_[i] << 8) + qmul_9(s);
                const int len    = base_[i] + 16;
                int32_t pos8     = (w_[i] << 8) - d8;
                if (pos8 < 0) {
                    pos8 += len << 8;
                }
                const int i0     = pos8 >> 8;
                const int32_t f8 = pos8 & 255;
                int i1           = i0 + 1;
                if (i1 == len) {
                    i1 = 0;
                }
                const int32_t a0 = buf_[i][i0];
                const int32_t a1 = buf_[i][i1];
                const int32_t rd = a0 + rshift((a1 - a0) * f8, 8);
                y[i]             = rd;
                int32_t zz       = rd + qmul(damping15_, z_[i] - rd);
                z_[i]            = (zz > -2 && zz < 2) ? 0 : zz;
            }
#if defined(ESP_PLATFORM)
            const int64_t t3 = esp_timer_get_time();
#endif
            int32_t h[lines];
            for (int i = 0; i < lines; i++) {
                h[i] = z_[i];
            }
            for (int step = 1; step < lines; step <<= 1) {
                for (int i = 0; i < lines; i += 2 * step) {
                    for (int j = 0; j < step; j++) {
                        const int32_t a = h[i + j];
                        const int32_t b = h[i + j + step];
                        h[i + j]        = a + b;
                        h[i + j + step] = a - b;
                    }
                }
            }
            for (int i = 0; i < lines; i++) {
                const int32_t inj = (sign_a[i] * dl + sign_b[i] * dr) >> 1;
                const int32_t sc  = rshift(rshift(h[i], 3) * mix15, 12);
                const int32_t v   = inj + qmul(gain15_[i], sat16(sc));
                // Flush the very small values: rounding makes any gain
                // look like 1 below a few LSB, which would hold a steady
                // offset in the tank forever.
                int16_t vv = sat16(v);
                if (vv > -4 && vv < 4) {
                    vv = 0;
                }
                buf_[i][w_[i]] = vv;
                int nw         = w_[i] + 1;
                if (nw == base_[i] + 16) {
                    nw = 0;
                }
                w_[i] = nw;
            }
#if defined(ESP_PLATFORM)
            const int64_t t4 = esp_timer_get_time();
#endif
            const int32_t sol =
                    y[0] - y[1] + y[2] + y[3] - y[4] + y[5] - y[6] - y[7];
            const int32_t sor =
                    y[0] + y[1] - y[2] + y[3] + y[4] - y[5] + y[6] - y[7];
            // The tank's Q12 back to the Q18.14 word.
            out_l[n] = sat32(out_l[n] + 8 * rshift(rshift(sol, 3) * mix15, 12));
            out_r[n] = sat32(out_r[n] + 8 * rshift(rshift(sor, 3) * mix15, 12));
#if defined(ESP_PLATFORM)
            const int64_t t5 = esp_timer_get_time();
            a_filter += static_cast<uint32_t>(t1 - t0);
            a_ap += static_cast<uint32_t>(t2 - t1);
            a_line += static_cast<uint32_t>(t3 - t2);
            a_had += static_cast<uint32_t>(t4 - t3);
            a_out += static_cast<uint32_t>(t5 - t4);
#endif
        }
#if defined(ESP_PLATFORM)
        sec_filter.fetch_add(a_filter, std::memory_order_relaxed);
        sec_ap.fetch_add(a_ap, std::memory_order_relaxed);
        sec_line.fetch_add(a_line, std::memory_order_relaxed);
        sec_had.fetch_add(a_had, std::memory_order_relaxed);
        sec_out.fetch_add(a_out, std::memory_order_relaxed);
        sec_chunks.fetch_add(1, std::memory_order_relaxed);
#endif
        stat_finalises.fetch_add(1, std::memory_order_relaxed);
    }

private:
    // 3.5 samples of modulation in Q8 (896) times a Q15 sine, to Q15.
    static inline int32_t qmul_9(int32_t s) {
        return rshift(s * 896, 15);
    }
    int32_t allpass(int ch, int a, int32_t x) {
        int16_t *b      = ap_buf_[ch][a];
        const int32_t d = b[ap_w_[ch][a]];
        int16_t vv      = sat16(x + qmul(ap_g15, d));
        b[ap_w_[ch][a]] = (vv > -2 && vv < 2) ? 0 : vv;
        int nw          = ap_w_[ch][a] + 1;
        if (nw == ap_len[a] + 4) {
            nw = 0;
        }
        ap_w_[ch][a] = nw;
        return d - qmul(ap_g15, x);
    }

    static constexpr int ap_count   = 4;
    static constexpr int max_len    = 3253 + 16;
    static constexpr int ap_max_len = 787 + 4;
    static constexpr int32_t mix15  = 11585; // 1/sqrt(8) Q15
    static constexpr int32_t ap_g15 = 21299; // 0.65 Q15
    // The tank's lines live in internal RAM (about 64 KB): each sample
    // touches every line once, so in PSRAM every one of those reads is a
    // cache miss; in internal RAM they are plain loads. PSRAM is the
    // fallback if internal RAM is full.
    static int16_t *alloc_block(std::size_t samples, bool &in_internal) {
#if defined(ESP_PLATFORM)
        int16_t *p = static_cast<int16_t *>(
                heap_caps_malloc(samples * sizeof(int16_t),
                                 MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
        if (p != nullptr) {
            in_internal = true;
            return p;
        }
        return static_cast<int16_t *>(
                heap_caps_malloc(samples * sizeof(int16_t), MALLOC_CAP_SPIRAM));
#else
        in_internal = true;
        return new int16_t[samples]();
#endif
    }
    int16_t *tank_           = nullptr;
    int16_t *buf_[lines]     = {};
    int w_[lines]            = {};
    int32_t z_[lines]        = {};
    uint32_t ph_[lines]      = {};
    uint32_t lfo_inc_[lines] = {};
    int32_t gain15_[lines]   = {};
    int32_t damping15_       = 7209;
    const int base_[lines]   = {1427, 1619, 1879, 2137, 2411, 2689, 2971, 3253};
    const int ap_len[ap_count]    = {211, 367, 541, 787};
    const int sign_a[lines]       = {1, 1, 1, 1, -1, -1, -1, -1};
    const int sign_b[lines]       = {1, 1, -1, -1, 1, -1, 1, -1};
    int16_t *ap_buf_[2][ap_count] = {};
    int ap_w_[2][ap_count]        = {};
    HighPass hp_l_, hp_r_;
    LowPass lp_l_, lp_r_;
    float decay_ = default_decay;
    int tap_     = default_taps;
};

} // namespace effects
