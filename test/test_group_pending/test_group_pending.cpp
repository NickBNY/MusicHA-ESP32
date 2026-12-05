/**
 * Host tests for include/ui_group_pending_logic.h
 *
 *     pio test -e native -f test_group_pending
 *
 * A group row says "working" after the tap, "done" when the speaker's membership
 * matches what was asked, and "failed" when it never does.
 */
#include <unity.h>
#include <stdint.h>
#include "ui_group_pending_logic.h"
using namespace grouppick;
void setUp(void) {}
void tearDown(void) {}
void test_idle_until_begun(void) {
    RowPending r;
    TEST_ASSERT_EQUAL_INT(IDLE, r.update(0, true));
    TEST_ASSERT_FALSE(r.busy());
}
void test_join_confirms_when_member(void) {
    RowPending r; r.begin(1000, true);
    TEST_ASSERT_EQUAL_INT(PENDING, r.update(1200, false));
    TEST_ASSERT_EQUAL_INT(CONFIRMED, r.update(1500, true));
    TEST_ASSERT_EQUAL_INT(CONFIRMED, r.update(1500 + action_fb::CONFIRMED_MS - 1, true));
    TEST_ASSERT_EQUAL_INT(IDLE, r.update(1500 + action_fb::CONFIRMED_MS, true));
}
void test_leave_confirms_when_not_member(void) {
    RowPending r; r.begin(0, false);
    TEST_ASSERT_EQUAL_INT(PENDING, r.update(100, true));
    TEST_ASSERT_EQUAL_INT(CONFIRMED, r.update(200, false));
}
void test_membership_already_matching_confirms_at_once(void) {
    RowPending r; r.begin(0, true);
    TEST_ASSERT_EQUAL_INT(CONFIRMED, r.update(0, true));
}
void test_times_out_then_clears(void) {
    RowPending r; r.begin(0, true);
    TEST_ASSERT_EQUAL_INT(PENDING, r.update(action_fb::TIMEOUT_START_MS - 1, false));
    TEST_ASSERT_EQUAL_INT(FAILED, r.update(action_fb::TIMEOUT_START_MS, false));
    TEST_ASSERT_EQUAL_INT(FAILED, r.update(action_fb::TIMEOUT_START_MS + action_fb::FAILED_MS - 1, true));
    TEST_ASSERT_EQUAL_INT(IDLE, r.update(action_fb::TIMEOUT_START_MS + action_fb::FAILED_MS, true));
}
void test_new_toggle_restarts(void) {
    RowPending r; r.begin(0, true);
    r.begin(10000, false);
    TEST_ASSERT_EQUAL_INT(PENDING, r.update(21000, true));        // 11 s into the new wait
    TEST_ASSERT_EQUAL_INT(FAILED, r.update(22000, true));
}
void test_survives_millis_wrap(void) {
    RowPending r; r.begin(0xFFFFFF00u, true);
    TEST_ASSERT_EQUAL_INT(PENDING, r.update(0x00000100u, false));
    TEST_ASSERT_EQUAL_INT(FAILED, r.update(0x00003000u, false));
}
void test_reset(void) {
    RowPending r; r.begin(0, true);
    r.reset();
    TEST_ASSERT_FALSE(r.busy());
}
int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_idle_until_begun);
    RUN_TEST(test_join_confirms_when_member);
    RUN_TEST(test_leave_confirms_when_not_member);
    RUN_TEST(test_membership_already_matching_confirms_at_once);
    RUN_TEST(test_times_out_then_clears);
    RUN_TEST(test_new_toggle_restarts);
    RUN_TEST(test_survives_millis_wrap);
    RUN_TEST(test_reset);
    return UNITY_END();
}
