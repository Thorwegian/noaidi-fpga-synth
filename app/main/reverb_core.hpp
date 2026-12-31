// reverb_core.hpp — the plate reverb: an impulse response convolved by FFT
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// The plate's impulse response is exponentially decaying white noise: a
// random sign at every sample, every sample the envelope's size, under an
// envelope that is 60 dB down at the decay time. One size sounds smoother
// than values of random size (a click through each, by ear). A dense
// response costs the convolution nothing over a sparse one, and a longer
// decay is the same noise under a longer envelope.
// The plate's tone (a one-pole high-pass and low-pass) is filtered into the
// response as it is generated, which is the same filter on the send at no
// cost a sample: the wet has little bass. The low-pass's corner falls as
// the response goes on, from the high cut that is set to a fixed fraction
// of it at the decay window's end, so the top of the tail dies sooner than
// its bottom, as a room's does. One pole, as a room has.
//
// The convolution is uniform-partitioned overlap-add: blocks of `block`
// samples, the response cut into partitions of one block each, a
// transform of two blocks of real samples (by an FFT of one block's
// worth of complex points, fft_complex.hpp). The partitions' spectra and
// the input history are stored as 16-bit pairs (the memory saving: 4 bytes
// a bin, not 8; one table for the response, one a channel for the history,
// all in the PSRAM); the multiply-accumulate and the transforms are float
// (esp-dsp's FFT). The convolution runs at 24 kHz: the send is decimated
// by two (a one-pole 10 kHz low-pass first) and the wet interpolated back
// to 48 kHz.
//
// The response's first two blocks are not convolved. A few taps on a
// delay line of the send stand in for them, as early reflections: one a
// cell of the span at a random place in it, a random sign, the envelope's
// size there times the root of the cell's length, so a cell keeps its
// energy. The wet starts with the send. The taps' tone is the plate's
// high-pass and one pole at the high cut, with no fall: over their short
// stretch the fall is not heard.
//
// The work is spread over the block. With the taps carrying two blocks,
// every partition that is convolved meets a block that has been in hand
// for a whole block before its wet is due: the transforms and the
// multiply-accumulate for the next wet block are done in steps while that
// block's input arrives, and nothing is left for its end.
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
// then the plate's high-pass and its falling low-pass at the reverb's
// rate. The noise does not depend on the decay: a longer decay is the same
// plate, longer.
class PlateResponse {
public:
    static constexpr float default_highpass = 350.0f;
    static constexpr float default_lowpass  = 3500.0f;
    // The low-pass's corner at the decay window's end, as a fraction of
    // the high cut it starts at: six octaves down, by ear.
    static constexpr float lowpass_fall = 1.0f / 64.0f;
    // The corner is worked out anew this many samples apart: a hundredth
    // of an octave at the longest decay, a twentieth at the shortest.
    static constexpr std::size_t corner_period = 64;

    explicit PlateResponse(float decay_seconds,
                           float highpass_hz = default_highpass,
                           float lowpass_hz  = default_lowpass)
        : length_(static_cast<std::size_t>(decay_seconds * reverb_rate)),
          step_(std::exp(-6.9078f / static_cast<float>(length_))),
          lowpass_hz_(lowpass_hz) {
        highpass_.set_coefficient(
                LowPass::coefficient(highpass_hz, reverb_rate));
    }

    // The falling low-pass's coefficient `sample` samples into a response
    // of `length` samples.
    static float lowpass_at(float lowpass_hz, std::size_t sample,
                            std::size_t length) {
        const float corner =
                lowpass_hz
                * std::pow(lowpass_fall, static_cast<float>(sample)
                                                 / static_cast<float>(length));
        return LowPass::coefficient(corner, reverb_rate);
    }

    std::size_t length() const {
        return length_;
    }

