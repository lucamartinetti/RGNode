// Copyright (C) 2026, Firewall Mode Extension
// Based on microReticulum_Firmware by Mark Qvist
//
// TcpInterface — An RNS InterfaceImpl that bridges a WiFi TCP
// connection as an RNS transport interface. Used for both the
// backbone (BackboneInterface) and local AP (LocalTcpInterface).
//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.

#ifndef TCP_INTERFACE_H
#define TCP_INTERFACE_H

#ifdef HAS_RNS
#ifdef FIREWALL_MODE

#include <WiFi.h>
#include "EthernetUsb.h"
#include <lwip/sockets.h>   // SO_LINGER — force RST to free lwIP PCBs immediately
#include <netinet/tcp.h>    // TCP_KEEPIDLE / TCP_KEEPINTVL / TCP_KEEPCNT
#include <errno.h>
#include <fcntl.h>
#include <lwip/netdb.h>     // getaddrinfo, in the lookup task
#include <atomic>
#include <new>
#include <Interface.h>
#include <Transport.h>
#include <Bytes.h>
#include "ResourceMonitor.h"
#include <Utilities/OS.h>
#include "BackboneSessions.h"

// ─── TCP Interface Configuration ─────────────────────────────────────────────
#define TCP_IF_DEFAULT_PORT      4242
#ifdef FIREWALL_MODE
#define TCP_IF_MAX_CLIENTS       8
#else
#define TCP_IF_MAX_CLIENTS       4
#endif
#define TCP_IF_HW_MTU            1064
#define TCP_IF_CONNECT_TIMEOUT   6000    // ms
#define TCP_IF_RESOLVE_TIMEOUT   15000   // ms — a DNS lookup given up on (its task still ends by itself)
#define TCP_IF_WRITE_TIMEOUT     2000    // ms — short to avoid WDT
#define TCP_IF_READ_TIMEOUT      120000  // ms — 2 minutes (backbone can go quiet)
#define TCP_IF_RECONNECT_MIN     30000   // ms — initial reconnect interval (30s, was 10s)
#define TCP_IF_RECONNECT_MAX     600000  // ms — max backoff (10 minutes, was 2 min)
#define TCP_IF_KEEPALIVE_INTERVAL 30000  // ms — send empty HDLC frames to keep link alive
#define TCP_IF_STALL_MS          30000   // ms — a peer that takes no data this long is dropped
#define TCP_IF_POLL_INTERVAL     10      // ms
// Frames delivered per client per loop() pass. A busy connection (a backbone
// relaying a flood) otherwise had its whole burst processed in one pass -
// up to 360 ms on the bench, ~210 ms with the budget - while LoRa,
// Bluetooth and the other TCP clients waited. What is left waits in the
// socket for the next pass, and TCP flow control holds the sender back if
// the node falls behind. (A single accepted announce still costs ~100 ms.)
#define TCP_IF_FRAMES_PER_PASS   4

// HDLC-like framing for TCP (matches Reticulum-rust tcp_interface)
#define HDLC_FLAG  0x7E
#define HDLC_ESC   0x7D
#define HDLC_ESC_MASK 0x20

#define KISS_FEND      0xC0
#define KISS_FESC      0xDB
#define KISS_TFEND     0xDC
#define KISS_TFESC     0xDD
#define KISS_CMD_DATA  0x00

enum TcpFraming {
    TCP_FRAMING_AUTO = 0,
    TCP_FRAMING_HDLC,
    TCP_FRAMING_KISS,
};

// ─── TCP Interface Mode ──────────────────────────────────────────────────────
enum TcpIfMode {
    TCP_IF_MODE_SERVER = 0,  // Listen for incoming connections (from backbone rnsd)
    TCP_IF_MODE_CLIENT = 1,  // Connect out to a backbone rnsd TCP server
};

// ─── Client connection state ─────────────────────────────────────────────────
struct TcpClient {
    WiFiClient client;
    uint32_t   last_activity;
    bool       active;
    TcpFraming framing;
    bool       in_frame;
    bool       escape;
    bool       truncated;
    uint8_t    kiss_command;
    uint8_t    rxbuf[TCP_IF_HW_MTU];
    uint16_t   rxlen;
    uint32_t   frames_in;            // delivered frames, for the per-pass budget
    uint32_t   no_room_since;        // millis() its socket first had no room; 0: it has room
    uint32_t   frames_dropped;       // frames dropped for want of room, since connected
    RNS::IngressGate ingress{RNS::ingress_clock()};  // server mode: this client's ingress control
};

