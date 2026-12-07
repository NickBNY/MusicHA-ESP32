/**
 * Truthful play/pause glyph and link-down grey-out. See include/transport_ui.h.
 */
#include "transport_ui.h"
#include "ui_common.h"
#include "amber.h"
#include "ui_fonts.h"
#include "ui_scale.h"
#include "ui_icons.h"
#include "action_feedback.h"
#include "fav_verify.h"
using namespace transport_link;
#define TUI_MAX_OBJS    24
#define TUI_VIEW_MS     400
static lv_obj_t* s_objs[TUI_MAX_OBJS];
static uint8_t   s_nobjs = 0;
static lv_style_t s_dis_style;
static bool       s_style_ready = false;
static GlyphTracker s_tracker;
static TransportView s_view = { false, false, false, 0 };
static uint32_t s_view_ms = 0;
static bool     s_view_valid = false;
// What the widgets show now. s_ap_valid false: nothing applied yet (first tick, or
// after a theme rebuild), so everything is written once.
static bool s_ap_valid = false;
static bool s_ap_pause = false, s_ap_pending = false, s_ap_down = false;
static lv_obj_t* s_toast = nullptr;
// Why the look rides on LV_STATE_USER_2 and not LV_STATE_DISABLED: LVGL 9.6 swallows a
// press on a disabled object without sending it, or its parent, any event
// (lv_indev.c: is_enabled gates PRESSED, RELEASED and CLICKED). A disabled button could
// therefore never show the "No connection" hint. USER_2 outranks PRESSED in style
// priority (higher state value), so the dimmed fill wins and there is no pressed
// animation. The control stays clickable, and its handler starts with
// transportLinkGate(), which refuses the command and shows the hint.
static void ensureStyle() {
    if (s_style_ready) return;
    lv_style_init(&s_dis_style);
    // Dimmed fill and glyph. opa scales the object and its children, so the label
    // inside a filled button dims with it; the fill turns to the muted border colour.
    lv_style_set_opa(&s_dis_style, LV_OPA_50);
    lv_style_set_bg_color(&s_dis_style, AMB_BORDER);
    lv_style_set_shadow_width(&s_dis_style, 0);
    lv_style_set_transform_scale_x(&s_dis_style, 256);   // no pressed animation
    lv_style_set_transform_scale_y(&s_dis_style, 256);
    s_style_ready = true;
}
static void objDeletedCb(lv_event_t* e) {
    lv_obj_t* o = (lv_obj_t*)lv_event_get_target(e);
    for (uint8_t i = 0; i < s_nobjs; i++) {
        if (s_objs[i] != o) continue;
        s_objs[i] = s_objs[--s_nobjs];
        return;
    }
}
static void toastDeletedCb(lv_event_t*) { s_toast = nullptr; }
// ── Hint ─────────────────────────────────────────────────────────────────────
static void showHint(uint8_t reason) {
    char msg[96];
    if (reason == LINK_NO_SPEAKER) {
        snprintf(msg, sizeof(msg), "No speaker selected");
    } else if (reason == LINK_WIFI_DOWN) {
        snprintf(msg, sizeof(msg), "Wi-Fi is down");
    } else {
        String room;
        SonosDevice* d = sonos.getCurrentDevice();
        // User-initiated, so a short mutex take is fine (never on a timer).
        if (d && xSemaphoreTake(sonos.getDeviceMutex(), pdMS_TO_TICKS(30)) == pdTRUE) {
            room = d->roomName;
            xSemaphoreGive(sonos.getDeviceMutex());
        }
        if (room.length()) snprintf(msg, sizeof(msg), "No connection to %s", room.c_str());
        else               snprintf(msg, sizeof(msg), "No connection to the speaker");
    }
    lv_obj_t* scr = lv_screen_active();
    if (!scr) return;
    if (s_toast) { lv_obj_delete(s_toast); s_toast = nullptr; }
    lv_obj_t* t = lv_label_create(scr);
    s_toast = t;
    lv_obj_add_event_cb(t, toastDeletedCb, LV_EVENT_DELETE, nullptr);
    lv_obj_remove_flag(t, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_text_font(t, &font_text_12, 0);
    lv_obj_set_style_text_color(t, AMB_TEXT, 0);
    lv_obj_set_style_bg_color(t, AMB_BG, 0);
    lv_obj_set_style_bg_opa(t, LV_OPA_80, 0);
    lv_obj_set_style_radius(t, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_pad_hor(t, SMIN(10), 0);
    lv_obj_set_style_pad_ver(t, SMIN(4), 0);
    lv_label_set_text(t, msg);
    lv_obj_align(t, LV_ALIGN_BOTTOM_MID, 0, -SY(70));
    lv_obj_delete_delayed(t, 2000);
}
// ── Registry ─────────────────────────────────────────────────────────────────
void transportUiRegister(lv_obj_t* obj) {
    if (!obj) return;
    for (uint8_t i = 0; i < s_nobjs; i++) if (s_objs[i] == obj) return;
    if (s_nobjs >= TUI_MAX_OBJS) return;
    ensureStyle();
    s_objs[s_nobjs++] = obj;
    lv_obj_add_style(obj, &s_dis_style, LV_STATE_USER_2);
    lv_obj_add_event_cb(obj, objDeletedCb, LV_EVENT_DELETE, nullptr);
    s_ap_valid = false;   // a new widget starts in the default look: repaint it
}
void transportUiForget() {
    // The old widgets are deleted by themeSet() after the rebuild; each one drops
    // itself from the registry through objDeletedCb. Only the applied state resets.
    s_ap_valid = false;
    s_view_valid = false;
    s_tracker.reset();
}
void transportUiStyleOnly(lv_obj_t* obj) {
    if (!obj) return;
    ensureStyle();
    lv_obj_add_style(obj, &s_dis_style, LV_STATE_USER_2);
}
void transportUiSetDisabled(lv_obj_t* obj, bool down) {
    if (!obj) return;
    if (down) { if (!lv_obj_has_state(obj, LV_STATE_USER_2)) lv_obj_add_state(obj, LV_STATE_USER_2); }
    else      { if (lv_obj_has_state(obj, LV_STATE_USER_2))  lv_obj_remove_state(obj, LV_STATE_USER_2); }
}
// ── Evaluation ───────────────────────────────────────────────────────────────
static void evaluate(bool force) {
    const uint32_t now = millis();
    if (!force && s_view_valid && (uint32_t)(now - s_view_ms) < TUI_VIEW_MS) return;
    s_view_ms = now;
    s_view_valid = true;
    SonosDevice* d = sonos.getCurrentDevice();
    TransportState st = TS_UNKNOWN;
    if (d) {
        st = (TransportState)d->transportState;
        // isPlaying has a few other writers (discovery, the Seek+Play shortcut): when it
        // disagrees with the reported state, isPlaying is the newer fact.
        if (d->isPlaying) st = TS_PLAYING;
        else if (st == TS_PLAYING) st = TS_PAUSED;
    }
    const GlyphView g = s_tracker.update(st, now);
    const LinkReason why = linkReason(sonos.linkSnapshot());
    s_view.pause = g.showPause;
    s_view.pending = g.pending;
    s_view.linkDown = (why != LINK_OK);
    s_view.reason = (uint8_t)why;
}
// The glyph write. Always the MDI font for the codepoint, in every theme.
//
// The font MUST be set with the text, because the text is an MDI codepoint. Amber's
// builder puts AMB_IC_PAUSE (U+E00A) in font_icon_40, but the MDI codepoint (U+F03E4)
// is not in that font and resolves through the fallback chain to lv_font_mdi_40.
// LVGL positions a glyph using the LABEL's font metrics but the FALLBACK's glyph box:
// font_icon_40 wraps lv_font_amber_40 (line_height 42, base_line 2) while the MDI glyph
// was drawn for line_height 36, baseline 34. Six pixels of drop, so the play icon sat
// low in its circle. Setting the font makes the metrics match the glyph again.
static void paintGlyph(bool pause) {
    if (!btn_play) return;
    lv_obj_t* lbl = lv_obj_get_child(btn_play, 0);
    if (!lbl) return;
    lv_label_set_text(lbl, pause ? MDI_PAUSE : MDI_PLAY);
    lv_obj_set_style_text_font(lbl, &lv_font_mdi_40, 0);
    lv_obj_center(lbl);   // MDI icons are optically centred: no offset needed
}
void transportUiTick() {
    evaluate(false);
    if (s_ap_valid && s_ap_pause == s_view.pause && s_ap_pending == s_view.pending &&
        s_ap_down == s_view.linkDown) return;   // steady state: nothing to write
    const bool first = !s_ap_valid;
    if (first || s_ap_pause != s_view.pause) paintGlyph(s_view.pause);
    if (first || s_ap_pending != s_view.pending) {
        // Static muted tint while the speaker is switching; the link-down style takes over
        // through the USER_2 style selector.
        if (btn_play) lv_obj_set_style_opa(btn_play, s_view.pending ? LV_OPA_70 : LV_OPA_COVER, 0);
    }
    if (first || s_ap_down != s_view.linkDown) {
        for (uint8_t i = 0; i < s_nobjs; i++) {
            transportUiSetDisabled(s_objs[i], s_view.linkDown);
        }
        if (s_view.linkDown && s_ap_valid && !s_ap_down) {
            // Link-down edge: nothing queued or wanted is replayed when the speaker returns.
            sonos.dropPendingCommands();
            // A favourite check keeps running: its judge reports instead of reverting blind.
            if (!favVerifyVerifying()) feedbackCancel();
        }
    }
    s_ap_pause = s_view.pause;
    s_ap_pending = s_view.pending;
    s_ap_down = s_view.linkDown;
    s_ap_valid = true;
}
TransportView transportUiView() {
    evaluate(false);
    return s_view;
}
bool transportLinkIsDown() {
    evaluate(false);
    return s_view.linkDown;
}
bool transportLinkGate() {
    evaluate(true);   // a tap sees the freshest word reads, not a 400 ms old view
    if (!s_view.linkDown) return true;
    showHint(s_view.reason);
    return false;
}
