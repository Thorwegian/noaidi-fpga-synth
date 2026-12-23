// effects_core.hpp — the ESP32's effects, pure and host-testable
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// The effects run at 48 kHz in float: the TDM bus delivers 96 kHz, the
// link decimates the sends into this and upsamples the return back. Each
// effect adds its wet signal to the output; its level comes from the send
// (CC 91/93) and its own parameters.
//
//   Delay   stereo, tempo-synced: each side's time is a note division at
//           the tempo clock's BPM (default 1/4 left, 1/8 right), with a
//           band-pass in the feedback loop so every repeat is a little
//           thinner than the last (Thor, 22 December 2026: bright, with
//           little bass; no saturation in the loop).
//   Chorus  one short modulated delay line a channel, LFO quadrature
//           between them.
//
// The plate reverb is not here yet: it needs esp-dsp's FFT.

#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace effects {

constexpr float sample_rate = 48000.0f;
constexpr float pi          = 3.14159265358979f;

// One sample of a ring line, `delay` samples behind the write head, read
// with linear interpolation.
inline float read_line(const std::vector<float> &line, std::size_t write,
                       float delay) {
    const std::size_t size = line.size();
    const float pos        = static_cast<float>(write) - delay;
    const long whole       = static_cast<long>(std::floor(pos));
    const float frac       = pos - static_cast<float>(whole);
    const long n           = static_cast<long>(size);
    const std::size_t i0   = static_cast<std::size_t>(((whole % n) + n) % n);
    const std::size_t i1   = (i0 + 1) % size;
    const float a          = line[i0];
    const float b          = line[i1];
    return a + (b - a) * frac;
}

// --- Note divisions: the Delay's time parameter, by number -------------
// The numbers are the SysEx parameter values; the table is fixed so the
// numbers mean the same thing in every firmware.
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

// --- One-pole filters ---------------------------------------------------
class LowPass {
public:
    void set_corner(float hz, float rate = sample_rate) {
        c_ = 1.0f - std::exp(-2.0f * pi * hz / rate);
    }
    float process(float x) {
        state_ += c_ * (x - state_);
        return state_;
    }
    void reset() {
        state_ = 0.0f;
    }

private:
    float c_     = 0.0f;
    float state_ = 0.0f;
};

class HighPass {
public:
    void set_corner(float hz, float rate = sample_rate) {
        lp_.set_corner(hz, rate);
    }
    float process(float x) {
        return x - lp_.process(x);
    }
    void reset() {
        lp_.reset();
    }

private:
    LowPass lp_;
};

// Second-order IIR (RBJ's low-pass), transposed direct form II. The
// decimator runs it at 96 kHz: one biquad at 20 kHz is not a steep
// anti-alias filter, only what keeps the top of the send out of the
// effect's way (nothing above about 16 kHz matters to the effects).
class Biquad {
public:
    void set_lowpass(float fc, float fs, float q = 0.70710678f) {
        const float w0    = 2.0f * pi * fc / fs;
        const float cosw0 = std::cos(w0);
        const float alpha = std::sin(w0) / (2.0f * q);
        const float a0    = 1.0f + alpha;
        b0_               = (1.0f - cosw0) * 0.5f / a0;
        b1_               = (1.0f - cosw0) / a0;
        b2_               = b0_;
        a1_               = -2.0f * cosw0 / a0;
        a2_               = (1.0f - alpha) / a0;
    }
    float process(float x) {
        const float y = b0_ * x + s1_;
        s1_           = b1_ * x - a1_ * y + s2_;
        s2_           = b2_ * x - a2_ * y;
        return y;
    }
    void reset() {
        s1_ = 0.0f;
        s2_ = 0.0f;
    }

private:
    float b0_ = 1.0f, b1_ = 0.0f, b2_ = 0.0f;
    float a1_ = 0.0f, a2_ = 0.0f;
    float s1_ = 0.0f, s2_ = 0.0f;
};

// --- Delay --------------------------------------------------------------
// Stereo feedback delay, a time and its own filter state a channel.
class Delay {
public:
    static constexpr float max_delay_seconds = 2.5f;
    static constexpr float default_feedback  = 0.35f;
    static constexpr float default_highpass  = 300.0f;
    static constexpr float default_lowpass   = 5000.0f;

    Delay() : left_(capacity(), 0.0f), right_(capacity(), 0.0f) {
        set_times(0.5f, 0.25f);
        set_tone(default_highpass, default_lowpass);
    }

    void set_times(float left_seconds, float right_seconds) {
        delay_l_ = clamp_samples(left_seconds);
        delay_r_ = clamp_samples(right_seconds);
        update_feedback();
    }

