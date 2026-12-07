#pragma once
/**
 * Visual feedback for "play / pause / start this" until Sonos confirms it.
 *
 * LVGL glue over include/action_feedback_logic.h (the host-tested state machine).
 * Everything runs on the LVGL task; nothing here touches the network. One request
 * is active at a time: a new feedbackBegin() tears the older one down first.
 *
 * The anchor is the widget that was pressed (btn_play, or a tile). Effects are
 * created next to it and die with its screen, so a theme switch leaves nothing
 * dangling.
 */
#include <lvgl.h>
#include "action_feedback_logic.h"
// Returns false (and does nothing) when anchor is null.
// alreadyCurrent: START of the source that is already current, so the key cannot
// change; confirmation is then "playing for 500 ms" (see the logic header).
bool feedbackBegin(action_fb::Kind kind, lv_obj_t* anchor, bool alreadyCurrent = false);
// Stops the effects and restores the anchor. Safe to call at any time. Also drops a
// favourite verification in progress (src/fav_verify.cpp): a newer action wins.
void feedbackCancel();
// A START whose outcome the caller judges (a tapped favourite, include/fav_verify_logic.h).
// The progress indicator stays up until judge() returns non-zero or windowMs + 3 s pass.
// judge runs on the LVGL task every 150 ms: 0 pending, 1 confirmed, 2 failed (the
// text it wrote to toast is shown next to the tile), 3 over, show nothing.
typedef int (*FeedbackJudgeFn)(uint32_t now, char* toast, size_t toastLen);
// True while an indicator is up (effects own the anchor's styles).
bool feedbackActive();
bool feedbackBeginVerify(lv_obj_t* anchor, uint32_t windowMs, FeedbackJudgeFn judge);
