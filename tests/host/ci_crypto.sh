#!/bin/sh
# For CI: TF-PSA-Crypto 1.1.1, the PSA Crypto that ESP-IDF 6.1.1 (and so the
# board) runs, built from its release tarball (checked by SHA-256) and
# installed under PREFIX, for the host tests and the fuzz targets. Prints the
# CRYPTO_CFLAGS and CRYPTO_LIBS lines to add to $GITHUB_ENV.
#
#     ci_crypto.sh PREFIX
#
# On a workstation, install the distribution's mbedtls 4.x and libsodium
# instead (the Makefiles find them with pkg-config).
set -eu

prefix=$1
version=1.1.1
sha256=3236f70e827fa693ae9e97499957a80c6dba25395d4617b7d21ecb60c82a480e
url=https://github.com/Mbed-TLS/TF-PSA-Crypto/releases/download/tf-psa-crypto-$version/tf-psa-crypto-$version.tar.bz2

work=$(mktemp -d)
curl -sSfLo "$work/tf-psa-crypto.tar.bz2" "$url"
echo "$sha256  $work/tf-psa-crypto.tar.bz2" | sha256sum -c - >&2
tar -xjf "$work/tf-psa-crypto.tar.bz2" -C "$work"
cmake -S "$work/tf-psa-crypto-$version" -B "$work/build" -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_INSTALL_PREFIX="$prefix" -DENABLE_TESTING=OFF -DENABLE_PROGRAMS=OFF >&2
cmake --build "$work/build" -j"$(nproc)" >&2
cmake --install "$work/build" >&2

library=$(find "$prefix" -name 'libtfpsacrypto.a' | head -n 1)
[ -n "$library" ] || { echo "ci_crypto.sh: no libtfpsacrypto.a under $prefix" >&2; exit 1; }
echo "CRYPTO_CFLAGS=-I$prefix/include $(pkg-config --cflags libsodium)"
echo "CRYPTO_LIBS=$library $(pkg-config --libs libsodium)"
