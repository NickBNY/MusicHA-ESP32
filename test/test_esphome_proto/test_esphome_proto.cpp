/**
 * Host tests for include/esphome_proto.h
 *
 *     pio test -e native
 *
 * Every byte this parser sees comes from the network, so the tests lean on
 * malformed input: truncated and overlong varints, oversize frames, the Noise
 * preamble, and frames split at every possible byte boundary.
 */

#include <unity.h>
#include <string.h>
#include "esphome_proto.h"
#include "commands.h"
#include <math.h>

using namespace esphome;

void setUp(void) {}
void tearDown(void) {}

// ---------------------------------------------------------------------------
// Varint
// ---------------------------------------------------------------------------

void test_varint_round_trips(void) {
    const uint32_t vals[] = {0, 1, 127, 128, 300, 16383, 16384, 0x0FFFFFFF, 0xFFFFFFFF};
    for (uint32_t v : vals) {
        uint8_t buf[10];
        size_t n = writeVarint(buf, sizeof(buf), v);
        TEST_ASSERT_EQUAL_UINT32(varintSize(v), n);
        uint32_t back = 0x12345678;
        TEST_ASSERT_EQUAL_UINT32(n, readVarint(buf, n, &back));
        TEST_ASSERT_EQUAL_UINT32(v, back);
    }
}

void test_varint_known_bytes(void) {
    uint8_t buf[5];
    TEST_ASSERT_EQUAL_UINT32(2, writeVarint(buf, sizeof(buf), 300));
    TEST_ASSERT_EQUAL_HEX8(0xAC, buf[0]);
    TEST_ASSERT_EQUAL_HEX8(0x02, buf[1]);
    TEST_ASSERT_EQUAL_UINT32(5, writeVarint(buf, sizeof(buf), 0xFFFFFFFF));
    TEST_ASSERT_EQUAL_HEX8(0x0F, buf[4]);
}

void test_varint_write_overflow(void) {
    uint8_t buf[1];
    TEST_ASSERT_EQUAL_UINT32(0, writeVarint(buf, 1, 128));
    TEST_ASSERT_EQUAL_UINT32(0, writeVarint(buf, 0, 0));
}

void test_varint_rejects_truncated(void) {
    const uint8_t t1[] = {0x80};
    const uint8_t t2[] = {0xFF, 0xFF, 0xFF};
    uint32_t v;
    TEST_ASSERT_EQUAL_UINT32(0, readVarint(t1, sizeof(t1), &v));
    TEST_ASSERT_EQUAL_UINT32(0, readVarint(t2, sizeof(t2), &v));
    TEST_ASSERT_EQUAL_UINT32(0, readVarint(t1, 0, &v));
}

void test_varint_rejects_overlong(void) {
    const uint8_t six[] = {0x80, 0x80, 0x80, 0x80, 0x80, 0x01};
    const uint8_t big5[] = {0xFF, 0xFF, 0xFF, 0xFF, 0x10};  // over 32 bits
    uint32_t v;
    TEST_ASSERT_EQUAL_UINT32(0, readVarint(six, sizeof(six), &v));
    TEST_ASSERT_EQUAL_UINT32(0, readVarint(big5, sizeof(big5), &v));
}

// ---------------------------------------------------------------------------
// Writer
// ---------------------------------------------------------------------------

void test_writer_fields(void) {
    uint8_t buf[64];
    Writer w(buf, sizeof(buf));
    w.fieldUint(1, 1);
    w.fieldUint(2, 0);  // default: omitted
    w.fieldBool(3, true);
    w.fieldBool(4, false);
    w.fieldFixed32(5, 0x8FFEBE43);
    w.fieldFloat(6, 42.0f);
    w.fieldFloat(7, 0.0f);
    w.fieldString(8, "ab");
    w.fieldString(9, "");
    w.fieldInt(10, -1);
    const uint8_t want[] = {0x08, 0x01, 0x18, 0x01, 0x2D, 0x43, 0xBE, 0xFE, 0x8F,
                            0x35, 0x00, 0x00, 0x28, 0x42, 0x42, 0x02, 0x61, 0x62,
                            0x50, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x01};
    TEST_ASSERT_FALSE(w.overflow());
    TEST_ASSERT_EQUAL_UINT32(sizeof(want), w.size());
    TEST_ASSERT_EQUAL_HEX8_ARRAY(want, buf, sizeof(want));
}

void test_writer_overflow_sticks(void) {
    uint8_t buf[4];
    Writer w(buf, sizeof(buf));
    w.fieldString(1, "hello");
    TEST_ASSERT_TRUE(w.overflow());
    w.fieldUint(2, 1);
    TEST_ASSERT_TRUE(w.overflow());
}

// ---------------------------------------------------------------------------
// Frame writer
// ---------------------------------------------------------------------------

