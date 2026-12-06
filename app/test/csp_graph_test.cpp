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

// A graph of the nodes a test builds, so the small diagrams stay short; the two
// worked examples are subclasses, which is the real shape.
struct Graph : CspGraph {
    explicit Graph(std::initializer_list<Node *> nodes) {
        for (Node *node : nodes) {
            add(*node);
        }
    }
};

// The walk of a graph holding these nodes, started from its sinks.
Inference walk(std::initializer_list<Node *> nodes) {
    Graph graph{nodes};
    Inference inference;
    inference.of(graph);
    return inference;
}

// ---- the example: an envelope --------------------------------------------

// What the firmware provides: the targets and the rates of one voice's
// envelope.
struct EnvelopeKnobs : Parameter {
    enum Pin {
        gate,
        target_attack,
        target_decay,
        target_release,
        rate_attack,
        rate_decay,
        rate_release,
        count
    };

    EnvelopeKnobs()
        : Parameter({
                  // the key: down is 1 and up is 0, a set of two
                  {DataType::natural, natural_max(1)},
                  // a target is a level the envelope heads for, so the three
                  // share one range, that of the level
                  {DataType::real, real_bound(2.0f, target_step, false)},
                  {DataType::real, real_bound(2.0f, target_step, false)},
                  {DataType::real, real_bound(2.0f, target_step, false)},
                  // a rate is the share of the distance a pass covers, and its
                  // step is what makes a ten second attack reachable
                  {DataType::real, real_bound(1.0f, rate_step, false)},
                  {DataType::real, real_bound(1.0f, rate_step, false)},
                  {DataType::real, real_bound(1.0f, rate_step, false)},
          }) {}
};

// What the graph provides to the partials: the gain, in the platform's word.
struct GainSink : Parameter {
    enum Pin { gain, count };

    GainSink()
        : Parameter({
                  // a magnitude of 8 at a step of 2^-14, which is Q4.14: the
                  // word's values are less than 8
                  {DataType::real, real_bound(8.0f, step, true)},
          }) {}
};

// A sink that carries a count, where a natural's bound is its max.
struct CountSink : Parameter {
    enum Pin { number, count };

    explicit CountSink(int top)
        : Parameter({{DataType::natural, natural_max(top)}}) {}
};

// A sink with two values: one in the platform's word, one finer.
struct WideSink : Parameter {
    enum Pin { coarse, fine, count };

    WideSink()
        : Parameter({
                  {DataType::real, real_bound(8.0f, step, true)},
                  {DataType::real, real_bound(8.0f, fine_step, true)},
          }) {}
};

// The pin of a multiplexer that holds one entry of its table.
int entry(int index) {
    return Multiplexer::value + index;
}

// An envelope, which is a card: a type of node that holds its states and its
// computations as members. Its sink pins are what it is given and its source
// pin is the level. It knows nothing of what is wired to it, or of how many of
// it there are.
struct EnvelopeCard : Node {
    enum Pin {
        gate,
        target_attack,
        target_decay,
        target_release,
        rate_attack,
        rate_decay,
        rate_release,
        output,
        count
    };

    // The stages, by name: the constant that stands for one and the entry the
    // tables of targets and rates hold for it are both written with it.
    enum Stage { attack, decay, release };

    State level;     // a state, and nothing states its bound
    State stage;     // a state of its own: the diagram drives the machine
    State last_gate; // the gate a pass ago, to tell a key going down

    Constant one{1.0f};        // recognised: a comparator's scale
    Constant minus_one{-1.0f}; // recognised: a negation
    Constant attack_stage{DataType::natural, attack, natural_max(release)};
    Constant decay_stage{DataType::natural, decay, natural_max(release)};
    Constant release_stage{DataType::natural, release, natural_max(release)};

    Multiplexer target{3};
    Multiplexer rate{3};
    Sum distance{2};
    Product negated{2};
    Product step_product{2};
    Sum raised{2};
    Comparator reached;
    Comparator pressed;             // the pass in which the key goes down
    Multiplexer while_held{2};      // at full scale it is decay, else it stays
    Multiplexer unless_released{2}; // the gate up is release
    Multiplexer next_stage{2};      // and a key going down is attack

    EnvelopeCard() : Node(count) {
        target.pins[Multiplexer::pin_index] = {&stage, State::source};
        target.pins[entry(attack)]          = {this, target_attack};
        target.pins[entry(decay)]           = {this, target_decay};
        target.pins[entry(release)]         = {this, target_release};

        rate.pins[Multiplexer::pin_index] = {&stage, State::source};
        rate.pins[entry(attack)]          = {this, rate_attack};
        rate.pins[entry(decay)]           = {this, rate_decay};
        rate.pins[entry(release)]         = {this, rate_release};

        negated.pins[Operation::sink]     = {&level, State::source};
        negated.pins[Operation::sink + 1] = {&minus_one, Constant::source};

        distance.pins[Operation::sink]     = {&target, Operation::source};
        distance.pins[Operation::sink + 1] = {&negated, Operation::source};

        step_product.pins[Operation::sink]     = {&rate, Operation::source};
        step_product.pins[Operation::sink + 1] = {&distance, Operation::source};

        raised.pins[Operation::sink]     = {&level, State::source};
        raised.pins[Operation::sink + 1] = {&step_product, Operation::source};
        level.pins[State::sink]          = {&raised, Operation::source,
                                            Overflow::saturate};

        reached.pins[Operation::sink]     = {&level, State::source};
        reached.pins[Operation::sink + 1] = {&one, Constant::source};

        // the key goes down in the pass where the gate is above its last value
        last_gate.pins[State::sink]       = {this, gate};
        pressed.pins[Operation::sink]     = {this, gate};
        pressed.pins[Operation::sink + 1] = {&last_gate, State::source};

        // the stage is not looked up to find what follows it: a key going down
        // is attack, the gate up is release, and a held key goes on to decay at
        // full scale and otherwise stays where it is
        while_held.pins[Multiplexer::pin_index] = {&reached, Operation::source};
        while_held.pins[Multiplexer::value]     = {&stage, State::source};
        while_held.pins[Multiplexer::value + 1] = {&decay_stage,
                                                   Constant::source};

        unless_released.pins[Multiplexer::pin_index] = {this, gate};
        unless_released.pins[Multiplexer::value]     = {&release_stage,
                                                        Constant::source};
        unless_released.pins[Multiplexer::value + 1] = {&while_held,
                                                        Operation::source};

        next_stage.pins[Multiplexer::pin_index] = {&pressed, Operation::source};
        next_stage.pins[Multiplexer::value]     = {&unless_released,
                                                   Operation::source};
        next_stage.pins[Multiplexer::value + 1] = {&attack_stage,
                                                   Constant::source};
        stage.pins[State::sink] = {&next_stage, Operation::source};

        pins[output] = PinRef{&level, State::source};
    }
};

// An envelope given its knobs, pin for pin.
void connect(EnvelopeCard &card, EnvelopeKnobs &knobs) {
    card.pins[EnvelopeCard::gate]           = {&knobs, EnvelopeKnobs::gate};
    card.pins[EnvelopeCard::target_attack]  = {&knobs,
                                               EnvelopeKnobs::target_attack};
    card.pins[EnvelopeCard::target_decay]   = {&knobs,
                                               EnvelopeKnobs::target_decay};
    card.pins[EnvelopeCard::target_release] = {&knobs,
                                               EnvelopeKnobs::target_release};
    card.pins[EnvelopeCard::rate_attack] = {&knobs, EnvelopeKnobs::rate_attack};
    card.pins[EnvelopeCard::rate_decay]  = {&knobs, EnvelopeKnobs::rate_decay};
    card.pins[EnvelopeCard::rate_release] = {&knobs,
                                             EnvelopeKnobs::rate_release};
}

// The envelope as a diagram of its own: the knobs, one card and the sink.
struct Envelope : CspGraph {
    EnvelopeKnobs knobs;
    GainSink sink;
    EnvelopeCard card;

    Envelope() {
        connect(card, knobs);
        sink.pins[GainSink::gain] = {&card, EnvelopeCard::output};

        add(knobs);
        add(sink);
        add(card);

        label(knobs, EnvelopeKnobs::gate, "gate");
        label(knobs, EnvelopeKnobs::target_attack, "target_attack");
        label(knobs, EnvelopeKnobs::target_decay, "target_decay");
        label(knobs, EnvelopeKnobs::target_release, "target_release");
        label(knobs, EnvelopeKnobs::rate_attack, "rate_attack");
        label(knobs, EnvelopeKnobs::rate_decay, "rate_decay");
        label(knobs, EnvelopeKnobs::rate_release, "rate_release");
        label(card.level, State::source, "level");
        label(card.stage, State::source, "stage");
        label(card.last_gate, State::source, "last_gate");
        label(card.target, Operation::source, "target");
        label(card.rate, Operation::source, "rate");
        label(card.reached, Operation::source, "full");
        label(card.pressed, Operation::source, "pressed");
        label(sink, GainSink::gain, "gain");
    }
};

// ---- the LFO: a phase, a fold and the wave --------------------------------

// The LFO's knob: the rate the phase advances at, one turn a second at most.
struct LfoKnobs : Parameter {
    enum Pin { rate, count };

    LfoKnobs()
        : Parameter({{DataType::real, real_bound(1.0f, rate_step, false)}}) {}
};

// The LFO's sink: the wave, in the platform's word.
struct WaveSink : Parameter {
    enum Pin { wave, count };

