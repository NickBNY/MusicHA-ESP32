/**
 * WiFi Settings Screen
 * Standard phone-style WiFi:
 *   - Status line at top (connected / not connected)
 *   - Password strip (hidden until network tapped) at y=76, h=56
 *   - Network list always at y=140 — NEVER overlaps the strip
 *   - Keyboard slides up from bottom; strip stays visible above it
 */

#include "ui_common.h"
#include "ui_settings_card.h"   // addScreenHeader() - shared title row
#include "ui_fonts.h"
#include "amber_icons.h"
#include "amber.h"
#include "ui_text_cache.h"
#include "config.h"
#include "net_supervisor.h"
#include "sonos_sync.h"
#include "wifi_creds_logic.h"
#include <WiFi.h>
#include <Preferences.h>
#include <esp_wifi.h>
// No Wi-Fi sleep, no CPU light sleep: the prebuilt libs leave CONFIG_PM_ENABLE and
// tickless idle undefined (so no DFS, no auto light sleep, no esp_pm_configure). If a
// future core turns either on, stop the build instead of shipping a sleeping radio.
#if defined(CONFIG_PM_ENABLE) || defined(CONFIG_FREERTOS_USE_TICKLESS_IDLE)
#error "Power management is enabled in sdkconfig: this build must never light-sleep or scale the CPU"
#endif

// Forward declaration
lv_obj_t* createSettingsSidebar(lv_obj_t* screen, int activeIdx);

// ── Live signal strength (#196) ─────────────────────────────────────────────
// The screen showed SSID and IP but nothing about link quality, so a panel
// misbehaving in a far room gave no hint that the link was the problem. The
// only RSSI anywhere was on the boot screen, which scrolls past.
//
// Four bars, read the way every phone draws them, using the SAME thresholds
// the scan list already colours its rows with (ui_handlers.cpp): -60 and -75.
// Keeping those identical matters - two different scales for "good signal" in
// one product is worse than not showing it at all.
#define WB_BARS   4
static lv_obj_t* wifi_bars[WB_BARS];
static lv_obj_t* lbl_wifi_rssi   = nullptr;
static lv_timer_t* wifi_rssi_timer = nullptr;

// Bars grow left to right. Heights are design-space; SY() is applied on build.
static const int WB_H[WB_BARS] = { 5, 9, 13, 17 };

static void wifiBarsUpdate(int32_t rssi, bool connected) {
    // Same three tiers as the scan list, plus a fourth bar so the strong case
    // reads as "full" rather than "one short of something".
    int lit;
    lv_color_t col;
    if      (!connected) { lit = 0; col = AMB_TEXT3;   }
    else if (rssi > -60) { lit = 4; col = AMB_LIVE;    }
    else if (rssi > -67) { lit = 3; col = AMB_LIVE;    }
    else if (rssi > -75) { lit = 2; col = AMB_ACCENT;  }
    // Weak is DIM, not red. The scan list greys its rows with COL_ERROR, but
    // that palette is not this one - Amber has no red at all, because gold is
    // its single action colour, and adding one would be a palette change the
    // UI linter would rightly flag. One lit bar out of four already says
    // "weak" without needing a colour to repeat it.
    else                 { lit = 1; col = AMB_TEXT3;   }

    for (int i = 0; i < WB_BARS; i++) {
        if (!wifi_bars[i]) continue;
        const bool on = (i < lit);
        lv_obj_set_style_bg_color(wifi_bars[i], on ? col : AMB_BORDER, 0);
        // Unlit bars stay visible but recede, so the widget keeps its shape
        // and you can see how many bars are MISSING, not just how many are on.
        lv_obj_set_style_bg_opa(wifi_bars[i], on ? LV_OPA_COVER : LV_OPA_40, 0);
    }
    if (lbl_wifi_rssi) {
        if (connected) lv_label_set_text_fmt(lbl_wifi_rssi, "%d dBm", (int)rssi);
        else           lv_label_set_text(lbl_wifi_rssi, "");
        lv_obj_set_style_text_color(lbl_wifi_rssi, col, 0);
    }
}

// ── Sampling off the LVGL task ───────────────────────────────────────────────
// WiFi.RSSI() and WiFi.SSID() are RPCs to the C6 over esp-hosted SDIO. Called from
// this timer and the SCREEN_LOADED handler they ran on the LVGL task, so opening
// WiFi (or leaving it open) stalled touch and drawing whenever the SDIO link was
// busy with art or lyrics. A one-shot task now samples both; the 500 ms timer
// below only paints what the task left and starts the next sample every 5 s.
// WiFi.status() and WiFi.localIP() stay here: a member read and an esp_netif read.
static volatile bool s_busy = false;            // sample task running
static volatile bool s_ready = false;           // s_rssi/s_ssid hold a new sample
static int8_t   s_rssi = 0;
static char     s_ssid[33] = "";
static bool     s_have_sample = false;          // LVGL task only
static uint32_t s_last_start = 0;
static bool     s_status_pending = false;       // rewrite the status line with the SSID

static void wifiSampleTask(void*) {
    int8_t r = WiFi.RSSI();
    String s = WiFi.SSID();
    s_rssi = r;
    strncpy(s_ssid, s.c_str(), sizeof(s_ssid) - 1);
    s_ssid[sizeof(s_ssid) - 1] = '\0';
    __sync_synchronize();                       // publish the sample before the flag
    s_ready = true;
    s_busy = false;
    vTaskDelete(NULL);
}

static void wifiStatusConnected() {
    lv_label_set_text_fmt(lbl_wifi_status,
        AMB_IC_WIFI " Connected to %s  (%s)",
        s_ssid, WiFi.localIP().toString().c_str());
    lv_obj_set_style_text_color(lbl_wifi_status, AMB_LIVE, 0);
}

