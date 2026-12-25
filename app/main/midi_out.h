// midi_out.h — the synth's MIDI outputs: parameter feedback to the surfaces
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// What goes out is the synth's own state as the CCs of docs/midi_schema.md
// (the whole preset on a Program Change or a console load, a changed
// parameter as it changes), never what arrived: no notes, no THRU. A message
// is queued with the source it came from, and each output skips the
// messages from its own source, so a surface never hears itself and no loop
// forms. Producers never block: a full queue drops the message and counts it.
// The queue holds a whole state sync, which is queued in one go: every
// part's preset and the effects scene (voice_alloc.cpp checks the count).
//
// Outputs today: MIDI over BLE, as notifications on the MIDI characteristic
// (ble_midi.c frames nothing; this module does, see midi_out.cpp); the USB
// MIDI port (usb_midi.h); and the MIDI port over a WebSocket, each of whose
// connections is a source of its own (websocket_midi.hpp). UART0's TX pin
// is free for a wired MIDI OUT when the board has the driver; it joins as
// one more output on the same queue.
#pragma once

#include <stdint.h>

#include "midi_parser.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MIDI_OUT_QUEUE_LENGTH 1024

// The queue and the task. Before anything publishes.
void midi_out_init(void);

// Queue one message for every output but the one `except` came through (a
// midi_source_t; MIDI_SOURCE_INTERNAL excepts none).
void midi_out_send(const midi_message_t *message, uint8_t except);
void midi_out_send_sysex(const uint8_t *bytes, uint8_t length, uint8_t except);

#ifdef __cplusplus
}
#endif
