/**
 * Host tests for include/plex_logic.h
 *
 *     pio test -e native -f test_plex
 *
 * Fixtures are shaped like a Plex Media Server JSON answer, with placeholder names,
 * the documentation address 192.0.2.10 and a fake token. Nothing here is captured
 * from a real server.
 */
#include <unity.h>
#include <stdio.h>
#include <string.h>
#include "plex_logic.h"
#include "recents_logic.h"
using namespace plex;
void setUp(void) {}
void tearDown(void) {}

static const char SECTIONS[] = R"JSON({"MediaContainer":{"size":2,"allowSync":false,"title1":"Plex Library","Directory":[
 {"allowSync":true,"art":"/:/resources/movie-fanart.jpg","key":"1","type":"movie","title":"Example Films","agent":"x"},
 {"allowSync":true,"key":"2","type":"artist","title":"Example Music","Location":[{"id":3,"path":"/srv/music"}]}]}})JSON";

static const char ARTISTS[] = R"JSON({"MediaContainer":{"size":2,"totalSize":57,"offset":10,"Metadata":[
 {"ratingKey":"101","key":"/library/metadata/101/children","type":"artist","title":"Example Artist","thumb":"/library/metadata/101/thumb/1700000000","summary":"long text"},
 {"ratingKey":"102","type":"artist","title":"Another Artist"}]}})JSON";

static const char ALBUMS[] = R"JSON({"MediaContainer":{"size":3,"totalSize":3,"offset":0,"Metadata":[
 {"ratingKey":"201","type":"album","title":"Example Album","parentTitle":"Example Artist","year":1999,"leafCount":12,"thumb":"/library/metadata/201/thumb/1"},
 {"ratingKey":"202","type":"album","title":"No Year","parentTitle":"Example Artist","leafCount":8},
 {"ratingKey":"203","type":"album","title":"No Artist","year":2005}]}})JSON";

static const char PLAYLISTS[] = R"JSON({"MediaContainer":{"size":2,"Metadata":[
 {"ratingKey":"301","type":"playlist","title":"Mix One","leafCount":25,"smart":false},
 {"ratingKey":"302","type":"playlist","title":"Single","leafCount":1}]}})JSON";

static const char TRACKS[] = R"JSON({"MediaContainer":{"size":4,"totalSize":4,"offset":0,"Metadata":[
 {"ratingKey":"401","type":"track","title":"Song One","grandparentTitle":"Example Artist","parentTitle":"Example Album","index":1,"duration":225000,"thumb":"/library/metadata/201/thumb/1",
  "Media":[{"id":1,"audioCodec":"mp3","container":"mp3","Part":[{"id":9,"key":"/library/parts/9/1700000000/file.mp3","file":"/srv/music/secret/path.mp3","container":"mp3"}]}]},
 {"ratingKey":"402","type":"track","title":"Song Two","grandparentTitle":"Example Artist","parentTitle":"Example Album","index":2,"duration":61000,"parentThumb":"/library/metadata/201/thumb/2",
  "Media":[{"audioCodec":"flac","container":"flac","Part":[{"key":"/library/parts/10/1700000001/file.flac"}]}]},
 {"ratingKey":"403","type":"track","title":"Song Three","grandparentTitle":"Example Artist","parentTitle":"Example Album","index":3,"duration":180000,
  "Media":[{"audioCodec":"opus","container":"ogg","Part":[{"key":"/library/parts/11/1700000002/file.opus","container":"ogg"}]}]},
 {"ratingKey":"404","type":"track","title":"No Media","index":4}]}})JSON";

static const char HTML401[] = "<html><head><title>Unauthorized</title></head><body><h1>401 Unauthorized</h1></body></html>";

