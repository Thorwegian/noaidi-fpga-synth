// usb_network.cpp — the synth as a network device (see usb_network.hpp)
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// To lwIP the USB link is an Ethernet interface with a fixed address. Its
// frames go out through the USB device's network function and come in from
// it (usb_device.cpp); esp_netif ties the two together.
//
// The DHCP server's answers are dhcp_server_core.hpp's. Here they meet the
// wire: one UDP socket on the interface, served on lwIP's own task.

#include "usb_network.hpp"

#include <algorithm>
#include <bit>
#include <memory>
#include <new>
#include <optional>
#include <vector>

#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_netif_net_stack.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/esp_netif_net_stack.h"
#include "lwip/ip_addr.h"
#include "lwip/netif.h"
#include "lwip/pbuf.h"
#include "lwip/udp.h"
#include "sdkconfig.h"

#include "dhcp_server_core.hpp"
#include "task_priority.h"
#include "usb_device.hpp"

namespace {

constexpr char tag[] = "usb_network";

// lwIP's task gets its priority from sdkconfig, the one task's that
// task_priority.h cannot set.
static_assert(CONFIG_LWIP_TCPIP_TASK_PRIO == TASK_PRIORITY_NETWORK,
              "lwIP's task is not where task_priority.h puts the network");

// ── The addresses ──────────────────────────────────────────────────
// 10.98.76.48/29: the synth takes the last address, the computer gets the
// one below it, and the count goes on down.
constexpr dhcp::Ipv4Address synth_address = {10, 98, 76, 54};
constexpr dhcp::Ipv4Address subnet_mask   = {255, 255, 255, 248};

constexpr std::size_t pool_size                             = 5;
constexpr dhcp::Configuration<pool_size> dhcp_configuration = {
        .server      = synth_address,
        .subnet_mask = subnet_mask,
        .pool        = {{{10, 98, 76, 53},
                         {10, 98, 76, 52},
                         {10, 98, 76, 51},
                         {10, 98, 76, 50},
                         {10, 98, 76, 49}}},
        // A client renews at half of this. The server keeps no clock, so
        // the figure sets only how soon a client that lost its address to a
        // newer one hears of it.
        .lease_seconds = 3600,
};

// An address as lwIP and esp_netif hold it: the four octets in the order
// of the wire.
constexpr uint32_t in_network_order(const dhcp::Ipv4Address &address) {
    return std::bit_cast<uint32_t>(address);
}

const esp_netif_ip_info_t interface_address = {
        .ip      = {in_network_order(synth_address)},
        .netmask = {in_network_order(subnet_mask)},
        .gw      = {in_network_order(dhcp::unspecified_address)},
};

esp_netif_t *interface = nullptr;

// ── Frames ─────────────────────────────────────────────────────────
// A frame from lwIP, on lwIP's task, which then rests until the next tick.
// All of the network's work passes through that task, so the rest is the
// network's whole pace: at most a frame a millisecond leaves, and what is
// left of each tick goes to the tasks below it on core 0 (the console, the
// meters, the idle task that the task watchdog expects to see run).
// Without it a computer that fetches pages as fast as it can keeps core 0
// from ever idling, and the watchdog restarts the chip.
esp_err_t transmit(void *driver, void *frame, size_t length) {
    (void) driver;
    const bool sent = usb_device::send_frame(
            {static_cast<const uint8_t *>(frame), length});
    vTaskDelay(1);
    return sent ? ESP_OK : ESP_FAIL;
}

// lwIP is done with a frame that receive() handed it.
void free_received_frame(void *driver, void *frame) {
    (void) driver;
    delete[] static_cast<uint8_t *>(frame);
}

// ── The DHCP server ────────────────────────────────────────────────
// Touched on lwIP's task alone.
dhcp::Server<pool_size> dhcp_server(dhcp_configuration);

void on_dhcp_datagram(void *context, udp_pcb *socket, pbuf *datagram,
                      const ip_addr_t *source, u16_t source_port) {
    (void) source;
    (void) source_port;
    auto *lwip_interface = static_cast<netif *>(context);

    std::vector<uint8_t> request(datagram->tot_len);
    pbuf_copy_partial(datagram, request.data(), datagram->tot_len, 0);
    pbuf_free(datagram);

    const std::optional<dhcp::Reply> reply = dhcp_server.handle(request);
    if (!reply) {
        return;
    }
    pbuf *answer = pbuf_alloc(PBUF_TRANSPORT, dhcp::reply_size, PBUF_RAM);
    if (answer == nullptr) {
        return; // the client asks again
    }
    pbuf_take(answer, reply->datagram.data(), dhcp::reply_size);
    ip_addr_t destination = {};
    ip_addr_set_ip4_u32(&destination, in_network_order(reply->destination));
    udp_sendto_if(socket, answer, &destination, dhcp::client_port,
                  lwip_interface);
    pbuf_free(answer);
}

// On lwIP's task (esp_netif_tcpip_exec): lwIP's own sockets belong to it.
esp_err_t start_dhcp_server(void *context) {
    (void) context;
    auto *lwip_interface =
            static_cast<netif *>(esp_netif_get_netif_impl(interface));
    udp_pcb *socket = udp_new();
    if (socket == nullptr) {
        return ESP_ERR_NO_MEM;
    }
    // A client without an address asks by broadcast and is answered by it.
    ip_set_option(socket, SOF_BROADCAST);
    udp_bind_netif(socket, lwip_interface);
    if (udp_bind(socket, IP4_ADDR_ANY, dhcp::server_port) != ERR_OK) {
        udp_remove(socket);
        return ESP_FAIL;
    }
    udp_recv(socket, on_dhcp_datagram, lwip_interface);
    return ESP_OK;
}

} // namespace

