/**
 * "Amber" player theme - artboard 1a of "SonosESP Amber".
 *
 * A flat two-column panel: a clock band, the artwork square and the transport
 * row stacked down the left, and every control permanently visible on the right.
 * Nothing here tints from the album; the ground is fixed (THEME_BG_FLAT) and gold
 * is the only action colour.
 *
 * - The title WRAPS to two lines and ellipsises rather than side-scrolling.
 *   The other themes use LV_LABEL_LONG_SCROLL_CIRCULAR, which walks a long
 *   title past the edge forever.
 * - Lyrics overlay the foot of the artwork when switched on. The clock and the
 *   transport never overlay it, so a lyric cannot hide a control.
 * - Next-up sits in the right column's time row.
 * - With nothing selected (the speaker stopped, nothing queued, no stream) a
 *   2 x 3 favorites grid covers the artwork after 2 s of stable idle, and goes
 *   again the moment music starts. The transport row and clock band stay.
 *
 * Grid (800x480 design space; every rectangle comes from plr::compute() in
 * player_layout_logic.h, which the host tests cover):
 *   left column   x   0 .. 344
 *     clock band  y   0 ..  60   time, date, weather (always shown)
 *     artwork     y  60 .. 396   336 square, lyrics overlay on its foot
 *     transport   y 396 .. 480   shuffle, prev, play (64), next, repeat
 *   right column  x 370 .. 778
 *     header 18..62, artist 72, title 100..178, album 180, progress 206,
 *     time row 218 (time, next-up, remaining)
 *     volume ring y 244 .. 420, 176 round, touch square 236 .. 428
 *     tile row    y 428 .. 472, battery and sleep in the slots beside the ring
 *
 * CONTRACT (ui_theme.h): a builder MUST assign every player widget global -
 * updateUI() and the line-in/TV handlers dereference them without null checks.
 * Widgets this layout does not show are created and parked off-canvas.
 */
#include "ui_common.h"
#include "ui_idle.h"
#include "ui_text_cache.h"
#include "ui_battery.h"
#include "lyrics.h"
#include "ui_icons.h"
#include "ui_theme.h"
#include "ui_fonts.h"
#include "amber_icons.h"
#include "amber.h"
#include "ui_sleep_button.h"   // the sleep timer, shared with the other players
#include "clock_screen.h"      // clock_12h, weather, for the clock band
#include "favorites.h"         // favourites feed the recents grid
#include "recents.h"           // recents ring, shown in the grid
#include "action_feedback.h"   // START feedback on a tapped tile
#include "transport_ui.h"
#include "now_playing.h"       // which tile is playing
#include "fav_verify.h"        // verify a tapped favourite, restore the previous
#include "ui_sonos_adapter.h"  // group member count for the header badge
#include "config.h"
#include "player_layout_logic.h"
#include <time.h>
#include <ctype.h>

// ── Grid ────────────────────────────────────────────────────────────────────
// The left column and the ring/tile rectangles come from plr::compute(); only the
// right column's text rows are fixed here.
#define AP_R          370                  // right column content origin
#define AP_RIGHT      778
#define AP_RW         (AP_RIGHT - AP_R)    // 408

#define AP_HEAD_Y     18
#define AP_HEAD_H     44
#define AP_PILL_W     210                  // room pill in the header
// 80, not 92 (issue #159 -> #151). The artist line sat 22px above a title
// whose font is 35px tall, leaving 7px of real clearance on the 4" - and LVGL
// leaves a LONG_DOT label's TOP unclipped by design ("extra draw area to not
// clip characters with italic, handwritten and other less standard fonts",
// lv_label.c), so the title can paint upward into that gap.
//
// The old SonosESP theme never showed this: it steps title -> artist by 44px
// and puts the small text BELOW the large one. Amber inverted the order and
// tightened the step, so it has been running on luck.
//
// The room pill ends at AP_HEAD_Y + AP_HEAD_H = 62, so there were 30px of dead
// space above the artist and 7px below it. Moving up 12 spends some of the
// former on the latter: clearance goes 7px -> 19px on the 4", 9px -> 24px on
// the 7", and the pill still keeps an 18px gap.
// Right column, top to bottom (unchanged text block), then the ring and tile row.
//
//   artist 72 | title 100..178 | album 180 | progress 206 | times 218
//   ring 244..420 | tile row 428..472
#define AP_ARTIST_Y   72
#define AP_TITLE_Y    100
#define AP_TITLE_H    78
#define AP_ALBUM_Y    180
#define AP_PROG_Y     206
#define AP_TIME_Y     218
// ── Tile row arithmetic ─────────────────────────────────────────────────────
// W = the tile row's width, H = its height, gap = SMIN(6); minW = SX(118);
// minH = pad_t + lh(text_14) + max(lh(text_12), lh(icon_16)) + pad_b.
// cols = clamp((W+gap)/(minW+gap), 1, 4), rows = clamp((H+gap)/(minH+gap), 1, 2),
// tile_w = (W-(cols-1)*gap)/cols, tile_h = (H-(rows-1)*gap)/rows.
//   4" (800x480): 408 x 44 -> 1 x 3 tiles of 132 x 44.
//   7" (1024x600): 522 x 55 -> 1 x 3 tiles of 169 x 55.
// RC_MAX_TILES objects are built once (cols <= 4, rows <= 2); the ones beyond
// cols*rows stay parked and hidden.
#define RC_MAX_TILES  8
#define AP_NFAV       plr::N_FAV                   // idle grid tiles (2 x 3)
#define AP_NTILES     (RC_MAX_TILES + AP_NFAV)     // 14 <= the 16 now_playing.cpp stores
static lv_obj_t* ap_lyric_slot = nullptr;   // the lyrics overlay's wrapper
static lv_obj_t* ap_lyric_cur  = nullptr;   // the current line, auto-fitted
static lv_timer_t* ap_col_timer = nullptr;   // left column tick

// ── The recents grid ────────────────────────────────────────────────────────
struct ApTile {
    lv_obj_t* card;
    lv_obj_t* title;
    lv_obj_t* icon;
    lv_obj_t* sub;
    char      src;        // 'R' ring, 'F' favourites
    int       idx;
    uint32_t  key;
    uint32_t  keyU, keyT;   // for the now-playing match
    char      type;         // 'A' album, 'F' other, 'S' station
    bool      shown;
    uint8_t   hl;           // npm::Mode last applied to this card
    int32_t   ix, iy;       // where the type icon (and the equaliser over it) sits in the card
};
static ApTile    ap_tile[AP_NTILES];     // [0, RC_MAX_TILES) right row, then the idle grid
static int       ap_grid_slots = 0;                 // cols * rows
static lv_obj_t* ap_grid_empty = nullptr;           // caption shown when nothing to list
static uint32_t  ap_grid_rv = 0xFFFFFFFFu;          // recentsVersion() last painted
static uint32_t  ap_grid_fv = 0xFFFFFFFFu;          // favoritesVersion() last painted
static void gridSync(void);
static void gridHighlight(void);
// Now-playing highlight: the matched tile gets an accent border and glow, and three
// equaliser bars in the place of its type icon (one shared set, re-parented).
static npm::Tracker ap_tracker;
static npm::Tile    ap_nt[AP_NTILES];                // the tiles as painted, for the match
static npm::Out     ap_hl_out;                       // what is applied to the cards
static bool         ap_hl_dirty = true;              // repaint cards: grid repainted or feedback ended
static bool         ap_hl_was_busy = false;
static lv_obj_t*    ap_eq = nullptr;
static lv_obj_t*    ap_eq_bar[3] = {nullptr, nullptr, nullptr};
static int32_t      ap_eq_h = 0;

// ── Idle favorites grid ─────────────────────────────────────────────────────
static lv_obj_t*  ap_fav_root = nullptr;     // covers the artwork square while idle
static lv_obj_t*  ap_fav_msg  = nullptr;     // "Loading favorites..." / "No favorites yet"
static plr::IdleGate ap_idle_gate;
static bool       ap_fav_shown = false;
static bool       ap_fav_asked = false;      // favoritesRequestRefresh() sent for this show
static uint32_t   ap_fav_since = 0;          // build time, for the loading window
static uint32_t   ap_fav_fv = 0xFFFFFFFFu;   // favoritesVersion() last painted in the grid
static void idleTick(void);

// ── Clock band ──────────────────────────────────────────────────────────────
// Time, date and weather in the band above the artwork. Always shown. One
// builder and one paint function.
struct ApClock {
    lv_obj_t* root     = nullptr;
    lv_obj_t* time     = nullptr;
    lv_obj_t* ampm     = nullptr;
    lv_obj_t* date     = nullptr;
    lv_obj_t* wx       = nullptr;   // the weather row, hidden when stale
    lv_obj_t* wx_icon  = nullptr;
    lv_obj_t* wx_temp  = nullptr;
    // Repaint caches, reset by ap_screen_deleted() so a rebuilt band repaints at once.
    int       last_min = -2;
    int       last_day = -1;
    int       wx_sig   = -1;
    bool      last_12h = false;
};
static ApClock ap_clk;
static void apClockPaint(ApClock& c);
static String ap_lyric_last;

// Defined below, next to the reasoning for it; used by colTick() above it.
static void spFitLyric(lv_obj_t* lbl, const char* text);

// ── Group button ────────────────────────────────────────────────────────────
// The header chip opens the GROUP overlay and wears a badge with the number of
// speakers in the selected speaker's group. Refreshed about once a second from
// colTick (the count is cheap but not free).
static lv_obj_t* ap_grp_badge     = nullptr;
static lv_obj_t* ap_grp_badge_lbl = nullptr;
static uint32_t  ap_grp_badge_ms  = 0;
static int       ap_grp_badge_n   = -1;