    void set_feedback(float feedback) {
        feedback_ =
                feedback < 0.0f ? 0.0f : (feedback > 0.95f ? 0.95f : feedback);
        update_feedback();
    }

    // The two sides have different repeat intervals, so equal feedback
    // would make the shorter side die sooner per second. The knob's value
    // is the gain per repeat of the longer side; the shorter side gets the
    // same loss per second raised to its own interval (f^(t/t_long)).
    void update_feedback() {
        const float longer = delay_l_ > delay_r_ ? delay_l_ : delay_r_;
        if (longer <= 0.0f || feedback_ <= 0.0f) {
            feedback_l_ = feedback_;
            feedback_r_ = feedback_;
            return;
        }
        feedback_l_ = std::pow(feedback_, delay_l_ / longer);
        feedback_r_ = std::pow(feedback_, delay_r_ / longer);
        feedback_l_ = feedback_l_ > 0.95f ? 0.95f : feedback_l_;
        feedback_r_ = feedback_r_ > 0.95f ? 0.95f : feedback_r_;
    }

    void set_tone(float highpass_hz, float lowpass_hz) {
        hp_l_.set_corner(highpass_hz);
        hp_r_.set_corner(highpass_hz);
        lp_l_.set_corner(lowpass_hz);
        lp_r_.set_corner(lowpass_hz);
    }

    // Adds the wet signal to out_l/out_r and advances the line.
    void process(const float *in_l, const float *in_r, float *out_l,
                 float *out_r, std::size_t frames) {
        for (std::size_t i = 0; i < frames; i++) {
            const float d_l = read_line(left_, write_, delay_l_);
            const float d_r = read_line(right_, write_, delay_r_);
            const float f_l = lp_l_.process(hp_l_.process(d_l));
            const float f_r = lp_r_.process(hp_r_.process(d_r));
            left_[write_]   = in_l[i] + feedback_l_ * f_l;
            right_[write_]  = in_r[i] + feedback_r_ * f_r;
            write_          = (write_ + 1) % capacity();
            out_l[i] += f_l;
            out_r[i] += f_r;
        }
    }

    void reset() {
        std::fill(left_.begin(), left_.end(), 0.0f);
        std::fill(right_.begin(), right_.end(), 0.0f);
        write_ = 0;
        hp_l_.reset();
        lp_l_.reset();
        hp_r_.reset();
        lp_r_.reset();
    }

private:
    static std::size_t capacity() {
        return static_cast<std::size_t>(max_delay_seconds * sample_rate);
    }
    static float clamp_samples(float seconds) {
        if (!(seconds > 0.0f)) {
            return 0.0f;
        }
        const float samples = seconds * sample_rate;
        const float limit   = static_cast<float>(capacity() - 1);
        return samples > limit ? limit : samples;
    }

    std::vector<float> left_, right_;
    std::size_t write_ = 0;
    float delay_l_     = 0.0f;
    float delay_r_     = 0.0f;
    float feedback_    = default_feedback;
    float feedback_l_  = default_feedback;
    float feedback_r_  = default_feedback;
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

    Chorus() : left_(capacity(), 0.0f), right_(capacity(), 0.0f) {}

    void set_rate(float hz) {
        rate_ = hz;
    }

    // Adds the wet signal to the outputs.
    void process(const float *in_l, const float *in_r, float *out_l,
                 float *out_r, std::size_t frames) {
        for (std::size_t i = 0; i < frames; i++) {
            const float lfo_l = std::sin(phase_ * 2.0f * pi);
            const float lfo_r = std::cos(phase_ * 2.0f * pi);
            const float delay_l =
                    (base_delay_seconds + depth_seconds * lfo_l) * sample_rate;
            const float delay_r =
                    (base_delay_seconds + depth_seconds * lfo_r) * sample_rate;
            out_l[i] += read_line(left_, write_, delay_l);
            out_r[i] += read_line(right_, write_, delay_r);
            left_[write_]  = in_l[i];
            right_[write_] = in_r[i];
            write_         = (write_ + 1) % capacity();
            phase_ += rate_ / sample_rate;
            if (phase_ >= 1.0f) {
                phase_ -= 1.0f;
            }
        }
    }

    void reset() {
        std::fill(left_.begin(), left_.end(), 0.0f);
        std::fill(right_.begin(), right_.end(), 0.0f);
        write_ = 0;
        phase_ = 0.0f;
    }

private:
    static std::size_t capacity() {
        return static_cast<std::size_t>(max_delay_seconds * sample_rate);
    }

    std::vector<float> left_, right_;
    std::size_t write_ = 0;
    float phase_       = 0.0f;
    float rate_        = default_rate_hz;
};

} // namespace effects
