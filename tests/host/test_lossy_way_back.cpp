// The way back over a way that loses packets (LxmfEndpoint.h, WayBack;
// RETICULUM_BEHAVIOUR.md §9, "The way back").
//
// A node hears two neighbours. The near one is the short way to the
// requester, three hops, but loses many packets, acknowledgements among
// them. The far one is heard well and holds a route to the requester five
// hops long that leads nowhere: the requester announced once, long ago, and
// what goes along that route is lost.
//
// One lost acknowledgement puts the node's route in doubt: it asks its
// neighbours, and takes the first answer from another neighbour than the
// failed route's. That is the far one's. Up to now the answers then went the
// far way and were all lost, and the node asked again ten minutes later at
// the soonest; the near neighbour's answer to that got through or not. In
// a simulation of this case a node spent most of its time on the far route.
//
// Now a route taken in doubt is on trial: the route it replaced is kept
// aside, and comes back when the first answer along the new one is not
// acknowledged. Acknowledged, the new route stays and what was kept aside
// goes, so that a node that was moved still finds its new way.
#include "harness.h"
#include "../../TelemetryResponder.h"

using RNS::Bytes;

static RNS::Identity node_identity(false), collector(false);
static Bytes collector_address;

static Bytes key(uint8_t first) {
    Bytes k;
    for (uint8_t i = 0; i < 64; i++) k << (uint8_t)(first + i);
    return k;
}

static void collect(Metrics::Sample& sample, Metrics::Battery& battery) { battery = {false, 0, false}; }
static uint8_t side_of(const RNS::Interface& interface) { return interface ? Metrics::Side::Lora : 0; }

// A telemetry request from the collector, signed and encrypted as LXMF does.
static Bytes request(double timestamp) {
    RNS::Destination own(node_identity, RNS::Type::Destination::OUT, RNS::Type::Destination::SINGLE, "lxmf", "delivery");
    RNS::Destination from(collector, RNS::Type::Destination::OUT, RNS::Type::Destination::SINGLE, "lxmf", "delivery");
    uint8_t list[128];
    LxmfLite::Writer w(list, sizeof(list));
    w.array(4); w.float64(timestamp); w.bin(nullptr, 0); w.bin(nullptr, 0);
    w.map(1); w.unsigned_int(LxmfLite::FIELD_COMMANDS); w.array(1); w.map(1);
    w.unsigned_int(LxmfLite::COMMAND_TELEMETRY_REQUEST); w.unsigned_int(0);
    Bytes hashed;
    hashed << own.hash() << from.hash() << Bytes(list, w.size());
    const Bytes signature = collector.sign(hashed + RNS::Identity::full_hash(hashed));
    Bytes content;
    content << from.hash() << signature << Bytes(list, w.size());
    RNS::Packet packet(own, content, RNS::Type::Packet::DATA, RNS::Type::Packet::CONTEXT_NONE,
                       RNS::Type::Transport::BROADCAST, RNS::Type::Packet::HEADER_1, {Bytes::NONE}, false);
    packet.pack();
    return packet.raw();
}

// An announce as a transport node passes it on: its own address in front,
// and the hops it had come when that node sent it.
static Bytes relayed(const Bytes& announce, const Bytes& transport_id, uint8_t hops) {
    Bytes raw;
    raw << (uint8_t)(0x40 | 0x10 | (announce.data()[0] & 0x0F)) << hops << transport_id << announce.mid(2);
    return raw;
}

// A neighbour's answer to a path request: the announce it holds, passed on
// as a path response.
static Bytes path_response(const Bytes& announce, const Bytes& transport_id, uint8_t hops) {
    return host::with_byte(relayed(announce, transport_id, hops), 2 + 16 + 16, RNS::Type::Packet::PATH_RESPONSE);
}

struct Frame {
    uint8_t type;       // 0: data, 3: proof
    Bytes   via;        // the transport node it is addressed through; empty when sent directly
    Bytes   destination;
    Bytes   raw;
};

static Frame frame(const Bytes& raw) {
    Frame f;
    const bool through = ((raw.data()[0] >> 6) & 0x01) == 1;
    f.type = raw.data()[0] & 0x03;
    f.via = through ? raw.mid(2, 16) : Bytes();
    f.destination = raw.mid(through ? 18 : 2, 16);
    f.raw = raw;
    return f;
}

// The answers to the collector among what was sent from `from` on.
static std::vector<Frame> answers(const host::Port& port, size_t from) {
    std::vector<Frame> found;
    for (size_t i = from; i < port.sent.size(); i++) {
        const Frame f = frame(port.sent[i]);
        if (f.type == 0 && f.destination == collector_address) found.push_back(f);
    }
    return found;
}

