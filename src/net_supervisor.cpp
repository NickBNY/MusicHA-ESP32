/**
 * Connectivity supervisor. See include/net_supervisor.h; the decision logic is
 * include/net_supervisor_logic.h (host-tested in test/test_net_supervisor).
 */
#include "net_supervisor.h"
#include "net_supervisor_logic.h"
#include "ui_common.h"
#include "config.h"
#include "reboot_log.h"
#include "display_driver.h"
#include "sonos_sync.h"
#include "sonos_sync_logic.h"
#include "favorites.h"
#include "lyrics.h"
#include <WiFi.h>
#include <esp_attr.h>
#include <esp_system.h>
#include <esp_heap_caps.h>
#include <lwip/ip_addr.h>
#include "ping/ping_sock.h"
using namespace netsup;
// ── Restart loop guard, kept in RTC memory ─────────────────────────────────
// RTC_NOINIT survives esp_restart(), a panic and a watchdog reset, and costs no
// flash write (so it works from any stack). Power-on leaves it with random
// contents, which the checksum rejects and the power-on test discards.
struct RtcGuard { uint32_t magic, count, ageS, check; };
static const uint32_t RTC_GUARD_MAGIC = 0x53555047u;   // "SUPG"
static RTC_NOINIT_ATTR RtcGuard s_rtc;
static uint32_t rtcCheck(const RtcGuard& g) {
    const uint32_t w[3] = { g.magic, g.count, g.ageS };
    uint32_t h = 2166136261u;
    for (int i = 0; i < 3; i++)
        for (int b = 0; b < 4; b++) { h ^= (w[i] >> (8 * b)) & 0xFFu; h *= 16777619u; }
    return h;
}
static void rtcStore(const RestartGuard& g) {
    s_rtc.magic = RTC_GUARD_MAGIC; s_rtc.count = g.count; s_rtc.ageS = g.ageS;
    s_rtc.check = rtcCheck(s_rtc);
}
// ── State (mainAppTask only, except where noted) ───────────────────────────
static const Cfg kCfg = {
    SUP_GRACE_MS, SUP_SILENT_MS, SUP_POLL_BEAT_MS, SUP_ART_BEAT_MS, SUP_MUTEX_STUCK_MS,
    SUP_REBOOT_AFTER_MS, SUP_REBOOT_AFTER_MUTEX_MS, MEM_REBOOT_IDLE_MS,
    SUP_COOL_LATCH_MS, SUP_COOL_RECONNECT_MS, SUP_COOL_CYCLE_MS, SUP_COOL_RESOLVE_MS,
    SUP_COOL_RESTART_MS,
};
static Ladder       s_ladder = {};
static RestartGuard s_guard  = {};
static uint32_t     s_last_eval_ms = 0;
static uint32_t     s_actions = 0;
static Rung         s_last_rung = R_NONE;
static Cause        s_last_cause = CS_OK;
static bool         s_banner = false;        // the previous run ended with our restart
static Status       s_status = ST_OK;
static const char* volatile s_status_text = "Network: OK";   // read by the settings screen
// network_mutex stuck detector: the holder is non-null and no request has ended
// (last_network_end_ms unchanged) across samples.
static uint32_t s_stuck_since = 0;
static uint32_t s_prev_net_end = 0;
// One-shot flags we watch for being held past their own timeout.
static uint32_t s_art_since = 0, s_photo_since = 0, s_lyrics_since = 0;
#define SUP_LYRICS_MAX_HOLD_MS 60000UL
static const uint32_t LATCH_ART = 1, LATCH_PHOTO = 2, LATCH_LYRICS = 4;
// Wi-Fi never connected: restart after a grace period (wifiBootDecide).
static bool     s_have_creds = false;        // saved credentials exist (never restart without)
static uint32_t s_wifi_down_since = 0;       // stamp() of when Wi-Fi went down, 0 = up
static uint32_t s_wifi_last_look = 0;
static uint32_t s_wifi_eligible_since = 0;   // countdown start, 0 = not counting
static volatile uint32_t s_wifi_restart_secs = 0;   // read by mainAppTask for the on-screen notice
// DMA trend: three consecutive falling samples near the floor.
static uint32_t s_dma_prev[3] = {0, 0, 0};
// ── Gateway probe (one-shot task) ──────────────────────────────────────────
// Written by the NetProbe task, read by the tick. Plain words, one writer each.
static volatile bool     s_probe_running = false;
static volatile uint32_t s_probe_result  = GW_UNKNOWN;   // Gateway
static volatile uint32_t s_probe_at      = 0;            // stamp() of the last start
static volatile bool     s_ping_done     = false;
static volatile uint32_t s_ping_replies  = 0;
static void onPingSuccess(esp_ping_handle_t, void*) { s_ping_replies = s_ping_replies + 1; }
static void onPingEnd(esp_ping_handle_t, void*)     { s_ping_done = true; }
// Two echoes to the router. The API creates its own session task; this one
// waits for it, reads the count and tears it down, so the guard resets however
// the ping went.
static void netProbeTask(void*) {
    Gateway result = GW_UNKNOWN;
    const IPAddress gw = WiFi.gatewayIP();
    if (gw != IPAddress(0, 0, 0, 0)) {
        esp_ping_config_t cfg = ESP_PING_DEFAULT_CONFIG();
        IP_ADDR4(&cfg.target_addr, gw[0], gw[1], gw[2], gw[3]);
        cfg.count = 2;
        cfg.interval_ms = 400;
        cfg.timeout_ms = 1000;
        cfg.data_size = 32;
        esp_ping_callbacks_t cbs = {};
        cbs.on_ping_success = onPingSuccess;
        cbs.on_ping_end = onPingEnd;
        s_ping_done = false;
        s_ping_replies = 0;
        esp_ping_handle_t h = nullptr;
        if (esp_ping_new_session(&cfg, &cbs, &h) == ESP_OK && h) {
            if (esp_ping_start(h) == ESP_OK) {
                const uint32_t t0 = millis();
                while (!s_ping_done && !sonos_sync::elapsed(millis(), t0, 5000)) vTaskDelay(pdMS_TO_TICKS(50));
                if (s_ping_done) result = s_ping_replies > 0 ? GW_OK : GW_FAIL;
            }
            esp_ping_stop(h);
            esp_ping_delete_session(h);
        }
    }
    s_probe_result = result;
    __sync_synchronize();
    s_probe_running = false;
    vTaskDelete(NULL);
}
// ── Helpers ────────────────────────────────────────────────────────────────
// Age of a millis()|1 stamp. The stamp can be 1 ms ahead of `now`, which a plain
// subtraction would read as 49 days, so a negative difference is 0.
static uint32_t ageOf(uint32_t now, uint32_t stampMs) {
    if (stampMs == 0) return 0;
    const int32_t d = (int32_t)(now - stampMs);
    return d < 0 ? 0 : (uint32_t)d;
}
// True once the flag has been seen held for longer than maxMs.
static bool trackHold(uint32_t now, bool held, uint32_t& since, uint32_t maxMs) {
    if (!held) { since = 0; return false; }
    if (since == 0) { since = stamp(now); return false; }
    return guardExpired(now, since, maxMs);
}
static const char* rungName(Rung r) {
    switch (r) {
        case R_CLEAR_LATCHES:       return "clear latches";
        case R_WIFI_RECONNECT:      return "wifi reconnect";
        case R_WIFI_CYCLE:          return "wifi cycle";
        case R_RESOLVE_SPEAKERS:    return "resolve speakers";
        case R_RESTART_SONOS_TASKS: return "restart sonos tasks";
        case R_REBOOT:              return "reboot";
        default:                    return "none";
    }
}
static Signals readSignals(uint32_t now) {
    Signals s = {};
    s.wifiUp = WiFi.status() == WL_CONNECTED;
    const int rssi = s.wifiUp ? WiFi.RSSI() : 0;
    s.rssiSane = rssi >= 0 || (rssi >= -95 && rssi <= -1);
    s.otaBusy = ota_in_progress;
    s.speakerSelected = sonos.getCurrentDevice() != nullptr;
    s.tasksRunning = sonos.tasksRunning();
    // Never written yet: count from boot, so a speaker that never answers is found.
    s.sonosSilentMs = last_soap_ok_ms ? ageOf(now, last_soap_ok_ms) : now;
    s.pollBeatAgeMs = ageOf(now, poll_heartbeat_ms);
    s.artBeatAgeMs  = ageOf(now, art_heartbeat_ms);
    s.artExpected   = albumArtTaskHandle != NULL && !ota_in_progress;
    s.topologyAgeMs = last_topology_ok_ms ? ageOf(now, last_topology_ok_ms) : now;
    s.uptimeS = now / 1000u;
    s.speakerLink = sonosLinkState();
    s.untouchedMs = sonos_sync::untouchedMs(now, last_touch_time);
    // network_mutex: held, and no request has ended since the last look.
    const bool held = network_mutex && xSemaphoreGetMutexHolder(network_mutex) != NULL;
    if (!held) {
        s_stuck_since = 0;
    } else if (last_network_end_ms != s_prev_net_end || s_stuck_since == 0) {
        s_stuck_since = stamp(now);
    }
    s_prev_net_end = last_network_end_ms;
    s.netMutexStuckMs = (held && s_stuck_since) ? ageOf(now, s_stuck_since) : 0;
    // One-shot flags held longer than their own timeout.
    uint32_t mask = 0;
    if (trackHold(now, art_download_in_progress, s_art_since, ART_FLAG_MAX_HOLD_MS)) mask |= LATCH_ART;
    if (trackHold(now, clock_photo_in_progress, s_photo_since, CLOCK_PHOTO_FLAG_MAX_HOLD_MS)) mask |= LATCH_PHOTO;
    if (trackHold(now, lyrics_fetching, s_lyrics_since, SUP_LYRICS_MAX_HOLD_MS)) mask |= LATCH_LYRICS;
    s.latchedMask = mask;
    // DMA trend, diagnostic only.
    s.dmaFree = heap_caps_get_free_size(MALLOC_CAP_DMA);
    s_dma_prev[0] = s_dma_prev[1]; s_dma_prev[1] = s_dma_prev[2]; s_dma_prev[2] = (uint32_t)s.dmaFree;
    s.dmaFalling = s_dma_prev[0] > s_dma_prev[1] && s_dma_prev[1] > s_dma_prev[2] &&
                   s_dma_prev[2] < ART_MIN_DMA_PRE_BURST + 16000;
    // Gateway: a probe result means nothing once the speaker answers again.
    if (s.sonosSilentMs < SUP_PROBE_SILENT_MS) s_probe_result = GW_UNKNOWN;
    s.gateway = s.wifiUp ? (Gateway)s_probe_result : GW_UNKNOWN;
    return s;
}
// One probe per SUP_PROBE_GAP_MS, only when the radio is quiet: the echo must
// not become a concurrent conversation next to an art or photo transfer.
static void maybeProbe(uint32_t now, const Signals& s) {
    if (s_probe_running || !s.wifiUp || s.otaBusy) return;
    if (s.sonosSilentMs < SUP_PROBE_SILENT_MS) return;
    if (s_probe_at != 0 && !sonos_sync::elapsed(now, s_probe_at, SUP_PROBE_GAP_MS)) return;
    if (network_mutex && xSemaphoreGetMutexHolder(network_mutex) != NULL) return;
    if (art_download_in_progress || clock_photo_in_progress) return;
    s_probe_at = stamp(now);
    s_probe_running = true;
    if (xTaskCreatePinnedToCore(netProbeTask, "NetProbe", 8192, NULL, 1, NULL, 1) != pdPASS) {
        s_probe_running = false;   // no block for the stack: try again after the gap
        s_probe_result = GW_UNKNOWN;
    }
}
static void updateStatus(Cause cause, const Signals& s) {
    // The banner ends at the first healthy look after 5 minutes of uptime.
    if (s_banner && cause == CS_OK && s.uptimeS >= 300) s_banner = false;
    const Status st = statusFor(cause, s_banner, limitReached(s_guard, s.uptimeS));
    if (st != s_status) {
        DMA_LOG("[SUP] status %s\n", statusText(st));
        s_status = st;
        s_status_text = statusText(st);
    }
}
// ── Actions (mainAppTask) ──────────────────────────────────────────────────
static void actClearLatches(uint32_t now, uint32_t mask) {
    sonosSyncGuardsHeal(now);
    favoritesGuardsHeal(now);
    uiHandlersGuardsHeal(now);
    deferredDiscoveryGuardsHeal(now);
    // The art task is alive but its flag has been held past the ceiling or its
    // loop has stopped passing the top.
    if ((mask & LATCH_ART) || (albumArtTaskHandle != NULL && art_download_in_progress &&
        ageOf(now, art_heartbeat_ms) >= SUP_ART_BEAT_MS)) art_download_in_progress = false;
    if (mask & LATCH_LYRICS) lyrics_fetching = false;
    // The clock photo flag is left to the polling task's own watchdog: clearing it
    // mid-download would let a second transfer start.
}
static void actReboot(uint32_t now) {
    if (ota_in_progress) return;
    recordRestart(s_guard, now / 1000u);
    rtcStore(s_guard);
    rebootNoteCause(reboot_log::CAUSE_SUPERVISOR);
    Serial.println("[SUP] Restarting: the network did not recover");
    sonos.suspendTasks();                 // same quiesce as Settings > Restart
    display_set_brightness(0);
    vTaskDelay(pdMS_TO_TICKS(150));
    ESP.restart();
}
// Same quiesce as actReboot, with its own cause and no uptime floor (see wifiBootDecide).
static void actWifiRestart(uint32_t now) {
    if (ota_in_progress) return;
    recordRestart(s_guard, now / 1000u);
    rtcStore(s_guard);
    rebootNoteCause(reboot_log::CAUSE_WIFI_NO_CONNECT);
    Serial.println("[SUP] Restarting: Wi-Fi did not connect");
    sonos.suspendTasks();
    display_set_brightness(0);   // no blue flash while the panel resets
    vTaskDelay(pdMS_TO_TICKS(150));
    ESP.restart();
}
// Once a second while Wi-Fi is down. Nothing here touches LVGL; mainAppTask reads
// netSupervisorWifiRestartSecs() and draws the notice.
static void wifiBootTick(uint32_t now) {
    if (s_wifi_last_look != 0 && !sonos_sync::elapsed(now, s_wifi_last_look, 1000)) return;
    s_wifi_last_look = stamp(now);
    if (WiFi.status() == WL_CONNECTED) {
        s_wifi_down_since = 0;
        s_wifi_eligible_since = 0;
        s_wifi_restart_secs = 0;
        if (!wifi_creds_need_save) s_have_creds = true;   // connected and persisted
        return;
    }
    if (s_wifi_down_since == 0) s_wifi_down_since = stamp(now);
    const uint32_t uptimeS = now / 1000u;
    const WifiBootDecision d = wifiBootDecide(
        s_wifi_eligible_since, now, s_have_creds, false, ota_in_progress, wifi_user_op_in_progress,
        ageOf(now, s_wifi_down_since), sonos_sync::untouchedMs(now, last_touch_time),
        MEM_REBOOT_IDLE_MS, s_guard, uptimeS);
    s_wifi_restart_secs = (d.action == WB_COUNTDOWN) ? d.secondsLeft : 0;
    if (d.action == WB_RESTART) actWifiRestart(now);
}
// Returns false when the rung was skipped and must not count as tried.
static bool act(Rung r, uint32_t now, const Signals& s) {
    s_actions++;
    s_last_rung = r;
    DMA_LOG("[SUP] %s (silent %lus, wifi %d, gw %d)\n", rungName(r),
            (unsigned long)(s.sonosSilentMs / 1000UL), (int)s.wifiUp, (int)s.gateway);
    switch (r) {
        case R_CLEAR_LATCHES:    actClearLatches(now, s.latchedMask); break;
        case R_WIFI_RECONNECT:   wifiSoftReconnect(); break;
        case R_WIFI_CYCLE:       wifiFullCycle(); break;
        case R_RESOLVE_SPEAKERS: sonosSyncRequestUrgentRefresh(); break;
        case R_RESTART_SONOS_TASKS:
            // Deleting a task that holds network_mutex would strand it for good.
            if (network_mutex && xSemaphoreGetMutexHolder(network_mutex) != NULL) return false;
            // No force-delete: a task that takes the mutex after the check above
            // would otherwise die holding it. A survivor is left running.
            if (!sonos.suspendTasks(false)) { sonos.resumeTasks(); return false; }
            sonos.resumeTasks();
            break;
        case R_REBOOT:           actReboot(now); break;
        default: break;
    }
    return true;
}
// ── Public API ─────────────────────────────────────────────────────────────
void netSupervisorBegin() {
    const bool powerOn = esp_reset_reason() == ESP_RST_POWERON;
    if (powerOn || s_rtc.magic != RTC_GUARD_MAGIC || s_rtc.check != rtcCheck(s_rtc)) {
        s_guard = RestartGuard{};
        rtcStore(s_guard);
    } else {
        s_guard.count = s_rtc.count;
        s_guard.ageS  = s_rtc.ageS;
    }
    const reboot_log::Entry* last = reboot_log::at(rebootLogHistory(), 0);
    s_banner = last && last->reason == reboot_log::RST_SW &&
               (last->cause == reboot_log::CAUSE_SUPERVISOR ||
                last->cause == reboot_log::CAUSE_WIFI_NO_CONNECT);
    s_status = statusFor(CS_OK, s_banner, false);
    s_status_text = statusText(s_status);
    s_last_eval_ms = millis();
    s_have_creds = wifiPrefs.getString(NVS_KEY_SSID, DEFAULT_WIFI_SSID).length() > 0;
    // Not connected at boot: the clock for the grace period starts at boot (1 ms).
    s_wifi_down_since = (WiFi.status() == WL_CONNECTED) ? 0 : 1;
}
// Set by the one-button Wi-Fi reconnect (any task), consumed by the tick.
static volatile bool s_manual_note = false;
void netSupervisorNoteManualReconnect() { s_manual_note = true; }
void netSupervisorTick() {
    const uint32_t now = millis();
    if (s_manual_note) {
        s_manual_note = false;
        // The user is repairing it: end this unhealthy spell, hold the Wi-Fi rungs
        // for their own cool-down and give the no-Wi-Fi restart a fresh grace.
        s_ladder.unhealthySince = 0;
        s_ladder.triedMask = 0;
        s_ladder.lastRung = R_NONE;
        s_ladder.lastAt[R_WIFI_RECONNECT] = stamp(now);
        s_ladder.lastAt[R_WIFI_CYCLE] = stamp(now);
        s_wifi_down_since = (WiFi.status() == WL_CONNECTED) ? 0 : stamp(now);
        s_wifi_eligible_since = 0;
    }
    wifiPowerSaveEnforce();   // Wi-Fi sleep is never wanted: cheap local check
    wifiBootTick(now);
    if (!sonos_sync::elapsed(now, s_last_eval_ms, SUP_EVAL_MS)) return;
    s_last_eval_ms = now;
    const Signals s = readSignals(now);
    const Cause cause = classify(s, kCfg);
    if (cause != s_last_cause) {
        DMA_LOG("[SUP] cause %d -> %d\n", (int)s_last_cause, (int)cause);
        s_last_cause = cause;
    }
    updateStatus(cause, s);
    maybeProbe(now, s);
    const Rung r = next(s_ladder, now, s, kCfg, s_guard);
    if (r != R_NONE && !act(r, now, s)) {
        // Skipped: keep the rung available (its cool-down still applies) and do
        // not hold the other rungs behind it.
        s_ladder.triedMask &= (uint8_t)~(1u << r);
        s_ladder.lastRung = R_NONE;
    }
}
const char* netSupervisorStatus()     { return s_status_text; }
bool netSupervisorSpeakerSilent()     { return s_last_cause == CS_SPEAKER_SILENT; }
uint32_t    netSupervisorActions()    { return s_actions; }
uint32_t    netSupervisorRestarts()   { return windowOpen(s_guard, millis() / 1000u) ? s_guard.count : 0; }
uint32_t    netSupervisorWifiRestartSecs() { return s_wifi_restart_secs; }
const char* netSupervisorLastAction() { return rungName(s_last_rung); }
