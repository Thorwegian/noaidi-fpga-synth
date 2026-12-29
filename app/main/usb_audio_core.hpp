// usb_audio_core.hpp — the USB audio function's arithmetic, as pure code
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// The synth is a stereo sound card on its USB socket (usb_audio.hpp): the
// computer records the synth's output and plays into its mix, 16 bits at
// 48 kHz each way. This file holds what is arithmetic in that: the stream's
// figures, a sample's way to and from the TDM bus's words, the pacing of
// the playback and the slide that keeps it in step with the computer's
// clock, the sorting of packets by their size and what counts as a late
// one.
// usb_audio.cpp hands TinyUSB's bytes to it and
// app/test/usb_audio_test.cpp runs it on the host.

#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>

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

// ── The playback against the computer's clock ──────────────────────
// The computer sends frames at its own clock's 48 kHz and the bus takes
// them at the synth's. The two differ by some parts in a million, so the
// frames that wait between the two ends would slowly run out or pile up.
// They are held at a set number instead, by making up or losing one frame
// at a time, each over a slide that leaves no step in the sound.

// A slide: for `slide_frames` the playback is read between two neighbouring
// frames, a little further from the newer one at every frame (to make a
// frame up) or a little nearer to it (to lose one). At a slide's end the
// read is a whole frame behind or ahead of where it was, and frames pass
// as they are again. A slide is a multiple of the bus's chunk long and
// starts with a chunk.
constexpr int slide_shift          = 8;
constexpr std::size_t slide_frames = std::size_t{1} << slide_shift;
using Frame                        = std::array<Sample, channel_count>;

class Slide {
public:
    constexpr bool under_way() const {
        return step_ != 0;
    }

    // Starts making a frame up: the slide's last frame is the one before
    // it over again, and one frame fewer is read.
    constexpr void make_up() {
        weight_ = 0;
        step_   = 1;
    }

    // Starts losing a frame: `extra`, read from the FIFO beyond the
    // chunks, takes the place of the frame played last.
    constexpr void lose(const Frame &extra) {
        previous_ = extra;
        weight_   = static_cast<int32_t>(slide_frames);
        step_     = -1;
    }

    // The frames the next chunk of `chunk_frames` needs from the FIFO.
    constexpr std::size_t wanted(std::size_t chunk_frames) const {
        const bool ends_here = weight_ + static_cast<int32_t>(chunk_frames)
                               >= static_cast<int32_t>(slide_frames);
        return step_ > 0 && ends_here ? chunk_frames - 1 : chunk_frames;
    }

    // Makes the chunk in place: `chunk` holds the `wanted()` frames read
    // from the FIFO at its start, and is a whole chunk of sound after.
    constexpr void render(std::span<Sample> chunk) {
        if (!under_way()) {
            std::copy(chunk.end() - channel_count, chunk.end(),
                      previous_.begin());
            return;
        }
        for (std::size_t at = 0; at + channel_count <= chunk.size();
             at += channel_count) {
            const std::span<Sample> frame = chunk.subspan(at, channel_count);
            if (step_ > 0
                && weight_ + 1 == static_cast<int32_t>(slide_frames)) {
                // The made-up frame: nothing was read for it.
                std::copy(previous_.begin(), previous_.end(), frame.begin());
                weight_ = 0;
                step_   = 0;
                continue;
            }
            weight_ += step_;
            for (std::size_t channel = 0; channel < channel_count; ++channel) {
                const int32_t newer = frame[channel];
                const int32_t older = previous_[channel];
                previous_[channel]  = frame[channel];
                frame[channel] =
                        static_cast<Sample>(newer
                                            + (((older - newer) * weight_
                                                + (1 << (slide_shift - 1)))
                                               >> slide_shift));
            }
            if (weight_ == 0) {
                step_ = 0;
            }
        }
    }

    // The stream ended: the next one starts with no slide under way.
    constexpr void stop() {
        weight_ = 0;
        step_   = 0;
    }

private:
    Frame previous_{};   // the frame read last
    int32_t weight_ = 0; // of the older frame, in 1/slide_frames
    int32_t step_   = 0; // what the weight moves by at a frame
};

// The capture's side of the two clocks: the playback pacer follows the
// computer's clock while the capture endpoint, asynchronous, sends the
// synth's; they would drift apart by the parts per million between the two
// clocks. The capture is resampled to the computer's rate by a continuous
// phase: the frames per output frame, one at rest, is trimmed by a few
// parts per million as the class's flow control shows its FIFO drifting.
// One output frame is made up or lost when the phase crosses, spread
// between neighbouring input frames, so the stream stays on the computer's
// clock with no burst.
class CaptureSlide {
public:
    static constexpr int64_t one_position = int64_t{1} << 32;
    // A correction step beyond a thousand parts per million is a fault,
    // not a clock.
    static constexpr int64_t max_trim = one_position / 1000;

