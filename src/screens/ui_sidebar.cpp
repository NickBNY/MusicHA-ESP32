/**
 * Settings Sidebar — shared navigation frame for every settings screen.
 *
 * Creates the left rail and returns the content area the caller fills.
 *
 * Coordinates are authored in 800x480 design space and wrapped in SX/SY/SMIN
 * (ui_scale.h) → identity on 4", auto-scaling on larger panels. Because this
 * frame is shared by every settings screen, changing it here changes all of them.
 *
 * ── Now-playing dock (from the "SonosESP Amber" design canvas) ─────────────
 * The rail and content sit above a 56px dock pinned to the bottom edge, so
 * transport control is never lost while a setting is being changed — previously
 * you had to leave Settings entirely to pause. The dock spans the full width
 * beneath both columns, which is why the content area is now 424 tall rather
 * than 480; every screen's list height already derives from SETTINGS_CONTENT_H,
 * so that shortening lands everywhere without touching the screens.
 *
 * The rail also widened 180 → 216 to fit the item labels without truncation,
 * and the firmware version moved from a lone line at the rail's foot up under
 * the "Settings" title, where the dock now sits.
 *
 * Palette is unchanged: this is the canvas's LAYOUT applied to the project's
 * existing COL_* tokens, not its warm repaint. Amber's palette stays with the
 * Amber theme (amber.h).
 */

#include "ui_common.h"
#include "clock_screen.h"
#include "ui_fonts.h"
#include "amber_icons.h"
#include "amber.h"
#include "ui_settings_card.h"
#include "ui_idle.h"
#include "ui_text_cache.h"
#include "reboot_log.h"
#include "display_driver.h"
#include "recents.h"

// ── Frame geometry, 800x480 design space ────────────────────────────────────
#define SB_RAIL_W     216
#define SB_DOCK_H     (480 - SETTINGS_CONTENT_H)   // 56
#define SB_ITEM_H     38     // 42 before the Restart button took the rail's foot
#define SB_ITEM_GAP   1
#define SB_ITEM_TOP   66

