// Host-side tests for NodeSettings.h: a node's settings as its updater reads
// and changes them, and a change on trial (FIRMWARE_UPDATE.md, "Settings and
// a restart"). Run with tests/native/run.sh — no board needed.
//
// The board here is memory: settings that are stored only at a commit, a
// record that outlives a restart, and a restart that is counted. A restart
// is played by making a new Manager on the same board.
//
// `test_node_settings --table` prints the settings as the firmware has them,
// for tests/native/settings_table.py to compare with the updater's.
//
// build-libs: -lsodium
// build-flags: -fsanitize=address,undefined -fno-sanitize-recover=all -DNODE_SETTINGS_TRIAL_MINUTES_MIN=1

#include "../../NodeSettings.h"

#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <vector>

using namespace NodeSettings;
using FwBundle::Reason;
using FwBundle::State;

static int failures = 0;

static void check(bool ok, const std::string& what) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what.c_str());
        failures++;
    }
}

typedef std::vector<uint8_t> Bytes;

static Bytes text(const char* s) { return Bytes(s, s + strlen(s)); }
static Bytes number(uint32_t v, int width) {
    Bytes out;
    for (int i = width - 1; i >= 0; i--) { out.push_back((uint8_t)(v >> (8 * i))); }
    return out;
}
// One value on the wire.
static Bytes value(uint8_t id, const Bytes& bytes) {
    Bytes out = { id, (uint8_t)bytes.size() };
    out.insert(out.end(), bytes.begin(), bytes.end());
    return out;
}
static Bytes operator+(Bytes a, const Bytes& b) { a.insert(a.end(), b.begin(), b.end()); return a; }

// ── A board that is memory ──────────────────────────────────────────────────
struct Board : public Store, public Platform {
    std::map<uint8_t, Bytes> stored;     // what a restart finds
    std::map<uint8_t, Bytes> live;       // with what set() changed
    std::set<uint8_t> missing;           // settings this board is without
    Bytes record;
    int   restarts = 0;
    int   commits = 0;
    int   changes = 0;                   // values_changed(): new values in memory, a restart to come
    bool  record_fails = false;
    bool  commit_fails = false;

    Board() {
        for (size_t i = 0; i < SPEC_COUNT; i++) {
            const Spec& spec = SPECS[i];
            switch (spec.type) {
                case Type::Flag:     stored[spec.id] = { 0 }; break;
                case Type::Number8:  stored[spec.id] = number(spec.low, 1); break;
                case Type::Number16: stored[spec.id] = number(spec.low, 2); break;
                case Type::Number32: stored[spec.id] = number(spec.id == LORA_BANDWIDTH ? 125000 : spec.low, 4); break;
                case Type::Degrees:  stored[spec.id] = number(0, 4); break;
                default:             stored[spec.id] = {}; break;
            }
        }
        stored[WIFI_PASSWORD] = text("old password");
        stored[NODE_NAME] = text("roof");
        live = stored;
    }
    // What a restart does to the board: what was not committed is gone.
    void power_cycle() { live = stored; }

    bool get(uint8_t id, uint8_t out[VALUE_MAX], uint8_t& length) override {
        if (missing.count(id) || !live.count(id)) { return false; }
        length = (uint8_t)live[id].size();
        if (length > 0) { memcpy(out, live[id].data(), length); }
        return true;
    }
    bool set(uint8_t id, const uint8_t* bytes, uint8_t length) override {
        if (missing.count(id) || !live.count(id)) { return false; }
        live[id] = Bytes(bytes, bytes + length);
        return true;
    }
    bool commit() override {
        if (commit_fails) { return false; }
        stored = live;
        commits++;
        return true;
    }

    size_t load(uint8_t* out, size_t capacity) override {
        if (record.size() > capacity) { return 0; }
        if (!record.empty()) { memcpy(out, record.data(), record.size()); }
        return record.size();
    }
    bool save(const uint8_t* bytes, size_t length) override {
        if (record_fails) { return false; }
        record = Bytes(bytes, bytes + length);
        return true;
    }
    void restart() override { restarts++; }
    void values_changed() override { changes++; }
};

static FwBundle::Status status_of(const Manager& manager) {
    FwBundle::Status status;
    memset(&status, 0, sizeof(status));
    manager.overlay(status);
    return status;
}

