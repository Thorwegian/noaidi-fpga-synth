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
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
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

class Reverb {
public:
    // 24 kHz: a block is 1024 samples (42.7 ms); the wet is one block late.
    static constexpr std::size_t block    = 1024;
    static constexpr std::size_t period   = 2 * block; // 48 kHz samples a block
    static constexpr std::size_t fft_size = 2 * block; // 2048 complex points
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

    Reverb() : h_(max_partitions * row, 0) {
        fft_complex_init(static_cast<int>(fft_size));
        fftw_  = internal_floats(2 * fft_size);
        acc_   = psram_floats(2 * fft_size);
        acc_b_ = psram_floats(2 * fft_size);
        points_.assign(max_taps, PlateTap{});
        for (int ch = 0; ch < 2; ch++) {
            hist_[ch].assign(max_partitions * row, 0);
            hist_inv_gain_[ch].assign(max_partitions, 0.0f);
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
        free_internal_floats(fftw_);
        free_internal_floats(acc_);
        free_internal_floats(acc_b_);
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
            std::fill(hist_inv_gain_[ch].begin(), hist_inv_gain_[ch].end(),
                      0.0f);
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
    static int16_t to_i16(float v) {
        if (v >= 32767.0f) {
            return 32767;
        }
        if (v <= -32768.0f) {
            return -32768;
        }
        return static_cast<int16_t>(std::lrintf(v));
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
        ir_gain_      = peak > 0.0f ? 32767.0f / peak : 1.0f;
        float max_bin = 0.0f;
        for (int pass = 0; pass < 2; pass++) {
            if (pass == 1) {
                finish_partition_scale(max_bin);
            }
            for (std::size_t p = 0; p < partitions_; p++) {
                std::fill(fftw_, fftw_ + 2 * fft_size, 0.0f);
                for (std::size_t i = 0; i < block; i++) {
                    const std::size_t at = p * block + i;
                    if (at < length && ir[at] != 0.0f) {
                        fftw_[2 * i] = ir[at] * ir_gain_;
                    }
                }
                fft_complex(fftw_, static_cast<int>(fft_size));
                store_partition(p, pass == 0, max_bin);
#if defined(ESP_PLATFORM)
                if ((p & 7) == 7) {
                    vTaskDelay(1); // the build is long: let IDLE run
                }
#endif
            }
        }
        reset();
    }

    // Partition the generated taps: a tap list sorted by position.
    void partition(const PlateTap *points, int count) {
        float peak = 0.0f;
        for (int i = 0; i < count; i++) {
            peak = std::max(peak, std::fabs(points[i].gain));
        }
        ir_gain_      = peak > 0.0f ? 32767.0f / peak : 1.0f;
        float max_bin = 0.0f;
        for (int pass = 0; pass < 2; pass++) {
            if (pass == 1) {
                finish_partition_scale(max_bin);
            }
            std::size_t next = 0;
            for (std::size_t p = 0; p < partitions_; p++) {
                std::fill(fftw_, fftw_ + 2 * fft_size, 0.0f);
                while (next < static_cast<std::size_t>(count)
                       && points[next].pos / block == p) {
                    fftw_[2 * (points[next].pos - p * block)] +=
                            points[next].gain * ir_gain_;
                    next++;
                }
                fft_complex(fftw_, static_cast<int>(fft_size));
                store_partition(p, pass == 0, max_bin);
#if defined(ESP_PLATFORM)
                if ((p & 7) == 7) {
                    vTaskDelay(1); // the build is long: let IDLE run
                }
#endif
            }
        }
        reset();
    }

    // After the first pass has found the largest bin, the response's
    // table gets its scale and the output its factor.
    void finish_partition_scale(float max_bin) {
        g_h_         = max_bin > 0.0f ? 32767.0f / max_bin : 1.0f;
        output_gain_ = 1.0f / (g_h_ * ir_gain_ * input_gain);
    }

    // The tables are bin-major: for a bin k all the partitions' complex
    // values sit next to each other (2 * max_partitions int16 a bin), so
    // the multiply-accumulate walks memory in order once a bin.
    void store_partition(std::size_t p, bool first_pass, float &max_bin) {
        for (std::size_t k = 0; k < bins; k++) {
            if (first_pass) {
                max_bin = std::max(max_bin, std::fabs(fftw_[2 * k]));
                max_bin = std::max(max_bin, std::fabs(fftw_[2 * k + 1]));
            } else {
                int16_t *dst = &h_[(p * bins + k) * 2];
                dst[0]       = to_i16(fftw_[2 * k] * g_h_);
                dst[1]       = to_i16(fftw_[2 * k + 1] * g_h_);
            }
        }
    }

    // One block of input is complete: convolve both channels and fill the
    // output block for the next one.
    void finalize() {
        const int64_t block_start = now_us();
        uint64_t fft_us           = 0;
        uint64_t mac_us           = 0;
        hist_head_                = (hist_head_ + 1) % partitions_;
        // Forward transforms and history rows for both channels first.
        for (int ch = 0; ch < 2; ch++) {
            const int64_t t0 = now_us();
            std::fill(fftw_, fftw_ + 2 * fft_size, 0.0f);
            for (std::size_t i = 0; i < block; i++) {
                fftw_[2 * i] = in_[ch][i] * input_gain;
            }
            fft_complex(fftw_, static_cast<int>(fft_size));
            float max_bin = 0.0f;
            for (std::size_t k = 0; k < bins; k++) {
                max_bin = std::max(max_bin, std::fabs(fftw_[2 * k]));
                max_bin = std::max(max_bin, std::fabs(fftw_[2 * k + 1]));
            }
            const float row_gain = max_bin > 0.0f ? 32767.0f / max_bin : 1.0f;
            hist_inv_gain_[ch][hist_head_] = 1.0f / row_gain;
            for (std::size_t k = 0; k < bins; k++) {
                int16_t *dst = &hist_[ch][(hist_head_ * bins + k) * 2];
                dst[0]       = to_i16(fftw_[2 * k] * row_gain);
                dst[1]       = to_i16(fftw_[2 * k + 1] * row_gain);
            }
            fft_us += static_cast<uint64_t>(now_us() - t0);
        }
        const int64_t t1 = now_us();
        // Partition-major tiled MAC: the response row is loaded and
        // converted once and applied to both channels' history rows.
        for (std::size_t p = 0; p < partitions_; p++) {
            back_of_[p] = (hist_head_ + partitions_ - p) % partitions_;
            sx0_[p]     = hist_inv_gain_[0][back_of_[p]];
            sx1_[p]     = hist_inv_gain_[1][back_of_[p]];
        }
        constexpr std::size_t tile = 64;
        float ar0[tile], ai0[tile], ar1[tile], ai1[tile];
        for (std::size_t kb = 0; kb < bins; kb += tile) {
            const std::size_t n = (bins - kb) < tile ? (bins - kb) : tile;
            for (std::size_t j = 0; j < n; j++) {
                ar0[j] = 0.0f;
                ai0[j] = 0.0f;
                ar1[j] = 0.0f;
                ai1[j] = 0.0f;
            }
            for (std::size_t p = 0; p < partitions_; p++) {
                const int16_t *hp = &h_[(p * bins + kb) * 2];
                const int16_t *x0 = &hist_[0][(back_of_[p] * bins + kb) * 2];
                const int16_t *x1 = &hist_[1][(back_of_[p] * bins + kb) * 2];
                const float s0    = sx0_[p];
                const float s1    = sx1_[p];
                for (std::size_t j = 0; j < n; j++) {
                    const float hr_re = static_cast<float>(hp[2 * j]);
                    const float hr_im = static_cast<float>(hp[2 * j + 1]);
                    const float a_re  = static_cast<float>(x0[2 * j]);
                    const float a_im  = static_cast<float>(x0[2 * j + 1]);
                    const float b_re  = static_cast<float>(x1[2 * j]);
                    const float b_im  = static_cast<float>(x1[2 * j + 1]);
                    ar0[j] += s0 * (hr_re * a_re - hr_im * a_im);
                    ai0[j] += s0 * (hr_re * a_im + hr_im * a_re);
                    ar1[j] += s1 * (hr_re * b_re - hr_im * b_im);
                    ai1[j] += s1 * (hr_re * b_im + hr_im * b_re);
                }
            }
            for (std::size_t j = 0; j < n; j++) {
                acc_[2 * (kb + j)]       = ar0[j];
                acc_[2 * (kb + j) + 1]   = ai0[j];
                acc_b_[2 * (kb + j)]     = ar1[j];
                acc_b_[2 * (kb + j) + 1] = ai1[j];
            }
        }
        mac_us += static_cast<uint64_t>(now_us() - t1);
        // Inverse per channel: conjugate half, conjugate, FFT.
        for (int ch = 0; ch < 2; ch++) {
            const int64_t t2 = now_us();
            float *acc       = ch == 0 ? acc_ : acc_b_;
            for (std::size_t k = bins; k < fft_size; k++) {
                acc[2 * k]     = acc[2 * (fft_size - k)];
                acc[2 * k + 1] = -acc[2 * (fft_size - k) + 1];
            }
            for (std::size_t k = 0; k < fft_size; k++) {
                acc[2 * k + 1] = -acc[2 * k + 1];
            }
            fft_complex(acc, static_cast<int>(fft_size));
            const float scale = output_gain_ / static_cast<float>(fft_size);
            for (std::size_t i = 0; i < block; i++) {
                scratch_[i]  = tail_[ch][i] + acc[2 * i] * scale;
                tail_[ch][i] = acc[2 * (block + i)] * scale;
            }
            float previous = upsample_prev_[ch];
            for (std::size_t i = 0; i < block; i++) {
                const float v           = scratch_[i];
                pending_[ch][2 * i]     = v;
                pending_[ch][2 * i + 1] = 0.5f * (v + previous);
                previous                = v;
            }
            upsample_prev_[ch] = previous;
            fft_us += static_cast<uint64_t>(now_us() - t2);
        }
        (void) block_start;
        pending_ready_ = true;
        stat_finalises.fetch_add(1, std::memory_order_relaxed);
        stat_fft_us.fetch_add(fft_us, std::memory_order_relaxed);
        stat_mac_us.fetch_add(mac_us, std::memory_order_relaxed);
    }

    // input_gain maps the sends' +/- 8.0 to +/- 32768; g_h_ scales the
    // response's table to its own largest bin, and each history row its
    // own (hist_inv_gain_ is the inverse of that row's scale).
    static constexpr float input_gain = 4096.0f;
    float g_h_                        = 1.0f;
    float ir_gain_                    = 1.0f;
    float output_gain_                = 1.0f;

    std::size_t back_of_[max_partitions] = {};
    float sx0_[max_partitions]           = {};
    float sx1_[max_partitions]           = {};
    std::vector<PlateTap> points_; // the build's tap buffer (stack is small)
    std::vector<int16_t> h_;
    std::vector<int16_t> hist_[2];
    std::vector<float> hist_inv_gain_[2];
    float *fftw_  = nullptr;
    float *acc_   = nullptr;
    float *acc_b_ = nullptr;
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