// ── Parsing ──────────────────────────────────────────────────────────────────
void test_sections_keep_only_music(void) {
    Row rows[4];
    int n = -1;
    TEST_ASSERT_EQUAL(Err::Ok, parseSections(SECTIONS, strlen(SECTIONS), rows, 4, &n));
    TEST_ASSERT_EQUAL_INT(1, n);
    TEST_ASSERT_EQUAL_STRING("2", rows[0].key);
    TEST_ASSERT_EQUAL_STRING("Example Music", rows[0].title);
    TEST_ASSERT_TRUE(rows[0].kind == Kind::Section);
}
void test_artists_page(void) {
    Row rows[8];
    Page pg;
    TEST_ASSERT_EQUAL(Err::Ok, parseRows(ARTISTS, strlen(ARTISTS), Kind::Artist, rows, 8, pg));
    TEST_ASSERT_EQUAL_INT(2, pg.count);
    TEST_ASSERT_EQUAL_INT(57, pg.total);
    TEST_ASSERT_EQUAL_INT(10, pg.offset);
    TEST_ASSERT_EQUAL_STRING("101", rows[0].key);
    TEST_ASSERT_EQUAL_STRING("Example Artist", rows[0].title);
    TEST_ASSERT_EQUAL_STRING("", rows[0].sub);
    TEST_ASSERT_EQUAL_STRING("/library/metadata/101/thumb/1700000000", rows[0].thumb);
    TEST_ASSERT_EQUAL_STRING("", rows[1].thumb);
}
void test_albums_page_sub_line(void) {
    Row rows[8];
    Page pg;
    TEST_ASSERT_EQUAL(Err::Ok, parseRows(ALBUMS, strlen(ALBUMS), Kind::Album, rows, 8, pg));
    TEST_ASSERT_EQUAL_INT(3, pg.count);
    TEST_ASSERT_EQUAL_STRING("Example Artist (1999)", rows[0].sub);
    TEST_ASSERT_EQUAL_INT(12, rows[0].tracks);
    TEST_ASSERT_EQUAL_STRING("Example Artist", rows[1].sub);
    TEST_ASSERT_EQUAL_STRING("2005", rows[2].sub);
}
void test_playlists_sub_line_and_total_falls_back_to_size(void) {
    Row rows[4];
    Page pg;
    TEST_ASSERT_EQUAL(Err::Ok, parseRows(PLAYLISTS, strlen(PLAYLISTS), Kind::Playlist, rows, 4, pg));
    TEST_ASSERT_EQUAL_STRING("25 tracks", rows[0].sub);
    TEST_ASSERT_EQUAL_STRING("1 track", rows[1].sub);
    TEST_ASSERT_EQUAL_INT(2, pg.total);
    TEST_ASSERT_EQUAL_INT(0, pg.offset);
}
void test_rows_cap_smaller_than_page(void) {
    Row rows[2];
    Page pg;
    TEST_ASSERT_EQUAL(Err::Ok, parseRows(ALBUMS, strlen(ALBUMS), Kind::Album, rows, 2, pg));
    TEST_ASSERT_EQUAL_INT(2, pg.count);
    TEST_ASSERT_EQUAL_INT(3, pg.total);   // the server's total, not the stored count
}
void test_tracks_media_fields(void) {
    Track t[8];
    Page pg;
    TEST_ASSERT_EQUAL(Err::Ok, parseTracks(TRACKS, strlen(TRACKS), t, 8, pg));
    TEST_ASSERT_EQUAL_INT(4, pg.count);
    TEST_ASSERT_EQUAL_STRING("401", t[0].rk);
    TEST_ASSERT_EQUAL_STRING("Song One", t[0].title);
    TEST_ASSERT_EQUAL_STRING("Example Artist", t[0].artist);
    TEST_ASSERT_EQUAL_STRING("Example Album", t[0].album);
    TEST_ASSERT_EQUAL_STRING("mp3", t[0].codec);
    TEST_ASSERT_EQUAL_STRING("mp3", t[0].container);
    TEST_ASSERT_EQUAL_STRING("/library/parts/9/1700000000/file.mp3", t[0].partKey);
    TEST_ASSERT_EQUAL_UINT32(225000, t[0].durationMs);
    TEST_ASSERT_EQUAL_INT(1, t[0].index);
    TEST_ASSERT_EQUAL_STRING("flac", t[1].codec);
    TEST_ASSERT_EQUAL_STRING("flac", t[1].container);   // Media container is absent in Part, present in Media
    TEST_ASSERT_EQUAL_STRING("/library/metadata/201/thumb/2", t[1].thumb);   // parentThumb fallback
    TEST_ASSERT_EQUAL_STRING("opus", t[2].codec);
    TEST_ASSERT_EQUAL_STRING("", t[3].partKey);   // no Media
    TEST_ASSERT_EQUAL_STRING("", t[3].codec);
}
void test_part_file_path_is_never_loaded(void) {
    // The filter drops Part.file: the server's filesystem path must not reach any field.
    Track t[8];
    Page pg;
    parseTracks(TRACKS, strlen(TRACKS), t, 8, pg);
    for (int i = 0; i < pg.count; i++) {
        TEST_ASSERT_NULL(strstr(t[i].partKey, "secret"));
        TEST_ASSERT_NULL(strstr(t[i].title, "secret"));
    }
}
void test_tracks_cap_smaller_than_page(void) {
    Track t[3];
    Page pg;
    TEST_ASSERT_EQUAL(Err::Ok, parseTracks(TRACKS, strlen(TRACKS), t, 3, pg));
    TEST_ASSERT_EQUAL_INT(3, pg.count);
    TEST_ASSERT_EQUAL_INT(4, pg.total);
}
void test_malformed_and_empty(void) {
    Row rows[2];
    Page pg;
    int n = 0;
    TEST_ASSERT_EQUAL(Err::BadJson, parseRows("{\"MediaContainer\":{", 18, Kind::Artist, rows, 2, pg));
    TEST_ASSERT_EQUAL(Err::BadJson, parseRows(HTML401, strlen(HTML401), Kind::Artist, rows, 2, pg));
    TEST_ASSERT_EQUAL(Err::BadJson, parseSections("", 0, rows, 2, &n));
    TEST_ASSERT_EQUAL(Err::NoContainer, parseRows("{\"other\":1}", 11, Kind::Artist, rows, 2, pg));
    const char empty[] = "{\"MediaContainer\":{\"size\":0}}";
    TEST_ASSERT_EQUAL(Err::Ok, parseRows(empty, strlen(empty), Kind::Artist, rows, 2, pg));
    TEST_ASSERT_EQUAL_INT(0, pg.count);
    TEST_ASSERT_EQUAL_INT(0, pg.total);
    Track t[2];
    TEST_ASSERT_EQUAL(Err::Ok, parseTracks(empty, strlen(empty), t, 2, pg));
    TEST_ASSERT_EQUAL_INT(0, pg.count);
}
void test_utf8_truncation_never_cuts_a_sequence(void) {
    char out[7];
    // "aaaaa" + U+00E9 (2 bytes): cap 7 leaves room for 6 bytes, which would cut the e-acute.
    copyTrunc(out, sizeof(out), "aaaaa\xC3\xA9z");
    TEST_ASSERT_EQUAL_STRING("aaaaa", out);
    copyTrunc(out, sizeof(out), "aaaa\xC3\xA9z");   // fits exactly 6 bytes
    TEST_ASSERT_EQUAL_STRING("aaaa\xC3\xA9", out);
    char o3[6];
    copyTrunc(o3, sizeof(o3), "ab\xE2\x82\xAC" "cd");   // 3-byte sequence, cap 6 holds 5: "ab" + euro
    TEST_ASSERT_EQUAL_STRING("ab\xE2\x82\xAC", o3);
    char o4[5];
    copyTrunc(o4, sizeof(o4), "ab\xE2\x82\xAC" "cd");   // 4 bytes room, euro ends at 5
    TEST_ASSERT_EQUAL_STRING("ab", o4);
}
void test_long_title_is_truncated_on_a_boundary(void) {
    char json[400] = "{\"MediaContainer\":{\"Metadata\":[{\"ratingKey\":\"7\",\"title\":\"";
    for (int i = 0; i < 80; i++) strcat(json, "\xC3\xA9");   // 160 bytes
    strcat(json, "\"}]}}");
    Row rows[1];
    Page pg;
    TEST_ASSERT_EQUAL(Err::Ok, parseRows(json, strlen(json), Kind::Artist, rows, 1, pg));
    const size_t n = strlen(rows[0].title);
    TEST_ASSERT_TRUE(n <= TITLE_MAX - 1);
    TEST_ASSERT_EQUAL_UINT32(0, n % 2);
}

