/**
 * Host tests for include/net_supervisor_logic.h: bounded-wait helpers and the connectivity supervisor.
 *
 *     pio test -e native -f test_net_supervisor
 */
#include <unity.h>
#include "net_supervisor_logic.h"
using namespace netsup;
void setUp(void) {}
void tearDown(void) {}

void test_stalled_basic(void) {
    TEST_ASSERT_FALSE(stalled(1000, 1000, 5000));
    TEST_ASSERT_FALSE(stalled(5999, 1000, 5000));
    TEST_ASSERT_TRUE(stalled(6000, 1000, 5000));
    TEST_ASSERT_TRUE(stalled(60000, 1000, 5000));
}
void test_stalled_survives_wrap(void) {
    const uint32_t last = 0xFFFFFFF0u;              // 16 ms before the wrap
    TEST_ASSERT_FALSE(stalled(0x00000010u, last, 0x30u));   // 32 ms later
    TEST_ASSERT_TRUE(stalled(0x00000030u, last, 0x30u));    // 64 ms later
}
void test_over_budget_basic(void) {
    TEST_ASSERT_FALSE(overBudget(100, 100, 20000));
    TEST_ASSERT_FALSE(overBudget(20099, 100, 20000));
    TEST_ASSERT_TRUE(overBudget(20100, 100, 20000));
}
void test_over_budget_survives_wrap(void) {
    const uint32_t start = 0xFFFFFF00u;
    TEST_ASSERT_FALSE(overBudget(0x00000100u, start, 0x300u));  // 0x200 elapsed
    TEST_ASSERT_TRUE(overBudget(0x00000200u, start, 0x300u));   // 0x300 elapsed
}
void test_guard_expired_unset_never_expires(void) {
    TEST_ASSERT_FALSE(guardExpired(0xFFFFFFFFu, 0, 1000));
    TEST_ASSERT_FALSE(guardExpired(5000, 0, 0));
}
void test_guard_expired_basic_and_wrap(void) {
    TEST_ASSERT_FALSE(guardExpired(10999, 1001, 10000));
    TEST_ASSERT_TRUE(guardExpired(11001, 1001, 10000));
    const uint32_t since = 0xFFFFFFF1u;            // millis() | 1 just before wrap
    TEST_ASSERT_FALSE(guardExpired(0x00000005u, since, 0x20u));
    TEST_ASSERT_TRUE(guardExpired(0x00000020u, since, 0x20u));
}
void test_guard_expired_future_stamp_not_expired(void) {
    TEST_ASSERT_FALSE(guardExpired(1000, 1001, 0));   // stamp 1 ms ahead of now
    TEST_ASSERT_FALSE(guardExpired(1000, 1001, 10000));
}
// ── Supervisor logic ────────────────────────────────────────────────────────
static Cfg cfg() {
    Cfg c = {};
    c.graceMs = 60000; c.silentMs = 90000; c.pollBeatMs = 30000; c.artBeatMs = 60000;
    c.mutexStuckMs = 100000; c.rebootAfterMs = 900000; c.rebootAfterMutexMs = 360000;
    c.idleMs = 120000;
    c.coolLatchMs = 30000; c.coolReconnectMs = 60000; c.coolCycleMs = 180000;
    c.coolResolveMs = 180000; c.coolRestartMs = 180000;
    return c;
}
static Signals healthy() {
    Signals s = {};
    s.wifiUp = true; s.rssiSane = true; s.gateway = GW_OK;
    s.speakerSelected = true; s.tasksRunning = true; s.artExpected = true;
    s.sonosSilentMs = 1000; s.pollBeatAgeMs = 1000; s.artBeatAgeMs = 1000;
    s.uptimeS = 3600; s.untouchedMs = 600000;
    return s;
}
static RestartGuard noRestarts() { RestartGuard g = {}; return g; }

