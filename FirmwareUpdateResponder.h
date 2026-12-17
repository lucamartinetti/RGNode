// ─────────────────────────────────────────────────────────────────────────────
//  FirmwareUpdateResponder.h — takes firmware updates sent to the node by LXMF
//
//  An updater the operator has listed sends the node's LXMF address
//  (LxmfEndpoint.h) one-packet messages that carry a firmware update: the
//  signed manifest, the payload in pieces, and commands (FIRMWARE_UPDATE.md;
//  the formats are FwBundle.h's). This file establishes that a message is the
//  updater's, hands it to the receiver (FwReceiver.h), and sends back the
//  node's status when one is due. The same updater's messages about the
//  node's settings, and its command to restart, go to NodeSettings.h.
//
//  Nobody else gets an answer, and the node sends nothing for an update that
//  it was not asked for. A message waits in a short queue for its signature
//  check; what a message costs is spread over passes of the main loop, one
//  signature or key agreement to a pass.
//
//  This file knows Reticulum but not Arduino: the board's side is a
//  FwUpdate::Platform the firmware gives it, and tests/host_node runs it on a
//  host against Python LXMF.
// ─────────────────────────────────────────────────────────────────────────────
#ifndef FIRMWARE_UPDATE_RESPONDER_H
#define FIRMWARE_UPDATE_RESPONDER_H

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
#include "FwBundle.h"
#include "FwReceiver.h"
#include "NodeSettings.h"

namespace fw_update {

// ─── Limits ─────────────────────────────────────────────────────────────────
static const uint8_t UPDATERS = 2;     // addresses that may send an update
// Messages waiting for their signature check. Half a block's pieces: over a
// backbone they come faster than they are checked, and what does not fit is
// simply asked for again.
static const uint8_t QUEUE    = 8;
// Answers to one updater: a few at once, then two a second. A recorded
// message sent again and again gets no more than that; an updater asks for
// one status a block.
static const double  REPLY_BURST        = 8;
static const double  REPLIES_PER_SECOND = 2;

struct Settings {
    const char* name;                    // the address's display name, if this sets the address up
    uint32_t    announce_interval_s;     // 0: the endpoint's default
    uint8_t     updater_count;
    uint8_t     updaters[UPDATERS][LxmfLite::HASH_LENGTH];
    uint8_t     keys[FwUpdate::RELEASE_KEYS][FwBundle::PUBLIC_KEY_LENGTH];
};

struct Updater {
    lxmf_endpoint::Peer peer;
    double replies_left = REPLY_BURST;   // answers it may have now
    double replies_counted_at = 0;
};

struct Waiting {
    RNS::Bytes  content;                 // the packet's content: an LXMF message
    RNS::Packet packet = {RNS::Type::NONE};
    RNS::Link   link = {RNS::Type::NONE};    // the link it came over; none: in a packet of its own
    uint8_t     updater = 0;
    double      received_at = 0;
};

enum class Step : uint8_t {
    Idle,
    Verify,     // check the message's signature (waits for the updater's key), then act on it
    Prove,      // acknowledge the packet of an offer or a command
    Reply,      // write the status and sign it (waits for a path)
    Send,       // encrypt it and send it
};

struct State {
    FwUpdate::Receiver receiver;
    NodeSettings::Manager* settings = nullptr;   // none: the node answers no message about settings
    NodeSettings::Store*   settings_store = nullptr;
    Updater  updaters[UPDATERS];
    uint8_t  updater_count = 0;
    Waiting  queue[QUEUE];
    uint8_t  queue_head = 0;
    uint8_t  queue_count = 0;

    // The message in hand.
    Step     step = Step::Idle;
    Waiting  current;
    bool     waiting = false;
    double   wait_until = 0;
    bool     prove = false;
    bool     reply_status = false;
    bool     reply_info = false;
    bool     reply_settings = false;
    uint8_t  settings_values[FwBundle::CUSTOM_DATA_MAX - 1];   // the values asked for
    size_t   settings_length = 0;
    double   timestamp = 0;              // the updater's clock, in the message
    RNS::Bytes reply;

