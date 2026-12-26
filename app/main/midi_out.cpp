// midi_out.cpp — the synth's MIDI outputs (see midi_out.h)
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// One queue, one task at priority 3: below the MIDI inputs and the voices,
// so feedback never delays a note, above the console. The task drains the
// queue into MIDI 1.0 over BLE packets (the MMA / Bluetooth SIG
// specification): a header byte carrying the high six bits of a 13-bit
// millisecond timestamp, then for every message a timestamp byte with the
// low seven bits and the message's bytes, status first (running status is
// not used: a surface that joins mid-stream reads the first message). As
// many messages as the negotiated MTU holds go in one notification, so a
// preset dump of sixty CCs is two or three packets rather than sixty
// connection intervals.

#include "midi_out.h"

#include <algorithm>
#include <array>
#include <cinttypes>
#include <cstdint>
#include <span>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#include "ble_midi.h"
#include "usb_midi.h"
#include "event_bus.h"
#include "task_priority.h"
#include "websocket_midi.hpp"

namespace {

constexpr const char *tag = "midi_out";

constexpr int task_stack = 3072;

// A notification that fails for want of buffers is retried this often, for
// this long, before the packet is dropped.
constexpr int retry_ms    = 5;
constexpr int retry_limit = 40;

// A SysEx frame of the synth's own is a few bytes and travels in the queue.
// A longer one (a File Dump packet) is a block in the PSRAM that travels
// by its address, and the task frees it when it has gone.
struct Outgoing {
    midi_message_t message;
    midi_recipients_t recipients;
    bool sysex; // a complete F0..F7 frame, in raw or at long_frame
    uint16_t frame_length;
    std::array<uint8_t, 16> raw;
    uint8_t *long_frame; // null when raw holds the frame
};

constexpr size_t frame_max = 1 + MIDI_SYSEX_MAX + 1;

std::span<const uint8_t> frame_of(const Outgoing &outgoing) {
    return std::span(outgoing.long_frame ? outgoing.long_frame
                                         : outgoing.raw.data(),
                     outgoing.frame_length);
}

QueueHandle_t s_queue;
uint32_t s_dropped; // queue full at the producer, or the link never took it

// ---- the BLE MIDI packet ---------------------------------------------------------------------------

class BlePacket {
public:
    void begin(size_t capacity) {
        capacity_ = capacity < sizeof buffer_ ? capacity : sizeof buffer_;
        length_   = 0;
        if (capacity_ >= 1) {
            buffer_[length_++] =
                    static_cast<uint8_t>(0x80 | ((now_ms() >> 7) & 0x3F));
        }
    }

    // False when the message does not fit; the packet is then sent and begun again.
    bool add(const midi_message_t &m) {
        const size_t needed = 2 + m.len; // timestamp, status, data
        if (length_ + needed > capacity_) {
            return false;
        }
        buffer_[length_++] = static_cast<uint8_t>(0x80 | (now_ms() & 0x7F));
        buffer_[length_++] = m.status;
        for (int i = 0; i < m.len; ++i) {
            buffer_[length_++] = m.data[i];
        }
        return true;
    }

    // A complete SysEx frame, F0 to F7. Both are status bytes, so each has
    // a timestamp before it (the specification's section 8, rules 1 and
    // 7): a receiver drops a frame whose F7 has none.
    bool add_raw(const uint8_t *bytes, size_t n) {
        if (n < 2 || length_ + n + 2 > capacity_) {
            return false;
        }
        const uint8_t stamp = static_cast<uint8_t>(0x80 | (now_ms() & 0x7F));
        buffer_[length_++]  = stamp;
        for (size_t i = 0; i + 1 < n; ++i) {
            buffer_[length_++] = bytes[i];
        }
        buffer_[length_++] = stamp;
        buffer_[length_++] = bytes[n - 1];
        return true;
    }

    bool holds_messages() const {
        return length_ > 1;
    }
    const uint8_t *bytes() const {
        return buffer_;
    }
    size_t length() const {
        return length_;
    }

private:
    static uint16_t now_ms() {
        return static_cast<uint16_t>((esp_timer_get_time() / 1000) & 0x1FFF);
    }

