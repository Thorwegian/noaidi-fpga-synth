// csp_graph.cpp — the walk, and the bound it gives each value
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2

#include "csp/csp_graph.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <initializer_list>

namespace csp::graph {

namespace {

float finer(float a, float b) {
    if (a <= 0.0f) {
        return b;
    }
    if (b <= 0.0f) {
        return a;
    }
    return std::min(a, b);
}

// The operation a pin belongs to, where it is of this kind.
template <typename Kind>
const Kind *owner_as(const Pin &pin) {
    return dynamic_cast<const Kind *>(&pin.owner);
}

// A multiplexer's index with nothing wired to it: there is nothing to select
// that way, so it is no open pin and it carries no value.
bool is_index_left_out(const Pin &pin) {
    const auto *multiplexer = owner_as<Multiplexer>(pin);
    if (multiplexer == nullptr) {
        return false;
    }
    return (&pin == &multiplexer->operation_index
            && !multiplexer->selects_operation())
           || (&pin == &multiplexer->pin_index && !multiplexer->selects_pin());
}

// The state being closed, read where it is or through a wall.
bool is_the_state(const Pin &value, const Delay *cut) {
    return cut != nullptr && &through_walls(value) == &cut->result;
}

// How far a bound reaches above zero, and how far below.
float above(const Bound &bound) {
    return bound.can_be_positive() ? bound.magnitude : 0.0f;
}

float below(const Bound &bound) {
    return bound.can_be_negative() ? bound.magnitude : 0.0f;
}

// Zero is both: it cannot be negative and it cannot be positive.
bool never_negative(const Bound &bound) {
    return below(bound) <= 0.0f;
}

bool never_positive(const Bound &bound) {
    return above(bound) <= 0.0f;
}

// The operand a maximum, a minimum or an absolute value always is, where the
// signs of its operands settle it: one operand cannot be negative and the
// other cannot be positive.
std::optional<std::size_t> settled_operand(const Computation &computation,
                                           const std::vector<Bound> &known) {
    if (dynamic_cast<const AbsoluteValue *>(&computation) != nullptr) {
        return never_negative(known.front()) ? std::optional<std::size_t>{0}
                                             : std::nullopt;
    }
    const bool is_max = dynamic_cast<const Maximum *>(&computation) != nullptr;
    const bool is_min = dynamic_cast<const Minimum *>(&computation) != nullptr;
    if ((!is_max && !is_min) || known.size() != 2) {
        return std::nullopt;
    }
    for (std::size_t upper = 0; upper < 2; ++upper) {
        const std::size_t lower = 1 - upper;
        if (never_negative(known[upper]) && never_positive(known[lower])) {
            return is_max ? upper : lower;
        }
    }
    return std::nullopt;
}

// The bound that reaches this far on each side of zero. One that reaches
// neither way is zero, which cannot be negative.
Bound reaching(float above, float below, float step) {
    Bound bound;
    bound.magnitude = std::max(above, below);
    bound.step      = step;
    bound.sign      = below <= 0.0f   ? Sign::non_negative
                      : above <= 0.0f ? Sign::non_positive
                                      : Sign::either;
    return bound;
}

// What a product gives: the magnitudes and the steps multiplied, and the
// product of the signs.
Bound multiplied(const std::vector<Bound> &operands) {
    float magnitude = 1.0f;
    float step      = 1.0f;
    bool negative   = false;
    bool positive   = true;
    for (const Bound &operand : operands) {
        magnitude *= operand.magnitude;
        step *= operand.step;
        const bool was_negative = negative;
        negative                = (negative && operand.can_be_positive())
                   || (positive && operand.can_be_negative());
        positive = (positive && operand.can_be_positive())
                   || (was_negative && operand.can_be_negative());
    }
    return reaching(positive ? magnitude : 0.0f, negative ? magnitude : 0.0f,
                    step);
}

// What a computation gives, from the bounds of the operands it reads. A
// computation is not approximated by the operands it happens to know: an
// unknown operand leaves its bound unknown, except that a product by zero is
// zero whatever the other factor is.
std::optional<Bound> computed(const Computation &computation,
                              const std::vector<Bound> &known, int unknown) {
    if (dynamic_cast<const Comparator *>(&computation) != nullptr) {
        return reaching(1.0f, 0.0f, 1.0f); // whatever it compares, one bit
    }
    const bool is_product =
            dynamic_cast<const Product *>(&computation) != nullptr;
    if (is_product) {
        for (const Bound &operand : known) {
            if (operand.magnitude == 0.0f) {
                return reaching(0.0f, 0.0f, 1.0f);
            }
        }
    }
    if (known.empty() || unknown > 0) {
        return std::nullopt;
    }
    if (is_product) {
        return multiplied(known);
    }
    if (dynamic_cast<const AbsoluteValue *>(&computation) != nullptr) {
        return reaching(known.front().magnitude, 0.0f, known.front().step);
    }

    // the others reach differently on each side of zero: a sum adds its
    // operands up, a maximum reaches up as far as any and down only as far as
    // the least, a minimum is its mirror image, and a multiplexer gives any
    const bool is_sum = dynamic_cast<const Sum *>(&computation) != nullptr;
    const bool is_max = dynamic_cast<const Maximum *>(&computation) != nullptr;
    const bool is_min = dynamic_cast<const Minimum *>(&computation) != nullptr;
    float up          = above(known.front());
    float down        = below(known.front());
    float step        = known.front().step;
    for (std::size_t at = 1; at < known.size(); ++at) {
        const float over  = above(known[at]);
        const float under = below(known[at]);
        up                = is_sum   ? up + over
                            : is_min ? std::min(up, over)
                                     : std::max(up, over);
        down              = is_sum   ? down + under
                            : is_max ? std::min(down, under)
                                     : std::max(down, under);
        step              = finer(step, known[at].step);
    }
    return reaching(up, down, step);
}

} // namespace

int bits(const Bound &bound, DataType type) {
    if (type == DataType::natural) {
        // a natural's bound is its highest value, so its codes are one more
        int need = 0;
        for (int codes = bound.max + 1; codes > 1; codes = (codes + 1) / 2) {
            ++need;
        }
        return need;
    }
    // a real's magnitude is the extent of a half-open range, so it holds as
    // many values as steps fit in it, and the sign bit counts the other half
    int count = bound.can_be_negative() ? 1 : 0;
    if (bound.step <= 0.0f) {
        return count;
    }
    const auto values = static_cast<std::uint64_t>(
            std::ceil(static_cast<double>(bound.magnitude)
                      / static_cast<double>(bound.step)));
    for (auto rest = values > 0 ? values - 1 : 0; rest > 0; rest >>= 1) {
        ++count;
    }
    return count;
}

std::string step_text(float step) {
    if (step <= 0.0f) {
        return "no step";
    }
    int exponent = 0;
    float scaled = step;
    while (scaled < 1.0f) {
        scaled *= 2.0f;
        ++exponent;
    }
    char text[32];
    if (scaled == 1.0f) {
        std::snprintf(text, sizeof text, "2^-%d", exponent);
    } else {
        std::snprintf(text, sizeof text, "%.10f", static_cast<double>(step));
    }
    return text;
}

std::string to_text(Sign sign) {
    switch (sign) {
    case Sign::non_negative:
        return "unsigned";
    case Sign::non_positive:
        return "negative";
    case Sign::either:
        break;
    }
    return "signed";
}

std::string to_text(const Bound &bound, DataType type) {
    char text[160];
    if (type == DataType::natural) {
        std::snprintf(text, sizeof text, "{max %d}", bound.max);
    } else {
        std::snprintf(text, sizeof text, "{magnitude %.4f, step %s, %s}",
                      static_cast<double>(bound.magnitude),
                      step_text(bound.step).c_str(),
                      to_text(bound.sign).c_str());
    }
    return text;
}

// ---- pins -----------------------------------------------------------------

Pin::Pin(Operation &owner, Side side, Overflow overflow)
    : owner(owner), side(side), overflow(overflow) {
    (side == Side::source ? owner.sources_ : owner.sinks_).push_back(this);
}

Pin::Pin(Operation &owner, Side side, Stated stated, Overflow overflow)
    : Pin(owner, side, overflow) {
    this->stated = stated;
}

Pin &Pin::operator=(const Pin &from) {
    source = &from;
    kept_.reset();
    return *this;
}

Pin &Pin::operator=(const Value &given) {
    source = given.pin;
    kept_  = given.made;
    return *this;
}

Pin::~Pin() {
    std::vector<Pin *> &beside =
            side == Side::source ? owner.sources_ : owner.sinks_;
    beside.erase(std::remove(beside.begin(), beside.end(), this), beside.end());
}

bool passes_through(const Pin &pin) {
    return !pin.stated && owner_as<Computation>(pin) == nullptr
           && owner_as<Delay>(pin) == nullptr
           && owner_as<Constant>(pin) == nullptr;
}

const Pin &through_walls(const Pin &pin) {
    // pins wired in a ring end nowhere, so the wire is followed only until it
    // comes back to a pin it has passed: the pin remembered moves on at every
    // doubling of the way gone, which finds a ring of any length
    const Pin *held   = &pin;
    const Pin *passed = held;
    int taken         = 0;
    int until         = 1;
    while (passes_through(*held) && held->source != nullptr) {
        held = held->source;
        if (held == passed) {
            break;
        }
        if (++taken == until) {
            passed = held;
            taken  = 0;
            until *= 2;
        }
    }
    return *held;
}

std::optional<Bound> Constant::bound() const {
    if (stated) {
        return stated;
    }
    if (type == DataType::natural) {
        return std::nullopt; // a natural states the set it lies in
    }
    Bound bound;
    bound.magnitude = std::fabs(value);
    bound.step      = bound.magnitude;
    bound.sign      = value < 0.0f ? Sign::non_positive : Sign::non_negative;
    return bound;
}

// ---- expressions ----------------------------------------------------------

namespace {

// A computation an expression builds, fed its operands in the order they are
// written.
Value built(const std::shared_ptr<Computation> &made,
            std::initializer_list<Value> operands) {
    std::size_t at = 0;
    for (const Value &operand : operands) {
        made->operands[at++] = operand;
    }
    return Value{made->result, made};
}

} // namespace

Value::Value(float number) {
    const auto constant = std::make_shared<Constant>(number);
    pin                 = &constant->result;
    made                = constant;
}

Delay &Delay::operator=(const Value &given) {
    operand = given;
    return *this;
}

Delay &Delay::operator=(const Delay &from) {
    operand = from.result;
    return *this;
}

Delay &Delay::operator+=(const Value &change) {
    operand = Value{*this} + change;
    return *this;
}

Value operator+(const Value &augend, const Value &addend) {
    return built(std::make_shared<Sum>(2), {augend, addend});
}

Value operator*(const Value &multiplicand, const Value &multiplier) {
    return built(std::make_shared<Product>(2), {multiplicand, multiplier});
}

Value operator-(const Value &negated) {
    return negated * -1.0f;
}

Value operator-(const Value &minuend, const Value &subtrahend) {
    return minuend + -subtrahend;
}

Value operator>(const Value &higher, const Value &lower) {
    return built(std::make_shared<Comparator>(), {higher, lower});
}

Value abs(const Value &folded) {
    return built(std::make_shared<AbsoluteValue>(), {folded});
}

Value min(const Value &one, const Value &other) {
    return built(std::make_shared<Minimum>(2), {one, other});
}

Value max(const Value &one, const Value &other) {
    return built(std::make_shared<Maximum>(2), {one, other});
}

// ---- walking it -----------------------------------------------------------

namespace {

const char *const starts_at_a_sink = "a wire starts at a sink";
const char *const ends_at_a_source = "a wire ends at a source";
const char *const through_a_wall =
        "a wire passes through a wall where there is no pin";
const char *const states_no_bound =
        "a pin of the outermost operation states no bound";

} // namespace

// A refusal is said once, however many wires lead to it.
void Walk::refuse(Refusal::Kind kind, const Pin &pin, const std::string &what) {
    for (const Refusal &said : refusals_) {
        if (said.kind == kind && said.pin == &pin) {
            return;
        }
    }
    refusals_.push_back(Refusal{kind, &pin, what});
}

bool Walk::is_done(const Pin &pin) const {
    return std::find(done_.begin(), done_.end(), &pin) != done_.end();
}

void Walk::from(const Pin &pin) {
    inside_.assign(1, &pin.owner);
    if (!pin.stated) {
        refuse(Refusal::Kind::no_bound, pin, states_no_bound);
    }
    visit_pin(pin);
    write_states();
}

void Walk::of(const Operation &operation) {
    inside_.assign(1, &operation);
    // nothing stands outside the outermost wall, so each of its pins is a
    // parameter: it states its bound, and no wire ends at one of its sources
    for (const Pin *source : operation.sources()) {
        if (!source->stated) {
            refuse(Refusal::Kind::no_bound, *source, states_no_bound);
        }
        if (source->source != nullptr) {
            refuse(Refusal::Kind::wrong_way, *source, ends_at_a_source);
        }
    }
    for (const Pin *sink : operation.sinks()) {
        if (!sink->stated) {
            refuse(Refusal::Kind::no_bound, *sink, states_no_bound);
        }
        if (sink->source != nullptr) {
            visit_pin(*sink);
        }
    }
    write_states();
}

// What each delay the walk has read is given, walked in the inside the delay
// sits in. Walking one may read another, so the list grows as it is gone
// through.
void Walk::write_states() {
    for (std::size_t at = 0; at < pending_.size(); ++at) {
        const Pending pending = pending_[at];
        inside_               = pending.inside;
        visit_pin(pending.delay->operand);
        steps_.push_back(Step{Step::Kind::state_write, &pending.delay->result});
    }
    pending_.clear();
}

void Walk::visit_pin(const Pin &pin) {
    if (pin.source == nullptr) {
        refuse(Refusal::Kind::open_pin, pin, "a pin is left without a source");
        return;
    }
    visit(*pin.source);
}

// The pin a wire starts at, seen from the inside the walk stands in.
void Walk::visit(const Pin &pin) {
    if (pin.stated) {
        read_parameter(pin);
    } else if (passes_through(pin)) {
        pass(pin);
    } else {
        read_result(pin);
    }
}

// A parameter is read inside the outermost operation and nowhere else, at a
// pin of its source side that nothing feeds.
void Walk::read_parameter(const Pin &pin) {
    if (&pin.owner != inside_.front()) {
        refuse(Refusal::Kind::inner_bound, pin,
               "a pin states a bound and is not the outermost operation's");
    } else if (inside_.size() > 1) {
        refuse(Refusal::Kind::through_wall, pin, through_a_wall);
    } else if (pin.side == Side::sink) {
        refuse(Refusal::Kind::wrong_way, pin, starts_at_a_sink);
    } else if (pin.source != nullptr) {
        refuse(Refusal::Kind::wrong_way, pin, ends_at_a_source);
    } else if (!is_done(pin)) {
        steps_.push_back(Step{Step::Kind::parameter, &pin});
        done_.push_back(&pin);
    }
}

// A pin that passes through is the pin that feeds it, and no step of its own.
// Read at its operation's sink side the walk goes in through the wall, and
// read at the source side it comes out again.
void Walk::pass(const Pin &pin) {
    if (std::find(on_the_way_.begin(), on_the_way_.end(), &pin)
        != on_the_way_.end()) {
        refuse(Refusal::Kind::self_dependent, pin,
               "a value that depends on itself with no state between");
        return;
    }
    const Operation *wall = &pin.owner;
    const bool innermost  = inside_.back() == wall;
    const bool within =
            std::find(inside_.begin(), inside_.end(), wall) != inside_.end();

    if (pin.side == Side::sink) {
        if (innermost) {
            // an operation's own sink takes a value, seen from its inside
            refuse(Refusal::Kind::wrong_way, pin, starts_at_a_sink);
            return;
        }
        if (within) {
            refuse(Refusal::Kind::through_wall, pin, through_a_wall);
            return;
        }
        if (!sits_here(pin)) {
            return;
        }
        on_the_way_.push_back(&pin);
        inside_.push_back(wall);
        visit_pin(pin);
        inside_.pop_back();
        on_the_way_.pop_back();
        return;
    }

    if (within && !innermost) {
        refuse(Refusal::Kind::through_wall, pin, through_a_wall);
        return;
    }
    if (!within) {
        // seen from outside, what an operation is given is a sink
        refuse(Refusal::Kind::wrong_way, pin, starts_at_a_sink);
        return;
    }
    if (inside_.size() == 1) {
        refuse(Refusal::Kind::no_bound, pin, states_no_bound);
        return;
    }
    on_the_way_.push_back(&pin);
    inside_.pop_back();
    visit_pin(pin);
    inside_.push_back(wall);
    on_the_way_.pop_back();
}

// An operation sits in one inside. Met from another, a wire has reached it
// through a wall where there is no pin.
bool Walk::sits_here(const Pin &pin) {
    for (const Met &met : met_) {
        if (met.operation != &pin.owner) {
            continue;
        }
        if (met.inside != inside_.back()) {
            refuse(Refusal::Kind::through_wall, pin, through_a_wall);
            return false;
        }
        return true;
    }
    met_.push_back(Met{&pin.owner, inside_.back()});
    return true;
}

// A computation, a delay and a constant are seen from outside only: the result
// is a source to read, and an operand is a sink, which no wire starts at.
void Walk::read_result(const Pin &pin) {
    if (pin.side == Side::source) {
        refuse(Refusal::Kind::wrong_way, pin, starts_at_a_sink);
        return;
    }
    if (pin.source != nullptr) {
        refuse(Refusal::Kind::wrong_way, pin, ends_at_a_source);
        return;
    }
    if (!sits_here(pin) || is_done(pin)) {
        return; // computed once
    }
    if (std::find(on_the_way_.begin(), on_the_way_.end(), &pin)
        != on_the_way_.end()) {
        refuse(Refusal::Kind::self_dependent, pin,
               "a value that depends on itself with no state between");
        return;
    }

    if (const auto *delay = owner_as<Delay>(pin)) {
        // reading a state is reading a register. What the delay is given is
        // an assignment further down, and is walked when the sinks have been
        steps_.push_back(Step{Step::Kind::state_read, &pin});
        done_.push_back(&pin);
        pending_.push_back(Pending{delay, inside_});
        return;
    }
    if (owner_as<Constant>(pin) != nullptr) {
        steps_.push_back(Step{Step::Kind::parameter, &pin});
        done_.push_back(&pin);
        return;
    }

    const auto &computation = static_cast<const Computation &>(pin.owner);
    on_the_way_.push_back(&pin);
    for (const Pin &operand : computation.operands) {
        if (is_index_left_out(operand)) {
            continue;
        }
        visit_pin(operand);
    }
    on_the_way_.pop_back();
    steps_.push_back(Step{Step::Kind::operation, &pin});
    done_.push_back(&pin);
}

// ---- the bound each value gets --------------------------------------------

// A refusal is said once, however many times the walk comes upon it.
void Inference::note(const std::string &what) {
    if (std::find(notes_.begin(), notes_.end(), what) == notes_.end()) {
        notes_.push_back(what);
    }
}

void Inference::add(const Pin &pin) {
    keys_.push_back(&pin);
    if (std::find(operations_.begin(), operations_.end(), &pin.owner)
        == operations_.end()) {
        operations_.push_back(&pin.owner);
    }
}

// Every pin a root's value is made from. A computation, a delay and a constant
// are met whole, with all their pins; of an operation that holds a diagram only
// the pins the wires pass through are met.
void Inference::collect(const Pin &pin) {
    if (index_of(pin)) {
        return;
    }
    std::vector<const Pin *> met{&pin};
    if (!passes_through(pin) && !pin.stated) {
        met.clear();
        for (const Pin *beside : pin.owner.sinks()) {
            met.push_back(beside);
        }
        for (const Pin *beside : pin.owner.sources()) {
            met.push_back(beside);
        }
    }
    for (const Pin *one : met) {
        add(*one);
    }
    for (const Pin *one : met) {
        if (one->source != nullptr) {
            collect(*one->source);
        }
    }
}

// The pins of an operation that the walk has met, in the order they sit.
std::vector<const Pin *> Inference::pins_of(const Operation &operation) const {
    std::vector<const Pin *> pins;
    for (const std::vector<Pin *> *side :
         {&operation.sinks(), &operation.sources()}) {
        for (const Pin *pin : *side) {
            if (index_of(*pin)) {
                pins.push_back(pin);
            }
        }
    }
    return pins;
}

std::optional<std::size_t> Inference::index_of(const Pin &pin) const {
    for (std::size_t at = 0; at < keys_.size(); ++at) {
        if (keys_[at] == &pin) {
            return at;
        }
    }
    return std::nullopt;
}

std::size_t Inference::root_of(std::size_t at) {
    while (parent_[at] != static_cast<int>(at)) {
        parent_[at] = parent_[static_cast<std::size_t>(parent_[at])];
        at          = static_cast<std::size_t>(parent_[at]);
    }
    return at;
}

void Inference::join_types(const Pin &a, const Pin &b) {
    const std::optional<std::size_t> ia = index_of(a);
    const std::optional<std::size_t> ib = index_of(b);
    if (!ia || !ib) {
        return;
    }
    const std::size_t ra = root_of(*ia);
    const std::size_t rb = root_of(*ib);
    if (ra == rb) {
        return;
    }
    if (types_[ra] && types_[rb] && *types_[ra] != *types_[rb]) {
        note("two pins joined that carry different data types");
        return;
    }
    parent_[rb] = static_cast<int>(ra);
    if (!types_[ra]) {
        types_[ra] = types_[rb];
    }
    types_[rb] = std::nullopt;
}

void Inference::force_type(const Pin &pin, DataType type) {
    const std::optional<std::size_t> at = index_of(pin);
    if (!at) {
        return;
    }
    const std::size_t root = root_of(*at);
    if (types_[root] && *types_[root] != type) {
        note("a pin that carries another data type");
        return;
    }
    types_[root] = type;
}

void Inference::of(const Operation &operation) {
    std::vector<const Pin *> roots;
    for (const Pin *sink : operation.sinks()) {
        if (sink->source != nullptr) {
            roots.push_back(sink);
        }
    }
    walk(roots);
    Walk backward;
    backward.of(operation);
    note_refusals(backward);
}

void Inference::from(const Pin &pin) {
    walk({&pin});
    Walk backward;
    backward.from(pin);
    note_refusals(backward);
}

// What the backward walk refuses is the diagram's refusal, whichever walk is
// asked.
void Inference::note_refusals(const Walk &backward) {
    for (const Refusal &refusal : backward.refusals()) {
        note(refusal.what);
    }
}

void Inference::walk(const std::vector<const Pin *> &roots) {
    operations_.clear();
    keys_.clear();
    parent_.clear();
    types_.clear();
    same_.clear();
    values_.clear();
    bounds_.clear();
    state_bounds_.clear();
    settled_.clear();
    settling_.clear();
    notes_.clear();

    for (const Pin *root : roots) {
        collect(*root);
    }

    for (std::size_t at = 0; at < keys_.size(); ++at) {
        parent_.push_back(static_cast<int>(at));
    }
    types_.assign(keys_.size(), std::nullopt);
    same_.assign(keys_.size(), nullptr);
    values_.assign(keys_.size(), std::nullopt);
    bounds_.assign(keys_.size(), std::nullopt);
    state_bounds_.assign(keys_.size(), std::nullopt);
    settled_.assign(keys_.size(), false);

    // ---- the data types: a multiplexer takes its indices as naturals, a
    // comparator takes two of one type, and a wire carries one type
    unify_types();

    // ---- the bounds, and a state's own from what is written into its delay
    // with the state's own term left out: that is what closes a loop instead
    // of widening it
    derive_state_bounds();

    // what the closing worked out was with a state left out of what is written
    // into it: it gave the states their bounds, and it is not the answer for
    // anything else
    std::fill(bounds_.begin(), bounds_.end(), std::nullopt);

    for (const Pin *pin : keys_) {
        carry(*pin);
    }

    // ---- what the signs settle of a comparison
    fold_comparisons();

    // ---- what each value is carried at: a step finer than its reader's is
    // computed and thrown away, so it is coarsened to the finest step that
    // reads it
    coarsen_steps();

    // ---- what reaches a location must fit it
    check_magnitudes();

    // ---- how many of each value there are, and what selects is one of what
    // it selects among
    infer_counts();
    check_selections();

    // ---- the walk is done: every value it saw has a bound, or the diagram is
    // refused
    for (std::size_t at = 0; at < keys_.size(); ++at) {
        if (bounds_[at] || is_index_left_out(*keys_[at])) {
            continue;
        }
        note("the walk never settles a bound for a value the diagram uses");
        break;
    }
}

void Inference::unify_types() {
    for (const Operation *operation : operations_) {
        if (const auto *constant = dynamic_cast<const Constant *>(operation)) {
            force_type(constant->result, constant->type);
        } else if (const auto *delay = dynamic_cast<const Delay *>(operation)) {
            join_types(delay->operand, delay->result);
        } else if (const auto *comparator =
                           dynamic_cast<const Comparator *>(operation)) {
            join_types(comparator->operands[0], comparator->operands[1]);
            force_type(comparator->result, DataType::natural);
        } else if (const auto *multiplexer =
                           dynamic_cast<const Multiplexer *>(operation)) {
            force_type(multiplexer->operation_index, DataType::natural);
            force_type(multiplexer->pin_index, DataType::natural);
            for (int at = 0; at < multiplexer->value_count(); ++at) {
                join_types(multiplexer->result, multiplexer->value(at));
            }
        } else if (const auto *computation =
                           dynamic_cast<const Computation *>(operation)) {
            force_type(computation->result, DataType::real);
            for (const Pin &operand : computation->operands) {
                join_types(computation->result, operand);
                force_type(operand, DataType::real);
            }
        }
        for (const Pin *pin : pins_of(*operation)) {
            if (pin->stated) {
                force_type(*pin, pin->stated->type);
            }
        }
        for (const Pin *pin : pins_of(*operation)) {
            if (pin->source != nullptr) {
                join_types(*pin, *pin->source);
            }
        }
    }
}

void Inference::derive_state_bounds() {
    for (const Operation *operation : operations_) {
        if (const auto *delay = dynamic_cast<const Delay *>(operation)) {
            settle(*delay);
        }
    }
}

// A state's bound is the bound of what is written into its delay with its own
// term left out. That may read another state, which is settled first: a cycle
// of states has no first one, and is refused.
void Inference::settle(const Delay &delay) {
    const std::optional<std::size_t> at = index_of(delay.result);
    if (!at || settled_[*at]) {
        return;
    }
    if (std::find(settling_.begin(), settling_.end(), &delay)
        != settling_.end()) {
        note("a cycle of states: each one's smallest change waits on another's "
             "step");
        settled_[*at] = true;
        return;
    }
    settling_.push_back(&delay);
    std::vector<std::optional<Bound>> cache(keys_.size());
    const Pin *written = delay.operand.source;
    const std::optional<Bound> closed =
            written != nullptr ? of_pin(*written, &delay, cache) : std::nullopt;
    settling_.pop_back();
    state_bounds_[*at] = closed;
    settled_[*at]      = true;
}

// The state's own term, and only it: the state itself, or its negation, which
// is one of the forms the compiler recognises. A pin that passes through is
// the pin that feeds it, so the term is the state's own through a wall as well.
bool Inference::is_cut_term(const Pin &value, const Delay *cut) const {
    if (is_the_state(value, cut)) {
        return true;
    }
    const auto *product = owner_as<Product>(through_walls(value));
    if (cut == nullptr || product == nullptr) {
        return false;
    }
    bool has_cut       = false;
    bool has_minus_one = false;
    for (const Pin &operand : product->operands) {
        if (operand.source == nullptr) {
            return false;
        }
        if (is_the_state(*operand.source, cut)) {
            has_cut = true;
            continue;
        }
        const auto *constant =
                owner_as<Constant>(through_walls(*operand.source));
        if (constant != nullptr && constant->value == -1.0f) {
            has_minus_one = true;
            continue;
        }
        return false;
    }
    return has_cut && has_minus_one;
}

std::optional<Bound>
Inference::of_pin(const Pin &pin, const Delay *cut,
                  std::vector<std::optional<Bound>> &cache) {
    const std::optional<std::size_t> at = index_of(pin);
    if (!at) {
        return std::nullopt;
    }
    if (cache[*at]) {
        return cache[*at];
    }

    const auto *delay       = owner_as<Delay>(pin);
    const auto *constant    = owner_as<Constant>(pin);
    const auto *computation = owner_as<Computation>(pin);
    const bool is_result =
            computation != nullptr && &pin == &computation->result;

    // a value that depends on itself with no state between: the walk is back at
    // a value it is still working out. A state is never that, since reading it
    // is reading a register
    const OnTheWay here{*at, cut};
    if (delay == nullptr
        && std::find(on_the_way_.begin(), on_the_way_.end(), here)
                   != on_the_way_.end()) {
        note("a value that depends on itself with no state between");
        return std::nullopt;
    }
    struct Leaving {
        std::vector<OnTheWay> &way;

        ~Leaving() {
            way.pop_back();
        }
    };
    on_the_way_.push_back(here);
    const Leaving leaving{on_the_way_};

    // a location answers for itself at any of its pins: what a delay gives and
    // what is written into it are both the state's
    const auto of_the_state = [&]() -> std::optional<Bound> {
        if (delay == cut) {
            return std::nullopt;
        }
        settle(*delay);
        const std::optional<std::size_t> held = index_of(delay->result);
        return held ? state_bounds_[*held] : std::nullopt;
    };

    // a natural's bound is a count, and its rules are its own
    const std::optional<DataType> kind = type(pin);
    if (kind && *kind == DataType::natural) {
        std::optional<Bound> counted;
        if (delay != nullptr) {
            counted = of_the_state();
        } else if (pin.stated) {
            const Bound &said = pin.stated->bound;
            if (said.max < 1) {
                note("a stated bound admits one value, and a parameter "
                     "states a range");
            } else {
                counted = said;
            }
        } else if (constant != nullptr) {
            counted = constant->bound();
        } else if (is_result
                   && dynamic_cast<const Comparator *>(computation)
                              != nullptr) {
            counted      = Bound{};
            counted->max = 1; // the two values of a bit
        } else if (const auto *multiplexer =
                           dynamic_cast<const Multiplexer *>(computation);
                   is_result && multiplexer != nullptr) {
            // its values are members of one set, so its max is theirs
            std::optional<int> one_max;
            bool mixed          = false;
            bool any            = false;
            bool unknown_source = false;
            for (int at_value = 0; at_value < multiplexer->value_count();
                 ++at_value) {
                const Pin *held = multiplexer->value(at_value).source;
                if (held == nullptr) {
                    continue;
                }
                if (is_the_state(*held, cut)) {
                    continue; // a state that keeps its value adds no member
                }
                const auto taken = of_pin(*held, cut, cache);
                if (!taken) {
                    unknown_source = true;
                    continue;
                }
                const std::optional<DataType> value_type = type(*held);
                if (value_type && *value_type != DataType::natural) {
                    mixed = true;
                }
                if (one_max && taken->max != *one_max) {
                    mixed = true;
                }
                one_max = taken->max;
                any     = true;
            }
            if (mixed) {
                note("a multiplexer's values are one set: their max must agree "
                     "and their data types must be one");
            }
            if (any && !mixed && !unknown_source) {
                counted      = Bound{};
                counted->max = *one_max;
            }
        } else if (pin.source != nullptr) {
            counted = of_pin(*pin.source, cut, cache);
        }
        cache[*at] = counted;
        return counted;
    }

    std::optional<Bound> result;

    if (delay != nullptr) {
        result = of_the_state();
    } else if (pin.stated) {
        const Bound &said = pin.stated->bound;
        if (said.step <= 0.0f
            || static_cast<double>(said.magnitude)
                               / static_cast<double>(said.step)
                       < 2.0) {
            note("a stated bound admits one value, and a parameter states "
                 "a range");
        } else if (said.step >= 1.0f) {
            note("a real whose step is one or more: it is measured in too "
                 "coarse a unit, or it is an enumeration, which is a "
                 "natural");
        } else {
            result = said;
        }
    } else if (constant != nullptr) {
        result = constant->bound();
    } else if (is_result) {
        std::vector<Bound> known;
        std::vector<const Pin *> read; // what each known operand is fed by
        int unknown = 0;
        const auto *multiplexer =
                dynamic_cast<const Multiplexer *>(computation);
        const std::size_t first = multiplexer != nullptr ? 2 : 0;
        for (std::size_t at_operand = first;
             at_operand < computation->operands.size(); ++at_operand) {
            const Pin *held = computation->operands[at_operand].source;
            // the state being closed is the one value a change does not
            // read: it is what the change is added to, and its own term is
            // left out of its smallest change. A multiplexer that keeps
            // the state's value changes nothing either
            if (dynamic_cast<const Sum *>(computation) != nullptr
                && held != nullptr && is_cut_term(*held, cut)) {
                continue;
            }
            if (multiplexer != nullptr && held != nullptr
                && is_the_state(*held, cut)) {
                continue;
            }
            std::optional<Bound> bound;
            if (held != nullptr) {
                bound = of_pin(*held, cut, cache);
            }
            if (bound) {
                known.push_back(*bound);
                read.push_back(held);
            } else {
                ++unknown;
            }
        }

        // what the signs settle is one of the operands, at its bound, and
        // nothing is computed for it
        const std::optional<std::size_t> same =
                unknown == 0 && !known.empty()
                        ? settled_operand(*computation, known)
                        : std::nullopt;
        if (same) {
            result = known[*same];
            if (cut == nullptr) {
                same_[*at] = read[*same];
            }
        } else {
            result = computed(*computation, known, unknown);
        }
    } else if (pin.source != nullptr) {
        result = of_pin(*pin.source, cut, cache);
    }

    cache[*at] = result;
    return result;
}

void Inference::carry(const Pin &pin) {
    const std::optional<std::size_t> at = index_of(pin);
    if (!at) {
        return;
    }
    if (!bounds_[*at]) {
        bounds_[*at] = of_pin(pin, nullptr, bounds_);
    }
}

void Inference::check_magnitudes() {
    // a pin that is fed answers for the location it is on, and the value
    // written into it is the bound of the pin that feeds it
    for (const Pin *pin : keys_) {
        if (pin->source == nullptr) {
            continue; // nothing is written into it
        }
        const std::optional<Bound> received = bound(*pin->source);
        const std::optional<Bound> room     = bound(*pin);
        if (!received || !room) {
            continue;
        }
        const std::optional<DataType> kind = type(*pin);
        const DataType location_type       = kind ? *kind : DataType::real;
        // a value fits where it reaches no further than the location on
        // either side of zero
        const bool wider = location_type == DataType::natural
                                   ? received->max > room->max
                                   : above(*received) > above(*room)
                                             || below(*received) > below(*room);
        if (wider && pin->overflow == Overflow::refuse) {
            note("a value does not fit the location it is written into: "
                 + to_text(*received, location_type) + " against "
                 + to_text(*room, location_type));
        }
    }
}

// A comparison is 1 where its first operand is higher than its second. Where
// the first cannot be positive and the second cannot be negative it never is,
// and the comparison is 0. A natural has no sign to settle it by.
void Inference::fold_comparisons() {
    for (const Operation *operation : operations_) {
        const auto *comparator = dynamic_cast<const Comparator *>(operation);
        if (comparator == nullptr) {
            continue;
        }
        const Pin *first  = comparator->operands[0].source;
        const Pin *second = comparator->operands[1].source;
        if (first == nullptr || second == nullptr) {
            continue;
        }
        const std::optional<DataType> kind = type(*first);
        const std::optional<Bound> lower   = bound(*first);
        const std::optional<Bound> upper   = bound(*second);
        if (kind && *kind == DataType::real && lower && upper
            && never_positive(*lower) && never_negative(*upper)) {
            values_[*index_of(comparator->result)] = 0.0f;
        }
    }
}

// How many of each value there are. A parameter states its count and a constant
// is one; a pin that is fed has the count of what feeds it, which is a pin
// that passes through as much as a computation's operand; a state has the
// count of what is written into its delay; a computation has the count of its
// operands, and a multiplexer that selects an operation the count of its
// index, since each operation that reads selects for itself. One feeds many,
// so a count only rises, and the walk repeats until none does.
void Inference::infer_counts() {
    counts_.assign(keys_.size(), 1);
    bool moved = true;
    while (moved) {
        moved = false;
        for (std::size_t at = 0; at < keys_.size(); ++at) {
            const Pin &pin = *keys_[at];
            int counted    = 1;
            if (pin.stated) {
                counted = pin.stated->count;
            } else if (pin.source != nullptr) {
                counted = count(*pin.source);
            } else if (const auto *delay = owner_as<Delay>(pin)) {
                counted = count(delay->operand);
            } else if (const auto *computation = owner_as<Computation>(pin);
                       computation != nullptr && &pin == &computation->result) {
                const auto *multiplexer =
                        dynamic_cast<const Multiplexer *>(computation);
                const bool selects_operation =
                        multiplexer != nullptr
                        && multiplexer->selects_operation();
                for (std::size_t operand = 0;
                     operand < computation->operands.size(); ++operand) {
                    if (selects_operation && operand >= 2) {
                        continue; // what it selects from, not what selects
                    }
                    counted = std::max(counted,
                                       count(computation->operands[operand]));
                }
            }
            if (counted > counts_[at]) {
                counts_[at] = counted;
                moved       = true;
            }
        }
    }
}

// A natural that selects is one of what it selects among, and two stacks of
// different counts need a multiplexer between them to say which operation.
void Inference::check_selections() {
    for (const Operation *operation : operations_) {
        const auto *computation = dynamic_cast<const Computation *>(operation);
        const auto *multiplexer = dynamic_cast<const Multiplexer *>(operation);
        const bool selects_operation =
                multiplexer != nullptr && multiplexer->selects_operation();
        std::vector<int> selected_among; // each count is judged once
        for (const Pin *pin : pins_of(*operation)) {
            if (pin->source == nullptr) {
                continue;
            }
            const int feeding   = count(*pin->source);
            const bool is_value = multiplexer != nullptr
                                  && pin != &multiplexer->operation_index
                                  && pin != &multiplexer->pin_index;
            if (selects_operation && is_value) {
                if (std::find(selected_among.begin(), selected_among.end(),
                              feeding)
                    == selected_among.end()) {
                    selected_among.push_back(feeding);
                    check_index(multiplexer->operation_index, feeding);
                }
                continue;
            }
            // how many the pin's own operation is: a parameter states it and
            // a computation has its result's. A delay and a pin that passes
            // through take what arrives, so nothing can disagree there
            int reading = feeding;
            if (pin->stated) {
                reading = pin->stated->count;
            } else if (computation != nullptr) {
                reading = count(computation->result);
            }
            if (feeding != reading && feeding != 1) {
                note("two stacks of different counts are wired together, and "
                     "no multiplexer says which operation: "
                     + std::to_string(feeding) + " into "
                     + std::to_string(reading));
            }
        }
        if (multiplexer == nullptr) {
            continue;
        }
        if (multiplexer->selects_pin()) {
            check_index(multiplexer->pin_index, multiplexer->value_count());
        } else if (multiplexer->value_count() > 1) {
            note("a multiplexer of several pins has no index to say which");
        }
    }
}

void Inference::check_index(const Pin &index, int among) {
    const Pin &held                    = *index.source;
    const std::optional<DataType> kind = type(held);
    const std::optional<Bound> said    = bound(held);
    if (!kind || *kind != DataType::natural || !said) {
        return; // what is wrong with it is another refusal's to say
    }
    if (said->max != among - 1) {
        note("a multiplexer's index is not one of what it selects among: its "
             "max is "
             + std::to_string(said->max) + " and there are "
             + std::to_string(among));
    }
}

// A value is never carried with a step finer than the finest step of what reads
// it: a reader rounds it to that step anyway, so the finer bits would be
// computed and thrown away. The magnitude and the sign are untouched, and a
// location's step is its own.
void Inference::coarsen_steps() {
    // a value is read by every pin it feeds. A pin that passes through reads
    // nothing: what it feeds reads the value behind it
    std::vector<std::vector<std::size_t>> readers(keys_.size());
    for (std::size_t at = 0; at < keys_.size(); ++at) {
        const Pin &pin = *keys_[at];
        if (pin.source == nullptr || passes_through(pin)) {
            continue;
        }
        const std::optional<std::size_t> from =
                index_of(through_walls(*pin.source));
        if (from) {
            readers[*from].push_back(at);
        }
    }

    std::vector<float> carried(keys_.size(), 0.0f);
    for (std::size_t at = 0; at < keys_.size(); ++at) {
        if (bounds_[at]) {
            carried[at] = bounds_[at]->step;
        }
    }

    // coarsening a result coarsens what it reads, so the walk repeats until no
    // value moves. Steps only coarsen, and a value is bounded above by the
    // coarsest location it reaches, so it settles.
    bool moved = true;
    while (moved) {
        moved = false;
        for (std::size_t at = 0; at < keys_.size(); ++at) {
            if (carried[at] <= 0.0f || !bounds_[at]) {
                continue;
            }
            const Pin &pin = *keys_[at];
            // a parameter states its own step, and a constant its own value
            if (pin.stated || owner_as<Constant>(pin) != nullptr) {
                continue;
            }
            if (const auto *delay = owner_as<Delay>(pin);
                delay != nullptr && &pin == &delay->result) {
                continue;
            }
            float finest = 0.0f;
            for (std::size_t reader : readers[at]) {
                const float step = reading_step(*keys_[reader], carried);
                if (step <= 0.0f) {
                    continue;
                }
                finest = finest <= 0.0f ? step : std::min(finest, step);
            }
            if (finest > 0.0f && carried[at] < finest) {
                carried[at] = finest;
                moved       = true;
            }
        }
    }

    for (std::size_t at = 0; at < keys_.size(); ++at) {
        if (carried[at] <= 0.0f || !bounds_[at]
            || carried[at] == bounds_[at]->step) {
            continue;
        }
        bounds_[at]->step = carried[at];
        // a wire is an equality, so the pins the value feeds carry it too
        for (std::size_t reader : readers[at]) {
            if (keys_[reader]->stated) {
                continue; // a parameter states its own bound
            }
            if (bounds_[reader]) {
                bounds_[reader]->step = carried[at];
            }
        }
    }

    // a pin that passes through is the pin that feeds it, and carries what
    // that pin does
    for (std::size_t at = 0; at < keys_.size(); ++at) {
        const Pin &pin = *keys_[at];
        if (!passes_through(pin) || !bounds_[at]) {
            continue;
        }
        const std::optional<std::size_t> from = index_of(through_walls(pin));
        if (from && bounds_[*from]) {
            bounds_[at]->step = bounds_[*from]->step;
        }
    }
}

// The step at which a reader holds what feeds it: a computation at the step of
// its own result, a delay at its state's step, a sink parameter at the step it
// states. A comparison is held at no step, and so are a multiplexer's indices.
float Inference::reading_step(const Pin &pin,
                              const std::vector<float> &carried) const {
    if (pin.stated) {
        const std::optional<std::size_t> at = index_of(pin);
        return at && bounds_[*at] ? bounds_[*at]->step : 0.0f;
    }
    if (owner_as<Constant>(pin) != nullptr
        || owner_as<Comparator>(pin) != nullptr) {
        return 0.0f;
    }
    if (const auto *multiplexer = owner_as<Multiplexer>(pin);
        multiplexer != nullptr
        && (&pin == &multiplexer->operation_index
            || &pin == &multiplexer->pin_index)) {
        return 0.0f;
    }
    const Pin *result = nullptr;
    if (const auto *delay = owner_as<Delay>(pin)) {
        result = &delay->result;
    } else if (const auto *computation = owner_as<Computation>(pin)) {
        result = &computation->result;
    }
    const std::optional<std::size_t> at =
            result != nullptr ? index_of(*result) : std::nullopt;
    return at ? carried[*at] : 0.0f;
}

std::optional<Bound> Inference::bound(const Pin &pin) const {
    const std::optional<std::size_t> at = index_of(pin);
    if (!at) {
        return std::nullopt;
    }
    return bounds_[*at];
}

std::optional<DataType> Inference::type(const Pin &pin) const {
    const std::optional<std::size_t> at = index_of(pin);
    if (!at) {
        return std::nullopt;
    }
    std::size_t root = *at;
    while (parent_[root] != static_cast<int>(root)) {
        root = static_cast<std::size_t>(parent_[root]);
    }
    return types_[root];
}

int Inference::count(const Pin &pin) const {
    const std::optional<std::size_t> at = index_of(pin);
    return at ? counts_[*at] : 1;
}

const Pin *Inference::same_as(const Pin &pin) const {
    const std::optional<std::size_t> at = index_of(pin);
    return at ? same_[*at] : nullptr;
}

std::optional<float> Inference::value(const Pin &pin) const {
    const Pin &read = through_walls(pin);
    if (const auto *constant = owner_as<Constant>(read)) {
        return constant->value;
    }
    const std::optional<std::size_t> at = index_of(read);
    if (!at) {
        return std::nullopt;
    }
    if (same_[*at] != nullptr) {
        return value(*same_[*at]);
    }
    return values_[*at];
}


// ---- the program the backward walk ends in --------------------------------

namespace {

// A number as a program writes it: a real keeps its point.
std::string number(float value) {
    char text[32];
    std::snprintf(text, sizeof text, "%g", static_cast<double>(value));
    std::string out = text;
    if (out.find_first_of(".e") == std::string::npos) {
        out += ".0";
    }
    return out;
}

// A diagram written as a program, in the manner of Pascal and Ada: every named
// value is declared with its bound as its type, and then there is one
// assignment for each sink parameter and one for each state the sinks read. A
// state that is read gives last pass's value, so the states are assigned last,
// together. A named computation is a value of its own, assigned once. A stack
// is declared as an array, an assignment between stacks stands for every
// operation of them, and a value selected from a stack is indexed by the
// natural that says which operation.
class Program {
public:
    Program(const Operation &operation, const Inference &inference)
        : inference_(inference), names_(operation.labels()) {
        for (const Pin *sink : operation.sinks()) {
            if (sink->source != nullptr) {
                assign(body_, name_of(*sink), *sink);
            }
        }
        // a state's assignment may read a state no sink reads
        for (std::size_t at = 0; at < states_.size(); ++at) {
            const Delay &delay = *states_[at];
            assign(writes_, name_of(delay.result), delay.operand);
        }
    }

