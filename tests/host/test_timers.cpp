// Timers as Reticulum 1.6.2 has them (Transport.REVERSE_TIMEOUT,
// PATH_REQUEST_GATE_TIMEOUT). The stack still had upstream microReticulum
// 0.2.4's: reverse table entries lived 30 minutes (Reticulum: 3), and a path
// request the node made was forgotten after 10 seconds (twice
// PATH_REQUEST_MI, then 5 s; Reticulum keeps it 45 s, and its PATH_REQUEST_MI
// is 20 s). An announce from beyond the distance limit
// (RETICULUM_BEHAVIOUR.md §10) is taken while the node's request for it is
// remembered, so a slow answer was refused.
#include "harness.h"
#include <Cryptography/Random.h>

using RNS::Bytes;

// A data packet for dest, sent to this node as the next hop (header type 2).
static Bytes data_via_node(const RNS::Destination& dest_out) {
    uint8_t head[2] = {0x40 | 0x10, 0};   // header type 2, transport, SINGLE, DATA
    return Bytes(head, 2) + RNS::Transport::identity().hash() + dest_out.hash() + Bytes("\x00", 1)
         + RNS::Cryptography::random(40);
}

static Bytes announce(RNS::Identity& identity, const char* aspect, uint8_t hops, RNS::Destination* out = nullptr) {
    Bytes raw = host::announce_raw(identity, "test", aspect, out);
    return host::with_byte(raw, 1, (uint8_t)(hops - 1));
}

int main() {
    host::Node node;
    auto& lora = node.add("lora");
    auto& wan = node.add("wan", true);
    node.start();

    RNS::Identity identity;
    RNS::Destination dest({RNS::Type::NONE});
    lora.receive(host::announce_raw(identity, "test", "timers", &dest));
    CHECK(RNS::Transport::has_path(dest.hash()), "a LAN destination behind LoRa");

    // ── Reverse table: 3 minutes ──────────────────────────────────────────
    wan.receive(data_via_node(dest));
    CHECK(RNS::Transport::reverse_table_size() == 1, "a packet passed on is remembered for its proof");
    node.run_for(150, 1.0);
    CHECK(RNS::Transport::reverse_table_size() == 1, "still after 2.5 minutes");
    // The tables are culled once a minute: the entry goes at the first cull
    // after 3 minutes, which also tells when the culls come.
    double waited = 150;
    while (RNS::Transport::reverse_table_size() > 0 && waited < 600) {
        node.run_for(1, 1.0);
        waited += 1;
    }
    CHECK(waited <= 180 + 61, "gone within a minute after 3 minutes");

    // ── The node's own path request: 45 seconds ───────────────────────────
    // A cull has just run; the next comes a minute from now. Ask 30 s
    // before it, so that the request is 30 s old at that cull, and let the
    // answer come 5 s after it, from 6 hops away.
    node.run_for(30, 1.0);
    // Sent at once, not after its stamp (RETICULUM_BEHAVIOUR.md §8), which
    // would make it younger.
    RNS::Transport::stamp_path_requests(false);
    RNS::Transport::path_table_max_hops(4);   // as the firmware sets it
    RNS::Identity far_identity;
    RNS::Destination far({RNS::Type::NONE});
    Bytes far_announce = announce(far_identity, "far", 6, &far);
    RNS::Transport::request_path(far.hash());
    node.run_for(35, 1.0);
    lora.receive(far_announce);
    CHECK(RNS::Transport::has_path(far.hash()), "an answer 35 s after the node asked is taken from 6 hops");
    CHECK(RNS::Transport::far_announces_refused() == 0, "none refused");

    return host::report("test_timers");
}
