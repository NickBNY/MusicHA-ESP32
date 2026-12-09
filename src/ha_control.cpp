/**
 * Home Assistant control, firmware side (mainAppTask).
 *
 * The HA task (src/esphome_api.cpp) validates a command and enqueues it through
 * haControlPush(). haControlTick(), called from haTick() on mainAppTask, pops at
 * most two commands per pass and runs them through the same calls a touch uses,
 * so LVGL and NVS stay on this task. Blocking work (playURI) runs on one
 * guarded one-shot task.
 *
 * Also here: the control and restart settings, the pre-shared key (generation,
 * NVS blob, base64 for the Settings card), the entropy pool for the Noise
 * ephemeral key, the select option lists, and the control fields of the
 * snapshot.
 *
 * Logging is event level. A command line carries its kind and outcome, never a
 * value. The key is never logged, not even its length. A media URL is logged as
 * scheme and length only.
 */

#include "ui_common.h"
#include "config.h"
#include "esphome_api.h"
#include "esphome_entities.h"
#include "ha_config.h"
#include "ha_control_logic.h"
#include "favorites.h"
#include "recents.h"
#include "fav_verify.h"
#include "now_playing.h"
#include "transport_ui.h"
#include "action_feedback.h"
#include "reboot_log.h"
#include "display_driver.h"
#include "net_supervisor.h"
#include "plex_logic.h"
#include <esp_random.h>
#include <esp_heap_caps.h>
#include <bootloader_random.h>

using namespace esphome;

// ---------------------------------------------------------------------------
// Settings and key
// ---------------------------------------------------------------------------

static bool              s_loaded    = false;
static volatile bool     s_control   = false;
static volatile bool     s_restart   = false;
static volatile bool     s_key_error = false;
static volatile uint32_t s_key_epoch = 0;
static uint8_t           s_key[32];
static volatile bool     s_key_ok    = false;
static StaticSemaphore_t s_key_mtx_buf;
static SemaphoreHandle_t s_key_mtx   = nullptr;

// Entropy pool for the Noise ephemeral key. The P4 has no RF of its own (Wi-Fi is on
// the C6), so esp_random() alone is not guaranteed to be true random. mainAppTask
// refills the pool with the SAR ADC entropy source enabled; the HA task takes it.
static uint8_t           s_pool[32];
static volatile bool     s_pool_full = false;

static volatile uint32_t s_fast_until = 0;
static volatile bool     s_fast_set   = false;

static void wipe(void* p, size_t n) {
    volatile uint8_t* v = (volatile uint8_t*)p;
    for (size_t i = 0; i < n; i++) v[i] = 0;
}

// 32 random bytes with the ADC entropy source on. mainAppTask only: the source must
// not run while anything else reads the ADC, and nothing else in this firmware does.
static bool freshRandom(uint8_t out[32]) {
    bootloader_random_enable();
    esp_fill_random(out, 32);
    bootloader_random_disable();
    uint8_t acc = 0;
    for (int i = 0; i < 32; i++) acc |= out[i];
    return acc != 0;
}

static bool storeKey(const uint8_t key[32]) {
    return wifiPrefs.putBytes(NVS_KEY_HA_PSK, key, 32) == 32;
}

static void publishKey(const uint8_t key[32]) {
    if (s_key_mtx && xSemaphoreTake(s_key_mtx, pdMS_TO_TICKS(20)) == pdTRUE) {
        memcpy(s_key, key, 32);
        s_key_ok = true;
        xSemaphoreGive(s_key_mtx);
    }
    s_key_epoch = s_key_epoch + 1;
}

static void dropKey() {
    if (s_key_mtx && xSemaphoreTake(s_key_mtx, pdMS_TO_TICKS(20)) == pdTRUE) {
        wipe(s_key, sizeof(s_key));
        s_key_ok = false;
        xSemaphoreGive(s_key_mtx);
    }
}

// Reads the NVS blob into RAM. False when it is missing or not 32 bytes.
static bool loadKey() {
    if (wifiPrefs.getBytesLength(NVS_KEY_HA_PSK) != 32) return false;
    uint8_t k[32];
    if (wifiPrefs.getBytes(NVS_KEY_HA_PSK, k, 32) != 32) return false;
    publishKey(k);
    wipe(k, sizeof(k));
    return true;
}

