// The distance limit (RETICULUM_BEHAVIOUR.md §10): an announce from farther
// than path_table_max_hops(), heard on a LAN interface, is not taken unless
// its destination has a route already or a path request waits for it. A
// backbone's announces are not limited.
#include "harness.h"
#include <Cryptography/Random.h>

#include <algorithm>

using RNS::Bytes;

static Bytes announce(RNS::Identity& identity, const char* aspect, uint8_t hops, RNS::Destination* out = nullptr) {
    Bytes raw = host::announce_raw(identity, "test", aspect, out);
    return host::with_byte(raw, 1, (uint8_t)(hops - 1));
}

static Bytes path_request(const Bytes& destination_hash) {
    return host::plain_raw("rnstransport", "path.request", destination_hash + RNS::Cryptography::random(16));
}

// Whether any packet the port sent carries this destination hash.
static bool sent_about(const std::vector<Bytes>& sent, const Bytes& hash) {
    for (const auto& raw : sent) {
        if (std::search(raw.data(), raw.data() + raw.size(), hash.data(), hash.data() + hash.size()) != raw.data() + raw.size()) {
            return true;
        }
    }
    return false;
}

static double heard(const Bytes& destination_hash) {
    const RNS::Transport::PathEntry* best = RNS::Transport::select_path(destination_hash);
    return best ? best->timestamp : 0;
}

int main() {
    host::Node node;
    auto& lora = node.add("lora");
    auto& wan = node.add("wan", true);
    node.start();
    RNS::Transport::path_table_max_hops(4);

    // ── Up to the limit: taken ────────────────────────────────────────────
    RNS::Identity near_identity;
    RNS::Destination near({RNS::Type::NONE});
    lora.receive(announce(near_identity, "near", 4, &near));
    CHECK(RNS::Transport::has_path(near.hash()), "4 hops: taken");

    // ── Beyond it: nothing kept ───────────────────────────────────────────
    RNS::Identity far_identity;
    RNS::Destination far({RNS::Type::NONE});
    lora.receive(announce(far_identity, "far", 5, &far));
    node.run_for(30);
    CHECK(!RNS::Transport::has_path(far.hash()), "5 hops: not taken");
    CHECK(!RNS::Identity::recall(far.hash()), "its identity is not remembered");
    CHECK(!sent_about(wan.sent, far.hash()) && !sent_about(lora.sent, far.hash()), "nor is it sent on");
    CHECK(sent_about(wan.sent, near.hash()), "the one within the limit is");
    CHECK(RNS::Transport::far_announces_refused() == 1, "counted");
    // Nor is it whitelisted: from the backbone, a packet for it is blocked by
    // the firewall, and a packet for the one within the limit is not.
    auto packet_to = [](RNS::Identity& identity, const char* aspect) {
        RNS::Destination out(identity, RNS::Type::Destination::OUT, RNS::Type::Destination::SINGLE, "test", aspect);
        RNS::Transport::deregister_destination(out);
        RNS::Packet packet(out, Bytes("hello"));
        packet.pack();
        return packet.raw();
    };
    uint32_t blocked = RNS::Transport::firewall_blocked_count();
    wan.receive(packet_to(far_identity, "far"));
    CHECK(RNS::Transport::firewall_blocked_count() == blocked + 1, "nor whitelisted: a backbone packet for it is blocked");
    blocked = RNS::Transport::firewall_blocked_count();
    wan.receive(packet_to(near_identity, "near"));
    CHECK(RNS::Transport::firewall_blocked_count() == blocked, "a backbone packet for the one within the limit is let through");

    // ── Asked for through this node: taken ────────────────────────────────
    // A phone on the LAN side asks; the answer comes from 6 hops away.
    RNS::Identity asked_identity;
    RNS::Destination asked({RNS::Type::NONE});
    Bytes asked_announce = announce(asked_identity, "asked", 6, &asked);
    lora.receive(path_request(asked.hash()));
    node.run_for(1);
    lora.receive(asked_announce);
    CHECK(RNS::Transport::has_path(asked.hash()), "a destination a path request waits for: taken from 6 hops");

    // ── Asked for by the node itself: taken, and kept fresh ───────────────
    RNS::Identity own_identity;
    RNS::Destination own({RNS::Type::NONE});
    Bytes own_announce = announce(own_identity, "own", 7, &own);
    RNS::Transport::request_path(own.hash());
    node.run_for(1);
    lora.receive(own_announce);
    CHECK(RNS::Transport::has_path(own.hash()), "the node's own path request: taken from 7 hops");
    double first = heard(own.hash());
    // Long after the request has gone, its next announce still refreshes
    // the route: the destination has one.
    node.run_for(RNS::Type::Transport::PATH_REQUEST_TIMEOUT + 60, 5);
    lora.receive(announce(own_identity, "own", 7));
    CHECK(heard(own.hash()) > first, "a destination with a route: its next announce is taken");
    CHECK(RNS::Transport::far_announces_refused() == 1, "none of these counted as refused");

    // ── A backbone's announces are not limited ────────────────────────────
    RNS::Identity wan_identity;
    RNS::Destination remote({RNS::Type::NONE});
    Bytes remote_announce = announce(wan_identity, "remote", 8, &remote);
    RNS::Transport::firewall_mention(remote.hash());
    wan.receive(remote_announce);
    CHECK(RNS::Transport::has_path(remote.hash()), "from the backbone, 8 hops: taken");

    // ── No limit by default ───────────────────────────────────────────────
    RNS::Transport::path_table_max_hops(RNS::Type::Transport::PATHFINDER_M);
    RNS::Identity distant_identity;
    RNS::Destination distant({RNS::Type::NONE});
    lora.receive(announce(distant_identity, "distant", 9, &distant));
    CHECK(RNS::Transport::has_path(distant.hash()), "without a limit, 9 hops: taken");

    return host::report("test_path_hops");
}
