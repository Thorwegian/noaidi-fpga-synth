// csp_graph.hpp — the CSP graph: operations, their pins, and the bound the
// walk gives each value
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// A diagram is made of operations. An operation has pins on two sides and an
// inside, which is a rule for a computation and a diagram for anything else;
// the diagram as a whole is the outermost operation. A location is a parameter,
// which is a pin that states its bound, or a state, which a delay holds.
// Everything between locations is a computation and holds nothing. A value's
// bound is how far it goes from zero, how finely it moves, and whether it can
// be negative; the walk gives it one, and the compiler turns that into bits.
//
// The diagram is a program written as a graph rather than as steps. Every value
// has one definition, the leaves are the firmware's parameters, the roots are
// the partials' parameters, and what stands between them is exact. A compiler
// sees an expression DAG in single assignment form, whose backward walk is the
// listing it generates machine code from; the instrument sees its control law,
// each partial's parameter as a function of the last pass and of what the
// firmware holds.

#pragma once

#include <cstddef>
#include <deque>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace csp::graph {

enum class DataType { natural, real };

// What a location does with a value too wide for it: refuse the diagram, or let
// the magnitude shrink where the value arrives, at the edge or around it.
enum class Overflow { refuse, saturate, wrap };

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

class Operation;
struct Value;

// ---- pins -----------------------------------------------------------------

// The side of its operation a pin sits on, as seen from inside: a source is
// where a value comes in and a sink is where one goes out. Seen from outside it
// is the other way round, so the sink of the operation outside a wall is the
// source of the one inside.
enum class Side { source, sink };

// What a parameter states: its data type, its bound, and how many of it there
// are, a stack where there is more than one.
struct Stated {
    DataType type = DataType::real;
    Bound bound;
    int count = 1;
};

// Where a value passes through its operation's wall. A pin is fed by one pin
// and may feed many, so what feeds it is its own to keep: a wire is that and
// nothing more, and the value and its bound live at the pin that feeds. A pin
// that states its bound is a parameter. The pin a location is fed at says what
// the location does with a value too wide for it, where it is declared. A pin
// does not outlive its operation.
struct Pin {
    Pin(Operation &owner, Side side, Overflow overflow = Overflow::refuse);
    Pin(Operation &owner, Side side, Stated stated,
        Overflow overflow = Overflow::refuse);
    Pin(const Pin &) = delete;
    ~Pin();

    // a wire, what receives first: this pin is fed by that one
    Pin &operator=(const Pin &from);
    // and by what an expression gives, whose unnamed operation it keeps
    Pin &operator=(const Value &given);

    Operation &owner;
    const Side side;
    const Overflow overflow;
    const Pin *source = nullptr;
    std::optional<Stated> stated;

private:
    std::shared_ptr<const Operation> kept_;
};

// A pin on its operation's source side: what the operation is given.
struct Source : Pin {
    explicit Source(Operation &owner, Overflow overflow = Overflow::refuse)
        : Pin(owner, Side::source, overflow) {}
    Source(Operation &owner, Stated stated)
        : Pin(owner, Side::source, stated) {}

    using Pin::operator=;
};

// A pin on its operation's sink side: what the operation delivers.
struct Sink : Pin {
    explicit Sink(Operation &owner) : Pin(owner, Side::sink) {}
    Sink(Operation &owner, Stated stated, Overflow overflow = Overflow::refuse)
        : Pin(owner, Side::sink, stated, overflow) {}

    using Pin::operator=;
};

// A pin that states nothing, in the wall of an operation that holds a diagram:
// it passes a value through the wall, and is the pin that feeds it.
bool passes_through(const Pin &pin);

// The pin a value lives at, through any walls on the way. A pin that passes
// through and is fed by nothing is where it stops.
const Pin &through_walls(const Pin &pin);

// ---- operations -----------------------------------------------------------

// A name an operation gives one of the values of its diagram, for the program
// to call it by.
struct Label {
    const Pin *pin;
    std::string name;
};

// The one kind of thing a diagram is made of: a wall, pins in the wall on two
// sides, and an inside. The inside is a rule, for a computation, a delay and a
// constant, or it is a diagram: the operations a subclass holds as members and
// wires in its constructor. An operation records nothing about where it sits,
// and what it holds is found by following its wires.
class Operation {
public:
    Operation()          = default;
    virtual ~Operation() = default;
    // a diagram holds pointers into itself, so it is not copied
    Operation(const Operation &)            = delete;
    Operation &operator=(const Operation &) = delete;

    // its pins, side by side as seen from inside: what it is given, and what
    // it delivers
    const std::vector<Pin *> &sources() const {
        return sources_;
    }

    const std::vector<Pin *> &sinks() const {
        return sinks_;
    }

    // a label is optional, for what a person will want to find by name
    void label(const Pin &pin, std::string name) {
        labels_.push_back(Label{&pin, std::move(name)});
    }

    const std::vector<Label> &labels() const {
        return labels_;
    }

