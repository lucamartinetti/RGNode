// The tables of radio neighbours as a requester gets them
// (TelemetryResponder.h, RADIO_NEIGHBOURS.md): who is put in which and who in
// none, who gets them, and that a node with them turned off keeps none and
// answers nobody.
#include "harness.h"
#include "../../TelemetryResponder.h"

#include <sys/wait.h>
#include <unistd.h>

using RNS::Bytes;

static RNS::Identity node_identity(false), collector(false), stranger(false);

static Bytes key(uint8_t first) {
    Bytes k;
    for (uint8_t i = 0; i < 64; i++) k << (uint8_t)(first + i);
    return k;
}

static void collect(Metrics::Sample& sample, Metrics::Battery& battery) {
    sample.set(Metrics::No::Boots, 7);
    sample.set(Metrics::No::LoraSpreadingFactor, 9);
    battery = {true, 87, false};
}

static Bytes address_of(RNS::Identity& identity) {
    return RNS::Destination(identity, RNS::Type::Destination::OUT, RNS::Type::Destination::SINGLE, "lxmf", "delivery").hash();
}

enum What { TELEMETRY, DIRECT, RELAYED };

// A request as LXMF sends it: from `from`, signed by `signer`.
static Bytes request(What what, double timestamp, RNS::Identity& from, RNS::Identity& signer, uint8_t skip = 0) {
    RNS::Destination own(node_identity, RNS::Type::Destination::OUT, RNS::Type::Destination::SINGLE, "lxmf", "delivery");
    uint8_t list[128];
    size_t length;
    if (what == TELEMETRY) {
        LxmfLite::Writer w(list, sizeof(list));
        w.array(4); w.float64(timestamp); w.bin(nullptr, 0); w.bin(nullptr, 0);
        w.map(1); w.unsigned_int(LxmfLite::FIELD_COMMANDS); w.array(1); w.map(1);
        w.unsigned_int(LxmfLite::COMMAND_TELEMETRY_REQUEST); w.unsigned_int(0);
        length = w.size();
    } else {
        const uint8_t ask[] = {(uint8_t)(what == DIRECT ? 0x01 : 0x02), skip};
        length = LxmfLite::write_custom_message(list, sizeof(list), timestamp, "rgnb", 4, ask, skip ? 2 : 1);
    }
    Bytes hashed;
    hashed << own.hash() << address_of(from) << Bytes(list, length);
    Bytes content;
    content << address_of(from) << signer.sign(hashed + RNS::Identity::full_hash(hashed)) << Bytes(list, length);
    RNS::Packet packet(own, content, RNS::Type::Packet::DATA, RNS::Type::Packet::CONTEXT_NONE,
                       RNS::Type::Transport::BROADCAST, RNS::Type::Packet::HEADER_1, {Bytes::NONE}, false);
    packet.pack();
    return packet.raw();
}

static Bytes passed_on(const Bytes& raw, const Bytes& transport_id, uint8_t hops) {
    Bytes out;
    out << (uint8_t)((raw.data()[0] & 0x2F) | 0x50) << hops << transport_id << raw.mid(2);
    return out;
}
// The same as an answer to a path request: the context, after the hashes.
static Bytes path_response(const Bytes& raw) {
    return host::with_byte(raw, 2 + 16 + ((raw.data()[0] & 0x40) ? 16 : 0), RNS::Type::Packet::PATH_RESPONSE);
}

// The newest message the node sent to the collector on a port, decrypted and
// its signature checked: its fields, empty when there is none, and its time.
static double sent_time = 0;
static Bytes fields_sent(const host::Port& port, size_t from) {
    Bytes fields;
    for (size_t i = from; i < port.sent.size(); i++) {
        RNS::Packet packet(RNS::Destination(RNS::Type::NONE), port.sent[i]);
        if (!packet.unpack() || packet.packet_type() != RNS::Type::Packet::DATA || packet.destination_hash() != address_of(collector)) continue;
        const Bytes content = collector.decrypt(packet.data());
        LxmfLite::Message message;
        if (!LxmfLite::read_message(content.data(), content.size(), message)) continue;
        Bytes hashed;
        hashed << address_of(collector) << Bytes(message.source, 16) << Bytes(message.list_head, message.list_head_length)
               << Bytes(message.elements, message.elements_length);
        CHECK(node_identity.validate(Bytes(message.signature, 64), hashed + RNS::Identity::full_hash(hashed)), "the reply is signed by the node");
        fields = Bytes(message.fields, message.fields_length);
        sent_time = message.timestamp;
    }
    return fields;
}
static Bytes table_of(const Bytes& fields) {
    const uint8_t* data = nullptr;
    size_t length = 0;
    if (fields.size() == 0 || !LxmfLite::read_custom(fields.data(), fields.size(), "rgnb", 4, data, length)) return Bytes();
    return Bytes(data, length);
}
static unsigned number(const Bytes& b, size_t at, int bytes) {
    unsigned out = 0;
    while (bytes-- > 0) out = out << 8 | b.data()[at++];
    return out;
}
// The nth entry of a table, or none, with none before it on a named device.
// A relayed one from its identity on.
static Bytes entry(const Bytes& table, size_t n) {
    const bool relayed = table.size() > 11 && table.data()[0] == 0x12;
    const size_t length = relayed ? 34 : 33, at = (relayed ? 12 + 16 * table.data()[11] : 11) + n * length;
    return at + length <= table.size() ? table.mid(at, length) : Bytes();
}

