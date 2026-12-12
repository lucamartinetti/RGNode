#pragma once

#include <Destination.h>
#include <Transport.h>

// The discovery address is registered from the start, muted: the node knows
// it as its own (an earlier announce of it, repeated by a neighbour, is not
// taken in as a path) and says nothing for it. A stamped advertisement
// unmutes it; a path response then uses the destination's default
// application data. Withdrawing mutes it again, with nothing left to send.
//
// That path response is the whole advertisement, two LoRa frames where an
// announce without application data is one. So on a slow interface the
// address answers within the announce cap only (RETICULUM_BEHAVIOUR.md §7,
// "Answers kept to the cap").
class DiscoveryDestination {
public:
    RNS::Bytes hash() const {
        return RNS::Destination::hash(RNS::Transport::identity(), "rnstransport", "discovery.interface");
    }

    void start() {
        if (_destination) return;
        _destination = RNS::Destination(RNS::Transport::identity(), RNS::Type::Destination::IN,
            RNS::Type::Destination::SINGLE, "rnstransport", "discovery.interface");
        // It only announces; a link to it would never be closed (see
        // rnstransport.local in RNode_Firmware.ino).
        _destination.accepts_links(false);
        _destination.capped_path_responses(true);
        _destination.muted(true);
    }

    void publish(const RNS::Bytes& payload) {
        start();
        _destination.set_default_app_data(payload);
        _destination.muted(false);
        _destination.announce();
    }

    void withdraw() {
        if (!_destination) return;
        _destination.muted(true);
        _destination.set_default_app_data(RNS::Bytes());
    }

private:
    RNS::Destination _destination{RNS::Type::NONE};
};
