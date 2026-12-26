// usb_midi.cpp — the synth as a USB MIDI device (see usb_midi.h)
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// The MIDI function of the USB device (usb_device.cpp): bulk OUT for the
// host's bytes, bulk IN for the synth's.
//
// The input side keeps a parser instance of its own (midi_parser.h): running
// status belongs to a stream, and the silence rules of the DIN inputs do not
// belong here at all — a USB stream has no Active Sensing to send, and a
// message cannot be cut in half across a packet boundary, so nothing resets
// this parser but the start of the firmware.
//
// The output side is the same queue the BLE surface reads (midi_out.cpp):
// parameter feedback, never what arrived.

#include "usb_midi.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "tusb.h"

#include "event_bus.h"
#include "midi_parser.h"
#include "midi_sysex.h"
#include "midi_clock.h"

namespace {

// ── The outgoing stream ────────────────────────────────────────────
// How long a message waits for room in the FIFO before the host is taken
// not to read, and whether it read the last time. A port that no program
// has open is not read, and the outputs' task serves the other surfaces
// too: it does not wait for every message to such a host.
constexpr int host_wait_ms = 20;
bool s_host_reads          = true;

// ── The incoming stream ────────────────────────────────────────────
midi_parser_t s_parser;

void publish_message(const midi_message_t *message, void *user) {
    (void) user;
    evt_t evt  = {};
    evt.kind   = EVT_MIDI;
    evt.source = MIDI_SOURCE_USB;
    evt.midi   = *message;
    event_bus_publish(&evt);
}

void publish_sysex(const uint8_t *payload, uint8_t length, void *user) {
    (void) user;
    midi_sysex_received(payload, length, MIDI_SOURCE_USB);
}

} // namespace

// ── TinyUSB callbacks ──────────────────────────────────────────────
extern "C" void tud_midi_rx_cb(uint8_t itf) {
    (void) itf;
    std::array<uint8_t, 64> bytes;
    while (tud_midi_available() > 0) {
        const uint32_t got = tud_midi_stream_read(bytes.data(), bytes.size());
        if (got == 0) {
            break;
        }
        for (const uint8_t byte : std::span(bytes).first(got)) {
            midi_parser_feed(&s_parser, byte);
        }
    }
}

// ── The API ────────────────────────────────────────────────────────
void usb_midi_init(void) {
    midi_parser_init(&s_parser, publish_message, nullptr);
    midi_parser_on_sysex(&s_parser, publish_sysex);
    midi_parser_on_realtime(&s_parser, midi_clock_realtime);
}

bool usb_midi_connected(void) {
    return tud_midi_mounted();
}

void usb_midi_send(const uint8_t *bytes, size_t length) {
    if (length == 0 || !tud_midi_mounted()) {
        return;
    }
    // TinyUSB's FIFO to the host is 64 bytes (CFG_TUD_MIDI_TX_BUFSIZE):
    // sixteen packets of three MIDI bytes each. Its write takes what there
    // is room for and keeps its place in the message, so the rest is
    // written again when the host has taken some.
    size_t written         = tud_midi_stream_write(0, bytes, length);
    const TickType_t began = xTaskGetTickCount();
    while (written < length && s_host_reads && tud_midi_mounted()) {
        if (xTaskGetTickCount() - began >= pdMS_TO_TICKS(host_wait_ms)) {
            s_host_reads = false;
            break;
        }
        vTaskDelay(1);
        written += tud_midi_stream_write(0, bytes + written, length - written);
    }
    if (written == length) {
        s_host_reads = true;
    }
}
