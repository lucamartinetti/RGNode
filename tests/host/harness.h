// Host test harness for the Reticulum stack in lib/microReticulum.
//
// A test is one program (test_*.cpp) built by tests/host/run.sh with
// AddressSanitizer and UndefinedBehaviorSanitizer, and with the firmware's
// own RNS defines (FIREWALL_MODE, RNS_USE_FS, RNS_PERSIST_PATHS; asserts on,
// as on a board). Transport is all static, so each program sets up one node:
//
//     host::Node node;                       // Reticulum, filesystem, identity
//     auto& lora = node.add("lora");         // a LoRa-like interface (LAN side)
//     auto& wan  = node.add("wan", true);    // a backbone interface (WAN side)
//     node.start();
//     lora.receive(raw);                     // as if it came off the air
//     CHECK(wan.sent.size() == 1, "forwarded to the backbone");
//
// What a test cannot see here: the radio, WiFi, BLE and the Arduino loop.
#pragma once

#include <Reticulum.h>
#include <Transport.h>
#include <Interface.h>
#include <Identity.h>
#include <Destination.h>
#include <Packet.h>
#include <FileSystem.h>
#include <FileStream.h>
#include <Bytes.h>
#include <Log.h>
#include <Utilities/OS.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <list>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace host {

// ── Checks ──────────────────────────────────────────────────────────────────

inline int& failures() { static int n = 0; return n; }
inline int& checks() { static int n = 0; return n; }

#define CHECK(cond, what) do { \
    ++host::checks(); \
    if (!(cond)) { ++host::failures(); std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, what); } \
} while (0)

// Prints the result and gives main()'s exit status.
inline int report(const char* name) {
    std::printf("%s: %d checks, %d failed\n", name, checks(), failures());
    return failures() == 0 ? 0 : 1;
}

inline RNS::Bytes hex(const char* h) { RNS::Bytes b; b.assignHex(h); return b; }

// A copy of b with the byte at `at` set to value. (Not b.writable(): on a
// Bytes that shares its buffer it hands back a fresh, zeroed one.)
inline RNS::Bytes with_byte(const RNS::Bytes& b, size_t at, uint8_t value) {
    std::vector<uint8_t> v(b.data(), b.data() + b.size());
    v.at(at) = value;
    return RNS::Bytes(v.data(), v.size());
}
inline RNS::Bytes flipped(const RNS::Bytes& b, size_t at) { return with_byte(b, at, b.data()[at] ^ 0x01); }

// Logs off unless HOST_LOG is set (then everything, down to TRACE).
inline const bool quiet_logs = [] {
    RNS::loglevel(std::getenv("HOST_LOG") ? RNS::LOG_TRACE : RNS::LOG_CRITICAL);
    return true;
}();

// ── Filesystem in memory ────────────────────────────────────────────────────

class MemFileSystem;

class MemFileStream : public RNS::FileStreamImpl {
public:
    MemFileStream(MemFileSystem& fs, std::string path, RNS::FileStream::MODE mode);
    // As the board's FileStream (FileStream.h): closed, and so written, when
    // dropped. Persistence::serialize() relies on it.
    ~MemFileStream() override { if (!_closed) close(); }
protected:
    const char* name() override { return _path.c_str(); }
    size_t size() override { return _data.size(); }
    void close() override;
    size_t write(uint8_t byte) override { _data.push_back(byte); return 1; }
    size_t write(const uint8_t* buffer, size_t size) override { _data.insert(_data.end(), buffer, buffer + size); return size; }
    int available() override { return (int)(_data.size() - _pos); }
    int read() override { return _pos < _data.size() ? _data[_pos++] : -1; }
    int peek() override { return _pos < _data.size() ? _data[_pos] : -1; }
    void flush() override {}
private:
    MemFileSystem& _fs;
    std::string _path;
    RNS::FileStream::MODE _mode;
    std::vector<uint8_t> _data;
    size_t _pos = 0;
    bool _closed = false;
};

