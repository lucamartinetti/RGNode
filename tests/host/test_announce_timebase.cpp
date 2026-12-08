// One announce a second (RETICULUM_BEHAVIOUR.md §8): an announce carries its
// emission time in whole seconds, so two made in the same second look alike
// to the nodes that compare them. Reticulum 1.6.2 puts the second off by
// 2.5 s and drops a third made while it waits; the node does the same. An
// answer to a path request goes at once.
#include "harness.h"
#include <Cryptography/Random.h>

using RNS::Bytes;

static size_t announces_of(const host::Port& port, const Bytes& destination_hash, bool path_responses) {
    size_t n = 0;
    for (const Bytes& raw : port.sent) {
        RNS::Packet packet(RNS::Destination(RNS::Type::NONE), raw);
        if (!packet.unpack() || packet.packet_type() != RNS::Type::Packet::ANNOUNCE) continue;
        if (packet.destination_hash() != destination_hash) continue;
        if ((packet.context() == RNS::Type::Packet::PATH_RESPONSE) == path_responses) n++;
    }
    return n;
}

// Emission times (the last 5 bytes of the random hash) of the announces sent,
// answers to path requests aside.
static std::vector<uint64_t> emitted_of(const host::Port& port, const Bytes& destination_hash) {
    std::vector<uint64_t> times;
    for (const Bytes& raw : port.sent) {
        RNS::Packet packet(RNS::Destination(RNS::Type::NONE), raw);
        if (!packet.unpack() || packet.packet_type() != RNS::Type::Packet::ANNOUNCE) continue;
        if (packet.destination_hash() != destination_hash || packet.context() == RNS::Type::Packet::PATH_RESPONSE) continue;
        const size_t at = RNS::Type::Identity::KEYSIZE/8 + RNS::Type::Identity::NAME_HASH_LENGTH/8 + 5;
        uint64_t t = 0;
        for (size_t i = 0; i < 5; i++) t = (t << 8) | packet.data().data()[at + i];
        times.push_back(t);
    }
    return times;
}

int main() {
    host::Node node;
    node.add("lora");
    // Counted on the backbone, where no announce cap holds announces back.
    auto& wan = node.add("wan", true);
    node.start();
    RNS::Transport::stamp_announces(false);  // the test is about timing, not stamps

    RNS::Identity identity;
    RNS::Destination own(identity, RNS::Type::Destination::IN, RNS::Type::Destination::SINGLE, "timebase", "own");
    // Start just after the beginning of a second, so the next 0.5 s are in it.
    node.advance(1.05 - (RNS::Utilities::OS::time() - (double)(uint64_t)RNS::Utilities::OS::time()));

    own.announce(Bytes("first"));
    CHECK(announces_of(wan, own.hash(), false) == 1, "the first announce goes at once");
    node.advance(0.1);
    own.announce(Bytes("second"));
    CHECK(announces_of(wan, own.hash(), false) == 1, "a second in the same second is put off");
    node.advance(0.1);
    own.announce(Bytes("third"));
    own.announce({Bytes::NONE}, true, {RNS::Type::NONE}, RNS::Cryptography::random(16));
    CHECK(announces_of(wan, own.hash(), true) == 1, "an answer to a path request goes at once");

    node.run_for(2.0, 0.1);
    CHECK(announces_of(wan, own.hash(), false) == 1, "the one put off waits 2.5 s");
    node.run_for(1.0, 0.1);
    CHECK(announces_of(wan, own.hash(), false) == 2, "then it goes");
    node.run_for(5.0);
    CHECK(announces_of(wan, own.hash(), false) == 2, "the third, made while the second waited, was dropped");

    const std::vector<uint64_t> times = emitted_of(wan, own.hash());
    bool distinct = true;
    for (size_t i = 1; i < times.size(); i++) distinct = distinct && times[i] > times[i - 1];
    CHECK(times.size() == 2 && distinct, "every announce sent carries a later emission time than the one before");

    // The app data of the one put off is the one it was made with.
    bool second_sent = false;
    for (const Bytes& raw : wan.sent) {
        RNS::Packet packet(RNS::Destination(RNS::Type::NONE), raw);
        if (packet.unpack() && packet.destination_hash() == own.hash()) {
            const std::string data = packet.data().toString();
            second_sent = second_sent || data.find("second") != std::string::npos;
            CHECK(data.find("third") == std::string::npos, "nothing of the dropped one went out");
        }
    }
    CHECK(second_sent, "the one put off goes with its own app data");

    // A second apart, nothing is put off.
    node.advance(1.0);
    own.announce(Bytes("fourth"));
    CHECK(announces_of(wan, own.hash(), false) == 3, "an announce in a later second goes at once");

    return host::report("test_announce_timebase");
}
