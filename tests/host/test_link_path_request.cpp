// A packet on a link makes the node ask nobody for a path.
//
// The node asks for a path when a packet without a transport header comes
// from its LAN side for a destination it has no path to. A link's id is
// never announced, so no answer can come to a request for one, and the node
// did not ask for links it relays (those in its link table). It did ask at
// every packet on a link that ends at the node itself, and on a link
// between others that it merely hears.
//
// On LoRa that request went out the moment the packet had come in: just
// when the other end sent the link's next packet. Behind a relay the two
// ends do not hear each other, so neither waited, and the two frames
// collided at the relay. A link to a node behind a relay came up, and what
// was sent over it right after was lost (LXMF_LINKS.md).
#include "harness.h"
#include <Link.h>
#include <Cryptography/Random.h>

using RNS::Bytes;

static size_t path_requests_sent(const host::Port& port) {
    const Bytes pr_hash = RNS::Destination::hash_from_name_and_identity("rnstransport.path.request", {RNS::Type::NONE});
    size_t n = 0;
    for (const Bytes& raw : port.sent) {
        RNS::Packet packet(RNS::Destination(RNS::Type::NONE), raw);
        if (packet.unpack() && packet.destination_hash() == pr_hash) n++;
    }
    return n;
}

// A packet without a transport header, as it comes off the air: its
// destination's type, the destination, a context and what it carries.
static Bytes bare_packet(uint8_t destination_type, const Bytes& destination, uint8_t context, const Bytes& data) {
    uint8_t head[2] = {(uint8_t)(destination_type << 2), 0};   // HEADER_1, BROADCAST, DATA; no hops yet
    return Bytes(head, 2) + destination + Bytes(&context, 1) + data;
}

int main() {
    host::Node node;
    auto& lora = node.add("lora");
    auto& wan = node.add("wan", true);
    node.start();
    // The node's own path requests go out at once, not after a stamp was
    // found for them: the test counts them as they are sent.
    RNS::Transport::stamp_path_requests(false);

    RNS::Identity id;
    RNS::Destination open(id, RNS::Type::Destination::IN, RNS::Type::Destination::SINGLE, "test", "open");
    RNS::Destination open_out(id, RNS::Type::Destination::OUT, RNS::Type::Destination::SINGLE, "test", "open");

    // The test sees a path request when the node sends one: a packet for an
    // address nobody announced still gets one, as before.
    {
        const size_t before = path_requests_sent(lora) + path_requests_sent(wan);
        lora.receive(bare_packet(RNS::Type::Destination::SINGLE, RNS::Cryptography::random(16), 0, RNS::Cryptography::random(80)));
        node.run_for(1);
        CHECK(path_requests_sent(lora) + path_requests_sent(wan) > before, "a packet for an unknown address: the node asks for a path");
    }

    // A link that ends at the node.
    {
        uint8_t signalling[3] = {0x20, 0x01, 0xF4};   // AES-256-CBC, MTU 500
        RNS::Packet request(open_out, RNS::Cryptography::random(64) + Bytes(signalling, 3), RNS::Type::Packet::LINKREQUEST);
        request.pack();
        const Bytes link_id = RNS::Link::link_id_from_lr_packet(request);
        const size_t proved = lora.sent.size();
        lora.receive(request.raw());
        node.run_for(1);
        CHECK(lora.sent.size() > proved, "the node proves a link request to its destination");

        const size_t before = path_requests_sent(lora) + path_requests_sent(wan);
        // What follows the proof: the round-trip time (context 254), then data.
        lora.receive(bare_packet(RNS::Type::Destination::LINK, link_id, 0xFE, RNS::Cryptography::random(64)));
        lora.receive(bare_packet(RNS::Type::Destination::LINK, link_id, 0x00, RNS::Cryptography::random(176)));
        node.run_for(1);
        CHECK(path_requests_sent(lora) + path_requests_sent(wan) == before, "a packet on a link that ends at the node: no path request");
    }

    // A link between others, which the node hears on the air.
    {
        const size_t before = path_requests_sent(lora) + path_requests_sent(wan);
        const Bytes link_id = RNS::Cryptography::random(16);
        lora.receive(bare_packet(RNS::Type::Destination::LINK, link_id, 0xFE, RNS::Cryptography::random(64)));
        lora.receive(bare_packet(RNS::Type::Destination::LINK, link_id, 0x00, RNS::Cryptography::random(176)));
        node.run_for(1);
        CHECK(path_requests_sent(lora) + path_requests_sent(wan) == before, "a packet on a link between others: no path request");
    }

    return host::report("test_link_path_request");
}
