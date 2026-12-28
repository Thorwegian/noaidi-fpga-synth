// usb_device.cpp — the synth as a USB device (see usb_device.hpp)
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// TinyUSB under esp_tinyusb, full speed only (the S3's OTG controller runs
// at 12 Mbit/s). The configuration is a composite of three functions:
//
//   interface 0, 1     MIDI 1.0: audio control and MIDI streaming, a
//                      64-byte bulk endpoint each way (usb_midi.cpp)
//   interface 2, 3     CDC-NCM, a network adapter: a notification endpoint
//                      and a 64-byte bulk endpoint each way
//                      (usb_network.cpp)
//   interface 4, 5, 6  Audio 2.0, a stereo sound card: audio control, the
//                      playback stream and the capture stream, an
//                      isochronous endpoint each (usb_audio.cpp)
//
// NCM is the network class every current system carries a driver for:
// Linux, macOS and Windows 11 bind it with nothing installed.
//
// The audio function is TinyUSB's own full-speed headset
// (examples/device/uac2_headset, its Audio 2.0 descriptor) without the
// volume unit and with two channels each way: the playback endpoint is
// adaptive and the capture endpoint asynchronous, so neither needs a
// feedback endpoint. The computer sends playback at its own clock's rate
// and the synth sends capture at its own.
//
// The controller sets two limits, and the three functions sit at both:
//
// - Five transmit FIFOs, so four IN endpoints beside the control endpoint
//   (ep_in_count = 5 in TinyUSB's dwc2_esp32.h). MIDI, the network's two
//   and the capture stream are the four. TinyUSB gives an IN endpoint the
//   transmit FIFO of its own number (dcd_dwc2.c, edpt_activate), so the
//   four are numbered 1 to 4: an IN endpoint 5 has no FIFO, and its
//   packets never reach the cable.
// - One memory of 256 words for the receive FIFO and every transmit FIFO
//   (otg_dfifo_depth), of which TinyUSB keeps 14 for its DMA. Its
//   allocator (dfifo_alloc in dcd_dwc2.c) gives the receive FIFO
//   13 + 1 + 2 x (largest OUT packet in words + 1) + 2 x 7 words and each
//   IN endpoint its packet: 128 for a playback packet of 196 bytes, 4 x 16
//   for the control endpoint, MIDI and the network's two, 49 for capture:
//   241 of 242.

#include "usb_device.hpp"

#include <array>
#include <string>

#include "class/audio/audio.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "tinyusb.h"
#include "tinyusb_net.h"
#include "task_priority.h"
#include "tusb.h"

#include "usb_audio_core.hpp"
#include "usb_network.hpp"

