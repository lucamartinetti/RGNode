// The transport identity outlives its file (IdentityKeep.h): a node whose
// filesystem was formatted comes back under the same address, from the copy
// in NVS, and the copy follows the identity in use.
#include "harness.h"
#include "../../IdentityKeep.h"

struct FakeCopy : identity_keep::Copy {
    RNS::Bytes value;
    int puts = 0;
    RNS::Bytes get() override { return value; }
    bool put(const RNS::Bytes& key) override { value = key; ++puts; return true; }
};

static const char* FILE_PATH = "./transport_identity";

int main() {
    host::Node node;
    node.add("lora");

    // A node's identity, as an earlier run kept it in NVS.
    RNS::Identity before;
    FakeCopy copy;
    copy.value = before.get_private_key();
    CHECK(copy.value.size() == identity_keep::KEY_SIZE, "a private key is 64 bytes");

    // The filesystem was formatted: no file. Nothing is put back before the
    // instance sets the storage path, so restore() runs after it, as in setup().
    node.reticulum = RNS::Reticulum();
    node.reticulum.transport_enabled(true);
    CHECK(!node.fs_impl->file_exists(FILE_PATH), "the file is gone");
    CHECK(identity_keep::restore(copy), "restore() puts the file back");
    CHECK(node.fs_impl->file_exists(FILE_PATH), "the file is there again");
    node.reticulum.start();
    CHECK(RNS::Transport::identity().hash() == before.hash(), "the node starts under its old address");
    CHECK(!identity_keep::keep(copy) && copy.puts == 0, "the copy already matches: nothing written");

    // The file holds a key: it is the identity, restore() leaves it alone.
    RNS::Identity other;
    FakeCopy stale;
    stale.value = other.get_private_key();
    CHECK(!identity_keep::restore(stale), "a file with a key is not replaced");
    RNS::Bytes held;
    node.fs_impl->read_file(FILE_PATH, held);
    CHECK(held == before.get_private_key(), "and keeps its key");
    // ...and keep() brings the copy into line with it.
    CHECK(identity_keep::keep(stale) && stale.value == before.get_private_key(), "a stale copy follows the identity");

    // A first boot: no copy yet. keep() makes one.
    FakeCopy empty;
    CHECK(identity_keep::keep(empty) && empty.value == before.get_private_key(), "the first start keeps a copy");

    // A damaged file (not 64 bytes) counts as gone.
    node.fs_impl->files[FILE_PATH] = std::vector<uint8_t>(10, 0xAB);
    CHECK(identity_keep::restore(copy), "a short file is replaced from the copy");
    node.fs_impl->read_file(FILE_PATH, held);
    CHECK(held == before.get_private_key(), "with the kept key");

    // No file and no usable copy: nothing to do (Transport makes a new one).
    node.fs_impl->files.erase(FILE_PATH);
    FakeCopy junk;
    junk.value = RNS::Bytes("short");
    CHECK(!identity_keep::restore(junk), "a copy that is not a key is ignored");
    CHECK(!node.fs_impl->file_exists(FILE_PATH), "and no file is made from it");

    return host::report("test_identity_keep");
}
