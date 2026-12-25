// usb_network.hpp — the synth as a network device on its USB socket
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// The cable in the socket marked USB is a network of its own,
// 10.98.76.48/29: the synth is 10.98.76.54, and its DHCP server gives the
// computer 10.98.76.53 (and a bridge's further stations the addresses below
// it, down to 10.98.76.49). The server names no router and no DNS server:
// the link reaches the synth and nothing else, and no computer should take
// it for a way to the Internet.
//
// This module is the IP side: the lwIP interface and the DHCP server. The
// USB side, the network function of the USB device, is usb_device.cpp.
#pragma once

#include <array>
#include <cstdint>
#include <span>

namespace usb_network {

// Start the network stack and bring the interface up. Call once, before
// the USB device is installed.
void init();

// The hardware address of the computer's end of the link, which the USB
// device names in its descriptors.
std::array<uint8_t, 6> host_hardware_address();

// One Ethernet frame from the computer. The frame is copied.
void receive(std::span<const uint8_t> frame);

} // namespace usb_network
