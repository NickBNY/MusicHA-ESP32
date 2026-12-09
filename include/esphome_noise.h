#pragma once
/**
 * ESPHome native API over Noise: Noise_NNpsk0_25519_ChaChaPoly_SHA256,
 * responder side. Framework-free and allocation-free (see noise_crypto.h).
 *
 * Wire facts (as aioesphomeapi's client speaks them):
 *   client  01 00 00                      empty hello frame
 *   server  01 len16 01 name\0 mac\0      server hello (0x01 = chosen protocol)
 *   client  01 len16 00 e(32) tag(16)     Noise message 1
 *   server  01 len16 00 e(32) tag(16)     Noise message 2
 *   either  01 len16 AEAD(type16 BE, len16 BE, payload)    transport
 *   error   01 len16 <nonzero> text       "Handshake MAC failure" = wrong key
 * Prologue "NoiseAPIInit\0\0". Transport nonce: 4 zero bytes + 8-byte LE counter.
 *
 * "Frame body" below is everything after the 3-byte preamble and length, which
 * is what NoiseFrameParser (esphome_proto.h) returns.
 */

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "noise_crypto.h"

namespace esphome {

// Bytes in front of the payload when building a transport frame in place:
// preamble (1) + len16 (2) + type16 (2) + payload len16 (2).
static const size_t kSealHeader = 7;
static const size_t kSealOverhead = kSealHeader + noise::kTagLen;

class NoiseResponder {
public:
    enum Phase : uint8_t { P_IDLE, P_WAIT_HELLO, P_WAIT_MSG1, P_TRANSPORT, P_FAILED };

    enum Error : uint8_t {
        E_NONE = 0,
        E_BAD_FRAME,    // wrong size or header byte, or a degenerate DH result
        E_MAC_FAILURE,  // handshake tag mismatch: the key is wrong
        E_BAD_STATE,    // a frame that does not belong in this phase
        E_DECRYPT,      // transport tag mismatch (tamper, replay or desync)
        E_COUNTER,      // nonce counter exhausted
        E_NO_SPACE,     // output buffer too small
    };

    NoiseResponder() { noise::wipe(this, sizeof(*this)); }
    ~NoiseResponder() { reset(); }

    // Starts a handshake. psk and eph_priv are 32 bytes; eph_priv must be
    // fresh random data (the caller owns the random source). name and mac are
    // copied (cut at 31 and 17 bytes) for the server hello.
    void begin(const uint8_t psk[32], const uint8_t eph_priv[32], const char* name,
               const char* mac) {
        reset();
        memcpy(psk_, psk, 32);
        memcpy(e_priv_, eph_priv, 32);
        copyStr(name_, sizeof(name_), name);
        copyStr(mac_, sizeof(mac_), mac);
        phase_ = P_WAIT_HELLO;
    }

    // Wipes all key material and returns to idle.
    void reset() {
        noise::wipe(this, sizeof(*this));
        phase_ = P_IDLE;
    }

    Phase phase() const { return phase_; }
    bool secure() const { return phase_ == P_TRANSPORT; }
    uint64_t sendCounter() const { return n_send_; }
    uint64_t recvCounter() const { return n_recv_; }

    // Consumes one handshake frame body. On success writes the complete reply
    // frame (preamble included) to out and its size to *out_len. On an error
    // in the handshake phases the matching error frame is written the same
    // way: the caller sends it, then closes. Returns E_NONE or the failure.
    Error step(const uint8_t* body, size_t len, uint8_t* out, size_t cap, size_t* out_len) {
        *out_len = 0;
        switch (phase_) {
            case P_WAIT_HELLO:
                return stepHello(out, cap, out_len);
            case P_WAIT_MSG1:
                return stepMsg1(body, len, out, cap, out_len);
            default:
                return E_BAD_STATE;
        }
    }

