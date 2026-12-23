// effects_engine_test.cpp — the engine on the host: the scene's defaults,
// a chunk's worth of bus through the Delay at 48 kHz
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
//   1. selecting the Delay loads 1/4 left, 1/8 right, feedback 0.35
//   2. an impulse on send 1 comes back 500 ms left, 250 ms right
//   3. the same at 100 BPM: 600 ms left, 300 ms right
//   4. an idle send (off) returns silence
//   5. the Reverb's defaults, and a send through it is not silent
//   6. one Reverb: a send that takes it takes it from the other
//------------------------------------------------------------------------
#include <cmath>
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

constexpr std::size_t chunk = effects::Engine::frames;

// Runs `chunks` chunks of 16 frames at 48 kHz: `send1_l[0]` = 1.0 an
// impulse at frame 0. Returns the wet pairs.
struct Wet {
    std::vector<float> left, right;
};

Wet run(effects::Engine &engine, std::size_t chunks, int send = 0) {
    Wet wet;
    wet.left.assign(chunks * chunk, 0.0f);
    wet.right.assign(chunks * chunk, 0.0f);
    std::vector<float> in_l[2], in_r[2];
    for (int s = 0; s < 2; s++) {
        in_l[s].assign(chunks * chunk, 0.0f);
        in_r[s].assign(chunks * chunk, 0.0f);
    }
    in_l[send][0] = 1.0f;
    in_r[send][0] = 1.0f;
    for (std::size_t c = 0; c < chunks; c++) {
        const float *left[2]  = {&in_l[0][c * chunk], &in_l[1][c * chunk]};
        const float *right[2] = {&in_r[0][c * chunk], &in_r[1][c * chunk]};
        engine.process(left, right, &wet.left[c * chunk],
                       &wet.right[c * chunk]);
    }
    return wet;
}

// The peak's magnitude and where it is, in [from, to).
float peak_at(const std::vector<float> &x, std::size_t from, std::size_t to,
              std::size_t &index) {
    float best = 0.0f;
    index      = from;
    for (std::size_t i = from; i < to && i < x.size(); i++) {
        if (std::fabs(x[i]) > best) {
            best  = std::fabs(x[i]);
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

    // 2. the Delay at 120 BPM on the 48 kHz bus: 0.5 s = 24000 frames
    {
        effects::Engine engine;
        engine.configure(scene, 120.0f);
        const Wet wet    = run(engine, 1900); // 30400 frames, 0.633 s
        std::size_t at_l = 0, at_r = 0;
        const float pl = peak_at(wet.left, 23900, 24100, at_l);
        const float pr = peak_at(wet.right, 11900, 12100, at_r);
        std::printf("  120 BPM: left peak %.3f at frame %zu, right peak %.3f "
                    "at frame %zu\n",
                    pl, at_l, pr, at_r);
        check(pl > 0.05f && at_l >= 23995 && at_l <= 24010,
              "the impulse comes back on the left at 500 ms (frame 24000)");
        check(pr > 0.05f && at_r >= 11995 && at_r <= 12010,
              "the impulse comes back on the right at 250 ms (frame 12000)");
    }

    // 3. at 100 BPM: 1/4 = 600 ms (28800 frames), 1/8 = 300 ms (14400)
    {
        effects::Engine engine;
        engine.configure(scene, 100.0f);
        const Wet wet    = run(engine, 1950); // 31200 frames, 0.65 s
        std::size_t at_l = 0, at_r = 0;
        const float pl = peak_at(wet.left, 28650, 28950, at_l);
        const float pr = peak_at(wet.right, 14250, 14550, at_r);
        std::printf("  100 BPM: left peak %.3f at frame %zu, right peak %.3f "
                    "at frame %zu\n",
                    pl, at_l, pr, at_r);
        check(pl > 0.05f && at_l >= 28795 && at_l <= 28810,
              "at 100 BPM the left comes back at 600 ms (frame 28800)");
        check(pr > 0.05f && at_r >= 14395 && at_r <= 14410,
              "at 100 BPM the right comes back at 300 ms (frame 14400)");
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
        for (float v : wet.left) {
            silent = silent && v == 0.0f;
        }
        for (float v : wet.right) {
            silent = silent && v == 0.0f;
        }
        check(silent, "with both sends off the return stays silent");
    }

    // 5. the Reverb's defaults, and a send through it is not silent
    {
        effects::Scene plate;
        effects::select_effect(plate.send[1], effects::Id::reverb);
        check(plate.send[1].param[effects::reverb_param_decay] == 90,
              "selecting the Reverb loads decay 1.50 s");
        effects::Engine engine;
        engine.configure(plate, 120.0f);
        // the Reverb's wet is one block late (2*Reverb::block samples at
        // 48 kHz): 300 chunks (4800 samples) reach it
        const Wet wet = run(engine, 300, 1);
        float peak    = 0.0f;
        for (float v : wet.left) {
            peak = std::fmax(peak, std::fabs(v));
        }
        std::printf("  reverb: wet peak over 300 chunks %.4f\n", peak);
        // The plate spreads the impulse's energy over the whole decay as
        // noise: the wet's peak is a few hundredths of the impulse.
        check(peak > 0.01f, "a send through the Reverb comes back in the wet");
    }

    // 6. one Reverb: a send that takes it takes it from the other, and
    //    leaves any other effect there alone
    {
        effects::Scene scene; // Reverb on send 1, Delay on send 2
        scene.select(1, effects::Id::reverb);
        check(scene.send[0].effect == effects::Id::off
                      && scene.send[1].effect == effects::Id::reverb,
              "the Reverb moves to the send that selects it");
        scene.select(0, effects::Id::chorus);
        scene.select(1, effects::Id::reverb);
        check(scene.send[0].effect == effects::Id::chorus,
              "selecting the Reverb leaves the other send's Chorus running");
        scene.select(0, effects::Id::delay);
        check(scene.send[1].effect == effects::Id::reverb,
              "selecting a Delay leaves the other send's Reverb running");
    }

    std::printf("\n");
    if (errors == 0) {
        std::printf("effects engine: ALL PASS\n");
        return 0;
    }
    std::printf("%d FAILURE(S)\n", errors);
    return 1;
}
