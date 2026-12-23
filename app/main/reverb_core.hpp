// reverb_core.hpp — the plate reverb: an impulse response convolved by FFT
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// The plate's impulse response is exponentially decaying white noise: a
// random value at every sample, under an envelope that is 60 dB down at
// the decay time. A dense response costs the convolution nothing over a
// sparse one, and a longer decay is the same noise under a longer envelope.
// The noise comes in three kinds for listening to side by side (Noise,
// effects_state.hpp): values of any size, signs of one size, and velvet
// noise (Karjalainen and Järveläinen 2007: one signed pulse a frame).
// The plate's tone (a one-pole high-pass and low-pass) is filtered into the
// response as it is generated, which is the same filter on the send at no
// cost a sample: the wet has little bass.
//
// The convolution is uniform-partitioned overlap-add: blocks of `block`
// samples, an FFT of `fft_size` complex points, the response cut into
// partitions of one block each. The partitions' spectra and the input
// history are stored as 16-bit pairs (the memory saving: 4 bytes a bin, not
// 8; one table for the response, one a channel for the history, all in the
// PSRAM); the multiply-accumulate and the transforms are float (esp-dsp's
// FFT). The convolution runs at 24 kHz: the send is decimated by two (a
// one-pole 10 kHz low-pass first) and the wet interpolated back to 48 kHz;
// a block is 85.3 ms and the wet is one block late.
//
// The work is spread over the block. Every partition but the first meets
// blocks that are already in the history, so their products for the next
// wet block are summed a slice of bins at a time while its input arrives.
// The end of the block is left with the transforms and the first partition.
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
#include "effects_state.hpp"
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

// The plate's impulse response, a sample at a time: white noise under an
// exponential envelope that is 60 dB down at the end of the decay window,
// then the plate's tone filters at the reverb's rate. The noise does not
// depend on the decay: a longer decay is the same plate, longer.
class PlateResponse {
public:
    static constexpr float highpass_hz = 350.0f;
    // The corner is above this rate's 12 kHz band edge, so it takes under
    // half a dB off the top.
    static constexpr float lowpass_hz = 14000.0f;

    // Velvet noise's frame: 12 samples at 24 kHz is 2000 pulses a second,
    // the top of the range the noise is reported smooth from (1500 to
    // 2000, full band).
    static constexpr uint32_t velvet_frame = 12;

    explicit PlateResponse(float decay_seconds, Noise kind = Noise::uniform)
        : length_(static_cast<std::size_t>(decay_seconds * reverb_rate)),
          step_(std::exp(-6.9078f / static_cast<float>(length_))), kind_(kind) {
        highpass_.set_corner(highpass_hz, reverb_rate);
        lowpass_.set_corner(lowpass_hz, reverb_rate);
    }

    std::size_t length() const {
        return length_;
    }

    float next() {
        noise_ ^= noise_ << 13;
        noise_ ^= noise_ >> 17;
        noise_ ^= noise_ << 5;
        const float sign = (noise_ & 0x80000000u) != 0 ? -1.0f : 1.0f;
        float white      = 0.0f;
        switch (kind_) {
        case Noise::uniform:
            white = static_cast<float>(static_cast<int32_t>(noise_))
                    * (1.0f / 2147483648.0f);
            break;
        case Noise::sign:
            white = sign;
            break;
        case Noise::velvet: {
            const uint32_t in_frame = position_ % velvet_frame;
            if (in_frame == 0) {
                pulse_at_ = (noise_ >> 8) % velvet_frame;
            }
            white = in_frame == pulse_at_ ? sign : 0.0f;
            break;
        }
        }
        position_++;
        const float raw = white * envelope_;
        envelope_ *= step_;
        energy_ += raw * raw;
        return lowpass_.process(highpass_.process(raw));
    }

    // The energy so far of the noise under its envelope, before the tone
    // filters: the wet's level is set against this, so the tone takes its
    // share of the level away and nothing makes up for it.
    float energy() const {
        return energy_;
    }

private:
    std::size_t length_;
    float step_; // the envelope's factor a sample
    Noise kind_;
    uint32_t noise_    = 0x9E3779B9u;
    uint32_t position_ = 0; // the sample's number
    uint32_t pulse_at_ = 0; // velvet: the pulse's place in the frame
    float envelope_    = 1.0f;
    float energy_      = 0.0f;
    HighPass highpass_;
    LowPass lowpass_;
};

