// Announce size, as Reticulum 1.6.1 has it. A header-1 announce must leave
// room for the transport id a transport node adds when it passes it on
// (16 bytes), so over 484 bytes it is a protocol violation and is not taken;
// at 484 bytes it is taken and passed on as 500, its data whole. The node
// used to take the first and cut the second by one byte (Packet's
// constructor held every packet's data to the MDU), so the copy it passed on
// carried a signature that no longer verified.
#include "harness.h"

static RNS::Bytes data_of(const RNS::Bytes& raw) {
    const size_t header = (raw.data()[0] & 0x40) ? 35 : 19;
    return raw.mid(header);
}

int main() {
    host::Node node;
    auto& lora = node.add("lora");
    auto& other = node.add("other");
    node.start();

    // 167 bytes without app data (no ratchet): 317 make 484.
    RNS::Identity fits_id, over_id;
    RNS::Destination fits = {RNS::Type::NONE}, over = {RNS::Type::NONE};
    const RNS::Bytes fits_raw = host::announce_raw(fits_id, "size", "fits", &fits, RNS::Bytes(std::string(317, 'f')));
    const RNS::Bytes over_raw = host::announce_raw(over_id, "size", "over", &over, RNS::Bytes(std::string(318, 'o')));
    CHECK(fits_raw.size() == 484, "the largest header-1 announce Reticulum takes: 484 bytes");
    CHECK(over_raw.size() == 485, "one byte more: 485");

    lora.receive(over_raw);
    node.run_for(5);
    CHECK(!RNS::Transport::has_path(over.hash()), "485 bytes: not taken");

    other.sent.clear();
    lora.receive(fits_raw);
    node.run_for(5);
    CHECK(RNS::Transport::has_path(fits.hash()), "484 bytes: taken");
    bool passed_on = false, whole = false;
    for (const RNS::Bytes& frame : other.sent) {
        if (frame.size() < 19) continue;
        const size_t at = (frame.data()[0] & 0x40) ? 18 : 2;      // the destination
        if (frame.size() < at + 16 || !(frame.mid(at, 16) == fits.hash())) continue;
        passed_on = true;
        whole = frame.size() == 500 && data_of(frame) == data_of(fits_raw);
    }
    CHECK(passed_on, "and passed on");
    CHECK(whole, "as 500 bytes, its data whole");

    return host::report("test_announce_size");
}
