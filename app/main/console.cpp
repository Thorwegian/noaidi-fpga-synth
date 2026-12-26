// console.cpp — the serial console (see console.h)
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// The terminal, the screen's layout and the task that reads the keys. What
// a key does to the line, what the scrollback keeps and what Tab completes
// are console_core.hpp's.

#include "console.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <span>
#include <string_view>

#include "driver/uart.h"
#include "driver/uart_vfs.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#include "console_core.hpp"
#include "task_priority.h"

namespace {

// The console's channel: UART0 on the CH343 bridge, the socket marked COM
// (docs/yd_esp32_s3.md in the board's repository, noaidi-fpga-synth-kicad),
// at the baud sdkconfig sets. The chip's USB-Serial/JTAG controller shares
// its PHY with USB-OTG, so nothing here and nothing in sdkconfig may keep it
// on: the socket marked USB belongs to OTG, whose first line of code would
// otherwise take the console away.
constexpr uart_port_t console_uart = UART_NUM_0;
constexpr int console_tx_gpio      = 43;
constexpr int console_rx_gpio      = 44;

constexpr std::size_t out_line_bytes = 256; // one printed line; longer split
constexpr std::size_t history_length = 16;
constexpr std::size_t max_commands   = 48;
constexpr std::size_t max_arguments  = 8;
constexpr std::size_t max_candidates = 32;
constexpr std::int64_t size_query_us =
        300000; // no answer by then: keep the size
// The scrollback's memory: about a thousand lines of 76 characters.
constexpr std::size_t scrollback_bytes = 80 * 1024;

// ── Terminal state ──────────────────────────────────────────────────
SemaphoreHandle_t lock;  // everything written to the terminal
int screen_rows    = 24; // until the terminal answers
int screen_columns = 80;
std::int64_t query_sent_us =
        0;          // when the size query went out, 0 = none pending
bool vt100 = false; // a terminal answered the size query, ever
std::array<char, 128> status{};
int meter = 0; // columns of the status bar in normal video
constexpr std::size_t prompt_bytes    = 96;
std::array<char, prompt_bytes> prompt = {"$ "};

console::Line line;
std::size_t browsing = 0; // in the history: 0 = the line being typed

// What is written once and read when someone asks for it lives in the
// PSRAM, in blocks taken at the start and kept for good: the scrollback,
// the history and the completion's candidates.
std::optional<console::Scrollback> scrollback;
std::optional<console::History> history;
std::optional<console::Candidates> candidates;
// How far the view is scrolled back from the newest line; 0 is live output.
int lines_back = 0;

class Locked {
public:
    Locked() {
        xSemaphoreTakeRecursive(lock, portMAX_DELAY);
    }
    ~Locked() {
        xSemaphoreGiveRecursive(lock);
    }
    Locked(const Locked &)            = delete;
    Locked &operator=(const Locked &) = delete;
};

// The lock let go for a scope inside one that holds it: commands print.
class Unlocked {
public:
    Unlocked() {
        xSemaphoreGiveRecursive(lock);
    }
    ~Unlocked() {
        xSemaphoreTakeRecursive(lock, portMAX_DELAY);
    }
    Unlocked(const Unlocked &)            = delete;
    Unlocked &operator=(const Unlocked &) = delete;
};

// A block of the PSRAM, kept for good. Without one there is no console.
template <typename T>
std::span<T> external_block(std::size_t count) {
    void *const block = heap_caps_malloc(count * sizeof(T), MALLOC_CAP_SPIRAM);
    ESP_ERROR_CHECK(block != nullptr ? ESP_OK : ESP_ERR_NO_MEM);
    return {static_cast<T *>(block), count};
}

// Raw output to the console's UART. A UART has no signal for an attached
// host, so every line leaves the pin whether or not anything listens, and a
// write waits when the driver's transmit buffer is full: 1024 bytes drain in
// 89 ms at 115200.
void term_write(std::string_view text) {
    if (!text.empty()) {
        uart_write_bytes(console_uart, text.data(), text.size());
    }
}

__attribute__((format(printf, 1, 2))) void term_printf(const char *format,
                                                       ...) {
    std::array<char, 64> text;
    va_list arguments;
    va_start(arguments, format);
    const int length =
            std::vsnprintf(text.data(), text.size(), format, arguments);
    va_end(arguments);
    term_write({text.data(),
                std::min(static_cast<std::size_t>(std::max(length, 0)),
                         text.size() - 1)});
}

std::string_view text_of(std::span<const char> terminated) {
    return {terminated.data()};
}

void draw_input() {
    if (!vt100) {
        return;
    }
    const std::string_view prompt_text = text_of(prompt);
    term_printf("\x1b[%d;1H\x1b[2K", screen_rows);
    term_write(prompt_text);
    term_write(line.text());
    term_printf("\x1b[%d;%dH", screen_rows,
                1 + console::columns(prompt_text)
                        + console::columns(line.before_cursor()));
}

// Write text cut to the screen width. Escape sequences take no columns.
void write_clipped(std::string_view text) {
    std::size_t at = 0;
    int column     = 0;
    while (at < text.size() && column < screen_columns) {
        if (text[at] == 0x1B) { // ESC [ … final, passed through
            ++at;
            if (at < text.size() && text[at] == '[') {
                ++at;
                while (at < text.size()
                       && (text[at] < 0x40 || text[at] > 0x7E)) {
                    ++at;
                }
            }
            if (at < text.size()) {
                ++at;
            }
        } else {
            ++at;
            while (at < text.size() && console::continues_character(text[at])) {
                ++at;
            }
            ++column;
        }
    }
    term_write(text.substr(0, at));
    term_write("\x1b[0m");
}

// ── The screen ──────────────────────────────────────────────────────
int page_rows() {
    return screen_rows - 2;
}

void pad(int count) {
    constexpr std::string_view spaces = "                                ";
    while (count > 0) {
        const std::string_view some =
                spaces.substr(0, static_cast<std::size_t>(count));
        term_write(some);
        count -= static_cast<int>(some.size());
    }
}

// The status bar: the text, then reverse-video padding to the window's
// width, however wide; the meter is the rightmost `meter` columns in
// normal video, over the text if it comes to that.
void draw_status() {
    if (!vt100) {
        return;
    }
    std::array<char, 200> text;
    const int wanted =
            lines_back ? std::snprintf(text.data(), text.size(),
                                       " %d lines back, PgDn for live | %s",
                                       lines_back, status.data())
                       : std::snprintf(text.data(), text.size(), " %s",
                                       status.data());
    const int normal = std::min(meter, screen_columns);
    const int bright = screen_columns - normal;
    const int length = std::clamp(
            wanted, 0, std::min(static_cast<int>(text.size()) - 1, bright));
    term_printf("\x1b"
                "7\x1b[%d;1H\x1b[7m",
                screen_rows - 1);
    term_write({text.data(), static_cast<std::size_t>(length)});
    pad(bright - length);
    term_write("\x1b[0m");
    pad(normal);
    term_write("\x1b"
               "8");
}

// Paint the output rows from the scrollback, ending `lines_back` lines
// before the newest line, from the bottom row up: the scrollback is walked
// from its newest line. Lines are cut to the screen width, so each takes
// one row.
void draw_output() {
    std::array<char, out_line_bytes> text;
    console::Scrollback::Cursor cursor = scrollback->newest();
    scrollback->skip(cursor, static_cast<std::size_t>(lines_back));
    for (int row = page_rows(); row >= 1; --row) {
        term_printf("\x1b[%d;1H\x1b[2K", row);
        if (const auto kept = scrollback->previous(cursor, text)) {
            write_clipped(*kept);
        }
    }
}

// Draw the whole screen: the output rows in a scroll region (DECSTBM),
// the status bar and the input line below. Only on waking the console,
// and only once a terminal has answered: a plain reader gets no layout.
void draw_screen() {
    if (!vt100) {
        return;
    }
    term_printf("\x1b[r\x1b[2J\x1b[1;%dr", page_rows());
    draw_output();
    draw_status();
    draw_input();
}

// One line of output: into the scrollback, and onto the screen. Live, it
// goes in at the bottom of the scroll region, whose newline scrolls only
// that region: nothing else is redrawn. Scrolled back, the view stays put
// and only the status bar's count changes. Without a terminal (a script
// reading the port, a log), the line goes out plain.
void emit_line(std::string_view text) {
    scrollback->add(text);
    if (lines_back) {
        lines_back =
                std::min(lines_back + 1, static_cast<int>(scrollback->lines()));
    }
    if (!vt100) {
        term_write(text);
        term_write("\r\n");
    } else if (lines_back == 0) {
        term_printf("\x1b"
                    "7\x1b[%d;1H\n",
                    page_rows());
        term_write(text);
        term_write("\x1b"
                   "8");
    } else {
        draw_status();
    }
}

// ── stdout and stderr ───────────────────────────────────────────────
// A picolibc stream with one put() per character. Characters gather into
// a line; a newline (or a full buffer) emits it.
std::array<char, out_line_bytes> out;
std::size_t out_length = 0;

#ifdef FDEV_SETUP_STREAM // picolibc
int console_put(char byte, FILE *) {
    console_print(&byte, 1);
    return static_cast<unsigned char>(byte);
}

FILE stream =
        FDEV_SETUP_STREAM(console_put, nullptr, nullptr, _FDEV_SETUP_WRITE);
#endif

// ── Commands ────────────────────────────────────────────────────────
std::array<const console_cmd_t *, max_commands> commands{};
std::size_t command_count = 0;

std::span<const console_cmd_t *const> registered() {
    return std::span(commands).first(command_count);
}

void run_line(char *text) {
    std::array<char *, max_arguments> arguments{};
    const std::size_t count = console::split_arguments(text, arguments);
    if (count == 0) {
        return;
    }
    const std::string_view name = arguments[0];
    for (const console_cmd_t *command : registered()) {
        if (name == command->name) {
            command->run(static_cast<int>(count), arguments.data());
            return;
        }
    }
    std::printf("unknown command \"%s\"; try help\n", arguments[0]);
}

// Put the history's entry `at` on the line; 0 is the line being typed,
// which browsing has left empty.
void history_show(std::size_t at) {
    browsing = at;
    line.set(at ? history->entry(at - 1) : std::string_view());
}

void add_candidate(const char *candidate) {
    candidates->add(candidate);
}

// Tab: complete the argument under the cursor as far as its candidates
// agree, or list them when they agree on nothing more. A command's name is
// completed from the registered commands, its arguments by the command.
void complete() {
    const console::Argument argument =
            console::argument_at_cursor(line.before_cursor());
    // A command's complete() takes the prefix as a C string.
    std::array<char, console::line_capacity> prefix_bytes;
    const std::string_view prefix = console::unquoted(
            line.before_cursor().substr(argument.start),
            std::span(prefix_bytes).first(prefix_bytes.size() - 1));
    prefix_bytes[prefix.size()] = '\0';

    candidates->clear();
    if (argument.index == 0) {
        for (const console_cmd_t *command : registered()) {
            if (std::string_view(command->name).starts_with(prefix)) {
                candidates->add(command->name);
            }
        }
    } else {
        const std::string_view name = console::first_word(line.text());
        for (const console_cmd_t *command : registered()) {
            if (name == command->name && command->complete != nullptr) {
                command->complete(argument.index, prefix_bytes.data(),
                                  add_candidate);
            }
        }
    }
    const std::span<const console::Kept> found = candidates->all();
    if (found.empty()) {
        return;
    }

    const std::string_view common = candidates->common_prefix();
    const bool only               = found.size() == 1;
    const bool quoted             = common.find(' ') != std::string_view::npos
                        || line.text().substr(argument.start).starts_with('"');
    // A folder is not the end of a path: no closing quote, no space.
    const bool done = only && !common.empty() && common.back() != '/';
    if (common.size() > prefix.size() || only) {
        std::array<char, console::line_capacity + 4> completed;
        const int length = std::snprintf(
                completed.data(), completed.size(), "%s%.*s%s%s",
                quoted ? "\"" : "", static_cast<int>(common.size()),
                common.data(), (quoted && done) ? "\"" : "", done ? " " : "");
        line.replace_before_cursor(
                argument.start,
                {completed.data(), static_cast<std::size_t>(length)});
    } else {
        // nothing more in common: list them above the prompt
        std::array<char, out_line_bytes> list;
        std::size_t length = 0;
        for (const console::Kept &candidate : found) {
            const std::string_view text = candidate.text();
            if (length + text.size() + 2 > list.size()) {
                break;
            }
            length += text.copy(list.data() + length, text.size());
            list[length++] = ' ';
            list[length++] = ' ';
        }
        emit_line({list.data(), length});
    }
}

// ── Keys ────────────────────────────────────────────────────────────
void query_size() {
    // to the far corner, ask where the cursor is, come back
    term_write("\x1b"
               "7\x1b[999;999H\x1b[6n\x1b"
               "8");
    query_sent_us = esp_timer_get_time();
}

void enter() {
    // The command's arguments point into this copy, which split_arguments
    // cuts up.
    std::array<char, console::line_capacity> entered_bytes;
    const std::size_t length =
            line.text().copy(entered_bytes.data(), entered_bytes.size() - 1);
    entered_bytes[length] = '\0';
    const std::string_view entered(entered_bytes.data(), length);
    browsing = 0;
    line.clear();
    if (entered.empty()) { // an empty line wakes the console:
        query_size();      // measure, then redraw it all
        return;
    }
    history->add(entered);
    // echo the command into the log, then run it
    std::array<char, console::line_capacity + prompt_bytes> echo;
    const int echoed = std::snprintf(echo.data(), echo.size(), "%s%s",
                                     prompt.data(), entered_bytes.data());
    emit_line({echo.data(), static_cast<std::size_t>(echoed)});
    draw_input();
    const Unlocked while_it_runs;
    run_line(entered_bytes.data());
}

// PgUp and PgDn: the view a page back or forward, never past the oldest
// page, and live again at the bottom.
void scroll_by(int lines) {
    const int held     = static_cast<int>(scrollback->lines());
    const int furthest = std::max(held - page_rows(), 0);
    lines_back         = std::clamp(lines_back + lines, 0, furthest);
    draw_output();
    draw_status();
}

// The two numbers of a CSI sequence's parameters, "a;b"; one that is not
// there is 0.
struct Parameters {
    int first  = 0;
    int second = 0;
};

Parameters parameters_of(std::string_view text) {
    Parameters parameters;
    const char *const end = text.data() + text.size();
    const auto [after, _] = std::from_chars(text.data(), end, parameters.first);
    if (after != end && *after == ';') {
        std::from_chars(after + 1, end, parameters.second);
    }
    return parameters;
}

// A CSI sequence: ESC [ params final.
void csi(std::string_view text, char final) {
    const Parameters parameters = parameters_of(text);
    switch (final) {
    case 'A':
        if (browsing < history->size()) {
            history_show(browsing + 1);
        }
        break;
    case 'B':
        if (browsing > 0) {
            history_show(browsing - 1);
        }
        break;
    case 'C':
        line.right();
        break;
    case 'D':
        line.left();
        break;
    case 'H':
        line.home();
        break;
    case 'F':
        line.end();
        break;
    case '~':
        switch (parameters.first) {
        case 1:
        case 7:
            line.home();
            break;
        case 4:
        case 8:
            line.end();
            break;
        case 5: // PgUp
            scroll_by(page_rows());
            break;
        case 6: // PgDn
            scroll_by(-page_rows());
            break;
        case 3:
            line.erase_at_cursor();
            break;
        default:
            break;
        }
        break;
    case 'R': // the size answer: wake up
        if (query_sent_us && parameters.first >= 4 && parameters.second >= 20) {
            screen_rows    = parameters.first;
            screen_columns = parameters.second;
            query_sent_us  = 0;
            vt100          = true;
            lines_back     = 0;
            draw_screen();
        }
        break;
    default:
        break;
    }
}

// A key outside an escape sequence.
void key(char byte) {
    switch (byte) {
    case '\r':
    case '\n':
        enter();
        break;
    case 0x7F:
    case 0x08: // backspace
        line.erase_before_cursor();
        break;
    case '\t':
        complete();
        break;
    case 0x01: // Ctrl-A
        line.home();
        break;
    case 0x05: // Ctrl-E
        line.end();
        break;
    case 0x03: // Ctrl-C
        line.clear();
        browsing = 0;
        break;
    case 0x15: // Ctrl-U
        line.erase_to_start();
        break;
    case 0x17: // Ctrl-W
        line.erase_word();
        break;
    default:
        if (static_cast<unsigned char>(byte) >= 0x20) {
            line.insert({&byte, 1});
        }
        break;
    }
}

void console_task(void *) {
    enum class State { normal, escape, csi, ss3 };
    State state = State::normal;
    std::array<char, 16> parameters;
    std::size_t parameter_count = 0;

    {
        const Locked locked;
        query_size();
    }
    while (true) {
        std::uint8_t byte;
        const int got =
                uart_read_bytes(console_uart, &byte, 1, pdMS_TO_TICKS(100));
        const Locked locked;
        if (query_sent_us
            && esp_timer_get_time() - query_sent_us > size_query_us) {
            query_sent_us = 0; // no answer: nothing attached, or no terminal
            draw_screen();     // a known terminal: lay out at the size we have
        }
        if (got <= 0) {
            continue;
        }
        const char character = static_cast<char>(byte);
        switch (state) {
        case State::escape:
            state           = character == '['   ? State::csi
                              : character == 'O' ? State::ss3
                                                 : State::normal;
            parameter_count = 0;
            break;
        case State::csi:
            if ((character >= '0' && character <= '9') || character == ';') {
                if (parameter_count < parameters.size()) {
                    parameters[parameter_count++] = character;
                }
            } else {
                csi({parameters.data(), parameter_count}, character);
                state = State::normal;
            }
            break;
        case State::ss3: // ESC O A … (application keys)
            csi({}, character);
            state = State::normal;
            break;
        case State::normal:
            if (character == 0x1B) {
                state = State::escape;
            } else {
                key(character);
            }
            break;
        }
        if (state == State::normal) {
            draw_input();
        }
    }
}

} // namespace

