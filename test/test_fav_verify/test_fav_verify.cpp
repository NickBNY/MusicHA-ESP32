/**
 * Host tests for include/fav_verify_logic.h and the verify mode of
 * include/action_feedback_logic.h
 *
 *     pio test -e native -f test_fav_verify
 */
#include <unity.h>
#include "fav_verify_logic.h"
#include "action_feedback_logic.h"
using namespace favv;
void setUp(void) {}
void tearDown(void) {}
static const uint32_t W = 20000;
static Prev prevPlaying() { Prev p; p.captured = true; p.hadSource = true; p.wasPlaying = true; p.viaTile = true; p.trackNum = 3; p.posSec = 42; return p; }
static Obs oldPlaying()   { Obs o; o.valid = true; o.playing = true; return o; }                  // still the old source
static Obs newPlaying()   { Obs o = oldPlaying(); o.tappedBest = true; o.keyChanged = true; return o; }
static Obs notPlaying()   { Obs o; o.valid = true; return o; }
void test_confirmed_at_3s(void) {
    Verifier v; v.begin(1000, W, prevPlaying(), false);
    TEST_ASSERT_EQUAL(EV_NONE, v.step(1500, oldPlaying()));
    TEST_ASSERT_EQUAL(EV_CONFIRMED, v.step(4000, newPlaying()));
    TEST_ASSERT_EQUAL(CONFIRMED, v.phase());
    TEST_ASSERT_EQUAL(EV_NONE, v.step(30000, notPlaying()));          // final: nothing more happens
}
void test_confirmed_at_19_9s(void) {
    Verifier v; v.begin(0, W, prevPlaying(), false);
    TEST_ASSERT_EQUAL(EV_NONE, v.step(19899, notPlaying()));
    TEST_ASSERT_EQUAL(EV_CONFIRMED, v.step(19900, newPlaying()));
}
void test_timeout_at_20s_reverts(void) {
    Verifier v; v.begin(0, W, prevPlaying(), false);
    TEST_ASSERT_EQUAL(EV_NONE, v.step(19999, notPlaying()));
    TEST_ASSERT_EQUAL(EV_REVERT, v.step(20000, notPlaying()));
    TEST_ASSERT_EQUAL(REVERT_DUE, v.phase());
    TEST_ASSERT_EQUAL(PLAN_RESTORE_PLAYING, v.plan());
    TEST_ASSERT_EQUAL(R_NOT_PLAYING, v.reason());
    TEST_ASSERT_TRUE(v.revertStart());
    TEST_ASSERT_FALSE(v.revertStart());                                 // one attempt only
    v.revertDone(true);
    TEST_ASSERT_EQUAL(DONE, v.phase());
}
void test_speaker_reports_paused(void) {
    Verifier v; v.begin(0, W, prevPlaying(), false);
    TEST_ASSERT_EQUAL(EV_NONE, v.step(5000, notPlaying()));            // paused is not confirmation
    TEST_ASSERT_EQUAL(EV_REVERT, v.step(W, notPlaying()));
    TEST_ASSERT_EQUAL(R_NOT_PLAYING, v.reason());
}
void test_speaker_reports_another_source(void) {
    // Identified as a different tile (not the one before the tap): someone else took over.
    Verifier v; v.begin(0, W, prevPlaying(), false);
    Obs o = oldPlaying(); o.keyChanged = true; o.otherStrong = true;
    TEST_ASSERT_EQUAL(EV_NONE, v.step(10000, o));                      // not decided before the window ends
    TEST_ASSERT_EQUAL(EV_SUPERSEDED, v.step(W, o));
    TEST_ASSERT_EQUAL(SUPERSEDED, v.phase());
    TEST_ASSERT_FALSE(v.revertStart());
    // Unidentified different source: treated as a failure, and restored.
    Verifier u; u.begin(0, W, prevPlaying(), false);
    Obs q = oldPlaying(); q.keyChanged = true;
    TEST_ASSERT_EQUAL(EV_REVERT, u.step(W, q));
    TEST_ASSERT_EQUAL(R_OTHER_UNKNOWN, u.reason());
}
void test_still_the_old_source_is_not_restarted(void) {
    Verifier v; v.begin(0, W, prevPlaying(), false);
    Obs o = oldPlaying(); o.otherStrong = true; o.otherIsPrev = true; o.keyChanged = true;   // old tile, next track
    TEST_ASSERT_EQUAL(EV_FAILED_KEEP, v.step(W, o));
    Verifier u; u.begin(0, W, prevPlaying(), false);
    TEST_ASSERT_EQUAL(EV_FAILED_KEEP, u.step(W, oldPlaying()));         // key unchanged
    TEST_ASSERT_FALSE(u.revertStart());
}
void test_another_tap_cancels_the_window(void) {
    Verifier v; v.begin(0, W, prevPlaying(), false);
    const uint32_t g = v.generation();
    TEST_ASSERT_TRUE(v.begin(5000, W, prevPlaying(), false));          // a second favourite
    TEST_ASSERT_TRUE(v.generation() != g);
    TEST_ASSERT_EQUAL(EV_NONE, v.step(20000, notPlaying()));           // the first window is gone
    TEST_ASSERT_EQUAL(EV_REVERT, v.step(25000, notPlaying()));         // the second runs from its own tap
    // A cancel after the revert is due stops it before it starts.
    v.cancel();
    TEST_ASSERT_FALSE(v.revertStart());
    TEST_ASSERT_EQUAL(IDLE, v.phase());
    TEST_ASSERT_FALSE(v.begin(0, W, prevPlaying(), false));            // nothing pending: not "replaced"
}
void test_previous_was_paused(void) {
    Prev p = prevPlaying(); p.wasPlaying = false;
    Verifier v; v.begin(0, W, p, false);
    TEST_ASSERT_EQUAL(EV_REVERT, v.step(W, notPlaying()));
    TEST_ASSERT_EQUAL(PLAN_RESTORE_PAUSED, v.plan());
}
void test_previous_was_nothing(void) {
    Prev p; p.captured = true;                                          // nothing loaded
    Verifier v; v.begin(0, W, p, false);
    TEST_ASSERT_EQUAL(PLAN_NONE, v.plan());
    TEST_ASSERT_EQUAL(EV_FAILED_KEEP, v.step(W, notPlaying()));
    TEST_ASSERT_FALSE(v.revertStart());
}
void test_previous_snapshot_invalid_or_too_large(void) {
    Prev a; a.captured = true; a.hadSource = true; a.wasPlaying = true; a.uriLen = PREV_URI_MAX + 1;
    TEST_ASSERT_EQUAL(PLAN_UNRESTORABLE, planFor(a));
    Prev b = a; b.uriLen = 100; b.metaLen = PREV_META_MAX + 1;
    TEST_ASSERT_EQUAL(PLAN_UNRESTORABLE, planFor(b));
    Prev c = a; c.uriLen = 0;
    TEST_ASSERT_EQUAL(PLAN_UNRESTORABLE, planFor(c));
    Prev d = a; d.uriLen = PREV_URI_MAX; d.metaLen = PREV_META_MAX;
    TEST_ASSERT_EQUAL(PLAN_RESTORE_PLAYING, planFor(d));               // exactly at the limit is fine
    TEST_ASSERT_EQUAL(PLAN_UNRESTORABLE, planFor(Prev()));             // never captured
    Verifier v; v.begin(0, W, a, false);
    TEST_ASSERT_EQUAL(EV_FAILED_KEEP, v.step(W, notPlaying()));        // reported, not restored
}
void test_millis_wrap(void) {
    const uint32_t t0 = 0xFFFFD000u;                                    // 12 288 ms before the wrap
    Verifier v; v.begin(t0, W, prevPlaying(), false);
    TEST_ASSERT_EQUAL(EV_NONE, v.step(t0 + 19999u, notPlaying()));      // wraps past zero
    TEST_ASSERT_EQUAL(EV_REVERT, v.step(t0 + 20000u, notPlaying()));
    Verifier c; c.begin(t0, W, prevPlaying(), false);
    TEST_ASSERT_EQUAL(EV_CONFIRMED, c.step(t0 + 15000u, newPlaying()));
}
void test_already_current_confirms_after_500ms_playing(void) {
    Verifier v; v.begin(0, W, prevPlaying(), true);
    Obs o = oldPlaying(); o.tappedBest = true;                          // same source: the key cannot change
    TEST_ASSERT_EQUAL(EV_NONE, v.step(1000, o));
    TEST_ASSERT_EQUAL(EV_NONE, v.step(1499, o));
    TEST_ASSERT_EQUAL(EV_CONFIRMED, v.step(1500, o));
}
void test_start_error_fails_early_unless_it_started(void) {
    Verifier v; v.begin(0, W, prevPlaying(), false);
    v.startFailed();
    TEST_ASSERT_EQUAL(EV_REVERT, v.step(1500, notPlaying()));
    TEST_ASSERT_EQUAL(R_START_ERROR, v.reason());
    Verifier u; u.begin(0, W, prevPlaying(), false);
    u.startFailed();
    TEST_ASSERT_EQUAL(EV_CONFIRMED, u.step(1500, newPlaying()));        // an error that did start it
}
void test_offline_still_one_revert_attempt(void) {
    Verifier v; v.begin(0, W, prevPlaying(), false);
    Obs off;                                                            // valid = false
    TEST_ASSERT_EQUAL(EV_NONE, v.step(10000, off));
    TEST_ASSERT_EQUAL(EV_REVERT, v.step(W, off));
    TEST_ASSERT_TRUE(v.revertStart());
    v.revertDone(false);                                                // the speaker did not answer
    TEST_ASSERT_EQUAL(FAILED_KEEP, v.phase());
    TEST_ASSERT_FALSE(v.revertStart());                                 // no loop
}
// ── action_feedback_logic.h verify mode ──────────────────────────────────────
void test_feedback_verify_waits_for_the_caller(void) {
    action_fb::Machine m; action_fb::Observation o; o.playing = true; o.key = 99;
    m.beginVerify(0, W);
    TEST_ASSERT_TRUE(m.verifying());
    TEST_ASSERT_EQUAL(action_fb::PRESSED, m.update(100, o));
    TEST_ASSERT_EQUAL(action_fb::WAITING, m.update(350, o));            // playing with a new key does not confirm
    TEST_ASSERT_EQUAL(action_fb::WAITING, m.update(12000, o));          // nor does the old 12 s timeout fire
    TEST_ASSERT_EQUAL(action_fb::WAITING, m.update(W + 2999, o));
    TEST_ASSERT_EQUAL(action_fb::FAILED, m.update(W + 3000, o));        // safety net
}
void test_feedback_verify_resolve(void) {
    action_fb::Machine m; action_fb::Observation o; o.playing = false; o.key = 0;
    m.beginVerify(0, W);
    m.update(350, o);
    m.resolve(3000, true);
    TEST_ASSERT_EQUAL(action_fb::CONFIRMED, m.phase());
    action_fb::Machine f; f.beginVerify(0, W);
    f.resolve(100, false);                                              // during the ripple: applied at WAITING
    TEST_ASSERT_EQUAL(action_fb::PRESSED, f.phase());
    TEST_ASSERT_EQUAL(action_fb::FAILED, f.update(350, o));
    action_fb::Machine n; n.begin(0, action_fb::START, 0, false);
    n.resolve(10, true);                                                // not in verify mode: ignored
    TEST_ASSERT_EQUAL(action_fb::PRESSED, n.phase());
}
// Combined with the link-down grey-out (transport_link_logic.h): a revert never goes out blind.
void test_revert_blocked_while_link_down(void) {
    Verifier v; v.begin(0, W, prevPlaying(), false);
    TEST_ASSERT_EQUAL(EV_REVERT, v.step(W, notPlaying()));
    TEST_ASSERT_TRUE(v.revertBlockedByLink());
    TEST_ASSERT_EQUAL(FAILED_KEEP, v.phase());
    TEST_ASSERT_FALSE(v.revertStart());                                // no later attempt either
    TEST_ASSERT_FALSE(v.revertBlockedByLink());
}
void test_revert_block_only_when_due(void) {
    Verifier v; v.begin(0, W, prevPlaying(), false);
    TEST_ASSERT_FALSE(v.revertBlockedByLink());                        // still verifying
    TEST_ASSERT_EQUAL(EV_CONFIRMED, v.step(3000, newPlaying()));
    TEST_ASSERT_FALSE(v.revertBlockedByLink());
}
void test_link_down_mid_window_then_tap_again(void) {
    Verifier v; v.begin(0, W, prevPlaying(), false);
    Obs off; off.valid = false;                                        // stale snapshot while the link is down
    TEST_ASSERT_EQUAL(EV_NONE, v.step(5000, off));
    TEST_ASSERT_EQUAL(EV_REVERT, v.step(W, off));
    TEST_ASSERT_TRUE(v.revertBlockedByLink());
    TEST_ASSERT_FALSE(v.begin(W + 100, W, prevPlaying(), false));      // a new tap starts clean
    TEST_ASSERT_EQUAL(VERIFYING, v.phase());
}
void test_feedback_machine_serves_play_after_failed_verify(void) {
    action_fb::Machine m; m.beginVerify(0, W);
    m.update(350, action_fb::Observation());
    m.resolve(400, false);                                             // "Speaker not responding"
    TEST_ASSERT_EQUAL(action_fb::FAILED, m.update(401, action_fb::Observation()));
    m.reset();
    m.begin(5000, action_fb::PAUSE, 0, false);                         // the play button right after
    TEST_ASSERT_EQUAL(action_fb::PRESSED, m.phase());
}
int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_confirmed_at_3s);
    RUN_TEST(test_confirmed_at_19_9s);
    RUN_TEST(test_timeout_at_20s_reverts);
    RUN_TEST(test_speaker_reports_paused);
    RUN_TEST(test_speaker_reports_another_source);
    RUN_TEST(test_still_the_old_source_is_not_restarted);
    RUN_TEST(test_another_tap_cancels_the_window);
    RUN_TEST(test_previous_was_paused);
    RUN_TEST(test_previous_was_nothing);
    RUN_TEST(test_previous_snapshot_invalid_or_too_large);
    RUN_TEST(test_millis_wrap);
    RUN_TEST(test_already_current_confirms_after_500ms_playing);
    RUN_TEST(test_start_error_fails_early_unless_it_started);
    RUN_TEST(test_offline_still_one_revert_attempt);
    RUN_TEST(test_feedback_verify_waits_for_the_caller);
    RUN_TEST(test_feedback_verify_resolve);
    RUN_TEST(test_revert_blocked_while_link_down);
    RUN_TEST(test_revert_block_only_when_due);
    RUN_TEST(test_link_down_mid_window_then_tap_again);
    RUN_TEST(test_feedback_machine_serves_play_after_failed_verify);
    return UNITY_END();
}
