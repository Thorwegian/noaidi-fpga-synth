// console_core.hpp — the console's logic: scrollback, input line, history, completion
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// Nothing here knows the terminal or the chip (console.cpp does), so it is
// tested on the host: app/test/console_test.cpp.
//
// The scrollback, the history and the completion's candidates work in
// memory their owner hands them. On the chip that is the PSRAM: a printed
// line or an old command is written once and read only when someone asks
// for it, and the chip's own RAM is kept for what is worked on. The input
// line is worked on at every key, and is small: it stays in the object.

#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

namespace console {

// The input line's size, the byte that ends it for a command included.
inline constexpr std::size_t line_capacity = 160;

// A UTF-8 byte that continues a character.
constexpr bool continues_character(char byte) {
    return (static_cast<unsigned char>(byte) & 0xC0) == 0x80;
}

// Display columns of UTF-8 text: its characters, each taken for one column.
constexpr int columns(std::string_view text) {
    return static_cast<int>(std::ranges::count_if(text, [](char byte) {
        return !continues_character(byte);
    }));
}

// ── The scrollback ──────────────────────────────────────────────────
// Every printed line, newest last, in one block of memory used as a ring.
// A line is stored as its length, its text and its length again, so the
// ring is walked from either end without a table of where the lines are.
// A line that finds no room pushes the oldest ones out.
class Scrollback {
public:
    // A place between two lines, for walking from the newest line towards
    // the oldest. A line added to the scrollback ends its use.
    class Cursor {
        friend class Scrollback;
        std::size_t position_ = 0;
        std::size_t lines_    = 0; // older than the cursor
    };

    explicit Scrollback(std::span<char> storage) : storage_(storage) {}

    std::size_t lines() const {
        return lines_;
    }

    void add(std::string_view line) {
        if (storage_.size() <= framing) {
            return;
        }
        line                     = line.substr(0,
                                               std::min(longest_line, storage_.size() - framing));
        const std::size_t record = line.size() + framing;
        while (used_ + record > storage_.size()) {
            drop_oldest();
        }
        write_length(head_, line.size());
        write(head_ + length_bytes, line);
        write_length(head_ + length_bytes + line.size(), line.size());
        head_ = wrapped(head_ + record);
        used_ += record;
        ++lines_;
    }

    // After the newest line.
    Cursor newest() const {
        Cursor cursor;
        cursor.position_ = head_;
        cursor.lines_    = lines_;
        return cursor;
    }

    // Move the cursor back over `count` lines, or to the oldest.
    void skip(Cursor &cursor, std::size_t count) const {
        for (; count > 0 && cursor.lines_ > 0; --count) {
            step_back(cursor);
        }
    }

    // The line before the cursor, copied into `buffer` and cut to its size,
    // with the cursor moved back over it. Nothing before the oldest line.
    std::optional<std::string_view> previous(Cursor &cursor,
                                             std::span<char> buffer) const {
        if (cursor.lines_ == 0) {
            return std::nullopt;
        }
        const std::size_t length = step_back(cursor);
        const std::size_t copied = std::min(length, buffer.size());
        read(cursor.position_ + length_bytes, buffer.first(copied));
        return std::string_view(buffer.data(), copied);
    }

private:
    // A line's length is two bytes, low byte first, before and after it.
    static constexpr std::size_t length_bytes = 2;
    static constexpr std::size_t framing      = 2 * length_bytes;
    static constexpr std::size_t longest_line = 0xFFFF;

    std::size_t wrapped(std::size_t position) const {
        return position % storage_.size();
    }

    void write(std::size_t position, std::string_view bytes) {
        position = wrapped(position);
        const std::size_t first =
                std::min(bytes.size(), storage_.size() - position);
        std::copy_n(bytes.data(), first, storage_.data() + position);
        std::copy_n(bytes.data() + first, bytes.size() - first,
                    storage_.data());
    }

    void read(std::size_t position, std::span<char> bytes) const {
        position = wrapped(position);
        const std::size_t first =
                std::min(bytes.size(), storage_.size() - position);
        std::copy_n(storage_.data() + position, first, bytes.data());
        std::copy_n(storage_.data(), bytes.size() - first,
                    bytes.data() + first);
    }

    void write_length(std::size_t position, std::size_t length) {
        const std::array<char, length_bytes> bytes = {
                static_cast<char>(length & 0xFF),
                static_cast<char>(length >> 8)};
        write(position, std::string_view(bytes.data(), bytes.size()));
    }

