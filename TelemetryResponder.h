// ─────────────────────────────────────────────────────────────────────────────
//  TelemetryResponder.h — answers telemetry requests sent to the node by LXMF
//
//  The node has an LXMF address (LxmfEndpoint.h). A requester the operator
//  has listed sends it an LXMF message holding Sideband's telemetry request
//  command, in one packet; the node acknowledges the packet and sends back
//  one LXMF message holding its telemetry (TELEMETRY.md; the formats are in
//  RETICULUM_BEHAVIOUR.md §9).
//
//  Nobody else gets an answer, and the node sends nothing it was not asked
//  for except the announce of its address. What a request costs the node is
//  spread over passes of the main loop, one signature or key agreement to a
//  pass, and one request is in hand at a time.
//
//  A listed requester can also ask whom the node hears by radio, directly
//  and through relays, when the operator has turned that on
//  (RadioNeighbours.h, RADIO_NEIGHBOURS.md). That request is held to the same
//  checks and shares the same one reply a minute.
//
//  This file knows Reticulum but not Arduino: the firmware's side of it is
//  Telemetry.h, and tests/host_node runs it on a host against Python LXMF.
// ─────────────────────────────────────────────────────────────────────────────
#ifndef TELEMETRY_RESPONDER_H
#define TELEMETRY_RESPONDER_H

#include <Bytes.h>
#include <Identity.h>
#include <Destination.h>
#include <Packet.h>
#include <Transport.h>
#include <Log.h>
#include <Utilities/OS.h>

#include <stdint.h>
#include <string.h>
#include <string>

#include "LxmfLite.h"
#include "LxmfEndpoint.h"
#include "Metrics.h"
#include "RadioNeighbours.h"

namespace telemetry {

// ─── Limits ─────────────────────────────────────────────────────────────────
static const uint8_t  REQUESTERS            = 4;     // addresses that may ask
// A requester gets one reply in this long. A reply is two LoRa frames.
#ifndef TELEMETRY_REPLY_INTERVAL_S
#define TELEMETRY_REPLY_INTERVAL_S 60
#endif
static const double   REPLY_INTERVAL_S      = TELEMETRY_REPLY_INTERVAL_S;
// LXMF sends a message again until its packet is acknowledged, five times in
// all. A copy of the request just answered is acknowledged again, this many
// times, and not answered again.
static const uint8_t  REPEAT_PROOFS         = 4;
// How long a request is kept while the requester's key, or the path back to
// it, is asked for; and how often the node asks, per requester.
static const double   REQUESTER_WAIT_S      = 20;
static const double   PATH_REQUEST_INTERVAL_S = 30;
static const uint32_t DEFAULT_ANNOUNCE_INTERVAL_S = lxmf_endpoint::DEFAULT_ANNOUNCE_INTERVAL_S;

// The side an interface is on (Metrics::Side), 0 for none: the firmware
// knows its interfaces (Telemetry.h), this file does not.
typedef uint8_t (*SideOf)(const RNS::Interface& interface);

struct Settings {
    const char* name;                    // the address's display name, in its announce
    uint32_t    announce_interval_s;     // 0: DEFAULT_ANNOUNCE_INTERVAL_S
    uint8_t     requester_count;
    uint8_t     requesters[REQUESTERS][LxmfLite::HASH_LENGTH];
    SideOf      side_of;                 // none: the replies say no side
    bool        neighbours;              // keep the tables of radio neighbours, and answer requests for them
};

// Fills in what the node measures. Called once for each reply, after the
// way back (way_back()), which comes first.
typedef void (*Collect)(Metrics::Sample& sample, Metrics::Battery& battery);

// ─── Module state ───────────────────────────────────────────────────────────
struct Requester {
    RNS::Bytes       address;
    RNS::Identity    identity = {RNS::Type::NONE};     // from its announce, kept once known
    RNS::Destination delivery = {RNS::Type::NONE};     // where replies to it go
    double           newest_request = 0;     // the time in the newest request answered
    bool             floor_known = false;    // newest_request came from Floors (before a restart)
    RNS::Bytes       answered_id;            // that request's id
    uint8_t          repeat_proofs = 0;
    double           answered_at = 0;
    bool             answered = false;
    double           path_requested_at = 0;
    bool             path_requested = false;
    lxmf_endpoint::WayBack way;              // whether the last reply got there
    bool             last_in_packet = false; // the last reply went in a packet, not on a link
    bool             telemetry_lost = false; // the last telemetry went unacknowledged, and a table went after it
    Metrics::Schedule schedule;              // which values its replies carry (Metrics.h)
};

enum class Step : uint8_t {
    Idle,
    Verify,     // check the request's signature (waits for the requester's key)
    Prove,      // acknowledge the request's packet
    Build,      // gather the values, write the reply, sign it (waits for a path)
    Send,       // encrypt the reply and send it
};

struct State {
    Collect          collect = nullptr;
    SideOf           side_of = nullptr;
    Requester        requesters[REQUESTERS];
    uint8_t          requester_count = 0;
    uint32_t         replies = 0;
    uint32_t         rejected = 0;
    // The radio neighbours; none with that turned off.
    RadioNeighbours::Tables* neighbours = nullptr;

