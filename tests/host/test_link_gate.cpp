// A link that ends at the node itself (LXMF_LINKS.md): what the node's LXMF
// address needs of the library.
//
// A destination can be asked about every link request before anything is
// worked out or sent for it (Destination::set_link_requested_callback): a
// request it says no to gets no key agreement, no proof, no Link.
//
// And the firewall lets the packets of such a link in from the backbone. The
// link's request passes because it names the node's own address; the packets
// after it name only the link, which is in neither whitelist and not in the
// link table, where the links are that pass through the node. They were
// dropped: a link from the backbone came up at the node and never at the
// other end.
#include "harness.h"
#include <Cryptography/Random.h>

using RNS::Bytes;

static bool take = true;
static int asked = 0;

static bool on_link_request(const RNS::Packet& packet) {
    (void)packet;
    asked++;
    return take;
}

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

// A data packet for the link with this id: header 1, LINK, DATA.
static Bytes link_data(const Bytes& link_id) {
    uint8_t head[2] = {0x0C, 0};
    return Bytes(head, 2) + link_id + Bytes("\x00", 1) + RNS::Cryptography::random(48);
}

int main() {
    host::Node node;
    auto& lora = node.add("lora");
    auto& wan = node.add("wan", true);
    node.start();

    RNS::Identity id;
    RNS::Destination own(id, RNS::Type::Destination::IN, RNS::Type::Destination::SINGLE, "test", "gate");
    RNS::Destination own_out(id, RNS::Type::Destination::OUT, RNS::Type::Destination::SINGLE, "test", "gate");
    own.accepts_links(true);
    own.set_link_requested_callback(on_link_request);

    take = false;
    size_t before = lora.sent.size();
    for (int i = 0; i < 5; i++) lora.receive(link_request(own_out));
    node.run_for(1);
    CHECK(asked == 5 && lora.sent.size() == before && own.links().empty(),
          "a link request the destination says no to: no proof, no link kept");

    take = true;
    before = lora.sent.size();
    lora.receive(link_request(own_out));
    node.run_for(1);
    CHECK(asked == 6 && lora.sent.size() > before && own.links().size() == 1, "one it says yes to is proved, and its link kept");

    // From the backbone: the address is one the node mentions for itself, as
    // its LXMF address is.
    RNS::Transport::firewall_mention(own.hash());
    const Bytes request = link_request(own_out);
    before = wan.sent.size();
    wan.receive(request);
    node.run_for(1);
    CHECK(wan.sent.size() > before && own.links().size() == 2, "a link request from the backbone to an address of the node's own is proved");

    uint32_t blocked = RNS::Transport::firewall_blocked_count();
    wan.receive(link_data(link_id_of(request)));
    node.run_for(1);
    CHECK(RNS::Transport::firewall_blocked_count() == blocked, "a packet of that link is let in from the backbone");

    blocked = RNS::Transport::firewall_blocked_count();
    wan.receive(link_data(RNS::Cryptography::random(16)));
    node.run_for(1);
    CHECK(RNS::Transport::firewall_blocked_count() == blocked + 1, "a packet of a link the node does not have is not");
    return host::report("test_link_gate");
}