    float next() {
        noise_ ^= noise_ << 13;
        noise_ ^= noise_ >> 17;
        noise_ ^= noise_ << 5;
        const float sign = (noise_ & 0x80000000u) != 0 ? -1.0f : 1.0f;
        const float raw  = sign * envelope_;
        envelope_ *= step_;
        energy_ += raw * raw;
        if (sample_ % corner_period == 0) {
            lowpass_.set_coefficient(lowpass_at(lowpass_hz_, sample_, length_));
        }
        sample_++;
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
    uint32_t noise_ = 0x9E3779B9u;
    float envelope_ = 1.0f;
    float energy_   = 0.0f;
    float lowpass_hz_;
    std::size_t sample_ = 0;
    HighPass highpass_;
    LowPass lowpass_;
};

// The plate's geometry. 24 kHz. The products a block are set by the
// response's length, so the multiply-accumulate's cost a second goes as
// decay / block (the transforms' by log N only), and the taps start the
// wet with the send whatever the block: the block follows the decay. Up to
// `long_block_over` it is 2048 samples (85.3 ms), above it 4096
// (170.7 ms), where the taps carry twice the stretch.
struct ReverbGeometry {
    static constexpr std::size_t short_block = 2048;
    static constexpr std::size_t long_block  = 4096;
    static constexpr float long_block_over   = 3.0f; // seconds of decay
    static constexpr float max_decay_seconds = 8.0f;
    static constexpr float min_decay_seconds = 0.3f;
    // The taps carry the response's first `early_blocks` blocks, one tap a
    // cell of `early_cell` samples; the convolution carries the rest.
    static constexpr std::size_t early_blocks = 2;
    static constexpr std::size_t early_cell   = 256;

    static constexpr std::size_t block_for(float decay_seconds) {
        return decay_seconds > long_block_over ? long_block : short_block;
    }
    // The partitions the convolution carries for a decay: the response's
    // blocks after the taps'.
    static constexpr std::size_t late_partitions_for(float decay_seconds) {
        const std::size_t block = block_for(decay_seconds);
        return (static_cast<std::size_t>(decay_seconds * reverb_rate) + block
                - 1) / block
               - early_blocks;
    }
};

class Reverb : public ReverbGeometry {
public:
    static constexpr std::size_t max_bins  = long_block + 1;
    static constexpr float default_decay   = 1.5f;
    static constexpr float default_lowpass = PlateResponse::default_lowpass;
    // The decimator's own pole, at 48 kHz ahead of the step down to
    // 24 kHz: it holds down what folds back from above 12 kHz and is not
    // the plate's tone.
    static constexpr float decimator_corner     = 10000.0f;
    static constexpr std::size_t max_early_span = early_blocks * long_block;
    static constexpr std::size_t max_early_taps = max_early_span / early_cell;
    static constexpr std::size_t max_late_partitions =
            late_partitions_for(max_decay_seconds);
    // The tables are as large as the longest decay needs; the longest
    // decay of the short block fits them.
    static constexpr std::size_t table_bins = max_late_partitions * max_bins;
    static_assert(late_partitions_for(long_block_over) * (short_block + 1)
                  <= table_bins);
    static_assert(late_partitions_for(long_block_over) <= max_late_partitions);
    // The multiply-accumulate takes the bins a slice at a time. A block's
    // work is a step every `step_period_` input samples: the two forward
    // transforms, the slices, the two inverse transforms. A transform is
    // given `transform_steps` steps' time, so the task has caught up with
    // the bus before the next one.
    static constexpr std::size_t slice           = 32;
    static constexpr std::size_t transform_steps = 6;

    struct Tap {
        std::size_t delay; // 24 kHz samples
        float gain;
    };
    struct Taps {
        std::array<Tap, max_early_taps> tap;
        std::size_t count;
    };

    // The early taps for a decay, `level` times the plate's raw response:
    // the first with the send, the others at a random place each in its
    // cell.
    static Taps early_response(float decay_seconds, float level) {
        const float length =
                static_cast<float>(PlateResponse(decay_seconds).length());
        const float cell_gain = std::sqrt(static_cast<float>(early_cell));
        Taps taps             = {};
        taps.count     = early_blocks * block_for(decay_seconds) / early_cell;
        uint32_t noise = 0x7F4A7C15u;
        for (std::size_t k = 0; k < taps.count; k++) {
            noise ^= noise << 13;
            noise ^= noise >> 17;
            noise ^= noise << 5;
            const std::size_t delay =
                    k * early_cell + (k == 0 ? 0 : (noise >> 8) % early_cell);
            const float sign = (noise & 0x80000000u) != 0 ? -1.0f : 1.0f;
            const float envelope =
                    std::exp(-6.9078f * static_cast<float>(delay) / length);
            taps.tap[k] = {delay, sign * envelope * cell_gain * level};
        }
        return taps;
    }

