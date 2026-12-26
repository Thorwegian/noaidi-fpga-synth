// console.h — the serial console: a line editor on the serial port
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// One task owns the console's UART, the module's CH343 bridge, the socket
// marked COM. On a VT100 terminal (screen, tio, picocom; "make fw-console")
// the screen is split like an IRC client's:
//
//   rows 1 … N−2   output, a scroll region (DECSTBM)
//   row  N−1       status bar
//   row  N         input line: prompt and line editor
//
// A line printed by any task goes in at the bottom of the scroll region,
// which scrolls only that region: the status bar and a half-typed
// command never move, and nothing else is redrawn. Every line is also
// kept in a scrollback, 80 KB of the PSRAM (about a thousand lines of 76
// characters); PgUp and PgDn page through it, and PgDn past the newest
// line returns to live output.
//
// Return on an empty line wakes the console: it asks the terminal for
// its size (a cursor-position report) and redraws the whole screen from
// the scrollback. That is the only full redraw; the size is also asked
// for at boot. Until a terminal has answered, ever, the console draws no
// layout: output goes out as plain lines, for a script or a log reading
// the port.
//
// The status bar carries a meter: its rightmost columns in normal video,
// as many as console_set_meter() last said, over the text if need be.
// The caller decides what a column means.
//
// stdout and stderr are this console's stream, so printf and ESP_LOG
// both land in the output. The line editor has cursor keys, Home/End,
// Delete, Ctrl-A/E/U/W/C, ↑/↓ history and Tab completion.

#pragma once

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char *name;
    const char *usage; // arguments, for help: "<path>"
    const char *help;  // one line
    int (*run)(int argc, char **argv);
    // Offer completions for argument argi (1 = first) starting with
    // prefix, by calling add() for each. NULL: no completion.
    void (*complete)(int argi, const char *prefix,
                     void (*add)(const char *candidate));
} console_cmd_t;

// Take over the console's UART and stdout/stderr, and start the
// console task. Call early in app_main, before other tasks print.
void console_init(void);

// Add a command. The table entry must outlive the console.
void console_register(const console_cmd_t *cmd);

// Print text through the console (what stdout does).
void console_print(const char *buf, size_t len);

// Set the prompt, e.g. "/Presets $ ".
void console_set_prompt(const char *prompt);

// Set the status bar text.
void console_set_status(const char *fmt, ...)
        __attribute__((format(printf, 1, 2)));

// Set the meter: how many of the status bar's rightmost columns are in
// normal video. 0 is no meter.
void console_set_meter(int columns);

// The registered commands, for help.
int console_commands(const console_cmd_t *const **cmds);

#ifdef __cplusplus
}
#endif
