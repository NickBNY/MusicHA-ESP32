#pragma once
/**
 * Pure state machine behind the "I heard you, Sonos is working on it" feedback.
 *
 * Framework-free and header-only so it runs in host tests (test_action_feedback).
 * Time is always a parameter, compared wrap-safe as (int32_t)(now - at), so a
 * millis() rollover is just another number.
 *
 *   IDLE -> PRESSED -> WAITING -> CONFIRMED | FAILED -> IDLE
 *
 * PRESSED lasts a fixed 350 ms (the ripple). Confirmation is only looked at once
 * WAITING is reached, so a fast speaker never cuts the ripple short. The speaker
 * is observed through two facts: whether it is playing, and a key built from the
 * current URI, track and station name (keyOf). A START (a tile, a favourite, the
 * last source) is confirmed by playing with a key that differs from the one
 * captured at the press; when the tile was already the current source
 * (alreadyCurrent) the key cannot change, so playing for 500 ms, or playing
 * after a not-playing sighting, is the confirmation. A refused command
 * (Observation::rejected) fails at once instead of waiting out the timeout, but
 * only when the observed state does not already match.
 *
 * VERIFY mode (beginVerify): a START that the caller judges. The machine does not
 * confirm or time out on its own; it stays in WAITING (the progress indicator stays
 * up) until resolve(ok) is called, which enters CONFIRMED or FAILED. A resolve that
 * arrives during the PRESSED ripple is applied when WAITING is reached. If nobody
 * resolves within verifyMs + VERIFY_SLACK_MS the machine fails by itself, so an
 * indicator can never be left up.
 */
#include <stdint.h>
namespace action_fb {
enum Kind  { PLAY = 0, PAUSE = 1, START = 2 };
enum Phase { IDLE = 0, PRESSED = 1, WAITING = 2, CONFIRMED = 3, FAILED = 4 };
static const uint32_t PRESSED_MS         = 350;
static const uint32_t TIMEOUT_TOGGLE_MS  = 8000;    // PLAY / PAUSE
static const uint32_t TIMEOUT_START_MS   = 12000;   // a service start takes longer
static const uint32_t CONFIRMED_MS       = 700;
static const uint32_t FAILED_MS          = 1800;
static const uint32_t VERIFY_FAILED_MS   = 3500;     // the failure text must be readable
static const uint32_t ALREADY_CURRENT_MS = 500;
static const uint32_t VERIFY_SLACK_MS    = 3000;     // safety net past the verify window
struct Observation {
    bool     playing;
    uint32_t key;
    bool     rejected = false;   // the speaker refused or never answered the command SOAP
};
inline uint32_t fnv1a(const char* s) {
    uint32_t h = 2166136261u;
    if (!s) return h;
    while (*s) { h ^= (uint8_t)*s++; h *= 16777619u; }
    return h;
}
// A station name appearing, a track change or a new URI all change the key.
inline uint32_t keyOf(const char* uri, const char* track, const char* station) {
    return fnv1a(uri) ^ fnv1a(track) ^ fnv1a(station);
}
struct Machine {
    Phase    ph            = IDLE;
    Kind     kind          = PLAY;
    uint32_t baseKey       = 0;
    bool     alreadyCur    = false;
    uint32_t t_begin       = 0;     // press
    uint32_t t_phase       = 0;     // entry of CONFIRMED / FAILED
    bool     sawNotPlaying = false;
    bool     playingSeen   = false;
    uint32_t t_playing     = 0;
    uint8_t  enteredMask   = 0;     // one-shot flags, bit per Phase
    uint32_t verifyMs      = 0;     // > 0: verify mode, the caller resolves
    uint8_t  pendingResolve = 0;    // 1 ok, 2 failed: arrived before WAITING
    static uint32_t elapsed(uint32_t now, uint32_t at) { return (uint32_t)(int32_t)(now - at); }
    void enter(Phase p, uint32_t now) {
        ph = p;
        if (p == CONFIRMED || p == FAILED) t_phase = now;
        enteredMask |= (uint8_t)(1u << p);
    }
    // A new press while busy restarts everything.
    void begin(uint32_t now, Kind k, uint32_t baselineKey, bool alreadyCurrent) {
        kind = k; baseKey = baselineKey; alreadyCur = alreadyCurrent;
        t_begin = now; t_phase = now; t_playing = now;
        sawNotPlaying = false; playingSeen = false;
        enteredMask = 0;
        verifyMs = 0; pendingResolve = 0;
        enter(PRESSED, now);
    }
    // A START whose outcome the caller decides (see the header comment).
    void beginVerify(uint32_t now, uint32_t windowMs) {
        begin(now, START, 0, false);
        verifyMs = windowMs;
    }
    bool verifying() const { return verifyMs != 0 && (ph == PRESSED || ph == WAITING); }
    // The caller's verdict. Ignored outside verify mode or when already resolved.
    void resolve(uint32_t now, bool ok) {
        if (verifyMs == 0) return;
        if (ph == PRESSED) { pendingResolve = ok ? 1 : 2; return; }
        if (ph == WAITING) enter(ok ? CONFIRMED : FAILED, now);
    }
    void reset() { ph = IDLE; enteredMask = 0; sawNotPlaying = false; playingSeen = false; verifyMs = 0; pendingResolve = 0; }
    Phase phase() const { return ph; }
    bool busy() const { return ph != IDLE; }
    // True once after the machine entered `p`, so the UI starts each effect once.
    bool entered(Phase p) {
        const uint8_t bit = (uint8_t)(1u << p);
        if (!(enteredMask & bit)) return false;
        enteredMask = (uint8_t)(enteredMask & ~bit);
        return true;
    }
    uint32_t timeoutMs() const { return kind == START ? TIMEOUT_START_MS : TIMEOUT_TOGGLE_MS; }
    bool matches(uint32_t now, const Observation& o) {
        if (kind == PLAY)  return o.playing;
        if (kind == PAUSE) return !o.playing;
        // START
        if (!alreadyCur) return o.playing && o.key != baseKey;
        if (!o.playing) { sawNotPlaying = true; playingSeen = false; return false; }
        if (sawNotPlaying) return true;
        if (!playingSeen) { playingSeen = true; t_playing = now; }
        return elapsed(now, t_playing) >= ALREADY_CURRENT_MS;
    }
    Phase update(uint32_t now, const Observation& o) {
        if (ph == IDLE) return ph;
        if (ph == CONFIRMED) {
            if (elapsed(now, t_phase) >= CONFIRMED_MS) ph = IDLE;
            return ph;
        }
        if (ph == FAILED) {
            if (elapsed(now, t_phase) >= (verifyMs ? VERIFY_FAILED_MS : FAILED_MS)) ph = IDLE;
            return ph;
        }
        if (ph == PRESSED) {
            if (elapsed(now, t_begin) < PRESSED_MS) return ph;
            enter(WAITING, now);
        }
        // WAITING
        if (verifyMs != 0) {
            if (pendingResolve) { const bool ok = pendingResolve == 1; pendingResolve = 0; enter(ok ? CONFIRMED : FAILED, now); }
            else if (elapsed(now, t_begin) >= verifyMs + VERIFY_SLACK_MS) enter(FAILED, now);
            return ph;
        }
        // A match always wins: pausing an already-paused speaker answers 500 but the
        // state is what the user wanted. Only without a match does a refusal fail now.
        if (matches(now, o)) enter(CONFIRMED, now);
        else if (o.rejected) enter(FAILED, now);
        else if (elapsed(now, t_begin) >= timeoutMs()) enter(FAILED, now);
        return ph;
    }
};
}  // namespace action_fb
