// banks.hpp — the bank table: MIDI Bank Select and Program Change → preset files
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// docs/storage_format.md "Banks". What MIDI numbers is what the storage
// holds:
//
//   a section   the higher half of Bank Select (CC 0)   a folder of Presets
//   a bank      the lower half (CC 32)                  a folder of its section's
//   a preset    a Program Change                        a file of its bank's
//
// A section has 128 rows for banks and a bank 128 rows for presets, and a
// row may be empty. banks.toml holds which bank and which preset is at
// which row, by name: the folder and the file are found from the names.
// This module is the table and its file; what is done to the table is
// bank_edit.hpp.
//
// Plain C++ with stdio: the host test (app/test) uses it too.

#pragma once

#include <array>
#include <map>
#include <optional>
#include <string>
#include <string_view>

namespace banks {

// A section's banks and a bank's presets are at rows 0 … 127.
inline constexpr int rows     = 128;
inline constexpr int max_bank = rows * rows - 1; // section × 128 + row

inline constexpr std::string_view presets_folder = "Presets";
inline constexpr std::string_view preset_suffix  = ".toml";

// Whose the banks are. A section's name is its folder's.
struct Section {
    int number;
    std::string_view name;
};

inline constexpr int users_section = 2;

inline constexpr std::array<Section, 4> sections = {{
        {0, "GM"},      // General MIDI's programs, at the standard's numbers
        {1, "Factory"}, // the presets the synth is shipped with
        {users_section, "User"}, // the player's own
        {127, "Tests"}, // the lab's, which its scripts choose by number
}};

constexpr int section_of(int bank) {
    return bank >> 7;
}

constexpr int row_of(int bank) {
    return bank & 0x7F;
}

constexpr int bank_number(int section, int row) {
    return section << 7 | row;
}

// A section's name; nothing for a number no section has.
constexpr std::optional<std::string_view> section_name(int section) {
    for (const Section &known : sections) {
        if (known.number == section) {
            return known.name;
        }
    }
    return std::nullopt;
}

struct Bank {
    std::string name;                    // its folder's, in its section's
    std::map<int, std::string> programs; // row → the preset's name
};

// Bank number → bank: the rows of every section that hold a bank.
using BankMap = std::map<int, Bank>;

// Read banks.toml text. Unknown keys are ignored, as are banks of a
// section that is not there and rows outside 0 … 127.
bool parse(std::string_view text, BankMap &banks, std::string &error);

// Read a banks file. A missing file is an empty table, not an error.
bool read(const std::string &path, BankMap &banks, std::string &error);

// The file text for banks.
std::string to_text(const BankMap &banks);

// Save banks to path the safe way.
bool save(const std::string &path, const BankMap &banks, std::string &error);

// A bank as it is shown: "Factory/Pads".
std::string title(int number, const Bank &bank);

// A bank's folder, from the storage's root: "Presets/Factory/Pads".
std::string folder(int number, const Bank &bank);

// A preset's file in a bank's folder: "Presets/Factory/Pads/Supersaw.toml".
std::string preset_path(int number, const Bank &bank, std::string_view preset);

// The file of the preset at a bank's row; nothing where the bank is not
// there or the row is empty.
std::optional<std::string> program_path(const BankMap &banks, int bank,
                                        int program);

} // namespace banks
