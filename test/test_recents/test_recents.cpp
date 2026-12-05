/**
 * Host tests for include/recents_logic.h
 *
 *     pio test -e native -f test_recents
 *
 * The recents ring decides what the player's tile grid offers and what survives a
 * reboot, so what is tested is the part that goes wrong quietly: duplicates that
 * are not merged, an NVS string that outgrows its budget, a corrupt line that
 * takes the rest of the list with it, and the debounce that decides when music
 * started elsewhere counts as "played".
 */
#include <unity.h>
#include <stdio.h>
#include <string.h>
#include "recents_logic.h"
using namespace recents;
void setUp(void) {}
void tearDown(void) {}
static Entry mk(char type, char play, const char* title, const char* sub, const char* uri,
                const char* meta = "") {
    Entry e;
    TEST_ASSERT_TRUE(makeEntry(e, type, play, title, sub, uri, meta));
    return e;
}
// ── Ring ─────────────────────────────────────────────────────────────────────
void test_dedup_by_uri(void) {
    Ring r;
    r.push(mk('A', 'C', "Abbey Road", "The Beatles", "x-rincon-cpcontainer:1004206cabc?sid=9&flags=8"));
    r.push(mk('F', 'C', "Something else", "Favorite", "x-rincon-cpcontainer:1004206CABC?sid=9&flags=32"));
    TEST_ASSERT_EQUAL_INT(1, r.count());
    TEST_ASSERT_EQUAL_STRING("Something else", r.at(0).title);   // newest wins
    TEST_ASSERT_EQUAL_CHAR('A', r.at(0).type);                   // F never hides a specific type
    TEST_ASSERT_EQUAL_STRING("The Beatles", r.at(0).sub);        // informative sub kept
}
void test_same_object_different_service_is_not_a_duplicate(void) {
    Ring r;
    r.push(mk('A', 'C', "One", "x", "x-rincon-cpcontainer:abc?sid=9"));
    r.push(mk('A', 'C', "Two", "y", "x-rincon-cpcontainer:abc?sid=204"));
    TEST_ASSERT_EQUAL_INT(2, r.count());
}
void test_dedup_by_title_across_types(void) {
    Ring r;
    r.push(mk('S', 'U', "  Radio   Paradise ", "Radio", "x-sonosapi-stream:s1"));
    r.push(mk('S', 'U', "radio paradise", "Radio", "x-sonosapi-stream:s2"));
    TEST_ASSERT_EQUAL_INT(1, r.count());
}
void test_title_equal_but_types_incompatible_stays_two(void) {
    Ring r;
    r.push(mk('A', 'C', "Greatest Hits", "Queen", "x-rincon-cpcontainer:a"));
    r.push(mk('S', 'U', "Greatest Hits", "Radio", "x-sonosapi-stream:b"));
    TEST_ASSERT_EQUAL_INT(2, r.count());
}
void test_favourite_merges_with_album(void) {
    Ring r;
    r.push(mk('A', 'C', "Rumours", "Fleetwood Mac", "x-rincon-cpcontainer:r1"));
    r.push(mk('F', 'C', "Rumours", "Favorite", "x-rincon-cpcontainer:r2", "<DIDL/>"));
    TEST_ASSERT_EQUAL_INT(1, r.count());
    TEST_ASSERT_EQUAL_CHAR('A', r.at(0).type);
    TEST_ASSERT_EQUAL_STRING("Fleetwood Mac", r.at(0).sub);
    TEST_ASSERT_TRUE(r.at(0).hasMeta());
}
void test_merge_keeps_replayable_payload(void) {
    Ring r;
    r.push(mk('F', 'C', "Mix", "Favorite", "x-rincon-cpcontainer:m", "<DIDL>m</DIDL>"));
    r.push(mk('F', 'U', "Mix", "Favorite", "x-rincon-cpcontainer:m"));   // observed, no meta
    TEST_ASSERT_EQUAL_INT(1, r.count());
    TEST_ASSERT_EQUAL_CHAR('C', r.at(0).play);
    TEST_ASSERT_EQUAL_STRING("<DIDL>m</DIDL>", r.at(0).meta);
}
void test_cap_16_drops_oldest(void) {
    Ring r;
    char t[24], u[48];
    for (int i = 0; i < 20; i++) {
        snprintf(t, sizeof(t), "Title %d", i);
        snprintf(u, sizeof(u), "x-rincon-cpcontainer:%d", i);
        r.push(mk('A', 'C', t, "s", u));
    }
    TEST_ASSERT_EQUAL_INT(RING_MAX, r.count());
    TEST_ASSERT_EQUAL_STRING("Title 19", r.at(0).title);
    TEST_ASSERT_EQUAL_STRING("Title 4", r.at(15).title);
}
void test_repush_moves_to_front(void) {
    Ring r;
    r.push(mk('A', 'C', "A1", "s", "u:1"));
    r.push(mk('A', 'C', "A2", "s", "u:2"));
    r.push(mk('A', 'C', "A3", "s", "u:3"));
    r.push(mk('A', 'C', "A1", "s", "u:1"));
    TEST_ASSERT_EQUAL_INT(3, r.count());
    TEST_ASSERT_EQUAL_STRING("A1", r.at(0).title);
    TEST_ASSERT_EQUAL_STRING("A3", r.at(1).title);
    TEST_ASSERT_EQUAL_STRING("A2", r.at(2).title);
}
void test_meta_over_640_not_stored(void) {
    static char big[700];
    memset(big, 'x', sizeof(big) - 1);
    big[sizeof(big) - 1] = '\0';
    Entry e;
    TEST_ASSERT_TRUE(makeEntry(e, 'F', 'C', "Big", "s", "u:big", big));
    TEST_ASSERT_FALSE(e.hasMeta());           // dropped whole, never cut
    static char ok[640];
    memset(ok, 'y', sizeof(ok) - 1);
    ok[sizeof(ok) - 1] = '\0';                // 639 chars fit
    TEST_ASSERT_TRUE(makeEntry(e, 'F', 'C', "Ok", "s", "u:ok", ok));
    TEST_ASSERT_EQUAL_size_t(639, strlen(e.meta));
}
void test_makeEntry_rejects(void) {
    Entry e;
    TEST_ASSERT_FALSE(makeEntry(e, 'X', 'C', "t", "s", "u"));
    TEST_ASSERT_FALSE(makeEntry(e, 'A', 'Z', "t", "s", "u"));
    TEST_ASSERT_FALSE(makeEntry(e, 'A', 'C', "", "s", "u"));
    TEST_ASSERT_FALSE(makeEntry(e, 'A', 'C', "t", "s", ""));
    static char longUri[200];
    memset(longUri, 'u', sizeof(longUri) - 1);
    longUri[sizeof(longUri) - 1] = '\0';
    TEST_ASSERT_FALSE(makeEntry(e, 'A', 'C', "t", "s", longUri));    // a cut uri plays the wrong thing
}
void test_control_chars_sanitised_and_long_title_cut_on_char_boundary(void) {
    Entry e;
    TEST_ASSERT_TRUE(makeEntry(e, 'A', 'C', "a\x1f" "b\nc", "s", "u", "m\x1f" "n"));
    TEST_ASSERT_EQUAL_STRING("a b c", e.title);
    TEST_ASSERT_EQUAL_STRING("m n", e.meta);
    // 38 ASCII + a 2-byte char straddling the 39-byte limit must not leave half of it.
    char t[64];
    memset(t, 'a', 38);
    t[38] = '\0';
    strcat(t, "\xC3\xA9\xC3\xA9");
    TEST_ASSERT_TRUE(makeEntry(e, 'A', 'C', t, "s", "u"));
    TEST_ASSERT_EQUAL_size_t(38, strlen(e.title));
}
// ── Serialize / parse ────────────────────────────────────────────────────────
void test_round_trip(void) {
    Ring r;
    r.push(mk('S', 'U', "Station", "Radio", "x-sonosapi-stream:s1"));
    r.push(mk('A', 'C', "Album", "Artist", "x-rincon-cpcontainer:a", "<DIDL a=\"1\"/>"));
    r.push(mk('F', 'P', "Mix", "Favorite", "file:///jffs/mix.m3u"));
    static char buf[MAX_TEXT + 1];
    const size_t n = serialize(r, buf, sizeof(buf));
    TEST_ASSERT_EQUAL_size_t(strlen(buf), n);
    Ring q;
    TEST_ASSERT_EQUAL_INT(3, parse(buf, q));
    for (int i = 0; i < 3; i++) {
        TEST_ASSERT_EQUAL_CHAR(r.at(i).type, q.at(i).type);
        TEST_ASSERT_EQUAL_CHAR(r.at(i).play, q.at(i).play);
        TEST_ASSERT_EQUAL_STRING(r.at(i).title, q.at(i).title);
        TEST_ASSERT_EQUAL_STRING(r.at(i).sub, q.at(i).sub);
        TEST_ASSERT_EQUAL_STRING(r.at(i).uri, q.at(i).uri);
        TEST_ASSERT_EQUAL_STRING(r.at(i).meta, q.at(i).meta);
    }
}
static Ring bigRing(void) {
    Ring r;
    static char meta[600];
    memset(meta, 'm', sizeof(meta) - 1);
    meta[sizeof(meta) - 1] = '\0';
    char t[24], u[48];
    for (int i = 15; i >= 0; i--) {          // push oldest first so Title 0 is the newest
        snprintf(t, sizeof(t), "Title %d", i);
        snprintf(u, sizeof(u), "x-rincon-cpcontainer:%d", i);
        r.push(mk('A', 'C', t, "sub", u, meta));
    }
    return r;
}
void test_over_budget_drops_oldest_metas_first(void) {
    Ring r = bigRing();                       // 16 x ~650 B, far over 3600
    static char buf[MAX_TEXT + 1];
    const size_t n = serialize(r, buf, sizeof(buf));
    TEST_ASSERT_TRUE(n <= MAX_TEXT);
    Ring q;
    const int kept = parse(buf, q);
    TEST_ASSERT_TRUE(kept > 0);
    // The newest entries keep their meta, and no meta is kept behind one that lost it.
    bool lost = false;
    for (int i = 0; i < kept; i++) {
        if (!q.at(i).hasMeta()) lost = true;
        else TEST_ASSERT_FALSE(lost);
    }
    TEST_ASSERT_TRUE(q.at(0).hasMeta());
    TEST_ASSERT_EQUAL_STRING("Title 0", q.at(0).title);
}
void test_over_budget_then_drops_oldest_entries(void) {
    Ring r;
    static char big[640];
    memset(big, 'z', sizeof(big) - 1);
    big[sizeof(big) - 1] = '\0';
    // 16 entries with long titles and uris. At the full 3600 budget stripping the
    // metas is enough (16 x ~210 B), so a 1200 B buffer is used to force entry drops.
    char t[TITLE_MAX], u[URI_MAX];
    for (int i = 15; i >= 0; i--) {
        memset(t, 'a' + (i % 20), sizeof(t) - 1); t[sizeof(t) - 1] = '\0';
        memset(u, 'b' + (i % 20), sizeof(u) - 1); u[sizeof(u) - 1] = '\0';
        t[0] = (char)('A' + i);
        u[0] = (char)('A' + i);
        r.push(mk('A', 'C', t, "sub", u, big));
    }
    static char buf[1201];
    const size_t n = serialize(r, buf, sizeof(buf));
    TEST_ASSERT_TRUE(n <= 1200);
    Ring q;
    const int kept = parse(buf, q);
    TEST_ASSERT_TRUE(kept < 16);
    TEST_ASSERT_TRUE(kept > 0);
    for (int i = 0; i < kept; i++) TEST_ASSERT_EQUAL_CHAR((char)('A' + i), q.at(i).title[0]);   // oldest were cut
    TEST_ASSERT_FALSE(q.at(kept - 1).hasMeta());
}
void test_serialize_respects_small_cap(void) {
    Ring r = bigRing();
    char small[300];
    const size_t n = serialize(r, small, sizeof(small));
    TEST_ASSERT_TRUE(n < sizeof(small));
    TEST_ASSERT_EQUAL_size_t(strlen(small), n);
}
void test_parse_skips_bad_lines(void) {
    const char* text =
        "A\x1f" "C\x1f" "Good1\x1f" "s\x1f" "u:1\x1f" "\n"
        "garbage line\n"
        "Q\x1f" "C\x1f" "BadType\x1f" "s\x1f" "u:2\x1f" "\n"
        "A\x1f" "C\x1f" "\x1f" "s\x1f" "u:3\x1f" "\n"              // empty title
        "A\x1f" "C\x1f" "t\x1f" "s\x1f" "\x1f" "\n"                // empty uri
        "A\x1f" "C\x1f" "t\x1f" "s\x1f" "u\x1f" "m\x1f" "extra\n"  // seven fields
        "S\x1f" "U\x1f" "Good2\x1f" "Radio\x1f" "u:4\x1f" "meta";   // no trailing LF
    Ring q;
    TEST_ASSERT_EQUAL_INT(2, parse(text, q));
    TEST_ASSERT_EQUAL_STRING("Good1", q.at(0).title);
    TEST_ASSERT_EQUAL_STRING("Good2", q.at(1).title);
    TEST_ASSERT_EQUAL_STRING("meta", q.at(1).meta);
    TEST_ASSERT_EQUAL_INT(0, parse("", q));
    TEST_ASSERT_EQUAL_INT(0, parse(nullptr, q));
}
// ── Compose ──────────────────────────────────────────────────────────────────
static Item it(char src, int idx, char type, uint32_t keyU, uint32_t keyT, bool info = true,
               bool meta = true) {
    Item i;
    i.src = src; i.idx = idx; i.key = (uint32_t)(idx + 1); i.type = type;
    i.keyU = keyU; i.keyT = keyT; i.subInfo = info; i.hasMeta = meta;
    return i;
}
void test_compose_dedupes_and_merges(void) {
    Item in[3] = {
        it('R', 0, 'F', 5, 100, false, false),
        it('F', 0, 'A', 5, 100, true, true),      // same uri: merged into position 0
        it('F', 1, 'A', 6, 101),
    };
    Item out[9];
    const int n = compose(in, 3, 9, out, 9);
    TEST_ASSERT_EQUAL_INT(2, n);
    TEST_ASSERT_EQUAL_CHAR('F', out[0].src);       // the payload with metadata wins
    TEST_ASSERT_EQUAL_CHAR('A', out[0].type);
    TEST_ASSERT_EQUAL_INT(1, out[1].idx);
}
void test_compose_title_dup_needs_compatible_types(void) {
    Item in[3] = {
        it('R', 0, 'A', 1, 50),
        it('R', 1, 'S', 2, 50),    // same title, A vs S: kept
        it('R', 2, 'F', 3, 50),    // F matches the first: merged
    };
    Item out[9];
    TEST_ASSERT_EQUAL_INT(2, compose(in, 3, 9, out, 9));
}
void test_compose_quota_and_cap_on_9(void) {
    // 12 albums first, then 3 stations and 3 favourites. Quota = 9/4 = 2 per type.
    Item in[18];
    int  k = 0;
    for (int i = 0; i < 12; i++) in[k++] = it('R', i, 'A', 1000 + i, 2000 + i);
    for (int i = 0; i < 3; i++)  in[k++] = it('R', 20 + i, 'S', 3000 + i, 4000 + i);
    for (int i = 0; i < 3; i++)  in[k++] = it('F', i, 'F', 5000 + i, 6000 + i);
    Item out[9];
    const int n = compose(in, k, 9, out, 9);
    TEST_ASSERT_EQUAL_INT(9, n);
    int a = 0, s = 0, f = 0;
    for (int i = 0; i < n; i++) {
        if (out[i].type == 'A') a++; else if (out[i].type == 'S') s++; else f++;
    }
    TEST_ASSERT_TRUE(s >= 2);
    TEST_ASSERT_TRUE(f >= 2);
    TEST_ASSERT_EQUAL_INT(9, a + s + f);
    // Display order is candidate order.
    for (int i = 1; i < n; i++) TEST_ASSERT_TRUE(out[i].key != 0);
    TEST_ASSERT_EQUAL_INT(0, out[0].idx);
    TEST_ASSERT_EQUAL_CHAR('A', out[0].type);
}
void test_compose_quota_only_among_what_exists(void) {
    Item in[4];
    for (int i = 0; i < 4; i++) in[i] = it('R', i, 'A', 10 + i, 20 + i);
    Item out[9];
    TEST_ASSERT_EQUAL_INT(4, compose(in, 4, 9, out, 9));
    TEST_ASSERT_EQUAL_INT(0, compose(in, 0, 9, out, 9));
    TEST_ASSERT_EQUAL_INT(2, compose(in, 4, 2, out, 9));
}
// ── Observer ─────────────────────────────────────────────────────────────────
void test_observer_needs_8s_stability(void) {
    Observer o;
    TEST_ASSERT_FALSE(o.tick(1000, true, false, 7));
    TEST_ASSERT_FALSE(o.tick(8999, true, false, 7));
    TEST_ASSERT_TRUE(o.tick(9000, true, false, 7));
    TEST_ASSERT_FALSE(o.tick(9200, true, false, 7));         // once per session
}
void test_observer_key_change_restarts_the_clock(void) {
    Observer o;
    o.tick(0, true, false, 1);
    TEST_ASSERT_FALSE(o.tick(7000, true, false, 2));
    TEST_ASSERT_FALSE(o.tick(14999, true, false, 2));
    TEST_ASSERT_TRUE(o.tick(15000, true, false, 2));
}
void test_observer_pause_breaks_stability(void) {
    Observer o;
    o.tick(0, true, false, 1);
    o.tick(5000, false, false, 1);
    TEST_ASSERT_FALSE(o.tick(6000, true, false, 1));         // clock restarted at 6000
    TEST_ASSERT_FALSE(o.tick(13999, true, false, 1));
    TEST_ASSERT_TRUE(o.tick(14000, true, false, 1));
}
void test_observer_same_key_again_after_pause_is_same_session(void) {
    Observer o;
    o.tick(0, true, false, 1);
    TEST_ASSERT_TRUE(o.tick(8000, true, false, 1));
    o.tick(9000, false, false, 1);
    o.tick(100000, true, false, 1);
    TEST_ASSERT_FALSE(o.tick(120000, true, false, 1));       // 91 s gap < 10 min: same session
}
void test_observer_new_session_after_10_minutes(void) {
    Observer o;
    o.tick(0, true, false, 1);
    TEST_ASSERT_TRUE(o.tick(8000, true, false, 1));
    o.tick(9000, false, false, 1);
    const uint32_t back = 9000 + SESSION_GAP_MS;             // exactly the gap
    o.tick(back, true, false, 1);
    TEST_ASSERT_TRUE(o.tick(back + 8000, true, false, 1));
}
void test_observer_other_key_then_back_records_again(void) {
    Observer o;
    o.tick(0, true, false, 1);
    TEST_ASSERT_TRUE(o.tick(8000, true, false, 1));
    o.tick(9000, true, false, 2);
    TEST_ASSERT_TRUE(o.tick(17000, true, false, 2));
    o.tick(18000, true, false, 1);
    TEST_ASSERT_TRUE(o.tick(26000, true, false, 1));
}
void test_observer_ignores_line_in_and_tv_and_zero_key(void) {
    Observer o;
    for (uint32_t t = 0; t < 60000; t += 1000) TEST_ASSERT_FALSE(o.tick(t, true, true, 9));
    for (uint32_t t = 0; t < 60000; t += 1000) TEST_ASSERT_FALSE(o.tick(t, true, false, 0));
}
void test_observer_millis_wraparound(void) {
    Observer o;
    const uint32_t t0 = 0xFFFFFFFFu - 3000;                  // wraps 3 s into the window
    TEST_ASSERT_FALSE(o.tick(t0, true, false, 4));
    TEST_ASSERT_FALSE(o.tick(t0 + 7999, true, false, 4));
    TEST_ASSERT_TRUE(o.tick(t0 + 8000, true, false, 4));
    // The 10 min gap also survives a wrap.
    o.tick(t0 + 9000, false, false, 4);
    const uint32_t back = t0 + 9000 + SESSION_GAP_MS;
    o.tick(back, true, false, 4);
    TEST_ASSERT_TRUE(o.tick(back + 8000, true, false, 4));
}
void test_write_gate(void) {
    WriteGate g;
    TEST_ASSERT_FALSE(g.due(1000));                    // clean: nothing to write
    g.markDirty();
    TEST_ASSERT_TRUE(g.due(1000));                     // first write is not delayed
    TEST_ASSERT_TRUE(g.begin(1000, 111));              // new text: write
    g.committed(111);
    g.markDirty();
    TEST_ASSERT_FALSE(g.due(1000 + WriteGate::WRITE_GAP_MS - 1));   // inside the gap
    TEST_ASSERT_TRUE(g.due(1000 + WriteGate::WRITE_GAP_MS));
    TEST_ASSERT_FALSE(g.begin(1000 + WriteGate::WRITE_GAP_MS, 111)); // unchanged text: skip
    TEST_ASSERT_FALSE(g.dirty());
}
void test_write_gate_failed_write_retries_after_gap(void) {
    WriteGate g;
    g.setBaseline(5);
    g.markDirty();
    TEST_ASSERT_TRUE(g.begin(10, 6));
    g.failed();                                        // putString returned 0
    TEST_ASSERT_TRUE(g.dirty());
    TEST_ASSERT_FALSE(g.due(10 + WriteGate::WRITE_GAP_MS - 1));
    TEST_ASSERT_TRUE(g.due(10 + WriteGate::WRITE_GAP_MS));
    TEST_ASSERT_TRUE(g.begin(10 + WriteGate::WRITE_GAP_MS, 6));  // hash was not committed
}
void test_write_gate_millis_wraparound(void) {
    WriteGate g;
    g.markDirty();
    g.begin(0xFFFFFF00u, 1);
    g.committed(1);
    g.markDirty();
    TEST_ASSERT_FALSE(g.due(0x1000));                  // 4352 ms later across the wrap
    TEST_ASSERT_TRUE(g.due(0xFFFFFF00u + WriteGate::WRITE_GAP_MS));
}
void test_keys(void) {
    TEST_ASSERT_EQUAL_UINT32(0, keyUri(""));
    TEST_ASSERT_EQUAL_UINT32(0, keyTitle("   "));
    TEST_ASSERT_EQUAL_UINT32(keyTitle("Hello  World"), keyTitle(" hello world "));
    TEST_ASSERT_EQUAL_UINT32(keyUri("X:A?sid=1&x=2"), keyUri("x:a?sid=1&y=3"));
    TEST_ASSERT_TRUE(keyUri("x:a?sid=1") != keyUri("x:a?sid=2"));
    TEST_ASSERT_TRUE(subInformative("Queen"));
    TEST_ASSERT_FALSE(subInformative(" Favorite "));
    TEST_ASSERT_FALSE(subInformative("radio"));
    TEST_ASSERT_FALSE(subInformative(""));
}
// -- Plex reference (play kind X) --------------------------------------------
void test_play_kind_x_accepted_and_unknown_rejected(void) {
    Entry e;
    TEST_ASSERT_TRUE(makeEntry(e, 'A', 'X', "Example Album", "Example Artist", "plex:album:201"));
    TEST_ASSERT_EQUAL_CHAR('X', e.play);
    TEST_ASSERT_FALSE(makeEntry(e, 'A', 'Z', "Example Album", "x", "plex:album:201"));
    TEST_ASSERT_FALSE(makeEntry(e, 'A', 'x', "Example Album", "x", "plex:album:201"));
}
void test_x_survives_serialize_and_parse(void) {
    Ring r;
    r.push(mk('A', 'X', "Example Album", "Example Artist", "plex:album:201"));
    char buf[512];
    serialize(r, buf, sizeof(buf));
    Ring back;
    TEST_ASSERT_EQUAL_INT(1, parse(buf, back));
    TEST_ASSERT_EQUAL_CHAR('X', back.at(0).play);
    TEST_ASSERT_EQUAL_STRING("plex:album:201", back.at(0).uri);
}
void test_observed_u_does_not_replace_x(void) {
    Ring r;
    r.push(mk('A', 'X', "Example Album", "Example Artist", "plex:album:201"));
    r.push(mk('F', 'U', "Example Album", "", "http://192.0.2.10:32400/library/parts/9/1/file.mp3"));
    TEST_ASSERT_EQUAL_INT(1, r.count());
    TEST_ASSERT_EQUAL_CHAR('X', r.at(0).play);
    TEST_ASSERT_EQUAL_STRING("plex:album:201", r.at(0).uri);
    TEST_ASSERT_EQUAL_STRING("Example Artist", r.at(0).sub);
    // The reverse order: a newer reference does replace an older observed entry.
    Ring q;
    q.push(mk('F', 'U', "Example Album", "", "http://192.0.2.10:32400/library/parts/9/1/file.mp3"));
    q.push(mk('A', 'X', "Example Album", "Example Artist", "plex:album:201"));
    TEST_ASSERT_EQUAL_INT(1, q.count());
    TEST_ASSERT_EQUAL_CHAR('X', q.at(0).play);
}
void test_u_over_c_without_meta_is_unchanged_by_x_guard(void) {
    Ring r;
    r.push(mk('A', 'C', "Rumours", "Fleetwood Mac", "x-rincon-cpcontainer:r1", "<DIDL/>"));
    r.push(mk('F', 'U', "Rumours", "", "x-sonosapi-stream:zz"));
    TEST_ASSERT_EQUAL_INT(1, r.count());
    TEST_ASSERT_EQUAL_CHAR('C', r.at(0).play);   // the existing payload rule still applies
}