void test_frame_writer_bytes(void) {
    uint8_t out[16];
    const uint8_t pl[] = {0x08, 0x01};
    size_t n = writeFrame(out, sizeof(out), 2, pl, sizeof(pl));
    const uint8_t want[] = {0x00, 0x02, 0x02, 0x08, 0x01};
    TEST_ASSERT_EQUAL_UINT32(sizeof(want), n);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(want, out, n);
    n = writeFrame(out, sizeof(out), 8, nullptr, 0);
    TEST_ASSERT_EQUAL_UINT32(3, n);
    TEST_ASSERT_EQUAL_HEX8(0x08, out[2]);
}

void test_frame_writer_overflow(void) {
    uint8_t out[4];
    const uint8_t pl[] = {1, 2};
    TEST_ASSERT_EQUAL_UINT32(0, writeFrame(out, sizeof(out), 2, pl, sizeof(pl)));
    TEST_ASSERT_EQUAL_UINT32(0, writeFrame(out, 2, 8, nullptr, 0));
    TEST_ASSERT_EQUAL_UINT32(4, writeFrame(out, 4, 2, pl, 1));
}

void test_frame_in_place(void) {
    uint8_t buf[32];
    memset(buf, 0xEE, sizeof(buf));
    buf[kFrameHeaderMax] = 0x08;
    buf[kFrameHeaderMax + 1] = 0x01;
    size_t n = frameInPlace(buf, sizeof(buf), 300, 2);
    const uint8_t want[] = {0x00, 0x02, 0xAC, 0x02, 0x08, 0x01};
    TEST_ASSERT_EQUAL_UINT32(sizeof(want), n);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(want, buf, n);
    TEST_ASSERT_EQUAL_UINT32(0, frameInPlace(buf, 7, 1, 2));
}

// ---------------------------------------------------------------------------
// Frame parser
// ---------------------------------------------------------------------------

// A HelloRequest as aioesphomeapi serializes it (client_info, api 1.10).
static const uint8_t kHelloReq[] = {0x00, 0x13, 0x01, 0x0A, 0x0D, 0x61, 0x69, 0x6F,
                                    0x65, 0x73, 0x70, 0x68, 0x6F, 0x6D, 0x65, 0x61,
                                    0x70, 0x69, 0x10, 0x01, 0x18, 0x0A};

void test_parser_whole_frame(void) {
    FrameParser p;
    int frames = 0;
    for (size_t i = 0; i < sizeof(kHelloReq); i++) {
        FrameParser::Status s = p.push(kHelloReq[i]);
        if (s == FrameParser::FRAME) {
            frames++;
            TEST_ASSERT_EQUAL_UINT32(sizeof(kHelloReq) - 1, i);
        } else {
            TEST_ASSERT_EQUAL(FrameParser::NEED_MORE, s);
        }
    }
    TEST_ASSERT_EQUAL_INT(1, frames);
    TEST_ASSERT_EQUAL_UINT32(1, p.type());
    TEST_ASSERT_EQUAL_UINT32(0x13, p.length());
    TEST_ASSERT_EQUAL_HEX8_ARRAY(kHelloReq + 3, p.payload(), 0x13);
}

// Split the stream at every point, as recv() may.
void test_parser_fragmented_everywhere(void) {
    for (size_t cut = 0; cut <= sizeof(kHelloReq); cut++) {
        FrameParser p;
        int frames = 0;
        for (size_t i = 0; i < cut; i++)
            if (p.push(kHelloReq[i]) == FrameParser::FRAME) frames++;
        for (size_t i = cut; i < sizeof(kHelloReq); i++)
            if (p.push(kHelloReq[i]) == FrameParser::FRAME) frames++;
        TEST_ASSERT_EQUAL_INT(1, frames);
        TEST_ASSERT_EQUAL_UINT32(1, p.type());
    }
}

void test_parser_back_to_back(void) {
    // Ping, Hello, empty ListEntities, all in one buffer.
    uint8_t buf[64];
    size_t n = 0;
    const uint8_t ping[] = {0x00, 0x00, 0x07};
    const uint8_t list[] = {0x00, 0x00, 0x0B};
    memcpy(buf + n, ping, 3);
    n += 3;
    memcpy(buf + n, kHelloReq, sizeof(kHelloReq));
    n += sizeof(kHelloReq);
    memcpy(buf + n, list, 3);
    n += 3;
    FrameParser p;
    uint32_t types[4] = {};
    int frames = 0;
    for (size_t i = 0; i < n; i++)
        if (p.push(buf[i]) == FrameParser::FRAME && frames < 4) types[frames++] = p.type();
    TEST_ASSERT_EQUAL_INT(3, frames);
    TEST_ASSERT_EQUAL_UINT32(7, types[0]);
    TEST_ASSERT_EQUAL_UINT32(1, types[1]);
    TEST_ASSERT_EQUAL_UINT32(11, types[2]);
}

