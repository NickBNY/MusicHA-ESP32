#pragma once
/**
 * Pure logic behind the Amber volume ring: touch angle -> 0..100, the send
 * throttle, the target cycle (group -> each speaker -> group) and the
 * "volume reached the speaker" confirmation.
 *
 * Header-only and framework-free (<math.h>, <stdint.h>, action_feedback_logic.h)
 * so it runs in host tests (test_volume_ring). Time is always a parameter and
 * compared wrap-safe as (int32_t)(now - at).
 *
 * Geometry: angle 0 is 3 o'clock, positive is clockwise (y down, like LVGL).
 * The arc starts at 135 degrees (bottom left) and sweeps 270 degrees clockwise
 * to 45 degrees (bottom right). The 90 degree gap at the bottom is a dead zone.
 */
#include <math.h>
#include <stdint.h>
#include "action_feedback_logic.h"
namespace vring {
static const float    START_DEG      = 135.0f;
static const float    SWEEP_DEG      = 270.0f;
static const int      JUMP_LIMIT     = 40;     // larger change in one sample is a wrap or a stray touch
static const int      JITTER_LIMIT   = 2;      // smaller change is noise, except at the ends
static const uint32_t THROTTLE_MS    = 120;
static const uint32_t CYCLE_IDLE_MS  = 8000;
static const uint32_t VOL_TIMEOUT_MS = 6000;
// Clockwise angle of (dx, dy) from 3 o'clock, normalised to [0, 360). y points down.
inline float angleDeg(float dx, float dy) {
    float a = atan2f(dy, dx) * (180.0f / 3.14159265358979f);
    if (a < 0.0f) a += 360.0f;
    if (a >= 360.0f) a -= 360.0f;
    return a;
}
inline int clamp100(int v) { return v < 0 ? 0 : (v > 100 ? 100 : v); }
// Raw mapping with no history: the gap resolves to the nearer end of the arc.
inline int rawValue(float angle, float start, float sweep, int prev) {
    float rel = angle - start;
    while (rel < 0.0f) rel += 360.0f;
    while (rel >= 360.0f) rel -= 360.0f;
    if (rel <= sweep) return clamp100((int)lroundf(rel * 100.0f / sweep));
    // In the gap. With history the answer is the end the finger came from,
    // so a drag across the gap never wraps 100 -> 0.
    if (prev >= 0) return prev >= 50 ? 100 : 0;
    const float mid = sweep + (360.0f - sweep) * 0.5f;
    return rel < mid ? 100 : 0;
}
// Value for one touch sample. prev < 0 means "first sample of this touch": no jump
// guard and no jitter filter. Otherwise:
//   - a change of more than JUMP_LIMIT in one sample clamps to the end nearest prev
//   - a change of less than JITTER_LIMIT keeps prev, unless the new value is 0 or 100
inline int valueFromAngle(float angle, int prev, float start = START_DEG, float sweep = SWEEP_DEG) {
    const int raw = rawValue(angle, start, sweep, prev);
    if (prev < 0) return raw;
    const int d = raw > prev ? raw - prev : prev - raw;
    if (d > JUMP_LIMIT) return prev >= 50 ? 100 : 0;
    if (d < JITTER_LIMIT && raw != 0 && raw != 100) return prev;
    return raw;
}
// Accept zone for a touch on the ring: radius in [r_in - slop_in, r_out + slop_out].
// slop_out < 0 reuses slop_in.
inline bool ringHit(float dx, float dy, float r_in, float r_out, float slop_in, float slop_out = -1.0f) {
    if (slop_out < 0.0f) slop_out = slop_in;
    const float r = sqrtf(dx * dx + dy * dy);
    return r >= r_in - slop_in && r <= r_out + slop_out;
}
// At most one send per THROTTLE_MS while dragging, with the newest value kept
// for the next window (trailing flush), and flush() for the final value on release.
struct Throttle {
    bool     pending  = false;
    bool     sentOnce = false;
    int      val      = 0;
    uint32_t last     = 0;
    void reset() { pending = false; sentOnce = false; }
    void push(int v) { val = v; pending = true; }
    // True with the value to send when a send is due.
    bool ready(uint32_t now, int& out) {
        if (!pending) return false;
        if (sentOnce && (uint32_t)(int32_t)(now - last) < THROTTLE_MS) return false;
        out = val; pending = false; sentOnce = true; last = now;
        return true;
    }
    // Release: hand back whatever is still waiting, regardless of the window.
    bool flush(uint32_t now, int& out) {
        if (!pending) return false;
        out = val; pending = false; sentOnce = true; last = now;
        return true;
    }
};
// Which target the ring controls: GROUP (-1), then speaker 0..count-1, then GROUP again.
// One speaker: that speaker only, never cycles. After CYCLE_IDLE_MS without a
// touch it returns to the group (not with one speaker).
struct TargetCycle {
    static const int GROUP = -1;
    int      count = 0;
    int      cur   = GROUP;
    uint32_t at    = 0;
    void setCount(int n, uint32_t now) {
        count = n < 0 ? 0 : n;
        if (count == 0) cur = GROUP;
        else if (count == 1) cur = 0;
        else if (cur >= count) cur = GROUP;
        at = now;
    }
    int current() const { return count == 1 ? 0 : cur; }
    void touch(uint32_t now) { at = now; }
    int next(uint32_t now) {
        at = now;
        if (count <= 1) return current();
        cur = (cur + 1 >= count) ? GROUP : cur + 1;
        return cur;
    }
    // True when it just returned to the group.
    bool tick(uint32_t now) {
        if (count <= 1 || cur == GROUP) return false;
        if ((uint32_t)(int32_t)(now - at) >= CYCLE_IDLE_MS) { cur = GROUP; return true; }
        return false;
    }
};
// "The speaker took my volume": idle -> pending -> confirmed | failed -> idle.
// Confirmed when the observed volume is within 1 of the target. The CONFIRMED and
// FAILED hold times are the same as the action feedback machine uses.
struct VolConfirm {
    enum Phase { IDLE = 0, PENDING = 1, CONFIRMED = 2, FAILED = 3 };
    Phase    ph     = IDLE;
    int      target = 0;
    int      tol    = 1;      // accepted distance from the target (0 for mute)
    uint32_t t_begin = 0;
    uint32_t t_phase = 0;
    // A new target while pending restarts the wait.
    void begin(uint32_t now, int targetVol, int tolerance = 1) {
        target = targetVol; tol = tolerance; t_begin = now; t_phase = now; ph = PENDING;
    }
    void reset() { ph = IDLE; }
    bool busy() const { return ph != IDLE; }
    Phase phase() const { return ph; }
    Phase update(uint32_t now, int observed, bool known) {
        if (ph == IDLE) return ph;
        if (ph == CONFIRMED) {
            if ((uint32_t)(int32_t)(now - t_phase) >= action_fb::CONFIRMED_MS) ph = IDLE;
            return ph;
        }
        if (ph == FAILED) {
            if ((uint32_t)(int32_t)(now - t_phase) >= action_fb::FAILED_MS) ph = IDLE;
            return ph;
        }
        const int d = observed > target ? observed - target : target - observed;
        if (known && d <= tol) { ph = CONFIRMED; t_phase = now; }
        else if ((uint32_t)(int32_t)(now - t_begin) >= VOL_TIMEOUT_MS) { ph = FAILED; t_phase = now; }
        return ph;
    }
};
// What the ring shows for one target (the group or one speaker). Pure state plus
// time-derived effect values; the UI timer reads these and paints. Every effect is
// finite, or loops only while PENDING, which VolConfirm ends within VOL_TIMEOUT_MS.
//
//   DRAG       finger down: the value shown follows the finger at once
//   PENDING    released, waiting for the speaker: spinner sweep + pulsing number
//   CONFIRMED  speaker reads the same value: ring flash that fades over CONFIRMED_MS
//   FAILED     no match in VOL_TIMEOUT_MS: shake, dim, "Speaker did not respond",
//              and the value snaps back to what the speaker really reports
// Mute and relative steps use the same machine (beginMute, beginRelative).
static const uint32_t SPIN_PERIOD_MS  = 1200;
static const uint32_t PULSE_PERIOD_MS = 600;
static const uint32_t SHAKE_MS        = 320;
struct RingFeedback {
    enum Mode { IDLE = 0, DRAG = 1, PENDING = 2, CONFIRMED = 3, FAILED = 4 };
    enum Kind { VOLUME = 0, MUTE = 1 };
    Mode       mode    = IDLE;
    Kind       kind    = VOLUME;
    int        shown   = 0;      // number on the ring
    int        target  = 0;
    uint32_t   t_enter = 0;
    VolConfirm conf;
    static uint32_t since(uint32_t now, uint32_t at) { return (uint32_t)(int32_t)(now - at); }
    void enter(Mode m, uint32_t now) { mode = m; t_enter = now; }
    void reset() { mode = IDLE; conf.reset(); }
    // Finger moving: instant local response, no wait yet.
    void drag(uint32_t now, int v) {
        kind = VOLUME; shown = clamp100(v); target = shown;
        conf.reset();
        if (mode != DRAG) enter(DRAG, now);
    }
    // Finger lifted (or a step): wait for the speaker to report v.
    void release(uint32_t now, int v) {
        kind = VOLUME; shown = clamp100(v); target = shown;
        conf.begin(now, target);
        enter(PENDING, now);
    }
    // current + delta, for up/down steps. Shown at once, then pending.
    void beginRelative(uint32_t now, int current, int delta) { release(now, clamp100(current + delta)); }
    // Mute toggle: confirmed when the speaker reports exactly the wanted state.
    void beginMute(uint32_t now, bool wantMuted) {
        kind = MUTE; target = wantMuted ? 1 : 0;
        conf.begin(now, target, 0);
        enter(PENDING, now);
    }
    // observed: the speaker's own volume (VOLUME) or 1/0 for muted (MUTE).
    Mode update(uint32_t now, int observed, bool known) {
        if (mode == DRAG) return mode;
        const VolConfirm::Phase p = conf.update(now, observed, known);
        if (mode == IDLE) {
            if (kind == VOLUME && known) shown = clamp100(observed);   // follow the speaker
            return mode;
        }
        if (p == VolConfirm::PENDING) return mode;
        if (p == VolConfirm::CONFIRMED && mode != CONFIRMED) {
            enter(CONFIRMED, now);
            if (kind == VOLUME) shown = clamp100(observed);
        } else if (p == VolConfirm::FAILED && mode != FAILED) {
            enter(FAILED, now);
            if (kind == VOLUME && known) shown = clamp100(observed);   // snap back to the truth
        } else if (p == VolConfirm::IDLE) {
            mode = IDLE;
        }
        return mode;
    }
    // Spinner sweep angle 0..359 while PENDING, else 0.
    uint16_t spinnerDeg(uint32_t now) const {
        if (mode != PENDING) return 0;
        return (uint16_t)((since(now, t_enter) % SPIN_PERIOD_MS) * 360u / SPIN_PERIOD_MS);
    }
    // Number pulse 0..255 (triangle) while PENDING, else 0.
    uint8_t pulse(uint32_t now) const {
        if (mode != PENDING) return 0;
        const uint32_t ph   = since(now, t_enter) % PULSE_PERIOD_MS;
        const uint32_t half = PULSE_PERIOD_MS / 2;
        return (uint8_t)((ph < half ? ph : PULSE_PERIOD_MS - ph) * 255u / half);
    }
    // Ring flash 255 -> 0 over CONFIRMED_MS after a confirmation.
    uint8_t flash(uint32_t now) const {
        if (mode != CONFIRMED) return 0;
        const uint32_t e = since(now, t_enter);
        return e >= action_fb::CONFIRMED_MS ? 0 : (uint8_t)(255u - e * 255u / action_fb::CONFIRMED_MS);
    }
    // Horizontal shake offset in design px: a damped swing for the first SHAKE_MS of FAILED.
    int shakeDx(uint32_t now) const {
        if (mode != FAILED) return 0;
        static const int8_t table[8] = { -4, 4, -3, 3, -2, 2, -1, 1 };
        const uint32_t e = since(now, t_enter);
        return e >= SHAKE_MS ? 0 : table[e / (SHAKE_MS / 8)];
    }
    bool dimmed() const { return mode == FAILED; }
    bool showError() const { return mode == FAILED; }
    // The active arc end glows while the finger is on it or the write is in flight.
    bool glow() const { return mode == DRAG || mode == PENDING; }
};
// Advances one target's feedback from the controller's per-target state. `ctrl` is
// a VolConfirm::Phase value (the controller's volumeState for that target).
// CONFIRMED is accepted only when the speaker's own reading is available
// (known), so a target that cannot be read back never shows a false success; it
// ends in FAILED at VOL_TIMEOUT_MS instead. A controller FAILED ends it at once.
inline RingFeedback::Mode feedStep(RingFeedback& fb, uint32_t now, int ctrl, int observed, bool known) {
    if (fb.mode == RingFeedback::PENDING && fb.kind == RingFeedback::VOLUME) {
        if (ctrl == VolConfirm::CONFIRMED && known) {
            observed = fb.target;              // the controller read the speaker back
        } else if (ctrl == VolConfirm::FAILED) {
            fb.conf.ph = VolConfirm::FAILED;
            fb.conf.t_phase = now;
        }
    }
    return fb.update(now, observed, known);
}
// One RingFeedback per target so a tap-cycled speaker keeps its own pending or
// confirmed state. Slot 0 is the group, slot k+1 is member k.
struct FeedbackSet {
    static const int SLOTS = 33;
    RingFeedback slot[SLOTS];
    RingFeedback& at(int target) {
        int i = target + 1;
        if (i < 0) i = 0;
        if (i >= SLOTS) i = SLOTS - 1;
        return slot[i];
    }
    void reset() { for (int i = 0; i < SLOTS; i++) slot[i].reset(); }
};
}  // namespace vring
