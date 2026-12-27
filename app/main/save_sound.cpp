// save_sound.cpp — a storage write's hold on the save sound
// (see save_sound.hpp)
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2

#include "save_sound.hpp"

#include <atomic>

#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"

namespace save_sound {

namespace {

std::atomic<bool> listening{false};
std::atomic<int> holds{0};

constexpr EventBits_t standing_bit = 1;

// Made at its first use, by whichever task comes first: a Hold can be
// taken before any init has run.
EventGroupHandle_t events() {
    static StaticEventGroup_t storage;
    static const EventGroupHandle_t group = xEventGroupCreateStatic(&storage);
    return group;
}

} // namespace

Hold::Hold() : sounding_(listening.load()) {
    if (sounding_) {
        holds.fetch_add(1);
        xEventGroupWaitBits(events(), standing_bit, pdFALSE, pdTRUE,
                            pdMS_TO_TICKS(wait_ms));
    }
}

Hold::~Hold() {
    if (sounding_) {
        holds.fetch_sub(1);
    }
}

void listen() {
    listening.store(true);
}

bool wanted() {
    return holds.load(std::memory_order_relaxed) > 0;
}

void stands(bool standing) {
    if (standing) {
        xEventGroupSetBits(events(), standing_bit);
    } else {
        xEventGroupClearBits(events(), standing_bit);
    }
}

} // namespace save_sound