// ─── TcpInterface Class ─────────────────────────────────────────────────────
// ─── A backbone's DNS lookup, off the main loop ───────────────────────────────
// getaddrinfo() blocks for as long as the resolver takes (seconds when DNS is
// slow or down), so it runs in a short-lived task. The interface and the task
// share the job; whichever lets go of it last frees it.
struct TcpResolveJob {
    char                 host[64];
    std::atomic<int>     owners{2};
    std::atomic<bool>    done{false};
    std::atomic<uint32_t> ip{0};          // IPv4, network order; 0: not found

    static void release(TcpResolveJob* job) {
        if (job && --job->owners == 0) delete job;
    }
    static void task(void* arg) {
        TcpResolveJob* job = (TcpResolveJob*)arg;
        struct addrinfo hints;
        memset(&hints, 0, sizeof(hints));
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_STREAM;
        struct addrinfo* found = nullptr;
        if (getaddrinfo(job->host, nullptr, &hints, &found) == 0 && found) {
            job->ip = ((struct sockaddr_in*)found->ai_addr)->sin_addr.s_addr;
            freeaddrinfo(found);
        }
        job->done = true;
        release(job);
        vTaskDelete(nullptr);
    }
};

class TcpInterface : public RNS::InterfaceImpl {
public:
    TcpInterface(TcpIfMode mode, uint16_t port = TCP_IF_DEFAULT_PORT,
                 const char* target_host = nullptr, uint16_t target_port = 0,
                 const char* name = "BackboneInterface")
        : RNS::InterfaceImpl(name),
          _mode(mode),
          _port(port),
          _target_port(target_port),
          _server(nullptr),
          _num_clients(0),
          _last_keepalive(0),
          _reconnect(TCP_IF_RECONNECT_MIN, TCP_IF_RECONNECT_MAX),
          _read_timeout(TCP_IF_READ_TIMEOUT),
          _resolved_ip(0),
          _started(false)
    {
        _IN = true;
        _OUT = true;
        _HW_MTU = TCP_IF_HW_MTU;
        // v1.0.12: Tell Transport this interface has a known fixed MTU,
        // enabling link MTU clamping when forwarding LINKREQUEST packets.
        _FIXED_MTU = true;
        // TCP links are effectively 10 Mbps+. Setting a realistic
        // bitrate lets Transport prefer TCP paths over LoRa when
        // both exist for the same destination.
        // announce_cap = 2% keeps backbone announce flooding in check.
        _bitrate = 10000000;
        _announce_cap = 2.0;
        if (target_host != nullptr) {
            strncpy(_target_host, target_host, sizeof(_target_host) - 1);
            _target_host[sizeof(_target_host) - 1] = '\0';
        } else {
            _target_host[0] = '\0';
        }
        for (int i = 0; i < TCP_IF_MAX_CLIENTS; i++) {
            _clients[i].active = false;
            _clients[i].framing = TCP_FRAMING_AUTO;
            _clients[i].in_frame = false;
            _clients[i].escape = false;
            _clients[i].truncated = false;
            _clients[i].kiss_command = 0xFF;
            _clients[i].rxlen = 0;
            _clients[i].last_activity = 0;
            _clients[i].no_room_since = 0;
            _clients[i].frames_dropped = 0;
        }
    }

    virtual ~TcpInterface() {
        stop();
    }

    // ─── Lifecycle ───────────────────────────────────────────────────────────
    bool start() {
        if (_started) return true;

        if (_mode == TCP_IF_MODE_SERVER) {
            _server = new WiFiServer(_port, TCP_IF_MAX_CLIENTS);
            _server->begin();
            _server->setNoDelay(true);
            ethernet_usb::logf("[TcpIF] Server listening on port %d\r\n", _port);
            _started = true;
        } else {
            // Client mode — try initial connection
            _started = true;
            _connect_client();
        }
        return _started;
    }

    void stop() {
        // An outbound attempt in progress is dropped.
        if (_connect_fd >= 0) { ::close(_connect_fd); _connect_fd = -1; }
        if (_resolve_job) { TcpResolveJob::release(_resolve_job); _resolve_job = nullptr; }
        _connect_step = ConnectStep::Idle;
        for (int i = 0; i < TCP_IF_MAX_CLIENTS; i++) {
            if (_clients[i].active) _cleanup_client(i, "stopped");
        }
        if (_server) {
            _server->end();
            delete _server;
            _server = nullptr;
        }
        _started = false;
        _num_clients = 0;
    }

