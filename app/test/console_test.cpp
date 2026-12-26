// console_test.cpp — the console's logic: scrollback, input line, history, completion
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
//   1. the scrollback gives its lines back from the newest, whole, and a
//      line that finds no room pushes the oldest out, also across the end
//      of its memory
//   2. the input line inserts, moves and erases by characters, UTF-8
//      included, and refuses what would not fit
//   3. the history keeps the newest commands, newest first, without
//      repeats of the newest
//   4. completion finds the argument under the cursor, quotes and all, and
//      what the candidates have in common
//   5. a line splits into arguments on spaces outside double quotes
//------------------------------------------------------------------------
#include <array>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

#include "console_core.hpp"

namespace {

int errors = 0;

void check(bool ok, const char *what) {
    if (!ok) {
        std::printf("FAIL: %s\n", what);
        errors++;
    } else {
        std::printf("ok: %s\n", what);
    }
}

// The scrollback's lines, newest first, as a walk from its newest gives them.
std::vector<std::string> newest_first(const console::Scrollback &scrollback,
                                      std::size_t skipped = 0) {
    std::vector<std::string> lines;
    std::array<char, 64> buffer;
    console::Scrollback::Cursor cursor = scrollback.newest();
    scrollback.skip(cursor, skipped);
    while (const auto line = scrollback.previous(cursor, buffer)) {
        lines.emplace_back(*line);
    }
    return lines;
}

void test_scrollback() {
    std::array<char, 40> memory;
    console::Scrollback scrollback(memory);
    check(scrollback.lines() == 0 && newest_first(scrollback).empty(),
          "a new scrollback has no lines");

    scrollback.add("first");
    scrollback.add("");
    scrollback.add("third line");
    check(scrollback.lines() == 3
                  && newest_first(scrollback)
                             == std::vector<std::string>{"third line", "",
                                                         "first"},
          "lines come back from the newest, an empty one among them");
    check(newest_first(scrollback, 1) == std::vector<std::string>{"", "first"},
          "a walk can start a line back");
    check(newest_first(scrollback, 9).empty(),
          "and one that starts past the oldest finds nothing");

    // 40 bytes hold "first" (9), "" (4) and "third line" (14); twelve more
    // need 16, which is there only once "first" has gone.
    scrollback.add("twelve bytes");
    check(scrollback.lines() == 3
                  && newest_first(scrollback)
                             == std::vector<std::string>{"twelve bytes",
                                                         "third line", ""},
          "a line that finds no room pushes the oldest out");

    // Many lines of changing length: every one wraps somewhere else.
    bool whole = true;
    for (int i = 0; i < 500; ++i) {
        const std::string line(static_cast<std::size_t>(i % 17),
                               static_cast<char>('a' + i % 26));
        scrollback.add(line);
        const std::vector<std::string> lines = newest_first(scrollback);
        whole = whole && !lines.empty() && lines[0] == line
                && lines.size() == scrollback.lines();
    }
    check(whole, "lines stay whole across the end of the memory");

    std::array<char, 4> cut;
    scrollback.add("a longer line");
    console::Scrollback::Cursor cursor = scrollback.newest();
    check(scrollback.previous(cursor, cut) == std::string_view("a lo"),
          "a line is cut to the buffer it is read into");

    scrollback.add(std::string(100, 'x'));
    check(scrollback.lines() == 1
                  && newest_first(scrollback)
                             == std::vector<std::string>{std::string(36, 'x')},
          "a line longer than the memory is cut to it and stands alone");

    std::array<char, 4> tiny;
    console::Scrollback none(tiny);
    none.add("anything");
    check(none.lines() == 0, "memory too small for a line keeps none");
}

void test_line() {
    console::Line line;
    line.insert("load");
    line.insert(" x");
    check(line.text() == "load x" && line.cursor() == 6,
          "typed text goes in at the cursor");
    line.home();
    line.right();
    line.insert("--");
    check(line.text() == "l--oad x" && line.before_cursor() == "l--",
          "also in the middle of the line");
    line.end();
    line.erase_before_cursor();
    line.erase_before_cursor();
    check(line.text() == "l--oad", "backspace removes before the cursor");
    line.home();
    line.erase_at_cursor();
    check(line.text() == "--oad" && line.cursor() == 0,
          "delete removes at the cursor");
    line.erase_at_cursor();
    line.erase_at_cursor();
    line.erase_before_cursor();
    check(line.text() == "oad", "and backspace at the start removes nothing");

    line.set("blå bær");
    line.left();
    line.left();
    check(line.before_cursor() == "blå b",
          "the cursor steps over a two-byte character as one");
    line.left();
    line.left();
    line.erase_before_cursor();
    check(line.text() == "bl bær" && line.cursor() == 2,
          "and backspace removes it whole");
    line.right();
    line.right();
    line.right();
    check(line.before_cursor() == "bl bæ", "to the right as well");

    line.set("load  /Presets/User  ");
    line.erase_word();
    check(line.text() == "load  ", "Ctrl-W removes a word and its spaces");
    line.set("abc def");
    line.left();
    line.erase_to_start();
    check(line.text() == "f" && line.cursor() == 0,
          "Ctrl-U removes up to the cursor");

    line.set("say hel world");
    line.home();
    for (int i = 0; i < 7; ++i) {
        line.right();
    }
    check(line.replace_before_cursor(4, "\"hello there\"")
                  && line.text() == "say \"hello there\" world"
                  && line.cursor() == 17,
          "an argument is replaced by a longer text, the rest moved right");
    check(line.replace_before_cursor(4, "x") && line.text() == "say x world"
                  && line.cursor() == 5,
          "and by a shorter one, the rest moved left");

    line.set(std::string(200, 'y'));
    check(line.text().size() == console::line_capacity - 1,
          "a line is cut one byte short of its capacity");
    line.insert("z");
    check(line.text().size() == console::line_capacity - 1
                  && !line.replace_before_cursor(0, std::string(200, 'q')),
          "and what would not fit is refused");
    line.clear();
    check(line.text().empty() && line.cursor() == 0, "a cleared line is empty");
}

void test_history() {
    std::array<console::Kept, 3> memory{};
    console::History history(memory);
    history.add("");
    check(history.size() == 0, "an empty command is not kept");
    history.add("info");
    history.add("mem");
    history.add("mem");
    check(history.size() == 2 && history.entry(0) == "mem"
                  && history.entry(1) == "info",
          "the newest command is first, and not twice in a row");
    history.add("tasks");
    history.add("info");
    check(history.size() == 3 && history.entry(0) == "info"
                  && history.entry(1) == "tasks" && history.entry(2) == "mem",
          "a full history lets its oldest command go");
}

void test_completion() {
    using console::argument_at_cursor;
    check(argument_at_cursor("").start == 0
                  && argument_at_cursor("").index == 0,
          "an empty line: the command's name, from the start");
    check(argument_at_cursor("lo").start == 0
                  && argument_at_cursor("lo").index == 0,
          "inside the first word: the command's name");
    check(argument_at_cursor("load ").start == 5
                  && argument_at_cursor("load ").index == 1,
          "after a space: a new, empty argument");
    check(argument_at_cursor("load /Pre").start == 5
                  && argument_at_cursor("load /Pre").index == 1,
          "inside the second word: the first argument");
    check(argument_at_cursor("load \"My Pre").start == 5
                  && argument_at_cursor("load \"My Pre").index == 1,
          "a space inside double quotes does not end an argument");
    check(argument_at_cursor("  bank   add  x").index == 2,
          "runs of spaces count once");

    std::array<char, 8> buffer;
    check(console::unquoted("\"My Pre", buffer) == "My Pre",
          "an argument's text is read without its quotes");
    check(console::unquoted("far too long a text", buffer) == "far too ",
          "and cut to the buffer");
    check(console::first_word("  load  x") == "load"
                  && console::first_word("help") == "help"
                  && console::first_word("   ").empty(),
          "the command's name is the line's first word");

    std::array<console::Kept, 3> memory{};
    console::Candidates candidates(memory);
    check(candidates.all().empty() && candidates.common_prefix().empty(),
          "no candidates have nothing in common");
    candidates.add("/Presets/Factory/");
    check(candidates.common_prefix() == "/Presets/Factory/",
          "one candidate is its own common start");
    candidates.add("/Presets/User/");
    candidates.add("/Presets/Fresh.toml");
    candidates.add("/Presets/one too many");
    check(candidates.all().size() == 3
                  && candidates.common_prefix() == "/Presets/",
          "several share their common start, and one too many is not kept");
    candidates.clear();
    candidates.add("mem");
    candidates.add("tasks");
    check(candidates.all().size() == 2 && candidates.common_prefix().empty(),
          "candidates that share nothing have an empty common start");
}

void test_arguments() {
    std::array<char *, 4> arguments{};
    char plain[] = "bank add  3 7";
    check(console::split_arguments(plain, arguments) == 4
                  && std::string_view(arguments[0]) == "bank"
                  && std::string_view(arguments[1]) == "add"
                  && std::string_view(arguments[2]) == "3"
                  && std::string_view(arguments[3]) == "7",
          "a line splits on spaces, runs of them too");
    char quoted[] = "load \"/Presets/User/My Pad.toml\" now";
    check(console::split_arguments(quoted, arguments) == 3
                  && std::string_view(arguments[1])
                             == "/Presets/User/My Pad.toml"
                  && std::string_view(arguments[2]) == "now",
          "double quotes keep an argument's spaces and are removed");
    char many[] = "a b c d e f";
    check(console::split_arguments(many, arguments) == 4
                  && std::string_view(arguments[3]) == "d",
          "arguments past what the caller holds are left out");
    char blank[] = "   ";
    check(console::split_arguments(blank, arguments) == 0,
          "a line of spaces has none");
}

} // namespace

int main() {
    check(console::columns("blå bær") == 7 && console::columns("") == 0,
          "a line's columns are its characters, not its bytes");
    test_scrollback();
    test_line();
    test_history();
    test_completion();
    test_arguments();
    if (errors) {
        std::printf("\nconsole: %d FAILED\n", errors);
        return 1;
    }
    std::printf("\nconsole: ALL PASS\n");
    return 0;
}
