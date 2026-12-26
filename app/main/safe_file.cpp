// safe_file.cpp — saving text files so a power loss cannot tear them
// (see safe_file.hpp)
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2

#include "safe_file.hpp"

#include <cstdio>
#include <dirent.h>
#include <string_view>
#include <unistd.h>
#include <vector>

#include "safe_file_core.hpp"

namespace safe_file {

namespace {

// The file system behind stdio and POSIX: the storage on the synth, the
// computer's own in the host tests.
struct PosixFiles {
    bool write(const std::string &path, std::string_view text) {
        FILE *out = std::fopen(path.c_str(), "w");
        if (out == nullptr) {
            return false;
        }
        const bool written =
                std::fwrite(text.data(), 1, text.size(), out) == text.size()
                && std::fflush(out) == 0 && fsync(fileno(out)) == 0;
        return std::fclose(out) == 0 && written;
    }

    bool rename(const std::string &from, const std::string &to) {
        return std::rename(from.c_str(), to.c_str()) == 0;
    }

    void remove(const std::string &path) {
        std::remove(path.c_str());
    }

    std::vector<Entry> list(const std::string &folder) {
        std::vector<Entry> entries;
        DIR *d = opendir(folder.c_str());
        if (d == nullptr) {
            return entries;
        }
        while (const dirent *e = readdir(d)) {
            const std::string_view name = e->d_name;
            if (name != "." && name != "..") {
                entries.push_back({std::string(name), e->d_type == DT_DIR});
            }
        }
        closedir(d);
        return entries;
    }
};

} // namespace

bool save(const std::string &path, const std::string &text,
          std::string &error) {
    PosixFiles files;
    return save(files, path, text, error);
}

int recover(const std::string &dir) {
    PosixFiles files;
    return recover(files, dir);
}

} // namespace safe_file
