// midi_out.h — the synth's MIDI outputs: parameter feedback to the surfaces
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// What goes out is the synth's own state as the CCs of docs/midi_schema.md
// (the whole preset on a Program Change or a console load, a changed
// parameter as it changes), and to the panels the notes it is played, which
// their channel strips show. A message is queued with who it is for
// (midi_recipients_t): a change of state for every output but its source's,
// so a surface never hears itself and no loop forms; a reply for the output
// of the surface that asked, alone; a note for the panels but its source.
// Producers never block: a full queue drops the message and counts it.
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

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "event_bus.h"
#include "midi_parser.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MIDI_OUT_QUEUE_LENGTH 1024

// The queue and the task. Before anything publishes.
void midi_out_init(void);

// Who a message is for, by a source (a midi_source_t): every output but
// that source's, or that source's output alone; and of those, when `panels`
// is set, the panels alone (the connections of the WebSocket port).
typedef struct {
    uint8_t source;
    bool alone;
    bool panels;
} midi_recipients_t;

// A change of state, which came through `source`: for every other output.
// MIDI_SOURCE_INTERNAL, the firmware's own, leaves none out.
static inline midi_recipients_t midi_out_all_but(uint8_t source) {
    const midi_recipients_t recipients = {source, false, false};
    return recipients;
}

// A reply to what the surface on `source` asked: for its output alone. The
// others did not ask.
static inline midi_recipients_t midi_out_only(uint8_t source) {
    const midi_recipients_t recipients = {source, true, false};
    return recipients;
}

// What was played through `source`, a note: for every panel but the one it
// came from. The panel's port is the synth's own to fill; the other outputs
// are sent no note.
static inline midi_recipients_t midi_out_panels_but(uint8_t source) {
    const midi_recipients_t recipients = {source, false, true};
    return recipients;
}

// Whether the output of `output`'s surface is among them.
static inline bool midi_out_reaches(midi_recipients_t recipients,
                                    uint8_t output) {
    if (recipients.panels
        && (output < MIDI_SOURCE_WEBSOCKET
            || output > MIDI_SOURCE_WEBSOCKET_LAST)) {
        return false;
    }
    return recipients.alone ? recipients.source == output
                            : recipients.source != output;
}

// Queue one message for its recipients.
void midi_out_send(const midi_message_t *message, midi_recipients_t recipients);
// A complete SysEx frame, F0 to F7, of MIDI_SYSEX_MAX bytes between the
// two at the most.
void midi_out_send_sysex(const uint8_t *bytes, size_t length,
                         midi_recipients_t recipients);

#ifdef __cplusplus
}
#endif
