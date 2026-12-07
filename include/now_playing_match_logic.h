#pragma once
/**
 * "Which tile is playing right now": matching and highlight hysteresis for the
 * player's tile grid. No Arduino, FreeRTOS or LVGL, so `pio test -e native`
 * covers it (test/test_now_playing_match). The firmware glue is
 * src/now_playing.cpp and the tile styling is in src/screens/ui_theme_amber.cpp.
 *
 *   Live      what the speaker is doing, reduced to keys by makeLive() with the
 *             same normalisation the recents grid de-duplicates with
 *             (recents::keyUri / keyTitle / keyTitleSub).
 *   Tile      one grid tile as painted: its keys and type.
 *   Started   the source this panel started last (what a tap, a replay or the
 *             Sources screen remembered). A favourite container plays as a
 *             queue whose tracks have URIs of their own, so the live URI cannot
 *             name it; this record can.
 *   score()   how strongly a live state points at a tile (0 = not at all).
 *   best()    the single best tile; ties go to the lowest index (the grid is
 *             in recency order, and compose() already merged duplicates).
 *   Tracker   decides what to show: nothing, PLAYING or PAUSED on one tile,
 *             holding through the 300-500 ms gaps between HLS tracks and
 *             through blank metadata, and not hopping between two tiles.
 *
 * Time is a parameter and is compared as (int32_t)(now - at), so the millis()
 * rollover is just another number.
 */
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "recents_logic.h"
namespace npm {
// Score ladder. A direct fact about the live state beats a remembered start.
constexpr int S_URI      = 90;   // the tile's play uri is the live uri
constexpr int S_ALBUM_ART = 80;  // album + artist are exactly the tile's title + sub
constexpr int S_STATION  = 70;   // radio, station name is the tile's title
constexpr int S_ALBUM    = 60;   // album name is the tile's title
constexpr int S_STARTED  = 50;   // this panel started that tile's source
constexpr int S_TRACK    = 40;   // track name is the tile's title (single-track favourite)
constexpr int MIN_SCORE  = 40;
constexpr int STRONG     = 60;   // "another source": a different tile at or above this
// Hysteresis, milliseconds.
constexpr uint32_t GRACE_MS       = 2000;      // not playing this long before the marker turns to PAUSED
constexpr uint32_t HOLD_MS        = 2500;      // blank / unmatched metadata while playing keeps the old tile
constexpr uint32_t SWITCH_MS      = 500;       // a different best tile must persist this long
constexpr uint32_t STALE_MS       = 10000;     // an older snapshot is "unknown": hold what is shown
constexpr uint32_t PAUSED_SHOW_MS = 600000UL;  // the PAUSED marker is dropped after 10 min
constexpr int      STICKY         = 15;        // a rival must beat the held tile by more than this
enum Mode { OFF = 0, PLAYING = 1, PAUSED = 2 };
struct Live {
    bool     valid = false;        // a snapshot exists at all
    bool     playing = false;      // the speaker reports PLAYING
    bool     isRadio = false;
    bool     lineInOrTv = false;
    bool     transitioning = false; // loading: no uri, no track, no station yet
    uint32_t ageMs = 0;            // age of the snapshot
    uint32_t keyU = 0;             // keyUri(live uri), 0 = none
    uint32_t keyStation = 0;       // keyTitle(station name)
    uint32_t keyTrack = 0;         // keyTitle(track)
    uint32_t keyAlbum = 0;         // keyTitle(album)
    uint32_t keyAlbumArtist = 0;   // keyTitleSub(album, artist), 0 when no album
};
struct Tile {
    uint32_t keyU = 0;             // keyUri of the tile's play uri, 0 = none
    uint32_t keyT = 0;             // keyTitle
    uint32_t key = 0;              // keyTitleSub: the tile's identity
    char     type = 'F';           // 'A' album, 'F' other, 'S' station
};
enum StationKind { ST_NO = 0, ST_YES = 1, ST_ANY = 2 };
struct Started {
    bool     valid = false;
    uint32_t keyU = 0;
    uint32_t keyT = 0;
    char     type = 'F';
    uint8_t  station = ST_ANY;     // must agree with live.isRadio unless ST_ANY
};
// Builds the live keys from the speaker's strings. Any pointer may be null.
inline Live makeLive(bool valid, bool playing, bool isRadio, bool lineInOrTv, uint32_t ageMs,
                     const char* uri, const char* track, const char* artist,
                     const char* album, const char* station) {
    Live l;
    l.valid = valid;
    l.playing = playing;
    l.isRadio = isRadio;
    l.lineInOrTv = lineInOrTv;
    l.ageMs = ageMs;
    l.keyU = recents::keyUri(uri);
    l.keyStation = recents::keyTitle(station);
    l.keyTrack = recents::keyTitle(track);
    l.keyAlbum = recents::keyTitle(album);
    l.keyAlbumArtist = l.keyAlbum ? recents::keyTitleSub(album, artist) : 0;
    l.transitioning = valid && l.keyU == 0 && l.keyTrack == 0 && l.keyStation == 0 && l.keyAlbum == 0;
    return l;
}
inline bool typeIn(char t, char a, char b) { return t == a || t == b; }
// 0..90. Only a tile that has a title can match.
inline int score(const Tile& t, const Live& l, const Started& s) {
    if (!l.valid || l.lineInOrTv || t.keyT == 0) return 0;
    int best = 0;
    if (t.keyU != 0 && t.keyU == l.keyU) best = S_URI;
    if (best < S_ALBUM_ART && !l.isRadio && l.keyAlbumArtist != 0 && t.key == l.keyAlbumArtist &&
        typeIn(t.type, 'A', 'F')) best = S_ALBUM_ART;
    if (best < S_STATION && l.isRadio && l.keyStation != 0 && t.keyT == l.keyStation &&
        typeIn(t.type, 'S', 'F')) best = S_STATION;
    if (best < S_ALBUM && !l.isRadio && l.keyAlbum != 0 && t.keyT == l.keyAlbum &&
        typeIn(t.type, 'A', 'F')) best = S_ALBUM;
    if (best < S_STARTED && s.valid && (s.station == ST_ANY || (s.station == ST_YES) == l.isRadio) &&
        ((s.keyU != 0 && s.keyU == t.keyU) ||
         (s.keyT != 0 && s.keyT == t.keyT && recents::typesCompatible(s.type, t.type)))) best = S_STARTED;
    if (best < S_TRACK && !l.isRadio && l.keyTrack != 0 && t.keyT == l.keyTrack && t.type == 'F') best = S_TRACK;
    return best;
}
// Index of the best tile, or -1 when none reaches MIN_SCORE. Ties: lowest index.
inline int best(const Tile* tiles, int n, const Live& l, const Started& s, int* scoreOut = nullptr) {
    int bi = -1, bs = 0;
    for (int i = 0; tiles && i < n; i++) {
        const int sc = score(tiles[i], l, s);
        if (sc > bs) { bs = sc; bi = i; }
    }
    if (bs < MIN_SCORE) { bi = -1; bs = 0; }
    if (scoreOut) *scoreOut = bs;
    return bi;
}
// The best score among all tiles except `skip` (-1 = none skipped) and except tiles
// that are the same item as tiles[skip] (equal key), which are duplicates, not rivals.
inline int bestOther(const Tile* tiles, int n, int skip, const Live& l, const Started& s) {
    int bs = 0;
    for (int i = 0; tiles && i < n; i++) {
        if (i == skip) continue;
        if (skip >= 0 && tiles[i].key == tiles[skip].key) continue;
        const int sc = score(tiles[i], l, s);
        if (sc > bs) bs = sc;
    }
    return bs;
}
struct Out {
    Mode     mode = OFF;
    uint32_t key = 0;              // the highlighted tile's Tile::key; 0 when mode is OFF
    bool operator==(const Out& o) const { return mode == o.mode && key == o.key; }
    bool operator!=(const Out& o) const { return !(*this == o); }
};
class Tracker {
public:
    Out out() const { return out_; }
    void reset() { *this = Tracker(); }
    // One call per UI tick. `tiles` are the painted tiles in grid order.
    Out update(uint32_t now, const Live& l, const Tile* tiles, int n, const Started& s) {
        // A stale or loading snapshot says nothing: keep what is shown.
        if (!l.valid || l.ageMs > STALE_MS || l.transitioning) return out_;
        int sc = 0;
        const int bi = l.lineInOrTv ? -1 : best(tiles, n, l, s, &sc);
        const uint32_t bkey = bi >= 0 ? tiles[bi].key : 0;
        if (l.playing) {
            notPlaying_ = false;
            if (bkey == 0) {
                // No match: hold the old tile through short gaps, then let go.
                if (out_.mode != OFF && !elapsed(now, lastMatch_, HOLD_MS)) { out_.mode = PLAYING; return out_; }
                clear();
                return out_;
            }
            lastMatch_ = now;
            if (out_.mode == OFF || out_.key == bkey) { adopt(bkey, PLAYING); return out_; }
            // A different tile is the best one now. The held tile wins unless it
            // lost its match or the rival is clearly stronger, and then only after
            // the rival has stayed the best for SWITCH_MS.
            const int held = scoreOf(tiles, n, out_.key, l, s);
            if (held >= MIN_SCORE && sc <= held + STICKY) { cand_ = 0; out_.mode = PLAYING; return out_; }
            if (cand_ != bkey) { cand_ = bkey; candSince_ = now; }
            if (elapsed(now, candSince_, SWITCH_MS)) { adopt(bkey, PLAYING); cand_ = 0; }
            else out_.mode = PLAYING;
            return out_;
        }
        // Not playing.
        if (!notPlaying_) { notPlaying_ = true; npSince_ = now; }
        if (!elapsed(now, npSince_, GRACE_MS)) return out_;      // an HLS gap or a track change
        if (elapsed(now, npSince_, PAUSED_SHOW_MS) || bkey == 0) { clear(); return out_; }
        adopt(bkey, PAUSED);
        return out_;
    }
private:
    static bool elapsed(uint32_t now, uint32_t at, uint32_t ms) { return (int32_t)(now - at) >= (int32_t)ms; }
    static int scoreOf(const Tile* t, int n, uint32_t key, const Live& l, const Started& s) {
        int b = 0;
        for (int i = 0; t && i < n; i++) if (t[i].key == key) { const int c = score(t[i], l, s); if (c > b) b = c; }
        return b;
    }
    void adopt(uint32_t key, Mode m) { out_.key = key; out_.mode = m; }
    void clear() { out_ = Out(); cand_ = 0; }
    Out      out_;
    uint32_t cand_ = 0, candSince_ = 0, lastMatch_ = 0, npSince_ = 0;
    bool     notPlaying_ = false;
};
}  // namespace npm
