// A gateway passes on a link's proof only when it comes the link's own way.
//
// The gateway relays a link request towards a far node, two hops off through
// a relay. On LoRa it may hear the far node's proof twice: straight from the
// far node, one hop, and then from the relay, two hops, which is the way the
// request went and the way everything on the link will go. The first copy
// was passed on with its hop count. The side that asked for the link then
// took the link to be a hop shorter than it is and dropped all that came
// through the relay as off by one, while the gateway itself, which still
// counted two hops, dropped what it heard straight from the far node: the
// link came up and carried nothing (RETICULUM_BEHAVIOUR.md §3).
#include "harness.h"
#include <Cryptography/Random.h>

using RNS::Bytes;

// An announce as a relay sends it on: in transport, with the hops it has come.
static Bytes relayed(const Bytes& announce, const Bytes& transport_id, uint8_t hops) {
    Bytes raw;
    raw << (uint8_t)(0x40 | 0x10 | (announce.data()[0] & 0x0F)) << hops << transport_id << announce.mid(2);
    return raw;
}

// A link request for `to`, addressed to this node as its next hop.
static Bytes link_request_via_node(const RNS::Destination& to, Bytes* link_id) {
    uint8_t sig[3] = {0x20, 0x01, 0xF4};   // AES-256-CBC, MTU 500
    RNS::Packet packet(to, RNS::Cryptography::random(64) + Bytes(sig, 3), RNS::Type::Packet::LINKREQUEST);
    packet.pack();
    *link_id = RNS::Link::link_id_from_lr_packet(packet);
    Bytes raw = packet.raw();
    uint8_t head[2] = {(uint8_t)(raw[0] | 0x40 | 0x10), raw[1]};
    return Bytes(head, 2) + RNS::Transport::identity().hash() + raw.mid(2);
}

// The far node's proof of the link request, with the hops it has come when it is sent.
static Bytes link_proof(const Bytes& link_id, const RNS::Identity& far, uint8_t hops) {
    static const Bytes pub = RNS::Cryptography::random(32);
    uint8_t sig[3] = {0x20, 0x01, 0xF4};
    const Bytes signalling(sig, 3);
    const Bytes signed_data = link_id + pub + far.get_public_key().mid(32, 32) + signalling;
    uint8_t head[2] = {0x0F, hops};   // header 1, LINK, PROOF
    return Bytes(head, 2) + link_id + Bytes("\xFF", 1) + far.sign(signed_data) + pub + signalling;
}

// A packet of data on the link, with the hops it has come when it is sent.
static Bytes link_data(const Bytes& link_id, uint8_t hops) {
    uint8_t head[2] = {0x0C, hops};   // header 1, LINK, DATA
    return Bytes(head, 2) + link_id + Bytes("\x00", 1) + RNS::Cryptography::random(48);
}

// How many packets of this type for the link went out of a port from `from` on, and the hops of the last.
static size_t passed_on(const host::Port& port, size_t from, const Bytes& link_id, uint8_t type, int* hops = nullptr) {
    size_t found = 0;
    for (size_t i = from; i < port.sent.size(); i++) {
        const Bytes& raw = port.sent[i];
        if ((raw.data()[0] & 0x03) == type && ((raw.data()[0] >> 6) & 0x01) == 0 && raw.mid(2, 16) == link_id) {
            found++;
            if (hops) *hops = raw.data()[1];
        }
    }
    return found;
}

int main() {
    host::Node node;
    auto& lora = node.add("lora");
    auto& lan = node.add("lan");
    node.add("wan", true);
    node.start();

    // The far node, known through a relay: two hops.
    RNS::Identity far_id;
    RNS::Destination far({RNS::Type::NONE});
    const Bytes relay = RNS::Cryptography::random(16);
    lora.receive(relayed(host::announce_raw(far_id, "test", "far", &far), relay, 1));
    node.run_for(1);
    CHECK(RNS::Transport::has_path(far.hash()) && RNS::Transport::hops_to(far.hash()) == 2, "the far node is two hops off, through the relay");
    RNS::Destination far_out(far_id, RNS::Type::Destination::OUT, RNS::Type::Destination::SINGLE, "test", "far");

    // Somebody on the LAN side asks for a link to it.
    Bytes link_id;
    size_t before = lora.sent.size();
    lan.receive(link_request_via_node(far_out, &link_id));
    node.run_for(1);
    CHECK(lora.sent.size() == before + 1 && RNS::Transport::get_link_table().size() == 1, "the link request is relayed and remembered");

    // The far node's proof, heard straight from it: one hop, and the link's way has two.
    before = lan.sent.size();
    lora.receive(link_proof(link_id, far_id, 0));
    node.run_for(1);
    CHECK(passed_on(lan, before, link_id, 3) == 0, "a proof that did not come the link's way is not passed on");

    // The relay's copy of it: two hops.
    int hops = -1;
    lora.receive(link_proof(link_id, far_id, 1));
    node.run_for(1);
    CHECK(passed_on(lan, before, link_id, 3, &hops) == 1, "the relay's copy of the proof is passed on");
    CHECK(hops == 2, "with the hops of the link's way");

    // What the far node sends on the link is passed on from the relay, and
    // not when heard straight from the far node.
    before = lan.sent.size();
    lora.receive(link_data(link_id, 0));
    node.run_for(1);
    CHECK(passed_on(lan, before, link_id, 0) == 0, "data heard straight from the far node is not passed on");
    lora.receive(link_data(link_id, 1));
    node.run_for(1);
    CHECK(passed_on(lan, before, link_id, 0) == 1, "data that came through the relay is");

    return host::report("test_link_proof_hops");
}
