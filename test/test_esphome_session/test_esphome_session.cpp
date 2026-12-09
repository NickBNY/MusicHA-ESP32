/**
 * Host tests for include/esphome_entities.h and include/esphome_session.h
 *
 *     pio test -e native
 *
 * Expected message bytes were produced by aioesphomeapi's own protobuf
 * classes (api_pb2, SerializeToString) and framed by hand, so a passing test
 * means the panel writes what Home Assistant's client library reads.
 */

#include <unity.h>
#include <string.h>
#include "esphome_session.h"
#include "golden.h"
using namespace esphome;

// ---------------------------------------------------------------------------
// Fake sink: records bytes, can defer or take a few bytes at a time.
// ---------------------------------------------------------------------------

struct FakeSink {
    uint8_t buf[16384];
    size_t len;
    int mode;       // 0 take all, 1 defer, 2 take at most `step`, 3 broken
    size_t step;
    int calls;
};

static int sinkFn(void* ctx, const uint8_t* d, size_t n) {
    FakeSink* s = (FakeSink*)ctx;
    s->calls++;
    if (s->mode == 1) return 0;
    if (s->mode == 3) return -1;
    TEST_ASSERT_TRUE_MESSAGE(n <= HA_TX_CHUNK_BYTES, "chunk larger than one segment");
    size_t take = n;
    if (s->mode == 2 && take > s->step) take = s->step;
    TEST_ASSERT_TRUE(s->len + take <= sizeof(s->buf));
    memcpy(s->buf + s->len, d, take);
    s->len += take;
    return (int)take;
}

static FakeSink g_sink;
static Sink sink() { return Sink{sinkFn, &g_sink}; }

struct Frame {
    uint32_t type;
    size_t len;
    uint8_t payload[512];
};
static Frame g_frames[80];
static int g_nframes;

// Splits everything the sink received into frames, then clears the sink.
static int collect() {
    FrameParser p;
    g_nframes = 0;
    for (size_t i = 0; i < g_sink.len; i++) {
        FrameParser::Status s = p.push(g_sink.buf[i]);
        TEST_ASSERT_TRUE(s == FrameParser::NEED_MORE || s == FrameParser::FRAME);
        if (s == FrameParser::FRAME) {
            if (g_nframes >= 80) {  // counted, not stored
                g_nframes++;
                continue;
            }
            Frame& f = g_frames[g_nframes++];
            f.type = p.type();
            f.len = p.length();
            TEST_ASSERT_TRUE(f.len <= sizeof(f.payload));
            memcpy(f.payload, p.payload(), f.len);
        }
    }
    g_sink.len = 0;
    return g_nframes;
}

static const DeviceIdentity kId = {
    "sonosesp-ddeeff", "SonosESP Panel", "AA:BB:CC:DD:EE:FF", "2.4.0", "Jan  1 2026 00:00:00",
    "JC4880P443C 4in (ESP32-P4 v1.0)", "SonosESP", "OpenSurface.SonosESP", "2.4.0",
};

static HaSnapshot g_snap;
static Session g_s;

static void fillSnapshot(HaSnapshot& s) {
    s.clear();
    copyText(s.now_playing, sizeof(s.now_playing), "Artist - Title");
    s.playing = true;
    copyText(s.speaker, sizeof(s.speaker), "Kitchen");
    s.volume = 42;
    s.wifi_rssi = -60;
    s.uptime_s = 1000;
    s.heap_free = 100 * 1024;
    s.dma_free = 60 * 1024;
    for (int i = 0; i < kStackCount; i++) s.stack[i] = 1000 + i;
    copyText(s.reset_reason, sizeof(s.reset_reason), "power-on");
    copyText(s.reboot_history, sizeof(s.reboot_history), "power-on 0");
    s.speaker_count = 3;
    for (int i = 0; i < E_COUNT; i++) s.setValid(i, true);
    s.setValid(E_SYNC_DAILY_AGE, false);
}

static void send(const uint8_t* d, size_t n, uint32_t now = 0) { g_s.feed(d, n, sink(), now); }

static void sendMsg(uint32_t type, const uint8_t* payload = nullptr, size_t n = 0,
                    uint32_t now = 0) {
    uint8_t buf[64];
    size_t sz = writeFrame(buf, sizeof(buf), type, payload, n);
    TEST_ASSERT_TRUE(sz > 0);
    send(buf, sz, now);
}

static const uint8_t kHelloReq[] = {0x00, 0x13, 0x01, 0x0A, 0x0D, 0x61, 0x69, 0x6F,
                                    0x65, 0x73, 0x70, 0x68, 0x6F, 0x6D, 0x65, 0x61,
                                    0x70, 0x69, 0x10, 0x01, 0x18, 0x0A};

void setUp(void) {
    memset(&g_sink, 0, sizeof(g_sink));
    fillSnapshot(g_snap);
    g_s.begin(false, kId);
    g_s.setSnapshot(&g_snap);
}
void tearDown(void) {}

// ---------------------------------------------------------------------------
// Entity table
// ---------------------------------------------------------------------------

// Ids a plaintext session lists, in order (the first 6, then source and
// connection state, which were appended later).
static int listedIds(bool debug, int* ids) {
    int n = 0;
    for (int id = 0; id < E_COUNT; id++)
        if (listed(id, Flags{debug, false, false})) ids[n++] = id;
    return n;
}
void test_entity_counts(void) {
    TEST_ASSERT_EQUAL_INT(8, entityCount(false));
    TEST_ASSERT_EQUAL_INT(46, entityCount(true));
    TEST_ASSERT_EQUAL_INT(72, (int)E_COUNT);
    // Control: 26 more with restart (1 media player, 3 selects, 9 numbers, 8 room names, 5 buttons), 25 without.
    int with = 0, without = 0;
    for (int id = 0; id < E_COUNT; id++) {
        with += listed(id, Flags{false, true, true});
        without += listed(id, Flags{false, true, false});
    }
    TEST_ASSERT_EQUAL_INT(8 + 26, with);
    TEST_ASSERT_EQUAL_INT(8 + 25, without);
    TEST_ASSERT_TRUE(listed(E_SONOS, Flags{false, true, false}));
    TEST_ASSERT_FALSE(listed(E_SONOS, Flags{true, false, true}));
    TEST_ASSERT_FALSE(listed(E_RESTART, Flags{true, true, false}));
    TEST_ASSERT_FALSE(listed(E_HA_CMD_DROPPED, Flags{false, true, true}));
    TEST_ASSERT_TRUE(listed(E_HA_CMD_DROPPED, Flags{true, false, false}));
    TEST_ASSERT_FALSE(listed(-1, Flags{true, true, true}));
    TEST_ASSERT_FALSE(listed(E_COUNT, Flags{true, true, true}));
}

void test_entity_keys_unique_and_fnv1(void) {
    for (int i = 0; i < E_COUNT; i++) {
        TEST_ASSERT_EQUAL_HEX32(fnv1(kEntities[i].object_id), entityKey(i));
        for (int j = i + 1; j < E_COUNT; j++) {
            TEST_ASSERT_TRUE(entityKey(i) != entityKey(j));
            TEST_ASSERT_TRUE(strcmp(kEntities[i].object_id, kEntities[j].object_id) != 0);
        }
    }
}

// The keys published in the design note, so a renamed id is caught here.
void test_entity_keys_match_design(void) {
    TEST_ASSERT_EQUAL_HEX32(0xF1142A44, entityKey(E_NOW_PLAYING));
    TEST_ASSERT_EQUAL_HEX32(0x6E6F9C21, entityKey(E_PLAYING));
    TEST_ASSERT_EQUAL_HEX32(0xA3DA01BC, entityKey(E_SPEAKER));
    TEST_ASSERT_EQUAL_HEX32(0x8FFEBE43, entityKey(E_VOLUME));
    TEST_ASSERT_EQUAL_HEX32(0x3800D7CC, entityKey(E_WIFI_RSSI));
    TEST_ASSERT_EQUAL_HEX32(0x4EEE9F69, entityKey(E_UPTIME));
    TEST_ASSERT_EQUAL_HEX32(0x86134E68, entityKey(E_HEAP_FREE));
    TEST_ASSERT_EQUAL_HEX32(0x018BC57A, entityKey(E_STACK_LYRICS));
    TEST_ASSERT_EQUAL_HEX32(0x4A8ECB93, entityKey(E_REBOOT_HISTORY));
    TEST_ASSERT_EQUAL_HEX32(0x2A82613A, entityKey(E_HA_TX_DEFERRALS));
    TEST_ASSERT_EQUAL_HEX32(0xDF43F5C6, entityKey(E_SYNC_DAILY_AGE));
    TEST_ASSERT_EQUAL_HEX32(0x006F984A, entityKey(E_COREDUMP_PRESENT));
    TEST_ASSERT_EQUAL_HEX32(0xE4D6EA5D, entityKey(E_SUPERVISOR_STATE));
    TEST_ASSERT_EQUAL_HEX32(0xD9E01E23, entityKey(E_SUPERVISOR_ACTIONS));
}

void test_entity_categories(void) {
    for (int i = 0; i <= E_PSRAM_MIN; i++) {
        bool primary = i == E_NOW_PLAYING || i == E_PLAYING || i == E_SPEAKER || i == E_VOLUME;
        TEST_ASSERT_EQUAL_UINT8(primary ? CAT_NONE : CAT_DIAGNOSTIC, kEntities[i].category);
    }
}

void test_copy_text_bounded_utf8(void) {
    char small[4];
    copyText(small, sizeof(small), "ab\xC3\xA9");
    TEST_ASSERT_EQUAL_STRING("ab", small);
    copyText(small, sizeof(small), nullptr);
    TEST_ASSERT_EQUAL_STRING("", small);
}

void test_value_of_rounds_memory_to_kb(void) {
    g_snap.heap_free = 10 * 1024 + 511;
    TEST_ASSERT_EQUAL_FLOAT(10.0f, valueOf(g_snap, E_HEAP_FREE).num);
    g_snap.heap_free = 10 * 1024 + 512;
    TEST_ASSERT_EQUAL_FLOAT(11.0f, valueOf(g_snap, E_HEAP_FREE).num);
    TEST_ASSERT_EQUAL_FLOAT(1002.0f, valueOf(g_snap, E_STACK_NET).num);
    TEST_ASSERT_TRUE(valueOf(g_snap, E_SYNC_DAILY_AGE).missing);
    Value t = valueOf(g_snap, E_SPEAKER);
    TEST_ASSERT_EQUAL_UINT32(7, t.text_len);
}

