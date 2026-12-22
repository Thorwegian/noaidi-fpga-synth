// midi_clock.cpp — the firmware's tempo clock (see midi_clock_core.hpp)
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// The real-time callback runs in whichever task reads the MIDI input
// (midi_in's, the BLE drain task, TinyUSB's); the readers are the effects'
// task and the console. The state is a handful of words behind a spinlock,
// taken for a copy or for one byte's update.

#include "midi_clock.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "esp_timer.h"
#include "freertos/FreeRTOS.h"

#include "console.h"
#include "midi_clock_core.hpp"

namespace {

midi_clock::Clock clock_state;
portMUX_TYPE clock_mux = portMUX_INITIALIZER_UNLOCKED;

midi_clock::Microseconds now_us() {
    return static_cast<midi_clock::Microseconds>(esp_timer_get_time());
}

midi_clock::Clock snapshot() {
    portENTER_CRITICAL(&clock_mux);
    const midi_clock::Clock copy = clock_state;
    portEXIT_CRITICAL(&clock_mux);
    return copy;
}

int cmd_tempo(int argc, char **argv) {
    if (argc > 2) {
        std::printf("usage: tempo [<bpm> | internal | external]\n");
        return 1;
    }
    if (argc == 2) {
        const char *const arg = argv[1];
        bool ok               = true;
        portENTER_CRITICAL(&clock_mux);
        if (std::strcmp(arg, "internal") == 0) {
            clock_state.source = midi_clock::Source::internal;
        } else if (std::strcmp(arg, "external") == 0) {
            clock_state.source = midi_clock::Source::external;
        } else {
            char *end       = nullptr;
            const float bpm = std::strtof(arg, &end);
            if (end == arg || *end != '\0'
                || !(bpm >= midi_clock::Clock::min_bpm)
                || !(bpm <= midi_clock::Clock::max_bpm)) {
                ok = false;
            } else {
                clock_state.internal_bpm = bpm;
            }
        }
        portEXIT_CRITICAL(&clock_mux);
        if (!ok) {
            std::printf("tempo: the BPM is %d to %d, or internal or external\n",
                        static_cast<int>(midi_clock::Clock::min_bpm),
                        static_cast<int>(midi_clock::Clock::max_bpm));
            return 1;
        }
    }
    const midi_clock::Clock c   = snapshot();
    const auto now              = now_us();
    const bool external_working = c.using_external(now);
    std::printf("  tempo %.1f bpm, %s%s; source %s; clock %s\n", c.bpm(now),
                external_working ? "external" : "internal",
                c.source == midi_clock::Source::external && !external_working
                        ? " (external silent, fallback)"
                        : "",
                c.source == midi_clock::Source::external ? "external"
                                                         : "internal",
                c.running ? "running" : "stopped");
    return 0;
}

void complete_tempo(int argi, const char *prefix, void (*add)(const char *)) {
    if (argi != 1) {
        return;
    }
    if (std::strncmp("internal", prefix, std::strlen(prefix)) == 0) {
        add("internal");
    }
    if (std::strncmp("external", prefix, std::strlen(prefix)) == 0) {
        add("external");
    }
}

const console_cmd_t tempo_command = {
        "tempo", "[<bpm> | internal | external]",
        "the tempo clock: the internal BPM (20 to 300), or the source, "
        "internal or external MIDI clock",
        cmd_tempo, complete_tempo};

} // namespace

extern "C" void midi_clock_init(void) {
    console_register(&tempo_command);
}

extern "C" void midi_clock_realtime(uint8_t status) {
    const auto now = now_us();
    portENTER_CRITICAL(&clock_mux);
    clock_state.feed(status, now);
    portEXIT_CRITICAL(&clock_mux);
}

extern "C" float midi_clock_bpm(void) {
    const midi_clock::Clock c = snapshot();
    return c.bpm(now_us());
}

extern "C" void midi_clock_set_bpm(float bpm) {
    if (!(bpm == bpm)) { // NaN
        return;
    }
    if (bpm < midi_clock::Clock::min_bpm) {
        bpm = midi_clock::Clock::min_bpm;
    }
    if (bpm > midi_clock::Clock::max_bpm) {
        bpm = midi_clock::Clock::max_bpm;
    }
    portENTER_CRITICAL(&clock_mux);
    clock_state.internal_bpm = bpm;
    portEXIT_CRITICAL(&clock_mux);
}

extern "C" float midi_clock_get_bpm(void) {
    const midi_clock::Clock c = snapshot();
    return c.internal_bpm;
}

extern "C" void midi_clock_set_source(int source) {
    portENTER_CRITICAL(&clock_mux);
    clock_state.source = source == MIDI_CLOCK_SOURCE_EXTERNAL
                                 ? midi_clock::Source::external
                                 : midi_clock::Source::internal;
    portEXIT_CRITICAL(&clock_mux);
}

extern "C" int midi_clock_source(void) {
    const midi_clock::Clock c = snapshot();
    return c.source == midi_clock::Source::external ? MIDI_CLOCK_SOURCE_EXTERNAL
                                                    : MIDI_CLOCK_SOURCE_INTERNAL;
}

extern "C" bool midi_clock_external_alive(void) {
    const midi_clock::Clock c = snapshot();
    return c.external_alive(now_us());
}

extern "C" bool midi_clock_running(void) {
    const midi_clock::Clock c = snapshot();
    return c.running;
}
