// case_light.cpp — the light in the case (see case_light.h)
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// The pixels and the buffer in front of them run from the power socket's
// rail alone. While that rail is out the buffer is dead, and a high level on
// the data pin would feed it through its input: so a frame is sent only while
// the rail is in, and between frames the line rests low, which pushes
// nothing into anything.
//
// The rail is read as a voltage, not as a logic level: the divider puts
// 1.60 V on the pin at 5.0 V, between the two thresholds of a digital input.
//
// What the chain shows is a mode's to say (light_modes.hpp). This file hands
// the modes every MIDI message from the event bus and sends the frames the
// chosen one draws.

#include "case_light.h"

#include <array>
#include <atomic>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <optional>
#include <string_view>

#include "driver/rmt_tx.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#include "console.h"
#include "event_bus.h"
#include "light_modes.hpp"
#include "task_priority.h"

namespace {

constexpr char tag[] = "case_light";

using light::Frame;
using light::Pixel;

constexpr int data_pin  = 21;
constexpr int sense_pin = 2;

// The divider between the power socket's rail and the sense pin.
constexpr int divider_top_ohms    = 10000;
constexpr int divider_bottom_ohms = 4700;

// The rail is in above this: over the 3.7 V the pixels need at the least
// (data sheet, section 9) and under what any 5 V supply delivers.
constexpr int rail_in_millivolts = 4000;

// The light is drawn this often: a note shows within a frame of arriving,
// and a fade steps too finely to see.
constexpr int frames_per_second  = 50;
constexpr TickType_t frame_ticks = pdMS_TO_TICKS(1000 / frames_per_second);
constexpr float frame_seconds    = 1.0f / frames_per_second;

// The rail is read every so many frames, four times a second. A frame that
// is the same as the one before is sent again only then: a pixel that lost
// its supply for a moment comes back dark, and is told its colour within
// that time, while a light at rest keeps the data line quiet.
constexpr unsigned frames_per_rail_reading = frames_per_second / 4;

// MIDI messages that may wait between two frames before one is dropped.
constexpr UBaseType_t event_queue_length = 64;

// A tick of the transmitter is 0.025 us, fine enough to land on the data
// sheet's own figures. Section 10: a zero is high for 0.25 to 0.40 us, 0.32
// in practice, and low for at least 0.80 us; a one is high for 0.65 to
// 1.00 us, 0.75 in practice, and low for at least 0.20 us; a bit lasts at
// least 1.2 us; and the line low for more than 200 us latches what the chain
// was sent. The sheet's first page gives the rate as up to 800 kbit/s, which
// is 1.25 us a bit. Sent here: a zero 0.325 us high and 0.975 low, a one
// 0.75 us high and 0.55 low, so a bit lasts 1.3 us, 769 kbit/s.
constexpr uint32_t ticks_per_second = 40'000'000;

rmt_symbol_word_t symbol(bool level, uint16_t first_ticks,
                         uint16_t second_ticks) {
    rmt_symbol_word_t word = {};
    word.level0            = level;
    word.duration0         = first_ticks;
    word.level1            = false;
    word.duration1         = second_ticks;
    return word;
}

const rmt_symbol_word_t zero_bit = symbol(true, 13, 39);
const rmt_symbol_word_t one_bit  = symbol(true, 30, 22);
const rmt_symbol_word_t latch    = symbol(false, 6000, 6000);

// A frame on the wire: a symbol for every bit of every pixel, and the latch.
// The transmitter's memory holds all of it (its size must be even), so a
// frame leaves in one piece: one that is refilled halfway is only whole if
// an interrupt arrives in time.
constexpr size_t frame_symbols = sizeof(Frame) * 8 + 1;

rmt_channel_handle_t channel = nullptr;
rmt_encoder_handle_t encoder = nullptr;

adc_oneshot_unit_handle_t adc = nullptr;
adc_channel_t adc_channel     = ADC_CHANNEL_0;
adc_cali_handle_t calibration = nullptr;

// The console's task sets the colour and the mode and reads the rail; the
// light's task draws with the two and measures the third. The colour starts
// dark: any white under a note's colour takes from its saturation.
std::atomic<Pixel> colour{Pixel{}};
std::atomic<light::Mode *> mode{nullptr};
std::atomic<int> rail_millivolts{0};

QueueHandle_t events = nullptr;

// The frame's bytes as bits, eight symbols a byte, and the latch after the
// last byte.
size_t encode(const void *data, size_t data_size, size_t symbols_written,
              size_t symbols_free, rmt_symbol_word_t *symbols, bool *done,
              void *) {
    constexpr size_t bits_per_byte = 8;
    if (symbols_free < bits_per_byte) {
        return 0;
    }
    const auto *bytes     = static_cast<const uint8_t *>(data);
    const size_t position = symbols_written / bits_per_byte;
    if (position == data_size) {
        symbols[0] = latch;
        *done      = true;
        return 1;
    }
    for (size_t bit = 0; bit < bits_per_byte; ++bit) {
        const bool is_one = (bytes[position] >> (bits_per_byte - 1 - bit)) & 1;
        symbols[bit]      = is_one ? one_bit : zero_bit;
    }
    return bits_per_byte;
}

void send(const Frame &frame) {
    const rmt_transmit_config_t once = {};
    if (rmt_transmit(channel, encoder, frame.data(), sizeof frame, &once)
        == ESP_OK) {
        rmt_tx_wait_all_done(channel, pdMS_TO_TICKS(100));
    }
}

// The rail's voltage from the pin's, or nothing when the converter fails.
std::optional<int> read_rail_millivolts() {
    int raw            = 0;
    int pin_millivolts = 0;
    if (adc_oneshot_read(adc, adc_channel, &raw) != ESP_OK
        || adc_cali_raw_to_voltage(calibration, raw, &pin_millivolts)
                   != ESP_OK) {
        return std::nullopt;
    }
    return pin_millivolts * (divider_top_ohms + divider_bottom_ohms)
           / divider_bottom_ohms;
}

// Every mode hears every message, chosen or not, so that a mode switched to
// in the middle of a chord knows which keys are down.
void hear_events() {
    evt_t event;
    while (events != nullptr && xQueueReceive(events, &event, 0) == pdTRUE) {
        if (event.kind != EVT_MIDI) {
            continue;
        }
        const midi_message_t &message = event.midi;
        for (light::Mode *each : light::modes()) {
            each->hear(message.status, message.data[0],
                       message.len == 2 ? message.data[1] : 0);
        }
    }
}

void light_task(void *) {
    std::optional<bool> rail_was_in;
    bool rail_in = false;
    Frame sent{};
    light::Flash flash;
    TickType_t woken = xTaskGetTickCount();
    for (unsigned frame_number = 0;; ++frame_number) {
        const bool rail_reading = frame_number % frames_per_rail_reading == 0;
        if (rail_reading) {
            const int millivolts = read_rail_millivolts().value_or(0);
            rail_in              = millivolts >= rail_in_millivolts;
            rail_millivolts      = millivolts;
            if (rail_in != rail_was_in) {
                ESP_LOGI(tag,
                         "the power socket is %s, at %d mV: the light is %s",
                         rail_in ? "in" : "out", millivolts,
                         rail_in ? "on" : "off");
                rail_was_in = rail_in;
            }
        }
        hear_events();
        Frame frame = mode.load()->show(colour, frame_seconds);
        if (rail_in) {
            // The flash is for the eye, so it waits for the pixels' power:
            // it runs at the start, or once the power socket's rail is in.
            frame = flash.over(frame, frame_seconds);
            if (rail_reading || frame != sent) {
                send(frame);
                sent = frame;
            }
        }
        vTaskDelayUntil(&woken, frame_ticks);
    }
}

std::optional<uint8_t> level(const char *text) {
    unsigned value           = 0;
    const char *const end    = text + std::strlen(text);
    const auto [last, error] = std::from_chars(text, end, value);
    if (error != std::errc{} || last != end || value > UINT8_MAX) {
        return std::nullopt;
    }
    return static_cast<uint8_t>(value);
}

light::Mode *mode_named(std::string_view name) {
    for (light::Mode *each : light::modes()) {
        if (each->name() == name) {
            return each;
        }
    }
    return nullptr;
}

int cmd_light(int argc, char **argv) {
    if (argc == 5) {
        const std::optional<uint8_t> red   = level(argv[1]);
        const std::optional<uint8_t> green = level(argv[2]);
        const std::optional<uint8_t> blue  = level(argv[3]);
        const std::optional<uint8_t> white = level(argv[4]);
        if (!red || !green || !blue || !white) {
            std::printf("light: each level is 0 to 255\n");
            return 1;
        }
        colour = Pixel{
                .green = *green, .red = *red, .blue = *blue, .white = *white};
    } else if (argc == 2) {
        light::Mode *const named = mode_named(argv[1]);
        if (named == nullptr) {
            std::printf("light: no mode called %s; there are:", argv[1]);
            for (const light::Mode *each : light::modes()) {
                std::printf(" %s", each->name().data());
            }
            std::printf("\n");
            return 1;
        }
        mode = named;
    } else if (argc != 1) {
        std::printf("usage: light [<red> <green> <blue> <white> | <mode>]\n");
        return 1;
    }
    const Pixel now      = colour;
    const int millivolts = rail_millivolts;
    std::printf("light: %s; red %u green %u blue %u white %u; the power "
                "socket is %s, at %d mV\n",
                mode.load()->name().data(), now.red, now.green, now.blue,
                now.white, millivolts >= rail_in_millivolts ? "in" : "out",
                millivolts);
    return 0;
}

void complete_light(int argi, const char *prefix, void (*add)(const char *)) {
    if (argi != 1) {
        return;
    }
    for (const light::Mode *each : light::modes()) {
        if (each->name().starts_with(prefix)) {
            add(each->name().data());
        }
    }
}

const console_cmd_t light_command = {
        "light", "[<red> <green> <blue> <white> | <mode>]",
        "the case light: its colour, 0 to 255 each, or its mode; alone, what "
        "it is",
        cmd_light, complete_light};

} // namespace

