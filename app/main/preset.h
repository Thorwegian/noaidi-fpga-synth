// preset.h — a preset, in RAM
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// The sound of a channel: the CC handlers set its fields (cc_map.cpp) on
// the sound engine's tree, whose channels hold one each (sound_engine.hpp),
// and the engine makes the CSP's words of them. A stored
// preset is a file in the format of docs/storage_format.md, and this struct
// is that file in memory: the same tables, the same keys, and every number a
// float in the file's unit (seconds, Hz, semitones, percent, dB, Q). A key
// that holds a name is an enumeration. Each key's range is preset_units.hpp's.

#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PRESET_NUM_OSC   2
#define PRESET_NUM_LFO   2
#define PRESET_NUM_SENDS 2

// ── [voice] ─────────────────────────────────────────────────────────
// How the two oscillators sit on a voice's eight partials (control_map.md
// decision 2). Unison is a structure, whatever the waveform.
typedef enum {
    VOICE_2_PLAIN = 0, // osc 1 and osc 2, a partial each
    VOICE_7_PLUS_1,    // osc 1 in unison on seven partials, osc 2 on one
    VOICE_4_PLUS_4,    // both oscillators in unison on four partials
} voice_struct_t;

typedef struct {
    voice_struct_t structure;
    float osc_mix;       // percent: −100 is osc 1 alone, +100 osc 2 alone
    float unison_detune; // semitones between neighbours of a unison group
    float unison_stereo; // percent: how far a unison group spreads in stereo
} preset_voice_t;

// ── [[osc]] ─────────────────────────────────────────────────────────
typedef enum { // the mode word's waveform field
    WAVE_SAW = 0,
    WAVE_PULSE,
    WAVE_TRI,
    WAVE_SINE,  // the full-wave table in block RAM
    WAVE_NOISE, // white, from the gateware's shared generator; an
                // oscillator's alone (an LFO's shape stops at the sine)
} waveform_t;

typedef struct {
    waveform_t wave;
    float tune;        // semitones from the note; the coarse and fine CCs
                       // both edit it
    float pulse_width; // percent of the cycle the pulse is high
} osc_t;

// ── [filter] ────────────────────────────────────────────────────────
typedef enum {
    FILTER_LOWPASS = 0,
    FILTER_BANDPASS,
    FILTER_HIGHPASS,
} filter_type_t;

typedef struct {
    filter_type_t type;
    float slope;     // dB/octave: 12 or 24
    float cutoff;    // Hz, for MIDI note 60 with no tune and no modulation
    float resonance; // Q; +infinity self-oscillates
    float key_track; // percent: how far the cutoff follows the note and bend
} filter_t;

// ── [amp_env] and [mod_env] ─────────────────────────────────────────
typedef struct {
    float attack;   // seconds, zero to full scale
    float sustain;  // dB, relative to the peak
    float decay;    // seconds, for 60 dB of the way to the sustain
    float release;  // seconds, for a fall of 60 dB
    float velocity; // percent: how far a soft note scales the amount
} amp_env_t;

typedef struct {
    float attack;   // seconds, as the amp envelope's
    float sustain;  // percent of the depth
    float decay;    // seconds
    float release;  // seconds
    float velocity; // percent
    float depth;    // semitones of cutoff, signed
    float pitch;    // semitones of pitch, signed
} mod_env_t;

// ── [[lfo]] ─────────────────────────────────────────────────────────
// What an LFO moves. Both LFOs take any of them.
typedef enum {
    LFO_DEST_DUTY = 0,  // the pulse width of both oscillators
    LFO_DEST_PITCH_2,   // the pitch of oscillator 2 alone
    LFO_DEST_PITCH,     // the pitch of both oscillators
    LFO_DEST_CUTOFF,    // the filter's cutoff
    LFO_DEST_AMPLITUDE, // the note's level
} lfo_dest_t;

typedef struct {
    waveform_t shape; // saw, pulse, triangle or sine
    float rate;       // Hz
    lfo_dest_t destination;
    float depth; // the destination's unit, peak: percentage points of pulse
                 // width, semitones of pitch or of cutoff, percent of the
                 // level
    float delay; // seconds from a note-on until the full depth on that note
} lfo_t;

// ── [wheel] ─────────────────────────────────────────────────────────
// What the modulation wheel moves: one of these, by the amount at the
// wheel's top, on top of what the preset has there.
typedef enum {
    WHEEL_DEST_LFO1_DEPTH = 0, // LFO 1's depth, onto whatever LFO 1 moves
    WHEEL_DEST_LFO2_DEPTH,     // LFO 2's depth, likewise
    WHEEL_DEST_CUTOFF,         // the filter's cutoff
    WHEEL_DEST_PITCH_2,        // the pitch of oscillator 2 alone
} wheel_dest_t;

typedef struct {
    wheel_dest_t destination;
    float amount; // what the wheel's top adds, in the destination's unit: an
                  // LFO's depth in that LFO's destination's unit, semitones
                  // of cutoff or of pitch
} wheel_t;

// ── [part] ──────────────────────────────────────────────────────────
// How the part plays the keys: Poly is the voice pool, Legato and Mono are
// one voice (Legato holds the envelopes over overlapping keys, Mono
// restarts them on every key), and the glide slides the pitch in the mono
// modes.
typedef enum {
    PLAY_POLY = 0,
    PLAY_LEGATO,
    PLAY_MONO,
} play_mode_t;

// What the sound asks of the part that plays it. The part's level in the
// mix, its pan and its effects sends are not here: they are the channel's
// (channel_strip.hpp).
typedef struct {
    // The sound's own level, set by whoever makes the preset: dB, −infinity
    // is off. It adds to the channel's volume, and with both at 0 a partial
    // is at its full scale, so that one oscillator alone reaches 0 dBFS. A
    // sound of many partials is turned down by its gain.
    float gain;
    float bend_range; // semitones the pitch wheel reaches, whole
    play_mode_t mode;
    // Seconds to come within a thousandth of the interval; 0 is off.
    float glide;
    // True: glide only when a key arrives while another is held.
    bool glide_auto;
} preset_part_t;

// ── The preset ──────────────────────────────────────────────────────
typedef struct preset_s {
    preset_voice_t voice;
    osc_t osc[PRESET_NUM_OSC];
    filter_t filter;
    amp_env_t amp_env;
    mod_env_t mod_env;
    lfo_t lfo[PRESET_NUM_LFO];
    wheel_t wheel;
    preset_part_t part;
} preset_t;

// The init preset: one saw, open filter, organ envelope, no modulation.
void preset_init(preset_t *p);

#ifdef __cplusplus
}
#endif
