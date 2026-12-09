#pragma once
/**
 * Pure geometry and idle decision for the Amber player screen.
 * Header-only and framework-free, so it runs in host tests (test_player_layout).
 *
 * Every rectangle is computed from the panel size with the same integer
 * arithmetic as SX/SY/SMIN in ui_scale.h (v * panel / design, truncating), so the
 * screen builder and the host tests read one source and the "no overlap" rule is
 * a test, not a hope.
 *
 * Design space is 800x480.
 *
 *   Left column (width col_w):  clock band, art square, transport row, stacked.
 *   Right column:               text block, volume ring, one row of tiles; the
 *                               two side slots beside the ring hold battery and sleep.
 *   Idle:                       a favorites grid covers the art square.
 */
#include <stdint.h>
#include "transport_link_logic.h"

namespace plr {

// ── Rectangles ──────────────────────────────────────────────────────────────
struct Rect {
    int x, y, w, h;
    int r() const { return x + w; }
    int b() const { return y + h; }
};

inline bool overlaps(const Rect& a, const Rect& c) {
    return a.x < c.r() && c.x < a.r() && a.y < c.b() && c.y < a.b();
}
// True when inner lies entirely inside outer (edges may touch).
inline bool contains(const Rect& outer, const Rect& inner) {
    return inner.x >= outer.x && inner.y >= outer.y &&
           inner.r() <= outer.r() && inner.b() <= outer.b();
}

// Same math as SX / SY / SMIN in ui_scale.h.
inline int sx(int v, int W)        { return (int)((int32_t)v * W / 800); }
inline int sy(int v, int H)        { return (int)((int32_t)v * H / 480); }
inline int smin(int v, int W, int H) { const int a = sx(v, W), b = sy(v, H); return a < b ? a : b; }

// ── Design inputs ───────────────────────────────────────────────────────────
static const int ART_SIZE_D = 336;
static const int ART_X_D    = 4;
static const int ART_Y_D    = 60;

static const int N_BTN      = 5;   // shuffle, prev, play, next, repeat
static const int BTN_PLAY   = 2;
static const int N_FAV      = 6;   // idle grid: 2 columns x 3 rows

struct Layout {
    int  col_w;
    Rect band;                 // clock band
    Rect art;                  // album art square
    Rect row;                  // transport row
    Rect btn[N_BTN];           // visible button rectangles
    int  btn_ext;              // extra click area on every side
    Rect scrim;                // lyrics overlay on the foot of the art
    Rect chip;                 // lyrics on/off chip
    Rect status;               // lyrics status pill
    Rect fav_caption;          // idle header caption
    Rect fav_chip;             // idle Sources chip
    Rect fav_tile[N_FAV];      // idle grid tiles
    Rect rcol;                 // right column
    Rect next_up;              // next-up box in the time row
    Rect ring;                 // volume ring bounding box
    int  arc_w;                // ring thickness
    Rect root;                 // ring touch square
    Rect tiles;                // tile row
    Rect slot_l, slot_r;       // side slots beside the ring
};

// lh14: line height of the 14 pt text face. 0 picks the built-in value for the
// panel (16 on the 800 px wide panel, 18 on the larger one, which maps the face
// one size up).
inline Layout compute(int W, int H, int lh14 = 0) {
    Layout L = {};
    const int art_sz = smin(ART_SIZE_D, W, H);
    const int art_x  = sx(ART_X_D, W);
    const int art_y  = sy(ART_Y_D, H);
    L.col_w = 2 * art_x + art_sz;

    L.band = { 0, 0, L.col_w, art_y };
    L.art  = { art_x, art_y, art_sz, art_sz };
    L.row  = { 0, L.art.b(), L.col_w, H - L.art.b() };

    // Transport row: five buttons centred as a group, centred on the row.
    const int d[N_BTN] = { smin(40, W, H), smin(44, W, H), smin(64, W, H),
                           smin(44, W, H), smin(40, W, H) };
    const int gap = smin(20, W, H);
    int total = gap * (N_BTN - 1);
    for (int i = 0; i < N_BTN; i++) total += d[i];
    int x = (L.col_w - total) / 2;
    const int cy = L.row.y + L.row.h / 2;
    for (int i = 0; i < N_BTN; i++) {
        L.btn[i] = { x, cy - d[i] / 2, d[i], d[i] };
        x += d[i] + gap;
    }
    L.btn_ext = smin(6, W, H);

    // Lyrics overlay, chip and status over the art.
    const int pad = smin(8, W, H);
    const int scrim_h = smin(96, W, H);
    L.scrim = { L.art.x, L.art.b() - scrim_h, L.art.w, scrim_h };
    const int chip_w = smin(84, W, H), chip_h = smin(32, W, H);
    L.chip   = { L.art.r() - pad - chip_w, L.art.y + pad, chip_w, chip_h };
    L.status = { L.art.x + pad, L.chip.y, L.chip.x - pad - (L.art.x + pad), chip_h };

    // Idle favorites: header row, then a 2 x 3 grid.
    const int hdr_h = smin(32, W, H);
    const int fchip_w = smin(96, W, H);
    L.fav_chip    = { L.art.r() - pad - fchip_w, L.art.y + pad, fchip_w, hdr_h };
    L.fav_caption = { L.art.x + pad, L.art.y + pad, L.fav_chip.x - pad - (L.art.x + pad), hdr_h };
    const int gx = L.art.x + pad;
    const int gy = L.art.y + pad + hdr_h + pad;
    const int gw = L.art.w - 2 * pad;
    const int gh = L.art.b() - pad - gy;
    const int tw = (gw - pad) / 2;
    const int th = (gh - 2 * pad) / 3;
    for (int i = 0; i < N_FAV; i++) {
        const int c = i % 2, r = i / 2;
        L.fav_tile[i] = { gx + c * (tw + pad), gy + r * (th + pad), tw, th };
    }

    // Right column.
    const int rx = sx(370, W);
    const int rr = sx(778, W);
    L.rcol = { rx, 0, rr - rx, H };
    if (lh14 <= 0) lh14 = (W >= 1024) ? 18 : 16;
    const int nx = rx + sx(72, W);
    L.next_up = { nx, sy(218, H), (rr - sx(68, W)) - nx, lh14 };

    const int ring_d = smin(176, W, H);
    L.arc_w = smin(22, W, H);
    L.ring = { rx + L.rcol.w / 2 - ring_d / 2, sy(244, H), ring_d, ring_d };
    const int hp = smin(8, W, H);
    L.root = { L.ring.x - hp, L.ring.y - hp, ring_d + 2 * hp, ring_d + 2 * hp };
    L.tiles = { rx, L.root.b(), L.rcol.w, sy(44, H) };
    L.slot_l = { rx, L.root.y, L.root.x - rx, L.root.h };
    L.slot_r = { L.root.r(), L.root.y, rr - L.root.r(), L.root.h };
    return L;
}

// ── Idle: no music selected ─────────────────────────────────────────────────
static const uint32_t IDLE_ENTER_MS = 2000;   // idle must hold this long to show the grid
static const uint32_t FAV_LOADING_MS = 15000; // empty list reads "loading" this long

struct IdleIn {
    transport_link::TransportState ts;
    bool stream;       // radio, line-in or TV audio
    int  queue;        // queue size
    bool linkDown;
    bool haveDevice;
};

// Idle means the speaker is stopped with nothing to resume. Without a trustworthy
// reading (link down, no device, unknown state) the previous verdict stands.
inline bool isIdle(const IdleIn& in, bool last) {
    using namespace transport_link;
    if (in.linkDown || !in.haveDevice || in.ts == TS_UNKNOWN) return last;
    if (in.ts == TS_STOPPED || in.ts == TS_NO_MEDIA) return in.queue <= 0 && !in.stream;
    return false;
}

// Shows the grid after IDLE_ENTER_MS of stable idle; leaves at once.
struct IdleGate {
    bool     last    = false;
    bool     running = false;
    uint32_t since   = 0;
    bool update(const IdleIn& in, uint32_t now) {
        last = isIdle(in, last);
        if (!last) { running = false; return false; }
        if (!running) { running = true; since = now; }
        return (int32_t)(now - since) >= (int32_t)IDLE_ENTER_MS;
    }
    void reset() { last = false; running = false; since = 0; }
};

// ── Favorites content state ─────────────────────────────────────────────────
enum FavState : uint8_t { FAV_GRID = 0, FAV_LOADING, FAV_EMPTY };

inline FavState favState(int count, uint32_t now, uint32_t since) {
    if (count > 0) return FAV_GRID;
    return (uint32_t)(now - since) < FAV_LOADING_MS ? FAV_LOADING : FAV_EMPTY;
}

}  // namespace plr
