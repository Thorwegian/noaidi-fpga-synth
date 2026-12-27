// banks_test.cpp — host test: banks.toml reads, writes back exactly, and
// the factory banks file reads back exactly through the writer, is in the
// writer's own form, comment lines aside, so a save on the board changes
// only what changed, and says what the storage's folders hold
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
//   make fw-test
//
//   banks_test <banks.toml> <every preset file of the storage beside it>

#include <cstdio>
#include <cstdlib>
#include <set>
#include <string>
#include <unistd.h>

#include "banks.hpp"
#include "safe_file.hpp"

namespace {

int failures = 0;

void check(bool ok, const std::string &what) {
    if (!ok) {
        std::printf("FAIL %s\n", what.c_str());
        failures++;
    }
}

// The text without its whole-line comments.
std::string without_comment_lines(const std::string &text) {
    std::string out;
    size_t start = 0;
    while (start < text.size()) {
        size_t end = text.find('\n', start);
        end        = end == std::string::npos ? text.size() : end + 1;
        if (text[start] != '#') {
            out.append(text, start, end - start);
        }
        start = end;
    }
    return out;
}

} // namespace

int main(int argc, char **argv) {
    std::string error;

    // A table with the cases a writer has to get right: quotes and
    // backslashes, an empty bank, rows with gaps between them, a bank in
    // each section.
    banks::BankMap map;
    map[0]     = {"Melodic", {{60, "FrenchHorn"}}};
    map[136]   = {"Pads", {{0, "Supersaw"}, {1, "RnB Whistle"}, {127, "Last"}}};
    map[264]   = {"Pads", {}};
    map[16383] = {"Quote \" and back\\slash", {{5, "Arctic \"Ice\""}}};
    banks::BankMap back;
    check(banks::parse(banks::to_text(map), back, error),
          "parse the writer's text");
    check(back.size() == map.size(), "bank count survives");
    for (const auto &[number, bank] : map) {
        check(back.count(number) && back[number].name == bank.name,
              "bank name survives");
        check(back.count(number) && back[number].programs == bank.programs,
              "a bank's rows survive");
    }
    check(banks::to_text(back) == banks::to_text(map),
          "writing again gives the same text");

    // What a bank and a row are called, and where they are.
    check(banks::section_of(136) == 1 && banks::row_of(136) == 8
                  && banks::bank_number(1, 8) == 136,
          "a bank's number is its section's and its row's");
    check(banks::title(136, map[136]) == "Factory/Pads"
                  && banks::title(264, map[264]) == "User/Pads"
                  && banks::title(0, map[0]) == "GM/Melodic",
          "a bank is shown with its section");
    check(banks::folder(136, map[136]) == "Presets/Factory/Pads",
          "a bank's folder");
    check(banks::program_path(map, 136, 1)
                  == "Presets/Factory/Pads/RnB Whistle.toml",
          "the file of a row");
    check(banks::program_path(map, 0, 60)
                  == "Presets/GM/Melodic/FrenchHorn.toml",
          "the file of a row after a gap");
    check(!banks::program_path(map, 136, 2), "an empty row has no file");
    check(!banks::program_path(map, 0, 0), "nor one before the first preset");
    check(!banks::program_path(map, 137, 0), "nor a bank that is not there");
    check(!banks::program_path(map, 264, 0), "nor an empty bank");
    check(!banks::section_name(5) && banks::section_name(127) == "Tests",
          "a section is one of those there are");

    // What the reader ignores.
    const std::string odd = "format = 2\n"
                            "[bank.x]\nname = \"not a number\"\n"
                            "[bank.16384]\nname = \"too high\"\n"
                            "[bank.700]\nname = \"of no section\"\n"
                            "[bank.133]\nname = \"Keys\"\n"
                            "0 = \"a\"\n1 = 7\n128 = \"too far\"\n"
                            "-1 = \"before\"\nnote = \"a key of later\"\n"
                            "2 = \"b\"\n";
    banks::BankMap odd_map;
    check(banks::parse(odd, odd_map, error), "parse odd keys");
    check(odd_map.size() == 1 && odd_map.count(133),
          "only the bank of a section's row is kept");
    check(odd_map[133].name == "Keys"
                  && odd_map[133].programs
                             == std::map<int, std::string>{{0, "a"}, {2, "b"}},
          "of a bank's keys, its name and the rows that hold a name");
    check(!banks::parse("format = 3\n", odd_map, error)
                  && !banks::parse("format = 1\n[bank.0]\nprograms = []\n",
                                   odd_map, error)
                  && !banks::parse("[bank.0]\n", odd_map, error),
          "another format, or none, is refused");

    // Saving, and a missing file.
    std::string dir = "/tmp/noaidi_banks_XXXXXX";
    check(mkdtemp(dir.data()) != nullptr, "mkdtemp");
    const std::string path = dir + "/banks.toml";
    banks::BankMap empty;
    check(banks::read(path, empty, error) && empty.empty(),
          "a missing file is no banks");
    check(banks::save(path, map, error), "save");
    check(banks::read(path, back, error)
                  && banks::to_text(back) == banks::to_text(map),
          "saved file reads back");
    std::remove(path.c_str());
    rmdir(dir.c_str());

    // The factory banks file reads, reads back exactly through the writer,
    // and is the writer's own text, comment lines aside.
    if (argc > 1) {
        const std::string given = argv[1];
        banks::BankMap factory;
        const bool reads = banks::read(given, factory, error);
        check(reads, given + ": " + error);
        const std::string written = banks::to_text(factory);
        banks::BankMap reread;
        check(banks::parse(written, reread, error)
                      && banks::to_text(reread) == written,
              "the factory banks read back exactly through the writer");
        const bool writer_form =
                written
                == without_comment_lines(
                        safe_file::read(given).value_or(std::string()));
        check(writer_form, given + " is not in the writer's form");
        if (!writer_form) {
            std::printf("  the writer gives:\n%s", written.c_str());
        } else if (reads) {
            std::printf("%s: reads back exactly\n", given.c_str());
        }
        // The table and the folders say the same, so that a scan on the
        // board finds nothing to take in: every row's preset is a file
        // beside the banks file, named exactly (the storage tells letter
        // case apart), and every preset file is at a row.
        const std::string root = given.substr(0, given.rfind('/') + 1);
        std::set<std::string> at_rows;
        for (const auto &[number, bank] : factory) {
            for (const auto &[row, preset] : bank.programs) {
                const std::string file =
                        root + banks::preset_path(number, bank, preset);
                check(access(file.c_str(), R_OK) == 0,
                      banks::title(number, bank) + " " + std::to_string(row)
                              + ": " + file + " is a file of the storage");
                at_rows.insert(file);
            }
        }
        for (int a = 2; a < argc; a++) {
            check(at_rows.contains(argv[a]),
                  std::string(argv[a]) + " is at a row of its folder's bank");
        }
        std::printf("%s: %zu presets at rows, %d preset files\n", given.c_str(),
                    at_rows.size(), argc - 2);
    }

    std::printf("banks: %s (%d failures)\n", failures ? "FAIL" : "ALL PASS",
                failures);
    return failures ? 1 : 0;
}