    std::string text() const {
        std::size_t widest = 0;
        for (const Label &named : names_) {
            widest = std::max(widest, named.name.size());
        }
        std::vector<std::string> declared;
        std::size_t longest = 0;
        for (const Label &named : names_) {
            declared.push_back(named.name
                               + std::string(widest - named.name.size(), ' ')
                               + " : " + type_of(*named.pin) + ";");
            longest = std::max(longest, declared.back().size());
        }
        std::string out;
        for (std::size_t at = 0; at < names_.size(); ++at) {
            out += "   " + declared[at]
                   + std::string(longest - declared[at].size(), ' ') + "  -- "
                   + role_of(*names_[at].pin) + "\n";
        }
        out += "begin\n";
        for (const std::string &line : body_) {
            out += "   " + line + "\n";
        }
        if (!writes_.empty()) {
            out += "   -- the states, each from last pass's values\n";
        }
        for (const std::string &line : writes_) {
            out += "   " + line + "\n";
        }
        return out + "end;\n";
    }

private:
    // how tightly an expression binds, loosest first
    enum Binding { relation, addition, multiplication, atom };

    struct Text {
        std::string text;
        Binding binding;
    };

    static std::string inside(const Text &operand, Binding outer) {
        return operand.binding < outer ? "(" + operand.text + ")"
                                       : operand.text;
    }

