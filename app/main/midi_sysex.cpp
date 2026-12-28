// midi_sysex.cpp — the synth's own SysEx frames (see midi_sysex.h)
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2

#include "midi_sysex.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <span>

#include "esp_log.h"

#include "effects.h"
#include "effects_state.hpp"
#include "engine_link.h"
#include "event_bus.h"
#include "file_dump.hpp"
#include "library.hpp"
#include "limiter_meter_core.hpp"
#include "midi_out.h"
#include "usb_audio.hpp"

namespace {

constexpr const char *tag = "midi_sysex";

// F0 | 7D 4E 4F | op | payload… | F7: the signature, then the op.
constexpr uint8_t signature[]      = {0x7D, 0x4E, 0x4F};
constexpr uint8_t signature_length = sizeof signature;

// One of the synth's own frames to its recipients: F0, the signature, the
// op and its fields, F7.
template <std::size_t N>
void send_frame(const std::array<uint8_t, N> &body,
                midi_recipients_t recipients) {
    std::array<uint8_t, 1 + signature_length + N + 1> frame;
    auto at = frame.begin();
    *at++   = 0xF0;
    at      = std::copy(std::begin(signature), std::end(signature), at);
    at      = std::copy(body.begin(), body.end(), at);
    *at     = 0xF7;
    midi_out_send_sysex(frame.data(), static_cast<uint8_t>(frame.size()),
                        recipients);
}

// The surfaces that asked for the meters, and the limiter's gain as the
// meter's task last gave it: what a surface is told when it asks.
limiter_meter::Listeners meter_listeners;
std::atomic<uint32_t> limiter_gain{limiter_meter::unity};

void send_limiter(uint32_t gain, midi_recipients_t recipients) {
    const auto septets = limiter_meter::septets(gain);
    send_frame(std::to_array<uint8_t>({MIDI_SYSEX_OP_LIMITER, septets[0],
                                       septets[1], septets[2]}),
               recipients);
}

// A number of up to 14 bits as a frame carries it: two septets, the higher
// first.
constexpr std::array<uint8_t, 2> septets(uint32_t number) {
    return {static_cast<uint8_t>((number >> 7) & 0x7F),
            static_cast<uint8_t>(number & 0x7F)};
}

bool ours(const uint8_t *payload, uint8_t length) {
    if (length < signature_length + 1) {
        return false;
    }
    for (uint8_t i = 0; i < signature_length; ++i) {
        if (payload[i] != signature[i]) {
            return false;
        }
    }
    return true;
}

} // namespace

