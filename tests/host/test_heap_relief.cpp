// What the heap watchdog's relief (Transport::clear_caches_in_memory())
// frees: the older half of the reverse table, the link requests still
// waiting for a proof, and the answers to path requests the node's own
// destinations keep. Not the duplicate filter: clearing it freed about
// 4 KB and let a replayed packet through again.
#include "harness.h"
#include <Cryptography/Random.h>

using RNS::Bytes;

static Bytes data_via_node(const RNS::Destination& dest_out, const Bytes& payload) {
    uint8_t head[2] = {0x40 | 0x10, 0};   // header type 2, transport, SINGLE, DATA
    return Bytes(head, 2) + RNS::Transport::identity().hash() + dest_out.hash() + Bytes("\x00", 1) + payload;
}

static Bytes link_request_via_node(const RNS::Destination& to) {
    uint8_t sig[3] = {0x20, 0x01, 0xF4};
    RNS::Packet packet(to, RNS::Cryptography::random(64) + Bytes(sig, 3), RNS::Type::Packet::LINKREQUEST);
    packet.pack();
    Bytes raw = packet.raw();
    uint8_t head[2] = {(uint8_t)(raw[0] | 0x40 | 0x10), raw[1]};
    return Bytes(head, 2) + RNS::Transport::identity().hash() + raw.mid(2);
}

// Announces of `hash` sent on the port.
static size_t announces_sent(const host::Port& port, const Bytes& hash) {
    size_t matches = 0;
    for (const Bytes& raw : port.sent) {
        RNS::Packet packet(RNS::Destination(RNS::Type::NONE), raw);
        if (packet.unpack() && packet.packet_type() == RNS::Type::Packet::ANNOUNCE && packet.destination_hash() == hash) ++matches;
    }
    return matches;
}

int main() {
    host::Node node;
    auto& lora = node.add("lora");
    auto& wan = node.add("wan", true);
    node.start();

    RNS::Identity identity;
    RNS::Destination dest({RNS::Type::NONE});
    lora.receive(host::announce_raw(identity, "test", "relief", &dest));
    RNS::Destination dest_out(identity, RNS::Type::Destination::OUT, RNS::Type::Destination::SINGLE, "test", "relief");
    CHECK(RNS::Transport::has_path(dest.hash()), "a LAN destination behind LoRa");

    // 100 packets passed on, and 10 link requests waiting for their proofs.
    Bytes replay;
    for (int i = 0; i < 100; i++) {
        replay = data_via_node(dest, RNS::Cryptography::random(40));
        wan.receive(replay);
        node.advance(0.01);
    }
    for (int i = 0; i < 10; i++) wan.receive(link_request_via_node(dest_out));
    CHECK(RNS::Transport::reverse_table_size() == 100, "100 reverse entries");
    CHECK(RNS::Transport::get_link_table().size() == 10, "10 link requests waiting");

    size_t sent = lora.sent.size();
    wan.receive(replay);
    CHECK(lora.sent.size() == sent, "a replayed packet is dropped as a duplicate");

    RNS::Transport::clear_caches_in_memory();
    CHECK(RNS::Transport::reverse_table_size() == 50, "relief releases the older half of the reverse table");
    CHECK(RNS::Transport::get_link_table().size() == 0, "and the link requests waiting for a proof");

    sent = lora.sent.size();
    wan.receive(replay);
    CHECK(lora.sent.size() == sent, "after relief, the replayed packet is still dropped");

    // A destination of the node's own keeps the answers it gave to path
    // requests until it next announces: the last few only, and none after
    // the relief.
    RNS::Identity own_identity;
    RNS::Destination own(own_identity, RNS::Type::Destination::IN, RNS::Type::Destination::SINGLE, "test", "own");
    for (int i = 0; i < 20; i++) {
        lora.receive(host::plain_raw("rnstransport", "path.request", own.hash() + RNS::Cryptography::random(16)));
    }
    CHECK(announces_sent(lora, own.hash()) == 20, "20 path requests for a destination of the node's own are answered");
    CHECK(own.path_responses().size() == RNS::Type::Destination::PR_RESPONSES_MAX, "and the last 8 answers are kept, not 20");
    RNS::Transport::clear_caches_in_memory();
    CHECK(own.path_responses().empty(), "relief lets the kept answers go");

    return host::report("test_heap_relief");
}
