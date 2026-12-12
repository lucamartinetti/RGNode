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

// Announces of `hash` sent on the port, of any kind.
static size_t any_announce(const host::Port& port, const Bytes& hash) {
    size_t matches = 0;
    for (const Bytes& raw : port.sent) {
        RNS::Packet packet(RNS::Destination(RNS::Type::NONE), raw);
        if (packet.unpack() && packet.packet_type() == RNS::Type::Packet::ANNOUNCE && packet.destination_hash() == hash) ++matches;
    }
    return matches;
}

// Moves the clock to just after the start of a second, so that what follows
// at once is in that second.
static void start_of_a_second(host::Node& node) {
    node.advance(1.05 - (RNS::Utilities::OS::time() - (double)(uint64_t)RNS::Utilities::OS::time()));
}

int main() {
    host::Node node;
    auto& local = node.add("local");
    auto& backbone = node.add("backbone", true);
    auto& lora = node.add("lora");
    lora.impl->announce_cap(0.02f);
    node.start();
    RNS::Transport::stamp_announces(false);

    // An advertisement this node made before (say, before a restart), as a
    // neighbour still holds it.
    RNS::Identity own = RNS::Transport::identity();
    const Bytes earlier = host::announce_raw(own, "rnstransport", "discovery.interface", nullptr,
                                             host::hex("008204a34f6c6409ce33d3e608"));

    DiscoveryDestination discovery;
    const Bytes hash = discovery.hash();
    discovery.start();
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

    // The earlier advertisement, repeated by a LoRa neighbour while the node
    // says nothing: the address is the node's own, so it is not taken in as a
    // path, and no request is answered with it.
    node.advance(2);
    local.receive(earlier);
    node.run_for(3);
    CHECK(!RNS::Transport::has_path(hash), "the node's own earlier advertisement is not taken in as a path");
    backbone.sent.clear();
    backbone.receive(host::plain_raw("rnstransport", "path.request", hash + RNS::Cryptography::random(16)));
    node.run_for(3);
    CHECK(any_announce(backbone, hash) == 0, "nor served to a path request");

    node.advance(2);
    start_of_a_second(node);
    discovery.publish(first);
    CHECK(request(local, first) == 1, "republishing restores the same discovery address");

    // An advertisement in the second of a path response is put off 2.5 s. One
    // withdrawn meanwhile is not sent after all.
    local.sent.clear();
    backbone.sent.clear();
    discovery.publish(second);
    CHECK(any_announce(backbone, hash) == 0, "an advertisement in the second of a response is put off");
    discovery.withdraw();
    node.run_for(4);
    CHECK(any_announce(backbone, hash) == 0 && any_announce(local, hash) == 0,
          "a withdrawn advertisement that was put off is not sent");
    CHECK(request(local, {}) == 0, "and no request is answered");

    // Put off and not withdrawn, it goes out with the bytes that are current
    // when it goes: here a third advertisement's, published while it waited.
    node.advance(5);
    start_of_a_second(node);
    discovery.publish(first);
    CHECK(request(local, first) == 1, "answers again once published");
    backbone.sent.clear();
    discovery.publish(second);
    CHECK(any_announce(backbone, hash) == 0, "an advertisement in the second of a response is put off again");
    const Bytes third = host::hex("008204a54e6f64653309ce33cbe54d");
    discovery.publish(third);
    CHECK(any_announce(backbone, hash) == 0, "and so is one published while it waits");
    node.run_for(4);
    CHECK(check_announces(backbone, hash, RNS::Type::Packet::CONTEXT_NONE, third) == 1,
          "an advertisement put off is sent once, with the current bytes");

    // The answer is the whole advertisement. On a slow interface with an
    // announce cap (LoRa on the board) it is kept to the cap: one goes, the
    // next not before its airtime over the cap's share has passed. Here that
    // is 182 bytes at 5 kbps, 0.29 s, over 2%: 14.6 s. Interfaces without a
    // cap go on answering.
    node.advance(5);
    CHECK(request(lora, third) == 1, "a slow interface gets its answer");
    CHECK(request(lora, third) == 0, "and no second one while its announce cap is in force");
    CHECK(request(local, third) == 1, "an interface without a cap answers meanwhile");
    CHECK(request(backbone, third) == 1, "and so does a backbone");
    node.advance(10);
    CHECK(request(lora, third) == 0, "10 s later the cap is still in force");
    node.advance(10);
    CHECK(request(lora, third) == 1, "20 s later its time has come, and the slow interface gets an answer again");
    return host::report("test_discovery_path_response");
}