// ── Percent encoding and paths ───────────────────────────────────────────────
void test_percent_encode(void) {
    char b[64];
    TEST_ASSERT_EQUAL_UINT32(strlen("a%20b%2Fc"), percentEncode("a b/c", b, sizeof(b)));
    TEST_ASSERT_EQUAL_STRING("a%20b%2Fc", b);
    percentEncode("AZaz09-_.~", b, sizeof(b));
    TEST_ASSERT_EQUAL_STRING("AZaz09-_.~", b);
    percentEncode("\xC3\xA9&=", b, sizeof(b));
    TEST_ASSERT_EQUAL_STRING("%C3%A9%26%3D", b);
    char small[4];
    TEST_ASSERT_EQUAL_UINT32(0, percentEncode("a b", small, sizeof(small)));
    TEST_ASSERT_EQUAL_STRING("", small);
}
void test_path_builders(void) {
    char b[200];
    pathIdentity(b, sizeof(b));
    TEST_ASSERT_EQUAL_STRING("/identity", b);
    pathSections(b, sizeof(b));
    TEST_ASSERT_EQUAL_STRING("/library/sections", b);
    pathArtists("2", 30, 30, b, sizeof(b));
    TEST_ASSERT_EQUAL_STRING("/library/sections/2/all?type=8&sort=titleSort&X-Plex-Container-Start=30&X-Plex-Container-Size=30", b);
    pathAlbums("2", 0, 30, b, sizeof(b));
    TEST_ASSERT_EQUAL_STRING("/library/sections/2/all?type=9&sort=titleSort&X-Plex-Container-Start=0&X-Plex-Container-Size=30", b);
    pathRecentlyAdded("2", 0, 30, b, sizeof(b));
    TEST_ASSERT_EQUAL_STRING("/library/sections/2/recentlyAdded?type=9&X-Plex-Container-Start=0&X-Plex-Container-Size=30", b);
    pathChildren("101", 0, 50, b, sizeof(b));
    TEST_ASSERT_EQUAL_STRING("/library/metadata/101/children?X-Plex-Container-Start=0&X-Plex-Container-Size=50", b);
    pathPlaylists(0, 30, b, sizeof(b));
    TEST_ASSERT_EQUAL_STRING("/playlists?playlistType=audio&X-Plex-Container-Start=0&X-Plex-Container-Size=30", b);
    pathPlaylistItems("301", 50, 50, b, sizeof(b));
    TEST_ASSERT_EQUAL_STRING("/playlists/301/items?X-Plex-Container-Start=50&X-Plex-Container-Size=50", b);
    pathMetadata("401", b, sizeof(b));
    TEST_ASSERT_EQUAL_STRING("/library/metadata/401", b);
}
void test_path_builders_reject_bad_keys_and_overflow(void) {
    char b[200];
    TEST_ASSERT_EQUAL_UINT32(0, pathChildren("1/../2", 0, 50, b, sizeof(b)));
    TEST_ASSERT_EQUAL_STRING("", b);
    TEST_ASSERT_EQUAL_UINT32(0, pathArtists("", 0, 30, b, sizeof(b)));
    TEST_ASSERT_EQUAL_UINT32(0, pathPlaylistItems("12a", 0, 50, b, sizeof(b)));
    char small[20];
    TEST_ASSERT_EQUAL_UINT32(0, pathChildren("101", 0, 50, small, sizeof(small)));
    TEST_ASSERT_EQUAL_STRING("", small);
}

