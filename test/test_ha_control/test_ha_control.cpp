/**
 * Host tests for include/ha_control_logic.h
 *
 *     pio test -e native -f test_ha_control
 */
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <unity.h>
#include "ha_control_logic.h"

using namespace ha_ctl;

void setUp(void) {}
void tearDown(void) {}

static Cmd cmd(uint8_t kind, int32_t arg = 0, uint8_t slot = 0, uint32_t key = 0, uint32_t at = 0) {
    Cmd c;
    c.kind = kind;
    c.slot = slot;
    c.arg = arg;
    c.key = key;
    c.recv_ms = at;
    return c;
}

// ---------------------------------------------------------------------------
// Ring
// ---------------------------------------------------------------------------
void test_ring_fifo_order(void) {
    Ring r;
    TEST_ASSERT_EQUAL(DROP_NONE, r.push(cmd(CMD_PLAY)));
    TEST_ASSERT_EQUAL(DROP_NONE, r.push(cmd(CMD_NEXT)));
    TEST_ASSERT_EQUAL(DROP_NONE, r.push(cmd(CMD_PREVIOUS)));
    TEST_ASSERT_EQUAL_INT(3, r.size());
    Cmd c;
    char t[16];
    TEST_ASSERT_TRUE(r.pop(&c, t, sizeof(t)));
    TEST_ASSERT_EQUAL_UINT8(CMD_PLAY, c.kind);
    TEST_ASSERT_TRUE(r.pop(&c, t, sizeof(t)));
    TEST_ASSERT_EQUAL_UINT8(CMD_NEXT, c.kind);
    TEST_ASSERT_TRUE(r.pop(&c, t, sizeof(t)));
    TEST_ASSERT_EQUAL_UINT8(CMD_PREVIOUS, c.kind);
    TEST_ASSERT_FALSE(r.pop(&c, t, sizeof(t)));
}
void test_ring_volume_newest_wins_in_place(void) {
    Ring r;
    r.push(cmd(CMD_VOLUME, 10));
    r.push(cmd(CMD_NEXT));
    r.push(cmd(CMD_VOLUME, 55, 0, 0, 7));
    TEST_ASSERT_EQUAL_INT(2, r.size());
    Cmd c;
    r.pop(&c, nullptr, 0);
    TEST_ASSERT_EQUAL_UINT8(CMD_VOLUME, c.kind);
    TEST_ASSERT_EQUAL_INT32(55, c.arg);
    TEST_ASSERT_EQUAL_UINT32(7, c.recv_ms);
}
void test_ring_room_volume_coalesces_per_slot(void) {
    Ring r;
    r.push(cmd(CMD_ROOM_VOLUME, 10, 2));
    r.push(cmd(CMD_ROOM_VOLUME, 20, 3));
    r.push(cmd(CMD_ROOM_VOLUME, 30, 2));
    TEST_ASSERT_EQUAL_INT(2, r.size());
    Cmd c;
    r.pop(&c, nullptr, 0);
    TEST_ASSERT_EQUAL_UINT8(2, c.slot);
    TEST_ASSERT_EQUAL_INT32(30, c.arg);
    r.pop(&c, nullptr, 0);
    TEST_ASSERT_EQUAL_UINT8(3, c.slot);
    TEST_ASSERT_EQUAL_INT32(20, c.arg);
}
void test_ring_target_kinds_replace_same_kind(void) {
    Ring r;
    r.push(cmd(CMD_SPEAKER_SELECT, 1), "Kitchen", 7);
    r.push(cmd(CMD_FAVORITE, 2, 0, 0xAA));
    r.push(cmd(CMD_RECENT, 3, 0, 0xBB));
    r.push(cmd(CMD_SPEAKER_SELECT, 4), "Patio", 5);
    r.push(cmd(CMD_FAVORITE, 5, 0, 0xCC));
    r.push(cmd(CMD_RECENT, 6, 0, 0xDD));
    TEST_ASSERT_EQUAL_INT(3, r.size());
    Cmd c;
    char t[64];
    r.pop(&c, t, sizeof(t));
    TEST_ASSERT_EQUAL_INT32(4, c.arg);
    TEST_ASSERT_EQUAL_STRING("Patio", t);
    r.pop(&c, t, sizeof(t));
    TEST_ASSERT_EQUAL_INT32(5, c.arg);
    TEST_ASSERT_EQUAL_HEX32(0xCC, c.key);
    TEST_ASSERT_EQUAL_STRING("", t);
    r.pop(&c, t, sizeof(t));
    TEST_ASSERT_EQUAL_INT32(6, c.arg);
}
void test_ring_play_media_url_newest_wins(void) {
    Ring r;
    const char* a = "http://192.168.1.5:8123/a.mp3";
    const char* b = "https://example.org/b.mp3";
    TEST_ASSERT_EQUAL(DROP_NONE, r.push(cmd(CMD_PLAY_MEDIA), a, strlen(a)));
    TEST_ASSERT_EQUAL(DROP_NONE, r.push(cmd(CMD_PLAY_MEDIA), b, strlen(b)));
    TEST_ASSERT_EQUAL_INT(1, r.size());
    Cmd c;
    char t[HA_URL_MAX + 1];
    TEST_ASSERT_TRUE(r.pop(&c, t, sizeof(t)));
    TEST_ASSERT_EQUAL_STRING(b, t);
    // A short destination cuts, never overruns.
    r.push(cmd(CMD_PLAY_MEDIA), a, strlen(a));
    char small[8];
    r.pop(&c, small, sizeof(small));
    TEST_ASSERT_EQUAL_STRING("http://", small);
}
void test_ring_play_media_needs_url(void) {
    Ring r;
    TEST_ASSERT_EQUAL(DROP_BAD_ARG, r.push(cmd(CMD_PLAY_MEDIA), nullptr, 0));
    TEST_ASSERT_EQUAL(DROP_BAD_ARG, r.push(cmd(CMD_PLAY_MEDIA), "", 0));
    char big[HA_URL_MAX + 2];
    memset(big, 'a', sizeof(big));
    TEST_ASSERT_EQUAL(DROP_BAD_ARG, r.push(cmd(CMD_PLAY_MEDIA), big, HA_URL_MAX + 1));
    TEST_ASSERT_EQUAL(DROP_NONE, r.push(cmd(CMD_PLAY_MEDIA), big, HA_URL_MAX));
    TEST_ASSERT_EQUAL_UINT32(3, r.dropped(DROP_BAD_ARG));
}
void test_ring_identical_transport_pair_merged(void) {
    Ring r;
    r.push(cmd(CMD_PAUSE));
    r.push(cmd(CMD_PAUSE));
    TEST_ASSERT_EQUAL_INT(1, r.size());
    r.push(cmd(CMD_NEXT));
    r.push(cmd(CMD_PAUSE));   // not consecutive with the queued pause: queued
    TEST_ASSERT_EQUAL_INT(3, r.size());
    r.push(cmd(CMD_MUTE, 1));
    r.push(cmd(CMD_MUTE, 0));   // different arg: queued
    TEST_ASSERT_EQUAL_INT(5, r.size());
}
void test_ring_full_drops_with_reason(void) {
    Ring r;
    // Alternating kinds are never merged, so they fill the 8 slots.
    for (int i = 0; i < HA_CTL_SLOTS; i++)
        TEST_ASSERT_EQUAL(DROP_NONE, r.push(cmd(i % 2 ? CMD_NEXT : CMD_PREVIOUS)));
    TEST_ASSERT_EQUAL_INT(HA_CTL_SLOTS, r.size());
    TEST_ASSERT_EQUAL(DROP_RING_FULL, r.push(cmd(CMD_PLAY)));
    TEST_ASSERT_EQUAL_UINT32(1, r.dropped(DROP_RING_FULL));
    TEST_ASSERT_EQUAL_UINT8(DROP_RING_FULL, r.lastDrop());
    // No queued volume to replace, so a volume command is dropped too.
    TEST_ASSERT_EQUAL(DROP_RING_FULL, r.push(cmd(CMD_VOLUME, 5)));
    Cmd c;
    r.pop(&c, nullptr, 0);
    TEST_ASSERT_EQUAL(DROP_NONE, r.push(cmd(CMD_VOLUME, 5)));
    TEST_ASSERT_EQUAL_UINT32(2, r.totalDropped());
}
void test_ring_wraps_around(void) {
    Ring r;
    Cmd c;
    for (int round = 0; round < 40; round++) {
        TEST_ASSERT_EQUAL(DROP_NONE, r.push(cmd(round % 2 ? CMD_NEXT : CMD_PREVIOUS, round)));
        TEST_ASSERT_TRUE(r.pop(&c, nullptr, 0));
        TEST_ASSERT_EQUAL_INT32(round, c.arg);
    }
    TEST_ASSERT_EQUAL_INT(0, r.size());
}
void test_ring_rejects_bad_kind(void) {
    Ring r;
    TEST_ASSERT_EQUAL(DROP_BAD_ARG, r.push(cmd(CMD_NONE)));
    TEST_ASSERT_EQUAL(DROP_BAD_ARG, r.push(cmd(CMD_KIND_COUNT)));
    TEST_ASSERT_EQUAL(DROP_BAD_ARG, r.push(cmd(CMD_SPEAKER_SELECT), "x", HA_OPT_LEN + 1));
    TEST_ASSERT_EQUAL_INT(0, r.size());
}
void test_ring_drop_reason_counters(void) {
    Ring r;
    for (uint8_t d = 1; d < DROP_COUNT; d++) {
        r.noteDrop(d);
        r.noteDrop(d);
    }
    r.noteDrop(DROP_NONE);
    r.noteDrop(DROP_COUNT);
    for (uint8_t d = 1; d < DROP_COUNT; d++) TEST_ASSERT_EQUAL_UINT32(2, r.dropped(d));
    TEST_ASSERT_EQUAL_UINT32(2u * (DROP_COUNT - 1), r.totalDropped());
    TEST_ASSERT_EQUAL_STRING("panel_in_use", dropName(DROP_PANEL_IN_USE));
    TEST_ASSERT_EQUAL_STRING("stale", dropName(DROP_STALE));
    TEST_ASSERT_EQUAL_STRING("none", dropName(200));
    for (uint8_t d = 0; d < DROP_COUNT; d++) TEST_ASSERT_TRUE(strlen(dropName(d)) < 24);
}

