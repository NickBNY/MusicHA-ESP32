#pragma once
/**
 * Per-speaker link health: when is a speaker "slow", "reconnecting" or "lost".
 * Header-only and framework-free, so it runs in host tests (test_sonos_link).
 * Time is always a parameter and compared wrap-safe ((int32_t)(now - at)), so a
 * millis() rollover is just another number. A stamp of 0 means "never".
 *
 * Rules:
 *   - Any HTTP answer (a positive code, including 403/500/503) means the speaker
 *     is reachable. It clears the failure streak and never counts as a failure.
 *   - A local error (-8, SOAP_NOT_SENT) says nothing about the speaker.
 *   - A transport failure counts, unless Wi-Fi is down, the radio is busy with an
 *     art/lyrics/photo transfer, or Wi-Fi joined less than WIFI_SETTLE_MS ago. An
 *     ignored failure only pushes the next background attempt back.
 *   - LOST needs LOSS_MIN_FAILS failures spread over at least LOSS_MIN_SPAN_MS and
 *     a failed probe (a different endpoint than SOAP) after the first failure.
 *     A probe that answers clears the streak.
 *   - Background retries back off 1, 2, 4, 8, 15, 30 s. Foreground (user) calls
 *     are never blocked.
 *
 * The constants carry the same values on the device and in host tests.
 */
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#ifndef LOSS_MIN_FAILS
#define LOSS_MIN_FAILS 3           // transport failures before LOST is possible
#endif
#ifndef LOSS_MIN_SPAN_MS
#define LOSS_MIN_SPAN_MS 12000     // first to latest counted failure
#endif
#ifndef PROBE_MIN_FAILS
#define PROBE_MIN_FAILS 2          // failures before a probe is worth sending
#endif
#ifndef PROBE_MIN_SPAN_MS
#define PROBE_MIN_SPAN_MS 6000     // ... and this long after the first failure
#endif
#ifndef PROBE_GAP_MS
#define PROBE_GAP_MS 10000         // between two probes
#endif
#ifndef RESOLVE_GAP_MS
#define RESOLVE_GAP_MS 60000       // between two topology/IP re-resolves
#endif
#ifndef WIFI_SETTLE_MS
#define WIFI_SETTLE_MS 8000        // failures this soon after a Wi-Fi join are ignored
#endif
namespace sonos_link {

constexpr int SOAP_NOT_SENT_CODE = -50;   // mirrors SonosController::SOAP_NOT_SENT
constexpr int HTTP_LOCAL_ERR     = -8;    // HTTPClient: local, not a network verdict

enum CodeClass : uint8_t { ANSWERED = 0, TRANSPORT_FAIL, LOCAL, OK_200 };
enum State : uint8_t { OK = 0, SLOW, RECONNECTING, LOST };

inline CodeClass classify(int httpCode) {
    if (httpCode == 200) return OK_200;
    if (httpCode > 0) return ANSWERED;               // 403, 500, 503, 7xx: the speaker answered
    if (httpCode == HTTP_LOCAL_ERR || httpCode == SOAP_NOT_SENT_CODE) return LOCAL;
    return TRANSPORT_FAIL;                           // -1..-6, -11, 0 and other negatives
}

// Delay before the next background attempt after the n-th consecutive failure.
inline uint32_t retryDelayMs(uint32_t streak) {
    static const uint32_t kSteps[] = {1000, 2000, 4000, 8000, 15000, 30000};
    uint32_t i = streak ? streak - 1 : 0;
    if (i > 5) i = 5;
    return kSteps[i];
}

// Pause before attempt n (0-based) of the cached-speaker check after a Wi-Fi join.
inline uint32_t settleDelayMs(int attempt) {
    return attempt <= 0 ? 1000u : (attempt == 1 ? 2000u : 4000u);
}

struct ResultCtx {
    bool wifiUp = true;
    bool radioBusyElsewhere = false;
};

struct Monitor {
    State    cur = OK;
    uint32_t streak = 0;                 // counted consecutive transport failures
    uint32_t firstFailMs = 0;            // 0 = none
    uint32_t lastFailMs = 0;
    uint32_t lastContactMs = 0;          // last answer of any kind
    uint32_t nextTryMs = 0;              // 0 = no back-off pending
    uint32_t lastProbeMs = 0;
    bool     probeFailedSinceFirstFail = false;
    uint32_t lastResolveMs = 0;
    uint32_t wifiSettleUntilMs = 0;      // 0 = no settle window
    bool     recoveredPending = false;
    bool     recoveredWasLost = false;
    uint32_t recoveredAfterMs = 0;       // length of the outage that just ended, first failure to answer
    uint32_t ignored = 0;                // failures not counted (radio busy, Wi-Fi settling)
    int      lastCode = 0;

    State state() const { return cur; }