// ── Stream and art URLs ──────────────────────────────────────────────────────
static Track trackAt(int i) {
    Track t[8];
    Page pg;
    parseTracks(TRACKS, strlen(TRACKS), t, 8, pg);
    return t[i];
}
void test_direct_url_without_and_with_token(void) {
    char b[300];
    const Track t = trackAt(0);
    TEST_ASSERT_FALSE(usesTranscode(t));
    trackStreamUrl("192.0.2.10", 32400, "", t, "sonosesp-test", b, sizeof(b));
    TEST_ASSERT_EQUAL_STRING("http://192.0.2.10:32400/library/parts/9/1700000000/file.mp3", b);
    trackStreamUrl("192.0.2.10", 32400, nullptr, t, "sonosesp-test", b, sizeof(b));
    TEST_ASSERT_EQUAL_STRING("http://192.0.2.10:32400/library/parts/9/1700000000/file.mp3", b);
    trackStreamUrl("192.0.2.10", 32400, "FAKETOKEN123", t, "sonosesp-test", b, sizeof(b));
    TEST_ASSERT_EQUAL_STRING("http://192.0.2.10:32400/library/parts/9/1700000000/file.mp3?X-Plex-Token=FAKETOKEN123", b);
}
void test_transcode_url_for_opus_and_for_missing_part(void) {
    char b[400];
    const Track t = trackAt(2);
    TEST_ASSERT_TRUE(usesTranscode(t));
    trackStreamUrl("192.0.2.10", 32400, "", t, "sonosesp-test", b, sizeof(b));
    TEST_ASSERT_EQUAL_STRING("http://192.0.2.10:32400/music/:/transcode/universal/start.mp3?path=%2Flibrary%2Fmetadata%2F403"
                             "&mediaIndex=0&partIndex=0&protocol=http&directPlay=0&directStream=0&maxAudioBitrate=320"
                             "&X-Plex-Client-Identifier=sonosesp-test", b);
    trackStreamUrl("192.0.2.10", 32400, "FAKETOKEN123", t, "sonosesp-test", b, sizeof(b));
    TEST_ASSERT_NOT_NULL(strstr(b, "&X-Plex-Token=FAKETOKEN123"));
    const Track nm = trackAt(3);   // no Media: transcode by ratingKey
    TEST_ASSERT_TRUE(usesTranscode(nm));
    TEST_ASSERT_TRUE(trackStreamUrl("192.0.2.10", 32400, "", nm, "x", b, sizeof(b)) > 0);
    Track none = nm;
    none.rk[0] = '\0';
    TEST_ASSERT_EQUAL_UINT32(0, trackStreamUrl("192.0.2.10", 32400, "", none, "x", b, sizeof(b)));
}
void test_direct_url_with_existing_query_uses_ampersand(void) {
    char b[300];
    Track t = trackAt(0);
    strcpy(t.partKey, "/library/parts/9/1/file.mp3?download=1");
    trackStreamUrl("192.0.2.10", 32400, "FAKETOKEN123", t, "x", b, sizeof(b));
    TEST_ASSERT_NOT_NULL(strstr(b, "?download=1&X-Plex-Token=FAKETOKEN123"));
}
void test_url_overflow_returns_zero(void) {
    char b[20];
    TEST_ASSERT_EQUAL_UINT32(0, trackStreamUrl("192.0.2.10", 32400, "", trackAt(0), "x", b, sizeof(b)));
    TEST_ASSERT_EQUAL_STRING("", b);
}
void test_art_url(void) {
    char b[300];
    artUrl("192.0.2.10", 32400, "", "/library/metadata/201/thumb/1", b, sizeof(b));
    TEST_ASSERT_EQUAL_STRING("http://192.0.2.10:32400/photo/:/transcode?width=400&height=400&minSize=1&upscale=1"
                             "&url=%2Flibrary%2Fmetadata%2F201%2Fthumb%2F1", b);
    artUrl("192.0.2.10", 32400, "FAKETOKEN123", "/library/metadata/201/thumb/1", b, sizeof(b));
    TEST_ASSERT_NOT_NULL(strstr(b, "&X-Plex-Token=FAKETOKEN123"));
    TEST_ASSERT_EQUAL_UINT32(0, artUrl("192.0.2.10", 32400, "", "", b, sizeof(b)));
}

// ── Formats ──────────────────────────────────────────────────────────────────
void test_needs_transcode_table(void) {
    TEST_ASSERT_FALSE(needsTranscode("mp3", "mp3"));
    TEST_ASSERT_FALSE(needsTranscode("MP3", ""));
    TEST_ASSERT_FALSE(needsTranscode("aac", "mp4"));
    TEST_ASSERT_FALSE(needsTranscode("alac", "mp4"));
    TEST_ASSERT_FALSE(needsTranscode("flac", "flac"));
    TEST_ASSERT_FALSE(needsTranscode("vorbis", "ogg"));
    TEST_ASSERT_FALSE(needsTranscode("pcm_s16le", "wav"));
    TEST_ASSERT_FALSE(needsTranscode("wmav2", "asf"));
    TEST_ASSERT_FALSE(needsTranscode("aiff", "aiff"));
    TEST_ASSERT_TRUE(needsTranscode("opus", "ogg"));
    TEST_ASSERT_TRUE(needsTranscode("ape", "ape"));
    TEST_ASSERT_TRUE(needsTranscode("wavpack", "wv"));
    TEST_ASSERT_TRUE(needsTranscode("dsd_lsbf", "dsf"));
    TEST_ASSERT_TRUE(needsTranscode("dts", "dts"));
    TEST_ASSERT_TRUE(needsTranscode("musepack7", "mpc"));
    TEST_ASSERT_FALSE(needsTranscode("", "flac"));      // no codec: judged by container
    TEST_ASSERT_TRUE(needsTranscode("", "ogg"));        // could be opus
    TEST_ASSERT_TRUE(needsTranscode("", ""));
    TEST_ASSERT_TRUE(needsTranscode(nullptr, nullptr));
}
void test_mime_for(void) {
    TEST_ASSERT_EQUAL_STRING("audio/mpeg", mimeFor("mp3", "mp3"));
    TEST_ASSERT_EQUAL_STRING("audio/mp4", mimeFor("aac", "mp4"));
    TEST_ASSERT_EQUAL_STRING("audio/aac", mimeFor("aac", "aac"));
    TEST_ASSERT_EQUAL_STRING("audio/mp4", mimeFor("alac", "mp4"));
    TEST_ASSERT_EQUAL_STRING("audio/flac", mimeFor("flac", "flac"));
    TEST_ASSERT_EQUAL_STRING("audio/ogg", mimeFor("vorbis", "ogg"));
    TEST_ASSERT_EQUAL_STRING("audio/wav", mimeFor("pcm_s16le", "wav"));
    TEST_ASSERT_EQUAL_STRING("audio/x-ms-wma", mimeFor("wmav2", "asf"));
    TEST_ASSERT_EQUAL_STRING("audio/aiff", mimeFor("aiff", "aiff"));
    TEST_ASSERT_EQUAL_STRING("audio/flac", mimeFor("", "flac"));
    TEST_ASSERT_EQUAL_STRING("audio/mpeg", mimeFor("", ""));
}
void test_fmt_duration(void) {
    char b[16];
    fmtDuration(225000, b, sizeof(b));
    TEST_ASSERT_EQUAL_STRING("0:03:45", b);
    fmtDuration(0, b, sizeof(b));
    TEST_ASSERT_EQUAL_STRING("0:00:00", b);
    fmtDuration(3723000, b, sizeof(b));
    TEST_ASSERT_EQUAL_STRING("1:02:03", b);
    fmtDuration(36000000, b, sizeof(b));
    TEST_ASSERT_EQUAL_STRING("10:00:00", b);
    char tiny[4];
    TEST_ASSERT_EQUAL_UINT32(0, fmtDuration(225000, tiny, sizeof(tiny)));
}

