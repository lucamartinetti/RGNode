// A cache request names a packet the node holds (an announce it cached).
// Replaying it must not run it through Transport without an interface: the
// firewall check asserted on the empty interface and the node rebooted.
#include "harness.h"

static RNS::Bytes cache_request(const RNS::Bytes& packet_hash) {
    return host::plain_raw("test", "cache", packet_hash, RNS::Type::Packet::CACHE_REQUEST);
}

int main() {
    host::Node node;
    auto& lora = node.add("lora");
    auto& wan = node.add("wan", true);
    node.start();

    RNS::Identity peer;
    RNS::Destination dest({RNS::Type::NONE});
    RNS::Bytes raw = host::announce_raw(peer, "test", "cached", &dest);
    lora.receive(raw);
    CHECK(RNS::Transport::has_path(dest.hash()), "announce learnt");

    RNS::Packet announce(RNS::Destination(RNS::Type::NONE), raw);
    announce.unpack();
    RNS::Bytes request = cache_request(announce.get_hash());

    // From either side, repeatedly: the node survives and keeps working.
    for (int i = 0; i < 3; i++) {
        lora.receive(request);
        wan.receive(request);
    }
    CHECK(RNS::Transport::has_path(dest.hash()), "path still there after cache requests");

    // A request for a packet the node does not hold is ignored.
    lora.receive(cache_request(RNS::Bytes(std::string(32, 'x'))));

    node.jobs();
    return host::report("test_cache_request");
}