void console_print(const char *text, size_t length) {
    const Locked locked;
    for (const char byte : std::string_view(text, length)) {
        if (byte == '\n' || out_length == out.size()) {
            emit_line({out.data(), out_length});
            out_length = 0;
        }
        if (byte != '\n' && byte != '\r') {
            out[out_length++] = byte;
        }
    }
}

void console_register(const console_cmd_t *command) {
    if (command_count < commands.size()) {
        commands[command_count++] = command;
    }
}

int console_commands(const console_cmd_t *const **list) {
    *list = commands.data();
    return static_cast<int>(command_count);
}

void console_set_prompt(const char *text) {
    const Locked locked;
    std::snprintf(prompt.data(), prompt.size(), "%s", text);
    draw_input();
}

void console_set_status(const char *format, ...) {
    va_list arguments;
    va_start(arguments, format);
    {
        const Locked locked;
        std::vsnprintf(status.data(), status.size(), format, arguments);
        draw_status();
    }
    va_end(arguments);
}

void console_set_meter(int count) {
    const Locked locked;
    meter = std::max(count, 0);
    draw_status();
}

void console_init(void) {
    lock = xSemaphoreCreateRecursiveMutex();
    scrollback.emplace(external_block<char>(scrollback_bytes));
    history.emplace(external_block<console::Kept>(history_length));
    candidates.emplace(external_block<console::Kept>(max_candidates));

    uart_config_t configuration = {};
    configuration.baud_rate     = CONFIG_ESP_CONSOLE_UART_BAUDRATE;
    configuration.data_bits     = UART_DATA_8_BITS;
    configuration.parity        = UART_PARITY_DISABLE;
    configuration.stop_bits     = UART_STOP_BITS_1;
    configuration.flow_ctrl     = UART_HW_FLOWCTRL_DISABLE;
    configuration.source_clk    = UART_SCLK_DEFAULT;
    ESP_ERROR_CHECK(uart_param_config(console_uart, &configuration));
    ESP_ERROR_CHECK(uart_set_pin(console_uart, console_tx_gpio, console_rx_gpio,
                                 UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE));
    ESP_ERROR_CHECK(
            uart_driver_install(console_uart, 256, 1024, 0, nullptr, 0));
    uart_vfs_dev_use_driver(console_uart);
#ifdef FDEV_SETUP_STREAM
    std::fflush(stdout);
    stdout = &stream;
    stderr = &stream;
#endif
    xTaskCreatePinnedToCore(console_task, "console", 6144, nullptr,
                            TASK_PRIORITY_CONSOLE, nullptr,
                            0); // commands run here
}
