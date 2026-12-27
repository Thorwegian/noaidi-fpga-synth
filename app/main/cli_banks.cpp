// cli_banks.cpp — the serial console's bank commands
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// bank                              list the banks
// bank <bank>                       list a bank's presets
// bank new <bank> <name>            an empty bank at the row
// bank save <row> <name>            the part's sound to the row, under the
//                                   name; what was at the row is replaced
// bank clear <bank>|<row>           empty the row: the preset's file, or
//                                   the bank's folder, is deleted
// bank rename <bank>|<row> <name>
// bank move <from> <to> [insert]    a preset or a bank to another row
// bank copy <from> <to> [insert]    a preset to another row
// bank scan                         take in what was changed in the file
//                                   system by hand
//
// <bank> is a section and a row of it, the two halves of Bank Select: 1/8.
// <row> is a bank and a program of it: 1/8/3. A move or a copy replaces
// what is at <to>, and with "insert" pushes it on instead.
//
// The edits themselves are bank_edit.hpp's, done through library.hpp as a
// surface's SysEx messages are: here they are typed and their outcome
// printed.

#include "cli_shell.hpp"

#include <array>
#include <charconv>
#include <cstdio>
#include <cstring>
#include <optional>
#include <string>
#include <string_view>

#include "bank_edit.hpp"
#include "banks.hpp"
#include "library.hpp"
#include "storage.h"

namespace cli {

namespace {

const std::string root = STORAGE_ROOT;

// What an argument names: a bank, or with a program a row of it.
struct Place {
    int bank;
    std::optional<int> program;

