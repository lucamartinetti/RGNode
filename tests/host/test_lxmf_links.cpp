// Links to the node's own LXMF address (LXMF_LINKS.md): who keeps a place,
// and what a message that cannot be checked may hold up. The node's own code
// (LxmfEndpoint.h, TelemetryResponder.h) with this test as every peer.
//
// Each of these went wrong in the feature as first written:
//
// - a link request took the place of a link that was still being set up, or
//   was up and had not yet said whose it was: whoever sent three requests
//   kept a listed peer's link from ever answering;
// - a message under a listed address whose key the node does not have waits
//   twenty seconds for the key, and a request the node could check was
//   turned away meanwhile;
// - while it waited, the links were not looked after: a stranger's link
//   outlived its half minute for as long as such messages kept coming;
// - a request whose link closed between its check and its acknowledgement
//   was dropped with an exception, after it had been counted as answered.
//
// A scenario runs in a process of its own (the node's state is static).
#include "harness.h"
#include "../../TelemetryResponder.h"

#include <sys/wait.h>
#include <unistd.h>

#include <map>
#include <string>
#include <vector>

using RNS::Bytes;

namespace {

host::Node* node;
host::Port* lora;
RNS::Identity node_identity(false);
std::map<std::string, RNS::Identity> who;      // c and u, whom the node lists, and s, a stranger
std::map<std::string, Bytes> address;
Bytes own_address;
std::vector<Bytes> link_ids;                   // link_ids[n - 1]: the link asked for n-th
std::vector<std::string> logged;

Bytes key(uint8_t first) {
    Bytes k;
    for (uint8_t i = 0; i < 64; i++) k << (uint8_t)(first + i);
    return k;
}

// The values of the last reply: the responder sets the way back before it
// asks for the rest.
Metrics::Sample last_reply;

void collect(Metrics::Sample& sample, Metrics::Battery& battery) {
    last_reply = sample;
    sample.set(Metrics::No::Boots, 7);
    battery = {true, 87, false};
}

uint8_t side_of(const RNS::Interface& interface) { return interface ? Metrics::Side::Lora : 0; }

bool has(uint8_t number) {
    int64_t value;
    return last_reply.get(number, value);
}

int64_t value_of(uint8_t number) {
    int64_t value = -1;
    last_reply.get(number, value);
    return value;
}

void on_log(const char* msg, RNS::LogLevel) { logged.push_back(msg); }

bool said(const char* what) {
    for (const std::string& line : logged) {
        if (line.find(what) != std::string::npos) return true;
    }
    return false;
}

void start() {
    node_identity.load_private_key(key(0x01));
    uint8_t first = 0x41;
    for (const char* name : {"c", "u", "s"}) {
        who[name] = RNS::Identity(false);
        who[name].load_private_key(key(first));
        first += 0x20;
    }
    node = new host::Node();
    const Bytes node_key = key(0x01);
    node->fs_impl->files["./transport_identity"] = std::vector<uint8_t>(node_key.data(), node_key.data() + node_key.size());
    lora = &node->add("lora");
    node->start();
    RNS::loglevel(RNS::LOG_VERBOSE);
    RNS::setLogCallback(on_log);

    telemetry::Settings settings = {};
    settings.name = "Links test";
    settings.requester_count = 2;
    int i = 0;
    for (const char* name : {"c", "u"}) {
        RNS::Destination delivery(who[name], RNS::Type::Destination::OUT, RNS::Type::Destination::SINGLE, "lxmf", "delivery");
        address[name] = delivery.hash();
        memcpy(settings.requesters[i++], delivery.hash().data(), LxmfLite::HASH_LENGTH);
    }
    settings.side_of = side_of;
    telemetry::begin(settings, collect);
    own_address = lxmf_endpoint::address();
}

// The node's end of the n-th link; none when it keeps no such link.
RNS::Link at_node(int n) {
    for (const RNS::Link& link : RNS::Transport::get_active_links()) {
        if (link.link_id() == link_ids[n - 1] && link.status() != RNS::Type::Link::CLOSED) return link;
    }
    return {RNS::Type::NONE};
}

Bytes on_link(int n, uint8_t context, const Bytes& content) {
    Bytes raw;
    raw << (uint8_t)0x0c << (uint8_t)0x00 << link_ids[n - 1] << context << content;
    return raw;
}

// A link request. True when the node took it.
bool open() {
    RNS::Destination to(node_identity, RNS::Type::Destination::OUT, RNS::Type::Destination::SINGLE, "lxmf", "delivery");
    RNS::Identity ephemeral(true);
    Bytes request = ephemeral.get_public_key();
    request << Bytes("\x20\x01\xf4", 3);       // AES-256-CBC, MTU 500
    RNS::Packet packet(to, request, RNS::Type::Packet::LINKREQUEST, RNS::Type::Packet::CONTEXT_NONE,
                       RNS::Type::Transport::BROADCAST, RNS::Type::Packet::HEADER_1, {Bytes::NONE}, false);
    packet.pack();
    link_ids.push_back(RNS::Link::link_id_from_lr_packet(packet));
    lora->receive(packet.raw());
    return (bool)at_node((int)link_ids.size());
}

// The packet that brings the n-th link up: the round-trip time its other
// end measured (1.75 s, a slow path: Reticulum then expects a keepalive
// every six minutes).
void up(int n) {
    RNS::Link link = at_node(n);
    if (!link) return;
    const double rtt = 1.75;
    uint8_t packed[9] = {0xcb};
    uint64_t bits;
    memcpy(&bits, &rtt, 8);
    for (int i = 0; i < 8; i++) packed[1 + i] = (uint8_t)(bits >> (56 - 8 * i));
    lora->receive(on_link(n, RNS::Type::Packet::LRRTT, link.encrypt(Bytes(packed, 9))));
}

// The n-th link's other end shows that it is `name`.
void show(int n, const char* name) {
    RNS::Link link = at_node(n);
    if (!link) return;
    const Bytes public_key = who[name].get_public_key();
    lora->receive(on_link(n, RNS::Type::Packet::LINKIDENTIFY,
                          link.encrypt(public_key + who[name].sign(link_ids[n - 1] + public_key))));
}

// The n-th link's other end closes it.
void close(int n) {
    RNS::Link link = at_node(n);
    if (!link) return;
    lora->receive(on_link(n, RNS::Type::Packet::LINKCLOSE, link.encrypt(link_ids[n - 1])));
}

// A telemetry request under `author`'s address, signed by `signer`, over the
// n-th link; n = 0: in a packet of its own.
void request(int n, const char* author, double timestamp, const char* signer = nullptr) {
    uint8_t list[128];
    LxmfLite::Writer w(list, sizeof(list));
    w.array(4); w.float64(timestamp); w.bin(nullptr, 0); w.bin(nullptr, 0);
    w.map(1); w.unsigned_int(LxmfLite::FIELD_COMMANDS); w.array(1); w.map(1);
    w.unsigned_int(LxmfLite::COMMAND_TELEMETRY_REQUEST); w.unsigned_int(0);
    Bytes hashed;
    hashed << own_address << address[author] << Bytes(list, w.size());
    const Bytes signature = who[signer ? signer : author].sign(hashed + RNS::Identity::full_hash(hashed));
    Bytes content;
    content << address[author] << signature << Bytes(list, w.size());
    if (n == 0) {
        RNS::Destination to(node_identity, RNS::Type::Destination::OUT, RNS::Type::Destination::SINGLE, "lxmf", "delivery");
        RNS::Packet packet(to, content, RNS::Type::Packet::DATA, RNS::Type::Packet::CONTEXT_NONE,
                           RNS::Type::Transport::BROADCAST, RNS::Type::Packet::HEADER_1, {Bytes::NONE}, false);
        packet.pack();
        lora->receive(packet.raw());
        return;
    }
    RNS::Link link = at_node(n);
    if (!link) return;
    lora->receive(on_link(n, RNS::Type::Packet::CONTEXT_NONE, link.encrypt(own_address + content)));
}

// What the node sent since the last look: answers on the n-th link (data on
// it that is neither keepalive nor close), or, n = 0, packets to an address.
int sent(int n, const Bytes& to = {Bytes::NONE}) {
    int count = 0;
    for (const Bytes& raw : lora->sent) {
        if (raw.size() < 19) continue;
        const uint8_t flags = raw.data()[0];
        const size_t at = (flags & 0x40) ? 18 : 2;
        if (raw.size() < at + 17 || (flags & 3) != 0) continue;
        const uint8_t dest_type = (flags >> 2) & 3;
        const Bytes dest = raw.mid(at, 16);
        if (n > 0 && dest_type == 3 && dest == link_ids[n - 1] && raw.data()[at + 16] == RNS::Type::Packet::CONTEXT_NONE) count++;
        if (n == 0 && dest_type == 0 && dest == to) count++;
    }
    return count;
}

// One pass of the main loop.
void pass() { node->jobs(); telemetry::loop(); }
// Time moves on, the loop running.
void run(double seconds) {
    for (double t = 0; t < seconds; t += 0.5) { node->advance(0.5); pass(); }
}
// Two seconds: the node takes a message a step a pass, and an answer on a
// link waits a quarter of a second after the link's other end has shown who
// it is.
void settle() {
    for (int i = 0; i < 16; i++) { node->advance(0.125); pass(); }
}

// ── The scenarios ───────────────────────────────────────────────────────────

// A stranger's requests while a listed peer's link is being set up.
void being_set_up() {
    CHECK(open(), "the collector's link request is taken");                // 1
    CHECK(open() && open(), "two more, a stranger's, have room");          // 2, 3
    CHECK(!open(), "a fourth is turned down: nothing has had its time");   // 4
    CHECK((bool)at_node(1), "the collector's link keeps its place");
    up(1); show(1, "c"); request(1, "c", 1000.0);
    settle();
    CHECK(sent(1) == 1, "and its request is answered on it");
    // On a link the reply takes no route: it says where the link is, and
    // has no hops, next hop or age.
    namespace No = Metrics::No;
    CHECK(value_of(No::ReplyRouteSide) == Metrics::Side::Lora, "the reply says it went out on the link's side");
    CHECK(!has(No::ReplyRouteHops) && !has(No::ReplyRouteNextHop) && !has(No::ReplyRouteAgeMinutes),
          "with no hops, next hop or age");
    CHECK(value_of(No::RepliesUnacknowledged) == 0 && value_of(No::RouteDoubts) == 0, "and the two counts, at 0");
}

// ... and while it is up and has not yet said whose it is.
void not_yet_shown() {
    CHECK(open(), "the collector's link request is taken");                // 1
    up(1);
    CHECK(open() && open(), "two more, a stranger's, have room");          // 2, 3
    up(2); up(3);
    CHECK(!open(), "a fourth is turned down");                             // 4
    CHECK((bool)at_node(1), "the collector's link keeps its place");
    show(1, "c"); request(1, "c", 1000.0);
    settle();
    CHECK(sent(1) == 1, "and its request is answered on it");
}

// A link that did not come up in half a minute gives its place.
void never_came_up() {
    CHECK(open() && open() && open(), "three requests, and no link comes up");   // 1, 2, 3
    run(lxmf_endpoint::LINK_SETUP_S + 1);
    CHECK(open(), "half a minute on, a fourth has room");                        // 4
    CHECK(!at_node(1), "in the place of the oldest");
    up(4); show(4, "c"); request(4, "c", 1000.0);
    settle();
    CHECK(sent(4) == 1, "and is answered");
}

// A message under a listed address whose key the node does not have, over a
// stranger's link: the node waits for the key. A request it can check does
// not wait with it.
void unchecked_on_a_link() {
    CHECK(open(), "a stranger's link");                                    // 1
    up(1); request(1, "c", 900.0, "s");
    settle();
    CHECK(telemetry::replies() == 0 && sent(1) == 0, "its message under the collector's address is not answered");
    CHECK(open(), "the collector's link");                                 // 2
    up(2); show(2, "c"); request(2, "c", 1000.0);
    settle();
    CHECK(sent(2) == 1, "the collector's own request is answered at once");
    CHECK(!said("busy with another request"), "and was not turned away");
}

// The same in a packet, under the other listed address.
void unchecked_in_a_packet() {
    request(0, "u", 900.0, "s");
    settle();
    CHECK(telemetry::replies() == 0, "a message under a listed address, with no key to check it by, is not answered");
    CHECK(open(), "the collector's link");                                 // 1
    up(1); show(1, "c"); request(1, "c", 1000.0);
    settle();
    CHECK(sent(1) == 1, "the collector's own request is answered at once");
    CHECK(!said("busy with another request"), "and was not turned away");
}

// Messages that cannot be checked, with always one more on its way, keep a
// request in hand at every pass of the loop. The links are looked after all
// the same.
void looked_after() {
    CHECK(open(), "a stranger's link");                                    // 1
    up(1);
    run(12);
    for (int i = 0; i < 60; i++) {
        request(0, "u", 900.0 + i, "s");
        run(0.5);
    }
    CHECK(telemetry::replies() == 0, "nothing was answered");
    CHECK(!at_node(1), "a link that showed nobody is closed after its half minute, with a request in hand");
}

// The link closes between the request's check and its acknowledgement.
void closed_in_between() {
    lora->receive(host::announce_raw(who["c"], "lxmf", "delivery"));
    settle();
    lora->sent.clear();
    CHECK(open(), "the collector's link");                                 // 1
    up(1); show(1, "c"); request(1, "c", 1000.0);
    pass();                                                                // checked
    close(1);
    settle();
    CHECK(!said("Request dropped"), "the request is not dropped");
    CHECK(telemetry::replies() == 1 && sent(0, address["c"]) == 1, "its answer goes in a packet");
}

int scenario(const char* name, void (*body)()) {
    std::fflush(stdout);
    std::fflush(stderr);
    const pid_t child = fork();
    if (child == 0) {
        host::failures() = 0;      // the scenario's own
        start();
        body();
        if (host::failures() > 0) {
            std::fprintf(stderr, "  in %s; the node's log:\n", name);
            for (const std::string& line : logged) {
                if (line.find("[LXMF]") != std::string::npos || line.find("[Telemetry]") != std::string::npos) std::fprintf(stderr, "    %s\n", line.c_str());
            }
        }
        std::fflush(stderr);
        _exit(host::failures() == 0 ? 0 : 1);
    }
    int status = 0;
    waitpid(child, &status, 0);
    return WIFEXITED(status) && WEXITSTATUS(status) == 0 ? 0 : 1;
}

}  // namespace

int main() {
    CHECK(scenario("being set up", being_set_up) == 0, "a link that is being set up keeps its place");
    CHECK(scenario("not yet shown", not_yet_shown) == 0, "a link that has not yet said whose it is keeps its place");
    CHECK(scenario("never came up", never_came_up) == 0, "a link that never came up gives its place");
    CHECK(scenario("unchecked on a link", unchecked_on_a_link) == 0, "a message that cannot be checked, on a link, holds nothing up");
    CHECK(scenario("unchecked in a packet", unchecked_in_a_packet) == 0, "a message that cannot be checked, in a packet, holds nothing up");
    CHECK(scenario("looked after", looked_after) == 0, "the links are looked after with a request in hand");
    CHECK(scenario("closed in between", closed_in_between) == 0, "a request whose link closed is answered in a packet");
    return host::report("test_lxmf_links");
}
