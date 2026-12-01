// A path request from the LAN side that came without a stamp waits while the
// node makes one (RETICULUM_BEHAVIOUR.md §8). On a V4 that takes seconds. If
// the answer comes in meanwhile, the waiting request is answered from it and
// the stamped request must not go out after all: it would spend airtime on
// a question already answered. Seen on a board with a phone over Bluetooth:
// the answer reached the phone 4 s before the stamp was found, and the
// request still went out on LoRa.
#include "harness.h"
#include <NetStamp.h>
#include <Cryptography/Random.h>

using RNS::Bytes;

static Bytes path_request(const Bytes& destination_hash) {
    return host::plain_raw("rnstransport", "path.request", destination_hash + RNS::Cryptography::random(16));
}

// Path requests for destination_hash among the packets an interface sent.
static int requests_for(const std::vector<Bytes>& sent, const Bytes& destination_hash) {
    RNS::Destination requests(RNS::Identity(RNS::Type::NONE), RNS::Type::Destination::OUT,
                              RNS::Type::Destination::PLAIN, "rnstransport", "path.request");
    int count = 0;
    for (const Bytes& raw : sent) {
        RNS::Packet p(RNS::Destination(RNS::Type::NONE), raw);
        if (p.unpack() && p.destination_hash() == requests.hash() && p.data().left(16) == destination_hash) count++;
    }
    return count;
}

// The stamp work runs in Transport::loop(), the jobs in Transport::jobs().
static void run_loop(host::Node& node, double seconds) {
    for (double t = 0; t < seconds; t += 0.05) {
        RNS::Transport::loop();
        node.advance(0.05);
        if ((int)(t * 20) % 5 == 0) node.jobs();
    }
}

int main() {
    host::Node node;
    auto& lora = node.add("lora");
    auto& wan = node.add("wan", true);
    RNS::Transport::stamp_path_requests(true);
    RNS::Transport::path_request_stamp_value(RNS::NetStamp::cost(8));
    node.start();

    // Answered while waiting: the request comes in on LoRa without a stamp,
    // and the answer arrives on the backbone before the node's first pass.
    RNS::Identity d_identity;
    RNS::Destination d(d_identity, RNS::Type::Destination::IN, RNS::Type::Destination::SINGLE, "test", "d");
    RNS::Transport::deregister_destination(d);
    lora.receive(path_request(d.hash()));
    wan.receive(host::announce_raw(d_identity, "test", "d"));
    CHECK(RNS::Transport::has_path(d.hash()), "the answer gives a path");
    run_loop(node, 20);
    CHECK(requests_for(wan.sent, d.hash()) == 0, "a request answered while it waited for its stamp is not sent");

    // Not answered: the request goes out once stamped, as before.
    RNS::Identity e_identity;
    RNS::Destination e(e_identity, RNS::Type::Destination::IN, RNS::Type::Destination::SINGLE, "test", "e");
    RNS::Transport::deregister_destination(e);
    lora.receive(path_request(e.hash()));
    run_loop(node, 20);
    CHECK(requests_for(wan.sent, e.hash()) == 1, "an unanswered request goes out with its stamp");

    return host::report("test_stamp_answered");
}