static void grpBadgeRefresh(bool force) {
    if (!ap_grp_badge || !ap_grp_badge_lbl) return;
    const uint32_t now = millis();
    if (!force && now - ap_grp_badge_ms < 1000) return;
    ap_grp_badge_ms = now;
    const int n = uiso::count();
    if (n == ap_grp_badge_n) return;
    ap_grp_badge_n = n;
    char buf[8];
    if (n > 9) snprintf(buf, sizeof(buf), "9+");
    else       snprintf(buf, sizeof(buf), "%d", n < 0 ? 0 : n);
    lv_label_set_text(ap_grp_badge_lbl, buf);
    const bool multi = n >= 2;
    lv_obj_set_style_bg_color(ap_grp_badge, multi ? AMB_ACCENT : AMB_RAISED, 0);
    lv_obj_set_style_text_color(ap_grp_badge_lbl, multi ? AMB_ON_ACCENT : AMB_TEXT2, 0);
    lv_obj_center(ap_grp_badge_lbl);
}

// Falls back to the full Groups screen if the overlay is not available.
static void ev_group_btn(lv_event_t* e) {
    if (!amberShowGroup()) ev_groups(e);
}

// ── Left column tick ────────────────────────────────────────────────────────
// One 200 ms timer for the whole left column: recents grid, group badge, clock
// band, the lyric refit and the lyrics status pill. Nothing in the project
// broadcasts a "lyrics became visible" event (setLyricsVisible() toggles the
// overlay's hidden flag, updateUI() owns the lbl_next_* flags), so the tick polls
// what it needs; 200 ms is far below the rate any of it changes.
static void colTick(lv_timer_t*) {
    if (!ap_lyric_slot) return;
    gridSync();
    idleTick();
    grpBadgeRefresh(false);
    apClockPaint(ap_clk);
    // The status pill shows only while it has text.
    if (lbl_lyrics_status) {
        const bool empty = ap_fav_shown || lv_label_get_text(lbl_lyrics_status)[0] == '\0';
        if (lv_obj_is_hidden(lbl_lyrics_status) != empty) lv_obj_set_hidden(lbl_lyrics_status, empty);
    }
    // Refit when the line changes. Compared by content rather than by index so a
    // repeated line (choruses repeat) does not re-measure, and a track change
    // that lands on the same index does.
    lv_obj_t* lyr = lv_obj_get_child(ap_lyric_slot, 0);
    if (!lyr || lv_obj_is_hidden(lyr) || !ap_lyric_cur) return;
    const char* cur = lyricsCurrentText();
    if (cur && ap_lyric_last != cur) {
        ap_lyric_last = cur;
        spFitLyric(ap_lyric_cur, cur);
    }
}
// ── Clock paint ─────────────────────────────────────────────────────────────
// Driven from colTick, so it inherits that timer's 200ms rather than adding
// a second one. getLocalTime() is called with a ZERO timeout: this runs on the
// LVGL task, which is the watchdog-subscribed one, and the blocking form would
// park the whole UI for its timeout every tick before NTP has synced.
static void apClockPaint(ApClock& c) {
    if (!c.time) return;

    struct tm t;
    if (!getLocalTime(&t, 0)) {
        if (c.last_min != -1) {              // only repaint on the transition
            ui_text::setTextIfChanged(c.time, "--:--");
            if (c.ampm) ui_text::setTextIfChanged(c.ampm, "");
            if (c.date) ui_text::setTextIfChanged(c.date, "WAITING FOR TIME");
            c.last_min = -1;
            c.last_day = -1;
        }
        return;
    }

    char buf[64];

    if (t.tm_min != c.last_min || clock_12h != c.last_12h) {
        c.last_min = t.tm_min;
        c.last_12h = clock_12h;
        strftime(buf, sizeof(buf), clock_12h ? "%I:%M" : "%H:%M", &t);
        // 12h drops the leading zero - "9:05", not "09:05". 24h keeps it, since
        // a 24-hour clock without it reads as a typo.
        const char* shown = (clock_12h && buf[0] == '0') ? buf + 1 : buf;
        ui_text::setTextIfChanged(c.time, shown);

        if (c.ampm) {
            if (clock_12h) {
                strftime(buf, sizeof(buf), "%p", &t);
                ui_text::setTextIfChanged(c.ampm, buf);
            } else {
                ui_text::setTextIfChanged(c.ampm, "");
            }
        }
    }

    if (c.date && t.tm_yday != c.last_day) {
        c.last_day = t.tm_yday;
        // "%-d" is not portable to newlib, so the zero-padded day stays and the
        // whole string is uppercased in place - same as amberFaceTick().
        strftime(buf, sizeof(buf), "%a %d %b", &t);
        for (char* p = buf; *p; p++) *p = (char)toupper((unsigned char)*p);
        ui_text::setTextIfChanged(c.date, buf);
    }

    // ── Weather ─────────────────────────────────────────────────────────────
    // Re-read every tick rather than cached by an event: clockBgTask writes these
    // from another task whenever the screensaver is up, so there is no event to
    // hang a refresh off. The labels are only rewritten when the signature moves.
    if (c.wx) {
        // Keep the data coming without the screensaver. Rate-limited inside,
        // and we are on the LVGL task here, which is what it requires.
        clockRequestWeatherRefresh();

        const bool have_wx = clock_weather_enabled && clock_wx_valid;
        const int sig = have_wx ? 1 + (int)clock_wx_wmo * 1000 + ((int)clock_wx_temp + 200) +
                                      (clock_wx_fahrenheit ? 1000000 : 0) : 0;
        if (sig != c.wx_sig) {
            c.wx_sig = sig;
            lv_obj_set_hidden(c.wx, !have_wx);
            if (have_wx) {
                // amberSky(), NOT wmoGlyph(). The lv_font_amber_wx_* faces carry
                // exactly three glyphs, at U+E000..U+E002. wmoGlyph() returns
                // Weather-Icons codepoints at U+F0xx, which live in a different
                // font entirely - pairing the two renders a tofu box. It also
                // keeps the player's sky icon identical to the Amber screensaver.
                ui_text::setTextIfChanged(c.wx_icon, amberSky(clock_wx_wmo));
                // clock_wx_temp is already in the unit the user picked (Open-Meteo
                // is queried with it); the suffix names that unit.
                ui_text::setTextFmtIfChanged(c.wx_temp, "%d°%c", clock_wx_temp,
                                             clock_wx_fahrenheit ? 'F' : 'C');
            }
        }
    }

}

// ── Tile grid ───────────────────────────────────────────────────────────────
// Repainted only when the recents ring or the favourites list changed, so the
// 200ms tick costs two integer compares. Text and ids are copied under each
// module's lock; a busy lock leaves the version cache stale and retries next tick.
static bool subSaysSomething(const char* sub) {
    return sub[0] != '\0' && strcmp(sub, "Favorite") != 0 && strcmp(sub, "Radio") != 0;
}

static void gridSync(void) {
    if (!ap_tile[0].card || ap_grid_slots <= 0) return;
    const uint32_t rv = recentsVersion();
    const uint32_t fv = favoritesVersion();
    if (rv == ap_grid_rv && fv == ap_grid_fv) return;

    // File-scope buffers: ~4 KB that would otherwise sit on the LVGL task's stack.
    static RecentView        rs[16];
    static FavView           fs[FAV_SHOWN];
    static recents::Item     cand[16 + FAV_SHOWN];
    static recents::Item     pick[RC_MAX_TILES];

    const int nr = recentsSnapshot(rs, 16);
    if (nr < 0) return;                       // ring busy, retry
    int nf = 0;
    const int fc = favoritesCount();
    for (int i = 0; i < fc && i < FAV_SHOWN; i++) {
        if (!favoritesView(i, &fs[nf])) { if (i < favoritesCount()) return; else break; }
        nf++;
    }

    int nc = 0;
    for (int i = 0; i < nr; i++) {
        recents::Item& it = cand[nc++];
        it = recents::Item();
        it.src = 'R'; it.idx = i; it.key = rs[i].key; it.type = rs[i].type;
        it.keyU = rs[i].keyU; it.keyT = rs[i].keyT;
        it.subInfo = subSaysSomething(rs[i].sub); it.hasMeta = rs[i].hasMeta;
    }
    for (int i = 0; i < nf; i++) {
        recents::Item& it = cand[nc++];
        it = recents::Item();
        it.src = 'F'; it.idx = i; it.key = fs[i].key; it.type = fs[i].type;
        it.keyU = fs[i].keyU; it.keyT = fs[i].keyT;
        it.subInfo = subSaysSomething(fs[i].sub); it.hasMeta = true;   // replays from its DIDL
    }
    const int n = recents::compose(cand, nc, ap_grid_slots, pick, RC_MAX_TILES);
    ap_grid_rv = rv;
    ap_grid_fv = fv;

    for (int i = 0; i < RC_MAX_TILES; i++) {
        ApTile& t = ap_tile[i];
        if (!t.card) continue;
        if (i >= n || i >= ap_grid_slots) {
            lv_obj_set_hidden(t.card, true);
            t.shown = false; ap_nt[i] = npm::Tile();      // a hidden tile never matches
            continue;
        }
        const recents::Item& it = pick[i];
        const char* title; const char* sub;
        if (it.src == 'F') { title = fs[it.idx].title; sub = fs[it.idx].sub; }
        else               { title = rs[it.idx].title; sub = rs[it.idx].sub; }
        t.src = it.src; t.idx = it.idx; t.key = it.key;
        t.keyU = it.keyU; t.keyT = it.keyT; t.type = it.type; t.shown = true;
        ap_nt[i].keyU = it.keyU; ap_nt[i].keyT = it.keyT; ap_nt[i].key = it.key; ap_nt[i].type = it.type;
        ui_text::setTextIfChanged(t.title, title);
        ui_text::setTextIfChanged(t.icon, it.type == 'S' ? AMB_IC_RADIO : it.type == 'A' ? AMB_IC_MUSIC : AMB_IC_STAR);
        ui_text::setTextIfChanged(t.sub, sub);
        lv_obj_set_hidden(t.card, false);
    }
    if (ap_grid_empty) lv_obj_set_hidden(ap_grid_empty, n > 0);
    nowPlayingSetTiles(ap_nt, AP_NTILES);
    ap_hl_dirty = true;       // setTextIfChanged above may have put a type icon back
}

