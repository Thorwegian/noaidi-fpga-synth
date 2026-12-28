// library.cpp — the banks of presets on their own task (see library.hpp)
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2

#include "library.hpp"

#include <memory>
#include <new>
#include <optional>
#include <string>
#include <vector>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "bank_edit.hpp"
#include "banks.hpp"
#include "library_core.hpp"
#include "midi_out.h"
#include "preset.h"
#include "preset_file.h"
#include "save_sound.hpp"
#include "storage.h"
#include "system_settings.hpp"
#include "task_priority.h"
#include "voice_alloc.h"

namespace library {

namespace {

constexpr const char *tag = "library";

constexpr int task_stack   = 6144; // a preset_t and the TOML parse live on it
constexpr int queue_length = 8;

struct Work {
    enum class Kind : uint8_t {
        program_change,
        banks,
        programs,
        edit,
        settings
    } kind;
    int bank;
    uint8_t program; // of an edit, its op
    uint8_t channel;
    uint8_t source;
    banks::Edit *edit; // of an edit: the task's, once it is queued
};

QueueHandle_t s_queue;
SemaphoreHandle_t s_editing; // one edit of the banks at a time
void (*s_preset_listener)(const char *path);

// False, with a line in the log, where the queue has no room.
bool post(const Work &work, const char *what) {
    if (s_queue == nullptr || xQueueSend(s_queue, &work, 0) != pdTRUE) {
        ESP_LOGW(tag, "%s dropped: the task is %d behind", what, queue_length);
        return false;
    }
    return true;
}

// banks.toml as it is now. Nothing, with a line in the log, if it does not
// read.
std::optional<banks::BankMap> read_banks() {
    banks::BankMap map;
    std::string error;
    if (!banks::read(STORAGE_ROOT "/banks.toml", map, error)) {
        ESP_LOGW(tag, "banks.toml: %s", error.c_str());
        return std::nullopt;
    }
    return map;
}

void load_program(const Work &work) {
    const std::optional<banks::BankMap> map = read_banks();
    if (!map) {
        return;
    }
    // A row that holds no preset is the init sound: of a bank, and of a
    // section, where no bank is.
    const std::optional<std::string> relative =
            banks::program_path(*map, work.bank, work.program);
    preset_t p;
    std::string error;
    if (!relative) {
        preset_init(&p);
    } else if (!preset_file::read(std::string(STORAGE_ROOT "/") + *relative, p,
                                  error)) {
        ESP_LOGW(tag, "bank %d program %d: %s", work.bank, work.program,
                 error.c_str());
        return;
    }
    if (!voice_alloc_set_program(work.channel, &p, work.bank, work.program,
                                 work.source)) {
        ESP_LOGW(tag,
                 "bank %d program %d: the voice task did not take the preset",
                 work.bank, work.program);
        return;
    }
    ESP_LOGI(tag, "channel %d, bank %d program %d: %s", work.channel + 1,
             work.bank, work.program,
             relative ? relative->c_str() : "an empty row, the init sound");
    if (s_preset_listener) {
        s_preset_listener(relative ? relative->c_str() : nullptr);
    }
}

void send(const Frame &frame, uint8_t source) {
    midi_out_send_sysex(frame.data(), frame.size(), midi_out_only(source));
}

void answer_banks(uint8_t source) {
    const banks::BankMap map = read_banks().value_or(banks::BankMap{});
    for (const auto &[number, bank] : map) {
        send(bank_frame(number, static_cast<int>(bank.programs.size()),
                        banks::title(number, bank)),
             source);
    }
    send(banks_end_frame(static_cast<int>(map.size())), source);
}

void answer_programs(int number, uint8_t source) {
    const banks::BankMap map = read_banks().value_or(banks::BankMap{});
    const auto found         = map.find(number);
    if (found == map.end()) {
        send(bank_frame(number, 0, ""), source);
        return;
    }
    const banks::Bank &bank = found->second;
    send(bank_frame(number, static_cast<int>(bank.programs.size()),
                    banks::title(number, bank)),
         source);
    // Every row up to the last that holds a preset, an empty one with no
    // name.
    const bool users = banks::section_of(number) == banks::users_section;
    std::vector<Program> programs(
            bank.programs.empty() ? 0 : bank.programs.rbegin()->first + 1,
            Program{{}, users});
    for (const auto &[row, preset] : bank.programs) {
        programs[static_cast<std::size_t>(row)].name = preset;
    }
    for (const Frame &frame : programs_frames(number, programs)) {
        send(frame, source);
    }
}

// What was changed in the storage by hand since the table was written: a
// preset file put in a bank's folder, a folder made, a file deleted.
void take_in_by_hand() {
    const banks::Outcome outcome = edit({.kind = banks::Edit::Kind::scan}, 0);
    ESP_LOGI(tag, "at start: %s", outcome.words.c_str());
}

void library_task(void *) {
    take_in_by_hand();
    Work work{};
    while (true) {
        if (xQueueReceive(s_queue, &work, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        // A storm of Program Changes: only the last one is the sound
        // wanted.
        Work next{};
        while (work.kind == Work::Kind::program_change
               && xQueuePeek(s_queue, &next, 0) == pdTRUE
               && next.kind == Work::Kind::program_change) {
            xQueueReceive(s_queue, &work, 0);
        }
        switch (work.kind) {
        case Work::Kind::program_change:
            load_program(work);
            break;
        case Work::Kind::banks:
            answer_banks(work.source);
            break;
        case Work::Kind::programs:
            answer_programs(work.bank, work.source);
            break;
        case Work::Kind::edit: {
            const std::unique_ptr<banks::Edit> asked(work.edit);
            send(outcome_frame(work.program, edit(*asked, work.channel)),
                 work.source);
            break;
        }
        case Work::Kind::settings:
            system_settings::store();
            break;
        }
    }
}

} // namespace

void init() {
    s_queue   = xQueueCreate(queue_length, sizeof(Work));
    s_editing = xSemaphoreCreateMutex();
    if (s_queue == nullptr || s_editing == nullptr
        || xTaskCreatePinnedToCore(library_task, "library", task_stack, nullptr,
                                   TASK_PRIORITY_LIBRARY, nullptr, 0)
                   != pdPASS) {
        ESP_LOGE(tag, "failed to create the task");
    }
}

void program_change(int bank, uint8_t program, uint8_t channel,
                    uint8_t source) {
    post({Work::Kind::program_change, bank, program, channel, source, nullptr},
         "a Program Change");
}

bool received(std::span<const uint8_t> payload, uint8_t source) {
    std::optional<Request> request = request_of(payload);
    if (!request) {
        return false;
    }
    if (request->kind == Request::Kind::edit) {
        // The edit has a name of any length: it goes to the task by itself,
        // and is the task's once the queue has it.
        std::unique_ptr<banks::Edit> asked(
                new (std::nothrow) banks::Edit(std::move(request->edit)));
        if (asked
            && post({Work::Kind::edit, 0, request->op, request->channel, source,
                     asked.get()},
                    "an edit")) {
            asked.release();
        }
        return true;
    }
    post({request->kind == Request::Kind::banks ? Work::Kind::banks
                                                : Work::Kind::programs,
          request->bank, 0, 0, source, nullptr},
         "a request");
    return true;
}

void store_settings() {
    post({Work::Kind::settings, 0, 0, 0, 0, nullptr}, "the settings' save");
}

banks::Outcome edit(const banks::Edit &edit, int channel) {
    const bool saving = edit.kind == banks::Edit::Kind::save;
    preset_t sound;
    if (saving && !voice_alloc_get_preset(channel, &sound)) {
        return {banks::Fault::storage, "the synth did not answer"};
    }
    xSemaphoreTake(s_editing, portMAX_DELAY);
    banks::Outcome outcome;
    {
        // An edit is one deed and one save sound, however many files it
        // writes.
        const save_sound::Hold writing;
        outcome = banks::apply(STORAGE_ROOT, edit, saving ? &sound : nullptr);
    }
    xSemaphoreGive(s_editing);
    if (!outcome) {
        return outcome;
    }
    // The channel is on the program it was saved as, and the surfaces are
    // told so the standard way.
    if (saving) {
        voice_alloc_set_program(channel, &sound, edit.at.bank, edit.at.program,
                                MIDI_SOURCE_INTERNAL);
    }
    const Frame changed = changed_frame();
    midi_out_send_sysex(changed.data(), changed.size(),
                        midi_out_all_but(MIDI_SOURCE_INTERNAL));
    return outcome;
}

void set_preset_listener(void (*listener)(const char *path)) {
    s_preset_listener = listener;
}

} // namespace library
