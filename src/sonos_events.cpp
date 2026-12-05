/**
 * UPnP (GENA) event subscriptions to Sonos speakers, firmware side.
 *
 * What it does. A speaker that is subscribed to pushes a NOTIFY the moment its
 * volume changes, so a change made in the Sonos app, on the speaker or by
 * another controller shows on the panel at once, and the panel can poll volume
 * slowly (10 s) instead of every 2 s while every subscription is healthy.
 * Subscriptions cover the SELECTED group only: GroupRenderingControl on its
 * coordinator and RenderingControl on every member. AVTransport and
 * ZoneGroupTopology are not subscribed (see sonos_events_config.h): their
 * NOTIFYs are several KB and coincide with track change and artwork.
 *
 * Why it is gated and off by default. A NOTIFY is peer-initiated, so
 * network_mutex cannot serialise it. The C6 has a fixed pkt_rxbuff, and
 * unsolicited traffic overlapping a SOAP response is a documented crash mode
 * (config.h, the post-SOAP guard comments in sonos_controller.cpp). Nothing in
 * this repository measures pkt_rxbuff headroom with inbound NOTIFYs on a v1.3
 * chip, so the feature stays off until a real unit has been soaked. Polling
 * remains the fallback on every failure and is the only path when it is off.
 *
 * Discovery. mDNS _sonos._tcp is deliberately NOT added. The project already
 * owns a hand-rolled multicast responder for ESPHome (esphome_mdns.h), but a
 * panel that remembers its speakers (sonos_sync.cpp) gains nothing over SSDP
 * plus GetZoneGroupState, and multicast reception over ESP-Hosted cannot be
 * validated without a board.
 *
 * Rules, modelled on src/esphome_api.cpp:
 *  - While off, no task, socket, subscription or allocation exists.
 *  - The task stack and every buffer are PSRAM. The task NEVER touches NVS or
 *    LVGL: the enabled flag is cached by the controller, and volume changes
 *    reach the UI through SonosController::applyVolumeEvent -> notifyUI.
 *  - Start gate (DMA), accept gate (DMA), shed rule (3 low-DMA samples with a
 *    quiet radio close everything and back off 60 s).
 *  - Outbound requests (SUBSCRIBE, renew, UNSUBSCRIBE) go through sdioPreWait
 *    outside network_mutex, then network_mutex with a 1500 ms timeout, at most
 *    one per 1.5 s, and never while artwork, a clock photo, OTA or discovery
 *    holds the radio. The NOTIFY reply waits at most 500 ms for the mutex.
 *  - One connection at a time. A body over the limit is answered and dropped.
 *  - One Serial line per start, stop, subscription result, resync and notify.
 *
 * Host tests for the parsing and bookkeeping: test/test_sonos_events.
 */

#include "ui_common.h"
#include "config.h"
#include "sonos_events.h"
#include "sonos_events_config.h"
#include "sonos_events_logic.h"
#include "ui_network_guard.h"
#include <HTTPClient.h>
#include <errno.h>
#include <new>
#include <lwip/sockets.h>
#include <esp_heap_caps.h>

namespace ev = sonos_events;

// ---------------------------------------------------------------------------
// State
// ---------------------------------------------------------------------------

static volatile SonosEventsState s_state = SEV_OFF;
static volatile bool     s_stop       = false;   // asks the task to exit
static volatile bool     s_task_alive = false;
static volatile bool     s_healthy    = false;
static volatile uint8_t  s_resync     = 0;       // 0 none, else reason + 1
static volatile uint32_t s_dead_ms    = 0;
static bool              s_dead_set   = false;
static volatile uint8_t  s_start_guard = 0;

static int s_lsock = -1;
static int s_csock = -1;

struct EvtBlock {
    char     rx[SONOS_EVT_RX_BYTES] = {};       // one inbound request
    char     scratch[SONOS_EVT_RX_BYTES] = {};  // entity-decoded copy of a body
    ev::Table table;
};

