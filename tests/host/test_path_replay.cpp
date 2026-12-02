// Replays a stream of announces through Transport with a full path table and
// counts, for each destination heard again, whether its route was still
// there (RETICULUM_BEHAVIOUR.md §10).
//
// Without arguments the stream is made up here, shaped like what a LoRa node
// in a busy area was measured to hear: some 170 new destinations an hour,
// nine in ten of them 4 to 6 hops away and most heard once, and a few
// neighbours 1 to 3 hops away announcing every three hours. The neighbours
// must keep their routes.
//
// With PATH_TRACE=<file> it replays a stream taken from a board's log
// instead, one "<seconds> <destination> <hops>" line per route taken (the
// [PATH+] lines; tools/path_trace.py makes the file), and only reports.
#include "harness.h"

#include <fstream>
#include <random>
#include <sstream>

struct Event { double t; std::string dest; uint8_t hops; };

static std::vector<Event> made_up() {
    std::vector<Event> events;
    std::mt19937 rng(7);
    const double hours = 8;
    // Six neighbours: 1, 1, 2, 2, 3 and 3 hops, every three hours, staggered.
    for (int n = 0; n < 6; n++) {
        for (double t = 60 + n * 600; t < hours * 3600; t += 3 * 3600) {
            events.push_back({t, "near" + std::to_string(n), (uint8_t)(1 + n / 2)});
        }
    }
    // Far destinations: one new every 21 s, by hops as measured (4: 9%,
    // 5: 53%, 6: 32%, 7 to 9: 6%); a fifth of them heard again within the
    // hour.
    std::discrete_distribution<int> hops({0, 0, 0, 0, 9, 53, 32, 2, 2, 2});
    std::uniform_real_distribution<double> again(0, 3600);
    int far = 0;
    for (double t = 30; t < hours * 3600; t += 21) {
        std::string dest = "far" + std::to_string(far++);
        uint8_t h = (uint8_t)hops(rng);
        events.push_back({t, dest, h});
        if (far % 5 == 0) events.push_back({t + again(rng), dest, h});
    }
    std::sort(events.begin(), events.end(), [](const Event& a, const Event& b) { return a.t < b.t; });
    return events;
}

static std::vector<Event> from_file(const char* path) {
    std::vector<Event> events;
    std::ifstream in(path);
    std::string line;
    while (std::getline(in, line)) {
        std::istringstream fields(line);
        Event e;
        unsigned hops = 0;
        if (fields >> e.t >> e.dest >> hops && hops > 0) { e.hops = (uint8_t)hops; events.push_back(e); }
    }
    return events;
}

static uint8_t band(uint8_t hops) { return hops <= 1 ? 0 : hops <= 3 ? 1 : hops <= 6 ? 2 : hops <= 12 ? 3 : 4; }
static const char* band_name[] = {"1", "2-3", "4-6", "7-12", "13+"};

int main() {
    const char* trace = std::getenv("PATH_TRACE");
    std::vector<Event> events = trace ? from_file(trace) : made_up();
    CHECK(!events.empty(), "announces to replay");

    host::Node node;
    auto& lora = node.add("lora");
    node.start();
    RNS::Transport::path_table_maxsize(512);   // as on a board with PSRAM
    // No hop limit (path_table_max_hops): the eviction rule alone.

    std::map<std::string, RNS::Identity> identities;
    std::map<std::string, RNS::Bytes> hashes;
    uint32_t heard_again[5] = {}, kept[5] = {};
    double now = 0;
    for (const auto& e : events) {
        if (e.t > now) { node.run_for(e.t - now, 5); now = e.t; }
        auto known = hashes.find(e.dest);
        if (known != hashes.end()) {
            ++heard_again[band(e.hops)];
            if (RNS::Transport::has_path(known->second)) ++kept[band(e.hops)];
        }
        RNS::Destination d({RNS::Type::NONE});
        RNS::Bytes raw = host::announce_raw(identities[e.dest], "replay", "dest", &d);
        hashes[e.dest] = d.hash();
        lora.receive(host::with_byte(raw, 1, (uint8_t)(e.hops - 1)));
    }

    std::printf("%zu announces, %zu destinations, over %.1f h; table %zu of %u\n", events.size(), hashes.size(),
                now / 3600, RNS::Transport::get_destination_table().size(), (unsigned)RNS::Transport::path_table_maxsize());
    std::printf("hops   heard again   route still there\n");
    for (int b = 0; b < 5; b++) {
        if (heard_again[b] == 0) continue;
        std::printf("%-6s %11u   %5u (%3.0f%%)\n", band_name[b], heard_again[b], kept[b], 100.0 * kept[b] / heard_again[b]);
    }
    if (!trace) {
        CHECK(heard_again[0] + heard_again[1] > 0, "neighbours heard again");
        CHECK(kept[0] == heard_again[0], "every 1-hop neighbour kept its route between announces");
        CHECK(kept[1] == heard_again[1], "every 2-3 hop neighbour kept its route between announces");
    }
    return host::report("test_path_replay");
}
