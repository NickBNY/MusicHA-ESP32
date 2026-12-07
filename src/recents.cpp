/**
 * Recently played things. See include/recents.h and include/recents_logic.h.
 */
#include "ui_common.h"
#include "config.h"
#include "favorites.h"
#include "recents.h"
#include "plex_client.h"
#include "fav_verify.h"
#include "now_playing.h"
static recents::Ring       s_ring;
static recents::Observer   s_observer;
static SemaphoreHandle_t   s_lock = nullptr;
static volatile uint32_t   s_version = 0;
static bool                s_loaded = false;
static recents::WriteGate  s_gate;                    // write gap, unchanged-text skip, retry
static char                s_text[recents::MAX_TEXT + 1];
static void ensureLock() { if (!s_lock) s_lock = xSemaphoreCreateMutex(); }
static bool takeLock(uint32_t ms) {
    ensureLock();
    return s_lock && xSemaphoreTake(s_lock, pdMS_TO_TICKS(ms)) == pdTRUE;
}
static void bump() { s_version = s_version + 1; }
// ── Recording ───────────────────────────────────────────────────────────────
static bool isStationUri(const String& u) {
    return u.startsWith("x-sonosapi-stream:") || u.startsWith("x-sonosapi-radio:") ||
           u.startsWith("x-rincon-mp3radio:") || u.startsWith("x-sonosapi-hls");
}
static void pushEntry(const recents::Entry& e) {
    if (!s_loaded) return;      // the stored ring is read first, or this would be overwritten
    if (!takeLock(20)) { Serial.println("[RC] Ring busy, entry dropped"); return; }
    s_ring.push(e);
    s_gate.markDirty();
    bump();
    xSemaphoreGive(s_lock);
}
void recentsNotePlayed(char playKind, const String& uri, const String& meta, const String& title) {
    if (title.length() == 0 || uri.length() == 0) return;
    // Metadata arrives escaped (r:resMD) or plain (an <item> or decoded resMD).
    const String m = meta.indexOf("&lt;") >= 0 ? decodeHTMLEntities(meta) : meta;
    char type = 'F';
    if (playKind == 'X') {
        // A Plex reference (plex:<kind>:<id>, no host or token). The meta argument carries only the
        // artist text for the sub line; the stored entry has no metadata, so replay goes through plexPlayRef.
        const char* sub = meta.length() ? meta.c_str() : "Plex";
        recents::Entry xe;
        if (recents::makeEntry(xe, uri.startsWith("plex:album:") ? 'A' : 'F', 'X', title.c_str(), sub, uri.c_str(), "")) pushEntry(xe);
        return;
    }
    if (isStationUri(uri) || m.indexOf("audioBroadcast") >= 0) type = 'S';
    else if (m.indexOf("musicAlbum") >= 0) type = 'A';
    String sub = sonos.decodeHTML(sonos.extractXML(m, "r:description"));
    if (sub.length() == 0) sub = sonos.decodeHTML(sonos.extractXML(m, "dc:creator"));
    if (sub.length() == 0) sub = type == 'S' ? "Radio" : "Favorite";
    recents::Entry e;
    if (!recents::makeEntry(e, type, playKind, title.c_str(), sub.c_str(), uri.c_str(), meta.c_str())) return;
    pushEntry(e);
}
void recentsObserve(bool playing, bool isRadio, bool isLineInOrTv, const String& track,
                    const String& artist, const String& album, const String& station,
                    const String& uri) {
    // A Plex track URL holds the token and would replace the good 'X' entry; see recents_logic.h merge.
    if (plex::isPlexMediaUri(uri.c_str())) return;
    uint32_t key = 0;
    if (isRadio) {
        if (station.length() > 0) key = recents::keyTitle(station.c_str());
        else if (uri.length() > 0) key = recents::keyUri(uri.c_str());
    } else if (album.length() > 0) {
        key = recents::keyTitleSub(album.c_str(), artist.c_str());
    }
    if (!s_observer.tick(millis(), playing, isLineInOrTv, key)) return;
    recents::Entry e;
    bool ok;
    if (isRadio) {
        ok = recents::makeEntry(e, 'S', 'U', station.length() ? station.c_str() : track.c_str(),
                                "Radio", uri.c_str(), "");
    } else {
        // No container to replay for an album seen from the Sonos app: the track's own
        // uri is kept and replay is best effort (the tile's feedback times out if not).
        ok = recents::makeEntry(e, 'A', 'U', album.c_str(), artist.length() ? artist.c_str() : "Album",
                                uri.c_str(), "");
    }
    if (ok) pushEntry(e);
}
// ── NVS ─────────────────────────────────────────────────────────────────────
void recentsTick() {
    if (!s_loaded) {
        // Nothing is written until the stored ring has been read, or the first write
        // would replace it with an empty one.
        const String text = wifiPrefs.getString(NVS_KEY_RECENTS, "");
        if (takeLock(50)) {
            const int n = recents::parse(text.c_str(), s_ring);
            s_gate.setBaseline(recents::fnv1a(text.c_str()));
            s_loaded = true;
            nowPlayingSeedFromNvs();
            bump();
            xSemaphoreGive(s_lock);
            Serial.printf("[RC] Loaded %d recent item(s)\n", n);
        }
        return;
    }
    const uint32_t now = millis();
    if (!s_gate.due(now)) return;
    if (!takeLock(20)) return;
    const size_t n = recents::serialize(s_ring, s_text, sizeof(s_text));
    xSemaphoreGive(s_lock);
    const uint32_t h = recents::fnv1a(s_text, n);
    if (!s_gate.begin(now, h)) return;     // unchanged: spare the flash
    if (wifiPrefs.putString(NVS_KEY_RECENTS, s_text) == 0 && n > 0) {
        s_gate.failed();                   // not written: try again after the gap
        Serial.println("[RC] NVS write failed");
        return;
    }
    s_gate.committed(h);
}
uint32_t recentsVersion() { return s_version; }
int recentsSnapshot(RecentView* out, int max) {
    if (!out || max <= 0) return 0;
    if (!takeLock(5)) return -1;
    int n = s_ring.count();
    if (n > max) n = max;
    for (int i = 0; i < n; i++) {
        const recents::Entry& e = s_ring.at(i);
        RecentView& v = out[i];
        strlcpy(v.title, e.title, sizeof(v.title));
        strlcpy(v.sub, e.sub, sizeof(v.sub));
        v.type    = e.type;
        v.keyU    = recents::keyUri(e.uri);
        v.keyT    = recents::keyTitle(e.title);
        v.key     = recents::keyTitleSub(e.title, e.sub);
        v.hasMeta = e.hasMeta();
    }
    xSemaphoreGive(s_lock);
    return n;
}
// ── Replay ──────────────────────────────────────────────────────────────────
static recents::Entry    s_play;            // private copy for the task, guarded by s_play_busy
static volatile bool     s_play_busy = false;
// Blocking: plays one stored entry the way a tap does. Call off the LVGL task.
static bool replayEntry(const recents::Entry& pl) {
    bool ok = false;
    // Without metadata a container or station often fails silently, so a favourite of
    // the same name (which carries its own) is tried first.
    if (pl.play == 'X') ok = plexPlayRef(pl.uri, true, pl.title, pl.sub);   // remembers itself
    else if (!pl.hasMeta()) ok = favoritesPlayTitleMatch(pl.title, pl.type);
    if (!ok && pl.play != 'X') {
        const String uri(pl.uri), meta(pl.meta), title(pl.title);
        if (pl.play == 'C')      ok = sonos.playContainer(uri.c_str(), meta.c_str());
        else if (pl.play == 'P') ok = sonos.playPlaylist(uri.c_str(), title.c_str());
        else                     ok = sonos.playURI(uri.c_str(), meta.c_str());
        // A meta-less URI is a single observed track: do not store it as the last source,
        // or "play the latest selection" would replay one track instead of the album.
        if (ok && !(pl.play == 'U' && !pl.hasMeta()))
            favoritesRememberPlayed(pl.play, uri, meta, title);   // bumps recency
    }
    if (!ok) Serial.printf("[RC] Replay failed: %s\n", pl.title);
    return ok;
}
static void recPlayTask(void*) {
    const bool ok = replayEntry(s_play);
    if (!ok) favVerifyNoteStartFailed();
    s_play_busy = false;
    favoritesPlayRelease();
    vTaskDelete(NULL);
}
// For the revert task, which already holds the play guard: the entry whose key
// (keyTitleSub) is `key`, found again because the ring reorders as things are played.
bool recentsReplayByKeyBlocking(uint32_t key) {
    if (key == 0 || !takeLock(50)) return false;
    recents::Entry e;
    bool found = false;
    for (int i = 0; i < s_ring.count(); i++) {
        if (recents::keyTitleSub(s_ring.at(i).title, s_ring.at(i).sub) == key) { e = s_ring.at(i); found = true; break; }
    }
    xSemaphoreGive(s_lock);
    return found && replayEntry(e);
}
bool recentsPlayTile(int idx, uint32_t key) {
    if (s_play_busy || idx < 0) return false;
    if (!favoritesPlayAcquire()) return false;   // a favourite or last-source play is running
    if (!takeLock(20)) return false;
    bool found = false;
    if (idx < s_ring.count()) {
        const recents::Entry& e = s_ring.at(idx);
        if (recents::keyTitleSub(e.title, e.sub) == key) {
            s_play_busy = true;            // set before the copy: the task is not running yet
            s_play = e;
            found = true;
        }
    }
    xSemaphoreGive(s_lock);
    if (!found) { favoritesPlayRelease(); return false; }
    if (xTaskCreatePinnedToCore(recPlayTask, "RecPlay", 8192, NULL, 1, NULL, 1) != pdPASS) {
        s_play_busy = false;
        favoritesPlayRelease();
        Serial.println("[RC] Could not start the replay task");
        return false;
    }
    return true;
}
