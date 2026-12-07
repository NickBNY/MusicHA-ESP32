/**
 * Host tests for include/sonos_volume_logic.h.
 *
 *     pio test -e native -f test_sonos_volume
 */
#include <unity.h>
#include "sonos_volume_logic.h"
using namespace sonos_vol;
void setUp(void) {}
void tearDown(void) {}

void test_coalesce_keeps_newest(void) {
    Target t;
    int v = -1, sends = 0, last = -1;
    for (int i = 0; i < 10; i++) {
        userSet(t, 10 + i, 1000 + i * 5);   // 10 inputs in 50 ms
        if (sendDue(t, 1000 + i * 5, &v)) { sends++; last = v; }
    }
    // First goes out at once; the rest wait for the coalesce window.
    TEST_ASSERT_EQUAL(1, sends);
    TEST_ASSERT_TRUE(sendDue(t, 1000 + 45 + COALESCE_MS, &v));
    TEST_ASSERT_EQUAL(19, v);
    (void)last;
}

void test_send_never_twice_for_one_value(void) {
    Target t;
    int v = 0;
    userSet(t, 40, 100);
    TEST_ASSERT_TRUE(sendDue(t, 100, &v));
    TEST_ASSERT_EQUAL(40, v);
    TEST_ASSERT_FALSE(sendDue(t, 100 + COALESCE_MS * 5, &v));
}

void test_stale_reading_ignored_in_guard_then_accepted(void) {
    Target t;
    int v;
    userSet(t, 60, 0);
    sendDue(t, 0, &v);
    TEST_ASSERT_FALSE(onReading(t, 30, 100, false));        // stale while PENDING
    TEST_ASSERT_TRUE(onReading(t, 60, 400, false));         // confirms
    TEST_ASSERT_EQUAL(CONFIRMED, t.state);
    TEST_ASSERT_FALSE(onReading(t, 30, 1000, false));       // still in guard
    TEST_ASSERT_TRUE(onReading(t, 30, GUARD_MS + 1, false));// guard over
    TEST_ASSERT_EQUAL(30, t.shown);
}

void test_reading_within_tolerance_confirms(void) {
    Target t;
    int v;
    userSet(t, 50, 0);
    sendDue(t, 0, &v);
    TEST_ASSERT_TRUE(onReading(t, 52, 500, false));
    TEST_ASSERT_EQUAL(CONFIRMED, t.state);
    TEST_ASSERT_EQUAL_UINT32(500, t.confirmedMs);
    TEST_ASSERT_EQUAL(50, t.shown);
    Target u;
    userSet(u, 50, 0);
    sendDue(u, 0, &v);
    TEST_ASSERT_FALSE(onReading(u, 53, 500, false));
    TEST_ASSERT_EQUAL(PENDING, u.state);
}

void test_one_retry_then_failed(void) {
    Target t;
    int v;
    userSet(t, 70, 0);
    TEST_ASSERT_TRUE(sendDue(t, 0, &v));
    TEST_ASSERT_FALSE(tick(t, CONFIRM_MS - 1));
    TEST_ASSERT_FALSE(t.dirty);
    TEST_ASSERT_FALSE(tick(t, CONFIRM_MS));
    TEST_ASSERT_TRUE(t.dirty);
    TEST_ASSERT_EQUAL(1, t.retries);
    TEST_ASSERT_TRUE(sendDue(t, CONFIRM_MS, &v));
    TEST_ASSERT_TRUE(tick(t, CONFIRM_MS * 2));
    TEST_ASSERT_EQUAL(FAILED, t.state);
    TEST_ASSERT_FALSE(guardActive(t, CONFIRM_MS * 2));
    TEST_ASSERT_TRUE(onReading(t, 10, CONFIRM_MS * 2, false));   // guard released
}

void test_pending_longer_than_fail_ms_fails(void) {
    Target t;
    userSet(t, 70, 0);          // never sent (mutex starved)
    TEST_ASSERT_FALSE(tick(t, FAIL_MS - 1));
    TEST_ASSERT_TRUE(tick(t, FAIL_MS));
    TEST_ASSERT_EQUAL(FAILED, t.state);
    TEST_ASSERT_FALSE(t.dirty);
}

void test_not_sent_does_not_burn_retry(void) {
    Target t;
    int v;
    userSet(t, 33, 0);
    TEST_ASSERT_TRUE(sendDue(t, 0, &v));
    notSent(t);
    TEST_ASSERT_EQUAL(0, t.retries);
    TEST_ASSERT_FALSE(sendDue(t, COALESCE_MS - 1, &v));
    TEST_ASSERT_TRUE(sendDue(t, COALESCE_MS, &v));
    TEST_ASSERT_EQUAL(33, v);
    TEST_ASSERT_EQUAL(0, t.retries);
}

void test_wrap_safe(void) {
    Target t;
    int v;
    const uint32_t s = 0xFFFFFF00u;
    userSet(t, 20, s);
    TEST_ASSERT_TRUE(sendDue(t, s, &v));
    userSet(t, 21, s + 10);
    TEST_ASSERT_FALSE(sendDue(t, s + 10, &v));
    TEST_ASSERT_TRUE(sendDue(t, s + COALESCE_MS, &v));      // crosses the wrap
    TEST_ASSERT_FALSE(tick(t, s + COALESCE_MS + CONFIRM_MS));
    TEST_ASSERT_TRUE(t.dirty);                              // retry armed across wrap
}

void test_new_user_set_after_failed_restarts(void) {
    Target t;
    int v;
    userSet(t, 70, 0);
    tick(t, FAIL_MS);
    TEST_ASSERT_EQUAL(FAILED, t.state);
    userSet(t, 15, 9000);
    TEST_ASSERT_EQUAL(PENDING, t.state);
    TEST_ASSERT_EQUAL(0, t.retries);
    TEST_ASSERT_TRUE(sendDue(t, 9000, &v));
    TEST_ASSERT_EQUAL(15, v);
}

void test_clamp(void) {
    Target t;
    userSet(t, 250, 0);
    TEST_ASSERT_EQUAL(100, t.wanted);
    userSet(t, -5, 1);
    TEST_ASSERT_EQUAL(0, t.wanted);
}

int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_coalesce_keeps_newest);
    RUN_TEST(test_send_never_twice_for_one_value);
    RUN_TEST(test_stale_reading_ignored_in_guard_then_accepted);
    RUN_TEST(test_reading_within_tolerance_confirms);
    RUN_TEST(test_one_retry_then_failed);
    RUN_TEST(test_pending_longer_than_fail_ms_fails);
    RUN_TEST(test_not_sent_does_not_burn_retry);
    RUN_TEST(test_wrap_safe);
    RUN_TEST(test_new_user_set_after_failed_restarts);
    RUN_TEST(test_clamp);
    return UNITY_END();
}
