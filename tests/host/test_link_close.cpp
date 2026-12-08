// Closing a link that ends at the node, as Reticulum has it (Link.teardown,
// Link.receive). A link is closed once: a second teardown sent nothing more
// but ran the closed callback again (upstream microReticulum 2d07d9b). And
// the link's RTT packet went on to the LINKCLOSE handling, so one whose
// plaintext was the link id closed the link; in Reticulum it only makes it
// active (upstream microReticulum e3a128e).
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

static RNS::Link link_for(const Bytes& link_id) {
    RNS::Link link({RNS::Type::NONE});
    for (const auto& l : RNS::Transport::get_active_links()) {
        if (l.link_id() == link_id) link = l;
    }
    return link;
}

// LINKCLOSE frames sent for this link.
static size_t closes_for(const std::vector<Bytes>& sent, const Bytes& link_id) {
    return std::count_if(sent.begin(), sent.end(), [&](const Bytes& raw) {
        RNS::Packet packet(RNS::Destination(RNS::Type::NONE), raw);
        return packet.unpack() && packet.destination_hash() == link_id
            && packet.context() == RNS::Type::Packet::LINKCLOSE;
    });
}

static int closed_calls = 0;
static void on_closed(RNS::Link&) { closed_calls++; }

int main() {
    host::Node node;
    node.add("lora");
    auto& ble = node.add("ble");
    node.add("wan", true);
    node.start();

    RNS::Identity identity;
    RNS::Destination open(identity, RNS::Type::Destination::IN, RNS::Type::Destination::SINGLE, "test", "close");
    RNS::Destination open_out(identity, RNS::Type::Destination::OUT, RNS::Type::Destination::SINGLE, "test", "close");

    // A link whose id starts with a byte MessagePack reads as a small
    // number, so that Reticulum takes it as an RTT.
    Bytes request, link_id;
    do {
        request = link_request(open_out);
        link_id = link_id_of(request);
    } while (link_id.data()[0] >= 0x80);
    ble.receive(request);
    RNS::Link link = link_for(link_id);
    CHECK((bool)link, "the link is kept");
    if (!link) return host::report("test_link_close");
    link.set_link_closed_callback(on_closed);

    // The peer's RTT packet, carrying the link id.
    uint8_t head[2] = {0x0C, 0};   // header 1, LINK, DATA; hops 0
    const Bytes rtt = Bytes(head, 2) + link_id + Bytes("\xFE", 1) + link.encrypt(link_id);
    ble.receive(rtt);
    CHECK(link.status() == RNS::Type::Link::ACTIVE, "an RTT packet makes the link active");
    CHECK(closed_calls == 0, "and does not close it");

    // Closed twice: once.
    link.teardown();
    link.teardown();
    CHECK(link.status() == RNS::Type::Link::CLOSED, "closed");
    CHECK(closes_for(ble.sent, link_id) == 1, "one LINKCLOSE");
    CHECK(closed_calls == 1, "the closed callback runs once");

    return host::report("test_link_close");
}