// ── DIDL ─────────────────────────────────────────────────────────────────────
void test_xml_escape(void) {
    char b[64];
    xmlEscape("a&b<c>d\"e'f", b, sizeof(b));
    TEST_ASSERT_EQUAL_STRING("a&amp;b&lt;c&gt;d&quot;e&apos;f", b);
}
void test_didl_shape_and_escaping(void) {
    Track t = trackAt(1);
    strcpy(t.title, "Tom & Jerry <\"live\"> 'x'");
    char url[200], art[200], b[1700];
    trackStreamUrl("192.0.2.10", 32400, "FAKETOKEN123", t, "x", url, sizeof(url));
    artUrl("192.0.2.10", 32400, "FAKETOKEN123", t.thumb, art, sizeof(art));
    const size_t n = buildDidl(t, url, art, mimeFor(t.codec, t.container), b, sizeof(b));
    TEST_ASSERT_TRUE(n > 0 && n < 1600);
    TEST_ASSERT_EQUAL_UINT32(strlen(b), n);
    TEST_ASSERT_NOT_NULL(strstr(b, "<dc:title>Tom &amp; Jerry &lt;&quot;live&quot;&gt; &apos;x&apos;</dc:title>"));
    TEST_ASSERT_NOT_NULL(strstr(b, "<dc:creator>Example Artist</dc:creator>"));
    TEST_ASSERT_NOT_NULL(strstr(b, "<upnp:album>Example Album</upnp:album>"));
    TEST_ASSERT_NOT_NULL(strstr(b, "<upnp:originalTrackNumber>2</upnp:originalTrackNumber>"));
    TEST_ASSERT_NOT_NULL(strstr(b, "<res protocolInfo=\"http-get:*:audio/flac:*\" duration=\"0:01:01\">"));
    TEST_ASSERT_NOT_NULL(strstr(b, "file.flac?X-Plex-Token=FAKETOKEN123</res>"));
    TEST_ASSERT_NOT_NULL(strstr(b, "<upnp:class>object.item.audioItem.musicTrack</upnp:class>"));
    TEST_ASSERT_NOT_NULL(strstr(b, "&amp;url=%2Flibrary"));   // the art URL's & is escaped too
    TEST_ASSERT_NULL(strstr(b, "& "));
}
void test_didl_length_cap_with_worst_case_escaping(void) {
    Track t = trackAt(0);
    memset(t.title, '&', 90);   t.title[90] = '\0';        // 90 x "&amp;" = 450 bytes
    memset(t.artist, '"', 60);  t.artist[60] = '\0';       // 60 x "&quot;" = 360 bytes
    memset(t.album, '<', 60);   t.album[60] = '\0';
    char url[200], b[1700];
    trackStreamUrl("192.0.2.10", 32400, "FAKETOKEN123", t, "x", url, sizeof(url));
    const size_t n = buildDidl(t, url, "", "audio/mpeg", b, sizeof(b));
    TEST_ASSERT_TRUE(n > 0 && n < 1600);
    TEST_ASSERT_NOT_NULL(strstr(b, "</DIDL-Lite>"));
    char tiny[100];
    TEST_ASSERT_EQUAL_UINT32(0, buildDidl(t, url, "", "audio/mpeg", tiny, sizeof(tiny)));
    TEST_ASSERT_EQUAL_STRING("", tiny);
}
void test_didl_utf8_cut_at_boundary(void) {
    Track t = trackAt(0);
    memset(t.title, 0, sizeof(t.title));
    for (int i = 0; i < 40; i++) strcat(t.title, "\xC3\xA9");   // 80 bytes, under the 120 cap
    char b[1700];
    TEST_ASSERT_TRUE(buildDidl(t, "http://192.0.2.10:32400/x", "", "audio/mpeg", b, sizeof(b)) > 0);
    const char* s = strstr(b, "<dc:title>") + 10;
    const char* e = strstr(b, "</dc:title>");
    TEST_ASSERT_EQUAL_INT(80, (int)(e - s));
}

// ── Server address ───────────────────────────────────────────────────────────
void test_parse_server_address_accepts(void) {
    char h[64];
    int p = 0;
    TEST_ASSERT_TRUE(parseServerAddress("192.0.2.10", h, sizeof(h), &p));
    TEST_ASSERT_EQUAL_STRING("192.0.2.10", h);
    TEST_ASSERT_EQUAL_INT(32400, p);
    TEST_ASSERT_TRUE(parseServerAddress("192.0.2.10:8080", h, sizeof(h), &p));
    TEST_ASSERT_EQUAL_INT(8080, p);
    TEST_ASSERT_TRUE(parseServerAddress("http://plex.example.lan:32401/", h, sizeof(h), &p));
    TEST_ASSERT_EQUAL_STRING("plex.example.lan", h);
    TEST_ASSERT_EQUAL_INT(32401, p);
    TEST_ASSERT_TRUE(parseServerAddress("  HTTP://my-server_1  ", h, sizeof(h), &p));
    TEST_ASSERT_EQUAL_STRING("my-server_1", h);
    TEST_ASSERT_TRUE(parseServerAddress("host:65535", h, sizeof(h), &p));
    TEST_ASSERT_EQUAL_INT(65535, p);
}
void test_parse_server_address_rejects(void) {
    char h[64];
    int p = 7;
    TEST_ASSERT_FALSE(parseServerAddress("https://192.0.2.10", h, sizeof(h), &p));
    TEST_ASSERT_FALSE(parseServerAddress("", h, sizeof(h), &p));
    TEST_ASSERT_FALSE(parseServerAddress("   ", h, sizeof(h), &p));
    TEST_ASSERT_FALSE(parseServerAddress("http://", h, sizeof(h), &p));
    TEST_ASSERT_FALSE(parseServerAddress("a b", h, sizeof(h), &p));
    TEST_ASSERT_FALSE(parseServerAddress("host/path", h, sizeof(h), &p));
    TEST_ASSERT_FALSE(parseServerAddress("host:0", h, sizeof(h), &p));
    TEST_ASSERT_FALSE(parseServerAddress("host:65536", h, sizeof(h), &p));
    TEST_ASSERT_FALSE(parseServerAddress("host:12a", h, sizeof(h), &p));
    TEST_ASSERT_FALSE(parseServerAddress("host:", h, sizeof(h), &p));
    TEST_ASSERT_FALSE(parseServerAddress(":32400", h, sizeof(h), &p));
    TEST_ASSERT_FALSE(parseServerAddress("a:1:2", h, sizeof(h), &p));
    TEST_ASSERT_FALSE(parseServerAddress("ho$t", h, sizeof(h), &p));
    TEST_ASSERT_FALSE(parseServerAddress("[::1]", h, sizeof(h), &p));
    TEST_ASSERT_FALSE(parseServerAddress("-host", h, sizeof(h), &p));
    TEST_ASSERT_FALSE(parseServerAddress(nullptr, h, sizeof(h), &p));
    char small[4];
    TEST_ASSERT_FALSE(parseServerAddress("192.0.2.10", small, sizeof(small), &p));
    TEST_ASSERT_EQUAL_INT(7, p);   // untouched on failure
}

