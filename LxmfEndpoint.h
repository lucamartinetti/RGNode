// ─────────────────────────────────────────────────────────────────────────────
//  LxmfEndpoint.h — the node's LXMF address, and who answers what arrives
//
//  The node has one LXMF address: an lxmf.delivery destination on its own
//  identity. Telemetry requests come to it (TelemetryResponder.h) and so do
//  firmware updates (FirmwareUpdateResponder.h). This file holds what the two
//  share: the destination, its announces, the addresses the firewall is to
//  let through, and the reading of an arriving packet as an LXMF message,
//  which is then offered to each of them in turn.
//
//  It also has what both need to write back to somebody: finding the key
//  behind an LXMF address, checking a message's signature, and signing and
//  sending a message that fits one packet.
//
//  A message comes in a packet of its own or over a link to the address, as
//  LXMF's direct delivery sends it. One that came over a link is answered on
//  that link, once its other end has shown who it is: the node then needs
//  neither a route to whoever asked nor their announce (LXMF_LINKS.md).
//
//  This file knows Reticulum but not Arduino, so tests/host_node runs it on a
//  host against Python LXMF. The formats are in RETICULUM_BEHAVIOUR.md §9.
// ─────────────────────────────────────────────────────────────────────────────
#ifndef LXMF_ENDPOINT_H
#define LXMF_ENDPOINT_H

#include <Bytes.h>
#include <Identity.h>
#include <Destination.h>
#include <Packet.h>
#include <Link.h>
#include <Interface.h>
#include <Transport.h>
#include <Log.h>
#include <Utilities/OS.h>

#include <stdint.h>
#include <string.h>
#include <set>
#include <string>
#include <vector>

#include "LxmfLite.h"

// 0: the address takes no links, only messages in a packet of their own, as
// up to 2.0.5.
#ifndef LXMF_LINKS
#define LXMF_LINKS 1
#endif
// Tests shorten these (LINK_EVERY_S, LINK_STRANGER_S, LINK_IDLE_S below).
#ifndef LXMF_LINK_EVERY_S
#define LXMF_LINK_EVERY_S 60
#endif
#ifndef LXMF_LINK_STRANGER_S
#define LXMF_LINK_STRANGER_S 30
#endif
#ifndef LXMF_LINK_IDLE_S
#define LXMF_LINK_IDLE_S 300
#endif

