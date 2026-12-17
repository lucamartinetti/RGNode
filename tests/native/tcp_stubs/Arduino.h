// Stand-ins for what TcpInterface.h takes from the board and from Reticulum,
// so that test_tcp_backbone.cpp runs the real file on a host. Time, DNS, the
// far end of the connection and NVS are the variables in namespace board.
// The other headers in this directory only include this one.
#pragma once

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <string>
#include <vector>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

namespace board {
inline uint64_t uptime_ms = 0;
inline uint64_t time_offset = 0;       // what Reticulum restores at boot
inline uint32_t dns_ip = 0;            // the answer; 0: not found
inline int      lookups = 0;
inline bool     accepts = true;        // the far end takes connections
inline bool     open = true;           // and keeps them
inline std::vector<uint32_t> connects; // the address of each attempt
inline bool     incoming = false;      // a client waits at the server
inline std::map<std::string, std::vector<uint8_t>> nvs;
inline int      nvs_writes = 0;
}

// ── Arduino ──
inline uint32_t millis() { return (uint32_t)board::uptime_ms; }
inline uint32_t micros() { return (uint32_t)(board::uptime_ms * 1000); }
inline void yield() {}
typedef std::string String;
struct SerialStub { void println(const char*) {} };
inline SerialStub Serial;
struct EspStub { uint32_t getFreeHeap() { return 100000; } };
inline EspStub ESP;

// ── FreeRTOS: a task runs to its end at once ──
#define pdPASS 1
#define tskIDLE_PRIORITY 0
inline int xTaskCreate(void (*task)(void*), const char*, int, void* arg, int, void*) { task(arg); return pdPASS; }
inline void vTaskDelete(void*) {}

// ── WiFi ──
#define WL_CONNECTED 3
struct WiFiStub { int status() { return WL_CONNECTED; } };
inline WiFiStub WiFi;
struct IPAddress {
    uint32_t value;
    IPAddress(uint32_t v = 0) : value(v) {}
    String toString() const { return std::to_string(value); }
};
class WiFiClient {
public:
    WiFiClient() {}
    explicit WiFiClient(int fd) : _fd(fd) {}
    int fd() const { return _fd; }
    void stop() { _fd = -1; }
    void setNoDelay(bool) {}
    void setTimeout(int) {}
    bool connected() const { return _fd >= 0 && board::open; }
    int available() { return 0; }
    int read() { return -1; }
    IPAddress remoteIP() const { return IPAddress(); }
    explicit operator bool() const { return _fd >= 0; }
private:
    int _fd = -1;
};
class WiFiServer {
public:
    WiFiServer(int, int) {}
    void begin() {}
    void setNoDelay(bool) {}
    void end() {}
    WiFiClient available() {
        if (!board::incoming) return WiFiClient();
        board::incoming = false;
        return WiFiClient(6);
    }
};

// ── lwIP (macros on the board too) ──
inline int stub_socket(int, int, int) { return 5; }
inline int stub_connect(int, const sockaddr* to, socklen_t) {
    board::connects.push_back(((const sockaddr_in*)to)->sin_addr.s_addr);
    if (board::accepts) return 0;
    errno = ECONNREFUSED;
    return -1;
}
inline int stub_close(int) { return 0; }
inline int stub_fcntl(int, int, int) { return 0; }
inline int stub_select(int, fd_set*, fd_set*, fd_set*, timeval*) { return 1; }
inline int stub_setsockopt(int, int, int, const void*, socklen_t) { return 0; }
inline int stub_getsockopt(int, int, int, void* value, socklen_t*) { *(int*)value = 0; return 0; }
inline ssize_t stub_send(int, const void*, size_t length, int) { return (ssize_t)length; }
inline int stub_getaddrinfo(const char*, const char*, const addrinfo*, addrinfo** found) {
    static sockaddr_in address;
    static addrinfo info;
    board::lookups++;
    address.sin_addr.s_addr = board::dns_ip;
    info.ai_addr = (sockaddr*)&address;
    *found = &info;
    return board::dns_ip ? 0 : 1;
}
inline void stub_freeaddrinfo(addrinfo*) {}
#define socket       stub_socket
#define connect      stub_connect
#define close        stub_close
#define fcntl        stub_fcntl
#define select       stub_select
#define setsockopt   stub_setsockopt
#define getsockopt   stub_getsockopt
#define send         stub_send
#define getaddrinfo  stub_getaddrinfo
#define freeaddrinfo stub_freeaddrinfo
#ifndef TCP_KEEPIDLE   // macOS names it TCP_KEEPALIVE
#define TCP_KEEPIDLE 4
#endif

