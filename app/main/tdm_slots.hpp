// tdm_slots.hpp — the TDM bus's slots, as pure arithmetic
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// What the bus carries (docs/design.md, "Audio outputs"): the FPGA makes a
// frame a sample of four 32-bit slots on each line out. Line 0 carries the
// output and send 1, line 1 send 2 in slots 0 and 2 and the clean capture
// pair in slots 1 and 3; the line in carries the effects return in slots 0
// and 2 and the sound card's playback pair in slots 1 and 3. tdm_link.cpp
// hands the I2S driver's buffers to these functions and
// app/test/tdm_slots_test.cpp runs them on the host. The count of the chunks a late interrupt never
// handed over is here too, as it is arithmetic on times alone, and so is
// the order of a DMA ring's buffers, which is arithmetic on their addresses.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace tdm {

// Slots in a frame. A chunk is a whole number of frames, the slots of a
// frame one after another.
constexpr int slots_per_frame = 4;

// Slot of each stream on the line that carries it.
constexpr int output_left   = 0; // line 0
constexpr int send1_left    = 1; // line 0
constexpr int output_right  = 2; // line 0
constexpr int send1_right   = 3; // line 0
constexpr int send2_left    = 0; // line 1
constexpr int send2_right   = 2; // line 1
constexpr int capture_left  = 1; // line 1: the clean output, no playback
constexpr int capture_right = 3; // line 1
constexpr int return_left   = 0; // the return
constexpr int return_right  = 2; // the return
constexpr int playback_left =
        1; // the return: the sound card's playback, output format
constexpr int playback_right = 3; // the return

// What goes back on the return line. A send's words are its sum in the
// output's format (Q18.14 in 32 bits), and the return's format is the
// same, so a send echoes into the return bit for bit. `probe` is two fixed
// words for reading the path's alignment: 1.0 left and 0.5 right.
enum class ReturnSource : uint8_t { effects, send1, send2, off, probe };

// The probe's words, Q18.14: 1.0 and 0.5.
constexpr uint32_t probe_left  = 1u << 14;
constexpr uint32_t probe_right = 1u << 13;

// The return chunk for a chunk of line 0 and line 1: the named send's left
// and right words in the return's slots, every other slot zero. `effects`
// leaves the return's slots zero for effects.cpp to fill.
template <std::size_t N>
void build_return(const std::array<uint32_t, N> &line0,
                  const std::array<uint32_t, N> &line1,
                  std::array<uint32_t, N> &back, ReturnSource source) {
    static_assert(N % slots_per_frame == 0,
                  "a chunk is a whole number of frames");
    for (std::size_t frame = 0; frame < N; frame += slots_per_frame) {
        uint32_t left  = 0;
        uint32_t right = 0;
        if (source == ReturnSource::send1) {
            left  = line0[frame + send1_left];
            right = line0[frame + send1_right];
        } else if (source == ReturnSource::send2) {
            left  = line1[frame + send2_left];
            right = line1[frame + send2_right];
        } else if (source == ReturnSource::probe) {
            left  = probe_left;
            right = probe_right;
        }
        back[frame + return_left]  = left;
        back[frame + 1]            = 0;
        back[frame + return_right] = right;
        back[frame + 3]            = 0;
    }
}

// A delay line of stereo frames: each step takes a frame's left and right
// words and gives back the frame from `delay` frames ago; until the line
// has filled its output is zero. The delay is 0 to `capacity` frames (0
// passes the frame straight through, `capacity` is the longest).
class DelayLine {
public:
    explicit DelayLine(std::size_t capacity)
        : left_(capacity, 0), right_(capacity, 0), capacity_(capacity) {}

    void set_delay(std::size_t frames) {
        delay_ = frames > capacity_ ? capacity_ : frames;
    }
    std::size_t delay() const {
        return delay_;
    }
    std::size_t capacity() const {
        return capacity_;
    }

    void step(uint32_t in_left, uint32_t in_right, uint32_t &out_left,
              uint32_t &out_right) {
        if (delay_ == 0) {
            out_left  = in_left;
            out_right = in_right;
        } else {
            const std::size_t read = (write_ + capacity_ - delay_) % capacity_;
            out_left               = left_[read];
            out_right              = right_[read];
        }
        left_[write_]  = in_left;
        right_[write_] = in_right;
        write_         = (write_ + 1) % capacity_;
    }

private:
    std::vector<uint32_t> left_;
    std::vector<uint32_t> right_;
    std::size_t capacity_;
    std::size_t delay_ = 0;
    std::size_t write_ = 0;
};

// A chunk's return pair through a delay line, in place.
template <std::size_t N>
void delay_return(std::array<uint32_t, N> &back, DelayLine &line) {
    static_assert(N % slots_per_frame == 0,
                  "a chunk is a whole number of frames");
    for (std::size_t frame = 0; frame < N; frame += slots_per_frame) {
        uint32_t left  = 0;
        uint32_t right = 0;
        line.step(back[frame + return_left], back[frame + return_right], left,
                  right);
        back[frame + return_left]  = left;
        back[frame + return_right] = right;
    }
}

