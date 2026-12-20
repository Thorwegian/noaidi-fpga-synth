// csp_graph_test.cpp — the CSP graph on the host, to Revision D
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// The example is an envelope: an aim of 1.3, a sustain and a zero, three
// rates, a level and a stage. The level is a state whose bound nothing states:
// the walk closes the loop on the bound of its source, with the level itself
// taken as unknown, and gets 1.3.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <deque>
#include <initializer_list>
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

constexpr float step      = 1.0f / 16384.0f;   // Q4.14's smallest increment
constexpr float fine_step = 1.0f / 1048576.0f; // 2^-20
constexpr float rate_step =
        1.0f / 1048576.0f; // 2^-20: an attack of ten seconds
constexpr float target_step =
        1.0f / 1024.0f; // 2^-10: -60 dB at six decibels a bit

Bound real_bound(float magnitude, float increment, bool is_signed) {
    Bound bound;
    bound.magnitude = magnitude;
    bound.step      = increment;
    bound.sign      = is_signed ? Sign::either : Sign::non_negative;
    return bound;
}

Bound natural_max(int top) {
    Bound bound;
    bound.max = top;
    return bound;
}

bool close(float a, float b, float tolerance) {
    return std::abs(a - b) <= tolerance;
}

bool is(const std::optional<Bound> &bound, float magnitude, float increment,
        bool is_signed, float tolerance = 1e-6f) {
    return bound && close(bound->magnitude, magnitude, tolerance)
           && close(bound->step, increment, increment * 1e-3f)
           && bound->can_be_negative() == is_signed;
}

// The diagram a test builds its operations in: the outermost operation, whose
// pins are the parameters the test declares on it. The worked examples are
// subclasses of the base type, which is the real shape.
struct Diagram : Operation {};

// Parameters a test numbers where it has no names for them: sources of its
// diagram, each stating its bound.
struct Knobs {
    Knobs(Operation &diagram, std::initializer_list<Stated> stated) {
        for (const Stated &one : stated) {
            pins.emplace_back(diagram, Side::source, one);
        }
    }

    Pin &operator[](std::size_t at) {
        return pins[at];
    }

    std::deque<Pin> pins;
};

// The walk of a diagram, from every sink of it that is fed, or from one sink.
Inference walk(const Operation &diagram) {
    Inference inference;
    inference.of(diagram);
    return inference;
}

Inference walk(const Pin &sink) {
    Inference inference;
    inference.from(sink);
    return inference;
}

// ---- the example: an envelope --------------------------------------------

// An envelope's segments side by side, a wide pin: the level each stage heads
// for and the rate it goes there at. Passing through a wall its pins state
// nothing; as parameters they state their bounds and how many there are.
struct Segments {
    explicit Segments(Operation &owner)
        : target_attack{owner}, target_decay{owner}, target_release{owner},
          rate_attack{owner}, rate_decay{owner}, rate_release{owner} {}

    Segments(Operation &diagram, int count)
        : // a target is a level the envelope heads for, so the three share
          // one range, that of the level
          target_attack{diagram, target(count)},
          target_decay{diagram, target(count)},
          target_release{diagram, target(count)},
          // a rate is the share of the distance a pass covers, and its step
          // is what makes a ten second attack reachable
          rate_attack{diagram, rate(count)}, rate_decay{diagram, rate(count)},
          rate_release{diagram, rate(count)} {}

    static Stated target(int count) {
        return {DataType::real, real_bound(2.0f, target_step, false), count};
    }

    static Stated rate(int count) {
        return {DataType::real, real_bound(1.0f, rate_step, false), count};
    }

    Source target_attack;
    Source target_decay;
    Source target_release;
    Source rate_attack;
    Source rate_decay;
    Source rate_release;
};

// The pins of the wide pin, for what is said of each in turn.
constexpr std::array<Source Segments::*, 6> segment_pins{
        &Segments::target_attack,  &Segments::target_decay,
        &Segments::target_release, &Segments::rate_attack,
        &Segments::rate_decay,     &Segments::rate_release};

// A wide pin wired to a wide pin, pin for pin.
void connect(Segments &fed, const Segments &from) {
    for (const auto pin : segment_pins) {
        fed.*pin = from.*pin;
    }
}

// What the firmware provides to one voice's envelope: the key, and the
// segments.
struct EnvelopeKnobs {
    explicit EnvelopeKnobs(Operation &diagram, int count = 1)
        : // the key: down is 1 and up is 0, a set of two
          gate{diagram, {DataType::natural, natural_max(1), count}},
          segments{diagram, count} {}

    Source gate;
    Segments segments;
};

// What the diagram provides to the partials: the gain, in the platform's word.
struct GainSink {
    // a magnitude of 8 at a step of 2^-14, which is Q4.14: the word's values
    // are less than 8
    explicit GainSink(Operation &diagram, int count = 1,
                      Overflow overflow = Overflow::refuse)
        : gain{diagram,
               {DataType::real, real_bound(8.0f, step, true), count},
               overflow} {}

    Sink gain;
};

// A sink that carries a count, where a natural's bound is its max.
struct CountSink {
    CountSink(Operation &diagram, int top)
        : number{diagram, {DataType::natural, natural_max(top)}} {}

    Sink number;
};

// A sink with two values: one in the platform's word, one finer.
struct WideSink {
    explicit WideSink(Operation &diagram)
        : coarse{diagram, {DataType::real, real_bound(8.0f, step, true)}},
          fine{diagram, {DataType::real, real_bound(8.0f, fine_step, true)}} {}

    Sink coarse;
    Sink fine;
};

// An envelope: an operation that holds its delays and its computations as
// members. Its sources are what it is given and its sink is the level. It knows
// nothing of what is wired to it, or of how many of it there are.
struct EnvelopeCard : Operation {
    Source gate{*this};
    Segments segments{*this};
    Sink output{*this};

    // The stages, by name: the constant that stands for one and the entry the
    // tables of targets and rates hold for it are both written with it.
    enum Stage { attack, decay, release };

    Delay level{Overflow::saturate}; // a level takes the edge
    Delay stage;     // a state of its own: the diagram drives the machine
    Delay last_gate; // the gate a pass ago, to tell a key going down

    Constant attack_stage{DataType::natural, attack, natural_max(release)};
    Constant decay_stage{DataType::natural, decay, natural_max(release)};
    Constant release_stage{DataType::natural, release, natural_max(release)};

    Multiplexer target{3};
    Multiplexer rate{3};

    // each pass the level covers the rate's share of the distance to its target
    Value distance     = target.result - level;
    Value step_product = rate.result * distance;
    Value raised       = level + step_product;

    Value reached = level > 1.0f;     // at or above full scale
    Value pressed = gate > last_gate; // the pass in which the key goes down

    Multiplexer while_held{2};      // at full scale it is decay, else it stays
    Multiplexer unless_released{2}; // the gate up is release
    Multiplexer next_stage{2};      // and a key going down is attack

    EnvelopeCard() {
        target.pin_index      = stage.result;
        target.value(attack)  = segments.target_attack;
        target.value(decay)   = segments.target_decay;
        target.value(release) = segments.target_release;

        rate.pin_index      = stage.result;
        rate.value(attack)  = segments.rate_attack;
        rate.value(decay)   = segments.rate_decay;
        rate.value(release) = segments.rate_release;

        level     = raised;
        last_gate = gate;

        // the stage is not looked up to find what follows it: a key going down
        // is attack, the gate up is release, and a held key goes on to decay at
        // full scale and otherwise stays where it is
        while_held.pin_index = reached;
        while_held.value(0)  = stage.result;
        while_held.value(1)  = decay_stage.result;

        unless_released.pin_index = gate;
        unless_released.value(0)  = release_stage.result;
        unless_released.value(1)  = while_held.result;

        next_stage.pin_index = pressed;
        next_stage.value(0)  = unless_released.result;
        next_stage.value(1)  = attack_stage.result;
        stage                = next_stage.result;

        output = level;
    }
};

// An envelope given its knobs, pin for pin.
void connect(EnvelopeCard &card, EnvelopeKnobs &knobs) {
    card.gate = knobs.gate;
    connect(card.segments, knobs.segments);
}

// The envelope as a diagram of its own: the knobs, one card and the sink.
struct Envelope : Operation {
    EnvelopeKnobs knobs{*this};
    GainSink sink{*this};
    EnvelopeCard card;

    Envelope() {
        connect(card, knobs);
        sink.gain = card.output;

        label(knobs.gate, "gate");
        label(knobs.segments.target_attack, "target_attack");
        label(knobs.segments.target_decay, "target_decay");
        label(knobs.segments.target_release, "target_release");
        label(knobs.segments.rate_attack, "rate_attack");
        label(knobs.segments.rate_decay, "rate_decay");
        label(knobs.segments.rate_release, "rate_release");
        label(card.level.result, "level");
        label(card.stage.result, "stage");
        label(card.last_gate.result, "last_gate");
        label(card.target.result, "target");
        label(card.rate.result, "rate");
        label(card.reached, "full");
        label(card.pressed, "pressed");
        label(sink.gain, "gain");
    }
};

// ---- the LFO: a phase, a fold and the wave --------------------------------

// The LFO's knob: the rate the phase advances at, one turn a second at most.
struct LfoKnobs {
    explicit LfoKnobs(Operation &diagram)
        : rate{diagram, {DataType::real, real_bound(1.0f, rate_step, false)}} {}

    Source rate;
};

// The LFO's sink: the wave, in the platform's word.
struct WaveSink {
    explicit WaveSink(Operation &diagram)
        : wave{diagram, {DataType::real, real_bound(8.0f, step, true)}} {}

    Sink wave;
};

// A triangle from a phase in one turn: the phase, one half less, folded, four
// times, one less. The phase wraps at the turn, which is what keeps it there;
// the model does not know the wrap, and closes the sum on the rate.
struct Lfo : Operation {
    LfoKnobs knobs{*this};
    WaveSink sink{*this};

    Delay phase{Overflow::wrap}; // a phase goes round

    Value advance = phase + knobs.rate; // a sum that wraps at the turn
    Value offset  = phase - 0.5f;       // a constant's bound is its value
    Value folded  = abs(offset);
    Value scaled  = 4.0f * folded;
    Value wave    = scaled - 1.0f;

    Lfo() {
        phase     = advance;
        sink.wave = wave;

        label(knobs.rate, "rate");
        label(phase.result, "phase");
        label(sink.wave, "wave");
    }
};

// ---- voices and channels: a stack that selects from a stack ---------------

// The instrument's own counts, so that the example is about something.
constexpr int channel_count = 16;
constexpr int voice_count   = 32;

// What every channel provides: its cutoff, and the three targets of its
// envelope side by side, a wide pin.
struct ChannelKnobs {
    explicit ChannelKnobs(Operation &diagram)
        : cutoff{diagram,
                 {DataType::real, real_bound(8.0f, step, true), channel_count}},
          target_attack{diagram, target()}, target_decay{diagram, target()},
          target_release{diagram, target()} {}

    static Stated target() {
        return {DataType::real, real_bound(2.0f, target_step, false),
                channel_count};
    }

    Source cutoff;
    Source target_attack;
    Source target_decay;
    Source target_release;
};

// What every voice is given: the channel it plays on, and the stage its
// envelope is in, which is a parameter here to keep the example to the
// selection.
struct VoiceKnobs {
    explicit VoiceKnobs(Operation &diagram)
        : channel{diagram,
                  {DataType::natural, natural_max(channel_count - 1),
                   voice_count}},
          stage{diagram, {DataType::natural, natural_max(2), voice_count}} {}

    Source channel;
    Source stage;
};

// What every voice gives: its channel's cutoff, and the target its envelope
// heads for.
struct VoiceSink {
    explicit VoiceSink(Operation &diagram)
        : cutoff{diagram,
                 {DataType::real, real_bound(8.0f, step, true), voice_count}},
          target{diagram,
                 {DataType::real, real_bound(2.0f, target_step, false),
                  voice_count}} {}

    Sink cutoff;
    Sink target;
};

struct Voices : Operation {
    ChannelKnobs channels{*this};
    VoiceKnobs knobs{*this};
    VoiceSink sink{*this};

    Multiplexer cutoff{1}; // one pin, of the channel the voice plays on
    Multiplexer target{3}; // of that channel, the pin the stage says

    Voices() {
        cutoff.operation_index = knobs.channel;
        cutoff.value(0)        = channels.cutoff;

        target.operation_index = knobs.channel;
        target.pin_index       = knobs.stage;
        target.value(0)        = channels.target_attack;
        target.value(1)        = channels.target_decay;
        target.value(2)        = channels.target_release;

        sink.cutoff = cutoff.result;
        sink.target = target.result;

        label(knobs.channel, "channel");
        label(knobs.stage, "stage");
        label(channels.cutoff, "channel_cutoff");
        label(channels.target_attack, "target_attack");
        label(channels.target_decay, "target_decay");
        label(channels.target_release, "target_release");
        label(sink.cutoff, "cutoff");
        label(sink.target, "target");
    }
};

