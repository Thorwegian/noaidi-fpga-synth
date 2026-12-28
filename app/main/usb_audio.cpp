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
// The playback is kept in step with the computer's clock by making up or
// losing a frame at a time (PlaybackPacer and Slide, usb_audio_core.hpp),
// and falls silent or drops a chunk only when that cannot mend it: the
// console's `usbaudio` counts all four. It counts the capture's packets by
// their size too, and the frames the capture's FIFO lost: a click in a
// recording is one of the two, or it is not the synth's. Of the playback
// it shows what the computer delivers: its packets by their size, the late
// ones, and how few and how many frames waited.

#include "usb_audio.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <string_view>

#include "esp_log.h"
#include "esp_timer.h"
#include "tusb.h"

#include "console.h"
#include "midi_out.h"
#include "midi_sysex.h"
#include "system_settings.hpp"
#include "usb_device.hpp"

namespace {

using namespace usb_audio;

constexpr const char *tag = "usb_audio";

// The class's figures are the build's (app/main/CMakeLists.txt), since
// TinyUSB is compiled with them: they are the stream's.
static_assert(CFG_TUD_AUDIO_FUNC_1_EP_IN_SZ_MAX == packet_bytes_max);
static_assert(CFG_TUD_AUDIO_FUNC_1_EP_OUT_SZ_MAX == packet_bytes_max);

// The playback's frames in the class's FIFO: the number above which a
// chunk is thrown away, which leaves the FIFO room for two packets more,
// and the buffer's sizes. The largest leaves room under that limit for
// what a storage write leaves behind, up to 116 frames as measured.
constexpr std::size_t fifo_frames =
        CFG_TUD_AUDIO_FUNC_1_EP_OUT_SW_BUF_SZ / frame_bytes;
constexpr std::size_t limit_frames = fifo_frames - 2 * packet_frames_max;
constexpr std::size_t stall_frames = 128;
constexpr std::size_t hold_frames_highest =
        (limit_frames - stall_frames) / hold_frames_step * hold_frames_step;
constexpr std::size_t hold_frames_default = 256;
static_assert(hold_frames_valid(hold_frames_default, hold_frames_highest));
// A surface is told the output latency in two septets (midi_sysex.h).
static_assert(output_latency_us(hold_frames_highest) < (1U << 14));

// The streams the computer has open, set on TinyUSB's task.
std::atomic<bool> playback_open{false};
std::atomic<bool> capture_open{false};

// The buffer's size as it was last set, by whoever set it.
std::atomic<uint32_t> hold_frames{hold_frames_default};

// The TDM task's own.
PlaybackPacer pacer{hold_frames_default, limit_frames};
Slide slide;

// The fewest and the most frames a FIFO held since the console last asked.
// The TDM task notes, the console takes.
struct Extremes {
    std::atomic<uint32_t> fewest{UINT32_MAX};
    std::atomic<uint32_t> most{0};