    constexpr void reset() {
        step_     = one_position;
        position_ = one_position;
        previous_ = {};
    }

    // Trims the input frames per output frame; negative makes more output
    // frames (the FIFO's fill is low), positive fewer (its fill is high).
    constexpr void trim(int64_t change) {
        step_ = std::clamp(step_ + change, one_position - max_trim,
                           one_position + max_trim);
    }

    constexpr int64_t step() const {
        return step_;
    }

    // The next chunk's frames, and the frames to write to the FIFO. Returns
    // the output frame count, the input count or one more or fewer when the
    // phase crosses.
    std::size_t process(std::span<const Sample> input,
                        std::span<Sample> output) {
        const std::size_t input_frames = input.size() / channel_count;
        std::size_t written            = 0;
        for (std::size_t i = 0; i < input_frames; ++i) {
            Frame current{};
            for (std::size_t c = 0; c < channel_count; ++c) {
                current[c] = input[i * channel_count + c];
            }
            while (position_ <= one_position) {
                for (std::size_t c = 0; c < channel_count; ++c) {
                    const int64_t difference =
                            static_cast<int64_t>(current[c]) - previous_[c];
                    const int64_t moved =
                            (difference * position_ + (int64_t{1} << 31)) >> 32;
                    output[written * channel_count + c] =
                            static_cast<Sample>(previous_[c] + moved);
                }
                ++written;
                position_ += step_;
            }
            position_ -= one_position;
            previous_ = current;
        }
        return written;
    }

private:
    int64_t step_     = one_position;
    int64_t position_ = one_position;
    Frame previous_{};
};

