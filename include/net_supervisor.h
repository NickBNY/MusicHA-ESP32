#pragma once
/**
 * Connectivity supervisor. Watches the signs that the panel has lost its
 * network or its speaker (no Wi-Fi, a router that does not answer, a speaker
 * that stopped replying, a stalled polling or art task, a network_mutex nobody
 * releases) and walks a ladder of repairs, gentlest first, ending in a restart.
 * The decisions are in include/net_supervisor_logic.h (host-tested in
 * test/test_net_supervisor); this module reads the world and carries them out.
 *
 * Call netSupervisorBegin() once in setup() after sonos.begin(), and
 * netSupervisorTick() from mainAppTask right after sonosSyncTick(). The tick
 * does no network I/O and no LVGL call.
 */
#include <stdint.h>
void netSupervisorBegin();
void netSupervisorTick();
// "Network: OK", "Network: Wi-Fi reconnecting", "Network: Speaker not answering",
// "Network: Restarted by supervisor", "Network: Restart limit reached".
const char* netSupervisorStatus();
// True while the supervisor's latest cause is "speaker not answering". Read-only,
// a single word, safe from any task.
bool netSupervisorSpeakerSilent();
// Repairs run since boot (restarts included).
uint32_t netSupervisorActions();
// Restarts this supervisor made inside the current 6 h loop-guard window.
uint32_t netSupervisorRestarts();
// "none", "clear latches", "wifi reconnect", "wifi cycle", "resolve speakers",
// "restart sonos tasks" or "reboot".
const char* netSupervisorLastAction();
// Seconds left before a "Wi-Fi did not connect" restart, 0 when none is pending.
// mainAppTask shows "Wi-Fi not connected, restarting in N s" while this is above 0.
uint32_t netSupervisorWifiRestartSecs();
// A manual Wi-Fi reconnect started or ended: the next tick ends the current
// unhealthy spell, puts the Wi-Fi rungs on their cool-down and restarts the
// "Wi-Fi did not connect" grace, so the ladder does not fight the user. Any task.
void netSupervisorNoteManualReconnect();
