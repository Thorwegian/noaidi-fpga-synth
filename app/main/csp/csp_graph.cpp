// csp_graph.cpp — the walk, and what it anchors
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2

#include "csp/csp_graph.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace csp::graph {

namespace {

constexpr float kUnbounded = 1.0e9f;

Range unbounded() {
    return Range{-kUnbounded, kUnbounded};
}

Range intersect(const Range &a, const Range &b) {
    return Range{std::max(a.least, b.least), std::min(a.greatest, b.greatest)};
}

bool same(const Range &a, const Range &b) {
    return a.least == b.least && a.greatest == b.greatest;
}

Range clamp_narrow(const Range &r) {
    return Range{std::max(r.least, -kUnbounded),
                 std::min(r.greatest, kUnbounded)};
}

} // namespace

std::string to_text(const Range &range) {
    char text[96];
    std::snprintf(text, sizeof text, "[%g, %g]",
                  static_cast<double>(range.least),
                  static_cast<double>(range.greatest));
    return text;
}

// ---- the walk -------------------------------------------------------------

void Walk::refuse(Refusal::Kind kind, const Node &node, int pin,
                  const std::string &what) {
    refusals_.push_back(Refusal{kind, &node, pin, what});
}

void Walk::from(const Node &node, int pin) {
    const std::optional<Source> &held =
            node.pins[static_cast<std::size_t>(pin)];
    const Key target{held && held->node ? held->node : &node,
                     held ? held->pin : pin};
    const bool already =
            std::find(done_.begin(), done_.end(), target) != done_.end();
    visit_pin(node, pin, node.size);
    if (!already && dynamic_cast<const Partials *>(&node) != nullptr) {
        steps_.push_back(Step{Step::Kind::partial, &node, pin, node.size});
    }
}

void Walk::visit_pin(const Node &node, int pin, int width) {
    if (pin < 0 || static_cast<std::size_t>(pin) >= node.pins.size()) {
        return;
    }
    const std::optional<Source> &held =
            node.pins[static_cast<std::size_t>(pin)];
    if (!held) {
        refuse(Refusal::Kind::open_pin, node, pin, "a pin holds no source");
        return;
    }
    const Source &source = *held;
    if (source.node == nullptr) {
        refuse(Refusal::Kind::not_a_source, node, pin,
               "a source names no node");
        return;
    }
    // a fat wire runs element for element, and a still one reaches every
    // element; anything else is a width the diagram cannot wire
    const int inner = source.node->size;
    if (inner != width && inner != 1 && width != 1) {
        refuse(Refusal::Kind::width, node, pin,
               "a wire of " + std::to_string(inner) + " onto "
                       + std::to_string(width));
        return;
    }
    visit(*source.node, source.pin, width);
}

