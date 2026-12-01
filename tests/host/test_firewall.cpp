// The firewall (CORE_PRINCIPLES.md): a WAN packet passes only if an address
// in it is one the LAN side has used, and only then are its addresses
// remembered. A packet's transport id (the relay it is addressed to) also
// counted: a WAN packet naming any known address as its transport id passed,
// and its destination was whitelisted, so that destination's WAN announces
// then reached the path table and LoRa.
#include "harness.h"
#include <Cryptography/Random.h>
#include <cstring>

using RNS::Bytes;

static Bytes path_request(const Bytes& destination_hash) {
    return host::plain_raw("rnstransport", "path.request", destination_hash + RNS::Cryptography::random(16));
}

int main() {
    host::Node node;
    auto& lora = node.add("lora");
    auto& wan = node.add("wan", true);
    node.start();

    // A device on the LAN side.
    RNS::Identity lan_identity;
    RNS::Destination lan_dest({RNS::Type::NONE});
    lora.receive(host::announce_raw(lan_identity, "test", "lan", &lan_dest));
    CHECK(RNS::Transport::has_path(lan_dest.hash()), "LAN destination known");
    node.run_for(2);

    // Unsolicited WAN announces are not taken.
    RNS::Identity q_identity;
    RNS::Destination q({RNS::Type::NONE});
    wan.receive(host::announce_raw(q_identity, "test", "q", &q));
    node.run_for(2);
    CHECK(!RNS::Transport::has_path(q.hash()), "an unsolicited WAN announce gives no path");

    // A destination the LAN asked for is taken from the WAN.
    RNS::Identity s_identity;
    RNS::Destination s(s_identity, RNS::Type::Destination::IN, RNS::Type::Destination::SINGLE, "test", "s");
    RNS::Transport::deregister_destination(s);
    lora.receive(path_request(s.hash()));
    node.run_for(2);
    wan.receive(host::announce_raw(s_identity, "test", "s"));
    node.run_for(2);
    CHECK(RNS::Transport::has_path(s.hash()), "a WAN announce for a destination the LAN asked for gives a path");

    // A WAN packet whose transport id is a known address (the LAN device's)
    // and whose destination is not must not pass, nor whitelist anything.
    RNS::Identity r_identity;
    RNS::Destination r(r_identity, RNS::Type::Destination::IN, RNS::Type::Destination::SINGLE, "test", "r");
    RNS::Transport::deregister_destination(r);
    uint8_t head[2] = {0x40 | 0x10, 0};   // header type 2, transport, SINGLE, DATA
    wan.receive(Bytes(head, 2) + lan_dest.hash() + r.hash() + Bytes("\x00", 1) + RNS::Cryptography::random(40));
    node.run_for(2);
    size_t lora_before = lora.sent.size();
    wan.receive(host::announce_raw(r_identity, "test", "r"));
    node.run_for(10);
    CHECK(!RNS::Transport::has_path(r.hash()), "a known transport id does not open the firewall for its destination");
    bool announced_on_lora = false;
    for (size_t i = lora_before; i < lora.sent.size(); i++) {
        RNS::Packet p(RNS::Destination(RNS::Type::NONE), lora.sent[i]);
        if (p.unpack() && p.packet_type() == RNS::Type::Packet::ANNOUNCE && p.destination_hash() == r.hash()) announced_on_lora = true;
    }
    CHECK(!announced_on_lora, "and its WAN announce does not reach LoRa");

    // The backbone must not be able to push out what the LAN asked for. A
    // WAN announce for a known destination seeded its ratchet hash (read
    // before the signature is checked) into the same list, so forged
    // announces with random ratchets evicted the LAN's entries.
    RNS::Identity t_identity;
    RNS::Destination t(t_identity, RNS::Type::Destination::IN, RNS::Type::Destination::SINGLE, "test", "t");
    RNS::Transport::deregister_destination(t);
    lora.receive(path_request(t.hash()));
    node.run_for(2);
    Bytes s_announce = host::announce_raw(s_identity, "test", "s");
    for (int i = 0; i < 300; i++) {
        Bytes forged(s_announce);
        uint8_t* p = (uint8_t*)forged.data();
        p[0] |= 0x20;                                     // context flag: "has a ratchet"
        Bytes ratchet = RNS::Cryptography::random(32);
        memcpy(p + 2 + 16 + 1 + 84, ratchet.data(), 32);  // header, destination, context
        wan.receive(forged);
        node.advance(0.2);
        if (i % 50 == 0) node.jobs();
    }
    node.run_for(5);
    wan.receive(host::announce_raw(t_identity, "test", "t"));
    node.run_for(2);
    CHECK(RNS::Transport::has_path(t.hash()), "forged WAN announces do not push out a destination the LAN asked for");

    return host::report("test_firewall");
}
