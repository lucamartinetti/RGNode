// RGNode's transport on a host: lib/microReticulum, compiled as the V4
// firmware compiles it (FIREWALL_MODE), with TCP links where a board has its
// radio and its backbone. For checking what the node says to Python Reticulum
// without a board (tests/host_node/stamp_interop.py; CONTRACT_TESTS.md,
// "Network stamps, on a host").
//
//   host_node --lan HOST:PORT [--radio BITRATE] [--lan2 HOST:PORT] [--wan HOST:PORT] [--keep DIR]
//             [--telemetry ADDRESS[,ADDRESS...]] [--announce-interval SECONDS]
//             [--neighbours RSSI,SNR]
//             [--update ADDRESS[,ADDRESS] --release-key HEX --slots DIR [--board NAME]]
//
// --lan connects a LAN-side interface, registered as LoRa and Bluetooth are;
// --wan a backbone interface, which a LoRa-only node does not have. All
// speak Reticulum's TCP framing (HDLC). With --radio the LAN side says of
// itself what the firmware's LoRa interface says: 508 bytes and no larger
// link MTU, so a link request goes on without one, and that bitrate. --lan2
// connects a second LAN-side interface, registered as a board's own TCP
// server is: where a host's Reticulum connects to a gateway whose --lan
// side is its radio. With
// --keep the node keeps its identity and its announce stamps in DIR, as a
// board keeps them in flash; without it every run is a new node. With
// --telemetry it answers telemetry requests from those LXMF addresses
// (TelemetryResponder.h; tests/host_node/telemetry_interop.py), with made-up
// values, and announces that address every --announce-interval seconds
// where a board does every two hours. With --neighbours it keeps the tables of
// radio neighbours (RADIO_NEIGHBOURS.md), and everything on the LAN side comes
// in as over LoRa, with that signal in dBm and dB. With --update it takes firmware
// updates from those LXMF addresses, signed by that release key
// (FirmwareUpdateResponder.h;
// tests/host_node/update_interop.py), on a board whose flash is two files in
// DIR: a "restart" ends the program, and the next run starts the slot a
// bootloader would.
//
// Not the firmware: no radio, no WiFi, no heap limits, no portal. It runs the
// transport code and nothing else.

#include <Reticulum.h>
#include <Transport.h>
#include <Interface.h>
#include <Identity.h>
#include <Destination.h>
#include <FileSystem.h>
#include <Log.h>
#include <Utilities/OS.h>

#include <arpa/inet.h>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <list>
#include <map>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <string>
#include <sys/socket.h>
#include <unistd.h>
#include <vector>

// This file also builds against a tree from before network stamps, to show
// what that tree does (run.sh --before).
#if __has_include(<NetStamp.h>)
#define HOST_NODE_HAS_STAMPS 1
#endif
// build.sh sets HOST_NODE_TELEMETRY for this checkout's own tree.
#ifdef HOST_NODE_TELEMETRY
#include "../../TelemetryResponder.h"
#endif
// And HOST_NODE_UPDATE.
#ifdef HOST_NODE_UPDATE
#include "../../FirmwareUpdateResponder.h"
#endif

HostSerial Serial;
// millis() and micros() come from the Crypto library's host build.

static std::string keep_dir;

static std::string kept_file(const std::string& name) { return keep_dir + "/" + name; }

// The one file the node keeps is its identity; every other is missing, and
// every other write is dropped.
class HostFileSystem : public RNS::FileSystemImpl {
public:
    bool file_exists(const char* file_path) override {
        std::string path = kept(file_path);
        return !path.empty() && access(path.c_str(), F_OK) == 0;
    }
    size_t read_file(const char* file_path, RNS::Bytes& data) override {
        std::string path = kept(file_path);
        FILE* file = path.empty() ? nullptr : fopen(path.c_str(), "rb");
        if (!file) { return 0; }
        uint8_t buffer[512];
        size_t got = fread(buffer, 1, sizeof(buffer), file);
        fclose(file);
        data = RNS::Bytes(buffer, got);
        return got;
    }
    size_t write_file(const char* file_path, const RNS::Bytes& data) override {
        std::string path = kept(file_path);
        FILE* file = path.empty() ? nullptr : fopen(path.c_str(), "wb");
        if (!file) { return 0; }
        size_t wrote = fwrite(data.data(), 1, data.size(), file);
        fclose(file);
        return wrote;
    }
    RNS::FileStream open_file(const char*, RNS::FileStream::MODE) override { return {RNS::Type::NONE}; }
    bool remove_file(const char*) override { return false; }
    bool rename_file(const char*, const char*) override { return false; }
    bool directory_exists(const char*) override { return false; }
    bool create_directory(const char*) override { return false; }
    bool remove_directory(const char*) override { return false; }
    std::list<std::string> list_directory(const char*) override { return {}; }
    size_t storage_size() override { return 0; }
    size_t storage_available() override { return 0; }

private:
    static std::string kept(const char* file_path) {
        const char* name = strrchr(file_path, '/');
        name = name ? name + 1 : file_path;
        if (keep_dir.empty() || strcmp(name, "transport_identity") != 0) { return ""; }
        return kept_file(name);
    }
};

