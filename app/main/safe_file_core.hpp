// safe_file_core.hpp — the steps of a save that a power loss cannot tear
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// docs/storage_format.md "Saving". The storage's file system, LittleFS,
// commits a file's contents when the file is closed, and gives a name to
// another file in one step. So a save writes the text to <path>.new and
// renames that onto <path>: at every moment <path> is the old file or the
// new one, whole. What a power loss can leave behind is a <path>.new,
// which recover() removes at mount.
//
// The text is not written to <path> itself, because a new file gets its
// folder entry when it is created: a power loss would then leave an empty
// file under the name.
//
// The steps are templates over the file system, so that the host test runs
// them on the firmware's own LittleFS with the power cut at every write to
// the flash (app/test/safe_file_test.cpp). safe_file.cpp gives them stdio
// and POSIX.

#pragma once

#include <concepts>
#include <string>
#include <string_view>
#include <vector>

namespace safe_file {

inline constexpr std::string_view new_suffix = ".new";

// One name in a folder.
struct Entry {
    std::string name;
    bool is_folder;
};

// What a save asks of a file system.
template <typename Files>
concept FileSystem =
        requires(Files files, const std::string &path, std::string_view text) {
            // Makes or empties the file, writes text to it and commits it to the
            // medium. False if any of it failed.
            { files.write(path, text) } -> std::same_as<bool>;
            // Gives the first file the second's name, in place of a file that has
            // it, in one step. False if it failed.
            { files.rename(path, path) } -> std::same_as<bool>;
            files.remove(path);
            // The names in a folder, without "." and "..".
            { files.list(path) } -> std::same_as<std::vector<Entry>>;
        };

// Save text to path. False, with the reason in error, if it could not be
// written; path is then as it was.
template <FileSystem Files>
bool save(Files &files, const std::string &path, std::string_view text,
          std::string &error) {
    const std::string fresh = path + std::string(new_suffix);
    if (!files.write(fresh, text)) {
        files.remove(fresh);
        error = "cannot write " + fresh + " (storage full?)";
        return false;
    }
    if (!files.rename(fresh, path)) {
        files.remove(fresh);
        error = "cannot rename " + fresh;
        return false;
    }
    return true;
}

// Remove what interrupted saves left under folder, recursively. Returns
// the number of files removed.
template <FileSystem Files>
int recover(Files &files, const std::string &folder) {
    int removed = 0;
    for (const Entry &entry : files.list(folder)) {
        const std::string path = folder + "/" + entry.name;
        if (entry.is_folder) {
            removed += recover(files, path);
        } else if (entry.name.ends_with(new_suffix)) {
            files.remove(path);
            removed++;
        }
    }
    return removed;
}

} // namespace safe_file
