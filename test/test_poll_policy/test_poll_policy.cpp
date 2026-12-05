/**
 * Host tests for include/poll_policy.h
 *
 *     pio test -e native -f test_poll_policy
 */
#include <unity.h>
#include "poll_policy.h"
using namespace poll_policy;
void setUp(void) {}
void tearDown(void) {}

void test_playing_never_backs_off(void) {
    Inputs in{true, true, 100000, 1000};
    TEST_ASSERT_FALSE(backoff(in));
    in.lastActivityMs = 0;
    TEST_ASSERT_FALSE(backoff(in));
}
void test_awake_panel_never_backs_off(void) {
    Inputs in{false, false, 100000, 1000};
    TEST_ASSERT_FALSE(backoff(in));
    in.lastActivityMs = 0;
    TEST_ASSERT_FALSE(backoff(in));
}
void test_command_within_grace_keeps_base(void) {
    Inputs in{false, true, 20000, 15000};
    TEST_ASSERT_FALSE(backoff(in));
    TEST_ASSERT_EQUAL_UINT32(BASE_MS, intervalMs(in));
    in.nowMs = 15000 + ACTIVITY_GRACE_MS - 1;
    TEST_ASSERT_FALSE(backoff(in));
}
void test_exactly_at_grace_backs_off(void) {
    Inputs in{false, true, 15000 + ACTIVITY_GRACE_MS, 15000};
    TEST_ASSERT_TRUE(backoff(in));
    TEST_ASSERT_EQUAL_UINT32(IDLE_MS, intervalMs(in));
}
void test_no_activity_stamp_counts_as_long_ago(void) {
    Inputs in{false, true, 5, 0};
    TEST_ASSERT_TRUE(backoff(in));
}
void test_millis_wrap(void) {
    // Activity 4 s before the wrap, now 3 s after it: 7 s elapsed, inside grace.
    Inputs in{false, true, 3000, 0xFFFFFFFFu - 3999u};
    TEST_ASSERT_FALSE(backoff(in));
    // 12 s elapsed across the wrap: past grace.
    in.nowMs = 8000;
    TEST_ASSERT_TRUE(backoff(in));
}
void test_interval_values(void) {
    TEST_ASSERT_EQUAL_UINT32(300, BASE_MS);
    TEST_ASSERT_EQUAL_UINT32(1500, IDLE_MS);
    Inputs awake{false, false, 50000, 0};
    TEST_ASSERT_EQUAL_UINT32(BASE_MS, intervalMs(awake));
}
int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_playing_never_backs_off);
    RUN_TEST(test_awake_panel_never_backs_off);
    RUN_TEST(test_command_within_grace_keeps_base);
    RUN_TEST(test_exactly_at_grace_backs_off);
    RUN_TEST(test_no_activity_stamp_counts_as_long_ago);
    RUN_TEST(test_millis_wrap);
    RUN_TEST(test_interval_values);
    return UNITY_END();
}