// ---------------------------------------------------------------------------
// Token bucket
// ---------------------------------------------------------------------------
void test_bucket_burst_ten_then_empty(void) {
    TokenBucket b;
    b.reset(1000);
    for (int i = 0; i < 10; i++) TEST_ASSERT_TRUE(b.allow(1000));
    TEST_ASSERT_FALSE(b.allow(1000));
    TEST_ASSERT_FALSE(b.allow(1100));   // 0.5 token
    TEST_ASSERT_TRUE(b.allow(1200));    // 1 token after 200 ms (5 per second)
    TEST_ASSERT_FALSE(b.allow(1200));
}
void test_bucket_five_per_second_sustained(void) {
    TokenBucket b;
    b.reset(0);
    for (int i = 0; i < 10; i++) b.allow(0);
    int ok = 0;
    for (uint32_t t = 1; t <= 10000; t++)
        if (b.allow(t)) ok++;
    TEST_ASSERT_EQUAL_INT(50, ok);   // 10 s at 5 per second
}
void test_bucket_refill_capped_at_capacity(void) {
    TokenBucket b;
    b.reset(0);
    for (int i = 0; i < 10; i++) b.allow(0);
    TEST_ASSERT_FALSE(b.allow(0));
    TEST_ASSERT_TRUE(b.allow(3600000));   // an hour later: full, not more
    TEST_ASSERT_EQUAL_UINT32(9000, b.millitokens());
    int n = 1;
    while (b.allow(3600000)) n++;
    TEST_ASSERT_EQUAL_INT(10, n);
}
void test_bucket_millis_wrap(void) {
    TokenBucket b;
    b.reset(0xFFFFFFF0u);
    for (int i = 0; i < 10; i++) TEST_ASSERT_TRUE(b.allow(0xFFFFFFF0u));
    TEST_ASSERT_FALSE(b.allow(0xFFFFFFF0u));
    // 0xFFFFFFF0 -> 0x000000B0 is 0xC0 = 192 ms = 960 millitokens: not yet.
    TEST_ASSERT_FALSE(b.allow(0x000000B0u));
    // 8 more ms: 40 millitokens, total 1000 with the 960 already counted.
    TEST_ASSERT_TRUE(b.allow(0x000000B8u));
    TEST_ASSERT_FALSE(b.allow(0x000000B8u));
}