void test_value_of_telemetry_entities(void) {
    g_snap.flushes_per_min = 1800;
    g_snap.soap_per_min    = 42;
    g_snap.dma_min         = 38 * 1024 + 512;   // rounds up to 39 kB
    g_snap.psram_min       = 5000 * 1024 + 511; // rounds down to 5000 kB
    TEST_ASSERT_EQUAL_FLOAT(1800.0f, valueOf(g_snap, E_FLUSHES_MIN).num);
    TEST_ASSERT_EQUAL_FLOAT(42.0f, valueOf(g_snap, E_SOAP_MIN).num);
    TEST_ASSERT_EQUAL_FLOAT(39.0f, valueOf(g_snap, E_DMA_MIN).num);
    TEST_ASSERT_EQUAL_FLOAT(5000.0f, valueOf(g_snap, E_PSRAM_MIN).num);
    TEST_ASSERT_FALSE(valueOf(g_snap, E_PSRAM_MIN).missing);
}
void test_valid_mask_is_96_bit(void) {
    // Ids above bit 31 and above bit 63 must set, clear and read back independently.
    HaSnapshot s;
    s.clear();
    for (int id = 0; id < 96; id++) {
        TEST_ASSERT_FALSE(s.isValid(id));
        s.setValid(id, true);
        for (int o = 0; o < 96; o++) TEST_ASSERT_EQUAL(o <= id, s.isValid(o));
    }
    for (int id = 0; id < 96; id++) {
        s.setValid(id, false);
        TEST_ASSERT_FALSE(s.isValid(id));
    }
    s.setValid(96, true);   // out of range: ignored
    s.setValid(-1, true);
    TEST_ASSERT_FALSE(s.isValid(96));
    TEST_ASSERT_FALSE(s.isValid(-1));
    TEST_ASSERT_TRUE(E_COUNT <= 96);
    s.clear();
    for (int id = E_FLUSHES_MIN; id <= E_PSRAM_MIN; id++) {
        TEST_ASSERT_TRUE(valueOf(s, id).missing);
        s.setValid(id, true);
        TEST_ASSERT_TRUE(s.isValid(id));
        TEST_ASSERT_FALSE(valueOf(s, id).missing);
    }
    TEST_ASSERT_FALSE(s.isValid(E_NOW_PLAYING));   // no wrap onto the low bits
    s.setValid(E_SOAP_MIN, false);
    TEST_ASSERT_FALSE(s.isValid(E_SOAP_MIN));
    TEST_ASSERT_TRUE(s.isValid(E_FLUSHES_MIN));
    TEST_ASSERT_TRUE(s.isValid(E_PSRAM_MIN));
}
void test_new_entities_keep_existing_ids(void) {
    TEST_ASSERT_EQUAL_INT(31, (int)E_SUPERVISOR_ACTIONS);
    TEST_ASSERT_EQUAL_INT(32, (int)E_FLUSHES_MIN);
    TEST_ASSERT_EQUAL_STRING("flushes_per_min", kEntities[E_FLUSHES_MIN].object_id);
    TEST_ASSERT_EQUAL_STRING("soap_per_min", kEntities[E_SOAP_MIN].object_id);
    TEST_ASSERT_EQUAL_STRING("dma_min", kEntities[E_DMA_MIN].object_id);
    TEST_ASSERT_EQUAL_STRING("psram_min", kEntities[E_PSRAM_MIN].object_id);
    TEST_ASSERT_EQUAL_INT(35, (int)E_PSRAM_MIN);
    TEST_ASSERT_EQUAL_INT(36, (int)E_SPEAKER_LINK);
    TEST_ASSERT_EQUAL_INT(41, (int)E_LINK_RESOLVES);
    TEST_ASSERT_EQUAL_INT(42, (int)E_SOURCE);
    // Only the display names of speaker and volume changed.
    TEST_ASSERT_EQUAL_STRING("speaker", kEntities[E_SPEAKER].object_id);
    TEST_ASSERT_EQUAL_STRING("Current speaker", kEntities[E_SPEAKER].name);
    TEST_ASSERT_EQUAL_STRING("volume", kEntities[E_VOLUME].object_id);
    TEST_ASSERT_EQUAL_STRING("Volume level", kEntities[E_VOLUME].name);
}
// ---------------------------------------------------------------------------
// Push rules, fake clock
// ---------------------------------------------------------------------------

static Value num(float f) {
    Value v = {};
    v.num = f;
    return v;
}
static Value txt(const char* s) {
    Value v = {};
    v.text = s;
    v.text_len = strlen(s);
    return v;
}

void test_push_first_always(void) {
    PushState p;
    TEST_ASSERT_TRUE(p.shouldPush(E_UPTIME, num(1), 0));
    TEST_ASSERT_FALSE(p.shouldPush(-1, num(1), 0));
    TEST_ASSERT_FALSE(p.shouldPush(E_COUNT, num(1), 0));
}

void test_push_text_change_with_spacing(void) {
    PushState p;
    p.record(E_NOW_PLAYING, txt("A - 1"), 1000);
    TEST_ASSERT_FALSE(p.shouldPush(E_NOW_PLAYING, txt("A - 1"), 9000));
    TEST_ASSERT_FALSE(p.shouldPush(E_NOW_PLAYING, txt("A - 2"), 2999));
    TEST_ASSERT_TRUE(p.shouldPush(E_NOW_PLAYING, txt("A - 2"), 3000));
}

void test_push_rssi_deadband(void) {
    PushState p;
    p.record(E_WIFI_RSSI, num(-60), 0);
    TEST_ASSERT_FALSE(p.shouldPush(E_WIFI_RSSI, num(-62), 100000));
    TEST_ASSERT_FALSE(p.shouldPush(E_WIFI_RSSI, num(-58), 100000));
    TEST_ASSERT_TRUE(p.shouldPush(E_WIFI_RSSI, num(-63), 1));
    TEST_ASSERT_TRUE(p.shouldPush(E_WIFI_RSSI, num(-57), 1));
}

void test_push_uptime_every_minute(void) {
    PushState p;
    p.record(E_UPTIME, num(100), 0);
    TEST_ASSERT_FALSE(p.shouldPush(E_UPTIME, num(159), 59999));
    TEST_ASSERT_TRUE(p.shouldPush(E_UPTIME, num(160), 60000));
}

void test_push_memory_rounded_and_spaced(void) {
    PushState p;
    HaSnapshot s;
    s.clear();
    s.setValid(E_HEAP_FREE, true);
    s.heap_free = 10240;
    p.record(E_HEAP_FREE, valueOf(s, E_HEAP_FREE), 0);
    s.heap_free = 10300;  // still 10 kB
    TEST_ASSERT_FALSE(p.shouldPush(E_HEAP_FREE, valueOf(s, E_HEAP_FREE), 100000));
    s.heap_free = 20480;
    TEST_ASSERT_FALSE(p.shouldPush(E_HEAP_FREE, valueOf(s, E_HEAP_FREE), 14999));
    TEST_ASSERT_TRUE(p.shouldPush(E_HEAP_FREE, valueOf(s, E_HEAP_FREE), 15000));
}

void test_push_stack_and_counters_on_change(void) {
    PushState p;
    p.record(E_STACK_MAIN, num(1200), 0);
    TEST_ASSERT_FALSE(p.shouldPush(E_STACK_MAIN, num(1200), 500000));
    TEST_ASSERT_TRUE(p.shouldPush(E_STACK_MAIN, num(1100), 1));
    p.record(E_ART_DMA_ABORTS, num(0), 0);
    TEST_ASSERT_TRUE(p.shouldPush(E_ART_DMA_ABORTS, num(1), 0));
    Value b = {};
    b.flag = true;
    p.record(E_PLAYING, b, 0);
    TEST_ASSERT_FALSE(p.shouldPush(E_PLAYING, b, 0));
    b.flag = false;
    TEST_ASSERT_TRUE(p.shouldPush(E_PLAYING, b, 0));
}

void test_push_missing_transitions(void) {
    PushState p;
    Value m = {};
    m.missing = true;
    p.record(E_SYNC_REFRESH_AGE, m, 0);
    TEST_ASSERT_FALSE(p.shouldPush(E_SYNC_REFRESH_AGE, m, 999999));
    TEST_ASSERT_TRUE(p.shouldPush(E_SYNC_REFRESH_AGE, num(5), 1));
    p.record(E_SYNC_REFRESH_AGE, num(5), 1);
    TEST_ASSERT_TRUE(p.shouldPush(E_SYNC_REFRESH_AGE, m, 2));
}

void test_push_millis_wraparound(void) {
    PushState p;
    const uint32_t t0 = 0xFFFFF000u;  // 4096 ms before the wrap
    p.record(E_NOW_PLAYING, txt("a"), t0);
    p.record(E_HEAP_FREE, num(10), t0);
    p.record(E_UPTIME, num(1), t0);
    uint32_t after = 3000;  // 7096 ms after t0
    TEST_ASSERT_TRUE(p.shouldPush(E_NOW_PLAYING, txt("b"), after));
    TEST_ASSERT_FALSE(p.shouldPush(E_HEAP_FREE, num(11), after));
    TEST_ASSERT_TRUE(p.shouldPush(E_HEAP_FREE, num(11), t0 + 15000));
    TEST_ASSERT_FALSE(p.shouldPush(E_UPTIME, num(2), t0 + 59999));
    TEST_ASSERT_TRUE(p.shouldPush(E_UPTIME, num(2), t0 + 60000));
}

// ---------------------------------------------------------------------------
// Builders against bytes from aioesphomeapi's protobuf classes
// ---------------------------------------------------------------------------

void test_build_hello_response(void) {
    const uint8_t want[] = {0x00, 0x25, 0x02, 0x08, 0x01, 0x10, 0x0A, 0x1A, 0x0E, 0x53,
                            0x6F, 0x6E, 0x6F, 0x73, 0x45, 0x53, 0x50, 0x20, 0x32, 0x2E,
                            0x34, 0x2E, 0x30, 0x22, 0x0F, 0x73, 0x6F, 0x6E, 0x6F, 0x73,
                            0x65, 0x73, 0x70, 0x2D, 0x64, 0x64, 0x65, 0x65, 0x66, 0x66};
    uint8_t out[128];
    size_t n = buildHelloResponse(out, sizeof(out), "SonosESP 2.4.0", "sonosesp-ddeeff");
    TEST_ASSERT_EQUAL_UINT32(sizeof(want), n);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(want, out, n);
    TEST_ASSERT_EQUAL_UINT32(0, buildHelloResponse(out, 20, "SonosESP 2.4.0", "sonosesp-ddeeff"));
}

