// csp_graph.cpp — the walk back from a sink
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2

#include "csp_graph.hpp"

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
    if (!leaving && source.node->size > 1
        && source.node->size != holder.size) {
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
    for (int pin = Operation::operand;
         pin < static_cast<int>(node.pins.size()); ++pin) {
        follow(node, pin);
    }
    entry->second = Mark::done;
    if (dynamic_cast<const Constant *>(&node) != nullptr) {
        steps_.push_back(
                {Step::Kind::constant, &node, Operation::output, 1});
    } else {
        steps_.push_back(
                {Step::Kind::operation, &node, Operation::output, count()});
    }
}

} // namespace csp::graph
