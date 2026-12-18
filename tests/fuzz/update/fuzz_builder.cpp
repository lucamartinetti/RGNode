// The image builder on a payload that is anything at all: an xz stream gone
// bad, a patch that asks for what is not there. It must fail or finish, and
// read and write only inside what it was given. (A node only builds from
// blocks that matched a signed manifest's hashes; this is for the day one
// of the two decoders meets something its author did not expect.) With an
// address map in front of the patch too (payload format 2): then the base
// is the one the vectors' address-aware payload was made for, so that a
// changed map or patch gets as far as rewriting and patching.
// (tests/fuzz/run.sh)
#include "../../../FwReceiver.h"
#include "../../native/fw_vectors.h"

#include <cstdlib>
#include <vector>

using FwUpdate::Builder;
using FwUpdate::BLOCK_SIZE;

static const uint8_t* payload;
static size_t payload_size;
static std::vector<uint8_t> plain_base, aware_base;
static const std::vector<uint8_t>* base_in_use;
static std::vector<uint8_t> image;

static bool read_payload(void*, uint32_t offset, uint8_t* out, size_t length) {
    if (offset > payload_size || length > payload_size - offset) { abort(); }
    memcpy(out, payload + offset, length);
    return true;
}
static bool read_base(void*, uint32_t offset, uint8_t* out, size_t length) {
    const std::vector<uint8_t>& base = *base_in_use;
    if (offset > base.size() || length > base.size() - offset) { abort(); }
    memcpy(out, base.data() + offset, length);
    return true;
}
static bool write_image(void*, uint32_t offset, const uint8_t* data, size_t length) {
    if (offset % BLOCK_SIZE != 0 || length > BLOCK_SIZE || offset > image.size() || length > image.size() - offset) { abort(); }
    memcpy(image.data() + offset, data, length);
    return true;
}

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (size < 8) { return 0; }
    if (plain_base.empty()) {
        plain_base.resize(3000);
        for (size_t i = 0; i < plain_base.size(); i++) { plain_base[i] = (uint8_t)(i * 31 + (i >> 8)); }
        aware_base.assign(FWV_AWARE_BASE, FWV_AWARE_BASE + sizeof(FWV_AWARE_BASE));
    }
    // The first bytes say what a manifest would: the patch's and the image's size.
    const uint32_t patch_size = (uint32_t)(data[0] | data[1] << 8 | (data[2] & 0x01) << 16);
    const uint32_t image_size = (uint32_t)(data[3] | data[4] << 8 | (data[5] & 0x01) << 16);
    const bool with_base = data[6] & 1;
    const bool addresses = with_base && (data[6] & 2);
    base_in_use = addresses ? &aware_base : &plain_base;
    payload = data + 8;
    payload_size = size - 8;
    if (image_size == 0 || payload_size == 0) { return 0; }
    // What a node has for the image: whole sectors, up to the image's size.
    image.assign((image_size + BLOCK_SIZE - 1) / BLOCK_SIZE * BLOCK_SIZE, 0);

    uint8_t sector[BLOCK_SIZE];
    Builder builder;
    const Builder::Io io = { nullptr, read_payload, read_base, write_image };
    if (!builder.start(io, (uint32_t)payload_size, patch_size, with_base ? (uint32_t)base_in_use->size() : 0, image_size, sector,
                       addresses ? FwBundle::PAYLOAD_XZ_DETOOLS_ADDRESSES : FwBundle::PAYLOAD_XZ_DETOOLS)) { return 0; }
    Builder::Step step = Builder::Step::More;
    for (int i = 0; i < 100000 && step == Builder::Step::More; i++) { step = builder.step(); }
    if (step == Builder::Step::More) { abort(); }      // it has to end
    if (step == Builder::Step::Done && builder.written() != image_size) { abort(); }
    return 0;
}
