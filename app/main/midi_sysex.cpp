// midi_sysex.cpp — the synth's own SysEx frames (see midi_sysex.h)
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2

#include "midi_sysex.h"

#include <cstdint>

#include "esp_log.h"

#include "effects.h"
#include "engine_link.h"
#include "event_bus.h"
#include "midi_out.h"

namespace {

constexpr const char *tag = "midi_sysex";

// F0 | 7D 4E 4F | op | payload… | F7: the signature, then the op.
constexpr uint8_t signature[]      = {0x7D, 0x4E, 0x4F};
constexpr uint8_t signature_length = sizeof signature;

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
    if (!ours(payload, length)) {
        return; // another device's frame, or a runt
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
        }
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
        }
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
        midi_sysex_send_test_tone(source);
        break;
    }
    default:
        ESP_LOGW(tag, "op 0x%02x is not implemented (%u payload bytes)", op,
                 static_cast<unsigned>(length - signature_length - 1));
        break;
    }
}

void midi_sysex_send_test_tone(uint8_t except) {
    const uint8_t frame[] = {
            0xF0,
            signature[0],
            signature[1],
            signature[2],
            MIDI_SYSEX_OP_TEST_TONE,
            static_cast<uint8_t>(engine_link_test_tone_is_on() ? 1 : 0),
            0xF7};
    midi_out_send_sysex(frame, sizeof frame, except);
}
