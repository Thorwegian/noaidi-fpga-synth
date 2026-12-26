// file_dump_core.hpp — MIDI's File Dump, as arithmetic and two state machines
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// File Dump is the MIDI specification's own way of carrying a file between
// two devices (MIDI 1.0 Detailed Specification 4.2.1, "File Dump", pages 41
// to 46, and "Generic Handshaking Messages", page 36). It is Universal
// System Exclusive, so it travels wherever MIDI does, and a librarian that
// knows the specification can speak it.
//
//   request      F0 7E <to> 07 03 <from> <type> <name> F7
//   header       F0 7E <to> 07 01 <from> <type> <length> <name> F7
//   data packet  F0 7E <to> 07 02 <number> <count> <data> <checksum> F7
//   handshake    F0 7E <to> <7B end of file | 7C wait | 7D cancel | 7E NAK
//                | 7F ACK> <number> F7
//
// <type> is four ASCII characters, <length> the file's bytes in four
// septets, the lowest first (nought when it is not known), <number> a
// packet's count from 0, wrapping after 127, <count> the data's bytes less
// one, and <checksum> the XOR of every byte after F0 and before itself.
// <data> is the file's bytes seven at a time: their top bits in one byte,
// the first byte's highest, then the seven without them.
//
// What is the synth's own here, where the specification leaves room:
//
// - A name is a path from the storage's root, its folders parted by "/"
//   (the specification lets ":" and "\" part a path; neither is allowed in
//   a name of ours, docs/storage_format.md "Names"). An empty name, the
//   specification's "whatever is currently loaded", is not answered.
// - A name is printable ASCII in the specification and UTF-8 on the
//   storage, so every byte outside 20 to 7E hex, and "%" itself, travels as
//   "%" and its two hex digits (RFC 3986, section 2.1).
//
// The messages are parsed and built here, and the two ends' rules are the
// Receiver and the Sender: neither touches a file, a queue or a clock, so
// app/test/file_dump_test.cpp runs them against each other on the host.
// file_dump.cpp is the task that gives them the storage and the MIDI ports.

#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>

#include "storage_name.hpp"