// ---------------------------------------------------------------------------
// URL validator
// ---------------------------------------------------------------------------
static bool url(const char* s) { return validateMediaUrl(s, strlen(s)); }
void test_url_accepts_lan_and_public(void) {
    TEST_ASSERT_TRUE(url("http://192.168.1.5:8123/a.mp3"));
    TEST_ASSERT_TRUE(url("https://example.org/path/a.mp3?token=abc#frag"));
    TEST_ASSERT_TRUE(url("HTTP://Example.ORG/a"));
    TEST_ASSERT_TRUE(url("http://nas.local:8000"));
    TEST_ASSERT_TRUE(url("http://10.0.0.2"));
    TEST_ASSERT_TRUE(url("http://[fd00::5]:8123/a.mp3"));
    TEST_ASSERT_TRUE(url("http://192.168.1.5?x=1"));
}
void test_url_rejects_other_schemes(void) {
    TEST_ASSERT_FALSE(url("file:///etc/passwd"));
    TEST_ASSERT_FALSE(url("ftp://192.168.1.5/a"));
    TEST_ASSERT_FALSE(url("rtsp://192.168.1.5/a"));
    TEST_ASSERT_FALSE(url("x-rincon-mp3radio://a/b"));
    TEST_ASSERT_FALSE(url("javascript:alert(1)"));
    TEST_ASSERT_FALSE(url("//192.168.1.5/a"));
    TEST_ASSERT_FALSE(url("192.168.1.5/a"));
    TEST_ASSERT_FALSE(url("http:/192.168.1.5/a"));
    TEST_ASSERT_FALSE(url("httpx://192.168.1.5/a"));
}
void test_url_rejects_bad_hosts(void) {
    TEST_ASSERT_FALSE(url("http://localhost/a"));
    TEST_ASSERT_FALSE(url("http://LOCALHOST:8123/a"));
    TEST_ASSERT_FALSE(url("http://localhost./a"));
    TEST_ASSERT_FALSE(url("http://127.0.0.1/a"));
    TEST_ASSERT_FALSE(url("http://127.1.2.3:80/a"));
    TEST_ASSERT_FALSE(url("http://0.0.0.0/a"));
    TEST_ASSERT_FALSE(url("http://169.254.10.1/a"));
    TEST_ASSERT_FALSE(url("http://[::1]/a"));
    TEST_ASSERT_FALSE(url("http://[::1]:8123/a"));
    TEST_ASSERT_FALSE(url("http://[::]/a"));
    TEST_ASSERT_FALSE(url("http:///a"));
    TEST_ASSERT_FALSE(url("http://"));
    TEST_ASSERT_FALSE(url("http://:8123/a"));
    TEST_ASSERT_FALSE(url("https://"));
    // 127 / 169.254 prefixes that are not those networks stay allowed.
    TEST_ASSERT_TRUE(url("http://12.7.0.1/a"));
    TEST_ASSERT_TRUE(url("http://169.253.1.1/a"));
}
void test_url_rejects_userinfo_and_odd_authority(void) {
    TEST_ASSERT_FALSE(url("http://a@b"));
    TEST_ASSERT_FALSE(url("http://user:pass@192.168.1.5/a"));
    TEST_ASSERT_FALSE(url("http://192.168.1.5@evil.example/a"));
    TEST_ASSERT_FALSE(url("http://192.168.1.5\\@evil/a"));
    TEST_ASSERT_FALSE(url("http://192.168.1.5:80a/x"));
    TEST_ASSERT_FALSE(url("http://192.168.1.5:/x"));
    TEST_ASSERT_FALSE(url("http://192.168.1.5:123456/x"));
    TEST_ASSERT_FALSE(url("http://host name/x"));
    TEST_ASSERT_FALSE(url("http://[fd00::5/x"));
    TEST_ASSERT_FALSE(url("http://[fd00::5]x/a"));
    // An @ after the authority is part of the path.
    TEST_ASSERT_TRUE(url("http://192.168.1.5/a@b"));
}
void test_url_rejects_control_characters(void) {
    TEST_ASSERT_FALSE(url("http://192.168.1.5/a\n"));
    TEST_ASSERT_FALSE(url("http://192.168.1.5/a\r\nHost: x"));
    TEST_ASSERT_FALSE(url("http://192.168.1.5/a\tb"));
    TEST_ASSERT_FALSE(url("http://192.168.1.5/a\x7f"));
    TEST_ASSERT_FALSE(url("http://192.168.1.5/a\x01"));
    const char with_nul[] = "http://192.168.1.5/a\0b";
    TEST_ASSERT_FALSE(validateMediaUrl(with_nul, sizeof(with_nul) - 1));
    // Bytes above 0x7F (UTF-8 in a path) are allowed.
    TEST_ASSERT_TRUE(url("http://192.168.1.5/caf\xC3\xA9.mp3"));
}
void test_url_length_limits(void) {
    char buf[HA_URL_MAX + 8];
    const char* prefix = "http://192.168.1.5/";
    size_t pl = strlen(prefix);
    memcpy(buf, prefix, pl);
    memset(buf + pl, 'a', sizeof(buf) - pl);
    TEST_ASSERT_TRUE(validateMediaUrl(buf, HA_URL_MAX));
    TEST_ASSERT_FALSE(validateMediaUrl(buf, HA_URL_MAX + 1));   // 513
    TEST_ASSERT_FALSE(validateMediaUrl(buf, 0));
    TEST_ASSERT_FALSE(validateMediaUrl(nullptr, 5));
    TEST_ASSERT_FALSE(validateMediaUrl("http://", 7));
}

