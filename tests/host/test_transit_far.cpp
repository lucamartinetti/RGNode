// Which frames the node sends for others are far (RETICULUM_BEHAVIOUR.md §11):
// both their ends more than one hop away. Only those can be held back by the
// airtime limit for traffic passing through; the node's own frames, and those
// to or from its LoRa neighbours and its Bluetooth, LAN or backbone clients,
// never are.
#include "harness.h"
#include <Link.h>
#include <Cryptography/Random.h>

#include <algorithm>

using RNS::Bytes;

static Bytes announce(RNS::Identity& identity, const char* aspect, uint8_t hops, RNS::Destination* out = nullptr) {
    Bytes raw = host::announce_raw(identity, "test", aspect, out);
    return host::with_byte(raw, 1, (uint8_t)(hops - 1));
}

static Bytes with_hops(const Bytes& raw, uint8_t sender_hops) { return host::with_byte(raw, 1, (uint8_t)(sender_hops - 1)); }

// A data packet for dest, sent to this node as the next hop (header type 2).
static Bytes data_via_node(const RNS::Destination& dest, uint8_t sender_hops) {
    uint8_t head[2] = {0x40 | 0x10, 0};
    return with_hops(Bytes(head, 2) + RNS::Transport::identity().hash() + dest.hash() + Bytes("\x00", 1) + RNS::Cryptography::random(40), sender_hops);
}

static Bytes link_request_via_node(const RNS::Destination& to, uint8_t sender_hops) {
    uint8_t sig[3] = {0x20, 0x01, 0xF4};
    RNS::Packet packet(to, RNS::Cryptography::random(64) + Bytes(sig, 3), RNS::Type::Packet::LINKREQUEST);
    packet.pack();
    Bytes raw = packet.raw();
    uint8_t head[2] = {(uint8_t)(raw[0] | 0x40 | 0x10), raw[1]};
    return with_hops(Bytes(head, 2) + RNS::Transport::identity().hash() + raw.mid(2), sender_hops);
}

// A data packet on a link, from the side that asked for it.
static Bytes on_link(const Bytes& link_id, uint8_t sender_hops) {
    uint8_t head[2] = {0x0C, 0};   // header type 1, LINK destination, DATA
    return with_hops(Bytes(head, 2) + link_id + Bytes("\x00", 1) + RNS::Cryptography::random(40), sender_hops);
}

static Bytes proof_for(const Bytes& truncated_hash, uint8_t sender_hops) {
    uint8_t head[2] = {0x03, 0};
    return with_hops(Bytes(head, 2) + truncated_hash + Bytes("\x00", 1) + RNS::Cryptography::random(64), sender_hops);
}

// The stamp work, which path requests can wait for, runs in Transport::loop();
// the jobs in Transport::jobs().
static void run_loop(host::Node& node, double seconds) {
    for (double t = 0; t < seconds; t += 0.05) {
        RNS::Transport::loop();
        node.advance(0.05);
        if ((int)(t * 20) % 5 == 0) node.jobs();
    }
}

static RNS::Packet unpacked(const Bytes& raw) {
    RNS::Packet p(RNS::Destination(RNS::Type::NONE), raw);
    p.unpack();
    return p;
}

static bool mentions(const Bytes& raw, const Bytes& what) {
    return std::search(raw.data(), raw.data() + raw.size(), what.data(), what.data() + what.size()) != raw.data() + raw.size();
}

// The far tag of the frames sent on the port since `from` that mention
// `what`: 1 all far, 0 none far, -1 none sent, 2 mixed.
static int far_of(const host::Port& port, size_t from, const Bytes& what) {
    int seen = -1;
    for (size_t i = from; i < port.sent.size(); i++) {
        if (!mentions(port.sent[i], what)) continue;
        int f = port.sent_far[i] ? 1 : 0;
        seen = seen == -1 ? f : (seen == f ? f : 2);
    }
    return seen;
}

