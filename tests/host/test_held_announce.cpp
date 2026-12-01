// A path request for a destination whose announce is still waiting to be
// rebroadcast holds that announce back, answers the request first, then puts
// the announce back. Putting it back erased the table entry and re-inserted
// it under the key of the entry just erased: a use after free on routine
// traffic.
#include "harness.h"
#include <Cryptography/Random.h>

using RNS::Bytes;

static Bytes path_request(const Bytes& destination_hash) {
    return host::plain_raw("rnstransport", "path.request", destination_hash + RNS::Cryptography::random(16));
}

int main() {
    host::Node node;
    auto& lora = node.add("lora");
    auto& wan = node.add("wan", true);
    node.start();

    for (int round = 0; round < 3; round++) {
        RNS::Identity identity;
        RNS::Destination dest({RNS::Type::NONE});
        lora.receive(host::announce_raw(identity, "test", "held", &dest));
        CHECK(RNS::Transport::has_path(dest.hash()), "path learnt");
        // Asked for before the announce has gone out again, from both sides.
        wan.receive(path_request(dest.hash()));
        lora.receive(path_request(dest.hash()));
        node.run_for(30);
        CHECK(RNS::Transport::has_path(dest.hash()), "path kept after the held announce went out");
    }
    return host::report("test_held_announce");
}
