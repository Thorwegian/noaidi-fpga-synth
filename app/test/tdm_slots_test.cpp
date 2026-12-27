// tdm_slots_test.cpp — the TDM bus's slot arithmetic on the host
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// Which words of a frame's lines the return's slots get: send 1 from line
// 0 slots 1 and 3, send 2 from line 1 slots 0 and 2, nothing for off, the
// other slots zero, frame after frame across a chunk.

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>

#include "tdm_slots.hpp"

namespace {

int g_failures = 0;

void check(bool ok, const std::string &what) {
    if (!ok) {
        std::printf("FAIL %s\n", what.c_str());
        ++g_failures;
    }
}

constexpr int frames = 3;
constexpr int slots  = tdm::slots_per_frame;
using Chunk          = std::array<uint32_t, slots * frames>;

// A distinct word for every slot of every frame of each line, so a slot
// taken from the wrong place shows.
uint32_t word_on(int line, int frame, int slot) {
    return 0x10000000u * static_cast<uint32_t>(line + 1)
           + 0x100u * static_cast<uint32_t>(frame)
           + static_cast<uint32_t>(slot);
}

constexpr uint32_t sentinel = 0xDEADBEEF;

} // namespace

int main() {
    Chunk line0 = {};
    Chunk line1 = {};
    for (int frame = 0; frame < frames; ++frame) {
        for (int slot = 0; slot < slots; ++slot) {
            line0[frame * slots + slot] = word_on(0, frame, slot);
            line1[frame * slots + slot] = word_on(1, frame, slot);
        }
    }

    Chunk back = {};
    back.fill(sentinel);

    // Send 1's left and right go to the return's left and right slots; the
    // other slots are zero and no word is taken from line 1.
    tdm::build_return(line0, line1, back, tdm::ReturnSource::send1);
    for (int frame = 0; frame < frames; ++frame) {
        const int at = frame * slots;
        check(back[at + tdm::return_left] == line0[at + tdm::send1_left],
              "send 1: the left word comes from line 0 slot 1");
        check(back[at + tdm::return_right] == line0[at + tdm::send1_right],
              "send 1: the right word comes from line 0 slot 3");
        check(back[at + 1] == 0 && back[at + 3] == 0,
              "send 1: the return's unused slots are zero");
    }

    // Send 2's left and right come from line 1's slots 0 and 2.
    back.fill(sentinel);
    tdm::build_return(line0, line1, back, tdm::ReturnSource::send2);
    for (int frame = 0; frame < frames; ++frame) {
        const int at = frame * slots;
        check(back[at + tdm::return_left] == line1[at + tdm::send2_left],
              "send 2: the left word comes from line 1 slot 0");
        check(back[at + tdm::return_right] == line1[at + tdm::send2_right],
              "send 2: the right word comes from line 1 slot 2");
        check(back[at + 1] == 0 && back[at + 3] == 0,
              "send 2: the return's unused slots are zero");
    }

    // Off: the return is silence, every slot written.
    back.fill(sentinel);
    tdm::build_return(line0, line1, back, tdm::ReturnSource::off);
    bool silent = true;
    for (uint32_t word : back) {
        silent = silent && word == 0;
    }
    check(silent, "off: every return slot is zero");

    // Probe: the fixed words, whatever the lines carry.
    back.fill(sentinel);
    tdm::build_return(line0, line1, back, tdm::ReturnSource::probe);
    for (int frame = 0; frame < frames; ++frame) {
        const int at = frame * slots;
        check(back[at + tdm::return_left] == tdm::probe_left
                      && back[at + tdm::return_right] == tdm::probe_right
                      && back[at + 1] == 0 && back[at + 3] == 0,
              "probe: the fixed words in the return's slots");
    }

    // The delay line: a frame comes back `delay` frames late, zero before
    // the line fills; 0 passes through; the most is its capacity.
    {
        tdm::DelayLine line(4);
        line.set_delay(2);
        const uint32_t in_left[6]    = {10, 11, 12, 13, 14, 15};
        const uint32_t in_right[6]   = {20, 21, 22, 23, 24, 25};
        const uint32_t want_left[6]  = {0, 0, 10, 11, 12, 13};
        const uint32_t want_right[6] = {0, 0, 20, 21, 22, 23};
        bool ok                      = true;
        for (int i = 0; i < 6; ++i) {
            uint32_t out_left  = 0;
            uint32_t out_right = 0;
            line.step(in_left[i], in_right[i], out_left, out_right);
            ok = ok && out_left == want_left[i] && out_right == want_right[i];
        }
        check(ok, "delay line: the frame two back, zeros before it fills");
        line.set_delay(0);
        uint32_t out_left  = 0;
        uint32_t out_right = 0;
        line.step(99, 98, out_left, out_right);
        check(out_left == 99 && out_right == 98,
              "delay line: 0 passes the frame through");
        line.set_delay(99);
        check(line.delay() == line.capacity(),
              "delay line: a delay over its capacity is clamped");
    }

    // delay_return runs the return's pair through the line in place and
    // leaves the other slots alone.
    {
        Chunk delayed = {};
        for (int frame = 0; frame < frames; ++frame) {
            delayed[frame * slots + tdm::return_left]  = 1000 + frame;
            delayed[frame * slots + tdm::return_right] = 2000 + frame;
            delayed[frame * slots + 1]                 = sentinel;
            delayed[frame * slots + 3]                 = sentinel;
        }
        tdm::DelayLine line(8);
        line.set_delay(1);
        tdm::delay_return(delayed, line);
        check(delayed[0 * slots + tdm::return_left] == 0
                      && delayed[1 * slots + tdm::return_left] == 1000
                      && delayed[2 * slots + tdm::return_left] == 1001
                      && delayed[1 * slots + tdm::return_right] == 2000,
              "delay_return: the return's pair one frame late");
        check(delayed[1] == sentinel && delayed[3] == sentinel,
              "delay_return: the other slots untouched");
    }

    // A one-frame chunk is a chunk too.
    std::array<uint32_t, slots> one0 = {};
    std::array<uint32_t, slots> one1 = {};
    for (int slot = 0; slot < slots; ++slot) {
        one0[slot] = word_on(0, 0, slot);
        one1[slot] = word_on(1, 0, slot);
    }
    std::array<uint32_t, slots> one = {};
    tdm::build_return(one0, one1, one, tdm::ReturnSource::send1);
    check(one[tdm::return_left] == one0[tdm::send1_left]
                  && one[tdm::return_right] == one0[tdm::send1_right],
          "a one-frame chunk builds the same way");

    // The chunks a late interrupt never handed over: 16 frames at 48 kHz,
    // a chunk every 333.3 us. `interrupts_until` runs the bus's interrupts
    // on time up to a moment; `held` keeps them off for a while, after
    // which one interrupt comes for all the chunks that finished.
    {
        struct Bus {
            tdm::MissedChunks missed{48000, 16};
            int64_t chunk     = 0; // the next chunk to finish
            int64_t drift_ppm = 0; // the bus's clock against the timer's
            int64_t finish_us(int64_t n) const {
                return n * 1'000'000 * 16 / 48000 * (1'000'000 + drift_ppm)
                       / 1'000'000;
            }
            void interrupts_until(int64_t until_us, int64_t latency_us = 3) {
                while (finish_us(chunk) <= until_us) {
                    missed.interrupt(finish_us(chunk) + latency_us);
                    ++chunk;
                }
            }
            // Interrupts off from `from_us` for `for_us`.
            void held(int64_t from_us, int64_t for_us) {
                interrupts_until(from_us);
                const int64_t back_us = from_us + for_us;
                int64_t last          = -1;
                while (finish_us(chunk) <= back_us) {
                    last = chunk++;
                }
                if (last >= 0) {
                    missed.interrupt(back_us);
                }
            }
        };

        Bus quiet;
        quiet.interrupts_until(30'000'000);
        check(quiet.missed.missed() == 0,
              "missed chunks: none in 30 s on time");

        for (const int64_t ppm : {-200, 200}) {
            Bus drifting;
            drifting.drift_ppm = ppm;
            drifting.interrupts_until(30'000'000);
            check(drifting.missed.missed() == 0,
                  "missed chunks: none in 30 s on a clock that drifts");
        }

        Bus once;
        once.held(1'000'010, 1'500);
        once.interrupts_until(2'000'000);
        check(once.missed.missed() == 3,
              "missed chunks: 1.5 ms off loses three, the fourth is handed "
              "over");

        Bus brief;
        brief.held(1'000'010, 300);
        brief.interrupts_until(2'000'000);
        check(brief.missed.missed() == 0,
              "missed chunks: an interrupt that is only late loses none");

        Bus poked;
        for (int64_t second = 1; second <= 24; ++second) {
            poked.held(second * 1'000'000 + 137 * second, 1'700);
        }
        poked.interrupts_until(26'000'000);
        check(poked.missed.missed() >= 4 * 24 - 1
                      && poked.missed.missed() <= 4 * 24 + 24,
              "missed chunks: 24 holds of 1.7 ms lose four or five each");

        Bus twice;
        twice.held(1'000'010, 700);
        twice.held(1'000'730, 700);
        twice.interrupts_until(2'000'000);
        check(twice.missed.missed() == 2,
              "missed chunks: two holds back to back, one chunk each");
    }

    // The order of a ring of four buffers, read off its interrupts. The
    // buffers' addresses say nothing of their order.
    {
        const std::array<int, 4> storage{};
        const void *const first  = &storage[2];
        const void *const second = &storage[0];
        const void *const third  = &storage[3];
        const void *const fourth = &storage[1];

        tdm::RingOrder<4> order;
        check(!order.sent(first, false) && !order.sent(second, true)
                      && !order.sent(third, true),
              "ring order: not known before four buffers in a row");
        check(order.sent(fourth, true) == 3u && order.sent(first, true) == 0u
                      && order.sent(second, true) == 1u
                      && order.sent(third, true) == 2u,
              "ring order: a buffer's place is its number in the row");
        check(order.sent(second, false) == 1u && order.sent(third, true) == 2u
                      && order.sent(first, false) == 0u,
              "ring order: a place stays a buffer's own after interrupts "
              "were missed");

        tdm::RingOrder<4> broken;
        broken.sent(first, false);
        broken.sent(second, true);
        broken.sent(fourth, false);
        check(!broken.sent(first, true) && !broken.sent(second, true)
                      && broken.sent(third, true) == 3u
                      && broken.sent(fourth, true) == 0u,
              "ring order: a row that is broken starts again");

        // An interrupt that only seemed on time: the third buffer is read
        // as following the first.
        tdm::RingOrder<4> wrong;
        wrong.sent(first, false);
        wrong.sent(third, true);
        wrong.sent(fourth, true);
        check(wrong.sent(first, true) == 3u && wrong.sent(second, true) != 0u,
              "ring order: an order read wrong is dropped when two "
              "interrupts a chunk apart contradict it");
        wrong.sent(third, true);
        wrong.sent(fourth, true);
        check(wrong.sent(first, true) == 3u && wrong.sent(second, true) == 0u
                      && wrong.sent(third, true) == 1u,
              "ring order: and is read anew");
    }

    if (g_failures == 0) {
        std::printf("tdm slots: ALL PASS\n");
        return 0;
    }
    std::printf("tdm slots: FAIL (%d failures)\n", g_failures);
    return 1;
}
