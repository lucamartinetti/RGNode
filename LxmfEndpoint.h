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
//  This file knows Reticulum but not Arduino, so tests/host_node runs it on a
//  host against Python LXMF. The formats are in RETICULUM_BEHAVIOUR.md §9.
// ─────────────────────────────────────────────────────────────────────────────
#ifndef LXMF_ENDPOINT_H
#define LXMF_ENDPOINT_H

#include <Bytes.h>
#include <Identity.h>
#include <Destination.h>
#include <Packet.h>
#include <Interface.h>
#include <Transport.h>
#include <Log.h>
#include <Utilities/OS.h>

#include <stdint.h>
#include <string.h>
#include <string>

#include "LxmfLite.h"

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
};

// Made by begin(), so that a node with no use for an LXMF address holds none
// of this, and one with it holds it where Reticulum's other objects are.
static State* state = nullptr;

inline bool     started()   { return state != nullptr; }
inline uint32_t unclaimed() { return started() ? state->unclaimed : 0; }
// The node's LXMF address; empty until begin().
inline RNS::Bytes address() { return started() ? state->destination.hash() : RNS::Bytes(); }

// Called by Transport with the packet's content, decrypted.
static void on_packet(const RNS::Bytes& content, const RNS::Packet& packet) {
    if (!started()) { return; }
    LxmfLite::Message message;
    if (LxmfLite::read_message(content.data(), content.size(), message)) {
        for (uint8_t i = 0; i < state->handler_count; i++) {
            if (state->handlers[i](message, content, packet)) { return; }
        }
    }
    // Not an LXMF message, or one nobody here answers. One in sixteen is logged.
    if (state->unclaimed++ % 16 == 0) {
        RNS::notice("[LXMF] A message nobody here answers (" + std::to_string(state->unclaimed) + " so far)");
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
    state->destination.accepts_links(false);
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

// Call from the main loop: an announce that is due, or the firewall mentions.
inline void loop() {
    if (!started()) { return; }
    const double now = RNS::Utilities::OS::time();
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
    }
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
//  - the route of the peer's newest announce is the only one kept. That is
//    the one route Reticulum has: there a newer announce replaces the path,
//    also over more hops. The node otherwise prefers the route with the
//    fewest hops of up to three, which after a move is the old one;
//  - if that leaves the route the answer took, and no newer announce has
//    come since, the node asks its neighbours for the peer's path, no more
//    than once in ROUTE_ASK_INTERVAL_S, and the answer waits up to
//    ROUTE_WAIT_S for what they say. A neighbour answers with the announce
//    it holds, which the node has usually heard before: for ROUTE_DOUBT_S
//    it is taken all the same (Transport::doubt_path()), from any neighbour
//    but the failed route's own, and is then the route. A neighbour whose
//    answer arrives is one the node reaches and hears.
//
// LXMF on Reticulum does the second for a message of its own that stays
// unproved: it drops the path, asks for it and takes what answers first.
// The node keeps the route it has until another neighbour answers, so that
// a route is never lost for want of an acknowledgement alone: on a link
// that loses most of what goes over it, the acknowledgement is lost more
// often than the answer.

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

// A message that only the peer at `address` can have sent has arrived over
// `interface`: its signature was checked. Call before answering it.
inline void heard(const RNS::Bytes& address, WayBack& way, const RNS::Interface& interface) {
    const std::string peer = address.toHex().substr(0, 8);
    if (way.receipt && !way.told && way.receipt.status() == RNS::Type::PacketReceipt::DELIVERED) {
        way.told = true;
        RNS::verbose("[LXMF] The last answer to " + peer + " was acknowledged");
    }
    if (way.wait_until == 0 && unacknowledged(way)) {
        RNS::Transport::keep_newest_path(address);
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
    if (came) { RNS::Transport::keep_newest_path(address); }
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
    way.sent_with = RNS::Transport::newest_path_announce(address);
    way.sent_by = route_to(address);
    way.told = false;
}

enum class Known : uint8_t {
    Yes,
    NotYet,     // its announce has not been heard; it was asked for
    Wrong,      // the key heard is not this address's
};

// The key behind a peer's address, from its announce.
inline Known know(Peer& peer) {
    if (peer.identity) { return Known::Yes; }
    peer.identity = RNS::Identity::recall(peer.address);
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
