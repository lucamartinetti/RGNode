// Copies of an announce that neighbours pass on with the node's own hop
// count (RETICULUM_BEHAVIOUR.md §3, "An announce passed on by neighbours").
// The node counts them against its own pending rebroadcast: once it has
// sent the announce, two such copies say the neighbours have it, and the
// retry is not needed.
//
// Two such copies heard before the node's own first send ended it too, so
// the node never passed the announce on, on any interface: not on the
// channel the neighbours share, where they have it, and not on its others
// (the backbone, BLE, the AP), where nobody else may. Reticulum counts
// them, and ends only the retry.
//
// Transport::inbound() also read the pending entry after erasing it, at
// the second copy: a use after free, which AddressSanitizer reports here.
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

// What an announce says, without its header: the same when passed on.
static Bytes payload(const Bytes& raw) {
    RNS::Packet packet(RNS::Destination(RNS::Type::NONE), raw);
    return packet.unpack() ? packet.data() : Bytes();
}

// How many times an announce with this payload went out on a port.
static size_t sends(const host::Port& port, const Bytes& announce_payload) {
    size_t found = 0;
    for (const Bytes& raw : port.sent) {
        RNS::Packet packet(RNS::Destination(RNS::Type::NONE), raw);
        if (packet.unpack() && packet.packet_type() == RNS::Type::Packet::ANNOUNCE && packet.data() == announce_payload) found++;
    }
    return found;
}

int main() {
    host::Node node;
    auto& lora = node.add("lora");
    auto& wan = node.add("wan", true);
    node.start();

    const Bytes neighbour_1 = RNS::Cryptography::random(16);
    const Bytes neighbour_2 = RNS::Cryptography::random(16);

    // ── Sent once, then heard twice from neighbours: no retry ─────────────
    RNS::Identity identity;
    RNS::Destination dest({RNS::Type::NONE});
    const Bytes announce = host::announce_raw(identity, "test", "heard", &dest);
    const Bytes what = payload(announce);
    lora.receive(announce);
    CHECK(RNS::Transport::has_path(dest.hash()), "the announce is taken");
    node.run_for(2);
    CHECK(sends(wan, what) == 1 && sends(lora, what) == 1, "and passed on once on each interface");

    // Two neighbours pass it on, a hop farther than it came here.
    lora.receive(relayed(announce, neighbour_1, 1));
    lora.receive(relayed(announce, neighbour_2, 1));
    node.run_for(15);
    CHECK(sends(wan, what) == 1 && sends(lora, what) == 1, "two neighbours have it: it is not sent again");
    CHECK(RNS::Transport::announce_table_size() == 0, "and nothing waits to be passed on");

    // ── Heard twice before its own first send: it still sends ─────────────
    RNS::Identity quick_identity;
    RNS::Destination quick({RNS::Type::NONE});
    const Bytes quick_announce = host::announce_raw(quick_identity, "test", "quick", &quick);
    const Bytes quick_what = payload(quick_announce);
    lora.receive(quick_announce);
    // Both neighbours are quicker than this node: their copies come before
    // its own random delay is over.
    lora.receive(relayed(quick_announce, neighbour_1, 1));
    lora.receive(relayed(quick_announce, neighbour_2, 1));
    CHECK(RNS::Transport::announce_table_size() == 1, "the copies heard before its first send leave it waiting");
    node.run_for(2);
    CHECK(sends(wan, quick_what) == 1, "it passes the announce on to the backbone, where the neighbours did not");
    CHECK(sends(lora, quick_what) == 1, "and once on the shared channel, as Reticulum does");

    // ── Passed on by a node farther on: no retry (rule B) ─────────────────
    // A copy a hop farther than this node sent it, heard before the retry is
    // due, says a node beyond has it: Reticulum ends the retry. This node
    // compared with the entry's creation instead, and always retried.
    RNS::Identity far_identity;
    RNS::Destination far({RNS::Type::NONE});
    const Bytes far_announce = host::announce_raw(far_identity, "test", "far", &far);
    const Bytes far_what = payload(far_announce);
    lora.receive(far_announce);
    node.run_for(2);
    CHECK(sends(lora, far_what) == 1, "rule B: sent once");
    lora.receive(relayed(far_announce, neighbour_1, 2));
    node.run_for(15);
    CHECK(sends(lora, far_what) == 1, "passed on by a node farther on: not sent again");
    CHECK(RNS::Transport::announce_table_size() == 0, "and nothing waits to be passed on");

    // ── An older announce passed on does not end the newer's retry (F4) ───
    RNS::Identity again_identity;
    RNS::Destination again({RNS::Type::NONE});
    const Bytes older = host::announce_raw(again_identity, "test", "again", &again);
    lora.receive(older);
    node.run_for(20);
    const Bytes newer = host::announce_raw(again_identity, "test", "again", &again);
    const Bytes newer_what = payload(newer);
    lora.receive(newer);
    node.run_for(2);
    CHECK(sends(lora, newer_what) == 1, "the newer announce is taken and sent once");
    // A neighbour passes on the older one, a hop farther: it says nothing of
    // the newer, whose first copy may have been lost.
    lora.receive(relayed(older, neighbour_2, 2));
    lora.receive(relayed(older, neighbour_1, 1));
    lora.receive(relayed(older, neighbour_2, 1));
    node.run_for(15);
    CHECK(sends(lora, newer_what) == 2, "copies of the older one do not end the newer's retry");

    return host::report("test_local_rebroadcast");
}