void midi_sysex_received(const uint8_t *payload, uint8_t length,
                         uint8_t source) {
    if (file_dump::received(std::span(payload, length), source)) {
        return; // Universal System Exclusive's File Dump: the task has it
    }
    if (!ours(payload, length)) {
        return; // another device's frame, or a runt
    }
    if (library::received(std::span(payload, length), source)) {
        return; // a question about the banks: the library's task has it
    }
    const uint8_t op = payload[signature_length];
    switch (op) {
    case MIDI_SYSEX_OP_STATE_REQUEST: {
        evt_t evt{};
        evt.kind   = EVT_SYNC;
        evt.source = source;
        event_bus_publish(&evt);
        break;
    }
    case MIDI_SYSEX_OP_EFFECT_SELECT: {
        // send (1, 2), effect number
        if (length < signature_length + 3) {
            ESP_LOGW(tag, "effect select: too short (%u bytes)",
                     static_cast<unsigned>(length));
            break;
        }
        const int send   = payload[signature_length + 1];
        const int effect = payload[signature_length + 2];
        if (!effects_select(send - 1, effect)) {
            ESP_LOGW(tag, "effect select: send %d, effect %d: out of range",
                     send, effect);
            break;
        }
        // A selection loads the effect's defaults and can take the Reverb
        // from the other send: every surface is told the scene, the one that
        // asked too.
        midi_sysex_send_effects(midi_out_all_but(MIDI_SOURCE_INTERNAL));
        break;
    }
    case MIDI_SYSEX_OP_EFFECT_PARAM: {
        // send (1, 2), parameter, value
        if (length < signature_length + 4) {
            ESP_LOGW(tag, "effect param: too short (%u bytes)",
                     static_cast<unsigned>(length));
            break;
        }
        const int send  = payload[signature_length + 1];
        const int param = payload[signature_length + 2];
        const int value = payload[signature_length + 3];
        if (!effects_set_param(send - 1, param, value)) {
            ESP_LOGW(tag, "effect param: send %d, param %d, value %d: refused",
                     send, param, value);
            break;
        }
        // The other surfaces show what this one set.
        send_frame(std::to_array<uint8_t>({MIDI_SYSEX_OP_EFFECT_PARAM,
                                           static_cast<uint8_t>(send),
                                           static_cast<uint8_t>(param),
                                           static_cast<uint8_t>(value)}),
                   midi_out_all_but(source));
        break;
    }
    case MIDI_SYSEX_OP_TEST_TONE: {
        // on (1) or off (0)
        if (length < signature_length + 2) {
            ESP_LOGW(tag, "test tone: too short (%u bytes)",
                     static_cast<unsigned>(length));
            break;
        }
        engine_link_test_tone(payload[signature_length + 1] != 0);
        // The other surfaces show what this one set.
        midi_sysex_send_test_tone(midi_out_all_but(source));
        break;
    }
    case MIDI_SYSEX_OP_PLAYBACK_BUFFER: {
        // frames, two septets
        if (length < signature_length + 3) {
            ESP_LOGW(tag, "playback buffer: too short (%u bytes)",
                     static_cast<unsigned>(length));
            break;
        }
        const uint32_t frames =
                static_cast<uint32_t>(payload[signature_length + 1]) << 7
                | payload[signature_length + 2];
        if (!usb_audio::set_buffer(frames)) {
            ESP_LOGW(tag, "playback buffer: %u frames is not one of the sizes",
                     static_cast<unsigned>(frames));
            // The surface that asked shows what holds instead.
            midi_sysex_send_playback_buffer(midi_out_only(source));
            break;
        }
        // Every surface shows what this one set, and the one that set it
        // the output latency its size gives; the next power-on starts with
        // it.
        midi_sysex_send_playback_buffer(midi_out_all_but(MIDI_SOURCE_INTERNAL));
        library::store_settings();
        break;
    }
    case MIDI_SYSEX_OP_METERS: {
        // on (1) or off (0)
        if (length < signature_length + 2) {
            ESP_LOGW(tag, "meters: too short (%u bytes)",
                     static_cast<unsigned>(length));
            break;
        }
        const bool listening = payload[signature_length + 1] != 0;
        meter_listeners.set(source, listening);
        // A surface that asks is told where the meter stands: the next
        // frame comes when it moves.
        if (listening) {
            send_limiter(limiter_gain.load(std::memory_order_relaxed),
                         midi_out_only(source));
        }
        break;
    }
    default:
        ESP_LOGW(tag, "op 0x%02x is not implemented (%u payload bytes)", op,
                 static_cast<unsigned>(length - signature_length - 1));
        break;
    }
}

void midi_sysex_send_effects(midi_recipients_t recipients) {
    for (int send = 0; send < effects::sends; ++send) {
        send_frame(std::to_array<uint8_t>(
                           {MIDI_SYSEX_OP_EFFECT_SELECT,
                            static_cast<uint8_t>(send + 1),
                            static_cast<uint8_t>(effects_get_effect(send))}),
                   recipients);
        for (int param = 0; param < effects::param_count; ++param) {
            send_frame(std::to_array<uint8_t>(
                               {MIDI_SYSEX_OP_EFFECT_PARAM,
                                static_cast<uint8_t>(send + 1),
                                static_cast<uint8_t>(param),
                                static_cast<uint8_t>(
                                        effects_get_param(send, param))}),
                       recipients);
        }
    }
}

void midi_sysex_send_test_tone(midi_recipients_t recipients) {
    send_frame(std::to_array<uint8_t>(
                       {MIDI_SYSEX_OP_TEST_TONE,
                        static_cast<uint8_t>(
                                engine_link_test_tone_is_on() ? 1 : 0)}),
               recipients);
}

void midi_sysex_send_playback_buffer(midi_recipients_t recipients) {
    const usb_audio::Buffer buffer = usb_audio::buffer();
    const auto frames              = septets(buffer.frames);
    const auto lowest              = septets(buffer.lowest);
    const auto highest             = septets(buffer.highest);
    const auto latency             = septets(buffer.output_latency_us);
    send_frame(std::to_array<uint8_t>({MIDI_SYSEX_OP_PLAYBACK_BUFFER, frames[0],
                                       frames[1], lowest[0], lowest[1],
                                       highest[0], highest[1],
                                       static_cast<uint8_t>(buffer.step),
                                       latency[0], latency[1]}),
               recipients);
}

void midi_sysex_limiter(uint32_t gain) {
    limiter_gain.store(gain, std::memory_order_relaxed);
    meter_listeners.each([gain](uint8_t source) {
        send_limiter(gain, midi_out_only(source));
    });
}

void midi_sysex_forget(uint8_t source) {
    meter_listeners.set(source, false);
}