class Reverb {
public:
    // 24 kHz: a block is 2048 samples (85.3 ms); the wet is one block late.
    // The per-block products are set by the tail length (~ L/2), so the MAC
    // cost per second goes as 1/block: 2048 halves the MAC rate of 1024,
    // at the price of one longer pre-delay (the FFT grows by log N only).
    static constexpr std::size_t block    = 2048;
    static constexpr std::size_t period   = 2 * block; // 48 kHz samples a block
    static constexpr std::size_t fft_size = 2 * block; // 4096 complex points
    static constexpr std::size_t bins     = fft_size / 2 + 1; // 2049
    static constexpr std::size_t row =
            bins * 2; // int16 in a partition's spectrum
    static constexpr float max_decay_seconds = 2.0f;
    static constexpr float min_decay_seconds = 0.3f;
    static constexpr float default_decay     = 1.5f;
    static constexpr std::size_t max_partitions =
            (static_cast<std::size_t>(max_decay_seconds * reverb_rate) + block
             - 1)
            / block;
    // The multiply-accumulate takes the bins a slice at a time, and the
    // tail's slices are due this many input samples apart: the last one
    // is done before the block is full.
    static constexpr std::size_t slice       = 32;
    static constexpr std::size_t slices      = (bins + slice - 1) / slice;
    static constexpr std::size_t tail_period = block / slices;

    Reverb() : h_(max_partitions * row, 0) {
        fft_complex_init(static_cast<int>(fft_size));
        fftw_  = internal_floats(2 * fft_size);
        acc_   = psram_floats(2 * fft_size);
        acc_b_ = psram_floats(2 * fft_size);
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
        build();
    }

    ~Reverb() {
        free_internal_floats(fftw_);
        free_internal_floats(acc_);
        free_internal_floats(acc_b_);
    }

    Reverb(const Reverb &)            = delete;
    Reverb &operator=(const Reverb &) = delete;

    // A new decay time or kind of noise rebuilds the response and empties
    // the plate.
    void set_decay(float seconds, Noise noise = Noise::uniform) {
        const float decay =
                std::clamp(seconds, min_decay_seconds, max_decay_seconds);
        if (decay != decay_ || noise != noise_) {
            decay_ = decay;
            noise_ = noise;
            build();
        }
    }

    float decay() const {
        return decay_;
    }
    std::size_t partitions() const {
        return partitions_;
    }

    // Where a finalise's time goes, and how long the last build took (the
    // console prints them).
    inline static std::atomic<uint32_t> stat_finalises{0};
    inline static std::atomic<uint64_t> stat_fft_us{0};
    inline static std::atomic<uint64_t> stat_mac_us{0};
    inline static std::atomic<uint32_t> stat_build_us{0};

