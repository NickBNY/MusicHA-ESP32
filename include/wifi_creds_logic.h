#pragma once
/**
 * Saved Wi-Fi credentials: save, backup, rollback, forget, torn-write recovery,
 * and the gate for the one-button reconnect. Header-only and framework-free
 * (host-tested in test/test_wifi_creds).
 *
 * The rules this file exists to keep:
 *   - a failed attempt, a scan, a reconnect or a restart never changes the saved pair;
 *   - a new pair is saved only after the radio associated with that very SSID;
 *   - the previous known-good pair is kept in a backup slot;
 *   - only forget() removes anything.
 *
 * `Store` is any type with
 *     bool get(const char* key, char* out, size_t cap);   // false when absent
 *     bool put(const char* key, const char* value);       // false on failure
 *     void remove(const char* key);
 * so firmware wraps Preferences and tests wrap a map.
 */
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
namespace wifi_creds {
static const size_t SSID_LEN_MAX = 32;
static const size_t PSK_MAX = 64;
struct Pair {
    char ssid[SSID_LEN_MAX + 1];
    char pass[PSK_MAX + 1];
    Pair() { ssid[0] = 0; pass[0] = 0; }
    Pair(const char* s, const char* p) {
        ssid[0] = 0; pass[0] = 0;
        if (s) { strncpy(ssid, s, SSID_LEN_MAX); ssid[SSID_LEN_MAX] = 0; }
        if (p) { strncpy(pass, p, PSK_MAX); pass[PSK_MAX] = 0; }
    }
    bool empty() const { return ssid[0] == 0; }
    bool same(const Pair& o) const { return strcmp(ssid, o.ssid) == 0 && strcmp(pass, o.pass) == 0; }
};
// Key names (<= 15 chars). The first two are the long-standing keys.
static const char* const K_SSID     = "ssid";
static const char* const K_PASS     = "pass";
static const char* const K_SSID_BAK = "ssid_bak";
static const char* const K_PASS_BAK = "pass_bak";
static const char* const K_CHECK    = "cred_ck";
inline uint32_t hashPair(const Pair& p) {
    uint32_t h = 2166136261u;
    for (const char* c = p.ssid; *c; c++) { h ^= (uint8_t)*c; h *= 16777619u; }
    h ^= 0xFFu; h *= 16777619u;                       // separator: ("ab","c") != ("a","bc")
    for (const char* c = p.pass; *c; c++) { h ^= (uint8_t)*c; h *= 16777619u; }
    return h;
}
template <class Store> bool readPair(Store& s, const char* ks, const char* kp, Pair& out) {
    out = Pair();
    if (!s.get(ks, out.ssid, sizeof(out.ssid))) out.ssid[0] = 0;
    if (!s.get(kp, out.pass, sizeof(out.pass))) out.pass[0] = 0;
    return !out.empty();
}
template <class Store> bool readCurrent(Store& s, Pair& o) { return readPair(s, K_SSID, K_PASS, o); }
template <class Store> bool readBackup(Store& s, Pair& o)  { return readPair(s, K_SSID_BAK, K_PASS_BAK, o); }
template <class Store> bool readCheck(Store& s, uint32_t& v) {
    char b[16];
    if (!s.get(K_CHECK, b, sizeof(b))) return false;
    v = (uint32_t)strtoul(b, nullptr, 10);
    return true;
}
template <class Store> bool writeCheck(Store& s, uint32_t v) {
    char b[16];
    snprintf(b, sizeof(b), "%lu", (unsigned long)v);
    return s.put(K_CHECK, b);
}
// Writes the pair and reads it back. Password first, SSID last: a pair is only
// "present" once its SSID is, and the integrity word covers the rest.
template <class Store> bool writeVerified(Store& s, const char* ks, const char* kp, const Pair& p) {
    if (!s.put(kp, p.pass)) return false;
    if (!s.put(ks, p.ssid)) return false;
    Pair back;
    readPair(s, ks, kp, back);
    return back.same(p);
}
enum SaveResult {
    SAVE_OK = 0,
    SAVE_UNCHANGED,         // already the current pair; nothing written (spares flash)
    SAVE_EMPTY,             // refused: empty SSID
    SAVE_BACKUP_FAILED,     // could not store the backup; the current pair was not touched
    SAVE_VERIFY_FAILED,     // read-back mismatch; the previous pair was restored
};
// Call ONLY after the radio associated with `fresh.ssid`.
template <class Store> SaveResult save(Store& s, const Pair& fresh) {
    if (fresh.empty()) return SAVE_EMPTY;
    Pair cur;
    const bool haveCur = readCurrent(s, cur);
    if (haveCur && cur.same(fresh)) {
        uint32_t ck;
        if (!readCheck(s, ck) || ck != hashPair(cur)) writeCheck(s, hashPair(cur));
        return SAVE_UNCHANGED;
    }
    if (haveCur) {
        // The current pair is the known-good one. Declare it as the integrity
        // target, back it up, and only then touch the live slot.
        if (!writeCheck(s, hashPair(cur))) return SAVE_BACKUP_FAILED;
        if (!writeVerified(s, K_SSID_BAK, K_PASS_BAK, cur)) return SAVE_BACKUP_FAILED;
    }
    if (!writeVerified(s, K_SSID, K_PASS, fresh)) {
        if (haveCur) writeVerified(s, K_SSID, K_PASS, cur);
        else { s.remove(K_SSID); s.remove(K_PASS); }
        return SAVE_VERIFY_FAILED;
    }
    writeCheck(s, hashPair(fresh));
    return SAVE_OK;
}
enum RollbackResult { RB_OK = 0, RB_NO_BACKUP, RB_FAILED };
// One-tap rollback: the backup becomes the current pair (the backup is kept).
// The integrity target is written first so an interrupted rollback completes at
// the next boot (recover()).
template <class Store> RollbackResult rollback(Store& s) {
    Pair bak;
    if (!readBackup(s, bak)) return RB_NO_BACKUP;
    Pair cur;
    readCurrent(s, cur);
    if (cur.same(bak)) return RB_OK;
    if (!writeCheck(s, hashPair(bak))) return RB_FAILED;
    if (!writeVerified(s, K_SSID, K_PASS, bak)) return RB_FAILED;
    return RB_OK;
}
enum RecoverResult { REC_NONE = 0, REC_RESTORED };
// Boot-time check for a write that power loss cut short: the integrity word
// names a pair the current slot does not hold, and the backup does.
template <class Store> RecoverResult recover(Store& s) {
    uint32_t ck;
    if (!readCheck(s, ck)) return REC_NONE;
    Pair cur;
    readCurrent(s, cur);
    if (!cur.empty() && hashPair(cur) == ck) return REC_NONE;
    Pair bak;
    if (!readBackup(s, bak) || hashPair(bak) != ck) return REC_NONE;
    return writeVerified(s, K_SSID, K_PASS, bak) ? REC_RESTORED : REC_NONE;
}
// The ONLY remover. The caller has already confirmed with the user.
template <class Store> void forget(Store& s) {
    s.remove(K_SSID); s.remove(K_PASS);
    s.remove(K_SSID_BAK); s.remove(K_PASS_BAK);
    s.remove(K_CHECK);
}
// A pair entered by the user waits here until the radio proves it. It may be
// persisted only while connected to that very SSID; a failed attempt drops it.
struct Pending {
    Pair pair;
    bool active;
    Pending() : active(false) {}
    void arm(const Pair& p) { pair = p; active = true; }
    void drop() { pair = Pair(); active = false; }
    // True when the pair should be written now.
    bool due(bool connected, const char* connectedSsid) const {
        return active && !pair.empty() && connected && connectedSsid &&
               strcmp(connectedSsid, pair.ssid) == 0;
    }
};
// ── Status text ─────────────────────────────────────────────────────────────
// Arduino wl_status_t values (WiFiType.h), repeated so this stays framework-free.
enum { WLS_IDLE = 0, WLS_NO_SSID = 1, WLS_SCAN_DONE = 2, WLS_CONNECTED = 3,
       WLS_CONNECT_FAILED = 4, WLS_CONNECTION_LOST = 5, WLS_DISCONNECTED = 6 };
enum Outcome { OUT_CONNECTED, OUT_WRONG_PASSWORD, OUT_NOT_FOUND, OUT_TIMEOUT };
// `worst` is the most telling status seen while waiting.
inline Outcome outcomeFor(bool connected, bool sawAuthFail, bool sawNoSsid) {
    if (connected) return OUT_CONNECTED;
    if (sawAuthFail) return OUT_WRONG_PASSWORD;
    if (sawNoSsid) return OUT_NOT_FOUND;
    return OUT_TIMEOUT;
}
inline const char* outcomeText(Outcome o) {
    switch (o) {
        case OUT_CONNECTED:      return "Connected";
        case OUT_WRONG_PASSWORD: return "Wrong password";
        case OUT_NOT_FOUND:      return "Network not found";
        default:                 return "Timed out";
    }
}
// ── One-button reconnect gate ───────────────────────────────────────────────
// One run at a time and a cool-down after the last one ended. Wrap-safe: ages
// are unsigned 32-bit differences, so millis() wrapping (49.7 days) changes nothing
// and an idle age above 2^31 ms (24.8 days) is still read as long ago.
enum GateVerdict { GATE_GO, GATE_BUSY, GATE_COOLDOWN };
struct ReconnectGate {
    bool     running;
    bool     haveEnd;
    uint32_t endedMs;
    ReconnectGate() : running(false), haveEnd(false), endedMs(0) {}
    GateVerdict tryStart(uint32_t now, uint32_t cooldownMs) {
        if (running) return GATE_BUSY;
        if (haveEnd) {
            const uint32_t age = now - endedMs;
            if (age < cooldownMs) return GATE_COOLDOWN;
        }
        running = true;
        return GATE_GO;
    }
    void end(uint32_t now) { running = false; haveEnd = true; endedMs = now; }
    // Whole seconds left of the cool-down, 0 when none.
    uint32_t cooldownLeftS(uint32_t now, uint32_t cooldownMs) const {
        if (!haveEnd) return 0;
        const uint32_t age = now - endedMs;
        return age < cooldownMs ? (cooldownMs - age + 999) / 1000 : 0;
    }
};
}  // namespace wifi_creds
