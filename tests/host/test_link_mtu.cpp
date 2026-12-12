// The link MTU, for a link that ends at the node, as Reticulum has it
// (Transport.inbound, Link.prove). The MTU a link request asks for is held to
// what the interface it came on carries (one that does not set its MTU:
// 500 bytes), and the link's proof confirms it: three signalling bytes,
// signed with the rest. The node accepted the MTU asked for, whatever its
// interface carried, and sent a proof without the bytes, so the peer took
// 500 bytes while the node used the larger MTU (upstream microReticulum
// 5864a3c, c6ad560).
//
//
// And a request that asks for less than Reticulum's own 500 bytes, which no
// Reticulum sends: the node worked out a negative MDU in an unsigned
// (undefined, and 65,000 bytes or so in practice). Reticulum fails such a
// request when the link's proof does not fit; the node drops it. Found by
// tests/fuzz once the node's LXMF address took links (LXMF_LINKS.md).
#include "harness.h"
#include <Cryptography/Random.h>

using RNS::Bytes;

static Bytes signalling(uint32_t mtu, uint8_t mode) {
    uint8_t b[3] = {(uint8_t)(((mode << 5) & 0xE0) | ((mtu >> 16) & 0x1F)), (uint8_t)(mtu >> 8), (uint8_t)mtu};
    return Bytes(b, 3);
}

static Bytes link_request(const RNS::Destination& to, const Bytes& signalling_bytes) {
    RNS::Packet packet(to, RNS::Cryptography::random(64) + signalling_bytes, RNS::Type::Packet::LINKREQUEST);
    packet.pack();
    return packet.raw();
}

static Bytes link_id_of(const Bytes& request_raw) {
    RNS::Packet packet(RNS::Destination(RNS::Type::NONE), request_raw);
    packet.unpack();
    return RNS::Link::link_id_from_lr_packet(packet);
}

// The data of the link proof for link_id among the frames sent, if any.
static Bytes proof_data(const std::vector<Bytes>& sent, const Bytes& link_id) {
    for (const auto& raw : sent) {
        RNS::Packet packet(RNS::Destination(RNS::Type::NONE), raw);
        if (packet.unpack() && packet.packet_type() == RNS::Type::Packet::PROOF
            && packet.context() == RNS::Type::Packet::LRPROOF && packet.destination_hash() == link_id) {
            return packet.data();
        }
    }
    return {};
}

static uint32_t mtu_of(const Bytes& proof) {
    return ((proof[proof.size() - 3] & 0x1F) << 16) | (proof[proof.size() - 2] << 8) | proof[proof.size() - 1];
}

// Whether the proof is signed by the destination over the link id, the
// proof's key, the destination's signing key and the signalling bytes.
static bool signed_by(const RNS::Identity& identity, const Bytes& link_id, const Bytes& proof) {
    const Bytes signature = proof.left(64);
    const Bytes signed_data = link_id + proof.mid(64, 32) + identity.get_public_key().mid(32, 32) + proof.mid(96);
    return identity.validate(signature, signed_data);
}

int main() {
    host::Node node;
    auto& lora = node.add("lora");      // 508 bytes, fixed
    node.add("wan", true);
    // A LAN-side interface that carries 1064 bytes (as the TCP one does).
    auto* lan_impl = new host::FakeInterface("lan", 10000000, 1064);
    node.ports.push_back(std::unique_ptr<host::Port>(new host::Port{lan_impl, RNS::Interface(lan_impl), lan_impl->sent, lan_impl->sent_far}));
    host::Port& lan = *node.ports.back();
    RNS::Transport::register_interface(lan.iface);
    RNS::Transport::register_local_client_interface(lan.iface);
    node.start();

    RNS::Identity identity;
    RNS::Destination open(identity, RNS::Type::Destination::IN, RNS::Type::Destination::SINGLE, "test", "mtu");
    RNS::Destination open_out(identity, RNS::Type::Destination::OUT, RNS::Type::Destination::SINGLE, "test", "mtu");

    // Asking for 8192 bytes on an interface that carries 1064: held to 1064.
    Bytes request = link_request(open_out, signalling(8192, 1));
    lan.receive(request);
    Bytes proof = proof_data(lan.sent, link_id_of(request));
    CHECK(proof.size() == 64 + 32 + 3, "the proof carries the signalling bytes");
    if (proof.size() == 99) {
        CHECK(mtu_of(proof) == 1064, "the MTU held to what the interface carries");
        CHECK(signed_by(identity, link_id_of(request), proof), "signed with the rest");
    }
    bool found = false;
    for (const auto& link : RNS::Transport::get_active_links()) {
        if (link.link_id() == link_id_of(request)) {
            found = true;
            CHECK(link.mtu() == 1064, "and the link uses it");
        }
    }
    CHECK(found, "the link is kept");

    // Over LoRa, asking for 500: confirmed as asked.
    request = link_request(open_out, signalling(500, 1));
    lora.receive(request);
    proof = proof_data(lora.sent, link_id_of(request));
    CHECK(proof.size() == 99 && mtu_of(proof) == 500, "500 bytes over LoRa, confirmed");

    // A request without MTU signalling: the proof confirms Reticulum's 500.
    request = link_request(open_out, Bytes());
    lora.receive(request);
    proof = proof_data(lora.sent, link_id_of(request));
    CHECK(proof.size() == 99 && mtu_of(proof) == 500, "no MTU asked: 500 confirmed");
    CHECK(proof.size() == 99 && signed_by(identity, link_id_of(request), proof), "signed");

    // Asking for less than Reticulum's MTU: no link, no proof.
    for (uint32_t mtu : {1u, 8u, 49u, 499u}) {
        request = link_request(open_out, signalling(mtu, 1));
        const size_t links_before = RNS::Transport::get_active_links().size();
        lora.receive(request);
        CHECK(proof_data(lora.sent, link_id_of(request)).size() == 0
              && RNS::Transport::get_active_links().size() == links_before, "an MTU below Reticulum's: no proof, no link");
    }

    return host::report("test_link_mtu");
}
