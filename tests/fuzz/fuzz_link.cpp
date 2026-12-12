// Fuzzes what a node does with what comes over a link to its LXMF address
// (LXMF_LINKS.md): the part of Reticulum's link code behind the link's key,
// which fuzz_inbound cannot get through, and the node's own rules for such
// links (LxmfEndpoint.h, TelemetryResponder.h). Anyone can set up a link to
// the address, so everything a link's other end can say is input from a
// stranger.
//
// The target plays the other end. It sends a real link request, takes the
// link's key from the node's own Link object, as the two ends hold the same
// one, and encrypts with it. The node is set up as in fuzz_inbound, with one
// listed collector; link requests are answered every quarter of a second,
// and the node's waits are seconds, so that an input reaches them.
//
// An input is a sequence of records: [op][length, 2 bytes LE][payload].
// op bits 0-2: what to do (below); bits 3-5: seconds to run the node
// afterwards; bit 6: on the backbone, not the LAN.
//
//   0  a link request, the payload's first three bytes its signalling; then
//      the packet that brings the link up, unless the payload's fourth byte
//      is odd
//   1  a packet on the link: the payload's first byte the context, the rest
//      the content, encrypted with the link's key
//   2  the same, not encrypted
//   3  the collector shows on the link that it is the collector
//   4  somebody the node does not list shows who it is
//   5  a telemetry request of the collector's on the link, its time from the
//      payload
//   6  a proof on the link, the payload its content
//   7  the link the next records are for: the payload's first byte picks
//      among those set up in this input
#define LXMF_LINK_EVERY_S 0.25
#define LXMF_LINK_STRANGER_S 3
#define LXMF_LINK_IDLE_S 6
#define TELEMETRY_REPLY_INTERVAL_S 2
#include "../host/harness.h"
#include "../../TelemetryResponder.h"

#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

namespace {

host::Node* node;
host::Port* lan;
host::Port* wan;
RNS::Identity node_identity{false};
RNS::Identity collector{false};
RNS::Identity stranger{false};
RNS::Bytes own_address;
RNS::Bytes collector_address;
double request_time = 1700000000.0;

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
    for (unsigned s = 0; s < seconds * 4; s++) {
        node->advance(0.25);
        node->jobs();
        telemetry::loop();
    }
}

void setup() {
    node_identity.load_private_key(key(0x01));
    collector.load_private_key(key(0x41));
    stranger.load_private_key(key(0x81));

    node = new host::Node();
    const RNS::Bytes node_key = key(0x01);
    node->fs_impl->files["./transport_identity"] = std::vector<uint8_t>(node_key.data(), node_key.data() + node_key.size());
    lan = &node->add("lora");
    wan = &node->add("wan", true);
    node->start();

    RNS::Destination collector_delivery(collector, RNS::Type::Destination::OUT, RNS::Type::Destination::SINGLE, "lxmf", "delivery");
    collector_address = collector_delivery.hash();
    telemetry::Settings settings = {};
    settings.name = "Fuzz";
    settings.requester_count = 1;
    memcpy(settings.requesters[0], collector_address.data(), LxmfLite::HASH_LENGTH);
    telemetry::begin(settings, collect);
    own_address = lxmf_endpoint::address();
}

// The node's end of the link with this id; none when it keeps no such link.
RNS::Link link_with(const RNS::Bytes& link_id) {
    for (const RNS::Link& link : RNS::Transport::get_active_links()) {
        if (link.link_id() == link_id && link.status() != RNS::Type::Link::CLOSED) return link;
    }
    return {RNS::Type::NONE};
}

RNS::Bytes on_link(const RNS::Bytes& link_id, uint8_t context, const RNS::Bytes& content, bool proof = false) {
    RNS::Bytes raw;
    raw << (uint8_t)(proof ? 0x0f : 0x0c) << (uint8_t)0x00 << link_id << context << content;
    return raw;
}

// A telemetry request from the listed collector, as LXMF has one on a link.
RNS::Bytes telemetry_request(double timestamp) {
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
    hashed << own_address << collector_address << RNS::Bytes(list, w.size());
    const RNS::Bytes signature = collector.sign(hashed + RNS::Identity::full_hash(hashed));
    RNS::Bytes content;
    content << own_address << collector_address << signature << RNS::Bytes(list, w.size());
    return content;
}