void test_build_device_info(void) {
    const uint8_t want[] = {0x00, 0x38, 0x0A, 0x12, 0x01, 0x6E, 0x1A, 0x11, 0x41, 0x41, 0x3A, 0x42,
                            0x42, 0x3A, 0x43, 0x43, 0x3A, 0x44, 0x44, 0x3A, 0x45, 0x45, 0x3A, 0x46,
                            0x46, 0x22, 0x05, 0x32, 0x2E, 0x34, 0x2E, 0x30, 0x2A, 0x01, 0x74, 0x32,
                            0x01, 0x6D, 0x42, 0x02, 0x70, 0x6E, 0x4A, 0x02, 0x70, 0x76, 0x62, 0x08,
                            0x53, 0x6F, 0x6E, 0x6F, 0x73, 0x45, 0x53, 0x50, 0x6A, 0x01, 0x46};
    DeviceIdentity id = {"n", "F", "AA:BB:CC:DD:EE:FF", "2.4.0", "t", "m", "SonosESP", "pn", "pv"};
    uint8_t out[128];
    size_t n = buildDeviceInfo(out, sizeof(out), id);
    TEST_ASSERT_EQUAL_UINT32(sizeof(want), n);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(want, out, n);
}

void test_build_list_sensor(void) {
    const uint8_t want[] = {0x00, 0x37, 0x10, 0x0A, 0x09, 0x77, 0x69, 0x66, 0x69, 0x5F, 0x72, 0x73,
                            0x73, 0x69, 0x15, 0xCC, 0xD7, 0x00, 0x38, 0x1A, 0x0B, 0x57, 0x69, 0x46,
                            0x69, 0x20, 0x73, 0x69, 0x67, 0x6E, 0x61, 0x6C, 0x32, 0x03, 0x64, 0x42,
                            0x6D, 0x4A, 0x0F, 0x73, 0x69, 0x67, 0x6E, 0x61, 0x6C, 0x5F, 0x73, 0x74,
                            0x72, 0x65, 0x6E, 0x67, 0x74, 0x68, 0x50, 0x01, 0x68, 0x02};
    uint8_t out[128];
    size_t n = buildListEntity(out, sizeof(out), E_WIFI_RSSI);
    TEST_ASSERT_EQUAL_UINT32(sizeof(want), n);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(want, out, n);
}

void test_build_list_text(void) {
    const uint8_t want[] = {0x00, 0x1F, 0x12, 0x0A, 0x0B, 0x6E, 0x6F, 0x77, 0x5F, 0x70, 0x6C, 0x61,
                            0x79, 0x69, 0x6E, 0x67, 0x15, 0x44, 0x2A, 0x14, 0xF1, 0x1A, 0x0B, 0x4E,
                            0x6F, 0x77, 0x20, 0x70, 0x6C, 0x61, 0x79, 0x69, 0x6E, 0x67};
    uint8_t out[128];
    size_t n = buildListEntity(out, sizeof(out), E_NOW_PLAYING);
    TEST_ASSERT_EQUAL_UINT32(sizeof(want), n);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(want, out, n);
}

void test_build_list_binary(void) {
    const uint8_t want[] = {0x00, 0x20, 0x0C, 0x0A, 0x07, 0x70, 0x6C, 0x61, 0x79, 0x69, 0x6E, 0x67,
                            0x15, 0x21, 0x9C, 0x6F, 0x6E, 0x1A, 0x07, 0x50, 0x6C, 0x61, 0x79, 0x69,
                            0x6E, 0x67, 0x2A, 0x07, 0x72, 0x75, 0x6E, 0x6E, 0x69, 0x6E, 0x67};
    const uint8_t want_cd[] = {
        0x00, 0x35, 0x0C, 0x0A, 0x10, 0x63, 0x6F, 0x72, 0x65, 0x64, 0x75, 0x6D, 0x70, 0x5F,
        0x70, 0x72, 0x65, 0x73, 0x65, 0x6E, 0x74, 0x15, 0x4A, 0x98, 0x6F, 0x00, 0x1A, 0x11,
        0x43, 0x6F, 0x72, 0x65, 0x20, 0x64, 0x75, 0x6D, 0x70, 0x20, 0x70, 0x72, 0x65, 0x73,
        0x65, 0x6E, 0x74, 0x2A, 0x07, 0x70, 0x72, 0x6F, 0x62, 0x6C, 0x65, 0x6D, 0x48, 0x02};
    uint8_t out[128];
    size_t n = buildListEntity(out, sizeof(out), E_PLAYING);
    TEST_ASSERT_EQUAL_UINT32(sizeof(want), n);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(want, out, n);
    n = buildListEntity(out, sizeof(out), E_COREDUMP_PRESENT);
    TEST_ASSERT_EQUAL_UINT32(sizeof(want_cd), n);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(want_cd, out, n);
    TEST_ASSERT_EQUAL_UINT32(0, buildListEntity(out, sizeof(out), E_COUNT));
}

void test_build_states(void) {
    const uint8_t sensor[] = {0x00, 0x0A, 0x19, 0x0D, 0x43, 0xBE, 0xFE,
                              0x8F, 0x15, 0x00, 0x00, 0x28, 0x42};
    const uint8_t text[] = {0x00, 0x0B, 0x1B, 0x0D, 0x44, 0x2A, 0x14,
                            0xF1, 0x12, 0x04, 0x49, 0x64, 0x6C, 0x65};
    const uint8_t missing[] = {0x00, 0x07, 0x1B, 0x0D, 0xBC, 0x01, 0xDA, 0xA3, 0x18, 0x01};
    const uint8_t binary[] = {0x00, 0x07, 0x15, 0x0D, 0x21, 0x9C, 0x6F, 0x6E, 0x10, 0x01};
    uint8_t out[64];
    size_t n = buildState(out, sizeof(out), E_VOLUME, num(42));
    TEST_ASSERT_EQUAL_UINT32(sizeof(sensor), n);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(sensor, out, n);
    n = buildState(out, sizeof(out), E_NOW_PLAYING, txt("Idle"));
    TEST_ASSERT_EQUAL_UINT32(sizeof(text), n);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(text, out, n);
    Value m = txt("ignored");
    m.missing = true;
    n = buildState(out, sizeof(out), E_SPEAKER, m);
    TEST_ASSERT_EQUAL_UINT32(sizeof(missing), n);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(missing, out, n);
    Value b = {};
    b.flag = true;
    n = buildState(out, sizeof(out), E_PLAYING, b);
    TEST_ASSERT_EQUAL_UINT32(sizeof(binary), n);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(binary, out, n);
}

void test_build_text_state_250_bytes_fits(void) {
    char s[kTextMax + 1];
    memset(s, 'x', kTextMax);
    s[kTextMax] = 0;
    uint8_t out[300];
    size_t n = buildState(out, sizeof(out), E_REBOOT_HISTORY, txt(s));
    // header 0x00, len (2 bytes), type; key 5; state tag, len (2 bytes), 250.
    TEST_ASSERT_EQUAL_UINT32(4 + 5 + 3 + kTextMax, n);
}

// ---------------------------------------------------------------------------
// Session over a fake sink
// ---------------------------------------------------------------------------

static uint32_t keyOf(const Frame& f) {
    // Entity list: key is field 2 (tag 0x15) after object_id; states: field 1 (tag 0x0D) first.
    for (size_t i = 0; i + 5 <= f.len; i++) {
        uint8_t tag = f.payload[i];
        if ((f.type == MSG_STATE_BINARY || f.type == MSG_STATE_SENSOR || f.type == MSG_STATE_TEXT)
                ? tag == 0x0D && i == 0
                : tag == 0x15 && i == 2 + f.payload[1]) {
            return (uint32_t)f.payload[i + 1] | ((uint32_t)f.payload[i + 2] << 8) |
                   ((uint32_t)f.payload[i + 3] << 16) | ((uint32_t)f.payload[i + 4] << 24);
        }
    }
    return 0;
}

static void handshake() {
    send(kHelloReq, sizeof(kHelloReq));
    sendMsg(MSG_AUTH_REQ);
    sendMsg(MSG_DEVICE_INFO_REQ);
    sendMsg(MSG_LIST_ENTITIES_REQ);
    sendMsg(MSG_SUBSCRIBE_STATES);
}

