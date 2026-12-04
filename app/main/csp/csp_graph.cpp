// csp_graph.cpp — the walk, and the bound it gives each value
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2

#include "csp/csp_graph.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>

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

// A multiplexer's index with nothing wired to it: there is nothing to select
// that way, so it is no open pin and it carries no value.
bool is_index_left_out(const Node &node, int pin) {
    const auto *multiplexer = dynamic_cast<const Multiplexer *>(&node);
    if (multiplexer == nullptr) {
        return false;
    }
    return (pin == Multiplexer::node_index && !multiplexer->selects_node())
           || (pin == Multiplexer::pin_index && !multiplexer->selects_pin());
}

// The state being closed, read where it is or through a card's pin.
bool is_the_state(const PinRef &pin, const State *cut) {
    const PinRef value = through_cards(pin);
    return cut != nullptr && value.node == cut && value.pin == State::source;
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
    int count = bound.is_signed ? 1 : 0;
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

std::string to_text(const Bound &bound, DataType type) {
    char text[160];
    if (type == DataType::natural) {
        std::snprintf(text, sizeof text, "{max %d}", bound.max);
    } else {
        std::snprintf(text, sizeof text, "{magnitude %.4f, step %s, %s}",
                      static_cast<double>(bound.magnitude),
                      step_text(bound.step).c_str(),
                      bound.is_signed ? "signed" : "unsigned");
    }
    return text;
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
    bound.is_signed = value < 0.0f;
    return bound;
}

bool is_card(const Node &node) {
    return dynamic_cast<const Parameter *>(&node) == nullptr
           && dynamic_cast<const State *>(&node) == nullptr
           && dynamic_cast<const Constant *>(&node) == nullptr
           && dynamic_cast<const Operation *>(&node) == nullptr;
}

PinRef through_cards(PinRef held) {
    while (held.node != nullptr && is_card(*held.node)) {
        const std::optional<PinRef> &behind =
                held.node->pins[static_cast<std::size_t>(held.pin)];
        if (!behind || behind->node == nullptr) {
            break;
        }
        held.node = behind->node;
        held.pin  = behind->pin;
    }
    return held;
}

// ---- walking it -----------------------------------------------------------

void Walk::refuse(Refusal::Kind kind, const Node &node, int pin,
                  const std::string &what) {
    refusals_.push_back(Refusal{kind, &node, pin, what});
}

void Walk::from(const Node &node, int pin) {
    visit_pin(node, pin);
}

void Walk::visit_pin(const Node &node, int pin) {
    if (pin < 0 || static_cast<std::size_t>(pin) >= node.pins.size()) {
        return;
    }
    const std::optional<PinRef> &held =
            node.pins[static_cast<std::size_t>(pin)];
    if (!held || held->node == nullptr) {
        refuse(Refusal::Kind::open_pin, node, pin,
               "a sink pin points at no source");
        return;
    }
    visit(*held->node, held->pin);
}

void Walk::visit(const Node &node, int pin) {
    const Key key{&node, pin};
    if (std::find(done_.begin(), done_.end(), key) != done_.end()) {
        return; // computed once
    }
    if (std::find(on_the_way_.begin(), on_the_way_.end(), key)
        != on_the_way_.end()) {
        refuse(Refusal::Kind::self_dependent, node, pin,
               "a value that depends on itself with no state between");
        return;
    }

    if (dynamic_cast<const State *>(&node) != nullptr) {
        if (pin == State::source) {
            steps_.push_back(Step{Step::Kind::state_read, &node, pin});
            done_.push_back(key);
            visit_pin(node, State::sink);
            steps_.push_back(Step{Step::Kind::state_write, &node, pin});
        } else {
            done_.push_back(key);
        }
        return;
    }

    if (dynamic_cast<const Parameter *>(&node) != nullptr
        || dynamic_cast<const Constant *>(&node) != nullptr) {
        steps_.push_back(Step{Step::Kind::parameter, &node, pin});
        done_.push_back(key);
        return;
    }

    if (is_card(node)) {
        // a card's pin is the pin it is wired to, and is no step of its own
        on_the_way_.push_back(key);
        visit_pin(node, pin);
        on_the_way_.pop_back();
        return;
    }

    on_the_way_.push_back(key);
    for (int at = Operation::sink; at < static_cast<int>(node.pins.size());
         ++at) {
        if (is_index_left_out(node, at)) {
            continue;
        }
        visit_pin(node, at);
    }
    on_the_way_.pop_back();
    steps_.push_back(Step{Step::Kind::operation, &node, Operation::source});
    done_.push_back(key);
}

// ---- the bound each value gets --------------------------------------------

void Inference::note(const std::string &what) {
    notes_.push_back(what);
}

void Inference::collect(const Node &node) {
    if (std::find(nodes_.begin(), nodes_.end(), &node) != nodes_.end()) {
        return;
    }
    nodes_.push_back(&node);
    for (const std::optional<PinRef> &held : node.pins) {
        if (held && held->node != nullptr) {
            collect(*held->node);
        }
    }
}

std::optional<std::size_t> Inference::index_of(const Node &node,
                                               int pin) const {
    for (std::size_t at = 0; at < keys_.size(); ++at) {
        if (keys_[at].node == &node && keys_[at].pin == pin) {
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

void Inference::join_types(const Node &a, int pin_a, const Node &b, int pin_b) {
    const std::optional<std::size_t> ia = index_of(a, pin_a);
    const std::optional<std::size_t> ib = index_of(b, pin_b);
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

void Inference::force_type(const Node &node, int pin, DataType type) {
    const std::optional<std::size_t> at = index_of(node, pin);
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

std::vector<const Node *> CspGraph::sinks() const {
    std::vector<const Node *> out;
    for (const Node *node : nodes_) {
        if (dynamic_cast<const Parameter *>(node) == nullptr) {
            continue;
        }
        for (const std::optional<PinRef> &held : node->pins) {
            if (held && held->node != nullptr) {
                out.push_back(node);
                break;
            }
        }
    }
    return out;
}

void Inference::of(const CspGraph &graph) {
    nodes_.clear();
    keys_.clear();
    parent_.clear();
    types_.clear();
    bounds_.clear();
    state_bounds_.clear();
    settled_.clear();
    settling_.clear();
    notes_.clear();

    for (const Node *sink : graph.sinks()) {
        collect(*sink);
    }

    for (const Node *node : nodes_) {
        for (int pin = 0; pin < static_cast<int>(node->pins.size()); ++pin) {
            keys_.push_back(Key{node, pin});
            parent_.push_back(static_cast<int>(keys_.size()) - 1);
            types_.push_back(std::nullopt);
            bounds_.push_back(std::nullopt);
            state_bounds_.push_back(std::nullopt);
            settled_.push_back(false);
        }
    }

    // ---- the data types: a multiplexer takes its indices as naturals, a
    // comparator takes two of one type, and a connection carries one type
    for (const Node *node : nodes_) {
        if (const auto *parameter = dynamic_cast<const Parameter *>(node)) {
            for (int pin = 0; pin < static_cast<int>(parameter->stated.size());
                 ++pin) {
                force_type(
                        *node, pin,
                        parameter->stated[static_cast<std::size_t>(pin)].type);
            }
        } else if (const auto *constant =
                           dynamic_cast<const Constant *>(node)) {
            force_type(*node, Constant::source, constant->type);
        } else if (dynamic_cast<const State *>(node) != nullptr) {
            join_types(*node, State::sink, *node, State::source);
        } else if (dynamic_cast<const Comparator *>(node) != nullptr) {
            join_types(*node, Operation::sink, *node, Operation::sink + 1);
            force_type(*node, Operation::source, DataType::natural);
        } else if (const auto *multiplexer =
                           dynamic_cast<const Multiplexer *>(node)) {
            force_type(*node, Multiplexer::node_index, DataType::natural);
            force_type(*node, Multiplexer::pin_index, DataType::natural);
            for (int at = 0; at < multiplexer->value_count(); ++at) {
                join_types(*node, Operation::source, *node,
                           Multiplexer::value + at);
            }
        } else if (dynamic_cast<const Operation *>(node) != nullptr) {
            for (int pin = 0; pin < static_cast<int>(node->pins.size());
                 ++pin) {
                join_types(*node, Operation::source, *node, pin);
                force_type(*node, pin, DataType::real);
            }
        }
        for (int pin = 0; pin < static_cast<int>(node->pins.size()); ++pin) {
            const std::optional<PinRef> &held =
                    node->pins[static_cast<std::size_t>(pin)];
            if (held && held->node != nullptr) {
                join_types(*node, pin, *held->node, held->pin);
            }
        }
    }

    // ---- the bounds, and a state's own from its sink with the state's own term
    // left out: that is what closes a loop instead of widening it
    derive_state_bounds();

    // what the closing worked out was with a state left out of its own sink: it
    // gave the states their bounds, and it is not the answer for anything else
    std::fill(bounds_.begin(), bounds_.end(), std::nullopt);

    for (const Node *node : nodes_) {
        for (int pin = 0; pin < static_cast<int>(node->pins.size()); ++pin) {
            carry(*node, pin);
        }
    }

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
        if (bounds_[at] || is_index_left_out(*keys_[at].node, keys_[at].pin)) {
            continue;
        }
        note("the walk never settles a bound for a value the diagram uses");
        break;
    }
}

void Inference::derive_state_bounds() {
    for (const Node *node : nodes_) {
        if (const auto *state = dynamic_cast<const State *>(node)) {
            settle(*state);
        }
    }
}

// A state's bound is the bound of its source with its own term left out. The
// source may read another state, which is settled first: a cycle of states has
// no first one, and is refused.
void Inference::settle(const State &state) {
    const std::optional<std::size_t> at = index_of(state, State::source);
    if (!at || settled_[*at]) {
        return;
    }
    if (std::find(settling_.begin(), settling_.end(), &state)
        != settling_.end()) {
        note("a cycle of states: each one's smallest change waits on another's "
             "step");
        settled_[*at] = true;
        return;
    }
    settling_.push_back(&state);
    std::vector<std::optional<Bound>> cache(keys_.size());
    const std::optional<PinRef> &written = state.pins[State::sink];
    const std::optional<Bound> closed =
            written && written->node != nullptr
                    ? of_pin(*written->node, written->pin, &state, cache)
                    : std::nullopt;
    settling_.pop_back();
    state_bounds_[*at] = closed;
    settled_[*at]      = true;
}

// The state's own term, and only it: the state itself, or its negation, which
// is one of the forms the compiler recognises. A card's pin is the pin it is
// wired to, so the term is the state's own through a card as well.
bool Inference::is_cut_term(const PinRef &pin, const State *cut) const {
    if (is_the_state(pin, cut)) {
        return true;
    }
    const auto *product =
            dynamic_cast<const Product *>(through_cards(pin).node);
    if (cut == nullptr || product == nullptr) {
        return false;
    }
    bool has_cut       = false;
    bool has_minus_one = false;
    for (int pin = Operation::sink;
         pin < static_cast<int>(product->pins.size()); ++pin) {
        const std::optional<PinRef> &held =
                product->pins[static_cast<std::size_t>(pin)];
        if (!held || held->node == nullptr) {
            return false;
        }
        if (is_the_state(*held, cut)) {
            has_cut = true;
            continue;
        }
        const auto *constant =
                dynamic_cast<const Constant *>(through_cards(*held).node);
        if (constant != nullptr && constant->value == -1.0f) {
            has_minus_one = true;
            continue;
        }
        return false;
    }
    return has_cut && has_minus_one;
}

std::optional<Bound>
Inference::of_pin(const Node &node, int pin, const State *cut,
                  std::vector<std::optional<Bound>> &cache) {
    const std::optional<std::size_t> at = index_of(node, pin);
    if (!at) {
        return std::nullopt;
    }
    if (cache[*at]) {
        return cache[*at];
    }

    // a natural's bound is a count, and its rules are its own
    const std::optional<DataType> kind = type(node, pin);
    if (kind && *kind == DataType::natural) {
        std::optional<Bound> counted;
        if (dynamic_cast<const State *>(&node) != nullptr) {
            if (&node != cut) {
                settle(static_cast<const State &>(node));
                const std::optional<std::size_t> source =
                        index_of(node, State::source);
                if (source) {
                    counted = state_bounds_[*source];
                }
            }
        } else if (const auto *parameter =
                           dynamic_cast<const Parameter *>(&node)) {
            if (pin < static_cast<int>(parameter->stated.size())) {
                const Bound &said =
                        parameter->stated[static_cast<std::size_t>(pin)].bound;
                if (said.max < 1) {
                    note("a stated bound admits one value, and a parameter "
                         "states a range");
                } else {
                    counted = said;
                }
            }
        } else if (const auto *constant = dynamic_cast<const Constant *>(&node);
                   constant != nullptr && pin == Constant::source) {
            counted = constant->bound();
        } else if (dynamic_cast<const Comparator *>(&node) != nullptr
                   && pin == Operation::source) {
            counted      = Bound{};
            counted->max = 1; // the two values of a bit
        } else if (dynamic_cast<const Multiplexer *>(&node) != nullptr
                   && pin == Operation::source) {
            // its values are members of one set, so its max is theirs
            std::optional<int> one_max;
            bool mixed          = false;
            bool any            = false;
            bool unknown_source = false;
            const int pin_count = static_cast<int>(node.pins.size());
            for (int source = Multiplexer::value; source < pin_count;
                 ++source) {
                const std::optional<PinRef> &held =
                        node.pins[static_cast<std::size_t>(source)];
                if (!held || held->node == nullptr) {
                    continue;
                }
                if (is_the_state(*held, cut)) {
                    continue; // a state that keeps its value adds no member
                }
                const auto taken = of_pin(*held->node, held->pin, cut, cache);
                if (!taken) {
                    unknown_source = true;
                    continue;
                }
                const std::optional<DataType> value_type =
                        type(*held->node, held->pin);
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
        } else if (const std::optional<PinRef> &held =
                           node.pins[static_cast<std::size_t>(pin)]) {
            if (held->node != nullptr) {
                counted = of_pin(*held->node, held->pin, cut, cache);
            }
        }
        cache[*at] = counted;
        return counted;
    }

    std::optional<Bound> result;

    if (dynamic_cast<const State *>(&node) != nullptr) {
        // a location answers for itself at any of its pins: what is written into it
        // is the bound of the pin its sink points at
        if (&node != cut) {
            settle(static_cast<const State &>(node));
            const std::optional<std::size_t> source =
                    index_of(node, State::source);
            if (source) {
                result = state_bounds_[*source];
            }
        }
    } else if (const auto *parameter = dynamic_cast<const Parameter *>(&node)) {
        if (pin < static_cast<int>(parameter->stated.size())) {
            const Bound &said =
                    parameter->stated[static_cast<std::size_t>(pin)].bound;
            if (said.step <= 0.0f
                || static_cast<double>(said.magnitude)
                                   / static_cast<double>(said.step)
                           < 2.0) {
                note("a stated bound admits one value, and a parameter states "
                     "a range");
            } else {
                result = said;
            }
        }
    } else if (const auto *constant = dynamic_cast<const Constant *>(&node)) {
        result = constant->bound();
    } else if (dynamic_cast<const Operation *>(&node) != nullptr) {
        if (pin == Operation::source) {
            const int operands = static_cast<int>(node.pins.size()) - 1;
            std::vector<Bound> known;
            int unknown             = 0;
            const auto *multiplexer = dynamic_cast<const Multiplexer *>(&node);
            const int first         = multiplexer != nullptr
                                              ? static_cast<int>(Multiplexer::value)
                                              : static_cast<int>(Operation::sink);
            const int count         = multiplexer != nullptr
                                              ? multiplexer->value_count()
                                              : operands;
            for (int at_operand = 0; at_operand < count; ++at_operand) {
                const int operand_pin = first + at_operand;
                const std::optional<PinRef> &held =
                        node.pins[static_cast<std::size_t>(operand_pin)];
                // the state being closed is the one value a change does not
                // read: it is what the change is added to, and its own term is
                // left out of its smallest change. A multiplexer that keeps
                // the state's value changes nothing either
                if (dynamic_cast<const Sum *>(&node) != nullptr && held
                    && is_cut_term(*held, cut)) {
                    continue;
                }
                if (multiplexer != nullptr && held
                    && is_the_state(*held, cut)) {
                    continue;
                }
                std::optional<Bound> bound;
                if (held && held->node != nullptr) {
                    bound = of_pin(*held->node, held->pin, cut, cache);
                }
                if (bound) {
                    known.push_back(*bound);
                } else {
                    ++unknown;
                }
            }

            const bool sum_like =
                    dynamic_cast<const Sum *>(&node) != nullptr
                    || dynamic_cast<const Minimum *>(&node) != nullptr
                    || dynamic_cast<const Maximum *>(&node) != nullptr
                    || multiplexer != nullptr;
            if (dynamic_cast<const Comparator *>(&node) != nullptr) {
                // whatever it compares, it gives one bit: 0 or 1
                Bound bit;
                bit.magnitude = 1.0f;
                bit.step      = 1.0f;
                bit.is_signed = false;
                result        = bit;
            } else if (sum_like) {
                // a computation is not approximated by the operands it happens
                // to know: an unknown operand leaves the bound unknown
                if (!known.empty() && unknown == 0) {
                    Bound bound;
                    const bool is_sum =
                            dynamic_cast<const Sum *>(&node) != nullptr;
                    const bool is_min =
                            dynamic_cast<const Minimum *>(&node) != nullptr;
                    const bool is_max =
                            dynamic_cast<const Maximum *>(&node) != nullptr;
                    if (is_sum) {
                        float largest          = 0.0f;
                        float added            = 0.0f;
                        bool any_signed        = false;
                        bool any_negative_side = false;
                        float step             = known.front().step;
                        for (const Bound &operand : known) {
                            added += operand.magnitude;
                            largest    = std::max(largest, operand.magnitude);
                            step       = finer(step, operand.step);
                            any_signed = any_signed || operand.is_signed;
                        }
                        // an operand that is a negation of an unsigned value cannot
                        // be positive, so nothing is added on that side of zero
                        for (int at_operand = 0; at_operand < count;
                             ++at_operand) {
                            const std::optional<PinRef> &held =
                                    node.pins[static_cast<std::size_t>(
                                            first + at_operand)];
                            if (held && is_cut_term(*held, cut)) {
                                continue;
                            }
                            const auto *negation =
                                    held && held->node != nullptr
                                            ? dynamic_cast<const Product *>(
                                                      through_cards(*held).node)
                                            : nullptr;
                            if (negation == nullptr) {
                                continue;
                            }
                            bool has_minus_one  = false;
                            bool other_unsigned = false;
                            for (int pin = 0;
                                 pin < static_cast<int>(negation->pins.size());
                                 ++pin) {
                                const std::optional<PinRef> &inner =
                                        negation->pins[static_cast<std::size_t>(
                                                pin)];
                                const auto *factor =
                                        inner && inner->node != nullptr
                                                ? dynamic_cast<
                                                          const Constant *>(
                                                          through_cards(*inner)
                                                                  .node)
                                                : nullptr;
                                if (factor != nullptr
                                    && factor->value == -1.0f) {
                                    has_minus_one = true;
                                    continue;
                                }
                                if (inner && inner->node != nullptr) {
                                    const auto bound =
                                            of_pin(*inner->node, inner->pin,
                                                   cut, cache);
                                    other_unsigned = bound && !bound->is_signed;
                                }
                            }
                            any_negative_side =
                                    any_negative_side
                                    || (has_minus_one && other_unsigned);
                        }
                        bound.magnitude = any_negative_side ? largest : added;
                        bound.step      = step;
                        bound.is_signed = any_signed;
                    } else if (is_min || is_max) {
                        bool all_unsigned = true;
                        float largest     = 0.0f;
                        float smallest    = known.front().magnitude;
                        float step        = known.front().step;
                        bool any_signed   = false;
                        for (const Bound &operand : known) {
                            largest    = std::max(largest, operand.magnitude);
                            smallest   = std::min(smallest, operand.magnitude);
                            step       = finer(step, operand.step);
                            any_signed = any_signed || operand.is_signed;
                            all_unsigned = all_unsigned && !operand.is_signed;
                        }
                        bound.magnitude =
                                (is_min && all_unsigned) ? smallest : largest;
                        bound.step      = step;
                        bound.is_signed = any_signed;
                    } else {
                        // a multiplexer: the largest magnitude and the finest step
                        float largest   = 0.0f;
                        float step      = known.front().step;
                        bool any_signed = false;
                        for (const Bound &operand : known) {
                            largest    = std::max(largest, operand.magnitude);
                            step       = finer(step, operand.step);
                            any_signed = any_signed || operand.is_signed;
                        }
                        bound.magnitude = largest;
                        bound.step      = step;
                        bound.is_signed = any_signed;
                    }
                    result = bound;
                }
            } else if (dynamic_cast<const AbsoluteValue *>(&node) != nullptr) {
                if (unknown == 0 && !known.empty()) {
                    Bound bound     = known.front();
                    bound.is_signed = false;
                    result          = bound;
                }
            } else {
                // a product by zero is zero even where another factor has no
                // bound; every other product needs all of its factors
                bool annihilation = false;
                for (const Bound &operand : known) {
                    annihilation = annihilation || operand.magnitude == 0.0f;
                }
                if (annihilation) {
                    Bound bound;
                    bound.magnitude = 0.0f;
                    bound.step      = 1.0f;
                    bound.is_signed = false;
                    result          = bound;
                } else if (unknown == 0 && !known.empty()) {
                    Bound bound;
                    float magnitude = 1.0f;
                    float step      = 1.0f;
                    bool any_signed = false;
                    for (const Bound &operand : known) {
                        magnitude *= operand.magnitude;
                        step *= operand.step;
                        any_signed = any_signed || operand.is_signed;
                    }
                    bound.magnitude = magnitude;
                    bound.step      = step;
                    bound.is_signed = any_signed;
                    result          = bound;
                }
            }
        } else {
            const std::optional<PinRef> &held =
                    node.pins[static_cast<std::size_t>(pin)];
            if (held && held->node != nullptr) {
                result = of_pin(*held->node, held->pin, cut, cache);
            }
        }
    } else {
        const std::optional<PinRef> &held =
                node.pins[static_cast<std::size_t>(pin)];
        if (held && held->node != nullptr) {
            result = of_pin(*held->node, held->pin, cut, cache);
        }
    }

    cache[*at] = result;
    return result;
}

void Inference::carry(const Node &node, int pin) {
    const std::optional<std::size_t> at = index_of(node, pin);
    if (!at) {
        return;
    }
    if (!bounds_[*at]) {
        bounds_[*at] = of_pin(node, pin, nullptr, bounds_);
    }
}

void Inference::check_magnitudes() {
    // a sink pin answers for the location it is on, and the value written into
    // it is the bound of the pin it points at
    for (const Node *node : nodes_) {
        for (int pin = 0; pin < static_cast<int>(node->pins.size()); ++pin) {
            const std::optional<PinRef> &held =
                    node->pins[static_cast<std::size_t>(pin)];
            if (!held || held->node == nullptr) {
                continue; // a source pin has nothing written into it
            }
            const std::optional<Bound> received = bound(*held->node, held->pin);
            const std::optional<Bound> room     = bound(*node, pin);
            if (!received || !room) {
                continue;
            }
            const std::optional<DataType> kind = type(*node, pin);
            const DataType location_type       = kind ? *kind : DataType::real;
            const bool wider = location_type == DataType::natural
                                       ? received->max > room->max
                                       : received->magnitude > room->magnitude;
            if (wider && held->overflow == Overflow::refuse) {
                note("a value does not fit the location it is written into: "
                     + to_text(*received, location_type) + " against "
                     + to_text(*room, location_type));
            }
        }
    }
}

// How many of each value there are. A parameter states its count and a constant
// is one; a pin that is wired has the count of what it is wired to, which is a
// card's pin as much as a computation's operand; a state has the count of what
// is written into it; a computation has the count of its operands, and a
// multiplexer that selects a node the count of its index, since each node that
// reads selects for itself. One feeds many, so a count only rises, and the walk
// repeats until none does.
void Inference::infer_counts() {
    counts_.assign(keys_.size(), 1);
    bool moved = true;
    while (moved) {
        moved = false;
        for (std::size_t at = 0; at < keys_.size(); ++at) {
            const Node &node = *keys_[at].node;
            const int pin    = keys_[at].pin;
            const std::optional<PinRef> &held =
                    node.pins[static_cast<std::size_t>(pin)];
            int counted = 1;
            if (const auto *parameter =
                        dynamic_cast<const Parameter *>(&node)) {
                counted = parameter->size;
            } else if (held && held->node != nullptr) {
                counted = count(*held->node, held->pin);
            } else if (dynamic_cast<const State *>(&node) != nullptr) {
                counted = count(node, State::sink);
            } else if (dynamic_cast<const Operation *>(&node) != nullptr
                       && pin == Operation::source) {
                const auto *multiplexer =
                        dynamic_cast<const Multiplexer *>(&node);
                const bool selects_node =
                        multiplexer != nullptr && multiplexer->selects_node();
                for (int operand = Operation::sink;
                     operand < static_cast<int>(node.pins.size()); ++operand) {
                    if (selects_node && operand >= Multiplexer::value) {
                        continue; // what it selects from, not what selects
                    }
                    counted = std::max(counted, count(node, operand));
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
// different counts need a multiplexer between them to say which node.
void Inference::check_selections() {
    for (const Node *node : nodes_) {
        const auto *multiplexer = dynamic_cast<const Multiplexer *>(node);
        const bool selects_node =
                multiplexer != nullptr && multiplexer->selects_node();
        std::vector<int> selected_among; // each count is judged once
        for (int pin = 0; pin < static_cast<int>(node->pins.size()); ++pin) {
            const std::optional<PinRef> &held =
                    node->pins[static_cast<std::size_t>(pin)];
            if (!held || held->node == nullptr) {
                continue;
            }
            const int feeding = count(*held->node, held->pin);
            if (selects_node && pin >= Multiplexer::value) {
                if (std::find(selected_among.begin(), selected_among.end(),
                              feeding)
                    == selected_among.end()) {
                    selected_among.push_back(feeding);
                    check_index(*multiplexer, Multiplexer::node_index, feeding);
                }
                continue;
            }
            // how many the pin's own node is: a parameter states it and a
            // computation has its result's. A state and a card's pin take
            // what arrives, so nothing can disagree there
            int reading = feeding;
            if (const auto *parameter = dynamic_cast<const Parameter *>(node)) {
                reading = parameter->size;
            } else if (dynamic_cast<const Operation *>(node) != nullptr) {
                reading = count(*node, Operation::source);
            }
            if (feeding != reading && feeding != 1) {
                note("two stacks of different counts are wired together, and "
                     "no multiplexer says which node: "
                     + std::to_string(feeding) + " into "
                     + std::to_string(reading));
            }
        }
        if (multiplexer == nullptr) {
            continue;
        }
        if (multiplexer->selects_pin()) {
            check_index(*multiplexer, Multiplexer::pin_index,
                        multiplexer->value_count());
        } else if (multiplexer->value_count() > 1) {
            note("a multiplexer of several pins has no index to say which");
        }
    }
}

void Inference::check_index(const Multiplexer &multiplexer, int pin,
                            int among) {
    const PinRef &held = *multiplexer.pins[static_cast<std::size_t>(pin)];
    const std::optional<DataType> kind = type(*held.node, held.pin);
    const std::optional<Bound> index   = bound(*held.node, held.pin);
    if (!kind || *kind != DataType::natural || !index) {
        return; // what is wrong with it is another refusal's to say
    }
    if (index->max != among - 1) {
        note("a multiplexer's index is not one of what it selects among: its "
             "max is "
             + std::to_string(index->max) + " and there are "
             + std::to_string(among));
    }
}

// A value is never carried with a step finer than the finest step of what reads
// it: a reader rounds it to that step anyway, so the finer bits would be
// computed and thrown away. The magnitude and the sign are untouched, and a
// location's step is its own.
void Inference::coarsen_steps() {
    // a value at (node, pin) is read by every pin that holds it. A card's pin
    // is wiring and reads nothing: what holds it reads the value behind it
    std::vector<std::vector<std::size_t>> readers(keys_.size());
    for (std::size_t at = 0; at < keys_.size(); ++at) {
        const Node &node = *keys_[at].node;
        const std::optional<PinRef> &held =
                node.pins[static_cast<std::size_t>(keys_[at].pin)];
        if (!held || held->node == nullptr || is_card(node)) {
            continue;
        }
        const PinRef read                     = through_cards(*held);
        const std::optional<std::size_t> from = index_of(*read.node, read.pin);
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
            const Node &node = *keys_[at].node;
            // a location states its own step, and a constant its own value
            if (dynamic_cast<const Parameter *>(&node) != nullptr
                || dynamic_cast<const Constant *>(&node) != nullptr) {
                continue;
            }
            if (dynamic_cast<const State *>(&node) != nullptr
                && keys_[at].pin == State::source) {
                continue;
            }
            float finest = 0.0f;
            for (std::size_t reader : readers[at]) {
                const float step = reading_step(*keys_[reader].node,
                                                keys_[reader].pin, carried);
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
        // a wire is an equality, so the pins that hold the value carry it too
        for (std::size_t reader : readers[at]) {
            if (dynamic_cast<const Parameter *>(keys_[reader].node)
                != nullptr) {
                continue; // a sink states its own bound
            }
            if (bounds_[reader]) {
                bounds_[reader]->step = carried[at];
            }
        }
    }

    // a card's pin is the pin it is wired to, and carries what that pin does
    for (std::size_t at = 0; at < keys_.size(); ++at) {
        const Node &node = *keys_[at].node;
        if (!is_card(node) || !bounds_[at]) {
            continue;
        }
        const PinRef read = through_cards(PinRef{&node, keys_[at].pin});
        const std::optional<std::size_t> from = index_of(*read.node, read.pin);
        if (from && bounds_[*from]) {
            bounds_[at]->step = bounds_[*from]->step;
        }
    }
}

// The step at which a reader holds its operands: a computation at the step of
// its own result, a state at its own step, a sink at the step it states. A
// comparison is held at no step, and so are a multiplexer's indices.
float Inference::reading_step(const Node &node, int pin,
                              const std::vector<float> &carried) const {
    if (dynamic_cast<const Parameter *>(&node) != nullptr) {
        const std::optional<std::size_t> at = index_of(node, pin);
        return at && bounds_[*at] ? bounds_[*at]->step : 0.0f;
    }
    if (dynamic_cast<const Constant *>(&node) != nullptr
        || dynamic_cast<const Comparator *>(&node) != nullptr) {
        return 0.0f;
    }
    if (dynamic_cast<const Multiplexer *>(&node) != nullptr
        && (pin == Multiplexer::node_index || pin == Multiplexer::pin_index)) {
        return 0.0f;
    }
    if (dynamic_cast<const State *>(&node) != nullptr) {
        const std::optional<std::size_t> at = index_of(node, State::source);
        return at ? carried[*at] : 0.0f;
    }
    const std::optional<std::size_t> at = index_of(node, Operation::source);
    return at ? carried[*at] : 0.0f;
}

std::optional<Bound> Inference::bound(const Node &node, int pin) const {
    const std::optional<std::size_t> at = index_of(node, pin);
    if (!at) {
        return std::nullopt;
    }
    return bounds_[*at];
}

std::optional<DataType> Inference::type(const Node &node, int pin) const {
    const std::optional<std::size_t> at = index_of(node, pin);
    if (!at) {
        return std::nullopt;
    }
    std::size_t root = *at;
    while (parent_[root] != static_cast<int>(root)) {
        root = static_cast<std::size_t>(parent_[root]);
    }
    return types_[root];
}

int Inference::count(const Node &node, int pin) const {
    const std::optional<std::size_t> at = index_of(node, pin);
    return at ? counts_[*at] : 1;
}

} // namespace csp::graph