static EvtBlock* volatile s_block = nullptr;
static StackType_t*       s_stack = nullptr;
static StaticTask_t       s_tcb;
static TaskHandle_t       s_handle = nullptr;

static const char* kStateText[] = {
    "Off", "Waiting for Wi-Fi", "Waiting for memory", "Port error", "Listening", "Paused", "Shed",
};

SonosEventsState sonosEventsState() { return s_task_alive ? s_state : SEV_OFF; }
const char* sonosEventsStateText(SonosEventsState s) { return kStateText[s <= SEV_SHED ? s : SEV_OFF]; }
bool sonosEventsHealthy() { return s_task_alive && s_healthy; }
#if DEBUG_DMA_TELEMETRY
uint32_t sonosEventsStackFree() { return (s_task_alive && s_handle) ? uxTaskGetStackHighWaterMark(s_handle) : 0; }
#endif
void sonosEventsResync(SonosEventsResync reason) {
    if (s_task_alive) s_resync = (uint8_t)reason + 1;
}

// A deadline that is "due" until it is set, and wrap-safe afterwards.
struct EvtDeadline {
    uint32_t at = 0;
    bool     on = false;
    bool due(uint32_t now) const { return !on || ev::due(now, at); }
    void set(uint32_t now, uint32_t delay) { at = now + delay; on = true; }
    void clear() { on = false; }
};

static size_t dmaFree() { return heap_caps_get_free_size(MALLOC_CAP_DMA); }

// Nothing else is using the radio, and DMA is above the artwork floor.
static bool radioQuiet() {
    if (WiFi.status() != WL_CONNECTED) return false;
    if (art_download_in_progress || clock_photo_in_progress || ota_in_progress) return false;
    if (art_dma_recovery_requested) return false;
    if (sonos.isDiscovering()) return false;
    return dmaFree() >= (size_t)ART_MIN_DMA_PRE_BURST;
}

// ---------------------------------------------------------------------------
// Sockets
// ---------------------------------------------------------------------------

static void setNonBlocking(int fd) {
    int fl = lwip_fcntl(fd, F_GETFL, 0);
    lwip_fcntl(fd, F_SETFL, fl | O_NONBLOCK);
}

static void closeFd(int& fd) {
    if (fd >= 0) lwip_close(fd);
    fd = -1;
}

static int openListener(int* err_out) {
    int s = lwip_socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) { *err_out = errno; return -1; }
    int one = 1;
    lwip_setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family      = AF_INET;
    a.sin_port        = htons(SONOS_EVT_PORT);
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    if (lwip_bind(s, (struct sockaddr*)&a, sizeof(a)) < 0 || lwip_listen(s, 1) < 0) {
        *err_out = errno;
        lwip_close(s);
        return -1;
    }
    setNonBlocking(s);
    return s;
}

// The reply to a NOTIFY: 200, no body. Waits at most SONOS_EVT_REPLY_MUTEX_MS
// for the radio; without it the connection closes unanswered and the speaker
// treats that as one failed delivery.
static void sendReply(int fd) {
    static const char rsp[] = "HTTP/1.1 200 OK\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
    if (!network_mutex ||
        xSemaphoreTake(network_mutex, pdMS_TO_TICKS(SONOS_EVT_REPLY_MUTEX_MS)) != pdTRUE) return;
    lwip_send(fd, rsp, sizeof(rsp) - 1, MSG_DONTWAIT);
    last_network_end_ms = millis();
    xSemaphoreGive(network_mutex);
}

// ---------------------------------------------------------------------------
// Wanted set and applying events
// ---------------------------------------------------------------------------