    banks::Row row() const {
        return {bank, program.value_or(0)};
    }
};

// "1/8" or "1/8/3": two or three numbers of 0 … 127 with strokes between.
std::optional<Place> place_of(std::string_view text) {
    std::array<int, 3> numbers = {};
    std::size_t count          = 0;
    while (true) {
        const std::size_t stroke    = text.find('/');
        const std::string_view part = text.substr(0, stroke);
        int number                  = 0;
        const auto [end, fault] =
                std::from_chars(part.data(), part.data() + part.size(), number);
        if (count == numbers.size() || fault != std::errc()
            || end != part.data() + part.size() || number < 0
            || number >= banks::rows) {
            return std::nullopt;
        }
        numbers[count++] = number;
        if (stroke == std::string_view::npos) {
            break;
        }
        text.remove_prefix(stroke + 1);
    }
    if (count < 2) {
        return std::nullopt;
    }
    return Place{banks::bank_number(numbers[0], numbers[1]),
                 count == 3 ? std::optional(numbers[2]) : std::nullopt};
}

std::string label(int bank) {
    return std::to_string(banks::section_of(bank)) + "/"
           + std::to_string(banks::row_of(bank));
}

bool load(banks::BankMap &map) {
    std::string error;
    if (!banks::read(root + "/banks.toml", map, error)) {
        std::printf("bank: banks.toml: %s\n", error.c_str());
        return false;
    }
    return true;
}

void list_banks(const banks::BankMap &map) {
    if (map.empty()) {
        std::printf("  no banks\n");
    }
    for (const auto &[number, bank] : map) {
        std::printf("  %-8s %-28s %3zu preset%s\n", label(number).c_str(),
                    banks::title(number, bank).c_str(), bank.programs.size(),
                    bank.programs.size() == 1 ? "" : "s");
    }
}

void list_presets(int number, const banks::Bank &bank) {
    std::printf("  %s  %s\n", label(number).c_str(),
                banks::title(number, bank).c_str());
    if (bank.programs.empty()) {
        std::printf("  (empty)\n");
    }
    for (const auto &[row, preset] : bank.programs) {
        std::printf("  %3d  %s\n", row, preset.c_str());
    }
}

// Does an edit (library.hpp) and prints what it came to: its fault, or the
// bank it changed as it is now, or the banks where it changed those.
int edit(const banks::Edit &edit, std::optional<int> bank) {
    const banks::Outcome outcome = library::edit(edit, part());
    if (!outcome) {
        std::printf("bank: %s\n", outcome.words.c_str());
        return 1;
    }
    if (!outcome.words.empty()) {
        std::printf("%s\n", outcome.words.c_str());
    }
    banks::BankMap map;
    if (!load(map)) {
        return 1;
    }
    if (edit.kind == banks::Edit::Kind::save) {
        set_current("/"
                    + banks::program_path(map, edit.at.bank, edit.at.program)
                              .value_or(edit.name));
    }
    if (bank && map.contains(*bank)) {
        list_presets(*bank, map.at(*bank));
    } else {
        list_banks(map);
    }
    return 0;
}

int usage() {
    std::printf(
            "usage: bank [<bank> | new <bank> <name> | save <row> <name> |\n"
            "             clear <bank>|<row> | rename <bank>|<row> <name> |\n"
            "             move <from> <to> [insert] |\n"
            "             copy <from> <to> [insert] | scan]\n"
            "       <bank> is section/row, 1/8; <row> is "
            "section/row/program, 1/8/3\n");
    return 1;
}

int cmd_bank(int argc, char **argv) {
    using Kind = banks::Edit::Kind;
    banks::BankMap map;
    if (argc == 1) {
        if (!load(map)) {
            return 1;
        }
        list_banks(map);
        return 0;
    }
    const std::string_view op = argv[1];
    if (op == "scan" && argc == 2) {
        return edit({.kind = Kind::scan}, std::nullopt);
    }
    const std::optional<Place> first = place_of(argv[argc == 2 ? 1 : 2]);
    if (!first) {
        return usage();
    }
    // The bank whose presets an edit of a preset changes, to show.
    const std::optional<int> shown =
            first->program ? std::optional(first->bank) : std::nullopt;
    const char *const name = argc > 3 ? argv[3] : "";
    if (argc == 2 && !first->program) {
        if (!load(map)) {
            return 1;
        }
        if (!map.contains(first->bank)) {
            std::printf("bank: no bank is at %s\n", argv[1]);
            return 1;
        }
        list_presets(first->bank, map.at(first->bank));
        return 0;
    }
    if (op == "new" && argc == 4 && !first->program) {
        return edit({.kind = Kind::new_bank, .at = first->row(), .name = name},
                    shown);
    }
    if (op == "save" && argc == 4 && first->program) {
        return edit({.kind = Kind::save, .at = first->row(), .name = name},
                    shown);
    }
    if (op == "clear" && argc == 3) {
        return edit({.kind = first->program ? Kind::clear : Kind::clear_bank,
                     .at   = first->row()},
                    shown);
    }
    if (op == "rename" && argc == 4) {
        return edit({.kind = first->program ? Kind::rename : Kind::rename_bank,
                     .at   = first->row(),
                     .name = name},
                    shown);
    }
    const bool copy = op == "copy";
    if ((op == "move" || copy)
        && (argc == 4
            || (argc == 5 && std::string_view(argv[4]) == "insert"))) {
        const std::optional<Place> second = place_of(argv[3]);
        if (!second || first->program.has_value() != second->program.has_value()
            || (copy && !first->program)) {
            return usage();
        }
        return edit({.kind    = copy             ? Kind::copy
                                : first->program ? Kind::move
                                                 : Kind::move_bank,
                     .at      = first->row(),
                     .to      = second->row(),
                     .landing = argc == 5 ? banks::Landing::insert
                                          : banks::Landing::replace},
                    second->program ? std::optional(second->bank)
                                    : std::nullopt);
    }
    return usage();
}

void complete_bank(int argi, const char *prefix, void (*add)(const char *)) {
    static constexpr std::array<std::string_view, 7> ops = {
            "new", "save", "clear", "rename", "move", "copy", "scan"};
    if (argi != 1) {
        return;
    }
    for (const std::string_view op : ops) {
        if (op.starts_with(prefix)) {
            add(op.data());
        }
    }
}

const console_cmd_t commands[] = {
        {"bank", "[<bank> | <op> ...]", "list and edit the banks (banks.toml)",
         cmd_bank, complete_bank},
};

} // namespace

void register_bank_commands() {
    register_commands(commands);
}

} // namespace cli
