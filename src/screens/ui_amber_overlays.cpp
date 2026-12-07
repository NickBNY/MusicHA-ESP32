/**
 * Amber overlays — the Queue drawer and Rooms modal from the design canvas.
 *
 * The canvas draws these OVER the player, not as separate screens: a scrim dims
 * the player, a 400px drawer slides against the right edge for the queue, and a
 * 520px card centres for rooms. The firmware had them as full screens
 * (scr_queue, scr_devices), which is why the transport vanished behind them.
 *
 * ── How they hook in without disturbing the other themes ───────────────────
 * ev_queue() and ev_devices() are shared by every theme. Each now asks
 * amberShowQueue() / amberShowRooms() first: those return false unless the
 * Amber player is the built theme, in which case the handlers fall through to
 * the original lv_screen_load(). Classic, Ambient and Immersive are untouched.
 *
 * ── Why the overlays live on their own layer ───────────────────────────────
 * They are children of scr_main but are created AFTER panel_art/panel_right, so
 * they draw on top without any z-order juggling. They are also outside those two
 * panels on purpose: setLineInMode() and setTvAudioMode() hide panel children
 * wholesale, and an overlay caught by that would vanish mid-interaction.
 */

#include "ui_common.h"
#include "ui_battery.h"
#include "ui_theme.h"
#include "ui_fonts.h"
#include "amber.h"
#include "amber_icons.h"
#include "clock_screen.h"   // clock_12h, for the sleep timer's stop time
#include "sleep_timer.h"
#include "ui_sonos_adapter.h"       // group picker: membership, join/leave
#include "ui_group_pending_logic.h" // per-row joining/leaving feedback
#include <new>
#include <ctype.h>
#include <time.h>

// ── Geometry, 800x480 design space ──────────────────────────────────────────
#define OV_DRAWER_W    400
#define OV_ROOMS_W     520
#define OV_ROOMS_X     140
#define OV_ROOMS_Y     56
#define OV_ROW_H       62
#define OV_SLIDER_W    150
#define OV_SLEEP_Y     104   // the sleep sheet: Rooms' frame, lower, as it is shorter

static lv_obj_t* ov_scrim       = nullptr;
static lv_obj_t* ov_queue       = nullptr;
static lv_obj_t* ov_queue_list  = nullptr;
static lv_obj_t* ov_queue_sub   = nullptr;
static lv_obj_t* ov_rooms       = nullptr;
static lv_obj_t* ov_rooms_list  = nullptr;
static lv_obj_t* ov_rooms_title = nullptr;   // "Rooms" or "Speakers"
static lv_timer_t* ov_grp_timer = nullptr;   // 500 ms refresh, exists only while GROUP mode is shown
static bool      ov_group_mode  = false;
static lv_obj_t* ov_clear_btn   = nullptr;   // arms on first tap, clears on second
static lv_obj_t* ov_sleep       = nullptr;   // sleep timer sheet (issue #173)
static lv_obj_t* ov_sleep_sub   = nullptr;   // "STOPS KIDS ROOM"
static lv_obj_t* ov_sleep_pick  = nullptr;   // no timer: the presets
static lv_obj_t* ov_sleep_armed = nullptr;   // a timer runs: minutes left, +15, Turn off
static lv_obj_t* ov_sleep_left  = nullptr;   // "23"
static lv_obj_t* ov_sleep_at    = nullptr;   // "Music stops at 22:15"
static uint32_t  ov_clear_armed_ms = 0;
#define OV_CLEAR_ARM_MS 4000

static int ov_grow_n = 0;                    // rows built in GROUP mode (see the group picker below)

// Which screen the pointers above belong to.
static lv_obj_t* ov_owner = nullptr;

// Cleared with scr_main so a theme switch cannot leave dangling pointers behind
// (themeSet() deletes the whole screen).
//
// The owner check is NOT paranoia. themeSet() builds the NEW player before it
// deletes the old one, and both Classic and Amber now build overlays — so the
// old screen's delete callback fires AFTER the new overlays have already been
// stored here, and without this it would null out the live set. The symptom
// would be overlays that work until the first theme switch and then silently
// fall back to full screens.
static void ov_deleted(lv_event_t* e) {
    if ((lv_obj_t*)lv_event_get_target(e) != ov_owner) return;
    ov_owner = nullptr;
    ov_scrim = ov_queue = ov_queue_list = ov_queue_sub = nullptr;
    ov_rooms = ov_rooms_list = ov_clear_btn = ov_rooms_title = nullptr;
    if (ov_grp_timer) { lv_timer_delete(ov_grp_timer); ov_grp_timer = nullptr; }
    ov_group_mode = false;
    ov_grow_n = 0;
    ov_sleep = ov_sleep_sub = ov_sleep_pick = ov_sleep_armed = nullptr;
    ov_sleep_left = ov_sleep_at = nullptr;
    ov_clear_armed_ms = 0;
}

