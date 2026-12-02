// HeapWatch.h: how short of memory the node is, from both of its heaps.
//
// Internal RAM is what WiFi, lwIP and the rest of the system need. On a
// board with PSRAM (the V4) Reticulum's tables live there instead
// (lib/microReticulum OS.cpp's operator new), and only spill into internal
// RAM once PSRAM is full. The heap watchdog used to look at internal RAM
// alone, so on a V4 it saw PSRAM fill only after Reticulum had started
// eating into what WiFi needs.
//
// So either heap can ask for relief: internal RAM low, PSRAM low, or
// allocations already falling back to internal RAM. Only internal RAM can
// call for the restart (relief having failed), as before. Arduino-free;
// tests/native/test_heap_watch.cpp.
#pragma once

#include <stdint.h>

namespace heap_watch {

// As FirewallConfig.h's HEAP_STAGE_*.
enum Stage : uint8_t { NONE = 0, SHED = 1, TRIM = 2 };

struct Reading {
    uint32_t internal_free;    // bytes
    bool     psram;            // Reticulum allocates in PSRAM
    uint32_t psram_free;       // bytes
    uint32_t new_fallbacks;    // allocations that fell back to internal RAM since the last reading
};

// Internal RAM: the thresholds the watchdog has used since v1.0.x.
static const uint32_t INTERNAL_SHED      = 28000;
static const uint32_t INTERNAL_TRIM      = 24000;
static const uint32_t INTERNAL_CRITICAL  = 20000;
static const uint32_t INTERNAL_RECOVERED = 34000;

// PSRAM (2 MB on a V4; a full path table of 512 takes about 1.5 MB).
static const uint32_t PSRAM_SHED      = 128 * 1024;
static const uint32_t PSRAM_TRIM      = 64 * 1024;
static const uint32_t PSRAM_RECOVERED = 192 * 1024;

// The relief this reading calls for.
inline Stage wanted(const Reading& r) {
    Stage stage = NONE;
    if (r.internal_free < INTERNAL_TRIM) {
        stage = TRIM;
    } else if (r.internal_free < INTERNAL_SHED) {
        stage = SHED;
    }
    if (r.psram) {
        if (r.psram_free < PSRAM_TRIM || r.new_fallbacks > 0) {
            stage = TRIM;
        } else if (r.psram_free < PSRAM_SHED && stage < SHED) {
            stage = SHED;
        }
    }
    return stage;
}

// Relief failed: restart (internal RAM only).
inline bool critical(const Reading& r) { return r.internal_free < INTERNAL_CRITICAL; }

// Enough of both again to undo the relief (with hysteresis).
inline bool recovered(const Reading& r) {
    if (r.internal_free <= INTERNAL_RECOVERED) return false;
    return !r.psram || (r.psram_free > PSRAM_RECOVERED && r.new_fallbacks == 0);
}

// Allocations that fell back since the last reading, from the allocator's
// running count. The first reading sets the baseline: those made before
// PSRAM came up (C++ static constructors) are not pressure.
struct FallbackCounter {
    bool     started = false;
    uint32_t seen = 0;
    uint32_t since_last(uint32_t count) {
        if (!started) { started = true; seen = count; return 0; }
        const uint32_t n = count - seen;
        seen = count;
        return n;
    }
};

}  // namespace heap_watch
