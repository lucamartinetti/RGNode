// A packet on its way to another relay is not this node's, and does not
// keep the relay's copy out.
//
// On LoRa a node hears what its neighbours send to each other. A sender two
// hops away addresses its packet to the relay between them (a transport
// header naming the relay); the relay sends it on without that header. The
// packet's hash is the same both times. A node in earshot of the sender
// heard the first copy, did nothing with a link request in it (it names
// another next hop), but put its hash in the duplicate filter: the relay's
// copy, the one meant for the node, was then dropped as seen before, and no
// link request through a relay was ever answered. Reticulum drops a packet
// that names another transport node before the filter sees it.
#include "harness.h"
#include <Link.h>
#include <Cryptography/Random.h>

using RNS::Bytes;

// The same packet as a sender two hops away puts it on the air: a transport
// header naming `relay` as the next hop.
static Bytes via(const Bytes& raw, const Bytes& relay) {
    uint8_t head[2] = {(uint8_t)((raw.data()[0] & 0x0F) | 0x40 | 0x10), raw.data()[1]};   // HEADER_2, TRANSPORT
    return Bytes(head, 2) + relay + raw.mid(2);
}

static int delivered = 0;
static void on_packet(const Bytes&, const RNS::Packet&) { delivered++; }

int main() {
    host::Node node;
    auto& lora = node.add("lora");
    node.add("wan", true);
    node.start();

    RNS::Identity id;
    RNS::Destination open(id, RNS::Type::Destination::IN, RNS::Type::Destination::SINGLE, "test", "open");
    RNS::Destination open_out(id, RNS::Type::Destination::OUT, RNS::Type::Destination::SINGLE, "test", "open");
    open.set_packet_callback(on_packet);
    const Bytes relay = RNS::Cryptography::random(16);

    // A link request, as LoRa carries it: without a link MTU, so the copy
    // to the relay and the relay's copy differ in their headers only.
    {
        RNS::Packet request(open_out, RNS::Cryptography::random(64), RNS::Type::Packet::LINKREQUEST);
        request.pack();
        size_t before = lora.sent.size();
        lora.receive(via(request.raw(), relay));
        node.run_for(1);
        CHECK(lora.sent.size() == before, "a link request on its way to another relay is not answered");
        before = lora.sent.size();
        lora.receive(request.raw());
        node.run_for(1);
        CHECK(lora.sent.size() > before, "the relay's copy of it is answered with a proof");
    }

    // A packet to the node's destination, the same way: taken once, from the relay.
    {
        RNS::Packet packet(open_out, Bytes("to the node"));
        packet.pack();
        delivered = 0;
        lora.receive(via(packet.raw(), relay));
        node.run_for(1);
        CHECK(delivered == 0, "a packet on its way to another relay is not taken");
        lora.receive(packet.raw());
        node.run_for(1);
        CHECK(delivered == 1, "the relay's copy of it is");
        lora.receive(packet.raw());
        node.run_for(1);
        CHECK(delivered == 1, "and a second copy from the relay is a duplicate");
    }

    // A packet that names this node as the next hop is still its to handle.
    {
        RNS::Packet packet(open_out, Bytes("through the node"));
        packet.pack();
        delivered = 0;
        lora.receive(via(packet.raw(), RNS::Transport::identity().hash()));
        node.run_for(1);
        CHECK(delivered == 1, "a packet that names the node itself is taken");
    }

    return host::report("test_other_relay_copy");
}
