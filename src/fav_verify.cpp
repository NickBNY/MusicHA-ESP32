/**
 * Verification of a tapped favourite and the revert to the previous source.
 * See include/fav_verify.h and include/fav_verify_logic.h.
 *
 * No secrets in the log: a uri can carry a Plex token, so only its scheme (the
 * part before ':') is ever printed, and tiles are named by their key hash.
 */
#include "ui_common.h"
#include "config.h"
#include "fav_verify.h"
#include "fav_verify_logic.h"
#include "now_playing.h"
#include "favorites.h"
#include "recents.h"
#include "action_feedback.h"
#include "plex_client.h"
#include "net_supervisor_logic.h"
#include "transport_ui.h"
#include "amber.h"
#include "ui_fonts.h"
#include "ui_scale.h"
static favv::Verifier   s_v;                       // LVGL task only
static volatile uint32_t s_cur_gen = 0;            // mirror of s_v.generation() for the revert task
static npm::Tile        s_tapped;
static char             s_name[48];
static uint32_t         s_base_key = 0;            // action_fb key at the tap
static uint32_t         s_prev_key = 0;            // tile highlighted before the tap
static bool             s_already_cur = false;
static volatile bool    s_start_failed = false;
// What the revert needs, copied before its task starts (guarded by s_rv_busy).
static favv::Prev       s_prev;                    // captured on the tap
static String           s_prev_uri;
static npm::Mode        s_prev_mode = npm::OFF;
struct Revert {
    uint32_t gen = 0;
    uint32_t tileKey = 0;
    bool     viaTile = false, wasPlaying = false, queue = false;
    int      trackNum = 0, posSec = 0;
    String   uri;
};
static Revert                s_rv;
static volatile bool         s_rv_busy = false;
static volatile uint32_t     s_rv_since = 0;       // millis() | 1 while s_rv_busy
static volatile int          s_rv_result = 0;      // 0 none, 1 restored, 2 failed, 3 skipped
static void syncGen() { s_cur_gen = s_v.generation(); }
// ── Toast on the top layer (outlives the player screen) ─────────────────────
static lv_obj_t*   s_toast = nullptr;
static lv_timer_t* s_toast_tmr = nullptr;
static void toastTimerCb(lv_timer_t*) {
    s_toast_tmr = nullptr;                          // repeat count 1: LVGL deletes the timer
    if (s_toast) { lv_obj_t* t = s_toast; s_toast = nullptr; lv_obj_delete(t); }
}
static void toast(const char* text) {
    if (s_toast) { lv_obj_t* t = s_toast; s_toast = nullptr; lv_obj_delete(t); }
    if (s_toast_tmr) { lv_timer_delete(s_toast_tmr); s_toast_tmr = nullptr; }
    lv_obj_t* l = lv_label_create(lv_layer_top());
    s_toast = l;
    lv_obj_remove_flag(l, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_text_font(l, &font_text_14, 0);
    lv_obj_set_style_text_color(l, AMB_TEXT, 0);
    lv_obj_set_style_bg_color(l, AMB_RAISED, 0);
    lv_obj_set_style_bg_opa(l, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(l, AMB_ACCENT_DIM, 0);
    lv_obj_set_style_border_width(l, 1, 0);
    lv_obj_set_style_radius(l, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_pad_hor(l, SMIN(14), 0);
    lv_obj_set_style_pad_ver(l, SMIN(6), 0);
    lv_obj_set_style_max_width(l, SX(520), 0);
    lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
    lv_label_set_text(l, text);
    lv_obj_align(l, LV_ALIGN_TOP_MID, 0, SY(52));
    s_toast_tmr = lv_timer_create(toastTimerCb, 3500, nullptr);
    lv_timer_set_repeat_count(s_toast_tmr, 1);
}
// "scheme" of a uri, for logs. Never the rest.
static void uriScheme(const String& uri, char* out, size_t n) {
    const int c = uri.indexOf(':');
    const int len = (c > 0 && c < (int)n - 1) ? c : 0;
    for (int i = 0; i < len; i++) out[i] = uri[i];
    out[len] = '\0';
}
// ── Capture ─────────────────────────────────────────────────────────────────
void favVerifyCapture(npm::Mode prevMode, uint32_t prevKey) {
    s_prev = favv::Prev();
    s_prev_uri = "";
    s_prev_mode = prevMode;
    s_prev_key = prevMode != npm::OFF ? prevKey : 0;
    SonosDevice* d = sonos.getCurrentDevice();
    if (!d) return;
    if (xSemaphoreTake(sonos.getDeviceMutex(), pdMS_TO_TICKS(10)) != pdTRUE) return;   // not captured
    const bool playing = d->isPlaying;
    const bool radio = d->isRadioStation;
    String uri = d->currentURI;
    s_prev.trackNum = d->currentTrackNumber;
    s_prev.posSec = d->relTimeSeconds;
    const bool queue = !radio && d->totalTracks > 1;
    xSemaphoreGive(sonos.getDeviceMutex());
    s_prev.captured = true;
    s_prev.viaTile = s_prev_key != 0;
    s_prev.wasPlaying = s_prev.viaTile ? prevMode == npm::PLAYING : playing;
    s_prev.hadSource = s_prev.viaTile || uri.length() > 0;
    if (!queue) { s_prev.trackNum = 0; s_prev.posSec = 0; }
    if (!s_prev.viaTile && uri.length() > 0) {
        // A Plex media url carries a token and must not be kept or replayed by uri.
        s_prev.uriLen = plex::isPlexMediaUri(uri.c_str()) ? favv::PREV_URI_MAX + 1 : (int)uri.length();
        if (s_prev.uriLen <= favv::PREV_URI_MAX) s_prev_uri = uri;
    }
}
// ── Judge (called by the feedback tick, LVGL task) ──────────────────────────
static void startRevert();
static favv::Obs buildObs() {
    favv::Obs o;
    nowPlayingRefresh(10);                         // a quiet speaker sends no update: read it (10 ms lock)
    const npm::Live l = nowPlayingLive();
    o.valid = l.valid && l.ageMs <= npm::STALE_MS && !l.transitioning;
    o.playing = o.valid && l.playing;
    o.keyChanged = nowPlayingKey() != s_base_key;
    if (!o.valid) return o;
    npm::Tile t[17];
    t[0] = s_tapped;
    const int n = nowPlayingTiles(t + 1, 16) + 1;
    const npm::Started& st = nowPlayingStarted();
    int sc = 0;
    const int bi = npm::best(t, n, l, st, &sc);
    o.tappedBest = bi == 0;
    const int tapped = npm::score(t[0], l, st);
    int os = 0; uint32_t okey = 0;
    for (int i = 1; i < n; i++) {
        if (t[i].key == s_tapped.key) continue;
        const int c = npm::score(t[i], l, st);
        if (c > os) { os = c; okey = t[i].key; }
    }
    o.otherStrong = os >= npm::STRONG && os > tapped;
    o.otherIsPrev = okey != 0 && okey == s_prev_key;
    return o;
}
// 0 pending, 1 confirmed, 2 failed (toast filled), 3 ended silently.
static int judge(uint32_t now, char* toastText, size_t n) {
    if (!s_v.verifying()) return 3;                // cancelled meanwhile: end without a verdict
    if (s_start_failed) { s_start_failed = false; s_v.startFailed(); }
    const favv::Event ev = s_v.step(now, buildObs());
    switch (ev) {
    case favv::EV_NONE:
        return 0;
    case favv::EV_CONFIRMED:
        Serial.printf("[FAV] verify: confirmed after %u ms\n", (unsigned)s_v.elapsed(now));
        return 1;
    case favv::EV_SUPERSEDED:
        Serial.println("[FAV] verify: another source took over, not restoring");
        return 3;
    case favv::EV_FAILED_KEEP:
        snprintf(toastText, n, s_v.plan() == favv::PLAN_UNRESTORABLE ? "Could not start %s, previous cannot be restored"
                                                                     : "Could not start %s", s_name);
        Serial.printf("[FAV] verify: not started (reason %d, plan %d)\n", (int)s_v.reason(), (int)s_v.plan());
        // Nothing was loaded before and something unidentified plays: stop it once.
        if (s_v.plan() == favv::PLAN_NONE && s_v.reason() == favv::R_OTHER_UNKNOWN) sonos.pause();
        return 2;
    case favv::EV_REVERT:
        if (transportLinkIsDown()) {
            // No link: a replay would be sent blind and could not be confirmed. Report instead.
            s_v.revertBlockedByLink();
            snprintf(toastText, n, "Speaker not responding");
            Serial.println("[FAV] verify: link down, previous source not restored");
            return 2;
        }
        snprintf(toastText, n, "Could not start %s, restoring previous", s_name);
        Serial.printf("[FAV] verify: not started (reason %d), restoring previous\n", (int)s_v.reason());
        startRevert();
        return 2;
    }
    return 0;
}
// ── Revert ──────────────────────────────────────────────────────────────────
static bool stillWanted(uint32_t gen) { return s_cur_gen == gen; }
static void revertTask(void*) {
    int result = 3;
    const uint32_t gen = s_rv.gen;
    if (favoritesPlayAcquire()) {                  // a tap on another tile holds this: do not fight it
        SonosDevice* d = sonos.getCurrentDevice();
        if (!d || !d->connected) {
            result = 2;
        } else if (stillWanted(gen)) {
            bool ok = false;
            if (s_rv.viaTile) {
                Serial.printf("[FAV] revert: tile %08x\n", (unsigned)s_rv.tileKey);
                ok = recentsReplayByKeyBlocking(s_rv.tileKey) || favoritesPlayByKeyBlocking(s_rv.tileKey);
            }
            if (!ok && s_rv.uri.length() > 0 && stillWanted(gen)) {
                char sch[24]; uriScheme(s_rv.uri, sch, sizeof(sch));
                Serial.printf("[FAV] revert: by uri (%s)\n", sch);
                ok = sonos.playURI(s_rv.uri.c_str(), "");
            }
            result = ok ? 1 : 2;
            if (ok && s_rv.queue && s_rv.trackNum > 1 && stillWanted(gen)) {
                vTaskDelay(pdMS_TO_TICKS(2000));
                if (stillWanted(gen)) sonos.playQueueItem(s_rv.trackNum);
                if (s_rv.posSec > 10 && stillWanted(gen)) { vTaskDelay(pdMS_TO_TICKS(1500)); if (stillWanted(gen)) sonos.seek(s_rv.posSec); }
            }
            if (ok && !s_rv.wasPlaying && stillWanted(gen)) {
                vTaskDelay(pdMS_TO_TICKS(1500));
                if (stillWanted(gen)) sonos.pause();
            }
        }
        favoritesPlayRelease();
    }
    s_rv.uri = "";
    s_rv_result = result;
    s_rv_since = 0;
    s_rv_busy = false;
    vTaskDelete(NULL);
}
static void startRevert() {
    if (!s_v.revertStart()) return;                // once per verification
    if (s_rv_busy) { s_v.revertDone(false); return; }
    s_rv.gen = s_v.generation();
    s_rv.tileKey = s_prev_key;
    s_rv.viaTile = s_prev.viaTile;
    s_rv.wasPlaying = s_prev.wasPlaying;
    s_rv.queue = s_prev.trackNum > 0;
    s_rv.trackNum = s_prev.trackNum;
    s_rv.posSec = s_prev.posSec;
    s_rv.uri = s_prev_uri;
    s_rv_result = 0;
    s_rv_since = millis() | 1;
    s_rv_busy = true;
    // Internal-SRAM stack (the default): the replay ends in lastSourceSave bookkeeping like a tap.
    if (xTaskCreatePinnedToCore(revertTask, "FavRevert", 8192, NULL, 1, NULL, 1) != pdPASS) {
        s_rv_since = 0;
        s_rv_busy = false;
        s_v.revertDone(false);
        Serial.println("[FAV] Could not start the revert task");
    }
}
// ── Public ──────────────────────────────────────────────────────────────────
bool favVerifyStart(lv_obj_t* anchor, const npm::Tile& tapped, const char* title) {
    const npm::Live live = nowPlayingLive();
    const npm::Started before = nowPlayingStarted();
    s_already_cur = npm::score(tapped, live, before) >= npm::MIN_SCORE;
    s_base_key = nowPlayingKey();
    s_tapped = tapped;
    strlcpy(s_name, title ? title : "", sizeof(s_name));
    // The tapped tile is the started source from now on (exact keys; the NVS write follows).
    npm::Started st;
    st.valid = tapped.keyT != 0;
    st.keyU = tapped.keyU; st.keyT = tapped.keyT; st.type = tapped.type;
    st.station = tapped.type == 'S' ? npm::ST_YES : tapped.type == 'A' ? npm::ST_NO : npm::ST_ANY;
    nowPlayingSetStarted(st);
    s_start_failed = false;
    // feedbackBeginVerify() cancels an older indicator, which cancels an older verification.
    if (!anchor || !feedbackBeginVerify(anchor, FAV_VERIFY_MS, judge)) { s_v.cancel(); syncGen(); return false; }
    s_v.begin(millis(), FAV_VERIFY_MS, s_prev, s_already_cur);
    syncGen();
    return true;
}
bool favVerifyVerifying() { return s_v.verifying(); }
void favVerifyCancel() {
    if (s_v.phase() == favv::IDLE) return;
    s_v.cancel();
    syncGen();
}
void favVerifyNoteSource(uint32_t keyU, uint32_t keyT) {
    if (!s_v.verifying()) return;      // a revert replays the old source: that is not a newer action
    const bool same = (keyU != 0 && keyU == s_tapped.keyU) || (keyT != 0 && keyT == s_tapped.keyT);
    if (!same) favVerifyCancel();
}
void favVerifyNoteStartFailed() { s_start_failed = true; }
void favVerifyPoll() {
    const int r = s_rv_result;
    if (r == 0) return;
    s_rv_result = 0;
    const bool wanted = s_v.phase() == favv::REVERTING;   // a newer user action cancels the report too
    s_v.revertDone(r == 1);
    if (r == 2 && wanted) toast("Speaker not responding");
    s_prev_uri = "";
}
bool favVerifyHeal(uint32_t now) {
    if (s_rv_busy && netsup::guardExpired(now, s_rv_since, 120000UL)) {
        s_rv_since = 0; s_rv_busy = false; s_v.revertDone(false); return true;
    }
    return false;
}
