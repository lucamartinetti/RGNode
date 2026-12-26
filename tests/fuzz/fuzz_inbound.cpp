// Fuzzes what a node does with a frame from the air or a backbone:
// Transport::inbound and everything behind it (the firewall, the announce
// gate, stamps, path requests, the caches, links (those to the node's LXMF
// address among them), decryption, and the telemetry responder's LXMF
// parsing), on a node set up as a board is:
// transport on, the probe destination, telemetry answering a listed
// collector, a LoRa-like LAN interface and a backbone. Asserts are live, as
// on a board, and there is no catch around inbound on a board either: an
// abort here is a reboot there.
//
// An input is a sequence of records: [ctl][length, 2 bytes LE][frame].
// ctl bit 0: the backbone (1) or the LAN (0); bits 1-3: seconds to run
// the node's jobs (and the telemetry steps) after the frame.
//
// With FUZZ_SEEDS=<dir>, LLVMFuzzerInitialize writes valid inputs there
// first (announces, path requests, a telemetry request, link requests,
// proofs, cache requests, transport-addressed packets), so the fuzzer starts
// past the signature and HMAC checks a random input never gets through.
#include "../host/harness.h"
#include "../../TelemetryResponder.h"

#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <string>

namespace {

host::Node* node;
host::Port* lan;
host::Port* wan;
RNS::Identity node_identity{false};
RNS::Identity collector{false};
RNS::Identity peer{false};

RNS::Bytes key(uint8_t first) {
    RNS::Bytes k;
    for (uint8_t i = 0; i < 64; i++) k << (uint8_t)(first + i);
    return k;
}

void collect(Metrics::Sample& sample, Metrics::Battery& battery) {
    sample.set(Metrics::No::Boots, 7);
    sample.set(Metrics::No::UptimeSeconds, 4242);
    battery = {true, 87, false};
}

void steps(unsigned seconds) {
    for (unsigned s = 0; s < seconds * 2; s++) {
        node->advance(0.5);
        node->jobs();
        telemetry::loop();
    }
}

void setup() {
    node_identity.load_private_key(key(0x01));
    collector.load_private_key(key(0x41));
    peer.load_private_key(key(0x81));

    node = new host::Node();
    // The node's transport identity, fixed so seeds can address it.
    const RNS::Bytes node_key = key(0x01);
    node->fs_impl->files["./transport_identity"] = std::vector<uint8_t>(node_key.data(), node_key.data() + node_key.size());
    lan = &node->add("lora");
    wan = &node->add("wan", true);
    node->start();

    RNS::Destination collector_delivery(collector, RNS::Type::Destination::OUT, RNS::Type::Destination::SINGLE, "lxmf", "delivery");
    telemetry::Settings settings = {};
    settings.name = "Fuzz";
    settings.requester_count = 1;
    settings.neighbours = true;
    memcpy(settings.requesters[0], collector_delivery.hash().data(), LxmfLite::HASH_LENGTH);
    telemetry::begin(settings, collect);
}

// ── Seeds ───────────────────────────────────────────────────────────────────

struct Input {
    std::string bytes;
    Input& frame(const RNS::Bytes& raw, bool backbone = false, unsigned seconds = 0) {
        bytes += (char)((backbone ? 1 : 0) | ((seconds & 7) << 1));
        bytes += (char)(raw.size() & 0xff);
        bytes += (char)(raw.size() >> 8);
        bytes.append((const char*)raw.data(), raw.size());
        return *this;
    }
};

// The same packet sent to the node as the next hop (HEADER_2).
RNS::Bytes via_node(const RNS::Bytes& raw) {
    RNS::Bytes out;
    out << (uint8_t)((raw[0] & 0x0f) | 0x40 | 0x10) << raw[1];
    out << RNS::Transport::identity().hash();
    out << raw.mid(2);
    return out;
}

RNS::Bytes packet_raw(RNS::Destination& destination, const RNS::Bytes& data,
                      RNS::Type::Packet::types type = RNS::Type::Packet::DATA,
                      RNS::Type::Packet::context_types context = RNS::Type::Packet::CONTEXT_NONE) {
    RNS::Packet packet(destination, data, type, context, RNS::Type::Transport::BROADCAST, RNS::Type::Packet::HEADER_1,
                       {RNS::Bytes::NONE}, false);
    packet.pack();
    return packet.raw();
}

// A telemetry request from the listed collector, as LXMF sends one.
RNS::Bytes telemetry_request(double timestamp) {
    RNS::Destination own(node_identity, RNS::Type::Destination::OUT, RNS::Type::Destination::SINGLE, "lxmf", "delivery");
    RNS::Destination from(collector, RNS::Type::Destination::OUT, RNS::Type::Destination::SINGLE, "lxmf", "delivery");
    uint8_t list[128];
    LxmfLite::Writer w(list, sizeof(list));
    w.array(4);
    w.float64(timestamp);
    w.bin(nullptr, 0);
    w.bin(nullptr, 0);
    w.map(1);
    w.unsigned_int(LxmfLite::FIELD_COMMANDS);
    w.array(1);
    w.map(1);
    w.unsigned_int(LxmfLite::COMMAND_TELEMETRY_REQUEST);
    w.unsigned_int(0);
    RNS::Bytes hashed;
    hashed << own.hash() << from.hash() << RNS::Bytes(list, w.size());
    const RNS::Bytes signature = collector.sign(hashed + RNS::Identity::full_hash(hashed));
    RNS::Bytes content;
    content << from.hash() << signature << RNS::Bytes(list, w.size());
    return packet_raw(own, content);
}

void write_seeds(const std::string& dir) {
    auto save = [&](const char* name, const Input& in) {
        std::ofstream(dir + "/seed_" + name, std::ios::binary) << in.bytes;
    };
    RNS::Destination peer_dest = {RNS::Type::NONE};
    const RNS::Bytes peer_announce = host::announce_raw(peer, "fuzz", "peer", &peer_dest, RNS::Bytes("app data"));
    const RNS::Bytes collector_announce = host::announce_raw(collector, "lxmf", "delivery");

    save("announce_lan", Input().frame(peer_announce, false, 1));
    save("announce_wan", Input().frame(peer_announce, true, 1));
    save("announce_via_node", Input().frame(via_node(peer_announce), true, 1));

    // Path requests: for the peer, for the node itself, with a transport id.
    RNS::Bytes tag("0123456789abcdef");
    save("path_request", Input().frame(peer_announce, true).frame(
        host::plain_raw("rnstransport", "path.request", peer_dest.hash() + tag), false, 1));
    save("path_request_node", Input().frame(
        host::plain_raw("rnstransport", "path.request", RNS::Transport::identity().hash() + tag), false, 1));
    save("path_request_transport", Input().frame(
        host::plain_raw("rnstransport", "path.request", peer_dest.hash() + RNS::Transport::identity().hash() + tag), true, 1));

    // A telemetry request after the collector's announce, then its replay.
    const RNS::Bytes request = telemetry_request(1700000000.0);
    save("telemetry", Input().frame(collector_announce, false, 1).frame(request, false, 3).frame(request, false, 3));
    save("telemetry_via_node", Input().frame(collector_announce, true, 1).frame(via_node(request), true, 3));

    // Encrypted data for the node's own destinations.
    RNS::Destination local(node_identity, RNS::Type::Destination::OUT, RNS::Type::Destination::SINGLE, "rnstransport", "local");
    RNS::Destination probe(node_identity, RNS::Type::Destination::OUT, RNS::Type::Destination::SINGLE, "rnstransport", "probe");
    save("data_local", Input().frame(packet_raw(local, RNS::Bytes("hello")), false, 1));
    save("data_probe", Input().frame(packet_raw(probe, RNS::Bytes("probe")), true, 1));

    // Link requests: to the node, and through it to the peer.
    RNS::Identity ephemeral(true);
    RNS::Bytes link_request = ephemeral.get_public_key();
    save("link_request_node", Input().frame(packet_raw(local, link_request, RNS::Type::Packet::LINKREQUEST), false, 1));
    RNS::Destination peer_out(peer, RNS::Type::Destination::OUT, RNS::Type::Destination::SINGLE, "fuzz", "peer");
    const RNS::Bytes peer_link = packet_raw(peer_out, link_request + RNS::Bytes("\x21\xf4\x00", 3), RNS::Type::Packet::LINKREQUEST);
    save("link_request_relay", Input().frame(peer_announce, true, 1).frame(via_node(peer_link), false, 1));

    // Link requests to the node's LXMF address (LXMF_LINKS.md): more at once
    // than it answers or keeps, from both sides; and traffic for the first
    // of those links, which only its two ends could have encrypted.
    RNS::Destination lxmf(node_identity, RNS::Type::Destination::OUT, RNS::Type::Destination::SINGLE, "lxmf", "delivery");
    Input lxmf_links;
    RNS::Bytes lxmf_link_request;
    for (int i = 0; i < 6; i++) {
        RNS::Identity one(true);
        const RNS::Bytes raw = packet_raw(lxmf, one.get_public_key() + RNS::Bytes("\x20\x01\xf4", 3), RNS::Type::Packet::LINKREQUEST);
        if (i == 0) lxmf_link_request = raw;
        lxmf_links.frame(raw, i % 2 == 1, i == 5 ? 7 : 0);
    }
    save("lxmf_link_requests", lxmf_links);
    RNS::Packet lxmf_lr(RNS::Destination{RNS::Type::NONE}, lxmf_link_request);
    lxmf_lr.unpack();
    const RNS::Bytes lxmf_link_id = RNS::Link::link_id_from_lr_packet(lxmf_lr);
    for (uint8_t context : {(uint8_t)RNS::Type::Packet::CONTEXT_NONE, (uint8_t)RNS::Type::Packet::LRRTT,
                            (uint8_t)RNS::Type::Packet::LINKIDENTIFY, (uint8_t)RNS::Type::Packet::KEEPALIVE,
                            (uint8_t)RNS::Type::Packet::LINKCLOSE}) {
        RNS::Bytes raw;
        raw << (uint8_t)0x0c << (uint8_t)0x00 << lxmf_link_id << context
            << RNS::Bytes("0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef");
        save(("lxmf_link_" + std::to_string(context)).c_str(),
             Input().frame(lxmf_link_request, false).frame(raw, false, 1).frame(raw, true, 7));
    }

    // Data to the peer through the node, and a proof coming back for it.
    const RNS::Bytes peer_data = packet_raw(peer_out, RNS::Bytes("to the peer"));
    RNS::Packet for_hash(RNS::Type::NONE);
    {
        RNS::Packet p(peer_out, RNS::Bytes("to the peer"), RNS::Type::Packet::DATA, RNS::Type::Packet::CONTEXT_NONE,
                      RNS::Type::Transport::BROADCAST, RNS::Type::Packet::HEADER_1, {RNS::Bytes::NONE}, false);
        p.pack();
        for_hash = p;
    }
    RNS::Bytes proof;
    proof << (uint8_t)0x03 << (uint8_t)0x00 << for_hash.get_hash().left(16) << (uint8_t)0x00
          << peer.sign(for_hash.get_hash());
    save("data_and_proof", Input().frame(peer_announce, true, 1).frame(via_node(peer_data), false, 1).frame(proof, true, 1));

    // A cache request for the announce the node cached.
    RNS::Packet cached(RNS::Destination{RNS::Type::NONE}, peer_announce);
    cached.unpack();
    save("cache_request", Input().frame(peer_announce, true, 1).frame(
        host::plain_raw("rnstransport", "cache", cached.get_hash(), RNS::Type::Packet::CACHE_REQUEST), false, 1));

    // Link traffic for a link id the node relays: keepalive, close, proof.
    RNS::Bytes link_id = RNS::Identity::truncated_hash(RNS::Bytes("link"));
    for (uint8_t context : {(uint8_t)RNS::Type::Packet::KEEPALIVE, (uint8_t)RNS::Type::Packet::LINKCLOSE,
                            (uint8_t)RNS::Type::Packet::LRRTT, (uint8_t)RNS::Type::Packet::LRPROOF}) {
        RNS::Bytes raw;
        raw << (uint8_t)(0x0c | (context == RNS::Type::Packet::LRPROOF ? 0x03 : 0x00)) << (uint8_t)0x00 << link_id
            << context << RNS::Bytes("0123456789abcdef0123456789abcdef");
        save(("link_" + std::to_string(context)).c_str(), Input().frame(peer_link, false).frame(raw, true, 1));
    }
}

}  // namespace

