// Which of its routes to a destination the node uses
// (RETICULUM_BEHAVIOUR.md §16, "Which route is used").
//
// The node keeps up to three routes to a destination. It chose among them by
// the speed of the link each was heard on over the hops, whatever announce
// each came with. After a neighbour moved away, its route over fewer hops
// stayed the one chosen, for a day after its announce, though the
// destination's newer announces came another way: what the node passed on
// for others went where the destination no longer was. Reticulum keeps one
// path, that of the newest announce it took.
//
// Now the route of the newest announce is used, as in Reticulum, and the
// link's speed over the hops decides only between announces emitted in the
// same second. The others are kept behind it.
//
// An answer that went unacknowledged makes the node keep one route
// (Transport::keep_newest_path(), §9). It kept the route taken last, which
// after a late copy of an older announce was that one's.
#include "harness.h"
#include <Cryptography/Random.h>

using RNS::Bytes;

// An announce as a transport node passes it on: its own address in front,
// and the hops it had come when that node sent it.
static Bytes relayed(const Bytes& announce, const Bytes& transport_id, uint8_t hops) {
    Bytes raw;
    raw << (uint8_t)(0x40 | 0x10 | (announce.data()[0] & 0x0F)) << hops << transport_id << announce.mid(2);
    return raw;
}

static RNS::Packet unpacked(const Bytes& raw) {
    RNS::Packet packet(RNS::Destination(RNS::Type::NONE), raw);
    packet.unpack();
    return packet;
}

// What an announce says, without its header: the same when passed on.
static Bytes payload(const Bytes& raw) { return unpacked(raw).data(); }

// How many times an announce with this payload went out on a port.
static size_t sends(const host::Port& port, const Bytes& announce_payload) {
    size_t found = 0;
    for (const Bytes& raw : port.sent) {
        RNS::Packet packet = unpacked(raw);
        if (packet.packet_type() == RNS::Type::Packet::ANNOUNCE && packet.data() == announce_payload) found++;
    }
    return found;
}

// Two announces of one destination emitted in the same second.
static std::pair<Bytes, Bytes> same_second(RNS::Identity& identity, const char* aspect) {
    for (;;) {
        Bytes a = host::announce_raw(identity, "test", aspect);
        Bytes b = host::announce_raw(identity, "test", aspect);
        if (RNS::Transport::announce_emitted(unpacked(a)) == RNS::Transport::announce_emitted(unpacked(b))) return {a, b};
    }
}

// A data packet for a destination, sent to this node as the next hop.
static Bytes data_via_node(const Bytes& destination_hash, uint8_t sender_hops) {
    uint8_t head[2] = {0x40 | 0x10, (uint8_t)(sender_hops - 1)};
    return Bytes(head, 2) + RNS::Transport::identity().hash() + destination_hash + Bytes("\x00", 1) + RNS::Cryptography::random(40);
}

// The neighbour each data packet for a destination sent on a port from
// `from` on was handed to; empty for one sent straight to it.
static std::vector<Bytes> handed_to(const host::Port& port, size_t from, const Bytes& destination) {
    std::vector<Bytes> found;
    for (size_t i = from; i < port.sent.size(); i++) {
        const Bytes& raw = port.sent[i];
        const bool through = ((raw.data()[0] >> 6) & 0x01) == 1;
        if ((raw.data()[0] & 0x03) == 0 && raw.mid(through ? 18 : 2, 16) == destination) {
            found.push_back(through ? raw.mid(2, 16) : Bytes());
        }
    }
    return found;
}