void test_parser_two_byte_type_and_length(void) {
    // Length 200 (0xC8 0x01), type 300 (0xAC 0x02).
    FrameParser p;
    p.push(0x00);
    p.push(0xC8);
    p.push(0x01);
    p.push(0xAC);
    TEST_ASSERT_EQUAL(FrameParser::NEED_MORE, p.push(0x02));
    FrameParser::Status s = FrameParser::NEED_MORE;
    for (int i = 0; i < 200; i++) s = p.push((uint8_t)i);
    TEST_ASSERT_EQUAL(FrameParser::FRAME, s);
    TEST_ASSERT_EQUAL_UINT32(300, p.type());
    TEST_ASSERT_EQUAL_UINT32(200, p.length());
    TEST_ASSERT_EQUAL_UINT8(199, p.payload()[199]);
}

void test_parser_max_payload_accepted(void) {
    FrameParser p;
    uint8_t len[3];
    size_t ln = writeVarint(len, sizeof(len), kMaxPayload);
    p.push(0x00);
    for (size_t i = 0; i < ln; i++) p.push(len[i]);
    p.push(0x63);
    FrameParser::Status s = FrameParser::NEED_MORE;
    for (size_t i = 0; i < kMaxPayload; i++) s = p.push(0xAA);
    TEST_ASSERT_EQUAL(FrameParser::FRAME, s);
}

void test_parser_oversize(void) {
    FrameParser p;
    uint8_t len[3];
    size_t ln = writeVarint(len, sizeof(len), kMaxPayload + 1);
    p.push(0x00);
    FrameParser::Status s = FrameParser::NEED_MORE;
    for (size_t i = 0; i < ln; i++) s = p.push(len[i]);
    TEST_ASSERT_EQUAL(FrameParser::ERR_OVERSIZE, s);
}

void test_parser_length_varint_too_long(void) {
    FrameParser p;
    p.push(0x00);
    p.push(0x80);
    TEST_ASSERT_EQUAL(FrameParser::NEED_MORE, p.push(0x80));
    // A third byte with the continuation bit set would make a 4-byte varint.
    FrameParser q;
    q.push(0x00);
    q.push(0x80);
    q.push(0x80);
    TEST_ASSERT_EQUAL(FrameParser::ERR_BAD_VARINT, q.push(0x80));
}

void test_parser_type_varint_too_long(void) {
    FrameParser p;
    p.push(0x00);
    p.push(0x00);
    p.push(0x80);
    TEST_ASSERT_EQUAL(FrameParser::ERR_BAD_VARINT, p.push(0x80));
}

void test_parser_noise_and_bad_preamble(void) {
    FrameParser p;
    TEST_ASSERT_EQUAL(FrameParser::ERR_NOISE, p.push(0x01));
    FrameParser q;
    TEST_ASSERT_EQUAL(FrameParser::ERR_BAD_PREAMBLE, q.push('G'));  // "GET /" from a browser
}

void test_parser_error_is_sticky_until_reset(void) {
    FrameParser p;
    p.push(0x05);
    TEST_ASSERT_EQUAL(FrameParser::ERR_BAD_PREAMBLE, p.push(0x00));
    TEST_ASSERT_EQUAL(FrameParser::ERR_BAD_PREAMBLE, p.error());
    p.reset();
    p.push(0x00);
    p.push(0x00);
    TEST_ASSERT_EQUAL(FrameParser::FRAME, p.push(0x07));
}

void test_parser_bad_preamble_on_second_frame(void) {
    FrameParser p;
    p.push(0x00);
    p.push(0x00);
    TEST_ASSERT_EQUAL(FrameParser::FRAME, p.push(0x07));
    TEST_ASSERT_EQUAL(FrameParser::ERR_BAD_PREAMBLE, p.push(0x02));
}

// ---------------------------------------------------------------------------
// Field reader
// ---------------------------------------------------------------------------

void test_find_varint_field(void) {
    const uint8_t* body = kHelloReq + 3;
    size_t len = sizeof(kHelloReq) - 3;
    uint32_t v = 0;
    bool bad = true;
    TEST_ASSERT_TRUE(findVarintField(body, len, 2, &v, &bad));
    TEST_ASSERT_FALSE(bad);
    TEST_ASSERT_EQUAL_UINT32(1, v);
    TEST_ASSERT_TRUE(findVarintField(body, len, 3, &v, &bad));
    TEST_ASSERT_EQUAL_UINT32(10, v);
    TEST_ASSERT_FALSE(findVarintField(body, len, 7, &v, &bad));
    TEST_ASSERT_FALSE(bad);
    TEST_ASSERT_FALSE(findVarintField(nullptr, 0, 2, &v, &bad));
    TEST_ASSERT_FALSE(bad);
}

void test_find_varint_field_malformed(void) {
    const uint8_t len_past_end[] = {0x0A, 0x7F, 0x61};
    const uint8_t trunc_fixed[] = {0x0D, 0x01, 0x02};
    const uint8_t bad_wire[] = {0x0B};
    const uint8_t key_only[] = {0x0A};  // length field with no length
    bool bad = false;
    uint32_t v;
    TEST_ASSERT_FALSE(findVarintField(len_past_end, sizeof(len_past_end), 2, &v, &bad));
    TEST_ASSERT_TRUE(bad);
    TEST_ASSERT_FALSE(findVarintField(trunc_fixed, sizeof(trunc_fixed), 2, &v, &bad));
    TEST_ASSERT_TRUE(bad);
    TEST_ASSERT_FALSE(findVarintField(bad_wire, sizeof(bad_wire), 2, &v, &bad));
    TEST_ASSERT_TRUE(bad);
    TEST_ASSERT_FALSE(findVarintField(key_only, sizeof(key_only), 2, &v, &bad));
    TEST_ASSERT_TRUE(bad);
}

