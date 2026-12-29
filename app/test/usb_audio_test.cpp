// usb_audio_test.cpp — the USB sound card's arithmetic on the host
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// A sample's way from the bus's output word and into the return's word, the
// sum of the return's two sources, the slide that makes a frame up or
// loses one, and the playback's pacing: where it starts, that it holds the
// frames between the two clocks at its mark when the computer's clock is
// the faster and when it is the slower, and what it does when a packet
// stays away or the bus stands still.

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>

#include "usb_audio_core.hpp"

namespace {

using usb_audio::PlaybackPacer;
using usb_audio::Sample;
using usb_audio::Slide;
using Correction = PlaybackPacer::Correction;

int g_failures = 0;

void check(bool ok, const std::string &what) {
    if (!ok) {
        std::printf("FAIL %s\n", what.c_str());
        ++g_failures;
    }
}

// The firmware's figures (usb_audio.cpp, tdm_link.cpp).
constexpr std::size_t chunk_frames  = 16;
constexpr std::size_t packet_frames = 48;
constexpr std::size_t limit_frames  = 686;
using usb_audio::hold_frames;

using Chunk = std::array<Sample, chunk_frames * usb_audio::channel_count>;

// A source whose left channel climbs 64 a frame and whose right falls 32:
// frame n is (64 n, -32 n), so what was read where shows in every sample.
constexpr int32_t left_slope  = 64;
constexpr int32_t right_slope = -32;

// The left channel of `chunks` chunks played through a slide that starts
// with the first of them, and the frames the slide took from the source.
struct Slid {
    std::vector<int32_t> left;
    std::size_t taken  = 0;
    bool right_follows = true; // the right channel is the left's, scaled
};

Slid slid(bool lose, std::size_t chunks) {
    Slide slide;
    Slid result;
    const auto frame_at = [](std::size_t n) {
        return usb_audio::Frame{
                static_cast<Sample>(left_slope * static_cast<int32_t>(n)),
                static_cast<Sample>(right_slope * static_cast<int32_t>(n))};
    };
    // A chunk at rest first: the slide has a frame behind it.
    Chunk chunk{};
    for (std::size_t i = 0; i < chunk_frames; ++i) {
        const usb_audio::Frame frame = frame_at(result.taken++);
        chunk[2 * i]                 = frame[0];
        chunk[2 * i + 1]             = frame[1];
    }
    slide.render(chunk);
    if (lose) {
        slide.lose(frame_at(result.taken++));
    } else {
        slide.make_up();
    }
    for (std::size_t c = 0; c < chunks; ++c) {
        const std::size_t wanted = slide.wanted(chunk_frames);
        for (std::size_t i = 0; i < wanted; ++i) {
            const usb_audio::Frame frame = frame_at(result.taken++);
            chunk[2 * i]                 = frame[0];
            chunk[2 * i + 1]             = frame[1];
        }
        slide.render(chunk);
        for (std::size_t i = 0; i < chunk_frames; ++i) {
            result.left.push_back(chunk[2 * i]);
            // Half the left's value, the other way, to the nearest.
            const int32_t twice = 2 * chunk[2 * i + 1] + chunk[2 * i];
            result.right_follows =
                    result.right_follows && twice >= -2 && twice <= 2;
        }
    }
    result.taken -= chunk_frames; // the chunk at rest
    return result;
}

struct Run {
    uint32_t underruns = 0;
    uint32_t drops     = 0;
    uint32_t lost      = 0;
    uint32_t made_up   = 0;
    std::size_t least  = std::numeric_limits<std::size_t>::max();
    std::size_t most   = 0;
};

// What happens to the bus and the computer in a run, by the second.
struct Events {
    int skipped_packet_at = -1; // the computer lets a frame pass with none
    int stalled_at        = -1; // the bus misses three chunks, as in a save
    // For ten seconds from this one, the first packet of each second lands
    // as much later in its frame than the others as the bus allows.
    int late_packets_from = -1;
};

// A frame of the bus less what a packet takes of it on the wire (USB 2.0,
// 5.11.3), in the run's thirds of a microsecond.
constexpr double late_time = 3.0 * 840;

// The bus takes chunks for `seconds` of its own time while a computer
// whose clock is `host_ppm` parts in a million fast sends a packet of 48
// frames in each of its milliseconds. `least` and `most` are the frames
// waiting when a chunk was taken, from the fifth second on. Time is in
// thirds of a microsecond: a chunk lasts a thousand.
Run run(int64_t host_ppm, int seconds, std::size_t hold = hold_frames,
        Events events = {}) {
    constexpr int64_t chunk_time = 1000;
    constexpr int64_t chunks_a_second =
            usb_audio::sample_rate_hz / chunk_frames;
    const double packet_time =
            3000.0 * 1e6 / (1e6 + static_cast<double>(host_ppm));
    PlaybackPacer pacer{hold, limit_frames};
    Slide slide;
    Run result;
    Chunk chunk{};
    std::size_t waiting = 0;
    double next_packet  = 0;
    double last_packet  = 0;
    double late_packet  = -1; // when the one that is late lands
    int late_second     = events.late_packets_from;
    for (int64_t n = 0; n < seconds * chunks_a_second; ++n) {
        const int64_t now = n * chunk_time;
        while (next_packet <= static_cast<double>(now)) {
            const bool skipped =
                    events.skipped_packet_at >= 0
                    && next_packet >= events.skipped_packet_at * 3e6
                    && next_packet
                               < events.skipped_packet_at * 3e6 + packet_time;
            const bool late = events.late_packets_from >= 0
                              && late_second < events.late_packets_from + 10
                              && next_packet >= late_second * 3e6;
            if (late) {
                late_packet = next_packet + late_time;
                ++late_second;
            } else if (!skipped) {
                waiting += packet_frames;
                last_packet = next_packet;
            }
            next_packet += packet_time;
        }
        if (late_packet >= 0 && late_packet <= static_cast<double>(now)) {
            waiting += packet_frames;
            last_packet = late_packet;
            late_packet = -1;
        }
        if (events.stalled_at >= 0 && n >= events.stalled_at * chunks_a_second
            && n < events.stalled_at * chunks_a_second + 3) {
            continue;
        }
        const uint32_t since_us = static_cast<uint32_t>(
                (static_cast<double>(now) - last_packet) / 3.0);
        const PlaybackPacer::Take take =
                pacer.step(waiting, since_us, chunk_frames, slide.under_way());
        if (!take.play) {
            slide.stop();
            continue;
        }
        if (n >= 5 * chunks_a_second) {
            result.least = std::min(result.least, waiting);
            result.most  = std::max(result.most, waiting);
        }
        waiting -= take.discard_frames;
        if (take.slide == Correction::make_up) {
            slide.make_up();
        } else if (take.slide == Correction::lose) {
            slide.lose({});
            waiting -= 1;
        }
        waiting -= slide.wanted(chunk_frames);
        slide.render(chunk);
    }
    result.underruns = pacer.underruns();
    result.drops     = pacer.drops();
    result.lost      = pacer.lost();
    result.made_up   = pacer.made_up();
    return result;
}

std::string told(const Run &r) {
    return " (lost " + std::to_string(r.lost) + ", made up "
           + std::to_string(r.made_up) + ", waiting " + std::to_string(r.least)
           + " to " + std::to_string(r.most) + ", underruns "
           + std::to_string(r.underruns) + ", drops " + std::to_string(r.drops)
           + ")";
}

} // namespace