    static uint32_t stamp(uint32_t t) { return t ? t : 1; }   // 0 is reserved for "never"
    static bool reached(uint32_t now, uint32_t at) { return (int32_t)(now - at) >= 0; }
    uint32_t spanMs(uint32_t now) const { return firstFailMs ? (uint32_t)(now - firstFailMs) : 0; }
    bool inSettle(uint32_t now) const { return wifiSettleUntilMs && !reached(now, wifiSettleUntilMs); }

    void evaluate(uint32_t now) {
        if (cur == LOST) return;                       // only an answer leaves LOST
        if (streak >= LOSS_MIN_FAILS && spanMs(now) >= LOSS_MIN_SPAN_MS && probeFailedSinceFirstFail) cur = LOST;
        else if (streak >= 2) cur = RECONNECTING;
        else if (streak == 1) cur = SLOW;
        else cur = OK;
    }

    void clearStreak() {
        streak = 0; firstFailMs = 0; nextTryMs = 0; probeFailedSinceFirstFail = false;
    }

    void recover(uint32_t now) {
        if (cur == RECONNECTING || cur == LOST) {
            recoveredPending = true;
            recoveredWasLost = (cur == LOST);
            recoveredAfterMs = firstFailMs ? (uint32_t)(now - firstFailMs) : 0;
        }
        clearStreak();
        cur = OK;
        lastContactMs = stamp(now);
    }

    void onResult(uint32_t now, int code, const ResultCtx& ctx) {
        lastCode = code;
        switch (classify(code)) {
            case LOCAL: return;
            case ANSWERED:
            case OK_200: recover(now); return;
            case TRANSPORT_FAIL: break;
        }
        if (!ctx.wifiUp || ctx.radioBusyElsewhere || inSettle(now)) {
            ignored++;
            nextTryMs = stamp(now + retryDelayMs(streak ? streak : 1));
            return;
        }
        streak++;
        if (streak == 1) firstFailMs = stamp(now);
        lastFailMs = stamp(now);
        nextTryMs = stamp(now + retryDelayMs(streak));
        evaluate(now);
    }

    // A probe is sent only after probeDue(); its result lands here.
    void onProbe(uint32_t now, bool answered) {
        lastProbeMs = stamp(now);
        if (answered) { recover(now); return; }
        if (streak >= 1) probeFailedSinceFirstFail = true;
        evaluate(now);
    }

    void onWifiUp(uint32_t now) { wifiSettleUntilMs = stamp(now + WIFI_SETTLE_MS); }

    // The speaker moved to another address: the old failures say nothing about the new one.
    void onIpChanged(uint32_t now) {
        (void)now;
        clearStreak();
        if (cur != LOST) cur = OK;                     // LOST stays so the first answer reports recovery
    }

    bool attemptAllowed(uint32_t now, bool background) const {
        if (!background) return true;
        return nextTryMs == 0 || reached(now, nextTryMs);
    }

    bool probeDue(uint32_t now) const {
        if (streak < PROBE_MIN_FAILS || spanMs(now) < PROBE_MIN_SPAN_MS) return false;
        return lastProbeMs == 0 || (uint32_t)(now - lastProbeMs) >= PROBE_GAP_MS;
    }

    // True at most once per RESOLVE_GAP_MS, and only after a probe failed. Consumes the slot.
    bool resolveDue(uint32_t now) {
        if (!probeFailedSinceFirstFail) return false;
        if (lastResolveMs != 0 && (uint32_t)(now - lastResolveMs) < RESOLVE_GAP_MS) return false;
        lastResolveMs = stamp(now);
        return true;
    }

    // Consumed once by the polling task. wasLost tells whether the queue needs a re-read.
    bool takeRecovered(bool* wasLost) {
        if (!recoveredPending) return false;
        recoveredPending = false;
        if (wasLost) *wasLost = recoveredWasLost;
        return true;
    }
};

inline void describe(State s, uint32_t ageMs, char* buf, size_t n) {
    if (!buf || n == 0) return;
    switch (s) {
        case OK:           snprintf(buf, n, "Speaker: OK"); break;
        case SLOW:         snprintf(buf, n, "Speaker: slow"); break;
        case RECONNECTING: snprintf(buf, n, "Speaker: reconnecting %u s", (unsigned)(ageMs / 1000)); break;
        case LOST:         snprintf(buf, n, "Speaker: lost %u s", (unsigned)(ageMs / 1000)); break;
    }
}

// Order in which to ask speakers for the topology: healthy members first, other
// non-healthy members next, the suspect (usually the selected, silent one) last.
// Writes at most n indices to out and returns how many were written.
inline int orderForResolve(const State* states, int n, int suspect, int* out) {
    int k = 0;
    for (int i = 0; i < n; i++) if (i != suspect && states[i] == OK) out[k++] = i;
    for (int i = 0; i < n; i++) if (i != suspect && states[i] != OK) out[k++] = i;
    if (suspect >= 0 && suspect < n) out[k++] = suspect;
    return k;
}

}  // namespace sonos_link