    Reverb() : real_fft_(long_block), h_(table_bins * 2, 0) {
        static_assert((max_early_span & (max_early_span - 1)) == 0);
        fftw_  = internal_floats(2 * long_block + 2);
        acc_   = psram_floats(2 * max_bins);
        acc_b_ = psram_floats(2 * max_bins);
        early_line_.assign(2 * max_early_span, 0.0f);
        for (int ch = 0; ch < 2; ch++) {
            hist_[ch].assign(table_bins * 2, 0);
            hist_inv_gain_[ch].assign(max_late_partitions, 0.0f);
            in_[ch].assign(long_block, 0.0f);
            held_[ch].assign(long_block, 0.0f);
            out_[ch].assign(2 * long_block, 0.0f);
            pending_[ch].assign(2 * long_block, 0.0f);
            tail_[ch].assign(long_block, 0.0f);
        }
        scratch_.assign(long_block, 0.0f);
        dec_l_.set_coefficient(LowPass::coefficient(decimator_corner));
        dec_r_.set_coefficient(LowPass::coefficient(decimator_corner));
        build();
    }

    ~Reverb() {
        free_internal_floats(fftw_);
        free_internal_floats(acc_);
        free_internal_floats(acc_b_);
    }

    Reverb(const Reverb &)            = delete;
    Reverb &operator=(const Reverb &) = delete;

    // A new decay time or tone corner rebuilds the response and empties
    // the plate.
    void set_response(float decay_seconds,
                      float highpass_hz = PlateResponse::default_highpass,
                      float lowpass_hz  = PlateResponse::default_lowpass) {
        const float decay =
                std::clamp(decay_seconds, min_decay_seconds, max_decay_seconds);
        if (decay != decay_ || highpass_hz != highpass_hz_
            || lowpass_hz != lowpass_hz_) {
            decay_       = decay;
            highpass_hz_ = highpass_hz;
            lowpass_hz_  = lowpass_hz;
            build();
        }
    }

    float decay() const {
        return decay_;
    }
    // The block for the decay in hand, in 24 kHz samples.
    std::size_t block() const {
        return block_;
    }
    std::size_t partitions() const {
        return late_partitions_ + early_blocks;
    }

    // Where a block's time goes, and how long the last build took (the
    // console prints them).
    inline static std::atomic<uint32_t> stat_finalises{0};
    inline static std::atomic<uint64_t> stat_fft_us{0};
    inline static std::atomic<uint64_t> stat_mac_us{0};
    inline static std::atomic<uint32_t> stat_build_us{0};

