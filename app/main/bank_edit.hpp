// bank_edit.hpp — what is done to the bank table
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// docs/storage_format.md "Banks". A bank's presets are a table of 128
// rows, and so are a section's banks. These are the things done to such a
// table, as a spreadsheet has them: a save puts a preset at a row and
// replaces what was there, a clear empties a row, and nothing else moves;
// a move or a copy lands on a row and either replaces what is there or
// pushes it down.
//
// Each edit changes the files and folders and banks.toml together, so the
// table and the storage say the same afterwards: a preset's name is its
// file's and a bank's its folder's (banks.hpp). The console and the SysEx
// messages are two fronts to these functions.
//
// Plain C++ with stdio and POSIX, under a root that is given: the host
// test (app/test) runs them in a folder of its own.

#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include "banks.hpp"
#include "preset.h"

namespace banks {

// A row of a bank: a program.
struct Row {
    int bank;
    int program;
};

// Where a move or a copy lands when something is at the row.
enum class Landing : uint8_t {
    replace, // what is at the row goes: its file, or its folder, is deleted
    insert,  // what is at the row, and what follows it without a gap, moves
             // one row: toward the row a move within the table left, which
             // takes the last of them, and down otherwise
};

enum class Fault : uint8_t {
    none,
    storage,    // a file, a folder or banks.toml did not read or write
    no_section, // the number is no section's
    no_bank,    // no bank is at the number
    no_row,     // a row is 0 … 127
    empty,      // nothing is at the row
    occupied,   // a bank is at the row already
    name,       // the rule of names refuses it (storage_name.hpp)
    name_taken, // the table has the name at another row
    full,       // no row is empty to push down into
};

struct Outcome {
    Fault fault = Fault::none;
    std::string words; // the fault, in the console's words

    explicit operator bool() const {
        return fault == Fault::none;
    }
};

// What a scan took in.
struct Taken {
    int banks     = 0; // folders that were no bank's, now banks
    int presets   = 0; // files that were at no row, now at one
    int cleared   = 0; // rows whose file was gone, now empty
    int left_over = 0; // folders and files no row was empty for
};

// ---- a bank's presets ------------------------------------------------------

// The preset goes to the row under the name. What was at the row is
// replaced.
Outcome save(const std::string &root, Row at, std::string_view name,
             const preset_t &preset);

// The row is emptied and its file deleted.
Outcome clear(const std::string &root, Row at);

Outcome rename(const std::string &root, Row at, std::string_view name);

// To another row, of the same bank or of another.
Outcome move(const std::string &root, Row from, Row to, Landing landing);

// A copy takes its preset's name, and where the bank has that name a
// number after it: "Galaxy 2".
Outcome copy(const std::string &root, Row from, Row to, Landing landing);

// ---- a section's banks -----------------------------------------------------

// An empty bank at the number, and its folder.
Outcome new_bank(const std::string &root, int bank, std::string_view name);

// The row is emptied, and the bank's folder deleted with what is in it.
Outcome clear_bank(const std::string &root, int bank);

Outcome rename_bank(const std::string &root, int bank, std::string_view name);

// To another row, of the same section or of another.
Outcome move_bank(const std::string &root, int from, int to, Landing landing);

// ---- what was done by hand -------------------------------------------------

// Takes in what was changed in the file system itself: a folder of a
// section's that is no bank's becomes the bank at the section's first empty
// row, a preset file that is at no row of its bank takes the bank's first
// empty row, and a row whose file is gone is emptied. In the order of the
// names.
Outcome scan(const std::string &root, Taken &taken);

} // namespace banks
