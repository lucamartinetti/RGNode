// HeapWatch.h: relief when either heap runs low; a restart only for
// internal RAM.
#include "../../HeapWatch.h"
#include <cstdio>

static int failures = 0;
static void check(bool ok, const char* what) {
    if (!ok) { std::printf("FAIL: %s\n", what); failures++; }
}

using namespace heap_watch;

int main() {
    const uint32_t KB = 1024;

    // A V3 (no PSRAM): internal RAM alone, as the watchdog always did.
    check(wanted({40000, false, 0, 0}) == NONE, "V3, plenty: nothing");
    check(wanted({27000, false, 0, 0}) == SHED, "V3, below 28000: shed");
    check(wanted({23000, false, 0, 0}) == TRIM, "V3, below 24000: trim");
    check(!critical({20000, false, 0, 0}) && critical({19999, false, 0, 0}), "V3, below 20000: critical");
    check(wanted({30000, false, 0, 5}) == NONE, "V3: fallbacks are its normal allocations, not pressure");
    check(recovered({35000, false, 0, 0}) && !recovered({34000, false, 0, 0}), "V3, recovered above 34000");

    // A V4: PSRAM filling up is seen before internal RAM suffers.
    check(wanted({90000, true, 1024 * KB, 0}) == NONE, "V4, plenty of both: nothing");
    check(wanted({90000, true, 100 * KB, 0}) == SHED, "V4, PSRAM below 128 KB: shed");
    check(wanted({90000, true, 50 * KB, 0}) == TRIM, "V4, PSRAM below 64 KB: trim");
    check(wanted({90000, true, 1024 * KB, 1}) == TRIM, "V4, an allocation fell back to internal RAM: trim");
    check(wanted({27000, true, 1024 * KB, 0}) == SHED, "V4, internal RAM low still counts");
    check(wanted({23000, true, 100 * KB, 0}) == TRIM, "V4, the stronger of the two");
    check(!critical({90000, true, 0, 9}), "V4, PSRAM gone alone is no restart (internal RAM decides)");
    check(!recovered({90000, true, 150 * KB, 0}), "V4, not recovered until PSRAM is above 192 KB");
    check(!recovered({90000, true, 1024 * KB, 1}), "V4, not recovered while allocations still fall back");
    check(recovered({90000, true, 1024 * KB, 0}), "V4, recovered");

    // The fallback count: the first reading is the baseline.
    FallbackCounter c;
    check(c.since_last(37) == 0, "static constructors' fallbacks are not pressure");
    check(c.since_last(37) == 0, "none since");
    check(c.since_last(40) == 3, "three since the last reading");
    check(c.since_last(40) == 0, "and none after");

    std::printf("test_heap_watch: %s\n", failures ? "FAILED" : "ok");
    return failures ? 1 : 0;
}
