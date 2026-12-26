// cli_system.cpp — the serial console's system commands
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// info, mem, tasks, uptime, df, log and reboot: what ESP-IDF and FreeRTOS
// can report about the running firmware, and with it the gateware's own
// name, which the FPGA answers. tasks needs
// CONFIG_FREERTOS_USE_TRACE_FACILITY and CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS.
//
// mem tells the two kinds of RAM apart, because they run out apart: the
// chip's own, which tasks' stacks, FreeRTOS's objects, the Bluetooth
// controller and lwIP's connections can only come from, and the PSRAM.
// `mem start` is the ledger of what each step of the start took
// (ram_ledger.hpp).

#include "cli.h"

#include <array>
#include <cinttypes>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <new>
#include <string_view>

#include "esp_app_desc.h"
#include "esp_chip_info.h"
#include "esp_flash.h"
#include "esp_heap_caps.h"
#include "esp_idf_version.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_vfs_fat.h"
#include "freertos/FreeRTOS.h"
#include "freertos/freertos_debug.h"
#include "freertos/task.h"

#include "console.h"
#include "engine_link.h"
#include "ram_ledger.hpp"
#include "storage.h"

namespace {

const char *reset_reason(esp_reset_reason_t reason) {
    switch (reason) {
    case ESP_RST_POWERON:
        return "power-on";
    case ESP_RST_EXT:
        return "external pin";
    case ESP_RST_SW:
        return "software (esp_restart)";
    case ESP_RST_PANIC:
        return "panic";
    case ESP_RST_INT_WDT:
        return "interrupt watchdog";
    case ESP_RST_TASK_WDT:
        return "task watchdog";
    case ESP_RST_WDT:
        return "other watchdog";
    case ESP_RST_DEEPSLEEP:
        return "deep sleep";
    case ESP_RST_BROWNOUT:
        return "brownout";
    case ESP_RST_USB:
        return "USB";
    case ESP_RST_JTAG:
        return "JTAG";
    default:
        return "unknown";
    }
}

int cmd_info(int, char **) {
    const esp_app_desc_t *description = esp_app_get_description();
    esp_chip_info_t chip;
    esp_chip_info(&chip);
    std::uint32_t flash = 0;
    esp_flash_get_size(nullptr, &flash);
    std::array<std::uint8_t, 6> mac{};
    esp_read_mac(mac.data(), ESP_MAC_BT);
    std::printf("  firmware  %s, built %s %s, ESP-IDF %s\n", NOAIDI_BUILD,
                description->date, description->time, esp_get_idf_version());
    std::array<char, 64> gateware;
    std::printf("  gateware  %s\n",
                engine_link_gateware(gateware.data(), gateware.size())
                        ? gateware.data()
                        : "no answer");
    std::printf("  chip      %s rev v%d.%d, %d core%s, %" PRIu32 " MB flash\n",
                CONFIG_IDF_TARGET, chip.revision / 100, chip.revision % 100,
                chip.cores, chip.cores == 1 ? "" : "s", flash / (1024 * 1024));
    std::printf("  BLE MAC   %02x:%02x:%02x:%02x:%02x:%02x\n", mac[0], mac[1],
                mac[2], mac[3], mac[4], mac[5]);
    std::printf("  reset     %s\n", reset_reason(esp_reset_reason()));
    return 0;
}

// One kind of RAM on a line: what is free now, the least that has been
// free since boot, and the largest block that could still be had in one
// piece. No total: ESP-IDF counts the part of the chip's own RAM that it
// sets aside for drivers twice in it (CONFIG_SPIRAM_MALLOC_RESERVE_INTERNAL).
void print_ram(const char *name, std::uint32_t caps) {
    std::printf("  %-9s %u bytes free, lowest ever %u, largest block %u\n",
                name, static_cast<unsigned>(heap_caps_get_free_size(caps)),
                static_cast<unsigned>(heap_caps_get_minimum_free_size(caps)),
                static_cast<unsigned>(heap_caps_get_largest_free_block(caps)));
}

// What each step of the start took. The first line is where app_main()
// began, with the system's own tasks running: nothing is measured before
// it, so it has no "took".
int print_start() {
    std::printf("  %-22s %9s %8s %9s %8s\n", "after", "internal", "took",
                "PSRAM", "took");
    const ram_ledger::Entry *before = nullptr;
    for (const ram_ledger::Entry &entry : ram_ledger::entries()) {
        if (before == nullptr) {
            std::printf("  %-22s %9" PRIu32 " %8s %9" PRIu32 " %8s\n",
                        entry.step, entry.internal_free, "",
                        entry.external_free, "");
        } else {
            const ram_ledger::Taken took = ram_ledger::taken(*before, entry);
            std::printf("  %-22s %9" PRIu32 " %8" PRId32 " %9" PRIu32
                        " %8" PRId32 "\n",
                        entry.step, entry.internal_free, took.internal,
                        entry.external_free, took.external);
        }
        before = &entry;
    }
    if (ram_ledger::dropped() > 0) {
        std::printf("  and %u more steps than the ledger has room for\n",
                    static_cast<unsigned>(ram_ledger::dropped()));
    }
    std::printf(
            "  bytes free once each step of the start had ended, and what the step took\n");
    return 0;
}

int cmd_mem(int argc, char **argv) {
    if (argc == 2 && std::string_view(argv[1]) == "start") {
        return print_start();
    }
    if (argc != 1) {
        std::printf("usage: mem [start]\n");
        return 1;
    }
    const std::uint32_t whole = MALLOC_CAP_8BIT;
    std::printf(
            "  heap      %u free of %u bytes, lowest ever %u, largest block %u\n",
            static_cast<unsigned>(heap_caps_get_free_size(whole)),
            static_cast<unsigned>(heap_caps_get_total_size(whole)),
            static_cast<unsigned>(heap_caps_get_minimum_free_size(whole)),
            static_cast<unsigned>(heap_caps_get_largest_free_block(whole)));
    print_ram("internal", MALLOC_CAP_INTERNAL);
    print_ram("PSRAM", MALLOC_CAP_SPIRAM);
    return 0;
}

// A task's stack from its lowest address to its highest, in bytes. The
// scheduler must be suspended: the snapshot takes no lock of its own.
std::size_t stack_size(const TaskStatus_t &task) {
    TaskSnapshot_t snapshot;
    if (vTaskGetSnapshot(task.xHandle, &snapshot) != pdTRUE) {
        return 0;
    }
    return static_cast<std::size_t>(
            reinterpret_cast<const std::uint8_t *>(snapshot.pxEndOfStack)
            - reinterpret_cast<const std::uint8_t *>(task.pxStackBase));
}

int cmd_tasks(int, char **) {
    // Room for tasks created between the count and the list.
    UBaseType_t count = uxTaskGetNumberOfTasks() + 2;
    const std::unique_ptr<TaskStatus_t[]> tasks(new (std::nothrow)
                                                        TaskStatus_t[count]);
    const std::unique_ptr<std::size_t[]> sizes(new (std::nothrow)
                                                       std::size_t[count]);
    if (!tasks || !sizes) {
        std::printf("tasks: out of memory\n");
        return 1;
    }
    configRUN_TIME_COUNTER_TYPE total = 0;
    // The list and the stacks' sizes in one suspension, so that no task of
    // the list ends before its stack is read.
    vTaskSuspendAll();
    count = uxTaskGetSystemState(tasks.get(), count, &total);
    for (UBaseType_t i = 0; i < count; ++i) {
        sizes[i] = stack_size(tasks[i]);
    }
    xTaskResumeAll();

    static constexpr std::array<const char *, 6> states = {
            "run", "ready", "block", "susp", "del", "?"};
    std::printf("  %-16s %-5s %4s %6s %6s %5s\n", "task", "state", "prio",
                "stack", "of", "cpu");
    for (UBaseType_t i = 0; i < count; ++i) {
        const TaskStatus_t &task = tasks[i];
        const std::size_t state =
                task.eCurrentState < 5 ? task.eCurrentState : 5;
        // Tenths of a per cent, in whole numbers.
        const unsigned share =
                total ? static_cast<unsigned>(1000ULL * task.ulRunTimeCounter
                                              / total)
                      : 0;
        std::printf("  %-16s %-5s %4u %6u %6u %2u.%u%%\n", task.pcTaskName,
                    states[state],
                    static_cast<unsigned>(task.uxCurrentPriority),
                    static_cast<unsigned>(task.usStackHighWaterMark),
                    static_cast<unsigned>(sizes[i]), share / 10, share % 10);
    }
    std::printf(
            "  stack: the least free stack each task has had, of its size, in bytes; cpu: since boot\n");
    return 0;
}

int cmd_uptime(int, char **) {
    const std::int64_t seconds = esp_timer_get_time() / 1000000;
    std::printf("  up %lld d %02lld:%02lld:%02lld\n",
                static_cast<long long>(seconds / 86400),
                static_cast<long long>(seconds / 3600 % 24),
                static_cast<long long>(seconds / 60 % 60),
                static_cast<long long>(seconds % 60));
    return 0;
}

int cmd_df(int, char **) {
    std::uint64_t total      = 0;
    std::uint64_t free_bytes = 0;
    if (!storage_mounted()
        || esp_vfs_fat_info(STORAGE_ROOT, &total, &free_bytes) != ESP_OK) {
        std::printf("df: no storage\n");
        return 1;
    }
    std::printf("  %s   %llu of %llu bytes free (%llu%% used)\n", STORAGE_ROOT,
                static_cast<unsigned long long>(free_bytes),
                static_cast<unsigned long long>(total),
                static_cast<unsigned long long>(
                        total ? 100 * (total - free_bytes) / total : 0));
    return 0;
}

// The log levels by name, in ESP-IDF's own order: a name's place is its
// esp_log_level_t.
constexpr std::array<std::string_view, 6> log_levels = {
        "none", "error", "warn", "info", "debug", "verbose"};

int cmd_log(int argc, char **argv) {
    if (argc == 3) {
        for (std::size_t level = 0; level < log_levels.size(); ++level) {
            if (log_levels[level] == argv[2]) {
                esp_log_level_set(argv[1], static_cast<esp_log_level_t>(level));
                std::printf("  %s: %s\n", argv[1], argv[2]);
                return 0;
            }
        }
    }
    std::printf("usage: log <tag|*> <none|error|warn|info|debug|verbose>\n");
    return 1;
}

void complete_log(int argument, const char *prefix, void (*add)(const char *)) {
    if (argument != 2) {
        return;
    }
    for (const std::string_view level : log_levels) {
        if (level.starts_with(prefix)) {
            add(level.data()); // a literal: it ends in a NUL
        }
    }
}

int cmd_reboot(int, char **) {
    std::printf("rebooting\n");
    vTaskDelay(pdMS_TO_TICKS(100)); // let the line reach the terminal
    esp_restart();
    return 0;
}

constexpr console_cmd_t commands[] = {
        {"info", "", "firmware, gateware, chip, MAC and reset reason", cmd_info,
         nullptr},
        {"mem", "[start]",
         "RAM: free, lowest ever, largest block (the audio skips); start: what each step of the start took",
         cmd_mem, nullptr},
        {"tasks", "",
         "FreeRTOS tasks: state, priority, stack, CPU (the audio skips)",
         cmd_tasks, nullptr},
        {"uptime", "", "time since boot", cmd_uptime, nullptr},
        {"df", "", "storage space", cmd_df, nullptr},
        {"log", "<tag> <level>", "set a log level (* for all tags)", cmd_log,
         complete_log},
        {"reboot", "", "restart the ESP32", cmd_reboot, nullptr},
};

} // namespace

void cli_system_init(void) {
    for (const console_cmd_t &command : commands) {
        console_register(&command);
    }
}
