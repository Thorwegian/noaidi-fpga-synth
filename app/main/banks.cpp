// banks.cpp — the bank table and its file (see banks.hpp)
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2

#include "banks.hpp"

#include <charconv>
#include <sys/stat.h>

#include "safe_file.hpp"
#include "toml.hpp"

namespace banks {

namespace {

constexpr int file_format = 2;

// A key that is a whole number from 0 to `highest`, as that number.
std::optional<int> number_of(std::string_view key, int highest) {
    int number              = 0;
    const char *const last  = key.data() + key.size();
    const auto [end, fault] = std::from_chars(key.data(), last, number);
    if (fault != std::errc() || end != last || number < 0 || number > highest) {
        return std::nullopt;
    }
    return number;
}

// A TOML basic string.
std::string quoted(std::string_view text) {
    std::string out = "\"";
    for (const char character : text) {
        if (character == '"' || character == '\\') {
            out += '\\';
        }
        out += character;
    }
    return out + "\"";
}

} // namespace

bool parse(std::string_view text, BankMap &banks, std::string &error) {
    const toml::Document document(text);
    if (!document.ok()) {
        error = document.error();
        return false;
    }
    const auto format  = document.root().get("format");
    const auto version = format ? format->as_int() : std::nullopt;
    if (version != file_format) {
        error = version ? "format " + std::to_string(*version)
                                  + " is not format "
                                  + std::to_string(file_format)
                        : "no format key";
        return false;
    }
    BankMap table;
    if (const auto listed = document.root().get("bank")) {
        for (const auto &[key, value] : listed->entries()) {
            const std::optional<int> number = number_of(key, max_bank);
            if (!number || !section_name(section_of(*number))
                || !value.is_table()) {
                continue;
            }
            Bank bank;
            for (const auto &[field, held] : value.entries()) {
                const std::optional<std::string_view> name = held.as_string();
                if (!name) {
                    continue;
                }
                if (field == "name") {
                    bank.name = *name;
                } else if (const auto row = number_of(field, rows - 1)) {
                    bank.programs[*row] = *name;
                }
            }
            table[*number] = std::move(bank);
        }
    }
    banks = std::move(table);
    return true;
}

bool read(const std::string &path, BankMap &banks, std::string &error) {
    // stat, not access: the storage's file system (esp_littlefs) has no
    // access(), which then fails for a file that is there.
    struct stat status;
    if (stat(path.c_str(), &status) != 0) { // no file: no banks
        banks.clear();
        return true;
    }
    const std::optional<std::string> text = safe_file::read(path);
    if (!text) {
        error = "cannot read " + path;
        return false;
    }
    return parse(*text, banks, error);
}

std::string to_text(const BankMap &banks) {
    std::string text = "format = " + std::to_string(file_format) + "\n";
    for (const auto &[number, bank] : banks) {
        text += "\n[bank." + std::to_string(number) + "]\n";
        text += "name = " + quoted(bank.name) + "\n";
        for (const auto &[row, preset] : bank.programs) {
            text += std::to_string(row) + " = " + quoted(preset) + "\n";
        }
    }
    return text;
}

bool save(const std::string &path, const BankMap &banks, std::string &error) {
    return safe_file::save(path, to_text(banks), error);
}

std::string title(int number, const Bank &bank) {
    return std::string(section_name(section_of(number)).value_or("")) + "/"
           + bank.name;
}

std::string folder(int number, const Bank &bank) {
    return std::string(presets_folder) + "/" + title(number, bank);
}

std::string preset_path(int number, const Bank &bank, std::string_view preset) {
    return folder(number, bank) + "/" + std::string(preset)
           + std::string(preset_suffix);
}

std::optional<std::string> program_path(const BankMap &banks, int bank,
                                        int program) {
    const auto found = banks.find(bank);
    if (found == banks.end()) {
        return std::nullopt;
    }
    const auto held = found->second.programs.find(program);
    if (held == found->second.programs.end()) {
        return std::nullopt;
    }
    return preset_path(bank, found->second, held->second);
}

} // namespace banks
