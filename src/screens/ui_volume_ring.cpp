/**
 * Amber volume ring.
 *
 * A display-only lv_arc carries the level. Touch is handled by a transparent
 * square on top: lv_arc's own hit testing cannot give a dead zone at the bottom
 * gap, a finger-slop radius or the no-wrap rule, so the angle maths lives in
 * ui_volume_ring_logic.h (host-tested) and this file only moves pixels.
 *
 *   drag the ring        volume of the current target, number follows the finger
 *   tap the centre       cycles group -> speaker 1 .. n -> group (name + volume)
 *   mute button          32px button in the ring's bottom gap
 *
 * Feedback per target (vring::RingFeedback): DRAG glow, PENDING spinner + pulsing
 * number, CONFIRMED flash, FAILED shake + dim + "Speaker did not respond".
 * Everything runs on the LVGL task from one timer; the only animation is a 320 ms
 * shake after a failure, and the spinner exists only while a write is pending.
 */

#include "ui_common.h"
#include "ui_idle.h"
#include "ui_fonts.h"
#include "amber.h"
#include "amber_icons.h"
#include "ui_sonos_adapter.h"
#include "ui_volume_ring_logic.h"
#include <math.h>
#include <string.h>
#include <new>

namespace {

// Design units, all scaled through SMIN so the ring stays round on both panels.
// The ring diameter and thickness come from the caller (pixels).
constexpr int SPIN_W     = 5;
constexpr int DOT_EXTRA  = 2;    // glow dot is this much wider than the ring
constexpr int MUTE_D     = 32;
constexpr int HIT_PAD    = 8;    // the touch square extends this far past the ring
constexpr int SLOP_IN    = 6;
constexpr int CENTRE_GAP = 6;
constexpr int SPIN_SPAN  = 40;   // degrees lit by the pending spinner
constexpr uint32_t TICK_IDLE_MS   = 200;
constexpr uint32_t TICK_ACTIVE_MS = 60;    // while a write is pending
constexpr uint32_t MEMBERS_MS     = 1000;

struct Ring {
    lv_obj_t* root = nullptr;
    lv_obj_t* arc = nullptr;
    lv_obj_t* spin = nullptr;
    lv_obj_t* dot = nullptr;
    lv_obj_t* centre = nullptr;
    lv_obj_t* name = nullptr;
    lv_obj_t* num = nullptr;
    lv_obj_t* nm = nullptr;
    lv_obj_t* err = nullptr;
    lv_obj_t* mute = nullptr;
    lv_obj_t* mute_ico = nullptr;
    lv_obj_t* mute_hint = nullptr;
    lv_timer_t* timer = nullptr;

    int32_t d = 0, arcw = 0, pad = 0, base_x = 0, dot_d = 0;

    vring::FeedbackSet  set;
    vring::RingFeedback mute_fb;
    vring::TargetCycle  cycle;
    vring::Throttle     thr;

    int      count = -1;                 // -1: members not read yet
    int      members[MAX_SONOS_DEVICES] = {0};
    uint32_t next_members_ms = 0;
    char     name_buf[48] = "";

    bool touching = false;
    int  prev = -1;

    const vring::RingFeedback* shake_fb = nullptr;
    uint32_t shake_for = 0;              // t_enter of the FAILED state already shaken
    uint32_t period = TICK_IDLE_MS;