    // The request in hand.
    Step             step = Step::Idle;
    uint8_t          requester = 0;
    bool             repeat = false;         // a copy of the request just answered: acknowledge only
    uint8_t          for_table = 0;          // the table of radio neighbours it asks for; 0: telemetry
    uint8_t          table_skip = 0;         // the entries of it to pass over
    RNS::Packet      packet = {RNS::Type::NONE};
    RNS::Link        link = {RNS::Type::NONE};   // the link it came over; none: in a packet of its own
    RNS::Bytes       id;
    RNS::Bytes       signature;
    RNS::Bytes       signed_part;
    double           timestamp = 0;          // the requester's clock, in the request
    double           received_at = 0;
    double           wait_until = 0;
    bool             waiting = false;
    RNS::Bytes       reply;                  // sender, signature, list
    uint16_t         reply_values = 0;
    uint8_t          reply_groups = 0;       // Metrics::Packed::groups
    uint32_t         reply_settings = 0;     // Metrics::Schedule::digest() of its settings
    // What the steps took, for the log: checking, proving, writing and signing.
    uint32_t         verify_ms = 0;
    uint32_t         prove_ms = 0;
    uint32_t         build_ms = 0;
};

// Made by begin(), so that a node with telemetry off holds none of it, and
// one with it on holds it where Reticulum's other objects are.
static State* state = nullptr;

// The time in the newest request answered, per requester, kept where it
// outlives a restart (NVS on the board: Telemetry.h). Without it, a request
// recorded off the air was answered again after every restart: the floor
// that refuses it was in RAM only. Given before begin(); none on a host
// unless a test gives one.
struct Floors {
    virtual ~Floors() {}
    // false when nothing is kept for this address.
    virtual bool get(const RNS::Bytes& address, double& timestamp) = 0;
    virtual void put(uint8_t slot, const RNS::Bytes& address, double timestamp) = 0;
};
static Floors* floors = nullptr;
inline void keep_floors(Floors* store) { floors = store; }

inline bool     started()  { return state != nullptr; }
inline uint32_t replies()  { return started() ? state->replies : 0; }
// Messages that got no reply: those a requester sent, and those that were
// nobody's here to answer.
inline uint32_t rejected() { return started() ? state->rejected + lxmf_endpoint::unclaimed() : 0; }
// The node's LXMF address; empty until begin().
inline RNS::Bytes address() { return started() ? lxmf_endpoint::address() : RNS::Bytes(); }

static void done() {
    state->step = Step::Idle;
    state->repeat = false;
    state->waiting = false;
    state->packet = {RNS::Type::NONE};
    state->link = {RNS::Type::NONE};
    state->id.clear();
    state->signature.clear();
    state->signed_part.clear();
    state->reply.clear();
}

// Every message that gets no reply is counted; one in sixteen is logged.
static void reject(const char* why) {
    if (state->rejected++ % 16 == 0) {
        RNS::notice(std::string("[Telemetry] Not answered: ") + why + " (" + std::to_string(state->rejected) + " requests not answered so far)");
    }
}

// Asks for the requester's announce, which brings its key and the path to
// it, unless the node asked a moment ago.
static void ask_for(Requester& requester) {
    const double now = RNS::Utilities::OS::time();
    if (requester.path_requested && now - requester.path_requested_at < PATH_REQUEST_INTERVAL_S) { return; }
    requester.path_requested = true;
    requester.path_requested_at = now;
    RNS::Transport::request_path(requester.address);
}

// ─── Radio neighbours ───────────────────────────────────────────────────────
// The tables' clock, in seconds: time since start, which nothing sets.
static uint32_t neighbour_clock() { return (uint32_t)(RNS::ingress_clock() / 1000); }

// Transport hands every announce here that came by radio and whose signature
// is good, each copy of it (Transport::set_radio_announce_callback()).
// It carries the public key of the identity that made it, and, passed on, the
// transport id of who sent this copy. The identity is proven; the hops and
// the transport id are not signed.
//
// One hop counted: the device it was made on sent the frame itself. Its
// header names that device when the announce is a program's and the device's
// shared Reticulum instance sent it, which does not count a hop. More hops:
// the one named is a relay. With hops and nobody named it is left out.
//
// A relay's answer to a path request is an announce out of its path table,
// of any age: it does not say that the node was heard, and is not entered.
// With one hop the device sent it, and was heard.
static void on_radio_announce(const RNS::Packet& packet, const RNS::RadioSignal& signal) {
    if (!started() || state->neighbours == nullptr) { return; }
    static_assert(RadioNeighbours::LORA == RNS::RadioSignal::LORA && RadioNeighbours::BLE == RNS::RadioSignal::BLE, "the media are the same");
    const bool straight = packet.hops() == 1, named = packet.header_type() == RNS::Type::Packet::HEADER_2;
    if (!straight && (!named || packet.context() == RNS::Type::Packet::PATH_RESPONSE)) { return; }
    const RNS::Bytes& own = RNS::Transport::identity().hash();
    const RNS::Bytes& sender = packet.transport_id();
    if (named && (sender.size() != RadioNeighbours::ID_LENGTH || sender == own)) { return; }
    const RNS::Bytes id = RNS::Identity::truncated_hash(packet.data().left(RNS::Type::Identity::KEYSIZE / 8));
    if (id == own) { return; }
    const uint32_t at = (uint32_t)(signal.at / 1000);
    if (straight) { state->neighbours->heard_directly(id.data(), signal.medium, signal.rssi, signal.snr, at, named ? sender.data() : nullptr); }
    else { state->neighbours->heard_through(id.data(), sender.data(), packet.hops(), signal.medium, signal.rssi, signal.snr, at); }
}

// The tables; nullptr with telemetry or the neighbours turned off.
inline const RadioNeighbours::Tables* neighbours() { return started() ? state->neighbours : nullptr; }

// ─── A message arrives ──────────────────────────────────────────────────────
// Called by LxmfEndpoint with an LXMF message that came to the node's
// address. A telemetry request from a listed requester, or its request for
// the radio neighbours, is this file's to deal with; anything else is not.
// Only cheap checks here; the signature waits for the next pass of loop().
static bool on_message(const LxmfLite::Message& message, const RNS::Bytes& content, const RNS::Packet& packet) {
    (void)content;
    if (!started()) { return false; }

    int8_t found = -1;
    for (uint8_t i = 0; i < state->requester_count; i++) {
        if (memcmp(state->requesters[i].address.data(), message.source, LxmfLite::HASH_LENGTH) == 0) { found = (int8_t)i; }
    }
    if (found < 0) { return false; }
    Requester& requester = state->requesters[found];

    uint8_t for_table = 0, table_skip = 0;
    if (!LxmfLite::has_telemetry_request(message.fields, message.fields_length)) {
        if (!RadioNeighbours::read_request(message.fields, message.fields_length, for_table, table_skip)) { return false; }
        // Not acknowledged either, as by firmware that knows no such request.
        if (state->neighbours == nullptr) { reject("asked for the radio neighbours, which are off"); return true; }
    }
    if (state->step != Step::Idle) {
        // One request is in hand at a time. One that waits for its
        // requester's key gives way to one that can be checked now: a
        // message under a requester's address takes no key to write, so the
        // key of the one in hand may never come, and until the wait is over
        // it would keep out every request that is what it says.
        const bool gives_way = state->step == Step::Verify && state->waiting
                               && lxmf_endpoint::key_at_hand(requester.identity, requester.address, lxmf_endpoint::link_of(packet));
        reject(gives_way ? "gave way to a request that can be checked" : "busy with another request");
        if (!gives_way) { return true; }
        done();
    }

    // The message's id: the hash of the two addresses and the list.
    RNS::Bytes hashed;
    hashed.append(lxmf_endpoint::address());
    hashed.append(message.source, LxmfLite::HASH_LENGTH);
    hashed.append(message.list_head, message.list_head_length);
    hashed.append(message.elements, message.elements_length);
    const RNS::Bytes id = RNS::Identity::full_hash(hashed);

    const double now = RNS::Utilities::OS::time();
    if (requester.answered && id == requester.answered_id) {
        // LXMF sent it again: its acknowledgement was lost, or is on its way.
        if (requester.repeat_proofs >= REPEAT_PROOFS) { reject("a request already answered, sent again too often"); return true; }
        requester.repeat_proofs++;
        state->repeat = true;
        state->packet = packet;
        state->link = lxmf_endpoint::link_of(packet);
        state->step = Step::Prove;
        return true;
    }
    if ((requester.answered || requester.floor_known) && message.timestamp <= requester.newest_request) { reject("older than the last request answered"); return true; }
    if (requester.answered && now - requester.answered_at < REPLY_INTERVAL_S) { reject("too soon after the last reply"); return true; }

    state->requester = (uint8_t)found;
    state->repeat = false;
    state->for_table = for_table;
    state->table_skip = table_skip;
    state->packet = packet;
    state->link = lxmf_endpoint::link_of(packet);
    state->id = id;
    state->signature = RNS::Bytes(message.signature, LxmfLite::SIGNATURE_LENGTH);
    state->signed_part = hashed + id;
    state->timestamp = message.timestamp;
    state->received_at = now;
    state->waiting = false;
    state->verify_ms = state->prove_ms = state->build_ms = 0;
    state->step = Step::Verify;
    return true;
}

// ─── The steps of answering, one to a pass ──────────────────────────────────

static void verify() {
    Requester& requester = state->requesters[state->requester];
    const double now = RNS::Utilities::OS::time();
    if (!requester.identity) {
        // Over a link: the key its other end has shown to be its own, if it
        // has. Else the one from the requester's announce.
        requester.identity = lxmf_endpoint::shown_on(state->link, requester.address);
        if (!requester.identity) { requester.identity = RNS::Identity::recall(requester.address); }
        if (!requester.identity) {
            // Its announce has not been heard. Ask for it and keep the
            // request a while; LXMF sends the request again meanwhile.
            if (!state->waiting) {
                state->waiting = true;
                state->wait_until = now + REQUESTER_WAIT_S;
                ask_for(requester);
            }
            else if (now > state->wait_until) {
                reject("the requester's announce did not come");
                done();
            }
            return;
        }
        requester.delivery = RNS::Destination(requester.identity, RNS::Type::Destination::OUT, RNS::Type::Destination::SINGLE, "lxmf", "delivery");
        if (requester.delivery.hash() != requester.address) {
            // Not the key of this address.
            requester.identity = {RNS::Type::NONE};
            requester.delivery = {RNS::Type::NONE};
            reject("the requester's key is not its address's");
            done();
            return;
        }
    }
    state->waiting = false;

    if (!requester.identity.validate(state->signature, state->signed_part)) {
        reject("its signature is not the requester's");
        done();
        return;
    }

    // It is the requester's, and newer than any before it.
    requester.answered = true;
    requester.newest_request = state->timestamp;
    if (floors) { floors->put(state->requester, requester.address, state->timestamp); }
    requester.answered_id = state->id;
    requester.repeat_proofs = 0;
    requester.answered_at = now;
    // It came over this interface, so the paths back through it count as
    // fresh; unless the last reply went unacknowledged (LxmfEndpoint.h,
    // "The way back"). One that came over a link says nothing of the paths:
    // its reply goes on the link.
    if (!state->link) { lxmf_endpoint::heard(requester.address, requester.way, state->packet.receiving_interface()); }
    state->step = Step::Prove;
}

static void prove() {
    // A request whose link has gone since it came has nobody to acknowledge
    // it to (Reticulum throws for a packet on a closed link). It is counted
    // as answered already, and its reply goes in a packet (build()).
    if (!state->link || state->link.status() == RNS::Type::Link::ACTIVE) { state->packet.prove(); }
    state->packet = {RNS::Type::NONE};
    if (state->repeat) { done(); return; }
    state->step = Step::Build;
}

// The way back to the requester of this reply, as the reply is written,
// and what became of the answers before it: first in the reply, ahead of
// what collect() sets (Metrics.h; TELEMETRY.md has what each means). On a
// link the reply takes no route: its side is where the link is, and there
// are no hops, next hop or age.
static void way_back(Metrics::Sample& sample, const Requester& requester, double reply_time) {
    namespace No = Metrics::No;
    RNS::Interface out = {RNS::Type::NONE};
    lxmf_endpoint::Route route;
    if (state->link) { out = state->link.attached_interface(); }
    else {
        route = lxmf_endpoint::route_now(requester.address);
        out = route.interface;
    }
    if (route.known) {
        sample.set(No::ReplyRouteHops, route.hops);
        sample.set(No::ReplyRouteNextHop, route.next_hop);
    }
    const uint8_t side = (out && state->side_of) ? state->side_of(out) : 0;
    if (side) { sample.set(No::ReplyRouteSide, side); }
    // The announce's time and the reply's are both the requester's clock.
    // The announce has whole seconds; one from much later than the reply
    // is not of this clock, and its age is left out.
    const double age = reply_time - (double)route.emitted;
    if (route.known && route.emitted != 0 && age > -60) {
        const double minutes = age > 0 ? age / 60 : 0;
        sample.set(No::ReplyRouteAgeMinutes, minutes < 65535 ? (int64_t)minutes : 65535);
    }
    sample.set(No::RepliesUnacknowledged, lxmf_endpoint::unacknowledged_answers());
    sample.set(No::RouteDoubts, lxmf_endpoint::route_doubts());
}

static void build() {
    Requester& requester = state->requesters[state->requester];
    const double now = RNS::Utilities::OS::time();
    // A request that came over a link is answered on it, once the link's
    // other end has shown that it is the requester; no route is needed.
    // Without that, or with the link gone, the reply goes as any other.
    if (state->link) {
        const lxmf_endpoint::Over over = lxmf_endpoint::answer_over(state->link, requester.address, state->received_at);
        if (over == lxmf_endpoint::Over::Wait) { return; }
        if (over == lxmf_endpoint::Over::Packet) { state->link = {RNS::Type::NONE}; }
    }
    // The last reply went unacknowledged and a newer route was asked for:
    // this one waits a few seconds for it.
    if (!state->link && lxmf_endpoint::awaiting_route(requester.address, requester.way)) { return; }
    // Never without a path: a packet with none goes out on every interface.
    if (!state->link && !RNS::Transport::has_path(requester.address)) {
        if (!state->waiting) {
            state->waiting = true;
            state->wait_until = now + REQUESTER_WAIT_S;
            ask_for(requester);
        }
        else if (now > state->wait_until) {
            reject("no path back to the requester");
            done();
        }
        return;
    }
    state->waiting = false;

    // The node has no clock: the time is the requester's, from its request,
    // and what has passed since.
    const double reply_time = state->timestamp + (now - state->received_at);
    // The last telemetry went unacknowledged: its settings are due again,
    // also when a table has gone since.
    const bool last_lost = requester.telemetry_lost || (requester.last_in_packet && lxmf_endpoint::unacknowledged(requester.way));
    uint8_t list[LxmfLite::PACKET_CONTENT_MAX - LxmfLite::ADDRESSING_LENGTH];
    size_t list_length = 0;
    if (state->for_table) {
        requester.telemetry_lost = last_lost;
        uint8_t table[RadioNeighbours::REPLY_MAX];
        const size_t table_length = state->neighbours->write(state->for_table, state->table_skip, table, neighbour_clock());
        list_length = LxmfLite::write_custom_message(list, sizeof(list), reply_time, RadioNeighbours::CUSTOM_TYPE,
                                                     RadioNeighbours::CUSTOM_TYPE_LENGTH, table, table_length);
    }
    else {
        Metrics::Sample sample;
        Metrics::Battery battery = { false, 0, false };
        way_back(sample, requester, reply_time);
        if (state->collect) { state->collect(sample, battery); }

        const uint32_t reply_seconds = reply_time >= 0 && reply_time < 4294967295.0 ? (uint32_t)reply_time : 0;
        // Which values go: those of every reply, and the groups due to this
        // requester, as many as fit (Metrics::Schedule).
        const Metrics::Groups groups = requester.schedule.plan(sample, last_lost);
        Metrics::Packed packed;
        uint8_t telemetry[LxmfLite::TELEMETRY_MAX];
        const size_t telemetry_length = Metrics::pack_telemetry(telemetry, sizeof(telemetry), reply_seconds, battery, sample, groups, &packed);
        if (telemetry_length > 0) { list_length = LxmfLite::write_telemetry_message(list, sizeof(list), reply_time, telemetry, telemetry_length); }
        state->reply_values = packed.values;
        state->reply_groups = packed.groups;
        state->reply_settings = Metrics::Schedule::digest(sample, Metrics::Group::Settings);
    }
    if (list_length == 0) {
        reject("the reply could not be written");
        done();
        return;
    }

    // Signed over the two addresses, the list, and the id they hash to.
    const RNS::Bytes own = lxmf_endpoint::address();
    RNS::Bytes hashed;
    hashed.append(requester.address);
    hashed.append(own);
    hashed.append(list, list_length);
    const RNS::Bytes signature = RNS::Transport::identity().sign(hashed + RNS::Identity::full_hash(hashed));

    state->reply.clear();
    state->reply.append(own);
    state->reply.append(signature);
    state->reply.append(list, list_length);
    state->step = Step::Send;
}

static void send() {
    Requester& requester = state->requesters[state->requester];
    const uint64_t began = RNS::Utilities::OS::ltime();
    const bool on_link = (bool)state->link;
    if (on_link) {
        if (!lxmf_endpoint::send_on(state->link, requester.address, state->reply)) {
            reject("the reply could not be sent on the link");
            done();
            return;
        }
    }
    else {
        // With a receipt: the requester's LXMF acknowledges the packet, and a
        // reply left unacknowledged is how the node learns that its route to
        // the requester may no longer work. The reply is not sent again.
        RNS::Packet reply(requester.delivery, state->reply, RNS::Type::Packet::DATA, RNS::Type::Packet::CONTEXT_NONE,
                          RNS::Type::Transport::BROADCAST, RNS::Type::Packet::HEADER_1, {RNS::Bytes::NONE}, true);
        reply.send();
        if (!reply.sent()) {
            reject("the reply could not be sent");
            done();
            return;
        }
        lxmf_endpoint::sent(requester.address, requester.way, reply);
    }
    const uint32_t send_ms = (uint32_t)(RNS::Utilities::OS::ltime() - began);
    state->replies++;
    std::string what;
    if (state->for_table) {
        // Whether this one is acknowledged says nothing of the last telemetry.
        requester.last_in_packet = false;
        const bool relayed = state->for_table == RadioNeighbours::RELAYED_REQUEST;
        what = std::string(relayed ? "nodes heard through relays (" : "nodes heard directly (")
             + std::to_string(relayed ? state->neighbours->relayed().count() : state->neighbours->direct().count())
             + " in the table, from " + std::to_string(state->table_skip) + ")";
    }
    else {
        requester.schedule.sent(state->reply_groups, state->reply_settings);
        requester.last_in_packet = !on_link;
        requester.telemetry_lost = false;
        // The groups it carried besides those of every reply: s the settings,
        // r and n the two groups of counters.
        std::string carried;
        if (state->reply_groups & (1u << Metrics::Group::Settings)) { carried += 's'; }
        if (state->reply_groups & (1u << Metrics::Group::Radio))    { carried += 'r'; }
        if (state->reply_groups & (1u << Metrics::Group::Network))  { carried += 'n'; }
        what = std::to_string(state->reply_values) + " values (" + (carried.empty() ? std::string("-") : carried) + ")";
    }
    // The times are what a board's signatures and key agreement cost it,
    // each in a pass of the loop of its own.
    RNS::notice("[Telemetry] Reply to " + requester.address.toHex().substr(0, 8) + (on_link ? " on its link: " : ": ") + what + ", "
                + std::to_string(state->reply.size()) + " bytes, "
                + std::to_string((int)((RNS::Utilities::OS::time() - state->received_at) * 1000)) + " ms after the request (check "
                + std::to_string(state->verify_ms) + ", proof " + std::to_string(state->prove_ms) + ", sign "
                + std::to_string(state->build_ms) + ", send " + std::to_string(send_ms) + " ms)");
    done();
}

// ─── Public API ─────────────────────────────────────────────────────────────

// Starts answering telemetry requests at the node's LXMF address, which it
// sets up if nothing else has. Call once Reticulum has started. False when
// there is no identity yet or no requester is listed: with nobody to answer,
// telemetry needs no address and announces nothing.
inline bool begin(const Settings& settings, Collect collect) {
    if (started()) { return true; }
    if (!RNS::Transport::identity()) { return false; }

    static const uint8_t UNSET[LxmfLite::HASH_LENGTH] = { 0 };
    uint8_t listed = 0;
    for (uint8_t i = 0; i < settings.requester_count && i < REQUESTERS; i++) {
        if (memcmp(settings.requesters[i], UNSET, LxmfLite::HASH_LENGTH) != 0) { listed++; }
    }
    if (listed == 0) {
        RNS::notice("[Telemetry] On, but no requester is listed: not started");
        return false;
    }

    if (!lxmf_endpoint::begin(settings.name, settings.announce_interval_s)) { return false; }
    state = new State();
    for (uint8_t i = 0; i < settings.requester_count && i < REQUESTERS; i++) {
        if (memcmp(settings.requesters[i], UNSET, LxmfLite::HASH_LENGTH) == 0) { continue; }
        Requester& requester = state->requesters[state->requester_count++];
        requester.address = RNS::Bytes(settings.requesters[i], LxmfLite::HASH_LENGTH);
        double kept = 0;
        if (floors && floors->get(requester.address, kept)) {
            requester.newest_request = kept;
            requester.floor_known = true;
        }
        // On a node with a backbone: the requesters' announces come in over
        // it, and carry their keys and the paths back.
        lxmf_endpoint::mention(requester.address);
    }
    state->collect = collect;
    state->side_of = settings.side_of;
    if (!lxmf_endpoint::add_handler(on_message)) {
        delete state;
        state = nullptr;
        return false;
    }
    if (settings.neighbours) {
        state->neighbours = new RadioNeighbours::Tables(neighbour_clock());
        RNS::Transport::set_radio_announce_callback(on_radio_announce);
        RNS::notice("[Telemetry] Keeping tables of the nodes heard over LoRa and Bluetooth");
    }

    RNS::notice("[Telemetry] Answering telemetry requests at " + lxmf_endpoint::address().toHex() + " from "
                + std::to_string(state->requester_count) + " listed requester(s)");
    return true;
}

// Call from the main loop. Looks after the node's LXMF address (its links,
// the firewall mentions, an announce that is due) and does one step of the
// request in hand; in a pass that announced, nothing more.
inline void loop() {
    if (!started()) { return; }
    // The address's upkeep on every pass, not only between requests: a
    // request in hand can wait twenty seconds for a key or for a path, and
    // whoever knows a requester's address can send one that does. The links
    // are closed on time, and the announce goes out, all the same.
    if (lxmf_endpoint::loop()) { return; }

    if (state->step != Step::Idle) {
        const uint64_t began = RNS::Utilities::OS::ltime();
        uint32_t* took = nullptr;
        try {
            switch (state->step) {
                case Step::Verify: took = &state->verify_ms; verify(); break;
                case Step::Prove:  took = &state->prove_ms;  prove();  break;
                case Step::Build:  took = &state->build_ms;  build();  break;
                case Step::Send:   send();   break;
                default: break;
            }
        }
        catch (std::exception& e) {
            RNS::error(std::string("[Telemetry] Request dropped: ") + e.what());
            done();
        }
        if (took) { *took += (uint32_t)(RNS::Utilities::OS::ltime() - began); }
    }
}

} // namespace telemetry

#endif // TELEMETRY_RESPONDER_H
