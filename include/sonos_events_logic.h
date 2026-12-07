#pragma once
/**
 * Framework-free logic for UPnP (GENA) event subscriptions to Sonos speakers:
 * the inbound NOTIFY request parser, the entity-encoded LastChange parsers, and
 * the subscription table (renewal, expiry, back-off).
 *
 * No Arduino, FreeRTOS or lwIP include, so the host tests can read it
 * (test/test_sonos_events/test_sonos_events.cpp). Every comparison against
 * millis() uses due()/elapsed(), which subtract first and survive the 32-bit
 * wrap. The firmware side is src/sonos_events.cpp.
 *
 * Encoding. A NOTIFY body is XML whose <LastChange> text is entity-encoded XML
 * (decode 1). Inside it, a metadata attribute such as CurrentTrackMetaData
 * holds entity-encoded DIDL-Lite (decode 2), and a title inside the DIDL holds
 * entity-encoded text (decode 3). Decoding is done in place into a scratch
 * buffer the caller owns, so no allocation happens here.
 */
#include <stddef.h>
#include <stdint.h>
#include <string.h>
namespace sonos_events {

static const size_t   MAX_BODY        = 6144;    // larger NOTIFY bodies are answered and dropped
static const int      MAX_SUBS        = 8;
static const size_t   SID_LEN         = 48;
static const uint32_t DEFAULT_TIMEOUT_S = 1800;
static const uint32_t MIN_TIMEOUT_S   = 60;
static const uint32_t MAX_TIMEOUT_S   = 86400;
static const uint32_t BACKOFF_FIRST_MS = 5000;
static const uint32_t BACKOFF_MAX_MS  = 300000;
static const uint8_t  PAUSE_FAILURES  = 5;
static const uint32_t PAUSE_MS        = 300000;

// Wrap-safe: at least `span` ms since `since`.
inline bool elapsed(uint32_t now, uint32_t since, uint32_t span) {
    return (uint32_t)(now - since) >= span;
}
// Wrap-safe: `now` has reached `at` (spans under 2^31 ms).
inline bool due(uint32_t now, uint32_t at) { return (int32_t)(now - at) >= 0; }

// ---------------------------------------------------------------------------
// Entity decoding and tiny XML helpers
// ---------------------------------------------------------------------------

// Decodes &lt; &gt; &amp; &quot; &apos; and &#NN; in place. Returns the new
// length. The output is never longer than the input.
inline size_t decodeInPlace(char* s, size_t n) {
    size_t w = 0;
    for (size_t r = 0; r < n;) {
        if (s[r] != '&') { s[w++] = s[r++]; continue; }
        struct E { const char* name; size_t len; char ch; };
        static const E tab[] = {
            {"&lt;", 4, '<'}, {"&gt;", 4, '>'}, {"&amp;", 5, '&'},
            {"&quot;", 6, '"'}, {"&apos;", 6, '\''},
        };
        bool hit = false;
        for (const E& e : tab) {
            if (r + e.len <= n && memcmp(s + r, e.name, e.len) == 0) {
                s[w++] = e.ch;
                r += e.len;
                hit = true;
                break;
            }
        }
        if (hit) continue;
        if (r + 3 < n && s[r + 1] == '#') {            // &#NN; decimal, ASCII range only
            size_t q = r + 2;
            int val = 0;
            while (q < n && s[q] >= '0' && s[q] <= '9' && val < 1000) val = val * 10 + (s[q++] - '0');
            if (q < n && s[q] == ';' && q > r + 2 && val > 0 && val < 128) {
                s[w++] = (char)val;
                r = q + 1;
                continue;
            }
        }
        s[w++] = s[r++];
    }
    if (w < n) s[w] = '\0';
    return w;
}

// Copies `in` (n bytes) to `scratch` (NUL terminated, truncated to cap-1) and
// decodes it once. Returns the decoded length; *truncated says input was cut.
inline size_t decodeInto(const char* in, size_t n, char* scratch, size_t cap, bool* truncated) {
    if (!cap) return 0;
    size_t c = n;
    if (c > cap - 1) c = cap - 1;
    if (truncated) *truncated = c < n;
    memcpy(scratch, in, c);
    scratch[c] = '\0';
    size_t d = decodeInPlace(scratch, c);
    scratch[d] = '\0';
    return d;
}

// Finds "<name" followed by a space, '/' or '>' in s (NUL terminated).
inline const char* findTag(const char* s, const char* name) {
    const size_t nl = strlen(name);
    const char* p = s;
    while ((p = strchr(p, '<')) != nullptr) {
        if (strncmp(p + 1, name, nl) == 0) {
            const char c = p[1 + nl];
            if (c == ' ' || c == '/' || c == '>') return p;
        }
        p++;
    }
    return nullptr;
}

// Attribute `attr` of the tag starting at `tag`, as a slice of the original
// buffer. False when absent. Looks only up to the tag's closing '>'.
inline bool attrSlice(const char* tag, const char* attr, const char** out, size_t* outLen) {
    const char* end = strchr(tag, '>');
    if (!end) return false;
    char key[24];
    const size_t al = strlen(attr);
    if (al + 3 >= sizeof(key)) return false;
    key[0] = ' ';
    memcpy(key + 1, attr, al);
    key[al + 1] = '=';
    key[al + 2] = '"';
    key[al + 3] = '\0';
    const size_t kl = al + 3;
    for (const char* p = tag; p + kl <= end; p++) {
        if (memcmp(p, key, kl) == 0) {
            const char* v = p + kl;
            const char* q = (const char*)memchr(v, '"', (size_t)(end - v));
            if (!q) return false;
            *out = v;
            *outLen = (size_t)(q - v);
            return true;
        }
    }
    return false;
}

inline bool parseIntSlice(const char* s, size_t n, int* out) {
    if (!n) return false;
    size_t i = 0;
    bool neg = false;
    if (s[0] == '-') { neg = true; i = 1; }
    if (i >= n) return false;
    long v = 0;
    for (; i < n; i++) {
        if (s[i] < '0' || s[i] > '9') return false;
        v = v * 10 + (s[i] - '0');
        if (v > 100000) return false;
    }
    *out = (int)(neg ? -v : v);
    return true;
}

// Text of <name>..</name> (first occurrence) as a slice. s must be NUL terminated.
inline bool elementText(const char* s, const char* name, const char** out, size_t* outLen) {
    const char* t = findTag(s, name);
    if (!t) return false;
    const char* gt = strchr(t, '>');
    if (!gt || gt[-1] == '/') return false;
    char close[40];
    const size_t nl = strlen(name);
    if (nl + 4 >= sizeof(close)) return false;
    close[0] = '<'; close[1] = '/';
    memcpy(close + 2, name, nl);
    close[nl + 2] = '>';
    close[nl + 3] = '\0';
    const char* e = strstr(gt + 1, close);
    if (!e) return false;
    *out = gt + 1;
    *outLen = (size_t)(e - (gt + 1));
    return true;
}

inline bool elementInt(const char* s, const char* name, int* out) {
    const char* p; size_t n;
    return elementText(s, name, &p, &n) && parseIntSlice(p, n, out);
}

// ---------------------------------------------------------------------------
// Inbound HTTP request
// ---------------------------------------------------------------------------

struct Request {
    bool     valid = false;      // request line and header block parsed
    bool     notify = false;     // method NOTIFY
    bool     tooBig = false;     // Content-Length above MAX_BODY
    int      slot = -1;          // N of "/evt/N"; -1 when absent
    char     sid[SID_LEN] = {0};
    size_t   headerEnd = 0;      // offset of the first body byte
    size_t   contentLength = 0;
    // Bytes this request occupies in the buffer (header + body). 0 until valid.
    size_t total() const { return valid ? headerEnd + contentLength : 0; }
    // The whole body is in a buffer of `len` bytes.
    bool complete(size_t len) const { return valid && len >= headerEnd + contentLength; }
};

inline bool ieq(const char* a, const char* b, size_t n) {
    for (size_t i = 0; i < n; i++) {
        char x = a[i], y = b[i];
        if (x >= 'A' && x <= 'Z') x = (char)(x + 32);
        if (y >= 'A' && y <= 'Z') y = (char)(y + 32);
        if (x != y) return false;
    }
    return true;
}

// Parses the request line and headers of the first request in buf. Returns
// false while the header block is not complete yet (more bytes needed) and sets
// r.valid once it is. Does not need the body.
inline bool parseRequest(const char* buf, size_t len, Request& r) {
    r = Request();
    const char* hend = nullptr;
    for (size_t i = 0; i + 3 < len; i++) {
        if (buf[i] == '\r' && buf[i + 1] == '\n' && buf[i + 2] == '\r' && buf[i + 3] == '\n') {
            hend = buf + i;
            break;
        }
    }
    if (!hend) return false;
    r.headerEnd = (size_t)(hend - buf) + 4;
    // Request line: METHOD SP path SP HTTP/1.x
    const char* sp = (const char*)memchr(buf, ' ', r.headerEnd);
    if (!sp) return false;
    r.notify = (size_t)(sp - buf) == 6 && memcmp(buf, "NOTIFY", 6) == 0;
    const char* path = sp + 1;
    const char* eol = (const char*)memchr(buf, '\r', r.headerEnd);
    if (!eol) return false;
    static const char pre[] = "/evt/";
    if ((size_t)(eol - path) > sizeof(pre) - 1 && memcmp(path, pre, sizeof(pre) - 1) == 0) {
        int slot = 0;
        const char* d = path + sizeof(pre) - 1;
        int digits = 0;
        while (d < eol && *d >= '0' && *d <= '9' && digits < 3) { slot = slot * 10 + (*d - '0'); d++; digits++; }
        if (digits) r.slot = slot;
    }
    // Headers.
    const char* p = eol + 2;
    while (p < hend + 2) {
        const char* le = (const char*)memchr(p, '\r', (size_t)(buf + r.headerEnd - p));
        if (!le || le == p) break;
        const char* colon = (const char*)memchr(p, ':', (size_t)(le - p));
        if (colon) {
            const size_t nl = (size_t)(colon - p);
            const char* v = colon + 1;
            while (v < le && (*v == ' ' || *v == '\t')) v++;
            const size_t vl = (size_t)(le - v);
            if (nl == 3 && ieq(p, "sid", 3)) {
                const size_t c = vl < SID_LEN - 1 ? vl : SID_LEN - 1;
                memcpy(r.sid, v, c);
                r.sid[c] = '\0';
            } else if (nl == 14 && ieq(p, "content-length", 14)) {
                size_t n = 0;
                for (size_t i = 0; i < vl && v[i] >= '0' && v[i] <= '9'; i++) {
                    n = n * 10 + (size_t)(v[i] - '0');
                    if (n > 1000000) break;
                }
                r.contentLength = n;
            }
        }
        p = le + 2;
    }
    if (r.contentLength > MAX_BODY) r.tooBig = true;
    r.valid = true;
    return true;
}

// ---------------------------------------------------------------------------
// Event payloads
// ---------------------------------------------------------------------------

struct RenderingEvent {
    int master = -1;   // Master volume 0..100, -1 absent
    int lf = -1;
    int rf = -1;
    int mute = -1;     // Master mute 0/1, -1 absent
    bool truncated = false;
};

// RenderingControl NOTIFY body -> volumes and mute. `scratch` receives the
// decoded LastChange (needs about the body length; larger bodies are cut).
inline bool parseRenderingControl(const char* body, size_t len, char* scratch, size_t cap,
                                  RenderingEvent& out) {
    out = RenderingEvent();
    decodeInto(body, len, scratch, cap, &out.truncated);
    bool any = false;
    for (const char* t = scratch; (t = findTag(t, "Volume")) != nullptr; t++) {
        const char* ch; size_t cl; const char* v; size_t vl; int n;
        if (!attrSlice(t, "channel", &ch, &cl) || !attrSlice(t, "val", &v, &vl) || !parseIntSlice(v, vl, &n)) continue;
        if (n < 0 || n > 100) continue;
        if (cl == 6 && memcmp(ch, "Master", 6) == 0) { out.master = n; any = true; }
        else if (cl == 2 && memcmp(ch, "LF", 2) == 0) { out.lf = n; any = true; }
        else if (cl == 2 && memcmp(ch, "RF", 2) == 0) { out.rf = n; any = true; }
    }
    for (const char* t = scratch; (t = findTag(t, "Mute")) != nullptr; t++) {
        const char* ch; size_t cl; const char* v; size_t vl; int n;
        if (!attrSlice(t, "channel", &ch, &cl) || !attrSlice(t, "val", &v, &vl) || !parseIntSlice(v, vl, &n)) continue;
        if (cl == 6 && memcmp(ch, "Master", 6) == 0 && (n == 0 || n == 1)) { out.mute = n; any = true; }
    }
    return any;
}

struct GroupEvent {
    int volume = -1;   // GroupVolume, -1 absent
    int mute = -1;     // GroupMute 0/1, -1 absent
};

// GroupRenderingControl: plain properties, no LastChange.
inline bool parseGroupRendering(const char* body, size_t len, char* scratch, size_t cap, GroupEvent& out) {
    out = GroupEvent();
    decodeInto(body, len, scratch, cap, nullptr);
    int v;
    if (elementInt(scratch, "GroupVolume", &v) && v >= 0 && v <= 100) out.volume = v;
    if (elementInt(scratch, "GroupMute", &v) && (v == 0 || v == 1)) out.mute = v;
    return out.volume >= 0 || out.mute >= 0;
}

enum Transport : uint8_t { TR_UNKNOWN = 0, TR_PLAYING, TR_PAUSED, TR_STOPPED, TR_TRANSITIONING };

struct AvEvent {
    Transport state = TR_UNKNOWN;
    bool      hasTrack = false;
    char      title[96] = {0};
    char      artist[96] = {0};
    char      album[96] = {0};
    char      artUri[160] = {0};
};

// Copies the text slice into dst (decoded once, truncated, NUL terminated).
inline void copyDecoded(const char* s, size_t n, char* dst, size_t cap) {
    if (!cap) return;
    size_t c = n < cap - 1 ? n : cap - 1;
    memcpy(dst, s, c);
    dst[c] = '\0';
    size_t d = decodeInPlace(dst, c);
    dst[d] = '\0';
}

// AVTransport NOTIFY: TransportState and the track metadata. The scratch is
// consumed (decoded in place, twice for the metadata attribute).
inline bool parseAvTransport(const char* body, size_t len, char* scratch, size_t cap, AvEvent& out) {
    out = AvEvent();
    bool trunc = false;
    decodeInto(body, len, scratch, cap, &trunc);
    bool any = false;
    const char* ts = findTag(scratch, "TransportState");
    const char* v; size_t vl;
    if (ts && attrSlice(ts, "val", &v, &vl)) {
        if (vl == 7 && memcmp(v, "PLAYING", 7) == 0) out.state = TR_PLAYING;
        else if (vl == 15 && memcmp(v, "PAUSED_PLAYBACK", 15) == 0) out.state = TR_PAUSED;
        else if (vl == 7 && memcmp(v, "STOPPED", 7) == 0) out.state = TR_STOPPED;
        else if (vl == 13 && memcmp(v, "TRANSITIONING", 13) == 0) out.state = TR_TRANSITIONING;
        any = any || out.state != TR_UNKNOWN;
    }
    const char* md = findTag(scratch, "CurrentTrackMetaData");
    if (md && attrSlice(md, "val", &v, &vl) && vl > 0) {
        char* didl = const_cast<char*>(v);
        didl[vl] = '\0';                            // closing quote, ours to overwrite
        const size_t dl = decodeInPlace(didl, vl);   // decode 2: the DIDL-Lite document
        didl[dl] = '\0';
        const char* t; size_t tl;
        if (elementText(didl, "dc:title", &t, &tl)) { copyDecoded(t, tl, out.title, sizeof(out.title)); out.hasTrack = true; }
        if (elementText(didl, "dc:creator", &t, &tl)) copyDecoded(t, tl, out.artist, sizeof(out.artist));
        if (elementText(didl, "upnp:album", &t, &tl)) copyDecoded(t, tl, out.album, sizeof(out.album));
        if (elementText(didl, "upnp:albumArtURI", &t, &tl)) copyDecoded(t, tl, out.artUri, sizeof(out.artUri));
        any = any || out.hasTrack;
    }
    return any;
}

// ZoneGroupTopology: whether the NOTIFY carries ZoneGroupState, and its text
// (still entity-encoded) as a slice of body. The topology itself is parsed by
// sonos_topology.h, which is a later step and not wired up yet.
inline bool zoneGroupState(const char* body, size_t len, size_t* off, size_t* n) {
    static const char open[] = "<ZoneGroupState>";
    static const char close[] = "</ZoneGroupState>";
    const size_t ol = sizeof(open) - 1, cl = sizeof(close) - 1;
    for (size_t i = 0; i + ol <= len; i++) {
        if (memcmp(body + i, open, ol) != 0) continue;
        for (size_t j = i + ol; j + cl <= len; j++) {
            if (memcmp(body + j, close, cl) == 0) {
                *off = i + ol;
                *n = j - (i + ol);
                return true;
            }
        }
        return false;
    }
    return false;
}

// ---------------------------------------------------------------------------
// Subscription bookkeeping
// ---------------------------------------------------------------------------

enum Svc : uint8_t { SVC_RENDERING = 0, SVC_GROUP_RENDERING, SVC_AVTRANSPORT, SVC_TOPOLOGY };
enum SubState : uint8_t { SUB_NONE = 0, SUB_ACTIVE, SUB_FAILED };

struct Sub {
    bool     used = false;
    uint32_t ip = 0;               // packed IPv4, any byte order as long as it is consistent
    uint8_t  svc = SVC_RENDERING;
    char     sid[SID_LEN] = {0};
    SubState state = SUB_NONE;
    uint32_t grantedS = 0;
    uint32_t renewAtMs = 0;
    uint32_t expireAtMs = 0;
    uint8_t  failures = 0;
    uint32_t nextTryMs = 0;
};

struct Table {
    Sub s[MAX_SUBS];
};

struct Want {
    uint32_t ip;
    uint8_t  svc;
};

struct Leaver {
    uint32_t ip;
    uint8_t  svc;
    char     sid[SID_LEN];
};

struct SyncResult {
    int    added[MAX_SUBS] = {};  // slots newly created (state NONE, due at once)
    int    nAdded = 0;
    Leaver leavers[MAX_SUBS] = {};  // removed from the table; the caller UNSUBSCRIBEs best effort
    int    nLeavers = 0;
};

inline int findSub(const Table& t, uint32_t ip, uint8_t svc) {
    for (int i = 0; i < MAX_SUBS; i++)
        if (t.s[i].used && t.s[i].ip == ip && t.s[i].svc == svc) return i;
    return -1;
}

inline int findBySid(const Table& t, const char* sid) {
    if (!sid || !sid[0]) return -1;
    for (int i = 0; i < MAX_SUBS; i++)
        if (t.s[i].used && t.s[i].sid[0] && strncmp(t.s[i].sid, sid, SID_LEN) == 0) return i;
    return -1;
}

// A NOTIFY for callback slot `slot` carrying `sid`. Returns the slot when both
// agree, -1 otherwise (unknown, stale or spoofed).
inline int matchNotify(const Table& t, int slot, const char* sid) {
    if (slot < 0 || slot >= MAX_SUBS || !t.s[slot].used || t.s[slot].state != SUB_ACTIVE) return -1;
    if (!sid || strncmp(t.s[slot].sid, sid, SID_LEN) != 0) return -1;
    return slot;
}

// Makes the table match `wanted`: entries no longer wanted are removed and
// returned as leavers, new ones are created. Existing ones are untouched.
inline void sync(Table& t, const Want* wanted, int n, SyncResult& res) {
    res.nAdded = 0;
    res.nLeavers = 0;
    for (int i = 0; i < MAX_SUBS; i++) {
        if (!t.s[i].used) continue;
        bool keep = false;
        for (int k = 0; k < n; k++)
            if (wanted[k].ip == t.s[i].ip && wanted[k].svc == t.s[i].svc) { keep = true; break; }
        if (keep) continue;
        if (t.s[i].sid[0] && res.nLeavers < MAX_SUBS) {
            Leaver& l = res.leavers[res.nLeavers++];
            l.ip = t.s[i].ip;
            l.svc = t.s[i].svc;
            memcpy(l.sid, t.s[i].sid, SID_LEN);
        }
        t.s[i] = Sub();
    }
    for (int k = 0; k < n; k++) {
        if (findSub(t, wanted[k].ip, wanted[k].svc) >= 0) continue;
        for (int i = 0; i < MAX_SUBS; i++) {
            if (t.s[i].used) continue;
            t.s[i] = Sub();
            t.s[i].used = true;
            t.s[i].ip = wanted[k].ip;
            t.s[i].svc = wanted[k].svc;
            res.added[res.nAdded++] = i;
            break;
        }
    }
}

// "Second-1800" -> 1800. "infinite" or garbage -> 0.
inline uint32_t parseTimeout(const char* v) {
    if (!v) return 0;
    while (*v == ' ') v++;
    if (strncmp(v, "Second-", 7) != 0) return 0;
    v += 7;
    uint32_t n = 0;
    int digits = 0;
    while (*v >= '0' && *v <= '9' && digits < 9) { n = n * 10 + (uint32_t)(*v - '0'); v++; digits++; }
    return digits ? n : 0;
}

inline uint32_t clampGranted(uint32_t g) {
    if (g == 0) return DEFAULT_TIMEOUT_S;
    if (g < MIN_TIMEOUT_S) return MIN_TIMEOUT_S;
    if (g > MAX_TIMEOUT_S) return MAX_TIMEOUT_S;
    return g;
}

// A SUBSCRIBE (sid given) or renewal (sid null) was accepted.
inline void onGranted(Sub& s, const char* sid, uint32_t grantedS, uint32_t now) {
    if (sid) {
        strncpy(s.sid, sid, SID_LEN - 1);
        s.sid[SID_LEN - 1] = '\0';
    }
    s.grantedS = clampGranted(grantedS);
    s.state = SUB_ACTIVE;
    s.failures = 0;
    s.renewAtMs = now + s.grantedS * 500u;      // half the grant
    s.expireAtMs = now + s.grantedS * 1000u;
}

inline uint32_t backoffMs(uint8_t failures) {
    if (failures == 0) return 0;
    uint32_t b = BACKOFF_FIRST_MS;
    for (uint8_t i = 1; i < failures && b < BACKOFF_MAX_MS; i++) b *= 2;
    return b > BACKOFF_MAX_MS ? BACKOFF_MAX_MS : b;
}

// A request failed (non-200, timeout, no SID). The next try is a fresh
// SUBSCRIBE after the back-off; the old SID is dropped.
inline void onFail(Sub& s, uint32_t now) {
    if (s.failures < 255) s.failures++;
    s.state = SUB_FAILED;
    s.sid[0] = '\0';
    s.nextTryMs = now + backoffMs(s.failures);
}

inline bool pausedAfter(const Sub& s) { return s.used && s.failures >= PAUSE_FAILURES; }

inline bool renewDue(const Sub& s, uint32_t now) {
    return s.used && s.state == SUB_ACTIVE && due(now, s.renewAtMs);
}
inline bool expired(const Sub& s, uint32_t now) {
    return s.used && s.state == SUB_ACTIVE && due(now, s.expireAtMs);
}

enum Action : uint8_t { ACT_NONE = 0, ACT_SUBSCRIBE, ACT_RENEW };

// Next request to send: renewals first, then new or retried subscriptions.
// An expired subscription is treated as gone and subscribed afresh.
inline Action nextAction(Table& t, uint32_t now, int* slot) {
    for (int i = 0; i < MAX_SUBS; i++) {
        Sub& s = t.s[i];
        if (!s.used) continue;
        if (expired(s, now)) { s.state = SUB_NONE; s.sid[0] = '\0'; s.nextTryMs = now; }
    }
    for (int i = 0; i < MAX_SUBS; i++) {
        if (renewDue(t.s[i], now)) { *slot = i; return ACT_RENEW; }
    }
    for (int i = 0; i < MAX_SUBS; i++) {
        const Sub& s = t.s[i];
        if (!s.used || s.state == SUB_ACTIVE) continue;
        if (s.failures > 0 && !due(now, s.nextTryMs)) continue;   // backing off
        *slot = i;
        return ACT_SUBSCRIBE;
    }
    return ACT_NONE;
}

// Every wanted subscription is active and unexpired, and there is at least one.
inline bool healthy(const Table& t, uint32_t now) {
    int n = 0;
    for (int i = 0; i < MAX_SUBS; i++) {
        if (!t.s[i].used) continue;
        if (t.s[i].state != SUB_ACTIVE || expired(t.s[i], now)) return false;
        n++;
    }
    return n > 0;
}

}  // namespace sonos_events
