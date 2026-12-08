// Which announces for a destination with a route are taken
// (RETICULUM_BEHAVIOUR.md §16, "Which announce is taken").
//
// As in Reticulum, while a destination has a live route only an announce
// emitted after the newest heard is taken, over any number of hops. An older
// one that came over fewer hops was taken too, and replaced the pending
// rebroadcast of the newer: a node about to pass on the newer announce
// passed on the older one instead, and downstream got the older.
//
// Two differences are kept. An announce emitted in the same second as the
// newest, over no more hops than the nearest route, is taken: Reticulum
// drops it as not newer, and with it a destination's announce sent in the
// second after its path response. And a broadcast is held against the
// broadcasts taken only: a newer path response, which is never passed on,
// does not stop an older broadcast that nodes further on have not heard.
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

static Bytes path_request(const Bytes& destination_hash) {
    return host::plain_raw("rnstransport", "path.request", destination_hash + RNS::Cryptography::random(16));
}

// The announce a destination sends in answer to a path request.
static Bytes path_response_raw(RNS::Identity& identity, const char* aspect) {
    RNS::Destination dest(identity, RNS::Type::Destination::IN, RNS::Type::Destination::SINGLE, "test", aspect);
    RNS::Transport::deregister_destination(dest);
    RNS::Packet packet = dest.announce(Bytes(), true, {RNS::Type::NONE}, Bytes(), false);
    if (packet.raw().size() == 0) packet.pack();
    return packet.raw();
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

int main() {
    host::Node node;
    auto& lora = node.add("lora");
    auto& wan = node.add("wan", true);
    node.start();

    const Bytes relay = RNS::Cryptography::random(16);
    const Bytes far_relay = RNS::Cryptography::random(16);

    // ── An older announce, late, over fewer hops: not taken ───────────────
    RNS::Identity identity;
    RNS::Destination dest({RNS::Type::NONE});
    const Bytes older = host::announce_raw(identity, "test", "order", &dest);
    node.advance(2);
    const Bytes newer = host::announce_raw(identity, "test", "order");

    lora.receive(relayed(newer, relay, 1));
    CHECK(RNS::Transport::hops_to(dest.hash()) == 2, "the newer announce is taken: 2 hops, through the relay");
    lora.receive(older);
    CHECK(RNS::Transport::select_all_paths(dest.hash()).size() == 1, "the older one, heard after it from 1 hop, is not taken");
    CHECK(RNS::Transport::next_hop(dest.hash()) == relay, "the route stays the newer announce's");
    node.run_for(2);
    CHECK(sends(wan, payload(newer)) == 1, "the newer announce is passed on");
    CHECK(sends(wan, payload(older)) == 0, "the older one is not");

    // ── A newer one over more hops: taken, as before ──────────────────────
    node.advance(2);
    const Bytes newest = host::announce_raw(identity, "test", "order");
    lora.receive(relayed(newest, far_relay, 3));
    CHECK(RNS::Transport::select_all_paths(dest.hash()).size() == 2, "a newer announce over 4 hops is taken beside it");
    node.run_for(2);
    CHECK(sends(wan, payload(newest)) == 1, "and passed on");

    // ── The same second as the newest ─────────────────────────────────────
    node.advance(2);
    const auto pair = same_second(identity, "order");
    lora.receive(relayed(pair.first, far_relay, 3));
    CHECK(RNS::Transport::select_all_paths(dest.hash()).size() == 3, "another newer announce is taken");
    lora.receive(relayed(pair.second, far_relay, 4));
    CHECK(RNS::Transport::select_all_paths(dest.hash()).size() == 3, "one from the same second over more hops than the nearest route is not");
    lora.receive(pair.second);
    CHECK(RNS::Transport::hops_to(dest.hash()) == 1, "one from the same second over fewer hops is");

    // ── An older broadcast after a newer path response: passed on ─────────
    // The broadcast was held back (by ingress control, or in a queue) while
    // a device asked for the destination, and the destination answered.
    RNS::Identity answering_identity;
    RNS::Destination answering({RNS::Type::NONE});
    const Bytes broadcast = host::announce_raw(answering_identity, "test", "answering", &answering);
    node.advance(2);
    lora.receive(path_request(answering.hash()));
    node.run_for(1);
    lora.receive(path_response_raw(answering_identity, "answering"));
    CHECK(RNS::Transport::has_path(answering.hash()), "the path response is taken");
    const size_t before = sends(wan, payload(broadcast));
    lora.receive(broadcast);
    node.run_for(2);
    CHECK(sends(wan, payload(broadcast)) == before + 1, "the older broadcast is taken and passed on: nobody further on has heard it");

    return host::report("test_older_announce");
}
