/**
 * Host tests for include/transport_link_logic.h
 *
 *     pio test -e native -f test_transport_link
 */
#include <stdio.h>
#include <unity.h>
#include "transport_link_logic.h"
using namespace transport_link;
void setUp(void) {}
void tearDown(void) {}
// ── parseTransportState ──────────────────────────────────────────────────────
static TransportState parse(const char* v) {
    char b[160];
    snprintf(b, sizeof(b), "<u:GetTransportInfoResponse><CurrentTransportState>%s</CurrentTransportState>"
                           "<CurrentTransportStatus>OK</CurrentTransportStatus></u:GetTransportInfoResponse>", v);
    return parseTransportState(b);
}
void test_parse_states(void) {
    TEST_ASSERT_EQUAL(TS_PLAYING, parse("PLAYING"));
    TEST_ASSERT_EQUAL(TS_PAUSED, parse("PAUSED_PLAYBACK"));
    TEST_ASSERT_EQUAL(TS_STOPPED, parse("STOPPED"));
    TEST_ASSERT_EQUAL(TS_NO_MEDIA, parse("NO_MEDIA_PRESENT"));
    TEST_ASSERT_EQUAL(TS_TRANSITIONING, parse("TRANSITIONING"));
    TEST_ASSERT_EQUAL(TS_UNKNOWN, parse("SOMETHING_NEW"));
    TEST_ASSERT_EQUAL(TS_UNKNOWN, parseTransportState(nullptr));
    TEST_ASSERT_EQUAL(TS_UNKNOWN, parseTransportState(""));
}
void test_parse_paused_is_not_playing(void) {
    // Without the tag the old substring match must still not read PAUSED_PLAYBACK as PLAYING.
    TEST_ASSERT_EQUAL(TS_PAUSED, parseTransportState("PAUSED_PLAYBACK"));
    TEST_ASSERT_EQUAL(TS_PLAYING, parseTransportState("xPLAYINGx"));
}
// ── GlyphTracker ─────────────────────────────────────────────────────────────
void test_glyph_follows_steady_states(void) {
    GlyphTracker g;
    TEST_ASSERT_TRUE(g.update(TS_PLAYING, 100).showPause);
    TEST_ASSERT_FALSE(g.update(TS_PAUSED, 200).showPause);
    TEST_ASSERT_TRUE(g.update(TS_PLAYING, 300).showPause);
    TEST_ASSERT_FALSE(g.update(TS_STOPPED, 400).showPause);
    TEST_ASSERT_TRUE(g.update(TS_PLAYING, 500).showPause);
    TEST_ASSERT_FALSE(g.update(TS_NO_MEDIA, 600).showPause);
}
void test_glyph_starts_on_play(void) {
    GlyphTracker g;
    GlyphView v = g.update(TS_UNKNOWN, 5);
    TEST_ASSERT_FALSE(v.showPause);
    TEST_ASSERT_FALSE(v.pending);
}
void test_glyph_transitioning_debounce(void) {
    GlyphTracker g;
    g.update(TS_PLAYING, 1000);
    GlyphView v = g.update(TS_TRANSITIONING, 2000);
    TEST_ASSERT_TRUE(v.showPause);                    // keeps the last steady glyph
    TEST_ASSERT_FALSE(v.pending);
    v = g.update(TS_TRANSITIONING, 2000 + TRANSITION_PENDING_MS - 1);
    TEST_ASSERT_FALSE(v.pending);
    v = g.update(TS_TRANSITIONING, 2000 + TRANSITION_PENDING_MS);
    TEST_ASSERT_TRUE(v.pending);
    TEST_ASSERT_TRUE(v.showPause);
    v = g.update(TS_PAUSED, 4000);                    // resolved: glyph follows, pending clears
    TEST_ASSERT_FALSE(v.pending);
    TEST_ASSERT_FALSE(v.showPause);
}
void test_glyph_transition_restarts_after_steady(void) {
    GlyphTracker g;
    g.update(TS_PLAYING, 0);
    g.update(TS_TRANSITIONING, 100);
    g.update(TS_PLAYING, 500);
    TEST_ASSERT_FALSE(g.update(TS_TRANSITIONING, 5000).pending);   // new blip, fresh clock
}
void test_glyph_unknown_keeps_last(void) {
    GlyphTracker g;
    g.update(TS_PLAYING, 0);
    TEST_ASSERT_TRUE(g.update(TS_UNKNOWN, 100).showPause);
}
void test_glyph_transition_wrap(void) {
    GlyphTracker g;
    g.update(TS_PLAYING, 0xFFFFFF00u);
    g.update(TS_TRANSITIONING, 0xFFFFFF00u);
    TEST_ASSERT_FALSE(g.update(TS_TRANSITIONING, 0xFFFFFF00u + TRANSITION_PENDING_MS - 1).pending);
    TEST_ASSERT_TRUE(g.update(TS_TRANSITIONING, 0xFFFFFF00u + TRANSITION_PENDING_MS).pending);
}
// ── linkDown ─────────────────────────────────────────────────────────────────
// Selected long ago, answered at 100000, now 100000: healthy.
static LinkInputs healthy() {
    LinkInputs in{};
    in.wifiUp = true; in.speakerSelected = true; in.connected = true;
    in.supervisorSilent = false; in.errorCount = 0;
    in.nowMs = 100000; in.lastOkMs = 100000; in.lastFailMs = 0; in.selectedSinceMs = 1000;
    return in;
}
void test_link_healthy(void) {
    TEST_ASSERT_FALSE(linkDown(healthy()));
    TEST_ASSERT_EQUAL(LINK_OK, linkReason(healthy()));
}
void test_link_no_speaker_is_immediate(void) {
    LinkInputs in = healthy(); in.speakerSelected = false;
    TEST_ASSERT_EQUAL(LINK_NO_SPEAKER, linkReason(in));
}
void test_link_supervisor_silent_is_immediate(void) {
    LinkInputs in = healthy(); in.supervisorSilent = true;
    TEST_ASSERT_EQUAL(LINK_SPEAKER_SILENT, linkReason(in));
}
void test_link_hysteresis_boundary_with_failure(void) {
    LinkInputs in = healthy();
    in.lastFailMs = in.lastOkMs + 1;                  // an attempt failed after the last answer
    in.nowMs = in.lastOkMs + LINK_DOWN_MS - 1;        // 7.999 s
    TEST_ASSERT_FALSE(linkDown(in));
    in.nowMs = in.lastOkMs + LINK_DOWN_MS;            // 8.0 s
    TEST_ASSERT_TRUE(linkDown(in));
    TEST_ASSERT_EQUAL(LINK_SPEAKER_SILENT, linkReason(in));
}
void test_link_quiet_without_failure_stays_up_until_hard_limit(void) {
    // A long art download suppresses SOAP: no answer for a while, but no failed attempt either.
    LinkInputs in = healthy();
    in.nowMs = in.lastOkMs + LINK_DOWN_MS + 5000;
    TEST_ASSERT_FALSE(linkDown(in));
    in.nowMs = in.lastOkMs + LINK_DOWN_HARD_MS - 1;
    TEST_ASSERT_FALSE(linkDown(in));
    in.nowMs = in.lastOkMs + LINK_DOWN_HARD_MS;
    TEST_ASSERT_TRUE(linkDown(in));
}
void test_link_error_threshold_and_connected(void) {
    LinkInputs in = healthy();
    in.nowMs = in.lastOkMs + LINK_DOWN_MS;
    in.errorCount = LINK_ERR_THRESHOLD - 1;
    TEST_ASSERT_FALSE(linkDown(in));
    in.errorCount = LINK_ERR_THRESHOLD;
    TEST_ASSERT_TRUE(linkDown(in));
    in.errorCount = 0; in.connected = false;
    TEST_ASSERT_TRUE(linkDown(in));
}
void test_link_errors_alone_do_not_grey_a_recent_answer(void) {
    LinkInputs in = healthy();
    in.errorCount = 10; in.connected = false;         // answered 0 ms ago: hysteresis holds
    TEST_ASSERT_FALSE(linkDown(in));
}
void test_link_wifi_down_after_delay(void) {
    LinkInputs in = healthy(); in.wifiUp = false;
    TEST_ASSERT_FALSE(linkDown(in));                  // a Wi-Fi blip shorter than 8 s does not flicker
    in.nowMs = in.lastOkMs + LINK_DOWN_MS;
    TEST_ASSERT_EQUAL(LINK_WIFI_DOWN, linkReason(in));
}
void test_link_immediate_recovery(void) {
    LinkInputs in = healthy();
    in.lastFailMs = in.lastOkMs + 1; in.errorCount = 5; in.connected = false;
    in.nowMs = in.lastOkMs + 30000;
    TEST_ASSERT_TRUE(linkDown(in));
    in.lastOkMs = in.nowMs;                           // first success
    in.errorCount = 0; in.connected = true;
    TEST_ASSERT_FALSE(linkDown(in));
    // Down again needs a fresh LINK_DOWN_MS without an answer.
    in.lastFailMs = in.lastOkMs + 1;
    in.nowMs += LINK_DOWN_MS - 1;
    TEST_ASSERT_FALSE(linkDown(in));
    in.nowMs += 1;
    TEST_ASSERT_TRUE(linkDown(in));
}
void test_link_selection_resets_reference(void) {
    LinkInputs in = healthy();
    in.lastOkMs = 1000; in.lastFailMs = 2000; in.errorCount = 5; in.connected = false;
    in.nowMs = 60000;
    TEST_ASSERT_TRUE(linkDown(in));                   // old room, long silent
    in.selectedSinceMs = 59000;                       // the user just picked it
    TEST_ASSERT_FALSE(linkDown(in));
    in.nowMs = 59000 + LINK_DOWN_MS;
    TEST_ASSERT_TRUE(linkDown(in));
}
void test_link_never_answered(void) {
    LinkInputs in = healthy();
    in.lastOkMs = 0; in.selectedSinceMs = 0; in.connected = false;
    TEST_ASSERT_TRUE(linkDown(in));                   // nothing known: treated as long ago
    in.selectedSinceMs = in.nowMs - 100;
    TEST_ASSERT_FALSE(linkDown(in));
}
void test_link_wrap(void) {
    LinkInputs in = healthy();
    in.lastOkMs = 0xFFFFFFFFu - 3999u;                // 4 s before the wrap
    in.selectedSinceMs = in.lastOkMs - 100000u;       // far older than the answer
    in.lastFailMs = in.lastOkMs + 1;
    in.nowMs = 4000u;                                 // 8 s after the answer, across the wrap
    TEST_ASSERT_TRUE(linkDown(in));
    in.nowMs = 3999u;
    TEST_ASSERT_FALSE(linkDown(in));
}
int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_parse_states);
    RUN_TEST(test_parse_paused_is_not_playing);
    RUN_TEST(test_glyph_follows_steady_states);
    RUN_TEST(test_glyph_starts_on_play);
    RUN_TEST(test_glyph_transitioning_debounce);
    RUN_TEST(test_glyph_transition_restarts_after_steady);
    RUN_TEST(test_glyph_unknown_keeps_last);
    RUN_TEST(test_glyph_transition_wrap);
    RUN_TEST(test_link_healthy);
    RUN_TEST(test_link_no_speaker_is_immediate);
    RUN_TEST(test_link_supervisor_silent_is_immediate);
    RUN_TEST(test_link_hysteresis_boundary_with_failure);
    RUN_TEST(test_link_quiet_without_failure_stays_up_until_hard_limit);
    RUN_TEST(test_link_error_threshold_and_connected);
    RUN_TEST(test_link_errors_alone_do_not_grey_a_recent_answer);
    RUN_TEST(test_link_wifi_down_after_delay);
    RUN_TEST(test_link_immediate_recovery);
    RUN_TEST(test_link_selection_resets_reference);
    RUN_TEST(test_link_never_answered);
    RUN_TEST(test_link_wrap);
    return UNITY_END();
}