    WaveSink() : Parameter({{DataType::real, real_bound(8.0f, step, true)}}) {}
};

// A triangle from a phase in one turn: the phase, one half less, folded, four
// times, one less. The phase wraps at the turn, which is what keeps it there;
// the model does not know the wrap, and closes the sum on the rate.
struct Lfo : CspGraph {
    LfoKnobs knobs;
    WaveSink sink;

    State phase;
    Sum advance{2}; // the phase and the rate: a sum that wraps at the turn

    Constant half{0.5f}; // a constant's bound is its value
    Constant four{4.0f};
    Constant one{1.0f};
    Constant minus_one{-1.0f};

    Product negated_half{2};
    Sum offset{2};
    AbsoluteValue folded;
    Product scaled{2};
    Product negated_one{2};
    Sum wave{2};

    Lfo() {
        advance.pins[Operation::sink]     = {&phase, State::source};
        advance.pins[Operation::sink + 1] = {&knobs, LfoKnobs::rate};
        phase.pins[State::sink] = {&advance, Operation::source, Overflow::wrap};

        negated_half.pins[Operation::sink]     = {&half, Constant::source};
        negated_half.pins[Operation::sink + 1] = {&minus_one, Constant::source};

        offset.pins[Operation::sink]     = {&phase, State::source};
        offset.pins[Operation::sink + 1] = {&negated_half, Operation::source};

        folded.pins[Operation::sink] = {&offset, Operation::source};

        scaled.pins[Operation::sink]     = {&four, Constant::source};
        scaled.pins[Operation::sink + 1] = {&folded, Operation::source};

        negated_one.pins[Operation::sink]     = {&one, Constant::source};
        negated_one.pins[Operation::sink + 1] = {&minus_one, Constant::source};

        wave.pins[Operation::sink]     = {&scaled, Operation::source};
        wave.pins[Operation::sink + 1] = {&negated_one, Operation::source};

        sink.pins[WaveSink::wave] = {&wave, Operation::source};

        add(knobs);
        add(sink);
        add(phase);
        add(advance);
        add(half);
        add(four);
        add(one);
        add(minus_one);
        add(negated_half);
        add(offset);
        add(folded);
        add(scaled);
        add(negated_one);
        add(wave);

        label(knobs, LfoKnobs::rate, "rate");
        label(phase, State::source, "phase");
        label(sink, WaveSink::wave, "wave");
    }
};

// ---- voices and channels: a stack that selects from a stack ---------------

// The instrument's own counts, so that the example is about something.
constexpr int channel_count = 16;
constexpr int voice_count   = 32;

// What every channel provides: its cutoff, and the three targets of its
// envelope side by side, a wide pin.
struct ChannelKnobs : Parameter {
    enum Pin { cutoff, target_attack, target_decay, target_release, count };

    ChannelKnobs()
        : Parameter({
                  {DataType::real, real_bound(8.0f, step, true)},
                  {DataType::real, real_bound(2.0f, target_step, false)},
                  {DataType::real, real_bound(2.0f, target_step, false)},
                  {DataType::real, real_bound(2.0f, target_step, false)},
          }) {
        size = channel_count;
    }
};

// What every voice is given: the channel it plays on, and the stage its
// envelope is in, which is a parameter here to keep the example to the
// selection.
struct VoiceKnobs : Parameter {
    enum Pin { channel, stage, count };

    VoiceKnobs()
        : Parameter({
                  {DataType::natural, natural_max(channel_count - 1)},
                  {DataType::natural, natural_max(2)},
          }) {
        size = voice_count;
    }
};

// What every voice gives: its channel's cutoff, and the target its envelope
// heads for.
struct VoiceSink : Parameter {
    enum Pin { cutoff, target, count };

    VoiceSink()
        : Parameter({
                  {DataType::real, real_bound(8.0f, step, true)},
                  {DataType::real, real_bound(2.0f, target_step, false)},
          }) {
        size = voice_count;
    }
};

struct Voices : CspGraph {
    ChannelKnobs channels;
    VoiceKnobs knobs;
    VoiceSink sink;

    Multiplexer cutoff{1}; // one pin, of the channel the voice plays on
    Multiplexer target{3}; // of that channel, the pin the stage says

    Voices() {
        cutoff.pins[Multiplexer::node_index] = {&knobs, VoiceKnobs::channel};
        cutoff.pins[Multiplexer::value] = {&channels, ChannelKnobs::cutoff};

        target.pins[Multiplexer::node_index] = {&knobs, VoiceKnobs::channel};
        target.pins[Multiplexer::pin_index]  = {&knobs, VoiceKnobs::stage};
        target.pins[Multiplexer::value]      = {&channels,
                                                ChannelKnobs::target_attack};
        target.pins[Multiplexer::value + 1]  = {&channels,
                                                ChannelKnobs::target_decay};
        target.pins[Multiplexer::value + 2]  = {&channels,
                                                ChannelKnobs::target_release};

        sink.pins[VoiceSink::cutoff] = {&cutoff, Operation::source};
        sink.pins[VoiceSink::target] = {&target, Operation::source};

        add(channels);
        add(knobs);
        add(sink);
        add(cutoff);
        add(target);

        label(knobs, VoiceKnobs::channel, "channel");
        label(knobs, VoiceKnobs::stage, "stage");
        label(channels, ChannelKnobs::cutoff, "channel_cutoff");
        label(channels, ChannelKnobs::target_attack, "target_attack");
        label(channels, ChannelKnobs::target_decay, "target_decay");
        label(channels, ChannelKnobs::target_release, "target_release");
        label(sink, VoiceSink::cutoff, "cutoff");
        label(sink, VoiceSink::target, "target");
    }
};

// ---- the bound the walk gives --------------------------------------------

void test_the_level_closes_on_its_source() {
    Envelope envelope;
    Inference inference;
    inference.of(envelope);

    const std::optional<Bound> bound =
            inference.bound(envelope.card.level, State::source);
    check(is(bound, 2.0f, rate_step * target_step, false),
          "the level's bound is the aim, and its step is the rates' multiplied");
    check(bits(*bound, DataType::real) == 1 + 30,
          "and that takes 31 bits: one of extent and 30 of fraction");
    check(inference.notes().empty(),
          "the level's write is four where the level holds two, and the level "
          "saturates rather than refusing it");
    check(envelope.card.level.pins[State::sink]->overflow == Overflow::saturate,
          "a level takes the edge");
}

void test_the_stage_is_the_set_it_selects() {
    Envelope envelope;
    Inference inference;
    inference.of(envelope);

    check(inference.type(envelope.card.stage, State::source)
                  == DataType::natural,
          "a stage is a natural, so its bound is a count");
    const std::optional<Bound> stage =
            inference.bound(envelope.card.stage, State::source);
    check(stage && stage->max == 2,
          "the stage's set runs from zero to two, three values");
    check(stage && bits(*stage, DataType::natural) == 2,
          "and two bits hold them");
    const std::optional<Bound> reached =
            inference.bound(envelope.card.reached, Operation::source);
    check(reached && reached->max == 1
                  && bits(*reached, DataType::natural) == 1,
          "a comparator's set is a bit, and it takes one bit");
}

