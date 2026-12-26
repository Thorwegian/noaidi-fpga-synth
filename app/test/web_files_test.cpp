// web_files_test.cpp — which file a browser's request means, and its type
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
//   1. an address names the file of that name inside the folder, and a
//      folder's own address names its index.html
//   2. what follows a question mark or a hash is not part of the name
//   3. no address leaves the folder, and none names a file whose name
//      starts with a dot
//   4. a file's type follows the end of its name
//------------------------------------------------------------------------
#include <cstdio>
#include <optional>
#include <string>
#include <string_view>

#include "web_files_core.hpp"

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

constexpr std::string_view folder = "/storage/Web";

std::optional<std::string> path_of(std::string_view address) {
    return web_files::path_of(folder, address);
}

bool type_is(std::string_view path, std::string_view content_type) {
    return web_files::content_type_of(path) == content_type;
}

} // namespace

int main() {
    // ---- 1 --------------------------------------------------------------
    check(path_of("/panel.css") == "/storage/Web/panel.css",
          "an address names the file of that name inside the folder");
    check(path_of("/") == "/storage/Web/index.html",
          "the folder's own address names its index.html");
    check(path_of("/fonts/mono.woff2") == "/storage/Web/fonts/mono.woff2",
          "a folder inside it is reached by its name");
    check(path_of("/fonts/") == "/storage/Web/fonts/index.html",
          "and its own address names its index.html");
    check(!path_of("") && !path_of("panel.css"),
          "an address that does not start at the folder names nothing");

    // ---- 2 --------------------------------------------------------------
    check(path_of("/panel.js?v=2") == "/storage/Web/panel.js",
          "what follows a question mark is not part of the name");
    check(path_of("/#mixer") == "/storage/Web/index.html",
          "nor what follows a hash");
    check(path_of("/?a=/../b") == "/storage/Web/index.html",
          "and it is not looked at");

    // ---- 3 --------------------------------------------------------------
    check(!path_of("/../system.toml"), "a step up names nothing");
    check(!path_of("/fonts/../../banks.toml"), "nor one further in");
    check(!path_of("/.."), "nor one at the end");
    check(!path_of("/./panel.css"), "nor a step that stays in place");
    check(!path_of("/.hidden"),
          "a file whose name starts with a dot is not served");
    check(!path_of("/%2e%2e/system.toml"),
          "a percent sign names nothing: an address is taken as written");
    check(!path_of("/..\\system.toml") && !path_of("/a\\b"), "nor a backslash");
    check(!path_of(std::string_view("/a\0.css", 7)), "nor a zero byte");

    // ---- 4 --------------------------------------------------------------
    check(type_is("/storage/Web/index.html", "text/html; charset=utf-8"),
          "a page is sent as HTML");
    check(type_is("/storage/Web/panel.css", "text/css; charset=utf-8"),
          "a style sheet as CSS");
    check(type_is("/storage/Web/panel.js", "text/javascript; charset=utf-8"),
          "a script as JavaScript");
    check(type_is("/storage/Web/mark.svg", "image/svg+xml"),
          "a drawing as SVG");
    check(type_is("/storage/Web/panel.js.bak", "application/octet-stream")
                  && type_is("/storage/Web/css", "application/octet-stream"),
          "anything else as bytes, whatever its name holds further in");

    if (errors) {
        std::printf("\nweb files: %d FAILED\n", errors);
        return 1;
    }
    std::printf("\nweb files: ALL PASS\n");
    return 0;
}
