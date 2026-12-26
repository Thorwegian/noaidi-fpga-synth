// ram_ledger.cpp — the free RAM after each step of the start (see ram_ledger.hpp)
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2

#include "ram_ledger.hpp"

#include <cstdint>

#include "esp_heap_caps.h"

namespace {

ram_ledger::Ledger<ram_ledger::capacity> ledger;

} // namespace

namespace ram_ledger {

void mark(const char *step) {
    ledger.record(step,
                  static_cast<std::uint32_t>(
                          heap_caps_get_free_size(MALLOC_CAP_INTERNAL)),
                  static_cast<std::uint32_t>(
                          heap_caps_get_free_size(MALLOC_CAP_SPIRAM)));
}

std::span<const Entry> entries() {
    return ledger.entries();
}

std::size_t dropped() {
    return ledger.dropped();
}

} // namespace ram_ledger
