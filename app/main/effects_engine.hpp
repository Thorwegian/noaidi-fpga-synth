// effects_engine.hpp — the effects at work on the bus's sends
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// The bus's chunks are 48 kHz, the effects' own rate: each send's stereo
// pair goes into its effect as it arrives and the wet sum goes back as it
// is. A chunk is 16 frames, a third of a millisecond.
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

#include "effects_core.hpp"
#include "effects_state.hpp"
#include "reverb_core.hpp"

namespace effects {

class Engine {
public:
    static constexpr std::size_t frames = 16;

    Engine() {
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
                // One plate for the rack: built once from the first send
                // that selects it; the second send's numbers do not reach it.
                if (!reverb_used) {
                    reverb_used = true;
                    reverb_.set_decay(reverb_decay_from_param(
                                              slot.param[reverb_param_decay]),
                                      reverb_noise_from_param(
                                              slot.param[reverb_param_noise]));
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

    // One chunk: each send's stereo floats in, the wet sum out, overwritten
    // (`frames` of each).
    void process(const float *const send_left[sends],
                 const float *const send_right[sends], float *wet_left,
                 float *wet_right) {
        std::fill(wet_left, wet_left + frames, 0.0f);
        std::fill(wet_right, wet_right + frames, 0.0f);
        for (int s = 0; s < sends; s++) {
            switch (scene_.send[s].effect) {
            case Id::delay:
                delay_[s].process(send_left[s], send_right[s], wet_left,
                                  wet_right, frames);
                break;
            case Id::chorus:
                chorus_[s].process(send_left[s], send_right[s], wet_left,
                                   wet_right, frames);
                break;
            default:
                break;
            }
        }
        if (reverb_used_) {
            // The sends that chose the Reverb sum into the one plate.
            std::array<float, frames> plate_left{}, plate_right{};
            for (int s = 0; s < sends; s++) {
                if (scene_.send[s].effect != Id::reverb) {
                    continue;
                }
                for (std::size_t i = 0; i < frames; i++) {
                    plate_left[i] += send_left[s][i];
                    plate_right[i] += send_right[s][i];
                }
            }
            reverb_.process(plate_left.data(), plate_right.data(), wet_left,
                            wet_right, frames);
        }
    }

    void reset() {
        for (int s = 0; s < sends; s++) {
            delay_[s].reset();
            chorus_[s].reset();
        }
        reverb_.reset();
    }

private:
    Scene scene_;
    float bpm_ = 120.0f;
    Delay delay_[sends];
    Chorus chorus_[sends];
    Reverb reverb_;
    bool reverb_used_ = false;
};

} // namespace effects
