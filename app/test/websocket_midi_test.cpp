// websocket_midi_test.cpp — the WebSocket MIDI port's connections and frames
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
//   1. connections open in order, and a full port opens no more
//   2. a change reaches every open connection but the one it came
//      through, and a reply the one that asked alone
//   3. what gathers for a connection leaves as one frame, the messages
//      whole and in order, and the next frame starts empty
//   4. a frame with no room loses the message whole, and that connection
//      alone loses it
//   5. a closed connection gets nothing, and its number opens again empty
//------------------------------------------------------------------------
#include <array>
#include <cstdio>
#include <optional>
#include <vector>

#include "websocket_midi_core.hpp"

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

constexpr std::size_t connections    = 3;
constexpr std::size_t frame_capacity = 8;
using Port = websocket_midi::Port<connections, frame_capacity>;
using websocket_midi::Recipients;
using Bytes = std::vector<uint8_t>;

const Bytes cutoff        = {0xB0, 74, 100};
const Bytes resonance     = {0xB0, 71, 20};
const Bytes program       = {0xC0, 5};
const Bytes state_request = {0xF0, 0x7D, 0x4E, 0x4F, 0x10, 0xF7};

Bytes frame_of(Port &port, std::size_t connection) {
    Bytes frame = {0xFF}; // what the caller's frame held before must not stay
    port.take(connection, frame);
    return frame;
}

// The message went to this many connections and none lost it.
bool taken(Port::Queued queued, std::size_t by) {
    return queued.taken == by && queued.lost == 0;
}

Bytes joined(std::initializer_list<Bytes> messages) {
    Bytes all;
    for (const Bytes &message : messages) {
        all.insert(all.end(), message.begin(), message.end());
    }
    return all;
}

} // namespace

int main() {
    // 1. Opening.
    Port port;
    check(!port.is_open(0) && !port.is_open(1) && !port.is_open(2),
          "a new port has no open connection");
    check(port.open() == 0 && port.open() == 1 && port.open() == 2,
          "connections open in order");
    check(port.is_open(0) && port.is_open(1) && port.is_open(2),
          "and are then open");
    check(port.open() == std::nullopt, "a full port opens no more");

    // 2. Who a message reaches.
    check(taken(port.queue(cutoff, Recipients::all_but(1)), 2),
          "a message from connection 1 is taken by the two others");
    check(frame_of(port, 0) == cutoff && frame_of(port, 2) == cutoff,
          "it reaches the other connections");
    check(frame_of(port, 1).empty(), "and not the one it came through");
    check(taken(port.queue(cutoff, Recipients::all_but(std::nullopt)), 3)
                  && frame_of(port, 0) == cutoff && frame_of(port, 1) == cutoff
                  && frame_of(port, 2) == cutoff,
          "a message from elsewhere reaches every connection");
    check(taken(port.queue(cutoff, Recipients::only(1)), 1)
                  && frame_of(port, 1) == cutoff && frame_of(port, 0).empty()
                  && frame_of(port, 2).empty(),
          "a reply reaches the connection that asked, and no other");
    check(taken(port.queue(cutoff, Recipients::only(std::nullopt)), 0)
                  && frame_of(port, 0).empty() && frame_of(port, 1).empty()
                  && frame_of(port, 2).empty(),
          "a reply to another port's surface reaches none");

    // 3. Frames.
    port.queue(cutoff, Recipients::all_but(std::nullopt));
    port.queue(program, Recipients::all_but(std::nullopt));
    port.queue(resonance, Recipients::all_but(std::nullopt));
    check(frame_of(port, 0) == joined({cutoff, program, resonance}),
          "the messages leave as one frame, whole and in order");
    check(frame_of(port, 0).empty(), "the next frame starts empty");
    check(frame_of(port, 1) == joined({cutoff, program, resonance}),
          "taking one connection's frame leaves another's");

    // 4. No room.
    frame_of(port, 2);
    port.queue(cutoff, Recipients::all_but(0));
    port.queue(cutoff, Recipients::all_but(0));
    const Port::Queued crowded =
            port.queue(resonance, Recipients::all_but(std::nullopt));
    check(crowded.lost == 2 && crowded.taken == 1,
          "two connections have no room for a third message");
    check(frame_of(port, 1) == joined({cutoff, cutoff})
                  && frame_of(port, 2) == joined({cutoff, cutoff}),
          "they keep what they held, and no part of the message");
    check(frame_of(port, 0) == resonance, "the connection with room has it");
    check(taken(port.queue(program, Recipients::all_but(std::nullopt)), 3)
                  && taken(port.queue(state_request,
                                      Recipients::all_but(std::nullopt)),
                           3)
                  && frame_of(port, 0) == joined({program, state_request}),
          "a frame filled to the last byte is not a loss");

    // 5. Closing.
    frame_of(port, 1);
    frame_of(port, 2);
    port.queue(cutoff, Recipients::all_but(std::nullopt));
    port.close(1);
    check(!port.is_open(1) && port.is_open(0) && port.is_open(2),
          "a connection closes, the others stay");
    check(frame_of(port, 1).empty(), "what waited for it is gone");
    check(taken(port.queue(resonance, Recipients::all_but(std::nullopt)), 2)
                  && frame_of(port, 1).empty(),
          "a closed connection gets nothing, and that is not a loss");
    Port empty;
    check(taken(empty.queue(cutoff, Recipients::all_but(std::nullopt)), 0),
          "with no connection open nobody takes a message");
    check(frame_of(port, 0) == joined({cutoff, resonance}),
          "the open ones go on");
    check(port.open() == 1, "the freed number opens again");
    check(frame_of(port, 1).empty(), "empty");

    if (errors) {
        std::printf("\nwebsocket midi: %d FAILED\n", errors);
        return 1;
    }
    std::printf("\nwebsocket midi: ALL PASS\n");
    return 0;
}
