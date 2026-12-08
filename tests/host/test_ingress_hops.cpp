// An announce that ingress control holds (RETICULUM_BEHAVIOUR.md §1) is kept
// as it arrived, and goes through inbound processing again when it is let
// in. It was kept with the node's own hop already counted:
// Transport::inbound() wrote the hop count into the buffer it was given,
// which is the one held. So the announce came back a hop farther than it
// was. It was passed on so; if a path response for its destination had been
// taken meanwhile, it was refused as older and farther, and not passed on;
// and from as far as LoRa's distance limit, it was dropped as too far.
#include "harness.h"
#include <Cryptography/Random.h>

using RNS::Bytes;

static Bytes path_request(const Bytes& destination_hash) {
    return host::plain_raw("rnstransport", "path.request", destination_hash + RNS::Cryptography::random(16));
}

// The announce a destination sends in answer to a path request.
static Bytes path_response_raw(RNS::Identity& identity, const char* app, const char* aspect) {
    RNS::Destination dest(identity, RNS::Type::Destination::IN, RNS::Type::Destination::SINGLE, app, aspect);
    RNS::Transport::deregister_destination(dest);
    RNS::Packet packet = dest.announce(Bytes(), true, {RNS::Type::NONE}, Bytes(), false);
    if (packet.raw().size() == 0) packet.pack();
    return packet.raw();
}

// What an announce says, without its header: the same when passed on.
static Bytes payload(const Bytes& raw) {
    RNS::Packet packet(RNS::Destination(RNS::Type::NONE), raw);
    return packet.unpack() ? packet.data() : Bytes();
}

// The hop count an announce with this payload was passed on with on a port,
// or -1 if it was not.
static int passed_on_hops(const host::Port& port, const Bytes& announce_payload) {
    for (const Bytes& raw : port.sent) {
        RNS::Packet packet(RNS::Destination(RNS::Type::NONE), raw);
        if (packet.unpack() && packet.packet_type() == RNS::Type::Packet::ANNOUNCE && packet.data() == announce_payload) {
            return packet.hops();
        }
    }
    return -1;
}

int main() {
    host::Node node;
    auto& lora = node.add("lora");
    auto& wan = node.add("wan", true);
    node.start();
    // LoRa's distance limit, as the firmware sets it (RETICULUM_BEHAVIOUR.md §10).
    RNS::Transport::path_table_max_hops(4);

    // A flood on LoRa: announces for new destinations, ten a second, from
    // 4 hops away, the farthest LoRa takes. A source this young floods above
    // 3 a second.
    std::vector<Bytes> flood;
    for (int i = 0; i < 12; i++) {
        RNS::Identity identity;
        RNS::Destination dest({RNS::Type::NONE});
        lora.receive(host::with_byte(host::announce_raw(identity, "test", "flood", &dest), 1, 3));
        flood.push_back(dest.hash());
        node.advance(0.1);
    }
    std::vector<Bytes> held_far;
    for (const Bytes& hash : flood) {
        if (!RNS::Transport::has_path(hash)) held_far.push_back(hash);
    }
    CHECK(!held_far.empty(), "a flood: its announces are held");

    // Two neighbours announce during the flood (hop count 0 as sent).
    RNS::Identity x_identity, y_identity;
    RNS::Destination x({RNS::Type::NONE}), y({RNS::Type::NONE});
    Bytes x_announce = host::announce_raw(x_identity, "test", "x", &x);
    Bytes y_announce = host::announce_raw(y_identity, "test", "y", &y);
    const Bytes x_payload = payload(x_announce), y_payload = payload(y_announce);
    lora.receive(x_announce);
    lora.receive(y_announce);
    CHECK(!RNS::Transport::has_path(x.hash()) && !RNS::Transport::has_path(y.hash()), "their announces are held too");

    // While y's is held, a device on the LAN asks for y, and y answers.
    lora.receive(path_request(y.hash()));
    node.advance(1);
    lora.receive(path_response_raw(y_identity, "test", "y"));
    CHECK(RNS::Transport::has_path(y.hash()) && RNS::Transport::hops_to(y.hash()) == 1, "y's path response is taken: 1 hop");

    // The flood over, the held announces are let in, the nearest first.
    node.run_for(60);
    CHECK(RNS::Transport::has_path(x.hash()), "x's announce is let in");
    CHECK(RNS::Transport::hops_to(x.hash()) == 1, "x is 1 hop away, as its announce said when it arrived");
    CHECK(passed_on_hops(wan, x_payload) == 1, "x's announce is passed on with 1 hop");
    CHECK(passed_on_hops(wan, y_payload) == 1, "y's announce is passed on with 1 hop, though its path response came first");
    CHECK(RNS::Transport::hops_to(y.hash()) == 1, "y is still 1 hop away");

    // One is let in every 5 seconds: by now all of them.
    node.run_for(60);
    size_t taken_far = 0;
    for (const Bytes& hash : held_far) {
        if (RNS::Transport::has_path(hash) && RNS::Transport::hops_to(hash) == 4) taken_far++;
    }
    CHECK(taken_far == held_far.size(), "announces held at 4 hops, the distance limit, are taken at 4 hops");
    CHECK(RNS::Transport::ingress_held_count() == 0, "and nothing is held any more");

    return host::report("test_ingress_hops");
}