void Walk::visit(const Node &node, int pin, int width) {
    (void) width;
    const Key key{&node, pin};
    if (std::find(done_.begin(), done_.end(), key) != done_.end()) {
        return; // already computed: it does not need computing again
    }
    if (std::find(on_the_way_.begin(), on_the_way_.end(), key)
        != on_the_way_.end()) {
        refuse(Refusal::Kind::self_dependent, node, pin,
               "a value that depends on itself with no state between");
        return;
    }

    // a state is cut in two: what it gives this pass exists when the walk
    // starts, and what it is given is followed afterwards
    if (const auto *state = dynamic_cast<const State *>(&node)) {
        if (pin == State::output) {
            // what it gives this pass, and then what the pass gives it
            steps_.push_back(
                    Step{Step::Kind::state_read, &node, pin, node.size});
            done_.push_back(key);
            visit_pin(node, State::input, node.size);
            steps_.push_back(
                    Step{Step::Kind::state_write, &node, pin, node.size});
            return;
        }
        if (pin == State::input) {
            done_.push_back(key);
            return;
        }
        (void) state;
    }

    if (dynamic_cast<const Parameters *>(&node) != nullptr) {
        steps_.push_back(Step{Step::Kind::parameter, &node, pin, node.size});
        done_.push_back(key);
        return;
    }
    if (dynamic_cast<const Partials *>(&node) != nullptr) {
        steps_.push_back(Step{Step::Kind::partial, &node, pin, node.size});
        done_.push_back(key);
        return;
    }
    if (dynamic_cast<const Constant *>(&node) != nullptr) {
        steps_.push_back(Step{Step::Kind::operation, &node, pin, node.size});
        done_.push_back(key);
        return;
    }

    if (dynamic_cast<const Module *>(&node) != nullptr) {
        // wiring: the walk passes through it
        visit_pin(node, pin, node.size);
        done_.push_back(key);
        return;
    }

    const auto *operation = dynamic_cast<const Operation *>(&node);
    if (operation == nullptr) {
        refuse(Refusal::Kind::not_a_source, node, pin,
               "a node that gives nothing");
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

// ---- the inference --------------------------------------------------------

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

void Inference::join_types(const Node &a, int pin_a, const Node &b, int pin_b) {
    const std::optional<std::size_t> ia = index_of(a, pin_a);
    const std::optional<std::size_t> ib = index_of(b, pin_b);
    if (!ia || !ib) {
        return;
    }
    auto root = [this](std::size_t at) {
        while (parent_[at] != static_cast<int>(at)) {
            parent_[at] = parent_[static_cast<std::size_t>(parent_[at])];
            at          = static_cast<std::size_t>(parent_[at]);
        }
        return at;
    };
    const std::size_t ra = root(*ia);
    const std::size_t rb = root(*ib);
    if (ra == rb) {
        return;
    }
    if (types_[ra] && types_[rb] && *types_[ra] != *types_[rb]) {
        refusals_.push_back(
                Refusal{Refusal::Kind::joined_types, &a, pin_a,
                        "two pins joined that carry different data types"});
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
    std::size_t root = *at;
    while (parent_[root] != static_cast<int>(root)) {
        root = static_cast<std::size_t>(parent_[root]);
    }
    if (types_[root] && *types_[root] != type) {
        refusals_.push_back(Refusal{Refusal::Kind::joined_types, &node, pin,
                                    "a pin that carries another data type"});
        return;
    }
    types_[root] = type;
}

void Inference::set(const Node &node, int pin, const Range &range) {
    if (const std::optional<std::size_t> at = index_of(node, pin)) {
        ranges_[*at] = clamp_narrow(range);
    }
}

void Inference::cut(const Node &node, int pin, const Range &range) {
    const std::optional<std::size_t> at = index_of(node, pin);
    if (!at) {
        return;
    }
    ranges_[*at] =
            clamp_narrow(intersect(ranges_[*at].value_or(unbounded()), range));
}

void Inference::of(const Partials &partials) {
    nodes_.clear();
    keys_.clear();
    parent_.clear();
    types_.clear();
    ranges_.clear();
    refusals_.clear();

    collect(partials);

    for (const Node *node : nodes_) {
        for (int pin = 0; pin < static_cast<int>(node->pins.size()); ++pin) {
            keys_.push_back(Key{node, pin});
            parent_.push_back(static_cast<int>(keys_.size()) - 1);
            types_.push_back(std::nullopt);
            ranges_.push_back(std::nullopt);
        }
    }

    // ---- what each node says about the data types of its pins
    for (const Node *node : nodes_) {
        if (const auto *parameters = dynamic_cast<const Parameters *>(node)) {
            for (int pin = 0; pin < static_cast<int>(parameters->stated.size());
                 ++pin) {
                force_type(
                        *node, pin,
                        parameters->stated[static_cast<std::size_t>(pin)].type);
            }
        } else if (const auto *sinks = dynamic_cast<const Partials *>(node)) {
            for (int pin = 0; pin < static_cast<int>(sinks->stated.size());
                 ++pin) {
                force_type(*node, pin,
                           sinks->stated[static_cast<std::size_t>(pin)].type);
            }
        } else if (const auto *constant =
                           dynamic_cast<const Constant *>(node)) {
            force_type(*node, Constant::output, constant->type);
        } else if (dynamic_cast<const State *>(node) != nullptr) {
            join_types(*node, State::input, *node, State::output);
        } else if (dynamic_cast<const Comparison *>(node) != nullptr) {
            const int operands = static_cast<int>(node->pins.size()) - 1;
            for (int at = 1; at < operands; ++at) {
                join_types(*node, Operation::input, *node,
                           Operation::input + at);
            }
            force_type(*node, Operation::output, DataType::integer);
        } else if (dynamic_cast<const Mux *>(node) != nullptr) {
            force_type(*node, Mux::select, DataType::integer);
            const int sinks = static_cast<int>(node->pins.size()) - 2;
            for (int at = 0; at < sinks; ++at) {
                join_types(*node, Operation::output, *node, Mux::sink + at);
            }
        } else if (dynamic_cast<const Operation *>(node) != nullptr) {
            // sum, product, minimum, maximum and absolute value are reals,
            // and an integer is not arithmetic
            for (int pin = 0; pin < static_cast<int>(node->pins.size());
                 ++pin) {
                join_types(*node, Operation::output, *node, pin);
                force_type(*node, pin, DataType::real);
            }
        }
    }

    // a connection joins two pins, and they carry one type
    for (const Node *node : nodes_) {
        for (int pin = 0; pin < static_cast<int>(node->pins.size()); ++pin) {
            const std::optional<Source> &held =
                    node->pins[static_cast<std::size_t>(pin)];
            if (held && held->node != nullptr) {
                join_types(*node, pin, *held->node, held->pin);
            }
        }
    }

    // ---- what each place states, before the walk anchors anything
    for (const Node *node : nodes_) {
        if (const auto *parameters = dynamic_cast<const Parameters *>(node)) {
            for (int pin = 0; pin < static_cast<int>(parameters->stated.size());
                 ++pin) {
                const auto &stated =
                        parameters->stated[static_cast<std::size_t>(pin)];
                if (stated.type == DataType::real) {
                    set(*node, pin, stated.requirement.range);
                }
            }
        } else if (const auto *sinks = dynamic_cast<const Partials *>(node)) {
            for (int pin = 0; pin < static_cast<int>(sinks->stated.size());
                 ++pin) {
                set(*node, pin,
                    sinks->stated[static_cast<std::size_t>(pin)].permitted);
            }
        } else if (const auto *constant =
                           dynamic_cast<const Constant *>(node)) {
            set(*node, Constant::output,
                Range{constant->value, constant->value});
        } else if (dynamic_cast<const Comparison *>(node) != nullptr) {
            set(*node, Operation::output, Range{0.0f, 1.0f});
        } else if (dynamic_cast<const Mux *>(node) != nullptr) {
            set(*node, Mux::select,
                Range{0.0f, static_cast<float>(node->pins.size() - 3)});
        } else if (const auto *state = dynamic_cast<const State *>(node)) {
            if (state->kind == State::Kind::wrap) {
                // a turn: normalized, and nothing above it constrains it
                set(*node, State::output, Range{0.0f, 1.0f});
                set(*node, State::input, Range{0.0f, 1.0f});
            }
        }
    }

    // ---- and then the bounds, in both directions, until they stop moving
    for (int round = 0; round < 64; ++round) {
        if (!one_round()) {
            break;
        }
    }
}

bool Inference::one_round() {
    bool moved  = false;
    auto before = ranges_;

    for (const Node *node : nodes_) {
        const int pin_count = static_cast<int>(node->pins.size());

        // a producer must fit every pin that holds it
        for (int pin = 0; pin < pin_count; ++pin) {
            const std::optional<std::size_t> at = index_of(*node, pin);
            if (!at || !ranges_[*at]) {
                continue;
            }
            const std::optional<Source> &held =
                    node->pins[static_cast<std::size_t>(pin)];
            if (!held || held->node == nullptr) {
                continue;
            }
            cut(*held->node, held->pin, *ranges_[*at]);
            if (dynamic_cast<const Module *>(node) != nullptr) {
                // a module's pin is a wire, so what it holds is what it is
                if (const auto inner = range(*held->node, held->pin)) {
                    cut(*node, pin, *inner);
                }
            }
        }

        // and a wire's pin sees what its source can give: that is the other
        // walk, and without it a pin only knows what it must fit
        if (dynamic_cast<const Operation *>(node) != nullptr
            || dynamic_cast<const Module *>(node) != nullptr) {
            for (int pin = 0; pin < pin_count; ++pin) {
                const std::optional<Source> &held =
                        node->pins[static_cast<std::size_t>(pin)];
                if (!held || held->node == nullptr) {
                    continue;
                }
                if (const auto given = range(*held->node, held->pin)) {
                    cut(*node, pin, *given);
                }
            }
        }

        const auto *operation = dynamic_cast<const Operation *>(node);
        if (operation == nullptr) {
            if (dynamic_cast<const State *>(node) != nullptr) {
                // one place, one bound: the pass's input is what the place
                // stores, and its output is what the place gives
                if (const auto in = range(*node, State::input)) {
                    cut(*node, State::output, *in);
                }
                if (const auto out = range(*node, State::output)) {
                    cut(*node, State::input, *out);
                }
            }
            continue;
        }

        const int operands = pin_count - 1;
        std::vector<Range> in;
        bool all = true;
        for (int at = 0; at < operands; ++at) {
            const std::optional<Range> r = range(*node, Operation::input + at);
            if (!r) {
                all = false;
                break;
            }
            in.push_back(*r);
        }

        // forward: what the computation can give, from what it is given
        if (all) {
            Range out = unbounded();
            if (dynamic_cast<const Sum *>(node) != nullptr) {
                float least    = 0.0f;
                float greatest = 0.0f;
                for (const Range &r : in) {
                    least += r.least;
                    greatest += r.greatest;
                }
                out = Range{least, greatest};
            } else if (dynamic_cast<const Product *>(node) != nullptr) {
                float least    = in.front().least;
                float greatest = in.front().greatest;
                for (std::size_t at = 1; at < in.size(); ++at) {
                    const float a[4] = {least * in[at].least,
                                        least * in[at].greatest,
                                        greatest * in[at].least,
                                        greatest * in[at].greatest};
                    least            = std::min({a[0], a[1], a[2], a[3]});
                    greatest         = std::max({a[0], a[1], a[2], a[3]});
                }
                out = Range{least, greatest};
            } else if (dynamic_cast<const Minimum *>(node) != nullptr) {
                float least    = unbounded().greatest;
                float greatest = unbounded().greatest;
                for (const Range &r : in) {
                    least    = std::min(least, r.least);
                    greatest = std::min(greatest, r.greatest);
                }
                out = Range{least, greatest};
            } else if (dynamic_cast<const Maximum *>(node) != nullptr) {
                float least    = -unbounded().greatest;
                float greatest = -unbounded().greatest;
                for (const Range &r : in) {
                    least    = std::max(least, r.least);
                    greatest = std::max(greatest, r.greatest);
                }
                out = Range{least, greatest};
            } else if (dynamic_cast<const AbsoluteValue *>(node) != nullptr) {
                const Range &r = in.front();
                if (r.least >= 0.0f) {
                    out = r;
                } else if (r.greatest <= 0.0f) {
                    out = Range{-r.greatest, -r.least};
                } else {
                    out = Range{0.0f, std::max(-r.least, r.greatest)};
                }
            } else if (dynamic_cast<const Comparison *>(node) != nullptr) {
                out = Range{0.0f, 1.0f};
            } else if (dynamic_cast<const Mux *>(node) != nullptr) {
                float least    = unbounded().greatest;
                float greatest = -unbounded().greatest;
                for (int pin = Mux::sink; pin < pin_count; ++pin) {
                    if (const auto r = range(*node, pin)) {
                        least    = std::min(least, r->least);
                        greatest = std::max(greatest, r->greatest);
                    }
                }
                if (least <= greatest) {
                    out = Range{least, greatest};
                }
            }
            cut(*node, Operation::output, out);
        }

        // backward: what the computation needs, from what is asked of it
        const std::optional<Range> asked = range(*node, Operation::output);
        if (asked) {
            if (dynamic_cast<const Sum *>(node) != nullptr) {
                for (int at = 0; at < operands; ++at) {
                    float others_least    = 0.0f;
                    float others_greatest = 0.0f;
                    for (int other = 0; other < operands; ++other) {
                        if (other == at) {
                            continue;
                        }
                        const std::optional<Range> r =
                                range(*node, Operation::input + other);
                        if (!r) {
                            others_least    = -unbounded().greatest;
                            others_greatest = unbounded().greatest;
                            break;
                        }
                        others_least += r->least;
                        others_greatest += r->greatest;
                    }
                    cut(*node, Operation::input + at,
                        Range{asked->least - others_greatest,
                              asked->greatest - others_least});
                }
            } else if (dynamic_cast<const Product *>(node) != nullptr) {
                // only a product by a stated number can be undone
                for (int at = 0; at < operands; ++at) {
                    float scale = 1.0f;
                    bool known  = true;
                    for (int other = 0; other < operands; ++other) {
                        if (other == at) {
                            continue;
                        }
                        const std::optional<Range> r =
                                range(*node, Operation::input + other);
                        if (!r || r->least != r->greatest || r->least == 0.0f) {
                            known = false;
                            break;
                        }
                        scale *= r->least;
                    }
                    if (!known) {
                        continue;
                    }
                    if (scale > 0.0f) {
                        cut(*node, Operation::input + at,
                            Range{asked->least / scale,
                                  asked->greatest / scale});
                    } else {
                        cut(*node, Operation::input + at,
                            Range{asked->greatest / scale,
                                  asked->least / scale});
                    }
                }
            }
        }
    }

    for (std::size_t at = 0; at < ranges_.size(); ++at) {
        const std::optional<Range> a = before[at];
        const std::optional<Range> b = ranges_[at];
        if (static_cast<bool>(a) != static_cast<bool>(b)
            || (a && !same(*a, *b))) {
            moved = true;
            break;
        }
    }
    return moved;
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

std::optional<Range> Inference::range(const Node &node, int pin) const {
    const std::optional<std::size_t> at = index_of(node, pin);
    if (!at) {
        return std::nullopt;
    }
    return ranges_[*at];
}

} // namespace csp::graph
