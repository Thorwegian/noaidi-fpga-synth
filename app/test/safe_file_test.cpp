// safe_file_test.cpp — a save with the power cut at every write to the flash
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// docs/storage_format.md "Saving" promises that a preset is the old one or
// the new one, whole, whenever the power goes. This runs the firmware's
// save steps (safe_file_core.hpp) on the firmware's own LittleFS (the
// esp_littlefs component's copy, with the geometry the component gives
// it) over a flash in RAM that loses power after a set number of programs
// and erases. For every save of a long run, the power is cut before each
// of its flash operations in turn, and once more in the middle of each;
// the file system is mounted again, recover() runs as at a start, and the
// file must be what it was or what was being saved.

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "lfs.h"
#include "safe_file_core.hpp"

namespace {

int failures;

void check(bool ok, const std::string &what) {
    if (!ok) {
        std::printf("FAIL %s\n", what.c_str());
        failures++;
    }
}

// ── A NOR flash that loses power ────────────────────────────────────
constexpr lfs_size_t block_size = 4096;
constexpr long never            = -1;

struct Flash {
    std::vector<std::uint8_t> bytes;
    long operations_left = never; // programs and erases until the power goes
    bool tears           = false; // the last of them is left half done
    bool powered         = true;
    long operations      = 0;

    // Whether the operation now asked for is carried out in full.
    bool carries_out() {
        if (!powered) {
            return false;
        }
        operations++;
        if (operations_left == never || operations_left-- > 0) {
            return true;
        }
        powered = false;
        return false;
    }
};

Flash &flash_of(const lfs_config *config) {
    return *static_cast<Flash *>(config->context);
}

int flash_read(const lfs_config *config, lfs_block_t block, lfs_off_t offset,
               void *buffer, lfs_size_t size) {
    const Flash &flash = flash_of(config);
    if (!flash.powered) {
        return LFS_ERR_IO;
    }
    std::copy_n(flash.bytes.begin() + block * block_size + offset, size,
                static_cast<std::uint8_t *>(buffer));
    return LFS_ERR_OK;
}

int flash_program(const lfs_config *config, lfs_block_t block, lfs_off_t offset,
                  const void *buffer, lfs_size_t size) {
    Flash &flash           = flash_of(config);
    const bool whole       = flash.carries_out();
    const lfs_size_t count = whole ? size : flash.tears ? size / 2 : 0;
    const auto *source     = static_cast<const std::uint8_t *>(buffer);
    for (lfs_size_t i = 0; i < count; i++) {
        // Programming can only clear bits.
        flash.bytes[block * block_size + offset + i] &= source[i];
    }
    return whole ? LFS_ERR_OK : LFS_ERR_IO;
}

int flash_erase(const lfs_config *config, lfs_block_t block) {
    Flash &flash           = flash_of(config);
    const bool whole       = flash.carries_out();
    const lfs_size_t count = whole         ? block_size
                             : flash.tears ? block_size / 2
                                           : 0;
    std::fill_n(flash.bytes.begin() + block * block_size, count, 0xFF);
    return whole ? LFS_ERR_OK : LFS_ERR_IO;
}

int flash_sync(const lfs_config *) {
    return LFS_ERR_OK;
}

// The configuration esp_littlefs_init() gives a flash partition, with the
// component's own settings, which the firmware keeps. block_cycles is the
// number of erases after which a folder's blocks move elsewhere.
lfs_config config_for(Flash &flash, int block_cycles) {
    lfs_config config     = {};
    config.context        = &flash;
    config.read           = flash_read;
    config.prog           = flash_program;
    config.erase          = flash_erase;
    config.sync           = flash_sync;
    config.read_size      = 128;
    config.prog_size      = 128;
    config.block_size     = block_size;
    config.block_count    = flash.bytes.size() / block_size;
    config.cache_size     = 512;
    config.lookahead_size = 128;
    config.block_cycles   = block_cycles;
    return config;
}

// ── LittleFS as safe_file's steps see it ────────────────────────────
// Each call is what esp_littlefs makes of the stdio and POSIX call that
// safe_file.cpp uses.
struct LittleFiles {
    lfs_t &volume;

    bool write(const std::string &path, std::string_view text) {
        lfs_file_t file;
        if (lfs_file_open(&volume, &file, path.c_str(),
                          LFS_O_WRONLY | LFS_O_CREAT | LFS_O_TRUNC)
            != LFS_ERR_OK) {
            return false;
        }
        const bool written =
                lfs_file_write(&volume, &file, text.data(), text.size())
                        == static_cast<lfs_ssize_t>(text.size())
                && lfs_file_sync(&volume, &file) == LFS_ERR_OK;
        return lfs_file_close(&volume, &file) == LFS_ERR_OK && written;
    }

    bool rename(const std::string &from, const std::string &to) {
        return lfs_rename(&volume, from.c_str(), to.c_str()) == LFS_ERR_OK;
    }

    void remove(const std::string &path) {
        lfs_remove(&volume, path.c_str());
    }

    std::vector<safe_file::Entry> list(const std::string &folder) {
        std::vector<safe_file::Entry> entries;
        lfs_dir_t dir;
        if (lfs_dir_open(&volume, &dir, folder.c_str()) != LFS_ERR_OK) {
            return entries;
        }
        lfs_info info;
        while (lfs_dir_read(&volume, &dir, &info) > 0) {
            const std::string_view name = info.name;
            if (name != "." && name != "..") {
                entries.push_back(
                        {std::string(name), info.type == LFS_TYPE_DIR});
            }
        }
        lfs_dir_close(&volume, &dir);
        return entries;
    }

