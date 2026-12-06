// The way back to somebody the node answers (LxmfEndpoint.h, WayBack;
// RETICULUM_BEHAVIOUR.md §9, "The way back").
//
// A node answers a telemetry requester along the route it has to it. When
// the node is moved, or the neighbour that route goes through is gone, the
// requests still arrive, through another neighbour, and the answers went on
// along the old route until it ran out a day later: every request made that
// route count as fresh.
//
// Now an answer asks for an acknowledgement. While the last one went
// unacknowledged the node keeps to the requester's newest announce, as
// Reticulum does, asks its neighbours for a newer one, no more than once in
// ten minutes, and holds the answer up to ten seconds for it. A route whose
// answers are acknowledged is left alone, and a route is never dropped for
// want of an acknowledgement alone.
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

static void collect(Metrics::Sample& sample, Metrics::Battery& battery) {
    sample.set(Metrics::No::Boots, 7);
    battery = {true, 87, false};
}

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

// The collector's next announce, a second or more after its last, so that
// it is the newer of the two.
static Bytes next_announce(host::Node& node) {
    node.advance(2);
    return host::announce_raw(collector, "lxmf", "delivery");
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
    // in the pass it is made in and the test is not about hashing speed.
    RNS::Transport::path_request_stamp_value(RNS::NetStamp::cost(4));

    RNS::Destination collector_delivery(collector, RNS::Type::Destination::OUT, RNS::Type::Destination::SINGLE, "lxmf", "delivery");
    collector_address = collector_delivery.hash();

    telemetry::Settings settings = {};
    settings.name = "Way back test";
    settings.requester_count = 1;
    memcpy(settings.requesters[0], collector_address.data(), LxmfLite::HASH_LENGTH);
    CHECK(telemetry::begin(settings, collect), "telemetry starts");

    auto steps = [&](double seconds) {
        // Transport's whole loop, as on a board: its jobs, and the stamps
        // on the node's own path requests.
        for (double t = 0; t < seconds; t += 0.5) { node.advance(0.5); RNS::Transport::loop(); telemetry::loop(); }
    };

    // Four neighbours that pass the collector's announces on.
    const Bytes old_neighbour = host::hex("11111111111111111111111111111111");
    const Bytes gateway       = host::hex("22222222222222222222222222222222");
    const Bytes relay         = host::hex("33333333333333333333333333333333");
    const Bytes far_relay     = host::hex("44444444444444444444444444444444");

    // ── The node hears the collector through a neighbour and answers that way ──
    lora.receive(relayed(next_announce(node), old_neighbour, 1));
    steps(2);
    CHECK(RNS::Transport::hops_to(collector_address) == 2, "the collector is two hops away, through the neighbour");

    size_t mark = lora.sent.size();
    lora.receive(request(1000.0));
    steps(5);
    std::vector<Frame> sent = answers(lora, mark);
    CHECK(sent.size() == 1 && sent[0].via == old_neighbour, "the answer goes through that neighbour");
    CHECK(path_requests(lora, mark) == 0, "and the node asks nobody for the path");

    // ── The node is moved: that answer is never acknowledged. The collector's
    //    next announce reaches it through a gateway, farther away. ──
    steps(70);
    lora.receive(relayed(next_announce(node), gateway, 3));
    steps(2);

    mark = lora.sent.size();
    lora.receive(request(1100.0));
    steps(5);
    sent = answers(lora, mark);
    CHECK(sent.size() == 1, "the next request is answered once");
    CHECK(sent.size() == 1 && sent[0].via == gateway, "through the gateway the newer announce came by, not the old neighbour");
    CHECK(path_requests(lora, mark) == 0, "without asking: a newer announce had come already");
    CHECK(RNS::Transport::hops_to(collector_address) == 4, "the old route is gone");

    // ── Unacknowledged again, and no newer announce has come: the node asks
    //    its neighbours and holds the answer for what they say. ──
    steps(70);
    mark = lora.sent.size();
    lora.receive(request(1200.0));
    steps(4);
    CHECK(path_requests(lora, mark) == 1, "it asks for the collector's path");
    CHECK(answers(lora, mark).empty(), "and holds the answer meanwhile");
    lora.receive(relayed(next_announce(node), relay, 2));
    steps(3);
    sent = answers(lora, mark);
    CHECK(sent.size() == 1 && sent[0].via == relay, "the answer goes by the announce that came");
    CHECK(RNS::Transport::hops_to(collector_address) == 3, "which is the one route left");

    // ── That answer is acknowledged: the route works. With a second, newer
    //    route through a far relay, nothing changes: the nearer one is used,
    //    both are kept, nobody is asked. ──
    if (sent.size() == 1) lora.receive(acknowledgement(sent[0]));
    steps(70);
    lora.receive(relayed(next_announce(node), far_relay, 5));
    steps(2);
    mark = lora.sent.size();
    lora.receive(request(1300.0));
    steps(5);
    sent = answers(lora, mark);
    CHECK(sent.size() == 1 && sent[0].via == relay, "an acknowledged route is used again, though a newer announce came by a longer one");
    CHECK(path_requests(lora, mark) == 0, "and nobody is asked");
    CHECK(RNS::Transport::hops_to(collector_address) == 3, "both routes are kept");

    // ── Unacknowledged: the newest announce's route is the one kept. The
    //    node asked less than ten minutes ago, so it does not ask again, and
    //    the answer does not wait. ──
    steps(70);
    mark = lora.sent.size();
    lora.receive(request(1400.0));
    steps(5);
    sent = answers(lora, mark);
    CHECK(sent.size() == 1 && sent[0].via == far_relay, "the answer goes by the newest announce");
    CHECK(path_requests(lora, mark) == 0, "the node asked a few minutes ago and does not ask again");

    // ── Ten minutes on and still unacknowledged, with nothing newer to be
    //    had: the node asks again, waits, and answers by the route it has. A
    //    route is not dropped for want of an acknowledgement. ──
    steps(700);
    mark = lora.sent.size();
    lora.receive(request(1500.0));
    steps(4);
    CHECK(path_requests(lora, mark) == 1, "ten minutes on it asks again");
    CHECK(answers(lora, mark).empty(), "and holds the answer");
    steps(10);
    sent = answers(lora, mark);
    CHECK(sent.size() == 1 && sent[0].via == far_relay, "then answers by the route it has");
    CHECK(RNS::Transport::has_path(collector_address), "which it keeps");

    // ── An updater sends many messages between two answers. One that comes
    //    while an answer waits for a newer route must not make the route
    //    count as heard from: Transport takes a path heard from since a path
    //    request was made as that request's answer, and would not send it. ──
    lxmf_endpoint::WayBack way;
    RNS::Packet answer(collector_delivery, Bytes("an answer"), RNS::Type::Packet::DATA, RNS::Type::Packet::CONTEXT_NONE,
                       RNS::Type::Transport::BROADCAST, RNS::Type::Packet::HEADER_1, {Bytes::NONE}, true);
    mark = lora.sent.size();
    answer.send();
    lxmf_endpoint::sent(collector_address, way, answer);
    CHECK(!lxmf_endpoint::unacknowledged(way), "an answer just sent is not yet unacknowledged");
    // A proof is addressed to the start of the hash of the packet it proves.
    // One addressed elsewhere does not acknowledge this answer, whatever it
    // signs: a proof is checked against the receipt it is addressed to only.
    sent = answers(lora, mark);
    CHECK(sent.size() == 1, "the answer went out");
    if (sent.size() == 1) lora.receive(host::flipped(acknowledgement(sent[0]), 2));
    steps(70);
    CHECK(lxmf_endpoint::unacknowledged(way), "one nobody acknowledged is, also after a proof addressed to another packet");

    mark = lora.sent.size();
    lxmf_endpoint::heard(collector_address, way, lora.iface);
    lxmf_endpoint::heard(collector_address, way, lora.iface);
    CHECK(lxmf_endpoint::awaiting_route(collector_address, way), "the next answer waits for a newer route");
    steps(1);
    lxmf_endpoint::heard(collector_address, way, lora.iface);
    steps(3);
    CHECK(path_requests(lora, mark) == 1, "the path request goes out, once, though more messages came meanwhile");
    CHECK(lxmf_endpoint::awaiting_route(collector_address, way), "and the answer still waits");
    steps(10);
    CHECK(!lxmf_endpoint::awaiting_route(collector_address, way), "until ten seconds have passed");

    mark = lora.sent.size();
    RNS::Packet late(collector_delivery, Bytes("a late answer"), RNS::Type::Packet::DATA, RNS::Type::Packet::CONTEXT_NONE,
                     RNS::Type::Transport::BROADCAST, RNS::Type::Packet::HEADER_1, {Bytes::NONE}, true);
    late.send();
    sent = answers(lora, mark);
    CHECK(sent.size() == 1 && sent[0].via == far_relay, "then the answer goes once, by the route the node has");
    CHECK(path_requests(lora, mark) == 0, "which counts as heard from: it is not asked for again");

    return host::report("test_reply_route");
}
