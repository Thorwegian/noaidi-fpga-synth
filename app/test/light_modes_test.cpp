// light_modes_test.cpp — the case light's modes on the host
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// What the modes draw for what they hear, as numbers: which pixel a note
// lights, in which colour and how brightly, that it holds while the key is
// down and fades once it is up, that the steady mode hears nothing, and
// that the flash at power-on lights every white die and falls to nothing.

#include <cmath>
#include <cstdio>
#include <string>

#include "light_modes.hpp"

namespace {

using light::Frame;
using light::Pixel;

int g_failures = 0;

void check(bool ok, const std::string &what) {
    if (!ok) {
        std::printf("FAIL %s\n", what.c_str());
        ++g_failures;
    }
}

constexpr Pixel lamp       = {.green = 0, .red = 0, .blue = 0, .white = 48};
constexpr float frame      = 0.02f;
constexpr uint8_t note_on  = 0x90;
constexpr uint8_t note_off = 0x80;
constexpr uint8_t control  = 0xB0;

constexpr uint8_t c3       = 48;
constexpr uint8_t c_sharp3 = 49;
constexpr uint8_t d3       = 50;
constexpr uint8_t b3       = 59;
constexpr uint8_t e3       = 52;
constexpr uint8_t e4       = 64;
constexpr uint8_t g_sharp4 = 68;

Frame after(light::Mode &mode, float seconds) {
    Frame shown{};
    const long frames = std::lround(seconds / frame);
    for (long drawn = 0; drawn < frames; ++drawn) {
        shown = mode.show(lamp, frame);
    }
    return shown;
}

Pixel colour(uint8_t red, uint8_t green, uint8_t blue) {
    return {.green = green, .red = red, .blue = blue, .white = lamp.white};
}

} // namespace