namespace file_dump {

// ---- the numbers ------------------------------------------------------------

inline constexpr uint8_t universal_non_real_time = 0x7E;
inline constexpr uint8_t sub_id_file_dump        = 0x07;
// "All call": every device answers. Never a message's source.
inline constexpr uint8_t all_devices = 0x7F;

enum class Kind : uint8_t { header = 0x01, data_packet = 0x02, request = 0x03 };

enum class Handshake : uint8_t {
    end_of_file = 0x7B,
    wait        = 0x7C,
    cancel      = 0x7D,
    nak         = 0x7E,
    ack         = 0x7F,
};

// A packet's data: seven of the file's bytes are eight on the wire, and a
// packet carries sixteen such groups at the most.
inline constexpr std::size_t group_stored       = 7;
inline constexpr std::size_t group_encoded      = 8;
inline constexpr std::size_t packet_encoded_max = 128;
inline constexpr std::size_t packet_stored_max =
        packet_encoded_max / group_encoded * group_stored;
inline constexpr uint8_t packet_number_mask = 0x7F;

// The bytes between F0 and F7 of the longest message this builds or takes,
// which is the most a SysEx frame of the firmware's holds (midi_parser.h):
// a data packet needs 135 of them, and the rest is room for a name.
inline constexpr std::size_t payload_max = 255;

// The same packet in error this many times running ends the transfer.
inline constexpr int error_limit = 3;

// A length is four septets.
inline constexpr uint32_t length_max = (1u << 28) - 1;

using Type                        = std::array<char, 4>;
inline constexpr Type type_binary = {'B', 'I', 'N', ' '};
inline constexpr Type type_text   = {'T', 'E', 'X', 'T'};

// ---- the data's seven bits --------------------------------------------------

constexpr std::size_t encoded_size(std::size_t stored) {
    const std::size_t rest = stored % group_stored;
    return stored / group_stored * group_encoded + (rest ? rest + 1 : 0);
}

// None for a size no encoding has: a group of its top bits alone.
constexpr std::optional<std::size_t> stored_size(std::size_t encoded) {
    const std::size_t rest = encoded % group_encoded;
    if (rest == 1) {
        return std::nullopt;
    }
    return encoded / group_encoded * group_stored + (rest ? rest - 1 : 0);
}

// The file's bytes as the wire's, into `encoded`, which has room for
// encoded_size() of them. Returns how many were written.
constexpr std::size_t encode(std::span<const uint8_t> stored,
                             std::span<uint8_t> encoded) {
    std::size_t out = 0;
    for (std::size_t at = 0; at < stored.size(); at += group_stored) {
        const auto group =
                stored.subspan(at, std::min(group_stored, stored.size() - at));
        uint8_t top_bits = 0;
        for (std::size_t i = 0; i < group.size(); ++i) {
            top_bits |= static_cast<uint8_t>((group[i] >> 7) << (6 - i));
        }
        encoded[out++] = top_bits;
        for (const uint8_t byte : group) {
            encoded[out++] = byte & 0x7F;
        }
    }
    return out;
}

// The wire's bytes as the file's, into `stored`, which has room for
// stored_size() of them. Returns how many were written; none for a size no
// encoding has.
constexpr std::optional<std::size_t> decode(std::span<const uint8_t> encoded,
                                            std::span<uint8_t> stored) {
    if (!stored_size(encoded.size())) {
        return std::nullopt;
    }
    std::size_t out = 0;
    for (std::size_t at = 0; at < encoded.size(); at += group_encoded) {
        const auto group = encoded.subspan(
                at, std::min(group_encoded, encoded.size() - at));
        const uint8_t top_bits = group[0];
        for (std::size_t i = 1; i < group.size(); ++i) {
            stored[out++] = static_cast<uint8_t>(
                    group[i] | (((top_bits >> (7 - i)) & 1) << 7));
        }
    }
    return out;
}

constexpr uint8_t checksum(std::span<const uint8_t> bytes) {
    uint8_t sum = 0;
    for (const uint8_t byte : bytes) {
        sum ^= byte;
    }
    return sum;
}

// ---- a name and its path ----------------------------------------------------

// A path as a message's name.
inline std::string name_of(std::string_view path) {
    constexpr std::string_view digits = "0123456789ABCDEF";
    std::string name;
    for (const char character : path) {
        const auto byte = static_cast<uint8_t>(character);
        if (byte < 0x20 || byte > 0x7E || byte == '%') {
            name += '%';
            name += digits[byte >> 4];
            name += digits[byte & 0x0F];
        } else {
            name += character;
        }
    }
    return name;
}

// A message's name as the path it stands for. None when the name holds a
// byte that is not printable ASCII, or a "%" without its two hex digits.
inline std::optional<std::string> path_of(std::string_view name) {
    const auto digit = [](char character) -> std::optional<uint8_t> {
        if (character >= '0' && character <= '9') {
            return static_cast<uint8_t>(character - '0');
        }
        if (character >= 'A' && character <= 'F') {
            return static_cast<uint8_t>(character - 'A' + 10);
        }
        if (character >= 'a' && character <= 'f') {
            return static_cast<uint8_t>(character - 'a' + 10);
        }
        return std::nullopt;
    };
    std::string path;
    for (std::size_t at = 0; at < name.size(); ++at) {
        const auto byte = static_cast<uint8_t>(name[at]);
        if (byte < 0x20 || byte > 0x7E) {
            return std::nullopt;
        }
        if (name[at] != '%') {
            path += name[at];
            continue;
        }
        if (at + 2 >= name.size()) {
            return std::nullopt;
        }
        const auto high = digit(name[at + 1]);
        const auto low  = digit(name[at + 2]);
        if (!high || !low) {
            return std::nullopt;
        }
        path += static_cast<char>(*high << 4 | *low);
        at += 2;
    }
    return path;
}

// Whether every part of a path, the folders and then the file's name, is
// one `sound` allows; the parts are parted by single "/".
template <typename Sound>
constexpr bool every_part(std::string_view path, Sound sound) {
    while (true) {
        const std::size_t end = path.find('/');
        const bool last       = end == std::string_view::npos;
        if (!sound(path.substr(0, end), last)) {
            return false;
        }
        if (last) {
            return true;
        }
        path.remove_prefix(end + 1);
    }
}

// Whether a path stays under the storage's root, to which it is joined as
// it stands: no part of it empty, "." or "..", and no "\" in it, which
// FatFs takes for a "/" (ff.c, IsSeparator). This is all a file that is
// read is asked: one the storage holds is not judged by its name.
constexpr bool path_is_inside(std::string_view path) {
    return path.find('\\') == std::string_view::npos
           && every_part(path, [](std::string_view part, bool) {
                  return !part.empty() && part != "." && part != "..";
              });
}

// Where a file from MIDI may go, and the files there (docs/storage_format.md,
// "Saving").
inline constexpr std::string_view users_presets    = "Presets/User/";
inline constexpr std::string_view preset_extension = ".toml";

// Whether a path may be written: a preset under the user's presets, its
// folders and its name each a name by the rule (storage_name.hpp).
constexpr bool path_is_a_users_preset(std::string_view path) {
    if (!path.starts_with(users_presets)) {
        return false;
    }
    path.remove_prefix(users_presets.size());
    return every_part(path, [](std::string_view part, bool last) {
        if (last) {
            if (!part.ends_with(preset_extension)) {
                return false;
            }
            part.remove_suffix(preset_extension.size());
        }
        return storage_name::fault(part) == nullptr;
    });
}

// ---- a message taken apart --------------------------------------------------

// The views are into the payload that was parsed.
struct Header {
    uint8_t destination;
    uint8_t source;
    Type type;
    uint32_t length; // nought: not known
    std::string_view name;
};

struct Request {
    uint8_t destination;
    uint8_t source;
    Type type;
    std::string_view name;
};

struct DataPacket {
    uint8_t destination;
    uint8_t number;
    std::span<const uint8_t> data; // as on the wire
    // Whether its length is the one its count gives and its checksum is
    // right. The number and the data of one that is not are not to be
    // trusted.
    bool sound;
};

struct Flag {
    uint8_t destination;
    Handshake handshake;
    uint8_t number;
};

// What a payload (the bytes between F0 and F7) is; nothing when it is no
// message of File Dump's.
using Message = std::variant<std::monostate, Header, Request, DataPacket, Flag>;

inline Message parse(std::span<const uint8_t> payload) {
    if (payload.size() < 3 || payload[0] != universal_non_real_time) {
        return {};
    }
    const uint8_t destination = payload[1];
    const uint8_t first       = payload[2];
    if (first >= static_cast<uint8_t>(Handshake::end_of_file)) {
        if (payload.size() != 4) {
            return {};
        }
        return Flag{destination, static_cast<Handshake>(first), payload[3]};
    }
    if (first != sub_id_file_dump || payload.size() < 4) {
        return {};
    }
    const auto text = [&](std::size_t from) {
        return std::string_view(reinterpret_cast<const char *>(payload.data())
                                        + from,
                                payload.size() - from);
    };
    const auto type = [&](std::size_t from) {
        Type four;
        std::copy_n(payload.begin() + from, four.size(), four.begin());
        return four;
    };
    switch (static_cast<Kind>(payload[3])) {
    case Kind::header: {
        // source, type, length
        if (payload.size() < 4 + 1 + 4 + 4) {
            return {};
        }
        uint32_t length = 0;
        for (int septet = 3; septet >= 0; --septet) {
            length = length << 7 | payload[9 + septet];
        }
        return Header{destination, payload[4], type(5), length, text(13)};
    }
    case Kind::request:
        // source, type
        if (payload.size() < 4 + 1 + 4) {
            return {};
        }
        return Request{destination, payload[4], type(5), text(9)};
    case Kind::data_packet: {
        // number, count, at least one byte of data, checksum
        if (payload.size() < 4 + 2 + 1 + 1) {
            return DataPacket{destination, 0, {}, false};
        }
        const auto data  = payload.subspan(6, payload.size() - 7);
        const bool sound = data.size() == payload[5] + 1u
                           && stored_size(data.size()).has_value()
                           && checksum(payload.first(payload.size() - 1))
                                      == payload.back();
        return DataPacket{destination, payload[4], data, sound};
    }
    }
    return {};
}

// ---- a message put together -------------------------------------------------

// A whole frame, F0 to F7.
class Frame {
public:
    std::span<const uint8_t> bytes() const {
        return std::span(bytes_).first(size_);
    }

