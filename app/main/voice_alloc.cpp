// voice_alloc.cpp — the synth model: MIDI events → the sound engine
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// The synth model keeps the sound engine (sound_engine.hpp) and plays it:
// it turns MIDI into changes of a part's preset (cc_map.hpp), which it sets
// on the engine's tree and commits, and into the engine's note events. A
// part is the engine's channel of the same number as the MIDI channel that
// plays it. Each channel's bank and program, the sustain pedal and the
// surfaces' feedback are here; the voices, the conversions to the CSP's
// words and the graph are the engine's.

#include "effects.h"
#include "effects_state.hpp"
#include "voice_alloc.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <numeric>
#include <optional>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#include "cc_map.hpp"
#include "engine_link.h"
#include "event_bus.h"
#include "external_heap.hpp"
#include "library.hpp"
#include "midi_out.h"
#include "midi_sysex.h"
#include "preset.h"
#include "sound_engine.hpp"
#include "storage.h"
#include "task_priority.h"

namespace {

constexpr const char *tag = "voice_alloc";

constexpr int queue_length = 64;
constexpr int task_stack   = 6144;

// The sound engine. The voice task alone sets its parameters, commits and
// sends its events: every other task hands its preset over through the
// task's queue (preset_request), so a commit never sends another task's
// half-set values.
std::optional<SoundEngine> s_engine;

// A part is the engine's channel of the MIDI channel's own number: its
// preset, its performance state (the bend, the wheel) and its knob positions.
constexpr int part_count = SoundEngine::channel_count;

SoundEngine::Channel &part(uint8_t channel) {
    return s_engine->channel[channel];
}

// Commit the engine's tree. A commit that loads a new program wires a graph
// and builds it on this task, in the PSRAM, while the program before it
// plays; the log has what it took: the time, the wiring, the build and the
// link's load together; each heap's free bytes, the change and the least
// there has been since boot; and the stack this task has never used.
void commit() {
    if (!s_engine->rewires()) {
        s_engine->commit();
        return;
    }
    const auto external_before =
            static_cast<int>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    const auto internal_before =
            static_cast<int>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    const int64_t started = esp_timer_get_time();
    bool loaded           = false;
    {
        const ExternalHeap external;
        loaded = s_engine->commit();
    }
    const auto external =
            static_cast<int>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    const auto internal =
            static_cast<int>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    ESP_LOGI(
            tag,
            "sound engine: a new program in %lld us; PSRAM free %d bytes (%+d), least %u; internal free %d bytes (%+d), least %u; stack %lu bytes never used",
            static_cast<long long>(esp_timer_get_time() - started), external,
            external - external_before,
            static_cast<unsigned>(
                    heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM)),
            internal, internal - internal_before,
            static_cast<unsigned>(
                    heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL)),
            static_cast<unsigned long>(uxTaskGetStackHighWaterMark(nullptr)));
    if (!loaded) {
        for (const csp::DspGraph::Issue &issue : s_engine->issues()) {
            ESP_LOGE(tag, "sound engine: %s", issue.message.c_str());
        }
    }
}

// The sustain pedal (CC 64) of each part: while it is down a note off is
// held back, counted by its note, and the engine's voice stays held, its
// envelopes where they are. A note has at most a voice's worth of them to
// release.
std::array<bool, part_count> s_sustain_pedal{};
std::array<std::array<uint8_t, 128>, part_count> s_held_back{};

// Live CC edits COALESCE: a CC sets its value on the engine's tree, and the
// commit, where the engine does the heavy work, runs at a bounded rate, so a
// controller sweep does not flood the engine link and starve the CPU (task
// watchdog).
bool s_edited;
int64_t s_last_flush;
constexpr int64_t flush_min_us =
        15000; // ≤66 Hz apply rate, whatever the CC rate

QueueHandle_t s_queue;
int s_sub_id = -1;

