/**
 * Now-playing snapshot and the "started" record. See include/now_playing.h and
 * include/now_playing_match_logic.h.
 */
#include "ui_common.h"
#include "config.h"
#include "now_playing.h"
#include "action_feedback_logic.h"
#include "fav_verify.h"
static npm::Live    s_live;
static uint32_t     s_live_ms  = 0;
static uint32_t     s_live_key = 0;
static npm::Tile    s_tiles[16];
static int          s_ntiles = 0;
static npm::Started s_started;
static bool         s_seeded = false;
void nowPlayingFeed(bool playing, bool isRadio, bool lineInOrTv, const String& track,
                    const String& artist, const String& album, const String& station,
                    const String& uri) {
    s_live = npm::makeLive(true, playing, isRadio, lineInOrTv, 0, uri.c_str(), track.c_str(),
                           artist.c_str(), album.c_str(), station.c_str());
    s_live_key = action_fb::keyOf(uri.c_str(), track.c_str(), station.c_str());
    s_live_ms = millis() | 1;
}
bool nowPlayingRefresh(uint32_t waitMs) {
    SonosDevice* d = sonos.getCurrentDevice();
    if (!d || !d->connected) return false;
    if (xSemaphoreTake(sonos.getDeviceMutex(), pdMS_TO_TICKS(waitMs)) != pdTRUE) return false;
    const String track = d->currentTrack, artist = d->currentArtist, album = d->currentAlbum;
    const String station = d->radioStationName, uri = d->currentURI;
    xSemaphoreGive(sonos.getDeviceMutex());
    nowPlayingFeed(d->isPlaying, d->isRadioStation, d->isLineIn || d->isTvAudio, track, artist, album, station, uri);
    return true;
}
npm::Live nowPlayingLive() {
    npm::Live l = s_live;
    if (!l.valid) return l;
    l.ageMs = (uint32_t)(int32_t)(millis() - s_live_ms);
    return l;
}
uint32_t nowPlayingKey() { return s_live_key; }
void nowPlayingSetTiles(const npm::Tile* t, int n) {
    if (n < 0) n = 0;
    if (n > (int)(sizeof(s_tiles) / sizeof(s_tiles[0]))) n = (int)(sizeof(s_tiles) / sizeof(s_tiles[0]));
    for (int i = 0; i < n; i++) s_tiles[i] = t[i];
    s_ntiles = n;
}
int nowPlayingTiles(npm::Tile* out, int max) {
    const int n = s_ntiles < max ? s_ntiles : max;
    for (int i = 0; i < n; i++) out[i] = s_tiles[i];
    return n;
}
const npm::Started& nowPlayingStarted() { return s_started; }
void nowPlayingSetStarted(const npm::Started& s) { s_started = s; }
static bool isStationUri(const String& u) {
    return u.startsWith("x-sonosapi-stream:") || u.startsWith("x-sonosapi-radio:") ||
           u.startsWith("x-rincon-mp3radio:") || u.startsWith("x-sonosapi-hls");
}
static npm::Started startedFrom(char kind, const String& uri, const String& title) {
    npm::Started s;
    s.valid = uri.length() > 0 && title.length() > 0;
    s.keyU = recents::keyUri(uri.c_str());
    s.keyT = recents::keyTitle(title.c_str());
    s.type = 'F';
    if (kind == 'C' || kind == 'P' || kind == 'X') s.station = npm::ST_NO;
    else s.station = isStationUri(uri) ? npm::ST_YES : npm::ST_ANY;
    return s;
}
void nowPlayingNoteSource(char kind, const String& uri, const String& title) {
    s_started = startedFrom(kind, uri, title);
    favVerifyNoteSource(s_started.keyU, s_started.keyT);
}
void nowPlayingSeedFromNvs() {
    if (s_seeded) return;
    s_seeded = true;
    if (s_started.valid) return;
    const String kind = wifiPrefs.getString(NVS_KEY_LAST_SRC_KIND, "");
    const String uri  = wifiPrefs.getString(NVS_KEY_LAST_SRC_URI, "");
    const String ttl  = wifiPrefs.getString(NVS_KEY_LAST_SRC_TITLE, "");
    if (kind.length() == 0 || uri.length() == 0) return;
    s_started = startedFrom(kind[0], uri, ttl);
}
