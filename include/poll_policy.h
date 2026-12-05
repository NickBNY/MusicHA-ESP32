#pragma once
/**
 * Idle back-off decision for the Sonos polling task. Header-only, framework-free,
 * host-tested (test_poll_policy).
 *
 * Why: with nothing playing, the panel dimmed (or the clock screensaver up) and no
 * command sent for a while, nobody is looking at the numbers the 300 ms poll
 * refreshes, so the loop can run at a slower cadence. Any playing state, any awake
 * panel and any recent command keep the normal cadence.
 */
#include <stdint.h>

namespace poll_policy {
constexpr uint32_t BASE_MS = 300;             // normal poll cycle
constexpr uint32_t IDLE_MS = 1500;            // cycle while backing off
constexpr uint32_t ACTIVITY_GRACE_MS = 10000; // quiet time required before backing off

struct Inputs {
    bool playing;           // selected speaker reports PLAYING
    bool panelIdle;         // screen dimmed or clock screensaver active
    uint32_t nowMs;         // millis()
    uint32_t lastActivityMs; // millis() of the last command or wake; 0 = none yet
};

// Wrap-safe: the subtraction is unsigned, so it holds across millis() rollover.
// lastActivityMs == 0 means "never", which is long ago by definition.
inline bool backoff(const Inputs& in) {
    if (in.playing || !in.panelIdle) return false;
    if (in.lastActivityMs == 0) return true;
    return (uint32_t)(in.nowMs - in.lastActivityMs) >= ACTIVITY_GRACE_MS;
}

inline uint32_t intervalMs(const Inputs& in) { return backoff(in) ? IDLE_MS : BASE_MS; }
}  // namespace poll_policy