    // The frame for a payload; nothing when the payload is too long.
    static std::optional<Frame> of(std::span<const uint8_t> payload) {
        if (payload.size() > payload_max) {
            return std::nullopt;
        }
        Frame frame;
        frame.bytes_[frame.size_++] = 0xF0;
        std::copy(payload.begin(), payload.end(),
                  frame.bytes_.begin() + frame.size_);
        frame.size_ += payload.size();
        frame.bytes_[frame.size_++] = 0xF7;
        return frame;
    }

private:
    std::array<uint8_t, 1 + payload_max + 1> bytes_;
    std::size_t size_ = 0;
};

inline Frame flag(uint8_t destination, Handshake handshake, uint8_t number) {
    const std::array<uint8_t, 4> payload = {
            universal_non_real_time, destination,
            static_cast<uint8_t>(handshake), number};
    return *Frame::of(payload);
}

// Nothing when the name does not fit a frame, or the file is too long for a
// length.
inline std::optional<Frame> header(uint8_t destination, uint8_t source,
                                   Type type, std::size_t length,
                                   std::string_view name) {
    if (length > length_max) {
        return std::nullopt;
    }
    std::string payload = {
            static_cast<char>(universal_non_real_time),
            static_cast<char>(destination), static_cast<char>(sub_id_file_dump),
            static_cast<char>(Kind::header), static_cast<char>(source)};
    payload.append(type.begin(), type.end());
    for (int septet = 0; septet < 4; ++septet) {
        payload += static_cast<char>((length >> (7 * septet)) & 0x7F);
    }
    payload += name;
    return Frame::of(std::span(
            reinterpret_cast<const uint8_t *>(payload.data()), payload.size()));
}

// Nothing when the name does not fit a frame.
inline std::optional<Frame> request(uint8_t destination, uint8_t source,
                                    Type type, std::string_view name) {
    std::string payload = {
            static_cast<char>(universal_non_real_time),
            static_cast<char>(destination), static_cast<char>(sub_id_file_dump),
            static_cast<char>(Kind::request), static_cast<char>(source)};
    payload.append(type.begin(), type.end());
    payload += name;
    return Frame::of(std::span(
            reinterpret_cast<const uint8_t *>(payload.data()), payload.size()));
}

// A packet of up to packet_stored_max of the file's bytes, and at least one.
inline Frame data_packet(uint8_t destination, uint8_t number,
                         std::span<const uint8_t> stored) {
    std::array<uint8_t, 6 + packet_encoded_max + 1> payload = {
            universal_non_real_time, destination, sub_id_file_dump,
            static_cast<uint8_t>(Kind::data_packet), number};
    const std::size_t encoded =
            encode(stored.first(std::min(stored.size(), packet_stored_max)),
                   std::span(payload).subspan(6, packet_encoded_max));
    payload[5]           = static_cast<uint8_t>(encoded - 1);
    payload[6 + encoded] = checksum(std::span(payload).first(6 + encoded));
    return *Frame::of(std::span(payload).first(6 + encoded + 1));
}

// ---- the end that takes a file ----------------------------------------------

// What the receiver answers a message with, and what has become of the file.
struct Answer {
    std::optional<Handshake> handshake; // none: no answer
    uint8_t number = 0;
    // The file is whole: every byte the header promised has come.
    bool whole = false;
    // The transfer is over, whole or not.
    bool over = false;
};

// The receiving end of one transfer, from its header on. `File` is a
// container of bytes that grows (a vector): the file gathers in it.
template <typename File>
class Receiver {
public:
    // A header's transfer, into a file of `capacity` bytes at the most.
    // False when the header promises more.
    bool begin(const Header &header, std::size_t capacity) {
        promised_ = header.length;
        capacity_ = capacity;
        expected_ = 0;
        errors_   = 0;
        file_.clear();
        return promised_ <= capacity_;
    }

