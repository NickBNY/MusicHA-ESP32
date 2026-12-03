/**
 * "Amber" player theme — artboard 1a of "SonosESP Amber".
 *
 * A flat two-column panel: artwork edge to edge down the left with a shelf
 * beneath it, and every control permanently visible on the right. Nothing here
 * tints from the album; the ground is fixed (THEME_BG_FLAT) and gold is the only
 * action colour.
 *
 * ── What the canvas changed, and why it is built this way ──────────────────
 *   - Artwork runs to the panel edges: no margin, no rounded card floating on
 *     black. The registry row therefore places it at the origin at 344 square.
 *   - The title WRAPS to two lines and ellipsises rather than side-scrolling.
 *     The other themes use LV_LABEL_LONG_SCROLL_CIRCULAR, which walks a long
 *     title past the edge forever; the canvas note calls that out specifically.
 *   - Lyrics live in the artwork column's shelf instead of taking the screen, so
 *     the transport never disappears behind a lyric.
 *   - The shelf shows Next-up OR lyrics, never both — see shelfSwapCb().
 *
 * ── Grid (800x480 design space, wrapped in SX/SY/SMIN) ──────────────────────
 *   left column   x   0 .. 344   artwork 344 square at the origin
 *   top strip     y   0 ..  34   clock, date, weather over the art (SMIN)
 *   transport     y 268 .. 344   scrim over the art's foot, five buttons (SMIN)
 *   shelf         y 344 .. 480   next-up / lyrics
 *   right column  x 370 .. 778
 *   recents grid  y 284 .. 428   auto-sized tiles, see the arithmetic below
 *
 * CONTRACT (ui_theme.h): a builder MUST assign every player widget global —
 * updateUI() and the line-in/TV handlers dereference them without null checks.
 * Widgets this layout does not show are created and parked off-canvas.
 */

#include "ui_common.h"
#include "ui_battery.h"
#include "lyrics.h"
#include "ui_icons.h"
#include "ui_theme.h"
#include "ui_fonts.h"
#include "amber_icons.h"
#include "amber.h"
#include "ui_sleep_button.h"   // the sleep timer, shared with the other players
#include "clock_screen.h"      // clock_12h, for the shelf clock (#199)
#include "favorites.h"         // favourites feed the recents grid
#include "recents.h"           // recents ring, shown in the grid
#include "action_feedback.h"   // START feedback on a tapped tile
#include "config.h"
#include <time.h>
#include <ctype.h>

// ── Grid ────────────────────────────────────────────────────────────────────
#define AP_ART        344                  // artwork column width AND art edge
#define AP_SHELF_Y    AP_ART               // 344
#define AP_SHELF_H    (480 - AP_ART)       // 136
#define AP_SHELF_PAD  20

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
// Right column, top to bottom. The transport moved onto the foot of the artwork,
// so the rows below the progress bar now carry the volume row and the recents grid.
//
//   artist 72 | title 100..178 | album 180 | progress 206 | times 218
//   volume 248..276 | recents grid 284..428 | bottom band 432..480
#define AP_ARTIST_Y   72
#define AP_TITLE_Y    100
#define AP_TITLE_H    78
#define AP_ALBUM_Y    180
#define AP_PROG_Y     206
#define AP_TIME_Y     218
#define AP_VOL_Y      258                  // slider; mute button AP_VOL_Y-10, readout AP_VOL_Y-6
#define AP_GRID_Y     284
#define AP_GRID_H     144
#define AP_BAND_Y     432                  // battery / sleep band to the bottom edge
#define AP_LYR_BTN_W  116                  // Lyrics on/off button in the shelf

// Top strip and transport bar, in ART-SQUARE design units (all through SMIN so they
// track the square: 344 on the 4", 430 on the 7").
#define AP_STRIP_H    34
#define AP_BAR_Y      268
#define AP_BAR_H      (AP_ART - AP_BAR_Y)  // 76

// ── Recents grid arithmetic (design.md section C) ───────────────────────────
// W = SX(408), H = SY(144), gap = SMIN(6); minW = SX(118);
// minH = SY(3) + lh(text_14) + max(lh(text_12), lh(icon_16)) + SY(4).
// cols = clamp((W+gap)/(minW+gap), 1, 4), rows = clamp((H+gap)/(minH+gap), 1, 3),
// tile_w = (W-(cols-1)*gap)/cols, tile_h = (H-(rows-1)*gap)/rows.
//   4" (800x480): W 408, H 144, gap 6, minW 118, minH ~41 -> 3 x 3 tiles of 132 x 44.
//   7" (1024x600): W 522, H 180, gap 7, minW 151, minH ~53 -> 3 x 3 tiles of 169 x 55.
// RC_MAX_TILES objects are built once (cols <= 4, rows <= 3); the ones beyond
// cols*rows stay parked and hidden.
#define RC_MAX_TILES  12

static lv_obj_t* ap_shelf_next = nullptr;   // the "NEXT" block
static lv_obj_t* ap_next_rule  = nullptr;   // the hairline after the NEXT caption
static lv_obj_t* ap_lyric_slot = nullptr;   // the lyrics overlay's wrapper
static lv_obj_t* ap_lyric_cur  = nullptr;   // the current line, auto-fitted
static lv_timer_t* ap_shelf_timer = nullptr;

// ── Top strip and the recents grid ──────────────────────────────────────────
static lv_obj_t* ap_strip      = nullptr;   // time / date / weather over the art's top
static lv_obj_t* ap_strip_time = nullptr;
static lv_obj_t* ap_strip_date = nullptr;
static lv_obj_t* ap_strip_wx   = nullptr;   // icon + temperature, hidden when stale
static lv_obj_t* ap_strip_wx_icon = nullptr;
static lv_obj_t* ap_strip_wx_temp = nullptr;
struct ApTile {
    lv_obj_t* card;
    lv_obj_t* title;
    lv_obj_t* icon;
    lv_obj_t* sub;
    char      src;        // 'R' ring, 'F' favourites
    int       idx;
    uint32_t  key;
};
static ApTile    ap_tile[RC_MAX_TILES];
static int       ap_grid_slots = 0;                 // cols * rows
static lv_obj_t* ap_grid_empty = nullptr;           // caption shown when nothing to list
static uint32_t  ap_grid_rv = 0xFFFFFFFFu;          // recentsVersion() last painted
static uint32_t  ap_grid_fv = 0xFFFFFFFFu;          // favoritesVersion() last painted
static void gridSync(void);
static void stripTick(void);