    // ─── Main loop — call from Arduino loop() ────────────────────────────────
    void loop() {
        if (!_started) return;

        // Accept new connections in server mode
        if (_mode == TCP_IF_MODE_SERVER && _server) {
            WiFiClient newClient = _server->available();
            if (newClient) {
                _accept_client(newClient);
            }
        }

        // Client mode reconnection (with network check + exponential backoff).
        // An attempt in progress (lookup, connect) moves on a step each pass.
        if (_mode == TCP_IF_MODE_CLIENT && _num_clients == 0) {
            uint32_t now = millis();
            if (_connect_step != ConnectStep::Idle) {
                _connect_continue();
            } else if (_reconnect.due(now)) {
                if (WiFi.status() == WL_CONNECTED || ethernet_usb::has_address()) {
                    _connect_client();
                } else {
                    // No network (WiFi, or the USB Ethernet cable) — skip TCP attempt, just update timer
                    _reconnect.restart_wait(now);
                }
            }
        }

        // A connection this old is not a short session, even if the node
        // restarts before it ends.
        if (_unsettled && RNS::Utilities::OS::ltime() - _connected_at >= backbone::stable_ms) _settle();

        // Send keepalive (empty HDLC frames) to detect dead connections quickly.
        // Checking the write result catches half-open connections (remote host
        // disappeared without sending FIN) without waiting for the read timeout.
        if (_num_clients > 0) {
            uint32_t now = millis();
            if (now - _last_keepalive >= TCP_IF_KEEPALIVE_INTERVAL) {
                _last_keepalive = now;
                for (int i = 0; i < TCP_IF_MAX_CLIENTS; i++) {
                    if (_clients[i].active && _clients[i].client.connected()) {
                        if (_clients[i].framing == TCP_FRAMING_AUTO) continue;
                        uint8_t delimiter = _clients[i].framing == TCP_FRAMING_KISS ? KISS_FEND : HDLC_FLAG;
                        uint8_t keepalive[] = { delimiter, delimiter };
                        if (_send_frame(i, keepalive, 2) == SEND_FAILED) {
                            _cleanup_client(i, "keepalive write failed");
                        }
                    }
                }
            }
        }

        // Process incoming data from all active clients
        for (int i = 0; i < TCP_IF_MAX_CLIENTS; i++) {
            if (!_clients[i].active) continue;

            if (!_clients[i].client.connected()) {
                _cleanup_client(i, "disconnected");
                continue;
            }

            // Check read timeout (0 = disabled)
            if (_read_timeout > 0 &&
                _clients[i].last_activity > 0 &&
                (millis() - _clients[i].last_activity) > _read_timeout) {
                _cleanup_client(i, "read timeout");
                continue;
            }

            // Read available bytes and deframe, up to the per-pass budget
            const uint32_t budget_end = _clients[i].frames_in + TCP_IF_FRAMES_PER_PASS;
            while (_clients[i].frames_in != budget_end && _clients[i].client.available()) {
                uint8_t byte = _clients[i].client.read();
                _clients[i].last_activity = millis();
                _hdlc_deframe(i, byte);
            }
        }
    }

    // ─── Stats ───────────────────────────────────────────────────────────────
    int  clientCount() const { return _num_clients; }
    bool isStarted()   const { return _started; }
    bool isConnected() const { return _num_clients > 0; }
    void setReadTimeout(uint32_t timeout_ms) { _read_timeout = timeout_ms; }

protected:
    // ─── RNS InterfaceImpl: outgoing packet from RNS Transport ───────────────
    virtual void send_outgoing(const RNS::Bytes& data) override {
        if (!_started || _num_clients == 0) return;

        // Frame the data. Use a static buffer (BSS, not stack) to avoid
        // "Stack canary watchpoint" crashes in deep call chains.  The frame can
        // be up to 2x the input size (every byte escaped) + 2 FLAG delimiters.
        // Single-threaded context (loopTask) so static is safe across all
        // TcpInterface instances.
        const size_t frame_cap = TCP_IF_HW_MTU * 2 + 4;
        static uint8_t frame_buf[frame_cap];
        uint16_t flen = 0;

        // Suppress only a byte-for-byte echo to the source client. Distinct
        // packets generated synchronously in response (path announces, proofs,
        // etc.) must be returned on that same connection.
        for (int i = 0; i < TCP_IF_MAX_CLIENTS; i++) {
            if (i == _last_rx_client_idx && data == _last_rx_data) {
                continue;
            }
            if (_clients[i].active && _clients[i].client.connected()) {
                TcpFraming framing = _clients[i].framing;
                if (framing == TCP_FRAMING_AUTO) continue;

                flen = 0;
                uint8_t delimiter = framing == TCP_FRAMING_KISS ? KISS_FEND : HDLC_FLAG;
                frame_buf[flen++] = delimiter;
                if (framing == TCP_FRAMING_KISS) frame_buf[flen++] = KISS_CMD_DATA;
                for (size_t offset = 0; offset < data.size(); offset++) {
                    uint8_t byte = data.data()[offset];
                    if (framing == TCP_FRAMING_KISS && (byte == KISS_FEND || byte == KISS_FESC)) {
                        frame_buf[flen++] = KISS_FESC;
                        frame_buf[flen++] = byte == KISS_FEND ? KISS_TFEND : KISS_TFESC;
                    } else if (framing == TCP_FRAMING_HDLC && (byte == HDLC_FLAG || byte == HDLC_ESC)) {
                        frame_buf[flen++] = HDLC_ESC;
                        frame_buf[flen++] = byte ^ HDLC_ESC_MASK;
                    } else {
                        frame_buf[flen++] = byte;
                    }
                    if (flen >= frame_cap - 4) break;
                }
                frame_buf[flen++] = delimiter;
                if (_send_frame(i, frame_buf, flen) == SEND_FAILED) {
                    _cleanup_client(i, "write failed");
                }
            }
        }
        yield(); // feed WDT between TCP writes and RNS processing

        // Post-send housekeeping
        InterfaceImpl::handle_outgoing(data);
    }