    const std::string *find(const Pin &pin) const {
        for (const Label &named : names_) {
            if (named.pin == &pin) {
                return &named.name;
            }
        }
        return nullptr;
    }

    std::string name_of(const Pin &pin) const {
        const std::string *name = find(pin);
        return name != nullptr ? *name : "unnamed";
    }

    std::string type_of(const Pin &pin) const {
        const std::optional<Bound> bound   = inference_.bound(pin);
        const std::optional<DataType> kind = inference_.type(pin);
        if (!bound || !kind) {
            return "no bound";
        }
        const int copies = inference_.count(pin);
        const std::string stack =
                copies > 1
                        ? "array (0 .. " + std::to_string(copies - 1) + ") of "
                        : "";
        if (*kind == DataType::natural) {
            return stack + "range 0 .. " + std::to_string(bound->max);
        }
        std::string increment = step_text(bound->step);
        if (increment.rfind("2^", 0) == 0) {
            increment = "2.0**(" + increment.substr(2) + ")";
        }
        const std::string extent = number(bound->magnitude);
        return stack + "delta " + increment + " range "
               + (bound->can_be_negative() ? "-" + extent : "0.0") + " .. "
               + (bound->can_be_positive() ? extent : "0.0");
    }

    std::string role_of(const Pin &pin) const {
        const std::optional<Bound> bound   = inference_.bound(pin);
        const std::optional<DataType> kind = inference_.type(pin);
        std::string role                   = "inferred";
        if (owner_as<Delay>(pin) != nullptr) {
            role = "state";
        } else if (pin.stated) {
            role = pin.side == Side::sink ? "sink" : "source";
        }
        if (!bound || !kind) {
            return role;
        }
        const int width = bits(*bound, *kind);
        return role + ", " + std::to_string(width)
               + (width == 1 ? " bit" : " bits");
    }