// ---- the bound the walk gives --------------------------------------------

void test_the_level_closes_on_its_source() {
    Envelope envelope;
    Inference inference;
    inference.of(envelope);

    const std::optional<Bound> bound =
            inference.bound(envelope.card.level.result);
    check(is(bound, 2.0f, rate_step * target_step, false),
          "the level's bound is the aim, and its step is the rates' multiplied");
    check(bits(*bound, DataType::real) == 1 + 30,
          "and that takes 31 bits: one of extent and 30 of fraction");
    check(inference.notes().empty(),
          "the level's write is four where the level holds two, and the level "
          "saturates rather than refusing it");
    check(envelope.card.level.operand.overflow == Overflow::saturate,
          "a level takes the edge");
}

void test_the_stage_is_the_set_it_selects() {
    Envelope envelope;
    Inference inference;
    inference.of(envelope);

    check(inference.type(envelope.card.stage.result) == DataType::natural,
          "a stage is a natural, so its bound is a count");
    const std::optional<Bound> stage =
            inference.bound(envelope.card.stage.result);
    check(stage && stage->max == 2,
          "the stage's set runs from zero to two, three values");
    check(stage && bits(*stage, DataType::natural) == 2,
          "and two bits hold them");
    const std::optional<Bound> reached = inference.bound(envelope.card.reached);
    check(reached && reached->max == 1
                  && bits(*reached, DataType::natural) == 1,
          "a comparator's set is a bit, and it takes one bit");
}

void test_the_gate_drives_the_stage() {
    Envelope envelope;
    Inference inference;
    inference.of(envelope);

    const std::optional<Bound> key = inference.bound(envelope.knobs.gate);
    check(key && key->max == 1 && bits(*key, DataType::natural) == 1,
          "the gate's set is a bit, and it takes one bit");
    check(inference.type(envelope.knobs.gate) == DataType::natural,
          "and a natural, since it selects");

    // a key going down is told from the gate and its last value, and the stage
    // keeps its own value where nothing moves it
    const std::optional<Bound> last_gate =
            inference.bound(envelope.card.last_gate.result);
    check(last_gate && last_gate->max == 1,
          "the gate a pass ago is the gate's set");
    const std::optional<Bound> pressed = inference.bound(envelope.card.pressed);
    check(pressed && pressed->max == 1
                  && bits(*pressed, DataType::natural) == 1,
          "a key going down is a truth, and it takes one bit");
    const std::optional<Bound> while_held =
            inference.bound(envelope.card.while_held.result);
    check(while_held && while_held->max == 2,
          "a stage that stays or goes on to decay is one of the three stages");
    const std::optional<Bound> next_stage =
            inference.bound(envelope.card.next_stage.result);
    check(next_stage && next_stage->max == 2,
          "and so is the stage's next value");
    check(inference.notes().empty(),
          "a state that keeps its own value closes, and nothing is refused");
}

void test_the_words_bits() {
    const Bound gain = real_bound(8.0f, step, true);
    check(bits(gain, DataType::real) == 18,
          "Q4.14: a sign, three magnitude bits and fourteen of fraction");
    Bound unsigned_gain = gain;
    unsigned_gain.sign  = Sign::non_negative;
    check(bits(unsigned_gain, DataType::real) == 17,
          "and unsigned, it is one bit shorter");
    check(bits(real_bound(1.3f, step * step, false), DataType::real) == 29,
          "the level takes 29");

    Bound two_values;
    two_values.max = 1;
    check(bits(two_values, DataType::natural) == 1,
          "a gate holds two values and takes one bit");
    Bound three_values;
    three_values.max = 2;
    check(bits(three_values, DataType::natural) == 2,
          "three stages take two bits");
    Bound voices;
    voices.max = 31;
    check(bits(voices, DataType::natural) == 5,
          "thirty-two voices take five bits");
}

// ---- the rules, one at a time --------------------------------------------

struct TwoKnobs {
    TwoKnobs(Operation &diagram, float magnitude_a, bool signed_a,
             float magnitude_b, bool signed_b)
        : a{diagram, {DataType::real, real_bound(magnitude_a, step, signed_a)}},
          b{diagram,
            {DataType::real, real_bound(magnitude_b, step, signed_b)}} {}

    Source a;
    Source b;
};

void test_a_sum_adds_magnitudes() {
    Diagram d;
    TwoKnobs knobs{d, 8.0f, false, 8.0f, false};
    Sum sum{2};
    sum.operands[0] = knobs.a;
    sum.operands[1] = knobs.b;
    GainSink sink{d};
    sink.gain = sum.result;

    const Inference inference = walk(sink.gain);
    check(is(inference.bound(sum.result), 16.0f, step, false),
          "a sum of two magnitudes of 8 has a magnitude of 16, and stays unsigned");
    const std::vector<std::string> &notes = inference.notes();
    check(notes.size() == 1
                  && notes[0].find(
                             "does not fit the location it is written into")
                             != std::string::npos,
          "and sixteen does not fit the word of eight it is written into");

    GainSink direct{d};
    direct.gain         = knobs.a;
    const Inference one = walk(direct.gain);
    check(one.notes().empty(),
          "a word written into a word fits, and the walk says nothing");

    // the same sum into a sink that permits the shrink is no fault at all
    GainSink clipping{d, 1, Overflow::saturate};
    clipping.gain             = sum.result;
    const Inference permitted = walk(clipping.gain);
    check(permitted.notes().empty(),
          "a sink that saturates permits the magnitude to shrink at its pin");
}

void test_the_minimum_of_unsigned_is_smaller() {
    Diagram d;
    TwoKnobs knobs{d, 8.0f, false, 1.0f, false};
    Minimum smaller{2};
    smaller.operands[0] = knobs.a;
    smaller.operands[1] = knobs.b;
    Maximum larger{2};
    larger.operands[0] = knobs.a;
    larger.operands[1] = knobs.b;
    Sum both{2};
    both.operands[0] = smaller.result;
    both.operands[1] = larger.result;
    GainSink sink{d};
    sink.gain = both.result;

    const Inference inference = walk(sink.gain);
    check(is(inference.bound(smaller.result), 1.0f, step, false),
          "a minimum of two unsigned values keeps the smaller magnitude");
    check(is(inference.bound(larger.result), 8.0f, step, false),
          "a maximum keeps the larger");
}

void test_a_signed_operand_makes_the_sum_signed() {
    Diagram d;
    TwoKnobs knobs{d, 8.0f, false, 2.0f, true};
    Sum sum{2};
    sum.operands[0] = knobs.a;
    sum.operands[1] = knobs.b;
    GainSink sink{d};
    sink.gain = sum.result;

    const Inference inference = walk(sink.gain);
    check(is(inference.bound(sum.result), 10.0f, step, true),
          "a signed operand makes the sum signed");
}

void test_the_recognised_constants() {
    Diagram d;
    // a product by zero is zero even of a value whose bound is unknown, and a
    // product by minus one is a negation, not a product
    TwoKnobs knobs{d, 8.0f, false, 1.0f, false};
    Delay level;
    Constant zero{0.0f};
    Constant minus_one{-1.0f};

    Product annihilated{2};
    annihilated.operands[0] = level.result;
    annihilated.operands[1] = zero.result;

    Product negated{2};
    negated.operands[0] = knobs.a;
    negated.operands[1] = minus_one.result;

    Sum both{2};
    both.operands[0] = annihilated.result;
    both.operands[1] = negated.result;
    GainSink sink{d};
    sink.gain = both.result;

    const Inference inference       = walk(sink.gain);
    const std::optional<Bound> none = inference.bound(annihilated.result);
    check(none && none->magnitude == 0.0f && !none->can_be_negative(),
          "a product by zero is zero, whatever the other factor's bound");
    check(is(inference.bound(negated.result), 8.0f, step, true),
          "a product by minus one is a negation: the same magnitude, now signed");
}

void test_a_natural_where_a_real_belongs() {
    Envelope envelope;
    envelope.card.unless_released.pin_index = envelope.card.distance;

    Inference inference;
    inference.of(envelope);
    bool noted = false;
    for (const std::string &note : inference.notes()) {
        if (note.find("data types") != std::string::npos) {
            noted = true;
        }
    }
    check(noted, "a real where a multiplexer's index belongs is noted");
}

// ---- what the walk gives, for a person to read ---------------------------

void show(const char *what, const Inference &inference, const Pin &pin) {
    const std::optional<Bound> bound   = inference.bound(pin);
    const std::optional<DataType> kind = inference.type(pin);
    if (!bound || !kind) {
        std::printf("%-26s %12s\n", what, "no bound");
        return;
    }
    const int width = bits(*bound, *kind);
    if (*kind == DataType::natural) {
        std::printf("%-26s %12d %12s  %-9s %3d bit%s\n", what, bound->max, "",
                    "", width, width == 1 ? "" : "s");
        return;
    }
    std::printf("%-26s %10.4f %12s  %-9s %3d bit%s\n", what,
                static_cast<double>(bound->magnitude),
                step_text(bound->step).c_str(), to_text(bound->sign).c_str(),
                width, width == 1 ? "" : "s");
}

void show_the_listing() {
    Envelope envelope;
    Inference inference;
    inference.of(envelope);

    std::printf("\nthe bounds the walk gives, the extent and the sign:\n\n");
    std::printf("%-26s %10s %12s  %-9s %s\n", "", "magnitude", "step", "sign",
                "bits");
    show("gate, the key", inference, envelope.knobs.gate);
    show("target attack", inference, envelope.knobs.segments.target_attack);
    show("target decay", inference, envelope.knobs.segments.target_decay);
    show("target release", inference, envelope.knobs.segments.target_release);
    show("rate attack", inference, envelope.knobs.segments.rate_attack);
    show("rate decay", inference, envelope.knobs.segments.rate_decay);
    show("rate release", inference, envelope.knobs.segments.rate_release);
    show("the target the stage picks", inference, envelope.card.target.result);
    show("the rate the stage picks", inference, envelope.card.rate.result);
    show("the distance to the target", inference, envelope.card.distance);
    show("the change each pass", inference, envelope.card.step_product);
    show("the level's next value", inference, envelope.card.raised);
    show("the level, a state", inference, envelope.card.level.result);
    show("the stage's next value", inference, envelope.card.next_stage.result);
    show("the stage, a state", inference, envelope.card.stage.result);
    show("at or above full scale", inference, envelope.card.reached);
    show("the gate a pass ago", inference, envelope.card.last_gate.result);
    show("the key going down", inference, envelope.card.pressed);
    show("the gain, a parameter", inference, envelope.sink.gain);
    for (const std::string &note : inference.notes()) {
        std::printf("NOTE %s\n", note.c_str());
    }
    std::printf("\n");
}

void show_the_lfo() {
    Lfo lfo;
    Inference inference;
    inference.of(lfo);

    std::printf("\nthe LFO's bounds, the extent and the sign:\n\n");
    std::printf("%-26s %10s %12s  %-9s %s\n", "", "magnitude", "step", "sign",
                "bits");
    show("rate, the knob", inference, lfo.knobs.rate);
    show("the phase's change", inference, lfo.advance);
    show("the phase, a state", inference, lfo.phase.result);
    show("the phase less a half", inference, lfo.offset);
    show("folded", inference, lfo.folded);
    show("four times", inference, lfo.scaled);
    show("one less", inference, lfo.wave);
    show("the wave, a parameter", inference, lfo.sink.wave);
    for (const std::string &note : inference.notes()) {
        std::printf("NOTE %s\n", note.c_str());
    }
    std::printf("\n");
}

// ---- the program the walk gives -------------------------------------------

void show_the_programs() {
    Envelope envelope;
    std::printf("\nthe envelope as a program, a range stopping short of its "
                "upper end:\n\n%s\n",
                envelope.program().c_str());

    Lfo lfo;
    std::printf("\nthe LFO as a program:\n\n%s\n", lfo.program().c_str());
}

bool has(const std::string &text, const std::string &line) {
    return text.find(line) != std::string::npos;
}

void test_the_program() {
    Lfo lfo;
    const std::string wave = lfo.program();
    check(has(wave, "wave := 4.0 * abs (phase - 0.5) - 1.0;"),
          "a sink is one assignment, its constants folded into the expression");
    check(has(wave, "phase := wrap (phase + rate);"),
          "a state's assignment says what its delay does with a value too wide "
          "for it");
    check(has(wave, "wave  : delta 2.0**(-14) range -8.0 .. 8.0;"),
          "a value is declared with its bound as its type");

    Envelope envelope;
    const std::string gain = envelope.program();
    check(has(gain, "gain := level;"), "a sink that reads a state");
    check(has(gain, "level := saturate (level + rate * (target - level));"),
          "a named computation is called by its name");
    check(has(gain, "full := level > 1.0;"), "a comparison is a relation");
    check(has(gain, "pressed := gate > last_gate;"),
          "a key going down is the gate above its last value");
    check(has(gain, "stage := (if pressed then 0 else (if gate = 1 then (if "
                    "full then 1 else stage) else 2));"),
          "a multiplexer of two is a choice, and a state may keep its value");
    check(has(gain, "last_gate := gate;"),
          "a parameter's last value is a state assigned from it");
    check(gain.find("gain := level;") < gain.find("level := saturate"),
          "the states are assigned after everything that reads them");
}

