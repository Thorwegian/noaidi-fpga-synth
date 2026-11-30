// csp_graph.cpp — the walk, and the bound it gives each value
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2

#include "csp/csp_graph.hpp"

#include <algorithm>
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

} // namespace

int bits(const Bound &bound, DataType type) {
    if (type == DataType::integer) {
        // an integer's bound is its highest value, so its codes are one more
        int need = 0;
        for (int codes = bound.max + 1; codes > 1; codes = (codes + 1) / 2) {
            ++need;
        }
        return need;
    }
    // a real's magnitude is inclusive, and it takes as many distinct values as
    // there are steps from zero up to it and back down
    int count = bound.is_signed ? 1 : 0;
    if (bound.step <= 0.0f) {
        return count;
    }
    const auto values =
            static_cast<std::uint64_t>(bound.magnitude / bound.step) + 1;
    for (auto rest = values - 1; rest > 0; rest >>= 1) {
        ++count;
    }
    return count;
}

std::string step_text(float step) {
    if (step <= 0.0f) {
        return "no step";
    }
    int places   = 0;
    float scaled = step;
    while (scaled < 1.0f) {
        scaled *= 2.0f;
        ++places;
    }
    char text[32];
    if (scaled == 1.0f) {
        std::snprintf(text, sizeof text, "2^-%d", places);
    } else {
        std::snprintf(text, sizeof text, "%.10f", static_cast<double>(step));
    }
    return text;
}

std::string to_text(const Bound &bound, DataType type) {
    char text[160];
    if (type == DataType::integer) {
        std::snprintf(text, sizeof text, "{max %d}", bound.max);
    } else {
        std::snprintf(text, sizeof text, "{magnitude %.4f, step %s, %s}",
                      static_cast<double>(bound.magnitude),
                      step_text(bound.step).c_str(),
                      bound.is_signed ? "signed" : "unsigned");
    }
    return text;
}

// ---- walking it -----------------------------------------------------------

void Walk::refuse(Refusal::Kind kind, const Node &node, int pin,
                  const std::string &what) {
    refusals_.push_back(Refusal{kind, &node, pin, what});
}

void Walk::from(const Node &node, int pin) {
    visit_pin(node, pin, node.size);
}