// ── The table ───────────────────────────────────────────────────────────────
static const char* type_name(Type type) {
    switch (type) {
        case Type::Flag:     return "flag";
        case Type::Number8:  return "number8";
        case Type::Number16: return "number16";
        case Type::Number32: return "number32";
        case Type::Text:     return "text";
        case Type::Secret:   return "secret";
        case Type::Address:  return "address";
        case Type::Degrees:  return "degrees";
    }
    return "?";
}

static void test_table() {
    std::set<uint8_t> ids;
    size_t undo = 0;
    for (size_t i = 0; i < SPEC_COUNT; i++) {
        const Spec& spec = SPECS[i];
        check(ids.insert(spec.id).second, "a setting's number is given once");
        check(spec.id != 0 && spec.id != NOT_HERE, "no setting is 0 or 0xFF");
        size_t longest = 0;
        switch (spec.type) {
            case Type::Flag: case Type::Number8: longest = 1; break;
            case Type::Number16: longest = 2; break;
            case Type::Number32: case Type::Degrees: longest = 4; break;
            case Type::Text: case Type::Secret: longest = spec.high; break;
            case Type::Address: longest = ADDRESS_LENGTH; break;
        }
        check(longest <= VALUE_MAX, "no value is longer than VALUE_MAX");
        undo += 2 + longest;
    }
    check(undo <= UNDO_MAX, "the old values of every setting at once fit the record (" + std::to_string(undo) + " bytes)");
    check(spec_of(backbone_host(3)) != nullptr && backbone_port(3) == BACKBONE_LAST, "four backbones have numbers");
    check(spec_of(0x0F) == nullptr && spec_of(0) == nullptr, "a number not given has no setting");
}

// ── Values ──────────────────────────────────────────────────────────────────
static bool takes(uint8_t id, const Bytes& bytes) {
    const Spec* spec = spec_of(id);
    return spec != nullptr && value_ok(*spec, bytes.data(), (uint8_t)bytes.size());
}

static void test_values() {
    check(takes(WIFI_ENABLED, {1}) && takes(WIFI_ENABLED, {0}), "a flag is 0 or 1");
    check(!takes(WIFI_ENABLED, {2}) && !takes(WIFI_ENABLED, {}) && !takes(WIFI_ENABLED, {1, 0}), "and nothing else");

    check(takes(LORA_SPREADING, {8}) && !takes(LORA_SPREADING, {4}) && !takes(LORA_SPREADING, {13}), "a number is within its range");
    check(takes(TCP_SERVER_PORT, number(4242, 2)) && !takes(TCP_SERVER_PORT, number(0, 2)), "a port is not 0");
    check(!takes(TCP_SERVER_PORT, number(4242, 4)) && !takes(TCP_SERVER_PORT, {42}), "a number has its own length");
    check(takes(LORA_FREQUENCY, number(869525000, 4)) && !takes(LORA_FREQUENCY, number(100000000, 4)), "a frequency the radio has");
    check(takes(LORA_BANDWIDTH, number(250000, 4)) && takes(LORA_BANDWIDTH, number(7800, 4)), "a bandwidth the radio has");
    check(!takes(LORA_BANDWIDTH, number(200000, 4)), "and none it has not");
    check(takes(AIRTIME_TRANSIT, {0}) && takes(AIRTIME_TRANSIT, {250}) && !takes(AIRTIME_TRANSIT, {251}), "a limit up to 25%");
    check(takes(LORA_ANNOUNCES, {0}) && takes(LORA_ANNOUNCES, {1}) && takes(LORA_ANNOUNCES, {2}),
          "the announces on LoRa: all, none from a backbone, none");
    check(!takes(LORA_ANNOUNCES, {3}) && !takes(LORA_ANNOUNCES, number(1, 2)), "and no other value");
    check(takes(TELEMETRY_NEIGHBOURS, {0}) && takes(TELEMETRY_NEIGHBOURS, {1}) && !takes(TELEMETRY_NEIGHBOURS, {2}),
          "the radio neighbours: off or on");
    check(takes(GUARD_SLEEP_MV, number(3400, 2)) && !takes(GUARD_SLEEP_MV, number(1000, 2)), "a battery level");

    check(takes(NODE_NAME, text("roof, north")) && takes(NODE_NAME, {}), "a text, or an empty one");
    check(takes(NODE_NAME, Bytes(32, 'a')) && !takes(NODE_NAME, Bytes(33, 'a')), "a text up to its length");
    check(!takes(NODE_NAME, {'a', 0x00, 'b'}) && !takes(NODE_NAME, {'a', '\n'}) && !takes(NODE_NAME, {0x7F}), "no control characters");
    check(takes(NODE_NAME, {0xC3, 0xA8}), "UTF-8 is text");
    check(takes(backbone_host(0), Bytes(63, 'h')) && !takes(backbone_host(0), Bytes(64, 'h')), "a host up to 63 bytes");
    check(takes(WIFI_PASSWORD, text("a secret")), "a secret is set as a text");

    check(takes(MDNS_HOSTNAME, text("node-7")) && takes(MDNS_HOSTNAME, {}), "a host name");
    check(!takes(MDNS_HOSTNAME, text("Node")) && !takes(MDNS_HOSTNAME, text("a.b")) && !takes(MDNS_HOSTNAME, text("a b")), "of a-z, 0-9 and hyphens");
    check(!takes(MDNS_HOSTNAME, text("-a")) && !takes(MDNS_HOSTNAME, text("a-")), "with no hyphen at an end");

    check(takes(TELEMETRY_REQUESTER_FIRST, Bytes(16, 0xAB)) && takes(TELEMETRY_REQUESTER_LAST, {}), "an address, or none");
    check(!takes(TELEMETRY_REQUESTER_FIRST, Bytes(15, 0xAB)) && !takes(TELEMETRY_REQUESTER_FIRST, Bytes(17, 0xAB)), "of 16 bytes");

    check(takes(ADVERT_LATITUDE, number((uint32_t)45123456, 4)) && takes(ADVERT_LATITUDE, number((uint32_t)-45123456, 4)), "a latitude, north or south");
    check(takes(ADVERT_LATITUDE, number((uint32_t)90000000, 4)) && !takes(ADVERT_LATITUDE, number((uint32_t)90000001, 4)), "to 90 degrees");
    check(!takes(ADVERT_LATITUDE, number((uint32_t)-90000001, 4)), "either way");
    check(takes(ADVERT_LONGITUDE, number((uint32_t)-180000000, 4)) && !takes(ADVERT_LONGITUDE, number((uint32_t)180000001, 4)), "a longitude to 180");
}

