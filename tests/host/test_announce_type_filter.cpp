// Announce type filter (RETICULUM_BEHAVIOUR.md §15): announces of an ignored
// type, and with "required only" those of a type not allowed, are dropped on
// arrival, before anything is kept for them. Off by default.
#include "harness.h"

using RNS::Bytes;

// An announce as it arrives having come hops_on_wire hops already (0: from
// the device itself).
static Bytes announce(const char* app, const char* aspect, uint8_t hops_on_wire, RNS::Destination& dest) {
    RNS::Identity identity;
    Bytes raw = host::announce_raw(identity, app, aspect, &dest);
    Bytes out = raw.left(1) + Bytes(&hops_on_wire, 1) + raw.mid(2);
    return out;
}

static host::Node* the_node = nullptr;

// Whether an announce of that type is taken. Announces come 2 s apart, slower
// than ingress control's flood threshold (§1).
static bool learnt(host::Port& port, const char* app, const char* aspect, uint8_t hops_on_wire) {
    the_node->advance(2);
    RNS::Destination dest({RNS::Type::NONE});
    port.receive(announce(app, aspect, hops_on_wire, dest));
    return RNS::Transport::has_path(dest.hash());
}

int main() {
    host::Node node;
    the_node = &node;
    auto& lora = node.add("lora");
    auto& wan = node.add("wan", true);
    node.start();

    CHECK(learnt(lora, "noisy", "app", 2) && learnt(lora, "lxmf", "delivery", 2), "off by default: every type is taken");
    CHECK(RNS::Transport::announces_type_filtered() == 0, "and nothing counted");

    // Ignored types, by name and by name hash.
    CHECK(RNS::Transport::ignore_destination_type("noisy.app"), "a type by its full name");
    Bytes other_hash = RNS::Destination::name_hash("other", "chatter");
    CHECK(RNS::Transport::ignore_destination_type("<" + other_hash.toHex() + ">"), "a type by its name hash");
    CHECK(!RNS::Transport::ignore_destination_type("<12ab>") && !RNS::Transport::ignore_destination_type(" "), "and nothing else");
    CHECK(!learnt(lora, "noisy", "app", 2), "an ignored type is not taken");
    CHECK(!learnt(lora, "noisy", "app", 0), "not even from a device of the node's own");
    CHECK(!learnt(wan, "other", "chatter", 1), "a type ignored by its hash, on any interface");
    CHECK(learnt(lora, "lxmf", "delivery", 2), "other types still are");
    CHECK(RNS::Transport::announces_type_filtered() == 3, "each one dropped is counted");

    // Required only.
    RNS::Transport::clear_destination_types();
    RNS::Transport::required_types_only(true);
    CHECK(RNS::Transport::allow_destination_type("nomadnetwork.node"), "a type allowed");
    CHECK(learnt(lora, "nomadnetwork", "node", 3), "an allowed type is taken from afar");
    CHECK(learnt(lora, "lxmf", "delivery", 3), "lxmf.delivery is allowed with it, for telemetry and updates");
    CHECK(!learnt(lora, "random", "thing", 3), "a type not allowed is not taken from afar");
    CHECK(learnt(lora, "random", "thing", 0), "but is from a device directly on the node's own interface");
    CHECK(!learnt(wan, "random", "thing", 0), "not from the backbone's own, though");

    RNS::Transport::required_types_only(false);
    CHECK(learnt(lora, "random", "thing", 3), "turned off, every type is taken again");
    return host::report("test_announce_type_filter");
}
