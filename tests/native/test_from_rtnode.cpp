// FromRTNode.h: a node set up under the old names carries its settings over,
// once, and a power cut at any write is finished by the next start.
#include "../../FromRTNode.h"
#include <cstdio>
#include <map>
#include <string>

static int failures = 0;
static void check(bool ok, const std::string& what) {
    if (!ok) { std::printf("FAIL: %s\n", what.c_str()); failures++; }
}

using Namespace = std::map<std::string, int>;

// NVS and the marker as maps. `writes_left` is a power cut: once it reaches
// zero no write lands, as when the board loses power.
struct FakeStore : from_rtnode::Store {
    std::map<std::string, Namespace> nvs;
    uint8_t marker[2] = {0xFF, 0xFF};
    int writes_left = 1 << 30;

    bool write() { if (writes_left <= 0) return false; writes_left--; return true; }

    size_t count(const char* ns) override { return nvs.count(ns) ? nvs[ns].size() : 0; }
    bool has(const char* ns, const char* key) override { return nvs.count(ns) && nvs[ns].count(key); }
    bool copy_missing(const char* from, const char* to) override {
        for (const auto& entry : nvs[from]) {
            if (nvs[to].count(entry.first)) continue;
            if (!write()) return false;
            nvs[to][entry.first] = entry.second;
        }
        return true;
    }
    bool set_flag(const char* ns, const char* key) override {
        if (!write()) return false;
        nvs[ns][key] = 1;
        return true;
    }
    bool erase_all(const char* ns) override {
        if (!write()) return false;
        nvs[ns].clear();
        return true;
    }
    bool marker_is(const uint8_t m[2]) override { return marker[0] == m[0] && marker[1] == m[1]; }
    bool write_marker(const uint8_t m[2]) override {
        if (!write()) return false;
        marker[0] = m[0];
        marker[1] = m[1];
        return true;
    }
};

// A node as RTNode (or RGNode before 2.0.0) left it.
static FakeStore old_node() {
    FakeStore s;
    s.nvs["rtnode"] = {{"transport_id", 64}, {"tlm_floor", 1764000000}, {"ns", 7}, {"adv_on", 1}};
    s.nvs["pguard"] = {{"sleeps", 2}};
    s.marker[0] = 0x52; s.marker[1] = 0x54;   // "RT"
    return s;
}

static bool moved(FakeStore& s, const std::string& when) {
    const Namespace expected = {{"transport_id", 64}, {"tlm_floor", 1764000000}, {"ns", 7}, {"adv_on", 1},
                                {"ble_old_seed", 1}};
    bool ok = true;
    auto c = [&](bool v, const char* what) { check(v, when + ": " + what); ok = ok && v; };
    c(s.nvs["rgnode"] == expected, "every entry under the new name, with the old seed's mark");
    c(s.count("rtnode") == 0, "the old namespace empty");
    c(s.marker[0] == 0x52 && s.marker[1] == 0x47, "the marker is RG");
    c(s.nvs["pguard"] == Namespace({{"sleeps", 2}}), "another namespace untouched");
    return ok;
}

int main() {
    using from_rtnode::run;

    {   // The plain case, and the second start after it.
        FakeStore s = old_node();
        from_rtnode::Result r = run(s);
        check(r.from_old && r.ok && r.entries == 4 && r.marker, "an old node: all moved in one start");
        moved(s, "after one start");
        FakeStore before = s;
        r = run(s);
        check(!r.from_old && r.ok && r.entries == 0 && !r.marker, "the next start finds nothing to do");
        check(s.nvs == before.nvs && s.marker[1] == before.marker[1], "and changes nothing");
    }

    // A power cut at every write, then a start with power: the same as one start without a cut.
    // Both kinds of old node: with entries, and with the marker alone (whose mark must
    // be written before the marker that shows where it came from is gone).
    for (int kind = 0; kind < 2; kind++) {
        auto node = [kind]() { FakeStore s = old_node(); if (kind == 1) s.nvs.erase("rtnode"); return s; };
        FakeStore whole = node();
        run(whole);
        int writes = 0;
        for (;; writes++) {   // how many writes one start makes
            FakeStore probe = node();
            probe.writes_left = writes;
            if (run(probe).ok) break;
        }
        const std::string name = kind ? "marker alone" : "with entries";
        check(writes == (kind ? 2 : 7), name + ": writes of one start (mark, entries, erase, marker)");
        for (int cut = 0; cut < writes; cut++) {
            const std::string when = name + ", cut after " + std::to_string(cut) + " writes";
            FakeStore s = node();
            s.writes_left = cut;
            check(!run(s).ok, when + ": reported");
            s.writes_left = 1 << 30;
            check(run(s).ok, when + ": the next start finishes");
            check(s.nvs == whole.nvs && s.marker[0] == whole.marker[0] && s.marker[1] == whole.marker[1],
                  when + ": the same as a start without a cut");
            if (kind == 0) moved(s, when);
        }
    }

    {   // A value written under the new name since a start that was cut is newer: it stays.
        FakeStore s = old_node();
        s.nvs["rgnode"] = {{"ble_old_seed", 1}, {"tlm_floor", 1765000000}};
        check(run(s).ok, "an entry already under the new name: runs");
        check(s.nvs["rgnode"]["tlm_floor"] == 1765000000, "the newer value is kept, not the old one");
        check(s.nvs["rgnode"]["transport_id"] == 64 && s.count("rtnode") == 0, "the rest moved, the old erased");
    }

    {   // A node set up new under RGNode's names.
        FakeStore s;
        s.nvs["rgnode"] = {{"tlm_floor", 5}};
        s.marker[0] = 0x52; s.marker[1] = 0x47;
        FakeStore before = s;
        from_rtnode::Result r = run(s);
        check(!r.from_old && r.ok, "a new node: nothing to do");
        check(s.nvs == before.nvs, "no mark for the old seed, nothing written");
        check(s.marker[1] == 0x47, "its marker untouched");
    }

    {   // A blank node (first start, or after a full erase).
        FakeStore s;
        check(!run(s).from_old && s.nvs["rgnode"].empty() && s.marker[0] == 0xFF, "a blank node: nothing written");
    }

    {   // RTNode set up, but never wrote its namespace (no stamps, advert or telemetry yet).
        FakeStore s;
        s.marker[0] = 0x52; s.marker[1] = 0x54;
        from_rtnode::Result r = run(s);
        check(r.from_old && r.ok && r.marker, "the marker alone: moved");
        check(s.nvs["rgnode"] == Namespace({{"ble_old_seed", 1}}), "and the node keeps its Bluetooth address");
    }

    {   // Entries under the old name but no marker (settings cleared): moved, the portal still opens.
        FakeStore s = old_node();
        s.marker[0] = 0xFF; s.marker[1] = 0xFF;
        from_rtnode::Result r = run(s);
        check(r.from_old && r.ok && !r.marker, "no marker: the entries move");
        check(s.marker[0] == 0xFF && s.marker[1] == 0xFF, "and no marker is made up");
        check(s.nvs["rgnode"]["ble_old_seed"] == 1 && s.count("rtnode") == 0, "with the mark, the old erased");
    }

    {   // A mark that could not be written: nothing else is done, so that the next start sees the old node.
        FakeStore s = old_node();
        s.writes_left = 0;
        run(s);
        check(s.count("rtnode") == 4 && s.marker[1] == 0x54 && !s.count("rgnode"), "nothing changed without the mark");
    }

    std::printf("test_from_rtnode: %s\n", failures ? "FAILED" : "ok");
    return failures ? 1 : 0;
}