// The selected group's coordinator GroupRenderingControl first, then every
// member's RenderingControl, at most maxN entries.
static int computeWanted(ev::Want* out, int maxN) {
    int idx[MAX_SONOS_DEVICES];
    const int n = sonos.groupMembers(idx, MAX_SONOS_DEVICES);
    SonosDevice* cur = sonos.getCurrentDevice();
    if (!cur || n <= 0) return 0;
    int w = 0;
    SonosDevice* coord = sonos.getDevice(idx[0]);
    const bool grouped = n > 1 || sonos.isInMultiSpeakerGroup(cur);
    if (grouped && coord && (uint32_t)coord->ip != 0 && w < maxN) {
        out[w].ip = (uint32_t)coord->ip;
        out[w].svc = ev::SVC_GROUP_RENDERING;
        w++;
    }
    for (int i = 0; i < n && w < maxN; i++) {
        SonosDevice* d = sonos.getDevice(idx[i]);
        if (!d || (uint32_t)d->ip == 0) continue;
        out[w].ip = (uint32_t)d->ip;
        out[w].svc = ev::SVC_RENDERING;
        w++;
    }
#if SONOS_EVT_AVTRANSPORT
    if (coord && (uint32_t)coord->ip != 0 && w < maxN) {
        out[w].ip = (uint32_t)coord->ip;
        out[w].svc = ev::SVC_AVTRANSPORT;
        w++;
    }
#endif
#if SONOS_EVT_TOPOLOGY
    if (coord && (uint32_t)coord->ip != 0 && w < maxN) {
        out[w].ip = (uint32_t)coord->ip;
        out[w].svc = ev::SVC_TOPOLOGY;
        w++;
    }
#endif
    return w;
}

static int deviceIndexForIp(uint32_t ip) {
    const int n = sonos.getDeviceCount();
    for (int i = 0; i < n; i++) {
        SonosDevice* d = sonos.getDevice(i);
        if (d && (uint32_t)d->ip == ip) return i;
    }
    return -1;
}

static void applyNotify(EvtBlock* b, const ev::Request& r, size_t bodyLen) {
    const int slot = ev::matchNotify(b->table, r.slot, r.sid);
    if (slot < 0) {
        Serial.printf("[EVT] notify rejected slot=%d (no matching subscription)\n", r.slot);
        return;
    }
    const ev::Sub& s = b->table.s[slot];
    const char* body = b->rx + r.headerEnd;
    Serial.printf("[EVT] notify svc=%u bytes=%u dma=%uKB\n", (unsigned)s.svc, (unsigned)bodyLen,
                  (unsigned)(dmaFree() / 1024));
    const int idx = deviceIndexForIp(s.ip);
    if (idx < 0) return;
    if (s.svc == ev::SVC_RENDERING) {
        ev::RenderingEvent e;
        if (ev::parseRenderingControl(body, bodyLen, b->scratch, sizeof(b->scratch), e))
            sonos.applyVolumeEvent(idx, e.master, -1, e.mute);
    } else if (s.svc == ev::SVC_GROUP_RENDERING) {
        ev::GroupEvent g;
        if (ev::parseGroupRendering(body, bodyLen, b->scratch, sizeof(b->scratch), g))
            sonos.applyVolumeEvent(idx, -1, g.volume, -1);
    }
    // AVTransport and ZoneGroupTopology are parsed and tested but not applied:
    // polling owns transport, track and topology (SONOS_EVT_AVTRANSPORT/TOPOLOGY).
}

// ---------------------------------------------------------------------------
// Outbound SUBSCRIBE / renew / UNSUBSCRIBE
// ---------------------------------------------------------------------------

enum ReqResult { RQ_OK, RQ_FAIL, RQ_DEFER };

static const char* svcPath(uint8_t svc) {
    switch (svc) {
        case ev::SVC_GROUP_RENDERING: return "/MediaRenderer/GroupRenderingControl/Event";
        case ev::SVC_AVTRANSPORT:     return "/MediaRenderer/AVTransport/Event";
        case ev::SVC_TOPOLOGY:        return "/ZoneGroupTopology/Event";
        default:                      return "/MediaRenderer/RenderingControl/Event";
    }
}

