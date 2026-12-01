// Telemetry's replay protection outlives a restart (TelemetryResponder.h,
// Floors; NVS on the board): a request no newer than the newest one answered
// before the restart is refused, a newer one is answered and its time kept.
// Before, the floor was in RAM only and a recorded request was answered
// again after every restart.
#include "harness.h"
#include "../../TelemetryResponder.h"

#include <map>

using RNS::Bytes;

struct FakeFloors : telemetry::Floors {
    std::map<Bytes, double> kept;
    int puts = 0;
    bool get(const Bytes& address, double& timestamp) override {
        auto it = kept.find(address);
        if (it == kept.end()) return false;
        timestamp = it->second;
        return true;
    }
    void put(uint8_t, const Bytes& address, double timestamp) override { kept[address] = timestamp; puts++; }
};

static RNS::Identity node_identity(false), collector(false);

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

int main() {
    node_identity.load_private_key(key(0x01));
    collector.load_private_key(key(0x41));

    host::Node node;
    const Bytes node_key = key(0x01);
    node.fs_impl->files["./transport_identity"] = std::vector<uint8_t>(node_key.data(), node_key.data() + node_key.size());
    auto& lora = node.add("lora");
    node.start();

    RNS::Destination collector_delivery(collector, RNS::Type::Destination::OUT, RNS::Type::Destination::SINGLE, "lxmf", "delivery");
    const Bytes collector_address = collector_delivery.hash();

    // Before this start, a request with time 1000 was answered.
    FakeFloors floors;
    floors.kept[collector_address] = 1000.0;
    telemetry::keep_floors(&floors);
    telemetry::Settings settings = {};
    settings.name = "Floor test";
    settings.requester_count = 1;
    memcpy(settings.requesters[0], collector_address.data(), LxmfLite::HASH_LENGTH);
    CHECK(telemetry::begin(settings, collect), "telemetry starts");

    auto steps = [&](double seconds) {
        for (double t = 0; t < seconds; t += 0.5) { node.advance(0.5); node.jobs(); telemetry::loop(); }
    };
    lora.receive(host::announce_raw(collector, "lxmf", "delivery"));
    steps(2);

    // A recording of that request (or an older one), replayed after the restart.
    const uint32_t replies = telemetry::replies(), rejected = telemetry::rejected();
    lora.receive(request(1000.0));
    steps(5);
    lora.receive(request(900.0));
    steps(5);
    CHECK(telemetry::replies() == replies, "a request no newer than before the restart is not answered");
    CHECK(telemetry::rejected() == rejected + 2, "both are refused");
    CHECK(floors.puts == 0, "and the kept time is unchanged");

    // A new request is answered, and its time kept.
    lora.receive(request(1100.0));
    steps(5);
    CHECK(telemetry::replies() == replies + 1, "a newer request is answered");
    CHECK(floors.puts == 1 && floors.kept[collector_address] == 1100.0, "and its time is kept for the next restart");

    return host::report("test_telemetry_floor");
}
