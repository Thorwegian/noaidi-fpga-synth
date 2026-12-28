// midi_sysex.h — the synth's own SysEx frames (docs/midi_schema.md "SysEx")
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// Frame: F0 7D 4E 4F <op> <payload…> F7 — 7D the educational manufacturer
// ID, "NO" the device signature. Every MIDI input hands each complete frame
// here with its source. A message of MIDI's File Dump goes on to
// file_dump.hpp; any other frame that is not ours is dropped.
//
// Ops implemented:
//   0x10  state request — the synth sends the whole preset as CCs to every
//         output (parameter feedback; a surface that joins asks)
//   0x20  effect select — send (1 or 2), effect number (0 off, 1 delay,
//         2 reverb, 3 chorus); loads the effect's defaults, so the whole
//         effects scene then goes to every output, the asking one too
//   0x21  effect parameter — send (1 or 2), parameter (0..7), value
//         (0..127); sent on to every other output
//   0x30  test tone — 1 on, 0 off: the gateware's sine in place of both
//         outputs. It belongs to no part, so no CC carries it
//   0x31  playback buffer — the frames the USB sound card's playback holds
//         (usb_audio.hpp), two septets. From the synth the frame goes on
//         with the smallest and the largest size, two septets each, the
//         step between sizes, and the output latency the size gives in
//         microseconds, two septets; sent to every output, and stored in
//         system.toml
//   0x40, 0x42  the banks request and the programs request, which go on to
//         library.hpp; it answers with 0x41, 0x43 and 0x44
//   0x60  meters — 1 asks for the synth's meters, 0 ends it: a surface is
//         sent a meter only while it has asked
//   0x61  limiter — the gain the master limiter applies, linear, unity
//         0x40000, three septets: to a surface when it asks and at each
//         reading that differs from the last (limiter_meter_core.hpp)
// The raw ops of the schema's table are not implemented.
#pragma once

#include <stdint.h>

#include "midi_out.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MIDI_SYSEX_OP_STATE_REQUEST   0x10
#define MIDI_SYSEX_OP_EFFECT_SELECT   0x20
#define MIDI_SYSEX_OP_EFFECT_PARAM    0x21
#define MIDI_SYSEX_OP_TEST_TONE       0x30
#define MIDI_SYSEX_OP_PLAYBACK_BUFFER 0x31
#define MIDI_SYSEX_OP_METERS          0x60
#define MIDI_SYSEX_OP_LIMITER         0x61

// A complete SysEx frame's payload (the bytes between F0 and F7), from the
// source it came through (midi_source_t).
void midi_sysex_received(const uint8_t *payload, uint8_t length,
                         uint8_t source);

// What belongs to no part, and so to no CC, as the frames that set it, to
// their recipients (midi_out.h): their part of a state response, which is
// for the surface that asked, and what the surfaces are told when one of
// them, or the console, changes it. The effects scene is each send's effect
// and then its parameters.
void midi_sysex_send_effects(midi_recipients_t recipients);
void midi_sysex_send_test_tone(midi_recipients_t recipients);
void midi_sysex_send_playback_buffer(midi_recipients_t recipients);

// The gain the master limiter applies (limiter_meter_core.hpp) has
// changed: the surfaces that asked for the meters are told.
void midi_sysex_limiter(uint32_t gain);

// The surface on `source` is gone (a panel's connection closed): what it
// asked to be sent goes with it, so that the next surface there starts
// with nothing asked.
void midi_sysex_forget(uint8_t source);

#ifdef __cplusplus
}
#endif