static void test_lists() {
    uint8_t bad = 0;
    const Bytes good = value(BLUETOOTH_ENABLED, {1}) + value(NODE_NAME, text("terrace"));
    check(values_ok(good.data(), good.size(), bad) && bad == 0, "a list of two values");
    check(!values_ok(good.data(), 0, bad), "an empty list is not a change");
    check(!values_ok(good.data(), good.size() - 1, bad), "a list cut short");
    const Bytes unknown = value(BLUETOOTH_ENABLED, {1}) + value(0x0F, {1});
    check(!values_ok(unknown.data(), unknown.size(), bad) && bad == 0x0F, "a setting there is not, and which");
    const Bytes twice = value(BLUETOOTH_ENABLED, {1}) + value(BLUETOOTH_ENABLED, {0});
    check(!values_ok(twice.data(), twice.size(), bad) && bad == BLUETOOTH_ENABLED, "a setting twice");
    const Bytes wrong = value(NODE_NAME, text("ok")) + value(LORA_SPREADING, {99});
    check(!values_ok(wrong.data(), wrong.size(), bad) && bad == LORA_SPREADING, "a value the setting does not take, and which");
    // The settings of firmware updates have no number: nothing here names them.
    for (int id = 0x80; id < 0xFF; id++) { check(spec_of((uint8_t)id) == nullptr, "no setting above 0x7F"); }
}

static void test_read() {
    Board board;
    const uint8_t ids[] = { NODE_NAME, WIFI_PASSWORD, 0x0F, IFAC_PASSPHRASE, ETHERNET_ENABLED, LORA_BANDWIDTH };
    board.missing.insert(ETHERNET_ENABLED);
    uint8_t out[64];
    const size_t length = read_values(board, ids, sizeof(ids), out, sizeof(out));
    const Bytes expected = value(NODE_NAME, text("roof")) + value(WIFI_PASSWORD, {1}) + Bytes{0x0F, NOT_HERE}
                         + value(IFAC_PASSPHRASE, {0}) + Bytes{ETHERNET_ENABLED, NOT_HERE} + value(LORA_BANDWIDTH, number(125000, 4));
    check(Bytes(out, out + length) == expected, "values in the order asked; a secret as set or not; what is not there, marked");

    // As many as fit, whole.
    const size_t fits = read_values(board, ids, sizeof(ids), out, 9);
    check(Bytes(out, out + fits) == value(NODE_NAME, text("roof")) + value(WIFI_PASSWORD, {1}), "an answer holds whole values only");
    check(read_values(board, ids, sizeof(ids), out, 1) == 0, "or none");
}

