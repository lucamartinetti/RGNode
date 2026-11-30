// Known destinations: the identities learnt from announces, which the node
// needs to check a link request's proof before relaying it. A re-announce did
// not update an entry (map::insert keeps the old one), so the cull, which
// goes by time, removed the destinations known longest however often they
// announced; and it kept only 100 while the path table holds more.
#include "harness.h"

static RNS::Bytes announce(RNS::Identity& identity, const char* aspect, const char* app_data, RNS::Destination* out = nullptr) {
    return host::announce_raw(identity, "test", aspect, out, RNS::Bytes(app_data));
}

int main() {
    host::Node node;
    auto& lora = node.add("lora");
    node.add("wan", true);
    node.start();

    // A re-announce updates what is known.
    RNS::Identity a_identity;
    RNS::Destination a({RNS::Type::NONE});
    lora.receive(announce(a_identity, "a", "first", &a));
    CHECK(RNS::Identity::recall_app_data(a.hash()) == RNS::Bytes("first"), "app data from the announce");
    node.run_for(5);
    lora.receive(announce(a_identity, "a", "second"));
    CHECK(RNS::Identity::recall_app_data(a.hash()) == RNS::Bytes("second"), "a re-announce updates it");

    // Many more destinations announce, then a announces again: the cull
    // keeps a, the most recently heard, and as many as the path table holds.
    const int others = 150;
    for (int i = 0; i < others; i++) {
        RNS::Identity identity;
        lora.receive(announce(identity, "other", ""));
        node.advance(0.5);   // under LoRa's ingress gate
    }
    lora.receive(announce(a_identity, "a", "third"));
    RNS::Identity::cull_known_destinations();
    CHECK((bool)RNS::Identity::recall(a.hash()), "a destination that keeps announcing stays known");
    const size_t paths = RNS::Transport::path_table_maxsize();
    if (paths >= (size_t)others + 1) {
        CHECK(RNS::Transport::has_path(a.hash()), "and has a path");
    }
    return host::report("test_known_destinations");
}