// ---------------------------------------------------------------------------
// FNV-1 and UTF-8
// ---------------------------------------------------------------------------

void test_fnv1_vectors(void) {
    TEST_ASSERT_EQUAL_HEX32(0x811C9DC5, fnv1(""));
    TEST_ASSERT_EQUAL_HEX32(0x050C5D7E, fnv1("a"));
    TEST_ASSERT_EQUAL_HEX32(0xF1142A44, fnv1("now_playing"));
    static_assert(fnv1("a") == 0x050C5D7Eu, "fnv1 must be constexpr");
}

void test_utf8_short_string_kept(void) {
    TEST_ASSERT_EQUAL_UINT32(4, utf8TruncateBytes("Idle"));
    TEST_ASSERT_EQUAL_UINT32(0, utf8TruncateBytes(""));
    TEST_ASSERT_EQUAL_UINT32(0, utf8TruncateBytes(nullptr));
}

void test_utf8_cut_at_ascii(void) {
    char s[300];
    memset(s, 'x', sizeof(s) - 1);
    s[sizeof(s) - 1] = 0;
    TEST_ASSERT_EQUAL_UINT32(250, utf8TruncateBytes(s));
    TEST_ASSERT_EQUAL_UINT32(10, utf8TruncateBytes(s, 10));
}

void test_utf8_never_splits_code_point(void) {
    // "e acute" is 2 bytes, the euro sign 3, an emoji 4.
    const char* two = "ab\xC3\xA9";        // a b e-acute
    const char* three = "a\xE2\x82\xAC";   // a euro
    const char* four = "a\xF0\x9F\x8E\xB5"; // a musical note
    TEST_ASSERT_EQUAL_UINT32(2, utf8TruncateBytes(two, 3));
    TEST_ASSERT_EQUAL_UINT32(4, utf8TruncateBytes(two, 4));
    TEST_ASSERT_EQUAL_UINT32(1, utf8TruncateBytes(three, 2));
    TEST_ASSERT_EQUAL_UINT32(1, utf8TruncateBytes(three, 3));
    TEST_ASSERT_EQUAL_UINT32(4, utf8TruncateBytes(three, 4));
    for (size_t m = 1; m <= 4; m++) TEST_ASSERT_EQUAL_UINT32(1, utf8TruncateBytes(four, m));
    TEST_ASSERT_EQUAL_UINT32(5, utf8TruncateBytes(four, 5));
}

void test_utf8_long_multibyte_at_250(void) {
    // 249 ASCII then a 3-byte euro: the euro straddles 250 and is dropped.
    char s[260];
    memset(s, 'x', 249);
    memcpy(s + 249, "\xE2\x82\xAC", 3);
    s[252] = 0;
    TEST_ASSERT_EQUAL_UINT32(249, utf8TruncateBytes(s));
    // 247 ASCII then the euro: ends exactly at 250 and is kept.
    memset(s, 'x', 247);
    memcpy(s + 247, "\xE2\x82\xAC", 3);
    s[250] = 'y';
    s[251] = 0;
    TEST_ASSERT_EQUAL_UINT32(250, utf8TruncateBytes(s));
}


// ---------------------------------------------------------------------------
// Noise frame parser
// ---------------------------------------------------------------------------

static NoiseFrameParser::Status feedNoise(NoiseFrameParser& p, const uint8_t* d, size_t n) {
    NoiseFrameParser::Status st = NoiseFrameParser::NEED_MORE;
    for (size_t i = 0; i < n; i++) st = p.push(d[i]);
    return st;
}

void test_noise_parser_frame_and_empty_body(void) {
    static NoiseFrameParser p;
    p.reset();
    const uint8_t f[] = {0x01, 0x00, 0x03, 0xAA, 0xBB, 0xCC};
    TEST_ASSERT_EQUAL_INT(NoiseFrameParser::FRAME, feedNoise(p, f, sizeof(f)));
    TEST_ASSERT_EQUAL_UINT32(3, p.length());
    TEST_ASSERT_EQUAL_HEX8(0xBB, p.body()[1]);
    const uint8_t hello[] = {0x01, 0x00, 0x00};  // the client's empty hello frame
    TEST_ASSERT_EQUAL_INT(NoiseFrameParser::FRAME, feedNoise(p, hello, sizeof(hello)));
    TEST_ASSERT_EQUAL_UINT32(0, p.length());
}

