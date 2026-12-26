// ram_ledger.hpp — the free RAM after each step of the firmware's start
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// app_main() marks each step as it ends, and the console's `mem start`
// prints what each took (ram_ledger_core.hpp). A mark prints nothing and
// allocates nothing, so it may stand before the console is up.

#pragma once

#include <cstddef>
#include <span>

#include "ram_ledger_core.hpp"

namespace ram_ledger {

// The steps app_main() has: one mark each, and room to spare.
inline constexpr std::size_t capacity = 32;

// Record the free RAM now, under the name of the step that has just ended.
// `step` is a literal. Called from app_main() alone.
void mark(const char *step);

std::span<const Entry> entries();

// The marks made after the ledger was full.
std::size_t dropped();

} // namespace ram_ledger