void test_session_full_flow_basic(void) {
    send(kHelloReq, sizeof(kHelloReq));
    TEST_ASSERT_EQUAL_INT(1, collect());
    TEST_ASSERT_EQUAL_UINT32(MSG_HELLO_RESP, g_frames[0].type);
    TEST_ASSERT_TRUE(g_s.helloDone());
    TEST_ASSERT_EQUAL_UINT32(1, g_s.clientMajor());
    uint8_t hello[128];
    size_t hn = buildHelloResponse(hello, sizeof(hello), "SonosESP 2.4.0", "sonosesp-ddeeff");
    TEST_ASSERT_EQUAL_UINT32(hn - 3, g_frames[0].len);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(hello + 3, g_frames[0].payload, hn - 3);

    sendMsg(MSG_AUTH_REQ);
    TEST_ASSERT_EQUAL_INT(1, collect());
    TEST_ASSERT_EQUAL_UINT32(MSG_AUTH_RESP, g_frames[0].type);
    TEST_ASSERT_EQUAL_UINT32(0, g_frames[0].len);  // invalid_password = false

    sendMsg(MSG_DEVICE_INFO_REQ);
    TEST_ASSERT_EQUAL_INT(1, collect());
    TEST_ASSERT_EQUAL_UINT32(MSG_DEVICE_INFO_RESP, g_frames[0].type);

    sendMsg(MSG_LIST_ENTITIES_REQ);
    int ids[E_COUNT];
    int n = listedIds(false, ids);
    TEST_ASSERT_EQUAL_INT(8, n);
    TEST_ASSERT_EQUAL_INT(n + 1, collect());
    for (int i = 0; i < n; i++) {
        uint32_t want = kEntities[ids[i]].kind == KIND_TEXT     ? MSG_LIST_TEXT
                        : kEntities[ids[i]].kind == KIND_BINARY ? MSG_LIST_BINARY
                                                                : MSG_LIST_SENSOR;
        TEST_ASSERT_EQUAL_UINT32(want, g_frames[i].type);
        TEST_ASSERT_EQUAL_HEX32(entityKey(ids[i]), keyOf(g_frames[i]));
    }
    TEST_ASSERT_EQUAL_UINT32(MSG_LIST_DONE, g_frames[n].type);
    TEST_ASSERT_FALSE(g_s.subscribed());
    sendMsg(MSG_SUBSCRIBE_STATES);
    TEST_ASSERT_TRUE(g_s.subscribed());
    TEST_ASSERT_EQUAL_INT(n, collect());
    for (int i = 0; i < n; i++) TEST_ASSERT_EQUAL_HEX32(entityKey(ids[i]), keyOf(g_frames[i]));

    sendMsg(MSG_PING_REQ);
    TEST_ASSERT_EQUAL_INT(1, collect());
    TEST_ASSERT_EQUAL_UINT32(MSG_PING_RESP, g_frames[0].type);

    TEST_ASSERT_FALSE(g_s.closed());
    sendMsg(MSG_DISCONNECT_REQ);
    TEST_ASSERT_EQUAL_INT(1, collect());
    TEST_ASSERT_EQUAL_UINT32(MSG_DISCONNECT_RESP, g_frames[0].type);
    TEST_ASSERT_TRUE(g_s.closed());
    TEST_ASSERT_EQUAL(Session::CLOSE_PEER_DISCONNECT, g_s.closeReason());
    TEST_ASSERT_FALSE(g_s.hasPendingOutput());
}

void test_session_debug_lists_all(void) {
    g_s.begin(true, kId);
    g_s.setSnapshot(&g_snap);
    send(kHelloReq, sizeof(kHelloReq));
    collect();
    sendMsg(MSG_LIST_ENTITIES_REQ);
    // More than one TX buffer of entity messages: produced in several rounds.
    int ids[E_COUNT];
    int n = listedIds(true, ids);
    TEST_ASSERT_EQUAL_INT(46, n);
    TEST_ASSERT_EQUAL_INT(n + 1, collect());
    for (int i = 0; i < n; i++) TEST_ASSERT_EQUAL_HEX32(entityKey(ids[i]), keyOf(g_frames[i]));
    TEST_ASSERT_EQUAL_UINT32(MSG_LIST_DONE, g_frames[n].type);
    sendMsg(MSG_SUBSCRIBE_STATES);
    TEST_ASSERT_EQUAL_INT(n, collect());
    // sync_daily_age is unavailable: missing_state, no state field. Ids below
    // E_SOURCE are listed in id order, so the frame index is the id.
    const Frame& f = g_frames[E_SYNC_DAILY_AGE];
    TEST_ASSERT_EQUAL_UINT32(MSG_STATE_SENSOR, f.type);
    TEST_ASSERT_EQUAL_UINT32(7, f.len);
    TEST_ASSERT_EQUAL_HEX8(0x18, f.payload[5]);
    TEST_ASSERT_EQUAL_HEX8(0x01, f.payload[6]);
}

void test_session_states_without_snapshot_are_missing(void) {
    g_s.setSnapshot(nullptr);
    send(kHelloReq, sizeof(kHelloReq));
    sendMsg(MSG_SUBSCRIBE_STATES);
    TEST_ASSERT_EQUAL_INT(9, collect());  // hello response + 8 states
    for (int i = 1; i < 9; i++) {
        const Frame& f = g_frames[i];
        TEST_ASSERT_EQUAL_UINT32(7, f.len);
        TEST_ASSERT_EQUAL_HEX8(0x18, f.payload[5]);
    }
}

void test_session_whole_handshake_in_one_buffer_byte_at_a_time(void) {
    uint8_t buf[128];
    size_t n = 0;
    memcpy(buf, kHelloReq, sizeof(kHelloReq));
    n += sizeof(kHelloReq);
    const uint32_t types[] = {MSG_AUTH_REQ, MSG_DEVICE_INFO_REQ, MSG_LIST_ENTITIES_REQ,
                              MSG_SUBSCRIBE_STATES, MSG_PING_REQ};
    for (uint32_t t : types) n += writeFrame(buf + n, sizeof(buf) - n, t, nullptr, 0);
    for (size_t i = 0; i < n; i++) send(buf + i, 1);
    // hello, auth, devinfo, 8 list + done, 8 states, ping
    TEST_ASSERT_EQUAL_INT(1 + 1 + 1 + 9 + 8 + 1, collect());
}

void test_session_unknown_and_unsupported_skipped(void) {
    send(kHelloReq, sizeof(kHelloReq));
    collect();
    const uint8_t junk[] = {1, 2, 3, 4, 5};
    sendMsg(99, junk, sizeof(junk));
    sendMsg(MSG_SUBSCRIBE_LOGS, junk, 2);  // level, dump_config
    sendMsg(MSG_SUBSCRIBE_HA_SERVICES);
    sendMsg(MSG_SUBSCRIBE_HA_STATES);
    TEST_ASSERT_EQUAL_INT(0, collect());
    TEST_ASSERT_FALSE(g_s.closed());
    sendMsg(MSG_PING_REQ);
    TEST_ASSERT_EQUAL_INT(1, collect());
    TEST_ASSERT_EQUAL_UINT32(MSG_PING_RESP, g_frames[0].type);
    TEST_ASSERT_EQUAL_INT(0, g_s.protocolErrors());
}

void test_session_eight_errors_close(void) {
    for (int i = 0; i < 7; i++) sendMsg(MSG_LIST_ENTITIES_REQ);  // before Hello
    TEST_ASSERT_FALSE(g_s.closed());
    TEST_ASSERT_EQUAL_INT(7, g_s.protocolErrors());
    sendMsg(MSG_DEVICE_INFO_REQ);
    TEST_ASSERT_TRUE(g_s.closed());
    TEST_ASSERT_EQUAL(Session::CLOSE_PROTOCOL_ERRORS, g_s.closeReason());
    TEST_ASSERT_EQUAL_INT(0, collect());
}

void test_session_errors_reset_by_valid_message(void) {
    for (int i = 0; i < 7; i++) sendMsg(MSG_SUBSCRIBE_STATES);
    send(kHelloReq, sizeof(kHelloReq));
    TEST_ASSERT_EQUAL_INT(0, g_s.protocolErrors());
    const uint8_t bad_hello[] = {0x0A, 0x7F};  // string length past the end
    for (int i = 0; i < 7; i++) sendMsg(MSG_HELLO_REQ, bad_hello, sizeof(bad_hello));
    TEST_ASSERT_FALSE(g_s.closed());
    sendMsg(MSG_HELLO_REQ, bad_hello, sizeof(bad_hello));
    TEST_ASSERT_TRUE(g_s.closed());
}

void test_session_noise_closes(void) {
    const uint8_t noise[] = {0x01, 0x00, 0x00};
    TEST_ASSERT_FALSE(g_s.feed(noise, sizeof(noise), sink(), 0));
    TEST_ASSERT_EQUAL(Session::CLOSE_NOISE, g_s.closeReason());
    TEST_ASSERT_EQUAL_INT(0, collect());
}

void test_session_oversize_closes(void) {
    const uint8_t big[] = {0x00, 0x81, 0x08, 0x01};  // length 1025
    TEST_ASSERT_FALSE(g_s.feed(big, sizeof(big), sink(), 0));
    TEST_ASSERT_EQUAL(Session::CLOSE_OVERSIZE, g_s.closeReason());
}

void test_session_bad_preamble_closes(void) {
    const char* http = "GET / HTTP/1.1\r\n";
    TEST_ASSERT_FALSE(g_s.feed((const uint8_t*)http, strlen(http), sink(), 0));
    TEST_ASSERT_EQUAL(Session::CLOSE_BAD_PREAMBLE, g_s.closeReason());
}

void test_session_deferred_sink_keeps_output(void) {
    g_sink.mode = 1;
    send(kHelloReq, sizeof(kHelloReq));
    sendMsg(MSG_PING_REQ);
    TEST_ASSERT_TRUE(g_s.hasPendingOutput());
    TEST_ASSERT_EQUAL_INT(0, collect());
    g_sink.mode = 0;
    TEST_ASSERT_TRUE(g_s.flush(sink(), 0));
    TEST_ASSERT_EQUAL_INT(2, collect());
    TEST_ASSERT_EQUAL_UINT32(MSG_HELLO_RESP, g_frames[0].type);
    TEST_ASSERT_EQUAL_UINT32(MSG_PING_RESP, g_frames[1].type);
    TEST_ASSERT_FALSE(g_s.hasPendingOutput());
}

void test_session_partial_sink_stream_intact(void) {
    g_s.begin(true, kId);
    g_s.setSnapshot(&g_snap);
    g_sink.mode = 2;
    g_sink.step = 7;
    handshake();
    for (int i = 0; i < 2000 && g_s.hasPendingOutput(); i++) g_s.flush(sink(), 0);
    TEST_ASSERT_FALSE(g_s.hasPendingOutput());
    // hello, auth, devinfo, 46 list + done, 46 states
    TEST_ASSERT_EQUAL_INT(1 + 1 + 1 + (entityCount(true) + 1) + entityCount(true), collect());
}

// A ping flood against a stalled link: the queue stays inside the fixed
// buffer plus a small owed counter, whatever the peer sends.
void test_session_ping_flood_bounded(void) {
    g_sink.mode = 1;
    for (int i = 0; i < 1000; i++) sendMsg(MSG_PING_REQ);
    TEST_ASSERT_TRUE(g_s.queuedBytes() <= HA_TX_BUF_BYTES);
    const int in_buffer = (int)(HA_TX_BUF_BYTES / 3);  // a ping reply is 3 bytes
    g_sink.mode = 0;
    for (int i = 0; i < 10 && g_s.hasPendingOutput(); i++) g_s.flush(sink(), 0);
    TEST_ASSERT_EQUAL_INT(in_buffer + kMaxOwedPings, collect());
}

void test_session_broken_link_closes(void) {
    g_sink.mode = 3;
    send(kHelloReq, sizeof(kHelloReq));
    TEST_ASSERT_TRUE(g_s.closed());
    TEST_ASSERT_EQUAL(Session::CLOSE_LINK, g_s.closeReason());
}