// ── Shared pieces ───────────────────────────────────────────────────────────
static lv_obj_t* ovCloseBtn(lv_obj_t* parent, int d) {
    lv_obj_t* b = lv_button_create(parent);
    lv_obj_set_size(b, SMIN(d), SMIN(d));
    lv_obj_set_style_radius(b, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(b, AMB_RAISED, 0);
    lv_obj_set_style_bg_color(b, AMB_BORDER, LV_STATE_PRESSED);
    lv_obj_set_style_border_width(b, 0, 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_set_style_pad_all(b, 0, 0);
    lv_obj_add_event_cb(b, [](lv_event_t*) { amberHideOverlay(); }, LV_EVENT_CLICKED, NULL);
    lv_obj_t* ico = lv_label_create(b);
    lv_label_set_text(ico, AMB_IC_X);
    lv_obj_set_style_text_font(ico, &font_icon_16, 0);
    lv_obj_set_style_text_color(ico, AMB_TEXT2, 0);
    lv_obj_center(ico);
    return b;
}

// A pill button with an icon and a label, used by the drawer's footer.
static lv_obj_t* ovPill(lv_obj_t* parent, const char* icon, const char* text,
                        lv_event_cb_t cb) {
    lv_obj_t* b = lv_button_create(parent);
    lv_obj_set_height(b, SY(44));
    lv_obj_set_flex_grow(b, 1);
    lv_obj_set_style_radius(b, SMIN(10), 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(b, 1, 0);
    lv_obj_set_style_border_color(b, AMB_BORDER, 0);
    lv_obj_set_style_bg_color(b, AMB_CARD, LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, LV_STATE_PRESSED);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_set_style_pad_all(b, 0, 0);
    if (cb) lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t* l = lv_label_create(b);
    lv_label_set_text_fmt(l, "%s  %s", icon, text);
    lv_obj_set_style_text_font(l, &font_icon_16, 0);
    lv_obj_set_style_text_color(l, AMB_TEXT2, 0);
    lv_obj_center(l);
    return b;
}

// ── Queue drawer ────────────────────────────────────────────────────────────
static void ovBuildQueue(lv_obj_t* parent) {
    ov_queue = lv_obj_create(parent);
    lv_obj_set_size(ov_queue, SX(OV_DRAWER_W), SY(480));
    lv_obj_set_pos(ov_queue, SX(800 - OV_DRAWER_W), 0);
    lv_obj_set_style_bg_color(ov_queue, AMB_BG_DRAWER, 0);
    lv_obj_set_style_radius(ov_queue, 0, 0);
    lv_obj_set_style_border_width(ov_queue, 1, 0);
    lv_obj_set_style_border_side(ov_queue, LV_BORDER_SIDE_LEFT, 0);
    lv_obj_set_style_border_color(ov_queue, AMB_BORDER, 0);
    lv_obj_set_style_pad_all(ov_queue, 0, 0);
    lv_obj_set_scrollable(ov_queue, false);
    lv_obj_set_hidden(ov_queue, true);

    // Header
    lv_obj_t* head = lv_obj_create(ov_queue);
    lv_obj_set_size(head, SX(OV_DRAWER_W), SY(64));
    lv_obj_set_pos(head, 0, 0);
    lv_obj_set_style_bg_opa(head, LV_OPA_TRANSP, 0);
    lv_obj_set_style_radius(head, 0, 0);
    lv_obj_set_style_border_width(head, 1, 0);
    lv_obj_set_style_border_side(head, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_color(head, AMB_LINE, 0);
    lv_obj_set_style_pad_hor(head, SX(18), 0);
    lv_obj_set_style_pad_ver(head, 0, 0);
    lv_obj_set_scrollable(head, false);
    lv_obj_set_clickable(head, false);

    lv_obj_t* title = ambLabel(head, &font_text_20, AMB_TEXT, "Queue");
    lv_obj_align(title, LV_ALIGN_LEFT_MID, 0, SY(-10));

    ov_queue_sub = ambLabel(head, &font_text_12, AMB_TEXT3, "");
    lv_obj_align(ov_queue_sub, LV_ALIGN_LEFT_MID, 0, SY(12));

    lv_obj_t* x = ovCloseBtn(head, 40);
    lv_obj_align(x, LV_ALIGN_RIGHT_MID, 0, 0);

    // Rows
    ov_queue_list = lv_obj_create(ov_queue);
    lv_obj_set_size(ov_queue_list, SX(OV_DRAWER_W), SY(480 - 64 - 68));
    lv_obj_set_pos(ov_queue_list, 0, SY(64));
    lv_obj_set_style_bg_opa(ov_queue_list, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(ov_queue_list, 0, 0);
    lv_obj_set_style_radius(ov_queue_list, 0, 0);
    lv_obj_set_style_pad_all(ov_queue_list, 0, 0);
    lv_obj_set_style_pad_row(ov_queue_list, 0, 0);
    lv_obj_set_flex_flow(ov_queue_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_bg_color(ov_queue_list, AMB_BORDER, LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_opa(ov_queue_list, LV_OPA_60, LV_PART_SCROLLBAR);
    lv_obj_set_style_width(ov_queue_list, SX(4), LV_PART_SCROLLBAR);

    // Footer
    lv_obj_t* foot = lv_obj_create(ov_queue);
    lv_obj_set_size(foot, SX(OV_DRAWER_W), SY(68));
    lv_obj_set_pos(foot, 0, SY(480 - 68));
    lv_obj_set_style_bg_opa(foot, LV_OPA_TRANSP, 0);
    lv_obj_set_style_radius(foot, 0, 0);
    lv_obj_set_style_border_width(foot, 1, 0);
    lv_obj_set_style_border_side(foot, LV_BORDER_SIDE_TOP, 0);
    lv_obj_set_style_border_color(foot, AMB_LINE, 0);
    lv_obj_set_style_pad_hor(foot, SX(18), 0);
    lv_obj_set_style_pad_ver(foot, SY(12), 0);
    lv_obj_set_style_pad_column(foot, SX(10), 0);
    lv_obj_set_flex_flow(foot, LV_FLEX_FLOW_ROW);
    lv_obj_set_scrollable(foot, false);
    lv_obj_set_clickable(foot, false);

    ovPill(foot, AMB_IC_SHUFFLE, "Shuffle", [](lv_event_t*) {
        SonosDevice* d = sonos.getCurrentDevice();
        if (d) sonos.setShuffle(!d->shuffleMode);
    });
    // ── Clear ───────────────────────────────────────────────────────────────
    // Two taps. RemoveAllTracksFromQueue is irreversible and household-wide — it
    // empties the queue for everyone on that speaker, not just this panel — and
    // this button sits 10px from Shuffle in a drawer people are scrolling with a
    // finger. One stray tap should not be able to do that.
    //
    // Arming rather than a modal: a confirmation dialog over a drawer that is
    // itself over the player is two layers of overlay for one destructive verb,
    // and the label can say what the next tap will do just as clearly.
    ov_clear_btn = ovPill(foot, AMB_IC_X, "Clear", [](lv_event_t* e) {
        lv_obj_t* b = (lv_obj_t*)lv_event_get_target(e);
        lv_obj_t* l = lv_obj_get_child(b, 0);
        const bool armed = ov_clear_armed_ms &&
                           (millis() - ov_clear_armed_ms) < OV_CLEAR_ARM_MS;
        if (!armed) {
            ov_clear_armed_ms = millis();
            if (l) {
                lv_label_set_text(l, AMB_IC_X "  Sure?");
                lv_obj_set_style_text_color(l, AMB_ACCENT, 0);
            }
            lv_obj_set_style_border_color(b, AMB_ACCENT, 0);
            return;
        }
        ov_clear_armed_ms = 0;
        sonos.clearQueue();
        amberHideOverlay();
    });
}

static void ovFillQueue(void) {
    if (!ov_queue_list) return;

    // Disarm on every open. An arm left over from a previous visit would turn the
    // first tap of this one into a wipe.
    ov_clear_armed_ms = 0;
    if (ov_clear_btn && lv_obj_get_child_count(ov_clear_btn)) {
        lv_obj_t* l = lv_obj_get_child(ov_clear_btn, 0);
        lv_label_set_text_fmt(l, "%s  %s", AMB_IC_X, "Clear");
        lv_obj_set_style_text_color(l, AMB_TEXT2, 0);
        lv_obj_set_style_border_color(ov_clear_btn, AMB_BORDER, 0);
    }

    lv_obj_clean(ov_queue_list);

    SonosDevice* d = sonos.getCurrentDevice();
    if (!d || d->queueSize == 0) {
        lv_label_set_text(ov_queue_sub, d ? "Queue is empty" : "No speaker");
        return;
    }
    if (d->totalTracks > 0 && d->queueSize < d->totalTracks)
        lv_label_set_text_fmt(ov_queue_sub, "%d of %d tracks", d->queueSize, d->totalTracks);
    else
        lv_label_set_text_fmt(ov_queue_sub, "%d track%s", d->queueSize,
                              d->queueSize == 1 ? "" : "s");

    const int qsize = d->queueSize;   // latched once; the poller can zero it mid-build
    for (int i = 0; i < qsize; i++) {
        // Snapshot under deviceMutex, build from the copies. updateQueue() on the
        // polling task rewrites these Strings under this lock, and a String
        // assignment frees the buffer a c_str() just handed to LVGL. Same class
        // as the v2.1.1 fix; this reader was missed. Taken per row and released
        // before any LVGL call, because nothing here may hold the lock across one.
        String s_title, s_artist, s_duration;
        int trackNum = 0;
        bool haveRow = false;
        SemaphoreHandle_t dm = sonos.getDeviceMutex();
        if (dm && xSemaphoreTake(dm, pdMS_TO_TICKS(30)) == pdTRUE) {
            if (i < d->queueSize) {
                QueueItem* it = &d->queue[i];
                trackNum   = it->trackNumber;
                s_title    = it->title;
                s_artist   = it->artist;
                s_duration = it->duration;
                haveRow    = true;
            }
            xSemaphoreGive(dm);
        }
        if (!haveRow) break;

        const bool playing = (trackNum == d->currentTrackNumber);

        lv_obj_t* row = lv_button_create(ov_queue_list);
        lv_obj_set_size(row, SX(OV_DRAWER_W), SY(56));
        lv_obj_set_style_radius(row, 0, 0);
        lv_obj_set_style_shadow_width(row, 0, 0);
        lv_obj_set_style_bg_color(row, playing ? AMB_CARD : AMB_BG_DRAWER, 0);
        lv_obj_set_style_bg_color(row, AMB_CARD, LV_STATE_PRESSED);
        lv_obj_set_style_pad_hor(row, SX(18), 0);
        lv_obj_set_style_pad_ver(row, 0, 0);
        // The playing row carries a gold left edge, exactly as the canvas draws it.
        lv_obj_set_style_border_width(row, playing ? 3 : 0, 0);
        lv_obj_set_style_border_side(row, LV_BORDER_SIDE_LEFT, 0);
        lv_obj_set_style_border_color(row, AMB_ACCENT, 0);
        lv_obj_set_user_data(row, (void*)(intptr_t)trackNum);
        lv_obj_add_event_cb(row, [](lv_event_t* e) {
            int n = (int)(intptr_t)lv_obj_get_user_data((lv_obj_t*)lv_event_get_target(e));
            sonos.playQueueItem(n);
            amberHideOverlay();
        }, LV_EVENT_CLICKED, NULL);

        // The playing row swaps its track number for a play glyph.
        lv_obj_t* lead = lv_label_create(row);
        if (playing) {
            lv_label_set_text(lead, AMB_IC_PLAY);
            lv_obj_set_style_text_font(lead, &font_icon_16, 0);
            lv_obj_set_style_text_color(lead, AMB_ACCENT, 0);
        } else {
            lv_label_set_text_fmt(lead, "%d", trackNum);
            lv_obj_set_style_text_font(lead, &font_text_12, 0);
            lv_obj_set_style_text_color(lead, AMB_TEXT3, 0);
        }
        lv_obj_align(lead, LV_ALIGN_LEFT_MID, 0, 0);

        lv_obj_t* dur = nullptr;
        if (s_duration.length()) {
            dur = ambLabel(row, &font_text_12, AMB_TEXT3, s_duration.c_str());
            lv_obj_set_width(dur, SX(52));
            lv_label_set_long_mode(dur, LV_LABEL_LONG_CLIP);
            lv_obj_set_style_text_align(dur, LV_TEXT_ALIGN_RIGHT, 0);
            lv_obj_align(dur, LV_ALIGN_RIGHT_MID, 0, 0);
        }
        const int tw = OV_DRAWER_W - 36 - 26 - (dur ? 60 : 0);

        lv_obj_t* t = ambOneLine(row, &font_text_14, playing ? AMB_ACCENT : AMB_TEXT,
                                 s_title.c_str(), tw);
        lv_obj_align(t, LV_ALIGN_LEFT_MID, SX(26), SY(-9));

        lv_obj_t* a = ambOneLine(row, &font_text_12, AMB_TEXT3, s_artist.c_str(), tw);
        lv_obj_align(a, LV_ALIGN_LEFT_MID, SX(26), SY(11));
    }
}

// ── Rooms modal ─────────────────────────────────────────────────────────────
static void ovBuildRooms(lv_obj_t* parent) {
    ov_rooms = lv_obj_create(parent);
    lv_obj_set_size(ov_rooms, SX(OV_ROOMS_W), LV_SIZE_CONTENT);
    lv_obj_set_pos(ov_rooms, SX(OV_ROOMS_X), SY(OV_ROOMS_Y));
    lv_obj_set_style_bg_color(ov_rooms, AMB_MODAL, 0);
    lv_obj_set_style_radius(ov_rooms, SMIN(16), 0);
    lv_obj_set_style_border_width(ov_rooms, 1, 0);
    lv_obj_set_style_border_color(ov_rooms, AMB_BORDER, 0);
    lv_obj_set_style_pad_all(ov_rooms, 0, 0);
    lv_obj_set_style_max_height(ov_rooms, SY(400), 0);
    lv_obj_set_scrollable(ov_rooms, false);
    lv_obj_set_hidden(ov_rooms, true);

    lv_obj_t* head = lv_obj_create(ov_rooms);
    lv_obj_set_size(head, SX(OV_ROOMS_W), SY(58));
    lv_obj_set_pos(head, 0, 0);
    lv_obj_set_style_bg_opa(head, LV_OPA_TRANSP, 0);
    lv_obj_set_style_radius(head, 0, 0);
    lv_obj_set_style_border_width(head, 1, 0);
    lv_obj_set_style_border_side(head, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_color(head, AMB_LINE, 0);
    lv_obj_set_style_pad_hor(head, SX(20), 0);
    lv_obj_set_style_pad_ver(head, 0, 0);
    lv_obj_set_scrollable(head, false);
    lv_obj_set_clickable(head, false);

    lv_obj_t* t = ambLabel(head, &font_text_20, AMB_TEXT, "Rooms");
    lv_obj_align(t, LV_ALIGN_LEFT_MID, 0, 0);
    ov_rooms_title = t;
    lv_obj_t* x = ovCloseBtn(head, 38);
    lv_obj_align(x, LV_ALIGN_RIGHT_MID, 0, 0);

    ov_rooms_list = lv_obj_create(ov_rooms);
    lv_obj_set_size(ov_rooms_list, SX(OV_ROOMS_W), LV_SIZE_CONTENT);
    lv_obj_set_pos(ov_rooms_list, 0, SY(58));
    lv_obj_set_style_max_height(ov_rooms_list, SY(330), 0);
    lv_obj_set_style_bg_opa(ov_rooms_list, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(ov_rooms_list, 0, 0);
    lv_obj_set_style_radius(ov_rooms_list, 0, 0);
    lv_obj_set_style_pad_all(ov_rooms_list, SMIN(14), 0);
    lv_obj_set_style_pad_row(ov_rooms_list, SY(8), 0);
    lv_obj_set_flex_flow(ov_rooms_list, LV_FLEX_FLOW_COLUMN);
}

// Inline volume slider. user_data carries the device INDEX, so the callback can
// address a speaker that is not the selected one.
static void ovVolChanged(lv_event_t* e) {
    lv_obj_t* s = (lv_obj_t*)lv_event_get_target(e);
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    sonos.setDeviceVolume(idx, lv_slider_get_value(s));
}

static void ovFillRooms(void) {
    if (!ov_rooms_list) return;
    lv_obj_clean(ov_rooms_list);

    const int cnt = sonos.getDeviceCount();
    SonosDevice* cur = sonos.getCurrentDevice();

    for (int i = 0; i < cnt; i++) {
        SonosDevice* d = sonos.getDevice(i);
        if (!d) continue;
        const bool sel = (cur && d->ip == cur->ip);

        // Snapshot the device Strings before any LVGL call. roomName and
        // currentArtist are rewritten by discovery and the polling task under
        // deviceMutex, and a String assignment frees the buffer a c_str() just
        // handed to a label. isPlaying is a bool and ip is POD, so neither needs
        // the lock. Released immediately: nothing holds deviceMutex across LVGL.
        String s_room, s_artist;
        bool s_playing = false;
        SemaphoreHandle_t dm = sonos.getDeviceMutex();
        if (dm && xSemaphoreTake(dm, pdMS_TO_TICKS(30)) == pdTRUE) {
            s_room    = d->roomName;
            s_artist  = d->currentArtist;
            s_playing = d->isPlaying;
            xSemaphoreGive(dm);
        } else {
            s_room    = d->ip.toString();   // lock busy: show the address, never a torn String
            s_playing = d->isPlaying;
        }

        lv_obj_t* card = lv_obj_create(ov_rooms_list);
        lv_obj_set_size(card, lv_pct(100), SY(OV_ROW_H));
        lv_obj_set_style_bg_color(card, sel ? AMB_RAISED : AMB_MODAL, 0);
        lv_obj_set_style_radius(card, SMIN(12), 0);
        lv_obj_set_style_border_width(card, sel ? 1 : 0, 0);
        lv_obj_set_style_border_color(card, AMB_ACCENT_DIM, 0);
        lv_obj_set_style_pad_hor(card, SX(14), 0);
        lv_obj_set_style_pad_ver(card, 0, 0);
        lv_obj_set_scrollable(card, false);
        lv_obj_set_clickable(card, false);

        // Tapping the name selects the room; the slider is a separate target, so
        // the card itself must NOT be clickable or it would swallow slider drags.
        lv_obj_t* hit = lv_button_create(card);
        lv_obj_set_size(hit, SX(200), SY(OV_ROW_H));
        lv_obj_align(hit, LV_ALIGN_LEFT_MID, 0, 0);
        lv_obj_set_style_bg_opa(hit, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(hit, 0, 0);
        lv_obj_set_style_shadow_width(hit, 0, 0);
        lv_obj_set_style_pad_all(hit, 0, 0);
        lv_obj_set_user_data(hit, (void*)(intptr_t)i);
        lv_obj_add_event_cb(hit, [](lv_event_t* e) {
            int idx = (int)(intptr_t)lv_obj_get_user_data((lv_obj_t*)lv_event_get_target(e));
            sonos.selectDevice(idx);
            sonos.startTasks();
            amberHideOverlay();
        }, LV_EVENT_CLICKED, NULL);

        lv_obj_t* ico = ambLabel(hit, &font_icon_24, sel ? AMB_ACCENT : AMB_TEXT3,
                                AMB_IC_SPEAKER);
        lv_obj_align(ico, LV_ALIGN_LEFT_MID, 0, 0);

        lv_obj_t* name = ambOneLine(hit, &font_text_16, sel ? AMB_TEXT : AMB_TEXT2,
                                    s_room.c_str(), 160);
        lv_obj_align(name, LV_ALIGN_LEFT_MID, SX(34), SY(-9));

        // Green is reserved for live playback, per the canvas.
        char sub[96];
        if (s_playing && s_artist.length())
            snprintf(sub, sizeof(sub), "Playing · %s", s_artist.c_str());
        else
            snprintf(sub, sizeof(sub), "%s", s_playing ? "Playing" : "Idle");
        lv_obj_t* st = ambOneLine(hit, &font_text_12,
                                  s_playing ? AMB_LIVE : AMB_TEXT3, sub, 160);
        lv_obj_align(st, LV_ALIGN_LEFT_MID, SX(34), SY(11));

        // Battery (issue #165), just left of where the selected row's slider sits,
        // so the column holds whether or not a row has a slider.
        lv_obj_t* bat = batteryBadgeCreate(card, i);
        lv_obj_align(bat, LV_ALIGN_RIGHT_MID, SX(-(OV_SLIDER_W + 14)), 0);

        // ── Inline volume ───────────────────────────────────────────────────
        // Selected speaker only: see the note in ui_devices_screen.cpp. Every
        // other device's `volume` is the placeholder written at discovery, and a
        // slider jumps to wherever it is pressed, so an unselected row's control
        // would send a level nobody chose.
        if (!sel) continue;

        lv_obj_t* sl = lv_slider_create(card);
        lv_obj_set_size(sl, SX(OV_SLIDER_W), SY(6));
        lv_obj_align(sl, LV_ALIGN_RIGHT_MID, 0, 0);
        lv_slider_set_range(sl, 0, 100);
        lv_slider_set_value(sl, d->volume, LV_ANIM_OFF);
        lv_obj_set_style_bg_color(sl, AMB_GROOVE, LV_PART_MAIN);
        lv_obj_set_style_radius(sl, SMIN(3), LV_PART_MAIN);
        lv_obj_set_style_bg_color(sl, sel ? AMB_ACCENT : AMB_TEXT3, LV_PART_INDICATOR);
        lv_obj_set_style_radius(sl, SMIN(3), LV_PART_INDICATOR);
        lv_obj_set_style_bg_color(sl, sel ? AMB_ACCENT : AMB_TEXT3, LV_PART_KNOB);
        lv_obj_set_style_pad_all(sl, SMIN(6), LV_PART_KNOB);
        // RELEASED, not VALUE_CHANGED: the latter fires on every pixel of a drag
        // and would put a SOAP call on the command queue for each one.
        lv_obj_add_event_cb(sl, ovVolChanged, LV_EVENT_RELEASED, (void*)(intptr_t)i);
    }

    if (cnt == 0) {
        lv_obj_t* l = ambLabel(ov_rooms_list, &font_text_14, AMB_TEXT3,
                              "No speakers found - scan in Settings");
        lv_obj_set_width(l, lv_pct(100));
    }
}

// ── Sleep timer sheet (issue #173) ──────────────────────────────────────────
// The Rooms modal's frame around one of two bodies: five presets while no
// timer runs, or the minutes left with +15 and Turn off while one does.
//
// Presets, not a slider. It is used in the dark, half asleep, and one tap on
// "45" beats dragging a knob to exactly 45; +15 covers the in-between.
static const int kSleepPresetMin[] = { 15, 30, 45, 60, 90 };

static void ovSetHidden(lv_obj_t* o, bool hidden) {
    if (!o || lv_obj_is_hidden(o) == hidden) return;
    if (hidden) lv_obj_set_hidden(o, true);
    else        lv_obj_set_hidden(o, false);
}

static void ovSetText(lv_obj_t* l, const char* t) {
    if (l && strcmp(lv_label_get_text(l), t) != 0) lv_label_set_text(l, t);
}

static void ovSleepPick(lv_event_t* e) {
    sonos.setSleepTimer((int)(intptr_t)lv_event_get_user_data(e) * 60);
    amberHideOverlay();
}

// A bare flex container: no background, border or padding, not clickable.
static lv_obj_t* ovBox(lv_obj_t* parent, lv_flex_flow_t flow) {
    lv_obj_t* o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_size(o, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(o, flow);
    lv_obj_set_scrollable(o, false);
    lv_obj_set_clickable(o, false);
    return o;
}

// Raised, hairline-bordered, contents centred - presets, actions and chips.
static lv_obj_t* ovSleepBtn(lv_obj_t* parent, int h, int radius, lv_event_cb_t cb, void* ud) {
    lv_obj_t* b = lv_button_create(parent);
    lv_obj_set_height(b, SY(h));
    lv_obj_set_style_radius(b, SMIN(radius), 0);
    lv_obj_set_style_bg_color(b, AMB_RAISED, 0);
    lv_obj_set_style_border_width(b, 1, 0);
    lv_obj_set_style_border_color(b, AMB_BORDER, 0);
    lv_obj_set_style_border_color(b, AMB_ACCENT, LV_STATE_PRESSED);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_set_style_pad_all(b, 0, 0);
    lv_obj_set_flex_flow(b, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(b, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, ud);
    return b;
}

// ── Group picker (GROUP mode of the Rooms frame) ────────────────────────────
// Same frame as Rooms. One row per speaker: a check (filled for members), the name,
// a status line, and the speaker's volume when it is known. Tapping a row adds or
// removes that speaker from the selected speaker's group. The join/leave is a SOAP
// round trip, so it runs through uiOffloadStart() and the row shows "Joining..." or
// "Leaving..." until the topology confirms it (grouppick::RowPending), or "Failed".
//
// The selected speaker and the group's coordinator are locked: removing the room
// you control, or the one the group plays from, would drop the player's own
// context. Switch rooms with the pill instead.
#define OV_GRP_TICK_MS   500
#define OV_GRP_HEAL_MS   30000
#define OV_CHECK_D       26
#define OV_CHECK_DOT     10
#define OV_GRP_NAME_W    250

struct OvGrpRow {
    lv_obj_t* check;
    lv_obj_t* dot;
    lv_obj_t* sub;
    lv_obj_t* vol;
    int       idx;
    int       state;       // last painted (phase * 2 + shown member), -1 = nothing yet
    char      hint[96];    // status line when nothing is pending
};
static OvGrpRow  ov_grow[MAX_SONOS_DEVICES];
static grouppick::RowPending ov_gpend[MAX_SONOS_DEVICES];
static uint32_t  ov_gsig = 0;                 // layout signature of the rows built
static volatile bool     ov_gbusy = false;    // one join/leave task at a time
static volatile uint32_t ov_gbusy_since = 0;  // millis() | 1 while ov_gbusy is set

struct GrpJob { int idx; bool want; bool ok; };

static void ovGroupStop(void) {
    if (ov_grp_timer) { lv_timer_delete(ov_grp_timer); ov_grp_timer = nullptr; }
    ov_group_mode = false;
    ov_grow_n = 0;
}

static uint32_t ovGrpSignature(void) {
    const int cnt = sonos.getDeviceCount();
    uint32_t mask = 0;
    for (int i = 0; i < cnt && i < 32; i++) if (uiso::isMember(i)) mask |= (1u << i);
    uint32_t h = mask;
    h = h * 31u + (uint32_t)cnt;
    h = h * 31u + (uint32_t)(uiso::selectedIndex() + 1);
    h = h * 31u + (uint32_t)(uiso::coordinatorIndex() + 1);
    return h;
}

// Repaints the rows in place: check, status line, volume. Writes only on change.
static void ovGrpUpdate(uint32_t now) {
    for (int r = 0; r < ov_grow_n; r++) {
        OvGrpRow& row = ov_grow[r];
        grouppick::RowPending& pend = ov_gpend[row.idx];
        const bool member = uiso::isMember(row.idx);
        const grouppick::Phase ph = pend.update(now, member);
        const bool shown = (ph == grouppick::PENDING) ? pend.want : member;
        const int state = (int)ph * 2 + (shown ? 1 : 0);
        if (state != row.state) {
            row.state = state;
            lv_obj_set_style_bg_color(row.check, shown ? AMB_ACCENT : AMB_RAISED, 0);
            lv_obj_set_hidden(row.dot, !shown);
            const char* txt = row.hint;
            lv_color_t col = AMB_TEXT3;
            if (ph == grouppick::PENDING)        { txt = pend.want ? "Joining..." : "Leaving..."; col = AMB_ACCENT; }
            else if (ph == grouppick::CONFIRMED) { txt = pend.want ? "Joined" : "Removed";        col = AMB_LIVE; }
            else if (ph == grouppick::FAILED)    { txt = "Failed";                                col = AMB_TEXT3; }
            ovSetText(row.sub, txt);
            lv_obj_set_style_text_color(row.sub, col, 0);
        }
        char vol[8] = "";
        if (uiso::deviceVolumeKnown(row.idx)) snprintf(vol, sizeof(vol), "%d", uiso::deviceVolume(row.idx));
        ovSetText(row.vol, vol);
    }
}

static void ovGrpJobWork(void* a) {
    GrpJob* j = (GrpJob*)a;
    j->ok = j->want ? uiso::join(j->idx) : uiso::leave(j->idx);
    uiso::refreshTopology();
}

static void ovFillGroup(void);

static void ovGrpJobDone(void* a) {
    delete (GrpJob*)a;
    ov_gbusy = false;
    ov_gbusy_since = 0;
    if (ov_group_mode && ov_rooms && !lv_obj_is_hidden(ov_rooms)) {
        ovFillGroup();
        ovGrpUpdate(millis());
    }
}

static void ovGrpTap(lv_event_t* e) {
    const int idx = (int)(intptr_t)lv_obj_get_user_data((lv_obj_t*)lv_event_get_target(e));
    if (idx < 0 || idx >= MAX_SONOS_DEVICES || ov_gbusy) return;
    if (idx == uiso::selectedIndex() || idx == uiso::coordinatorIndex()) return;
    const bool want = !uiso::isMember(idx);
    GrpJob* job = new (std::nothrow) GrpJob{idx, want, false};
    if (!job) return;
    ov_gbusy = true;
    ov_gbusy_since = millis() | 1u;
    ov_gpend[idx].begin(millis(), want);
    if (!uiOffloadStart("GrpJoin", 8192, ovGrpJobWork, ovGrpJobDone, job)) {
        delete job;                         // nothing started: release the guard
        ov_gbusy = false;
        ov_gbusy_since = 0;
        ov_gpend[idx].reset();
    }
    ovGrpUpdate(millis());
}

static void ovGrpTick(lv_timer_t*) {
    if (!ov_group_mode || !ov_rooms || lv_obj_is_hidden(ov_rooms)) return;
    const uint32_t now = millis();
    // A job that never reports back would leave every row dead: heal after 30 s.
    if (ov_gbusy && (uint32_t)(now - ov_gbusy_since) >= OV_GRP_HEAL_MS) {
        ov_gbusy = false;
        ov_gbusy_since = 0;
    }
    if (ovGrpSignature() != ov_gsig) ovFillGroup();   // device count or membership changed
    ovGrpUpdate(now);
}

static void ovFillGroup(void) {
    if (!ov_rooms_list) return;
    lv_obj_clean(ov_rooms_list);
    ov_grow_n = 0;
    ov_gsig = ovGrpSignature();

    const int cnt = sonos.getDeviceCount();
    const int sel = uiso::selectedIndex();
    const int coord = uiso::coordinatorIndex();

    for (int i = 0; i < cnt && i < MAX_SONOS_DEVICES; i++) {
        SonosDevice* d = sonos.getDevice(i);
        if (!d) continue;
        // Strings are snapshotted under the device lock, as in ovFillRooms().
        String s_room, s_artist;
        bool s_playing = false;
        SemaphoreHandle_t dm = sonos.getDeviceMutex();
        if (dm && xSemaphoreTake(dm, pdMS_TO_TICKS(30)) == pdTRUE) {
            s_room    = d->roomName;
            s_artist  = d->currentArtist;
            s_playing = d->isPlaying;
            xSemaphoreGive(dm);
        } else {
            s_room    = d->ip.toString();
            s_playing = d->isPlaying;
        }
        const bool locked = (i == sel || i == coord);

        lv_obj_t* card = lv_obj_create(ov_rooms_list);
        lv_obj_set_size(card, lv_pct(100), SY(OV_ROW_H));
        lv_obj_set_style_bg_color(card, AMB_MODAL, 0);
        lv_obj_set_style_radius(card, SMIN(12), 0);
        lv_obj_set_style_border_width(card, locked ? 1 : 0, 0);
        lv_obj_set_style_border_color(card, AMB_ACCENT_DIM, 0);
        lv_obj_set_style_pad_hor(card, SX(14), 0);
        lv_obj_set_style_pad_ver(card, 0, 0);
        lv_obj_set_scrollable(card, false);
        if (locked) {
            lv_obj_set_clickable(card, false);
            lv_obj_set_style_opa(card, LV_OPA_60, 0);
        } else {
            lv_obj_set_style_bg_color(card, AMB_RAISED, LV_STATE_PRESSED);
            lv_obj_set_user_data(card, (void*)(intptr_t)i);
            lv_obj_add_event_cb(card, ovGrpTap, LV_EVENT_CLICKED, NULL);
        }

        OvGrpRow& row = ov_grow[ov_grow_n++];
        row.idx = i;
        row.state = -1;
        if (s_playing && s_artist.length()) snprintf(row.hint, sizeof(row.hint), "Playing · %s", s_artist.c_str());
        else snprintf(row.hint, sizeof(row.hint), "%s", locked ? (i == sel ? "Selected speaker" : "Group leader") : (s_playing ? "Playing" : "Idle"));

        row.check = lv_obj_create(card);
        lv_obj_remove_style_all(row.check);
        lv_obj_set_size(row.check, SMIN(OV_CHECK_D), SMIN(OV_CHECK_D));
        lv_obj_set_style_radius(row.check, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_opa(row.check, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(row.check, AMB_RAISED, 0);
        lv_obj_set_style_border_width(row.check, 1, 0);
        lv_obj_set_style_border_color(row.check, AMB_BORDER, 0);
        lv_obj_set_clickable(row.check, false);
        lv_obj_align(row.check, LV_ALIGN_LEFT_MID, 0, 0);
        row.dot = lv_obj_create(row.check);
        lv_obj_remove_style_all(row.dot);
        lv_obj_set_size(row.dot, SMIN(OV_CHECK_DOT), SMIN(OV_CHECK_DOT));
        lv_obj_set_style_radius(row.dot, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_opa(row.dot, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(row.dot, AMB_ON_ACCENT, 0);
        lv_obj_set_clickable(row.dot, false);
        lv_obj_center(row.dot);
        lv_obj_set_hidden(row.dot, true);

        lv_obj_t* name = ambOneLine(card, &font_text_16, AMB_TEXT, s_room.c_str(), OV_GRP_NAME_W);
        lv_obj_align(name, LV_ALIGN_LEFT_MID, SX(40), SY(-9));
        row.sub = ambOneLine(card, &font_text_12, AMB_TEXT3, row.hint, OV_GRP_NAME_W);
        lv_obj_align(row.sub, LV_ALIGN_LEFT_MID, SX(40), SY(11));
        row.vol = ambLabel(card, &font_text_14, AMB_TEXT2, "");
        lv_obj_align(row.vol, LV_ALIGN_RIGHT_MID, 0, 0);
    }

    if (ov_grow_n == 0) {
        lv_obj_t* l = ambLabel(ov_rooms_list, &font_text_14, AMB_TEXT3, "No speakers found - scan in Settings");
        lv_obj_set_width(l, lv_pct(100));
    }

    // Footer: the full Groups screen stays one tap away.
    lv_obj_t* adv = lv_button_create(ov_rooms_list);
    lv_obj_set_size(adv, lv_pct(100), SY(44));
    lv_obj_set_style_radius(adv, SMIN(10), 0);
    lv_obj_set_style_bg_opa(adv, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(adv, 1, 0);
    lv_obj_set_style_border_color(adv, AMB_BORDER, 0);
    lv_obj_set_style_bg_color(adv, AMB_CARD, LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(adv, LV_OPA_COVER, LV_STATE_PRESSED);
    lv_obj_set_style_shadow_width(adv, 0, 0);
    lv_obj_set_style_pad_all(adv, 0, 0);
    lv_obj_add_event_cb(adv, [](lv_event_t*) {
        amberHideOverlay();
        ev_groups(NULL);
    }, LV_EVENT_CLICKED, NULL);
    lv_obj_t* al = ambLabel(adv, &font_text_14, AMB_TEXT2, "Advanced groups");
    lv_obj_center(al);
}

static void ovBuildSleep(lv_obj_t* parent) {
    ov_sleep = lv_obj_create(parent);
    lv_obj_set_size(ov_sleep, SX(OV_ROOMS_W), LV_SIZE_CONTENT);
    lv_obj_set_pos(ov_sleep, SX(OV_ROOMS_X), SY(OV_SLEEP_Y));
    lv_obj_set_style_bg_color(ov_sleep, AMB_MODAL, 0);
    lv_obj_set_style_radius(ov_sleep, SMIN(16), 0);
    lv_obj_set_style_border_width(ov_sleep, 1, 0);
    lv_obj_set_style_border_color(ov_sleep, AMB_BORDER, 0);
    lv_obj_set_style_pad_all(ov_sleep, 0, 0);
    lv_obj_set_style_pad_row(ov_sleep, 0, 0);
    lv_obj_set_flex_flow(ov_sleep, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scrollable(ov_sleep, false);
    lv_obj_set_hidden(ov_sleep, true);

    // Header: title, who it stops, close.
    lv_obj_t* head = lv_obj_create(ov_sleep);
    lv_obj_set_size(head, lv_pct(100), SY(64));
    lv_obj_set_style_bg_opa(head, LV_OPA_TRANSP, 0);
    lv_obj_set_style_radius(head, 0, 0);
    lv_obj_set_style_border_width(head, 1, 0);
    lv_obj_set_style_border_side(head, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_color(head, AMB_LINE, 0);
    lv_obj_set_style_pad_hor(head, SX(20), 0);
    lv_obj_set_style_pad_ver(head, 0, 0);
    lv_obj_set_scrollable(head, false);
    lv_obj_set_clickable(head, false);

    lv_obj_t* t = ambLabel(head, &font_text_20, AMB_TEXT, "Sleep timer");
    lv_obj_align(t, LV_ALIGN_LEFT_MID, 0, SY(-9));
    ov_sleep_sub = ambCaption(head, AMB_TEXT3, "", 3);
    lv_obj_align(ov_sleep_sub, LV_ALIGN_LEFT_MID, 0, SY(13));
    lv_obj_t* x = ovCloseBtn(head, 38);
    lv_obj_align(x, LV_ALIGN_RIGHT_MID, 0, 0);

    // ── No timer: the presets ───────────────────────────────────────────────
    ov_sleep_pick = ovBox(ov_sleep, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_all(ov_sleep_pick, SMIN(18), 0);
    lv_obj_set_style_pad_row(ov_sleep_pick, SY(12), 0);

    lv_obj_t* row = ovBox(ov_sleep_pick, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(row, SX(10), 0);
    for (int m : kSleepPresetMin) {
        lv_obj_t* b = ovSleepBtn(row, 74, 12, ovSleepPick, (void*)(intptr_t)m);
        lv_obj_set_flex_grow(b, 1);
        lv_obj_set_flex_flow(b, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_style_pad_row(b, SY(2), 0);
        char n[4];
        snprintf(n, sizeof(n), "%d", m);
        ambLabel(b, &font_text_24, AMB_TEXT, n);
        ambLabel(b, &font_text_12, AMB_TEXT3, "min");
    }
    lv_obj_t* hint = ambLabel(ov_sleep_pick, &font_text_12, AMB_TEXT3,
                              "Set by voice or in the Sonos app? It shows up here too.");
    lv_obj_set_width(hint, lv_pct(100));
    lv_label_set_long_mode(hint, LV_LABEL_LONG_WRAP);

    // ── A timer running: minutes left, when it ends, +15, Turn off ──────────
    ov_sleep_armed = ovBox(ov_sleep, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_all(ov_sleep_armed, SMIN(18), 0);
    lv_obj_set_style_pad_row(ov_sleep_armed, SY(14), 0);
    lv_obj_set_hidden(ov_sleep_armed, true);

    lv_obj_t* top = ovBox(ov_sleep_armed, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(top, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_END);
    lv_obj_t* big = ovBox(top, LV_FLEX_FLOW_ROW);
    lv_obj_set_width(big, LV_SIZE_CONTENT);
    lv_obj_set_flex_align(big, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_END);
    lv_obj_set_style_pad_column(big, SX(8), 0);
    ov_sleep_left = ambLabel(big, &font_text_48, AMB_ACCENT, "--");
    lv_obj_t* unit = ambLabel(big, &font_text_16, AMB_TEXT2, "min left");
    lv_obj_set_style_pad_bottom(unit, SY(8), 0);
    ov_sleep_at = ambLabel(top, &font_text_14, AMB_TEXT3, "");
    lv_obj_set_style_pad_bottom(ov_sleep_at, SY(10), 0);

    lv_obj_t* acts = ovBox(ov_sleep_armed, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(acts, SX(10), 0);
    lv_obj_t* plus = ovSleepBtn(acts, 44, 22, [](lv_event_t*) {
        sonos.setSleepTimer(sleep_timer::extend(sonos.sleepTimerRemaining(), 15 * 60));
        amberRefreshSleep();
    }, nullptr);
    lv_obj_set_width(plus, LV_SIZE_CONTENT);
    lv_obj_set_style_pad_hor(plus, SX(18), 0);
    lv_obj_t* pl = ambLabel(plus, &font_icon_16, AMB_TEXT, "");
    lv_label_set_text_fmt(pl, "%s 15 min", AMB_IC_PLUS);
    lv_obj_t* off = ovSleepBtn(acts, 44, 22, [](lv_event_t*) {
        sonos.setSleepTimer(0);
        amberHideOverlay();
    }, nullptr);
    lv_obj_set_width(off, LV_SIZE_CONTENT);
    lv_obj_set_style_pad_hor(off, SX(18), 0);
    ambLabel(off, &font_text_14, AMB_TEXT, "Turn off");

    lv_obj_t* chg = ovBox(ov_sleep_armed, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(chg, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(chg, SX(8), 0);
    ambLabel(chg, &font_text_12, AMB_TEXT3, "Change to");
    for (int m : kSleepPresetMin) {
        lv_obj_t* b = ovSleepBtn(chg, 32, 16, ovSleepPick, (void*)(intptr_t)m);
        lv_obj_set_width(b, SX(50));
        lv_obj_set_style_bg_opa(b, LV_OPA_TRANSP, 0);
        char n[4];
        snprintf(n, sizeof(n), "%d", m);
        ambLabel(b, &font_text_14, AMB_TEXT2, n);
    }
}

// Scrim tint: a near-black a shade warmer than AMB_BG, used only here.
#define AMB_OVERLAY_SCRIM_HEX 0x060605
// ── Public API ──────────────────────────────────────────────────────────────
void amberBuildOverlays(lv_obj_t* screen) {
    // The scrim dims the player and swallows taps outside the panels, so tapping
    // the background dismisses — which is how the canvas behaves.
    ov_scrim = lv_obj_create(screen);
    lv_obj_set_size(ov_scrim, SX(800), SY(480));
    lv_obj_set_pos(ov_scrim, 0, 0);
    lv_obj_set_style_bg_color(ov_scrim, lv_color_hex(AMB_OVERLAY_SCRIM_HEX), 0);
    lv_obj_set_style_bg_opa(ov_scrim, 160, 0);
    lv_obj_set_style_border_width(ov_scrim, 0, 0);
    lv_obj_set_style_radius(ov_scrim, 0, 0);
    lv_obj_set_scrollable(ov_scrim, false);
    lv_obj_set_clickable(ov_scrim, true);
    lv_obj_set_hidden(ov_scrim, true);
    lv_obj_add_event_cb(ov_scrim, [](lv_event_t*) { amberHideOverlay(); },
                        LV_EVENT_CLICKED, NULL);

    ovBuildQueue(screen);
    ovBuildRooms(screen);
    ovBuildSleep(screen);
    ov_owner = screen;
    lv_obj_add_event_cb(screen, ov_deleted, LV_EVENT_DELETE, nullptr);

    // Close on every (re)entry to the player. The scrim and the close button were
    // the only dismissal paths, so leaving via the screensaver or Settings and
    // coming back landed you on the player with a stale panel still over it.
    lv_obj_add_event_cb(screen, [](lv_event_t* e) {
        if (lv_event_get_code(e) == LV_EVENT_SCREEN_LOADED) amberHideOverlay();
    }, LV_EVENT_SCREEN_LOADED, nullptr);
}

bool amberShowQueue(void) {
    if (!ov_queue || !ov_scrim) return false;
    // Mutually exclusive. In practice the scrim makes the other trigger
    // unreachable while one is open, but nothing enforces that, and two stacked
    // panels would be a confusing way to find out.
    if (ov_rooms) lv_obj_set_hidden(ov_rooms, true);
    if (ov_sleep) lv_obj_set_hidden(ov_sleep, true);
    ovGroupStop();
    ovFillQueue();
    lv_obj_set_hidden(ov_scrim, false);
    lv_obj_set_hidden(ov_queue, false);
    lv_obj_move_foreground(ov_scrim);
    lv_obj_move_foreground(ov_queue);
    return true;
}

bool amberShowRooms(void) {
    if (!ov_rooms || !ov_scrim) return false;
    if (ov_queue) lv_obj_set_hidden(ov_queue, true);
    if (ov_sleep) lv_obj_set_hidden(ov_sleep, true);
    ovGroupStop();
    ovSetText(ov_rooms_title, "Rooms");
    ovFillRooms();
    lv_obj_set_hidden(ov_scrim, false);
    lv_obj_set_hidden(ov_rooms, false);
    lv_obj_move_foreground(ov_scrim);
    lv_obj_move_foreground(ov_rooms);
    return true;
}

bool amberShowGroup(void) {
    if (!ov_rooms || !ov_scrim || !ov_rooms_title) return false;
    if (ov_queue) lv_obj_set_hidden(ov_queue, true);
    if (ov_sleep) lv_obj_set_hidden(ov_sleep, true);
    ov_group_mode = true;
    ovSetText(ov_rooms_title, "Speakers");
    for (int i = 0; i < MAX_SONOS_DEVICES; i++) ov_gpend[i].reset();
    ovFillGroup();
    ovGrpUpdate(millis());
    if (!ov_grp_timer) ov_grp_timer = lv_timer_create(ovGrpTick, OV_GRP_TICK_MS, nullptr);
    lv_obj_set_hidden(ov_scrim, false);
    lv_obj_set_hidden(ov_rooms, false);
    lv_obj_move_foreground(ov_scrim);
    lv_obj_move_foreground(ov_rooms);
    return true;
}

void amberRefreshQueue(void) {
    // ev_queue() requests a windowed fetch and opens the drawer immediately, so
    // the drawer is filled from whatever was cached at that moment. The fetch
    // lands asynchronously on the Sonos task; the only existing refresh hook is
    // gated on scr_queue being the ACTIVE screen, which it never is under Amber
    // because the drawer floats over scr_main. Without this the drawer showed
    // "Queue is empty" until it was closed and reopened.
    if (!ov_queue || lv_obj_is_hidden(ov_queue)) return;
    ovFillQueue();
}

void amberHideOverlay(void) {
    ovGroupStop();
    if (ov_scrim) lv_obj_set_hidden(ov_scrim, true);
    if (ov_queue) lv_obj_set_hidden(ov_queue, true);
    if (ov_rooms) lv_obj_set_hidden(ov_rooms, true);
    if (ov_sleep) lv_obj_set_hidden(ov_sleep, true);
}

bool amberOverlayOpen(void) {
    return ov_scrim && !lv_obj_is_hidden(ov_scrim);
}

bool amberSleepStopTime(char* out, size_t n, int secs_left) {
    time_t now = time(nullptr);
    // Before NTP has synced, time() is 1970 plus uptime - not a clock to read.
    if (!out || n == 0 || secs_left <= 0 || now < 1600000000) return false;
    now += secs_left;
    struct tm tmv;
    localtime_r(&now, &tmv);
    strftime(out, n, clock_12h ? "%I:%M %p" : "%H:%M", &tmv);
    if (clock_12h && out[0] == '0') memmove(out, out + 1, strlen(out));   // "9:15 PM"
    return true;
}

void amberRefreshSleep(void) {
    if (!ov_sleep || lv_obj_is_hidden(ov_sleep)) return;
    const int left = sonos.sleepTimerRemaining();
    const bool armed = left > 0;
    ovSetHidden(ov_sleep_pick, armed);
    ovSetHidden(ov_sleep_armed, !armed);
    if (!armed) return;

    char buf[40];
    snprintf(buf, sizeof(buf), "%d", sleep_timer::minutesLeft(left));
    ovSetText(ov_sleep_left, buf);
    char at[16];
    if (amberSleepStopTime(at, sizeof(at), left)) snprintf(buf, sizeof(buf), "Music stops at %s", at);
    else                                          buf[0] = '\0';
    ovSetText(ov_sleep_at, buf);
}

bool amberShowSleep(void) {
    if (!ov_sleep || !ov_scrim) return false;
    if (ov_queue) lv_obj_set_hidden(ov_queue, true);
    if (ov_rooms) lv_obj_set_hidden(ov_rooms, true);
    ovGroupStop();
    // A timer may have been set or changed in the Sonos app since the last read.
    // Ask now; the button's one-second tick redraws the sheet when it lands.
    sonos.refreshSleepTimer();

    // Name everything it stops. The timer belongs to the group, so a grouped
    // room stops its partners too, and that should not be a surprise.
    char sub[64] = "";
    if (SonosDevice* d = sonos.getCurrentDevice()) {
        // Snapshot roomName, for uniformity with ovFillQueue/ovFillRooms above.
        //
        // Not a live race, unlike those two: roomName's only writers are in
        // sonos_discovery.cpp, and discoverDevices() runs on this same task
        // (both call sites are LVGL callbacks), so it cannot interleave. The
        // one off-task writer is tryLoadCachedDevice() on deferredDiscoveryTask,
        // but currentDeviceIndex is still -1 then, so getCurrentDevice() returns
        // nullptr and this block never runs. Snapshotting anyway costs nothing
        // and means every reader in this file follows one rule.
        String s_room;
        int    others = 0;
        SemaphoreHandle_t dm = sonos.getDeviceMutex();
        if (dm && xSemaphoreTake(dm, pdMS_TO_TICKS(30)) == pdTRUE) {
            s_room = d->roomName;
            others = d->groupMemberCount > 1 ? d->groupMemberCount - 1 : 0;
            xSemaphoreGive(dm);
        } else {
            s_room = d->ip.toString();   // never return: the sheet is already up
            others = d->groupMemberCount > 1 ? d->groupMemberCount - 1 : 0;
        }
        if (others > 0) snprintf(sub, sizeof(sub), "Stops %s + %d", s_room.c_str(), others);
        else            snprintf(sub, sizeof(sub), "Stops %s", s_room.c_str());
        for (char* c = sub; *c; c++) *c = (char)toupper((unsigned char)*c);
    }
    ovSetText(ov_sleep_sub, sub);

    lv_obj_set_hidden(ov_scrim, false);
    lv_obj_set_hidden(ov_sleep, false);
    lv_obj_move_foreground(ov_scrim);
    lv_obj_move_foreground(ov_sleep);
    amberRefreshSleep();
    return true;
}
