// A link that ends at the node lives on the interface its request came on.
// Its packets (the proof first) go out there only, as in Reticulum
// (Transport.outbound): they went out on every interface, LoRa included
// (upstream microReticulum 3153a00). A link's packet that comes on another
// interface is not the link's: Reticulum lets it go from the packet filter
// so the same packet is still taken when it comes on the link's interface
// (Transport.inbound; upstream microReticulum c6ad560).
//
// None of the firmware's own destinations takes links today; this is the
// library's part.
#include "harness.h"
#include <Cryptography/Random.h>

#include <algorithm>

using RNS::Bytes;

static Bytes link_request(const RNS::Destination& to) {
    uint8_t sig[3] = {0x20, 0x01, 0xF4};   // AES-256-CBC, MTU 500
    RNS::Packet packet(to, RNS::Cryptography::random(64) + Bytes(sig, 3), RNS::Type::Packet::LINKREQUEST);
    packet.pack();
    return packet.raw();
}

static Bytes link_id_of(const Bytes& request_raw) {
    RNS::Packet packet(RNS::Destination(RNS::Type::NONE), request_raw);
    packet.unpack();
    return RNS::Link::link_id_from_lr_packet(packet);
}

// Frames sent for this link.
static size_t sent_for(const std::vector<Bytes>& sent, const Bytes& link_id) {
    return std::count_if(sent.begin(), sent.end(), [&](const Bytes& raw) {
        RNS::Packet packet(RNS::Destination(RNS::Type::NONE), raw);
        return packet.unpack() && packet.destination_hash() == link_id;
    });
}

int main() {
    host::Node node;
    auto& lora = node.add("lora");
    auto& ble = node.add("ble");
    auto& wan = node.add("wan", true);
    node.start();

    RNS::Identity identity;
    RNS::Destination open(identity, RNS::Type::Destination::IN, RNS::Type::Destination::SINGLE, "test", "iface");
    RNS::Destination open_out(identity, RNS::Type::Destination::OUT, RNS::Type::Destination::SINGLE, "test", "iface");

    const Bytes request = link_request(open_out);
    const Bytes link_id = link_id_of(request);
    ble.receive(request);
    CHECK(sent_for(ble.sent, link_id) == 1, "the proof goes out where the request came from");
    CHECK(sent_for(lora.sent, link_id) == 0, "not on LoRa");
    CHECK(sent_for(wan.sent, link_id) == 0, "nor on the backbone");

    // A packet on the link, heard first over LoRa, then over the link's
    // interface: taken the second time.
    RNS::Link link({RNS::Type::NONE});
    for (const auto& l : RNS::Transport::get_active_links()) {
        if (l.link_id() == link_id) link = l;
    }
    CHECK((bool)link, "the link is kept");
    uint8_t head[2] = {0x0C, 0};   // header 1, LINK, DATA; hops 0
    const Bytes data = Bytes(head, 2) + link_id + Bytes("\x00", 1) + RNS::Cryptography::random(48);
    node.advance(10);
    const double before = link.last_inbound();
    lora.receive(data);
    CHECK(link.last_inbound() == before, "not taken over another interface");
    ble.receive(data);
    CHECK(link.last_inbound() > before, "taken when it comes over the link's own");

    return host::report("test_link_interface");
}