// ---- stacks, and what selects among them ----------------------------------

// A parameter of one real, on either side of its diagram, standing for a stack of
// that many operations.
struct Stacked {
    Stacked(Operation &diagram, Side side, int copies,
            Overflow overflow = Overflow::refuse)
        : value{diagram,
                side,
                {DataType::real, real_bound(8.0f, step, true), copies},
                overflow} {}

    Pin value;
};

bool says(const Inference &inference, const std::string &what) {
    for (const std::string &note : inference.notes()) {
        if (note.find(what) != std::string::npos) {
            return true;
        }
    }
    return false;
}

void show_the_selection() {
    Voices voices;
    Inference inference;
    inference.of(voices);

    std::printf(
            "\nthirty-two voices, each selecting from sixteen channels:\n\n");
    std::printf("%-26s %10s %12s  %-9s %s\n", "", "magnitude", "step", "sign",
                "bits");
    show("a voice's channel", inference, voices.knobs.channel);
    show("a voice's stage", inference, voices.knobs.stage);
    show("a channel's cutoff", inference, voices.channels.cutoff);
    show("the cutoff a voice reads", inference, voices.cutoff.result);
    show("a channel's target", inference, voices.channels.target_attack);
    show("the target a voice reads", inference, voices.target.result);
    for (const std::string &note : inference.notes()) {
        std::printf("NOTE %s\n", note.c_str());
    }
    std::printf("\nthe same as a program:\n\n%s\n", voices.program().c_str());

    Diagram d;
    Stacked channels{d, Side::source, channel_count};
    Stacked sink{d, Side::sink, voice_count};
    sink.value = channels.value;
    std::printf("and the channels wired straight to the voices:\n\n");
    const Inference straight = walk(sink.value);
    for (const std::string &note : straight.notes()) {
        std::printf("NOTE %s\n", note.c_str());
    }
    std::printf("\n");
}

void test_a_voice_selects_from_its_channel() {
    Voices voices;
    Inference inference;
    inference.of(voices);

    check(inference.notes().empty(),
          "a stack that selects from a stack of another count is a diagram");
    check(is(inference.bound(voices.cutoff.result), 8.0f, step, true),
          "what is selected has the pin's bound, whichever operation it is");
    check(is(inference.bound(voices.target.result), 2.0f, target_step, false),
          "and so has a pin selected out of an operation selected");
    const std::optional<Bound> channel = inference.bound(voices.knobs.channel);
    check(channel && bits(*channel, DataType::natural) == 4,
          "one of sixteen channels is an index of four bits");
    check(inference.count(voices.cutoff.result) == voice_count
                  && inference.count(voices.channels.cutoff) == channel_count,
          "what a voice selects is as many as the voices, and what it selects "
          "from as many as the channels");

    const std::string program = voices.program();
    check(has(program, "cutoff := channel_cutoff (channel);"),
          "a value selected from a stack is indexed by the natural");
    check(has(program,
              "target := (case stage is when 0 => target_attack (channel), "
              "when 1 => target_decay (channel), "
              "when 2 => target_release (channel));"),
          "an operation and a pin are selected together");
    check(has(program, "channel        : array (0 .. 31) of range 0 .. 15;"),
          "a stack is declared as an array");
}

void test_stacks_of_two_counts() {
    Diagram d;
    const char *refused = "no multiplexer says which operation";
    {
        Stacked channels{d, Side::source, channel_count};
        Stacked sink{d, Side::sink, voice_count};
        sink.value = channels.value;
        check(says(walk(sink.value), refused),
              "a stack wired to a stack of another count is refused");
    }
    {
        Stacked voices{d, Side::source, voice_count};
        Stacked sink{d, Side::sink, 1};
        sink.value = voices.value;
        check(says(walk(sink.value), refused),
              "and so is a stack that feeds one operation");
    }
    {
        Stacked knob{d, Side::source, 1};
        Stacked sink{d, Side::sink, voice_count};
        sink.value = knob.value;
        check(walk(sink.value).notes().empty(),
              "one operation feeds every operation of a stack");
    }
    {
        Stacked knobs{d, Side::source, voice_count};
        Stacked sink{d, Side::sink, voice_count};
        sink.value = knobs.value;
        check(walk(sink.value).notes().empty(),
              "two stacks of one count are wired one for one");
    }
}

void test_an_index_is_one_of_what_it_selects_among() {
    {
        Voices voices;
        voices.knobs.channel.stated->bound = natural_max(7);
        Inference inference;
        inference.of(voices);
        check(says(inference, "its max is 7 and there are 16"),
              "an index that holds eight values does not select among sixteen "
              "channels");
    }
    {
        Voices voices;
        voices.knobs.stage.stated->bound = natural_max(1);
        Inference inference;
        inference.of(voices);
        check(says(inference, "its max is 1 and there are 3"),
              "an index of two does not select among three pins");
    }
    {
        Voices voices;
        voices.target.pin_index.source = nullptr;
        Inference inference;
        inference.of(voices);
        check(says(inference, "no index to say which"),
              "several pins with no index to select among them are refused");
    }
}

// ---- the walk -------------------------------------------------------------

int count_of(const Walk &walk, Step::Kind kind, const Operation *operation) {
    int count = 0;
    for (const Step &step : walk.steps()) {
        if (step.kind == kind && &step.pin->owner == operation) {
            ++count;
        }
    }
    return count;
}

void test_the_walk() {
    Envelope envelope;
    Walk walk;
    walk.from(envelope.sink.gain);

    check(walk.refusals().empty(), "the envelope walks");
    check(count_of(walk, Step::Kind::state_read, &envelope.card.level) == 1,
          "the level is read once");
    check(count_of(walk, Step::Kind::state_write, &envelope.card.level) == 1,
          "and written once, after what it depends on");

    const std::size_t before = walk.steps().size();
    walk.from(envelope.sink.gain);
    check(walk.steps().size() == before,
          "a value already computed is not again");
}

void test_the_walks_refusals() {
    Diagram d;
    {
        GainSink sink{d};
        Walk walk;
        walk.from(sink.gain);
        check(walk.refusals().size() == 1
                      && walk.refusals().front().kind
                                 == Refusal::Kind::open_pin,
              "a pin that is fed by nothing is refused");
    }
    {
        Sum stuck{1};
        stuck.operands[0] = stuck.result;
        GainSink sink{d};
        sink.gain = stuck.result;
        Walk walk;
        walk.from(sink.gain);
        check(walk.refusals().size() == 1
                      && walk.refusals().front().kind
                                 == Refusal::Kind::self_dependent,
              "a value that depends on itself with no state is refused");
    }
}

// ---- a state's step -------------------------------------------------------

void test_a_state_of_one_parameter() {
    Diagram d;
    TwoKnobs knobs{d, 8.0f, false, 2.0f, true};
    Delay held;
    held.operand = knobs.a;
    GainSink sink{d};
    sink.gain = held.result;

    const Inference inference = walk(sink.gain);
    check(is(inference.bound(held.result), 8.0f, step, false),
          "a state written by one parameter takes that parameter's bound");
}

void test_a_state_that_keeps_its_value() {
    Diagram d;
    // a sample and hold: the state takes the knob when the trigger says so and
    // keeps its own value otherwise
    TwoKnobs knobs{d, 8.0f, false, 2.0f, true};
    Constant trigger{DataType::natural, 1.0f, natural_max(1)};
    Delay held;
    Multiplexer taken{2};
    taken.pin_index = trigger.result;
    taken.value(0)  = held.result;
    taken.value(1)  = knobs.a;
    held.operand    = taken.result;
    GainSink sink{d};
    sink.gain = held.result;

    const Inference inference = walk(sink.gain);
    check(is(inference.bound(held.result), 8.0f, step, false),
          "a state that keeps its value or takes a parameter's has the "
          "parameter's bound");
    check(inference.notes().empty(), "and nothing is refused");
}

void test_a_state_of_a_chain() {
    Diagram d;
    TwoKnobs knobs{d, 8.0f, false, 8.0f, false};
    Sum change{2};
    change.operands[0] = knobs.a;
    change.operands[1] = knobs.b;
    Delay accrued;
    accrued.operand = change.result;
    GainSink sink{d};
    sink.gain = accrued.result;

    const Inference inference = walk(sink.gain);
    check(is(inference.bound(accrued.result), 16.0f, step, false),
          "a state written by a chain takes the chain's bound, steps and all");
}

void test_a_change_reads_another_state_first() {
    Diagram d;
    TwoKnobs knobs{d, 8.0f, false, 1.0f, false};
    Delay first;
    first.operand = knobs.a;
    Delay second;
    second.operand = first.result;
    GainSink sink{d};
    sink.gain = second.result;

    const Inference inference = walk(sink.gain);
    check(is(inference.bound(second.result), 8.0f, step, false),
          "a change that reads another state takes that state's bound first");
}

void test_a_cycle_of_states() {
    Diagram d;
    Delay left;
    Delay right;
    left.operand  = right.result;
    right.operand = left.result;
    GainSink sink{d};
    sink.gain = left.result;

    const Inference inference = walk(sink.gain);
    bool cycle                = false;
    bool unsettled            = false;
    for (const std::string &note : inference.notes()) {
        cycle = cycle || note.find("cycle of states") != std::string::npos;
        unsettled =
                unsettled || note.find("never settles") != std::string::npos;
    }
    check(cycle, "a cycle of states has no first one, and is refused");
    check(unsettled, "and nothing that waits on it settles");
}

void test_a_state_nothing_reads() {
    Diagram d;
    TwoKnobs knobs{d, 8.0f, false, 1.0f, false};
    Delay dead;
    dead.operand = knobs.a;
    Delay live;
    live.operand = knobs.b;
    GainSink sink{d};
    sink.gain = live.result;

    Inference inference;
    inference.of(d);
    check(!inference.bound(dead.result),
          "a state nothing reads is in no sink's expression, and has no bound");
    check(inference.notes().empty(), "and that is not a fault");
}

void test_a_constant_is_its_value() {
    Diagram d;
    Constant four{4.0f};
    Constant minus_one{-1.0f};
    Product negated{2};
    negated.operands[0] = four.result;
    negated.operands[1] = minus_one.result;
    GainSink sink{d};
    sink.gain = negated.result;

    const Inference inference        = walk(sink.gain);
    const std::optional<Bound> value = inference.bound(four.result);
    check(is(value, 4.0f, 4.0f, false),
          "a constant's bound is its value: 4 at 4");
    check(value && bits(*value, DataType::real) == 0,
          "and it takes no data bits, since a constant is code");
    check(is(inference.bound(negated.result), 4.0f, 4.0f, true),
          "and a product of two constants is a constant: the same magnitude "
          "and step, now signed");
}

void test_the_state_is_the_only_term_left_out() {
    Diagram d;
    struct OneValue {
        explicit OneValue(Operation &diagram)
            : a{diagram, {DataType::real, real_bound(0.0f, step, false)}} {}

        Source a;
    };

    OneValue broken{d};
    Sum change{2};
    Delay accrued;
    // the state's own term is left out of its change; the other operand has no
    // bound, and the change is not approximated by the operand it knows
    change.operands[0] = accrued.result;
    change.operands[1] = broken.a;
    accrued.operand    = change.result;
    GainSink sink{d};
    sink.gain = accrued.result;

    const Inference inference = walk(sink.gain);
    check(!inference.bound(accrued.result),
          "a change is not approximated by the operands it happens to know");
}

// ---- what each value is carried at ---------------------------------------

void test_the_change_takes_the_level_step() {
    Envelope envelope;
    Inference inference;
    inference.of(envelope);

    const std::optional<Bound> change =
            inference.bound(envelope.card.step_product);
    check(is(change, 2.0f, rate_step * target_step, true),
          "the change each pass takes the level's step, 2^-20 times 2^-10");
    check(change && bits(*change, DataType::real) == 32,
          "and it takes 32 bits, one more than the unsigned level's 31, since "
          "it carries a sign");
    check(is(inference.bound(envelope.card.level.result), 2.0f,
             rate_step * target_step, false),
          "and the level it is written into keeps its own step");
}

