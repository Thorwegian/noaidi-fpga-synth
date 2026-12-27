// bank_edit_test.cpp — host test: what is done to the bank table changes the
// files, the folders and banks.toml together
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
//   make fw-test
//
// Each part runs in a storage of its own, a folder under /tmp, built by the
// edits themselves.
//
//   1. a new bank is a row and a folder; a number of no section, a row that
//      has a bank, a name the rule refuses and a name the section has are
//      refused
//   2. a save puts a preset's file in its bank's folder and its name at the
//      row, with the copyright notice where the preset is the maker's; a
//      save on a row that has a preset replaces it, file and all
//   3. a clear empties the row and deletes the file, and no other row moves
//   4. a rename renames the file
//   5. a move within a bank changes no file: it replaces what is at the
//      row, or pushes it toward the row that was left
//   6. a move to another bank moves the file, and pushes down where it is
//      asked to; a bank with no empty row below refuses
//   7. a copy takes a name the bank does not have
//   8. a bank is renamed, moved and cleared with its folder
//   9. a scan takes in a file and a folder made by hand, and empties the
//      row of a file that was deleted
//  10. an edit as a front makes it (banks::Edit) does what its kind says

#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

#include "bank_edit.hpp"
#include "banks.hpp"
#include "preset_file.h"
#include "safe_file.hpp"

namespace {

using banks::Fault;
using banks::Landing;
using Rows = std::map<int, std::string>;

int failures = 0;

void check(bool ok, const std::string &what) {
    if (!ok) {
        std::printf("FAIL %s\n", what.c_str());
        failures++;
    }
}

constexpr int factory_pads = 136; // 1/8
constexpr int factory_keys = 133; // 1/5
constexpr int users_pads   = 264; // 2/8

// A storage of its own, with the three banks above and nothing in them.
struct Storage {
    std::string root = "/tmp/noaidi_bank_edit_XXXXXX";
    preset_t sound;

    Storage() {
        check(mkdtemp(root.data()) != nullptr, "mkdtemp");
        preset_init(&sound);
        check(bool(banks::new_bank(root, factory_pads, "Pads"))
                      && bool(banks::new_bank(root, factory_keys, "Keys"))
                      && bool(banks::new_bank(root, users_pads, "Pads")),
              "the banks of a storage are made");
    }

    ~Storage() {
        // Whatever a part left: the banks with their folders, then the rest.
        for (const auto &[number, bank] : table()) {
            banks::clear_bank(root, number);
        }
        for (const char *left :
             {"/banks.toml", "/Presets/GM", "/Presets/Factory", "/Presets/User",
              "/Presets/Tests", "/Presets"}) {
            std::remove((root + left).c_str());
        }
        check(rmdir(root.c_str()) == 0, "a storage is left with nothing in it");
    }

    banks::BankMap table() const {
        banks::BankMap map;
        std::string error;
        check(banks::read(root + "/banks.toml", map, error),
              "banks.toml reads: " + error);
        return map;
    }

    Rows rows(int bank) const {
        const banks::BankMap map = table();
        return map.contains(bank) ? map.at(bank).programs : Rows{};
    }

    bool has(const std::string &path) const {
        return access((root + "/" + path).c_str(), F_OK) == 0;
    }

    std::string text(const std::string &path) const {
        return safe_file::read(root + "/" + path).value_or(std::string());
    }

    Fault save(int bank, int program, const char *name) {
        return banks::save(root, {bank, program}, name, sound).fault;
    }

