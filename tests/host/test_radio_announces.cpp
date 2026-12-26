// Which announces Transport hands on as heard by a radio, and with what
// signal (Transport::set_radio_announce_callback()).
#include "harness.h"

using RNS::Bytes;
using RNS::RadioSignal;

struct Heard { Bytes destination; Bytes transport_id; uint8_t hops; RadioSignal signal; };
static std::vector<Heard> heard;
static bool fail = false;

static void on_radio_announce(const RNS::Packet& packet, const RadioSignal& signal) {
    heard.push_back({packet.destination_hash(), packet.transport_id(), packet.hops(), signal});
    if (fail) { throw std::runtime_error("the callback failed"); }
}

static Bytes passed_on(const Bytes& raw, const Bytes& transport_id, uint8_t hops) {
    Bytes out;
    out << (uint8_t)((raw.data()[0] & 0x2F) | 0x50) << hops << transport_id << raw.mid(2);
    return out;
}

int main() {
    host::Node node;
    auto& lora = node.add("lora");
    auto& lan = node.add("lan");
    auto& wan = node.add("wan", true);
    node.start();
    RNS::Transport::set_radio_announce_callback(on_radio_announce);
    const Bytes relay = host::hex("00112233445566778899aabbccddeeff"), other = host::hex("ffeeddccbbaa99887766554433221100");
    // Two seconds apart: faster, ingress control may take them for a flood.
    auto from_lora = [&](const Bytes& raw, float rssi, float snr) {
        node.advance(2);
        lora.impl->receive(raw, RadioSignal::LORA, rssi, snr);
    };

    RNS::Identity a, b, c;
    RNS::Destination dest_a{RNS::Type::NONE};
    const Bytes raw_a = host::announce_raw(a, "test", "a", &dest_a);
    from_lora(raw_a, -97, 5.25);
    CHECK(heard.size() == 1 && heard[0].destination == dest_a.hash() && heard[0].hops == 1 && !heard[0].transport_id, "straight from its sender: one hop, no relay");
    CHECK(heard[0].signal.medium == RadioSignal::LORA && heard[0].signal.rssi == -97 && heard[0].signal.snr == 5.25f && heard[0].signal.at > 0, "with its signal and time");

    // Copies of the same announce, from two relays: each is handed on, none
    // needs a check of its own beside Transport's.
    from_lora(passed_on(raw_a, relay, 1), -110, -8);
    from_lora(passed_on(raw_a, other, 2), -70, 9);
    CHECK(heard.size() == 3 && heard[1].transport_id == relay && heard[1].hops == 2 && heard[2].transport_id == other && heard[2].hops == 3
          && heard[2].signal.rssi == -70, "each copy, with its relay, hops and signal");

    lan.impl->receive(host::announce_raw(b, "test", "b"), RadioSignal::BLE, -60, NAN);
    CHECK(heard.size() == 4 && heard[3].signal.medium == RadioSignal::BLE && std::isnan(heard[3].signal.snr), "over Bluetooth, with no SNR");

    // Never from TCP or a backbone, and no signal is left over for them.
    lan.receive(host::announce_raw(c, "test", "c"));
    wan.receive(host::announce_raw(c, "test", "c2"));
    lora.receive(host::announce_raw(c, "test", "c3"));
    CHECK(heard.size() == 4, "not from a TCP client or a backbone");

    // Not with a bad signature, straight or passed on; nor what is no announce.
    node.run_for(120);
    RNS::Identity d;
    const Bytes good = host::announce_raw(d, "test", "d"), bad = host::flipped(good, good.size() - 1);
    from_lora(bad, -50, 10);
    from_lora(passed_on(bad, relay, 1), -50, 10);
    from_lora(host::plain_raw("test", "plain", host::hex("01")), -50, 10);
    CHECK(heard.size() == 4, "not with a bad signature, and no other packet");
    // From beyond the distance limit, for an unknown destination.
    from_lora(passed_on(good, relay, RNS::Transport::path_table_max_hops()), -50, 10);
    CHECK(heard.size() == 4, "not one this node does not take");
    from_lora(good, -50, 10);
    CHECK(heard.size() == 5, "the good one is");

    // Its own destination, repeated by a neighbour.
    RNS::Identity own_identity;
    RNS::Destination own(own_identity, RNS::Type::Destination::IN, RNS::Type::Destination::SINGLE, "test", "own");
    RNS::Packet announced = own.announce(Bytes(), false, {RNS::Type::NONE}, Bytes(), false);
    if (announced.raw().size() == 0) announced.pack();
    from_lora(passed_on(announced.raw(), relay, 1), -50, 10);
    CHECK(heard.size() == 5, "not the node's own announce come back");

    // The callback only looks on.
    node.run_for(120);
    fail = true;
    RNS::Identity e;
    RNS::Destination dest_e{RNS::Type::NONE};
    from_lora(host::announce_raw(e, "test", "e", &dest_e), -50, 10);
    fail = false;
    CHECK(heard.size() == 6 && RNS::Transport::has_path(dest_e.hash()), "an announce is taken though the callback failed");

    // Ingress control: a burst is held, and let in later, each with the
    // signal and the time it arrived with.
    node.run_for(120);
    heard.clear();
    std::map<Bytes, std::pair<float, uint64_t>> sent;
    for (int i = 0; i < 12; i++) {
        RNS::Identity burst;
        RNS::Destination dest{RNS::Type::NONE};
        const Bytes raw = host::announce_raw(burst, "test", "burst", &dest);
        sent[dest.hash()] = {-60.0f - i, RNS::ingress_clock()};
        lora.impl->receive(raw, RadioSignal::LORA, -60.0f - i, 1);
        node.advance(0.1);
    }
    const size_t at_once = heard.size();
    CHECK(at_once < 12 && RNS::Transport::ingress_held_count() == 12 - at_once, "a burst is held in part");
    node.run_for(200);
    CHECK(heard.size() == 12, "and handed on once let in");
    for (const Heard& h : heard) {
        const auto& was = sent[h.destination];
        CHECK(h.signal.rssi == was.first && h.signal.at >= was.second && h.signal.at < was.second + 90, "with the signal and the time it arrived with");
    }
    lora.receive(host::announce_raw(c, "test", "c4"));
    CHECK(heard.size() == 12, "which nothing after it carries");

    return host::report("test_radio_announces");
}
