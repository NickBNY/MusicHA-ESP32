#pragma once
/**
 * Crypto primitives for the ESPHome Noise transport.
 * Framework-free and allocation-free: no Arduino, FreeRTOS, LVGL or mbedTLS.
 *
 *   SHA-256 (FIPS 180-4), HMAC-SHA256 (RFC 2104), Noise HKDF (HMAC chain),
 *   ChaCha20 and Poly1305 (RFC 8439), the RFC 8439 AEAD, and X25519 (RFC 7748).
 *
 * The implementations are written from the public specifications and are
 * checked against the RFC test vectors and against vectors produced by Python
 * `hashlib`/`cryptography` (test/test_noise_crypto). They have had no external
 * review. Constant-time behavior follows from the structure (no secret-dependent
 * branches or table indexes) and has not been measured.
 *
 * X25519 is exposed through the single function x25519(out, scalar, point) so
 * a faster field implementation can replace it without touching the callers.
 */

#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace noise {

// Overwrites memory in a way the compiler does not remove.
inline void wipe(void* p, size_t n) {
    volatile uint8_t* v = (volatile uint8_t*)p;
    while (n--) *v++ = 0;
}

// Constant-time equality for n bytes.
inline bool ctEqual(const uint8_t* a, const uint8_t* b, size_t n) {
    uint8_t d = 0;
    for (size_t i = 0; i < n; i++) d |= (uint8_t)(a[i] ^ b[i]);
    return d == 0;
}

static const size_t kHashLen = 32;
static const size_t kKeyLen = 32;
static const size_t kTagLen = 16;
static const size_t kNonceLen = 12;

inline uint32_t le32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
inline void putLe32(uint8_t* p, uint32_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}
inline void putLe64(uint8_t* p, uint64_t v) {
    putLe32(p, (uint32_t)v);
    putLe32(p + 4, (uint32_t)(v >> 32));
}

// ---------------------------------------------------------------------------
// SHA-256
// ---------------------------------------------------------------------------

class Sha256 {
public:
    Sha256() {
        memset(buf_, 0, sizeof(buf_));
        init();
    }

