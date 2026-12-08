// Which routes a full path table keeps (RETICULUM_BEHAVIOUR.md §10): the
// destination that goes is the one farthest and longest unheard, its time
// since heard or used times its hops squared. By time alone, a stream of
// distant destinations pushed a neighbour out between two of its announces.
#include "harness.h"

#include <algorithm>

// An announce arriving with `hops` on it once Transport has counted its own.
static RNS::Bytes announce(RNS::Identity& identity, const char* aspect, uint8_t hops, RNS::Destination* out = nullptr) {
    RNS::Bytes raw = host::announce_raw(identity, "test", aspect, out);
    return host::with_byte(raw, 1, (uint8_t)(hops - 1));
}

// The hops of a destination's nearest live route (0 with none).
static uint8_t nearest(const RNS::Bytes& destination_hash) {
    uint8_t hops = 0;
    for (const auto& route : RNS::Transport::select_all_paths(destination_hash)) {
        if (hops == 0 || route.hops < hops) hops = route.hops;
    }
    return hops;
}

int main() {
    host::Node node;
    auto& lora = node.add("lora");
    node.add("wan", true);
    node.start();
    RNS::Transport::path_table_maxsize(32);

    // ── Neighbours keep their routes through a stream of distant ones ─────
    // One new destination 8 hops away every 30 s fills the 30 other places
    // in about 15 minutes. By time alone a neighbour lasted those 15
    // minutes; here one 2 hops away lasts 15 min x 64 / 4, four hours, and
    // one at 1 hop sixteen.
    RNS::Identity radio_identity, phone_identity;
    RNS::Destination radio({RNS::Type::NONE}), phone({RNS::Type::NONE});
    lora.receive(announce(radio_identity, "radio", 1, &radio));
    lora.receive(announce(phone_identity, "phone", 2, &phone));
    CHECK(RNS::Transport::has_path(radio.hash()) && RNS::Transport::has_path(phone.hash()), "both neighbours have a route");

    std::vector<RNS::Bytes> far;
    auto far_stream = [&](double seconds) {
        for (double t = 0; t < seconds; t += 30) {
            RNS::Identity identity;
            RNS::Destination d({RNS::Type::NONE});
            lora.receive(announce(identity, "far", 8, &d));
            far.push_back(d.hash());
            node.run_for(30, 5);
        }
    };

    // The phone (2 hops) announces every 50 minutes, the radio (1 hop)
    // every 100: both well inside the two hours.
    far_stream(50 * 60);
    CHECK(RNS::Transport::get_destination_table().size() == 32, "the table is full");
    CHECK(RNS::Transport::has_path(phone.hash()), "the phone, 50 min unheard at 2 hops, is kept");
    lora.receive(announce(phone_identity, "phone", 2));
    far_stream(49 * 60);
    CHECK(RNS::Transport::has_path(radio.hash()), "the radio, 99 min unheard at 1 hop, is kept");
    CHECK(RNS::Transport::has_path(phone.hash()), "the phone again");
    CHECK(!RNS::Transport::has_path(far.front()), "the first distant destinations are gone");
    CHECK(RNS::Transport::has_path(far.back()), "the newest distant one is there");

    // Kept for longer, not for ever: silent for five hours, the phone goes,
    // while the radio, a hop nearer, stays through six and a half.
    far_stream(5 * 3600);
    CHECK(!RNS::Transport::has_path(phone.hash()), "a neighbour 2 hops away silent for five hours goes");
    CHECK(RNS::Transport::has_path(radio.hash()), "the radio, 1 hop away, silent for longer, stays");

    // The phone's cached announce goes with it at the next clean; the
    // radio's stays.
    RNS::Transport::clean_caches();
    const auto& table = RNS::Transport::get_destination_table();
    auto radio_paths = table.find(radio.hash());
    CHECK(radio_paths != table.end(), "the radio is still there");
    if (radio_paths != table.end()) {
        CHECK((bool)RNS::Transport::get_cached_packet(radio_paths->second.front().packet_hash), "the radio's announce is still cached");
    }

    // ── A destination's route slots keep its near route ───────────────────
    // A near route, then three newer emissions heard first on far routes:
    // the oldest route used to go, the near one. Now the far route heard
    // longest ago goes.
    RNS::Identity both_identity;
    RNS::Destination both({RNS::Type::NONE});
    lora.receive(announce(both_identity, "both", 1, &both));
    for (int i = 0; i < 3; i++) {
        node.run_for(60, 5);
        lora.receive(announce(both_identity, "both", 6));
    }
    auto both_paths = table.find(both.hash());
    CHECK(both_paths != table.end() && both_paths->second.size() == RNS::Transport::MAX_PATHS_PER_DEST, "three routes kept");
    CHECK(nearest(both.hash()) == 1, "and the near one is among them");

    // ── Identities follow the routes ──────────────────────────────────────
    // 100 are kept (as many as the table, at least 100). The radio's is the
    // oldest of those with a route and stays while the identities of
    // destinations already pushed out go.
    RNS::Identity::cull_known_destinations();
    CHECK((bool)RNS::Identity::recall(radio.hash()), "a destination with a route keeps its identity");
    CHECK(!RNS::Identity::recall(far.front()), "an old one without a route has lost it");
    size_t without_path = 0;
    for (const auto& d : far) {
        if (!RNS::Transport::has_path(d) && RNS::Identity::recall(d)) ++without_path;
    }
    CHECK(without_path <= 100, "no more than the store keeps");

    return host::report("test_path_eviction");
}
