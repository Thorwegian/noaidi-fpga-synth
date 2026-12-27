// save_sound_core.hpp — the sound of a save, as pure arithmetic
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// While the flash is written, no code that lives in it runs and no
// interrupt either (ESP-IDF's spi_flash turns the cache off), on both
// cores. The bus task stands still, and the I2S hardware goes on round the
// return's ring of DMA buffers by itself, sending the same 64 frames 750
// times a second. With the effects in the ring that is a zip, about a
// tenth of a second of it for each file written.
//
// So a storage write has a sound of its own, made to be heard: the return
// is cross-faded to a soft tone before the write and back after it. One
// cycle of the tone is the ring's 64 frames, and each buffer of the ring
// holds its own part of the cycle, by its place (tdm_slots.hpp,
// RingOrder). The ring gone round by the hardware alone is then the tone
// going on, and whatever the bus task writes, whenever it runs, is in step
// with what the ring holds.
//
// The effects stand still under the tone: they are fed nothing while it
// stands and take up where they stopped, so that what the bus loses during
// the write never reaches a reverb's tail. Their feed is closed before
// they stop and opened after they start, and the splice is at silence.
//
// The USB sound card's capture is the one output that cannot carry the
// tone: its frames pass through the bus task, so the write is a hole in
// its stream, which a computer fills with silence in pieces. The capture
// is faded to silence before the tone begins and back after the tone has
// gone, and the hole falls in silence. Its fade is a long one, the length
// a radio takes to fade out when it loses its signal: a recording loses
// its sound there whatever is done, and a slow fade is heard as meant.
// The stage is there only while a computer has the capture stream open;
// with nobody recording it has no length and the tone begins at once.
//
// The path from the effects to the tone is one line of positions, in
// frames:
//
//   0 .......... tone_begins ........ tone_stands ........ end_position
//   all as it    the capture          the tone at its      the feed closed:
//   is           silent               level                the effects
//                                                          stand still
//
// It is walked forwards while a write is wanted and backwards when none
// is, a frame at a time, and turns round wherever it is. tdm_link.cpp
// walks it a chunk of the bus at a time and save_sound.cpp says when a
// write is wanted; app/test/save_sound_test.cpp runs it on the host.

#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace save_sound {

// One cycle of the tone: the frames of the return's ring, 750 Hz at the
// bus's 48 kHz.
inline constexpr int ring_frames = 64;

// The bus's frames in a millisecond.
inline constexpr int frames_per_ms = 48;

// The fade of the USB capture, 120 ms, the cross-fade between the effects
// and the tone, 20 ms, and the closing or opening of the effects' feed,
// 5 ms. The lengths are chosen by ear: a whole signal faded to silence in
// 20 ms is heard as a glitch.
inline constexpr int capture_fade_frames = 120 * frames_per_ms;
inline constexpr int fade_frames         = 20 * frames_per_ms;
inline constexpr int feed_frames         = 5 * frames_per_ms;

// The path's stages: where the tone begins, where it is at its level, and
// the end.
inline constexpr int tone_begins  = capture_fade_frames;
inline constexpr int tone_stands  = tone_begins + fade_frames;
inline constexpr int end_position = tone_stands + feed_frames;

// A gain of one, Q15.
inline constexpr int32_t unity = 1 << 15;

// The output's full scale in the return's word: 0.5 in Q18.14, as the
// master limiter puts its sum out (usb_audio_core.hpp, return_of_sample).
inline constexpr int32_t output_full_scale = 1 << 13;

// The tone's level: what the wave's whole numbers are multiplied by. 11
// makes its RMS 128.5, 36.1 dB under the output's full scale: about the
// level of the zip it stands in for, quiet but heard.
inline constexpr int32_t wave_level = 11;

// The tone's one cycle. A pulse of 6 frames summed over 8 frames, twice:
// a bump of 20 frames made of three parabolas, on a flat floor. Its mean
// over the cycle is a whole number, 6, and is taken out. The wave is above
// nought for 14 of its 64 frames, which gives it the even harmonics of an
// asymmetric wave: the second is 1.7 dB under the first, the third 4.7 dB.
constexpr std::array<int32_t, ring_frames> make_wave() {
    constexpr int pulse_frames = 6;
    constexpr int sum_frames   = 8;
    std::array<int32_t, ring_frames> wave{};
    std::fill_n(wave.begin(), pulse_frames, 1);
    for (int pass = 0; pass < 2; ++pass) {
        std::array<int32_t, ring_frames> summed{};
        int32_t sum = 0;
        for (int frame = 0; frame < ring_frames; ++frame) {
            sum += wave[frame];
            if (frame >= sum_frames) {
                sum -= wave[frame - sum_frames];
            }
            summed[frame] = sum;
        }
        wave = summed;
    }
    constexpr int32_t mean =
            pulse_frames * sum_frames * sum_frames / ring_frames;
    for (int32_t &value : wave) {
        value = (value - mean) * wave_level;
    }
    return wave;
}

