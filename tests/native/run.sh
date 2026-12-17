#!/bin/sh
# Builds and runs the host-side unit tests in this directory. These cover
# logic that compiles without Arduino (parsers, codecs, state machines), so
# they need no board. Firmware behaviour is covered by the pytest suite.
set -eu

here=$(cd "$(dirname "$0")" && pwd)
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT

# A test says what it needs beside itself in comment lines of its own:
#   // build-c: <C sources, from the repository's root>   compiled as they are (not ours: no warnings asked)
#   // build-libs: <libraries to link>
#   // build-flags: <more flags for every compile of this test>
#   // build-stubs: <directory of stand-ins for board headers, from the repository's root>
root=$(cd "$here/../.." && pwd)
status=0
for test_source in "$here"/test_*.cpp; do
    name=$(basename "$test_source" .cpp)
    c_sources=$(sed -n 's|^// build-c: ||p' "$test_source")
    libs=$(sed -n 's|^// build-libs: ||p' "$test_source")
    flags=$(sed -n 's|^// build-flags: ||p' "$test_source")
    stubs=$(sed -n 's|^// build-stubs: ||p' "$test_source")
    objects=""
    for c_source in $c_sources; do
        object="$out/$name.$(basename "$c_source" .c).o"
        # shellcheck disable=SC2086
        cc -std=gnu99 -O2 -w $flags -c "$root/$c_source" -o "$object"
        objects="$objects $object"
    done
    # shellcheck disable=SC2086
    c++ -std=c++17 -Wall -Wextra -Werror $flags ${stubs:+-isystem "$root/$stubs"} -o "$out/$name" "$test_source" $objects $libs
    "$out/$name" || status=1
done
exit $status
