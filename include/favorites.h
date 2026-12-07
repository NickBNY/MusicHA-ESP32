#pragma once
/**
 * Sonos Favorites on the player, and the "last played source".
 *
 * The first FAV_SHOWN favorites are fetched in the background (one Browse of FV:2)
 * and kept in memory, so the player can draw them without a network call and a
 * tap starts playback without ever blocking the UI thread.
 *
 * The last source a user started - from a favorite here or from the Sources
 * screen - is written to NVS so that Play on a speaker with nothing queued can
 * start it again.
 */
#include <Arduino.h>

int         favoritesCount();             // 0..FAV_SHOWN
const char* favoritesTitle(int index);    // "" when out of range; not locked
// Copies a title under the list lock (5 ms wait). False on timeout or out of range.
bool        favoritesTitleCopy(int index, char* out, size_t n);
// One favourite as the tile grid needs it.
struct FavView {
    char     title[48];
    char     sub[32];
    char     type;       // 'A' album, 'F' other, 'S' station (from the DIDL upnp:class)
    uint32_t keyU;       // recents::keyUri of the play uri, 0 = none
    uint32_t keyT;       // recents::keyTitle
    uint32_t key;        // recents::keyTitleSub, checked again on tap
};
// Copies slot i under the list lock (5 ms wait). False on timeout or out of range.
bool        favoritesView(int index, FavView* out);
uint32_t    favoritesVersion();           // changes whenever the list does
void        favoritesRequestRefresh();    // fetch at the next idle moment
void        favoritesTick();              // from mainAppTask; cheap
// Clears the list-fetch guard after 60 s and the play guard after 120 s if their
// one-shot task never ended. True if it cleared one. Call from mainAppTask.
bool        favoritesGuardsHeal(uint32_t now);
bool        favoritesPlay(int index);     // starts playback off the UI thread; true = started
// Same, but only when slot idx still holds the favourite the tile was painted from.
bool        favoritesPlayChecked(int index, uint32_t key);
// Blocking (call off the UI thread): plays the favourite whose title matches and whose
// type is compatible, if there is one. False when none matches or playback failed.
bool        favoritesPlayTitleMatch(const char* title, char type);
// Blocking, for a task that already holds favoritesPlayAcquire(): plays the favourite whose
// keyTitleSub is key. False when there is none or playback failed.
bool        favoritesPlayByKeyBlocking(uint32_t key);
bool        favoritesPlayAcquire();    // shared single-flight guard for play tasks
void        favoritesPlayRelease();
// Queues the "last source" write (and the recents bump) for mainAppTask. Task-safe.
void        favoritesRememberPlayed(char kind, const String& uri, const String& meta, const String& title);

// Plays a favorite / browse item given its DIDL <item> XML, exactly as the Sources
// screen does, and remembers it as the last source. Blocking: call off the UI thread.
bool        favoritePlayItemXML(const String& itemXML);

// The last source. Save is cheap and must run on mainAppTask (NVS write).
bool        lastSourceExists();
String      lastSourceTitle();
void        lastSourceSave(char kind, const String& uri, const String& meta, const String& title);
void        lastSourcePlay();             // async; no-op when nothing was saved

// Opens the Favorites browser (the player's album art does this when tapped).
void        openFavoritesScreen();