    // Paint caches: LVGL redraws on every set call, so only write on change.
    uint32_t c_arc_col = 0xFFFFFFFFu;
    uint32_t c_num_col = 0xFFFFFFFFu;
    uint32_t c_mute_col = 0xFFFFFFFFu;
    int      c_val = -1;
    int      c_dot = -1;
    int      c_opa = -1;
    char     c_num[8] = "";
    char     c_nm[16] = "";
    char     c_name[48] = "";
};
Ring R;

uint32_t nowMs() { return millis(); }

// Re-initialise in place: a temporary Ring would put ~2 KB on the LVGL task stack.
void resetRing() { R.~Ring(); new (&R) Ring(); }

void setText(lv_obj_t* l, char* cache, size_t n, const char* t) {
    if (strncmp(cache, t, n) == 0) return;
    snprintf(cache, n, "%s", t);
    lv_label_set_text(l, t);
}

void setHidden(lv_obj_t* o, bool hide) {
    if (lv_obj_is_hidden(o) != hide) lv_obj_set_hidden(o, hide);
}

int targetIndex(int t) {
    if (t == vring::TargetCycle::GROUP) return -1;
    return (t >= 0 && t < R.count) ? R.members[t] : -1;
}

// What the speaker (or the group) reports right now.
int observed(int t, bool& known) {
    if (t == vring::TargetCycle::GROUP) {
        known = uiso::selectedIndex() >= 0;
        return known ? uiso::groupVolume() : 0;
    }
    const int idx = targetIndex(t);
    known = idx >= 0 && uiso::deviceVolumeKnown(idx);
    return known ? uiso::deviceVolume(idx) : 0;
}

void sendVolume(int v) {
    const int t = R.cycle.current();
    if (t == vring::TargetCycle::GROUP) { uiso::setGroupVolume(v); return; }
    const int idx = targetIndex(t);
    if (idx >= 0) uiso::setDeviceVolume(idx, v);
}

void refreshName() {
    char buf[48] = "";
    const int t = R.cycle.current();
    if (R.count <= 0) snprintf(buf, sizeof(buf), "No speaker");
    else if (t == vring::TargetCycle::GROUP) uiso::groupLabel(buf, sizeof(buf));
    else uiso::name(targetIndex(t), buf, sizeof(buf));
    setText(R.name, R.c_name, sizeof(R.c_name), buf);
}

void refreshMembers(uint32_t now, bool force) {
    if (!force && (int32_t)(now - R.next_members_ms) < 0) return;
    R.next_members_ms = now + MEMBERS_MS;
    int tmp[MAX_SONOS_DEVICES];
    int n = uiso::members(tmp, MAX_SONOS_DEVICES);
    if (n < 0) n = 0;
    const bool same_set = (n == R.count) && memcmp(R.members, tmp, sizeof(int) * (size_t)n) == 0;
    memcpy(R.members, tmp, sizeof(int) * (size_t)n);
    if (!same_set) {
        // Size or membership changed: setCount restarts the 8 s auto-return, and a
        // swap at equal size must not leave the index on a different speaker.
        R.count = n;
        R.cycle.cur = vring::TargetCycle::GROUP;
        R.cycle.setCount(n, now);
    }
    refreshName();
}

// Feeds one target's feedback machine from the controller's per-target state
// and the speaker's own reading. An unreadable target is never confirmed.
void feedUpdate(vring::RingFeedback& fb, int t, uint32_t now) {
    bool known = false;
    const int obs = observed(t, known);
    const int ctrl = (int)uiso::volumeState(targetIndex(t));
    vring::feedStep(fb, now, ctrl, obs, known);
}

void paint(uint32_t now) {
    const int t = R.cycle.current();
    vring::RingFeedback& fb = R.set.at(t);
    bool known = false;
    (void)observed(t, known);
    const bool muted = uiso::isMuted(uiso::selectedIndex());

    // ── Value and colour ────────────────────────────────────────────────────
    const bool have = known || fb.mode != vring::RingFeedback::IDLE;
    const int  val  = have ? fb.shown : 0;
    if (val != R.c_val) { R.c_val = val; lv_arc_set_value(R.arc, val); }

    lv_color_t col = AMB_TEXT_BRIGHT;
    if (fb.mode == vring::RingFeedback::PENDING)        col = AMB_ACCENT;
    else if (fb.mode == vring::RingFeedback::CONFIRMED) col = lv_color_mix(AMB_LIVE, AMB_TEXT_BRIGHT, fb.flash(now));
    else if (fb.dimmed() || (muted && fb.mode == vring::RingFeedback::IDLE)) col = AMB_TEXT3;
    const uint32_t col32 = lv_color_to_u32(col);
    if (col32 != R.c_arc_col) {
        R.c_arc_col = col32;
        lv_obj_set_style_arc_color(R.arc, col, LV_PART_INDICATOR);
    }

    // ── Centre text ─────────────────────────────────────────────────────────
    char num[8];
    if (have) snprintf(num, sizeof(num), "%d", val); else snprintf(num, sizeof(num), "--");
    setText(R.num, R.c_num, sizeof(R.c_num), num);

    const lv_color_t ncol = fb.dimmed() ? AMB_TEXT3 : AMB_TEXT;
    const uint32_t ncol32 = lv_color_to_u32(ncol);
    if (ncol32 != R.c_num_col) { R.c_num_col = ncol32; lv_obj_set_style_text_color(R.num, ncol, 0); }
    const int opa = LV_OPA_COVER - (int)fb.pulse(now) * 85 / 255;   // pending: pulses between 100% and 67%
    if (opa != R.c_opa) { R.c_opa = opa; lv_obj_set_style_text_opa(R.num, (lv_opa_t)opa, 0); }

    char nm[16] = "";
    if (R.count > 1) {
        if (t == vring::TargetCycle::GROUP) snprintf(nm, sizeof(nm), "All %d", R.count);
        else                                snprintf(nm, sizeof(nm), "%d/%d", t + 1, R.count);
    }
    setText(R.nm, R.c_nm, sizeof(R.c_nm), nm);
    const bool err = fb.showError();
    setHidden(R.nm, R.count <= 1 || err);
    setHidden(R.err, !err);

    // ── Glow dot on the active arc end ──────────────────────────────────────
    int dot = -1;
    if (fb.glow()) dot = val;
    if (dot != R.c_dot) {
        R.c_dot = dot;
        if (dot < 0) {
            setHidden(R.dot, true);
        } else {
            const float a = (vring::START_DEG + vring::SWEEP_DEG * (float)dot / 100.0f) * (3.14159265f / 180.0f);
            const float r = (float)(R.d - R.arcw) * 0.5f;
            const float c = (float)R.pad + (float)R.d * 0.5f;
            lv_obj_set_pos(R.dot, (int32_t)lroundf(c + r * cosf(a)) - R.dot_d / 2,
                                  (int32_t)lroundf(c + r * sinf(a)) - R.dot_d / 2);
            setHidden(R.dot, false);
        }
    }

    // ── Pending spinner ─────────────────────────────────────────────────────
    if (fb.mode == vring::RingFeedback::PENDING) {
        const int s = (int)(vring::START_DEG + (float)fb.spinnerDeg(now) * vring::SWEEP_DEG / 360.0f);
        lv_arc_set_bg_angles(R.spin, (uint16_t)(s % 360), (uint16_t)((s + SPIN_SPAN) % 360));
        setHidden(R.spin, false);
    } else {
        setHidden(R.spin, true);
    }

    // ── Shake after a failure (one 320 ms animation, not a loop) ────────────
    if (fb.mode == vring::RingFeedback::FAILED && fb.t_enter != R.shake_for) {
        R.shake_for = fb.t_enter;
        R.shake_fb = &fb;
        lv_anim_t a;
        lv_anim_init(&a);
        lv_anim_set_var(&a, R.root);
        lv_anim_set_values(&a, 0, (int32_t)vring::SHAKE_MS);
        lv_anim_set_duration(&a, vring::SHAKE_MS);
        lv_anim_set_exec_cb(&a, [](void* v, int32_t e) {
            const int dx = R.shake_fb ? R.shake_fb->shakeDx(R.shake_fb->t_enter + (uint32_t)e) : 0;
            lv_obj_set_x((lv_obj_t*)v, R.base_x + SX(dx));
        });
        lv_anim_start(&a);
    }

    // ── Mute button ─────────────────────────────────────────────────────────
    // Mute has no per-room call: it acts on the group, so it is disabled while the
    // ring is cycled to one speaker.
    const bool mute_ok = (t == vring::TargetCycle::GROUP);
    if (mute_ok == lv_obj_has_state(R.mute, LV_STATE_DISABLED)) {
        if (mute_ok) lv_obj_remove_state(R.mute, LV_STATE_DISABLED);
        else         lv_obj_add_state(R.mute, LV_STATE_DISABLED);
    }
    setHidden(R.mute_hint, mute_ok);
    lv_color_t mcol = muted ? AMB_ACCENT : AMB_TEXT2;
    if (!mute_ok) mcol = AMB_TEXT3;
    if (R.mute_fb.mode == vring::RingFeedback::PENDING)        mcol = AMB_ACCENT;
    else if (R.mute_fb.mode == vring::RingFeedback::CONFIRMED) mcol = lv_color_mix(AMB_LIVE, muted ? AMB_ACCENT : AMB_TEXT2, R.mute_fb.flash(now));
    else if (R.mute_fb.mode == vring::RingFeedback::FAILED)    mcol = AMB_TEXT3;
    const uint32_t m32 = lv_color_to_u32(mcol);
    if (m32 != R.c_mute_col) { R.c_mute_col = m32; lv_obj_set_style_text_color(R.mute_ico, mcol, 0); }
}

void tick(uint32_t now) {
    refreshMembers(now, false);
    if (R.touching) R.cycle.touch(now);
    if (R.cycle.tick(now)) refreshName();

    const int cur = R.cycle.current();
    for (int t = vring::TargetCycle::GROUP; t < R.count; t++) {
        vring::RingFeedback& fb = R.set.at(t);
        if (t == cur || fb.mode != vring::RingFeedback::IDLE) feedUpdate(fb, t, now);
    }
    if (R.mute_fb.mode != vring::RingFeedback::IDLE) {
        R.mute_fb.update(now, uiso::isMuted(uiso::selectedIndex()) ? 1 : 0, true);
    }
    paint(now);

    const bool busy = R.set.at(cur).mode == vring::RingFeedback::PENDING ||
                      R.mute_fb.mode == vring::RingFeedback::PENDING;
    const uint32_t want = busy ? TICK_ACTIVE_MS : TICK_IDLE_MS;
    if (want != R.period && R.timer) { R.period = want; lv_timer_set_period(R.timer, want); }
}

void ringTick(lv_timer_t*) { if (R.root) tick(nowMs()); }

// ── Touch ───────────────────────────────────────────────────────────────────
// Finger position relative to the ring centre.
bool fingerAt(float& dx, float& dy) {
    lv_indev_t* in = lv_indev_active();
    if (!in || !R.root) return false;
    lv_point_t p;
    lv_indev_get_point(in, &p);
    lv_area_t a;
    lv_obj_get_coords(R.root, &a);
    dx = (float)p.x - (float)(a.x1 + a.x2) * 0.5f;
    dy = (float)p.y - (float)(a.y1 + a.y2) * 0.5f;
    return true;
}

bool inGap(float angle) {
    float rel = angle - vring::START_DEG;
    while (rel < 0.0f) rel += 360.0f;
    return rel > vring::SWEEP_DEG;
}

void sample(float angle, uint32_t now) {
    const int v = vring::valueFromAngle(angle, R.prev);
    if (v == R.prev) return;
    R.prev = v;
    const int t = R.cycle.current();
    R.set.at(t).drag(now, v);
    R.thr.push(v);
    int out;
    if (R.thr.ready(now, out)) sendVolume(out);
    paint(now);
}

void touchCb(lv_event_t* e) {
    const lv_event_code_t code = lv_event_get_code(e);
    const uint32_t now = nowMs();
    if (code == LV_EVENT_PRESSED) {
        // No link: the ring sends nothing (the controller refuses too). The hint shows once per press.
        if (!transportLinkGate()) return;
        float dx, dy;
        if (!fingerAt(dx, dy)) return;
        const float r_out = (float)R.d * 0.5f;
        const float r_in  = r_out - (float)R.arcw;
        if (!vring::ringHit(dx, dy, r_in, r_out, (float)SMIN(SLOP_IN), (float)R.pad)) return;
        const float ang = vring::angleDeg(dx, dy);
        if (inGap(ang)) return;     // a tap in the gap must not jump to 0 or 100
        R.touching = true;
        R.prev = -1;
        R.thr.reset();
        dragging_vol = true;
        sample(ang, now);
    } else if (code == LV_EVENT_PRESSING) {
        if (!R.touching) return;
        float dx, dy;
        if (!fingerAt(dx, dy)) return;
        sample(vring::angleDeg(dx, dy), now);
    } else if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        if (!R.touching) return;
        R.touching = false;
        dragging_vol = false;
        int out;
        if (R.thr.flush(now, out)) sendVolume(out);
        R.thr.reset();
        if (R.prev >= 0) {
            R.set.at(R.cycle.current()).release(now, R.prev);
            uiso::requestVolumeRefresh();
        }
        paint(now);
    }
}

