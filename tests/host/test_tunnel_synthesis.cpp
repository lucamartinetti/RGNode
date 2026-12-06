// Tunnel synthesis (RETICULUM_BEHAVIOUR.md §14). A connection that has just
// been made sends one signed packet saying which transport node, which
// implementation and version, and which stamp costs are at this end; the
// node checks the one the far end sends. Before, both were empty stubs, and
// other nodes showed an RGNode as "Unknown implementation, unknown version".
//
//   ASAN_OPTIONS=detect_leaks=0 tests/host/.build/test_tunnel_synthesis --emit
//       | python tests/native/tunnel_vectors.py check
// has Reticulum's own handler check the packet made here.
#include "harness.h"
#include "tunnel_vectors.h"

#include <cstring>

using RNS::Bytes;

static Bytes synthesis_raw(const uint8_t* data, size_t size) {
    return host::plain_raw("rnstransport", "tunnel.synthesize", Bytes(data, size));
}

static const Bytes synthesis_hash() {
    RNS::Destination d(RNS::Identity(RNS::Type::NONE), RNS::Type::Destination::OUT, RNS::Type::Destination::PLAIN,
                       "rnstransport", "tunnel.synthesize");
    return d.hash();
}

// The data of the first tunnel synthesis packet in sent, or empty.
static Bytes sent_synthesis(const std::vector<Bytes>& sent) {
    for (const Bytes& raw : sent) {
        RNS::Packet p(RNS::Destination(RNS::Type::NONE), raw);
        if (p.unpack() && p.destination_hash() == synthesis_hash()) return p.data();
    }
    return Bytes();
}

int main(int argc, char** argv) {
    host::Node node;
    auto& lora = node.add("lora");
    auto& wan = node.add("wan", true);
    node.start();
    RNS::Transport::implementation("RGNode", "2.0.2");

    // ── Sending ────────────────────────────────────────────────────────────
    RNS::Transport::loop();
    CHECK(!sent_synthesis(wan.sent), "nothing is sent until a connection asks");
    wan.iface.wants_tunnel(true);
    RNS::Transport::loop();  // the main loop sends it, outside the jobs
    Bytes ours = sent_synthesis(wan.sent);
    CHECK(ours.size() > 176, "a new connection sends its tunnel synthesis, with an extension");
    CHECK(!sent_synthesis(lora.sent), "on that interface only");
    CHECK(!wan.iface.wants_tunnel(), "once");
    size_t sent_before = wan.sent.size();
    RNS::Transport::loop();
    CHECK(!sent_synthesis(std::vector<Bytes>(wan.sent.begin() + sent_before, wan.sent.end())), "and not again");
    CHECK(ours.left(64) == RNS::Transport::identity().get_public_key(), "it carries the transport identity's public key");

    if (argc == 2 && std::strcmp(argv[1], "--emit") == 0) {
        std::printf("synthesis %s\n", ours.toHex().c_str());
        return host::report("test_tunnel_synthesis");
    }

    // Our own packet, read back on another interface.
    lora.receive(synthesis_raw(ours.data(), ours.size()));
    CHECK(lora.iface.remote_transport() == RNS::Transport::identity().hash(), "our own synthesis checks out");
    CHECK(lora.iface.remote_implementation() == "RGNode" && lora.iface.remote_version() == "2.0.2", "and names RGNode 2.0.2");

    // ── Receiving, from Reticulum ─────────────────────────────────────────
    uint32_t rejected = RNS::Transport::tunnel_synthesis_rejected();
    wan.receive(synthesis_raw(TUNNEL_FULL, sizeof(TUNNEL_FULL)));
    CHECK(wan.iface.remote_transport() == Bytes(TUNNEL_SIGNER, sizeof(TUNNEL_SIGNER)), "a 1.6.1 node's synthesis: its transport id");
    CHECK(wan.iface.remote_implementation() == "RNS" && wan.iface.remote_version() == TUNNEL_VERSION, "its implementation and version");
    CHECK(RNS::Transport::tunnel_synthesis_rejected() == rejected, "and nothing rejected");
    wan.receive(synthesis_raw(TUNNEL_LEGACY, sizeof(TUNNEL_LEGACY)));
    CHECK(wan.iface.remote_implementation() == "RNS", "on the backbone side, the firewall lets in one per connection");

    lora.receive(synthesis_raw(TUNNEL_LEGACY, sizeof(TUNNEL_LEGACY)));
    CHECK(lora.iface.remote_transport() == Bytes(TUNNEL_SIGNER, sizeof(TUNNEL_SIGNER)) && lora.iface.remote_implementation().empty(),
          "one from before 1.6.1, without an extension, is taken");

    Bytes tampered(TUNNEL_FULL, sizeof(TUNNEL_FULL));
    tampered = tampered.left(100) + Bytes((const uint8_t*)"\x00", 1) + tampered.mid(101);  // a byte of the random part
    if (Bytes(TUNNEL_FULL, sizeof(TUNNEL_FULL)).mid(100, 1) == Bytes((const uint8_t*)"\x00", 1))
        tampered = tampered.left(100) + Bytes((const uint8_t*)"\x01", 1) + tampered.mid(101);
    struct Bad { const char* what; Bytes data; };
    Bad bad[] = {
        {"a changed byte breaks the signature", tampered},
        {"an extension missing an entry", Bytes(TUNNEL_MISSING, sizeof(TUNNEL_MISSING))},
        {"a cost as a whole number", Bytes(TUNNEL_WHOLE_COST, sizeof(TUNNEL_WHOLE_COST))},
        {"too short", Bytes(TUNNEL_FULL, 175)},
    };
    for (const Bad& b : bad) {
        auto& port = node.add("probe");
        uint32_t before = RNS::Transport::tunnel_synthesis_rejected();
        port.receive(synthesis_raw(b.data.data(), b.data.size()));
        CHECK(RNS::Transport::tunnel_synthesis_rejected() == before + 1 && !port.iface.remote_transport(), b.what);
    }
    return host::report("test_tunnel_synthesis");
}