void test_session_disconnect_after_queued_output(void) {
    g_sink.mode = 1;
    send(kHelloReq, sizeof(kHelloReq));
    sendMsg(MSG_DISCONNECT_REQ);
    sendMsg(MSG_PING_REQ);  // ignored after a Disconnect
    TEST_ASSERT_FALSE(g_s.closed());
    g_sink.mode = 0;
    g_s.flush(sink(), 0);
    TEST_ASSERT_TRUE(g_s.closed());
    TEST_ASSERT_EQUAL_INT(2, collect());
    TEST_ASSERT_EQUAL_UINT32(MSG_HELLO_RESP, g_frames[0].type);
    TEST_ASSERT_EQUAL_UINT32(MSG_DISCONNECT_RESP, g_frames[1].type);
}

void test_session_push_states_rules(void) {
    handshake();
    collect();
    // Nothing changed: nothing sent.
    TEST_ASSERT_TRUE(g_s.pushStates(sink(), 100));
    TEST_ASSERT_EQUAL_INT(0, collect());
    g_snap.volume = 50;
    copyText(g_snap.now_playing, sizeof(g_snap.now_playing), "Other - Song");
    g_s.pushStates(sink(), 1000);
    TEST_ASSERT_EQUAL_INT(1, collect());  // volume now, text waits for 2 s spacing
    TEST_ASSERT_EQUAL_HEX32(entityKey(E_VOLUME), keyOf(g_frames[0]));
    g_s.pushStates(sink(), 2000);
    TEST_ASSERT_EQUAL_INT(1, collect());
    TEST_ASSERT_EQUAL_HEX32(entityKey(E_NOW_PLAYING), keyOf(g_frames[0]));
    g_s.pushStates(sink(), 2500);
    TEST_ASSERT_EQUAL_INT(0, collect());
}

void test_session_push_before_subscribe_does_nothing(void) {
    send(kHelloReq, sizeof(kHelloReq));
    collect();
    g_snap.volume = 99;
    g_s.pushStates(sink(), 5000);
    TEST_ASSERT_EQUAL_INT(0, collect());
}

// ---------------------------------------------------------------------------
// Control release: builders, Noise mode, command dispatch
// ---------------------------------------------------------------------------
static void expectBytes(const uint8_t* want, size_t wn, const uint8_t* got, size_t gn) {
    TEST_ASSERT_EQUAL_UINT32(wn, gn);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(want, got, wn);
}
static Value mpValue(float state, float vol, bool muted) {
    Value v = {};
    v.num = state;
    v.num2 = vol;
    v.flag = muted;
    return v;
}
void test_builders_match_api_pb2(void) {
    uint8_t out[1200];
    size_t n = buildListMediaPlayer(out, sizeof(out), E_SONOS);
    expectBytes(b_list_media_player, b_list_media_player_len, out, n);
    n = buildListEntity(out, sizeof(out), E_SONOS);
    expectBytes(b_list_media_player, b_list_media_player_len, out, n);
    ha_ctl::OptionList opts;
    const char* names[] = {"Kitchen", "Living Room", "K\xC3\xBC\x63he"};
    ha_ctl::buildOptions(&opts, names, nullptr, 3);
    n = buildListSelect(out, sizeof(out), E_SPEAKER_SELECT, &opts);
    expectBytes(b_list_select_speaker, b_list_select_speaker_len, out, n);
    n = buildListSelect(out, sizeof(out), E_FAVORITE_SELECT, nullptr);
    expectBytes(b_list_select_none, b_list_select_none_len, out, n);
    n = buildListNumber(out, sizeof(out), E_VOLUME_SET);
    expectBytes(b_list_number_volume, b_list_number_volume_len, out, n);
    n = buildListButton(out, sizeof(out), E_PLAY);
    expectBytes(b_list_button_play, b_list_button_play_len, out, n);
    n = buildListButton(out, sizeof(out), E_RESTART);
    expectBytes(b_list_button_restart, b_list_button_restart_len, out, n);
    n = buildListEntity(out, sizeof(out), E_SOURCE);
    expectBytes(b_list_text_source, b_list_text_source_len, out, n);
    n = buildListEntity(out, sizeof(out), E_ROOM_NAME_1);
    expectBytes(b_list_text_room, b_list_text_room_len, out, n);
    // Wrong kind for the builder.
    TEST_ASSERT_EQUAL_UINT32(0, buildListButton(out, sizeof(out), E_SONOS));
    TEST_ASSERT_EQUAL_UINT32(0, buildListSelect(out, sizeof(out), E_VOLUME_SET, nullptr));
    TEST_ASSERT_EQUAL_UINT32(0, buildState(out, sizeof(out), E_PLAY, Value{}));
}
void test_state_builders_match_api_pb2(void) {
    uint8_t out[128];
    size_t n = buildMediaPlayerState(out, sizeof(out), E_SONOS,
                                     mpValue(ha_ctl::MP_PLAYING, 0.35f, true));
    expectBytes(b_state_mp_playing, b_state_mp_playing_len, out, n);
    n = buildState(out, sizeof(out), E_SONOS, mpValue(ha_ctl::MP_IDLE, 0.0f, false));
    expectBytes(b_state_mp_idle, b_state_mp_idle_len, out, n);
    n = buildState(out, sizeof(out), E_SONOS, mpValue(ha_ctl::MP_OFF, 1.0f, false));
    expectBytes(b_state_mp_off, b_state_mp_off_len, out, n);
    Value s = {};
    s.text = "Living Room";
    s.text_len = 11;
    n = buildSelectState(out, sizeof(out), E_SPEAKER_SELECT, s);
    expectBytes(b_state_select, b_state_select_len, out, n);
    s.missing = true;
    n = buildState(out, sizeof(out), E_SPEAKER_SELECT, s);
    expectBytes(b_state_select_missing, b_state_select_missing_len, out, n);
    Value v = {};
    v.num = 42;
    n = buildNumberState(out, sizeof(out), E_VOLUME_SET, v);
    expectBytes(b_state_number, b_state_number_len, out, n);
    v.num = 0;
    n = buildState(out, sizeof(out), E_VOLUME_SET, v);
    expectBytes(b_state_number_zero, b_state_number_zero_len, out, n);
    v.missing = true;
    n = buildState(out, sizeof(out), E_VOLUME_SET, v);
    expectBytes(b_state_number_missing, b_state_number_missing_len, out, n);
}
void test_new_entity_keys_match_design(void) {
    static const uint32_t kKeys[] = {
        0x8439099E, 0x23D4C08F, 0x26667275, 0x40276E33, 0xBF83DDB8, 0xA45EF4EB, 0xDBFAFDD6,
        0xF357A1A1, 0xF357A1A2, 0xF357A1A3, 0xF357A1A4, 0xF357A1A5, 0xF357A1A6, 0xF357A1A7,
        0xF357A1A8, 0x50E96DEA, 0x50E96DE9, 0x50E96DE8, 0x50E96DEF, 0x50E96DEE, 0x50E96DED,
        0x50E96DEC, 0x50E96DE3, 0x4AE0223F, 0xB85523E5, 0x3A94474A, 0xFAF9BBF6, 0x47BA7052};
    TEST_ASSERT_EQUAL_INT(28, (int)(sizeof(kKeys) / sizeof(kKeys[0])));
    for (int i = 0; i < 28; i++) {
        TEST_ASSERT_EQUAL_HEX32(kKeys[i], entityKey(E_SOURCE + i));
        TEST_ASSERT_EQUAL_HEX32(fnv1(kEntities[E_SOURCE + i].object_id), entityKey(E_SOURCE + i));
    }
    TEST_ASSERT_EQUAL_STRING("restart", kEntities[E_RESTART].object_id);
    TEST_ASSERT_EQUAL_STRING("ha_cmd_dropped", kEntities[E_HA_CMD_DROPPED].object_id);
    TEST_ASSERT_EQUAL_STRING("ha_cmd_last_drop", kEntities[E_HA_CMD_LAST_DROP].object_id);
    TEST_ASSERT_EQUAL_INT(E_SOURCE + 29, (int)E_HA_CMD_LAST_DROP);
    TEST_ASSERT_EQUAL_INT(KIND_MEDIA_PLAYER, kEntities[E_SONOS].kind);
    TEST_ASSERT_EQUAL_INT(KIND_SELECT, kEntities[E_RECENT_SELECT].kind);
    TEST_ASSERT_EQUAL_INT(KIND_NUMBER, kEntities[E_ROOM_VOLUME_8].kind);
    TEST_ASSERT_EQUAL_INT(KIND_BUTTON, kEntities[E_PREVIOUS].kind);
    TEST_ASSERT_EQUAL_UINT32(22029, kMediaFeatureFlags);
    TEST_ASSERT_EQUAL_INT(E_COUNT, 72);
    TEST_ASSERT_EQUAL_INT(-1, entityForKey(0x12345678));
    TEST_ASSERT_EQUAL_INT(E_SONOS, entityForKey(0x26667275));
}
void test_value_of_new_entities(void) {
    g_snap.media_state = ha_ctl::MP_PLAYING;
    g_snap.group_volume = 35;
    g_snap.muted = true;
    g_snap.slot_valid = 0x03;
    g_snap.slot_volume[1] = 55;
    copyText(g_snap.slot_name[1], sizeof(g_snap.slot_name[1]), "Patio");
    g_snap.select_index[2] = 4;
    g_snap.conn_state = ha_ctl::CS_SLOW;
    Value v = valueOf(g_snap, E_SONOS);
    TEST_ASSERT_FALSE(v.missing);
    TEST_ASSERT_EQUAL_FLOAT(2.0f, v.num);
    TEST_ASSERT_EQUAL_FLOAT(0.35f, v.num2);
    TEST_ASSERT_TRUE(v.flag);
    TEST_ASSERT_EQUAL_FLOAT(35.0f, valueOf(g_snap, E_VOLUME_SET).num);
    TEST_ASSERT_EQUAL_FLOAT(55.0f, valueOf(g_snap, E_ROOM_VOLUME_2).num);
    TEST_ASSERT_FALSE(valueOf(g_snap, E_ROOM_VOLUME_2).missing);
    TEST_ASSERT_TRUE(valueOf(g_snap, E_ROOM_VOLUME_3).missing);   // slot not in use
    TEST_ASSERT_TRUE(valueOf(g_snap, E_ROOM_NAME_3).missing);
    Value n = valueOf(g_snap, E_ROOM_NAME_2);
    TEST_ASSERT_EQUAL_UINT32(5, n.text_len);
    TEST_ASSERT_EQUAL_FLOAT(4.0f, valueOf(g_snap, E_RECENT_SELECT).num);
    Value c = valueOf(g_snap, E_CONNECTION_STATE);
    TEST_ASSERT_EQUAL_STRING("Slow", c.text);
    TEST_ASSERT_TRUE(valueOf(g_snap, E_PLAY).missing);
    TEST_ASSERT_FALSE(hasState(E_RESTART));
    TEST_ASSERT_TRUE(hasState(E_SONOS));
    // Buttons never push.
    PushState ps;
    TEST_ASSERT_FALSE(ps.shouldPush(E_PLAY, Value{}, 0));
}
void test_push_media_player_and_select_fingerprints(void) {
    PushState ps;
    Value a = mpValue(2, 0.35f, false);
    TEST_ASSERT_TRUE(ps.shouldPush(E_SONOS, a, 0));
    ps.record(E_SONOS, a, 0);
    TEST_ASSERT_FALSE(ps.shouldPush(E_SONOS, a, 10));
    TEST_ASSERT_TRUE(ps.shouldPush(E_SONOS, mpValue(3, 0.35f, false), 10));
    TEST_ASSERT_TRUE(ps.shouldPush(E_SONOS, mpValue(2, 0.36f, false), 10));
    TEST_ASSERT_TRUE(ps.shouldPush(E_SONOS, mpValue(2, 0.35f, true), 10));
    Value t = txt("Kitchen");
    ps.record(E_SPEAKER_SELECT, t, 0);
    TEST_ASSERT_FALSE(ps.shouldPush(E_SPEAKER_SELECT, t, 1));
    TEST_ASSERT_TRUE(ps.shouldPush(E_SPEAKER_SELECT, txt("Patio"), 1));
}

