/**
 * Plex music source, firmware side. See include/plex_client.h and the design note.
 *
 * Network rules (SDIO crash defence, same envelope as album art): plain HTTP only, one Plex
 * conversation at a time, sdioPreWait() then network_mutex, small SO_RCVBUF, bounded body read.
 * Logs carry counts and codes only: never a URL, token or DIDL.
 */
#include "plex_client.h"
#include "ui_common.h"
#include "config.h"
#include "favorites.h"
#include "ui_network_guard.h"
#include <WiFi.h>
#include <HTTPClient.h>
#include <lwip/sockets.h>
#include <lwip/netdb.h>
#include <fcntl.h>
#include <esp_heap_caps.h>

// ── Config ──────────────────────────────────────────────────────────────────
static bool     s_loaded = false;
static bool     s_on = false;
static char     s_host[plex::HOST_MAX] = {0};
static int      s_port = plex::PORT_DEFAULT;
static char     s_token[64] = {0};
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;   // status text and config copies

static const size_t TOKEN_MAX = 63;

static void loadFromNvs() {
    s_on = wifiPrefs.getBool(NVS_KEY_PLEX_ON, false);
    const String hostText = wifiPrefs.getString(NVS_KEY_PLEX_HOST, "");
    const String tok = wifiPrefs.getString(NVS_KEY_PLEX_TOKEN, "");
    char h[plex::HOST_MAX] = {0};
    int p = plex::PORT_DEFAULT;
    if (!hostText.length() || !plex::parseServerAddress(hostText.c_str(), h, sizeof(h), &p)) {
        h[0] = '\0';
        p = plex::PORT_DEFAULT;
    }
    portENTER_CRITICAL(&s_mux);
    strlcpy(s_host, h, sizeof(s_host));
    s_port = p;
    strlcpy(s_token, tok.c_str(), sizeof(s_token));
    s_loaded = true;
    portEXIT_CRITICAL(&s_mux);
}
void plexInit() { if (!s_loaded) loadFromNvs(); }
bool plexEnabled() { plexInit(); return s_on; }
bool plexConfigured() { plexInit(); return s_on && s_host[0]; }
const char* plexHost() { plexInit(); return s_host; }
int plexPort() { plexInit(); return s_port; }
bool plexHasToken() { plexInit(); return s_token[0] != '\0'; }
size_t plexTokenLen() { plexInit(); return strlen(s_token); }

// Token characters Plex issues are URL-safe; anything else would break the queue URL it is placed in.
static bool tokenValid(const char* t) {
    const size_t n = strlen(t);
    if (n == 0 || n > TOKEN_MAX) return false;
    for (size_t i = 0; i < n; i++) {
        const char c = t[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              c == '-' || c == '_' || c == '.' || c == '~')) return false;
    }
    return true;
}
static void putErr(char* err, size_t cap, const char* msg) { if (err && cap) strlcpy(err, msg, cap); }

bool plexSaveConfig(bool enabled, const char* hostText, const char* tokenText, bool clearToken,
                    char* err, size_t errCap) {
    plexInit();
    char host[plex::HOST_MAX] = {0};
    int port = plex::PORT_DEFAULT;
    if (!hostText || !plex::parseServerAddress(hostText, host, sizeof(host), &port)) {
        putErr(err, errCap, "Server address not valid. Use host or host:port, plain http only");
        return false;
    }
    const bool newToken = tokenText && tokenText[0];
    if (newToken && !tokenValid(tokenText)) {
        putErr(err, errCap, "Token not valid. Letters, digits, - _ . ~ only, at most 63");
        return false;
    }
    char hostNvs[plex::HOST_MAX + 8];
    if (port == plex::PORT_DEFAULT) snprintf(hostNvs, sizeof(hostNvs), "%s", host);
    else snprintf(hostNvs, sizeof(hostNvs), "%s:%d", host, port);
    wifiPrefs.putBool(NVS_KEY_PLEX_ON, enabled);
    wifiPrefs.putString(NVS_KEY_PLEX_HOST, hostNvs);
    if (clearToken) wifiPrefs.putString(NVS_KEY_PLEX_TOKEN, "");
    else if (newToken) wifiPrefs.putString(NVS_KEY_PLEX_TOKEN, tokenText);
    portENTER_CRITICAL(&s_mux);
    s_on = enabled;
    strlcpy(s_host, host, sizeof(s_host));
    s_port = port;
    if (clearToken) s_token[0] = '\0';
    else if (newToken) strlcpy(s_token, tokenText, sizeof(s_token));
    s_loaded = true;
    portEXIT_CRITICAL(&s_mux);
    Serial.println("[PLEX] Settings saved");
    return true;
}
void plexSetEnabled(bool on) {
    plexInit();
    wifiPrefs.putBool(NVS_KEY_PLEX_ON, on);
    s_on = on;
}

