// The firmware update code on an emulated ESP32-S3, driven over the UART
// (tests/qemu/drive.py). FwReceiver.h and FwEsp32Board.h as the firmware has
// them; in place of LXMF, lines of text:
//
//   O <hex> <time>   an offer's custom data, and the time of its message
//   D <hex>          a data piece's custom data
//   C <hex> <time>   a command's custom data
//   S                the status
//   I                the info
//   H                the heap: free, least free, largest block; PSRAM: free, least free
//   T                run the self-test
//   X                crash
//
// Each is answered with lines that begin with a letter and a space, the last
// of them a single dot. At its start the program prints one line beginning
// "EMU boot".

#include <Arduino.h>

#include "FwEsp32Board.h"

#ifndef FW_EMU_VERSION
#define FW_EMU_VERSION 1
#endif
#ifndef FWUPDATE_BOARD
#define FWUPDATE_BOARD "qemu_s3"
#endif

// The public key of the tests' release key (tests/native/fw_vectors.py: the
// key whose seed is the bytes 0 to 31).
static const uint8_t KEYS[FwUpdate::RELEASE_KEYS][FwBundle::PUBLIC_KEY_LENGTH] = {
    { 0x03, 0xa1, 0x07, 0xbf, 0xf3, 0xce, 0x10, 0xbe, 0x1d, 0x70, 0xdd, 0x18, 0xe7, 0x4b, 0xc0, 0x99,
      0x67, 0xe4, 0xd6, 0x30, 0x9b, 0xa5, 0x0d, 0x5f, 0x1d, 0xdc, 0x86, 0x64, 0x12, 0x55, 0x31, 0xb8 },
    { 0 },
};

#if FW_EMU_VERSION >= 2
// What makes version 2 another image: bytes version 1 does not have
// (drive.py writes the file).
#include "generated_extra.h"
#endif

static FwEsp32Board board(FWUPDATE_BOARD);
static FwUpdate::Receiver receiver;
static char line[1400];
static size_t line_length = 0;
static uint8_t bytes[700];

static int hex_digit(char c) {
    if (c >= '0' && c <= '9') { return c - '0'; }
    if (c >= 'a' && c <= 'f') { return c - 'a' + 10; }
    return -1;
}

// Hex from `text` up to a space or the end; returns the bytes read and
// leaves `rest` after the space.
static size_t read_hex(const char* text, const char*& rest) {
    size_t count = 0;
    while (hex_digit(text[0]) >= 0 && hex_digit(text[1]) >= 0 && count < sizeof(bytes)) {
        bytes[count++] = (uint8_t)(hex_digit(text[0]) << 4 | hex_digit(text[1]));
        text += 2;
    }
    rest = (*text == ' ') ? text + 1 : text;
    return count;
}

static void print_hex(const char* label, const uint8_t* data, size_t length) {
    Serial.print(label);
    for (size_t i = 0; i < length; i++) { Serial.printf("%02x", data[i]); }
    Serial.println();
}

static void print_status() {
    FwBundle::Status status;
    receiver.status(status);
    uint8_t out[FwBundle::STATUS_LENGTH];
    FwBundle::write_status(status, out);
    print_hex("S ", out, sizeof(out));
}

static void handle(const char* text) {
    const char* rest = text + 2;
    switch (text[0]) {
        case 'O': {
            const size_t length = read_hex(text + 2, rest);
            FwBundle::Offer offer;
            if (!FwBundle::read_offer(bytes, length, offer)) { Serial.println("E not an offer"); break; }
            Serial.printf("A %d\n", receiver.on_offer(offer, atof(rest)) ? 1 : 0);
            print_status();
            break;
        }
        case 'D': {
            const size_t length = read_hex(text + 2, rest);
            FwBundle::Data piece;
            if (!FwBundle::read_data(bytes, length, piece)) { Serial.println("E not a data piece"); break; }
            const bool wanted = receiver.wants(piece);
            Serial.printf("A %d %d\n", wanted ? 1 : 0, receiver.on_data(piece) ? 1 : 0);
            print_status();
            break;
        }
        case 'C': {
            const size_t length = read_hex(text + 2, rest);
            FwBundle::Command command;
            if (!FwBundle::read_command(bytes, length, command)) { Serial.println("E not a command"); break; }
            Serial.printf("A %d\n", receiver.on_command(command, atof(rest)) ? 1 : 0);
            print_status();
            break;
        }
        case 'S':
            print_status();
            break;
        case 'I': {
            FwBundle::Info info;
            receiver.info(info);
            uint8_t out[FwBundle::INFO_MAX];
            print_hex("I ", out, FwBundle::write_info(info, out));
            break;
        }
        case 'H':
            // The internal heap: free, least free, largest block; then PSRAM: free, least free.
            Serial.printf("H %u %u %u %u %u\n", (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMinFreeHeap(), (unsigned)ESP.getMaxAllocHeap(),
                          (unsigned)ESP.getFreePsram(), (unsigned)ESP.getMinFreePsram());
            break;
        case 'T':
            Serial.printf("T %d\n", receiver.self_test() ? 1 : 0);
            break;
        case 'X':
            Serial.println("X crashing");
            Serial.flush();
            abort();
            break;
        default:
            Serial.println("E no such command");
            break;
    }
    Serial.println(".");
}

void setup() {
    Serial.setRxBufferSize(4096);
    Serial.begin(115200);
    const bool two_slots = board.begin();
    const bool sodium = sodium_init() >= 0;
    receiver.begin(board, KEYS, millis() / 1000);
    unsigned extra = 0;
#if FW_EMU_VERSION >= 2
    for (size_t i = 0; i < sizeof(GENERATED_EXTRA); i++) { extra += GENERATED_EXTRA[i]; }
#endif
    Serial.printf("\nEMU boot version=%d slot=%u trial=%d two_slots=%d sodium=%d size=%u extra=%u heap=%u psram=%u\n",
                  FW_EMU_VERSION, (unsigned)board.running_slot(), board.on_trial() ? 1 : 0, two_slots ? 1 : 0, sodium ? 1 : 0,
                  (unsigned)board.running_size(), extra, (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getPsramSize());
}

void loop() {
    receiver.loop(millis() / 1000);
    while (Serial.available() > 0) {
        const char c = (char)Serial.read();
        if (c == '\r') { continue; }
        if (c == '\n') {
            line[line_length] = '\0';
            if (line_length > 0) { handle(line); }
            line_length = 0;
        } else if (line_length < sizeof(line) - 1) {
            line[line_length++] = c;
        }
    }
}