// -- Noise session -----------------------------------------------------------
struct CmdLog {
    ha_ctl::Cmd cmd[64];
    char text[64][HA_URL_MAX + 1];
    int n;
};
static CmdLog g_log;
static ha_ctl::Drop g_forced;
static ha_ctl::Drop logFn(void*, const ha_ctl::Cmd& c, const char* t, size_t tn) {
    if (g_forced != ha_ctl::DROP_NONE) return g_forced;
    TEST_ASSERT_TRUE(g_log.n < 64);
    g_log.cmd[g_log.n] = c;
    TEST_ASSERT_TRUE(tn <= HA_URL_MAX);
    if (t) {
        TEST_ASSERT_EQUAL_UINT32(strlen(t), tn);
        strcpy(g_log.text[g_log.n], t);
    } else {
        g_log.text[g_log.n][0] = 0;
    }
    g_log.n++;
    return ha_ctl::DROP_NONE;
}
static ha_ctl::OptionList g_optSpeaker, g_optFav, g_optRecent;
static void beginNoise(bool restart = false, bool debug = false) {
    const char* sp[] = {"Kitchen", "Living Room"};
    const uint32_t spr[] = {10, 11};
    ha_ctl::buildOptions(&g_optSpeaker, sp, spr, 2);
    const char* fv[] = {"Jazz", "Rock"};
    const uint32_t fvr[] = {0xAAAA, 0xBBBB};
    ha_ctl::buildOptions(&g_optFav, fv, fvr, 2);
    ha_ctl::buildOptions(&g_optRecent, nullptr, nullptr, 0);
    memset(&g_log, 0, sizeof(g_log));
    g_forced = ha_ctl::DROP_NONE;
    fillSnapshot(g_snap);
    g_snap.media_state = ha_ctl::MP_PAUSED;
    g_snap.slot_valid = 0x01;
    g_s.begin(debug, kId, true, s_psk, s_eph, restart);
    g_s.setSnapshot(&g_snap);
    g_s.setCommandSink(CommandSink{logFn, nullptr});
    g_s.setOptionSources(&g_optSpeaker, &g_optFav, &g_optRecent);
}
static void feedRaw(const uint8_t* d, size_t n, uint32_t now = 0) { g_s.feed(d, n, sink(), now); }
// Client hello and message 1; the session answers with the server hello and message 2.
static void noiseHandshake() {
    feedRaw(s_client_hello, s_client_hello_len);
    feedRaw(s_msg1, s_msg1_len);
}
// Frame indexes of the golden client stream (tools/esphome_host/gen_vectors.py).
enum {
    F_HELLO = 0, F_PING, F_LIST, F_SUBSCRIBE, F_VOL42, F_ROOM1, F_ROOM2, F_SPEAKER, F_FAV_JAZZ,
    F_FAV_NOPE, F_PLAY, F_PAUSE, F_NEXT, F_RESTART, F_MP_PLAY, F_MP_VOL, F_MP_URL, F_MP_ANNOUNCE,
    F_SWITCH, F_NAN, F_OVER, F_FLOOD
};
static void feedFrame(int i, uint32_t now) { feedRaw(s_c2s[i].p, s_c2s[i].n, now); }

void test_noise_golden_replies(void) {
    beginNoise();
    noiseHandshake();
    TEST_ASSERT_FALSE(g_s.secure());
    TEST_ASSERT_TRUE(g_s.noiseMode());
    feedFrame(F_HELLO, 0);
    feedFrame(F_PING, 0);
    TEST_ASSERT_TRUE(g_s.secure());
    uint8_t want[512];
    size_t n = 0;
    memcpy(want + n, s_server_hello, s_server_hello_len), n += s_server_hello_len;
    memcpy(want + n, s_msg2, s_msg2_len), n += s_msg2_len;
    memcpy(want + n, s_s2c_hello, s_s2c_hello_len), n += s_s2c_hello_len;
    memcpy(want + n, s_s2c_ping, s_s2c_ping_len), n += s_s2c_ping_len;
    expectBytes(want, n, g_sink.buf, g_sink.len);
    TEST_ASSERT_FALSE(g_s.closed());
}
void test_noise_golden_replies_byte_at_a_time(void) {
    beginNoise();
    const SBlob stream[] = {{s_client_hello, s_client_hello_len}, {s_msg1, s_msg1_len},
                            s_c2s[F_HELLO], s_c2s[F_PING]};
    for (const SBlob& b : stream)
        for (size_t i = 0; i < b.n; i++) feedRaw(b.p + i, 1);
    uint8_t want[512];
    size_t n = 0;
    memcpy(want + n, s_server_hello, s_server_hello_len), n += s_server_hello_len;
    memcpy(want + n, s_msg2, s_msg2_len), n += s_msg2_len;
    memcpy(want + n, s_s2c_hello, s_s2c_hello_len), n += s_s2c_hello_len;
    memcpy(want + n, s_s2c_ping, s_s2c_ping_len), n += s_s2c_ping_len;
    expectBytes(want, n, g_sink.buf, g_sink.len);
}
void test_control_on_plaintext_client_rejected(void) {
    beginNoise();
    TEST_ASSERT_FALSE(g_s.feed(kHelloReq, sizeof(kHelloReq), sink(), 0));
    TEST_ASSERT_EQUAL(Session::CLOSE_PLAINTEXT_REFUSED, g_s.closeReason());
    expectBytes(s_reject, s_reject_len, g_sink.buf, g_sink.len);
    TEST_ASSERT_EQUAL_HEX8(0x01, g_sink.buf[0]);
    TEST_ASSERT_EQUAL_HEX8(0x13, g_sink.buf[2]);   // 1 + strlen("Bad indicator byte")
    TEST_ASSERT_EQUAL_INT(0, g_log.n);
    TEST_ASSERT_FALSE(g_s.secure());
}
void test_plaintext_after_noise_handshake_refused(void) {
    beginNoise();
    noiseHandshake();
    g_sink.len = 0;
    const uint8_t plain_cmd[] = {0x00, 0x05, 0x3E, 0x0D, 0x3F, 0x22, 0xE0, 0x4A};
    TEST_ASSERT_FALSE(g_s.feed(plain_cmd, sizeof(plain_cmd), sink(), 0));
    TEST_ASSERT_EQUAL(Session::CLOSE_PLAINTEXT_REFUSED, g_s.closeReason());
    TEST_ASSERT_EQUAL_INT(0, g_log.n);
}
void test_wrong_key_gets_mac_failure_frame(void) {
    beginNoise();
    feedRaw(s_client_hello, s_client_hello_len);
    TEST_ASSERT_FALSE(g_s.feed(s_bad_msg1, s_bad_msg1_len, sink(), 0));
    TEST_ASSERT_EQUAL(Session::CLOSE_HANDSHAKE_KEY, g_s.closeReason());
    uint8_t want[128];
    size_t n = 0;
    memcpy(want + n, s_server_hello, s_server_hello_len), n += s_server_hello_len;
    memcpy(want + n, s_mac_failure, s_mac_failure_len), n += s_mac_failure_len;
    expectBytes(want, n, g_sink.buf, g_sink.len);
    TEST_ASSERT_FALSE(g_s.secure());
}
void test_control_on_without_key_closes(void) {
    g_s.begin(false, kId, true, nullptr, nullptr);
    TEST_ASSERT_FALSE(g_s.feed(s_client_hello, s_client_hello_len, sink(), 0));
    TEST_ASSERT_EQUAL(Session::CLOSE_NO_KEY, g_s.closeReason());
    TEST_ASSERT_EQUAL_UINT32(0, g_sink.len);
}
void test_noise_tampered_frame_closes(void) {
    beginNoise();
    noiseHandshake();
    uint8_t bad[256];
    TEST_ASSERT_TRUE(s_c2s[F_HELLO].n <= sizeof(bad));
    memcpy(bad, s_c2s[F_HELLO].p, s_c2s[F_HELLO].n);
    bad[s_c2s[F_HELLO].n - 1] ^= 0x01;
    TEST_ASSERT_FALSE(g_s.feed(bad, s_c2s[F_HELLO].n, sink(), 0));
    TEST_ASSERT_EQUAL(Session::CLOSE_DECRYPT, g_s.closeReason());
    TEST_ASSERT_FALSE(g_s.secure());
}
void test_noise_oversize_frame_closes(void) {
    beginNoise();
    const uint8_t big[] = {0x01, 0x04, 0x15};  // body 1045 > 1044
    TEST_ASSERT_FALSE(g_s.feed(big, sizeof(big), sink(), 0));
    TEST_ASSERT_EQUAL(Session::CLOSE_OVERSIZE, g_s.closeReason());
}

