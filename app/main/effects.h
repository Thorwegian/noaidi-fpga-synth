// effects.h — the firmware's effects: the scene, the console, the bus chunk
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// Two sends, one scene. The scene says which effect each send runs and
// its parameters (effects_state.hpp); the TDM task hands each chunk's sends
// here and gets the wet return pair back. SysEx and the console write the
// scene; the TDM task reads a copy of it for each chunk (the second core's
// audit starts from this one lock).
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Defaults and the console's `effects` command. Call once, after the
// console is up and before the TDM task starts.
void effects_init(void);

// send 0 or 1; effect number 0 off, 1 delay, 2 reverb, 3 chorus. Selecting
// an effect loads its defaults. False when a number is out of range.
bool effects_select(int send, int effect_number);

// Parameter `param` (0..7) of the send's current effect, 7-bit value.
bool effects_set_param(int send, int param, int value);

// The scene's current effect number and parameter values, for the state
// response (SysEx ops 0x20 and 0x21). -1 on an out-of-range index.
int effects_get_effect(int send);
int effects_get_param(int send, int param);

// One chunk of the bus's frames: the sends' stereo words in (Q18.14, the bus's
// own format), the wet pair out in the same format, overwritten.
void effects_process_chunk(const int32_t *const send_left[2],
                           const int32_t *const send_right[2],
                           int32_t *wet_left, int32_t *wet_right, int frames);

#ifdef __cplusplus
}
#endif
