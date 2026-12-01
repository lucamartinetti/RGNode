// Stamp work: path requests from LAN devices that came without a stamp get one
// made by the node, and so do the node's own announces. Path requests used to
// go first every time, so a steady stream of them kept the node's own
// announces from ever getting their stamps.
#include "harness.h"
#include <NetStamp.h>
#include <Cryptography/Random.h>

using RNS::Bytes;

static Bytes unstamped_path_request(const Bytes& destination_hash) {
    return host::plain_raw("rnstransport", "path.request", destination_hash + RNS::Cryptography::random(16));
}

int main() {
    host::Node node;
    auto& lora = node.add("lora");
    node.add("wan", true);
    // A cheap announce stamp, so the test is about turns, not hashing speed.
    RNS::Transport::announce_stamp_value(RNS::NetStamp::cost(10));
    node.start();

    // The node's own destination announces and wants a stamp for it.
    RNS::Identity own_identity;
    RNS::Destination own(own_identity, RNS::Type::Destination::IN, RNS::Type::Destination::SINGLE, "test", "own");
    own.announce();
    CHECK(RNS::Transport::announce_stamps_ready() == 0, "no announce stamp yet");

    // Unstamped path requests from LoRa, one per loop pass, for unknown
    // destinations: there is always one waiting for a stamp.
    bool ready = false;
    for (int pass = 0; pass < 300 && !ready; pass++) {
        lora.receive(unstamped_path_request(RNS::Cryptography::random(16)));
        RNS::Transport::loop();
        node.advance(0.02);
        ready = RNS::Transport::announce_stamps_ready() > 0;
    }
    CHECK(ready, "the node's own announce gets its stamp while path requests keep coming");
    return host::report("test_stamp_turns");
}
