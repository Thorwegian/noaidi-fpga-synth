// dhcp_server_test.cpp — the DHCP server's answers to a client's messages
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
//   1. DISCOVER: an offer of the pool's first address, with the address, the
//      mask and the lease and no other option: no router, no DNS server
//   2. REQUEST for the offer: acknowledged
//   3. a second client gets the next address; neither can take the other's
//   4. a renewal is answered at the client's own address
//   5. a client back after the synth restarted keeps its address; an
//      address of another network is refused; a DISCOVER's wish is granted
//      when the address is free; a client holds one address
//   6. a full pool gives a new client the address of the client that has
//      been silent the longest, and that client is refused at its renewal
//   7. RELEASE frees an address, DECLINE sets it aside
//   8. INFORM: the mask, no address and no lease
//   9. a REQUEST that names another server is not answered
//  10. what is not a client's DHCP message is not answered
//------------------------------------------------------------------------
#include <algorithm>
#include <array>
#include <cstdio>
#include <optional>
#include <vector>

#include "dhcp_server_core.hpp"

using dhcp::HardwareAddress;
using dhcp::Ipv4Address;
using dhcp::MessageType;
using dhcp::Option;
using dhcp::Reply;

namespace {

int errors = 0;

void check(bool ok, const char *what) {
    if (!ok) {
        std::printf("FAIL: %s\n", what);
        errors++;
    } else {
        std::printf("ok: %s\n", what);
    }
}

constexpr Ipv4Address synth       = {10, 98, 76, 54};
constexpr Ipv4Address subnet_mask = {255, 255, 255, 248};
constexpr uint32_t lease_seconds  = 0x00012345; // each byte its own value

constexpr dhcp::Configuration<5> configuration = {
        .server        = synth,
        .subnet_mask   = subnet_mask,
        .pool          = {{{10, 98, 76, 53},
                           {10, 98, 76, 52},
                           {10, 98, 76, 51},
                           {10, 98, 76, 50},
                           {10, 98, 76, 49}}},
        .lease_seconds = lease_seconds,
};

constexpr HardwareAddress client(uint8_t number) {
    return {0x58, 0xCF, 0x79, 0x00, 0x00, number};
}

// A client's message. `own` goes in ciaddr; the options are added in the
// order a client sends them.
struct Message {
    MessageType type;
    HardwareAddress from;
    Ipv4Address own                      = dhcp::unspecified_address;
    std::optional<Ipv4Address> requested = std::nullopt;
    std::optional<Ipv4Address> server    = std::nullopt;
    uint32_t transaction                 = 0x12345678;

