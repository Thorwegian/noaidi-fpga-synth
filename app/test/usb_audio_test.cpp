// usb_audio_test.cpp — the USB sound card's arithmetic on the host
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// A sample's way from the bus's output word and into the return's word, the
// sum of the return's two sources, and the playback's pacing: when it
// starts, what it does when the computer's clock is the faster and when it
// is the slower, and that it holds the waiting frames inside its window.

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>

#include "usb_audio_core.hpp"

namespace {

using usb_audio::PlaybackPacer;
using Step = PlaybackPacer::Step;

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
constexpr std::size_t start_frames  = 288;
constexpr std::size_t limit_frames  = 576;

struct Run {
    uint32_t underruns = 0;
    uint32_t drops     = 0;
    std::size_t least  = std::numeric_limits<std::size_t>::max();
    std::size_t most   = 0;
    uint64_t played    = 0;
};

// The bus takes chunks for `seconds` of its own time while a computer
// whose clock is `host_ppm` parts in a million fast sends packets of 48
// frames. `least` and `most` are the frames waiting when a chunk was taken.
Run run(int64_t host_ppm, int seconds) {
    PlaybackPacer pacer{start_frames, limit_frames};
    Run result;
    std::size_t waiting = 0;
    int64_t sent_millionths =
            0; // frames the computer has made, not yet a packet
    const int64_t chunks = static_cast<int64_t>(seconds)
                           * (usb_audio::sample_rate_hz / chunk_frames);
    for (int64_t chunk = 0; chunk < chunks; ++chunk) {
        sent_millionths +=
                static_cast<int64_t>(chunk_frames) * (1'000'000 + host_ppm);
        while (sent_millionths
               >= static_cast<int64_t>(packet_frames) * 1'000'000) {
            sent_millionths -= static_cast<int64_t>(packet_frames) * 1'000'000;
            waiting += packet_frames;
        }
        const Step step = pacer.step(waiting, chunk_frames);
        if (step == Step::silence) {
            continue;
        }
        if (waiting < result.least) {
            result.least = waiting;
        }
        if (waiting > result.most) {
            result.most = waiting;
        }
        if (step == Step::drop_and_play) {
            waiting -= chunk_frames;
        }
        waiting -= chunk_frames;
        result.played += chunk_frames;
    }
    result.underruns = pacer.underruns();
    result.drops     = pacer.drops();
    return result;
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

    // The pacer waits for its start, and takes from then on.
    {
        PlaybackPacer pacer{start_frames, limit_frames};
        check(pacer.step(0, chunk_frames) == Step::silence
                      && pacer.step(start_frames - 1, chunk_frames)
                                 == Step::silence
                      && !pacer.playing(),
              "pacer: silent until the start's worth waits");
        check(pacer.step(start_frames, chunk_frames) == Step::play
                      && pacer.playing(),
              "pacer: takes once the start's worth waits");
        check(pacer.step(chunk_frames, chunk_frames) == Step::play,
              "pacer: goes on taking down to one chunk");
        check(pacer.step(limit_frames, chunk_frames) == Step::play
                      && pacer.step(limit_frames + 1, chunk_frames)
                                 == Step::drop_and_play
                      && pacer.drops() == 1,
              "pacer: drops a chunk's worth above the limit, and counts it");
        check(pacer.step(chunk_frames - 1, chunk_frames) == Step::silence
                      && pacer.underruns() == 1 && !pacer.playing(),
              "pacer: under a chunk is an underrun, counted, and it starts "
              "over");
        check(pacer.step(start_frames - 1, chunk_frames) == Step::silence,
              "pacer: after an underrun it waits for the start's worth again");
    }

    // A stream the computer closes runs dry without that being an underrun.
    {
        PlaybackPacer pacer{start_frames, limit_frames};
        pacer.step(start_frames, chunk_frames);
        pacer.stop();
        check(pacer.step(0, chunk_frames) == Step::silence
                      && pacer.underruns() == 0,
              "pacer: a closed stream's end is no underrun");
    }

    // Clocks that agree: nothing is dropped and nothing runs dry.
    {
        const Run even = run(0, 120);
        check(even.underruns == 0 && even.drops == 0,
              "equal clocks: no underrun and no drop in two minutes");
        check(even.least >= chunk_frames && even.most <= limit_frames,
              "equal clocks: the waiting frames stay inside the window");
    }

    // A computer 100 parts in a million fast makes 4.8 frames a second too
    // many: 960 in 200 seconds, of which the window takes up what lies
    // between its start and its limit and the drops the rest.
    {
        const Run fast = run(100, 200);
        check(fast.underruns == 0, "fast computer: never an underrun");
        check(fast.drops >= 36 && fast.drops <= 48,
              "fast computer: the surplus beyond the window is dropped ("
                      + std::to_string(fast.drops) + " drops)");
        check(fast.most <= limit_frames + packet_frames,
              "fast computer: never more than the limit and a packet wait");
    }

    // A computer 100 parts in a million slow makes 4.8 frames a second too
    // few: the start's worth lasts about a minute, then the bus is silent
    // until the start's worth waits again.
    {
        const Run slow = run(-100, 200);
        check(slow.drops == 0, "slow computer: never a drop");
        check(slow.underruns >= 2 && slow.underruns <= 4,
              "slow computer: an underrun about once a minute ("
                      + std::to_string(slow.underruns) + " underruns)");
    }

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