    // Builds a transport frame in place. The caller wrote payload_len bytes at
    // buf + kSealHeader. Returns the frame size (kSealOverhead + payload_len)
    // or 0 when not in transport, the payload is over kMaxSealPayload, the
    // buffer is too small, or the nonce counter is exhausted.
    size_t seal(uint8_t* buf, size_t cap, uint16_t type, size_t payload_len) {
        if (phase_ != P_TRANSPORT || payload_len > kMaxSealPayload) return 0;
        size_t total = kSealOverhead + payload_len;
        if (cap < total || n_send_ == UINT64_MAX) return 0;
        size_t body = 4 + payload_len + noise::kTagLen;
        buf[0] = 0x01;
        buf[1] = (uint8_t)(body >> 8);
        buf[2] = (uint8_t)body;
        buf[3] = (uint8_t)(type >> 8);
        buf[4] = (uint8_t)type;
        buf[5] = (uint8_t)(payload_len >> 8);
        buf[6] = (uint8_t)payload_len;
        uint8_t nonce[12];
        makeNonce(nonce, n_send_);
        noise::aeadSeal(buf + 3, 4 + payload_len, buf + 3 + 4 + payload_len, k_send_, nonce,
                        nullptr, 0);
        n_send_++;
        return total;
    }

    // Decrypts a transport frame body in place. On E_NONE, *type, *payload
    // (inside body) and *payload_len are set. Any error is fatal for the
    // connection: the caller closes.
    Error open(uint8_t* body, size_t len, uint16_t* type, uint8_t** payload,
               size_t* payload_len) {
        if (phase_ != P_TRANSPORT) return E_BAD_STATE;
        if (len < 4 + noise::kTagLen) return E_BAD_FRAME;
        if (n_recv_ == UINT64_MAX) return E_COUNTER;
        size_t ct = len - noise::kTagLen;
        uint8_t nonce[12];
        makeNonce(nonce, n_recv_);
        if (!noise::aeadOpen(body, ct, body + ct, k_recv_, nonce, nullptr, 0)) return E_DECRYPT;
        n_recv_++;
        size_t plen = ((size_t)body[2] << 8) | body[3];
        if (plen != ct - 4) return E_BAD_FRAME;
        *type = (uint16_t)(((uint16_t)body[0] << 8) | body[1]);
        *payload = body + 4;
        *payload_len = plen;
        return E_NONE;
    }

    static constexpr size_t kMaxSealPayload = 1024;

    // Test hook: sets the transport counters (e.g. near exhaustion).
    void setCountersForTest(uint64_t send, uint64_t recv) {
        n_send_ = send;
        n_recv_ = recv;
    }

private:
    static void copyStr(char* dst, size_t cap, const char* s) {
        size_t n = s ? strlen(s) : 0;
        if (n > cap - 1) n = cap - 1;
        if (n) memcpy(dst, s, n);
        dst[n] = 0;
    }

    static void makeNonce(uint8_t nonce[12], uint64_t n) {
        nonce[0] = nonce[1] = nonce[2] = nonce[3] = 0;
        noise::putLe64(nonce + 4, n);
    }

    static size_t writeFrame(uint8_t* out, size_t cap, const uint8_t* body, size_t n) {
        if (cap < 3 + n) return 0;
        out[0] = 0x01;
        out[1] = (uint8_t)(n >> 8);
        out[2] = (uint8_t)n;
        if (n) memcpy(out + 3, body, n);
        return 3 + n;
    }

    // Error frame: 01 len16 01 text.
    Error fail(Error e, const char* text, uint8_t* out, size_t cap, size_t* out_len) {
        size_t n = strlen(text);
        if (cap >= 4 + n) {
            out[0] = 0x01;
            out[1] = (uint8_t)((1 + n) >> 8);
            out[2] = (uint8_t)(1 + n);
            out[3] = 0x01;
            memcpy(out + 4, text, n);
            *out_len = 4 + n;
        }
        noise::wipe(psk_, sizeof(psk_));
        noise::wipe(e_priv_, sizeof(e_priv_));
        noise::wipe(ck_, sizeof(ck_));
        noise::wipe(k_, sizeof(k_));
        phase_ = P_FAILED;
        return e;
    }

    Error stepHello(uint8_t* out, size_t cap, size_t* out_len) {
        uint8_t body[1 + 32 + 1 + 18 + 1];
        size_t n = 0;
        body[n++] = 0x01;
        size_t l = strlen(name_);
        memcpy(body + n, name_, l);
        n += l;
        body[n++] = 0;
        l = strlen(mac_);
        memcpy(body + n, mac_, l);
        n += l;
        body[n++] = 0;
        size_t w = writeFrame(out, cap, body, n);
        if (!w) return E_NO_SPACE;
        *out_len = w;
        phase_ = P_WAIT_MSG1;
        return E_NONE;
    }