// ---------------------------------------------------------------------------
// Float conversions
// ---------------------------------------------------------------------------
void test_volume_from_float(void) {
    int v = -1;
    TEST_ASSERT_TRUE(volumeFromFloat(0.0f, &v));
    TEST_ASSERT_EQUAL_INT(0, v);
    TEST_ASSERT_TRUE(volumeFromFloat(1.0f, &v));
    TEST_ASSERT_EQUAL_INT(100, v);
    TEST_ASSERT_TRUE(volumeFromFloat(0.005f, &v));
    TEST_ASSERT_EQUAL_INT(0, v);   // float 0.005 is just below 0.005: rounds to 0
    TEST_ASSERT_TRUE(volumeFromFloat(0.006f, &v));
    TEST_ASSERT_EQUAL_INT(1, v);
    TEST_ASSERT_TRUE(volumeFromFloat(0.35f, &v));
    TEST_ASSERT_EQUAL_INT(35, v);
    TEST_ASSERT_TRUE(volumeFromFloat(0.5f, &v));
    TEST_ASSERT_EQUAL_INT(50, v);
    TEST_ASSERT_TRUE(volumeFromFloat(1.2f, &v));
    TEST_ASSERT_EQUAL_INT(100, v);   // clamped
    TEST_ASSERT_TRUE(volumeFromFloat(-0.1f, &v));
    TEST_ASSERT_EQUAL_INT(0, v);     // clamped
    v = 77;
    TEST_ASSERT_FALSE(volumeFromFloat(NAN, &v));
    TEST_ASSERT_FALSE(volumeFromFloat(INFINITY, &v));
    TEST_ASSERT_FALSE(volumeFromFloat(-INFINITY, &v));
    TEST_ASSERT_EQUAL_INT(77, v);    // untouched on refusal
}
void test_number_from_float(void) {
    int v = -1;
    TEST_ASSERT_TRUE(numberFromFloat(0.0f, &v));
    TEST_ASSERT_EQUAL_INT(0, v);
    TEST_ASSERT_TRUE(numberFromFloat(100.0f, &v));
    TEST_ASSERT_EQUAL_INT(100, v);
    TEST_ASSERT_TRUE(numberFromFloat(42.4f, &v));
    TEST_ASSERT_EQUAL_INT(42, v);
    TEST_ASSERT_TRUE(numberFromFloat(42.5f, &v));
    TEST_ASSERT_EQUAL_INT(43, v);
    TEST_ASSERT_TRUE(numberFromFloat(0.005f, &v));
    TEST_ASSERT_EQUAL_INT(0, v);
    v = 9;
    TEST_ASSERT_FALSE(numberFromFloat(100.5f, &v));   // refused, not clamped
    TEST_ASSERT_FALSE(numberFromFloat(101.0f, &v));
    TEST_ASSERT_FALSE(numberFromFloat(-0.1f, &v));
    TEST_ASSERT_FALSE(numberFromFloat(-1.5f, &v));
    TEST_ASSERT_FALSE(numberFromFloat(NAN, &v));
    TEST_ASSERT_FALSE(numberFromFloat(INFINITY, &v));
    TEST_ASSERT_FALSE(numberFromFloat(-INFINITY, &v));
    TEST_ASSERT_EQUAL_INT(9, v);
}

