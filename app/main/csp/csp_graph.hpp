// csp_graph.hpp — the CSP graph: parameters, states, computations, and the
// bound the walk gives each value
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// A location is a parameter, at the graph's boundary, or a state, which the graph
// keeps between passes. Everything between locations is a computation and holds
// nothing. A value's bound is how far it goes from zero, how finely it moves,
// and whether it can be negative; the walk gives it one, and the compiler turns
// that into bits.
//
// The graph is a program written as a graph rather than as steps. Every value
// has one definition, the leaves are the firmware's parameters, the roots are
// the partials' parameters, and what stands between them is exact. A compiler
// sees an expression DAG in single assignment form, whose backward walk is the
// listing it generates machine code from; the instrument sees its control law,
// each partial's parameter as a function of the last pass and of what the
// firmware holds.

#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace csp::graph {

enum class DataType { natural, real };

struct Node;

// What a sink pin does with a value too wide for it: refuse the diagram, or let
// the magnitude shrink here, at the edge or around it.
enum class Overflow { refuse, saturate, wrap };

// What a sink pin holds: the pointer to the source pin it reads. A value lives
// at a source pin, and a sink holds nothing but this, so a wire has one value
// and one bound, at its source.
struct PinRef {
    const Node *node  = nullptr;
    int pin           = 0;
    Overflow overflow = Overflow::refuse;
};

// Which side of zero a value can be on. It is not a bit: that a value cannot be
// positive and that it may be either are different claims.
enum class Sign { non_negative, non_positive, either };

// A real's bound: how far its range extends from zero, the finest increment it
// moves by, and which side of zero it can be on. A natural's bound is its max,
// the highest value in its set, since a step is a unit and a natural has none.
struct Bound {
    float magnitude = 0.0f;
    float step      = 0.0f;
    Sign sign       = Sign::either;
    // a natural's bound: the highest value in its set
    int max = 0;

    bool can_be_negative() const {
        return sign != Sign::non_negative;
    }

    bool can_be_positive() const {
        return sign != Sign::non_positive;
    }
};

// The bits a bound takes: a sign where it can be negative, the magnitude's and
// the fraction's for a real; the count's for a natural.
int bits(const Bound &bound, DataType type);

// A sign and a bound written for a listing.
std::string to_text(Sign sign);
std::string to_text(const Bound &bound, DataType type);

// A step written as the power of two it usually is: 2^-14, not 0.0000610352.
std::string step_text(float step);

struct Node {
    explicit Node(int pins) : pins(static_cast<std::size_t>(pins)) {}
    virtual ~Node() = default;

    std::vector<std::optional<PinRef>> pins;
};

// A card is a type of node that holds other nodes as its members, an envelope
// or a voice, and it is wiring: it is no location and no computation, so any
// node that is neither is one.
bool is_card(const Node &node);

// What a wire ends at, through any cards on the way: a card's pin is the pin it
// is wired to. A card's pin wired to nothing is where it stops.
PinRef through_cards(PinRef held);

// ---- locations ------------------------------------------------------------

// A value at the graph's boundary. The firmware provides it at a source, or the
// graph provides it to the partials at a sink.
struct Parameter : Node {
    struct Stated {
        DataType type = DataType::real;
        Bound bound;
    };

    // a parameter states its bounds: one cannot be built without them
    explicit Parameter(std::vector<Stated> bounds)
        : Node(static_cast<int>(bounds.size())), stated(std::move(bounds)) {}

    std::vector<Stated> stated;

    // how many of it there are, a stack where there is more than one: the
    // boundary is where a stack enters and leaves, so only a parameter says
    int size = 1;
};

// A value the graph keeps between passes: z^-1. The pass writes it and the next
// pass reads it, and nothing else does.
struct State : Node {
    enum Pin { sink, source, count };

    State() : Node(count) {}
};

// ---- computations ---------------------------------------------------------

struct Operation : Node {
    enum Pin { source, sink, count };

    explicit Operation(int operands) : Node(1 + operands) {}
};

struct Sum : Operation {
    using Operation::Operation;
};

struct Product : Operation {
    using Operation::Operation;
};

struct Minimum : Operation {
    using Operation::Operation;
};

struct Maximum : Operation {
    using Operation::Operation;
};

struct AbsoluteValue : Operation {
    AbsoluteValue() : Operation(1) {}
};

// Two sinks of one data type, one source: which of them is higher.
struct Comparator : Operation {
    Comparator() : Operation(2) {}
};

// One value out of a table: the nodes of a stack one way and the pins of a wide
// pin the other. A natural says which node and another says which pin, and an
// index with nothing to select is left out.
struct Multiplexer : Operation {
    enum Pin { node_index = 1, pin_index = 2, value = 3 };

    explicit Multiplexer(int values) : Operation(2 + values) {}

    // how many pins its values arrive on
    int value_count() const {
        return static_cast<int>(pins.size()) - value;
    }

    bool selects_node() const {
        return has(node_index);
    }

    bool selects_pin() const {
        return has(pin_index);
    }

private:
    bool has(Pin index) const {
        const std::optional<PinRef> &held = pins[index];
        return held && held->node != nullptr;
    }
};

// A value that holds nothing: a computation with no operands, which gives the
// number it says. It stores nothing and takes no data memory, so its bound is
// derived from its value: a magnitude and a step of the same size, which is the
// scale a constant is. A natural constant is the exception, since its value is
// one member of a set, and it states that set.
struct Constant : Node {
    enum Pin { source, count };

    explicit Constant(float value) : Node(count), value(value) {}

    Constant(DataType type, float value)
        : Node(count), type(type), value(value) {}

    Constant(DataType type, float value, Bound stated)
        : Node(count), type(type), value(value), stated(stated) {}

