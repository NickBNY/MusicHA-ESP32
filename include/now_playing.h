#pragma once
/**
 * What the speaker is playing, as keys the tile grid can be matched against, and
 * the source this panel started last. LVGL task (mainAppTask) only; no locks, no
 * network. The matching rules are in now_playing_match_logic.h (host-tested).
 */
#include <Arduino.h>
#include "now_playing_match_logic.h"
// From updateUI(), with the strings it already copied under deviceMutex.
void nowPlayingFeed(bool playing, bool isRadio, bool lineInOrTv, const String& track,
                    const String& artist, const String& album, const String& station,
                    const String& uri);
// Reads the selected speaker now (deviceMutex, waitMs) into the snapshot. False when the lock
// or the speaker is not available. Used by the 20 s favourite check, which cannot rely on
// updateUI() having run since nothing changed.
bool nowPlayingRefresh(uint32_t waitMs);
// The last snapshot, aged. valid = false until the first feed.
npm::Live nowPlayingLive();
// action_fb::keyOf(uri, track, station) of the last snapshot: changes with the source or track.
uint32_t  nowPlayingKey();
// The tiles as painted, in grid order (set by the Amber grid after each repaint).
void      nowPlayingSetTiles(const npm::Tile* t, int n);
int       nowPlayingTiles(npm::Tile* out, int max);
// The source this panel started last.
const npm::Started& nowPlayingStarted();
void      nowPlayingSetStarted(const npm::Started& s);
// From lastSourceSave(): kind C/P/U/X, the play uri and the title.
void      nowPlayingNoteSource(char kind, const String& uri, const String& title);
// Once, after the recents ring is loaded: seeds Started from NVS_KEY_LAST_SRC_*.
void      nowPlayingSeedFromNvs();
