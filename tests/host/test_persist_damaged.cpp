// What the node reads back at boot, damaged: the path table and the cached
// announces behind its paths. Files are written in place, so a power cut
// leaves one cut short; worn flash can change any byte. A damaged file may
// cost the paths it holds, but must not make the node read past a buffer
// (AddressSanitizer stops this test if it does) or restore a path under
// another destination.
#include "harness.h"

#include <chrono>
#include <string>

static const char* TABLE = "./destination_table";

static std::vector<uint8_t> bytes_of(const std::string& s) { return std::vector<uint8_t>(s.begin(), s.end()); }

static RNS::Bytes packet_of(const RNS::Bytes& destination) {
    for (const auto& [hash, deque] : RNS::Transport::get_destination_table()) {
        if (hash == destination && !deque.empty()) return deque.front().packet_hash;
    }
    return {};
}

int main() {
    host::Node node;
    auto& lora = node.add("lora");
    node.start();

    RNS::Identity a, b;
    RNS::Destination da = {RNS::Type::NONE}, db = {RNS::Type::NONE};
    lora.receive(host::announce_raw(a, "damaged", "a", &da, RNS::Bytes("a")));
    node.run_for(2);
    lora.receive(host::announce_raw(b, "damaged", "b", &db, RNS::Bytes("b")));
    node.run_for(2);
    CHECK(RNS::Transport::has_path(da.hash()) && RNS::Transport::has_path(db.hash()), "two paths");
    node.reticulum.persist_data();
    auto& files = node.fs_impl->files;
    const std::string table(files[TABLE].begin(), files[TABLE].end());
    const std::string key_a = da.hash().toHex(), key_b = db.hash().toHex();
    CHECK(table.find(key_a) != std::string::npos && table.find(key_b) != std::string::npos,
          "both keys are in the saved table");

    auto restart = [&](const std::string& text) {
        files[TABLE] = bytes_of(text);
        RNS::Transport::remove_path(da.hash());
        RNS::Transport::remove_path(db.hash());
        RNS::Transport::read_path_table();
    };

    restart(table);
    CHECK(RNS::Transport::has_path(da.hash()) && RNS::Transport::has_path(db.hash()), "the table as saved: both paths");

    // A read past the end of the file used to wait out the Stream timeout
    // (a second) for more bytes: every path table read ended that way.
    {
        const auto start = std::chrono::steady_clock::now();
        restart(table);
        const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        CHECK(took < 0.5, "reading the table takes no second waiting past its end");
    }

    // A key longer than a destination hash filled the key buffer without
    // its end, and was read on past it.
    {
        std::string damaged = table;
        damaged.insert(damaged.find(key_a) + key_a.size(), "00ff00ff");
        restart(damaged);
        CHECK(!RNS::Transport::has_path(da.hash()), "a key too long: that path is not restored");
        CHECK(RNS::Transport::has_path(db.hash()), "the next one is");
    }
    // A shorter key ended up with the tail of the key before it.
    {
        std::string damaged = table;
        damaged.erase(damaged.find(key_b), 2);
        restart(damaged);
        CHECK(!RNS::Transport::has_path(db.hash()), "a key too short: that path is not restored");
        CHECK(RNS::Transport::has_path(da.hash()), "the other one is");
        CHECK(RNS::Transport::get_destination_table().size() == 1, "and nothing under another destination");
    }

    // A cached announce cut short was given to the JSON reader without its
    // length, so it was read past its end: past the buffer when that holds
    // just this file (as after an empty file was read), into the bytes of an
    // earlier file otherwise.
    restart(table);
    const RNS::Bytes packet_a = packet_of(da.hash());
    CHECK(packet_a.size() > 0, "a's path has a cached announce");
    const std::string cache_a = "./cache/" + packet_a.toHex();
    CHECK(files.count(cache_a) == 1, "on flash");
    const std::vector<uint8_t> announce_a = files[cache_a];

    RNS::Transport::clear_cached_packet(packet_a);
    files[cache_a] = {};
    CHECK(!RNS::Transport::get_cached_packet(packet_a), "an empty cached announce: no packet");
    files[cache_a] = bytes_of("{\"raw\":\"" + std::string(announce_a.size() + 100, 'a'));
    CHECK(!RNS::Transport::get_cached_packet(packet_a), "one cut inside a string: no packet");
    restart(table);
    CHECK(!RNS::Transport::has_path(da.hash()), "its path is not restored");
    CHECK(RNS::Transport::has_path(db.hash()), "the other one is");

    // One whole as a file but cut as a packet (its raw bytes end early): the
    // route's emission time was read from it past its end, and it could not
    // answer a path request either.
    {
        std::string text(announce_a.begin(), announce_a.end());
        const size_t raw = text.find("\"raw\":\"");
        CHECK(raw != std::string::npos, "the cached announce keeps its raw bytes");
        const size_t from = raw + 7, to = text.find('"', from);
        text.replace(from, to - from, text.substr(from, 120));
        RNS::Transport::clear_cached_packet(packet_a);
        files[cache_a] = bytes_of(text);
        restart(table);
        CHECK(!RNS::Transport::has_path(da.hash()), "an announce cut to 60 bytes: its path is not restored");
        CHECK(RNS::Transport::has_path(db.hash()), "the other one is");
    }

    RNS::Transport::clear_cached_packet(packet_a);
    files[cache_a] = announce_a;
    restart(table);
    CHECK(RNS::Transport::has_path(da.hash()), "with the announce as written, it is again");

    return host::report("test_persist_damaged");
}