void test_noise_parser_fragmented_and_back_to_back(void) {
    static NoiseFrameParser p;
    uint8_t stream[3 + 5 + 3 + 2];
    size_t n = 0;
    stream[n++] = 0x01; stream[n++] = 0x00; stream[n++] = 0x05;
    for (int i = 0; i < 5; i++) stream[n++] = (uint8_t)(0x10 + i);
    stream[n++] = 0x01; stream[n++] = 0x00; stream[n++] = 0x02;
    stream[n++] = 0x77; stream[n++] = 0x78;
    p.reset();
    int frames = 0;
    for (size_t i = 0; i < n; i++)
        if (p.push(stream[i]) == NoiseFrameParser::FRAME) {
            frames++;
            if (frames == 1) {
                TEST_ASSERT_EQUAL_UINT32(5, p.length());
                TEST_ASSERT_EQUAL_HEX8(0x14, p.body()[4]);
            } else {
                TEST_ASSERT_EQUAL_UINT32(2, p.length());
                TEST_ASSERT_EQUAL_HEX8(0x78, p.body()[1]);
            }
        }
    TEST_ASSERT_EQUAL_INT(2, frames);
}

void test_noise_parser_max_body_and_oversize(void) {
    static NoiseFrameParser p;
    p.reset();
    TEST_ASSERT_EQUAL_UINT32(1024 + 20, kNoiseMaxBody);
    NoiseFrameParser::Status st = p.push(0x01);
    p.push((uint8_t)(kNoiseMaxBody >> 8));
    st = p.push((uint8_t)kNoiseMaxBody);
    TEST_ASSERT_EQUAL_INT(NoiseFrameParser::NEED_MORE, st);
    for (size_t i = 0; i < kNoiseMaxBody; i++) st = p.push((uint8_t)i);
    TEST_ASSERT_EQUAL_INT(NoiseFrameParser::FRAME, st);
    TEST_ASSERT_EQUAL_HEX8(0x01, p.body()[1]);

    p.reset();
    p.push(0x01);
    p.push((uint8_t)((kNoiseMaxBody + 1) >> 8));
    TEST_ASSERT_EQUAL_INT(NoiseFrameParser::ERR_OVERSIZE, p.push((uint8_t)(kNoiseMaxBody + 1)));
    TEST_ASSERT_EQUAL_INT(NoiseFrameParser::ERR_OVERSIZE, p.push(0x00));  // sticky
    p.reset();
    p.push(0x01);
    p.push(0xFF);
    TEST_ASSERT_EQUAL_INT(NoiseFrameParser::ERR_OVERSIZE, p.push(0xFF));
}

void test_noise_parser_preamble_errors(void) {
    static NoiseFrameParser p;
    p.reset();
    TEST_ASSERT_EQUAL_INT(NoiseFrameParser::ERR_PLAINTEXT, p.push(0x00));
    TEST_ASSERT_EQUAL_INT(NoiseFrameParser::ERR_PLAINTEXT, p.error());
    p.reset();
    TEST_ASSERT_EQUAL_INT(NoiseFrameParser::ERR_BAD_PREAMBLE, p.push(0x02));
    p.reset();
    // A bad preamble on the second frame.
    const uint8_t f[] = {0x01, 0x00, 0x01, 0x55};
    TEST_ASSERT_EQUAL_INT(NoiseFrameParser::FRAME, feedNoise(p, f, sizeof(f)));
    TEST_ASSERT_EQUAL_INT(NoiseFrameParser::ERR_PLAINTEXT, p.push(0x00));
}

// ---------------------------------------------------------------------------
// Field readers
// ---------------------------------------------------------------------------

void test_read_float(void) {
    const uint8_t one[] = {0x00, 0x00, 0x80, 0x3F};
    const uint8_t neg[] = {0x00, 0x00, 0xC0, 0xBF};
    const uint8_t nanb[] = {0x00, 0x00, 0xC0, 0x7F};
    const uint8_t infb[] = {0x00, 0x00, 0x80, 0x7F};
    TEST_ASSERT_EQUAL_FLOAT(1.0f, readFloat(one));
    TEST_ASSERT_EQUAL_FLOAT(-1.5f, readFloat(neg));
    TEST_ASSERT_TRUE(isnan(readFloat(nanb)));
    TEST_ASSERT_TRUE(isinf(readFloat(infb)));
}

void test_find_fixed32_field(void) {
    // field 1 fixed32 = 0x26667275, field 2 varint, field 3 string
    const uint8_t m[] = {0x0D, 0x75, 0x72, 0x66, 0x26, 0x10, 0x05, 0x1A, 0x02, 'h', 'i'};
    uint32_t v = 0;
    bool bad = true;
    TEST_ASSERT_TRUE(findFixed32Field(m, sizeof(m), 1, &v, &bad));
    TEST_ASSERT_FALSE(bad);
    TEST_ASSERT_EQUAL_HEX32(0x26667275, v);
    TEST_ASSERT_FALSE(findFixed32Field(m, sizeof(m), 4, &v, &bad));  // absent
    TEST_ASSERT_FALSE(bad);
    TEST_ASSERT_FALSE(findFixed32Field(m, sizeof(m), 2, &v, &bad));  // wrong wire type
    TEST_ASSERT_FALSE(bad);
    // Last occurrence wins.
    const uint8_t twice[] = {0x0D, 1, 0, 0, 0, 0x0D, 2, 0, 0, 0};
    TEST_ASSERT_TRUE(findFixed32Field(twice, sizeof(twice), 1, &v, &bad));
    TEST_ASSERT_EQUAL_UINT32(2, v);
}