// Replays the golden client stream up to and including frame `last`, 1 s apart.
static void replay(int last) {
    noiseHandshake();
    for (int i = 0; i <= last; i++) feedFrame(i, (uint32_t)i * 1000u);
}
void test_noise_commands_dispatch_and_drop(void) {
    beginNoise();
    replay(F_SUBSCRIBE);
    TEST_ASSERT_TRUE(g_s.secure());
    TEST_ASSERT_TRUE(g_s.subscribed());
    // The option lists were copied at ListEntities: a changed source list must
    // not change what a select command is checked against.
    const char* other[] = {"Garage"};
    ha_ctl::buildOptions(&g_optSpeaker, other, nullptr, 1);
    for (int i = F_VOL42; i <= F_OVER; i++) feedFrame(i, (uint32_t)i * 1000u);
    TEST_ASSERT_FALSE(g_s.closed());
    TEST_ASSERT_EQUAL_INT(9, g_log.n);
    int k = 0;
    TEST_ASSERT_EQUAL_UINT8(ha_ctl::CMD_VOLUME, g_log.cmd[k].kind);
    TEST_ASSERT_EQUAL_INT32(42, g_log.cmd[k].arg);
    TEST_ASSERT_EQUAL_HEX32(0xDBFAFDD6, g_log.cmd[k++].key);
    TEST_ASSERT_EQUAL_UINT8(ha_ctl::CMD_ROOM_VOLUME, g_log.cmd[k].kind);
    TEST_ASSERT_EQUAL_UINT8(0, g_log.cmd[k].slot);
    TEST_ASSERT_EQUAL_INT32(30, g_log.cmd[k++].arg);
    TEST_ASSERT_EQUAL_UINT8(ha_ctl::CMD_SPEAKER_SELECT, g_log.cmd[k].kind);
    TEST_ASSERT_EQUAL_INT32(0, g_log.cmd[k].arg);
    TEST_ASSERT_EQUAL_UINT32(10, g_log.cmd[k].key);
    TEST_ASSERT_EQUAL_STRING("Kitchen", g_log.text[k++]);
    TEST_ASSERT_EQUAL_UINT8(ha_ctl::CMD_FAVORITE, g_log.cmd[k].kind);
    TEST_ASSERT_EQUAL_INT32(0, g_log.cmd[k].arg);
    TEST_ASSERT_EQUAL_HEX32(0xAAAA, g_log.cmd[k++].key);
    TEST_ASSERT_EQUAL_UINT8(ha_ctl::CMD_PLAY, g_log.cmd[k++].kind);   // button, paused
    TEST_ASSERT_EQUAL_UINT8(ha_ctl::CMD_NEXT, g_log.cmd[k++].kind);   // pause button is a no-op
    TEST_ASSERT_EQUAL_UINT8(ha_ctl::CMD_PLAY, g_log.cmd[k++].kind);   // media_player PLAY
    TEST_ASSERT_EQUAL_UINT8(ha_ctl::CMD_VOLUME, g_log.cmd[k].kind);
    TEST_ASSERT_EQUAL_INT32(35, g_log.cmd[k++].arg);
    TEST_ASSERT_EQUAL_UINT8(ha_ctl::CMD_PLAY_MEDIA, g_log.cmd[k].kind);
    TEST_ASSERT_EQUAL_STRING("http://192.168.1.5:8123/a.mp3", g_log.text[k]);
    TEST_ASSERT_EQUAL_UINT32(9, g_s.acceptedCommands());
    TEST_ASSERT_EQUAL_UINT32(1, g_s.dropCount(ha_ctl::DROP_SLOT_UNUSED));
    TEST_ASSERT_EQUAL_UINT32(1, g_s.dropCount(ha_ctl::DROP_UNKNOWN_OPTION));
    // restart (not listed), announcement, switch
    TEST_ASSERT_EQUAL_UINT32(3, g_s.dropCount(ha_ctl::DROP_UNSUPPORTED));
    TEST_ASSERT_EQUAL_UINT32(2, g_s.dropCount(ha_ctl::DROP_BAD_ARG));   // NaN, 101
    TEST_ASSERT_EQUAL_UINT32(0, g_s.dropCount(ha_ctl::DROP_RATE));
    TEST_ASSERT_EQUAL_UINT32(0, g_s.dropCount(ha_ctl::DROP_NOT_SECURE));
    TEST_ASSERT_EQUAL_UINT32(0, g_s.refusedNotSecure());
}
void test_noise_restart_only_when_allowed(void) {
    beginNoise(true);
    replay(F_RESTART);
    TEST_ASSERT_EQUAL_INT(2 /* volume, room */ + 2 /* speaker, favorite */ + 2 /* play, next */ + 1,
                          g_log.n);
    TEST_ASSERT_EQUAL_UINT8(ha_ctl::CMD_RESTART, g_log.cmd[g_log.n - 1].kind);
    TEST_ASSERT_EQUAL_UINT32(0, g_s.dropCount(ha_ctl::DROP_UNSUPPORTED));
    TEST_ASSERT_TRUE(listed(E_RESTART, g_s.listFlags()));
}
void test_noise_playing_state_decides_play_and_pause(void) {
    beginNoise();
    g_snap.media_state = ha_ctl::MP_PLAYING;
    replay(F_PAUSE);
    // vol, room, speaker, favorite, then: play button is a no-op while playing,
    // pause button pauses.
    TEST_ASSERT_EQUAL_INT(5, g_log.n);
    TEST_ASSERT_EQUAL_UINT8(ha_ctl::CMD_PAUSE, g_log.cmd[4].kind);
}
void test_noise_dispatch_result_is_counted(void) {
    beginNoise();
    replay(F_SUBSCRIBE);
    g_forced = ha_ctl::DROP_RING_FULL;
    feedFrame(F_VOL42, 5000);
    TEST_ASSERT_EQUAL_UINT32(0, g_s.acceptedCommands());
    TEST_ASSERT_EQUAL_UINT32(1, g_s.dropCount(ha_ctl::DROP_RING_FULL));
    TEST_ASSERT_EQUAL_UINT8(ha_ctl::DROP_RING_FULL, g_s.lastDrop());
    TEST_ASSERT_EQUAL_UINT32(HA_PUSH_MS, g_s.pushIntervalMs(5000));   // nothing accepted
}
void test_noise_without_command_sink_drops_disabled(void) {
    beginNoise();
    g_s.setCommandSink(CommandSink{nullptr, nullptr});
    replay(F_VOL42);
    TEST_ASSERT_EQUAL_UINT32(1, g_s.dropCount(ha_ctl::DROP_DISABLED));
    TEST_ASSERT_EQUAL_INT(0, g_log.n);
}
void test_noise_rate_limit_burst_ten(void) {
    beginNoise();
    noiseHandshake();
    for (int i = 0; i <= F_SUBSCRIBE; i++) feedFrame(i, 0);
    // 29 command messages at one instant: the bucket holds 10.
    for (int i = F_VOL42; i < s_c2s_count; i++) feedFrame(i, 0);
    TEST_ASSERT_EQUAL_UINT32(18, g_s.dropCount(ha_ctl::DROP_RATE));   // 28 charged messages (the switch is refused before the bucket), 10 pass
    // Frames 4..13 consumed the 10 tokens: volume, room1, room2 (slot_unused),
    // speaker, jazz, nope (unknown), play, pause (no-op), next, restart (unsupported).
    TEST_ASSERT_EQUAL_UINT32(6, g_s.acceptedCommands());
    TEST_ASSERT_FALSE(g_s.closed());
}
void test_noise_fast_push_cadence(void) {
    beginNoise();
    replay(F_SUBSCRIBE);
    TEST_ASSERT_EQUAL_UINT32(HA_PUSH_MS, g_s.pushIntervalMs(3000));
    feedFrame(F_VOL42, 5000);
    TEST_ASSERT_EQUAL_UINT32(1, g_s.acceptedCommands());
    TEST_ASSERT_EQUAL_UINT32(HA_FAST_PUSH_MS, g_s.pushIntervalMs(5000));
    TEST_ASSERT_EQUAL_UINT32(HA_FAST_PUSH_MS, g_s.pushIntervalMs(5000 + HA_FAST_WINDOW_MS - 1));
    TEST_ASSERT_EQUAL_UINT32(HA_PUSH_MS, g_s.pushIntervalMs(5000 + HA_FAST_WINDOW_MS));
    // The window follows the last accepted command.
    feedFrame(F_ROOM1, 7000);
    TEST_ASSERT_EQUAL_UINT32(HA_FAST_PUSH_MS, g_s.pushIntervalMs(9999));
    TEST_ASSERT_EQUAL_UINT32(HA_PUSH_MS, g_s.pushIntervalMs(10000));
}
void test_noise_fast_push_cadence_millis_wrap(void) {
    beginNoise();
    replay(F_SUBSCRIBE);
    feedFrame(F_VOL42, 0xFFFFFF00u);
    TEST_ASSERT_EQUAL_UINT32(HA_FAST_PUSH_MS, g_s.pushIntervalMs(0x000000F0u));
    TEST_ASSERT_EQUAL_UINT32(HA_PUSH_MS, g_s.pushIntervalMs(0xFFFFFF00u + HA_FAST_WINDOW_MS));
}
void test_noise_select_state_text_from_option_copy(void) {
    beginNoise();
    replay(F_SUBSCRIBE);
    g_snap.select_index[0] = 1;
    g_snap.select_index[1] = 0;
    Value v = g_s.valueFor(E_SPEAKER_SELECT);
    TEST_ASSERT_FALSE(v.missing);
    TEST_ASSERT_EQUAL_STRING("Living Room", v.text);
    TEST_ASSERT_EQUAL_UINT32(11, v.text_len);
    v = g_s.valueFor(E_FAVORITE_SELECT);
    TEST_ASSERT_EQUAL_STRING("Jazz", v.text);
    g_snap.select_index[0] = 2;   // beyond the copy
    TEST_ASSERT_TRUE(g_s.valueFor(E_SPEAKER_SELECT).missing);
    // The recent list is the placeholder "None": never selectable, never a state.
    TEST_ASSERT_TRUE(g_s.valueFor(E_RECENT_SELECT).missing);
}
void test_noise_listing_is_sealed_and_complete(void) {
    beginNoise(true, true);
    g_sink.mode = 2;
    g_sink.step = 7;
    noiseHandshake();
    feedFrame(F_HELLO, 0);
    feedFrame(F_PING, 0);
    feedFrame(F_LIST, 0);
    for (int i = 0; i < 4000 && g_s.hasPendingOutput(); i++) g_s.flush(sink(), 0);
    TEST_ASSERT_FALSE(g_s.hasPendingOutput());
    // server hello, message 2, hello response, ping response, N entities, done.
    int n = 0;
    for (int id = 0; id < E_COUNT; id++) n += listed(id, Flags{true, true, true});
    TEST_ASSERT_EQUAL_INT(E_COUNT - 0, n);   // debug + control + restart lists everything
    NoiseFrameParser p;
    int frames = 0;
    size_t last_frame_end = 0;
    for (size_t i = 0; i < g_sink.len; i++) {
        NoiseFrameParser::Status st = p.push(g_sink.buf[i]);
        TEST_ASSERT_TRUE(st == NoiseFrameParser::NEED_MORE || st == NoiseFrameParser::FRAME);
        if (st == NoiseFrameParser::FRAME) {
            frames++;
            last_frame_end = i + 1;
        }
    }
    TEST_ASSERT_EQUAL_UINT32(g_sink.len, last_frame_end);   // no stray bytes
    TEST_ASSERT_EQUAL_INT(2 + 2 + n + 1, frames);
    TEST_ASSERT_EQUAL_UINT32(0, g_s.sealFailures());
    TEST_ASSERT_FALSE(g_s.closed());
}
void test_noise_states_after_subscribe(void) {
    beginNoise();
    replay(F_SUBSCRIBE);
    NoiseFrameParser p;
    int frames = 0;
    for (size_t i = 0; i < g_sink.len; i++)
        if (p.push(g_sink.buf[i]) == NoiseFrameParser::FRAME) frames++;
    int states = 0, listedN = 0;
    for (int id = 0; id < E_COUNT; id++) {
        if (!listed(id, Flags{false, true, false})) continue;
        listedN++;
        states += hasState(id);
    }
    // server hello, msg 2, hello resp, ping resp, list + done, states.
    TEST_ASSERT_EQUAL_INT(4 + listedN + 1 + states, frames);
    // The golden stream sent one frame per request, so every output frame was sealed.
    TEST_ASSERT_EQUAL_UINT32(0, g_s.sealFailures());
}

