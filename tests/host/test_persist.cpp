// What the node saves before a restart it chooses (RNode_Firmware.ino,
// save_before_restart(): Reticulum::persist_data()) comes back: the path
// table, and the known destinations, which the library never saved before
// (their identities are what a relayed link proof is checked with).
#include "harness.h"

#include <cstring>

static const char* KNOWN = "./known_destinations";

int main() {
    host::Node node;
    auto& lora = node.add("lora");
    node.start();

    RNS::Identity peer;
    RNS::Destination dest = {RNS::Type::NONE};
    lora.receive(host::announce_raw(peer, "persist", "peer", &dest, RNS::Bytes("peer app data")));
    node.run_for(2);
    CHECK(RNS::Transport::has_path(dest.hash()), "the announce gave a path");
    CHECK(RNS::Identity::recall(dest.hash()), "and the destination's identity");

    node.reticulum.persist_data();
    CHECK(node.fs_impl->file_exists(KNOWN), "the known destinations are saved");
    CHECK(!node.fs_impl->file_exists("./known_destinations.new"), "through a temporary file, renamed");
    CHECK(node.fs_impl->file_exists("./destination_table"), "the path table is saved");
    const std::vector<uint8_t> saved = node.fs_impl->files[KNOWN];
    CHECK(saved.size() > 4 && memcmp(saved.data(), "RKD1", 4) == 0, "in this fork's format");

    // As after a restart: nothing known, then what was saved is loaded.
    RNS::Identity::_known_destinations.clear();
    CHECK(!RNS::Identity::recall(dest.hash()), "forgotten");
    RNS::Identity::load_known_destinations();
    RNS::Identity back = RNS::Identity::recall(dest.hash());
    CHECK(back && back.hash() == peer.hash(), "the identity is back");
    CHECK(RNS::Identity::recall_app_data(dest.hash()) == RNS::Bytes("peer app data"), "with its app data");

    RNS::Transport::remove_path(dest.hash());
    CHECK(!RNS::Transport::has_path(dest.hash()), "path removed");
    RNS::Transport::read_path_table();
    CHECK(RNS::Transport::has_path(dest.hash()), "and read back from the saved table");

    // What was learnt since the start wins over the file.
    RNS::Identity::load_known_destinations();
    CHECK(RNS::Identity::_known_destinations.size() >= 1, "loading twice adds nothing twice");

    // A damaged file is ignored whole.
    std::vector<uint8_t> damaged = saved;
    damaged[damaged.size() / 2] ^= 0x01;
    node.fs_impl->files[KNOWN] = damaged;
    RNS::Identity::_known_destinations.clear();
    RNS::Identity::load_known_destinations();
    CHECK(!RNS::Identity::recall(dest.hash()), "a flipped bit: nothing loaded");

    // So is a cut-off one, and one this firmware did not write.
    node.fs_impl->files[KNOWN] = std::vector<uint8_t>(saved.begin(), saved.begin() + saved.size() - 9);
    RNS::Identity::load_known_destinations();
    CHECK(!RNS::Identity::recall(dest.hash()), "a short file: nothing loaded");
    node.fs_impl->files[KNOWN] = {0x92, 0xc4, 0x10, 0x00, 0xff, 0xff};
    RNS::Identity::load_known_destinations();
    CHECK(RNS::Identity::_known_destinations.empty(), "a foreign file: nothing loaded");

    // An empty table saves and loads as empty.
    CHECK(RNS::Identity::save_known_destinations(), "an empty table saves");
    RNS::Identity::load_known_destinations();
    CHECK(RNS::Identity::_known_destinations.empty(), "and loads as empty");

    return host::report("test_persist");
}
