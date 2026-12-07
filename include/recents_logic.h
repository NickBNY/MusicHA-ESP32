#pragma once
/**
 * The "recent" tile grid: what is remembered, how it is stored and how the
 * candidates are merged. No Arduino, FreeRTOS or LVGL, so `pio test -e native`
 * covers it (test/test_recents). The firmware glue is src/recents.cpp.
 *
 *   Ring      the 16 most recent things played, newest first, no duplicates.
 *   serialize / parse   one NVS string, US (0x1F) between fields, LF between
 *             lines, never more than MAX_TEXT bytes.
 *   compose   the grid's candidates (ring first, then favourites) with
 *             duplicates merged and a per-type quota so one source cannot
 *             starve the others.
 *   Observer  decides when music that was started elsewhere (the Sonos app) has
 *             been playing long enough to be remembered.
 *
 * Time is always a parameter and always compared as (int32_t)(now - at), so the
 * millis() rollover is just another number.
 */
#include <stddef.h>
#include <stdint.h>
#include <string.h>
namespace recents {
constexpr int    RING_MAX    = 16;
constexpr size_t TITLE_MAX   = 40;
constexpr size_t SUB_MAX     = 32;
constexpr size_t URI_MAX     = 160;
constexpr size_t META_MAX    = 640;
constexpr size_t MAX_TEXT    = 3600;     // the NVS string; the partition is the 20 KB default
constexpr char   US          = '\x1f';
// Observer timing.
constexpr uint32_t STABLE_MS      = 8000;
constexpr uint32_t SESSION_GAP_MS = 600000UL;   // 10 min of not playing ends a session
// ── Hashing and normalisation ────────────────────────────────────────────────
constexpr uint32_t FNV_BASIS = 2166136261u;
inline uint32_t fnv1a(const char* s, size_t n, uint32_t h = FNV_BASIS) {
    for (size_t i = 0; i < n; i++) { h ^= (uint8_t)s[i]; h *= 16777619u; }
    return h;
}
inline uint32_t fnv1a(const char* s) { return s ? fnv1a(s, strlen(s)) : FNV_BASIS; }
inline char lowerAscii(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c; }
inline bool isSpace(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }
// Lower-case, trimmed, runs of whitespace collapsed to one space. Returns the length.
inline size_t normTitle(const char* in, char* out, size_t cap) {
    if (!out || cap == 0) return 0;
    size_t n = 0;
    bool pendingSpace = false;
    for (const char* p = in ? in : ""; *p; p++) {
        if (isSpace(*p)) { pendingSpace = n > 0; continue; }
        if (pendingSpace) { if (n + 1 >= cap) break; out[n++] = ' '; pendingSpace = false; }
        if (n + 1 >= cap) break;
        out[n++] = lowerAscii(*p);
    }
    out[n] = '\0';
    return n;
}
// Lower-case; everything before '?' is kept, plus the sid= value of the query when
// present (a streaming service id), so two different services never collide on a
// shared object id. The x-rincon-cpcontainer: prefix is kept as it is. Before the
// '?', %XX escapes and the XML entities (&amp; &lt; &gt; &quot; &apos;) are decoded,
// so the same id written escaped by one source and plain by another is one key.
inline int hexVal(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}
inline size_t normUri(const char* in, char* out, size_t cap) {
    if (!out || cap == 0) return 0;
    size_t n = 0;
    const char* p = in ? in : "";
    for (; *p && *p != '?'; p++) {
        if (n + 1 >= cap) break;
        char c = *p;
        if (c == '%' && hexVal(p[1]) >= 0 && hexVal(p[2]) >= 0 && (hexVal(p[1]) | hexVal(p[2])) != 0) {
            c = (char)(hexVal(p[1]) * 16 + hexVal(p[2]));
            p += 2;
        } else if (c == '&') {
            static const struct { const char* ent; char ch; } ents[] = {
                {"&amp;", '&'}, {"&lt;", '<'}, {"&gt;", '>'}, {"&quot;", '"'}, {"&apos;", '\''}};
            for (const auto& e : ents) {
                const size_t l = strlen(e.ent);
                if (strncmp(p, e.ent, l) == 0) { c = e.ch; p += l - 1; break; }
            }
        }
        out[n++] = lowerAscii(c);
    }
    if (*p == '?') {
        const char* q = strstr(p, "sid=");
        if (q) {
            q += 4;
            const char* pre = "|sid=";
            for (const char* s = pre; *s && n + 1 < cap; s++) out[n++] = *s;
            for (; *q && *q != '&' && n + 1 < cap; q++) out[n++] = lowerAscii(*q);
        }
    }
    out[n] = '\0';
    return n;
}
// 0 means "no uri": such an entry never matches on uri.
inline uint32_t keyUri(const char* uri) {
    char b[URI_MAX + 8];
    const size_t n = normUri(uri, b, sizeof(b));
    return n ? fnv1a(b, n) : 0;
}
// 0 means "no title".
inline uint32_t keyTitle(const char* title) {
    char b[TITLE_MAX * 2];
    const size_t n = normTitle(title, b, sizeof(b));
    return n ? fnv1a(b, n) : 0;
}
// Hash of the normalised "title|sub": the identity a tile is checked against on tap.
inline uint32_t keyTitleSub(const char* title, const char* sub) {
    char b[TITLE_MAX * 2], c[SUB_MAX * 2];
    const size_t n = normTitle(title, b, sizeof(b));
    const size_t m = normTitle(sub, c, sizeof(c));
    uint32_t h = fnv1a(b, n);
    h = fnv1a("|", 1, h);
    return fnv1a(c, m, h);
}
// The sub line carries information unless it is empty or one of the generic fillers.
inline bool subInformative(const char* sub) {
    char b[SUB_MAX * 2];
    const size_t n = normTitle(sub, b, sizeof(b));
    if (n == 0) return false;
    return strcmp(b, "favorite") != 0 && strcmp(b, "radio") != 0;
}
inline bool validType(char t) { return t == 'A' || t == 'F' || t == 'S'; }
inline bool validPlay(char p) { return p == 'C' || p == 'P' || p == 'U' || p == 'X'; }
// Types are duplicates of each other when equal or when either is the generic F.
inline bool typesCompatible(char a, char b) { return a == b || a == 'F' || b == 'F'; }
// ── Entry ────────────────────────────────────────────────────────────────────
struct Entry {
    char type = 'F';          // A album, F favourite/other, S station
    char play = 'U';          // C container, P playlist, U uri, X Plex reference (plex:<kind>:<id>)
    char title[TITLE_MAX] = {0};
    char sub[SUB_MAX]     = {0};
    char uri[URI_MAX]     = {0};
    char meta[META_MAX]   = {0};
    bool hasMeta() const { return meta[0] != '\0'; }
};
// Copies src into dst (capacity cap) replacing control characters with a space and
// never cutting a UTF-8 sequence. Returns false when src did not fit (nothing is
// truncated unless allowTrunc).
inline bool copyClean(char* dst, size_t cap, const char* src, bool allowTrunc) {
    size_t n = 0;
    const char* p = src ? src : "";
    for (; *p; p++) {
        if (n + 1 >= cap) {
            if (!allowTrunc) { dst[0] = '\0'; return false; }
            // A cut inside a multi-byte sequence: back up past it.
            if (((uint8_t)*p & 0xC0) == 0x80) {
                while (n > 0 && ((uint8_t)dst[n - 1] & 0xC0) == 0x80) n--;
                if (n > 0 && (uint8_t)dst[n - 1] >= 0xC0) n--;
            }
            break;
        }
        const uint8_t c = (uint8_t)*p;
        dst[n++] = (c < 0x20 || c == 0x7f) ? ' ' : (char)c;
    }
    dst[n] = '\0';
    return true;
}
// Builds a storable entry. False when it cannot be stored: bad type or play kind,
// empty title or uri, or a uri that does not fit (a cut uri would play the wrong
// thing). A title/sub that is too long is shortened; metadata that is too long is
// not stored at all (a cut DIDL fails silently when replayed).
inline bool makeEntry(Entry& e, char type, char play, const char* title, const char* sub,
                      const char* uri, const char* meta = "") {
    e = Entry();
    if (!validType(type) || !validPlay(play)) return false;
    if (!title || !*title || !uri || !*uri) return false;
    e.type = type;
    e.play = play;
    copyClean(e.title, sizeof(e.title), title, true);
    copyClean(e.sub, sizeof(e.sub), sub, true);
    if (!copyClean(e.uri, sizeof(e.uri), uri, false)) { e = Entry(); return false; }
    if (!copyClean(e.meta, sizeof(e.meta), meta, false)) e.meta[0] = '\0';
    if (!e.title[0]) { e = Entry(); return false; }
    return true;
}
inline bool isDuplicate(const Entry& a, const Entry& b) {
    const uint32_t ua = keyUri(a.uri), ub = keyUri(b.uri);
    if (ua != 0 && ua == ub) return true;
    const uint32_t ta = keyTitle(a.title), tb = keyTitle(b.title);
    return ta != 0 && ta == tb && typesCompatible(a.type, b.type);
}
// ── Ring ─────────────────────────────────────────────────────────────────────
class Ring {
public:
    int count() const { return n_; }
    const Entry& at(int i) const { return e_[i]; }
    void clear() { n_ = 0; }
    // Newest first. An entry that duplicates an existing one replaces it at the
    // front: the newest position wins, the more informative sub line wins, and a
    // replayable payload (the one with metadata) is not lost to one without.
    void push(const Entry& in) {
        Entry m = in;
        for (int i = 0; i < n_;) {
            if (!isDuplicate(m, e_[i])) { i++; continue; }
            merge(m, e_[i]);
            remove(i);
        }
        if (n_ == RING_MAX) n_--;               // the oldest falls off
        for (int i = n_; i > 0; i--) e_[i] = e_[i - 1];
        e_[0] = m;
        n_++;
    }
    // Used by parse(): keeps the stored order, no merging.
    bool append(const Entry& in) {
        if (n_ >= RING_MAX) return false;
        e_[n_++] = in;
        return true;
    }
private:
    static void merge(Entry& m, const Entry& old) {
        if (m.type == 'F' && old.type != 'F') m.type = old.type;
        if (!subInformative(m.sub) && subInformative(old.sub)) memcpy(m.sub, old.sub, sizeof(m.sub));
        // A Plex reference (X) has no metadata, so the rule below would let a track the
        // observer saw (play U, a URL that can carry a token) replace it. Keep the reference.
        if (old.play == 'X' && m.play == 'U') {
            m.play = old.play;
            memcpy(m.uri, old.uri, sizeof(m.uri));
            memcpy(m.meta, old.meta, sizeof(m.meta));
        } else if (!m.hasMeta() && old.hasMeta()) {
            m.play = old.play;
            memcpy(m.uri, old.uri, sizeof(m.uri));
            memcpy(m.meta, old.meta, sizeof(m.meta));
        }
    }
    void remove(int i) {
        for (int k = i; k + 1 < n_; k++) e_[k] = e_[k + 1];
        n_--;
    }
    Entry e_[RING_MAX + 1];
    int   n_ = 0;
};
// ── Serialize / parse ────────────────────────────────────────────────────────
inline size_t lineLen(const Entry& e, bool withMeta) {
    return 1 + 1 + 1 + 1 + strlen(e.title) + 1 + strlen(e.sub) + 1 + strlen(e.uri) + 1 +
           (withMeta ? strlen(e.meta) : 0) + 1;
}
// Writes the ring as text into out (capacity cap). The text never exceeds
// min(cap - 1, MAX_TEXT) bytes: to fit, the metadata of the oldest entries goes
// first (a replay then falls back to a favourites title match), then the oldest
// entries themselves. Returns the number of bytes written (excluding the NUL).
inline size_t serialize(const Ring& r, char* out, size_t cap) {
    if (!out || cap == 0) return 0;
    size_t budget = cap - 1;
    if (budget > MAX_TEXT) budget = MAX_TEXT;
    bool   meta[RING_MAX];
    size_t total = 0;
    int    n = r.count();
    for (int i = 0; i < n; i++) { meta[i] = true; total += lineLen(r.at(i), true); }
    for (int i = n - 1; i >= 0 && total > budget; i--) {
        if (!r.at(i).hasMeta()) continue;
        total -= lineLen(r.at(i), true) - lineLen(r.at(i), false);
        meta[i] = false;
    }
    while (n > 0 && total > budget) {
        n--;
        total -= lineLen(r.at(n), meta[n]);
    }
    size_t w = 0;
    for (int i = 0; i < n; i++) {
        const Entry& e = r.at(i);
        out[w++] = e.type; out[w++] = US;
        out[w++] = e.play; out[w++] = US;
        size_t l = strlen(e.title); memcpy(out + w, e.title, l); w += l; out[w++] = US;
        l = strlen(e.sub);          memcpy(out + w, e.sub, l);   w += l; out[w++] = US;
        l = strlen(e.uri);          memcpy(out + w, e.uri, l);   w += l; out[w++] = US;
        if (meta[i]) { l = strlen(e.meta); memcpy(out + w, e.meta, l); w += l; }
        out[w++] = '\n';
    }
    out[w] = '\0';
    return w;
}
// Replaces the ring's content with the text. Lines that do not parse (wrong field
// count, bad type or play kind, empty title or uri, field too long) are skipped.
// Returns the number of entries kept.
inline int parse(const char* text, Ring& r) {
    r.clear();
    if (!text) return 0;
    const char* p = text;
    while (*p && r.count() < RING_MAX) {
        const char* eol = strchr(p, '\n');
        const size_t len = eol ? (size_t)(eol - p) : strlen(p);
        const char* f[6];
        size_t      fl[6];
        int         nf = 0;
        size_t      start = 0;
        bool        tooMany = false;
        for (size_t i = 0; i <= len; i++) {
            if (i == len || p[i] == US) {
                if (nf >= 6) { tooMany = true; break; }
                f[nf] = p + start; fl[nf] = i - start; nf++;
                start = i + 1;
            }
        }
        if (!tooMany && nf == 6 && fl[0] == 1 && fl[1] == 1 &&
            fl[2] > 0 && fl[2] < TITLE_MAX && fl[3] < SUB_MAX && fl[4] > 0 && fl[4] < URI_MAX &&
            fl[5] < META_MAX && validType(f[0][0]) && validPlay(f[1][0])) {
            Entry e;
            e.type = f[0][0];
            e.play = f[1][0];
            memcpy(e.title, f[2], fl[2]); e.title[fl[2]] = '\0';
            memcpy(e.sub,   f[3], fl[3]); e.sub[fl[3]]   = '\0';
            memcpy(e.uri,   f[4], fl[4]); e.uri[fl[4]]   = '\0';
            memcpy(e.meta,  f[5], fl[5]); e.meta[fl[5]]  = '\0';
            r.append(e);
        }
        if (!eol) break;
        p = eol + 1;
    }
    return r.count();
}
// ── Compose ──────────────────────────────────────────────────────────────────
// One grid candidate. src/idx/key say where a tap goes ('R' ring, 'F' favourites);
// the other fields are what de-duplication needs.
struct Item {
    char     src = 'R';
    int      idx = 0;
    uint32_t key = 0;          // keyTitleSub of what is painted; checked again on tap
    char     type = 'F';
    uint32_t keyU = 0;         // 0 = no uri
    uint32_t keyT = 0;         // keyTitle, 0 = no title
    bool     subInfo = false;  // the sub line says something
    bool     hasMeta = false;  // replayable without a lookup
};
inline bool isDuplicate(const Item& a, const Item& b) {
    if (a.keyU != 0 && a.keyU == b.keyU) return true;
    return a.keyT != 0 && a.keyT == b.keyT && typesCompatible(a.type, b.type);
}
inline int typeSlot(char t) { return t == 'A' ? 0 : t == 'S' ? 1 : 2; }
// in[] is in candidate order (ring newest first, then favourites). Duplicates are
// merged into the earlier position, which keeps the payload that has metadata and
// then the one with the informative sub line. Reserves slots/4 per type among what
// exists, fills the rest in order, and returns the picks in candidate order,
// at most min(slots, maxOut). Looks at the first 64 candidates only.
inline int compose(const Item* in, int n, int slots, Item* out, int maxOut) {
    if (!in || !out || n <= 0 || slots <= 0 || maxOut <= 0) return 0;
    if (slots > maxOut) slots = maxOut;
    constexpr int CAP = 64;
    Item d[CAP];
    int  m = 0;
    for (int i = 0; i < n && i < CAP; i++) {
        int dup = -1;
        for (int k = 0; k < m; k++) if (isDuplicate(in[i], d[k])) { dup = k; break; }
        if (dup < 0) { d[m++] = in[i]; continue; }
        Item& w = d[dup];
        const Item& c = in[i];
        const char type = (w.type == 'F' && c.type != 'F') ? c.type : w.type;
        const bool better = (!w.hasMeta && c.hasMeta) || (w.hasMeta == c.hasMeta && !w.subInfo && c.subInfo);
        if (better) w = c;
        w.type = type;
        if (w.keyU == 0) w.keyU = c.keyU;
    }
    bool pick[CAP] = {false};
    int  picked = 0;
    const int q = slots / 4;
    int  taken[3] = {0, 0, 0};
    for (int i = 0; i < m && picked < slots; i++) {
        const int s = typeSlot(d[i].type);
        if (taken[s] < q) { taken[s]++; pick[i] = true; picked++; }
    }
    for (int i = 0; i < m && picked < slots; i++) {
        if (!pick[i]) { pick[i] = true; picked++; }
    }
    int o = 0;
    for (int i = 0; i < m && o < maxOut; i++) if (pick[i]) out[o++] = d[i];
    return o;
}
// ── Observer ─────────────────────────────────────────────────────────────────
// Feeds on the player's state about once per UI tick. tick() returns true exactly
// when the current key should be recorded: it has been playing without a break for
// STABLE_MS, and it is not the thing recorded last in this play session. A session
// ends after SESSION_GAP_MS of not playing; recording a different key also ends it
// for the earlier one. Line-in and TV are never recorded.
class Observer {
public:
    bool tick(uint32_t now, bool playing, bool lineInOrTv, uint32_t key) {
        if (lineInOrTv || key == 0) { cand_ = 0; return false; }
        if (!playing) { cand_ = 0; return false; }
        if (hasPlayed_ && (int32_t)(now - lastPlaying_) >= (int32_t)SESSION_GAP_MS) recordedValid_ = false;
        lastPlaying_ = now;
        hasPlayed_ = true;
        if (key != cand_) { cand_ = key; candSince_ = now; return false; }
        if ((int32_t)(now - candSince_) < (int32_t)STABLE_MS) return false;
        if (recordedValid_ && recorded_ == key) return false;
        recorded_ = key;
        recordedValid_ = true;
        return true;
    }
    void reset() { *this = Observer(); }
private:
    uint32_t cand_ = 0, candSince_ = 0, recorded_ = 0, lastPlaying_ = 0;
    bool     recordedValid_ = false, hasPlayed_ = false;
};
// ── NVS write gate ───────────────────────────────────────────────────────────
// Decides when the serialised ring may be written: at most once per WRITE_GAP_MS, never
// when the text hash is unchanged, and a failed write stays dirty to retry after the gap.
class WriteGate {
public:
    static constexpr uint32_t WRITE_GAP_MS = 180000UL;
    void markDirty() { dirty_ = true; }
    bool dirty() const { return dirty_; }
    void setBaseline(uint32_t hash) { lastHash_ = hash; }
    // True when a serialise pass may run now.
    bool due(uint32_t now) const {
        return dirty_ && (!hasWritten_ || (uint32_t)(now - lastWrite_) >= WRITE_GAP_MS);
    }
    // Call after serialising. Returns true when the text must be written to flash.
    bool begin(uint32_t now, uint32_t hash) {
        dirty_ = false;
        hasWritten_ = true;
        lastWrite_ = now;
        return hash != lastHash_;
    }
    void committed(uint32_t hash) { lastHash_ = hash; }
    void failed() { dirty_ = true; }
private:
    uint32_t lastWrite_ = 0, lastHash_ = 0;
    bool     dirty_ = false, hasWritten_ = false;
};
}  // namespace recents