// -- Security invariant: no command reaches the callback unless secure && control
static void plainCommandFrame(uint32_t type) {
    const uint8_t body[] = {0x0D, 0x3F, 0x22, 0xE0, 0x4A};   // key only
    sendMsg(type, body, sizeof(body));
}
static void expectPlaintextRefused(uint32_t type, bool debug) {
    memset(&g_log, 0, sizeof(g_log));
    g_forced = ha_ctl::DROP_NONE;
    g_s.begin(debug, kId);
    g_s.setSnapshot(&g_snap);
    g_s.setCommandSink(CommandSink{logFn, nullptr});
    send(kHelloReq, sizeof(kHelloReq));
    collect();
    plainCommandFrame(type);
    TEST_ASSERT_EQUAL_INT(0, g_log.n);
    TEST_ASSERT_EQUAL_UINT32(1, g_s.refusedNotSecure());
    TEST_ASSERT_EQUAL_UINT32(0, g_s.acceptedCommands());
    TEST_ASSERT_EQUAL_UINT32(1, g_s.dropCount(ha_ctl::DROP_NOT_SECURE));
    TEST_ASSERT_FALSE(g_s.closed());
    TEST_ASSERT_EQUAL_INT(0, collect());   // no reply, as before
    TEST_ASSERT_EQUAL_INT(0, g_s.protocolErrors());
}
void test_plaintext_session_refuses_every_command_type(void) {
    const uint32_t types[] = {MSG_NUMBER_COMMAND, MSG_SELECT_COMMAND, MSG_BUTTON_COMMAND,
                              MSG_MEDIA_PLAYER_COMMAND, MSG_SWITCH_COMMAND};
    for (uint32_t t : types) {
        expectPlaintextRefused(t, false);
        expectPlaintextRefused(t, true);
    }
    // Message ids from api.proto, not only the enum names.
    TEST_ASSERT_EQUAL_UINT32(51, MSG_NUMBER_COMMAND);
    TEST_ASSERT_EQUAL_UINT32(54, MSG_SELECT_COMMAND);
    TEST_ASSERT_EQUAL_UINT32(62, MSG_BUTTON_COMMAND);
    TEST_ASSERT_EQUAL_UINT32(65, MSG_MEDIA_PLAYER_COMMAND);
    TEST_ASSERT_EQUAL_UINT32(33, MSG_SWITCH_COMMAND);
}
void test_plaintext_session_lists_no_control_entities(void) {
    g_s.begin(true, kId);
    g_s.setSnapshot(&g_snap);
    send(kHelloReq, sizeof(kHelloReq));
    collect();
    sendMsg(MSG_LIST_ENTITIES_REQ);
    int n = collect();
    TEST_ASSERT_EQUAL_INT(46 + 1, n);
    for (int i = 0; i < n - 1; i++) {
        uint32_t t = g_frames[i].type;
        TEST_ASSERT_TRUE(t == MSG_LIST_TEXT || t == MSG_LIST_BINARY || t == MSG_LIST_SENSOR);
    }
    TEST_ASSERT_FALSE(g_s.noiseMode());
    TEST_ASSERT_FALSE(g_s.controlAllowed());
}
void test_secure_flag_needs_first_decrypted_frame(void) {
    beginNoise();
    noiseHandshake();
    TEST_ASSERT_FALSE(g_s.secure());
    TEST_ASSERT_FALSE(listed(E_SONOS, g_s.listFlags()));
    feedFrame(F_HELLO, 0);
    TEST_ASSERT_TRUE(g_s.secure());
    TEST_ASSERT_TRUE(listed(E_SONOS, g_s.listFlags()));
}

int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_entity_counts);
    RUN_TEST(test_entity_keys_unique_and_fnv1);
    RUN_TEST(test_entity_keys_match_design);
    RUN_TEST(test_entity_categories);
    RUN_TEST(test_copy_text_bounded_utf8);
    RUN_TEST(test_value_of_rounds_memory_to_kb);
    RUN_TEST(test_value_of_telemetry_entities);
    RUN_TEST(test_valid_mask_is_96_bit);
    RUN_TEST(test_new_entities_keep_existing_ids);
    RUN_TEST(test_push_first_always);
    RUN_TEST(test_push_text_change_with_spacing);
    RUN_TEST(test_push_rssi_deadband);
    RUN_TEST(test_push_uptime_every_minute);
    RUN_TEST(test_push_memory_rounded_and_spaced);
    RUN_TEST(test_push_stack_and_counters_on_change);
    RUN_TEST(test_push_missing_transitions);
    RUN_TEST(test_push_millis_wraparound);
    RUN_TEST(test_build_hello_response);
    RUN_TEST(test_build_device_info);
    RUN_TEST(test_build_list_sensor);
    RUN_TEST(test_build_list_text);
    RUN_TEST(test_build_list_binary);
    RUN_TEST(test_build_states);
    RUN_TEST(test_build_text_state_250_bytes_fits);
    RUN_TEST(test_session_full_flow_basic);
    RUN_TEST(test_session_debug_lists_all);
    RUN_TEST(test_session_states_without_snapshot_are_missing);
    RUN_TEST(test_session_whole_handshake_in_one_buffer_byte_at_a_time);
    RUN_TEST(test_session_unknown_and_unsupported_skipped);
    RUN_TEST(test_session_eight_errors_close);
    RUN_TEST(test_session_errors_reset_by_valid_message);
    RUN_TEST(test_session_noise_closes);
    RUN_TEST(test_session_oversize_closes);
    RUN_TEST(test_session_bad_preamble_closes);
    RUN_TEST(test_session_deferred_sink_keeps_output);
    RUN_TEST(test_session_partial_sink_stream_intact);
    RUN_TEST(test_session_ping_flood_bounded);
    RUN_TEST(test_session_broken_link_closes);
    RUN_TEST(test_session_disconnect_after_queued_output);
    RUN_TEST(test_session_push_states_rules);
    RUN_TEST(test_session_push_before_subscribe_does_nothing);
    RUN_TEST(test_builders_match_api_pb2);
    RUN_TEST(test_state_builders_match_api_pb2);
    RUN_TEST(test_new_entity_keys_match_design);
    RUN_TEST(test_value_of_new_entities);
    RUN_TEST(test_push_media_player_and_select_fingerprints);
    RUN_TEST(test_noise_golden_replies);
    RUN_TEST(test_noise_golden_replies_byte_at_a_time);
    RUN_TEST(test_control_on_plaintext_client_rejected);
    RUN_TEST(test_plaintext_after_noise_handshake_refused);
    RUN_TEST(test_wrong_key_gets_mac_failure_frame);
    RUN_TEST(test_control_on_without_key_closes);
    RUN_TEST(test_noise_tampered_frame_closes);
    RUN_TEST(test_noise_oversize_frame_closes);
    RUN_TEST(test_noise_commands_dispatch_and_drop);
    RUN_TEST(test_noise_restart_only_when_allowed);
    RUN_TEST(test_noise_playing_state_decides_play_and_pause);
    RUN_TEST(test_noise_dispatch_result_is_counted);
    RUN_TEST(test_noise_without_command_sink_drops_disabled);
    RUN_TEST(test_noise_rate_limit_burst_ten);
    RUN_TEST(test_noise_fast_push_cadence);
    RUN_TEST(test_noise_fast_push_cadence_millis_wrap);
    RUN_TEST(test_noise_select_state_text_from_option_copy);
    RUN_TEST(test_noise_listing_is_sealed_and_complete);
    RUN_TEST(test_noise_states_after_subscribe);
    RUN_TEST(test_plaintext_session_refuses_every_command_type);
    RUN_TEST(test_plaintext_session_lists_no_control_entities);
    RUN_TEST(test_secure_flag_needs_first_decrypted_frame);
    return UNITY_END();
}
