// usb_audio.hpp — the synth as a USB sound card (USB-OTG, TinyUSB)
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// The audio function of the USB device (usb_device.hpp): a stereo sound
// card, 16 bits at 48 kHz each way. What the computer records is the
// synth's output, the pair the TDM bus carries; what it plays joins the
// effects return on its way back to the FPGA, and so the mix at the master
// limiter's input. The TDM task (tdm_link.cpp) is the one caller of both:
// the bus's clock is the audio's.

#pragma once

#include <span>

#include "usb_audio_core.hpp"

namespace usb_audio {

// Register the console's `usbaudio`. Call once, before the device stack.
void init();

// Whether the computer has the capture stream open: someone may be
// recording the synth.
bool recording();

// A chunk of the synth's output for the computer: whole frames, left then
// right. Goes nowhere while nobody is recording.
void capture(std::span<const Sample> frames);

// A chunk of what the computer plays: whole frames, left then right. False,
// and `frames` untouched, when there is nothing to play in this chunk.
bool playback(std::span<Sample> frames);

} // namespace usb_audio