    // ─── RNS InterfaceImpl: incoming packet to RNS Transport ─────────────────
    virtual void handle_incoming(const RNS::Bytes& data) override {
        TRACEF("TcpInterface.handle_incoming: (%u bytes)", data.size());
        res::Timed res_rx(res::RX);
        InterfaceImpl::handle_incoming(data);
    }

private:
    // ─── Cleanup a client slot, freeing all lwIP resources ───────────────────
    // Sends a whole frame without waiting. WiFiClient::write() waited up to
    // 10 x 1 s for room when a peer had stopped reading, and held the main
    // loop (LoRa, Bluetooth, the task watchdog) that long for every frame to
    // every such peer. Now a socket without room drops the frame (Reticulum
    // copes with a lost packet), and a peer that has had no room for
    // TCP_IF_STALL_MS is dropped. lwIP calls a socket writable only with at
    // least TCP_SNDLOWAT free (about 2.8 KB), more than the largest frame, so
    // a frame goes whole or not at all.
    enum SendResult { SEND_OK, SEND_NO_ROOM, SEND_FAILED };
    SendResult _send_frame(int i, const uint8_t* buf, size_t len) {
        res::Timed res_tcp(res::TCP);
        TcpClient& c = _clients[i];
        int fd = c.client.fd();
        if (fd < 0) return SEND_FAILED;
        fd_set writable;
        FD_ZERO(&writable);
        FD_SET(fd, &writable);
        timeval now_please = {0, 0};
        int ready = select(fd + 1, NULL, &writable, NULL, &now_please);
        if (ready < 0) return SEND_FAILED;
        ssize_t sent = -1;
        if (ready > 0 && FD_ISSET(fd, &writable)) {
            sent = send(fd, buf, len, MSG_DONTWAIT);
            if (sent < 0 && errno != EAGAIN && errno != EWOULDBLOCK) return SEND_FAILED;
        }
        if (sent > 0) {
            c.no_room_since = 0;
            return SEND_OK;
        }
        c.frames_dropped++;
        uint32_t now = millis();
        if (c.no_room_since == 0) {
            c.no_room_since = now ? now : 1;
        } else if (now - c.no_room_since >= TCP_IF_STALL_MS) {
            ethernet_usb::logf("[TcpIF] %s client %d took no data for %lu s (%lu frames dropped)\r\n",
                               _name.c_str(), i, (unsigned long)((now - c.no_room_since) / 1000),
                               (unsigned long)c.frames_dropped);
            return SEND_FAILED;
        }
        return SEND_NO_ROOM;
    }

