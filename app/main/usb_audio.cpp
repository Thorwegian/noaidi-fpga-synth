// usb_audio.cpp — the synth as a USB sound card (see usb_audio.hpp)
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// TinyUSB's audio class does the endpoints: it keeps a FIFO of bytes for
// each stream, fills the playback's from the computer's packets and empties
// the capture's into packets of its own, a frame more or fewer in a packet
// as that FIFO runs full or low. This file is what stands between those two
// FIFOs and the TDM task, and the class's callbacks.
//
// Nothing converts between the computer's rate and the synth's yet, so the
// playback is paced by dropping and waiting (PlaybackPacer,
// usb_audio_core.hpp): the console's `usbaudio` counts both. It counts the
// capture's packets by their size too, and the frames the capture's FIFO
// lost: a click in a recording is one of the two, or it is not the synth's.

#include "usb_audio.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>

#include "tusb.h"

#include "console.h"
#include "usb_device.hpp"

namespace {

using namespace usb_audio;

// The class's figures are the build's (app/main/CMakeLists.txt), since
// TinyUSB is compiled with them: they are the stream's.
static_assert(CFG_TUD_AUDIO_FUNC_1_EP_IN_SZ_MAX == packet_bytes_max);
static_assert(CFG_TUD_AUDIO_FUNC_1_EP_OUT_SZ_MAX == packet_bytes_max);

// The playback's window, in frames that wait in the class's FIFO: the bus
// starts taking at 6 ms and drops above 12 ms. A packet arrives whole, 48
// frames at once, and the bus takes 16 at a time, so the window is several
// packets wide; the FIFO holds the window and a packet more.
constexpr std::size_t frames_per_ms = sample_rate_hz / 1000;
constexpr std::size_t start_frames  = 6 * frames_per_ms;
constexpr std::size_t limit_frames  = 12 * frames_per_ms;
static_assert(CFG_TUD_AUDIO_FUNC_1_EP_OUT_SW_BUF_SZ
              >= (limit_frames + packet_frames_max) * frame_bytes);

// The streams the computer has open, set on TinyUSB's task.
std::atomic<bool> playback_open{false};
std::atomic<bool> capture_open{false};

// The TDM task's own.
PlaybackPacer pacer{start_frames, limit_frames};

// What the console reads. The TDM task is the only writer, but for the
// packets, which TinyUSB's interrupt counts as each is sent.
struct Status {
    std::atomic<uint32_t> captured_frames{0};
    std::atomic<uint32_t> written_over_frames{0};
    std::atomic<uint32_t> lowest_waiting_frames{UINT32_MAX};
    std::atomic<uint32_t> highest_waiting_frames{0};
    std::array<std::atomic<uint32_t>, capture_packet_kinds> packets{};
    std::atomic<uint32_t> played_frames{0};
    std::atomic<uint32_t> waiting_frames{0};
    std::atomic<uint32_t> underruns{0};
    std::atomic<uint32_t> drops{0};
};

Status status;

// The one sampling frequency, as an endpoint's control carries it: three
// bytes, the low one first.
constexpr std::array<uint8_t, 3> sampling_frequency = {
        static_cast<uint8_t>(sample_rate_hz),
        static_cast<uint8_t>(sample_rate_hz >> 8),
        static_cast<uint8_t>(sample_rate_hz >> 16),
};

int cmd_usbaudio(int argc, char **argv) {
    (void) argv;
    if (argc != 1) {
        std::printf("usage: usbaudio\n");
        return 1;
    }
    const auto count = [](const std::atomic<uint32_t> &value) {
        return static_cast<unsigned long>(
                value.load(std::memory_order_relaxed));
    };
    std::printf("usb audio: capture %s, %lu frames sent\n",
                capture_open.load(std::memory_order_relaxed) ? "open"
                                                             : "closed",
                count(status.captured_frames));
    const auto packets = [&count](CapturePacket kind) {
        return count(status.packets[static_cast<std::size_t>(kind)]);
    };
    std::printf("  its packets: %lu empty, %lu of 47 frames, %lu of 48, %lu of "
                "49, %lu of another size\n",
                packets(CapturePacket::empty), packets(CapturePacket::fewer),
                packets(CapturePacket::nominal), packets(CapturePacket::more),
                packets(CapturePacket::other));
    const uint32_t lowest = status.lowest_waiting_frames.exchange(
            UINT32_MAX, std::memory_order_relaxed);
    const uint32_t highest = status.highest_waiting_frames.exchange(
            0, std::memory_order_relaxed);
    std::printf("  its FIFO: %lu frames lost to a full one; since this was "
                "last asked it held %lu to %lu frames of %u\n",
                count(status.written_over_frames),
                static_cast<unsigned long>(lowest == UINT32_MAX ? 0 : lowest),
                static_cast<unsigned long>(highest),
                static_cast<unsigned>(CFG_TUD_AUDIO_FUNC_1_EP_IN_SW_BUF_SZ
                                      / frame_bytes));
    std::printf("  playback %s, %lu frames played, %lu waiting, %lu "
                "underruns, %lu drops\n",
                playback_open.load(std::memory_order_relaxed) ? "open"
                                                              : "closed",
                count(status.played_frames), count(status.waiting_frames),
                count(status.underruns), count(status.drops));
    return 0;
}

const console_cmd_t usbaudio_command = {
        "usbaudio", "",
        "the USB sound card: which streams the computer has open, the frames "
        "each has carried, the capture's packets by size and what its FIFO "
        "lost, and the playback's underruns and drops",
        cmd_usbaudio, nullptr};

} // namespace

