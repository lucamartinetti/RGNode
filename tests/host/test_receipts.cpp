// A packet the node sends keeps a receipt until its proof comes or it times
// out (the node's LXMF answers are watched this way). A concluded receipt
// leaves the list, as in Reticulum. The loops that were to take them out
// went over the wrong list, so every receipt stayed (upstream microReticulum
// b2dc394), and each proof and each jobs pass went through all of them.
#include "harness.h"
#include <Cryptography/Random.h>

using RNS::Bytes;

// An implicit proof of the packet with this hash, signed by its destination.
static Bytes proof(RNS::Identity& identity, const Bytes& packet_hash) {
    uint8_t head[2] = {0x03, 0};   // header 1, SINGLE, PROOF; hops 0
    return Bytes(head, 2) + packet_hash.left(RNS::Type::Reticulum::TRUNCATED_HASHLENGTH/8)
         + Bytes("\x00", 1) + identity.sign(packet_hash);
}

int main() {
    host::Node node;
    auto& lora = node.add("lora");
    node.add("wan", true);
    node.start();

    RNS::Identity identity;
    RNS::Destination dest({RNS::Type::NONE});
    lora.receive(host::announce_raw(identity, "test", "receipts", &dest));
    CHECK(RNS::Transport::has_path(dest.hash()), "a destination a hop away");
    RNS::Destination out(identity, RNS::Type::Destination::OUT, RNS::Type::Destination::SINGLE, "test", "receipts");

    // One answered: its receipt is delivered and leaves the list.
    RNS::Packet answered(out, Bytes("answered"));
    answered.send();
    RNS::PacketReceipt answered_receipt = answered.receipt();
    CHECK(RNS::Transport::receipts_size() == 1, "a receipt for the packet sent");
    lora.receive(proof(identity, answered.get_hash()));
    CHECK(answered_receipt.status() == RNS::Type::PacketReceipt::DELIVERED, "its proof delivers it");
    CHECK(RNS::Transport::receipts_size() == 0, "and it leaves the list");

    // One not answered: failed at its timeout, and gone.
    RNS::Packet unanswered(out, Bytes("unanswered"));
    unanswered.send();
    RNS::PacketReceipt unanswered_receipt = unanswered.receipt();
    CHECK(RNS::Transport::receipts_size() == 1, "another receipt");
    node.run_for(60, 1.0);
    CHECK(unanswered_receipt.status() == RNS::Type::PacketReceipt::FAILED, "failed when it timed out");
    CHECK(RNS::Transport::receipts_size() == 0, "and gone");

    // Receipts still waiting stay; only the concluded one goes.
    RNS::Packet first(out, Bytes("first"));
    first.send();
    RNS::Packet second(out, Bytes("second"));
    second.send();
    RNS::PacketReceipt second_receipt = second.receipt();
    lora.receive(proof(identity, first.get_hash()));
    CHECK(RNS::Transport::receipts_size() == 1, "the other receipt still waits");
    lora.receive(proof(identity, second.get_hash()));
    CHECK(second_receipt.status() == RNS::Type::PacketReceipt::DELIVERED, "and is delivered by its proof");
    CHECK(RNS::Transport::receipts_size() == 0, "none left");

    return host::report("test_receipts");
}
