// csp_graph_test.cpp — the raw form of the CSP graph, and its walk, on the
// host
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// A small synth in the raw form: a channel array whose two LFOs move its
// pitch, a voice array where each voice reads the channel its own parameter
// picks, and a partial array at the end. The walk goes back from the partials'
// pitch and is held to what it must find, in order and in number.

#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "csp/csp_graph.hpp"

namespace {

using namespace csp::graph;

int g_failures = 0;

void check(bool ok, const std::string &what) {
    if (!ok) {
        std::printf("FAIL %s\n", what.c_str());
        ++g_failures;
    }
}

// ---- a small synth --------------------------------------------------------

// 2·|phase| − 1
struct Triangle : Module {
    enum Pin { phase, wave, count };

    PhaseToControl bipolar;
    AbsoluteValue magnitude;
    Constant two{2.0f};
    Product doubled{2};
    Constant minus_one{-1.0f};
    Sum shifted{2};

    Triangle() : Module(count) {
        bipolar.pins[PhaseToControl::input]  = {this, phase};
        magnitude.pins[AbsoluteValue::input] = {&bipolar,
                                                PhaseToControl::output};
        doubled.pins[Product::operand] = {&magnitude, AbsoluteValue::output};
        doubled.pins[Product::operand + 1] = {&two, Operation::output};
        shifted.pins[Sum::operand]         = {&doubled, Operation::output};
        shifted.pins[Sum::operand + 1]     = {&minus_one, Operation::output};
        pins[wave]                         = {&shifted, Operation::output};
    }
};

struct Lfo : Module {
    enum Pin { rate, depth, wave, count };

    Accumulator phase;
    Triangle triangle;
    Product scaled{2};

    Lfo() : Module(count) {
        phase.pins[Accumulator::step]     = {this, rate};
        triangle.pins[Triangle::phase]    = {&phase, Accumulator::value};
        scaled.pins[Product::operand]     = {this, depth};
        scaled.pins[Product::operand + 1] = {&triangle, Triangle::wave};
        pins[wave]                        = {&scaled, Operation::output};
    }
};

struct Channel : Module {
    enum Pin {
        bend,
        lfo_1_rate,
        lfo_1_depth,
        lfo_2_rate,
        lfo_2_depth,
        pitch,
        count
    };

    Lfo lfo_1;
    Lfo lfo_2;
    Sum moved{3};

    Channel() : Module(count) {
        lfo_1.pins[Lfo::rate]        = {this, lfo_1_rate};
        lfo_1.pins[Lfo::depth]       = {this, lfo_1_depth};
        lfo_2.pins[Lfo::rate]        = {this, lfo_2_rate};
        lfo_2.pins[Lfo::depth]       = {this, lfo_2_depth};
        moved.pins[Sum::operand]     = {this, bend};
        moved.pins[Sum::operand + 1] = {&lfo_1, Lfo::wave};
        moved.pins[Sum::operand + 2] = {&lfo_2, Lfo::wave};
        pins[pitch]                  = {&moved, Operation::output};
    }
};

struct Voice : Module {
    enum Pin { note, channel_pitch, pitch, count };

    Sum sum{2};

    Voice() : Module(count) {
        sum.pins[Sum::operand]     = {this, note};
        sum.pins[Sum::operand + 1] = {this, channel_pitch};
        pins[pitch]                = {&sum, Operation::output};
    }
};

struct ChannelKnobs : Parameters {
    enum Pin { bend, lfo_1_rate, lfo_1_depth, lfo_2_rate, lfo_2_depth, count };

    ChannelKnobs() : Parameters(count) {
        // octaves: a bend range of 48 semitones either way
        // (preset_units.hpp:90), and a pitch LFO's top of one octave
        // (param_conventions.md, LFO to cutoff and pitch)
        stated[bend] = {Carried::control, Requirement{-4.0f, 4.0f, 0.0f}};
        // the wish, in hertz: the compiler turns it into steps a pass
        stated[lfo_1_rate] = {Carried::control, Requirement{0.1f, 20.0f, 0.0f}};
        stated[lfo_1_depth] = {Carried::control,
                               Requirement{-1.0f, 1.0f, 0.0f}};
        stated[lfo_2_rate] = {Carried::control, Requirement{0.1f, 20.0f, 0.0f}};
        stated[lfo_2_depth] = {Carried::control,
                               Requirement{-1.0f, 1.0f, 0.0f}};
    }
};

struct VoiceKnobs : Parameters {
    enum Pin { channel, note, count };

