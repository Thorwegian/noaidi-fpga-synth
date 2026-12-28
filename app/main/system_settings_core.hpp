// system_settings_core.hpp — system.toml's text, read and written
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// docs/storage_format.md "system.toml": the settings that belong to the
// instrument rather than to a sound. This is the file's text to a
// Settings and back, as pure code: system_settings.cpp reads and saves the
// file with it, and app/test/system_settings_test.cpp runs it on the host.

#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "toml.hpp"

namespace system_settings {

constexpr int file_format = 1;

struct Settings {
    // The preset loaded at power-on, as a path from the storage's root.
    // Empty: none is named.
    std::string startup_preset;
    // The frames the USB sound card's playback holds between the
    // computer's clock and the bus (usb_audio.hpp). Nothing: the file does
    // not say, and the firmware's own number holds.
    std::optional<uint32_t> usb_playback_frames;

    bool operator==(const Settings &) const = default;
};

// The settings a file's text holds. A key the file leaves out, or gives a
// value of another kind, is as if unset. Nothing, with the reason in
// `error`, if the text is not TOML.
inline std::optional<Settings> parsed(std::string_view text,
                                      std::string &error) {
    const toml::Document document(text);
    if (!document.ok()) {
        error = document.error();
        return std::nullopt;
    }
    Settings settings;
    if (const auto preset = document.root().get("startup_preset")) {
        if (const auto path = preset->as_string()) {
            settings.startup_preset = std::string(*path);
        }
    }
    if (const auto frames = document.root().get("usb_playback_frames")) {
        const auto number = frames->as_int();
        if (number && *number >= 0 && *number <= UINT32_MAX) {
            settings.usb_playback_frames = static_cast<uint32_t>(*number);
        }
    }
    return settings;
}

// The file's text for the settings: what is unset is left out.
inline std::string text(const Settings &settings) {
    std::string out = "# Instrument-wide settings (docs/storage_format.md).\n"
                      "format = "
                      + std::to_string(file_format) + "\n\n";
    if (!settings.startup_preset.empty()) {
        out += "startup_preset = " + toml::quoted(settings.startup_preset)
               + "\n";
    }
    if (settings.usb_playback_frames) {
        out += "usb_playback_frames = "
               + std::to_string(*settings.usb_playback_frames) + "\n";
    }
    return out;
}

} // namespace system_settings
