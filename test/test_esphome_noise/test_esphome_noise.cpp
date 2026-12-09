/**
 * Host tests for include/esphome_noise.h
 *
 *     pio test -e native -f test_esphome_noise
 *
 * golden.h holds a full NNpsk0 conversation produced by noiseprotocol (the
 * library aioesphomeapi uses) with fixed ephemeral keys, so the responder is
 * checked byte for byte against the real client's peer.
 */
#include <unity.h>
#include <string.h>
#include "esphome_noise.h"
#include "esphome_proto.h"
#include "golden.h"

using namespace esphome;

void setUp(void) {}
void tearDown(void) {}

static const char* kName = "sonos-panel";
static const char* kMac = "AA:BB:CC:DD:EE:FF";

// Frame body of a golden frame (everything after preamble and len16).
#define BODY(arr) ((arr) + 3)
#define BODY_LEN(arr) (arr##_len - 3)

#define ASSERT_BYTES(expect, expect_len, actual, actual_len)       \
    do {                                                           \
        TEST_ASSERT_EQUAL_UINT32((expect_len), (actual_len));      \
        if (expect_len) TEST_ASSERT_EQUAL_HEX8_ARRAY((expect), (actual), (expect_len)); \
    } while (0)

static void startGolden(NoiseResponder& r) { r.begin(g_psk, g_resp_eph, kName, kMac); }

// Runs hello + msg1 and expects success.
static void handshake(NoiseResponder& r, const uint8_t* psk_msg1_body, size_t msg1_len) {
    uint8_t out[128];
    size_t n = 0;
    TEST_ASSERT_EQUAL_INT(NoiseResponder::E_NONE, r.step(BODY(g_client_hello), 0, out, sizeof(out), &n));
    ASSERT_BYTES(g_server_hello, g_server_hello_len, out, n);
    TEST_ASSERT_EQUAL_INT(NoiseResponder::E_NONE, r.step(psk_msg1_body, msg1_len, out, sizeof(out), &n));
    TEST_ASSERT_TRUE(r.secure());
}

void test_golden_handshake_bytes(void) {
    NoiseResponder r;
    startGolden(r);
    TEST_ASSERT_EQUAL_INT(NoiseResponder::P_WAIT_HELLO, r.phase());
    uint8_t out[128];
    size_t n = 0;
    TEST_ASSERT_EQUAL_INT(NoiseResponder::E_NONE, r.step(nullptr, 0, out, sizeof(out), &n));
    ASSERT_BYTES(g_server_hello, g_server_hello_len, out, n);
    TEST_ASSERT_EQUAL_INT(NoiseResponder::P_WAIT_MSG1, r.phase());
    TEST_ASSERT_EQUAL_INT(NoiseResponder::E_NONE, r.step(g_msg1, g_msg1_len, out, sizeof(out), &n));
    ASSERT_BYTES(g_msg2_frame, g_msg2_frame_len, out, n);
    TEST_ASSERT_EQUAL_INT(NoiseResponder::P_TRANSPORT, r.phase());
    TEST_ASSERT_EQUAL_UINT64(0, r.sendCounter());
    TEST_ASSERT_EQUAL_UINT64(0, r.recvCounter());
}

