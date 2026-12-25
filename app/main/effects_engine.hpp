// effects_engine.hpp — the effects at work on the bus's sends
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// The bus's chunks are 48 kHz, the effects' own rate: each send's stereo
// pair goes into its effect as it arrives and the wet sum goes back
// through the output low-pass's twin. A chunk is 16 frames, a third of a
// millisecond.
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

#include "effects_core.hpp"
#include "effects_state.hpp"
#include "reverb_core.hpp"

namespace effects {

// Every coefficient a parameter's value can ask for, worked out once when
// the engine is built: the exponentials, the powers and the sines are here,
// and a knob's message costs a table read.
struct ParameterTables {
    static constexpr std::size_t values = 128;
    std::array<float, values> lowpass; // LowPass::coefficient, 48 kHz
    std::array<float, values> highpass;
    std::array<QuadratureOscillator::Step, values> chorus;

    ParameterTables() {
        for (std::size_t v = 0; v < values; v++) {
            const uint8_t value = static_cast<uint8_t>(v);
            lowpass[v]  = LowPass::coefficient(lowpass_from_param(value));
            highpass[v] = LowPass::coefficient(highpass_from_param(value));
            chorus[v] =
                    QuadratureOscillator::step(chorus_rate_from_param(value));
        }
    }
};

// The output low-pass's twin. The FPGA's output low-pass
// (rtl/dsp/output_lpf.sv) filters the voices' mix and not the return, so
// the wet sum takes the same pole here. That filter moves an eighth of the
// way to its input at every 96 kHz sample, and a sample of this rate is two
// of those steps.
constexpr float output_lowpass_step_96k = 1.0f / 8.0f;
constexpr float output_lowpass_coefficient =
        1.0f
        - (1.0f - output_lowpass_step_96k) * (1.0f - output_lowpass_step_96k);

class Engine {
public:
    static constexpr std::size_t frames = 16;
    // A knob sweep sends a value per step, and every step of the plate's
    // decay or high-pass wants a new response: the plate waits until the
    // two have been still for 250 ms of frames, so one turn of a knob
    // costs one rebuild.
    static constexpr std::size_t response_hold = 12000;

    Engine() {
        // No effect is selected yet, so the first scene applies every
        // parameter.
        for (SendState &slot : scene_.send) {
            select_effect(slot, Id::off);
        }
        configure(Scene(), 120.0f);
        for (LowPass &channel : output_lowpass_) {
            channel.set_coefficient(output_lowpass_coefficient);
        }
        // Nothing rings yet: the plate takes its numbers without the hold.
        reverb_.set_lowpass(tables_.lowpass[plate_lowpass_]);
        build_response();
    }

    // Takes the scene and the tempo; the Delay's times follow in seconds.
    // A parameter is applied when its value is new, and from its table
    // where it needs a coefficient. Everything follows at once but the
    // plate's response.
    void configure(const Scene &scene, float bpm) {
        const float tempo = bpm > 0.0f ? bpm : 120.0f;
        bool reverb_used  = false;
        for (int s = 0; s < sends; s++) {
            const SendState &slot = scene.send[s];
            const SendState &was  = scene_.send[s];
            const bool selected   = slot.effect != was.effect;
            const auto changed    = [&](int param) {
                return selected || slot.param[param] != was.param[param];
            };
            switch (slot.effect) {
            case Id::delay:
                if (tempo != bpm_ || changed(delay_param_time_left)
                    || changed(delay_param_time_right)) {
                    delay_[s].set_times(
                            division_seconds(slot.param[delay_param_time_left],
                                             tempo),
                            division_seconds(slot.param[delay_param_time_right],
                                             tempo));
                }
                if (changed(delay_param_feedback)) {
                    delay_[s].set_feedback(delay_feedback_from_param(
                            slot.param[delay_param_feedback]));
                }
                if (changed(delay_param_highpass)
                    || changed(delay_param_lowpass)) {
                    delay_[s].set_tone(
                            tables_.highpass[slot.param[delay_param_highpass]],
                            tables_.lowpass[slot.param[delay_param_lowpass]]);
                }
                break;
            case Id::chorus:
                if (changed(chorus_param_rate)) {
                    chorus_[s].set_rate(
                            tables_.chorus[slot.param[chorus_param_rate]]);
                }
                break;
            case Id::reverb:
                // One plate for the rack: it takes the numbers of the first
                // send that selects it; the second send's do not reach it.
                if (!reverb_used) {
                    reverb_used            = true;
                    const uint8_t decay    = slot.param[reverb_param_decay];
                    const uint8_t highpass = slot.param[reverb_param_highpass];
                    const uint8_t lowpass  = slot.param[reverb_param_lowpass];
                    if (decay != plate_decay_ || highpass != plate_highpass_) {
                        plate_decay_    = decay;
                        plate_highpass_ = highpass;
                        response_still_ = 0;
                        response_due_   = true;
                    }
                    if (lowpass != plate_lowpass_) {
                        plate_lowpass_ = lowpass;
                        reverb_.set_lowpass(tables_.lowpass[lowpass]);
                    }
                }
                break;
            default:
                break;
            }
        }
        scene_       = scene;
        bpm_         = tempo;
        reverb_used_ = reverb_used;
    }

    const Scene &scene() const {
        return scene_;
    }
    float bpm() const {
        return bpm_;
    }

    // One chunk: each send's stereo floats in, the wet sum out through the
    // output low-pass's twin, overwritten (`frames` of each).
    void process(const float *const send_left[sends],
                 const float *const send_right[sends], float *wet_left,
                 float *wet_right) {
        std::fill(wet_left, wet_left + frames, 0.0f);
        std::fill(wet_right, wet_right + frames, 0.0f);
        if (response_due_) {
            response_still_ += frames;
            if (response_still_ >= response_hold) {
                build_response();
            }
        }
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
        for (std::size_t i = 0; i < frames; i++) {
            wet_left[i]  = output_lowpass_[0].process(wet_left[i]);
            wet_right[i] = output_lowpass_[1].process(wet_right[i]);
        }
    }

    void reset() {
        for (int s = 0; s < sends; s++) {
            delay_[s].reset();
            chorus_[s].reset();
        }
        reverb_.reset();
        for (LowPass &channel : output_lowpass_) {
            channel.reset();
        }
    }

private:
    void build_response() {
        reverb_.set_response(reverb_decay_from_param(plate_decay_),
                             highpass_from_param(plate_highpass_));
        response_due_ = false;
    }

    const ParameterTables tables_;
    Scene scene_;
    float bpm_ = 120.0f;
    Delay delay_[sends];
    Chorus chorus_[sends];
    Reverb reverb_;
    LowPass output_lowpass_[2]; // left, right
    bool reverb_used_ = false;
    // The plate's parameters as the scene has them, and for how many
    // frames its response has been asked for.
    uint8_t plate_decay_        = reverb_decay_default;
    uint8_t plate_highpass_     = reverb_highpass_default;
    uint8_t plate_lowpass_      = reverb_lowpass_default;
    std::size_t response_still_ = 0;
    bool response_due_          = false;
};

} // namespace effects
