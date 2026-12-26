// task_priority.h — every task's priority, in one place
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// One rule sets the order: a task with a deadline it cannot miss runs above
// every task that can wait a few milliseconds. Among those that can wait,
// what carries a note runs above what carries a packet, and what carries a
// packet above what is only read or looked at.
//
// ESP-IDF's own tasks have priorities this file cannot set (esp_task.h and
// nimble_port_freertos.c). On core 0, beside the firmware's:
//
//   23      btController           the radio's timing
//   22      esp_timer              the high-resolution timer's callbacks
//   21      nimble_host            Bluetooth's host: can wait
//   20      sys_evt                the default event loop: can wait
//    1      Tmr Svc                FreeRTOS's timers
//
// The audio bus is given the timer task's priority for that reason: it is
// the firmware's hardest deadline, and the two of ESP-IDF's that can wait
// would otherwise run ahead of it. It stays under the Bluetooth controller,
// which ESP-IDF wants among the highest on its core, and it runs for about
// a fifth of each chunk, so nothing below it is kept from the core.
//
// Two tasks live only while a test runs and set their own: the console's
// `fxbench` (effects.cpp) and the stress flood (stress_test.c).
//
// lwIP's task is the one priority set elsewhere, in sdkconfig.defaults
// (CONFIG_LWIP_TCPIP_TASK_PRIO): usb_network.cpp checks that it is
// TASK_PRIORITY_NETWORK.
//
// docs/firmware_architecture.md, "Tasks and their priorities", has the same
// table with each task's deadline.

#pragma once

#include "esp_task.h"

#ifdef __cplusplus
extern "C" {
#endif

enum {
    // ── A deadline that cannot be missed ────────────────────────────
    // The TDM bus (tdm_link): a chunk of 16 frames every 333 us, both
    // ways; a late chunk is a gap in the sound.
    TASK_PRIORITY_AUDIO_BUS = ESP_TASK_TIMER_PRIO,
    // The effects, alone on core 1: a chunk's wet return within the chunk.
    TASK_PRIORITY_EFFECTS = 10,
    // TinyUSB's task: the sound card's packets, one a millisecond each
    // way; one not taken in its frame is lost. The MIDI port and the
    // network adapter are served by the same task.
    TASK_PRIORITY_USB = 7,
    // The engine link's 1 kHz tick to the FPGA. It may lag a millisecond
    // or two unheard, and so runs below the two above.
    TASK_PRIORITY_ENGINE_LINK = 6,

    // ── What can wait a few milliseconds ────────────────────────────
    // Notes: the MIDI inputs (the two DIN inputs, Bluetooth) and the
    // voice allocator that plays them.
    TASK_PRIORITY_MIDI_IN = 5,
    TASK_PRIORITY_VOICES  = 5,
    // Packets: lwIP, below every task that carries a note or a sample.
    TASK_PRIORITY_NETWORK = 4,
    // What the surfaces are told and what the network serves: the MIDI
    // outputs, the WebSocket port's sender, the HTTP server; and what is
    // read from the flash and written to it, the preset loader's files and
    // File Dump's.
    TASK_PRIORITY_MIDI_OUT      = 3,
    TASK_PRIORITY_HTTP          = 3,
    TASK_PRIORITY_PRESET_LOADER = 3,
    TASK_PRIORITY_FILE_DUMP     = 3,
    // What is read at a terminal: the console and its commands, and the
    // log of MIDI events it prints.
    TASK_PRIORITY_CONSOLE  = 2,
    TASK_PRIORITY_MIDI_LOG = 2,
    // What is looked at: the case light, the limiter's meter.
    TASK_PRIORITY_DISPLAY = 1,
};

#ifdef __cplusplus
}
#endif