// ── A change on trial ───────────────────────────────────────────────────────
static const Bytes CHANGE = value(BLUETOOTH_ENABLED, {1}) + value(NODE_NAME, text("terrace")) + value(WIFI_PASSWORD, text("new password"));

// A board with CHANGE set on it and the restart that follows done: on trial.
static void start_trial(Board& board, Manager& manager, uint16_t minutes = 0) {
    Manager before;
    before.begin(board, board, 100);
    check(before.set(CHANGE.data(), CHANGE.size(), minutes) == Reason::None, "a change is taken");
    before.loop(100 + RESTART_DELAY_S);
    board.power_cycle();
    manager.begin(board, board, 0);
}

static void test_confirmed() {
    Board board;
    Manager manager;
    manager.begin(board, board, 100);
    check(!manager.busy() && manager.phase() == Phase::None, "a node with no change in hand");

    check(manager.set(CHANGE.data(), CHANGE.size(), 0) == Reason::None, "a change is taken");
    check(manager.phase() == Phase::Armed && manager.busy(), "and the node is about to restart with it");
    check(board.stored[NODE_NAME] == text("terrace") && board.stored[BLUETOOTH_ENABLED] == Bytes{1}, "the new values are stored");
    check(!board.record.empty(), "and so is the record of the old ones");
    check(board.changes == 1, "the board is told once that it holds other values than it runs with");
    FwBundle::Status status = status_of(manager);
    check(status.state == State::SettingsRestarting && memcmp(status.update_id, manager.change_id(), 4) == 0, "the status says so, with the change's id");
    uint8_t hash[FwBundle::HASH_LENGTH];
    FwBundle::sha256(CHANGE.data(), CHANGE.size(), hash);
    check(memcmp(manager.change_id(), hash, 4) == 0, "the id is the start of the values' SHA-256");

    manager.loop(100 + RESTART_DELAY_S - 1);
    check(board.restarts == 0, "the restart waits for the answer to get out");
    manager.loop(100 + RESTART_DELAY_S);
    check(board.restarts == 1, "then the node restarts");

    board.power_cycle();
    Manager after;
    after.begin(board, board, 0);
    check(after.phase() == Phase::Trial && after.busy(), "after the restart the change is on trial");
    status = status_of(after);
    check(status.state == State::SettingsTrial && status.progress == TRIAL_MINUTES_DEFAULT, "for the default time");
    const uint8_t other[4] = { 1, 2, 3, 4 };
    check(after.confirm(other) == Reason::UnknownUpdate && after.phase() == Phase::Trial, "another change's confirmation is not taken");
    check(status_of(after).reason == Reason::UnknownUpdate, "and the status says why");
    check(after.confirm(after.change_id()) == Reason::None && after.phase() == Phase::None && !after.busy(), "its own is");
    check(status_of(after).state == State::Idle && status_of(after).reason == Reason::None, "and the node is at rest");

    after.loop(TRIAL_MINUTES_DEFAULT * 60 + 10);
    check(board.restarts == 1 && board.stored[NODE_NAME] == text("terrace"), "a confirmed change stays when the trial's time is over");
    board.power_cycle();
    Manager later;
    later.begin(board, board, 0);
    later.loop(1);
    check(later.phase() == Phase::None && board.restarts == 1 && board.stored[WIFI_PASSWORD] == text("new password"), "and at the next restart");
}

static void test_not_confirmed() {
    Board board;
    Manager manager;
    start_trial(board, manager, 30);
    check(manager.phase() == Phase::Trial && manager.minutes_left() == 30, "on trial for the time the change asked");
    manager.loop(29 * 60);
    check(board.restarts == 1 && manager.minutes_left() == 1, "the trial runs");
    manager.loop(30 * 60);
    check(board.restarts == 2, "when its time is over the node restarts");
    check(board.stored[NODE_NAME] == text("roof") && board.stored[BLUETOOTH_ENABLED] == Bytes{0}, "with the old values back");
    check(board.stored[WIFI_PASSWORD] == text("old password"), "a secret's too");
    check(manager.phase() == Phase::Reverted, "and it says the change was undone");
    manager.loop(30 * 60 + 5);
    check(board.restarts == 2, "once");

    board.power_cycle();
    Manager after;
    after.begin(board, board, 0);
    after.loop(1);
    check(after.phase() == Phase::Reverted && !after.busy() && board.restarts == 2, "the node is at rest after it");
    check((status_of(after).flags & FwBundle::FLAG_SETTINGS_REVERTED) != 0 && status_of(after).state == State::Idle, "and its status says the last change was undone");
    check(after.set(CHANGE.data(), CHANGE.size(), 0) == Reason::None, "a new change is taken");
    check((status_of(after).flags & FwBundle::FLAG_SETTINGS_REVERTED) == 0, "and that is no longer said");
}

