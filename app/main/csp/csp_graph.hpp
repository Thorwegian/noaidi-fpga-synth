// csp_graph.hpp — the CSP graph: places, computations and data types
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// A diagram is places, which hold a value, and computations, which hold
// nothing. A place carries a data type and a bound, and the bound is enforced
// when the value is stored, nowhere else. The diagram says nothing about
// formats: it is walked in both directions, and the walk anchors the bounds.

#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace csp::graph {

enum class DataType { integer, real };

struct Node;

// A source is a node and one of its pins. It is what a sink holds.
struct Source {
    const Node *node = nullptr;
    int pin          = 0;
};

struct Range {
    float least    = 0.0f;
    float greatest = 0.0f;
};

// What a real parameter must be able to take: its range, and the smallest
// step a player can set.
struct Requirement {
    Range range;
    float precision = 0.0f; // zero: not stated
};

// What a partial's sink holds: the word's format, and the values permitted.
struct Format {
    int bits     = 18;
    int fraction = 14;
};

struct Node {
    explicit Node(int pins) : pins(static_cast<std::size_t>(pins)) {}
    virtual ~Node() = default;

    // What every pin holds, by pin number. Absent: nothing is on the pin.
    std::vector<std::optional<Source>> pins;

    // How many of this node the diagram has. Above one it is an array.
    int size = 1;
};

// ---- the three places -----------------------------------------------------

// A place the engine writes and the pass reads.
struct Parameters : Node {
    struct Stated {
        DataType type = DataType::real;
        Requirement requirement;
    };

    explicit Parameters(int count) : Node(count), stated(count) {}

    std::vector<Stated> stated;
};

// A place the pass writes and the partial pipeline reads. Its bound is the
// platform's: the word's format and the values permitted there.
struct Partials : Node {
    struct Sink {
        DataType type = DataType::real;
        Format format;
        Range permitted;
    };

    explicit Partials(int count) : Node(count), stated(count) {}

    std::vector<Sink> stated;
};

// A place the pass writes and the next pass reads: z^-1. It may also be
// written by the engine at an event.
struct State : Node {
    enum Pin { input, output, count };

    // A state that wraps is one turn: a phase. A state that saturates stops
    // at its bound: an envelope's level.
    enum class Kind { saturate, wrap };

    explicit State(Kind kind = Kind::saturate) : Node(count), kind(kind) {}

    Kind kind;
};

// A module is wiring: each of its pins holds a source, and to the outside it
// is a node like any other. Its pins are not places: a pin's bound is the
// bound of what it holds.
struct Module : Node {
    explicit Module(int pins) : Node(pins) {}
};

// ---- the seven computations -----------------------------------------------

struct Operation : Node {
    enum Pin { output, input, count };

    explicit Operation(int operands) : Node(1 + operands) {}
};

// All of one type, and reals: an integer is not arithmetic.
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

// Two operands of one type, and an integer of two values for a result.
struct Comparison : Operation {
    enum class At { least, equal };

    explicit Comparison(At at = At::least) : Operation(2), at(at) {}

    At at;
};

// One of its sinks, chosen by an integer.
struct Mux : Operation {
    enum Pin { select = 1, sink = 2 };

    explicit Mux(int sinks) : Operation(1 + sinks) {}
};

// A value that holds nothing: an operand of none.
struct Constant : Node {
    enum Pin { output, count };

    explicit Constant(float value) : Node(count), value(value) {
        type = DataType::real;
    }

    Constant(DataType type, float value)
        : Node(count), type(type), value(value) {}

    DataType type;
    float value;
};

// ---- walking it -----------------------------------------------------------

struct Step {
    enum class Kind { parameter, partial, state_read, state_write, operation };

    Kind kind;
    const Node *node;
    int pin;
    int count; // how many of them, for an array
};

struct Refusal {
    enum class Kind {
        open_pin,       // a pin holds no source
        self_dependent, // a value that depends on itself with no place between
        width,          // a fat wire onto an array of another size
        joined_types,   // two pins joined that carry different data types
        not_a_source,   // a source given where a value is expected
    };

    Kind kind;
    const Node *node;
    int pin;
    std::string what;
};

class Walk {
public:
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

    void visit(const Node &node, int pin, int width);
    void visit_pin(const Node &node, int pin, int width);
    void refuse(Refusal::Kind kind, const Node &node, int pin,
                const std::string &what);

    std::vector<Step> steps_;
    std::vector<Refusal> refusals_;
    std::vector<Key> done_;
    std::vector<Key> on_the_way_;
};

// ---- what the walk anchors ------------------------------------------------

// Reads the two ends, propagates the data types, and propagates the bounds in
// both directions: what a value can be, forward from the parameters and the
// states, and what it must fit, backward from the partials' sinks.
class Inference {
public:
    void of(const Partials &partials);

    const std::vector<Refusal> &refusals() const {
        return refusals_;
    }

    std::optional<DataType> type(const Node &node, int pin) const;
    std::optional<Range> range(const Node &node, int pin) const;

private:
    struct Key {
        const Node *node;
        int pin;

        bool operator==(const Key &other) const {
            return node == other.node && pin == other.pin;
        }
    };

    void collect(const Node &node);
    void join_types(const Node &a, int pin_a, const Node &b, int pin_b);
    void force_type(const Node &node, int pin, DataType type);
    void state_bounds();
    bool one_round();
    void set(const Node &node, int pin, const Range &range);
    void cut(const Node &node, int pin, const Range &range);

    std::optional<std::size_t> index_of(const Node &node, int pin) const;

    std::vector<const Node *> nodes_;
    std::vector<Key> keys_;
    std::vector<int> parent_;
    std::vector<std::optional<DataType>> types_;
    std::vector<std::optional<Range>> ranges_;
    std::vector<Refusal> refusals_;
};

// A range written for a message or a listing.
std::string to_text(const Range &range);

} // namespace csp::graph
