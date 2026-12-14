// Which announces are broadcast on LoRa (RETICULUM_BEHAVIOUR.md §17): the
// setup page's "LoRa announces", the updater's lora_announces.
//
// All (0): as before, the LoRa interface in full mode.
// None from the backbones (1): no announce whose route leads to a backbone
// interface is broadcast on LoRa; the node's own and its radio neighbours'
// still are, and other interfaces still get the backbones' announces.
// None (2): Reticulum's access point mode. No announce is broadcast on
// LoRa: not one from a backbone, not one a radio neighbour sent, not the
// node's own; a path heard on LoRa expires sooner (Type.h's AP_PATH_TIME).
// Whatever the setting, a path response is not a broadcast and still goes.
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

struct Ports {
    host::Port& lora;
    host::Port& lan;
    host::Port& backbone;
    void clear() {
        lora.sent.clear();
        lan.sent.clear();
        backbone.sent.clear();
    }
};

// A backbone announce for a destination the radio side asked for, and what
// went out after it.
static RNS::Destination from_backbone(host::Node& node, Ports& ports, const char* aspect) {
    RNS::Identity identity;
    RNS::Destination dest(RNS::Type::NONE);
    const Bytes raw = host::announce_raw(identity, "test", aspect, &dest);
    ports.lora.receive(data_for(dest.hash()));
    node.run_for(1);
    ports.clear();
    ports.backbone.receive(raw);
    node.run_for(10);
    return dest;
}

static RNS::Destination from_radio(host::Node& node, Ports& ports, const char* aspect) {
    RNS::Identity identity;
    RNS::Destination dest(RNS::Type::NONE);
    const Bytes raw = host::announce_raw(identity, "test", aspect, &dest);
    ports.clear();
    ports.lora.receive(raw);
    node.run_for(10);
    return dest;
}

// The node's own destination, announced.
static RNS::Destination own_announced(host::Node& node, Ports& ports, const char* aspect) {
    RNS::Identity identity;
    RNS::Destination own(identity, RNS::Type::Destination::IN, RNS::Type::Destination::SINGLE, "test", aspect);
    ports.clear();
    own.announce();
    node.run_for(10);
    return own;
}

// A radio asks for a path to `hash`: is it answered on LoRa, as a path response?
static bool answered_on_lora(host::Node& node, Ports& ports, const Bytes& hash) {
    ports.clear();
    ports.lora.receive(host::plain_raw("rnstransport", "path.request", hash + RNS::Cryptography::random(16)));
    node.run_for(5);
    return announces(ports.lora, hash, RNS::Type::Packet::PATH_RESPONSE) == 1;
}

// A radio asks for a path to a destination the node does not know; the node
// asks the backbone, which answers. What went on LoRa is checked by the caller.
static RNS::Destination unknown_asked(host::Node& node, Ports& ports, const char* aspect, bool& asked_backbone) {
    RNS::Identity identity;
    RNS::Destination dest(RNS::Type::NONE);
    const Bytes raw = host::announce_raw(identity, "test", aspect, &dest);
    ports.clear();
    ports.lora.receive(host::plain_raw("rnstransport", "path.request", dest.hash() + RNS::Cryptography::random(16)));
    node.run_for(3);
    asked_backbone = !ports.backbone.sent.empty();
    ports.backbone.receive(raw);
    node.run_for(5);
    return dest;
}

