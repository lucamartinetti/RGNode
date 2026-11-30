// The hop count is one byte. A packet that arrived with 255 hops wrapped to
// 0 when the node counted its own hop, so an announce looked like a direct
// neighbour's: best path, and rebroadcast as if it were the node's own.
#include "harness.h"

using RNS::Bytes;

static Bytes with_hops(const Bytes& raw, uint8_t hops) {
    Bytes out(raw);
    ((uint8_t*)out.data())[1] = hops;   // byte 1 is the hop count (not signed)
    return out;
}

int main() {
    host::Node node;
    auto& lora = node.add("lora");
    node.add("wan", true);
    node.start();

    struct Case { uint8_t hops; bool learnt; uint8_t expect; };
    const Case cases[] = {{0, true, 1}, {3, true, 4}, {127, true, 128}, {128, false, 0}, {254, false, 0}, {255, false, 0}};
    for (const Case& c : cases) {
        RNS::Identity identity;
        RNS::Destination dest({RNS::Type::NONE});
        lora.receive(with_hops(host::announce_raw(identity, "test", "hops", &dest), c.hops));
        bool learnt = RNS::Transport::has_path(dest.hash());
        CHECK(learnt == c.learnt, c.learnt ? "announce within 128 hops gives a path" : "announce beyond 128 hops gives none");
        if (learnt) CHECK(RNS::Transport::hops_to(dest.hash()) == c.expect, "hop count is one more than it arrived with");
        node.run_for(3);
    }
    return host::report("test_hops");
}