enum ReqKind { KIND_SUBSCRIBE, KIND_RENEW, KIND_UNSUBSCRIBE };

// One request. RQ_DEFER means it was not sent (radio busy or mutex timeout) and
// is not a failure of the speaker.
static ReqResult sendRequest(ReqKind kind, uint32_t ip, uint8_t svc, int slot, const char* sid,
                             char* sidOut, uint32_t* grantedOut, int* codeOut) {
    *codeOut = 0;
    if (!radioQuiet()) return RQ_DEFER;
    if (!sdioPreWait("evt", 0, &s_stop)) return RQ_DEFER;
    if (!network_mutex ||
        xSemaphoreTake(network_mutex, pdMS_TO_TICKS(SONOS_EVT_REQ_MUTEX_MS)) != pdTRUE) return RQ_DEFER;
    if (!radioQuiet()) {   // re-check under the mutex
        xSemaphoreGive(network_mutex);
        return RQ_DEFER;
    }
    if (last_network_end_ms > 0) {
        const unsigned long since = millis() - last_network_end_ms;
        if (since < SDIO_GENERAL_COOLDOWN_MS) vTaskDelay(pdMS_TO_TICKS(SDIO_GENERAL_COOLDOWN_MS - since));
    }
    const IPAddress dev((uint32_t)ip);
    const IPAddress me = WiFi.localIP();
    char url[112];
    snprintf(url, sizeof(url), "http://%u.%u.%u.%u:1400%s", dev[0], dev[1], dev[2], dev[3], svcPath(svc));
    char hdr[96];
    ReqResult result = RQ_FAIL;
    {
        HTTPClient http;
        http.begin(url);
        http.setTimeout(2000);
        http.addHeader("Connection", "close");
        char timeout[24];
        snprintf(timeout, sizeof(timeout), "Second-%d", SONOS_EVT_TIMEOUT_REQ_S);
        if (kind == KIND_UNSUBSCRIBE) {
            http.addHeader("SID", sid);
        } else if (kind == KIND_RENEW) {
            http.addHeader("SID", sid);
            http.addHeader("TIMEOUT", timeout);
        } else {
            snprintf(hdr, sizeof(hdr), "<http://%u.%u.%u.%u:%d/evt/%d>", me[0], me[1], me[2], me[3],
                     SONOS_EVT_PORT, slot);
            http.addHeader("CALLBACK", hdr);
            http.addHeader("NT", "upnp:event");
            http.addHeader("TIMEOUT", timeout);
        }
        const char* keys[] = {"SID", "TIMEOUT"};
        http.collectHeaders(keys, 2);
        const int code = http.sendRequest(kind == KIND_UNSUBSCRIBE ? "UNSUBSCRIBE" : "SUBSCRIBE");
        *codeOut = code;
        if (code == 200) {
            if (kind == KIND_UNSUBSCRIBE) {
                result = RQ_OK;
            } else {
                const String rsid = http.header("SID");
                const uint32_t granted = ev::parseTimeout(http.header("TIMEOUT").c_str());
                if (kind == KIND_RENEW) {
                    *grantedOut = granted;
                    result = RQ_OK;
                } else if (rsid.length() > 0 && rsid.length() < ev::SID_LEN) {
                    strncpy(sidOut, rsid.c_str(), ev::SID_LEN - 1);
                    sidOut[ev::SID_LEN - 1] = '\0';
                    *grantedOut = granted;
                    result = RQ_OK;
                }
            }
        }
        // Passive close, as sendSOAP(): let the speaker's FIN arrive first.
        if (WiFiClient* st = http.getStreamPtr()) {
            for (int i = 0; i < 100 && st->connected(); i++) vTaskDelay(pdMS_TO_TICKS(1));
        }
        http.end();
    }
    vTaskDelay(pdMS_TO_TICKS(1));
    last_network_end_ms = millis();
    xSemaphoreGive(network_mutex);
    return result;
}

