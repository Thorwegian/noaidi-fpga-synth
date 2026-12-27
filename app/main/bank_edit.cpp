// bank_edit.cpp — what is done to the bank table (see bank_edit.hpp)
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2

#include "bank_edit.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <optional>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>
#include <vector>

#include "preset_file.h"
#include "safe_file.hpp"
#include "storage_name.hpp"

namespace banks {

namespace {

// ---- faults ----------------------------------------------------------------

// A bank's number as the two halves of its Bank Select, "1/8", and a row
// of it, "1/8/3".
std::string label(int bank) {
    return std::to_string(section_of(bank)) + "/"
           + std::to_string(row_of(bank));
}

std::string label(Row row) {
    return label(row.bank) + "/" + std::to_string(row.program);
}

Outcome no_row() {
    return {Fault::no_row, "a row is 0 to " + std::to_string(rows - 1)};
}

Outcome no_bank(int bank) {
    return {Fault::no_bank, "no bank is at " + label(bank)};
}

Outcome nothing_at(Row row) {
    return {Fault::empty, "nothing is at " + label(row)};
}

Outcome full(const std::string &table) {
    return {Fault::full, table + " has no empty row to push down into"};
}

// The storage's own fault, errno, of what was tried.
Outcome storage_fault(const std::string &tried) {
    return {Fault::storage, tried + ": " + std::strerror(errno)};
}

// ---- rows ------------------------------------------------------------------

constexpr bool is_row(int number) {
    return number >= 0 && number < rows;
}

constexpr bool is_bank(int number) {
    return number >= 0 && number <= max_bank;
}

// What is at row `from`, if anything, goes to the empty row `to`.
template <typename Table>
void carry(Table &table, int from, int to) {
    if (auto held = table.extract(from)) {
        held.key() = to;
        table.insert(std::move(held));
    }
}

// Empties row `at`: what is there, and what follows it toward `end`
// without a gap, moves one row that way. False, and nothing moved, where
// no row is empty up to `end`.
template <typename Table>
bool push(Table &table, int at, int end) {
    const int step = end < at ? -1 : 1;
    int gap        = at;
    while (table.contains(gap)) {
        if (gap == end) {
            return false;
        }
        gap += step;
    }
    for (int row = gap; row != at; row -= step) {
        carry(table, row - step, row);
    }
    return true;
}

template <typename Table>
std::optional<int> first_empty(const Table &table, int first, int last) {
    for (int row = first; row <= last; row++) {
        if (!table.contains(row)) {
            return row;
        }
    }
    return std::nullopt;
}

// ---- names -----------------------------------------------------------------

// Two names a letter case apart are one name: to a player, and to a
// computer that compares names so (storage_name.hpp).
bool same_name(std::string_view one, std::string_view other) {
    return one.size() == other.size()
           && strncasecmp(one.data(), other.data(), one.size()) == 0;
}

// The row of the bank that has the name, other than `spared`.
std::optional<int> holder(const Bank &bank, std::string_view name,
                          std::optional<int> spared) {
    for (const auto &[row, preset] : bank.programs) {
        if ((!spared || row != *spared) && same_name(preset, name)) {
            return row;
        }
    }
    return std::nullopt;
}

// The bank of the section that has the name, other than `spared`.
std::optional<int> bank_named(const BankMap &map, int section,
                              std::string_view name,
                              std::optional<int> spared) {
    for (const auto &[number, bank] : map) {
        if (section_of(number) == section && (!spared || number != *spared)
            && same_name(bank.name, name)) {
            return number;
        }
    }
    return std::nullopt;
}

Outcome preset_taken(int number, const Bank &bank, int row) {
    return {Fault::name_taken, title(number, bank) + " has "
                                       + bank.programs.at(row) + " at "
                                       + std::to_string(row)};
}

Outcome bank_taken(const BankMap &map, int holder) {
    return {Fault::name_taken,
            title(holder, map.at(holder)) + " is at " + label(holder)};
}

// The name for a copy of a preset in a bank: the preset's, and where the
// bank has that one a number after it, from 2.
std::string copy_name(const Bank &bank, const std::string &original,
                      std::optional<int> spared) {
    std::string name = original;
    for (int number = 2; holder(bank, name, spared); number++) {
        name = original + " " + std::to_string(number);
    }
    return name;
}

// ---- files and folders -----------------------------------------------------

// stat, not access: the storage's file system (esp_littlefs) has no
// access(), which then fails for what is there.
bool is_there(const std::string &path) {
    struct stat status;
    return stat(path.c_str(), &status) == 0;
}

bool is_folder(const std::string &path) {
    struct stat status;
    return stat(path.c_str(), &status) == 0 && S_ISDIR(status.st_mode);
}

// Makes the folders of `path`, a path from the root, that are not there.
bool make_folders(const std::string &root, const std::string &path) {
    for (std::size_t end = path.find('/');; end = path.find('/', end + 1)) {
        const std::string part = root + "/" + path.substr(0, end);
        if (mkdir(part.c_str(), 0775) != 0 && errno != EEXIST) {
            return false;
        }
        if (end == std::string::npos) {
            return true;
        }
    }
}

struct Entry {
    std::string name;
    bool folder;
};

// What a folder holds. A folder that is not there holds nothing.
std::vector<Entry> entries_of(const std::string &path) {
    std::vector<Entry> entries;
    if (DIR *listing = opendir(path.c_str())) {
        while (const dirent *entry = readdir(listing)) {
            const std::string_view name = entry->d_name;
            if (name != "." && name != "..") {
                entries.push_back({std::string(name), entry->d_type == DT_DIR});
            }
        }
        closedir(listing);
    }
    return entries;
}

// The folders of a folder, or its preset files without their suffix, that
// are not hidden: in the order of the names, whatever their case.
std::vector<std::string> names_in(const std::string &path, bool folders) {
    std::vector<std::string> names;
    for (const Entry &entry : entries_of(path)) {
        std::string_view name = entry.name;
        if (name.starts_with('.') || entry.folder != folders) {
            continue;
        }
        if (!folders) {
            if (!name.ends_with(preset_suffix)) {
                continue;
            }
            name.remove_suffix(preset_suffix.size());
        }
        names.emplace_back(name);
    }
    std::sort(names.begin(), names.end(),
              [](const std::string &one, const std::string &other) {
                  const int order = strcasecmp(one.c_str(), other.c_str());
                  return order != 0 ? order < 0 : one < other;
              });
    return names;
}

// Deletes a folder and what is in it. A folder that is not there is
// deleted already.
bool remove_tree(const std::string &path) {
    if (!is_folder(path)) {
        return !is_there(path);
    }
    bool removed = true;
    for (const Entry &entry : entries_of(path)) {
        const std::string inside = path + "/" + entry.name;
        removed                  = (entry.folder ? remove_tree(inside)
                                                 : std::remove(inside.c_str()) == 0)
                  && removed;
    }
    return removed && rmdir(path.c_str()) == 0;
}

// Deletes a file. A file that is not there is deleted already.
bool remove_file(const std::string &path) {
    return std::remove(path.c_str()) == 0 || errno == ENOENT;
}

// ---- the table's file ------------------------------------------------------

std::string table_file(const std::string &root) {
    return root + "/banks.toml";
}

Outcome load(const std::string &root, BankMap &map) {
    std::string error;
    if (!read(table_file(root), map, error)) {
        return {Fault::storage, "banks.toml: " + error};
    }
    return {};
}

Outcome store(const std::string &root, const BankMap &map) {
    std::string error;
    if (!save(table_file(root), map, error)) {
        return {Fault::storage, "banks.toml: " + error};
    }
    return {};
}

// The bank of a row; nothing, with the fault, where the row is none or no
// bank is there.
Bank *bank_of(BankMap &map, Row at, Outcome &fault) {
    if (!is_bank(at.bank) || !is_row(at.program)) {
        fault = no_row();
        return nullptr;
    }
    const auto found = map.find(at.bank);
    if (found == map.end()) {
        fault = no_bank(at.bank);
        return nullptr;
    }
    return &found->second;
}

} // namespace

// ---- a bank's presets ------------------------------------------------------

Outcome save(const std::string &root, Row at, std::string_view name,
             const preset_t &preset) {
    BankMap map;
    Outcome fault    = load(root, map);
    Bank *const bank = fault ? bank_of(map, at, fault) : nullptr;
    if (bank == nullptr) {
        return fault;
    }
    if (const char *refusal = storage_name::fault(name)) {
        return {Fault::name, refusal};
    }
    if (const auto other = holder(*bank, name, at.program)) {
        return preset_taken(at.bank, *bank, *other);
    }
    if (!make_folders(root, folder(at.bank, *bank))) {
        return storage_fault(folder(at.bank, *bank));
    }
    std::string error;
    if (!preset_file::save(root + "/" + preset_path(at.bank, *bank, name),
                           preset, error)) {
        return {Fault::storage, error};
    }
    std::string &held = bank->programs[at.program];
    if (!held.empty() && held != name) {
        remove_file(root + "/" + preset_path(at.bank, *bank, held));
    }
    held = name;
    return store(root, map);
}

Outcome clear(const std::string &root, Row at) {
    BankMap map;
    Outcome fault    = load(root, map);
    Bank *const bank = fault ? bank_of(map, at, fault) : nullptr;
    if (bank == nullptr) {
        return fault;
    }
    const auto held = bank->programs.find(at.program);
    if (held == bank->programs.end()) {
        return nothing_at(at);
    }
    const std::string path = preset_path(at.bank, *bank, held->second);
    if (!remove_file(root + "/" + path)) {
        return storage_fault(path);
    }
    bank->programs.erase(held);
    return store(root, map);
}

Outcome rename(const std::string &root, Row at, std::string_view name) {
    BankMap map;
    Outcome fault    = load(root, map);
    Bank *const bank = fault ? bank_of(map, at, fault) : nullptr;
    if (bank == nullptr) {
        return fault;
    }
    const auto held = bank->programs.find(at.program);
    if (held == bank->programs.end()) {
        return nothing_at(at);
    }
    if (const char *refusal = storage_name::fault(name)) {
        return {Fault::name, refusal};
    }
    if (const auto other = holder(*bank, name, at.program)) {
        return preset_taken(at.bank, *bank, *other);
    }
    if (held->second == name) {
        return {};
    }
    const std::string old_path = preset_path(at.bank, *bank, held->second);
    const std::string new_path = preset_path(at.bank, *bank, name);
    if (std::rename((root + "/" + old_path).c_str(),
                    (root + "/" + new_path).c_str())
        != 0) {
        return storage_fault(old_path);
    }
    held->second = name;
    return store(root, map);
}

Outcome move(const std::string &root, Row from, Row to, Landing landing) {
    BankMap map;
    Outcome fault      = load(root, map);
    Bank *const source = fault ? bank_of(map, from, fault) : nullptr;
    Bank *const target = source ? bank_of(map, to, fault) : nullptr;
    if (target == nullptr) {
        return fault;
    }
    if (!source->programs.contains(from.program)) {
        return nothing_at(from);
    }
    const bool same_bank = from.bank == to.bank;
    if (same_bank && from.program == to.program) {
        return {};
    }
    const std::string name = source->programs.at(from.program);
    if (!same_bank) {
        if (const auto other = holder(*target, name,
                                      landing == Landing::replace
                                              ? std::optional(to.program)
                                              : std::nullopt)) {
            return preset_taken(to.bank, *target, *other);
        }
    }
    std::optional<std::string> replaced;
    if (const auto at = target->programs.find(to.program);
        landing == Landing::replace && at != target->programs.end()) {
        replaced = at->second;
        target->programs.erase(at);
    }
    auto moved = source->programs.extract(from.program);
    if (landing == Landing::insert
        && !push(target->programs, to.program,
                 same_bank ? from.program : rows - 1)) {
        return full(title(to.bank, *target));
    }
    if (!same_bank) {
        const std::string old_path = preset_path(from.bank, *source, name);
        if (!make_folders(root, folder(to.bank, *target))
            || std::rename((root + "/" + old_path).c_str(),
                           (root + "/" + preset_path(to.bank, *target, name))
                                   .c_str())
                       != 0) {
            return storage_fault(old_path);
        }
    }
    // A file of the moved preset's own name is the moved preset now.
    if (replaced && *replaced != name) {
        remove_file(root + "/" + preset_path(to.bank, *target, *replaced));
    }
    moved.key() = to.program;
    target->programs.insert(std::move(moved));
    return store(root, map);
}

Outcome copy(const std::string &root, Row from, Row to, Landing landing) {
    BankMap map;
    Outcome fault      = load(root, map);
    Bank *const source = fault ? bank_of(map, from, fault) : nullptr;
    Bank *const target = source ? bank_of(map, to, fault) : nullptr;
    if (target == nullptr) {
        return fault;
    }
    if (!source->programs.contains(from.program)) {
        return nothing_at(from);
    }
    // A copy that replaces its own row would leave what was there.
    if (landing == Landing::replace && from.bank == to.bank
        && from.program == to.program) {
        return {};
    }
    const std::string original = source->programs.at(from.program);
    const std::string name =
            copy_name(*target, original,
                      landing == Landing::replace ? std::optional(to.program)
                                                  : std::nullopt);
    if (const char *refusal = storage_name::fault(name)) {
        return {Fault::name, refusal};
    }
    const std::string original_path = preset_path(from.bank, *source, original);
    const std::optional<std::string> text =
            safe_file::read(root + "/" + original_path);
    if (!text) {
        return storage_fault(original_path);
    }
    std::optional<std::string> replaced;
    if (const auto at = target->programs.find(to.program);
        landing == Landing::replace && at != target->programs.end()) {
        replaced = at->second;
        target->programs.erase(at);
    }
    if (landing == Landing::insert
        && !push(target->programs, to.program, rows - 1)) {
        return full(title(to.bank, *target));
    }
    std::string error;
    if (!make_folders(root, folder(to.bank, *target))) {
        return storage_fault(folder(to.bank, *target));
    }
    if (!safe_file::save(root + "/" + preset_path(to.bank, *target, name),
                         *text, error)) {
        return {Fault::storage, error};
    }
    if (replaced && *replaced != name) {
        remove_file(root + "/" + preset_path(to.bank, *target, *replaced));
    }
    target->programs[to.program] = name;
    return store(root, map);
}

// ---- a section's banks -----------------------------------------------------

Outcome new_bank(const std::string &root, int bank, std::string_view name) {
    BankMap map;
    if (const Outcome loaded = load(root, map); !loaded) {
        return loaded;
    }
    if (!is_bank(bank)) {
        return no_row();
    }
    if (!section_name(section_of(bank))) {
        return {Fault::no_section,
                "no section is at " + std::to_string(section_of(bank))};
    }
    if (const auto held = map.find(bank); held != map.end()) {
        return {Fault::occupied,
                title(bank, held->second) + " is at " + label(bank)};
    }
    if (const char *refusal = storage_name::fault(name)) {
        return {Fault::name, refusal};
    }
    if (const auto other =
                bank_named(map, section_of(bank), name, std::nullopt)) {
        return bank_taken(map, *other);
    }
    const Bank fresh{std::string(name), {}};
    if (!make_folders(root, folder(bank, fresh))) {
        return storage_fault(folder(bank, fresh));
    }
    map[bank] = fresh;
    return store(root, map);
}

Outcome clear_bank(const std::string &root, int bank) {
    BankMap map;
    if (const Outcome loaded = load(root, map); !loaded) {
        return loaded;
    }
    const auto held = map.find(bank);
    if (held == map.end()) {
        return no_bank(bank);
    }
    const std::string path = folder(bank, held->second);
    if (!remove_tree(root + "/" + path)) {
        return storage_fault(path);
    }
    map.erase(held);
    return store(root, map);
}

Outcome rename_bank(const std::string &root, int bank, std::string_view name) {
    BankMap map;
    if (const Outcome loaded = load(root, map); !loaded) {
        return loaded;
    }
    const auto held = map.find(bank);
    if (held == map.end()) {
        return no_bank(bank);
    }
    if (const char *refusal = storage_name::fault(name)) {
        return {Fault::name, refusal};
    }
    if (const auto other = bank_named(map, section_of(bank), name, bank)) {
        return bank_taken(map, *other);
    }
    if (held->second.name == name) {
        return {};
    }
    const std::string old_folder = folder(bank, held->second);
    held->second.name            = name;
    const std::string new_folder = folder(bank, held->second);
    // A bank that nothing was saved in yet may have no folder.
    if (is_folder(root + "/" + old_folder)
                ? std::rename((root + "/" + old_folder).c_str(),
                              (root + "/" + new_folder).c_str())
                          != 0
                : !make_folders(root, new_folder)) {
        return storage_fault(old_folder);
    }
    return store(root, map);
}

Outcome move_bank(const std::string &root, int from, int to, Landing landing) {
    BankMap map;
    if (const Outcome loaded = load(root, map); !loaded) {
        return loaded;
    }
    if (!is_bank(to)) {
        return no_row();
    }
    if (!map.contains(from)) {
        return no_bank(from);
    }
    const int section = section_of(to);
    if (!section_name(section)) {
        return {Fault::no_section,
                "no section is at " + std::to_string(section)};
    }
    if (from == to) {
        return {};
    }
    const bool same_section = section_of(from) == section;
    if (!same_section) {
        if (const auto other =
                    bank_named(map, section, map.at(from).name,
                               landing == Landing::replace ? std::optional(to)
                                                           : std::nullopt)) {
            return bank_taken(map, *other);
        }
    }
    if (const auto replaced = map.find(to);
        landing == Landing::replace && replaced != map.end()) {
        const std::string path = folder(to, replaced->second);
        if (!remove_tree(root + "/" + path)) {
            return storage_fault(path);
        }
        map.erase(replaced);
    }
    auto moved = map.extract(from);
    if (landing == Landing::insert
        && !push(map, to,
                 same_section ? from : bank_number(section, rows - 1))) {
        return full(std::string(*section_name(section)));
    }
    if (!same_section) {
        const std::string old_folder = folder(from, moved.mapped());
        const std::string new_folder = folder(to, moved.mapped());
        if (is_folder(root + "/" + old_folder)
                    ? !make_folders(root, std::string(presets_folder) + "/"
                                                  + std::string(*section_name(
                                                          section)))
                              || std::rename((root + "/" + old_folder).c_str(),
                                             (root + "/" + new_folder).c_str())
                                         != 0
                    : !make_folders(root, new_folder)) {
            return storage_fault(old_folder);
        }
    }
    moved.key() = to;
    map.insert(std::move(moved));
    return store(root, map);
}

// ---- what was done by hand -------------------------------------------------

Outcome scan(const std::string &root, Taken &taken) {
    BankMap map;
    if (const Outcome loaded = load(root, map); !loaded) {
        return loaded;
    }
    taken = {};
    for (const Section &section : sections) {
        const std::string path = root + "/" + std::string(presets_folder) + "/"
                                 + std::string(section.name);
        for (const std::string &name : names_in(path, true)) {
            const bool listed =
                    std::any_of(map.begin(), map.end(), [&](const auto &held) {
                        return section_of(held.first) == section.number
                               && held.second.name == name;
                    });
            if (listed) {
                continue;
            }
            if (const auto row =
                        first_empty(map, bank_number(section.number, 0),
                                    bank_number(section.number, rows - 1))) {
                map[*row].name = name;
                taken.banks++;
            } else {
                taken.left_over++;
            }
        }
    }
    for (auto &[number, bank] : map) {
        const std::vector<std::string> files =
                names_in(root + "/" + folder(number, bank), false);
        taken.cleared += static_cast<int>(
                std::erase_if(bank.programs, [&](const auto &held) {
                    return std::find(files.begin(), files.end(), held.second)
                           == files.end();
                }));
        for (const std::string &name : files) {
            const bool listed =
                    std::any_of(bank.programs.begin(), bank.programs.end(),
                                [&](const auto &held) {
                                    return held.second == name;
                                });
            if (listed) {
                continue;
            }
            if (const auto row = first_empty(bank.programs, 0, rows - 1)) {
                bank.programs[*row] = name;
                taken.presets++;
            } else {
                taken.left_over++;
            }
        }
    }
    if (taken.banks == 0 && taken.presets == 0 && taken.cleared == 0) {
        return {};
    }
    return store(root, map);
}

// ---- an edit ---------------------------------------------------------------

namespace {

// "1 bank", "3 banks".
std::string counted(int count, const char *what) {
    return std::to_string(count) + " " + what + (count == 1 ? "" : "s");
}

Outcome scan(const std::string &root) {
    Taken taken;
    Outcome outcome = scan(root, taken);
    if (outcome) {
        outcome.words = "took in " + counted(taken.banks, "bank") + " and "
                        + counted(taken.presets, "preset") + ", emptied "
                        + counted(taken.cleared, "row");
        if (taken.left_over != 0) {
            outcome.words += "; " + std::to_string(taken.left_over)
                             + " found no empty row";
        }
    }
    return outcome;
}

} // namespace

Outcome apply(const std::string &root, const Edit &edit,
              const preset_t *sound) {
    switch (edit.kind) {
    case Edit::Kind::save:
        if (sound == nullptr) {
            return {Fault::empty, "there is no sound to save"};
        }
        return save(root, edit.at, edit.name, *sound);
    case Edit::Kind::clear:
        return clear(root, edit.at);
    case Edit::Kind::rename:
        return rename(root, edit.at, edit.name);
    case Edit::Kind::move:
        return move(root, edit.at, edit.to, edit.landing);
    case Edit::Kind::copy:
        return copy(root, edit.at, edit.to, edit.landing);
    case Edit::Kind::new_bank:
        return new_bank(root, edit.at.bank, edit.name);
    case Edit::Kind::clear_bank:
        return clear_bank(root, edit.at.bank);
    case Edit::Kind::rename_bank:
        return rename_bank(root, edit.at.bank, edit.name);
    case Edit::Kind::move_bank:
        return move_bank(root, edit.at.bank, edit.to.bank, edit.landing);
    case Edit::Kind::scan:
        return scan(root);
    }
    return {Fault::no_row, "no such edit"};
}

} // namespace banks
