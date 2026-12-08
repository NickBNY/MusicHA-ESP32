/**
 * Host tests for include/sonos_link_logic.h
 *
 *     pio test -e native -f test_sonos_link
 */
#include <stdio.h>
#include <string.h>
#include <unity.h>
#include "sonos_link_logic.h"
using namespace sonos_link;

void setUp(void) {}
void tearDown(void) {}

static ResultCtx ctxOk() { return ResultCtx(); }
static ResultCtx ctxBusy() { ResultCtx c; c.radioBusyElsewhere = true; return c; }

// ── classify ─────────────────────────────────────────────────────────────────
void test_classify(void) {
    TEST_ASSERT_EQUAL(OK_200, classify(200));
    TEST_ASSERT_EQUAL(ANSWERED, classify(500));
    TEST_ASSERT_EQUAL(ANSWERED, classify(503));
    TEST_ASSERT_EQUAL(ANSWERED, classify(403));
    TEST_ASSERT_EQUAL(ANSWERED, classify(701));
    TEST_ASSERT_EQUAL(TRANSPORT_FAIL, classify(-1));
    TEST_ASSERT_EQUAL(TRANSPORT_FAIL, classify(-6));
    TEST_ASSERT_EQUAL(TRANSPORT_FAIL, classify(-11));
    TEST_ASSERT_EQUAL(LOCAL, classify(-8));
    TEST_ASSERT_EQUAL(LOCAL, classify(-50));
}

// ── loss decision ────────────────────────────────────────────────────────────
void test_single_timeout_during_art_download_is_no_loss(void) {
    Monitor m;
    m.onResult(1000, -11, ctxBusy());
    TEST_ASSERT_EQUAL(OK, m.state());
    TEST_ASSERT_EQUAL_UINT32(0, m.streak);
    TEST_ASSERT_EQUAL_UINT32(1, m.ignored);
    TEST_ASSERT_FALSE(m.attemptAllowed(1500, true));   // still backs off the poll
    TEST_ASSERT_TRUE(m.attemptAllowed(2100, true));
}

void test_single_failure_is_slow(void) {
    Monitor m;
    m.onResult(1000, -1, ctxOk());
    TEST_ASSERT_EQUAL(SLOW, m.state());
}

void test_three_failures_over_12s_plus_failed_probe_is_lost(void) {
    Monitor m;
    m.onResult(1000, -1, ctxOk());
    m.onResult(7000, -1, ctxOk());
    TEST_ASSERT_EQUAL(RECONNECTING, m.state());
    TEST_ASSERT_TRUE(m.probeDue(7000));
    m.onProbe(7100, false);
    TEST_ASSERT_EQUAL(RECONNECTING, m.state());
    m.onResult(13000, -1, ctxOk());
    TEST_ASSERT_EQUAL(LOST, m.state());
}

void test_probe_after_third_failure_completes_loss(void) {
    Monitor m;
    m.onResult(1000, -1, ctxOk());
    m.onResult(7000, -11, ctxOk());
    m.onResult(13000, -1, ctxOk());
    TEST_ASSERT_EQUAL(RECONNECTING, m.state());        // no probe yet
    m.onProbe(13500, false);
    TEST_ASSERT_EQUAL(LOST, m.state());
}

void test_three_failures_inside_5s_plus_failed_probe_not_lost(void) {
    Monitor m;
    m.onResult(1000, -1, ctxOk());
    m.onResult(3000, -1, ctxOk());
    m.onResult(5000, -1, ctxOk());
    m.onProbe(5500, false);
    TEST_ASSERT_EQUAL(RECONNECTING, m.state());
    TEST_ASSERT_FALSE(m.probeDue(5600));               // span 4.6 s < 6 s
}

void test_three_failures_over_12s_with_answering_probe_not_lost(void) {
    Monitor m;
    m.onResult(1000, -1, ctxOk());
    m.onResult(7000, -1, ctxOk());
    m.onResult(13000, -1, ctxOk());
    m.onProbe(13100, true);
    TEST_ASSERT_EQUAL(OK, m.state());
    TEST_ASSERT_EQUAL_UINT32(0, m.streak);
}

