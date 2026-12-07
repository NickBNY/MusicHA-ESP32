#pragma once
/**
 * LVGL glue for the truthful play/pause glyph and the "no communication" grey-out.
 * The decisions are in include/transport_link_logic.h (host-tested in
 * test/test_transport_link); this module reads the speaker state, applies it to
 * the transport widgets and refuses commands while the link is down. The widgets
 * stay clickable on purpose: a tap reaches the handler, which shows the hint.
 *
 * Everything here runs on the LVGL task. Nothing takes a mutex per call: the
 * state is a word-read snapshot, evaluated at most every 400 ms and re-applied to
 * widgets only when it changed. There is no timer of its own: transportUiTick()
 * is called from updateUI() and from the existing 100 ms position timer and the
 * 500 ms dock timer, which already pause while the panel is dimmed.
 */
#include <lvgl.h>
#include "transport_link_logic.h"
struct TransportView {
    bool pause;       // glyph: true = pause (the speaker is playing)
    bool pending;     // TRANSITIONING for a while: muted tint
    bool linkDown;    // no communication: transport controls are disabled
    uint8_t reason;   // transport_link::LinkReason
};
// A control that is greyed with the link: btn_play, prev, next, shuffle, repeat and
// the music tiles. Adds the shared link-down style once
// (on LV_STATE_USER_2: see the note at the top of transport_ui.cpp). The object is dropped from
// the registry when LVGL deletes it. Ignored when null or when the registry is full.
void transportUiRegister(lv_obj_t* obj);
// A theme rebuild: forget the applied state so the next tick repaints every widget.
void transportUiForget();
// Evaluates (at most every 400 ms) and applies glyph and link style. Cheap when
// nothing changed.
void transportUiTick();
// The cached shared view, for widgets this module does not own (the settings dock).
TransportView transportUiView();
// For a widget outside the registry (the settings dock play button): add the shared
// link-down style once after creating it, then toggle with transportUiSetDisabled()
// from the dock's own tick. It uses LV_STATE_USER_2 and stays clickable, so a tap
// still reaches its handler, which refuses and shows the hint.
void transportUiStyleOnly(lv_obj_t* obj);
void transportUiSetDisabled(lv_obj_t* obj, bool down);
// True while the link is down (cached view).
bool transportLinkIsDown();
// First line of every transport handler: true when the command may go out. When the
// link is down it shows "No connection to <room>" and returns false.
bool transportLinkGate();