    std::vector<uint8_t> datagram() const {
        std::vector<uint8_t> bytes(dhcp::field::options, 0);
        bytes[dhcp::field::operation]               = dhcp::boot_request;
        bytes[dhcp::field::hardware_type]           = 1;
        bytes[dhcp::field::hardware_address_length] = 6;
        for (int i = 0; i < 4; ++i) {
            bytes[dhcp::field::transaction_id + i] =
                    static_cast<uint8_t>(transaction >> (24 - 8 * i));
        }
        std::ranges::copy(own, bytes.begin() + dhcp::field::client_address);
        std::ranges::copy(from,
                          bytes.begin() + dhcp::field::client_hardware_address);
        std::ranges::copy(dhcp::magic_cookie,
                          bytes.begin() + dhcp::field::magic_cookie);
        const auto append = [&](Option code, std::span<const uint8_t> value) {
            bytes.push_back(static_cast<uint8_t>(code));
            bytes.push_back(static_cast<uint8_t>(value.size()));
            bytes.insert(bytes.end(), value.begin(), value.end());
        };
        const std::array<uint8_t, 1> type_value = {static_cast<uint8_t>(type)};
        append(Option::message_type, type_value);
        if (requested) {
            append(Option::requested_address, *requested);
        }
        if (server) {
            append(Option::server_identifier, *server);
        }
        // What every client adds and this server has no use for: the
        // parameter request list, asking for a router and a DNS server.
        const std::array<uint8_t, 4> wanted = {1, 3, 6, 15};
        append(static_cast<Option>(55), wanted);
        bytes.push_back(static_cast<uint8_t>(Option::end));
        return bytes;
    }
};

// A reply, taken apart.
struct Answer {
    MessageType type = MessageType::discover;
    Ipv4Address address; // yiaddr
    Ipv4Address own;     // ciaddr
    Ipv4Address destination;
    uint32_t transaction = 0;
    HardwareAddress to;
    std::vector<uint8_t> option_codes; // in the order sent
    std::optional<Ipv4Address> server;
    std::optional<Ipv4Address> mask;
    std::optional<uint32_t> lease;
    bool is_reply = false;
};

Answer take_apart(const Reply &reply) {
    const std::span<const uint8_t> bytes = reply.datagram;
    const auto address_at                = [&](std::size_t offset) {
        Ipv4Address address;
        std::ranges::copy(bytes.subspan(offset, 4), address.begin());
        return address;
    };
    Answer answer;
    answer.destination = reply.destination;
    answer.is_reply    = bytes[dhcp::field::operation] == dhcp::boot_reply;
    answer.address     = address_at(dhcp::field::your_address);
    answer.own         = address_at(dhcp::field::client_address);
    for (int i = 0; i < 4; ++i) {
        answer.transaction = answer.transaction << 8
                             | bytes[dhcp::field::transaction_id + i];
    }
    std::ranges::copy(bytes.subspan(dhcp::field::client_hardware_address, 6),
                      answer.to.begin());
    std::size_t at = dhcp::field::options;
    while (at < bytes.size()
           && bytes[at] != static_cast<uint8_t>(Option::end)) {
        const Option code       = static_cast<Option>(bytes[at]);
        const std::size_t value = at + 2;
        answer.option_codes.push_back(bytes[at]);
        if (code == Option::message_type) {
            answer.type = static_cast<MessageType>(bytes[value]);
        } else if (code == Option::server_identifier) {
            answer.server = address_at(value);
        } else if (code == Option::subnet_mask) {
            answer.mask = address_at(value);
        } else if (code == Option::lease_time) {
            answer.lease = static_cast<uint32_t>(bytes[value]) << 24
                           | static_cast<uint32_t>(bytes[value + 1]) << 16
                           | static_cast<uint32_t>(bytes[value + 2]) << 8
                           | bytes[value + 3];
        }
        at = value + bytes[at + 1];
    }
    return answer;
}

using Server = dhcp::Server<5>;

std::optional<Answer> ask(Server &server, const Message &message) {
    const std::optional<Reply> reply = server.handle(message.datagram());
    if (!reply) {
        return std::nullopt;
    }
    return take_apart(*reply);
}

// DISCOVER and then REQUEST for what was offered: the address the client
// ends up with.
std::optional<Ipv4Address> join(Server &server, const HardwareAddress &from) {
    const auto offer =
            ask(server, {.type = MessageType::discover, .from = from});
    if (!offer || offer->type != MessageType::offer) {
        return std::nullopt;
    }
    const auto ack = ask(server, {.type      = MessageType::request,
                                  .from      = from,
                                  .requested = offer->address,
                                  .server    = synth});
    if (!ack || ack->type != MessageType::ack) {
        return std::nullopt;
    }
    return ack->address;
}

Ipv4Address pool(uint8_t last_octet) {
    return {10, 98, 76, last_octet};
}

} // namespace

