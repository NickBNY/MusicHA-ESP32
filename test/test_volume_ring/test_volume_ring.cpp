/**
 * Host tests for include/ui_volume_ring_logic.h
 *
 *     pio test -e native -f test_volume_ring
 *
 * The ring turns a finger position into a volume, so what is tested is what goes
 * wrong with a thumb on a circle: the dead zone at the gap, a drag that wraps from
 * 100 to 0, jitter, a send rate that floods the speaker, a target cycle that gets
 * stuck, and a confirmation that never arrives or never clears.
 */
#include <unity.h>
#include <stdint.h>
#include "ui_volume_ring_logic.h"
using namespace vring;
void setUp(void) {}
void tearDown(void) {}
// ── angle and mapping ────────────────────────────────────────────────────────
void test_angle_quadrants(void) {
    TEST_ASSERT_FLOAT_WITHIN(0.01f, 0.0f,   angleDeg(1, 0));     // 3 o'clock
    TEST_ASSERT_FLOAT_WITHIN(0.01f, 90.0f,  angleDeg(0, 1));     // 6 o'clock, y down
    TEST_ASSERT_FLOAT_WITHIN(0.01f, 180.0f, angleDeg(-1, 0));    // 9 o'clock
    TEST_ASSERT_FLOAT_WITHIN(0.01f, 270.0f, angleDeg(0, -1));    // 12 o'clock
    TEST_ASSERT_FLOAT_WITHIN(0.01f, 135.0f, angleDeg(-1, 1));    // bottom left
    TEST_ASSERT_FLOAT_WITHIN(0.01f, 45.0f,  angleDeg(1, 1));     // bottom right
}
void test_angle_always_in_range(void) {
    for (int dx = -3; dx <= 3; dx++)
        for (int dy = -3; dy <= 3; dy++) {
            if (!dx && !dy) continue;
            const float a = angleDeg((float)dx, (float)dy);
            TEST_ASSERT_TRUE(a >= 0.0f && a < 360.0f);
        }
}
void test_value_at_known_angles(void) {
    TEST_ASSERT_EQUAL_INT(0,   valueFromAngle(135.0f, -1));
    TEST_ASSERT_EQUAL_INT(17,  valueFromAngle(180.0f, -1));
    TEST_ASSERT_EQUAL_INT(50,  valueFromAngle(270.0f, -1));
    TEST_ASSERT_EQUAL_INT(83,  valueFromAngle(0.0f, -1));
    TEST_ASSERT_EQUAL_INT(100, valueFromAngle(45.0f, -1));
}
void test_sweep_is_monotonic_and_clamped(void) {
    int last = -1;
    for (int a = 0; a <= 270; a++) {
        const int v = valueFromAngle(fmodf(135.0f + (float)a, 360.0f), -1);
        TEST_ASSERT_TRUE(v >= 0 && v <= 100);
        TEST_ASSERT_TRUE(v >= last);
        last = v;
    }
    TEST_ASSERT_EQUAL_INT(100, last);
}
void test_gap_first_touch_goes_to_nearer_end(void) {
    TEST_ASSERT_EQUAL_INT(100, valueFromAngle(60.0f, -1));    // just past the 100 end
    TEST_ASSERT_EQUAL_INT(0,   valueFromAngle(120.0f, -1));   // just before the 0 end
}
void test_gap_dead_zone_uses_previous_side(void) {
    TEST_ASSERT_EQUAL_INT(100, valueFromAngle(90.0f, 80));
    TEST_ASSERT_EQUAL_INT(0,   valueFromAngle(90.0f, 20));
    TEST_ASSERT_EQUAL_INT(100, valueFromAngle(60.0f, 50));    // prev >= 50 -> 100
    TEST_ASSERT_EQUAL_INT(0,   valueFromAngle(120.0f, 49));   // prev < 50 -> 0
}
void test_custom_start_and_sweep(void) {
    // A quarter ring starting at 0 degrees.
    TEST_ASSERT_EQUAL_INT(50,  valueFromAngle(45.0f, -1, 0.0f, 90.0f));
    TEST_ASSERT_EQUAL_INT(100, valueFromAngle(90.0f, -1, 0.0f, 90.0f));
}
// ── jump guard, jitter, no wrap ──────────────────────────────────────────────
void test_no_wrap_from_100_to_0(void) {
    // Finger slides past the 100 end and across the gap onto the 0 end.
    int v = valueFromAngle(45.0f, 98);
    TEST_ASSERT_EQUAL_INT(100, v);
    v = valueFromAngle(90.0f, v);
    TEST_ASSERT_EQUAL_INT(100, v);
    v = valueFromAngle(135.0f, v);     // raw 0, but a 100 -> 0 step is a jump
    TEST_ASSERT_EQUAL_INT(100, v);
}
void test_no_wrap_from_0_to_100(void) {
    TEST_ASSERT_EQUAL_INT(0, valueFromAngle(45.0f, 3));       // raw 100, prev near 0
}
void test_jump_guard_clamps_to_nearest_end(void) {
    TEST_ASSERT_EQUAL_INT(0,   valueFromAngle(0.0f, 10));     // raw 83, step 73
    TEST_ASSERT_EQUAL_INT(100, valueFromAngle(180.0f, 90));   // raw 17, step 73
    TEST_ASSERT_EQUAL_INT(0,   valueFromAngle(270.0f, 9));    // raw 50, step 41
}
void test_step_of_exactly_limit_is_allowed(void) {
    TEST_ASSERT_EQUAL_INT(50, valueFromAngle(270.0f, 10));    // step 40 is not a jump
}
void test_jitter_is_ignored(void) {
    TEST_ASSERT_EQUAL_INT(50, valueFromAngle(272.7f, 50));    // raw 51
    TEST_ASSERT_EQUAL_INT(50, valueFromAngle(267.3f, 50));    // raw 49
}
void test_change_of_two_passes(void) {
    TEST_ASSERT_EQUAL_INT(52, valueFromAngle(275.4f, 50));    // raw 52
}
void test_ends_are_never_swallowed_by_jitter(void) {
    TEST_ASSERT_EQUAL_INT(100, valueFromAngle(45.0f, 99));
    TEST_ASSERT_EQUAL_INT(0,   valueFromAngle(135.0f, 1));
}
// ── hit zone ─────────────────────────────────────────────────────────────────
void test_ring_hit_zone(void) {
    TEST_ASSERT_TRUE(ringHit(60.0f, 0.0f, 60.0f, 74.0f, 6.0f, 10.0f));     // inner edge
    TEST_ASSERT_TRUE(ringHit(54.0f, 0.0f, 60.0f, 74.0f, 6.0f, 10.0f));     // inner slop
    TEST_ASSERT_FALSE(ringHit(53.0f, 0.0f, 60.0f, 74.0f, 6.0f, 10.0f));
    TEST_ASSERT_TRUE(ringHit(84.0f, 0.0f, 60.0f, 74.0f, 6.0f, 10.0f));     // outer slop
    TEST_ASSERT_FALSE(ringHit(85.0f, 0.0f, 60.0f, 74.0f, 6.0f, 10.0f));
    TEST_ASSERT_FALSE(ringHit(0.0f, 0.0f, 60.0f, 74.0f, 6.0f, 10.0f));     // centre is not the ring
}
void test_ring_hit_single_slop(void) {
    TEST_ASSERT_TRUE(ringHit(0.0f, 80.0f, 60.0f, 74.0f, 6.0f));
    TEST_ASSERT_FALSE(ringHit(0.0f, 81.0f, 60.0f, 74.0f, 6.0f));
}
// ── throttle ─────────────────────────────────────────────────────────────────
void test_throttle_first_send_is_immediate(void) {
    Throttle t; int out = -1;
    t.push(10);
    TEST_ASSERT_TRUE(t.ready(1000, out));
    TEST_ASSERT_EQUAL_INT(10, out);
}
void test_throttle_holds_then_sends_trailing_value(void) {
    Throttle t; int out = -1;
    t.push(10); TEST_ASSERT_TRUE(t.ready(1000, out));
    t.push(20); TEST_ASSERT_FALSE(t.ready(1050, out));
    t.push(30); TEST_ASSERT_FALSE(t.ready(1119, out));
    TEST_ASSERT_TRUE(t.ready(1120, out));
    TEST_ASSERT_EQUAL_INT(30, out);                       // newest wins
    TEST_ASSERT_FALSE(t.ready(1500, out));                // nothing pending
}
void test_throttle_flush_on_release(void) {
    Throttle t; int out = -1;
    t.push(10); TEST_ASSERT_TRUE(t.ready(1000, out));
    t.push(77);
    TEST_ASSERT_TRUE(t.flush(1010, out));
    TEST_ASSERT_EQUAL_INT(77, out);
    TEST_ASSERT_FALSE(t.flush(1011, out));
}
void test_throttle_survives_millis_wrap(void) {
    Throttle t; int out = -1;
    t.push(1); TEST_ASSERT_TRUE(t.ready(0xFFFFFFF0u, out));
    t.push(2); TEST_ASSERT_FALSE(t.ready(0x00000010u, out));   // 32 ms later
    TEST_ASSERT_TRUE(t.ready(0x00000080u, out));               // 144 ms later
}
void test_throttle_reset(void) {
    Throttle t; int out = -1;
    t.push(1); TEST_ASSERT_TRUE(t.ready(1000, out));
    t.reset();
    t.push(2); TEST_ASSERT_TRUE(t.ready(1001, out));
}
// ── target cycle ─────────────────────────────────────────────────────────────
void test_cycle_group_members_group(void) {
    TargetCycle c; c.setCount(3, 0);
    TEST_ASSERT_EQUAL_INT(TargetCycle::GROUP, c.current());
    TEST_ASSERT_EQUAL_INT(0, c.next(10));
    TEST_ASSERT_EQUAL_INT(1, c.next(20));
    TEST_ASSERT_EQUAL_INT(2, c.next(30));
    TEST_ASSERT_EQUAL_INT(TargetCycle::GROUP, c.next(40));
    TEST_ASSERT_EQUAL_INT(0, c.next(50));
}
void test_cycle_single_speaker_does_not_cycle(void) {
    TargetCycle c; c.setCount(1, 0);
    TEST_ASSERT_EQUAL_INT(0, c.current());
    TEST_ASSERT_EQUAL_INT(0, c.next(10));
    TEST_ASSERT_EQUAL_INT(0, c.next(20));
    TEST_ASSERT_FALSE(c.tick(100000));
    TEST_ASSERT_EQUAL_INT(0, c.current());
}
void test_cycle_no_speakers_is_group(void) {
    TargetCycle c; c.setCount(0, 0);
    TEST_ASSERT_EQUAL_INT(TargetCycle::GROUP, c.current());
    TEST_ASSERT_EQUAL_INT(TargetCycle::GROUP, c.next(10));
}
void test_cycle_returns_to_group_after_8s(void) {
    TargetCycle c; c.setCount(3, 0);
    c.next(1000);
    TEST_ASSERT_FALSE(c.tick(8999));
    TEST_ASSERT_EQUAL_INT(0, c.current());
    TEST_ASSERT_TRUE(c.tick(9000));
    TEST_ASSERT_EQUAL_INT(TargetCycle::GROUP, c.current());
    TEST_ASSERT_FALSE(c.tick(20000));                      // already home
}
void test_cycle_touch_postpones_return(void) {
    TargetCycle c; c.setCount(3, 0);
    c.next(1000);
    c.touch(8000);
    TEST_ASSERT_FALSE(c.tick(9000));
    TEST_ASSERT_TRUE(c.tick(16000));
}
void test_cycle_return_survives_millis_wrap(void) {
    TargetCycle c; c.setCount(2, 0);
    c.next(0xFFFFF000u);
    TEST_ASSERT_FALSE(c.tick(0x00000100u));               // 4.4 s later
    TEST_ASSERT_TRUE(c.tick(0x00001F00u));                // > 8 s later
}
void test_cycle_count_shrinks_under_the_cursor(void) {
    TargetCycle c; c.setCount(4, 0);
    c.next(1); c.next(2); c.next(3);                      // on speaker 2
    c.setCount(2, 4);                                     // two left
    TEST_ASSERT_EQUAL_INT(TargetCycle::GROUP, c.current());
}
// ── volume confirmation ──────────────────────────────────────────────────────
void test_volconfirm_idle_until_begun(void) {
    VolConfirm v;
    TEST_ASSERT_EQUAL_INT(VolConfirm::IDLE, v.update(0, 50, true));
    TEST_ASSERT_FALSE(v.busy());
}
void test_volconfirm_pending_then_confirmed_then_idle(void) {
    VolConfirm v; v.begin(1000, 40);
    TEST_ASSERT_EQUAL_INT(VolConfirm::PENDING, v.update(1100, 30, true));
    TEST_ASSERT_EQUAL_INT(VolConfirm::CONFIRMED, v.update(1200, 40, true));
    TEST_ASSERT_EQUAL_INT(VolConfirm::CONFIRMED, v.update(1200 + action_fb::CONFIRMED_MS - 1, 40, true));
    TEST_ASSERT_EQUAL_INT(VolConfirm::IDLE, v.update(1200 + action_fb::CONFIRMED_MS, 40, true));
}
void test_volconfirm_tolerance_of_one(void) {
    VolConfirm v; v.begin(0, 40);
    TEST_ASSERT_EQUAL_INT(VolConfirm::CONFIRMED, v.update(10, 41, true));
}
void test_volconfirm_unknown_never_confirms(void) {
    VolConfirm v; v.begin(0, 40);
    TEST_ASSERT_EQUAL_INT(VolConfirm::PENDING, v.update(10, 40, false));
}
void test_volconfirm_times_out_at_6s_then_clears(void) {
    VolConfirm v; v.begin(0, 40);
    TEST_ASSERT_EQUAL_INT(VolConfirm::PENDING, v.update(5999, 10, true));
    TEST_ASSERT_EQUAL_INT(VolConfirm::FAILED, v.update(6000, 10, true));
    TEST_ASSERT_EQUAL_INT(VolConfirm::FAILED, v.update(6000 + action_fb::FAILED_MS - 1, 40, true));
    TEST_ASSERT_EQUAL_INT(VolConfirm::IDLE, v.update(6000 + action_fb::FAILED_MS, 40, true));
}
void test_volconfirm_new_target_restarts_wait(void) {
    VolConfirm v; v.begin(0, 40);
    v.begin(5000, 60);
    TEST_ASSERT_EQUAL_INT(VolConfirm::PENDING, v.update(6500, 10, true));   // 1.5 s into the new wait
    TEST_ASSERT_EQUAL_INT(VolConfirm::FAILED, v.update(11000, 10, true));
}
void test_volconfirm_survives_millis_wrap(void) {
    VolConfirm v; v.begin(0xFFFFFF00u, 40);
    TEST_ASSERT_EQUAL_INT(VolConfirm::PENDING, v.update(0x00000100u, 10, true));     // 512 ms
    TEST_ASSERT_EQUAL_INT(VolConfirm::FAILED, v.update(0x00001800u, 10, true));      // > 6 s
}
void test_volconfirm_reset(void) {
    VolConfirm v; v.begin(0, 40);
    v.reset();
    TEST_ASSERT_FALSE(v.busy());
}
// ── ring feedback (visual state machine) ─────────────────────────────────────
void test_fb_drag_shows_value_at_once(void) {
    RingFeedback f;
    f.drag(100, 37);
    TEST_ASSERT_EQUAL_INT(RingFeedback::DRAG, f.mode);
    TEST_ASSERT_EQUAL_INT(37, f.shown);
    TEST_ASSERT_TRUE(f.glow());
    TEST_ASSERT_EQUAL_INT(RingFeedback::DRAG, f.update(150, 20, true));   // old reading ignored
    TEST_ASSERT_EQUAL_INT(37, f.shown);
}
void test_fb_release_pending_then_confirmed_flash_then_idle(void) {
    RingFeedback f;
    f.drag(0, 40); f.release(100, 40);
    TEST_ASSERT_EQUAL_INT(RingFeedback::PENDING, f.mode);
    TEST_ASSERT_EQUAL_INT(RingFeedback::PENDING, f.update(300, 25, true));
    TEST_ASSERT_EQUAL_INT(40, f.shown);                       // not pulled back while waiting
    TEST_ASSERT_EQUAL_INT(RingFeedback::CONFIRMED, f.update(500, 40, true));
    TEST_ASSERT_EQUAL_UINT8(255, f.flash(500));
    TEST_ASSERT_TRUE(f.flash(850) < 255 && f.flash(850) > 0);
    TEST_ASSERT_EQUAL_UINT8(0, f.flash(500 + action_fb::CONFIRMED_MS));
    TEST_ASSERT_EQUAL_INT(RingFeedback::IDLE, f.update(500 + action_fb::CONFIRMED_MS, 40, true));
}
void test_fb_failure_snaps_back_to_speaker_value(void) {
    RingFeedback f;
    f.release(0, 80);
    TEST_ASSERT_EQUAL_INT(RingFeedback::PENDING, f.update(5999, 30, true));
    TEST_ASSERT_EQUAL_INT(RingFeedback::FAILED, f.update(6000, 30, true));
    TEST_ASSERT_EQUAL_INT(30, f.shown);
    TEST_ASSERT_TRUE(f.showError());
    TEST_ASSERT_TRUE(f.dimmed());
    TEST_ASSERT_EQUAL_INT(RingFeedback::IDLE, f.update(6000 + action_fb::FAILED_MS, 30, true));
    TEST_ASSERT_FALSE(f.showError());
}
void test_fb_failure_with_unknown_reading_keeps_shown(void) {
    RingFeedback f;
    f.release(0, 80);
    f.update(6000, 0, false);
    TEST_ASSERT_EQUAL_INT(RingFeedback::FAILED, f.mode);
    TEST_ASSERT_EQUAL_INT(80, f.shown);
}
void test_fb_idle_follows_speaker(void) {
    RingFeedback f;
    f.update(0, 55, true);
    TEST_ASSERT_EQUAL_INT(55, f.shown);
    f.update(10, 60, false);                                  // unknown reading is ignored
    TEST_ASSERT_EQUAL_INT(55, f.shown);
}
void test_fb_new_drag_cancels_pending(void) {
    RingFeedback f;
    f.release(0, 40);
    f.drag(100, 55);
    TEST_ASSERT_EQUAL_INT(RingFeedback::DRAG, f.mode);
    TEST_ASSERT_FALSE(f.conf.busy());
}
void test_fb_spinner_and_pulse_only_while_pending(void) {
    RingFeedback f;
    TEST_ASSERT_EQUAL_UINT16(0, f.spinnerDeg(500));
    f.release(1000, 40);
    TEST_ASSERT_EQUAL_UINT16(0,   f.spinnerDeg(1000));
    TEST_ASSERT_EQUAL_UINT16(90,  f.spinnerDeg(1300));
    TEST_ASSERT_EQUAL_UINT16(180, f.spinnerDeg(1600));
    TEST_ASSERT_EQUAL_UINT16(0,   f.spinnerDeg(2200));        // loops
    TEST_ASSERT_EQUAL_UINT8(0,   f.pulse(1000));
    TEST_ASSERT_EQUAL_UINT8(255, f.pulse(1300));
    TEST_ASSERT_EQUAL_UINT8(0,   f.pulse(1600));
    f.update(1700, 40, true);                                 // confirmed
    TEST_ASSERT_EQUAL_UINT16(0, f.spinnerDeg(1750));
    TEST_ASSERT_EQUAL_UINT8(0, f.pulse(1750));
}
void test_fb_shake_is_finite_and_only_when_failed(void) {
    RingFeedback f;
    TEST_ASSERT_EQUAL_INT(0, f.shakeDx(0));
    f.release(0, 80);
    TEST_ASSERT_EQUAL_INT(0, f.shakeDx(100));                 // pending: no shake
    f.update(6000, 30, true);
    TEST_ASSERT_EQUAL_INT(-4, f.shakeDx(6000));
    TEST_ASSERT_EQUAL_INT(4,  f.shakeDx(6045));
    TEST_ASSERT_EQUAL_INT(0,  f.shakeDx(6000 + SHAKE_MS));
    TEST_ASSERT_EQUAL_INT(0,  f.shakeDx(7000));
}
void test_fb_mute_confirms_on_exact_state(void) {
    RingFeedback f;
    f.beginMute(0, true);
    TEST_ASSERT_EQUAL_INT(RingFeedback::PENDING, f.update(100, 0, true));
    TEST_ASSERT_EQUAL_INT(RingFeedback::CONFIRMED, f.update(200, 1, true));
    RingFeedback g;
    g.beginMute(0, false);
    TEST_ASSERT_EQUAL_INT(RingFeedback::PENDING, g.update(100, 1, true));  // tolerance 0
    TEST_ASSERT_EQUAL_INT(RingFeedback::FAILED, g.update(6000, 1, true));
}
void test_fb_mute_does_not_touch_shown_volume(void) {
    RingFeedback f;
    f.drag(0, 33); f.release(10, 33); f.update(20, 33, true);
    f.beginMute(30, true);
    f.update(6100, 1, false);
    TEST_ASSERT_EQUAL_INT(33, f.shown);
}
void test_fb_relative_step_shows_target_at_once(void) {
    RingFeedback f;
    f.beginRelative(0, 50, 5);
    TEST_ASSERT_EQUAL_INT(55, f.shown);
    TEST_ASSERT_EQUAL_INT(RingFeedback::PENDING, f.mode);
    TEST_ASSERT_EQUAL_INT(RingFeedback::CONFIRMED, f.update(100, 55, true));
    RingFeedback g;
    g.beginRelative(0, 98, 5);
    TEST_ASSERT_EQUAL_INT(100, g.shown);
    RingFeedback h;
    h.beginRelative(0, 2, -5);
    TEST_ASSERT_EQUAL_INT(0, h.shown);
}
void test_fb_survives_millis_wrap(void) {
    RingFeedback f;
    f.release(0xFFFFFF00u, 40);
    TEST_ASSERT_EQUAL_INT(RingFeedback::PENDING, f.update(0x00000100u, 10, true));
    TEST_ASSERT_EQUAL_INT(RingFeedback::FAILED, f.update(0x00001800u, 10, true));
    TEST_ASSERT_EQUAL_INT(-4, f.shakeDx(0x00001800u));
}
void test_fb_set_keeps_state_per_target(void) {
    FeedbackSet s;
    s.at(TargetCycle::GROUP).release(0, 40);
    s.at(0).release(0, 70);
    s.at(0).update(100, 70, true);                            // speaker 0 confirmed
    TEST_ASSERT_EQUAL_INT(RingFeedback::CONFIRMED, s.at(0).mode);
    TEST_ASSERT_EQUAL_INT(RingFeedback::PENDING, s.at(TargetCycle::GROUP).mode);
    TEST_ASSERT_EQUAL_INT(RingFeedback::IDLE, s.at(1).mode);
    s.reset();
    TEST_ASSERT_EQUAL_INT(RingFeedback::IDLE, s.at(TargetCycle::GROUP).mode);
}
void test_fb_set_clamps_out_of_range_target(void) {
    FeedbackSet s;
    s.at(500).release(0, 10);
    TEST_ASSERT_EQUAL_INT(RingFeedback::PENDING, s.at(FeedbackSet::SLOTS - 2).mode);
    s.at(-9).release(0, 10);
    TEST_ASSERT_EQUAL_INT(RingFeedback::PENDING, s.at(TargetCycle::GROUP).mode);
}
void test_feedstep_unreadable_target_is_never_confirmed() {
    RingFeedback fb;
    fb.release(1000, 40);
    // Controller says CONFIRMED but there is no reading: must not turn green.
    feedStep(fb, 1100, VolConfirm::CONFIRMED, 0, false);
    TEST_ASSERT_EQUAL_INT(RingFeedback::PENDING, fb.mode);
    feedStep(fb, 1000 + VOL_TIMEOUT_MS, VolConfirm::PENDING, 0, false);
    TEST_ASSERT_EQUAL_INT(RingFeedback::FAILED, fb.mode);
}
void test_feedstep_confirms_when_controller_read_back() {
    RingFeedback fb;
    fb.release(1000, 40);
    feedStep(fb, 1100, VolConfirm::PENDING, 20, true);
    TEST_ASSERT_EQUAL_INT(RingFeedback::PENDING, fb.mode);
    feedStep(fb, 1200, VolConfirm::CONFIRMED, 41, true);
    TEST_ASSERT_EQUAL_INT(RingFeedback::CONFIRMED, fb.mode);
    TEST_ASSERT_EQUAL_INT(40, fb.shown);
}
void test_feedstep_controller_failure_ends_pending_at_once() {
    RingFeedback fb;
    fb.release(1000, 40);
    feedStep(fb, 1500, VolConfirm::FAILED, 25, true);
    TEST_ASSERT_EQUAL_INT(RingFeedback::FAILED, fb.mode);
    TEST_ASSERT_EQUAL_INT(25, fb.shown);   // snaps back to the speaker's reading
}
void test_feedstep_member_write_leaves_other_targets_alone() {
    FeedbackSet set;
    set.at(1).release(1000, 70);                       // member 1 written
    // Group and member 0 stay idle while member 1 goes through the controller states.
    feedStep(set.at(-1), 1100, VolConfirm::CONFIRMED, 55, true);
    feedStep(set.at(0),  1100, VolConfirm::CONFIRMED, 30, true);
    feedStep(set.at(1),  1200, VolConfirm::CONFIRMED, 70, true);
    TEST_ASSERT_EQUAL_INT(RingFeedback::IDLE, set.at(-1).mode);
    TEST_ASSERT_EQUAL_INT(RingFeedback::IDLE, set.at(0).mode);
    TEST_ASSERT_EQUAL_INT(RingFeedback::CONFIRMED, set.at(1).mode);
    TEST_ASSERT_EQUAL_INT(55, set.at(-1).shown);       // idle targets follow their own reading
    TEST_ASSERT_EQUAL_INT(30, set.at(0).shown);
}
int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_fb_drag_shows_value_at_once);
    RUN_TEST(test_fb_release_pending_then_confirmed_flash_then_idle);
    RUN_TEST(test_fb_failure_snaps_back_to_speaker_value);
    RUN_TEST(test_fb_failure_with_unknown_reading_keeps_shown);
    RUN_TEST(test_fb_idle_follows_speaker);
    RUN_TEST(test_fb_new_drag_cancels_pending);
    RUN_TEST(test_fb_spinner_and_pulse_only_while_pending);
    RUN_TEST(test_fb_shake_is_finite_and_only_when_failed);
    RUN_TEST(test_fb_mute_confirms_on_exact_state);
    RUN_TEST(test_fb_mute_does_not_touch_shown_volume);
    RUN_TEST(test_fb_relative_step_shows_target_at_once);
    RUN_TEST(test_fb_survives_millis_wrap);
    RUN_TEST(test_fb_set_keeps_state_per_target);
    RUN_TEST(test_fb_set_clamps_out_of_range_target);
    RUN_TEST(test_angle_quadrants);
    RUN_TEST(test_angle_always_in_range);
    RUN_TEST(test_value_at_known_angles);
    RUN_TEST(test_sweep_is_monotonic_and_clamped);
    RUN_TEST(test_gap_first_touch_goes_to_nearer_end);
    RUN_TEST(test_gap_dead_zone_uses_previous_side);
    RUN_TEST(test_custom_start_and_sweep);
    RUN_TEST(test_no_wrap_from_100_to_0);
    RUN_TEST(test_no_wrap_from_0_to_100);
    RUN_TEST(test_jump_guard_clamps_to_nearest_end);
    RUN_TEST(test_step_of_exactly_limit_is_allowed);
    RUN_TEST(test_jitter_is_ignored);
    RUN_TEST(test_change_of_two_passes);
    RUN_TEST(test_ends_are_never_swallowed_by_jitter);
    RUN_TEST(test_ring_hit_zone);
    RUN_TEST(test_ring_hit_single_slop);
    RUN_TEST(test_throttle_first_send_is_immediate);
    RUN_TEST(test_throttle_holds_then_sends_trailing_value);
    RUN_TEST(test_throttle_flush_on_release);
    RUN_TEST(test_throttle_survives_millis_wrap);
    RUN_TEST(test_throttle_reset);
    RUN_TEST(test_cycle_group_members_group);
    RUN_TEST(test_cycle_single_speaker_does_not_cycle);
    RUN_TEST(test_cycle_no_speakers_is_group);
    RUN_TEST(test_cycle_returns_to_group_after_8s);
    RUN_TEST(test_cycle_touch_postpones_return);
    RUN_TEST(test_cycle_return_survives_millis_wrap);
    RUN_TEST(test_cycle_count_shrinks_under_the_cursor);
    RUN_TEST(test_volconfirm_idle_until_begun);
    RUN_TEST(test_volconfirm_pending_then_confirmed_then_idle);
    RUN_TEST(test_volconfirm_tolerance_of_one);
    RUN_TEST(test_volconfirm_unknown_never_confirms);
    RUN_TEST(test_volconfirm_times_out_at_6s_then_clears);
    RUN_TEST(test_volconfirm_new_target_restarts_wait);
    RUN_TEST(test_volconfirm_survives_millis_wrap);
    RUN_TEST(test_volconfirm_reset);
    RUN_TEST(test_feedstep_unreadable_target_is_never_confirmed);
    RUN_TEST(test_feedstep_confirms_when_controller_read_back);
    RUN_TEST(test_feedstep_controller_failure_ends_pending_at_once);
    RUN_TEST(test_feedstep_member_write_leaves_other_targets_alone);
    return UNITY_END();
}
