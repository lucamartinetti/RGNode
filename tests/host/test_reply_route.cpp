// The way back to somebody the node answers (LxmfEndpoint.h, WayBack;
// RETICULUM_BEHAVIOUR.md §9, "The way back").
//
// A node answers a telemetry requester along the route it has to it. When
// the node is moved, or the neighbour that route goes through is gone, the
// requests still arrive, through another neighbour, and the answers went on
// along the old route until it ran out a day later: every request made that
// route count as fresh.
//
// Now an answer asks for an acknowledgement. The node answers by the route
// of the requester's newest announce, as Reticulum does (RETICULUM_BEHAVIOUR.md
// §16). While the last answer went unacknowledged it keeps that route only,
// asks its neighbours for a newer one, no more than once in ten minutes, and
// holds the answer up to ten seconds for it. A route whose answers are
// acknowledged is left alone, and a route is never dropped for want of an
// acknowledgement alone.
//
// Each reply also says what the way back was (TELEMETRY.md, "The
// values"): the hops, the next hop and the side of the route it went by, the
// age of the announce that route came with, and how many answers went
// unacknowledged and routes were doubted for it since the node started.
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

// The values of the last reply: the responder sets the way back before it
// asks for the rest.
static Metrics::Sample last_reply;

static void collect(Metrics::Sample& sample, Metrics::Battery& battery) {
    last_reply = sample;
    sample.set(Metrics::No::Boots, 7);
    battery = {true, 87, false};
}

static uint8_t side_of(const RNS::Interface& interface) { return interface ? Metrics::Side::Lora : 0; }

// The way back as the last reply has it; -1 for a value it does not have.
struct Way {
    int64_t hops = -1, next_hop = -1, side = -1, age_minutes = -1, unacknowledged = -1, doubts = -1;
};

static Way way_of(const Metrics::Sample& sample) {
    namespace No = Metrics::No;
    Way back;
    sample.get(No::ReplyRouteHops, back.hops);
    sample.get(No::ReplyRouteNextHop, back.next_hop);
    sample.get(No::ReplyRouteSide, back.side);
    sample.get(No::ReplyRouteAgeMinutes, back.age_minutes);
    sample.get(No::RepliesUnacknowledged, back.unacknowledged);
    sample.get(No::RouteDoubts, back.doubts);
    return back;
}