    void init() {
        static const uint32_t iv[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                                       0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
        for (int i = 0; i < 8; i++) h_[i] = iv[i];
        total_ = 0;
        fill_ = 0;
    }

    void update(const uint8_t* data, size_t n) {
        total_ += n;
        while (n) {
            size_t take = 64 - fill_;
            if (take > n) take = n;
            memcpy(buf_ + fill_, data, take);
            fill_ += take;
            data += take;
            n -= take;
            if (fill_ == 64) {
                block(buf_);
                fill_ = 0;
            }
        }
    }

    void final(uint8_t out[32]) {
        uint64_t bits = total_ * 8;
        uint8_t pad = 0x80;
        update(&pad, 1);
        pad = 0;
        while (fill_ != 56) update(&pad, 1);
        uint8_t len[8];
        for (int i = 0; i < 8; i++) len[i] = (uint8_t)(bits >> (56 - 8 * i));
        update(len, 8);
        for (int i = 0; i < 8; i++) {
            out[4 * i] = (uint8_t)(h_[i] >> 24);
            out[4 * i + 1] = (uint8_t)(h_[i] >> 16);
            out[4 * i + 2] = (uint8_t)(h_[i] >> 8);
            out[4 * i + 3] = (uint8_t)h_[i];
        }
        wipe(this, sizeof(*this));
    }

private:
    static uint32_t rotr(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

    void block(const uint8_t* p) {
        static const uint32_t K[64] = {
            0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4,
            0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe,
            0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f,
            0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7,
            0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc,
            0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b,
            0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116,
            0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
            0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7,
            0xc67178f2};
        uint32_t w[64];
        for (int i = 0; i < 16; i++)
            w[i] = ((uint32_t)p[4 * i] << 24) | ((uint32_t)p[4 * i + 1] << 16) |
                   ((uint32_t)p[4 * i + 2] << 8) | (uint32_t)p[4 * i + 3];
        for (int i = 16; i < 64; i++) {
            uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
            uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint32_t a = h_[0], b = h_[1], c = h_[2], d = h_[3];
        uint32_t e = h_[4], f = h_[5], g = h_[6], h = h_[7];
        for (int i = 0; i < 64; i++) {
            uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
            uint32_t ch = (e & f) ^ (~e & g);
            uint32_t t1 = h + S1 + ch + K[i] + w[i];
            uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
            uint32_t mj = (a & b) ^ (a & c) ^ (b & c);
            uint32_t t2 = S0 + mj;
            h = g;
            g = f;
            f = e;
            e = d + t1;
            d = c;
            c = b;
            b = a;
            a = t1 + t2;
        }
        h_[0] += a;
        h_[1] += b;
        h_[2] += c;
        h_[3] += d;
        h_[4] += e;
        h_[5] += f;
        h_[6] += g;
        h_[7] += h;
    }

    uint32_t h_[8];
    uint64_t total_;
    uint8_t buf_[64];
    size_t fill_;
};

inline void sha256(uint8_t out[32], const uint8_t* data, size_t n) {
    Sha256 s;
    s.update(data, n);
    s.final(out);
}

// ---------------------------------------------------------------------------
// HMAC-SHA256 and the Noise HKDF
// ---------------------------------------------------------------------------

inline void hmacSha256(uint8_t out[32], const uint8_t* key, size_t klen, const uint8_t* msg,
                       size_t mlen) {
    uint8_t k[64];
    memset(k, 0, sizeof(k));
    if (klen > 64) {
        sha256(k, key, klen);
    } else if (klen) {
        memcpy(k, key, klen);
    }
    uint8_t pad[64];
    for (int i = 0; i < 64; i++) pad[i] = k[i] ^ 0x36;
    uint8_t inner[32];
    Sha256 s;
    s.update(pad, 64);
    s.update(msg, mlen);
    s.final(inner);
    for (int i = 0; i < 64; i++) pad[i] = k[i] ^ 0x5c;
    s.init();
    s.update(pad, 64);
    s.update(inner, 32);
    s.final(out);
    wipe(k, sizeof(k));
    wipe(pad, sizeof(pad));
    wipe(inner, sizeof(inner));
}

// Noise HKDF(chaining_key, input_key_material) with two outputs.
inline void hkdf2(uint8_t out1[32], uint8_t out2[32], const uint8_t ck[32], const uint8_t* ikm,
                  size_t ikm_len) {
    uint8_t temp[32], buf[33];
    hmacSha256(temp, ck, 32, ikm, ikm_len);
    buf[0] = 0x01;
    hmacSha256(out1, temp, 32, buf, 1);
    memcpy(buf, out1, 32);
    buf[32] = 0x02;
    hmacSha256(out2, temp, 32, buf, 33);
    wipe(temp, sizeof(temp));
    wipe(buf, sizeof(buf));
}

// Three outputs, used by MixKeyAndHash (the psk token).
inline void hkdf3(uint8_t out1[32], uint8_t out2[32], uint8_t out3[32], const uint8_t ck[32],
                  const uint8_t* ikm, size_t ikm_len) {
    uint8_t temp[32], buf[33];
    hmacSha256(temp, ck, 32, ikm, ikm_len);
    buf[0] = 0x01;
    hmacSha256(out1, temp, 32, buf, 1);
    memcpy(buf, out1, 32);
    buf[32] = 0x02;
    hmacSha256(out2, temp, 32, buf, 33);
    memcpy(buf, out2, 32);
    buf[32] = 0x03;
    hmacSha256(out3, temp, 32, buf, 33);
    wipe(temp, sizeof(temp));
    wipe(buf, sizeof(buf));
}

// ---------------------------------------------------------------------------
// ChaCha20 (RFC 8439): 32-byte key, 12-byte nonce, 32-bit block counter.
// ---------------------------------------------------------------------------

namespace detail {

inline uint32_t rotl(uint32_t x, int n) { return (x << n) | (x >> (32 - n)); }

#define NOISE_QR(a, b, c, d) \
    a += b; d ^= a; d = rotl(d, 16); \
    c += d; b ^= c; b = rotl(b, 12); \
    a += b; d ^= a; d = rotl(d, 8);  \
    c += d; b ^= c; b = rotl(b, 7);

inline void chachaBlock(uint8_t out[64], const uint8_t key[32], uint32_t counter,
                        const uint8_t nonce[12]) {
    uint32_t s[16], x[16];
    s[0] = 0x61707865;
    s[1] = 0x3320646e;
    s[2] = 0x79622d32;
    s[3] = 0x6b206574;
    for (int i = 0; i < 8; i++) s[4 + i] = le32(key + 4 * i);
    s[12] = counter;
    s[13] = le32(nonce);
    s[14] = le32(nonce + 4);
    s[15] = le32(nonce + 8);
    for (int i = 0; i < 16; i++) x[i] = s[i];
    for (int r = 0; r < 10; r++) {
        NOISE_QR(x[0], x[4], x[8], x[12])
        NOISE_QR(x[1], x[5], x[9], x[13])
        NOISE_QR(x[2], x[6], x[10], x[14])
        NOISE_QR(x[3], x[7], x[11], x[15])
        NOISE_QR(x[0], x[5], x[10], x[15])
        NOISE_QR(x[1], x[6], x[11], x[12])
        NOISE_QR(x[2], x[7], x[8], x[13])
        NOISE_QR(x[3], x[4], x[9], x[14])
    }
    for (int i = 0; i < 16; i++) putLe32(out + 4 * i, x[i] + s[i]);
    wipe(s, sizeof(s));
    wipe(x, sizeof(x));
}

#undef NOISE_QR

}  // namespace detail

// XORs the keystream into buf in place (encrypt and decrypt are the same).
inline void chacha20Xor(uint8_t* buf, size_t n, const uint8_t key[32], uint32_t counter,
                        const uint8_t nonce[12]) {
    uint8_t ks[64];
    while (n) {
        detail::chachaBlock(ks, key, counter++, nonce);
        size_t take = n < 64 ? n : 64;
        for (size_t i = 0; i < take; i++) buf[i] ^= ks[i];
        buf += take;
        n -= take;
    }
    wipe(ks, sizeof(ks));
}

// ---------------------------------------------------------------------------
// Poly1305 (RFC 8439), 26-bit limbs, incremental.
// ---------------------------------------------------------------------------

class Poly1305 {
public:
    explicit Poly1305(const uint8_t key[32]) {
        r_[0] = le32(key) & 0x3ffffff;
        r_[1] = (le32(key + 3) >> 2) & 0x3ffff03;
        r_[2] = (le32(key + 6) >> 4) & 0x3ffc0ff;
        r_[3] = (le32(key + 9) >> 6) & 0x3f03fff;
        r_[4] = (le32(key + 12) >> 8) & 0x00fffff;
        for (int i = 0; i < 5; i++) h_[i] = 0;
        for (int i = 0; i < 4; i++) pad_[i] = le32(key + 16 + 4 * i);
        memset(buf_, 0, sizeof(buf_));
        fill_ = 0;
    }

    void update(const uint8_t* m, size_t n) {
        while (n) {
            size_t take = 16 - fill_;
            if (take > n) take = n;
            memcpy(buf_ + fill_, m, take);
            fill_ += take;
            m += take;
            n -= take;
            if (fill_ == 16) {
                blocks(buf_, (uint32_t)1 << 24);
                fill_ = 0;
            }
        }
    }

    // Zero-pads the data fed so far (of length total) to a 16-byte boundary.
    void padTo16() {
        if (fill_) {
            memset(buf_ + fill_, 0, 16 - fill_);
            blocks(buf_, (uint32_t)1 << 24);
            fill_ = 0;
        }
    }

    void final(uint8_t tag[16]) {
        if (fill_) {
            buf_[fill_] = 1;
            for (size_t i = fill_ + 1; i < 16; i++) buf_[i] = 0;
            blocks(buf_, 0);
            fill_ = 0;
        }
        uint32_t h0 = h_[0], h1 = h_[1], h2 = h_[2], h3 = h_[3], h4 = h_[4];
        uint32_t c = h1 >> 26;
        h1 &= 0x3ffffff;
        h2 += c;
        c = h2 >> 26;
        h2 &= 0x3ffffff;
        h3 += c;
        c = h3 >> 26;
        h3 &= 0x3ffffff;
        h4 += c;
        c = h4 >> 26;
        h4 &= 0x3ffffff;
        h0 += c * 5;
        c = h0 >> 26;
        h0 &= 0x3ffffff;
        h1 += c;

        uint32_t g0 = h0 + 5;
        c = g0 >> 26;
        g0 &= 0x3ffffff;
        uint32_t g1 = h1 + c;
        c = g1 >> 26;
        g1 &= 0x3ffffff;
        uint32_t g2 = h2 + c;
        c = g2 >> 26;
        g2 &= 0x3ffffff;
        uint32_t g3 = h3 + c;
        c = g3 >> 26;
        g3 &= 0x3ffffff;
        uint32_t g4 = h4 + c - ((uint32_t)1 << 26);

        uint32_t mask = (g4 >> 31) - 1;  // all ones when h >= p
        g0 &= mask;
        g1 &= mask;
        g2 &= mask;
        g3 &= mask;
        g4 &= mask;
        mask = ~mask;
        h0 = (h0 & mask) | g0;
        h1 = (h1 & mask) | g1;
        h2 = (h2 & mask) | g2;
        h3 = (h3 & mask) | g3;
        h4 = (h4 & mask) | g4;

        h0 = (h0 | (h1 << 26));
        h1 = ((h1 >> 6) | (h2 << 20));
        h2 = ((h2 >> 12) | (h3 << 14));
        h3 = ((h3 >> 18) | (h4 << 8));

        uint64_t f = (uint64_t)h0 + pad_[0];
        putLe32(tag, (uint32_t)f);
        f = (uint64_t)h1 + pad_[1] + (f >> 32);
        putLe32(tag + 4, (uint32_t)f);
        f = (uint64_t)h2 + pad_[2] + (f >> 32);
        putLe32(tag + 8, (uint32_t)f);
        f = (uint64_t)h3 + pad_[3] + (f >> 32);
        putLe32(tag + 12, (uint32_t)f);
        wipe(this, sizeof(*this));
    }

private:
    void blocks(const uint8_t* m, uint32_t hibit) {
        const uint32_t r0 = r_[0], r1 = r_[1], r2 = r_[2], r3 = r_[3], r4 = r_[4];
        const uint32_t s1 = r1 * 5, s2 = r2 * 5, s3 = r3 * 5, s4 = r4 * 5;
        uint32_t h0 = h_[0], h1 = h_[1], h2 = h_[2], h3 = h_[3], h4 = h_[4];

        h0 += le32(m) & 0x3ffffff;
        h1 += (le32(m + 3) >> 2) & 0x3ffffff;
        h2 += (le32(m + 6) >> 4) & 0x3ffffff;
        h3 += (le32(m + 9) >> 6) & 0x3ffffff;
        h4 += (le32(m + 12) >> 8) | hibit;

        uint64_t d0 = (uint64_t)h0 * r0 + (uint64_t)h1 * s4 + (uint64_t)h2 * s3 +
                      (uint64_t)h3 * s2 + (uint64_t)h4 * s1;
        uint64_t d1 = (uint64_t)h0 * r1 + (uint64_t)h1 * r0 + (uint64_t)h2 * s4 +
                      (uint64_t)h3 * s3 + (uint64_t)h4 * s2;
        uint64_t d2 = (uint64_t)h0 * r2 + (uint64_t)h1 * r1 + (uint64_t)h2 * r0 +
                      (uint64_t)h3 * s4 + (uint64_t)h4 * s3;
        uint64_t d3 = (uint64_t)h0 * r3 + (uint64_t)h1 * r2 + (uint64_t)h2 * r1 +
                      (uint64_t)h3 * r0 + (uint64_t)h4 * s4;
        uint64_t d4 = (uint64_t)h0 * r4 + (uint64_t)h1 * r3 + (uint64_t)h2 * r2 +
                      (uint64_t)h3 * r1 + (uint64_t)h4 * r0;

        uint32_t c = (uint32_t)(d0 >> 26);
        h0 = (uint32_t)d0 & 0x3ffffff;
        d1 += c;
        c = (uint32_t)(d1 >> 26);
        h1 = (uint32_t)d1 & 0x3ffffff;
        d2 += c;
        c = (uint32_t)(d2 >> 26);
        h2 = (uint32_t)d2 & 0x3ffffff;
        d3 += c;
        c = (uint32_t)(d3 >> 26);
        h3 = (uint32_t)d3 & 0x3ffffff;
        d4 += c;
        c = (uint32_t)(d4 >> 26);
        h4 = (uint32_t)d4 & 0x3ffffff;
        h0 += c * 5;
        c = h0 >> 26;
        h0 &= 0x3ffffff;
        h1 += c;

        h_[0] = h0;
        h_[1] = h1;
        h_[2] = h2;
        h_[3] = h3;
        h_[4] = h4;
    }

    uint32_t r_[5];
    uint32_t h_[5];
    uint32_t pad_[4];
    uint8_t buf_[16];
    size_t fill_;
};

inline void poly1305(uint8_t tag[16], const uint8_t key[32], const uint8_t* msg, size_t n) {
    Poly1305 p(key);
    p.update(msg, n);
    p.final(tag);
}

// ---------------------------------------------------------------------------
// RFC 8439 AEAD_CHACHA20_POLY1305, in place.
// ---------------------------------------------------------------------------

namespace detail {

inline void aeadTag(uint8_t tag[16], const uint8_t key[32], const uint8_t nonce[12],
                    const uint8_t* ad, size_t ad_len, const uint8_t* ct, size_t ct_len) {
    uint8_t block[64];
    chachaBlock(block, key, 0, nonce);
    Poly1305 p(block);
    wipe(block, sizeof(block));
    if (ad_len) p.update(ad, ad_len);
    p.padTo16();
    if (ct_len) p.update(ct, ct_len);
    p.padTo16();
    uint8_t lens[16];
    putLe64(lens, (uint64_t)ad_len);
    putLe64(lens + 8, (uint64_t)ct_len);
    p.update(lens, 16);
    p.final(tag);
}

}  // namespace detail

// Encrypts buf[0..n) in place and writes the 16-byte tag to tag.
inline void aeadSeal(uint8_t* buf, size_t n, uint8_t tag[16], const uint8_t key[32],
                     const uint8_t nonce[12], const uint8_t* ad, size_t ad_len) {
    chacha20Xor(buf, n, key, 1, nonce);
    detail::aeadTag(tag, key, nonce, ad, ad_len, buf, n);
}

// Verifies the tag over the ciphertext, then decrypts in place. On a tag
// mismatch returns false and leaves buf untouched.
inline bool aeadOpen(uint8_t* buf, size_t n, const uint8_t tag[16], const uint8_t key[32],
                     const uint8_t nonce[12], const uint8_t* ad, size_t ad_len) {
    uint8_t expect[16];
    detail::aeadTag(expect, key, nonce, ad, ad_len, buf, n);
    bool ok = ctEqual(expect, tag, 16);
    wipe(expect, sizeof(expect));
    if (!ok) return false;
    chacha20Xor(buf, n, key, 1, nonce);
    return true;
}

// ---------------------------------------------------------------------------
// X25519 (RFC 7748), TweetNaCl-style field arithmetic: 16 limbs of 16 bits in
// int64_t. Stack use of x25519() is about 1.5 KB. Constant-time structure: the
// ladder swaps with masks and has no secret-dependent branches.
// ---------------------------------------------------------------------------

namespace detail {

typedef int64_t gf[16];

inline void car25519(gf o) {
    for (int i = 0; i < 16; i++) {
        o[i] += (int64_t)1 << 16;
        int64_t c = o[i] >> 16;
        o[(i + 1) * (i < 15)] += c - 1 + 37 * (c - 1) * (i == 15);
        o[i] -= c * 65536;
    }
}

inline void sel25519(gf p, gf q, int b) {
    int64_t c = ~((int64_t)b - 1);
    for (int i = 0; i < 16; i++) {
        int64_t t = c & (p[i] ^ q[i]);
        p[i] ^= t;
        q[i] ^= t;
    }
}

inline void pack25519(uint8_t* o, const gf n) {
    gf m, t;
    for (int i = 0; i < 16; i++) t[i] = n[i];
    car25519(t);
    car25519(t);
    car25519(t);
    for (int j = 0; j < 2; j++) {
        m[0] = t[0] - 0xffed;
        for (int i = 1; i < 15; i++) {
            m[i] = t[i] - 0xffff - ((m[i - 1] >> 16) & 1);
            m[i - 1] &= 0xffff;
        }
        m[15] = t[15] - 0x7fff - ((m[14] >> 16) & 1);
        int b = (int)((m[15] >> 16) & 1);
        m[14] &= 0xffff;
        sel25519(t, m, 1 - b);
    }
    for (int i = 0; i < 16; i++) {
        o[2 * i] = (uint8_t)(t[i] & 0xff);
        o[2 * i + 1] = (uint8_t)(t[i] >> 8);
    }
}

inline void unpack25519(gf o, const uint8_t* n) {
    for (int i = 0; i < 16; i++) o[i] = n[2 * i] + ((int64_t)n[2 * i + 1] << 8);
    o[15] &= 0x7fff;
}

inline void fadd(gf o, const gf a, const gf b) {
    for (int i = 0; i < 16; i++) o[i] = a[i] + b[i];
}
inline void fsub(gf o, const gf a, const gf b) {
    for (int i = 0; i < 16; i++) o[i] = a[i] - b[i];
}
inline void fmul(gf o, const gf a, const gf b) {
    int64_t t[31];
    for (int i = 0; i < 31; i++) t[i] = 0;
    for (int i = 0; i < 16; i++)
        for (int j = 0; j < 16; j++) t[i + j] += a[i] * b[j];
    for (int i = 0; i < 15; i++) t[i] += 38 * t[i + 16];
    for (int i = 0; i < 16; i++) o[i] = t[i];
    car25519(o);
    car25519(o);
}
inline void fsqr(gf o, const gf a) { fmul(o, a, a); }

inline void inv25519(gf o, const gf in) {
    gf c;
    for (int i = 0; i < 16; i++) c[i] = in[i];
    for (int a = 253; a >= 0; a--) {
        fsqr(c, c);
        if (a != 2 && a != 4) fmul(c, c, in);
    }
    for (int i = 0; i < 16; i++) o[i] = c[i];
}

}  // namespace detail

// out = scalar * point on Curve25519. The scalar is clamped as RFC 7748
// requires and the top bit of the point is ignored. All three are 32 bytes;
// out may alias neither input.
inline void x25519(uint8_t out[32], const uint8_t scalar[32], const uint8_t point[32]) {
    using namespace detail;
    uint8_t z[32];
    int64_t x[80];
    gf a, b, c, d, e, f;
    static const gf k121665 = {0xDB41, 1};

    for (int i = 0; i < 32; i++) z[i] = scalar[i];
    z[31] = (uint8_t)((scalar[31] & 127) | 64);
    z[0] &= 248;
    unpack25519(x, point);
    for (int i = 0; i < 16; i++) {
        b[i] = x[i];
        d[i] = a[i] = c[i] = 0;
    }
    a[0] = d[0] = 1;
    for (int i = 254; i >= 0; --i) {
        int r = (z[i >> 3] >> (i & 7)) & 1;
        sel25519(a, b, r);
        sel25519(c, d, r);
        fadd(e, a, c);
        fsub(a, a, c);
        fadd(c, b, d);
        fsub(b, b, d);
        fsqr(d, e);
        fsqr(f, a);
        fmul(a, c, a);
        fmul(c, b, e);
        fadd(e, a, c);
        fsub(a, a, c);
        fsqr(b, a);
        fsub(c, d, f);
        fmul(a, c, k121665);
        fadd(a, a, d);
        fmul(c, c, a);
        fmul(a, d, f);
        fmul(d, b, x);
        fsqr(b, e);
        sel25519(a, b, r);
        sel25519(c, d, r);
    }
    for (int i = 0; i < 16; i++) {
        x[i + 16] = a[i];
        x[i + 32] = c[i];
        x[i + 48] = b[i];
        x[i + 64] = d[i];
    }
    inv25519(x + 32, x + 32);
    fmul(x + 16, x + 16, x + 32);
    pack25519(out, x + 16);
    wipe(z, sizeof(z));
    wipe(x, sizeof(x));
    wipe(a, sizeof(a));
    wipe(c, sizeof(c));
}

// Public key for a private key: x25519(priv, basepoint 9).
inline void x25519Public(uint8_t pub[32], const uint8_t priv[32]) {
    uint8_t base[32] = {9};
    x25519(pub, priv, base);
}

}  // namespace noise
