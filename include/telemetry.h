#pragma once
/**
 * Counters behind the DEBUG_DMA_TELEMETRY minute report (logHeapStatus in main.cpp).
 *
 * Everything here exists only when DEBUG_DMA_TELEMETRY is 1. With the flag at 0 this
 * header declares nothing, display_flush and sendSOAP contain no counter code, and the
 * firmware is the same as before the counters were written.
 *
 * Writers run on several tasks (display flush on the LVGL task, SOAP on the network,
 * poll and UI tasks), so every counter is a relaxed atomic. The report runs on
 * mainAppTask once per HEAP_LOG_INTERVAL_MS, reads and clears each counter, and keeps
 * the last per-minute figures for the Home Assistant debug entities.
 */
#include "config.h"

#if DEBUG_DMA_TELEMETRY
#include <atomic>
#include <cstdint>
#include <cstring>

namespace telemetry {

inline std::atomic<uint32_t> flushes{0};   // display_flush calls since the last report

// Fixed table of SOAP action names. A name is claimed once, written in full, then
// published through `ready`, so a reader on another task never compares a half-written
// name. Two tasks racing to claim the same new action can end up with two slots of the
// same name; the report then prints two lines for it, which is harmless.
constexpr int    kMaxActions   = 16;
constexpr size_t kActionNameMax = 24;
inline std::atomic<uint32_t> soapCount[kMaxActions];
inline std::atomic<bool>     soapReady[kMaxActions];
inline char                  soapName[kMaxActions][kActionNameMax];
inline std::atomic<int>      soapUsed{0};
inline std::atomic<uint32_t> soapOverflow{0};   // actions beyond the 16th slot

inline void noteFlush() { flushes.fetch_add(1, std::memory_order_relaxed); }

inline void noteSoap(const char* action) {
    if (!action) return;
    const int used = soapUsed.load(std::memory_order_acquire);
    const int scan = used < kMaxActions ? used : kMaxActions;
    for (int i = 0; i < scan; i++) {
        if (soapReady[i].load(std::memory_order_acquire) &&
            std::strncmp(soapName[i], action, kActionNameMax - 1) == 0) {
            soapCount[i].fetch_add(1, std::memory_order_relaxed);
            return;
        }
    }
    const int slot = soapUsed.fetch_add(1, std::memory_order_acq_rel);
    if (slot >= kMaxActions) {
        soapOverflow.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    std::strncpy(soapName[slot], action, kActionNameMax - 1);
    soapName[slot][kActionNameMax - 1] = '\0';
    soapCount[slot].store(1, std::memory_order_relaxed);
    soapReady[slot].store(true, std::memory_order_release);
}

// Totals from the most recent report, for the Home Assistant entities. Written by
// mainAppTask only (the report), read by mainAppTask only (haTick), so plain ints do.
inline uint32_t lastFlushesPerMin = 0;
inline uint32_t lastSoapPerMin    = 0;

}  // namespace telemetry
#endif
