// library_test.cpp — the banks and their programs as SysEx frames, built
// and read back
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// Reads the frames as a surface does, with a reader of its own, and checks
// that what comes out is what went in: every bank and program under its
// number, whatever the names hold and however many frames it takes.

#include <cstdio>
#include <map>
#include <string>
#include <vector>

#include "library_core.hpp"

namespace {

int failures;

void check(bool ok, const std::string &what) {
    if (!ok) {
        std::printf("FAIL %s\n", what.c_str());
        failures++;
    }
}

// ── A surface's reader ──────────────────────────────────────────────
struct ReadProgram {
    std::string name;
    bool users;
    bool operator==(const ReadProgram &) const = default;
};

struct ReadBank {
    std::string name;
    int programs = 0;
    std::map<int, ReadProgram> listed;
};

struct Reader {
    std::map<int, ReadBank> banks;
    int ended_with = -1;

    static int number(const library::Frame &frame, std::size_t at) {
        return frame[at] << 7 | frame[at + 1];
    }

    static std::vector<uint8_t> unpacked(const library::Frame &frame,
                                         std::size_t from) {
        const std::span<const uint8_t> packed(frame.data() + from,
                                              frame.size() - 1 - from);
        std::vector<uint8_t> stored(packed.size());
        const auto size = file_dump::decode(packed, stored);
        check(size.has_value(), "a frame's packed part unpacks");
        stored.resize(size.value_or(0));
        return stored;
    }

    void read(const library::Frame &frame) {
        check(frame.size() >= 6 && frame.size() <= library::payload_max + 2,
              "a frame is no longer than a SysEx frame may be");
        check(frame.front() == 0xF0 && frame.back() == 0xF7,
              "a frame is F0 to F7");
        for (std::size_t at = 1; at + 1 < frame.size(); at++) {
            check(frame[at] < 0x80, "a frame's bytes are seven bits");
        }
        check(std::equal(library::signature.begin(), library::signature.end(),
                         frame.begin() + 1),
              "a frame has the signature");
        switch (frame[4]) {
        case library::op_bank: {
            ReadBank &bank                  = banks[number(frame, 5)];
            bank.programs                   = number(frame, 7);
            const std::vector<uint8_t> name = unpacked(frame, 9);
            bank.name.assign(name.begin(), name.end());
            break;
        }
        case library::op_programs: {
            ReadBank &bank                     = banks[number(frame, 5)];
            int program                        = frame[7];
            const std::vector<uint8_t> entries = unpacked(frame, 8);
            for (std::size_t at = 0; at < entries.size();) {
                const bool users = entries[at++] & library::flag_users;
                std::string name;
                while (at < entries.size() && entries[at] != 0) {
                    name += static_cast<char>(entries[at++]);
                }
                check(at < entries.size(), "an entry ends with a zero");
                at++;
                check(!bank.listed.contains(program),
                      "a program is listed once");
                bank.listed[program++] = {name, users};
            }
            break;
        }
        case library::op_banks_end:
            ended_with = number(frame, 5);
            break;
        default:
            check(false, "a frame has an op of the library's");
        }
    }
};

library::Frame payload_as_frame(std::initializer_list<uint8_t> payload) {
    return library::Frame(payload);
}

void check_names() {
    const library::Program factory =
            library::program_of("Presets/Factory/Keys/Polysynth.toml");
    check(factory.name == "Polysynth" && !factory.users,
          "a factory preset's name, and that it is not the user's");
    const library::Program users =
            library::program_of("Presets/User/Pads/Blå is 100%.toml");
    check(users.name == "Blå is 100%" && users.users,
          "a user's preset's name, outside ASCII, and that it is the user's");
    check(library::program_of("odd").name == "odd",
          "a path with no folder and no suffix is its own name");

    check(library::fitting("abc", 3) == "abc"
                  && library::fitting("abc", 2) == "ab",
          "a text is cut to the bytes there are");
    check(library::fitting("blå", 3) == "bl"
                  && library::fitting("blå", 4) == "blå",
          "and never inside a character");
    check(library::fitting("a𝄞", 4) == "a" && library::fitting("a𝄞", 5) == "a𝄞",
          "of four bytes either");
}

void check_requests() {
    const library::Frame banks = payload_as_frame({0x7D, 0x4E, 0x4F, 0x40});
    const auto asked           = library::request_of(banks);
    check(asked && asked->kind == library::Request::Kind::banks,
          "a banks request is read");
    const library::Frame programs =
            payload_as_frame({0x7D, 0x4E, 0x4F, 0x42, 0x01, 0x02});
    const auto of_bank = library::request_of(programs);
    check(of_bank && of_bank->kind == library::Request::Kind::programs
                  && of_bank->bank == 130,
          "a programs request is read with its bank");
    for (const library::Frame &none :
         {payload_as_frame({0x7D, 0x4E, 0x4F, 0x42, 0x01}),
          payload_as_frame({0x7D, 0x4E, 0x4F, 0x10}),
          payload_as_frame({0x7D, 0x4E, 0x4F}),
          payload_as_frame({0x7E, 0x00, 0x07, 0x40}),
          payload_as_frame({0x7D, 0x4E, 0x4F, 0x41, 0x00, 0x01, 0x00, 0x00})}) {
        check(!library::request_of(none),
              "what is no request is not read as one");
    }
}

// A bank's programs through the frames and back.
void check_bank(int number, const std::string &name,
                const std::vector<std::string> &paths) {
    const std::string what = "bank " + std::to_string(number) + " ("
                             + std::to_string(paths.size()) + " programs)";
    std::vector<library::Program> programs;
    for (const std::string &path : paths) {
        programs.push_back(library::program_of(path));
    }
    Reader reader;
    reader.read(
            library::bank_frame(number, static_cast<int>(paths.size()), name));
    const std::vector<library::Frame> frames =
            library::programs_frames(number, programs);
    for (const library::Frame &frame : frames) {
        reader.read(frame);
    }
    reader.read(library::banks_end_frame(1));

    check(reader.banks.size() == 1 && reader.banks.contains(number),
          what + ": the bank comes under its number");
    const ReadBank &bank = reader.banks[number];
    check(bank.name == library::fitting(name, library::bank_name_max),
          what + ": its name");
    check(bank.programs == static_cast<int>(paths.size()),
          what + ": its count of programs");
    check(bank.listed.size() == paths.size(), what + ": every program listed");
    for (std::size_t program = 0; program < paths.size(); program++) {
        const library::Program &sent = programs[program];
        const ReadProgram expected   = {
                std::string(
                        library::fitting(sent.name, library::programs_max - 2)),
                sent.users};
        check(bank.listed.contains(static_cast<int>(program))
                      && bank.listed.at(static_cast<int>(program)) == expected,
              what + ": program " + std::to_string(program));
    }
    check(reader.ended_with == 1, what + ": the end says how many banks");
    std::printf("%s: %zu frames\n", what.c_str(), frames.size() + 2);
}

} // namespace

