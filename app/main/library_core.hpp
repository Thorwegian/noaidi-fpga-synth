// library_core.hpp — the banks and their programs as SysEx frames
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// docs/midi_schema.md, "The library". A surface learns which program a
// channel holds the standard way, from Bank Select and Program Change. What
// those numbers are called it asks for here:
//
//   banks request     F0 7D 4E 4F 40 F7
//   bank              F0 7D 4E 4F 41 <bank> <programs> <name> F7
//   programs request  F0 7D 4E 4F 42 <bank> F7
//   programs          F0 7D 4E 4F 43 <bank> <first> <names> F7
//   banks end         F0 7D 4E 4F 44 <banks> F7
//
// and what is done to them it asks for with an edit (bank_edit.hpp), which
// the synth answers with an outcome, and tells every surface of with a
// changed:
//
//   save              F0 7D 4E 4F 45 <channel> <row> <name> F7
//   clear             F0 7D 4E 4F 46 <row> F7
//   rename            F0 7D 4E 4F 47 <row> <name> F7
//   move              F0 7D 4E 4F 48 <landing> <row> <row> F7
//   copy              F0 7D 4E 4F 49 <landing> <row> <row> F7
//   new bank          F0 7D 4E 4F 4A <bank> <name> F7
//   clear bank        F0 7D 4E 4F 4B <bank> F7
//   rename bank       F0 7D 4E 4F 4C <bank> <name> F7
//   move bank         F0 7D 4E 4F 4D <landing> <bank> <bank> F7
//   scan              F0 7D 4E 4F 4E F7
//   outcome           F0 7D 4E 4F 4F <op> <fault> <words> F7
//   changed           F0 7D 4E 4F 50 F7
//
// <row> is a <bank> and a program, 0 … 127; <channel> is 0 … 15, the
// channel whose sound is saved; <landing> is 0 to replace what is at the
// row and 1 to insert; a move and a copy name the row they are from and
// then the row they go to. An outcome names the op it answers, its fault
// (banks::Fault; 0 when the edit was done) and the fault in words.
//
// <bank>, <programs> and <banks> are 14-bit numbers as two septets, the
// higher first; <first> is the number of the frame's first program. <name>
// and <words> are UTF-8, a bank's <name> in a bank frame with its section's
// before it ("Factory/Pads"), and
// <names> one entry after the other for the bank's rows from <first> on,
// each a byte of flags (bit 0: the preset is the user's, under
// Presets/User), the name in UTF-8 and a zero byte. A row with no name is
// empty. All three are packed seven bytes into eight, as File Dump packs a
// file's data (file_dump_core.hpp), and run to the frame's end.
//
// A banks request is answered with a bank frame for each bank, in the order
// of their numbers, and a banks end. A programs request is answered with
// the bank's frame and then its rows up to the last that holds a preset, as
// many to a frame as it holds; a bank that is not there answers with no
// programs and no name. <programs> is how many presets the bank holds, the
// empty rows not counted.
//
// A name that no frame has room for is cut at a character's boundary.
//
// No ESP-IDF here: the host test builds and reads the frames
// (app/test/library_test.cpp).

#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "bank_edit.hpp"
#include "file_dump_core.hpp"

