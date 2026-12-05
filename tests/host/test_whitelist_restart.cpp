// The firewall's whitelist of local devices after a restart
// (RETICULUM_BEHAVIOUR.md §12). It is kept in memory only; the path table's
// saved routes are not. A route restored at start that was learned on the
// LAN side puts its destination back on the list, so the backbone reaches the
// device at once, not when it next announces.
//
// A real restart: this program runs itself twice, as two processes on one
// directory of files, as a node runs twice on one flash.
#include "harness.h"
#include "../../PosixFileSystem.h"

#include <cstdlib>
#include <string>

using RNS::Bytes;

// A LoRa device with the same identity in both runs.
static RNS::Identity device_identity() {
    RNS::Identity identity(false);
    identity.load_private_key(host::hex("1111111111111111111111111111111111111111111111111111111111111111"
                                        "2222222222222222222222222222222222222222222222222222222222222222"));
    return identity;
}

// A data packet for dest, sent to this node as the next hop (header type 2).
static Bytes data_via_node(const Bytes& destination_hash) {
    uint8_t head[2] = {0x40 | 0x10, 0};
    return Bytes(head, 2) + RNS::Transport::identity().hash() + destination_hash + Bytes("\x00", 1) + Bytes("payload");
}

static int run(const char* root, bool after_restart) {
    host::Node node;
    // In place of the harness's files in memory. Reticulum names its files
    // "./name": the root ends in a slash.
    static RNS::FileSystem files(new PosixFileSystem(std::string(root) + "/"));
    RNS::Utilities::OS::register_filesystem(files);
    auto& lora = node.add("lora");
    auto& wan = node.add("wan", true);
    node.start();

    RNS::Identity identity = device_identity();
    RNS::Destination device({RNS::Type::NONE});
    Bytes announce = host::announce_raw(identity, "test", "device", &device);
    const Bytes unknown = host::hex("00112233445566778899aabbccddeeff");

    if (!after_restart) {
        lora.receive(announce);
        size_t sent = lora.sent.size();
        wan.receive(data_via_node(device.hash()));
        CHECK(lora.sent.size() == sent + 1, "before: the device heard on LoRa is reached from the backbone");
        node.reticulum.persist_data();
        return host::report("test_whitelist_restart (before)");
    }

    CHECK(RNS::Transport::has_path(device.hash()), "after: its route is restored from the files");
    size_t sent = lora.sent.size();
    wan.receive(data_via_node(device.hash()));
    CHECK(lora.sent.size() == sent + 1, "after: it is reached from the backbone without announcing again");
    uint32_t blocked = RNS::Transport::firewall_blocked_count();
    wan.receive(data_via_node(unknown));
    CHECK(RNS::Transport::firewall_blocked_count() == blocked + 1, "after: a destination never heard is still blocked");
    return host::report("test_whitelist_restart (after)");
}

int main(int argc, char** argv) {
    if (argc == 3) return run(argv[2], std::string(argv[1]) == "after");

    char root_template[] = "/tmp/rgnode-wlrestart-XXXXXX";
    const char* root = mkdtemp(root_template);
    CHECK(root != nullptr, "a temporary directory");
    const std::string self = argv[0];
    int before = std::system((self + " before " + root).c_str());
    int after = std::system((self + " after " + root).c_str());
    std::system((std::string("rm -rf ") + root).c_str());
    CHECK(before == 0, "the first run passes");
    CHECK(after == 0, "the run after the restart passes");
    return host::report("test_whitelist_restart");
}
