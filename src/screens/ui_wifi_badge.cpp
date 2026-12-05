/**
 * Wi-Fi badge for the Amber player: four signal bars at the top right and a
 * "No Wi-Fi" caption with a slash when the link is down (design.md section B).
 *
 * WiFi.RSSI() is an RPC to the C6 over esp-hosted SDIO, so it never runs on the
 * LVGL task. A one-shot task samples it every 5 s and publishes through volatiles;
 * the 500 ms LVGL timer reads WiFi.status() (a member read) and those volatiles
 * only. The sampler is NOT shared with net_supervisor, which owns its own RSSI poll.
 *
 * The badge is not clickable: the gear chip's extended hit area reaches up into
 * this strip, and a tap there must still reach the gear.
 */
#include "ui_common.h"
#include "ui_idle.h"
#include "ui_fonts.h"
#include "amber.h"
#include "sonos_sync.h"
#include "wifi_badge_logic.h"
#include <WiFi.h>

#define WBG_BARS        4
#define WBG_SAMPLE_MS   5000
#define WBG_HEAL_MS     15000      // a sampler running longer than this is presumed stuck

static lv_obj_t*   wbg_box     = nullptr;
static lv_obj_t*   wbg_bar[WBG_BARS];
static lv_obj_t*   wbg_cap     = nullptr;
static lv_obj_t*   wbg_slash   = nullptr;
static lv_timer_t* wbg_timer   = nullptr;
static lv_point_precise_t wbg_pts[2];
static int         wbg_shown   = -2;       // litBars() last painted; -2 = nothing yet

// Sampler hand-off. s_busy_since is millis() | 1 while a task runs, 0 when idle.
static volatile bool     s_busy       = false;
static volatile uint32_t s_busy_since = 0;
static volatile bool     s_ready      = false;   // s_rssi holds a new sample
static volatile int8_t   s_rssi       = 0;
static bool              s_have       = false;   // LVGL task only
static uint32_t          s_last_start = 0;       // LVGL task only

static void wbgSampleTask(void*) {
    const int8_t r = WiFi.RSSI();
    s_rssi = r;
    __sync_synchronize();                // publish the sample before the flag
    s_ready = true;
    s_busy = false;
    s_busy_since = 0;
    vTaskDelete(NULL);
}

static void wbgPaint(int lit) {
    if (lit == wbg_shown) return;
    wbg_shown = lit;
    const int n = lit < 0 ? 0 : lit;     // connected, no sample yet: bars stay unlit
    const lv_color_t col = n >= 3 ? AMB_LIVE : n == 2 ? AMB_ACCENT : AMB_TEXT3;
    for (int i = 0; i < WBG_BARS; i++) {
        if (!wbg_bar[i]) continue;
        const bool on = i < n;
        lv_obj_set_style_bg_color(wbg_bar[i], on ? col : AMB_BORDER, 0);
        lv_obj_set_style_bg_opa(wbg_bar[i], on ? LV_OPA_COVER : LV_OPA_40, 0);
    }
    const bool down = (lit == 0);
    if (wbg_cap)   lv_obj_set_hidden(wbg_cap, !down);
    if (wbg_slash) lv_obj_set_hidden(wbg_slash, !down);
}

static void wbgTick(lv_timer_t*) {
    if (!wbg_box) return;
    const uint32_t now = millis();

    // Guard: a sampler stuck past WBG_HEAL_MS is abandoned so the next one can start.
    if (s_busy && s_busy_since != 0 && (uint32_t)(now - s_busy_since) >= WBG_HEAL_MS) {
        s_busy = false;
        s_busy_since = 0;
    }

    const bool connected = (WiFi.status() == WL_CONNECTED);
    if (!connected) {
        s_have = false;
        wbgPaint(wifibadge::litBars(0, false, false));
        return;
    }
    if (s_ready) {
        __sync_synchronize();
        s_ready = false;
        s_have = true;
    } else if (!s_busy && !ota_in_progress && sonosSyncIdle() &&
               (uint32_t)(now - s_last_start) >= WBG_SAMPLE_MS) {
        s_last_start = now;
        s_busy = true;
        s_busy_since = now | 1u;
        if (xTaskCreatePinnedToCore(wbgSampleTask, "WiFiBadge", 4096, NULL, 1, NULL, 1) != pdPASS) {
            s_busy = false;              // guard: a failed create must not wedge the sampler
            s_busy_since = 0;
        }
    }
    wbgPaint(wifibadge::litBars(s_rssi, true, s_have));
}