int main() {
    check_names();
    check_requests();

    check_bank(0, "General MIDI", {});
    check_bank(1, "Factory",
               {"Presets/Factory/Pads/Supersaw.toml",
                "Presets/Factory/Keys/Polysynth.toml",
                "Presets/Factory/Basses/PowerBass.toml"});
    check_bank(16383, "Blå timen, natt til søndag",
               {"Presets/User/Pads/Blå is 100%.toml", "Presets/User/FX/雨.toml",
                "Presets/Factory/Leads/a.toml"});

    // A full bank of the longest names the storage takes, 64 characters of
    // three bytes: a name to a frame, and none lost.
    std::vector<std::string> longest;
    for (int program = 0; program < 128; program++) {
        std::string name = std::to_string(program);
        while (name.size() < 64 * 3) {
            name += "雨";
        }
        longest.push_back("Presets/User/Pads/" + name.substr(0, 64 * 3)
                          + ".toml");
    }
    check_bank(2, std::string(300, 'n'), longest);

    // A full bank of ordinary names: a dozen to a frame.
    std::vector<std::string> ordinary;
    for (int program = 0; program < 128; program++) {
        ordinary.push_back("Presets/User/Keys/A Preset Of Mine "
                           + std::to_string(program) + ".toml");
    }
    check_bank(3, "User", ordinary);

    // Names longer than a frame has room for are cut, not dropped.
    check_bank(4, "Long",
               {"Presets/User/Keys/" + std::string(400, 'x') + ".toml",
                "Presets/User/Keys/after.toml"});

    std::printf("library: %s (%d failures)\n", failures ? "FAIL" : "ALL PASS",
                failures);
    return failures ? 1 : 0;
}