void test_classify_ok(void) {
    TEST_ASSERT_EQUAL(CS_OK, classify(healthy(), cfg()));
}
void test_classify_priority(void) {
    Cfg c = cfg();
    Signals s = healthy();
    s.artBeatAgeMs = 70000;                    TEST_ASSERT_EQUAL(CS_ART_STUCK, classify(s, c));
    s.sonosSilentMs = 95000;                   TEST_ASSERT_EQUAL(CS_SPEAKER_SILENT, classify(s, c));
    s.pollBeatAgeMs = 31000;                   TEST_ASSERT_EQUAL(CS_POLL_STALLED, classify(s, c));
    s.netMutexStuckMs = 100000;                TEST_ASSERT_EQUAL(CS_MUTEX_STUCK, classify(s, c));
    s.gateway = GW_FAIL;                       TEST_ASSERT_EQUAL(CS_GATEWAY, classify(s, c));
    s.wifiUp = false;                          TEST_ASSERT_EQUAL(CS_WIFI_DOWN, classify(s, c));
}
void test_classify_thresholds_and_context(void) {
    Cfg c = cfg();
    Signals s = healthy();
    s.sonosSilentMs = 89999;  TEST_ASSERT_EQUAL(CS_OK, classify(s, c));
    s.sonosSilentMs = 90000;  TEST_ASSERT_EQUAL(CS_SPEAKER_SILENT, classify(s, c));
    s.speakerSelected = false; TEST_ASSERT_EQUAL(CS_OK, classify(s, c));   // nothing to ask
    s.speakerSelected = true; s.tasksRunning = false;
    s.pollBeatAgeMs = 99999;  TEST_ASSERT_EQUAL(CS_OK, classify(s, c));    // tasks not started yet
    s = healthy(); s.artExpected = false; s.artBeatAgeMs = 99999;
    TEST_ASSERT_EQUAL(CS_OK, classify(s, c));                               // clock screen: art idle
    s = healthy(); s.gateway = GW_UNKNOWN;
    TEST_ASSERT_EQUAL(CS_OK, classify(s, c));                               // unknown is neutral
    s = healthy(); s.latchedMask = 1;
    TEST_ASSERT_EQUAL(CS_ART_STUCK, classify(s, c));
}
// Runs next() every 20 s from t=0 and records the rungs in the order returned.
struct Walk { Rung seq[16]; uint32_t at[16]; int n; };
static Walk walk(Ladder& l, uint32_t t0, uint32_t spanMs, const Signals& s, const Cfg& c,
                 const RestartGuard& g) {
    Walk w = {};
    for (uint32_t t = 0; t <= spanMs; t += 20000) {
        Rung r = next(l, t0 + t, s, c, g);
        if (r != R_NONE && w.n < 16) { w.seq[w.n] = r; w.at[w.n] = t; w.n++; }
    }
    return w;
}
void test_grace_before_first_action(void) {
    Ladder l = {}; Signals s = healthy(); s.wifiUp = false;
    TEST_ASSERT_EQUAL(R_NONE, next(l, 1000, s, cfg(), noRestarts()));
    TEST_ASSERT_EQUAL(R_NONE, next(l, 60999, s, cfg(), noRestarts()));
    TEST_ASSERT_EQUAL(R_WIFI_RECONNECT, next(l, 61000, s, cfg(), noRestarts()));
}
void test_wifi_down_ladder_order_and_cooldowns(void) {
    Ladder l = {}; Signals s = healthy(); s.wifiUp = false;
    Walk w = walk(l, 1000, 1000000, s, cfg(), noRestarts());
    TEST_ASSERT_EQUAL(3, w.n);
    TEST_ASSERT_EQUAL(R_WIFI_RECONNECT, w.seq[0]);
    TEST_ASSERT_EQUAL(R_WIFI_CYCLE, w.seq[1]);
    TEST_ASSERT_EQUAL(R_REBOOT, w.seq[2]);
    TEST_ASSERT_TRUE(w.at[1] - w.at[0] >= 60000);     // reconnect cool-down honoured
    TEST_ASSERT_TRUE(w.at[2] - w.at[1] >= 180000);    // cycle cool-down honoured
    TEST_ASSERT_TRUE(w.at[2] >= 900000);              // not before 15 minutes unhealthy
}
void test_speaker_silent_skips_wifi_rungs_until_resolve_and_restart_tried(void) {
    Ladder l = {}; Signals s = healthy(); s.sonosSilentMs = 120000;
    s.gateway = GW_UNKNOWN;   // the router has not been probed: the full ladder stays
    Walk w = walk(l, 1000, 1000000, s, cfg(), noRestarts());
    TEST_ASSERT_EQUAL(4, w.n);
    TEST_ASSERT_EQUAL(R_RESOLVE_SPEAKERS, w.seq[0]);
    TEST_ASSERT_EQUAL(R_RESTART_SONOS_TASKS, w.seq[1]);
    TEST_ASSERT_EQUAL(R_WIFI_CYCLE, w.seq[2]);
    TEST_ASSERT_EQUAL(R_REBOOT, w.seq[3]);
    TEST_ASSERT_TRUE(w.at[1] - w.at[0] >= 180000);
    TEST_ASSERT_TRUE(w.at[2] - w.at[1] >= 180000);
}
void test_speaker_silent_with_gateway_ok_never_cycles_wifi_or_reboots(void) {
    Ladder l = {}; Signals s = healthy(); s.sonosSilentMs = 120000; s.gateway = GW_OK;
    Walk w = walk(l, 1000, 3600000, s, cfg(), noRestarts());   // an hour, past the 15 minute mark
    TEST_ASSERT_EQUAL(2, w.n);
    TEST_ASSERT_EQUAL(R_RESOLVE_SPEAKERS, w.seq[0]);
    TEST_ASSERT_EQUAL(R_RESTART_SONOS_TASKS, w.seq[1]);
    for (int i = 0; i < w.n; i++) {
        TEST_ASSERT_NOT_EQUAL(R_WIFI_CYCLE, w.seq[i]);
        TEST_ASSERT_NOT_EQUAL(R_REBOOT, w.seq[i]);
    }
}
void test_speaker_silent_with_gateway_fail_keeps_wifi_ladder(void) {
    Ladder l = {}; Signals s = healthy(); s.sonosSilentMs = 120000; s.gateway = GW_FAIL;
    Walk w = walk(l, 1000, 1000000, s, cfg(), noRestarts());
    bool cycle = false, reboot = false;
    for (int i = 0; i < w.n; i++) { cycle |= w.seq[i] == R_WIFI_CYCLE; reboot |= w.seq[i] == R_REBOOT; }
    TEST_ASSERT_TRUE(cycle);
    TEST_ASSERT_TRUE(reboot);
}
void test_speaker_link_signal_is_diagnostic_only(void) {
    Signals s = healthy(); s.speakerLink = 3;
    TEST_ASSERT_EQUAL(CS_OK, classify(s, cfg()));
}
void test_latched_flag_takes_rung_one_first(void) {
    Ladder l = {}; Signals s = healthy(); s.latchedMask = 2; s.sonosSilentMs = 120000;
    Walk w = walk(l, 1000, 400000, s, cfg(), noRestarts());
    TEST_ASSERT_EQUAL(R_CLEAR_LATCHES, w.seq[0]);
    TEST_ASSERT_EQUAL(R_RESOLVE_SPEAKERS, w.seq[1]);
    TEST_ASSERT_TRUE(w.at[1] - w.at[0] >= 30000);
}
void test_poll_stalled_restarts_tasks_not_wifi(void) {
    Ladder l = {}; Signals s = healthy(); s.pollBeatAgeMs = 45000;
    Walk w = walk(l, 1000, 700000, s, cfg(), noRestarts());
    TEST_ASSERT_EQUAL(R_CLEAR_LATCHES, w.seq[0]);
    TEST_ASSERT_EQUAL(R_RESTART_SONOS_TASKS, w.seq[1]);
    for (int i = 0; i < w.n; i++) TEST_ASSERT_NOT_EQUAL(R_WIFI_CYCLE, w.seq[i]);
}
void test_mutex_stuck_cycles_wifi_never_restarts_tasks(void) {
    Ladder l = {}; Signals s = healthy(); s.netMutexStuckMs = 150000; s.pollBeatAgeMs = 45000;
    Walk w = walk(l, 1000, 1000000, s, cfg(), noRestarts());
    bool cycled = false, rebooted = false;
    for (int i = 0; i < w.n; i++) {
        TEST_ASSERT_NOT_EQUAL(R_RESTART_SONOS_TASKS, w.seq[i]);
        if (w.seq[i] == R_WIFI_CYCLE) cycled = true;
        if (w.seq[i] == R_REBOOT) { rebooted = true; TEST_ASSERT_TRUE(w.at[i] >= 360000 && w.at[i] < 400000); }
    }
    TEST_ASSERT_TRUE(cycled);
    TEST_ASSERT_TRUE(rebooted);
}
void test_ladder_stops_and_resets_when_health_returns(void) {
    Ladder l = {}; Signals bad = healthy(); bad.wifiUp = false;
    next(l, 1000, bad, cfg(), noRestarts());
    TEST_ASSERT_EQUAL(R_WIFI_RECONNECT, next(l, 62000, bad, cfg(), noRestarts()));
    Signals ok = healthy();
    TEST_ASSERT_EQUAL(R_NONE, next(l, 82000, ok, cfg(), noRestarts()));
    TEST_ASSERT_EQUAL(0, l.unhealthySince);
    TEST_ASSERT_EQUAL(0, l.triedMask);
    // A new spell starts from the beginning, with its own grace period.
    TEST_ASSERT_EQUAL(R_NONE, next(l, 200000, bad, cfg(), noRestarts()));
    TEST_ASSERT_EQUAL(R_NONE, next(l, 250000, bad, cfg(), noRestarts()));
    TEST_ASSERT_EQUAL(R_WIFI_RECONNECT, next(l, 260000, bad, cfg(), noRestarts()));
}
void test_reboot_refusals(void) {
    Cfg c = cfg();
    RestartGuard g = noRestarts();
    Signals s = healthy(); s.wifiUp = false;
    TEST_ASSERT_TRUE(rebootAllowed(s, c, g));
    s.uptimeS = 599;        TEST_ASSERT_FALSE(rebootAllowed(s, c, g));
    s = healthy(); s.otaBusy = true;       TEST_ASSERT_FALSE(rebootAllowed(s, c, g));
    s = healthy(); s.untouchedMs = 119999; TEST_ASSERT_FALSE(rebootAllowed(s, c, g));
    s = healthy(); g.count = 2; g.ageS = 1000;
    TEST_ASSERT_FALSE(rebootAllowed(s, c, g));
}
void test_ladder_never_reboots_while_touched_or_during_ota(void) {
    Cfg c = cfg();
    Signals s = healthy(); s.wifiUp = false; s.untouchedMs = 5000;
    Ladder l = {};
    Walk w = walk(l, 1000, 1500000, s, c, noRestarts());
    for (int i = 0; i < w.n; i++) TEST_ASSERT_NOT_EQUAL(R_REBOOT, w.seq[i]);
    s = healthy(); s.wifiUp = false; s.otaBusy = true;
    l = Ladder{};
    w = walk(l, 1000, 1500000, s, c, noRestarts());
    TEST_ASSERT_EQUAL(0, w.n);
}
void test_restart_guard_window(void) {
    RestartGuard g = noRestarts();
    TEST_ASSERT_TRUE(canRestart(g, 600));
    TEST_ASSERT_FALSE(canRestart(g, 599));                  // too young
    recordRestart(g, 700);                                   // run 1 restarts
    TEST_ASSERT_EQUAL(1, g.count); TEST_ASSERT_EQUAL(0, g.ageS);
    TEST_ASSERT_TRUE(canRestart(g, 700));                    // one restart in the window
    recordRestart(g, 700);                                   // run 2 restarts
    TEST_ASSERT_EQUAL(2, g.count); TEST_ASSERT_EQUAL(700, g.ageS);
    TEST_ASSERT_FALSE(canRestart(g, 700));                   // limit: 2 in 6 h
    TEST_ASSERT_TRUE(limitReached(g, 700));
    TEST_ASSERT_FALSE(canRestart(g, 20899));                 // 700 + 20899 = 21599 s
    TEST_ASSERT_TRUE(canRestart(g, 20900));                  // 21600 s: window expired
    TEST_ASSERT_FALSE(limitReached(g, 20900));
    recordRestart(g, 20900);                                 // starts a fresh window
    TEST_ASSERT_EQUAL(1, g.count); TEST_ASSERT_EQUAL(0, g.ageS);
}
void test_ladder_refuses_reboot_after_two_restarts_then_allows_after_window(void) {
    Cfg c = cfg();
    RestartGuard g = noRestarts(); g.count = 2; g.ageS = 5000;
    Signals s = healthy(); s.wifiUp = false; s.uptimeS = 3600;
    Ladder l = {};
    Walk w = walk(l, 1000, 1500000, s, c, g);
    for (int i = 0; i < w.n; i++) TEST_ASSERT_NOT_EQUAL(R_REBOOT, w.seq[i]);
    s.uptimeS = 17000;       // 5000 + 17000 >= 21600
    l = Ladder{};
    w = walk(l, 1000, 1500000, s, c, g);
    TEST_ASSERT_EQUAL(R_REBOOT, w.seq[w.n - 1]);
}
void test_ladder_survives_clock_wrap(void) {
    Ladder l = {}; Signals s = healthy(); s.wifiUp = false;
    const uint32_t t0 = 0xFFFFFFFFu - 30000u;                // wraps during the grace period
    TEST_ASSERT_EQUAL(R_NONE, next(l, t0, s, cfg(), noRestarts()));
    TEST_ASSERT_EQUAL(R_NONE, next(l, t0 + 59000u, s, cfg(), noRestarts()));
    TEST_ASSERT_EQUAL(R_WIFI_RECONNECT, next(l, t0 + 60000u, s, cfg(), noRestarts()));
    TEST_ASSERT_EQUAL(R_NONE, next(l, t0 + 100000u, s, cfg(), noRestarts()));   // cool-down
    TEST_ASSERT_EQUAL(R_WIFI_CYCLE, next(l, t0 + 120000u, s, cfg(), noRestarts()));
}
void test_status_text(void) {
    TEST_ASSERT_EQUAL_STRING("Network: OK", statusText(statusFor(CS_OK, false, false)));
    TEST_ASSERT_EQUAL_STRING("Network: OK", statusText(statusFor(CS_ART_STUCK, false, false)));
    TEST_ASSERT_EQUAL_STRING("Network: Wi-Fi reconnecting", statusText(statusFor(CS_WIFI_DOWN, false, false)));
    TEST_ASSERT_EQUAL_STRING("Network: Wi-Fi reconnecting", statusText(statusFor(CS_GATEWAY, false, false)));
    TEST_ASSERT_EQUAL_STRING("Network: Speaker not answering", statusText(statusFor(CS_SPEAKER_SILENT, false, false)));
    TEST_ASSERT_EQUAL_STRING("Network: Speaker not answering", statusText(statusFor(CS_POLL_STALLED, true, false)));
    TEST_ASSERT_EQUAL_STRING("Network: Restarted by supervisor", statusText(statusFor(CS_OK, true, false)));
    TEST_ASSERT_EQUAL_STRING("Network: Restart limit reached", statusText(statusFor(CS_SPEAKER_SILENT, false, true)));
    TEST_ASSERT_EQUAL_STRING("Network: OK", statusText(statusFor(CS_OK, false, true)));   // limit only matters while unhealthy
}