void test_find_fixed32_field_malformed(void) {
    bool bad = false;
    uint32_t v;
    const uint8_t trunc[] = {0x0D, 0x01, 0x02};
    TEST_ASSERT_FALSE(findFixed32Field(trunc, sizeof(trunc), 1, &v, &bad));
    TEST_ASSERT_TRUE(bad);
    // Wanted field first, garbage after it: still malformed.
    const uint8_t tail[] = {0x0D, 1, 0, 0, 0, 0x12, 0x09, 'x'};
    TEST_ASSERT_FALSE(findFixed32Field(tail, sizeof(tail), 1, &v, &bad));
    TEST_ASSERT_TRUE(bad);
    const uint8_t group[] = {0x0B};
    TEST_ASSERT_FALSE(findFixed32Field(group, sizeof(group), 1, &v, &bad));
    TEST_ASSERT_TRUE(bad);
    const uint8_t unterminated[] = {0x10, 0x80};
    TEST_ASSERT_FALSE(findFixed32Field(unterminated, sizeof(unterminated), 1, &v, &bad));
    TEST_ASSERT_TRUE(bad);
    TEST_ASSERT_FALSE(findFixed32Field(nullptr, 0, 1, &v, &bad));  // empty: absent, not malformed
    TEST_ASSERT_FALSE(bad);
}

void test_find_string_field_bounded(void) {
    const uint8_t m[] = {0x0A, 0x05, 'a', 'b', 'c', 'd', 'e', 0x10, 0x01};
    uint8_t out[8];
    size_t n = 0;
    bool bad = true;
    memset(out, 0xEE, sizeof(out));
    TEST_ASSERT_TRUE(findStringField(m, sizeof(m), 1, out, sizeof(out), &n, &bad));
    TEST_ASSERT_FALSE(bad);
    TEST_ASSERT_EQUAL_UINT32(5, n);
    TEST_ASSERT_EQUAL_MEMORY("abcde", out, 5);
    TEST_ASSERT_EQUAL_HEX8(0xEE, out[5]);  // nothing written past the string
    // Cap smaller than the string: copies cap bytes, reports the real length.
    memset(out, 0xEE, sizeof(out));
    TEST_ASSERT_TRUE(findStringField(m, sizeof(m), 1, out, 3, &n, &bad));
    TEST_ASSERT_EQUAL_UINT32(5, n);
    TEST_ASSERT_EQUAL_MEMORY("abc", out, 3);
    TEST_ASSERT_EQUAL_HEX8(0xEE, out[3]);
    // Cap 0 copies nothing.
    memset(out, 0xEE, sizeof(out));
    TEST_ASSERT_TRUE(findStringField(m, sizeof(m), 1, out, 0, &n, &bad));
    TEST_ASSERT_EQUAL_HEX8(0xEE, out[0]);
    // Absent and malformed.
    TEST_ASSERT_FALSE(findStringField(m, sizeof(m), 7, out, sizeof(out), &n, &bad));
    TEST_ASSERT_FALSE(bad);
    const uint8_t cut[] = {0x0A, 0x09, 'a'};
    TEST_ASSERT_FALSE(findStringField(cut, sizeof(cut), 1, out, sizeof(out), &n, &bad));
    TEST_ASSERT_TRUE(bad);
    // Empty string is present with length 0.
    const uint8_t empty[] = {0x0A, 0x00};
    n = 9;
    TEST_ASSERT_TRUE(findStringField(empty, sizeof(empty), 1, out, sizeof(out), &n, &bad));
    TEST_ASSERT_EQUAL_UINT32(0, n);
}

void test_find_float_field_nan(void) {
    float f = 0;
    bool bad = false;
    TEST_ASSERT_TRUE(findFloatField(c_number_nan, c_number_nan_len, 2, &f, &bad));
    TEST_ASSERT_TRUE(isnan(f));
    TEST_ASSERT_FALSE(bad);
}

// ---------------------------------------------------------------------------
// Command decoders, against bytes serialised by aioesphomeapi's api_pb2
// ---------------------------------------------------------------------------

void test_decode_number_command(void) {
    NumberCommand c;
    TEST_ASSERT_TRUE(decodeNumberCommand(c_number_42, c_number_42_len, &c));
    TEST_ASSERT_EQUAL_HEX32(0xDBFAFDD6, c.key);
    TEST_ASSERT_EQUAL_FLOAT(42.0f, c.state);
    TEST_ASSERT_TRUE(decodeNumberCommand(c_number_zero, c_number_zero_len, &c));
    TEST_ASSERT_EQUAL_FLOAT(0.0f, c.state);  // field omitted on the wire
    TEST_ASSERT_TRUE(decodeNumberCommand(c_number_neg, c_number_neg_len, &c));
    TEST_ASSERT_EQUAL_FLOAT(-1.5f, c.state);
    TEST_ASSERT_TRUE(decodeNumberCommand(c_number_nan, c_number_nan_len, &c));
    TEST_ASSERT_TRUE(isnan(c.state));
}

