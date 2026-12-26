// web_files_core.hpp — which file a browser's request means, and its type
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// The synth serves the files of one folder of its storage to a browser
// (http_server.hpp). This is the part of that without the chip: the address
// a browser asks for turned into a path inside the folder, and the type a
// file is sent as. Tested on the host (app/test/web_files_test.cpp).
#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace web_files {

// The path inside `folder` of the file that a request's address names, or
// nothing when the address may name none. An address that ends in a slash
// means that folder's index.html. No name in an address starts with a dot,
// so no address steps out of the folder ("..") and a file whose name starts
// with one is never served. An address is taken as it is written: a
// percent sign or a backslash in it names no file here.
inline std::optional<std::string> path_of(std::string_view folder,
                                          std::string_view address) {
    // What follows a question mark or a hash is the page's, not the file's.
    address = address.substr(0, address.find_first_of("?#"));
    if (address.empty() || address.front() != '/'
        || address.find("/.") != std::string_view::npos
        || address.find_first_of(std::string_view("%\\\0", 3))
                   != std::string_view::npos) {
        return std::nullopt;
    }
    std::string path(folder);
    path += address;
    if (address.back() == '/') {
        path += "index.html";
    }
    return path;
}

// The Content-Type a file is sent as, by the end of its name. A browser
// runs a module script only when it comes as JavaScript.
inline const char *content_type_of(std::string_view path) {
    struct Type {
        std::string_view ending;
        const char *content_type;
    };
    static constexpr Type types[] = {
            {".html", "text/html; charset=utf-8"},
            {".css", "text/css; charset=utf-8"},
            {".js", "text/javascript; charset=utf-8"},
            {".svg", "image/svg+xml"},
    };
    for (const Type &type : types) {
        if (path.ends_with(type.ending)) {
            return type.content_type;
        }
    }
    return "application/octet-stream";
}

} // namespace web_files
