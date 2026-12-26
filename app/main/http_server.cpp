// http_server.cpp — the synth's HTTP server (see http_server.hpp)
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// ESP-IDF's HTTP server, on a task of its own.

#include "http_server.hpp"

#include <array>
#include <cstddef>
#include <cstdio>
#include <memory>

#include "esp_http_server.h"
#include "esp_log.h"
#include "lwip/sockets.h"

#include "storage.h"
#include "task_priority.h"
#include "web_files_core.hpp"
#include "websocket_midi.hpp"

namespace {

constexpr char tag[] = "http_server";

// Below every task that carries a note or a sample: a page is never served
// at the cost of the sound.
constexpr unsigned task_priority = TASK_PRIORITY_HTTP;
// With the rest of the control side; core 1 is the effects'.
constexpr BaseType_t task_core = 0;

constexpr char web_folder[] = STORAGE_ROOT "/Web";

// A file leaves a piece at a time through this. The server's task serves
// one request at a time, so one is enough.
std::array<char, 2048> piece;

struct CloseFile {
    void operator()(std::FILE *file) const {
        std::fclose(file);
    }
};

esp_err_t send_file(httpd_req_t *request) {
    const auto path = web_files::path_of(web_folder, request->uri);
    const std::unique_ptr<std::FILE, CloseFile> file(
            path ? std::fopen(path->c_str(), "rb") : nullptr);
    if (!file) {
        httpd_resp_send_404(request);
        return ESP_FAIL; // which closes the connection
    }
    httpd_resp_set_type(request, web_files::content_type_of(*path));
    // The page is the one on the synth now, not one a browser kept.
    httpd_resp_set_hdr(request, "Cache-Control", "no-cache");
    // A browser holds on to the connections it fetched a page's files over,
    // and the server has few: each is closed behind its file, which
    // leaves them to the MIDI port's connections.
    httpd_resp_set_hdr(request, "Connection", "close");

    esp_err_t err = ESP_OK;
    for (std::size_t length = 0;
         err == ESP_OK
         && (length = std::fread(piece.data(), 1, piece.size(), file.get()))
                    > 0;) {
        err = httpd_resp_send_chunk(request, piece.data(), length);
    }
    if (err != ESP_OK) {
        return err; // which closes the connection
    }
    err = httpd_resp_send_chunk(request, nullptr, 0);
    // The synth's half of the connection closes behind the file; the
    // client closes its own on that, and the server lets the socket go.
    // Not httpd_sess_trigger_close(): that closes later, by the session's
    // place in the server's table, and when the client has closed first
    // the place may by then be the next connection's.
    shutdown(httpd_req_to_sockfd(request), SHUT_WR);
    return err;
}

} // namespace

namespace http_server {

void init() {
    httpd_config_t configuration = HTTPD_DEFAULT_CONFIG();
    configuration.task_priority  = task_priority;
    configuration.core_id        = task_core;
    configuration.uri_match_fn   = httpd_uri_match_wildcard;
    // With every socket taken, a new connection takes the place of the one
    // that has asked for nothing the longest: a client that never closed, a
    // panel in a tab that was forgotten. A panel connects again by itself.
    configuration.lru_purge_enable = true;

    httpd_handle_t server = nullptr;
    esp_err_t err         = httpd_start(&server, &configuration);
    if (err != ESP_OK) {
        ESP_LOGE(tag, "not started: %s", esp_err_to_name(err));
        return;
    }

    // An address goes to the first handler that takes it, in the order they
    // were registered: the MIDI port's own address before every other.
    websocket_midi::init(server);

    httpd_uri_t files = {};
    files.uri         = "/*";
    files.method      = HTTP_GET;
    files.handler     = send_file;
    err               = httpd_register_uri_handler(server, &files);
    if (err != ESP_OK) {
        ESP_LOGE(tag, "no handler for the files: %s", esp_err_to_name(err));
    }
}

} // namespace http_server
