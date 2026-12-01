// ─────────────────────────────────────────────────────────────────────────────
//  TelemetryResponder.h — answers telemetry requests sent to the node by LXMF
//
//  The node has an LXMF address (an lxmf.delivery destination on its own
//  identity). A requester the operator has listed sends it an LXMF message
//  holding Sideband's telemetry request command, in one packet; the node
//  acknowledges the packet and sends back one LXMF message holding its
//  telemetry (TELEMETRY.md; the formats are in RETICULUM_BEHAVIOUR.md §9).
//
//  Nobody else gets an answer, and the node sends nothing it was not asked
//  for except the announce of its address. What a request costs the node is
//  spread over passes of the main loop, one signature or key agreement to a
//  pass, and one request is in hand at a time.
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
#include "Metrics.h"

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
// The addresses the firewall is to let through are mentioned this often
// (Transport::firewall_mention).
static const double   MENTION_INTERVAL_S    = 30;
// The first announce waits for the radio and the backbone to come up.
static const double   FIRST_ANNOUNCE_S      = 30;
static const uint32_t DEFAULT_ANNOUNCE_INTERVAL_S = 2UL * 60UL * 60UL;

struct Settings {
    const char* name;                    // the address's display name, in its announce
    uint32_t    announce_interval_s;     // 0: DEFAULT_ANNOUNCE_INTERVAL_S
    uint8_t     requester_count;
    uint8_t     requesters[REQUESTERS][LxmfLite::HASH_LENGTH];
};

// Fills in what the node measures. Called once for each reply.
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
};

enum class Step : uint8_t {
    Idle,
    Verify,     // check the request's signature (waits for the requester's key)
    Prove,      // acknowledge the request's packet
    Build,      // gather the values, write the reply, sign it (waits for a path)
    Send,       // encrypt the reply and send it
};

struct State {
    RNS::Destination destination = {RNS::Type::NONE};
    RNS::Bytes       announce_data;
    uint32_t         announce_interval_s = DEFAULT_ANNOUNCE_INTERVAL_S;
    double           next_announce = 0;
    double           next_mention = 0;
    Collect          collect = nullptr;
    Requester        requesters[REQUESTERS];
    uint8_t          requester_count = 0;
    uint32_t         replies = 0;
    uint32_t         rejected = 0;

