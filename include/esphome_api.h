#pragma once
/**
 * Home Assistant (ESPHome native API) support: firmware-side interface.
 *
 * Off by default. With the feature off, haTick() reads one flag and returns:
 * no task, no socket, no allocation. See the design note for the radio and
 * DMA safety rules; the protocol itself lives in the framework-free headers
 * esphome_session.h, esphome_entities.h and esphome_mdns.h.
 *
 * Declarations only. Do not add heavy includes here.
 */
#include <stddef.h>
#include <stdint.h>

#include "ha_control_logic.h"

namespace esphome { struct HaSnapshot; }

// From mainAppTask, every loop. Cheap when the feature is off.
void haTick();

// Settings > General > Home Assistant. Both persist to NVS, so call them from
// mainAppTask (the LVGL callbacks already run there).
void haSetEnabled(bool on);
void haSetDebug(bool on);
bool haIsEnabled();
bool haIsDebug();

// Control (commands from Home Assistant). Encrypted sessions only; both switches
// persist to NVS and are called from mainAppTask. haSetControl(true) needs
// Enable on and creates the key when there is none; false means it could not
// (Enable off, or no key could be made: haKeyError()).
bool haSetControl(bool on);
bool haIsControl();
void haSetRestartAllowed(bool on);
bool haIsRestartAllowed();
bool haKeyError();
// New key; the client is closed and Home Assistant needs the new one.
bool haRegenerateKey();
// Base64 of the key into out[45]. For the Settings card only: never log it.
bool haKeyBase64(char out[45]);

// "Off", "Waiting for Wi-Fi", "Waiting for memory", "Out of memory",
// "Port error", "Listening", "Connected" or "Paused".
void haStatus(char* buf, size_t n);

// "192.168.x.y:6053 (sonosesp-<mac6>)", or "Not connected" without Wi-Fi.
void haAddress(char* buf, size_t n);

// Called by the art task next to its DMA abort counter.
void haNoteArtDmaAbort();

// ---- Internal: shared by src/esphome_api.cpp and src/esphome_snapshot.cpp ----

// esphome_snapshot.cpp (mainAppTask side)
void haSnapshotEnable(bool on);                         // starts or stops edge counting
void haSnapshotTick(bool subscribed, bool debug);       // once per haTick()

// esphome_api.cpp
bool haClientSubscribed();
uint32_t haTaskStackFree();     // DEBUG_DMA_TELEMETRY only: min free stack bytes, 0 if not running
bool haPublishSnapshot(const esphome::HaSnapshot& s);   // zero-wait hand-over
uint32_t haShedEvents();
uint32_t haTxDeferrals();

// ---- Internal: control bridge (src/ha_control.cpp and src/esphome_api.cpp) ----

// ha_control.cpp
void haControlLoad();                    // NVS flags and key, once, mainAppTask
bool haControlAllowed();                 // Enable on and control on (live setting)
uint32_t haKeyEpoch();                   // changes when the key or the control setting changes
bool haKeyCopy(uint8_t out[32]);         // HA task: the key for one handshake. Never log it.
void haEntropy(uint8_t out[32]);         // HA task: ephemeral key material
bool haFastWindowOpen();                 // a command was accepted in the last HA_FAST_WINDOW_MS
uint32_t haOptionsHash(const ha_ctl::OptionList* three);
ha_ctl::Drop haControlPush(const ha_ctl::Cmd& c, const char* text, size_t len);   // HA task
void haControlTick();                    // mainAppTask, from haTick()
void haControlFillSnapshot(esphome::HaSnapshot& s, bool debug);   // mainAppTask

// esphome_api.cpp: the ring and the option lists live in the task's block
bool haRingPush(const ha_ctl::Cmd& c, const char* text, size_t len, ha_ctl::Drop* why);
bool haRingPop(ha_ctl::Cmd* c, char* text, size_t cap);
void haRingNoteDrop(uint8_t reason);
void haRingStats(uint32_t* total, uint8_t* last);
bool haPublishOptions(const ha_ctl::OptionList* three);   // zero-wait, three lists