// ── TinyUSB callbacks ──────────────────────────────────────────────
// The computer opens a stream by choosing its interface's setting 1 and
// closes it by choosing setting 0.
extern "C" bool tud_audio_set_itf_cb(uint8_t rhport,
                                     tusb_control_request_t const *request) {
    (void) rhport;
    const uint8_t interface = tu_u16_low(request->wIndex);
    const bool open         = tu_u16_low(request->wValue) != 0;
    if (interface == usb_device::interface_audio_playback) {
        playback_open.store(open, std::memory_order_relaxed);
    } else if (interface == usb_device::interface_audio_capture) {
        capture_open.store(open, std::memory_order_relaxed);
    }
    return true;
}

// A packet of the capture has gone to the computer: counted by its size.
// TinyUSB calls this in its interrupt.
extern "C" bool tud_audio_tx_done_isr(uint8_t rhport, uint16_t n_bytes_sent,
                                      uint8_t func_id, uint8_t ep_in,
                                      uint8_t cur_alt_setting) {
    (void) rhport;
    (void) func_id;
    (void) ep_in;
    (void) cur_alt_setting;
    status.packets[static_cast<std::size_t>(capture_packet(n_bytes_sent))]
            .fetch_add(1, std::memory_order_relaxed);
    return true;
}

// An endpoint's sampling frequency. There is one, so the computer may set
// it and read it, and nothing changes.
extern "C" bool tud_audio_set_req_ep_cb(uint8_t rhport,
                                        tusb_control_request_t const *request,
                                        uint8_t *data) {
    (void) rhport;
    return tu_u16_high(request->wValue) == AUDIO10_EP_CTRL_SAMPLING_FREQ
           && request->bRequest == AUDIO10_CS_REQ_SET_CUR
           && request->wLength == sampling_frequency.size()
           && std::equal(sampling_frequency.begin(), sampling_frequency.end(),
                         data);
}

extern "C" bool tud_audio_get_req_ep_cb(uint8_t rhport,
                                        tusb_control_request_t const *request) {
    if (tu_u16_high(request->wValue) != AUDIO10_EP_CTRL_SAMPLING_FREQ
        || request->bRequest != AUDIO10_CS_REQ_GET_CUR) {
        return false;
    }
    std::array<uint8_t, 3> answer = sampling_frequency;
    return tud_audio_buffer_and_schedule_control_xfer(
            rhport, request, answer.data(),
            static_cast<uint16_t>(answer.size()));
}

// ── The API ────────────────────────────────────────────────────────
namespace usb_audio {

void init() {
    console_register(&usbaudio_command);
}

bool recording() {
    return capture_open.load(std::memory_order_relaxed) && tud_audio_mounted();
}

void capture(std::span<const Sample> frames) {
    if (!recording()) {
        return;
    }
    // The FIFO takes the whole chunk, at the cost of its oldest frames when
    // it is full.
    const tu_fifo_t *const fifo = tud_audio_get_ep_in_ff();
    const uint32_t waiting      = tu_fifo_count(fifo) / frame_bytes;
    if (waiting
        < status.lowest_waiting_frames.load(std::memory_order_relaxed)) {
        status.lowest_waiting_frames.store(waiting, std::memory_order_relaxed);
    }
    if (waiting
        > status.highest_waiting_frames.load(std::memory_order_relaxed)) {
        status.highest_waiting_frames.store(waiting, std::memory_order_relaxed);
    }
    status.written_over_frames.fetch_add(
            static_cast<uint32_t>(frames_written_over(tu_fifo_remaining(fifo),
                                                      frames.size_bytes())),
            std::memory_order_relaxed);
    const uint16_t written = tud_audio_write(
            frames.data(), static_cast<uint16_t>(frames.size_bytes()));
    status.captured_frames.fetch_add(written / frame_bytes,
                                     std::memory_order_relaxed);
}

bool playback(std::span<Sample> frames) {
    if (!playback_open.load(std::memory_order_relaxed)
        || !tud_audio_mounted()) {
        pacer.stop();
        status.waiting_frames.store(0, std::memory_order_relaxed);
        return false;
    }
    const std::size_t chunk_frames   = frames.size() / channel_count;
    const std::size_t waiting_frames = tud_audio_available() / frame_bytes;
    const uint16_t chunk_bytes     = static_cast<uint16_t>(frames.size_bytes());
    const PlaybackPacer::Step step = pacer.step(waiting_frames, chunk_frames);
    status.waiting_frames.store(static_cast<uint32_t>(waiting_frames),
                                std::memory_order_relaxed);
    status.underruns.store(pacer.underruns(), std::memory_order_relaxed);
    status.drops.store(pacer.drops(), std::memory_order_relaxed);
    if (step == PlaybackPacer::Step::silence) {
        return false;
    }
    if (step == PlaybackPacer::Step::drop_and_play) {
        tud_audio_read(frames.data(), chunk_bytes);
    }
    tud_audio_read(frames.data(), chunk_bytes);
    status.played_frames.fetch_add(static_cast<uint32_t>(chunk_frames),
                                   std::memory_order_relaxed);
    return true;
}

} // namespace usb_audio
