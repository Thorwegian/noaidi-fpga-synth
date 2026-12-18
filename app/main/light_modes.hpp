// light_modes.hpp — what the case light shows: the modes, as pure arithmetic
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// A mode hears the MIDI stream and, asked at the frame rate, says what the
// chain of pixels shows. It knows nothing of the chip: case_light.cpp feeds
// it and sends its frames, and app/test/light_modes_test.cpp runs it on the
// host. A new way of showing MIDI is a new class here and a line in the list
// of modes.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace light {

// The pixels in the chain, fitted or not: a frame always carries them all.
constexpr size_t pixel_count = 4;

// A pixel's four levels in the order the chain takes them, each most
// significant bit first (SKC6812RGBW data sheet, section 13).
struct Pixel {
    uint8_t green;
    uint8_t red;
    uint8_t blue;
    uint8_t white;

    bool operator==(const Pixel &) const = default;
};

using Frame = std::array<Pixel, pixel_count>;

class Mode {
public:
    virtual ~Mode() = default;

    // The name the console knows the mode by.
    virtual std::string_view name() const = 0;

    // A channel-voice message as it arrived: the status byte and its data.
    virtual void hear(uint8_t status, uint8_t first, uint8_t second);

    // The frame for now. `steady` is the colour the console holds;
    // `elapsed_seconds` is the time since the frame before.
    virtual Frame show(Pixel steady, float elapsed_seconds) = 0;
};

// Every pixel the console's colour, whatever is played.
class Steady final : public Mode {
public:
    std::string_view name() const override;
    Frame show(Pixel steady, float elapsed_seconds) override;
};

// Left hand, right hand. The keyboard is split at middle C: the notes below
// it light the chain's first pixel and every second one after it, the notes
// from it up the others. A note's pitch class is its colour: the colour
// wheel is laid round the octave, red at C by way of yellow, green, cyan,
// blue and magenta back to red at the next C, so a note has one colour in
// every octave. Its velocity is its brightness; it stays lit while the key
// is held and fades once it is released. Notes that share
// a pixel add up. The white die is left to the console's colour, so a
// white set there lies under the playing.
class Hands final : public Mode {
public:
    std::string_view name() const override;
    void hear(uint8_t status, uint8_t first, uint8_t second) override;
    Frame show(Pixel steady, float elapsed_seconds) override;

private:
    struct Key {
        uint8_t holds = 0; // the channels holding the key down
        float level   = 0; // its light, 0 to 1
    };

    std::array<Key, 128> keys_{};
};

// The flash at power-on: every pixel's white die lit once and falling to
// nothing, which shows that each pixel works. It lies over whatever the
// mode draws.
class Flash final {
public:
    Flash();

    // The frame with what is left of the flash on its white dice;
    // `elapsed_seconds` is the time since the frame before.
    Frame over(Frame frame, float elapsed_seconds);

private:
    float remaining_seconds_;
};

// The modes there are, the first being the one the light starts in.
std::span<Mode *const> modes();

} // namespace light