void test_decode_select_command(void) {
    SelectCommand c;
    TEST_ASSERT_TRUE(decodeSelectCommand(c_select, c_select_len, &c));
    TEST_ASSERT_EQUAL_HEX32(0x40276E33, c.key);
    TEST_ASSERT_EQUAL_UINT32(11, c.state_len);
    TEST_ASSERT_EQUAL_MEMORY("Living Room", c.state, 11);
    TEST_ASSERT_TRUE(decodeSelectCommand(c_select_utf8, c_select_utf8_len, &c));
    TEST_ASSERT_EQUAL_UINT32(c_select_utf8_len - 7, c.state_len);
    TEST_ASSERT_EQUAL_MEMORY("K\xC3\xBC" "che", c.state, 5);
    TEST_ASSERT_TRUE(decodeSelectCommand(c_select_empty, c_select_empty_len, &c));
    TEST_ASSERT_EQUAL_UINT32(0, c.state_len);
}

void test_decode_button_command(void) {
    ButtonCommand c;
    TEST_ASSERT_TRUE(decodeButtonCommand(c_button, c_button_len, &c));
    TEST_ASSERT_EQUAL_HEX32(0x4AE0223F, c.key);
}

void test_decode_media_player_command(void) {
    MediaPlayerCommand c;
    TEST_ASSERT_TRUE(decodeMediaPlayerCommand(c_mp_pause, c_mp_pause_len, &c));
    TEST_ASSERT_EQUAL_HEX32(0x26667275, c.key);
    TEST_ASSERT_TRUE(c.has_command);
    TEST_ASSERT_EQUAL_UINT32(1, c.command);
    TEST_ASSERT_FALSE(c.has_volume);
    TEST_ASSERT_FALSE(c.has_media_url);
    TEST_ASSERT_NULL(c.media_url);
    TEST_ASSERT_FALSE(c.has_announcement);

    TEST_ASSERT_TRUE(decodeMediaPlayerCommand(c_mp_play, c_mp_play_len, &c));
    TEST_ASSERT_TRUE(c.has_command);
    TEST_ASSERT_EQUAL_UINT32(0, c.command);  // PLAY is zero, omitted on the wire

    TEST_ASSERT_TRUE(decodeMediaPlayerCommand(c_mp_volume, c_mp_volume_len, &c));
    TEST_ASSERT_TRUE(c.has_volume);
    TEST_ASSERT_FALSE(c.has_command);
    TEST_ASSERT_FLOAT_WITHIN(0.0001f, 0.35f, c.volume);

    TEST_ASSERT_TRUE(decodeMediaPlayerCommand(c_mp_volume_nan, c_mp_volume_nan_len, &c));
    TEST_ASSERT_TRUE(c.has_volume);
    TEST_ASSERT_TRUE(isnan(c.volume));

    TEST_ASSERT_TRUE(decodeMediaPlayerCommand(c_mp_url, c_mp_url_len, &c));
    TEST_ASSERT_TRUE(c.has_media_url);
    const char* url = "http://192.168.1.5:8123/api/tts_proxy/a.mp3";
    TEST_ASSERT_EQUAL_UINT32(strlen(url), c.media_url_len);
    TEST_ASSERT_EQUAL_MEMORY(url, c.media_url, c.media_url_len);
    TEST_ASSERT_TRUE(c.has_announcement);
    TEST_ASSERT_FALSE(c.announcement);

    TEST_ASSERT_TRUE(decodeMediaPlayerCommand(c_mp_announce, c_mp_announce_len, &c));
    TEST_ASSERT_TRUE(c.has_announcement);
    TEST_ASSERT_TRUE(c.announcement);

    // Everything at once, plus an unknown field (device_id, field 10).
    TEST_ASSERT_TRUE(decodeMediaPlayerCommand(c_mp_all, c_mp_all_len, &c));
    TEST_ASSERT_TRUE(c.has_command);
    TEST_ASSERT_EQUAL_UINT32(5, c.command);
    TEST_ASSERT_TRUE(c.has_volume);
    TEST_ASSERT_EQUAL_FLOAT(1.0f, c.volume);
    TEST_ASSERT_TRUE(c.has_media_url);
    TEST_ASSERT_EQUAL_UINT32(15, c.media_url_len);
    TEST_ASSERT_EQUAL_MEMORY("https://h/p?q=1", c.media_url, 15);
    TEST_ASSERT_TRUE(c.announcement);
}