// ---------------------------------------------------------------------------
// Option builder
// ---------------------------------------------------------------------------
void test_options_basic_and_refs(void) {
    OptionList l;
    const char* n[] = {"Kitchen", "Living Room", "Patio"};
    const uint32_t r[] = {5, 6, 7};
    buildOptions(&l, n, r, 3);
    TEST_ASSERT_EQUAL_UINT8(3, l.count);
    TEST_ASSERT_FALSE(l.placeholder);
    TEST_ASSERT_EQUAL_STRING("Living Room", l.text[1]);
    TEST_ASSERT_EQUAL_UINT32(6, l.ref[1]);
    TEST_ASSERT_EQUAL_INT16(2, l.src[2]);
    TEST_ASSERT_EQUAL_UINT16(0, l.omitted);
}
void test_options_empty_gives_none_placeholder(void) {
    OptionList l;
    buildOptions(&l, nullptr, nullptr, 0);
    TEST_ASSERT_EQUAL_UINT8(1, l.count);
    TEST_ASSERT_TRUE(l.placeholder);
    TEST_ASSERT_EQUAL_STRING("None", l.text[0]);
    TEST_ASSERT_EQUAL_INT16(-1, l.src[0]);
    const char* blanks[] = {"", nullptr, ""};
    buildOptions(&l, blanks, nullptr, 3);
    TEST_ASSERT_TRUE(l.placeholder);
    TEST_ASSERT_EQUAL_UINT16(0, l.omitted);
}
void test_options_skip_empty_names_keep_source_index(void) {
    OptionList l;
    const char* n[] = {"A", "", "C"};
    buildOptions(&l, n, nullptr, 3);
    TEST_ASSERT_EQUAL_UINT8(2, l.count);
    TEST_ASSERT_EQUAL_INT16(0, l.src[0]);
    TEST_ASSERT_EQUAL_INT16(2, l.src[1]);
}
void test_options_duplicates_get_suffix(void) {
    OptionList l;
    const char* n[] = {"Kitchen", "Kitchen", "Kitchen", "Kitchen (2)"};
    buildOptions(&l, n, nullptr, 4);
    TEST_ASSERT_EQUAL_UINT8(4, l.count);
    TEST_ASSERT_EQUAL_STRING("Kitchen", l.text[0]);
    TEST_ASSERT_EQUAL_STRING("Kitchen (2)", l.text[1]);
    TEST_ASSERT_EQUAL_STRING("Kitchen (3)", l.text[2]);
    // The literal "Kitchen (2)" collides with the generated one and moves on.
    TEST_ASSERT_EQUAL_STRING("Kitchen (2) (2)", l.text[3]);
}
void test_options_ten_duplicates_two_digit_suffix(void) {
    OptionList l;
    const char* n[12];
    for (int i = 0; i < 12; i++) n[i] = "Room";
    buildOptions(&l, n, nullptr, 12);
    TEST_ASSERT_EQUAL_STRING("Room (9)", l.text[8]);
    TEST_ASSERT_EQUAL_STRING("Room (10)", l.text[9]);
    TEST_ASSERT_EQUAL_STRING("Room (12)", l.text[11]);
}
void test_options_cut_at_40_bytes_on_utf8_boundary(void) {
    OptionList l;
    char longname[100];
    memset(longname, 'x', sizeof(longname));
    longname[99] = 0;
    // 39 ASCII bytes then a two-byte letter straddling byte 40.
    char straddle[64];
    memset(straddle, 'a', 39);
    straddle[39] = (char)0xC3;
    straddle[40] = (char)0xA9;
    straddle[41] = 0;
    const char* n[] = {longname, straddle};
    buildOptions(&l, n, nullptr, 2);
    TEST_ASSERT_EQUAL_UINT32(40, strlen(l.text[0]));
    TEST_ASSERT_EQUAL_UINT32(39, strlen(l.text[1]));
    TEST_ASSERT_EQUAL_HEX8('a', l.text[1][38]);
}
void test_options_duplicate_of_long_name_stays_within_40(void) {
    OptionList l;
    char longname[60];
    memset(longname, 'q', sizeof(longname));
    longname[59] = 0;
    const char* n[] = {longname, longname};
    buildOptions(&l, n, nullptr, 2);
    TEST_ASSERT_EQUAL_UINT32(40, strlen(l.text[0]));
    TEST_ASSERT_EQUAL_UINT32(40, strlen(l.text[1]));
    TEST_ASSERT_EQUAL_STRING(" (2)", l.text[1] + 36);
    TEST_ASSERT_TRUE(strcmp(l.text[0], l.text[1]) != 0);
}
void test_options_cap_at_24_entries(void) {
    OptionList l;
    char names[30][8];
    const char* p[30];
    for (int i = 0; i < 30; i++) {
        snprintf(names[i], sizeof(names[i]), "R%d", i);
        p[i] = names[i];
    }
    buildOptions(&l, p, nullptr, 30);
    TEST_ASSERT_EQUAL_UINT8(HA_OPT_MAX, l.count);
    TEST_ASSERT_EQUAL_UINT16(6, l.omitted);
    TEST_ASSERT_EQUAL_STRING("R23", l.text[23]);
}
void test_options_cap_at_byte_budget(void) {
    OptionList l;
    char names[24][41];
    const char* p[24];
    for (int i = 0; i < 24; i++) {
        memset(names[i], 'a' + (i % 26), 40);
        names[i][40] = 0;
        p[i] = names[i];
    }
    buildOptions(&l, p, nullptr, 24);
    // Each 40-byte option counts 42: 22 fit in 960 (924), the 23rd would make 966.
    TEST_ASSERT_EQUAL_UINT8(22, l.count);
    TEST_ASSERT_EQUAL_UINT16(2, l.omitted);
    TEST_ASSERT_TRUE(22 * 42 <= HA_OPT_BYTES_MAX);
    TEST_ASSERT_TRUE(23 * 42 > HA_OPT_BYTES_MAX);
}
void test_options_hash_changes_with_content(void) {
    OptionList a, b;
    const char* n1[] = {"A", "B"};
    const char* n2[] = {"A", "C"};
    const char* n3[] = {"AB"};
    buildOptions(&a, n1, nullptr, 2);
    buildOptions(&b, n1, nullptr, 2);
    TEST_ASSERT_EQUAL_HEX32(optionsHash(a), optionsHash(b));
    buildOptions(&b, n2, nullptr, 2);
    TEST_ASSERT_TRUE(optionsHash(a) != optionsHash(b));
    buildOptions(&b, n3, nullptr, 1);
    TEST_ASSERT_TRUE(optionsHash(a) != optionsHash(b));
}