// What a link's other end sends to show that `identity` is its own.
RNS::Bytes identification(const RNS::Bytes& link_id, const RNS::Identity& identity) {
    const RNS::Bytes public_key = identity.get_public_key();
    return public_key + identity.sign(link_id + public_key);
}

// ── Seeds ───────────────────────────────────────────────────────────────────

struct Input {
    std::string bytes;
    Input& record(uint8_t op, const RNS::Bytes& payload = {}, unsigned seconds = 0, bool backbone = false) {
        bytes += (char)((op & 7) | ((seconds & 7) << 3) | (backbone ? 0x40 : 0));
        bytes += (char)(payload.size() & 0xff);
        bytes += (char)(payload.size() >> 8);
        bytes.append((const char*)payload.data(), payload.size());
        return *this;
    }
};

RNS::Bytes one(uint8_t byte) { return RNS::Bytes(&byte, 1); }

void write_seeds(const std::string& dir) {
    auto save = [&](const char* name, const Input& in) {
        std::ofstream(dir + "/seed_" + name, std::ios::binary) << in.bytes;
    };
    const RNS::Bytes plain("\x20\x01\xf4\x00", 4);
    const RNS::Bytes when("\x01\x02\x03\x04", 4);

    // As rgnode_telemetry.py asks: the collector first, then the request.
    save("asked", Input().record(0, plain).record(3).record(5, when, 2));
    save("asked_backbone", Input().record(0, plain, 0, true).record(3, {}, 0, true).record(5, when, 2, true));
    // As LXMF asks: the request first, and who it is once that was proved.
    save("lxmf", Input().record(0, plain).record(5, when, 1).record(3, {}, 2));
    // The request and nobody behind it: the reply waits, then goes in a packet.
    save("unshown", Input().record(0, plain).record(5, when, 7).record(1, one(0), 7).record(1, one(0), 7));
    // A stranger: shown and closed, or silent and closed.
    save("stranger", Input().record(0, plain).record(4, {}, 1).record(5, when, 1));
    save("silent", Input().record(0, plain, 4).record(5, when, 1));
    save("idle", Input().record(0, plain).record(3, {}, 7));
    // More links than are kept, and one in the place of another.
    Input many;
    for (int i = 0; i < 6; i++) many.record(0, plain, i == 3 ? 1 : 0, i % 2 == 1);
    save("many", many.record(7, one(1)).record(3).record(5, when, 2).record(7, one(4)).record(5, when, 2));
    save("pending", Input().record(0, RNS::Bytes("\x20\x01\xf4\x01", 4)).record(5, when, 1).record(0, plain).record(0, plain).record(0, plain));
    // The collector, then a stranger on the same link; twice the collector.
    save("shown_twice", Input().record(0, plain).record(3).record(4).record(5, when, 2));
    save("shown_again", Input().record(0, plain).record(3).record(3).record(5, when, 1).record(5, when, 2));
    // What else Reticulum has on a link: a request, a response, a resource's
    // packets, a channel's, keepalives, a close, and proofs.
    for (uint8_t context : {(uint8_t)RNS::Type::Packet::REQUEST, (uint8_t)RNS::Type::Packet::RESPONSE,
                            (uint8_t)RNS::Type::Packet::RESOURCE, (uint8_t)RNS::Type::Packet::RESOURCE_ADV,
                            (uint8_t)RNS::Type::Packet::RESOURCE_REQ, (uint8_t)RNS::Type::Packet::RESOURCE_HMU,
                            (uint8_t)RNS::Type::Packet::RESOURCE_PRF, (uint8_t)RNS::Type::Packet::RESOURCE_ICL,
                            (uint8_t)RNS::Type::Packet::RESOURCE_RCL, (uint8_t)RNS::Type::Packet::CHANNEL,
                            (uint8_t)RNS::Type::Packet::KEEPALIVE, (uint8_t)RNS::Type::Packet::LINKIDENTIFY,
                            (uint8_t)RNS::Type::Packet::LINKCLOSE, (uint8_t)RNS::Type::Packet::LRRTT,
                            (uint8_t)RNS::Type::Packet::LRPROOF, (uint8_t)RNS::Type::Packet::CACHE_REQUEST}) {
        RNS::Bytes payload = one(context);
        payload << RNS::Bytes("\x93\xcb\x41\xd9\x54\xfc\x40\x00\x00\x00\xc4\x10" "0123456789abcdef" "\xc0", 29);
        save(("context_" + std::to_string(context)).c_str(),
             Input().record(0, plain).record(3).record(1, payload, 1).record(2, payload, 1).record(6, payload, 1).record(5, when, 2));
    }
}

}  // namespace