int main() {
    const std::vector<uint8_t> offer_options = {53, 54, 51, 1};
    const std::vector<uint8_t> nak_options   = {53, 54};

    // 1. DISCOVER
    Server server(configuration);
    auto answer = ask(server, {.type        = MessageType::discover,
                               .from        = client(1),
                               .transaction = 0xCAFE0001});
    check(answer && answer->is_reply && answer->type == MessageType::offer,
          "a DISCOVER is answered with an offer");
    check(answer && answer->address == pool(53),
          "the offer is the pool's first address, 10.98.76.53");
    check(answer && answer->option_codes == offer_options,
          "the offer's options are the type, the server, the lease and the "
          "mask: no router, no DNS server");
    check(answer && answer->server == synth && answer->mask == subnet_mask
                  && answer->lease == lease_seconds,
          "the offer names the synth, the /29 mask and the lease");
    check(answer && answer->transaction == 0xCAFE0001
                  && answer->to == client(1),
          "the offer carries the client's transaction and hardware address");
    check(answer && answer->destination == dhcp::broadcast_address,
          "a client without an address is answered by broadcast");

    // 2. REQUEST for the offer
    answer = ask(server, {.type      = MessageType::request,
                          .from      = client(1),
                          .requested = pool(53),
                          .server    = synth});
    check(answer && answer->type == MessageType::ack
                  && answer->address == pool(53)
                  && answer->option_codes == offer_options,
          "the REQUEST for the offer is acknowledged, with the same options");

    // 3. a second client
    check(join(server, client(2)) == pool(52),
          "a second client gets the next address, 10.98.76.52");
    answer = ask(server, {.type      = MessageType::request,
                          .from      = client(2),
                          .requested = pool(53),
                          .server    = synth});
    check(answer && answer->type == MessageType::nak
                  && answer->option_codes == nak_options
                  && answer->address == dhcp::unspecified_address
                  && answer->destination == dhcp::broadcast_address,
          "a REQUEST for another client's address is refused by broadcast");
    answer = ask(server, {.type = MessageType::discover, .from = client(2)});
    check(answer && answer->address == pool(52),
          "a client that asks again is offered the address it has");

    // 4. a renewal
    answer = ask(
            server,
            {.type = MessageType::request, .from = client(1), .own = pool(53)});
    check(answer && answer->type == MessageType::ack
                  && answer->address == pool(53) && answer->own == pool(53)
                  && answer->destination == pool(53),
          "a renewal is acknowledged at the client's own address");

    // 5. after a restart of the synth
    Server restarted(configuration);
    answer = ask(restarted, {.type      = MessageType::request,
                             .from      = client(1),
                             .requested = pool(51)});
    check(answer && answer->type == MessageType::ack
                  && answer->address == pool(51),
          "a client that comes back for a free address keeps it");
    check(join(restarted, client(2)) == pool(53),
          "and the next client gets the first address still free");
    answer = ask(restarted, {.type      = MessageType::request,
                             .from      = client(3),
                             .requested = Ipv4Address{192, 168, 1, 20}});
    check(answer && answer->type == MessageType::nak,
          "an address of another network is refused");
    answer = ask(restarted, {.type      = MessageType::discover,
                             .from      = client(3),
                             .requested = pool(49)});
    check(answer && answer->address == pool(49),
          "a DISCOVER that wishes for a free address is offered it");
    answer = ask(restarted, {.type      = MessageType::discover,
                             .from      = client(4),
                             .requested = pool(53)});
    check(answer && answer->address == pool(52),
          "a DISCOVER that wishes for a taken address is offered a free one");
    answer = ask(restarted, {.type      = MessageType::request,
                             .from      = client(2),
                             .requested = pool(50)});
    check(answer && answer->type == MessageType::ack
                  && answer->address == pool(50)
                  && join(restarted, client(5)) == pool(53),
          "a client that takes another address gives up the one it had");

    // 6. a full pool
    check(join(server, client(3)) == pool(51)
                  && join(server, client(4)) == pool(50)
                  && join(server, client(5)) == pool(49),
          "five clients hold the five addresses");
    // Client 1 has been silent the longest but for its renewal in 4, which
    // came after client 2's last message: client 2 is the one to give way.
    check(join(server, client(6)) == pool(52),
          "a sixth client takes the address of the longest-silent client");
    answer = ask(
            server,
            {.type = MessageType::request, .from = client(2), .own = pool(52)});
    check(answer && answer->type == MessageType::nak
                  && answer->destination == dhcp::broadcast_address,
          "the client that lost its address is refused at its renewal, by "
          "broadcast");
    check(join(server, client(2)) == pool(53),
          "and gets the address of the client now silent the longest");

    // 7. RELEASE and DECLINE
    Server tidy(configuration);
    join(tidy, client(1));
    join(tidy, client(2));
    check(!ask(tidy, {.type = MessageType::release,
                      .from = client(1),
                      .own  = pool(53)}),
          "a RELEASE is not answered");
    check(join(tidy, client(3)) == pool(53),
          "a released address is given to the next client");
    check(!ask(tidy, {.type      = MessageType::decline,
                      .from      = client(2),
                      .requested = pool(52)}),
          "a DECLINE is not answered");
    check(join(tidy, client(2)) == pool(51),
          "a declined address is set aside: the client gets another");

    // 8. INFORM
    answer = ask(
            server,
            {.type = MessageType::inform, .from = client(9), .own = pool(50)});
    const std::vector<uint8_t> inform_options = {53, 54, 1};
    check(answer && answer->type == MessageType::ack
                  && answer->address == dhcp::unspecified_address
                  && answer->option_codes == inform_options
                  && answer->destination == pool(50),
          "an INFORM is answered with the mask alone, at the client's "
          "address");

    // 9. another server's client
    Server rival(configuration);
    ask(rival, {.type = MessageType::discover, .from = client(1)});
    check(!ask(rival, {.type      = MessageType::request,
                       .from      = client(1),
                       .requested = Ipv4Address{10, 0, 0, 7},
                       .server    = Ipv4Address{10, 0, 0, 1}}),
          "a REQUEST that names another server is not answered");
    check(join(rival, client(2)) == pool(53),
          "and the address offered to that client is free again");

    // 10. not a client's DHCP message
    Server strict(configuration);
    const Message discover = {.type = MessageType::discover, .from = client(1)};
    std::vector<uint8_t> bytes = discover.datagram();
    bytes.resize(dhcp::field::options - 1);
    check(!strict.handle(bytes), "a datagram shorter than the fixed fields");
    bytes                         = discover.datagram();
    bytes[dhcp::field::operation] = dhcp::boot_reply;
    check(!strict.handle(bytes), "a reply");
    bytes                            = discover.datagram();
    bytes[dhcp::field::magic_cookie] = 0;
    check(!strict.handle(bytes), "a datagram without the magic cookie");
    bytes                             = discover.datagram();
    bytes[dhcp::field::relay_address] = 10;
    check(!strict.handle(bytes), "a relayed message");
    bytes                                       = discover.datagram();
    bytes[dhcp::field::hardware_address_length] = 16;
    check(!strict.handle(bytes), "a hardware address that is not Ethernet's");
    bytes = discover.datagram();
    bytes.resize(dhcp::field::options);
    bytes.push_back(static_cast<uint8_t>(Option::end));
    check(!strict.handle(bytes), "a BOOTP request, with no message type");
    bytes = discover.datagram();
    bytes.resize(dhcp::field::options + 2); // the type's code and length
    check(!strict.handle(bytes), "an option that runs past the datagram");
    bytes = discover.datagram();
    bytes.pop_back(); // the end option
    bytes.push_back(static_cast<uint8_t>(Option::requested_address));
    bytes.push_back(4);
    bytes.push_back(10);
    check(!strict.handle(bytes), "a later option that runs past the datagram");
    check(!ask(strict, {.type = MessageType::offer, .from = client(1)}),
          "a server's own message type");
    check(join(strict, client(1)) == pool(53),
          "and none of them took an address");

    std::printf("\n");
    if (errors == 0) {
        std::printf("dhcp server: ALL PASS\n");
        return 0;
    }
    std::printf("%d FAILURE(S)\n", errors);
    return 1;
}
