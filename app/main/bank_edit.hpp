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
// messages are two fronts to these functions: each makes an Edit of what it
// was given, and apply() does it.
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

// Where a move or a copy lands when something is at the row. The numbers
// are the wire's.
enum class Landing : uint8_t {
    replace = 0, // what is at the row goes: its file, or its folder, is
                 // deleted
    insert = 1,  // what is at the row, and what follows it without a gap, moves
                 // one row: toward the row a move within the table left, which
                 // takes the last of them, and down otherwise
};

// Why an edit was not done. The numbers are the wire's
// (docs/midi_schema.md, "The library").
enum class Fault : uint8_t {
    none       = 0,
    storage    = 1, // a file, a folder or banks.toml did not read or write
    no_section = 2, // the number is no section's
    no_bank    = 3, // no bank is at the number
    no_row     = 4, // a row is 0 … 127
    empty      = 5, // nothing is at the row
    occupied   = 6, // a bank is at the row already
    name       = 7, // the rule of names refuses it (storage_name.hpp)
    name_taken = 8, // the table has the name at another row
    full       = 9, // no row is empty to push down into
};

struct Outcome {
    Fault fault = Fault::none;
    // The fault, in the console's words; of a scan that went well, what it
    // took in.
    std::string words;

    explicit operator bool() const {
        return fault == Fault::none;
    }
};

// One edit, as the console types it and a SysEx frame carries it.
struct Edit {
    enum class Kind : uint8_t {
        save,
        clear,
        rename,
        move,
        copy,
        new_bank,
        clear_bank,
        rename_bank,
        move_bank,
        scan,
    };

    Kind kind;
    Row at{}; // the row; of a bank's edit the bank alone, of a move or a
              // copy the row it is from
    Row to{}; // of a move or a copy
    Landing landing = Landing::replace;
    std::string name{}; // of a save, a rename and a new bank
};

// Does an edit. `sound` is the preset a save puts at its row, and is not
// read by another edit.
Outcome apply(const std::string &root, const Edit &edit, const preset_t *sound);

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
