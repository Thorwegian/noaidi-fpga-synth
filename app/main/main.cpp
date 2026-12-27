// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2

#include <cinttypes>
#include <cstdio>

#include "sdkconfig.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_chip_info.h"
#include "esp_flash.h"
#include "esp_system.h"
#include "esp_app_desc.h"

#include "spi_link.h"
#include "midi_in.h"
#include "midi_log.h"
#include "midi_out.h"
#include "midi_clock.h"
#include "effects.h"
#include "event_bus.h"
#include "file_dump.hpp"
#include "library.hpp"
#include "voice_alloc.h"
#include "console.h"
#include "cli.h"
#include "nvs_flash.h"
#include "ble_midi.h"
#include "stress_test.h"
#include "storage.h"
#include "usb_midi.h"
#include "usb_audio.hpp"
#include "usb_device.hpp"
#include "usb_network.hpp"
#include "http_server.hpp"
#include "ram_ledger.hpp"
#include "case_light.h"
#include "tdm_link.h"

extern "C" void app_main(void) {
    // What each step below takes of the two kinds of RAM is kept, a mark a
    // step, for the console's `mem start` (ram_ledger.hpp). The first is
    // where the steps begin: the system's own tasks are running.
    ram_ledger::mark("the system");

    // The serial console next: from here on stdout and ESP_LOG print
    // through it (console.h).
    console_init();
    ram_ledger::mark("console");

    // Boot banner: WHICH build is running (NOAIDI_BUILD is the branch and
    // commit from app/CMakeLists.txt, date/time is the compile).
    // Exists because a hash-verified flash can leave the old app
    // running (a USB-JTAG hard-reset quirk): trust this line, not
    // esptool's exit code.
    const esp_app_desc_t *ad = esp_app_get_description();
    std::printf("=== noaidi fw %s (built %s %s) ===\n", NOAIDI_BUILD, ad->date,
                ad->time);

    /* Print chip information */
    esp_chip_info_t chip_info;
    uint32_t flash_size;
    esp_chip_info(&chip_info);
    std::printf("This is %s chip with %d CPU core(s), %s%s%s%s, ",
                CONFIG_IDF_TARGET, chip_info.cores,
                (chip_info.features & CHIP_FEATURE_WIFI_BGN) ? "WiFi/" : "",
                (chip_info.features & CHIP_FEATURE_BT) ? "BT" : "",
                (chip_info.features & CHIP_FEATURE_BLE) ? "BLE" : "",
                (chip_info.features & CHIP_FEATURE_IEEE802154)
                        ? ", 802.15.4 (Zigbee/Thread)"
                        : "");

    unsigned major_rev = chip_info.revision / 100;
    unsigned minor_rev = chip_info.revision % 100;
    std::printf("silicon revision v%d.%d, ", major_rev, minor_rev);
    if (esp_flash_get_size(nullptr, &flash_size) != ESP_OK) {
        std::printf("Get flash size failed");
        return;
    }

    std::printf("%" PRIu32 "MB %s flash\n", flash_size / (1024u * 1024u),
                (chip_info.features & CHIP_FEATURE_EMB_FLASH) ? "embedded"
                                                              : "external");

    std::printf("Minimum free heap size: %" PRIu32 " bytes\n",
                esp_get_minimum_free_heap_size());

    // Preset storage: mount before anything loads a preset.
    storage_init();
    ram_ledger::mark("storage");

    // Event bus first, then the consumers that subscribe to it; the outputs
    // (parameter feedback) before anything can ask them to send.
    event_bus_init();
    ram_ledger::mark("event bus");
    midi_out_init();
    ram_ledger::mark("MIDI out");
    file_dump::init();
    ram_ledger::mark("file dump");
    midi_log_init();
    ram_ledger::mark("MIDI log");
    midi_clock_init();
    ram_ledger::mark("MIDI clock");
    effects_init();
    ram_ledger::mark("effects");

    // The synth as a USB device on the socket marked USB (usb_device.hpp): a
    // MIDI port, a network adapter and a sound card. Its own channel, the
    // chip's USB-OTG controller, so it needs neither the FPGA nor the engine
    // and comes up before both: a host sees the device in the first second,
    // whatever state the gateware is in. The parser of the host's MIDI and
    // the network interface come first, since the host's first bytes go to
    // them; the sound card's streams carry nothing until the TDM bus runs.
    usb_midi_init();
    ram_ledger::mark("USB MIDI");
    usb_network::init();
    ram_ledger::mark("USB network");
    usb_audio::init();
    ram_ledger::mark("USB audio");
    usb_device::init();
    ram_ledger::mark("USB device");

    // The page a browser gets over that network (http_server.hpp).
    http_server::init();
    ram_ledger::mark("HTTP server");

    // The light in the case, as soon as there is a console to register its
    // command with: it needs neither the FPGA nor the engine, and a synth
    // that is switched on should light up before it has finished booting.
    case_light_init();
    ram_ledger::mark("case light");

    // The pins are the base board's (docs/pins.md in the KiCad repository).

    // din1, the first DIN input: UART1 RX on GPIO18.
    midi_din1_init(18);
    ram_ledger::mark("DIN 1");

    // din2, the second DIN input: UART2 RX on GPIO1.
    midi_din2_init(1);
    ram_ledger::mark("DIN 2");

    // SPI2 on its own IO_MUX pins. 20 MHz: half of the highest rate the
    // link answers at on the base board (docs/memory_map.md, "SPI speed
    // budget"). At 1 MHz a note-on's 32 dwords (~130 us each) would blow
    // the engine's 1 ms tick.
    spi_link_init(11, 13, 12, 10, 20000000); // MOSI, MISO, SCLK, CS

    // Switched on, this chip gets here before the FPGA has loaded its
    // gateware: everything from here on is written to the FPGA once, so it
    // waits until there is one.
    spi_link_await_gateware();

    // The link in nines, checked as tb_spi_bus.sv checks the slave, so that
    // firmware and RTL agree on the same evidence.
    spi_link_boot_check();
    ram_ledger::mark("SPI link");

    // ── The synth proper ────────────────────────────────────────────
    // voice_alloc makes the sound engine and starts the engine link with it,
    // which takes sole ownership of the SPI link from here on (it loads the
    // CSP's control program); then it turns MIDI into the engine's
    // parameters and notes.
    std::printf("=== voice concept: 32 voices x 8 partials, 16 parts ===\n");
    voice_alloc_init();
    library::init();
    ram_ledger::mark("sound engine");

    // The TDM bus to the FPGA: the audio side, this chip the slave of the
    // FPGA's bit clock and word select (tdm_link.cpp). The console's `tdm`
    // shows what arrives.
    tdm_link_init();
    ram_ledger::mark("audio link");

    midi_in_start(); // subscribers are registered: start publishing
    ram_ledger::mark("MIDI in");
    // NVS holds the BLE bonds. A full or version-mismatched partition is
    // erased and reinitialized: it only ever holds settings.
    esp_err_t nvs = nvs_flash_init();
    if (nvs == ESP_ERR_NVS_NO_FREE_PAGES
        || nvs == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        nvs = nvs_flash_init();
    }
    ESP_ERROR_CHECK(nvs);
    ram_ledger::mark("settings store");
    ble_midi_init(); // MIDI over BLE: advertise "Noaidi" (standard MIDI service)
    ram_ledger::mark("Bluetooth");
#if CONFIG_NOAIDI_STRESS_TEST
    stress_test_start(); // synthetic MIDI flood; off by default
#endif
    // NOTE: boot-capture tooling waits for the "play the keyboard"
    // marker - keep the prefix if this line ever changes.
    std::printf("play the keyboard\n");
    cli_init(); // console commands and status bar
    ram_ledger::mark("console commands");
}
