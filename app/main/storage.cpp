// storage.cpp — mount the preset file system and complete its layout
// (see storage.h and docs/storage_format.md)
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2

#include "storage.h"

#include <array>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <optional>
#include <string>

#include <sys/stat.h>

#include "esp_littlefs.h"
#include "esp_log.h"
#include "esp_timer.h"

#include "preset_file.h"
#include "toml.hpp"

namespace {

constexpr const char *tag = "storage";

constexpr const char *partition = "storage";

// The category folders every Presets/User has (storage_format.md
// "Layout"). Other folders a user adds are categories too.
constexpr std::array categories = {
        "Arps",  "Basses", "Bells", "Brass",      "FX",     "Keys",
        "Leads", "Organs", "Pads",  "Percussion", "Plucks", "Strings",
};

bool s_mounted;
std::string s_startup; // the startup preset loaded, from the root

// mkdir that treats an existing folder as success.
bool make_dir(const std::string &path) {
    if (mkdir(path.c_str(), 0775) == 0 || errno == EEXIST) {
        return true;
    }
    ESP_LOGE(tag, "mkdir %s: %s", path.c_str(), std::strerror(errno));
    return false;
}

// A text file, whole. Nothing when it does not open.
std::optional<std::string> text_of(const char *path) {
    FILE *in = std::fopen(path, "rb");
    if (in == nullptr) {
        return std::nullopt;
    }
    std::string text;
    std::array<char, 256> piece;
    for (std::size_t got;
         (got = std::fread(piece.data(), 1, piece.size(), in)) > 0;) {
        text.append(piece.data(), got);
    }
    std::fclose(in);
    return text;
}

// system.toml's startup_preset, a path from the root. Nothing if absent.
std::optional<std::string> startup_preset() {
    const std::optional<std::string> text =
            text_of(STORAGE_ROOT "/system.toml");
    if (!text) {
        ESP_LOGW(tag, "system.toml does not open");
        return std::nullopt;
    }
    const toml::Document document(*text);
    if (!document.ok()) {
        ESP_LOGW(tag, "system.toml: %s", document.error());
        return std::nullopt;
    }
    const auto preset = document.root().get("startup_preset");
    const auto path   = preset ? preset->as_string() : std::nullopt;
    if (!path) {
        return std::nullopt;
    }
    return std::string(*path);
}

} // namespace

bool storage_init(void) {
    esp_vfs_littlefs_conf_t conf = {};
    conf.base_path               = STORAGE_ROOT;
    conf.partition_label         = partition;
    conf.format_if_mount_failed  = false; // never erase user presets
    if (const esp_err_t err = esp_vfs_littlefs_register(&conf); err != ESP_OK) {
        ESP_LOGE(tag,
                 "partition \"%s\" does not mount (%s): no stored presets; "
                 "write it with make fw-storage-flash",
                 partition, esp_err_to_name(err));
        return false;
    }
    s_mounted = true;

    const std::string root = STORAGE_ROOT;
    bool ok = make_dir(root + "/Presets") && make_dir(root + "/Presets/Factory")
              && make_dir(root + "/Presets/User")
              && make_dir(root + "/Performances");
    for (const char *category : categories) {
        ok = ok && make_dir(root + "/Presets/User/" + category);
    }

    // Finish or undo saves a power loss interrupted, anywhere: the
    // console and banks.toml write outside Presets/User too.
    if (const int repaired = preset_file_recover(STORAGE_ROOT)) {
        ESP_LOGW(tag, "repaired %d interrupted save%s", repaired,
                 repaired == 1 ? "" : "s");
    }

    std::size_t total = 0;
    std::size_t used  = 0;
    if (storage_usage(&total, &used)) {
        ESP_LOGI(tag, "mounted at %s: %u of %u bytes free", STORAGE_ROOT,
                 static_cast<unsigned>(total - used),
                 static_cast<unsigned>(total));
    }
    return ok;
}

bool storage_usage(size_t *total, size_t *used) {
    return s_mounted && esp_littlefs_info(partition, total, used) == ESP_OK;
}

bool storage_load_startup(preset_t *p) {
    const std::optional<std::string> startup =
            s_mounted ? startup_preset() : std::nullopt;
    if (!startup) {
        return false;
    }
    const std::string path = std::string(STORAGE_ROOT "/") + *startup;
    preset_t loaded;
    std::array<char, 200> error;
    const int64_t began = esp_timer_get_time();
    if (!preset_file_read(path.c_str(), &loaded, error.data(), error.size())) {
        ESP_LOGE(tag, "%s: %s; keeping the init preset", path.c_str(),
                 error.data());
        return false;
    }
    ESP_LOGI(tag, "%s loaded in %lld ms", path.c_str(),
             static_cast<long long>((esp_timer_get_time() - began) / 1000));
    s_startup = *startup;
    *p        = loaded;
    return true;
}

const char *storage_startup_preset(void) {
    return s_startup.c_str();
}