    void _cleanup_client(int idx, const char* reason) {
        TcpClient& c = _clients[idx];
        if (!c.active) return;

        if (_mode == TCP_IF_MODE_CLIENT) {
            const uint64_t now = RNS::Utilities::OS::ltime();
            if (backbone::ended_early(_reconnect, now - _connected_at, millis())) {
                const uint32_t count = backbone::history.record(_resolved_ip, now);
                if (!backbone::history.save()) {
                    ethernet_usb::log_line("[TcpIF] Cannot save short sessions to NVS");
                }
                const bool paused = backbone::history.paused_until(_resolved_ip, now) != 0;
                ethernet_usb::logf("[TcpIF] %s: %u short sessions, %s in %lus\r\n",
                                   _target_host, (unsigned)count,
                                   paused ? "address paused, next lookup" : "retry",
                                   (unsigned long)(_reconnect.interval_ms / 1000));
            }
            _settle();  // after the save: a restart in between must not lose it
        }

        uint32_t heap_before = ESP.getFreeHeap();

        // Set SO_LINGER with timeout 0: forces RST instead of FIN,
        // which skips TIME_WAIT and immediately frees the lwIP PCB
        // and all associated TCP send/receive buffers (~2-4 KB each).
        int fd = c.client.fd();
        if (fd >= 0) {
            struct linger lin;
            lin.l_onoff = 1;
            lin.l_linger = 0;
            setsockopt(fd, SOL_SOCKET, SO_LINGER, &lin, sizeof(lin));
        }

        c.client.stop();
        c.client = WiFiClient();  // Release any residual shared_ptr state
        c.active = false;
        c.framing = TCP_FRAMING_AUTO;
        c.in_frame = false;
        c.escape = false;
        c.truncated = false;
        c.kiss_command = 0xFF;
        c.rxlen = 0;
        c.ingress = RNS::IngressGate(RNS::ingress_clock());  // its held announces go with it
        _num_clients--;

        uint32_t heap_after = ESP.getFreeHeap();
        ethernet_usb::logf("[TcpIF] Client %d %s (heap: %u -> %u, delta: %+d)\r\n",
                           idx, reason, (unsigned)heap_before, (unsigned)heap_after,
                           (int)(heap_after - heap_before));
    }

    // The current connection no longer counts as cut short by a restart.
    void _settle() {
        if (!_unsettled) return;
        backbone::unsettled.remove(_resolved_ip);
        _unsettled = false;
    }

    // Ingress control (RETICULUM_BEHAVIOUR.md §1): each client is its own
    // source, so one flooding client does not get every other client's
    // announces held. Server mode keeps a gate per client slot; client mode
    // (one connection) uses the interface's own.
    virtual RNS::IngressGate& ingress_source(int& client) override {
        if (_mode == TCP_IF_MODE_SERVER && _last_rx_client_idx >= 0 && _last_rx_client_idx < TCP_IF_MAX_CLIENTS) {
            client = _last_rx_client_idx;
            return _clients[_last_rx_client_idx].ingress;
        }
        client = -1;
        return _ingress;
    }

    virtual void for_each_ingress(const std::function<void(RNS::IngressGate&, int client)>& visit) override {
        visit(_ingress, -1);
        if (_mode != TCP_IF_MODE_SERVER) return;
        for (int i = 0; i < TCP_IF_MAX_CLIENTS; i++) {
            if (_clients[i].active) visit(_clients[i].ingress, i);
        }
    }

    void _deliver_frame(int idx) {
        TcpClient& c = _clients[idx];
        c.frames_in++;
        RNS::Bytes data(c.rxbuf, c.rxlen);
        _last_rx_client_idx = idx;
        _last_rx_data = data;
        handle_incoming(data);
        _last_rx_data.clear();
        _last_rx_client_idx = -1;
    }

