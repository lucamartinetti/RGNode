// The proof of a packet sent over a link, as Reticulum has it
// (PacketReceipt.validate_link_proof, Link.validate). Its check was stubbed
// out, so no such proof was taken and the packet's receipt timed out
// (upstream microReticulum db5793d). Link::validate() answered true for any
// signature, which the stub hid (upstream microReticulum 69f94e3): only a
// proof signed by the link's peer delivers the receipt.
//
// None of the firmware's own destinations takes links today; this is the
// library's part.
#include "harness.h"
#include <Cryptography/Ed25519.h>
#include <Cryptography/Random.h>

using RNS::Bytes;

static Bytes link_id_of(const Bytes& request_raw) {
    RNS::Packet packet(RNS::Destination(RNS::Type::NONE), request_raw);
    packet.unpack();
    return RNS::Link::link_id_from_lr_packet(packet);
}

// An explicit proof of the packet with this hash, over the link.
static Bytes proof(const Bytes& link_id, const Bytes& packet_hash, RNS::Cryptography::Ed25519PrivateKey::Ptr key) {
    uint8_t head[2] = {0x0F, 0};   // header 1, LINK, PROOF; hops 0
    return Bytes(head, 2) + link_id + Bytes("\x00", 1) + packet_hash + key->sign(packet_hash);
}

int main() {
    host::Node node;
    node.add("lora");
    auto& ble = node.add("ble");
    node.add("wan", true);
    node.start();

    RNS::Identity identity;
    RNS::Destination open(identity, RNS::Type::Destination::IN, RNS::Type::Destination::SINGLE, "test", "proof");
    RNS::Destination open_out(identity, RNS::Type::Destination::OUT, RNS::Type::Destination::SINGLE, "test", "proof");

    // The peer opens a link with its own signing key.
    auto peer_key = RNS::Cryptography::Ed25519PrivateKey::generate();
    uint8_t sig[3] = {0x20, 0x01, 0xF4};   // AES-256-CBC, MTU 500
    RNS::Packet request(open_out, RNS::Cryptography::random(32) + peer_key->public_key()->public_bytes() + Bytes(sig, 3), RNS::Type::Packet::LINKREQUEST);
    request.pack();
    const Bytes link_id = link_id_of(request.raw());
    ble.receive(request.raw());
    RNS::Link link({RNS::Type::NONE});
    for (const auto& l : RNS::Transport::get_active_links()) {
        if (l.link_id() == link_id) link = l;
    }
    CHECK((bool)link, "the link is kept");
    if (!link) return host::report("test_link_proof");

    // Its RTT packet makes the link active.
    uint8_t head[2] = {0x0C, 0};   // header 1, LINK, DATA; hops 0
    ble.receive(Bytes(head, 2) + link_id + Bytes("\xFE", 1) + link.encrypt(Bytes("\x01", 1)));
    CHECK(link.status() == RNS::Type::Link::ACTIVE, "the link is active");

    // The node sends a packet over the link.
    RNS::Packet packet(link, Bytes("over the link"));
    packet.send();
    RNS::PacketReceipt receipt = packet.receipt();
    CHECK((bool)receipt, "with a receipt");
    CHECK(RNS::Transport::receipts_size() == 1, "awaiting its proof");

    // A proof signed by another key: not taken.
    ble.receive(proof(link_id, packet.get_hash(), RNS::Cryptography::Ed25519PrivateKey::generate()));
    CHECK(receipt.status() == RNS::Type::PacketReceipt::SENT, "a proof by another key is not taken");

    // The peer's: delivered.
    ble.receive(proof(link_id, packet.get_hash(), peer_key));
    CHECK(receipt.status() == RNS::Type::PacketReceipt::DELIVERED, "the peer's proof delivers it");
    CHECK(RNS::Transport::receipts_size() == 0, "and the receipt leaves the list");

    return host::report("test_link_proof");
}
