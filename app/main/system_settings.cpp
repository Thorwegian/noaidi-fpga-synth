// system_settings.cpp — the instrument's settings (see system_settings.hpp)
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2

#include "system_settings.hpp"

#include <mutex>
#include <optional>
#include <string>

#include "esp_log.h"

#include "safe_file.hpp"
#include "save_sound.hpp"
#include "storage.h"
#include "usb_audio.hpp"

namespace system_settings {

namespace {

constexpr const char *tag  = "system_settings";
constexpr const char *path = STORAGE_ROOT "/system.toml";

Settings s_loaded;
std::mutex s_saving; // one save of the file at a time

} // namespace

void load() {
    const std::optional<std::string> text = safe_file::read(path);
    if (!text) {
        ESP_LOGW(tag, "system.toml does not open");
        return;
    }
    std::string error;
    const std::optional<Settings> settings = parsed(*text, error);
    if (!settings) {
        ESP_LOGW(tag, "system.toml: %s", error.c_str());
        return;
    }
    s_loaded = *settings;
}

const Settings &loaded() {
    return s_loaded;
}

bool store() {
    const std::lock_guard lock(s_saving);
    Settings settings            = s_loaded;
    settings.usb_playback_frames = usb_audio::buffer().frames;
    std::string error;
    const save_sound::Hold writing;
    if (!safe_file::save(path, text(settings), error)) {
        ESP_LOGE(tag, "system.toml is not saved: %s", error.c_str());
        return false;
    }
    return true;
}

} // namespace system_settings
