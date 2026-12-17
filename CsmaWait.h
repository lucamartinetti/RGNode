// ─────────────────────────────────────────────────────────────────────────────
//  CsmaWait.h — when a queued LoRa frame may go out
//
//  RNode's carrier sense: the channel must be free, then stay free for DIFS,
//  then for a random contention window of whole slots. A busy channel starts
//  DIFS again; contention time already waited is kept (as in 802.11, the
//  window pauses rather than restarts). Every frame waits its own window.
//
//  tx_queue_handler() in RNode_Firmware.ino asks ready() on each pass while a
//  frame waits. No Arduino here: tests/native/test_csma.cpp checks it.
// ─────────────────────────────────────────────────────────────────────────────
#ifndef CSMA_WAIT_H
#define CSMA_WAIT_H

#include <stdint.h>

namespace csma {

// Times a frame waiting to go out found the channel busy: once for each
// spell of it busy while the frame waits. Only counted (telemetry).
inline uint32_t& busy_waits() { static uint32_t count = 0; return count; }

struct Wait {
    bool     window_chosen = false;
    uint32_t window_ms = 0;        // this frame's contention window
    bool     difs_started = false;
    uint32_t difs_start = 0;
    bool     window_started = false;
    uint32_t window_start = 0;
    uint32_t window_waited = 0;    // contention time waited so far (kept over busy spells)
    bool     busy = false;         // the channel was busy at the last look

    // One look while a frame waits. now: millis(); medium_free: the channel
    // is clear now; pick_slots(): the window in slots (random(cw_min, cw_max)),
    // asked once per frame. True: send the frame now; the next one waits
    // afresh.
    template <typename PickSlots>
    bool ready(uint32_t now, bool medium_free, uint32_t difs_ms, uint32_t slot_ms, PickSlots pick_slots) {
        if (!medium_free && !busy) { busy_waits()++; }
        busy = !medium_free;
        if (!window_chosen) {
            window_ms = (uint32_t)pick_slots() * slot_ms;
            window_chosen = true;
        }
        if (!difs_started) {
            if (medium_free) { difs_started = true; difs_start = now; }
            return false;
        }
        if (!medium_free) {                     // busy again: DIFS from the start
            difs_started = false;
            window_started = false;
            return false;
        }
        if ((uint32_t)(now - difs_start) < difs_ms) return false;   // wrap-safe
        if (!window_started) {
            window_started = true;
            window_start = now;
            return false;
        }
        window_waited += now - window_start;
        window_start = now;
        if (window_waited < window_ms) return false;
        *this = Wait();                         // the next frame waits its own window
        return true;
    }
};

}  // namespace csma

#endif
