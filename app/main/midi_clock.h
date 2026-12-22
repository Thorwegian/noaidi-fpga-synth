// midi_clock.h — the firmware's one tempo clock (see midi_clock_core.hpp)
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// Not tied to any one MIDI input: every parser hands its System Real-Time
// bytes to midi_clock_realtime. The console's `tempo` sets and shows it.
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MIDI_CLOCK_SOURCE_INTERNAL 0
#define MIDI_CLOCK_SOURCE_EXTERNAL 1

// Defaults and the console's `tempo` command. Call once, after the console
// is up and before the MIDI inputs start.
void midi_clock_init(void);

// A parser's System Real-Time callback (F8, FA, FB, FC, ...).
void midi_clock_realtime(uint8_t status);

// The tempo in use now (BPM): the measured external tempo while external
// ticks arrive, else the internal BPM.
float midi_clock_bpm(void);

// The internal (and fallback) tempo, clamped to the clock's range.
void midi_clock_set_bpm(float bpm);
float midi_clock_get_bpm(void);

// The source the scene asked for, and whether external ticks are arriving.
void midi_clock_set_source(int source);
int midi_clock_source(void);
bool midi_clock_external_alive(void);

// Start/Continue seen, Stop not since.
bool midi_clock_running(void);

#ifdef __cplusplus
}
#endif
