#pragma once
/**
 * Plex music source, firmware side (plain HTTP to a Plex Media Server on the LAN).
 * Pure logic (JSON, URLs, DIDL, address parsing) is in plex_logic.h and host-tested.
 *
 * Threading: everything marked BLOCKING does network I/O and must run on a one-shot task with an
 * internal-SRAM stack (at least 8 KB, 10 KB advised), never on the LVGL task. At most one Plex
 * operation runs at a time: a second call returns false with status "Busy". plexSaveConfig() and
 * plexSetEnabled() write NVS and follow the same rule as every NVS write in this firmware
 * (mainAppTask or an internal-stack task). The token has no getter: only its length is readable.
 */
#include <Arduino.h>
#include "plex_logic.h"

enum class PlexState : uint8_t { Idle, Working, Ok, Error };

// ── Config (lazy-loaded from NVS on first use) ──
void   plexInit();
bool   plexEnabled();
bool   plexConfigured();                 // enabled and a host is stored (token optional)
const char* plexHost();                  // host only, no port
int    plexPort();
bool   plexHasToken();
size_t plexTokenLen();
// Validates the typed server with plex::parseServerAddress and the token text. tokenText nullptr or ""
// keeps the stored token, unless clearToken. On failure returns false and, when err is given, a
// short reason. Nothing is stored on failure.
bool   plexSaveConfig(bool enabled, const char* hostText, const char* tokenText, bool clearToken,
                      char* err = nullptr, size_t errCap = 0);
void   plexSetEnabled(bool on);

// ── Status line for the UI timer (copy under a lock; never blocks) ──
PlexState plexStatus(char* out, size_t cap);
bool   plexBusy();
bool   plexGuardHeal(uint32_t now);      // clears a stuck busy flag after PLEX_GUARD_HEAL_MS; call from mainAppTask

// ── BLOCKING calls (one-shot task only). Paths come from plex::path*(). ──
// Libraries of type "artist". Skip the library level when *n == 1.
bool   plexFetchSections(plex::Row* rows, int cap, int* n);
// Artists, albums, recently added, playlists (kind says which rows to expect).
bool   plexFetchRows(const char* path, plex::Kind kind, plex::Row* rows, int cap, plex::Page& page);
bool   plexFetchTracks(const char* path, plex::Track* tracks, int cap, plex::Page& page);
// Uses the values given (typed, not saved). token may be nullptr. Writes the user-facing result text.
bool   plexTestConnection(const char* host, int port, const char* token, char* resultText, size_t cap);
// ref is plex:album:<id>, plex:track:<id> or plex:playlist:<id>. replace=true plays now (queue
// replaced); false appends. title/sub are what recents show; when title is empty it is taken from the
// first track. Tracks are fetched BEFORE the speaker is touched. A replace play is remembered as the
// last source and in recents (kind 'X'). Status text is updated; returns true when playback/queueing started.
bool   plexPlayRef(const char* ref, bool replace, const char* title = nullptr, const char* sub = nullptr);