extern "C" int LLVMFuzzerInitialize(int*, char***) {
    setup();
    if (const char* dir = std::getenv("FUZZ_SEEDS")) write_seeds(dir);
    return 0;
}

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    size_t i = 0;
    while (i + 3 <= size) {
        const uint8_t ctl = data[i];
        size_t length = data[i + 1] | (data[i + 2] << 8);
        i += 3;
        if (length > size - i) length = size - i;
        if (length > 1100) length = 1100;
        const RNS::Bytes frame(data + i, length);
        i += length;
        // The LAN side stands for the radios: its frames come with a signal.
        if (ctl & 1) { wan->receive(frame); }
        else if (ctl & 0x80) { lan->impl->receive(frame, RNS::RadioSignal::BLE, -20.0f - ctl / 2, NAN); }
        else { lan->impl->receive(frame, RNS::RadioSignal::LORA, -20.0f - ctl / 2, (ctl - 64) / 4.0f); }
        steps((ctl >> 1) & 7);
    }
    lan->sent.clear();
    wan->sent.clear();
    // The tables of radio neighbours that came of it, as they would be sent.
    uint8_t table[RadioNeighbours::REPLY_MAX];
    for (uint8_t kind : {RadioNeighbours::DIRECT_REQUEST, RadioNeighbours::RELAYED_REQUEST}) {
        const size_t length = telemetry::neighbours()->write(kind, size > 0 ? data[0] % 40 : 0, table, (uint32_t)size);
        if (length < RadioNeighbours::HEADER_LENGTH || length > sizeof(table)) { __builtin_trap(); }
    }
    return 0;
}
