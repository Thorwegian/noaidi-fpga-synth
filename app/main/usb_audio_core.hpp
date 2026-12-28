// usb_audio_core.hpp — the USB audio function's arithmetic, as pure code
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// The synth is a stereo sound card on its USB socket (usb_audio.hpp): the
// computer records the synth's output and plays into its mix, 16 bits at
// 48 kHz each way. This file holds what is arithmetic in that: the stream's
// figures, a sample's way to and from the TDM bus's words, the pacing of
// the playback, the sorting of packets by their size and what counts as a
// late one.
// usb_audio.cpp hands TinyUSB's bytes to it and
// app/test/usb_audio_test.cpp runs it on the host.

#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>

namespace usb_audio {

// The stream, the same each way.
constexpr uint32_t sample_rate_hz = 48000;
constexpr int channel_count       = 2;
using Sample                      = int16_t;
constexpr std::size_t frame_bytes = channel_count * sizeof(Sample);

// A full-speed frame is a millisecond, and a packet carries the frames of
// one: 48 on average, and one more or one fewer when the two ends' clocks
// have drifted a frame apart.
constexpr std::size_t packet_frames_max = sample_rate_hz / 1000 + 1;
constexpr std::size_t packet_bytes_max  = packet_frames_max * frame_bytes;

// A packet, by what it carried: a millisecond's frames, or one fewer or one
// more as its sender keeps to its own clock. For the capture the sender is
// TinyUSB, which keeps its FIFO near half full that way and sends nothing
// at all when the FIFO holds less than a packet (audio_device.c,
// audiod_tx_packet_size): the frames are then late, not lost, and the
// computer's stream has a millisecond with no sound in it. For the playback
// the sender is the computer. `other` is any size that is none of those.
enum class PacketSize : uint8_t { empty, fewer, nominal, more, other };
constexpr std::size_t packet_sizes = 5;

constexpr PacketSize packet_size(std::size_t bytes) {
    constexpr std::size_t nominal_bytes = (packet_frames_max - 1) * frame_bytes;
    if (bytes == 0) {
        return PacketSize::empty;
    }
    if (bytes == nominal_bytes - frame_bytes) {
        return PacketSize::fewer;
    }
    if (bytes == nominal_bytes) {
        return PacketSize::nominal;
    }
    if (bytes == nominal_bytes + frame_bytes) {
        return PacketSize::more;
    }
    return PacketSize::other;
}

// Whether a packet of the playback that came `gap_us` after the one before
// it is late. The computer sends one in every frame of the bus, anywhere in
// the frame (USB 2.0, 5.12.5), so two that follow each other are less than
// two frames apart; half a frame over one is taken as late, which a frame
// with no packet in it always is.
constexpr uint32_t packet_late_us = 1500;

constexpr bool packet_late(uint32_t gap_us) {
    return gap_us > packet_late_us;
}

// The frames a write of `chunk_bytes` pushes out of a FIFO with
// `room_bytes` left: TinyUSB's FIFO for the capture takes every write and
// drops its oldest bytes to make room.
constexpr std::size_t frames_written_over(std::size_t room_bytes,
                                          std::size_t chunk_bytes) {
    return chunk_bytes > room_bytes ? (chunk_bytes - room_bytes) / frame_bytes
                                    : 0;
}

// Capture. The output's word on the bus is the 24-bit sample at the top of
// a 32-bit slot (docs/design.md, "Audio outputs"); the stream carries its
// top 16 bits.
constexpr Sample sample_of_output(uint32_t word) {
    return static_cast<Sample>(static_cast<int32_t>(word) >> 16);
}

// Playback. The return's word is Q18.14, and the output's full scale is 0.5
// there: a count of the sum the master limiter takes is ten bits up in the
// outputs' 24-bit word (rtl/top.sv, rtl/dsp/master_limiter.sv). So a
// sample's full scale, 2^15, is 2^13 in the return: the sample over four,
// rounded to the nearest.
constexpr int32_t return_of_sample(Sample sample) {
    return (static_cast<int32_t>(sample) + 2) >> 2;
}

// The return's word for a frame: the effects' wet and the playback, summed
// and held inside the word.
constexpr int32_t mixed(int32_t wet, int32_t playback) {
    const int64_t sum = static_cast<int64_t>(wet) + playback;
    if (sum > std::numeric_limits<int32_t>::max()) {
        return std::numeric_limits<int32_t>::max();
    }
    if (sum < std::numeric_limits<int32_t>::min()) {
        return std::numeric_limits<int32_t>::min();
    }
    return static_cast<int32_t>(sum);
}

// The playback's pacing. The computer sends frames at its own clock's
// 48 kHz and the bus takes them at the synth's, and nothing converts
// between the two rates: the frames that wait between the two ends are
// kept inside a window instead. The bus starts taking once `start_frames`
// wait, falls silent and starts over when fewer than a chunk are left, and
// drops a chunk's worth when more than `limit_frames` wait. Each of the two
// is heard, so both are counted.
class PlaybackPacer {
public:
    enum class Step : uint8_t {
        silence,       // nothing is taken; the chunk is silent
        play,          // the chunk's frames are taken
        drop_and_play, // a chunk's worth is thrown away, then the chunk taken
    };

    constexpr PlaybackPacer(std::size_t start_frames, std::size_t limit_frames)
        : start_frames_(start_frames), limit_frames_(limit_frames) {}

    // What the bus does for the chunk of `chunk_frames` that is due, with
    // `waiting_frames` sent by the computer and not yet taken.
    constexpr Step step(std::size_t waiting_frames, std::size_t chunk_frames) {
        if (!playing_) {
            if (waiting_frames < start_frames_) {
                return Step::silence;
            }
            playing_ = true;
        }
        if (waiting_frames < chunk_frames) {
            playing_ = false;
            ++underruns_;
            return Step::silence;
        }
        if (waiting_frames > limit_frames_) {
            ++drops_;
            return Step::drop_and_play;
        }
        return Step::play;
    }

    // The computer closed the stream: the next one starts from silence, and
    // the frames that ran out with it are no underrun.
    constexpr void stop() {
        playing_ = false;
    }

    constexpr bool playing() const {
        return playing_;
    }
    constexpr uint32_t underruns() const {
        return underruns_;
    }
    constexpr uint32_t drops() const {
        return drops_;
    }

private:
    std::size_t start_frames_;
    std::size_t limit_frames_;
    bool playing_       = false;
    uint32_t underruns_ = 0;
    uint32_t drops_     = 0;
};

} // namespace usb_audio