static void test_restart_during_trial() {
    Board board;
    Manager manager;
    start_trial(board, manager);
    check(board.restarts == 1 && manager.phase() == Phase::Trial, "on trial");
    // The power goes, or the node crashes with the new values.
    board.power_cycle();
    Manager after;
    after.begin(board, board, 0);
    check(after.phase() == Phase::Reverted && after.busy(), "a restart during the trial is the trial's end");
    check(board.stored[NODE_NAME] == text("roof") && board.stored[WIFI_PASSWORD] == text("old password"), "the old values are back");
    after.loop(1);
    check(board.restarts == 2, "and the node restarts once more, to run with them");
    board.power_cycle();
    Manager then;
    then.begin(board, board, 0);
    then.loop(5);
    check(board.restarts == 2 && then.phase() == Phase::Reverted && !then.busy(), "and then stays up");
}

static void test_cancel() {
    Board board;
    Manager manager;
    start_trial(board, manager);
    const uint8_t other[4] = { 9, 9, 9, 9 };
    check(manager.cancel(other) == Reason::UnknownUpdate && manager.phase() == Phase::Trial, "another change's cancellation is not taken");
    manager.loop(50);
    check(manager.cancel(manager.change_id()) == Reason::None, "its own is");
    check(board.stored[NODE_NAME] == text("roof") && manager.phase() == Phase::Reverted, "the old values are back at once");
    check(status_of(manager).state == State::Restarting, "the status says the node restarts");
    check(board.changes == 2, "the board is told again: the trial's values are the ones it runs with");
    manager.loop(50 + RESTART_DELAY_S);
    check(board.restarts == 2, "and it does");
}

static void test_refused() {
    Board board;
    Manager manager;
    manager.begin(board, board, 10);
    const std::map<uint8_t, Bytes> before = board.stored;

    const Bytes wrong = value(NODE_NAME, text("ok")) + value(LORA_SPREADING, {99});
    check(manager.set(wrong.data(), wrong.size(), 0) == Reason::BadSetting, "a change with a value that is not taken is refused");
    FwBundle::Status status = status_of(manager);
    check(status.reason == Reason::BadSetting && status.progress == LORA_SPREADING, "the status names the setting");
    check(board.stored == before && board.live == before && board.record.empty() && !manager.busy(), "and nothing was changed, the good value neither");

    board.missing.insert(ETHERNET_ENABLED);
    const Bytes absent = value(NODE_NAME, text("ok")) + value(ETHERNET_ENABLED, {1});
    check(manager.set(absent.data(), absent.size(), 0) == Reason::BadSetting && status_of(manager).progress == ETHERNET_ENABLED,
          "a setting this board is without is refused, by name");
    check(board.stored == before && !manager.busy(), "and nothing was changed");

    manager.forget_reason();
    check(status_of(manager).reason == Reason::None, "the reason is the last settings command's only");

    board.record_fails = true;
    check(manager.set(CHANGE.data(), CHANGE.size(), 0) == Reason::Storage, "without a place for the record a change is refused");
    check(board.stored == before && !manager.busy() && manager.phase() == Phase::None, "and nothing was changed");
    board.record_fails = false;

    board.commit_fails = true;
    check(manager.set(CHANGE.data(), CHANGE.size(), 0) == Reason::Storage, "a board that does not store the values refuses the change");
    board.commit_fails = false;
    check(manager.phase() == Phase::None && !manager.busy() && board.live == before, "and is left as it was");
    check(board.changes == 0, "a refused change is none: the board is not told of one");

    check(manager.set(CHANGE.data(), CHANGE.size(), 0) == Reason::None, "a good change is taken");
    check(manager.set(CHANGE.data(), CHANGE.size(), 0) == Reason::Busy, "a second one meanwhile is not");
    check(manager.reboot() == Reason::Busy, "nor a restart");
}