    // what a pin does with a value too wide for it is said where the value is
    // assigned
    void assign(std::vector<std::string> &lines, const std::string &target,
                const Pin &fed) {
        std::string value = expression(*fed.source).text;
        if (fed.overflow == Overflow::saturate) {
            value = "saturate (" + value + ")";
        } else if (fed.overflow == Overflow::wrap) {
            value = "wrap (" + value + ")";
        }
        lines.push_back(target + " := " + value + ";");
    }

    Text expression(const Pin &pin) {
        if (passes_through(pin)) {
            // a pin that passes through is the pin that feeds it
            return expression(through_walls(pin));
        }
        if (const auto *constant = owner_as<Constant>(pin)) {
            return {constant->type == DataType::natural
                            ? std::to_string(static_cast<int>(constant->value))
                            : number(constant->value),
                    atom};
        }
        if (const auto *delay = owner_as<Delay>(pin)) {
            if (std::find(states_.begin(), states_.end(), delay)
                == states_.end()) {
                states_.push_back(delay);
            }
            return {name_of(delay->result), atom};
        }
        if (pin.stated) {
            return {name_of(pin), atom};
        }
        const auto &computation = static_cast<const Computation &>(pin.owner);
        const std::string *name = find(computation.result);
        if (name == nullptr) {
            return computed(computation);
        }
        if (std::find(assigned_.begin(), assigned_.end(), &computation)
            == assigned_.end()) {
            const std::string value = computed(computation).text;
            body_.push_back(*name + " := " + value + ";");
            assigned_.push_back(&computation);
        }
        return {*name, atom};
    }

