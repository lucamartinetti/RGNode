// A gateway passes on the relay's copy of a packet that it also heard on its
// way to the relay.
//
// test_other_relay_copy.cpp has the node at the end of the path. This is the
// node in the middle: a far node answers through a relay, and the gateway
// behind the relay is in earshot of the far node too. It hears the packet
// twice: addressed to the relay, and then from the relay, addressed to the
// gateway itself, with the same hash. The first copy is not the gateway's to
// pass on. When its hash went into the duplicate filter all the same, the
// relay's copy was dropped as seen before, and nothing the far node sent
// through the relay got past the gateway (RETICULUM_BEHAVIOUR.md §3).
#include "harness.h"
#include <Cryptography/Random.h>

using RNS::Bytes;

// A data packet for a destination, in transport: addressed to `next_hop`,
// with the hops it has come when it is sent.
static Bytes in_transport(const Bytes& destination_hash, const Bytes& next_hop, const Bytes& body, uint8_t hops) {
    uint8_t head[2] = {0x40 | 0x10, hops};   // HEADER_2, TRANSPORT, SINGLE, DATA
    return Bytes(head, 2) + next_hop + destination_hash + Bytes("\x00", 1) + body;
}

// How many data packets for a destination went out of a port from `from` on.
static size_t passed_on(const host::Port& port, size_t from, const Bytes& destination_hash) {
    size_t found = 0;
    for (size_t i = from; i < port.sent.size(); i++) {
        const Bytes& raw = port.sent[i];
        const bool through = ((raw.data()[0] >> 6) & 0x01) == 1;
        if ((raw.data()[0] & 0x03) == 0 && raw.mid(through ? 18 : 2, 16) == destination_hash) found++;
    }
    return found;
}

int main() {
    host::Node node;
    auto& lora = node.add("lora");
    auto& lan = node.add("lan");
    node.add("wan", true);
    node.start();

    // Somebody on the gateway's LAN side, one hop away.
    RNS::Identity identity;
    RNS::Destination dest({RNS::Type::NONE});
    lan.receive(host::announce_raw(identity, "test", "behind", &dest));
    node.run_for(1);
    CHECK(RNS::Transport::has_path(dest.hash()), "the gateway knows the way to an address on its LAN side");

    const Bytes relay = RNS::Cryptography::random(16);
    const Bytes body = RNS::Cryptography::random(48);
    const size_t before = lan.sent.size();

    // The far node sends to the relay; the gateway hears it.
    lora.receive(in_transport(dest.hash(), relay, body, 0));
    node.run_for(1);
    CHECK(passed_on(lan, before, dest.hash()) == 0, "a packet on its way to another relay is not passed on");

    // The relay sends it on to the gateway, its next hop.
    lora.receive(in_transport(dest.hash(), RNS::Transport::identity().hash(), body, 1));
    node.run_for(1);
    CHECK(passed_on(lan, before, dest.hash()) == 1, "the relay's copy, addressed to the gateway, is passed on");

    // And once only.
    lora.receive(in_transport(dest.hash(), RNS::Transport::identity().hash(), body, 1));
    node.run_for(1);
    CHECK(passed_on(lan, before, dest.hash()) == 1, "a second copy from the relay is a duplicate");

    return host::report("test_other_relay_transit");
}