#ifdef HOST_NODE_HAS_STAMPS
// Announce stamps in files, as StampStore.h keeps them in NVS.
static bool load_stamp(const RNS::Bytes& destination_hash, uint8_t* stamp) {
    FILE* file = fopen(kept_file(destination_hash.toHex() + ".stamp").c_str(), "rb");
    if (!file) { return false; }
    bool loaded = fread(stamp, 1, RNS::NetStamp::STAMP_LENGTH, file) == RNS::NetStamp::STAMP_LENGTH;
    fclose(file);
    return loaded;
}

static void save_stamp(const RNS::Bytes& destination_hash, const uint8_t* stamp) {
    FILE* file = fopen(kept_file(destination_hash.toHex() + ".stamp").c_str(), "wb");
    if (!file) { return; }
    fwrite(stamp, 1, RNS::NetStamp::STAMP_LENGTH, file);
    fclose(file);
}
#endif

// A TCP connection to a Reticulum TCP server interface.
class TcpLink : public RNS::InterfaceImpl {
public:
    TcpLink(const char* name, const std::string& host, int port) : RNS::InterfaceImpl(name), _host(host), _port(port) {
        _IN = true;
        _OUT = true;
        _HW_MTU = 1064;
        _FIXED_MTU = true;
        _bitrate = 10000000;
        _announce_cap = 2.0;
    }

    // As the firmware's LoRa interface says of itself (RNode_Firmware.ino):
    // 508 bytes, no larger link MTU, a slow link.
    void like_a_radio(uint32_t bitrate) {
        _HW_MTU = 508;
        _FIXED_MTU = false;
        _bitrate = bitrate;
    }

    // Every frame comes in with this signal, as from a radio.
    void signal(float rssi, float snr) {
        _has_signal = true;
        _rssi = rssi;
        _snr = snr;
    }