void test_http_answers_are_reachable_and_never_count(void) {
    static const int codes[] = {500, 503, 403, 701, 200};
    for (size_t i = 0; i < sizeof(codes) / sizeof(codes[0]); i++) {
        Monitor m;
        m.onResult(1000, -1, ctxOk());
        m.onResult(2000, codes[i], ctxOk());
        TEST_ASSERT_EQUAL(OK, m.state());
        TEST_ASSERT_EQUAL_UINT32(0, m.streak);
    }
    Monitor m;
    for (int i = 0; i < 10; i++) m.onResult(1000 + i * 5000, 503, ctxOk());
    TEST_ASSERT_EQUAL(OK, m.state());
    TEST_ASSERT_EQUAL_UINT32(0, m.streak);
}

void test_local_codes_never_count(void) {
    Monitor m;
    m.onResult(1000, -8, ctxOk());
    m.onResult(2000, -50, ctxOk());
    TEST_ASSERT_EQUAL(OK, m.state());
    TEST_ASSERT_EQUAL_UINT32(0, m.streak);
    TEST_ASSERT_EQUAL_UINT32(0, m.ignored);
}

void test_wifi_down_failures_are_ignored(void) {
    Monitor m;
    ResultCtx c; c.wifiUp = false;
    m.onResult(1000, -1, c);
    TEST_ASSERT_EQUAL_UINT32(0, m.streak);
    TEST_ASSERT_EQUAL_UINT32(1, m.ignored);
}

// ── IP change, independent monitors ──────────────────────────────────────────
void test_ip_change_clears_streak_and_backoff(void) {
    Monitor m;
    m.onResult(1000, -1, ctxOk());
    m.onResult(3000, -1, ctxOk());
    TEST_ASSERT_FALSE(m.attemptAllowed(3100, true));
    m.onIpChanged(3200);
    TEST_ASSERT_EQUAL_UINT32(0, m.streak);
    TEST_ASSERT_EQUAL(OK, m.state());
    TEST_ASSERT_TRUE(m.attemptAllowed(3200, true));
}

void test_coordinator_change_does_not_inherit_streak(void) {
    Monitor a, b;
    a.onResult(1000, -1, ctxOk());
    a.onResult(3000, -1, ctxOk());
    TEST_ASSERT_EQUAL(RECONNECTING, a.state());
    TEST_ASSERT_EQUAL(OK, b.state());
    b.onResult(3500, -1, ctxOk());
    TEST_ASSERT_EQUAL(SLOW, b.state());
    TEST_ASSERT_EQUAL_UINT32(1, b.streak);
}

// ── Wi-Fi settle ─────────────────────────────────────────────────────────────
void test_wifi_settle_window(void) {
    Monitor m;
    m.onWifiUp(10000);
    m.onResult(12000, -1, ctxOk());
    m.onResult(17000, -1, ctxOk());
    TEST_ASSERT_EQUAL_UINT32(0, m.streak);
    TEST_ASSERT_EQUAL_UINT32(2, m.ignored);
    m.onResult(18100, -1, ctxOk());                    // 8.1 s after the join: counted
    TEST_ASSERT_EQUAL_UINT32(1, m.streak);
    TEST_ASSERT_EQUAL(SLOW, m.state());
}

// ── back-off and gate ────────────────────────────────────────────────────────
void test_backoff_sequence(void) {
    static const uint32_t want[] = {1000, 2000, 4000, 8000, 15000, 30000, 30000};
    for (uint32_t i = 0; i < 7; i++) TEST_ASSERT_EQUAL_UINT32(want[i], retryDelayMs(i + 1));
    TEST_ASSERT_EQUAL_UINT32(1000, retryDelayMs(0));
    TEST_ASSERT_EQUAL_UINT32(30000, retryDelayMs(500));
}