    std::size_t length_at(std::size_t position) const {
        std::array<char, length_bytes> bytes;
        read(position, bytes);
        return static_cast<unsigned char>(bytes[0])
               | static_cast<std::size_t>(static_cast<unsigned char>(bytes[1]))
                         << 8;
    }

    // Move the cursor back over one line, which there is, and give its
    // length. The cursor is then at the line's first length.
    std::size_t step_back(Cursor &cursor) const {
        const std::size_t length =
                length_at(cursor.position_ + storage_.size() - length_bytes);
        cursor.position_ = wrapped(cursor.position_ + storage_.size()
                                   - (length + framing));
        --cursor.lines_;
        return length;
    }

    void drop_oldest() {
        const std::size_t record = length_at(tail_) + framing;
        tail_                    = wrapped(tail_ + record);
        used_ -= record;
        --lines_;
    }

    std::span<char> storage_;
    std::size_t head_  = 0; // where the next line goes
    std::size_t tail_  = 0; // the oldest line
    std::size_t used_  = 0;
    std::size_t lines_ = 0;
};

// ── The input line ──────────────────────────────────────────────────
// The line being typed and its cursor, both in bytes; the cursor never
// rests inside a UTF-8 character. The line is always one byte short of its
// capacity, the byte that ends it for a command.
class Line {
public:
    std::string_view text() const {
        return {bytes_.data(), length_};
    }

    std::size_t cursor() const {
        return cursor_;
    }

    std::string_view before_cursor() const {
        return text().substr(0, cursor_);
    }

    // The whole line replaced, the cursor at its end.
    void set(std::string_view text) {
        length_ = std::min(text.size(), bytes_.size() - 1);
        std::copy_n(text.data(), length_, bytes_.data());
        cursor_ = length_;
    }

    void clear() {
        set({});
    }

    // The bytes from `from` to the cursor replaced by `text`, the cursor
    // after it. Left as it was, and false, when the line would be too long.
    bool replace_before_cursor(std::size_t from, std::string_view text) {
        const std::size_t tail = length_ - cursor_;
        if (from + text.size() + tail >= bytes_.size()) {
            return false;
        }
        // What follows the cursor moves first, over itself: from its far
        // end when it moves right.
        char *const tail_from = bytes_.data() + cursor_;
        char *const tail_to   = bytes_.data() + from + text.size();
        if (tail_to > tail_from) {
            std::copy_backward(tail_from, tail_from + tail, tail_to + tail);
        } else {
            std::copy(tail_from, tail_from + tail, tail_to);
        }
        std::copy_n(text.data(), text.size(), bytes_.data() + from);
        length_ = from + text.size() + tail;
        cursor_ = from + text.size();
        return true;
    }

    void insert(std::string_view text) {
        replace_before_cursor(cursor_, text);
    }

    // The bytes from `from` up to `to` removed, the cursor where they were.
    void erase(std::size_t from, std::size_t to) {
        std::copy(bytes_.data() + to, bytes_.data() + length_,
                  bytes_.data() + from);
        length_ -= to - from;
        cursor_ = from;
    }

    void left() {
        while (cursor_ > 0 && continues_character(bytes_[--cursor_])) {
        }
    }

    void right() {
        if (cursor_ < length_) {
            while (++cursor_ < length_
                   && continues_character(bytes_[cursor_])) {
            }
        }
    }

    void home() {
        cursor_ = 0;
    }

    void end() {
        cursor_ = length_;
    }

    // The character before the cursor removed.
    void erase_before_cursor() {
        if (cursor_ > 0) {
            const std::size_t to = cursor_;
            left();
            erase(cursor_, to);
        }
    }

    // The character at the cursor removed.
    void erase_at_cursor() {
        if (cursor_ < length_) {
            const std::size_t from = cursor_;
            right();
            erase(from, cursor_);
        }
    }

    // The word before the cursor removed, with the spaces after it.
    void erase_word() {
        const std::size_t to = cursor_;
        while (cursor_ > 0 && bytes_[cursor_ - 1] == ' ') {
            --cursor_;
        }
        while (cursor_ > 0 && bytes_[cursor_ - 1] != ' ') {
            --cursor_;
        }
        erase(cursor_, to);
    }

    void erase_to_start() {
        erase(0, cursor_);
    }

private:
    std::array<char, line_capacity> bytes_{};
    std::size_t length_ = 0;
    std::size_t cursor_ = 0;
};

// A line that is kept: a command of the history, a candidate of a
// completion. Cut to what an input line holds.
struct Kept {
    std::array<char, line_capacity> bytes;
    std::uint8_t length;

    std::string_view text() const {
        return {bytes.data(), length};
    }