void Walk::visit_pin(const Node &node, int pin, int width) {
    if (pin < 0 || static_cast<std::size_t>(pin) >= node.pins.size()) {
        return;
    }
    const std::optional<Source> &held =
            node.pins[static_cast<std::size_t>(pin)];
    if (!held || held->node == nullptr) {
        refuse(Refusal::Kind::open_pin, node, pin, "a pin holds no source");
        return;
    }
    const int inner = held->node->size;
    if (inner != width && inner != 1 && width != 1) {
        refuse(Refusal::Kind::width, node, pin,
               "a wire of " + std::to_string(inner) + " onto "
                       + std::to_string(width));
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
        if (pin == State::output) {
            steps_.push_back(
                    Step{Step::Kind::state_read, &node, pin, node.size});
            done_.push_back(key);
            visit_pin(node, State::input, node.size);
            steps_.push_back(
                    Step{Step::Kind::state_write, &node, pin, node.size});
        } else {
            done_.push_back(key);
        }
        return;
    }

    if (dynamic_cast<const Parameter *>(&node) != nullptr
        || dynamic_cast<const Constant *>(&node) != nullptr) {
        steps_.push_back(Step{Step::Kind::parameter, &node, pin, node.size});
        done_.push_back(key);
        return;
    }

    on_the_way_.push_back(key);
    for (int at = Operation::input; at < static_cast<int>(node.pins.size());
         ++at) {
        visit_pin(node, at, node.size);
    }
    on_the_way_.pop_back();
    steps_.push_back(
            Step{Step::Kind::operation, &node, Operation::output, node.size});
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
    for (const std::optional<Source> &held : node.pins) {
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

void Inference::of(const Node &root) {
    nodes_.clear();
    keys_.clear();
    parent_.clear();
    types_.clear();
    bounds_.clear();
    carried_.clear();
    state_bounds_.clear();
    notes_.clear();

    collect(root);

    for (const Node *node : nodes_) {
        for (int pin = 0; pin < static_cast<int>(node->pins.size()); ++pin) {
            keys_.push_back(Key{node, pin});
            parent_.push_back(static_cast<int>(keys_.size()) - 1);
            types_.push_back(std::nullopt);
            bounds_.push_back(std::nullopt);
            carried_.push_back(std::nullopt);
            state_bounds_.push_back(std::nullopt);
        }
    }

    // ---- the data types: a multiplexer takes its index as an integer, a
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
            force_type(*node, Constant::output, constant->type);
        } else if (dynamic_cast<const State *>(node) != nullptr) {
            join_types(*node, State::input, *node, State::output);
        } else if (dynamic_cast<const Comparator *>(node) != nullptr) {
            join_types(*node, Operation::input, *node, Operation::input + 1);
            force_type(*node, Operation::output, DataType::integer);
        } else if (dynamic_cast<const Multiplexer *>(node) != nullptr) {
            force_type(*node, Multiplexer::select, DataType::integer);
            const int sources = static_cast<int>(node->pins.size()) - 2;
            for (int at = 0; at < sources; ++at) {
                join_types(*node, Operation::output, *node,
                           Multiplexer::source + at);
            }
        } else if (dynamic_cast<const Operation *>(node) != nullptr) {
            for (int pin = 0; pin < static_cast<int>(node->pins.size());
                 ++pin) {
                join_types(*node, Operation::output, *node, pin);
                force_type(*node, pin, DataType::real);
            }
        }
        for (int pin = 0; pin < static_cast<int>(node->pins.size()); ++pin) {
            const std::optional<Source> &held =
                    node->pins[static_cast<std::size_t>(pin)];
            if (held && held->node != nullptr) {
                join_types(*node, pin, *held->node, held->pin);
            }
        }
    }

    // ---- the bounds, and a state's own from its source with the state
    // unknown: that is what closes a loop instead of widening it
    derive_state_bounds();

    // what the first pass worked out was with the states unknown: it served to
    // give them their bounds, and it is not the answer for anything else
    std::fill(bounds_.begin(), bounds_.end(), std::nullopt);

    for (const Node *node : nodes_) {
        for (int pin = 0; pin < static_cast<int>(node->pins.size()); ++pin) {
            carry(*node, pin, true);
        }
    }

    // ---- the walk is done: every value it saw has a bound, or the diagram is
    // refused. A recognised form is the exception, since the form settles what
    // it takes part in and the constant itself needs no bound.
    for (std::size_t at = 0; at < keys_.size(); ++at) {
        if (bounds_[at]) {
            continue;
        }
        const Node &node     = *keys_[at].node;
        const auto *constant = dynamic_cast<const Constant *>(&node);
        if (constant != nullptr && !constant->stated) {
            continue;
        }
        note("the walk never settles a bound for a value the diagram uses");
        break;
    }
}

void Inference::derive_state_bounds() {
    for (const Node *node : nodes_) {
        if (dynamic_cast<const State *>(node) == nullptr) {
            continue;
        }
        state_bounds_[*index_of(*node, State::output)] =
                of_pin(*node, State::input, false);
    }
}

