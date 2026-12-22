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
#include "dsps_dotprod.h"
#endif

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

inline float *aligned_floats(std::size_t n) {
#if defined(ESP_PLATFORM)
    return static_cast<float *>(
            heap_caps_aligned_calloc(16, n, sizeof(float), MALLOC_CAP_SPIRAM));
#else
    return new float[n]();
#endif
}

inline void free_aligned_floats(float *p, std::size_t n) {
#if defined(ESP_PLATFORM)
    heap_caps_free(p);
    (void) n;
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
    static constexpr float max_decay_seconds = 6.0f;
    static constexpr float min_decay_seconds = 0.3f;
    static constexpr int max_taps            = 1000;
    static constexpr int default_taps        = 400;
    static constexpr float default_decay     = 1.5f;
    static constexpr float default_highpass  = 350.0f;
    static constexpr float default_lowpass   = 14000.0f;
    // The input's scale: +/- 8.0 (the sends) maps to +/- 32768 in int16.
    static constexpr float input_gain = 4096.0f;

    Reverb() {
        z_  = internal_floats(2 * block);
        rf_ = internal_floats(2 * block);
        q_  = internal_i16(2 * block);
        xr_.assign(bins, 0.0f);
        xi_.assign(bins, 0.0f);
        spec_.assign(2 * bins, 0);
        points_.assign(max_taps, PlateTap{});
        for (int ch = 0; ch < 2; ch++) {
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
        release_tables();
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
        pad_        = (partitions_ + 3) & ~static_cast<std::size_t>(3);
        const int n = make_plate_taps(decay_seconds, taps, points_.data());
        partition(points_.data(), n);
    }

    // A dense impulse response instead (a WAV, later): up to the maximum tail.
    void load_ir(const float *ir, std::size_t length) {
        const std::size_t limit =
                static_cast<std::size_t>(max_decay_seconds * reverb_rate);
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
            if (hist_re_[ch] != nullptr) {
                std::fill(hist_re_[ch], hist_re_[ch] + table_floats_, 0.0f);
                std::fill(hist_im_[ch], hist_im_[ch] + table_floats_, 0.0f);
            }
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
    static int16_t clamp16(int32_t v) {
        if (v > 32767) {
            return 32767;
        }
        if (v < -32768) {
            return -32768;
        }
        return static_cast<int16_t>(v);
    }

    // The library's float dot product: the S3 asm vector path (or its
    // scalar fallback when the length or the pointers are not aligned).
    static float dot_f32(const float *a, const float *b, int n) {
#if defined(ESP_PLATFORM)
        float out = 0.0f;
        dsps_dotprod_f32(a, b, &out, n);
        return out;
#else
        float out = 0.0f;
        for (int i = 0; i < n; i++) {
            out += a[i] * b[i];
        }
        return out;
#endif
    }

    // Tables for the real unpack/pack (float now) and the fixed-point
    // quantisation: W_2048^k = cos - j sin.
    struct Twiddle {
        float c;
        float s;
    };

    static const Twiddle *twiddle_2048() {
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

    // Quantise one block of samples to int16 at the fixed input scale.
    void quantise(const float *block_samples) {
        for (std::size_t i = 0; i < block; i++) {
            q_[i] = clamp16(static_cast<int32_t>(
                    std::lrintf(block_samples[i] * input_gain)));
        }
        std::fill(q_ + block, q_ + 2 * block, int16_t{0});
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
        xr_[block] = z_[0] - z_[1];
        xi_[block] = 0.0f;
    }

    // The real-input inverse: spec_ (int16 complex bins 0..1024, Hermitian)
    // to the 2048 real samples r. r = 2048 * IDFT_2048(spec).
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

    // Find the power-of-two exponent e that brings the float spectrum into
    // int16: the true value is row * 2^e. Leaves the conversion factor in
    // norm_scale_.
    int normalise_shift(std::size_t count) {
        float m = 0.0f;
        for (std::size_t k = 0; k < count; k++) {
            m = std::max(m, std::fabs(xr_[k]));
            m = std::max(m, std::fabs(xi_[k]));
        }
        if (m == 0.0f) {
            norm_scale_ = 0.0f;
            return 0;
        }
        int ex = 0;
        std::frexp(m, &ex);
        const int e = ex - 15;
        norm_scale_ = std::ldexp(1.0f, -e);
        return e;
    }

    static int16_t row_value(float v, float scale) {
        return clamp16(static_cast<int32_t>(std::lrintf(v * scale)));
    }

    // Allocate the spectral tables: the partition count is padded to a
    // multiple of 4 (the vector dot product's length condition) and every
    // table is 16-byte aligned (its pointer condition).
    void allocate_tables() {
        const std::size_t n = bins * pad_;
        release_tables();
        hfr_ = aligned_floats(n);
        hfi_ = aligned_floats(n);
        for (int ch = 0; ch < 2; ch++) {
            hist_re_[ch] = aligned_floats(n);
            hist_im_[ch] = aligned_floats(n);
        }
        table_floats_ = n;
    }

    void release_tables() {
        if (hfr_ != nullptr) {
            free_aligned_floats(hfr_, table_floats_);
            free_aligned_floats(hfi_, table_floats_);
            for (int ch = 0; ch < 2; ch++) {
                free_aligned_floats(hist_re_[ch], table_floats_);
                free_aligned_floats(hist_im_[ch], table_floats_);
            }
            hfr_ = hfi_ = nullptr;
            hist_re_[0] = hist_re_[1] = nullptr;
            hist_im_[0] = hist_im_[1] = nullptr;
        }
    }

    // Store partition p's spectrum (column p: age p, the same column the
    // history window uses for the block p blocks back).
    void store_partition(std::size_t p) {
        for (std::size_t k = 0; k < bins; k++) {
            hfr_[k * pad_ + p] = xr_[k];
            hfi_[k * pad_ + p] = xi_[k];
        }
    }

    // Partition a dense impulse response; `length` samples.
    void partition(const float *ir, std::size_t length) {
        partitions_ = (length + block - 1) / block;
        if (partitions_ == 0) {
            partitions_ = 1;
        }
        pad_       = (partitions_ + 3) & ~static_cast<std::size_t>(3);
        float peak = 0.0f;
        for (std::size_t i = 0; i < length; i++) {
            peak = std::max(peak, std::fabs(ir[i]));
        }
        int k_ir = 0;
        if (peak > 0.0f) {
            int e = 0;
            std::frexp(peak, &e);
            k_ir = 15 - e;
        }
        ir_scale_ = std::ldexp(1.0f, k_ir);
        allocate_tables();
        for (std::size_t p = 0; p < partitions_; p++) {
            for (std::size_t i = 0; i < block; i++) {
                const std::size_t at = p * block + i;
                q_[i] = at < length ? clamp16(static_cast<int32_t>(
                                              std::lrintf(ir[at] * ir_scale_)))
                                    : int16_t{0};
            }
            std::fill(q_ + block, q_ + 2 * block, int16_t{0});
            forward();
            store_partition(p);
        }
        reset();
    }

    // Partition the generated taps: a tap list sorted by position.
    void partition(const PlateTap *points, int count) {
        float peak = 0.0f;
        for (int i = 0; i < count; i++) {
            peak = std::max(peak, std::fabs(points[i].gain));
        }
        int k_ir = 0;
        if (peak > 0.0f) {
            int e = 0;
            std::frexp(peak, &e);
            k_ir = 15 - e;
        }
        ir_scale_ = std::ldexp(1.0f, k_ir);
        allocate_tables();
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
                        static_cast<int32_t>(std::lrintf(part[i] * ir_scale_)));
            }
            std::fill(q_ + block, q_ + 2 * block, int16_t{0});
            forward();
            store_partition(p);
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
            quantise(in_[ch].data());
            forward();
            // Slide the history window down one slot: column 0 is the
            // newest block, column p the block p blocks back.
            for (std::size_t k = 0; k < bins; k++) {
                float *rr = &hist_re_[ch][k * pad_];
                float *ii = &hist_im_[ch][k * pad_];
                for (std::size_t a = partitions_ - 1; a > 0; a--) {
                    rr[a] = rr[a - 1];
                    ii[a] = ii[a - 1];
                }
                rr[0] = xr_[k];
                ii[0] = xi_[k];
            }
            const int64_t t1 = now_us();

            // The dot products run over the padded row (a multiple of 4,
            // 16-byte aligned): every call takes the vector path.
            for (std::size_t k = 0; k < bins; k++) {
                const float *hr  = &hfr_[k * pad_];
                const float *hi  = &hfi_[k * pad_];
                const float *xrb = &hist_re_[ch][k * pad_];
                const float *xib = &hist_im_[ch][k * pad_];
                const float d_rr = dot_f32(hr, xrb, static_cast<int>(pad_));
                const float d_ri = dot_f32(hr, xib, static_cast<int>(pad_));
                const float d_ir = dot_f32(hi, xrb, static_cast<int>(pad_));
                const float d_ii = dot_f32(hi, xib, static_cast<int>(pad_));
                xr_[k]           = d_rr - d_ii;
                xi_[k]           = d_ri + d_ir;
            }
            const int64_t t2 = now_us();
            mac_us += static_cast<uint64_t>(t2 - t1);

            const int e_out = normalise_shift(bins);
            for (std::size_t k = 0; k < bins; k++) {
                spec_[2 * k]     = row_value(xr_[k], norm_scale_);
                spec_[2 * k + 1] = row_value(xi_[k], norm_scale_);
            }
            inverse(spec_.data(), rf_);
            // rf_ = 2048 * IDFT(spec); spec * 2^e_out is the product sum
            // (in the scaled units: input_gain * ir_scale_ times the
            // convolution result).
            const float g = std::ldexp(1.0f, e_out)
                            / (2048.0f * input_gain * ir_scale_);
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

    std::vector<PlateTap> points_;
    float *hfr_        = nullptr; // H spectra: bin-major, planar, pad_ a row
    float *hfi_        = nullptr;
    float *hist_re_[2] = {nullptr, nullptr}; // history window, bin-major
    float *hist_im_[2] = {nullptr, nullptr};
    std::size_t table_floats_ = 0;
    std::vector<float> xr_, xi_; // work: spectrum (bins)
    std::vector<int16_t> spec_;  // int16 spectrum for the inverse
    float *z_         = nullptr;
    float *rf_        = nullptr;
    int16_t *q_       = nullptr;
    float ir_scale_   = 1.0f;
    float norm_scale_ = 1.0f;
    std::vector<float> in_[2], out_[2], pending_[2], tail_[2];
    bool pending_ready_ = false;
    std::vector<float> scratch_;
    LowPass dec_l_, dec_r_;
    float upsample_prev_[2]                 = {0.0f, 0.0f};
    int half_                               = 0;
    static constexpr float decimator_corner = 10000.0f;
    std::size_t partitions_                 = 0;
    std::size_t pad_                        = 0;
    std::size_t hist_head_                  = 0;
    std::size_t fill_                       = 0;
    std::size_t read_                       = 0;
    float decay_                            = default_decay;
    int tap_                                = default_taps;
    HighPass hp_l_, hp_r_;
    LowPass lp_l_, lp_r_;
};

} // namespace effects