extern "C" int LLVMFuzzerInitialize(int*, char***) {
    setup();
    if (const char* dir = std::getenv("FUZZ_SEEDS")) write_seeds(dir);
    return 0;
}

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    // The links of this input; the node answers link requests again.
    std::vector<RNS::Bytes> links;
    size_t current = 0;
    steps(2);

    size_t i = 0;
    while (i + 3 <= size) {
        const uint8_t op = data[i];
        size_t length = data[i + 1] | (data[i + 2] << 8);
        i += 3;
        if (length > size - i) length = size - i;
        if (length > 1100) length = 1100;
        const RNS::Bytes payload(data + i, length);
        i += length;
        host::Port* port = (op & 0x40) ? wan : lan;
        const RNS::Bytes link_id = links.empty() ? RNS::Bytes() : links[current % links.size()];
        RNS::Link link = link_id ? link_with(link_id) : RNS::Link{RNS::Type::NONE};

        switch (op & 7) {
        case 0: {
            RNS::Destination to(node_identity, RNS::Type::Destination::OUT, RNS::Type::Destination::SINGLE, "lxmf", "delivery");
            RNS::Identity ephemeral(true);
            RNS::Bytes request = ephemeral.get_public_key();
            if (payload.size() >= 3) request << payload.left(3);
            RNS::Packet packet(to, request, RNS::Type::Packet::LINKREQUEST, RNS::Type::Packet::CONTEXT_NONE,
                               RNS::Type::Transport::BROADCAST, RNS::Type::Packet::HEADER_1, {RNS::Bytes::NONE}, false);
            packet.pack();
            const RNS::Bytes id = RNS::Link::link_id_from_lr_packet(packet);
            port->receive(packet.raw());
            if (links.size() < 16) {
                links.push_back(id);
                current = links.size() - 1;
            }
            RNS::Link made = link_with(id);
            if (made && !(payload.size() >= 4 && (payload[3] & 1))) {
                port->receive(on_link(id, RNS::Type::Packet::LRRTT, made.encrypt(RNS::Bytes("\x01", 1))));
            }
            break;
        }
        case 1:
            if (link && payload.size() >= 1) port->receive(on_link(link_id, payload[0], link.encrypt(payload.mid(1))));
            break;
        case 2:
            if (link_id && payload.size() >= 1) port->receive(on_link(link_id, payload[0], payload.mid(1)));
            break;
        case 3:
            if (link) port->receive(on_link(link_id, RNS::Type::Packet::LINKIDENTIFY, link.encrypt(identification(link_id, collector))));
            break;
        case 4:
            if (link) port->receive(on_link(link_id, RNS::Type::Packet::LINKIDENTIFY, link.encrypt(identification(link_id, stranger))));
            break;
        case 5:
            if (link) {
                // Mostly later than the last one, as a collector's are.
                if (payload.size() >= 1 && payload[0] == 0xff) request_time -= 100;
                else request_time += 1 + (payload.size() >= 1 ? payload[0] : 0);
                port->receive(on_link(link_id, RNS::Type::Packet::CONTEXT_NONE, link.encrypt(telemetry_request(request_time))));
            }
            break;
        case 6:
            if (link_id) port->receive(on_link(link_id, RNS::Type::Packet::CONTEXT_NONE, payload, true));
            break;
        case 7:
            if (payload.size() >= 1) current = payload[0];
            break;
        }
        steps((op >> 3) & 7);
    }

    // The next input starts without this one's links.
    for (const RNS::Bytes& id : links) {
        RNS::Link link = link_with(id);
        if (link) link.teardown();
    }
    steps(1);
    lan->sent.clear();
    wan->sent.clear();
    return 0;
}