void test_attempt_allowed_foreground_always_background_when_due(void) {
    Monitor m;
    TEST_ASSERT_TRUE(m.attemptAllowed(100, true));
    m.onResult(1000, -1, ctxOk());                     // next try at 2000
    TEST_ASSERT_TRUE(m.attemptAllowed(1200, false));
    TEST_ASSERT_FALSE(m.attemptAllowed(1999, true));
    TEST_ASSERT_TRUE(m.attemptAllowed(2000, true));
    m.onResult(2000, -1, ctxOk());                     // next try at 4000
    TEST_ASSERT_FALSE(m.attemptAllowed(3999, true));
    TEST_ASSERT_TRUE(m.attemptAllowed(4000, true));
}

// ── millis wrap ──────────────────────────────────────────────────────────────
void test_millis_wrap(void) {
    Monitor m;
    uint32_t t = 0xFFFFFF00u;
    m.onResult(t, -1, ctxOk());
    m.onResult(t + 6000u, -1, ctxOk());                // crosses zero
    TEST_ASSERT_TRUE(m.probeDue(t + 6000u));
    m.onProbe(t + 6100u, false);
    m.onResult(t + 12000u, -1, ctxOk());
    TEST_ASSERT_EQUAL(LOST, m.state());
    TEST_ASSERT_FALSE(m.attemptAllowed(t + 12000u + 1000u, true));
    TEST_ASSERT_TRUE(m.attemptAllowed(t + 12000u + 30000u, true));
}

// ── probe and resolve pacing ─────────────────────────────────────────────────
void test_probe_and_resolve_pacing(void) {
    Monitor m;
    TEST_ASSERT_FALSE(m.probeDue(1000));
    m.onResult(1000, -1, ctxOk());
    m.onResult(2000, -1, ctxOk());
    TEST_ASSERT_FALSE(m.probeDue(2000));               // span too short
    TEST_ASSERT_TRUE(m.probeDue(7000));
    TEST_ASSERT_FALSE(m.resolveDue(7000));             // no failed probe yet
    m.onProbe(7000, false);
    TEST_ASSERT_FALSE(m.probeDue(16999));
    TEST_ASSERT_TRUE(m.probeDue(17000));
    TEST_ASSERT_TRUE(m.resolveDue(7100));
    TEST_ASSERT_FALSE(m.resolveDue(7200));
    TEST_ASSERT_FALSE(m.resolveDue(7100 + RESOLVE_GAP_MS - 1));
    TEST_ASSERT_TRUE(m.resolveDue(7100 + RESOLVE_GAP_MS));
}

// ── recovery ─────────────────────────────────────────────────────────────────
void test_recovered_flag_set_once_after_lost(void) {
    Monitor m;
    m.onResult(1000, -1, ctxOk());
    m.onResult(7000, -1, ctxOk());
    m.onProbe(7100, false);
    m.onResult(13000, -1, ctxOk());
    TEST_ASSERT_EQUAL(LOST, m.state());
    m.onResult(20000, -1, ctxOk());
    TEST_ASSERT_EQUAL(LOST, m.state());                // sticky
    m.onResult(25000, 200, ctxOk());
    TEST_ASSERT_EQUAL(OK, m.state());
    bool wasLost = false;
    TEST_ASSERT_TRUE(m.takeRecovered(&wasLost));
    TEST_ASSERT_TRUE(wasLost);
    TEST_ASSERT_FALSE(m.takeRecovered(&wasLost));
    m.onResult(26000, 200, ctxOk());
    TEST_ASSERT_FALSE(m.takeRecovered(&wasLost));
}

void test_slow_then_answer_is_not_a_recovery(void) {
    Monitor m;
    m.onResult(1000, -1, ctxOk());
    m.onResult(1500, 200, ctxOk());
    TEST_ASSERT_FALSE(m.takeRecovered(nullptr));
    TEST_ASSERT_EQUAL(OK, m.state());
}