// ── Status text ──────────────────────────────────────────────────────────────
void test_classify_status(void) {
    TEST_ASSERT_TRUE(classifyStatus(200, true).code == Conn::Ok);
    TEST_ASSERT_TRUE(classifyStatus(200, false).code == Conn::NotPlex);
    TEST_ASSERT_TRUE(classifyStatus(401, false).code == Conn::TokenRejected);
    TEST_ASSERT_TRUE(classifyStatus(403, false).code == Conn::NeedSecure);
    TEST_ASSERT_TRUE(classifyStatus(301, false).code == Conn::NeedSecure);
    TEST_ASSERT_TRUE(classifyStatus(400, false).code == Conn::NeedSecure);
    TEST_ASSERT_NOT_NULL(strstr(classifyStatus(403, false).text, "Preferred"));
    TEST_ASSERT_TRUE(classifyStatus(404, false).code == Conn::NotFound);
    TEST_ASSERT_TRUE(classifyStatus(500, false).code == Conn::OtherHttp);
    for (int c = 0; c >= -11; c--) {   // every HTTPClient error maps to something the user can read
        const Status s = classifyStatus(c, false);
        TEST_ASSERT_NOT_NULL(s.text);
        TEST_ASSERT_TRUE(s.code == Conn::Unreachable || s.code == Conn::NeedSecure || s.code == Conn::NotPlex);
    }
    TEST_ASSERT_TRUE(classifyStatus(-1, false).code == Conn::Unreachable);
    TEST_ASSERT_TRUE(classifyStatus(-11, false).code == Conn::Unreachable);
    TEST_ASSERT_TRUE(classifyStatus(-5, false).code == Conn::NeedSecure);
}
void test_html_401_body_is_not_json(void) {
    // The caller decides bodyLooksJson from the first byte; the 401 mapping does not depend on it.
    TEST_ASSERT_TRUE(HTML401[0] != '{');
    TEST_ASSERT_TRUE(classifyStatus(401, HTML401[0] == '{').code == Conn::TokenRejected);
}
void test_masked_len_text(void) {
    char b[32];
    maskedLenText(0, b, sizeof(b));
    TEST_ASSERT_EQUAL_STRING("not set", b);
    maskedLenText(20, b, sizeof(b));
    TEST_ASSERT_EQUAL_STRING("saved, 20 characters", b);
    maskedLenText(1, b, sizeof(b));
    TEST_ASSERT_EQUAL_STRING("saved, 1 character", b);
}

// ── Token redaction ──────────────────────────────────────────────────────────
void test_redact_token(void) {
    char b[200];
    redactToken("http://192.0.2.10:32400/library/parts/9/1/file.mp3?X-Plex-Token=FAKETOKEN123", b, sizeof(b));
    TEST_ASSERT_EQUAL_STRING("http://192.0.2.10:32400/library/parts/9/1/file.mp3?X-Plex-Token=***", b);
    redactToken("http://h/x?a=1&X-Plex-Token=FAKETOKEN123&b=2", b, sizeof(b));
    TEST_ASSERT_EQUAL_STRING("http://h/x?a=1&X-Plex-Token=***&b=2", b);
    redactToken("/getaa?u=http%3A%2F%2Fh%2Fx%3FX-Plex-Token%3DFAKETOKEN123%26b%3D2", b, sizeof(b));
    TEST_ASSERT_EQUAL_STRING("/getaa?u=http%3A%2F%2Fh%2Fx%3FX-Plex-Token%3D***%26b%3D2", b);
    redactToken("X-Plex-Token=AAA and X-Plex-Token=BBB", b, sizeof(b));
    TEST_ASSERT_EQUAL_STRING("X-Plex-Token=*** and X-Plex-Token=***", b);
    redactToken("http://192.0.2.10:32400/identity", b, sizeof(b));
    TEST_ASSERT_EQUAL_STRING("http://192.0.2.10:32400/identity", b);
    char small[24];
    redactToken("http://h/x?X-Plex-Token=FAKETOKEN123", small, sizeof(small));
    TEST_ASSERT_EQUAL_UINT32(23, strlen(small));
    TEST_ASSERT_NULL(strstr(small, "FAKE"));
}
void test_is_plex_media_uri(void) {
    TEST_ASSERT_TRUE(isPlexMediaUri("http://192.0.2.10:32400/library/parts/9/1/file.mp3?X-Plex-Token=x"));
    TEST_ASSERT_TRUE(isPlexMediaUri("http://h:32400/music/:/transcode/universal/start.mp3?path=1"));
    TEST_ASSERT_FALSE(isPlexMediaUri("x-rincon-cpcontainer:1004206cabc?sid=9"));
    TEST_ASSERT_FALSE(isPlexMediaUri("plex:album:201"));
    TEST_ASSERT_FALSE(isPlexMediaUri(""));
    TEST_ASSERT_FALSE(isPlexMediaUri(nullptr));
}

