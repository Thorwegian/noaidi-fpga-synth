// ram_ledger_test.cpp — the ledger of the free RAM after each step of the start
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
//   1. the entries come back in the order they were recorded
//   2. what a step took is the free RAM before it less the free RAM after
//      it, and negative when the step gave some back
//   3. a full ledger keeps its entries and counts what it could not keep
//------------------------------------------------------------------------
#include <cstdio>
#include <cstring>

#include "ram_ledger_core.hpp"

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

} // namespace

int main() {
    ram_ledger::Ledger<3> ledger;
    check(ledger.entries().empty() && ledger.dropped() == 0,
          "a new ledger is empty");

    ledger.record("the system", 185007, 8386196);
    ledger.record("console", 178411, 8383512);
    const auto entries = ledger.entries();
    check(entries.size() == 2 && std::strcmp(entries[0].step, "the system") == 0
                  && std::strcmp(entries[1].step, "console") == 0
                  && entries[1].internal_free == 178411
                  && entries[1].external_free == 8383512,
          "the entries come back in the order they were recorded");

    const ram_ledger::Taken console = ram_ledger::taken(entries[0], entries[1]);
    check(console.internal == 6596 && console.external == 2684,
          "a step took the free RAM before it less the free RAM after it");

    const ram_ledger::Taken back = ram_ledger::taken({"before", 1000, 4614132},
                                                     {"after", 1200, 4614216});
    check(back.internal == -200 && back.external == -84,
          "a step that gave RAM back took a negative amount");

    ledger.record("storage", 172555, 8377944);
    ledger.record("one too many", 1, 1);
    ledger.record("two too many", 2, 2);
    check(ledger.entries().size() == 3
                  && std::strcmp(ledger.entries()[2].step, "storage") == 0
                  && ledger.entries()[2].internal_free == 172555,
          "a full ledger keeps the entries it has");
    check(ledger.dropped() == 2, "and counts the ones it could not keep");

    if (errors) {
        std::printf("\nram ledger: %d FAILED\n", errors);
        return 1;
    }
    std::printf("\nram ledger: ALL PASS\n");
    return 0;
}