    Text computed(const Computation &computation) {
        // what the signs settle is written as what it is: an operand, or 0
        if (const Pin *same = inference_.same_as(computation.result)) {
            return expression(*same);
        }
        if (dynamic_cast<const Comparator *>(&computation) != nullptr) {
            if (const std::optional<float> known =
                        inference_.value(computation.result)) {
                return {std::to_string(static_cast<int>(*known)), atom};
            }
        }
        if (const auto *multiplexer =
                    dynamic_cast<const Multiplexer *>(&computation)) {
            return chosen(*multiplexer);
        }
        std::vector<Text> operands;
        for (const Pin &operand : computation.operands) {
            operands.push_back(expression(*operand.source));
        }
        if (dynamic_cast<const Comparator *>(&computation) != nullptr) {
            return {inside(operands[0], addition) + " > "
                            + inside(operands[1], addition),
                    relation};
        }
        if (dynamic_cast<const AbsoluteValue *>(&computation) != nullptr) {
            return {"abs (" + operands[0].text + ")", atom};
        }
        if (dynamic_cast<const Minimum *>(&computation) != nullptr) {
            return {"min (" + listed(operands) + ")", atom};
        }
        if (dynamic_cast<const Maximum *>(&computation) != nullptr) {
            return {"max (" + listed(operands) + ")", atom};
        }
        if (dynamic_cast<const Product *>(&computation) != nullptr) {
            return multiplied(computation, operands);
        }
        return added(operands);
    }