class MemFileSystem : public RNS::FileSystemImpl {
public:
    std::map<std::string, std::vector<uint8_t>> files;
    size_t writes = 0;   // whole-file writes and closed write streams

    bool file_exists(const char* p) override { return files.count(p) != 0; }
    size_t read_file(const char* p, RNS::Bytes& data) override {
        auto it = files.find(p);
        if (it == files.end()) return 0;
        data.assign(it->second.data(), it->second.size());
        return it->second.size();
    }
    size_t write_file(const char* p, const RNS::Bytes& data) override {
        files[p].assign(data.data(), data.data() + data.size());
        ++writes;
        return data.size();
    }
    RNS::FileStream open_file(const char* p, RNS::FileStream::MODE mode) override {
        if (mode == RNS::FileStream::MODE_READ && !file_exists(p)) return {RNS::Type::NONE};
        return RNS::FileStream(new MemFileStream(*this, p, mode));
    }
    bool remove_file(const char* p) override { return files.erase(p) != 0; }
    bool rename_file(const char* from, const char* to) override {
        auto it = files.find(from);
        if (it == files.end()) return false;
        files[to] = it->second;
        files.erase(from);
        return true;
    }
    bool directory_exists(const char*) override { return true; }
    bool create_directory(const char*) override { return true; }
    bool remove_directory(const char*) override { return true; }
    std::list<std::string> list_directory(const char* dir) override {
        std::list<std::string> out;
        std::string prefix = std::string(dir) + "/";
        for (auto& f : files) {
            if (f.first.rfind(prefix, 0) == 0) out.push_back(f.first.substr(prefix.size()));
        }
        return out;
    }
    size_t storage_size() override { return 1024 * 1024; }
    size_t storage_available() override { return 512 * 1024; }
};

inline MemFileStream::MemFileStream(MemFileSystem& fs, std::string path, RNS::FileStream::MODE mode)
    : _fs(fs), _path(std::move(path)), _mode(mode) {
    if (mode != RNS::FileStream::MODE_WRITE) {
        auto it = fs.files.find(_path);
        if (it != fs.files.end()) _data = it->second;
    }
    if (mode == RNS::FileStream::MODE_APPEND) _pos = _data.size();
}

inline void MemFileStream::close() {
    if (_closed) return;
    _closed = true;
    if (_mode != RNS::FileStream::MODE_READ) {
        _fs.files[_path] = _data;
        ++_fs.writes;
    }
}

// ── Interfaces ──────────────────────────────────────────────────────────────

// An interface that records what Transport sends on it. receive() hands a
// frame to Transport as the radio or a TCP client would.
class FakeInterface : public RNS::InterfaceImpl {
public:
    FakeInterface(const char* name, uint32_t bitrate, uint16_t mtu) : RNS::InterfaceImpl(name) {
        _IN = true;
        _OUT = true;
        _HW_MTU = mtu;
        _FIXED_MTU = true;
        _bitrate = bitrate;
    }
    std::vector<RNS::Bytes> sent;
    // Whether Transport sent each frame as far (Transport::sending_far()).
    std::vector<bool> sent_far;
    void send_outgoing(const RNS::Bytes& data) override {
        sent.push_back(data);
        sent_far.push_back(RNS::Transport::sending_far());
        InterfaceImpl::handle_outgoing(data);
    }
    void receive(const RNS::Bytes& data) { InterfaceImpl::handle_incoming(data); }
    // As a radio does, with the signal it measured (NAN: none).
    void receive(const RNS::Bytes& data, RNS::RadioSignal::Medium medium, float rssi, float snr) {
        InterfaceImpl::handle_incoming(data, medium, rssi, snr);
    }
    // The share of its airtime relayed announces may take, as the board
    // gives its LoRa interface (RETICULUM_BEHAVIOUR.md §7). None unless set.
    void announce_cap(float cap) { _announce_cap = cap; }
};