// ── Shelf clock (#199) ──────────────────────────────────────────────────────
// A third, mutually exclusive occupant of the shelf. Built unconditionally and
// parked hidden so the Settings toggle takes effect on the next 200ms tick
// without rebuilding the screen.
static lv_obj_t* ap_shelf_clock = nullptr;
static lv_obj_t* ap_clk_time    = nullptr;
static lv_obj_t* ap_clk_ampm    = nullptr;
static lv_obj_t* ap_clk_date    = nullptr;
static lv_obj_t* ap_clk_sec     = nullptr;
static lv_obj_t* ap_clk_wx      = nullptr;   // the weather column, hidden when stale
static lv_obj_t* ap_clk_wx_icon = nullptr;
static lv_obj_t* ap_clk_wx_temp = nullptr;
static void shelfClockTick(void);

// Repaint caches for the ticks below. File scope so ap_screen_deleted() can reset
// them: a rebuilt player (themeSet) must repaint at once, not at the next change.
static int    ap_shelf_last_min  = -1;
static int    ap_shelf_last_day  = -1;
static int    ap_small_last_min  = -2;
static int    ap_strip_last_day  = -1;
static int    ap_strip_wx_sig    = -1;     // what the weather labels last showed
static bool   ap_small_last_12h  = false;
static uint32_t ap_small_stopped_ms = 0;   // millis() when ui_playing went false, 0 = playing
static String ap_lyric_last;


// Defined below, next to the reasoning for it; used by shelfSwapCb() above it.
static void spFitLyric(lv_obj_t* lbl, const char* text);

// ── Shelf ownership ─────────────────────────────────────────────────────────
// The canvas shows Next-up and the lyrics as mutually exclusive occupants of the
// same shelf (`shelfNext: !s.lyrics`), but nothing in the project broadcasts a
// "lyrics became visible" event: setLyricsVisible() just toggles the overlay's
// hidden flag, and updateUI() independently toggles the four lbl_next_* widgets.
// Polling the overlay's flag is the only way to reconcile the two without
// reaching into lyrics.cpp or updateUI(), both of which every other theme shares.
// 200ms is far below the rate either side actually changes.
static void shelfSwapCb(lv_timer_t*) {
    if (!ap_shelf_next || !ap_lyric_slot) return;

    gridSync();
    stripTick();
    // The lyrics toggle shares the shelf's top-right corner with the big clock's
    // weather column, so it steps aside while that clock is showing. It is still
    // reachable in Settings, where the two are mutually exclusive anyway.
    if (btn_lyrics) lv_obj_set_hidden(btn_lyrics, amber_shelf_clock);

    // The clock takes the WHOLE shelf when it is on - it replaces Next-up and
    // the lyrics both, which is the point of it (#199). Checked before either,
    // so neither can claim the space back on a later tick.
    if (ap_shelf_clock && amber_shelf_clock) {
        lv_obj_set_hidden(ap_shelf_clock, false);
        lv_obj_set_hidden(ap_shelf_next,  true);
        lv_obj_set_hidden(ap_lyric_slot,  true);
        shelfClockTick();
        return;
    }
    if (ap_shelf_clock) lv_obj_set_hidden(ap_shelf_clock, true);
    lv_obj_set_hidden(ap_lyric_slot, false);

    lv_obj_t* lyr = lv_obj_get_child(ap_lyric_slot, 0);
    const bool lyrics_showing = lyr && !lv_obj_is_hidden(lyr);
    if (lyrics_showing) lv_obj_set_hidden(ap_shelf_next, true);
    else                lv_obj_set_hidden(ap_shelf_next, false);

    // The lyrics status ("Fetching lyrics...") uses the NEXT caption's row, so the
    // caption and its rule fade out while it shows. Opacity, not the hidden flag:
    // updateUI() and radio mode own lbl_next_header's hidden flag.
    if (lbl_lyrics_status && lbl_next_header) {
        const lv_opa_t opa = lv_label_get_text(lbl_lyrics_status)[0] != '\0' ? LV_OPA_TRANSP : LV_OPA_COVER;
        if (lv_obj_get_style_opa(lbl_next_header, LV_PART_MAIN) != opa) {   // no redraw per tick
            lv_obj_set_style_opa(lbl_next_header, opa, 0);
            if (ap_next_rule) lv_obj_set_style_opa(ap_next_rule, opa, 0);
        }
    }

    // Refit when the line changes. Compared by content rather than by index so a
    // repeated line (choruses repeat) does not re-measure, and a track change
    // that lands on the same index does.
    if (!lyrics_showing || !ap_lyric_cur) return;
    const char* cur = lyricsCurrentText();
    if (cur && ap_lyric_last != cur) {
        ap_lyric_last = cur;
        spFitLyric(ap_lyric_cur, cur);
    }
}