lv_obj_t* wifiBadgeCreate(lv_obj_t* parent) {
    wifiBadgeDeleted();
    const int32_t bw  = SMIN(4);
    const int32_t gap = SMIN(2);
    const int32_t h[WBG_BARS] = { SMIN(4), SMIN(7), SMIN(10), SMIN(13) };
    const int32_t gw  = WBG_BARS * bw + (WBG_BARS - 1) * gap;

    // Bars occupy the strip above the header chips: bottom edge at y 16 (design).
    wbg_box = lv_obj_create(parent);
    lv_obj_remove_style_all(wbg_box);
    lv_obj_set_size(wbg_box, gw, h[WBG_BARS - 1]);
    lv_obj_set_pos(wbg_box, SX(778) - gw, SMIN(3));
    lv_obj_set_scrollable(wbg_box, false);
    lv_obj_set_clickable(wbg_box, false);
    for (int i = 0; i < WBG_BARS; i++) {
        lv_obj_t* b = lv_obj_create(wbg_box);
        lv_obj_remove_style_all(b);
        lv_obj_set_size(b, bw, h[i]);
        lv_obj_set_pos(b, i * (bw + gap), h[WBG_BARS - 1] - h[i]);
        lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(b, SMIN(1), 0);
        lv_obj_set_clickable(b, false);
        wbg_bar[i] = b;
    }

    // Diagonal slash across the bars while disconnected.
    wbg_pts[0] = { 0, h[WBG_BARS - 1] };
    wbg_pts[1] = { gw, 0 };
    wbg_slash = lv_line_create(wbg_box);
    lv_line_set_points(wbg_slash, wbg_pts, 2);
    lv_obj_set_style_line_width(wbg_slash, SMIN(2), 0);
    lv_obj_set_style_line_color(wbg_slash, AMB_TEXT2, 0);
    lv_obj_set_style_line_rounded(wbg_slash, true, 0);
    lv_obj_set_clickable(wbg_slash, false);
    lv_obj_set_hidden(wbg_slash, true);

    // Caption, right-aligned 6 design units left of the bars.
    wbg_cap = ambLabel(parent, &font_text_12, AMB_TEXT3, "No Wi-Fi");
    lv_obj_set_clickable(wbg_cap, false);
    lv_obj_align(wbg_cap, LV_ALIGN_TOP_RIGHT, -(DISPLAY_WIDTH - SX(778) + gw + SMIN(6)), SMIN(1));
    lv_obj_set_hidden(wbg_cap, true);

    wbg_shown = -2;
    wbgPaint(wifibadge::litBars(0, WiFi.status() == WL_CONNECTED, s_have));
    wbg_timer = lv_timer_create(wbgTick, 500, nullptr);
    ui_idle::attach(&wbg_timer);   // paused while dimmed or on the clock screen
    return wbg_box;
}

// Called when the player screen is deleted; the widgets go with the screen, the
// timer and statics do not.
void wifiBadgeDeleted(void) {
    if (wbg_timer) { lv_timer_delete(wbg_timer); wbg_timer = nullptr; }
    wbg_box = nullptr;
    wbg_cap = nullptr;
    wbg_slash = nullptr;
    for (int i = 0; i < WBG_BARS; i++) wbg_bar[i] = nullptr;
    wbg_shown = -2;
}