    // ─── HDLC/KISS byte-level deframing ─────────────────────────────────────
    void _hdlc_deframe(int idx, uint8_t byte) {
        TcpClient& c = _clients[idx];

        if (c.framing == TCP_FRAMING_AUTO) {
            if (byte == HDLC_FLAG) {
                c.framing = TCP_FRAMING_HDLC;
                ethernet_usb::logf("[TcpIF] Client %d framing: HDLC\r\n", idx);
            } else if (byte == KISS_FEND) {
                c.framing = TCP_FRAMING_KISS;
                ethernet_usb::logf("[TcpIF] Client %d framing: KISS\r\n", idx);
            } else {
                return;
            }
            c.in_frame = true;
            c.escape = false;
            c.truncated = false;
            c.kiss_command = 0xFF;
            c.rxlen = 0;
            return;
        }

        if (c.framing == TCP_FRAMING_KISS) {
            if (byte == KISS_FEND) {
                if (c.in_frame && c.kiss_command == KISS_CMD_DATA && c.rxlen > 0 && !c.truncated) {
                    _deliver_frame(idx);
                } else if (c.truncated) {
                    ethernet_usb::logf("[TcpIF] DROPPED oversized KISS frame from client %d (>%d bytes)\r\n",
                                       idx, TCP_IF_HW_MTU);
                }
                c.in_frame = true;
                c.escape = false;
                c.truncated = false;
                c.kiss_command = 0xFF;
                c.rxlen = 0;
                return;
            }
            if (!c.in_frame) return;
            if (c.kiss_command == 0xFF) {
                c.kiss_command = byte & 0x0F;
                return;
            }
            if (c.kiss_command != KISS_CMD_DATA) return;
            if (c.escape) {
                if (byte == KISS_TFEND) byte = KISS_FEND;
                else if (byte == KISS_TFESC) byte = KISS_FESC;
                c.escape = false;
            } else if (byte == KISS_FESC) {
                c.escape = true;
                return;
            }
            if (c.rxlen < TCP_IF_HW_MTU) c.rxbuf[c.rxlen++] = byte;
            else c.truncated = true;
            return;
        }

        if (byte == HDLC_FLAG) {
            if (c.in_frame && c.rxlen > 0) {
                // v1.0.12: If the frame exceeded the buffer, drop it entirely
                // instead of delivering a truncated/corrupt packet to Transport.
                if (c.truncated) {
                    ethernet_usb::logf("[TcpIF] DROPPED oversized frame from client %d (>%d bytes, buffered %u)\r\n",
                                       idx, TCP_IF_HW_MTU, c.rxlen);
                    c.truncated = false;
                    c.rxlen = 0;
                } else {
                    // End of frame — deliver to RNS
                    // v1.0.10: Set _last_rx_client_idx so send_outgoing() can
                    // skip echoing this packet back to the client that sent it.
                    // The entire call chain (handle_incoming → Transport::inbound
                    // → transmit → send_outgoing) is synchronous, so this is safe.
                    _deliver_frame(idx);
                    c.rxlen = 0;
                }
            }
            c.in_frame = true;
            c.escape = false;
            c.truncated = false;
            c.rxlen = 0;
        } else if (c.in_frame) {
            if (c.escape) {
                byte ^= HDLC_ESC_MASK;
                c.escape = false;
                if (c.rxlen < TCP_IF_HW_MTU) {
                    c.rxbuf[c.rxlen++] = byte;
                } else {
                    c.truncated = true;
                }
            } else if (byte == HDLC_ESC) {
                c.escape = true;
            } else {
                if (c.rxlen < TCP_IF_HW_MTU) {
                    c.rxbuf[c.rxlen++] = byte;
                } else {
                    c.truncated = true;
                }
            }
        }
    }

    // ─── Accept a new server-mode client ─────────────────────────────────────
    void _accept_client(WiFiClient& newClient) {
        // Find a free slot
        for (int i = 0; i < TCP_IF_MAX_CLIENTS; i++) {
            if (!_clients[i].active) {
                // Defensive: force-release any residual lwIP resources in this slot
                // before assigning the new client (prevents PCB/buffer leaks)
                int fd = _clients[i].client.fd();
                if (fd >= 0) {
                    struct linger lin;
                    lin.l_onoff = 1;
                    lin.l_linger = 0;
                    setsockopt(fd, SOL_SOCKET, SO_LINGER, &lin, sizeof(lin));
                    _clients[i].client.stop();
                }
                _clients[i].client = WiFiClient();  // Reset to clean state

                _clients[i].client = newClient;
                _clients[i].client.setNoDelay(true);
                _clients[i].client.setTimeout(TCP_IF_WRITE_TIMEOUT / 1000);
                _clients[i].active = true;
                _clients[i].framing = TCP_FRAMING_AUTO;
                _clients[i].in_frame = false;
                _clients[i].escape = false;
                _clients[i].truncated = false;
                _clients[i].kiss_command = 0xFF;
                _clients[i].rxlen = 0;
                _clients[i].last_activity = millis();
                _clients[i].no_room_since = 0;
                _clients[i].frames_dropped = 0;
                _clients[i].ingress = RNS::IngressGate(RNS::ingress_clock());
                _num_clients++;
                ethernet_usb::logf("[TcpIF] Client %d connected from %s\r\n",
                                   i, _clients[i].client.remoteIP().toString().c_str());
                return;
            }
        }
        // No free slots — reject
        ethernet_usb::log_line("[TcpIF] Max clients reached, rejecting connection");
        newClient.stop();
    }

    // ─── Client-mode outbound connection ─────────────────────────────────────
    // Neither the lookup nor the connect holds the main loop: before, each
    // due backbone could take a pass for its DNS lookup and its connect
    // (seconds each, the connect up to TCP_IF_CONNECT_TIMEOUT), starving
    // LoRa and Bluetooth. Now _connect_client() starts an attempt and
    // _connect_continue() moves it on from later loop() passes: the lookup
    // runs in its own task (TcpResolveJob), the connect is non-blocking, and
    // the connected socket becomes the WiFiClient as an accepted one does.
    enum class ConnectStep : uint8_t { Idle, Resolving, Connecting };