    // Adds the wet signal to out_l/out_r and advances the block buffers.
    void process(const float *in_l, const float *in_r, float *out_l,
                 float *out_r, std::size_t frames) {
        for (std::size_t i = 0; i < frames; i++) {
            out_l[i] += out_[0][read_];
            out_r[i] += out_[1][read_];
            read_++;
            // The decimator's low-pass runs at 48 kHz; every second sample
            // goes on to the 24 kHz block.
            const float l = dec_l_.process(in_l[i]);
            const float r = dec_r_.process(in_r[i]);
            if (half_ == 0) {
                in_[0][fill_] = l;
                in_[1][fill_] = r;
                fill_++;
                if (fill_ % tail_period == 0) {
                    accumulate_tail(fill_ / tail_period - 1);
                }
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
        dec_l_.reset();
        dec_r_.reset();
    }

private:
    // The plate's response for the decay, generated and transformed a
    // partition at a time (no dense copy). The first pass finds the largest
    // bin, which scales the 16-bit table; the second generates the same
    // response again and stores it.
    void build() {
        const int64_t started    = now_us();
        const std::size_t length = PlateResponse(decay_, noise_).length();
        partitions_              = (length + block - 1) / block;
        float max_bin            = 0.0f;
        for (int pass = 0; pass < 2; pass++) {
            PlateResponse response(decay_, noise_);
            for (std::size_t p = 0; p < partitions_; p++) {
                std::fill(fftw_, fftw_ + 2 * fft_size, 0.0f);
                const std::size_t count = std::min(block, length - p * block);
                for (std::size_t i = 0; i < count; i++) {
                    fftw_[2 * i] = response.next();
                }
                fft_complex(fftw_, static_cast<int>(fft_size));
                store_partition(p, pass == 0, max_bin);
            }
            if (pass == 0) {
                g_h_ = 32767.0f / max_bin;
                output_gain_ =
                        1.0f
                        / (g_h_ * input_gain * std::sqrt(response.energy()));
            }
        }
        reset();
        stat_build_us.store(static_cast<uint32_t>(now_us() - started),
                            std::memory_order_relaxed);
    }

    static int16_t to_i16(float v) {
        if (v >= 32767.0f) {
            return 32767;
        }
        if (v <= -32768.0f) {
            return -32768;
        }
        return static_cast<int16_t>(std::lrintf(v));
    }

    // The table is partition-major: a partition's bins sit next to each
    // other, so the multiply-accumulate walks a row in order.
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
        uint64_t fft_us = 0;
        hist_head_      = (hist_head_ + 1) % partitions_;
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
        // The block just stored is the newest: the first partition's
        // products with it complete the sums the tail has left.
        for (std::size_t age = 0; age < partitions_; age++) {
            back_of_[age] = (hist_head_ + partitions_ - age) % partitions_;
            sx0_[age]     = hist_inv_gain_[0][back_of_[age]];
            sx1_[age]     = hist_inv_gain_[1][back_of_[age]];
        }
        const int64_t t1 = now_us();
        for (std::size_t k = 0; k < bins; k += slice) {
            accumulate(0, 1, k, std::min(k + slice, bins));
        }
        mac_us_ += static_cast<uint64_t>(now_us() - t1);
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
        pending_ready_ = true;
        stat_finalises.fetch_add(1, std::memory_order_relaxed);
        stat_fft_us.fetch_add(fft_us, std::memory_order_relaxed);
        stat_mac_us.fetch_add(mac_us_, std::memory_order_relaxed);
        mac_us_ = 0;
    }

    // One slice of the tail's bins for the next wet block: the partitions
    // after the first, against the blocks in the history.
    void accumulate_tail(std::size_t index) {
        const std::size_t k_begin = index * slice;
        if (k_begin >= bins) {
            return;
        }
        const std::size_t k_end = std::min(k_begin + slice, bins);
        const int64_t started   = now_us();
        std::fill(acc_ + 2 * k_begin, acc_ + 2 * k_end, 0.0f);
        std::fill(acc_b_ + 2 * k_begin, acc_b_ + 2 * k_end, 0.0f);
        accumulate(1, partitions_, k_begin, k_end);
        mac_us_ += static_cast<uint64_t>(now_us() - started);
    }

    // Adds, to the bins [k_begin, k_end) of both channels' sums, the
    // products of the response's partitions [p_begin, p_end) and the
    // history: the first partition of the range meets the newest block
    // there, the next the block before it. At most `slice` bins. A row of
    // the response is loaded and converted once for both channels.
    void accumulate(std::size_t p_begin, std::size_t p_end, std::size_t k_begin,
                    std::size_t k_end) {
        const std::size_t n = k_end - k_begin;
        float ar0[slice], ai0[slice], ar1[slice], ai1[slice];
        for (std::size_t j = 0; j < n; j++) {
            ar0[j] = acc_[2 * (k_begin + j)];
            ai0[j] = acc_[2 * (k_begin + j) + 1];
            ar1[j] = acc_b_[2 * (k_begin + j)];
            ai1[j] = acc_b_[2 * (k_begin + j) + 1];
        }
        for (std::size_t p = p_begin; p < p_end; p++) {
            const std::size_t at = back_of_[p - p_begin] * bins + k_begin;
            const int16_t *hp    = &h_[(p * bins + k_begin) * 2];
            const int16_t *x0    = &hist_[0][at * 2];
            const int16_t *x1    = &hist_[1][at * 2];
            const float s0       = sx0_[p - p_begin];
            const float s1       = sx1_[p - p_begin];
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
            acc_[2 * (k_begin + j)]       = ar0[j];
            acc_[2 * (k_begin + j) + 1]   = ai0[j];
            acc_b_[2 * (k_begin + j)]     = ar1[j];
            acc_b_[2 * (k_begin + j) + 1] = ai1[j];
        }
    }

    // input_gain maps the sends' +/- 8.0 to +/- 32768; g_h_ scales the
    // response's table to its own largest bin, and each history row its
    // own (hist_inv_gain_ is the inverse of that row's scale).
    static constexpr float input_gain = 4096.0f;
    float g_h_                        = 1.0f;
    float output_gain_                = 1.0f;

    // By age in blocks, the newest first: the history's row and each
    // channel's inverse row scale.
    std::size_t back_of_[max_partitions] = {};
    float sx0_[max_partitions]           = {};
    float sx1_[max_partitions]           = {};
    uint64_t mac_us_                     = 0; // this block's MAC time so far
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
    Noise noise_                            = Noise::uniform;
};

} // namespace effects
