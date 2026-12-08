// Reticulum 1.6.2 requires network stamps (RETICULUM_BEHAVIOUR.md §8): it
// drops path requests and announces without a good one, and sends none of
// its own without one. So does the node, as built: an announce of its own
// waits for its stamp, and a path request of its own that cannot have one
// is not sent.
#include "harness.h"
#include <NetStamp.h>
#include <Cryptography/Random.h>

using RNS::Bytes;

static Bytes unstamped_path_request(const Bytes& destination_hash) {
    return host::plain_raw("rnstransport", "path.request", destination_hash + RNS::Cryptography::random(16));
}

// The announces for a destination among what was sent, and how many of them
// end in a stamp extension.
static void announces_of(const host::Port& port, const Bytes& destination_hash, size_t& all, size_t& stamped) {
    all = stamped = 0;
    for (const Bytes& raw : port.sent) {
        RNS::Packet packet(RNS::Destination(RNS::Type::NONE), raw);
        if (!packet.unpack() || packet.packet_type() != RNS::Type::Packet::ANNOUNCE) continue;
        if (packet.destination_hash() != destination_hash) continue;
        all++;
        const size_t at = RNS::Type::Identity::KEYSIZE/8 + RNS::Type::Identity::NAME_HASH_LENGTH/8
            + RNS::Type::Identity::RANDOM_HASH_LENGTH/8 + RNS::Type::Identity::SIGLENGTH/8;
        const uint8_t* stamp = nullptr;
        RNS::NetStamp::Cost link_cost = 0;
        if (packet.data().size() > at
            && RNS::NetStamp::find_announce_ext(packet.data().data() + at, packet.data().size() - at, stamp, link_cost)) {
            stamped++;
        }
    }
}

static size_t path_requests_sent(const host::Port& port) {
    const Bytes pr_hash = RNS::Destination::hash_from_name_and_identity("rnstransport.path.request", {RNS::Type::NONE});
    size_t n = 0;
    for (const Bytes& raw : port.sent) {
        RNS::Packet packet(RNS::Destination(RNS::Type::NONE), raw);
        if (packet.unpack() && packet.destination_hash() == pr_hash) n++;
    }
    return n;
}

int main() {
    CHECK(RNS::Transport::require_stamps(), "as built, the node requires stamps");

    host::Node node;
    auto& lora = node.add("lora");
    auto& wan = node.add("wan", true);
    // A cheap stamp for the node's own announces: the test is about when
    // they go, not about hashing speed.
    RNS::Transport::announce_stamp_value(RNS::NetStamp::cost(8));
    node.start();  // turns requiring off, for the other tests
    RNS::Transport::require_stamps(true);

    // The node's own announce waits for its stamp, then goes with it.
    {
        RNS::Identity identity;
        RNS::Destination own(identity, RNS::Type::Destination::IN, RNS::Type::Destination::SINGLE, "required", "own");
        own.announce();
        size_t all = 0, stamped = 0;
        announces_of(wan, own.hash(), all, stamped);
        CHECK(all == 0, "an announce of the node's own is not sent before its stamp is made");
        // The probe destination's stamp is made first: it announced first.
        for (int pass = 0; pass < 4000 && all == 0; pass++) {
            RNS::Transport::loop();
            node.advance(0.01);
            announces_of(wan, own.hash(), all, stamped);
        }
        CHECK(all == 1, "its stamp is made, and the announce goes");
        node.run_for(1);
        announces_of(wan, own.hash(), all, stamped);
        CHECK(all == 1 && stamped == 1, "then the announce goes, once, with its stamp");
        announces_of(lora, own.hash(), all, stamped);
        CHECK(all == 1 && stamped == 1, "on LoRa too");
    }

    // Others' announces and path requests without a stamp go no further.
    {
        RNS::Identity identity;
        RNS::Destination remote = {RNS::Type::NONE};
        lora.receive(host::announce_raw(identity, "required", "remote", &remote));
        node.run_for(2);
        CHECK(!RNS::Transport::has_path(remote.hash()), "an announce without a stamp gives no path");
        size_t all = 0, stamped = 0;
        announces_of(wan, remote.hash(), all, stamped);
        CHECK(all == 0, "and is not passed on");
        lora.receive(unstamped_path_request(RNS::Cryptography::random(16)));
        node.run_for(2);
        CHECK(path_requests_sent(wan) == 0, "a path request without a stamp is not passed on");
    }

    // A path request of the node's own waits for its stamp in a queue of
    // eight. One that finds the queue full is not sent at all: nobody would
    // take it.
    {
        for (int i = 0; i < 8; i++) {  // Transport::PATH_REQUEST_STAMP_JOBS
            RNS::Transport::request_path(RNS::Cryptography::random(16));
        }
        const size_t before = path_requests_sent(wan);
        RNS::Transport::request_path(RNS::Cryptography::random(16));
        CHECK(path_requests_sent(wan) == before, "with the queue full, the node's own path request is not sent");

        // Not requiring stamps, as built with RNS_REQUIRE_STAMPS=0, it goes
        // at once without one, as before.
        RNS::Transport::require_stamps(false);
        RNS::Transport::request_path(RNS::Cryptography::random(16));
        CHECK(path_requests_sent(wan) == before + 1, "not requiring stamps, it goes without one");
    }

    return host::report("test_stamps_required");
}
