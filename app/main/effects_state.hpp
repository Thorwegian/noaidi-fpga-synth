// effects_state.hpp — the effects' scene state: what each send runs and
// its parameters
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// The scene holds one slot per send (send 1 and send 2). Choosing an
// effect for a slot loads that effect's defaults; the slot's parameters
// then mean that effect's parameters, numbered from 0. The values are
// 7-bit on the wire (0..127) and are scaled here.
#pragma once

#include <array>
#include <cmath>
#include <cstdint>

#include "effects_core.hpp"

namespace effects {

// Effect numbers: the SysEx select value and the scene's.
enum class Id : uint8_t { off = 0, delay = 1, reverb = 2, chorus = 3 };

inline const char *id_name(Id id) {
    switch (id) {
    case Id::off:
        return "off";
    case Id::delay:
        return "delay";
    case Id::reverb:
        return "reverb";
    case Id::chorus:
        return "chorus";
    }
    return "?";
}

inline constexpr int sends       = 2;
inline constexpr int param_count = 8;

// Parameter numbers, per effect.
inline constexpr int delay_param_time_left  = 0; // division index 0..9
inline constexpr int delay_param_time_right = 1; // division index 0..9
inline constexpr int delay_param_feedback   = 2; // 0..127 -> 0..0.95
inline constexpr int delay_param_lowpass    = 3; // 0..127 -> 500 Hz..20 kHz
inline constexpr int delay_param_highpass   = 4; // 0..127 -> 20 Hz..2 kHz
inline constexpr int chorus_param_rate      = 0; // 0..127 -> 0.05..2.0 Hz
inline constexpr int reverb_param_decay     = 0; // 0..127 -> 0.3..2.0 s
inline constexpr int reverb_param_lowpass   = 1; // 0..127 -> 500 Hz..20 kHz
inline constexpr int reverb_param_highpass  = 2; // 0..127 -> 20 Hz..2 kHz

// 47/127 of the feedback range is 0.35, the Delay's default.
inline constexpr uint8_t delay_feedback_default = 47;
// 36/127 of the rate range is 0.60 Hz, the Chorus's default.
inline constexpr uint8_t chorus_rate_default = 36;
// 90/127 of the decay range is 1.50 s, the plate's default.
inline constexpr uint8_t reverb_decay_default = 90;
// The tone corners' defaults: the Delay's loop passes 303 Hz to 4.96 kHz,
// the plate 351 Hz to 3.50 kHz.
inline constexpr uint8_t delay_lowpass_default   = 79;
inline constexpr uint8_t delay_highpass_default  = 75;
inline constexpr uint8_t reverb_lowpass_default  = 67;
inline constexpr uint8_t reverb_highpass_default = 79;

inline float delay_feedback_from_param(uint8_t value) {
    return static_cast<float>(value) / 127.0f * 0.95f;
}

inline float chorus_rate_from_param(uint8_t value) {
    return 0.05f + static_cast<float>(value) / 127.0f * 1.95f;
}

inline float reverb_decay_from_param(uint8_t value) {
    return 0.3f + static_cast<float>(value) / 127.0f * 1.7f;
}

// A tone corner in Hz, on a logarithmic scale: the low-pass from 500 Hz to
// 20 kHz, the high-pass from 20 Hz to 2 kHz. The Delay and the Reverb share
// the scales, so a knob's place means one corner on both.
inline float lowpass_from_param(uint8_t value) {
    return 500.0f * std::pow(40.0f, static_cast<float>(value) / 127.0f);
}

inline float highpass_from_param(uint8_t value) {
    return 20.0f * std::pow(100.0f, static_cast<float>(value) / 127.0f);
}

struct SendState {
    Id effect = Id::off;
    std::array<uint8_t, param_count> param{};
};

// Selecting an effect loads its defaults.
inline void select_effect(SendState &slot, Id effect) {
    slot.effect = effect;
    slot.param.fill(0);
    switch (effect) {
    case Id::delay:
        slot.param[delay_param_time_left] =
                static_cast<uint8_t>(delay_left_default);
        slot.param[delay_param_time_right] =
                static_cast<uint8_t>(delay_right_default);
        slot.param[delay_param_feedback] = delay_feedback_default;
        slot.param[delay_param_lowpass]  = delay_lowpass_default;
        slot.param[delay_param_highpass] = delay_highpass_default;
        break;
    case Id::chorus:
        slot.param[chorus_param_rate] = chorus_rate_default;
        break;
    case Id::reverb:
        slot.param[reverb_param_decay]    = reverb_decay_default;
        slot.param[reverb_param_lowpass]  = reverb_lowpass_default;
        slot.param[reverb_param_highpass] = reverb_highpass_default;
        break;
    default:
        break;
    }
}

struct Scene {
    std::array<SendState, sends> send{};

    Scene() {
        reset();
    }

    // The standard scene: Reverb on send 1, Delay on send 2.
    void reset() {
        select_effect(send[0], Id::reverb);
        select_effect(send[1], Id::delay);
    }

    // A send takes an effect. There is one plate reverb in the rack, so
    // a send that takes it takes it from the send that has it: the two
    // slots cannot disagree about its settings.
    void select(int index, Id effect) {
        if (effect == Id::reverb) {
            for (SendState &slot : send) {
                if (slot.effect == Id::reverb) {
                    select_effect(slot, Id::off);
                }
            }
        }
        select_effect(send[index], effect);
    }
};

} // namespace effects