    bool start() override {
        _fd = socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_port = htons((uint16_t)_port);
        inet_pton(AF_INET, _host.c_str(), &address.sin_addr);
        if (connect(_fd, (sockaddr*)&address, sizeof(address)) != 0) {
            fprintf(stderr, "%s: connect to %s:%d failed: %s\n", _name.c_str(), _host.c_str(), _port, strerror(errno));
            close(_fd);
            _fd = -1;
            return false;
        }
        int one = 1;
        setsockopt(_fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
        fcntl(_fd, F_SETFL, fcntl(_fd, F_GETFL) | O_NONBLOCK);
        _online = true;
        printf("%s: connected to %s:%d\n", _name.c_str(), _host.c_str(), _port);
        return true;
    }

    void loop() override {
        if (_fd < 0) { return; }
        uint8_t buffer[4096];
        ssize_t got;
        while ((got = read(_fd, buffer, sizeof(buffer))) > 0) {
            for (ssize_t i = 0; i < got; i++) { deframe(buffer[i]); }
        }
        if (got == 0) {
            printf("%s: closed by the other side\n", _name.c_str());
            close(_fd);
            _fd = -1;
            _online = false;
        }
    }

    void send_outgoing(const RNS::Bytes& data) override {
        if (_fd < 0) { return; }
        std::vector<uint8_t> frame;
        frame.push_back(FLAG);
        for (size_t i = 0; i < data.size(); i++) {
            uint8_t byte = data.data()[i];
            if (byte == FLAG || byte == ESCAPE) {
                frame.push_back(ESCAPE);
                frame.push_back(byte ^ ESCAPE_MASK);
            } else {
                frame.push_back(byte);
            }
        }
        frame.push_back(FLAG);
        size_t sent = 0;
        while (sent < frame.size()) {
            ssize_t wrote = write(_fd, frame.data() + sent, frame.size() - sent);
            if (wrote > 0) { sent += (size_t)wrote; }
            else if (errno != EAGAIN && errno != EINTR) { break; }
        }
        InterfaceImpl::handle_outgoing(data);
    }

private:
    static constexpr uint8_t FLAG = 0x7E;
    static constexpr uint8_t ESCAPE = 0x7D;
    static constexpr uint8_t ESCAPE_MASK = 0x20;

    void deframe(uint8_t byte) {
        if (byte == FLAG) {
            if (_in_frame && !_frame.empty()) {
                const RNS::Bytes data(_frame.data(), _frame.size());
#ifdef HOST_NODE_TELEMETRY
                if (_has_signal) { InterfaceImpl::handle_incoming(data, RNS::RadioSignal::LORA, _rssi, _snr); }
                else { InterfaceImpl::handle_incoming(data); }
#else
                InterfaceImpl::handle_incoming(data);
#endif
            }
            _frame.clear();
            _in_frame = true;
            _escape = false;
        } else if (_in_frame) {
            if (byte == ESCAPE) { _escape = true; }
            else {
                if (_escape) { byte ^= ESCAPE_MASK; _escape = false; }
                _frame.push_back(byte);
            }
        }
    }

    std::string _host;
    int _port;
    int _fd = -1;
    bool _has_signal = false;
    float _rssi = 0;
    float _snr = 0;
    bool _in_frame = false;
    bool _escape = false;
    std::vector<uint8_t> _frame;
};

#ifdef HOST_NODE_TELEMETRY
// What a board measures, made up: the same every time, so that a test knows
// what to expect. The counters of the two links are real, and so is the way
// back, which the responder sets (TelemetryResponder.h): the LAN side stands
// for LoRa, the backbone for the WAN.
static RNS::Interface telemetry_lan = {RNS::Type::NONE};
static RNS::Interface telemetry_wan = {RNS::Type::NONE};

static void collect_telemetry(Metrics::Sample& sample, Metrics::Battery& battery) {
    namespace No = Metrics::No;
    sample.set(No::Boots, 7);
    sample.set(No::UptimeSeconds, 4242);
    sample.set(No::BatteryMillivolts, 3987);
    sample.set(No::State, (1 << Metrics::Bit::LoraOnline) | (telemetry_wan ? 1 << Metrics::Bit::BackboneConnected : 0));
    sample.set(No::LoraNoiseFloorDbm, -112);
    sample.set(No::LoraLastSnrQuarterDb, -37);
    sample.set(No::LoraRxPackets, telemetry_lan.rx_packets());
    sample.set(No::LoraTxPackets, telemetry_lan.tx_packets());
    sample.set(No::LoraRxBytes, telemetry_lan.rx_bytes());
    sample.set(No::LoraTxBytes, telemetry_lan.tx_bytes());
    if (telemetry_wan) {
        sample.set(No::WanRxPackets, telemetry_wan.rx_packets());
        sample.set(No::WanTxPackets, telemetry_wan.tx_packets());
        sample.set(No::WanRxBytes, telemetry_wan.rx_bytes());
        sample.set(No::WanTxBytes, telemetry_wan.tx_bytes());
    }
    sample.set(No::FirewallBlocked, RNS::Transport::firewall_blocked_count());
    sample.set(No::Paths, (int64_t)RNS::Transport::get_destination_table().size());
    // What transport did is counted for real; the radio's counts are made up.
    const RNS::Transport::Activity& activity = RNS::Transport::activity();
    sample.set(No::AnnouncesReceived, activity.announces_received);
    sample.set(No::AnnouncesRebroadcast, activity.announces_rebroadcast);
    sample.set(No::AnnouncesKeptOffLora, activity.announces_kept_off);
    sample.set(No::AnnouncesStampRejected, activity.announces_stamp_rejected);
    sample.set(No::PathRequestsReceived, activity.path_requests_received);
    sample.set(No::PathRequestsAnswered, activity.path_requests_answered);
    sample.set(No::PathRequestsForwarded, activity.path_requests_forwarded);
    sample.set(No::PathsLearned, activity.paths_learned);
    sample.set(No::NextHopChanges, activity.next_hop_changes);
    sample.set(No::PacketsRelayed, activity.packets_relayed);
    sample.set(No::DuplicatesDropped, activity.duplicates_dropped);
    sample.set(No::LoraCrcErrors, 17);
    sample.set(No::LoraBusyWaits, 4);
    sample.set(No::TelemetryReplies, telemetry::replies());
    sample.set(No::TelemetryRejected, telemetry::rejected());
    sample.set(No::FirmwareRelease, 0x020001);   // 2.0.1, as the firmware sends it
    // An update coming in, as Telemetry.h tells of one.
    sample.set(No::UpdateBlocksStored, 120);
    sample.set(No::UpdateBlocks, 412);
    sample.set(No::UpdatePiecesStored, 5);
    battery = { true, 87, false };
    battery.temperature_known = true;
    battery.celsius = 31;
}

static uint8_t telemetry_side_of(const RNS::Interface& interface) {
    if (!interface) return 0;
    if (telemetry_wan && interface.get_hash() == telemetry_wan.get_hash()) return Metrics::Side::Wan;
    if (telemetry_lan && interface.get_hash() == telemetry_lan.get_hash()) return Metrics::Side::Lora;
    return 0;
}

// Addresses in hex with commas between; false when one is not an address.
static bool telemetry_settings(const std::string& list, telemetry::Settings& settings) {
    settings = {};
    settings.name = "Host node";
    size_t start = 0;
    while (start < list.size()) {
        size_t comma = list.find(',', start);
        if (comma == std::string::npos) { comma = list.size(); }
        RNS::Bytes address;
        address.assignHex(list.substr(start, comma - start).c_str());
        if (address.size() != LxmfLite::HASH_LENGTH || settings.requester_count >= telemetry::REQUESTERS) { return false; }
        memcpy(settings.requesters[settings.requester_count++], address.data(), LxmfLite::HASH_LENGTH);
        start = comma + 1;
    }
    return settings.requester_count > 0;
}
#endif

#ifdef HOST_NODE_UPDATE
// A board whose flash is files: two app slots, and beside them what a
// board keeps elsewhere. `boot` holds what otadata holds on a board: the slot
// running, whether it is on trial, and the slot to start next and whether on
// trial. A run of this program is one start of the board.
class HostBoard : public FwUpdate::Platform {
public:
    static const uint32_t SLOT = 256 * 1024;
    static const uint32_t STAGING = 64 * 1024;

