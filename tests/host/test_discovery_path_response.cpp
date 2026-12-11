#include "harness.h"
#include "../../DiscoveryDestination.h"
#include <Cryptography/Random.h>

using RNS::Bytes;

static size_t check_announces(const host::Port& port, const Bytes& hash,
                              RNS::Type::Packet::context_types context, const Bytes& payload) {
    size_t matches = 0;
    for (const Bytes& raw : port.sent) {
        RNS::Packet packet(RNS::Destination(RNS::Type::NONE), raw);
        if (!packet.unpack() || packet.packet_type() != RNS::Type::Packet::ANNOUNCE ||
            packet.context() != context || packet.destination_hash() != hash) continue;
        ++matches;
        CHECK(RNS::Identity::validate_announce(packet), "valid signature and destination");
        CHECK(RNS::Identity::recall_app_data(hash) == payload, "the receiver remembers the full payload");
    }
    return matches;
}

int main() {
    host::Node node;
    auto& local = node.add("local");
    auto& backbone = node.add("backbone", true);
    node.start();
    RNS::Transport::stamp_announces(false);

    DiscoveryDestination discovery;
    const Bytes hash = discovery.hash();
    const auto request = [&](host::Port& port, const Bytes& expected) {
        port.sent.clear();
        port.receive(host::plain_raw("rnstransport", "path.request", hash + RNS::Cryptography::random(16)));
        return check_announces(port, hash, RNS::Type::Packet::PATH_RESPONSE, expected);
    };

    CHECK(request(local, {}) == 0, "no empty response before the first advertisement");
    const Bytes first = host::hex("008204a44e6f646509ce33d3e608");
    const Bytes second = host::hex("008204a54e6f64653209ce33cbe54d");
    for (const Bytes& payload : {first, second}) {
        node.advance(2);
        backbone.sent.clear();
        discovery.publish(payload);
        CHECK(check_announces(backbone, hash, RNS::Type::Packet::CONTEXT_NONE, payload) == 1,
              "periodic announce carries the current bytes");
        CHECK(request(local, payload) == 1, "local path response carries the current bytes");
        CHECK(request(backbone, payload) == 1, "backbone path response carries the current bytes");
    }
    discovery.withdraw();
    CHECK(request(local, {}) == 0, "no stale metadata after settings change");
    node.advance(2);
    discovery.publish(first);
    CHECK(request(local, first) == 1, "republishing restores the same discovery address");
    return host::report("test_discovery_path_response");
}