// ---------------------------------------------------------------------------
// Media state, actions, connection state
// ---------------------------------------------------------------------------
void test_media_state_mapping(void) {
    MediaTracker m;
    TEST_ASSERT_EQUAL_UINT8(MP_PLAYING, m.update(false, TR_PLAYING));
    TEST_ASSERT_EQUAL_UINT8(MP_PLAYING, m.update(false, TR_TRANSITIONING));   // keeps last
    TEST_ASSERT_EQUAL_UINT8(MP_PAUSED, m.update(false, TR_PAUSED));
    TEST_ASSERT_EQUAL_UINT8(MP_PAUSED, m.update(false, TR_TRANSITIONING));
    TEST_ASSERT_EQUAL_UINT8(MP_IDLE, m.update(false, TR_STOPPED));
    TEST_ASSERT_EQUAL_UINT8(MP_IDLE, m.update(false, TR_NO_MEDIA));
    TEST_ASSERT_EQUAL_UINT8(MP_IDLE, m.update(false, TR_UNKNOWN));
    TEST_ASSERT_EQUAL_UINT8(MP_IDLE, m.update(false, TR_TRANSITIONING));
    m.update(false, TR_PLAYING);
    TEST_ASSERT_EQUAL_UINT8(MP_OFF, m.update(true, TR_PLAYING));   // link down wins
    TEST_ASSERT_EQUAL_UINT8(MP_OFF, m.update(true, TR_TRANSITIONING));
    TEST_ASSERT_EQUAL_UINT8(MP_PLAYING, m.update(false, TR_TRANSITIONING));  // last steady kept
    TEST_ASSERT_EQUAL_UINT8(MP_IDLE, m.update(false, 99));
}
void test_media_state_values_match_esphome(void) {
    TEST_ASSERT_EQUAL_UINT8(0, MP_NONE);
    TEST_ASSERT_EQUAL_UINT8(1, MP_IDLE);
    TEST_ASSERT_EQUAL_UINT8(2, MP_PLAYING);
    TEST_ASSERT_EQUAL_UINT8(3, MP_PAUSED);
    TEST_ASSERT_EQUAL_UINT8(5, MP_OFF);
}
void test_media_player_action_table(void) {
    TEST_ASSERT_EQUAL_UINT8(ACT_PLAY, mediaPlayerAction(MPC_PLAY, false));
    TEST_ASSERT_EQUAL_UINT8(ACT_NOOP, mediaPlayerAction(MPC_PLAY, true));
    TEST_ASSERT_EQUAL_UINT8(ACT_PAUSE, mediaPlayerAction(MPC_PAUSE, true));
    TEST_ASSERT_EQUAL_UINT8(ACT_NOOP, mediaPlayerAction(MPC_PAUSE, false));
    TEST_ASSERT_EQUAL_UINT8(ACT_PAUSE, mediaPlayerAction(MPC_STOP, true));   // no stop on the panel
    TEST_ASSERT_EQUAL_UINT8(ACT_NOOP, mediaPlayerAction(MPC_STOP, false));
    TEST_ASSERT_EQUAL_UINT8(ACT_PAUSE, mediaPlayerAction(MPC_TOGGLE, true));
    TEST_ASSERT_EQUAL_UINT8(ACT_PLAY, mediaPlayerAction(MPC_TOGGLE, false));
    TEST_ASSERT_EQUAL_UINT8(ACT_MUTE, mediaPlayerAction(MPC_MUTE, false));
    TEST_ASSERT_EQUAL_UINT8(ACT_UNMUTE, mediaPlayerAction(MPC_UNMUTE, true));
    TEST_ASSERT_EQUAL_UINT8(ACT_VOLUME_UP, mediaPlayerAction(MPC_VOLUME_UP, false));
    TEST_ASSERT_EQUAL_UINT8(ACT_VOLUME_DOWN, mediaPlayerAction(MPC_VOLUME_DOWN, true));
    const uint32_t refused[] = {MPC_ENQUEUE,   MPC_REPEAT_ONE, MPC_REPEAT_OFF, MPC_CLEAR_PLAYLIST,
                                MPC_TURN_ON,   MPC_TURN_OFF,   14,             1000};
    for (uint32_t c : refused) {
        TEST_ASSERT_EQUAL_UINT8(ACT_REFUSE, mediaPlayerAction(c, false));
        TEST_ASSERT_EQUAL_UINT8(ACT_REFUSE, mediaPlayerAction(c, true));
    }
}
static LinkInputs link(uint8_t reason, uint32_t errors = 0, uint32_t ok = 0, uint32_t fail = 0,
                       bool sup = false) {
    LinkInputs l;
    l.reason = reason;
    l.error_count = errors;
    l.last_ok_ms = ok;
    l.last_fail_ms = fail;
    l.supervisor_recovering = sup;
    return l;
}
void test_connection_state_table(void) {
    TEST_ASSERT_EQUAL_UINT8(CS_OK, connectionState(link(LR_OK)));
    TEST_ASSERT_EQUAL_UINT8(CS_RECONNECTING, connectionState(link(LR_WIFI_DOWN)));
    TEST_ASSERT_EQUAL_UINT8(CS_LOST, connectionState(link(LR_SPEAKER_SILENT)));
    TEST_ASSERT_EQUAL_UINT8(CS_LOST, connectionState(link(LR_NO_SPEAKER)));
    TEST_ASSERT_EQUAL_UINT8(CS_RECONNECTING, connectionState(link(LR_OK, 0, 0, 0, true)));
    TEST_ASSERT_EQUAL_UINT8(CS_RECONNECTING, connectionState(link(LR_SPEAKER_SILENT, 0, 0, 0, true)));
    TEST_ASSERT_EQUAL_UINT8(CS_SLOW, connectionState(link(LR_OK, 3)));
    TEST_ASSERT_EQUAL_UINT8(CS_SLOW, connectionState(link(LR_OK, 0, 1000, 2000)));   // fail newer
    TEST_ASSERT_EQUAL_UINT8(CS_OK, connectionState(link(LR_OK, 0, 2000, 1000)));     // ok newer
    TEST_ASSERT_EQUAL_UINT8(CS_OK, connectionState(link(LR_OK, 0, 5000, 0)));        // never failed
    // Wrap: fail at 5 ms after wrap, ok just before it.
    TEST_ASSERT_EQUAL_UINT8(CS_SLOW, connectionState(link(LR_OK, 0, 0xFFFFFFF0u, 5)));
    TEST_ASSERT_EQUAL_UINT8(CS_OK, connectionState(link(LR_OK, 0, 5, 0xFFFFFFF0u)));
    // Age of the last success is not a signal.
    TEST_ASSERT_EQUAL_UINT8(CS_OK, connectionState(link(LR_OK, 0, 1, 0)));
    TEST_ASSERT_EQUAL_STRING("OK", connectionName(CS_OK));
    TEST_ASSERT_EQUAL_STRING("Slow", connectionName(CS_SLOW));
    TEST_ASSERT_EQUAL_STRING("Reconnecting", connectionName(CS_RECONNECTING));
    TEST_ASSERT_EQUAL_STRING("Lost", connectionName(CS_LOST));
    TEST_ASSERT_EQUAL_STRING("OK", connectionName(77));
}