// ── Shelf clock tick (#199) ─────────────────────────────────────────────────
// Driven from shelfSwapCb, so it inherits that timer's 200ms rather than adding
// a second one. getLocalTime() is called with a ZERO timeout: this runs on the
// LVGL task, which is the watchdog-subscribed one, and the blocking form would
// park the whole UI for its timeout every tick before NTP has synced.
static void shelfClockTick(void) {
    if (!ap_clk_time) return;

    int& last_min = ap_shelf_last_min;
    int& last_day = ap_shelf_last_day;

    struct tm t;
    if (!getLocalTime(&t, 0)) {
        if (last_min != -1) {              // only repaint on the transition
            lv_label_set_text(ap_clk_time, "--:--");
            if (ap_clk_ampm) lv_label_set_text(ap_clk_ampm, "");
            if (ap_clk_date) lv_label_set_text(ap_clk_date, "WAITING FOR TIME");
            last_min = -1;
            last_day = -1;
        }
        if (ap_clk_sec) lv_obj_set_width(ap_clk_sec, 1);
        return;
    }

    char buf[64];

    if (t.tm_min != last_min) {
        last_min = t.tm_min;
        strftime(buf, sizeof(buf), clock_12h ? "%I:%M" : "%H:%M", &t);
        // 12h drops the leading zero - "9:05", not "09:05". 24h keeps it, since
        // a 24-hour clock without it reads as a typo.
        const char* shown = (clock_12h && buf[0] == '0') ? buf + 1 : buf;
        lv_label_set_text(ap_clk_time, shown);

        if (ap_clk_ampm) {
            if (clock_12h) {
                strftime(buf, sizeof(buf), "%p", &t);
                lv_label_set_text(ap_clk_ampm, buf);
            } else {
                lv_label_set_text(ap_clk_ampm, "");
            }
        }
    }

    if (ap_clk_date && t.tm_yday != last_day) {
        last_day = t.tm_yday;
        // "%-d" is not portable to newlib, so the zero-padded day stays and the
        // whole string is uppercased in place - same as amberFaceTick().
        strftime(buf, sizeof(buf), "%A %d %B", &t);
        for (char* c = buf; *c; c++) *c = (char)toupper((unsigned char)*c);
        lv_label_set_text(ap_clk_date, buf);
    }

    // ── Weather ─────────────────────────────────────────────────────────────
    // Re-read every tick rather than cached: clockBgTask writes these from
    // another task whenever the screensaver is up, so there is no event to hang
    // a refresh off, and relabelling two short strings at 5Hz costs nothing
    // next to the 48px digits above.
    if (ap_clk_wx) {
        // Keep the data coming without the screensaver. Rate-limited inside,
        // and we are on the LVGL task here, which is what it requires.
        clockRequestWeatherRefresh();

        const bool have_wx = clock_weather_enabled && clock_wx_valid;
        lv_obj_set_hidden(ap_clk_wx, !have_wx);
        if (have_wx) {
            // amberSky(), NOT wmoGlyph(). The lv_font_amber_wx_* faces carry
            // exactly three glyphs, at U+E000..U+E002. wmoGlyph() returns
            // Weather-Icons codepoints at U+F0xx, which live in a different
            // font entirely — pairing the two renders a tofu box, which is
            // precisely what the first cut of this did. It also keeps the
            // player's sky icon identical to the Amber screensaver face.
            lv_label_set_text(ap_clk_wx_icon, amberSky(clock_wx_wmo));
            // Bare degree, no C/F suffix: clock_wx_temp is already in the unit
            // the user picked (Open-Meteo is queried with it), and the Amber
            // face prints "18°" the same way.
            lv_label_set_text_fmt(ap_clk_wx_temp, "%d°", clock_wx_temp);
        }
    }

    // +1 so the bar is full on :59 rather than one step short of the minute.
    if (ap_clk_sec) {
        const int32_t w = SX(AP_ART - AP_SHELF_PAD * 2) * (t.tm_sec + 1) / 60;
        lv_obj_set_width(ap_clk_sec, w > 1 ? w : 1);
    }
}

// ── Recents grid ────────────────────────────────────────────────────────────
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
        if (i >= n || i >= ap_grid_slots) { lv_obj_set_hidden(t.card, true); continue; }
        const recents::Item& it = pick[i];
        const char* title; const char* sub;
        if (it.src == 'F') { title = fs[it.idx].title; sub = fs[it.idx].sub; }
        else               { title = rs[it.idx].title; sub = rs[it.idx].sub; }
        t.src = it.src; t.idx = it.idx; t.key = it.key;
        lv_label_set_text(t.title, title);
        lv_label_set_text(t.icon, it.type == 'S' ? AMB_IC_RADIO : it.type == 'A' ? AMB_IC_MUSIC : AMB_IC_STAR);
        lv_label_set_text(t.sub, sub);
        lv_obj_set_hidden(t.card, false);
    }
    if (ap_grid_empty) lv_obj_set_hidden(ap_grid_empty, n > 0);
}

// True when the tapped tile's title is the album, station or track already playing, so the
// press cannot change the source key and feedback must confirm on "playing" alone.
static bool tileIsCurrent(const char* title) {
    if (!title || !title[0]) return false;
    SonosDevice* d = sonos.getCurrentDevice();
    if (!d) return false;
    SemaphoreHandle_t mtx = sonos.getDeviceMutex();
    if (xSemaphoreTake(mtx, pdMS_TO_TICKS(10)) != pdTRUE) return true;   // unknown: avoid a false failure
    const bool same = d->currentAlbum == title || d->radioStationName == title || d->currentTrack == title;
    xSemaphoreGive(mtx);
    return same;
}
static void tileTapCb(lv_event_t* e) {
    lv_obj_t* card = (lv_obj_t*)lv_event_get_target(e);
    const int i = (int)(intptr_t)lv_obj_get_user_data(card);
    if (i < 0 || i >= RC_MAX_TILES) return;
    const ApTile& t = ap_tile[i];
    const bool started = (t.src == 'F') ? favoritesPlayChecked(t.idx, t.key)
                                        : recentsPlayTile(t.idx, t.key);
    if (started) feedbackBegin(action_fb::START, card, tileIsCurrent(lv_label_get_text(t.title)));
}

