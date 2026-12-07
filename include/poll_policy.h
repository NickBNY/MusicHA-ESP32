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

// ── GetTransportInfo cadence while PLAYING ───────────────────────────────────
// While a track plays, the position estimator (include/position_estimate.h)
// interpolates between GetPositionInfo readings, so GetTransportInfo (play/pause
// state) does not need to run every cycle. It runs every PLAYING_EVERY_N_CYCLES-th
// cycle, and at once when anything the user or controller did since the last read
// could have changed the state. Not playing (paused, stopped, unknown): every cycle,
// as before. While the panel is idle (dimmed or clock screen) a pause or stop made
// from another app can show up about 3 cycles (roughly 4 s) later. While the screen
// is on, the play/pause button has to follow the speaker within about 3 s, so the
// screen-on cadence is tighter (_ACTIVE) and a stalled position brings a read
// forward at once.
constexpr uint32_t PLAYING_EVERY_N_CYCLES = 3;   // idle panel: cycles per GetTransportInfo while playing
constexpr uint32_t PLAYING_MAX_GAP_MS = 4000;    // idle panel: upper bound between reads while playing
constexpr uint32_t PLAYING_EVERY_N_CYCLES_ACTIVE = 2;   // screen on
constexpr uint32_t PLAYING_MAX_GAP_ACTIVE_MS = 2000;    // screen on
constexpr uint32_t STALL_MIN_GAP_MS = 1000;      // a stalled position triggers a read only this long after the last
struct TransportInputs {
    bool playing;               // selected speaker reports PLAYING
    bool stateChanged;          // controller saw isPlaying differ from the last poll cycle
    uint32_t nowMs;             // millis()
    uint32_t cyclesSinceRead;   // poll cycles since the last GetTransportInfo, this one included
    uint32_t lastTransportMs;   // millis() of the last successful read; 0 = none yet
    uint32_t lastActivityMs;    // last command or wake (pollNudge); 0 = none
    uint32_t lastTrackChangeMs; // last track change; 0 = none
    bool panelIdle;             // screen dimmed or clock screensaver up
    bool positionStalled;       // duration known, position unchanged between two reads
};
// True when ev (0 = never) happened at or after ref. Wrap-safe signed difference.
inline bool eventSince(uint32_t ev, uint32_t ref) {
    return ev != 0 && (int32_t)(ev - ref) >= 0;
}
inline bool transportDue(const TransportInputs& in) {
    if (!in.playing) return true;                       // paused / stopped: every cycle
    if (in.stateChanged) return true;
    if (in.lastTransportMs == 0) return true;
    if (eventSince(in.lastActivityMs, in.lastTransportMs)) return true;     // command or wake
    if (eventSince(in.lastTrackChangeMs, in.lastTransportMs)) return true;  // track change
    const uint32_t since = (uint32_t)(in.nowMs - in.lastTransportMs);
    if (in.panelIdle) {
        if (in.cyclesSinceRead >= PLAYING_EVERY_N_CYCLES) return true;
        return since >= PLAYING_MAX_GAP_MS;
    }
    // Screen on: the position stopped moving (an external pause or a buffer freeze),
    // so ask the speaker now, but not more often than once per STALL_MIN_GAP_MS.
    if (in.positionStalled && since >= STALL_MIN_GAP_MS) return true;
    if (in.cyclesSinceRead >= PLAYING_EVERY_N_CYCLES_ACTIVE) return true;
    return since >= PLAYING_MAX_GAP_ACTIVE_MS;
}
}  // namespace poll_policy