    HostBoard(const std::string& directory, const std::string& board_name) : _directory(directory), _board(board_name) {
        for (int slot = 0; slot < 2; slot++) {
            if (access(slot_path(slot).c_str(), F_OK) != 0) {
                std::vector<uint8_t> blank(SLOT, 0xFF);
                write_whole(slot_path(slot), blank.data(), blank.size());
            }
        }
        // What the bootloader does.
        int running = 0, trial = 0, next = 0, next_trial = 0;
        FILE* file = fopen(path("boot").c_str(), "r");
        if (file) {
            if (fscanf(file, "%d %d %d %d", &running, &trial, &next, &next_trial) != 4) { running = trial = next = next_trial = 0; }
            fclose(file);
        }
        if (next != running) { running = next; trial = next_trial; }
        else if (trial) { running ^= 1; trial = 0; }      // restarted on trial, not confirmed: the old image
        _running = (uint8_t)running;
        _trial = trial != 0;
        write_boot(_running, false);
    }

    const char* board() override { return _board.c_str(); }
    uint32_t slot_size() override { return SLOT; }
    uint32_t staging_size() override { return STAGING; }
    bool slot_read(uint32_t offset, uint8_t* out, size_t length) override { return read_at(slot_path(_running ^ 1), offset, out, length); }
    bool slot_erase(uint32_t offset, size_t length) override {
        if (offset % 4096 != 0 || length % 4096 != 0 || offset > SLOT || length > SLOT - offset) { return false; }
        std::vector<uint8_t> blank(length, 0xFF);
        return write_at(slot_path(_running ^ 1), offset, blank.data(), length);
    }
    bool slot_write(uint32_t offset, const uint8_t* data, size_t length) override {
        if (offset > SLOT || length > SLOT - offset) { return false; }
        // As flash: a write clears bits and sets none.
        std::vector<uint8_t> now(length);
        if (!read_at(slot_path(_running ^ 1), offset, now.data(), length)) { return false; }
        for (size_t i = 0; i < length; i++) { now[i] &= data[i]; }
        return write_at(slot_path(_running ^ 1), offset, now.data(), length);
    }
    uint8_t running_slot() override { return _running; }
    uint32_t running_size() override {
        // The test says how long each slot's image is; a board reads it from the image's header.
        unsigned size = 0;
        FILE* file = fopen(path(_running ? "size1" : "size0").c_str(), "r");
        if (file) { if (fscanf(file, "%u", &size) != 1) { size = 0; } fclose(file); }
        return size;
    }
    bool running_read(uint32_t offset, uint8_t* out, size_t length) override { return read_at(slot_path(_running), offset, out, length); }
    bool on_trial() override { return _trial; }
    bool confirm() override { _trial = false; return write_boot(_running, false); }
    bool start_unused_slot() override { return write_boot(_running ^ 1, true); }
    void restart() override { printf("HOSTNODE restart\n"); fflush(stdout); exit(0); }
    void fall_back() override { write_boot(_running ^ 1, false); printf("HOSTNODE fallback\n"); fflush(stdout); exit(0); }
    bool load(FwUpdate::Saved& saved) override {
        FILE* file = fopen(path("saved").c_str(), "rb");
        if (!file) { return false; }
        const bool ok = fread(&saved, 1, sizeof(saved), file) == sizeof(saved);
        fclose(file);
        return ok;
    }
    bool save(const FwUpdate::Saved& saved) override { return write_whole(path("saved"), (const uint8_t*)&saved, sizeof(saved)); }
    uint16_t battery_mv() override { return read_battery(0); }
    bool charging() override { return read_battery(1) != 0; }
    uint32_t random32() override { return randombytes_random(); }

private:
    std::string path(const char* name) const { return _directory + "/" + name; }
    std::string slot_path(int slot) const { return path(slot ? "slot1" : "slot0"); }
    bool write_boot(int next, bool next_trial) {
        char text[32];
        const int length = snprintf(text, sizeof(text), "%d %d %d %d\n", _running, _trial ? 1 : 0, next, next_trial ? 1 : 0);
        return write_whole(path("boot"), (const uint8_t*)text, (size_t)length);
    }
    uint16_t read_battery(int which) const {
        unsigned values[2] = { 0, 0 };
        FILE* file = fopen(path("battery").c_str(), "r");
        if (file) { if (fscanf(file, "%u %u", &values[0], &values[1]) < 1) { values[0] = values[1] = 0; } fclose(file); }
        return (uint16_t)values[which];
    }
    static bool write_whole(const std::string& file_path, const uint8_t* data, size_t length) {
        FILE* file = fopen(file_path.c_str(), "wb");
        if (!file) { return false; }
        const bool ok = fwrite(data, 1, length, file) == length;
        return fclose(file) == 0 && ok;
    }
    static bool read_at(const std::string& file_path, uint32_t offset, uint8_t* out, size_t length) {
        if (offset > SLOT || length > SLOT - offset) { return false; }
        FILE* file = fopen(file_path.c_str(), "rb");
        if (!file) { return false; }
        const bool ok = fseek(file, (long)offset, SEEK_SET) == 0 && fread(out, 1, length, file) == length;
        fclose(file);
        return ok;
    }
    static bool write_at(const std::string& file_path, uint32_t offset, const uint8_t* data, size_t length) {
        FILE* file = fopen(file_path.c_str(), "r+b");
        if (!file) { return false; }
        const bool ok = fseek(file, (long)offset, SEEK_SET) == 0 && fwrite(data, 1, length, file) == length;
        return fclose(file) == 0 && ok;
    }

