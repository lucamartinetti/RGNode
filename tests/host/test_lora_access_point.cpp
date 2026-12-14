// The LoRa interface in access point mode (RETICULUM_BEHAVIOUR.md §17).
//
// As in Reticulum, no announce is broadcast on an interface in access point
// mode: not one that came on the backbone, not one a radio neighbour sent,
// not the node's own. A path response is not a broadcast, and still goes.
// A path heard on the interface expires sooner (Type.h's AP_PATH_TIME).
// The firewall's relaying ignores interface modes otherwise; with the LoRa
// interface in full mode nothing changes.
#include "harness.h"
#include <Cryptography/Random.h>

using RNS::Bytes;

// Announces of `hash` on the port; with `context`, only those of it.
static size_t announces(const host::Port& port, const Bytes& hash, int context = -1) {
    size_t n = 0;
    for (const Bytes& raw : port.sent) {
        RNS::Packet p(RNS::Destination(RNS::Type::NONE), raw);
        if (!p.unpack() || p.packet_type() != RNS::Type::Packet::ANNOUNCE || p.destination_hash() != hash) continue;
        if (context >= 0 && p.context() != context) continue;
        ++n;
    }
    return n;
}

// A packet from a radio for `hash`, sent straight to it: what lets that
// destination's announces from the backbone through the firewall.
static Bytes data_for(const Bytes& hash) {
    uint8_t head[2] = {0x00, 0x00};
    return Bytes(head, 2) + hash + Bytes("\x00", 1) + RNS::Cryptography::random(40);
}

// A backbone announce for a destination the radio side asked for, and what
// went out on LoRa and the backbone after it.
static RNS::Destination from_backbone(host::Node& node, host::Port& lora, host::Port& backbone, const char* aspect) {
    RNS::Identity identity;
    RNS::Destination dest(RNS::Type::NONE);
    const Bytes raw = host::announce_raw(identity, "test", aspect, &dest);
    lora.receive(data_for(dest.hash()));
    node.run_for(1);
    lora.sent.clear();
    backbone.sent.clear();
    backbone.receive(raw);
    node.run_for(10);
    return dest;
}

static RNS::Destination from_radio(host::Node& node, host::Port& lora, host::Port& backbone, const char* aspect) {
    RNS::Identity identity;
    RNS::Destination dest(RNS::Type::NONE);
    const Bytes raw = host::announce_raw(identity, "test", aspect, &dest);
    lora.sent.clear();
    backbone.sent.clear();
    lora.receive(raw);
    node.run_for(10);
    return dest;
}

int main() {
    host::Node node;
    auto& lora = node.add("lora");
    auto& backbone = node.add("backbone", true);
    node.start();
    RNS::Transport::stamp_announces(false);
    // Requests go on at once, without a stamp of the node's to wait for.
    RNS::Transport::stamp_path_requests(false);

    // In full mode, as before: what the backbone hands over, and a radio
    // neighbour's announce, are broadcast on LoRa.
    lora.iface.mode(RNS::Type::Interface::MODE_FULL);
    const RNS::Destination wan_full = from_backbone(node, lora, backbone, "wan.full");
    CHECK(RNS::Transport::has_path(wan_full.hash()), "full mode: the backbone's announce is taken");
    CHECK(announces(lora, wan_full.hash()) >= 1, "full mode: and broadcast on LoRa");
    const RNS::Destination lan_full = from_radio(node, lora, backbone, "lan.full");
    CHECK(announces(lora, lan_full.hash()) >= 1, "full mode: a radio neighbour's announce is broadcast on LoRa again");
    CHECK(announces(backbone, lan_full.hash()) >= 1, "full mode: and on the backbone");

    // In access point mode, none of them is.
    lora.iface.mode(RNS::Type::Interface::MODE_ACCESS_POINT);
    const RNS::Destination wan_ap = from_backbone(node, lora, backbone, "wan.ap");
    CHECK(RNS::Transport::has_path(wan_ap.hash()), "access point mode: the backbone's announce is taken");
    CHECK(announces(lora, wan_ap.hash()) == 0, "access point mode: but not broadcast on LoRa");
    const RNS::Destination lan_ap = from_radio(node, lora, backbone, "lan.ap");
    CHECK(RNS::Transport::has_path(lan_ap.hash()), "access point mode: a radio neighbour's announce is taken");
    CHECK(announces(lora, lan_ap.hash()) == 0, "access point mode: not broadcast on LoRa again");
    CHECK(announces(backbone, lan_ap.hash()) >= 1, "access point mode: but passed on to the backbone");

    // The node's own announce goes to the backbone only.
    RNS::Identity own_identity;
    RNS::Destination own(own_identity, RNS::Type::Destination::IN, RNS::Type::Destination::SINGLE, "test", "own");
    lora.sent.clear();
    backbone.sent.clear();
    own.announce();
    node.run_for(5);
    CHECK(announces(backbone, own.hash()) == 1, "access point mode: the node's own announce goes to the backbone");
    CHECK(announces(lora, own.hash()) == 0, "access point mode: and not on LoRa");

    // A radio that asks for a path gets the answer on LoRa.
    lora.sent.clear();
    lora.receive(host::plain_raw("rnstransport", "path.request", wan_ap.hash() + RNS::Cryptography::random(16)));
    node.run_for(5);
    CHECK(announces(lora, wan_ap.hash(), RNS::Type::Packet::PATH_RESPONSE) == 1,
          "access point mode: a path request from a radio is answered on LoRa");
    lora.sent.clear();
    lora.receive(host::plain_raw("rnstransport", "path.request", own.hash() + RNS::Cryptography::random(16)));
    node.run_for(5);
    CHECK(announces(lora, own.hash(), RNS::Type::Packet::PATH_RESPONSE) == 1,
          "access point mode: so is one for the node's own destination");

    // One the node does not know: it asks the backbone, and the answer goes
    // to the radio that asked.
    RNS::Identity unknown_identity;
    RNS::Destination unknown(RNS::Type::NONE);
    const Bytes unknown_announce = host::announce_raw(unknown_identity, "test", "unknown", &unknown);
    lora.sent.clear();
    backbone.sent.clear();
    lora.receive(host::plain_raw("rnstransport", "path.request", unknown.hash() + RNS::Cryptography::random(16)));
    node.run_for(3);
    CHECK(!backbone.sent.empty(), "access point mode: a request for an unknown destination goes to the backbone");
    backbone.receive(unknown_announce);
    node.run_for(5);
    CHECK(announces(lora, unknown.hash(), RNS::Type::Packet::PATH_RESPONSE) == 1,
          "access point mode: and the backbone's answer to the radio that asked");
    CHECK(announces(lora, unknown.hash(), RNS::Type::Packet::CONTEXT_NONE) == 0,
          "access point mode: as a path response only, not broadcast");

    // A path heard on LoRa in access point mode lasts AP_PATH_TIME; one heard
    // in full mode, and one from the backbone, PATHFINDER_E.
    node.advance(RNS::Type::Transport::AP_PATH_TIME + 120);
    node.run_for(30, 1);
    CHECK(!RNS::Transport::has_path(lan_ap.hash()), "a path heard on LoRa in access point mode is gone after AP_PATH_TIME");
    CHECK(RNS::Transport::has_path(lan_full.hash()), "one heard there in full mode is not");
    CHECK(RNS::Transport::has_path(wan_ap.hash()), "nor one from the backbone");

    return host::report("test_lora_access_point");
}
