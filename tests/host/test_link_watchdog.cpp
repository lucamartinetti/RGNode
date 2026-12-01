// The link watchdog (Link::watchdog_job, from Transport's jobs), as
// Reticulum's: a link whose handshake never completes is closed after its
// establishment timeout; an active link that hears nothing goes stale after
// its stale time, and is closed, with a LINKCLOSE, a little after. Before, a
// link left the tables only on a LINKCLOSE from its peer.
#include "harness.h"
#include <Cryptography/Random.h>

using RNS::Bytes;

static Bytes link_request(const RNS::Destination& to) {
    uint8_t sig[3] = {0x20, 0x01, 0xF4};   // AES-256-CBC, MTU 500
    RNS::Packet packet(to, RNS::Cryptography::random(64) + Bytes(sig, 3), RNS::Type::Packet::LINKREQUEST);
    packet.pack();
    return packet.raw();
}

int main() {
    host::Node node;
    auto& lora = node.add("lora");
    node.add("wan", true);
    node.start();

    // A destination that takes links (none of the firmware's own does).
    RNS::Identity id;
    RNS::Destination open(id, RNS::Type::Destination::IN, RNS::Type::Destination::SINGLE, "test", "watchdog");
    RNS::Destination open_out(id, RNS::Type::Destination::OUT, RNS::Type::Destination::SINGLE, "test", "watchdog");

    // A request whose peer never sends the RTT packet: closed after the
    // establishment timeout (6 s a hop plus the 360 s keepalive).
    lora.receive(link_request(open_out));
    node.run_for(1);
    CHECK(RNS::Transport::get_active_links().size() == 1, "the link is kept while its handshake runs");
    node.run_for(300, 5.0);
    CHECK(RNS::Transport::get_active_links().size() == 1, "still there before the establishment timeout");
    node.run_for(120, 5.0);
    CHECK(RNS::Transport::get_active_links().empty(), "closed and gone after it");

    // An active link that goes quiet: stale after its stale time (720 s),
    // then closed with a LINKCLOSE.
    lora.receive(link_request(open_out));
    node.run_for(1);
    CHECK(RNS::Transport::get_active_links().size() == 1, "a second link");
    RNS::Link link = *RNS::Transport::get_active_links().begin();
    link.status(RNS::Type::Link::ACTIVE);
    link.last_inbound(RNS::Utilities::OS::time());
    node.run_for(700, 5.0);
    CHECK(link.status() == RNS::Type::Link::ACTIVE, "active while within its stale time");
    const size_t sent = lora.sent.size();
    node.run_for(30, 1.0);
    CHECK(link.status() == RNS::Type::Link::CLOSED, "stale, then closed");
    CHECK(lora.sent.size() > sent, "with a LINKCLOSE sent");
    node.run_for(2);
    CHECK(RNS::Transport::get_active_links().empty(), "and gone from the tables");

    return host::report("test_link_watchdog");
}
