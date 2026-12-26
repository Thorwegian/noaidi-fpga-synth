// storage.h — the preset file system (docs/storage_format.md)
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// The "storage" partition holds LittleFS, mounted at STORAGE_ROOT: a file
// system made for flash, which erases a block for a file's data and appends
// the rest, levels the wear itself, and keeps the last good state through a
// power loss. storage_init() mounts it and creates the folders the layout
// requires (the User category folders among them). It never formats: a
// partition that does not mount is reported and left alone, so a fault
// cannot erase user presets. The partition image is written by
// "make fw-storage-flash".

#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "preset.h"

#ifdef __cplusplus
extern "C" {
#endif

#define STORAGE_ROOT "/storage"

// Mount the storage partition and complete its folder layout. Returns
// false if the partition is missing or does not mount; the synth then
// runs on the init preset with no stored presets.
bool storage_init(void);

// The file system's size and what of it is in use, in bytes. False when
// there is no file system.
bool storage_usage(size_t *total, size_t *used);

// Read system.toml's startup_preset into *p. False, with *p untouched, if
// there is no file system, no startup_preset, or the preset does not read.
bool storage_load_startup(preset_t *p);

// The startup preset's path from the storage root, as storage_load_startup
// loaded it, or "" if it loaded none.
const char *storage_startup_preset(void);

#ifdef __cplusplus
}
#endif