namespace {

using namespace usb_device;

constexpr char tag[] = "usb_device";

// ── Descriptors ────────────────────────────────────────────────────
// An endpoint's address is its number, with the top bit set for IN.
constexpr uint8_t endpoint_midi_out             = 0x01;
constexpr uint8_t endpoint_midi_in              = 0x82;
constexpr uint8_t endpoint_network_notification = 0x83;
constexpr uint8_t endpoint_network_out          = 0x04;
constexpr uint8_t endpoint_network_in           = 0x84;
constexpr uint8_t endpoint_audio_playback       = 0x05;
constexpr uint8_t endpoint_audio_capture        = 0x81;

// The audio function's terminals, by the numbers its descriptors name them
// with: the playback comes in from the computer and leaves at the synth's
// outputs, the capture comes in from the synth's output and leaves to the
// computer.
enum : uint8_t {
    terminal_playback_stream = 1,
    terminal_playback_speaker,
    terminal_capture_line,
    terminal_capture_stream,
    terminal_clock = audio_clock_entity,
};

// A terminal type TinyUSB's audio.h has no name for: a line connector (USB
// Device Class Definition for Terminal Types, release 1.0, table 2-4).
constexpr uint16_t terminal_type_line_connector = 0x0603;

constexpr uint16_t stereo =
        AUDIO20_CHANNEL_CONFIG_FRONT_LEFT | AUDIO20_CHANNEL_CONFIG_FRONT_RIGHT;

// A stream's endpoint is isochronous, and its attributes say whose clock
// paces it: the computer's for the playback, the synth's for the capture.
constexpr uint8_t isochronous_adaptive =
        static_cast<uint8_t>(TUSB_XFER_ISOCHRONOUS)
        | static_cast<uint8_t>(TUSB_ISO_EP_ATT_ADAPTIVE);
constexpr uint8_t isochronous_asynchronous =
        static_cast<uint8_t>(TUSB_XFER_ISOCHRONOUS)
        | static_cast<uint8_t>(TUSB_ISO_EP_ATT_ASYNCHRONOUS);

// One streaming interface: its idle setting without an endpoint, and its
// one stream.
#define AUDIO_STREAM_LENGTH                                                    \
    (2 * TUD_AUDIO20_DESC_STD_AS_LEN + TUD_AUDIO20_DESC_CS_AS_INT_LEN          \
     + TUD_AUDIO20_DESC_TYPE_I_FORMAT_LEN + TUD_AUDIO20_DESC_STD_AS_ISO_EP_LEN \
     + TUD_AUDIO20_DESC_CS_AS_ISO_EP_LEN)
#define AUDIO_STREAM(interface, terminal, endpoint, attributes)                \
    TUD_AUDIO20_DESC_STD_AS_INT(interface, 0, 0, 0),                           \
            TUD_AUDIO20_DESC_STD_AS_INT(interface, 1, 1, 0),                   \
            TUD_AUDIO20_DESC_CS_AS_INT(terminal, AUDIO20_CTRL_NONE,            \
                                       AUDIO20_FORMAT_TYPE_I,                  \
                                       AUDIO20_DATA_FORMAT_TYPE_I_PCM,         \
                                       usb_audio::channel_count, stereo, 0),   \
            TUD_AUDIO20_DESC_TYPE_I_FORMAT(sizeof(usb_audio::Sample),          \
                                           8 * sizeof(usb_audio::Sample)),     \
            TUD_AUDIO20_DESC_STD_AS_ISO_EP(endpoint, attributes,               \
                                           usb_audio::packet_bytes_max, 1),    \
            TUD_AUDIO20_DESC_CS_AS_ISO_EP(                                     \
                    AUDIO20_CS_AS_ISO_DATA_EP_ATT_NON_MAX_PACKETS_OK,          \
                    AUDIO20_CTRL_NONE,                                         \
                    AUDIO20_CS_AS_ISO_DATA_EP_LOCK_DELAY_UNIT_UNDEFINED, 0)

constexpr uint16_t audio_controls_length =
        TUD_AUDIO20_DESC_CLK_SRC_LEN
        + 2
                  * (TUD_AUDIO20_DESC_INPUT_TERM_LEN
                     + TUD_AUDIO20_DESC_OUTPUT_TERM_LEN);
constexpr uint16_t audio_length =
        TUD_AUDIO20_DESC_IAD_LEN + TUD_AUDIO20_DESC_STD_AC_LEN
        + TUD_AUDIO20_DESC_CS_AC_LEN + audio_controls_length
        + 2 * AUDIO_STREAM_LENGTH;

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

constexpr uint16_t configuration_length = TUD_CONFIG_DESC_LEN
                                          + TUD_MIDI_DESC_LEN
                                          + TUD_CDC_NCM_DESC_LEN + audio_length;

const uint8_t configuration_descriptor[] = {
        TUD_CONFIG_DESCRIPTOR(1, interface_count, 0, configuration_length, 0x00,
                              100),
        TUD_MIDI_DESCRIPTOR(interface_midi_control, 0, endpoint_midi_out,
                            endpoint_midi_in, 64),
        TUD_CDC_NCM_DESCRIPTOR(
                interface_network_control, string_network,
                string_host_hardware_address, endpoint_network_notification, 64,
                endpoint_network_out, endpoint_network_in, 64, CFG_TUD_NET_MTU),
        TUD_AUDIO20_DESC_IAD(interface_audio_control, 3, 0),
        TUD_AUDIO20_DESC_STD_AC(interface_audio_control, 0, 0),
        TUD_AUDIO20_DESC_CS_AC(0x0200, AUDIO20_FUNC_HEADSET,
                               audio_controls_length, AUDIO20_CTRL_NONE),
        TUD_AUDIO20_DESC_CLK_SRC(
                terminal_clock, AUDIO20_CLOCK_SOURCE_ATT_INT_FIX_CLK,
                AUDIO20_CTRL_R << AUDIO20_CLOCK_SOURCE_CTRL_CLK_FRQ_POS, 0, 0),
        TUD_AUDIO20_DESC_INPUT_TERM(
                terminal_playback_stream, AUDIO_TERM_TYPE_USB_STREAMING, 0,
                terminal_clock, usb_audio::channel_count, stereo, 0, 0, 0),
        TUD_AUDIO20_DESC_OUTPUT_TERM(
                terminal_playback_speaker, AUDIO_TERM_TYPE_OUT_GENERIC_SPEAKER,
                0, terminal_playback_stream, terminal_clock, 0, 0),
        TUD_AUDIO20_DESC_INPUT_TERM(
                terminal_capture_line, terminal_type_line_connector, 0,
                terminal_clock, usb_audio::channel_count, stereo, 0, 0, 0),
        TUD_AUDIO20_DESC_OUTPUT_TERM(
                terminal_capture_stream, AUDIO_TERM_TYPE_USB_STREAMING, 0,
                terminal_capture_line, terminal_clock, 0, 0),
        AUDIO_STREAM(interface_audio_playback, terminal_playback_stream,
                     endpoint_audio_playback, isochronous_adaptive),
        AUDIO_STREAM(interface_audio_capture, terminal_capture_stream,
                     endpoint_audio_capture, isochronous_asynchronous),
};
static_assert(sizeof(configuration_descriptor) == configuration_length,
              "the configuration's length field is its length");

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
    config.task.priority    = TASK_PRIORITY_USB;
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
