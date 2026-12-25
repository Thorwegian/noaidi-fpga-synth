// effects_core.hpp — the ESP32's effects, pure and host-testable
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// The effects run at 48 kHz in float, the TDM bus's own rate. Each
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

// One sample of a ring line, `delay` samples behind the write head (from
// none to the line's length), read with linear interpolation. The delay is
// split into whole samples and a fraction, so the place is whole-number
// arithmetic with one comparison a wrap: no library call and no division.
inline float read_line(const std::vector<float> &line, std::size_t write,
                       float delay) {
    const std::size_t size  = line.size();
    const std::size_t whole = static_cast<std::size_t>(delay);
    const float fraction    = delay - static_cast<float>(whole);
    std::size_t newer       = write + size - whole;
    if (newer >= size) {
        newer -= size;
    }
    const std::size_t older = newer == 0 ? size - 1 : newer - 1;
    return line[newer] + (line[older] - line[newer]) * fraction;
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
    // A corner's coefficient. It holds an exponential, so it is worked out
    // where a setting is prepared, never where samples are processed.
    static float coefficient(float hz, float rate = sample_rate) {
        return 1.0f - std::exp(-2.0f * pi * hz / rate);
    }
    void set_coefficient(float coefficient) {
        c_ = coefficient;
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
    // The coefficient is the low-pass's of the same corner.
    void set_coefficient(float coefficient) {
        lp_.set_coefficient(coefficient);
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
        set_tone(LowPass::coefficient(default_highpass),
                 LowPass::coefficient(default_lowpass));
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
        // The cap on the knob holds for the shorter side too.
        const float shorter = delay_l_ < delay_r_ ? delay_l_ : delay_r_;
        const float raised =
                shorter == longer
                        ? feedback_
                        : std::min(std::pow(feedback_, shorter / longer),
                                   0.95f);
        feedback_l_ = delay_l_ == longer ? feedback_ : raised;
        feedback_r_ = delay_r_ == longer ? feedback_ : raised;
    }

    // The loop's two corners, as their coefficients (LowPass::coefficient).
    void set_tone(float highpass_coefficient, float lowpass_coefficient) {
        hp_l_.set_coefficient(highpass_coefficient);
        hp_r_.set_coefficient(highpass_coefficient);
        lp_l_.set_coefficient(lowpass_coefficient);
        lp_r_.set_coefficient(lowpass_coefficient);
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

// --- Quadrature oscillator ----------------------------------------------
// A point turned round the unit circle by one fixed step a sample: its
// coordinates are a cosine and a sine of one frequency, for four multiplies
// a sample and no library call. The step is the cosine and the sine of the
// angle a sample, worked out where a rate is prepared.
class QuadratureOscillator {
public:
    struct Step {
        float cosine, sine;
    };

    static Step step(float hz) {
        const float angle = 2.0f * pi * hz / sample_rate;
        return {std::cos(angle), std::sin(angle)};
    }

    void set_step(Step step) {
        step_ = step;
    }
    float sine() const {
        return sine_;
    }
    float cosine() const {
        return cosine_;
    }

    void advance() {
        const float turned = cosine_ * step_.cosine - sine_ * step_.sine;
        sine_              = sine_ * step_.cosine + cosine_ * step_.sine;
        cosine_            = turned;
    }

    // Rounding moves the point off the circle a little at every step. One
    // step of Newton's iteration for the inverse square root, exact enough
    // this near 1, puts it back; once a chunk is often enough.
    void settle() {
        const float correction =
                1.5f - 0.5f * (cosine_ * cosine_ + sine_ * sine_);
        cosine_ *= correction;
        sine_ *= correction;
    }

    void reset() {
        cosine_ = 1.0f;
        sine_   = 0.0f;
    }

private:
    Step step_{1.0f, 0.0f};
    float cosine_ = 1.0f;
    float sine_   = 0.0f;
};

// --- Chorus -------------------------------------------------------------
class Chorus {
public:
    static constexpr float base_delay_seconds = 0.012f;
    static constexpr float depth_seconds      = 0.003f;
    static constexpr float default_rate_hz    = 0.6f;
    static constexpr float max_delay_seconds  = 0.030f;

    Chorus() : left_(capacity(), 0.0f), right_(capacity(), 0.0f) {
        set_rate(QuadratureOscillator::step(default_rate_hz));
    }

    // The LFO's rate, as its step a sample (QuadratureOscillator::step).
    void set_rate(QuadratureOscillator::Step step) {
        lfo_.set_step(step);
    }

    // Adds the wet signal to the outputs.
    void process(const float *in_l, const float *in_r, float *out_l,
                 float *out_r, std::size_t frames) {
        constexpr float base  = base_delay_seconds * sample_rate;
        constexpr float depth = depth_seconds * sample_rate;
        for (std::size_t i = 0; i < frames; i++) {
            out_l[i] += read_line(left_, write_, base + depth * lfo_.sine());
            out_r[i] += read_line(right_, write_, base + depth * lfo_.cosine());
            left_[write_]  = in_l[i];
            right_[write_] = in_r[i];
            write_         = (write_ + 1) % capacity();
            lfo_.advance();
        }
        lfo_.settle();
    }

    void reset() {
        std::fill(left_.begin(), left_.end(), 0.0f);
        std::fill(right_.begin(), right_.end(), 0.0f);
        write_ = 0;
        lfo_.reset();
    }

private:
    static std::size_t capacity() {
        return static_cast<std::size_t>(max_delay_seconds * sample_rate);
    }

    std::vector<float> left_, right_;
    std::size_t write_ = 0;
    QuadratureOscillator lfo_;
};

} // namespace effects