// The way back, were a reply written now with the requester's time `at`.
static Way way_now(double at) {
    Metrics::Sample sample;
    telemetry::Requester requester;
    requester.address = collector_address;
    telemetry::way_back(sample, requester, at);
    return way_of(sample);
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

// A neighbour's answer to a path request: the announce it holds, passed on
// as a path response.
static Bytes path_response(const Bytes& announce, const Bytes& transport_id, uint8_t hops) {
    const Bytes raw = relayed(announce, transport_id, hops);
    return host::with_byte(raw, 2 + 16 + 16, RNS::Type::Packet::PATH_RESPONSE);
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
    settings.side_of = side_of;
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

    // ── With no route there is no way back to tell of ──
    Way back = way_now(RNS::Utilities::OS::time());
    CHECK(back.hops < 0 && back.next_hop < 0 && back.side < 0 && back.age_minutes < 0,
          "with no route a reply has no hops, next hop, side or age");
    CHECK(back.unacknowledged == 0 && back.doubts == 0, "and counts no unacknowledged answer and no doubt");

    // ── The node hears the collector through a neighbour and answers that way ──
    lora.receive(relayed(next_announce(node), old_neighbour, 1));
    steps(2);
    CHECK(RNS::Transport::hops_to(collector_address) == 2, "the collector is two hops away, through the neighbour");

    // The age is the announce's, on the collector's clock: the time in its
    // request, and what has passed since.
    const double now = RNS::Utilities::OS::time();
    back = way_now(now + 600);
    CHECK(back.hops == 2 && back.next_hop == 0x11111111 && back.side == Metrics::Side::Lora,
          "the way back is two hops, through the neighbour, on LoRa");
    CHECK(back.age_minutes == 10, "by an announce ten minutes old, ten minutes on");
    CHECK(way_now(now).age_minutes == 0 && way_now(now - 30).age_minutes == 0,
          "an announce from now, or a little after by the requester's clock, is no minutes old");
    CHECK(way_now(1000.0).age_minutes < 0 && way_now(1000.0).hops == 2,
          "a request on another clock than the announce's gives no age, and the rest");

    size_t mark = lora.sent.size();
    lora.receive(request(1000.0));
    steps(5);
    std::vector<Frame> sent = answers(lora, mark);
    CHECK(sent.size() == 1 && sent[0].via == old_neighbour, "the answer goes through that neighbour");
    CHECK(path_requests(lora, mark) == 0, "and the node asks nobody for the path");
    back = way_of(last_reply);
    CHECK(back.hops == 2 && back.next_hop == 0x11111111 && back.side == Metrics::Side::Lora && back.age_minutes < 0,
          "the reply says so (its request is not on the announce's clock: no age)");

    // ── The node is moved: that answer is never acknowledged. The collector's
    //    next announce reaches it through a gateway, farther away. ──
    steps(70);
    CHECK(lxmf_endpoint::unacknowledged_answers() == 1, "the answer is counted as unacknowledged once it times out");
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
    back = way_of(last_reply);
    CHECK(back.hops == 4 && back.next_hop == 0x22222222, "the reply says it went four hops, through the gateway");
    CHECK(back.unacknowledged == 1 && back.doubts == 1, "after one unacknowledged answer and the one route it dropped");

    // ── Unacknowledged again, and no newer announce has come: the node asks
    //    its neighbours and holds the answer for what they say. ──
    steps(70);
    mark = lora.sent.size();
    lora.receive(request(1200.0));
    steps(4);
    CHECK(path_requests(lora, mark) == 1, "it asks for the collector's path");
    CHECK(answers(lora, mark).empty(), "and holds the answer meanwhile");
    CHECK(lxmf_endpoint::route_doubts() == 2, "the route in doubt is counted");
    lora.receive(relayed(next_announce(node), relay, 2));
    steps(3);
    sent = answers(lora, mark);
    CHECK(sent.size() == 1 && sent[0].via == relay, "the answer goes by the announce that came");
    CHECK(RNS::Transport::hops_to(collector_address) == 3, "which is the one route left");
    back = way_of(last_reply);
    CHECK(back.hops == 3 && back.next_hop == 0x33333333 && back.side == Metrics::Side::Lora,
          "after the doubt the reply says it went by the new route, three hops through the relay");
    CHECK(back.unacknowledged == 2 && back.doubts == 3, "after two unacknowledged answers, a doubt, and the doubted route dropped");

    // ── That answer is acknowledged: the route works. A newer announce
    //    comes through a far relay: as in Reticulum, the next answer goes by
    //    it, though it is longer. The older route is kept beside it, and
    //    nobody is asked. ──
    if (sent.size() == 1) lora.receive(acknowledgement(sent[0]));
    steps(700);                                          // and ten minutes pass since the node last asked
    lora.receive(relayed(next_announce(node), far_relay, 5));
    steps(2);
    mark = lora.sent.size();
    lora.receive(request(1300.0));
    steps(5);
    sent = answers(lora, mark);
    CHECK(sent.size() == 1 && sent[0].via == far_relay, "the answer goes by the newest announce, though it came by a longer way");
    CHECK(path_requests(lora, mark) == 0, "and nobody is asked");
    CHECK(RNS::Transport::select_all_paths(collector_address).size() == 2, "both routes are kept");
    back = way_of(last_reply);
    CHECK(back.hops == 6 && back.next_hop == 0x44444444, "the reply says it went the far way");
    CHECK(back.unacknowledged == 2 && back.doubts == 3, "an acknowledged answer counts nothing");

    // ── Unacknowledged, and a newer announce has come since, through the
    //    gateway: the newest announce's route is the one kept. It is not
    //    the route that answer took, so it gets its try: nobody is asked,
    //    though the node last asked more than ten minutes ago, and the
    //    answer does not wait. ──
    steps(70);
    lora.receive(relayed(next_announce(node), gateway, 3));
    steps(2);
    mark = lora.sent.size();
    lora.receive(request(1400.0));
    steps(5);
    sent = answers(lora, mark);
    CHECK(sent.size() == 1 && sent[0].via == gateway, "the answer goes by the newest announce");
    CHECK(path_requests(lora, mark) == 0, "a route that has not failed is tried before anybody is asked");
    CHECK(RNS::Transport::select_all_paths(collector_address).size() == 1, "the other routes are dropped");

    // ── Unacknowledged by that route too, with nothing newer to be had: now
    //    the node asks, waits, and answers by the route it has. A route is
    //    not dropped for want of an acknowledgement. ──
    steps(70);
    mark = lora.sent.size();
    lora.receive(request(1500.0));
    steps(4);
    CHECK(path_requests(lora, mark) == 1, "the route left failed: it asks the neighbours");
    CHECK(answers(lora, mark).empty(), "and holds the answer");
    steps(10);
    sent = answers(lora, mark);
    CHECK(sent.size() == 1 && sent[0].via == gateway, "then answers by the route it has");
    CHECK(RNS::Transport::has_path(collector_address), "which it keeps");

    // ── Still unacknowledged a minute later: it asked a minute ago and does
    //    not ask again, and the answer does not wait. ──
    steps(70);
    mark = lora.sent.size();
    lora.receive(request(1550.0));
    steps(5);
    sent = answers(lora, mark);
    CHECK(sent.size() == 1 && sent[0].via == gateway, "a minute later the answer goes at once");
    CHECK(path_requests(lora, mark) == 0, "the node asked a minute ago and does not ask again");

    // ── What the neighbours answer a path request with is the announce they
    //    hold, and the node has usually heard that one already. Without
    //    more it is a replay, and the node would keep the route that failed
    //    until the collector's next announce. Asked in doubt, the node takes
    //    it, as LXMF on Reticulum takes what answers after dropping a path. ──
    steps(70);
    const Bytes held = next_announce(node);              // every neighbour holds this announce
    lora.receive(relayed(held, far_relay, 5));
    steps(2);
    mark = lora.sent.size();
    lora.receive(request(1600.0));
    steps(5);
    sent = answers(lora, mark);
    CHECK(sent.size() == 1 && sent[0].via == far_relay, "the answer goes by the announce heard, through the far relay");

    steps(700);                                          // unacknowledged, and ten minutes since it last asked
    mark = lora.sent.size();
    lora.receive(request(1700.0));
    steps(4);
    CHECK(path_requests(lora, mark) == 1, "unacknowledged again, it asks the neighbours");
    lora.receive(relayed(held, gateway, 1));             // the same announce passed on again: a replay, as ever
    steps(1);
    CHECK(answers(lora, mark).empty(), "a heard announce that is no path response changes nothing");
    // The neighbour of the route in doubt answers too, from what it holds,
    // and usually first. That says nothing new: the doubt stays open for
    // another neighbour.
    lora.receive(path_response(held, far_relay, 5));
    steps(1);
    CHECK(answers(lora, mark).empty() && RNS::Transport::path_doubted(collector_address),
          "the path response of the route in doubt is not an answer: the node goes on waiting");
    lora.receive(path_response(held, relay, 2));
    steps(2);
    sent = answers(lora, mark);
    CHECK(sent.size() == 1 && sent[0].via == relay, "a neighbour's path response is taken, though its announce was heard before");
    CHECK(RNS::Transport::hops_to(collector_address) == 3, "and is the one route left");
    lora.receive(path_response(held, gateway, 1));       // a second answer, with fewer hops
    steps(1);
    CHECK(RNS::Transport::hops_to(collector_address) == 3, "the first answer ended the doubt: a second one is a replay again");

    // Acknowledged: no doubt, and a heard announce stays a replay, path
    // response or not.
    if (sent.size() == 1) lora.receive(acknowledgement(sent[0]));
    steps(70);
    lora.receive(path_response(held, old_neighbour, 1));
    steps(1);
    mark = lora.sent.size();
    lora.receive(request(1800.0));
    steps(5);
    sent = answers(lora, mark);
    CHECK(sent.size() == 1 && sent[0].via == relay, "without doubt a heard announce is not taken, as a path response either");
    CHECK(path_requests(lora, mark) == 0, "and nobody is asked");

    // ── An answer that comes after the ten seconds, within two minutes, is
    //    still taken, and the next answer goes by it. ──
    steps(700);
    mark = lora.sent.size();
    lora.receive(request(1900.0));
    steps(14);
    sent = answers(lora, mark);
    CHECK(path_requests(lora, mark) == 1 && sent.size() == 1 && sent[0].via == relay, "nobody answers in ten seconds: the answer goes by the route it has");
    steps(30);
    lora.receive(path_response(held, gateway, 3));
    steps(60);
    mark = lora.sent.size();
    lora.receive(request(2000.0));
    steps(5);
    sent = answers(lora, mark);
    CHECK(sent.size() == 1 && sent[0].via == gateway, "a neighbour's late answer is the route of the next answer");
    CHECK(path_requests(lora, mark) == 0, "without asking again");
    CHECK(RNS::Transport::path_on_trial(collector_address), "on trial until the answer along it is acknowledged, or not");
    if (sent.size() == 1) lora.receive(acknowledgement(sent[0]));
    steps(120);
    lora.receive(path_response(held, old_neighbour, 1));
    steps(1);
    CHECK(RNS::Transport::hops_to(collector_address) == 4, "two minutes after asking, the doubt is over");
    mark = lora.sent.size();
    lora.receive(request(2100.0));
    steps(5);
    sent = answers(lora, mark);
    CHECK(sent.size() == 1 && sent[0].via == gateway && !RNS::Transport::path_on_trial(collector_address),
          "acknowledged, the route stays and is on trial no longer");
    if (sent.size() == 1) lora.receive(acknowledgement(sent[0]));

    // ── An updater sends many messages between two answers. One that comes
    //    while an answer waits for a newer route must not make the route
    //    count as heard from: Transport takes a path heard from since a path
    //    request was made as that request's answer, and would not send it. ──
    lxmf_endpoint::WayBack way;
    // As before any answer: the collector was heard from, so the route in
    // hand counts as fresh and the answer goes by it once.
    RNS::Transport::heard_from(collector_address, lora.iface);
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
    CHECK(sent.size() == 1 && sent[0].via == gateway, "then the answer goes once, by the route the node has");
    CHECK(path_requests(lora, mark) == 0, "which counts as heard from: it is not asked for again");

    // ── The collector next to the node: no next hop ──
    lora.receive(next_announce(node));
    steps(2);
    back = way_now(RNS::Utilities::OS::time());
    CHECK(back.hops == 1 && back.next_hop == 0 && back.side == Metrics::Side::Lora && back.age_minutes == 0,
          "a neighbour's way back is one hop, with no next hop");

    return host::report("test_reply_route");
}