int main() {
    host::Node node;
    Ports ports{node.add("lora"), node.add("lan"), node.add("backbone", true)};
    RNS::Interface& lora = ports.lora.iface;
    node.start();
    RNS::Transport::stamp_announces(false);
    // Requests go on at once, without a stamp of the node's to wait for.
    RNS::Transport::stamp_path_requests(false);
    bool asked = false;

    // ── All (0): as before. What the backbone hands over, a radio
    // neighbour's announce and the node's own are broadcast on LoRa.
    lora.mode(RNS::Type::Interface::MODE_FULL);
    lora.announces_from_backbone(true);
    const RNS::Destination wan_all = from_backbone(node, ports, "wan.all");
    CHECK(RNS::Transport::has_path(wan_all.hash()), "all: the backbone's announce is taken");
    CHECK(announces(ports.lora, wan_all.hash()) >= 1, "all: and broadcast on LoRa");
    const RNS::Destination lan_all = from_radio(node, ports, "lan.all");
    CHECK(announces(ports.lora, lan_all.hash()) >= 1, "all: a radio neighbour's announce is broadcast on LoRa again");
    CHECK(announces(ports.backbone, lan_all.hash()) >= 1, "all: and on the backbone");
    const RNS::Destination own_all = own_announced(node, ports, "own.all");
    CHECK(announces(ports.lora, own_all.hash()) == 1, "all: the node's own announce goes on LoRa");

    // ── None from the backbones (1): the LoRa interface stays in full
    // mode, and takes no announce whose route leads to a backbone.
    lora.announces_from_backbone(false);
    const RNS::Destination wan_local = from_backbone(node, ports, "wan.local");
    CHECK(RNS::Transport::has_path(wan_local.hash()), "none from the backbones: the backbone's announce is taken");
    CHECK(announces(ports.lora, wan_local.hash()) == 0, "none from the backbones: but not broadcast on LoRa");
    CHECK(announces(ports.lan, wan_local.hash()) >= 1, "none from the backbones: still broadcast on the LAN");
    const RNS::Destination lan_local = from_radio(node, ports, "lan.local");
    CHECK(RNS::Transport::has_path(lan_local.hash()), "none from the backbones: a radio neighbour's announce is taken");
    CHECK(announces(ports.lora, lan_local.hash()) >= 1, "none from the backbones: and broadcast on LoRa again");
    CHECK(announces(ports.backbone, lan_local.hash()) >= 1, "none from the backbones: and on the backbone");
    const RNS::Destination own_local = own_announced(node, ports, "own.local");
    CHECK(announces(ports.lora, own_local.hash()) == 1, "none from the backbones: the node's own announce goes on LoRa");
    CHECK(announces(ports.backbone, own_local.hash()) == 1, "none from the backbones: and on the backbone");
    CHECK(answered_on_lora(node, ports, wan_local.hash()),
          "none from the backbones: a path request from a radio for a backbone destination is answered on LoRa");
    const RNS::Destination unknown_local = unknown_asked(node, ports, "unknown.local", asked);
    CHECK(asked, "none from the backbones: a request for an unknown destination goes to the backbone");
    CHECK(announces(ports.lora, unknown_local.hash(), RNS::Type::Packet::PATH_RESPONSE) == 1,
          "none from the backbones: and the backbone's answer to the radio that asked");
    CHECK(announces(ports.lora, unknown_local.hash(), RNS::Type::Packet::CONTEXT_NONE) == 0,
          "none from the backbones: as a path response only, not broadcast");

    // ── None (2): Reticulum's access point mode.
    lora.mode(RNS::Type::Interface::MODE_ACCESS_POINT);
    lora.announces_from_backbone(false);
    const RNS::Destination wan_ap = from_backbone(node, ports, "wan.ap");
    CHECK(RNS::Transport::has_path(wan_ap.hash()), "none: the backbone's announce is taken");
    CHECK(announces(ports.lora, wan_ap.hash()) == 0, "none: but not broadcast on LoRa");
    CHECK(announces(ports.lan, wan_ap.hash()) >= 1, "none: still broadcast on the LAN");
    const RNS::Destination lan_ap = from_radio(node, ports, "lan.ap");
    CHECK(RNS::Transport::has_path(lan_ap.hash()), "none: a radio neighbour's announce is taken");
    CHECK(announces(ports.lora, lan_ap.hash()) == 0, "none: not broadcast on LoRa again");
    CHECK(announces(ports.backbone, lan_ap.hash()) >= 1, "none: but passed on to the backbone");
    const RNS::Destination own_ap = own_announced(node, ports, "own.ap");
    CHECK(announces(ports.backbone, own_ap.hash()) == 1, "none: the node's own announce goes to the backbone");
    CHECK(announces(ports.lora, own_ap.hash()) == 0, "none: and not on LoRa");
    CHECK(answered_on_lora(node, ports, wan_ap.hash()), "none: a path request from a radio is answered on LoRa");
    CHECK(answered_on_lora(node, ports, own_ap.hash()), "none: so is one for the node's own destination");
    const RNS::Destination unknown_ap = unknown_asked(node, ports, "unknown.ap", asked);
    CHECK(asked, "none: a request for an unknown destination goes to the backbone");
    CHECK(announces(ports.lora, unknown_ap.hash(), RNS::Type::Packet::PATH_RESPONSE) == 1,
          "none: and the backbone's answer to the radio that asked");
    CHECK(announces(ports.lora, unknown_ap.hash(), RNS::Type::Packet::CONTEXT_NONE) == 0,
          "none: as a path response only, not broadcast");

    // A path heard on LoRa in access point mode lasts AP_PATH_TIME; one heard
    // there in full mode (all, none from the backbones), and one from the
    // backbone, PATHFINDER_E.
    node.advance(RNS::Type::Transport::AP_PATH_TIME + 120);
    node.run_for(30, 1);
    CHECK(!RNS::Transport::has_path(lan_ap.hash()), "a path heard on LoRa in access point mode is gone after AP_PATH_TIME");
    CHECK(RNS::Transport::has_path(lan_all.hash()), "one heard there with all announces is not");
    CHECK(RNS::Transport::has_path(lan_local.hash()), "nor one heard there with none from the backbones");
    CHECK(RNS::Transport::has_path(wan_ap.hash()), "nor one from the backbone");

    return host::report("test_lora_announces");
}
