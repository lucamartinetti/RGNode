#pragma once

#include <Destination.h>
#include <Transport.h>

// Register the discovery address once a stamped advertisement is available.
// A path response uses the destination's default application data.
class DiscoveryDestination {
public:
    RNS::Bytes hash() const {
        return RNS::Destination::hash(RNS::Transport::identity(), "rnstransport", "discovery.interface");
    }

    void publish(const RNS::Bytes& payload) {
        if (!_destination) {
            _destination = RNS::Destination(RNS::Transport::identity(), RNS::Type::Destination::IN,
                RNS::Type::Destination::SINGLE, "rnstransport", "discovery.interface");
            _destination.accepts_links(false);
        }
        _destination.set_default_app_data(payload);
        _destination.announce();
    }

    void withdraw() {
        if (_destination) {
            RNS::Transport::deregister_destination(_destination);
            _destination = RNS::Destination(RNS::Type::NONE);
        }
    }

private:
    RNS::Destination _destination{RNS::Type::NONE};
};
