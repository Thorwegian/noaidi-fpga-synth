// csp_graph.hpp — the CSP graph in its raw form: nodes, pins and sources
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// A control program is described as a block diagram: nodes with pins, and
// what each pin holds. Nothing here says how the CSP computes it.
//
// A pin holds a source, and a source is a node and one of its pins. That is
// the whole of a connection: this pin holds that node's pin. A node knows
// nothing of where it sits.
//
// A type of node is a struct derived from Node with an enumeration of its
// pins, sinks and sources together. A component is a type that is given: an
// Operation, whose pin 0 is its result and whose other pins are its operands.
// A module is a type defined from other nodes: its instances are its members
// and its connections are assignments in its constructor. A module is only
// wiring, so each of its pins holds a source too: a sink pin the one that is
// connected to it from outside, a source pin the one inside that gives it.
//
//   struct Lfo : Module {
//       enum Pin { rate, depth, wave, count };
//
//       State phase;
//       Triangle triangle;
//       Product scaled{2};
//
//       Lfo() : Module(count) {
//           phase.pins[State::input] = {sum, Sum::output};   // the loop
//           triangle.pins[Triangle::phase] = {&phase, State::output};
//           scaled.pins[Product::operand] = {this, depth};
//           scaled.pins[Product::operand + 1] = {&triangle, Triangle::wave};
//           pins[wave] = {&scaled, Product::output};
//       }
//   };
//
// A node with a size above one is an array: the channels, the voices. It is
// one object, and it is wired as a whole, a statement for each pin. A pin of
// an array that holds a source of a single node holds still: every element
// reads the same. One that holds a source of an array of the same size is a
// fat wire, element for element. One that holds a source with a select holds,
// for each element, the element of the other array that its select picks.
//
// The two ends are Parameters, a place the engine writes, and Partials, a
// place the pipeline reads. A state is the third place, and Walk (below) goes
// back from a sink to everything it depends on.

#pragma once

#include <deque>
#include <map>
#include <optional>
#include <set>
#include <utility>
#include <vector>

namespace csp::graph {

struct Node;

// A pin of a node: where a value lives in the graph.
using Place = std::pair<const Node *, int>;

// A value's data type. There are two.
//
// **integer**: a count or an index. It comes from a comparison or from the
// engine through a parameter, and a mux reads it. Nothing reads an integer as
// a value.
//
// **real**: a number with a fractional part, as the instrument means it:
// hertz, octaves, cents, a level, a phase. Every value that is not a count or
// an index is one, and the compiler chooses its format from the bound at the
// place that holds it.
enum class DataType {
    integer,
    real,
};

// The least and the greatest value a signal may take.
struct Range {
    float least    = 0.0f;
    float greatest = 0.0f;

    bool operator==(const Range &) const = default;
};

// A node and one of its pins. Into an array, a select may pick the element.
struct Source {
    const Node *node = nullptr;
    int pin          = 0;
    // the source that picks the element, a select
    const Node *select_node = nullptr;
    int select_pin          = 0;
};

// The base type: what the graph holds and a walk follows.
struct Node {
    std::vector<Source> pins; // the source each pin holds
    int size = 1;             // how many there are of it: above one, an array

    explicit Node(int pin_count) : pins(static_cast<std::size_t>(pin_count)) {}
    // A node is pointed at, so it stays where it is.
    Node(const Node &)            = delete;
    Node &operator=(const Node &) = delete;
    virtual ~Node()               = default;
};

// A type defined from other nodes.
struct Module : Node {
    using Node::Node;
};

// What a place at the engine's end must be able to take: a floor on the
// design, not a ceiling. The format the compiler chooses has to hold every
// value in it, down to `precision`; one that cannot is refused, naming the
// requirement.
//
// `precision` is the smallest difference a player can set, in the range's own
// units, and it is the wish and not the implementation: 1.5 cents of pitch is
// a requirement, and 1024 steps an octave (1.17 cents) is one way to meet it.
// An integer's precision is one, so an integer states a range only.
struct Requirement {
    float least     = 0.0f;
    float greatest  = 0.0f;
    float precision = 0.0f; // zero: any
};

// What a place at a partial's end is: a sink word's binary format, which the
// platform describes (#679). Its range follows from the format, and a value
// that does not fit it saturates there.
struct Format {
    int bits     = 18; // the word's width, sign included
    int fraction = 14; // the bits below the binary point
};

// A place the engine writes and the pass reads: a parameter. Every pin is a
// source, and holds nothing.
struct Parameters : Node {
    struct Stated {
        DataType type;
        Requirement required;
    };
    std::vector<Stated> stated;

    explicit Parameters(int pin_count)
        : Node(pin_count), stated(static_cast<std::size_t>(pin_count)) {}
};

// A place the pass writes and the partial pipeline reads: a partial's
// parameter. Every pin is a sink.
struct Partials : Node {
    struct Stated {
        DataType type;
        Format format;
    };
    std::vector<Stated> stated;

