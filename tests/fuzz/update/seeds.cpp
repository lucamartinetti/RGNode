// Writes the starting inputs for the fuzzers from the test vectors:
//   seeds <directory>
#include "../../native/fw_vectors.h"
#include "../../../FwSelfTestVectors.h"

#include <cstdio>
#include <string>
#include <vector>

static void put(const std::string& path, const std::vector<uint8_t>& bytes) {
    FILE* file = std::fopen(path.c_str(), "wb");
    if (file == nullptr) { std::perror(path.c_str()); return; }
    std::fwrite(bytes.data(), 1, bytes.size(), file);
    std::fclose(file);
}
#define BYTES(array) std::vector<uint8_t>(array, array + sizeof(array))

// A payload with the header fuzz_builder.cpp reads in front of it.
static std::vector<uint8_t> for_builder(uint32_t patch_size, uint32_t image_size, bool with_base, const std::vector<uint8_t>& payload,
                                        bool addresses = false) {
    std::vector<uint8_t> out = { (uint8_t)patch_size, (uint8_t)(patch_size >> 8), (uint8_t)(patch_size >> 16),
                                 (uint8_t)image_size, (uint8_t)(image_size >> 8), (uint8_t)(image_size >> 16),
                                 (uint8_t)((with_base ? 1 : 0) | (addresses ? 2 : 0)), 0 };
    out.insert(out.end(), payload.begin(), payload.end());
    return out;
}

// The body of a signed manifest: what is inside the first bin of the list.
static std::vector<uint8_t> body_of(const std::vector<uint8_t>& manifest) {
    size_t at = 1, length = 0;
    if (manifest[at] == 0xc4) { length = manifest[at + 1]; at += 2; }
    else { length = (size_t)manifest[at + 1] << 8 | manifest[at + 2]; at += 3; }
    return std::vector<uint8_t>(manifest.begin() + at, manifest.begin() + at + length);
}

int main(int argc, char** argv) {
    if (argc != 2) { std::fprintf(stderr, "usage: seeds <directory>\n"); return 2; }
    const std::string d = argv[1];
    put(d + "/messages/status-request", BYTES(FWV_LXMF_STATUS_REQUEST));
    put(d + "/messages/data", BYTES(FWV_LXMF_DATA));
    put(d + "/messages/largest", BYTES(FWV_LXMF_LARGEST));
    put(d + "/messages/other-fields", BYTES(FWV_LXMF_WITH_OTHER_FIELDS));
    put(d + "/messages/custom-data", BYTES(FWV_LXMF_DATA_CUSTOM));
    put(d + "/messages/manifest", BYTES(FWV_DELTA_MANIFEST));
    put(d + "/messages/manifest-whole", BYTES(FWV_WHOLE_MANIFEST));
    for (size_t i = 0; i < sizeof(FWV_BAD_MANIFESTS) / sizeof(FWV_BAD_MANIFESTS[0]); i++) {
        put(d + "/messages/bad-" + std::to_string(i), std::vector<uint8_t>(FWV_BAD_MANIFESTS[i].bytes, FWV_BAD_MANIFESTS[i].bytes + FWV_BAD_MANIFESTS[i].length));
    }
    put(d + "/body/delta", body_of(BYTES(FWV_DELTA_MANIFEST)));
    put(d + "/body/whole", body_of(BYTES(FWV_WHOLE_MANIFEST)));
    put(d + "/body/later-fields", body_of(BYTES(FWV_UNKNOWN_FIELD_MANIFEST)));
    put(d + "/builder/self-test", for_builder(0, 0, true, BYTES(FwSelfTest::PAYLOAD)));
    put(d + "/builder/whole", for_builder(5024, 5000, false, BYTES(FWV_WHOLE_PAYLOAD)));
    put(d + "/builder/delta", for_builder(FWV_DELTA_PATCH_SIZE, FWV_DELTA_IMAGE_SIZE, true, BYTES(FWV_DELTA_PAYLOAD)));
    put(d + "/builder/address-aware", for_builder(FWV_AWARE_PATCH_SIZE, sizeof(FWV_AWARE_IMAGE), true, BYTES(FWV_AWARE_PAYLOAD), true));
    for (const FwvBadAddressMap& bad : FWV_BAD_ADDRESS_MAPS) {
        put(d + "/builder/" + std::string("bad-map-") + std::to_string(&bad - FWV_BAD_ADDRESS_MAPS),
            for_builder(FWV_AWARE_PATCH_SIZE, sizeof(FWV_AWARE_IMAGE), true, std::vector<uint8_t>(bad.payload, bad.payload + bad.payload_length), true));
    }
    return 0;
}
