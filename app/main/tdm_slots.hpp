// tdm_slots.hpp — the TDM bus's slots, as pure arithmetic
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// What the bus carries (docs/design.md, "Audio outputs"): the FPGA makes a
// frame a sample of four 32-bit slots on each line out. Line 0 carries the
// output and send 1, line 1 send 2 in slots 0 and 2; the line in is the
// effects return, one stereo pair in slots 0 and 2. tdm_link.cpp hands the
// I2S driver's buffers to these functions and app/test/tdm_slots_test.cpp
// runs them on the host.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace tdm {

// Slots in a frame. A chunk is a whole number of frames, the slots of a
// frame one after another.
constexpr int slots_per_frame = 4;

// Slot of each stream on the line that carries it.
constexpr int output_left  = 0; // line 0
constexpr int send1_left   = 1; // line 0
constexpr int output_right = 2; // line 0
constexpr int send1_right  = 3; // line 0
constexpr int send2_left   = 0; // line 1
constexpr int send2_right  = 2; // line 1
constexpr int return_left  = 0; // the return
constexpr int return_right = 2; // the return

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

} // namespace tdm
