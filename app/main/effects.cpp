// effects.cpp — the firmware's effects (see effects.h)
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2

#include "effects.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <atomic>
#include <cstring>
#include <memory>

#include "freertos/FreeRTOS.h"

#include "esp_private/esp_clk.h"
#include "esp_timer.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"

#include "console.h"
#include "effects_engine.hpp"
#include "event_bus.h"
#include "external_heap.hpp"
#include "midi_clock.h"
#include "midi_sysex.h"

namespace {

effects::Scene scene; // guarded by scene_mux: written by SysEx and the console
portMUX_TYPE scene_mux = portMUX_INITIALIZER_UNLOCKED;

// The engine's delay lines are seconds of 48 kHz float stereo, in the
// PSRAM: built in effects_init under the external heap's scope. The TDM
// task is the only task that touches it after that.
std::unique_ptr<effects::Engine> engine;
effects::Scene engine_scene; // what the engine was last configured with
float engine_bpm = 0.0f;

// Timing of the effects task's chunks (the console shows them: how much of
// the 333 us a chunk the effects take), since boot and since the console
// last asked. The second is a window as long as the time between two
// readings, which is how a load's cost is read: ask, apply the load, ask.
std::atomic<uint32_t> chunks_done{0};
std::atomic<uint64_t> chunks_us{0};
std::atomic<uint32_t> chunk_worst_us{0};
std::atomic<uint32_t> chunk_worst_since_read_us{0};

void raise_to(std::atomic<uint32_t> &worst, uint32_t took) {
    uint32_t held = worst.load(std::memory_order_relaxed);
    while (took > held && !worst.compare_exchange_weak(held, took)) {
    }
}

bool same(const effects::Scene &a, const effects::Scene &b) {
    for (int s = 0; s < effects::sends; s++) {
        if (a.send[s].effect != b.send[s].effect
            || a.send[s].param != b.send[s].param) {
            return false;
        }
    }
    return true;
}

bool parse_effect(const char *text, int &number) {
    if (std::strcmp(text, "off") == 0) {
        number = 0;
        return true;
    }
    if (std::strcmp(text, "delay") == 0) {
        number = 1;
        return true;
    }
    if (std::strcmp(text, "reverb") == 0) {
        number = 2;
        return true;
    }
    if (std::strcmp(text, "chorus") == 0) {
        number = 3;
        return true;
    }
    char *end    = nullptr;
    const long n = std::strtol(text, &end, 10);
    if (end == text || *end != '\0' || n < 0 || n > 3) {
        return false;
    }
    number = static_cast<int>(n);
    return true;
}

const char *usage =
        "usage: effects | effects <1|2> <off|delay|reverb|chorus> | "
        "effects <1|2> <param 0..7> <value 0..127>";

void print_scene() {
    const float bpm = midi_clock_bpm();
    std::printf("  effects, %.1f BPM (the Delay's times follow it)\n", bpm);
    effects::Scene snapshot;
    portENTER_CRITICAL(&scene_mux);
    snapshot = scene;
    portEXIT_CRITICAL(&scene_mux);
    const uint32_t done = chunks_done.load(std::memory_order_relaxed);
    if (done > 0) {
        std::printf(
                "  chunks %lu, mean %lu us, worst %lu us (a chunk is 333 us)\n",
                static_cast<unsigned long>(done),
                static_cast<unsigned long>(
                        chunks_us.load(std::memory_order_relaxed) / done),
                static_cast<unsigned long>(
                        chunk_worst_us.load(std::memory_order_relaxed)));
    }
    // The console's task alone reads here, so what it last read is its own.
    static uint32_t read_done = 0;
    static uint64_t read_us   = 0;
    const uint64_t us         = chunks_us.load(std::memory_order_relaxed);
    const uint32_t worst_since_read =
            chunk_worst_since_read_us.exchange(0, std::memory_order_relaxed);
    if (done > read_done) {
        const uint32_t tenths =
                static_cast<uint32_t>(10 * (us - read_us) / (done - read_done));
        std::printf("  since the last reading: chunks %lu, mean %lu.%lu us, "
                    "worst %lu us\n",
                    static_cast<unsigned long>(done - read_done),
                    static_cast<unsigned long>(tenths / 10),
                    static_cast<unsigned long>(tenths % 10),
                    static_cast<unsigned long>(worst_since_read));
    }
    read_done          = done;
    read_us            = us;
    const uint32_t fin = effects::Reverb::stat_finalises.load();
    if (fin > 0) {
        std::printf("  reverb finalises %lu, mean fft %lu us, mean mac %lu us, "
                    "last build %lu us\n",
                    static_cast<unsigned long>(fin),
                    static_cast<unsigned long>(
                            effects::Reverb::stat_fft_us.load() / fin),
                    static_cast<unsigned long>(
                            effects::Reverb::stat_mac_us.load() / fin),
                    static_cast<unsigned long>(
                            effects::Reverb::stat_build_us.load()));
    }
    for (int s = 0; s < effects::sends; s++) {
        const effects::SendState &slot = snapshot.send[s];
        std::printf("  send %d: %s", s + 1, effects::id_name(slot.effect));
        if (slot.effect == effects::Id::delay) {
            const int tl = slot.param[effects::delay_param_time_left];
            const int tr = slot.param[effects::delay_param_time_right];
            const int fb = slot.param[effects::delay_param_feedback];
            const int lp = slot.param[effects::delay_param_lowpass];
            const int hp = slot.param[effects::delay_param_highpass];
            std::printf(
                    ", time left %d (%.0f ms), time right %d (%.0f ms), "
                    "feedback %d (%.2f), low-pass %d (%.0f Hz), "
                    "high-pass %d (%.0f Hz)",
                    tl, effects::division_seconds(tl, bpm) * 1000.0f, tr,
                    effects::division_seconds(tr, bpm) * 1000.0f, fb,
                    effects::delay_feedback_from_param(
                            static_cast<uint8_t>(fb)),
                    lp, effects::lowpass_from_param(static_cast<uint8_t>(lp)),
                    hp, effects::highpass_from_param(static_cast<uint8_t>(hp)));
        } else if (slot.effect == effects::Id::reverb) {
            const int decay = slot.param[effects::reverb_param_decay];
            const int lp    = slot.param[effects::reverb_param_lowpass];
            const int hp    = slot.param[effects::reverb_param_highpass];
            std::printf(
                    ", decay %d (%.2f s), low-pass %d (%.0f Hz), "
                    "high-pass %d (%.0f Hz)",
                    decay,
                    effects::reverb_decay_from_param(
                            static_cast<uint8_t>(decay)),
                    lp, effects::lowpass_from_param(static_cast<uint8_t>(lp)),
                    hp, effects::highpass_from_param(static_cast<uint8_t>(hp)));
        } else if (slot.effect == effects::Id::chorus) {
            const int rate = slot.param[effects::chorus_param_rate];
            std::printf(", rate %d (%.2f Hz)", rate,
                        effects::chorus_rate_from_param(
                                static_cast<uint8_t>(rate)));
        }
        std::printf("\n");
    }
}

bool parse_long(const char *text, long &value) {
    char *end = nullptr;
    value     = std::strtol(text, &end, 10);
    return end != text && *end == '\0';
}

int cmd_effects(int argc, char **argv) {
    long send = 0, param = 0, value = 0;
    if (argc == 3) {
        int effect = 0;
        if (!parse_long(argv[1], send) || send < 1 || send > 2
            || !parse_effect(argv[2], effect)) {
            std::printf("%s\n", usage);
            return 1;
        }
        effects_select(static_cast<int>(send - 1), effect);
    } else if (argc == 4) {
        if (!parse_long(argv[1], send) || send < 1 || send > 2
            || !parse_long(argv[2], param) || param < 0
            || param >= effects::param_count || !parse_long(argv[3], value)
            || value < 0 || value > 127) {
            std::printf("%s\n", usage);
            return 1;
        }
        if (!effects_set_param(static_cast<int>(send - 1),
                               static_cast<int>(param),
                               static_cast<int>(value))) {
            std::printf("effects: send %ld has no effect selected\n", send);
        }
    } else if (argc != 1) {
        std::printf("%s\n", usage);
        return 1;
    }
    if (argc != 1) {
        // The surfaces show what the console set.
        midi_sysex_send_effects(midi_out_all_but(MIDI_SOURCE_INTERNAL));
    }
    print_scene();
    return 0;
}

void complete_effects(int argi, const char *prefix, void (*add)(const char *)) {
    static const char *const s_effects[] = {"off", "delay", "reverb", "chorus"};
    if (argi == 1) {
        if (std::strncmp("1", prefix, std::strlen(prefix)) == 0) {
            add("1");
        }
        if (std::strncmp("2", prefix, std::strlen(prefix)) == 0) {
            add("2");
        }
    } else if (argi == 2) {
        for (const char *name : s_effects) {
            if (std::strncmp(name, prefix, std::strlen(prefix)) == 0) {
                add(name);
            }
        }
    }
}

// --- Benchmarks: the two cores and the pieces the reverb is made of ---
void bench_body(const char *where) {
    const int64_t t0    = esp_timer_get_time();
    volatile uint32_t x = 1;
    for (uint32_t i = 0; i < 2000000; i++) {
        x = x * 1664525u + 1013904223u;
    }
    const int64_t t1  = esp_timer_get_time();
    volatile float fa = 0.5f;
    const float fb    = 0.999f;
    for (int i = 0; i < 2000000; i++) {
        fa = fa * fb + 0.001f;
    }
    const int64_t t2    = esp_timer_get_time();
    const int16_t *walk = static_cast<const int16_t *>(
            heap_caps_malloc(147456, MALLOC_CAP_SPIRAM));
    // (walk is read but never written: only the read path is timed)
    volatile int32_t sum = 0;
    const int64_t t5     = esp_timer_get_time();
    for (int i = 0; i < 73728; i++) {
        sum += static_cast<int32_t>(walk[i]) * (i & 7);
    }
    const int64_t t6 = esp_timer_get_time();
    heap_caps_free(const_cast<int16_t *>(walk));
    (void) x;
    (void) fa;
    // A float to a whole number, three ways: newlib's lrintf, half a step
    // and a cast, and the cast alone. The values are made here, so the
    // compiler cannot work the sums out.
    static std::array<float, 1024> values;
    for (std::size_t i = 0; i < values.size(); i++) {
        values[i] = (static_cast<float>((i * 37) % 1024) - 512.0f) * 61.7f;
    }
    constexpr int conversions  = 100000;
    volatile int32_t converted = 0;
    int32_t total              = 0;
    const int64_t c0           = esp_timer_get_time();
    for (int i = 0; i < conversions; i++) {
        total += static_cast<int32_t>(std::lrintf(values[i % 1024]));
    }
    converted        = total;
    total            = 0;
    const int64_t c1 = esp_timer_get_time();
    for (int i = 0; i < conversions; i++) {
        const float v = values[i % 1024];
        total += static_cast<int32_t>(v < 0.0f ? v - 0.5f : v + 0.5f);
    }
    converted        = total;
    total            = 0;
    const int64_t c2 = esp_timer_get_time();
    for (int i = 0; i < conversions; i++) {
        total += static_cast<int32_t>(values[i % 1024]);
    }
    converted        = total;
    const int64_t c3 = esp_timer_get_time();
    (void) converted;
    std::printf("  bench %s: cpu %d MHz; int loop %ld us; float loop %ld us; "
                "psram 144 KB walk %ld us (sum %d)\n",
                where, esp_clk_cpu_freq(), static_cast<long>(t1 - t0),
                static_cast<long>(t2 - t1), static_cast<long>(t6 - t5),
                static_cast<int>(sum));
    std::printf("  bench %s: 100,000 floats to whole numbers: lrintf %ld "
                "us; half a step and a cast %ld us; a cast %ld us\n",
                where, static_cast<long>(c1 - c0), static_cast<long>(c2 - c1),
                static_cast<long>(c3 - c2));
}

volatile bool bench_done = false;

void bench_task(void *) {
    bench_body("core 1 task");
    bench_done = true;
    vTaskDelete(nullptr);
}

int cmd_fxbench(int argc, char **argv) {
    (void) argc;
    (void) argv;
    bench_body("console's task");
    bench_done = false;
    // Priority 20: above every other task, so the numbers are this core's
    // own speed and not a time slice shared with the effects task.
    xTaskCreatePinnedToCore(bench_task, "fxbench", 6144, nullptr, 20, nullptr,
                            1);
    for (int i = 0; i < 300 && !bench_done; i++) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    return 0;
}

const console_cmd_t fxbench_command = {
        "fxbench", "", "timing benchmarks on both cores", cmd_fxbench, nullptr};

const console_cmd_t effects_command = {
        "effects", "[<send 1|2> <effect> | <send 1|2> <param> <value>]",
        "the send effects: the scene's effect per send and its parameters "
        "(delay: 0 time left, 1 time right, 2 feedback; reverb: 0 decay; "
        "chorus: 0 rate)",
        cmd_effects, complete_effects};

constexpr float word_to_float(int32_t word) {
    return static_cast<float>(word) * (1.0f / 16384.0f);
}

// A cast and not lrintf: the compiler has the FPU's own conversion for the
// cast (trunc.s, with the scale in it) and a library call for the other.
// It rounds towards zero, under one step of the word.
int32_t float_to_word(float x) {
    constexpr float limit = 131071.0f; // the word is Q18.14
    return static_cast<int32_t>(std::clamp(x, -limit, limit) * 16384.0f);
}

} // namespace

