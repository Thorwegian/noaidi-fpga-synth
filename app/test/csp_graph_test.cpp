// csp_graph_test.cpp — the graph's places, data types and bounds, and its
// walk, on the host
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// A small synth in the raw form: a channel array whose two LFOs move its
// pitch, a voice array where each voice reads the channel its own parameter
// picks, and a partial array at the end. The walk goes back from the partials'
// pitch and is held to what it must find; the inference is held to the data
// type and the bound of each pin.

#include <cmath>
#include <cstdio>
#include <optional>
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

// 2·|2φ − 1| − 1, a triangle from a phase in cycles
struct Triangle : Module {
    enum Pin { phase, wave, count };

    Constant two{2.0f};
    Constant minus_one{-1.0f};
    Product doubled{2};
    Sum shifted{2};
    AbsoluteValue magnitude;
    Product doubled_again{2};
    Sum lifted{2};

    Triangle() : Module(count) {
        doubled.pins[Product::operand]       = {this, phase};
        doubled.pins[Product::operand + 1]   = {&two, Constant::output};
        shifted.pins[Sum::operand]           = {&doubled, Operation::output};
        shifted.pins[Sum::operand + 1]       = {&minus_one, Constant::output};
        magnitude.pins[AbsoluteValue::input] = {&shifted, Operation::output};
        doubled_again.pins[Product::operand] = {&magnitude,
                                                AbsoluteValue::output};
        doubled_again.pins[Product::operand + 1] = {&two, Constant::output};
        lifted.pins[Sum::operand]     = {&doubled_again, Operation::output};
        lifted.pins[Sum::operand + 1] = {&minus_one, Constant::output};
        pins[wave]                    = {&lifted, Operation::output};
    }
};

// A phase is a state and a sum: the state is the place, the sum advances it.
struct Lfo : Module {
    enum Pin { rate, depth, wave, count };

    State phase; // one turn
    Sum advanced{2};
    Triangle triangle;
    Product scaled{2};

    Lfo() : Module(count) {
        phase.span                        = 1.0f;
        advanced.pins[Sum::operand]       = {&phase, State::output};
        advanced.pins[Sum::operand + 1]   = {this, rate};
        phase.pins[State::input]          = {&advanced, Operation::output};
        triangle.pins[Triangle::phase]    = {&phase, State::output};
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
        // in octaves: a bend range of 48 semitones either way, and a pitch
        // LFO's top of one octave; and in hertz, a rate of 0.1 to 20
        stated[bend]        = {DataType::real, {-4.0f, 4.0f, 0.0f}};
        stated[lfo_1_rate]  = {DataType::real, {0.1f, 20.0f, 0.0f}};
        stated[lfo_1_depth] = {DataType::real, {-1.0f, 1.0f, 0.0f}};
        stated[lfo_2_rate]  = {DataType::real, {0.1f, 20.0f, 0.0f}};
        stated[lfo_2_depth] = {DataType::real, {-1.0f, 1.0f, 0.0f}};
    }
};

struct VoiceKnobs : Parameters {
    enum Pin { channel, note, count };

    VoiceKnobs() : Parameters(count) {
        // an element's number is an integer: the channel array has sixteen
        stated[channel] = {DataType::integer, {0.0f, 15.0f, 0.0f}};
        // a MIDI note in octaves from middle C, to 1.5 cents
        stated[note] = {DataType::real,
                        {(0.0f - 60.0f) / 12.0f, (127.0f - 60.0f) / 12.0f,
                         1.5f / 1200.0f}};
    }
};

struct PartialSinks : Partials {
    enum Pin { pitch, count };

    PartialSinks() : Partials(count) {
        // a sink is a word: Q4.14, eight octaves either way
        stated[pitch] = {DataType::real, Format{18, 14}};
    }
};

// The synth, wired as a whole.
struct Synth {
    ChannelKnobs channel_knobs;
    Channel channels;
    VoiceKnobs voice_knobs;
    Voice voices;
    PartialSinks partials;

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
        voices.pins[Voice::channel_pitch]  = {&channels, Channel::pitch,
                                              &voice_knobs, VoiceKnobs::channel};
        partials.pins[PartialSinks::pitch] = {&voices, Voice::pitch};
    }
};

// ---- the walk -------------------------------------------------------------

int count_of(const std::vector<Step> &steps, Step::Kind kind, int pin,
             const Node *node) {
    for (const Step &step : steps) {
        if (step.kind == kind && step.pin == pin && step.node == node) {
            return step.count;
        }
    }
    return 0;
}

void test_the_walk() {
    const Synth synth;
    Walk walk;
    walk.from(synth.partials, PartialSinks::pitch);
    check(walk.refusals().empty(), "a synth built as described is not refused");

    const std::vector<Step> &steps = walk.steps();
    check(!steps.empty(), "the walk finds what the partials' pitch needs");
    check(count_of(steps, Step::Kind::operation, Operation::output,
                   &synth.voices.sum)
                  == 32,
          "the voice's sum is computed for thirty-two voices");
    int reads = 0;
    for (const Step &step : steps) {
        if (step.kind == Step::Kind::delay_read) {
            ++reads;
        }
    }
    check(reads == 2, "each of a channel's two LFOs reads its own phase");
    check(count_of(steps, Step::Kind::parameter, VoiceKnobs::note,
                   &synth.voice_knobs)
                  == 32,
          "the note is thirty-two values");
}

void test_met_twice() {
    const Synth synth;
    Walk walk;
    walk.from(synth.partials, PartialSinks::pitch);
    const std::size_t before = walk.steps().size();
    walk.from(synth.partials, PartialSinks::pitch);
    check(walk.steps().size() == before, "a source already computed is not");
}