    void _connect_client() {
        if (_target_host[0] == '\0') {
            ethernet_usb::log_line("[TcpIF] No target host configured for client mode");
            return;
        }
        if (_connect_step != ConnectStep::Idle) return;
        // Try cached IP first (avoids DNS lookup on every reconnect)
        if (_resolved_ip != 0) {
            ethernet_usb::logf("[TcpIF] Connecting to %s:%d (cached IP)...\r\n", _target_host, _target_port);
            _connect_cached = true;
            _connect_start(_resolved_ip);
        } else {
            _connect_cached = false;
            _resolve_start();
        }
    }

    void _resolve_start() {
        ethernet_usb::logf("[TcpIF] Connecting to %s:%d (DNS)...\r\n", _target_host, _target_port);
        TcpResolveJob* job = new (std::nothrow) TcpResolveJob();
        if (!job) { _connect_failed(); return; }
        strncpy(job->host, _target_host, sizeof(job->host) - 1);
        job->host[sizeof(job->host) - 1] = '\0';
        if (xTaskCreate(TcpResolveJob::task, "tcpif_dns", 4096, job, tskIDLE_PRIORITY + 1, nullptr) != pdPASS) {
            delete job;
            _connect_failed();
            return;
        }
        _resolve_job = job;
        _connect_since = millis();
        _connect_step = ConnectStep::Resolving;
    }

    // Opens a non-blocking socket and starts the connect.
    void _connect_start(uint32_t ip) {
        // Check both cached and freshly resolved IPs, including the first
        // connection after a restart. No socket opens during a pause, but
        // only this IP is paused: the next attempt looks the name up again,
        // as the backbone may have moved to another one.
        const uint64_t now = RNS::Utilities::OS::ltime();
        const uint64_t resume_at = backbone::history.paused_until(ip, now);
        if (resume_at) {
            _resolved_ip = 0;
            _reconnect.failed(millis());
            ethernet_usb::logf("[TcpIF] %s: address paused for %lus after short sessions, next lookup in %lus\r\n",
                               _target_host, (unsigned long)((resume_at - now + 999) / 1000),
                               (unsigned long)(_reconnect.interval_ms / 1000));
            return;
        }
        int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (fd < 0) { _connect_attempt_failed(); return; }
        fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
        struct sockaddr_in addr;
        memset(&addr, 0, sizeof(addr));
        addr.sin_family = AF_INET;
        addr.sin_port = htons(_target_port);
        addr.sin_addr.s_addr = ip;
        const int result = ::connect(fd, (struct sockaddr*)&addr, sizeof(addr));
        if (result != 0 && errno != EINPROGRESS) {
            ::close(fd);
            _connect_attempt_failed();
            return;
        }
        _connect_fd = fd;
        _connect_since = millis();
        _connect_step = ConnectStep::Connecting;
        if (result == 0) _connect_continue();
    }

