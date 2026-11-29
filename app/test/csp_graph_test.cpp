// csp_graph_test.cpp — the CSP graph on the host: a diagram is walked both
// ways, and the walk anchors the bounds
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// The example is an ADSR: a level that saturates and a stage that is an
// integer of three values. Neither states a bound. The level's comes from the
// gain sink it must fit, and the stage's from the mux it selects into.

#include <cmath>
#include <cstdio>
#include <optional>
#include <string>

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

bool same(const std::optional<Range> &range, float least, float greatest) {
    return range && std::abs(range->least - least) < 1e-3f
           && std::abs(range->greatest - greatest) < 1e-3f;
}

// ---- the example: an ADSR -------------------------------------------------

// The level is a place, and so is the stage. The stage is an integer of three
// values, and it advances by a table: the next stage of attack is decay, of
// decay is release, and of release is release.
struct Envelope : Module {
    enum Pin { attack, decay, sustain, release, level_out, count };

    State level{State::Kind::saturate};
    State stage;
    Constant one{1.0f};
    Constant zero{0.0f};
    Constant minus_one{-1.0f};
    Constant decay_index{DataType::integer, 1.0f};
    Constant release_index{DataType::integer, 2.0f};
    Comparison arrived{Comparison::At::least};
    Mux next_stage{3}; // whose select is the stage
    Mux advanced{2};   // whose select is whether the target is reached
    Mux target{3};     // whose select is the stage
    Mux rate{3};       // whose select is the stage
    Product negated{2};
    Sum difference{2};
    Product step{2};
    Sum raised{2};

    Envelope() : Module(count) {
        target.pins[Mux::select]   = {&stage, State::output};
        target.pins[Mux::sink]     = {&one, Constant::output};
        target.pins[Mux::sink + 1] = {this, sustain};
        target.pins[Mux::sink + 2] = {&zero, Constant::output};

        rate.pins[Mux::select]   = {&stage, State::output};
        rate.pins[Mux::sink]     = {this, attack};
        rate.pins[Mux::sink + 1] = {this, decay};
        rate.pins[Mux::sink + 2] = {this, release};

        arrived.pins[Operation::input]     = {&level, State::output};
        arrived.pins[Operation::input + 1] = {&target, Operation::output};

        next_stage.pins[Mux::select]   = {&stage, State::output};
        next_stage.pins[Mux::sink]     = {&decay_index, Constant::output};
        next_stage.pins[Mux::sink + 1] = {&release_index, Constant::output};
        next_stage.pins[Mux::sink + 2] = {&release_index, Constant::output};

        advanced.pins[Mux::select]   = {&arrived, Operation::output};
        advanced.pins[Mux::sink]     = {&stage, State::output};
        advanced.pins[Mux::sink + 1] = {&next_stage, Operation::output};
        stage.pins[State::input]     = {&advanced, Operation::output};

        negated.pins[Operation::input]        = {&level, State::output};
        negated.pins[Operation::input + 1]    = {&minus_one, Constant::output};
        difference.pins[Operation::input]     = {&target, Operation::output};
        difference.pins[Operation::input + 1] = {&negated, Operation::output};
        step.pins[Operation::input]           = {&rate, Operation::output};
        step.pins[Operation::input + 1]   = {&difference, Operation::output};
        raised.pins[Operation::input]     = {&level, State::output};
        raised.pins[Operation::input + 1] = {&step, Operation::output};
        level.pins[State::input]          = {&raised, Operation::output};

        pins[level_out] = {&level, State::output};
    }
};

struct EnvelopeKnobs : Parameters {
    enum Pin { attack, decay, sustain, release, count };

    EnvelopeKnobs() : Parameters(count) {
        // a rate is a step per pass, and a level is a level
        stated[attack]  = {DataType::real, {{0.0f, 1.0f}, 1.0f / 1024.0f}};
        stated[decay]   = {DataType::real, {{0.0f, 1.0f}, 1.0f / 1024.0f}};
        stated[sustain] = {DataType::real, {{0.0f, 1.0f}, 1.0f / 1024.0f}};
        stated[release] = {DataType::real, {{0.0f, 1.0f}, 1.0f / 1024.0f}};
    }
};

struct PartialsForTest : csp::graph::Partials {
    enum Pin { gain, count };

    PartialsForTest() : csp::graph::Partials(count) {
        // a sink is a word, and a gain is 0 to 1 of it
        stated[gain] = {DataType::real, Format{18, 14}, {0.0f, 1.0f}};
    }
};

// The synth's envelope, wired to the gain its partial takes.
struct Voice {
    EnvelopeKnobs knobs;
    Envelope envelope;
    PartialsForTest partials;

    Voice() {
        envelope.pins[Envelope::attack]      = {&knobs, EnvelopeKnobs::attack};
        envelope.pins[Envelope::decay]       = {&knobs, EnvelopeKnobs::decay};
        envelope.pins[Envelope::sustain]     = {&knobs, EnvelopeKnobs::sustain};
        envelope.pins[Envelope::release]     = {&knobs, EnvelopeKnobs::release};
        partials.pins[PartialsForTest::gain] = {&envelope, Envelope::level_out};
    }
};

