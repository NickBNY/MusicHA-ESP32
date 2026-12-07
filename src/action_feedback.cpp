/**
 * Visual feedback until Sonos confirms. See include/action_feedback.h and
 * include/action_feedback_logic.h.
 *
 * All LVGL work happens on the LVGL task. The 150 ms timer exists only while a
 * request is active. Statics tied to the screen are cleared when the anchor or an
 * effect object is deleted, so themeSet() deleting the screen is safe.
 */
#include "ui_common.h"
#include "action_feedback.h"
#include "amber.h"
#include "amber_icons.h"
#include "ui_fonts.h"
#include "ui_scale.h"
#include "fav_verify.h"
using namespace action_fb;
#define FB_TICK_MS 150
static Machine     s_m;
static lv_timer_t* s_timer  = nullptr;
static lv_obj_t*   s_anchor = nullptr;
static lv_obj_t*   s_ring   = nullptr;
static lv_obj_t*   s_spin   = nullptr;
static lv_obj_t*   s_sweep  = nullptr;
static lv_obj_t*   s_check  = nullptr;
static lv_obj_t*   s_toast  = nullptr;
static bool        s_is_play_btn = false;
static bool        s_user1 = false;           // LV_STATE_USER_1 applied to the anchor
static FeedbackJudgeFn s_judge = nullptr;     // verify mode: decides CONFIRMED / FAILED
static char        s_toast_text[80];          // verify mode: the failure text
// What the anchor looked like before the effects touched it.
static lv_opa_t    s_sv_opa = LV_OPA_COVER;
static int32_t     s_sv_sh_w = 0;
static lv_color_t  s_sv_sh_c;
static lv_opa_t    s_sv_sh_o = LV_OPA_TRANSP;
// ── Animation callbacks ─────────────────────────────────────────────────────
static void scale_cb(void* v, int32_t x)   { lv_obj_set_style_transform_scale((lv_obj_t*)v, x, 0); }
static void opa_cb(void* v, int32_t x)     { lv_obj_set_style_opa((lv_obj_t*)v, (lv_opa_t)x, 0); }
static void shake_cb(void* v, int32_t x)   { lv_obj_set_style_translate_x((lv_obj_t*)v, x, 0); }
static void glow_cb(void* v, int32_t x)    { lv_obj_set_style_shadow_width((lv_obj_t*)v, x, 0); }
static void sweep_x_cb(void* v, int32_t x) { lv_obj_set_x((lv_obj_t*)v, x); }
// Hide only. The object is deleted synchronously by delFx()/finish(), so no async delete
// can be left queued against a pointer that delFx() has already freed.
static void delete_when_done_cb(lv_anim_t* a) { lv_obj_add_flag((lv_obj_t*)a->var, LV_OBJ_FLAG_HIDDEN); }
// ── Object lifetime ─────────────────────────────────────────────────────────
// Each effect object clears its own static when it dies, however it dies.
static void fx_deleted_cb(lv_event_t* e) {
    lv_obj_t* o = (lv_obj_t*)lv_event_get_target(e);
    if (o == s_ring)  s_ring  = nullptr;
    if (o == s_spin)  s_spin  = nullptr;
    if (o == s_sweep) s_sweep = nullptr;
    if (o == s_check) s_check = nullptr;
    if (o == s_toast) s_toast = nullptr;
}
static void tick_cb(lv_timer_t*);
// The anchor died (theme switch rebuilt the screen). Its siblings are children of
// the same parent and die with it; only the statics and the timer are ours.
static void anchor_deleted_cb(lv_event_t*) {
    if (s_timer) { lv_timer_delete(s_timer); s_timer = nullptr; }
    s_anchor = s_ring = s_spin = s_sweep = s_check = s_toast = nullptr;
    s_user1 = false;
    s_judge = nullptr;
    s_toast_text[0] = '\0';
    s_m.reset();
    favVerifyCancel();          // the screen was rebuilt: nothing is left to drive the verification
}
static void delFx(lv_obj_t*& o) {
    if (o) { lv_obj_t* t = o; o = nullptr; lv_obj_delete(t); }
}
static void anchorGeom(lv_obj_t* parent, lv_obj_t* a, lv_obj_t* fx) {
    lv_obj_update_layout(a);
    lv_obj_add_flag(fx, LV_OBJ_FLAG_IGNORE_LAYOUT);
    lv_obj_remove_flag(fx, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(fx, LV_OBJ_FLAG_SCROLLABLE);
    (void)parent;
}
static void centerOnAnchor(lv_obj_t* fx, int32_t w, int32_t h) {
    lv_obj_set_size(fx, w, h);
    lv_obj_set_pos(fx, lv_obj_get_x(s_anchor) + (lv_obj_get_width(s_anchor) - w) / 2,
                       lv_obj_get_y(s_anchor) + (lv_obj_get_height(s_anchor) - h) / 2);
}
static void startAnim(lv_obj_t* o, lv_anim_exec_xcb_t cb, int32_t from, int32_t to,
                      uint32_t ms, uint32_t rev_ms, uint32_t repeat, bool delete_at_end) {
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, o);
    lv_anim_set_exec_cb(&a, cb);
    lv_anim_set_values(&a, from, to);
    lv_anim_set_duration(&a, ms);
    if (rev_ms) lv_anim_set_reverse_duration(&a, rev_ms);
    if (repeat) lv_anim_set_repeat_count(&a, repeat);
    if (delete_at_end) lv_anim_set_completed_cb(&a, delete_when_done_cb);
    lv_anim_start(&a);
}
// A ring the size of the anchor that grows and fades. Plays once and removes itself.
static void spawnRing(lv_color_t colour) {
    delFx(s_ring);
    lv_obj_t* parent = lv_obj_get_parent(s_anchor);
    lv_obj_t* r = lv_obj_create(parent);
    s_ring = r;
    lv_obj_add_event_cb(r, fx_deleted_cb, LV_EVENT_DELETE, nullptr);
    anchorGeom(parent, s_anchor, r);
    const int32_t w = lv_obj_get_width(s_anchor), h = lv_obj_get_height(s_anchor);
    centerOnAnchor(r, w, h);
    lv_obj_set_style_bg_opa(r, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(r, SMIN(3), 0);
    lv_obj_set_style_border_color(r, colour, 0);
    lv_obj_set_style_radius(r, lv_obj_get_style_radius(s_anchor, LV_PART_MAIN), 0);
    lv_obj_set_style_pad_all(r, 0, 0);
    lv_obj_set_style_transform_pivot_x(r, w / 2, 0);
    lv_obj_set_style_transform_pivot_y(r, h / 2, 0);
    // 130% for the round play button; a wide tile only grows 8% so it stays on its neighbourhood.
    const int32_t end_scale = s_is_play_btn ? 333 : 276;
    startAnim(r, scale_cb, 256, end_scale, 450, 0, 0, false);
    startAnim(r, opa_cb, LV_OPA_COVER, LV_OPA_TRANSP, 450, 0, 0, true);
}
static void startWaitingEffect() {
    lv_obj_t* parent = lv_obj_get_parent(s_anchor);
    if (s_is_play_btn) {
        delFx(s_spin);
        lv_obj_t* sp = lv_spinner_create(parent);
        s_spin = sp;
        lv_obj_add_event_cb(sp, fx_deleted_cb, LV_EVENT_DELETE, nullptr);
        anchorGeom(parent, s_anchor, sp);
        const int32_t d = lv_obj_get_width(s_anchor) + SMIN(14);
        centerOnAnchor(sp, d, d);
        lv_spinner_set_anim_params(sp, 1000, 90);
        lv_obj_set_style_arc_width(sp, SMIN(4), LV_PART_MAIN);
        lv_obj_set_style_arc_width(sp, SMIN(4), LV_PART_INDICATOR);
        lv_obj_set_style_arc_opa(sp, LV_OPA_TRANSP, LV_PART_MAIN);
        lv_obj_set_style_arc_color(sp, AMB_ACCENT, LV_PART_INDICATOR);
    } else {
        delFx(s_sweep);
        lv_obj_t* sw = lv_obj_create(s_anchor);          // child of the tile: clip_corner keeps it inside
        s_sweep = sw;
        lv_obj_add_event_cb(sw, fx_deleted_cb, LV_EVENT_DELETE, nullptr);
        lv_obj_update_layout(s_anchor);
        lv_obj_add_flag(sw, LV_OBJ_FLAG_IGNORE_LAYOUT);
        lv_obj_remove_flag(sw, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(sw, LV_OBJ_FLAG_SCROLLABLE);
        const int32_t aw = lv_obj_get_width(s_anchor), ah = lv_obj_get_height(s_anchor);
        const int32_t bw = aw * 30 / 100, bh = SMIN(3);
        lv_obj_set_size(sw, bw, bh);
        lv_obj_set_y(sw, ah - bh);
        lv_obj_set_style_radius(sw, 0, 0);
        lv_obj_set_style_border_width(sw, 0, 0);
        lv_obj_set_style_pad_all(sw, 0, 0);
        lv_obj_set_style_bg_color(sw, AMB_ACCENT, 0);
        lv_obj_set_style_bg_opa(sw, LV_OPA_COVER, 0);
        lv_obj_set_style_clip_corner(s_anchor, true, 0);
        lv_anim_t a;
        lv_anim_init(&a);
        lv_anim_set_var(&a, sw);
        lv_anim_set_exec_cb(&a, sweep_x_cb);
        lv_anim_set_values(&a, -bw, aw);
        lv_anim_set_duration(&a, 900);
        lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
        lv_anim_start(&a);
    }
}
static void stopWaitingEffect() {
    if (s_sweep) lv_anim_delete(s_sweep, sweep_x_cb);
    delFx(s_spin);
    delFx(s_sweep);
}
// Put the anchor back the way it was found.
static void restoreAnchor() {
    if (!s_anchor) return;
    lv_anim_delete(s_anchor, scale_cb);
    lv_anim_delete(s_anchor, shake_cb);
    lv_anim_delete(s_anchor, glow_cb);
    lv_obj_set_style_transform_scale(s_anchor, 256, 0);
    lv_obj_set_style_translate_x(s_anchor, 0, 0);
    lv_obj_set_style_opa(s_anchor, s_sv_opa, 0);
    lv_obj_set_style_shadow_width(s_anchor, s_sv_sh_w, 0);
    lv_obj_set_style_shadow_color(s_anchor, s_sv_sh_c, 0);
    lv_obj_set_style_shadow_opa(s_anchor, s_sv_sh_o, 0);
    if (s_user1) { lv_obj_remove_state(s_anchor, LV_STATE_USER_1); s_user1 = false; }
}
static void showCheck() {
    lv_obj_t* parent = lv_obj_get_parent(s_anchor);
    delFx(s_check);
    lv_obj_t* c = lv_label_create(parent);
    s_check = c;
    lv_obj_add_event_cb(c, fx_deleted_cb, LV_EVENT_DELETE, nullptr);
    anchorGeom(parent, s_anchor, c);
    lv_obj_set_style_text_font(c, &font_icon_32, 0);
    lv_obj_set_style_text_color(c, AMB_LIVE, 0);
    lv_label_set_text(c, AMB_SC_CHECK);
    lv_obj_update_layout(c);
    centerOnAnchor(c, lv_obj_get_width(c), lv_obj_get_height(c));
    startAnim(c, opa_cb, LV_OPA_COVER, LV_OPA_TRANSP, CONFIRMED_MS, 0, 0, true);
}
static void showToast() {
    lv_obj_t* parent = lv_obj_get_parent(s_anchor);
    delFx(s_toast);
    lv_obj_t* t = lv_label_create(parent);
    s_toast = t;
    lv_obj_add_event_cb(t, fx_deleted_cb, LV_EVENT_DELETE, nullptr);
    anchorGeom(parent, s_anchor, t);
    lv_obj_set_style_text_font(t, &font_text_12, 0);
    lv_obj_set_style_text_color(t, AMB_TEXT, 0);
    lv_obj_set_style_bg_color(t, AMB_BG, 0);
    lv_obj_set_style_bg_opa(t, LV_OPA_80, 0);
    lv_obj_set_style_radius(t, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_pad_hor(t, SMIN(10), 0);
    lv_obj_set_style_pad_ver(t, SMIN(4), 0);
    lv_obj_set_style_max_width(t, SMIN(240), 0);
    lv_label_set_text(t, s_toast_text[0] ? s_toast_text : "Sonos did not respond");
    lv_obj_update_layout(t);
    const int32_t tw = lv_obj_get_width(t), th = lv_obj_get_height(t);
    const int32_t pw = lv_obj_get_width(parent), ph = lv_obj_get_height(parent);
    int32_t x = lv_obj_get_x(s_anchor) + (lv_obj_get_width(s_anchor) - tw) / 2;
    int32_t y = lv_obj_get_y(s_anchor) - th - SMIN(4);
    if (x > pw - tw) x = pw - tw;
    if (x < 0) x = 0;
    if (y > ph - th) y = ph - th;
    if (y < 0) y = 0;
    lv_obj_set_pos(t, x, y);
}
static void finish() {
    if (s_timer) { lv_timer_delete(s_timer); s_timer = nullptr; }
    stopWaitingEffect();
    delFx(s_ring);
    delFx(s_check);
    delFx(s_toast);
    restoreAnchor();
    if (s_anchor) {
        lv_obj_remove_event_cb(s_anchor, anchor_deleted_cb);
        s_anchor = nullptr;
    }
    s_judge = nullptr;
    s_toast_text[0] = '\0';
    s_m.reset();
}
// ── Observation ─────────────────────────────────────────────────────────────
// isPlaying is read directly; the key under the device lock with a short wait.
static bool observe(Observation& o, uint32_t waitMs) {
    SonosDevice* d = sonos.getCurrentDevice();
    if (!d) return false;
    SemaphoreHandle_t mtx = sonos.getDeviceMutex();
    if (xSemaphoreTake(mtx, pdMS_TO_TICKS(waitMs)) != pdTRUE) return false;
    o.key = keyOf(d->currentURI.c_str(), d->currentTrack.c_str(), d->radioStationName.c_str());
    xSemaphoreGive(mtx);
    o.playing = d->isPlaying;
    return true;
}
static void tick_cb(lv_timer_t*) {
    if (!s_anchor) {
        if (s_timer) { lv_timer_delete(s_timer); s_timer = nullptr; }
        return;
    }
    Observation o; o.playing = false; o.key = 0;
    if (s_m.verifying() && s_judge) {
        // Verify mode: the caller decides. No device lock is taken here.
        const uint32_t now = millis();
        s_toast_text[0] = '\0';
        const int v = s_judge(now, s_toast_text, sizeof(s_toast_text));
        if (v == 1) s_m.resolve(now, true);
        else if (v == 2) s_m.resolve(now, false);
        else if (v == 3) { finish(); return; }
    } else if (!observe(o, 10)) {
        return;                                        // retry on the next tick
    }
    const Phase p = s_m.update(millis(), o);
    if (s_m.entered(WAITING)) {
        stopWaitingEffect();
        lv_obj_set_style_shadow_width(s_anchor, SMIN(8), 0);   // glow held while waiting
        startWaitingEffect();
    }
    if (s_m.entered(CONFIRMED)) {
        stopWaitingEffect();
        if (s_user1) { lv_obj_remove_state(s_anchor, LV_STATE_USER_1); s_user1 = false; }
        lv_obj_set_style_shadow_width(s_anchor, s_sv_sh_w, 0);
        spawnRing(AMB_LIVE);
        showCheck();
    }
    if (s_m.entered(FAILED)) {
        stopWaitingEffect();
        if (s_user1) { lv_obj_remove_state(s_anchor, LV_STATE_USER_1); s_user1 = false; }
        lv_obj_set_style_shadow_width(s_anchor, s_sv_sh_w, 0);
        lv_obj_set_style_opa(s_anchor, LV_OPA_40, 0);
        startAnim(s_anchor, shake_cb, 0, SMIN(6), 40, 40, 3, false);
        showToast();
    }
    if (p == IDLE) finish();
}
// ── Public ──────────────────────────────────────────────────────────────────
void feedbackCancel() {
    favVerifyCancel();
    if (s_anchor) finish();
    else if (s_timer) { lv_timer_delete(s_timer); s_timer = nullptr; }
}
bool feedbackBegin(Kind kind, lv_obj_t* anchor, bool alreadyCurrent) {
    if (!anchor) return false;
    feedbackCancel();                                   // the older indicator goes first
    s_anchor = anchor;
    lv_obj_remove_event_cb(anchor, anchor_deleted_cb);
    lv_obj_add_event_cb(anchor, anchor_deleted_cb, LV_EVENT_DELETE, nullptr);
    s_is_play_btn = (anchor == btn_play);
    s_sv_opa  = lv_obj_get_style_opa(anchor, LV_PART_MAIN);
    s_sv_sh_w = lv_obj_get_style_shadow_width(anchor, LV_PART_MAIN);
    s_sv_sh_c = lv_obj_get_style_shadow_color(anchor, LV_PART_MAIN);
    s_sv_sh_o = lv_obj_get_style_shadow_opa(anchor, LV_PART_MAIN);
    Observation base; base.playing = false; base.key = 0;
    // A failed baseline read leaves key 0, which would confirm any playing state at once;
    // fall back to the playing-for-500ms confirmation instead.
    if (!observe(base, 30)) alreadyCurrent = true;
    s_m.begin(millis(), kind, base.key, alreadyCurrent);
    s_m.entered(PRESSED);
    lv_obj_update_layout(anchor);
    const int32_t w = lv_obj_get_width(anchor), h = lv_obj_get_height(anchor);
    lv_obj_set_style_transform_pivot_x(anchor, w / 2, 0);
    lv_obj_set_style_transform_pivot_y(anchor, h / 2, 0);
    // Play-button colour through USER_1: green for starting, muted for stopping.
    if (s_is_play_btn) {
        lv_obj_set_style_bg_color(anchor, kind == PAUSE ? AMB_TEXT3 : AMB_LIVE, LV_STATE_USER_1);
        lv_obj_add_state(anchor, LV_STATE_USER_1);
        s_user1 = true;
    }
    const lv_color_t accent = kind == PAUSE ? AMB_TEXT3 : AMB_ACCENT;
    lv_obj_set_style_shadow_color(anchor, accent, 0);
    lv_obj_set_style_shadow_opa(anchor, LV_OPA_60, 0);
    startAnim(anchor, scale_cb, 256, 290, 160, 160, 0, false);
    startAnim(anchor, glow_cb, 0, SMIN(14), 200, 0, 0, false);
    spawnRing(accent);
    s_timer = lv_timer_create(tick_cb, FB_TICK_MS, nullptr);
    return true;
}
bool feedbackBeginVerify(lv_obj_t* anchor, uint32_t windowMs, FeedbackJudgeFn judge) {
    if (!anchor || !judge) return false;
    if (!feedbackBegin(START, anchor, false)) return false;   // effects, timer and baseline as for any START
    s_m.beginVerify(millis(), windowMs);                      // same t_begin, now judged by the caller
    s_m.entered(PRESSED);
    s_judge = judge;
    return true;
}
bool feedbackActive() { return s_anchor != nullptr; }
