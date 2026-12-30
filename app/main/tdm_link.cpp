// tdm_link.cpp — the ESP32's side of the TDM bus to the FPGA
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// The bus (docs/design.md, "Audio outputs"): the FPGA makes the bit clock
// (6.144 MHz) and the word select (48 kHz), and this chip is the slave.
// Two lines come in — line 0 the output and send 1, line 1 send 2 — and
// one line goes out, the effects return. The pins are the base board's
// (docs/pins.md in the KiCad repository): BCLK GPIO38, WS GPIO39, line 0
// GPIO40, line 1 GPIO41, the return GPIO42.
//
// Each I2S controller takes one data line, so the bus is two controllers:
// I2S0 full duplex (line 0 in, the return out) and I2S1 receive only
// (line 1 in), both slave to the same BCLK and WS pins. A frame is four
// 32-bit slots in Philips timing (I2S_TDM_PHILIPS_SLOT_DEFAULT_CONFIG),
// which is tdm_transceiver.sv's: the MSB one bit clock after the word
// select changes, a slot a word, a frame a sample.
//
// One task reads a chunk of frames from each line, hands the sends to the
// effects task, builds the return chunk (the effects' wet and what the USB
// sound card plays, usb_audio.hpp) and writes it; the chunk's output pair
// goes to the sound card on the way. The console's `tdm echo` puts a send,
// the probe words or nothing on the return instead (tdm_slots.hpp).
//
// The return's chunks go straight into the I2S driver's DMA buffers, each
// buffer taken from the driver's interrupt as the bus leaves it, and not
// through i2s_channel_write(), which copies into the same buffers and
// keeps to itself which one. The task has to know: over a storage write
// the return carries the save sound (save_sound_core.hpp), and each buffer
// of the ring holds its own part of that tone's cycle.

#include "tdm_link.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <optional>

#include "driver/i2s_tdm.h"
#include "esp_attr.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#include "console.h"
#include "effects.h"
#include "external_heap.hpp"
#include "save_sound.hpp"
#include "save_sound_core.hpp"
#include "task_priority.h"
#include "tdm_slots.hpp"
#include "usb_audio.hpp"

