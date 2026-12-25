// usb_device.cpp — the synth as a USB device (see usb_device.hpp)
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// TinyUSB under esp_tinyusb, full speed only (the S3's OTG controller runs
// at 12 Mbit/s). The configuration is a composite of two functions:
//
//   interface 0, 1   MIDI 1.0: audio control and MIDI streaming, a 64-byte
//                    bulk endpoint each way (usb_midi.cpp)
//   interface 2, 3   CDC-NCM, a network adapter: a notification endpoint
//                    and a 64-byte bulk endpoint each way (usb_network.cpp)
//
// NCM is the network class every current system carries a driver for:
// Linux, macOS and Windows 11 bind it with nothing installed.
//
// The controller has four IN endpoints beside the control endpoint
// (ep_in_count = 5 in TinyUSB's dwc2_esp32.h); these two functions use
// three of them.

#include "usb_device.hpp"

#include <array>
#include <string>

#include "class/audio/audio.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "tinyusb.h"
#include "tinyusb_net.h"
#include "tusb.h"

#include "usb_network.hpp"

namespace {

constexpr char tag[] = "usb_device";

// ── Descriptors ────────────────────────────────────────────────────
enum : uint8_t {
    interface_midi_control = 0,
    interface_midi_streaming,
    interface_network_control,
    interface_network_data,
    interface_count,
};

// An endpoint's address is its number, with the top bit set for IN.
constexpr uint8_t endpoint_midi_out             = 0x01;
constexpr uint8_t endpoint_midi_in              = 0x82;
constexpr uint8_t endpoint_network_notification = 0x83;
constexpr uint8_t endpoint_network_out          = 0x04;
constexpr uint8_t endpoint_network_in           = 0x84;

enum : uint8_t {
    string_language = 0,
    string_manufacturer,
    string_product,
    string_serial_number,
    string_network,
    // The network function names the computer's hardware address by a
    // string. esp_tinyusb's network driver writes that string at its own
    // index, which is this one while the build has none of TinyUSB's CDC,
    // mass storage or MTP classes (STRID_MAC in its usb_descriptors.c).
    string_host_hardware_address,
    string_count,
};

constexpr uint16_t configuration_length =
        TUD_CONFIG_DESC_LEN + TUD_MIDI_DESC_LEN + TUD_CDC_NCM_DESC_LEN;

const uint8_t configuration_descriptor[] = {
        TUD_CONFIG_DESCRIPTOR(1, interface_count, 0, configuration_length, 0x00,
                              100),
        TUD_MIDI_DESCRIPTOR(interface_midi_control, 0, endpoint_midi_out,
                            endpoint_midi_in, 64),
        TUD_CDC_NCM_DESCRIPTOR(
                interface_network_control, string_network,
                string_host_hardware_address, endpoint_network_notification, 64,
                endpoint_network_out, endpoint_network_in, 64, CFG_TUD_NET_MTU),
};

// The network function is tied to its two interfaces by an interface
// association descriptor, and a device that carries one says so in its
// class: miscellaneous, common, interface association.
const tusb_desc_device_t device_descriptor = {
        .bLength         = sizeof(tusb_desc_device_t),
        .bDescriptorType = TUSB_DESC_DEVICE,
        .bcdUSB          = 0x0200,
        .bDeviceClass    = TUSB_CLASS_MISC,
        .bDeviceSubClass = MISC_SUBCLASS_COMMON,
        .bDeviceProtocol = MISC_PROTOCOL_IAD,
        .bMaxPacketSize0 = CFG_TUD_ENDPOINT0_SIZE,
        .idVendor =
                0xCafe, // prototype: TinyUSB's example vendor, not a registration
        .idProduct          = 0x4015,
        .bcdDevice          = 0x0100,
        .iManufacturer      = string_manufacturer,
        .iProduct           = string_product,
        .iSerialNumber      = string_serial_number,
        .bNumConfigurations = 0x01,
};

// A hardware address as the network function's string names it: twelve
// hexadecimal digits.
std::string hexadecimal(std::span<const uint8_t> bytes) {
    constexpr char digits[] = "0123456789ABCDEF";
    std::string text;
    for (const uint8_t byte : bytes) {
        text += digits[byte >> 4];
        text += digits[byte & 0x0F];
    }
    return text;
}

// The serial number is left empty, and esp_tinyusb fills it with the chip's
// MAC, so the ports keep their identity across flashes.
std::string host_hardware_address_text;
std::array<const char *, string_count> strings = {
        "\x09\x04", "NOAIDI Research", "Model 1", nullptr, "Network", nullptr,
};

// The host's attach and detach, as the device sees them. esp_tinyusb's own
// tud_mount_cb turns these into the device's events.
void on_device_event(tinyusb_event_t *event, void *arg) {
    (void) arg;
    switch (event->id) {
    case TINYUSB_EVENT_ATTACHED:
        ESP_LOGI(tag, "host attached the bus");
        break;
    case TINYUSB_EVENT_DETACHED:
        ESP_LOGI(tag, "host detached the bus");
        break;
    default:
        break;
    }
}

// A frame from the computer, on TinyUSB's task.
esp_err_t on_frame(void *frame, uint16_t length, void *context) {
    (void) context;
    usb_network::receive({static_cast<const uint8_t *>(frame), length});
    return ESP_OK;
}

} // namespace

namespace usb_device {

void init() {
    const std::array<uint8_t, 6> host_hardware_address =
            usb_network::host_hardware_address();
    host_hardware_address_text            = hexadecimal(host_hardware_address);
    strings[string_host_hardware_address] = host_hardware_address_text.c_str();

    tinyusb_config_t config = {};
    config.port             = TINYUSB_PORT_FULL_SPEED_0;
    config.task.size        = 4096;
    config.task.priority    = 5;
    // Core 0, with the rest of the control side; core 1 is the effects'.
    config.task.xCoreID                 = 0;
    config.descriptor.device            = &device_descriptor;
    config.descriptor.string            = strings.data();
    config.descriptor.string_count      = string_count;
    config.descriptor.full_speed_config = configuration_descriptor;
    config.event_cb                     = on_device_event;

    esp_err_t err = tinyusb_driver_install(&config);
    if (err != ESP_OK) {
        ESP_LOGE(tag, "device stack not installed: %s", esp_err_to_name(err));
        return;
    }

    tinyusb_net_config_t network = {};
    std::ranges::copy(host_hardware_address, network.mac_addr);
    network.on_recv_callback = on_frame;
    err                      = tinyusb_net_init(&network);
    if (err != ESP_OK) {
        ESP_LOGE(tag, "network function not started: %s", esp_err_to_name(err));
        return;
    }
    ESP_LOGI(tag, "device stack up");
}

bool send_frame(std::span<const uint8_t> frame) {
    // TinyUSB copies the frame on its own task while this call waits, and
    // gives up after the time a host that has stopped reading is given.
    constexpr TickType_t timeout = pdMS_TO_TICKS(100);
    return tinyusb_net_send_sync(const_cast<uint8_t *>(frame.data()),
                                 static_cast<uint16_t>(frame.size()), nullptr,
                                 timeout)
           == ESP_OK;
}

} // namespace usb_device