// ── Now-playing highlight ───────────────────────────────────────────────────
static void eqBarCb(void* v, int32_t h) {
    lv_obj_t* b = (lv_obj_t*)v;
    lv_obj_set_height(b, h);
    lv_obj_set_y(b, ap_eq_h - h);
}
static void eqStop(void) {
    for (int k = 0; k < 3; k++) if (ap_eq_bar[k]) lv_anim_delete(ap_eq_bar[k], eqBarCb);
    if (ap_eq) lv_obj_add_flag(ap_eq, LV_OBJ_FLAG_HIDDEN);
}
// Finite on purpose: 10 up-and-down cycles (about 8 s), then re-armed by the next
// tick only while the tile is still PLAYING and the panel is awake.
static void eqRun(void) {
    static const uint16_t dur[3] = {380, 520, 450};
    static const uint16_t lo[3]  = {30, 20, 45};
    for (int k = 0; k < 3; k++) {
        if (!ap_eq_bar[k] || lv_anim_get(ap_eq_bar[k], eqBarCb)) continue;
        lv_anim_t a;
        lv_anim_init(&a);
        lv_anim_set_var(&a, ap_eq_bar[k]);
        lv_anim_set_exec_cb(&a, eqBarCb);
        lv_anim_set_values(&a, ap_eq_h * lo[k] / 100, ap_eq_h);
        lv_anim_set_duration(&a, dur[k]);
        lv_anim_set_reverse_duration(&a, dur[k]);
        lv_anim_set_repeat_count(&a, 10);
        lv_anim_start(&a);
    }
}
// Highlight of a tile that was playing when the speaker link went down: the speaker's state
// is unknown, so the glow and the equaliser go away and only a dim accent border stays.
static const uint8_t AP_HL_DIM = 3;
static void tileApply(ApTile& t, uint8_t mode) {
    if (!t.card) return;
    const char* glyph = t.type == 'S' ? AMB_IC_RADIO : t.type == 'A' ? AMB_IC_MUSIC : AMB_IC_STAR;
    if (mode == npm::PLAYING) {
        lv_obj_set_style_border_width(t.card, 2, 0);
        lv_obj_set_style_border_color(t.card, AMB_ACCENT, 0);
        lv_obj_set_style_bg_color(t.card, AMB_ACCENT_WASH, 0);
        lv_obj_set_style_shadow_width(t.card, SMIN(10), 0);
        lv_obj_set_style_shadow_color(t.card, AMB_ACCENT, 0);
        lv_obj_set_style_shadow_opa(t.card, LV_OPA_30, 0);
        lv_obj_add_flag(t.icon, LV_OBJ_FLAG_HIDDEN);          // the equaliser sits in its place
    } else if (mode == AP_HL_DIM) {
        lv_obj_set_style_border_width(t.card, 2, 0);
        lv_obj_set_style_border_color(t.card, AMB_ACCENT_DIM, 0);
        lv_obj_set_style_bg_color(t.card, AMB_CARD, 0);
        lv_obj_set_style_shadow_width(t.card, 0, 0);
        lv_obj_remove_flag(t.icon, LV_OBJ_FLAG_HIDDEN);
        ui_text::setTextIfChanged(t.icon, glyph);
        lv_obj_set_style_text_color(t.icon, AMB_TEXT3, 0);
    } else if (mode == npm::PAUSED) {
        lv_obj_set_style_border_width(t.card, 2, 0);
        lv_obj_set_style_border_color(t.card, AMB_ACCENT_DIM, 0);
        lv_obj_set_style_bg_color(t.card, AMB_CARD, 0);
        lv_obj_set_style_shadow_width(t.card, 0, 0);
        lv_obj_remove_flag(t.icon, LV_OBJ_FLAG_HIDDEN);
        ui_text::setTextIfChanged(t.icon, AMB_IC_PAUSE);
        lv_obj_set_style_text_color(t.icon, AMB_TEXT3, 0);
    } else {
        lv_obj_set_style_border_width(t.card, 1, 0);
        lv_obj_set_style_border_color(t.card, AMB_BORDER, 0);
        lv_obj_set_style_bg_color(t.card, AMB_CARD, 0);
        lv_obj_set_style_shadow_width(t.card, 0, 0);
        lv_obj_remove_flag(t.icon, LV_OBJ_FLAG_HIDDEN);
        ui_text::setTextIfChanged(t.icon, glyph);
        lv_obj_set_style_text_color(t.icon, AMB_ACCENT, 0);
    }
    t.hl = mode;
}
// Runs from the 200 ms shelf timer (paused while dimmed, run at once on wake): the
// snapshot is copied from updateUI(), nothing here locks or touches the network.
static void gridHighlight(void) {
    if (!ap_tile[0].card || ap_grid_slots <= 0) return;
    npm::Out o = ap_tracker.update(millis(), nowPlayingLive(), ap_nt, AP_NTILES, nowPlayingStarted());
    // While the START indicator owns a card's styles it is left alone; it is repainted once the
    // indicator is gone (its restore step would otherwise undo the glow).
    const bool busy = feedbackActive();
    if (busy) { ap_hl_was_busy = true; return; }
    if (ap_hl_was_busy) { ap_hl_was_busy = false; ap_hl_dirty = true; }
    // Link down: a tile must not claim to be playing. Same tile, dimmed, until the link is back.
    if (o.mode == npm::PLAYING && transportLinkIsDown()) o.mode = (npm::Mode)AP_HL_DIM;
    if (o != ap_hl_out || ap_hl_dirty) {
        // Both grids are searched; a favourite shown in each is marked in each, and the
        // equaliser goes on the first one (there is one set of bars).
        int hi = -1;
        for (int i = 0; i < AP_NTILES; i++) {
            const bool match = o.mode != npm::OFF && ap_tile[i].card && ap_tile[i].shown &&
                               ap_tile[i].key == o.key;
            if (match && hi < 0) hi = i;
            const uint8_t m = match ? (uint8_t)o.mode : (uint8_t)npm::OFF;
            if (ap_tile[i].hl != m || ap_hl_dirty) tileApply(ap_tile[i], m);
        }
        if (hi >= 0 && o.mode == npm::PLAYING && ap_eq) {
            lv_obj_set_parent(ap_eq, ap_tile[hi].card);
            lv_obj_set_pos(ap_eq, ap_tile[hi].ix, ap_tile[hi].iy);
            lv_obj_remove_flag(ap_eq, LV_OBJ_FLAG_HIDDEN);
        } else {
            eqStop();
        }
        ap_hl_out = o;
        ap_hl_dirty = false;
    }
    if (o.mode == npm::PLAYING && ap_eq && !ui_idle::idle()) eqRun();
}

static void tileTapCb(lv_event_t* e) {
    lv_obj_t* card = (lv_obj_t*)lv_event_get_target(e);
    const int i = (int)(intptr_t)lv_obj_get_user_data(card);
    if (i < 0 || i >= AP_NTILES) return;
    if (!transportLinkGate()) return;   // a tile start cannot work, and must not queue
    const ApTile& t = ap_tile[i];
    // What plays now is captured before the play task can change it.
    favVerifyCapture(ap_tracker.out().mode, ap_tracker.out().key);
    const bool started = (t.src == 'F') ? favoritesPlayChecked(t.idx, t.key)
                                        : recentsPlayTile(t.idx, t.key);
    if (started) {
        npm::Tile nt;
        nt.keyU = t.keyU; nt.keyT = t.keyT; nt.key = t.key; nt.type = t.type;
        favVerifyStart(card, nt, lv_label_get_text(t.title));     // progress indicator + 20 s check
    }
}