// ── Status and the single-conversation guard ────────────────────────────────
static PlexState s_state = PlexState::Idle;
static char      s_text[96] = {0};
static void setStatus(PlexState st, const char* text) {
    portENTER_CRITICAL(&s_mux);
    s_state = st;
    strlcpy(s_text, text ? text : "", sizeof(s_text));
    portEXIT_CRITICAL(&s_mux);
}
PlexState plexStatus(char* out, size_t cap) {
    portENTER_CRITICAL(&s_mux);
    const PlexState st = s_state;
    if (out && cap) strlcpy(out, s_text, cap);
    portEXIT_CRITICAL(&s_mux);
    return st;
}
static volatile bool     s_plex_busy = false;
static volatile uint32_t s_plex_since = 0;
bool plexBusy() { return s_plex_busy; }
bool plexGuardHeal(uint32_t now) {
    if (s_plex_busy && s_plex_since && (uint32_t)(now - s_plex_since) > PLEX_GUARD_HEAL_MS) {
        s_plex_since = 0;
        s_plex_busy = false;
        return true;
    }
    return false;
}
// One Plex operation at a time (fetch, test or play). Refused, not queued.
struct PlexOp {
    bool held = false;
    PlexOp() {
        if (__sync_bool_compare_and_swap(&s_plex_busy, false, true)) {
            s_plex_since = millis() | 1;
            held = true;
        } else {
            setStatus(PlexState::Error, "Busy, try again");
        }
    }
    ~PlexOp() { if (held) { s_plex_since = 0; s_plex_busy = false; } }
    PlexOp(const PlexOp&) = delete;
    PlexOp& operator=(const PlexOp&) = delete;
};

// ── Transport ───────────────────────────────────────────────────────────────
static const int PLEX_ERR_BUSY = -100;      // another network user held the link too long
struct Target {
    char host[plex::HOST_MAX];
    int  port;
    char token[64];
};
static void currentTarget(Target& t) {
    plexInit();
    portENTER_CRITICAL(&s_mux);
    strlcpy(t.host, s_host, sizeof(t.host));
    t.port = s_port;
    strlcpy(t.token, s_token, sizeof(t.token));
    portEXIT_CRITICAL(&s_mux);
}
static void clientId(char* out, size_t cap) {
    const uint64_t mac = ESP.getEfuseMac();
    const uint32_t h = (uint32_t)((mac ^ (mac >> 32)) * 2654435761u);
    snprintf(out, cap, "sonosesp-%08x", (unsigned)h);
}

