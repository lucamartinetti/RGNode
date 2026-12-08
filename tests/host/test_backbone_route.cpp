// What the backbone hands to a gateway goes out by radio
// (RETICULUM_BEHAVIOUR.md §3, "What the backbone hands to the node goes
// out by radio").
//
// A node uses the route of a destination's newest announce
// (RETICULUM_BEHAVIOUR.md §16), so when that came on the backbone, the
// backbone route is the one used. For what the node's radio side sends,
// that is what a backbone is for.
//
// A destination can be heard both ways: by radio through a relay, and on the
// backbone, because another gateway far off puts its announces on the wider
// network. The backbone's server then makes this node the next hop for it,
// meaning the radio side. Until 2.0.4 the node picked its backbone route for
// that packet too, saw that it led back where the packet came from, and
// dropped it; and it left the server's route request unanswered, the
// requester being its own next hop. The radio route was never used.
//
// Now what came in on the backbone is sent, and a route request from there
// answered, with the best route that is not on the backbone, if there is one.
#include "harness.h"
#include <Cryptography/Random.h>

#include <algorithm>

using RNS::Bytes;

static Bytes with_hops(const Bytes& raw, uint8_t sender_hops) { return host::with_byte(raw, 1, (uint8_t)(sender_hops - 1)); }

// An announce as a transport node passes it on: its own address in front,
// and the hops it had come when that node sent it.
static Bytes relayed(const Bytes& announce, const Bytes& transport_id, uint8_t hops) {
    Bytes raw;
    raw << (uint8_t)(0x40 | 0x10 | (announce.data()[0] & 0x0F)) << hops << transport_id << announce.mid(2);
    return raw;
}

// A data packet for a destination, sent to this node as the next hop.
static Bytes data_via_node(const Bytes& destination_hash, uint8_t sender_hops) {
    uint8_t head[2] = {0x40 | 0x10, 0};
    return with_hops(Bytes(head, 2) + RNS::Transport::identity().hash() + destination_hash + Bytes("\x00", 1) + RNS::Cryptography::random(40), sender_hops);
}

static Bytes link_request_via_node(const RNS::Destination& to, uint8_t sender_hops) {
    uint8_t sig[3] = {0x20, 0x01, 0xF4};
    RNS::Packet packet(to, RNS::Cryptography::random(64) + Bytes(sig, 3), RNS::Type::Packet::LINKREQUEST);
    packet.pack();
    Bytes raw = packet.raw();
    uint8_t head[2] = {(uint8_t)(raw[0] | 0x40 | 0x10), raw[1]};
    return with_hops(Bytes(head, 2) + RNS::Transport::identity().hash() + raw.mid(2), sender_hops);
}

static Bytes proof_for(const Bytes& truncated_hash, uint8_t sender_hops) {
    uint8_t head[2] = {0x03, 0};
    return with_hops(Bytes(head, 2) + truncated_hash + Bytes("\x00", 1) + RNS::Cryptography::random(64), sender_hops);
}

// A route request as a transport node sends it: the destination, its own
// address, and a tag.
static Bytes path_request(const Bytes& destination_hash, const Bytes& requester) {
    return host::plain_raw("rnstransport", "path.request", destination_hash + requester + RNS::Cryptography::random(16));
}

static RNS::Packet unpacked(const Bytes& raw) {
    RNS::Packet p(RNS::Destination(RNS::Type::NONE), raw);
    p.unpack();
    return p;
}

struct Frame {
    uint8_t type;       // 0: data, 1: announce, 2: link request, 3: proof
    uint8_t hops;
    Bytes   via;        // the transport node it is addressed through; empty when sent directly
    Bytes   destination;
    uint8_t context;
};

static Frame frame(const Bytes& raw) {
    Frame f;
    const bool through = ((raw.data()[0] >> 6) & 0x01) == 1;
    f.type = raw.data()[0] & 0x03;
    f.hops = raw.data()[1];
    f.via = through ? raw.mid(2, 16) : Bytes();
    f.destination = raw.mid(through ? 18 : 2, 16);
    f.context = raw.data()[through ? 34 : 18];
    return f;
}

// The frames of one type for a destination among what was sent from `from` on.
static std::vector<Frame> sent_to(const host::Port& port, size_t from, const Bytes& destination, uint8_t type) {
    std::vector<Frame> found;
    for (size_t i = from; i < port.sent.size(); i++) {
        const Frame f = frame(port.sent[i]);
        if (f.type == type && f.destination == destination) found.push_back(f);
    }
    return found;
}

// The answers to a route request for a destination among what was sent from
// `from` on: its announce, passed on as a path response.
static std::vector<Frame> answers(const host::Port& port, size_t from, const Bytes& destination) {
    std::vector<Frame> found;
    for (const Frame& f : sent_to(port, from, destination, 1)) {
        if (f.context == RNS::Type::Packet::PATH_RESPONSE) found.push_back(f);
    }
    return found;
}

// The stamp work, which route requests can wait for, runs in
// Transport::loop(); the jobs in Transport::jobs().
static void run_loop(host::Node& node, double seconds) {
    for (double t = 0; t < seconds; t += 0.05) {
        RNS::Transport::loop();
        node.advance(0.05);
        if ((int)(t * 20) % 5 == 0) node.jobs();
    }
}

static size_t routes(const Bytes& destination_hash, bool on_backbone) {
    size_t found = 0;
    for (const auto& entry : RNS::Transport::select_all_paths(destination_hash)) {
        RNS::Interface heard_on = RNS::Transport::find_interface_from_hash(entry.receiving_interface);
        if (heard_on && heard_on.is_backbone() == on_backbone) found++;
    }
    return found;
}