// ---- the bounds the walk anchors -----------------------------------------

void test_the_level_is_anchored_above() {
    const Voice voice;
    Inference inference;
    inference.of(voice.partials);

    check(inference.refusals().empty(),
          "an ADSR wired to a gain is not refused");
    check(inference.type(voice.envelope.level, State::output) == DataType::real,
          "a level is a real");
    check(same(inference.range(voice.envelope.level, State::output), 0.0f,
               1.0f),
          "the level's bound is the gain sink it must fit");
    check(same(inference.range(voice.envelope.level, State::input), 0.0f, 1.0f),
          "and one place has one bound");
}

void test_the_stage_is_a_set() {
    const Voice voice;
    Inference inference;
    inference.of(voice.partials);

    check(inference.type(voice.envelope.stage, State::output)
                  == DataType::integer,
          "a stage is an integer");
    check(same(inference.range(voice.envelope.stage, State::output), 0.0f,
               2.0f),
          "the stage's set is the three stages its mux holds");
    check(same(inference.range(voice.envelope.next_stage, Operation::output),
               1.0f, 2.0f),
          "the table gives decay and release, and never attack");
}

void test_an_integer_is_not_arithmetic() {
    Voice voice;
    Sum sum{2};
    sum.pins[Operation::input]     = {&voice.envelope.stage, State::output};
    sum.pins[Operation::input + 1] = {&voice.envelope.one, Constant::output};
    voice.partials.pins[PartialsForTest::gain] = {&sum, Operation::output};

    Inference inference;
    inference.of(voice.partials);
    bool refused = false;
    for (const Refusal &refusal : inference.refusals()) {
        if (refusal.kind == Refusal::Kind::joined_types) {
            refused = true;
        }
    }
    check(refused, "a sum of an integer and a real is refused");
}

void test_a_real_does_not_select() {
    Voice voice;
    Mux mux{2};
    mux.pins[Mux::select]   = {&voice.envelope.level, State::output};
    mux.pins[Mux::sink]     = {&voice.envelope.one, Constant::output};
    mux.pins[Mux::sink + 1] = {&voice.envelope.zero, Constant::output};
    voice.partials.pins[PartialsForTest::gain] = {&mux, Operation::output};

    Inference inference;
    inference.of(voice.partials);
    bool refused = false;
    for (const Refusal &refusal : inference.refusals()) {
        if (refusal.kind == Refusal::Kind::joined_types) {
            refused = true;
        }
    }
    check(refused,
          "a level does not select: a real where an integer belongs is refused");
}

// ---- the walk -------------------------------------------------------------

int count_of(const Walk &walk, Step::Kind kind, int pin, const Node *node) {
    for (const Step &step : walk.steps()) {
        if (step.kind == kind && step.pin == pin && step.node == node) {
            return step.count;
        }
    }
    return 0;
}

bool any_of(const Walk &walk, Step::Kind kind, const Node *node) {
    for (const Step &step : walk.steps()) {
        if (step.kind == kind && step.node == node) {
            return true;
        }
    }
    return false;
}

void test_the_walk() {
    const Voice voice;
    Walk walk;
    walk.from(voice.partials, PartialsForTest::gain);

    check(walk.refusals().empty(), "the walk is not refused");
    check(any_of(walk, Step::Kind::state_read, &voice.envelope.level),
          "the walk reads the level");
    check(any_of(walk, Step::Kind::state_read, &voice.envelope.stage),
          "the walk reads the stage");
    check(count_of(walk, Step::Kind::parameter, EnvelopeKnobs::attack,
                   &voice.knobs)
                  == 1,
          "the attack rate is read");
    const Step &last = walk.steps().back();
    check(last.kind == Step::Kind::partial && last.count == 1,
          "and the last thing the walk does is write the gain");

    const std::size_t before = walk.steps().size();
    walk.from(voice.partials, PartialsForTest::gain);
    check(walk.steps().size() == before,
          "a value already computed is not again");
}

void test_the_walks_refusals() {
    {
        PartialsForTest partials;
        Walk walk;
        walk.from(partials, PartialsForTest::gain);
        check(walk.refusals().size() == 1
                      && walk.refusals().front().kind
                                 == Refusal::Kind::open_pin,
              "a pin that holds no source is refused");
    }
    {
        Sum stuck{1};
        stuck.pins[Operation::input] = {&stuck, Operation::output};
        PartialsForTest partials;
        partials.pins[PartialsForTest::gain] = {&stuck, Operation::output};
        Walk walk;
        walk.from(partials, PartialsForTest::gain);
        check(walk.refusals().size() == 1
                      && walk.refusals().front().kind
                                 == Refusal::Kind::self_dependent,
              "a value that depends on itself with no state is refused");
    }
}

} // namespace

int main() {
    test_the_level_is_anchored_above();
    test_the_stage_is_a_set();
    test_an_integer_is_not_arithmetic();
    test_a_real_does_not_select();
    test_the_walk();
    test_the_walks_refusals();
    if (g_failures == 0) {
        std::printf("csp_graph: ALL PASS\n");
        return 0;
    }
    std::printf("csp_graph: FAIL (%d failures)\n", g_failures);
    return 1;
}
