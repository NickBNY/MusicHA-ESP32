#pragma once
/**
 * UPnP (GENA) event subscriptions to Sonos speakers: firmware-side interface.
 *
 * Off by default. With the feature off nothing here creates a task, a socket, a
 * subscription or an allocation; sonosEventsResync() and sonosEventsHealthy()
 * read one flag. The logic is in include/sonos_events_logic.h (host tested) and
 * the implementation in src/sonos_events.cpp.
 *
 * Declarations only. Do not add heavy includes here.
 */
#include <stdint.h>
enum SonosEventsState : uint8_t {
    SEV_OFF = 0,     // not enabled, or no task
    SEV_WAIT_WIFI,   // Wi-Fi down or not yet stable
    SEV_WAIT_MEM,    // DMA below the start gate; retries every minute
    SEV_PORT_ERROR,  // bind or listen failed; retries after a minute
    SEV_LISTENING,   // listening, subscriptions being kept
    SEV_PAUSED,      // too many subscribe failures; polling only for 5 minutes
    SEV_SHED         // low DMA with a quiet radio; closed for a minute
};
enum SonosEventsResync : uint8_t { SEV_RESYNC_SELECT = 0, SEV_RESYNC_TOPOLOGY, SEV_RESYNC_OTHER };
// Creates the task if it is not running. Safe to call repeatedly. False when the
// PSRAM allocation or task creation failed (state SEV_OFF; polling continues).
bool sonosEventsStart();
// Asks the task to exit. waitMs 0 returns at once; otherwise waits up to waitMs
// for it to be gone and, when `force` is set, deletes it if it is still alive.
// True when no task is running afterwards.
bool sonosEventsStop(uint32_t waitMs, bool force);
// The selected group or the speaker addresses changed: recompute the wanted
// subscriptions now. No-op when no task is running.
void sonosEventsResync(SonosEventsResync reason);
SonosEventsState sonosEventsState();
// "Off", "Waiting for Wi-Fi", ...
const char* sonosEventsStateText(SonosEventsState s);
// Every wanted subscription is active and unexpired. The volume poll slows down
// while this holds.
bool sonosEventsHealthy();
uint32_t sonosEventsStackFree();   // DEBUG_DMA_TELEMETRY only: min free stack bytes, 0 if not running
