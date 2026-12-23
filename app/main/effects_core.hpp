// effects_core.hpp — the ESP32's effects, pure, host-testable and integer
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// Everything here is fixed point: a sample is an int32 in Q18.14, the same
// unit the TDM send word uses (LSB 2^-14, 16384 = 1.0, range ±8 full scale
// for the audio word and ±131072 nominal). Gains and filter coefficients
// are Q15 or Q20 integers; products are 64-bit with round-half-away-from-
// zero so nothing drifts. The effects run at 48 kHz; the engine decimates
// the 96 kHz sends into this and interpolates the wet back up.
//
//   Delay   stereo, tempo-synced: each side's time is a note division at
//           the tempo clock's BPM (default 1/4 left, 1/8 right), with a
//           band-pass in the feedback loop so every repeat is a little
//           thinner than the last.
//   Chorus  one short modulated delay line a channel, LFO quadrature
//           between them.

#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace effects {

constexpr float sample_rate = 48000.0f;
constexpr float pi          = 3.14159265358979f;

// One sample is Q18.14 in int32: 16384 = 1.0.
constexpr int32_t one_q14 = 16384;
// The audio channel word is ±8.0 = ±131072; words saturate there.
constexpr int32_t word_max = 131072;

inline int32_t sat_word(int64_t v) {
    if (v > word_max) {
        return word_max;
    }
    if (v < -word_max) {
        return -word_max;
    }
    return static_cast<int32_t>(v);
}
inline int32_t sat32(int64_t v) {
    if (v > 2147483647LL) {
        return 2147483647;
    }
    if (v < -2147483648LL) {
        return -2147483647 - 1;
    }
    return static_cast<int32_t>(v);
}
// Arithmetic right shift with symmetric rounding, branchless (the in-order
// core pays a lot for mispredicted ternaries in a per-sample loop).
inline int32_t rshift_s(int32_t v, int shift) {
    const int32_t sign = v >> 31;
    const int32_t mag  = (v ^ sign) - sign;
    const int32_t r    = (mag + (1 << (shift - 1))) >> shift;
    return (r ^ sign) - sign;
}
inline int64_t rshift64_s(int64_t v, int shift) {
    const int64_t half = 1LL << (shift - 1);
    return v >= 0 ? (v + half) >> shift : -(((-v) + half) >> shift);
}
// Q18.14 sample times a Q15 gain in 32-bit arithmetic: the gain carries one
// bit less (Q14) while the sample keeps all 14 fractional bits; the sample
// is clamped just below the product's int32 limit.
inline int32_t mul_q15(int32_t v, int32_t g15) {
    const int32_t g14 = g15 >> 1;
    if (v > 131000) {
        v = 131000;
    } else if (v < -131000) {
        v = -131000;
    }
    return rshift_s(v * g14, 14);
}

// The shared sine table, Q15 (±32767), 1024 entries; built once.
inline int16_t sine_table[1024];
inline bool sine_table_ready = false;
inline void init_sine_table() {
    if (sine_table_ready) {
        return;
    }
    for (int k = 0; k < 1024; k++) {
        sine_table[k] = static_cast<int16_t>(
                32767.0 * std::sin(2.0 * 3.14159265358979 * k / 1024.0));
    }
    sine_table_ready = true;
}

// --- Note divisions: the Delay's time parameter, by number -------------
struct Division {
    const char *name;
    float quarters; // in quarter notes
};
inline constexpr Division divisions[] = {
        {"1/16", 0.25f},           // 0
        {"1/8", 0.5f},             // 1
        {"1/4", 1.0f},             // 2
        {"1/2", 2.0f},             // 3
        {"1/8 dotted", 0.75f},     // 4
        {"1/4 dotted", 1.5f},      // 5
        {"1/2 dotted", 3.0f},      // 6
        {"1/8 triplet", 1.0f / 3}, // 7
        {"1/4 triplet", 2.0f / 3}, // 8
        {"1/16 dotted", 0.375f},   // 9
};
inline constexpr int division_count = sizeof(divisions) / sizeof(divisions[0]);
inline constexpr int delay_left_default  = 2; // 1/4
inline constexpr int delay_right_default = 1; // 1/8

inline float division_seconds(int division, float bpm) {
    if (division < 0 || division >= division_count) {
        division = 0;
    }
    return divisions[division].quarters * 60.0f / bpm;
}

