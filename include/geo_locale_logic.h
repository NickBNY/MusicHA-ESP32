#ifndef GEO_LOCALE_LOGIC_H
#define GEO_LOCALE_LOGIC_H
/**
 * Time zone and units from an IP geolocation answer: parsing, mapping and the
 * anti flip-flop decision. Framework-free so it runs under `pio test -e native`
 * (see test/test_geo_locale). No network, NVS or RTOS calls in here.
 *
 * Wrap-safe time goes through sonos_sync::due/elapsed.
 */

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <ArduinoJson.h>

#include "sonos_sync_logic.h"
#include "tz_table.h"

namespace geo {

static const int32_t MAX_OFFSET_SEC = 14 * 3600;
static const uint32_t STALE_SEC = 7u * 24u * 3600u;       // unconfirmed cache may be overridden
static const uint32_t REFRESH_MS = 24u * 3600u * 1000u;   // scheduled lookup interval
static const uint32_t RECHECK_MS = 10u * 60u * 1000u;     // confirm a changed answer
static const uint32_t RETRY_MIN_MS = 5u * 60u * 1000u;    // first retry after a failure
static const uint32_t RETRY_MAX_MS = 60u * 60u * 1000u;   // retry ceiling

struct IpGeo {
    bool ok = false;
    float lat = 0.0f, lon = 0.0f;
    char city[48] = {};
    char iana[48] = {};
    char country[3] = {};
    int32_t offsetSec = 0;
};

inline bool validIana(const char* s) {
    if (!s) return false;
    const size_t n = strlen(s);
    if (n == 0 || n > 40) return false;
    for (size_t i = 0; i < n; i++) {
        const char c = s[i];
        const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                        c == '_' || c == '/' || c == '+' || c == '-';
        if (!ok) return false;
    }
    return true;
}

inline bool validCountry(const char* s) {
    return s && s[0] >= 'A' && s[0] <= 'Z' && s[1] >= 'A' && s[1] <= 'Z' && s[2] == '\0';
}

// Parse the ip-api.com answer for fields=status,lat,lon,city,timezone,countryCode,offset.
// Returns false and leaves `out` untouched on anything that is not a well-formed success.
inline bool parseIpApi(const char* json, size_t len, IpGeo& out) {
    if (!json || len == 0) return false;
    JsonDocument filter;
    filter["status"] = true;
    filter["lat"] = true;
    filter["lon"] = true;
    filter["city"] = true;
    filter["timezone"] = true;
    filter["countryCode"] = true;
    filter["offset"] = true;
    JsonDocument doc;
    const DeserializationError err = deserializeJson(doc, json, len, DeserializationOption::Filter(filter));
    if (err) return false;
    if (!doc.is<JsonObject>()) return false;

    const char* status = doc["status"] | "";
    if (strcmp(status, "success") != 0) return false;
    if (!doc["lat"].is<float>() || !doc["lon"].is<float>() || !doc["offset"].is<int32_t>()) return false;
    const float lat = doc["lat"].as<float>();
    const float lon = doc["lon"].as<float>();
    if (!(lat >= -90.0f && lat <= 90.0f) || !(lon >= -180.0f && lon <= 180.0f)) return false;
    const int32_t offset = doc["offset"].as<int32_t>();
    if (offset < -MAX_OFFSET_SEC || offset > MAX_OFFSET_SEC) return false;
    const char* tz = doc["timezone"] | "";
    if (!validIana(tz)) return false;
    const char* cc = doc["countryCode"] | "";
    if (!validCountry(cc)) return false;
    const char* city = doc["city"] | "";

    IpGeo r;
    r.ok = true;
    r.lat = lat;
    r.lon = lon;
    r.offsetSec = offset;
    strncpy(r.iana, tz, sizeof(r.iana) - 1);
    r.country[0] = cc[0];
    r.country[1] = cc[1];
    size_t j = 0;
    for (size_t i = 0; city[i] && j < sizeof(r.city) - 1; i++) {
        const unsigned char c = (unsigned char)city[i];
        if (c >= 0x20 && c != 0x7f) r.city[j++] = (char)c;  // drop control characters
    }
    out = r;
    return true;
}

// POSIX TZ string for an IANA name from the generated table, or nullptr.
inline const char* posixForIana(const char* iana) {
    if (!iana) return nullptr;
    unsigned lo = 0, hi = TZ_TABLE_COUNT;
    while (lo < hi) {
        const unsigned mid = (lo + hi) / 2;
        const int c = strcmp(iana, TZ_TABLE[mid].iana);
        if (c == 0) return TZ_POSIX[TZ_TABLE[mid].posix];
        if (c < 0) hi = mid; else lo = mid + 1;
    }
    return nullptr;
}

// Fixed-offset POSIX string, e.g. 19800 -> "<+0530>-5:30" (POSIX sign is inverted).
inline void posixFromOffset(int32_t offsetSec, char* buf, size_t n) {
    if (!buf || n == 0) return;
    const bool neg = offsetSec < 0;
    const int32_t a = neg ? -offsetSec : offsetSec;
    const int hh = (int)(a / 3600), mm = (int)((a % 3600) / 60);
    char name[12];
    snprintf(name, sizeof(name), "<%c%02d%02d>", neg ? '-' : '+', hh, mm);
    const char* sign = neg ? "" : "-";
    if (a == 0) sign = "";
    if (mm) snprintf(buf, n, "%s%s%d:%02d", name, sign, hh, mm);
    else snprintf(buf, n, "%s%s%d", name, sign, hh);
}

// Table hit, else the offset fallback. False when neither is usable (caller keeps what it has).
inline bool resolvePosix(const char* iana, int32_t offsetSec, char* buf, size_t n) {
    if (!buf || n == 0) return false;
    const char* p = posixForIana(iana);
    if (p) {
        if (strlen(p) >= n) return false;
        strcpy(buf, p);
        return true;
    }
    if (offsetSec < -MAX_OFFSET_SEC || offsetSec > MAX_OFFSET_SEC) return false;
    if (n < 16) return false;
    posixFromOffset(offsetSec, buf, n);
    return true;
}

inline bool inList(const char* cc, const char* const* list, size_t count) {
    if (!validCountry(cc)) return false;
    for (size_t i = 0; i < count; i++)
        if (cc[0] == list[i][0] && cc[1] == list[i][1]) return true;
    return false;
}

inline bool isImperialCountry(const char* cc) {
    static const char* const L[] = {"US", "PR", "GU", "VI", "AS", "MP", "LR", "BS", "BZ", "KY", "PW", "FM", "MH"};
    return inList(cc, L, sizeof(L) / sizeof(L[0]));
}

inline bool default12hCountry(const char* cc) {
    static const char* const L[] = {"US", "PR", "GU", "VI", "AS", "MP", "CA", "AU", "NZ", "IN", "PH", "EG", "SA"};
    return inList(cc, L, sizeof(L) / sizeof(L[0]));
}

// key = "iana|CC"
inline void makeKey(const char* iana, const char* cc, char* buf, size_t n) {
    if (!buf || n == 0) return;
    snprintf(buf, n, "%s|%s", iana ? iana : "", cc ? cc : "");
}

enum class Verdict { Apply, Confirm, Hold };

// Same-answer-twice rule. `ageSec` is the time since the cache was last confirmed;
// 0 means unknown (clock not set) and never counts as stale.
inline Verdict decide(bool have, const char* cachedKey, const char* pendingKey, const char* resultKey,
                      uint32_t ageSec) {
    if (!have) return Verdict::Apply;
    if (cachedKey && resultKey && strcmp(cachedKey, resultKey) == 0) return Verdict::Hold;
    if (pendingKey && resultKey && pendingKey[0] && strcmp(pendingKey, resultKey) == 0) return Verdict::Apply;
    if (ageSec > STALE_SEC) return Verdict::Apply;
    return Verdict::Confirm;
}

// mode: 0 Automatic, 1 Imperial, 2 Metric. No cache yet resolves to metric.
inline bool unitsEffective(int mode, bool haveCache, bool autoImperial) {
    if (mode == 1) return true;
    if (mode == 2) return false;
    return haveCache && autoImperial;
}

// Wrap-safe scheduling helpers.
inline bool due(uint32_t now, uint32_t at) { return sonos_sync::due(now, at); }

inline uint32_t retryDelayMs(uint8_t failures) {
    uint32_t d = RETRY_MIN_MS;
    for (uint8_t i = 1; i < failures && d < RETRY_MAX_MS; i++) d *= 2;
    return d > RETRY_MAX_MS ? RETRY_MAX_MS : d;
}

}  // namespace geo

#endif  // GEO_LOCALE_LOGIC_H
