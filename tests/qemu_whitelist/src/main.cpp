// The firewall's whitelist of local devices across a restart
// (RETICULUM_BEHAVIOUR.md §12), on an emulated ESP32-S3 with the Reticulum
// stack's files on LittleFS, as the firmware keeps them. drive.py boots this
// twice on one flash:
//
//   1. blank flash: a device's announce arrives on the LAN side (a stand-in
//      for LoRa); a packet for it from the backbone is passed on; the stack
//      saves its files.
//   2. the same flash, after a power cycle: no announce, yet a packet for
//      the device from the backbone is passed on, and one for a destination
//      never heard is blocked.
//
// Lines starting "EMU " are for drive.py; "EMU done" ends a boot.
#include <Arduino.h>

#include <Reticulum.h>
#include <Transport.h>
#include <Interface.h>
#include <Identity.h>
#include <Destination.h>
#include <Packet.h>
#include <FileSystem.h>
#include <Bytes.h>
#include <Log.h>
#include <Utilities/OS.h>

#include "../../../LittleFsMount.h"
#include "../../../PosixFileSystem.h"

using RNS::Bytes;

// As tests/host/harness.h: records what Transport sends; receive() hands a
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
    size_t sent = 0;
    void send_outgoing(const Bytes& data) override {
        ++sent;
        InterfaceImpl::handle_outgoing(data);
    }
    void receive(const Bytes& data) { InterfaceImpl::handle_incoming(data); }
};

static Bytes hex(const char* h) { Bytes b; b.assignHex(h); return b; }

static RNS::FileSystem files(RNS::Type::NONE);
static RNS::Reticulum reticulum(RNS::Type::NONE);

void setup() {
    Serial.begin(115200);
    delay(200);
    RNS::loglevel(RNS::LOG_NOTICE);

    bool mounted = littlefs_mount::mount() == ESP_OK;
    if (!mounted) mounted = littlefs_mount::format() == ESP_OK && littlefs_mount::mount() == ESP_OK;
    Serial.printf("EMU fs %s\n", mounted ? "mounted" : "failed");
    files = new PosixFileSystem("");
    RNS::Utilities::OS::register_filesystem(files);
    const bool after_restart = files.file_exists("/destination_table");
    Serial.printf("EMU boot %s\n", after_restart ? "after" : "first");

    FakeInterface* lora_impl = new FakeInterface("lora", 5000, 508);
    FakeInterface* wan_impl = new FakeInterface("wan", 10000000, 1064);
    RNS::Interface lora(lora_impl), wan(wan_impl);
    wan.is_backbone(true);
    RNS::Transport::register_interface(lora);
    RNS::Transport::register_local_client_interface(lora);
    RNS::Transport::register_interface(wan);

    reticulum = RNS::Reticulum();
    reticulum.transport_enabled(true);
    reticulum.probe_destination_enabled(true);
    reticulum.start();
    // The device's announce below carries no network stamp; this test is
    // about the whitelist, not about requiring stamps.
    RNS::Transport::require_stamps(false);

    // A device on the LAN side with the same identity in both boots.
    RNS::Identity identity(false);
    identity.load_private_key(hex("1111111111111111111111111111111111111111111111111111111111111111"
                                  "2222222222222222222222222222222222222222222222222222222222222222"));
    RNS::Destination device(identity, RNS::Type::Destination::IN, RNS::Type::Destination::SINGLE, "test", "device");
    RNS::Transport::deregister_destination(device);
    RNS::Packet announce = device.announce(Bytes(), false, {RNS::Type::NONE}, Bytes(), false);
    if (announce.raw().size() == 0) announce.pack();

    // A data packet for a destination, sent to this node as the next hop.
    auto via_node = [](const Bytes& destination_hash) {
        uint8_t head[2] = {0x40 | 0x10, 0};
        return Bytes(head, 2) + RNS::Transport::identity().hash() + destination_hash + Bytes("\x00", 1) + Bytes("payload");
    };

    if (!after_restart) {
        lora_impl->receive(announce.raw());
        Serial.printf("EMU route %s\n", RNS::Transport::has_path(device.hash()) ? "learnt" : "missing");
        size_t sent = lora_impl->sent;
        wan_impl->receive(via_node(device.hash()));
        Serial.printf("EMU first passed %s\n", lora_impl->sent == sent + 1 ? "yes" : "no");
        reticulum.persist_data();
        Serial.printf("EMU saved %s\n", files.file_exists("/destination_table") ? "yes" : "no");
    } else {
        Serial.printf("EMU route %s\n", RNS::Transport::has_path(device.hash()) ? "restored" : "missing");
        size_t sent = lora_impl->sent;
        wan_impl->receive(via_node(device.hash()));
        Serial.printf("EMU after passed %s\n", lora_impl->sent == sent + 1 ? "yes" : "no");
        uint32_t blocked = RNS::Transport::firewall_blocked_count();
        wan_impl->receive(via_node(hex("00112233445566778899aabbccddeeff")));
        Serial.printf("EMU unknown blocked %s\n", RNS::Transport::firewall_blocked_count() == blocked + 1 ? "yes" : "no");
    }
    Serial.println("EMU done");
}

void loop() { delay(1000); }