    // A file's contents; nothing when there is no such file.
    std::optional<std::string> read(const std::string &path) {
        lfs_file_t file;
        if (lfs_file_open(&volume, &file, path.c_str(), LFS_O_RDONLY)
            != LFS_ERR_OK) {
            return std::nullopt;
        }
        std::string text(lfs_file_size(&volume, &file), '\0');
        const lfs_ssize_t got =
                lfs_file_read(&volume, &file, text.data(), text.size());
        lfs_file_close(&volume, &file);
        if (got != static_cast<lfs_ssize_t>(text.size())) {
            return std::nullopt;
        }
        return text;
    }
};

const std::string folder = "/Presets/User/Pads";

std::string name_of(int number) {
    return folder + "/A Preset Of Mine " + std::to_string(number) + ".toml";
}

// A text the size of a preset, 750 to 1,050 bytes, that tells which save
// it is of.
std::string text_of(int save) {
    std::string text = "# save " + std::to_string(save) + "\n";
    while (text.size() < 750 + static_cast<std::size_t>(save * 37 % 300)) {
        text += "cutoff = " + std::to_string(save) + "\n";
    }
    return text;
}

struct Tally {
    long saves = 0;
    long cuts  = 0;
    long old   = 0;
    long fresh = 0;
};

// One save with the power cut after `operations` flash operations: what
// the file is after the next start.
void cut_and_restart(const Flash &before, const lfs_config &geometry,
                     long operations, bool tears, const std::string &path,
                     const std::optional<std::string> &old_text,
                     const std::string &new_text, Tally &tally) {
    const std::string where = path + ", power cut " + (tears ? "in" : "before")
                              + " flash operation "
                              + std::to_string(operations + 1);
    Flash flash           = before;
    flash.operations_left = operations;
    flash.tears           = tears;
    lfs_config config     = geometry;
    config.context        = &flash;
    lfs_t volume;
    std::string error;
    if (lfs_mount(&volume, &config) == LFS_ERR_OK) {
        LittleFiles files{volume};
        safe_file::save(files, path, new_text, error);
    }
    // The power is back: nothing of the file system's memory survives.
    flash.powered         = true;
    flash.operations_left = never;
    lfs_t restarted;
    if (lfs_mount(&restarted, &config) != LFS_ERR_OK) {
        check(false, where + ": the storage does not mount");
        return;
    }
    LittleFiles files{restarted};
    safe_file::recover(files, "/Presets");
    const std::optional<std::string> now = files.read(path);
    check(now == old_text || now == new_text,
          where + ": the file is neither the old one nor the new one ("
                  + (now ? std::to_string(now->size()) + " bytes" : "absent")
                  + ")");
    (now == new_text ? tally.fresh : tally.old)++;
    const std::vector<safe_file::Entry> left = files.list(folder);
    check(std::none_of(left.begin(), left.end(),
                       [](const safe_file::Entry &entry) {
                           return entry.name.ends_with(safe_file::new_suffix);
                       }),
          where + ": a .new file is left after the start");
    // And the storage still takes a save.
    const std::string after = new_text + "# and again\n";
    check(safe_file::save(files, path, after, error)
                  && files.read(path) == after,
          where + ": the next save fails");
    lfs_unmount(&restarted);
    tally.cuts++;
}

// A run of saves onto `names` names in turn, each one cut at every flash
// operation it makes.
Tally run(int blocks, int block_cycles, int saves, int names) {
    Flash flash;
    flash.bytes.assign(static_cast<std::size_t>(blocks) * block_size, 0xFF);
    const lfs_config config = config_for(flash, block_cycles);
    lfs_t volume;
    lfs_format(&volume, &config);
    lfs_mount(&volume, &config);
    for (const char *made : {"/Presets", "/Presets/User", folder.c_str()}) {
        lfs_mkdir(&volume, made);
    }
    lfs_unmount(&volume);

    Tally tally;
    std::vector<std::optional<std::string>> stored(names);
    for (int save = 0; save < saves; save++) {
        const int name             = save % names;
        const std::string path     = name_of(name);
        const std::string new_text = text_of(save);
        const Flash before         = flash;

        std::string error;
        lfs_mount(&volume, &config);
        LittleFiles files{volume};
        const long began = flash.operations;
        check(safe_file::save(files, path, new_text, error)
                      && files.read(path) == new_text,
              path + ": a save with the power on fails: " + error);
        const long operations = flash.operations - began;
        lfs_unmount(&volume);

        for (long cut = 0; cut < operations; cut++) {
            for (const bool tears : {false, true}) {
                cut_and_restart(before, config, cut, tears, path, stored[name],
                                new_text, tally);
            }
        }
        stored[name] = new_text;
        tally.saves++;
    }
    return tally;
}

void report(const char *what, const Tally &tally) {
    std::printf("%s: %ld saves, the power cut %ld times; the old file stood "
                "%ld times, the new one %ld\n",
                what, tally.saves, tally.cuts, tally.old, tally.fresh);
    check(tally.cuts > 10 * tally.saves,
          std::string(what)
                  + ": a save makes too few flash operations to "
                    "have been cut in");
}

} // namespace

int main() {
    // The firmware's settings: a folder's blocks move after 512 erases.
    report("as on the synth", run(64, 512, 120, 8));
    // Blocks that move after 4 erases, in a storage that is nearly full,
    // so that moves and the search for free blocks fall inside the saves.
    report("worn and nearly full", run(24, 4, 400, 8));

    std::printf("safe file: %s (%d failures)\n", failures ? "FAIL" : "ALL PASS",
                failures);
    return failures ? 1 : 0;
}
