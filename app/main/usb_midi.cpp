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

#include "tusb.h"

#include "event_bus.h"
#include "midi_parser.h"
#include "midi_sysex.h"
#include "midi_clock.h"

namespace {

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
    tud_midi_stream_write(0, bytes, length);
}
