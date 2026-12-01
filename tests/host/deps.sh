#!/bin/sh
# Fetches the libraries the firmware's Reticulum stack builds against, at
# pinned commits, into tests/host/.deps (gitignored). The versions match what
# platformio.ini resolves for the rtnode_heltec_* builds. The cryptographic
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
fetch MsgPack       hideakitai/MsgPack      1f552c31b940d6e9063ee17a4b3fa10c47b27169  # v0.4.2
fetch ArxContainer  hideakitai/ArxContainer d6affcd0bc83219b863c20abf7c269214db8db2a  # v0.7.0
fetch ArxTypeTraits hideakitai/ArxTypeTraits 702de9cc59c7e047cdc169ae3547718b289d2c02 # v0.3.2
fetch DebugLog      hideakitai/DebugLog     b581f7dde6c276c5df684e2328f406d9754d2f46  # v0.8.4
