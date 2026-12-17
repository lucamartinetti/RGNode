// The backbone connection's whole life (TcpInterface.h itself, on stand-ins
// for the board): short sessions, the pause, DNS during it, and restarts.
// build-stubs: tests/native/tcp_stubs
// build-flags: -DESP32 -DHAS_RNS -DFIREWALL_MODE
#include "../../TcpInterface.h"

backbone::Unsettled backbone::unsettled;   // in RTC memory on the board
namespace res {                            // ResourceMonitor.cpp's
uint32_t cause_us[CAUSE_COUNT], cause_ops[CAUSE_COUNT];
Timed* timed_current = nullptr;
}

static int failures = 0;
static void check(bool ok, const char* what) {
    if (!ok) { std::printf("FAIL: %s\n", what); failures++; }
}

constexpr uint32_t A = 1, B = 2;
constexpr uint64_t SECOND = 1000, MINUTE = 60 * SECOND, HOUR = 60 * MINUTE;

static std::vector<TcpInterface*> slots;

static TcpInterface& add_slot() {
    slots.push_back(new TcpInterface(TCP_IF_MODE_CLIENT, 4242, "backbone", 4242));
    slots.back()->setReadTimeout(0);   // the far end never sends anything here
    slots.back()->start();
    return *slots.back();
}

static void run_for(uint64_t ms, uint64_t step = 100) {
    for (uint64_t t = 0; t < ms; t += step) {
        board::uptime_ms += step;
        for (auto* slot : slots) slot->loop();
    }
}

// The node stops without a word to its interfaces (so they are not deleted:
// the destructor would clean up) and starts again. RTC memory stays.
static void restart(bool power_lost = false) {
    static std::vector<TcpInterface*> lost;
    lost.insert(lost.end(), slots.begin(), slots.end());
    slots.clear();
    board::time_offset += board::uptime_ms;
    board::uptime_ms = 0;
    backbone::history = backbone::History{};
    if (power_lost) memset((void*)&backbone::unsettled, 0xA5, sizeof(backbone::unsettled));
    backbone::history.load(backbone::unsettled, RNS::Utilities::OS::ltime());
}

// A new node, its backbone at address A.
static void fresh() {
    board::nvs.clear();
    board::time_offset = board::uptime_ms = 0;
    restart(true);
    board::nvs_writes = 0;
    board::connects.clear();
    board::lookups = 0;
    board::dns_ip = A;
    board::accepts = board::open = true;
}

static uint32_t count(uint32_t ip) {
    for (const auto& e : backbone::history.entries) if (e.ip == ip) return e.count;
    return 0;
}

static bool paused(uint32_t ip) {
    return backbone::history.paused_until(ip, RNS::Utilities::OS::ltime()) != 0;
}

// Accepted and closed at once: four tries, then none for 12 hours.
static void test_pause() {
    fresh();
    board::open = false;
    add_slot();
    run_for(12 * HOUR);
    check(board::connects.size() == 4 && paused(A), "four short sessions, then a pause");
    check(board::nvs_writes == 4, "one write to flash for each short session");
    board::open = true;
    run_for(HOUR);
    check(slots[0]->isConnected() && board::connects.size() == 5, "connected again after the pause");
}

// The pause is the address's, not the name's.
static void test_dns_during_pause() {
    fresh();
    board::open = false;
    add_slot();
    run_for(10 * MINUTE);
    check(paused(A), "paused before the name moves");
    const int lookups = board::lookups;
    run_for(2 * HOUR);
    check(board::connects.size() == 4, "lookups open no connection to the paused address");
    check(board::lookups - lookups >= 11 && board::lookups - lookups <= 13, "one lookup every 10 minutes");

    board::dns_ip = B;
    board::open = true;
    run_for(11 * MINUTE);
    check(slots[0]->isConnected() && board::connects.back() == B, "the backbone's new address is used at once");
    check(paused(A) && count(B) == 0, "the old address stays paused, the new one is clean");
}

// The address is dropped while it is paused only: a retry still uses the cache.
static void test_cached_address() {
    fresh();
    board::open = false;
    add_slot();
    run_for(4 * MINUTE);
    check(board::connects.size() == 3 && board::lookups == 1, "no lookup before the pause");
}

static void test_restart() {
    // Each restart five seconds into a connection is a short session.
    fresh();
    for (int i = 0; i < 4; i++) {
        add_slot();
        run_for(5 * SECOND);
        check(slots[0]->isConnected(), "connected before the restart");
        restart();
        check(count(A) == (uint32_t)i + 1, "a session cut by a restart is counted");
    }
    check(paused(A), "restarts alone lead to the pause");
    add_slot();
    run_for(HOUR);
    check(board::connects.size() == 4, "and the pause holds after them");

    // Counted once, and kept in NVS.
    restart();
    check(count(A) == 4, "nothing counted twice");
    restart(true);
    check(count(A) == 4 && paused(A), "the count outlives a power loss");

    // The session has ended, or is stable: nothing left to count.
    fresh();
    add_slot();
    run_for(5 * SECOND);
    board::open = false;
    run_for(SECOND);
    check(count(A) == 1, "a short session");
    restart();
    check(count(A) == 1, "counted at its end, not again at the restart");

    fresh();
    add_slot();
    run_for(26 * SECOND);
    restart();
    check(count(A) == 0 && board::nvs_writes == 0, "a stable session cut by a restart is not counted");

    // RTC memory holds noise after a power loss.
    fresh();
    add_slot();
    run_for(5 * SECOND);
    restart(true);
    check(count(A) == 0 && count(0xA5A5A5A5) == 0, "noise in RTC memory is ignored");
}

// Two slots on one address: each session counts, and each entry is its own.
static void test_shared_address() {
    fresh();
    add_slot();
    run_for(20 * SECOND);
    add_slot();
    run_for(10 * SECOND);   // the first is stable, the second is not
    check(slots[0]->isConnected() && slots[1]->isConnected(), "both connected");
    restart();
    check(count(A) == 1, "only the young session is counted");

    add_slot();
    add_slot();
    run_for(5 * SECOND);
    restart();
    check(count(A) == 3, "both young sessions are counted");
}

// What must stay as it was.
static void test_unchanged() {
    fresh();
    board::accepts = false;
    add_slot();
    run_for(HOUR);
    check(board::connects.size() > 4 && count(A) == 0, "refused connections are not sessions");

    // A stable connection that ends is tried again at once, as before.
    fresh();
    add_slot();
    run_for(HOUR);
    board::open = false;
    run_for(100);
    board::open = true;
    run_for(SECOND);
    check(slots[0]->isConnected() && count(A) == 0, "a stable connection is renewed at once");

    // The local server's clients can be as brief as they like.
    fresh();
    TcpInterface server(TCP_IF_MODE_SERVER, 4242);
    server.start();
    for (int i = 0; i < 10; i++) {
        board::open = board::incoming = true;
        server.loop();
        check(server.clientCount() == 1, "a local client is taken");
        board::open = false;
        server.loop();
        check(server.clientCount() == 0, "and let go");
    }
    bool clean = board::nvs_writes == 0;
    for (const auto& e : backbone::history.entries) clean = clean && e.ip == 0;
    for (uint32_t ip : backbone::unsettled.ip) clean = clean && ip == 0;
    check(clean, "local clients are not counted");
}

int main() {
    test_pause();
    test_dns_during_pause();
    test_cached_address();
    test_restart();
    test_shared_address();
    test_unchanged();
    std::printf("test_tcp_backbone: %s\n", failures ? "FAILED" : "ok");
    return failures ? 1 : 0;
}
