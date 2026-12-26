// websocket_midi_core.hpp — the WebSocket MIDI port's connections and what
// waits to leave for each
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// The port (websocket_midi.hpp) has a fixed number of connections. A MIDI
// message that leaves the synth is queued for the open connections it is
// for: a change of state for every one but the one it came through, a reply
// for the one that asked. What has gathered for a connection leaves as one
// frame: whole messages, end to end.
//
// Pure logic, with no socket and no task in it, so that the host can test
// it (app/test/websocket_midi_test.cpp). The caller keeps two tasks from
// using a port at once.
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace websocket_midi {

// The connections a message is for: every one but `connection`, or
// `connection` alone. With no connection named (the message came through
// another port, or is for another port's surface) that is all of them, or
// none.
struct Recipients {
    std::optional<std::size_t> connection;
    bool alone;

    static constexpr Recipients all_but(std::optional<std::size_t> connection) {
        return {connection, false};
    }

    static constexpr Recipients only(std::optional<std::size_t> connection) {
        return {connection, true};
    }

    constexpr bool include(std::size_t candidate) const {
        return alone ? connection == candidate : connection != candidate;
    }
};

// Connections: how many panels the port serves at once. FrameCapacity: the
// most bytes one frame carries. Allocator: where a frame's bytes live.
template <std::size_t Connections, std::size_t FrameCapacity,
          typename Allocator = std::allocator<uint8_t>>
class Port {
public:
    using Frame = std::vector<uint8_t, Allocator>;

    // A connection opens: its number, or nothing when all are taken.
    std::optional<std::size_t> open() {
        const auto free_place =
                std::ranges::find_if(waiting_, [](const auto &frame) {
                    return !frame.has_value();
                });
        if (free_place == waiting_.end()) {
            return std::nullopt;
        }
        free_place->emplace().reserve(FrameCapacity);
        return static_cast<std::size_t>(free_place - waiting_.begin());
    }

    // A connection closes. What waited for it is gone.
    void close(std::size_t connection) {
        waiting_[connection].reset();
    }

    bool is_open(std::size_t connection) const {
        return waiting_[connection].has_value();
    }

    // How a message fared: the connections that took it, and those whose
    // frame had no room for it.
    struct Queued {
        std::size_t taken = 0;
        std::size_t lost  = 0;
    };

    // One whole MIDI message for the open connections among its
    // recipients. A connection with no room for it loses the message whole,
    // never a part of it.
    Queued queue(std::span<const uint8_t> message, Recipients recipients) {
        Queued queued;
        for (std::size_t connection = 0; connection < Connections;
             ++connection) {
            std::optional<Frame> &frame = waiting_[connection];
            if (!frame || !recipients.include(connection)) {
                continue;
            }
            if (frame->size() + message.size() > FrameCapacity) {
                ++queued.lost;
                continue;
            }
            frame->insert(frame->end(), message.begin(), message.end());
            ++queued.taken;
        }
        return queued;
    }

    // What waits for a connection moves into `frame`, whose storage the
    // port takes in exchange: nothing is allocated on the way. `frame` is
    // empty afterwards when nothing waited, or the connection is closed.
    void take(std::size_t connection, Frame &frame) {
        frame.clear();
        if (waiting_[connection]) {
            frame.reserve(FrameCapacity);
            frame.swap(*waiting_[connection]);
        }
    }

private:
    // For each connection, the frame that gathers; none while it is closed.
    std::array<std::optional<Frame>, Connections> waiting_;
};

} // namespace websocket_midi