    // Its diagram written as a program, in the manner of Pascal and Ada: what
    // the backward walk ends in. Every labelled value is declared with its
    // bound as its type, and there is one assignment for each sink and each
    // state. Where the backward walk refuses the diagram there is no program,
    // and its refusals are given in the program's place.
    std::string program() const;

private:
    friend struct Pin;

    std::vector<Pin *> sources_;
    std::vector<Pin *> sinks_;
    std::vector<Label> labels_;
};

// ---- computations ---------------------------------------------------------

// An operation whose inside is a rule and which stores nothing: it takes its
// operands and gives one result.
struct Computation : Operation {
    explicit Computation(int operand_count) {
        for (int at = 0; at < operand_count; ++at) {
            operands.emplace_back(*this);
        }
    }

    std::deque<Source> operands;
    Sink result{*this};
};

struct Sum : Computation {
    using Computation::Computation;
};

struct Product : Computation {
    using Computation::Computation;
};

struct Minimum : Computation {
    using Computation::Computation;
};

struct Maximum : Computation {
    using Computation::Computation;
};

struct AbsoluteValue : Computation {
    AbsoluteValue() : Computation(1) {}
};

// Two operands of one data type: which of them is higher.
struct Comparator : Computation {
    Comparator() : Computation(2) {}
};

// One value out of a table: the operations of a stack one way and the pins of
// a wide pin the other. A natural says which operation and another says which
// pin, and an index with nothing to select is left out.
struct Multiplexer : Computation {
    explicit Multiplexer(int values) : Computation(2 + values) {}

    Source &operation_index = operands[0];
    Source &pin_index       = operands[1];

    // one of the pins its values arrive on
    Source &value(int at) {
        return operands[static_cast<std::size_t>(2 + at)];
    }

    const Source &value(int at) const {
        return operands[static_cast<std::size_t>(2 + at)];
    }

    int value_count() const {
        return static_cast<int>(operands.size()) - 2;
    }

    bool selects_operation() const {
        return operation_index.source != nullptr;
    }

    bool selects_pin() const {
        return pin_index.source != nullptr;
    }
};

// ---- what is not a computation --------------------------------------------

// The one operation with a memory: z^-1. What it is given this pass it gives
// the next, and what it holds between them is a state. The pass writes it and
// the next pass reads it, and nothing else does. It is read and written by its
// name: read, it is what it gives, and what is assigned to it is what it is
// given.
struct Delay : Operation {
    explicit Delay(Overflow overflow = Overflow::refuse)
        : operand(*this, overflow) {}

    Delay &operator=(const Value &given);
    Delay &operator=(const Delay &from);
    // what it gives with a change added, given back to it
    Delay &operator+=(const Value &change);

    Source operand;
    Sink result{*this};
};

// An operation with no operands, which gives the number it says. It stores
// nothing and takes no data memory, so its bound is derived from its value: a
// magnitude and a step of the same size, which is the scale a constant is. A
// natural constant is the exception, since its value is one member of a set,
// and it states that set.
struct Constant : Operation {
    explicit Constant(float value) : value(value) {}

    Constant(DataType type, float value) : type(type), value(value) {}

    Constant(DataType type, float value, Bound stated)
        : type(type), value(value), stated(stated) {}

    // a real's is its value; a natural's is the set it states
    std::optional<Bound> bound() const;

    Sink result{*this};
    DataType type = DataType::real;
    float value   = 0.0f;
    std::optional<Bound> stated;
};

// ---- expressions ----------------------------------------------------------

// A value in an expression: the pin it lives at, and the operation the
// expression built to give it, where it built one. A value with a name of its
// own is read wherever the name is written, and is computed once.
struct Value {
    Value(const Pin &pin) : pin(&pin) {}
    // what a delay gives: last pass's value
    Value(const Delay &delay) : pin(&delay.result) {}
    // a number stands for a constant
    Value(float number);
    Value(const Pin &pin, std::shared_ptr<const Operation> made)
        : pin(&pin), made(std::move(made)) {}

    operator const Pin &() const {
        return *pin;
    }

    const Pin *pin;
    std::shared_ptr<const Operation> made;
};

// Shorthand for the wiring written out: each builds the one computation and
// feeds its operands in the order they are written. A negation is a product by
// -1, and a difference is a sum with one.
Value operator+(const Value &augend, const Value &addend);
Value operator*(const Value &multiplicand, const Value &multiplier);
Value operator-(const Value &negated);
Value operator-(const Value &minuend, const Value &subtrahend);
Value operator>(const Value &higher, const Value &lower);
Value abs(const Value &folded);
Value min(const Value &one, const Value &other);
Value max(const Value &one, const Value &other);

// ---- walking it -----------------------------------------------------------

// One thing the program does, in the order it does it, and the pin whose value
// it concerns: a parameter's own, a delay's result, a computation's result.
struct Step {
    enum class Kind { parameter, state_read, state_write, operation };

    Kind kind;
    const Pin *pin;
};

