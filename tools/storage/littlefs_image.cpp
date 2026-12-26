// littlefs_image.cpp — build and read the storage partition's image on a
// computer, with the same LittleFS library the firmware uses
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// The firmware's file system is LittleFS as the esp_littlefs component
// carries it. This tool runs that component's own copy of the library
// against a RAM disk, with the block geometry the component gives it on
// the synth (the CONFIG_LITTLEFS_* values, handed over by storage_image.py
// from the app's sdkconfig), so an image made here is one the synth could
// have written, and whatever the synth wrote is read here by the code
// that wrote it.
//
//   littlefs_image pack   <image> <bytes> <folder>   format, then copy folder in
//   littlefs_image unpack <image> <folder>           copy the image's tree out
//
// A folder always packs to the same image: entries go in by name, and the
// file system stores no time.

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "lfs.h"

namespace {

// A flash sector, the one block size the component uses (esp_littlefs.c,
// CONFIG_LITTLEFS_BLOCK_SIZE).
constexpr lfs_size_t block_size = 4096;

using Disk = std::vector<std::uint8_t>;

[[noreturn]] void fail(const std::string &what, const std::string &path,
                       int error) {
    std::fprintf(stderr, "littlefs_image: %s \"%s\": LittleFS error %d\n",
                 what.c_str(), path.c_str(), error);
    std::exit(1);
}

[[noreturn]] void fail(const std::string &what, const std::string &path) {
    std::fprintf(stderr, "littlefs_image: %s \"%s\"\n", what.c_str(),
                 path.c_str());
    std::exit(1);
}

// ── RAM disk ────────────────────────────────────────────────────────
Disk &disk_of(const lfs_config *config) {
    return *static_cast<Disk *>(config->context);
}

int disk_read(const lfs_config *config, lfs_block_t block, lfs_off_t offset,
              void *buffer, lfs_size_t size) {
    const Disk &disk = disk_of(config);
    std::memcpy(buffer, disk.data() + block * block_size + offset, size);
    return LFS_ERR_OK;
}

int disk_program(const lfs_config *config, lfs_block_t block, lfs_off_t offset,
                 const void *buffer, lfs_size_t size) {
    Disk &disk = disk_of(config);
    std::memcpy(disk.data() + block * block_size + offset, buffer, size);
    return LFS_ERR_OK;
}

int disk_erase(const lfs_config *config, lfs_block_t block) {
    Disk &disk       = disk_of(config);
    const auto begin = disk.begin() + block * block_size;
    std::fill(begin, begin + block_size, 0xFF);
    return LFS_ERR_OK;
}

int disk_sync(const lfs_config *) {
    return LFS_ERR_OK;
}

// The configuration esp_littlefs_init() gives a flash partition.
lfs_config config_for(Disk &disk) {
    lfs_config config     = {};
    config.context        = &disk;
    config.read           = disk_read;
    config.prog           = disk_program;
    config.erase          = disk_erase;
    config.sync           = disk_sync;
    config.read_size      = CONFIG_LITTLEFS_READ_SIZE;
    config.prog_size      = CONFIG_LITTLEFS_WRITE_SIZE;
    config.block_size     = block_size;
    config.block_count    = disk.size() / block_size;
    config.cache_size     = CONFIG_LITTLEFS_CACHE_SIZE;
    config.lookahead_size = CONFIG_LITTLEFS_LOOKAHEAD_SIZE;
    config.block_cycles   = CONFIG_LITTLEFS_BLOCK_CYCLES;
    return config;
}

// ── pack: folder -> image ───────────────────────────────────────────
void pack_folder(lfs_t &volume, const std::filesystem::path &host,
                 const std::string &inside) {
    std::vector<std::filesystem::directory_entry> entries(
            std::filesystem::directory_iterator(host), {});
    std::sort(entries.begin(), entries.end());
    for (const std::filesystem::directory_entry &entry : entries) {
        const std::string name = entry.path().filename().string();
        if (name.starts_with('.')) {
            continue; // .DS_Store and its kind
        }
        const std::string path = inside + "/" + name;
        if (entry.is_directory()) {
            if (const int error = lfs_mkdir(&volume, path.c_str())) {
                fail("mkdir", path, error);
            }
            pack_folder(volume, entry.path(), path);
        } else if (entry.is_regular_file()) {
            std::ifstream in(entry.path(), std::ios::binary);
            if (!in) {
                fail("does not open:", entry.path().string());
            }
            const std::string content(std::istreambuf_iterator<char>(in), {});
            lfs_file_t file;
            int error = lfs_file_open(&volume, &file, path.c_str(),
                                      LFS_O_WRONLY | LFS_O_CREAT | LFS_O_EXCL);
            if (error) {
                fail("create", path, error);
            }
            const lfs_ssize_t written = lfs_file_write(
                    &volume, &file, content.data(), content.size());
            if (written != static_cast<lfs_ssize_t>(content.size())) {
                fail("write", path, static_cast<int>(written));
            }
            if ((error = lfs_file_close(&volume, &file))) {
                fail("close", path, error);
            }
        }
    }
}

void pack(const std::string &image, std::size_t bytes,
          const std::string &folder) {
    if (bytes == 0 || bytes % block_size != 0) {
        fail("not a whole number of 4096-byte blocks:", std::to_string(bytes));
    }
    Disk disk(bytes, 0xFF);
    const lfs_config config = config_for(disk);
    lfs_t volume;
    if (const int error = lfs_format(&volume, &config)) {
        fail("format", image, error);
    }
    if (const int error = lfs_mount(&volume, &config)) {
        fail("mount", image, error);
    }
    pack_folder(volume, folder, "");
    std::printf("%ld of %u blocks of %u bytes in use\n",
                static_cast<long>(lfs_fs_size(&volume)),
                static_cast<unsigned>(config.block_count),
                static_cast<unsigned>(block_size));
    lfs_unmount(&volume);
    std::ofstream out(image, std::ios::binary);
    out.write(reinterpret_cast<const char *>(disk.data()),
              static_cast<std::streamsize>(disk.size()));
    if (!out.flush()) {
        fail("does not write:", image);
    }
}

// ── unpack: image -> folder ─────────────────────────────────────────
void unpack_folder(lfs_t &volume, const std::string &inside,
                   const std::filesystem::path &host) {
    std::filesystem::create_directories(host);
    lfs_dir_t folder;
    if (const int error = lfs_dir_open(&volume, &folder,
                                       inside.empty() ? "/" : inside.c_str())) {
        fail("opendir", inside, error);
    }
    lfs_info info;
    int more;
    while ((more = lfs_dir_read(&volume, &folder, &info)) > 0) {
        const std::string name = info.name;
        if (name == "." || name == "..") {
            continue;
        }
        const std::string path = inside + "/" + name;
        if (info.type == LFS_TYPE_DIR) {
            unpack_folder(volume, path, host / name);
            continue;
        }
        lfs_file_t file;
        if (const int error =
                    lfs_file_open(&volume, &file, path.c_str(), LFS_O_RDONLY)) {
            fail("open", path, error);
        }
        std::ofstream out(host / name, std::ios::binary);
        std::array<char, 4096> piece;
        lfs_ssize_t got;
        while ((got = lfs_file_read(&volume, &file, piece.data(), piece.size()))
               > 0) {
            out.write(piece.data(), got);
        }
        if (got < 0) {
            fail("read", path, static_cast<int>(got));
        }
        lfs_file_close(&volume, &file);
        if (!out.flush()) {
            fail("does not write:", (host / name).string());
        }
    }
    if (more < 0) {
        fail("readdir", inside, more);
    }
    lfs_dir_close(&volume, &folder);
}

void unpack(const std::string &image, const std::string &folder) {
    std::ifstream in(image, std::ios::binary);
    if (!in) {
        fail("does not open:", image);
    }
    Disk disk(std::istreambuf_iterator<char>(in), {});
    if (disk.empty() || disk.size() % block_size != 0) {
        fail("not a whole number of 4096-byte blocks:", image);
    }
    const lfs_config config = config_for(disk);
    lfs_t volume;
    if (const int error = lfs_mount(&volume, &config)) {
        fail("mount", image, error);
    }
    unpack_folder(volume, "", folder);
    lfs_unmount(&volume);
}

} // namespace

int main(int argc, char **argv) {
    const std::vector<std::string> arguments(argv + 1, argv + argc);
    if (arguments.size() == 4 && arguments[0] == "pack") {
        pack(arguments[1], std::stoul(arguments[2], nullptr, 0), arguments[3]);
    } else if (arguments.size() == 3 && arguments[0] == "unpack") {
        unpack(arguments[1], arguments[2]);
    } else {
        std::fprintf(stderr,
                     "usage: littlefs_image pack <image> <bytes> <folder>\n"
                     "       littlefs_image unpack <image> <folder>\n");
        return 2;
    }
    return 0;
}
