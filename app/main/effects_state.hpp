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
inline constexpr int chorus_param_rate      = 0; // 0..127 -> 0.05..2.0 Hz
inline constexpr int reverb_param_decay     = 0; // 0..127 -> 0.3..2.0 s
inline constexpr int reverb_param_noise     = 1; // 0 uniform, 1 sign, 2 velvet

// 47/127 of the feedback range is 0.35, the Delay's default.
inline constexpr uint8_t delay_feedback_default = 47;
// 36/127 of the rate range is 0.60 Hz, the Chorus's default.
inline constexpr uint8_t chorus_rate_default = 36;
// 90/127 of the decay range is 1.50 s, the plate's default.
inline constexpr uint8_t reverb_decay_default = 90;

inline float delay_feedback_from_param(uint8_t value) {
    return static_cast<float>(value) / 127.0f * 0.95f;
}

inline float chorus_rate_from_param(uint8_t value) {
    return 0.05f + static_cast<float>(value) / 127.0f * 1.95f;
}

inline float reverb_decay_from_param(uint8_t value) {
    return 0.3f + static_cast<float>(value) / 127.0f * 1.7f;
}

// The noise under the plate's envelope: a value of any size at every
// sample; a sign at every sample, all of one size; or velvet noise, one
// signed pulse of that size at a random place in each short frame and
// nothing between.
enum class Noise : uint8_t { uniform, sign, velvet };

inline Noise reverb_noise_from_param(uint8_t value) {
    return value == 0   ? Noise::uniform
           : value == 1 ? Noise::sign
                        : Noise::velvet;
}

inline const char *noise_name(Noise noise) {
    switch (noise) {
    case Noise::uniform:
        return "uniform";
    case Noise::sign:
        return "sign";
    case Noise::velvet:
        return "velvet";
    }
    return "?";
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
        break;
    case Id::chorus:
        slot.param[chorus_param_rate] = chorus_rate_default;
        break;
    case Id::reverb:
        slot.param[reverb_param_decay] = reverb_decay_default;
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