    // One step of the attempt in progress, from loop(): never waits.
    void _connect_continue() {
        res::Timed res_tcp(res::TCP);
        const uint32_t now = millis();
        if (_connect_step == ConnectStep::Resolving) {
            if (!_resolve_job->done) {
                // The task is left to finish on its own; the job is freed by
                // whichever lets go last.
                if (now - _connect_since > TCP_IF_RESOLVE_TIMEOUT) {
                    TcpResolveJob::release(_resolve_job);
                    _resolve_job = nullptr;
                    _connect_step = ConnectStep::Idle;
                    ethernet_usb::logf("[TcpIF] DNS timed out for %s\r\n", _target_host);
                    _connect_failed();
                }
                return;
            }
            const uint32_t ip = _resolve_job->ip;
            TcpResolveJob::release(_resolve_job);
            _resolve_job = nullptr;
            _connect_step = ConnectStep::Idle;
            if (ip == 0) {
                ethernet_usb::logf("[TcpIF] DNS failed for %s\r\n", _target_host);
                _connect_failed();
                return;
            }
            _resolved_ip = ip;
            ethernet_usb::logf("[TcpIF] Resolved %s -> %s\r\n", _target_host, IPAddress(ip).toString().c_str());
            _connect_cached = false;
            _connect_start(ip);
            return;
        }
        if (_connect_step != ConnectStep::Connecting) return;

        fd_set writable;
        FD_ZERO(&writable);
        FD_SET(_connect_fd, &writable);
        struct timeval no_wait = {0, 0};
        const int ready = select(_connect_fd + 1, nullptr, &writable, nullptr, &no_wait);
        if (ready == 0) {
            if (now - _connect_since > TCP_IF_CONNECT_TIMEOUT) {
                ::close(_connect_fd);
                _connect_fd = -1;
                _connect_step = ConnectStep::Idle;
                _connect_attempt_failed();
            }
            return;
        }
        int error = 0;
        socklen_t length = sizeof(error);
        if (ready < 0 || getsockopt(_connect_fd, SOL_SOCKET, SO_ERROR, &error, &length) != 0 || error != 0) {
            ::close(_connect_fd);
            _connect_fd = -1;
            _connect_step = ConnectStep::Idle;
            _connect_attempt_failed();
            return;
        }
        // Connected: back to a blocking socket, as WiFiClient's connect leaves it.
        const int fd = _connect_fd;
        _connect_fd = -1;
        _connect_step = ConnectStep::Idle;
        fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) & ~O_NONBLOCK);
        _connected(WiFiClient(fd));
    }

    // A connect that failed: with the cached address, look the name up again
    // at once (as before); otherwise the attempt has failed.
    void _connect_attempt_failed() {
        if (_connect_cached) {
            _connect_cached = false;
            _resolved_ip = 0;
            ethernet_usb::log_line("[TcpIF] Cached IP failed, retrying with DNS");
            _resolve_start();
            return;
        }
        _connect_failed();
    }

    void _connected(WiFiClient client) {
        client.setNoDelay(true);
        client.setTimeout(TCP_IF_WRITE_TIMEOUT / 1000);
        // Enable OS-level TCP keepalives so the kernel probes the connection
        // after 10s idle, retrying every 5s up to 3 times (15s detection window).
        // This catches half-open connections independently of our app-layer keepalive.
        int fd = client.fd();
        if (fd >= 0) {
            int optval = 1;
            setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &optval, sizeof(optval));
            int idle = 10;   // seconds idle before first probe
            int intvl = 5;   // seconds between retries
            int cnt = 3;     // retries before declaring dead
            setsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE,  &idle,  sizeof(idle));
            setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, &intvl, sizeof(intvl));
            setsockopt(fd, IPPROTO_TCP, TCP_KEEPCNT,   &cnt,   sizeof(cnt));
        }
        _clients[0].client = client;
        _clients[0].active = true;
        _clients[0].framing = TCP_FRAMING_HDLC;
        _clients[0].in_frame = false;
        _clients[0].escape = false;
        _clients[0].truncated = false;
        _clients[0].kiss_command = 0xFF;
        _clients[0].rxlen = 0;
        _clients[0].last_activity = millis();
        _clients[0].no_room_since = 0;
        _clients[0].frames_dropped = 0;
        _num_clients = 1;
        _connected_at = RNS::Utilities::OS::ltime();
        _unsettled = true;
        backbone::unsettled.add(_resolved_ip);
        // Say who this node is, first thing on a new connection
        // (RETICULUM_BEHAVIOUR.md §14); Transport::loop() sends it.
        _wants_tunnel = true;
        _remote_transport.clear();
        _remote_implementation.clear();
        _remote_version.clear();
        ethernet_usb::logf("[TcpIF] Connected to backbone at %s:%d\r\n",
                           _target_host, _target_port);
    }

    void _connect_failed() {
        // Exponential backoff: 30s -> 60s -> 120s -> 240s -> 480s -> 600s,
        // then every 600 s for as long as it takes (Backoff.h).
        _reconnect.failed(millis());
        ethernet_usb::logf("[TcpIF] Failed to connect to %s:%d (attempt %lu, next retry in %lus)\r\n",
                           _target_host, _target_port, (unsigned long)_reconnect.failures,
                           (unsigned long)(_reconnect.interval_ms / 1000));
    }

    // ─── Member variables ────────────────────────────────────────────────────
    TcpIfMode   _mode;
    uint16_t    _port;
    char        _target_host[64];
    uint16_t    _target_port;
    WiFiServer* _server;
    TcpClient   _clients[TCP_IF_MAX_CLIENTS];
    int         _num_clients;
    uint32_t    _last_keepalive;
    backoff::Backoff _reconnect;
    uint64_t    _connected_at = 0;
    bool        _unsettled = false;  // client mode: connected, in backbone::unsettled
    uint32_t    _read_timeout;
    uint32_t    _resolved_ip;      // IPv4, network order; 0: look the name up
    bool        _started;
    // An outbound connection in progress (_connect_client()).
    ConnectStep    _connect_step = ConnectStep::Idle;
    TcpResolveJob* _resolve_job = nullptr;
    int            _connect_fd = -1;
    uint32_t       _connect_since = 0;
    bool           _connect_cached = false;
    int         _last_rx_client_idx = -1;  // v1.0.10: echo prevention — tracks which client is currently delivering an inbound frame
    RNS::Bytes  _last_rx_data;
};

#endif // FIREWALL_MODE
#endif // HAS_RNS
#endif // TCP_INTERFACE_H
