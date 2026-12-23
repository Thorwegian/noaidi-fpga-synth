// effects_engine_test.cpp — the engine on the host: the scene's defaults,
// a chunk's worth of bus through the Delay at 96 kHz
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
//   1. selecting the Delay loads 1/4 left, 1/8 right, feedback 0.35
//   2. an impulse on send 1 at 96 kHz comes back 500 ms left, 250 ms right
//   3. the same at 100 BPM: 600 ms left, 300 ms right
//   4. an idle send (off) returns silence
//------------------------------------------------------------------------
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <vector>

#include "effects_engine.hpp"
#include "effects_state.hpp"

namespace {

int errors = 0;

void check(bool ok, const char *what) {
    if (!ok) {
        std::printf("FAIL: %s\n", what);
        errors++;
    } else {
        std::printf("ok: %s\n", what);
    }
}

constexpr std::size_t chunk = effects::Engine::frames_96;

float u(int32_t v) {
    return static_cast<float>(v) / 16384.0f;
}

// Runs `chunks` chunks of 32 frames at 96 kHz: `send1_l[0]` = 1.0 an
// impulse at frame 0. Returns the wet pairs.
struct Wet {
    std::vector<int32_t> left, right;
};

Wet run(effects::Engine &engine, std::size_t chunks, int send = 0) {
    Wet wet;
    wet.left.assign(chunks * chunk, 0);
    wet.right.assign(chunks * chunk, 0);
    std::vector<int32_t> in_l[2], in_r[2];
    for (int s = 0; s < 2; s++) {
        in_l[s].assign(chunks * chunk, 0);
        in_r[s].assign(chunks * chunk, 0);
    }
    in_l[send][0] = effects::one_q14;
    in_r[send][0] = effects::one_q14;
    for (std::size_t c = 0; c < chunks; c++) {
        const int32_t *left[2]  = {&in_l[0][c * chunk], &in_l[1][c * chunk]};
        const int32_t *right[2] = {&in_r[0][c * chunk], &in_r[1][c * chunk]};
        engine.process(left, right, &wet.left[c * chunk],
                       &wet.right[c * chunk]);
    }
    return wet;
}

// The peak's magnitude and where it is, in [from, to).
int32_t peak_at(const std::vector<int32_t> &x, std::size_t from, std::size_t to,
                std::size_t &index) {
    int32_t best = 0;
    index        = from;
    for (std::size_t i = from; i < to && i < x.size(); i++) {
        if (std::abs(x[i]) > std::abs(best)) {
            best  = x[i];
            index = i;
        }
    }
    return best;
}

} // namespace

int main() {
    // 0. the standard scene: Reverb on send 1, Delay on send 2
    {
        effects::Scene standard;
        check(standard.send[0].effect == effects::Id::reverb
                      && standard.send[1].effect == effects::Id::delay,
              "the standard scene runs Reverb on send 1 and Delay on send 2");
    }

    // 1. the Delay's defaults
    effects::Scene scene;
    effects::select_effect(scene.send[0], effects::Id::delay);
    effects::select_effect(scene.send[1], effects::Id::off);
    check(scene.send[0].param[effects::delay_param_time_left] == 2
                  && scene.send[0].param[effects::delay_param_time_right] == 1
                  && scene.send[0].param[effects::delay_param_feedback] == 47,
          "selecting the Delay loads 1/4 left, 1/8 right, feedback 0.35");

    // 2. the Delay at 120 BPM on the 96 kHz bus: 0.5 s = 48000 frames
    {
        effects::Engine engine;
        engine.configure(scene, 120.0f);
        const Wet wet    = run(engine, 1900); // 60800 frames, 0.633 s
        std::size_t at_l = 0, at_r = 0;
        const float pl = u(peak_at(wet.left, 47800, 48200, at_l));
        const float pr = u(peak_at(wet.right, 23800, 24200, at_r));
        std::printf("  120 BPM: left peak %.3f at frame %zu, right peak %.3f "
                    "at frame %zu\n",
                    pl, at_l, pr, at_r);
        check(pl > 0.05f && at_l >= 47990 && at_l <= 48020,
              "the impulse comes back on the left at 500 ms (frame 48000)");
        check(pr > 0.05f && at_r >= 23990 && at_r <= 24020,
              "the impulse comes back on the right at 250 ms (frame 24000)");
    }

    // 3. at 100 BPM: 1/4 = 600 ms (57600 frames), 1/8 = 300 ms (28800)
    {
        effects::Engine engine;
        engine.configure(scene, 100.0f);
        const Wet wet    = run(engine, 1950); // 62400 frames, 0.65 s
        std::size_t at_l = 0, at_r = 0;
        const float pl = u(peak_at(wet.left, 57300, 57900, at_l));
        const float pr = u(peak_at(wet.right, 28500, 29100, at_r));
        std::printf("  100 BPM: left peak %.3f at frame %zu, right peak %.3f "
                    "at frame %zu\n",
                    pl, at_l, pr, at_r);
        check(pl > 0.05f && at_l >= 57590 && at_l <= 57620,
              "at 100 BPM the left comes back at 600 ms (frame 57600)");
        check(pr > 0.05f && at_r >= 28790 && at_r <= 28820,
              "at 100 BPM the right comes back at 300 ms (frame 28800)");
    }

    // 4. every effect off: silent
    {
        effects::Scene idle;
        effects::select_effect(idle.send[0], effects::Id::off);
        effects::select_effect(idle.send[1], effects::Id::off);
        effects::Engine engine;
        engine.configure(idle, 120.0f);
        const Wet wet = run(engine, 20);
        bool silent   = true;
        for (int32_t v : wet.left) {
            silent = silent && v == 0;
        }
        for (int32_t v : wet.right) {
            silent = silent && v == 0;
        }
        check(silent, "with both sends off the return stays silent");
    }

    // 5. the Reverb's defaults, and a send through it is not silent
    {
        effects::Scene plate;
        effects::select_effect(plate.send[1], effects::Id::reverb);
        check(plate.send[1].param[effects::reverb_param_decay] == 27
                      && plate.send[1].param[effects::reverb_param_taps] == 47,
              "selecting the Reverb loads decay 1.50 s, 402 taps");
        effects::Engine engine;
        engine.configure(plate, 120.0f);
        // the Reverb's wet is one block late (2048 samples at 48 kHz,
        // 64 samples at the engine's chunk of 16): 160 chunks reach it
        const Wet wet = run(engine, 160, 1);
        float peak    = 0.0f;
        for (int32_t v : wet.left) {
            peak = std::fmax(peak, std::fabs(v));
        }
        std::printf("  reverb: wet peak over 160 chunks %.4f\n", u(peak));
        check(u(peak) > 0.01f,
              "a send through the Reverb comes back in the wet");
    }

    std::printf("\n");
    if (errors == 0) {
        std::printf("effects engine: ALL PASS\n");
        return 0;
    }
    std::printf("%d FAILURE(S)\n", errors);
    return 1;
}