static void wifiRssiTick(lv_timer_t*) {
    if (WiFi.status() != WL_CONNECTED) {
        wifiBarsUpdate(0, false);
        return;
    }
    if (s_ready) {
        __sync_synchronize();
        s_ready = false;
        s_have_sample = true;
        wifiBarsUpdate(s_rssi, true);
        if (s_status_pending) { s_status_pending = false; wifiStatusConnected(); }
        wifiSavedRowRefresh();
    } else if (!s_busy && !ota_in_progress && (uint32_t)(millis() - s_last_start) >= 5000) {
        s_last_start = millis();
        s_busy = true;
        if (xTaskCreatePinnedToCore(wifiSampleTask, "WiFiSample", 6144, NULL, 1, NULL, 1) != pdPASS)
            s_busy = false;
    }
}

// ── Saved credentials (rules and tests: include/wifi_creds_logic.h) ─────────
// Preferences adapter for the logic header. NVS writes run on mainAppTask only.
namespace {
struct PrefsStore {
    bool get(const char* k, char* out, size_t cap) {
        if (!wifiPrefs.isKey(k)) return false;
        wifiPrefs.getString(k, out, cap);
        return true;
    }
    // putString returns the length written, 0 on failure; the logic reads back anyway.
    bool put(const char* k, const char* v) { return wifiPrefs.putString(k, v) == strlen(v); }
    void remove(const char* k) { wifiPrefs.remove(k); }
};
}  // namespace
bool wifiCredsSave(const char* ssid, const char* pass) {
    PrefsStore st;
    const wifi_creds::SaveResult r = wifi_creds::save(st, wifi_creds::Pair(ssid, pass));
    Serial.printf("[WIFI] Credential save result %d\n", (int)r);
    return r == wifi_creds::SAVE_OK || r == wifi_creds::SAVE_UNCHANGED;
}
void wifiCredsRecover() {
    PrefsStore st;
    if (wifi_creds::recover(st) == wifi_creds::REC_RESTORED)
        Serial.println("[WIFI] Interrupted credential write rolled back to the previous pair");
}
// checkWiFiReconnect() (mainAppTask, every WIFI_CHECK_INTERVAL_MS): an entered pair that
// timed out in the dialog is saved if it associates late, but only on THAT SSID. A
// different network coming up never writes it, and it is dropped after ~2 min.
void wifiCredsPersistPendingIfDue() {
    static uint8_t looks = 0;
    if (!wifi_creds_need_save || pending_wifi_ssid.length() == 0) { looks = 0; return; }
    if (WiFi.status() != WL_CONNECTED) return;
    const String on = WiFi.SSID();
    wifi_creds::Pending p;
    p.arm(wifi_creds::Pair(pending_wifi_ssid.c_str(), pending_wifi_pass.c_str()));
    if (!p.due(true, on.c_str())) {
        if (++looks >= 12) { wifi_creds_need_save = false; pending_wifi_ssid = ""; pending_wifi_pass = ""; looks = 0; }
        return;
    }
    looks = 0;
    if (wifiCredsSave(pending_wifi_ssid.c_str(), pending_wifi_pass.c_str())) {
        wifi_creds_need_save = false;
        pending_wifi_ssid = ""; pending_wifi_pass = "";
        Serial.println("[WIFI] Pending credentials persisted after async connect (issue #85)");
    }
}
// ── Wi-Fi power save: never on ──────────────────────────────────────────────
// esp_wifi_get_ps/set_ps go to the C6 over ESP-Hosted (an RPC), so the chip is read in
// a one-shot task every WIFI_PS_CHECK_MS; the Arduino-side value is a local read.
static volatile uint32_t s_ps_fixes = 0;
static volatile bool     s_ps_busy  = false;
static uint32_t          s_ps_last  = 0;
static void wifiPsTask(void*) {
    wifi_ps_type_t ps = WIFI_PS_NONE;
    if (esp_wifi_get_ps(&ps) == ESP_OK && ps != WIFI_PS_NONE) {
        WiFi.setSleep(false);
        esp_wifi_set_ps(WIFI_PS_NONE);
        s_ps_fixes = s_ps_fixes + 1;
    }
    s_ps_busy = false;
    vTaskDelete(NULL);
}
void wifiPowerSaveEnforce() {
    if (WiFi.getSleep() != WIFI_PS_NONE) {          // local copy of the requested mode
        WiFi.setSleep(false);
        s_ps_fixes = s_ps_fixes + 1;
    }
    if (s_ps_busy || ota_in_progress || art_download_in_progress || clock_photo_in_progress) return;
    if (WiFi.status() != WL_CONNECTED) return;
    const uint32_t now = millis();
    if ((uint32_t)(now - s_ps_last) < WIFI_PS_CHECK_MS) return;
    s_ps_last = now;
    s_ps_busy = true;
    if (xTaskCreatePinnedToCore(wifiPsTask, "WiFiPS", 3072, NULL, 1, NULL, 1) != pdPASS) s_ps_busy = false;
}
void wifiPowerSaveLogBoot() {
    wifi_ps_type_t ps = WIFI_PS_MAX_MODEM;
    if (esp_wifi_get_ps(&ps) != ESP_OK) { Serial.println("[WIFI] PS: unreadable"); return; }
    if (ps == WIFI_PS_NONE) { Serial.println("[WIFI] PS: none"); return; }
    WiFi.setSleep(false);
    esp_wifi_set_ps(WIFI_PS_NONE);
    s_ps_fixes = s_ps_fixes + 1;
    Serial.printf("[WIFI] PS: mode %d found, set to none\n", (int)ps);
}
uint32_t wifiPowerSaveFixes() { return s_ps_fixes; }
// ── One-button reconnect ────────────────────────────────────────────────────
// uiWifiReconnect() (LVGL task) validates, claims the gate and starts a one-shot task
// with an internal-SRAM stack. The task never writes NVS and never LVGL; it publishes
// through volatiles and the 250 ms timer paints. The gate is touched on the LVGL task only.
static wifi_creds::ReconnectGate s_gate;
static lv_timer_t* s_rc_timer = nullptr;
static uint32_t    s_rc_start = 0;
static char        s_rc_ssid[wifi_creds::SSID_LEN_MAX + 1];
static char        s_rc_pass[wifi_creds::PSK_MAX + 1];
static char        s_rc_text[112] = "";
static volatile uint8_t  s_rc_state = 0;      // 0 idle, 1 running, 2 finished
static volatile bool     s_rc_ok = false;
static volatile int      s_rc_outcome = wifi_creds::OUT_TIMEOUT;
static volatile int      s_rc_rssi = 0;
static void wifiReconnectTask(void*) {
    const bool wasUp = WiFi.status() == WL_CONNECTED;
    uint32_t t = millis();
    // A running art download owns the radio: let it finish (bounded), never stop it.
    while (wasUp && art_download_in_progress && (uint32_t)(millis() - t) < WIFI_RECONNECT_ART_WAIT_MS)
        vTaskDelay(pdMS_TO_TICKS(100));
    const bool ownFlag = !art_download_in_progress;
    art_download_in_progress = true;                 // holds the art poller off, like wifiFullCycle()
    WiFi.disconnect();
    vTaskDelay(pdMS_TO_TICKS(400));                  // settle
    WiFi.setSleep(false);                            // never Wi-Fi power save
    WiFi.begin(s_rc_ssid, s_rc_pass);                // ALL_CHANNEL scan is sticky from setup()
    bool authFail = false, noSsid = false, retried = false, up = false;
    t = millis();
    while ((uint32_t)(millis() - t) < WIFI_RECONNECT_TIMEOUT_MS && !ota_in_progress) {
        const wl_status_t st = WiFi.status();
        if (st == WL_CONNECTED) { up = true; break; }
        if (st == WL_CONNECT_FAILED) authFail = true;
        else if (st == WL_NO_SSID_AVAIL) noSsid = true;
        // Mesh routers sometimes miss the first scan; one more begin() helps (as wifiBeginSaved).
        if (!retried && (uint32_t)(millis() - t) >= 12000) { retried = true; WiFi.begin(s_rc_ssid, s_rc_pass); }
        vTaskDelay(pdMS_TO_TICKS(250));
    }
    memset(s_rc_pass, 0, sizeof(s_rc_pass));
    if (up) s_rc_rssi = WiFi.RSSI();
    s_rc_outcome = (int)wifi_creds::outcomeFor(up, authFail, noSsid);
    if (ownFlag) art_download_in_progress = false;
    last_art_download_end_ms = millis();             // cool-downs measured from before the outage would fire at once
    last_queue_fetch_time    = millis();
    if (up) sonosSyncRequestRefresh();               // let the Sonos link layer re-resolve the speakers
    netSupervisorNoteManualReconnect();
    s_rc_ok = up;
    __sync_synchronize();
    s_rc_state = 2;
    vTaskDelete(NULL);
}
static bool wifiScreenLive() { return scr_wifi && lbl_wifi_status && lv_obj_is_valid(lbl_wifi_status); }
static void wifiReconnectStatus(const char* text, lv_color_t col) {
    if (!wifiScreenLive()) return;
    lv_label_set_text(lbl_wifi_status, text);
    lv_obj_set_style_text_color(lbl_wifi_status, col, 0);
}
static void wifiReconnectTick(lv_timer_t* t) {
    if (s_rc_state == 1) {
        snprintf(s_rc_text, sizeof(s_rc_text), AMB_IC_REFRESH " Reconnecting to %s ... %us", s_rc_ssid,
                 (unsigned)((uint32_t)(millis() - s_rc_start) / 1000));
        wifiReconnectStatus(s_rc_text, AMB_ACCENT);
        return;
    }
    lv_timer_delete(t);
    s_rc_timer = nullptr;
    wifi_user_op_in_progress = false; wifi_op_since = 0;
    s_gate.end(millis());
    s_rc_state = 0;
    if (s_rc_ok) {
        snprintf(s_rc_text, sizeof(s_rc_text), "Connected to %s  (%s, %d dBm)", s_rc_ssid,
                 WiFi.localIP().toString().c_str(), (int)s_rc_rssi);
    } else {
        snprintf(s_rc_text, sizeof(s_rc_text), "%s - saved network kept",
                 wifi_creds::outcomeText((wifi_creds::Outcome)s_rc_outcome));
    }
    wifiReconnectStatus(s_rc_text, s_rc_ok ? AMB_LIVE : AMB_ACCENT);
    if (spinner_wifi_scan && lv_obj_is_valid(spinner_wifi_scan)) lv_obj_set_hidden(spinner_wifi_scan, true);
    wifiSavedRowRefresh();
}
WifiReconnectStart uiWifiReconnect() {
    const uint32_t now = millis();
    if (ota_in_progress) return WRS_OTA;
    if (s_gate.running && !s_rc_timer && s_rc_state != 1) s_gate.end(now);   // lost timer: heal
    if (wifi_user_op_in_progress && !s_gate.running) return WRS_BUSY;        // a scan or connect
    PrefsStore st;
    wifi_creds::Pair saved;
    if (!wifi_creds::readCurrent(st, saved)) return WRS_NO_CREDS;
    const wifi_creds::GateVerdict v = s_gate.tryStart(now, WIFI_RECONNECT_COOLDOWN_MS);
    if (v == wifi_creds::GATE_BUSY) return WRS_BUSY;
    if (v == wifi_creds::GATE_COOLDOWN) return WRS_COOLDOWN;
    strlcpy(s_rc_ssid, saved.ssid, sizeof(s_rc_ssid));
    strlcpy(s_rc_pass, saved.pass, sizeof(s_rc_pass));
    wifi_creds_need_save = false;                    // the user moved on from the entered pair
    pending_wifi_ssid = ""; pending_wifi_pass = "";
    s_rc_ok = false; s_rc_state = 1; s_rc_start = now;
    wifi_op_since = now | 1; wifi_user_op_in_progress = true;
    if (xTaskCreatePinnedToCore(wifiReconnectTask, "WifiRecon", 6144, NULL, 1, NULL, 1) != pdPASS) {
        wifi_user_op_in_progress = false; wifi_op_since = 0;
        s_rc_state = 0;
        memset(s_rc_pass, 0, sizeof(s_rc_pass));
        s_gate.end(now);
        return WRS_NO_MEM;
    }
    netSupervisorNoteManualReconnect();
    s_rc_timer = lv_timer_create(wifiReconnectTick, 250, nullptr);
    if (spinner_wifi_scan && lv_obj_is_valid(spinner_wifi_scan)) lv_obj_set_hidden(spinner_wifi_scan, false);
    return WRS_STARTED;
}
bool        uiWifiReconnectRunning() { return s_rc_state == 1; }
const char* uiWifiReconnectText()    { return s_rc_text; }
bool        uiWifiReconnectOk()      { return s_rc_ok; }
// ── "Saved:" card ───────────────────────────────────────────────────────────
static lv_obj_t *s_lbl_saved = nullptr, *s_lbl_pw = nullptr, *s_btn_show = nullptr,
                *s_btn_undo = nullptr, *s_btn_forget = nullptr;