namespace {

// The bus's pins, on the base board (docs/pins.md, the KiCad repository).
constexpr gpio_num_t bclk_pin   = GPIO_NUM_38; // TDM_BCK
constexpr gpio_num_t ws_pin     = GPIO_NUM_39; // TDM_WS
constexpr gpio_num_t line0_pin  = GPIO_NUM_40; // TDM_APU_D0
constexpr gpio_num_t line1_pin  = GPIO_NUM_41; // TDM_APU_D1
constexpr gpio_num_t return_pin = GPIO_NUM_42; // TDM_ESP_D0

// The bus's rate: the FPGA's word select, half the design's sample rate.
constexpr uint32_t sample_rate_hz = 48000;

// The DMA's grain: a descriptor carries this many frames, and a read or a
// write takes one descriptor's worth (256 bytes). Four of them hold 64
// frames, 1.3 ms of bus, which is one cycle of the save sound.
constexpr int dma_desc_num  = 4;
constexpr int dma_frame_num = 16;
// The USB playback's output latency counts the ring as it is filled.
static_assert((dma_desc_num - 1) * dma_frame_num
              == usb_audio::return_ring_frames);
static_assert(dma_desc_num * dma_frame_num == save_sound::ring_frames,
              "the save sound's cycle is the return's ring");

constexpr size_t chunk_words =
        static_cast<size_t>(tdm::slots_per_frame * dma_frame_num);
constexpr size_t chunk_bytes = chunk_words * sizeof(uint32_t);
using Chunk                  = std::array<uint32_t, chunk_words>;

// A chunk as the USB sound card carries it: a sample a channel a frame.
using UsbChunk = std::array<usb_audio::Sample,
                            static_cast<size_t>(
                                    dma_frame_num *usb_audio::channel_count)>;

// A read or a write waits this long for the bus to move a chunk. The
// bus's own clocks make a chunk take 333 us; a timeout means the FPGA is
// not clocking (its gateware is being loaded, or this is the wrong build).
constexpr uint32_t io_timeout_ms = 1000;

// The return's delay line: up to a second of frames, in the PSRAM (the
// internal RAM has no room for it). The console sets it in ms.
constexpr uint32_t max_delay_ms      = 1000;
constexpr std::size_t delay_capacity = sample_rate_hz / 1000 * max_delay_ms;
constexpr uint32_t frames_per_ms     = sample_rate_hz / 1000;

i2s_chan_handle_t tx_handle  = nullptr;
i2s_chan_handle_t rx0_handle = nullptr;
i2s_chan_handle_t rx1_handle = nullptr;

// A buffer of the return's ring that the bus has been through and the task
// may fill again, and its place in the ring (tdm_slots.hpp, RingOrder).
struct ReturnBuffer {
    uint32_t *words;
    std::optional<std::size_t> place;
};

// The buffers to fill, oldest first, from the return's interrupt to the
// task. It holds one less than the ring: the bus is in the fourth.
QueueHandle_t return_queue = nullptr;

std::unique_ptr<tdm::DelayLine> delay_line;

// The effects run on the second core, off this I2S task: each chunk's
// sends go over `send_queue`, the wet comes back over `wet_queue`, and
// the TDM task places it in a jitter ring `return_lag` chunks ahead, so
// the wet is sample-exact. The reverb ends each of its blocks with one
// long burst, its transforms: the 160-deep queues (in the PSRAM) take the
// sends while it runs, and the 64-chunk ring (21.3 ms) still leaves the
// wet time to arrive before it is due. A chunk is 16 frames at 48 kHz,
// 0.333 ms.
constexpr int return_lag  = 64;
constexpr int queue_depth = 160;

struct SendChunk {
    uint32_t seq;
    int32_t left[2][dma_frame_num];
    int32_t right[2][dma_frame_num];
};

struct WetChunk {
    uint32_t seq;
    int32_t left[dma_frame_num];
    int32_t right[dma_frame_num];
};

QueueHandle_t send_queue = nullptr;
QueueHandle_t wet_queue  = nullptr;
WetChunk return_ring[return_lag];
bool return_ready[return_lag] = {};
uint32_t chunk_seq            = 0; // the TDM task's own count

// What the console reads and writes; the task is the only writer of the
// counters and the words.
struct Status {
    std::atomic<uint32_t> frames{0};
    std::atomic<uint32_t> gaps{0};
    // Counted in the I2S driver's interrupt, a chunk each: what the receive
    // ring of either line dropped because the task had not read it, and the
    // times the return's ring had nothing new to send.
    std::atomic<uint32_t> line0_lost{0};
    std::atomic<uint32_t> line1_lost{0};
    std::atomic<uint32_t> return_dry{0};
    // How many of the return's buffers waited to be filled each time the
    // task came for one, counted by that number, since the console last
    // asked. The buffer it takes is the oldest, and the bus is that many
    // buffers nearer to sending it: with none or one waiting it has the
    // ring's length in hand, with three it is the buffer the bus enters
    // next.
    std::array<std::atomic<uint32_t>, dma_desc_num> return_waiting{};
    std::atomic<uint32_t> wet_misses{0};
    std::atomic<uint32_t> sends_dropped{0};
    std::atomic<tdm::ReturnSource> source{tdm::ReturnSource::effects};
    std::array<std::atomic<uint32_t>, tdm::slots_per_frame * 2> words{};
};

Status status;

// The audio clock's anchor: frames the task has read, and the system time
// the last chunk came in. Extrapolated between chunks from the system timer;
// the task writes the pair and the engine reads it.
portMUX_TYPE audio_clock_mux = portMUX_INITIALIZER_UNLOCKED;
uint64_t audio_anchor_frame  = 0;
int64_t audio_anchor_us      = 0;

// The slots the bus carries: four 32-bit slots a frame, Philips timing.
i2s_tdm_slot_config_t slot_config() {
    constexpr i2s_tdm_slot_mask_t all_slots = static_cast<i2s_tdm_slot_mask_t>(
            I2S_TDM_SLOT0 | I2S_TDM_SLOT1 | I2S_TDM_SLOT2 | I2S_TDM_SLOT3);
    const i2s_tdm_slot_config_t slot = I2S_TDM_PHILIPS_SLOT_DEFAULT_CONFIG(
            I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_STEREO, all_slots);
    return slot;
}

// The clock of a slave: the driver still derives its internal clock,
// bclk_div times the bit clock (6.144 MHz), and needs a source more than
// twice that. A larger division shortens the lag of the return line
// (i2s.rst, TDM note): 18 makes the internal clock 110.6 MHz, which the
// 160 MHz default source is too slow for and PLL_240M fits, and 19 is the
// largest division under its 1.99 limit.
i2s_tdm_clk_config_t clock_config() {
    i2s_tdm_clk_config_t clk = I2S_TDM_CLK_DEFAULT_CONFIG(sample_rate_hz);
    clk.clk_src              = I2S_CLK_SRC_PLL_240M;
    clk.bclk_div             = 18;
    return clk;
}

// One controller's TDM configuration: the bus's slot and clock, the pins
// in and out (I2S_GPIO_UNUSED for the absent direction).
i2s_tdm_config_t bus_config(gpio_num_t dout, gpio_num_t din) {
    i2s_tdm_config_t tdm = {};
    tdm.clk_cfg          = clock_config();
    tdm.slot_cfg         = slot_config();
    tdm.gpio_cfg.mclk    = I2S_GPIO_UNUSED;
    tdm.gpio_cfg.bclk    = bclk_pin;
    tdm.gpio_cfg.ws      = ws_pin;
    tdm.gpio_cfg.dout    = dout;
    tdm.gpio_cfg.din     = din;
    return tdm;
}

// The effects task (core 1): one chunk's sends in, its wet pair out.
void effects_task(void *) {
    SendChunk sc;
    WetChunk wc;
    for (;;) {
        if (xQueueReceive(send_queue, &sc, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        const int32_t *const left[2]  = {sc.left[0], sc.left[1]};
        const int32_t *const right[2] = {sc.right[0], sc.right[1]};
        effects_process_chunk(left, right, wc.left, wc.right, dma_frame_num);
        wc.seq = sc.seq;
        xQueueSend(wet_queue, &wc, portMAX_DELAY);
    }
}

// The I2S driver's word that a receive ring overflowed, in its interrupt:
// a chunk received that the task never read. A ring holds four chunks, so
// it takes the task being kept from its core for more than 1.3 ms; a chunk
// lost on a line is lost to the effects and to the USB sound card alike.
bool IRAM_ATTR count_overflow(i2s_chan_handle_t, i2s_event_data_t *,
                              void *counter) {
    static_cast<std::atomic<uint32_t> *>(counter)->fetch_add(
            1, std::memory_order_relaxed);
    return false;
}

// A line's interrupts watched, one a chunk (tdm_slots.hpp, MissedChunks):
// the chunks no interrupt came for, and the longest time between two since
// the console last asked. Only the line's own interrupt touches `grid`.
struct InterruptWatch {
    tdm::MissedChunks grid{sample_rate_hz, dma_frame_num};
    std::atomic<uint32_t> missed{0};
    std::atomic<uint32_t> longest_gap_us{0};

    // An interrupt. True when it came a chunk's time after the one before.
    bool interrupt() {
        const int64_t gap_us = grid.interrupt(esp_timer_get_time());
        missed.store(grid.missed(), std::memory_order_relaxed);
        if (gap_us > longest_gap_us.load(std::memory_order_relaxed)) {
            longest_gap_us.store(static_cast<uint32_t>(gap_us),
                                 std::memory_order_relaxed);
        }
        return grid.on_time(gap_us);
    }
};

// Line 0, a chunk received, and the return, a chunk sent. A chunk of the
// return that no interrupt came for went out while nothing could refill
// the ring, which then sends what it sent four chunks before.
InterruptWatch line0_watch;
InterruptWatch return_watch;

bool note_line0(i2s_chan_handle_t, i2s_event_data_t *, void *) {
    line0_watch.interrupt();
    return false;
}

// The places of the return's buffers in its ring, read off its interrupts.
tdm::RingOrder<dma_desc_num> return_order;

// The return's interrupt: the bus has left a buffer, which goes to the task
// to be filled again, with its place in the ring. A queue that is full
// means three buffers wait unfilled: the oldest is the one the bus is
// entering now, and it goes round as it was.
//
// The driver queues the same buffers for i2s_channel_write(), which nothing
// calls; its queue stays full and it drops the oldest at each interrupt.
bool note_return(i2s_chan_handle_t, i2s_event_data_t *event, void *) {
    const bool follows = return_watch.interrupt();
    const ReturnBuffer buffer{static_cast<uint32_t *>(event->dma_buf),
                              return_order.sent(event->dma_buf, follows)};
    BaseType_t woken = pdFALSE;
    if (xQueueIsQueueFullFromISR(return_queue)) {
        ReturnBuffer oldest;
        xQueueReceiveFromISR(return_queue, &oldest, &woken);
        status.return_dry.fetch_add(1, std::memory_order_relaxed);
    }
    xQueueSendFromISR(return_queue, &buffer, &woken);
    return woken == pdTRUE;
}

void tdm_task(void *) {
    Chunk line0 = {};
    Chunk line1 = {};
    Chunk back  = {};
    save_sound::Crossfade crossfade{dma_desc_num};
    bool standing         = false;
    uint64_t audio_frames = 0;

    for (;;) {
        size_t got0           = 0;
        size_t got1           = 0;
        const esp_err_t read0 = i2s_channel_read(
                rx0_handle, line0.data(), chunk_bytes, &got0, io_timeout_ms);
        const esp_err_t read1 =
                read0 == ESP_OK && got0 == chunk_bytes
                        ? i2s_channel_read(rx1_handle, line1.data(),
                                           chunk_bytes, &got1, io_timeout_ms)
                        : ESP_FAIL;
        if (read0 != ESP_OK || got0 != chunk_bytes || read1 != ESP_OK
            || got1 != chunk_bytes) {
            status.gaps.fetch_add(1, std::memory_order_relaxed);
            continue;
        }

        // Where this chunk is between the effects and the save sound. The
        // effects stand still while the tone stands: they are sent nothing,
        // nothing is taken from them, and their chunks are not counted, so
        // that they take up where they stopped.
        const save_sound::Crossfade::Chunk fade = crossfade.next(
                save_sound::wanted(), usb_audio::recording(), dma_frame_num);
        const bool fed = fade.feeds();

        // The USB sound card (usb_audio.hpp): the chunk's output pair to
        // the computer first, before the rest of the chunk's work, which is
        // latency in the recording. The pair goes through the gain that has
        // it silent for the whole of the save sound: a storage write is a
        // hole in its stream.
        UsbChunk recorded;
        for (int i = 0; i < dma_frame_num; i++) {
            const size_t frame = static_cast<size_t>(i) * tdm::slots_per_frame;
            const size_t pair =
                    static_cast<size_t>(i) * usb_audio::channel_count;
            const int32_t gain = save_sound::capture_gain(fade.position(i));
            const auto sample  = [gain](uint32_t word) {
                return static_cast<usb_audio::Sample>(save_sound::scaled(
                        usb_audio::sample_of_output(word), gain));
            };
            recorded[pair]     = sample(line1[frame + tdm::capture_left]);
            recorded[pair + 1] = sample(line1[frame + tdm::capture_right]);
        }
        usb_audio::capture(recorded);
        // Any finished wet chunks go into the ring at their sequence. This
        // comes before the chunk's sends leave: the ring has return_lag
        // slots, so this chunk's wet and the wet due now share one, and the
        // effects task can finish a chunk before this one reads its slot.
        WetChunk wc;
        while (xQueueReceive(wet_queue, &wc, 0) == pdTRUE) {
            const size_t slot  = wc.seq % return_lag;
            return_ring[slot]  = wc;
            return_ready[slot] = true;
        }

        // The chunk's sends to the effects task on core 1, through the gain
        // that closes their feed ahead of a storage write.
        if (fed) {
            SendChunk sc;
            sc.seq = chunk_seq;
            for (int i = 0; i < dma_frame_num; i++) {
                const size_t frame =
                        static_cast<size_t>(i) * tdm::slots_per_frame;
                const int32_t feed = save_sound::feed_gain(fade.position(i));
                const auto send    = [feed](uint32_t word) {
                    return save_sound::scaled(static_cast<int32_t>(word), feed);
                };
                sc.left[0][i]  = send(line0[frame + tdm::send1_left]);
                sc.right[0][i] = send(line0[frame + tdm::send1_right]);
                sc.left[1][i]  = send(line1[frame + tdm::send2_left]);
                sc.right[1][i] = send(line1[frame + tdm::send2_right]);
            }
            if (xQueueSend(send_queue, &sc, 0) != pdTRUE) {
                status.sends_dropped.fetch_add(1, std::memory_order_relaxed);
            }
        }

        UsbChunk played;
        const bool have_playback = usb_audio::playback(played);

        const tdm::ReturnSource source =
                status.source.load(std::memory_order_relaxed);
        tdm::build_return(line0, line1, back, source);
        // A wet chunk sent with sequence s is due return_lag chunks later.
        const size_t due    = chunk_seq % return_lag;
        const bool have_wet = fed && chunk_seq >= return_lag
                              && return_ready[due]
                              && return_ring[due].seq == chunk_seq - return_lag;
        if (source == tdm::ReturnSource::effects) {
            if (fed && !have_wet) {
                status.wet_misses.fetch_add(1, std::memory_order_relaxed);
            }
            for (int i = 0; i < dma_frame_num; i++) {
                const size_t frame =
                        static_cast<size_t>(i) * tdm::slots_per_frame;
                int32_t left  = have_wet ? return_ring[due].left[i] : 0;
                int32_t right = have_wet ? return_ring[due].right[i] : 0;
                back[frame + tdm::return_left]  = static_cast<uint32_t>(left);
                back[frame + tdm::return_right] = static_cast<uint32_t>(right);
            }
        } else {
            tdm::delay_return(back, *delay_line);
        }
        // The sound card's playback travels on the return line's other pair,
        // separate from the effects return, so the FPGA adds it after the
        // limiter and the capture pair never carries it.
        for (int i = 0; i < dma_frame_num; i++) {
            const size_t frame = static_cast<size_t>(i) * tdm::slots_per_frame;
            const size_t pair =
                    static_cast<size_t>(i) * usb_audio::channel_count;
            const int32_t left =
                    have_playback ? usb_audio::playback_of_sample(played[pair])
                                  : 0;
            const int32_t right =
                    have_playback
                            ? usb_audio::playback_of_sample(played[pair + 1])
                            : 0;
            back[frame + tdm::playback_left]  = static_cast<uint32_t>(left);
            back[frame + tdm::playback_right] = static_cast<uint32_t>(right);
        }
        if (fed) {
            return_ready[due] = false;
            chunk_seq++;
        }

        status.return_waiting[uxQueueMessagesWaiting(return_queue)].fetch_add(
                1, std::memory_order_relaxed);
        ReturnBuffer buffer;
        if (xQueueReceive(return_queue, &buffer, pdMS_TO_TICKS(io_timeout_ms))
            != pdTRUE) {
            status.gaps.fetch_add(1, std::memory_order_relaxed);
            continue;
        }
        // The return and the save sound, each at its gain. The tone's frame
        // is the buffer's place in the ring and the frame's in the buffer.
        for (int i = 0; i < dma_frame_num; i++) {
            const size_t frame = static_cast<size_t>(i) * tdm::slots_per_frame;
            const int position = fade.position(i);
            const int32_t tone =
                    buffer.place
                            ? save_sound::wave[*buffer.place * dma_frame_num
                                               + static_cast<size_t>(i)]
                            : 0;
            for (const int slot : {tdm::return_left, tdm::return_right}) {
                back[frame + slot] = static_cast<uint32_t>(save_sound::crossed(
                        static_cast<int32_t>(back[frame + slot]), tone,
                        position));
            }
        }
        std::memcpy(buffer.words, back.data(), chunk_bytes);
        crossfade.wrote(buffer.place);
        if (crossfade.standing() != standing) {
            standing = crossfade.standing();
            save_sound::stands(standing);
        }

        // The last frame of the chunk is the one the console shows.
        constexpr size_t last = chunk_words - tdm::slots_per_frame;
        for (int slot = 0; slot < tdm::slots_per_frame; ++slot) {
            status.words[slot].store(line0[last + slot],
                                     std::memory_order_relaxed);
            status.words[tdm::slots_per_frame + slot].store(
                    line1[last + slot], std::memory_order_relaxed);
        }
        status.frames.fetch_add(dma_frame_num, std::memory_order_relaxed);
        audio_frames += static_cast<uint64_t>(dma_frame_num);
        const int64_t anchor_us = esp_timer_get_time();
        portENTER_CRITICAL(&audio_clock_mux);
        audio_anchor_frame = audio_frames;
        audio_anchor_us    = anchor_us;
        portEXIT_CRITICAL(&audio_clock_mux);
    }
}

const char *source_name(tdm::ReturnSource source) {
    switch (source) {
    case tdm::ReturnSource::send1:
        return "send 1";
    case tdm::ReturnSource::send2:
        return "send 2";
    case tdm::ReturnSource::off:
        return "nothing";
    case tdm::ReturnSource::probe:
        return "the probe words (1.0 left, 0.5 right)";
    case tdm::ReturnSource::effects:
        return "the effects";
    }
    return "?";
}

int cmd_tdm(int argc, char **argv) {
    if (argc == 3 && std::strcmp(argv[1], "echo") == 0) {
        if (std::strcmp(argv[2], "effects") == 0) {
            status.source.store(tdm::ReturnSource::effects);
        } else if (std::strcmp(argv[2], "send1") == 0) {
            status.source.store(tdm::ReturnSource::send1);
        } else if (std::strcmp(argv[2], "send2") == 0) {
            status.source.store(tdm::ReturnSource::send2);
        } else if (std::strcmp(argv[2], "off") == 0) {
            status.source.store(tdm::ReturnSource::off);
        } else if (std::strcmp(argv[2], "probe") == 0) {
            status.source.store(tdm::ReturnSource::probe);
        } else {
            std::printf(
                    "usage: tdm [echo effects|send1|send2|off|probe | delay <ms>]\n");
            return 1;
        }
    } else if (argc == 3 && std::strcmp(argv[1], "delay") == 0) {
        char *end     = nullptr;
        const long ms = std::strtol(argv[2], &end, 10);
        if (end == argv[2] || *end != '\0' || ms < 0 || ms > max_delay_ms) {
            std::printf("usage: tdm delay <ms>   (0 to %lu)\n",
                        static_cast<unsigned long>(max_delay_ms));
            return 1;
        }
        delay_line->set_delay(static_cast<std::size_t>(ms) * frames_per_ms);
    } else if (argc != 1) {
        std::printf(
                "usage: tdm [echo effects|send1|send2|off|probe | delay <ms>]\n");
        return 1;
    }

    const unsigned long frames = status.frames.load(std::memory_order_relaxed);
    const unsigned long gaps   = status.gaps.load(std::memory_order_relaxed);
    const unsigned long misses =
            status.wet_misses.load(std::memory_order_relaxed);
    const unsigned long dropped =
            status.sends_dropped.load(std::memory_order_relaxed);
    std::printf(
            "tdm: %lu frames, %lu gaps, %lu wet misses, %lu sends dropped; "
            "the return echoes %s, %lu ms delayed\n",
            frames, gaps, misses, dropped,
            source_name(status.source.load(std::memory_order_relaxed)),
            static_cast<unsigned long>(delay_line->delay() / frames_per_ms));
    const auto count = [](const std::atomic<uint32_t> &value) {
        return static_cast<unsigned long>(
                value.load(std::memory_order_relaxed));
    };
    std::printf("  chunks lost unread: line 0 %lu, line 1 %lu; the return "
                "ran dry %lu times\n",
                count(status.line0_lost), count(status.line1_lost),
                count(status.return_dry));
    const auto waited = [](std::size_t buffers) {
        return static_cast<unsigned long>(
                status.return_waiting[buffers].exchange(
                        0, std::memory_order_relaxed));
    };
    std::printf("  the return's buffers waiting when the task took one, since "
                "this was last asked: none %lu times, one %lu, two %lu, "
                "three %lu\n",
                waited(0), waited(1), waited(2), waited(3));
    const auto longest = [](InterruptWatch &watch) {
        return static_cast<unsigned long>(
                watch.longest_gap_us.exchange(0, std::memory_order_relaxed));
    };
    std::printf("  chunks lost to a late interrupt: line 0 %lu, the return "
                "%lu; the longest time between two interrupts since this "
                "was last asked: %lu us and %lu us\n",
                count(line0_watch.missed), count(return_watch.missed),
                longest(line0_watch), longest(return_watch));
    const auto word = [](int index) {
        return static_cast<unsigned long>(
                status.words[index].load(std::memory_order_relaxed));
    };
    std::printf("  line 0  out L %08lx  send 1 L %08lx  out R %08lx  send 1 "
                "R %08lx\n",
                word(0), word(1), word(2), word(3));
    std::printf("  line 1  send 2 L %08lx  -  send 2 R %08lx  -\n", word(4),
                word(6));
    return 0;
}

void complete_tdm(int argi, const char *prefix, void (*add)(const char *)) {
    static const char *const sources[] = {"effects", "send1", "send2", "off",
                                          "probe"};
    if (argi == 1) {
        if (std::strncmp("echo", prefix, std::strlen(prefix)) == 0) {
            add("echo");
        }
        if (std::strncmp("delay", prefix, std::strlen(prefix)) == 0) {
            add("delay");
        }
    } else if (argi == 2) {
        for (const char *source : sources) {
            if (std::strncmp(source, prefix, std::strlen(prefix)) == 0) {
                add(source);
            }
        }
    }
}

const console_cmd_t tdm_command = {
        "tdm", "[echo effects|send1|send2|off|probe | delay <ms>]",
        "the TDM bus to the FPGA: frames read and the last frame's words; "
        "echo names what the return carries, delay how late it is",
        cmd_tdm, complete_tdm};

} // namespace

extern "C" uint64_t tdm_audio_frames(void) {
    uint64_t anchor_frame = 0;
    int64_t anchor_us     = 0;
    portENTER_CRITICAL(&audio_clock_mux);
    anchor_frame = audio_anchor_frame;
    anchor_us    = audio_anchor_us;
    portEXIT_CRITICAL(&audio_clock_mux);
    if (anchor_us == 0) {
        return anchor_frame;
    }
    const int64_t now_us = esp_timer_get_time();
    if (now_us <= anchor_us) {
        return anchor_frame;
    }
    const uint64_t extra = static_cast<uint64_t>(now_us - anchor_us)
                           * static_cast<uint64_t>(sample_rate_hz) / 1000000;
    return anchor_frame + extra;
}

void tdm_link_init(void) {
    // The delay line lives in the PSRAM, a second's worth of stereo frames.
    {
        ExternalHeap external;
        delay_line = std::make_unique<tdm::DelayLine>(delay_capacity);
    }

    // I2S0: line 0 in and the return out, one controller's two channels
    // that share BCLK and WS in full duplex.
    i2s_chan_config_t chan0 =
            I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_SLAVE);
    chan0.dma_desc_num  = dma_desc_num;
    chan0.dma_frame_num = dma_frame_num;
    ESP_ERROR_CHECK(i2s_new_channel(&chan0, &tx_handle, &rx0_handle));
    const i2s_tdm_config_t line0 = bus_config(return_pin, line0_pin);
    ESP_ERROR_CHECK(i2s_channel_init_tdm_mode(tx_handle, &line0));
    ESP_ERROR_CHECK(i2s_channel_init_tdm_mode(rx0_handle, &line0));

    // I2S1: line 1 in on the same BCLK and WS.
    i2s_chan_config_t chan1 =
            I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_1, I2S_ROLE_SLAVE);
    chan1.dma_desc_num  = dma_desc_num;
    chan1.dma_frame_num = dma_frame_num;
    ESP_ERROR_CHECK(i2s_new_channel(&chan1, nullptr, &rx1_handle));
    const i2s_tdm_config_t line1 = bus_config(I2S_GPIO_UNUSED, line1_pin);
    ESP_ERROR_CHECK(i2s_channel_init_tdm_mode(rx1_handle, &line1));