// ---- knobs ⇄ preset values -----------------------------------------------------------
//
// The CC laws, both ways, are cc_map's (cc_map.hpp). The knob positions that
// are not preset fields (the cutoff's coarse and fine, each LFO's depth
// knobs) live here beside the preset, and a loaded preset implies them.
std::array<cc_map::Knobs, part_count> s_knobs{};

// The program each channel holds: the bank and program its preset was
// loaded from by a Program Change. A preset that came another way (the
// startup preset, the console's `load`) is of no program.
struct Program {
    int bank;
    uint8_t program;
};
std::array<std::optional<Program>, part_count> s_program{};

// A channel's program to the surfaces, the standard way: Bank Select, most
// significant byte and least, then the Program Change.
void emit_program(uint8_t channel, midi_recipients_t recipients) {
    if (!s_program[channel]) {
        return;
    }
    const Program &held             = *s_program[channel];
    const auto control              = static_cast<uint8_t>(0xB0 | channel);
    const midi_message_t messages[] = {
            {.status = control,
             .len    = 2,
             .data   = {0, static_cast<uint8_t>(held.bank >> 7)}},
            {.status = control,
             .len    = 2,
             .data   = {32, static_cast<uint8_t>(held.bank & 0x7F)}},
            {.status = static_cast<uint8_t>(0xC0 | channel),
             .len    = 1,
             .data   = {held.program, 0}},
    };
    for (const midi_message_t &message : messages) {
        midi_out_send(&message, recipients);
    }
}
constexpr int program_messages = 3;

// Parameter feedback: the preset as the CCs a surface shows, to their
// recipients (midi_out.h).
struct SyncTarget {
    midi_recipients_t recipients;
    uint8_t channel;
};
void emit_cc(uint8_t cc, uint8_t value, void *user) {
    const auto &target           = *static_cast<SyncTarget *>(user);
    const midi_message_t message = {
            .status = static_cast<uint8_t>(0xB0 | target.channel),
            .len    = 2,
            .data   = {cc, value}};
    midi_out_send(&message, target.recipients);
}
// A part's preset and its channel's strip to the surfaces, their CCs on its
// own channel.
void sync_part(uint8_t channel, midi_recipients_t recipients) {
    SyncTarget target{recipients, channel};
    cc_map::dump(part(channel), s_knobs[channel], emit_cc, &target);
    cc_map::dump(part(channel).strip, emit_cc, &target);
}

// The whole state: every part's program and preset, then what belongs to
// no part, the effects' frames and the test tone's (midi_sysex.h). The
// program goes before the preset's CCs, so that the state played back into
// the synth loads the program and then makes the edits.
void sync_state(midi_recipients_t recipients) {
    for (uint8_t channel = 0; channel < part_count; ++channel) {
        emit_program(channel, recipients);
        sync_part(channel, recipients);
    }
    midi_sysex_send_effects(recipients);
    midi_sysex_send_test_tone(recipients);
}

// A state sync is queued in one go from above the sender's priority: the
// queue holds it whole.
static_assert(part_count
                                      * (program_messages
                                         + cc_map::dump_messages
                                         + cc_map::strip_messages)
                              + effects::sends * (1 + effects::param_count) + 1
                      <= MIDI_OUT_QUEUE_LENGTH,
              "a state sync does not fit the MIDI output queue");

// ---- notes --------------------------------------------------------------------------------------

// The velocity's 7 bits as the engine takes it: 1 at the hardest.
void note_on(uint8_t channel, uint8_t note, uint8_t velocity) {
    s_engine->note_on(channel, note, static_cast<float>(velocity) / 127.0f);
}

// With the part's pedal down the note off waits for it to come up. A mono
// part's pedal is the engine's (its note stack holds the key), so the note
// off goes through.
void note_off(uint8_t channel, uint8_t note) {
    if (!s_sustain_pedal[channel] || part(channel).part.mode != PLAY_POLY) {
        s_engine->note_off(channel, note);
    } else if (s_held_back[channel][note] < SoundEngine::voice_count) {
        ++s_held_back[channel][note];
    }
}