void test_the_strip_to_a_sink_takes_the_sink_step() {
    Envelope envelope;
    Constant zero{0.0f};
    Sum shown{2};
    shown.operands[0]  = envelope.card.level.result;
    shown.operands[1]  = zero.result;
    envelope.sink.gain = shown.result;

    Inference inference;
    inference.of(envelope);
    check(is(inference.bound(shown.result), 2.0f, step, false),
          "a value on a stateless path to a sink takes the sink's step");
    check(is(inference.bound(envelope.card.level.result), 2.0f,
             rate_step * target_step, false),
          "and the state it is read from is not narrowed");
}

void test_the_finer_of_two_readers_governs() {
    Diagram d;
    TwoKnobs knobs{d, 8.0f, false, 8.0f, false};
    Product product{2};
    product.operands[0] = knobs.a;
    product.operands[1] = knobs.b;
    WideSink sink{d};
    sink.coarse = product.result;
    sink.fine   = product.result;

    const Inference inference = walk(d);
    check(is(inference.bound(product.result), 64.0f, fine_step, false),
          "a value read at 2^-14 and at 2^-20 is carried at 2^-20: the finer "
          "governs");
}

// ---- the LFO -------------------------------------------------------------

void test_the_lfo() {
    Lfo lfo;
    Inference inference;
    inference.of(lfo);

    check(inference.notes().empty(),
          "the phase's change is two turns where the phase holds one, and the "
          "phase wraps rather than refusing it");
    check(lfo.phase.operand.overflow == Overflow::wrap, "a phase goes round");

    const std::optional<Bound> phase = inference.bound(lfo.phase.result);
    check(is(phase, 1.0f, rate_step, false),
          "the phase spans one turn, at the rate's step");
    check(phase && bits(*phase, DataType::real) == 20,
          "one turn at 2^-20 takes 20 bits");

    const std::optional<Bound> wave = inference.bound(lfo.wave);
    check(is(wave, 4.0f, step, true),
          "the wave is carried at the sink's step, and bounded at 4.0");
    check(wave && bits(*wave, DataType::real) == 17,
          "a 17-bit wave: a bound four times the peak of 1.0, since the fold's "
          "bound is a whole turn rather than a half, and one less is the "
          "larger of the two");
    check(is(inference.bound(lfo.sink.wave), 8.0f, step, true),
          "the sink states its own format");

    Walk walk;
    walk.from(lfo.sink.wave);
    check(walk.refusals().empty(), "and the LFO's diagram walks");
}

} // namespace


void test_a_stated_bound_that_admits_one_value() {
    Diagram d;
    struct OneValue {
        explicit OneValue(Operation &diagram)
            : a{diagram, {DataType::real, real_bound(0.0f, step, false)}} {}

        Source a;
    };

    OneValue knobs{d};
    Constant one{1.0f};
    Sum sum{2};
    sum.operands[0] = knobs.a;
    sum.operands[1] = one.result;
    GainSink sink{d};
    sink.gain = sum.result;

    const Inference inference             = walk(sink.gain);
    const std::vector<std::string> &notes = inference.notes();
    check(!notes.empty()
                  && notes.front().find("one value") != std::string::npos,
          "a parameter stating one value is reported, since it is no range");
}


void test_a_multiplexer_of_two_sets() {
    Diagram d;
    // one source of a set of two, one of a set of three: not one set
    Constant index{DataType::natural, 0.0f, natural_max(1)};
    Constant on{DataType::natural, 1.0f, natural_max(1)};
    Constant running{DataType::natural, 1.0f, natural_max(2)};
    Multiplexer choice{2};
    choice.pin_index = index.result;
    choice.value(0)  = on.result;
    choice.value(1)  = running.result;

    CountSink sink{d, 3};
    sink.number = choice.result;

    const Inference inference = walk(sink.number);
    bool said                 = false;
    for (const std::string &note : inference.notes()) {
        said = said || note.find("one set") != std::string::npos;
    }
    check(said, "a multiplexer whose values are not one set is reported");

    // and its result has no bound, so the walk never settles what follows it
    bool unsettled = false;
    for (const std::string &note : inference.notes()) {
        unsettled =
                unsettled || note.find("never settles") != std::string::npos;
    }
    check(unsettled, "the walk refuses a value it never settles");
}

// ---- cards ----------------------------------------------------------------

// Thirty-two voices, each holding two envelopes: one type of card, twice. How
// many there are is said at the parameters and nowhere else.
struct TwoEnvelopes : Operation {
    EnvelopeKnobs amp_knobs{*this, voice_count};
    EnvelopeKnobs mod_knobs{*this, voice_count};
    GainSink amp_sink{*this, voice_count};
    GainSink mod_sink{*this, voice_count};
    EnvelopeCard amp;
    EnvelopeCard mod;

    TwoEnvelopes() {
        connect(amp, amp_knobs);
        connect(mod, mod_knobs);
        amp_sink.gain = amp.output;
        mod_sink.gain = mod.output;
    }
};

// A card that computes and holds nothing: what it is given, and a change added.
struct Adder : Operation {
    Source value{*this};
    Source change{*this};
    Sink sum{*this};

    Sum added{2};

    Adder() {
        added.operands[0] = value;
        added.operands[1] = change;
        sum               = added.result;
    }
};

constexpr float level_step = 1.0f / 1073741824.0f; // 2^-30

void show_the_cards() {
    TwoEnvelopes voices;
    Inference inference;
    inference.of(voices);

    std::printf(
            "\nthirty-two voices, each holding two envelopes of one type:\n\n");
    std::printf("%-26s %10s %12s  %-9s %s\n", "", "magnitude", "step", "sign",
                "bits");
    show("the amp envelope's level", inference, voices.amp.level.result);
    show("the amp envelope's stage", inference, voices.amp.stage.result);
    show("the mod envelope's level", inference, voices.mod.level.result);
    show("the mod envelope's stage", inference, voices.mod.stage.result);
    show("the amp gain, a parameter", inference, voices.amp_sink.gain);
    std::printf("\n%-26s %10d\n", "of the amp level there are",
                inference.count(voices.amp.level.result));
    std::printf("%-26s %10d\n", "of the mod stage there are",
                inference.count(voices.mod.stage.result));
    for (const std::string &note : inference.notes()) {
        std::printf("NOTE %s\n", note.c_str());
    }
    std::printf("\n");
}

void test_an_envelope_is_a_card() {
    Envelope envelope;
    Inference inference;
    inference.of(envelope);

    check(is(inference.bound(envelope.card.output), 2.0f, level_step, false),
          "an operation's sink has the bound of what feeds it inside");
    check(is(inference.bound(envelope.card.segments.rate_attack), 1.0f,
             rate_step, false),
          "and its source the bound of what it is given");
    check(inference.type(envelope.card.gate) == DataType::natural,
          "a card's pin has the data type of what it is wired to");
    check(inference.count(envelope.card.level.result) == 1,
          "an envelope nothing stacked feeds is one");
}

void test_two_cards_of_one_type() {
    TwoEnvelopes voices;
    Inference inference;
    inference.of(voices);

    check(inference.notes().empty(),
          "a stack of voices that each hold two envelopes is a diagram");
    check(inference.count(voices.amp.level.result) == voice_count
                  && inference.count(voices.mod.stage.result) == voice_count,
          "what a stack feeds is as many as the stack, a state in a card too");
    check(is(inference.bound(voices.mod.level.result), 2.0f, level_step, false),
          "each card's state has the bound it has alone");

    Walk walk;
    walk.from(voices.amp_sink.gain);
    walk.from(voices.mod_sink.gain);
    check(walk.refusals().empty(), "the walk passes through a card's pins");
    check(count_of(walk, Step::Kind::state_write, &voices.amp.level) == 1
                  && count_of(walk, Step::Kind::state_write, &voices.mod.level)
                             == 1,
          "and each card's state is written once");
}

void test_a_state_closed_through_a_card() {
    Diagram d;
    LfoKnobs knobs{d};
    WaveSink sink{d};
    Delay phase{Overflow::wrap};
    Adder advance;
    advance.value  = phase.result;
    advance.change = knobs.rate;
    phase.operand  = advance.sum;
    sink.wave      = phase.result;

    const Inference inference = walk(sink.wave);
    check(inference.notes().empty(),
          "a state whose change is computed in a card is a diagram");
    check(is(inference.bound(phase.result), 1.0f, rate_step, false),
          "a state's own term is left out through a card's pin");
}

void test_a_step_through_a_card() {
    Diagram d;
    Knobs knobs{d,
                {{DataType::real, real_bound(2.0f, step, true)},
                 {DataType::real, real_bound(1.0f, step, false)}}};
    GainSink sink{d};
    Product product{2};
    product.operands[0] = knobs[0];
    product.operands[1] = knobs[1];
    Adder card;
    card.value  = knobs[0];
    card.change = product.result;
    sink.gain   = card.sum;

    const Inference inference = walk(sink.gain);
    check(inference.notes().empty(), "a product read through a card fits");
    check(is(inference.bound(product.result), 2.0f, step, true),
          "a value read through a card's pin is carried at its reader's step");
    check(is(inference.bound(card.change), 2.0f, step, true),
          "and the card's pin carries what the value does");
}

void test_the_counts_a_card_is_given() {
    Diagram d;
    {
        Stacked channels{d, Side::source, channel_count};
        Stacked voices{d, Side::source, voice_count};
        Stacked sink{d, Side::sink, voice_count, Overflow::saturate};
        Adder card;
        card.value  = channels.value;
        card.change = voices.value;
        sink.value  = card.sum;
        check(says(walk(sink.value), "16 into 32"),
              "two stacks of different counts are refused in a card as well");
    }
    {
        Stacked knob{d, Side::source, 1};
        Stacked sink{d, Side::sink, voice_count, Overflow::saturate};
        Adder card;
        card.value                = knob.value;
        card.change               = knob.value;
        sink.value                = card.sum;
        const Inference inference = walk(sink.value);
        check(inference.notes().empty() && inference.count(card.sum) == 1,
              "what nothing stacked feeds is one value, whatever reads it");
    }
    {
        EnvelopeCard card;
        GainSink sink{d};
        sink.gain = card.output;
        Walk walk;
        walk.from(sink.gain);
        bool all_open = !walk.refusals().empty();
        for (const Refusal &refusal : walk.refusals()) {
            all_open = all_open && refusal.kind == Refusal::Kind::open_pin;
        }
        check(all_open, "a card's pin wired to nothing is an open pin");
    }
}

// ---- which side of zero a value can be on ---------------------------------

// The negation of a value: a product by minus one.
struct Negated : Product {
    Constant minus_one{-1.0f};

    explicit Negated(const Pin &value) : Product(2) {
        operands[0] = value;
        operands[1] = minus_one.result;
    }
};

// A sink with room for whatever a test adds up.
struct RoomySink {
    explicit RoomySink(Operation &diagram)
        : value{diagram, {DataType::real, real_bound(64.0f, step, true)}} {}

    Sink value;
};

bool reaches(const std::optional<Bound> &bound, float magnitude, Sign sign) {
    return bound && close(bound->magnitude, magnitude, 1e-6f)
           && bound->sign == sign;
}

void test_a_sum_is_counted_on_each_side_of_zero() {
    Diagram d;
    TwoKnobs knobs{d, 2.0f, false, 3.0f, false};
    TwoKnobs more{d, 2.0f, true, 3.0f, false};
    Negated minus_b{knobs.b};
    Negated minus_c{more.b};

    Sum difference{2};
    difference.operands[0] = knobs.a;
    difference.operands[1] = minus_b.result;
    Sum from_signed{2};
    from_signed.operands[0] = more.a;
    from_signed.operands[1] = minus_b.result;
    Sum less_two{3};
    less_two.operands[0] = knobs.a;
    less_two.operands[1] = minus_b.result;
    less_two.operands[2] = minus_c.result;
    Sum both_negative{2};
    both_negative.operands[0] = minus_b.result;
    both_negative.operands[1] = minus_c.result;
    Sum nested{2};
    nested.operands[0] = knobs.a;
    nested.operands[1] = both_negative.result;

    Sum all{4};
    all.operands[0] = difference.result;
    all.operands[1] = from_signed.result;
    all.operands[2] = less_two.result;
    all.operands[3] = nested.result;
    RoomySink sink{d};
    sink.value = all.result;

    const Inference inference = walk(sink.value);
    check(inference.notes().empty(), "the sums fit the sink they are read by");
    const std::optional<Bound> negation = inference.bound(minus_b.result);
    check(reaches(negation, 3.0f, Sign::non_positive)
                  && to_text(*negation, DataType::real).find("negative")
                             != std::string::npos,
          "the negation of an unsigned value cannot be positive");
    check(reaches(inference.bound(difference.result), 3.0f, Sign::either),
          "an unsigned 2 less an unsigned 3 reaches as far as the larger");
    check(reaches(inference.bound(from_signed.result), 5.0f, Sign::either),
          "a signed 2 less an unsigned 3 adds below zero, and reaches 5");
    check(reaches(inference.bound(less_two.result), 6.0f, Sign::either),
          "two values of 3 subtracted add up below zero, and reach 6");
    check(reaches(inference.bound(both_negative.result), 6.0f,
                  Sign::non_positive),
          "a sum of values that cannot be positive cannot be positive");
    check(reaches(inference.bound(nested.result), 6.0f, Sign::either),
          "a sum that cannot be positive is subtracted like a negation");
}

