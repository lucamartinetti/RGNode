// A replayed announce does not refresh a path (Transport::announce_is_fresh).
// The only replay check was a set of the last 16 random blobs heard for all
// destinations: once 16 other announces had gone by, a recorded announce was
// accepted again and its entry put first, as the newest path. Reticulum
// keeps the blobs per destination, and while the path lives wants a newer
// emission (RETICULUM_BEHAVIOUR.md §16).
#include "harness.h"

using RNS::Bytes;

static Bytes packet_hash(const Bytes& raw) {
    RNS::Packet p(RNS::Destination(RNS::Type::NONE), raw);
    p.unpack();
    return p.get_hash();
}

// The same announce, as if it had come over more hops (the hop count is not
// signed, nor part of the packet's hash).
static Bytes with_hops(const Bytes& raw, uint8_t hops) {
    return host::with_byte(raw, 1, hops);
}

static Bytes newest_path(const Bytes& destination) {
    auto& table = RNS::Transport::get_destination_table();
    auto it = table.find(destination);
    return (it == table.end() || it->second.empty()) ? Bytes() : it->second.front().packet_hash;
}

int main() {
    host::Node node;
    auto& lora = node.add("lora");
    auto& wan = node.add("wan", true);
    node.start();

    RNS::Identity peer;
    RNS::Destination dest({RNS::Type::NONE});
    const Bytes a0 = host::announce_raw(peer, "replay", "peer", &dest);   // emitted first, held back
    node.advance(100);
    const Bytes a1 = host::announce_raw(peer, "replay", "peer");
    node.advance(100);
    const Bytes a2 = host::announce_raw(peer, "replay", "peer");

    lora.receive(a1);
    node.run_for(1);
    CHECK(newest_path(dest.hash()) == packet_hash(a1), "the first announce gives the path");
    node.advance(60);
    lora.receive(a2);
    node.run_for(1);
    CHECK(newest_path(dest.hash()) == packet_hash(a2), "a newer one is the newest path");

    // 20 other destinations announce: the global set of 16 forgets a1.
    for (int i = 0; i < 20; i++) {
        RNS::Identity other;
        lora.receive(host::announce_raw(other, "replay", "other"));
        node.advance(1);
    }
    node.run_for(1);

    lora.receive(a1);
    node.run_for(1);
    CHECK(newest_path(dest.hash()) == packet_hash(a2), "a1 replayed over the same hops: ignored");
    wan.receive(a1);
    node.run_for(1);
    CHECK(newest_path(dest.hash()) == packet_hash(a2), "a1 replayed from the backbone: ignored");

    // An announce never heard, emitted before the newest: refused, with more
    // hops than the path or not. Reticulum 1.6.1 takes only an announce
    // emitted after the newest while the path lives; RGNode took this one
    // up to 2.0.4.
    lora.receive(with_hops(a0, 4));
    node.run_for(1);
    CHECK(newest_path(dest.hash()) == packet_hash(a2), "an older announce with more hops: ignored");
    lora.receive(a0);
    node.run_for(1);
    CHECK(newest_path(dest.hash()) == packet_hash(a2), "an older announce, unheard, with no more hops: ignored (as Reticulum)");

    // A new announce, even over more hops, is taken.
    node.advance(100);
    const Bytes a3 = host::announce_raw(peer, "replay", "peer");
    lora.receive(with_hops(a3, 3));
    node.run_for(1);
    CHECK(newest_path(dest.hash()) == packet_hash(a3), "a newer announce over more hops: accepted");

    return host::report("test_announce_replay");
}
