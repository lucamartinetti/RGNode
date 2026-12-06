// What reads bytes that came from the network, before anybody's signature
// has been checked: an LXMF message in a packet, its custom data, and the
// update message in it. And a manifest whose bytes are anything at all.
// (tests/fuzz/run.sh)
#include "../../../FwBundle.h"
#include "../../../NodeSettings.h"
#include "../../native/fw_vectors.h"

#include <cstdlib>

using namespace FwBundle;

// A message about settings, and the values in it: what is read stays inside
// the bytes given, and a list of values that is taken is one whose every
// value is of a setting there is, whole, and within the list.
static void settings_of(const uint8_t* data, size_t size) {
    SettingsCommand command;
    if (!read_settings_command(data, size, command)) { return; }
    if (command.length > 0 && (command.bytes < data || command.bytes + command.length > data + size)) { abort(); }
    uint8_t bad = 0;
    if (command.kind == SETTINGS_SET && NodeSettings::values_ok(command.bytes, command.length, bad)) {
        const uint8_t* at = command.bytes;
        const uint8_t* end = command.bytes + command.length;
        NodeSettings::Value value;
        size_t values = 0;
        while (at < end) {
            if (!NodeSettings::next_value(at, end, value)) { abort(); }
            if (NodeSettings::spec_of(value.id) == nullptr || value.bytes + value.length > end) { abort(); }
            values++;
        }
        if (values == 0 || values > NodeSettings::SPEC_COUNT) { abort(); }
    }
}

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    static uint8_t keys[2][PUBLIC_KEY_LENGTH];
    static bool ready = false;
    if (!ready) {
        if (sodium_init() < 0) { abort(); }
        memcpy(keys[0], FWV_PUBLIC_KEY, PUBLIC_KEY_LENGTH);
        ready = true;
    }

    LxmfLite::Message message;
    if (LxmfLite::read_message(data, size, message)) {
        const uint8_t* custom = nullptr;
        size_t length = 0;
        if (read_custom(message.fields, message.fields_length, custom, length)) {
            if (custom < data || custom + length > data + size) { abort(); }
            Offer offer;
            Data piece;
            Command command;
            if (read_offer(custom, length, offer) && (offer.bytes < custom || offer.bytes + offer.length > custom + length)) { abort(); }
            if (read_data(custom, length, piece) && (piece.bytes < custom || piece.bytes + piece.length > custom + length)) { abort(); }
            read_command(custom, length, command);
            settings_of(custom, length);
        }
    }
    // The same bytes as custom data, and as a manifest.
    Offer offer;
    Data piece;
    Command command;
    read_offer(data, size, offer);
    read_data(data, size, piece);
    read_command(data, size, command);
    settings_of(data, size);
    Manifest manifest;
    if (read_manifest(data, size, keys, 2, manifest) == Verdict::Good) {
        // Only a manifest the test key signed is good; anything the fuzzer
        // made of one would be a forgery.
        if (size != sizeof(FWV_DELTA_MANIFEST) && size != sizeof(FWV_WHOLE_MANIFEST) && size != sizeof(FWV_UNKNOWN_FIELD_MANIFEST) &&
            size != sizeof(FWV_LYING_MANIFEST) && size != sizeof(FWV_TRAILING_MANIFEST) && size != sizeof(FWV_PATCH_LONGER_MANIFEST) &&
            size != sizeof(FWV_PATCH_SHORTER_MANIFEST)) { abort(); }
    }
    return 0;
}
