#pragma once
/**
 * Plex music source, the part that needs no Arduino, FreeRTOS or LVGL, so
 * `pio test -e native -f test_plex` covers it. The firmware glue (HTTP, UI, queueing)
 * lives elsewhere and only calls into this header.
 *
 *   parse*        Plex JSON (ArduinoJson 7 filter, so file paths and summaries are
 *                 never loaded) into fixed row structs.
 *   path / URL    request paths, track stream URLs, art URLs, DIDL-Lite for a Sonos
 *                 queue item. Every builder writes into a caller buffer and returns
 *                 the length, or 0 when it did not fit (the buffer is then empty).
 *   address       parseServerAddress(), classifyStatus(), redactToken(): the typed
 *                 server, what an HTTP result means to the user, and a log scrubber.
 *   refs          plex:album:<id> style references kept in recents (no host, no token).
 *   ChunkDecoder  Transfer-Encoding: chunked, as a push state machine.
 *
 * Buffers are sized by the caller; nothing here allocates except the JsonDocuments
 * inside the parse functions, which are destroyed before they return.
 */
#include <ArduinoJson.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

namespace plex {

constexpr int    PORT_DEFAULT   = 32400;
constexpr size_t KEY_MAX        = 24;
constexpr size_t TITLE_MAX      = 64;
constexpr size_t SUB_MAX        = 48;
constexpr size_t THUMB_MAX      = 96;
constexpr size_t RK_MAX         = 16;   // 15 digits + NUL
constexpr size_t TRACK_TITLE_MAX = 96;
constexpr size_t ARTIST_MAX     = 64;
constexpr size_t ALBUM_MAX      = 64;
constexpr size_t PART_KEY_MAX   = 96;
constexpr size_t CONTAINER_MAX  = 12;
constexpr size_t CODEC_MAX      = 12;
constexpr size_t HOST_MAX       = 64;
constexpr size_t DIDL_MAX       = 1600;  // one DIDL, before the second escape inside the SOAP body

enum class Kind : uint8_t { Section, Artist, Album, Playlist, Track };
enum class Err : uint8_t { Ok, BadJson, NoContainer };

struct Row {
    Kind kind = Kind::Artist;
    char key[KEY_MAX]    = {0};   // section key or ratingKey
    char title[TITLE_MAX] = {0};
    char sub[SUB_MAX]    = {0};
    char thumb[THUMB_MAX] = {0};
    int  tracks = 0;
};

struct Track {
    char     rk[RK_MAX]                  = {0};
    char     title[TRACK_TITLE_MAX]      = {0};
    char     artist[ARTIST_MAX]          = {0};
    char     album[ALBUM_MAX]            = {0};
    char     partKey[PART_KEY_MAX]       = {0};   // empty when the item has no media
    char     container[CONTAINER_MAX]    = {0};
    char     codec[CODEC_MAX]            = {0};
    char     thumb[THUMB_MAX]            = {0};
    uint32_t durationMs = 0;
    int      index = 0;
};

struct Page {
    int total  = 0;   // items on the server for this list
    int offset = 0;   // first item of this page
    int count  = 0;   // rows stored in the caller's array
};

// ── Text helpers ─────────────────────────────────────────────────────────────
// Copies src into dst (capacity cap), never cutting a UTF-8 sequence. Returns the
// bytes copied (excluding the NUL).
inline size_t copyTrunc(char* dst, size_t cap, const char* src) {
    if (!dst || cap == 0) return 0;
    if (!src) src = "";
    size_t len = strlen(src);
    size_t n = len < cap - 1 ? len : cap - 1;
    if (n < len) {
        // src[n] is the first byte left out: if it continues a sequence, drop that sequence.
        while (n > 0 && ((uint8_t)src[n] & 0xC0) == 0x80) n--;
    }
    memcpy(dst, src, n);
    dst[n] = '\0';
    return n;
}

inline bool isDigits(const char* s, size_t maxLen = 15) {
    if (!s || !*s) return false;
    size_t n = 0;
    for (; *s; s++, n++) if (*s < '0' || *s > '9') return false;
    return n <= maxLen;
}

namespace detail {
// Bounded writer. Once a write does not fit, everything after it is ignored and
// done() reports 0 with an empty buffer.
struct Out {
    char*  b;
    size_t cap;
    size_t n = 0;
    bool   ovf = false;
    Out(char* buf, size_t c) : b(buf), cap(c) {
        if (!b || cap == 0) ovf = true; else b[0] = '\0';
    }
    void put(char c) {
        if (ovf) return;
        if (n + 1 >= cap) { ovf = true; return; }
        b[n++] = c;
        b[n] = '\0';
    }
    void str(const char* s) { for (; s && *s; s++) put(*s); }
    void num(long long v) {
        char t[24];
        snprintf(t, sizeof(t), "%lld", v);
        str(t);
    }
    void enc(const char* s) {
        static const char hex[] = "0123456789ABCDEF";
        for (; s && *s; s++) {
            const uint8_t c = (uint8_t)*s;
            const bool plain = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                               (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~';
            if (plain) { put((char)c); continue; }
            put('%'); put(hex[c >> 4]); put(hex[c & 15]);
        }
    }
    void esc(const char* s) {
        for (; s && *s; s++) {
            switch (*s) {
                case '&':  str("&amp;");  break;
                case '<':  str("&lt;");   break;
                case '>':  str("&gt;");   break;
                case '"':  str("&quot;"); break;
                case '\'': str("&apos;"); break;
                default:   put(*s);
            }
        }
    }
    size_t done() {
        if (ovf) { if (b && cap) b[0] = '\0'; return 0; }
        return n;
    }
};
inline char lower(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c; }
inline bool ieq(const char* a, const char* b) {
    if (!a || !b) return false;
    for (; *a && *b; a++, b++) if (lower(*a) != lower(*b)) return false;
    return *a == *b;
}
inline bool iprefix(const char* s, const char* p) {
    if (!s) return false;
    for (; *p; s++, p++) { if (!*s || lower(*s) != lower(*p)) return false; }
    return true;
}
}  // namespace detail

// Percent-encodes everything except A-Z a-z 0-9 - _ . ~ . 0 on overflow (and for "").
inline size_t percentEncode(const char* in, char* out, size_t cap) {
    detail::Out o(out, cap);
    o.enc(in);
    return o.done();
}

// XML-escapes & < > " ' . 0 on overflow (and for "").
inline size_t xmlEscape(const char* in, char* out, size_t cap) {
    detail::Out o(out, cap);
    o.esc(in);
    return o.done();
}

// H:MM:SS
inline size_t fmtDuration(uint32_t ms, char* out, size_t cap) {
    detail::Out o(out, cap);
    const uint32_t s = ms / 1000;
    char t[24];
    snprintf(t, sizeof(t), "%u:%02u:%02u", (unsigned)(s / 3600), (unsigned)((s / 60) % 60), (unsigned)(s % 60));
    o.str(t);
    return o.done();
}

// ── JSON parsing ─────────────────────────────────────────────────────────────
namespace detail {
// Plex sends ids as strings, counts as numbers; take either as text.
inline void copyVar(char* dst, size_t cap, JsonVariantConst v) {
    if (v.is<const char*>()) {
        copyTrunc(dst, cap, v.as<const char*>());
    } else if (v.is<long long>()) {
        char t[24];
        snprintf(t, sizeof(t), "%lld", v.as<long long>());
        copyTrunc(dst, cap, t);
    } else if (cap) {
        dst[0] = '\0';
    }
}
inline Err load(JsonDocument& doc, JsonDocument& filter, const char* json, size_t len, JsonObjectConst& mc) {
    if (!json || len == 0) return Err::BadJson;
    // ArduinoJson is lenient with leading junk (an HTML error page parses as "nothing"),
    // so require an object up front: every Plex answer is one.
    size_t i = 0;
    while (i < len && (json[i] == ' ' || json[i] == '\t' || json[i] == '\r' || json[i] == '\n')) i++;
    if (i >= len || json[i] != '{') return Err::BadJson;
    const DeserializationError e = deserializeJson(doc, json, len, DeserializationOption::Filter(filter));
    if (e) return Err::BadJson;
    mc = doc["MediaContainer"].as<JsonObjectConst>();
    if (mc.isNull()) return Err::NoContainer;
    return Err::Ok;
}
inline void pageFrom(JsonObjectConst mc, int stored, Page& p) {
    p.count = stored;
    p.offset = mc["offset"] | 0;
    p.total = mc["totalSize"] | (mc["size"] | stored);
}
}  // namespace detail

// /library/sections: only music ("artist") libraries are kept.
inline Err parseSections(const char* json, size_t len, Row* rows, int cap, int* n) {
    if (n) *n = 0;
    JsonDocument filter, doc;
    filter["MediaContainer"]["Directory"][0]["key"] = true;
    filter["MediaContainer"]["Directory"][0]["title"] = true;
    filter["MediaContainer"]["Directory"][0]["type"] = true;
    JsonObjectConst mc;
    const Err e = detail::load(doc, filter, json, len, mc);
    if (e != Err::Ok) return e;
    int k = 0;
    for (JsonObjectConst d : mc["Directory"].as<JsonArrayConst>()) {
        if (k >= cap || !rows) break;
        const char* type = d["type"] | "";
        if (strcmp(type, "artist") != 0) continue;
        Row& r = rows[k];
        r = Row();
        r.kind = Kind::Section;
        detail::copyVar(r.key, sizeof(r.key), d["key"]);
        copyTrunc(r.title, sizeof(r.title), d["title"] | "");
        if (!r.key[0]) continue;
        k++;
    }
    if (n) *n = k;
    return Err::Ok;
}

// Artists, albums or playlists. sub: artists "", albums "Artist (year)", playlists "N tracks".
inline Err parseRows(const char* json, size_t len, Kind kind, Row* rows, int cap, Page& page) {
    page = Page();
    JsonDocument filter, doc;
    filter["MediaContainer"]["totalSize"] = true;
    filter["MediaContainer"]["offset"] = true;
    filter["MediaContainer"]["size"] = true;
    static const char* const keys[] = {"ratingKey", "title", "parentTitle", "thumb", "year", "leafCount"};
    for (const char* k : keys) filter["MediaContainer"]["Metadata"][0][k] = true;
    JsonObjectConst mc;
    const Err e = detail::load(doc, filter, json, len, mc);
    if (e != Err::Ok) return e;
    int k = 0;
    for (JsonObjectConst m : mc["Metadata"].as<JsonArrayConst>()) {
        if (k >= cap || !rows) break;
        Row& r = rows[k];
        r = Row();
        r.kind = kind;
        detail::copyVar(r.key, sizeof(r.key), m["ratingKey"]);
        if (!r.key[0]) continue;
        copyTrunc(r.title, sizeof(r.title), m["title"] | "");
        copyTrunc(r.thumb, sizeof(r.thumb), m["thumb"] | "");
        r.tracks = m["leafCount"] | 0;
        char t[160];
        t[0] = '\0';
        if (kind == Kind::Album) {
            const char* artist = m["parentTitle"] | "";
            const int year = m["year"] | 0;
            if (year > 0 && *artist) snprintf(t, sizeof(t), "%s (%d)", artist, year);
            else if (year > 0)       snprintf(t, sizeof(t), "%d", year);
            else                     snprintf(t, sizeof(t), "%s", artist);
        } else if (kind == Kind::Playlist) {
            snprintf(t, sizeof(t), r.tracks == 1 ? "%d track" : "%d tracks", r.tracks);
        }
        copyTrunc(r.sub, sizeof(r.sub), t);
        k++;
    }
    detail::pageFrom(mc, k, page);
    return Err::Ok;
}

// Tracks of an album or playlist. An item without Media keeps an empty partKey.
inline Err parseTracks(const char* json, size_t len, Track* out, int cap, Page& page) {
    page = Page();
    JsonDocument filter, doc;
    filter["MediaContainer"]["totalSize"] = true;
    filter["MediaContainer"]["offset"] = true;
    filter["MediaContainer"]["size"] = true;
    static const char* const keys[] = {"ratingKey", "title", "grandparentTitle", "parentTitle", "thumb",
                                       "parentThumb", "index", "duration"};
    for (const char* k : keys) filter["MediaContainer"]["Metadata"][0][k] = true;
    filter["MediaContainer"]["Metadata"][0]["Media"][0]["audioCodec"] = true;
    filter["MediaContainer"]["Metadata"][0]["Media"][0]["container"] = true;
    filter["MediaContainer"]["Metadata"][0]["Media"][0]["Part"][0]["key"] = true;
    filter["MediaContainer"]["Metadata"][0]["Media"][0]["Part"][0]["container"] = true;
    JsonObjectConst mc;
    const Err e = detail::load(doc, filter, json, len, mc);
    if (e != Err::Ok) return e;
    int k = 0;
    for (JsonObjectConst m : mc["Metadata"].as<JsonArrayConst>()) {
        if (k >= cap || !out) break;
        Track& t = out[k];
        t = Track();
        detail::copyVar(t.rk, sizeof(t.rk), m["ratingKey"]);
        if (!t.rk[0]) continue;
        copyTrunc(t.title, sizeof(t.title), m["title"] | "");
        copyTrunc(t.artist, sizeof(t.artist), m["grandparentTitle"] | "");
        copyTrunc(t.album, sizeof(t.album), m["parentTitle"] | "");
        const char* thumb = m["thumb"] | "";
        if (!*thumb) thumb = m["parentThumb"] | "";
        copyTrunc(t.thumb, sizeof(t.thumb), thumb);
        t.index = m["index"] | 0;
        t.durationMs = m["duration"] | 0u;
        JsonObjectConst media = m["Media"][0];
        JsonObjectConst part = media["Part"][0];
        copyTrunc(t.codec, sizeof(t.codec), media["audioCodec"] | "");
        copyTrunc(t.partKey, sizeof(t.partKey), part["key"] | "");
        const char* cont = media["container"] | "";
        if (!*cont) cont = part["container"] | "";
        copyTrunc(t.container, sizeof(t.container), cont);
        k++;
    }
    detail::pageFrom(mc, k, page);
    return Err::Ok;
}

// ── Request paths ────────────────────────────────────────────────────────────
// Keys are interpolated into paths, so they must be digits only (a section key or
// a ratingKey). Anything else gives 0.
namespace detail {
inline void pageQuery(Out& o, char first, int start, int size) {
    o.put(first);
    o.str("X-Plex-Container-Start=");
    o.num(start < 0 ? 0 : start);
    o.str("&X-Plex-Container-Size=");
    o.num(size < 1 ? 1 : size);
}
}  // namespace detail

inline size_t pathIdentity(char* out, size_t cap) {
    detail::Out o(out, cap);
    o.str("/identity");
    return o.done();
}
inline size_t pathSections(char* out, size_t cap) {
    detail::Out o(out, cap);
    o.str("/library/sections");
    return o.done();
}
// type 8 = artists, 9 = albums (Plex metadata type numbers).
inline size_t pathArtists(const char* section, int start, int size, char* out, size_t cap) {
    if (!isDigits(section)) { if (out && cap) out[0] = '\0'; return 0; }
    detail::Out o(out, cap);
    o.str("/library/sections/"); o.str(section); o.str("/all?type=8&sort=titleSort");
    detail::pageQuery(o, '&', start, size);
    return o.done();
}
inline size_t pathAlbums(const char* section, int start, int size, char* out, size_t cap) {
    if (!isDigits(section)) { if (out && cap) out[0] = '\0'; return 0; }
    detail::Out o(out, cap);
    o.str("/library/sections/"); o.str(section); o.str("/all?type=9&sort=titleSort");
    detail::pageQuery(o, '&', start, size);
    return o.done();
}
inline size_t pathRecentlyAdded(const char* section, int start, int size, char* out, size_t cap) {
    if (!isDigits(section)) { if (out && cap) out[0] = '\0'; return 0; }
    detail::Out o(out, cap);
    o.str("/library/sections/"); o.str(section); o.str("/recentlyAdded?type=9");
    detail::pageQuery(o, '&', start, size);
    return o.done();
}
// Albums of an artist, or tracks of an album: both are the children of a ratingKey.
inline size_t pathChildren(const char* rk, int start, int size, char* out, size_t cap) {
    if (!isDigits(rk)) { if (out && cap) out[0] = '\0'; return 0; }
    detail::Out o(out, cap);
    o.str("/library/metadata/"); o.str(rk); o.str("/children");
    detail::pageQuery(o, '?', start, size);
    return o.done();
}
inline size_t pathPlaylists(int start, int size, char* out, size_t cap) {
    detail::Out o(out, cap);
    o.str("/playlists?playlistType=audio");
    detail::pageQuery(o, '&', start, size);
    return o.done();
}
inline size_t pathPlaylistItems(const char* rk, int start, int size, char* out, size_t cap) {
    if (!isDigits(rk)) { if (out && cap) out[0] = '\0'; return 0; }
    detail::Out o(out, cap);
    o.str("/playlists/"); o.str(rk); o.str("/items");
    detail::pageQuery(o, '?', start, size);
    return o.done();
}
// A single track by ratingKey (replay of a plex:track: reference).
inline size_t pathMetadata(const char* rk, char* out, size_t cap) {
    if (!isDigits(rk)) { if (out && cap) out[0] = '\0'; return 0; }
    detail::Out o(out, cap);
    o.str("/library/metadata/"); o.str(rk);
    return o.done();
}

// ── Formats the speaker can play ─────────────────────────────────────────────
// True when the Sonos list does not cover the codec (or, with no codec, the container),
// so the server must transcode. Unknown means transcode: it always plays.
inline bool needsTranscode(const char* codec, const char* container) {
    using detail::ieq;
    using detail::iprefix;
    if (codec && *codec) {
        return !(ieq(codec, "mp3") || ieq(codec, "aac") || ieq(codec, "alac") || ieq(codec, "flac") ||
                 ieq(codec, "vorbis") || iprefix(codec, "pcm") || ieq(codec, "wav") ||
                 iprefix(codec, "wma") || ieq(codec, "aiff"));
    }
    if (container && *container) {
        return !(ieq(container, "mp3") || ieq(container, "flac") || ieq(container, "wav") ||
                 ieq(container, "aiff") || ieq(container, "aif") || ieq(container, "m4a") ||
                 ieq(container, "mp4") || ieq(container, "aac") || ieq(container, "wma"));
    }
    return true;
}

inline const char* mimeFor(const char* codec, const char* container) {
    using detail::ieq;
    using detail::iprefix;
    if (codec && *codec) {
        if (ieq(codec, "mp3")) return "audio/mpeg";
        if (ieq(codec, "aac")) return (container && ieq(container, "aac")) ? "audio/aac" : "audio/mp4";
        if (ieq(codec, "alac")) return "audio/mp4";
        if (ieq(codec, "flac")) return "audio/flac";
        if (ieq(codec, "vorbis")) return "audio/ogg";
        if (iprefix(codec, "pcm") || ieq(codec, "wav")) return "audio/wav";
        if (iprefix(codec, "wma")) return "audio/x-ms-wma";
        if (ieq(codec, "aiff")) return "audio/aiff";
    }
    if (container && *container) {
        if (ieq(container, "mp3")) return "audio/mpeg";
        if (ieq(container, "flac")) return "audio/flac";
        if (ieq(container, "m4a") || ieq(container, "mp4")) return "audio/mp4";
        if (ieq(container, "aac")) return "audio/aac";
        if (ieq(container, "wav")) return "audio/wav";
        if (ieq(container, "wma")) return "audio/x-ms-wma";
        if (ieq(container, "aiff") || ieq(container, "aif")) return "audio/aiff";
    }
    return "audio/mpeg";
}

// ── URLs the speaker fetches ─────────────────────────────────────────────────
// The token is added as a query parameter only here, because a speaker cannot send
// headers. An empty or null token adds nothing.
namespace detail {
inline void base(Out& o, const char* host, int port) {
    o.str("http://");
    o.str(host);
    o.put(':');
    o.num(port);
}
inline void token(Out& o, const char* tok, char first) {
    if (!tok || !*tok) return;
    o.put(first);
    o.str("X-Plex-Token=");
    o.enc(tok);
}
}  // namespace detail

// True when trackStreamUrl() will use the transcoder for this track.
inline bool usesTranscode(const Track& t) {
    return t.partKey[0] == '\0' || needsTranscode(t.codec, t.container);
}

// Direct: http://host:port<Part.key> as the server returned it. Transcode: mp3 over
// HTTP via the universal transcoder (BENCH: unverified on a speaker). 0 when neither
// is possible (no partKey and no usable ratingKey) or it did not fit.
inline size_t trackStreamUrl(const char* host, int port, const char* token, const Track& t,
                             const char* clientId, char* out, size_t cap) {
    detail::Out o(out, cap);
    detail::base(o, host, port);
    if (!usesTranscode(t)) {
        o.str(t.partKey);
        detail::token(o, token, strchr(t.partKey, '?') ? '&' : '?');
        return o.done();
    }
    if (!isDigits(t.rk)) { if (out && cap) out[0] = '\0'; return 0; }
    char path[40];
    snprintf(path, sizeof(path), "/library/metadata/%s", t.rk);
    o.str("/music/:/transcode/universal/start.mp3?path=");
    o.enc(path);
    o.str("&mediaIndex=0&partIndex=0&protocol=http&directPlay=0&directStream=0&maxAudioBitrate=320");
    o.str("&X-Plex-Client-Identifier=");
    o.enc(clientId ? clientId : "");
    detail::token(o, token, '&');
    return o.done();
}

inline size_t artUrl(const char* host, int port, const char* token, const char* thumb, char* out, size_t cap) {
    if (!thumb || !*thumb) { if (out && cap) out[0] = '\0'; return 0; }
    detail::Out o(out, cap);
    detail::base(o, host, port);
    o.str("/photo/:/transcode?width=400&height=400&minSize=1&upscale=1&url=");
    o.enc(thumb);
    detail::token(o, token, '&');
    return o.done();
}

// ── DIDL-Lite for AddURIToQueue ──────────────────────────────────────────────
namespace detail {
inline bool didlTry(const Track& t, const char* url, const char* art, const char* mime,
                    size_t titleMax, size_t nameMax, char* out, size_t cap, size_t* len) {
    char title[121], artist[81], album[81], dur[16];
    copyTrunc(title, titleMax + 1 < sizeof(title) ? titleMax + 1 : sizeof(title), t.title);
    copyTrunc(artist, nameMax + 1 < sizeof(artist) ? nameMax + 1 : sizeof(artist), t.artist);
    copyTrunc(album, nameMax + 1 < sizeof(album) ? nameMax + 1 : sizeof(album), t.album);
    Out o(out, cap);
    o.str("<DIDL-Lite xmlns=\"urn:schemas-upnp-org:metadata-1-0/DIDL-Lite/\""
          " xmlns:dc=\"http://purl.org/dc/elements/1.1/\""
          " xmlns:upnp=\"urn:schemas-upnp-org:metadata-1-0/upnp/\""
          " xmlns:r=\"urn:schemas-rinconnetworks-com:metadata-1-0/\">"
          "<item id=\"-1\" parentID=\"-1\" restricted=\"true\">");
    o.str("<dc:title>"); o.esc(title); o.str("</dc:title>");
    o.str("<dc:creator>"); o.esc(artist); o.str("</dc:creator>");
    o.str("<upnp:album>"); o.esc(album); o.str("</upnp:album>");
    if (t.index > 0) { o.str("<upnp:originalTrackNumber>"); o.num(t.index); o.str("</upnp:originalTrackNumber>"); }
    if (art && *art) { o.str("<upnp:albumArtURI>"); o.esc(art); o.str("</upnp:albumArtURI>"); }
    o.str("<upnp:class>object.item.audioItem.musicTrack</upnp:class>");
    o.str("<res protocolInfo=\"http-get:*:"); o.str(mime && *mime ? mime : "audio/mpeg"); o.str(":*\"");
    if (t.durationMs > 0) {
        fmtDuration(t.durationMs, dur, sizeof(dur));
        o.str(" duration=\""); o.str(dur); o.put('"');
    }
    o.put('>'); o.esc(url); o.str("</res></item></DIDL-Lite>");
    *len = o.done();
    return *len > 0;
}
}  // namespace detail

// Title is cut at 120 bytes, artist and album at 80 (UTF-8 safe), then escaped. When
// escaping or long URLs push the result past DIDL_MAX (or cap) the text limits halve,
// up to twice, so a pathological title still queues. 0 when it cannot be made to fit.
inline size_t buildDidl(const Track& t, const char* url, const char* art, const char* mime,
                        char* out, size_t cap) {
    if (!out || cap == 0) return 0;
    const size_t lim = cap < DIDL_MAX ? cap : DIDL_MAX;
    size_t titleMax = 120, nameMax = 80, len = 0;
    for (int attempt = 0; attempt < 3; attempt++, titleMax /= 2, nameMax /= 2) {
        if (detail::didlTry(t, url, art, mime, titleMax, nameMax, out, lim, &len)) return len;
    }
    out[0] = '\0';
    return 0;
}

// ── Server address ───────────────────────────────────────────────────────────
// Accepts "host", "host:port", with an optional leading http:// and trailing /.
// Leading and trailing blanks are trimmed; blanks inside, https://, a path, an IPv6
// literal or a port outside 1-65535 are rejected. port defaults to 32400.
inline bool parseServerAddress(const char* in, char* host, size_t cap, int* port) {
    if (!in || !host || cap < 2 || !port) return false;
    host[0] = '\0';
    while (*in == ' ' || *in == '\t') in++;
    size_t len = strlen(in);
    while (len > 0 && (in[len - 1] == ' ' || in[len - 1] == '\t' || in[len - 1] == '\r' || in[len - 1] == '\n')) len--;
    if (detail::iprefix(in, "https://")) return false;
    if (detail::iprefix(in, "http://")) { in += 7; len -= 7; }
    if (len > 0 && in[len - 1] == '/') len--;
    if (len == 0 || len >= 80) return false;
    const char* colon = nullptr;
    for (size_t i = 0; i < len; i++) {
        const char c = in[i];
        if (c == ':') { if (colon) return false; colon = in + i; continue; }
        const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                        c == '.' || c == '-' || c == '_';
        if (!ok) return false;
    }
    const size_t hl = colon ? (size_t)(colon - in) : len;
    if (hl == 0 || hl >= cap || hl > HOST_MAX - 1) return false;
    if (in[0] == '.' || in[0] == '-' || in[hl - 1] == '.' || in[hl - 1] == '-') return false;
    int p = PORT_DEFAULT;
    if (colon) {
        const size_t pl = len - hl - 1;
        if (pl == 0 || pl > 5) return false;
        long v = 0;
        for (size_t i = 0; i < pl; i++) {
            const char c = colon[1 + i];
            if (c < '0' || c > '9') return false;
            v = v * 10 + (c - '0');
        }
        if (v < 1 || v > 65535) return false;
        p = (int)v;
    }
    memcpy(host, in, hl);
    host[hl] = '\0';
    *port = p;
    return true;
}

// ── What an HTTP result means ────────────────────────────────────────────────
enum class Conn : uint8_t { Ok, NotPlex, TokenRejected, NeedSecure, NotFound, Unreachable, OtherHttp };
struct Status {
    Conn        code;
    const char* text;
};
// httpCode is the HTTP status, or the HTTPClient error (<= 0, -1..-11).
inline Status classifyStatus(int httpCode, bool bodyLooksJson) {
    if (httpCode == 200) {
        if (bodyLooksJson) return {Conn::Ok, "Connected"};
        return {Conn::NotPlex, "Not a Plex server answer"};
    }
    if (httpCode == 401) return {Conn::TokenRejected, "Token rejected. Check the token, or allow this panel's network without auth"};
    if (httpCode == 403 || httpCode == 301 || httpCode == 400)
        return {Conn::NeedSecure, "The server wants a secure connection. Set Secure connections to Preferred in the server's Network settings"};
    if (httpCode == 404) return {Conn::NotFound, "Not found on the server"};
    if (httpCode == -5)  // connection lost right after connect: what a Secure-required server does to plain HTTP
        return {Conn::NeedSecure, "The server wants a secure connection. Set Secure connections to Preferred in the server's Network settings"};
    if (httpCode == -7) return {Conn::NotPlex, "Not a Plex server answer"};
    if (httpCode <= 0) return {Conn::Unreachable, "Cannot reach the server"};
    return {Conn::OtherHttp, "The server answered with an error"};
}

// What the settings screen shows for the stored token: its length, never the text.
inline size_t maskedLenText(size_t len, char* out, size_t cap) {
    detail::Out o(out, cap);
    if (len == 0) o.str("not set");
    else { o.str("saved, "); o.num((long long)len); o.str(len == 1 ? " character" : " characters"); }
    return o.done();
}

// Copies in to out with the value of X-Plex-Token= (or the percent-encoded X-Plex-Token%3D)
// replaced by ***. The value ends at & , %26, a blank or a quote. Truncates to fit.
inline size_t redactToken(const char* in, char* out, size_t cap) {
    if (!out || cap == 0) return 0;
    size_t w = 0;
    auto put = [&](char c) { if (w + 1 < cap) out[w++] = c; };
    if (!in) in = "";
    for (size_t i = 0; in[i];) {
        size_t mark = 0;
        if (strncmp(in + i, "X-Plex-Token=", 13) == 0) mark = 13;
        else if (strncmp(in + i, "X-Plex-Token%3D", 15) == 0 || strncmp(in + i, "X-Plex-Token%3d", 15) == 0) mark = 15;
        if (!mark) { put(in[i++]); continue; }
        for (size_t k = 0; k < mark; k++) put(in[i + k]);
        i += mark;
        put('*'); put('*'); put('*');
        while (in[i] && in[i] != '&' && in[i] != ' ' && in[i] != '"' && in[i] != '\'' &&
               strncmp(in + i, "%26", 3) != 0) i++;
    }
    out[w] = '\0';
    return w;
}

// The observer sees the track URL a speaker plays; it must never be stored as a source.
inline bool isPlexMediaUri(const char* uri) {
    return uri && (strstr(uri, "/library/parts/") || strstr(uri, "/music/:/transcode/"));
}

// ── References kept in recents ───────────────────────────────────────────────
// plex:album:<digits>, plex:track:<digits>, plex:playlist:<digits>. No host, no token.
inline size_t makeRef(Kind kind, const char* rk, char* out, size_t cap) {
    const char* word = kind == Kind::Album ? "album" : kind == Kind::Track ? "track"
                     : kind == Kind::Playlist ? "playlist" : nullptr;
    if (!word || !isDigits(rk)) { if (out && cap) out[0] = '\0'; return 0; }
    detail::Out o(out, cap);
    o.str("plex:"); o.str(word); o.put(':'); o.str(rk);
    return o.done();
}
inline bool parseRef(const char* ref, Kind* kind, char* rk, size_t cap) {
    if (!ref || !kind || !rk || cap == 0 || strncmp(ref, "plex:", 5) != 0) return false;
    const char* p = ref + 5;
    Kind k;
    if (strncmp(p, "album:", 6) == 0)         { k = Kind::Album;    p += 6; }
    else if (strncmp(p, "track:", 6) == 0)    { k = Kind::Track;    p += 6; }
    else if (strncmp(p, "playlist:", 9) == 0) { k = Kind::Playlist; p += 9; }
    else return false;
    if (!isDigits(p) || strlen(p) >= cap) return false;
    strcpy(rk, p);
    *kind = k;
    return true;
}

// ── Transfer-Encoding: chunked ───────────────────────────────────────────────
// Push decoder. feed() consumes input and writes decoded bytes to out; it stops early
// when out is full (the caller drains and feeds the rest again) and once the final
// chunk and trailers are read. done() / error() tell where it ended; neither set after
// the input ran out means the body was cut short.
class ChunkDecoder {
public:
    struct Result {
        size_t consumed = 0;
        size_t produced = 0;
    };
    Result feed(const uint8_t* in, size_t n, uint8_t* out, size_t outCap) {
        Result r;
        while (r.consumed < n && st_ != Done && st_ != Error) {
            const uint8_t c = in[r.consumed];
            switch (st_) {
                case SizeLine: {
                    const int h = hexVal(c);
                    if (h >= 0) {
                        if (digits_ >= 8) { st_ = Error; break; }
                        size_ = size_ * 16 + (uint32_t)h;
                        digits_++;
                        r.consumed++;
                    } else if ((c == ';' || c == ' ' || c == '\t') && digits_ > 0) {
                        st_ = SizeExt; r.consumed++;
                    } else if (c == '\r' && digits_ > 0) {
                        st_ = SizeLF; r.consumed++;
                    } else if (c == '\n' && digits_ > 0) {
                        endSize(); r.consumed++;
                    } else {
                        st_ = Error;
                    }
                    break;
                }
                case SizeExt:
                    if (c == '\r') st_ = SizeLF;
                    else if (c == '\n') endSize();
                    r.consumed++;
                    break;
                case SizeLF:
                    if (c == '\n') { endSize(); r.consumed++; } else st_ = Error;
                    break;
                case Data: {
                    size_t room = outCap - r.produced;
                    if (room == 0) return r;
                    size_t m = n - r.consumed;
                    if (m > room) m = room;
                    if (m > remaining_) m = remaining_;
                    memcpy(out + r.produced, in + r.consumed, m);
                    r.produced += m;
                    r.consumed += m;
                    remaining_ -= (uint32_t)m;
                    if (remaining_ == 0) st_ = DataCR;
                    break;
                }
                case DataCR:
                    if (c == '\r') { st_ = DataLF; r.consumed++; }
                    else if (c == '\n') { startSize(); r.consumed++; }
                    else st_ = Error;
                    break;
                case DataLF:
                    if (c == '\n') { startSize(); r.consumed++; } else st_ = Error;
                    break;
                case TrailStart:
                    if (c == '\r') st_ = TrailEndLF;
                    else if (c == '\n') st_ = Done;
                    else st_ = TrailLine;
                    r.consumed++;
                    break;
                case TrailEndLF:
                    if (c == '\n') { st_ = Done; r.consumed++; } else st_ = Error;
                    break;
                case TrailLine:
                    if (c == '\n') st_ = TrailStart;
                    r.consumed++;
                    break;
                default:
                    break;
            }
        }
        return r;
    }
    bool done() const { return st_ == Done; }
    bool error() const { return st_ == Error; }
    void reset() { *this = ChunkDecoder(); }

private:
    enum State : uint8_t { SizeLine, SizeExt, SizeLF, Data, DataCR, DataLF, TrailStart, TrailEndLF, TrailLine, Done, Error };
    static int hexVal(uint8_t c) {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    }
    void startSize() { st_ = SizeLine; size_ = 0; digits_ = 0; }
    void endSize() {
        if (size_ == 0) { st_ = TrailStart; return; }
        remaining_ = size_;
        st_ = Data;
    }
    State    st_ = SizeLine;
    uint32_t size_ = 0, remaining_ = 0;
    int      digits_ = 0;
};

}  // namespace plex