    void mixHash(const uint8_t* data, size_t n) {
        noise::Sha256 s;
        s.update(h_, 32);
        s.update(data, n);
        s.final(h_);
    }

    void mixKey(const uint8_t* ikm, size_t n) {
        uint8_t nck[32], nk[32];
        noise::hkdf2(nck, nk, ck_, ikm, n);
        memcpy(ck_, nck, 32);
        memcpy(k_, nk, 32);
        noise::wipe(nck, 32);
        noise::wipe(nk, 32);
    }

    Error stepMsg1(const uint8_t* body, size_t len, uint8_t* out, size_t cap, size_t* out_len) {
        static const char kName[] = "Noise_NNpsk0_25519_ChaChaPoly_SHA256";
        static const uint8_t kPrologue[] = {'N', 'o', 'i', 's', 'e', 'A', 'P', 'I',
                                            'I', 'n', 'i', 't', 0,   0};
        if (len != 1 + 32 + noise::kTagLen || body[0] != 0x00)
            return fail(E_BAD_FRAME, "Handshake failed", out, cap, out_len);
        if (cap < 3 + 1 + 32 + noise::kTagLen) return E_NO_SPACE;
        const uint8_t* re = body + 1;
        const uint8_t* tag = body + 1 + 32;

        // InitializeSymmetric: the name is over 32 bytes, so h = SHA-256(name).
        noise::sha256(h_, (const uint8_t*)kName, sizeof(kName) - 1);
        memcpy(ck_, h_, 32);
        mixHash(kPrologue, sizeof(kPrologue));

        // psk token: MixKeyAndHash(psk).
        uint8_t tmp_h[32], tmp_k[32];
        noise::hkdf3(ck_, tmp_h, tmp_k, ck_, psk_, 32);
        mixHash(tmp_h, 32);
        memcpy(k_, tmp_k, 32);
        noise::wipe(tmp_h, 32);
        noise::wipe(tmp_k, 32);
        noise::wipe(psk_, sizeof(psk_));

        // e token: MixHash(re), MixKey(re) because of the psk modifier.
        mixHash(re, 32);
        mixKey(re, 32);

        // Empty payload: DecryptAndHash with the tag only, nonce 0, AD = h.
        uint8_t nonce[12];
        makeNonce(nonce, 0);
        uint8_t scratch = 0;
        if (!noise::aeadOpen(&scratch, 0, tag, k_, nonce, h_, 32))
            return fail(E_MAC_FAILURE, "Handshake MAC failure", out, cap, out_len);
        mixHash(tag, noise::kTagLen);

        // Message 2: e, ee, empty payload.
        uint8_t reply[32 + noise::kTagLen];
        noise::x25519Public(reply, e_priv_);
        mixHash(reply, 32);
        mixKey(reply, 32);
        uint8_t dh[32];
        noise::x25519(dh, e_priv_, re);
        uint8_t zero = 0;
        for (int i = 0; i < 32; i++) zero |= dh[i];
        if (!zero) return fail(E_BAD_FRAME, "Handshake failed", out, cap, out_len);
        mixKey(dh, 32);
        noise::wipe(dh, sizeof(dh));
        noise::wipe(e_priv_, sizeof(e_priv_));
        noise::aeadSeal(&scratch, 0, reply + 32, k_, nonce, h_, 32);
        mixHash(reply + 32, noise::kTagLen);

        // Split: the initiator sends with k1, the responder sends with k2.
        noise::hkdf2(k_recv_, k_send_, ck_, nullptr, 0);
        noise::wipe(ck_, sizeof(ck_));
        noise::wipe(k_, sizeof(k_));
        noise::wipe(h_, sizeof(h_));
        n_send_ = n_recv_ = 0;

        uint8_t msg[1 + sizeof(reply)];
        msg[0] = 0x00;
        memcpy(msg + 1, reply, sizeof(reply));
        *out_len = writeFrame(out, cap, msg, sizeof(msg));
        phase_ = P_TRANSPORT;
        return E_NONE;
    }

    Phase phase_;
    char name_[32];
    char mac_[18];
    uint8_t psk_[32];
    uint8_t e_priv_[32];
    uint8_t ck_[32];
    uint8_t h_[32];
    uint8_t k_[32];
    uint8_t k_send_[32];
    uint8_t k_recv_[32];
    uint64_t n_send_;
    uint64_t n_recv_;
};

}  // namespace esphome
