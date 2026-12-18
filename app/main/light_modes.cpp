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

// The flash's white at its start, a level that is bright on the bare
// pixels, and the time it takes to fall to nothing. Both are a first
// choice, not yet set by eye on the pixels.
constexpr float flash_white   = 48.0f;
constexpr float flash_seconds = 1.0f;

// The three coloured dice's levels, 0 to 255, before they are rounded.
struct Colour {
    float red   = 0;
    float green = 0;
    float blue  = 0;
};

// The twelve pitch classes' colours at full velocity, as the dice's levels
// of 255. They are computed here on paper, not by the chip:
//
//   1. The colour wheel as a screen draws it is laid once round the octave:
//      red at C, yellow at D, green at E, cyan at F sharp, blue at G sharp,
//      magenta at A sharp and red again at the next C. A semitone between
//      two of them has the die that is coming or going at half a level.
//   2. A screen's level is not light, and a die's level is. The levels go
//      through sRGB's exponent, light = level ^ 2.2, which makes half a
//      level 0.218 of the light.
//   3. The dice are not equally strong, and how they balance is set by
//      eye on the pixels themselves: red 255, green 96 and blue 40 together
//      look white. Those three are the dice's fulls, so a share of a colour
//      is that share of a die's full, and a mix is a mix of balanced light.
//      (The parts are loose pixels with no data sheet of their own, and a
//      camera's colour matrix reads their dice wrongly.)
//   4. A die alone does not look as bright as another, and two dice lit
//      look brighter than one. By eye, green at 72 and blue at 180 each
//      look as bright as red at 255. A colour's brightness is taken as the
//      sum of its dice's, each in proportion to its level, and every colour
//      is scaled to red's at full: a note is as bright in any colour, and
//      its mix is left as step 3 made it.
//
// A half-way note has 1 / 1.218 of its strong die's balanced full and
// 0.218 / 1.218 of its weak one's before it is scaled: C sharp is red at
// 198 and green at 16.
constexpr std::array<Colour, notes_per_octave> hues = {{
        {.red = 255, .green = 0, .blue = 0},  // C: red
        {.red = 198, .green = 16, .blue = 0}, // C sharp
        {.red = 109, .green = 41, .blue = 0}, // D: yellow
        {.red = 36, .green = 62, .blue = 0},  // D sharp
        {.red = 0, .green = 72, .blue = 0},   // E: green
        {.red = 0, .green = 69, .blue = 6},   // F
        {.red = 0, .green = 62, .blue = 26},  // F sharp: cyan
        {.red = 0, .green = 41, .blue = 78},  // G
        {.red = 0, .green = 0, .blue = 180},  // G sharp: blue
        {.red = 126, .green = 0, .blue = 91}, // A
        {.red = 209, .green = 0, .blue = 33}, // A sharp: magenta
        {.red = 243, .green = 0, .blue = 8},  // B
}};

uint8_t die_level(float level) {
    return static_cast<uint8_t>(
            std::lround(std::clamp(level, 0.0f, float{UINT8_MAX})));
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

Flash::Flash() : remaining_seconds_(flash_seconds) {}

Frame Flash::over(Frame frame, float elapsed_seconds) {
    if (remaining_seconds_ <= 0) {
        return frame;
    }
    const uint8_t white =
            die_level(flash_white * remaining_seconds_ / flash_seconds);
    for (Pixel &pixel : frame) {
        pixel.white = std::max(pixel.white, white);
    }
    remaining_seconds_ -= elapsed_seconds;
    return frame;
}

std::span<Mode *const> modes() {
    return all_modes;
}

} // namespace light