    std::string _directory;
    std::string _board;
    uint8_t     _running = 0;
    bool        _trial = false;
};

// The node's settings for its updaters (NodeSettings.h), in the same
// directory: `settings` holds the values that are stored, `settings_trial`
// the record of a change on trial. This board has no Ethernet.
class HostSettings : public NodeSettings::Store, public NodeSettings::Platform {
public:
    explicit HostSettings(const std::string& directory) : _directory(directory) {
        using namespace NodeSettings;
        for (size_t i = 0; i < SPEC_COUNT; i++) {
            const Spec& spec = SPECS[i];
            if (spec.id == ETHERNET_ENABLED) { continue; }
            std::vector<uint8_t>& value = _values[spec.id];
            switch (spec.type) {
                case Type::Flag:     value = { 0 }; break;
                case Type::Number8:  value = { (uint8_t)spec.low }; break;
                case Type::Number16: value = { (uint8_t)(spec.low >> 8), (uint8_t)spec.low }; break;
                case Type::Number32: {
                    const uint32_t n = spec.id == LORA_BANDWIDTH ? 125000 : spec.low;
                    value = { (uint8_t)(n >> 24), (uint8_t)(n >> 16), (uint8_t)(n >> 8), (uint8_t)n };
                    break;
                }
                case Type::Degrees:  value = { 0, 0, 0, 0 }; break;
                default: break;
            }
        }
        const char* name = "host node";
        _values[NODE_NAME].assign(name, name + strlen(name));
        const char* password = "old password";
        _values[WIFI_PASSWORD].assign(password, password + strlen(password));
        // What an earlier start stored.
        std::vector<uint8_t> stored = read_whole("settings");
        const uint8_t* at = stored.data();
        const uint8_t* end = at + stored.size();
        Value value;
        while (at < end && next_value(at, end, value)) {
            if (_values.count(value.id)) { _values[value.id].assign(value.bytes, value.bytes + value.length); }
        }
    }