struct Refusal {
    enum class Kind {
        open_pin,       // a pin left without a source
        self_dependent, // a loop with no state in it
        wrong_way,      // a wire that starts at a sink or ends at a source
        through_wall,   // a wire through a wall where there is no pin
        no_bound,       // a pin of the outermost operation that states none
        inner_bound     // a pin of any other operation that states one
    };

    Kind kind;
    const Pin *pin;
    std::string what;
};

// Backward, from what the program must write: the order of the program, and
// what cannot be walked. A delay is cut in two, so a loop is legal, and what it
// is given is walked after everything the sinks read. The walk goes in through
// a wall at a pin of the sink side and comes out at one of the source side, so
// it knows whose inside a wire lies in, and refuses a wire that runs the wrong
// way there.
class Walk {
public:
    // from every sink of an operation that is fed, or from one pin that is
    void of(const Operation &operation);
    void from(const Pin &pin);

    const std::vector<Step> &steps() const {
        return steps_;
    }
    const std::vector<Refusal> &refusals() const {
        return refusals_;
    }

private:
    // the inside an operation was met in
    struct Met {
        const Operation *operation;
        const Operation *inside;
    };

    // a delay the walk has read, and the walls it stood within when it did
    struct Pending {
        const Delay *delay;
        std::vector<const Operation *> inside;
    };

    void visit(const Pin &pin);
    void visit_pin(const Pin &pin);
    void read_parameter(const Pin &pin);
    void read_result(const Pin &pin);
    void pass(const Pin &pin);
    void write_states();
    bool sits_here(const Pin &pin);
    bool is_done(const Pin &pin) const;
    void refuse(Refusal::Kind kind, const Pin &pin, const std::string &what);

    std::vector<Step> steps_;
    std::vector<Refusal> refusals_;
    std::vector<const Pin *> done_;
    std::vector<const Pin *> on_the_way_;
    // the operations whose walls the walk has gone in through, outermost first
    std::vector<const Operation *> inside_;
    std::vector<Met> met_;
    std::vector<Pending> pending_;
};

// ---- the bound each value gets --------------------------------------------

// Reads the parameters' bounds, carries them through the computations, and
// closes every loop on the bound of what is written into the delay with the
// state itself taken as unknown: what is left out of a state's own step is the
// state, and nothing else.
class Inference {
public:
    // of an operation's diagram, from every sink of it that is fed, or from
    // one pin that is
    void of(const Operation &operation);
    void from(const Pin &pin);

    const std::vector<std::string> &notes() const {
        return notes_;
    }

    std::optional<Bound> bound(const Pin &pin) const;
    std::optional<DataType> type(const Pin &pin) const;
    // what a value always is, where the signs of what it reads settle it: the
    // pin whose value it is, or the number it is
    const Pin *same_as(const Pin &pin) const;
    std::optional<float> value(const Pin &pin) const;
    // how many of a value there are: a parameter states it, and everything
    // else has it from the wiring
    int count(const Pin &pin) const;

private:
    // a value the walk is working out, and the state it is closing meanwhile
    struct OnTheWay {
        std::size_t at;
        const Delay *cut;

        bool operator==(const OnTheWay &other) const {
            return at == other.at && cut == other.cut;
        }
    };

    void walk(const std::vector<const Pin *> &roots);
    void collect(const Pin &pin);
    void add(const Pin &pin);
    std::vector<const Pin *> pins_of(const Operation &operation) const;
    void unify_types();
    void derive_state_bounds();
    void settle(const Delay &delay);
    void carry(const Pin &pin);
    void coarsen_steps();
    void check_magnitudes();
    void infer_counts();
    void fold_comparisons();
    void check_selections();
    void check_index(const Pin &index, int among);
    void note_refusals(const Walk &backward);
    float reading_step(const Pin &pin, const std::vector<float> &carried) const;
    std::optional<Bound> of_pin(const Pin &pin, const Delay *cut,
                                std::vector<std::optional<Bound>> &cache);
    bool is_cut_term(const Pin &value, const Delay *cut) const;
    void join_types(const Pin &a, const Pin &b);
    void force_type(const Pin &pin, DataType type);
    std::optional<std::size_t> index_of(const Pin &pin) const;
    std::size_t root_of(std::size_t at);
    void note(const std::string &what);

    std::vector<const Operation *> operations_;
    std::vector<const Pin *> keys_;
    std::vector<int> parent_;
    std::vector<std::optional<Bound>> bounds_; // what the walk gives
    std::vector<std::optional<Bound>> state_bounds_;
    std::vector<bool> settled_;
    std::vector<const Delay *> settling_;
    std::vector<OnTheWay> on_the_way_;
    std::vector<std::optional<DataType>> types_;
    std::vector<int> counts_;
    std::vector<const Pin *> same_;            // the operand a value always is
    std::vector<std::optional<float>> values_; // the number a value always is
    std::vector<std::string> notes_;
};

} // namespace csp::graph