void test_the_gate_drives_the_stage() {
    Envelope envelope;
    Inference inference;
    inference.of(envelope);

    const std::optional<Bound> key =
            inference.bound(envelope.knobs, EnvelopeKnobs::gate);
    check(key && key->max == 1 && bits(*key, DataType::natural) == 1,
          "the gate's set is a bit, and it takes one bit");
    check(inference.type(envelope.knobs, EnvelopeKnobs::gate)
                  == DataType::natural,
          "and a natural, since it selects");

    // a key going down is told from the gate and its last value, and the stage
    // keeps its own value where nothing moves it
    const std::optional<Bound> last_gate =
            inference.bound(envelope.card.last_gate, State::source);
    check(last_gate && last_gate->max == 1,
          "the gate a pass ago is the gate's set");
    const std::optional<Bound> pressed =
            inference.bound(envelope.card.pressed, Operation::source);
    check(pressed && pressed->max == 1
                  && bits(*pressed, DataType::natural) == 1,
          "a key going down is a truth, and it takes one bit");
    const std::optional<Bound> while_held =
            inference.bound(envelope.card.while_held, Operation::source);
    check(while_held && while_held->max == 2,
          "a stage that stays or goes on to decay is one of the three stages");
    const std::optional<Bound> next_stage =
            inference.bound(envelope.card.next_stage, Operation::source);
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

struct TwoKnobs : Parameter {
    enum Pin { a, b, count };

    TwoKnobs(float magnitude_a, bool signed_a, float magnitude_b, bool signed_b)
        : Parameter({
                  {DataType::real, real_bound(magnitude_a, step, signed_a)},
                  {DataType::real, real_bound(magnitude_b, step, signed_b)},
          }) {}
};

void test_a_sum_adds_magnitudes() {
    TwoKnobs knobs{8.0f, false, 8.0f, false};
    Sum sum{2};
    sum.pins[Operation::sink]     = {&knobs, TwoKnobs::a};
    sum.pins[Operation::sink + 1] = {&knobs, TwoKnobs::b};
    GainSink sink;
    sink.pins[GainSink::gain] = {&sum, Operation::source};

    const Inference inference = walk({&sink});
    check(is(inference.bound(sum, Operation::source), 16.0f, step, false),
          "a sum of two magnitudes of 8 has a magnitude of 16, and stays unsigned");
    const std::vector<std::string> &notes = inference.notes();
    check(notes.size() == 1
                  && notes[0].find(
                             "does not fit the location it is written into")
                             != std::string::npos,
          "and sixteen does not fit the word of eight it is written into");

    GainSink direct;
    direct.pins[GainSink::gain] = {&knobs, TwoKnobs::a};
    const Inference one         = walk({&direct});
    check(one.notes().empty(),
          "a word written into a word fits, and the walk says nothing");

    // the same sum into a sink that permits the shrink is no fault at all
    GainSink clipping;
    clipping.pins[GainSink::gain] = {&sum, Operation::source,
                                     Overflow::saturate};
    const Inference permitted     = walk({&clipping});
    check(permitted.notes().empty(),
          "a sink that saturates permits the magnitude to shrink at its pin");
}

void test_the_minimum_of_unsigned_is_smaller() {
    TwoKnobs knobs{8.0f, false, 1.0f, false};
    Minimum smaller{2};
    smaller.pins[Operation::sink]     = {&knobs, TwoKnobs::a};
    smaller.pins[Operation::sink + 1] = {&knobs, TwoKnobs::b};
    Maximum larger{2};
    larger.pins[Operation::sink]     = {&knobs, TwoKnobs::a};
    larger.pins[Operation::sink + 1] = {&knobs, TwoKnobs::b};
    Sum both{2};
    both.pins[Operation::sink]     = {&smaller, Operation::source};
    both.pins[Operation::sink + 1] = {&larger, Operation::source};
    GainSink sink;
    sink.pins[GainSink::gain] = {&both, Operation::source};

    const Inference inference = walk({&sink});
    check(is(inference.bound(smaller, Operation::source), 1.0f, step, false),
          "a minimum of two unsigned values keeps the smaller magnitude");
    check(is(inference.bound(larger, Operation::source), 8.0f, step, false),
          "a maximum keeps the larger");
}

void test_a_signed_operand_makes_the_sum_signed() {
    TwoKnobs knobs{8.0f, false, 2.0f, true};
    Sum sum{2};
    sum.pins[Operation::sink]     = {&knobs, TwoKnobs::a};
    sum.pins[Operation::sink + 1] = {&knobs, TwoKnobs::b};
    GainSink sink;
    sink.pins[GainSink::gain] = {&sum, Operation::source};

    const Inference inference = walk({&sink});
    check(is(inference.bound(sum, Operation::source), 10.0f, step, true),
          "a signed operand makes the sum signed");
}

void test_the_recognised_constants() {
    // a product by zero is zero even of a value whose bound is unknown, and a
    // product by minus one is a negation, not a product
    TwoKnobs knobs{8.0f, false, 1.0f, false};
    State level;
    Constant zero{0.0f};
    Constant minus_one{-1.0f};

    Product annihilated{2};
    annihilated.pins[Operation::sink]     = {&level, State::source};
    annihilated.pins[Operation::sink + 1] = {&zero, Constant::source};

    Product negated{2};
    negated.pins[Operation::sink]     = {&knobs, TwoKnobs::a};
    negated.pins[Operation::sink + 1] = {&minus_one, Constant::source};

    Sum both{2};
    both.pins[Operation::sink]     = {&annihilated, Operation::source};
    both.pins[Operation::sink + 1] = {&negated, Operation::source};
    GainSink sink;
    sink.pins[GainSink::gain] = {&both, Operation::source};

    const Inference inference = walk({&sink});
    const std::optional<Bound> none =
            inference.bound(annihilated, Operation::source);
    check(none && none->magnitude == 0.0f && !none->can_be_negative(),
          "a product by zero is zero, whatever the other factor's bound");
    check(is(inference.bound(negated, Operation::source), 8.0f, step, true),
          "a product by minus one is a negation: the same magnitude, now signed");
}

void test_a_natural_where_a_real_belongs() {
    Envelope envelope;
    envelope.card.unless_released.pins[Multiplexer::pin_index] = {
            &envelope.card.distance, Operation::source};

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

void show(const char *what, const Inference &inference, const Node &node,
          int pin) {
    const std::optional<Bound> bound   = inference.bound(node, pin);
    const std::optional<DataType> kind = inference.type(node, pin);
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
    show("gate, the key", inference, envelope.knobs, EnvelopeKnobs::gate);
    show("target attack", inference, envelope.knobs,
         EnvelopeKnobs::target_attack);
    show("target decay", inference, envelope.knobs,
         EnvelopeKnobs::target_decay);
    show("target release", inference, envelope.knobs,
         EnvelopeKnobs::target_release);
    show("rate attack", inference, envelope.knobs, EnvelopeKnobs::rate_attack);
    show("rate decay", inference, envelope.knobs, EnvelopeKnobs::rate_decay);
    show("rate release", inference, envelope.knobs,
         EnvelopeKnobs::rate_release);
    show("the target the stage picks", inference, envelope.card.target,
         Operation::source);
    show("the rate the stage picks", inference, envelope.card.rate,
         Operation::source);
    show("the distance to the target", inference, envelope.card.distance,
         Operation::source);
    show("the change each pass", inference, envelope.card.step_product,
         Operation::source);
    show("the level's next value", inference, envelope.card.raised,
         Operation::source);
    show("the level, a state", inference, envelope.card.level, State::source);
    show("the stage's next value", inference, envelope.card.next_stage,
         Operation::source);
    show("the stage, a state", inference, envelope.card.stage, State::source);
    show("at or above full scale", inference, envelope.card.reached,
         Operation::source);
    show("the gate a pass ago", inference, envelope.card.last_gate,
         State::source);
    show("the key going down", inference, envelope.card.pressed,
         Operation::source);
    show("the gain, a parameter", inference, envelope.sink, GainSink::gain);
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
    show("rate, the knob", inference, lfo.knobs, LfoKnobs::rate);
    show("the phase's change", inference, lfo.advance, Operation::source);
    show("the phase, a state", inference, lfo.phase, State::source);
    show("the phase less a half", inference, lfo.offset, Operation::source);
    show("folded", inference, lfo.folded, Operation::source);
    show("four times", inference, lfo.scaled, Operation::source);
    show("one less", inference, lfo.wave, Operation::source);
    show("the wave, a parameter", inference, lfo.sink, WaveSink::wave);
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
          "a state is assigned where its sink pin says what overflow does");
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

// A parameter of one real, standing for a stack of that many nodes.
struct Stacked : Parameter {
    enum Pin { value, count };

    explicit Stacked(int copies)
        : Parameter({{DataType::real, real_bound(8.0f, step, true)}}) {
        size = copies;
    }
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
    show("a voice's channel", inference, voices.knobs, VoiceKnobs::channel);
    show("a voice's stage", inference, voices.knobs, VoiceKnobs::stage);
    show("a channel's cutoff", inference, voices.channels,
         ChannelKnobs::cutoff);
    show("the cutoff a voice reads", inference, voices.cutoff,
         Operation::source);
    show("a channel's target", inference, voices.channels,
         ChannelKnobs::target_attack);
    show("the target a voice reads", inference, voices.target,
         Operation::source);
    for (const std::string &note : inference.notes()) {
        std::printf("NOTE %s\n", note.c_str());
    }
    std::printf("\nthe same as a program:\n\n%s\n", voices.program().c_str());

    Stacked channels{channel_count};
    Stacked sink{voice_count};
    sink.pins[Stacked::value] = {&channels, Stacked::value};
    std::printf("and the channels wired straight to the voices:\n\n");
    const Inference straight = walk({&sink});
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
    check(is(inference.bound(voices.cutoff, Operation::source), 8.0f, step,
             true),
          "what is selected has the pin's bound, whichever node it is");
    check(is(inference.bound(voices.target, Operation::source), 2.0f,
             target_step, false),
          "and so has a pin selected out of a node selected");
    const std::optional<Bound> channel =
            inference.bound(voices.knobs, VoiceKnobs::channel);
    check(channel && bits(*channel, DataType::natural) == 4,
          "one of sixteen channels is an index of four bits");
    check(inference.count(voices.cutoff, Operation::source) == voice_count
                  && inference.count(voices.channels, ChannelKnobs::cutoff)
                             == channel_count,
          "what a voice selects is as many as the voices, and what it selects "
          "from as many as the channels");

    const std::string program = voices.program();
    check(has(program, "cutoff := channel_cutoff (channel);"),
          "a value selected from a stack is indexed by the natural");
    check(has(program,
              "target := (case stage is when 0 => target_attack (channel), "
              "when 1 => target_decay (channel), "
              "when 2 => target_release (channel));"),
          "a node and a pin are selected together");
    check(has(program, "channel        : array (0 .. 31) of range 0 .. 15;"),
          "a stack is declared as an array");
}

void test_stacks_of_two_counts() {
    const char *refused = "no multiplexer says which node";
    {
        Stacked channels{channel_count};
        Stacked sink{voice_count};
        sink.pins[Stacked::value] = {&channels, Stacked::value};
        check(says(walk({&sink}), refused),
              "a stack wired to a stack of another count is refused");
    }
    {
        Stacked voices{voice_count};
        Stacked sink{1};
        sink.pins[Stacked::value] = {&voices, Stacked::value};
        check(says(walk({&sink}), refused),
              "and so is a stack that feeds one node");
    }
    {
        Stacked knob{1};
        Stacked sink{voice_count};
        sink.pins[Stacked::value] = {&knob, Stacked::value};
        check(walk({&sink}).notes().empty(),
              "one node feeds every node of a stack");
    }
    {
        Stacked knobs{voice_count};
        Stacked sink{voice_count};
        sink.pins[Stacked::value] = {&knobs, Stacked::value};
        check(walk({&sink}).notes().empty(),
              "two stacks of one count are wired node for node");
    }
}

void test_an_index_is_one_of_what_it_selects_among() {
    {
        Voices voices;
        voices.knobs.stated[VoiceKnobs::channel].bound = natural_max(7);
        Inference inference;
        inference.of(voices);
        check(says(inference, "its max is 7 and there are 16"),
              "an index of eight does not select among sixteen nodes");
    }
    {
        Voices voices;
        voices.knobs.stated[VoiceKnobs::stage].bound = natural_max(1);
        Inference inference;
        inference.of(voices);
        check(says(inference, "its max is 1 and there are 3"),
              "an index of two does not select among three pins");
    }
    {
        Voices voices;
        voices.target.pins[Multiplexer::pin_index].reset();
        Inference inference;
        inference.of(voices);
        check(says(inference, "no index to say which"),
              "several pins with no index to select among them are refused");
    }
}

// ---- the walk -------------------------------------------------------------

int count_of(const Walk &walk, Step::Kind kind, const Node *node) {
    int count = 0;
    for (const Step &step : walk.steps()) {
        if (step.kind == kind && step.node == node) {
            ++count;
        }
    }
    return count;
}

void test_the_walk() {
    Envelope envelope;
    Walk walk;
    walk.from(envelope.sink, GainSink::gain);

    check(walk.refusals().empty(), "the envelope walks");
    check(count_of(walk, Step::Kind::state_read, &envelope.card.level) == 1,
          "the level is read once");
    check(count_of(walk, Step::Kind::state_write, &envelope.card.level) == 1,
          "and written once, after what it depends on");

    const std::size_t before = walk.steps().size();
    walk.from(envelope.sink, GainSink::gain);
    check(walk.steps().size() == before,
          "a value already computed is not again");
}

void test_the_walks_refusals() {
    {
        GainSink sink;
        Walk walk;
        walk.from(sink, GainSink::gain);
        check(walk.refusals().size() == 1
                      && walk.refusals().front().kind
                                 == Refusal::Kind::open_pin,
              "a sink pin that points at nothing is refused");
    }
    {
        Sum stuck{1};
        stuck.pins[Operation::sink] = {&stuck, Operation::source};
        GainSink sink;
        sink.pins[GainSink::gain] = {&stuck, Operation::source};
        Walk walk;
        walk.from(sink, GainSink::gain);
        check(walk.refusals().size() == 1
                      && walk.refusals().front().kind
                                 == Refusal::Kind::self_dependent,
              "a value that depends on itself with no state is refused");
    }
}

// ---- a state's step -------------------------------------------------------

void test_a_state_of_one_parameter() {
    TwoKnobs knobs{8.0f, false, 2.0f, true};
    State held;
    held.pins[State::sink] = {&knobs, TwoKnobs::a};
    GainSink sink;
    sink.pins[GainSink::gain] = {&held, State::source};

    const Inference inference = walk({&sink});
    check(is(inference.bound(held, State::source), 8.0f, step, false),
          "a state written by one parameter takes that parameter's bound");
}

void test_a_state_that_keeps_its_value() {
    // a sample and hold: the state takes the knob when the trigger says so and
    // keeps its own value otherwise
    TwoKnobs knobs{8.0f, false, 2.0f, true};
    Constant trigger{DataType::natural, 1.0f, natural_max(1)};
    State held;
    Multiplexer taken{2};
    taken.pins[Multiplexer::pin_index] = {&trigger, Constant::source};
    taken.pins[Multiplexer::value]     = {&held, State::source};
    taken.pins[Multiplexer::value + 1] = {&knobs, TwoKnobs::a};
    held.pins[State::sink]             = {&taken, Operation::source};
    GainSink sink;
    sink.pins[GainSink::gain] = {&held, State::source};

    const Inference inference = walk({&sink});
    check(is(inference.bound(held, State::source), 8.0f, step, false),
          "a state that keeps its value or takes a parameter's has the "
          "parameter's bound");
    check(inference.notes().empty(), "and nothing is refused");
}

void test_a_state_of_a_chain() {
    TwoKnobs knobs{8.0f, false, 8.0f, false};
    Sum change{2};
    change.pins[Operation::sink]     = {&knobs, TwoKnobs::a};
    change.pins[Operation::sink + 1] = {&knobs, TwoKnobs::b};
    State accrued;
    accrued.pins[State::sink] = {&change, Operation::source};
    GainSink sink;
    sink.pins[GainSink::gain] = {&accrued, State::source};

    const Inference inference = walk({&sink});
    check(is(inference.bound(accrued, State::source), 16.0f, step, false),
          "a state written by a chain takes the chain's bound, steps and all");
}

void test_a_change_reads_another_state_first() {
    TwoKnobs knobs{8.0f, false, 1.0f, false};
    State first;
    first.pins[State::sink] = {&knobs, TwoKnobs::a};
    State second;
    second.pins[State::sink] = {&first, State::source};
    GainSink sink;
    sink.pins[GainSink::gain] = {&second, State::source};

    const Inference inference = walk({&sink});
    check(is(inference.bound(second, State::source), 8.0f, step, false),
          "a change that reads another state takes that state's bound first");
}

void test_a_cycle_of_states() {
    State left;
    State right;
    left.pins[State::sink]  = {&right, State::source};
    right.pins[State::sink] = {&left, State::source};
    GainSink sink;
    sink.pins[GainSink::gain] = {&left, State::source};

    const Inference inference = walk({&sink});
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
    TwoKnobs knobs{8.0f, false, 1.0f, false};
    State dead;
    dead.pins[State::sink] = {&knobs, TwoKnobs::a};
    State live;
    live.pins[State::sink] = {&knobs, TwoKnobs::b};
    GainSink sink;
    sink.pins[GainSink::gain] = {&live, State::source};

    Graph graph{&knobs, &dead, &live, &sink};
    Inference inference;
    inference.of(graph);
    check(!inference.bound(dead, State::source),
          "a state nothing reads is in no sink's expression, and has no bound");
    check(inference.notes().empty(), "and that is not a fault");
}

void test_a_constant_is_its_value() {
    Constant four{4.0f};
    Constant minus_one{-1.0f};
    Product negated{2};
    negated.pins[Operation::sink]     = {&four, Constant::source};
    negated.pins[Operation::sink + 1] = {&minus_one, Constant::source};
    GainSink sink;
    sink.pins[GainSink::gain] = {&negated, Operation::source};

    const Inference inference        = walk({&sink});
    const std::optional<Bound> value = inference.bound(four, Constant::source);
    check(is(value, 4.0f, 4.0f, false),
          "a constant's bound is its value: 4 at 4");
    check(value && bits(*value, DataType::real) == 0,
          "and it takes no data bits, since a constant is code");
    check(is(inference.bound(negated, Operation::source), 4.0f, 4.0f, true),
          "and a product of two constants is a constant: the same magnitude "
          "and step, now signed");
}

void test_the_state_is_the_only_term_left_out() {
    struct OneValue : Parameter {
        enum Pin { a, count };

        OneValue()
            : Parameter({{DataType::real, real_bound(0.0f, step, false)}}) {}
    };

    OneValue broken;
    Sum change{2};
    State accrued;
    // the state's own term is left out of its change; the other operand has no
    // bound, and the change is not approximated by the operand it knows
    change.pins[Operation::sink]     = {&accrued, State::source};
    change.pins[Operation::sink + 1] = {&broken, OneValue::a};
    accrued.pins[State::sink]        = {&change, Operation::source};
    GainSink sink;
    sink.pins[GainSink::gain] = {&accrued, State::source};

    const Inference inference = walk({&sink});
    check(!inference.bound(accrued, State::source),
          "a change is not approximated by the operands it happens to know");
}

// ---- what each value is carried at ---------------------------------------

void test_the_change_takes_the_level_step() {
    Envelope envelope;
    Inference inference;
    inference.of(envelope);

    const std::optional<Bound> change =
            inference.bound(envelope.card.step_product, Operation::source);
    check(is(change, 2.0f, rate_step * target_step, true),
          "the change each pass takes the level's step, 2^-20 times 2^-10");
    check(change && bits(*change, DataType::real) == 32,
          "and it takes 32 bits, one more than the unsigned level's 31, since "
          "it carries a sign");
    check(is(inference.bound(envelope.card.level, State::source), 2.0f,
             rate_step * target_step, false),
          "and the level it is written into keeps its own step");
}

void test_the_strip_to_a_sink_takes_the_sink_step() {
    Envelope envelope;
    Constant zero{0.0f};
    Sum shown{2};
    shown.pins[Operation::sink]        = {&envelope.card.level, State::source};
    shown.pins[Operation::sink + 1]    = {&zero, Constant::source};
    envelope.sink.pins[GainSink::gain] = {&shown, Operation::source};

    Inference inference;
    inference.of(envelope);
    check(is(inference.bound(shown, Operation::source), 2.0f, step, false),
          "a value on a stateless path to a sink takes the sink's step");
    check(is(inference.bound(envelope.card.level, State::source), 2.0f,
             rate_step * target_step, false),
          "and the state it is read from is not narrowed");
}

void test_the_finer_of_two_readers_governs() {
    TwoKnobs knobs{8.0f, false, 8.0f, false};
    Product product{2};
    product.pins[Operation::sink]     = {&knobs, TwoKnobs::a};
    product.pins[Operation::sink + 1] = {&knobs, TwoKnobs::b};
    WideSink sink;
    sink.pins[WideSink::coarse] = {&product, Operation::source};
    sink.pins[WideSink::fine]   = {&product, Operation::source};

    const Inference inference = walk({&sink});
    check(is(inference.bound(product, Operation::source), 64.0f, fine_step,
             false),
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
    check(lfo.phase.pins[State::sink]->overflow == Overflow::wrap,
          "a phase goes round");

    const std::optional<Bound> phase =
            inference.bound(lfo.phase, State::source);
    check(is(phase, 1.0f, rate_step, false),
          "the phase spans one turn, at the rate's step");
    check(phase && bits(*phase, DataType::real) == 20,
          "one turn at 2^-20 takes 20 bits");

    const std::optional<Bound> wave =
            inference.bound(lfo.wave, Operation::source);
    check(is(wave, 4.0f, step, true),
          "the wave is carried at the sink's step, and bounded at 4.0");
    check(wave && bits(*wave, DataType::real) == 17,
          "a 17-bit wave: a bound four times the peak of 1.0, since the fold's "
          "bound is a whole turn rather than a half, and one less is the "
          "larger of the two");
    check(is(inference.bound(lfo.sink, WaveSink::wave), 8.0f, step, true),
          "the sink states its own format");

    Walk walk;
    walk.from(lfo.sink, WaveSink::wave);
    check(walk.refusals().empty(), "and the LFO's diagram walks");
}

} // namespace


void test_a_stated_bound_that_admits_one_value() {
    struct OneValue : Parameter {
        enum Pin { a, count };

        OneValue()
            : Parameter({{DataType::real, real_bound(0.0f, step, false)}}) {}
    };

    OneValue knobs;
    Constant one{1.0f};
    Sum sum{2};
    sum.pins[Operation::sink]     = {&knobs, OneValue::a};
    sum.pins[Operation::sink + 1] = {&one, Constant::source};
    GainSink sink;
    sink.pins[GainSink::gain] = {&sum, Operation::source};

    const Inference inference             = walk({&sink});
    const std::vector<std::string> &notes = inference.notes();
    check(!notes.empty()
                  && notes.front().find("one value") != std::string::npos,
          "a parameter stating one value is reported, since it is no range");
}


void test_a_multiplexer_of_two_sets() {
    // one source of a set of two, one of a set of three: not one set
    Constant index{DataType::natural, 0.0f, natural_max(1)};
    Constant on{DataType::natural, 1.0f, natural_max(1)};
    Constant running{DataType::natural, 1.0f, natural_max(2)};
    Multiplexer choice{2};
    choice.pins[Multiplexer::pin_index] = {&index, Constant::source};
    choice.pins[Multiplexer::value]     = {&on, Constant::source};
    choice.pins[Multiplexer::value + 1] = {&running, Constant::source};

    CountSink sink{3};
    sink.pins[CountSink::number] = {&choice, Operation::source};

    const Inference inference = walk({&sink});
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
struct TwoEnvelopes : CspGraph {
    EnvelopeKnobs amp_knobs;
    EnvelopeKnobs mod_knobs;
    GainSink amp_sink;
    GainSink mod_sink;
    EnvelopeCard amp;
    EnvelopeCard mod;

    TwoEnvelopes() {
        for (Parameter *stack : std::initializer_list<Parameter *>{
                     &amp_knobs, &mod_knobs, &amp_sink, &mod_sink}) {
            stack->size = voice_count;
            add(*stack);
        }
        connect(amp, amp_knobs);
        connect(mod, mod_knobs);
        amp_sink.pins[GainSink::gain] = {&amp, EnvelopeCard::output};
        mod_sink.pins[GainSink::gain] = {&mod, EnvelopeCard::output};

        add(amp);
        add(mod);
    }
};

// A card that computes and holds nothing: what it is given, and a change added.
struct Adder : Node {
    enum Pin { value, change, sum, count };

    Sum added{2};

    Adder() : Node(count) {
        added.pins[Operation::sink]     = {this, value};
        added.pins[Operation::sink + 1] = {this, change};
        pins[sum]                       = PinRef{&added, Operation::source};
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
    show("the amp envelope's level", inference, voices.amp.level,
         State::source);
    show("the amp envelope's stage", inference, voices.amp.stage,
         State::source);
    show("the mod envelope's level", inference, voices.mod.level,
         State::source);
    show("the mod envelope's stage", inference, voices.mod.stage,
         State::source);
    show("the amp gain, a parameter", inference, voices.amp_sink,
         GainSink::gain);
    std::printf("\n%-26s %10d\n", "of the amp level there are",
                inference.count(voices.amp.level, State::source));
    std::printf("%-26s %10d\n", "of the mod stage there are",
                inference.count(voices.mod.stage, State::source));
    for (const std::string &note : inference.notes()) {
        std::printf("NOTE %s\n", note.c_str());
    }
    std::printf("\n");
}

void test_an_envelope_is_a_card() {
    Envelope envelope;
    Inference inference;
    inference.of(envelope);

    check(is(inference.bound(envelope.card, EnvelopeCard::output), 2.0f,
             level_step, false),
          "a card's source pin has the bound of what gives it");
    check(is(inference.bound(envelope.card, EnvelopeCard::rate_attack), 1.0f,
             rate_step, false),
          "and its sink pin the bound of what it is given");
    check(inference.type(envelope.card, EnvelopeCard::gate)
                  == DataType::natural,
          "a card's pin has the data type of what it is wired to");
    check(inference.count(envelope.card.level, State::source) == 1,
          "an envelope nothing stacked feeds is one");
}

void test_two_cards_of_one_type() {
    TwoEnvelopes voices;
    Inference inference;
    inference.of(voices);

    check(inference.notes().empty(),
          "a stack of voices that each hold two envelopes is a diagram");
    check(inference.count(voices.amp.level, State::source) == voice_count
                  && inference.count(voices.mod.stage, State::source)
                             == voice_count,
          "what a stack feeds is as many as the stack, a state in a card too");
    check(is(inference.bound(voices.mod.level, State::source), 2.0f, level_step,
             false),
          "each card's state has the bound it has alone");

    Walk walk;
    walk.from(voices.amp_sink, GainSink::gain);
    walk.from(voices.mod_sink, GainSink::gain);
    check(walk.refusals().empty(), "the walk passes through a card's pins");
    check(count_of(walk, Step::Kind::state_write, &voices.amp.level) == 1
                  && count_of(walk, Step::Kind::state_write, &voices.mod.level)
                             == 1,
          "and each card's state is written once");
}

void test_a_state_closed_through_a_card() {
    LfoKnobs knobs;
    WaveSink sink;
    State phase;
    Adder advance;
    advance.pins[Adder::value]  = {&phase, State::source};
    advance.pins[Adder::change] = {&knobs, LfoKnobs::rate};
    phase.pins[State::sink]     = {&advance, Adder::sum, Overflow::wrap};
    sink.pins[WaveSink::wave]   = {&phase, State::source};

    const Inference inference = walk({&sink});
    check(inference.notes().empty(),
          "a state whose change is computed in a card is a diagram");
    check(is(inference.bound(phase, State::source), 1.0f, rate_step, false),
          "a state's own term is left out through a card's pin");
}

void test_a_step_through_a_card() {
    Parameter knobs({{DataType::real, real_bound(2.0f, step, true)},
                     {DataType::real, real_bound(1.0f, step, false)}});
    GainSink sink;
    Product product{2};
    product.pins[Operation::sink]     = {&knobs, 0};
    product.pins[Operation::sink + 1] = {&knobs, 1};
    Adder card;
    card.pins[Adder::value]   = {&knobs, 0};
    card.pins[Adder::change]  = {&product, Operation::source};
    sink.pins[GainSink::gain] = {&card, Adder::sum};

    const Inference inference = walk({&sink});
    check(inference.notes().empty(), "a product read through a card fits");
    check(is(inference.bound(product, Operation::source), 2.0f, step, true),
          "a value read through a card's pin is carried at its reader's step");
    check(is(inference.bound(card, Adder::change), 2.0f, step, true),
          "and the card's pin carries what the value does");
}

void test_the_counts_a_card_is_given() {
    {
        Stacked channels{channel_count};
        Stacked voices{voice_count};
        Stacked sink{voice_count};
        Adder card;
        card.pins[Adder::value]   = {&channels, Stacked::value};
        card.pins[Adder::change]  = {&voices, Stacked::value};
        sink.pins[Stacked::value] = {&card, Adder::sum, Overflow::saturate};
        check(says(walk({&sink}), "16 into 32"),
              "two stacks of different counts are refused in a card as well");
    }
    {
        Stacked knob{1};
        Stacked sink{voice_count};
        Adder card;
        card.pins[Adder::value]   = {&knob, Stacked::value};
        card.pins[Adder::change]  = {&knob, Stacked::value};
        sink.pins[Stacked::value] = {&card, Adder::sum, Overflow::saturate};
        const Inference inference = walk({&sink});
        check(inference.notes().empty()
                      && inference.count(card, Adder::sum) == 1,
              "what nothing stacked feeds is one value, whatever reads it");
    }
    {
        EnvelopeCard card;
        GainSink sink;
        sink.pins[GainSink::gain] = {&card, EnvelopeCard::output};
        Walk walk;
        walk.from(sink, GainSink::gain);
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

    Negated(const Node &node, int pin) : Product(2) {
        pins[Operation::sink]     = PinRef{&node, pin};
        pins[Operation::sink + 1] = PinRef{&minus_one, Constant::source};
    }
};

// A sink with room for whatever a test adds up.
struct RoomySink : Parameter {
    enum Pin { value, count };

    RoomySink()
        : Parameter({{DataType::real, real_bound(64.0f, step, true)}}) {}
};

bool reaches(const std::optional<Bound> &bound, float magnitude, Sign sign) {
    return bound && close(bound->magnitude, magnitude, 1e-6f)
           && bound->sign == sign;
}

void test_a_sum_is_counted_on_each_side_of_zero() {
    TwoKnobs knobs{2.0f, false, 3.0f, false};
    TwoKnobs more{2.0f, true, 3.0f, false};
    Negated minus_b{knobs, TwoKnobs::b};
    Negated minus_c{more, TwoKnobs::b};

    Sum difference{2};
    difference.pins[Operation::sink]     = {&knobs, TwoKnobs::a};
    difference.pins[Operation::sink + 1] = {&minus_b, Operation::source};
    Sum from_signed{2};
    from_signed.pins[Operation::sink]     = {&more, TwoKnobs::a};
    from_signed.pins[Operation::sink + 1] = {&minus_b, Operation::source};
    Sum less_two{3};
    less_two.pins[Operation::sink]     = {&knobs, TwoKnobs::a};
    less_two.pins[Operation::sink + 1] = {&minus_b, Operation::source};
    less_two.pins[Operation::sink + 2] = {&minus_c, Operation::source};
    Sum both_negative{2};
    both_negative.pins[Operation::sink]     = {&minus_b, Operation::source};
    both_negative.pins[Operation::sink + 1] = {&minus_c, Operation::source};
    Sum nested{2};
    nested.pins[Operation::sink]     = {&knobs, TwoKnobs::a};
    nested.pins[Operation::sink + 1] = {&both_negative, Operation::source};

    Sum all{4};
    all.pins[Operation::sink]     = {&difference, Operation::source};
    all.pins[Operation::sink + 1] = {&from_signed, Operation::source};
    all.pins[Operation::sink + 2] = {&less_two, Operation::source};
    all.pins[Operation::sink + 3] = {&nested, Operation::source};
    RoomySink sink;
    sink.pins[RoomySink::value] = {&all, Operation::source};

    const Inference inference = walk({&sink});
    check(inference.notes().empty(), "the sums fit the sink they are read by");
    const std::optional<Bound> negation =
            inference.bound(minus_b, Operation::source);
    check(reaches(negation, 3.0f, Sign::non_positive)
                  && to_text(*negation, DataType::real).find("negative")
                             != std::string::npos,
          "the negation of an unsigned value cannot be positive");
    check(reaches(inference.bound(difference, Operation::source), 3.0f,
                  Sign::either),
          "an unsigned 2 less an unsigned 3 reaches as far as the larger");
    check(reaches(inference.bound(from_signed, Operation::source), 5.0f,
                  Sign::either),
          "a signed 2 less an unsigned 3 adds below zero, and reaches 5");
    check(reaches(inference.bound(less_two, Operation::source), 6.0f,
                  Sign::either),
          "two values of 3 subtracted add up below zero, and reach 6");
    check(reaches(inference.bound(both_negative, Operation::source), 6.0f,
                  Sign::non_positive),
          "a sum of values that cannot be positive cannot be positive");
    check(reaches(inference.bound(nested, Operation::source), 6.0f,
                  Sign::either),
          "a sum that cannot be positive is subtracted like a negation");
}

void test_a_product_multiplies_signs() {
    TwoKnobs knobs{2.0f, false, 3.0f, false};
    TwoKnobs more{2.0f, true, 3.0f, false};
    Negated minus_b{knobs, TwoKnobs::b};
    Negated minus_c{more, TwoKnobs::b};

    Product two_negative{2};
    two_negative.pins[Operation::sink]     = {&minus_b, Operation::source};
    two_negative.pins[Operation::sink + 1] = {&minus_c, Operation::source};
    Product one_negative{2};
    one_negative.pins[Operation::sink]     = {&minus_b, Operation::source};
    one_negative.pins[Operation::sink + 1] = {&knobs, TwoKnobs::a};
    Product one_either{2};
    one_either.pins[Operation::sink]     = {&more, TwoKnobs::a};
    one_either.pins[Operation::sink + 1] = {&knobs, TwoKnobs::a};

    Sum all{3};
    all.pins[Operation::sink]     = {&two_negative, Operation::source};
    all.pins[Operation::sink + 1] = {&one_negative, Operation::source};
    all.pins[Operation::sink + 2] = {&one_either, Operation::source};
    RoomySink sink;
    sink.pins[RoomySink::value] = {&all, Operation::source};

    const Inference inference = walk({&sink});
    check(reaches(inference.bound(two_negative, Operation::source), 9.0f,
                  Sign::non_negative),
          "two values that cannot be positive give a product that cannot be "
          "negative");
    check(reaches(inference.bound(one_negative, Operation::source), 6.0f,
                  Sign::non_positive),
          "one that cannot be positive gives a product that cannot be either");
    check(reaches(inference.bound(one_either, Operation::source), 4.0f,
                  Sign::either),
          "one operand that may be either lets the product change sign");
}

void test_a_maximum_and_a_minimum_reach_differently() {
    TwoKnobs knobs{8.0f, true, 2.0f, false};
    Constant zero{0.0f};

    Maximum signed_or_zero{2};
    signed_or_zero.pins[Operation::sink]     = {&knobs, TwoKnobs::a};
    signed_or_zero.pins[Operation::sink + 1] = {&zero, Constant::source};
    Minimum signed_and_zero{2};
    signed_and_zero.pins[Operation::sink]     = {&knobs, TwoKnobs::a};
    signed_and_zero.pins[Operation::sink + 1] = {&zero, Constant::source};
    Maximum unsigned_or_zero{2};
    unsigned_or_zero.pins[Operation::sink]     = {&knobs, TwoKnobs::b};
    unsigned_or_zero.pins[Operation::sink + 1] = {&zero, Constant::source};
    Minimum unsigned_and_zero{2};
    unsigned_and_zero.pins[Operation::sink]     = {&knobs, TwoKnobs::b};
    unsigned_and_zero.pins[Operation::sink + 1] = {&zero, Constant::source};
    Maximum larger{2};
    larger.pins[Operation::sink]     = {&knobs, TwoKnobs::a};
    larger.pins[Operation::sink + 1] = {&knobs, TwoKnobs::b};
    Minimum smaller{2};
    smaller.pins[Operation::sink]     = {&knobs, TwoKnobs::a};
    smaller.pins[Operation::sink + 1] = {&knobs, TwoKnobs::b};
    AbsoluteValue folded;
    folded.pins[Operation::sink] = {&knobs, TwoKnobs::a};

    Sum all{7};
    int pin = Operation::sink;
    for (const Node *node : std::initializer_list<const Node *>{
                 &signed_or_zero, &signed_and_zero, &unsigned_or_zero,
                 &unsigned_and_zero, &larger, &smaller, &folded}) {
        all.pins[static_cast<std::size_t>(pin++)] =
                PinRef{node, Operation::source};
    }
    RoomySink sink;
    sink.pins[RoomySink::value] = {&all, Operation::source};

    const Inference inference = walk({&sink});
    check(reaches(inference.bound(signed_or_zero, Operation::source), 8.0f,
                  Sign::non_negative),
          "a maximum with zero cannot be negative");
    check(reaches(inference.bound(signed_and_zero, Operation::source), 8.0f,
                  Sign::non_positive),
          "a minimum with zero cannot be positive");
    check(is(inference.bound(unsigned_or_zero, Operation::source), 2.0f, step,
             false),
          "a maximum of an unsigned value and zero is the value itself");
    check(reaches(inference.bound(unsigned_and_zero, Operation::source), 0.0f,
                  Sign::non_negative),
          "a minimum of an unsigned value and zero is zero");
    check(reaches(inference.bound(larger, Operation::source), 8.0f,
                  Sign::non_negative),
          "a maximum can be negative only when both operands can");
    check(reaches(inference.bound(smaller, Operation::source), 8.0f,
                  Sign::either),
          "a minimum can be negative when either operand can");
    check(is(inference.bound(folded, Operation::source), 8.0f, step, false),
          "an absolute value cannot be negative, at its operand's magnitude");
}

// ---- what the spec says of each computation, and of what is refused -------

void test_a_multiplexer_of_reals() {
    Parameter knobs({{DataType::real, real_bound(8.0f, step, true)},
                     {DataType::real, real_bound(2.0f, fine_step, false)},
                     {DataType::natural, natural_max(1)}});
    Multiplexer either{2};
    either.pins[Multiplexer::pin_index] = {&knobs, 2};
    either.pins[Multiplexer::value]     = {&knobs, 0};
    either.pins[Multiplexer::value + 1] = {&knobs, 1};
    WideSink sink;
    sink.pins[WideSink::fine] = {&either, Operation::source};

    const Inference inference = walk({&sink});
    check(inference.notes().empty(), "a multiplexer of two reals is a diagram");
    check(is(inference.bound(either, Operation::source), 8.0f, fine_step, true),
          "a multiplexer has the largest magnitude and the finest step of its "
          "values, and can be negative if any of them can");
}

void test_the_identities() {
    TwoKnobs knobs{8.0f, true, 1.0f, false};
    Constant one{1.0f};
    Constant zero{0.0f};
    Product same{2};
    same.pins[Operation::sink]     = {&knobs, TwoKnobs::a};
    same.pins[Operation::sink + 1] = {&one, Constant::source};
    Sum also{2};
    also.pins[Operation::sink]     = {&knobs, TwoKnobs::a};
    also.pins[Operation::sink + 1] = {&zero, Constant::source};
    WideSink sink;
    sink.pins[WideSink::coarse] = {&same, Operation::source};
    sink.pins[WideSink::fine]   = {&also, Operation::source};

    const Inference inference = walk({&sink});
    check(inference.notes().empty(), "an identity changes no bound");
    check(is(inference.bound(same, Operation::source), 8.0f, step, true),
          "a product by one is the other factor, at its magnitude and step");
    check(is(inference.bound(also, Operation::source), 8.0f, step, true),
          "a sum with zero is the other operand");
}

void test_the_data_type_a_computation_takes() {
    Parameter knobs({{DataType::natural, natural_max(2)},
                     {DataType::real, real_bound(8.0f, step, true)}});
    {
        Comparator mixed;
        mixed.pins[Operation::sink]     = {&knobs, 0};
        mixed.pins[Operation::sink + 1] = {&knobs, 1};
        CountSink sink{1};
        sink.pins[CountSink::number] = {&mixed, Operation::source};
        check(says(walk({&sink}), "data type"),
              "a comparator of a natural and a real is refused");
    }
    {
        Sum mixed{2};
        mixed.pins[Operation::sink]     = {&knobs, 0};
        mixed.pins[Operation::sink + 1] = {&knobs, 1};
        GainSink sink;
        sink.pins[GainSink::gain] = {&mixed, Operation::source};
        check(says(walk({&sink}), "data type"),
              "a natural in a sum is refused, since a natural is not "
              "arithmetic");
    }
}

void test_a_real_whose_step_is_one_or_more() {
    Parameter knobs({{DataType::real, real_bound(8.0f, 1.0f, false)}});
    GainSink sink;
    sink.pins[GainSink::gain] = {&knobs, 0};
    check(says(walk({&sink}), "step is one or more"),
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
    TwoKnobs knobs{8.0f, false, 1.0f, false};
    State level;
    Product scaled{2};
    scaled.pins[Operation::sink]     = {&level, State::source};
    scaled.pins[Operation::sink + 1] = {&knobs, TwoKnobs::b};
    level.pins[State::sink] = {&scaled, Operation::source, Overflow::saturate};
    GainSink sink;
    sink.pins[GainSink::gain] = {&level, State::source};

    const Inference inference = walk({&sink});
    check(!inference.bound(level, State::source)
                  && says(inference, "never settles"),
          "a state fed back through a product with another value closes into "
          "nothing, and the diagram is refused");
}

void test_the_inference_refuses_a_loop_with_no_state() {
    const char *refused = "depends on itself with no state between";
    {
        Sum stuck{1};
        stuck.pins[Operation::sink] = {&stuck, Operation::source};
        GainSink sink;
        sink.pins[GainSink::gain] = {&stuck, Operation::source};
        check(says(walk({&sink}), refused),
              "a value that depends on itself is refused by the inference");
    }
    {
        struct Ring : Node {
            enum Pin { a, b, count };

            Ring() : Node(count) {
                pins[a] = PinRef{this, b};
                pins[b] = PinRef{this, a};
            }
        };

        Ring ring;
        GainSink sink;
        sink.pins[GainSink::gain] = {&ring, Ring::a};
        check(says(walk({&sink}), refused),
              "and so are a card's pins wired in a ring");
        Walk backward;
        backward.from(sink, GainSink::gain);
        check(backward.refusals().size() == 1
                      && backward.refusals().front().kind
                                 == Refusal::Kind::self_dependent,
              "which the backward walk refuses as well");
    }
}

void test_the_walk_starts_from_the_sinks() {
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
              "the backward walk starts from every sink the graph has");
    }
    {
        TwoKnobs knobs{2.0f, false, 2.0f, false};
        Sum shared{2};
        shared.pins[Operation::sink]     = {&knobs, TwoKnobs::a};
        shared.pins[Operation::sink + 1] = {&knobs, TwoKnobs::b};
        Sum dead{2};
        dead.pins[Operation::sink]     = {&knobs, TwoKnobs::a};
        dead.pins[Operation::sink + 1] = {&knobs, TwoKnobs::b};
        WideSink sink;
        sink.pins[WideSink::coarse] = {&shared, Operation::source};
        sink.pins[WideSink::fine]   = {&shared, Operation::source};

        Graph graph{&knobs, &shared, &dead, &sink};
        Walk walk;
        walk.of(graph);
        check(count_of(walk, Step::Kind::operation, &shared) == 1,
              "a part that two sinks both need is computed once");
        check(count_of(walk, Step::Kind::operation, &dead) == 0,
              "what no sink depends on is dead, and gets no step");
    }
}

// ---- a stack of cards, and what selects one of them -----------------------

// Sixteen channels that each hold a card, and thirty-two voices that each
// select one channel's card. The multiplexer has one wire, to the card's pin.
struct SelectedCards : CspGraph {
    ChannelKnobs channels;
    VoiceKnobs knobs;
    VoiceSink sink;

    Adder mix; // a card of every channel: two of its targets added
    Multiplexer selected{1};

    SelectedCards() {
        mix.pins[Adder::value]  = {&channels, ChannelKnobs::target_attack};
        mix.pins[Adder::change] = {&channels, ChannelKnobs::target_decay};
        selected.pins[Multiplexer::node_index] = {&knobs, VoiceKnobs::channel};
        selected.pins[Multiplexer::value]      = {&mix, Adder::sum};
        sink.pins[VoiceSink::cutoff]           = {&selected, Operation::source};

        add(channels);
        add(knobs);
        add(sink);
        add(mix);
        add(selected);
    }
};

void show_the_selected_cards() {
    SelectedCards voices;
    Inference inference;
    inference.of(voices);

    std::printf("\nthirty-two voices, each selecting one card of sixteen:\n\n");
    std::printf("%-26s %10s %12s  %-9s %s\n", "", "magnitude", "step", "sign",
                "bits");
    show("a channel card's sum", inference, voices.mix, Adder::sum);
    show("the sum a voice selects", inference, voices.selected,
         Operation::source);
    std::printf("\n%-26s %10d\n", "of a card's sum there are",
                inference.count(voices.mix, Adder::sum));
    std::printf("%-26s %10d\n", "of the selected there are",
                inference.count(voices.selected, Operation::source));
    for (const std::string &note : inference.notes()) {
        std::printf("NOTE %s\n", note.c_str());
    }
    std::printf("\n");
}

void test_a_voice_selects_a_card_of_a_stack() {
    {
        SelectedCards voices;
        Inference inference;
        inference.of(voices);
        check(inference.notes().empty(),
              "a stack of voices selecting from a stack of cards is a diagram");
        check(inference.count(voices.mix, Adder::sum) == channel_count
                      && inference.count(voices.selected, Operation::source)
                                 == voice_count,
              "there are as many of the card as channels, and as many of what "
              "is selected as voices");
        check(is(inference.bound(voices.selected, Operation::source), 4.0f,
                 target_step, false),
              "what is selected has the bound of the card's pin");
    }
    {
        SelectedCards voices;
        voices.knobs.stated[VoiceKnobs::channel].bound = natural_max(7);
        Inference inference;
        inference.of(voices);
        check(says(inference, "its max is 7 and there are 16"),
              "an index of eight values does not select among sixteen cards");
    }
    {
        SelectedCards voices;
        voices.sink.pins[VoiceSink::cutoff] = {&voices.mix, Adder::sum};
        Inference inference;
        inference.of(voices);
        check(says(inference, "16 into 32"),
              "sixteen cards wired straight to thirty-two voices are refused");
    }
    {
        Parameter pickers({{DataType::natural, natural_max(voice_count - 1)}});
        pickers.size = voice_count;
        Stacked values{voice_count};
        Stacked sink{voice_count};
        Multiplexer selected{1};
        selected.pins[Multiplexer::node_index] = {&pickers, 0};
        selected.pins[Multiplexer::value]      = {&values, Stacked::value};
        sink.pins[Stacked::value]              = {&selected, Operation::source};
        check(walk({&sink}).notes().empty(),
              "two stacks of one count select when a node index is wired");

        pickers.stated[0].bound = natural_max(channel_count - 1);
        check(says(walk({&sink}), "its max is 15 and there are 32"),
              "and the index is then one of the nodes it selects among");
    }
}

// ---- what the signs settle is folded, and what fits a location ------------

bool is_pin(const std::optional<PinRef> &held, const Node &node, int pin) {
    return held && held->node == &node && held->pin == pin;
}

void test_what_the_signs_settle_of_a_comparison() {
    TwoKnobs knobs{8.0f, true, 2.0f, false};
    Constant zero{0.0f};
    Negated minus_b{knobs, TwoKnobs::b};

    Comparator zero_above_unsigned;
    zero_above_unsigned.pins[Operation::sink]     = {&zero, Constant::source};
    zero_above_unsigned.pins[Operation::sink + 1] = {&knobs, TwoKnobs::b};
    Comparator unsigned_above_zero;
    unsigned_above_zero.pins[Operation::sink]     = {&knobs, TwoKnobs::b};
    unsigned_above_zero.pins[Operation::sink + 1] = {&zero, Constant::source};
    Comparator negation_above_unsigned;
    negation_above_unsigned.pins[Operation::sink]     = {&minus_b,
                                                         Operation::source};
    negation_above_unsigned.pins[Operation::sink + 1] = {&knobs, TwoKnobs::b};
    Comparator signed_above_zero;
    signed_above_zero.pins[Operation::sink]     = {&knobs, TwoKnobs::a};
    signed_above_zero.pins[Operation::sink + 1] = {&zero, Constant::source};

    CountSink first{1};
    CountSink second{1};
    CountSink third{1};
    CountSink fourth{1};
    first.pins[CountSink::number]  = {&zero_above_unsigned, Operation::source};
    second.pins[CountSink::number] = {&unsigned_above_zero, Operation::source};
    third.pins[CountSink::number]  = {&negation_above_unsigned,
                                      Operation::source};
    fourth.pins[CountSink::number] = {&signed_above_zero, Operation::source};

    const Inference inference = walk({&first, &second, &third, &fourth});
    check(inference.notes().empty(), "the comparisons are a diagram");
    check(inference.value(zero_above_unsigned, Operation::source) == 0.0f,
          "zero is never higher than an unsigned value, so that folds to 0");
    check(!inference.value(unsigned_above_zero, Operation::source),
          "an unsigned value above zero is not settled: both may be zero");
    check(inference.value(negation_above_unsigned, Operation::source) == 0.0f,
          "a value that cannot be positive is never higher than one that "
          "cannot be negative");
    check(!inference.value(signed_above_zero, Operation::source),
          "a value that may be either is settled by no sign");
}

void test_what_the_signs_settle_of_a_maximum() {
    TwoKnobs knobs{8.0f, true, 2.0f, false};
    Parameter fine({{DataType::real, real_bound(1.0f, fine_step, false)}});
    Constant zero{0.0f};
    Negated minus_fine{fine, 0};

    Maximum kept{2};
    kept.pins[Operation::sink]     = {&knobs, TwoKnobs::b};
    kept.pins[Operation::sink + 1] = {&zero, Constant::source};
    Minimum nothing{2};
    nothing.pins[Operation::sink]     = {&knobs, TwoKnobs::b};
    nothing.pins[Operation::sink + 1] = {&zero, Constant::source};
    AbsoluteValue plain;
    plain.pins[Operation::sink] = {&knobs, TwoKnobs::b};
    AbsoluteValue folding;
    folding.pins[Operation::sink] = {&knobs, TwoKnobs::a};
    Maximum clipped{2};
    clipped.pins[Operation::sink]     = {&knobs, TwoKnobs::a};
    clipped.pins[Operation::sink + 1] = {&zero, Constant::source};
    Maximum coarse{2};
    coarse.pins[Operation::sink]     = {&minus_fine, Operation::source};
    coarse.pins[Operation::sink + 1] = {&knobs, TwoKnobs::b};

    Sum all{5};
    int pin = Operation::sink;
    for (const Node *node : std::initializer_list<const Node *>{
                 &kept, &nothing, &plain, &folding, &clipped}) {
        all.pins[static_cast<std::size_t>(pin++)] =
                PinRef{node, Operation::source};
    }
    RoomySink sink;
    sink.pins[RoomySink::value] = {&all, Operation::source};
    WideSink finer;
    finer.pins[WideSink::fine] = {&coarse, Operation::source};

    const Inference inference = walk({&sink, &finer});
    check(inference.notes().empty(), "the folded values are a diagram");
    check(is_pin(inference.same_as(kept, Operation::source), knobs,
                 TwoKnobs::b),
          "a maximum of an unsigned value with zero is the value itself");
    check(is_pin(inference.same_as(nothing, Operation::source), zero,
                 Constant::source)
                  && inference.value(nothing, Operation::source) == 0.0f,
          "a minimum of an unsigned value with zero is zero");
    check(is_pin(inference.same_as(plain, Operation::source), knobs,
                 TwoKnobs::b),
          "an absolute value of an unsigned value is the value");
    check(!inference.same_as(folding, Operation::source)
                  && !inference.same_as(clipped, Operation::source),
          "a value that may be either is folded by no sign");
    check(is_pin(inference.same_as(coarse, Operation::source), knobs,
                 TwoKnobs::b)
                  && is(inference.bound(coarse, Operation::source), 2.0f, step,
                        false),
          "what is folded has its operand's bound, the step as well: 2^-14 "
          "where the operand it is not has 2^-20");
}

void test_the_program_writes_what_is_folded() {
    TwoKnobs knobs{8.0f, true, 2.0f, false};
    Constant zero{0.0f};
    Maximum kept{2};
    kept.pins[Operation::sink]     = {&knobs, TwoKnobs::b};
    kept.pins[Operation::sink + 1] = {&zero, Constant::source};
    Comparator never;
    never.pins[Operation::sink]     = {&zero, Constant::source};
    never.pins[Operation::sink + 1] = {&knobs, TwoKnobs::b};
    GainSink sink;
    sink.pins[GainSink::gain] = {&kept, Operation::source};
    CountSink flag{1};
    flag.pins[CountSink::number] = {&never, Operation::source};

    Graph graph{&knobs, &sink, &flag};
    graph.label(knobs, TwoKnobs::b, "b");
    graph.label(sink, GainSink::gain, "gain");
    graph.label(flag, CountSink::number, "flag");
    const std::string program = graph.program();
    check(has(program, "gain := b;"),
          "a maximum the signs settle is written as the operand it is");
    check(has(program, "flag := 0;"),
          "and a comparison they settle as the number it is");
}

void test_a_refused_diagram_has_no_program() {
    const char *open_pin = "-- refused: a sink pin points at no source\n";
    const char *loop =
            "-- refused: a value that depends on itself with no state between\n";
    TwoKnobs knobs{2.0f, false, 2.0f, false};
    {
        // a card with one of its two operands left unwired
        Adder adder;
        adder.pins[Adder::value] = {&knobs, TwoKnobs::a};
        RoomySink sink;
        sink.pins[RoomySink::value] = {&adder, Adder::sum};
        Graph graph{&knobs, &sink, &adder};
        check(graph.program() == open_pin,
              "a card's pin left unwired: the refusal stands in the program's "
              "place");
    }
    {
        Sum half{2};
        half.pins[Operation::sink] = {&knobs, TwoKnobs::a};
        RoomySink sink;
        sink.pins[RoomySink::value] = {&half, Operation::source};
        Graph graph{&knobs, &sink, &half};
        check(graph.program() == open_pin,
              "and so it does for a sum with an operand left unwired");
    }
    {
        State kept;
        RoomySink sink;
        sink.pins[RoomySink::value] = {&kept, State::source};
        Graph graph{&sink, &kept};
        check(graph.program() == open_pin,
              "and for a state that nothing is written into");
    }
    {
        Sum stuck{1};
        stuck.pins[Operation::sink] = {&stuck, Operation::source};
        RoomySink sink;
        sink.pins[RoomySink::value] = {&stuck, Operation::source};
        Graph graph{&sink, &stuck};
        check(graph.program() == loop,
              "a value that depends on itself has no program either");
    }
    {
        // two sinks read the one faulty card: the refusal is given once
        Adder adder;
        adder.pins[Adder::value] = {&knobs, TwoKnobs::a};
        RoomySink first;
        RoomySink second;
        first.pins[RoomySink::value]  = {&adder, Adder::sum};
        second.pins[RoomySink::value] = {&adder, Adder::sum};
        Graph graph{&knobs, &first, &second, &adder};
        check(graph.program() == open_pin, "a refusal is given once");
    }
}

void test_a_value_fits_on_each_side_of_zero() {
    struct UnsignedSink : Parameter {
        enum Pin { value, count };

        UnsignedSink()
            : Parameter({{DataType::real, real_bound(8.0f, step, false)}}) {}
    };

    const char *refused = "does not fit the location it is written into";
    TwoKnobs knobs{8.0f, true, 2.0f, false};
    Negated minus_b{knobs, TwoKnobs::b};
    {
        UnsignedSink sink;
        sink.pins[UnsignedSink::value] = {&knobs, TwoKnobs::a};
        check(says(walk({&sink}), refused),
              "a signed 8 does not fit an unsigned location of 8");
    }
    {
        UnsignedSink sink;
        sink.pins[UnsignedSink::value] = {&minus_b, Operation::source};
        check(says(walk({&sink}), refused),
              "nor does a value of 2 that cannot be positive");
    }
    {
        UnsignedSink sink;
        sink.pins[UnsignedSink::value] = {&knobs, TwoKnobs::a,
                                          Overflow::saturate};
        check(walk({&sink}).notes().empty(),
              "a sink pin that saturates permits it, at the edge that is zero");
    }
    {
        GainSink sink;
        sink.pins[GainSink::gain] = {&minus_b, Operation::source};
        check(walk({&sink}).notes().empty(),
              "a value that cannot be positive fits a signed location");
    }
    {
        GainSink sink;
        sink.pins[GainSink::gain] = {&knobs, TwoKnobs::b};
        check(walk({&sink}).notes().empty(),
              "and an unsigned value fits a signed location of more");
    }
}

int main() {
    show_the_listing();
    show_the_lfo();
    show_the_programs();
    show_the_selection();
    show_the_cards();
    show_the_selected_cards();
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
