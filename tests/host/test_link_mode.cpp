// The link mode in a link request is three bits from the wire. An unknown
// mode threw a pointer (throw new) past every catch when the request was for
// one of the node's destinations, and a runtime_error with no catch when the
// node relayed it and had to re-encode its MTU. Both ended in terminate().
#include "harness.h"
#include <Cryptography/Random.h>

using RNS::Bytes;

static Bytes signalling(uint32_t mtu, uint8_t mode) {
    uint8_t b[3] = {(uint8_t)(((mode << 5) & 0xE0) | ((mtu >> 16) & 0x1F)), (uint8_t)(mtu >> 8), (uint8_t)mtu};
    return Bytes(b, 3);
}

static Bytes link_request(const RNS::Destination& to, uint32_t mtu, uint8_t mode, bool via_transport) {
    Bytes data = RNS::Cryptography::random(64) + signalling(mtu, mode);
    RNS::Packet packet(to, data, RNS::Type::Packet::LINKREQUEST);
    packet.pack();
    Bytes raw = packet.raw();
    if (!via_transport) return raw;
    // Addressed to this node as the next hop (header type 2, transport): the
    // library's pack() leaves the data out of such packets, so build it here.
    uint8_t head[2] = {(uint8_t)(raw[0] | 0x40 | 0x10), raw[1]};
    return Bytes(head, 2) + RNS::Transport::identity().hash() + raw.mid(2);
}

int main() {
    host::Node node;
    auto& lora = node.add("lora");
    auto& wan = node.add("wan", true);
    node.start();

    // A destination on this node that accepts links.
    RNS::Identity own_identity;
    RNS::Destination own(own_identity, RNS::Type::Destination::IN, RNS::Type::Destination::SINGLE, "test", "own");
    own.accepts_links(true);
    RNS::Destination own_out(own_identity, RNS::Type::Destination::OUT, RNS::Type::Destination::SINGLE, "test", "own");

    for (uint8_t mode = 0; mode < 8; mode++) {
        lora.receive(link_request(own_out, 500, mode, false));
    }
    CHECK(true, "requests for a local destination with every mode: no crash");

    // A remote destination behind LoRa; requests for it arrive from the WAN
    // asking for a larger MTU than LoRa carries, so the node re-encodes it.
    RNS::Identity remote_identity;
    RNS::Destination remote({RNS::Type::NONE});
    lora.receive(host::announce_raw(remote_identity, "test", "remote", &remote));
    CHECK(RNS::Transport::has_path(remote.hash()), "path to the remote destination");
    RNS::Destination remote_out(remote_identity, RNS::Type::Destination::OUT, RNS::Type::Destination::SINGLE, "test", "remote");

    size_t before = lora.sent.size();
    wan.receive(link_request(remote_out, 1000, 1, true));        // AES-256-CBC: relayed, clamped
    CHECK(lora.sent.size() == before + 1, "a request with the enabled mode is relayed");
    if (lora.sent.size() == before + 1) {
        const Bytes& out = lora.sent.back();
        uint32_t mtu = ((out[out.size() - 3] & 0x1F) << 16) | (out[out.size() - 2] << 8) | out[out.size() - 1];
        CHECK(mtu == 508, "its MTU clamped to what LoRa carries");
    }
    before = lora.sent.size();
    for (uint8_t mode = 2; mode < 8; mode++) {
        wan.receive(link_request(remote_out, 1000 + mode, mode, true));
    }
    CHECK(lora.sent.size() == before, "requests with modes that are not enabled are dropped, not relayed");

    node.jobs();
    return host::report("test_link_mode");
}