// Sustain (damper) pedal of a part, CC 64: values >= 64 are down. Pedal up
// sends every note off it held back.
void sustain_pedal_update(uint8_t channel, bool down) {
    s_sustain_pedal[channel] = down;
    s_engine->sustain_pedal(channel, down);
    if (down) {
        return;
    }
    for (size_t note = 0; note < s_held_back[channel].size(); ++note) {
        for (; s_held_back[channel][note] > 0; --s_held_back[channel][note]) {
            s_engine->note_off(channel, static_cast<int>(note));
        }
    }
}

// Pitch wheel: ± the preset's bend range (RPN 0; ±2 semitones in the init
// preset). The wheel's 14 bits are ±8192 around the centre. Committed at
// once: a bend is heard as it moves, and the CC edits that wait go with it.
void pitch_bend_update(uint8_t channel, uint16_t bend14) {
    const float semitones = static_cast<float>(static_cast<int>(bend14) - 8192)
                            / 8192.0f * part(channel).part.bend_range;
    if (semitones == part(channel).bend) {
        return;
    }
    part(channel).bend = semitones;
    commit();
    s_edited = false;
}

// ---- CCs --------------------------------------------------------------------------------------------

// The preset's CCs are cc_map's, the wheel's destination and amount among
// them; what is handled here is performance (the wheel's position, the
// pedal), the RPN mechanism and panic. The arp has no CC yet.

// RPN state: CC 101/100 select an RPN, CC 6 (data entry MSB) writes it. RPN
// 0/0 = pitch-bend range, the standard mechanism. 127/127 is RPN null; an
// NRPN select (99/98) also deselects.
struct Rpn {
    uint8_t msb = 127, lsb = 127;
};
std::array<Rpn, part_count> s_rpn{};

// True when the CC edited the preset: the surfaces are told (handle_midi).
bool handle_cc(uint8_t channel, uint8_t num, uint8_t val) {
    Rpn &rpn = s_rpn[channel];
    switch (num) {
    // ---- the wheel and the pedal ----
    case 1: {
        const float modulation = static_cast<float>(val) / 127.0f;
        if (modulation != part(channel).modulation) {
            part(channel).modulation = modulation;
            s_edited                 = true;
        }
        return false;
    }
    case 64:
        sustain_pedal_update(channel, val >= 64);
        return false;

    // ---- RPN 0: pitch-bend range ----
    case 101:
        rpn.msb = val;
        return false;
    case 100:
        rpn.lsb = val;
        return false;
    case 99:
    case 98:
        rpn.msb = rpn.lsb = 127; // NRPN deselects
        return false;
    case 6:
        if (rpn.msb == 0 && rpn.lsb == 0) {
            // takes effect on the next bend
            part(channel).part.bend_range =
                    static_cast<float>(std::clamp<uint8_t>(val, 1, 12));
        }
        return false;
    case 38:
        return false; // data entry LSB: cents, ignored

    // ---- panic (found via the BLE fuzzer's stuck notes: its final CC 123 was
    // a no-op, so note-offs dropped under flood backpressure left voices
    // ringing forever) ----
    case 123: // all notes off: the notes the pedal holds included
        s_sustain_pedal[channel] = false;
        s_held_back[channel].fill(0);
        s_engine->sustain_pedal(channel, false);
        s_engine->all_notes_off(channel);
        return false;
    case 120: // all sound off: immediate silence
        s_sustain_pedal[channel] = false;
        s_held_back[channel].fill(0);
        s_engine->sustain_pedal(channel, false);
        s_engine->all_sound_off(channel);
        return false;

    // ---- the channel's strip and the preset: cc_map's laws, onto the
    // part's tree ----
    default: {
        const play_mode_t old_mode = part(channel).part.mode;
        const bool edited =
                cc_map::apply(part(channel).strip, num, val)
                || cc_map::apply(part(channel), s_knobs[channel], num, val);
        if (edited && part(channel).part.mode != old_mode) {
            // A change of play mode ends the notes the old mode held, and
            // goes in at once, before the next note is played under it.
            s_held_back[channel].fill(0);
            commit();
            s_edited = false;
        } else {
            s_edited = s_edited || edited;
        }
        return edited;
    }
    }
}

