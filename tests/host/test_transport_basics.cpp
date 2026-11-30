// The harness itself: a node starts, learns a path from an announce heard on
// the LAN side, and keeps the firewall's whitelist.
#include "harness.h"

int main() {
    host::Node node;
    auto& lora = node.add("lora");
    node.add("wan", true);
    node.start();

    RNS::Identity peer;
    RNS::Destination dest({RNS::Type::NONE});
    RNS::Bytes raw = host::announce_raw(peer, "test", "basics", &dest);
    lora.receive(raw);
    CHECK(RNS::Transport::has_path(dest.hash()), "an announce heard on LoRa gives a path");
    CHECK(RNS::Transport::hops_to(dest.hash()) == 1, "one hop away");

    // A corrupted copy (one signature byte flipped) is not taken.
    RNS::Identity other;
    RNS::Destination dest2({RNS::Type::NONE});
    RNS::Bytes bad = host::announce_raw(other, "test", "basics", &dest2);
    uint8_t* p = (uint8_t*)bad.data();
    p[bad.size() - 1] ^= 0x01;
    lora.receive(bad);
    CHECK(!RNS::Transport::has_path(dest2.hash()), "an announce with a bad signature gives no path");

    node.jobs();
    return host::report("test_transport_basics");
}
