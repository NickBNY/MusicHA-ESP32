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
// ── transportDue ─────────────────────────────────────────────────────────────
static TransportInputs steady() {
    // Playing, idle panel, last read 500 ms ago, 1 cycle since, no recent events.
    return TransportInputs{true, false, 100500, 1, 100000, 50000, 60000, true, false};
}
void test_transport_paused_and_stopped_every_cycle(void) {
    TransportInputs in = steady();
    in.playing = false;   // paused or stopped
    in.cyclesSinceRead = 1;
    TEST_ASSERT_TRUE(transportDue(in));
    in.nowMs = in.lastTransportMs;   // even in the same millisecond
    TEST_ASSERT_TRUE(transportDue(in));
}
void test_transport_playing_skips_between_reads(void) {
    TransportInputs in = steady();
    TEST_ASSERT_FALSE(transportDue(in));
    in.cyclesSinceRead = 2;
    TEST_ASSERT_FALSE(transportDue(in));
}
void test_transport_playing_runs_every_nth_cycle(void) {
    TransportInputs in = steady();
    in.cyclesSinceRead = PLAYING_EVERY_N_CYCLES;
    TEST_ASSERT_TRUE(transportDue(in));
}
void test_transport_playing_time_cap(void) {
    TransportInputs in = steady();
    in.nowMs = in.lastTransportMs + PLAYING_MAX_GAP_MS - 1;
    TEST_ASSERT_FALSE(transportDue(in));
    in.nowMs = in.lastTransportMs + PLAYING_MAX_GAP_MS;
    TEST_ASSERT_TRUE(transportDue(in));
}
void test_transport_first_read_is_due(void) {
    TransportInputs in = steady();
    in.lastTransportMs = 0;
    TEST_ASSERT_TRUE(transportDue(in));
}
void test_transport_command_nudge_forces_read(void) {
    TransportInputs in = steady();
    in.lastActivityMs = in.lastTransportMs + 200;   // command after the last read
    TEST_ASSERT_TRUE(transportDue(in));
    in.lastActivityMs = in.lastTransportMs - 1;     // command before it: already covered
    TEST_ASSERT_FALSE(transportDue(in));
}
void test_transport_wake_forces_read(void) {
    // A wake stamps lastActivityMs through pollNudge(), same path as a command.
    TransportInputs in = steady();
    in.lastActivityMs = in.nowMs;
    TEST_ASSERT_TRUE(transportDue(in));
}
void test_transport_track_change_forces_read(void) {
    TransportInputs in = steady();
    in.lastTrackChangeMs = in.lastTransportMs + 10;
    TEST_ASSERT_TRUE(transportDue(in));
    in.lastTrackChangeMs = in.lastTransportMs - 10;
    TEST_ASSERT_FALSE(transportDue(in));
}
void test_transport_state_change_forces_read(void) {
    TransportInputs in = steady();
    in.stateChanged = true;
    TEST_ASSERT_TRUE(transportDue(in));
}
void test_transport_wrap_safe(void) {
    // Last read 1 s before the wrap, now 1 s after it: 2 s elapsed, 1 cycle.
    TransportInputs in{true, false, 999, 1, 0xFFFFFFFFu - 999u, 0, 0, true, false};
    TEST_ASSERT_FALSE(transportDue(in));
    // 4 s elapsed across the wrap: time cap fires.
    in.nowMs = 3000;
    TEST_ASSERT_TRUE(transportDue(in));
    // Command stamped just after the read, across the wrap: still "since".
    in.nowMs = 999;
    in.lastActivityMs = 0xFFFFFFFFu - 500u;
    TEST_ASSERT_TRUE(transportDue(in));
    // Activity stamped before the read, across the wrap: not "since".
    in.lastActivityMs = 0xFFFFFFFFu - 1500u;
    TEST_ASSERT_FALSE(transportDue(in));
}
void test_transport_constants(void) {
    TEST_ASSERT_EQUAL_UINT32(3, PLAYING_EVERY_N_CYCLES);
    TEST_ASSERT_EQUAL_UINT32(4000, PLAYING_MAX_GAP_MS);
    TEST_ASSERT_EQUAL_UINT32(2, PLAYING_EVERY_N_CYCLES_ACTIVE);
    TEST_ASSERT_EQUAL_UINT32(2000, PLAYING_MAX_GAP_ACTIVE_MS);
    TEST_ASSERT_EQUAL_UINT32(1000, STALL_MIN_GAP_MS);
}
void test_transport_screen_on_second_cycle(void) {
    TransportInputs in = steady();
    in.panelIdle = false;
    in.cyclesSinceRead = 1;
    TEST_ASSERT_FALSE(transportDue(in));
    in.cyclesSinceRead = PLAYING_EVERY_N_CYCLES_ACTIVE;
    TEST_ASSERT_TRUE(transportDue(in));
}
void test_transport_screen_on_time_cap(void) {
    TransportInputs in = steady();
    in.panelIdle = false;
    in.nowMs = in.lastTransportMs + PLAYING_MAX_GAP_ACTIVE_MS - 1;
    TEST_ASSERT_FALSE(transportDue(in));
    in.nowMs = in.lastTransportMs + PLAYING_MAX_GAP_ACTIVE_MS;
    TEST_ASSERT_TRUE(transportDue(in));
}
void test_transport_idle_panel_unchanged(void) {
    // Idle panel keeps N=3 and 4 s, and ignores a stalled position.
    TransportInputs in = steady();
    in.cyclesSinceRead = 2;
    in.nowMs = in.lastTransportMs + 3000;
    in.positionStalled = true;
    TEST_ASSERT_FALSE(transportDue(in));
    in.cyclesSinceRead = 3;
    TEST_ASSERT_TRUE(transportDue(in));
}
void test_transport_stall_honours_min_gap(void) {
    TransportInputs in = steady();
    in.panelIdle = false;
    in.positionStalled = true;
    in.nowMs = in.lastTransportMs + STALL_MIN_GAP_MS - 1;
    TEST_ASSERT_FALSE(transportDue(in));
    in.nowMs = in.lastTransportMs + STALL_MIN_GAP_MS;
    TEST_ASSERT_TRUE(transportDue(in));
    in.positionStalled = false;
    TEST_ASSERT_FALSE(transportDue(in));
}
void test_transport_screen_on_wrap(void) {
    TransportInputs in{true, false, 1500, 1, 0xFFFFFFFFu - 499u, 0, 0, false, false};
    TEST_ASSERT_TRUE(transportDue(in));          // 2000 ms elapsed across the wrap
    in.nowMs = 1499;
    TEST_ASSERT_FALSE(transportDue(in));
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
    RUN_TEST(test_transport_paused_and_stopped_every_cycle);
    RUN_TEST(test_transport_playing_skips_between_reads);
    RUN_TEST(test_transport_playing_runs_every_nth_cycle);
    RUN_TEST(test_transport_playing_time_cap);
    RUN_TEST(test_transport_first_read_is_due);
    RUN_TEST(test_transport_command_nudge_forces_read);
    RUN_TEST(test_transport_wake_forces_read);
    RUN_TEST(test_transport_track_change_forces_read);
    RUN_TEST(test_transport_state_change_forces_read);
    RUN_TEST(test_transport_wrap_safe);
    RUN_TEST(test_transport_constants);
    RUN_TEST(test_transport_screen_on_second_cycle);
    RUN_TEST(test_transport_screen_on_time_cap);
    RUN_TEST(test_transport_idle_panel_unchanged);
    RUN_TEST(test_transport_stall_honours_min_gap);
    RUN_TEST(test_transport_screen_on_wrap);
    return UNITY_END();
}
