// save_sound_test.cpp — the sound of a save, off the chip
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
//   1. the tone's cycle is the wave it is said to be: its whole numbers,
//      no mean, its level, its harmonics
//   2. the cross-fade starts at nought, ends at one, never turns back, and
//      its two halves mirror each other
//   3. the return passes bit for bit while no write is wanted, and is the
//      tone alone once the fade is through
//   4. the walk takes 145 ms to the tone standing while a computer records
//      over USB and 25 ms while none does, stands only once every buffer of
//      the ring holds the tone at its level, and takes as long back
//   5. the effects are fed until their feed is closed, not while the tone
//      stands, and again from the first chunk of the way back
//   6. a walk turned round mid-way goes back from where it is
//   7. a ring whose places are not known is given no tone and never stands
//   8. on a ring of four buffers the tone goes on unbroken through a
//      storage write: while the bus goes round the ring alone, for any
//      number of chunks, and when the task writes again
//   9. the USB capture passes bit for bit at rest, falls to nought over
//      120 ms and is silent wherever the tone is heard
//------------------------------------------------------------------------
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <numbers>
#include <numeric>
#include <optional>
#include <vector>

#include "save_sound_core.hpp"

namespace {

int errors = 0;

void check(bool ok, const char *what) {
    if (!ok) {
        std::printf("FAIL: %s\n", what);
        errors++;
    } else {
        std::printf("ok: %s\n", what);
    }
}

constexpr int chunk_frames = 16;
constexpr int places       = save_sound::ring_frames / chunk_frames;
constexpr int end_chunks   = save_sound::end_position / chunk_frames;
constexpr int tone_chunks =
        (save_sound::end_position - save_sound::tone_begins) / chunk_frames;

// The size of the wave's harmonic, by the sum that defines it.
double harmonic(int number) {
    double real      = 0;
    double imaginary = 0;
    for (int frame = 0; frame < save_sound::ring_frames; ++frame) {
        const double angle =
                2 * std::numbers::pi * number * frame / save_sound::ring_frames;
        real += save_sound::wave[frame] * std::cos(angle);
        imaginary -= save_sound::wave[frame] * std::sin(angle);
    }
    return std::hypot(real, imaginary);
}

double decibels(double ratio) {
    return 20 * std::log10(ratio);
}

// The return's ring as the bus and the task see it: four buffers of 16
// frames, the bus going through them in order, each one queued for the task
// as the bus leaves it, the queue one shorter than the ring.
struct Ring {
    std::array<std::array<int32_t, chunk_frames>, places> buffers{};
    std::deque<int> to_fill;
    int bus = 0; // the buffer the bus is in

    // The bus goes through a buffer, whose frames are what is heard. With
    // the interrupts off, the task hears of no buffer that was left.
    void play(std::vector<int32_t> &heard, bool interrupts = true) {
        heard.insert(heard.end(), buffers[bus].begin(), buffers[bus].end());
        if (interrupts) {
            left(bus);
        }
        bus = (bus + 1) % places;
    }

    void left(int buffer) {
        if (to_fill.size() == places - 1) {
            to_fill.pop_front();
        }
        to_fill.push_back(buffer);
    }

    // The task writes a chunk of the return, all of it `word`.
    void write(save_sound::Crossfade &walk, bool wanted, int32_t word) {
        const save_sound::Crossfade::Chunk chunk =
                walk.next(wanted, true, chunk_frames);
        const int place = to_fill.front();
        to_fill.pop_front();
        for (int frame = 0; frame < chunk_frames; ++frame) {
            buffers[place][frame] = save_sound::crossed(
                    word, save_sound::wave[place * chunk_frames + frame],
                    chunk.position(frame));
        }
        walk.wrote(place);
    }
};

} // namespace

