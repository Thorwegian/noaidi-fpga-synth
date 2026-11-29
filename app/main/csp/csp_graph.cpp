// csp_graph.cpp — the walk back from a sink
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2

#include "csp_graph.hpp"

#include <algorithm>

namespace csp::graph {

void Walk::from(const Sinks &sinks, int pin) {
    follow(sinks, pin);
    while (!delays_.empty()) {
        const Pending pending = delays_.front();
        delays_.pop_front();
        inside_ = pending.inside;
        follow(*pending.delay, Delay::input);
        steps_.push_back({Step::Kind::delay_write, pending.delay, Delay::input,
                          count()});
        inside_.clear();
    }
}

// How many there are of what the walk is at: the sizes of the modules it is
// inside, multiplied.
int Walk::count() const {
    int product = 1;
    for (const Node *module : inside_) {
        product *= module->size;
    }
    return product;
}

// To what a pin of this holder holds.
void Walk::follow(const Node &holder, int pin) {
    const Source &source = holder.pins[static_cast<std::size_t>(pin)];
    if (source.node == nullptr) {
        refusals_.push_back({Refusal::Kind::open_pin, &holder, pin});
        return;
    }
    if (source.select_node != nullptr) {
        if (!selects_.insert({&holder, pin}).second) {
            return;
        }
        // the select first, then every element it may pick
        visit({source.select_node, source.select_pin});
        visit({source.node, source.pin});
        steps_.push_back({Step::Kind::select, source.node, source.pin,
                          count() * holder.size});
        return;
    }
    // A module's own pin, seen from inside it, is no fat wire.
    const bool leaving = !inside_.empty() && inside_.back() == source.node;
    if (!leaving && source.node->size > 1 && source.node->size != holder.size) {
        refusals_.push_back({Refusal::Kind::width, &holder, pin});
        return;
    }
    visit(source);
}

void Walk::visit(const Source &source) {
    const Node &node = *source.node;
    if (dynamic_cast<const Module *>(&node) != nullptr) {
        if (!inside_.empty() && inside_.back() == &node) {
            // its sink, from inside: out to what is connected to it
            inside_.pop_back();
            follow(node, source.pin);
            inside_.push_back(&node);
        } else {
            // its source, from outside: in to what gives it
            inside_.push_back(&node);
            follow(node, source.pin);
            inside_.pop_back();
        }
        return;
    }
    if (dynamic_cast<const Parameters *>(&node) != nullptr) {
        if (parameters_.insert({&node, source.pin}).second) {
            steps_.push_back({Step::Kind::parameter, &node, source.pin,
                              count() * node.size});
        }
        return;
    }
    if (dynamic_cast<const Operation *>(&node) == nullptr) {
        refusals_.push_back({Refusal::Kind::not_a_source, &node, source.pin});
        return;
    }
    const auto [entry, fresh] = table_.try_emplace(&node, Mark::in_progress);
    if (!fresh) {
        if (entry->second == Mark::in_progress) {
            refusals_.push_back(
                    {Refusal::Kind::self_dependent, &node, source.pin});
        }
        return; // done: it is computed already
    }
    if (const Delay *delay = dynamic_cast<const Delay *>(&node)) {
        entry->second = Mark::done;
        steps_.push_back(
                {Step::Kind::delay_read, &node, Delay::output, count()});
        delays_.push_back({delay, inside_});
        return;
    }
    for (int pin = Operation::operand; pin < static_cast<int>(node.pins.size());
         ++pin) {
        follow(node, pin);
    }
    entry->second = Mark::done;
    if (dynamic_cast<const Constant *>(&node) != nullptr) {
        steps_.push_back({Step::Kind::constant, &node, Operation::output, 1});
    } else {
        steps_.push_back(
                {Step::Kind::operation, &node, Operation::output, count()});
    }
}


// ---- units and ranges ------------------------------------------------------

namespace {

// A pin and its id, for the group that must share one unit.
using Place = std::pair<const Node *, int>;

// Groups of pins that are one unit: a union by size, over the pins of the
// program.
struct Groups {
    std::vector<int> parent;
    std::vector<int> weight;

