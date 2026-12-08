// Fuzzes what a node reads back from flash when it starts: the path table
// (Transport::read_path_table), a cached announce (get_cached_packet, as a
// path restored at boot reads it), and the known destinations
// (Identity::load_known_destinations, with its CRC made right so that the
// records are read). A file left damaged by a power cut mid-write or by worn
// flash must not stop the node: on a board, a fault here is a fault at every
// start.
//
// An input is [which][file]: which % 3 picks
//   0: the path table, read as at boot, then used;
//   1: the cached announce behind a restored path: the file replaces it, the
//      node starts (read_path_table keeps the path if a packet comes back),
//      and a neighbour asks for that path, which the node answers from the
//      cache;
//   2: the known destinations (whose CRC-32 trailer is appended here).
//
// With FUZZ_SEEDS=<dir>, the files a node writes after learning a few
// destinations are put there first.
//
// regressions/persist: a path table key longer than a destination hash, and
// an empty cached announce then one cut short (in that order: the empty one
// leaves the read buffer holding just the next file).
#include "../host/harness.h"
#include "Utilities/Crc.h"

#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <set>
#include <string>

namespace {

host::Node* node;
host::Port* lan;
std::set<RNS::Bytes> own_paths;      // what the node learnt in setup, kept
std::vector<uint8_t> table0;         // the path table it wrote then
RNS::Bytes asked;                    // a destination with a restored path ...
RNS::Bytes asked_packet;             // ... and its cached announce
std::vector<uint8_t> asked_file;     // that announce's file as written
uint32_t tag_counter = 0;

RNS::Bytes key(uint8_t first) {
    RNS::Bytes k;
    for (uint8_t i = 0; i < 64; i++) k << (uint8_t)(first + i);
    return k;
}

std::vector<uint8_t> as_vector(const uint8_t* data, size_t size) { return std::vector<uint8_t>(data, data + size); }

void setup() {
    node = new host::Node();
    const RNS::Bytes node_key = key(0x01);
    node->fs_impl->files["./transport_identity"] = as_vector(node_key.data(), node_key.size());
    lan = &node->add("lora");
    node->add("wan", true);
    node->start();
    for (uint8_t i = 0; i < 4; i++) {
        RNS::Identity id(false);
        id.load_private_key(key((uint8_t)(0x41 + 16 * i)));
        RNS::Bytes app_data;
        for (uint8_t j = 0; j < 8 * i; j++) app_data << (uint8_t)('a' + j);
        lan->receive(host::announce_raw(id, "fuzz", i % 2 ? "delivery" : "node", nullptr, app_data));
        node->run_for(2.0);
    }
    RNS::Transport::write_path_table();
    RNS::Identity::save_known_destinations();
    for (const auto& [hash, deque] : RNS::Transport::get_destination_table()) {
        own_paths.insert(hash);
        const std::string file = "./cache/" + deque.front().packet_hash.toHex();
        if (asked.size() == 0 && node->fs_impl->files.count(file)) {
            asked = hash;
            asked_packet = deque.front().packet_hash;
            asked_file = node->fs_impl->files[file];
        }
    }
    table0 = node->fs_impl->files["./destination_table"];
    if (asked.size() == 0) { fprintf(stderr, "no restored path with a cached announce\n"); abort(); }
}

void ask_for(const RNS::Bytes& destination) {
    RNS::Bytes tag;
    for (int i = 0; i < 4; i++) tag << (uint8_t)(tag_counter >> (8 * i));
    for (int i = 0; i < 12; i++) tag << (uint8_t)0x77;
    tag_counter++;
    lan->receive(host::plain_raw("rnstransport", "path.request", destination + tag));
    node->run_for(3.0);
}

void write_seeds(const std::string& dir) {
    for (const auto& [path, bytes] : node->fs_impl->files) {
        int which = -1;
        std::vector<uint8_t> content = bytes;
        if (path == "./destination_table") which = 0;
        else if (path.rfind("./cache/", 0) == 0) which = 1;
        else if (path == "./known_destinations" && content.size() >= 4) { which = 2; content.resize(content.size() - 4); }
        if (which < 0) continue;
        std::string name = path.substr(path.rfind('/') + 1).substr(0, 24);
        std::ofstream out(dir + "/seed_" + std::to_string(which) + "_" + name, std::ios::binary);
        out.put((char)which);
        out.write((const char*)content.data(), (std::streamsize)content.size());
    }
}

void forget_new_paths() {
    std::vector<RNS::Bytes> extra;
    for (const auto& [hash, deque] : RNS::Transport::get_destination_table()) {
        if (!own_paths.count(hash)) extra.push_back(hash);
    }
    if (!extra.empty()) RNS::Transport::remove_paths(extra);
}

}  // namespace

extern "C" int LLVMFuzzerInitialize(int*, char***) {
    setup();
    if (const char* dir = std::getenv("FUZZ_SEEDS")) write_seeds(dir);
    return 0;
}

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (size < 1) return 0;
    const uint8_t which = data[0] % 3;
    std::vector<uint8_t> file = as_vector(data + 1, size - 1);
    auto& files = node->fs_impl->files;
    switch (which) {
        case 0: {
            files["./destination_table"] = file;
            RNS::Transport::read_path_table();
            // What a restored path is used for next: choosing one, and the jobs.
            for (const auto& [hash, deque] : RNS::Transport::get_destination_table()) {
                RNS::Transport::has_path(hash);
                RNS::Transport::hops_to(hash);
            }
            node->jobs();
            forget_new_paths();
            break;
        }
        case 1: {
            const std::string name = "./cache/" + asked_packet.toHex();
            RNS::Transport::clear_cached_packet(asked_packet);
            files[name] = file;
            files["./destination_table"] = table0;
            RNS::Transport::read_path_table();
            ask_for(asked);
            // as before: the announce as written
            RNS::Transport::clear_cached_packet(asked_packet);
            files[name] = asked_file;
            files["./destination_table"] = table0;
            RNS::Transport::read_path_table();
            forget_new_paths();
            break;
        }
        default: {
            const uint32_t crc = file.empty() ? 0 : RNS::Utilities::Crc::crc32(0, file.data(), file.size());
            for (int i = 0; i < 4; i++) file.push_back((uint8_t)(crc >> (8 * i)));
            files["./known_destinations"] = file;
            RNS::Identity::load_known_destinations();
            RNS::Identity::cull_known_destinations();
            RNS::Identity::save_known_destinations();
            break;
        }
    }
    return 0;
}