    void set(std::string_view text) {
        length = static_cast<std::uint8_t>(
                std::min(text.size(), bytes.size() - 1));
        std::copy_n(text.data(), length, bytes.data());
    }
};

// ── History ─────────────────────────────────────────────────────────
// The commands entered, newest first, as many as the storage holds: a new
// one takes the oldest's place.
class History {
public:
    explicit History(std::span<Kept> storage) : storage_(storage) {}

    std::size_t size() const {
        return size_;
    }

    // Keep a command as the newest, unless it is empty or the newest again.
    void add(std::string_view command) {
        if (storage_.empty() || command.empty()
            || (size_ > 0 && entry(0) == command)) {
            return;
        }
        newest_ = (newest_ + storage_.size() - 1) % storage_.size();
        storage_[newest_].set(command);
        size_ = std::min(size_ + 1, storage_.size());
    }

    // The command `age` entries back; 0 is the newest.
    std::string_view entry(std::size_t age) const {
        return storage_[(newest_ + age) % storage_.size()].text();
    }

private:
    std::span<Kept> storage_;
    std::size_t newest_ = 0;
    std::size_t size_   = 0;
};

// ── Completion ──────────────────────────────────────────────────────
// What Tab could complete the argument under the cursor to. One more than
// the storage holds is not kept.
class Candidates {
public:
    explicit Candidates(std::span<Kept> storage) : storage_(storage) {}

    void clear() {
        size_ = 0;
    }

    void add(std::string_view candidate) {
        if (size_ < storage_.size()) {
            storage_[size_++].set(candidate);
        }
    }

    std::span<const Kept> all() const {
        return storage_.first(size_);
    }

    // What every candidate starts with; nothing when there is none.
    std::string_view common_prefix() const {
        if (size_ == 0) {
            return {};
        }
        std::string_view common = storage_[0].text();
        for (const Kept &candidate : all().subspan(1)) {
            const std::string_view text = candidate.text();
            const auto [end, _]         = std::ranges::mismatch(common, text);
            common                      = common.substr(
                    0, static_cast<std::size_t>(end - common.begin()));
        }
        return common;
    }

private:
    std::span<Kept> storage_;
    std::size_t size_ = 0;
};

// The argument the cursor is in: where it starts in the line, and which it
// is (0 is the command's name). Spaces inside "double quotes" do not end
// an argument. A cursor after a space starts a new, empty argument there.
struct Argument {
    std::size_t start;
    int index;
};

constexpr Argument argument_at_cursor(std::string_view before_cursor) {
    Argument argument = {before_cursor.size(), 0};
    bool quoted       = false;
    bool inside       = false;
    for (std::size_t i = 0; i < before_cursor.size(); ++i) {
        const char byte = before_cursor[i];
        if (byte == '"') {
            quoted = !quoted;
        }
        if (byte == ' ' && !quoted) {
            if (inside) {
                ++argument.index;
            }
            inside = false;
        } else if (!inside) {
            inside         = true;
            argument.start = i;
        }
    }
    if (!inside) {
        argument.start = before_cursor.size();
    }
    return argument;
}

// `text` without its double quotes, in `buffer`, cut to the buffer's size.
constexpr std::string_view unquoted(std::string_view text,
                                    std::span<char> buffer) {
    std::size_t length = 0;
    for (const char byte : text) {
        if (byte != '"' && length < buffer.size()) {
            buffer[length++] = byte;
        }
    }
    return {buffer.data(), length};
}

// The first word of a line: the command's name.
constexpr std::string_view first_word(std::string_view line) {
    const std::size_t start = line.find_first_not_of(' ');
    if (start == std::string_view::npos) {
        return {};
    }
    return line.substr(start, line.find(' ', start) - start);
}

// Split a line into arguments on spaces, in place: each argument is ended
// where it stands and `arguments` points at them, as a command's
// `char **argv` wants them. "Double quotes" keep spaces and are removed.
// Returns how many there are, at most what `arguments` holds.
inline std::size_t split_arguments(char *line, std::span<char *> arguments) {
    std::size_t count = 0;
    char *read        = line;
    while (*read != '\0' && count < arguments.size()) {
        while (*read == ' ') {
            ++read;
        }
        if (*read == '\0') {
            break;
        }
        char *write        = read;
        arguments[count++] = write;
        bool quoted        = false;
        while (*read != '\0' && (quoted || *read != ' ')) {
            if (*read == '"') {
                quoted = !quoted;
            } else {
                *write++ = *read;
            }
            ++read;
        }
        if (*read != '\0') {
            ++read;
        }
        *write = '\0';
    }
    return count;
}

} // namespace console