#define OPEN_C2S(r, i)                                                              \
    do {                                                                            \
        uint8_t buf_[1100];                                                         \
        memcpy(buf_, BODY(g_c2s_##i), BODY_LEN(g_c2s_##i));                         \
        uint16_t type_;                                                             \
        uint8_t* pl_;                                                               \
        size_t pn_;                                                                 \
        TEST_ASSERT_EQUAL_INT(NoiseResponder::E_NONE,                               \
                              (r).open(buf_, BODY_LEN(g_c2s_##i), &type_, &pl_, &pn_)); \
        TEST_ASSERT_EQUAL_UINT16(g_c2s_##i##_type, type_);                          \
        ASSERT_BYTES(g_c2s_##i##_payload, g_c2s_##i##_payload_len, pl_, pn_);       \
    } while (0)

#define SEAL_S2C(r, i)                                                              \
    do {                                                                            \
        uint8_t buf_[1100];                                                         \
        memcpy(buf_ + kSealHeader, g_s2c_##i##_payload, g_s2c_##i##_payload_len);   \
        size_t n_ = (r).seal(buf_, sizeof(buf_), g_s2c_##i##_type, g_s2c_##i##_payload_len); \
        ASSERT_BYTES(g_s2c_##i, g_s2c_##i##_len, buf_, n_);                         \
    } while (0)

void test_golden_transport_both_directions(void) {
    NoiseResponder r;
    startGolden(r);
    handshake(r, g_msg1, g_msg1_len);
    TEST_ASSERT_EQUAL_INT(4, g_c2s_count);
    TEST_ASSERT_EQUAL_INT(4, g_s2c_count);
    OPEN_C2S(r, 0);
    OPEN_C2S(r, 1);  // empty payload
    OPEN_C2S(r, 2);
    OPEN_C2S(r, 3);  // 1000-byte payload
    TEST_ASSERT_EQUAL_UINT64(4, r.recvCounter());
    SEAL_S2C(r, 0);
    SEAL_S2C(r, 1);  // empty payload
    SEAL_S2C(r, 2);
    SEAL_S2C(r, 3);  // 1024-byte payload, the largest
    TEST_ASSERT_EQUAL_UINT64(4, r.sendCounter());
}

void test_counters_increment_per_frame(void) {
    NoiseResponder r;
    startGolden(r);
    handshake(r, g_msg1, g_msg1_len);
    uint8_t buf[64];
    memset(buf + kSealHeader, 0x5a, 3);
    uint8_t first[64], second[64];
    size_t n1 = r.seal(buf, sizeof(buf), 7, 3);
    memcpy(first, buf, n1);
    memset(buf + kSealHeader, 0x5a, 3);
    size_t n2 = r.seal(buf, sizeof(buf), 7, 3);
    memcpy(second, buf, n2);
    TEST_ASSERT_EQUAL_UINT32(kSealOverhead + 3, n1);
    TEST_ASSERT_EQUAL_UINT64(2, r.sendCounter());
    // Same plaintext, different nonce: the ciphertexts differ.
    TEST_ASSERT_TRUE(memcmp(first + 3, second + 3, n1 - 3) != 0);
}

void test_stream_fed_one_byte_at_a_time(void) {
    // hello, msg1, then the four client frames, as one byte stream.
    static NoiseFrameParser parser;
    parser.reset();
    NoiseResponder r;
    startGolden(r);
    const uint8_t* parts[] = {g_client_hello, g_msg1_frame, g_c2s_0, g_c2s_1, g_c2s_2, g_c2s_3};
    const size_t lens[] = {g_client_hello_len, g_msg1_frame_len, g_c2s_0_len, g_c2s_1_len,
                           g_c2s_2_len, g_c2s_3_len};
    int frames = 0, transport = 0;
    for (size_t p = 0; p < 6; p++)
        for (size_t i = 0; i < lens[p]; i++) {
            if (parser.push(parts[p][i]) != NoiseFrameParser::FRAME) continue;
            frames++;
            uint8_t out[128];
            size_t n = 0;
            if (!r.secure()) {
                TEST_ASSERT_EQUAL_INT(NoiseResponder::E_NONE,
                                      r.step(parser.body(), parser.length(), out, sizeof(out), &n));
            } else {
                uint16_t type;
                uint8_t* pl;
                size_t pn;
                TEST_ASSERT_EQUAL_INT(NoiseResponder::E_NONE,
                                      r.open(parser.body(), parser.length(), &type, &pl, &pn));
                transport++;
            }
        }
    TEST_ASSERT_EQUAL_INT(6, frames);
    TEST_ASSERT_EQUAL_INT(4, transport);
}

void test_wrong_key_gives_mac_failure_frame(void) {
    NoiseResponder r;
    startGolden(r);
    uint8_t out[128];
    size_t n = 0;
    TEST_ASSERT_EQUAL_INT(NoiseResponder::E_NONE, r.step(nullptr, 0, out, sizeof(out), &n));
    TEST_ASSERT_EQUAL_INT(NoiseResponder::E_MAC_FAILURE,
                          r.step(BODY(g_bad_msg1_frame), BODY_LEN(g_bad_msg1_frame), out, sizeof(out), &n));
    ASSERT_BYTES(g_mac_failure_frame, g_mac_failure_frame_len, out, n);
    TEST_ASSERT_EQUAL_INT(NoiseResponder::P_FAILED, r.phase());
    TEST_ASSERT_FALSE(r.secure());
    // A failed session accepts nothing more.
    TEST_ASSERT_EQUAL_INT(NoiseResponder::E_BAD_STATE,
                          r.step(g_msg1, g_msg1_len, out, sizeof(out), &n));
    TEST_ASSERT_EQUAL_UINT32(0, n);
}

void test_wrong_responder_key_fails_good_client(void) {
    // The client used g_psk; a responder holding another key must fail.
    NoiseResponder r;
    r.begin(g_wrong_psk, g_resp_eph, kName, kMac);
    uint8_t out[128];
    size_t n = 0;
    r.step(nullptr, 0, out, sizeof(out), &n);
    TEST_ASSERT_EQUAL_INT(NoiseResponder::E_MAC_FAILURE, r.step(g_msg1, g_msg1_len, out, sizeof(out), &n));
    ASSERT_BYTES(g_mac_failure_frame, g_mac_failure_frame_len, out, n);
}

void test_handshake_bad_frames(void) {
    uint8_t out[128];
    size_t n;
    static const char kFailed[] = "Handshake failed";
    // Wrong length (49 bytes instead of 49: drop one, add one).
    for (int variant = 0; variant < 3; variant++) {
        NoiseResponder r;
        startGolden(r);
        n = 0;
        r.step(nullptr, 0, out, sizeof(out), &n);
        uint8_t msg[100];
        memcpy(msg, g_msg1, g_msg1_len);
        size_t len = g_msg1_len;
        if (variant == 0) len -= 1;
        if (variant == 1) { msg[len++] = 0; }
        if (variant == 2) msg[0] = 0x01;  // header byte must be zero
        n = 0;
        TEST_ASSERT_EQUAL_INT(NoiseResponder::E_BAD_FRAME, r.step(msg, len, out, sizeof(out), &n));
        TEST_ASSERT_EQUAL_UINT32(4 + strlen(kFailed), n);
        TEST_ASSERT_EQUAL_HEX8(0x01, out[0]);
        TEST_ASSERT_EQUAL_HEX8(0x01, out[3]);  // nonzero indicator
        TEST_ASSERT_EQUAL_MEMORY(kFailed, out + 4, strlen(kFailed));
        TEST_ASSERT_EQUAL_INT(NoiseResponder::P_FAILED, r.phase());
    }
}

void test_flipped_bit_in_msg1_is_mac_failure(void) {
    for (size_t bit = 0; bit < (g_msg1_len - 1) * 8; bit += 37) {
        NoiseResponder r;
        startGolden(r);
        uint8_t out[128], msg[64];
        size_t n = 0;
        r.step(nullptr, 0, out, sizeof(out), &n);
        memcpy(msg, g_msg1, g_msg1_len);
        msg[1 + bit / 8] ^= (uint8_t)(1 << (bit % 8));
        TEST_ASSERT_EQUAL_INT(NoiseResponder::E_MAC_FAILURE, r.step(msg, g_msg1_len, out, sizeof(out), &n));
    }
}

void test_transport_before_handshake_refused(void) {
    NoiseResponder r;
    uint8_t buf[64];
    uint16_t t;
    uint8_t* pl;
    size_t pn;
    TEST_ASSERT_EQUAL_UINT32(0, r.seal(buf, sizeof(buf), 1, 0));
    TEST_ASSERT_EQUAL_INT(NoiseResponder::E_BAD_STATE, r.open(buf, 20, &t, &pl, &pn));
    startGolden(r);
    TEST_ASSERT_EQUAL_UINT32(0, r.seal(buf, sizeof(buf), 1, 0));
    TEST_ASSERT_EQUAL_INT(NoiseResponder::E_BAD_STATE, r.open(buf, 20, &t, &pl, &pn));
}

void test_tampered_transport_frames(void) {
    const size_t blen = BODY_LEN(g_c2s_0);
    // Flip every bit position once (ciphertext, header and tag alike).
    NoiseResponder base;
    startGolden(base);
    handshake(base, g_msg1, g_msg1_len);
    for (size_t bit = 0; bit < blen * 8; bit++) {
        NoiseResponder r = base;  // one handshake, many copies of the transport state
        uint8_t buf[64];
        memcpy(buf, BODY(g_c2s_0), blen);
        buf[bit / 8] ^= (uint8_t)(1 << (bit % 8));
        uint16_t t;
        uint8_t* pl;
        size_t pn;
        TEST_ASSERT_EQUAL_INT(NoiseResponder::E_DECRYPT, r.open(buf, blen, &t, &pl, &pn));
        TEST_ASSERT_EQUAL_UINT64(0, r.recvCounter());
    }
}

void test_truncated_transport_frames(void) {
    NoiseResponder r;
    startGolden(r);
    handshake(r, g_msg1, g_msg1_len);
    uint8_t buf[1100];
    uint16_t t;
    uint8_t* pl;
    size_t pn;
    // Shorter than header + tag.
    memcpy(buf, BODY(g_c2s_0), BODY_LEN(g_c2s_0));
    TEST_ASSERT_EQUAL_INT(NoiseResponder::E_BAD_FRAME, r.open(buf, 0, &t, &pl, &pn));
    TEST_ASSERT_EQUAL_INT(NoiseResponder::E_BAD_FRAME, r.open(buf, 19, &t, &pl, &pn));
    // One byte short of the real body: the tag no longer matches.
    TEST_ASSERT_EQUAL_INT(NoiseResponder::E_DECRYPT, r.open(buf, BODY_LEN(g_c2s_0) - 1, &t, &pl, &pn));
}

void test_replayed_frame_rejected(void) {
    NoiseResponder r;
    startGolden(r);
    handshake(r, g_msg1, g_msg1_len);
    OPEN_C2S(r, 0);
    uint8_t buf[64];
    memcpy(buf, BODY(g_c2s_0), BODY_LEN(g_c2s_0));
    uint16_t t;
    uint8_t* pl;
    size_t pn;
    TEST_ASSERT_EQUAL_INT(NoiseResponder::E_DECRYPT, r.open(buf, BODY_LEN(g_c2s_0), &t, &pl, &pn));
    // Out of order: frame 2 where frame 1 is due.
    NoiseResponder q;
    startGolden(q);
    handshake(q, g_msg1, g_msg1_len);
    uint8_t b2[1100];
    memcpy(b2, BODY(g_c2s_2), BODY_LEN(g_c2s_2));
    TEST_ASSERT_EQUAL_INT(NoiseResponder::E_DECRYPT, q.open(b2, BODY_LEN(g_c2s_2), &t, &pl, &pn));
}

void test_server_frame_is_not_accepted_as_client_frame(void) {
    // Reflection: the server's own first frame must not open on the receive key.
    NoiseResponder r;
    startGolden(r);
    handshake(r, g_msg1, g_msg1_len);
    uint8_t buf[64];
    memcpy(buf, BODY(g_s2c_0), BODY_LEN(g_s2c_0));
    uint16_t t;
    uint8_t* pl;
    size_t pn;
    TEST_ASSERT_EQUAL_INT(NoiseResponder::E_DECRYPT, r.open(buf, BODY_LEN(g_s2c_0), &t, &pl, &pn));
}

void test_seal_limits(void) {
    NoiseResponder r;
    startGolden(r);
    handshake(r, g_msg1, g_msg1_len);
    uint8_t buf[1100];
    TEST_ASSERT_EQUAL_UINT32(0, r.seal(buf, kSealOverhead + 10 - 1, 1, 10));  // buffer short by one
    TEST_ASSERT_EQUAL_UINT32(kSealOverhead + 10, r.seal(buf, kSealOverhead + 10, 1, 10));
    TEST_ASSERT_EQUAL_UINT32(0, r.seal(buf, sizeof(buf), 1, 1025));  // over the payload cap
    TEST_ASSERT_EQUAL_UINT32(kSealOverhead + 1024, r.seal(buf, sizeof(buf), 1, 1024));
    TEST_ASSERT_EQUAL_UINT64(2, r.sendCounter());  // failures did not consume a nonce
}

void test_counter_exhaustion_closes(void) {
    NoiseResponder r;
    startGolden(r);
    handshake(r, g_msg1, g_msg1_len);
    uint8_t buf[64];
    r.setCountersForTest(UINT64_MAX, UINT64_MAX);
    TEST_ASSERT_EQUAL_UINT32(0, r.seal(buf, sizeof(buf), 1, 0));
    uint16_t t;
    uint8_t* pl;
    size_t pn;
    memcpy(buf, BODY(g_c2s_0), BODY_LEN(g_c2s_0));
    TEST_ASSERT_EQUAL_INT(NoiseResponder::E_COUNTER, r.open(buf, BODY_LEN(g_c2s_0), &t, &pl, &pn));
    // The last usable counter value still works for sealing.
    r.setCountersForTest(UINT64_MAX - 1, 0);
    TEST_ASSERT_EQUAL_UINT32(kSealOverhead, r.seal(buf, sizeof(buf), 1, 0));
    TEST_ASSERT_EQUAL_UINT32(0, r.seal(buf, sizeof(buf), 1, 0));
}

void test_handshake_output_buffer_too_small(void) {
    NoiseResponder r;
    startGolden(r);
    uint8_t out[8];
    size_t n = 99;
    TEST_ASSERT_EQUAL_INT(NoiseResponder::E_NO_SPACE, r.step(nullptr, 0, out, 8, &n));
    TEST_ASSERT_EQUAL_UINT32(0, n);
    TEST_ASSERT_EQUAL_INT(NoiseResponder::P_WAIT_HELLO, r.phase());
}

void test_reset_wipes_keys(void) {
    NoiseResponder r;
    startGolden(r);
    handshake(r, g_msg1, g_msg1_len);
    r.reset();
    TEST_ASSERT_EQUAL_INT(NoiseResponder::P_IDLE, r.phase());
    const uint8_t* raw = (const uint8_t*)&r;
    for (size_t i = 0; i < sizeof(r); i++) TEST_ASSERT_EQUAL_UINT8(0, raw[i]);
}

void test_two_sessions_with_different_ephemeral_differ(void) {
    uint8_t other[32];
    memcpy(other, g_resp_eph, 32);
    other[5] ^= 1;  // not byte 0: its low bits are cleared by clamping
    NoiseResponder a, b;
    startGolden(a);
    b.begin(g_psk, other, kName, kMac);
    uint8_t o1[128], o2[128];
    size_t n1 = 0, n2 = 0;
    a.step(nullptr, 0, o1, sizeof(o1), &n1);
    b.step(nullptr, 0, o2, sizeof(o2), &n2);
    TEST_ASSERT_EQUAL_INT(NoiseResponder::E_NONE, a.step(g_msg1, g_msg1_len, o1, sizeof(o1), &n1));
    TEST_ASSERT_EQUAL_INT(NoiseResponder::E_NONE, b.step(g_msg1, g_msg1_len, o2, sizeof(o2), &n2));
    TEST_ASSERT_EQUAL_UINT32(n1, n2);
    TEST_ASSERT_TRUE(memcmp(o1 + 4, o2 + 4, 32) != 0);  // different e
}

int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_golden_handshake_bytes);
    RUN_TEST(test_golden_transport_both_directions);
    RUN_TEST(test_counters_increment_per_frame);
    RUN_TEST(test_stream_fed_one_byte_at_a_time);
    RUN_TEST(test_wrong_key_gives_mac_failure_frame);
    RUN_TEST(test_wrong_responder_key_fails_good_client);
    RUN_TEST(test_handshake_bad_frames);
    RUN_TEST(test_flipped_bit_in_msg1_is_mac_failure);
    RUN_TEST(test_transport_before_handshake_refused);
    RUN_TEST(test_tampered_transport_frames);
    RUN_TEST(test_truncated_transport_frames);
    RUN_TEST(test_replayed_frame_rejected);
    RUN_TEST(test_server_frame_is_not_accepted_as_client_frame);
    RUN_TEST(test_seal_limits);
    RUN_TEST(test_counter_exhaustion_closes);
    RUN_TEST(test_handshake_output_buffer_too_small);
    RUN_TEST(test_reset_wipes_keys);
    RUN_TEST(test_two_sessions_with_different_ephemeral_differ);
    return UNITY_END();
}