uint8_t s_bank_msb[16],
        s_bank_lsb[16]; // each channel's bank (see program_change)
void program_change(uint8_t channel, uint8_t program, uint8_t source);

// source: where the message came from (midi_source_t). A CC that edited the
// preset goes out to every other surface; a note, and what ends every note
// of a channel, to the panels, whose channel strips show what is played,
// and to no other surface.
void handle_midi(const midi_message_t *m, uint8_t source) {
    const uint8_t type = m->status & 0xF0;
    const uint8_t ch   = m->status & 0x0F;

    switch (type) {
    case 0x90: // parser normalises vel 0 → note off
        note_on(ch, m->data[0], m->data[1]);
        midi_out_send(m, midi_out_panels_but(source));
        break;
    case 0x80:
        note_off(ch, m->data[0]);
        midi_out_send(m, midi_out_panels_but(source));
        break;
    case 0xB0:
        if (m->data[0] == 0) { // Bank Select MSB
            s_bank_msb[ch] = m->data[1];
        } else if (m->data[0] == 32) { // Bank Select LSB
            s_bank_lsb[ch] = m->data[1];
        } else if (handle_cc(ch, m->data[0], m->data[1])) {
            midi_out_send(m, midi_out_all_but(source));
        } else if (m->data[0] == 123 || m->data[0] == 120) {
            // All notes off and all sound off end the notes a panel shows.
            midi_out_send(m, midi_out_panels_but(source));
        }
        break;
    case 0xC0:
        program_change(ch, m->data[0], source);
        break;
    case 0xE0: // pitch wheel, 14-bit
        pitch_bend_update(ch, static_cast<uint16_t>(
                                      (static_cast<uint16_t>(m->data[1]) << 7)
                                      | m->data[0]));
        break;
    default:
        break;
    }
}

// Commit coalesced CC edits at a bounded rate. A CC burst sets values
// cheaply; here the engine's work runs at most every flush_min_us, so no
// controller sweep can flood the engine link or starve the CPU.
void flush_pending_edits(int64_t now) {
    if (!s_edited || now - s_last_flush < flush_min_us) {
        return;
    }
    commit();
    s_edited     = false;
    s_last_flush = now;
}

// Make p the part's preset: assigned and committed at once, so the new
// preset is in place before the next event. Held voices of the part follow it
// too: their pitch is theirs, but the sound around it is the part's.
void apply_preset(const preset_request_t &request, int64_t now) {
    const uint8_t channel      = request.channel;
    const play_mode_t old_mode = part(channel).part.mode;
    part(channel) = *reinterpret_cast<const preset_t *>(request.preset);
    if (part(channel).part.mode != old_mode) {
        s_held_back[channel].fill(0); // the engine ends the notes at commit
    }
    s_knobs[channel] = cc_map::knobs_of(
            part(channel)); // the preset's values stand; the knobs follow them
    commit();
    s_edited     = false;
    s_last_flush = now;
    // The surfaces follow the change. The program is news to every surface
    // but the one that changed it, which would load it again if it were
    // sent back; the preset's values are news to them all.
    s_program[channel].reset();
    if (request.program >= 0) {
        s_program[channel] = {request.bank,
                              static_cast<uint8_t>(request.program)};
        emit_program(channel, midi_out_all_but(request.source));
    }
    sync_part(channel, midi_out_all_but(MIDI_SOURCE_INTERNAL));
}

void handle_preset_request(const preset_request_t *r, int64_t now) {
    if (r->set) {
        apply_preset(*r, now);
    } else {
        *r->preset = part(r->channel);
    }
    xSemaphoreGive(r->done);
}

// ── Banks: Bank Select and Program Change (storage_format.md "Banks") ──
// Each channel's current bank (s_bank_msb/_lsb, declared above handle_midi):
// CC 0 sets its MSB and CC 32 its LSB, and the bank applies at the channel's
// next Program Change. The library reads the bank's entry and the preset on
// its own task and hands the preset back through voice_alloc_set_program.
void program_change(uint8_t channel, uint8_t program, uint8_t source) {
    library::program_change(s_bank_msb[channel] * 128 + s_bank_lsb[channel],
                            program, channel, source);
}

} // namespace

