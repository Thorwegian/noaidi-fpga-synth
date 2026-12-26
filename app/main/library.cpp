// library.cpp — the banks of presets on their own task (see library.hpp)
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2

#include "library.hpp"

#include <optional>
#include <string>
#include <vector>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#include "banks.hpp"
#include "library_core.hpp"
#include "midi_out.h"
#include "preset.h"
#include "preset_file.h"
#include "storage.h"
#include "task_priority.h"
#include "voice_alloc.h"

namespace library {

namespace {

constexpr const char *tag = "library";

constexpr int task_stack   = 6144; // a preset_t and the TOML parse live on it
constexpr int queue_length = 8;

struct Work {
    enum class Kind : uint8_t { program_change, banks, programs } kind;
    int bank;
    uint8_t program;
    uint8_t channel;
    uint8_t source;
};

QueueHandle_t s_queue;
void (*s_preset_listener)(const char *path);

void post(const Work &work, const char *what) {
    if (s_queue == nullptr || xQueueSend(s_queue, &work, 0) != pdTRUE) {
        ESP_LOGW(tag, "%s dropped: the task is %d behind", what, queue_length);
    }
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
    const std::optional<std::string> relative =
            map ? banks::program_path(*map, work.bank, work.program)
                : std::nullopt;
    if (!relative) {
        ESP_LOGW(tag, "bank %d program %d: no such program", work.bank,
                 work.program);
        return;
    }
    preset_t p;
    std::string error;
    if (!preset_file::read(std::string(STORAGE_ROOT "/") + *relative, p,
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
             work.bank, work.program, relative->c_str());
    if (s_preset_listener) {
        s_preset_listener(relative->c_str());
    }
}

void send(const Frame &frame, uint8_t source) {
    midi_out_send_sysex(frame.data(), frame.size(), midi_out_only(source));
}

void answer_banks(uint8_t source) {
    const banks::BankMap map = read_banks().value_or(banks::BankMap{});
    for (const auto &[number, bank] : map) {
        send(bank_frame(number, static_cast<int>(bank.programs.size()),
                        bank.name),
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
    send(bank_frame(number, static_cast<int>(bank.programs.size()), bank.name),
         source);
    std::vector<Program> programs;
    programs.reserve(bank.programs.size());
    for (const std::string &path : bank.programs) {
        programs.push_back(program_of(path));
    }
    for (const Frame &frame : programs_frames(number, programs)) {
        send(frame, source);
    }
}

void library_task(void *) {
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
        }
    }
}

} // namespace

void init() {
    s_queue = xQueueCreate(queue_length, sizeof(Work));
    if (s_queue == nullptr
        || xTaskCreatePinnedToCore(library_task, "library", task_stack, nullptr,
                                   TASK_PRIORITY_LIBRARY, nullptr, 0)
                   != pdPASS) {
        ESP_LOGE(tag, "failed to create the task");
    }
}

void program_change(int bank, uint8_t program, uint8_t channel,
                    uint8_t source) {
    post({Work::Kind::program_change, bank, program, channel, source},
         "a Program Change");
}

bool received(std::span<const uint8_t> payload, uint8_t source) {
    const std::optional<Request> request = request_of(payload);
    if (!request) {
        return false;
    }
    post({request->kind == Request::Kind::banks ? Work::Kind::banks
                                                : Work::Kind::programs,
          request->bank, 0, 0, source},
         "a request");
    return true;
}

void set_preset_listener(void (*listener)(const char *path)) {
    s_preset_listener = listener;
}

} // namespace library
