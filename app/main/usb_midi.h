// usb_midi.h — the synth as a USB MIDI device (USB-OTG, TinyUSB)
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// The MIDI 1.0 function of the USB device on the socket marked USB
// (usb_device.hpp): the computer is the host, the synth the device. Bytes
// from the host are parsed and published on the event bus as
// MIDI_SOURCE_USB; the synth's own parameter feedback goes back on the same
// cable, which is what makes a preset read-back observable where the request
// was made.

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Make the parser of the host's bytes ready. Call once, after the event bus
// exists and before the USB device is installed.
void usb_midi_init(void);

// The host has the device configured: writes go out, reads come in.
bool usb_midi_connected(void);

// Write one whole MIDI message to the host: a status byte and its data
// bytes, or a SysEx frame. A message longer than the port's FIFO goes in as
// the host takes what is there, so the caller, the MIDI outputs' task,
// waits for a host that reads. A host that does not is waited for once, and
// loses what does not fit until it reads again.
void usb_midi_send(const uint8_t *bytes, size_t length);

#ifdef __cplusplus
}
#endif