// ── A node ──────────────────────────────────────────────────────────────────

struct Port {
    FakeInterface* impl;
    RNS::Interface iface;
    std::vector<RNS::Bytes>& sent;
    std::vector<bool>& sent_far;
    void receive(const RNS::Bytes& raw) { impl->receive(raw); }
};

class Node {
public:
    Node() : filesystem(fs_impl = new MemFileSystem()) {
        RNS::Utilities::OS::register_filesystem(filesystem);
    }

    // A LAN-side interface (like the LoRa one: registered as a local client)
    // or, with backbone, a WAN-side one (like a TCP backbone).
    Port& add(const char* name, bool backbone = false) {
        FakeInterface* impl = backbone ? new FakeInterface(name, 10000000, 1064)
                                       : new FakeInterface(name, 5000, 508);
        ports.push_back(std::unique_ptr<Port>(new Port{impl, RNS::Interface(impl), impl->sent, impl->sent_far}));
        Port& p = *ports.back();
        if (backbone) p.iface.is_backbone(true);
        RNS::Transport::register_interface(p.iface);
        if (!backbone) RNS::Transport::register_local_client_interface(p.iface);
        return p;
    }

    void start() {
        // The tests pack announces without network stamps (announce_raw),
        // which a node that requires stamps, as built, drops. Tests of
        // requiring them turn it back on (test_stamps_required.cpp).
        RNS::Transport::require_stamps(false);
        reticulum = RNS::Reticulum();
        reticulum.transport_enabled(true);
        reticulum.probe_destination_enabled(true);
        reticulum.start();
    }

    // Runs Transport's jobs, and ingress control's round of held announces
    // (it keeps its own 5-second pace), as the main loop would.
    void jobs() {
        RNS::Transport::jobs();
        RNS::Transport::release_held_announces();
    }

    // Moves the node's clock on (OS::time(), OS::ltime() and with them the
    // ingress gate's clock).
    void advance(double seconds) {
        RNS::Utilities::OS::clock_shift() += (uint64_t)(seconds * 1000.0);
    }

    // Moves time on in steps, running the jobs after each.
    void run_for(double seconds, double step = 0.25) {
        for (double t = 0; t < seconds; t += step) { advance(step); jobs(); }
    }

    MemFileSystem* fs_impl;
    RNS::FileSystem filesystem;
    RNS::Reticulum reticulum{RNS::Type::NONE};
    std::vector<std::unique_ptr<Port>> ports;
};

// An announce of a remote destination, packed as it would arrive on the air
// (hops 0 as sent; Transport adds one on receipt). The destination is made
// here only to sign the announce, then taken off the node's own list.
inline RNS::Bytes announce_raw(RNS::Identity& identity, const char* app, const char* aspect,
                               RNS::Destination* out = nullptr, const RNS::Bytes& app_data = RNS::Bytes()) {
    RNS::Destination dest(identity, RNS::Type::Destination::IN, RNS::Type::Destination::SINGLE, app, aspect);
    RNS::Transport::deregister_destination(dest);
    RNS::Packet packet = dest.announce(app_data, false, {RNS::Type::NONE}, RNS::Bytes(), false);
    if (packet.raw().size() == 0) packet.pack();
    if (out) *out = dest;
    return packet.raw();
}

// A packet to a plain (unencrypted, unregistered) destination.
inline RNS::Bytes plain_raw(const char* app, const char* aspect, const RNS::Bytes& data,
                            RNS::Type::Packet::context_types context = RNS::Type::Packet::CONTEXT_NONE) {
    RNS::Destination plain(RNS::Identity(RNS::Type::NONE), RNS::Type::Destination::OUT, RNS::Type::Destination::PLAIN, app, aspect);
    RNS::Packet packet(plain, data, RNS::Type::Packet::DATA, context);
    packet.pack();
    return packet.raw();
}

}  // namespace host
