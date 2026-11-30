// The reverse table remembers each packet the node passes on, so that its
// proof can go back the way the packet came. Entries live 30 minutes.
#include "harness.h"
#include <Cryptography/Random.h>

using RNS::Bytes;

// A data packet for dest, sent to this node as the next hop (header type 2).
static Bytes data_via_node(const RNS::Destination& dest_out, const Bytes& payload) {
    // Built by hand: a SINGLE destination would encrypt, and the content does
    // not matter to a node passing it on.
    uint8_t head[2] = {0x40 | 0x10, 0};   // header type 2, transport, SINGLE, DATA
    return Bytes(head, 2) + RNS::Transport::identity().hash() + dest_out.hash() + Bytes("\x00", 1) + payload;
}

// The proof the destination sends back: addressed to the packet's truncated hash.
static Bytes proof_for(const Bytes& truncated_hash) {
    uint8_t head[2] = {0x03, 0};
    return Bytes(head, 2) + truncated_hash + Bytes("\x00", 1) + RNS::Cryptography::random(64);
}

static Bytes truncated_hash_of(const Bytes& raw) {
    RNS::Packet p(RNS::Destination(RNS::Type::NONE), raw);
    p.unpack();
    return p.getTruncatedHash();
}

int main() {
    host::Node node;
    auto& lora = node.add("lora");
    auto& wan = node.add("wan", true);
    node.start();

    RNS::Identity identity;
    RNS::Destination dest({RNS::Type::NONE});
    lora.receive(host::announce_raw(identity, "test", "reverse", &dest));
    CHECK(RNS::Transport::has_path(dest.hash()), "a LAN destination behind LoRa");

    // A packet from the WAN for it is passed on, and its proof comes back.
    Bytes raw = data_via_node(dest, RNS::Cryptography::random(40));
    size_t sent = lora.sent.size();
    wan.receive(raw);
    CHECK(lora.sent.size() == sent + 1, "the packet is passed on to LoRa");
    CHECK(RNS::Transport::reverse_table_size() == 1, "and remembered for its proof");

    size_t back = wan.sent.size();
    lora.receive(proof_for(truncated_hash_of(raw)));
    CHECK(wan.sent.size() == back + 1, "the proof goes back to the WAN");
    CHECK(RNS::Transport::reverse_table_size() == 0, "and the entry is gone once used");

    // Unique packets from the WAN, more than the table holds: it stays at its
    // cap (it had none), and the newest packets' proofs still go back.
    Bytes last;
    for (int i = 0; i < 600; i++) {
        last = data_via_node(dest, RNS::Cryptography::random(40));
        wan.receive(last);
        node.advance(0.01);
    }
    CHECK(RNS::Transport::reverse_table_size() == 512, "the table stops at its cap");
    back = wan.sent.size();
    lora.receive(proof_for(truncated_hash_of(last)));
    CHECK(wan.sent.size() == back + 1, "the newest packet's proof still goes back");

    return host::report("test_reverse_table");
}
