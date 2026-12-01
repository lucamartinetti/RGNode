// A link request addressed to one of the node's PLAIN destinations (the path
// request destination's hash is the same on every node) reached Link's
// constructor, which asserted on the missing identity: one packet restarted
// the node. Found by tests/fuzz. Links end only at SINGLE destinations, as in
// Reticulum.
#include "harness.h"
#include <Cryptography/Random.h>

using RNS::Bytes;

int main() {
    host::Node node;
    auto& lora = node.add("lora");
    auto& wan = node.add("wan", true);
    node.start();

    RNS::Destination path_request(RNS::Identity(RNS::Type::NONE), RNS::Type::Destination::OUT,
                                  RNS::Type::Destination::PLAIN, "rnstransport", "path.request");
    uint8_t signalling[3] = {0x20, 0x01, 0xF4};
    RNS::Packet request(path_request, RNS::Cryptography::random(64) + Bytes(signalling, 3), RNS::Type::Packet::LINKREQUEST);
    request.pack();
    CHECK((request.raw()[0] & 0x0c) == 0x08 && (request.raw()[0] & 0x03) == 0x02, "a LINKREQUEST for a PLAIN destination");

    const size_t sent = lora.sent.size() + wan.sent.size();
    lora.receive(request.raw());
    wan.receive(request.raw());
    node.run_for(2);
    CHECK(true, "the node is still running");
    CHECK(lora.sent.size() + wan.sent.size() == sent, "and proved nothing");

    // A link request without the signalling bytes, the same.
    RNS::Packet bare(path_request, RNS::Cryptography::random(64), RNS::Type::Packet::LINKREQUEST);
    bare.pack();
    lora.receive(bare.raw());
    node.run_for(1);
    CHECK(true, "a bare one too");

    return host::report("test_link_plain");
}
