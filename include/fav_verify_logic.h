#pragma once
/**
 * "A tapped favourite must really be playing within 20 s, or go back to what was
 * playing before." Framework-free and header-only, so `pio test -e native` runs it
 * (test/test_fav_verify). The firmware glue is src/fav_verify.cpp.
 *
 *   IDLE -> VERIFYING -> CONFIRMED                       the speaker plays the new source
 *                     -> FAILED_KEEP                     it never started, nothing to restore
 *                     -> REVERT_DUE -> REVERTING -> DONE one restore attempt
 *                     -> SUPERSEDED                      someone else changed the source
 *   cancel() from any state -> IDLE                      a newer user action
 *
 * What counts as "playing the new source" is decided by the caller, from
 * now_playing_match_logic.h, and handed in as an Obs. A confirmation needs the
 * speaker PLAYING, the tapped tile the best match, no other tile clearly stronger,
 * and the live source different from the one captured at the tap. When the tapped
 * favourite was already the current source nothing can differ, so playing after a
 * not-playing sighting, or playing for ALREADY_CURRENT_MS, confirms (same rule as
 * action_feedback_logic.h).
 *
 * Time is a parameter and is compared as (int32_t)(now - at): millis() wraps.
 */
#include <stdint.h>
namespace favv {
constexpr uint32_t DEFAULT_VERIFY_MS  = 20000;
constexpr uint32_t ALREADY_CURRENT_MS = 500;
// A previous source that has to be replayed by URI is kept only when it is small.
// Same limits lastSourceSave() applies to what it remembers.
constexpr int PREV_URI_MAX  = 900;
constexpr int PREV_META_MAX = 3000;
enum Phase { IDLE = 0, VERIFYING, CONFIRMED, FAILED_KEEP, REVERT_DUE, REVERTING, DONE, SUPERSEDED };
// What to do about "the previous source" when the favourite did not start.
enum Plan {
    PLAN_NONE = 0,            // nothing was loaded before: clear the pending state only
    PLAN_RESTORE_PLAYING,     // play the previous source again
    PLAN_RESTORE_PAUSED,      // play it, then leave it paused
    PLAN_UNRESTORABLE         // there was a source, but it cannot be replayed
};
enum Event { EV_NONE = 0, EV_CONFIRMED, EV_REVERT, EV_FAILED_KEEP, EV_SUPERSEDED };
enum Reason { R_NONE = 0, R_TIMEOUT, R_NOT_PLAYING, R_START_ERROR, R_OTHER_UNKNOWN };
// The previous source, captured on the tap before anything was sent.
struct Prev {
    bool captured   = false;   // the snapshot could be taken (the device lock was obtained)
    bool hadSource  = false;   // something was loaded: a uri or a highlighted tile
    bool wasPlaying = false;
    bool viaTile    = false;   // replayable through the tile it was highlighted on
    int  uriLen     = 0;       // length of the uri kept for a replay by uri (0 when viaTile)
    int  metaLen    = 0;
    int  trackNum   = 0;       // queue position, 0 = unknown
    int  posSec     = 0;
};
inline Plan planFor(const Prev& p) {
    if (!p.captured) return PLAN_UNRESTORABLE;
    if (!p.hadSource) return PLAN_NONE;
    if (!p.viaTile && (p.uriLen <= 0 || p.uriLen > PREV_URI_MAX || p.metaLen < 0 || p.metaLen > PREV_META_MAX))
        return PLAN_UNRESTORABLE;
    return p.wasPlaying ? PLAN_RESTORE_PLAYING : PLAN_RESTORE_PAUSED;
}
struct Obs {
    bool valid        = false;  // a fresh speaker snapshot exists (false: offline / lock busy)
    bool playing      = false;
    bool tappedBest   = false;  // the tapped tile is the best match for the live source
    bool otherStrong  = false;  // a different tile matches clearly (npm::STRONG)
    bool otherIsPrev  = false;  // ... and that tile is the one highlighted before the tap
    bool keyChanged   = false;  // live uri/track/station key differs from the one at the tap
};
class Verifier {
public:
    Phase  phase() const { return ph_; }
    Plan   plan() const { return plan_; }
    Reason reason() const { return reason_; }
    uint32_t generation() const { return gen_; }
    bool   active() const { return ph_ == VERIFYING || ph_ == REVERT_DUE || ph_ == REVERTING; }
    bool   verifying() const { return ph_ == VERIFYING; }
    // A tap on a favourite. Replaces (cancels) any verification in progress.
    // Returns true when an earlier one was still pending.
    bool begin(uint32_t now, uint32_t verifyMs, const Prev& prev, bool alreadyCurrent) {
        const bool replaced = active();
        gen_++;
        ph_ = VERIFYING;
        tBegin_ = now;
        verifyMs_ = verifyMs ? verifyMs : DEFAULT_VERIFY_MS;
        plan_ = planFor(prev);
        alreadyCur_ = alreadyCurrent;
        sawNotPlaying_ = false; playingSeen_ = false; tPlaying_ = now;
        startFailed_ = false;
        revertTried_ = false;
        reason_ = R_NONE;
        return replaced;
    }
    // A newer user action (another tile, play/pause, another source). Drops the
    // verification and with it any revert that has not started yet.
    void cancel() { if (ph_ != IDLE) { gen_++; ph_ = IDLE; } }
    // The play call itself returned an error: no reason to wait out the window.
    void startFailed() { if (ph_ == VERIFYING) startFailed_ = true; }
    // Wrap-safe elapsed milliseconds since the tap.
    uint32_t elapsed(uint32_t now) const { return (uint32_t)(int32_t)(now - tBegin_); }
    Event step(uint32_t now, const Obs& o) {
        if (ph_ != VERIFYING) return EV_NONE;
        if (confirmed(now, o)) { ph_ = CONFIRMED; return EV_CONFIRMED; }
        const bool windowOver = (int32_t)(now - tBegin_) >= (int32_t)verifyMs_;
        if (!windowOver && !startFailed_) return EV_NONE;
        if (startFailed_ && !windowOver) {
            // An error from the play call is final only when the speaker shows no sign
            // of having started it (a container can report an error after it began).
            if (o.valid && o.playing && o.tappedBest && o.keyChanged) return EV_NONE;
        }
        return decide(o);
    }
    // The revert task asks once. False when it is not due or one was already made.
    bool revertStart() {
        if (ph_ != REVERT_DUE || revertTried_) return false;
        revertTried_ = true;
        ph_ = REVERTING;
        return true;
    }
    // The revert is due but the speaker link is down: replaying now would be sent blind.
    // Ends the verification without a revert (the caller reports "Speaker not responding").
    // False when no revert is due.
    bool revertBlockedByLink() {
        if (ph_ != REVERT_DUE || revertTried_) return false;
        revertTried_ = true;
        ph_ = FAILED_KEEP;
        return true;
    }
    // ok = the previous source was started again.
    void revertDone(bool ok) { if (ph_ == REVERTING) { ph_ = ok ? DONE : FAILED_KEEP; } }
    void reset() { *this = Verifier(); }
private:
    bool confirmed(uint32_t now, const Obs& o) {
        if (!o.valid) return false;
        if (!o.playing) { sawNotPlaying_ = true; playingSeen_ = false; return false; }
        if (!o.tappedBest || o.otherStrong) return false;
        if (!alreadyCur_) return o.keyChanged;
        if (o.keyChanged || sawNotPlaying_) return true;
        if (!playingSeen_) { playingSeen_ = true; tPlaying_ = now; }
        return (int32_t)(now - tPlaying_) >= (int32_t)ALREADY_CURRENT_MS;
    }
    Event decide(const Obs& o) {
        if (o.valid && o.playing && !o.tappedBest) {
            // Still the old source: nothing to put back.
            if (!o.keyChanged || o.otherIsPrev) { reason_ = R_TIMEOUT; ph_ = FAILED_KEEP; return EV_FAILED_KEEP; }
            // A different, clearly identified source: someone else (the Sonos app) took over.
            if (o.otherStrong) { ph_ = SUPERSEDED; return EV_SUPERSEDED; }
            reason_ = R_OTHER_UNKNOWN;
        } else {
            reason_ = startFailed_ ? R_START_ERROR : (o.valid && !o.playing ? R_NOT_PLAYING : R_TIMEOUT);
        }
        if (plan_ == PLAN_RESTORE_PLAYING || plan_ == PLAN_RESTORE_PAUSED) { ph_ = REVERT_DUE; return EV_REVERT; }
        ph_ = FAILED_KEEP;
        return EV_FAILED_KEEP;
    }
    Phase    ph_ = IDLE;
    Plan     plan_ = PLAN_NONE;
    Reason   reason_ = R_NONE;
    uint32_t gen_ = 0, tBegin_ = 0, verifyMs_ = DEFAULT_VERIFY_MS, tPlaying_ = 0;
    bool     alreadyCur_ = false, sawNotPlaying_ = false, playingSeen_ = false;
    bool     startFailed_ = false, revertTried_ = false;
};
}  // namespace favv