// Copy of the pre-connect pattern in ui_album_art.cpp (artPreConnectHTTP): SO_RCVBUF is set before
// the SYN and again after the handshake so the server cannot burst past a 4 KB window. Kept local so
// the art file keeps its two-line edit; a candidate to share later.
static WiFiClient plexPreConnect(const char* host, int port, int timeout_ms) {
    struct addrinfo hints = {}, *res = nullptr;
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    char port_str[8];
    snprintf(port_str, sizeof(port_str), "%d", port);
    if (getaddrinfo(host, port_str, &hints, &res) != 0 || !res) return WiFiClient();
    int sockfd = lwip_socket(AF_INET, SOCK_STREAM, 0);
    if (sockfd < 0) { freeaddrinfo(res); return WiFiClient(); }
    int rcvbuf = ART_TCP_RCVBUF;
    lwip_setsockopt(sockfd, SOL_SOCKET, SO_RCVBUF, &rcvbuf, sizeof(rcvbuf));
    fcntl(sockfd, F_SETFL, fcntl(sockfd, F_GETFL, 0) | O_NONBLOCK);
    lwip_connect(sockfd, res->ai_addr, res->ai_addrlen);
    freeaddrinfo(res);
    fd_set fdset;
    struct timeval tv;
    FD_ZERO(&fdset); FD_SET(sockfd, &fdset);
    tv.tv_sec = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;
    if (lwip_select(sockfd + 1, nullptr, &fdset, nullptr, &tv) <= 0) { lwip_close(sockfd); return WiFiClient(); }
    int sockerr = 0; socklen_t slen = sizeof(int);
    lwip_getsockopt(sockfd, SOL_SOCKET, SO_ERROR, &sockerr, &slen);
    if (sockerr != 0) { lwip_close(sockfd); return WiFiClient(); }
    tv.tv_sec = PLEX_READ_STALL_MS / 1000;
    tv.tv_usec = 0;
    lwip_setsockopt(sockfd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    lwip_setsockopt(sockfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    fcntl(sockfd, F_SETFL, fcntl(sockfd, F_GETFL, 0) & (~O_NONBLOCK));
    lwip_setsockopt(sockfd, SOL_SOCKET, SO_RCVBUF, &rcvbuf, sizeof(rcvbuf));
    return WiFiClient(sockfd);
}

static bool otherNetworkUserActive() {
    return ota_in_progress || clock_photo_in_progress || wifi_user_op_in_progress || art_download_in_progress;
}

// One GET. Returns the HTTP status, or a negative HTTPClient error / PLEX_ERR_BUSY. On 200 *body is a
// PSRAM buffer (NUL-terminated, *len bytes) the caller frees with heap_caps_free. Caller holds PlexOp.
static int plexGet(const Target& t, const char* path, char** body, size_t* len) {
    *body = nullptr;
    *len = 0;
    if (WiFi.status() != WL_CONNECTED) return -1;
    // Art, OTA and Wi-Fi operations own the link while they run; wait for them rather than interleave.
    const uint32_t waitStart = millis();
    while (otherNetworkUserActive()) {
        if (millis() - waitStart > PLEX_BUSY_WAIT_MS) return PLEX_ERR_BUSY;
        vTaskDelay(pdMS_TO_TICKS(200));
    }
    sdioPreWait("PLEX");
    if (heap_caps_get_free_size(MALLOC_CAP_DMA) < ART_MIN_DMA_PRE_BURST) {
        Serial.printf("[PLEX] DMA low (%u), not fetching\n", (unsigned)heap_caps_get_free_size(MALLOC_CAP_DMA));
        return PLEX_ERR_BUSY;
    }
    uint8_t* buf = (uint8_t*)heap_caps_malloc(PLEX_BODY_MAX + 1, MALLOC_CAP_SPIRAM);
    if (!buf) return -1;
    if (!network_mutex || xSemaphoreTake(network_mutex, pdMS_TO_TICKS(NETWORK_MUTEX_TIMEOUT_MS)) != pdTRUE) {
        heap_caps_free(buf);
        return PLEX_ERR_BUSY;
    }
    int code = -1;
    size_t n = 0;
    {
        WiFiClient client = plexPreConnect(t.host, t.port, PLEX_CONNECT_TIMEOUT_MS);
        HTTPClient http;
        bool begun = false;
        if (client.connected()) begun = http.begin(client, t.host, (uint16_t)t.port, String(path));
        if (!begun) {
            code = -1;
        } else {
            char cid[24];
            clientId(cid, sizeof(cid));
            http.setReuse(false);
            http.setTimeout(PLEX_READ_STALL_MS);
            http.addHeader("Accept", "application/json");
            http.addHeader("Accept-Encoding", "identity");
            http.addHeader("Connection", "close");
            http.addHeader("X-Plex-Client-Identifier", cid);
            http.addHeader("X-Plex-Product", "SonosESP");
            http.addHeader("X-Plex-Version", FIRMWARE_VERSION);
            http.addHeader("X-Plex-Platform", "ESP32");
            http.addHeader("X-Plex-Device-Name", "SonosESP panel");
            if (t.token[0]) http.addHeader("X-Plex-Token", t.token);
            const char* keep[] = {"Transfer-Encoding"};
            http.collectHeaders(keep, 1);
            code = http.GET();
            if (code == 200) {
                const bool chunked = http.header("Transfer-Encoding").indexOf("hunked") >= 0;
                const int clen = http.getSize();
                WiFiClient* s = http.getStreamPtr();
                plex::ChunkDecoder dec;
                uint8_t tmp[1024];
                const uint32_t start = millis();
                uint32_t last = start;
                bool complete = false;
                int fail = 0;
                while (!complete && !fail) {
                    if (millis() - start > PLEX_READ_BUDGET_MS) { fail = -11; break; }
                    const int avail = s ? s->available() : 0;
                    if (avail <= 0) {
                        if (!s || !s->connected()) { complete = !chunked && clen < 0; if (!complete) fail = -11; break; }
                        if (millis() - last > PLEX_READ_STALL_MS) { fail = -11; break; }
                        vTaskDelay(pdMS_TO_TICKS(10));
                        continue;
                    }
                    if (heap_caps_get_free_size(MALLOC_CAP_DMA) < ART_DMA_MID_READ_MIN) { fail = -1; break; }
                    const int r = s->readBytes(tmp, avail > (int)sizeof(tmp) ? (int)sizeof(tmp) : avail);
                    if (r <= 0) continue;
                    last = millis();
                    if (chunked) {
                        size_t off = 0;
                        while (off < (size_t)r && !dec.done()) {
                            const auto res = dec.feed(tmp + off, (size_t)r - off, buf + n, PLEX_BODY_MAX - n);
                            n += res.produced;
                            off += res.consumed;
                            if (dec.error() || (res.consumed == 0 && res.produced == 0)) { fail = -11; break; }
                        }
                        if (dec.done()) complete = true;
                    } else {
                        if (n + (size_t)r > PLEX_BODY_MAX) { fail = -11; break; }
                        memcpy(buf + n, tmp, (size_t)r);
                        n += (size_t)r;
                        if (clen >= 0 && n >= (size_t)clen) complete = true;
                    }
                }
                if (fail || !complete) code = fail ? fail : -11;
            }
            http.end();
        }
        client.stop();
    }
    vTaskDelay(pdMS_TO_TICKS(SDIO_TCP_CLOSE_MS));
    last_network_end_ms = millis();
    last_art_download_end_ms = millis();
    xSemaphoreGive(network_mutex);
    Serial.printf("[PLEX] GET code %d, %u bytes\n", code, (unsigned)n);
    if (code != 200) { heap_caps_free(buf); return code; }
    buf[n] = '\0';
    *body = (char*)buf;
    *len = n;
    return 200;
}

static bool looksJson(const char* b, size_t n) {
    for (size_t i = 0; i < n; i++) {
        if (b[i] == ' ' || b[i] == '\t' || b[i] == '\r' || b[i] == '\n') continue;
        return b[i] == '{';
    }
    return false;
}
// Sets the Error status for a failed GET. The host is added for Unreachable only, as the logic header intends.
static void failStatus(int code, const Target& t, const char* body, size_t len) {
    char msg[96];
    if (code == PLEX_ERR_BUSY) {
        strlcpy(msg, "Busy, try again", sizeof(msg));
    } else {
        const plex::Status st = plex::classifyStatus(code, body && looksJson(body, len));
        if (st.code == plex::Conn::Unreachable) snprintf(msg, sizeof(msg), "Cannot reach %s:%d", t.host, t.port);
        else strlcpy(msg, st.text, sizeof(msg));
    }
    setStatus(PlexState::Error, msg);
}
static void parseFailStatus() { setStatus(PlexState::Error, "Not a Plex server answer"); }

// ── Fetch ───────────────────────────────────────────────────────────────────
static bool fetchSectionsImpl(const Target& t, plex::Row* rows, int cap, int* n) {
    char path[96];
    if (!plex::pathSections(path, sizeof(path))) return false;
    char* body; size_t len;
    const int code = plexGet(t, path, &body, &len);
    if (code != 200) { failStatus(code, t, nullptr, 0); return false; }
    const plex::Err e = plex::parseSections(body, len, rows, cap, n);
    heap_caps_free(body);
    if (e != plex::Err::Ok) { parseFailStatus(); return false; }
    return true;
}
static bool fetchTracksImpl(const Target& t, const char* path, plex::Track* tracks, int cap, plex::Page& page) {
    char* body; size_t len;
    const int code = plexGet(t, path, &body, &len);
    if (code != 200) { failStatus(code, t, nullptr, 0); return false; }
    const plex::Err e = plex::parseTracks(body, len, tracks, cap, page);
    heap_caps_free(body);
    if (e != plex::Err::Ok) { parseFailStatus(); return false; }
    return true;
}
bool plexFetchSections(plex::Row* rows, int cap, int* n) {
    PlexOp op;
    if (!op.held) return false;
    Target t; currentTarget(t);
    setStatus(PlexState::Working, "Loading libraries");
    const bool ok = fetchSectionsImpl(t, rows, cap, n);
    if (ok) setStatus(PlexState::Idle, "");
    return ok;
}
bool plexFetchRows(const char* path, plex::Kind kind, plex::Row* rows, int cap, plex::Page& page) {
    PlexOp op;
    if (!op.held) return false;
    Target t; currentTarget(t);
    setStatus(PlexState::Working, "Loading");
    char* body; size_t len;
    const int code = plexGet(t, path, &body, &len);
    if (code != 200) { failStatus(code, t, nullptr, 0); return false; }
    const plex::Err e = plex::parseRows(body, len, kind, rows, cap, page);
    heap_caps_free(body);
    if (e != plex::Err::Ok) { parseFailStatus(); return false; }
    setStatus(PlexState::Idle, "");
    return true;
}
bool plexFetchTracks(const char* path, plex::Track* tracks, int cap, plex::Page& page) {
    PlexOp op;
    if (!op.held) return false;
    Target t; currentTarget(t);
    setStatus(PlexState::Working, "Loading");
    const bool ok = fetchTracksImpl(t, path, tracks, cap, page);
    if (ok) setStatus(PlexState::Idle, "");
    return ok;
}

// ── Connection test ─────────────────────────────────────────────────────────
bool plexTestConnection(const char* host, int port, const char* token, char* resultText, size_t cap) {
    if (resultText && cap) resultText[0] = '\0';
    PlexOp op;
    if (!op.held) { if (resultText && cap) strlcpy(resultText, "Busy, try again", cap); return false; }
    Target t;
    strlcpy(t.host, host ? host : "", sizeof(t.host));
    t.port = port;
    strlcpy(t.token, token ? token : "", sizeof(t.token));
    setStatus(PlexState::Working, "Testing connection");
    char path[96];
    plex::pathIdentity(path, sizeof(path));
    char* body; size_t len;
    int code = plexGet(t, path, &body, &len);
    char msg[128];
    if (code != 200) {
        failStatus(code, t, nullptr, 0);
        plexStatus(msg, sizeof(msg));
        if (resultText && cap) strlcpy(resultText, msg, cap);
        return false;
    }
    char version[24] = {0};
    bool json = looksJson(body, len);
    if (json) {
        JsonDocument filter, doc;
        filter["MediaContainer"]["version"] = true;
        if (!deserializeJson(doc, body, len, DeserializationOption::Filter(filter)))
            plex::detail::copyVar(version, sizeof(version), doc["MediaContainer"]["version"]);
    }
    heap_caps_free(body);
    if (!json) {
        const plex::Status st = plex::classifyStatus(200, false);
        setStatus(PlexState::Error, st.text);
        if (resultText && cap) strlcpy(resultText, st.text, cap);
        return false;
    }
    plex::Row* rows = (plex::Row*)heap_caps_calloc(16, sizeof(plex::Row), MALLOC_CAP_SPIRAM);
    if (!rows) { setStatus(PlexState::Error, "Out of memory"); return false; }
    int n = 0;
    const bool ok = fetchSectionsImpl(t, rows, 16, &n);
    heap_caps_free(rows);
    if (!ok) {
        plexStatus(msg, sizeof(msg));
        if (resultText && cap) strlcpy(resultText, msg, cap);
        return false;
    }
    if (n > 0) snprintf(msg, sizeof(msg), "Connected: Plex %s, %d music %s", version[0] ? version : "server",
                        n, n == 1 ? "library" : "libraries");
    else strlcpy(msg, "Connected, but the server has no music library", sizeof(msg));
    setStatus(PlexState::Ok, msg);
    if (resultText && cap) strlcpy(resultText, msg, cap);
    return true;
}

// ── Play ────────────────────────────────────────────────────────────────────
// Everything the queue generator needs. Buffers live here (PSRAM) so the play task's stack stays small.
struct PlayCtx {
    Target       t;
    char         cid[24];
    plex::Track* tracks;
    int          count;
    char         url[640];
    char         art[512];
    char         didl[plex::DIDL_MAX + 128];
};
static bool queueEntry(int i, String& uri, String& didl, void* vctx) {
    PlayCtx* c = (PlayCtx*)vctx;
    if (i < 0 || i >= c->count) return false;
    const plex::Track& tr = c->tracks[i];
    if (!plex::trackStreamUrl(c->t.host, c->t.port, c->t.token, tr, c->cid, c->url, sizeof(c->url))) return false;
    c->art[0] = '\0';
    if (tr.thumb[0]) plex::artUrl(c->t.host, c->t.port, c->t.token, tr.thumb, c->art, sizeof(c->art));
    const char* mime = plex::usesTranscode(tr) ? "audio/mpeg" : plex::mimeFor(tr.codec, tr.container);
    if (!plex::buildDidl(tr, c->url, c->art, mime, c->didl, sizeof(c->didl))) return false;
    uri = c->url;
    didl = c->didl;
    return true;
}

bool plexPlayRef(const char* ref, bool replace, const char* title, const char* sub) {
    PlexOp op;
    if (!op.held) return false;
    plex::Kind kind;
    char rk[plex::RK_MAX];
    if (!ref || !plex::parseRef(ref, &kind, rk, sizeof(rk))) { setStatus(PlexState::Error, "Not a Plex reference"); return false; }
    PlayCtx* c = (PlayCtx*)heap_caps_calloc(1, sizeof(PlayCtx), MALLOC_CAP_SPIRAM);
    plex::Track* tracks = (plex::Track*)heap_caps_calloc(PLEX_MAX_QUEUE_TRACKS, sizeof(plex::Track), MALLOC_CAP_SPIRAM);
    if (!c || !tracks) {
        heap_caps_free(c); heap_caps_free(tracks);
        setStatus(PlexState::Error, "Out of memory");
        return false;
    }
    currentTarget(c->t);
    clientId(c->cid, sizeof(c->cid));
    c->tracks = tracks;
    setStatus(PlexState::Working, "Loading tracks");
    // Plex first: a server failure here must leave the speaker's queue alone.
    int got = 0, total = 0;
    bool ok = true;
    for (int pass = 0; pass < 2 && ok && got < PLEX_MAX_QUEUE_TRACKS; pass++) {
        const int want = min(PLEX_PAGE_TRACKS, PLEX_MAX_QUEUE_TRACKS - got);
        char path[160];
        size_t pl = 0;
        if (kind == plex::Kind::Album) pl = plex::pathChildren(rk, got, want, path, sizeof(path));
        else if (kind == plex::Kind::Playlist) pl = plex::pathPlaylistItems(rk, got, want, path, sizeof(path));
        else if (kind == plex::Kind::Track) pl = plex::pathMetadata(rk, path, sizeof(path));
        if (!pl) { setStatus(PlexState::Error, "Cannot play this item"); ok = false; break; }
        plex::Page pg;
        if (!fetchTracksImpl(c->t, path, tracks + got, want, pg)) { ok = false; break; }
        got += pg.count;
        total = pg.total;
        if (kind == plex::Kind::Track || pg.count < want || got >= total) break;
    }
    if (ok && got == 0) { setStatus(PlexState::Error, "No tracks found"); ok = false; }
    char label[plex::TITLE_MAX] = {0};
    char artist[plex::SUB_MAX] = {0};
    if (ok) {
        c->count = got;
        if (title && title[0]) strlcpy(label, title, sizeof(label));
        else if (kind == plex::Kind::Track) strlcpy(label, tracks[0].title, sizeof(label));
        else if (kind == plex::Kind::Album) strlcpy(label, tracks[0].album, sizeof(label));
        else strlcpy(label, "Plex playlist", sizeof(label));
        if (sub && sub[0]) strlcpy(artist, sub, sizeof(artist));
        else strlcpy(artist, tracks[0].artist, sizeof(artist));
        setStatus(PlexState::Working, "Sending to the speaker");
        ok = sonos.playEnqueued(got, queueEntry, c, replace);
        if (!ok) {
            setStatus(PlexState::Error, "Speaker could not queue the tracks");
        } else {
            char msg[96];
            const int queued = replace ? sonos.queueTrackCount() : got;
            if (queued >= 0 && queued < got) snprintf(msg, sizeof(msg), "Playing, %d of %d tracks added", queued, got);
            else snprintf(msg, sizeof(msg), "%s %s", replace ? "Playing" : "Added", label);
            setStatus(PlexState::Ok, msg);
            if (replace) favoritesRememberPlayed('X', String(ref), String(artist), String(label));
        }
    }
    heap_caps_free(tracks);
    heap_caps_free(c);
    return ok;
}
