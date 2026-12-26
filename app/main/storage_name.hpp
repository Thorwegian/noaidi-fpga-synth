// storage_name.hpp — the rule a name on the storage keeps
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// docs/storage_format.md, "Names": a preset's name is its file's, and a
// category's its folder's. The synth's own file system would hold almost
// any name; the rule is what every computer a preset may be copied to can
// hold and show, FAT with long names the narrowest of them. It is here
// alone, for whatever names a preset. A file that is moved as a file (File
// Dump) is not asked.

#pragma once

#include <cstddef>
#include <string_view>

namespace storage_name {

inline constexpr std::size_t characters_max = 64;

// Why the rule refuses a name, in the console's words; nullptr when it
// allows it.
constexpr const char *fault(std::string_view name) {
    constexpr std::string_view refused = "\\/:*?\"<>|";
    if (name.empty()) {
        return "a name is 1 to 64 characters";
    }
    if (name.front() == ' ' || name.back() == ' ' || name.back() == '.') {
        return "a name does not start or end with a space, and does not end "
               "with a dot";
    }
    std::size_t characters = 0;
    for (const char character : name) {
        const auto byte = static_cast<unsigned char>(character);
        if (byte < 0x20 || byte == 0x7F
            || refused.find(character) != std::string_view::npos) {
            return "a name holds none of \\ / : * ? \" < > | and no control "
                   "character";
        }
        if ((byte & 0xC0) != 0x80) { // UTF-8 characters, not bytes
            ++characters;
        }
    }
    if (characters > characters_max) {
        return "a name is 1 to 64 characters";
    }
    return nullptr;
}

} // namespace storage_name
