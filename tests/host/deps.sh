#!/bin/sh
# Fetches the libraries the firmware's Reticulum stack builds against, at
# pinned commits, into tests/host/.deps (gitignored). The versions match what
# platformio.ini resolves for the rttnode_heltec_* builds. The cryptographic
# libraries come from the system (libsodium, mbedtls 4.x; see Makefile).
set -eu

here=$(cd "$(dirname "$0")" && pwd)
deps="$here/.deps"
mkdir -p "$deps"

fetch() {  # name repository commit
    dir="$deps/$1"
    if [ -d "$dir/.git" ] && [ "$(git -C "$dir" rev-parse HEAD)" = "$3" ]; then
        return
    fi
    rm -rf "$dir"
    git init -q "$dir"
    git -C "$dir" fetch -q --depth 1 "https://github.com/$2.git" "$3"
    git -C "$dir" checkout -q FETCH_HEAD
}

# The library the stack used before PSA and libsodium: test_crypto_old alone.
fetch Crypto        attermann/Crypto        984dc891330986c302a86c4e312d4f5abcc28359
fetch ArduinoJson   bblanchon/ArduinoJson   77771d3c07668e01d8f52acb03910c1110bb373f  # v7.4.3
