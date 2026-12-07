#pragma once
/**
 * Framework-free volume pipeline logic: coalescing of rapid user changes,
 * a guard window that keeps stale readings from overwriting the user's value,
 * read-back confirmation within a tolerance, and one retry before FAILED.
 *
 * The caller passes the clock in. Every comparison against millis() goes
 * through elapsed(), which subtracts first and so survives the 32-bit wrap.
 * Host tests: test/test_sonos_volume/test_sonos_volume.cpp
 */

#include <stdint.h>

namespace sonos_vol {

static const uint32_t COALESCE_MS = 80;    // min spacing between sends for one target
static const uint32_t GUARD_MS    = 2500;  // readings that disagree are ignored this long
static const int      TOLERANCE   = 2;     // group volume read-back is a rounded average
static const uint32_t CONFIRM_MS  = 2500;  // sent but not confirmed after this: retry once
static const uint32_t FAIL_MS     = 7000;  // PENDING longer than this: FAILED
static const uint8_t  MAX_RETRIES = 1;

enum State { IDLE = 0, PENDING, CONFIRMED, FAILED };

struct Target {
    State    state = IDLE;
    int      wanted = 0;
    int      shown = 0;
    bool     dirty = false;
    uint8_t  retries = 0;
    uint32_t changedMs = 0;    // last user input
    uint32_t lastSendMs = 0;
    uint32_t sentMs = 0;
    uint32_t confirmedMs = 0;
    bool     everSent = false;   // any send, ever (coalescing)
    bool     sentSince = false;  // sent since the last user input (confirm timer)
};

// At least `span` ms have passed since `since`. Wrap-safe.
inline bool elapsed(uint32_t now, uint32_t since, uint32_t span) {
    return (uint32_t)(now - since) >= span;
}

inline int clampVol(int v) { return v < 0 ? 0 : (v > 100 ? 100 : v); }

inline int absDiff(int a, int b) { return a > b ? a - b : b - a; }

// The user moved the control. Replaces any earlier pending value.
inline void userSet(Target& t, int v, uint32_t now) {
    v = clampVol(v);
    t.wanted = v;
    t.shown = v;
    t.dirty = true;
    t.state = PENDING;
    t.retries = 0;
    t.changedMs = now;
    t.sentSince = false;
}

// True once when a send is due. Returns the LATEST value; older ones are
// dropped, never queued.
inline bool sendDue(Target& t, uint32_t now, int* v) {
    if (!t.dirty) return false;
    if (t.everSent && !elapsed(now, t.lastSendMs, COALESCE_MS)) return false;
    t.dirty = false;
    t.everSent = true;
    t.sentSince = true;
    t.lastSendMs = now;
    t.sentMs = now;
    if (v) *v = t.wanted;
    return true;
}

// The send did not leave the panel (mutex timeout, HTTP error). Keep the
// latest value and try again without using up the retry.
inline void notSent(Target& t) {
    t.dirty = true;
}

// While true, a reading that disagrees with the user's value is stale.
inline bool guardActive(const Target& t, uint32_t now) {
    if (t.state == PENDING) return true;
    if (t.state == FAILED || t.state == IDLE) return false;
    return !elapsed(now, t.changedMs, GUARD_MS);
}

// A value was read back (poll, read-back or event). Returns true when the
// reading is current: the caller then shows t.shown (the reading itself, or the
// user's value when the reading only confirmed it). False: stale, ignore it.
inline bool onReading(Target& t, int v, uint32_t now, bool fromEvent) {
    (void)fromEvent;
    if (t.state == PENDING && !t.dirty && absDiff(v, t.wanted) <= TOLERANCE) {
        t.state = CONFIRMED;
        t.confirmedMs = now;
        return true;               // the user's own value stays shown: no 1-2 step jitter
    }
    if (guardActive(t, now) && absDiff(v, t.wanted) > TOLERANCE) return false;
    if (t.state == PENDING) {
        // Reading agrees but a newer value is still unsent: keep the user's.
        return false;
    }
    t.shown = v;
    return true;
}

// Run periodically. Re-arms one retry, then marks FAILED. Returns true on the
// pass that turns the target FAILED so the caller can signal once.
inline bool tick(Target& t, uint32_t now) {
    if (t.state != PENDING) return false;
    if (elapsed(now, t.changedMs, FAIL_MS)) {
        t.state = FAILED;
        t.dirty = false;
        return true;
    }
    if (!t.dirty && t.sentSince && elapsed(now, t.sentMs, CONFIRM_MS)) {
        if (t.retries < MAX_RETRIES) {
            t.retries++;
            t.dirty = true;
        } else {
            t.state = FAILED;
            return true;
        }
    }
    return false;
}

}  // namespace sonos_vol
