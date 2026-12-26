// http_server.hpp — the synth's HTTP server
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// A browser on the computer at the other end of the USB cable reaches the
// synth at http://10.98.76.54/ (usb_network.hpp). The server gives it the
// files of the storage's Web folder (docs/storage_format.md), whose
// index.html is the control panel, and offers the synth's MIDI port over a
// WebSocket at /midi (websocket_midi.hpp), which is what the panel speaks.
#pragma once

namespace http_server {

// Start the server. Call once, after the network stack is up and the
// storage is mounted.
void init();

} // namespace http_server