namespace library {

inline constexpr uint8_t op_banks_request    = 0x40;
inline constexpr uint8_t op_bank             = 0x41;
inline constexpr uint8_t op_programs_request = 0x42;
inline constexpr uint8_t op_programs         = 0x43;
inline constexpr uint8_t op_banks_end        = 0x44;
inline constexpr uint8_t op_save             = 0x45;
inline constexpr uint8_t op_clear            = 0x46;
inline constexpr uint8_t op_rename           = 0x47;
inline constexpr uint8_t op_move             = 0x48;
inline constexpr uint8_t op_copy             = 0x49;
inline constexpr uint8_t op_new_bank         = 0x4A;
inline constexpr uint8_t op_clear_bank       = 0x4B;
inline constexpr uint8_t op_rename_bank      = 0x4C;
inline constexpr uint8_t op_move_bank        = 0x4D;
inline constexpr uint8_t op_scan             = 0x4E;
inline constexpr uint8_t op_outcome          = 0x4F;
inline constexpr uint8_t op_changed          = 0x50;

inline constexpr std::array<uint8_t, 3> signature = {0x7D, 0x4E, 0x4F};

// The bytes a frame may have between F0 and F7 (MIDI_SYSEX_MAX).
inline constexpr std::size_t payload_max = 255;

inline constexpr uint8_t flag_users = 0x01;

// A whole frame, F0 to F7.
using Frame = std::vector<uint8_t>;

// One row of a bank, as the surface is told of it: no name where it is
// empty.
struct Program {
    std::string_view name;
    bool users;
};

// What a surface asks.
struct Request {
    enum class Kind { banks, programs, edit } kind;
    int bank        = 0; // of a programs request
    uint8_t op      = 0; // of an edit, which its outcome names
    uint8_t channel = 0; // of a save: whose sound it is
    banks::Edit edit{};
};

// The longest head of text, of at most `bytes` bytes, that ends where a
// UTF-8 character does.
constexpr std::string_view fitting(std::string_view text, std::size_t bytes) {
    if (text.size() <= bytes) {
        return text;
    }
    std::size_t end = bytes;
    while (end > 0 && (static_cast<uint8_t>(text[end]) & 0xC0) == 0x80) {
        end--; // a continuation byte: its character began earlier
    }
    return text.substr(0, end);
}

namespace detail {

// How many bytes can be packed into `encoded` bytes of a frame.
constexpr std::size_t room_for(std::size_t encoded) {
    return encoded / file_dump::group_encoded * file_dump::group_stored
           + (encoded % file_dump::group_encoded > 1
                      ? encoded % file_dump::group_encoded - 1
                      : 0);
}

inline Frame begin(uint8_t op) {
    Frame frame = {0xF0};
    frame.insert(frame.end(), signature.begin(), signature.end());
    frame.push_back(op);
    return frame;
}

inline void put_number(Frame &frame, int number) {
    frame.push_back(static_cast<uint8_t>((number >> 7) & 0x7F));
    frame.push_back(static_cast<uint8_t>(number & 0x7F));
}

inline void put_packed(Frame &frame, std::span<const uint8_t> stored) {
    const std::size_t at = frame.size();
    frame.resize(at + file_dump::encoded_size(stored.size()));
    file_dump::encode(stored, std::span(frame).subspan(at));
}

inline std::span<const uint8_t> bytes_of(std::string_view text) {
    return {reinterpret_cast<const uint8_t *>(text.data()), text.size()};
}

// What a frame has before its packed part, between F0 and F7: the
// signature, the op, and of a bank's and a programs frame the bank and two
// more septets or one, of an outcome the op it answers and the fault.
inline constexpr std::size_t bank_head     = signature.size() + 1 + 2 + 2;
inline constexpr std::size_t programs_head = signature.size() + 1 + 2 + 1;
inline constexpr std::size_t outcome_head  = signature.size() + 1 + 1 + 1;

// A frame's fields read in their order. A field the frame does not have
// reads as zero, and the frame is then not whole.
class Fields {
public:
    explicit Fields(std::span<const uint8_t> fields) : rest_(fields) {}

    uint8_t septet() {
        if (rest_.empty()) {
            whole_ = false;
            return 0;
        }
        const uint8_t value = rest_.front() & 0x7F;
        rest_               = rest_.subspan(1);
        return value;
    }

    // A 14-bit number, the higher septet first.
    int number() {
        const int higher = septet();
        return higher << 7 | septet();
    }

    banks::Row row() {
        const int bank = number();
        return {bank, septet()};
    }

    // What is left of the frame, unpacked.
    std::string text() {
        std::string stored(file_dump::stored_size(rest_.size()).value_or(0),
                           '\0');
        const auto decoded = file_dump::decode(
                rest_, std::span(reinterpret_cast<uint8_t *>(stored.data()),
                                 stored.size()));
        whole_ = whole_ && decoded.has_value();
        rest_  = {};
        return stored;
    }

