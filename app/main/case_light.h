// case_light.h — the light in the case: four RGBW pixels on the power socket
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// The base board carries four SKC6812RGBW pixels in a chain on GPIO21 and
// the power socket's rail divided down onto GPIO2 (circuit/esp32.py and
// docs/pins.md in the KiCad repository). The pixels run from that rail and
// from nothing else, so the light is on while a charger is in the power
// socket and off on the lab's cables alone.

#pragma once

#ifdef __cplusplus
extern "C" {
#endif

// Start reading the power socket's rail and lighting the chain while it is
// in, and register the console's `light` command. Call once, after
// console_init().
void case_light_init(void);

#ifdef __cplusplus
}
#endif
