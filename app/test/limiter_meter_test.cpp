// limiter_meter_test.cpp — the master limiter's meter, off the chip
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
//   1. the whole-number logarithm gives, for every gain the limiter can
//      apply, the code the floating-point formula gives
//   2. the waits make sixty readings a second
//   3. the console is given the deepest of each three readings
//   4. a surface that asked is on the list until it is taken off, and the
//      others are not
//   5. a gain travels as three septets
//------------------------------------------------------------------------
#include <cmath>
#include <cstdio>
#include <numeric>
#include <vector>

#include "limiter_meter_core.hpp"

namespace {

int errors = 0;

void check(bool ok, const char *what) {
    if (!ok) {
        std::printf("FAIL: %s\n", what);
        errors++;
    } else {
        std::printf("ok: %s\n", what);
    }
}

// The formula the codes are defined by (docs/memory_map.md, DIAG_LIMITER).
int by_the_formula(uint32_t gain) {
    return static_cast<int>(std::lround(
            16.0
            * std::log2(static_cast<double>(limiter_meter::unity) / gain)));
}

} // namespace

int main() {
    using namespace limiter_meter;

    // 1. Every gain under unity, against the formula.
    uint32_t differing = 0;
    uint32_t first     = 0;
    for (uint32_t gain = 1; gain < unity; ++gain) {
        if (reduction_codes(gain) != by_the_formula(gain)) {
            first = differing++ == 0 ? gain : first;
        }
    }
    if (differing != 0) {
        std::printf("  %u gains differ, the first 0x%05x: %d against %d\n",
                    static_cast<unsigned>(differing),
                    static_cast<unsigned>(first), reduction_codes(first),
                    by_the_formula(first));
    }
    check(differing == 0, "every gain under unity has the formula's code");
    check(applied_gain(unity) == unity && applied_gain(0x7FFFF) == unity
                  && reduction_codes(unity) == 0,
          "unity and above are unity, no reduction");
    check(reduction_codes(0) == codes_silent, "no gain at all is 300 codes");
    check(reduction_codes(1) == 288, "a gain of one count is 288 codes");
    check(reduction_codes(unity / 2) == 16, "half the gain is 16 codes, 6 dB");
    check(applied_gain(0x80000 | (unity / 2)) == unity / 2,
          "the bits above the gain's nineteen are not read");

    // 2. The pace.
    const uint32_t round =
            std::accumulate(waits_ms.begin(), waits_ms.end(), uint32_t{0});
    check(round * 60 == 1000 * waits_ms.size(),
          "the waits make sixty readings a second");
    check(readings_a_column == 3, "and three of them a column of the console");

    // 3. The console's share.
    Deepest<3> column;
    std::vector<int> shown;
    for (const int codes : {0, 7, 2, 0, 0, 0, 5, 5, 9, 1}) {
        if (const auto deepest = column.take(codes)) {
            shown.push_back(*deepest);
        }
    }
    check(shown == std::vector<int>({7, 0, 9}),
          "the deepest of each three readings, and nothing in between");

    // 4. The list of the surfaces that asked.
    Listeners listeners;
    std::vector<int> listening;
    const auto listed = [&] {
        listening.clear();
        listeners.each([&](uint8_t source) {
            listening.push_back(source);
        });
        return listening;
    };
    check(listed().empty(), "nobody is sent the meter unasked");
    listeners.set(5, true);
    listeners.set(2, true);
    listeners.set(5, true);
    check(listed() == std::vector<int>({2, 5}),
          "those that asked are, once each");
    check(listeners.has(5) && !listeners.has(3), "and no other");
    listeners.set(5, false);
    listeners.set(7, false);
    check(listed() == std::vector<int>({2}),
          "one that is taken off is sent no more");
    listeners.set(40, true);
    check(listed() == std::vector<int>({2}),
          "a source past the list's end is not on it");

    // 5. The wire.
    check(septets(0) == std::array<uint8_t, 3>({0, 0, 0})
                  && septets(127) == std::array<uint8_t, 3>({0, 0, 127})
                  && septets(128) == std::array<uint8_t, 3>({0, 1, 0})
                  && septets(unity) == std::array<uint8_t, 3>({16, 0, 0})
                  && septets(unity - 1)
                             == std::array<uint8_t, 3>({15, 127, 127}),
          "a gain is three septets, the highest first");

    if (errors) {
        std::printf("\nlimiter meter: %d FAILED\n", errors);
        return 1;
    }
    std::printf("\nlimiter meter: ALL PASS\n");
    return 0;
}