    Answer packet(const DataPacket &packet) {
        if (!packet.sound) {
            // The packet's own number may be what is wrong with it.
            if (++errors_ == error_limit) {
                return {Handshake::cancel, expected_, false, true};
            }
            return {Handshake::nak, expected_};
        }
        errors_ = 0;
        // A packet that was missed cannot be asked for again.
        if (packet.number != expected_) {
            return {Handshake::cancel, expected_, false, true};
        }
        const std::size_t before = file_.size();
        const std::size_t more   = *stored_size(packet.data.size());
        const std::size_t limit  = promised_ ? promised_ : capacity_;
        if (before + more > limit) {
            return {Handshake::cancel, expected_, false, true};
        }
        file_.resize(before + more);
        decode(packet.data, std::span(file_).subspan(before));
        expected_ = (expected_ + 1) & packet_number_mask;
        return {Handshake::ack, packet.number,
                promised_ != 0 && file_.size() == promised_};
    }

    // The end of the file: whether the file is whole, which one of unknown
    // length is taken to be.
    bool end() const {
        return promised_ == 0 || file_.size() == promised_;
    }

    const File &file() const {
        return file_;
    }

private:
    File file_;
    std::size_t promised_ = 0; // nought: not known
    std::size_t capacity_ = 0;
    uint8_t expected_     = 0;
    int errors_           = 0;
};

// ---- the end that gives a file ----------------------------------------------

// The sending end of one transfer, after its header has gone. It says what
// to send next; the task sends it and waits.
class Sender {
public:
    enum class Next {
        packet,      // send packet()
        wait,        // nothing: the other end has asked for time
        end_of_file, // every packet is taken: send the end of file, and done
        cancel,      // give up, and say so
        stop,        // give up: the other end has
    };