int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_dedup_by_uri);
    RUN_TEST(test_same_object_different_service_is_not_a_duplicate);
    RUN_TEST(test_dedup_by_title_across_types);
    RUN_TEST(test_title_equal_but_types_incompatible_stays_two);
    RUN_TEST(test_favourite_merges_with_album);
    RUN_TEST(test_merge_keeps_replayable_payload);
    RUN_TEST(test_cap_16_drops_oldest);
    RUN_TEST(test_repush_moves_to_front);
    RUN_TEST(test_meta_over_640_not_stored);
    RUN_TEST(test_makeEntry_rejects);
    RUN_TEST(test_control_chars_sanitised_and_long_title_cut_on_char_boundary);
    RUN_TEST(test_round_trip);
    RUN_TEST(test_over_budget_drops_oldest_metas_first);
    RUN_TEST(test_over_budget_then_drops_oldest_entries);
    RUN_TEST(test_serialize_respects_small_cap);
    RUN_TEST(test_parse_skips_bad_lines);
    RUN_TEST(test_compose_dedupes_and_merges);
    RUN_TEST(test_compose_title_dup_needs_compatible_types);
    RUN_TEST(test_compose_quota_and_cap_on_9);
    RUN_TEST(test_compose_quota_only_among_what_exists);
    RUN_TEST(test_observer_needs_8s_stability);
    RUN_TEST(test_observer_key_change_restarts_the_clock);
    RUN_TEST(test_observer_pause_breaks_stability);
    RUN_TEST(test_observer_same_key_again_after_pause_is_same_session);
    RUN_TEST(test_observer_new_session_after_10_minutes);
    RUN_TEST(test_observer_other_key_then_back_records_again);
    RUN_TEST(test_observer_ignores_line_in_and_tv_and_zero_key);
    RUN_TEST(test_observer_millis_wraparound);
    RUN_TEST(test_write_gate);
    RUN_TEST(test_write_gate_failed_write_retries_after_gap);
    RUN_TEST(test_write_gate_millis_wraparound);
    RUN_TEST(test_keys);
    RUN_TEST(test_play_kind_x_accepted_and_unknown_rejected);
    RUN_TEST(test_x_survives_serialize_and_parse);
    RUN_TEST(test_observed_u_does_not_replace_x);
    RUN_TEST(test_u_over_c_without_meta_is_unchanged_by_x_guard);
    return UNITY_END();
}
