// A destination of the node's that does not accept links answers no link
// request: no key exchange, no proof sent, no Link kept. The firmware's own
// destinations (rnstransport.local, interface discovery, probe, telemetry)
// are set that way, since nothing closes a link that goes quiet.
#include "harness.h"
#include <Cryptography/Random.h>

using RNS::Bytes;

static Bytes link_request(const RNS::Destination& to) {
    uint8_t sig[3] = {0x20, 0x01, 0xF4};   // AES-256-CBC, MTU 500
    RNS::Packet packet(to, RNS::Cryptography::random(64) + Bytes(sig, 3), RNS::Type::Packet::LINKREQUEST);
    packet.pack();
    return packet.raw();
}

int main() {
    host::Node node;
    auto& lora = node.add("lora");
    node.add("wan", true);
    node.start();

    RNS::Identity id;
    RNS::Destination closed(id, RNS::Type::Destination::IN, RNS::Type::Destination::SINGLE, "test", "closed");
    closed.accepts_links(false);
    RNS::Destination closed_out(id, RNS::Type::Destination::OUT, RNS::Type::Destination::SINGLE, "test", "closed");
    RNS::Destination open(id, RNS::Type::Destination::IN, RNS::Type::Destination::SINGLE, "test", "open");
    RNS::Destination open_out(id, RNS::Type::Destination::OUT, RNS::Type::Destination::SINGLE, "test", "open");

    size_t before = lora.sent.size();
    for (int i = 0; i < 20; i++) lora.receive(link_request(closed_out));
    node.run_for(1);
    CHECK(lora.sent.size() == before, "no proof for requests to a destination that takes no links");

    before = lora.sent.size();
    lora.receive(link_request(open_out));
    node.run_for(1);
    CHECK(lora.sent.size() > before, "one that takes links proves the request (and keeps the link)");
    return host::report("test_link_accept");
}