// ── Tile builder, shared by the right row and the idle grid ─────────────────
// Title (up to two lines), type icon + sub text, tap, link grey-out, index in user data.
// The caller positions the card. ix/iy record where the icon sits for the equaliser.
static lv_obj_t* tileBuild(lv_obj_t* parent, int i, int32_t tile_w, int32_t tile_h) {
    const int32_t lh14 = lv_font_get_line_height(&font_text_14);
    const int32_t lh12 = lv_font_get_line_height(&font_text_12);
    const int32_t lhic = lv_font_get_line_height(&font_icon_16);
    const int32_t pad_t = SY(3), pad_x = SX(8);
    const int32_t title_h = (tile_h < SY(62)) ? lh14 : 2 * lh14;
    const int32_t sub_y = pad_t + title_h;
    const int32_t ic_w = lhic;
    ApTile& t = ap_tile[i];

    lv_obj_t* c = lv_button_create(parent);
    lv_obj_set_size(c, tile_w, tile_h);
    lv_obj_set_style_radius(c, SMIN(8), 0);
    lv_obj_set_style_clip_corner(c, true, 0);
    lv_obj_set_style_bg_color(c, AMB_CARD, 0);
    lv_obj_set_style_bg_color(c, AMB_RAISED, LV_STATE_PRESSED);
    lv_obj_set_style_border_color(c, AMB_BORDER, 0);
    lv_obj_set_style_border_width(c, 1, 0);
    lv_obj_set_style_shadow_width(c, 0, 0);
    lv_obj_set_style_pad_all(c, 0, 0);
    lv_obj_set_scrollable(c, false);
    lv_obj_set_user_data(c, (void*)(intptr_t)i);
    lv_obj_add_event_cb(c, tileTapCb, LV_EVENT_CLICKED, NULL);
    transportUiRegister(c);

    t.title = lv_label_create(c);
    lv_obj_set_pos(t.title, pad_x, pad_t);
    lv_obj_set_size(t.title, tile_w - 2 * pad_x, title_h);
    lv_label_set_long_mode(t.title, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_font(t.title, &font_text_14, 0);
    lv_obj_set_style_text_color(t.title, AMB_TEXT, 0);
    lv_label_set_text(t.title, "");

    t.icon = lv_label_create(c);
    lv_obj_set_pos(t.icon, pad_x, sub_y);
    lv_obj_set_style_text_font(t.icon, &font_icon_16, 0);
    lv_obj_set_style_text_color(t.icon, AMB_ACCENT, 0);
    lv_label_set_text(t.icon, AMB_IC_STAR);

    t.sub = lv_label_create(c);
    lv_obj_set_pos(t.sub, pad_x + ic_w + SMIN(4), sub_y);
    lv_obj_set_size(t.sub, tile_w - 2 * pad_x - ic_w - SMIN(4), lh12);
    lv_label_set_long_mode(t.sub, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_font(t.sub, &font_text_12, 0);
    lv_obj_set_style_text_color(t.sub, AMB_TEXT3, 0);
    lv_label_set_text(t.sub, "");

    t.card = c;
    t.src = 'R'; t.idx = 0; t.key = 0;
    t.keyU = 0; t.keyT = 0; t.type = 'F'; t.shown = false; t.hl = npm::OFF;
    t.ix = pad_x; t.iy = sub_y;
    lv_obj_set_hidden(c, true);
    return c;
}

// ── Idle grid content ───────────────────────────────────────────────────────
// Copies favoritesView(i) for the first six favourites when the list changed. A lock
// timeout leaves the version cache stale, so the next tick retries.
static void favGridSync(void) {
    if (!ap_tile[RC_MAX_TILES].card) return;
    const uint32_t fv = favoritesVersion();
    if (fv == ap_fav_fv) return;
    static FavView fs[AP_NFAV];
    int n = 0;
    const int fc = favoritesCount();
    for (int i = 0; i < fc && i < AP_NFAV; i++) {
        if (!favoritesView(i, &fs[n])) { if (i < favoritesCount()) return; else break; }
        n++;
    }
    ap_fav_fv = fv;
    for (int k = 0; k < AP_NFAV; k++) {
        ApTile& t = ap_tile[RC_MAX_TILES + k];
        npm::Tile& nt = ap_nt[RC_MAX_TILES + k];
        if (k >= n) {
            lv_obj_set_hidden(t.card, true);
            t.shown = false; nt = npm::Tile();
            continue;
        }
        const FavView& f = fs[k];
        t.src = 'F'; t.idx = k; t.key = f.key;
        t.keyU = f.keyU; t.keyT = f.keyT; t.type = f.type; t.shown = true;
        nt.keyU = f.keyU; nt.keyT = f.keyT; nt.key = f.key; nt.type = f.type;
        ui_text::setTextIfChanged(t.title, f.title);
        ui_text::setTextIfChanged(t.icon, f.type == 'S' ? AMB_IC_RADIO : f.type == 'A' ? AMB_IC_MUSIC : AMB_IC_STAR);
        ui_text::setTextIfChanged(t.sub, f.sub);
        lv_obj_set_hidden(t.card, false);
    }
    nowPlayingSetTiles(ap_nt, AP_NTILES);
    ap_hl_dirty = true;
}

static void favGridHide(void) {
    for (int k = 0; k < AP_NFAV; k++) {
        ap_tile[RC_MAX_TILES + k].shown = false;
        ap_nt[RC_MAX_TILES + k] = npm::Tile();
    }
    ap_fav_fv = 0xFFFFFFFFu;     // repaint on the next show
    nowPlayingSetTiles(ap_nt, AP_NTILES);
    ap_hl_dirty = true;
}

// Idle decision from word-sized reads only (no lock, no network), the same fields
// transport_ui.cpp reads.
static void idleTick(void) {
    if (!ap_fav_root) return;
    plr::IdleIn in;
    in.ts = transport_link::TS_UNKNOWN;
    in.stream = false;
    in.queue = 0;
    in.haveDevice = false;
    SonosDevice* d = sonos.getCurrentDevice();
    if (d) {
        in.haveDevice = true;
        transport_link::TransportState st = (transport_link::TransportState)d->transportState;
        if (d->isPlaying) st = transport_link::TS_PLAYING;
        else if (st == transport_link::TS_PLAYING) st = transport_link::TS_PAUSED;
        in.ts = st;
        in.stream = d->isRadioStation || d->isLineIn || d->isTvAudio;
        in.queue = d->queueSize;
    }
    in.linkDown = transport_link::linkDown(sonos.linkSnapshot());

    const uint32_t now = millis();
    const bool show = ap_idle_gate.update(in, now);
    if (show != ap_fav_shown) {
        ap_fav_shown = show;
        lv_obj_set_hidden(ap_fav_root, !show);
        // The chip and the status pill sit under the grid and would stay tappable.
        if (btn_lyrics) lv_obj_set_hidden(btn_lyrics, show);
        if (lbl_lyrics_status && show) lv_obj_set_hidden(lbl_lyrics_status, true);
        if (!show) { ap_fav_asked = false; favGridHide(); }
    }
    if (!show) return;

    favGridSync();
    const int count = favoritesCount();
    const plr::FavState fs = plr::favState(count, now, ap_fav_since);
    if (count == 0 && !ap_fav_asked) { ap_fav_asked = true; favoritesRequestRefresh(); }
    if (ap_fav_msg) {
        lv_obj_set_hidden(ap_fav_msg, fs == plr::FAV_GRID);
        if (fs != plr::FAV_GRID)
            ui_text::setTextIfChanged(ap_fav_msg, fs == plr::FAV_LOADING ? "Loading favorites..." : "No favorites yet");
    }
}

// Geometry for the clock band, in pixels (already scaled by the caller).
struct ApClockGeo {
    int32_t x, y, w, h;
    int32_t pad_hor, pad_top;
};

// Builds the clock band into `c`. Laid out with FLEX rather than fixed rows: the
// type does not scale at the same rate as SY() between the two panels, so letting
// LVGL stack the rows keeps the digits and their box together on both. Not
// clickable. Always visible: colTick() paints it.
static void apClockBuild(lv_obj_t* parent, ApClock& c, const ApClockGeo& g) {
    c = ApClock();
    c.root = lv_obj_create(parent);
    lv_obj_remove_style_all(c.root);
    lv_obj_set_size(c.root, g.w, g.h);
    lv_obj_set_pos(c.root, g.x, g.y);
    lv_obj_set_scrollable(c.root, false);
    lv_obj_set_clickable(c.root, false);
    lv_obj_set_style_pad_left(c.root, g.pad_hor, 0);
    lv_obj_set_style_pad_right(c.root, g.pad_hor, 0);
    lv_obj_set_style_pad_top(c.root, g.pad_top, 0);
    // Two blocks: time + date on the left, weather on the right, pushed apart.
    lv_obj_set_flex_flow(c.root, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(c.root, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    lv_obj_t* left = lv_obj_create(c.root);
    lv_obj_remove_style_all(left);
    lv_obj_set_size(left, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_scrollable(left, false);
    lv_obj_set_clickable(left, false);
    lv_obj_set_flex_flow(left, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(left, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(left, SMIN(1), 0);

    // Time + AM/PM on one baseline. A row container rather than absolute
    // positions because the digits change width ("9:05" vs "12:45") and the
    // meridiem has to follow them.
    lv_obj_t* row = lv_obj_create(left);
    lv_obj_remove_style_all(row);
    lv_obj_set_width(row, LV_SIZE_CONTENT);
    lv_obj_set_height(row, lv_font_get_line_height(&font_text_32));
    lv_obj_set_scrollable(row, false);
    lv_obj_set_clickable(row, false);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    // Cross-axis END puts the small meridiem on the big digits' baseline.
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_END);
    lv_obj_set_style_pad_column(row, SMIN(6), 0);

    c.time = ambLabel(row, &font_text_32, AMB_TEXT_HI, "--:--");
    lv_obj_set_style_text_letter_space(c.time, -1, 0);

    c.ampm = ambCaption(row, AMB_TEXT3, "", 2);
    lv_obj_set_style_pad_bottom(c.ampm, SMIN(4), 0);

    // "WED 08 DEC"
    c.date = ambCaption(left, AMB_TEXT3, "", 3);

    // ── Weather, right block ────────────────────────────────────────────────
    // DISPLAY ONLY. clock_wx_* is filled by clockBgTask / clockRequestWeatherRefresh;
    // this block never starts a network call itself. Hidden outright when there is
    // nothing real to show: a slot reading "--°" looks broken.
    c.wx = lv_obj_create(c.root);
    lv_obj_remove_style_all(c.wx);
    lv_obj_set_size(c.wx, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_scrollable(c.wx, false);
    lv_obj_set_clickable(c.wx, false);
    lv_obj_set_flex_flow(c.wx, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(c.wx, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(c.wx, SMIN(6), 0);
    lv_obj_set_hidden(c.wx, true);

    c.wx_icon = ambLabel(c.wx, &font_icon_wx_32, AMB_TEXT2, "");
    c.wx_temp = ambLabel(c.wx, &font_text_20,    AMB_TEXT,  "");
}

// ── Fitting the lyric to its box ────────────────────────────────────────────
// A lyric line is whatever the songwriter wrote — "Now I see your thinned face at
// the window" is 44 characters, and plenty run to 60. At 20px in a 304px column
// that is three rows, and a fixed font can only answer by ellipsising, which is
// the worst outcome available: the END of the line is the part that rhymes, and
// it is the part "..." eats.
//
// So the font is chosen per line instead. Measure the string at each size and
// take the largest that fits the box in full. Most lines keep 20px, a long one
// steps to 16, a very long one to 14 — and at 14px in three rows the box holds
// roughly 165 characters, which no sung line reaches. In practice nothing
// truncates any more.
//
// Cheap enough to do per line change: lv_text_get_size() is a glyph-metric walk
// over ~50 characters, and lines change every few seconds at most.
static void spFitLyric(lv_obj_t* lbl, const char* text) {
    if (!lbl || !text || !*text) return;

    static const lv_font_t* const ladder[] = {
        &font_text_20, &font_text_16, &font_text_14, &font_text_12
    };
    const int32_t w = lv_obj_get_width(lbl);
    const int32_t h = lv_obj_get_height(lbl);
    if (w <= 0 || h <= 0) return;   // not laid out yet

    for (uint8_t i = 0; i < sizeof(ladder) / sizeof(ladder[0]); i++) {
        lv_point_t sz;
        lv_text_get_size(&sz, text, ladder[i], 0, 0, w, LV_TEXT_FLAG_NONE);
        if (sz.y <= h || i == sizeof(ladder) / sizeof(ladder[0]) - 1) {
            lv_obj_set_style_text_font(lbl, ladder[i], 0);
            return;
        }
    }
}

// The timer outlives no screen: themeSet() deletes the old scr_main wholesale,
// so it has to be torn down with it or it fires on freed widgets.
static void ap_screen_deleted(lv_event_t*) {
    if (ap_col_timer) { lv_timer_delete(ap_col_timer); ap_col_timer = nullptr; }
    memset(ap_tile, 0, sizeof(ap_tile));
    ap_grid_slots = 0;
    ap_grid_empty = nullptr;
    ap_grid_rv = 0xFFFFFFFFu;
    ap_grid_fv = 0xFFFFFFFFu;
    ap_tracker.reset();
    memset(ap_nt, 0, sizeof(ap_nt));
    ap_hl_out = npm::Out();
    ap_hl_dirty = true;
    ap_hl_was_busy = false;
    ap_eq = nullptr;
    ap_eq_bar[0] = ap_eq_bar[1] = ap_eq_bar[2] = nullptr;
    ap_lyric_slot = nullptr;
    ap_lyric_cur  = nullptr;
    ap_fav_root = nullptr;
    ap_fav_msg = nullptr;
    ap_idle_gate.reset();
    ap_fav_shown = false;
    ap_fav_asked = false;
    ap_fav_since = 0;
    ap_fav_fv = 0xFFFFFFFFu;
    ap_clk = ApClock();
    wifiBadgeDeleted();
    ap_grp_badge = nullptr;
    ap_grp_badge_lbl = nullptr;
    ap_grp_badge_ms = 0;
    ap_grp_badge_n = -1;
    ap_lyric_last = "";
}

// ── Helpers ─────────────────────────────────────────────────────────────────
static void pressFade(lv_obj_t* b) {
    lv_obj_set_style_bg_color(b, AMB_RAISED, LV_STATE_PRESSED);
}

// Round icon button: the 44px card-backed chips in the header, and the bare
// transport glyphs, differ only in whether they carry a surface.
static lv_obj_t* roundBtn(lv_obj_t* parent, const char* icon, const lv_font_t* font,
                          int x, int y, int d, lv_event_cb_t cb, bool carded,
                          lv_color_t icon_col) {
    lv_obj_t* b = lv_button_create(parent);
    lv_obj_set_size(b, SMIN(d), SMIN(d));
    lv_obj_set_pos(b, SX(x), SY(y));
    lv_obj_set_style_radius(b, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_set_style_pad_all(b, 0, 0);
    if (carded) {
        lv_obj_set_style_bg_color(b, AMB_CARD, 0);
        lv_obj_set_style_border_color(b, AMB_BORDER, 0);
        lv_obj_set_style_border_width(b, 1, 0);
        pressFade(b);
    } else {
        lv_obj_set_style_bg_opa(b, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(b, 0, 0);
    }
    if (cb) lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t* ico = lv_label_create(b);
    lv_label_set_text(ico, icon);
    lv_obj_set_style_text_font(ico, font, 0);
    lv_obj_set_style_text_color(ico, icon_col, 0);
    lv_obj_center(ico);
    return b;
}

// Progress and volume share a spec: 6px groove, 18px knob ringed in the ground
// colour so it reads as lifted off the track.
static lv_obj_t* amberSlider(lv_obj_t* parent, int x, int y, int w,
                              lv_color_t fill, lv_event_cb_t cb) {
    lv_obj_t* s = lv_slider_create(parent);
    lv_obj_set_pos(s, SX(x), SY(y));
    lv_obj_set_size(s, SX(w), SY(6));
    lv_slider_set_range(s, 0, 100);
    lv_obj_set_style_bg_color(s, AMB_BORDER, LV_PART_MAIN);
    lv_obj_set_style_radius(s, SMIN(3), LV_PART_MAIN);
    lv_obj_set_style_bg_color(s, fill, LV_PART_INDICATOR);
    lv_obj_set_style_radius(s, SMIN(3), LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(s, fill, LV_PART_KNOB);
    lv_obj_set_style_border_color(s, AMB_BG, LV_PART_KNOB);
    lv_obj_set_style_border_width(s, SMIN(3), LV_PART_KNOB);
    lv_obj_set_style_pad_all(s, SMIN(6), LV_PART_KNOB);
    if (cb) lv_obj_add_event_cb(s, cb, LV_EVENT_ALL, NULL);
    return s;
}

static void park(lv_obj_t* o) {
    if (!o) return;
    lv_obj_set_pos(o, SX(900), SY(600));
    lv_obj_set_hidden(o, true);
}

// ── Track label geometry (issues #151, #177) ────────────────────────────────
// Re-applies what the builder below sets, for themeRestoreTrackLabels() when a
// radio, line-in or TV mode ends. Those handlers used to write Classic's own
// numbers back on every theme: after one radio station this title sat 26px
// high, on top of the artist, until the panel was rebooted (issue #177).
//
// Same AP_* constants and the same font-derived heights as the builder, so
// moving a row moves both.
void amberRestoreTrackLabels(void) {
    if (lbl_artist) {
        lv_obj_set_pos(lbl_artist, SX(AP_R), SY(AP_ARTIST_Y));
        lv_obj_set_size(lbl_artist, SX(AP_RW), lv_font_get_line_height(&font_text_12));
        lv_label_set_long_mode(lbl_artist, LV_LABEL_LONG_SCROLL_CIRCULAR);
    }
    if (lbl_title) {
        lv_obj_set_pos(lbl_title, SX(AP_R), SY(AP_TITLE_Y));
        lv_obj_set_size(lbl_title, SX(AP_RW), SY(AP_TITLE_H));
        lv_label_set_long_mode(lbl_title, LV_LABEL_LONG_DOT);
    }
    if (lbl_album) {
        lv_obj_set_pos(lbl_album, SX(AP_R), SY(AP_ALBUM_Y));
        lv_obj_set_size(lbl_album, SX(AP_RW), lv_font_get_line_height(&font_text_14));
        lv_label_set_long_mode(lbl_album, LV_LABEL_LONG_SCROLL_CIRCULAR);
    }
}

// ── Builder ─────────────────────────────────────────────────────────────────
void buildAmberPlayer() {
    const plr::Layout L = plr::compute(DISPLAY_WIDTH, DISPLAY_HEIGHT,
                                       lv_font_get_line_height(&font_text_14));
    const int art_cx = L.art.x + L.art.w / 2, art_cy = L.art.y + L.art.h / 2;

    scr_main = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(scr_main, AMB_BG, 0);
    lv_obj_set_style_pad_all(scr_main, 0, 0);
    lv_obj_set_style_border_width(scr_main, 0, 0);
    lv_obj_set_scrollable(scr_main, false);
    lv_obj_add_event_cb(scr_main, ap_screen_deleted, LV_EVENT_DELETE, nullptr);

    // Created for API compatibility — THEME_BG_FLAT keeps the blurred art off.
    img_blur_bg = lv_image_create(scr_main);
    lv_obj_set_size(img_blur_bg, SX(800), SY(480));
    lv_obj_set_pos(img_blur_bg, 0, 0);
    lv_obj_set_hidden(img_blur_bg, true);

    // Transparent layers, matching Classic's parenting so setLineInMode() and
    // setTvAudioMode() keep working untouched.
    auto mkLayer = [&](void) {
        lv_obj_t* p = lv_obj_create(scr_main);
        lv_obj_set_size(p, SX(800), SY(480));
        lv_obj_set_pos(p, 0, 0);
        lv_obj_set_style_bg_opa(p, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(p, 0, 0);
        lv_obj_set_style_pad_all(p, 0, 0);
        lv_obj_set_scrollable(p, false);
        lv_obj_set_clickable(p, false);
        return p;
    };
    panel_art   = mkLayer();
    panel_right = mkLayer();

    // ── Left column ground ──────────────────────────────────────────────────
    lv_obj_t* col = ambRect(panel_art, 1, 1, AMB_BG_ART);
    lv_obj_set_size(col, L.col_w, DISPLAY_HEIGHT);
    lv_obj_set_pos(col, 0, 0);
    lv_obj_t* col_edge = ambRect(panel_art, 1, 1, AMB_LINE);
    lv_obj_set_size(col_edge, 1, DISPLAY_HEIGHT);
    lv_obj_set_pos(col_edge, L.col_w, 0);

    // ── Artwork, under the clock band ───────────────────────────────────────
    img_album = lv_image_create(panel_art);
    lv_obj_set_size(img_album, L.art.w, L.art.h);
    lv_obj_set_pos(img_album, L.art.x, L.art.y);
    lv_obj_set_style_radius(img_album, 0, 0);
    lv_obj_set_style_shadow_width(img_album, 0, 0);
    lv_obj_set_style_border_width(img_album, 0, 0);

    art_placeholder = lv_label_create(panel_art);
    lv_label_set_text(art_placeholder, AMB_IC_MUSIC);
    lv_obj_set_style_text_font(art_placeholder, &font_icon_32, 0);
    lv_obj_set_style_text_color(art_placeholder, AMB_TEXT3, 0);
    lv_obj_set_pos(art_placeholder, art_cx - SX(16), art_cy - SY(16));

    // Mode heroes (line-in / TV), centred on the artwork square.
    struct { lv_obj_t** icon; lv_obj_t** sub; const char* glyph; const char* text; } modes[] = {
        { &lbl_linein_icon, &lbl_linein_subtitle, MDI_WAVEFORM,   "LIVE AUDIO" },
        { &lbl_tv_icon,     &lbl_tv_subtitle,     MDI_TELEVISION, "TV AUDIO"   },
    };
    for (auto& m : modes) {
        *m.icon = lv_label_create(panel_art);
        lv_label_set_text(*m.icon, m.glyph);
        lv_obj_set_style_text_font(*m.icon, &lv_font_mdi_80, 0);
        lv_obj_set_style_text_color(*m.icon, AMB_ACCENT, 0);
        lv_obj_set_pos(*m.icon, art_cx - SX(40), art_cy - SY(60));
        lv_obj_set_hidden(*m.icon, true);

        *m.sub = lv_label_create(panel_art);
        lv_label_set_text(*m.sub, m.text);
        lv_obj_set_style_text_font(*m.sub, &font_text_14, 0);
        lv_obj_set_style_text_color(*m.sub, AMB_TEXT3, 0);
        lv_obj_set_style_text_letter_space(*m.sub, 3, 0);
        lv_obj_set_pos(*m.sub, art_cx - SX(44), art_cy + SY(40));
        lv_obj_set_hidden(*m.sub, true);
    }

    // ── Lyrics overlay on the foot of the artwork ───────────────────────────
    // createLyricsOverlay() bottom-aligns itself inside its parent, so a
    // positioned wrapper places it without touching lyrics.cpp. The overlay is
    // hidden whenever lyrics are off, so the scrim only exists while lyrics show.
    ap_lyric_slot = lv_obj_create(panel_art);
    lv_obj_remove_style_all(ap_lyric_slot);
    lv_obj_set_size(ap_lyric_slot, L.scrim.w, L.scrim.h);
    lv_obj_set_pos(ap_lyric_slot, L.scrim.x, L.scrim.y);
    lv_obj_set_scrollable(ap_lyric_slot, false);
    lv_obj_set_clickable(ap_lyric_slot, false);
    createLyricsOverlay(ap_lyric_slot);
    if (lv_obj_t* lyr = lv_obj_get_child(ap_lyric_slot, 0)) {
        const int pad = SMIN(8);
        lv_obj_set_style_bg_color(lyr, AMB_BG, 0);
        lv_obj_set_style_bg_opa(lyr, LV_OPA_80, 0);
        lv_obj_set_style_bg_grad_opa(lyr, LV_OPA_80, 0);
        lv_obj_set_style_radius(lyr, 0, 0);
        lv_obj_set_style_pad_all(lyr, 0, 0);
        lv_obj_set_size(lyr, L.scrim.w, L.scrim.h);
        // Pin it to the top of the slot (createLyricsOverlay() bottom-aligns).
        lv_obj_align(lyr, LV_ALIGN_TOP_LEFT, 0, 0);
        lv_obj_set_style_pad_top(lyr, pad, 0);
        lv_obj_set_style_pad_left(lyr, pad, 0);
        lv_obj_set_style_pad_right(lyr, pad, 0);
        lv_obj_set_style_pad_row(lyr, SMIN(4), 0);

        // Children are prev / current / next, in creation order.
        // The shared overlay uses LV_LABEL_LONG_SCROLL_CIRCULAR, which side-
        // scrolls anything too wide. For a lyric that is wrong: the line is only
        // on screen for a few seconds. LONG_DOT wraps within the label's width and
        // ellipsises once it runs out of HEIGHT. The current line gets a 56 unit
        // box (two rows of font_text_20; spFitLyric() steps the font down for a
        // long line), the next line one 18 unit row. The PREVIOUS line is hidden:
        // it has been sung, and the scrim has no height for it.
        // The current line is pure white, the neighbour a tier down.
        const lv_font_t* fonts[3] = { &font_text_12, &font_text_20, &font_text_12 };
        const lv_color_t cols[3]  = { AMB_TEXT3, AMB_TEXT_HI, AMB_TEXT2 };
        const int        rows[3]  = { 0,             56,            18 };
        for (int i = 0; i < 3; i++) {
            lv_obj_t* l = lv_obj_get_child(lyr, i);
            if (!l) continue;
            if (i == 0) { lv_obj_set_hidden(l, true); continue; }
            lv_obj_set_style_text_font(l, fonts[i], 0);
            lv_obj_set_style_text_color(l, cols[i], 0);
            lv_obj_set_size(l, L.scrim.w - 2 * pad, SMIN(rows[i]));
            lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
            lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_LEFT, 0);
        }
        ap_lyric_cur = lv_obj_get_child(lyr, 1);
    }

    // ── Lyrics on/off chip, on the art's top-right corner ───────────────────
    // A real toggle: gold when lyrics are on, muted when off, with the same
    // setting (and NVS key) as Settings > General > Show synced lyrics. Created
    // after the scrim so it keeps its taps.
    {
        lv_obj_t* lb = lv_button_create(panel_art);
        lv_obj_set_size(lb, L.chip.w, L.chip.h);
        lv_obj_set_pos(lb, L.chip.x, L.chip.y);
        lv_obj_set_style_radius(lb, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(lb, AMB_CARD, 0);
        pressFade(lb);
        lv_obj_set_style_border_color(lb, AMB_BORDER, 0);
        lv_obj_set_style_border_width(lb, 1, 0);
        lv_obj_set_style_shadow_width(lb, 0, 0);
        lv_obj_set_style_pad_all(lb, 0, 0);
        lv_obj_set_ext_click_area(lb, L.btn_ext);
        lv_obj_add_event_cb(lb, ev_lyrics_toggle, LV_EVENT_CLICKED, NULL);
        lv_obj_t* ll = lv_label_create(lb);            // child 0: updateLyricsStatus() colours it
        lv_label_set_text(ll, "Lyrics");
        lv_obj_set_style_text_font(ll, &font_text_12, 0);
        lv_obj_set_style_text_color(ll, AMB_TEXT3, 0);
        lv_obj_center(ll);
        btn_lyrics = lb;
    }

    // Status pill left of the chip ("Fetching lyrics..."). A translucent ground
    // over the art; colTick() hides it while the text is empty.
    lbl_lyrics_status = lv_label_create(panel_art);
    lv_label_set_text(lbl_lyrics_status, "");
    lv_obj_set_pos(lbl_lyrics_status, L.status.x, L.status.y);
    lv_obj_set_size(lbl_lyrics_status, L.status.w, L.status.h);
    lv_label_set_long_mode(lbl_lyrics_status, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_color(lbl_lyrics_status, AMB_TEXT3, 0);
    lv_obj_set_style_text_font(lbl_lyrics_status, &font_text_12, 0);
    lv_obj_set_style_bg_color(lbl_lyrics_status, AMB_BG, 0);
    lv_obj_set_style_bg_opa(lbl_lyrics_status, LV_OPA_70, 0);
    lv_obj_set_style_radius(lbl_lyrics_status, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_pad_left(lbl_lyrics_status, SMIN(12), 0);
    lv_obj_set_style_pad_right(lbl_lyrics_status, SMIN(12), 0);
    lv_obj_set_style_pad_top(lbl_lyrics_status, (L.status.h - lv_font_get_line_height(&font_text_12)) / 2, 0);
    lv_obj_set_hidden(lbl_lyrics_status, true);

    // ── Idle favorites, in place of the artwork ─────────────────────────────
    // Created after the art, lyrics chip and status pill so it covers them, and before
    // the transport row, which stays. Opaque, not clickable itself; hidden until
    // idleTick() has seen 2 s of stable idle. The art, placeholder and mode heroes are
    // not touched, so the code that hides and shows them keeps working.
    ap_fav_since = millis();
    ap_idle_gate.reset();
    ap_fav_shown = false;
    ap_fav_asked = false;
    ap_fav_fv = 0xFFFFFFFFu;
    ap_fav_root = lv_obj_create(panel_art);
    lv_obj_remove_style_all(ap_fav_root);
    lv_obj_set_size(ap_fav_root, L.art.w, L.art.h);
    lv_obj_set_pos(ap_fav_root, L.art.x, L.art.y);
    lv_obj_set_style_bg_color(ap_fav_root, AMB_BG_ART, 0);
    lv_obj_set_style_bg_opa(ap_fav_root, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(ap_fav_root, false);
    lv_obj_set_clickable(ap_fav_root, false);
    {
        const int32_t lh12 = lv_font_get_line_height(&font_text_12);
        lv_obj_t* cap = ambCaption(ap_fav_root, AMB_TEXT3, "FAVORITES", 3);
        lv_obj_set_pos(cap, L.fav_caption.x - L.art.x, L.fav_caption.y - L.art.y + (L.fav_caption.h - lh12) / 2);

        // Sources chip: the same destination as a tap on the art.
        lv_obj_t* sc = lv_button_create(ap_fav_root);
        lv_obj_set_size(sc, L.fav_chip.w, L.fav_chip.h);
        lv_obj_set_pos(sc, L.fav_chip.x - L.art.x, L.fav_chip.y - L.art.y);
        lv_obj_set_style_radius(sc, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(sc, AMB_CARD, 0);
        pressFade(sc);
        lv_obj_set_style_border_color(sc, AMB_BORDER, 0);
        lv_obj_set_style_border_width(sc, 1, 0);
        lv_obj_set_style_shadow_width(sc, 0, 0);
        lv_obj_set_style_pad_all(sc, 0, 0);
        lv_obj_set_ext_click_area(sc, L.btn_ext);
        lv_obj_add_event_cb(sc, ev_album_tap, LV_EVENT_CLICKED, NULL);
        lv_obj_t* scl = lv_label_create(sc);
        lv_label_set_text(scl, "Sources");
        lv_obj_set_style_text_font(scl, &font_text_12, 0);
        lv_obj_set_style_text_color(scl, AMB_TEXT2, 0);
        lv_obj_center(scl);

        const plr::Rect& t0 = L.fav_tile[0];
        const plr::Rect& tl = L.fav_tile[AP_NFAV - 1];
        const int32_t gw = tl.r() - t0.x, gh = tl.b() - t0.y;
        ap_fav_msg = lv_label_create(ap_fav_root);
        lv_obj_set_size(ap_fav_msg, gw, lh12);
        lv_obj_set_pos(ap_fav_msg, t0.x - L.art.x, t0.y - L.art.y + (gh - lh12) / 2);
        lv_label_set_long_mode(ap_fav_msg, LV_LABEL_LONG_DOT);
        lv_obj_set_style_text_align(ap_fav_msg, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_font(ap_fav_msg, &font_text_12, 0);
        lv_obj_set_style_text_color(ap_fav_msg, AMB_TEXT3, 0);
        lv_label_set_text(ap_fav_msg, "Loading favorites...");

        for (int k = 0; k < AP_NFAV; k++) {
            lv_obj_t* c = tileBuild(ap_fav_root, RC_MAX_TILES + k, L.fav_tile[k].w, L.fav_tile[k].h);
            lv_obj_set_pos(c, L.fav_tile[k].x - L.art.x, L.fav_tile[k].y - L.art.y);
        }
    }
    lv_obj_set_hidden(ap_fav_root, true);

    // ── Transport row under the artwork ─────────────────────────────────────
    // Five buttons from plr::compute(); the row never overlaps the art.
    auto rowBtn = [&](const char* icon, const lv_font_t* font, int i,
                      lv_event_cb_t cb, lv_color_t col) {
        lv_obj_t* b = roundBtn(panel_art, icon, font, 0, 0, 1, cb, false, col);
        lv_obj_set_size(b, L.btn[i].w, L.btn[i].h);
        lv_obj_set_pos(b, L.btn[i].x, L.btn[i].y);
        lv_obj_set_ext_click_area(b, L.btn_ext);
        return b;
    };
    // Shuffle/repeat are muted by default: updateUI() lights them when actually on.
    btn_shuffle = rowBtn(AMB_IC_SHUFFLE, &font_icon_24, 0, ev_shuffle, AMB_TEXT3);
    btn_prev    = rowBtn(AMB_IC_PREV,    &font_icon_32, 1, ev_prev,    AMB_TEXT);
    btn_next    = rowBtn(AMB_IC_NEXT,    &font_icon_32, 3, ev_next,    AMB_TEXT);
    btn_repeat  = rowBtn(AMB_IC_REPEAT,  &font_icon_24, 4, ev_repeat,  AMB_TEXT3);

    btn_play = lv_button_create(panel_art);
    lv_obj_set_size(btn_play, L.btn[plr::BTN_PLAY].w, L.btn[plr::BTN_PLAY].h);
    lv_obj_set_pos(btn_play, L.btn[plr::BTN_PLAY].x, L.btn[plr::BTN_PLAY].y);
    lv_obj_set_ext_click_area(btn_play, L.btn_ext);
    lv_obj_set_style_bg_color(btn_play, AMB_ACCENT, 0);
    lv_obj_set_style_bg_color(btn_play, AMB_ACCENT_HI, LV_STATE_PRESSED);
    lv_obj_set_style_radius(btn_play, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_shadow_width(btn_play, 0, 0);
    lv_obj_set_style_border_width(btn_play, 0, 0);
    lv_obj_add_event_cb(btn_play, ev_play, LV_EVENT_CLICKED, NULL);
    lv_obj_t* ico_play = lv_label_create(btn_play);   // child 0: updateUI() swaps glyph and font
    lv_label_set_text(ico_play, AMB_IC_PAUSE);
    lv_obj_set_style_text_font(ico_play, &font_icon_40, 0);
    lv_obj_set_style_text_color(ico_play, AMB_ON_ACCENT, 0);
    lv_obj_center(ico_play);
    // Grey together when the speaker cannot be reached (src/transport_ui.cpp).
    transportUiRegister(btn_play);
    transportUiRegister(btn_prev);
    transportUiRegister(btn_next);
    transportUiRegister(btn_shuffle);
    transportUiRegister(btn_repeat);

    // ── Clock band: time, date, weather above the artwork ───────────────────
    apClockBuild(panel_art, ap_clk, { L.band.x, L.band.y, L.band.w, L.band.h, SMIN(12), SMIN(3) });

    ap_col_timer = lv_timer_create(colTick, 200, nullptr);
    ui_idle::attach(&ap_col_timer);   // paused while dimmed or on the clock screen

    // ── Right column header ─────────────────────────────────────────────────
    lv_obj_t* pill = lv_button_create(panel_right);
    lv_obj_set_size(pill, SX(AP_PILL_W), SY(AP_HEAD_H));
    lv_obj_set_pos(pill, SX(AP_R), SY(AP_HEAD_Y));
    lv_obj_set_style_radius(pill, SMIN(AP_HEAD_H / 2), 0);
    lv_obj_set_style_bg_color(pill, AMB_CARD, 0);
    lv_obj_set_style_border_color(pill, AMB_BORDER, 0);
    lv_obj_set_style_border_width(pill, 1, 0);
    lv_obj_set_style_shadow_width(pill, 0, 0);
    lv_obj_set_style_pad_all(pill, 0, 0);
    // A row: dot, name, chevron. The padding puts them where their absolute
    // positions used to be. The battery badge sat between name and chevron
    // until v2.0.7; it now has the bottom row, with the sleep timer.
    lv_obj_set_flex_flow(pill, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(pill, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_left(pill, SX(14), 0);
    lv_obj_set_style_pad_right(pill, SX(7), 0);
    lv_obj_set_style_pad_column(pill, SX(8), 0);
    pressFade(pill);
    lv_obj_add_event_cb(pill, ev_devices, LV_EVENT_CLICKED, NULL);

    // Green is reserved for live playback state - this dot, and a healthy
    // battery in the bottom row (issue #165), are the only places it appears.
    lv_obj_t* dot = ambRoundRect(pill, 7, 7, 4, AMB_LIVE);

    lbl_device_name = lv_label_create(pill);
    lv_label_set_text(lbl_device_name, "Now Playing");
    // Grows into whatever the row leaves. DOT needs a bounded height as well.
    lv_obj_set_flex_grow(lbl_device_name, 1);
    lv_obj_set_height(lbl_device_name, lv_font_get_line_height(&font_text_14));
    lv_label_set_long_mode(lbl_device_name, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_color(lbl_device_name, AMB_TEXT, 0);
    lv_obj_set_style_text_font(lbl_device_name, &font_text_14, 0);

    lv_obj_t* chev = lv_label_create(pill);
    lv_label_set_text(chev, AMB_IC_CHEV);
    lv_obj_set_style_text_font(chev, &font_icon_16, 0);
    lv_obj_set_style_text_color(chev, AMB_TEXT3, 0);

    // Groups / queue / settings, right-aligned in that order. The Groups button
    // used to be reachable only from Settings; it is a first-class control now,
    // and the LRC indicator it replaces became the Lyrics on/off button under the
    // artwork.
    const int chip = AP_HEAD_H, gap = 10;
    const int grp_x = AP_RIGHT - chip * 3 - gap * 2;
    lv_obj_t* grp = roundBtn(panel_right, AMB_IC_GROUPS, &font_icon_24,
                             grp_x, AP_HEAD_Y, chip, ev_group_btn, true, AMB_TEXT2);
    lv_obj_set_ext_click_area(grp, 8);
    // Count badge on the chip's top-right. Not clickable, so
    // the tap reaches the button.
    ap_grp_badge = lv_obj_create(panel_right);
    lv_obj_remove_style_all(ap_grp_badge);
    lv_obj_set_size(ap_grp_badge, SMIN(18), SMIN(18));
    lv_obj_set_pos(ap_grp_badge, SX(grp_x + 30), SY(14));
    lv_obj_set_style_radius(ap_grp_badge, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(ap_grp_badge, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(ap_grp_badge, false);
    lv_obj_set_clickable(ap_grp_badge, false);
    ap_grp_badge_lbl = ambLabel(ap_grp_badge, &font_text_12, AMB_TEXT2, "");
    lv_obj_center(ap_grp_badge_lbl);
    grpBadgeRefresh(true);

    btn_queue = roundBtn(panel_right, AMB_IC_QUEUE, &font_icon_24,
                         AP_RIGHT - chip * 2 - gap, AP_HEAD_Y, chip, ev_queue, true, AMB_TEXT2);
    lv_obj_set_ext_click_area(btn_queue, 8);
    // The gear had no ext_click_area while the queue button beside it gets 8
    // (#203). It sits hard in the top-right corner, where GT911 reports land
    // slightly outside the glyph, so it was the one header control people
    // missed. Same 8px as its neighbour - the corner means the extra area on
    // the top and right simply falls off-screen and costs nothing, while the
    // left and bottom edges gain the margin that was missing.
    lv_obj_t* gear = roundBtn(panel_right, AMB_IC_GEAR, &font_icon_24,
             AP_RIGHT - chip, AP_HEAD_Y, chip, ev_settings, true, AMB_TEXT2);
    lv_obj_set_ext_click_area(gear, 8);

    // ── Track meta ──────────────────────────────────────────────────────────
    // Geometry for all three comes from amberRestoreTrackLabels(), below.
    lbl_artist = lv_label_create(panel_right);
    lv_obj_set_pos(lbl_artist, SX(AP_R), SY(AP_ARTIST_Y));
    // Height from the FONT, not a design-space constant. SY() scales by 1.25 on
    // the 7" while font_text_12 goes montserrat_12 -> montserrat_16 (line height
    // 15 -> 18): two knobs moving at different rates, so a fixed SY(18) box only
    // ever fitted by luck. Deriving it keeps box and glyphs together on both
    // panels, and makes `size.y > height` - the vertical-scroll trigger in
    // lv_label.c - unreachable.
    lv_obj_set_size(lbl_artist, SX(AP_RW), lv_font_get_line_height(&font_text_12));
    // Scrolls, like the SonosESP and Immersive themes have always done. Amber
    // was the only player that ellipsised instead, so a radio stream - where
    // this line carries the programme name, not a short artist - was cut off
    // with no way to read the rest (issue #151). LVGL only animates when the
    // text actually overflows, so anything that fits still sits perfectly still.
    lv_label_set_long_mode(lbl_artist, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_label_set_text(lbl_artist, "");
    lv_obj_set_style_text_color(lbl_artist, AMB_ACCENT, 0);
    lv_obj_set_style_text_font(lbl_artist, &font_text_12, 0);
    lv_obj_set_style_text_letter_space(lbl_artist, 3, 0);

    // WRAP, not SCROLL_CIRCULAR: the canvas note is explicit that the title
    // should break to a second line and truncate rather than scroll past the
    // edge. Two lines of font_text_32 fit AP_TITLE_H exactly.
    lbl_title = lv_label_create(panel_right);
    lv_obj_set_pos(lbl_title, SX(AP_R), SY(AP_TITLE_Y));
    lv_obj_set_size(lbl_title, SX(AP_RW), SY(AP_TITLE_H));
    lv_label_set_long_mode(lbl_title, LV_LABEL_LONG_DOT);
    lv_label_set_text(lbl_title, "Not Playing");
    lv_obj_set_style_text_color(lbl_title, AMB_TEXT, 0);
    lv_obj_set_style_text_font(lbl_title, &font_text_32, 0);

    lbl_album = lv_label_create(panel_right);
    lv_obj_set_pos(lbl_album, SX(AP_R), SY(AP_ALBUM_Y));
    lv_obj_set_size(lbl_album, SX(AP_RW), lv_font_get_line_height(&font_text_14));
    lv_label_set_long_mode(lbl_album, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_label_set_text(lbl_album, "");
    lv_obj_set_style_text_color(lbl_album, AMB_TEXT3, 0);
    lv_obj_set_style_text_font(lbl_album, &font_text_14, 0);

    // ── Progress ────────────────────────────────────────────────────────────
    slider_progress = amberSlider(panel_right, AP_R, AP_PROG_Y, AP_RW, AMB_ACCENT, ev_progress);
    // Overrides amberSlider()'s 0-100, which is right for the volume below and
    // far too coarse for a track position — see PROGRESS_SLIDER_MAX.
    lv_slider_set_range(slider_progress, 0, PROGRESS_SLIDER_MAX);

    lbl_time = lv_label_create(panel_right);
    lv_obj_set_pos(lbl_time, SX(AP_R), SY(AP_TIME_Y));
    lv_label_set_text(lbl_time, "0:00");
    lv_obj_set_style_text_color(lbl_time, AMB_TEXT3, 0);
    lv_obj_set_style_text_font(lbl_time, &font_text_14, 0);

    lbl_time_remaining = lv_label_create(panel_right);
    lv_obj_set_pos(lbl_time_remaining, SX(AP_RIGHT - 60), SY(AP_TIME_Y));
    lv_obj_set_size(lbl_time_remaining, SX(60), SY(18));
    // CLIP, not DOT: this is a clock value in a fixed box and an ellipsised time
    // reads as a glitch.
    lv_label_set_long_mode(lbl_time_remaining, LV_LABEL_LONG_CLIP);
    lv_obj_set_style_text_align(lbl_time_remaining, LV_TEXT_ALIGN_RIGHT, 0);
    lv_label_set_text(lbl_time_remaining, "-0:00");
    lv_obj_set_style_text_color(lbl_time_remaining, AMB_TEXT3, 0);
    lv_obj_set_style_text_font(lbl_time_remaining, &font_text_14, 0);

    // ── Next-up, in the time row between elapsed and remaining ──────────────
    // lbl_next_artist and img_next_album stay parked: updateUI() writes them and
    // there is no height left to show them.
    {
        const int cap_w = SX(50);
        lbl_next_header = ambCaption(panel_right, AMB_TEXT3, "NEXT", 3);
        lv_obj_set_pos(lbl_next_header, L.next_up.x, L.next_up.y + 1);

        // Height bounded and scrolling: DOT with an unbounded height wraps instead
        // of truncating, and a next-track title long enough to need it is worth reading.
        lbl_next_title = lv_label_create(panel_right);
        lv_label_set_text(lbl_next_title, "");
        lv_obj_set_pos(lbl_next_title, L.next_up.x + cap_w, L.next_up.y);
        lv_obj_set_size(lbl_next_title, L.next_up.w - cap_w, L.next_up.h);
        lv_label_set_long_mode(lbl_next_title, LV_LABEL_LONG_SCROLL_CIRCULAR);
        lv_obj_set_style_text_font(lbl_next_title, &font_text_14, 0);
        lv_obj_set_style_text_color(lbl_next_title, AMB_TEXT2, 0);

        lbl_next_artist = lv_label_create(panel_right);
        lv_label_set_text(lbl_next_artist, "");
        lv_obj_set_size(lbl_next_artist, SX(100), lv_font_get_line_height(&font_text_12));
        lv_obj_set_style_text_font(lbl_next_artist, &font_text_12, 0);
        lv_obj_set_style_text_color(lbl_next_artist, AMB_TEXT3, 0);
        park(lbl_next_artist);

        img_next_album = lv_image_create(panel_right);
        lv_obj_set_size(img_next_album, SMIN(40), SMIN(40));
        park(img_next_album);
    }

    // ── Tile row ────────────────────────────────────────────────────────────────────────────────────────────
    // Tiles are sized once, here, from the live pixel area: how many fit follows
    // from the fonts' line heights, with no per-panel branch. Taps start the item
    // off the UI thread; feedbackBegin() runs only when a task was started.
    {
        const int32_t W = L.tiles.w, H = L.tiles.h, gap = SMIN(6);
        const int32_t lh14 = lv_font_get_line_height(&font_text_14);
        const int32_t lh12 = lv_font_get_line_height(&font_text_12);
        const int32_t lhic = lv_font_get_line_height(&font_icon_16);
        const int32_t pad_t = SY(3), pad_b = SY(4), pad_x = SX(8);
        const int32_t minW = SX(118);
        const int32_t minH = pad_t + lh14 + (lh12 > lhic ? lh12 : lhic) + pad_b;
        int32_t cols = (W + gap) / (minW + gap);
        int32_t rows = (H + gap) / (minH + gap);
        if (cols < 1) cols = 1; else if (cols > 4) cols = 4;
        if (rows < 1) rows = 1; else if (rows > 2) rows = 2;
        const int32_t tile_w = (W - (cols - 1) * gap) / cols;
        const int32_t tile_h = (H - (rows - 1) * gap) / rows;
        const int32_t ic_w = lhic;
        ap_grid_slots = (int)(cols * rows);

        for (int i = 0; i < RC_MAX_TILES; i++) {
            lv_obj_t* c = tileBuild(panel_right, i, tile_w, tile_h);
            if (i < ap_grid_slots) {
                lv_obj_set_pos(c, L.tiles.x + (i % cols) * (tile_w + gap),
                                  L.tiles.y + (i / cols) * (tile_h + gap));
            } else {
                park(c);
            }
        }

        // The equaliser: three bars the size of a tile's type icon, built once and moved onto the
        // playing tile by gridHighlight(). Hidden until then.
        ap_eq_h = lhic;
        ap_eq = lv_obj_create(panel_right);
        lv_obj_set_size(ap_eq, ic_w, lhic);
        lv_obj_set_style_bg_opa(ap_eq, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(ap_eq, 0, 0);
        lv_obj_set_style_pad_all(ap_eq, 0, 0);
        lv_obj_remove_flag(ap_eq, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(ap_eq, LV_OBJ_FLAG_SCROLLABLE);
        {
            const int32_t bw = (ic_w - 2 * SMIN(2)) / 3 > 1 ? (ic_w - 2 * SMIN(2)) / 3 : 1;
            for (int k = 0; k < 3; k++) {
                lv_obj_t* b = lv_obj_create(ap_eq);
                ap_eq_bar[k] = b;
                lv_obj_remove_flag(b, LV_OBJ_FLAG_CLICKABLE);
                lv_obj_remove_flag(b, LV_OBJ_FLAG_SCROLLABLE);
                lv_obj_set_style_bg_color(b, AMB_LIVE, 0);
                lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
                lv_obj_set_style_border_width(b, 0, 0);
                lv_obj_set_style_radius(b, 1, 0);
                lv_obj_set_style_pad_all(b, 0, 0);
                lv_obj_set_width(b, bw);
                lv_obj_set_x(b, k * (bw + SMIN(2)));
                eqBarCb(b, ap_eq_h * (k == 1 ? 90 : k == 0 ? 55 : 75) / 100);
            }
        }
        park(ap_eq);
        lv_obj_add_flag(ap_eq, LV_OBJ_FLAG_HIDDEN);

        ap_grid_empty = lv_label_create(panel_right);
        lv_obj_set_size(ap_grid_empty, W, lh12);
        lv_obj_set_pos(ap_grid_empty, L.tiles.x, L.tiles.y + (H - lh12) / 2);
        lv_label_set_long_mode(ap_grid_empty, LV_LABEL_LONG_DOT);
        lv_obj_set_style_text_align(ap_grid_empty, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_font(ap_grid_empty, &font_text_12, 0);
        lv_obj_set_style_text_color(ap_grid_empty, AMB_TEXT3, 0);
        lv_label_set_text(ap_grid_empty, "Play something to fill this space");
        favoritesRequestRefresh();
    }

    // ── Volume ──────────────────────────────────────────────────────────────
    // The ring (ui_volume_ring.cpp) replaced the slider row. slider_vol and btn_mute
    // are still created because updateUI() and the line-in/TV handlers dereference
    // them without a null check; they stay hidden and off-canvas, and nothing
    // touches them.
    btn_mute = roundBtn(panel_right, AMB_IC_VOL, &font_icon_24,
                        AP_R, AP_TIME_Y, 28, ev_mute, false, AMB_TEXT3);   // label child 0
    park(btn_mute);
    slider_vol = amberSlider(panel_right, AP_R, AP_TIME_Y, AP_RW, AMB_TEXT_BRIGHT, ev_vol_slider);
    park(slider_vol);
    volumeRingCreate(panel_right, L.ring.x, L.ring.y, L.ring.w, L.arc_w);

    // ── Battery and sleep timer, in the slots beside the ring (issues #165, #173) ─
    //   left   the selected speaker's battery. Hidden for a speaker without one.
    //   right  the sleep timer: "Sleep", or the minutes left in gold.
    // Each is aligned to the outer edge of its slot, centred on the ring.
    {
        auto slot = [&](const plr::Rect& r) {
            lv_obj_t* o = lv_obj_create(panel_right);
            lv_obj_remove_style_all(o);
            lv_obj_set_pos(o, r.x, r.y);
            lv_obj_set_size(o, r.w, r.h);
            lv_obj_set_scrollable(o, false);
            lv_obj_set_clickable(o, false);
            return o;
        };
        lv_obj_t* bat = batteryBadgeCreate(slot(L.slot_l), BATTERY_BADGE_CURRENT);
        lv_obj_align(bat, LV_ALIGN_LEFT_MID, 0, 0);

        // Shared with Classic and Immersive (ui_sleep_button.cpp): one
        // implementation of the countdown, its colours and its tap target.
        lv_obj_align(sleepButtonCreate(slot(L.slot_r), SLEEP_BTN_PILL), LV_ALIGN_RIGHT_MID, 0, 0);
    }

    // ── Overlays ────────────────────────────────────────────────────────────
    // Created LAST so they sit above both panels with no z-order juggling, and
    // parented to the screen rather than to a panel — setLineInMode() and
    // setTvAudioMode() hide panel children wholesale, which would take an open
    // overlay down with them.
    // Wi-Fi badge: parent is the screen, above the panels, under the overlays.
    wifiBadgeCreate(scr_main);

    amberBuildOverlays(scr_main);
}