// ── wifiBootDecide ──────────────────────────────────────────────────────────
// One evaluation per call; the tracker is shared across calls like the supervisor's static.
struct WbSim {
    uint32_t eligible = 0;
    uint32_t now = 1000;
    WifiBootDecision at(bool creds, bool up, bool ota, bool userOp, uint32_t downMs,
                        uint32_t untouched, const RestartGuard& g, uint32_t uptimeS = 200) {
        return wifiBootDecide(eligible, now, creds, up, ota, userOp, downMs, untouched, 30000, g, uptimeS);
    }
};
void test_wifi_boot_waits_for_grace(void) {
    const RestartGuard g = {0, 0};
    WbSim w;
    TEST_ASSERT_EQUAL(WB_NONE, w.at(true, false, false, false, 0, 99999, g).action);
    TEST_ASSERT_EQUAL(WB_NONE, w.at(true, false, false, false, WIFI_BOOT_GRACE_MS - 1, 99999, g).action);
    TEST_ASSERT_EQUAL(WB_COUNTDOWN, w.at(true, false, false, false, WIFI_BOOT_GRACE_MS, 99999, g).action);
}
void test_wifi_boot_countdown_seconds_10_to_1_then_restart(void) {
    const RestartGuard g = {0, 0};
    WbSim w;
    uint32_t down = WIFI_BOOT_GRACE_MS;
    for (uint32_t s = 10; s >= 1; s--) {
        const WifiBootDecision d = w.at(true, false, false, false, down, 99999, g);
        TEST_ASSERT_EQUAL(WB_COUNTDOWN, d.action);
        TEST_ASSERT_EQUAL_UINT32(s, d.secondsLeft);
        w.now += 999; down += 999;   // the last ms of the second still reads s
        TEST_ASSERT_EQUAL_UINT32(s, w.at(true, false, false, false, down, 99999, g).secondsLeft);
        w.now += 1; down += 1;
    }
    TEST_ASSERT_EQUAL(WB_RESTART, w.at(true, false, false, false, down, 99999, g).action);
}
void test_wifi_boot_no_credentials_never_restarts(void) {
    const RestartGuard g = {0, 0};
    WbSim w;
    TEST_ASSERT_EQUAL(WB_NONE, w.at(false, false, false, false, 3600000, 99999, g).action);
}
void test_wifi_boot_link_back_cancels(void) {
    const RestartGuard g = {0, 0};
    WbSim w;
    const uint32_t mid = WIFI_BOOT_GRACE_MS + 5000;
    TEST_ASSERT_EQUAL(WB_COUNTDOWN, w.at(true, false, false, false, mid, 99999, g).action);
    TEST_ASSERT_EQUAL(WB_NONE, w.at(true, true, false, false, mid, 99999, g).action);
    TEST_ASSERT_EQUAL_UINT32(0, w.eligible);
    w.now += 20000;
    TEST_ASSERT_EQUAL(WB_NONE, w.at(true, true, false, false, 600000, 99999, g).action);
}
// A veto that lifts late must still give the full 10 s notice before any restart.
static void expect_full_notice_after_veto(bool ota, bool userOp, uint32_t untouchedVetoed, uint32_t untouchedOk) {
    const RestartGuard g = {0, 0};
    WbSim w;
    const uint32_t down = 600000;   // disconnected far past grace + countdown
    TEST_ASSERT_EQUAL(WB_NONE, w.at(true, false, ota, userOp, down, untouchedVetoed, g).action);
    w.now += 1000;
    const WifiBootDecision d = w.at(true, false, false, false, down, untouchedOk, g);
    TEST_ASSERT_EQUAL(WB_COUNTDOWN, d.action);
    TEST_ASSERT_EQUAL_UINT32(10, d.secondsLeft);
    w.now += 9000;
    TEST_ASSERT_EQUAL(WB_COUNTDOWN, w.at(true, false, false, false, down, untouchedOk, g).action);
    w.now += 1000;
    TEST_ASSERT_EQUAL(WB_RESTART, w.at(true, false, false, false, down, untouchedOk, g).action);
}
void test_wifi_boot_ota_and_user_wifi_setup_veto(void) {
    expect_full_notice_after_veto(true, false, 99999, 99999);
    expect_full_notice_after_veto(false, true, 99999, 99999);
}
void test_wifi_boot_touch_postpones(void) {
    expect_full_notice_after_veto(false, false, 29999, 30000);
}
void test_wifi_boot_veto_during_countdown_cancels_and_restarts_notice(void) {
    const RestartGuard g = {0, 0};
    WbSim w;
    const uint32_t down = WIFI_BOOT_GRACE_MS;
    TEST_ASSERT_EQUAL(WB_COUNTDOWN, w.at(true, false, false, false, down, 99999, g).action);
    w.now += 8000;
    TEST_ASSERT_EQUAL(WB_COUNTDOWN, w.at(true, false, false, false, down + 8000, 99999, g).action);
    w.now += 1000;   // user touches the panel: cancel
    TEST_ASSERT_EQUAL(WB_NONE, w.at(true, false, false, false, down + 9000, 0, g).action);
    w.now += 5000;   // idle again: the notice starts over at 10 s, no immediate restart
    const WifiBootDecision d = w.at(true, false, false, false, down + 14000, 99999, g);
    TEST_ASSERT_EQUAL(WB_COUNTDOWN, d.action);
    TEST_ASSERT_EQUAL_UINT32(10, d.secondsLeft);
}
void test_wifi_boot_loop_guard_blocks_and_reopens(void) {
    RestartGuard g = {0, 0};
    uint32_t down = 600000;
    {   WbSim w;   // eligible, full notice, restart
        TEST_ASSERT_EQUAL(WB_COUNTDOWN, w.at(true, false, false, false, down, 99999, g, 200).action);
        w.now += WIFI_BOOT_COUNTDOWN_MS;
        TEST_ASSERT_EQUAL(WB_RESTART, w.at(true, false, false, false, down, 99999, g, 200).action); }
    recordRestart(g, 200);
    TEST_ASSERT_EQUAL_UINT32(1, g.count);
    {   WbSim w;   // one restart in the window: still allowed
        TEST_ASSERT_EQUAL(WB_COUNTDOWN, w.at(true, false, false, false, down, 99999, g, 200).action); }
    recordRestart(g, 200);
    TEST_ASSERT_EQUAL_UINT32(2, g.count);
    {   WbSim w;   // two in six hours: blocked, and no countdown is shown either
        TEST_ASSERT_EQUAL(WB_NONE, w.at(true, false, false, false, down, 99999, g, 200).action);
        TEST_ASSERT_EQUAL(WB_NONE, w.at(true, false, false, false, WIFI_BOOT_GRACE_MS + 1000, 99999, g, 200).action);
        TEST_ASSERT_EQUAL(WB_NONE, w.at(true, false, false, false, down, 99999, g, RESTART_WINDOW_S - g.ageS - 1).action);
        // The window ends 6 h after the first of the two: the notice runs first, then the restart.
        w.now += 1000;
        TEST_ASSERT_EQUAL(WB_COUNTDOWN, w.at(true, false, false, false, down, 99999, g, RESTART_WINDOW_S - g.ageS).action);
        w.now += WIFI_BOOT_COUNTDOWN_MS;
        TEST_ASSERT_EQUAL(WB_RESTART, w.at(true, false, false, false, down, 99999, g, RESTART_WINDOW_S - g.ageS).action); }
}
void test_wifi_boot_ignores_uptime_floor(void) {
    const RestartGuard g = {0, 0};
    WbSim w;
    TEST_ASSERT_TRUE(RESTART_MIN_UPTIME_S > 200);
    TEST_ASSERT_EQUAL(WB_COUNTDOWN, w.at(true, false, false, false, 600000, 99999, g, 200).action);
}
void test_wifi_boot_survives_clock_wrap_in_input(void) {
    // disconnectedMs is computed with sonos_sync's wrap-safe subtraction by the caller.
    const RestartGuard g = {0, 0};
    WbSim w;
    const uint32_t since = 0xFFFFF000u, now = since + WIFI_BOOT_GRACE_MS + 3000u;   // wraps past 0
    TEST_ASSERT_TRUE(now < since);
    w.now = now;
    TEST_ASSERT_EQUAL(WB_COUNTDOWN, w.at(true, false, false, false, (uint32_t)(now - since), 99999, g).action);
    w.now = 0xFFFFFFF0u;   // countdown started just before the wrap, ends just after it
    w.eligible = 0;
    TEST_ASSERT_EQUAL_UINT32(10, w.at(true, false, false, false, WIFI_BOOT_GRACE_MS, 99999, g).secondsLeft);
    w.now += 5000;   // wraps
    TEST_ASSERT_TRUE(w.now < 0xFFFFFFF0u);
    TEST_ASSERT_EQUAL_UINT32(5, w.at(true, false, false, false, WIFI_BOOT_GRACE_MS, 99999, g).secondsLeft);
}
int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_stalled_basic);
    RUN_TEST(test_stalled_survives_wrap);
    RUN_TEST(test_over_budget_basic);
    RUN_TEST(test_over_budget_survives_wrap);
    RUN_TEST(test_guard_expired_unset_never_expires);
    RUN_TEST(test_guard_expired_basic_and_wrap);
    RUN_TEST(test_guard_expired_future_stamp_not_expired);
    RUN_TEST(test_classify_ok);
    RUN_TEST(test_classify_priority);
    RUN_TEST(test_classify_thresholds_and_context);
    RUN_TEST(test_grace_before_first_action);
    RUN_TEST(test_wifi_down_ladder_order_and_cooldowns);
    RUN_TEST(test_speaker_silent_skips_wifi_rungs_until_resolve_and_restart_tried);
    RUN_TEST(test_speaker_silent_with_gateway_ok_never_cycles_wifi_or_reboots);
    RUN_TEST(test_speaker_silent_with_gateway_fail_keeps_wifi_ladder);
    RUN_TEST(test_speaker_link_signal_is_diagnostic_only);
    RUN_TEST(test_latched_flag_takes_rung_one_first);
    RUN_TEST(test_poll_stalled_restarts_tasks_not_wifi);
    RUN_TEST(test_mutex_stuck_cycles_wifi_never_restarts_tasks);
    RUN_TEST(test_ladder_stops_and_resets_when_health_returns);
    RUN_TEST(test_reboot_refusals);
    RUN_TEST(test_ladder_never_reboots_while_touched_or_during_ota);
    RUN_TEST(test_restart_guard_window);
    RUN_TEST(test_ladder_refuses_reboot_after_two_restarts_then_allows_after_window);
    RUN_TEST(test_ladder_survives_clock_wrap);
    RUN_TEST(test_status_text);
    RUN_TEST(test_wifi_boot_waits_for_grace);
    RUN_TEST(test_wifi_boot_countdown_seconds_10_to_1_then_restart);
    RUN_TEST(test_wifi_boot_no_credentials_never_restarts);
    RUN_TEST(test_wifi_boot_link_back_cancels);
    RUN_TEST(test_wifi_boot_ota_and_user_wifi_setup_veto);
    RUN_TEST(test_wifi_boot_touch_postpones);
    RUN_TEST(test_wifi_boot_veto_during_countdown_cancels_and_restarts_notice);
    RUN_TEST(test_wifi_boot_loop_guard_blocks_and_reopens);
    RUN_TEST(test_wifi_boot_ignores_uptime_floor);
    RUN_TEST(test_wifi_boot_survives_clock_wrap_in_input);
    return UNITY_END();
}
