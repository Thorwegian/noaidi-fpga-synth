// cc_map_test.cpp — the CC schema reads back what it wrote (host test)
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// For every preset CC and every one of its 128 values: apply it to the init
// preset, dump the result as CCs, apply that dump to a fresh init preset, and
// the two presets must be the same. The dump is also checked to name every
// CC exactly once (the RPN's selects aside), with the panel's values for the
// switches. The factory presets are dumped and re-applied too; where a file
// holds a value no knob reaches, the difference is printed, not failed.
//
//   cc_map_test [preset.toml ...]

#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "cc_map.hpp"
#include "preset.h"
#include "preset_file.h"

namespace {

int g_failures = 0;

void check(bool ok, const std::string &what) {
    if (!ok) {
        std::printf("FAIL %s\n", what.c_str());
        ++g_failures;
    }
}

struct Message {
    uint8_t cc, value;
};

// A dump's messages, collected into a fixed buffer (a vector growing under
// the callback trips a false -Wstringop-overflow in GCC 13).
struct Collected {
    std::array<Message, 256> items{};
    int count = 0;
};

void collect(uint8_t cc, uint8_t value, void *user) {
    Collected &c = *static_cast<Collected *>(user);
    if (c.count < static_cast<int>(c.items.size())) {
        c.items[c.count++] = {cc, value};
    }
}

std::vector<Message> dump_of(const preset_t &preset,
                             const cc_map::Knobs &knobs) {
    Collected collected;
    cc_map::dump(preset, knobs, collect, &collected);
    return std::vector<Message>(collected.items.begin(),
                                collected.items.begin() + collected.count);
}

// The preset a dump describes: every message applied to the init preset, in order.
preset_t preset_of(const std::vector<Message> &messages) {
    preset_t preset;
    preset_init(&preset);
    cc_map::Knobs knobs = cc_map::knobs_of(preset);
    for (const Message &m : messages) {
        if (m.cc == 6) {
            // RPN 0/0 data entry: the caller's, in the firmware
            preset.part.bend_range = m.value;
        } else {
            cc_map::apply(preset, knobs, m.cc, m.value);
        }
    }
    return preset;
}

// The fields the schema reaches that differ, as one line; empty when none do.
std::string differences(const preset_t &a, const preset_t &b) {
    std::string out;
    auto field = [&](const std::string &name, double x, double y) {
        if (x != y) {
            char values[64];
            std::snprintf(values, sizeof values, " %.9g vs %.9g", x, y);
            out += (out.empty() ? "" : ", ") + name + values;
        }
    };
    field("voice.structure", a.voice.structure, b.voice.structure);
    field("voice.osc_mix", a.voice.osc_mix, b.voice.osc_mix);
    field("voice.unison_detune", a.voice.unison_detune, b.voice.unison_detune);
    field("voice.unison_stereo", a.voice.unison_stereo, b.voice.unison_stereo);
    for (int i = 0; i < 2; ++i) {
        const std::string o = "osc" + std::to_string(i + 1) + ".";
        field(o + "wave", a.osc[i].wave, b.osc[i].wave);
        field(o + "tune", a.osc[i].tune, b.osc[i].tune);
        field(o + "pulse_width", a.osc[i].pulse_width, b.osc[i].pulse_width);
    }
    field("filter.type", a.filter.type, b.filter.type);
    field("filter.slope", a.filter.slope, b.filter.slope);
    field("filter.cutoff", a.filter.cutoff, b.filter.cutoff);
    field("filter.resonance", a.filter.resonance, b.filter.resonance);
    field("filter.key_track", a.filter.key_track, b.filter.key_track);
    field("amp_env.attack", a.amp_env.attack, b.amp_env.attack);
    field("amp_env.sustain", a.amp_env.sustain, b.amp_env.sustain);
    field("amp_env.decay", a.amp_env.decay, b.amp_env.decay);
    field("amp_env.release", a.amp_env.release, b.amp_env.release);
    field("amp_env.velocity", a.amp_env.velocity, b.amp_env.velocity);
    field("mod_env.attack", a.mod_env.attack, b.mod_env.attack);
    field("mod_env.sustain", a.mod_env.sustain, b.mod_env.sustain);
    field("mod_env.decay", a.mod_env.decay, b.mod_env.decay);
    field("mod_env.release", a.mod_env.release, b.mod_env.release);
    field("mod_env.velocity", a.mod_env.velocity, b.mod_env.velocity);
    field("mod_env.depth", a.mod_env.depth, b.mod_env.depth);
    field("mod_env.pitch", a.mod_env.pitch, b.mod_env.pitch);
    for (int i = 0; i < 2; ++i) {
        const std::string l = "lfo" + std::to_string(i + 1) + ".";
        field(l + "shape", a.lfo[i].shape, b.lfo[i].shape);
        field(l + "rate", a.lfo[i].rate, b.lfo[i].rate);
        field(l + "destination", a.lfo[i].destination, b.lfo[i].destination);
        field(l + "depth", a.lfo[i].depth, b.lfo[i].depth);
        field(l + "delay", a.lfo[i].delay, b.lfo[i].delay);
    }
    field("wheel.destination", a.wheel.destination, b.wheel.destination);
    field("wheel.amount", a.wheel.amount, b.wheel.amount);
    field("part.gain", a.part.gain, b.part.gain);
    field("part.bend_range", a.part.bend_range, b.part.bend_range);
    field("part.mode", a.part.mode, b.part.mode);
    field("part.glide", a.part.glide, b.part.glide);
    field("part.glide_auto", a.part.glide_auto, b.part.glide_auto);
    return out;
}

void test_dump_shape() {
    preset_t preset;
    preset_init(&preset);
    const std::vector<Message> messages =
            dump_of(preset, cc_map::knobs_of(preset));
    check(static_cast<int>(messages.size()) == cc_map::dump_messages,
          "a dump is " + std::to_string(cc_map::dump_messages)
                  + " messages: " + std::to_string(messages.size()));
    std::map<int, int> seen;
    for (const Message &m : messages) {
        ++seen[m.cc];
    }
    for (const auto &[cc, count] : seen) {
        const int allowed =
                (cc == 101 || cc == 100) ? 2 : 1; // the RPN select and its null
        check(count == allowed, "CC " + std::to_string(cc) + " is named once: "
                                        + std::to_string(count));
    }
    // coarse before fine, a destination before its depth knobs
    auto position = [&](int cc) {
        for (size_t i = 0; i < messages.size(); ++i) {
            if (messages[i].cc == cc) {
                return static_cast<int>(i);
            }
        }
        return -1;
    };
    check(position(74) < position(106), "cutoff coarse before fine");
    check(position(14) < position(15) && position(22) < position(23),
          "tune coarse before fine");
    check(position(114) < position(77) && position(77) < position(115),
          "LFO 1 destination, coarse, fine");
    check(position(112) < position(110) && position(110) < position(116),
          "LFO 2 destination, coarse, fine");
    check(position(114) < position(3) && position(112) < position(3)
                  && position(3) < position(9),
          "the LFOs' destinations, the wheel's destination, its amount");
    // the switches read as the panel's positions
    for (const Message &m : messages) {
        switch (m.cc) {
        case 20:
        case 21:
        case 113:
        case 111:
        case 114:
        case 112:
        case 3:
            check(m.value % 32 == 0,
                  "a four-way switch sits at 0, 32, 64 or 96: CC "
                          + std::to_string(m.cc));
            break;
        case 26:
        case 29:
            check(m.value == 0 || m.value == 64 || m.value == 127,
                  "a three-way switch sits at 0, 64 or 127");
            break;
        case 30:
            check(m.value == 0 || m.value == 127,
                  "the slope switch sits at 0 or 127");
            break;
        default:
            break;
        }
    }
}

void test_cutoff_grid() {
    // CC 74 is a note: a coarse step is a semitone and the fine is the
    // 128ths of the one above it, so the pair's position is readable.
    preset_t preset;
    preset_init(&preset);
    cc_map::Knobs knobs;
    check(cc_map::apply(preset, knobs, 74, 60), "CC 74 is a preset CC");
    const float on_middle_c = preset.filter.cutoff;
    check(std::fabs(on_middle_c - 261.6256f) < 0.05f,
          "CC 74 = 60 puts the cutoff on middle C");
    check(cc_map::apply(preset, knobs, 74, 61), "CC 74 = 61 applies");
    check(std::fabs(preset.filter.cutoff / on_middle_c
                    - std::exp2(1.0f / 12.0f))
                  < 1e-4f,
          "a coarse step is a semitone");
    check(cc_map::apply(preset, knobs, 106, 64), "CC 106 applies");
    check(std::fabs(preset.filter.cutoff / on_middle_c
                    - std::exp2((1.0f + 64.0f / 128.0f) / 12.0f))
                  < 1e-4f,
          "the fine is the 128ths of a semitone");
}

// An LFO's switch and its delay knob: five destinations at the panel's five
// positions, the first four where the four-way had them, and a delay that is
// none at the knob's bottom.
void test_lfo() {
    preset_t preset;
    preset_init(&preset);
    cc_map::Knobs knobs = cc_map::knobs_of(preset);
    const struct {
        int value;
        lfo_dest_t destination;
        const char *name;
    } positions[] = {
            {0, LFO_DEST_DUTY, "0 is the pulse width"},
            {32, LFO_DEST_PITCH_2, "32 is oscillator 2's pitch"},
            {64, LFO_DEST_PITCH, "64 is the pitch"},
            {96, LFO_DEST_CUTOFF, "96 is the cutoff"},
            {127, LFO_DEST_AMPLITUDE, "127 is the amplitude"},
    };
    for (const int cc : {114, 112}) {
        const lfo_t &lfo = preset.lfo[cc == 114 ? 0 : 1];
        for (const auto &position : positions) {
            cc_map::apply(preset, knobs, static_cast<uint8_t>(cc),
                          static_cast<uint8_t>(position.value));
            check(lfo.destination == position.destination, position.name);
        }
    }
    // the amplitude's depth is the dip: both knobs at the top are all of it
    cc_map::apply(preset, knobs, 77, 127);
    cc_map::apply(preset, knobs, 115, 127);
    check(preset.lfo[0].depth == 100.0f,
          "on the amplitude both depth knobs at the top are the whole level");
    cc_map::apply(preset, knobs, 77, 64);
    cc_map::apply(preset, knobs, 115, 0);
    check(std::fabs(preset.lfo[0].depth - 50.0f) < 0.01f,
          "and Coarse at its middle is half of it");

    cc_map::apply(preset, knobs, 78, 0);
    check(preset.lfo[0].delay == 0.0f, "CC 78 at 0 is no delay");
    cc_map::apply(preset, knobs, 78, 127);
    check(preset.lfo[0].delay == 10.0f && preset.lfo[1].delay == 0.0f,
          "CC 78 at 127 is ten seconds, of LFO 1 alone");
    cc_map::apply(preset, knobs, 89, 64);
    check(std::fabs(preset.lfo[1].delay - 2.5396f) < 0.001f,
          "CC 89 is LFO 2's: the square law, a quarter of the range at the "
          "knob's middle");
}

// The wheel's switch and its amount knob: four destinations at the panel's
// four positions, and one knob whose top and unit are those of what the
// wheel moves.
void test_wheel() {
    preset_t preset;
    preset_init(&preset);
    cc_map::Knobs knobs = cc_map::knobs_of(preset);
    const struct {
        int value;
        wheel_dest_t destination;
        const char *name;
    } positions[] = {
            {0, WHEEL_DEST_LFO1_DEPTH, "0 is LFO 1's depth"},
            {32, WHEEL_DEST_LFO2_DEPTH, "32 is LFO 2's depth"},
            {64, WHEEL_DEST_CUTOFF, "64 is the cutoff"},
            {96, WHEEL_DEST_PITCH_2, "96 is oscillator 2's pitch"},
            {127, WHEEL_DEST_PITCH_2, "and so is the knob's top"},
    };
    for (const auto &position : positions) {
        check(cc_map::apply(preset, knobs, 3,
                            static_cast<uint8_t>(position.value)),
              "CC 3 is a preset CC");
        check(preset.wheel.destination == position.destination, position.name);
    }

    // the amount: a square law to the destination's top
    cc_map::apply(preset, knobs, 9, 0);
    check(preset.wheel.amount == 0.0f, "CC 9 at 0 is no amount");
    cc_map::apply(preset, knobs, 9, 127);
    check(preset.wheel.amount == 12.0f,
          "on oscillator 2's pitch the knob's top is an octave");
    cc_map::apply(preset, knobs, 9, 64);
    check(std::fabs(preset.wheel.amount - 3.0475f) < 0.001f,
          "the square law: a quarter of the top at the knob's middle");

    // a change of what the wheel moves works the amount out again from the
    // knob, in the new destination's unit
    cc_map::apply(preset, knobs, 9, 127);
    cc_map::apply(preset, knobs, 3, 64);
    check(preset.wheel.amount == 60.0f,
          "on the cutoff the knob's top is five octaves");
    cc_map::apply(preset, knobs, 114, 64); // LFO 1 on the pitch
    cc_map::apply(preset, knobs, 3, 0);
    check(std::fabs(preset.wheel.amount - 4095.0f / 256.0f) < 1e-4f,
          "on an LFO's depth the knob's top is where that LFO's own depth "
          "knobs end: just under 16 semitones on the pitch");
    cc_map::apply(preset, knobs, 114, 127); // LFO 1 on the amplitude
    check(preset.wheel.amount == 100.0f,
          "and it follows that LFO to a new destination: the whole level on "
          "the amplitude");
    cc_map::apply(preset, knobs, 112, 96); // LFO 2, which the wheel is not on
    check(preset.wheel.amount == 100.0f,
          "the other LFO's destination leaves the wheel's amount alone");

    // an amount a file holds between the knob's positions stays until
    // something the wheel is on changes
    preset_init(&preset);
    preset.wheel.destination = WHEEL_DEST_CUTOFF;
    preset.wheel.amount      = 59.53125f;
    knobs                    = cc_map::knobs_of(preset);
    cc_map::apply(preset, knobs, 114, 96);
    check(preset.wheel.amount == 59.53125f,
          "an LFO's destination does not touch a wheel that is on the cutoff");
    check(knobs.wheel_amount == 127,
          "an amount reads back as the knob position nearest it");
    preset.wheel.amount = -59.53125f;
    check(cc_map::knobs_of(preset).wheel_amount == 127,
          "and by its size: the knob has no sign");
}

void test_play_mode() {
    preset_t preset;
    preset_init(&preset);
    cc_map::Knobs knobs = cc_map::knobs_of(preset);
    // CC 5: 0 off, and the equal-ratio law from a 1/64 note at 120 BPM to
    // ten seconds
    check(cc_map::apply(preset, knobs, 5, 0) && preset.part.glide == 0.0f,
          "CC 5 at 0 turns portamento off");
    cc_map::apply(preset, knobs, 5, 1);
    check(std::fabs(preset.part.glide - 0.03125f) < 1e-7f,
          "CC 5 at 1 is 31.25 ms, a 1/64 note at 120 BPM");
    cc_map::apply(preset, knobs, 5, 127);
    check(std::fabs(preset.part.glide - 10.0f) < 1e-4f,
          "CC 5 at 127 is ten seconds");
    cc_map::apply(preset, knobs, 5, 62);
    check(std::fabs(preset.part.glide - 0.510f) < 0.005f,
          "CC 5 at 62 is about the beat at 120 BPM");
    bool equal_ratio = true;
    float previous   = 0.0f;
    for (int value = 1; value <= 127; ++value) {
        cc_map::apply(preset, knobs, 5, static_cast<uint8_t>(value));
        if (value > 1) {
            equal_ratio = equal_ratio
                          && std::fabs(preset.part.glide / previous - 1.04684f)
                                     < 1e-3f;
        }
        previous = preset.part.glide;
    }
    check(equal_ratio, "CC 5's steps are one ratio: 4.68 % a step");

    // CC 65 is the Auto switch, thresholded at the middle
    cc_map::apply(preset, knobs, 65, 63);
    check(!preset.part.glide_auto, "CC 65 at 63 turns Auto off");
    cc_map::apply(preset, knobs, 65, 64);
    check(preset.part.glide_auto, "CC 65 at 64 turns Auto on");

    // The mode messages, and Legato's return to the mode behind it
    check(cc_map::apply(preset, knobs, 126, 0) && preset.part.mode == PLAY_MONO,
          "CC 126 is Mono Mode On");
    check(cc_map::apply(preset, knobs, 68, 127)
                  && preset.part.mode == PLAY_LEGATO,
          "CC 68 on is Legato");
    check(cc_map::apply(preset, knobs, 68, 0) && preset.part.mode == PLAY_MONO,
          "CC 68 off returns to the mode before Legato: Mono");
    check(cc_map::apply(preset, knobs, 127, 0) && preset.part.mode == PLAY_POLY,
          "CC 127 at 0 is Poly Mode On");
    check(!cc_map::apply(preset, knobs, 127, 1)
                  && preset.part.mode == PLAY_POLY,
          "CC 127 carries 0: another value does nothing");
    cc_map::apply(preset, knobs, 68, 127);
    check(cc_map::apply(preset, knobs, 68, 0) && preset.part.mode == PLAY_POLY,
          "CC 68 off returns to the Poly it left");

    // The read-back: 127 for Poly, 126 for Mono, 68 on for Legato, and the
    // mode behind Legato before it
    auto recorded = [](const preset_t &p, const cc_map::Knobs &k) {
        const std::vector<Message> messages = dump_of(p, k);
        return messages;
    };
    auto mode_of = [](const std::vector<Message> &messages, int cc) {
        for (const Message &message : messages) {
            if (message.cc == cc) {
                return static_cast<int>(message.value);
            }
        }
        return -1;
    };
    preset.part.mode = PLAY_POLY;
    {
        const std::vector<Message> m =
                recorded(preset, cc_map::knobs_of(preset));
        check(mode_of(m, 127) == 0 && mode_of(m, 68) == 0
                      && mode_of(m, 126) == -1,
              "a Poly preset reads back as Poly and the legato switch off");
    }
    preset.part.mode = PLAY_MONO;
    {
        const std::vector<Message> m =
                recorded(preset, cc_map::knobs_of(preset));
        check(mode_of(m, 126) == 0 && mode_of(m, 68) == 0
                      && mode_of(m, 127) == -1,
              "a Mono preset reads back as Mono");
    }
    preset.part.mode     = PLAY_LEGATO;
    cc_map::Knobs legato = cc_map::knobs_of(preset);
    legato.legato_return = PLAY_MONO;
    {
        const std::vector<Message> m = recorded(preset, legato);
        check(mode_of(m, 126) == 0 && mode_of(m, 68) == 127
                      && mode_of(m, 127) == -1,
              "a Legato preset reads back as its mode behind and the switch on");
    }
}

void test_round_trip() {
    // The baseline is the init preset within the knobs' reach: preset_init()
    // holds a few values no knob lands on (a decay of 0.59 s where the knob's
    // nearest is another), which is the file's resolution, not the map's.
    // One dump and apply brings it onto the knobs' positions.
    preset_t raw;
    preset_init(&raw);
    const preset_t init = preset_of(dump_of(raw, cc_map::knobs_of(raw)));
    const std::string init_diff = differences(raw, init);
    if (!init_diff.empty()) {
        std::printf("  the init preset, beyond the knobs' reach: %s\n",
                    init_diff.c_str());
    }
    check(differences(init, preset_of(dump_of(init, cc_map::knobs_of(init))))
                  .empty(),
          "a preset within the knobs' reach reads back exactly");
    const std::vector<Message> ccs = dump_of(init, cc_map::knobs_of(init));
    int trips                      = 0;
    for (const Message &which : ccs) {
        if (which.cc == 101 || which.cc == 100 || which.cc == 6) {
            continue; // the RPN is applied by the firmware, not the map
        }
        for (int value = 0; value < 128; ++value) {
            if (which.cc == 127 && value != 0) {
                continue; // Poly Mode On carries 0; any other value is none
            }
            preset_t preset     = init;
            cc_map::Knobs knobs = cc_map::knobs_of(preset);
            check(cc_map::apply(preset, knobs, which.cc,
                                static_cast<uint8_t>(value)),
                  "CC " + std::to_string(which.cc) + " is a preset CC");
            const preset_t back    = preset_of(dump_of(preset, knobs));
            const std::string diff = differences(preset, back);
            check(diff.empty(), "CC " + std::to_string(which.cc) + " = "
                                        + std::to_string(value)
                                        + " reads back: " + diff);
            ++trips;
        }
    }
    std::printf("%d round trips of one CC on the init preset\n", trips);
}

// A loaded preset: dump → apply reproduces it where knobs reach; elsewhere the
// difference is the file's own resolution, printed.
// The channel's strip: its four CCs and no other, and a dump that reads the
// strip back.
void test_strip() {
    ChannelStrip strip;
    check(strip.volume == 0.0f && strip.pan == 0.0f && std::isinf(strip.send[0])
                  && std::isinf(strip.send[1]),
          "a strip starts at unity, in the middle, its sends off");
    for (int cc = 0; cc < 128; ++cc) {
        ChannelStrip moved;
        const bool taken = cc_map::apply(moved, static_cast<uint8_t>(cc), 64);
        check(taken == (cc == 7 || cc == 10 || cc == 91 || cc == 93),
              "CC " + std::to_string(cc)
                      + " is the strip's or it is not, as the schema says");
        preset_t preset;
        preset_init(&preset);
        cc_map::Knobs knobs = cc_map::knobs_of(preset);
        check(!(taken
                && cc_map::apply(preset, knobs, static_cast<uint8_t>(cc), 64)),
              "CC " + std::to_string(cc)
                      + " is not the strip's and a "
                        "preset's both");
    }
    for (int value = 0; value < 128; ++value) {
        ChannelStrip set;
        for (const uint8_t cc : {7, 10, 91, 93}) {
            cc_map::apply(set, cc, static_cast<uint8_t>(value));
        }
        Collected collected;
        cc_map::dump(set, collect, &collected);
        check(collected.count == cc_map::strip_messages,
              "a strip's dump is its four CCs");
        // Two positions of the pan's knob are full left, so it is the strip
        // that reads back, not the position.
        ChannelStrip back;
        for (int i = 0; i < collected.count; ++i) {
            cc_map::apply(back, collected.items[i].cc,
                          collected.items[i].value);
        }
        check(back.volume == set.volume && back.pan == set.pan
                      && back.send == set.send,
              "a strip with its CCs at " + std::to_string(value)
                      + " is the strip its dump makes");
    }
}

void test_factory_preset(const char *path) {
    preset_t preset;
    std::string error;
    if (!preset_file::read(path, preset, error)) {
        check(false, std::string("read ") + path + ": " + error);
        return;
    }
    const preset_t back = preset_of(dump_of(preset, cc_map::knobs_of(preset)));
    const std::string diff = differences(preset, back);
    if (!diff.empty()) {
        std::printf("  %s: beyond the knobs' reach: %s\n", path, diff.c_str());
    }
}

} // namespace

int main(int argc, char **argv) {
    test_dump_shape();
    test_cutoff_grid();
    test_lfo();
    test_wheel();
    test_play_mode();
    test_round_trip();
    test_strip();
    for (int i = 1; i < argc; ++i) {
        test_factory_preset(argv[i]);
    }
    if (g_failures == 0) {
        std::printf("cc_map: ALL PASS\n");
        return 0;
    }
    std::printf("cc_map: FAIL (%d failures)\n", g_failures);
    return 1;
}
