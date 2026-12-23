// midi_log.c — console monitor task for MIDI events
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

#include <inttypes.h>
#include <stdio.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#include "event_bus.h"

#define MIDI_LOG_QUEUE_LEN  64
#define MIDI_LOG_TASK_STACK 2048
#define MIDI_LOG_TASK_PRIO  4

static QueueHandle_t s_queue;
static int s_sub_id = -1;

// The source closes the line, after the fields, so a reader of the fields
// (the lab's scripts) is not moved by it.
static const char *source_name(uint8_t source) {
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

static void log_midi_event(const midi_message_t *m, uint8_t source) {
    uint8_t type     = m->status & 0xF0;
    uint8_t ch       = (m->status & 0x0F) + 1;
    const char *from = source_name(source);

    switch (type) {
    case 0x80:
        printf("note_off  ch=%2d note=%3d vel=%3d  %s\n", ch, m->data[0],
               m->data[1], from);
        break;
    case 0x90:
        printf("note_on   ch=%2d note=%3d vel=%3d  %s\n", ch, m->data[0],
               m->data[1], from);
        break;
    case 0xA0:
        printf("poly_at   ch=%2d note=%3d val=%3d  %s\n", ch, m->data[0],
               m->data[1], from);
        break;
    case 0xB0:
        printf("cc        ch=%2d num=%3d val=%3d  %s\n", ch, m->data[0],
               m->data[1], from);
        break;
    case 0xC0:
        printf("program   ch=%2d num=%3d  %s\n", ch, m->data[0], from);
        break;
    case 0xD0:
        printf("ch_at     ch=%2d val=%3d  %s\n", ch, m->data[0], from);
        break;
    case 0xE0:
        printf("pitch     ch=%2d val=%5d  %s\n", ch,
               (m->data[1] << 7) | m->data[0], from);
        break;
    default:
        printf("unknown   status=0x%02X  %s\n", m->status, from);
        break;
    }
}

static void midi_log_task(void *arg) {
    evt_t evt;
    int64_t busy_since = esp_timer_get_time();

    while (1) {
        if (xQueueReceive(s_queue, &evt, portMAX_DELAY) != pdTRUE) {
            continue;
        }

        // Single-core guard: under a MIDI flood this queue never
        // empties, so the receive above never blocks and this printf
        // loop (priority 4) starves IDLE → task watchdog. If we have
        // run this long without blocking, yield a tick; the event bus
        // drops the excess for us.
        int64_t now = esp_timer_get_time();
        if (now - busy_since > 2000) {
            vTaskDelay(1);
            busy_since = esp_timer_get_time();
        } else if (uxQueueMessagesWaiting(s_queue) == 0) {
            busy_since = now; // queue drained — next receive blocks
        }

        switch (evt.kind) {
        case EVT_MIDI:
            log_midi_event(&evt.midi, evt.source);
            break;
        case EVT_SYNC:
            printf("sync      the preset goes out as CCs  %s\n",
                   source_name(evt.source));
            break;
        default:
            ESP_LOGW("midi_log", "unknown event kind %d", evt.kind);
            break;
        }
    }
}

void midi_log_init(void) {
    s_queue = xQueueCreate(MIDI_LOG_QUEUE_LEN, sizeof(evt_t));
    if (s_queue == NULL) {
        ESP_LOGE("midi_log", "Failed to create event queue");
        return;
    }

    s_sub_id = event_bus_subscribe(s_queue);
    if (s_sub_id < 0) {
        ESP_LOGE("midi_log", "No free subscriber slot on event bus");
        return;
    }

    BaseType_t ok = xTaskCreatePinnedToCore(midi_log_task, "midi_log",
                                            MIDI_LOG_TASK_STACK, NULL,
                                            MIDI_LOG_TASK_PRIO, NULL, 0);
    if (ok != pdPASS) {
        ESP_LOGE("midi_log", "Failed to create task");
        return;
    }

    ESP_LOGI("midi_log", "Subscribed to event bus (id %d)", s_sub_id);
}