// ── NVS ──
typedef int esp_err_t;
typedef int nvs_handle_t;
enum { ESP_OK = 0, ESP_ERR_NVS_NOT_FOUND = 1, NVS_READONLY = 0, NVS_READWRITE = 1 };
inline esp_err_t nvs_flash_init() { return ESP_OK; }
inline esp_err_t nvs_open(const char*, int, nvs_handle_t* handle) { *handle = 1; return ESP_OK; }
inline void nvs_close(nvs_handle_t) {}
inline esp_err_t nvs_commit(nvs_handle_t) { return ESP_OK; }
inline esp_err_t nvs_find_key(nvs_handle_t, const char*, void*) { return ESP_ERR_NVS_NOT_FOUND; }
inline esp_err_t nvs_set_blob(nvs_handle_t, const char* key, const void* value, size_t length) {
    const uint8_t* bytes = (const uint8_t*)value;
    board::nvs[key].assign(bytes, bytes + length);
    board::nvs_writes++;
    return ESP_OK;
}
inline esp_err_t nvs_get_blob(nvs_handle_t, const char* key, void* out, size_t* length) {
    const auto found = board::nvs.find(key);
    if (found == board::nvs.end()) return ESP_ERR_NVS_NOT_FOUND;
    if (out) memcpy(out, found->second.data(), found->second.size());
    *length = found->second.size();
    return ESP_OK;
}
template <class T> esp_err_t nvs_get_number(nvs_handle_t, const char*, T*) { return ESP_ERR_NVS_NOT_FOUND; }
template <class T> esp_err_t nvs_set_number(nvs_handle_t, const char*, T) { return ESP_OK; }
#define nvs_get_u8  nvs_get_number<uint8_t>
#define nvs_get_u16 nvs_get_number<uint16_t>
#define nvs_get_u32 nvs_get_number<uint32_t>
#define nvs_set_u8  nvs_set_number<uint8_t>
#define nvs_set_u16 nvs_set_number<uint16_t>
#define nvs_set_u32 nvs_set_number<uint32_t>

// ── Reticulum ──
#define TRACEF(...) do {} while (0)
namespace RNS {
namespace Utilities {
struct OS { static uint64_t ltime() { return board::time_offset + board::uptime_ms; } };
}
class Bytes {
public:
    Bytes() {}
    Bytes(const uint8_t* data, size_t size) : _bytes(data, data + size) {}
    const uint8_t* data() const { return _bytes.data(); }
    size_t size() const { return _bytes.size(); }
    void clear() { _bytes.clear(); }
    bool operator==(const Bytes& other) const { return _bytes == other._bytes; }
private:
    std::vector<uint8_t> _bytes;
};
inline uint64_t ingress_clock() { return board::uptime_ms; }
struct IngressGate { explicit IngressGate(uint64_t) {} };
class InterfaceImpl {
public:
    explicit InterfaceImpl(const char* name) : _name(name) {}
    virtual ~InterfaceImpl() {}
protected:
    virtual void send_outgoing(const Bytes&) = 0;
    virtual void handle_incoming(const Bytes&) {}
    void handle_outgoing(const Bytes&) {}
    virtual IngressGate& ingress_source(int& client) { client = -1; return _ingress; }
    virtual void for_each_ingress(const std::function<void(IngressGate&, int)>&) {}
    std::string _name;
    bool _IN = false, _OUT = false, _FIXED_MTU = false, _wants_tunnel = false;
    uint16_t _HW_MTU = 0;
    uint32_t _bitrate = 0;
    float _announce_cap = 0;
    Bytes _remote_transport;
    std::string _remote_implementation, _remote_version;
    IngressGate _ingress{0};
};
}