int main() {
    // 1. The wave.
    {
        const std::array<int32_t, 20> bump = {1,  3,  6,  10, 15, 21, 27,
                                              33, 37, 39, 39, 37, 33, 27,
                                              21, 15, 10, 6,  3,  1};
        bool as_said                       = true;
        for (int frame = 0; frame < save_sound::ring_frames; ++frame) {
            const int32_t value = frame < 20 ? bump[frame] : 0;
            as_said             = as_said
                      && save_sound::wave[frame]
                                 == (value - 6) * save_sound::wave_level;
        }
        check(as_said, "the wave is the bump of 20 frames less 6, at its "
                       "level");
        check(std::accumulate(save_sound::wave.begin(), save_sound::wave.end(),
                              0)
                      == 0,
              "the wave has no mean");
        int above      = 0;
        double squares = 0;
        for (const int32_t value : save_sound::wave) {
            above += value > 0;
            squares += static_cast<double>(value) * value;
        }
        check(above == 14, "the wave is above nought for 14 of 64 frames");
        const double level =
                decibels(std::sqrt(squares / save_sound::ring_frames)
                         / save_sound::output_full_scale);
        std::printf("   the tone's RMS is %.2f dB of the output's full "
                    "scale\n",
                    level);
        check(std::abs(level + 36.0) < 0.25,
              "the tone is 36 dB under the output's full scale");
        const double second = decibels(harmonic(2) / harmonic(1));
        const double third  = decibels(harmonic(3) / harmonic(1));
        std::printf("   harmonics 2 to 7:");
        for (int number = 2; number <= 7; ++number) {
            std::printf(" %.1f", decibels(harmonic(number) / harmonic(1)));
        }
        std::printf(" dB\n");
        check(std::abs(second + 1.7) < 0.05 && std::abs(third + 4.7) < 0.05,
              "the second harmonic is 1.7 dB under the first, the third "
              "4.7 dB");
    }

    // 2. The cross-fade's curve.
    {
        bool rises   = true;
        bool mirrors = true;
        for (int frame = 1; frame <= save_sound::fade_frames; ++frame) {
            rises = rises
                    && save_sound::fade[frame] >= save_sound::fade[frame - 1];
            mirrors = mirrors
                      && std::abs(save_sound::fade[frame]
                                  + save_sound::fade[save_sound::fade_frames
                                                     - frame]
                                  - save_sound::unity)
                                 <= 1;
        }
        check(save_sound::fade.front() == 0
                      && save_sound::fade.back() == save_sound::unity,
              "the fade goes from nought to one");
        check(rises, "the fade never turns back");
        check(mirrors, "the fade's halves mirror each other");
        check(save_sound::fade[1] <= 1
                      && save_sound::unity
                                         - save_sound::fade
                                                 [save_sound::fade_frames - 1]
                                 <= 1,
              "the fade leaves and arrives level");
    }

    // 3. The return under the fade.
    {
        bool passes = true;
        bool alone  = true;
        for (const int32_t word :
             {0, 1, -1, 12345, -12345, INT32_MAX, INT32_MIN}) {
            for (const int position : {0, save_sound::tone_begins}) {
                passes = passes
                         && save_sound::crossed(word, 363, position) == word;
            }
            for (const int position :
                 {save_sound::tone_stands, save_sound::end_position}) {
                alone = alone
                        && save_sound::crossed(word, 363, position) == 363;
            }
        }
        check(passes, "at rest, and until the tone begins, the return passes "
                      "bit for bit");
        check(alone, "past the fade the return is the tone alone");
        check(save_sound::feed_gain(0) == save_sound::unity
                      && save_sound::feed_gain(save_sound::tone_stands)
                                 == save_sound::unity
                      && save_sound::feed_gain(save_sound::end_position) == 0,
              "the feed is open up to the tone's level and closed at the "
              "end");
    }

    // 4 and 5. The walk there and back, the places written in order: with
    // a computer recording over USB, and with none.
    for (const bool recorded : {true, false}) {
        const int way_chunks = recorded ? end_chunks : tone_chunks;
        std::printf("-- %s, the way is %d ms\n",
                    recorded ? "a computer records" : "nobody records",
                    way_chunks * chunk_frames / save_sound::frames_per_ms);
        check(way_chunks * chunk_frames
                      == (recorded ? 145 : 25) * save_sound::frames_per_ms,
              "the way is 145 ms with a computer recording, 25 ms with none");

        save_sound::Crossfade walk{places};
        const save_sound::Crossfade::Chunk rest =
                walk.next(false, recorded, chunk_frames);
        check(rest.first == 0 && rest.step == 0 && rest.feeds(),
              "with no write wanted the walk rests and the effects run");

        int chunks        = 0;
        int fed           = 0;
        int stood_at      = -1;
        bool fed_to_close = true;
        for (; chunks < way_chunks + 8; ++chunks) {
            const save_sound::Crossfade::Chunk chunk =
                    walk.next(true, recorded, chunk_frames);
            fed += chunk.feeds();
            fed_to_close =
                    fed_to_close && chunk.feeds() == (chunks < way_chunks);
            walk.wrote(chunks % places);
            if (stood_at < 0 && walk.standing()) {
                stood_at = chunks + 1;
            }
        }
        check(stood_at == way_chunks,
              "the tone stands that long after a write is wanted");
        check(fed == way_chunks && fed_to_close,
              "the effects are fed until their feed is closed and stand "
              "still from then on");

        const save_sound::Crossfade::Chunk back =
                walk.next(false, recorded, chunk_frames);
        check(back.feeds() && back.step == -1
                      && save_sound::feed_gain(back.position(0)) == 0,
              "the effects run again from the first chunk of the way back, "
              "their feed opening from nought");
        check(!walk.standing(), "the tone stands no more once it is left");
        int back_chunks = 1;
        while (walk.next(false, recorded, chunk_frames).step != 0) {
            ++back_chunks;
        }
        check(back_chunks == way_chunks, "the way back takes as long");
        check(walk.next(false, recorded, chunk_frames).first == 0,
              "and ends at rest");
    }

    // 4. Standing waits for the whole ring.
    {
        save_sound::Crossfade walk{places};
        for (int chunk = 0; chunk < end_chunks + 8; ++chunk) {
            walk.next(true, true, chunk_frames);
            walk.wrote(chunk % (places - 1));
        }
        check(!walk.standing(),
              "the tone does not stand while one buffer was not written");
        walk.next(true, true, chunk_frames);
        walk.wrote(places - 1);
        check(walk.standing(), "and stands when that buffer is");
    }

    // 6. Turned round mid-way.
    {
        save_sound::Crossfade walk{places};
        int last       = 0;
        bool whole     = true;
        const auto run = [&](bool wanted, int chunks) {
            for (int chunk = 0; chunk < chunks; ++chunk) {
                const save_sound::Crossfade::Chunk now =
                        walk.next(wanted, true, chunk_frames);
                for (int frame = 0; frame < chunk_frames; ++frame) {
                    whole = whole && std::abs(now.position(frame) - last) <= 1;
                    last  = now.position(frame);
                }
            }
        };
        run(true, 20);
        run(false, 7);
        run(true, 357); // into the cross-fade
        run(false, 3);
        run(true, 60); // into the feed's closing
        run(false, 7);
        run(true, 30); // to the end
        run(false, end_chunks + 1);
        check(whole && last <= 1,
              "a walk turned round goes on from where it is, a frame at a "
              "time");
    }

    // 7. A ring whose places are not known.
    {
        save_sound::Crossfade walk{places};
        for (int chunk = 0; chunk < end_chunks + 8; ++chunk) {
            walk.next(true, true, chunk_frames);
            walk.wrote(std::nullopt);
        }
        check(!walk.standing(),
              "a ring whose places are not known never stands");
    }

    // 8. The tone through a storage write, for every length of it up to
    // three times round the ring and one chunk more.
    {
        bool unbroken          = true;
        bool effects_back      = true;
        constexpr int32_t word = 5000; // what the effects return
        for (int stalled = 1; stalled <= 3 * places + 1; ++stalled) {
            Ring ring;
            save_sound::Crossfade walk{places};
            std::vector<int32_t> heard;
            // The bus runs: three buffers are with the task.
            for (int buffer = 0; buffer < places - 1; ++buffer) {
                ring.play(heard);
            }
            const auto turn = [&](bool wanted) {
                ring.write(walk, wanted, word);
                ring.play(heard);
            };
            while (!walk.standing()) {
                turn(true);
            }
            const std::size_t write_starts = heard.size();
            // The write: the bus alone, then one interrupt for it all.
            for (int chunk = 0; chunk < stalled; ++chunk) {
                ring.play(heard, chunk == stalled - 1);
            }
            for (int chunk = 0; chunk < 5; ++chunk) {
                turn(true);
            }
            const std::size_t write_ends = heard.size();
            for (int chunk = 0; chunk < end_chunks + 2 * places; ++chunk) {
                turn(false);
            }
            // From the tone standing to the write's end, and a ring's
            // length past it, every frame is the wave's next.
            const int phase = static_cast<int>((write_starts / chunk_frames)
                                               % places * chunk_frames);
            for (std::size_t frame = write_starts;
                 frame < write_ends + save_sound::ring_frames; ++frame) {
                unbroken = unbroken
                           && heard[frame]
                                      == save_sound::wave
                                              [(phase + frame - write_starts)
                                               % save_sound::ring_frames];
            }
            effects_back = effects_back && heard.back() == word;
        }
        check(unbroken,
              "the tone goes on unbroken while the bus goes round the ring "
              "alone and when the task writes again");
        check(effects_back, "and the effects are back after it");
    }

    // 9. The USB capture along the path.
    {
        bool silent_under_tone = true;
        bool falls             = true;
        for (int position = 0; position <= save_sound::end_position;
             ++position) {
            silent_under_tone = silent_under_tone
                                && (save_sound::tone_gain(position) == 0
                                    || save_sound::capture_gain(position) == 0);
            falls = falls
                    && (position == 0
                        || save_sound::capture_gain(position)
                                   <= save_sound::capture_gain(position - 1));
        }
        bool passes = true;
        for (const int32_t sample : {0, 1, -1, 12345, INT16_MAX, INT16_MIN}) {
            passes = passes
                     && save_sound::scaled(sample, save_sound::capture_gain(0))
                                == sample;
        }
        check(passes, "at rest the USB capture passes bit for bit");
        check(falls && save_sound::capture_gain(save_sound::tone_begins) == 0
                      && save_sound::tone_begins
                                 == 120 * save_sound::frames_per_ms,
              "the USB capture falls to nought over the 120 ms before the "
              "tone begins");
        int steepest = 0;
        for (int position = 1; position <= save_sound::tone_begins;
             ++position) {
            steepest = std::max(steepest,
                                save_sound::capture_gain(position - 1)
                                        - save_sound::capture_gain(position));
        }
        std::printf("-- the capture's gain falls by %d of %d a frame at its "
                    "steepest\n",
                    steepest, save_sound::unity);
        check(steepest <= 9, "a frame at a time, by 9 of 32768 at most");
        check(silent_under_tone,
              "the USB capture is silent wherever the tone is heard");
    }

    if (errors != 0) {
        std::printf("save sound: FAIL (%d errors)\n", errors);
        return 1;
    }
    std::printf("save sound: ALL PASS\n");
    return 0;
}