    // Whether the frame had every field read, and nothing after them.
    bool whole() const {
        return whole_ && rest_.empty();
    }

private:
    std::span<const uint8_t> rest_;
    bool whole_ = true;
};

} // namespace detail

// The most a bank's name, a frame's programs and an outcome's words may
// be, in bytes.
inline constexpr std::size_t bank_name_max =
        detail::room_for(payload_max - detail::bank_head);
inline constexpr std::size_t programs_max =
        detail::room_for(payload_max - detail::programs_head);
inline constexpr std::size_t words_max =
        detail::room_for(payload_max - detail::outcome_head);

inline Frame bank_frame(int bank, int programs, std::string_view name) {
    Frame frame = detail::begin(op_bank);
    detail::put_number(frame, bank);
    detail::put_number(frame, programs);
    detail::put_packed(frame, detail::bytes_of(fitting(name, bank_name_max)));
    frame.push_back(0xF7);
    return frame;
}

// A bank's rows, from row 0 on, in as few frames as hold them.
inline std::vector<Frame> programs_frames(int bank,
                                          std::span<const Program> programs) {
    std::vector<Frame> frames;
    std::vector<uint8_t> entries;
    int first        = 0;
    const auto flush = [&](int next) {
        if (entries.empty()) {
            return;
        }
        Frame frame = detail::begin(op_programs);
        detail::put_number(frame, bank);
        frame.push_back(static_cast<uint8_t>(first));
        detail::put_packed(frame, entries);
        frame.push_back(0xF7);
        frames.push_back(std::move(frame));
        entries.clear();
        first = next;
    };
    for (std::size_t number = 0; number < programs.size(); number++) {
        // An entry is its flags, its name and a zero.
        const std::string_view name =
                fitting(programs[number].name, programs_max - 2);
        if (entries.size() + name.size() + 2 > programs_max) {
            flush(static_cast<int>(number));
        }
        entries.push_back(programs[number].users ? flag_users : 0);
        entries.insert(entries.end(), name.begin(), name.end());
        entries.push_back(0);
    }
    flush(static_cast<int>(programs.size()));
    return frames;
}

inline Frame banks_end_frame(int banks) {
    Frame frame = detail::begin(op_banks_end);
    detail::put_number(frame, banks);
    frame.push_back(0xF7);
    return frame;
}

// What an edit came to, for the surface that asked for it.
inline Frame outcome_frame(uint8_t op, const banks::Outcome &outcome) {
    Frame frame = detail::begin(op_outcome);
    frame.push_back(op);
    frame.push_back(static_cast<uint8_t>(outcome.fault));
    detail::put_packed(frame,
                       detail::bytes_of(fitting(outcome.words, words_max)));
    frame.push_back(0xF7);
    return frame;
}

// The table is another: a surface that shows it asks anew.
inline Frame changed_frame() {
    Frame frame = detail::begin(op_changed);
    frame.push_back(0xF7);
    return frame;
}

// The request in a frame's payload (the bytes between F0 and F7), if it is
// one. An edit's frame that lacks a field, or has more than its fields, is
// none.
inline std::optional<Request> request_of(std::span<const uint8_t> payload) {
    using Kind = banks::Edit::Kind;
    if (payload.size() < signature.size() + 1
        || !std::equal(signature.begin(), signature.end(), payload.begin())) {
        return std::nullopt;
    }
    const uint8_t op = payload[signature.size()];
    detail::Fields fields(payload.subspan(signature.size() + 1));
    Request request{.kind = Request::Kind::edit, .op = op};
    banks::Edit &edit = request.edit;
    // What a move and a copy have: how they land, where from and where to.
    const auto landing = [&] {
        const uint8_t given = fields.septet();
        edit.landing =
                given == 1 ? banks::Landing::insert : banks::Landing::replace;
        return given <= 1;
    };
    bool known = true;
    switch (op) {
    case op_banks_request:
        return Request{.kind = Request::Kind::banks};
    case op_programs_request:
        if (payload.size() < signature.size() + 3) {
            return std::nullopt;
        }
        return Request{.kind = Request::Kind::programs,
                       .bank = fields.number()};
    case op_save:
        edit.kind       = Kind::save;
        request.channel = fields.septet();
        edit.at         = fields.row();
        edit.name       = fields.text();
        known           = request.channel < 16;
        break;
    case op_clear:
        edit.kind = Kind::clear;
        edit.at   = fields.row();
        break;
    case op_rename:
        edit.kind = Kind::rename;
        edit.at   = fields.row();
        edit.name = fields.text();
        break;
    case op_move:
    case op_copy:
        edit.kind = op == op_move ? Kind::move : Kind::copy;
        known     = landing();
        edit.at   = fields.row();
        edit.to   = fields.row();
        break;
    case op_new_bank:
    case op_rename_bank:
        edit.kind    = op == op_new_bank ? Kind::new_bank : Kind::rename_bank;
        edit.at.bank = fields.number();
        edit.name    = fields.text();
        break;
    case op_clear_bank:
        edit.kind    = Kind::clear_bank;
        edit.at.bank = fields.number();
        break;
    case op_move_bank:
        edit.kind    = Kind::move_bank;
        known        = landing();
        edit.at.bank = fields.number();
        edit.to.bank = fields.number();
        break;
    case op_scan:
        edit.kind = Kind::scan;
        break;
    default:
        return std::nullopt;
    }
    if (!known || !fields.whole()) {
        return std::nullopt;
    }
    return request;
}

} // namespace library
