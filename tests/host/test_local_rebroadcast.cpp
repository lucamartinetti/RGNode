// Copies of an announce that neighbours pass on with the node's own hop
// count. The node counts them against its own pending rebroadcast: once it
// has sent the announce, two such copies say the neighbours have it, and
// the retry is not needed.
//
// Transport::inbound() read the pending entry after erasing it, at the
// second copy: a use after free, which AddressSanitizer reports here.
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

    return host::report("test_local_rebroadcast");
}
