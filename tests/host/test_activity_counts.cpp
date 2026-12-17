// What transport did, counted for telemetry (Transport::activity(); the
// numbers 59 to 69 in TELEMETRY.md): each count goes up where the node does
// what it counts, once, and the node does what it did before.
//
// Announces received, sent on, kept off LoRa by its setting, and dropped for
// their stamp; path requests taken in, answered, passed on, and one left
// unanswered (taken in, neither answered nor passed on); routes learned and
// next hops changed; packets relayed; duplicates dropped.
#include "harness.h"
#include <Cryptography/Random.h>

using RNS::Bytes;
using Activity = RNS::Transport::Activity;

static Activity activity() { return RNS::Transport::activity(); }

// Packets of a type for `hash` on the port; with `context`, only those of it.
static size_t sent(const host::Port& port, RNS::Type::Packet::types type, const Bytes& hash, int context = -1) {
    size_t n = 0;
    for (const Bytes& raw : port.sent) {
        RNS::Packet p(RNS::Destination(RNS::Type::NONE), raw);
        if (!p.unpack() || p.packet_type() != type || p.destination_hash() != hash) continue;
        if (context >= 0 && p.context() != context) continue;
        ++n;
    }
    return n;
}

// A packet from a radio for `hash`, sent straight to it.
static Bytes data_for(const Bytes& hash) {
    uint8_t head[2] = {0x00, 0x00};
    return Bytes(head, 2) + hash + Bytes("\x00", 1) + RNS::Cryptography::random(40);
}

// An announce as a transport node passes it on: its address in front, and
// the hops it had come when that node sent it.
static Bytes relayed(const Bytes& announce, const Bytes& transport_id, uint8_t hops) {
    Bytes raw;
    raw << (uint8_t)(0x40 | 0x10 | (announce.data()[0] & 0x0F)) << hops << transport_id << announce.mid(2);
    return raw;
}

// A path request; with `requester`, as a transport node sends one.
static Bytes path_request(const Bytes& destination_hash, const Bytes& requester = Bytes()) {
    return host::plain_raw("rnstransport", "path.request", destination_hash + requester + RNS::Cryptography::random(16));
}