static void test_reboot() {
    Board board;
    Manager manager;
    manager.begin(board, board, 10);
    check(manager.reboot() == Reason::None && manager.busy(), "a restart is taken");
    check(status_of(manager).state == State::Restarting, "the status says the node restarts");
    manager.loop(10 + RESTART_DELAY_S - 1);
    check(board.restarts == 0, "after the answer got out");
    manager.loop(10 + RESTART_DELAY_S);
    check(board.restarts == 1 && board.record.empty() && board.commits == 0 && board.changes == 0, "it restarts, and nothing else");

    Manager trial;
    Board second;
    start_trial(second, trial);
    check(trial.reboot() == Reason::Busy && second.restarts == 1, "no restart on command during a trial: it would be the trial's end");
}

static void test_minutes() {
    {
        Board board; Manager manager;
        start_trial(board, manager, 1);
        check(manager.minutes_left() == 1, "the shortest trial (1 minute in this test's build)");
    }
    {
        Board board; Manager manager;
        start_trial(board, manager, 60000);
        check(manager.minutes_left() == TRIAL_MINUTES_MAX, "the longest is a day");
    }
}

static void test_power_cut() {
    // The record is stored, and the power goes before the new values are:
    // on this board a commit reaches nothing.
    struct Cut : public Board {
        bool commit() override { return true; }
    } cut;
    Manager first;
    first.begin(cut, cut, 10);
    check(first.set(CHANGE.data(), CHANGE.size(), 0) == Reason::None, "a change is taken");
    cut.power_cycle();
    Manager second;
    second.begin(cut, cut, 0);
    check(second.phase() == Phase::Trial && cut.stored[NODE_NAME] == text("roof"), "the node comes up on trial, with the old values");
    cut.power_cycle();
    Manager third;
    third.begin(cut, cut, 0);
    third.loop(1);
    check(third.phase() == Phase::Reverted && cut.live[NODE_NAME] == text("roof"), "and the trial ends as any other, with the old values");
}

static void test_forget() {
    Board board;
    Manager manager;
    start_trial(board, manager);
    // The operator saves the setup page during the trial.
    board.live[NODE_NAME] = text("by hand");
    board.commit();
    manager.forget();
    check(manager.phase() == Phase::None && !manager.busy(), "the trial is over");
    board.power_cycle();
    Manager after;
    after.begin(board, board, 0);
    after.loop(TRIAL_MINUTES_DEFAULT * 60 + 1);
    check(board.restarts == 1 && board.stored[NODE_NAME] == text("by hand") && board.stored[BLUETOOTH_ENABLED] == Bytes{1},
          "and what the operator saved stands");
}

static void test_bad_record() {
    Board board;
    board.record = { RECORD_VERSION, (uint8_t)Phase::Trial, 0, 60, 1, 2, 3, 4, 0, 9, NODE_NAME };   // says 9 bytes of old values, has 1
    Manager manager;
    manager.begin(board, board, 0);
    manager.loop(1);
    check(manager.phase() == Phase::None && board.restarts == 0 && board.stored[NODE_NAME] == text("roof"), "a record that is not whole is no trial");

    board.record = { 99, (uint8_t)Phase::Trial, 0, 60, 1, 2, 3, 4, 0, 0 };
    Manager other;
    other.begin(board, board, 0);
    check(other.phase() == Phase::None, "nor is one of a version not known");
}

int main(int argc, char** argv) {
    if (argc > 1 && std::string(argv[1]) == "--table") {
        for (size_t i = 0; i < SPEC_COUNT; i++) {
            std::printf("0x%02x %s %lu %lu\n", SPECS[i].id, type_name(SPECS[i].type), (unsigned long)SPECS[i].low, (unsigned long)SPECS[i].high);
        }
        return 0;
    }
    if (sodium_init() < 0) { std::fprintf(stderr, "libsodium does not start\n"); return 1; }
    test_table();
    test_values();
    test_lists();
    test_read();
    test_confirmed();
    test_not_confirmed();
    test_restart_during_trial();
    test_cancel();
    test_refused();
    test_reboot();
    test_minutes();
    test_power_cut();
    test_forget();
    test_bad_record();
    if (failures) {
        std::fprintf(stderr, "test_node_settings: %d FAILED\n", failures);
        return 1;
    }
    std::printf("test_node_settings: all passed\n");
    return 0;
}
