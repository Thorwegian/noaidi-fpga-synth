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

// An edit's frame, as a surface builds it: the op, its plain fields, and a
// name packed to the frame's end.
library::Frame edit_payload(uint8_t op, std::initializer_list<uint8_t> fields,
                            std::string_view name = {}) {
    library::Frame payload = {0x7D, 0x4E, 0x4F, op};
    payload.insert(payload.end(), fields);
    const std::size_t at = payload.size();
    payload.resize(at + file_dump::encoded_size(name.size()));
    file_dump::encode(
            {reinterpret_cast<const uint8_t *>(name.data()), name.size()},
            std::span(payload).subspan(at));
    return payload;
}

void check_edits() {
    using Kind      = banks::Edit::Kind;
    const auto save = library::request_of(
            edit_payload(0x45, {3, 0x01, 0x08, 5}, "Blå timen"));
    check(save && save->kind == library::Request::Kind::edit && save->op == 0x45
                  && save->channel == 3 && save->edit.kind == Kind::save
                  && save->edit.at.bank == 136 && save->edit.at.program == 5
                  && save->edit.name == "Blå timen",
          "a save is read: the channel, the row and the name");
    const auto clear =
            library::request_of(edit_payload(0x46, {0x02, 0x08, 127}));
    check(clear && clear->edit.kind == Kind::clear && clear->edit.at.bank == 264
                  && clear->edit.at.program == 127,
          "a clear is read");
    const auto rename =
            library::request_of(edit_payload(0x47, {0x01, 0x08, 1}, "Nova"));
    check(rename && rename->edit.kind == Kind::rename
                  && rename->edit.at.program == 1
                  && rename->edit.name == "Nova",
          "a rename is read");
    const auto move = library::request_of(
            edit_payload(0x48, {1, 0x01, 0x08, 2, 0x02, 0x08, 0}));
    check(move && move->edit.kind == Kind::move
                  && move->edit.landing == banks::Landing::insert
                  && move->edit.at.bank == 136 && move->edit.at.program == 2
                  && move->edit.to.bank == 264 && move->edit.to.program == 0,
          "a move is read: how it lands, where from and where to");
    const auto copy = library::request_of(
            edit_payload(0x49, {0, 0x01, 0x08, 2, 0x01, 0x08, 3}));
    check(copy && copy->edit.kind == Kind::copy
                  && copy->edit.landing == banks::Landing::replace
                  && copy->edit.to.program == 3,
          "a copy is read");
    const auto fresh =
            library::request_of(edit_payload(0x4A, {0x02, 0x0C}, "Choirs"));
    check(fresh && fresh->edit.kind == Kind::new_bank
                  && fresh->edit.at.bank == 268 && fresh->edit.name == "Choirs",
          "a new bank is read");
    const auto gone = library::request_of(edit_payload(0x4B, {0x02, 0x0C}));
    check(gone && gone->edit.kind == Kind::clear_bank
                  && gone->edit.at.bank == 268,
          "a bank's clear is read");
    const auto named =
            library::request_of(edit_payload(0x4C, {0x02, 0x0C}, "Voices"));
    check(named && named->edit.kind == Kind::rename_bank
                  && named->edit.name == "Voices",
          "a bank's rename is read");
    const auto moved = library::request_of(
            edit_payload(0x4D, {0, 0x02, 0x0C, 0x01, 0x0D}));
    check(moved && moved->edit.kind == Kind::move_bank
                  && moved->edit.at.bank == 268 && moved->edit.to.bank == 141,
          "a bank's move is read");
    const auto scan = library::request_of(edit_payload(0x4E, {}));
    check(scan && scan->edit.kind == Kind::scan, "a scan is read");

    for (const library::Frame &none :
         {edit_payload(0x46, {0x02, 0x08}),             // no program
          edit_payload(0x46, {0x02, 0x08, 1, 0}),       // one too many
          edit_payload(0x45, {16, 0x01, 0x08, 5}, "x"), // no channel 17
          edit_payload(0x48, {2, 0x01, 0x08, 2, 0x02, 0x08, 0}), // no landing 2
          edit_payload(0x48, {1, 0x01, 0x08, 2}),                // half a move
          edit_payload(0x4D, {0, 0x02, 0x0C}), edit_payload(0x4E, {0}),
          edit_payload(0x4F, {0x45, 0}), // an outcome is the synth's to send
          edit_payload(0x50, {})}) {     // and so is a changed
        check(!library::request_of(none),
              "an edit's frame that is not whole is not read as one");
    }

    // The synth's two frames about an edit.
    const library::Frame outcome = library::outcome_frame(
            0x45, {banks::Fault::name_taken, "Factory/Pads has Galaxy at 1"});
    std::string words(file_dump::stored_size(outcome.size() - 8).value_or(0),
                      '\0');
    file_dump::decode(
            std::span(outcome).subspan(7, outcome.size() - 8),
            std::span(reinterpret_cast<uint8_t *>(words.data()), words.size()));
    check(outcome.front() == 0xF0 && outcome.back() == 0xF7
                  && outcome[4] == 0x4F && outcome[5] == 0x45 && outcome[6] == 8
                  && words == "Factory/Pads has Galaxy at 1",
          "an outcome names its op, its fault and the fault in words");
    check(library::outcome_frame(0x46, {}).size() == 8,
          "an outcome of an edit that was done has no words");
    check(library::outcome_frame(
                  0x46, {banks::Fault::storage, std::string(1000, 'x')})
                          .size()
                  <= library::payload_max + 2,
          "words longer than a frame are cut to it");
    check(library::changed_frame()
                  == library::Frame{0xF0, 0x7D, 0x4E, 0x4F, 0x50, 0xF7},
          "a changed has no fields");
}

