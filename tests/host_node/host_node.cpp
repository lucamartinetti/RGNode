// RTNode's transport on a host: lib/microReticulum, compiled as the V4
// firmware compiles it (FIREWALL_MODE), with TCP links where a board has its
// radio and its backbone. For checking what the node says to Python Reticulum
// without a board (tests/host_node/stamp_interop.py; CONTRACT_TESTS.md,
// "Network stamps, on a host").
//
//   host_node --lan HOST:PORT --wan HOST:PORT [--keep DIR]
//
// --lan connects a LAN-side interface, registered as LoRa and Bluetooth are;
// --wan a backbone interface. Both speak Reticulum's TCP framing (HDLC). With
// --keep the node keeps its identity and its announce stamps in DIR, as a
// board keeps them in flash; without it every run is a new node.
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
                InterfaceImpl::handle_incoming(RNS::Bytes(_frame.data(), _frame.size()));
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
    bool _in_frame = false;
    bool _escape = false;
    std::vector<uint8_t> _frame;
};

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
    std::string lan_host, wan_host;
    int lan_port = 0, wan_port = 0;
    for (int i = 1; i + 1 < argc; i += 2) {
        if (!strcmp(argv[i], "--lan")) { host_and_port(argv[i + 1], lan_host, lan_port); }
        else if (!strcmp(argv[i], "--wan")) { host_and_port(argv[i + 1], wan_host, wan_port); }
        else if (!strcmp(argv[i], "--keep")) { keep_dir = argv[i + 1]; }
    }
    if (!lan_port || !wan_port) {
        fprintf(stderr, "usage: host_node --lan HOST:PORT --wan HOST:PORT [--keep DIR]\n");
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
    RNS::Interface lan = lan_link;
    lan.mode(RNS::Type::Interface::MODE_FULL);
    RNS::Transport::register_interface(lan);
    RNS::Transport::register_local_client_interface(lan);

    TcpLink* wan_link = new TcpLink("BackboneLink", wan_host, wan_port);
    RNS::Interface wan = wan_link;
    wan.mode(RNS::Type::Interface::MODE_FULL);
    wan.is_backbone(true);
    RNS::Transport::register_interface(wan);

    // The firmware connects its TCP interfaces after Reticulum has started,
    // so the announce a board makes as it starts goes out on LoRa only. Here
    // both links stand in for the radio as well: connected first, so that
    // announce is heard on them.
    if (!lan_link->start() || !wan_link->start()) { return 1; }

#ifdef HOST_NODE_HAS_STAMPS
    if (!keep_dir.empty()) { RNS::Transport::set_stamp_store(load_stamp, save_stamp); }
#endif

    RNS::Reticulum reticulum = RNS::Reticulum();
    reticulum.transport_enabled(true);
    reticulum.probe_destination_enabled(true);
    reticulum.start();

    RNS::Bytes probe_hash = RNS::Destination::hash(RNS::Transport::identity(), "rnstransport", "probe");
    printf("HOSTNODE identity %s probe %s\n", RNS::Transport::identity().hash().toHex().c_str(), probe_hash.toHex().c_str());

    while (!stopping) {
        reticulum.loop();
        usleep(200);
    }
    return 0;
}