void test_a_product_multiplies_signs() {
    Diagram d;
    TwoKnobs knobs{d, 2.0f, false, 3.0f, false};
    TwoKnobs more{d, 2.0f, true, 3.0f, false};
    Negated minus_b{knobs.b};
    Negated minus_c{more.b};

    Product two_negative{2};
    two_negative.operands[0] = minus_b.result;
    two_negative.operands[1] = minus_c.result;
    Product one_negative{2};
    one_negative.operands[0] = minus_b.result;
    one_negative.operands[1] = knobs.a;
    Product one_either{2};
    one_either.operands[0] = more.a;
    one_either.operands[1] = knobs.a;

    Sum all{3};
    all.operands[0] = two_negative.result;
    all.operands[1] = one_negative.result;
    all.operands[2] = one_either.result;
    RoomySink sink{d};
    sink.value = all.result;

    const Inference inference = walk(sink.value);
    check(reaches(inference.bound(two_negative.result), 9.0f,
                  Sign::non_negative),
          "two values that cannot be positive give a product that cannot be "
          "negative");
    check(reaches(inference.bound(one_negative.result), 6.0f,
                  Sign::non_positive),
          "one that cannot be positive gives a product that cannot be either");
    check(reaches(inference.bound(one_either.result), 4.0f, Sign::either),
          "one operand that may be either lets the product change sign");
}

void test_a_maximum_and_a_minimum_reach_differently() {
    Diagram d;
    TwoKnobs knobs{d, 8.0f, true, 2.0f, false};
    Constant zero{0.0f};

    Maximum signed_or_zero{2};
    signed_or_zero.operands[0] = knobs.a;
    signed_or_zero.operands[1] = zero.result;
    Minimum signed_and_zero{2};
    signed_and_zero.operands[0] = knobs.a;
    signed_and_zero.operands[1] = zero.result;
    Maximum unsigned_or_zero{2};
    unsigned_or_zero.operands[0] = knobs.b;
    unsigned_or_zero.operands[1] = zero.result;
    Minimum unsigned_and_zero{2};
    unsigned_and_zero.operands[0] = knobs.b;
    unsigned_and_zero.operands[1] = zero.result;
    Maximum larger{2};
    larger.operands[0] = knobs.a;
    larger.operands[1] = knobs.b;
    Minimum smaller{2};
    smaller.operands[0] = knobs.a;
    smaller.operands[1] = knobs.b;
    AbsoluteValue folded;
    folded.operands[0] = knobs.a;

    Sum all{7};
    std::size_t at = 0;
    for (const Computation *one : std::initializer_list<const Computation *>{
                 &signed_or_zero, &signed_and_zero, &unsigned_or_zero,
                 &unsigned_and_zero, &larger, &smaller, &folded}) {
        all.operands[at++] = one->result;
    }
    RoomySink sink{d};
    sink.value = all.result;

    const Inference inference = walk(sink.value);
    check(reaches(inference.bound(signed_or_zero.result), 8.0f,
                  Sign::non_negative),
          "a maximum with zero cannot be negative");
    check(reaches(inference.bound(signed_and_zero.result), 8.0f,
                  Sign::non_positive),
          "a minimum with zero cannot be positive");
    check(is(inference.bound(unsigned_or_zero.result), 2.0f, step, false),
          "a maximum of an unsigned value and zero is the value itself");
    check(reaches(inference.bound(unsigned_and_zero.result), 0.0f,
                  Sign::non_negative),
          "a minimum of an unsigned value and zero is zero");
    check(reaches(inference.bound(larger.result), 8.0f, Sign::non_negative),
          "a maximum can be negative only when both operands can");
    check(reaches(inference.bound(smaller.result), 8.0f, Sign::either),
          "a minimum can be negative when either operand can");
    check(is(inference.bound(folded.result), 8.0f, step, false),
          "an absolute value cannot be negative, at its operand's magnitude");
}

// ---- what the spec says of each computation, and of what is refused -------

void test_a_multiplexer_of_reals() {
    Diagram d;
    Knobs knobs{d,
                {{DataType::real, real_bound(8.0f, step, true)},
                 {DataType::real, real_bound(2.0f, fine_step, false)},
                 {DataType::natural, natural_max(1)}}};
    Multiplexer either{2};
    either.pin_index = knobs[2];
    either.value(0)  = knobs[0];
    either.value(1)  = knobs[1];
    WideSink sink{d};
    sink.fine = either.result;

    const Inference inference = walk(d);
    check(inference.notes().empty(), "a multiplexer of two reals is a diagram");
    check(is(inference.bound(either.result), 8.0f, fine_step, true),
          "a multiplexer has the largest magnitude and the finest step of its "
          "values, and can be negative if any of them can");
}

void test_the_identities() {
    Diagram d;
    TwoKnobs knobs{d, 8.0f, true, 1.0f, false};
    Constant one{1.0f};
    Constant zero{0.0f};
    Product same{2};
    same.operands[0] = knobs.a;
    same.operands[1] = one.result;
    Sum also{2};
    also.operands[0] = knobs.a;
    also.operands[1] = zero.result;
    WideSink sink{d};
    sink.coarse = same.result;
    sink.fine   = also.result;

    const Inference inference = walk(d);
    check(inference.notes().empty(), "an identity changes no bound");
    check(is(inference.bound(same.result), 8.0f, step, true),
          "a product by one is the other factor, at its magnitude and step");
    check(is(inference.bound(also.result), 8.0f, step, true),
          "a sum with zero is the other operand");
}

void test_the_data_type_a_computation_takes() {
    Diagram d;
    Knobs knobs{d,
                {{DataType::natural, natural_max(2)},
                 {DataType::real, real_bound(8.0f, step, true)}}};
    {
        Comparator mixed;
        mixed.operands[0] = knobs[0];
        mixed.operands[1] = knobs[1];
        CountSink sink{d, 1};
        sink.number = mixed.result;
        check(says(walk(sink.number), "data type"),
              "a comparator of a natural and a real is refused");
    }
    {
        Sum mixed{2};
        mixed.operands[0] = knobs[0];
        mixed.operands[1] = knobs[1];
        GainSink sink{d};
        sink.gain = mixed.result;
        check(says(walk(sink.gain), "data type"),
              "a natural in a sum is refused, since a natural is not "
              "arithmetic");
    }
}

void test_a_real_whose_step_is_one_or_more() {
    Diagram d;
    Knobs knobs{d, {{DataType::real, real_bound(8.0f, 1.0f, false)}}};
    GainSink sink{d};
    sink.gain = knobs[0];
    check(says(walk(sink.gain), "step is one or more"),
          "a real stated at a step of one is refused");
}

void test_the_bits_of_the_specs_examples() {
    check(bits(real_bound(1.0f, 1.0f / 32768.0f, true), DataType::real) == 16,
          "a signed 16-bit sample is a magnitude of 1 at 2^-15");
    check(bits(real_bound(1.0f, 1.0f / 4096.0f, false), DataType::real) == 12,
          "a 12-bit ADC is nought to one at 2^-12, unsigned");
    check(bits(real_bound(1.0f, 1.0f / 256.0f, false), DataType::real) == 8,
          "a duty cycle at 2^-8 takes eight bits");
}

void test_a_state_through_a_product_closes_into_nothing() {
    Diagram d;
    TwoKnobs knobs{d, 8.0f, false, 1.0f, false};
    Delay level{Overflow::saturate};
    Product scaled{2};
    scaled.operands[0] = level.result;
    scaled.operands[1] = knobs.b;
    level.operand      = scaled.result;
    GainSink sink{d};
    sink.gain = level.result;

    const Inference inference = walk(sink.gain);
    check(!inference.bound(level.result) && says(inference, "never settles"),
          "a state fed back through a product with another value closes into "
          "nothing, and the diagram is refused");
}

void test_the_inference_refuses_a_loop_with_no_state() {
    Diagram d;
    const char *refused = "depends on itself with no state between";
    {
        Sum stuck{1};
        stuck.operands[0] = stuck.result;
        GainSink sink{d};
        sink.gain = stuck.result;
        check(says(walk(sink.gain), refused),
              "a value that depends on itself is refused by the inference");
    }
    {
        struct Ring : Operation {
            Source a{*this};
            Sink b{*this};

            Ring() {
                a = b;
                b = a;
            }
        };

        Ring ring;
        GainSink sink{d};
        sink.gain = ring.b;
        check(says(walk(sink.gain), refused),
              "and so are a card's pins wired in a ring");
        Walk backward;
        backward.from(sink.gain);
        check(backward.refusals().size() == 1
                      && backward.refusals().front().kind
                                 == Refusal::Kind::self_dependent,
              "which the backward walk refuses as well");
    }
}

void test_the_walk_starts_from_the_sinks() {
    Diagram d;
    {
        TwoEnvelopes voices;
        Walk walk;
        walk.of(voices);
        check(walk.refusals().empty()
                      && count_of(walk, Step::Kind::state_write,
                                  &voices.amp.level)
                                 == 1
                      && count_of(walk, Step::Kind::state_write,
                                  &voices.mod.level)
                                 == 1,
              "the backward walk starts from every sink the diagram has");
    }
    {
        TwoKnobs knobs{d, 2.0f, false, 2.0f, false};
        Sum shared{2};
        shared.operands[0] = knobs.a;
        shared.operands[1] = knobs.b;
        Sum dead{2};
        dead.operands[0] = knobs.a;
        dead.operands[1] = knobs.b;
        WideSink sink{d};
        sink.coarse = shared.result;
        sink.fine   = shared.result;

        Walk walk;
        walk.of(d);
        check(count_of(walk, Step::Kind::operation, &shared) == 1,
              "a part that two sinks both need is computed once");
        check(count_of(walk, Step::Kind::operation, &dead) == 0,
              "what no sink depends on is dead, and gets no step");
    }
}

// ---- a stack of cards, and what selects one of them -----------------------

// Sixteen channels that each hold a card, and thirty-two voices that each
// select one channel's card. The multiplexer has one wire, to the card's pin.
struct SelectedCards : Operation {
    ChannelKnobs channels{*this};
    VoiceKnobs knobs{*this};
    VoiceSink sink{*this};

    Adder mix; // a card of every channel: two of its targets added
    Multiplexer selected{1};

    SelectedCards() {
        mix.value                = channels.target_attack;
        mix.change               = channels.target_decay;
        selected.operation_index = knobs.channel;
        selected.value(0)        = mix.sum;
        sink.cutoff              = selected.result;
    }
};

void show_the_selected_cards() {
    SelectedCards voices;
    Inference inference;
    inference.of(voices);

    std::printf("\nthirty-two voices, each selecting one card of sixteen:\n\n");
    std::printf("%-26s %10s %12s  %-9s %s\n", "", "magnitude", "step", "sign",
                "bits");
    show("a channel card's sum", inference, voices.mix.sum);
    show("the sum a voice selects", inference, voices.selected.result);
    std::printf("\n%-26s %10d\n", "of a card's sum there are",
                inference.count(voices.mix.sum));
    std::printf("%-26s %10d\n", "of the selected there are",
                inference.count(voices.selected.result));
    for (const std::string &note : inference.notes()) {
        std::printf("NOTE %s\n", note.c_str());
    }
    std::printf("\n");
}

void test_a_voice_selects_a_card_of_a_stack() {
    Diagram d;
    {
        SelectedCards voices;
        Inference inference;
        inference.of(voices);
        check(inference.notes().empty(),
              "a stack of voices selecting from a stack of cards is a diagram");
        check(inference.count(voices.mix.sum) == channel_count
                      && inference.count(voices.selected.result) == voice_count,
              "there are as many of the card as channels, and as many of what "
              "is selected as voices");
        check(is(inference.bound(voices.selected.result), 4.0f, target_step,
                 false),
              "what is selected has the bound of the card's pin");
    }
    {
        SelectedCards voices;
        voices.knobs.channel.stated->bound = natural_max(7);
        Inference inference;
        inference.of(voices);
        check(says(inference, "its max is 7 and there are 16"),
              "an index of eight values does not select among sixteen cards");
    }
    {
        SelectedCards voices;
        voices.sink.cutoff = voices.mix.sum;
        Inference inference;
        inference.of(voices);
        check(says(inference, "16 into 32"),
              "sixteen cards wired straight to thirty-two voices are refused");
    }
    {
        Knobs pickers{d,
                      {{DataType::natural, natural_max(voice_count - 1),
                        voice_count}}};
        Stacked values{d, Side::source, voice_count};
        Stacked sink{d, Side::sink, voice_count};
        Multiplexer selected{1};
        selected.operation_index = pickers[0];
        selected.value(0)        = values.value;
        sink.value               = selected.result;
        check(walk(sink.value).notes().empty(),
              "two stacks of one count select when an operation index is wired");

        pickers[0].stated->bound = natural_max(channel_count - 1);
        check(says(walk(sink.value), "its max is 15 and there are 32"),
              "and the index is then one of the operations it selects among");
    }
}