inline constexpr std::array<int32_t, ring_frames> wave = make_wave();

// The gain at each frame of a fade of `frames` frames, Q15: 3x² - 2x³ of
// the way x through it, which leaves and arrives level. What fades out has
// what is left of one.
template <int frames>
constexpr std::array<uint16_t, frames + 1> make_fade() {
    std::array<uint16_t, frames + 1> fade{};
    constexpr int64_t whole = int64_t{frames} * frames * frames;
    for (int64_t frame = 0; frame <= frames; ++frame) {
        fade[frame] = static_cast<uint16_t>(
                (frame * frame * (3 * frames - 2 * frame) * unity + whole / 2)
                / whole);
    }
    return fade;
}

inline constexpr auto fade         = make_fade<fade_frames>();
inline constexpr auto capture_fade = make_fade<capture_fade_frames>();

// How far a position is into the stage that begins at `stage` and is
// `frames` long, as a gain: nought before it, one after it.
static_assert(fade_frames % feed_frames == 0,
              "the feed's curve is the fade's, read in whole steps");
constexpr int32_t stage_gain(int position, int stage, int frames) {
    return fade[std::clamp(position - stage, 0, frames)
                * (fade_frames / frames)];
}

// The gain of the USB capture at a position, Q15: down to nought before
// the tone begins.
constexpr int32_t capture_gain(int position) {
    return unity - capture_fade[std::min(position, capture_fade_frames)];
}

// The tone's gain at a position, Q15. The return's own gain is what is
// left of one.
constexpr int32_t tone_gain(int position) {
    return stage_gain(position, tone_begins, fade_frames);
}

// The gain of the effects' feed at a position, Q15: one up to the tone's
// full level, then down to nought.
constexpr int32_t feed_gain(int position) {
    return unity - stage_gain(position, tone_stands, feed_frames);
}

// A value times a Q15 gain, rounded to the nearest.
constexpr int32_t scaled(int32_t value, int32_t gain) {
    return static_cast<int32_t>((int64_t{value} * gain + unity / 2) >> 15);
}

// A word of the return at a position of the cross-fade: the word and the
// tone's value for its frame, each at its gain.
constexpr int32_t crossed(int32_t word, int32_t tone, int position) {
    const int32_t gain = tone_gain(position);
    return scaled(word, unity - gain) + scaled(tone, gain);
}

// The walk along the path, a chunk of the bus at a time.
class Crossfade {
public:
    // A chunk's frames on the path.
    struct Chunk {
        int first; // the position of its first frame
        int step;  // what each frame adds to it: 1, 0 or -1

        constexpr int position(int frame) const {
            return std::clamp(first + step * frame, 0, end_position);
        }
        // Whether the effects run for this chunk. They stand still for one
        // that is at the path's end throughout.
        constexpr bool feeds() const {
            return first < end_position || step != 0;
        }
    };

    // `places` is the number of buffers in the return's ring.
    explicit constexpr Crossfade(std::size_t places)
        : every_place_((1u << places) - 1) {}

    // The next chunk, of `frames` frames. `wanted` says a write is waiting
    // or under way; `recorded` says a computer has the USB capture open.
    // With nobody recording, the capture's stage has no length: the walk
    // is at its far end when a write is wanted and at rest when none is.
    constexpr Chunk next(bool wanted, bool recorded, int frames) {
        if (!recorded && position_ <= tone_begins) {
            position_ = wanted ? tone_begins : 0;
        }
        const Chunk chunk{position_, wanted ? (position_ < end_position ? 1 : 0)
                                            : (position_ > 0 ? -1 : 0)};
        position_ = chunk.position(frames);
        full_     = std::min(chunk.first, position_) >= tone_stands;
        if (!full_) {
            filled_ = 0;
        }
        return chunk;
    }

    // The chunk went into the ring's buffer at `place`; nothing for a
    // buffer whose place is not known, which is given no tone.
    constexpr void wrote(std::optional<std::size_t> place) {
        if (full_ && place) {
            filled_ |= 1u << *place;
        }
    }

    // Whether a write may start: every buffer of the ring holds the tone
    // at its level and the effects stand still.
    constexpr bool standing() const {
        return position_ == end_position && filled_ == every_place_;
    }

private:
    uint32_t every_place_;
    int position_    = 0;
    bool full_       = false; // the last chunk was the tone at its level
    uint32_t filled_ = 0;     // the places written so since it last was not
};

} // namespace save_sound