// ---- the places, the data types and the bounds ----------------------------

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

void test_types_and_bounds() {
    const Synth synth;
    Inference inference;
    inference.of(synth.partials);
    check(inference.refusals().empty(),
          "a synth whose ends are stated is not refused");

    check(inference.type(synth.channels.lfo_1.phase, State::output)
                  == DataType::real,
          "a phase is a real");
    check(inference.type(synth.channels.lfo_1.triangle, Triangle::phase)
                  == DataType::real,
          "and it reaches the triangle as one");
    check(inference.type(synth.voice_knobs, VoiceKnobs::channel)
                  == DataType::integer,
          "a select's index is an integer");
    check(inference.type(synth.partials, PartialSinks::pitch) == DataType::real,
          "a partial's parameter is a real");

    // a channel's pitch: the bend's ±4 octaves and two waves of ±1
    check(same(inference.range(synth.channels, Channel::pitch), -6.0f, 6.0f),
          "a channel's pitch is ±6 octaves");
    // a voice adds its note, and a word takes eight octaves either way
    check(same(inference.range(synth.partials, PartialSinks::pitch), -11.0f,
               11.583333f),
          "a voice adds its note: -11 … +11.58 octaves");
    const Range takes = {-8.0f, 8.0f};
    const std::optional<Range> reaches =
            inference.range(synth.partials, PartialSinks::pitch);
    check(reaches
                  && (reaches->least < takes.least
                      || reaches->greatest > takes.greatest),
          "and what reaches it does not fit the word: headroom is the compiler's");
}

void test_an_integer_where_a_real_belongs() {
    // a select's index summed with a real: the two types meet at one pin
    VoiceKnobs knobs;
    Sum sum{2};
    sum.pins[Sum::operand]     = {&knobs, VoiceKnobs::channel};
    sum.pins[Sum::operand + 1] = {&knobs, VoiceKnobs::note};
    PartialSinks partials;
    partials.pins[PartialSinks::pitch] = {&sum, Operation::output};

    Inference inference;
    inference.of(partials);
    check(first_refusal(inference, Refusal::Kind::joined_types) != nullptr,
          "an integer joined to a real is refused");
}

void test_a_loop_that_settles() {
    // level = 0.5 · last + 1, which settles at 2
    State last;
    Constant half{0.5f};
    Constant one{1.0f};
    Product halved{2};
    Sum level{2};
    halved.pins[Product::operand]     = {&last, State::output};
    halved.pins[Product::operand + 1] = {&half, Constant::output};
    level.pins[Sum::operand]          = {&halved, Operation::output};
    level.pins[Sum::operand + 1]      = {&one, Constant::output};
    last.pins[State::input]           = {&level, Operation::output};

    PartialSinks partials;
    partials.pins[PartialSinks::pitch] = {&level, Operation::output};

    Inference inference;
    inference.of(partials);
    check(inference.refusals().empty(), "a loop that settles is legal");
    const std::optional<Range> settled = inference.range(last, State::output);
    check(settled && settled->greatest <= 2.0f && settled->greatest > 1.9f,
          "a loop's bound is the one it settles at");
}

void test_a_loop_that_never_settles() {
    // level = last + 1: the bound grows without end
    State last;
    Constant one{1.0f};
    Sum level{2};
    level.pins[Sum::operand]     = {&last, State::output};
    level.pins[Sum::operand + 1] = {&one, Constant::output};
    last.pins[State::input]      = {&level, Operation::output};

    PartialSinks partials;
    partials.pins[PartialSinks::pitch] = {&level, Operation::output};

    Inference inference;
    inference.of(partials);
    check(first_refusal(inference, Refusal::Kind::bound_never_settles)
                  != nullptr,
          "a loop whose bound keeps growing is refused");
}

void test_the_walks_refusals() {
    {
        // a value that depends on itself with no state between
        Sum stuck{1};
        stuck.pins[Sum::operand] = {&stuck, Operation::output};
        PartialSinks partials;
        partials.pins[PartialSinks::pitch] = {&stuck, Operation::output};
        Walk walk;
        walk.from(partials, PartialSinks::pitch);
        check(walk.refusals().size() == 1
                      && walk.refusals().front().kind
                                 == Refusal::Kind::self_dependent,
              "a value that depends on itself with no state is refused");
    }
    {
        // a fat wire onto an array of another size
        Channel channels;
        channels.size = 16;
        PartialSinks partials;
        partials.size                      = 32;
        partials.pins[PartialSinks::pitch] = {&channels, Channel::pitch};
        Walk walk;
        walk.from(partials, PartialSinks::pitch);
        check(walk.refusals().size() == 1
                      && walk.refusals().front().kind == Refusal::Kind::width,
              "thirty-two sinks onto sixteen channels is refused");
    }
    {
        // a pin left without a source
        PartialSinks partials;
        Walk walk;
        walk.from(partials, PartialSinks::pitch);
        check(walk.refusals().size() == 1
                      && walk.refusals().front().kind
                                 == Refusal::Kind::open_pin,
              "a pin that holds no source is refused");
    }
}

} // namespace

int main() {
    test_the_walk();
    test_met_twice();
    test_types_and_bounds();
    test_an_integer_where_a_real_belongs();
    test_a_loop_that_settles();
    test_a_loop_that_never_settles();
    test_the_walks_refusals();
    if (g_failures == 0) {
        std::printf("csp_graph: ALL PASS\n");
        return 0;
    }
    std::printf("csp_graph: FAIL (%d failures)\n", g_failures);
    return 1;
}
