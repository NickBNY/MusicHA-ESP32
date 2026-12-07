/**
 * Host tests for include/now_playing_match_logic.h
 *
 *     pio test -e native -f test_now_playing_match
 */
#include <unity.h>
#include "now_playing_match_logic.h"
using namespace npm;
void setUp(void) {}
void tearDown(void) {}
static Tile mk(const char* title, const char* sub, const char* uri, char type) {
    Tile t;
    t.keyU = recents::keyUri(uri);
    t.keyT = recents::keyTitle(title);
    t.key  = recents::keyTitleSub(title, sub);
    t.type = type;
    return t;
}
static Live live(bool playing, const char* uri, const char* track, const char* artist,
                 const char* album, const char* station = "", bool radio = false, uint32_t age = 100) {
    return makeLive(true, playing, radio, false, age, uri, track, artist, album, station);
}
static const Started NOSTART;
void test_uri_percent_and_entities_normalise_alike(void) {
    TEST_ASSERT_EQUAL_UINT32(recents::keyUri("x-rincon-cpcontainer:1006206cplaylist%3aPL_1?sid=204&flags=8300"),
                             recents::keyUri("x-rincon-cpcontainer:1006206cplaylist:pl_1?sid=204&amp;flags=8300"));
    TEST_ASSERT_EQUAL_UINT32(recents::keyUri("x-sonosapi-stream:s1&amp;x?sid=254"), recents::keyUri("x-sonosapi-stream:s1&x?sid=254"));
    TEST_ASSERT_TRUE(recents::keyUri("x:a?sid=1") != recents::keyUri("x:a?sid=2"));
    TEST_ASSERT_EQUAL_UINT32(recents::keyUri("x%00y"), recents::keyUri("x%00y"));   // %00 is not decoded
}
void test_favorite_container_matches_through_started_record(void) {
    Tile t[2] = { mk("Morning Mix", "Playlist", "x-rincon-cpcontainer:1006206cplaylist%3apl1?sid=204", 'F'),
                  mk("Jazz FM", "Radio", "x-sonosapi-stream:s1?sid=254", 'S') };
    // The live track has its own uri and album: only the started record names the tile.
    Live l = live(true, "x-sonos-http:track123.mp4?sid=204", "Some Song", "Some Artist", "Some Album");
    TEST_ASSERT_EQUAL(-1, best(t, 2, l, NOSTART));
    Started s; s.valid = true; s.keyU = t[0].keyU; s.keyT = t[0].keyT; s.type = 'F'; s.station = ST_NO;
    int sc = 0;
    TEST_ASSERT_EQUAL(0, best(t, 2, l, s, &sc));
    TEST_ASSERT_EQUAL(S_STARTED, sc);
    // A started container is not a station: a radio stream does not match it.
    Live r = live(true, "x-sonosapi-stream:s9?sid=254", "", "", "", "Other FM", true);
    TEST_ASSERT_EQUAL(-1, best(t, 2, r, s));
}
void test_radio_station_favorite(void) {
    Tile t[2] = { mk("Morning Mix", "Playlist", "x-rincon-cpcontainer:a", 'F'),
                  mk("Jazz FM", "Radio", "x-sonosapi-stream:s1?sid=254&flags=8224", 'S') };
    Live byUri = live(true, "x-sonosapi-stream:s1?sid=254&amp;flags=32", "Track", "Art", "", "", true);
    int sc = 0;
    TEST_ASSERT_EQUAL(1, best(t, 2, byUri, NOSTART, &sc));
    TEST_ASSERT_EQUAL(S_URI, sc);
    Live byName = live(true, "x-sonosapi-hls:zzz", "", "", "", "  JAZZ   fm ", true);
    TEST_ASSERT_EQUAL(1, best(t, 2, byName, NOSTART, &sc));
    TEST_ASSERT_EQUAL(S_STATION, sc);
}
void test_plex_album_matches_on_album_and_artist(void) {
    Tile t[1] = { mk("Kind of Blue", "Miles Davis", "plex:album:123", 'A') };
    // Live URI is a Plex media url (token inside, never matched on).
    Live l = live(true, "http://10.0.0.5:32400/library/parts/9/file.flac?X-Plex-Token=SECRET", "So What", "Miles Davis", "Kind of Blue");
    int sc = 0;
    TEST_ASSERT_EQUAL(0, best(t, 1, l, NOSTART, &sc));
    TEST_ASSERT_EQUAL(S_ALBUM_ART, sc);
    Live other = live(true, "http://x/y", "So What", "Someone Else", "Kind of Blue");
    TEST_ASSERT_EQUAL(0, best(t, 1, other, NOSTART, &sc));   // album title alone still points at it
    TEST_ASSERT_EQUAL(S_ALBUM, sc);
}
void test_same_album_as_favorite_and_recent_gives_one_tile(void) {
    Tile t[3] = { mk("Kind of Blue", "Miles Davis", "x-rincon-cpcontainer:r", 'A'),
                  mk("Kind of Blue", "Favorite", "x-rincon-cpcontainer:f", 'A'),
                  mk("Other", "x", "u", 'A') };
    Live l = live(true, "x", "So What", "Miles Davis", "Kind of Blue");
    TEST_ASSERT_EQUAL(0, best(t, 3, l, NOSTART));
    // The duplicate with the same key is not a rival.
    Tile d[2] = { t[0], t[0] };
    TEST_ASSERT_EQUAL(0, bestOther(d, 2, 0, l, NOSTART));
    // The tile whose title and sub both match wins over one that only shares the album name.
    Tile r[3] = { t[1], t[0], t[2] };
    TEST_ASSERT_EQUAL(1, best(r, 3, l, NOSTART));
    // Two tiles that score alike: the lower index, so exactly one tile is chosen.
    Tile twin[2] = { mk("Kind of Blue", "Miles D", "a", 'A'), mk("Kind of Blue", "Miles E", "b", 'A') };
    TEST_ASSERT_EQUAL(0, best(twin, 2, l, NOSTART));
    Tracker tr;
    const Out o = tr.update(1000, l, t, 3, NOSTART);
    TEST_ASSERT_EQUAL(PLAYING, o.mode);
    TEST_ASSERT_EQUAL_UINT32(t[0].key, o.key);
}
void test_paused_shows_dim_marker_after_grace(void) {
    Tile t[1] = { mk("Kind of Blue", "Miles Davis", "u", 'A') };
    Tracker tr;
    Live p = live(true, "x", "So What", "Miles Davis", "Kind of Blue");
    TEST_ASSERT_EQUAL(PLAYING, tr.update(0, p, t, 1, NOSTART).mode);
    Live np = p; np.playing = false;
    TEST_ASSERT_EQUAL(PLAYING, tr.update(100, np, t, 1, NOSTART).mode);          // an HLS gap
    TEST_ASSERT_EQUAL(PLAYING, tr.update(100 + GRACE_MS - 1, np, t, 1, NOSTART).mode);
    TEST_ASSERT_EQUAL(PAUSED, tr.update(100 + GRACE_MS, np, t, 1, NOSTART).mode);
    TEST_ASSERT_EQUAL(PLAYING, tr.update(5000, p, t, 1, NOSTART).mode);          // resumes
    // Paused for good: the marker is dropped after PAUSED_SHOW_MS.
    tr.update(6000, np, t, 1, NOSTART);
    TEST_ASSERT_EQUAL(PAUSED, tr.update(6000 + GRACE_MS, np, t, 1, NOSTART).mode);
    TEST_ASSERT_EQUAL(OFF, tr.update(6000 + PAUSED_SHOW_MS, np, t, 1, NOSTART).mode);
}
void test_transitioning_and_stale_hold(void) {
    Tile t[1] = { mk("Kind of Blue", "Miles Davis", "u", 'A') };
    Tracker tr;
    Live p = live(true, "x", "So What", "Miles Davis", "Kind of Blue");
    tr.update(0, p, t, 1, NOSTART);
    Live blank = live(true, "", "", "", "");               // loading: nothing known yet
    TEST_ASSERT_TRUE(blank.transitioning);
    TEST_ASSERT_EQUAL(PLAYING, tr.update(300, blank, t, 1, NOSTART).mode);
    TEST_ASSERT_EQUAL(PLAYING, tr.update(60000, blank, t, 1, NOSTART).mode);   // unknown is never "no"
    Live stale = p; stale.ageMs = STALE_MS + 1; stale.playing = false;
    TEST_ASSERT_EQUAL(PLAYING, tr.update(70000, stale, t, 1, NOSTART).mode);
    Live none = Live();                                    // no snapshot
    TEST_ASSERT_EQUAL(PLAYING, tr.update(70100, none, t, 1, NOSTART).mode);
}
void test_unmatched_metadata_holds_then_clears(void) {
    Tile t[1] = { mk("Kind of Blue", "Miles Davis", "u", 'A') };
    Tracker tr;
    tr.update(0, live(true, "x", "So What", "Miles Davis", "Kind of Blue"), t, 1, NOSTART);
    Live odd = live(true, "x2", "Other", "Other", "Other Album");
    TEST_ASSERT_EQUAL(PLAYING, tr.update(1000, odd, t, 1, NOSTART).mode);
    TEST_ASSERT_EQUAL(PLAYING, tr.update(HOLD_MS - 1, odd, t, 1, NOSTART).mode);
    TEST_ASSERT_EQUAL(OFF, tr.update(HOLD_MS, odd, t, 1, NOSTART).mode);
}
void test_nothing_playing_and_empty_metadata(void) {
    Tile t[1] = { mk("Kind of Blue", "Miles Davis", "u", 'A') };
    Tracker tr;
    Live idle = live(false, "", "", "", "");
    TEST_ASSERT_EQUAL(OFF, tr.update(0, idle, t, 1, NOSTART).mode);
    Live liveIn = makeLive(true, true, false, true, 10, "x-rincon-stream:RINCON_1", "", "", "", "");
    TEST_ASSERT_EQUAL(OFF, tr.update(10, liveIn, t, 1, NOSTART).mode);
    Tile empty[1] = { Tile() };                            // a tile without a title never matches
    TEST_ASSERT_EQUAL(-1, best(empty, 1, live(true, "x", "", "", ""), NOSTART));
    TEST_ASSERT_EQUAL(-1, best(nullptr, 0, live(true, "x", "a", "b", "c"), NOSTART));
}
void test_switch_needs_persistence_and_stickiness(void) {
    // X is held through the started record (50); the live album then names Y (60 vs 50 + 15: stays).
    Tile t[2] = { mk("Mix", "Playlist", "x-rincon-cpcontainer:mix", 'F'), mk("Album B", "Favorite", "ub", 'A') };
    Started s; s.valid = true; s.keyU = t[0].keyU; s.keyT = t[0].keyT; s.station = ST_NO;
    Tracker tr;
    TEST_ASSERT_EQUAL_UINT32(t[0].key, tr.update(0, live(true, "q", "t", "Z", "Q"), t, 2, s).key);
    Live weak = live(true, "y", "t", "Artist B", "Album B");                  // Y scores 60
    TEST_ASSERT_EQUAL_UINT32(t[0].key, tr.update(100, weak, t, 2, s).key);
    TEST_ASSERT_EQUAL_UINT32(t[0].key, tr.update(100 + 5 * SWITCH_MS, weak, t, 2, s).key);
    // Y becomes exact (album + artist = 80): it must persist for SWITCH_MS first.
    Tile t2[2] = { t[0], mk("Album B", "Artist B", "ub", 'A') };
    TEST_ASSERT_EQUAL_UINT32(t2[0].key, tr.update(10000, weak, t2, 2, s).key);
    TEST_ASSERT_EQUAL_UINT32(t2[0].key, tr.update(10000 + SWITCH_MS - 1, weak, t2, 2, s).key);
    TEST_ASSERT_EQUAL_UINT32(t2[1].key, tr.update(10000 + SWITCH_MS, weak, t2, 2, s).key);
    // Direct facts leave the old tile at once when it is no longer there at all: still debounced.
    Tracker u;
    Live a = live(true, "x", "t", "Artist A", "Album A");
    Tile ab[2] = { mk("Album A", "Artist A", "ua", 'A'), mk("Album B", "Artist B", "ub", 'A') };
    TEST_ASSERT_EQUAL_UINT32(ab[0].key, u.update(0, a, ab, 2, NOSTART).key);
    Live b = live(true, "y", "t", "Artist B", "Album B");
    TEST_ASSERT_EQUAL_UINT32(ab[0].key, u.update(100, b, ab, 2, NOSTART).key);
    TEST_ASSERT_EQUAL_UINT32(ab[1].key, u.update(100 + SWITCH_MS, b, ab, 2, NOSTART).key);
}
void test_wrap_safe_time(void) {
    Tile t[1] = { mk("Kind of Blue", "Miles Davis", "u", 'A') };
    Tracker tr;
    const uint32_t t0 = 0xFFFFFF00u;
    Live p = live(true, "x", "a", "Miles Davis", "Kind of Blue");
    Live np = p; np.playing = false;
    tr.update(t0, p, t, 1, NOSTART);
    tr.update(t0 + 10, np, t, 1, NOSTART);
    TEST_ASSERT_EQUAL(PLAYING, tr.update(t0 + 10 + GRACE_MS - 1, np, t, 1, NOSTART).mode);   // wraps past 0
    TEST_ASSERT_EQUAL(PAUSED, tr.update(t0 + 10 + GRACE_MS, np, t, 1, NOSTART).mode);
    Live odd = live(true, "q", "q", "q", "q");
    Tracker tr3;
    tr3.update(t0, p, t, 1, NOSTART);
    TEST_ASSERT_EQUAL(PLAYING, tr3.update(t0 + HOLD_MS - 1, odd, t, 1, NOSTART).mode);
    TEST_ASSERT_EQUAL(OFF, tr3.update(t0 + HOLD_MS, odd, t, 1, NOSTART).mode);
}
void test_single_track_favorite_by_track_title(void) {
    Tile t[1] = { mk("Imagine", "Favorite", "x-sonos-http:other", 'F') };
    Live l = live(true, "x-sonos-http:abc", "Imagine", "John Lennon", "Imagine (Remastered)");
    int sc = 0;
    TEST_ASSERT_EQUAL(0, best(t, 1, l, NOSTART, &sc));
    TEST_ASSERT_EQUAL(S_TRACK, sc);
}
int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_uri_percent_and_entities_normalise_alike);
    RUN_TEST(test_favorite_container_matches_through_started_record);
    RUN_TEST(test_radio_station_favorite);
    RUN_TEST(test_plex_album_matches_on_album_and_artist);
    RUN_TEST(test_same_album_as_favorite_and_recent_gives_one_tile);
    RUN_TEST(test_paused_shows_dim_marker_after_grace);
    RUN_TEST(test_transitioning_and_stale_hold);
    RUN_TEST(test_unmatched_metadata_holds_then_clears);
    RUN_TEST(test_nothing_playing_and_empty_metadata);
    RUN_TEST(test_switch_needs_persistence_and_stickiness);
    RUN_TEST(test_wrap_safe_time);
    RUN_TEST(test_single_track_favorite_by_track_title);
    return UNITY_END();
}
