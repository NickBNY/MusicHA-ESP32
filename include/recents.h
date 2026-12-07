#pragma once
/**
 * Recently played things, for the player's tile grid.
 *
 * The ring itself, its text format and the de-duplication rules are in
 * recents_logic.h (host-tested). This is the firmware side: a mutex around the
 * ring, the NVS copy, and the play path for a tapped tile.
 *
 * Two ways in:
 *   - an action: lastSourceSave() (favourites, Sources screen, tiles) calls
 *     recentsNotePlayed(), which has the container/uri and metadata to replay;
 *   - observed: updateUI() calls recentsObserve() every tick; something started
 *     elsewhere (the Sonos app) is recorded once it has played for 8 s.
 *
 * Everything here runs on mainAppTask (LVGL's task, internal SRAM stack). That is
 * what makes the NVS write safe; the play task only touches a private copy.
 */
#include <Arduino.h>
#include "recents_logic.h"
struct RecentView {
    char     title[recents::TITLE_MAX];
    char     sub[recents::SUB_MAX];
    char     type;           // 'A' album, 'F' favourite/other, 'S' station
    uint32_t keyU;           // recents::keyUri, 0 = none
    uint32_t keyT;           // recents::keyTitle, 0 = none
    uint32_t key;            // recents::keyTitleSub, checked again on tap
    bool     hasMeta;
};
// Records something the user just started. Cheap: copies under the mutex.
void     recentsNotePlayed(char playKind, const String& uri, const String& meta, const String& title);
// Feeds the observer with the player's state. Call every UI tick; strings may be empty.
void     recentsObserve(bool playing, bool isRadio, bool isLineInOrTv, const String& track,
                        const String& artist, const String& album, const String& station,
                        const String& uri);
// Loads the ring on the first call, writes it back when it changed (at most every 180 s).
void     recentsTick();
uint32_t recentsVersion();                                  // changes whenever the ring does
// Copies up to max entries, newest first. Returns the count, or -1 when the ring is busy.
int      recentsSnapshot(RecentView* out, int max);
// Replays entry idx if it still has the given key. False when busy, out of range or the
// list changed since it was painted; true means a play task was started.
bool     recentsPlayTile(int idx, uint32_t key);
// Blocking, for a task that already holds favoritesPlayAcquire(): replays the entry whose
// keyTitleSub is key. False when there is none or playback failed.
bool     recentsReplayByKeyBlocking(uint32_t key);