void case_light_init(void) {
    adc_unit_t unit = ADC_UNIT_1;
    ESP_ERROR_CHECK(adc_oneshot_io_to_channel(sense_pin, &unit, &adc_channel));
    adc_oneshot_unit_init_cfg_t converter = {};
    converter.unit_id                     = unit;
    ESP_ERROR_CHECK(adc_oneshot_new_unit(&converter, &adc));
    // 12 dB of attenuation reads to about 3.1 V; the pin sits at 1.68 V with
    // 5.25 V on the rail, which the 6 dB range ends just above.
    adc_oneshot_chan_cfg_t sense = {};
    sense.atten                  = ADC_ATTEN_DB_12;
    sense.bitwidth               = ADC_BITWIDTH_DEFAULT;
    ESP_ERROR_CHECK(adc_oneshot_config_channel(adc, adc_channel, &sense));
    adc_cali_curve_fitting_config_t curve = {};
    curve.unit_id                         = unit;
    curve.chan                            = adc_channel;
    curve.atten                           = sense.atten;
    curve.bitwidth                        = sense.bitwidth;
    ESP_ERROR_CHECK(adc_cali_create_scheme_curve_fitting(&curve, &calibration));

    rmt_tx_channel_config_t transmitter = {};
    transmitter.gpio_num                = static_cast<gpio_num_t>(data_pin);
    transmitter.clk_src                 = RMT_CLK_SRC_DEFAULT;
    transmitter.resolution_hz           = ticks_per_second;
    transmitter.mem_block_symbols       = frame_symbols + frame_symbols % 2;
    transmitter.trans_queue_depth       = 1;
    ESP_ERROR_CHECK(rmt_new_tx_channel(&transmitter, &channel));
    rmt_simple_encoder_config_t bits = {};
    bits.callback                    = encode;
    ESP_ERROR_CHECK(rmt_new_simple_encoder(&bits, &encoder));
    ESP_ERROR_CHECK(rmt_enable(channel));

    mode   = light::modes().front();
    events = xQueueCreate(event_queue_length, sizeof(evt_t));
    if (events == nullptr || event_bus_subscribe(events) < 0) {
        ESP_LOGE(tag, "no MIDI for the light: the event bus has no room");
    }

    console_register(&light_command);
    if (xTaskCreatePinnedToCore(light_task, "case_light", 3072, nullptr,
                                TASK_PRIORITY_DISPLAY, nullptr, 0)
        != pdPASS) {
        ESP_LOGE(tag, "failed to create task");
    }
}