int main() {
    host::Node node;
    auto& lora = node.add("lora");
    auto& wan = node.add("wan", true);
    node.start();

    const Bytes relay = RNS::Cryptography::random(16);    // a transport node in radio range
    const Bytes server = RNS::Cryptography::random(16);   // the backbone's server

    // ── A destination heard both ways ─────────────────────────────────────
    // By radio through the relay, three hops away.
    RNS::Identity roof_identity;
    RNS::Destination roof({RNS::Type::NONE});
    lora.receive(relayed(host::announce_raw(roof_identity, "test", "roof", &roof), relay, 2));
    RNS::Destination roof_out(roof_identity, RNS::Type::Destination::OUT, RNS::Type::Destination::SINGLE, "test", "roof");
    RNS::Transport::deregister_destination(roof_out);
    CHECK(routes(roof.hash(), false) == 1, "heard by radio: one route there");

    // The radio side uses it, which lets its announces in from the backbone.
    lora.receive(data_via_node(roof.hash(), 1));
    run_loop(node, 5);

    // Its next announce comes over the wider network: five hops, on the backbone.
    node.advance(2);
    wan.receive(relayed(host::announce_raw(roof_identity, "test", "roof"), server, 4));
    run_loop(node, 5);
    CHECK(routes(roof.hash(), true) == 1, "heard on the backbone as well");
    CHECK(routes(roof.hash(), false) == 1, "the radio route is kept beside it");
    CHECK(RNS::Transport::next_hop(roof.hash()) == server, "the backbone route ranks first");

    // ── From the radio side: by the backbone, as before ───────────────────
    size_t wan_from = wan.sent.size(), lora_from = lora.sent.size();
    lora.receive(data_via_node(roof.hash(), 1));
    std::vector<Frame> out = sent_to(wan, wan_from, roof.hash(), 0);
    CHECK(out.size() == 1 && out[0].via == server, "what the radio side sends goes by the backbone");
    CHECK(sent_to(lora, lora_from, roof.hash(), 0).empty(), "and not out by radio again");

    // ── From the backbone: by radio ───────────────────────────────────────
    wan_from = wan.sent.size(); lora_from = lora.sent.size();
    const Bytes handed = data_via_node(roof.hash(), 3);
    wan.receive(handed);
    out = sent_to(lora, lora_from, roof.hash(), 0);
    CHECK(out.size() == 1, "what the backbone hands over goes out by radio");
    CHECK(out.size() == 1 && out[0].via == relay, "through the relay the destination was heard from");
    CHECK(sent_to(wan, wan_from, roof.hash(), 0).empty(), "and not back to the backbone");

    // Its proof finds the way back to the backbone.
    wan_from = wan.sent.size();
    const Bytes th = unpacked(handed).getTruncatedHash();
    lora.receive(proof_for(th, 3));
    CHECK(sent_to(wan, wan_from, th, 3).size() == 1, "the proof of it goes back to the backbone");

    // A link request likewise.
    lora_from = lora.sent.size(); wan_from = wan.sent.size();
    wan.receive(link_request_via_node(roof_out, 3));
    out = sent_to(lora, lora_from, roof.hash(), 2);
    CHECK(out.size() == 1 && out[0].via == relay, "a link request from the backbone goes out by radio");
    CHECK(sent_to(wan, wan_from, roof.hash(), 2).empty(), "and not back to the backbone");

    // ── The backbone asks for the route ───────────────────────────────────
    wan_from = wan.sent.size(); lora_from = lora.sent.size();
    wan.receive(path_request(roof.hash(), server));
    run_loop(node, 10);
    out = answers(wan, wan_from, roof.hash());
    CHECK(out.size() == 1, "a route request from the backbone's server is answered");
    CHECK(out.size() == 1 && out[0].hops == 3, "with the radio route: three hops");
    CHECK(answers(lora, lora_from, roof.hash()).empty(), "the answer goes to the one who asked only");

    // ── A destination heard on the backbone alone ─────────────────────────
    // Nothing to send it on that is not the way it came: dropped, as before.
    RNS::Identity far_identity;
    RNS::Destination far({RNS::Type::NONE});
    Bytes far_announce = host::announce_raw(far_identity, "test", "far", &far);
    RNS::Destination far_out(far_identity, RNS::Type::Destination::OUT, RNS::Type::Destination::SINGLE, "test", "far");
    RNS::Transport::deregister_destination(far_out);
    lora.receive(path_request(far.hash(), Bytes()));   // the radio side asks for it, which lets its announce in
    run_loop(node, 5);
    wan.receive(relayed(far_announce, server, 4));
    run_loop(node, 5);
    CHECK(routes(far.hash(), true) == 1 && routes(far.hash(), false) == 0, "another is heard on the backbone alone");
    wan_from = wan.sent.size(); lora_from = lora.sent.size();
    wan.receive(data_via_node(far.hash(), 3));
    CHECK(sent_to(wan, wan_from, far.hash(), 0).empty() && sent_to(lora, lora_from, far.hash(), 0).empty(),
          "a packet for it from the backbone goes nowhere");
    wan.receive(path_request(far.hash(), server));
    run_loop(node, 10);
    CHECK(answers(wan, wan_from, far.hash()).empty(), "and the server's request for it is not answered: it is the next hop");

    return host::report("test_backbone_route");
}
