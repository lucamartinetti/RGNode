// Fuzzes LxmfLite.h's reader: an LXMF message's content as the telemetry
// responder gets it after decryption, and the fields it looks into.
#include "../../LxmfLite.h"
#include "../../RadioNeighbours.h"

#include <cstddef>
#include <cstdint>

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    LxmfLite::Message message;
    if (LxmfLite::read_message(data, size, message)) {
        LxmfLite::has_telemetry_request(message.fields, message.fields_length);
        uint8_t kind, skip;
        RadioNeighbours::read_request(message.fields, message.fields_length, kind, skip);
    }
    LxmfLite::has_telemetry_request(data, size);
    uint8_t kind, skip;
    RadioNeighbours::read_request(data, size, kind, skip);
    LxmfLite::Reader r(data, size);
    while (LxmfLite::skip(r)) {}
    return 0;
}
