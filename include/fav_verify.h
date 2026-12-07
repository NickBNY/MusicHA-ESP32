#pragma once
/**
 * "A tapped favourite must really be playing within FAV_VERIFY_MS, or the previous
 * source comes back." LVGL glue over include/fav_verify_logic.h (the host-tested
 * decision logic) and include/now_playing_match_logic.h (what is playing).
 *
 * Threading: everything except favVerifyNoteStartFailed() and the revert task runs
 * on the LVGL task (mainAppTask). The revert is one one-shot task that goes through
 * the same play calls a tap uses, so the network discipline (PlayLockGuard, network
 * mutex, SDIO wait) is the existing one.
 */
#include <lvgl.h>
#include "now_playing_match_logic.h"
// 1. On the tap, before the play task is started: remembers what plays now.
//    prevMode / prevKey: the tile highlighted at that moment (OFF / 0 when none).
void favVerifyCapture(npm::Mode prevMode, uint32_t prevKey);
// 2. After the play task started. anchor is the tapped tile's card; title is its text.
//    Starts the 20 s verification and the progress indicator. False: no verification
//    (no anchor); the tile still counts as the started source.
bool favVerifyStart(lv_obj_t* anchor, const npm::Tile& tapped, const char* title);
// A newer user action. Drops the verification and any revert that has not started.
void favVerifyCancel();
// True while a tapped favourite is still being verified (the 20 s window is open).
bool favVerifyVerifying();
// From lastSourceSave(): another source started by this panel cancels a verification.
void favVerifyNoteSource(uint32_t keyU, uint32_t keyT);
// Any task: the play call of the tapped favourite returned an error.
void favVerifyNoteStartFailed();
// mainAppTask, from favoritesTick(): shows the outcome of a finished revert.
void favVerifyPoll();
// Frees the revert guard if its task never ended (120 s). True if it did.
bool favVerifyHeal(uint32_t now);