    // a real's is its value; a natural's is the set it states
    std::optional<Bound> bound() const;

    DataType type = DataType::real;
    float value   = 0.0f;
    std::optional<Bound> stated;
};

// ---- walking it -----------------------------------------------------------

// One thing the program does, in the order it does it.
struct Step {
    enum class Kind { parameter, state_read, state_write, operation };

    Kind kind;
    const Node *node;
    int pin;
};

struct Refusal {
    enum class Kind { open_pin, self_dependent };

    Kind kind;
    const Node *node;
    int pin;
    std::string what;
};

class CspGraph;

// Backward, from what the program must write: the order of the program, and
// what cannot be walked. A state is cut in two, so a loop is legal.
class Walk {
public:
    // from every sink the graph has, or from one sink pin
    void of(const CspGraph &graph);
    void from(const Node &node, int pin);

    const std::vector<Step> &steps() const {
        return steps_;
    }
    const std::vector<Refusal> &refusals() const {
        return refusals_;
    }

private:
    struct Key {
        const Node *node;
        int pin;

        bool operator==(const Key &other) const {
            return node == other.node && pin == other.pin;
        }
    };

    void visit(const Node &node, int pin);
    void visit_pin(const Node &node, int pin);
    void refuse(Refusal::Kind kind, const Node &node, int pin,
                const std::string &what);

    std::vector<Step> steps_;
    std::vector<Refusal> refusals_;
    std::vector<Key> done_;
    std::vector<Key> on_the_way_;
};

// ---- the diagram ----------------------------------------------------------

// A name the diagram gives one of its values, for the program to call it by.
struct Label {
    const Node *node;
    int pin;
    std::string name;
};

// A diagram: the nodes it holds, the labels it gives, and where the walk
// starts. A diagram is a subclass of this, registering the nodes it holds; the
// walk starts from the graph's sinks, the parameters it writes.
class CspGraph {
public:
    CspGraph() = default;
    // a diagram holds pointers to its own nodes, so it is not copied
    CspGraph(const CspGraph &)            = delete;
    CspGraph &operator=(const CspGraph &) = delete;

    void add(Node &node) {
        nodes_.push_back(&node);
    }

    const std::vector<Node *> &nodes() const {
        return nodes_;
    }

    // a sink: a parameter with a pin the graph writes
    std::vector<const Node *> sinks() const;

    // a label is optional, for what a person will want to find by name
    void label(const Node &node, int pin, std::string name) {
        labels_.push_back(Label{&node, pin, std::move(name)});
    }

    const std::vector<Label> &labels() const {
        return labels_;
    }

    // The diagram written as a program, in the manner of Pascal and Ada: what
    // the backward walk ends in. Every labelled value is declared with its
    // bound as its type, and there is one assignment for each sink and each
    // state. Where the backward walk refuses the diagram there is no program,
    // and its refusals are given in the program's place.
    std::string program() const;

private:
    std::vector<Node *> nodes_;
    std::vector<Label> labels_;
};

// ---- the bound each value gets --------------------------------------------

// Reads the parameters' bounds, carries them through the computations, and
// closes every loop on the bound of the state's source with the state itself
// taken as unknown: what is left out of a state's own step is the state, and
// nothing else.
class Inference {
public:
    void of(const CspGraph &graph);

    const std::vector<std::string> &notes() const {
        return notes_;
    }

    std::optional<Bound> bound(const Node &node, int pin) const;
    std::optional<DataType> type(const Node &node, int pin) const;
    // what a value always is, where the signs of what it reads settle it: the
    // pin whose value it is, or the number it is
    std::optional<PinRef> same_as(const Node &node, int pin) const;
    std::optional<float> value(const Node &node, int pin) const;
    // how many of a value there are: a parameter states it, and everything
    // else has it from the wiring
    int count(const Node &node, int pin) const;

private:
    struct Key {
        const Node *node;
        int pin;

        bool operator==(const Key &other) const {
            return node == other.node && pin == other.pin;
        }
    };

    // a value the walk is working out, and the state it is closing meanwhile
    struct OnTheWay {
        std::size_t at;
        const State *cut;

        bool operator==(const OnTheWay &other) const {
            return at == other.at && cut == other.cut;
        }
    };

    void collect(const Node &node);
    void derive_state_bounds();
    void settle(const State &state);
    void carry(const Node &node, int pin);
    void coarsen_steps();
    void check_magnitudes();
    void infer_counts();
    void fold_comparisons();
    void check_selections();
    void check_index(const Multiplexer &multiplexer, int pin, int among);
    float reading_step(const Node &node, int pin,
                       const std::vector<float> &carried) const;
    std::optional<Bound> of_pin(const Node &node, int pin, const State *cut,
                                std::vector<std::optional<Bound>> &cache);
    bool is_cut_term(const PinRef &pin, const State *cut) const;
    void join_types(const Node &a, int pin_a, const Node &b, int pin_b);
    void force_type(const Node &node, int pin, DataType type);
    std::optional<std::size_t> index_of(const Node &node, int pin) const;
    std::size_t root_of(std::size_t at);
    void note(const std::string &what);

    std::vector<const Node *> nodes_;
    std::vector<Key> keys_;
    std::vector<int> parent_;
    std::vector<std::optional<Bound>> bounds_; // what the walk gives
    std::vector<std::optional<Bound>> state_bounds_;
    std::vector<bool> settled_;
    std::vector<const State *> settling_;
    std::vector<OnTheWay> on_the_way_;
    std::vector<std::optional<DataType>> types_;
    std::vector<int> counts_;
    std::vector<std::optional<PinRef>> same_;  // the operand a value always is
    std::vector<std::optional<float>> values_; // the number a value always is
    std::vector<std::string> notes_;
};

} // namespace csp::graph