// --- Ring lines ---------------------------------------------------------
// One sample of an int32 ring line, `delay` Q8 samples behind the write
// head, linear interpolation between the two nearest whole samples.
inline int32_t read_line(const std::vector<int32_t> &line, std::size_t write,
                         int32_t delay_q8) {
    const int32_t size = static_cast<int32_t>(line.size());
    int32_t pos8       = static_cast<int32_t>(write << 8) - delay_q8;
    while (pos8 < 0) {
        pos8 += size << 8;
    }
    const int32_t i0 = pos8 >> 8;
    const int32_t f8 = pos8 & 255;
    const int32_t i1 = (i0 + 1 == size) ? 0 : i0 + 1;
    const int32_t a  = line[i0];
    const int32_t b  = line[i1];
    return a + rshift_s(static_cast<int32_t>((b - a) * f8), 8);
}

// --- One-pole filters ---------------------------------------------------
class LowPass {
public:
    void set_corner(float hz) {
        const float c = 1.0f - std::exp(-2.0f * pi * hz / sample_rate);
        c15_          = static_cast<int32_t>(c * 32768.0f + 0.5f);
    }
    int32_t process(int32_t x) {
        int32_t next = state_ + mul_q15(x - state_, c15_);
        // Flush the dead band: with a zero input the rounded update sticks
        // at a few LSB and would feed a constant offset onward forever.
        state_ = (next > -16 && next < 16) ? 0 : next;
        return state_;
    }
    void reset() {
        state_ = 0;
    }

private:
    int32_t c15_   = 0;
    int32_t state_ = 0;
};

class HighPass {
public:
    void set_corner(float hz) {
        lp_.set_corner(hz);
    }
    int32_t process(int32_t x) {
        return x - lp_.process(x);
    }
    void reset() {
        lp_.reset();
    }

private:
    LowPass lp_;
};

// Second-order IIR (RBJ's low-pass), transposed direct form II, integer
// coefficients in Q20 and int64 states. The decimator runs it at 96 kHz.
class Biquad {
public:
    void set_lowpass(float fc, float fs, float q = 0.70710678f) {
        const float w0    = 2.0f * pi * fc / fs;
        const float cosw0 = std::cos(w0);
        const float alpha = std::sin(w0) / (2.0f * q);
        const float a0    = 1.0f + alpha;
        const float b0    = (1.0f - cosw0) * 0.5f / a0;
        const float b1    = (1.0f - cosw0) / a0;
        const float a1    = -2.0f * cosw0 / a0;
        const float a2    = (1.0f - alpha) / a0;
        const float s     = 32768.0f; // Q15
        b0_               = static_cast<int32_t>(b0 * s);
        b1_               = static_cast<int32_t>(b1 * s);
        b2_               = static_cast<int32_t>(b0 * s);
        a1_               = static_cast<int32_t>(a1 * s);
        a2_               = static_cast<int32_t>(a2 * s);
    }
    int32_t process(int32_t x) {
        // Rounded, not truncated: a floor shift here puts a DC bias on the
        // decimated send. The two-bit shift keeps the accumulator inside
        // int32 for this filter's coefficient magnitudes.
        const int32_t xs = rshift_s(x, 2);
        const int32_t acc =
                b0_ * xs + b1_ * x1_ + b2_ * x2_ - a1_ * y1_ - a2_ * y2_;
        x2_             = x1_;
        x1_             = xs;
        const int32_t y = rshift_s(acc, 13);
        y2_             = y1_;
        y1_             = rshift_s(y, 2);
        return y;
    }
    void reset() {
        x1_ = 0;
        x2_ = 0;
        y1_ = 0;
        y2_ = 0;
    }

private:
    int32_t b0_ = 32768, b1_ = 0, b2_ = 0, a1_ = 0, a2_ = 0;
    int32_t x1_ = 0, x2_ = 0, y1_ = 0, y2_ = 0;
};

// --- Delay --------------------------------------------------------------
class Delay {
public:
    static constexpr float max_delay_seconds = 2.5f;
    static constexpr float default_feedback  = 0.35f;
    static constexpr float default_highpass  = 300.0f;
    static constexpr float default_lowpass   = 5000.0f;

    Delay() : left_(capacity(), 0), right_(capacity(), 0) {
        set_times(0.5f, 0.25f);
        set_tone(default_highpass, default_lowpass);
    }

    void set_times(float left_seconds, float right_seconds) {
        delay_l8_ = clamp_samples(left_seconds);
        delay_r8_ = clamp_samples(right_seconds);
    }

    void set_feedback(float feedback) {
        const float f =
                feedback < 0.0f ? 0.0f : (feedback > 0.95f ? 0.95f : feedback);
        feedback15_ = static_cast<int32_t>(f * 32768.0f + 0.5f);
    }

    void set_tone(float highpass_hz, float lowpass_hz) {
        hp_l_.set_corner(highpass_hz);
        hp_r_.set_corner(highpass_hz);
        lp_l_.set_corner(lowpass_hz);
        lp_r_.set_corner(lowpass_hz);
    }

