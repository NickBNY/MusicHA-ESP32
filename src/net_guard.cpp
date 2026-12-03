/**
 * Bounded HTTP body read. The why is in include/net_guard.h.
 */
#include "net_guard.h"
#include "net_supervisor_logic.h"

String netBodyBounded(HTTPClient& http, uint32_t budgetMs, uint32_t stallMs, size_t maxBytes) {
    const int len = http.getSize();
    // Unknown length (chunked): no rule exists here for it, keep the library
    // behaviour. The supervisor's stuck-holder rung covers this residual case.
    if (len < 0) return http.getString();
    if (len == 0) return String();
    if ((size_t)len > maxBytes) return String();

    String body;
    if (!body.reserve((unsigned int)len + 1)) return String();

    WiFiClient* stream = http.getStreamPtr();
    if (!stream) return String();

    uint8_t buf[512];
    int remaining = len;
    const uint32_t t0 = millis();
    uint32_t lastRx = t0;
    while (remaining > 0) {
        const uint32_t now = millis();
        if (netsup::overBudget(now, t0, budgetMs) || netsup::stalled(now, lastRx, stallMs)) {
            return String();
        }
        const int avail = stream->available();
        if (avail <= 0) {
            if (!stream->connected()) return String();   // peer closed short of the length
            vTaskDelay(1);
            continue;
        }
        int want = avail < (int)sizeof(buf) ? avail : (int)sizeof(buf);
        if (want > remaining) want = remaining;
        const int got = stream->readBytes(buf, want);
        if (got <= 0) {
            vTaskDelay(1);
            continue;
        }
        body.concat((const char*)buf, (unsigned int)got);
        remaining -= got;
        lastRx = millis();
    }
    return body;
}
