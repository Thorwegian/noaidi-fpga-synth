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
// <bank>, <programs> and <banks> are 14-bit numbers as two septets, the
// higher first; <first> is the number of the frame's first program. <name>
// is UTF-8, and <names> one entry after the other for the programs from
// <first> on, each a byte of flags (bit 0: the preset is the user's, under
// Presets/User), the name in UTF-8 and a zero byte. Both are packed seven
// bytes into eight, as File Dump packs a file's data (file_dump_core.hpp).
//
// A banks request is answered with a bank frame for each bank, in the order
// of their numbers, and a banks end. A programs request is answered with
// the bank's frame and then its programs, as many to a frame as it holds;
// a bank that is not there answers with no programs and no name.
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

#include "file_dump_core.hpp"

namespace library {

inline constexpr uint8_t op_banks_request    = 0x40;
inline constexpr uint8_t op_bank             = 0x41;
inline constexpr uint8_t op_programs_request = 0x42;
inline constexpr uint8_t op_programs         = 0x43;
inline constexpr uint8_t op_banks_end        = 0x44;

inline constexpr std::array<uint8_t, 3> signature = {0x7D, 0x4E, 0x4F};

// The bytes a frame may have between F0 and F7 (MIDI_SYSEX_MAX).
inline constexpr std::size_t payload_max = 255;

inline constexpr uint8_t flag_users = 0x01;

inline constexpr std::string_view users_presets = "Presets/User/";
inline constexpr std::string_view preset_suffix = ".toml";

// A whole frame, F0 to F7.
using Frame = std::vector<uint8_t>;

// One program of a bank, as the surface is told of it.
struct Program {
    std::string_view name;
    bool users;
};

// What a surface asks.
struct Request {
    enum class Kind { banks, programs } kind;
    int bank; // of a programs request
};

// A program's name and whose it is, from its path in banks.toml: the
// preset's name is its file's without the suffix.
constexpr Program program_of(std::string_view path) {
    std::string_view name = path.substr(path.rfind('/') + 1);
    if (name.ends_with(preset_suffix)) {
        name.remove_suffix(preset_suffix.size());
    }
    return {name, path.starts_with(users_presets)};
}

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
// signature, the op, the bank, and two more septets or one.
inline constexpr std::size_t bank_head     = signature.size() + 1 + 2 + 2;
inline constexpr std::size_t programs_head = signature.size() + 1 + 2 + 1;

} // namespace detail

// The most a bank's name and a frame's programs may be, in bytes.
inline constexpr std::size_t bank_name_max =
        detail::room_for(payload_max - detail::bank_head);
inline constexpr std::size_t programs_max =
        detail::room_for(payload_max - detail::programs_head);

inline Frame bank_frame(int bank, int programs, std::string_view name) {
    Frame frame = detail::begin(op_bank);
    detail::put_number(frame, bank);
    detail::put_number(frame, programs);
    detail::put_packed(frame, detail::bytes_of(fitting(name, bank_name_max)));
    frame.push_back(0xF7);
    return frame;
}

// A bank's programs, from program 0 on, in as few frames as hold them.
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

// The request in a frame's payload (the bytes between F0 and F7), if it is
// one.
constexpr std::optional<Request> request_of(std::span<const uint8_t> payload) {
    if (payload.size() < signature.size() + 1
        || !std::equal(signature.begin(), signature.end(), payload.begin())) {
        return std::nullopt;
    }
    const std::span<const uint8_t> fields =
            payload.subspan(signature.size() + 1);
    switch (payload[signature.size()]) {
    case op_banks_request:
        return Request{Request::Kind::banks, 0};
    case op_programs_request:
        if (fields.size() < 2) {
            return std::nullopt;
        }
        return Request{Request::Kind::programs,
                       (fields[0] & 0x7F) << 7 | (fields[1] & 0x7F)};
    default:
        return std::nullopt;
    }
}

} // namespace library
