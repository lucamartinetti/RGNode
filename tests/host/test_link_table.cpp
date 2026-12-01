// The link table keeps an entry for every link request the node relays. It
// had no cap: a flood of link requests grew it at line rate.
#include "harness.h"
#include <Cryptography/Random.h>

using RNS::Bytes;

static Bytes link_request_via_node(const RNS::Destination& to) {
    uint8_t sig[3] = {0x20, 0x01, 0xF4};   // AES-256-CBC, MTU 500
    RNS::Packet packet(to, RNS::Cryptography::random(64) + Bytes(sig, 3), RNS::Type::Packet::LINKREQUEST);
    packet.pack();
    Bytes raw = packet.raw();
    uint8_t head[2] = {(uint8_t)(raw[0] | 0x40 | 0x10), raw[1]};
    return Bytes(head, 2) + RNS::Transport::identity().hash() + raw.mid(2);
}

int main() {
    host::Node node;
    auto& lora = node.add("lora");
    auto& wan = node.add("wan", true);
    node.start();

    RNS::Identity identity;
    RNS::Destination dest({RNS::Type::NONE});
    lora.receive(host::announce_raw(identity, "test", "links", &dest));
    RNS::Destination dest_out(identity, RNS::Type::Destination::OUT, RNS::Type::Destination::SINGLE, "test", "links");

    size_t before = lora.sent.size();
    wan.receive(link_request_via_node(dest_out));
    CHECK(lora.sent.size() == before + 1 && RNS::Transport::get_link_table().size() == 1, "a link request is relayed and remembered");

    for (int i = 0; i < 400; i++) {
        wan.receive(link_request_via_node(dest_out));
        node.advance(0.001);
    }
    CHECK(RNS::Transport::get_link_table().size() == 256, "the table stops at its cap");
    before = lora.sent.size();
    wan.receive(link_request_via_node(dest_out));
    CHECK(lora.sent.size() == before + 1, "new requests are still relayed (the oldest waiting one makes room)");

    // Waiting requests time out as before.
    node.run_for(120, 1.0);
    CHECK(RNS::Transport::get_link_table().size() == 0, "unproven requests time out");

    return host::report("test_link_table");
}
