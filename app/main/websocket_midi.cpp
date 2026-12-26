// websocket_midi.cpp — the synth's MIDI port over a WebSocket (see
// websocket_midi.hpp)
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// Three tasks meet here. The HTTP server's task opens and closes the
// connections, parses the frames that arrive and writes the frames that
// leave: the sockets are its own. The MIDI outputs' task queues what leaves
// (send()). The sender's task, woken by the first message, asks the
// server's task to write the frames and rests until the next tick, the
// network's own pace, while the next frames gather. The port has no slower
// pace of its own: how often a swept knob or fader sends is its surface's
// to limit, as a MIDI control surface does, and the panel's page does so
// (panel.js). The port (websocket_midi_core.hpp) is what the server's task
// and the outputs' task share, behind a mutex.

#include "websocket_midi.hpp"

#include <array>
#include <cinttypes>
#include <cstddef>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/sockets.h"

#include "event_bus.h"
#include "external_heap.hpp"
#include "midi_out.h"
#include "midi_parser.h"
#include "midi_sysex.h"
#include "task_priority.h"
#include "websocket_midi_core.hpp"

namespace {

constexpr char tag[] = "websocket_midi";

constexpr std::size_t connection_count = MIDI_WEBSOCKET_CONNECTIONS;

// A frame holds a whole state sync, which the outputs' task queues in one
// go: every message of the MIDI output queue at a controller's three bytes,
// and a third as much again for the effects' longer frames.
constexpr std::size_t frame_capacity = MIDI_OUT_QUEUE_LENGTH * 4;

// The longest frame a panel may send. A panel's frames are a handful of
// messages; a longer one is not a panel's, and its connection is closed.
constexpr std::size_t received_frame_limit = 1024;

constexpr int sender_stack = 3072;

// The frames are filled and sent end to end, and nothing computes on
// them: their bytes live in the PSRAM.
using Port = websocket_midi::Port<connection_count, frame_capacity,
                                  ExternalAllocator<uint8_t>>;

std::mutex port_mutex;
Port port;
uint32_t lost_messages = 0; // behind port_mutex, like the port

httpd_handle_t http_server = nullptr;
TaskHandle_t sender        = nullptr;

// ── A connection ───────────────────────────────────────────────────
// The server keeps one for each open session and frees it when the session
// ends. Touched on the server's task alone.
struct Connection {
    std::size_t number   = 0;
    midi_parser_t parser = {};
};

// The socket of each open connection.
std::array<int, connection_count> sockets{};

uint8_t source_of(const Connection &connection) {
    return static_cast<uint8_t>(MIDI_SOURCE_WEBSOCKET + connection.number);
}

// The connection a source names, when it is one of the port's.
std::optional<std::size_t> connection_of(uint8_t source) {
    if (source < MIDI_SOURCE_WEBSOCKET
        || source >= MIDI_SOURCE_WEBSOCKET + connection_count) {
        return std::nullopt;
    }
    return source - MIDI_SOURCE_WEBSOCKET;
}

void publish_message(const midi_message_t *message, void *user) {
    evt_t evt  = {};
    evt.kind   = EVT_MIDI;
    evt.source = source_of(*static_cast<const Connection *>(user));
    evt.midi   = *message;
    event_bus_publish(&evt);
}

void publish_sysex(const uint8_t *payload, uint8_t length, void *user) {
    midi_sysex_received(payload, length,
                        source_of(*static_cast<const Connection *>(user)));
}

// The session ended, for whatever reason: the server calls this once.
void close_connection(void *context) {
    const std::unique_ptr<Connection> connection(
            static_cast<Connection *>(context));
    const std::lock_guard lock(port_mutex);
    port.close(connection->number);
    ESP_LOGI(tag, "connection %u closed",
             static_cast<unsigned>(connection->number + 1));
}

// A browser asks for the WebSocket. Refused when every connection is taken:
// the server then closes the socket without the handshake.
esp_err_t open_connection(httpd_req_t *request) {
    std::optional<std::size_t> number;
    {
        const std::lock_guard lock(port_mutex);
        number = port.open();
    }
    if (!number) {
        ESP_LOGW(tag, "all %u connections are taken: one more refused",
                 static_cast<unsigned>(connection_count));
        return ESP_FAIL;
    }
    auto connection    = std::make_unique<Connection>();
    connection->number = *number;
    // No clock from here: a WebSocket's timing is not a clock's.
    midi_parser_init(&connection->parser, publish_message, connection.get());
    midi_parser_on_sysex(&connection->parser, publish_sysex);
    sockets[*number] = httpd_req_to_sockfd(request);
    // A frame leaves as it is written. The server writes a frame's header
    // and its bytes separately, and TCP would otherwise hold the bytes back
    // until the computer had acknowledged the header (Nagle's algorithm),
    // which a computer is free to put off.
    const int no_delay = 1;
    setsockopt(sockets[*number], IPPROTO_TCP, TCP_NODELAY, &no_delay,
               sizeof no_delay);
    ESP_LOGI(tag, "connection %u opened", static_cast<unsigned>(*number + 1));
    request->sess_ctx = connection.release();
    request->free_ctx = close_connection;
    return ESP_OK;
}

// A frame arrived. An error closes the connection.
esp_err_t receive_frame(httpd_req_t *request) {
    auto *connection = static_cast<Connection *>(request->sess_ctx);
    if (connection == nullptr) {
        return ESP_FAIL; // not a WebSocket: a plain GET of the port's address
    }
    httpd_ws_frame_t frame = {};
    if (httpd_ws_recv_frame(request, &frame, 0) != ESP_OK
        || frame.len > received_frame_limit) {
        return ESP_FAIL;
    }
    std::vector<uint8_t> bytes(frame.len);
    frame.payload = bytes.data();
    if (!bytes.empty()
        && httpd_ws_recv_frame(request, &frame, bytes.size()) != ESP_OK) {
        return ESP_FAIL;
    }
    if (frame.type != HTTPD_WS_TYPE_BINARY) {
        return ESP_OK;
    }
    // A frame stands alone.
    midi_parser_reset(&connection->parser);
    for (const uint8_t byte : bytes) {
        midi_parser_feed(&connection->parser, byte);
    }
    return ESP_OK;
}

// ── What leaves ────────────────────────────────────────────────────
// The frame being written; its storage goes round with the port's.
Port::Frame bytes;

// On the server's task: what has gathered for each connection, as a frame.
void send_frames(void *) {
    for (std::size_t number = 0; number < connection_count; ++number) {
        uint32_t lost = 0;
        {
            const std::lock_guard lock(port_mutex);
            port.take(number, bytes);
            lost          = lost_messages;
            lost_messages = 0;
        }
        if (lost > 0) {
            ESP_LOGW(tag, "%" PRIu32 " messages had no room in a frame", lost);
        }
        if (bytes.empty()) {
            continue;
        }
        httpd_ws_frame_t frame = {};
        frame.type             = HTTPD_WS_TYPE_BINARY;
        frame.payload          = bytes.data();
        frame.len              = bytes.size();
        if (httpd_ws_send_frame_async(http_server, sockets[number], &frame)
            != ESP_OK) {
            // The panel is gone or has stopped reading.
            httpd_sess_trigger_close(http_server, sockets[number]);
        }
    }
}

void sender_task(void *) {
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        httpd_queue_work(http_server, send_frames, nullptr);
        // The network sends a frame a tick (usb_network.cpp), so what is
        // queued until the next one gathers into one frame.
        vTaskDelay(1);
    }
}

} // namespace

namespace websocket_midi {

void init(httpd_handle_t server) {
    http_server = server;
    if (xTaskCreatePinnedToCore(sender_task, "websocket_midi", sender_stack,
                                nullptr, TASK_PRIORITY_MIDI_OUT, &sender, 0)
        != pdPASS) {
        ESP_LOGE(tag, "no task for the frames that leave");
        return;
    }
    httpd_uri_t address         = {};
    address.uri                 = "/midi";
    address.method              = HTTP_GET;
    address.handler             = receive_frame;
    address.is_websocket        = true;
    address.ws_pre_handshake_cb = open_connection;

    if (const esp_err_t err = httpd_register_uri_handler(server, &address);
        err != ESP_OK) {
        ESP_LOGE(tag, "no handler for /midi: %s", esp_err_to_name(err));
    }
}

void send(std::span<const uint8_t> message, midi_recipients_t recipients) {
    if (sender == nullptr) {
        return;
    }
    const std::lock_guard lock(port_mutex);
    const auto queued =
            port.queue(message, Recipients{connection_of(recipients.source),
                                           recipients.alone});

    lost_messages += queued.lost;
    if (queued.taken > 0) {
        xTaskNotifyGive(sender);
    }
}

} // namespace websocket_midi