int main() {
    host::Node node;
    auto& lora = node.add("lora");
    auto& wan = node.add("wan", true);
    node.start();
    // A cheap stamp on path requests. One waits for its stamp for 15 seconds
    // and is then given up, and on a slow machine the full stamp was not
    // always made in that time: the test is not about hashing speed.
    RNS::Transport::path_request_stamp_value(RNS::NetStamp::cost(4));

    // Two destinations on the LoRa side: a neighbour, and one 3 hops away.
    RNS::Identity near_identity, far_identity;
    RNS::Destination near({RNS::Type::NONE}), far({RNS::Type::NONE});
    size_t wan_from = wan.sent.size();
    lora.receive(announce(near_identity, "near", 1, &near));
    lora.receive(announce(far_identity, "far", 3, &far));
    RNS::Destination near_out(near_identity, RNS::Type::Destination::OUT, RNS::Type::Destination::SINGLE, "test", "near");
    RNS::Destination far_out(far_identity, RNS::Type::Destination::OUT, RNS::Type::Destination::SINGLE, "test", "far");
    RNS::Transport::deregister_destination(near_out);
    RNS::Transport::deregister_destination(far_out);
    CHECK(RNS::Transport::has_path(near.hash()) && RNS::Transport::has_path(far.hash()), "both have a route");

    // ── Announces passed on ───────────────────────────────────────────────
    node.run_for(20);
    CHECK(far_of(wan, wan_from, near.hash()) == 0, "a neighbour's announce, passed on: near");
    CHECK(far_of(wan, wan_from, far.hash()) == 1, "an announce from 3 hops away, passed on: far");

    // ── The node's own ────────────────────────────────────────────────────
    RNS::Identity own_identity;
    RNS::Destination own(own_identity, RNS::Type::Destination::IN, RNS::Type::Destination::SINGLE, "test", "own");
    size_t lora_from = lora.sent.size();
    own.announce();
    CHECK(far_of(lora, lora_from, own.hash()) == 0, "the node's own announce: near");

    // ── Packets passed on, by how far each end is ─────────────────────────
    // From the backbone to LoRa. A sender 1 hop away is a backbone client.
    lora_from = lora.sent.size();
    Bytes from_client = data_via_node(far, 1);
    wan.receive(from_client);
    CHECK(far_of(lora, lora_from, far.hash()) == 0, "from a client 1 hop away to 3 hops: near");

    lora_from = lora.sent.size();
    Bytes between_far = data_via_node(far, 3);
    wan.receive(between_far);
    CHECK(far_of(lora, lora_from, far.hash()) == 1, "from 3 hops away to 3 hops away: far");

    lora_from = lora.sent.size();
    wan.receive(data_via_node(near, 3));
    CHECK(far_of(lora, lora_from, near.hash()) == 0, "from 3 hops away to a neighbour: near");

    // ── Proofs going back ─────────────────────────────────────────────────
    wan_from = wan.sent.size();
    Bytes th = unpacked(between_far).getTruncatedHash();
    lora.receive(proof_for(th, 3));
    CHECK(far_of(wan, wan_from, th) == 1, "the proof from 3 hops away to a sender 3 hops away: far");

    wan_from = wan.sent.size();
    th = unpacked(from_client).getTruncatedHash();
    lora.receive(proof_for(th, 3));
    CHECK(far_of(wan, wan_from, th) == 0, "the proof back to a client 1 hop away: near");

    // ── Links ─────────────────────────────────────────────────────────────
    lora_from = lora.sent.size();
    Bytes request_far = link_request_via_node(far_out, 3);
    wan.receive(request_far);
    CHECK(far_of(lora, lora_from, far.hash()) == 1, "a link request between two far ends: far");
    Bytes link_far = RNS::Link::link_id_from_lr_packet(unpacked(request_far));
    lora_from = lora.sent.size();
    wan.receive(on_link(link_far, 3));
    CHECK(far_of(lora, lora_from, link_far) == 1, "traffic on that link: far");

    lora_from = lora.sent.size();
    Bytes request_near = link_request_via_node(near_out, 3);
    wan.receive(request_near);
    CHECK(far_of(lora, lora_from, near.hash()) == 0, "a link request to a neighbour: near");
    Bytes link_near = RNS::Link::link_id_from_lr_packet(unpacked(request_near));
    lora_from = lora.sent.size();
    wan.receive(on_link(link_near, 3));
    CHECK(far_of(lora, lora_from, link_near) == 0, "traffic on a link to a neighbour: near");

    // ── Path requests passed on ───────────────────────────────────────────
    // Every transport node sends a request on as its own, so each arrives
    // from one hop away. One that another transport passed on names it:
    // whoever asked is beyond it, far. One straight from an end device names
    // none: near.
    auto path_request = [](const Bytes& destination, const Bytes& transport_id) {
        return host::plain_raw("rnstransport", "path.request", destination + transport_id + RNS::Cryptography::random(16));
    };
    Bytes unknown_a = RNS::Cryptography::random(16), unknown_b = RNS::Cryptography::random(16);
    wan_from = wan.sent.size();
    lora.receive(path_request(unknown_a, Bytes()));
    run_loop(node, 20);
    CHECK(far_of(wan, wan_from, unknown_a) == 0, "a path request from an end device, passed on: near");

    wan_from = wan.sent.size();
    lora.receive(path_request(unknown_b, RNS::Cryptography::random(16)));
    run_loop(node, 20);
    CHECK(far_of(wan, wan_from, unknown_b) == 1, "a path request another transport passed on, passed on: far");

    // The node's own path request.
    Bytes unknown_c = RNS::Cryptography::random(16);
    wan_from = wan.sent.size();
    RNS::Transport::request_path(unknown_c);
    run_loop(node, 20);
    CHECK(far_of(wan, wan_from, unknown_c) == 0, "the node's own path request: near");

    // Nothing is left marked far after a send.
    CHECK(!RNS::Transport::sending_far(), "the mark is cleared after each frame");

    return host::report("test_transit_far");
}