    uint8_t buffer_[517]; // the largest MTU the peripheral offers
    size_t capacity_ = 0;
    size_t length_   = 0;
};

// Send a packet, waiting out a buffer shortage; false when the link never took it.
bool notify(const BlePacket &packet) {
    for (int attempt = 0; attempt < retry_limit; ++attempt) {
        if (ble_midi_notify(packet.bytes(), packet.length())) {
            return true;
        }
        if (!ble_midi_can_notify()) {
            return false; // the central left meanwhile
        }
        vTaskDelay(pdMS_TO_TICKS(retry_ms));
    }
    return false;
}

// ---- the task -----------------------------------------------------------------------------------------

// A message as the bytes a wire carries: a SysEx frame whole, or the status
// byte and its data, which `scratch` then holds.
std::span<const uint8_t> wire_bytes(const Outgoing &outgoing,
                                    std::array<uint8_t, 3> &scratch) {
    if (outgoing.sysex) {
        return frame_of(outgoing);
    }
    scratch = {outgoing.message.status, outgoing.message.data[0],
               outgoing.message.data[1]};
    return std::span(scratch).first(1u + outgoing.message.len);
}

// The wired surfaces take each message as it is, with no timestamp framing:
// the USB MIDI port, and the WebSocket port, which works out which of its
// connections the message is for.
void send_wired(const Outgoing &outgoing) {
    std::array<uint8_t, 3> scratch;
    const std::span<const uint8_t> bytes = wire_bytes(outgoing, scratch);
    if (midi_out_reaches(outgoing.recipients, MIDI_SOURCE_USB)
        && usb_midi_connected()) {
        usb_midi_send(bytes.data(), bytes.size());
    }
    websocket_midi::send(bytes, outgoing.recipients);
}

// Sends what the packet holds, if anything, and begins the next.
void flush(BlePacket &packet) {
    if (packet.holds_messages() && !notify(packet)) {
        ++s_dropped;
    }
    packet.begin(ble_midi_packet_max());
}

void midi_out_task(void *) {
    Outgoing item{};
    BlePacket packet;
    while (true) {
        if (xQueueReceive(s_queue, &item, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        // Everything queued goes into as few packets as fit, a SysEx frame
        // in a packet of its own. Without a subscribed central the messages
        // are consumed and nothing is sent: nobody is listening, which is
        // not a loss.
        const bool ble = ble_midi_can_notify();
        packet.begin(ble_midi_packet_max());
        bool more = true;
        while (more) {
            send_wired(item);
            if (ble && midi_out_reaches(item.recipients, MIDI_SOURCE_BLE)) {
                if (item.sysex) {
                    const std::span<const uint8_t> frame = frame_of(item);
                    flush(packet);
                    if (!packet.add_raw(frame.data(), frame.size())) {
                        ++s_dropped;
                    }
                    flush(packet);
                } else if (!packet.add(item.message)) {
                    flush(packet);
                    packet.add(item.message);
                }
            }
            heap_caps_free(item.long_frame);
            more = xQueueReceive(s_queue, &item, 0) == pdTRUE;
        }
        flush(packet);
        if (s_dropped) {
            ESP_LOGW(tag, "%" PRIu32 " messages dropped", s_dropped);
            s_dropped = 0;
        }
    }
}

} // namespace

void midi_out_init(void) {
    // In the PSRAM: read and written by tasks alone, one message after
    // the other.
    s_queue = xQueueCreateWithCaps(MIDI_OUT_QUEUE_LENGTH, sizeof(Outgoing),
                                   MALLOC_CAP_SPIRAM);
    if (s_queue == nullptr) {
        ESP_LOGE(tag, "failed to create the queue");
        return;
    }
    if (xTaskCreatePinnedToCore(midi_out_task, "midi_out", task_stack, nullptr,
                                TASK_PRIORITY_MIDI_OUT, nullptr, 0)
        != pdPASS) {
        ESP_LOGE(tag, "failed to create the task");
    }
}

void midi_out_send_sysex(const uint8_t *bytes, size_t length,
                         midi_recipients_t recipients) {
    Outgoing item{};
    if (s_queue == nullptr || length == 0 || length > frame_max) {
        return;
    }
    item.recipients   = recipients;
    item.sysex        = true;
    item.frame_length = static_cast<uint16_t>(length);
    uint8_t *frame    = item.raw.data();
    if (length > item.raw.size()) {
        item.long_frame = static_cast<uint8_t *>(
                heap_caps_malloc(length, MALLOC_CAP_SPIRAM));
        if (item.long_frame == nullptr) {
            ++s_dropped;
            return;
        }
        frame = item.long_frame;
    }
    std::copy_n(bytes, length, frame);
    if (xQueueSend(s_queue, &item, 0) != pdTRUE) {
        heap_caps_free(item.long_frame);
        ++s_dropped;
    }
}

void midi_out_send(const midi_message_t *message,
                   midi_recipients_t recipients) {
    if (s_queue == nullptr) {
        return;
    }
    Outgoing item{};
    item.message    = *message;
    item.recipients = recipients;
    if (xQueueSend(s_queue, &item, 0) != pdTRUE) {
        ++s_dropped; // never block a producer
    }
}
