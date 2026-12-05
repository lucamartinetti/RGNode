// Announce rate limiting (RETICULUM_BEHAVIOUR.md §13). A destination that
// announces too often keeps its path fresh, but after the grace the node
// stops passing its announces on. Before, the rate check was a stub and every
// fresh announce went to every interface: a LAN device announcing once a
// minute reached the backbone once a minute through the node.
#include "harness.h"
#include <Cryptography/Random.h>
#include <set>

using RNS::Bytes;

static Bytes path_request(const Bytes& destination_hash) {
    return host::plain_raw("rnstransport", "path.request", destination_hash + RNS::Cryptography::random(16));
}

// Distinct announces (an announce goes out more than once: its first send
// and a retry carry the same data).
struct Seen {
    int announces = 0;       // passed on as announces
    int path_responses = 0;  // answers to a path request
};

// What the node sent on port for destination_hash since from.
static Seen seen(const host::Port& port, const Bytes& destination_hash, size_t from = 0) {
    Seen s;
    std::set<Bytes> announces, responses;
    for (size_t i = from; i < port.sent.size(); i++) {
        RNS::Packet p(RNS::Destination(RNS::Type::NONE), port.sent[i]);
        if (!p.unpack()) continue;
        if (p.packet_type() != RNS::Type::Packet::ANNOUNCE || p.destination_hash() != destination_hash) continue;
        if (p.context() == RNS::Type::Packet::PATH_RESPONSE) responses.insert(p.data());
        else announces.insert(p.data());
    }
    s.announces = (int)announces.size();
    s.path_responses = (int)responses.size();
    return s;
}

static void chatty_destination_is_limited(host::Port& lora, host::Port& wan, host::Node& node) {
    RNS::Identity identity;
    RNS::Destination dest({RNS::Type::NONE});
    // Once a minute for 20 minutes.
    for (int i = 0; i < 20; i++) {
        lora.receive(host::announce_raw(identity, "test", "chatty", &dest));
        node.run_for(60, 1);
    }
    Seen s = seen(wan, dest.hash());
    CHECK(s.announces == 6, "passed on to the backbone for the grace, then no more");
    if (s.announces != 6) std::fprintf(stderr, "  %d passed on\n", s.announces);
    CHECK(RNS::Transport::announces_rate_blocked() == 14, "the rest are counted as blocked");
    CHECK(RNS::Transport::has_path(dest.hash()), "the path stays known");

    // A path request is still answered, from the path the limited
    // announces kept fresh.
    size_t before = wan.sent.size();
    wan.receive(path_request(dest.hash()));
    node.run_for(10, 0.5);
    CHECK(seen(wan, dest.hash(), before).path_responses == 1, "a path request is still answered");

    // Once an hour has passed since the last one passed on, one goes again.
    node.run_for(60 * 60, 10);
    before = wan.sent.size();
    lora.receive(host::announce_raw(identity, "test", "chatty", &dest));
    node.run_for(30, 1);
    Seen after = seen(wan, dest.hash(), before);
    CHECK(after.announces == 1, "after the block, the next announce is passed on");
    if (after.announces != 1) std::fprintf(stderr, "  %d passed on, %zu frames sent\n", after.announces, wan.sent.size() - before);
}

static void quiet_destination_is_not_limited(host::Port& lora, host::Port& wan, host::Node& node) {
    uint32_t blocked_before = RNS::Transport::announces_rate_blocked();

    RNS::Identity identity;
    RNS::Destination dest({RNS::Type::NONE});
    for (int i = 0; i < 8; i++) {
        lora.receive(host::announce_raw(identity, "test", "quiet", &dest));
        node.run_for(60 * 60, 10);
    }
    CHECK(seen(wan, dest.hash()).announces == 8, "announcing once an hour, every announce is passed on");
    CHECK(RNS::Transport::announces_rate_blocked() == blocked_before, "and none is blocked");
}

int main() {
    host::Node node;
    auto& lora = node.add("lora");
    auto& wan = node.add("wan", true);
    node.start();
    chatty_destination_is_limited(lora, wan, node);
    quiet_destination_is_not_limited(lora, wan, node);
    return host::report("test_announce_rate");
}