int main() {
    host::Node node;
    host::Port& lora = node.add("lora");
    host::Port& lan = node.add("lan");
    host::Port& backbone = node.add("backbone", true);
    node.start();
    RNS::Transport::stamp_announces(false);
    RNS::Transport::stamp_path_requests(false);
    auto clear = [&] { lora.sent.clear(); lan.sent.clear(); backbone.sent.clear(); };
    const Activity start = activity();
    CHECK(start.announces_received == 0 && start.path_requests_received == 0 && start.packets_relayed == 0,
          "the counts start at 0");

    // ── An announce from a radio: received, a route learned, sent on.
    RNS::Identity far_id;
    RNS::Destination far(RNS::Type::NONE);
    const Bytes far_announce = host::announce_raw(far_id, "test", "far", &far);
    Activity before = activity();
    clear();
    lora.receive(far_announce);
    node.run_for(10);
    Activity after = activity();
    CHECK(after.announces_received == before.announces_received + 1, "an announce that comes in is counted");
    CHECK(after.paths_learned == before.paths_learned + 1, "a destination the node had no route to: a route learned");
    CHECK(after.next_hop_changes == before.next_hop_changes, "and no next hop changed");
    const uint32_t tries = after.announces_rebroadcast - before.announces_rebroadcast;
    CHECK(tries >= 1 && tries == sent(backbone, RNS::Type::Packet::ANNOUNCE, far.hash()),
          "each time it is sent on is counted, as often as it went to the backbone");

    // The same announce from another side: received, and nothing else.
    before = after;
    lan.receive(far_announce);
    node.run_for(10);
    after = activity();
    CHECK(after.announces_received == before.announces_received + 1, "a copy that comes in is counted too");
    CHECK(after.paths_learned == before.paths_learned && after.next_hop_changes == before.next_hop_changes
          && after.announces_rebroadcast == before.announces_rebroadcast, "but takes no route and is not sent on");

    // A newer announce of it through a neighbour: the next hop changes.
    const Bytes neighbour = RNS::Cryptography::random(16);
    node.advance(2);
    before = activity();
    lora.receive(relayed(host::announce_raw(far_id, "test", "far"), neighbour, 1));
    node.run_for(10);
    after = activity();
    CHECK(RNS::Transport::next_hop(far.hash()) == neighbour, "the newer announce's route is the one used");
    CHECK(after.next_hop_changes == before.next_hop_changes + 1, "a route through another neighbour: a next hop changed");
    CHECK(after.paths_learned == before.paths_learned, "and no route learned");

    // ── A packet twice: the copy is dropped, and counted.
    before = activity();
    const Bytes twice = data_for(far.hash());
    lora.receive(twice);
    node.run_for(1);
    after = activity();
    CHECK(after.duplicates_dropped == before.duplicates_dropped, "a packet the first time is no duplicate");
    lora.receive(twice);
    node.run_for(1);
    CHECK(activity().duplicates_dropped == after.duplicates_dropped + 1, "its copy is a duplicate dropped");

    // ── A radio's packet for a destination behind the backbone: relayed.
    RNS::Identity wan_id;
    RNS::Destination wan_dest(RNS::Type::NONE);
    const Bytes wan_announce = host::announce_raw(wan_id, "test", "wan", &wan_dest);
    lora.receive(data_for(wan_dest.hash()));   // the radio side mentions it: the firewall lets its announce in
    node.run_for(1);
    backbone.receive(wan_announce);
    node.run_for(10);
    CHECK(RNS::Transport::has_path(wan_dest.hash()), "a destination behind the backbone has a route");
    before = activity();
    clear();
    lora.receive(data_for(wan_dest.hash()));
    node.run_for(1);
    after = activity();
    CHECK(sent(backbone, RNS::Type::Packet::DATA, wan_dest.hash()) == 1, "a radio's packet for it goes to the backbone");
    CHECK(after.packets_relayed == before.packets_relayed + 1, "relayed once, counted once");

    // ── Kept off LoRa: none from the backbones.
    lora.iface.announces_from_backbone(false);
    RNS::Identity kept_id;
    RNS::Destination kept(RNS::Type::NONE);
    const Bytes kept_announce = host::announce_raw(kept_id, "test", "kept", &kept);
    lora.receive(data_for(kept.hash()));
    node.run_for(1);
    before = activity();
    clear();
    backbone.receive(kept_announce);
    node.run_for(10);
    after = activity();
    const uint32_t kept_tries = after.announces_rebroadcast - before.announces_rebroadcast;
    CHECK(kept_tries >= 1 && sent(lora, RNS::Type::Packet::ANNOUNCE, kept.hash()) == 0 && sent(lan, RNS::Type::Packet::ANNOUNCE, kept.hash()) >= 1,
          "a backbone's announce is sent on, on the LAN and not on LoRa");
    CHECK(after.announces_kept_off - before.announces_kept_off == kept_tries, "each try kept off LoRa is counted");
    lora.iface.announces_from_backbone(true);
    // And none in access point mode, the node's own included.
    lora.iface.mode(RNS::Type::Interface::MODE_ACCESS_POINT);
    RNS::Identity own_ap_id;
    RNS::Destination own_ap(own_ap_id, RNS::Type::Destination::IN, RNS::Type::Destination::SINGLE, "test", "own.ap");
    before = activity();
    clear();
    own_ap.announce();
    node.run_for(2);
    after = activity();
    CHECK(sent(lora, RNS::Type::Packet::ANNOUNCE, own_ap.hash()) == 0 && sent(backbone, RNS::Type::Packet::ANNOUNCE, own_ap.hash()) == 1,
          "in access point mode the node's own announce goes to the backbone only");
    CHECK(after.announces_kept_off == before.announces_kept_off + 1, "and is counted as kept off LoRa");
    lora.iface.mode(RNS::Type::Interface::MODE_FULL);

    // ── An announce without the stamp required: dropped, and counted.
    RNS::Transport::require_stamps(true);
    RNS::Identity bare_id;
    RNS::Destination bare(RNS::Type::NONE);
    const Bytes bare_announce = host::announce_raw(bare_id, "test", "bare", &bare);
    before = activity();
    lora.receive(bare_announce);
    node.run_for(2);
    after = activity();
    CHECK(!RNS::Transport::has_path(bare.hash()), "an announce without its stamp is not taken");
    CHECK(after.announces_stamp_rejected == before.announces_stamp_rejected + 1 && after.announces_received == before.announces_received + 1
          && after.paths_learned == before.paths_learned, "it came in, and was dropped for its stamp");
    RNS::Transport::require_stamps(false);

    // ── Path requests.
    RNS::Identity own_id;
    RNS::Destination own(own_id, RNS::Type::Destination::IN, RNS::Type::Destination::SINGLE, "test", "own");
    auto asked = [&](host::Port& port, const Bytes& request, const char* what, uint32_t received, uint32_t answered, uint32_t forwarded) {
        const Activity b = activity();
        port.receive(request);
        node.run_for(3);
        const Activity a = activity();
        CHECK(a.path_requests_received - b.path_requests_received == received
              && a.path_requests_answered - b.path_requests_answered == answered
              && a.path_requests_forwarded - b.path_requests_forwarded == forwarded, what);
    };
    clear();
    asked(lora, path_request(own.hash()), "a request for the node's own destination: taken in and answered", 1, 1, 0);
    CHECK(sent(lora, RNS::Type::Packet::ANNOUNCE, own.hash(), RNS::Type::Packet::PATH_RESPONSE) == 1, "with a path response");
    clear();
    asked(lora, path_request(wan_dest.hash()), "a request for a destination in the path table: taken in and answered", 1, 1, 0);
    CHECK(sent(lora, RNS::Type::Packet::ANNOUNCE, wan_dest.hash(), RNS::Type::Packet::PATH_RESPONSE) == 1, "with a path response");
    const Bytes unknown = RNS::Cryptography::random(16);
    const Bytes request = path_request(unknown);
    clear();
    asked(lora, request, "a request for an unknown destination: taken in and passed on", 1, 0, 1);
    CHECK(!backbone.sent.empty(), "it went to the backbone");
    asked(lan, request, "its copy is not taken in again", 0, 0, 0);
    asked(lan, path_request(unknown), "another for it, while that one waits, waits on it", 1, 0, 1);
    asked(lora, path_request(far.hash(), neighbour), "one from the neighbour the route goes through is taken in and left unanswered", 1, 0, 0);

    // What the counts say together: of the requests taken in, those neither
    // answered nor passed on were left unanswered.
    after = activity();
    CHECK(after.path_requests_received - after.path_requests_answered - after.path_requests_forwarded == 1,
          "received less answered less passed on is the one left unanswered");

    return host::report("test_activity_counts");
}
