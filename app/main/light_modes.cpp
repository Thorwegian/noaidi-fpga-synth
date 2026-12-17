// light_modes.cpp — what the case light shows (see light_modes.hpp)
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2

#include "light_modes.hpp"

#include <algorithm>
#include <cmath>

namespace light {

namespace {

constexpr uint8_t status_note_off       = 0x80;
constexpr uint8_t status_note_on        = 0x90;
constexpr uint8_t status_control_change = 0xB0;
constexpr uint8_t control_all_sound_off = 120;
constexpr uint8_t control_all_notes_off = 123;

constexpr int middle_c         = 60;
constexpr int notes_per_octave = 12;

// How long a released note's light takes to fall to 1/e of itself.
constexpr float release_seconds = 0.3f;

// Below this a level shows as nothing on an eight-bit die, and is nothing.
constexpr float dark_level = 1.0f / 512.0f;

struct Colour {
    float red   = 0;
    float green = 0;
    float blue  = 0;
};

// A pitch class's colour at full strength: twelve hues evenly round the
// colour wheel, red at C, green at E and blue at G sharp.
Colour hue_of(int pitch_class) {
    const float sextant =
            static_cast<float>(pitch_class) * 6.0f / notes_per_octave;
    const float rising  = sextant - std::floor(sextant);
    const float falling = 1.0f - rising;
    switch (static_cast<int>(sextant)) {
    case 0:
        return {.red = 1, .green = rising, .blue = 0};
    case 1:
        return {.red = falling, .green = 1, .blue = 0};
    case 2:
        return {.red = 0, .green = 1, .blue = rising};
    case 3:
        return {.red = 0, .green = falling, .blue = 1};
    case 4:
        return {.red = rising, .green = 0, .blue = 1};
    default:
        return {.red = 1, .green = 0, .blue = falling};
    }
}

uint8_t die_level(float light) {
    return static_cast<uint8_t>(
            std::lround(std::clamp(light, 0.0f, 1.0f) * UINT8_MAX));
}

Steady steady_mode;
Hands hands_mode;
constexpr std::array<Mode *, 2> all_modes = {&hands_mode, &steady_mode};

} // namespace

void Mode::hear(uint8_t, uint8_t, uint8_t) {}

std::string_view Steady::name() const {
    return "steady";
}

Frame Steady::show(Pixel steady, float) {
    Frame frame;
    frame.fill(steady);
    return frame;
}

std::string_view Hands::name() const {
    return "hands";
}

void Hands::hear(uint8_t status, uint8_t first, uint8_t second) {
    const uint8_t kind = status & 0xF0;
    if (kind == status_control_change) {
        if (first == control_all_sound_off || first == control_all_notes_off) {
            for (Key &key : keys_) {
                key.holds = 0;
                if (first == control_all_sound_off) {
                    key.level = 0;
                }
            }
        }
        return;
    }
    if (kind != status_note_on && kind != status_note_off) {
        return;
    }
    Key &key = keys_[first & 0x7F];
    // A note on at velocity zero is a note off (MIDI 1.0).
    if (kind == status_note_on && second != 0) {
        ++key.holds;
        key.level = std::max(key.level, static_cast<float>(second) / 127.0f);
    } else if (key.holds != 0) {
        --key.holds;
    }
}

Frame Hands::show(Pixel steady, float elapsed_seconds) {
    const float kept = std::exp(-elapsed_seconds / release_seconds);
    std::array<Colour, 2> hands{};
    for (size_t note = 0; note < keys_.size(); ++note) {
        Key &key = keys_[note];
        if (key.holds == 0) {
            key.level = key.level * kept < dark_level ? 0 : key.level * kept;
        }
        if (key.level == 0) {
            continue;
        }
        // The eye's sense of brightness is far from linear in the die's
        // current: the square brings half a velocity near half as bright.
        const float light = key.level * key.level;
        const Colour hue  = hue_of(static_cast<int>(note) % notes_per_octave);
        Colour &hand      = hands[static_cast<int>(note) < middle_c ? 0 : 1];
        hand.red += hue.red * light;
        hand.green += hue.green * light;
        hand.blue += hue.blue * light;
    }
    Frame frame;
    for (size_t pixel = 0; pixel < frame.size(); ++pixel) {
        const Colour &hand = hands[pixel % hands.size()];
        frame[pixel]       = {.green = die_level(hand.green),
                              .red   = die_level(hand.red),
                              .blue  = die_level(hand.blue),
                              .white = steady.white};
    }
    return frame;
}

std::span<Mode *const> modes() {
    return all_modes;
}

} // namespace light