std::optional<Bound> Inference::of_pin(const Node &node, int pin,
                                       bool states_known) {
    const std::optional<std::size_t> at = index_of(node, pin);
    if (!at) {
        return std::nullopt;
    }
    if (bounds_[*at]) {
        return bounds_[*at];
    }

    // an integer's bound is a count, and its rules are its own
    const std::optional<DataType> kind = type(node, pin);
    if (kind && *kind == DataType::integer) {
        std::optional<Bound> counted;
        if (dynamic_cast<const State *>(&node) != nullptr) {
            if (pin == State::output) {
                counted = states_known ? state_bounds_[*at] : std::nullopt;
            } else if (const std::optional<Source> &held =
                               node.pins[static_cast<std::size_t>(pin)]) {
                if (held->node != nullptr) {
                    counted = of_pin(*held->node, held->pin, states_known);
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
                   constant != nullptr) {
            counted = constant->stated;
        } else if (dynamic_cast<const Comparator *>(&node) != nullptr) {
            counted      = Bound{};
            counted->max = 1; // the two values of a bit
        } else if (dynamic_cast<const Multiplexer *>(&node) != nullptr) {
            // its values are members of one set, so its max is theirs
            std::optional<int> one_max;
            bool mixed          = false;
            bool any            = false;
            const int pin_count = static_cast<int>(node.pins.size());
            for (int source = Multiplexer::source; source < pin_count;
                 ++source) {
                const std::optional<Source> &held =
                        node.pins[static_cast<std::size_t>(source)];
                if (!held || held->node == nullptr) {
                    continue;
                }
                const auto taken = of_pin(*held->node, held->pin, states_known);
                if (!taken) {
                    continue;
                }
                const std::optional<DataType> value_type =
                        type(*held->node, held->pin);
                if (value_type && *value_type != DataType::integer) {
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
            if (any && !mixed) {
                counted      = Bound{};
                counted->max = *one_max;
            }
        } else if (const std::optional<Source> &held =
                           node.pins[static_cast<std::size_t>(pin)]) {
            if (held->node != nullptr) {
                counted = of_pin(*held->node, held->pin, states_known);
            }
        }
        bounds_[*at] = counted;
        return counted;
    }

    std::optional<Bound> result;

    if (dynamic_cast<const State *>(&node) != nullptr) {
        if (pin == State::output) {
            result = states_known ? state_bounds_[*at] : std::nullopt;
        } else {
            const std::optional<Source> &held =
                    node.pins[static_cast<std::size_t>(pin)];
            if (held && held->node != nullptr) {
                result = of_pin(*held->node, held->pin, states_known);
            }
        }
    } else if (const auto *parameter = dynamic_cast<const Parameter *>(&node)) {
        if (pin < static_cast<int>(parameter->stated.size())) {
            const Bound &said =
                    parameter->stated[static_cast<std::size_t>(pin)].bound;
            if (said.step <= 0.0f
                || static_cast<unsigned long>(
                           static_cast<double>(said.magnitude)
                           / static_cast<double>(said.step))
                           < 1UL) {
                note("a stated bound admits one value, and a parameter states "
                     "a range");
            } else {
                result = said;
            }
        }
    } else if (const auto *constant = dynamic_cast<const Constant *>(&node)) {
        // 0, 1 and -1 are forms the compiler recognises and need no bound; any
        // other constant states its own
        result = constant->stated;
    } else if (dynamic_cast<const Operation *>(&node) != nullptr) {
        if (pin == Operation::output) {
            const int operands = static_cast<int>(node.pins.size()) - 1;
            std::vector<Bound> known;
            std::vector<float> constants; // the value of an operand that is one
            std::vector<bool> is_constant;
            int unknown = 0;
            const bool is_multiplexer =
                    dynamic_cast<const Multiplexer *>(&node) != nullptr;
            const int first = is_multiplexer
                                      ? static_cast<int>(Multiplexer::source)
                                      : static_cast<int>(Operation::input);
            const int count = is_multiplexer ? operands - 1 : operands;
            for (int at_operand = 0; at_operand < count; ++at_operand) {
                const int operand_pin = first + at_operand;
                const std::optional<Source> &held =
                        node.pins[static_cast<std::size_t>(operand_pin)];
                std::optional<Bound> bound;
                if (held && held->node != nullptr) {
                    bound = of_pin(*held->node, held->pin, states_known);
                }
                const auto *constant =
                        held && held->node != nullptr
                                ? dynamic_cast<const Constant *>(held->node)
                                : nullptr;
                is_constant.push_back(constant != nullptr);
                constants.push_back(constant != nullptr ? constant->value
                                                        : 0.0f);
                if (bound) {
                    known.push_back(*bound);
                } else if (constant == nullptr) {
                    ++unknown;
                }
            }

            const bool sum_like =
                    dynamic_cast<const Sum *>(&node) != nullptr
                    || dynamic_cast<const Minimum *>(&node) != nullptr
                    || dynamic_cast<const Maximum *>(&node) != nullptr
                    || dynamic_cast<const Multiplexer *>(&node) != nullptr;
            if (dynamic_cast<const Comparator *>(&node) != nullptr) {
                // whatever it compares, it gives one bit: 0 or 1
                Bound bit;
                bit.magnitude = 1.0f;
                bit.step      = 1.0f;
                bit.is_signed = false;
                result        = bit;
            } else if (sum_like) {
                // an unknown operand is dropped: the bound is what the known
                // ones give
                if (!known.empty()) {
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
                            const std::optional<Source> &held =
                                    node.pins[static_cast<std::size_t>(
                                            first + at_operand)];
                            const auto *negation =
                                    held && held->node != nullptr
                                            ? dynamic_cast<const Product *>(
                                                      held->node)
                                            : nullptr;
                            if (negation == nullptr) {
                                continue;
                            }
                            bool has_minus_one  = false;
                            bool other_unsigned = false;
                            for (int pin = 0;
                                 pin < static_cast<int>(negation->pins.size());
                                 ++pin) {
                                const std::optional<Source> &inner =
                                        negation->pins[static_cast<std::size_t>(
                                                pin)];
                                const auto *factor =
                                        inner && inner->node != nullptr
                                                ? dynamic_cast<
                                                          const Constant *>(
                                                          inner->node)
                                                : nullptr;
                                if (factor != nullptr
                                    && factor->value == -1.0f) {
                                    has_minus_one = true;
                                    continue;
                                }
                                if (inner && inner->node != nullptr) {
                                    const auto bound =
                                            of_pin(*inner->node, inner->pin,
                                                   states_known);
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
                // a product of a value and 0, 1 or -1 is not a product at
                // all: it is an annihilation, an identity or a negation, and
                // the compiler recognises each. Any other constant has no
                // bound yet, so a product with one stays unknown.
                bool annihilation = false;
                bool negation     = false;
                bool unrecognised = false;
                for (std::size_t at_operand = 0; at_operand < constants.size();
                     ++at_operand) {
                    if (!is_constant[at_operand]) {
                        continue;
                    }
                    const float value = constants[at_operand];
                    if (value == 0.0f) {
                        annihilation = true;
                    } else if (value == -1.0f) {
                        negation = true;
                    } else if (value != 1.0f) {
                        unrecognised = true;
                    }
                }
                if (annihilation) {
                    Bound bound;
                    bound.magnitude = 0.0f;
                    bound.step      = 1.0f;
                    bound.is_signed = negation;
                    for (const Bound &operand : known) {
                        bound.step *= operand.step;
                        bound.is_signed = bound.is_signed || operand.is_signed;
                    }
                    result = bound;
                } else if (unknown == 0 && !unrecognised && !known.empty()) {
                    Bound bound;
                    float magnitude = 1.0f;
                    float step      = 1.0f;
                    bool any_signed = negation;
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
            const std::optional<Source> &held =
                    node.pins[static_cast<std::size_t>(pin)];
            if (held && held->node != nullptr) {
                result = of_pin(*held->node, held->pin, states_known);
            }
        }
    } else {
        const std::optional<Source> &held =
                node.pins[static_cast<std::size_t>(pin)];
        if (held && held->node != nullptr) {
            result = of_pin(*held->node, held->pin, states_known);
        }
    }

    bounds_[*at] = result;
    return result;
}

void Inference::carry(const Node &node, int pin, bool states_known) {
    const std::optional<std::size_t> at = index_of(node, pin);
    if (!at) {
        return;
    }
    if (!bounds_[*at]) {
        bounds_[*at] = of_pin(node, pin, states_known);
    }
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

} // namespace csp::graph
