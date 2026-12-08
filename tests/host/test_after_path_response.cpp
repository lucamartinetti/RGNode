// The broadcast of an announce the node has taken as a path response
// (RETICULUM_BEHAVIOUR.md §16).
//
// A neighbour that waits to pass an announce on, and is asked for its
// destination meanwhile, answers with a path response first and passes the
// announce on after. A path response is never passed on. The node that
// asked took the answer, then refused the broadcast as a replay: the
// announce stopped there, and nodes further on heard of the destination
// only at its next announce. Reticulum 1.6.1 does the same.
//
// Now the first broadcast of an announce heard only as a path response is
// taken and passed on, once, if it came over no more hops than the nearest
// route.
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

// A neighbour's answer to a path request: the announce it holds, passed on
// as a path response.
static Bytes path_response(const Bytes& announce, const Bytes& transport_id, uint8_t hops) {
    return host::with_byte(relayed(announce, transport_id, hops), 2 + 16 + 16, RNS::Type::Packet::PATH_RESPONSE);
}

static Bytes path_request(const Bytes& destination_hash) {
    return host::plain_raw("rnstransport", "path.request", destination_hash + RNS::Cryptography::random(16));
}

static RNS::Packet unpacked(const Bytes& raw) {
    RNS::Packet packet(RNS::Destination(RNS::Type::NONE), raw);
    packet.unpack();
    return packet;
}

// How many times an announce with this payload went out on a port as a
// broadcast (not a path response).
static size_t broadcasts(const host::Port& port, const Bytes& announce) {
    const Bytes what = unpacked(announce).data();
    size_t found = 0;
    for (const Bytes& raw : port.sent) {
        RNS::Packet packet = unpacked(raw);
        if (packet.packet_type() == RNS::Type::Packet::ANNOUNCE && packet.context() != RNS::Type::Packet::PATH_RESPONSE
            && packet.data() == what) found++;
    }
    return found;
}

int main() {
    host::Node node;
    auto& lora = node.add("lora");
    auto& wan = node.add("wan", true);
    node.start();

    const Bytes neighbour = RNS::Cryptography::random(16);
    const Bytes other = RNS::Cryptography::random(16);

    // ── Asked, answered, then broadcast ───────────────────────────────────
    // A device on the LoRa side asks for d; the neighbour answers from the
    // announce it is about to pass on, then passes it on.
    RNS::Identity identity;
    RNS::Destination d({RNS::Type::NONE});
    const Bytes announce = host::announce_raw(identity, "test", "answered", &d);
    lora.receive(path_request(d.hash()));
    node.run_for(1);
    lora.receive(path_response(announce, neighbour, 1));
    node.run_for(2);
    CHECK(RNS::Transport::hops_to(d.hash()) == 2, "the path response is taken");
    CHECK(broadcasts(wan, announce) == 0, "and not passed on: it is a path response");

    // A broadcast of it from farther away than the answer is not taken, as
    // one from the same second over more hops is not.
    lora.receive(relayed(announce, other, 3));
    node.run_for(1);
    CHECK(RNS::Transport::select_all_paths(d.hash()).size() == 1 && broadcasts(wan, announce) == 0,
          "a broadcast of it from farther away is not taken");

    lora.receive(relayed(announce, neighbour, 1));
    node.run_for(2);
    CHECK(broadcasts(wan, announce) == 1, "its broadcast is passed on to the backbone");
    CHECK(broadcasts(lora, announce) == 1, "and on LoRa");
    CHECK(RNS::Transport::select_all_paths(d.hash()).size() == 1, "one route: the same neighbour's");

    // Another neighbour's copy of it is a replay. (The node's own retry of
    // the announce, about five seconds after its first send, is not looked
    // at here.)
    lora.receive(relayed(announce, other, 1));
    node.run_for(1);
    CHECK(RNS::Transport::select_all_paths(d.hash()).size() == 1 && RNS::Transport::next_hop(d.hash()) == neighbour,
          "another neighbour's copy of it is not taken");
    CHECK(broadcasts(wan, announce) == 1, "nor passed on again");

    // ── Not when a newer broadcast came first ─────────────────────────────
    RNS::Identity e_identity;
    RNS::Destination e({RNS::Type::NONE});
    const Bytes older = host::announce_raw(e_identity, "test", "late", &e);
    node.advance(2);
    const Bytes newer = host::announce_raw(e_identity, "test", "late");
    lora.receive(path_request(e.hash()));
    node.run_for(1);
    lora.receive(path_response(older, neighbour, 1));
    lora.receive(relayed(newer, other, 1));
    node.run_for(2);
    CHECK(broadcasts(wan, newer) == 1, "a newer announce is passed on");
    lora.receive(relayed(older, neighbour, 1));
    node.run_for(2);
    CHECK(broadcasts(wan, older) == 0, "the older one, heard before as a path response, is not");

    return host::report("test_after_path_response");
}