extern "C" void effects_init(void) {
    console_register(&fxbench_command);
    {
        ExternalHeap external;
        engine = std::make_unique<effects::Engine>();
    }
    console_register(&effects_command);
}

extern "C" bool effects_select(int send, int effect_number) {
    if (send < 0 || send >= effects::sends || effect_number < 0
        || effect_number > 3) {
        return false;
    }
    portENTER_CRITICAL(&scene_mux);
    scene.select(send, static_cast<effects::Id>(effect_number));
    portEXIT_CRITICAL(&scene_mux);
    return true;
}

extern "C" int effects_get_effect(int send) {
    if (send < 0 || send >= effects::sends) {
        return -1;
    }
    portENTER_CRITICAL(&scene_mux);
    const int effect = static_cast<int>(scene.send[send].effect);
    portEXIT_CRITICAL(&scene_mux);
    return effect;
}

extern "C" int effects_get_param(int send, int param) {
    if (send < 0 || send >= effects::sends || param < 0
        || param >= effects::param_count) {
        return -1;
    }
    portENTER_CRITICAL(&scene_mux);
    const int value = scene.send[send].param[param];
    portEXIT_CRITICAL(&scene_mux);
    return value;
}

extern "C" bool effects_set_param(int send, int param, int value) {
    if (send < 0 || send >= effects::sends || param < 0
        || param >= effects::param_count || value < 0 || value > 127) {
        return false;
    }
    portENTER_CRITICAL(&scene_mux);
    if (scene.send[send].effect == effects::Id::off) {
        portEXIT_CRITICAL(&scene_mux);
        return false;
    }
    scene.send[send].param[param] = static_cast<uint8_t>(value);
    portEXIT_CRITICAL(&scene_mux);
    return true;
}

