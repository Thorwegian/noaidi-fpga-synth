// effects_engine.hpp — the effects at work on the bus's sends
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// The bus's chunks are 96 kHz int32 words in Q18.14; the effects run at
// 48 kHz in the same fixed-point unit. Each send's stereo pair is
// low-passed (one biquad at 20 kHz) and decimated by two into the effect;
// the wet sum goes back up by linear interpolation between the last
// 48 kHz sample and the present one. A chunk is 32 frames at 96 kHz, 16
// at 48 kHz. No float anywhere in the path.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "effects_core.hpp"
#include "effects_state.hpp"
#include "reverb_core.hpp"

namespace effects {

class Engine {
public:
    static constexpr std::size_t frames_96 = 32;
    static constexpr std::size_t frames_48 = frames_96 / 2;

    Engine() {
        for (int s = 0; s < sends; s++) {
            down_l_[s].set_lowpass(20000.0f, 96000.0f);
            down_r_[s].set_lowpass(20000.0f, 96000.0f);
        }
        configure(Scene(), 120.0f);
    }

    // Takes the scene and the tempo; the Delay's times follow in seconds.
    void configure(const Scene &scene, float bpm) {
        scene_           = scene;
        bpm_             = bpm > 0.0f ? bpm : 120.0f;
        bool reverb_used = false;
        for (int s = 0; s < sends; s++) {
            const SendState &slot = scene_.send[s];
            switch (slot.effect) {
            case Id::delay: {
                delay_[s].set_times(
                        division_seconds(slot.param[delay_param_time_left],
                                         bpm_),
                        division_seconds(slot.param[delay_param_time_right],
                                         bpm_));
                delay_[s].set_feedback(delay_feedback_from_param(
                        slot.param[delay_param_feedback]));
                delay_[s].set_tone(Delay::default_highpass,
                                   Delay::default_lowpass);
                break;
            }
            case Id::chorus:
                chorus_[s].set_rate(
                        chorus_rate_from_param(slot.param[chorus_param_rate]));
                break;
            case Id::reverb:
                if (!reverb_used) {
                    reverb_used       = true;
                    const float decay = reverb_decay_from_param(
                            slot.param[reverb_param_decay]);
                    const int taps = reverb_taps_from_param(
                            slot.param[reverb_param_taps]);
                    if (decay != reverb_decay_ || taps != reverb_taps_) {
                        reverb_.build(decay, taps);
                        reverb_decay_ = decay;
                        reverb_taps_  = taps;
                    }
                    reverb_.set_tone(Reverb::default_highpass,
                                     Reverb::default_lowpass);
                }
                break;
            default:
                break;
            }
        }
        reverb_used_ = reverb_used;
    }

    const Scene &scene() const {
        return scene_;
    }
    float bpm() const {
        return bpm_;
    }

    // One chunk: each send's stereo words in (frames_96 each, Q18.14),
    // the wet sum out (frames_96 each).
    void process(const int32_t *const send_left[sends],
                 const int32_t *const send_right[sends], int32_t *wet_left,
                 int32_t *wet_right) {
        std::array<int32_t, frames_48> in_l[sends];
        std::array<int32_t, frames_48> in_r[sends];
        for (int s = 0; s < sends; s++) {
            decimate(send_left[s], send_right[s], in_l[s], in_r[s], s);
        }
        std::array<int32_t, frames_48> wet_l{}, wet_r{};
        for (int s = 0; s < sends; s++) {
            switch (scene_.send[s].effect) {
            case Id::delay:
                delay_[s].process(in_l[s].data(), in_r[s].data(), wet_l.data(),
                                  wet_r.data(), frames_48);
                break;
            case Id::chorus:
                chorus_[s].process(in_l[s].data(), in_r[s].data(), wet_l.data(),
                                   wet_r.data(), frames_48);
                break;
            default:
                break;
            }
        }
        if (reverb_used_) {
            // The sends that chose the Reverb sum into the one plate.
            std::array<int32_t, frames_48> rv_l{}, rv_r{};
            for (int s = 0; s < sends; s++) {
                if (scene_.send[s].effect != Id::reverb) {
                    continue;
                }
                for (std::size_t i = 0; i < frames_48; i++) {
                    rv_l[i] = sat32(rv_l[i] + in_l[s][i]);
                    rv_r[i] = sat32(rv_r[i] + in_r[s][i]);
                }
            }
            reverb_.process(rv_l.data(), rv_r.data(), wet_l.data(),
                            wet_r.data(), frames_48);
        }
        for (std::size_t i = 0; i < frames_48; i++) {
            wet_left[2 * i]     = wet_l[i];
            wet_right[2 * i]    = wet_r[i];
            wet_left[2 * i + 1] = rshift_s(
                    static_cast<int32_t>(static_cast<int64_t>(wet_l[i])
                                         + (i == 0 ? prev_l_ : wet_l[i - 1])),
                    1);
            wet_right[2 * i + 1] = rshift_s(
                    static_cast<int32_t>(static_cast<int64_t>(wet_r[i])
                                         + (i == 0 ? prev_r_ : wet_r[i - 1])),
                    1);
        }
        prev_l_ = wet_l[frames_48 - 1];
        prev_r_ = wet_r[frames_48 - 1];
    }

    void reset() {
        for (int s = 0; s < sends; s++) {
            delay_[s].reset();
            chorus_[s].reset();
            down_l_[s].reset();
            down_r_[s].reset();
        }
        reverb_.reset();
        prev_l_ = 0;
        prev_r_ = 0;
    }

private:
    void decimate(const int32_t *left, const int32_t *right,
                  std::array<int32_t, frames_48> &out_l,
                  std::array<int32_t, frames_48> &out_r, int s) {
        for (std::size_t i = 0; i < frames_96; i++) {
            const int32_t l = down_l_[s].process(left[i]);
            const int32_t r = down_r_[s].process(right[i]);
            if ((i & 1) == 0) {
                out_l[i / 2] = l;
                out_r[i / 2] = r;
            }
        }
    }

    Scene scene_;
    float bpm_ = 120.0f;
    Delay delay_[sends];
    Chorus chorus_[sends];
    Reverb reverb_;
    bool reverb_used_   = false;
    float reverb_decay_ = 0.0f;
    int reverb_taps_    = 0;
    Biquad down_l_[sends], down_r_[sends];
    int32_t prev_l_ = 0;
    int32_t prev_r_ = 0;
};

} // namespace effects