// ---- what the signs settle is folded, and what fits a location ------------

void test_what_the_signs_settle_of_a_comparison() {
    Diagram d;
    TwoKnobs knobs{d, 8.0f, true, 2.0f, false};
    Constant zero{0.0f};
    Negated minus_b{knobs.b};

    Comparator zero_above_unsigned;
    zero_above_unsigned.operands[0] = zero.result;
    zero_above_unsigned.operands[1] = knobs.b;
    Comparator unsigned_above_zero;
    unsigned_above_zero.operands[0] = knobs.b;
    unsigned_above_zero.operands[1] = zero.result;
    Comparator negation_above_unsigned;
    negation_above_unsigned.operands[0] = minus_b.result;
    negation_above_unsigned.operands[1] = knobs.b;
    Comparator signed_above_zero;
    signed_above_zero.operands[0] = knobs.a;
    signed_above_zero.operands[1] = zero.result;

    CountSink first{d, 1};
    CountSink second{d, 1};
    CountSink third{d, 1};
    CountSink fourth{d, 1};
    first.number  = zero_above_unsigned.result;
    second.number = unsigned_above_zero.result;
    third.number  = negation_above_unsigned.result;
    fourth.number = signed_above_zero.result;

    const Inference inference = walk(d);
    check(inference.notes().empty(), "the comparisons are a diagram");
    check(inference.value(zero_above_unsigned.result) == 0.0f,
          "zero is never higher than an unsigned value, so that folds to 0");
    check(!inference.value(unsigned_above_zero.result),
          "an unsigned value above zero is not settled: both may be zero");
    check(inference.value(negation_above_unsigned.result) == 0.0f,
          "a value that cannot be positive is never higher than one that "
          "cannot be negative");
    check(!inference.value(signed_above_zero.result),
          "a value that may be either is settled by no sign");
}

void test_what_the_signs_settle_of_a_maximum() {
    Diagram d;
    TwoKnobs knobs{d, 8.0f, true, 2.0f, false};
    Knobs fine{d, {{DataType::real, real_bound(1.0f, fine_step, false)}}};
    Constant zero{0.0f};
    Negated minus_fine{fine[0]};

    Maximum kept{2};
    kept.operands[0] = knobs.b;
    kept.operands[1] = zero.result;
    Minimum nothing{2};
    nothing.operands[0] = knobs.b;
    nothing.operands[1] = zero.result;
    AbsoluteValue plain;
    plain.operands[0] = knobs.b;
    AbsoluteValue folding;
    folding.operands[0] = knobs.a;
    Maximum clipped{2};
    clipped.operands[0] = knobs.a;
    clipped.operands[1] = zero.result;
    Maximum coarse{2};
    coarse.operands[0] = minus_fine.result;
    coarse.operands[1] = knobs.b;

    Sum all{5};
    std::size_t at = 0;
    for (const Computation *one : std::initializer_list<const Computation *>{
                 &kept, &nothing, &plain, &folding, &clipped}) {
        all.operands[at++] = one->result;
    }
    RoomySink sink{d};
    sink.value = all.result;
    WideSink finer{d};
    finer.fine = coarse.result;

    const Inference inference = walk(d);
    check(inference.notes().empty(), "the folded values are a diagram");
    check(inference.same_as(kept.result) == &knobs.b,
          "a maximum of an unsigned value with zero is the value itself");
    check(inference.same_as(nothing.result) == &zero.result
                  && inference.value(nothing.result) == 0.0f,
          "a minimum of an unsigned value with zero is zero");
    check(inference.same_as(plain.result) == &knobs.b,
          "an absolute value of an unsigned value is the value");
    check(!inference.same_as(folding.result)
                  && !inference.same_as(clipped.result),
          "a value that may be either is folded by no sign");
    check(inference.same_as(coarse.result) == &knobs.b
                  && is(inference.bound(coarse.result), 2.0f, step, false),
          "what is folded has its operand's bound, the step as well: 2^-14 "
          "where the operand it is not has 2^-20");
}

void test_the_program_writes_what_is_folded() {
    Diagram d;
    TwoKnobs knobs{d, 8.0f, true, 2.0f, false};
    Constant zero{0.0f};
    Maximum kept{2};
    kept.operands[0] = knobs.b;
    kept.operands[1] = zero.result;
    Comparator never;
    never.operands[0] = zero.result;
    never.operands[1] = knobs.b;
    GainSink sink{d};
    sink.gain = kept.result;
    CountSink flag{d, 1};
    flag.number = never.result;

    d.label(knobs.b, "b");
    d.label(sink.gain, "gain");
    d.label(flag.number, "flag");
    const std::string program = d.program();
    check(has(program, "gain := b;"),
          "a maximum the signs settle is written as the operand it is");
    check(has(program, "flag := 0;"),
          "and a comparison they settle as the number it is");
}

void test_a_refused_diagram_has_no_program() {
    Diagram d;
    const char *open_pin = "-- refused: a pin is left without a source\n";
    const char *loop =
            "-- refused: a value that depends on itself with no state between\n";
    TwoKnobs knobs{d, 2.0f, false, 2.0f, false};
    {
        // a card with one of its two operands left unwired
        Adder adder;
        adder.value = knobs.a;
        RoomySink sink{d};
        sink.value = adder.sum;
        check(d.program() == open_pin,
              "a card's pin left unwired: the refusal stands in the program's "
              "place");
    }
    {
        Sum half{2};
        half.operands[0] = knobs.a;
        RoomySink sink{d};
        sink.value = half.result;
        check(d.program() == open_pin,
              "and so it does for a sum with an operand left unwired");
    }
    {
        Delay kept;
        RoomySink sink{d};
        sink.value = kept.result;
        check(d.program() == open_pin,
              "and for a state that nothing is written into");
    }
    {
        Sum stuck{1};
        stuck.operands[0] = stuck.result;
        RoomySink sink{d};
        sink.value = stuck.result;
        check(d.program() == loop,
              "a value that depends on itself has no program either");
    }
    {
        // two sinks read the one faulty card: the refusal is given once
        Adder adder;
        adder.value = knobs.a;
        RoomySink first{d};
        RoomySink second{d};
        first.value  = adder.sum;
        second.value = adder.sum;
        check(d.program() == open_pin, "a refusal is given once");
    }
}

void test_a_value_fits_on_each_side_of_zero() {
    Diagram d;
    struct UnsignedSink {
        explicit UnsignedSink(Operation &diagram,
                              Overflow overflow = Overflow::refuse)
            : value{diagram,
                    {DataType::real, real_bound(8.0f, step, false)},
                    overflow} {}

        Sink value;
    };

    const char *refused = "does not fit the location it is written into";
    TwoKnobs knobs{d, 8.0f, true, 2.0f, false};
    Negated minus_b{knobs.b};
    {
        UnsignedSink sink{d};
        sink.value = knobs.a;
        check(says(walk(sink.value), refused),
              "a signed 8 does not fit an unsigned location of 8");
    }
    {
        UnsignedSink sink{d};
        sink.value = minus_b.result;
        check(says(walk(sink.value), refused),
              "nor does a value of 2 that cannot be positive");
    }
    {
        UnsignedSink sink{d, Overflow::saturate};
        sink.value = knobs.a;
        check(walk(sink.value).notes().empty(),
              "a pin that saturates permits it, at the edge that is zero");
    }
    {
        GainSink sink{d};
        sink.gain = minus_b.result;
        check(walk(sink.gain).notes().empty(),
              "a value that cannot be positive fits a signed location");
    }
    {
        GainSink sink{d};
        sink.gain = knobs.b;
        check(walk(sink.gain).notes().empty(),
              "and an unsigned value fits a signed location of more");
    }
}

// ---- which way a wire runs, and whose inside it lies in -------------------

void test_a_wire_runs_from_a_source_to_a_sink() {
    const char *starts_at_a_sink = "-- refused: a wire starts at a sink\n";
    const char *ends_at_a_source = "-- refused: a wire ends at a source\n";
    Diagram d;
    TwoKnobs knobs{d, 2.0f, false, 2.0f, false};
    {
        // the sink reads the pin a sum's first operand arrives on
        Sum sum{2};
        sum.operands[0] = knobs.a;
        sum.operands[1] = knobs.b;
        RoomySink out{d};
        out.value = sum.operands[0];
        check(d.program() == starts_at_a_sink,
              "a computation's operand takes a value, and no wire starts at "
              "it");
        check(says(walk(d), "a wire starts at a sink"),
              "and the inference refuses what the program does");
    }
    {
        // the sink reads what an adder is given, from outside the adder
        Adder adder;
        adder.value  = knobs.a;
        adder.change = knobs.b;
        RoomySink out{d};
        out.value = adder.value;
        check(d.program() == starts_at_a_sink,
              "what an operation is given is a sink seen from outside it");
    }
    {
        // a wire into a knob of the diagram
        TwoKnobs fed{d, 2.0f, false, 2.0f, false};
        fed.b = knobs.a;
        RoomySink out{d};
        out.value = fed.b;
        check(d.program() == ends_at_a_source,
              "a source of the outermost operation gives a value, and no wire "
              "ends at it");
    }
    {
        // a wire into a knob that nothing reads
        TwoKnobs fed{d, 2.0f, false, 2.0f, false};
        fed.b = knobs.a;
        RoomySink out{d};
        out.value = knobs.b;
        check(d.program() == ends_at_a_source,
              "and it is refused where no sink reads the knob as well");
    }
    {
        // a wire into a sum's result
        Sum sum{2};
        sum.operands[0] = knobs.a;
        sum.operands[1] = knobs.b;
        sum.result      = knobs.a;
        RoomySink out{d};
        out.value = sum.result;
        check(d.program() == ends_at_a_source,
              "a computation's result gives a value, and no wire ends at it");
    }
    {
        // an operation that reads its own sink from inside, a pass later
        struct Echo : Operation {
            Source value{*this};
            Sink sum{*this};

            Delay last{Overflow::saturate};
            Sum added{2};

            Echo() {
                last.operand      = sum;
                added.operands[0] = value;
                added.operands[1] = last.result;
                sum               = added.result;
            }
        };

        Echo echo;
        echo.value = knobs.a;
        RoomySink out{d};
        out.value = echo.sum;
        check(d.program() == starts_at_a_sink,
              "an operation's own sink takes a value, seen from its inside");
    }
}

void test_a_wire_passes_a_wall_at_a_pin() {
    const char *through_a_wall =
            "-- refused: a wire passes through a wall where there is no pin\n";
    Diagram d;
    TwoKnobs knobs{d, 2.0f, false, 2.0f, false};
    {
        // an adder that reads a knob of the diagram where it has no pin
        struct Reaching : Operation {
            Source value{*this};
            Sink sum{*this};

            Sum added{2};

            explicit Reaching(const Pin &outside) {
                added.operands[0] = value;
                added.operands[1] = outside;
                sum               = added.result;
            }
        };

        Reaching reaching{knobs.b};
        reaching.value = knobs.a;
        RoomySink out{d};
        out.value = reaching.sum;
        check(d.program() == through_a_wall,
              "an operation reads what is outside it through its own pins");
        check(says(walk(d), "through a wall"),
              "and the inference refuses what the program does");
    }
    {
        // the sum inside an adder, read from outside as well as at its pin
        Adder adder;
        adder.value  = knobs.a;
        adder.change = knobs.b;
        RoomySink at_the_pin{d};
        RoomySink past_the_pin{d};
        at_the_pin.value   = adder.sum;
        past_the_pin.value = adder.added.result;
        check(d.program() == through_a_wall,
              "what an operation holds is read from outside at its pins");
    }
}

void test_a_bound_is_stated_at_the_outermost_wall() {
    Diagram d;
    TwoKnobs knobs{d, 2.0f, false, 2.0f, false};
    {
        // an operation inside the diagram that states a bound of its own
        struct Stating : Operation {
            Source value{*this};
            Sink limited{*this,
                         {DataType::real, real_bound(1.0f, step, false)}};

            Stating() {
                limited = value;
            }
        };

        Stating stating;
        stating.value = knobs.a;
        RoomySink out{d};
        out.value = stating.limited;
        check(d.program()
                      == "-- refused: a pin states a bound and is not the "
                         "outermost operation's\n",
              "inside the diagram a bound is inferred, never stated");
    }
    {
        // an envelope asked for its own program, which no knob feeds
        EnvelopeCard card;
        check(card.program()
                      == "-- refused: a pin of the outermost operation states "
                         "no bound\n",
              "an operation asked for its program is the outermost one, and "
              "its pins state their bounds");
    }
}