// The console's `sync`: the voice task sends the whole state to every
// surface, in order with the MIDI it is handling. On the bus like a
// surface's own request, which is answered to that surface alone.
void voice_alloc_sync(void) {
    evt_t evt{};
    evt.kind   = EVT_SYNC;
    evt.source = MIDI_SOURCE_INTERNAL;
    event_bus_publish(&evt);
}

namespace {

// program: the bank and program the preset is of, when a Program Change
// that came through `source` loaded it.
bool preset_request(bool set, uint8_t channel, preset_t *p,
                    std::optional<Program> program = std::nullopt,
                    uint8_t source                 = MIDI_SOURCE_INTERNAL) {
    if (s_queue == nullptr) {
        return false;
    }
    SemaphoreHandle_t done = xSemaphoreCreateBinary();
    if (done == nullptr) {
        return false;
    }
    evt_t evt{};
    evt.kind   = EVT_PRESET;
    evt.preset = {.set     = set,
                  .channel = channel,
                  .preset  = reinterpret_cast<struct preset_s *>(p),
                  .bank    = static_cast<int16_t>(program ? program->bank : 0),
                  .program =
                          static_cast<int16_t>(program ? program->program : -1),
                  .source = source,
                  .done   = done};
    // Once queued, the request holds pointers into this frame and to done, so
    // wait for it however long it takes.
    const bool ok = xQueueSend(s_queue, &evt, pdMS_TO_TICKS(500)) == pdTRUE;
    if (ok) {
        xSemaphoreTake(done, portMAX_DELAY);
    }
    vSemaphoreDelete(done);
    return ok;
}

// Poll period: it bounds how long a pending coalesced CC edit waits. 20 ms
// is well below noticeable and negligible load.
constexpr int poll_ms = 20;

void voice_alloc_task(void *) {
    evt_t evt;
    int64_t busy_since = esp_timer_get_time();
    while (true) {
        // Timed receive so a pending edit is committed during quiet passages,
        // not only when the next event happens to arrive.
        if (xQueueReceive(s_queue, &evt, pdMS_TO_TICKS(poll_ms)) == pdTRUE) {
            if (evt.kind == EVT_MIDI) {
                handle_midi(&evt.midi, evt.source);
            } else if (evt.kind == EVT_PRESET) {
                handle_preset_request(&evt.preset, esp_timer_get_time());
            } else if (evt.kind == EVT_SYNC) {
                // A surface's state request is answered to that surface:
                // the others did not ask. The console's `sync` is the
                // player's order to tell them all.
                sync_state(evt.source == MIDI_SOURCE_INTERNAL
                                   ? midi_out_all_but(MIDI_SOURCE_INTERNAL)
                                   : midi_out_only(evt.source));
            }
        } else {
            busy_since = esp_timer_get_time(); // queue empty → we blocked
        }
        const int64_t now = esp_timer_get_time();
        flush_pending_edits(now); // coalesced CC edits

        // Single-core backpressure. The firmware runs on one core
        // (CONFIG_FREERTOS_UNICORE); a sustained MIDI
        // flood keeps this queue non-empty, so the receive above never blocks
        // and IDLE (priority 0) is never scheduled → task watchdog. If we have
        // run this long without blocking, yield a tick so IDLE runs. Free in
        // normal use (the queue empties and we block above); under flood it
        // caps our CPU share and lets the event bus drop the excess, which is
        // the correct backpressure on one core.
        if (now - busy_since > 2000) { // 2 ms of unbroken work
            vTaskDelay(1);
            busy_since = esp_timer_get_time();
        }
    }
}

} // namespace