    explicit Sender(std::span<const uint8_t> file) : file_(file) {}

    // The packet to send: the next one, or the same again after a NAK.
    Frame packet(uint8_t destination) const {
        return data_packet(destination, number_, file_.subspan(sent_));
    }

    // How long to wait for the other end's word on what was sent last, in
    // milliseconds. After a header it has 200 ms and after a packet 50 ms;
    // silence for that long is an end that does not answer at all, and the
    // file goes on at that pace. An end that has answered once is waited
    // for longer, and asked time is given without a limit of the
    // specification's: `patience_ms` is the task's.
    int wait_ms(int patience_ms) const {
        if (waiting_ || answered_) {
            return patience_ms;
        }
        return header_answered_ ? 50 : 200;
    }

    // The other end's word.
    Next on(const Flag &flag) {
        switch (flag.handshake) {
        case Handshake::wait:
            waiting_ = true;
            return Next::wait;
        case Handshake::cancel:
            return Next::stop;
        case Handshake::ack:
            return acknowledged(flag.number);
        case Handshake::nak:
            waiting_ = false;
            if (!header_answered_ || flag.number != number_) {
                return Next::cancel;
            }
            answered_ = true;
            return ++errors_ == error_limit ? Next::cancel : Next::packet;
        case Handshake::end_of_file:
            break;
        }
        return Next::cancel; // an illegal message
    }

    // No word in wait_ms(): an end that has never answered is one that does
    // not, and the next goes; one that has answered is gone.
    Next silence() {
        if (waiting_ || answered_) {
            return Next::cancel;
        }
        return advance();
    }

private:
    Next acknowledged(uint8_t number) {
        waiting_ = false;
        // The header's ACK has no number to speak of.
        if (header_answered_ && number != number_) {
            return Next::cancel;
        }
        answered_ = true;
        return advance();
    }

    // The header, or the packet that went last, is taken.
    Next advance() {
        errors_ = 0;
        if (!header_answered_) {
            header_answered_ = true;
        } else {
            sent_ += std::min(packet_stored_max, file_.size() - sent_);
            number_ = (number_ + 1) & packet_number_mask;
        }
        return sent_ < file_.size() ? Next::packet : Next::end_of_file;
    }

    std::span<const uint8_t> file_;
    std::size_t sent_     = 0; // the bytes the other end has taken
    uint8_t number_       = 0; // of the packet at sent_
    int errors_           = 0;
    bool header_answered_ = false; // the header's wait is over
    bool answered_        = false; // the other end has answered: a closed loop
    bool waiting_         = false; // the other end has asked for time
};

} // namespace file_dump