// An accumulator read at its sum: the sink reads the very value that is
// written into the state.
void test_a_sink_reads_what_is_written_into_a_state() {
    Diagram d;
    TwoKnobs knobs{d, 1.0f, false, 1.0f, false};
    Delay held{Overflow::wrap};
    Sum total{2};
    total.operands[0] = held.result;
    total.operands[1] = knobs.a;
    held.operand      = total.result;
    GainSink out{d};
    out.gain = total.result;
    d.label(knobs.a, "x");
    d.label(held.result, "held");
    d.label(out.gain, "out");

    Walk walk;
    walk.of(d);
    check(walk.refusals().empty(),
          "a sink that reads what is written into a state is no loop without "
          "a state: the state stands in it");
    check(count_of(walk, Step::Kind::operation, &total) == 1
                  && count_of(walk, Step::Kind::state_write, &held) == 1,
          "the sum is computed once and the state is written once");
    check(!walk.steps().empty()
                  && walk.steps().back().kind == Step::Kind::state_write,
          "and the state is written after everything the sink reads");

    const std::string program = d.program();
    check(has(program, "out := held + x;"), "the sink is the sum");
    check(has(program, "held := wrap (held + x);"),
          "and the state is assigned the same sum, last");
}

// ---- expressions ------------------------------------------------------------

// The LFO written as its program reads, with no value named but the phase.
struct LfoInTwoLines : Operation {
    LfoKnobs knobs{*this};
    WaveSink sink{*this};

    Delay phase{Overflow::wrap};

    LfoInTwoLines() {
        phase += knobs.rate;
        sink.wave = 4.0f * abs(phase - 0.5f) - 1.0f;

        label(knobs.rate, "rate");
        label(phase.result, "phase");
        label(sink.wave, "wave");
    }
};

// The line a sink is assigned in, when it is fed what an expression gives of
// an unsigned knob a and a signed knob b.
template <typename Expression>
std::string assigned(Expression expression) {
    Diagram d;
    TwoKnobs knobs{d, 2.0f, false, 2.0f, true};
    RoomySink out{d};
    out.value = expression(knobs.a, knobs.b);
    d.label(knobs.a, "a");
    d.label(knobs.b, "b");
    d.label(out.value, "out");
    const std::string program = d.program();
    const std::size_t at      = program.find("out := ");
    return at == std::string::npos
                   ? program
                   : program.substr(at, program.find('\n', at) - at);
}

// Only a delay is added to: anything else that added to itself would depend on
// itself.
template <typename Target>
concept AddedTo = requires(Target &target, Value change) { target += change; };
static_assert(AddedTo<Delay> && !AddedTo<Source> && !AddedTo<Value>);

// A location's overflow is said where it is declared, and not again.
template <typename Location>
concept SaysItsOverflowLater = requires(Location &location) {
    location.operand.overflow = Overflow::wrap;
};
static_assert(!SaysItsOverflowLater<Delay>);

void test_an_expression_builds_operations() {
    using Knob = const Pin &;
    check(assigned([](Knob a, Knob b) {
              return a + b * a;
          }) == "out := a + b * a;",
          "a sum and a product, the product binding tighter");
    check(assigned([](Knob a, Knob b) {
              return (a + b) * a;
          }) == "out := (a + b) * a;",
          "and what is written in brackets is built first");
    check(assigned([](Knob a, Knob b) {
              return a - b;
          }) == "out := a - b;",
          "a difference is a sum with a negation");
    check(assigned([](Knob, Knob b) {
              return -b;
          }) == "out := -b;",
          "a negation is a product by -1");
    check(assigned([](Knob a, Knob b) {
              return 0.5f * a + b;
          }) == "out := 0.5 * a + b;",
          "a number stands for a constant");
    check(assigned([](Knob a, Knob b) {
              return max(a, b) + min(a, b);
          }) == "out := max (a, b) + min (a, b);",
          "a maximum and a minimum");
    check(assigned([](Knob, Knob b) {
              return abs(b);
          }) == "out := abs (b);",
          "and an absolute value");
    check(assigned([](Knob a, Knob b) {
              return a + b + a;
          }) == "out := a + b + a;",
          "a sum of three is a sum of a sum, and reads as one");

    Diagram d;
    TwoKnobs knobs{d, 2.0f, false, 2.0f, true};
    {
        const Value sum   = knobs.a + knobs.b;
        const auto *built = dynamic_cast<const Sum *>(&sum.pin->owner);
        check(built != nullptr && built->operands.size() == 2
                      && built->operands[0].source == &knobs.a
                      && built->operands[1].source == &knobs.b,
              "a sum of two values is a Sum fed the two, in the order written");
    }
    {
        const Value higher = knobs.a > knobs.b;
        const auto *built =
                dynamic_cast<const Comparator *>(&higher.pin->owner);
        check(built != nullptr && built->operands[0].source == &knobs.a
                      && built->operands[1].source == &knobs.b,
              "a comparison is a Comparator: the first is the one that may be "
              "higher");
    }
    {
        // a value with a name, read by two sinks
        const Value twice = knobs.a + knobs.b;
        WideSink sink{d};
        sink.coarse = twice;
        sink.fine   = twice;
        Walk walk;
        walk.of(d);
        check(walk.refusals().empty()
                      && count_of(walk, Step::Kind::operation,
                                  &twice.pin->owner)
                                 == 1,
              "a named value read in two places is computed once");
    }
}

void test_a_delay_is_read_and_written_by_its_name() {
    check(LfoInTwoLines().program() == Lfo().program(),
          "the LFO written as two expressions is the program of the LFO "
          "written value by value");
    check(has(LfoInTwoLines().program(), "phase := wrap (phase + rate);"),
          "a delay that is added to is given itself and the change");

    Diagram d;
    TwoKnobs knobs{d, 8.0f, false, 1.0f, false};
    Delay first;
    Delay second;
    first  = knobs.a;
    second = first;
    check(first.operand.source == &knobs.a,
          "what is assigned to a delay is what it is given");
    check(second.operand.source == &first.result,
          "and a delay that is read is what it gives");
    GainSink sink{d};
    sink.gain = second;
    check(is(walk(sink.gain).bound(second.result), 8.0f, step, false),
          "so a delay given another's value has that state's bound");

    Delay kept{Overflow::saturate};
    check(kept.operand.overflow == Overflow::saturate
                  && first.operand.overflow == Overflow::refuse,
          "a delay says its overflow where it is declared, and one that says "
          "nothing refuses");
}

// ---- a voice, as the sound engine computes one ------------------------------

// One value of the channel a voice plays on: a multiplexer with one wire, to
// the pin that every channel has.
struct OfMyChannel : Multiplexer {
    OfMyChannel(const Pin &channel, const Pin &of_every_channel)
        : Multiplexer(1) {
        operation_index = channel;
        value(0)        = of_every_channel;
    }
};

// A channel's segments given to an envelope: each pin of the wide pin is
// selected for itself, from the channel the voice plays on.
struct SegmentsOfMyChannel {
    SegmentsOfMyChannel(Segments &fed, const Pin &channel,
                        const Segments &of_every_channel) {
        for (const auto pin : segment_pins) {
            selected.emplace_back(channel, of_every_channel.*pin);
            fed.*pin = selected.back().result;
        }
    }

    std::deque<OfMyChannel> selected;
};

// One voice, as the sound engine wires it (wire_voice in sound_engine.cpp). It
// is written as one of itself: it plays on one channel, which it picks among
// them all, and it knows nothing of the voices beside it.
//
// It says what the engine's voice computes and leaves out the machine's way of
// doing it, in three places. The key is a gate the envelopes read, where the
// engine's firmware writes each stage from outside. The mod envelope's depth
// onto the cutoff is the depth, where the engine holds a quarter of it and
// takes the product four times. And no sum saturates on the way: the pitch and the
// cutoff take the edge where they arrive, at their sinks.
struct Voice : Operation {
    // the voice's own
    Source channel{*this};      // the channel it plays on
    Source gate{*this};         // its key
    Source note{*this};         // in octaves from middle C
    Source amp_velocity{*this}; // each envelope's amount for the note struck
    Source mod_velocity{*this};

    // of every channel, for the voice to pick its own channel's from
    Segments amp_segments{*this};
    Segments mod_segments{*this};
    Source channel_pitch{*this};  // the bend and the pitch LFOs
    Source channel_cutoff{*this}; // the cutoff, its LFOs and the bend's share
    Source mod_cut_amount{*this}; // the mod envelope's depth onto the cutoff
    Source mod_pit_amount{*this}; // and onto the pitch
    Source key_track{*this};      // how far the cutoff follows the note

    // what it gives its partials
    Sink pitch{*this};
    Sink cutoff{*this};
    Sink gain{*this};

    EnvelopeCard amp;
    EnvelopeCard mod;

    SegmentsOfMyChannel my_amp_segments{amp.segments, channel, amp_segments};
    SegmentsOfMyChannel my_mod_segments{mod.segments, channel, mod_segments};
    OfMyChannel my_pitch{channel, channel_pitch};
    OfMyChannel my_cutoff{channel, channel_cutoff};
    OfMyChannel my_mod_cut_amount{channel, mod_cut_amount};
    OfMyChannel my_mod_pit_amount{channel, mod_pit_amount};
    OfMyChannel my_key_track{channel, key_track};

    // the mod envelope at the amount of the note struck, and what it moves
    // the pitch and the cutoff by
    Value modulation        = mod.output * mod_velocity;
    Value pitch_modulation  = modulation * my_mod_pit_amount.result;
    Value cutoff_modulation = modulation * my_mod_cut_amount.result;
    // the cutoff following the note
    Value cutoff_tracking = note * my_key_track.result;

    Voice() {
        amp.gate = gate;
        mod.gate = gate;

        gain   = amp.output * amp_velocity;
        pitch  = note + my_pitch.result + pitch_modulation;
        cutoff = cutoff_modulation + cutoff_tracking + my_cutoff.result;
    }
};

// What a preset and a key can ask for (docs/storage_format.md), in the sound
// engine's unit: octaves, at twelve semitones each. Each is the extent of its
// range, so the highest code a parameter holds is one step short of it, as a
// format's is.
constexpr float semitones_an_octave = 12.0f;
// MIDI note 127, counted from middle C's 60
constexpr float highest_note = 67.0f / semitones_an_octave;
// the mod envelope's depth onto the cutoff, 129 semitones either way
constexpr float cut_depth = 129.0f / semitones_an_octave;
// and onto the pitch, 48 semitones either way
constexpr float pitch_depth = 48.0f / semitones_an_octave;
// key tracking at 200 percent
constexpr float full_tracking = 2.0f;
// an envelope's amount for the note struck (amp_amount and mod_amount in
// sound_engine.cpp): the amp's is an amplitude, and the mod's runs from
// -0.125 to 2
constexpr float full_amp_amount = 1.0f;
constexpr float full_mod_amount = 2.0f;

// Sixteen channels and thirty-two voices, on the ranges a preset can ask for.
// A word is Q4.14, 8 at 2^-14: a channel's pitch and cutoff are words because
// the engine sums its LFOs and its bend into one, and the sinks are words
// because the partials take one.
struct Instrument : Operation {
    static Stated word(int count) {
        return {DataType::real, real_bound(8.0f, step, true), count};
    }

    static Stated every_channel(Bound bound) {
        return {DataType::real, bound, channel_count};
    }

    static Stated every_voice(Bound bound) {
        return {DataType::real, bound, voice_count};
    }

    // what every channel provides
    Segments amp_segments{*this, channel_count};
    Segments mod_segments{*this, channel_count};
    Source channel_pitch{*this, word(channel_count)};
    Source channel_cutoff{*this, word(channel_count)};
    // the engine holds the cut depth as a quarter of itself in a word, so its
    // step is four of a word's
    Source mod_cut_amount{
            *this, every_channel(real_bound(cut_depth, 4.0f * step, true))};
    Source mod_pit_amount{*this,
                          every_channel(real_bound(pitch_depth, step, true))};
    Source key_track{*this,
                     every_channel(real_bound(full_tracking, step, false))};

    // what every voice is given
    Source channel{
            *this,
            {DataType::natural, natural_max(channel_count - 1), voice_count}};
    Source gate{*this, {DataType::natural, natural_max(1), voice_count}};
    Source note{*this, every_voice(real_bound(highest_note, step, true))};
    Source amp_velocity{*this,
                        every_voice(real_bound(full_amp_amount, step, false))};
    Source mod_velocity{*this,
                        every_voice(real_bound(full_mod_amount, step, true))};

    // what every voice gives its partials, each a word. The pitch and the
    // cutoff take the edge, as the engine's sums do.
    Sink pitch;
    Sink cutoff;
    Sink gain{*this, word(voice_count)};

    Voice voice;