    VoiceKnobs() : Parameters(count) {
        // a MIDI note, in octaves from middle C (sound_engine.cpp note_word)
        // an element's number: an integer, and the channel array has sixteen
        stated[channel] = {Carried::integer, Requirement{0.0f, 15.0f, 1.0f}};
        // the note's range, and the finest pitch a person hears, 1.5 cents
        stated[note] = {Carried::control,
                        Requirement{(0.0f - 60.0f) / 12.0f,
                                    (127.0f - 60.0f) / 12.0f, 1.5f / 1200.0f}};
    }
};

struct Partials : Sinks {
    enum Pin { pitch, count };

    Partials() : Sinks(count) {
        // a sink is a word, Q4.14: eight octaves either way
        stated[pitch] = {Carried::control, Limit{-8.0f, 8.0f}};
    }
};

// The synth, wired as a whole.
struct Synth {
    ChannelKnobs channel_knobs;
    Channel channels;
    VoiceKnobs voice_knobs;
    Voice voices;
    Partials partials;

    Synth() {
        channel_knobs.size = 16;
        channels.size      = 16;
        voice_knobs.size   = 32;
        voices.size        = 32;
        partials.size      = 32;

        channels.pins[Channel::bend] = {&channel_knobs, ChannelKnobs::bend};
        channels.pins[Channel::lfo_1_rate]  = {&channel_knobs,
                                               ChannelKnobs::lfo_1_rate};
        channels.pins[Channel::lfo_1_depth] = {&channel_knobs,
                                               ChannelKnobs::lfo_1_depth};
        channels.pins[Channel::lfo_2_rate]  = {&channel_knobs,
                                               ChannelKnobs::lfo_2_rate};
        channels.pins[Channel::lfo_2_depth] = {&channel_knobs,
                                               ChannelKnobs::lfo_2_depth};
        voices.pins[Voice::note]            = {&voice_knobs, VoiceKnobs::note};
        // each voice reads the channel its own select picks
        voices.pins[Voice::channel_pitch] = {&channels, Channel::pitch,
                                             &voice_knobs, VoiceKnobs::channel};
        partials.pins[Partials::pitch]    = {&voices, Voice::pitch};
    }
};

// ---- the tests ------------------------------------------------------------

int count_of(const std::vector<Step> &steps, Step::Kind kind, int pin,
             const Node *node) {
    for (const Step &step : steps) {
        if (step.kind == kind && step.pin == pin && step.node == node) {
            return step.count;
        }
    }
    return 0;
}

void test_a_synth() {
    const Synth synth;
    Walk walk;
    walk.from(synth.partials, Partials::pitch);
    check(walk.refusals().empty(), "a synth built as described is not refused");

    const std::vector<Step> &steps = walk.steps();
    int operations                 = 0;
    int elements                   = 0;
    for (const Step &step : steps) {
        if (step.kind == Step::Kind::operation) {
            ++operations;
            elements += step.count;
        }
    }
    check(operations == 14, "fourteen components: seven for each of two LFOs");
    check(elements == 240,
          "sixteen of each channel's, thirty-two of the voice's");

    // the voice's sum is the last thing computed, and the select before it
    check(steps.back().kind == Step::Kind::operation
                  && steps.back().count == 32,
          "the voice's sum is computed last, thirty-two times");
    const Step &select = steps[steps.size() - 2];
    check(select.kind == Step::Kind::select && select.node == &synth.channels,
          "a select picks the channel for every voice");
    check(select.count == 32, "one pick for each voice");

    // a component both LFOs share would be computed once; here the two LFOs
    // have separate insides, so both are computed
    int phase_steps = 0;
    for (const Step &step : steps) {
        if (step.node == &synth.channels.lfo_1.phase
            || step.node == &synth.channels.lfo_2.phase) {
            ++phase_steps;
        }
    }
    check(phase_steps == 2, "each of a channel's two LFOs has its own phase");

    // the firmware's pins, and the constants
    check(count_of(steps, Step::Kind::parameter, ChannelKnobs::bend,
                   &synth.channel_knobs)
                  == 16,
          "the bend is sixteen values");
    check(count_of(steps, Step::Kind::parameter, VoiceKnobs::note,
                   &synth.voice_knobs)
                  == 32,
          "the note is thirty-two values");
    int constants = 0;
    for (const Step &step : steps) {
        if (step.kind == Step::Kind::constant) {
            ++constants;
        }
    }
    check(constants == 4,
          "the triangle's two constants, once for each of two LFOs");
}

void test_met_twice() {
    // a source met twice is computed once: the same sink twice is the second
    // time free, and both LFOs read the same triangle shape
    const Synth synth;
    Walk walk;
    walk.from(synth.partials, Partials::pitch);
    const std::size_t before = walk.steps().size();
    walk.from(synth.partials, Partials::pitch);
    check(walk.steps().size() == before,
          "a source already computed is not computed again");
}

void test_a_still_sink() {
    // the same source into every channel: one value, and no refusal
    Synth synth;
    const Constant full{1.0f};
    synth.channels.pins[Channel::lfo_1_depth] = {&full, Operation::output};
    Walk walk;
    walk.from(synth.partials, Partials::pitch);
    check(walk.refusals().empty(), "a still sink is not a fat wire");
    check(count_of(walk.steps(), Step::Kind::constant, Operation::output, &full)
                  == 1,
          "the same source for every element is computed once");
}

void test_feedback_through_a_delay() {
    // level = last + rate
    Delay last;
    Sum level{2};
    Parameters rate{1};
    level.pins[Sum::operand]     = {&last, Delay::output};
    level.pins[Sum::operand + 1] = {&rate, 0};
    last.pins[Delay::input]      = {&level, Operation::output};

    Partials partials;
    partials.pins[Partials::pitch] = {&level, Operation::output};
    Walk walk;
    walk.from(partials, Partials::pitch);
    check(walk.refusals().empty(), "a feedback loop through a z⁻¹ is legal");
    const std::vector<Step> &steps = walk.steps();
    check(steps.front().kind == Step::Kind::delay_read,
          "the z⁻¹ is read before what it feeds is computed");
    check(steps.back().kind == Step::Kind::delay_write,
          "the z⁻¹ is written after it");
}

void test_the_refusals() {
    {
        // a value that depends on itself with no z⁻¹ between
        Sum stuck{1};
        stuck.pins[Sum::operand] = {&stuck, Operation::output};
        Partials partials;
        partials.pins[Partials::pitch] = {&stuck, Operation::output};
        Walk walk;
        walk.from(partials, Partials::pitch);
        check(walk.refusals().size() == 1
                      && walk.refusals().front().kind
                                 == Refusal::Kind::self_dependent,
              "a value that depends on itself with no z⁻¹ between is refused");
    }
    {
        // a fat wire onto an array of another size
        Channel channels;
        channels.size = 16;
        Partials partials;
        partials.size                  = 32;
        partials.pins[Partials::pitch] = {&channels, Channel::pitch};
        Walk walk;
        walk.from(partials, Partials::pitch);
        check(walk.refusals().size() == 1
                      && walk.refusals().front().kind == Refusal::Kind::width,
              "thirty-two sinks onto sixteen channels is refused");
    }
    {
        // a pin left without a source
        Partials partials;
        Walk walk;
        walk.from(partials, Partials::pitch);
        check(walk.refusals().size() == 1
                      && walk.refusals().front().kind
                                 == Refusal::Kind::open_pin,
              "a pin that holds no source is refused");
    }
}

// ---- units and ranges -----------------------------------------------------

const Refusal *first_refusal(const Inference &inference, Refusal::Kind kind) {
    for (const Refusal &refusal : inference.refusals()) {
        if (refusal.kind == kind) {
            return &refusal;
        }
    }
    return nullptr;
}

bool same(const std::optional<Range> &range, float least, float greatest) {
    return range && std::abs(range->least - least) < 1e-4f
           && std::abs(range->greatest - greatest) < 1e-4f;
}

void test_units_and_ranges() {
    const Synth synth;
    Inference inference;
    inference.of(synth.partials);
    check(inference.refusals().empty(),
          "a synth whose ends are stated is refused nothing");

    // the accumulator's step is a control value and its source a phase
    check(inference.carried(synth.channels.lfo_1.phase, Accumulator::step)
                  == Carried::control,
          "an accumulator's step is a control value");
    check(inference.carried(synth.channels.lfo_1.phase, Accumulator::value)
                  == Carried::integer,
          "an accumulator's source is an integer");
    check(inference.carried(synth.channels.lfo_1.triangle.bipolar,
                            PhaseToControl::input)
                  == Carried::integer,
          "a phase reaches the cast");
    check(inference.carried(synth.channels.lfo_1.triangle.bipolar,
                            PhaseToControl::output)
                  == Carried::control,
          "and comes out a control value");

    // a channel's pitch, in octaves: the bend and two LFOs of ±1
    check(same(inference.range(synth.channels, Channel::pitch), -6.0f, 6.0f),
          "a channel's pitch is ±6 octaves: the bend's ±4 and two of ±1");
    check(same(inference.range(synth.partials, Partials::pitch), -11.0f,
               11.583333f),
          "a voice adds its note to the channel's: −11 … +11.58 octaves");
}

void test_a_phase_where_a_control_value_belongs() {
    Accumulator phase;
    AbsoluteValue magnitude;
    magnitude.pins[AbsoluteValue::input] = {&phase, Accumulator::value};
    Partials partials;
    partials.pins[Partials::pitch] = {&magnitude, AbsoluteValue::output};

    Inference inference;
    inference.of(partials);
    check(first_refusal(inference, Refusal::Kind::carries) != nullptr,
          "a phase joined to an absolute value is refused");
}

void test_a_loop_that_settles() {
    // level = 0.5 · last + 1, which settles at 2
    Delay last;
    Constant half{0.5f};
    Constant one{1.0f};
    Product halved{2};
    Sum level{2};
    halved.pins[Product::operand]     = {&last, Delay::output};
    halved.pins[Product::operand + 1] = {&half, Constant::output};
    level.pins[Sum::operand]          = {&halved, Operation::output};
    level.pins[Sum::operand + 1]      = {&one, Constant::output};
    last.pins[Delay::input]           = {&level, Operation::output};

    Partials partials;
    partials.pins[Partials::pitch] = {&level, Operation::output};

    Inference inference;
    inference.of(partials);
    check(inference.refusals().empty(),
          "a feedback loop that settles is legal");
    const std::optional<Range> settled = inference.range(last, Delay::output);
    check(settled && settled->greatest <= 2.0f && settled->greatest > 1.9f,
          "a feedback loop's range is the one it settles at");
}

void test_a_loop_that_never_settles() {
    // level = last + 1: the range grows without end
    Delay last;
    Constant one{1.0f};
    Sum level{2};
    level.pins[Sum::operand]     = {&last, Delay::output};
    level.pins[Sum::operand + 1] = {&one, Constant::output};
    last.pins[Delay::input]      = {&level, Operation::output};

    Partials partials;
    partials.pins[Partials::pitch] = {&level, Operation::output};

    Inference inference;
    inference.of(partials);
    check(first_refusal(inference, Refusal::Kind::range_never_settles)
                  != nullptr,
          "a feedback loop whose range keeps growing is refused");
}

} // namespace

int main() {
    test_a_synth();
    test_met_twice();
    test_a_still_sink();
    test_feedback_through_a_delay();
    test_the_refusals();
    test_units_and_ranges();
    test_a_phase_where_a_control_value_belongs();
    test_a_loop_that_settles();
    test_a_loop_that_never_settles();
    if (g_failures == 0) {
        std::printf("csp_graph: ALL PASS\n");
        return 0;
    }
    std::printf("csp_graph: FAIL (%d failures)\n", g_failures);
    return 1;
}