    // Adds the wet signal to out_l/out_r and advances the block buffers.
    void process(const float *in_l, const float *in_r, float *out_l,
                 float *out_r, std::size_t frames) {
        for (std::size_t i = 0; i < frames; i++) {
            // The decimator's low-pass runs at 48 kHz; every second sample
            // goes on to the 24 kHz block.
            const float l = dec_l_.process(in_l[i]);
            const float r = dec_r_.process(in_r[i]);
            if (half_ == 0) {
                // The taps' wet steps to 48 kHz as the convolution's does:
                // the midpoint, then the sample.
                const float before_l = early_[0];
                const float before_r = early_[1];
                early_taps_of(l, r);
                out_l[i] += out_[0][read_] + 0.5f * (before_l + early_[0]);
                out_r[i] += out_[1][read_] + 0.5f * (before_r + early_[1]);
                in_[0][fill_] = l;
                in_[1][fill_] = r;
                fill_++;
                if (++since_step_ == step_period_) {
                    since_step_ = 0;
                    run_step(step_++);
                }
                if (fill_ == block_) {
                    in_[0].swap(held_[0]);
                    in_[1].swap(held_[1]);
                    fill_       = 0;
                    step_       = 0;
                    since_step_ = 0;
                }
            } else {
                out_l[i] += out_[0][read_] + early_[0];
                out_r[i] += out_[1][read_] + early_[1];
            }
            read_++;
            half_ ^= 1;
            if (read_ == 2 * block_) {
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
            std::fill(held_[ch].begin(), held_[ch].end(), 0.0f);
            std::fill(out_[ch].begin(), out_[ch].end(), 0.0f);
            std::fill(pending_[ch].begin(), pending_[ch].end(), 0.0f);
            std::fill(tail_[ch].begin(), tail_[ch].end(), 0.0f);
            early_[ch] = 0.0f;
            early_highpass_[ch].reset();
            early_lowpass_[ch].reset();
        }
        std::fill(early_line_.begin(), early_line_.end(), 0.0f);
        early_write_      = 0;
        fft_us_           = 0;
        mac_us_           = 0;
        fill_             = 0;
        step_             = 0;
        since_step_       = 0;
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
    // partition at a time (no dense copy); the blocks the taps carry are
    // generated and left out. The first pass finds the largest bin, which
    // scales the 16-bit table; the second generates the same response
    // again and stores it.
    void build() {
        const int64_t started        = now_us();
        const std::size_t length     = PlateResponse(decay_).length();
        block_                       = block_for(decay_);
        bins_                        = block_ + 1;
        late_partitions_             = late_partitions_for(decay_);
        slices_                      = (bins_ + slice - 1) / slice;
        step_period_                 = block_ / (4 * transform_steps + slices_);
        const std::size_t early_span = early_blocks * block_;
        float max_bin                = 0.0f;
        for (int pass = 0; pass < 2; pass++) {
            PlateResponse response(decay_, highpass_hz_, lowpass_hz_);
            for (std::size_t i = 0; i < early_span; i++) {
                response.next();
            }
            for (std::size_t p = 0; p < late_partitions_; p++) {
                const std::size_t count =
                        std::min(block_, length - early_span - p * block_);
                for (std::size_t i = 0; i < count; i++) {
                    fftw_[i] = response.next();
                }
                std::fill(fftw_ + count, fftw_ + 2 * block_, 0.0f);
                real_fft_.forward(fftw_, block_);
                store_partition(p, pass == 0, max_bin);
            }
            if (pass == 0) {
                const float level = 1.0f / std::sqrt(response.energy());
                g_h_              = 32767.0f / max_bin;
                output_gain_      = level / (g_h_ * input_gain);
                taps_             = early_response(decay_, level);
            }
        }
        const float highpass = LowPass::coefficient(highpass_hz_, reverb_rate);
        const float lowpass  = LowPass::coefficient(lowpass_hz_, reverb_rate);
        for (int ch = 0; ch < 2; ch++) {
            early_highpass_[ch].set_coefficient(highpass);
            early_lowpass_[ch].set_coefficient(lowpass);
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
        // To the nearest step by half a step and a cast, which the FPU
        // does; lrintf is a library call, and this runs for every bin.
        return static_cast<int16_t>(v < 0.0f ? v - 0.5f : v + 0.5f);
    }

    // The table is partition-major: a partition's bins sit next to each
    // other, so the multiply-accumulate walks a row in order.
    void store_partition(std::size_t p, bool first_pass, float &max_bin) {
        for (std::size_t k = 0; k < bins_; k++) {
            if (first_pass) {
                max_bin = std::max(max_bin, std::fabs(fftw_[2 * k]));
                max_bin = std::max(max_bin, std::fabs(fftw_[2 * k + 1]));
            } else {
                int16_t *dst = &h_[(p * bins_ + k) * 2];
                dst[0]       = to_i16(fftw_[2 * k] * g_h_);
                dst[1]       = to_i16(fftw_[2 * k + 1] * g_h_);
            }
        }
    }

    // The early wet for one 24 kHz sample of the send: the taps' sum over
    // the delay line, the plate's high-pass and the high cut's pole ahead
    // of it.
    void early_taps_of(float l, float r) {
        const std::size_t mask = max_early_span - 1;
        early_line_[2 * early_write_] =
                early_lowpass_[0].process(early_highpass_[0].process(l));
        early_line_[2 * early_write_ + 1] =
                early_lowpass_[1].process(early_highpass_[1].process(r));
        float sum_l = 0.0f, sum_r = 0.0f;
        for (std::size_t k = 0; k < taps_.count; k++) {
            const Tap &tap       = taps_.tap[k];
            const std::size_t at = (early_write_ - tap.delay) & mask;
            sum_l += tap.gain * early_line_[2 * at];
            sum_r += tap.gain * early_line_[2 * at + 1];
        }
        early_write_ = (early_write_ + 1) & mask;
        early_[0]    = sum_l;
        early_[1]    = sum_r;
    }

    // One step of the block's work, for the wet block after this one: the
    // block completed last goes into the history, the partitions meet the
    // history, the sums become the wet.
    void run_step(std::size_t step) {
        const std::size_t first_slice   = 2 * transform_steps;
        const std::size_t first_inverse = first_slice + slices_;
        if (step == 0) {
            hist_head_ = (hist_head_ + 1) % late_partitions_;
            forward(0);
        } else if (step == transform_steps) {
            forward(1);
            for (std::size_t age = 0; age < late_partitions_; age++) {
                back_of_[age] = (hist_head_ + late_partitions_ - age)
                                % late_partitions_;
                sx0_[age] = hist_inv_gain_[0][back_of_[age]];
                sx1_[age] = hist_inv_gain_[1][back_of_[age]];
            }
        } else if (step >= first_slice && step < first_inverse) {
            accumulate_slice(step - first_slice);
        } else if (step == first_inverse) {
            inverse(0);
        } else if (step == first_inverse + transform_steps) {
            inverse(1);
            pending_ready_ = true;
            stat_finalises.fetch_add(1, std::memory_order_relaxed);
            stat_fft_us.fetch_add(fft_us_, std::memory_order_relaxed);
            stat_mac_us.fetch_add(mac_us_, std::memory_order_relaxed);
            fft_us_ = 0;
            mac_us_ = 0;
        }
    }

    // A channel's block completed last, transformed into the newest row of
    // the history at that row's own scale.
    void forward(int ch) {
        const int64_t started = now_us();
        for (std::size_t i = 0; i < block_; i++) {
            fftw_[i] = held_[ch][i] * input_gain;
        }
        std::fill(fftw_ + block_, fftw_ + 2 * block_, 0.0f);
        real_fft_.forward(fftw_, block_);
        float max_bin = 0.0f;
        for (std::size_t k = 0; k < bins_; k++) {
            max_bin = std::max(max_bin, std::fabs(fftw_[2 * k]));
            max_bin = std::max(max_bin, std::fabs(fftw_[2 * k + 1]));
        }
        const float row_gain = max_bin > 0.0f ? 32767.0f / max_bin : 1.0f;
        hist_inv_gain_[ch][hist_head_] = 1.0f / row_gain;
        for (std::size_t k = 0; k < bins_; k++) {
            int16_t *dst = &hist_[ch][(hist_head_ * bins_ + k) * 2];
            dst[0]       = to_i16(fftw_[2 * k] * row_gain);
            dst[1]       = to_i16(fftw_[2 * k + 1] * row_gain);
        }
        fft_us_ += static_cast<uint64_t>(now_us() - started);
    }

    // A channel's sums into its next wet block: the inverse transform (in
    // the internal RAM, off the sums in the PSRAM), the overlap from the
    // block before, the step to 48 kHz.
    void inverse(int ch) {
        const int64_t started = now_us();
        real_fft_.inverse(ch == 0 ? acc_ : acc_b_, fftw_, block_);
        const float scale = output_gain_ / static_cast<float>(block_);
        for (std::size_t i = 0; i < block_; i++) {
            scratch_[i]  = tail_[ch][i] + fftw_[i] * scale;
            tail_[ch][i] = fftw_[block_ + i] * scale;
        }
        float previous = upsample_prev_[ch];
        for (std::size_t i = 0; i < block_; i++) {
            const float v           = scratch_[i];
            pending_[ch][2 * i]     = 0.5f * (v + previous);
            pending_[ch][2 * i + 1] = v;
            previous                = v;
        }
        upsample_prev_[ch] = previous;
        fft_us_ += static_cast<uint64_t>(now_us() - started);
    }

    // One slice of the bins for the next wet block: every convolved
    // partition against its block in the history.
    void accumulate_slice(std::size_t index) {
        const std::size_t k_begin = index * slice;
        const std::size_t k_end   = std::min(k_begin + slice, bins_);
        const int64_t started     = now_us();
        std::fill(acc_ + 2 * k_begin, acc_ + 2 * k_end, 0.0f);
        std::fill(acc_b_ + 2 * k_begin, acc_b_ + 2 * k_end, 0.0f);
        accumulate(k_begin, k_end);
        mac_us_ += static_cast<uint64_t>(now_us() - started);
    }

    // Adds, to the bins [k_begin, k_end) of both channels' sums, the
    // products of the convolved partitions and the history: the first of
    // them meets the newest block there, the next the block before it. At
    // most `slice` bins. A row of the response is loaded and converted
    // once for both channels.
    void accumulate(std::size_t k_begin, std::size_t k_end) {
        const std::size_t n = k_end - k_begin;
        float ar0[slice], ai0[slice], ar1[slice], ai1[slice];
        for (std::size_t j = 0; j < n; j++) {
            ar0[j] = acc_[2 * (k_begin + j)];
            ai0[j] = acc_[2 * (k_begin + j) + 1];
            ar1[j] = acc_b_[2 * (k_begin + j)];
            ai1[j] = acc_b_[2 * (k_begin + j) + 1];
        }
        for (std::size_t p = 0; p < late_partitions_; p++) {
            const std::size_t at = back_of_[p] * bins_ + k_begin;
            const int16_t *hp    = &h_[(p * bins_ + k_begin) * 2];
            const int16_t *x0    = &hist_[0][at * 2];
            const int16_t *x1    = &hist_[1][at * 2];
            const float s0       = sx0_[p];
            const float s1       = sx1_[p];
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

    // The transform of a block's 2 * block_ real samples, by block_
    // complex points.
    RealFft real_fft_;
    // The geometry for the decay in hand: the block, its bins, the
    // partitions that are convolved, the slices of bins and the input
    // samples between two steps of the block's work.
    std::size_t block_           = short_block;
    std::size_t bins_            = short_block + 1;
    std::size_t late_partitions_ = 0;
    std::size_t slices_          = 0;
    std::size_t step_period_     = 0;
    // By age in blocks, the newest first: the history's row and each
    // channel's inverse row scale.
    std::size_t back_of_[max_late_partitions] = {};
    float sx0_[max_late_partitions]           = {};
    float sx1_[max_late_partitions]           = {};
    // This block's time in the transforms and in the MAC so far.
    uint64_t fft_us_ = 0;
    uint64_t mac_us_ = 0;
    // The taps, the delay line they read (the send after the plate's
    // high-pass and the high cut's pole, left and right interleaved) and
    // their wet's newest 24 kHz sample.
    Taps taps_ = {};
    std::vector<float> early_line_;
    std::size_t early_write_ = 0;
    HighPass early_highpass_[2];
    LowPass early_lowpass_[2];
    float early_[2] = {0.0f, 0.0f};
    std::vector<int16_t> h_;
    std::vector<int16_t> hist_[2];
    std::vector<float> hist_inv_gain_[2];
    float *fftw_  = nullptr;
    float *acc_   = nullptr;
    float *acc_b_ = nullptr;
    // held_ is the block completed last, while in_ fills with the next.
    std::vector<float> in_[2], held_[2], out_[2], pending_[2], tail_[2];
    bool pending_ready_ = false;
    std::vector<float> scratch_;
    LowPass dec_l_, dec_r_;
    float upsample_prev_[2] = {0.0f, 0.0f};
    int half_               = 0;
    std::size_t hist_head_  = 0;
    std::size_t fill_       = 0;
    // The next step of the block's work, and the input samples since the
    // last one.
    std::size_t step_       = 0;
    std::size_t since_step_ = 0;
    std::size_t read_       = 0;
    float decay_            = default_decay;
    float highpass_hz_      = PlateResponse::default_highpass;
    float lowpass_hz_       = PlateResponse::default_lowpass;
};

} // namespace effects