int main() {
    host::Node node;
    auto& lora = node.add("lora");
    auto& wan = node.add("wan", true);
    node.start();

    const Bytes relay = RNS::Cryptography::random(16);
    const Bytes server = RNS::Cryptography::random(16);

    // ── A neighbour moves away ────────────────────────────────────────────
    // Heard directly, then, moved, through a relay: two hops.
    RNS::Identity moving_identity;
    RNS::Destination moving({RNS::Type::NONE});
    const Bytes before_move = host::announce_raw(moving_identity, "test", "moving", &moving);
    lora.receive(before_move);
    node.run_for(2);
    const Bytes after_move = host::announce_raw(moving_identity, "test", "moving");
    lora.receive(relayed(after_move, relay, 1));
    node.run_for(2);
    CHECK(RNS::Transport::next_hop(moving.hash()) == relay && RNS::Transport::hops_to(moving.hash()) == 2,
          "the newer announce's route is used, though it is a hop longer");
    std::vector<RNS::Transport::PathEntry> routes = RNS::Transport::select_all_paths(moving.hash());
    CHECK(routes.size() == 2 && routes[0].next_hop == relay && routes[1].hops == 1, "the older one is kept behind it");

    // What the backbone hands over for it goes through the relay.
    size_t from = lora.sent.size();
    wan.receive(data_via_node(moving.hash(), 3));
    std::vector<Bytes> out = handed_to(lora, from, moving.hash());
    CHECK(out.size() == 1 && out[0] == relay, "a packet passed on for it goes through the relay, not where it was");

    // ── The link's speed decides within one second ────────────────────────
    // Two announces from the same second: one heard by radio, one on the
    // backbone, both from two hops. The backbone's is used. (Heard by radio
    // first: the firewall lets the backbone's in once the radio side has
    // shown the destination.)
    RNS::Identity both_identity;
    RNS::Destination both({RNS::Type::NONE});
    host::announce_raw(both_identity, "test", "both", &both);
    node.advance(2);
    const auto pair = same_second(both_identity, "both");
    lora.receive(relayed(pair.second, relay, 1));
    wan.receive(relayed(pair.first, server, 1));
    CHECK(RNS::Transport::select_all_paths(both.hash()).size() == 2, "both are taken");
    CHECK(RNS::Transport::next_hop(both.hash()) == server, "between announces of the same second, the faster link wins");

    // A newer announce by radio, a hop longer: it is used, the backbone's
    // older one is not.
    node.advance(2);
    const Bytes newer = host::announce_raw(both_identity, "test", "both");
    lora.receive(relayed(newer, relay, 2));
    CHECK(RNS::Transport::next_hop(both.hash()) == relay && RNS::Transport::hops_to(both.hash()) == 3,
          "a newer announce by radio is used over an older one on the backbone");

    // ── One route kept: the one in use ────────────────────────────────────
    // A late copy of an older announce, taken last, is not the route kept.
    RNS::Identity late_identity;
    RNS::Destination late({RNS::Type::NONE});
    const Bytes late_older = host::announce_raw(late_identity, "test", "late", &late);
    node.advance(2);
    lora.receive(relayed(host::announce_raw(late_identity, "test", "late"), relay, 1));
    lora.receive(late_older);
    RNS::Transport::keep_newest_path(late.hash());
    routes = RNS::Transport::select_all_paths(late.hash());
    CHECK(routes.size() == 1 && routes[0].next_hop == relay, "the newer announce's route is the one kept");

    // Of two from the same second, the one taken last is not the one used:
    // the one used is kept. (An older announce by radio first, from farther
    // away, for the firewall.)
    RNS::Identity tie_identity;
    RNS::Destination tie({RNS::Type::NONE});
    lora.receive(relayed(host::announce_raw(tie_identity, "test", "tie", &tie), relay, 3));
    node.advance(2);
    const auto tied = same_second(tie_identity, "tie");
    wan.receive(relayed(tied.first, server, 1));
    lora.receive(relayed(tied.second, relay, 1));
    const Bytes in_use = RNS::Transport::newest_path_announce(tie.hash());
    CHECK(in_use == unpacked(relayed(tied.first, server, 1)).get_hash(), "the announce of the route in use is the backbone's");
    CHECK(RNS::Transport::keep_newest_path(tie.hash()), "two routes go");
    routes = RNS::Transport::select_all_paths(tie.hash());
    CHECK(routes.size() == 1 && routes[0].next_hop == server, "the one kept is the one in use");

    // ── After a restart ───────────────────────────────────────────────────
    // The routes come back from flash with the time of their announces: the
    // newest is still the one used, and its destination's history comes
    // back too, so a copy of the older announce is still not taken.
    // Twenty other destinations announce first, so that the last blobs
    // heard for any destination (16 of them) no longer hold its announce.
    for (int i = 0; i < 20; i++) {
        RNS::Identity other;
        lora.receive(host::announce_raw(other, "test", "other"));
        node.advance(1);
    }
    node.reticulum.persist_data();
    RNS::Transport::remove_path(moving.hash());
    RNS::Transport::cull_path_table();
    RNS::Transport::read_path_table();
    CHECK(RNS::Transport::select_all_paths(moving.hash()).size() == 2, "both routes are restored");
    CHECK(RNS::Transport::next_hop(moving.hash()) == relay, "the newer announce's route is still the one used");
    node.run_for(2);
    const size_t passed = sends(wan, payload(before_move));
    lora.receive(relayed(before_move, relay, 1));
    node.run_for(2);
    CHECK(sends(wan, payload(before_move)) == passed, "a copy of an announce heard before the restart is not passed on again");

    return host::report("test_route_choice");
}
