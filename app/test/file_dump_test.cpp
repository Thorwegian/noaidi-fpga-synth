// file_dump_test.cpp — MIDI's File Dump on the host
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// The data's seven bits against the specification's own examples, the
// messages built and taken apart again, a name and its path, and the two
// ends against each other over a wire that can spoil, lose and delay: a file
// comes through whole or the transfer ends, and never anything between.

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <random>
#include <string>
#include <vector>

#include "file_dump_core.hpp"

namespace {

using file_dump::Flag;
using file_dump::Frame;
using file_dump::Handshake;
using file_dump::Sender;
using Next     = Sender::Next;
using Bytes    = std::vector<uint8_t>;
using Receiver = file_dump::Receiver<Bytes>;

int g_failures = 0;

void check(bool ok, const std::string &what) {
    if (!ok) {
        std::printf("FAIL %s\n", what.c_str());
        ++g_failures;
    }
}

// A frame's payload: what the firmware's parser hands on, without F0 and F7.
Bytes payload_of(const Frame &frame) {
    const auto bytes = frame.bytes();
    return Bytes(bytes.begin() + 1, bytes.end() - 1);
}

template <typename Part>
std::optional<Part> parsed(const Bytes &payload) {
    const file_dump::Message message = file_dump::parse(payload);
    if (const Part *part = std::get_if<Part>(&message)) {
        return *part;
    }
    return std::nullopt;
}

Bytes noise(std::size_t size, uint32_t seed) {
    std::mt19937 random(seed);
    Bytes bytes(size);
    for (uint8_t &byte : bytes) {
        byte = static_cast<uint8_t>(random());
    }
    return bytes;
}

constexpr uint8_t synth    = 0x00;
constexpr uint8_t computer = 0x01;

void test_seven_bits() {
    // "64 stored bytes of the file are encoded in 74 transmitted bytes".
    check(file_dump::encoded_size(64) == 74, "64 bytes are 74 on the wire");
    check(file_dump::packet_stored_max == 112,
          "a packet's 128 bytes are 112 of the file's");
    check(!file_dump::stored_size(1) && !file_dump::stored_size(9),
          "a group of its top bits alone is no encoding");
    check(file_dump::stored_size(0) == 0u && file_dump::stored_size(8) == 7u
                  && file_dump::stored_size(4) == 3u,
          "the sizes back");

    // AAAAaaaa BBBBbbbb CCCCcccc goes as 0ABC0000 0AAAaaaa 0BBBbbbb 0CCCcccc.
    const Bytes three = {0x80, 0x01, 0xFF};
    Bytes wire(file_dump::encoded_size(three.size()));
    file_dump::encode(three, wire);
    check(wire == Bytes{0x50, 0x00, 0x01, 0x7F}, "the specification's three");
    // Seven: 0ABCDEFG and then the seven.
    const Bytes seven = {0xFF, 0x00, 0x80, 0x7F, 0x81, 0x01, 0xFE};
    wire.assign(file_dump::encoded_size(seven.size()), 0);
    file_dump::encode(seven, wire);
    check(wire == Bytes{0x55, 0x7F, 0x00, 0x00, 0x7F, 0x01, 0x01, 0x7E},
          "the specification's seven");

    for (std::size_t size = 0; size <= 300; ++size) {
        const Bytes file = noise(size, 1000 + size);
        Bytes encoded(file_dump::encoded_size(size));
        const std::size_t written = file_dump::encode(file, encoded);
        bool seven_bit            = written == encoded.size();
        for (const uint8_t byte : encoded) {
            seven_bit = seven_bit && byte < 0x80;
        }
        Bytes back(size);
        const auto read = file_dump::decode(encoded, back);
        if (!seven_bit || read != size || back != file) {
            check(false, std::to_string(size) + " bytes there and back again");
        }
    }
}

void test_messages() {
    const auto flag = parsed<Flag>(
            payload_of(file_dump::flag(computer, Handshake::nak, 0x45)));
    check(flag && flag->destination == computer
                  && flag->handshake == Handshake::nak && flag->number == 0x45,
          "a handshake there and back");
    check(file_dump::flag(computer, Handshake::ack, 3).bytes().size() == 6,
          "a handshake is six bytes");

    const std::string name  = file_dump::name_of("Presets/User/Pads/Is.toml");
    const auto header_frame = file_dump::header(
            computer, synth, file_dump::type_binary, 0x0ABCDEF, name);
    // A parsed message looks into its payload, which has to outlive it.
    const Bytes header_payload =
            header_frame ? payload_of(*header_frame) : Bytes{};
    const auto header = parsed<file_dump::Header>(header_payload);
    check(header && header->destination == computer && header->source == synth
                  && header->type == file_dump::type_binary
                  && header->length == 0x0ABCDEF && header->name == name,
          "a header there and back");
    check(header_frame && header_frame->bytes()[10] == 0x6F
                  && header_frame->bytes()[13] == 0x05,
          "a length's lowest septet goes first");
    check(!file_dump::header(computer, synth, file_dump::type_binary,
                             file_dump::length_max + 1, name),
          "a file too long for a length has no header");
    check(!file_dump::header(computer, synth, file_dump::type_binary, 1,
                             std::string(300, 'a')),
          "a name too long for a frame has no header");

    const auto request_frame =
            file_dump::request(synth, computer, file_dump::type_text, name);
    const Bytes request_payload =
            request_frame ? payload_of(*request_frame) : Bytes{};
    const auto request = parsed<file_dump::Request>(request_payload);
    check(request && request->destination == synth
                  && request->source == computer
                  && request->type == file_dump::type_text
                  && request->name == name,
          "a request there and back");

    const Bytes file = noise(200, 7);
    Bytes payload    = payload_of(file_dump::data_packet(computer, 9, file));
    check(payload.size() == 135,
          "a full packet is 135 bytes between F0 and F7");
    auto packet = parsed<file_dump::DataPacket>(payload);
    check(packet && packet->sound && packet->number == 9
                  && packet->data.size() == file_dump::packet_encoded_max,
          "a data packet there and back");
    payload[40] ^= 0x10;
    packet = parsed<file_dump::DataPacket>(payload);
    check(packet && !packet->sound, "a spoilt byte is a packet in error");
    payload[40] ^= 0x10;
    payload.erase(payload.begin() + 50);
    packet = parsed<file_dump::DataPacket>(payload);
    check(packet && !packet->sound, "a lost byte is a packet in error");
    check(parsed<file_dump::DataPacket>(Bytes{0x7E, 0x00, 0x07, 0x02})
                  .has_value(),
          "a packet cut short is a packet in error, and not nothing");

    const Bytes ours    = {0x7D, 0x4E, 0x4F, 0x10};
    const Bytes inquiry = {0x7E, 0x7F, 0x06, 0x01};
    check(std::holds_alternative<std::monostate>(file_dump::parse(ours))
                  && std::holds_alternative<std::monostate>(
                          file_dump::parse(inquiry))
                  && std::holds_alternative<std::monostate>(
                          file_dump::parse(Bytes{})),
          "another's message is nothing of File Dump's");
}

void test_names() {
    const std::string path = "Presets/User/Pads/Blå is 100%.toml";
    const std::string name = file_dump::name_of(path);
    check(name == "Presets/User/Pads/Bl%C3%A5 is 100%25.toml",
          "what is not printable ASCII, and the per cent sign, as %XX");
    check(file_dump::path_of(name) == path, "and back");
    check(file_dump::path_of("a%c3%a5") == "a\xC3\xA5",
          "small hex digits are digits");
    check(!file_dump::path_of("a%4") && !file_dump::path_of("a%")
                  && !file_dump::path_of("a%zz.toml")
                  && !file_dump::path_of("a\xC3\xA5")
                  && !file_dump::path_of(std::string("a\0b", 3)),
          "a name with a half escape or a byte outside ASCII is no path");

    for (const char *inside :
         {"banks.toml", "Web/panel.js", "Presets/User/Pads/Arctic Ice.toml",
          "Presets/Factory/Keys/Polysynth.toml", "a name the rule refuses?"}) {
        check(file_dump::path_is_inside(inside),
              std::string(inside) + " stays under the root");
    }
    for (const char *outside :
         {"", "/banks.toml", "Presets/", "Presets//x.toml", "../x.toml",
          "Presets/../../x.toml", "Presets/./x.toml", ".", ".."}) {
        check(!file_dump::path_is_inside(outside),
              std::string("\"") + outside + "\" does not");
    }

    const std::string longest(64, 'a');
    for (const std::string &written :
         {std::string("banks.toml"), std::string("Web/panel.js"),
          std::string("Presets/Factory/Keys/Polysynth.toml"),
          std::string("Presets/User/Arctic Ice.toml"),
          std::string("Presets/User/Pads/Bl\xC3\xA5 is.toml"),
          std::string("Presets/User/Pads/Deep/v1.2.toml"),
          std::string("presets/user/x.toml"), std::string("Presets/User/x.txt"),
          std::string("Presets/User/x"),
          "Presets/User/" + longest + "/" + longest + ".toml"}) {
        check(file_dump::path_may_be_written(written),
              written + " may be written");
    }
    for (const std::string &refused :
         {std::string(""),
          std::string("/banks.toml"),
          std::string("../banks.toml"),
          std::string("Presets/User/"),
          std::string("Presets/User/.toml"),
          std::string("Presets/User/../Factory/x.toml"),
          std::string("Presets/User/./x.toml"),
          std::string("Presets/User//x.toml"),
          std::string("Presets/User/Pads/"),
          std::string("Presets/User/what?.toml"),
          std::string("Presets/User/a:b.toml"),
          std::string("Presets/User/a\\b.toml"),
          std::string("Presets/User/ x.toml"),
          std::string("Presets/User/x .toml"),
          std::string("Presets/User/x..toml"),
          std::string("Presets/User/Pads /x.toml"),
          std::string("Presets/User/Pads./x.toml"),
          std::string("Presets/User/a\tb.toml"),
          std::string("Web/what?.js"),
          "Presets/User/" + longest + "a.toml",
          "Presets/User/" + longest + "a/x.toml"}) {
        check(!file_dump::path_may_be_written(refused),
              "\"" + refused + "\" may not be written");
    }
}

// What the wire does to the sender's packets, by their place in the order
// they are sent in.
struct Wire {
    std::vector<int> spoilt; // sent with a byte changed
    std::vector<int> lost;   // never arrive
    bool answers = true;     // the receiver's handshakes arrive
    static bool among(const std::vector<int> &which, int sent) {
        for (const int one : which) {
            if (one == sent) {
                return true;
            }
        }
        return false;
    }
};

struct Result {
    bool whole     = false; // the receiver has the file, whole
    bool cancelled = false; // either end gave up
    int packets    = 0;     // sent, the repeats too
    Bytes file;
};

// A file from a Sender to a Receiver. `promised` is the header's length:
// the file's, or nought for one that is not known.
Result transfer(const Bytes &file, const Wire &wire, bool promise = true,
                std::size_t capacity = 1 << 20) {
    Result result;
    const auto header_frame =
            file_dump::header(computer, synth, file_dump::type_binary,
                              promise ? file.size() : 0, "f");
    const Bytes header_payload = payload_of(*header_frame);
    const auto header          = parsed<file_dump::Header>(header_payload);
    Receiver receiver;
    if (!receiver.begin(*header, capacity)) {
        result.cancelled = true;
        return result;
    }
    Sender sender(file);
    Next next = wire.answers ? sender.on(Flag{synth, Handshake::ack, 0})
                             : sender.silence();
    for (int guard = 0; guard < 100000; ++guard) {
        if (next == Next::end_of_file) {
            result.whole = result.whole || receiver.end();
            break;
        }
        if (next != Next::packet) {
            result.cancelled = true;
            break;
        }
        Bytes payload   = payload_of(sender.packet(computer));
        const int count = result.packets++;
        if (Wire::among(wire.spoilt, count)) {
            payload[8] ^= 0x01;
        }
        if (Wire::among(wire.lost, count)) {
            next = sender.silence();
            continue;
        }
        const auto packet              = parsed<file_dump::DataPacket>(payload);
        const file_dump::Answer answer = receiver.packet(*packet);
        result.whole                   = result.whole || answer.whole;
        if (answer.over) {
            result.cancelled = true;
            break;
        }
        next = wire.answers ? sender.on(Flag{synth, *answer.handshake,
                                             answer.number})
                            : sender.silence();
    }
    result.file = receiver.file();
    return result;
}

void test_transfers() {
    // A clean wire, the sizes round a packet's and past the number's wrap.
    for (const std::size_t size : {0u, 1u, 6u, 7u, 111u, 112u, 113u, 224u,
                                   5000u, 112u * 128u, 112u * 130u + 5u}) {
        const Bytes file = noise(size, 42 + size);
        for (const bool answers : {true, false}) {
            for (const bool promise : {true, false}) {
                Wire wire;
                wire.answers           = answers;
                const Result result    = transfer(file, wire, promise);
                const std::string what = std::to_string(size) + " bytes, "
                                         + (answers ? "answered" : "unanswered")
                                         + ", length "
                                         + (promise ? "known" : "unknown");
                check(result.whole && !result.cancelled && result.file == file,
                      what + ": the file is whole");
                check(result.packets == static_cast<int>((size + 111) / 112),
                      what + ": in as many packets as it takes");
            }
        }
    }

    const Bytes file = noise(1000, 3);

    Wire once;
    once.spoilt         = {4};
    const Result mended = transfer(file, once);
    check(mended.whole && mended.file == file && mended.packets == 10,
          "a packet spoilt once is sent again, and the file is whole");

    Wire twice;
    twice.spoilt = {4, 5};
    check(transfer(file, twice).whole,
          "a packet spoilt twice is sent a third time");

    Wire thrice;
    thrice.spoilt      = {4, 5, 6};
    const Result given = transfer(file, thrice);
    check(given.cancelled && !given.whole,
          "the same packet spoilt three times ends the transfer");

    // An unanswered wire: a spoilt packet is never mended, and the one
    // after it has the number the receiver waits for no longer.
    Wire deaf;
    deaf.answers       = false;
    deaf.lost          = {2};
    const Result holed = transfer(file, deaf);
    check(holed.cancelled && !holed.whole,
          "a packet lost on an unanswered wire ends the transfer");

    // An end that has answered and then falls silent is gone.
    Wire lossy;
    lossy.lost = {3};
    check(transfer(file, lossy).cancelled,
          "silence from an end that has answered ends the transfer");

    check(transfer(file, Wire{}, true, 999).cancelled,
          "a file longer than the receiver's room is refused at its header");
    check(transfer(file, Wire{}, false, 999).cancelled,
          "and one of unknown length when it outgrows the room");

    // A header that promises less than comes.
    {
        const auto header_frame = file_dump::header(
                computer, synth, file_dump::type_binary, 100, "f");
        const Bytes header_payload = payload_of(*header_frame);
        Receiver receiver;
        receiver.begin(*parsed<file_dump::Header>(header_payload), 1 << 20);
        const Bytes payload =
                payload_of(file_dump::data_packet(computer, 0, file));
        const file_dump::Answer answer =
                receiver.packet(*parsed<file_dump::DataPacket>(payload));
        check(answer.over && answer.handshake == Handshake::cancel,
              "more than the header promised ends the transfer");
        check(!receiver.end(), "and an end of file before it all came is no "
                               "whole file");
    }

    // The sender's own rules.
    {
        Sender sender(file);
        check(sender.wait_ms(2000) == 200, "a header is given 200 ms");
        check(sender.silence() == Next::packet && sender.wait_ms(2000) == 50,
              "an unanswered header: the packets go, 50 ms apart");
        check(sender.on(Flag{synth, Handshake::wait, 0}) == Next::wait
                      && sender.wait_ms(2000) == 2000,
              "time asked for is given");
        check(sender.on(Flag{synth, Handshake::ack, 0}) == Next::packet
                      && sender.wait_ms(2000) == 2000,
              "an end that has answered is waited for");
        check(sender.on(Flag{synth, Handshake::ack, 0}) == Next::cancel,
              "an ACK for another packet than the one sent ends the transfer");
    }
    {
        Sender sender(file);
        sender.on(Flag{synth, Handshake::ack, 0});
        check(sender.on(Flag{synth, Handshake::nak, 5}) == Next::cancel,
              "a NAK for another packet than the one sent ends it too");
    }
    {
        Sender sender(file);
        check(sender.on(Flag{synth, Handshake::cancel, 0}) == Next::stop,
              "a cancel stops the sender without a word");
        Sender other(file);
        check(other.on(Flag{synth, Handshake::end_of_file, 0}) == Next::cancel,
              "an end of file is not the receiver's to send");
    }
}

} // namespace

int main() {
    test_seven_bits();
    test_messages();
    test_names();
    test_transfers();
    if (g_failures == 0) {
        std::printf("file dump: ALL PASS\n");
        return 0;
    }
    std::printf("file dump: FAIL (%d failures)\n", g_failures);
    return 1;
}