    // The request in hand.
    Step             step = Step::Idle;
    uint8_t          requester = 0;
    bool             repeat = false;         // a copy of the request just answered: acknowledge only
    RNS::Packet      packet = {RNS::Type::NONE};
    RNS::Bytes       id;
    RNS::Bytes       signature;
    RNS::Bytes       signed_part;
    double           timestamp = 0;          // the requester's clock, in the request
    double           received_at = 0;
    double           wait_until = 0;
    bool             waiting = false;
    RNS::Bytes       reply;                  // sender, signature, list
    uint16_t         reply_values = 0;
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
inline uint32_t rejected() { return started() ? state->rejected : 0; }
// The node's LXMF address; empty until begin().
inline RNS::Bytes address() { return started() ? state->destination.hash() : RNS::Bytes(); }

static void done() {
    state->step = Step::Idle;
    state->repeat = false;
    state->waiting = false;
    state->packet = {RNS::Type::NONE};
    state->id.clear();
    state->signature.clear();
    state->signed_part.clear();
    state->reply.clear();
}

// Every message that gets no reply is counted; one in sixteen is logged.
static void reject(const char* why) {
    if (state->rejected++ % 16 == 0) {
        RNS::notice(std::string("[Telemetry] Not answered: ") + why + " (" + std::to_string(state->rejected) + " messages not answered so far)");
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

// ─── A message arrives ──────────────────────────────────────────────────────
// Called by Transport with the packet's content, decrypted. Only cheap
// checks here; the signature waits for the next pass of loop().
static void on_packet(const RNS::Bytes& content, const RNS::Packet& packet) {
    if (!started()) { return; }
    if (state->step != Step::Idle) { reject("busy with another request"); return; }

    LxmfLite::Message message;
    if (!LxmfLite::read_message(content.data(), content.size(), message)) { reject("not an LXMF message"); return; }

    int8_t found = -1;
    for (uint8_t i = 0; i < state->requester_count; i++) {
        if (memcmp(state->requesters[i].address.data(), message.source, LxmfLite::HASH_LENGTH) == 0) { found = (int8_t)i; }
    }
    if (found < 0) { reject("not from a listed requester"); return; }
    Requester& requester = state->requesters[found];

    if (!LxmfLite::has_telemetry_request(message.fields, message.fields_length)) { reject("no telemetry request in it"); return; }

    // The message's id: the hash of the two addresses and the list.
    RNS::Bytes hashed;
    hashed.append(state->destination.hash());
    hashed.append(message.source, LxmfLite::HASH_LENGTH);
    hashed.append(message.list_head, message.list_head_length);
    hashed.append(message.elements, message.elements_length);
    const RNS::Bytes id = RNS::Identity::full_hash(hashed);

    const double now = RNS::Utilities::OS::time();
    if (requester.answered && id == requester.answered_id) {
        // LXMF sent it again: its acknowledgement was lost, or is on its way.
        if (requester.repeat_proofs >= REPEAT_PROOFS) { reject("a request already answered, sent again too often"); return; }
        requester.repeat_proofs++;
        state->repeat = true;
        state->packet = packet;
        state->step = Step::Prove;
        return;
    }
    if ((requester.answered || requester.floor_known) && message.timestamp <= requester.newest_request) { reject("older than the last request answered"); return; }
    if (requester.answered && now - requester.answered_at < REPLY_INTERVAL_S) { reject("too soon after the last reply"); return; }

    state->requester = (uint8_t)found;
    state->repeat = false;
    state->packet = packet;
    state->id = id;
    state->signature = RNS::Bytes(message.signature, LxmfLite::SIGNATURE_LENGTH);
    state->signed_part = hashed + id;
    state->timestamp = message.timestamp;
    state->received_at = now;
    state->waiting = false;
    state->verify_ms = state->prove_ms = state->build_ms = 0;
    state->step = Step::Verify;
}

// ─── The steps of answering, one to a pass ──────────────────────────────────

static void verify() {
    Requester& requester = state->requesters[state->requester];
    const double now = RNS::Utilities::OS::time();
    if (!requester.identity) {
        requester.identity = RNS::Identity::recall(requester.address);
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
    // It came over this interface: the path back through it works.
    RNS::Transport::heard_from(requester.address, state->packet.receiving_interface());
    state->step = Step::Prove;
}

static void prove() {
    state->packet.prove();
    state->packet = {RNS::Type::NONE};
    if (state->repeat) { done(); return; }
    state->step = Step::Build;
}

static void build() {
    Requester& requester = state->requesters[state->requester];
    const double now = RNS::Utilities::OS::time();
    // Never without a path: a packet with none goes out on every interface.
    if (!RNS::Transport::has_path(requester.address)) {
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

    Metrics::Sample sample;
    Metrics::Battery battery = { false, 0, false };
    if (state->collect) { state->collect(sample, battery); }

    // The node has no clock: the time is the requester's, from its request,
    // and what has passed since.
    const double reply_time = state->timestamp + (now - state->received_at);
    const uint32_t reply_seconds = reply_time >= 0 && reply_time < 4294967295.0 ? (uint32_t)reply_time : 0;
    uint8_t telemetry[LxmfLite::TELEMETRY_MAX];
    const size_t telemetry_length = Metrics::pack_telemetry(telemetry, sizeof(telemetry), reply_seconds, battery, sample);
    uint8_t list[LxmfLite::PACKET_CONTENT_MAX - LxmfLite::ADDRESSING_LENGTH];
    const size_t list_length = LxmfLite::write_telemetry_message(list, sizeof(list), reply_time, telemetry, telemetry_length);
    if (telemetry_length == 0 || list_length == 0) {
        reject("the reply could not be written");
        done();
        return;
    }

    // Signed over the two addresses, the list, and the id they hash to.
    const RNS::Bytes& own = state->destination.hash();
    RNS::Bytes hashed;
    hashed.append(requester.address);
    hashed.append(own);
    hashed.append(list, list_length);
    const RNS::Bytes signature = RNS::Transport::identity().sign(hashed + RNS::Identity::full_hash(hashed));

    state->reply.clear();
    state->reply.append(own);
    state->reply.append(signature);
    state->reply.append(list, list_length);
    state->reply_values = sample.count();
    state->step = Step::Send;
}

static void send() {
    Requester& requester = state->requesters[state->requester];
    // No receipt: whether the reply arrived is the requester's to notice.
    RNS::Packet reply(requester.delivery, state->reply, RNS::Type::Packet::DATA, RNS::Type::Packet::CONTEXT_NONE,
                      RNS::Type::Transport::BROADCAST, RNS::Type::Packet::HEADER_1, {RNS::Bytes::NONE}, false);
    const uint64_t began = RNS::Utilities::OS::ltime();
    reply.send();
    const uint32_t send_ms = (uint32_t)(RNS::Utilities::OS::ltime() - began);
    if (!reply.sent()) {
        reject("the reply could not be sent");
        done();
        return;
    }
    state->replies++;
    // The times are what a board's signatures and key agreement cost it,
    // each in a pass of the loop of its own.
    RNS::notice("[Telemetry] Reply to " + requester.address.toHex().substr(0, 8) + ": " + std::to_string(state->reply_values) + " values, "
                + std::to_string(state->reply.size()) + " bytes, "
                + std::to_string((int)((RNS::Utilities::OS::time() - state->received_at) * 1000)) + " ms after the request (check "
                + std::to_string(state->verify_ms) + ", proof " + std::to_string(state->prove_ms) + ", sign "
                + std::to_string(state->build_ms) + ", send " + std::to_string(send_ms) + " ms)");
    done();
}

// ─── Public API ─────────────────────────────────────────────────────────────

// Sets up the node's LXMF address. Call once Reticulum has started. False
// when there is no identity yet or no requester is listed: with nobody to
// answer, the node has no address and announces nothing.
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
    }

    state->destination = RNS::Destination(RNS::Transport::identity(), RNS::Type::Destination::IN, RNS::Type::Destination::SINGLE, "lxmf", "delivery");
    state->destination.accepts_links(false);
    state->destination.set_packet_callback(on_packet);

    const char* name = settings.name ? settings.name : "";
    uint8_t announce_data[80];
    size_t name_length = strlen(name);
    if (name_length > 64) { name_length = 64; }
    const size_t announce_length = LxmfLite::write_announce_data(announce_data, sizeof(announce_data), name, name_length);
    state->announce_data = RNS::Bytes(announce_data, announce_length);
    state->destination.set_default_app_data(state->announce_data);

    state->collect = collect;
    state->announce_interval_s = settings.announce_interval_s ? settings.announce_interval_s : DEFAULT_ANNOUNCE_INTERVAL_S;
    const double now = RNS::Utilities::OS::time();
    state->next_announce = now + FIRST_ANNOUNCE_S;
    state->next_mention = now;

    RNS::notice("[Telemetry] Answering telemetry requests at " + state->destination.hash().toHex() + " from "
                + std::to_string(state->requester_count) + " listed requester(s)");
    return true;
}

// Call from the main loop. Does one small thing: a step of the request in
// hand, or an announce that is due, or the firewall mentions.
inline void loop() {
    if (!started()) { return; }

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
        return;
    }

    const double now = RNS::Utilities::OS::time();
    if (now >= state->next_mention) {
        state->next_mention = now + MENTION_INTERVAL_S;
        // On a node with a backbone: requests for this address come in, and
        // so do the requesters' announces, which carry their keys and paths.
        RNS::Transport::firewall_mention(state->destination.hash());
        for (uint8_t i = 0; i < state->requester_count; i++) {
            RNS::Transport::firewall_mention(state->requesters[i].address);
        }
    }
    if (now >= state->next_announce) {
        state->next_announce = now + state->announce_interval_s;
        RNS::verbose("[Telemetry] Announcing " + state->destination.hash().toHex().substr(0, 8));
        state->destination.announce(state->announce_data);
    }
}

} // namespace telemetry

#endif // TELEMETRY_RESPONDER_H
