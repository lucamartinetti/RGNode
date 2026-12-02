// The few routes saved to flash for a restart are the least stale ones
// (RETICULUM_BEHAVIOUR.md §10), the ones a full table keeps longest. By
// bitrate over hops alone, a neighbour unheard for hours was saved over
// destinations just heard a hop or more further away.
#include "harness.h"

static RNS::Bytes announce(RNS::Identity& identity, const char* aspect, uint8_t hops, RNS::Destination* out) {
    RNS::Bytes raw = host::announce_raw(identity, "test", aspect, out);
    return host::with_byte(raw, 1, (uint8_t)(hops - 1));
}

int main() {
    host::Node node;
    auto& lora = node.add("lora");
    node.start();
    RNS::Transport::path_table_maxpersist(2);

    RNS::Identity a, b, c;
    RNS::Destination unheard({RNS::Type::NONE}), mid({RNS::Type::NONE}), far({RNS::Type::NONE});
    lora.receive(announce(a, "unheard", 1, &unheard));   // 1 hop, then 5 h of silence
    node.run_for(5 * 3600, 60);
    lora.receive(announce(b, "mid", 2, &mid));           // 2 hops, 10 min ago
    node.run_for(9 * 60, 5);
    lora.receive(announce(c, "far", 8, &far));           // 8 hops, 1 min ago
    node.run_for(60, 5);
    CHECK(RNS::Transport::has_path(unheard.hash()) && RNS::Transport::has_path(mid.hash()) && RNS::Transport::has_path(far.hash()),
          "three routes");

    node.reticulum.persist_data();
    RNS::Transport::remove_path(unheard.hash());
    RNS::Transport::remove_path(mid.hash());
    RNS::Transport::remove_path(far.hash());
    RNS::Transport::read_path_table();
    CHECK(RNS::Transport::has_path(mid.hash()), "saved: 2 hops, 10 min unheard (staleness 10 x 4 = 40)");
    CHECK(RNS::Transport::has_path(far.hash()), "saved: 8 hops, 1 min unheard (1 x 64 = 64)");
    CHECK(!RNS::Transport::has_path(unheard.hash()), "not saved: 1 hop, 5 hours unheard (300 x 1 = 300)");

    return host::report("test_path_saved");
}