// A bank's rows through the frames and back. A row with no name is empty.
void check_bank(int number, const std::string &name,
                const std::vector<std::string> &names, bool users = false) {
    const std::string what = "bank " + std::to_string(number) + " ("
                             + std::to_string(names.size()) + " rows)";
    std::vector<library::Program> programs;
    for (const std::string &row : names) {
        programs.push_back({row, users});
    }
    Reader reader;
    reader.read(
            library::bank_frame(number, static_cast<int>(names.size()), name));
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
    check(bank.programs == static_cast<int>(names.size()),
          what + ": its count of programs");
    check(bank.listed.size() == names.size(), what + ": every row listed");
    for (std::size_t program = 0; program < names.size(); program++) {
        const library::Program &sent = programs[program];
        const ReadProgram expected   = {
                std::string(
                        library::fitting(sent.name, library::programs_max - 2)),
                sent.users};
        check(bank.listed.contains(static_cast<int>(program))
                      && bank.listed.at(static_cast<int>(program)) == expected,
              what + ": row " + std::to_string(program));
    }
    check(reader.ended_with == 1, what + ": the end says how many banks");
    std::printf("%s: %zu frames\n", what.c_str(), frames.size() + 2);
}

} // namespace

int main() {
    check_names();
    check_requests();
    check_edits();

    check_bank(0, "GM/Melodic", {});
    check_bank(136, "Factory/Pads", {"Supersaw", "Polysynth", "PowerBass"});
    check_bank(16383, "Blå timen, natt til søndag", {"Blå is 100%", "雨", "a"},
               true);

    // A bank with gaps: the empty rows come with no name, at their numbers.
    std::vector<std::string> sparse(61);
    sparse[0]  = "Grand Piano";
    sparse[60] = "FrenchHorn";
    check_bank(1, "GM/Melodic", sparse);

    // A full bank of the longest names the storage takes, 64 characters of
    // three bytes: a name to a frame, and none lost.
    std::vector<std::string> longest;
    for (int program = 0; program < 128; program++) {
        std::string name = std::to_string(program);
        while (name.size() < 64 * 3) {
            name += "雨";
        }
        longest.push_back(name.substr(0, 64 * 3));
    }
    check_bank(2, std::string(300, 'n'), longest, true);

    // A full bank of ordinary names: a dozen to a frame.
    std::vector<std::string> ordinary;
    for (int program = 0; program < 128; program++) {
        ordinary.push_back("A Preset Of Mine " + std::to_string(program));
    }
    check_bank(3, "User/Keys", ordinary, true);

    // Names longer than a frame has room for are cut, not dropped.
    check_bank(4, "Long", {std::string(400, 'x'), "after"});

    std::printf("library: %s (%d failures)\n", failures ? "FAIL" : "ALL PASS",
                failures);
    return failures ? 1 : 0;
}
