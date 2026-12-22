// effects.cpp — the firmware's effects (see effects.h)
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2

#include "effects.h"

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
#include "external_heap.hpp"
#include "midi_clock.h"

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
// the 333 us a chunk the effects take).
std::atomic<uint32_t> chunks_done{0};
std::atomic<uint64_t> chunks_us{0};
std::atomic<uint32_t> chunk_worst_us{0};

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
    const uint32_t fin = effects::Reverb::stat_finalises.load();
    if (fin > 0) {
        std::printf(
                "  reverb finalises %lu, mean fft %lu us, mean mac %lu us\n",
                static_cast<unsigned long>(fin),
                static_cast<unsigned long>(effects::Reverb::stat_fft_us.load()
                                           / fin),
                static_cast<unsigned long>(effects::Reverb::stat_mac_us.load()
                                           / fin));
    }
    for (int s = 0; s < effects::sends; s++) {
        const effects::SendState &slot = snapshot.send[s];
        std::printf("  send %d: %s", s + 1, effects::id_name(slot.effect));
        if (slot.effect == effects::Id::delay) {
            const int tl = slot.param[effects::delay_param_time_left];
            const int tr = slot.param[effects::delay_param_time_right];
            const int fb = slot.param[effects::delay_param_feedback];
            std::printf(", time left %d (%.0f ms), time right %d (%.0f ms), "
                        "feedback %d (%.2f)",
                        tl, effects::division_seconds(tl, bpm) * 1000.0f, tr,
                        effects::division_seconds(tr, bpm) * 1000.0f, fb,
                        effects::delay_feedback_from_param(
                                static_cast<uint8_t>(fb)));
        } else if (slot.effect == effects::Id::reverb) {
            const int decay = slot.param[effects::reverb_param_decay];
            std::printf(", decay %d (%.2f s)", decay,
                        effects::reverb_decay_from_param(
                                static_cast<uint8_t>(decay)));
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
    const int64_t t2 = esp_timer_get_time();
    float *buf       = static_cast<float *>(heap_caps_malloc(
            2 * 2048 * sizeof(float), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    for (int i = 0; i < 2 * 2048; i++) {
        buf[i] = static_cast<float>(i & 7);
    }
    const int64_t t3 = esp_timer_get_time();
    for (int i = 0; i < 20; i++) {
        fft_complex(buf, 2048);
    }
    const int64_t t4 = esp_timer_get_time();
    // FFT check: a unit cosine at bin 100 must give one bin-100 peak of
    // magnitude 1024 (the unscaled DFT of a unit-amplitude cosine), and
    // nothing else near it. (buf is 2048 complex: 4096 floats.)
    for (int i = 0; i < 2048; i++) {
        buf[2 * i]     = std::cos(2.0f * 3.14159265f * 100.0f * i / 2048.0f);
        buf[2 * i + 1] = 0.0f;
    }
    fft_complex(buf, 2048);
    float fft_peak = 0.0f;
    int fft_bin    = 0;
    float off_peak = 0.0f;
    for (int k = 0; k < 2048; k++) {
        const float mag = std::sqrt(buf[2 * k] * buf[2 * k]
                                    + buf[2 * k + 1] * buf[2 * k + 1]);
        if (mag > fft_peak) {
            fft_peak = mag;
            fft_bin  = k;
        }
        if (k != 100 && k != 2048 - 100 && mag > off_peak) {
            off_peak = mag;
        }
    }
    std::printf("  fft check: peak bin %d mag %.1f (want 100, 1024); next "
                "biggest elsewhere %.2f\n",
                fft_bin, fft_peak, off_peak);
    heap_caps_free(buf);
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
    // A Reverb's build and four blocks of its process, timed directly.
    {
        effects::Reverb *rv = nullptr;
        const int64_t t7    = esp_timer_get_time();
        {
            ExternalHeap external;
            rv = new effects::Reverb();
        }
        const int64_t t8 = esp_timer_get_time();
        float al[16] = {}, ar[16] = {}, ol[16] = {}, orr[16] = {};
        const int64_t t9 = esp_timer_get_time();
        for (int c = 0; c < 128 * 4; c++) {
            rv->process(al, ar, ol, orr, 16);
        }
        const int64_t t10 = esp_timer_get_time();
        std::printf("  reverb direct: build %ld ms, 4 blocks %ld ms\n",
                    static_cast<long>((t8 - t7) / 1000),
                    static_cast<long>((t10 - t9) / 1000));
        delete rv;
    }
    (void) x;
    (void) fa;
    std::printf("  bench %s: cpu %d MHz; int loop %ld ns; float loop %ld ns; "
                "fft2048 %ld us; psram 144 KB walk %ld us (sum %d)\n",
                where, esp_clk_cpu_freq(), static_cast<long>(t1 - t0),
                static_cast<long>(t2 - t1), static_cast<long>((t4 - t3) / 20),
                static_cast<long>(t6 - t5), static_cast<int>(sum));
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

int32_t float_to_word(float x) {
    const float scaled = x * 16384.0f;
    if (scaled >= 2147483647.0f) {
        return 2147483647;
    }
    if (scaled <= -2147483648.0f) {
        return -2147483647 - 1;
    }
    return static_cast<int32_t>(std::lrintf(scaled));
}

} // namespace

extern "C" void effects_init(void) {
    fft_complex_init(static_cast<int>(effects::Reverb::fft_size));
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
    effects::select_effect(scene.send[send],
                           static_cast<effects::Id>(effect_number));
    portEXIT_CRITICAL(&scene_mux);
    return true;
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
    constexpr std::size_t n = effects::Engine::frames_96;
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
    uint32_t worst = chunk_worst_us.load(std::memory_order_relaxed);
    while (took > worst && !chunk_worst_us.compare_exchange_weak(worst, took)) {
    }
    for (std::size_t i = 0; i < n; i++) {
        wet_left[i]  = float_to_word(out_l[i]);
        wet_right[i] = float_to_word(out_r[i]);
    }
}