    i2s_event_callbacks_t receive_overflow = {};
    receive_overflow.on_recv_q_ovf         = count_overflow;
    ESP_ERROR_CHECK(i2s_channel_register_event_callback(
            rx1_handle, &receive_overflow, &status.line1_lost));
    receive_overflow.on_recv = note_line0;
    ESP_ERROR_CHECK(i2s_channel_register_event_callback(
            rx0_handle, &receive_overflow, &status.line0_lost));
    return_queue = xQueueCreate(dma_desc_num - 1, sizeof(ReturnBuffer));
    if (return_queue == nullptr) {
        ESP_ERROR_CHECK(ESP_ERR_NO_MEM);
    }
    i2s_event_callbacks_t sent = {};
    sent.on_sent               = note_return;
    ESP_ERROR_CHECK(
            i2s_channel_register_event_callback(tx_handle, &sent, nullptr));

    // The return starts as silence: the driver's buffers are made zeroed.
    ESP_ERROR_CHECK(i2s_channel_enable(tx_handle));
    ESP_ERROR_CHECK(i2s_channel_enable(rx0_handle));
    ESP_ERROR_CHECK(i2s_channel_enable(rx1_handle));

    send_queue = xQueueCreateWithCaps(queue_depth, sizeof(SendChunk),
                                      MALLOC_CAP_SPIRAM);
    wet_queue  = xQueueCreateWithCaps(queue_depth, sizeof(WetChunk),
                                      MALLOC_CAP_SPIRAM);
    if (send_queue == nullptr || wet_queue == nullptr) {
        ESP_ERROR_CHECK(ESP_ERR_NO_MEM);
    }
    console_register(&tdm_command);
    // The bus task on core 0; the effects (and the reverb's FFT blocks) on
    // core 1, so the I2S feed is never held up by them.
    // The bus task and the effects task are the audio path, the hardest
    // deadlines the firmware has (task_priority.h): nothing that can wait
    // runs ahead of the bus on core 0, and the effects task has core 1 to
    // itself.
    if (xTaskCreatePinnedToCore(tdm_task, "tdm_link", 6144, nullptr,
                                TASK_PRIORITY_AUDIO_BUS, nullptr, 0)
        != pdPASS) {
        ESP_ERROR_CHECK(ESP_ERR_NO_MEM);
    }
    if (xTaskCreatePinnedToCore(effects_task, "effects", 6144, nullptr,
                                TASK_PRIORITY_EFFECTS, nullptr, 1)
        != pdPASS) {
        ESP_ERROR_CHECK(ESP_ERR_NO_MEM);
    }
    save_sound::listen();
}
