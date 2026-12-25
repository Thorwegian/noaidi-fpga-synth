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
//   7. the tone corners: their scales' ends, and the defaults near the
//      corners the effects had when they were fixed
//   8. the Delay's corners reach its loop: a low low-pass rounds the echo
//      off, a high high-pass takes its body away
//   9. the plate's new response waits until its decay has been still for
//      250 ms, and a further change starts the wait again
//  10. the Chorus's rate reaches its LFO: at the fastest rate an impulse
//      comes back later than at the slowest
//  11. the wet sum goes back through the output low-pass's twin: the
//      twin's step is the FPGA's filter's at every second of its samples,
//      and an echo's tail falls by the twin's pole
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
        // noise, and the output low-pass's twin rounds it off: the wet's
        // peak is about a hundredth of the impulse.
        check(peak > 0.005f, "a send through the Reverb comes back in the wet");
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

    // 7. the tone corners' scales and defaults
    {
        auto near = [](float value, float wanted) {
            return std::fabs(value / wanted - 1.0f) < 0.02f;
        };
        check(near(effects::lowpass_from_param(0), 500.0f)
                      && near(effects::lowpass_from_param(127), 20000.0f),
              "the low-pass runs from 500 Hz to 20 kHz");
        check(near(effects::highpass_from_param(0), 20.0f)
                      && near(effects::highpass_from_param(127), 2000.0f),
              "the high-pass runs from 20 Hz to 2 kHz");
        effects::Scene scene; // Reverb on send 1, Delay on send 2
        const effects::SendState &plate = scene.send[0];
        const effects::SendState &echo  = scene.send[1];
        check(near(effects::lowpass_from_param(
                           echo.param[effects::delay_param_lowpass]),
                   effects::Delay::default_lowpass)
                      && near(effects::highpass_from_param(
                                      echo.param
                                              [effects::delay_param_highpass]),
                              effects::Delay::default_highpass),
              "the Delay's default corners are 5 kHz and 300 Hz");
        check(near(effects::lowpass_from_param(
                           plate.param[effects::reverb_param_lowpass]),
                   effects::Reverb::default_lowpass)
                      && near(effects::highpass_from_param(
                                      plate.param
                                              [effects::reverb_param_highpass]),
                              effects::PlateResponse::default_highpass),
              "the Reverb's default corners are 3.5 kHz and 350 Hz");
    }

    // 8. the Delay's corners reach its loop. The right echo of an impulse
    //    on send 2 comes back at 250 ms (frame 12000).
    {
        auto right_echo = [](int param, uint8_t value) {
            effects::Scene scene;
            effects::select_effect(scene.send[0], effects::Id::off);
            scene.send[1].param[param] = value;
            effects::Engine engine;
            engine.configure(scene, 120.0f);
            return run(engine, 800, 1).right;
        };
        std::size_t at        = 0;
        const float peak_dark = peak_at(
                right_echo(effects::delay_param_lowpass, 0), 12000, 12480, at);
        const float peak_open =
                peak_at(right_echo(effects::delay_param_lowpass, 127), 12000,
                        12480, at);
        auto body = [](const std::vector<float> &wet) {
            float sum = 0.0f;
            for (std::size_t i = 12000; i < 12480; i++) {
                sum += wet[i];
            }
            return sum;
        };
        const float body_full =
                body(right_echo(effects::delay_param_highpass, 0));
        const float body_thin =
                body(right_echo(effects::delay_param_highpass, 127));
        std::printf("  delay echo: peak %.3f with the low-pass at 500 Hz, "
                    "%.3f at 20 kHz; sum over 10 ms %.3f with the high-pass "
                    "at 20 Hz, %.3f at 2 kHz\n",
                    peak_dark, peak_open, body_full, body_thin);
        check(peak_open > 5.0f * peak_dark,
              "the Delay's low-pass at 500 Hz rounds the echo off");
        check(body_full > 0.2f && std::fabs(body_thin) < 0.02f,
              "the Delay's high-pass at 2 kHz takes the echo's body away");
    }

    // 9. the plate's new response waits for a still decay. A new response
    //    empties the plate, so the wet of an impulse rings until it is
    //    built and is silent after: 180 dB under the impulse or less, once
    //    the output low-pass's twin has let go of the plate's last sample.
    {
        const std::size_t hold = effects::Engine::response_hold / chunk;
        effects::Scene scene; // Reverb on send 1
        effects::Engine engine;
        run(engine, 400); // the impulse, and the plate rings
        auto rings_after = [&engine](std::size_t chunks) {
            std::vector<float> zeros(chunk, 0.0f), left(chunk), right(chunk);
            const float *in[2] = {zeros.data(), zeros.data()};
            float peak         = 0.0f;
            for (std::size_t c = 0; c < chunks; c++) {
                engine.process(in, in, left.data(), right.data());
                for (float v : left) {
                    peak = std::fmax(peak, std::fabs(v));
                }
            }
            return peak > 1e-9f;
        };
        scene.send[0].param[effects::reverb_param_decay] = 60;
        engine.configure(scene, 120.0f);
        const bool held = rings_after(hold - 10);
        scene.send[0].param[effects::reverb_param_decay] = 61;
        engine.configure(scene, 120.0f);
        const bool held_anew = rings_after(hold - 10);
        rings_after(20); // the wait ends in here, and the twin's tail
        const bool built = !rings_after(10);
        check(held, "the plate rings on while its decay is not yet still");
        check(held_anew, "a further change starts the wait again");
        check(built, "the new response is built 250 ms after the last change");
    }

    // 10. the Chorus's rate reaches its LFO. The left line's delay is
    //     12 ms and 3 ms times the LFO's sine, which has turned further
    //     by the time a faster LFO's impulse is read.
    {
        auto returns_at = [](uint8_t rate) {
            effects::Scene scene;
            effects::select_effect(scene.send[0], effects::Id::chorus);
            effects::select_effect(scene.send[1], effects::Id::off);
            scene.send[0].param[effects::chorus_param_rate] = rate;
            effects::Engine engine;
            engine.configure(scene, 120.0f);
            std::size_t at = 0;
            peak_at(run(engine, 60).left, 400, 800, at);
            return at;
        };
        const std::size_t slow = returns_at(0);
        const std::size_t fast = returns_at(127);
        std::printf("  chorus impulse back at frame %zu at the slowest rate, "
                    "%zu at the fastest\n",
                    slow, fast);
        check(fast >= slow + 10, "the Chorus's rate reaches its LFO");
    }

    // 11. the output low-pass's twin. The FPGA's filter moves an eighth of
    //     the way to its input at every 96 kHz sample; held at 1.0 it
    //     stands at 1 - (7/8)^n after n of them, and the twin stands there
    //     after half as many of its own.
    {
        effects::LowPass twin;
        twin.set_coefficient(effects::output_lowpass_coefficient);
        float fpga     = 0.0f;
        float furthest = 0.0f;
        for (int sample = 0; sample < 64; sample++) {
            for (int step = 0; step < 2; step++) {
                fpga += (1.0f - fpga) / 8.0f;
            }
            furthest =
                    std::fmax(furthest, std::fabs(twin.process(1.0f) - fpga));
        }
        std::printf("  output low-pass's twin: furthest from the FPGA's step "
                    "%.2g\n",
                    furthest);
        check(furthest < 1e-6f,
              "the twin's step is the FPGA's output low-pass's at 48 kHz");

        // The Delay's right echo with its own corners wide (20 kHz, 20 Hz)
        // is all but one sample, so what follows its peak is the twin's
        // tail: each sample 49/64 of the one before.
        effects::Scene scene;
        effects::select_effect(scene.send[0], effects::Id::off);
        scene.send[1].param[effects::delay_param_lowpass]  = 127;
        scene.send[1].param[effects::delay_param_highpass] = 0;
        effects::Engine engine;
        engine.configure(scene, 120.0f);
        const std::vector<float> echo = run(engine, 800, 1).right;
        std::size_t at                = 0;
        const float peak              = peak_at(echo, 12000, 12480, at);
        const float fall              = echo[at + 2] / echo[at + 1];
        std::printf("  delay echo through the twin: peak %.3f, then falling "
                    "by %.3f a sample\n",
                    peak, fall);
        check(std::fabs(fall - 49.0f / 64.0f) < 0.02f,
              "the wet sum goes back through the output low-pass's twin");
    }

    std::printf("\n");
    if (errors == 0) {
        std::printf("effects engine: ALL PASS\n");
        return 0;
    }
    std::printf("%d FAILURE(S)\n", errors);
    return 1;
}