static bool      s_show_pw = false;
static uint32_t  s_forget_armed = 0;
#define WIFI_BULLETS "\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2"
static void btnLabel(lv_obj_t* btn, const char* text, lv_color_t col) {
    lv_obj_t* l = btn ? lv_obj_get_child(btn, 0) : nullptr;
    if (!l) return;
    ui_text::setTextIfChanged(l, text);
    lv_obj_set_style_text_color(l, col, 0);
}
void wifiSavedRowRefresh() {
    if (!s_lbl_saved) return;
    PrefsStore st;
    wifi_creds::Pair cur, bak;
    const bool have = wifi_creds::readCurrent(st, cur);
    const bool haveBak = wifi_creds::readBackup(st, bak) && !bak.same(cur);
    char b[96];
    if (!have) {
        ui_text::setTextIfChanged(s_lbl_saved, "No saved network");
        ui_text::setTextIfChanged(s_lbl_pw, "Scan, pick a network and connect once");
    } else {
        const bool up = WiFi.status() == WL_CONNECTED &&
                        (!s_have_sample || strcmp(s_ssid, cur.ssid) == 0);
        snprintf(b, sizeof(b), "Saved: %s, %s", cur.ssid, up ? "connected" : "not connected");
        ui_text::setTextIfChanged(s_lbl_saved, b);
        lv_obj_set_style_text_color(s_lbl_saved, up ? AMB_LIVE : AMB_TEXT, 0);
        if (cur.pass[0] == 0) snprintf(b, sizeof(b), "Open network, no password");
        else snprintf(b, sizeof(b), "Password  %s", s_show_pw ? cur.pass : WIFI_BULLETS);
        ui_text::setTextIfChanged(s_lbl_pw, b);
    }
    btnLabel(s_btn_show, s_show_pw ? "Hide" : "Show", AMB_TEXT2);
    const bool armed = s_forget_armed && (uint32_t)(millis() - s_forget_armed) < RESTART_ARM_MS;
    btnLabel(s_btn_forget, armed ? "Tap to confirm" : "Forget", armed ? AMB_ACCENT : AMB_TEXT2);
    if (s_btn_show)   lv_obj_set_hidden(s_btn_show, !have || cur.pass[0] == 0);
    if (s_btn_forget) lv_obj_set_hidden(s_btn_forget, !have);
    if (s_btn_undo)   lv_obj_set_hidden(s_btn_undo, !haveBak);
    if (haveBak) {
        snprintf(b, sizeof(b), "Use previous: %s", bak.ssid);
        btnLabel(s_btn_undo, b, AMB_TEXT2);
    }
    if (!armed) s_forget_armed = 0;
}
static const char* reconnectRefusal(WifiReconnectStart r) {
    switch (r) {
        case WRS_BUSY:     return "Wi-Fi is busy, try again in a moment";
        case WRS_COOLDOWN: return "Just tried, wait a few seconds";
        case WRS_OTA:      return "An update is running, try after it finishes";
        case WRS_NO_CREDS: return "No saved network. Scan, pick one and connect first";
        default:           return "Not enough memory right now, try again";
    }
}
static void evReconnect(lv_event_t*) {
    const WifiReconnectStart r = uiWifiReconnect();
    if (r != WRS_STARTED) wifiReconnectStatus(reconnectRefusal(r), AMB_ACCENT);
    else wifiSavedRowRefresh();
}
static void evShowPw(lv_event_t*) { s_show_pw = !s_show_pw; wifiSavedRowRefresh(); }
static void evForget(lv_event_t*) {
    if (ota_in_progress || wifi_user_op_in_progress) {
        wifiReconnectStatus(reconnectRefusal(ota_in_progress ? WRS_OTA : WRS_BUSY), AMB_ACCENT);
        return;
    }
    const bool armed = s_forget_armed && (uint32_t)(millis() - s_forget_armed) < RESTART_ARM_MS;
    if (!armed) { s_forget_armed = millis() | 1; wifiSavedRowRefresh(); return; }
    s_forget_armed = 0;
    PrefsStore st;
    wifi_creds::forget(st);                          // the ONLY remover of the saved pair
    wifi_creds_need_save = false; pending_wifi_ssid = ""; pending_wifi_pass = "";
    s_show_pw = false;
    Serial.println("[WIFI] Saved network forgotten by the user");
    wifiReconnectStatus("Network forgotten. This link stays up until the next restart", AMB_TEXT2);
    wifiSavedRowRefresh();
}
static void evUsePrevious(lv_event_t*) {
    if (ota_in_progress || wifi_user_op_in_progress) {
        wifiReconnectStatus(reconnectRefusal(ota_in_progress ? WRS_OTA : WRS_BUSY), AMB_ACCENT);
        return;
    }
    PrefsStore st;
    if (wifi_creds::rollback(st) != wifi_creds::RB_OK) {
        wifiReconnectStatus("Could not restore the previous network", AMB_ACCENT);
        return;
    }
    wifi_creds_need_save = false; pending_wifi_ssid = ""; pending_wifi_pass = "";
    wifiSavedRowRefresh();
    const WifiReconnectStart r = uiWifiReconnect();   // one tap: restore it and join it
    if (r != WRS_STARTED) wifiReconnectStatus("Previous network restored. Tap Reconnect to join it", AMB_LIVE);
}
// Small text button on the saved card.
static lv_obj_t* cardBtn(lv_obj_t* parent, const char* text, int w, lv_event_cb_t cb) {
    lv_obj_t* b = lv_button_create(parent);
    lv_obj_set_size(b, SX(w), SY(28));
    lv_obj_set_style_bg_color(b, AMB_RAISED, 0);
    lv_obj_set_style_radius(b, 8, 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_set_style_pad_all(b, 0, 0);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t* l = lv_label_create(b);
    lv_label_set_text(l, text);
    lv_obj_set_style_text_font(l, &font_text_12, 0);
    lv_obj_set_style_text_color(l, AMB_TEXT2, 0);
    lv_obj_center(l);
    return b;
}
// ============================================================================
// WiFi Screen
// Content area: 584x424 (800 - 216 rail), inner box 376 tall after padding.
// Vertical stack, from the design canvas — a status card, then a captioned
// list, instead of a bare status line above bare rows:
//   [0..40]    title row (+Scan button)
//   [44..98]   status card — the connection line, on a surface
//   [104..156] pw_strip (SSID | password | Connect) — hidden until a row is tapped
//   [110..128] "AVAILABLE" caption — occupies the same band; pw_strip is created
//              AFTER it and is opaque, so the strip covers the caption when shown
//   [164..376] network list (scrollable)
//   Keyboard: 175px tall at the screen's bottom edge. It is created on the
//   screen root after the settings dock, so it draws over the dock while typing;
//   pw_strip at 104..156 stays clear of it.
// ============================================================================
void createWiFiScreen() {
    scr_wifi = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(scr_wifi, AMB_BG, 0);

    lv_obj_t* content = createSettingsSidebar(scr_wifi, 5);
    lv_obj_set_scrollable(content, false);

    // ── Title row ──────────────────────────────────────────────────────────────
    btn_wifi_scan = addScreenHeader(content, "WiFi", AMB_IC_REFRESH " Scan");
    lv_obj_add_event_cb(btn_wifi_scan, ev_wifi_scan, LV_EVENT_CLICKED, NULL);
    // The scan button's label is retargeted while scanning ("Scanning...").
    lbl_scan_text = screenHeaderActionLabel(btn_wifi_scan);

    // ── Status card (y=44) ─────────────────────────────────────────────────────
    // The label itself is unchanged — roughly twenty call sites in ui_handlers.cpp
    // write its text and colour during scan and connect. Only its parent is new,
    // so the card's border stays neutral and the LABEL's colour keeps carrying
    // the state, exactly as it already did.
    lv_obj_t* status_card = lv_obj_create(content);
    lv_obj_set_size(status_card, lv_pct(100), SY(54));
    lv_obj_set_pos(status_card, 0, SY(44));
    lv_obj_set_style_bg_color(status_card, AMB_CARD, 0);
    lv_obj_set_style_radius(status_card, 12, 0);
    lv_obj_set_style_border_width(status_card, 1, 0);
    lv_obj_set_style_border_color(status_card, AMB_BORDER, 0);
    lv_obj_set_style_pad_hor(status_card, SX(16), 0);
    lv_obj_set_style_pad_ver(status_card, 0, 0);
    lv_obj_set_scrollable(status_card, false);
    lv_obj_set_clickable(status_card, false);

    lbl_wifi_status = lv_label_create(status_card);
    lv_label_set_text(lbl_wifi_status, "Tap Scan to find networks");
    lv_obj_set_style_text_color(lbl_wifi_status, AMB_TEXT3, 0);
    lv_obj_set_style_text_font(lbl_wifi_status, &font_icon_16, 0);
    lv_obj_set_width(lbl_wifi_status, lv_pct(100));
    lv_label_set_long_mode(lbl_wifi_status, LV_LABEL_LONG_DOT);
    lv_obj_set_height(lbl_wifi_status, lv_font_get_line_height(&font_icon_16));
    lv_obj_align(lbl_wifi_status, LV_ALIGN_LEFT_MID, 0, 0);

    // Signal strength, right-aligned in the status card (#196). Built here so
    // it exists before the SCREEN_LOADED handler below ever fires.
    {
        lv_obj_t* sig = lv_obj_create(status_card);
        lv_obj_remove_style_all(sig);
        lv_obj_set_size(sig, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
        lv_obj_set_scrollable(sig, false);
        lv_obj_set_flex_flow(sig, LV_FLEX_FLOW_ROW);
        // Cross-axis END sits the bars on a common baseline so the staircase
        // grows upward, which is what makes it read as signal strength.
        lv_obj_set_flex_align(sig, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_END,
                              LV_FLEX_ALIGN_END);
        lv_obj_set_style_pad_column(sig, SX(3), 0);
        lv_obj_align(sig, LV_ALIGN_RIGHT_MID, 0, 0);

        lbl_wifi_rssi = ambLabel(sig, &font_text_12, AMB_TEXT3, "");
        lv_obj_set_style_pad_right(lbl_wifi_rssi, SX(8), 0);

        for (int i = 0; i < WB_BARS; i++) {
            wifi_bars[i] = ambRoundRect(sig, 4, WB_H[i], 2, AMB_BORDER);
            lv_obj_set_style_bg_opa(wifi_bars[i], LV_OPA_40, 0);
        }
        // The label must not be pushed off by a long SSID, and the status text
        // is LONG_DOT at 100% width, so give the bars the foreground.
        lv_obj_move_foreground(sig);
    }

    // ── Saved network card (y=104, h=72) ───────────────────────────────────────
    // What is stored, the one-tap Reconnect, and the only two ways to change it:
    // "Use previous" (the backup slot) and "Forget" (confirm). The password is masked
    // until Show is tapped and is masked again when the screen is left.
    s_lbl_saved = s_lbl_pw = s_btn_show = s_btn_undo = s_btn_forget = nullptr;
    s_show_pw = false; s_forget_armed = 0;
    {
        lv_obj_t* card = lv_obj_create(content);
        lv_obj_set_size(card, lv_pct(100), SY(72));
        lv_obj_set_pos(card, 0, SY(104));
        lv_obj_set_style_bg_color(card, AMB_CARD, 0);
        lv_obj_set_style_radius(card, 12, 0);
        lv_obj_set_style_border_width(card, 1, 0);
        lv_obj_set_style_border_color(card, AMB_BORDER, 0);
        lv_obj_set_style_pad_hor(card, SX(12), 0);
        lv_obj_set_style_pad_ver(card, 0, 0);
        lv_obj_set_scrollable(card, false);
        s_lbl_saved = lv_label_create(card);
        lv_label_set_text(s_lbl_saved, "No saved network");
        lv_obj_set_style_text_font(s_lbl_saved, &font_text_14, 0);
        lv_obj_set_style_text_color(s_lbl_saved, AMB_TEXT, 0);
        lv_obj_set_width(s_lbl_saved, SX(330));
        lv_label_set_long_mode(s_lbl_saved, LV_LABEL_LONG_DOT);
        lv_obj_set_height(s_lbl_saved, lv_font_get_line_height(&font_text_14));
        lv_obj_set_pos(s_lbl_saved, 0, SY(8));
        s_lbl_pw = lv_label_create(card);
        lv_label_set_text(s_lbl_pw, "");
        lv_obj_set_style_text_font(s_lbl_pw, &font_text_12, 0);
        lv_obj_set_style_text_color(s_lbl_pw, AMB_TEXT3, 0);
        lv_obj_set_width(s_lbl_pw, SX(150));
        lv_label_set_long_mode(s_lbl_pw, LV_LABEL_LONG_DOT);
        lv_obj_set_height(s_lbl_pw, lv_font_get_line_height(&font_text_12));
        lv_obj_set_pos(s_lbl_pw, 0, SY(40));
        // Row 2, left to right after the masked password.
        s_btn_show = cardBtn(card, "Show", 52, evShowPw);
        lv_obj_set_pos(s_btn_show, SX(156), SY(33));
        s_btn_undo = cardBtn(card, "Use previous", 100, evUsePrevious);
        lv_obj_set_pos(s_btn_undo, SX(212), SY(33));
        lv_obj_set_hidden(s_btn_undo, true);
        s_btn_forget = cardBtn(card, "Forget", 76, evForget);
        lv_obj_set_pos(s_btn_forget, SX(316), SY(33));
        // The prominent one: Reconnect, right-hand side, full height of the card.
        lv_obj_t* rc = lv_button_create(card);
        lv_obj_set_size(rc, SX(124), SY(52));
        lv_obj_align(rc, LV_ALIGN_RIGHT_MID, 0, 0);
        lv_obj_set_style_bg_color(rc, AMB_ACCENT, 0);
        lv_obj_set_style_radius(rc, 12, 0);
        lv_obj_set_style_shadow_width(rc, 0, 0);
        lv_obj_add_event_cb(rc, evReconnect, LV_EVENT_CLICKED, NULL);
        lv_obj_t* rl = lv_label_create(rc);
        lv_label_set_text(rl, AMB_IC_REFRESH " Reconnect");
        lv_obj_set_style_text_font(rl, &font_icon_16, 0);
        lv_obj_set_style_text_color(rl, AMB_ON_ACCENT, 0);
        lv_obj_center(rl);
        lv_obj_add_event_cb(scr_wifi, [](lv_event_t*) {
            s_lbl_saved = s_lbl_pw = s_btn_show = s_btn_undo = s_btn_forget = nullptr;
        }, LV_EVENT_DELETE, NULL);
        wifiSavedRowRefresh();
    }
    // ── "AVAILABLE" caption ────────────────────────────────────────────────────
    // Created BEFORE pw_strip on purpose: the strip shares this band and is
    // opaque, so it covers the caption while a password is being entered.
    lv_obj_t* cap_available = lv_label_create(content);
    lv_label_set_text(cap_available, "AVAILABLE");
    lv_obj_set_style_text_font(cap_available, &font_text_12, 0);
    lv_obj_set_style_text_color(cap_available, AMB_TEXT3, 0);
    lv_obj_set_style_text_letter_space(cap_available, 3, 0);
    lv_obj_set_pos(cap_available, 0, SY(188));

    lv_obj_t* cap_rule = lv_obj_create(content);
    lv_obj_set_size(cap_rule, SX(24), SY(2));
    lv_obj_set_pos(cap_rule, 0, SY(208));
    lv_obj_set_style_bg_color(cap_rule, AMB_ACCENT, 0);
    lv_obj_set_style_bg_opa(cap_rule, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(cap_rule, 0, 0);
    lv_obj_set_style_radius(cap_rule, 1, 0);
    lv_obj_set_scrollable(cap_rule, false);
    lv_obj_set_clickable(cap_rule, false);

    // ── Password strip (y=104, h=52) — ABOVE the list, hidden until tap ────────
    // Layout across a 516px inner box: [×](30) [SSID](140) gap [password](198) gap
// [Connect](120). Re-derive these if SB_RAIL_W or SETTINGS_CONTENT_PAD changes —
// the previous numbers were inherited from a 620px content area and overlapped.
    pw_strip = lv_obj_create(content);
    lv_obj_set_size(pw_strip, lv_pct(100), SY(52));
    lv_obj_set_pos(pw_strip, 0, SY(182));
    lv_obj_set_style_bg_color(pw_strip, AMB_CARD, 0);
    lv_obj_set_style_border_width(pw_strip, 0, 0);
    lv_obj_set_style_radius(pw_strip, 10, 0);
    lv_obj_set_style_pad_hor(pw_strip, SX(10), 0);
    lv_obj_set_style_pad_ver(pw_strip, 0, 0);
    lv_obj_set_scrollable(pw_strip, false);
    lv_obj_set_hidden(pw_strip, true);

    // Cancel (×) button — far left
    lv_obj_t* btn_cancel = lv_button_create(pw_strip);
    lv_obj_set_size(btn_cancel, SMIN(32), SMIN(32));
    lv_obj_align(btn_cancel, LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_set_style_bg_color(btn_cancel, AMB_RAISED, 0);
    lv_obj_set_style_radius(btn_cancel, 16, 0);
    lv_obj_set_style_shadow_width(btn_cancel, 0, 0);
    lv_obj_add_event_cb(btn_cancel, [](lv_event_t* e) {
        lv_obj_set_hidden(pw_strip, true);
        lv_obj_set_hidden(kb, true);
        lv_textarea_set_text(ta_password, "");
    }, LV_EVENT_CLICKED, NULL);
    lv_obj_t* lbl_x = lv_label_create(btn_cancel);
    lv_label_set_text(lbl_x, AMB_IC_X);
    lv_obj_set_style_text_color(lbl_x, AMB_TEXT3, 0);
    lv_obj_set_style_text_font(lbl_x, &font_icon_16, 0);
    lv_obj_center(lbl_x);

    // SSID name
    lbl_pw_ssid = lv_label_create(pw_strip);
    lv_label_set_text(lbl_pw_ssid, "");
    lv_obj_set_style_text_font(lbl_pw_ssid, &font_text_14, 0);
    lv_obj_set_style_text_color(lbl_pw_ssid, AMB_TEXT, 0);
    lv_obj_set_width(lbl_pw_ssid, SX(138));
    lv_label_set_long_mode(lbl_pw_ssid, LV_LABEL_LONG_DOT);
    lv_obj_set_height(lbl_pw_ssid, lv_font_get_line_height(&font_text_14));
    lv_obj_align(lbl_pw_ssid, LV_ALIGN_LEFT_MID, SX(42), 0);

    // Password textarea
    //
    // 198 wide, not 255. The strip's inner box is 516 design px: screen 800, less
    // the 216 sidebar rail, less 2x24 content padding, less 2x10 strip padding.
    // The field starts at 190 and Connect is 120 wide pinned right, so it owns
    // 396..516 — a 255-wide field reached 445 and ran 49px UNDER the button.
    //
    // That was not just cosmetic. Connect is created after the textarea, so LVGL
    // gives it the overlapping band: a tap on the right-hand end of the password
    // field fired Connect instead of focusing the field, and the user got
    // "Authentication failed" with a password they had not finished typing. On
    // the first screen a new owner has to complete.
    //
    // The header comment above still described a 620-wide content area from
    // before the rail widened to 216 and SETTINGS_CONTENT_PAD was introduced;
    // its budget (30+140+255+120 = 545) never fitted 516.
    ta_password = lv_textarea_create(pw_strip);
    lv_obj_set_size(ta_password, SX(198), SY(38));
    lv_obj_align(ta_password, LV_ALIGN_LEFT_MID, SX(190), 0);
    lv_textarea_set_password_mode(ta_password, true);
    lv_textarea_set_one_line(ta_password, true);
    lv_textarea_set_placeholder_text(ta_password, "Password");
    lv_obj_set_style_bg_color(ta_password, AMB_RAISED, 0);
    lv_obj_set_style_text_color(ta_password, AMB_TEXT, 0);
    lv_obj_set_style_border_color(ta_password, AMB_RAISED, 0);
    lv_obj_set_style_radius(ta_password, 8, 0);
    lv_obj_add_event_cb(ta_password, [](lv_event_t* e) {
        if (lv_event_get_code(e) == LV_EVENT_FOCUSED) lv_obj_set_hidden(kb, false);
    }, LV_EVENT_ALL, NULL);

    // Connect button — far right
    btn_wifi_connect = lv_button_create(pw_strip);
    lv_obj_set_size(btn_wifi_connect, SX(120), SY(38));
    lv_obj_align(btn_wifi_connect, LV_ALIGN_RIGHT_MID, 0, 0);
    lv_obj_set_style_bg_color(btn_wifi_connect, AMB_ACCENT, 0);
    lv_obj_set_style_radius(btn_wifi_connect, 10, 0);
    lv_obj_set_style_shadow_width(btn_wifi_connect, 0, 0);
    lv_obj_add_event_cb(btn_wifi_connect, ev_wifi_connect, LV_EVENT_CLICKED, NULL);
    lv_obj_t* cl = lv_label_create(btn_wifi_connect);
    lv_label_set_text(cl, AMB_SC_CHECK " Connect");
    lv_obj_set_style_text_color(cl, AMB_ON_ACCENT, 0);
    lv_obj_set_style_text_font(cl, &font_icon_16, 0);
    lv_obj_center(cl);

    // ── Network list (y=164) — always BELOW the strip, never overlaps ──────────
    // SETTINGS_LIST_H() reaches the bottom of the inner box exactly, so the last
    // network is never clipped. It follows the content area's height, which
    // shrank when the now-playing dock was added, without being edited here.
    // Plain object + flex column, not lv_list_create(): lv_list is deprecated
    // in LVGL 9.6. It was never more than this - lv_list_class is lv_obj_class
    // with no constructor and only a different default size, which the
    // set_size() below overrides anyway, plus the flex flow set here.
    list_wifi = lv_obj_create(content);
    lv_obj_set_flex_flow(list_wifi, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_size(list_wifi, lv_pct(100), SETTINGS_LIST_H(240));
    lv_obj_set_pos(list_wifi, 0, SY(240));
    lv_obj_set_style_bg_color(list_wifi, AMB_BG, 0);
    lv_obj_set_style_border_width(list_wifi, 0, 0);
    lv_obj_set_style_radius(list_wifi, 0, 0);
    lv_obj_set_style_pad_all(list_wifi, 0, 0);
    lv_obj_set_style_pad_row(list_wifi, SY(5), 0);

    // ── Scan spinner (centered in list area, hidden by default) ───────────────
    spinner_wifi_scan = lv_spinner_create(content);
    lv_obj_set_size(spinner_wifi_scan, SMIN(80), SMIN(80));
    lv_obj_align(spinner_wifi_scan, LV_ALIGN_CENTER, 0, SY(110));  // centre of list area
    lv_obj_set_style_arc_color(spinner_wifi_scan, AMB_ACCENT, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(spinner_wifi_scan, AMB_BORDER, LV_PART_MAIN);
    lv_obj_set_style_arc_width(spinner_wifi_scan, 8, LV_PART_INDICATOR);
    lv_obj_set_style_arc_width(spinner_wifi_scan, 8, LV_PART_MAIN);
    lv_obj_set_style_arc_rounded(spinner_wifi_scan, true, LV_PART_INDICATOR);
    lv_obj_move_foreground(spinner_wifi_scan);
    lv_obj_set_hidden(spinner_wifi_scan, true);

    // ── Keyboard (on screen root, not content — 175px from bottom) ────────────
    kb = lv_keyboard_create(scr_wifi);
    lv_keyboard_set_textarea(kb, ta_password);
    lv_keyboard_set_mode(kb, LV_KEYBOARD_MODE_TEXT_LOWER);
    lv_obj_set_size(kb, SX(615), SY(175));
    lv_obj_align(kb, LV_ALIGN_BOTTOM_MID, SX(90), SY(-5));
    lv_obj_set_hidden(kb, true);
    lv_obj_set_style_bg_color(kb, AMB_CARD, 0);
    lv_obj_set_style_pad_all(kb, SMIN(5), 0);
    lv_obj_set_style_radius(kb, 10, 0);
    lv_obj_set_style_bg_color(kb, AMB_RAISED, LV_PART_ITEMS);
    lv_obj_set_style_text_color(kb, AMB_TEXT, LV_PART_ITEMS);
    lv_obj_set_style_radius(kb, 6, LV_PART_ITEMS);
    lv_obj_add_event_cb(kb, [](lv_event_t* e) {
        if (lv_event_get_code(e) == LV_EVENT_READY) lv_obj_set_hidden(kb, true);
    }, LV_EVENT_ALL, NULL);

    // ── Show connection status every time screen opens ─────────────────────────
    // The signal refresh lives and dies with the screen (#196): dious38 asked
    // for ~5s "only while the screen is open", and that is also the correct
    // scope - a timer left running would poll the radio from every other
    // screen for a widget nobody can see. UNLOADED deletes it, and the null
    // guard makes a double-unload harmless.
    lv_obj_add_event_cb(scr_wifi, [](lv_event_t* e) {
        if (lv_event_get_code(e) != LV_EVENT_SCREEN_UNLOADED) return;
        if (wifi_rssi_timer) { lv_timer_delete(wifi_rssi_timer); wifi_rssi_timer = nullptr; }
        s_show_pw = false; s_forget_armed = 0;   // the password does not stay on screen
        wifiSavedRowRefresh();
    }, LV_EVENT_ALL, NULL);

    lv_obj_add_event_cb(scr_wifi, [](lv_event_t* e) {
        if (lv_event_get_code(e) != LV_EVENT_SCREEN_LOADED) return;

        // No RPC here (see wifiSampleTask). Paint the last sample at once, and
        // let the timer start a fresh one on its first tick (s_last_start is
        // backdated 5 s so it is due at once) and rewrite the status line when
        // it lands.
        const bool up = (WiFi.status() == WL_CONNECTED);
        s_status_pending = up;
        s_last_start = millis() - 5000;
        wifiSavedRowRefresh();
        if (!wifi_rssi_timer) wifi_rssi_timer = lv_timer_create(wifiRssiTick, 500, nullptr);

        if (up) {
            if (s_have_sample) {
                wifiBarsUpdate(s_rssi, true);
                wifiStatusConnected();
            } else {
                wifiBarsUpdate(0, false);
                lv_label_set_text(lbl_wifi_status, AMB_IC_WIFI " Connected");
                lv_obj_set_style_text_color(lbl_wifi_status, AMB_LIVE, 0);
            }
        } else {
            wifiBarsUpdate(0, false);
            lv_label_set_text(lbl_wifi_status, "Not connected - tap Scan to find networks");
            lv_obj_set_style_text_color(lbl_wifi_status, AMB_TEXT3, 0);
        }
    }, LV_EVENT_ALL, NULL);
}