enum Run { OFF, ON, WRAP };
static int run(Run which) {
    const bool on = which != OFF;
    host::Node node;
    // The tables' seconds wrap at 32 bits: this one starts just before.
    if (which == WRAP) { node.advance((double)(0x100000000ULL - RNS::ingress_clock() / 1000) - 30); }
    const Bytes node_key = key(0x01);
    node.fs_impl->files["./transport_identity"] = std::vector<uint8_t>(node_key.data(), node_key.data() + node_key.size());
    auto& lora = node.add("lora");
    auto& ble = node.add("ble");
    auto& tcp = node.add("tcp");
    auto& wan = node.add("wan", true);
    node.start();

    telemetry::Settings settings = {};
    settings.name = "Neighbour test";
    settings.requester_count = 1;
    settings.neighbours = on;
    memcpy(settings.requesters[0], address_of(collector).data(), LxmfLite::HASH_LENGTH);
    CHECK(telemetry::begin(settings, collect), "telemetry starts");
    CHECK((telemetry::neighbours() != nullptr) == on, "tables are kept when they are turned on, and only then");

    auto steps = [&](double seconds) {
        for (double t = 0; t < seconds; t += 0.5) { node.advance(0.5); node.jobs(); telemetry::loop(); }
    };
    auto from_lora = [&](const Bytes& raw, float rssi, float snr) { lora.impl->receive(raw, RNS::RadioSignal::LORA, rssi, snr); steps(5); };
    auto from_ble  = [&](const Bytes& raw, float rssi) { ble.impl->receive(raw, RNS::RadioSignal::BLE, rssi, NAN); steps(5); };
    double clock = 1000;
    auto ask = [&](What what, RNS::Identity& from, RNS::Identity& signer, uint8_t skip = 0) {
        const size_t before = lora.sent.size();
        lora.impl->receive(request(what, ++clock, from, signer, skip), RNS::RadioSignal::LORA, -100, -1);
        steps(15);
        return fields_sent(lora, before);
    };

    // The collector is itself a radio neighbour here.
    from_lora(host::announce_raw(collector, "lxmf", "delivery"), -101, -7.25);

    if (which == WRAP) {
        steps(60);
        CHECK((uint32_t)(RNS::ingress_clock() / 1000) < 100, "past the wrap");
        from_lora(host::announce_raw(stranger, "lxmf", "delivery"), -90, 5);
        const Bytes table = table_of(ask(DIRECT, collector, collector));
        CHECK(table.size() == 11 + 2 * 33 && entry(table, 0).left(16) == stranger.hash() && entry(table, 1).left(16) == collector.hash(), "heard last first, across the wrap");
        CHECK(table.size() > 76 && number(entry(table, 0), 27, 3) < 20 && number(entry(table, 1), 27, 3) >= 65 && number(entry(table, 1), 27, 3) < 90
              && number(table, 7, 4) < 90, "with their ages, and the table's");
        return host::failures();
    }

    if (!on) {
        const uint32_t replies = telemetry::replies(), rejected = telemetry::rejected();
        CHECK(ask(DIRECT, collector, collector).size() == 0 && ask(RELAYED, collector, collector).size() == 0, "off: a listed requester gets no table");
        CHECK(telemetry::replies() == replies && telemetry::rejected() == rejected + 2, "and is counted as not answered");
        CHECK(ask(TELEMETRY, collector, collector).size() > 0, "and its telemetry comes at once: the refusals used up nothing");
        return host::failures();
    }
    const auto& direct = telemetry::neighbours()->direct();
    const auto& relayed = telemetry::neighbours()->relayed();

    // Heard directly, on two media.
    from_lora(host::announce_raw(stranger, "lxmf", "delivery"), -90, 5);
    from_ble(host::announce_raw(stranger, "lxmf", "delivery"), -61);
    CHECK(direct.count() == 3 && relayed.count() == 0, "the collector, and the stranger on LoRa and on Bluetooth");

    // Through a relay: the node behind it, never the relay, never in the
    // direct table.
    const Bytes relay = host::hex("00112233445566778899aabbccddeeff"), relay2 = host::hex("0f112233445566778899aabbccddeeff");
    RNS::Identity others[6];
    const Bytes far = host::announce_raw(others[0], "test", "a");
    from_lora(passed_on(far, relay, 1), -110, -10);
    CHECK(direct.count() == 3 && relayed.count() == 1 && relayed[0].hops == 2, "a relayed announce is not in the direct table");
    from_lora(passed_on(far, relay2, 2), -80, 3);
    from_ble(passed_on(host::announce_raw(others[1], "test", "b"), relay, 1), -55);
    CHECK(direct.count() == 3 && relayed.count() == 3 && relayed[2].hops == 2, "another relay another entry, and another medium");
    from_lora(passed_on(host::announce_raw(stranger, "test", "c"), relay, 1), -110, -10);
    CHECK(relayed.count() == 3, "a neighbour's announce repeated is not entered");

    // Nobody's: hops but no relay named; the node's own name as the relay.
    from_lora(host::with_byte(host::announce_raw(others[2], "test", "d"), 1, 1), -50, 10);
    from_lora(passed_on(host::announce_raw(others[2], "test", "e"), node_identity.hash(), 1), -50, 10);
    // A bad signature, straight and relayed.
    const Bytes good = host::announce_raw(others[3], "test", "f"), bad = host::flipped(good, good.size() - 1);
    from_lora(bad, -50, 10);
    from_ble(bad, -50);
    from_lora(passed_on(bad, relay, 1), -50, 10);
    // Not by radio: a backbone's, and a TCP client's.
    wan.receive(host::announce_raw(others[4], "test", "g"));
    tcp.receive(host::announce_raw(others[4], "test", "h"));
    tcp.receive(passed_on(host::announce_raw(others[4], "test", "i"), relay, 1));
    steps(5);
    CHECK(direct.count() == 3 && relayed.count() == 3, "nobody's, badly signed or not by radio: in neither table");

    // A relay's answer to a path request, out of its path table: of any age,
    // so it does not say that the node was heard. Neither a new node's nor
    // that of one in the table.
    from_lora(path_response(passed_on(host::announce_raw(others[4], "test", "j"), relay, 3)), -50, 10);
    from_lora(path_response(passed_on(host::announce_raw(others[0], "test", "k"), relay, 1)), -50, 10);
    CHECK(direct.count() == 3 && relayed.count() == 3 && relayed[0].samples == 1, "a relay's path response is not entered");

    // Who gets them.
    const uint32_t rejected = telemetry::rejected();
    CHECK(ask(DIRECT, stranger, stranger).size() == 0, "an address that is not listed gets nothing");
    CHECK(ask(DIRECT, collector, stranger).size() == 0, "nor a listed address under another's signature");
    CHECK(telemetry::rejected() == rejected + 2 && telemetry::replies() == 0, "both are counted");

    Bytes table = table_of(ask(DIRECT, collector, collector));
    CHECK(table.size() == 11 + 3 * 33 && table.data()[0] == 0x11 && table.data()[1] == 3, "the listed requester gets the direct table");
    CHECK(sent_time >= clock && sent_time < clock + 15, "the table's time is the requester's, and what passed since");
    const Bytes on_ble = entry(table, 0), on_lora = entry(table, 1), itself = entry(table, 2);
    CHECK(on_ble.size() && on_ble.left(16) == stranger.hash() && on_ble.data()[16] == 2 && on_ble.data()[17] == 61 && on_ble.data()[21] == 0x80,
          "Bluetooth: -61 dBm, and no SNR");
    CHECK(on_lora.size() && on_lora.left(16) == stranger.hash() && on_lora.data()[16] == 1 && on_lora.data()[17] == 90 && on_lora.data()[21] == 20,
          "the same node over LoRa: -90 dBm, 5 dB");
    CHECK(itself.size() && itself.left(16) == collector.hash() && (int8_t)itself.data()[21] == -29 && number(itself, 25, 2) == 1, "-7.25 dB, one sample");
    CHECK(number(itself, 27, 3) == number(on_lora, 27, 3) + 5 && number(itself, 27, 3) == number(itself, 30, 3), "with ages in seconds");

    // One reply a minute, of any kind.
    CHECK(ask(TELEMETRY, collector, collector).size() == 0 && ask(RELAYED, collector, collector).size() == 0, "too soon after the first, neither of the others");
    steps(60);
    table = table_of(ask(RELAYED, collector, collector));
    CHECK(table.size() == 12 + 2 * 16 + 3 * 34 && table.data()[0] == 0x12 && table.data()[1] == 3 && table.data()[11] == 2, "then the other table: two relays, three entries");
    const Bytes newest = entry(table, 0), through2 = entry(table, 1), through1 = entry(table, 2);
    CHECK(newest.size() && newest.left(16) == others[1].hash() && newest.data()[16] == 2 && newest.data()[17] == 0x20 && newest.data()[18] == 55 && newest.data()[22] == 0x80,
          "over Bluetooth through the first relay");
    CHECK(through2.size() && through2.left(16) == others[0].hash() && through2.data()[16] == 3 && through2.data()[17] == 0x11 && through2.data()[18] == 80, "the second relay's copy, with its hops and signal");
    CHECK(through1.size() && through1.left(16) == others[0].hash() && through1.data()[16] == 2 && through1.data()[17] == 0x10 && through1.data()[18] == 110, "and the first's");
    CHECK(table.mid(12, 16) == relay && table.mid(28, 16) == relay2, "the relays by name");
    steps(60);
    table = table_of(ask(RELAYED, collector, collector, 2));
    CHECK(table.size() == 12 + 16 + 34 && table.data()[1] == 3 && table.data()[3] == 2 && entry(table, 0).left(16) == others[0].hash(), "from the third on, as asked");

    // One hop with a transport id: a program on that device, whose shared
    // instance sent the frame. The device was heard, and so directly.
    from_lora(passed_on(host::announce_raw(others[5], "lxmf", "delivery"), relay, 0), -70, 8);
    CHECK(direct.count() == 4 && relayed.count() == 3, "a program on a device is heard directly, not through it");
    from_lora(passed_on(host::announce_raw(others[5], "test", "l"), relay2, 2), -110, -10);
    CHECK(relayed.count() == 3, "and its announce repeated by a relay is not entered");
    from_lora(passed_on(host::announce_raw(others[5], "test", "m"), node_identity.hash(), 0), -50, 10);
    CHECK(direct[3].samples == 1, "nor one that names this node as its device");
    steps(60);
    table = table_of(ask(DIRECT, collector, collector));
    const Bytes program = table.mid(11, 49);
    CHECK(table.size() == 11 + 4 * 33 + 16 && program.left(16) == others[5].hash() && program.data()[16] == 0x81 && program.data()[17] == 70
          && program.mid(33, 16) == relay && table.mid(60, 16) == stranger.hash(), "its entry has its signal, and names the device");
    // Path responses with one hop: the device's own answer, for itself and
    // for a program on it.
    from_lora(path_response(host::announce_raw(others[3], "test", "n")), -71, 8);
    CHECK(direct.count() == 5 && direct[4].samples == 1 && !direct[4].on_device, "a node's own path response is a direct reception");
    from_lora(path_response(passed_on(host::announce_raw(others[5], "test", "o"), relay, 0)), -72, 8);
    CHECK(direct.count() == 5 && direct[3].samples == 2 && direct[3].on_device && relayed.count() == 3, "and so is its device's for a program on it");

    steps(60);
    Bytes fields = ask(TELEMETRY, collector, collector);
    CHECK(fields.size() > 0 && table_of(fields).size() == 0, "telemetry comes, as ever");
    CHECK(ask(DIRECT, collector, collector).size() == 0, "and a table too soon after it is refused");
    CHECK(telemetry::state->reply_groups & (1u << Metrics::Group::Settings), "the first telemetry carries the settings");

    // That telemetry was never acknowledged. A table in between does not
    // make the node forget that its settings are due again.
    steps(120);
    CHECK(table_of(ask(DIRECT, collector, collector)).size() > 0, "a table between two telemetry replies");
    steps(120);
    CHECK(ask(TELEMETRY, collector, collector).size() > 0, "telemetry again");
    CHECK(telemetry::state->reply_groups & (1u << Metrics::Group::Settings), "with the settings the lost one carried");

    return host::failures();
}

int main() {
    node_identity.load_private_key(key(0x01));
    collector.load_private_key(key(0x41));
    stranger.load_private_key(key(0x81));
    // Transport is all static: each other node is another process.
    std::fflush(stdout);
    for (Run other : {OFF, WRAP}) {
        const pid_t child = fork();
        if (child == 0) { _exit(run(other) == 0 ? 0 : 1); }
        int status = 1;
        waitpid(child, &status, 0);
        CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0, other == OFF ? "with the tables turned off" : "across the clock's wrap");
    }
    run(ON);
    return host::report("test_neighbour_request");
}
