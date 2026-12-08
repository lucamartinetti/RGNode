// A path request is answered or passed on once per tag: its copies, passed on
// by neighbours under their own transport id, are recognised by the tag. The
// node remembers a few dozen tags. When the list was full it let go of the
// lowest in the set's order, not the oldest, so a request just answered
// could be forgotten at once and answered again when a copy came back (upstream
// microReticulum ae5b221). As in Reticulum, a full list now becomes the
// previous generation, and both are checked.
#include "harness.h"
#include <Cryptography/Random.h>

#include <algorithm>

using RNS::Bytes;

static Bytes path_request(const Bytes& destination_hash, const Bytes& tag, const Bytes& transport_id = Bytes()) {
    return host::plain_raw("rnstransport", "path.request", destination_hash + transport_id + tag);
}

// The path responses (announces) for this destination the port sent.
static size_t responses_for(const std::vector<Bytes>& sent, const Bytes& hash) {
    return std::count_if(sent.begin(), sent.end(), [&](const Bytes& raw) {
        RNS::Packet packet(RNS::Destination(RNS::Type::NONE), raw);
        return packet.unpack() && packet.packet_type() == RNS::Type::Packet::ANNOUNCE && packet.destination_hash() == hash;
    });
}

int main() {
    host::Node node;
    auto& lora = node.add("lora");
    node.add("wan", true);
    node.start();

    // A destination the node knows, whose hash sorts low: its request's tag
    // is the lowest in the list below.
    RNS::Identity identity;
    RNS::Destination known({RNS::Type::NONE});
    Bytes announce;
    do {
        identity = RNS::Identity();
        announce = host::announce_raw(identity, "test", "tags", &known);
    } while (known.hash().data()[0] >= 0x10);
    lora.receive(announce);
    CHECK(RNS::Transport::has_path(known.hash()), "a destination a hop away");
    node.run_for(20, 1.0);

    // A device asks for it: answered.
    const Bytes tag = RNS::Cryptography::random(16);
    size_t before = responses_for(lora.sent, known.hash());
    lora.receive(path_request(known.hash(), tag));
    node.run_for(20, 1.0);
    const size_t answers = responses_for(lora.sent, known.hash()) - before;
    CHECK(answers > 0, "the request is answered");

    // Requests for more destinations than the list holds.
    for (int i = 0; i < 40; i++) {
        Bytes unknown = RNS::Cryptography::random(16);
        unknown = host::with_byte(unknown, 0, 0xF0);
        lora.receive(path_request(unknown, RNS::Cryptography::random(16)));
    }
    node.run_for(2, 1.0);

    // A neighbour passes the first request on: the same tag, its own
    // transport id. The node has answered it already.
    before = responses_for(lora.sent, known.hash());
    lora.receive(path_request(known.hash(), tag, RNS::Cryptography::random(16)));
    node.run_for(20, 1.0);
    CHECK(responses_for(lora.sent, known.hash()) == before, "its copy is not answered again");

    // A new request (a new tag) still is.
    lora.receive(path_request(known.hash(), RNS::Cryptography::random(16)));
    node.run_for(20, 1.0);
    CHECK(responses_for(lora.sent, known.hash()) > before, "a new request is");

    return host::report("test_pr_tags");
}