    bool get(uint8_t id, uint8_t out[NodeSettings::VALUE_MAX], uint8_t& length) override {
        if (!_values.count(id)) { return false; }
        length = (uint8_t)_values[id].size();
        if (length > 0) { memcpy(out, _values[id].data(), length); }
        return true;
    }
    bool set(uint8_t id, const uint8_t* value, uint8_t length) override {
        if (!_values.count(id)) { return false; }
        _values[id].assign(value, value + length);
        return true;
    }
    bool commit() override {
        std::vector<uint8_t> out;
        for (const auto& [id, value] : _values) {
            out.push_back(id);
            out.push_back((uint8_t)value.size());
            out.insert(out.end(), value.begin(), value.end());
        }
        return write_whole("settings", out.data(), out.size());
    }

    size_t load(uint8_t* out, size_t capacity) override {
        const std::vector<uint8_t> record = read_whole("settings_trial");
        if (record.size() > capacity) { return 0; }
        if (!record.empty()) { memcpy(out, record.data(), record.size()); }
        return record.size();
    }
    bool save(const uint8_t* record, size_t length) override { return write_whole("settings_trial", record, length); }
    void restart() override { printf("HOSTNODE restart\n"); fflush(stdout); exit(0); }

    std::string text(uint8_t id) { return std::string(_values[id].begin(), _values[id].end()); }

private:
    std::vector<uint8_t> read_whole(const char* name) const {
        std::vector<uint8_t> out;
        FILE* file = fopen((_directory + "/" + name).c_str(), "rb");
        if (!file) { return out; }
        uint8_t buffer[1024];
        size_t n;
        while ((n = fread(buffer, 1, sizeof(buffer), file)) > 0) { out.insert(out.end(), buffer, buffer + n); }
        fclose(file);
        return out;
    }
    bool write_whole(const char* name, const uint8_t* data, size_t length) const {
        FILE* file = fopen((_directory + "/" + name).c_str(), "wb");
        if (!file) { return false; }
        const bool ok = fwrite(data, 1, length, file) == length;
        return fclose(file) == 0 && ok;
    }