int main() {
    // Capture: the top 16 bits of the output's word, sign and all.
    check(usb_audio::sample_of_output(0x7FFFFF00u) == 32767,
          "capture: the largest output word is the largest sample");
    check(usb_audio::sample_of_output(0x80000000u) == -32768,
          "capture: the most negative output word is the most negative "
          "sample");
    check(usb_audio::sample_of_output(0x00010000u) == 1
                  && usb_audio::sample_of_output(0x0000FF00u) == 0
                  && usb_audio::sample_of_output(0xFFFF0000u) == -1,
          "capture: the word's low 16 bits are cut, not rounded");

    // Playback: a quarter of the sample, to the nearest, so a full-scale
    // sample is the output's full scale in the return (0.5, 2^13).
    check(usb_audio::return_of_sample(32767) == 8192
                  && usb_audio::return_of_sample(-32768) == -8192,
          "playback: a full-scale sample is 0.5 in the return");
    check(usb_audio::return_of_sample(0) == 0
                  && usb_audio::return_of_sample(4) == 1
                  && usb_audio::return_of_sample(-4) == -1
                  && usb_audio::return_of_sample(2) == 1
                  && usb_audio::return_of_sample(1) == 0
                  && usb_audio::return_of_sample(-3) == -1,
          "playback: a sample is rounded to the nearest return step");

    // The return's two sources sum, and the sum stays in its word.
    constexpr int32_t top    = std::numeric_limits<int32_t>::max();
    constexpr int32_t bottom = std::numeric_limits<int32_t>::min();
    check(usb_audio::mixed(1000, -250) == 750, "mixed: the two are summed");
    check(usb_audio::mixed(top, 8192) == top
                  && usb_audio::mixed(bottom, -8192) == bottom,
          "mixed: a sum past the word's end stops at the end");

    // A slide at rest passes a chunk as it is.
    {
        Slide slide;
        Chunk chunk{};
        for (std::size_t i = 0; i < chunk.size(); ++i) {
            chunk[i] = static_cast<Sample>(1000 + 37 * static_cast<int>(i));
        }
        const Chunk before = chunk;
        slide.render(chunk);
        check(chunk == before && !slide.under_way()
                      && slide.wanted(chunk_frames) == chunk_frames,
              "slide: at rest a chunk passes as it was read");
    }

    // Making a frame up: 256 frames of sound from 255 read, no step larger
    // than a frame's own, and from then on every frame is the one before.
    {
        const Slid made = slid(false, 20);
        bool smooth     = true;
        for (std::size_t i = 1; i < made.left.size(); ++i) {
            const int32_t step = made.left[i] - made.left[i - 1];
            smooth = smooth && step >= left_slope - 1 && step <= left_slope;
        }
        check(made.taken == 20 * chunk_frames - 1,
              "slide: a frame made up takes one frame fewer from the FIFO ("
                      + std::to_string(made.taken) + ")");
        check(smooth, "slide: making a frame up leaves no step in the sound");
        check(made.left[usb_audio::slide_frames]
                              == left_slope
                                         * static_cast<int32_t>(
                                                 chunk_frames
                                                 + usb_audio::slide_frames - 1)
                      && made.left.back()
                                 == left_slope
                                            * static_cast<int32_t>(
                                                    chunk_frames
                                                    + made.left.size() - 2),
              "slide: after a frame made up the sound is one frame behind");
        check(made.right_follows, "slide: both channels slide alike");
    }

    // Losing a frame: 256 frames of sound from 257 read.
    {
        const Slid lost = slid(true, 20);
        bool smooth     = true;
        for (std::size_t i = 1; i < lost.left.size(); ++i) {
            const int32_t step = lost.left[i] - lost.left[i - 1];
            smooth = smooth && step >= left_slope && step <= left_slope + 1;
        }
        check(lost.taken == 20 * chunk_frames + 1,
              "slide: a frame lost takes one frame more from the FIFO ("
                      + std::to_string(lost.taken) + ")");
        check(smooth, "slide: losing a frame leaves no step in the sound");
        check(lost.left.back()
                      == left_slope
                                 * static_cast<int32_t>(chunk_frames
                                                        + lost.left.size()),
              "slide: after a frame lost the sound is one frame ahead");
        check(lost.right_follows, "slide: both channels slide alike");
    }

    // The capture trim: at rest input passes through; a trim of one step
    // adds or drops frames smoothly, with both channels alike.
    {
        usb_audio::CaptureSlide slide;
        Chunk input{};
        Chunk output{};
        for (std::size_t i = 0; i < chunk_frames; ++i) {
            input[2 * i]     = static_cast<Sample>(left_slope * i);
            input[2 * i + 1] = static_cast<Sample>(right_slope * i);
        }
        const std::size_t passed = slide.process(input, output);
        check(passed == chunk_frames && output == input,
              "capture slide: at rest a chunk passes through unchanged");
        for (const int direction : {-1, 1}) {
            usb_audio::CaptureSlide run;
            std::array<Sample, (chunk_frames + 1) * usb_audio::channel_count>
                    in{};
            std::array<Sample, (chunk_frames + 1) * usb_audio::channel_count>
                    out{};
            const std::span<const Sample> input_span(
                    in.data(), chunk_frames * usb_audio::channel_count);
            const std::span<Sample> output_span(out.data(), out.size());
            constexpr int32_t test_left  = left_slope / 8;
            constexpr int32_t test_right = right_slope / 8;
            const auto load              = [&](int32_t first) {
                for (std::size_t i = 0; i < chunk_frames; ++i) {
                    in[2 * i] = static_cast<Sample>(
                            test_left * (first + static_cast<int32_t>(i)));
                    in[2 * i + 1] = static_cast<Sample>(
                            test_right * (first + static_cast<int32_t>(i)));
                }
            };
            // The largest trim, 1000 ppm, crosses frames in a short run.
            run.trim(direction * usb_audio::CaptureSlide::one_position / 256);
            std::vector<int32_t> left;
            bool right_follows      = true;
            int32_t first           = 0;
            std::size_t input_count = 0;
            for (int c = 0; c < 200; ++c) {
                load(first);
                first += static_cast<int32_t>(chunk_frames);
                input_count += chunk_frames;
                const std::size_t got = run.process(input_span, output_span);
                for (std::size_t i = 0; i < got; ++i) {
                    left.push_back(out[2 * i]);
                    const int32_t twice = 2 * out[2 * i + 1] + out[2 * i];
                    right_follows = right_follows && twice >= -2 && twice <= 2;
                }
            }
            bool smooth = true;
            for (std::size_t i = 1; i < left.size(); ++i) {
                const int32_t step = left[i] - left[i - 1];
                smooth             = smooth && step >= test_left - 1
                         && step <= test_left + 1;
            }
            const int64_t difference = static_cast<int64_t>(left.size())
                                       - static_cast<int64_t>(input_count);
            check(smooth && right_follows
                          && (direction < 0 ? difference > 2 : difference < -2),
                  "capture trim: a trim adds or drops frames smoothly ("
                          + std::to_string(difference) + ")");
        }
    }

    // The fill: what waits, and what the computer has made since its last
    // packet, which is a packet's worth after a millisecond and no more. It
    // is right to a 256th of a frame.
    {
        const auto near = [](int32_t fill, int32_t frames) {
            return fill <= frames * 256 && fill >= frames * 256 - 1;
        };
        check(near(usb_audio::fill(100, 0), 100)
                      && near(usb_audio::fill(100, 500), 124)
                      && near(usb_audio::fill(100, 1000), 148)
                      && near(usb_audio::fill(100, 5000), 148),
              "fill: the frames waiting and the part of the next packet made");
    }

    // The pacer waits for its mark, and starts on it.
    {
        PlaybackPacer pacer{hold_frames, limit_frames};
        check(!pacer.step(0, 0, chunk_frames, false).play
                      && !pacer.step(hold_frames - 1, 0, chunk_frames, false)
                                  .play
                      && !pacer.playing(),
              "pacer: silent until the frames to hold wait");
        // 40 frames over wait and 24 more are made: 64 less a 256th.
        const PlaybackPacer::Take first =
                pacer.step(hold_frames + 40, 500, chunk_frames, false);
        check(first.play && pacer.playing() && first.discard_frames == 63
                      && first.slide == Correction::none,
              "pacer: starts on the mark, with what is over thrown away");
    }

    // Under a chunk and a frame it runs out, counts it and starts over;
    // above the limit it throws a chunk away and counts that.
    {
        PlaybackPacer pacer{hold_frames, limit_frames};
        pacer.step(hold_frames, 0, chunk_frames, false);
        check(pacer.step(chunk_frames + 1, 0, chunk_frames, false).play,
              "pacer: goes on taking down to a chunk and a frame");
        check(!pacer.step(chunk_frames, 0, chunk_frames, false).play
                      && pacer.underruns() == 1 && !pacer.playing(),
              "pacer: under a chunk and a frame is an underrun, counted, and "
              "it starts over");
        check(!pacer.step(hold_frames - 1, 0, chunk_frames, false).play,
              "pacer: after an underrun it waits for its mark again");
        pacer.step(hold_frames, 0, chunk_frames, false);
        const PlaybackPacer::Take over =
                pacer.step(limit_frames + 1, 0, chunk_frames, false);
        check(over.play && over.discard_frames == chunk_frames
                      && pacer.drops() == 1,
              "pacer: drops a chunk's worth above the limit, and counts it");
    }

    // A stream the computer closes runs dry without that being an underrun.
    {
        PlaybackPacer pacer{hold_frames, limit_frames};
        pacer.step(hold_frames, 0, chunk_frames, false);
        pacer.stop();
        check(!pacer.step(0, 0, chunk_frames, false).play
                      && pacer.underruns() == 0,
              "pacer: a closed stream's end is no underrun");
    }

    // Clocks that agree: nothing to mend.
    {
        const Run even = run(0, 120);
        check(even.underruns == 0 && even.drops == 0
                      && even.lost + even.made_up <= 2,
              "equal clocks: no underrun, no drop, no slide to speak of"
                      + told(even));
        check(even.least >= hold_frames - packet_frames - 8
                      && even.most <= hold_frames + 8,
              "equal clocks: the waiting frames stay at the mark" + told(even));
    }

    // A computer 100 parts in a million fast makes 4.8 frames a second too
    // many, 960 in 200 seconds: each is lost by a slide, and the frames
    // that wait stay at the mark.
    {
        const Run fast = run(100, 200);
        check(fast.underruns == 0 && fast.drops == 0,
              "fast computer: no underrun and no drop" + told(fast));
        check(fast.lost - fast.made_up >= 955 && fast.lost - fast.made_up <= 965
                      && fast.made_up <= 5,
              "fast computer: the frames over are lost one by one"
                      + told(fast));
        check(fast.least >= hold_frames - packet_frames - 8
                      && fast.most <= hold_frames + 8,
              "fast computer: the waiting frames stay at the mark"
                      + told(fast));
    }

    // A slow one makes 4.8 a second too few: each is made up.
    {
        const Run slow = run(-100, 200);
        check(slow.underruns == 0 && slow.drops == 0,
              "slow computer: no underrun and no drop" + told(slow));
        check(slow.made_up - slow.lost >= 955 && slow.made_up - slow.lost <= 965
                      && slow.lost <= 5,
              "slow computer: the frames short are made up one by one"
                      + told(slow));
        check(slow.least >= hold_frames - packet_frames - 8
                      && slow.most <= hold_frames + 8,
              "slow computer: the waiting frames stay at the mark"
                      + told(slow));
    }

    // The most a computer's clock may be off, 500 parts in a million each
    // way (USB 2.0, 7.1.12): 24 frames a second.
    {
        const Run fast = run(500, 60);
        const Run slow = run(-500, 60);
        check(fast.underruns == 0 && fast.drops == 0 && slow.underruns == 0
                      && slow.drops == 0,
              "500 ppm: no underrun and no drop either way" + told(fast)
                      + told(slow));
        check(fast.least >= hold_frames - packet_frames - 8
                      && fast.most <= hold_frames + 8
                      && slow.least >= hold_frames - packet_frames - 8
                      && slow.most <= hold_frames + 8,
              "500 ppm: the waiting frames stay at the mark either way"
                      + told(fast) + told(slow));
    }

    // A packet that stays away takes 48 frames out, which is all that is
    // held over a packet and a chunk: by where in the bus's chunk it was
    // due, its frames are made up or the playback runs out once and starts
    // over. A bus that misses three chunks leaves 48 in, and slides bring
    // the frames back to the mark with no underrun and no drop.
    {
        const Run skipped = run(0, 30, hold_frames, {.skipped_packet_at = 10});
        check(skipped.underruns <= 1 && skipped.drops == 0
                      && skipped.made_up - skipped.lost <= 50,
              "a skipped packet: its frames are made up, or the playback "
              "runs out once"
                      + told(skipped));
        const Run stalled = run(0, 30, hold_frames, {.stalled_at = 10});
        check(stalled.underruns == 0 && stalled.drops == 0
                      && stalled.lost - stalled.made_up >= 46
                      && stalled.lost - stalled.made_up <= 50,
              "a stalled bus: the frames left over are lost" + told(stalled));
    }

    // The output latency: the frames held and the return's ring at 48 kHz,
    // and 31 samples at 96 kHz, which the streaming interface states in
    // whole frames of the bus.
    check(usb_audio::output_latency_us == 3323
                  && usb_audio::output_delay_frames == 3,
          "output latency: 144 frames and the change of rate, 3 frames of "
          "the bus");

    // Packets by size: 48 frames of four bytes is nominal.
    check(usb_audio::packet_size(0) == usb_audio::PacketSize::empty
                  && usb_audio::packet_size(188) == usb_audio::PacketSize::fewer
                  && usb_audio::packet_size(192)
                             == usb_audio::PacketSize::nominal
                  && usb_audio::packet_size(196) == usb_audio::PacketSize::more
                  && usb_audio::packet_size(64) == usb_audio::PacketSize::other
                  && usb_audio::packet_size(184)
                             == usb_audio::PacketSize::other,
          "packets: one is empty, of 47, 48 or 49 frames, or another size");
    // A packet a frame after the one before is on time wherever in their
    // frames the two came; one two frames after it is late.
    check(!usb_audio::packet_late(1000) && !usb_audio::packet_late(1500)
                  && usb_audio::packet_late(1501)
                  && usb_audio::packet_late(2000),
          "playback: a packet more than a frame and a half after the one "
          "before is late");
    check(usb_audio::frames_written_over(64, 64) == 0
                  && usb_audio::frames_written_over(784, 64) == 0
                  && usb_audio::frames_written_over(0, 64) == 16
                  && usb_audio::frames_written_over(60, 64) == 1,
          "capture: a chunk into a FIFO with too little room pushes out the "
          "frames it has no room for");

    if (g_failures == 0) {
        std::printf("usb audio: ALL PASS\n");
        return 0;
    }
    std::printf("usb audio: FAIL (%d failures)\n", g_failures);
    return 1;
}
