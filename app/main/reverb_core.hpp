// reverb_core.hpp — the plate reverb: an impulse response convolved by FFT
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// The plate's impulse response is the generated one (Thor, 22 December
// 2026: "hundreds of decaying taps at random intervals") or a dense one
// loaded later (a WAV): the convolution takes an impulse response, whatever
// made it. The convolution is uniform-partitioned overlap-add: blocks of
// `block` samples, an FFT of `fft_size` complex points, the response cut
// into partitions of one block each. The partitions' spectra and the
// input history are stored as 16-bit pairs (the memory saving: 4 bytes a
// bin, not 8; one table for the response, one a channel for the history,
// all in the PSRAM); the multiply-accumulate and the transforms are float
// (esp-dsp's FFT). The convolution runs at 24 kHz: the send is decimated
// by two (a one-pole 10 kHz low-pass first) and the wet interpolated back
// to 48 kHz; a block is 42.7 ms and the wet is one block late.
//
// The input passes a one-pole high-pass (default 350 Hz) and low-pass
// (14 kHz) first, so the wet has little bass and stays bright.
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

#include "effects_core.hpp"
#include "fft_complex.hpp"

#if defined(ESP_PLATFORM)
#include "esp_heap_caps.h"
#include "esp_timer.h"
#endif

namespace effects {

// The FFT's working buffers live in the internal RAM: the transforms run
// off them every block, and the external RAM's latency halves the speed of
// an FFT (or a walk of the spectrum) that misses the cache.
inline float *internal_floats(std::size_t n) {
#if defined(ESP_PLATFORM)
    return static_cast<float *>(heap_caps_aligned_calloc(
            16, n, sizeof(float), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
#else
    return new float[n]();
#endif
}

inline float *psram_floats(std::size_t n) {
#if defined(ESP_PLATFORM)
    return static_cast<float *>(
            heap_caps_aligned_calloc(16, n, sizeof(float), MALLOC_CAP_SPIRAM));
#else
    return new float[n]();
#endif
}

inline void free_internal_floats(float *p) {
#if defined(ESP_PLATFORM)
    heap_caps_free(p);
#else
    delete[] p;
#endif
}


inline int16_t *internal_i16(std::size_t n) {
#if defined(ESP_PLATFORM)
    return static_cast<int16_t *>(heap_caps_aligned_calloc(
            16, n, sizeof(int16_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
#else
    return new int16_t[n]();
#endif
}

inline void free_internal_i16(int16_t *p) {
#if defined(ESP_PLATFORM)
    heap_caps_free(p);
#else
    delete[] p;
#endif
}

inline int64_t now_us() {
#if defined(ESP_PLATFORM)
    return esp_timer_get_time();
#else
    return 0;
#endif
}

// The reverb's own sample rate: the send is decimated by two from 48 kHz
// and the wet interpolated back up.
inline constexpr float reverb_rate = 24000.0f;

// A generated plate tap: a position in the decay window and its gain.
struct PlateTap {
    uint32_t pos;
    float gain;
};

// The generated plate: `taps` decaying taps at random positions across
// the decay window (the envelope falling 60 dB across it), random signs,
// the sum of the squares normalised to one. Sorted by position; returns
// how many (taps is clamped to 1..1000).
inline int make_plate_taps(float decay_seconds, int taps, PlateTap *out) {
    if (decay_seconds < 0.3f) {
        decay_seconds = 0.3f;
    }
    if (decay_seconds > 6.0f) {
        decay_seconds = 6.0f;
    }
    taps = taps < 1 ? 1 : (taps > 1000 ? 1000 : taps);
    const std::size_t window =
            static_cast<std::size_t>(decay_seconds * reverb_rate);
    uint32_t state    = 0x9E3779B9u;
    const auto random = [&state]() {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        return state;
    };
    float energy = 0.0f;
    for (int t = 0; t < taps; t++) {
        const uint32_t pos = random() % window;
        const float env    = std::exp(-6.9078f * static_cast<float>(pos)
                                      / static_cast<float>(window));
        const float sign   = (random() & 1u) ? -1.0f : 1.0f;
        const float magnitude =
                0.25f
                + 0.75f * static_cast<float>(random() & 0xFFFFu) / 65535.0f;
        out[t].pos  = pos;
        out[t].gain = sign * env * magnitude;
        energy += out[t].gain * out[t].gain;
    }
    if (energy > 0.0f) {
        const float scale = 1.0f / std::sqrt(energy);
        for (int t = 0; t < taps; t++) {
            out[t].gain *= scale;
        }
    }
    std::sort(out, out + taps, [](const PlateTap &a, const PlateTap &b) {
        return a.pos < b.pos;
    });
    return taps;
}

// The same plate as a dense impulse response (the tests' reference; the
// firmware builds the partitions straight from the taps).
inline std::vector<float> make_plate_ir(float decay_seconds, int taps) {
    if (decay_seconds < 0.3f) {
        decay_seconds = 0.3f;
    }
    if (decay_seconds > 6.0f) {
        decay_seconds = 6.0f;
    }
    PlateTap points[1000];
    const int n = make_plate_taps(decay_seconds, taps, points);
    const std::size_t window =
            static_cast<std::size_t>(decay_seconds * reverb_rate);
    std::vector<float> ir(window, 0.0f);
    for (int i = 0; i < n; i++) {
        ir[points[i].pos] += points[i].gain;
    }
    return ir;
}

// W_2048^k = cos - j sin for the real transforms' unpack and pack steps.
struct Twiddle {
    float c;
    float s;
};

inline const Twiddle *twiddle_2048() {
    static Twiddle table[1024];
    static bool built = false;
    if (!built) {
        for (int k = 0; k < 1024; k++) {
            const double a = 2.0 * 3.14159265358979323846 * k / 2048.0;
            table[k].c     = static_cast<float>(std::cos(a));
            table[k].s     = static_cast<float>(std::sin(a));
        }
        built = true;
    }
    return table;
}

inline int bit_length(uint32_t v) {
    int n = 0;
    while (v != 0) {
        v >>= 1;
        n++;
    }
    return n;
}

inline int16_t clamp16(int32_t v) {
    if (v > 32767) {
        return 32767;
    }
    if (v < -32768) {
        return -32768;
    }
    return static_cast<int16_t>(v);
}

class Reverb {
public:
    // 24 kHz: a block is 1024 samples (42.7 ms); the wet is one block late.
    static constexpr std::size_t block    = 1024;
    static constexpr std::size_t period   = 2 * block; // 48 kHz samples a block
    static constexpr std::size_t fft_size = 2 * block; // 2048 real samples
    static constexpr std::size_t bins     = fft_size / 2 + 1; // 1025
    static constexpr std::size_t row =
            bins * 2; // int16 in a partition's spectrum
    static constexpr float max_decay_seconds = 6.0f;
    static constexpr float min_decay_seconds = 0.3f;
    static constexpr int max_taps            = 1000;
    static constexpr int default_taps        = 400;
    static constexpr float default_decay     = 1.5f;
    static constexpr float default_highpass  = 350.0f;
    static constexpr float default_lowpass   = 14000.0f;
    static constexpr std::size_t max_partitions =
            (static_cast<std::size_t>(max_decay_seconds * reverb_rate) + block
             - 1)
            / block;
    // The multiply-accumulate's fixed head-room: products are shifted this
    // far before they are summed (a complex product can fill int32).
    static constexpr int mac_headroom = 6;

    Reverb() : h_(max_partitions * row, 0) {
        z_  = internal_floats(2 * block);
        rf_ = internal_floats(2 * block);
        q_  = internal_i16(2 * block);
        xr_.assign(bins, 0.0f);
        xi_.assign(bins, 0.0f);
        mr_.assign(bins, 0);
        mi_.assign(bins, 0);
        spec_.assign(2 * bins, 0);
        h_exp_.assign(max_partitions, 0);
        points_.assign(max_taps, PlateTap{});
        for (int ch = 0; ch < 2; ch++) {
            hist_[ch].assign(max_partitions * row, 0);
            hist_exp_[ch].assign(max_partitions, 0);
            in_[ch].assign(block, 0.0f);
            out_[ch].assign(period, 0.0f);
            pending_[ch].assign(period, 0.0f);
            tail_[ch].assign(block, 0.0f);
        }
        scratch_.assign(block, 0.0f);
        dec_l_.set_corner(decimator_corner);
        dec_r_.set_corner(decimator_corner);
        set_tone(default_highpass, default_lowpass);
        build(default_decay, default_taps);
    }

    ~Reverb() {
        free_internal_floats(z_);
        free_internal_floats(rf_);
        free_internal_i16(q_);
    }

    Reverb(const Reverb &)            = delete;
    Reverb &operator=(const Reverb &) = delete;

    // The generated plate's impulse response, partitioned straight from
    // the taps (no dense copy: the build runs with the TDM task's heap).
    void build(float decay_seconds, int taps) {
        if (decay_seconds < min_decay_seconds) {
            decay_seconds = min_decay_seconds;
        }
        if (decay_seconds > max_decay_seconds) {
            decay_seconds = max_decay_seconds;
        }
        taps   = taps < 1 ? 1 : (taps > max_taps ? max_taps : taps);
        decay_ = decay_seconds;
        tap_   = taps;
        const std::size_t window =
                static_cast<std::size_t>(decay_seconds * reverb_rate);
        partitions_ = (window + block - 1) / block;
        if (partitions_ == 0) {
            partitions_ = 1;
        }
        const int n = make_plate_taps(decay_seconds, taps, points_.data());
        partition(points_.data(), n);
    }

    // A dense impulse response instead (a WAV, later): up to the maximum tail.
    void load_ir(const float *ir, std::size_t length) {
        const std::size_t limit = max_partitions * block;
        if (length > limit) {
            length = limit;
        }
        partition(ir, length);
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
        return tap_;
    }
    std::size_t partitions() const {
        return partitions_;
    }

    // Where a finalise's time goes (the console prints them).
    inline static std::atomic<uint32_t> stat_finalises{0};
    inline static std::atomic<uint64_t> stat_fft_us{0};
    inline static std::atomic<uint64_t> stat_mac_us{0};

    // Adds the wet signal to out_l/out_r and advances the block buffers.
    void process(const float *in_l, const float *in_r, float *out_l,
                 float *out_r, std::size_t frames) {
        for (std::size_t i = 0; i < frames; i++) {
            out_l[i] += out_[0][read_];
            out_r[i] += out_[1][read_];
            read_++;
            // The tone filters and the decimator run at 48 kHz; every
            // second sample goes on to the 24 kHz block.
            const float l =
                    dec_l_.process(lp_l_.process(hp_l_.process(in_l[i])));
            const float r =
                    dec_r_.process(lp_r_.process(hp_r_.process(in_r[i])));
            if (half_ == 0) {
                in_[0][fill_] = l;
                in_[1][fill_] = r;
                fill_++;
                if (fill_ == block) {
                    finalize();
                    fill_ = 0;
                }
            }
            half_ ^= 1;
            if (read_ == period) {
                // The next block's wet takes over from its first sample.
                if (pending_ready_) {
                    out_[0].swap(pending_[0]);
                    out_[1].swap(pending_[1]);
                    pending_ready_ = false;
                }
                read_ = 0;
            }
        }
    }

    void reset() {
        for (int ch = 0; ch < 2; ch++) {
            std::fill(hist_[ch].begin(), hist_[ch].end(), int16_t{0});
            std::fill(hist_exp_[ch].begin(), hist_exp_[ch].end(), 0);
            std::fill(in_[ch].begin(), in_[ch].end(), 0.0f);
            std::fill(out_[ch].begin(), out_[ch].end(), 0.0f);
            std::fill(pending_[ch].begin(), pending_[ch].end(), 0.0f);
            std::fill(tail_[ch].begin(), tail_[ch].end(), 0.0f);
        }
        fill_             = 0;
        read_             = 0;
        half_             = 0;
        hist_head_        = 0;
        upsample_prev_[0] = 0.0f;
        upsample_prev_[1] = 0.0f;
        pending_ready_    = false;
        hp_l_.reset();
        hp_r_.reset();
        lp_l_.reset();
        lp_r_.reset();
        dec_l_.reset();
        dec_r_.reset();
    }

private:
    // Quantise one block of samples to int16 with a power-of-two gain:
    // 2^k_in, the largest that keeps the block inside int16. q_[0..block-1]
    // gets the block; the rest of the 2048 is zeroes.
    int quantise(const float *block_samples, float scale) {
        float peak = 0.0f;
        for (std::size_t i = 0; i < block; i++) {
            peak = std::max(peak, std::fabs(block_samples[i] * scale));
        }
        int k_in = 0;
        if (peak > 0.0f) {
            int e = 0;
            std::frexp(peak, &e); // peak in [0.5, 1) * 2^e
            k_in = 15 - e;
        }
        const float g = std::ldexp(1.0f, k_in);
        for (std::size_t i = 0; i < block; i++) {
            q_[i] = clamp16(static_cast<int32_t>(
                    std::lrintf(block_samples[i] * scale * g)));
        }
        std::fill(q_ + block, q_ + 2 * block, int16_t{0});
        return k_in;
    }

    // The real-input forward transform: q_ (2048 real int16, second half 0)
    // via a 1024-point complex fc32 FFT of the packed pairs. On return
    // xr_[k] + j xi_[k] = DFT_2048(q_)[k] (unscaled), k = 0..1024.
    void forward() {
        for (std::size_t i = 0; i < 2 * block; i++) {
            z_[i] = static_cast<float>(q_[i]);
        }
        fft_complex(z_, static_cast<int>(block));
        const Twiddle *tw = twiddle_2048();
        for (std::size_t k = 0; k < block; k++) {
            const std::size_t k2 = (block - k) & (block - 1);
            const float zr       = z_[2 * k];
            const float zi       = z_[2 * k + 1];
            const float z2r      = z_[2 * k2];
            const float z2i      = z_[2 * k2 + 1];
            const float er       = 0.5f * (zr + z2r);
            const float ei       = 0.5f * (zi - z2i);
            const float orr      = 0.5f * (zi + z2i);
            const float oi       = 0.5f * (z2r - zr);
            const float c        = tw[k].c;
            const float s        = tw[k].s;
            xr_[k]               = er + orr * c + oi * s;
            xi_[k]               = ei + oi * c - orr * s;
        }
        xr_[block] = z_[0] - z_[1]; // bin 1024: Z0.re - Z0.im
        xi_[block] = 0.0f;
    }

    // The real-input inverse: spec_ (int16 complex bins 0..1024, Hermitian)
    // to the 2048 real samples r. The gain is left to the caller's scale.
    void inverse(const int16_t *spec, float *r) {
        const Twiddle *tw = twiddle_2048();
        for (std::size_t k = 0; k < block; k++) {
            const float ar = static_cast<float>(spec[2 * k]);
            const float ai = static_cast<float>(spec[2 * k + 1]);
            float br, bi;
            if (k == 0) {
                br = static_cast<float>(spec[2 * block]);
                bi = 0.0f;
            } else {
                const std::size_t j = block - k;
                br                  = static_cast<float>(spec[2 * j]);
                bi                  = -static_cast<float>(spec[2 * j + 1]);
            }
            const float er  = ar + br;
            const float ei  = ai + bi;
            const float dr  = ar - br;
            const float di  = ai - bi;
            const float orr = dr * tw[k].c - di * tw[k].s;
            const float oi  = dr * tw[k].s + di * tw[k].c;
            z_[2 * k]       = er - oi;
            z_[2 * k + 1]   = ei + orr;
        }
        for (std::size_t k = 0; k < block; k++) {
            z_[2 * k + 1] = -z_[2 * k + 1];
        }
        fft_complex(z_, static_cast<int>(block));
        for (std::size_t k = 0; k < block; k++) {
            r[2 * k]     = z_[2 * k];
            r[2 * k + 1] = -z_[2 * k + 1];
        }
    }

    // Find the power-of-two exponent e that brings the float spectrum
    // (xr_, xi_ over `count` bins) into int16: the true value is row * 2^e.
    // Returns e and leaves the conversion factor in norm_scale_.
    int normalise_shift(std::size_t count) {
        float m = 0.0f;
        for (std::size_t k = 0; k < count; k++) {
            m = std::max(m, std::fabs(xr_[k]));
            m = std::max(m, std::fabs(xi_[k]));
        }
        normalise_zero_ = (m == 0.0f);
        if (normalise_zero_) {
            norm_scale_ = 0.0f;
            return 0;
        }
        int ex = 0;
        std::frexp(m, &ex); // m = f * 2^ex, f in [0.5, 1)
        const int e = ex - 15;
        norm_scale_ = std::ldexp(1.0f, -e);
        return e;
    }

    // An int32 value divided by 2^e, rounded, clamped to int16.
    static int16_t shifted_round(int32_t v, int e) {
        if (e <= 0) {
            return clamp16(v << (-e));
        }
        const int32_t half = 1 << (e - 1);
        return clamp16((v + (v >= 0 ? half : -half)) >> e);
    }

    static int16_t row_value(float v, float scale) {
        return clamp16(static_cast<int32_t>(std::lrintf(v * scale)));
    }

    // Partition a dense impulse response; `length` samples.
    void partition(const float *ir, std::size_t length) {
        partitions_ = (length + block - 1) / block;
        if (partitions_ == 0) {
            partitions_ = 1;
        }
        float peak = 0.0f;
        for (std::size_t i = 0; i < length; i++) {
            peak = std::max(peak, std::fabs(ir[i]));
        }
        int k_scale = 0;
        float scale = 0.0f;
        if (peak > 0.0f) {
            int e = 0;
            std::frexp(peak, &e);
            k_scale = 15 - e;
            scale   = std::ldexp(1.0f, k_scale);
        }
        for (std::size_t p = 0; p < partitions_; p++) {
            for (std::size_t i = 0; i < block; i++) {
                const std::size_t at = p * block + i;
                q_[i] = at < length ? clamp16(static_cast<int32_t>(
                                              std::lrintf(ir[at] * scale)))
                                    : int16_t{0};
            }
            std::fill(q_ + block, q_ + 2 * block, int16_t{0});
            forward();
            const int e = normalise_shift(bins);
            for (std::size_t k = 0; k < bins; k++) {
                h_[(k * max_partitions + p) * 2] =
                        row_value(xr_[k], norm_scale_);
                h_[(k * max_partitions + p) * 2 + 1] =
                        row_value(xi_[k], norm_scale_);
            }
            h_exp_[p] = normalise_zero_ ? -10000 : e - k_scale;
        }
        reset();
    }

    // Partition the generated taps: a tap list sorted by position.
    void partition(const PlateTap *points, int count) {
        float peak = 0.0f;
        for (int i = 0; i < count; i++) {
            peak = std::max(peak, std::fabs(points[i].gain));
        }
        int k_scale = 0;
        float scale = 0.0f;
        if (peak > 0.0f) {
            int e = 0;
            std::frexp(peak, &e);
            k_scale = 15 - e;
            scale   = std::ldexp(1.0f, k_scale);
        }
        float part[block];
        std::size_t next = 0;
        for (std::size_t p = 0; p < partitions_; p++) {
            std::fill(part, part + block, 0.0f);
            while (next < static_cast<std::size_t>(count)
                   && points[next].pos / block == p) {
                part[points[next].pos - p * block] += points[next].gain;
                next++;
            }
            for (std::size_t i = 0; i < block; i++) {
                q_[i] = clamp16(
                        static_cast<int32_t>(std::lrintf(part[i] * scale)));
            }
            std::fill(q_ + block, q_ + 2 * block, int16_t{0});
            forward();
            const int e = normalise_shift(bins);
            for (std::size_t k = 0; k < bins; k++) {
                h_[(k * max_partitions + p) * 2] =
                        row_value(xr_[k], norm_scale_);
                h_[(k * max_partitions + p) * 2 + 1] =
                        row_value(xi_[k], norm_scale_);
            }
            h_exp_[p] = normalise_zero_ ? -10000 : e - k_scale;
        }
        reset();
    }

    // One block of input is complete: convolve both channels and fill the
    // output block for the next one.
    void finalize() {
        const int64_t block_start = now_us();
        uint64_t fft_us           = 0;
        uint64_t mac_us           = 0;
        hist_head_                = (hist_head_ + 1) % partitions_;
        for (int ch = 0; ch < 2; ch++) {
            const int64_t t0 = now_us();
            // Quantise the block, forward transform, store the row.
            const int k_in = quantise(in_[ch].data(), 4096.0f);
            forward();
            const int e_row = normalise_shift(bins);
            for (std::size_t k = 0; k < bins; k++) {
                int16_t *dst =
                        &hist_[ch][(k * max_partitions + hist_head_) * 2];
                dst[0] = row_value(xr_[k], norm_scale_);
                dst[1] = row_value(xi_[k], norm_scale_);
            }
            // true spectrum = row * 2^(e_row) * 2^10 / 2^k_in
            hist_exp_[ch][hist_head_] = normalise_zero_ ? -10000 : e_row - k_in;

            const int64_t t1 = now_us();
            std::size_t back_of[max_partitions];
            int exp_of[max_partitions];
            int emax   = -1000;
            float full = 0.0f;
            for (std::size_t p = 0; p < partitions_; p++) {
                back_of[p] = (hist_head_ + partitions_ - p) % partitions_;
                exp_of[p]  = h_exp_[p] + hist_exp_[ch][back_of[p]];
                emax       = std::max(emax, exp_of[p]);
            }
            for (std::size_t k = 0; k < bins; k++) {
                int32_t ar          = 0;
                int32_t ai          = 0;
                const int16_t *hbin = &h_[k * max_partitions * 2];
                const int16_t *xbin = &hist_[ch][k * max_partitions * 2];
                for (std::size_t p = 0; p < partitions_; p++) {
                    const int16_t *hp = hbin + 2 * p;
                    const int16_t *xp = xbin + 2 * back_of[p];
                    const int32_t hr  = hp[0];
                    const int32_t hi  = hp[1];
                    const int32_t xr  = xp[0];
                    const int32_t xi  = xp[1];
                    const int32_t pr  = hr * xr - hi * xi;
                    const int32_t pi  = hr * xi + hi * xr;
                    const int s       = emax - exp_of[p] + mac_headroom;
                    ar += pr >> s;
                    ai += pi >> s;
                }
                mr_[k] = ar;
                mi_[k] = ai;
            }
            const int64_t t2 = now_us();
            mac_us += static_cast<uint64_t>(t2 - t1);

            // Normalise the accumulated sum to int16 for the inverse.
            // The true product sum is the accumulated value times
            // 2^(emax + mac_headroom).
            int32_t m = 0;
            for (std::size_t k = 0; k < bins; k++) {
                m = std::max(m, std::abs(mr_[k]));
                m = std::max(m, std::abs(mi_[k]));
            }
            const int e_out =
                    m == 0 ? 0 : bit_length(static_cast<uint32_t>(m)) - 15;
            for (std::size_t k = 0; k < bins; k++) {
                spec_[2 * k]     = shifted_round(mr_[k], e_out);
                spec_[2 * k + 1] = shifted_round(mi_[k], e_out);
            }
            inverse(spec_.data(), rf_);
            // rf_ now holds 2048 real samples: the 24 kHz block.
            // True value: sample * 2^(emax+headroom) * 2^e_out * gain.
            const float g = std::ldexp(1.0f, emax + mac_headroom + e_out)
                            * inverse_gain;
            for (std::size_t i = 0; i < block; i++) {
                scratch_[i]  = tail_[ch][i] + rf_[i] * g;
                tail_[ch][i] = rf_[block + i] * g;
            }
            float previous = upsample_prev_[ch];
            for (std::size_t i = 0; i < block; i++) {
                const float v           = scratch_[i];
                pending_[ch][2 * i]     = v;
                pending_[ch][2 * i + 1] = 0.5f * (v + previous);
                previous                = v;
            }
            upsample_prev_[ch] = previous;
            fft_us += static_cast<uint64_t>(t1 - t0)
                      + static_cast<uint64_t>(now_us() - t2);
        }
        pending_ready_ = true;
        stat_finalises.fetch_add(1, std::memory_order_relaxed);
        stat_fft_us.fetch_add(fft_us, std::memory_order_relaxed);
        stat_mac_us.fetch_add(mac_us, std::memory_order_relaxed);
        (void) block_start;
    }

    // Calibration: the inverse transform's gain (see reverb_test).
    // inverse() returns 2048 * the normalised IDFT; the sends carry
    // 4096x the audio (input_gain), so 2048 * 4096.
    static constexpr float inverse_gain = 1.0f / (2048.0f * 4096.0f);

    std::vector<PlateTap> points_; // the build's tap buffer (stack is small)
    std::vector<int16_t> h_;
    std::vector<int16_t> hist_[2];
    std::vector<int> hist_exp_[2];
    std::vector<int> h_exp_;
    std::vector<float> xr_, xi_;
    std::vector<int32_t> mr_, mi_;
    std::vector<int16_t> spec_;
    float *rf_           = nullptr;
    float norm_scale_    = 1.0f;
    bool normalise_zero_ = false;
    float *z_            = nullptr;
    int16_t *q_          = nullptr;
    std::vector<float> in_[2], out_[2], pending_[2], tail_[2];
    bool pending_ready_ = false;
    std::vector<float> scratch_;
    LowPass dec_l_, dec_r_;
    float upsample_prev_[2]                 = {0.0f, 0.0f};
    int half_                               = 0;
    static constexpr float decimator_corner = 10000.0f;
    std::size_t partitions_                 = 0;
    std::size_t hist_head_                  = 0;
    std::size_t fill_                       = 0;
    std::size_t read_                       = 0;
    float decay_                            = default_decay;
    int tap_                                = default_taps;
    HighPass hp_l_, hp_r_;
    LowPass lp_l_, lp_r_;
};

} // namespace effects