// ---------------------------------------------------------------------------
// Panel guard, stale rule
// ---------------------------------------------------------------------------
void test_panel_in_use_window(void) {
    TEST_ASSERT_TRUE(panelInUse(0));
    TEST_ASSERT_TRUE(panelInUse(HA_PANEL_GUARD_MS - 1));
    TEST_ASSERT_FALSE(panelInUse(HA_PANEL_GUARD_MS));
    TEST_ASSERT_FALSE(panelInUse(60000));
}
void test_stale_rule(void) {
    TEST_ASSERT_FALSE(isStale(1000, 1000));
    TEST_ASSERT_FALSE(isStale(1000, 1000 + HA_CMD_STALE_MS));
    TEST_ASSERT_TRUE(isStale(1000, 1000 + HA_CMD_STALE_MS + 1));
    // Across the millis() wrap.
    TEST_ASSERT_FALSE(isStale(0xFFFFFF00u, 0x00000010u));
    TEST_ASSERT_TRUE(isStale(0xFFFFFF00u, 0x00000010u + HA_CMD_STALE_MS));
}

// ---------------------------------------------------------------------------
// Relist debounce
// ---------------------------------------------------------------------------
void test_relist_unchanged_never_fires(void) {
    RelistDebounce d;
    d.setSent(111, false);
    for (uint32_t t = 0; t < 600000; t += 1000) TEST_ASSERT_FALSE(d.update(111, t));
}
void test_relist_needs_five_stable_seconds(void) {
    RelistDebounce d;
    d.setSent(1, false);
    TEST_ASSERT_FALSE(d.update(2, 1000));   // first sighting
    TEST_ASSERT_FALSE(d.update(2, 1000 + HA_RELIST_STABLE_MS - 1));
    TEST_ASSERT_TRUE(d.update(2, 1000 + HA_RELIST_STABLE_MS));
}
void test_relist_flapping_restarts_timer(void) {
    RelistDebounce d;
    d.setSent(1, false);
    TEST_ASSERT_FALSE(d.update(2, 0));
    TEST_ASSERT_FALSE(d.update(3, 4000));   // changed again: timer restarts
    TEST_ASSERT_FALSE(d.update(3, 8000));
    TEST_ASSERT_TRUE(d.update(3, 9000));
}
void test_relist_reverting_cancels(void) {
    RelistDebounce d;
    d.setSent(1, false);
    TEST_ASSERT_FALSE(d.update(2, 0));
    TEST_ASSERT_FALSE(d.update(1, 3000));   // back to what was sent
    TEST_ASSERT_FALSE(d.update(2, 4000));   // new episode
    TEST_ASSERT_FALSE(d.update(2, 8999));
    TEST_ASSERT_TRUE(d.update(2, 9000));
}
void test_relist_spacing_of_sixty_seconds(void) {
    RelistDebounce d;
    d.setSent(1, false);
    d.update(2, 0);
    TEST_ASSERT_TRUE(d.update(2, 5000));          // first relist
    d.setSent(2, false);                          // client re-listed
    d.update(3, 10000);
    TEST_ASSERT_FALSE(d.update(3, 20000));        // stable, but only 15 s since the last
    TEST_ASSERT_FALSE(d.update(3, 64999));
    TEST_ASSERT_TRUE(d.update(3, 65000));         // 60 s after 5000
}
void test_relist_placeholder_exempt_from_spacing(void) {
    RelistDebounce d;
    d.setSent(1, false);
    d.update(2, 0);
    TEST_ASSERT_TRUE(d.update(2, 5000));
    d.setSent(2, true);                           // list was empty ("None")
    d.update(3, 6000);
    TEST_ASSERT_TRUE(d.update(3, 11000));         // only 6 s after the last: allowed
    d.setSent(3, false);
    d.update(4, 12000);
    TEST_ASSERT_FALSE(d.update(4, 17000));        // not exempt any more
}
void test_relist_wrap_safe(void) {
    RelistDebounce d;
    d.setSent(1, false);
    TEST_ASSERT_FALSE(d.update(2, 0xFFFFFFF0u));
    TEST_ASSERT_FALSE(d.update(2, 0xFFFFFFF0u + 4000u));
    TEST_ASSERT_TRUE(d.update(2, 0xFFFFFFF0u + 5000u));   // wraps past zero
    d.setSent(2, false);
    d.update(3, 0xFFFFFFF0u + 6000u);
    TEST_ASSERT_FALSE(d.update(3, 0xFFFFFFF0u + 20000u));
    TEST_ASSERT_TRUE(d.update(3, 0xFFFFFFF0u + 65000u));
}
void test_relist_reset_forgets_spacing(void) {
    RelistDebounce d;
    d.setSent(1, false);
    d.update(2, 0);
    d.update(2, 5000);
    d.reset();
    d.setSent(2, false);
    d.update(3, 6000);
    TEST_ASSERT_TRUE(d.update(3, 11000));
}