// The path requests for the collector among what was sent from `from` on.
static size_t path_requests(const host::Port& port, size_t from) {
    RNS::Destination path_request({RNS::Type::NONE}, RNS::Type::Destination::OUT, RNS::Type::Destination::PLAIN, "rnstransport", "path.request");
    size_t found = 0;
    for (size_t i = from; i < port.sent.size(); i++) {
        const Frame f = frame(port.sent[i]);
        if (f.type == 0 && f.via.empty() && f.destination == path_request.hash() && port.sent[i].mid(19, 16) == collector_address) found++;
    }
    return found;
}

// The collector's acknowledgement of an answer: its signature over the
// packet's hash, addressed to the start of that hash.
static Bytes acknowledgement(const Frame& answer) {
    Bytes hashable;
    hashable << (uint8_t)(answer.raw.data()[0] & 0x0F) << answer.raw.mid(answer.via.empty() ? 2 : 18);
    const Bytes hash = RNS::Identity::full_hash(hashable);
    Bytes raw;
    raw << (uint8_t)0x03 << (uint8_t)0x00 << hash.left(16) << (uint8_t)0x00 << collector.sign(hash);
    return raw;
}

int main() {
    node_identity.load_private_key(key(0x01));
    collector.load_private_key(key(0x41));

    host::Node node;
    const Bytes node_key = key(0x01);
    node.fs_impl->files["./transport_identity"] = std::vector<uint8_t>(node_key.data(), node_key.data() + node_key.size());
    auto& lora = node.add("lora");
    node.start();
    // A cheap stamp on the node's own path requests, so that one goes out
    // in the pass it is made in.
    RNS::Transport::path_request_stamp_value(RNS::NetStamp::cost(4));

    RNS::Destination collector_delivery(collector, RNS::Type::Destination::OUT, RNS::Type::Destination::SINGLE, "lxmf", "delivery");
    collector_address = collector_delivery.hash();

    telemetry::Settings settings = {};
    settings.name = "Lossy way back test";
    settings.requester_count = 1;
    memcpy(settings.requesters[0], collector_address.data(), LxmfLite::HASH_LENGTH);
    settings.side_of = side_of;
    CHECK(telemetry::begin(settings, collect), "telemetry starts");

    auto steps = [&](double seconds) {
        for (double t = 0; t < seconds; t += 0.5) { node.advance(0.5); RNS::Transport::loop(); telemetry::loop(); }
    };

    const Bytes near_neighbour = host::hex("11111111111111111111111111111111");
    const Bytes far_neighbour  = host::hex("22222222222222222222222222222222");

    // A request from the collector, and the answers sent for it within
    // `wait` seconds. Requests come more than a minute apart, as replies do.
    double requested = 1000.0;
    size_t mark = 0;
    auto ask = [&](double wait) {
        mark = lora.sent.size();
        requested += 100;
        lora.receive(request(requested));
        steps(wait);
        return answers(lora, mark);
    };

    // ── The collector announces once. The near neighbour passes it on; the
    //    far neighbour's copy, five hops, is the same announce: a replay. ──
    node.advance(2);
    const Bytes announce = host::announce_raw(collector, "lxmf", "delivery");
    lora.receive(relayed(announce, near_neighbour, 2));
    steps(2);
    lora.receive(relayed(announce, far_neighbour, 4));
    steps(2);
    CHECK(RNS::Transport::hops_to(collector_address) == 3, "the collector is three hops away, through the near neighbour");

    std::vector<Frame> sent = ask(5);
    CHECK(sent.size() == 1 && sent[0].via == near_neighbour, "the answer goes through the near neighbour");
    if (sent.size() == 1) lora.receive(acknowledgement(sent[0]));
    steps(70);

    // ── An answer whose acknowledgement is lost on the near way. ──
    sent = ask(5);
    CHECK(sent.size() == 1 && sent[0].via == near_neighbour, "the next answer goes the near way too");
    steps(70);
    CHECK(lxmf_endpoint::unacknowledged_answers() == 1, "its acknowledgement is lost: one answer unacknowledged");

    // ── The route is in doubt: the node asks its neighbours. The near one's
    //    answer is the failed route's and says nothing new; the far one's is
    //    taken. ──
    mark = lora.sent.size();
    requested += 100;
    lora.receive(request(requested));
    steps(4);
    CHECK(path_requests(lora, mark) == 1, "the node asks its neighbours for the way back");
    CHECK(answers(lora, mark).empty(), "and holds the answer meanwhile");
    lora.receive(path_response(announce, near_neighbour, 2));
    steps(1);
    CHECK(answers(lora, mark).empty(), "the near neighbour's answer is no answer to the doubt");
    lora.receive(path_response(announce, far_neighbour, 4));
    steps(3);
    sent = answers(lora, mark);
    CHECK(sent.size() == 1 && sent[0].via == far_neighbour, "the far neighbour's is taken: the answer goes the far way");
    CHECK(RNS::Transport::hops_to(collector_address) == 5, "five hops");
    CHECK(RNS::Transport::path_on_trial(collector_address), "that route is on trial");
    CHECK(lxmf_endpoint::route_doubts() == 1, "one route doubted");

    // ── The far route leads nowhere: that answer is not acknowledged. The
    //    node goes back to the near route at once. Up to now it kept the far
    //    one, and the next answers went the far way too. ──
    steps(70);
    sent = ask(5);
    CHECK(sent.size() == 1 && sent[0].via == near_neighbour, "not acknowledged along the far route: the next answer goes the near way again");
    CHECK(path_requests(lora, mark) == 0, "without asking anybody");
    CHECK(RNS::Transport::hops_to(collector_address) == 3 && !RNS::Transport::path_on_trial(collector_address),
          "the near route is back, and the far one gone");
    CHECK(RNS::Transport::select_all_paths(collector_address).size() == 1, "the one route the node has");
    CHECK(lxmf_endpoint::route_doubts() == 2, "the route dropped for it is counted");
    if (sent.size() == 1) lora.receive(acknowledgement(sent[0]));
    steps(70);
    sent = ask(5);
    CHECK(sent.size() == 1 && sent[0].via == near_neighbour, "and the near way carries the answers again");
    if (sent.size() == 1) lora.receive(acknowledgement(sent[0]));

    // ── A route that works stays. The near neighbour is gone for good (the
    //    node was moved, say): an answer goes unacknowledged, the node asks,
    //    the far neighbour answers, and this time its route works. ──
    steps(700);                                      // ten minutes since the node last asked
    sent = ask(5);
    CHECK(sent.size() == 1 && sent[0].via == near_neighbour, "moved: the answer goes the near way, and is lost");
    steps(70);
    mark = lora.sent.size();
    requested += 100;
    lora.receive(request(requested));
    steps(4);
    CHECK(path_requests(lora, mark) == 1, "unacknowledged: the node asks");
    lora.receive(path_response(announce, far_neighbour, 4));
    steps(3);
    sent = answers(lora, mark);
    CHECK(sent.size() == 1 && sent[0].via == far_neighbour, "and answers the far way");
    if (sent.size() == 1) lora.receive(acknowledgement(sent[0]));
    steps(70);
    sent = ask(5);
    CHECK(sent.size() == 1 && sent[0].via == far_neighbour, "acknowledged: the far route stays");
    CHECK(!RNS::Transport::path_on_trial(collector_address) && RNS::Transport::select_all_paths(collector_address).size() == 1,
          "on trial no longer, and the near route kept aside is gone");
    CHECK(lxmf_endpoint::route_doubts() == 3, "the doubt counted, nothing more");
    // An answer lost along it later brings nothing back: there is no trial.
    steps(70);
    sent = ask(5);
    CHECK(sent.size() == 1 && sent[0].via == far_neighbour, "a later unacknowledged answer does not bring the near route back");

    // ── A newer route taken during a trial ends it: what was kept aside
    //    goes. ──
    steps(700);
    node.advance(2);
    const Bytes newer = host::announce_raw(collector, "lxmf", "delivery");
    lora.receive(relayed(newer, near_neighbour, 2));             // the near neighbour is back
    steps(2);
    CHECK(RNS::Transport::hops_to(collector_address) == 3, "a newer announce: the near route is the one used");
    sent = ask(5);
    CHECK(sent.size() == 1 && sent[0].via == near_neighbour, "the answer goes the near way");
    steps(70);
    mark = lora.sent.size();
    requested += 100;
    lora.receive(request(requested));
    steps(4);
    CHECK(path_requests(lora, mark) == 1, "unacknowledged along it: the node asks");
    lora.receive(path_response(newer, far_neighbour, 4));
    steps(3);
    CHECK(RNS::Transport::path_on_trial(collector_address), "the far route is on trial");
    node.advance(2);
    lora.receive(relayed(host::announce_raw(collector, "lxmf", "delivery"), near_neighbour, 2));
    steps(2);
    CHECK(!RNS::Transport::path_on_trial(collector_address), "a newer announce taken ends the trial");
    CHECK(!RNS::Transport::end_trial(collector_address, false) && RNS::Transport::hops_to(collector_address) == 3,
          "and nothing kept aside comes back");

    return host::report("test_lossy_way_back");
}