namespace lxmf_endpoint {

// ─── Limits ─────────────────────────────────────────────────────────────────
static const uint8_t  HANDLERS              = 2;     // telemetry, firmware updates
static const uint8_t  MENTIONS              = 8;     // addresses the firewall is to let through
// How long a message is kept while its sender's key, or the path back to
// it, is asked for; and how often the node asks, per peer.
static const double   PEER_WAIT_S           = 20;
static const double   PATH_REQUEST_INTERVAL_S = 30;
// The addresses the firewall is to let through are mentioned this often
// (Transport::firewall_mention).
static const double   MENTION_INTERVAL_S    = 30;
// While somebody's last answer went unacknowledged: how often the node asks
// its neighbours for the route to them, how long an answer waits for what
// they say, and for how long a late answer of theirs is still taken (WayBack).
static const double   ROUTE_ASK_INTERVAL_S  = 10 * 60;
static const double   ROUTE_WAIT_S          = 10;
static const double   ROUTE_DOUBT_S         = 2 * 60;
// Links to the address (LXMF_LINKS.md). Kept at once, those being set up
// among them:
static const uint8_t  LINKS                 = 3;
// A link request is answered with a proof before the node can know who
// asks: this many at once, then one in LINK_EVERY_S.
static const double   LINK_BURST            = 4;
static const double   LINK_EVERY_S          = LXMF_LINK_EVERY_S;
// A link whose other end has not shown, this long after it came up, that it
// is somebody the node answers, is closed; so is one nothing has come over
// for LINK_IDLE_S (keepalives are not something).
static const double   LINK_STRANGER_S       = LXMF_LINK_STRANGER_S;
static const double   LINK_IDLE_S           = LXMF_LINK_IDLE_S;
// When a new link wants the place of one whose other end is known, that one
// must have been quiet this long.
static const double   LINK_SPARE_S          = 60;
static const double   LINK_SETUP_S          = 30;    // a link has this long to come up before its place may go to another
// An answer goes on a link no sooner than this after its other end showed
// who it is: LXMF does that and only then starts to listen on the link.
static const double   LINK_SETTLE_S         = 0.25;
// The first announce waits for the radio and the backbone to come up.
static const double   FIRST_ANNOUNCE_S      = 30;
static const uint32_t DEFAULT_ANNOUNCE_INTERVAL_S = 2UL * 60UL * 60UL;

// What the node knows of the way back to somebody it answers: whether the
// last answer got there, and when it last asked for the route.
struct WayBack {
    RNS::PacketReceipt receipt = {RNS::Type::NONE};    // of the last answer sent
    RNS::Bytes         sent_with;        // the newest announce heard when that answer went
    RNS::Bytes         sent_by;          // and the route it took (route_to())
    RNS::Bytes         asked_with;       // and when the route was last asked for
    RNS::Interface     heard_on = {RNS::Type::NONE};   // where the peer's last message came in, while an answer waits
    double             asked_at = 0;
    double             wait_until = 0;   // an answer waits until then for a route; 0: for none
    RNS::PacketReceipt trial = {RNS::Type::NONE};      // of the first answer along a route taken in doubt
    bool               asked = false;
    bool               told = false;     // the log has said what became of the last answer
};

// Somebody the node answers: a telemetry requester, an updater.
struct Peer {
    RNS::Bytes       address;
    RNS::Identity    identity = {RNS::Type::NONE};     // from its announce, kept once known
    RNS::Destination delivery = {RNS::Type::NONE};     // where messages to it go
    double           path_requested_at = 0;
    bool             path_requested = false;
    WayBack          way;
};

// Is given every LXMF message that arrives at the address, as LxmfLite read
// it. Returns whether the message is its to deal with; if not, the next
// handler is asked.
typedef bool (*Handler)(const LxmfLite::Message& message, const RNS::Bytes& content, const RNS::Packet& packet);

// A link to the address that is up.
struct Held {
    RNS::Link  link = {RNS::Type::NONE};
    RNS::Bytes peer;             // whose LXMF address its other end has shown to be its own; empty: nobody's yet
    double     up_at = 0;
    double     shown_at = 0;
};

struct State {
    RNS::Destination destination = {RNS::Type::NONE};
    RNS::Bytes       announce_data;
    uint32_t         announce_interval_s = DEFAULT_ANNOUNCE_INTERVAL_S;
    double           next_announce = 0;
    double           next_mention = 0;
    Handler          handlers[HANDLERS] = { nullptr, nullptr };
    uint8_t          handler_count = 0;
    RNS::Bytes       mentions[MENTIONS];
    uint8_t          mention_count = 0;
    uint32_t         unclaimed = 0;      // messages nobody here took
    Held             links[LINKS];
    double           link_requests_left = LINK_BURST;    // link requests the node may answer now
    double           link_requests_counted_at = 0;
    uint32_t         links_refused = 0;  // link requests not answered
};

// Made by begin(), so that a node with no use for an LXMF address holds none
// of this, and one with it holds it where Reticulum's other objects are.
static State* state = nullptr;

// What became of the answers sent in a packet of their own, since the node
// started (telemetry: rgnode_replies_unacknowledged_total and
// rgnode_route_doubts_total). Outside State: a receipt can time out at any
// moment.
static uint32_t answers_unacknowledged = 0;   // receipts that timed out
static uint32_t routes_doubted = 0;           // routes dropped, or put in doubt, for that

inline bool     started()   { return state != nullptr; }
inline uint32_t unclaimed() { return started() ? state->unclaimed : 0; }
inline uint32_t unacknowledged_answers() { return answers_unacknowledged; }
inline uint32_t route_doubts()           { return routes_doubted; }
// The node's LXMF address; empty until begin().
inline RNS::Bytes address() { return started() ? state->destination.hash() : RNS::Bytes(); }

// Not an LXMF message, or one nobody here answers. One in sixteen is logged.
static void unclaimed_one() {
    if (state->unclaimed++ % 16 == 0) {
        RNS::notice("[LXMF] A message nobody here answers (" + std::to_string(state->unclaimed) + " so far)");
    }
}

// Called by Transport with the packet's content, decrypted: the sender's
// address, its signature, and the list.
static void on_packet(const RNS::Bytes& content, const RNS::Packet& packet) {
    if (!started()) { return; }
    LxmfLite::Message message;
    if (LxmfLite::read_message(content.data(), content.size(), message)) {
        for (uint8_t i = 0; i < state->handler_count; i++) {
            if (state->handlers[i](message, content, packet)) { return; }
        }
    }
    unclaimed_one();
}

// ─── Links ──────────────────────────────────────────────────────────────────
// LXMF's direct delivery: whoever writes to the node sets up a Reticulum
// link to the address and sends the message over it, in one packet. Both
// ends of a link send along the trail its request left, so an answer on the
// link needs no route to whoever asked.
//
// Before the node can know who asks, a link request costs it a key
// agreement, a signature and a proof on the air. So the requests it answers
// are few (LINK_BURST, LINK_EVERY_S), and so are the links it keeps (LINKS).
// What a link is good for is decided later, by what comes over it: a
// message is taken by the same rules as one in a packet of its own, and an
// answer goes on the link only when its other end has shown, with a
// signature over the link's id (Reticulum's LINKIDENTIFY, which LXMF sends),
// that it holds the key of the address the answer is for. A recorded
// request sent over a link of somebody else's gets no answer on that link.

// Whether `address` is somebody the node answers: a telemetry requester, an
// updater. They are the addresses mentioned for the firewall, the node's own
// first.
static bool answered(const RNS::Bytes& address) {
    for (uint8_t i = 1; i < state->mention_count; i++) {
        if (state->mentions[i] == address) { return true; }
    }
    return false;
}

static Held* held(const RNS::Link& link) {
    if (!started() || !link) { return nullptr; }
    for (uint8_t i = 0; i < LINKS; i++) {
        if (state->links[i].link && state->links[i].link.link_id() == link.link_id()) { return &state->links[i]; }
    }
    return nullptr;
}

static void close_link(RNS::Link link, const char* why) {
    RNS::verbose(std::string("[LXMF] Link ") + link.link_id().toHex().substr(0, 8) + " closed: " + why);
    link.teardown();
}

// Makes room for one more link: true when there is room, or was made. The
// link that goes is one that did not come up in LINK_SETUP_S, the oldest
// first; then the one of somebody known that has been quiet longest, if
// that is LINK_SPARE_S or more. A link that is being set up, or is up and
// waits for its other end to say who it is, keeps its place: the node has
// answered its request, and whoever asks next cannot tell the node that
// they matter more. Such a link is gone in half a minute if nothing comes
// of it (LINK_SETUP_S, LINK_STRANGER_S).
static bool room_for_a_link() {
    const std::set<RNS::Link> links(state->destination.links());
    if (links.size() < LINKS) { return true; }
    const double now = RNS::Utilities::OS::time();
    RNS::Link going = {RNS::Type::NONE};
    int rank = 0;
    double key = 0;
    for (const RNS::Link& link : links) {
        RNS::Link candidate(link);
        const Held* slot = held(candidate);
        int its_rank;
        double its_key;
        if (slot == nullptr) {
            if (now - candidate.request_time() < LINK_SETUP_S) { continue; }
            its_rank = 2;
            its_key = -candidate.request_time();
        }
        else if (!slot->peer) { continue; }
        else {
            const double quiet = candidate.no_data_for();
            if (quiet < LINK_SPARE_S) { continue; }
            its_rank = 1;
            its_key = quiet;
        }
        if (!going || its_rank > rank || (its_rank == rank && its_key > key)) {
            going = candidate;
            rank = its_rank;
            key = its_key;
        }
    }
    if (!going) { return false; }
    close_link(going, "its place goes to a new link");
    return true;
}

// Called for every link request to the address, before anything is worked
// out or sent for it.
static bool on_link_request(const RNS::Packet& packet) {
    if (!started()) { return false; }
    const double now = RNS::Utilities::OS::time();
    state->link_requests_left += (now - state->link_requests_counted_at) / LINK_EVERY_S;
    if (state->link_requests_left > LINK_BURST) { state->link_requests_left = LINK_BURST; }
    state->link_requests_counted_at = now;
    if (state->link_requests_left < 1 || !room_for_a_link()) {
        if (state->links_refused++ % 16 == 0) {
            RNS::notice("[LXMF] A link request not answered: too many (" + std::to_string(state->links_refused) + " so far)");
        }
        return false;
    }
    state->link_requests_left -= 1;
    return true;
}

// A message that came over a link: the address it is for, then what a
// packet of its own holds.
static void on_link_packet(const RNS::Bytes& content, const RNS::Packet& packet) {
    if (!started()) { return; }
    const RNS::Bytes& own = state->destination.hash();
    if (content.size() <= LxmfLite::HASH_LENGTH || memcmp(content.data(), own.data(), LxmfLite::HASH_LENGTH) != 0) {
        unclaimed_one();
        return;
    }
    on_packet(content.mid(LxmfLite::HASH_LENGTH), packet);
}

// The link's other end has shown which identity is its own.
static void on_link_shown(const RNS::Link& link, const RNS::Identity& identity) {
    Held* slot = held(link);
    if (slot == nullptr) { return; }
    const RNS::Bytes address = RNS::Destination::hash(identity, "lxmf", "delivery");
    if (!answered(address)) {
        close_link(slot->link, "its other end is nobody the node answers");
        return;
    }
    slot->peer = address;
    slot->shown_at = RNS::Utilities::OS::time();
    RNS::verbose("[LXMF] Link " + link.link_id().toHex().substr(0, 8) + " is " + address.toHex().substr(0, 8) + "'s");
}

static void on_link_closed(RNS::Link& link) {
    Held* slot = held(link);
    if (slot != nullptr) { *slot = Held(); }
}

static void on_link_up(RNS::Link& link) {
    if (!started()) { return; }
    for (uint8_t i = 0; i < LINKS; i++) {
        if (state->links[i].link) { continue; }
        state->links[i].link = link;
        state->links[i].up_at = RNS::Utilities::OS::time();
        link.set_packet_callback(on_link_packet);
        link.set_remote_identified_callback(on_link_shown);
        link.set_link_closed_callback(on_link_closed);
        RNS::verbose("[LXMF] Link " + link.link_id().toHex().substr(0, 8) + " is up");
        return;
    }
    // No place for it: more links came up than are kept.
    link.teardown();
}

// Closes the links nobody has a use for.
static void tend_links() {
    const double now = RNS::Utilities::OS::time();
    for (uint8_t i = 0; i < LINKS; i++) {
        Held& slot = state->links[i];
        if (!slot.link) { continue; }
        if (slot.link.status() == RNS::Type::Link::CLOSED) { slot = Held(); continue; }
        if (!slot.peer && now - slot.up_at > LINK_STRANGER_S) { close_link(slot.link, "its other end did not say who it is"); continue; }
        if (slot.link.no_data_for() > LINK_IDLE_S) { close_link(slot.link, "nothing came over it"); }
    }
}

// Sets up the node's LXMF address, with `name` as its display name. Call
// once Reticulum has started; later calls change nothing. False when the
// node has no identity yet.
inline bool begin(const char* name, uint32_t announce_interval_s) {
    if (started()) { return true; }
    if (!RNS::Transport::identity()) { return false; }

    state = new State();
    state->destination = RNS::Destination(RNS::Transport::identity(), RNS::Type::Destination::IN, RNS::Type::Destination::SINGLE, "lxmf", "delivery");
#if LXMF_LINKS
    state->destination.accepts_links(true);
    state->destination.set_link_requested_callback(on_link_request);
    state->destination.set_link_established_callback(on_link_up);
#else
    state->destination.accepts_links(false);
#endif
    state->destination.set_packet_callback(on_packet);

    if (name == nullptr) { name = ""; }
    uint8_t announce_data[80];
    size_t name_length = strlen(name);
    if (name_length > 64) { name_length = 64; }
    const size_t announce_length = LxmfLite::write_announce_data(announce_data, sizeof(announce_data), name, name_length);
    state->announce_data = RNS::Bytes(announce_data, announce_length);
    state->destination.set_default_app_data(state->announce_data);

    state->announce_interval_s = announce_interval_s ? announce_interval_s : DEFAULT_ANNOUNCE_INTERVAL_S;
    const double now = RNS::Utilities::OS::time();
    state->next_announce = now + FIRST_ANNOUNCE_S;
    state->next_mention = now;
    state->link_requests_counted_at = now;
    state->mentions[state->mention_count++] = state->destination.hash();
    return true;
}

// Handlers are asked in the order they were added.
inline bool add_handler(Handler handler) {
    if (!started() || state->handler_count >= HANDLERS) { return false; }
    state->handlers[state->handler_count++] = handler;
    return true;
}

// An address the firewall is to let through: somebody whose messages come
// in over a backbone, and whose announces carry the key and the path back.
inline void mention(const RNS::Bytes& address) {
    if (!started() || state->mention_count >= MENTIONS) { return; }
    for (uint8_t i = 0; i < state->mention_count; i++) {
        if (state->mentions[i] == address) { return; }
    }
    state->mentions[state->mention_count++] = address;
}

// Call from the main loop, on every pass: the links' upkeep, the firewall
// mentions, an announce that is due. True when it announced: that is a
// signature, and the caller leaves its own work to the next pass.
inline bool loop() {
    if (!started()) { return false; }
    const double now = RNS::Utilities::OS::time();
    tend_links();
    if (now >= state->next_mention) {
        state->next_mention = now + MENTION_INTERVAL_S;
        for (uint8_t i = 0; i < state->mention_count; i++) {
            RNS::Transport::firewall_mention(state->mentions[i]);
        }
    }
    if (now >= state->next_announce) {
        state->next_announce = now + state->announce_interval_s;
        RNS::verbose("[LXMF] Announcing " + state->destination.hash().toHex().substr(0, 8));
        state->destination.announce(state->announce_data);
        return true;
    }
    return false;
}

// ─── Writing back to somebody ───────────────────────────────────────────────

// Asks for a peer's announce, which brings its key and the path to it,
// unless the node asked a moment ago.
inline void ask_for(Peer& peer) {
    const double now = RNS::Utilities::OS::time();
    if (peer.path_requested && now - peer.path_requested_at < PATH_REQUEST_INTERVAL_S) { return; }
    peer.path_requested = true;
    peer.path_requested_at = now;
    RNS::Transport::request_path(peer.address);
}

// ─── The way back ───────────────────────────────────────────────────────────
// An answer goes along a route the node has to whoever asked. That route
// came with an announce, perhaps a day ago, and what asks can arrive long
// after the route has stopped working: the node was moved, or the neighbour
// the route goes through is gone, and the requests come through another.
// Nothing in a request says which neighbour passed it on, so the node cannot
// answer "the way it came".
//
// What it can tell is whether its last answer arrived: the peer's LXMF
// acknowledges the packet. While the last answer went unacknowledged,
//
//  - the route of the peer's newest announce, the one the node uses, is
//    the only one kept. That is the one route Reticulum has: there a newer
//    announce replaces the path, also over more hops. The others go, so
//    that nothing falls back to them;
//  - if that leaves the route the answer took, and no newer announce has
//    come since, the node asks its neighbours for the peer's path, no more
//    than once in ROUTE_ASK_INTERVAL_S, and the answer waits up to
//    ROUTE_WAIT_S for what they say. A neighbour answers with the announce
//    it holds, which the node has usually heard before: for ROUTE_DOUBT_S
//    it is taken all the same (Transport::doubt_path()), from any neighbour
//    but the failed route's own, and is then the route. A neighbour whose
//    answer arrives is one the node reaches and hears;
//  - that route is on trial (Transport::end_trial()): the route it replaced
//    is kept aside until the first answer along it is acknowledged or not.
//    Not acknowledged, the node goes back to the route it had.
//
// LXMF on Reticulum does the second for a message of its own that stays
// unproved: it drops the path, asks for it and takes what answers first.
// The node keeps the route it has until another neighbour answers, and
// keeps it aside until that neighbour's route has carried an answer, so
// that a route is never lost for want of an acknowledgement alone: on a
// link that loses most of what goes over it, the acknowledgement is lost
// more often than the answer, and the failed route's own neighbour's answer
// more often than another neighbour's.

// The route a packet to `address` takes now: the neighbour it is handed to
// and the interface it goes out on.
inline RNS::Bytes route_to(const RNS::Bytes& address) {
    RNS::Bytes route = RNS::Transport::next_hop(address);
    const RNS::Interface interface = RNS::Transport::next_hop_interface(address);
    if (interface) { route += interface.get_hash(); }
    return route;
}

// Whether the last answer sent was left unacknowledged.
inline bool unacknowledged(const WayBack& way) {
    return way.receipt && way.receipt.status() == RNS::Type::PacketReceipt::FAILED;
}

// Called by Transport when an answer's receipt times out without a proof.
static void on_answer_timeout(const RNS::PacketReceipt& receipt) {
    if (receipt.status() == RNS::Type::PacketReceipt::FAILED) { answers_unacknowledged++; }
}

// Transport::keep_newest_path(), with the routes it drops counted.
static void keep_newest(const RNS::Bytes& address) {
    const size_t before = RNS::Transport::select_all_paths(address).size();
    if (!RNS::Transport::keep_newest_path(address)) { return; }
    const size_t after = RNS::Transport::select_all_paths(address).size();
    if (before > after) { routes_doubted += (uint32_t)(before - after); }
}

// The first answer along a route taken in doubt was acknowledged, or not:
// the route stays, or the one it replaced comes back (Transport::end_trial()).
static void settle_trial(const RNS::Bytes& address, WayBack& way) {
    if (!way.trial || way.trial.status() == RNS::Type::PacketReceipt::SENT) { return; }
    const bool acknowledged = way.trial.status() == RNS::Type::PacketReceipt::DELIVERED;
    const bool last = way.trial == way.receipt;
    way.trial = {RNS::Type::NONE};
    if (RNS::Transport::end_trial(address, acknowledged)) {
        routes_doubted++;
        if (last) { way.told = true; }
        RNS::notice("[LXMF] Way back to " + address.toHex().substr(0, 8)
                    + ": the answer along the neighbour's route was not acknowledged, back to the route before");
    }
}

// A message that only the peer at `address` can have sent has arrived over
// `interface`: its signature was checked. Call before answering it.
inline void heard(const RNS::Bytes& address, WayBack& way, const RNS::Interface& interface) {
    const std::string peer = address.toHex().substr(0, 8);
    settle_trial(address, way);
    if (way.receipt && !way.told && way.receipt.status() == RNS::Type::PacketReceipt::DELIVERED) {
        way.told = true;
        RNS::verbose("[LXMF] The last answer to " + peer + " was acknowledged");
    }
    if (way.wait_until == 0 && unacknowledged(way)) {
        keep_newest(address);
        const double now = RNS::Utilities::OS::time();
        const RNS::Bytes newest = RNS::Transport::newest_path_announce(address);
        // The route left is the one that answer took, and no announce has
        // come since: that route is in doubt. Another route, or a newer
        // announce, gets its own try first. (With no route left the answer
        // asks for one itself, and waits longer.)
        const bool same = newest && newest == way.sent_with && route_to(address) == way.sent_by;
        const bool ask = same && (!way.asked || now - way.asked_at >= ROUTE_ASK_INTERVAL_S);
        if (!way.told) {
            way.told = true;
            RNS::notice("[LXMF] The last answer to " + peer + " was not acknowledged"
                        + (ask ? ": asking the neighbours for the way back"
                               : same ? "" : ": the next goes by the route of the newest announce"));
        }
        if (ask) {
            way.asked = true;
            way.asked_at = now;
            way.asked_with = newest;
            way.wait_until = now + ROUTE_WAIT_S;
            RNS::Transport::doubt_path(address, ROUTE_DOUBT_S);
            routes_doubted++;
            RNS::Transport::request_path(address);
        }
    }
    if (way.wait_until != 0) {
        // The paths back count as fresh when the wait is over, not now:
        // Transport takes a path heard from since a path request was made
        // as that request's answer, and does not send it.
        way.heard_on = interface;
        return;
    }
    // It came over this interface: the paths back through it count as fresh.
    RNS::Transport::heard_from(address, interface);
}

// Whether an answer to the peer is to wait a little longer: the route was
// asked for and nothing has come. What comes is the one route kept.
inline bool awaiting_route(const RNS::Bytes& address, WayBack& way) {
    if (way.wait_until == 0) { return false; }
    const bool came = !RNS::Transport::path_doubted(address) || RNS::Transport::newest_path_announce(address) != way.asked_with;
    if (!came && RNS::Utilities::OS::time() < way.wait_until) { return true; }
    way.wait_until = 0;
    if (came) { keep_newest(address); }
    RNS::notice("[LXMF] Way back to " + address.toHex().substr(0, 8) + ": "
                + (came ? "a neighbour answered, " + std::to_string((unsigned)RNS::Transport::hops_to(address)) + " hops"
                        : "nobody answered, the route is kept"));
    RNS::Transport::heard_from(address, way.heard_on);
    way.heard_on = {RNS::Type::NONE};
    return false;
}

// An answer has just been sent in `packet`: its receipt says later whether
// it was acknowledged.
inline void sent(const RNS::Bytes& address, WayBack& way, const RNS::Packet& packet) {
    way.receipt = packet.receipt();
    if (way.receipt) { way.receipt.set_timeout_callback(on_answer_timeout); }
    way.sent_with = RNS::Transport::newest_path_announce(address);
    way.sent_by = route_to(address);
    way.told = false;
    // The first answer along a route taken in doubt decides whether it stays.
    if (!way.trial && way.receipt && RNS::Transport::path_on_trial(address)) { way.trial = way.receipt; }
}

// The route a packet to `address` takes now, as telemetry reports it: the
// first that Transport::outbound() sends on, that of the newest announce.
struct Route {
    bool           known = false;
    uint8_t        hops = 0;
    uint32_t       next_hop = 0;      // the first 4 bytes of the next hop's transport id; 0: none, the peer is a neighbour
    RNS::Interface interface = {RNS::Type::NONE};   // where it goes out
    uint64_t       emitted = 0;       // when the peer sent that announce, on its own clock; 0: not known
};

inline Route route_now(const RNS::Bytes& address) {
    Route route;
    for (const RNS::Transport::PathEntry& path : RNS::Transport::select_all_paths(address)) {
        const RNS::Interface interface = RNS::Transport::find_interface_from_hash(path.receiving_interface);
        if (!interface) { continue; }
        route.known = true;
        route.hops = path.hops;
        if (path.next_hop != address && path.next_hop.size() >= 4) {
            const uint8_t* id = path.next_hop.data();
            route.next_hop = ((uint32_t)id[0] << 24) | ((uint32_t)id[1] << 16) | ((uint32_t)id[2] << 8) | (uint32_t)id[3];
        }
        route.interface = interface;
        route.emitted = path.emitted;
        break;
    }
    return route;
}

// ─── Answering on a link ────────────────────────────────────────────────────

// The link a message came over; none when it came in a packet of its own.
inline RNS::Link link_of(const RNS::Packet& packet) {
    if (!packet || packet.destination_type() != RNS::Type::Destination::LINK) { return {RNS::Type::NONE}; }
    return packet.link();
}

// The key of the peer at `address`, when the other end of `link` has shown
// it to be its own; none otherwise.
inline RNS::Identity shown_on(const RNS::Link& link, const RNS::Bytes& address) {
    Held* slot = held(link);
    if (slot == nullptr || slot->peer != address) { return {RNS::Type::NONE}; }
    return slot->link.get_remote_identity();
}

// Whether a message from the peer at `address` can be checked now: its key
// is kept from before (`kept`), the other end of `link` has shown it, or it
// came in an announce the node has heard.
inline bool key_at_hand(const RNS::Identity& kept, const RNS::Bytes& address, const RNS::Link& link) {
    if (kept || shown_on(link, address)) { return true; }
    return (bool)RNS::Identity::recall(address);
}

enum class Over : uint8_t {
    Packet,     // in a packet of its own, along a route to the peer
    Link,       // on the link the message came over
    Wait,       // not yet: the link's other end may still show who it is
};

// How the answer to a message goes that came over `link` at `received_at`
// from the peer at `address`. On the link when its other end has shown that
// it is that peer; LXMF shows it once its first message on the link has been
// acknowledged, so the answer waits PEER_WAIT_S for that. Otherwise, and
// when the link is gone, as an answer to a message in a packet goes.
inline Over answer_over(const RNS::Link& link, const RNS::Bytes& address, double received_at) {
    Held* slot = held(link);
    if (slot == nullptr || slot->link.status() != RNS::Type::Link::ACTIVE) { return Over::Packet; }
    const double now = RNS::Utilities::OS::time();
    if (slot->peer == address) { return now - slot->shown_at >= LINK_SETTLE_S ? Over::Link : Over::Wait; }
    if (slot->peer) { return Over::Packet; }
    return now - received_at < PEER_WAIT_S ? Over::Wait : Over::Packet;
}

// Sends what sign_for() made on a link: the peer's address in front, as
// LXMF has a message on a link. Not sent again.
inline bool send_on(const RNS::Link& link, const RNS::Bytes& address, const RNS::Bytes& message) {
    Held* slot = held(link);
    if (slot == nullptr) { return false; }
    RNS::Packet packet(slot->link, address + message);
    packet.send();
    return packet.sent();
}

enum class Known : uint8_t {
    Yes,
    NotYet,     // its announce has not been heard; it was asked for
    Wrong,      // the key heard is not this address's
};

// The key behind a peer's address: the one the other end of `link` has shown
// to be its own, when the message came over a link and it has; else from
// the peer's announce.
inline Known know(Peer& peer, const RNS::Link& link = {RNS::Type::NONE}) {
    if (peer.identity) { return Known::Yes; }
    peer.identity = shown_on(link, peer.address);
    if (!peer.identity) { peer.identity = RNS::Identity::recall(peer.address); }
    if (!peer.identity) {
        ask_for(peer);
        return Known::NotYet;
    }
    peer.delivery = RNS::Destination(peer.identity, RNS::Type::Destination::OUT, RNS::Type::Destination::SINGLE, "lxmf", "delivery");
    if (peer.delivery.hash() != peer.address) {
        peer.identity = {RNS::Type::NONE};
        peer.delivery = {RNS::Type::NONE};
        return Known::Wrong;
    }
    return Known::Yes;
}

// What a message's signature is made over: the two addresses and the list,
// then the hash of those, which is the message's id.
inline void signed_part(const LxmfLite::Message& message, RNS::Bytes& signed_bytes, RNS::Bytes& id) {
    RNS::Bytes hashed;
    hashed.append(state->destination.hash());
    hashed.append(message.source, LxmfLite::HASH_LENGTH);
    hashed.append(message.list_head, message.list_head_length);
    hashed.append(message.elements, message.elements_length);
    id = RNS::Identity::full_hash(hashed);
    signed_bytes = hashed + id;
}

// A message from the node to a peer, ready to be sent: the node's address,
// its signature, and the list. One signature.
inline RNS::Bytes sign_for(const Peer& peer, const uint8_t* list, size_t list_length) {
    const RNS::Bytes& own = state->destination.hash();
    RNS::Bytes hashed;
    hashed.append(peer.address);
    hashed.append(own);
    hashed.append(list, list_length);
    const RNS::Bytes signature = RNS::Transport::identity().sign(hashed + RNS::Identity::full_hash(hashed));
    RNS::Bytes message;
    message.append(own);
    message.append(signature);
    message.append(list, list_length);
    return message;
}

// Sends what sign_for() made, in one packet. Its receipt says whether the
// peer acknowledged it (WayBack); the message is not sent again. One key
// agreement. Never call it without a path to the peer: a packet with none
// goes out on every interface.
inline bool send_to(Peer& peer, const RNS::Bytes& message) {
    RNS::Packet packet(peer.delivery, message, RNS::Type::Packet::DATA, RNS::Type::Packet::CONTEXT_NONE,
                       RNS::Type::Transport::BROADCAST, RNS::Type::Packet::HEADER_1, {RNS::Bytes::NONE}, true);
    packet.send();
    if (!packet.sent()) { return false; }
    sent(peer.address, peer.way, packet);
    return true;
}

} // namespace lxmf_endpoint

#endif // LXMF_ENDPOINT_H