void centreTapCb(lv_event_t*) {
    const uint32_t now = nowMs();
    refreshMembers(now, true);
    if (R.count > 1) R.cycle.next(now);
    refreshName();
    uiso::requestVolumeRefresh();
    paint(now);
}

void muteTapCb(lv_event_t*) {
    const bool want = !uiso::isMuted(uiso::selectedIndex());
    uiso::setMute(want);
    R.mute_fb.beginMute(nowMs(), want);
    paint(nowMs());
}

void ringDeleted(lv_event_t*) {
    if (R.timer) lv_timer_delete(R.timer);
    if (R.root) lv_anim_delete(R.root, nullptr);
    dragging_vol = false;
    resetRing();
}

lv_obj_t* arcLayer(lv_obj_t* parent, int32_t d, int32_t pad, int32_t width) {
    lv_obj_t* a = lv_arc_create(parent);
    lv_obj_set_size(a, d, d);
    lv_obj_set_pos(a, pad, pad);
    lv_obj_set_clickable(a, false);
    lv_arc_set_range(a, 0, 100);
    lv_arc_set_bg_angles(a, 135, 45);
    lv_arc_set_value(a, 0);
    lv_obj_set_style_bg_opa(a, LV_OPA_TRANSP, 0);
    lv_obj_set_style_pad_all(a, 0, 0);
    lv_obj_set_style_arc_width(a, width, LV_PART_MAIN);
    lv_obj_set_style_arc_width(a, width, LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(a, true, LV_PART_MAIN);
    lv_obj_set_style_arc_rounded(a, true, LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(a, LV_OPA_TRANSP, LV_PART_KNOB);
    lv_obj_set_style_pad_all(a, 0, LV_PART_KNOB);
    return a;
}

}  // namespace

lv_obj_t* volumeRingCreate(lv_obj_t* parent, int x_left, int y_top, int d, int arc_w) {
    resetRing();
    R.d    = d;
    R.arcw = arc_w;
    R.pad  = SMIN(HIT_PAD);
    R.dot_d = arc_w + SMIN(DOT_EXTRA);
    const int32_t side = R.d + 2 * R.pad;

    // The root is the touch square: everything below sits inside it.
    R.root = lv_obj_create(parent);
    lv_obj_remove_style_all(R.root);
    lv_obj_set_size(R.root, side, side);
    lv_obj_set_pos(R.root, x_left - R.pad, y_top - R.pad);
    R.base_x = lv_obj_get_x(R.root);
    lv_obj_set_scrollable(R.root, false);
    lv_obj_add_event_cb(R.root, touchCb, LV_EVENT_PRESSED, nullptr);
    lv_obj_add_event_cb(R.root, touchCb, LV_EVENT_PRESSING, nullptr);
    lv_obj_add_event_cb(R.root, touchCb, LV_EVENT_RELEASED, nullptr);
    lv_obj_add_event_cb(R.root, touchCb, LV_EVENT_PRESS_LOST, nullptr);
    lv_obj_add_event_cb(R.root, ringDeleted, LV_EVENT_DELETE, nullptr);

    // Track and level.
    R.arc = arcLayer(R.root, R.d, R.pad, R.arcw);
    lv_obj_set_style_arc_color(R.arc, AMB_BORDER, LV_PART_MAIN);
    lv_obj_set_style_arc_color(R.arc, AMB_TEXT_BRIGHT, LV_PART_INDICATOR);

    // Pending spinner: a thin lit stretch of the track, hidden unless pending.
    R.spin = arcLayer(R.root, R.d, R.pad, SMIN(SPIN_W));
    lv_obj_set_style_arc_color(R.spin, AMB_TEXT_HI, LV_PART_MAIN);
    lv_obj_set_style_arc_opa(R.spin, LV_OPA_TRANSP, LV_PART_INDICATOR);
    lv_obj_set_hidden(R.spin, true);

    // Glow on the active end.
    R.dot = lv_obj_create(R.root);
    lv_obj_remove_style_all(R.dot);
    lv_obj_set_size(R.dot, R.dot_d, R.dot_d);
    lv_obj_set_style_radius(R.dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(R.dot, AMB_TEXT_BRIGHT, 0);
    lv_obj_set_style_bg_opa(R.dot, LV_OPA_COVER, 0);
    lv_obj_set_style_shadow_width(R.dot, SMIN(10), 0);
    lv_obj_set_style_shadow_color(R.dot, AMB_ACCENT, 0);
    lv_obj_set_style_shadow_opa(R.dot, LV_OPA_50, 0);
    lv_obj_set_clickable(R.dot, false);
    lv_obj_set_hidden(R.dot, true);

    // Centre: tap to cycle. Its radius stays inside the ring's inner edge by CENTRE_GAP.
    const int32_t cd = R.d - 2 * R.arcw - 2 * SMIN(CENTRE_GAP);
    R.centre = lv_obj_create(R.root);
    lv_obj_remove_style_all(R.centre);
    lv_obj_set_size(R.centre, cd, cd);
    lv_obj_align(R.centre, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_scrollable(R.centre, false);
    lv_obj_set_style_radius(R.centre, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(R.centre, AMB_RAISED, LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(R.centre, LV_OPA_COVER, LV_STATE_PRESSED);
    lv_obj_set_flex_flow(R.centre, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(R.centre, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_bottom(R.centre, SMIN(16), 0);   // lifts the stack clear of the mute button
    lv_obj_add_event_cb(R.centre, centreTapCb, LV_EVENT_CLICKED, nullptr);

    const int32_t tw = cd - SMIN(8);
    R.name = ambOneLine(R.centre, &font_text_14, AMB_TEXT3, "", 0);
    lv_obj_set_width(R.name, tw);
    lv_obj_set_style_text_align(R.name, LV_TEXT_ALIGN_CENTER, 0);
    R.num = ambLabel(R.centre, &font_text_32, AMB_TEXT, "--");
    snprintf(R.c_num, sizeof(R.c_num), "--");
    R.nm = ambLabel(R.centre, &font_text_12, AMB_TEXT3, "");
    lv_obj_set_hidden(R.nm, true);
    R.err = lv_label_create(R.centre);
    lv_label_set_long_mode(R.err, LV_LABEL_LONG_WRAP);
    lv_obj_set_size(R.err, tw, 2 * lv_font_get_line_height(&font_text_12));
    lv_obj_set_style_text_align(R.err, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(R.err, &font_text_12, 0);
    lv_obj_set_style_text_color(R.err, AMB_TEXT2, 0);
    lv_label_set_text(R.err, "Speaker did not respond");
    lv_obj_set_hidden(R.err, true);

    // Mute, in the bottom gap of the ring.
    R.mute = lv_button_create(R.root);
    lv_obj_set_size(R.mute, SMIN(MUTE_D), SMIN(MUTE_D));
    const int32_t mute_drop = R.d * 8 / 25;   // mute centre below the ring centre
    lv_obj_align(R.mute, LV_ALIGN_CENTER, 0, mute_drop);
    lv_obj_set_style_radius(R.mute, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(R.mute, AMB_CARD, 0);
    lv_obj_set_style_bg_color(R.mute, AMB_RAISED, LV_STATE_PRESSED);
    lv_obj_set_style_border_color(R.mute, AMB_BORDER, 0);
    lv_obj_set_style_border_width(R.mute, 1, 0);
    lv_obj_set_style_shadow_width(R.mute, 0, 0);
    lv_obj_set_style_pad_all(R.mute, 0, 0);
    lv_obj_set_ext_click_area(R.mute, SMIN(4));
    lv_obj_add_event_cb(R.mute, muteTapCb, LV_EVENT_CLICKED, nullptr);
    R.mute_ico = lv_label_create(R.mute);
    lv_label_set_text(R.mute_ico, AMB_IC_VOL);
    lv_obj_set_style_text_font(R.mute_ico, &font_icon_16, 0);
    lv_obj_set_style_text_color(R.mute_ico, AMB_TEXT2, 0);
    lv_obj_center(R.mute_ico);

    R.mute_hint = ambLabel(R.root, &font_text_12, AMB_TEXT3, "Mute: group only");
    lv_obj_align_to(R.mute_hint, R.mute, LV_ALIGN_OUT_BOTTOM_MID, 0, SMIN(2));
    lv_obj_set_clickable(R.mute_hint, false);
    lv_obj_set_hidden(R.mute_hint, true);
    R.timer = lv_timer_create(ringTick, TICK_IDLE_MS, nullptr);
    ui_idle::attach(&R.timer);   // R lives at a fixed address (resetRing re-news in place)
    tick(nowMs());
    return R.root;
}