static bool makeNewKey() {
    uint8_t k[32];
    if (!freshRandom(k)) {
        wipe(k, sizeof(k));
        Serial.println("[HA] key generation failed");
        return false;
    }
    const bool stored = storeKey(k);
    if (!stored) Serial.println("[HA] key not saved to flash, kept in RAM");
    publishKey(k);   // a failed NVS write keeps the RAM value, per the design note
    wipe(k, sizeof(k));
    return true;
}

void haControlLoad() {
    if (s_loaded) return;
    s_loaded = true;
    if (!s_key_mtx) s_key_mtx = xSemaphoreCreateMutexStatic(&s_key_mtx_buf);
    s_control = wifiPrefs.getBool(NVS_KEY_HA_CTL, false);
    s_restart = wifiPrefs.getBool(NVS_KEY_HA_RST, false);
    if (s_control && !loadKey()) {
        if (makeNewKey()) {
            Serial.println("[HA] key regenerated");
        } else {
            s_control   = false;
            s_key_error = true;
            wifiPrefs.putBool(NVS_KEY_HA_CTL, false);
        }
    }
}

bool haIsControl()           { haControlLoad(); return s_control; }
bool haIsRestartAllowed()    { haControlLoad(); return s_restart; }
bool haKeyError()            { return s_key_error; }
uint32_t haKeyEpoch()        { return s_key_epoch; }

// The live setting. Read from the HA task and from the ring producer.
bool haControlAllowed() { return s_loaded && s_control && haIsEnabled(); }

bool haSetControl(bool on) {
    haControlLoad();
    if (on == s_control) return true;
    if (on) {
        if (!haIsEnabled()) return false;
        s_key_error = false;
        if (!loadKey() && !makeNewKey()) {
            s_key_error = true;
            return false;
        }
    }
    wifiPrefs.putBool(NVS_KEY_HA_CTL, on);
    s_control = on;
    if (!on) {
        dropKey();
        s_pool_full = false;
        wipe(s_pool, sizeof(s_pool));
    }
    s_key_epoch = s_key_epoch + 1;   // the task closes the client
    return true;
}

void haSetRestartAllowed(bool on) {
    haControlLoad();
    if (on == s_restart) return;
    wifiPrefs.putBool(NVS_KEY_HA_RST, on);
    s_restart = on;
}

bool haRegenerateKey() {
    haControlLoad();
    if (!s_control) return false;
    s_key_error = false;
    if (!makeNewKey()) {
        s_key_error = true;
        return false;
    }
    return true;
}

bool haKeyCopy(uint8_t out[32]) {
    if (!s_key_mtx || xSemaphoreTake(s_key_mtx, pdMS_TO_TICKS(5)) != pdTRUE) return false;
    const bool ok = s_key_ok;
    if (ok) memcpy(out, s_key, 32);
    xSemaphoreGive(s_key_mtx);
    return ok;
}