    std::string _directory;
    std::map<uint8_t, std::vector<uint8_t>> _values;
};
static NodeSettings::Manager* host_settings_manager = nullptr;

static bool update_settings(const std::string& list, const std::string& key, fw_update::Settings& settings) {
    settings = {};
    settings.name = "Host node";
    size_t start = 0;
    while (start < list.size()) {
        size_t comma = list.find(',', start);
        if (comma == std::string::npos) { comma = list.size(); }
        RNS::Bytes address;
        address.assignHex(list.substr(start, comma - start).c_str());
        if (address.size() != LxmfLite::HASH_LENGTH || settings.updater_count >= fw_update::UPDATERS) { return false; }
        memcpy(settings.updaters[settings.updater_count++], address.data(), LxmfLite::HASH_LENGTH);
        start = comma + 1;
    }
    RNS::Bytes public_key;
    public_key.assignHex(key.c_str());
    if (public_key.size() != FwBundle::PUBLIC_KEY_LENGTH) { return false; }
    memcpy(settings.keys[0], public_key.data(), FwBundle::PUBLIC_KEY_LENGTH);
    return settings.updater_count > 0;
}
#endif

static bool host_and_port(const char* text, std::string& host, int& port) {
    const char* colon = strrchr(text, ':');
    if (!colon) { return false; }
    host.assign(text, colon - text);
    port = atoi(colon + 1);
    return port > 0;
}

static volatile sig_atomic_t stopping = 0;
static void stop(int) { stopping = 1; }

int main(int argc, char** argv) {
    std::string lan2_host;
    int lan2_port = 0;
    std::string lan_host, wan_host, telemetry_requesters, update_updaters, release_key, slots_dir, board_name = "host_node";
    int lan_port = 0, wan_port = 0;
    uint32_t radio_bitrate = 0;                 // > 0: the LAN side says of itself what LoRa says
    uint32_t telemetry_announce_interval = 0;   // 0: as a board, every two hours
    bool neighbours = false;
    float neighbours_rssi = 0, neighbours_snr = 0;
    for (int i = 1; i + 1 < argc; i += 2) {
        if (!strcmp(argv[i], "--lan")) { host_and_port(argv[i + 1], lan_host, lan_port); }
        else if (!strcmp(argv[i], "--wan")) { host_and_port(argv[i + 1], wan_host, wan_port); }
        else if (!strcmp(argv[i], "--lan2")) { host_and_port(argv[i + 1], lan2_host, lan2_port); }
        else if (!strcmp(argv[i], "--keep")) { keep_dir = argv[i + 1]; }
        else if (!strcmp(argv[i], "--radio")) { radio_bitrate = (uint32_t)atoi(argv[i + 1]); }
        else if (!strcmp(argv[i], "--telemetry")) { telemetry_requesters = argv[i + 1]; }
        else if (!strcmp(argv[i], "--announce-interval")) { telemetry_announce_interval = (uint32_t)atoi(argv[i + 1]); }
        else if (!strcmp(argv[i], "--neighbours")) { neighbours = sscanf(argv[i + 1], "%f,%f", &neighbours_rssi, &neighbours_snr) == 2; }
        else if (!strcmp(argv[i], "--update")) { update_updaters = argv[i + 1]; }
        else if (!strcmp(argv[i], "--release-key")) { release_key = argv[i + 1]; }
        else if (!strcmp(argv[i], "--slots")) { slots_dir = argv[i + 1]; }
        else if (!strcmp(argv[i], "--board")) { board_name = argv[i + 1]; }
    }
    if (!lan_port) {
        fprintf(stderr, "usage: host_node --lan HOST:PORT [--radio BITRATE] [--lan2 HOST:PORT] [--wan HOST:PORT] [--keep DIR]\n"
                        "                 [--telemetry ADDRESS[,ADDRESS...]] [--neighbours RSSI,SNR]\n"
                        "                 [--update ADDRESS[,ADDRESS] --release-key HEX --slots DIR [--board NAME]]\n");
        return 2;
    }
    setvbuf(stdout, nullptr, _IOLBF, 0);
    signal(SIGTERM, stop);
    signal(SIGINT, stop);
    signal(SIGPIPE, SIG_IGN);

    RNS::FileSystem filesystem = new HostFileSystem();
    RNS::Utilities::OS::register_filesystem(filesystem);
    RNS::loglevel(RNS::LOG_DEBUG);

    // As RNode_Firmware.ino does it: the LAN-side interface registered as
    // LoRa is, the backbone as a backbone slot is, then Reticulum started
    // with transport and the probe destination on.
    TcpLink* lan_link = new TcpLink("LanLink", lan_host, lan_port);
    if (radio_bitrate > 0) { lan_link->like_a_radio(radio_bitrate); }
    RNS::Interface lan = lan_link;
    lan.mode(RNS::Type::Interface::MODE_FULL);
    RNS::Transport::register_interface(lan);
    RNS::Transport::register_local_client_interface(lan);

    // A second LAN-side interface, registered as a board's own TCP server
    // is (RNode_Firmware.ino, "LocalTcpInterface"): where a host's rnsd
    // connects to a gateway.
    TcpLink* lan2_link = nullptr;
    RNS::Interface lan2 = {RNS::Type::NONE};
    if (lan2_port) {
        lan2_link = new TcpLink("LocalTcpInterface", lan2_host, lan2_port);
        lan2 = lan2_link;
        lan2.mode(RNS::Type::Interface::MODE_FULL);
        RNS::Transport::register_interface(lan2);
        RNS::Transport::register_local_client_interface(lan2);
    }
    TcpLink* wan_link = nullptr;
    RNS::Interface wan = {RNS::Type::NONE};
    if (wan_port) {
        wan_link = new TcpLink("BackboneLink", wan_host, wan_port);
        wan = wan_link;
        wan.mode(RNS::Type::Interface::MODE_FULL);
        wan.is_backbone(true);
        RNS::Transport::register_interface(wan);
    }

    // The firmware connects its TCP interfaces after Reticulum has started,
    // so the announce a board makes as it starts goes out on LoRa only. Here
    // both links stand in for the radio as well: connected first, so that
    // announce is heard on them.
    if (!lan_link->start() || (wan_link && !wan_link->start()) || (lan2_link && !lan2_link->start())) { return 1; }

#ifdef HOST_NODE_HAS_STAMPS
    if (!keep_dir.empty()) { RNS::Transport::set_stamp_store(load_stamp, save_stamp); }
#endif

    RNS::Reticulum reticulum = RNS::Reticulum();
    reticulum.transport_enabled(true);
    reticulum.probe_destination_enabled(true);
    reticulum.start();

    RNS::Bytes probe_hash = RNS::Destination::hash(RNS::Transport::identity(), "rnstransport", "probe");
    printf("HOSTNODE identity %s probe %s\n", RNS::Transport::identity().hash().toHex().c_str(), probe_hash.toHex().c_str());

#ifdef HOST_NODE_TELEMETRY
    if (!telemetry_requesters.empty()) {
        telemetry::Settings settings;
        if (!telemetry_settings(telemetry_requesters, settings)) {
            fprintf(stderr, "--telemetry takes up to %d LXMF addresses in hex, with commas between\n", telemetry::REQUESTERS);
            return 2;
        }
        settings.announce_interval_s = telemetry_announce_interval;
        settings.side_of = telemetry_side_of;
        settings.neighbours = neighbours;
        if (neighbours) { lan_link->signal(neighbours_rssi, neighbours_snr); }
        telemetry_lan = lan;
        telemetry_wan = wan;
        telemetry::begin(settings, collect_telemetry);
        printf("HOSTNODE telemetry %s\n", telemetry::address().toHex().c_str());
    }
#endif
#ifdef HOST_NODE_UPDATE
    if (!update_updaters.empty()) {
        fw_update::Settings settings;
        if (slots_dir.empty() || !update_settings(update_updaters, release_key, settings)) {
            fprintf(stderr, "--update takes up to %d LXMF addresses in hex, with --release-key (64 hex digits) and --slots DIR\n", fw_update::UPDATERS);
            return 2;
        }
        static HostBoard board(slots_dir, board_name);
        static HostSettings host_settings(slots_dir);
        static NodeSettings::Manager settings_manager;
        settings_manager.begin(host_settings, host_settings, (uint32_t)(RNS::Utilities::OS::ltime() / 1000));
        host_settings_manager = &settings_manager;
        fw_update::begin(settings, board, &settings_manager, &host_settings);
        printf("HOSTNODE update %s slot %d trial %d\n", lxmf_endpoint::address().toHex().c_str(), board.running_slot(), board.on_trial() ? 1 : 0);
        printf("HOSTNODE settings phase %d name %s\n", (int)settings_manager.phase(), host_settings.text(NodeSettings::NODE_NAME).c_str());
    }
#endif

    while (!stopping) {
        reticulum.loop();
#ifdef HOST_NODE_TELEMETRY
        telemetry::loop();
#endif
#ifdef HOST_NODE_UPDATE
        if (host_settings_manager != nullptr) { host_settings_manager->loop((uint32_t)(RNS::Utilities::OS::ltime() / 1000)); }
        fw_update::loop();
#endif
        usleep(200);
    }
    return 0;
}