    explicit Partials(int pin_count)
        : Node(pin_count), stated(static_cast<std::size_t>(pin_count)) {}
};

// ---- components -----------------------------------------------------------

// One result of any number of operands.
struct Operation : Node {
    enum Pin { output, operand }; // the operands are operand, operand + 1, …

    explicit Operation(int operand_count) : Node(operand + operand_count) {}
};

struct Unary : Operation {
    enum Pin { output, input, count };

    Unary() : Operation(1) {}
};

struct Binary : Operation {
    enum Pin { output, left, right, count };

    Binary() : Operation(2) {}
};

// A value written in its unit.
struct Constant : Operation {
    float value;

    explicit Constant(float value) : Operation(0), value(value) {}
};

struct Sum : Operation {
    using Operation::Operation;
};

struct Product : Operation {
    using Operation::Operation;
};

// |x|
struct AbsoluteValue : Unary {};

// A cast: an integer position in a cycle as a control value, one cycle being
// −1 … +1.


// A place the pass writes and the next pass reads: a state. Its source is
// last pass's value, which exists when the pass starts.
//
// A state may state a span, and then it wraps in it: a phase says one cycle.
// The spec leaves open what a wrapping state's span is (#664); a stated span
// is the provisional answer, and a state with no span has its bound derived.
struct State : Unary {
    float span = 0.0f; // zero: no span, the bound is derived
};

// ---- the walk --------------------------------------------------------------

// One thing a pass must have, in an order that computes each after what it
// depends on.
struct Step {
    enum class Kind {
        parameter,   // a pin of the firmware's
        constant,    //
        operation,   // a component
        select,      // an element of an array, picked
        delay_read,  // a z⁻¹'s source: last pass's value
        delay_write, // a z⁻¹'s sink: this pass's
    };
    Kind kind;
    const Node *node; // for a select, the array picked from
    int pin;
    int count; // how many of it there are in a pass
};

// What the graph refuses.
struct Refusal {
    enum class Kind {
        open_pin,       // a pin that holds no source
        width,          // a fat wire onto an array of another size
        self_dependent, // a value that depends on itself with no z⁻¹ between
        not_a_source,   // a source that names a node of sinks
        joined_types,   // two data types joined at one pin
        bound_never_settles, // a bound that keeps growing, a loop with no end
    };
    Kind kind;
    const Node *node;
    int pin;
};

// Back from a sink to every source it depends on. It passes through a
// module's pins, so it finds components and the firmware's pins and nothing
// else. What it is in the middle of and what it has finished is its own
// table: the graph holds no mark.
//
// A z⁻¹ is cut in two, as a register cuts a loop: its source exists when the
// pass starts, and the walk stops there; its sink is written before the pass
// ends, and the walk goes on from there afterwards. A feedback loop through a
// z⁻¹ is therefore no loop to the walk, and one without is refused.
class Walk {
public:
    void from(const Partials &partials, int pin);

    const std::vector<Step> &steps() const {
        return steps_;
    }
    const std::vector<Refusal> &refusals() const {
        return refusals_;
    }

private:
    enum class Mark { in_progress, done };
    struct Pending {
        const State *state;
        std::vector<const Node *> inside;
    };

    void follow(const Node &holder, int pin);
    void visit(const Source &source);
    int count() const;

    std::vector<const Node *> inside_; // the modules the walk is inside
    std::map<const Node *, Mark> table_;
    std::set<Place> parameters_;
    std::set<Place> selects_;
    std::deque<Pending> delays_; // each z⁻¹ met, its sink still to follow
    std::vector<Step> steps_;
    std::vector<Refusal> refusals_;
};

// What the graph means: the data type at every pin of the program, and the
// bound of the value there.
//
// A data type is not written on a connection. It follows from the two ends,
// where the engine states it, and from the computations' own rules, so that
// one fact is stated once. A pin that holds a source carries that source's
// value, so the two are one type and one bound: that is the whole of what a
// connection means, and it is why a module's pins need nothing said about
// them.
//
// A bound is a function of what feeds it, so a loop reaches its bound once
// around per round of the inference. A state starts at zero, as the chip's
// state does when a program is loaded. A loop that settles has that bound;
// one that keeps growing is refused.
class Inference {
public:
    // Every pin of the sinks that holds a source, and everything it depends
    // on. A pin left open is not part of the program and is not refused here.
    void of(const Partials &partials);

    const std::vector<Refusal> &refusals() const {
        return refusals_;
    }
    // Nothing where no path says: a pin outside the program.
    std::optional<DataType> type(const Node &node, int pin) const;
    std::optional<Range> range(const Node &node, int pin) const;

private:
    std::map<Place, DataType> types_;
    std::map<Place, Range> ranges_;
    std::vector<Refusal> refusals_;
};

} // namespace csp::graph
