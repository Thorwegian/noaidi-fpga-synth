// websocket_midi.hpp — the synth's MIDI port over a WebSocket
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// A page that the synth itself serves cannot use the browser's Web MIDI: it
// is for secure contexts only, and http://10.98.76.54/ is not one. So the
// synth offers the same port at ws://10.98.76.54/midi (http_server.hpp).
//
// A binary frame carries whole MIDI 1.0 messages end to end, each with its
// status byte: the bytes Web MIDI's send() takes and its midimessage event
// gives, so a panel written for the one runs on the other. A frame stands
// alone: no running status and no half message crosses from one to the
// next. Frames of text carry nothing and are ignored.
//
// To the firmware each connection is a MIDI port like the others: what it
// sends is parsed and published under a source of its own (event_bus.h),
// and the synth's parameter feedback (midi_out.h) goes to every connection
// but the one a change came through, so two panels follow each other. A
// panel asks for the whole state as any surface does, with the SysEx state
// request (docs/midi_schema.md).
//
// What leaves for a connection gathers until the next tick and goes as one
// frame, so a whole state sync is a few frames, not a frame a controller.
// The port sets no slower pace: a surface limits what its own knobs and
// faders send, and the panel's page sends at most fifty frames a second.
#pragma once

#include <cstdint>
#include <span>

#include "esp_http_server.h"

#include "midi_out.h"

namespace websocket_midi {

// Offer the port on the HTTP server, at /midi. Call once.
void init(httpd_handle_t server);

// One whole MIDI message for the connections among its recipients
// (midi_out.h): every one but the one it came through, or the one that
// asked. For the MIDI outputs' task (midi_out.cpp); nothing happens before
// init().
void send(std::span<const uint8_t> message, midi_recipients_t recipients);

} // namespace websocket_midi