namespace usb_network {

std::array<uint8_t, 6> host_hardware_address() {
    // The chip has four universally administered addresses of its own.
    // Bluetooth has one; the two ends of this link take two of the others:
    // the Ethernet one for the computer's adapter, the access point's for
    // the synth. Linux names a USB network adapter usbN when its address is
    // locally administered and ethN when it is not (usbnet.c), and
    // Android's Ethernet service before Android 15 takes the ethN names
    // only.
    std::array<uint8_t, 6> address = {};
    esp_read_mac(address.data(), ESP_MAC_ETH);
    return address;
}

void init() {
    // The firmware's one network interface, so the stack starts here: lwIP
    // and its task, and the event loop esp_netif and the HTTP server post
    // to.
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    esp_netif_inherent_config_t base = {};
    base.flags      = ESP_NETIF_FLAG_AUTOUP; // up from the start, address set
    base.ip_info    = &interface_address;
    base.if_key     = "usb";
    base.if_desc    = "the socket marked USB";
    base.route_prio = 10;

    esp_netif_driver_ifconfig_t driver = {};
    // The USB device is one static object, not an instance; esp_netif only
    // asks that the handle is not null.
    driver.handle                = &interface;
    driver.transmit              = transmit;
    driver.driver_free_rx_buffer = free_received_frame;

    esp_netif_netstack_config_t stack = {};
    stack.lwip.init_fn                = ethernetif_init;
    stack.lwip.input_fn               = ethernetif_input;

    const esp_netif_config_t config = {
            .base   = &base,
            .driver = &driver,
            .stack  = &stack,
    };
    interface = esp_netif_new(&config);
    if (interface == nullptr) {
        ESP_LOGE(tag, "no interface");
        return;
    }
    std::array<uint8_t, 6> hardware_address = {};
    esp_read_mac(hardware_address.data(), ESP_MAC_WIFI_SOFTAP);
    esp_netif_set_mac(interface, hardware_address.data());
    esp_netif_action_start(interface, nullptr, 0, nullptr);

    const esp_err_t err = esp_netif_tcpip_exec(start_dhcp_server, nullptr);
    if (err != ESP_OK) {
        ESP_LOGE(tag, "DHCP server not started: %s", esp_err_to_name(err));
        return;
    }
    ESP_LOGI(tag, "interface up at " IPSTR ", netmask " IPSTR,
             IP2STR(&interface_address.ip), IP2STR(&interface_address.netmask));
}

void receive(std::span<const uint8_t> frame) {
    if (interface == nullptr) {
        return;
    }
    // TinyUSB's buffer is its own again when this returns, and lwIP reads
    // the frame later, on its own task: lwIP gets a copy, and gives it back
    // through free_received_frame.
    std::unique_ptr<uint8_t[]> copy(new (std::nothrow) uint8_t[frame.size()]);
    if (!copy) {
        return;
    }
    std::ranges::copy(frame, copy.get());
    esp_netif_receive(interface, copy.release(), frame.size(), nullptr);
}

} // namespace usb_network
