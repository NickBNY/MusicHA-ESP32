#pragma once
/**
 * Truthful play/pause glyph and "no communication with the speaker" decision.
 * Header-only and framework-free, so it runs in host tests (test_transport_link).
 * Time is always a parameter and compared wrap-safe, so a millis() rollover is
 * just another number.
 *
 * Two independent pieces:
 *   - parseTransportState / GlyphTracker: what the button shows, taken only from
 *     what the speaker reports (never from what the user last pressed).
 *   - linkReason / linkDown: whether the panel has lost contact with the speaker,
 *     with a delay so the button does not flicker and an immediate recovery on
 *     the first answer.
 *
 * The thresholds are named in include/config.h. The fallbacks below carry the
 * same values for the host build, where config.h (Arduino) is not available.
 */
#include <stdint.h>
#include <string.h>
#ifndef LINK_DOWN_MS
#define LINK_DOWN_MS 8000          // no answer this long, plus evidence of a failure
#endif
#ifndef LINK_DOWN_HARD_MS
#define LINK_DOWN_HARD_MS 20000    // no answer this long, even with no attempt seen
#endif
#ifndef LINK_ERR_THRESHOLD
#define LINK_ERR_THRESHOLD 3       // consecutive SOAP errors on the speaker
#endif
#ifndef TRANSITION_PENDING_MS
#define TRANSITION_PENDING_MS 600  // TRANSITIONING shorter than this is not shown
#endif
namespace transport_link {
// ── Transport state as the speaker reports it ────────────────────────────────
enum TransportState : uint8_t {
    TS_UNKNOWN = 0, TS_PLAYING, TS_PAUSED, TS_STOPPED, TS_NO_MEDIA, TS_TRANSITIONING
};
// Reads <CurrentTransportState>. The value is matched at the start of the tag
// body, so PAUSED_PLAYBACK is never read as PLAYING. Without the tag the whole
// text is searched, PAUSED first. Null or unrecognised is TS_UNKNOWN.
inline TransportState parseTransportState(const char* body) {
    if (!body) return TS_UNKNOWN;
    static const char tag[] = "<CurrentTransportState>";
    const char* p = strstr(body, tag);
    if (p) {
        const char* v = p + sizeof(tag) - 1;
        if (strncmp(v, "PLAYING", 7) == 0)          return TS_PLAYING;
        if (strncmp(v, "PAUSED", 6) == 0)           return TS_PAUSED;
        if (strncmp(v, "STOPPED", 7) == 0)          return TS_STOPPED;
        if (strncmp(v, "NO_MEDIA_PRESENT", 16) == 0) return TS_NO_MEDIA;
        if (strncmp(v, "TRANSITIONING", 13) == 0)   return TS_TRANSITIONING;
        return TS_UNKNOWN;
    }
    if (strstr(body, "PAUSED"))        return TS_PAUSED;
    if (strstr(body, "PLAYING"))       return TS_PLAYING;
    if (strstr(body, "STOPPED"))       return TS_STOPPED;
    if (strstr(body, "NO_MEDIA"))      return TS_NO_MEDIA;
    if (strstr(body, "TRANSITIONING")) return TS_TRANSITIONING;
    return TS_UNKNOWN;
}
// ── Glyph ────────────────────────────────────────────────────────────────────
struct GlyphView {
    bool showPause;   // true: pause glyph (the speaker is playing)
    bool pending;     // TRANSITIONING for at least TRANSITION_PENDING_MS: muted tint
};
// Keeps the last steady state so TRANSITIONING (a track-change blip, an HLS
// start) never flips the glyph. A link-down does not touch it: the last known
// state stays and the caller only dims it.
struct GlyphTracker {
    bool     lastSteadyPlaying = false;
    bool     transActive       = false;
    uint32_t transSinceMs      = 0;
    GlyphView update(TransportState st, uint32_t now) {
        GlyphView v;
        if (st == TS_TRANSITIONING) {
            if (!transActive) { transActive = true; transSinceMs = now; }
            v.pending = (uint32_t)(now - transSinceMs) >= TRANSITION_PENDING_MS;
        } else {
            transActive = false;
            v.pending = false;
            if (st != TS_UNKNOWN) lastSteadyPlaying = (st == TS_PLAYING);
        }
        v.showPause = lastSteadyPlaying;
        return v;
    }
    void reset() { lastSteadyPlaying = false; transActive = false; transSinceMs = 0; }
};
// ── Link ─────────────────────────────────────────────────────────────────────
enum LinkReason : uint8_t { LINK_OK = 0, LINK_NO_SPEAKER, LINK_WIFI_DOWN, LINK_SPEAKER_SILENT };
struct LinkInputs {
    bool     wifiUp;
    bool     speakerSelected;
    bool     connected;          // SonosDevice::connected of the transport target
    bool     supervisorSilent;   // net supervisor reports "speaker not answering"
    uint32_t errorCount;         // SonosDevice::errorCount of the transport target
    uint32_t nowMs;
    uint32_t lastOkMs;           // last 200/500 answer from the target; 0 = never
    uint32_t lastFailMs;         // last failed attempt; 0 = never
    uint32_t selectedSinceMs;    // when this speaker was selected; 0 = unknown
};
// Wrap-safe: true when a is at or after b (signed difference).
inline bool atOrAfter(uint32_t a, uint32_t b) { return (int32_t)(a - b) >= 0; }
inline LinkReason linkReason(const LinkInputs& in) {
    if (!in.speakerSelected) return LINK_NO_SPEAKER;
    if (in.supervisorSilent) return LINK_SPEAKER_SILENT;
    // Reference point: the newer of the last answer and the moment of selection,
    // so a room that has not been polled yet is not grey on selection.
    uint32_t ref = in.lastOkMs;
    if (in.selectedSinceMs != 0 && (ref == 0 || atOrAfter(in.selectedSinceMs, ref))) ref = in.selectedSinceMs;
    const uint32_t age = (ref == 0) ? 0xFFFFFFFFu : (uint32_t)(in.nowMs - ref);
    if (age < LINK_DOWN_MS) return LINK_OK;
    const bool failedAfterOk = in.lastFailMs != 0 &&
        (in.lastOkMs == 0 || (int32_t)(in.lastFailMs - in.lastOkMs) > 0);
    if (!in.wifiUp) return LINK_WIFI_DOWN;
    if (!in.connected || in.errorCount >= LINK_ERR_THRESHOLD ||
        failedAfterOk || age >= LINK_DOWN_HARD_MS) return LINK_SPEAKER_SILENT;
    return LINK_OK;
}
inline bool linkDown(const LinkInputs& in) { return linkReason(in) != LINK_OK; }
}  // namespace transport_link