// ── References ───────────────────────────────────────────────────────────────
void test_ref_round_trip(void) {
    char ref[40], rk[16];
    Kind k;
    TEST_ASSERT_TRUE(makeRef(Kind::Album, "201", ref, sizeof(ref)) > 0);
    TEST_ASSERT_EQUAL_STRING("plex:album:201", ref);
    TEST_ASSERT_TRUE(parseRef(ref, &k, rk, sizeof(rk)));
    TEST_ASSERT_TRUE(k == Kind::Album);
    TEST_ASSERT_EQUAL_STRING("201", rk);
    makeRef(Kind::Track, "401", ref, sizeof(ref));
    TEST_ASSERT_EQUAL_STRING("plex:track:401", ref);
    TEST_ASSERT_TRUE(parseRef(ref, &k, rk, sizeof(rk)) && k == Kind::Track);
    makeRef(Kind::Playlist, "301", ref, sizeof(ref));
    TEST_ASSERT_EQUAL_STRING("plex:playlist:301", ref);
    TEST_ASSERT_TRUE(parseRef(ref, &k, rk, sizeof(rk)) && k == Kind::Playlist);
    TEST_ASSERT_TRUE(makeRef(Kind::Album, "123456789012345", ref, sizeof(ref)) > 0);   // 15 digits
}
void test_ref_rejections(void) {
    char ref[40], rk[16];
    Kind k = Kind::Artist;
    TEST_ASSERT_EQUAL_UINT32(0, makeRef(Kind::Album, "12a", ref, sizeof(ref)));
    TEST_ASSERT_EQUAL_UINT32(0, makeRef(Kind::Album, "", ref, sizeof(ref)));
    TEST_ASSERT_EQUAL_UINT32(0, makeRef(Kind::Album, "1234567890123456", ref, sizeof(ref)));   // 16 digits
    TEST_ASSERT_EQUAL_UINT32(0, makeRef(Kind::Artist, "1", ref, sizeof(ref)));
    TEST_ASSERT_EQUAL_UINT32(0, makeRef(Kind::Album, "201", ref, 8));
    TEST_ASSERT_FALSE(parseRef("plex:album:", &k, rk, sizeof(rk)));
    TEST_ASSERT_FALSE(parseRef("plex:album:12x", &k, rk, sizeof(rk)));
    TEST_ASSERT_FALSE(parseRef("plex:album:1 2", &k, rk, sizeof(rk)));
    TEST_ASSERT_FALSE(parseRef("plex:artist:5", &k, rk, sizeof(rk)));
    TEST_ASSERT_FALSE(parseRef("plexalbum:5", &k, rk, sizeof(rk)));
    TEST_ASSERT_FALSE(parseRef("x-rincon-cpcontainer:5", &k, rk, sizeof(rk)));
    TEST_ASSERT_FALSE(parseRef("plex:album:1234567890123456", &k, rk, sizeof(rk)));
    TEST_ASSERT_FALSE(parseRef(nullptr, &k, rk, sizeof(rk)));
    TEST_ASSERT_TRUE(k == Kind::Artist);   // untouched on failure
}

// ── Chunked decoding ─────────────────────────────────────────────────────────
static const char CHUNKED[] = "5\r\nHello\r\n6;ext=1\r\n World\r\n0\r\nTrailer: x\r\n\r\n";

