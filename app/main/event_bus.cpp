// event_bus.cpp — tiny publish/subscribe fan-out for inter-task events
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// See event_bus.h for the design rationale.

#include "event_bus.h"

#include <algorithm>
#include <array>

namespace {

// A subscriber's queue in each taken place; the free ones hold none.
std::array<QueueHandle_t, EVENT_BUS_MAX_SUBSCRIBERS> subscribers{};

} // namespace

void event_bus_init(void) {
    subscribers.fill(nullptr);
}

int event_bus_subscribe(QueueHandle_t queue) {
    const auto free_place = std::ranges::find(subscribers, nullptr);
    if (free_place == subscribers.end()) {
        return -1;
    }
    *free_place = queue;
    return static_cast<int>(free_place - subscribers.begin());
}

void event_bus_publish(const evt_t *evt) {
    for (const QueueHandle_t queue : subscribers) {
        if (queue != nullptr) {
            xQueueSend(queue, evt, 0); // full queue: the event is dropped
        }
    }
}
