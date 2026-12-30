// tdm_link.h — the ESP32's side of the TDM bus to the FPGA (tdm_link.cpp)
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2

#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Bring the TDM bus up: this chip the slave of the FPGA's bit clock and
// word select, receiving the output and the two effects sends and
// transmitting the effects return. Registers the console's `tdm` command.
// Call once, after console_init().
void tdm_link_init(void);

// The audio clock: TDM frames elapsed since the bus started, extrapolated to
// now from the last chunk's system time. The bus's frame rate is half the
// design's sample rate; an audio frame is half a CSP pass.
uint64_t tdm_audio_frames(void);

#ifdef __cplusplus
}
#endif