// ── Top strip (artwork top) ─────────────────────────────────────────────────
// Time, date and weather in one translucent row over the art. getLocalTime() has a
// ZERO timeout for the reason given at shelfClockTick(): this is the LVGL task.
// Weather is display only, fed by clockRequestWeatherRefresh() (rate limited inside,
// LVGL task only), exactly as shelfClockTick() does; no new network path.
//
// Shown while music plays. Once playback has been stopped or paused for 2s it
// hides: the screensaver clock covers that state per the clock settings. The 2s
// grace is the same debounce checkClockTrigger() uses, and for the same reason:
// Sonos reports isPlaying=false for ~300-500ms between HLS tracks, which would
// otherwise blink the strip on every track change.
#define AP_STRIP_GRACE_MS 2000
static void stripTick(void) {
    if (!ap_strip) return;

    bool show = !amber_shelf_clock;   // the big shelf clock already shows the time
    if (ui_playing) {
        ap_small_stopped_ms = 0;
    } else if (lv_obj_is_hidden(ap_strip)) {
        // The grace only delays HIDING, so a fresh build with nothing playing
        // never flashes the strip.
        show = false;
    } else {
        if (ap_small_stopped_ms == 0) ap_small_stopped_ms = millis() | 1u;   // 0 means "playing"
        if (millis() - ap_small_stopped_ms >= AP_STRIP_GRACE_MS) show = false;
    }
    if (lv_obj_is_hidden(ap_strip) == show) lv_obj_set_hidden(ap_strip, !show);
    if (!show) {
        // Not painted while hidden: force a repaint when it comes back.
        ap_small_last_min = -2;
        ap_strip_last_day = -1;
        ap_strip_wx_sig = -1;
        return;
    }

    struct tm t;
    if (!getLocalTime(&t, 0)) {
        if (ap_small_last_min != -1) {
            lv_label_set_text(ap_strip_time, "--:--");
            lv_label_set_text(ap_strip_date, "");
            ap_small_last_min = -1;
            ap_strip_last_day = -1;
        }
    } else {
        if (t.tm_min != ap_small_last_min || clock_12h != ap_small_last_12h) {
            ap_small_last_min = t.tm_min;
            ap_small_last_12h = clock_12h;
            char buf[16];
            strftime(buf, sizeof(buf), clock_12h ? "%I:%M %p" : "%H:%M", &t);
            lv_label_set_text(ap_strip_time, (clock_12h && buf[0] == '0') ? buf + 1 : buf);
        }
        if (t.tm_yday != ap_strip_last_day) {
            ap_strip_last_day = t.tm_yday;
            char buf[24];
            strftime(buf, sizeof(buf), "%a %d %b", &t);
            lv_label_set_text(ap_strip_date, buf);
        }
    }

    clockRequestWeatherRefresh();
    const bool have_wx = clock_weather_enabled && clock_wx_valid;
    const int sig = have_wx ? 1 + (int)clock_wx_wmo * 1000 + ((int)clock_wx_temp + 200) : 0;
    if (sig != ap_strip_wx_sig) {
        ap_strip_wx_sig = sig;
        lv_obj_set_hidden(ap_strip_wx, !have_wx);
        if (have_wx) {
            // amberSky(), not wmoGlyph(): the amber wx faces carry three glyphs at
            // U+E000..U+E002 (see shelfClockTick). clock_wx_temp is already in the
            // user's unit, so only the degree sign is printed.
            lv_label_set_text(ap_strip_wx_icon, amberSky(clock_wx_wmo));
            lv_label_set_text_fmt(ap_strip_wx_temp, "%d°", clock_wx_temp);
        }
    }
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
    if (ap_shelf_timer) { lv_timer_delete(ap_shelf_timer); ap_shelf_timer = nullptr; }
    ap_strip = ap_strip_time = ap_strip_date = nullptr;
    ap_strip_wx = ap_strip_wx_icon = ap_strip_wx_temp = nullptr;
    memset(ap_tile, 0, sizeof(ap_tile));
    ap_grid_slots = 0;
    ap_grid_empty = nullptr;
    ap_grid_rv = 0xFFFFFFFFu;
    ap_grid_fv = 0xFFFFFFFFu;
    ap_strip_last_day = -1;
    ap_strip_wx_sig = -1;
    ap_shelf_next = nullptr;
    ap_next_rule  = nullptr;
    ap_lyric_slot = nullptr;
    ap_lyric_cur  = nullptr;
    ap_shelf_clock = nullptr;
    ap_clk_time = ap_clk_ampm = ap_clk_date = ap_clk_sec = nullptr;
    ap_clk_wx = ap_clk_wx_icon = ap_clk_wx_temp = nullptr;
    ap_shelf_last_min = -1;
    ap_shelf_last_day = -1;
    ap_small_last_min = -2;
    ap_small_last_12h = false;
    ap_small_stopped_ms = 0;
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
    lv_obj_t* col = ambRect(panel_art, AP_ART, 480, AMB_BG_ART);
    lv_obj_set_pos(col, 0, 0);
    lv_obj_t* col_edge = ambRect(panel_art, 1, 480, AMB_LINE);
    lv_obj_set_pos(col_edge, SX(AP_ART), 0);

    // ── Artwork, edge to edge ───────────────────────────────────────────────
    img_album = lv_image_create(panel_art);
    lv_obj_set_size(img_album, SMIN(AP_ART), SMIN(AP_ART));
    lv_obj_set_pos(img_album, 0, 0);
    lv_obj_set_style_radius(img_album, 0, 0);
    lv_obj_set_style_shadow_width(img_album, 0, 0);
    lv_obj_set_style_border_width(img_album, 0, 0);

    art_placeholder = lv_label_create(panel_art);
    lv_label_set_text(art_placeholder, AMB_IC_MUSIC);
    lv_obj_set_style_text_font(art_placeholder, &font_icon_32, 0);
    lv_obj_set_style_text_color(art_placeholder, AMB_TEXT3, 0);
    lv_obj_set_pos(art_placeholder, SX(AP_ART / 2 - 16), SY(AP_ART / 2 - 16));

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
        lv_obj_set_pos(*m.icon, SX(AP_ART / 2 - 40), SY(AP_ART / 2 - 60));
        lv_obj_set_hidden(*m.icon, true);

        *m.sub = lv_label_create(panel_art);
        lv_label_set_text(*m.sub, m.text);
        lv_obj_set_style_text_font(*m.sub, &font_text_14, 0);
        lv_obj_set_style_text_color(*m.sub, AMB_TEXT3, 0);
        lv_obj_set_style_text_letter_space(*m.sub, 3, 0);
        lv_obj_set_pos(*m.sub, SX(AP_ART / 2 - 44), SY(AP_ART / 2 + 40));
        lv_obj_set_hidden(*m.sub, true);
    }

    // ── Shelf: the divider, then Next-up and lyrics stacked in the same box ──
    lv_obj_t* shelf_rule = ambRect(panel_art, AP_ART, 1, AMB_LINE);
    lv_obj_set_pos(shelf_rule, 0, SY(AP_SHELF_Y));

    ap_shelf_next = lv_obj_create(panel_art);
    lv_obj_remove_style_all(ap_shelf_next);
    lv_obj_set_size(ap_shelf_next, SX(AP_ART), SY(AP_SHELF_H));
    lv_obj_set_pos(ap_shelf_next, 0, SY(AP_SHELF_Y));
    lv_obj_set_scrollable(ap_shelf_next, false);

    const int shelf_w = AP_ART - AP_SHELF_PAD * 2;   // 304

    // The top strip of the shelf carries the Lyrics on/off button on the right, so
    // the caption rides higher and its rule stops short of the button.
    lbl_next_header = ambCaption(ap_shelf_next, AMB_TEXT3, "NEXT", 3);
    lv_obj_set_pos(lbl_next_header, SX(AP_SHELF_PAD), SY(14));

    ap_next_rule = ambRect(ap_shelf_next, shelf_w - 52 - 124, 1, AMB_LINE);
    lv_obj_set_pos(ap_next_rule, SX(AP_SHELF_PAD + 52), SY(20));

    // Height bounded and scrolling, for the same two reasons as the track
    // labels above: DOT with an unbounded height wraps instead of truncating,
    // and a next-track title long enough to need it is worth reading.
    lbl_next_title = lv_label_create(ap_shelf_next);
    lv_label_set_text(lbl_next_title, "");
    lv_obj_set_pos(lbl_next_title, SX(AP_SHELF_PAD), SY(44));
    lv_obj_set_size(lbl_next_title, SX(shelf_w), lv_font_get_line_height(&font_text_16));
    lv_label_set_long_mode(lbl_next_title, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_obj_set_style_text_font(lbl_next_title, &font_text_16, 0);
    lv_obj_set_style_text_color(lbl_next_title, AMB_TEXT2, 0);

    lbl_next_artist = lv_label_create(ap_shelf_next);
    lv_label_set_text(lbl_next_artist, "");
    lv_obj_set_pos(lbl_next_artist, SX(AP_SHELF_PAD), SY(70));
    lv_obj_set_size(lbl_next_artist, SX(shelf_w), lv_font_get_line_height(&font_text_12));
    lv_label_set_long_mode(lbl_next_artist, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_obj_set_style_text_font(lbl_next_artist, &font_text_12, 0);
    lv_obj_set_style_text_color(lbl_next_artist, AMB_TEXT3, 0);

    // The canvas shows a 40px thumbnail of the next track here. There is no
    // second decoded bitmap to point it at — the art task decodes only the
    // current track — so it stays parked, as it is on Ambient and Immersive.
    img_next_album = lv_image_create(ap_shelf_next);
    lv_obj_set_size(img_next_album, SMIN(40), SMIN(40));
    park(img_next_album);

    // Lyrics occupy the same shelf. createLyricsOverlay() bottom-aligns itself
    // inside its parent, so a positioned wrapper places it without touching
    // lyrics.cpp.
    ap_lyric_slot = lv_obj_create(panel_art);
    lv_obj_remove_style_all(ap_lyric_slot);
    lv_obj_set_size(ap_lyric_slot, SX(AP_ART), SY(AP_SHELF_H));
    lv_obj_set_pos(ap_lyric_slot, 0, SY(AP_SHELF_Y));
    lv_obj_set_scrollable(ap_lyric_slot, false);
    lv_obj_set_clickable(ap_lyric_slot, false);
    createLyricsOverlay(ap_lyric_slot);
    if (lv_obj_t* lyr = lv_obj_get_child(ap_lyric_slot, 0)) {
        // Flatten the overlay's own dark gradient: the shelf already has a
        // surface, and here the lyrics are not sitting over artwork.
        lv_obj_set_style_bg_opa(lyr, LV_OPA_TRANSP, 0);
        lv_obj_set_style_bg_grad_opa(lyr, LV_OPA_TRANSP, 0);
        lv_obj_set_style_radius(lyr, 0, 0);
        lv_obj_set_style_pad_all(lyr, 0, 0);
        lv_obj_set_size(lyr, SX(AP_ART), SY(AP_SHELF_H - 44));
        // Pin it to the top of the slot. createLyricsOverlay() bottom-aligns with
        // a -30 offset, which for a 122-tall block in a 136-tall slot put its top
        // edge 16px ABOVE the slot — so the first row was clipped by the shelf's
        // own boundary before anything else got a say.
        lv_obj_align(lyr, LV_ALIGN_TOP_LEFT, 0, SY(38));   // below the Lyrics on/off strip
        lv_obj_set_style_pad_left(lyr, SX(AP_SHELF_PAD), 0);
        lv_obj_set_style_pad_right(lyr, SX(AP_SHELF_PAD), 0);
        lv_obj_set_style_pad_row(lyr, SY(4), 0);

        // Children are prev / current / next, in creation order. The canvas sets
        // the current line at 21/600 with the neighbours at 13.
        //
        // ── Long lines ──────────────────────────────────────────────────────
        // The shared overlay uses LV_LABEL_LONG_SCROLL_CIRCULAR, which side-
        // scrolls anything too wide. For a lyric that is exactly wrong: the line
        // is only on screen for a few seconds, so a scroll means you are reading
        // a moving target and the end arrives after the line has already changed.
        //
        // LONG_DOT wraps within the label's width and ellipsises once it runs out
        // of HEIGHT, so a normal line sits still, a long one takes the second row,
        // and a pathological one truncates rather than animating. The current line
        // gets two rows; the neighbours get one each, which is all the shelf has.
        //
        // ── Two lines, not three ────────────────────────────────────────────
        // The PREVIOUS line is hidden. The shelf is 136 tall and the overlay
        // bottom-aligns inside it, so with three lines the block grew upward and
        // the previous line's descenders were clipped by the shelf's top edge —
        // which is the row of half-characters showing above the current lyric.
        // It is also the least useful of the three: it has already been sung.
        // Ambient hides it for the same reason.
        //
        // The current line is PURE WHITE rather than AMB_TEXT (#F5F1EA). Against
        // #0E0D0C at 20px this is the one string on the panel worth the extra
        // contrast, and the neighbours sit a tier down so the eye lands on it.
        // The current line gets a 56px box (rows[] below): two rows of font_text_20,
        // and more rows when spFitLyric() steps the font down for a long line.
        // The next line gets one 18px row. LONG_DOT stays as a backstop only.
        const lv_font_t* fonts[3] = { &font_text_12, &font_text_20, &font_text_12 };
        const lv_color_t cols[3]  = { AMB_TEXT3, AMB_TEXT_HI, AMB_TEXT2 };
        const int        rows[3]  = { 0,             56,            18 };
        for (int i = 0; i < 3; i++) {
            lv_obj_t* l = lv_obj_get_child(lyr, i);
            if (!l) continue;
            if (i == 0) { lv_obj_set_hidden(l, true); continue; }
            lv_obj_set_style_text_font(l, fonts[i], 0);
            lv_obj_set_style_text_color(l, cols[i], 0);
            lv_obj_set_size(l, SX(shelf_w), SY(rows[i]));
            lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
            lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_LEFT, 0);
        }
        ap_lyric_cur = lv_obj_get_child(lyr, 1);
    }

    // ── Shelf clock (#199) ──────────────────────────────────────────────────
    // Same box as the other two shelf occupants. Laid out with FLEX rather than
    // the SY() constants used elsewhere in this file: the type here is large and
    // font_text_48 does not scale at the same rate as SY() between the two
    // panels (the AP_ARTIST_Y note above is the bug that causes), so letting
    // LVGL stack the rows keeps the digits and their box together on both.
    ap_shelf_clock = lv_obj_create(panel_art);
    lv_obj_remove_style_all(ap_shelf_clock);
    lv_obj_set_size(ap_shelf_clock, SX(AP_ART), SY(AP_SHELF_H));
    lv_obj_set_pos(ap_shelf_clock, 0, SY(AP_SHELF_Y));
    lv_obj_set_scrollable(ap_shelf_clock, false);
    lv_obj_set_clickable(ap_shelf_clock, false);
    lv_obj_set_style_pad_left(ap_shelf_clock, SX(AP_SHELF_PAD), 0);
    lv_obj_set_style_pad_right(ap_shelf_clock, SX(AP_SHELF_PAD), 0);
    lv_obj_set_style_pad_top(ap_shelf_clock, SY(14), 0);
    // Two columns: time + date on the left, weather on the right, pushed apart.
    // The shelf is 344 wide and the time only needs about 130 of it, so the
    // right half was dead space - which is what makes the weather worth adding
    // here rather than stacking it under the date.
    lv_obj_set_flex_flow(ap_shelf_clock, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(ap_shelf_clock, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_hidden(ap_shelf_clock, true);   // shelfSwapCb owns visibility

    lv_obj_t* clk_left = lv_obj_create(ap_shelf_clock);
    lv_obj_remove_style_all(clk_left);
    lv_obj_set_size(clk_left, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_scrollable(clk_left, false);
    lv_obj_set_flex_flow(clk_left, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(clk_left, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(clk_left, SY(2), 0);

    // Time + AM/PM on one baseline. A row container rather than absolute
    // positions because the digits change width ("9:05" vs "12:45") and the
    // meridiem has to follow them.
    lv_obj_t* clk_row = lv_obj_create(clk_left);
    lv_obj_remove_style_all(clk_row);
    lv_obj_set_width(clk_row, LV_SIZE_CONTENT);
    lv_obj_set_height(clk_row, lv_font_get_line_height(&font_text_48));
    lv_obj_set_scrollable(clk_row, false);
    lv_obj_set_flex_flow(clk_row, LV_FLEX_FLOW_ROW);
    // Cross-axis END puts the small meridiem on the big digits' baseline
    // instead of floating at their cap height.
    lv_obj_set_flex_align(clk_row, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_END);
    lv_obj_set_style_pad_column(clk_row, SX(8), 0);

    ap_clk_time = ambLabel(clk_row, &font_text_48, AMB_TEXT_HI, "--:--");
    // Tightened: at 48px Montserrat's default tracking makes a 5-glyph time read
    // as five separate numbers rather than one reading.
    lv_obj_set_style_text_letter_space(ap_clk_time, -1, 0);

    ap_clk_ampm = ambCaption(clk_row, AMB_TEXT3, "", 2);
    // Lifted off the baseline so it sits with the digits' lower half rather than
    // hanging below them, which is where a descender-free glyph lands.
    lv_obj_set_style_pad_bottom(ap_clk_ampm, SY(10), 0);

    // "SUNDAY 05 OCTOBER" - same formatting as the Amber screensaver face, so
    // the two clocks in this product read as the same clock.
    ap_clk_date = ambCaption(clk_left, AMB_TEXT3, "", 3);

    // ── Weather, right column ───────────────────────────────────────────
    // DISPLAY ONLY. clock_wx_* is filled by clockBgTask, which is created on
    // screensaver entry and exits on leave, so these are the values from the
    // last time the clock screen was up. Deliberately NOT fetched from here:
    // that would put an HTTPS call on the player screen, and every network path
    // in this project goes through the SDIO crash-defence cooldowns for reasons
    // documented in sdioPreWait(). A stale temperature is worth far less than
    // the risk of adding a new radio path to the busiest screen.
    //
    // Hidden outright when there is nothing real to show - a weather slot
    // reading "--°" looks broken, whereas time and date alone look finished.
    ap_clk_wx = lv_obj_create(ap_shelf_clock);
    lv_obj_remove_style_all(ap_clk_wx);
    lv_obj_set_size(ap_clk_wx, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_scrollable(ap_clk_wx, false);
    lv_obj_set_flex_flow(ap_clk_wx, LV_FLEX_FLOW_COLUMN);
    // Cross-axis END right-aligns the icon over the temperature, so the column
    // has a clean right edge against the shelf padding.
    lv_obj_set_flex_align(ap_clk_wx, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_END);
    lv_obj_set_style_pad_row(ap_clk_wx, SY(2), 0);
    lv_obj_set_style_pad_top(ap_clk_wx, SY(4), 0);
    lv_obj_set_hidden(ap_clk_wx, true);

    ap_clk_wx_icon = ambLabel(ap_clk_wx, &font_icon_wx_32, AMB_TEXT2, "");
    ap_clk_wx_temp = ambLabel(ap_clk_wx, &font_text_20,    AMB_TEXT,  "");

    // Seconds, as a hairline that fills across the minute. Lifted straight from
    // the Amber face (AF_SEC_W) - it is the detail that makes a static time
    // feel live without a ticking colon redrawing 5 glyphs every second.
    // IGNORE_LAYOUT keeps both out of the flex column so they can hold the
    // bottom edge regardless of how tall the rows above come out.
    ap_clk_sec = nullptr;
    {
        lv_obj_t* groove = ambRect(ap_shelf_clock, shelf_w, 1, AMB_LINE);
        lv_obj_add_flag(groove, LV_OBJ_FLAG_IGNORE_LAYOUT);
        // X offset 0: lv_obj_align() resolves against the parent's CONTENT area,
        // which the pad_left above has already inset by AP_SHELF_PAD. Passing
        // the pad again here would indent it twice.
        lv_obj_align(groove, LV_ALIGN_BOTTOM_LEFT, 0, -SY(16));

        ap_clk_sec = ambRect(ap_shelf_clock, shelf_w, 1, AMB_ACCENT);
        lv_obj_add_flag(ap_clk_sec, LV_OBJ_FLAG_IGNORE_LAYOUT);
        lv_obj_align(ap_clk_sec, LV_ALIGN_BOTTOM_LEFT, 0, -SY(16));
    }

    // ── Lyrics on/off ───────────────────────────────────────────────────────
    // Moved here from the header, where it was an "LRC" indicator. It is a real
    // toggle now: gold when lyrics are on, muted when off, with the same setting
    // (and NVS key) as Settings > General > Show synced lyrics. Created after the
    // shelf occupants so it sits above them and keeps its taps.
    {
        lv_obj_t* lb = lv_button_create(panel_art);
        lv_obj_set_size(lb, SX(AP_LYR_BTN_W), SY(28));
        lv_obj_set_pos(lb, SX(AP_ART - AP_SHELF_PAD - AP_LYR_BTN_W), SY(AP_SHELF_Y + 8));
        lv_obj_set_style_radius(lb, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(lb, AMB_CARD, 0);
        pressFade(lb);
        lv_obj_set_style_border_color(lb, AMB_BORDER, 0);
        lv_obj_set_style_border_width(lb, 1, 0);
        lv_obj_set_style_shadow_width(lb, 0, 0);
        lv_obj_set_style_pad_all(lb, 0, 0);
        lv_obj_set_ext_click_area(lb, SMIN(6));
        lv_obj_add_event_cb(lb, ev_lyrics_toggle, LV_EVENT_CLICKED, NULL);
        lv_obj_t* ll = lv_label_create(lb);            // child 0: updateLyricsStatus() colours it
        lv_label_set_text(ll, "Lyrics on/off");
        lv_obj_set_style_text_font(ll, &font_text_12, 0);
        lv_obj_set_style_text_color(ll, AMB_TEXT3, 0);
        lv_obj_center(ll);
        btn_lyrics = lb;
    }

    lbl_lyrics_status = lv_label_create(panel_art);
    lv_label_set_text(lbl_lyrics_status, "");
    // On the NEXT caption's row (shelfSwapCb fades the caption while this shows),
    // bounded so a long message stops short of the Lyrics on/off button.
    lv_obj_set_pos(lbl_lyrics_status, SX(AP_SHELF_PAD), SY(AP_SHELF_Y + 14));
    lv_obj_set_size(lbl_lyrics_status, SX(AP_ART - AP_SHELF_PAD * 2 - AP_LYR_BTN_W - 8),
                    lv_font_get_line_height(&font_text_12));
    lv_label_set_long_mode(lbl_lyrics_status, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_color(lbl_lyrics_status, AMB_TEXT3, 0);
    lv_obj_set_style_text_font(lbl_lyrics_status, &font_text_12, 0);

    // ── Transport bar over the artwork's foot ───────────────────────────────
    // A translucent scrim (not clickable, so taps in the gaps still reach
    // img_album's handler) with the five buttons on it. Everything is in ART-SQUARE
    // units through SMIN, see design.md section B for the arithmetic:
    //   shuffle 36 @16 | prev 44 @74 | play 64 @140 | next 44 @226 | repeat 36 @292
    lv_obj_t* scrim = lv_obj_create(panel_art);
    lv_obj_remove_style_all(scrim);
    lv_obj_set_size(scrim, SMIN(AP_ART), SMIN(AP_BAR_H));
    lv_obj_set_pos(scrim, 0, SMIN(AP_BAR_Y));
    lv_obj_set_style_bg_color(scrim, AMB_BG, 0);
    lv_obj_set_style_bg_opa(scrim, LV_OPA_70, 0);
    lv_obj_set_scrollable(scrim, false);
    lv_obj_set_clickable(scrim, false);

    // roundBtn() positions through SX/SY; the bar is in SMIN space, so reposition.
    auto barBtn = [&](const char* icon, const lv_font_t* font, int x, int y, int d,
                      lv_event_cb_t cb, lv_color_t col) {
        lv_obj_t* b = roundBtn(panel_art, icon, font, 0, 0, d, cb, false, col);
        lv_obj_set_pos(b, SMIN(x), SMIN(y));
        lv_obj_set_ext_click_area(b, SMIN(6));
        return b;
    };
    // Shuffle/repeat are muted by default: updateUI() lights them when actually on.
    btn_shuffle = barBtn(AMB_IC_SHUFFLE, &font_icon_24, 16,  288, 36, ev_shuffle, AMB_TEXT3);
    btn_prev    = barBtn(AMB_IC_PREV,    &font_icon_32, 74,  284, 44, ev_prev,    AMB_TEXT);
    btn_next    = barBtn(AMB_IC_NEXT,    &font_icon_32, 226, 284, 44, ev_next,    AMB_TEXT);
    btn_repeat  = barBtn(AMB_IC_REPEAT,  &font_icon_24, 292, 288, 36, ev_repeat,  AMB_TEXT3);

    btn_play = lv_button_create(panel_art);
    lv_obj_set_size(btn_play, SMIN(64), SMIN(64));
    lv_obj_set_pos(btn_play, SMIN(140), SMIN(274));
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

    // ── Top strip: time, date, weather over the artwork ─────────────────────
    // Created after the transport so it draws over the art. One flex row, NOT
    // clickable: a tap on it falls through to img_album (ev_album_tap), because
    // lv_obj_hit_test() skips non-clickable objects. stripTick() owns text and
    // visibility. A file static rather than a mode-handler global, so radio,
    // line-in and TV mode, which hide named widgets only, leave it alone.
    ap_strip = lv_obj_create(panel_art);
    lv_obj_remove_style_all(ap_strip);
    lv_obj_set_size(ap_strip, SMIN(AP_ART), SMIN(AP_STRIP_H));
    lv_obj_set_pos(ap_strip, 0, 0);
    lv_obj_set_style_bg_color(ap_strip, AMB_BG, 0);
    lv_obj_set_style_bg_opa(ap_strip, LV_OPA_60, 0);
    lv_obj_set_style_pad_hor(ap_strip, SMIN(12), 0);
    lv_obj_set_scrollable(ap_strip, false);
    lv_obj_set_clickable(ap_strip, false);
    lv_obj_set_flex_flow(ap_strip, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(ap_strip, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    ap_strip_time = ambLabel(ap_strip, &font_text_16, AMB_TEXT, "--:--");
    ap_strip_date = ambLabel(ap_strip, &font_text_14, AMB_TEXT2, "");
    ap_strip_wx = lv_obj_create(ap_strip);
    lv_obj_remove_style_all(ap_strip_wx);
    lv_obj_set_size(ap_strip_wx, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_scrollable(ap_strip_wx, false);
    lv_obj_set_clickable(ap_strip_wx, false);
    lv_obj_set_flex_flow(ap_strip_wx, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(ap_strip_wx, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(ap_strip_wx, SMIN(4), 0);
    ap_strip_wx_icon = ambLabel(ap_strip_wx, &font_icon_wx_32, AMB_TEXT2, "");
    ap_strip_wx_temp = ambLabel(ap_strip_wx, &font_text_14, AMB_TEXT, "");
    lv_obj_set_hidden(ap_strip_wx, true);
    lv_obj_set_hidden(ap_strip, true);   // until something is playing

    ap_shelf_timer = lv_timer_create(shelfSwapCb, 200, nullptr);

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
    lv_obj_t* grp = roundBtn(panel_right, AMB_IC_GROUPS, &font_icon_24,
                             AP_RIGHT - chip * 3 - gap * 2, AP_HEAD_Y, chip, ev_groups, true, AMB_TEXT2);
    lv_obj_set_ext_click_area(grp, 8);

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

    // ── Recents grid (design.md section C) ──────────────────────────────────
    // Tiles are sized once, here, from the live pixel area: how many fit follows
    // from the fonts' line heights, with no per-panel branch. Taps start the item
    // off the UI thread; feedbackBegin() runs only when a task was started.
    {
        const int32_t W = SX(408), H = SY(AP_GRID_H), gap = SMIN(6);
        const int32_t lh14 = lv_font_get_line_height(&font_text_14);
        const int32_t lh12 = lv_font_get_line_height(&font_text_12);
        const int32_t lhic = lv_font_get_line_height(&font_icon_16);
        const int32_t pad_t = SY(3), pad_b = SY(4), pad_x = SX(8);
        const int32_t minW = SX(118);
        const int32_t minH = pad_t + lh14 + (lh12 > lhic ? lh12 : lhic) + pad_b;
        int32_t cols = (W + gap) / (minW + gap);
        int32_t rows = (H + gap) / (minH + gap);
        if (cols < 1) cols = 1; else if (cols > 4) cols = 4;
        if (rows < 1) rows = 1; else if (rows > 3) rows = 3;
        const int32_t tile_w = (W - (cols - 1) * gap) / cols;
        const int32_t tile_h = (H - (rows - 1) * gap) / rows;
        const int32_t title_h = (tile_h < SY(62)) ? lh14 : 2 * lh14;
        const int32_t sub_y = pad_t + title_h;
        const int32_t ic_w = lhic;
        ap_grid_slots = (int)(cols * rows);

        for (int i = 0; i < RC_MAX_TILES; i++) {
            ApTile& t = ap_tile[i];
            lv_obj_t* c = lv_button_create(panel_right);
            lv_obj_set_size(c, tile_w, tile_h);
            if (i < ap_grid_slots) {
                lv_obj_set_pos(c, SX(AP_R) + (i % cols) * (tile_w + gap),
                                  SY(AP_GRID_Y) + (i / cols) * (tile_h + gap));
            } else {
                park(c);
            }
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
            lv_obj_set_hidden(c, true);
        }

        ap_grid_empty = lv_label_create(panel_right);
        lv_obj_set_size(ap_grid_empty, SX(408), lh12);
        lv_obj_set_pos(ap_grid_empty, SX(AP_R), SY(AP_GRID_Y) + (H - lh12) / 2);
        lv_label_set_long_mode(ap_grid_empty, LV_LABEL_LONG_DOT);
        lv_obj_set_style_text_align(ap_grid_empty, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_font(ap_grid_empty, &font_text_12, 0);
        lv_obj_set_style_text_color(ap_grid_empty, AMB_TEXT3, 0);
        lv_label_set_text(ap_grid_empty, "Play something to fill this space");
        favoritesRequestRefresh();
    }

    // ── Volume ──────────────────────────────────────────────────────────────
    btn_mute = roundBtn(panel_right, AMB_IC_VOL, &font_icon_24,
                        AP_R - 4, AP_VOL_Y - 10, 28, ev_mute, false, AMB_TEXT3);

    // Neutral fill, not gold: the canvas keeps one action colour, and volume is
    // not the action on this screen.
    // Narrowed to leave room for the readout the canvas puts at the end of the row.
    slider_vol = amberSlider(panel_right, AP_R + 34, AP_VOL_Y, AP_RW - 34 - 40,
                              AMB_TEXT_BRIGHT, ev_vol_slider);
    // Only remote changes animate; a drag is gated on !dragging_vol.
    lv_obj_set_style_anim_duration(slider_vol, VOL_GLIDE_MS, 0);

    // Volume readout. Kept in step from the slider itself rather than from
    // updateUI(), which only writes slider_vol and has no label for this.
    lv_obj_t* lbl_vol = ambLabel(panel_right, &font_text_14, AMB_TEXT3, "--");
    lv_obj_set_width(lbl_vol, SX(32));
    lv_obj_set_style_text_align(lbl_vol, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_set_pos(lbl_vol, SX(AP_RIGHT - 32), SY(AP_VOL_Y - 6));
    lv_obj_set_user_data(slider_vol, lbl_vol);
    lv_obj_add_event_cb(slider_vol, [](lv_event_t* e) {
        lv_obj_t* sl = (lv_obj_t*)lv_event_get_target(e);
        lv_obj_t* l  = (lv_obj_t*)lv_obj_get_user_data(sl);
        if (l) lv_label_set_text_fmt(l, "%d", (int)lv_slider_get_value(sl));
    }, LV_EVENT_VALUE_CHANGED, NULL);

    // ── Bottom row: battery and sleep timer (issues #165, #173) ─────────────
    // The band under the volume row - from AP_BAND_Y (432) to the bottom edge, 58px on the 4" and 72 on the 7" - was
    // empty. Laid out like the time row: one thing on each edge of the column.
    //
    //   left   the selected speaker's battery, under the speaker icon. Hidden
    //          for a speaker without one.
    //   right  the sleep timer: "Sleep", or the minutes left in gold.
    //
    // Each is aligned to its own edge rather than flexed apart, so the sleep
    // button does not jump left when there is no battery to show.
    {
        const int band_y = AP_BAND_Y;
        const int band_h = 480 - band_y;
        lv_obj_t* row = lv_obj_create(panel_right);
        lv_obj_remove_style_all(row);
        lv_obj_set_pos(row, SX(AP_R), SY(band_y));
        lv_obj_set_size(row, SX(AP_RW), SY(band_h));
        lv_obj_set_scrollable(row, false);
        lv_obj_set_clickable(row, false);

        lv_obj_t* bat = batteryBadgeCreate(row, BATTERY_BADGE_CURRENT);
        lv_obj_align(bat, LV_ALIGN_LEFT_MID, 0, 0);

        // The small clock sat centred here until it moved to the artwork's
        // top-left corner (see the chip in the left column above).

        // Shared with Classic and Immersive (ui_sleep_button.cpp): one
        // implementation of the countdown, its colours and its tap target.
        lv_obj_align(sleepButtonCreate(row, SLEEP_BTN_PILL), LV_ALIGN_RIGHT_MID, 0, 0);
    }

    // ── Overlays ────────────────────────────────────────────────────────────
    // Created LAST so they sit above both panels with no z-order juggling, and
    // parented to the screen rather than to a panel — setLineInMode() and
    // setTvAudioMode() hide panel children wholesale, which would take an open
    // overlay down with them.
    amberBuildOverlays(scr_main);
}