    void note(uint32_t frames) {
        if (frames < fewest.load(std::memory_order_relaxed)) {
            fewest.store(frames, std::memory_order_relaxed);
        }
        if (frames > most.load(std::memory_order_relaxed)) {
            most.store(frames, std::memory_order_relaxed);
        }
    }
};

using PacketCounts = std::array<std::atomic<uint32_t>, packet_sizes>;

// What the console reads. The TDM task is the only writer, but for the
// packets, which TinyUSB's interrupt counts as each is sent or received.
struct Status {
    std::atomic<uint32_t> captured_frames{0};
    std::atomic<uint32_t> written_over_frames{0};
    Extremes capture_waiting;
    PacketCounts capture_packets{};
    std::atomic<uint32_t> played_frames{0};
    std::atomic<uint32_t> waiting_frames{0};
    std::atomic<uint32_t> underruns{0};
    std::atomic<uint32_t> drops{0};
    std::atomic<uint32_t> lost{0};
    std::atomic<uint32_t> made_up{0};
    Extremes playback_waiting;
    PacketCounts playback_packets{};
    std::atomic<uint32_t> late_packets{0};
    std::atomic<uint32_t> longest_gap_us{0};
};

Status status;

// The playback's packets as they come, for the time between two: set when
// the computer opens the stream, whose first packet follows none.
std::atomic<bool> first_packet{true};

// When the playback's last packet landed, and how many have: the TDM task
// reads the FIFO and this time as a pair, and the count tells it when a
// packet came between the two readings.
std::atomic<uint32_t> packet_us{0};
std::atomic<uint32_t> packet_count{0};

// The one sampling frequency, as an endpoint's control carries it: three
// bytes, the low one first.
constexpr std::array<uint8_t, 3> sampling_frequency = {
        static_cast<uint8_t>(sample_rate_hz),
        static_cast<uint8_t>(sample_rate_hz >> 8),
        static_cast<uint8_t>(sample_rate_hz >> 16),
};

// `usbaudio buffer <frames>`: the buffer's size set, the surfaces told and
// the setting stored, as when a surface sets it (midi_sysex.cpp).
int set_buffer_from_console(std::string_view text) {
    uint32_t frames         = 0;
    const char *const last  = text.data() + text.size();
    const auto [end, fault] = std::from_chars(text.data(), last, frames);
    if (fault != std::errc{} || end != last || !set_buffer(frames)) {
        const Buffer sizes = buffer();
        std::printf("usbaudio buffer: %u to %u frames, in steps of %u\n",
                    static_cast<unsigned>(sizes.lowest),
                    static_cast<unsigned>(sizes.highest),
                    static_cast<unsigned>(sizes.step));
        return 1;
    }
    midi_sysex_send_playback_buffer(midi_out_all_but(MIDI_SOURCE_INTERNAL));
    const unsigned tenths_ms =
            static_cast<unsigned>((output_latency_us(frames) + 50) / 100);
    std::printf("  the playback holds %u frames; output latency %u.%u ms%s\n",
                static_cast<unsigned>(frames), tenths_ms / 10, tenths_ms % 10,
                system_settings::store() ? "" : "; the setting is not stored");
    return 0;
}

int cmd_usbaudio(int argc, char **argv) {
    if (argc == 3 && std::string_view(argv[1]) == "buffer") {
        return set_buffer_from_console(argv[2]);
    }
    if (argc != 1) {
        std::printf("usage: usbaudio [buffer <frames>]\n");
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
    const auto print_packets = [&count](const PacketCounts &packets) {
        const auto of = [&](PacketSize size) {
            return count(packets[static_cast<std::size_t>(size)]);
        };
        std::printf("  its packets: %lu empty, %lu of 47 frames, %lu of 48, "
                    "%lu of 49, %lu of another size\n",
                    of(PacketSize::empty), of(PacketSize::fewer),
                    of(PacketSize::nominal), of(PacketSize::more),
                    of(PacketSize::other));
    };
    // The fewest and the most, and the watch starts over.
    struct Range {
        unsigned long fewest, most;
    };
    const auto taken = [](Extremes &extremes) {
        const uint32_t fewest =
                extremes.fewest.exchange(UINT32_MAX, std::memory_order_relaxed);
        const uint32_t most =
                extremes.most.exchange(0, std::memory_order_relaxed);
        return Range{fewest == UINT32_MAX ? 0 : fewest, most};
    };
    print_packets(status.capture_packets);
    const Range capture_range = taken(status.capture_waiting);
    std::printf("  its FIFO: %lu frames lost to a full one; since this was "
                "last asked it held %lu to %lu frames of %u\n",
                count(status.written_over_frames), capture_range.fewest,
                capture_range.most,
                static_cast<unsigned>(CFG_TUD_AUDIO_FUNC_1_EP_IN_SW_BUF_SZ
                                      / frame_bytes));
    std::printf("  playback %s, %lu frames played, %lu waiting, %lu "
                "underruns, %lu drops\n",
                playback_open.load(std::memory_order_relaxed) ? "open"
                                                              : "closed",
                count(status.played_frames), count(status.waiting_frames),
                count(status.underruns), count(status.drops));
    std::printf("  its clock: %u frames held; %lu frames lost and %lu made "
                "up to stay in step with the computer\n",
                static_cast<unsigned>(buffer().frames), count(status.lost),
                count(status.made_up));
    print_packets(status.playback_packets);
    const Range playback_range = taken(status.playback_waiting);
    std::printf("  its FIFO: since this was last asked %lu to %lu frames of "
                "%u waited when the bus took a chunk; %lu packets came late, "
                "the longest time between two %lu us\n",
                playback_range.fewest, playback_range.most,
                static_cast<unsigned>(CFG_TUD_AUDIO_FUNC_1_EP_OUT_SW_BUF_SZ
                                      / frame_bytes),
                static_cast<unsigned long>(status.late_packets.exchange(
                        0, std::memory_order_relaxed)),
                static_cast<unsigned long>(status.longest_gap_us.exchange(
                        0, std::memory_order_relaxed)));
    return 0;
}

const console_cmd_t usbaudio_command = {
        "usbaudio", "[buffer <frames>]",
        "the USB sound card: which streams the computer has open, the frames "
        "each has carried, each one's packets by size, what the capture's "
        "FIFO lost, the playback's underruns and drops, how few and how many "
        "frames waited and the packets that came late; buffer <frames> sets "
        "how many frames the playback holds",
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
        first_packet.store(true, std::memory_order_relaxed);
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
    status.capture_packets[static_cast<std::size_t>(packet_size(n_bytes_sent))]
            .fetch_add(1, std::memory_order_relaxed);
    return true;
}

// A packet of the playback has come from the computer: counted by its size,
// and timed against the one before it. TinyUSB calls this in its interrupt,
// the only place that touches `previous_us`.
extern "C" bool tud_audio_rx_done_isr(uint8_t rhport, uint16_t n_bytes_received,
                                      uint8_t func_id, uint8_t ep_out,
                                      uint8_t cur_alt_setting) {
    (void) rhport;
    (void) func_id;
    (void) ep_out;
    (void) cur_alt_setting;
    static uint32_t previous_us = 0;
    status.playback_packets[static_cast<std::size_t>(
                                    packet_size(n_bytes_received))]
            .fetch_add(1, std::memory_order_relaxed);
    const uint32_t now_us = static_cast<uint32_t>(esp_timer_get_time());
    const uint32_t gap_us = now_us - previous_us;
    previous_us           = now_us;
    packet_us.store(now_us, std::memory_order_relaxed);
    packet_count.fetch_add(1, std::memory_order_relaxed);
    if (first_packet.exchange(false, std::memory_order_relaxed)) {
        return true;
    }
    if (packet_late(gap_us)) {
        status.late_packets.fetch_add(1, std::memory_order_relaxed);
    }
    if (gap_us > status.longest_gap_us.load(std::memory_order_relaxed)) {
        status.longest_gap_us.store(gap_us, std::memory_order_relaxed);
    }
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
    const auto stored = system_settings::loaded().usb_playback_frames;
    if (stored && !set_buffer(*stored)) {
        ESP_LOGW(tag,
                 "system.toml: usb_playback_frames = %u is not a size of the "
                 "buffer; it holds %u",
                 static_cast<unsigned>(*stored),
                 static_cast<unsigned>(buffer().frames));
    }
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
    status.capture_waiting.note(tu_fifo_count(fifo) / frame_bytes);
    status.written_over_frames.fetch_add(
            static_cast<uint32_t>(frames_written_over(tu_fifo_remaining(fifo),
                                                      frames.size_bytes())),
            std::memory_order_relaxed);
    const uint16_t written = tud_audio_write(
            frames.data(), static_cast<uint16_t>(frames.size_bytes()));
    status.captured_frames.fetch_add(written / frame_bytes,
                                     std::memory_order_relaxed);
}

Buffer buffer() {
    const uint32_t frames = hold_frames.load(std::memory_order_relaxed);
    return {frames, static_cast<uint32_t>(hold_frames_lowest),
            static_cast<uint32_t>(hold_frames_highest),
            static_cast<uint32_t>(hold_frames_step), output_latency_us(frames)};
}

bool set_buffer(uint32_t frames) {
    if (!hold_frames_valid(frames, hold_frames_highest)) {
        return false;
    }
    hold_frames.store(frames, std::memory_order_relaxed);
    return true;
}

bool playback(std::span<Sample> frames) {
    if (!playback_open.load(std::memory_order_relaxed)
        || !tud_audio_mounted()) {
        pacer.stop();
        slide.stop();
        status.waiting_frames.store(0, std::memory_order_relaxed);
        return false;
    }
    // The FIFO and the last packet's time, read with no packet between.
    std::size_t waiting_frames = 0;
    uint32_t since_packet_us   = 0;
    for (uint32_t before = packet_count.load(std::memory_order_relaxed);;) {
        waiting_frames  = tud_audio_available() / frame_bytes;
        since_packet_us = static_cast<uint32_t>(esp_timer_get_time())
                          - packet_us.load(std::memory_order_relaxed);
        const uint32_t after = packet_count.load(std::memory_order_relaxed);
        if (after == before) {
            break;
        }
        before = after;
    }
    const std::size_t chunk_frames = frames.size() / channel_count;
    pacer.hold(hold_frames.load(std::memory_order_relaxed));
    const PlaybackPacer::Take take = pacer.step(
            waiting_frames, since_packet_us, chunk_frames, slide.under_way());
    status.waiting_frames.store(static_cast<uint32_t>(waiting_frames),
                                std::memory_order_relaxed);
    status.underruns.store(pacer.underruns(), std::memory_order_relaxed);
    status.drops.store(pacer.drops(), std::memory_order_relaxed);
    status.lost.store(pacer.lost(), std::memory_order_relaxed);
    status.made_up.store(pacer.made_up(), std::memory_order_relaxed);
    if (!take.play) {
        slide.stop();
        return false;
    }
    status.playback_waiting.note(static_cast<uint32_t>(waiting_frames));
    for (std::size_t left = take.discard_frames; left > 0;) {
        const std::size_t now = std::min(left, chunk_frames);
        tud_audio_read(frames.data(), static_cast<uint16_t>(now * frame_bytes));
        left -= now;
    }
    if (take.slide == PlaybackPacer::Correction::make_up) {
        slide.make_up();
    } else if (take.slide == PlaybackPacer::Correction::lose) {
        Frame extra;
        tud_audio_read(extra.data(), static_cast<uint16_t>(frame_bytes));
        slide.lose(extra);
    }
    tud_audio_read(
            frames.data(),
            static_cast<uint16_t>(slide.wanted(chunk_frames) * frame_bytes));
    slide.render(frames);
    status.played_frames.fetch_add(static_cast<uint32_t>(chunk_frames),
                                   std::memory_order_relaxed);
    return true;
}

} // namespace usb_audio
