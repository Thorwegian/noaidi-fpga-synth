// safe_file.hpp — saving text files so a power loss cannot tear them
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// docs/storage_format.md "Saving": a file is written to <path>.new, which
// is then renamed onto <path>. The steps and why they are these are in
// safe_file_core.hpp; this is them on stdio and POSIX, for the firmware
// and for the host tests that save files.

#pragma once

#include <optional>
#include <string>

namespace safe_file {

// A file's text, whole. Nothing if it does not open or does not read.
std::optional<std::string> read(const std::string &path);

// Save text to path the safe way. False, with the reason in error,
// if it could not be written.
bool save(const std::string &path, const std::string &text, std::string &error);

// Remove what interrupted saves left under dir, recursively. Returns the
// number of files removed.
int recover(const std::string &dir);

} // namespace safe_file