    explicit Instrument(Overflow at_the_sinks = Overflow::saturate)
        : pitch{*this, word(voice_count), at_the_sinks},
          cutoff{*this, word(voice_count), at_the_sinks} {
        voice.channel      = channel;
        voice.gate         = gate;
        voice.note         = note;
        voice.amp_velocity = amp_velocity;
        voice.mod_velocity = mod_velocity;
        connect(voice.amp_segments, amp_segments);
        connect(voice.mod_segments, mod_segments);
        voice.channel_pitch  = channel_pitch;
        voice.channel_cutoff = channel_cutoff;
        voice.mod_cut_amount = mod_cut_amount;
        voice.mod_pit_amount = mod_pit_amount;
        voice.key_track      = key_track;
        pitch                = voice.pitch;
        cutoff               = voice.cutoff;
        gain                 = voice.gain;

        label(channel, "channel");
        label(gate, "gate");
        label(note, "note");
        label(amp_velocity, "amp_velocity");
        label(mod_velocity, "mod_velocity");
        name_segments(amp_segments, "amp");
        name_segments(mod_segments, "mod");
        label(channel_pitch, "channel_pitch");
        label(channel_cutoff, "channel_cutoff");
        label(mod_cut_amount, "mod_cut_amount");
        label(mod_pit_amount, "mod_pit_amount");
        label(key_track, "key_track");
        name_envelope(voice.amp, "amp");
        name_envelope(voice.mod, "mod");
        label(voice.modulation, "modulation");
        label(voice.pitch_modulation, "pitch_modulation");
        label(voice.cutoff_modulation, "cutoff_modulation");
        label(voice.cutoff_tracking, "cutoff_tracking");
        label(pitch, "pitch");
        label(cutoff, "cutoff");
        label(gain, "gain");
    }

    void name_segments(const Segments &segments, const std::string &envelope) {
        label(segments.target_attack, envelope + "_target_attack");
        label(segments.target_decay, envelope + "_target_decay");
        label(segments.target_release, envelope + "_target_release");
        label(segments.rate_attack, envelope + "_rate_attack");
        label(segments.rate_decay, envelope + "_rate_decay");
        label(segments.rate_release, envelope + "_rate_release");
    }

    void name_envelope(const EnvelopeCard &envelope, const std::string &name) {
        label(envelope.level.result, name + "_level");
        label(envelope.stage.result, name + "_stage");
        label(envelope.last_gate.result, name + "_last_gate");
        label(envelope.target.result, name + "_target");
        label(envelope.rate.result, name + "_rate");
        label(envelope.reached, name + "_full");
        label(envelope.pressed, name + "_pressed");
    }
};

void show_the_voice() {
    Instrument instrument;
    const Voice &voice = instrument.voice;
    Inference inference;
    inference.of(instrument);

    std::printf("\na voice as the sound engine computes one, thirty-two on "
                "sixteen channels:\n\n");
    std::printf("%-26s %10s %12s  %-9s %s\n", "", "magnitude", "step", "sign",
                "bits");
    show("the note", inference, instrument.note);
    show("the channel it plays on", inference, instrument.channel);
    show("the amp velocity amount", inference, instrument.amp_velocity);
    show("the mod velocity amount", inference, instrument.mod_velocity);
    show("its channel's pitch", inference, voice.my_pitch.result);
    show("its channel's cutoff", inference, voice.my_cutoff.result);
    show("its channel's cut amount", inference, voice.my_mod_cut_amount.result);
    show("its channel's pitch amount", inference,
         voice.my_mod_pit_amount.result);
    show("its channel's key track", inference, voice.my_key_track.result);
    show("the amp target, by stage", inference, voice.amp.target.result);
    show("the amp rate, by stage", inference, voice.amp.rate.result);
    show("the amp level, a state", inference, voice.amp.level.result);
    show("the amp stage, a state", inference, voice.amp.stage.result);
    show("the mod level, a state", inference, voice.mod.level.result);
    show("the modulation", inference, voice.modulation);
    show("the pitch's modulation", inference, voice.pitch_modulation);
    show("the cutoff's modulation", inference, voice.cutoff_modulation);
    show("the cutoff's key tracking", inference, voice.cutoff_tracking);
    show("the pitch before its sink", inference, *instrument.pitch.source);
    show("the cutoff before its sink", inference, *instrument.cutoff.source);
    show("the gain before its sink", inference, *instrument.gain.source);
    show("the pitch, a parameter", inference, instrument.pitch);
    show("the cutoff, a parameter", inference, instrument.cutoff);
    show("the gain, a parameter", inference, instrument.gain);
    std::printf("\n%-26s %10d\n", "of the amp level there are",
                inference.count(voice.amp.level.result));
    std::printf("%-26s %10d\n", "of a channel's cutoff",
                inference.count(instrument.channel_cutoff));
    std::printf("%-26s %10d\n", "of the cutoff a voice gives",
                inference.count(voice.cutoff));
    for (const std::string &note : inference.notes()) {
        std::printf("NOTE %s\n", note.c_str());
    }
    std::printf("\nthe same as a program:\n\n%s\n",
                instrument.program().c_str());
}

void test_the_voice() {
    Instrument instrument;
    const Voice &voice = instrument.voice;
    Inference inference;
    inference.of(instrument);

    check(inference.notes().empty(),
          "the engine's voice is a diagram, and nothing in it is refused");
    check(inference.count(voice.amp.level.result) == voice_count
                  && inference.count(voice.mod.stage.result) == voice_count
                  && inference.count(voice.cutoff) == voice_count,
          "there are as many of a voice's states and sinks as voices");
    check(inference.count(instrument.channel_cutoff) == channel_count
                  && inference.count(voice.my_cutoff.result) == voice_count,
          "a channel's cutoff is one of sixteen, and the one a voice picks is "
          "its own");
    check(is(inference.bound(voice.amp.level.result), 2.0f, level_step, false)
                  && is(inference.bound(voice.mod.level.result), 2.0f,
                        level_step, false),
          "each envelope's level has the bound it has alone, its segments "
          "picked from a channel or not");
    // what each part of the pitch and of the cutoff reaches on its own, from
    // the ranges the parameters state
    const float sum_tolerance   = 1e-3f;
    const float modulation      = 2.0f * full_mod_amount;
    const float pitch_modulated = modulation * pitch_depth;
    const float cut_modulated   = modulation * cut_depth;
    const float tracked         = highest_note * full_tracking;
    check(is(inference.bound(voice.modulation), modulation, step, true,
             sum_tolerance),
          "the mod level of 2 at an amount of 2 either way is a modulation of "
          "4, signed");
    check(is(inference.bound(voice.pitch_modulation), pitch_modulated, step,
             true, sum_tolerance)
                  && is(inference.bound(voice.cutoff_modulation), cut_modulated,
                        step, true, sum_tolerance)
                  && is(inference.bound(voice.cutoff_tracking), tracked, step,
                        true, sum_tolerance),
          "the modulation moves the pitch by 16 octaves and the cutoff by 43, "
          "and the note's tracking moves the cutoff by 11");
    check(is(inference.bound(*instrument.pitch.source),
             highest_note + 8.0f + pitch_modulated, step, true, sum_tolerance),
          "the pitch is the note's 5.6, the channel's 8 and the modulation's "
          "16: 29.6");
    check(is(inference.bound(*instrument.cutoff.source),
             cut_modulated + tracked + 8.0f, step, true, sum_tolerance),
          "the cutoff is the modulation's 43, the tracking's 11 and the "
          "channel's 8: 62.2");
    check(is(inference.bound(*instrument.gain.source), 2.0f * full_amp_amount,
             step, false, sum_tolerance),
          "the gain is the level's 2 at an amount of 1, and fits its word");

    Walk walk;
    walk.of(instrument);
    int written = 0;
    for (const Step &taken : walk.steps()) {
        written += taken.kind == Step::Kind::state_write ? 1 : 0;
    }
    check(walk.refusals().empty() && written == 6,
          "the walk refuses nothing, and writes the six states of the two "
          "envelopes");

    const std::string program = instrument.program();
    check(has(program, "gain := amp_level * amp_velocity;"),
          "the gain is the amp envelope at the note's amount");
    check(has(program,
              "pitch_modulation := modulation * mod_pit_amount (channel);")
                  && has(program, "pitch := saturate (note + channel_pitch "
                                  "(channel) + pitch_modulation);"),
          "the pitch is the note, its channel's pitch and the modulation's "
          "share");
    check(has(program,
              "cutoff_modulation := modulation * mod_cut_amount (channel);")
                  && has(program,
                         "cutoff_tracking := note * key_track (channel);")
                  && has(program,
                         "cutoff := saturate (cutoff_modulation + "
                         "cutoff_tracking + channel_cutoff (channel));"),
          "the cutoff is the modulation's share, the tracking of the note and "
          "its channel's cutoff, the depth whole");
    check(has(program, "key_track          : array (0 .. 15) of delta "
                       "2.0**(-14) range 0.0 .. 2.0;")
                  && has(program, "cutoff_modulation  : array (0 .. 31) of "
                                  "delta 2.0**(-14) range -43.0 .. 43.0;"),
          "a parameter is declared at the range it states, and each part of "
          "the cutoff at the range it reaches");
    check(has(program,
              "amp_target := (case amp_stage is when 0 => amp_target_attack "
              "(channel), when 1 => amp_target_decay (channel), when 2 => "
              "amp_target_release (channel));"),
          "a segment picked by channel outside the envelope and by stage "
          "inside it reads as one table");

    Instrument refusing{Overflow::refuse};
    Inference refused;
    refused.of(refusing);
    check(says(refused, "{magnitude 29.5833, step 2^-14, signed} against "
                        "{magnitude 8.0000, step 2^-14, signed}")
                  && says(refused, "{magnitude 62.1667, step 2^-14, signed}"),
          "a voice whose sinks say nothing of overflow is refused: the pitch "
          "and the cutoff reach past a word");
}

int main() {
    show_the_listing();
    show_the_lfo();
    show_the_programs();
    show_the_selection();
    show_the_cards();
    show_the_selected_cards();
    show_the_voice();
    test_the_voice();
    test_an_expression_builds_operations();
    test_a_delay_is_read_and_written_by_its_name();
    test_a_wire_runs_from_a_source_to_a_sink();
    test_a_wire_passes_a_wall_at_a_pin();
    test_a_bound_is_stated_at_the_outermost_wall();
    test_a_sink_reads_what_is_written_into_a_state();
    test_what_the_signs_settle_of_a_comparison();
    test_what_the_signs_settle_of_a_maximum();
    test_the_program_writes_what_is_folded();
    test_a_refused_diagram_has_no_program();
    test_a_value_fits_on_each_side_of_zero();
    test_a_sum_is_counted_on_each_side_of_zero();
    test_a_product_multiplies_signs();
    test_a_maximum_and_a_minimum_reach_differently();
    test_a_multiplexer_of_reals();
    test_the_identities();
    test_the_data_type_a_computation_takes();
    test_a_real_whose_step_is_one_or_more();
    test_the_bits_of_the_specs_examples();
    test_a_state_through_a_product_closes_into_nothing();
    test_the_inference_refuses_a_loop_with_no_state();
    test_the_walk_starts_from_the_sinks();
    test_a_voice_selects_a_card_of_a_stack();
    test_an_envelope_is_a_card();
    test_two_cards_of_one_type();
    test_a_state_closed_through_a_card();
    test_a_step_through_a_card();
    test_the_counts_a_card_is_given();
    test_the_program();
    test_a_voice_selects_from_its_channel();
    test_stacks_of_two_counts();
    test_an_index_is_one_of_what_it_selects_among();
    test_the_level_closes_on_its_source();
    test_the_stage_is_the_set_it_selects();
    test_the_gate_drives_the_stage();
    test_the_words_bits();
    test_a_sum_adds_magnitudes();
    test_the_minimum_of_unsigned_is_smaller();
    test_a_signed_operand_makes_the_sum_signed();
    test_the_recognised_constants();
    test_a_constant_is_its_value();
    test_a_natural_where_a_real_belongs();
    test_the_walk();
    test_the_walks_refusals();
    test_a_state_of_one_parameter();
    test_a_state_that_keeps_its_value();
    test_a_state_of_a_chain();
    test_a_change_reads_another_state_first();
    test_a_cycle_of_states();
    test_a_state_nothing_reads();
    test_the_state_is_the_only_term_left_out();
    test_the_change_takes_the_level_step();
    test_the_strip_to_a_sink_takes_the_sink_step();
    test_the_finer_of_two_readers_governs();
    test_the_lfo();
    test_a_stated_bound_that_admits_one_value();
    test_a_multiplexer_of_two_sets();
    if (g_failures == 0) {
        std::printf("csp_graph: ALL PASS\n");
        return 0;
    }
    std::printf("csp_graph: FAIL (%d failures)\n", g_failures);
    return 1;
}