    static std::string listed(const std::vector<Text> &operands) {
        std::string text;
        for (std::size_t at = 0; at < operands.size(); ++at) {
            text += (at > 0 ? ", " : "") + operands[at].text;
        }
        return text;
    }

    // a multiplexer of two pins is a choice by a condition and of more, a
    // case; a value selected from a stack is indexed by the natural that says
    // which operation
    Text chosen(const Multiplexer &multiplexer) {
        Text pin_index{"", atom};
        if (multiplexer.selects_pin()) {
            pin_index = expression(*multiplexer.pin_index.source);
        }
        std::string operation_index;
        if (multiplexer.selects_operation()) {
            operation_index =
                    " (" + expression(*multiplexer.operation_index.source).text
                    + ")";
        }
        std::vector<Text> values;
        for (int at = 0; at < multiplexer.value_count(); ++at) {
            const Text value = expression(*multiplexer.value(at).source);
            values.push_back(
                    operation_index.empty()
                            ? value
                            : Text{inside(value, atom) + operation_index,
                                   atom});
        }
        if (!multiplexer.selects_pin()) {
            return values.front();
        }
        if (values.size() == 2) {
            const bool is_condition = owner_as<Comparator>(through_walls(
                                              *multiplexer.pin_index.source))
                                      != nullptr;
            return {"(if "
                            + (is_condition
                                       ? pin_index.text
                                       : inside(pin_index, addition) + " = 1")
                            + " then " + values[1].text + " else "
                            + values[0].text + ")",
                    atom};
        }
        std::string text = "(case " + pin_index.text + " is";
        for (std::size_t at = 0; at < values.size(); ++at) {
            text += std::string(at > 0 ? "," : "") + " when "
                    + std::to_string(at) + " => " + values[at].text;
        }
        return {text + ")", atom};
    }

