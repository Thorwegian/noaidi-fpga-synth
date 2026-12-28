// usb_device.hpp — the synth as a USB device (USB-OTG, TinyUSB)
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// One device on the chip's USB-OTG controller, the socket marked USB, with
// three functions a computer sees side by side: a MIDI 1.0 port
// (usb_midi.h), a network adapter (usb_network.hpp) and a stereo sound card
// (usb_audio.hpp). This module is the USB side of the three: the
// descriptors, the device stack, and the network function's frames in and
// out.
#pragma once

#include <cstdint>
#include <span>

namespace usb_device {

// The configuration's interfaces, by the numbers the computer names them
// with.
enum Interface : uint8_t {
    interface_midi_control = 0,
    interface_midi_streaming,
    interface_network_control,
    interface_network_data,
    interface_audio_control,
    interface_audio_playback,
    interface_audio_capture,
    interface_count,
};

// The clock source entity in the audio control interface.
inline constexpr uint8_t audio_clock_entity = 5;

// Install the device stack and attach to the bus. Call once, after the MIDI
// parser and the network interface exist: the host's first bytes go to them.
void init();

// Send one Ethernet frame to the computer. False when the frame did not go
// out: no computer attached, or it did not take the frame in time. Called
// by one task at a time.
bool send_frame(std::span<const uint8_t> frame);

} // namespace usb_device
