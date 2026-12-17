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

#include "case_light.h"

#include <array>
#include <atomic>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <optional>

#include "driver/rmt_tx.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "console.h"

namespace {

constexpr char tag[] = "case_light";

constexpr int data_pin       = 21;
constexpr int sense_pin      = 2;
constexpr size_t pixel_count = 4;

// The divider between the power socket's rail and the sense pin.
constexpr int divider_top_ohms    = 10000;
constexpr int divider_bottom_ohms = 4700;

// The rail is in above this: over the 3.7 V the pixels need at the least
// (data sheet, section 9) and under what any 5 V supply delivers.
constexpr int rail_in_millivolts = 4000;

// How often the rail is read and, while it is in, the frame sent again: a
// pixel that lost its supply for a moment comes back dark, and is told its
// colour within this time.
constexpr TickType_t poll_ticks = pdMS_TO_TICKS(250);

// A pixel's four levels in the order the chain takes them, each most
// significant bit first (data sheet, section 13).
struct Pixel {
    uint8_t green;
    uint8_t red;
    uint8_t blue;
    uint8_t white;
};

// The white die is the warm white of the light, the three colours an
// accent: the light starts as a low warm white.
constexpr Pixel startup_colour = {.green = 0, .red = 0, .blue = 0, .white = 48};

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
constexpr size_t frame_symbols = pixel_count * sizeof(Pixel) * 8 + 1;

rmt_channel_handle_t channel = nullptr;
rmt_encoder_handle_t encoder = nullptr;

adc_oneshot_unit_handle_t adc = nullptr;
adc_channel_t adc_channel     = ADC_CHANNEL_0;
adc_cali_handle_t calibration = nullptr;

// The console's task sets the colour and reads the rail; the light's task
// shows the one and measures the other.
std::atomic<Pixel> colour{startup_colour};
std::atomic<int> rail_millivolts{0};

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

void show(Pixel pixel) {
    std::array<Pixel, pixel_count> frame;
    frame.fill(pixel);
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

void light_task(void *) {
    std::optional<bool> rail_was_in;
    for (;;) {
        const int millivolts = read_rail_millivolts().value_or(0);
        const bool rail_in   = millivolts >= rail_in_millivolts;
        rail_millivolts      = millivolts;
        if (rail_in != rail_was_in) {
            ESP_LOGI(tag, "the power socket is %s, at %d mV: the light is %s",
                     rail_in ? "in" : "out", millivolts,
                     rail_in ? "on" : "off");
            rail_was_in = rail_in;
        }
        if (rail_in) {
            show(colour);
        }
        vTaskDelay(poll_ticks);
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
    } else if (argc != 1) {
        std::printf("usage: light [<red> <green> <blue> <white>]\n");
        return 1;
    }
    const Pixel now      = colour;
    const int millivolts = rail_millivolts;
    std::printf("light: red %u green %u blue %u white %u; the power socket "
                "is %s, at %d mV\n",
                now.red, now.green, now.blue, now.white,
                millivolts >= rail_in_millivolts ? "in" : "out", millivolts);
    return 0;
}

const console_cmd_t light_command = {
        "light", "[<red> <green> <blue> <white>]",
        "the case light's colour, 0 to 255 each; alone, what it is", cmd_light,
        nullptr};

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

    console_register(&light_command);
    if (xTaskCreate(light_task, "case_light", 3072, nullptr, 1, nullptr)
        != pdPASS) {
        ESP_LOGE(tag, "failed to create task");
    }
}