    // Adds the wet signal to out_l/out_r and advances the line.
    void process(const int32_t *in_l, const int32_t *in_r, int32_t *out_l,
                 int32_t *out_r, std::size_t frames) {
        for (std::size_t i = 0; i < frames; i++) {
            const int32_t d_l = read_line(left_, write_, delay_l8_);
            const int32_t d_r = read_line(right_, write_, delay_r8_);
            const int32_t f_l = lp_l_.process(hp_l_.process(d_l));
            const int32_t f_r = lp_r_.process(hp_r_.process(d_r));
            left_[write_]     = sat32(in_l[i] + mul_q15(f_l, feedback15_));
            right_[write_]    = sat32(in_r[i] + mul_q15(f_r, feedback15_));
            if (++write_ == capacity()) {
                write_ = 0;
            }
            out_l[i] = sat32(out_l[i] + f_l);
            out_r[i] = sat32(out_r[i] + f_r);
        }
    }

    void reset() {
        std::fill(left_.begin(), left_.end(), 0);
        std::fill(right_.begin(), right_.end(), 0);
        write_ = 0;
        hp_l_.reset();
        lp_l_.reset();
        hp_r_.reset();
        lp_r_.reset();
    }

private:
    static constexpr std::size_t capacity() {
        return static_cast<std::size_t>(max_delay_seconds * sample_rate);
    }
    static constexpr int32_t clamp_samples(float seconds) {
        if (!(seconds > 0.0f)) {
            return 0;
        }
        const float samples = seconds * sample_rate * 256.0f;
        const float limit   = static_cast<float>((capacity() - 1) << 8);
        return static_cast<int32_t>(samples > limit ? limit : samples);
    }

    std::vector<int32_t> left_, right_;
    std::size_t write_  = 0;
    int32_t delay_l8_   = 0;
    int32_t delay_r8_   = 0;
    int32_t feedback15_ = static_cast<int32_t>(default_feedback * 32768.0f);
    HighPass hp_l_, hp_r_;
    LowPass lp_l_, lp_r_;
};

// --- Chorus -------------------------------------------------------------
class Chorus {
public:
    static constexpr float base_delay_seconds = 0.012f;
    static constexpr float depth_seconds      = 0.003f;
    static constexpr float default_rate_hz    = 0.6f;
    static constexpr float max_delay_seconds  = 0.030f;

    Chorus() : left_(capacity(), 0), right_(capacity(), 0) {
        init_sine_table();
    }

    void set_rate(float hz) {
        rate_f_ = hz;
        inc_    = static_cast<uint32_t>(hz / sample_rate * 4294967296.0);
    }

    // Adds the wet signal to the outputs.
    void process(const int32_t *in_l, const int32_t *in_r, int32_t *out_l,
                 int32_t *out_r, std::size_t frames) {
        for (std::size_t i = 0; i < frames; i++) {
            const int32_t lfo_l = sine_table[phase_ >> 22];
            const int32_t lfo_r = sine_table[(phase_ + 0x40000000u) >> 22];
            const int32_t d_l   = base8_ + mul_q15(depth8_, lfo_l);
            const int32_t d_r   = base8_ + mul_q15(depth8_, lfo_r);
            const int32_t wl    = read_line(left_, write_, d_l);
            const int32_t wr    = read_line(right_, write_, d_r);
            out_l[i]            = sat32(out_l[i] + wl);
            out_r[i]            = sat32(out_r[i] + wr);
            left_[write_]       = in_l[i];
            right_[write_]      = in_r[i];
            if (++write_ == capacity()) {
                write_ = 0;
            }
            phase_ += inc_;
        }
    }

    void reset() {
        std::fill(left_.begin(), left_.end(), 0);
        std::fill(right_.begin(), right_.end(), 0);
        write_ = 0;
        phase_ = 0;
    }

private:
    static constexpr std::size_t capacity() {
        return static_cast<std::size_t>(max_delay_seconds * sample_rate);
    }

    static constexpr int32_t base8_ =
            static_cast<int32_t>(base_delay_seconds * sample_rate * 256.0f);
    static constexpr int32_t depth8_ =
            static_cast<int32_t>(depth_seconds * sample_rate * 256.0f);
    std::vector<int32_t> left_, right_;
    std::size_t write_ = 0;
    uint32_t phase_    = 0;
    uint32_t inc_ =
            static_cast<uint32_t>(default_rate_hz / sample_rate * 4294967296.0);
    float rate_f_ = default_rate_hz;
};

} // namespace effects