void test_reconnecting_then_answer_recovers_not_lost(void) {
    Monitor m;
    m.onResult(1000, -1, ctxOk());
    m.onResult(2000, -1, ctxOk());
    m.onResult(3000, 200, ctxOk());
    bool wasLost = true;
    TEST_ASSERT_TRUE(m.takeRecovered(&wasLost));
    TEST_ASSERT_FALSE(wasLost);
}

// ── describe ─────────────────────────────────────────────────────────────────
void test_describe(void) {
    char b[48];
    describe(OK, 0, b, sizeof(b));            TEST_ASSERT_EQUAL_STRING("Speaker: OK", b);
    describe(SLOW, 500, b, sizeof(b));        TEST_ASSERT_EQUAL_STRING("Speaker: slow", b);
    describe(RECONNECTING, 12500, b, sizeof(b)); TEST_ASSERT_EQUAL_STRING("Speaker: reconnecting 12 s", b);
    describe(LOST, 95000, b, sizeof(b));      TEST_ASSERT_EQUAL_STRING("Speaker: lost 95 s", b);
    char s[8];
    describe(LOST, 95000, s, sizeof(s));      TEST_ASSERT_EQUAL_UINT(7, strlen(s));
}

// ── settle delay, resolve order ──────────────────────────────────────────────
void test_settle_delay(void) {
    TEST_ASSERT_EQUAL_UINT32(1000, settleDelayMs(0));
    TEST_ASSERT_EQUAL_UINT32(2000, settleDelayMs(1));
    TEST_ASSERT_EQUAL_UINT32(4000, settleDelayMs(2));
    TEST_ASSERT_EQUAL_UINT32(4000, settleDelayMs(9));
}

void test_order_for_resolve_suspect_last(void) {
    State st[4] = {LOST, OK, RECONNECTING, OK};
    int out[4];
    int k = orderForResolve(st, 4, 0, out);
    TEST_ASSERT_EQUAL(4, k);
    TEST_ASSERT_EQUAL(1, out[0]);
    TEST_ASSERT_EQUAL(3, out[1]);
    TEST_ASSERT_EQUAL(2, out[2]);
    TEST_ASSERT_EQUAL(0, out[3]);
    int k2 = orderForResolve(st, 4, -1, out);
    TEST_ASSERT_EQUAL(4, k2);
    TEST_ASSERT_EQUAL(1, out[0]);
}

int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_classify);
    RUN_TEST(test_single_timeout_during_art_download_is_no_loss);
    RUN_TEST(test_single_failure_is_slow);
    RUN_TEST(test_three_failures_over_12s_plus_failed_probe_is_lost);
    RUN_TEST(test_probe_after_third_failure_completes_loss);
    RUN_TEST(test_three_failures_inside_5s_plus_failed_probe_not_lost);
    RUN_TEST(test_three_failures_over_12s_with_answering_probe_not_lost);
    RUN_TEST(test_http_answers_are_reachable_and_never_count);
    RUN_TEST(test_local_codes_never_count);
    RUN_TEST(test_wifi_down_failures_are_ignored);
    RUN_TEST(test_ip_change_clears_streak_and_backoff);
    RUN_TEST(test_coordinator_change_does_not_inherit_streak);
    RUN_TEST(test_wifi_settle_window);
    RUN_TEST(test_backoff_sequence);
    RUN_TEST(test_attempt_allowed_foreground_always_background_when_due);
    RUN_TEST(test_millis_wrap);
    RUN_TEST(test_probe_and_resolve_pacing);
    RUN_TEST(test_recovered_flag_set_once_after_lost);
    RUN_TEST(test_slow_then_answer_is_not_a_recovery);
    RUN_TEST(test_reconnecting_then_answer_recovers_not_lost);
    RUN_TEST(test_describe);
    RUN_TEST(test_settle_delay);
    RUN_TEST(test_order_for_resolve_suspect_last);
    return UNITY_END();
}
