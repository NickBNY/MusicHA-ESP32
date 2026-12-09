#pragma once
/**
 * Framework-free decision helpers for the network supervisor and for bounded
 * network waits. Host-tested by test/test_net_supervisor.
 *
 * Every comparison against millis() goes through sonos_sync::due()/elapsed(),
 * which subtract in uint32_t, so a wrap of the 32-bit clock (every 49.7 days)
 * does not flip a result.
 */
#include <stdint.h>
#include <stddef.h>
#include "sonos_sync_logic.h"

namespace netsup {

// A transfer that has gone `stallMs` without receiving a byte. `lastProgress`
// is the millis() of the last chunk (or of the start of the transfer).
inline bool stalled(uint32_t now, uint32_t lastProgress, uint32_t stallMs) {
    return sonos_sync::elapsed(now, lastProgress, stallMs);
}

// A transfer that has run for `budgetMs` of wall clock since `startedAt`,
// however much data trickled in meanwhile.
inline bool overBudget(uint32_t now, uint32_t startedAt, uint32_t budgetMs) {
    return sonos_sync::elapsed(now, startedAt, budgetMs);
}

// A one-shot guard flag held longer than `maxMs`. `since == 0` means the stamp
// was never set (callers store millis() | 1 so a real stamp is never 0), which
// is reported as not expired: there is nothing to measure against. A stamp up
// to a few ms ahead of `now` (set by another task after `now` was read, or
// `millis() | 1`) is also not expired.
inline bool guardExpired(uint32_t now, uint32_t since, uint32_t maxMs) {
    return since != 0 && (int32_t)(now - since) >= 0 && sonos_sync::elapsed(now, since, maxMs);
}


// ── Connectivity supervisor decisions ───────────────────────────────────────
// src/net_supervisor.cpp reads the world into Signals every SUP_EVAL_MS, asks
// classify() what is wrong and next() which single repair to try. Nothing here
// touches the network, a clock or a task, so the whole ladder runs on the host.
enum Gateway : uint8_t { GW_UNKNOWN = 0, GW_OK, GW_FAIL };
// What the supervisor believes is wrong, most specific cause first.
enum Cause : uint8_t {
    CS_OK = 0,
    CS_WIFI_DOWN,       // not associated
    CS_GATEWAY,         // associated, but the router does not answer an ICMP echo
    CS_MUTEX_STUCK,     // network_mutex held, no request has ended for a long time
    CS_POLL_STALLED,    // the polling task stopped passing its loop top
    CS_SPEAKER_SILENT,  // a speaker is selected and no SOAP answered for too long
    CS_ART_STUCK,       // art task stopped passing its loop top, or a one-shot guard is held too long
};
// One rung of the repair ladder. Order is escalation order.
enum Rung : uint8_t {
    R_NONE = 0,
    R_CLEAR_LATCHES,        // 1: heal expired one-shot guards
    R_WIFI_RECONNECT,       // 2a: WiFi.reconnect()
    R_WIFI_CYCLE,           // 2b: radio stop, drain, begin with saved credentials
    R_RESOLVE_SPEAKERS,     // 3a: urgent speaker/topology refresh
    R_RESTART_SONOS_TASKS,  // 3b: suspend then resume the Sonos tasks
    R_REBOOT,               // 4: quiesce and restart
    R_COUNT
};
// Everything the supervisor reads. Ages are milliseconds; the caller passes 0
// for a stamp that was never set (no age to judge) and the age since boot for a
// health stamp that has not been written yet.
struct Signals {
    bool     wifiUp;
    bool     rssiSane;          // RSSI in [-95,-1]; 0 or positive means unknown and counts as sane
    Gateway  gateway;
    bool     speakerSelected;
    bool     tasksRunning;      // the Sonos tasks exist
    uint32_t sonosSilentMs;     // age of last_soap_ok_ms
    uint32_t pollBeatAgeMs;
    uint32_t artBeatAgeMs;
    bool     artExpected;       // the art task should be alive (not clock screen, not OTA)
    uint32_t netMutexStuckMs;   // 0 while the mutex is free or requests keep ending
    uint32_t latchedMask;       // bit per one-shot flag held longer than its own timeout
    uint32_t dmaFree;           // diagnostic only
    bool     dmaFalling;        // diagnostic only: three falling samples near the DMA floor
    uint32_t topologyAgeMs;     // diagnostic only
    bool     otaBusy;
    uint32_t uptimeS;
    uint32_t untouchedMs;       // sonos_sync::untouchedMs(last_touch_time)
    uint8_t  speakerLink;       // diagnostic only: sonos_link::State of the selected speaker
};
struct Cfg {
    uint32_t graceMs;             // continuous unhealthy before the first action
    uint32_t silentMs;            // sonosSilentMs limit
    uint32_t pollBeatMs;
    uint32_t artBeatMs;
    uint32_t mutexStuckMs;
    uint32_t rebootAfterMs;       // unhealthy this long before a restart is considered
    uint32_t rebootAfterMutexMs;  // same for CS_MUTEX_STUCK, which nothing else can free
    uint32_t idleMs;              // panel untouched this long before a restart
    uint32_t coolLatchMs, coolReconnectMs, coolCycleMs, coolResolveMs, coolRestartMs;
};
inline uint32_t cooldownMs(const Cfg& c, Rung r) {
    switch (r) {
        case R_CLEAR_LATCHES:       return c.coolLatchMs;
        case R_WIFI_RECONNECT:      return c.coolReconnectMs;
        case R_WIFI_CYCLE:          return c.coolCycleMs;
        case R_RESOLVE_SPEAKERS:    return c.coolResolveMs;
        case R_RESTART_SONOS_TASKS: return c.coolRestartMs;
        default:                    return 0;
    }
}
// Priority: WIFI_DOWN, GATEWAY, MUTEX_STUCK, POLL_STALLED, SPEAKER_SILENT, ART_STUCK.
inline Cause classify(const Signals& s, const Cfg& c) {
    if (!s.wifiUp)                                         return CS_WIFI_DOWN;
    if (s.gateway == GW_FAIL)                              return CS_GATEWAY;
    if (s.netMutexStuckMs >= c.mutexStuckMs)               return CS_MUTEX_STUCK;
    if (s.tasksRunning && s.pollBeatAgeMs >= c.pollBeatMs) return CS_POLL_STALLED;
    if (s.speakerSelected && s.tasksRunning && s.sonosSilentMs >= c.silentMs)
                                                           return CS_SPEAKER_SILENT;
    if ((s.artExpected && s.artBeatAgeMs >= c.artBeatMs) || s.latchedMask != 0)
                                                           return CS_ART_STUCK;
    return CS_OK;
}
// ── Restart loop guard ──────────────────────────────────────────────────────
// Kept in RTC memory by the module. At most RESTART_MAX restarts inside
// RESTART_WINDOW_S, and never from a run younger than RESTART_MIN_UPTIME_S, so a
// fault the restart cannot fix does not turn into a boot loop.
constexpr uint32_t RESTART_MIN_UPTIME_S = 600;
constexpr uint32_t RESTART_WINDOW_S     = 6u * 3600u;
constexpr uint32_t RESTART_MAX          = 2;
struct RestartGuard {
    uint32_t count;
    uint32_t ageS;   // seconds of the window that passed before the current run began
};
// Seconds of the window elapsed now (saturating).
inline uint32_t windowAgeS(const RestartGuard& g, uint32_t uptimeS) {
    const uint32_t a = g.ageS + uptimeS;
    return a < g.ageS ? 0xFFFFFFFFu : a;
}
// A window older than 6 h counts as empty.
inline bool windowOpen(const RestartGuard& g, uint32_t uptimeS) {
    return g.count != 0 && windowAgeS(g, uptimeS) < RESTART_WINDOW_S;
}
inline bool canRestart(const RestartGuard& g, uint32_t uptimeS) {
    if (uptimeS < RESTART_MIN_UPTIME_S) return false;
    return !(windowOpen(g, uptimeS) && g.count >= RESTART_MAX);
}
// True when only the count blocks a restart (shown as "Restart limit reached").
inline bool limitReached(const RestartGuard& g, uint32_t uptimeS) {
    return windowOpen(g, uptimeS) && g.count >= RESTART_MAX;
}
inline void recordRestart(RestartGuard& g, uint32_t uptimeS) {
    if (g.count != 0 && !windowOpen(g, uptimeS)) { g.count = 0; g.ageS = 0; }
    g.ageS = (g.count == 0) ? 0 : windowAgeS(g, uptimeS);
    g.count++;
}
// ── Wi-Fi never connected: restart ──────────────────────────────────────────
// "If Wi-Fi does not connect, restart the device." Separate from the ladder's
// R_REBOOT (15 minutes unhealthy, 10 minute uptime floor): a panel whose Wi-Fi
// is down from boot would otherwise wait 15 minutes. After WIFI_BOOT_GRACE_MS of
// continuous disconnect the panel shows a countdown for WIFI_BOOT_COUNTDOWN_MS,
// then restarts. The uptime floor does not apply; the 2-per-6-hours RestartGuard
// does, so a router that is simply off ends in a panel that stays up and keeps
// retrying. Never without saved credentials, never during an update, never while
// the user is using the panel or running a Wi-Fi setup.
constexpr uint32_t WIFI_BOOT_GRACE_MS     = 180000;
constexpr uint32_t WIFI_BOOT_COUNTDOWN_MS = 10000;
enum WifiBootAction : uint8_t { WB_NONE = 0, WB_COUNTDOWN, WB_RESTART };
struct WifiBootDecision {
    WifiBootAction action;
    uint32_t       secondsLeft;   // WB_COUNTDOWN only, 10..1
};
// eligibleSince: stamp() of when the decision first became eligible, 0 = not eligible.
// The countdown runs from that moment, not from the disconnect time, so a veto that
// lifts late (touch idle, OTA done, Wi-Fi setup over, guard window ended) always
// gets the full on-screen notice first. Any veto resets it.
inline WifiBootDecision wifiBootDecide(uint32_t& eligibleSince, uint32_t now,
                                       bool haveCreds, bool wifiUp, bool otaBusy, bool userOpBusy,
                                       uint32_t disconnectedMs, uint32_t untouchedMs, uint32_t idleMs,
                                       const RestartGuard& g, uint32_t uptimeS) {
    const WifiBootDecision none = { WB_NONE, 0 };
    if (!haveCreds || wifiUp || otaBusy || userOpBusy || untouchedMs < idleMs ||
        limitReached(g, uptimeS) || disconnectedMs < WIFI_BOOT_GRACE_MS) {
        eligibleSince = 0;
        return none;
    }
    if (eligibleSince == 0) eligibleSince = now ? now : 1u;
    const uint32_t into = now - eligibleSince;   // unsigned: wrap-safe
    if (into >= WIFI_BOOT_COUNTDOWN_MS) return { WB_RESTART, 0 };
    return { WB_COUNTDOWN, (WIFI_BOOT_COUNTDOWN_MS - into + 999u) / 1000u };
}
// ── Ladder ──────────────────────────────────────────────────────────────────
// A stamp for "now" that is never 0. Not `now | 1`: that is up to 1 ms in the
// future, which elapsed() reads as a span of about 49 days.
inline uint32_t stamp(uint32_t now) { return now ? now : 1u; }
struct Ladder {
    uint32_t unhealthySince;        // stamp() of now when this unhealthy spell began, 0 = healthy
    uint32_t lastAt[R_COUNT];       // stamp() of each rung's last run, 0 = never (kept across spells)
    uint8_t  triedMask;             // rungs run during this spell
    uint8_t  lastRung;              // the most recent rung run, for the settle wait
};
inline bool tried(const Ladder& l, Rung r) { return (l.triedMask & (1u << r)) != 0; }
inline bool rebootAllowed(const Signals& s, const Cfg& c, const RestartGuard& g) {
    return !s.otaBusy && s.uptimeS >= RESTART_MIN_UPTIME_S && s.untouchedMs >= c.idleMs &&
           canRestart(g, s.uptimeS);
}
inline bool rungApplies(Rung r, Cause cause, const Signals& s, const Cfg& c, const Ladder& l,
                        uint32_t now, const RestartGuard& g) {
    const bool staleBeat = s.tasksRunning && s.pollBeatAgeMs >= c.pollBeatMs;
    const bool staleArt  = s.artExpected && s.artBeatAgeMs >= c.artBeatMs;
    switch (r) {
        case R_CLEAR_LATCHES:
            return s.latchedMask != 0 || staleBeat || staleArt;
        case R_WIFI_RECONNECT:
            return cause == CS_WIFI_DOWN || cause == CS_GATEWAY;
        case R_WIFI_CYCLE:
            // A silent speaker while the router answers is not a Wi-Fi fault.
            if (cause == CS_SPEAKER_SILENT && s.gateway == GW_OK) return false;
            return ((cause == CS_WIFI_DOWN || cause == CS_GATEWAY) && tried(l, R_WIFI_RECONNECT)) ||
                   cause == CS_MUTEX_STUCK ||
                   (cause == CS_SPEAKER_SILENT && tried(l, R_RESOLVE_SPEAKERS) &&
                    tried(l, R_RESTART_SONOS_TASKS));
        case R_RESOLVE_SPEAKERS:
            return cause == CS_SPEAKER_SILENT || cause == CS_GATEWAY;
        case R_RESTART_SONOS_TASKS:
            // Never while the mutex is stuck: force-deleting a holder would strand it.
            return s.netMutexStuckMs < c.mutexStuckMs &&
                   (cause == CS_POLL_STALLED ||
                    (cause == CS_SPEAKER_SILENT && tried(l, R_RESOLVE_SPEAKERS)));
        case R_REBOOT: {
            if (cause == CS_SPEAKER_SILENT && s.gateway == GW_OK) return false;
            const uint32_t after = (cause == CS_MUTEX_STUCK) ? c.rebootAfterMutexMs : c.rebootAfterMs;
            return sonos_sync::elapsed(now, l.unhealthySince, after) && rebootAllowed(s, c, g);
        }
        default:
            return false;
    }
}
// One rung per call, or R_NONE. Resets the moment health returns. Waits for the
// previous rung's cool-down before the next one, so a repair has time to work.
inline Rung next(Ladder& l, uint32_t now, const Signals& s, const Cfg& c, const RestartGuard& g) {
    const Cause cause = classify(s, c);
    if (cause == CS_OK) {
        l.unhealthySince = 0;
        l.triedMask = 0;
        l.lastRung = R_NONE;
        return R_NONE;
    }
    if (s.otaBusy) return R_NONE;   // an update owns the radio; the spell pauses
    if (l.unhealthySince == 0) l.unhealthySince = stamp(now);
    if (!sonos_sync::elapsed(now, l.unhealthySince, c.graceMs)) return R_NONE;
    if (l.lastRung != R_NONE &&
        !sonos_sync::elapsed(now, l.lastAt[l.lastRung], cooldownMs(c, (Rung)l.lastRung))) return R_NONE;
    for (uint8_t i = R_CLEAR_LATCHES; i < R_COUNT; i++) {
        const Rung r = (Rung)i;
        if (tried(l, r)) continue;
        if (l.lastAt[r] != 0 && !sonos_sync::elapsed(now, l.lastAt[r], cooldownMs(c, r))) continue;
        if (!rungApplies(r, cause, s, c, l, now, g)) continue;
        l.triedMask |= (uint8_t)(1u << r);
        l.lastAt[r] = stamp(now);
        l.lastRung = r;
        return r;
    }
    return R_NONE;
}
// ── Status line ─────────────────────────────────────────────────────────────
enum Status : uint8_t {
    ST_OK = 0, ST_RECONNECTING, ST_SPEAKER_SILENT, ST_RESTARTED, ST_LIMIT,
};
// `restartedBanner`: the previous run ended with a supervisor restart and no
// healthy evaluation has happened since 5 minutes of uptime.
inline Status statusFor(Cause cause, bool restartedBanner, bool limited) {
    if (cause != CS_OK && cause != CS_ART_STUCK && limited) return ST_LIMIT;
    switch (cause) {
        case CS_WIFI_DOWN:
        case CS_GATEWAY:        return ST_RECONNECTING;
        case CS_MUTEX_STUCK:
        case CS_POLL_STALLED:
        case CS_SPEAKER_SILENT: return ST_SPEAKER_SILENT;
        default:                return restartedBanner ? ST_RESTARTED : ST_OK;
    }
}
inline const char* statusText(Status st) {
    switch (st) {
        case ST_RECONNECTING:    return "Network: Wi-Fi reconnecting";
        case ST_SPEAKER_SILENT:  return "Network: Speaker not answering";
        case ST_RESTARTED:       return "Network: Restarted by supervisor";
        case ST_LIMIT:           return "Network: Restart limit reached";
        default:                 return "Network: OK";
    }
}
}  // namespace netsup