bool voice_alloc_set_preset(int channel, const preset_t *p) {
    if (channel < 0 || channel >= part_count) {
        return false;
    }
    preset_t copy = *p; // the caller's copy may go out of scope
    return preset_request(true, static_cast<uint8_t>(channel), &copy);
}

bool voice_alloc_set_program(int channel, const preset_t *p, int bank,
                             int program, uint8_t source) {
    if (channel < 0 || channel >= part_count) {
        return false;
    }
    preset_t copy = *p; // the caller's copy may go out of scope
    return preset_request(true, static_cast<uint8_t>(channel), &copy,
                          Program{bank, static_cast<uint8_t>(program)}, source);
}

bool voice_alloc_get_preset(int channel, preset_t *p) {
    if (channel < 0 || channel >= part_count) {
        return false;
    }
    return preset_request(false, static_cast<uint8_t>(channel), p);
}

// A snapshot of the engine's voices for the console. Best-effort
// across the voice task — no lock; a diagnostic read tolerates a rare torn
// field. A note off the pedal holds back will release the oldest held voice
// of its note, so those voices are the ones shown as sustained.
int voice_alloc_diag(voice_diag_t *out, int max) {
    if (!s_engine) {
        return 0;
    }
    const auto &voices = s_engine->voices();
    std::array<int, SoundEngine::voice_count> oldest_first;
    std::iota(oldest_first.begin(), oldest_first.end(), 0);
    std::sort(oldest_first.begin(), oldest_first.end(), [&](int a, int b) {
        return voices[static_cast<size_t>(a)].struck
               < voices[static_cast<size_t>(b)].struck;
    });
    std::array<std::array<uint8_t, 128>, part_count> held_back = s_held_back;
    std::array<bool, SoundEngine::voice_count> sustained{};
    for (const int v : oldest_first) {
        const SoundEngine::Voice &voice = voices[static_cast<size_t>(v)];
        if (voice.state == SoundEngine::Voice::State::held
            && held_back[voice.channel][voice.note] > 0) {
            --held_back[voice.channel][voice.note];
            sustained[static_cast<size_t>(v)] = true;
        }
    }
    const int n = std::min(max, SoundEngine::voice_count);
    for (int v = 0; v < n; ++v) {
        const SoundEngine::Voice &voice = voices[static_cast<size_t>(v)];
        out[v].state                    = static_cast<uint8_t>(voice.state);
        out[v].note                     = voice.note;
        out[v].vel = static_cast<uint8_t>(std::lround(voice.velocity * 127.0f));
        out[v].sustained = sustained[static_cast<size_t>(v)] ? 1 : 0;
        out[v].alloc_seq = voice.struck;
    }
    return n;
}

bool voice_alloc_sustain_pedal(void) {
    return std::ranges::any_of(s_sustain_pedal, [](bool down) {
        return down;
    });
}

void voice_alloc_init(void) {
    s_queue = xQueueCreate(queue_length, sizeof(evt_t));
    if (s_queue == nullptr) {
        ESP_LOGE(tag, "failed to create event queue");
        return;
    }

    s_engine.emplace(engine_link());

    // The active sound: system.toml's startup preset, if any, in place of
    // the init preset the channel holds. The link holds the CSP and tests
    // the chip; the first commit loads the startup preset's program, so the
    // CSP is let go with the whole sound in.
    storage_load_startup(&part(0));
    s_knobs[0] = cc_map::knobs_of(part(0));
    engine_link_init(*s_engine);
    commit();
    engine_link_start();

    s_sub_id = event_bus_subscribe(s_queue);
    if (s_sub_id < 0) {
        ESP_LOGE(tag, "no free subscriber slot");
        return;
    }
    if (xTaskCreatePinnedToCore(voice_alloc_task, "voice_alloc", task_stack,
                                nullptr, TASK_PRIORITY_VOICES, nullptr, 0)
        != pdPASS) {
        ESP_LOGE(tag, "failed to create task");
        return;
    }
    ESP_LOGI(tag, "%d voices x %d partials ready (sub id %d)",
             SoundEngine::voice_count, SoundEngine::partials_per_voice,
             s_sub_id);
}