// ---------------------------------------------------------------------------
// The task
// ---------------------------------------------------------------------------

static void evtTask(void*) {
    EvtBlock* b = s_block;
    ev::Table& table = b->table;

    bool     open        = false;
    EvtDeadline reopen;
    EvtDeadline shedSample;
    EvtDeadline wifiSample;
    EvtDeadline wantedAt;
    EvtDeadline pauseUntil;
    uint32_t lastReqMs   = 0;
    uint32_t lastIp      = 0;
    uint32_t stableSince = 0;
    bool     wasUp       = false;
    int      lowSamples  = 0;
    size_t   rxLen       = 0;
    uint32_t connSince   = 0;
    ev::Leaver pend[ev::MAX_SUBS];
    int      nPend       = 0;

    auto closeConn = [&]() {
        closeFd(s_csock);
        rxLen = 0;
    };
    auto resetTable = [&]() {
        table = ev::Table();
        nPend = 0;
        s_healthy = false;
    };
    auto closeAll = [&](const char* why) {
        if (open || s_csock >= 0) Serial.printf("[EVT] closed (%s)\n", why);
        closeConn();
        closeFd(s_lsock);
        open = false;
        resetTable();
    };

    s_state = SEV_WAIT_WIFI;
    while (!s_stop) {
        const uint32_t now = millis();

        // Wi-Fi: track state and IP. A drop or an address change discards every
        // subscription (the speakers expire theirs) and rebuilds once stable.
        if (wifiSample.due(now)) {
            wifiSample.set(now, 1000);
            const uint32_t ip = (uint32_t)WiFi.localIP();
            const bool up = WiFi.status() == WL_CONNECTED && ip != 0;
            if (!up || ip != lastIp || !wasUp) {
                if (open) {
                    Serial.printf("[EVT] resync reason=%s\n", !up ? "wifi" : "ip");
                    closeAll(!up ? "wifi down" : "ip changed");
                }
                stableSince = now;
                lastIp = ip;
            }
            wasUp = up;
        }
        const bool wifi_stable = wasUp && ev::elapsed(now, stableSince, SONOS_EVT_WIFI_STABLE_MS);
        if (!wasUp || ota_in_progress || art_dma_recovery_requested) {
            if (open || s_csock >= 0) closeAll(!wasUp ? "wifi" : "ota/recovery");
            s_state = wasUp ? SEV_PAUSED : SEV_WAIT_WIFI;
            if (wasUp) reopen.set(now, 10000);
            vTaskDelay(pdMS_TO_TICKS(200));
            continue;
        }

        if (!open) {
            if (!wifi_stable || !reopen.due(now)) {
                if (s_state != SEV_PAUSED && s_state != SEV_SHED && s_state != SEV_PORT_ERROR &&
                    s_state != SEV_WAIT_MEM) s_state = SEV_WAIT_WIFI;
                vTaskDelay(pdMS_TO_TICKS(200));
                continue;
            }
            const size_t dmaBefore = dmaFree();
            if (dmaBefore < (size_t)(ART_MIN_DMA_PRE_BURST + SONOS_EVT_DMA_BUDGET_BYTES)) {
                s_state = SEV_WAIT_MEM;
                reopen.set(now, 60000);
                continue;
            }
            int err = 0;
            s_lsock = openListener(&err);
            if (s_lsock < 0) {
                Serial.printf("[EVT] listen failed errno=%d\n", err);
                s_state = SEV_PORT_ERROR;
                reopen.set(now, SONOS_EVT_BACKOFF_MS);
                continue;
            }
            open = true;
            lowSamples = 0;
            shedSample.set(now, 1000);
            wantedAt.clear();
            pauseUntil.clear();
            lastReqMs = now;
            resetTable();
            s_state = SEV_LISTENING;
            Serial.printf("[EVT] start port=%u dma=%u after=%u\n", (unsigned)SONOS_EVT_PORT,
                          (unsigned)dmaBefore, (unsigned)dmaFree());
        }

        // Shed rule: with the radio quiet, DMA under the artwork floor for
        // SONOS_EVT_SHED_SAMPLES one-second samples in a row closes everything.
        if (shedSample.due(now)) {
            shedSample.set(now, 1000);
            const bool quiet = !art_download_in_progress && !clock_photo_in_progress &&
                               !ota_in_progress && !art_dma_recovery_requested &&
                               !sonos.isDiscovering() &&
                               (!network_mutex || xSemaphoreGetMutexHolder(network_mutex) == NULL);
            if (quiet && dmaFree() < (size_t)ART_MIN_DMA_PRE_BURST) lowSamples++;
            else lowSamples = 0;
            if (lowSamples >= SONOS_EVT_SHED_SAMPLES) {
                Serial.printf("[EVT] shed dma=%u\n", (unsigned)dmaFree());
                closeAll("shed");
                reopen.set(now, SONOS_EVT_BACKOFF_MS);
                s_state = SEV_SHED;
                continue;
            }
        }

        // Pause after repeated subscribe failures: polling only for 5 minutes.
        if (pauseUntil.on && !pauseUntil.due(now)) {
            s_state = SEV_PAUSED;
        } else if (s_state == SEV_PAUSED) {
            s_state = SEV_LISTENING;
            pauseUntil.clear();
            wantedAt.clear();
        }

        // Wanted set: recomputed on a hook (selection, topology) or every 5 s.
        const uint8_t hook = s_resync;
        if (s_state == SEV_LISTENING && (hook || wantedAt.due(now))) {
            s_resync = 0;
            wantedAt.set(now, 5000);
            ev::Want wanted[ev::MAX_SUBS];
            const int nw = computeWanted(wanted, ev::MAX_SUBS);
            ev::SyncResult res;
            ev::sync(table, wanted, nw, res);
            for (int i = 0; i < res.nLeavers && nPend < ev::MAX_SUBS; i++) pend[nPend++] = res.leavers[i];
            if (res.nAdded || res.nLeavers)
                Serial.printf("[EVT] resync reason=%s add=%d drop=%d\n",
                              hook == SEV_RESYNC_SELECT + 1 ? "select" :
                              hook == SEV_RESYNC_TOPOLOGY + 1 ? "topology" : "timer",
                              res.nAdded, res.nLeavers);
        }

        // Wait for traffic, at most 200 ms.
        fd_set rd;
        FD_ZERO(&rd);
        int maxfd = -1;
        if (s_lsock >= 0) { FD_SET(s_lsock, &rd); if (s_lsock > maxfd) maxfd = s_lsock; }
        if (s_csock >= 0) { FD_SET(s_csock, &rd); if (s_csock > maxfd) maxfd = s_csock; }
        struct timeval tv;
        tv.tv_sec  = 0;
        tv.tv_usec = 200000;
        const int ready = lwip_select(maxfd + 1, &rd, nullptr, nullptr, &tv);
        const uint32_t t = millis();

        // New connection: one at a time, and only with DMA headroom.
        if (ready > 0 && s_lsock >= 0 && FD_ISSET(s_lsock, &rd)) {
            const int c = lwip_accept(s_lsock, nullptr, nullptr);
            if (c >= 0) {
                const size_t dma = dmaFree();
                if (s_csock >= 0 || dma < (size_t)(ART_MIN_DMA_PRE_BURST + SONOS_EVT_ACCEPT_DMA_MARGIN)) {
                    Serial.printf("[EVT] connection refused (%s) dma=%u\n",
                                  s_csock >= 0 ? "busy" : "memory", (unsigned)dma);
                    lwip_close(c);
                } else {
                    setNonBlocking(c);
                    int rcv = 2048, one = 1;
                    lwip_setsockopt(c, SOL_SOCKET, SO_RCVBUF, &rcv, sizeof(rcv));
                    lwip_setsockopt(c, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
                    s_csock = c;
                    rxLen = 0;
                    connSince = t;
                }
            }
        }

        // Request bytes. recv is not gated: it only drains lwIP.
        if (s_csock >= 0 && ready > 0 && FD_ISSET(s_csock, &rd)) {
            const int room = (int)sizeof(b->rx) - (int)rxLen;
            const int n = room > 0 ? lwip_recv(s_csock, b->rx + rxLen, room, MSG_DONTWAIT) : 0;
            if (n == 0 && room > 0) {
                closeConn();   // peer closed before a full request
            } else if (n < 0) {
                if (errno != EAGAIN && errno != EWOULDBLOCK) closeConn();
            } else {
                if (n > 0) rxLen += (size_t)n;
                ev::Request r;
                const bool have = ev::parseRequest(b->rx, rxLen, r);
                const bool full = rxLen >= sizeof(b->rx);
                if (have && r.valid && r.notify && !r.tooBig && r.complete(rxLen)) {
                    sendReply(s_csock);
                    applyNotify(b, r, r.contentLength);
                    closeConn();
                } else if ((have && r.valid && (!r.notify || r.tooBig)) || full) {
                    // Not a NOTIFY, or too large: answer and drop without parsing.
                    sendReply(s_csock);
                    Serial.printf("[EVT] dropped request (%s) bytes=%u\n",
                                  full || (have && r.tooBig) ? "oversize" : "not NOTIFY", (unsigned)rxLen);
                    closeConn();
                }
            }
        }
        if (s_csock >= 0 && ev::elapsed(t, connSince, SONOS_EVT_CONN_TIMEOUT_MS)) closeConn();

        // Outbound requests: one per SONOS_EVT_SPACING_MS, only with a quiet radio.
        if (s_state == SEV_LISTENING && ev::elapsed(t, lastReqMs, SONOS_EVT_SPACING_MS) && radioQuiet()) {
            char sidOut[ev::SID_LEN] = {0};
            uint32_t granted = 0;
            int code = 0;
            if (nPend > 0) {
                lastReqMs = t;
                const ev::Leaver l = pend[0];
                for (int i = 1; i < nPend; i++) pend[i - 1] = pend[i];
                nPend--;
                const ReqResult rr = sendRequest(KIND_UNSUBSCRIBE, l.ip, l.svc, 0, l.sid, sidOut, &granted, &code);
                Serial.printf("[EVT] unsub svc=%u %s code=%d\n", (unsigned)l.svc, rr == RQ_OK ? "ok" : "best-effort", code);
            } else {
                int slot = -1;
                const ev::Action act = ev::nextAction(table, t, &slot);
                if (act != ev::ACT_NONE && slot >= 0) {
                    lastReqMs = t;
                    ev::Sub& s = table.s[slot];
                    const ReqKind kind = act == ev::ACT_RENEW ? KIND_RENEW : KIND_SUBSCRIBE;
                    const ReqResult rr = sendRequest(kind, s.ip, s.svc, slot, s.sid, sidOut, &granted, &code);
                    if (rr == RQ_OK) {
                        ev::onGranted(s, kind == KIND_RENEW ? nullptr : sidOut, granted, millis());
                        Serial.printf("[EVT] %s svc=%u slot=%d ok timeout=%us\n",
                                      kind == KIND_RENEW ? "renew" : "sub", (unsigned)s.svc, slot,
                                      (unsigned)s.grantedS);
                    } else if (rr == RQ_FAIL) {
                        ev::onFail(s, millis());
                        Serial.printf("[EVT] %s svc=%u slot=%d fail code=%d failures=%u\n",
                                      kind == KIND_RENEW ? "renew" : "sub", (unsigned)s.svc, slot, code,
                                      (unsigned)s.failures);
                        if (ev::pausedAfter(s)) {
                            Serial.println("[EVT] paused after repeated failures");
                            resetTable();
                            pauseUntil.set(millis(), ev::PAUSE_MS);
                            s_state = SEV_PAUSED;
                        }
                    }
                }
            }
        }
        s_healthy = open && s_state == SEV_LISTENING && ev::healthy(table, millis());
    }

    // Clean stop (feature disabled or tasks suspended).
    const size_t dmaBefore = dmaFree();
    closeAll("stop");
    Serial.printf("[EVT] stop dma=%u after=%u\n", (unsigned)dmaBefore, (unsigned)dmaFree());
    s_block = nullptr;
    heap_caps_free(b);
    s_healthy = false;
    s_state = SEV_OFF;
    s_dead_ms = millis();
    s_dead_set = true;
    s_task_alive = false;
    vTaskDelete(NULL);
}

// ---------------------------------------------------------------------------
// Control, called from the controller
// ---------------------------------------------------------------------------

bool sonosEventsStart() {
    if (__sync_lock_test_and_set(&s_start_guard, 1)) return s_task_alive;
    bool ok = true;
    if (s_task_alive) {
        s_stop = false;   // a stop that has not been noticed yet is cancelled
    } else {
        // A self-deleted task's static TCB waits on the termination list until
        // the idle task reaps it; recreating on it sooner can corrupt the list.
        if (s_dead_set) {
            const uint32_t since = millis() - s_dead_ms;
            if (since < 200) vTaskDelay(pdMS_TO_TICKS(200 - since));
        }
        if (!s_stack) {
            s_stack = (StackType_t*)heap_caps_aligned_alloc(16, SONOS_EVT_TASK_STACK_BYTES, MALLOC_CAP_SPIRAM);
        }
        void* mem = s_stack ? heap_caps_malloc(sizeof(EvtBlock), MALLOC_CAP_SPIRAM) : nullptr;
        if (!s_stack || !mem) {
            Serial.println("[EVT] PSRAM allocation failed - polling only");
            if (mem) heap_caps_free(mem);
            ok = false;
        } else {
            s_block = new (mem) EvtBlock();
            s_stop = false;
            s_healthy = false;
            s_resync = 0;
            s_lsock = s_csock = -1;
            s_state = SEV_WAIT_WIFI;
            s_task_alive = true;
            s_handle = xTaskCreateStaticPinnedToCore(
                evtTask, "SonosEvt", SONOS_EVT_TASK_STACK_BYTES / sizeof(StackType_t), NULL, 1,
                s_stack, &s_tcb, 1);
            if (!s_handle) {
                s_task_alive = false;
                s_state = SEV_OFF;
                heap_caps_free(s_block);
                s_block = nullptr;
                Serial.println("[EVT] task create failed - polling only");
                ok = false;
            }
        }
    }
    __sync_lock_release(&s_start_guard);
    return ok;
}

bool sonosEventsStop(uint32_t waitMs, bool force) {
    if (!s_task_alive) return true;
    s_stop = true;
    const uint32_t t0 = millis();
    while (s_task_alive && (uint32_t)(millis() - t0) < waitMs) vTaskDelay(pdMS_TO_TICKS(50));
    if (!s_task_alive) return true;
    if (!force || waitMs == 0) return false;
    // Still alive after the wait: the caller accepted a forced stop (OTA). The
    // task may have held network_mutex; the OTA caller recreates it.
    Serial.println("[EVT] WARNING: force-deleting events task (did not exit in time)");
    closeFd(s_csock);
    closeFd(s_lsock);
    EvtBlock* b = s_block;
    s_block = nullptr;
    s_healthy = false;
    s_state = SEV_OFF;
    s_dead_ms = millis();
    s_dead_set = true;
    s_task_alive = false;
    if (s_handle) vTaskDelete(s_handle);
    s_handle = nullptr;
    if (b) heap_caps_free(b);
    return true;
}