    // a product by -1 is a negation, and is written as one
    static Text multiplied(const Computation &product,
                           const std::vector<Text> &operands) {
        if (operands.size() == 2) {
            for (std::size_t at = 0; at < 2; ++at) {
                const auto *constant = owner_as<Constant>(
                        through_walls(*product.operands[at].source));
                if (constant != nullptr && constant->type == DataType::real
                    && constant->value == -1.0f) {
                    return {"-" + inside(operands[1 - at], multiplication),
                            multiplication};
                }
            }
        }
        std::string text;
        for (std::size_t at = 0; at < operands.size(); ++at) {
            std::string factor = inside(operands[at], multiplication);
            if (at > 0 && factor.front() == '-') {
                factor = "(" + factor + ")";
            }
            text += (at > 0 ? " * " : "") + factor;
        }
        return {text, multiplication};
    }

    // a term that is a negation is subtracted
    static Text added(const std::vector<Text> &operands) {
        std::string text;
        for (std::size_t at = 0; at < operands.size(); ++at) {
            const std::string term = inside(operands[at], addition);
            if (at == 0) {
                text = term;
            } else if (term.front() == '-') {
                text += " - " + term.substr(1);
            } else {
                text += " + " + term;
            }
        }
        return {text, addition};
    }

    const Inference &inference_;
    const std::vector<Label> &names_;
    std::vector<std::string> body_;
    std::vector<std::string> writes_;
    std::vector<const Delay *> states_;
    std::vector<const Computation *> assigned_;
};

} // namespace

std::string Operation::program() const {
    // a pin left without a source, or a value that depends on itself, leaves
    // no expression to write, so what refuses the diagram stands in the
    // program's place
    Walk backward;
    backward.of(*this);
    if (!backward.refusals().empty()) {
        std::string refused;
        for (const Refusal &refusal : backward.refusals()) {
            const std::string line = "-- refused: " + refusal.what + "\n";
            if (refused.find(line) == std::string::npos) {
                refused += line;
            }
        }
        return refused;
    }
    Inference inference;
    inference.of(*this);
    return Program(*this, inference).text();
}

} // namespace csp::graph