extern "C" void effects_process_chunk(const int32_t *const send_left[2],
                                      const int32_t *const send_right[2],
                                      int32_t *wet_left, int32_t *wet_right,
                                      int frames) {
    constexpr std::size_t n = effects::Engine::frames;
    if (frames != static_cast<int>(n)) {
        for (int i = 0; i < frames; i++) {
            wet_left[i]  = 0;
            wet_right[i] = 0;
        }
        return;
    }
    effects::Scene local;
    portENTER_CRITICAL(&scene_mux);
    local = scene;
    portEXIT_CRITICAL(&scene_mux);
    const float bpm = midi_clock_bpm();
    if (bpm != engine_bpm || !same(local, engine_scene)) {
        engine->configure(local, bpm);
        engine_scene = local;
        engine_bpm   = bpm;
    }

    float in_l[effects::sends][n];
    float in_r[effects::sends][n];
    for (int s = 0; s < effects::sends; s++) {
        for (std::size_t i = 0; i < n; i++) {
            in_l[s][i] = word_to_float(send_left[s][i]);
            in_r[s][i] = word_to_float(send_right[s][i]);
        }
    }
    const float *left[effects::sends];
    const float *right[effects::sends];
    for (int s = 0; s < effects::sends; s++) {
        left[s]  = in_l[s];
        right[s] = in_r[s];
    }
    float out_l[n];
    float out_r[n];
    const int64_t started = esp_timer_get_time();
    engine->process(left, right, out_l, out_r);
    const uint32_t took = static_cast<uint32_t>(esp_timer_get_time() - started);
    chunks_done.fetch_add(1, std::memory_order_relaxed);
    chunks_us.fetch_add(took, std::memory_order_relaxed);
    raise_to(chunk_worst_us, took);
    raise_to(chunk_worst_since_read_us, took);
    for (std::size_t i = 0; i < n; i++) {
        wet_left[i]  = float_to_word(out_l[i]);
        wet_right[i] = float_to_word(out_r[i]);
    }
}
