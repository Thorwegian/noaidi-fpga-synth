// dhcp_server_core.hpp — the DHCP server's answers, pure and host-testable
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// The synth's network is the cable in its USB socket (usb_network.cpp), and
// this server gives the computer at the other end an address on it. A reply
// carries the address, the subnet mask and the lease time, and nothing more:
// it names no router and no DNS server, so no computer takes the synth for a
// way to the Internet. ESP-IDF's own DHCP server names itself as the DNS
// server when it is given none, which is why the firmware has this one.
//
// The server keeps no clock. Each address of the pool is bound to the client
// it was last given to, and when every address is bound a new client takes
// the address whose client has been silent the longest. A client that lost
// its address that way hears DHCPNAK at its next renewal and asks again.
//
// The messages are RFC 2131's, the options RFC 2132's.
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace dhcp {

using Ipv4Address     = std::array<uint8_t, 4>;
using HardwareAddress = std::array<uint8_t, 6>;

inline constexpr Ipv4Address unspecified_address = {0, 0, 0, 0};
inline constexpr Ipv4Address broadcast_address   = {255, 255, 255, 255};

inline constexpr uint16_t server_port = 67;
inline constexpr uint16_t client_port = 68;

// A BOOTP message is 300 bytes at the least (RFC 951), and a reply of this
// server never needs more: 240 bytes of fixed fields and four options.
inline constexpr std::size_t reply_size = 300;

enum class MessageType : uint8_t {
    discover = 1,
    offer    = 2,
    request  = 3,
    decline  = 4,
    ack      = 5,
    nak      = 6,
    release  = 7,
    inform   = 8,
};

// The options this server reads or writes (RFC 2132).
enum class Option : uint8_t {
    pad               = 0,
    subnet_mask       = 1,
    requested_address = 50,
    lease_time        = 51,
    message_type      = 53,
    server_identifier = 54,
    end               = 255,
};

struct Reply {
    std::array<uint8_t, reply_size> datagram;
    Ipv4Address destination; // the client's address, or the broadcast address
};

// The fixed fields of a message, as offsets into the datagram (RFC 2131,
// figure 1).
namespace field {
inline constexpr std::size_t operation               = 0;
inline constexpr std::size_t hardware_type           = 1;
inline constexpr std::size_t hardware_address_length = 2;
inline constexpr std::size_t transaction_id          = 4;
inline constexpr std::size_t flags                   = 10;
inline constexpr std::size_t client_address          = 12; // ciaddr
inline constexpr std::size_t your_address            = 16; // yiaddr
inline constexpr std::size_t relay_address           = 24; // giaddr
inline constexpr std::size_t client_hardware_address = 28; // chaddr
inline constexpr std::size_t magic_cookie            = 236;
inline constexpr std::size_t options                 = 240;
} // namespace field

inline constexpr uint8_t boot_request                = 1;
inline constexpr uint8_t boot_reply                  = 2;
inline constexpr uint8_t hardware_type_ethernet      = 1;
inline constexpr std::array<uint8_t, 4> magic_cookie = {99, 130, 83, 99};

template <std::size_t PoolSize>
struct Configuration {
    Ipv4Address server;
    Ipv4Address subnet_mask;
    // The addresses to give out, the first to be given first.
    std::array<Ipv4Address, PoolSize> pool;
    uint32_t lease_seconds;
};

template <std::size_t PoolSize>
class Server {
public:
    explicit constexpr Server(const Configuration<PoolSize> &configuration)
        : configuration_(configuration) {
        for (std::size_t i = 0; i < PoolSize; ++i) {
            bindings_[i].address = configuration.pool[i];
        }
    }

    // One datagram that arrived on the server port. The reply, when the
    // message calls for one.
    std::optional<Reply> handle(std::span<const uint8_t> datagram) {
        const std::optional<Request> request = parse(datagram);
        if (!request) {
            return std::nullopt;
        }
        switch (request->type) {
        case MessageType::discover:
            return offer(*request, datagram);
        case MessageType::request:
            return acknowledge(*request, datagram);
        case MessageType::inform:
            return inform(*request, datagram);
        case MessageType::decline:
            decline(*request);
            return std::nullopt;
        case MessageType::release:
            release(*request);
            return std::nullopt;
        default:
            // A server's own message types, from a second server on the
            // link: not this server's to answer.
            return std::nullopt;
        }
    }

private:
    struct Request {
        MessageType type;
        HardwareAddress client;
        Ipv4Address client_address; // ciaddr: set once the client has one
        std::optional<Ipv4Address> requested_address;
        std::optional<Ipv4Address> server_identifier;
    };

    struct Binding {
        Ipv4Address address;
        std::optional<HardwareAddress> client; // none: the address is free
        uint32_t last_heard = 0; // messages_heard_ when the client last spoke
    };

    // Whoever holds an address that a client declined: some station that
    // never asked this server for it. The binding ages like any other.
    static constexpr HardwareAddress unknown_station = {0, 0, 0, 0, 0, 0};

    template <std::size_t Size>
    static std::array<uint8_t, Size> read(std::span<const uint8_t> bytes,
                                          std::size_t offset) {
        std::array<uint8_t, Size> value;
        std::ranges::copy(bytes.subspan(offset, Size), value.begin());
        return value;
    }

    static std::optional<Request> parse(std::span<const uint8_t> datagram) {
        if (datagram.size() < field::options
            || datagram[field::operation] != boot_request
            || datagram[field::hardware_type] != hardware_type_ethernet
            || datagram[field::hardware_address_length]
                       != std::tuple_size_v<HardwareAddress>
            || read<4>(datagram, field::magic_cookie) != magic_cookie
            // A relayed message: a USB cable has no relay agent on it.
            || read<4>(datagram, field::relay_address) != unspecified_address) {
            return std::nullopt;
        }

        Request request = {};
        request.client  = read<6>(datagram, field::client_hardware_address);
        request.client_address = read<4>(datagram, field::client_address);

        std::optional<MessageType> type;
        std::span<const uint8_t> options = datagram.subspan(field::options);
        while (!options.empty()) {
            const Option code = static_cast<Option>(options[0]);
            if (code == Option::end) {
                break;
            }
            if (code == Option::pad) {
                options = options.subspan(1);
                continue;
            }
            if (options.size() < 2 || options.size() < 2u + options[1]) {
                return std::nullopt; // an option that runs past the datagram
            }
            const std::span<const uint8_t> value =
                    options.subspan(2, options[1]);
            if (code == Option::message_type && value.size() == 1) {
                type = static_cast<MessageType>(value[0]);
            } else if (code == Option::requested_address && value.size() == 4) {
                request.requested_address = read<4>(value, 0);
            } else if (code == Option::server_identifier && value.size() == 4) {
                request.server_identifier = read<4>(value, 0);
            }
            options = options.subspan(2 + value.size());
        }
        if (!type) {
            return std::
                    nullopt; // plain BOOTP, which this server does not speak
        }
        request.type = *type;
        return request;
    }

    Binding *binding_of(const HardwareAddress &client) {
        const auto binding =
                std::ranges::find_if(bindings_, [&](const Binding &b) {
                    return b.client == client;
                });
        return binding == bindings_.end() ? nullptr : &*binding;
    }

    Binding *binding_at(const Ipv4Address &address) {
        const auto binding =
                std::ranges::find(bindings_, address, &Binding::address);
        return binding == bindings_.end() ? nullptr : &*binding;
    }

    void bind(Binding &binding, const HardwareAddress &client) {
        binding.client     = client;
        binding.last_heard = ++messages_heard_;
    }

    // The address for a client that asks for one: the one it has, else the
    // one it wishes for when that is free, else the first free one, else
    // the one whose client has been silent the longest.
    Binding &allocate(const Request &request) {
        if (Binding *held = binding_of(request.client)) {
            return *held;
        }
        if (request.requested_address) {
            Binding *wished = binding_at(*request.requested_address);
            if (wished != nullptr && !wished->client) {
                return *wished;
            }
        }
        const auto free = std::ranges::find_if(bindings_, [](const Binding &b) {
            return !b.client;
        });
        if (free != bindings_.end()) {
            return *free;
        }
        return *std::ranges::min_element(bindings_, {}, &Binding::last_heard);
    }

    std::optional<Reply> offer(const Request &request,
                               std::span<const uint8_t> datagram) {
        Binding &binding = allocate(request);
        bind(binding, request.client);
        return reply(datagram, MessageType::offer, binding.address);
    }

    std::optional<Reply> acknowledge(const Request &request,
                                     std::span<const uint8_t> datagram) {
        if (request.server_identifier
            && *request.server_identifier != configuration_.server) {
            // The client took another server's offer.
            forget(request.client);
            return std::nullopt;
        }
        // A client that answers an offer or comes back after a restart names
        // the address in an option; one that renews has it as its own.
        const Ipv4Address wanted =
                request.requested_address.value_or(request.client_address);
        Binding *binding = binding_at(wanted);
        if (binding == nullptr
            || (binding->client && *binding->client != request.client)) {
            return reply(datagram, MessageType::nak, unspecified_address);
        }
        forget(request.client); // a client holds one address
        bind(*binding, request.client);
        return reply(datagram, MessageType::ack, binding->address);
    }

    // A client that has its address by other means asks for the rest of the
    // configuration, which here is the subnet mask.
    std::optional<Reply> inform(const Request &request,
                                std::span<const uint8_t> datagram) {
        if (request.client_address == unspecified_address) {
            return std::nullopt;
        }
        return reply(datagram, MessageType::ack, unspecified_address);
    }

    // The client found its address in use by another station.
    void decline(const Request &request) {
        Binding *binding = binding_of(request.client);
        if (binding != nullptr
            && binding->address == request.requested_address) {
            bind(*binding, unknown_station);
        }
    }

    void release(const Request &request) {
        Binding *binding = binding_of(request.client);
        if (binding != nullptr && binding->address == request.client_address) {
            binding->client.reset();
        }
    }

    void forget(const HardwareAddress &client) {
        if (Binding *binding = binding_of(client)) {
            binding->client.reset();
        }
    }

    // The reply to `datagram`. `address` is the client's new address, or the
    // unspecified address in a reply that gives none.
    Reply reply(std::span<const uint8_t> datagram, MessageType type,
                const Ipv4Address &address) const {
        Reply reply                  = {};
        const std::span<uint8_t> out = reply.datagram;
        const auto echo = [&](std::size_t offset, std::size_t size) {
            std::ranges::copy(datagram.subspan(offset, size),
                              out.subspan(offset).begin());
        };
        const Ipv4Address client_address =
                read<4>(datagram, field::client_address);

        out[field::operation] = boot_reply;
        echo(field::hardware_type, 1);
        echo(field::hardware_address_length, 1);
        echo(field::transaction_id, 4);
        echo(field::flags, 2);
        echo(field::client_hardware_address, 16);
        if (type == MessageType::ack) {
            echo(field::client_address, 4);
        }
        std::ranges::copy(address, out.subspan(field::your_address).begin());
        std::ranges::copy(magic_cookie,
                          out.subspan(field::magic_cookie).begin());

        std::span<uint8_t> options = out.subspan(field::options);
        const auto append = [&](Option code, std::span<const uint8_t> value) {
            options[0] = static_cast<uint8_t>(code);
            options[1] = static_cast<uint8_t>(value.size());
            std::ranges::copy(value, options.subspan(2).begin());
            options = options.subspan(2 + value.size());
        };
        const std::array<uint8_t, 1> type_value = {static_cast<uint8_t>(type)};
        append(Option::message_type, type_value);
        append(Option::server_identifier, configuration_.server);
        if (type != MessageType::nak) {
            if (address != unspecified_address) {
                const uint32_t lease = configuration_.lease_seconds;
                const std::array<uint8_t, 4> lease_value = {
                        static_cast<uint8_t>(lease >> 24),
                        static_cast<uint8_t>(lease >> 16),
                        static_cast<uint8_t>(lease >> 8),
                        static_cast<uint8_t>(lease),
                };
                append(Option::lease_time, lease_value);
            }
            append(Option::subnet_mask, configuration_.subnet_mask);
        }
        options[0] = static_cast<uint8_t>(Option::end);

        // RFC 2131, section 4.1: a refusal is broadcast; a client that has
        // an address is answered at it; a client that has none is answered
        // by broadcast, whether it asked for that or not, since a unicast
        // to an address the client does not hold yet needs an ARP entry
        // nobody has made.
        reply.destination =
                type == MessageType::nak
                                || client_address == unspecified_address
                        ? broadcast_address
                        : client_address;
        return reply;
    }

    Configuration<PoolSize> configuration_;
    std::array<Binding, PoolSize> bindings_ = {};
    uint32_t messages_heard_                = 0;
};

} // namespace dhcp
