// Announces wait in the announce table to be rebroadcast. When several were
// finished at once, jobs() removed one and ended the pass, so a busy node
// cleared one finished entry per check (about one a second) and the table,
// each entry a whole packet, could grow without limit.
#include "harness.h"

int main() {
    host::Node node;
    auto& lora = node.add("lora");
    node.add("wan", true);
    node.start();

    const int N = 24;
    int learnt = 0;
    std::vector<RNS::Destination> dests;
    for (int i = 0; i < N; i++) {
        RNS::Identity identity;
        RNS::Destination dest({RNS::Type::NONE});
        lora.receive(host::announce_raw(identity, "test", "table", &dest));
        dests.push_back(dest);
        node.advance(0.5);   // slower than LoRa's ingress gate (3 a second); no jobs yet
    }
    for (auto& d : dests) learnt += RNS::Transport::has_path(d.hash()) ? 1 : 0;
    CHECK(learnt == N, "every announce learnt");
    CHECK(RNS::Transport::announce_table_size() == (size_t)N, "they wait in the announce table");

    // Each is rebroadcast and then finished within about ten seconds; all of
    // them must be gone soon after, not one per second.
    node.run_for(15, 0.5);
    CHECK(RNS::Transport::announce_table_size() == 0, "the table is empty once every entry is finished");
    if (RNS::Transport::announce_table_size() != 0)
        std::fprintf(stderr, "  %zu entries left\n", RNS::Transport::announce_table_size());
    return host::report("test_announce_table");
}
