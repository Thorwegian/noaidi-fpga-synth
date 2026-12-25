// http_server.cpp — the synth's HTTP server (see http_server.hpp)
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// ESP-IDF's HTTP server, on a task of its own.

#include "http_server.hpp"

#include "esp_http_server.h"
#include "esp_log.h"

#include "websocket_midi.hpp"

namespace {

constexpr char tag[] = "http_server";

// Below every task that carries a note or a sample: a page is never served
// at the cost of the sound.
constexpr unsigned task_priority = 3;
// With the rest of the control side; core 1 is the effects'.
constexpr BaseType_t task_core = 0;

esp_err_t greet(httpd_req_t *request) {
    httpd_resp_set_type(request, "text/plain; charset=utf-8");
    return httpd_resp_sendstr(request, "Hello, World\n");
}

} // namespace

namespace http_server {

void init() {
    httpd_config_t configuration = HTTPD_DEFAULT_CONFIG();
    configuration.task_priority  = task_priority;
    configuration.core_id        = task_core;

    httpd_handle_t server = nullptr;
    esp_err_t err         = httpd_start(&server, &configuration);
    if (err != ESP_OK) {
        ESP_LOGE(tag, "not started: %s", esp_err_to_name(err));
        return;
    }

    httpd_uri_t root = {};
    root.uri         = "/";
    root.method      = HTTP_GET;
    root.handler     = greet;
    err              = httpd_register_uri_handler(server, &root);
    if (err != ESP_OK) {
        ESP_LOGE(tag, "no handler for /: %s", esp_err_to_name(err));
    }
    websocket_midi::init(server);
}

} // namespace http_server