// The fill: the frames between the computer's clock and the bus, in
// 1/256 frames. It is what waits in the FIFO and, beside it, what the
// computer has made of its next packet since the last one landed: a packet
// brings a millisecond's frames at once, and counted this way the fill
// moves by fractions of a frame instead of by packets and chunks.
constexpr int fill_shift    = 8;
constexpr uint32_t frame_us = 1000; // a full-speed frame of the bus
// What the computer makes in a microsecond, in 1/256 frames, times 2^16.
constexpr uint32_t fill_per_us_16 = static_cast<uint32_t>(
        ((static_cast<uint64_t>(sample_rate_hz) << (fill_shift + 16)) + 500'000)
        / 1'000'000);

constexpr int32_t fill(std::size_t waiting_frames, uint32_t since_packet_us) {
    const uint32_t made_us =
            since_packet_us < frame_us ? since_packet_us : frame_us;
    return static_cast<int32_t>((waiting_frames << fill_shift)
                                + ((made_us * fill_per_us_16) >> 16));
}

// The frames to hold, which is the playback's buffer and the delay it adds:
// what the bus's own rules ask of a device, and no more. The computer sends
// its packet at its frame's fixed place, as a pro audio interface assumes:
// no allowance is made for a packet that slips to the other end of its
// frame. Just before a packet lands all but a packet's worth of the fill is
// in the FIFO; it still has to be the chunk and the frame the bus takes,
// and the 3 frames by which the fewest waiting was measured under its place
// while the instrument was played: 48 + 17 + 3 = 68 frames; with the 8-frame dip a storage write
// leaves behind and some room, held as 96, which is six chunks. A packet that stays away altogether or lands far
// from its place is beyond that: by where in the bus's chunk it was due,
// its frames are made up or the playback runs out once.
constexpr std::size_t hold_frames = 96;

// The output latency: how long after a frame has come from the computer
// the outputs carry it. It is the frames held, the return's ring, which the
// bus task fills three chunks before the bus sends them (tdm_link.cpp), and
// the gateware's change of rate from the return's 48 kHz to its own 96 kHz,
// a 63-tap half-band FIR that delays by 31 of its samples
// (rtl/dsp/halfband_resampler.sv).
constexpr std::size_t return_ring_frames = 48;
constexpr uint32_t rate_change_us        = (31 * 1'000'000 + 48'000) / 96'000;
constexpr uint32_t output_latency_us =
        static_cast<uint32_t>(
                (static_cast<uint64_t>(hold_frames + return_ring_frames)
                         * 1'000'000
                 + sample_rate_hz / 2)
                / sample_rate_hz)
        + rate_change_us;
// The capture path's delay from a frame at the TDM bus's output to the
// packet that carries it to the computer, measured with the 300-impulse
// loopback on the 112-frame playback build: 305.2 samples round trip less
// that playback path's 175.6 is 129.6 samples, 2700 us; the FIFO aim of a
// packet and a chunk adds 16 frames, 3033 us. The terminal's Latency
// Control reports it.
constexpr uint32_t capture_latency_us = 3033;

// The same in the bus's frames, as the playback's streaming interface
// states its delay (USB Device Class Definition for Audio Devices 1.0,
// 3.4 and table 4-19).
constexpr uint8_t output_delay_frames =
        static_cast<uint8_t>((output_latency_us + frame_us / 2) / frame_us);

// The playback's pacing: what the bus does for each chunk. It starts once
// the fill reaches the number of frames to hold, throwing away what is
// over so that it starts on the mark. From then on the fill is smoothed
// and compared with the mark, and when it is more than `band` away and no
// slide is under way, a slide starts that brings it one frame back. Two
// things are left for what a slide cannot mend: under a chunk and a frame
// the bus falls silent and starts over (an underrun), and above
// `limit_frames` a chunk's worth is thrown away (a drop). Each of the two
// is heard, so both are counted.
class PlaybackPacer {
public:
    enum class Correction : uint8_t { none, make_up, lose };

    struct Take {
        bool play                  = false; // false: the chunk is silent
        std::size_t discard_frames = 0;     // thrown away before the chunk
        Correction slide           = Correction::none; // to start with it
    };

    // How far the smoothed fill may be from the mark before a slide
    // starts, and over how many chunks it is smoothed (2 to this power).
    static constexpr int32_t band     = 2 << fill_shift;
    static constexpr int smooth_shift = 7;

    constexpr PlaybackPacer(std::size_t hold_frames, std::size_t limit_frames)
        : hold_frames_(hold_frames), limit_frames_(limit_frames) {}

    // What the bus does for the chunk of `chunk_frames` that is due, with
    // `waiting_frames` in the FIFO, the last packet `since_packet_us` old
    // and a slide under way or not.
    constexpr Take step(std::size_t waiting_frames, uint32_t since_packet_us,
                        std::size_t chunk_frames, bool sliding) {
        const int32_t mark = static_cast<int32_t>(hold_frames_ << fill_shift);
        int32_t now        = fill(waiting_frames, since_packet_us);
        Take take;
        // A chunk, and the frame more that a slide may read.
        const std::size_t needed_frames = chunk_frames + 1;
        if (!playing_) {
            if (now < mark || waiting_frames < needed_frames) {
                return take;
            }
            playing_ = true;
            take.discard_frames =
                    std::min(static_cast<std::size_t>(now - mark) >> fill_shift,
                             waiting_frames - needed_frames);
            now -= static_cast<int32_t>(take.discard_frames << fill_shift);
            smoothed_ = now << smooth_shift;
        } else if (waiting_frames > limit_frames_) {
            ++drops_;
            take.discard_frames = chunk_frames;
            now -= static_cast<int32_t>(chunk_frames << fill_shift);
            smoothed_ -= static_cast<int32_t>(chunk_frames << fill_shift)
                         << smooth_shift;
        }
        if (waiting_frames < take.discard_frames + needed_frames) {
            playing_ = false;
            ++underruns_;
            return Take{};
        }
        take.play = true;
        smoothed_ += now - (smoothed_ >> smooth_shift);
        const int32_t error = (smoothed_ >> smooth_shift) - mark;
        if (!sliding && error > band) {
            take.slide = Correction::lose;
            ++lost_;
        } else if (!sliding && error < -band) {
            take.slide = Correction::make_up;
            ++made_up_;
        }
        return take;
    }

    // The computer closed the stream: the next one starts from silence, and
    // the frames that ran out with it are no underrun.
    constexpr void stop() {
        playing_ = false;
    }

    constexpr bool playing() const {
        return playing_;
    }
    constexpr std::size_t hold_frames() const {
        return hold_frames_;
    }
    constexpr uint32_t underruns() const {
        return underruns_;
    }
    constexpr uint32_t drops() const {
        return drops_;
    }
    // The frames lost and made up by slides.
    constexpr uint32_t lost() const {
        return lost_;
    }
    constexpr uint32_t made_up() const {
        return made_up_;
    }

private:
    std::size_t hold_frames_;
    std::size_t limit_frames_;
    bool playing_       = false;
    int32_t smoothed_   = 0; // the fill, times 2^smooth_shift
    uint32_t underruns_ = 0;
    uint32_t drops_     = 0;
    uint32_t lost_      = 0;
    uint32_t made_up_   = 0;
};

} // namespace usb_audio
