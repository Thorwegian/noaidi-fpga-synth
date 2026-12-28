// system_settings.hpp — the instrument's settings, kept in system.toml
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// docs/storage_format.md "system.toml". The file is read once, when the
// storage is mounted. A setting that changes while the synth runs lives
// with the module it belongs to; store() gathers those and saves the file,
// so that the next power-on starts with them.

#pragma once

#include <string>

#include "system_settings_core.hpp"

namespace system_settings {

// Reads system.toml. Call once the storage is mounted; without a file, or
// with one that does not read, every setting is unset.
void load();

// The settings as load() read them.
const Settings &loaded();

// Saves system.toml with the settings as they are now. Writes the storage,
// so it takes tens of milliseconds and sounds the save sound: for a task
// that may wait. False, with a line in the log, if the file is not saved.
bool store();

} // namespace system_settings