    uint32_t taken = 0;                  // messages acted on
    uint32_t dropped = 0;                // messages of an updater's that were not
    uint32_t replies = 0;
    uint32_t held_back = 0;              // answers not sent: too many too fast
};

static State* state = nullptr;

inline bool     started()      { return state != nullptr; }
inline uint32_t taken()        { return started() ? state->taken : 0; }
inline uint32_t dropped()      { return started() ? state->dropped : 0; }
// For telemetry: the node's update state, the sequence number it runs, how
// much of an update is stored (ten-thousandths) and how often it went back.
inline uint8_t  update_state() { return started() ? (uint8_t)state->receiver.state() : 0; }
inline uint32_t sequence()     { return started() ? state->receiver.sequence() : 0; }
inline uint16_t stored_share() { return started() ? state->receiver.stored_share() : 0; }
inline uint16_t fallbacks()    { return started() ? state->receiver.fallbacks() : 0; }
// While an update is being received: its blocks, those stored, and the
// pieces stored of the block whose pieces are coming in.
inline bool     receiving()     { return started() && state->receiver.state() == FwBundle::State::Receiving; }
inline uint16_t blocks()        { return started() ? state->receiver.blocks() : 0; }
inline uint16_t blocks_stored() { return started() ? state->receiver.blocks_stored() : 0; }
inline uint8_t  pieces_stored() { return started() ? state->receiver.pieces_stored() : 0; }

static uint32_t uptime_s() { return (uint32_t)(RNS::Utilities::OS::ltime() / 1000); }

static void done() {
    state->step = Step::Idle;
    state->waiting = false;
    state->prove = false;
    state->reply_status = false;
    state->reply_info = false;
    state->reply_settings = false;
    state->settings_length = 0;
    state->current = Waiting();
    state->reply.clear();
}

// Every message of an updater's that is not acted on is counted; one in
// sixteen is logged.
static void drop(const char* why) {
    if (state->dropped++ % 16 == 0) {
        RNS::notice(std::string("[Update] Not taken: ") + why + " (" + std::to_string(state->dropped) + " messages not taken so far)");
    }
}

// Whether a message's signature can be checked now: its updater's key is
// kept, was shown on the link the message came over, or came in an announce.
static bool can_be_checked(uint8_t updater, const RNS::Link& link) {
    const lxmf_endpoint::Peer& peer = state->updaters[updater].peer;
    return lxmf_endpoint::key_at_hand(peer.identity, peer.address, link);
}

// The place in the queue of the first message that waits there and can (or,
// with `can` false, cannot) be checked now; -1: there is none.
static int8_t first_waiting(bool can) {
    for (uint8_t i = 0; i < state->queue_count; i++) {
        const Waiting& slot = state->queue[(state->queue_head + i) % QUEUE];
        if (can_be_checked(slot.updater, slot.link) == can) { return (int8_t)i; }
    }
    return -1;
}

// Takes the message at place `at` out of the queue; those behind it move up.
static void take_out(uint8_t at) {
    for (uint8_t i = at; i + 1 < state->queue_count; i++) {
        state->queue[(state->queue_head + i) % QUEUE] = state->queue[(state->queue_head + i + 1) % QUEUE];
    }
    state->queue_count--;
    state->queue[(state->queue_head + state->queue_count) % QUEUE] = Waiting();
}

// ─── A message arrives ──────────────────────────────────────────────────────
// Called by LxmfEndpoint. An update message from a listed updater is this
// file's to deal with; anything else is not. Only cheap checks here: a data
// piece the node has no use for goes no further, everything else waits in
// the queue for its signature check.
static bool on_message(const LxmfLite::Message& message, const RNS::Bytes& content, const RNS::Packet& packet) {
    if (!started()) { return false; }
    int8_t found = -1;
    for (uint8_t i = 0; i < state->updater_count; i++) {
        if (memcmp(state->updaters[i].peer.address.data(), message.source, LxmfLite::HASH_LENGTH) == 0) { found = (int8_t)i; }
    }
    if (found < 0) { return false; }
    const uint8_t* data = nullptr;
    size_t length = 0;
    if (!FwBundle::read_custom(message.fields, message.fields_length, data, length)) { return false; }

    if (FwBundle::kind_of(data, length) == FwBundle::DATA) {
        FwBundle::Data piece;
        if (!FwBundle::read_data(data, length, piece)) { drop("a data piece that is not well formed"); return true; }
        // Held already, or of a block stored, or of another update: not
        // worth a signature check, unless it asks for a status.
        if (!piece.report && !state->receiver.wants(piece)) { return true; }
    }
    if (state->queue_count >= QUEUE) {
        // Full. A message that can be checked takes the place of the first
        // that cannot: a message under an updater's address takes no key to
        // write, and eight of them would else keep the updater's own out.
        const int8_t gives_way = can_be_checked((uint8_t)found, lxmf_endpoint::link_of(packet)) ? first_waiting(false) : -1;
        drop(gives_way >= 0 ? "gave way to a message that can be checked" : "the queue is full");
        if (gives_way < 0) { return true; }
        take_out((uint8_t)gives_way);
    }
    Waiting& slot = state->queue[(state->queue_head + state->queue_count) % QUEUE];
    slot.content = content;
    slot.packet = packet;
    slot.link = lxmf_endpoint::link_of(packet);
    slot.updater = (uint8_t)found;
    slot.received_at = RNS::Utilities::OS::time();
    state->queue_count++;
    return true;
}

// ─── Settings and a restart ─────────────────────────────────────────────────
// A message about the node's settings, or the command to restart, from an
// updater whose signature was checked. Returns whether a status is to be
// sent in answer; a request is answered with the values.
static bool on_settings(const FwBundle::SettingsCommand& command) {
    NodeSettings::Manager& settings = *state->settings;
    if (command.kind == FwBundle::SETTINGS_REQUEST) {
        settings.forget_reason();
        state->settings_length = NodeSettings::read_values(*state->settings_store, command.bytes, command.length,
                                                           state->settings_values, sizeof(state->settings_values));
        state->reply_settings = true;
        return false;
    }
    // The rest are commands: each counts with the node's ticket only.
    settings.forget_reason();
    if (!state->receiver.take_command_ticket(command.ticket)) { return true; }
    // An old ticket's refusal is over with a command that was taken; what
    // the receiver says of an update stays.
    if (state->receiver.reason() == FwBundle::Reason::OldTicket) { state->receiver.note(FwBundle::Reason::None); }
    switch (command.kind) {
        case FwBundle::SETTINGS_SET:
            // Not with an image on trial or about to be: the restart would
            // be that trial's end.
            if (!state->receiver.at_rest()) { settings.refuse(FwBundle::Reason::Busy); }
            else { settings.set(command.bytes, command.length, command.trial_minutes); }
            break;
        case FwBundle::SETTINGS_CONFIRM: settings.confirm(command.change_id); break;
        case FwBundle::SETTINGS_CANCEL:  settings.cancel(command.change_id); break;
        case FwBundle::REBOOT:
            if (!state->receiver.at_rest()) { settings.refuse(FwBundle::Reason::Busy); }
            else { settings.reboot(); }
            break;
        default: break;
    }
    return true;
}

// ─── The steps, one to a pass ───────────────────────────────────────────────

static void verify() {
    Updater& updater = state->updaters[state->current.updater];
    const double now = RNS::Utilities::OS::time();

    const lxmf_endpoint::Known known = lxmf_endpoint::know(updater.peer, state->current.link);
    if (known == lxmf_endpoint::Known::Wrong) { drop("the updater's key is not its address's"); done(); return; }
    if (known == lxmf_endpoint::Known::NotYet) {
        // Its announce has not been heard; it was asked for. The message is
        // kept a while, unless one behind it can be checked now: the key of
        // this one may never come.
        if (first_waiting(true) >= 0) {
            drop("gave way to a message that can be checked");
            done();
            return;
        }
        if (!state->waiting) {
            state->waiting = true;
            state->wait_until = now + lxmf_endpoint::PEER_WAIT_S;
        }
        else if (now > state->wait_until) {
            drop("the updater's announce did not come");
            done();
        }
        return;
    }
    state->waiting = false;

    LxmfLite::Message message;
    const uint8_t* data = nullptr;
    size_t length = 0;
    if (!LxmfLite::read_message(state->current.content.data(), state->current.content.size(), message) ||
        !FwBundle::read_custom(message.fields, message.fields_length, data, length)) {
        drop("not an update message");
        done();
        return;
    }
    RNS::Bytes signed_bytes, id;
    lxmf_endpoint::signed_part(message, signed_bytes, id);
    if (!updater.peer.identity.validate(RNS::Bytes(message.signature, LxmfLite::SIGNATURE_LENGTH), signed_bytes)) {
        drop("its signature is not the updater's");
        done();
        return;
    }
    // It is the updater's. It came over this interface, so the paths back
    // through it count as fresh; unless the last answer went unacknowledged
    // (LxmfEndpoint.h, "The way back"). One that came over a link says
    // nothing of the paths: its answer goes on the link.
    if (!state->current.link) {
        lxmf_endpoint::heard(updater.peer.address, updater.peer.way, state->current.packet.receiving_interface());
    }
    state->timestamp = message.timestamp;
    state->taken++;

    bool answer = false;
    const uint8_t kind = FwBundle::kind_of(data, length);
    // With a change of settings on trial, or a restart ahead, the node takes
    // no update and starts none: the status says it is busy.
    const bool settings_busy = state->settings != nullptr && state->settings->busy();
    if (state->settings != nullptr && FwBundle::is_settings(data[0])) {
        FwBundle::SettingsCommand command;
        if (!FwBundle::read_settings_command(data, length, command)) { drop("not a settings command"); done(); return; }
        answer = on_settings(command);
        state->prove = true;
    }
    else if (kind == FwBundle::OFFER) {
        FwBundle::Offer offer;
        if (!FwBundle::read_offer(data, length, offer)) { drop("an offer that is not well formed"); done(); return; }
        if (settings_busy) { state->settings->refuse(FwBundle::Reason::Busy); answer = true; }
        else { answer = state->receiver.on_offer(offer); }
        state->prove = true;
    }
    else if (kind == FwBundle::DATA) {
        FwBundle::Data piece;
        if (!FwBundle::read_data(data, length, piece)) { drop("a data piece that is not well formed"); done(); return; }
        if (settings_busy) { state->settings->refuse(FwBundle::Reason::Busy); answer = piece.report; }
        else { answer = state->receiver.on_data(piece); }
    }
    else {
        FwBundle::Command command;
        if (!FwBundle::read_command(data, length, command)) { drop("not a command"); done(); return; }
        if (state->settings != nullptr) { state->settings->forget_reason(); }
        if (settings_busy && command.kind == FwBundle::ACTIVATE) { state->settings->refuse(FwBundle::Reason::Busy); answer = true; }
        else { answer = state->receiver.on_command(command); }
        state->prove = true;
        if (command.kind == FwBundle::INFO_REQUEST) { state->reply_info = true; }
    }
    state->reply_status = answer;

    // Which commands count is the tickets' business (FwReceiver.h); the
    // message's time plays no part. What answers cost is held down here.
    if (state->reply_status || state->reply_info || state->reply_settings) {
        const double now = RNS::Utilities::OS::time();
        updater.replies_left += (now - updater.replies_counted_at) * REPLIES_PER_SECOND;
        if (updater.replies_left > REPLY_BURST) { updater.replies_left = REPLY_BURST; }
        updater.replies_counted_at = now;
        if (updater.replies_left < 1) {
            state->reply_status = false;
            state->reply_info = false;
            state->reply_settings = false;
            state->held_back++;
        } else {
            updater.replies_left -= 1;
        }
    }
    const bool reply_due = state->reply_status || state->reply_info || state->reply_settings;
    state->step = state->prove ? Step::Prove : reply_due ? Step::Reply : Step::Idle;
    if (state->step == Step::Idle) { done(); }
}

static void prove() {
    // A message whose link has gone since it came has nobody to acknowledge
    // it to (Reticulum throws for a packet on a closed link). It was acted
    // on already, and its answer goes in a packet (reply()).
    if (!state->current.link || state->current.link.status() == RNS::Type::Link::ACTIVE) { state->current.packet.prove(); }
    if (state->reply_status || state->reply_info || state->reply_settings) { state->step = Step::Reply; }
    else { done(); }
}

static void reply() {
    Updater& updater = state->updaters[state->current.updater];
    const double now = RNS::Utilities::OS::time();
    // A message that came over a link is answered on it, once the link's
    // other end has shown that it is the updater; no route is needed.
    // Without that, or with the link gone, the answer goes as any other.
    if (state->current.link) {
        const lxmf_endpoint::Over over = lxmf_endpoint::answer_over(state->current.link, updater.peer.address, state->current.received_at);
        if (over == lxmf_endpoint::Over::Wait) { return; }
        if (over == lxmf_endpoint::Over::Packet) { state->current.link = {RNS::Type::NONE}; }
    }
    const bool on_link = (bool)state->current.link;
    // The last answer went unacknowledged and a newer route was asked for:
    // this one waits a few seconds for it.
    if (!on_link && lxmf_endpoint::awaiting_route(updater.peer.address, updater.peer.way)) { return; }
    // Never without a path: a packet with none goes out on every interface.
    if (!on_link && !RNS::Transport::has_path(updater.peer.address)) {
        if (!state->waiting) {
            state->waiting = true;
            state->wait_until = now + lxmf_endpoint::PEER_WAIT_S;
            lxmf_endpoint::ask_for(updater.peer);
        }
        else if (now > state->wait_until) {
            drop("no path back to the updater");
            done();
        }
        return;
    }
    state->waiting = false;

    uint8_t data[FwBundle::CUSTOM_DATA_MAX];
    size_t length;
    if (state->reply_settings) {
        length = FwBundle::write_settings(data, sizeof(data), state->settings_values, state->settings_length);
    } else if (state->reply_info) {
        FwBundle::Info info;
        state->receiver.info(info);
        length = FwBundle::write_info(info, data);
    } else {
        FwBundle::Status status;
        state->receiver.status(status);
        if (state->settings != nullptr) { state->settings->overlay(status); }
        FwBundle::write_status(status, data);
        length = FwBundle::STATUS_LENGTH;
    }
    // The node has no clock: the time is the updater's, from its message,
    // and what has passed since.
    const double reply_time = state->timestamp + (now - state->current.received_at);
    uint8_t list[LxmfLite::PACKET_CONTENT_MAX - LxmfLite::ADDRESSING_LENGTH];
    const size_t list_length = FwBundle::write_message(list, sizeof(list), reply_time, data, length);
    if (list_length == 0) { drop("the answer could not be written"); done(); return; }
    state->reply = lxmf_endpoint::sign_for(updater.peer, list, list_length);
    state->step = Step::Send;
}

static void send() {
    Updater& updater = state->updaters[state->current.updater];
    const bool went = state->current.link ? lxmf_endpoint::send_on(state->current.link, updater.peer.address, state->reply)
                                          : lxmf_endpoint::send_to(updater.peer, state->reply);
    if (went) { state->replies++; }
    else { drop("the answer could not be sent"); }
    done();
}

// ─── Public API ─────────────────────────────────────────────────────────────

// Starts taking firmware updates at the node's LXMF address, which it sets
// up if nothing else has. Call once Reticulum has started. False when there
// is no identity yet, or when no updater or no release key is listed: with
// nobody to take an update from, nothing is started. On a node whose image
// is on trial it starts whatever is listed, because the trial has to end.
// Given the node's settings (NodeSettings.h), the updaters may also read and
// change them, and restart the node.
inline bool begin(const Settings& settings, FwUpdate::Platform& platform,
                  NodeSettings::Manager* node_settings = nullptr, NodeSettings::Store* node_settings_store = nullptr) {
    if (started()) { return true; }
    if (!RNS::Transport::identity()) { return false; }

    static const uint8_t UNSET[LxmfLite::HASH_LENGTH] = { 0 };
    uint8_t listed = 0, keys = 0;
    for (uint8_t i = 0; i < settings.updater_count && i < UPDATERS; i++) {
        if (memcmp(settings.updaters[i], UNSET, LxmfLite::HASH_LENGTH) != 0) { listed++; }
    }
    for (uint8_t i = 0; i < FwUpdate::RELEASE_KEYS; i++) {
        if (FwBundle::key_is_set(settings.keys[i])) { keys++; }
    }
    if ((listed == 0 || keys == 0) && !platform.on_trial()) {
        RNS::notice("[Update] On, but no updater or no release key is listed: not started");
        return false;
    }
    if (sodium_init() < 0) { RNS::error("[Update] libsodium does not start"); return false; }
    if (!lxmf_endpoint::begin(settings.name, settings.announce_interval_s)) { return false; }

    state = new State();
    if (node_settings != nullptr && node_settings_store != nullptr) {
        state->settings = node_settings;
        state->settings_store = node_settings_store;
    }
    for (uint8_t i = 0; i < settings.updater_count && i < UPDATERS; i++) {
        if (memcmp(settings.updaters[i], UNSET, LxmfLite::HASH_LENGTH) == 0) { continue; }
        state->updaters[state->updater_count].peer.address = RNS::Bytes(settings.updaters[i], LxmfLite::HASH_LENGTH);
        // On a node with a backbone: the updaters' announces come in over
        // it, and carry their keys and the paths back.
        lxmf_endpoint::mention(state->updaters[state->updater_count].peer.address);
        state->updater_count++;
    }
    state->receiver.begin(platform, settings.keys, uptime_s());
    if (!lxmf_endpoint::add_handler(on_message)) {
        delete state;
        state = nullptr;
        return false;
    }
    RNS::notice("[Update] Taking firmware updates at " + lxmf_endpoint::address().toHex() + " from "
                + std::to_string(state->updater_count) + " listed updater(s); sequence number "
                + std::to_string(state->receiver.sequence())
                + (state->receiver.state() == FwBundle::State::Trial ? ", ON TRIAL" : ""));
    return true;
}

// Call from the main loop. Does one small thing: a step of the update in
// hand, a step of the message in hand, or what the node's LXMF address needs.
inline void loop() {
    if (!started()) { return; }
    state->receiver.loop(uptime_s());
    // The address's upkeep on every pass, not only between messages
    // (TelemetryResponder.h, loop()); in a pass that announced, nothing more.
    if (lxmf_endpoint::loop()) { return; }

    if (state->step == Step::Idle && state->queue_count > 0) {
        state->current = state->queue[state->queue_head];
        state->queue[state->queue_head] = Waiting();
        state->queue_head = (uint8_t)((state->queue_head + 1) % QUEUE);
        state->queue_count--;
        state->step = Step::Verify;
    }
    if (state->step != Step::Idle) {
        try {
            switch (state->step) {
                case Step::Verify: verify(); break;
                case Step::Prove:  prove();  break;
                case Step::Reply:  reply();  break;
                case Step::Send:   send();   break;
                default: break;
            }
        }
        catch (std::exception& e) {
            RNS::error(std::string("[Update] Message dropped: ") + e.what());
            done();
        }
    }
}

} // namespace fw_update

#endif // FIRMWARE_UPDATE_RESPONDER_H