    int add() {
        parent.push_back(static_cast<int>(parent.size()));
        weight.push_back(1);
        return static_cast<int>(parent.size()) - 1;
    }
    int find(int at) {
        while (parent[static_cast<std::size_t>(at)] != at) {
            parent[static_cast<std::size_t>(at)] =
                    parent[static_cast<std::size_t>(
                            parent[static_cast<std::size_t>(at)])];
            at = parent[static_cast<std::size_t>(at)];
        }
        return at;
    }
    void join(int left, int right) {
        left  = find(left);
        right = find(right);
        if (left == right) {
            return;
        }
        if (weight[static_cast<std::size_t>(left)]
            < weight[static_cast<std::size_t>(right)]) {
            std::swap(left, right);
        }
        parent[static_cast<std::size_t>(right)] = left;
        weight[static_cast<std::size_t>(left)] +=
                weight[static_cast<std::size_t>(right)];
    }
};

Range added(const Range &left, const Range &right) {
    return {left.least + right.least, left.greatest + right.greatest};
}

Range multiplied(const Range &left, const Range &right) {
    const float corners[] = {
            left.least * right.least, left.least * right.greatest,
            left.greatest * right.least, left.greatest * right.greatest};
    Range product{corners[0], corners[0]};
    for (const float corner : corners) {
        product.least    = std::min(product.least, corner);
        product.greatest = std::max(product.greatest, corner);
    }
    return product;
}

Range absolute(const Range &of) {
    if (of.least >= 0.0f) {
        return of;
    }
    if (of.greatest <= 0.0f) {
        return {-of.greatest, -of.least};
    }
    return {0.0f, std::max(-of.least, of.greatest)};
}

} // namespace

void Inference::of(const Sinks &sinks) {
    // ---- the program: the sinks and every node they depend on
    std::vector<const Node *> nodes;
    std::set<const Node *> seen{&sinks};
    std::vector<const Node *> open{&sinks};
    while (!open.empty()) {
        const Node *node = open.back();
        open.pop_back();
        nodes.push_back(node);
        for (const Source &source : node->pins) {
            for (const Node *next : {source.node, source.select_node}) {
                if (next != nullptr && seen.insert(next).second) {
                    open.push_back(next);
                }
            }
        }
    }

    // ---- what is carried: the pins that carry one value share a group
    Groups groups;
    std::map<Place, int> ids;
    for (const Node *node : nodes) {
        for (int pin = 0; pin < static_cast<int>(node->pins.size()); ++pin) {
            ids[{node, pin}] = groups.add();
        }
    }
    const auto group = [&](const Node *node, int pin) {
        return groups.find(ids.at({node, pin}));
    };
    // A pin that holds a source carries that source's value: one thing
    // carried, one range.
    for (const Node *node : nodes) {
        for (int pin = 0; pin < static_cast<int>(node->pins.size()); ++pin) {
            const Source &source = node->pins[static_cast<std::size_t>(pin)];
            if (source.node != nullptr) {
                groups.join(ids.at({node, pin}),
                            ids.at({source.node, source.pin}));
            }
        }
    }
    // The components whose pins carry one value among themselves.
    for (const Node *node : nodes) {
        if (const auto *sum = dynamic_cast<const Sum *>(node)) {
            for (int pin = Operation::operand;
                 pin < static_cast<int>(sum->pins.size()); ++pin) {
                groups.join(ids.at({node, Sum::output}), ids.at({node, pin}));
            }
        }
        if (dynamic_cast<const Delay *>(node) != nullptr) {
            groups.join(ids.at({node, Delay::input}),
                        ids.at({node, Delay::output}));
        }
    }

    // ---- what is carried: what the components and the ends say
    std::vector<std::optional<Carried>> fixed(groups.parent.size());
    const auto say = [&](const Node *node, int pin, Carried carried) {
        const int root = group(node, pin);
        if (fixed[static_cast<std::size_t>(root)].has_value()) {
            if (*fixed[static_cast<std::size_t>(root)] != carried) {
                refusals_.push_back({Refusal::Kind::carries, node, pin});
            }
            return;
        }
        fixed[static_cast<std::size_t>(root)] = carried;
    };
    for (const Node *node : nodes) {
        if (dynamic_cast<const Constant *>(node) != nullptr) {
            say(node, Constant::output, Carried::control);
        } else if (dynamic_cast<const Product *>(node) != nullptr
                   || dynamic_cast<const AbsoluteValue *>(node) != nullptr) {
            for (int pin = 0; pin < static_cast<int>(node->pins.size());
                 ++pin) {
                say(node, pin, Carried::control);
            }
        } else if (dynamic_cast<const PhaseToControl *>(node) != nullptr) {
            say(node, PhaseToControl::input, Carried::integer);
            say(node, PhaseToControl::output, Carried::control);
        } else if (dynamic_cast<const Accumulator *>(node) != nullptr) {
            say(node, Accumulator::step, Carried::control);
            say(node, Accumulator::value, Carried::integer);
        } else if (const auto *parameters =
                           dynamic_cast<const Parameters *>(node)) {
            for (int pin = 0; pin < static_cast<int>(parameters->stated.size());
                 ++pin) {
                say(node, pin,
                    parameters->stated[static_cast<std::size_t>(pin)].carried);
            }
        } else if (const auto *sinks = dynamic_cast<const Sinks *>(node)) {
            for (int pin = 0; pin < static_cast<int>(sinks->stated.size());
                 ++pin) {
                say(node, pin,
                    sinks->stated[static_cast<std::size_t>(pin)].carried);
            }
        }
    }
    for (const Node *node : nodes) {
        for (int pin = 0; pin < static_cast<int>(node->pins.size()); ++pin) {
            const auto said = fixed[static_cast<std::size_t>(group(node, pin))];
            if (said.has_value()) {
                carried_[{node, pin}] = *said;
            }
        }
    }

    // ---- ranges: each a function of what feeds it, to a fixed point
    std::map<Place, Range> ranges;
    for (const Node *node : nodes) {
        if (dynamic_cast<const Delay *>(node) != nullptr) {
            // the chip's state is cleared when a program is loaded
            ranges[{node, Delay::output}] = Range{0.0f, 0.0f};
        }
        if (const auto *parameters = dynamic_cast<const Parameters *>(node)) {
            for (int pin = 0; pin < static_cast<int>(parameters->stated.size());
                 ++pin) {
                if (const auto &required =
                            parameters->stated[static_cast<std::size_t>(pin)]
                                    .required) {
                    ranges[{node, pin}] = {required->least, required->greatest};
                }
            }
        }
        if (const auto *sinks = dynamic_cast<const Sinks *>(node)) {
            for (int pin = 0; pin < static_cast<int>(sinks->stated.size());
                 ++pin) {
                if (const auto &limited =
                            sinks->stated[static_cast<std::size_t>(pin)]
                                    .limited) {
                    ranges[{node, pin}] = {limited->least, limited->greatest};
                }
            }
        }
    }
    const auto at = [&ranges](const Node *node,
                              int pin) -> std::optional<Range> {
        const auto found = ranges.find({node, pin});
        if (found == ranges.end()) {
            return std::nullopt;
        }
        return found->second;
    };
    // In place, round after round: a loop's range reaches itself once around
    // the loop each round, and a range that keeps growing is refused.
    constexpr int rounds = 200;
    bool settled         = false;
    for (int round = 0; round < rounds && !settled; ++round) {
        const std::map<Place, Range> before_round = ranges;
        for (const Node *node : nodes) {
            // a pin that holds a source carries that source's value
            for (int pin = 0; pin < static_cast<int>(node->pins.size());
                 ++pin) {
                const Source &source =
                        node->pins[static_cast<std::size_t>(pin)];
                if (source.node == nullptr) {
                    continue;
                }
                if (const auto held = at(source.node, source.pin)) {
                    ranges[{node, pin}] = *held;
                }
            }
            if (dynamic_cast<const PhaseToControl *>(node) != nullptr) {
                ranges[{node, PhaseToControl::output}] = Range{-1.0f, 1.0f};
            } else if (dynamic_cast<const Accumulator *>(node) != nullptr) {
                ranges[{node, Accumulator::value}] = Range{0.0f, 1.0f};
            } else if (dynamic_cast<const AbsoluteValue *>(node) != nullptr) {
                if (const auto of = at(node, AbsoluteValue::input)) {
                    ranges[{node, AbsoluteValue::output}] = absolute(*of);
                }
            } else if (dynamic_cast<const Constant *>(node) != nullptr) {
                const auto *constant = static_cast<const Constant *>(node);
                ranges[{node, Constant::output}] =
                        Range{constant->value, constant->value};
            } else if (dynamic_cast<const Sum *>(node) != nullptr
                       || dynamic_cast<const Product *>(node) != nullptr) {
                const bool sum = dynamic_cast<const Sum *>(node) != nullptr;
                std::optional<Range> all;
                for (int pin = Operation::operand;
                     pin < static_cast<int>(node->pins.size()); ++pin) {
                    const auto one = at(node, pin);
                    if (!one) {
                        all.reset();
                        break;
                    }
                    all = all ? (sum ? added(*all, *one)
                                     : multiplied(*all, *one))
                              : *one;
                }
                if (all) {
                    ranges[{node, Operation::output}] = *all;
                }
            } else if (dynamic_cast<const Delay *>(node) != nullptr) {
                if (const auto in = at(node, Delay::input)) {
                    ranges[{node, Delay::output}] = *in;
                }
            }
        }
        settled = ranges == before_round;
    }
    if (!settled) {
        // the places that were still moving are where the loop is
        int told = 0;
        for (const auto &[place, value] : ranges) {
            ranges_[place] = value;
            if (told == 8) {
                break;
            }
            refusals_.push_back({Refusal::Kind::range_never_settles,
                                 place.first, place.second});
            ++told;
        }
        return;
    }
    for (const auto &[place, value] : ranges) {
        ranges_[place] = value;
    }
}

std::optional<Carried> Inference::carried(const Node &node, int pin) const {
    const auto found = carried_.find({&node, pin});
    if (found == carried_.end()) {
        return std::nullopt;
    }
    return found->second;
}

std::optional<Range> Inference::range(const Node &node, int pin) const {
    const auto found = ranges_.find({&node, pin});
    if (found == ranges_.end()) {
        return std::nullopt;
    }
    return found->second;
}

} // namespace csp::graph
