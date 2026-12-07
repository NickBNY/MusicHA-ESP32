/**
 * Host tests for include/action_feedback_logic.h
 *
 *     pio test -e native -f test_action_feedback
 *
 * Time is a parameter, so the 8 s and 12 s timeouts run in microseconds and the
 * millis() rollover is just another number.
 */
#include <unity.h>
#include "action_feedback_logic.h"
using namespace action_fb;
void setUp(void) {}
void tearDown(void) {}
static Observation obs(bool playing, uint32_t key = 1) { Observation o; o.playing = playing; o.key = key; return o; }
// Press at t0, then reach WAITING (350 ms) with an observation that does not confirm.
static void toWaiting(Machine& m, uint32_t t0, const Observation& o) {
    TEST_ASSERT_EQUAL(PRESSED, m.update(t0 + 349, o));
    TEST_ASSERT_EQUAL(WAITING, m.update(t0 + 350, o));
}
void test_begin_enters_pressed_once(void) {
    Machine m;
    TEST_ASSERT_EQUAL(IDLE, m.phase());
    m.begin(1000, PLAY, 0, false);
    TEST_ASSERT_EQUAL(PRESSED, m.phase());
    TEST_ASSERT_TRUE(m.entered(PRESSED));
    TEST_ASSERT_FALSE(m.entered(PRESSED));
}
void test_play_confirms(void) {
    Machine m; m.begin(0, PLAY, 0, false);
    toWaiting(m, 0, obs(false));
    TEST_ASSERT_TRUE(m.entered(WAITING));
    TEST_ASSERT_EQUAL(WAITING, m.update(1000, obs(false)));
    TEST_ASSERT_EQUAL(CONFIRMED, m.update(1200, obs(true)));
    TEST_ASSERT_TRUE(m.entered(CONFIRMED));
}
void test_pause_confirms(void) {
    Machine m; m.begin(0, PAUSE, 0, false);
    toWaiting(m, 0, obs(true));
    TEST_ASSERT_EQUAL(CONFIRMED, m.update(900, obs(false)));
}
void test_fast_speaker_does_not_cut_ripple(void) {
    Machine m; m.begin(0, PLAY, 0, false);
    TEST_ASSERT_EQUAL(PRESSED, m.update(100, obs(true)));
    TEST_ASSERT_EQUAL(CONFIRMED, m.update(350, obs(true)));
}
void test_start_confirms_on_key_change(void) {
    Machine m; m.begin(0, START, 7, false);
    toWaiting(m, 0, obs(true, 7));
    TEST_ASSERT_EQUAL(WAITING, m.update(2000, obs(false, 9)));   // key changed but not playing
    TEST_ASSERT_EQUAL(CONFIRMED, m.update(3000, obs(true, 9)));
}
void test_start_same_key_times_out(void) {
    Machine m; m.begin(0, START, 7, false);
    toWaiting(m, 0, obs(true, 7));
    TEST_ASSERT_EQUAL(WAITING, m.update(11999, obs(true, 7)));
    TEST_ASSERT_EQUAL(FAILED, m.update(12000, obs(true, 7)));
    TEST_ASSERT_TRUE(m.entered(FAILED));
}
void test_already_current_playing_500ms(void) {
    Machine m; m.begin(0, START, 7, true);
    toWaiting(m, 0, obs(true, 7));
    // first playing sighting is the WAITING entry at 350 ms; the 500 ms clock starts there
    TEST_ASSERT_EQUAL(WAITING, m.update(849, obs(true, 7)));
    TEST_ASSERT_EQUAL(CONFIRMED, m.update(850, obs(true, 7)));
}
void test_already_current_after_not_playing_sighting(void) {
    Machine m; m.begin(0, START, 7, true);
    toWaiting(m, 0, obs(false, 7));
    TEST_ASSERT_EQUAL(WAITING, m.update(800, obs(false, 7)));
    TEST_ASSERT_EQUAL(CONFIRMED, m.update(1200, obs(true, 7)));
}
void test_toggle_timeout_boundary(void) {
    Machine m; m.begin(0, PLAY, 0, false);
    toWaiting(m, 0, obs(false));
    TEST_ASSERT_EQUAL(WAITING, m.update(7999, obs(false)));
    TEST_ASSERT_EQUAL(FAILED, m.update(8000, obs(false)));
}
void test_start_timeout_boundary_not_8s(void) {
    Machine m; m.begin(0, START, 3, false);
    toWaiting(m, 0, obs(false, 3));
    TEST_ASSERT_EQUAL(WAITING, m.update(8000, obs(false, 3)));
}
void test_restart_while_busy(void) {
    Machine m; m.begin(0, PLAY, 0, false);
    toWaiting(m, 0, obs(false));
    m.begin(5000, PAUSE, 0, false);
    TEST_ASSERT_EQUAL(PRESSED, m.phase());
    TEST_ASSERT_TRUE(m.entered(PRESSED));
    TEST_ASSERT_FALSE(m.entered(WAITING));        // old one-shot flags are gone
    TEST_ASSERT_EQUAL(PRESSED, m.update(5349, obs(true)));
    // timeout counts from the new press: 5000 + 8000
    TEST_ASSERT_EQUAL(WAITING, m.update(12999, obs(true)));
    TEST_ASSERT_EQUAL(FAILED, m.update(13000, obs(true)));
}
void test_already_playing_stale_does_not_confirm_pause(void) {
    // PAUSE pressed while playing: the still-playing observation must not confirm.
    Machine m; m.begin(0, PAUSE, 0, false);
    toWaiting(m, 0, obs(true));
    TEST_ASSERT_EQUAL(WAITING, m.update(2000, obs(true)));
}
void test_expiry_to_idle(void) {
    Machine m; m.begin(0, PLAY, 0, false);
    toWaiting(m, 0, obs(false));
    TEST_ASSERT_EQUAL(CONFIRMED, m.update(1000, obs(true)));
    TEST_ASSERT_EQUAL(CONFIRMED, m.update(1699, obs(true)));
    TEST_ASSERT_EQUAL(IDLE, m.update(1700, obs(true)));
    Machine f; f.begin(0, PLAY, 0, false);
    toWaiting(f, 0, obs(false));
    TEST_ASSERT_EQUAL(FAILED, f.update(8000, obs(false)));
    TEST_ASSERT_EQUAL(FAILED, f.update(9799, obs(false)));
    TEST_ASSERT_EQUAL(IDLE, f.update(9800, obs(false)));
}
void test_millis_wrap(void) {
    const uint32_t t0 = 0xFFFFFF00u;                // 256 ms before the wrap
    Machine m; m.begin(t0, PLAY, 0, false);
    TEST_ASSERT_EQUAL(PRESSED, m.update(t0 + 349, obs(false)));
    TEST_ASSERT_EQUAL(WAITING, m.update(t0 + 350, obs(false)));
    TEST_ASSERT_EQUAL(WAITING, m.update(t0 + 7999, obs(false)));
    TEST_ASSERT_EQUAL(FAILED, m.update(t0 + 8000, obs(false)));
}
void test_reject_before_match_fails_early(void) {
    Machine m; m.begin(0, PAUSE, 0, false);
    Observation o = obs(true); o.rejected = true;
    TEST_ASSERT_EQUAL(PRESSED, m.update(349, o));    // the ripple is never cut short
    TEST_ASSERT_EQUAL(FAILED, m.update(350, o));     // well before the 8 s timeout
    TEST_ASSERT_TRUE(m.entered(FAILED));
}
void test_match_beats_reject(void) {
    Machine m; m.begin(0, PAUSE, 0, false);
    Observation o = obs(false); o.rejected = true;   // already paused: 500, but matches
    TEST_ASSERT_EQUAL(CONFIRMED, m.update(350, o));
}
void test_not_rejected_waits_for_timeout(void) {
    Machine m; m.begin(0, PLAY, 0, false);
    toWaiting(m, 0, obs(false));
    TEST_ASSERT_EQUAL(WAITING, m.update(7999, obs(false)));
}
void test_key_of(void) {
    TEST_ASSERT_EQUAL_UINT32(keyOf("a", "b", "c"), keyOf("a", "b", "c"));
    TEST_ASSERT_TRUE(keyOf("a", "b", "") != keyOf("a", "b", "station"));
    TEST_ASSERT_TRUE(keyOf("a", "b", "c") != keyOf("a", "x", "c"));
    (void)keyOf(nullptr, nullptr, nullptr);
}
int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_begin_enters_pressed_once);
    RUN_TEST(test_play_confirms);
    RUN_TEST(test_pause_confirms);
    RUN_TEST(test_fast_speaker_does_not_cut_ripple);
    RUN_TEST(test_start_confirms_on_key_change);
    RUN_TEST(test_start_same_key_times_out);
    RUN_TEST(test_already_current_playing_500ms);
    RUN_TEST(test_already_current_after_not_playing_sighting);
    RUN_TEST(test_toggle_timeout_boundary);
    RUN_TEST(test_start_timeout_boundary_not_8s);
    RUN_TEST(test_restart_while_busy);
    RUN_TEST(test_already_playing_stale_does_not_confirm_pause);
    RUN_TEST(test_expiry_to_idle);
    RUN_TEST(test_millis_wrap);
    RUN_TEST(test_key_of);
    RUN_TEST(test_reject_before_match_fails_early);
    RUN_TEST(test_match_beats_reject);
    RUN_TEST(test_not_rejected_waits_for_timeout);
    return UNITY_END();
}
