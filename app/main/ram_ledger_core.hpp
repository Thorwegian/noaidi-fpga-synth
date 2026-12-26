// ram_ledger_core.hpp — the free RAM after each step of the start
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// The firmware has two kinds of RAM, the chip's own and the PSRAM, and the
// first is the scarce one: tasks' stacks, FreeRTOS's objects, the Bluetooth
// controller and lwIP's connections can only come from it. The ledger keeps
// how much of each was free once a step of the start had ended, so the
// console can say what every step took (ram_ledger.hpp records, `mem start`
// prints). Tested on the host: app/test/ram_ledger_test.cpp.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace ram_ledger {

// The free RAM once a step of the start had ended.
struct Entry {
    const char *step; // a literal: the ledger keeps the pointer
    std::uint32_t internal_free;
    std::uint32_t external_free;
};

// What a step took: the free RAM before it less the free RAM after it.
// Negative when the step gave some back.
struct Taken {
    std::int32_t internal;
    std::int32_t external;
};

constexpr Taken taken(const Entry &before, const Entry &after) {
    return {static_cast<std::int32_t>(before.internal_free)
                    - static_cast<std::int32_t>(after.internal_free),
            static_cast<std::int32_t>(before.external_free)
                    - static_cast<std::int32_t>(after.external_free)};
}

// The entries in the order they were recorded. An entry with no room left
// is counted and not kept: the earlier steps stay as they were.
template <std::size_t Capacity>
class Ledger {
public:
    void record(const char *step, std::uint32_t internal_free,
                std::uint32_t external_free) {
        if (count_ == entries_.size()) {
            ++dropped_;
            return;
        }
        entries_[count_++] = {step, internal_free, external_free};
    }

    std::span<const Entry> entries() const {
        return std::span(entries_).first(count_);
    }

    std::size_t dropped() const {
        return dropped_;
    }

private:
    std::array<Entry, Capacity> entries_{};
    std::size_t count_   = 0;
    std::size_t dropped_ = 0;
};

} // namespace ram_ledger