// ---------------------------------------------------------------------------
// Constants named by the design
// ---------------------------------------------------------------------------
void test_config_constants(void) {
    TEST_ASSERT_EQUAL_INT(8192, HA_TASK_STACK_BYTES);
    TEST_ASSERT_EQUAL_INT(8, HA_CTL_SLOTS);
    TEST_ASSERT_EQUAL_INT(512, HA_URL_MAX);
    TEST_ASSERT_EQUAL_INT(24, HA_OPT_MAX);
    TEST_ASSERT_EQUAL_INT(1500, HA_PANEL_GUARD_MS);
    TEST_ASSERT_EQUAL_INT(3000, HA_CMD_STALE_MS);
    TEST_ASSERT_EQUAL_INT(250, HA_FAST_PUSH_MS);
    TEST_ASSERT_EQUAL_INT(3000, HA_FAST_WINDOW_MS);
    TEST_ASSERT_EQUAL_INT(10000, HA_BUCKET_CAPACITY_MT);
    TEST_ASSERT_EQUAL_INT(5, HA_BUCKET_REFILL_MT_PER_MS);
    TEST_ASSERT_EQUAL_INT(2000, HA_HANDSHAKE_SPACING_MS);
    TEST_ASSERT_EQUAL_INT(5, HA_HANDSHAKE_FAIL_MAX);
    TEST_ASSERT_EQUAL_INT(60000, HA_HANDSHAKE_FAIL_WINDOW_MS);
    TEST_ASSERT_EQUAL_INT(60000, HA_HANDSHAKE_LOCKOUT_MS);
    TEST_ASSERT_EQUAL_INT(5000, HA_RELIST_STABLE_MS);
    TEST_ASSERT_EQUAL_INT(60000, HA_RELIST_SPACING_MS);
}

int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_ring_fifo_order);
    RUN_TEST(test_ring_volume_newest_wins_in_place);
    RUN_TEST(test_ring_room_volume_coalesces_per_slot);
    RUN_TEST(test_ring_target_kinds_replace_same_kind);
    RUN_TEST(test_ring_play_media_url_newest_wins);
    RUN_TEST(test_ring_play_media_needs_url);
    RUN_TEST(test_ring_identical_transport_pair_merged);
    RUN_TEST(test_ring_full_drops_with_reason);
    RUN_TEST(test_ring_wraps_around);
    RUN_TEST(test_ring_rejects_bad_kind);
    RUN_TEST(test_ring_drop_reason_counters);
    RUN_TEST(test_bucket_burst_ten_then_empty);
    RUN_TEST(test_bucket_five_per_second_sustained);
    RUN_TEST(test_bucket_refill_capped_at_capacity);
    RUN_TEST(test_bucket_millis_wrap);
    RUN_TEST(test_url_accepts_lan_and_public);
    RUN_TEST(test_url_rejects_other_schemes);
    RUN_TEST(test_url_rejects_bad_hosts);
    RUN_TEST(test_url_rejects_userinfo_and_odd_authority);
    RUN_TEST(test_url_rejects_control_characters);
    RUN_TEST(test_url_length_limits);
    RUN_TEST(test_volume_from_float);
    RUN_TEST(test_number_from_float);
    RUN_TEST(test_options_basic_and_refs);
    RUN_TEST(test_options_empty_gives_none_placeholder);
    RUN_TEST(test_options_skip_empty_names_keep_source_index);
    RUN_TEST(test_options_duplicates_get_suffix);
    RUN_TEST(test_options_ten_duplicates_two_digit_suffix);
    RUN_TEST(test_options_cut_at_40_bytes_on_utf8_boundary);
    RUN_TEST(test_options_duplicate_of_long_name_stays_within_40);
    RUN_TEST(test_options_cap_at_24_entries);
    RUN_TEST(test_options_cap_at_byte_budget);
    RUN_TEST(test_options_hash_changes_with_content);
    RUN_TEST(test_media_state_mapping);
    RUN_TEST(test_media_state_values_match_esphome);
    RUN_TEST(test_media_player_action_table);
    RUN_TEST(test_connection_state_table);
    RUN_TEST(test_panel_in_use_window);
    RUN_TEST(test_stale_rule);
    RUN_TEST(test_relist_unchanged_never_fires);
    RUN_TEST(test_relist_needs_five_stable_seconds);
    RUN_TEST(test_relist_flapping_restarts_timer);
    RUN_TEST(test_relist_reverting_cancels);
    RUN_TEST(test_relist_spacing_of_sixty_seconds);
    RUN_TEST(test_relist_placeholder_exempt_from_spacing);
    RUN_TEST(test_relist_wrap_safe);
    RUN_TEST(test_relist_reset_forgets_spacing);
    RUN_TEST(test_config_constants);
    return UNITY_END();
}
