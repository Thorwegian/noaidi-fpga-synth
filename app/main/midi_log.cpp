// midi_log.cpp — console monitor task for MIDI events
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// Subscribes to the event bus with its own queue and runs a single
// event loop that decodes MIDI messages and prints them. This is the
// only place MIDI traffic is printed: the RX task never blocks on the
// console, and if the console cannot keep up, events are dropped here
// instead of stalling the MIDI input.

#include "midi_log.h"

#include <cinttypes>
#include <cstdio>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#include "event_bus.h"
#include "task_priority.h"

namespace {

constexpr char tag[] = "midi_log";

constexpr int queue_length = 64;
constexpr int task_stack   = 2048;

QueueHandle_t queue = nullptr;

// The source closes the line, after the fields, so a reader of the fields
// (the lab's scripts) is not moved by it.
const char *source_name(uint8_t source) {
    if (source >= MIDI_SOURCE_WEBSOCKET
        && source <= MIDI_SOURCE_WEBSOCKET_LAST) {
        return "websocket";
    }
    switch (source) {
    case MIDI_SOURCE_DIN1:
        return "din1";
    case MIDI_SOURCE_DIN2:
        return "din2";
    case MIDI_SOURCE_USB:
        return "usb";
    case MIDI_SOURCE_BLE:
        return "ble";
    default:
        return "firmware";
    }
}

void log_midi_event(const midi_message_t &message, uint8_t source) {
    const int type    = message.status & 0xF0;
    const int channel = (message.status & 0x0F) + 1;
    const char *from  = source_name(source);

    switch (type) {
    case 0x80:
        std::printf("note_off  ch=%2d note=%3d vel=%3d  %s\n", channel,
                    message.data[0], message.data[1], from);
        break;
    case 0x90:
        std::printf("note_on   ch=%2d note=%3d vel=%3d  %s\n", channel,
                    message.data[0], message.data[1], from);
        break;
    case 0xA0:
        std::printf("poly_at   ch=%2d note=%3d val=%3d  %s\n", channel,
                    message.data[0], message.data[1], from);
        break;
    case 0xB0:
        std::printf("cc        ch=%2d num=%3d val=%3d  %s\n", channel,
                    message.data[0], message.data[1], from);
        break;
    case 0xC0:
        std::printf("program   ch=%2d num=%3d  %s\n", channel, message.data[0],
                    from);
        break;
    case 0xD0:
        std::printf("ch_at     ch=%2d val=%3d  %s\n", channel, message.data[0],
                    from);
        break;
    case 0xE0:
        std::printf("pitch     ch=%2d val=%5d  %s\n", channel,
                    (message.data[1] << 7) | message.data[0], from);
        break;
    default:
        std::printf("unknown   status=0x%02X  %s\n", message.status, from);
        break;
    }
}

void midi_log_task(void *) {
    evt_t evt;
    int64_t busy_since = esp_timer_get_time();

    while (true) {
        if (xQueueReceive(queue, &evt, portMAX_DELAY) != pdTRUE) {
            continue;
        }

        // Single-core guard: under a MIDI flood this queue never
        // empties, so the receive above never blocks and this printf
        // loop (priority 4) starves IDLE → task watchdog. If we have
        // run this long without blocking, yield a tick; the event bus
        // drops the excess for us.
        const int64_t now = esp_timer_get_time();
        if (now - busy_since > 2000) {
            vTaskDelay(1);
            busy_since = esp_timer_get_time();
        } else if (uxQueueMessagesWaiting(queue) == 0) {
            busy_since = now; // queue drained — next receive blocks
        }

        switch (evt.kind) {
        case EVT_MIDI:
            log_midi_event(evt.midi, evt.source);
            break;
        case EVT_SYNC:
            std::printf("sync      the state goes out, asked for by  %s\n",
                        source_name(evt.source));
            break;
        default:
            ESP_LOGW(tag, "unknown event kind %d", evt.kind);
            break;
        }
    }
}

} // namespace

void midi_log_init(void) {
    queue = xQueueCreate(queue_length, sizeof(evt_t));
    if (queue == nullptr) {
        ESP_LOGE(tag, "Failed to create event queue");
        return;
    }

    const int subscriber = event_bus_subscribe(queue);
    if (subscriber < 0) {
        ESP_LOGE(tag, "No free subscriber slot on event bus");
        return;
    }

    if (xTaskCreatePinnedToCore(midi_log_task, "midi_log", task_stack, nullptr,
                                TASK_PRIORITY_MIDI_LOG, nullptr, 0)
        != pdPASS) {
        ESP_LOGE(tag, "Failed to create task");
        return;
    }

    ESP_LOGI(tag, "Subscribed to event bus (id %d)", subscriber);
}