int main() {
    {
        light::Hands hands;
        const Frame rest = hands.show(lamp, frame);
        check(rest[0] == lamp && rest[1] == lamp && rest[2] == lamp
                      && rest[3] == lamp,
              "hands at rest: every pixel is the console's white, no colour");
    }
    {
        light::Hands hands;
        hands.hear(note_on, c3, 127);
        const Frame shown = hands.show(lamp, frame);
        check(shown[0] == colour(255, 0, 0),
              "C below middle C at full velocity: the first pixel red at its full");
        check(shown[1] == lamp, "and the second pixel untouched");
        check(shown[2] == shown[0] && shown[3] == shown[1],
              "the chain alternates: pixels 3 and 4 as 1 and 2");
        check(after(hands, 2.0f)[0] == colour(255, 0, 0),
              "a held key keeps its light for two seconds");
    }
    {
        light::Hands hands;
        hands.hear(note_on, e4, 127);
        const Frame shown = hands.show(lamp, frame);
        check(shown[1] == colour(0, 72, 0) && shown[0] == lamp,
              "E above middle C: the second pixel green at its full, the first not");
        hands.hear(note_on | 3, g_sharp4, 127);
        check(hands.show(lamp, frame)[1] == colour(0, 72, 180),
              "G sharp beside it, on another channel: blue added to green");
    }
    {
        // Red at 255, green at 96 and blue at 40 together look white; red at
        // 255, green at 72 and blue at 180 each look as bright as the others.
        // A half-way colour's weak die is at half a screen level, 0.218 of
        // the light (0.5 to the power of 2.2), and the two dice together
        // give one die's light: 1 / 1.218 and 0.218 / 1.218 of their fulls.
        light::Hands c_sharp;
        c_sharp.hear(note_on, c_sharp3, 127);
        check(c_sharp.show(lamp, frame)[0] == colour(198, 16, 0),
              "C sharp is orange: red at 198 and green at 16, as bright "
              "as C");
        light::Hands d;
        d.hear(note_on, d3, 127);
        check(d.show(lamp, frame)[0] == colour(109, 41, 0),
              "D is yellow: red and green as they balance, no brighter "
              "than C");
        light::Hands b;
        b.hear(note_on, b3, 127);
        check(b.show(lamp, frame)[0] == colour(243, 0, 8),
              "B closes the circle: red at 243 with blue at 8, one step "
              "short of C's red");
    }
    {
        light::Hands hands;
        hands.hear(note_on, c3, 64);
        // (64 / 127) squared of red's full, 255
        check(hands.show(lamp, frame)[0] == colour(65, 0, 0),
              "half velocity: a quarter of the light, 65 of 255");
    }
    {
        light::Hands hands;
        hands.hear(note_on, c3, 127);
        hands.hear(note_on, e3, 127);
        check(hands.show(lamp, frame)[0] == colour(255, 72, 0),
              "C and E in one hand: their colours add on one pixel");
    }
    {
        light::Hands hands;
        hands.hear(note_on, c3, 127);
        hands.show(lamp, frame);
        hands.hear(note_off, c3, 0);
        const int red = after(hands, 0.3f)[0].red;
        // The level falls to 1/e in 0.3 s and the light is its square.
        const int expected =
                static_cast<int>(std::lround(255.0f * std::exp(-2.0f)));
        check(std::abs(red - expected) <= 2,
              "0.3 s after its key is up a note is at 1/e squared of its "
              "light, "
                      + std::to_string(expected) + " of 255 (got "
                      + std::to_string(red) + ")");
        check(after(hands, 3.0f)[0] == lamp,
              "three seconds on it is dark, and the white is as it was");
    }
    {
        light::Hands hands;
        hands.hear(note_on, c3, 127);
        hands.hear(note_on, c3, 0);
        check(after(hands, 3.0f)[0] == lamp,
              "a note on at velocity zero releases the key");
    }
    {
        light::Hands hands;
        hands.hear(note_on, c3, 127);
        hands.hear(note_on | 1, c3, 127);
        hands.hear(note_off, c3, 0);
        check(after(hands, 3.0f)[0] == colour(255, 0, 0),
              "a key held on two channels stays lit when one lets go");
        hands.hear(note_off | 1, c3, 0);
        check(after(hands, 3.0f)[0] == lamp, "and goes dark when both have");
    }
    {
        light::Hands hands;
        hands.hear(note_on, c3, 127);
        hands.hear(control, 120, 0);
        check(hands.show(lamp, frame)[0] == lamp,
              "All Sound Off (CC 120) darkens the notes at once");
        hands.hear(note_on, c3, 127);
        hands.hear(control, 123, 0);
        check(hands.show(lamp, frame)[0] != lamp
                      && after(hands, 3.0f)[0] == lamp,
              "All Notes Off (CC 123) lets them go, and they fade");
    }
    {
        light::Steady steady;
        steady.hear(note_on, c3, 127);
        const Frame shown = steady.show(colour(1, 2, 3), frame);
        check(shown[0] == colour(1, 2, 3) && shown[3] == colour(1, 2, 3),
              "steady: every pixel the console's colour, notes or not");
    }
    {
        light::Flash flash;
        const Frame dark{};
        const Frame first = flash.over(dark, frame);
        check(first[0].white == 48 && first[3].white == 48 && first[0].red == 0
                      && first[0].green == 0 && first[0].blue == 0,
              "the flash: every pixel's white die lit at the start");
        Frame shown    = first;
        uint8_t before = first[0].white;
        bool falling   = true;
        for (int drawn = 0; drawn < 24; ++drawn) {
            shown   = flash.over(dark, frame);
            falling = falling && shown[0].white <= before;
            before  = shown[0].white;
        }
        check(falling && shown[0].white > 0 && shown[0].white < 48,
              "the flash: half a second on it is lower and not yet dark");
        for (int drawn = 0; drawn < 50; ++drawn) {
            shown = flash.over(dark, frame);
        }
        check(shown == dark,
              "the flash: dark after its second, and it stays so");
        light::Flash over_lamp;
        check(over_lamp.over(Frame{colour(1, 2, 3), lamp, lamp, lamp}, frame)[0]
                      == colour(1, 2, 3),
              "the flash: it leaves the colours and a white as bright alone");
    }
    {
        const auto modes = light::modes();
        check(modes.size() == 2 && modes[0]->name() == "hands"
                      && modes[1]->name() == "steady",
              "the modes by name, hands first: the light starts in it");
    }
    if (g_failures == 0) {
        std::printf("light modes: ALL PASS\n");
        return 0;
    }
    std::printf("light modes: FAIL (%d failures)\n", g_failures);
    return 1;
}