// RFC 4648 base64 of the 32-byte key into out[45] (44 characters and NUL).
bool haKeyBase64(char out[45]) {
    uint8_t k[32];
    if (!haKeyCopy(k)) return false;
    static const char tbl[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t o = 0;
    for (size_t i = 0; i < 32; i += 3) {
        const uint32_t n = ((uint32_t)k[i] << 16) | (i + 1 < 32 ? (uint32_t)k[i + 1] << 8 : 0) |
                           (i + 2 < 32 ? (uint32_t)k[i + 2] : 0);
        out[o++] = tbl[(n >> 18) & 63];
        out[o++] = tbl[(n >> 12) & 63];
        out[o++] = (i + 1 < 32) ? tbl[(n >> 6) & 63] : '=';
        out[o++] = (i + 2 < 32) ? tbl[n & 63] : '=';
    }
    out[o] = 0;
    wipe(k, sizeof(k));
    return true;
}

// Ephemeral key material for one handshake (HA task). The pool bytes are XORed with
// esp_random() so a missing refill still gives the hardware generator's output.
void haEntropy(uint8_t out[32]) {
    esp_fill_random(out, 32);
    if (s_pool_full) {
        for (int i = 0; i < 32; i++) out[i] ^= s_pool[i];
        wipe(s_pool, sizeof(s_pool));
        s_pool_full = false;
    }
}

// ---------------------------------------------------------------------------
// Producer side (HA task)
// ---------------------------------------------------------------------------

bool haFastWindowOpen() {
    return s_fast_set && (int32_t)(s_fast_until - millis()) > 0;
}

ha_ctl::Drop haControlPush(const ha_ctl::Cmd& c, const char* text, size_t len) {
    if (!haControlAllowed()) return ha_ctl::DROP_DISABLED;
    ha_ctl::Drop why = ha_ctl::DROP_NONE;
    if (!haRingPush(c, text, len, &why)) return why;
    s_fast_until = millis() + HA_FAST_WINDOW_MS;
    s_fast_set   = true;
    return ha_ctl::DROP_NONE;
}

// ---------------------------------------------------------------------------
// Work area (PSRAM, allocated while control is allowed)
// ---------------------------------------------------------------------------

struct CtlWork {
    ha_ctl::OptionList pub[kSelectCount];   // what was last built
    FavView            fav[FAV_SHOWN];
    RecentView         rec[recents::RING_MAX];
    int                nfav;
    int                nrec;
    char               nm[32][HA_OPT_LEN + 1];
    char               text[HA_URL_MAX + 1];
    uint32_t           built_ms;
    uint32_t           fav_ver;
    uint32_t           rec_ver;
    int                dev_count;
    uint32_t           pub_hash;
    uint32_t           pub_ms;
    bool               built;
    bool               published;
};

static CtlWork* s_work = nullptr;

static void releaseWork() {
    if (!s_work) return;
    heap_caps_free(s_work);
    s_work = nullptr;
}

static bool ensureWork() {
    if (s_work) return true;
    void* m = heap_caps_calloc(1, sizeof(CtlWork), MALLOC_CAP_SPIRAM);
    if (!m) return false;
    s_work = (CtlWork*)m;
    return true;
}

uint32_t haOptionsHash(const ha_ctl::OptionList* l) {
    uint32_t h = 2166136261u;
    for (int i = 0; i < kSelectCount; i++) {
        h *= 16777619u;
        h ^= ha_ctl::optionsHash(l[i]);
    }
    return h;
}

static void buildLists(uint32_t now) {
    CtlWork* w = s_work;
    // Speakers: option source index = device index, ref = hash of the room name.
    const char* names[32] = {};
    uint32_t refs[32] = {};
    int n = sonos.getDeviceCount();
    if (n > 32) n = 32;
    for (int i = 0; i < n; i++) {
        SonosDevice* d = sonos.getDevice(i);
        w->nm[i][0] = 0;
        names[i] = nullptr;
        refs[i] = 0;
        if (!d) continue;
        copyText(w->nm[i], sizeof(w->nm[i]), d->roomName.c_str());
        names[i] = w->nm[i];
        refs[i] = fnv1(d->roomName.c_str());
    }
    ha_ctl::buildOptions(&w->pub[0], names, refs, (size_t)n);

    // Favorites.
    int nf = favoritesCount();
    if (nf > FAV_SHOWN) nf = FAV_SHOWN;
    w->nfav = 0;
    const char* fn[FAV_SHOWN] = {};
    uint32_t fr[FAV_SHOWN] = {};
    for (int i = 0; i < nf; i++) {
        if (favoritesView(i, &w->fav[i])) {
            fn[i] = w->fav[i].title;
            fr[i] = w->fav[i].key;
        } else {
            w->fav[i].title[0] = 0;
            fn[i] = nullptr;
            fr[i] = 0;
        }
    }
    w->nfav = nf;
    ha_ctl::buildOptions(&w->pub[1], fn, fr, (size_t)nf);

    // Recents. A busy ring (-1) keeps the previous list.
    const int nr = recentsSnapshot(w->rec, recents::RING_MAX);
    if (nr >= 0) {
        w->nrec = nr;
        const char* rn[recents::RING_MAX] = {};
        uint32_t rr[recents::RING_MAX] = {};
        for (int i = 0; i < nr; i++) {
            rn[i] = w->rec[i].title;
            rr[i] = w->rec[i].key;
        }
        ha_ctl::buildOptions(&w->pub[2], rn, rr, (size_t)nr);
    }
    w->built      = true;
    w->built_ms   = now;
    w->fav_ver    = favoritesVersion();
    w->rec_ver    = recentsVersion();
    w->dev_count  = sonos.getDeviceCount();
}

static void refreshOptions(uint32_t now) {
    if (!ensureWork()) return;
    CtlWork* w = s_work;
    const bool due = !w->built || (uint32_t)(now - w->built_ms) >= 10000 ||
                     favoritesVersion() != w->fav_ver || recentsVersion() != w->rec_ver ||
                     sonos.getDeviceCount() != w->dev_count;
    if (!due) return;
    // Version changes are rate limited to 1 per second so a busy list cannot spin.
    if (w->built && (uint32_t)(now - w->built_ms) < 1000) return;
    buildLists(now);
    const uint32_t h = haOptionsHash(w->pub);
    if (w->published && h == w->pub_hash && (uint32_t)(now - w->pub_ms) < 10000) return;
    if (haPublishOptions(w->pub)) {
        w->published = true;
        w->pub_hash  = h;
        w->pub_ms    = now;
    } else {
        w->published = false;   // busy or no task yet: try again next pass
    }
}

// ---------------------------------------------------------------------------
// Consumer side (mainAppTask)
// ---------------------------------------------------------------------------

static void logCmd(uint8_t kind, uint8_t drop) {
    if (drop == ha_ctl::DROP_NONE) Serial.printf("[HA] cmd kind=%u ok\n", (unsigned)kind);
    else Serial.printf("[HA] cmd kind=%u drop=%s\n", (unsigned)kind, ha_ctl::dropName(drop));
}

// What the highlighted tile was just before this command, as the panel's own tap
// computes it (ui_theme_amber.cpp tileTapCb), derived from the same inputs the
// tracker uses: the painted tiles, the live snapshot and the started record.
static void prevOf(npm::Mode* mode, uint32_t* key) {
    *mode = npm::OFF;
    *key  = 0;
    const npm::Live l = nowPlayingLive();
    if (!l.valid || l.ageMs > npm::STALE_MS) return;
    npm::Tile t[16];
    const int n = nowPlayingTiles(t, 16);
    const int bi = npm::best(t, n, l, nowPlayingStarted());
    if (bi < 0) return;
    *mode = l.playing ? npm::PLAYING : npm::PAUSED;
    *key  = t[bi].key;
}

struct PlayJob {
    char url[HA_URL_MAX + 1];
};

static void haPlayTask(void* arg) {
    PlayJob* j = (PlayJob*)arg;
    const bool ok = sonos.playURI(j->url, "");
    wipe(j, sizeof(*j));
    heap_caps_free(j);
    if (!ok) Serial.println("[HA] play_media failed");
    favoritesPlayRelease();
    vTaskDelete(NULL);
}

static uint8_t doPlayMedia(const char* url) {
    if (sonos.linkDown()) return ha_ctl::DROP_LINK_DOWN;
    if (!favoritesPlayAcquire()) return ha_ctl::DROP_BUSY;
    PlayJob* j = (PlayJob*)heap_caps_malloc(sizeof(PlayJob), MALLOC_CAP_SPIRAM);
    if (!j) {
        favoritesPlayRelease();
        return ha_ctl::DROP_BUSY;
    }
    strncpy(j->url, url, sizeof(j->url) - 1);
    j->url[sizeof(j->url) - 1] = 0;
    const size_t len = strlen(j->url);
    const bool https = len >= 8 && (j->url[4] == 's' || j->url[4] == 'S');
    if (xTaskCreatePinnedToCore(haPlayTask, "HaPlay", 8192, j, 1, NULL, 1) != pdPASS) {
        wipe(j, sizeof(*j));
        heap_caps_free(j);
        favoritesPlayRelease();
        Serial.println("[HA] play_media task create failed");
        return ha_ctl::DROP_BUSY;
    }
    Serial.printf("[HA] play_media scheme=%s len=%u\n", https ? "https" : "http", (unsigned)len);
    if (btn_play) feedbackBegin(action_fb::START, btn_play);
    return ha_ctl::DROP_NONE;
}

static uint8_t doTile(bool favorite, const ha_ctl::Cmd& c) {
    if (!transportLinkGate()) return ha_ctl::DROP_LINK_DOWN;   // shows the panel's own hint
    const int idx = c.arg;
    npm::Tile nt;
    char title[48];
    if (favorite) {
        FavView fv;
        if (!favoritesView(idx, &fv) || fv.key != c.key) return ha_ctl::DROP_UNKNOWN_OPTION;
        nt.keyU = fv.keyU; nt.keyT = fv.keyT; nt.key = fv.key; nt.type = fv.type;
        copyText(title, sizeof(title), fv.title);
    } else {
        if (!s_work) return ha_ctl::DROP_UNKNOWN_OPTION;
        RecentView rv;
        bool found = false;
        const int nr = recentsSnapshot(s_work->rec, recents::RING_MAX);
        if (nr > idx && idx >= 0 && s_work->rec[idx].key == c.key) {
            rv = s_work->rec[idx];
            found = true;
        }
        if (!found) return ha_ctl::DROP_UNKNOWN_OPTION;
        nt.keyU = rv.keyU; nt.keyT = rv.keyT; nt.key = rv.key; nt.type = rv.type;
        copyText(title, sizeof(title), rv.title);
    }
    npm::Mode pm;
    uint32_t pk;
    prevOf(&pm, &pk);
    favVerifyCapture(pm, pk);
    const bool started = favorite ? favoritesPlayChecked(idx, c.key) : recentsPlayTile(idx, c.key);
    if (!started) return ha_ctl::DROP_BUSY;
    if (btn_play) favVerifyStart(btn_play, nt, title);
    else Serial.println("[HA] started without verification (no play button)");
    return ha_ctl::DROP_NONE;
}

static void doRestart() {
    Serial.println("[HA] restart requested by Home Assistant");
    rebootNoteCause(reboot_log::CAUSE_USER);
    sonos.suspendTasks();
    display_set_brightness(0);
    vTaskDelay(pdMS_TO_TICKS(150));
    ESP.restart();
}

static uint8_t execute(const ha_ctl::Cmd& c, const char* text, uint32_t now) {
    if (ha_ctl::isStale(c.recv_ms, now)) return ha_ctl::DROP_STALE;
    const bool guarded = c.kind == ha_ctl::CMD_VOLUME || c.kind == ha_ctl::CMD_ROOM_VOLUME ||
                         c.kind == ha_ctl::CMD_SPEAKER_SELECT || c.kind == ha_ctl::CMD_FAVORITE ||
                         c.kind == ha_ctl::CMD_RECENT;
    if (guarded && ha_ctl::panelInUse(lv_display_get_inactive_time(NULL))) return ha_ctl::DROP_PANEL_IN_USE;
    SonosDevice* d = sonos.getCurrentDevice();
    switch (c.kind) {
        case ha_ctl::CMD_PLAY:
            if (d && d->isPlaying) return ha_ctl::DROP_NONE;   // already playing: ev_play would pause
            ev_play(nullptr);
            return ha_ctl::DROP_NONE;
        case ha_ctl::CMD_PAUSE:
            if (!d || !d->isPlaying) return ha_ctl::DROP_NONE;
            ev_play(nullptr);
            return ha_ctl::DROP_NONE;
        case ha_ctl::CMD_NEXT: ev_next(nullptr); return ha_ctl::DROP_NONE;
        case ha_ctl::CMD_PREVIOUS: ev_prev(nullptr); return ha_ctl::DROP_NONE;
        case ha_ctl::CMD_MUTE: sonos.setMute(c.arg != 0); return ha_ctl::DROP_NONE;
        case ha_ctl::CMD_VOLUME_UP: sonos.volumeUp(5); return ha_ctl::DROP_NONE;
        case ha_ctl::CMD_VOLUME_DOWN: sonos.volumeDown(5); return ha_ctl::DROP_NONE;
        case ha_ctl::CMD_VOLUME:
            if (c.arg < 0 || c.arg > 100) return ha_ctl::DROP_BAD_ARG;
            sonos.setGroupVolume(c.arg);
            return ha_ctl::DROP_NONE;
        case ha_ctl::CMD_ROOM_VOLUME: {
            if (c.arg < 0 || c.arg > 100) return ha_ctl::DROP_BAD_ARG;
            int idx[HA_ROOM_SLOTS];
            const int n = sonos.groupMembers(idx, HA_ROOM_SLOTS);
            if (c.slot >= n) return ha_ctl::DROP_SLOT_UNUSED;
            sonos.setDeviceVolume(idx[c.slot], c.arg);
            return ha_ctl::DROP_NONE;
        }
        case ha_ctl::CMD_SPEAKER_SELECT: {
            SonosDevice* t = c.arg >= 0 ? sonos.getDevice(c.arg) : nullptr;
            if (!t || fnv1(t->roomName.c_str()) != c.key) return ha_ctl::DROP_UNKNOWN_OPTION;
            sonos.selectDevice(c.arg);
            sonos.startTasks();
            return ha_ctl::DROP_NONE;
        }
        case ha_ctl::CMD_FAVORITE: return doTile(true, c);
        case ha_ctl::CMD_RECENT: return doTile(false, c);
        case ha_ctl::CMD_PLAY_MEDIA: return doPlayMedia(text);
        case ha_ctl::CMD_RESTART:
            if (!haIsRestartAllowed()) return ha_ctl::DROP_UNSUPPORTED;
            doRestart();   // does not return
            return ha_ctl::DROP_NONE;
        default: return ha_ctl::DROP_UNSUPPORTED;
    }
}

void haControlTick() {
    if (!haControlAllowed()) {
        releaseWork();
        return;
    }
    const uint32_t now = millis();
    if (!s_pool_full && freshRandom(s_pool)) s_pool_full = true;
    refreshOptions(now);
    if (!s_work) return;
    for (int i = 0; i < 2; i++) {
        ha_ctl::Cmd c;
        if (!haRingPop(&c, s_work->text, sizeof(s_work->text))) break;
        const uint8_t drop = execute(c, s_work->text, now);
        if (drop != ha_ctl::DROP_NONE) haRingNoteDrop(drop);
        logCmd(c.kind, drop);
    }
}

// ---------------------------------------------------------------------------
// Snapshot (called from haSnapshotTick on mainAppTask)
// ---------------------------------------------------------------------------

static ha_ctl::MediaTracker s_media;

static void fillSource(HaSnapshot& s, SonosDevice* d) {
    const char* text = "Idle";
    if (d) {
        const char* u = d->currentURI.c_str();
        if (d->isLineIn) text = "Line-in";
        else if (d->isTvAudio) text = "TV";
        else if (d->isRadioStation) text = "Radio";
        else if (!u || !*u) text = "Idle";
        else if (plex::isPlexMediaUri(u)) text = "Plex";
        else if (strncmp(u, "x-sonos-spotify:", 16) == 0 || strstr(u, "spotify")) text = "Spotify";
        else if (strncmp(u, "x-rincon-queue:", 15) == 0) text = "Queue";
        else text = "Other";
    }
    copyText(s.source, sizeof(s.source), text);
    s.setValid(E_SOURCE, true);
}

static void fillConnection(HaSnapshot& s) {
    const transport_link::LinkInputs li = sonos.linkSnapshot();
    ha_ctl::LinkInputs in;
    in.reason       = (uint8_t)transport_link::linkReason(li);
    in.error_count  = li.errorCount;
    in.last_ok_ms   = li.lastOkMs;
    in.last_fail_ms = li.lastFailMs;
    const char* st  = netSupervisorStatus();
    in.supervisor_recovering = strstr(st, "reconnecting") != nullptr ||
                               strstr(st, "Restarted by supervisor") != nullptr;
    s.conn_state = ha_ctl::connectionState(in);
    s.setValid(E_CONNECTION_STATE, true);
}

// Position of the option built from source index `src`, or 255.
static uint8_t posOfSrc(const ha_ctl::OptionList& l, int src) {
    if (l.placeholder) return 255;
    for (uint8_t i = 0; i < l.count; i++)
        if (l.src[i] == src) return i;
    return 255;
}

static uint8_t posOfPlaying(const ha_ctl::OptionList& l, const npm::Tile* t, int n) {
    const npm::Live live = nowPlayingLive();
    if (!live.valid || !live.playing || l.placeholder) return 255;
    const int bi = npm::best(t, n, live, nowPlayingStarted());
    return bi < 0 ? (uint8_t)255 : posOfSrc(l, bi);
}

void haControlFillSnapshot(HaSnapshot& s, bool debug) {
    SonosDevice* d = sonos.getCurrentDevice();
    fillSource(s, d);
    fillConnection(s);
    if (debug) {
        uint32_t total = 0;
        uint8_t last = 0;
        haRingStats(&total, &last);
        s.cmd_dropped = total;
        copyText(s.cmd_last_drop, sizeof(s.cmd_last_drop), ha_ctl::dropName(last));
        s.setValid(E_HA_CMD_DROPPED, true);
        s.setValid(E_HA_CMD_LAST_DROP, true);
    }
    if (!haControlAllowed() || !d) return;

    s.media_state = s_media.update(sonos.linkDown(), d->transportState);
    s.muted = d->isMuted;
    const int gv = sonos.groupVolume();
    if (gv >= 0) {
        s.group_volume = (float)(gv > 100 ? 100 : gv);
        s.setValid(E_VOLUME_SET, true);
    }
    s.setValid(E_SONOS, true);

    int idx[HA_ROOM_SLOTS];
    const int n = sonos.groupMembers(idx, HA_ROOM_SLOTS);
    for (int k = 0; k < n && k < HA_ROOM_SLOTS; k++) {
        SonosDevice* m = sonos.getDevice(idx[k]);
        if (!m) continue;
        copyText(s.slot_name[k], sizeof(s.slot_name[k]), m->roomName.c_str());
        s.slot_valid |= (uint8_t)(1u << k);
        s.setValid(E_ROOM_NAME_1 + k, true);
        const int v = sonos.deviceVolume(idx[k]);
        if (v >= 0) {
            s.slot_volume[k] = (float)(v > 100 ? 100 : v);
            s.setValid(E_ROOM_VOLUME_1 + k, true);
        }
    }

    // The select states are positions in the lists last built.
    int cur = 0;
    for (int i = 0; i < sonos.getDeviceCount(); i++)
        if (sonos.getDevice(i) == d) { cur = i; break; }
    s.selected_speaker = (uint8_t)cur;
    s.select_index[0] = s.select_index[1] = s.select_index[2] = 255;
    if (s_work && s_work->built) {
        const uint8_t sp = posOfSrc(s_work->pub[0], cur);
        if (sp != 255) { s.select_index[0] = sp; s.setValid(E_SPEAKER_SELECT, true); }
        npm::Tile tf[FAV_SHOWN];
        for (int i = 0; i < s_work->nfav; i++) {
            tf[i].keyU = s_work->fav[i].keyU; tf[i].keyT = s_work->fav[i].keyT;
            tf[i].key = s_work->fav[i].key;   tf[i].type = s_work->fav[i].type;
        }
        const uint8_t fp = posOfPlaying(s_work->pub[1], tf, s_work->nfav);
        if (fp != 255) { s.select_index[1] = fp; s.setValid(E_FAVORITE_SELECT, true); }
        npm::Tile tr[recents::RING_MAX];
        for (int i = 0; i < s_work->nrec; i++) {
            tr[i].keyU = s_work->rec[i].keyU; tr[i].keyT = s_work->rec[i].keyT;
            tr[i].key = s_work->rec[i].key;   tr[i].type = s_work->rec[i].type;
        }
        const uint8_t rp = posOfPlaying(s_work->pub[2], tr, s_work->nrec);
        if (rp != 255) { s.select_index[2] = rp; s.setValid(E_RECENT_SELECT, true); }
    }
}