// The chunks that an interrupt due once a chunk never came for.
//
// The I2S driver's interrupt hands over one descriptor, the last that
// finished (ESP-IDF, i2s_common.c, i2s_dma_rx_callback). While a core's
// interrupts are off the DMA goes on round its ring of descriptors, and
// when they come back on there is one interrupt for all that finished
// meanwhile: every chunk but the last is never queued and never read, and
// the driver reports no overflow. This counts those chunks from the times
// of the interrupts alone.
//
// The chunks finished by a given time are counted on a grid laid from an
// interrupt that came on time, the interrupts are counted beside it, and
// the difference is what was missed. The grid is laid anew at every
// interrupt that follows the one before by a chunk's time, so the drift
// between the bus's clock and the timer's never adds up.
class MissedChunks {
public:
    constexpr MissedChunks(uint32_t sample_rate_hz, uint32_t chunk_frames)
        : chunks_per_second_(sample_rate_hz),
          chunk_microseconds_(static_cast<int64_t>(chunk_frames) * 1'000'000) {}

    // An interrupt at `now_us`. Returns the time since the one before it,
    // nought for the first.
    constexpr int64_t interrupt(int64_t now_us) {
        if (!running_) {
            running_ = true;
            lay_grid(now_us);
            previous_us_ = now_us;
            return 0;
        }
        const int64_t gap_us = now_us - previous_us_;
        previous_us_         = now_us;
        ++interrupts_;
        const int64_t finished = (now_us - grid_us_ + slack_us)
                                 * chunks_per_second_ / chunk_microseconds_;
        int64_t behind = finished - interrupts_;
        if (on_time(gap_us)) {
            settled_ += behind;
            behind = 0;
            lay_grid(now_us);
        }
        const int64_t total = settled_ + behind;
        missed_             = total > 0 ? static_cast<uint32_t>(total) : 0;
        return gap_us;
    }

    constexpr uint32_t missed() const {
        return missed_;
    }

    // Whether two interrupts `gap_us` apart are a chunk's time apart: the
    // second is then for the chunk after the first's, with none between.
    constexpr bool on_time(int64_t gap_us) const {
        const int64_t error = gap_us * chunks_per_second_ - chunk_microseconds_;
        return error <= tolerance_us * chunks_per_second_
               && error >= -tolerance_us * chunks_per_second_;
    }

private:
    // An interrupt runs a little after its chunk finished, never before:
    // the slack keeps one that is on time from being counted a chunk short.
    static constexpr int64_t slack_us = 50;
    // How far from a chunk's time two interrupts may be apart and still be
    // taken as both on time.
    static constexpr int64_t tolerance_us = 20;

    constexpr void lay_grid(int64_t now_us) {
        grid_us_    = now_us;
        interrupts_ = 0;
    }

    int64_t chunks_per_second_;  // of frames: a chunk is chunk_frames of them
    int64_t chunk_microseconds_; // a chunk's frames, times a million
    bool running_        = false;
    int64_t grid_us_     = 0;
    int64_t previous_us_ = 0;
    int64_t interrupts_  = 0; // since the grid was laid
    int64_t settled_     = 0; // missed before the grid was laid
    uint32_t missed_     = 0;
};

// The places of a DMA ring's buffers, in the order the bus goes round them.
//
// The I2S driver names a buffer by its address alone (i2s_event_data_t,
// dma_buf) and keeps the ring's order to itself. The order is read off
// the interrupts instead: two that are a chunk's time apart are for two
// buffers that follow each other in the ring, so N of them in a row give
// the N buffers in order. A buffer's place is then its number in that
// order, 0 to N - 1, and stays its place for as long as the ring lives.
// The place a ring starts counting at is whichever buffer was seen first.
//
// An order that two interrupts a chunk apart contradict was read wrong (an
// interrupt held up for just under two chunks can pass for one on time):
// it is dropped and read anew.
template <std::size_t N>
class RingOrder {
public:
    // A buffer the bus has just been through. `follows` says its interrupt
    // came a chunk's time after the one before. Returns the buffer's
    // place, or nothing while the order is not known.
    constexpr std::optional<std::size_t> sent(const void *buffer,
                                              bool follows) {
        if (known_ == N) {
            const std::optional<std::size_t> place = place_of(buffer);
            if (place && (!follows || *place == (last_ + 1) % N)) {
                last_ = *place;
                return place;
            }
            follows = false;
        }
        if (!follows) {
            known_ = 0;
        }
        last_           = known_;
        buffers_[last_] = buffer;
        ++known_;
        if (known_ < N) {
            return std::nullopt;
        }
        return last_;
    }

private:
    constexpr std::optional<std::size_t> place_of(const void *buffer) const {
        for (std::size_t place = 0; place < N; ++place) {
            if (buffers_[place] == buffer) {
                return place;
            }
        }
        return std::nullopt;
    }

    std::array<const void *, N> buffers_{};
    std::size_t known_ = 0; // buffers whose place is read, in a row
    std::size_t last_  = 0; // the place of the buffer seen last
};

} // namespace tdm
