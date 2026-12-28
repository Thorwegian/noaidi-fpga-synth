// system_settings_test.cpp — system.toml's text on the host
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// The file's text read into settings and written back: what each key is
// read as, what a missing or a wrong one is, and that a save keeps what was
// read. The first argument is the storage's own system.toml, which must
// read.

#include <cstdio>
#include <optional>
#include <string>

#include "safe_file.hpp"
#include "system_settings_core.hpp"

namespace {

using system_settings::Settings;

int g_failures = 0;

void check(bool ok, const std::string &what) {
    if (!ok) {
        std::printf("FAIL %s\n", what.c_str());
        ++g_failures;
    }
}

} // namespace

int main(int argc, char **argv) {
    std::string error;

    // Both keys.
    {
        const auto settings = system_settings::parsed(
                "format = 1\n\nstartup_preset = \"Presets/User/Pads/My Pad.toml\"\n"
                "usb_playback_frames = 128\n",
                error);
        check(settings
                      && settings->startup_preset
                                 == "Presets/User/Pads/My Pad.toml"
                      && settings->usb_playback_frames == 128u,
              "both keys are read");
    }

    // A file that leaves a key out, or gives it a value of another kind,
    // leaves the setting unset.
    {
        const auto bare = system_settings::parsed("format = 1\n", error);
        check(bare && bare->startup_preset.empty()
                      && !bare->usb_playback_frames,
              "a key left out is a setting unset");
        const auto wrong =
                system_settings::parsed("format = 1\nstartup_preset = 7\n"
                                        "usb_playback_frames = \"many\"\n",
                                        error);
        check(wrong && wrong->startup_preset.empty()
                      && !wrong->usb_playback_frames,
              "a value of another kind is a setting unset");
        const auto negative = system_settings::parsed(
                "format = 1\nusb_playback_frames = -16\n", error);
        check(negative && !negative->usb_playback_frames,
              "a negative number of frames is a setting unset");
    }

    // Text that is not TOML is refused, with the reason.
    {
        error.clear();
        check(!system_settings::parsed("format = \n= 1\n", error)
                      && !error.empty(),
              "text that is not TOML is refused with its reason");
    }

    // What is written reads back the same, a path with a quote and a
    // backslash in it too, and what is unset is left out.
    {
        const Settings full{"Presets/User/FX/a \"b\" \\ c.toml", 544};
        const auto back =
                system_settings::parsed(system_settings::text(full), error);
        check(back && *back == full, "the settings written read back the same");
        const std::string bare = system_settings::text(Settings{});
        check(bare
                      == "# Instrument-wide settings (docs/storage_format.md).\n"
                         "format = 1\n\n",
              "settings that are unset are left out of the file");
    }

    // The storage's own file.
    if (argc > 1) {
        const std::optional<std::string> stock = safe_file::read(argv[1]);
        const auto settings =
                stock ? system_settings::parsed(*stock, error) : std::nullopt;
        check(settings && !settings->startup_preset.empty(),
              std::string(argv[1]) + " reads, and names a startup preset");
    }

    if (g_failures == 0) {
        std::printf("system settings: ALL PASS\n");
        return 0;
    }
    std::printf("system settings: FAIL (%d failures)\n", g_failures);
    return 1;
}