void test_chunk_decoder_whole_body(void) {
    ChunkDecoder d;
    uint8_t out[64];
    const ChunkDecoder::Result r = d.feed((const uint8_t*)CHUNKED, strlen(CHUNKED), out, sizeof(out));
    TEST_ASSERT_TRUE(d.done());
    TEST_ASSERT_FALSE(d.error());
    TEST_ASSERT_EQUAL_UINT32(strlen(CHUNKED), r.consumed);
    TEST_ASSERT_EQUAL_UINT32(11, r.produced);
    TEST_ASSERT_EQUAL_MEMORY("Hello World", out, 11);
}
void test_chunk_decoder_byte_at_a_time(void) {
    ChunkDecoder d;
    uint8_t out[64];
    size_t produced = 0;
    for (size_t i = 0; CHUNKED[i]; i++) {
        const ChunkDecoder::Result r = d.feed((const uint8_t*)CHUNKED + i, 1, out + produced, sizeof(out) - produced);
        TEST_ASSERT_EQUAL_UINT32(1, r.consumed);
        produced += r.produced;
    }
    TEST_ASSERT_TRUE(d.done());
    TEST_ASSERT_EQUAL_UINT32(11, produced);
    TEST_ASSERT_EQUAL_MEMORY("Hello World", out, 11);
}
void test_chunk_decoder_small_output_buffer(void) {
    ChunkDecoder d;
    uint8_t out[4];
    char got[32] = {0};
    size_t g = 0, pos = 0;
    const size_t len = strlen(CHUNKED);
    int guard = 0;
    while (!d.done() && !d.error() && guard++ < 100) {
        const ChunkDecoder::Result r = d.feed((const uint8_t*)CHUNKED + pos, len - pos, out, sizeof(out));
        memcpy(got + g, out, r.produced);
        g += r.produced;
        pos += r.consumed;
    }
    TEST_ASSERT_TRUE(d.done());
    TEST_ASSERT_EQUAL_STRING("Hello World", got);
}
void test_chunk_decoder_hex_sizes_and_lf_only(void) {
    ChunkDecoder d;
    uint8_t out[64];
    const char* in = "A\r\n0123456789\r\n0\r\n\r\n";
    const ChunkDecoder::Result r = d.feed((const uint8_t*)in, strlen(in), out, sizeof(out));
    TEST_ASSERT_TRUE(d.done());
    TEST_ASSERT_EQUAL_UINT32(10, r.produced);
}
void test_chunk_decoder_stops_after_done(void) {
    ChunkDecoder d;
    uint8_t out[16];
    const char* in = "1\r\nx\r\n0\r\n\r\nGET /next";
    const ChunkDecoder::Result r = d.feed((const uint8_t*)in, strlen(in), out, sizeof(out));
    TEST_ASSERT_TRUE(d.done());
    TEST_ASSERT_EQUAL_UINT32(strlen("1\r\nx\r\n0\r\n\r\n"), r.consumed);
}
void test_chunk_decoder_errors(void) {
    uint8_t out[16];
    {
        ChunkDecoder d;
        const char* in = "zz\r\nabc";
        d.feed((const uint8_t*)in, strlen(in), out, sizeof(out));
        TEST_ASSERT_TRUE(d.error());
        TEST_ASSERT_FALSE(d.done());
    }
    {
        ChunkDecoder d;
        const char* in = "\r\nabc";   // no size at all
        d.feed((const uint8_t*)in, strlen(in), out, sizeof(out));
        TEST_ASSERT_TRUE(d.error());
    }
    {
        ChunkDecoder d;
        const char* in = "123456789\r\n";   // 9 hex digits
        d.feed((const uint8_t*)in, strlen(in), out, sizeof(out));
        TEST_ASSERT_TRUE(d.error());
    }
    {
        ChunkDecoder d;
        const char* in = "3\r\nabcXY";   // missing CRLF after data
        d.feed((const uint8_t*)in, strlen(in), out, sizeof(out));
        TEST_ASSERT_TRUE(d.error());
    }
}
void test_chunk_decoder_truncated_is_neither_done_nor_error(void) {
    ChunkDecoder d;
    uint8_t out[16];
    const char* in = "5\r\nHel";
    const ChunkDecoder::Result r = d.feed((const uint8_t*)in, strlen(in), out, sizeof(out));
    TEST_ASSERT_FALSE(d.done());
    TEST_ASSERT_FALSE(d.error());
    TEST_ASSERT_EQUAL_UINT32(3, r.produced);
}

// ── Recents guard ────────────────────────────────────────────────────────────
void test_observed_track_cannot_replace_plex_reference(void) {
    using namespace recents;
    Entry ref, seen;
    TEST_ASSERT_TRUE(makeEntry(ref, 'A', 'X', "Example Album", "Example Artist", "plex:album:201"));
    TEST_ASSERT_TRUE(makeEntry(seen, 'F', 'U', "Example Album", "", "http://192.0.2.10:32400/library/parts/9/1/file.mp3"));
    Ring r;
    r.push(ref);
    r.push(seen);
    TEST_ASSERT_EQUAL_INT(1, r.count());
    TEST_ASSERT_EQUAL_CHAR('X', r.at(0).play);
    TEST_ASSERT_EQUAL_STRING("plex:album:201", r.at(0).uri);
    TEST_ASSERT_EQUAL_STRING("Example Artist", r.at(0).sub);
    TEST_ASSERT_TRUE(isPlexMediaUri(seen.uri));   // and the observer drops such a uri before this point
}

int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_sections_keep_only_music);
    RUN_TEST(test_artists_page);
    RUN_TEST(test_albums_page_sub_line);
    RUN_TEST(test_playlists_sub_line_and_total_falls_back_to_size);
    RUN_TEST(test_rows_cap_smaller_than_page);
    RUN_TEST(test_tracks_media_fields);
    RUN_TEST(test_part_file_path_is_never_loaded);
    RUN_TEST(test_tracks_cap_smaller_than_page);
    RUN_TEST(test_malformed_and_empty);
    RUN_TEST(test_utf8_truncation_never_cuts_a_sequence);
    RUN_TEST(test_long_title_is_truncated_on_a_boundary);
    RUN_TEST(test_percent_encode);
    RUN_TEST(test_path_builders);
    RUN_TEST(test_path_builders_reject_bad_keys_and_overflow);
    RUN_TEST(test_direct_url_without_and_with_token);
    RUN_TEST(test_transcode_url_for_opus_and_for_missing_part);
    RUN_TEST(test_direct_url_with_existing_query_uses_ampersand);
    RUN_TEST(test_url_overflow_returns_zero);
    RUN_TEST(test_art_url);
    RUN_TEST(test_needs_transcode_table);
    RUN_TEST(test_mime_for);
    RUN_TEST(test_fmt_duration);
    RUN_TEST(test_xml_escape);
    RUN_TEST(test_didl_shape_and_escaping);
    RUN_TEST(test_didl_length_cap_with_worst_case_escaping);
    RUN_TEST(test_didl_utf8_cut_at_boundary);
    RUN_TEST(test_parse_server_address_accepts);
    RUN_TEST(test_parse_server_address_rejects);
    RUN_TEST(test_classify_status);
    RUN_TEST(test_html_401_body_is_not_json);
    RUN_TEST(test_masked_len_text);
    RUN_TEST(test_redact_token);
    RUN_TEST(test_is_plex_media_uri);
    RUN_TEST(test_ref_round_trip);
    RUN_TEST(test_ref_rejections);
    RUN_TEST(test_chunk_decoder_whole_body);
    RUN_TEST(test_chunk_decoder_byte_at_a_time);
    RUN_TEST(test_chunk_decoder_small_output_buffer);
    RUN_TEST(test_chunk_decoder_hex_sizes_and_lf_only);
    RUN_TEST(test_chunk_decoder_stops_after_done);
    RUN_TEST(test_chunk_decoder_errors);
    RUN_TEST(test_chunk_decoder_truncated_is_neither_done_nor_error);
    RUN_TEST(test_observed_track_cannot_replace_plex_reference);
    return UNITY_END();
}
