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

// A pitch class's place on the colour wheel as a screen draws it: twelve
// places evenly round it, red at C, then yellow at D, green at E, cyan at
// F sharp, blue at G sharp, magenta at A sharp and back to red at the next
// C. The three primaries rise and fall in straight lines, as screen levels.
Colour wheel(int pitch_class) {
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

// A screen's level is not light: half a level is about a fifth of the light
// (the exponent 2.2 of sRGB). A die's light follows its level in a straight
// line, so the wheel's levels are turned into light before they are sent.
// C sharp, half-way from red to yellow, is full red with the green die at
// 55 of 255; at 128 it would lie three quarters of the way to yellow.
constexpr float screen_gamma = 2.2f;

// The twelve pitch classes' colours at full strength, as light.
std::array<Colour, notes_per_octave> pitch_class_hues() {
    std::array<Colour, notes_per_octave> colours;
    for (int pitch_class = 0; pitch_class < notes_per_octave; ++pitch_class) {
        const Colour screen  = wheel(pitch_class);
        colours[pitch_class] = {.red   = std::pow(screen.red, screen_gamma),
                                .green = std::pow(screen.green, screen_gamma),
                                .blue  = std::pow(screen.blue, screen_gamma)};
    }
    return colours;
}

const std::array<Colour, notes_per_octave> hues = pitch_class_hues();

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
        const Colour &hue = hues[note % notes_per_octave];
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
