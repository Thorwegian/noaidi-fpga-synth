// cli.cpp — the serial console's file and preset commands (see cli.h)
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2

#include "cli.h"
#include "cli_shell.hpp"
#include "library.hpp"
#include "sound_engine.hpp"

#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>


#include "ble_midi.h"
#include "preset.h"
#include "preset_file.h"
#include "save_sound.hpp"
#include "storage.h"
#include "voice_alloc.h"

namespace cli {

namespace {

std::string g_cwd = "/Presets"; // from the storage root
std::string g_current =
        "init preset"; // the console's part's preset, for the status bar
int g_part; // the part the console's preset commands act on (cli_shell.hpp)

void show_status() {
    console_set_status("noaidi %s | %s", NOAIDI_BUILD, g_current.c_str());
}

void show_prompt() {
    console_set_prompt((g_cwd + " $ ").c_str());
}

bool is_dir(const std::string &fs) {
    struct stat st;
    return stat(fs.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

void complete_entries(const char *prefix, void (*add)(const char *),
                      bool dirs_only) {
    std::string_view typed(prefix);
    size_t slash = typed.rfind('/');
    std::string_view dir_part =
            slash == std::string_view::npos ? "" : typed.substr(0, slash + 1);
    std::string_view base = typed.substr(dir_part.size());

    DIR *d = opendir(
            fs_path(resolve(dir_part.empty() ? "." : dir_part)).c_str());
    if (!d) {
        return;
    }
    while (dirent *e = readdir(d)) {
        if (e->d_name[0] == '.'
            || strncasecmp(e->d_name, base.data(), base.size()) != 0) {
            continue;
        }
        bool dir = e->d_type == DT_DIR;
        if (dirs_only && !dir) {
            continue;
        }
        std::string candidate =
                std::string(dir_part) + e->d_name + (dir ? "/" : "");
        add(candidate.c_str());
    }
    closedir(d);
}

// ── Commands ────────────────────────────────────────────────────────
int cmd_help(int, char **) {
    const console_cmd_t *const *cmds;
    int n = console_commands(&cmds);
    for (int i = 0; i < n; i++) {
        std::printf("  %-6s %-22s %s\n", cmds[i]->name, cmds[i]->usage,
                    cmds[i]->help);
    }
    std::printf(
            "  Paths are relative to the working directory; Tab completes,\n");
    std::printf("  up/down recall, PgUp/PgDn page the output, Return on an\n");
    std::printf("  empty line redraws the screen.\n");
    return 0;
}

int cmd_cd(int argc, char **argv) {
    std::string abs = resolve(argc > 1 ? argv[1] : "/Presets");
    if (!is_dir(fs_path(abs))) {
        std::printf("cd: no folder %s\n", abs.c_str());
        return 1;
    }
    g_cwd = abs;
    show_prompt();
    return 0;
}

int cmd_pwd(int, char **) {
    std::printf("%s\n", g_cwd.c_str());
    return 0;
}

int cmd_ls(int argc, char **argv) {
    std::string abs = resolve(argc > 1 ? argv[1] : ".");
    std::string fs  = fs_path(abs);
    DIR *d          = opendir(fs.c_str());
    if (!d) {
        std::printf("ls: no folder %s\n", abs.c_str());
        return 1;
    }
    int n = 0;
    while (dirent *e = readdir(d)) {
        if (e->d_name[0] == '.') {
            continue;
        }
        if (e->d_type == DT_DIR) {
            std::printf("  %s/\n", e->d_name);
        } else {
            struct stat st;
            bool ok = stat((fs + "/" + e->d_name).c_str(), &st) == 0;
            std::printf("  %-40s %6ld\n", e->d_name,
                        ok ? static_cast<long>(st.st_size) : -1L);
        }
        n++;
    }
    closedir(d);
    if (n == 0) {
        std::printf("  (empty)\n");
    }
    return 0;
}

int cmd_load(int argc, char **argv) {
    if (argc != 2) {
        std::printf("usage: load <file>\n");
        return 1;
    }
    std::string abs = resolve(argv[1]), error;
    preset_t p;
    if (!preset_file::read(fs_path(abs), p, error)) {
        std::printf("load: %s\n", error.c_str());
        return 1;
    }
    if (!voice_alloc_set_preset(g_part, &p)) {
        std::printf("load: the synth did not answer\n");
        return 1;
    }
    set_current(abs);
    std::printf("loaded %s\n", abs.c_str());
    return 0;
}

int cmd_init(int, char **) {
    preset_t p;
    preset_init(&p);
    if (!voice_alloc_set_preset(g_part, &p)) {
        std::printf("init: the synth did not answer\n");
        return 1;
    }
    set_current("init preset");
    std::printf("loaded the init preset\n");
    return 0;
}

int cmd_save(int argc, char **argv) {
    if (argc != 2) {
        std::printf("usage: save <file>\n");
        return 1;
    }
    std::string abs      = resolve(argv[1]), error;
    const std::string fs = fs_path(abs);
    const size_t slash   = fs.rfind('/');
    const std::string folder =
            slash == std::string::npos ? std::string(".") : fs.substr(0, slash);
    std::string name = slash == std::string::npos ? fs : fs.substr(slash + 1);
    if (name.size() > 5
        && strcasecmp(name.c_str() + name.size() - 5, ".toml") == 0) {
        name.resize(name.size() - 5);
    }
    struct stat st;
    if (stat(fs.c_str(), &st) != 0) {
        // a new name, so the rule judges it. A preset already saved keeps
        // the name it has, or nothing could save over it again.
        if (const char *refusal =
                    preset_name_refusal(folder.c_str(), name.c_str())) {
            std::printf("save: %s\n", refusal);
            return 1;
        }
    }
    preset_t p;
    if (!voice_alloc_get_preset(g_part, &p)) {
        std::printf("save: the synth did not answer\n");
        return 1;
    }
    const bool saved = [&] {
        const save_sound::Hold writing;
        return preset_file::save(fs, p, error);
    }();
    if (!saved) {
        std::printf("save: %s\n", error.c_str());
        return 1;
    }
    set_current(abs);
    std::printf("saved %s\n", abs.c_str());
    return 0;
}

int cmd_rm(int argc, char **argv) {
    if (argc != 2) {
        std::printf("usage: rm <file>\n");
        return 1;
    }
    std::string abs = resolve(argv[1]), fs = fs_path(abs);
    const save_sound::Hold writing;
    if (is_dir(fs) || std::remove(fs.c_str()) != 0) {
        std::printf("rm: no file %s\n", abs.c_str());
        return 1;
    }
    std::printf("removed %s\n", abs.c_str());
    return 0;
}

int cmd_mkdir(int argc, char **argv) {
    if (argc != 2) {
        std::printf("usage: mkdir <folder>\n");
        return 1;
    }
    std::string abs = resolve(argv[1]);
    const save_sound::Hold writing;
    if (mkdir(fs_path(abs).c_str(), 0775) != 0) {
        std::printf("mkdir: cannot create %s\n", abs.c_str());
        return 1;
    }
    return 0;
}

int cmd_rmdir(int argc, char **argv) {
    if (argc != 2) {
        std::printf("usage: rmdir <folder>\n");
        return 1;
    }
    std::string abs = resolve(argv[1]);
    const save_sound::Hold writing;
    if (abs == g_cwd || rmdir(fs_path(abs).c_str()) != 0) {
        std::printf("rmdir: cannot remove %s (not empty, or in use)\n",
                    abs.c_str());
        return 1;
    }
    return 0;
}

int cmd_preset(int, char **) {
    preset_t p;
    if (!voice_alloc_get_preset(g_part, &p)) {
        std::printf("preset: the synth did not answer\n");
        return 1;
    }
    std::printf("# %s\n%s", g_current.c_str(), preset_file::to_text(p).c_str());
    std::fflush(stdout);
    return 0;
}

int cmd_ble(int, char **) {
    ble_midi_console_status();
    return 0;
}

int cmd_sync(int, char **) {
    voice_alloc_sync();
    std::printf("every part's preset goes out as CCs to every surface\n");
    return 0;
}

// The part the preset commands act on, and MIDI channel that plays it.
int cmd_part(int argc, char **argv) {
    if (argc == 1) {
        std::printf("part %d, on MIDI channel %d\n", g_part + 1, g_part + 1);
        return 0;
    }
    const int n = std::atoi(argv[1]);
    if (n < 1 || n > SoundEngine::channel_count) {
        std::printf("part: 1 to %d\n", SoundEngine::channel_count);
        return 1;
    }
    g_part = n - 1;
    set_current("init preset"); // the part's own preset names itself below
    std::printf("part %d, on MIDI channel %d\n", g_part + 1, g_part + 1);
    return 0;
}

const console_cmd_t commands[] = {
        {"help", "", "list the commands", cmd_help, nullptr},
        {"cd", "[folder]", "change folder (default /Presets)", cmd_cd,
         complete_dir},
        {"pwd", "", "print the working folder", cmd_pwd, nullptr},
        {"ls", "[folder]", "list a folder", cmd_ls, complete_dir},
        {"mkdir", "<folder>", "create a folder", cmd_mkdir, complete_dir},
        {"rmdir", "<folder>", "remove an empty folder", cmd_rmdir,
         complete_dir},
        {"load", "<file>", "load a preset file", cmd_load, complete_path},
        {"init", "", "load the init preset", cmd_init, nullptr},
        {"save", "<file>", "save the active preset to a file", cmd_save,
         complete_path},
        {"rm", "<file>", "delete a file", cmd_rm, complete_path},
        {"preset", "", "print the active preset as a preset file", cmd_preset,
         nullptr},
        {"ble", "", "BLE MIDI status; re-advertise if needed", cmd_ble,
         nullptr},
        {"sync", "", "send every part's preset as CCs to the surfaces",
         cmd_sync, nullptr},
        {"part", "[n]", "the part the preset commands act on", cmd_part,
         nullptr},
};

} // namespace

// ── Shared with the other command files (cli_shell.hpp) ─────────────
std::string resolve(std::string_view arg) {
    std::string joined = (!arg.empty() && arg.front() == '/')
                                 ? std::string(arg)
                                 : g_cwd + "/" + std::string(arg);
    std::vector<std::string> parts;
    size_t start = 0;
    while (start <= joined.size()) {
        size_t end = joined.find('/', start);
        if (end == std::string::npos) {
            end = joined.size();
        }
        std::string part = joined.substr(start, end - start);
        if (part == "..") {
            if (!parts.empty()) {
                parts.pop_back();
            }
        } else if (!part.empty() && part != ".") {
            parts.push_back(std::move(part));
        }
        start = end + 1;
    }
    std::string out;
    for (const std::string &part : parts) {
        out += "/" + part;
    }
    return out.empty() ? "/" : out;
}

std::string fs_path(std::string_view abs) {
    return std::string(STORAGE_ROOT)
           + (abs == "/" ? std::string() : std::string(abs));
}

void set_current(std::string_view name) {
    g_current = std::string(name);
    show_status();
}

int part() {
    return g_part;
}

void complete_path(int argi, const char *prefix, void (*add)(const char *)) {
    if (argi == 1) {
        complete_entries(prefix, add, false);
    }
}

void complete_dir(int argi, const char *prefix, void (*add)(const char *)) {
    if (argi == 1) {
        complete_entries(prefix, add, true);
    }
}

} // namespace cli

void cli_init(void) {
    cli::register_commands(cli::commands);
    cli::register_bank_commands();
    cli_system_init();
    cli_csp_init();
    // A Program Change names its preset on the status bar.
    library::set_preset_listener([](const char *path) {
        cli::set_current(path ? std::string("/") + path
                              : std::string("init preset"));
    });
    const char *startup = storage_startup_preset();
    cli::set_current(startup[0] ? std::string("/") + startup
                                : std::string("init preset"));
    cli::show_prompt();
}