// Restart button at the foot of the rail: 8 items end at y = 66 + 8 * 39 = 378.
#define SB_RESTART_Y  384
#define SB_RESTART_H  34
// ── Restart (shared by the rail sheet and Settings > General > Restart) ─────
// The quiesce is the one the OTA path uses: a task caught mid-SDIO leaves the C6 in
// a state the next boot has to recover from. The backlight goes off BEFORE the
// reset: between esp_restart() and the boot screen's first paint the LCD sits in its
// power-on state, which is a flat blue field. LVGL task only. Never returns.
void uiRestartNow(const char* why) {
    Serial.printf("[MAIN] Restart requested from Settings (%s)\n", why ? why : "?");
    // NVS: every write path commits per call (Preferences), so nothing is half-written.
    // recentsTick() pushes the recents ring if its write gap allows; the last source
    // is saved by mainAppTask itself, which is this task.
    recentsTick();
    rebootNoteCause(reboot_log::CAUSE_USER);
    sonos.suspendTasks();
    display_set_brightness(0);
    vTaskDelay(pdMS_TO_TICKS(150));
    ESP.restart();
}
// ── Restart sheet: first tap on the rail's Restart opens it, second tap restarts ──
static lv_obj_t*   s_rs_sheet = nullptr;
static lv_timer_t* s_rs_timer = nullptr;
static void restartSheetClose() {
    if (s_rs_timer) { lv_timer_delete(s_rs_timer); s_rs_timer = nullptr; }
    if (s_rs_sheet) { lv_obj_delete(s_rs_sheet); s_rs_sheet = nullptr; }
}
static void restartSheetOpen() {
    if (s_rs_sheet) return;
    s_rs_sheet = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(s_rs_sheet);
    lv_obj_set_size(s_rs_sheet, lv_pct(100), lv_pct(100));
    lv_obj_set_style_bg_color(s_rs_sheet, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_rs_sheet, LV_OPA_60, 0);
    lv_obj_add_flag(s_rs_sheet, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_rs_sheet, [](lv_event_t*) { restartSheetClose(); }, LV_EVENT_CLICKED, NULL);
    lv_obj_t* card = lv_obj_create(s_rs_sheet);
    lv_obj_set_size(card, SX(360), SY(210));
    lv_obj_center(card);
    lv_obj_set_style_bg_color(card, AMB_CARD, 0);
    lv_obj_set_style_border_width(card, 1, 0);
    lv_obj_set_style_border_color(card, AMB_BORDER, 0);
    lv_obj_set_style_radius(card, 16, 0);
    lv_obj_set_style_pad_all(card, SMIN(12), 0);
    lv_obj_set_scrollable(card, false);
    lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE);       // a tap on the card is not "outside"
    lv_obj_t* t = lv_label_create(card);
    lv_label_set_text(t, "Restart now?");
    lv_obj_set_style_text_font(t, &font_text_20, 0);
    lv_obj_set_style_text_color(t, AMB_TEXT, 0);
    lv_obj_align(t, LV_ALIGN_TOP_MID, 0, 0);
    lv_obj_t* sub = lv_label_create(card);
    lv_label_set_text(sub, "Tap again within 5 s. Wi-Fi and speakers reconnect by themselves.");
    lv_obj_set_width(sub, lv_pct(100));
    lv_label_set_long_mode(sub, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_align(sub, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(sub, &font_text_14, 0);
    lv_obj_set_style_text_color(sub, AMB_TEXT2, 0);
    lv_obj_align(sub, LV_ALIGN_TOP_MID, 0, SY(32));
    lv_obj_t* go = lv_button_create(card);
    lv_obj_set_size(go, SX(300), SY(64));
    lv_obj_align(go, LV_ALIGN_BOTTOM_MID, 0, -SY(34));
    lv_obj_set_style_bg_color(go, AMB_ACCENT, 0);
    lv_obj_set_style_radius(go, 16, 0);
    lv_obj_set_style_shadow_width(go, 0, 0);
    lv_obj_t* gl = lv_label_create(go);
    lv_label_set_text(gl, "Restart");
    lv_obj_set_style_text_font(gl, &font_text_20, 0);
    lv_obj_set_style_text_color(gl, AMB_ON_ACCENT, 0);
    lv_obj_center(gl);
    lv_obj_add_event_cb(go, [](lv_event_t* e) {
        lv_obj_t* b = (lv_obj_t*)lv_event_get_target(e);
        lv_obj_t* l = lv_obj_get_child(b, 0);
        if (l) lv_label_set_text(l, "Restarting...");
        lv_refr_now(NULL);                 // paint it before the screen goes dark
        uiRestartNow("rail");
    }, LV_EVENT_CLICKED, NULL);
    lv_obj_t* cancel = lv_button_create(card);
    lv_obj_set_size(cancel, SX(120), SY(30));
    lv_obj_align(cancel, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_bg_opa(cancel, LV_OPA_TRANSP, 0);
    lv_obj_set_style_shadow_width(cancel, 0, 0);
    lv_obj_t* cl = lv_label_create(cancel);
    lv_label_set_text(cl, "Cancel");
    lv_obj_set_style_text_font(cl, &font_text_14, 0);
    lv_obj_set_style_text_color(cl, AMB_TEXT3, 0);
    lv_obj_center(cl);
    lv_obj_add_event_cb(cancel, [](lv_event_t*) { restartSheetClose(); }, LV_EVENT_CLICKED, NULL);
    // Not confirmed in time: the sheet goes away on its own.
    s_rs_timer = lv_timer_create([](lv_timer_t*) { s_rs_timer = nullptr; restartSheetClose(); },
                                 RESTART_SHEET_MS, NULL);
    lv_timer_set_repeat_count(s_rs_timer, 1);
}
// ── Dock registry ───────────────────────────────────────────────────────────
// One dock is built per settings screen (there are eight), but only the one on
// the active screen is worth refreshing. A single shared timer walks the list
// and updates that one; nothing here runs while the player is on screen.
#define SB_MAX_DOCKS 12

typedef struct {
    lv_obj_t* screen;
    lv_obj_t* title;
    lv_obj_t* meta;
    lv_obj_t* play_icon;
    lv_obj_t* art;        // album artwork, when there is any
    lv_obj_t* art_note;   // the music-note placeholder behind it
    String    art_track;  // what `art` was last invalidated for
} SbDock;

static SbDock      sb_docks[SB_MAX_DOCKS];
static uint8_t     sb_dock_count = 0;
static lv_timer_t* sb_dock_timer = nullptr;

// Writing one dock from the current player state. Split out of the timer so a
// screen can fill its own dock the instant it loads: each settings screen builds
// its OWN dock, so moving General -> Speakers -> Display used to show a blank
// dock that only populated on the next 500ms tick. That read as the footer
// reloading on every navigation.
// lv_label_set_text() re-lays-out and invalidates its label even when the text is
// identical, and the dock refreshes twice a second whether or not anything changed.
// Comparing first turns a steady dock into zero redraws.
static void setIfChanged(lv_obj_t* label, const char* text) {
    ui_text::setTextIfChanged(label, text);
}

static void sbDockWrite(SbDock& d) {
    if (!d.title) return;

    SonosDevice* dev = sonos.getCurrentDevice();

    // Snapshot the Strings under deviceMutex, then do every LVGL call outside it
    // — the same contract updateUI() and updateNextTrackUI() already follow.
    // This runs on a 500ms timer, so it used to read currentTrack/currentArtist/
    // roomName straight out of the shared slot while the polling task was
    // reassigning them; a String assignment frees the buffer c_str() just handed
    // to LVGL. Never hold the lock across an LVGL call.
    String track, artist, room;
    // The glyph follows the speaker's own transport state; the dock button greys with the link.
    const TransportView tv = transportUiView();
    transportUiSetDisabled(lv_obj_get_parent(d.play_icon), tv.linkDown);
    if (dev) {
        if (xSemaphoreTake(sonos.getDeviceMutex(), pdMS_TO_TICKS(30))) {
            track   = dev->currentTrack;
            artist  = dev->currentArtist;
            room    = dev->roomName;
            
            xSemaphoreGive(sonos.getDeviceMutex());
        } else {
            return;   // polling is mid-write; the next tick is 500ms away
        }
    }
    const bool have = track.length() > 0;

    if (have) {
        setIfChanged(d.title, track.c_str());
        if (artist.length() && room.length()) {
            String meta = artist + " · " + room;
            setIfChanged(d.meta, meta.c_str());
        } else if (room.length()) {
            setIfChanged(d.meta, room.c_str());
        } else {
            setIfChanged(d.meta, artist.c_str());
        }
        setIfChanged(d.play_icon, tv.pause ? AMB_IC_PAUSE : AMB_IC_PLAY);
    } else {
        setIfChanged(d.title, "Not Playing");
        setIfChanged(d.meta, room.length() ? room.c_str() : "No speaker selected");
        setIfChanged(d.play_icon, AMB_IC_PLAY);
    }

    // ── Artwork ─────────────────────────────────────────────────────────────
    // art_dsc points at art_buffer, a single PSRAM allocation made once and never
    // freed, so a second lv_image on it cannot dangle. What it CAN do is show the
    // previous track's pixels: the descriptor pointer never changes, so LVGL has
    // no way to know the contents did. Invalidate when the track name changes.
    if (!d.art) return;
    const bool art_ok = have && art_dsc.data != nullptr;
    if (art_ok) {
        if (d.art_track != track) {
            d.art_track = track;
            // Re-binding is what refreshes it: the descriptor POINTER never
            // changes, so LVGL has no way to notice new pixels behind it.
            lv_image_set_src(d.art, &art_dsc);
            lv_obj_invalidate(d.art);
        }
        lv_obj_set_hidden(d.art, false);
        if (d.art_note) lv_obj_set_hidden(d.art_note, true);
    } else {
        d.art_track = "";
        lv_obj_set_hidden(d.art, true);
        if (d.art_note) lv_obj_set_hidden(d.art_note, false);
    }
}

static void sbDockTick(lv_timer_t* self) {
    lv_obj_t* active = lv_screen_active();
    for (uint8_t i = 0; i < sb_dock_count; i++) {
        if (sb_docks[i].screen != active) continue;
        sbDockWrite(sb_docks[i]);
        return;   // only ever one active screen
    }
    // No dock screen is showing (player or another theme is up): nothing to
    // refresh. Drop the timer; the next dock screen's SCREEN_LOADED recreates it.
    lv_timer_delete(self);
    sb_dock_timer = nullptr;
}
// Create the refresh timer if absent. Called when a dock screen has loaded.
static void sbDockTimerEnsure() {
    static bool idle_attached = false;
    if (!sb_dock_timer) sb_dock_timer = lv_timer_create(sbDockTick, 500, nullptr);
    if (!idle_attached) { ui_idle::attach(&sb_dock_timer); idle_attached = true; }
}

// A settings screen is never deleted in normal operation, but themeSet() and any
// future rebuild would leave dangling rows behind. Drop the screen's entry.
static void sbDockScreenDeleted(lv_event_t* e) {
    lv_obj_t* scr = (lv_obj_t*)lv_event_get_target(e);
    for (uint8_t i = 0; i < sb_dock_count; i++) {
        if (sb_docks[i].screen != scr) continue;
        sb_docks[i] = sb_docks[--sb_dock_count];
        return;
    }
}

// Small round icon button used by the dock's transport pair.
static lv_obj_t* dockBtn(lv_obj_t* parent, const char* glyph, lv_color_t col,
                         lv_event_cb_t cb) {
    lv_obj_t* b = lv_button_create(parent);
    lv_obj_set_size(b, SMIN(40), SMIN(40));
    lv_obj_set_style_radius(b, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(b, AMB_BORDER, 0);
    lv_obj_set_style_bg_color(b, AMB_BORDER, LV_STATE_PRESSED);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_set_style_border_width(b, 0, 0);
    lv_obj_set_style_pad_all(b, 0, 0);
    if (cb) lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t* ico = lv_label_create(b);
    lv_label_set_text(ico, glyph);
    lv_obj_set_style_text_font(ico, &font_icon_16, 0);
    lv_obj_set_style_text_color(ico, col, 0);
    lv_obj_center(ico);
    return b;
}

static void buildDock(lv_obj_t* screen) {
    if (sb_dock_count >= SB_MAX_DOCKS) return;

    lv_obj_t* dock = lv_obj_create(screen);
    lv_obj_set_size(dock, SX(800), SY(SB_DOCK_H));
    lv_obj_set_pos(dock, 0, SY(SETTINGS_CONTENT_H));
    lv_obj_set_style_bg_color(dock, AMB_PANEL, 0);
    lv_obj_set_style_radius(dock, 0, 0);
    lv_obj_set_style_border_width(dock, 1, 0);
    lv_obj_set_style_border_side(dock, LV_BORDER_SIDE_TOP, 0);
    lv_obj_set_style_border_color(dock, AMB_CARD, 0);
    lv_obj_set_style_pad_hor(dock, SX(16), 0);
    lv_obj_set_style_pad_ver(dock, 0, 0);
    lv_obj_set_scrollable(dock, false);
    lv_obj_set_clickable(dock, false);

    // The artwork tile: the real album art when there is any, a music-note glyph
    // otherwise. Both live in the same 40px box and are swapped by sbDockWrite().
    lv_obj_t* tile = lv_obj_create(dock);
    lv_obj_set_size(tile, SMIN(40), SMIN(40));
    lv_obj_align(tile, LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_set_style_bg_color(tile, AMB_CARD, 0);
    lv_obj_set_style_radius(tile, SMIN(6), 0);
    lv_obj_set_style_border_width(tile, 0, 0);
    lv_obj_set_style_pad_all(tile, 0, 0);
    lv_obj_set_scrollable(tile, false);
    lv_obj_set_clickable(tile, false);
    lv_obj_set_style_clip_corner(tile, true, 0);

    lv_obj_t* note = lv_label_create(tile);
    lv_label_set_text(note, AMB_IC_MUSIC);
    lv_obj_set_style_text_font(note, &font_icon_24, 0);
    lv_obj_set_style_text_color(note, AMB_TEXT3, 0);
    lv_obj_center(note);

    // The decoded art is ART_PX square; scale it into the 40px tile. Scaling
    // means no rounded clip mask (see the issue #89 note in ui_common.h), which
    // is why the TILE carries the radius and clips its child instead.
    // NO src yet. art_dsc is all zeroes until the first artwork is decoded, and
    // binding it here made LVGL cache an unusable descriptor for that pointer —
    // which is why the tile came up as an empty grey box even once art existed.
    // sbDockWrite() binds it when there is something to show.
    lv_obj_t* art = lv_image_create(tile);
    lv_image_set_scale(art, (LV_SCALE_NONE * SMIN(40)) / ART_PX);
    lv_obj_set_size(art, SMIN(40), SMIN(40));
    lv_obj_center(art);
    lv_obj_set_hidden(art, true);

    // Right-hand controls first, so the text block can claim what is left.
    //
    // There WAS a "Now playing" pill here. It was a third way to do the same
    // thing — the rail's close button and a tap on the player both already
    // return you there — and it was static text taking 120px the track title
    // could use. Transport is what the dock is for.
    lv_obj_t* b_next = dockBtn(dock, AMB_IC_NEXT, AMB_TEXT3, ev_next);
    lv_obj_align(b_next, LV_ALIGN_RIGHT_MID, 0, 0);

    lv_obj_t* b_play = dockBtn(dock, AMB_IC_PAUSE, AMB_ACCENT, ev_play);
    transportUiStyleOnly(b_play);
    lv_obj_align(b_play, LV_ALIGN_RIGHT_MID, -SX(46), 0);

    const int text_w = 800 - 32 - 40 - 14 - 92 - 14;   // dock minus tile and controls

    lv_obj_t* title = lv_label_create(dock);
    lv_label_set_text(title, "Not Playing");
    lv_obj_set_pos(title, SX(54), SY(10));
    lv_obj_set_width(title, SX(text_w));
    lv_label_set_long_mode(title, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_font(title, &font_text_14, 0);
    // Bound the height, or LONG_DOT wraps instead of ellipsising (LVGL 9.6 — this
    // is the UNBOUNDED_DOT rule ui_lint carries a baseline for). The dock is 56px
    // with the title at y=10 and meta at y=30, so a title over ~81 characters took
    // a second line and landed on top of the meta line — on all eight settings
    // screens. One line high is what a single-line dock row wants anyway.
    lv_obj_set_height(title, lv_font_get_line_height(&font_text_14));
    lv_obj_set_style_text_color(title, AMB_TEXT, 0);

    lv_obj_t* meta = lv_label_create(dock);
    lv_label_set_text(meta, "");
    lv_obj_set_pos(meta, SX(54), SY(30));
    lv_obj_set_width(meta, SX(text_w));
    lv_label_set_long_mode(meta, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_font(meta, &font_text_12, 0);
    lv_obj_set_height(meta, lv_font_get_line_height(&font_text_12));
    lv_obj_set_style_text_color(meta, AMB_TEXT3, 0);

    sb_docks[sb_dock_count] = { screen, title, meta, lv_obj_get_child(b_play, 0),
                                art, note, String() };
    // Fill it the moment the screen appears, so navigating between settings pages
    // does not flash an empty footer for up to half a second.
    lv_obj_add_event_cb(screen, [](lv_event_t* e) {
        if (lv_event_get_code(e) != LV_EVENT_SCREEN_LOADED) return;
        lv_obj_t* scr = (lv_obj_t*)lv_event_get_target(e);
        for (uint8_t i = 0; i < sb_dock_count; i++)
            if (sb_docks[i].screen == scr) {
                sbDockWrite(sb_docks[i]);
                sbDockTimerEnsure();
                return;
            }
    }, LV_EVENT_SCREEN_LOADED, nullptr);

    // And once now, so the very first paint is already correct.
    sbDockWrite(sb_docks[sb_dock_count]);
    sb_dock_count++;

    lv_obj_add_event_cb(screen, sbDockScreenDeleted, LV_EVENT_DELETE, nullptr);

}

// ============================================================================
// Settings sidebar — creates the rail + dock and returns the content area
// ============================================================================
lv_obj_t* createSettingsSidebar(lv_obj_t* screen, int activeIdx) {
    // ========== LEFT RAIL ==========
    lv_obj_t* sidebar = lv_obj_create(screen);
    lv_obj_set_size(sidebar, SX(SB_RAIL_W), SY(SETTINGS_CONTENT_H));
    lv_obj_set_pos(sidebar, 0, 0);
    lv_obj_set_style_bg_color(sidebar, AMB_PANEL, 0);
    lv_obj_set_style_border_width(sidebar, 1, 0);
    lv_obj_set_style_border_side(sidebar, LV_BORDER_SIDE_RIGHT, 0);
    lv_obj_set_style_border_color(sidebar, AMB_CARD, 0);
    lv_obj_set_style_radius(sidebar, 0, 0);
    lv_obj_set_style_pad_all(sidebar, 0, 0);
    lv_obj_set_scrollable(sidebar, false);

    // Title, version and close. The version sits under the title now that the
    // dock occupies the rail's foot.
    lv_obj_t* lbl_title = lv_label_create(sidebar);
    lv_label_set_text(lbl_title, "Settings");
    lv_obj_set_style_text_font(lbl_title, &font_text_20, 0);
    lv_obj_set_style_text_color(lbl_title, AMB_TEXT, 0);
    lv_obj_set_pos(lbl_title, SX(16), SY(14));

    lv_obj_t* lbl_ver = lv_label_create(sidebar);
    lv_label_set_text(lbl_ver, "v" FIRMWARE_VERSION " · " PANEL_SIZE_LABEL);
    lv_obj_set_style_text_font(lbl_ver, &font_text_12, 0);
    lv_obj_set_style_text_color(lbl_ver, AMB_TEXT3, 0);
    lv_obj_set_style_text_letter_space(lbl_ver, 1, 0);
    lv_obj_set_pos(lbl_ver, SX(16), SY(40));

    lv_obj_t* btn_close = lv_button_create(sidebar);
    lv_obj_set_size(btn_close, SMIN(36), SMIN(36));
    lv_obj_set_pos(btn_close, SX(SB_RAIL_W - 48), SY(14));
    lv_obj_set_style_bg_color(btn_close, AMB_BORDER, 0);
    lv_obj_set_style_bg_color(btn_close, AMB_BORDER, LV_STATE_PRESSED);
    lv_obj_set_style_radius(btn_close, SMIN(18), 0);
    lv_obj_set_style_shadow_width(btn_close, 0, 0);
    lv_obj_set_style_pad_all(btn_close, 0, 0);
    lv_obj_add_event_cb(btn_close, ev_back_main, LV_EVENT_CLICKED, NULL);
    lv_obj_t* ico_x = lv_label_create(btn_close);
    lv_label_set_text(ico_x, AMB_IC_X);
    lv_obj_set_style_text_color(ico_x, AMB_TEXT, 0);
    lv_obj_set_style_text_font(ico_x, &font_icon_16, 0);
    lv_obj_center(ico_x);

    // Menu items (order: General, Speakers, Groups, Sources, Display, WiFi, Clock, Update)
    const char* icons[]  = {AMB_IC_GEAR, AMB_IC_SPEAKER, AMB_IC_GROUPS, AMB_IC_QUEUE,
                            AMB_IC_DISPLAY, AMB_IC_WIFI, AMB_IC_CLOCK, AMB_IC_DOWNLOAD};
    const char* labels[] = {"General", "Speakers", "Groups", "Sources",
                            "Display", "WiFi", "Clock", "Update"};

    int y = SB_ITEM_TOP;
    for (int i = 0; i < 8; i++) {
        lv_obj_t* btn = lv_button_create(sidebar);
        lv_obj_set_size(btn, SX(SB_RAIL_W - 16), SY(SB_ITEM_H));
        lv_obj_set_pos(btn, SX(8), SY(y));

        bool active = (i == activeIdx);
        lv_obj_set_style_bg_color(btn, active ? AMB_ACCENT : AMB_PANEL, 0);
        lv_obj_set_style_bg_opa(btn, active ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        lv_obj_set_style_bg_color(btn, AMB_CARD, LV_STATE_PRESSED);
        lv_obj_set_style_radius(btn, 9, 0);
        lv_obj_set_style_shadow_width(btn, 0, 0);
        lv_obj_set_style_pad_left(btn, SX(12), 0);

        lv_obj_t* ico = lv_label_create(btn);
        lv_label_set_text(ico, icons[i]);
        lv_obj_set_style_text_color(ico, active ? AMB_ON_ACCENT : AMB_TEXT2, 0);
        lv_obj_set_style_text_font(ico, &font_icon_24, 0);
        lv_obj_align(ico, LV_ALIGN_LEFT_MID, 0, 0);

        lv_obj_t* lbl = lv_label_create(btn);
        lv_label_set_text(lbl, labels[i]);
        lv_obj_set_style_text_color(lbl, active ? AMB_ON_ACCENT : AMB_TEXT2, 0);
        lv_obj_set_style_text_font(lbl, &font_text_14, 0);
        lv_obj_align(lbl, LV_ALIGN_LEFT_MID, SX(30), 0);

        // A plain load, NOT lv_screen_load_anim(). Cross-fading these was tried and
        // reverted: every settings screen builds its OWN dock, so a fade composites
        // the outgoing screen's dock over the incoming one - which has not been
        // filled yet - and the footer visibly reloads on every navigation. That is
        // the exact complaint buildDock()/sbDockWrite() were written to fix. The
        // clock screensaver fades because it is a mood change; a menu tap is not.
        lv_obj_add_event_cb(btn, [](lv_event_t* e) {
            int idx = (int)(intptr_t)lv_event_get_user_data(e);
            switch(idx) {
                case 0: lv_screen_load(scr_general);        break;
                case 1: lv_screen_load(scr_devices);        break;
                // ev_groups() repaints from cache, loads, and refreshes the
                // topology in a task. A plain load showed a stale list.
                case 2: ev_groups(nullptr);                 break;
                case 3: lv_screen_load(scr_sources);        break;
                case 4: lv_screen_load(scr_display);        break;
                case 5: lv_screen_load(scr_wifi);           break;
                case 6: lv_screen_load(scr_clock_settings); break;
                case 7: lv_screen_load(scr_ota);            break;
            }
        }, LV_EVENT_CLICKED, (void*)(intptr_t)i);

        y += SB_ITEM_H + SB_ITEM_GAP;
    }

    // Restart: on every settings page, one tap for the sheet, a second one restarts.
    {
        lv_obj_t* rb = lv_button_create(sidebar);
        lv_obj_set_size(rb, SX(SB_RAIL_W - 16), SY(SB_RESTART_H));
        lv_obj_set_pos(rb, SX(8), SY(SB_RESTART_Y));
        lv_obj_set_style_bg_color(rb, AMB_RAISED, 0);
        lv_obj_set_style_bg_color(rb, AMB_CARD, LV_STATE_PRESSED);
        lv_obj_set_style_border_width(rb, 1, 0);
        lv_obj_set_style_border_color(rb, AMB_BORDER, 0);
        lv_obj_set_style_radius(rb, 9, 0);
        lv_obj_set_style_shadow_width(rb, 0, 0);
        lv_obj_t* ri = lv_label_create(rb);
        lv_label_set_text(ri, AMB_IC_REFRESH);
        lv_obj_set_style_text_font(ri, &font_icon_16, 0);
        lv_obj_set_style_text_color(ri, AMB_ACCENT, 0);
        lv_obj_align(ri, LV_ALIGN_LEFT_MID, SX(4), 0);
        lv_obj_t* rl = lv_label_create(rb);
        lv_label_set_text(rl, "Restart");
        lv_obj_set_style_text_font(rl, &font_text_14, 0);
        lv_obj_set_style_text_color(rl, AMB_TEXT2, 0);
        lv_obj_align(rl, LV_ALIGN_LEFT_MID, SX(30), 0);
        lv_obj_add_event_cb(rb, [](lv_event_t*) { restartSheetOpen(); }, LV_EVENT_CLICKED, NULL);
    }
    // ========== RIGHT CONTENT AREA ==========
    lv_obj_t* content = lv_obj_create(screen);
    lv_obj_set_size(content, SX(800 - SB_RAIL_W), SY(SETTINGS_CONTENT_H));
    lv_obj_set_pos(content, SX(SB_RAIL_W), 0);
    lv_obj_set_style_bg_color(content, AMB_BG, 0);
    lv_obj_set_style_border_width(content, 0, 0);
    lv_obj_set_style_radius(content, 0, 0);
    lv_obj_set_style_pad_all(content, SMIN(SETTINGS_CONTENT_PAD), 0);

    // Every settings screen turns this area's scrollbar on but none of them style
    // it, so it was drawn by LVGL's default (light) theme. Styled once here so it
    // is dark for all of them — and for any settings screen added later.
    lv_obj_set_style_bg_color(content, AMB_BORDER, LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_opa(content, LV_OPA_60, LV_PART_SCROLLBAR);
    lv_obj_set_style_width(content, SX(6), LV_PART_SCROLLBAR);
    lv_obj_set_style_radius(content, SX(3), LV_PART_SCROLLBAR);
    lv_obj_set_style_pad_right(content, SX(2), LV_PART_SCROLLBAR);

    // ========== NOW-PLAYING DOCK ==========
    buildDock(screen);

    return content;
}