    // A file as a hand puts it there.
    void put(const std::string &path) {
        std::string error;
        check(safe_file::save(root + "/" + path, "format = 1\n", error),
              "a file is put: " + error);
    }
};

void check_new_bank() {
    Storage storage;
    check(storage.table().size() == 3
                  && storage.table().at(users_pads).name == "Pads"
                  && storage.has("Presets/User/Pads")
                  && storage.has("Presets/Factory/Keys"),
          "a new bank is a row and a folder");
    check(banks::new_bank(storage.root, 5 * 128, "Odd").fault
                  == Fault::no_section,
          "a number of no section is refused");
    check(banks::new_bank(storage.root, 16384, "Odd").fault == Fault::no_row
                  && banks::new_bank(storage.root, -1, "Odd").fault
                             == Fault::no_row,
          "and a number that is no bank's");
    check(banks::new_bank(storage.root, factory_pads, "Strings").fault
                  == Fault::occupied,
          "a row that has a bank is refused");
    check(banks::new_bank(storage.root, 140, "a/b").fault == Fault::name
                  && banks::new_bank(storage.root, 140, "").fault
                             == Fault::name,
          "a name the rule refuses is refused");
    const banks::Outcome taken = banks::new_bank(storage.root, 140, "pads");
    check(taken.fault == Fault::name_taken
                  && taken.words == "Factory/Pads is at 1/8",
          "a name the section has, whatever its case, is refused: "
                  + taken.words);
    check(bool(banks::new_bank(storage.root, 2 * 128 + 5, "Keys")),
          "another section may have the name");
    check(storage.table().size() == 4 && !storage.has("Presets/Factory/Odd"),
          "a refusal changes nothing");
}

void check_save_and_clear() {
    Storage storage;
    check(storage.save(factory_pads, 3, "Aurora") == Fault::none
                  && storage.save(users_pads, 0, "Mine") == Fault::none,
          "a save");
    check(storage.rows(factory_pads) == Rows{{3, "Aurora"}}
                  && storage.has("Presets/Factory/Pads/Aurora.toml"),
          "puts the name at the row and the file in the bank's folder");
    check(storage.text("Presets/Factory/Pads/Aurora.toml")
                          .starts_with(preset_file::factory_notice)
                  && storage.text("Presets/User/Pads/Mine.toml")
                             .starts_with("format = "),
          "with the notice where the preset is the maker's, and not the "
          "player's");
    check(storage.save(factory_pads, 3, "Borealis") == Fault::none
                  && storage.rows(factory_pads) == Rows{{3, "Borealis"}}
                  && storage.has("Presets/Factory/Pads/Borealis.toml")
                  && !storage.has("Presets/Factory/Pads/Aurora.toml"),
          "a save on a row that has a preset replaces it, file and all");
    check(storage.save(factory_pads, 3, "Borealis") == Fault::none
                  && storage.has("Presets/Factory/Pads/Borealis.toml"),
          "and under the name the row has, saves over it");
    check(storage.save(factory_pads, 0, "borealis") == Fault::name_taken
                  && storage.save(factory_pads, 0, "a:b") == Fault::name
                  && storage.save(factory_pads, 128, "x") == Fault::no_row
                  && storage.save(137, 0, "x") == Fault::no_bank,
          "a name the bank has at another row, a name the rule refuses, a "
          "row past the last and a bank that is not there are refused");

    check(storage.save(factory_pads, 0, "First") == Fault::none
                  && storage.save(factory_pads, 9, "Ninth") == Fault::none,
          "more saves");
    check(bool(banks::clear(storage.root, {factory_pads, 3}))
                  && storage.rows(factory_pads)
                             == Rows{{0, "First"}, {9, "Ninth"}}
                  && !storage.has("Presets/Factory/Pads/Borealis.toml")
                  && storage.has("Presets/Factory/Pads/Ninth.toml"),
          "a clear empties the row and deletes the file, and no other row "
          "moves");
    check(banks::clear(storage.root, {factory_pads, 3}).fault == Fault::empty,
          "a row that is empty has nothing to clear");
}

void check_rename() {
    Storage storage;
    storage.save(factory_pads, 0, "First");
    storage.save(factory_pads, 1, "Second");
    check(bool(banks::rename(storage.root, {factory_pads, 1}, "Blå timen"))
                  && storage.rows(factory_pads)
                             == Rows{{0, "First"}, {1, "Blå timen"}}
                  && storage.has("Presets/Factory/Pads/Blå timen.toml")
                  && !storage.has("Presets/Factory/Pads/Second.toml"),
          "a rename renames the file");
    check(banks::rename(storage.root, {factory_pads, 1}, "FIRST").fault
                          == Fault::name_taken
                  && banks::rename(storage.root, {factory_pads, 1}, "a.").fault
                             == Fault::name
                  && banks::rename(storage.root, {factory_pads, 2}, "x").fault
                             == Fault::empty,
          "a name the bank has, a name the rule refuses and an empty row are "
          "refused");
    check(bool(banks::rename(storage.root, {factory_pads, 0}, "FIRST"))
                  && storage.has("Presets/Factory/Pads/FIRST.toml")
                  && !storage.has("Presets/Factory/Pads/First.toml"),
          "a preset may change the case of its own name");
}

void check_move_within_a_bank() {
    Storage storage;
    for (const char *name : {"A", "B", "C"}) {
        storage.save(factory_pads, name[0] - 'A', name);
    }
    const auto move = [&](int from, int to, Landing landing) {
        return banks::move(storage.root, {factory_pads, from},
                           {factory_pads, to}, landing)
                .fault;
    };
    check(move(2, 0, Landing::insert) == Fault::none
                  && storage.rows(factory_pads)
                             == Rows{{0, "C"}, {1, "A"}, {2, "B"}},
          "a move up that inserts pushes the rows between down by one");
    check(move(0, 2, Landing::insert) == Fault::none
                  && storage.rows(factory_pads)
                             == Rows{{0, "A"}, {1, "B"}, {2, "C"}},
          "and a move down pushes them up by one");
    check(move(2, 9, Landing::replace) == Fault::none
                  && storage.rows(factory_pads)
                             == Rows{{0, "A"}, {1, "B"}, {9, "C"}},
          "a move to an empty row leaves the others where they are");
    check(move(9, 0, Landing::insert) == Fault::none
                  && storage.rows(factory_pads)
                             == Rows{{0, "C"}, {1, "A"}, {2, "B"}},
          "an insert pushes only as far as the first empty row");
    check(move(1, 1, Landing::replace) == Fault::none
                  && move(5, 1, Landing::replace) == Fault::empty,
          "a move to its own row is nothing, and an empty row moves nothing");
    check(storage.has("Presets/Factory/Pads/A.toml")
                  && storage.has("Presets/Factory/Pads/B.toml")
                  && storage.has("Presets/Factory/Pads/C.toml"),
          "none of it changes a file");
    check(move(0, 2, Landing::replace) == Fault::none
                  && storage.rows(factory_pads) == Rows{{1, "A"}, {2, "C"}}
                  && !storage.has("Presets/Factory/Pads/B.toml")
                  && storage.has("Presets/Factory/Pads/C.toml"),
          "a move that replaces deletes what was at the row");
}

void check_move_to_another_bank() {
    Storage storage;
    storage.save(factory_pads, 0, "A");
    storage.save(factory_pads, 1, "B");
    storage.save(users_pads, 0, "X");
    storage.save(users_pads, 1, "Y");
    const auto move = [&](int from, int to, Landing landing) {
        return banks::move(storage.root, {factory_pads, from}, {users_pads, to},
                           landing)
                .fault;
    };
    check(move(0, 0, Landing::insert) == Fault::none
                  && storage.rows(users_pads)
                             == Rows{{0, "A"}, {1, "X"}, {2, "Y"}}
                  && storage.rows(factory_pads) == Rows{{1, "B"}}
                  && storage.has("Presets/User/Pads/A.toml")
                  && !storage.has("Presets/Factory/Pads/A.toml"),
          "a move to another bank moves the file, and pushes down where it "
          "inserts");
    check(move(1, 2, Landing::replace) == Fault::none
                  && storage.rows(users_pads)
                             == Rows{{0, "A"}, {1, "X"}, {2, "B"}}
                  && storage.rows(factory_pads).empty()
                  && !storage.has("Presets/User/Pads/Y.toml"),
          "or replaces, and deletes what was at the row");

    storage.save(factory_pads, 0, "x");
    check(move(0, 5, Landing::replace) == Fault::name_taken
                  && storage.has("Presets/Factory/Pads/x.toml"),
          "a name the other bank has at another row is refused");
    check(move(0, 1, Landing::replace) == Fault::none
                  && storage.rows(users_pads)
                             == Rows{{0, "A"}, {1, "x"}, {2, "B"}}
                  && storage.has("Presets/User/Pads/x.toml")
                  && !storage.has("Presets/User/Pads/X.toml"),
          "but not at the row it replaces");

    // A bank whose last rows are all taken has nowhere to push to.
    banks::BankMap map = storage.table();
    for (int row = 100; row < banks::rows; row++) {
        map[factory_keys].programs[row] = "Row " + std::to_string(row);
    }
    std::string error;
    check(banks::save(storage.root + "/banks.toml", map, error),
          "a table is written");
    check(banks::move(storage.root, {users_pads, 0}, {factory_keys, 100},
                      Landing::insert)
                                  .fault
                          == Fault::full
                  && storage.rows(users_pads).at(0) == "A"
                  && storage.has("Presets/User/Pads/A.toml"),
          "a bank with no empty row below refuses an insert");
    check(banks::move(storage.root, {users_pads, 0}, {factory_keys, 99},
                      Landing::insert)
                                  .fault
                          == Fault::none
                  && storage.rows(factory_keys).at(99) == "A"
                  && storage.rows(factory_keys).at(100) == "Row 100",
          "and takes it on the empty row above them");
    check(banks::move(storage.root, {users_pads, 1}, {140, 0}, Landing::replace)
                          .fault
                  == Fault::no_bank,
          "a bank that is not there takes nothing");
}

void check_copy() {
    Storage storage;
    storage.save(factory_pads, 0, "Galaxy");
    const auto copy = [&](banks::Row to, Landing landing) {
        return banks::copy(storage.root, {factory_pads, 0}, to, landing).fault;
    };
    check(copy({factory_pads, 1}, Landing::replace) == Fault::none
                  && copy({factory_pads, 0}, Landing::insert) == Fault::none
                  && storage.rows(factory_pads)
                             == Rows{{0, "Galaxy 3"},
                                     {1, "Galaxy"},
                                     {2, "Galaxy 2"}},
          "a copy in its own bank takes the name with the first number the "
          "bank does not have");
    check(storage.text("Presets/Factory/Pads/Galaxy 3.toml")
                          == storage.text("Presets/Factory/Pads/Galaxy.toml")
                  && !storage.text("Presets/Factory/Pads/Galaxy 3.toml")
                              .empty(),
          "and is the same file");
    check(banks::copy(storage.root, {factory_pads, 1}, {users_pads, 4},
                      Landing::replace)
                                  .fault
                          == Fault::none
                  && storage.rows(users_pads) == Rows{{4, "Galaxy"}}
                  && storage.has("Presets/User/Pads/Galaxy.toml")
                  && storage.has("Presets/Factory/Pads/Galaxy.toml"),
          "a copy to another bank keeps its name, and the preset stays where "
          "it was");
    check(banks::copy(storage.root, {factory_pads, 2}, {users_pads, 4},
                      Landing::replace)
                                  .fault
                          == Fault::none
                  && storage.rows(users_pads) == Rows{{4, "Galaxy 2"}}
                  && !storage.has("Presets/User/Pads/Galaxy.toml"),
          "a copy that replaces deletes what was at the row");
    check(banks::copy(storage.root, {factory_pads, 7}, {users_pads, 0},
                      Landing::replace)
                          .fault
                  == Fault::empty,
          "an empty row has nothing to copy");
}

void check_banks() {
    Storage storage;
    storage.save(factory_pads, 0, "Supersaw");
    storage.save(factory_keys, 2, "Polysynth");
    check(bool(banks::rename_bank(storage.root, factory_pads, "Atmospheres"))
                  && storage.has("Presets/Factory/Atmospheres/Supersaw.toml")
                  && !storage.has("Presets/Factory/Pads")
                  && banks::program_path(storage.table(), factory_pads, 0)
                             == "Presets/Factory/Atmospheres/Supersaw.toml",
          "a bank is renamed with its folder");
    check(banks::rename_bank(storage.root, factory_pads, "KEYS").fault
                          == Fault::name_taken
                  && banks::rename_bank(storage.root, 140, "x").fault
                             == Fault::no_bank,
          "a name the section has and a bank that is not there are refused");

    check(bool(banks::move_bank(storage.root, factory_pads, 130,
                                Landing::replace))
                  && storage.table().contains(130)
                  && !storage.table().contains(factory_pads)
                  && storage.has("Presets/Factory/Atmospheres/Supersaw.toml"),
          "a bank moved within its section has a new number and the same "
          "folder");
    check(bool(banks::move_bank(storage.root, 130, factory_keys,
                                Landing::insert))
                  && storage.table().at(factory_keys).name == "Atmospheres"
                  && storage.table().at(factory_keys - 1).name == "Keys",
          "an insert pushes the bank at the row toward the row that was left");
    check(banks::move_bank(storage.root, factory_keys - 1, users_pads,
                           Landing::insert)
                                  .fault
                          == Fault::none
                  && storage.table().at(users_pads).name == "Keys"
                  && storage.table().at(users_pads + 1).name == "Pads"
                  && storage.has("Presets/User/Keys/Polysynth.toml")
                  && !storage.has("Presets/Factory/Keys"),
          "a bank moved to another section takes its folder along, and "
          "pushes down where it inserts");
    storage.save(users_pads + 1, 0, "Mine");
    check(banks::move_bank(storage.root, factory_keys, users_pads + 1,
                           Landing::replace)
                                  .fault
                          == Fault::none
                  && storage.table().at(users_pads + 1).name == "Atmospheres"
                  && storage.has("Presets/User/Atmospheres/Supersaw.toml")
                  && !storage.has("Presets/User/Pads"),
          "a bank that replaces another deletes its folder and its presets");
    check(bool(banks::new_bank(storage.root, factory_keys, "Keys"))
                  && banks::move_bank(storage.root, factory_keys,
                                      users_pads + 5, Landing::replace)
                                     .fault
                             == Fault::name_taken
                  && banks::move_bank(storage.root, factory_keys, 5 * 128,
                                      Landing::replace)
                                     .fault
                             == Fault::no_section,
          "a name the other section has, and a number of no section, are "
          "refused");

    check(bool(banks::clear_bank(storage.root, users_pads + 1))
                  && !storage.table().contains(users_pads + 1)
                  && !storage.has("Presets/User/Atmospheres"),
          "a bank is cleared with its folder and what is in it");
    check(banks::clear_bank(storage.root, users_pads + 1).fault
                  == Fault::no_bank,
          "a row with no bank has nothing to clear");
}

void check_scan() {
    Storage storage;
    storage.save(factory_pads, 0, "Supersaw");
    storage.save(factory_pads, 2, "Crystals");
    banks::Taken taken;
    const std::string before = storage.text("banks.toml");
    check(bool(banks::scan(storage.root, taken)) && taken.banks == 0
                  && taken.presets == 0 && taken.cleared == 0
                  && taken.left_over == 0
                  && storage.text("banks.toml") == before,
          "a scan of a storage nothing was done to by hand takes in nothing");

    storage.put("Presets/Factory/Pads/Zenith.toml");
    storage.put("Presets/Factory/Pads/aurora.toml");
    storage.put("Presets/Factory/Pads/.hidden.toml");
    storage.put("Presets/Factory/Pads/notes.txt");
    std::remove((storage.root + "/Presets/Factory/Pads/Supersaw.toml").c_str());
    mkdir((storage.root + "/Presets/User/Choirs").c_str(), 0775);
    storage.put("Presets/User/Choirs/Boys.toml");
    check(bool(banks::scan(storage.root, taken)) && taken.banks == 1
                  && taken.presets == 3 && taken.cleared == 1
                  && taken.left_over == 0,
          "a scan counts what it takes in");
    check(storage.rows(factory_pads)
                  == Rows{{0, "aurora"}, {1, "Zenith"}, {2, "Crystals"}},
          "a preset file put in a bank's folder takes the first empty row, in "
          "the order of the names, and the row of a file that is gone is "
          "empty");
    check(storage.table().contains(2 * 128)
                  && storage.table().at(2 * 128).name == "Choirs"
                  && storage.rows(2 * 128) == Rows{{0, "Boys"}},
          "a folder made in a section is the bank at its first empty row, "
          "with the presets in it");
}

void check_apply() {
    using Kind = banks::Edit::Kind;
    Storage storage;
    const auto apply = [&](const banks::Edit &edit) {
        return banks::apply(storage.root, edit, &storage.sound);
    };
    check(bool(apply({.kind = Kind::save,
                      .at   = {factory_pads, 0},
                      .name = "Supersaw"}))
                  && bool(apply({.kind    = Kind::copy,
                                 .at      = {factory_pads, 0},
                                 .to      = {factory_pads, 0},
                                 .landing = Landing::insert}))
                  && bool(apply({.kind = Kind::rename,
                                 .at   = {factory_pads, 0},
                                 .name = "Nova"}))
                  && bool(apply({.kind = Kind::move,
                                 .at   = {factory_pads, 1},
                                 .to   = {users_pads, 7}}))
                  && storage.rows(factory_pads) == Rows{{0, "Nova"}}
                  && storage.rows(users_pads) == Rows{{7, "Supersaw"}},
          "a save, a copy, a rename and a move as edits");
    check(bool(apply({.kind = Kind::clear, .at = {users_pads, 7}}))
                  && storage.rows(users_pads).empty(),
          "a clear as an edit");
    check(bool(apply(
                  {.kind = Kind::new_bank, .at = {268, 0}, .name = "Choirs"}))
                  && bool(apply({.kind = Kind::rename_bank,
                                 .at   = {268, 0},
                                 .name = "Voices"}))
                  && bool(apply({.kind = Kind::move_bank,
                                 .at   = {268, 0},
                                 .to   = {270, 0}}))
                  && storage.table().at(270).name == "Voices"
                  && bool(apply({.kind = Kind::clear_bank, .at = {270, 0}}))
                  && !storage.table().contains(270),
          "a new bank, its rename, its move and its clear as edits");
    storage.put("Presets/Factory/Pads/Zenith.toml");
    const banks::Outcome scanned = apply({.kind = Kind::scan});
    check(bool(scanned)
                  && scanned.words
                             == "took in 0 banks and 1 preset, emptied 0 rows",
          "a scan as an edit says what it took in: " + scanned.words);
    check(banks::apply(
                  storage.root,
                  {.kind = Kind::save, .at = {factory_pads, 9}, .name = "x"},
                  nullptr)
                          .fault
                  == Fault::empty,
          "a save with no sound is refused");
}

} // namespace

int main() {
    check_new_bank();
    check_save_and_clear();
    check_rename();
    check_move_within_a_bank();
    check_move_to_another_bank();
    check_copy();
    check_banks();
    check_scan();
    check_apply();
    std::printf("bank edit: %s (%d failures)\n", failures ? "FAIL" : "ALL PASS",
                failures);
    return failures ? 1 : 0;
}