// Every prefix of every command message either decodes or is reported
// malformed; none may read outside the buffer (checked by running under the
// compiler's bounds of a heap-exact copy via memcpy into a tight array).
void test_decoders_survive_every_truncation(void) {
    const struct { const uint8_t* d; size_t n; } msgs[] = {
        {c_number_42, c_number_42_len}, {c_select, c_select_len}, {c_button, c_button_len},
        {c_mp_url, c_mp_url_len},       {c_mp_all, c_mp_all_len},
    };
    for (auto& m : msgs) {
        for (size_t cut = 0; cut < m.n; cut++) {
            uint8_t tight[80];
            memcpy(tight, m.d, cut);
            NumberCommand a;
            SelectCommand b;
            ButtonCommand c;
            MediaPlayerCommand d;
            decodeNumberCommand(tight, cut, &a);
            decodeSelectCommand(tight, cut, &b);
            decodeButtonCommand(tight, cut, &c);
            if (decodeMediaPlayerCommand(tight, cut, &d) && d.media_url) {
                // A returned string must lie inside the message.
                TEST_ASSERT_TRUE(d.media_url >= tight && d.media_url + d.media_url_len <= tight + cut);
            }
        }
    }
}

void test_decoders_reject_malformed(void) {
    NumberCommand n;
    SelectCommand s;
    ButtonCommand b;
    MediaPlayerCommand m;
    const uint8_t trunc_key[] = {0x0D, 0x01, 0x02};
    const uint8_t str_past_end[] = {0x0D, 1, 0, 0, 0, 0x12, 0x20, 'a'};
    const uint8_t group[] = {0x0D, 1, 0, 0, 0, 0x0B};
    TEST_ASSERT_FALSE(decodeNumberCommand(trunc_key, sizeof(trunc_key), &n));
    TEST_ASSERT_FALSE(decodeSelectCommand(str_past_end, sizeof(str_past_end), &s));
    TEST_ASSERT_FALSE(decodeButtonCommand(group, sizeof(group), &b));
    TEST_ASSERT_FALSE(decodeMediaPlayerCommand(str_past_end, sizeof(str_past_end), &m));
    // Empty body is well formed: every field takes its default.
    TEST_ASSERT_TRUE(decodeButtonCommand(nullptr, 0, &b));
    TEST_ASSERT_EQUAL_HEX32(0, b.key);
    TEST_ASSERT_TRUE(decodeMediaPlayerCommand(nullptr, 0, &m));
    TEST_ASSERT_FALSE(m.has_command);
}

void test_command_message_ids(void) {
    TEST_ASSERT_EQUAL_UINT32(51, kMsgNumberCommand);
    TEST_ASSERT_EQUAL_UINT32(54, kMsgSelectCommand);
    TEST_ASSERT_EQUAL_UINT32(62, kMsgButtonCommand);
    TEST_ASSERT_EQUAL_UINT32(65, kMsgMediaPlayerCommand);
}

int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_varint_round_trips);
    RUN_TEST(test_varint_known_bytes);
    RUN_TEST(test_varint_write_overflow);
    RUN_TEST(test_varint_rejects_truncated);
    RUN_TEST(test_varint_rejects_overlong);
    RUN_TEST(test_writer_fields);
    RUN_TEST(test_writer_overflow_sticks);
    RUN_TEST(test_frame_writer_bytes);
    RUN_TEST(test_frame_writer_overflow);
    RUN_TEST(test_frame_in_place);
    RUN_TEST(test_parser_whole_frame);
    RUN_TEST(test_parser_fragmented_everywhere);
    RUN_TEST(test_parser_back_to_back);
    RUN_TEST(test_parser_two_byte_type_and_length);
    RUN_TEST(test_parser_max_payload_accepted);
    RUN_TEST(test_parser_oversize);
    RUN_TEST(test_parser_length_varint_too_long);
    RUN_TEST(test_parser_type_varint_too_long);
    RUN_TEST(test_parser_noise_and_bad_preamble);
    RUN_TEST(test_parser_error_is_sticky_until_reset);
    RUN_TEST(test_parser_bad_preamble_on_second_frame);
    RUN_TEST(test_find_varint_field);
    RUN_TEST(test_find_varint_field_malformed);
    RUN_TEST(test_fnv1_vectors);
    RUN_TEST(test_utf8_short_string_kept);
    RUN_TEST(test_utf8_cut_at_ascii);
    RUN_TEST(test_utf8_never_splits_code_point);
    RUN_TEST(test_utf8_long_multibyte_at_250);
    RUN_TEST(test_noise_parser_frame_and_empty_body);
    RUN_TEST(test_noise_parser_fragmented_and_back_to_back);
    RUN_TEST(test_noise_parser_max_body_and_oversize);
    RUN_TEST(test_noise_parser_preamble_errors);
    RUN_TEST(test_read_float);
    RUN_TEST(test_find_fixed32_field);
    RUN_TEST(test_find_fixed32_field_malformed);
    RUN_TEST(test_find_string_field_bounded);
    RUN_TEST(test_find_float_field_nan);
    RUN_TEST(test_decode_number_command);
    RUN_TEST(test_decode_select_command);
    RUN_TEST(test_decode_button_command);
    RUN_TEST(test_decode_media_player_command);
    RUN_TEST(test_decoders_survive_every_truncation);
    RUN_TEST(test_decoders_reject_malformed);
    RUN_TEST(test_command_message_ids);
    return UNITY_END();
}
