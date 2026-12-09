/**
 * Sonos Controller - Optimized for ESP32-P4
 * Uses HTTPClient for better connection handling
 */

#include "sonos_controller.h"
#include "sonos_events_config.h"
#include "sonos_sync.h"
#include "battery.h"
#include "sleep_timer.h"      // format/parse under host test (test/test_sleep_timer)
#include "sonos_topology.h"   // parser under host test (test/test_topology)
#include "config.h"
#include "ui_network_guard.h"
#include "net_guard.h"
#include "poll_policy.h"     // idle back-off decision under host test (test/test_poll_policy)
#include "ui_idle.h"
#include "net_supervisor.h"
#include "telemetry.h"
#include <HTTPClient.h>
#include <atomic>
#include <esp_task_wdt.h>   // waitForQueueToFill() feeds the UI task watchdog
#include "lvgl.h"
#include "ui_common.h"
#include "lyrics.h"
#include <new>  // placement new for PSRAM device array
#include "esp_memory_utils.h"  // esp_ptr_external_ram()
// Note: #include <lwip/sockets.h> removed — SO_LINGER (CONFIG_LWIP_SO_LINGER) is NOT
// compiled into the pioarduino pre-built ESP-IDF framework. sdkconfig.defaults has no
// effect on pre-compiled libs. lwip_setsockopt(fd, SO_LINGER) always returns -1.
// TCP teardowns use FIN → TIME_WAIT (120s, CONFIG_LWIP_TCP_MSL=60000ms, also fixed).
// The 16-slot PCB pool (CONFIG_LWIP_MAX_SOCKETS=16) is managed by tcp_kill_timewait()
// which auto-recycles oldest TIME_WAIT slot when pool is exhausted — no crash.

// Command debounce tracking
static uint32_t lastCommandTime = 0;

// Serialises playURI/playContainer/playPlaylist. FavPlay/SrcPlay (favorites.cpp)
// and BrowsePlay (ui_settings_screens.cpp) each have their own single-flight
// flag, so two of them can run at once and interleave two queue rebuilds
// (clear, add, set transport) on the same speaker. Created in begin().
static SemaphoreHandle_t s_play_lock = NULL;
// Serialises startTasks(): the deferred discovery task (main.cpp), the speaker
// pickers on mainAppTask (ui_devices_screen.cpp, ui_amber_overlays.cpp) and
// resumeTasks() after a failed OTA can all reach it, and two callers could see
// the same NULL handle and create a second task on the same static TCB.
// Created in begin().
static SemaphoreHandle_t s_task_lock = NULL;

// Holds s_play_lock for the life of a play call. 45 s covers one full rebuild
// (pre-switch retries, clear, add retries, SONOS_ENQUEUE_SETTLE_MS wait, set
// retries). If begin() has not run the lock is null and the call proceeds
// unlocked, as before.
struct PlayLockGuard {
    bool ok = true;
    bool held = false;
    explicit PlayLockGuard(const char* tag) {
        if (!s_play_lock) return;
        if (xSemaphoreTake(s_play_lock, pdMS_TO_TICKS(45000)) == pdTRUE) {
            held = true;
        } else {
            Serial.printf("[%s] Another play request is still running - giving up\n", tag);
            ok = false;
        }
    }
    ~PlayLockGuard() { if (held) xSemaphoreGive(s_play_lock); }
    PlayLockGuard(const PlayLockGuard&) = delete;
    PlayLockGuard& operator=(const PlayLockGuard&) = delete;
};

// Encode string for XML/SOAP transport
static void encodeXML(String& s) {
    s.replace("&", "&amp;");
    s.replace("<", "&lt;");
    s.replace(">", "&gt;");
    s.replace("\"", "&quot;");
}

SonosController::SonosController() {
    // Keep constructor minimal - global objects are constructed before setup(),
    // before PSRAM is guaranteed initialized. Allocation happens in begin().
    devices = nullptr;
    deviceCount = 0;
    currentDeviceIndex = -1;
    deviceMutex = NULL;
    commandQueue = NULL;
    uiUpdateQueue = NULL;
    networkTaskHandle = NULL;
    pollingTaskHandle = NULL;
    networkTaskStack  = nullptr;
    pollingTaskStack  = nullptr;
}

SonosController::~SonosController() {
    if (networkTaskHandle) vTaskDelete(networkTaskHandle);
    if (pollingTaskHandle) vTaskDelete(pollingTaskHandle);
    if (deviceMutex) vSemaphoreDelete(deviceMutex);
    if (commandQueue) vQueueDelete(commandQueue);
    if (uiUpdateQueue) vQueueDelete(uiUpdateQueue);

    // Explicitly call destructors (frees String heap allocations) then free PSRAM block
    if (devices) {
        for (int i = 0; i < MAX_SONOS_DEVICES; i++) {
            devices[i].~SonosDevice();
        }
        heap_caps_free(devices);
        devices = nullptr;
    }
}

void SonosController::begin() {
    // Allocate devices array in PSRAM here (not in constructor) - PSRAM is
    // guaranteed initialized by the time begin() is called from setup().
    // Keeps ~112KB out of DMA-capable SRAM, preventing SDIO RX buffer exhaustion.
    devices = (SonosDevice*)heap_caps_malloc(
        MAX_SONOS_DEVICES * sizeof(SonosDevice), MALLOC_CAP_SPIRAM);
    if (!devices) {
        // Fallback: DRAM (should never happen with 32MB PSRAM)
        Serial.println("[SONOS] WARNING: PSRAM unavailable, falling back to DRAM for devices");
        devices = (SonosDevice*)heap_caps_malloc(
            MAX_SONOS_DEVICES * sizeof(SonosDevice), MALLOC_CAP_8BIT);
    }
    if (devices) {
        // Placement new: runs constructors on all String members (initialises to empty)
        for (int i = 0; i < MAX_SONOS_DEVICES; i++) {
            new (&devices[i]) SonosDevice();
        }
        Serial.printf("[SONOS] Devices array: %u bytes in %s\n",
            (unsigned)(MAX_SONOS_DEVICES * sizeof(SonosDevice)),
            esp_ptr_external_ram(devices) ? "PSRAM" : "DRAM");
    } else {
        Serial.println("[SONOS] FATAL: Could not allocate devices array - discovery disabled");
    }

    deviceMutex = xSemaphoreCreateMutex();
    volMutex = xSemaphoreCreateMutex();
    volPumpLock = xSemaphoreCreateMutex();
    if (!s_play_lock) s_play_lock = xSemaphoreCreateMutex();
    if (!s_task_lock) s_task_lock = xSemaphoreCreateMutex();
    commandQueue = xQueueCreate(SONOS_CMD_QUEUE_SIZE, sizeof(CommandRequest_t));
    uiUpdateQueue = xQueueCreate(SONOS_UI_QUEUE_SIZE, sizeof(UIUpdate_t));
    prefs.begin("sonos", false);
    // Cached here, on the caller's task: the events task never reads NVS.
    eventsOn = prefs.getBool(SONOS_EVT_NVS_KEY, SONOS_EVENTS_DEFAULT_ON != 0);
    Serial.printf("[SONOS] SonosController initialized (events %s)\n", eventsOn ? "on" : "off");
}

void SonosController::startTasks() {
    // Bounded: callers run on mainAppTask, which must not wait forever. A failed
    // take means tasksRunning() stays false and the deferred/sync paths retry.
    if (s_task_lock && xSemaphoreTake(s_task_lock, pdMS_TO_TICKS(5000)) != pdTRUE) {
        Serial.println("[SONOS] startTasks: task lock busy for 5 s - not starting now");
        return;
    }
    if (networkTaskHandle == NULL) {
        if (!networkTaskStack)
            networkTaskStack = (StackType_t*)heap_caps_malloc(SONOS_NET_TASK_STACK, MALLOC_CAP_SPIRAM);
        if (networkTaskStack) {
            networkTaskHandle = xTaskCreateStaticPinnedToCore(
                networkTaskFunction, "SonosNet", SONOS_NET_TASK_STACK / sizeof(StackType_t),
                this, SONOS_NET_TASK_PRIORITY, networkTaskStack, &networkTaskTCB, 1);
        } else {
            Serial.println("[SONOS] Net PSRAM stack alloc failed — using internal SRAM");
            xTaskCreatePinnedToCore(networkTaskFunction, "SonosNet", SONOS_NET_TASK_STACK,
                                    this, SONOS_NET_TASK_PRIORITY, &networkTaskHandle, 1);
        }
    }
    if (pollingTaskHandle == NULL) {
        if (!pollingTaskStack)
            pollingTaskStack = (StackType_t*)heap_caps_malloc(SONOS_POLL_TASK_STACK, MALLOC_CAP_SPIRAM);
        if (pollingTaskStack) {
            pollingTaskHandle = xTaskCreateStaticPinnedToCore(
                pollingTaskFunction, "SonosPoll", SONOS_POLL_TASK_STACK / sizeof(StackType_t),
                this, SONOS_POLL_TASK_PRIORITY, pollingTaskStack, &pollingTaskTCB, 1);
        } else {
            Serial.println("[SONOS] Poll PSRAM stack alloc failed — using internal SRAM");
            xTaskCreatePinnedToCore(pollingTaskFunction, "SonosPoll", SONOS_POLL_TASK_STACK,
                                    this, SONOS_POLL_TASK_PRIORITY, &pollingTaskHandle, 1);
        }
    }
    if (s_task_lock) xSemaphoreGive(s_task_lock);
    if (eventsOn) sonosEventsStart();   // no-op when already running; polling is the fallback
    Serial.println("[SONOS] Background tasks started");
}

// ============================================================================
// Discovery - Implemented in sonos_discovery.cpp
// ============================================================================

SonosDevice* SonosController::getDevice(int index) {
    if (index >= 0 && index < deviceCount) return &devices[index];
    return nullptr;
}

SonosDevice* SonosController::getCurrentDevice() {
    // Use local copy to prevent TOCTOU (time-of-check-time-of-use) race
    // Reading int is atomic on 32-bit systems, so no mutex needed for performance
    int index = currentDeviceIndex;
    if (index >= 0 && index < deviceCount) {
        return &devices[index];
    }
    return nullptr;
}

void SonosController::selectDevice(int index) {
    if (index >= 0 && index < deviceCount) {
        currentDeviceIndex = index;
        devices[index].connected = true;
        selectedSinceMs = millis() | 1;   // a room not polled yet is not "silent" (link-down reference)
        transportTargetIdx = index;       // the polling task refines this to the coordinator
        sleepPollNow = true;   // the sleep timer reading was for the old room (issue #173)
        pollNudge();           // the cadence state described the old room: read transport now
        // The group target belonged to the old selection. Drop it and read the new
        // room's volumes at the next pump pass.
        if (volTargetLocked()) {
            volTargets[VOL_GROUP_TARGET] = sonos_vol::Target();
            volReadArmed[VOL_GROUP_TARGET] = false;
            volTargetUnlock();
        }
        volRefreshAtMs = 0;
        volRefreshRequested = true;
        sonosEventsResync(SEV_RESYNC_SELECT);   // the wanted subscriptions follow the selected group
        Serial.printf("[SONOS] Selected: %s\n", devices[index].ip.toString().c_str());

        // Cache the selected device for fast boot next time
        cacheSelectedDevice();
    }
}

// ============================================================================
// Link bookkeeping (sonos_link_logic.h)
// ============================================================================
static struct {
    std::atomic<uint32_t> losses{0}, reconnects{0}, probes{0}, probe_fails{0}, resolves{0}, ignored{0};
} g_link_stats;
SonosLinkStats sonosLinkStats() {
    return { g_link_stats.losses.load(), g_link_stats.reconnects.load(), g_link_stats.probes.load(),
             g_link_stats.probe_fails.load(), g_link_stats.resolves.load(), g_link_stats.ignored.load() };
}
static uint32_t linkAgeMs(const sonos_link::Monitor& m, uint32_t now) {
    if (m.firstFailMs) return (uint32_t)(now - m.firstFailMs);
    if (m.lastContactMs) return (uint32_t)(now - m.lastContactMs);
    return 0;
}
uint8_t sonosLinkState() {
    const SonosDevice* dev = sonos.transportTarget();
    return dev ? (uint8_t)dev->link.state() : (uint8_t)sonos_link::OK;
}
uint32_t sonosLinkAgeS() {
    const SonosDevice* dev = sonos.transportTarget();
    return dev ? linkAgeMs(dev->link, millis()) / 1000u : 0;
}
void sonosLinkSummary(char* buf, size_t n) {
    const SonosDevice* dev = sonos.transportTarget();
    if (!dev) { if (buf && n) buf[0] = 0; return; }
    sonos_link::describe(dev->link.state(), linkAgeMs(dev->link, millis()), buf, n);
}
static const char* linkStateName(sonos_link::State s) {
    switch (s) {
        case sonos_link::OK:           return "OK";
        case sonos_link::SLOW:         return "SLOW";
        case sonos_link::RECONNECTING: return "RECONNECTING";
        default:                       return "LOST";
    }
}
// Called after every Monitor update: counts ignored failures, flips `connected` only on LOST,
// and prints one [LINK] line per state change.
static void linkNoteChange(SonosDevice* dev, sonos_link::State before, uint32_t ignoredBefore,
                           uint32_t now, int code) {
    const uint32_t ig = dev->link.ignored - ignoredBefore;
    if (ig) g_link_stats.ignored.fetch_add(ig);
    const sonos_link::State after = dev->link.state();
    if (after == before) return;
    if (after == sonos_link::LOST) {
        g_link_stats.losses.fetch_add(1);
        if (dev->connected) Serial.println("[SONOS] Device disconnected (link lost)");
        dev->connected = false;
    }
    const char* probe = dev->link.probeFailedSinceFirstFail ? "fail" : (dev->link.lastProbeMs ? "ok" : "none");
    Serial.printf("[LINK] %s %s->%s fails=%u span=%u code=%d probe=%s ignored=%u\n",
                  dev->ip.toString().c_str(), linkStateName(before), linkStateName(after),
                  (unsigned)dev->link.streak, (unsigned)dev->link.spanMs(now), code, probe,
                  (unsigned)dev->link.ignored);
}
// ============================================================================
// SOAP Request - Faster timeout
// ============================================================================
String SonosController::sendSOAP(const char* service, const char* action, const char* args) {
    return sendSOAP(getCurrentDevice(), service, action, args);
}

// H-7: explicit-target overload. Group ops (joinGroup/leaveGroup/updateGroupInfo) call
// this to address a specific speaker WITHOUT mutating the shared currentDeviceIndex —
// the polling task reads that index concurrently, so a transient swap made it fire SOAPs
// at the wrong speaker. dev->ip and the dev->errorCount/connected bookkeeping below all
// correctly apply to whichever device is targeted.
String SonosController::sendSOAP(SonosDevice* dev, const char* service, const char* action,
                                 const char* args, int* out_code, uint32_t mutexTimeoutMs) {
    if (!dev) return "";
#if DEBUG_DMA_TELEMETRY
    telemetry::noteSoap(action);
#endif

    // Validate args size to prevent buffer overflow. The envelope wrapper below is
    // ~285 bytes including the service and action names, so the limit is sized to
    // leave comfortable room inside body[].
    //
    // This was 1600 against a 2048-byte body, which was fine only because the
    // callers with large payloads truncated their own args into a 1024-byte
    // buffer first — they were sending malformed XML and Sonos rejected it. Once
    // playURI() and playContainer() were fixed to build complete args, real
    // payloads turned out to reach ~1900 bytes: a music-service favourite carries
    // its full DIDL, and a local file carries a long NAS path. Both were then
    // refused here instead (issue #125).
    size_t args_len = strlen(args);
    if (args_len > SOAP_MAX_ARGS) {
        Serial.printf("[SONOS] ERROR: SOAP args too large for %s.%s (%u bytes, max %u)\n",
                      service, action, (unsigned)args_len, (unsigned)SOAP_MAX_ARGS);
        return "";
    }

    // Background gate: the polling task honours the per-speaker back-off, so a speaker that
    // is not answering is asked 1, 2, 4 ... 30 s apart instead of every cycle. Nothing is sent
    // and no cooldown is taken; callers see SOAP_NOT_SENT and leave errorCount alone.
    if (pollingTaskHandle && xTaskGetCurrentTaskHandle() == pollingTaskHandle &&
        !dev->link.attemptAllowed(millis(), true)) {
        last_soap_http_code = SOAP_NOT_SENT;
        if (out_code) *out_code = SOAP_NOT_SENT;
        return "";
    }
    // PRE-WAIT: general 200ms cooldown only. SOAP is plain HTTP — it does NOT need the
    // HTTPS cooldown (SDIO_HTTPS_COOLDOWN_MS = 3s). That cooldown was preventing SOAPs
    // from firing for 3s after every lyrics fetch → SDIO DMA idled → pkt_rxbuff :928
    // overflow when the next art download started on a cold DMA.
    // mbedTLS DMA buffers from lyrics HTTPS are irrelevant to plain HTTP SOAP traffic.
    // TCP FIN-ACKs from a prior HTTPS session drain within the 200ms general cooldown.
    if (last_network_end_ms > 0) {
        unsigned long elapsed = millis() - last_network_end_ms;
        if (elapsed < SDIO_GENERAL_COOLDOWN_MS) {
            vTaskDelay(pdMS_TO_TICKS(SDIO_GENERAL_COOLDOWN_MS - elapsed));
        }
    }

    // Acquire network_mutex to serialize WiFi access
    if (!xSemaphoreTake(network_mutex, pdMS_TO_TICKS(mutexTimeoutMs ? mutexTimeoutMs : NETWORK_MUTEX_TIMEOUT_MS))) {
        // Say which of the two this is. A clock photo holding the radio is
        // expected and self-corrects on the next cycle; anything else is not.
        //
        // The polling task checks the suppression flags ONCE per cycle and then
        // issues two SOAPs (GetPositionInfo, then GetTransportInfo). clockBgTask
        // raises clock_photo_in_progress after its cooldown, which can land
        // between those two - so the second one waits out
        // NETWORK_MUTEX_TIMEOUT_MS and lands here. That is why a photo cycle
        // logs one or two of these and never more. Nothing is broken by it:
        // errorCount and connected are deliberately left alone below, so the
        // device is not marked down; one poll cycle is skipped and the next
        // runs 300ms later, while the clock is on screen anyway.
        //
        // Closing it properly means re-checking between the two SOAPs, which is
        // the polling hot path - its own change, not a drive-by here.
        if (clock_photo_in_progress) {
            Serial.println("[SOAP] Deferred - clock photo has the radio (expected)");
        } else {
            Serial.println("[SOAP] Failed to acquire network mutex - request failed");
        }
        // Nothing was sent, so say that rather than leaving the last call's code.
        last_soap_http_code = SOAP_NOT_SENT;
        if (out_code) *out_code = SOAP_NOT_SENT;
        return "";
    }

    // POST-MUTEX re-check: another task may have used the network while we waited.
    // General 200ms only — no HTTPS cooldown (see pre-wait comment above).
    {
        unsigned long elapsed = millis() - last_network_end_ms;
        if (last_network_end_ms > 0 && elapsed < SDIO_GENERAL_COOLDOWN_MS) {
            vTaskDelay(pdMS_TO_TICKS(SDIO_GENERAL_COOLDOWN_MS - elapsed));
        }
    }

    // ── Request construction — MUST stay inside the mutex ─────────────────────
    // These buffers are static to avoid ~2.9KB of stack on each of the three task
    // stacks that call sendSOAP(), which makes them SHARED state. sendSOAP() runs
    // concurrently on mainAppTask (browse/groups/play), pollingTask and networkTask,
    // so building them before the mutex allowed one task to overwrite another's body
    // during the cooldown/mutex wait — e.g. a user's Next command being POSTed with a
    // GetPositionInfo body under a Next SOAPAction (command silently lost). Everything
    // below reads these buffers, so it all belongs under the lock.
    static char url[256];
    static char body[SOAP_BODY_SIZE];  // envelope + args; see SOAP_MAX_ARGS
    static char soapAction[256];
    static char soapActionHeader[280];
    static char custom_endpoint[128];
    const char* endpoint;

    // Determine endpoint (no String allocation).
    //
    // EXACT comparison, deliberately not strstr(): "GroupRenderingControl" CONTAINS
    // "RenderingControl", so a substring test silently routed group calls to
    // /MediaRenderer/RenderingControl/Control — the per-speaker endpoint — and the
    // group action then failed for reasons that looked nothing like the cause.
    // Any new service added here must be matched exactly for the same reason.
    if (strcmp(service, "AVTransport") == 0) {
        endpoint = "/MediaRenderer/AVTransport/Control";
    } else if (strcmp(service, "RenderingControl") == 0) {
        endpoint = "/MediaRenderer/RenderingControl/Control";
    } else if (strcmp(service, "GroupRenderingControl") == 0) {
        endpoint = "/MediaRenderer/GroupRenderingControl/Control";
    } else if (strcmp(service, "ContentDirectory") == 0) {
        endpoint = "/MediaServer/ContentDirectory/Control";
    } else if (strcmp(service, "ZoneGroupTopology") == 0) {
        // NOT under /MediaRenderer — the topology service sits at the device root.
        endpoint = "/ZoneGroupTopology/Control";
    } else {
        // Fallback - build endpoint in buffer
        snprintf(custom_endpoint, sizeof(custom_endpoint), "/MediaRenderer/%s/Control", service);
        endpoint = custom_endpoint;
    }

    // Build URL without String concatenation
    snprintf(url, sizeof(url), "http://%s:1400%s", dev->ip.toString().c_str(), endpoint);

    // Build SOAP body without String concatenation
    snprintf(body, sizeof(body),
        "<?xml version=\"1.0\"?>"
        "<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
        "s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\">"
        "<s:Body><u:%s xmlns:u=\"urn:schemas-upnp-org:service:%s:1\">%s</u:%s>"
        "</s:Body></s:Envelope>",
        action, service, args, action);

    // Build SOAPAction header (quoted form built straight after)
    snprintf(soapAction, sizeof(soapAction), "urn:schemas-upnp-org:service:%s:1#%s", service, action);
    snprintf(soapActionHeader, sizeof(soapActionHeader), "\"%s\"", soapAction);

    // Fresh HTTPClient per request — Sonos's embedded HTTP server does not support
    // HTTP/1.1 keep-alive (persistent connections cause -1 / connection-refused errors).
    HTTPClient http;
    http.begin(url);
    http.setTimeout(2000);
    http.addHeader("Content-Type", "text/xml; charset=\"utf-8\"");
    // Tell Sonos to close the connection after the response. Sonos already does this
    // (no keep-alive per comment above), but making it explicit ensures the server
    // sends its FIN immediately after the response body → FIN-wait loop (below) reliably
    // detects CLOSE_WAIT → passive close → zero DMA cost per SOAP.
    http.addHeader("Connection", "close");
    http.addHeader("SOAPAction", soapActionHeader);

    int code = http.POST(body);
    // Recorded before anything can fail: every path below returns an empty String
    // for a failure, so this is the only thing that tells a caller a 500 apart
    // from a timeout we stopped waiting for (issue #169). Written under
    // network_mutex, read by the same task the moment sendSOAP() returns.
    last_soap_http_code = code;
    // The caller's own copy, written under the mutex. The shared member above is
    // fine for logging but is racy the moment we give the mutex back — see the
    // note on last_soap_http_code in the header.
    if (out_code) *out_code = code;
    String response = "";  // Keep String for return value (used by callers)
    // Link monitor (sonos_link_logic.h): any HTTP answer is contact, a lone transport
    // failure is only "slow", and `connected` drops only when the monitor says LOST
    // (3+ failures over 12+ s and a failed device_description probe).
    sonos_link::ResultCtx lctx;
    lctx.wifiUp = (WiFi.status() == WL_CONNECTED);
    lctx.radioBusyElsewhere = art_download_in_progress || clock_photo_in_progress || lyrics_fetching;
    const sonos_link::State lBefore = dev->link.state();
    const uint32_t lIgnored = dev->link.ignored;
    const uint32_t lNow = millis();
    if (code == 200) {
        response = netBodyBounded(http, NET_BODY_BUDGET_MS, NET_BODY_STALL_MS, NET_BODY_MAX_BYTES);
        if (dev == getCurrentDevice()) last_soap_ok_ms = millis() | 1;
        dev->lastOkMs = millis() | 1;
        dev->errorCount = 0;
        dev->connected = true;
        dev->link.onResult(lNow, code, lctx);
    } else if (code == 500) {
        // Sonos returns 500 during source transitions (e.g. radio switching)
        // This is transient - don't count as error.
        // Read and discard the 500 response body: this lets the server send its FIN
        // alongside/after the body → we reach CLOSE_WAIT → passive close → no TIME_WAIT.
        (void)netBodyBounded(http, NET_BODY_BUDGET_MS, NET_BODY_STALL_MS, NET_BODY_MAX_BYTES);
        if (dev == getCurrentDevice()) last_soap_ok_ms = millis() | 1;  // the speaker answered
        dev->lastOkMs = millis() | 1;
        dev->link.onResult(lNow, code, lctx);
        if (dev->link.recoveredPending) { dev->errorCount = 0; dev->connected = true; }
        last_transient_500_ms = millis();  // arm 3s storm gate in art task pre-wait (unthrottled)
        // Throttle logging to avoid spam (only log first 500 in a burst)
        static unsigned long last_500_log = 0;
        if (millis() - last_500_log > 2000) {  // 2s throttle
            Serial.printf("[SOAP] Transient 500 for %s.%s | adlp=%d heap=%u dma=%u\n",
                service, action,
                (int)art_download_in_progress,
                heap_caps_get_free_size(MALLOC_CAP_DEFAULT),
                heap_caps_get_free_size(MALLOC_CAP_DMA));
            last_500_log = millis();
        }
    } else {
        Serial.printf("[SOAP] HTTP error %d for %s.%s\n", code, service, action);
        dev->link.onResult(lNow, code, lctx);
        if (sonos_link::classify(code) == sonos_link::TRANSPORT_FAIL) {
            dev->lastFailMs = millis() | 1;   // evidence for the link-down rule (transport_link_logic.h)
            dev->errorCount++;
        } else if (code > 0 && dev->link.recoveredPending) {
            dev->connected = true;   // an HTTP answer after LOST: the speaker is back
        }
        // A positive code (403, 503, ...) is an answer: contact is stamped by the monitor and
        // errorCount is left alone. A local error (-8) says nothing about the speaker.
    }
    linkNoteChange(dev, lBefore, lIgnored, lNow, code);
    // Passive close: wait up to 100ms for server's FIN to arrive.
    // With Connection:close header, Sonos sends FIN immediately after response body.
    // stream->connected() = false once lwIP receives FIN → we're in CLOSE_WAIT.
    // http.end() from CLOSE_WAIT → LAST_ACK → CLOSED: server enters TIME_WAIT, not us.
    // Result: zero DMA cost per SOAP. 100ms (was 20ms) gives more margin for Sonos FINs.
    // Fallback: if no FIN in 100ms → active close (TIME_WAIT on our side, ~400B PCB DMA).
    // DMA savings: even 50% passive-close success at 1 SOAP/300ms = ~3KB DMA saved per 300ms.
    if (code == 200 || code == 500) {
        if (WiFiClient* s = http.getStreamPtr()) {
            for (int i = 0; i < 100 && s->connected(); i++)
                vTaskDelay(pdMS_TO_TICKS(1));
        }
    }

    // Measure DMA delta across http.end() to track per-SOAP PCB cost.
    // Passive close (FIN already received → CLOSE_WAIT): delta ≈ 0, no TIME_WAIT.
    // Active close fallback (no FIN in 5ms): delta ~6KB, TIME_WAIT on our side.
    size_t dma_pre_end = heap_caps_get_free_size(MALLOC_CAP_DMA);
    http.end();
    vTaskDelay(pdMS_TO_TICKS(1));  // allow lwIP to process RST/FIN synchronously
    size_t dma_post_end = heap_caps_get_free_size(MALLOC_CAP_DMA);

    // Per-SOAP DMA tracking: detects gradual DMA depletion from TIME_WAIT PCBs.
    // Logs: every SOAP when DMA < 50KB (danger zone), else every 50 SOAPs.
    {
        static size_t session_start_dma = 0;
        static int soap_count = 0;
        if (session_start_dma == 0) session_start_dma = dma_post_end;
        soap_count++;
        int delta_end  = (int)((long)dma_post_end  - (long)dma_pre_end);
        int delta_sess = (int)((long)dma_post_end  - (long)session_start_dma);
        if (dma_post_end < 50000 || delta_end < -2048 || soap_count % 10 == 0) {
            DMA_LOG("[SOAP/DMA] #%d: pre=%uKB post=%uKB delta=%+dB session=%+dKB\n",
                          soap_count,
                          (unsigned)dma_pre_end/1024, (unsigned)dma_post_end/1024,
                          delta_end, delta_sess/1024);
        }
    }

    // Update timestamp before releasing mutex (for SDIO cooldown tracking)
    last_network_end_ms = millis();

    // Release network mutex after HTTP operation completes
    xSemaphoreGive(network_mutex);

    return response;
}
// One GET of the device description (a different endpoint than SOAP). Same envelope as
// sendSOAP: cooldown before and after taking network_mutex, bounded body, passive-close
// wait, last_network_end_ms stamp. Result goes to dev->link.onProbe(). Polling task.
bool SonosController::probeSpeaker(SonosDevice* dev) {
    if (!dev) return false;
    if (last_network_end_ms > 0) {
        unsigned long elapsed = millis() - last_network_end_ms;
        if (elapsed < SDIO_GENERAL_COOLDOWN_MS) vTaskDelay(pdMS_TO_TICKS(SDIO_GENERAL_COOLDOWN_MS - elapsed));
    }
    if (!xSemaphoreTake(network_mutex, pdMS_TO_TICKS(NETWORK_MUTEX_TIMEOUT_MS))) return false;  // nothing sent
    {
        unsigned long elapsed = millis() - last_network_end_ms;
        if (last_network_end_ms > 0 && elapsed < SDIO_GENERAL_COOLDOWN_MS) {
            vTaskDelay(pdMS_TO_TICKS(SDIO_GENERAL_COOLDOWN_MS - elapsed));
        }
    }
    char url[64];
    snprintf(url, sizeof(url), "http://%s:1400/xml/device_description.xml", dev->ip.toString().c_str());
    HTTPClient http;
    http.begin(url);
    http.setTimeout(2500);
    http.addHeader("Connection", "close");
    const int code = http.GET();
    if (code > 0) {
        (void)netBodyBounded(http, NET_BODY_BUDGET_MS, NET_BODY_STALL_MS, NET_BODY_MAX_BYTES);
        if (WiFiClient* st = http.getStreamPtr()) {
            for (int i = 0; i < 100 && st->connected(); i++) vTaskDelay(pdMS_TO_TICKS(1));
        }
    }
    http.end();
    vTaskDelay(pdMS_TO_TICKS(1));
    last_network_end_ms = millis();
    xSemaphoreGive(network_mutex);
    const bool answered = code > 0;
    const sonos_link::State before = dev->link.state();
    const uint32_t ignoredBefore = dev->link.ignored;
    const uint32_t now = millis();
    dev->link.onProbe(now, answered);
    if (answered && before == sonos_link::LOST) { dev->errorCount = 0; dev->connected = true; }
    g_link_stats.probes.fetch_add(1);
    if (!answered) g_link_stats.probe_fails.fetch_add(1);
    Serial.printf("[LINK] probe %s code=%d\n", dev->ip.toString().c_str(), code);
    linkNoteChange(dev, before, ignoredBefore, now, code);
    return answered;
}

// ============================================================================
// Helpers
// ============================================================================
int SonosController::timeToSeconds(const String& time) {
    if (time.length() == 0) return 0;

    int h = 0, m = 0, s = 0;
    int c1 = time.indexOf(':');
    int c2 = (c1 > 0) ? time.indexOf(':', c1 + 1) : -1;

    if (c1 > 0 && c2 > c1) {
        // Format: H:MM:SS or HH:MM:SS
        h = constrain(time.substring(0, c1).toInt(), 0, 99);
        m = constrain(time.substring(c1 + 1, c2).toInt(), 0, 59);
        s = constrain(time.substring(c2 + 1).toInt(), 0, 59);
    } else if (c1 > 0) {
        // Format: M:SS or MM:SS
        m = constrain(time.substring(0, c1).toInt(), 0, 59);
        s = constrain(time.substring(c1 + 1).toInt(), 0, 59);
    }
    return h * 3600 + m * 60 + s;
}

// Extract XML tag value - searches entire string
String SonosController::extractXML(const String& xml, const char* tag) {
    return extractXMLRange(xml, tag, 0, xml.length());
}

// Extract XML tag value within a range - avoids substring copy for nested searches
String SonosController::extractXMLRange(const String& xml, const char* tag, int rangeStart, int rangeEnd) {
    // Build tags on stack to avoid heap allocations
    char startTag[64], endTag[64], attrTag[64];
    snprintf(startTag, sizeof(startTag), "<%s>", tag);
    snprintf(endTag, sizeof(endTag), "</%s>", tag);
    snprintf(attrTag, sizeof(attrTag), "<%s ", tag);

    // Search only within the specified range
    int start = xml.indexOf(startTag, rangeStart);
    if (start < 0 || start >= rangeEnd) {
        // Try with attributes
        start = xml.indexOf(attrTag, rangeStart);
        if (start < 0 || start >= rangeEnd) return "";
        start = xml.indexOf(">", start);
        if (start < 0 || start >= rangeEnd) return "";
        start++;
    } else {
        start += strlen(startTag);
    }

    int end = xml.indexOf(endTag, start);
    if (end < 0 || end > rangeEnd) return "";

    return xml.substring(start, end);
}

String SonosController::decodeHTML(String text) {
    // Optimized single-pass replacement using lookup table
    // Reserve space to avoid multiple reallocations
    text.reserve(text.length() + 10);

    // Lookup table for replacements (pattern -> replacement)
    static const struct { const char* from; const char* to; } replacements[] = {
        // HTML entities (most common first)
        {"&amp;", "&"}, {"&lt;", "<"}, {"&gt;", ">"}, {"&quot;", "\""}, {"&apos;", "'"},

        // URL-encoded
        {"%3a", ":"}, {"%3A", ":"}, {"%2f", "/"}, {"%2F", "/"}, {"%3f", "?"}, {"%3F", "?"},
        {"%3d", "="}, {"%3D", "="}, {"%26", "&"},

        // Numeric HTML entities -> the real UTF-8 character.
        // These used to transliterate accents away (é -> e) because LVGL's built-in
        // Montserrat is ASCII-only and anything else drew a tofu box. The text fonts
        // now carry a Latin-1 / Latin-Ext-A fallback (see ui_fonts.h), so decode
        // properly instead of destroying the spelling — "Beyoncé" not "Beyonce".
        {"&#xe9;", "\xC3\xA9"}, {"&#xE9;", "\xC3\xA9"}, {"&#xe8;", "\xC3\xA8"}, {"&#xE8;", "\xC3\xA8"},
        {"&#xea;", "\xC3\xAA"}, {"&#xEA;", "\xC3\xAA"}, {"&#xe0;", "\xC3\xA0"}, {"&#xE0;", "\xC3\xA0"},
        {"&#xe2;", "\xC3\xA2"}, {"&#xE2;", "\xC3\xA2"}, {"&#xf4;", "\xC3\xB4"}, {"&#xF4;", "\xC3\xB4"},
        {"&#xf9;", "\xC3\xB9"}, {"&#xF9;", "\xC3\xB9"}, {"&#xfb;", "\xC3\xBB"}, {"&#xFB;", "\xC3\xBB"},
        {"&#xee;", "\xC3\xAE"}, {"&#xEE;", "\xC3\xAE"}, {"&#xe7;", "\xC3\xA7"}, {"&#xE7;", "\xC3\xA7"},
        {"&#xf1;", "\xC3\xB1"}, {"&#xF1;", "\xC3\xB1"},

        // Numeric HTML entities (decimal)
        {"&#233;", "\xC3\xA9"}, {"&#232;", "\xC3\xA8"}, {"&#234;", "\xC3\xAA"}, {"&#224;", "\xC3\xA0"},
        {"&#226;", "\xC3\xA2"}, {"&#244;", "\xC3\xB4"}, {"&#249;", "\xC3\xB9"}, {"&#251;", "\xC3\xBB"},
        {"&#238;", "\xC3\xAE"}, {"&#231;", "\xC3\xA7"}, {"&#241;", "\xC3\xB1"},

        // NOTE: raw 2-byte UTF-8 accented characters are deliberately NOT rewritten
        // any more — they pass straight through to the font, which can now draw them.

        // UTF-8 smart punctuation (3-byte). Still folded to ASCII: these live in the
        // General Punctuation block (U+2000-206F), outside the fallback font's range.
        {"\xE2\x80\x98", "'"}, {"\xE2\x80\x99", "'"}, {"\xE2\x80\x9C", "\""},
        {"\xE2\x80\x9D", "\""}, {"\xE2\x80\x93", "-"}, {"\xE2\x80\x94", "--"},
        {"\xE2\x80\xA6", "..."},
        {"\xE2\x80\x9A", "'"},  {"\xE2\x80\x9B", "'"},   // low / reversed single quote
        {"\xE2\x80\x9E", "\""}, {"\xE2\x80\x9F", "\""},  // low / reversed double quote
        {"\xE2\x80\xB2", "'"},  {"\xE2\x80\xB3", "\""},  // prime, double prime
        {"\xE2\x80\x90", "-"},  {"\xE2\x80\x91", "-"},   // hyphen, non-breaking hyphen
        {"\xE2\x80\x92", "-"},  {"\xE2\x80\x95", "-"},   // figure dash, horizontal bar
        {"\xE2\x88\x92", "-"},                            // U+2212 minus sign

        // Special spaces and separators (Apple Music uses these in station names)
        {"\xC2\xA0", " "},       // Non-breaking space (U+00A0)
        {"\xE2\x80\x82", " "},   // En space (U+2002)
        {"\xE2\x80\x83", " "},   // Em space (U+2003)
        {"\xE2\x80\x89", " "},   // Thin space (U+2009)
        {"\xE2\x80\x8B", ""},    // Zero-width space (U+200B) - remove
        {"\xE2\x80\x8C", ""},    // Zero-width non-joiner (U+200C) - remove
        {"\xE2\x80\x8D", ""},    // Zero-width joiner (U+200D) - remove
        {"\xEF\xBB\xBF", ""}     // BOM (U+FEFF) - remove
    };

    // Single pass through replacements
    for (const auto& r : replacements) {
        text.replace(r.from, r.to);
    }

    return text;
}

// ============================================================================
// Playback Commands - With debounce
// ============================================================================
bool SonosController::postCommand(CommandRequest_t cmd) {
    if (!commandQueue) return false;
    // Link down: refuse. A command queued now would be replayed when the speaker
    // comes back, minutes later (the UI also gates and shows the hint).
    if (linkDown()) {
        Serial.printf("[SONOS] Command %d refused: no link\n", (int)cmd.type);
        return false;
    }
    cmd.queuedMs = millis() | 1;
    return xQueueSend(commandQueue, &cmd, 0) == pdTRUE;
}
transport_link::LinkInputs SonosController::linkSnapshot() {
    transport_link::LinkInputs in{};
    in.nowMs = millis();
    in.wifiUp = (WiFi.status() == WL_CONNECTED);
    in.supervisorSilent = netSupervisorSpeakerSilent();
    int idx = transportTargetIdx;
    if (idx < 0 || idx >= deviceCount) idx = currentDeviceIndex;
    in.speakerSelected = devices && deviceCount > 0 && idx >= 0 && idx < deviceCount;
    if (in.speakerSelected) {
        const SonosDevice& d = devices[idx];
        in.connected       = d.connected;
        in.errorCount      = d.errorCount;
        in.lastOkMs        = d.lastOkMs;
        in.lastFailMs      = d.lastFailMs;
        in.selectedSinceMs = selectedSinceMs;
    }
    return in;
}
void SonosController::dropPendingCommands() {
    if (commandQueue) xQueueReset(commandQueue);
    // A wanted volume would otherwise be sent when the speaker returns.
    if (volTargetLocked()) {
        for (int i = 0; i <= MAX_SONOS_DEVICES; i++) {
            if (volTargets[i].state == sonos_vol::PENDING) volTargets[i] = sonos_vol::Target();
        }
        volTargetUnlock();
    }
}
void SonosController::play() {
    CommandRequest_t cmd = { CMD_PLAY, 0 };
    postCommand(cmd);
}

void SonosController::pause() {
    CommandRequest_t cmd = { CMD_PAUSE, 0 };
    postCommand(cmd);
}

void SonosController::next() {
    uint32_t now = millis();
    if (now - lastCommandTime < SONOS_DEBOUNCE_MS) return;
    lastCommandTime = now;
    
    CommandRequest_t cmd = { CMD_NEXT, 0 };
    postCommand(cmd);
}

void SonosController::previous() {
    uint32_t now = millis();
    if (now - lastCommandTime < SONOS_DEBOUNCE_MS) return;
    lastCommandTime = now;
    
    CommandRequest_t cmd = { CMD_PREV, 0 };
    postCommand(cmd);
}

void SonosController::seek(int seconds) {
    CommandRequest_t cmd = { CMD_SEEK, seconds };
    postCommand(cmd);
}

// ----------------------------------------------------------------------------
// Volume. The caller never waits on the radio: the value is shown at once, handed
// to a per-target pending slot (a newer value replaces the older one, nothing is
// queued) and volumePump() sends it. See include/sonos_volume_logic.h.
// ----------------------------------------------------------------------------
int SonosController::volSelectedTarget() {
    SonosDevice* d = getCurrentDevice();
    if (!d) return -1;
    return isInMultiSpeakerGroup(d) ? VOL_GROUP_TARGET : currentDeviceIndex;
}
void SonosController::setVolume(int vol) {
    if (linkDown()) return;   // would be sent when the speaker returns
    vol = constrain(vol, 0, 100);
    SonosDevice* d = getCurrentDevice();
    if (!d) return;
    const int t = volSelectedTarget();
    if (t < 0) return;
    // groupCoordinatorFor() takes deviceMutex itself, so resolve it before the lock below.
    SonosDevice* coord = (t == VOL_GROUP_TARGET) ? groupCoordinatorFor(d) : nullptr;
    if (!volTargetLocked()) return;
    sonos_vol::userSet(volTargets[t], vol, millis());
    volTargetUnlock();
    if (xSemaphoreTake(deviceMutex, pdMS_TO_TICKS(50))) {
        d->volume = vol;
        if (coord) coord->groupVolumeCache = vol;
        else d->roomVolume = vol;
        xSemaphoreGive(deviceMutex);
    }
    volumeUrgent = true;
    notifyUI(UPDATE_VOLUME);
}
void SonosController::setDeviceVolume(int deviceIndex, int vol) {
    if (linkDown()) return;
    vol = constrain(vol, 0, 100);
    SonosDevice* dev = getDevice(deviceIndex);
    if (!dev) return;
    // Strictly this room (RenderingControl), also for a member of a group.
    const bool shownIsGroup = (deviceIndex == currentDeviceIndex) && isInMultiSpeakerGroup(dev);
    if (!volTargetLocked()) return;
    sonos_vol::userSet(volTargets[deviceIndex], vol, millis());
    volTargetUnlock();
    if (xSemaphoreTake(deviceMutex, pdMS_TO_TICKS(50))) {
        dev->roomVolume = vol;
        if (!shownIsGroup) dev->volume = vol;
        xSemaphoreGive(deviceMutex);
    }
    volumeUrgent = true;
    notifyUI(UPDATE_VOLUME);
}
void SonosController::setGroupVolume(int vol) {
    setVolume(vol);   // setVolume() already picks the group target for a multi-speaker group
}
int SonosController::groupVolume() {
    return getVolume();
}
int SonosController::groupMembers(int outIdx[], int maxN) {
    if (!outIdx || maxN <= 0 || !devices) return 0;
    SonosDevice* cur = getCurrentDevice();
    if (!cur) return 0;
    if (!isInMultiSpeakerGroup(cur)) {
        outIdx[0] = currentDeviceIndex;
        return 1;
    }
    SonosDevice* coord = groupCoordinatorFor(cur);   // takes deviceMutex itself
    const int coordIdx = (int)(coord - devices);
    int n = 0;
    if (coordIdx >= 0 && coordIdx < deviceCount) outIdx[n++] = coordIdx;
    if (xSemaphoreTake(deviceMutex, pdMS_TO_TICKS(50))) {
        for (int i = 0; i < deviceCount && n < maxN && n < MAX_SONOS_DEVICES; i++) {
            if (i == coordIdx) continue;
            if (uuidEquals(devices[i].groupCoordinatorUUID, coord->rinconID)) outIdx[n++] = i;
        }
        xSemaphoreGive(deviceMutex);
    }
    if (n == 0) { outIdx[0] = currentDeviceIndex; n = 1; }
    return n;
}
int SonosController::deviceVolume(int deviceIndex) {
    SonosDevice* d = getDevice(deviceIndex);
    if (!d) return 0;
    if (d->roomVolume >= 0) return d->roomVolume;
    if (!isInMultiSpeakerGroup(d)) return d->volume;
    return -1;
}
SonosController::VolumeState_e SonosController::volumeState(int deviceIndex) {
    const int t = (deviceIndex < 0) ? VOL_GROUP_TARGET : deviceIndex;
    if (t > VOL_GROUP_TARGET) return VOL_IDLE;
    VolumeState_e r = VOL_IDLE;
    if (volTargetLocked()) {
        r = (VolumeState_e)volTargets[t].state;   // same order as sonos_vol::State
        volTargetUnlock();
    }
    return r;
}
uint32_t SonosController::volumeConfirmedMs(int deviceIndex) {
    const int t = (deviceIndex < 0) ? VOL_GROUP_TARGET : deviceIndex;
    if (t > VOL_GROUP_TARGET) return 0;
    uint32_t r = 0;
    if (volTargetLocked()) {
        r = volTargets[t].confirmedMs;
        volTargetUnlock();
    }
    return r;
}
void SonosController::setVolumeFailedCallback(void (*cb)(int target)) {
    volFailCb = cb;
}
void SonosController::requestVolumeRefresh() {
    volRefreshAtMs = 0;
    volRefreshRequested = true;
}
void SonosController::setEventsEnabled(bool on) {
    if (on == eventsOn) return;
    prefs.putBool(SONOS_EVT_NVS_KEY, on);   // caller's task: the events task never touches NVS
    eventsOn = on;
    if (on) {
        if (tasksRunning()) sonosEventsStart();   // otherwise startTasks() does it
    } else {
        sonosEventsStop(0, false);   // the task closes its sockets and exits by itself
    }
}
// A NOTIFY carried a value. Same guard as a poll reading; see the header.
void SonosController::applyVolumeEvent(int deviceIdx, int roomVol, int groupVol, int mute) {
    SonosDevice* dev = getDevice(deviceIdx);
    SonosDevice* cur = getCurrentDevice();
    if (!dev || !cur) return;
    if (roomVol >= 0 && roomVol <= 100) {
        int shown = roomVol;
        if (volFeedReading(deviceIdx, roomVol, true, &shown)) volApplyReading(deviceIdx, shown);
    }
    if (groupVol >= 0 && groupVol <= 100 && isInMultiSpeakerGroup(cur) &&
        groupCoordinatorFor(cur) == dev) {
        int shown = groupVol;
        if (volFeedReading(VOL_GROUP_TARGET, groupVol, true, &shown)) volApplyReading(VOL_GROUP_TARGET, shown);
    }
    if ((mute == 0 || mute == 1) && dev == cur) {
        bool changed = false;
        if (xSemaphoreTake(deviceMutex, pdMS_TO_TICKS(50))) {
            changed = (dev->isMuted != (mute == 1));
            dev->isMuted = (mute == 1);
            xSemaphoreGive(deviceMutex);
        }
        if (changed) notifyUI(UPDATE_VOLUME);
    }
}
void SonosController::clearQueue() {
    CommandRequest_t cmd = { CMD_CLEAR_QUEUE, 0, 0 };
    postCommand(cmd);
}

void SonosController::setSleepTimer(int seconds) {
    if (seconds < 0) seconds = 0;
    if (seconds > sleep_timer::MAX_SECONDS) seconds = sleep_timer::MAX_SECONDS;
    // Show it straight away. The network task then arms the speaker and reads
    // back what it really holds, which corrects this if the call went nowhere.
    SonosDevice* dev = getCurrentDevice();
    if (dev) {
        sleepSetMs      = millis();
        sleepReadMs     = sleepSetMs;
        sleepLeftAtRead = seconds;
        sleepForIp      = (uint32_t)dev->ip;
    }
    CommandRequest_t cmd = { CMD_SET_SLEEP_TIMER, seconds, 0 };
    postCommand(cmd);
}

int SonosController::sleepTimerRemaining() {
    SonosDevice* dev = getCurrentDevice();
    const int32_t left = sleepLeftAtRead;
    if (!dev || left < 0 || sleepForIp != (uint32_t)dev->ip) return -1;
    const int32_t gone = (int32_t)((millis() - sleepReadMs) / 1000);
    return left > gone ? (int)(left - gone) : 0;
}

// Step from the value the user last asked for while it is still pending, not from
// the displayed one, so rapid presses accumulate instead of repeating a target.
static int volStepBase(SonosDevice* d, const sonos_vol::Target& t) {
    return t.state == sonos_vol::PENDING ? t.wanted : d->volume;
}
void SonosController::volumeUp(int step) {
    SonosDevice* d = getCurrentDevice();
    const int t = volSelectedTarget();
    if (!d || t < 0) return;
    int base = d->volume;
    if (volTargetLocked()) { base = volStepBase(d, volTargets[t]); volTargetUnlock(); }
    setVolume(base + step);
}
void SonosController::volumeDown(int step) {
    SonosDevice* d = getCurrentDevice();
    const int t = volSelectedTarget();
    if (!d || t < 0) return;
    int base = d->volume;
    if (volTargetLocked()) { base = volStepBase(d, volTargets[t]); volTargetUnlock(); }
    setVolume(base - step);
}
void SonosController::setMute(bool mute) {
    CommandRequest_t cmd = { CMD_SET_MUTE, mute ? 1 : 0 };
    postCommand(cmd);
}

void SonosController::setShuffle(bool enable) {
    CommandRequest_t cmd = { CMD_SET_SHUFFLE, enable ? 1 : 0 };
    postCommand(cmd);
}

void SonosController::setRepeat(const char* mode) {
    int v = 0;
    if (strcmp(mode, "ONE") == 0) v = 1;
    else if (strcmp(mode, "ALL") == 0) v = 2;
    CommandRequest_t cmd = { CMD_SET_REPEAT, v };
    postCommand(cmd);
}

void SonosController::playQueueItem(int index) {
    // index is 1-based queue position
    CommandRequest_t cmd = { CMD_PLAY_QUEUE_ITEM, index };
    postCommand(cmd);
}

void SonosController::requestQueueUpdate() {
    // Enqueue an async queue refresh — runs in network task with proper SDIO cooldowns.
    // Safe to call from UI thread (mainAppTask); updateQueue() must NOT be called directly
    // from the UI thread as it fires a 20KB SOAP response without mutex/cooldown protection.
    CommandRequest_t cmd = { CMD_UPDATE_QUEUE, 0 };
    postCommand(cmd);
}

bool SonosController::saveCurrentTrack(const char* playlistName) {
    SonosDevice* dev = getCurrentDevice();
    if (!dev || !dev->connected) {
        Serial.println("[FAV] Device not available or not connected");
        return false;
    }

    Serial.printf("[FAV] Adding current track to: %s\n", playlistName);

    // Get current track number in queue
    int currentTrackNum = dev->currentTrackNumber;
    if (currentTrackNum <= 0) {
        Serial.println("[FAV] No valid track number");
        return false;
    }

    Serial.printf("[FAV] Current track number in queue: %d\n", currentTrackNum);

    // Browse the queue to get the current track WITH metadata
    String browseQueue = sendSOAP("ContentDirectory", "Browse",
        "<ObjectID>Q:0</ObjectID>"
        "<BrowseFlag>BrowseDirectChildren</BrowseFlag>"
        "<Filter>*</Filter>"
        "<StartingIndex>0</StartingIndex>"
        "<RequestedCount>1000</RequestedCount>"
        "<SortCriteria></SortCriteria>");

    // Extract DIDL from Result
    String queueDIDL = extractXML(browseQueue, "Result");

    // Decode HTML entities
    queueDIDL = decodeHTMLEntities(queueDIDL);

    // Find the item for current track number
    String trackMetadata = "";
    String trackURI = "";

    int pos = 0;
    int itemCount = 0;
    while ((pos = queueDIDL.indexOf("<item", pos)) >= 0) {
        itemCount++;

        if (itemCount == currentTrackNum) {
            // Guard the terminator search: on a truncated Browse response
            // indexOf returns -1 and the "+ 7" silently yields 6, so the substring
            // below would slice from the wrong offset. The <container> loop further
            // down already checks this; the <item> loop did not.
            int endTag = queueDIDL.indexOf("</item>", pos);
            if (endTag < 0) break;
            int endPos = endTag + 7;
            String itemXML = queueDIDL.substring(pos, endPos);

            // Extract URI before encoding
            int resStart = itemXML.indexOf("<res");
            if (resStart >= 0) {
                int resEnd = itemXML.indexOf("</res>", resStart);
                int resGt  = itemXML.indexOf(">", resStart);
                if (resGt >= 0 && resEnd > resGt) {
                    trackURI = itemXML.substring(resGt + 1, resEnd);
                }
            }

            // Re-encode for SOAP
            encodeXML(itemXML);

            trackMetadata = itemXML;

            Serial.printf("[FAV] Found track metadata, length: %d\n", trackMetadata.length());
            Serial.printf("[FAV] Track URI: %s\n", trackURI.c_str());
            break;
        }

        // Same guard as above. Unguarded, a missing </item> made this -1 + 7 = 6,
        // so the scan jumped BACKWARDS and re-found the same <item> forever —
        // itemCount kept climbing, so it only escaped once it happened to equal
        // currentTrackNum, and never at all if currentTrackNum was 0.
        int nextEnd = queueDIDL.indexOf("</item>", pos);
        if (nextEnd < 0) break;
        pos = nextEnd + 7;
    }

    if (trackMetadata.length() == 0 || trackURI.length() == 0) {
        Serial.println("[FAV] Could not find track in queue");
        return false;
    }

    // Check if playlist exists
    String browseResp = sendSOAP("ContentDirectory", "Browse",
        "<ObjectID>SQ:</ObjectID>"
        "<BrowseFlag>BrowseDirectChildren</BrowseFlag>"
        "<Filter>*</Filter>"
        "<StartingIndex>0</StartingIndex>"
        "<RequestedCount>100</RequestedCount>"
        "<SortCriteria></SortCriteria>");

    String didlContent = extractXML(browseResp, "Result");
    didlContent = decodeHTMLEntities(didlContent);

    String playlistID = "";
    pos = 0;
    while ((pos = didlContent.indexOf("<container", pos)) >= 0) {
        int endPos = didlContent.indexOf("</container>", pos);
        if (endPos < 0) break;

        String container = didlContent.substring(pos, endPos);

        int idPos = container.indexOf("id=\"");
        if (idPos < 0) { pos = endPos; continue; }  // malformed container — skip (M-5)
        int idStart = idPos + 4;
        int idEnd = container.indexOf("\"", idStart);
        if (idEnd < 0) { pos = endPos; continue; }
        String id = container.substring(idStart, idEnd);

        int titleStart = container.indexOf("<dc:title>") + 10;
        int titleEnd = container.indexOf("</dc:title>", titleStart);
        if (titleStart < 10 || titleEnd < 0) { pos = endPos; continue; }
        String title = container.substring(titleStart, titleEnd);

        if (title == playlistName) {
            playlistID = id;
            Serial.printf("[FAV] Found existing playlist: %s\n", playlistID.c_str());
            break;
        }

        pos = endPos;
    }

    // Create playlist if doesn't exist
    if (playlistID.length() == 0) {
        Serial.printf("[FAV] Creating playlist: %s\n", playlistName);

        String createArgs = "<InstanceID>0</InstanceID>"
                           "<Title>" + String(playlistName) + "</Title>"
                           "<EnqueuedURI></EnqueuedURI>"
                           "<EnqueuedURIMetaData></EnqueuedURIMetaData>";

        String createResp = sendSOAP(transportTarget(), "AVTransport", "CreateSavedQueue", createArgs.c_str());
        playlistID = extractXML(createResp, "AssignedObjectID");

        if (playlistID.length() == 0) {
            Serial.println("[FAV] Failed to create playlist");
            return false;
        }
    }

    // Get UpdateID
    String browsePlaylist = sendSOAP("ContentDirectory", "Browse",
        ("<ObjectID>" + playlistID + "</ObjectID>"
        "<BrowseFlag>BrowseMetadata</BrowseFlag>"
        "<Filter>*</Filter>"
        "<StartingIndex>0</StartingIndex>"
        "<RequestedCount>1</RequestedCount>"
        "<SortCriteria></SortCriteria>").c_str());

    String updateID = extractXML(browsePlaylist, "UpdateID");
    if (updateID.length() == 0) updateID = "0";

    // Both of these came out of a DIDL that decodeHTMLEntities() already decoded
    // above, so trackURI holds literal & (service URIs carry "?sid=...&flags=...")
    // and trackMetadata holds literal < and >. Dropped into the SOAP body raw
    // they produce malformed XML — the same defect that stopped containers and
    // service tracks playing, in a third place.
    String trackURIEnc = trackURI;
    encodeXML(trackURIEnc);
    String trackMetaEnc = trackMetadata;
    encodeXML(trackMetaEnc);

    // Add track with proper metadata
    String addArgs = "<InstanceID>0</InstanceID>"
                    "<ObjectID>" + playlistID + "</ObjectID>"
                    "<UpdateID>" + updateID + "</UpdateID>"
                    "<EnqueuedURI>" + trackURIEnc + "</EnqueuedURI>"
                    "<EnqueuedURIMetaData>" + trackMetaEnc + "</EnqueuedURIMetaData>"
                    "<AddAtIndex>4294967295</AddAtIndex>";

    String addResp = sendSOAP(transportTarget(), "AVTransport", "AddURIToSavedQueue", addArgs.c_str());

    if (addResp.length() > 0 && addResp.indexOf("Fault") < 0) {
        Serial.println("[FAV] Track added to playlist successfully!");
        return true;
    } else {
        Serial.println("[FAV] Failed to add track");
        return false;
    }
}

String SonosController::browseContent(const char* objectID, int startIndex, int count) {
    // Stack buffer, not static: the Favorites loader now browses from its own task
    // while the UI thread may be browsing too, and a shared static was one buffer
    // for both. 512 bytes is well inside every caller's stack.
    char args[512];
    snprintf(args, sizeof(args),
        "<ObjectID>%s</ObjectID>"
        "<BrowseFlag>BrowseDirectChildren</BrowseFlag>"
        "<Filter>*</Filter>"
        "<StartingIndex>%d</StartingIndex>"
        "<RequestedCount>%d</RequestedCount>"
        "<SortCriteria></SortCriteria>",
        objectID, startIndex, count);

    String resp = sendSOAP("ContentDirectory", "Browse", args);

    // Extract and decode DIDL. Auto-retry once on empty response (HTTP 500 transient).
    String didl = extractXML(resp, "Result");
    if (didl.length() == 0 && resp.length() == 0) {
        Serial.printf("[BROWSE] Empty response for %s — retrying\n", objectID);
        vTaskDelay(pdMS_TO_TICKS(500));
        resp = sendSOAP("ContentDirectory", "Browse", args);
        didl = extractXML(resp, "Result");
    }
    didl = decodeHTMLEntities(didl);

    return didl;
}

bool SonosController::playURI(const char* uri, const char* metadata) {
    PlayLockGuard play_lock("PLAY");
    if (!play_lock.ok) return false;
    SonosDevice* dev = getCurrentDevice();
    if (!dev || !dev->connected) {
        Serial.println("[PLAY] Device not available");
        return false;
    }

    String metaEncoded = String(metadata);
    encodeXML(metaEncoded);

    // The URI needs escaping as much as the metadata does: service track URIs
    // carry query strings ("...?sid=284&flags=8&sn=2") and a literal & inside
    // <CurrentURI> breaks the SOAP envelope, which the player rejects with
    // UPnP 402. Same bug that stopped containers playing — it reaches any track
    // opened from a music service rather than the local library.
    String uriEncoded = String(uri);
    encodeXML(uriEncoded);

    // String rather than a fixed buffer: URI and metadata together are unbounded,
    // and a truncated SOAP body fails as malformed XML instead of as an error.
    String args = String("<InstanceID>0</InstanceID>")
                + "<CurrentURI>" + uriEncoded + "</CurrentURI>"
                + "<CurrentURIMetaData>" + metaEncoded + "</CurrentURIMetaData>";

    String resp = sendSOAP(transportTarget(), "AVTransport", "SetAVTransportURI", args.c_str());

    if (resp.length() > 0 && resp.indexOf("Fault") < 0) {
        // Auto-play after setting URI
        vTaskDelay(pdMS_TO_TICKS(200));
        play();
        return true;
    }

    return false;
}

// Should a failed AddURIToQueue be sent again? (issue #169)
//
// Retry only what provably never reached the speaker, or what it refused: the
// HTTPClient transport errors -1 to -4, any HTTP status of 400 and up, or a
// SOAP Fault in an otherwise-good response. Everything else - a read timeout,
// a lost connection, some code neither of us has seen yet - may well have been
// carried out, and AddURIToQueue is not idempotent, so it waits on the queue
// instead. Listing what is safe to repeat rather than what is not means a new
// code costs at most a 15s wait, never a playlist enqueued twice.
static bool enqueueShouldRetry(int http_code, const String& resp) {
    if (resp.indexOf("Fault") >= 0)          return true;   // the speaker refused it
    if (http_code >= 400)                    return true;   // 500 and friends
    // The mutex timed out, so this one demonstrably never reached the speaker:
    // repeating it cannot duplicate anything.
    if (http_code == SonosController::SOAP_NOT_SENT) return true;
    return http_code <= -1 && http_code >= -4;              // never left the panel
}

// Did the AddURIToQueue we stopped waiting for actually land? (issue #169)
//
// Both callers empty the queue immediately before enqueuing, so a non-empty
// queue can only be the work of that call. That makes the queue a far better
// answer than a longer HTTP timeout would be: the mutex is released between
// polls, so album art and the polling task keep their turn while the speaker
// finishes expanding the playlist.
//
// Returns the track count as soon as it is non-zero - the question is whether
// the call landed, not how many tracks arrived, and the speaker goes on filling
// the queue while playback starts.
int SonosController::waitForQueueToFill(uint32_t timeout_ms) {
    const uint32_t start = millis();
    while (millis() - start < timeout_ms) {
        // The callers are now the one-shot play tasks (FavPlay, SrcPlay,
        // BrowsePlay), which are not subscribed to the task watchdog, and
        // esp_task_wdt_reset() from an unsubscribed task only logs an error.
        // Feed only when the caller is subscribed, so a future call from a
        // watched task (the whole retry sequence can outlast 30 s on a
        // struggling speaker) still keeps the panel from rebooting.
        if (esp_task_wdt_status(NULL) == ESP_OK) esp_task_wdt_reset();
        vTaskDelay(pdMS_TO_TICKS(SONOS_ENQUEUE_SETTLE_POLL_MS));

        // Browse Q:0, NOT GetMediaInfo. Both callers carry on even when the
        // switch to the queue transport failed, and NrTracks then describes
        // whatever is actually playing - a radio stream, the previous queue -
        // rather than the queue we just filled. TotalMatches always counts the
        // queue itself, so it cannot answer about the wrong thing. Same call
        // updateQueue() makes; RequestedCount 0 asks for the count alone.
        String resp = sendSOAP(transportTarget(), "ContentDirectory", "Browse",
                               "<ObjectID>Q:0</ObjectID>"
                               "<BrowseFlag>BrowseDirectChildren</BrowseFlag>"
                               "<Filter>dc:title</Filter>"
                               "<StartingIndex>0</StartingIndex>"
                               "<RequestedCount>0</RequestedCount>"
                               "<SortCriteria></SortCriteria>");
        if (resp.length() == 0) continue;   // busy speaker; ask again

        int tracks = extractXML(resp, "TotalMatches").toInt();
        if (tracks > 0) {
            Serial.printf("[QUEUE] %d tracks after %lums - the enqueue landed\n",
                          tracks, (unsigned long)(millis() - start));
            return tracks;
        }
    }
    Serial.printf("[QUEUE] Still empty after %lums - the enqueue really failed\n",
                  (unsigned long)timeout_ms);
    return 0;
}

// Queue length only - no track data. Same Browse that updateQueue() issues,
// with RequestedCount 0, so the speaker returns TotalMatches and no DIDL body.
// That is the whole point: it costs a small fixed response instead of the
// ~20KB parse, which is what makes it affordable on the radio path where the
// full refresh was deliberately skipped to save DMA.
int SonosController::queueTrackCount() {
    String resp = sendSOAP(transportTarget(), "ContentDirectory", "Browse",
                           "<ObjectID>Q:0</ObjectID>"
                           "<BrowseFlag>BrowseDirectChildren</BrowseFlag>"
                           "<Filter>dc:title</Filter>"
                           "<StartingIndex>0</StartingIndex>"
                           "<RequestedCount>0</RequestedCount>"
                           "<SortCriteria></SortCriteria>");
    if (resp.length() == 0) return -1;          // busy or failed - say so
    return extractXML(resp, "TotalMatches").toInt();
}

bool SonosController::playPlaylist(const char* playlistID, const char* title) {
    PlayLockGuard play_lock("PLAYLIST");
    if (!play_lock.ok) return false;
    SonosDevice* dev = getCurrentDevice();
    if (!dev || !dev->connected) {
        Serial.println("[PLAYLIST] Device not available");
        return false;
    }
    String rincon;   // filled under deviceMutex below

    Serial.printf("[PLAYLIST] Loading playlist: %s (%s)\n", playlistID, title);

    // Switch transport to queue mode BEFORE clearing/loading.
    // When a radio station is the current transport (x-rincon-mp3radio:// etc),
    // SetAVTransportURI(x-rincon-queue:...) returns HTTP 500 later in the flow
    // because Sonos hasn't released the radio transport yet. Switching to queue
    // mode first makes the subsequent SetAVTransportURI a no-op (already queue)
    // so it always succeeds.
    // Skip pre-switch entirely if already in queue mode — avoids a redundant SOAP
    // that could reset the transport position on devices that are already playing queue.
    {
        // Snapshot under deviceMutex. This runs on mainAppTask (sources-screen tap)
        // while pollingTask reassigns dev->currentURI in updateTrackInfo() under the
        // same lock. Arduino String assignment reallocs and frees the old buffer, so
        // an unlocked indexOf() here can read freed memory — a fault, not just a
        // stale value. On timeout the snapshot stays empty, which falls through to
        // the pre-switch: the same thing the old code did when the URI was unknown.
        // rinconID is copied in the same window for the same reason; both queue
        // URIs below are built from that local, never from dev->rinconID.
        String uriNow;
        if (xSemaphoreTake(deviceMutex, pdMS_TO_TICKS(50))) {
            uriNow = dev->currentURI;
            rincon = dev->rinconID;
            xSemaphoreGive(deviceMutex);
        }
        if (rincon.length() == 0) {
            // Lock timed out (or no ID yet): "x-rincon-queue:#0" would only fail
            // later, after the queue was already emptied.
            Serial.println("[PLAYLIST] Device ID unavailable - not loading");
            return false;
        }
        bool alreadyQueue = uriNow.indexOf("rincon-queue") >= 0 ||
                            uriNow.indexOf("x-rincon-queue") >= 0;
        if (alreadyQueue) {
            Serial.println("[PLAYLIST] Already in queue transport mode — skipping pre-switch");
        } else {
            // Stack locals, not function statics: the play tasks (FavPlay, SrcPlay,
            // BrowsePlay) can each be inside this function, and a shared static
            // buffer would hand one caller the other's URI.
            char switchArgs[256];
            char switchURI[128];
            snprintf(switchURI, sizeof(switchURI), "x-rincon-queue:%s#0", rincon.c_str());
            snprintf(switchArgs, sizeof(switchArgs),
                "<InstanceID>0</InstanceID>"
                "<CurrentURI>%s</CurrentURI>"
                "<CurrentURIMetaData></CurrentURIMetaData>",
                switchURI);
            // 3-attempt retry with increasing delays. Sonos may need up to 2 attempts
            // to release the radio transport before accepting the queue switch.
            // Delays: 200ms, 350ms, 500ms — covers slow/overloaded speakers.
            static const int preDelays[] = {200, 350, 500};
            String preResp;
            for (int a = 0; a < 3; a++) {
                preResp = sendSOAP(transportTarget(), "AVTransport", "SetAVTransportURI", switchArgs);
                if (preResp.length() > 0 && preResp.indexOf("Fault") < 0) break;
                Serial.printf("[PLAYLIST] Pre-switch attempt %d failed — retrying\n", a + 1);
                vTaskDelay(pdMS_TO_TICKS(preDelays[a]));
            }
            if (preResp.length() == 0 || preResp.indexOf("Fault") >= 0) {
                Serial.println("[PLAYLIST] Pre-switch failed after 3 attempts — proceeding anyway");
            }
            // 300ms: Sonos may confirm transport switch (HTTP 200) before fully committing
            // queue mode internally. RemoveAllTracksFromQueue fired too soon can land in
            // the transition window and return 500. 300ms > typical Sonos async settle.
            vTaskDelay(pdMS_TO_TICKS(300));
        }
    }

    sendSOAP(transportTarget(), "AVTransport", "RemoveAllTracksFromQueue", "<InstanceID>0</InstanceID>");
    // 500ms: Sonos enters a brief transient state after RemoveAllTracksFromQueue
    // and returns HTTP 500 for subsequent AddURIToQueue if we fire too quickly.
    vTaskDelay(pdMS_TO_TICKS(500));

    String playlistNum = String(playlistID);
    playlistNum.replace("SQ:", "");

    char playlistURI[128];
    snprintf(playlistURI, sizeof(playlistURI),
             "file:///jffs/settings/savedqueues.rsq#%s", playlistNum.c_str());

    // Sonos requires DIDL-Lite metadata in EnqueuedURIMetaData for playlist URIs.
    // Without it, AddURIToQueue returns a SOAP Fault and the playlist never loads.
    // String rather than a fixed buffer (same reason as playURI): a long title
    // used to truncate the DIDL into malformed XML.
    String rawMeta = String("<DIDL-Lite xmlns=\"urn:schemas-upnp-org:metadata-1-0/DIDL-Lite/\""
        " xmlns:dc=\"http://purl.org/dc/elements/1.1/\""
        " xmlns:upnp=\"urn:schemas-upnp-org:metadata-1-0/upnp/\""
        " xmlns:r=\"urn:schemas-rinconnetworks-com:metadata-1-0/\">")
        + "<container id=\"" + playlistID + "\" parentID=\"SQ:\" restricted=\"false\">"
        + "<dc:title>" + title + "</dc:title>"
        + "<upnp:class>object.container.playlistContainer</upnp:class>"
        + "<res protocolInfo=\"x-rincon-playlist:*:*:*\">" + playlistURI + "</res>"
        + "</container>"
        + "</DIDL-Lite>";

    // encodeXML converts < > " & to &lt; &gt; &quot; &amp; so the DIDL
    // can be safely embedded as a SOAP field value.
    String metaEncoded = rawMeta;
    encodeXML(metaEncoded);

    String addArgs = String("<InstanceID>0</InstanceID>")
        + "<EnqueuedURI>" + playlistURI + "</EnqueuedURI>"
        + "<EnqueuedURIMetaData>" + metaEncoded + "</EnqueuedURIMetaData>"
        + "<DesiredFirstTrackNumberEnqueued>1</DesiredFirstTrackNumberEnqueued>"
        + "<EnqueueAsNext>0</EnqueueAsNext>";

    Serial.printf("[PLAYLIST] Adding to queue: %s\n", playlistURI);

    // 3-retry loop: Sonos may return HTTP 500 (transient) briefly after
    // RemoveAllTracksFromQueue even with the 500ms delay on slow devices.
    // Same rule as playContainer(): retry a refusal, never a timeout. This
    // function also empties the queue just above, so the same queue check
    // applies (issue #169).
    String resp;
    bool wait_on_queue = false;
    // Per-call code, not the shared member — see the note in playContainer() and
    // on last_soap_http_code in the header.
    for (int attempt = 0; attempt < 3; attempt++) {
        int soap_code = 0;
        resp = sendSOAP(transportTarget(), "AVTransport", "AddURIToQueue", addArgs.c_str(), &soap_code);
        if (resp.length() > 0 && resp.indexOf("Fault") < 0) {
            break;
        }
        if (!enqueueShouldRetry(soap_code, resp)) {
            Serial.printf("[PLAYLIST] AddURIToQueue did not answer (%d) - not retrying, "
                          "waiting for the queue instead\n", soap_code);
            wait_on_queue = true;
            break;
        }
        Serial.printf("[PLAYLIST] AddURIToQueue attempt %d failed (%d), retrying\n",
                      attempt + 1, soap_code);
        vTaskDelay(pdMS_TO_TICKS(400));
    }

    // Either the speaker answered, or it went quiet and the queue shows it got
    // there anyway. Both mean the playlist is loaded.
    const bool enqueued = wait_on_queue ? (waitForQueueToFill(SONOS_ENQUEUE_SETTLE_MS) > 0)
                                        : (resp.length() > 0 && resp.indexOf("Fault") < 0);

    if (enqueued) {
        vTaskDelay(pdMS_TO_TICKS(200));

        char queueURI[128];
        char setArgs[256];
        snprintf(queueURI, sizeof(queueURI), "x-rincon-queue:%s#0", rincon.c_str());
        snprintf(setArgs, sizeof(setArgs),
            "<InstanceID>0</InstanceID>"
            "<CurrentURI>%s</CurrentURI>"
            "<CurrentURIMetaData></CurrentURIMetaData>",
            queueURI);

        // 3-retry loop: SetAVTransportURI can return HTTP 500 when Sonos is still
        // processing the AddURIToQueue expansion internally (radio → queue transition).
        // Identical pattern to AddURIToQueue retry above.
        String setResp;
        for (int attempt = 0; attempt < 3; attempt++) {
            setResp = sendSOAP(transportTarget(), "AVTransport", "SetAVTransportURI", setArgs);
            if (setResp.length() > 0 && setResp.indexOf("Fault") < 0) {
                break;
            }
            Serial.printf("[PLAYLIST] SetAVTransportURI attempt %d failed, retrying\n", attempt + 1);
            vTaskDelay(pdMS_TO_TICKS(400));
        }
        if (setResp.length() == 0 || setResp.indexOf("Fault") >= 0) {
            Serial.println("[PLAYLIST] Failed to set transport URI");
            return false;
        }

        Serial.println("[PLAYLIST] Playlist loaded and playing");
        vTaskDelay(pdMS_TO_TICKS(100));
        // Seek to track 1 before Play — queue was just rebuilt from scratch so position
        // may be at 0/undefined; without Seek, Sonos may start from a stale position.
        sendSOAP(transportTarget(), "AVTransport", "Seek",
            "<InstanceID>0</InstanceID><Unit>TRACK_NR</Unit><Target>1</Target>");
        vTaskDelay(pdMS_TO_TICKS(100));
        sendSOAP(transportTarget(), "AVTransport", "Play", "<InstanceID>0</InstanceID><Speed>1</Speed>");
        vTaskDelay(pdMS_TO_TICKS(300));
        updateTrackInfo();
        updateQueue();
        return true;
    }

    Serial.println("[PLAYLIST] Failed to add playlist to queue");
    return false;
}

bool SonosController::playContainer(const char* containerURI, const char* metadata) {
    PlayLockGuard play_lock("CONTAINER");
    if (!play_lock.ok) return false;
    SonosDevice* dev = getCurrentDevice();
    if (!dev || !dev->connected) {
        Serial.println("[CONTAINER] Device not available");
        return false;
    }

    Serial.printf("[CONTAINER] Loading container: %s\n", containerURI);

    String metaDecoded = decodeHTMLEntities(String(metadata));

    String metaEncoded = metaDecoded;
    encodeXML(metaEncoded);

    Serial.printf("[CONTAINER] Metadata: %s\n", metaDecoded.c_str());

    // A container CANNOT be the transport. Setting one directly was tried first
    // here and Sonos rejects it outright — measured against a real player:
    //
    //     SetAVTransportURI(x-rincon-cpcontainer:...) -> HTTP 500, UPnP 714
    //                                                   "Illegal MIME-type"
    //
    // and the rejection left the transport unsettled, so the AddURIToQueue that
    // followed it — single-shot, no retry — hit the settling window and failed
    // too, reporting "both methods failed" for what is really one wrong call.
    // The same AddURIToQueue succeeds first time when it is not preceded by the
    // doomed one.
    //
    // So: no direct-transport attempt. Load the container into the queue and
    // point the transport at the queue, which is exactly what playPlaylist()
    // does and has always worked. The retry/delay constants below are that
    // function's, for the same reason: Sonos returns a transient 500 for a
    // while after each transport operation.

    // Pre-switch to queue mode if something else (radio, line-in) holds the
    // transport, or RemoveAllTracksFromQueue below can land mid-transition.
    String rincon;   // filled under deviceMutex below; used by the pre-switch and queueArgs
    {
        // Snapshot under deviceMutex — same cross-task String race as playPlaylist().
        // rinconID is rewritten by discoverDevices() while a scan runs, and a
        // Favorites tap can land during the (now background) scan, so it is copied
        // in the same window and never read from dev->rinconID below.
        String uriNow;
        if (xSemaphoreTake(deviceMutex, pdMS_TO_TICKS(50))) {
            uriNow = dev->currentURI;
            rincon = dev->rinconID;
            xSemaphoreGive(deviceMutex);
        }
        if (rincon.length() == 0) {
            // Lock timed out (or no ID yet): "x-rincon-queue:#0" would only fail
            // later, after the queue was already emptied.
            Serial.println("[CONTAINER] Device ID unavailable - not loading");
            return false;
        }
        bool alreadyQueue = uriNow.indexOf("rincon-queue") >= 0;
        if (!alreadyQueue) {
            String pre = "<InstanceID>0</InstanceID><CurrentURI>x-rincon-queue:"
                       + rincon + "#0</CurrentURI><CurrentURIMetaData></CurrentURIMetaData>";
            static const int preDelays[] = {200, 350, 500};
            for (int a = 0; a < 3; a++) {
                String r = sendSOAP(transportTarget(), "AVTransport", "SetAVTransportURI", pre.c_str());
                if (r.length() > 0 && r.indexOf("Fault") < 0) break;
                vTaskDelay(pdMS_TO_TICKS(preDelays[a]));
            }
            vTaskDelay(pdMS_TO_TICKS(300));
        }
    }

    // Replace the queue rather than appending: tapping a favourite means "play
    // this now", not "add it after the 500 tracks already queued".
    sendSOAP(transportTarget(), "AVTransport", "RemoveAllTracksFromQueue", "<InstanceID>0</InstanceID>");
    vTaskDelay(pdMS_TO_TICKS(500));

    // String, not a fixed char[]: favourite metadata is unbounded — this one
    // encodes to ~700 bytes and a larger one would have silently truncated
    // against the 1024-byte buffer that used to be here, producing malformed
    // XML rather than an error.
    // The URI must be XML-escaped too, not just the metadata. Service URIs carry
    // query strings — this one is "...?sid=284&flags=72&sn=2" — and a literal &
    // inside <EnqueuedURI> breaks the SOAP envelope. Measured on a real player:
    //     URI raw      -> HTTP 500, UPnP 402 (Invalid Args)
    //     URI escaped  -> HTTP 200
    // Only the metadata was ever escaped here, which is why no container with a
    // query string could be played.
    String uriEncoded = String(containerURI);
    encodeXML(uriEncoded);

    String addArgs = String("<InstanceID>0</InstanceID>")
                   + "<EnqueuedURI>" + uriEncoded + "</EnqueuedURI>"
                   + "<EnqueuedURIMetaData>" + metaEncoded + "</EnqueuedURIMetaData>"
                   + "<DesiredFirstTrackNumberEnqueued>1</DesiredFirstTrackNumberEnqueued>"
                   + "<EnqueueAsNext>0</EnqueueAsNext>";

    // Retries here are for a speaker that REFUSED the request - a transient 500
    // after RemoveAllTracksFromQueue, or a SOAP Fault. A read timeout is not a
    // refusal: the speaker is still expanding the playlist and will finish, so
    // sending it again enqueues everything twice more (issue #169). We stop
    // asking and let waitForQueueToFill() tell us whether it landed.
    String resp;
    bool wait_on_queue = false;
    // soap_code, not lastSoapHttpCode(): the shared member is overwritten by the
    // polling task the instant sendSOAP() releases network_mutex, and a -11 read
    // timeout replaced by the poller's 500 would retry a call that must never be
    // retried. See the header note. This local is written under the mutex.
    for (int attempt = 0; attempt < 3; attempt++) {
        int soap_code = 0;
        resp = sendSOAP(transportTarget(), "AVTransport", "AddURIToQueue",
                        addArgs.c_str(), &soap_code);
        if (resp.length() > 0 && resp.indexOf("Fault") < 0) break;
        if (!enqueueShouldRetry(soap_code, resp)) {
            Serial.printf("[CONTAINER] AddURIToQueue did not answer (%d) - not retrying, "
                          "waiting for the queue instead\n", soap_code);
            wait_on_queue = true;
            break;
        }
        Serial.printf("[CONTAINER] AddURIToQueue attempt %d failed (%d), retrying\n",
                      attempt + 1, soap_code);
        vTaskDelay(pdMS_TO_TICKS(400));
    }

    if (wait_on_queue) {
        if (waitForQueueToFill(SONOS_ENQUEUE_SETTLE_MS) == 0) {
            Serial.println("[CONTAINER] Failed to add container to queue");
            return false;
        }
    } else if (resp.length() == 0 || resp.indexOf("Fault") >= 0) {
        Serial.println("[CONTAINER] Failed to add container to queue");
        return false;
    }

    vTaskDelay(pdMS_TO_TICKS(200));
    String queueArgs = String("<InstanceID>0</InstanceID><CurrentURI>x-rincon-queue:")
                     + rincon + "#0</CurrentURI><CurrentURIMetaData></CurrentURIMetaData>";
    String setResp;
    for (int attempt = 0; attempt < 3; attempt++) {
        setResp = sendSOAP(transportTarget(), "AVTransport", "SetAVTransportURI", queueArgs.c_str());
        if (setResp.length() > 0 && setResp.indexOf("Fault") < 0) break;
        Serial.printf("[CONTAINER] SetAVTransportURI attempt %d failed, retrying\n", attempt + 1);
        vTaskDelay(pdMS_TO_TICKS(400));
    }
    if (setResp.length() == 0 || setResp.indexOf("Fault") >= 0) {
        Serial.println("[CONTAINER] Failed to point transport at the queue");
        return false;
    }

    // Seek before Play: the queue was just rebuilt, so the position is stale.
    vTaskDelay(pdMS_TO_TICKS(100));
    sendSOAP(transportTarget(), "AVTransport", "Seek",
             "<InstanceID>0</InstanceID><Unit>TRACK_NR</Unit><Target>1</Target>");
    vTaskDelay(pdMS_TO_TICKS(100));
    sendSOAP(transportTarget(), "AVTransport", "Play", "<InstanceID>0</InstanceID><Speed>1</Speed>");
    vTaskDelay(pdMS_TO_TICKS(300));
    updateTrackInfo();
    updateQueue();
    Serial.println("[CONTAINER] Container loaded and playing");
    return true;
}

String SonosController::listMusicServices() {
    SonosDevice* dev = getCurrentDevice();
    if (!dev) return "";

    char url[128];
    snprintf(url, sizeof(url), "http://%s:1400/MusicServices/Control", dev->ip.toString().c_str());

    const char* body = "<?xml version=\"1.0\"?>"
        "<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
        "s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\">"
        "<s:Body><u:ListAvailableServices xmlns:u=\"urn:schemas-upnp-org:service:MusicServices:1\">"
        "</u:ListAvailableServices></s:Body></s:Envelope>";

    const char* soapAction = "\"urn:schemas-upnp-org:service:MusicServices:1#ListAvailableServices\"";

    // This was the one network call in this file that bypassed network_mutex and
    // every SDIO cooldown — and its ListAvailableServices response is the largest
    // single SOAP body the project handles (the ~99-service list). Fired
    // concurrently with an art download it is exactly the two-TCP-streams-into-
    // pkt_rxbuff overflow (sdio_push_data_to_queue :928) the rest of this file's
    // architecture exists to prevent, and it also left last_network_end_ms stale
    // so the NEXT SOAP and the next art download would both skip their drain.
    // The function currently has no call sites, so this envelope costs nothing
    // today; it is here so wiring it up for the sources work cannot reintroduce
    // the crash. Mirrors sendSOAP()'s general-cooldown / mutex / stamp envelope.
    if (last_network_end_ms > 0) {
        unsigned long elapsed = millis() - last_network_end_ms;
        if (elapsed < SDIO_GENERAL_COOLDOWN_MS) {
            vTaskDelay(pdMS_TO_TICKS(SDIO_GENERAL_COOLDOWN_MS - elapsed));
        }
    }

    if (!xSemaphoreTake(network_mutex, pdMS_TO_TICKS(NETWORK_MUTEX_TIMEOUT_MS))) {
        Serial.println("[SERVICES] Failed to acquire network mutex - request failed");
        return "";
    }

    HTTPClient http;
    http.begin(url);
    http.setTimeout(3000);
    http.addHeader("Content-Type", "text/xml; charset=\"utf-8\"");
    http.addHeader("SOAPAction", soapAction);

    int code = http.POST(body);
    String resp = "";

    if (code == 200) {
        resp = netBodyBounded(http, NET_BODY_BUDGET_MS, NET_BODY_STALL_MS, NET_BODY_MAX_BYTES);
    } else {
        Serial.printf("[SERVICES] HTTP error %d\n", code);
    }

    http.end();
    last_network_end_ms = millis();   // stamp before releasing, as sendSOAP does
    xSemaphoreGive(network_mutex);
    return resp;
}

String SonosController::getCurrentTrackInfo() {
    String resp = sendSOAP(transportTarget(), "AVTransport", "GetPositionInfo", "<InstanceID>0</InstanceID>");
    if (resp.length() == 0) return "";

    // Extract track URI
    String uri = extractXML(resp, "TrackURI");

    // Extract metadata
    String metadata = extractXML(resp, "TrackMetaData");

    // Decode HTML entities in metadata
    metadata = decodeHTMLEntities(metadata);

    // Format output for serial monitor
    String result = "===== TRACK URI =====\n" + uri +
                    "\n\n===== TRACK METADATA =====\n" + metadata +
                    "\n=====================";

    Serial.println("[CAPTURE] " + result);
    return result;
}

int SonosController::getVolume() {
    SonosDevice* d = getCurrentDevice();
    return d ? d->volume : 0;
}

bool SonosController::getMute() {
    SonosDevice* d = getCurrentDevice();
    return d ? d->isMuted : false;
}

// ============================================================================
// State Updates
// ============================================================================
void SonosController::notifyUI(UIUpdateType_e type) {
    UIUpdate_t upd = { type, "" };
    xQueueSend(uiUpdateQueue, &upd, 0);
}

// Helper: Detect if URI is a radio station
// Based on research: x-sonosapi-stream:, x-rincon-mp3radio:, x-sonosapi-radio:, hls-radio:
// x-sonosapi-hls: = BBC Sounds live radio (NOT x-sonosapi-hls-static: which is on-demand podcasts)
// NOTE: aac:// is intentionally NOT here — Apple Music tracks also use aac:// URIs when played
// from a queue. Radio detection for aac:// is handled at the call site using queueSize.
static bool isRadioURI(const String& uri) {
    return uri.startsWith("x-sonosapi-stream:") ||
           uri.startsWith("x-rincon-mp3radio:") ||
           uri.startsWith("x-sonosapi-radio:") ||
           uri.startsWith("x-sonosapi-hls:") ||
           uri.startsWith("hls-radio:");
}

// Helper: Parse r:streamContent for current song info
// Formats: "Artist - Title" OR "TYPE=SNG|TITLE xxx|ARTIST xxx|ALBUM xxx"
// Based on research from node-sonos Issue #106 and OpenHAB Issue #13208
static void parseStreamContent(const String& content, String& outArtist, String& outTitle) {
    if (content.length() == 0) return;

    // Format 1: Pipe-delimited (SiriusXM, Apple Music)
    // Example: "BR P|TYPE=SNG|TITLE Talk To Me|ARTIST Kopecky"
    if (content.indexOf("TYPE=") >= 0 && content.indexOf("|") > 0) {
        // Extract TITLE
        int titleIdx = content.indexOf("TITLE ");
        if (titleIdx >= 0) {
            titleIdx += 6; // Skip "TITLE "
            int titleEnd = content.indexOf("|", titleIdx);
            if (titleEnd < 0) titleEnd = content.length();
            outTitle = content.substring(titleIdx, titleEnd);
            outTitle.trim();
        }

        // Extract ARTIST
        int artistIdx = content.indexOf("ARTIST ");
        if (artistIdx >= 0) {
            artistIdx += 7; // Skip "ARTIST "
            int artistEnd = content.indexOf("|", artistIdx);
            if (artistEnd < 0) artistEnd = content.length();
            outArtist = content.substring(artistIdx, artistEnd);
            outArtist.trim();
        }
    }
    // Format 2: Simple "Artist - Title" (TuneIn)
    else if (content.indexOf(" - ") > 0) {
        int sepIdx = content.indexOf(" - ");
        outArtist = content.substring(0, sepIdx);
        outTitle = content.substring(sepIdx + 3);
        outArtist.trim();
        outTitle.trim();
    }
    // Format 3: Plain text - use as title
    else {
        outTitle = content;
        outTitle.trim();
    }
}

bool SonosController::updateTrackInfo() {
    String resp = sendSOAP(transportTarget(), "AVTransport", "GetPositionInfo", "<InstanceID>0</InstanceID>");
    if (resp.length() == 0) return false;
    
    SonosDevice* dev = getCurrentDevice();
    if (!dev) return false;
    
    if (xSemaphoreTake(deviceMutex, pdMS_TO_TICKS(50))) {
        // Get current track number
        String trackNum = extractXML(resp, "Track");
        if (trackNum.length() > 0) {
            dev->currentTrackNumber = trackNum.toInt();
        }

        dev->relTime = extractXML(resp, "RelTime");
        dev->relTimeSeconds = timeToSeconds(dev->relTime);
        // Stamped on every successful read, not only when the second changes:
        // the UI's position estimate needs "this is a fresh reading" and "it is
        // this old", and an unchanged RelTime still carries both.
        dev->posReadMs = millis();

        dev->trackDuration = extractXML(resp, "TrackDuration");
        dev->durationSeconds = timeToSeconds(dev->trackDuration);

        // Extract TrackURI and detect radio
        String trackURI = extractXML(resp, "TrackURI");
        dev->currentURI = trackURI;
        // aac:// is used by both live AAC radio streams AND Apple Music/streaming service
        // tracks played from a queue. Treat as radio only when the queue is empty.
        dev->isLineIn       = trackURI.startsWith("x-rincon-stream:");
        dev->isTvAudio      = trackURI.startsWith("x-sonos-htastream:");
        dev->isRadioStation = !dev->isLineIn && !dev->isTvAudio && (isRadioURI(trackURI) ||
                              (trackURI.startsWith("aac://") && dev->queueSize == 0));

        // Get metadata and decode HTML entities
        String meta = extractXML(resp, "TrackMetaData");
        meta = decodeHTML(meta);

        // Extract r:streamContent for radio (contains current song info)
        String streamContent = extractXML(meta, "r:streamContent");
        streamContent = decodeHTML(streamContent);
        dev->streamContent = streamContent;

        String newTrack = decodeHTML(extractXML(meta, "dc:title"));
        String newArtist = decodeHTML(extractXML(meta, "dc:creator"));
        String newAlbum = decodeHTML(extractXML(meta, "upnp:album"));

        // For radio: parse streamContent for current song info
        // streamContent overrides dc:title/dc:creator when available
        if (dev->isRadioStation && streamContent.length() > 0) {
            String parsedArtist = "";
            String parsedTitle = "";
            parseStreamContent(streamContent, parsedArtist, parsedTitle);

            // Use parsed info if we got something useful
            if (parsedTitle.length() > 0) {
                newTrack = parsedTitle;
            }
            if (parsedArtist.length() > 0) {
                newArtist = parsedArtist;
            }
        }

        // Extract album art URL
        String art = extractXML(meta, "upnp:albumArtURI");
        art = decodeHTML(art);

        String newArtURL = "";
        if (art.length() > 0) {
            if (art.startsWith("/")) {
                // Local Sonos path - convert to full URL
                newArtURL = "http://" + dev->ip.toString() + ":1400" + art;
            } else {
                newArtURL = art;
            }
        }

        // Check if anything actually changed
        bool changed = (newTrack != dev->currentTrack) ||
                       (newArtist != dev->currentArtist) ||
                       (newAlbum != dev->currentAlbum) ||
                       (newArtURL != dev->albumArtURL);

        // Update values
        dev->currentTrack = newTrack;
        dev->currentArtist = newArtist;
        dev->currentAlbum = newAlbum;
        dev->albumArtURL = newArtURL;

        xSemaphoreGive(deviceMutex);

        // Only notify UI if something changed
        if (changed) {
            notifyUI(UPDATE_TRACK_INFO);
        }

        return true;
    }
    return false;
}

// Get station name for radio from GetMediaInfo
// For radio: CurrentURIMetaData contains the actual station name
// For music: This returns queue/playlist info (less useful)
bool SonosController::updateMediaInfo() {
    SonosDevice* dev = getCurrentDevice();
    if (!dev) return false;

    // Only fetch media info for radio stations
    if (!dev->isRadioStation) {
        // Clear radio station info when not playing radio
        if (xSemaphoreTake(deviceMutex, pdMS_TO_TICKS(50))) {
            dev->radioStationName = "";
            dev->radioStationArtURL = "";
            xSemaphoreGive(deviceMutex);
        }
        return true;
    }

    String resp = sendSOAP(transportTarget(), "AVTransport", "GetMediaInfo", "<InstanceID>0</InstanceID>");
    if (resp.length() == 0) return false;

    if (xSemaphoreTake(deviceMutex, pdMS_TO_TICKS(50))) {
        // Extract CurrentURIMetaData
        String meta = extractXML(resp, "CurrentURIMetaData");
        meta = decodeHTML(meta);

        // Extract station name from dc:title
        String stationName = extractXML(meta, "dc:title");
        stationName = decodeHTML(stationName);

        // Extract station logo from upnp:albumArtURI
        String stationArt = extractXML(meta, "upnp:albumArtURI");
        stationArt = decodeHTML(stationArt);
        Serial.printf("[RADIO] Extracted albumArtURI: '%s'\n", stationArt.c_str());

        // Store station name if valid (not URL junk)
        if (stationName.length() > 0) {
            // Filter out URL junk
            bool isJunk = (stationName.indexOf("?") > 0 ||
                          stationName.indexOf(".mp3") > 0 ||
                          stationName.indexOf(".m3u8") > 0 ||
                          stationName.indexOf("accessKey=") > 0);

            if (!isJunk) {
                dev->radioStationName = stationName;
            }
        }

        // Store station logo URL
        if (stationArt.length() > 0) {
            if (stationArt.startsWith("/")) {
                // Local Sonos path - convert to full URL
                dev->radioStationArtURL = "http://" + dev->ip.toString() + ":1400" + stationArt;
            } else {
                dev->radioStationArtURL = stationArt;
            }
            Serial.printf("[RADIO] Set radioStationArtURL: '%s'\n", dev->radioStationArtURL.c_str());
        } else {
            Serial.println("[RADIO] No station art found in metadata");
        }

        xSemaphoreGive(deviceMutex);
        return true;
    }
    return false;
}

bool SonosController::updatePlaybackState() {
    // Target and selected device are taken together: the answer belongs to the
    // coordinator's transport, and is written only if that selection still stands.
    SonosDevice* target = transportTarget();
    SonosDevice* dev = getCurrentDevice();
    String resp = sendSOAP(target, "AVTransport", "GetTransportInfo", "<InstanceID>0</InstanceID>");
    if (resp.length() == 0) return false;
    if (!dev || dev != getCurrentDevice()) return false;
    if (xSemaphoreTake(deviceMutex, pdMS_TO_TICKS(50))) {
        const transport_link::TransportState st = transport_link::parseTransportState(resp.c_str());
        dev->transportState = (uint8_t)st;
        dev->isPlaying = (st == transport_link::TS_PLAYING);
        xSemaphoreGive(deviceMutex);
        notifyUI(UPDATE_PLAYBACK_STATE);
        return true;
    }
    return false;
}

// One Get(Group)Volume for target t. Group target: GroupRenderingControl on the
// coordinator (no Channel); otherwise RenderingControl on that room.
bool SonosController::volReadTarget(int t, int* out, uint32_t waitMs) {
    SonosDevice* cur = getCurrentDevice();
    String resp;
    int code = 0;
    if (t == VOL_GROUP_TARGET && cur && isInMultiSpeakerGroup(cur)) {
        SonosDevice* coord = groupCoordinatorFor(cur);
        resp = sendSOAP(coord, "GroupRenderingControl", "GetGroupVolume",
                        "<InstanceID>0</InstanceID>", &code, waitMs);
    } else {
        SonosDevice* dev = (t == VOL_GROUP_TARGET) ? cur : getDevice(t);
        if (!dev) return false;
        resp = sendSOAP(dev, "RenderingControl", "GetVolume",
                        "<InstanceID>0</InstanceID><Channel>Master</Channel>", &code, waitMs);
    }
    if (resp.length() == 0) return false;
    String vol = extractXML(resp, "CurrentVolume");
    if (vol.length() == 0) return false;
    *out = constrain((int)vol.toInt(), 0, 100);
    return true;
}
// Reading -> pipeline. True when the reading is current; *shown is what to display.
bool SonosController::volFeedReading(int t, int v, bool fromEvent, int* shown) {
    if (!volTargetLocked()) return false;
    sonos_vol::Target& tg = volTargets[t];
    const sonos_vol::State before = tg.state;
    const bool ok = sonos_vol::onReading(tg, v, millis(), fromEvent);
    if (ok && shown) *shown = tg.shown;
    const bool justConfirmed = (before == sonos_vol::PENDING && tg.state == sonos_vol::CONFIRMED);
    volTargetUnlock();
    if (justConfirmed && t == VOL_GROUP_TARGET) {
        // SetGroupVolume rescales every member; read the rooms again shortly.
        volRefreshAtMs = millis() + 500;
        volRefreshRequested = true;
    }
    return ok;
}
// Write an accepted reading to the device fields the UI reads.
void SonosController::volApplyReading(int t, int v) {
    SonosDevice* cur = getCurrentDevice();
    if (!cur) return;
    if (t == VOL_GROUP_TARGET) {
        SonosDevice* coord = groupCoordinatorFor(cur);   // takes deviceMutex itself
        if (xSemaphoreTake(deviceMutex, pdMS_TO_TICKS(50))) {
            cur->volume = v;
            if (coord) coord->groupVolumeCache = v;
            xSemaphoreGive(deviceMutex);
        }
    } else {
        SonosDevice* dev = getDevice(t);
        if (!dev) return;
        const bool shownIsGroup = (dev == cur) && isInMultiSpeakerGroup(dev);
        if (xSemaphoreTake(deviceMutex, pdMS_TO_TICKS(50))) {
            dev->roomVolume = v;
            if (!shownIsGroup) dev->volume = v;
            xSemaphoreGive(deviceMutex);
        }
    }
    notifyUI(UPDATE_VOLUME);
}
// Time-based poll of the selected speaker's volume. Read through the same target
// the slider writes to, and written only when the pipeline says the reading is
// current: a poll that raced a user change no longer snaps the slider back.
bool SonosController::updateVolume() {
    SonosDevice* dev = getCurrentDevice();
    if (!dev) return false;
    volLastReadMs = millis();   // stamp first: a failed read must not retry every cycle
    const int t = volSelectedTarget();
    if (t < 0) return false;
    int v = 0;
    if (!volReadTarget(t, &v, 0)) return false;
    int shown = v;
    if (volFeedReading(t, v, false, &shown)) volApplyReading(t, shown);
    return true;
}
// ----------------------------------------------------------------------------
// volumePump - send due volume values, read them back, retry, report failure.
// Called from the network task and the polling task; volPumpLock keeps them from
// running it together. Never queues: sendDue() hands over the newest value only.
// ----------------------------------------------------------------------------
bool SonosController::volSendTarget(int t, int value) {
    SonosDevice* cur = getCurrentDevice();
    char args[160];
    int code = 0;
    if (t == VOL_GROUP_TARGET && cur && isInMultiSpeakerGroup(cur)) {
        // Per-room SetVolume on a coordinator moves only that speaker (issue #140).
        // A group takes GroupRenderingControl on the coordinator with NO <Channel>.
        SonosDevice* coord = groupCoordinatorFor(cur);
        snprintf(args, sizeof(args),
                 "<InstanceID>0</InstanceID><DesiredVolume>%d</DesiredVolume>", value);
        sendSOAP(coord, "GroupRenderingControl", "SetGroupVolume", args, &code, VOL_MUTEX_WAIT_MS);
    } else {
        SonosDevice* dev = (t == VOL_GROUP_TARGET) ? cur : getDevice(t);
        if (!dev) return true;   // nothing to address any more
        snprintf(args, sizeof(args),
                 "<InstanceID>0</InstanceID><Channel>Master</Channel><DesiredVolume>%d</DesiredVolume>",
                 value);
        sendSOAP(dev, "RenderingControl", "SetVolume", args, &code, VOL_MUTEX_WAIT_MS);
    }
    Serial.printf("[VOL] t=%d sent=%d http=%d\n", t, value, code);
    return code == 200;
}
void SonosController::volumePump() {
    if (!volMutex || !volPumpLock || !devices) return;
    if (xSemaphoreTake(volPumpLock, 0) != pdTRUE) return;   // the other task is on it
    volumeUrgent = false;
    bool sentAny = false;
    const int N = VOL_GROUP_TARGET + 1;
    int dueT[MAX_SONOS_DEVICES + 1];
    int dueV[MAX_SONOS_DEVICES + 1];
    int nDue = 0;
    // 1. Sends. Pick under the lock, send without it.
    if (volTargetLocked()) {
        const uint32_t now = millis();
        for (int t = 0; t < N; t++) {
            int v = 0;
            if (sonos_vol::sendDue(volTargets[t], now, &v)) { dueT[nDue] = t; dueV[nDue] = v; nDue++; }
        }
        volTargetUnlock();
    }
    for (int k = 0; k < nDue; k++) {
        const bool ok = volSendTarget(dueT[k], dueV[k]);
        if (volTargetLocked()) {
            if (ok) {
                volReadArmed[dueT[k]] = true;
                volReadAtMs[dueT[k]] = millis() + VOL_READBACK_MS;
            } else {
                sonos_vol::notSent(volTargets[dueT[k]]);   // newest value kept, no retry burnt
            }
            volTargetUnlock();
        }
        sentAny = true;
    }
    // 2. Read-backs of targets that were sent and are not dirty again.
    int rbT[MAX_SONOS_DEVICES + 1];
    int nRb = 0;
    if (volTargetLocked()) {
        const uint32_t now = millis();
        for (int t = 0; t < N; t++) {
            if (volReadArmed[t] && !volTargets[t].dirty && (int32_t)(now - volReadAtMs[t]) >= 0) {
                volReadArmed[t] = false;
                rbT[nRb++] = t;
            }
        }
        volTargetUnlock();
    }
    for (int k = 0; k < nRb; k++) {
        if (volumeUrgent) {   // the user moved again: send first, read later
            if (volTargetLocked()) { volReadArmed[rbT[k]] = true; volReadAtMs[rbT[k]] = millis(); volTargetUnlock(); }
            continue;
        }
        int v = 0;
        const bool got = volReadTarget(rbT[k], &v, VOL_MUTEX_WAIT_MS);
        if (got) {
            int shown = v;
            if (volFeedReading(rbT[k], v, false, &shown)) volApplyReading(rbT[k], shown);
        }
        // Still waiting for the speaker to agree: look again shortly. tick() ends it.
        if (volTargetLocked()) {
            if (volTargets[rbT[k]].state == sonos_vol::PENDING && !volTargets[rbT[k]].dirty) {
                volReadArmed[rbT[k]] = true;
                volReadAtMs[rbT[k]] = millis() + 2 * VOL_READBACK_MS;
            }
            volTargetUnlock();
        }
    }
    // 3. Retry / fail bookkeeping.
    int failed[MAX_SONOS_DEVICES + 1];
    int nFailed = 0;
    if (volTargetLocked()) {
        const uint32_t now = millis();
        for (int t = 0; t < N; t++) {
            if (sonos_vol::tick(volTargets[t], now)) { failed[nFailed++] = t; volReadArmed[t] = false; }
        }
        volTargetUnlock();
    }
    for (int k = 0; k < nFailed; k++) {
        Serial.printf("[VOL] t=%d FAILED\n", failed[k]);
        if (volFailCb) volFailCb(failed[k] == VOL_GROUP_TARGET ? -1 : failed[k]);
    }
    if (nFailed) notifyUI(UPDATE_VOLUME);
    // 4. Topology stays fresh for the next send (throttled by its own TTL).
    if (sentAny && !volumeUrgent) refreshGroupTopology();
    // 5. Group / room refresh once nothing of the user's is waiting.
    if (volRefreshRequested && (int32_t)(millis() - volRefreshAtMs) >= 0 && !volumeUrgent) {
        volRefreshRequested = false;
        volRefreshAll();
    }
    xSemaphoreGive(volPumpLock);
}
// GetGroupVolume once plus GetVolume per member, bounded by the group size. The
// SOAP cooldown between calls is sendSOAP's own. Aborts when the user moves a
// slider, and re-arms itself when a read did not get through.
void SonosController::volRefreshAll() {
    SonosDevice* cur = getCurrentDevice();
    if (!cur) return;
    bool incomplete = false;
    auto readOne = [&](int t) {
        if (volumeUrgent) { incomplete = true; return; }
        int v = 0;
        if (!volReadTarget(t, &v, VOL_MUTEX_WAIT_MS)) { incomplete = true; return; }
        int shown = v;
        if (volFeedReading(t, v, false, &shown)) volApplyReading(t, shown);
    };
    int members[MAX_SONOS_DEVICES];
    const int n = groupMembers(members, MAX_SONOS_DEVICES);
    if (isInMultiSpeakerGroup(cur)) readOne(VOL_GROUP_TARGET);
    for (int i = 0; i < n; i++) readOne(members[i]);
    if (incomplete) {
        volRefreshAtMs = millis() + 1000;
        volRefreshRequested = true;
    }
}

bool SonosController::updateTransportSettings() {
    String resp = sendSOAP(transportTarget(), "AVTransport", "GetTransportSettings", "<InstanceID>0</InstanceID>");
    if (resp.length() == 0) return false;
    
    SonosDevice* dev = getCurrentDevice();
    if (!dev) return false;
    
    if (xSemaphoreTake(deviceMutex, pdMS_TO_TICKS(50))) {
        // PlayMode is ONE field encoding BOTH axes, and its six values do not
        // decompose by substring:
        //
        //   NORMAL              no shuffle, no repeat
        //   REPEAT_ALL          no shuffle, repeat all
        //   REPEAT_ONE          no shuffle, repeat one
        //   SHUFFLE_NOREPEAT    shuffle,    no repeat
        //   SHUFFLE             shuffle,    repeat ALL   <- not "shuffle only"
        //   SHUFFLE_REPEAT_ONE  shuffle,    repeat one
        //
        // The old test asked indexOf("REPEAT"), which is TRUE for
        // "SHUFFLE_NOREPEAT" - the word sits inside "NOREPEAT". So turning shuffle
        // on in the Sonos app lit repeat-all here too. The mirror mistake: bare
        // "SHUFFLE" scored no repeat, when it actually means repeat all.
        //
        // Exact match, no substrings.
        String mode = extractXML(resp, "PlayMode");
        if      (mode == "SHUFFLE_REPEAT_ONE") { dev->shuffleMode = true;  dev->repeatMode = "ONE";  }
        else if (mode == "SHUFFLE_NOREPEAT")   { dev->shuffleMode = true;  dev->repeatMode = "NONE"; }
        else if (mode == "SHUFFLE")            { dev->shuffleMode = true;  dev->repeatMode = "ALL";  }
        else if (mode == "REPEAT_ONE")         { dev->shuffleMode = false; dev->repeatMode = "ONE";  }
        else if (mode == "REPEAT_ALL")         { dev->shuffleMode = false; dev->repeatMode = "ALL";  }
        else                                   { dev->shuffleMode = false; dev->repeatMode = "NONE"; }
        
        xSemaphoreGive(deviceMutex);
        notifyUI(UPDATE_TRANSPORT);
        return true;
    }
    return false;
}

// Sleep timer (issue #173): ask the speaker what is left. The group's
// coordinator owns the timer, like every AVTransport call (transportTarget()) -
// a member answers for itself, not for the group that is actually playing.
bool SonosController::updateSleepTimer() {
    SonosDevice* dev = getCurrentDevice();
    if (!dev) return false;
    const uint32_t forIp = (uint32_t)dev->ip;
    const int32_t before = (sleepForIp == forIp) ? sleepLeftAtRead : -1;
    sleepPolledMs = millis();
    String resp = sendSOAP(transportTarget(), "AVTransport", "GetRemainingSleepTimerDuration",
                           "<InstanceID>0</InstanceID>");
    if (resp.length() == 0) return false;   // keep the last reading; the cadence retries
    const int left = sleep_timer::parseRemaining(
        extractXML(resp, "RemainingSleepTimerDuration").c_str());
    if (left < 0) return false;
    sleepReadMs     = millis();
    sleepLeftAtRead = left;
    sleepForIp      = forIp;
    // Changes only - while a timer runs this is read every 30 s. Catches one set
    // or cancelled by voice or in the Sonos app, and the moment one runs out.
    if (before < 0 || (before > 0) != (left > 0)) {
        if (left > 0) Serial.printf("[SLEEP] Timer running on %s: %d s left\n", dev->roomName.c_str(), left);
        else          Serial.printf("[SLEEP] No timer on %s\n", dev->roomName.c_str());
    }
    return true;
}

// When the polling task should ask again: every SLEEP_POLL_MS whether or not a
// timer runs - one set, extended or cancelled in the Sonos app or by voice has
// to show up either way - and straight away after boot, a room change or the
// sheet opening. Not for a few seconds after a set: the network task reads back
// itself, and a poll racing it would flash the timer the set just replaced.
bool SonosController::sleepPollDue() {
    const uint32_t now = millis();
    if (sleepSetMs != 0 && now - sleepSetMs < SLEEP_SET_SETTLE_MS) return false;
    return sleepPollNow || now - sleepPolledMs >= SLEEP_POLL_MS;
}

bool SonosController::updateQueue(int startIndex) {
    // SONOS_QUEUE_BATCH_SIZE=10 → ~4KB response, ~3 WiFi RX buffers.
    // Was 50 items → ~20KB, 14 TCP segs, all 32 WiFi RX buffers (~51KB DMA) — never released.
    // startIndex: 0-based offset into queue. For a window centred on currentTrackNumber:
    //   startIndex = max(0, currentTrackNumber - SONOS_QUEUE_BATCH_SIZE/2)
    // so the view shows ~5 tracks before and ~5 after the currently playing track.
    if (startIndex < 0) startIndex = 0;

    String queueArgs =
        "<ObjectID>Q:0</ObjectID>"
        "<BrowseFlag>BrowseDirectChildren</BrowseFlag>"
        "<Filter>*</Filter>"
        "<StartingIndex>" + String(startIndex) + "</StartingIndex>"
        "<RequestedCount>" + String(SONOS_QUEUE_BATCH_SIZE) + "</RequestedCount>"
        "<SortCriteria></SortCriteria>";

    size_t dma_pre_q = heap_caps_get_free_size(MALLOC_CAP_DMA);
    String resp = sendSOAP("ContentDirectory", "Browse", queueArgs.c_str());
    size_t dma_post_q = heap_caps_get_free_size(MALLOC_CAP_DMA);

    // Stamp IMMEDIATELY after sendSOAP returns, before any XML parsing.
    // The art task reads last_queue_fetch_time in sdioPreWait and may be scheduled
    // between the sendSOAP return and the stamp — leaving a window where art sees
    // a stale timestamp and fires a download concurrent with the SOAP residue.
    // Stamping here closes that window to the minimum possible (a few instructions).
    // Also stamps on empty response: even a failed SOAP leaves TCP residue in SDIO.
    last_queue_fetch_time = millis();

    DMA_LOG("[QUEUE/DMA] pre=%uKB post=%uKB delta=%+dB start=%d batch=%d\n",
                  (unsigned)(dma_pre_q / 1024), (unsigned)(dma_post_q / 1024),
                  (int)((long)dma_post_q - (long)dma_pre_q), startIndex, SONOS_QUEUE_BATCH_SIZE);

    if (resp.length() == 0) {
        Serial.printf("[SONOS] Queue response empty\n");
        return false;
    }

    SonosDevice* dev = getCurrentDevice();
    if (!dev) return false;
    
    if (xSemaphoreTake(deviceMutex, pdMS_TO_TICKS(100))) {
        String total = extractXML(resp, "TotalMatches");
        if (total.length() > 0) {
            dev->totalTracks = total.toInt();
        }
        
        String numReturned = extractXML(resp, "NumberReturned");
        Serial.printf("[SONOS] Queue: total=%d, returned=%s\n", dev->totalTracks, numReturned.c_str());
        
        // Get the Result which contains DIDL-Lite
        String result = extractXML(resp, "Result");
        result = decodeHTML(result);
        
        dev->queueSize = 0;
        // Storage is allocated here, on first use. queueSize stays 0 on failure so no
        // reader indexes an array that is not there.
        if (!dev->queue.ensure()) {
            Serial.println("[SONOS] Queue storage allocation failed");
            xSemaphoreGive(deviceMutex);
            return false;
        }
        int pos = 0;
        
        while (dev->queueSize < QUEUE_ITEMS_MAX && pos < (int)result.length()) {
            int itemStart = result.indexOf("<item", pos);
            if (itemStart < 0) break;

            int itemEnd = result.indexOf("</item>", itemStart);
            if (itemEnd < 0) break;

            // Use range-based extraction to avoid creating substring copy
            dev->queue[dev->queueSize].title = decodeHTML(extractXMLRange(result, "dc:title", itemStart, itemEnd));
            dev->queue[dev->queueSize].artist = decodeHTML(extractXMLRange(result, "dc:creator", itemStart, itemEnd));
            dev->queue[dev->queueSize].album = decodeHTML(extractXMLRange(result, "upnp:album", itemStart, itemEnd));
            dev->queue[dev->queueSize].albumArtURL = decodeHTML(extractXMLRange(result, "upnp:albumArtURI", itemStart, itemEnd));
            dev->queue[dev->queueSize].trackNumber = startIndex + dev->queueSize + 1;  // 1-based absolute position

            // Duration lives as an ATTRIBUTE on <res>, not as its own element, so
            // extractXMLRange() cannot reach it — which is why this field was
            // declared but never filled, and why the queue's duration column had
            // nothing to render. Sonos emits duration="H:MM:SS"; the hours are
            // dropped when zero so a normal track reads "3:47".
            dev->queue[dev->queueSize].duration = "";
            int resPos = result.indexOf("<res ", itemStart);
            if (resPos > 0 && resPos < itemEnd) {
                int dPos = result.indexOf("duration=\"", resPos);
                if (dPos > 0 && dPos < itemEnd) {
                    dPos += 10;
                    int dEnd = result.indexOf('"', dPos);
                    if (dEnd > dPos) {
                        String dur = result.substring(dPos, dEnd);
                        if (dur.startsWith("0:")) dur = dur.substring(2);
                        dev->queue[dev->queueSize].duration = dur;
                    }
                }
            }
            dev->queueSize++;

            pos = itemEnd + 7;
        }
        
        Serial.printf("[SONOS] Parsed %d queue items\n", dev->queueSize);

        xSemaphoreGive(deviceMutex);
        notifyUI(UPDATE_QUEUE);
        return true;
    }
    return false;
}

// ============================================================================
// Command Processing
// ============================================================================
// Both axes -> the single PlayMode value Sonos accepts. See the decode table in
// updateTransportSettings(); the asymmetry worth remembering is that bare
// "SHUFFLE" means shuffle PLUS repeat-all, and shuffle with no repeat is the
// longer "SHUFFLE_NOREPEAT".
static const char* composePlayMode(bool shuffle, const String& repeat) {
    if (shuffle) {
        if (repeat == "ONE") return "SHUFFLE_REPEAT_ONE";
        if (repeat == "ALL") return "SHUFFLE";
        return "SHUFFLE_NOREPEAT";
    }
    if (repeat == "ONE") return "REPEAT_ONE";
    if (repeat == "ALL") return "REPEAT_ALL";
    return "NORMAL";
}

void SonosController::processCommand(CommandRequest_t* cmd) {
    SonosDevice* dev = getCurrentDevice();
    if (!dev) return;

    // A command that waited longer than CMD_STALE_MS (a slow job ahead of it, or the
    // link went down) is not replayed: the user has long moved on.
    if (cmd->queuedMs != 0 && (uint32_t)(millis() - cmd->queuedMs) > CMD_STALE_MS) {
        Serial.printf("[SONOS] Dropped stale command %d (%u ms old)\n", (int)cmd->type,
                      (unsigned)(millis() - cmd->queuedMs));
        return;
    }
    // Static buffer to avoid heap allocation for each command
    static char args[256];

    switch (cmd->type) {
        case CMD_PLAY:
        case CMD_PAUSE: {
            // isPlaying is left to the poll's GetTransportInfo, so the glyph changes only once
            // Sonos reports the new state (never an optimistic write). A refused or unanswered
            // command is stamped so the press feedback fails early, and the nudge makes the
            // next poll cycle re-read the transport: the glyph re-syncs even when the press was
            // made on a stale glyph (another controller already paused: Sonos answers 500).
            int code = 0;
            if (cmd->type == CMD_PLAY)
                sendSOAP(transportTarget(), "AVTransport", "Play", "<InstanceID>0</InstanceID><Speed>1</Speed>", &code);
            else
                sendSOAP(transportTarget(), "AVTransport", "Pause", "<InstanceID>0</InstanceID>", &code);
            if (code != 200) lastCmdRejectMs = millis() | 1;
            pollNudge();
            notifyUI(UPDATE_PLAYBACK_STATE);
            break;
        }
        case CMD_NEXT:
            // Suppress pollingTask before the SOAP fires: art_download_in_progress=true blocks
            // the early-exit guard. Without this, pollingTask races through during the 200ms
            // vTaskDelay and fires GetPositionInfo concurrently with the Next SOAP + subsequent
            // updateTrackInfo SOAP — 3 simultaneous TCP teardowns overflow C6 pkt_rxbuff → :928.
            art_download_in_progress = true;
            sendSOAP(transportTarget(), "AVTransport", "Next", "<InstanceID>0</InstanceID>");
            vTaskDelay(pdMS_TO_TICKS(200));
            updateTrackInfo();  // sets pending_art_url → requestAlbumArt() keeps flag true
            break;

        case CMD_PREV:
            art_download_in_progress = true;  // same race fix as CMD_NEXT
            sendSOAP(transportTarget(), "AVTransport", "Previous", "<InstanceID>0</InstanceID>");
            vTaskDelay(pdMS_TO_TICKS(200));
            updateTrackInfo();
            break;

        case CMD_SET_VOLUME:
            // Volume no longer travels through commandQueue (see setVolume()).
            // Kept so a stray command still does the right thing.
            setVolume((int)cmd->value);
            break;
        case CMD_SET_DEVICE_VOLUME:
            setDeviceVolume((int)cmd->value2, (int)cmd->value);
            break;
        case CMD_CLEAR_QUEUE:
            sendSOAP(transportTarget(), "AVTransport", "RemoveAllTracksFromQueue", "<InstanceID>0</InstanceID>");
            if (xSemaphoreTake(deviceMutex, pdMS_TO_TICKS(50))) {
                dev->queueSize = 0;
                dev->totalTracks = 0;
                xSemaphoreGive(deviceMutex);
            }
            // Every other queue-mutating command notifies; without this the list
            // still showed the tracks it had just deleted.
            notifyUI(UPDATE_QUEUE);
            break;

        case CMD_SET_MUTE:
            // Same split as SetVolume above — muting a group needs SetGroupMute on the
            // coordinator, again with no <Channel>. This is the second half of #140:
            // "even muting doesn't do anything".
            refreshGroupTopology();
            if (isInMultiSpeakerGroup(dev)) {
                SonosDevice* coord = groupCoordinatorFor(dev);
                snprintf(args, sizeof(args),
                    "<InstanceID>0</InstanceID><DesiredMute>%d</DesiredMute>",
                    (int)cmd->value);
                sendSOAP(coord, "GroupRenderingControl", "SetGroupMute", args);
            } else {
                snprintf(args, sizeof(args),
                    "<InstanceID>0</InstanceID><Channel>Master</Channel><DesiredMute>%d</DesiredMute>",
                    (int)cmd->value);
                sendSOAP("RenderingControl", "SetMute", args);
            }
            if (xSemaphoreTake(deviceMutex, pdMS_TO_TICKS(50))) {
                dev->isMuted = (cmd->value == 1);
                xSemaphoreGive(deviceMutex);
            }
            break;

        // Both setters compose the COMBINED value, because that is what
        // SetPlayMode takes. Sending bare "SHUFFLE" to turn shuffle on also
        // turned repeat-all on, and sending "REPEAT_ALL" to change repeat
        // silently turned shuffle off — each control was wiping the other axis.
        case CMD_SET_SHUFFLE: {
            snprintf(args, sizeof(args),
                "<InstanceID>0</InstanceID><NewPlayMode>%s</NewPlayMode>",
                composePlayMode(cmd->value == 1, dev->repeatMode));
            sendSOAP(transportTarget(), "AVTransport", "SetPlayMode", args);
            updateTransportSettings();
            break;
        }

        case CMD_SET_REPEAT: {
            const char* rp = "NONE";
            if (cmd->value == 1) rp = "ONE";
            else if (cmd->value == 2) rp = "ALL";
            snprintf(args, sizeof(args),
                "<InstanceID>0</InstanceID><NewPlayMode>%s</NewPlayMode>",
                composePlayMode(dev->shuffleMode, rp));
            sendSOAP(transportTarget(), "AVTransport", "SetPlayMode", args);
            updateTransportSettings();
            break;
        }

        case CMD_SEEK: {
            int h = cmd->value / 3600;
            int m = (cmd->value % 3600) / 60;
            int s = cmd->value % 60;
            snprintf(args, sizeof(args),
                "<InstanceID>0</InstanceID><Unit>REL_TIME</Unit><Target>%02d:%02d:%02d</Target>",
                h, m, s);
            sendSOAP(transportTarget(), "AVTransport", "Seek", args);
            break;
        }

        case CMD_PLAY_QUEUE_ITEM: {
            Serial.printf("[CMD] PLAY_QUEUE_ITEM: track=%d | heap=%u dma=%u\n",
                (int)cmd->value,
                heap_caps_get_free_size(MALLOC_CAP_DEFAULT),
                heap_caps_get_free_size(MALLOC_CAP_DMA));
            art_download_in_progress = true;  // same race fix: suppress polling during Seek+Play+settle
            snprintf(args, sizeof(args),
                "<InstanceID>0</InstanceID><Unit>TRACK_NR</Unit><Target>%d</Target>",
                (int)cmd->value);
            sendSOAP(transportTarget(), "AVTransport", "Seek", args);
            vTaskDelay(pdMS_TO_TICKS(100));
            sendSOAP(transportTarget(), "AVTransport", "Play", "<InstanceID>0</InstanceID><Speed>1</Speed>");
            if (xSemaphoreTake(deviceMutex, pdMS_TO_TICKS(50))) {
                dev->isPlaying = true;
                dev->transportState = (uint8_t)transport_link::TS_PLAYING;
                xSemaphoreGive(deviceMutex);
            }
            vTaskDelay(pdMS_TO_TICKS(200));
            updateTrackInfo();
            break;
        }

        case CMD_SET_SLEEP_TIMER: {
            // The countdown lives in the speaker - the group's coordinator, like
            // every AVTransport call. An empty duration turns it off. Then read
            // back what it holds, so a refused or lost call does not leave the
            // panel showing a timer that is not there (issue #173).
            char dur[12];
            sleep_timer::formatDuration(dur, sizeof(dur), cmd->value);
            snprintf(args, sizeof(args),
                "<InstanceID>0</InstanceID><NewSleepTimerDuration>%s</NewSleepTimerDuration>", dur);
            sendSOAP(transportTarget(), "AVTransport", "ConfigureSleepTimer", args);
            vTaskDelay(pdMS_TO_TICKS(200));
            if (updateSleepTimer())
                Serial.printf("[SLEEP] Set %s - speaker now holds %d s\n",
                              dur[0] ? dur : "off", (int)sleepLeftAtRead);
            else
                Serial.printf("[SLEEP] Set %s - could not read it back\n", dur[0] ? dur : "off");
            break;
        }

        case CMD_UPDATE_QUEUE: {
            // Triggered by the queue screen refresh button — runs here in the network task,
            // NOT on the UI/mainAppTask thread, so SDIO cooldowns and mutex are handled properly.
            updateQueue();
            break;
        }

        default:
            break;
    }
}

// ============================================================================
// Background Tasks - Faster polling
// ============================================================================
void SonosController::networkTaskFunction(void* param) {
    SonosController* ctrl = (SonosController*)param;
    CommandRequest_t cmd;

    Serial.printf("[SONOS] Network task started\n");

    while (1) {
        // Check if shutdown requested (for OTA update)
        if (sonos_tasks_shutdown_requested) {
            Serial.println("[SONOS] Network task shutdown requested - exiting");
            ctrl->networkTaskHandle = NULL;
            vTaskDelete(NULL);
            return;
        }

        ctrl->volumePump();   // volume is not behind the FIFO and its slow commands
        if (xQueueReceive(ctrl->commandQueue, &cmd, pdMS_TO_TICKS(20))) {
            ctrl->pollNudge();   // a command means the user is here: restore the normal poll cadence
            ctrl->processCommand(&cmd);
        }
        vTaskDelay(pdMS_TO_TICKS(5));
    }
}

void SonosController::pollNudge() {
    lastActivityMs = millis() | 1;   // |1 keeps 0 reserved for "no activity yet"
    TaskHandle_t h = pollingTaskHandle;   // copy: the task can be torn down across OTA
    if (h) xTaskNotifyGive(h);
}
// Inputs for poll_policy, sampled on the polling task.
static poll_policy::Inputs pollInputs(SonosController* ctrl, SonosDevice* dev) {
    poll_policy::Inputs in;
    in.playing        = dev && dev->isPlaying;
    in.panelIdle      = ui_idle::idle();
    in.nowMs          = millis();
    in.lastActivityMs = ctrl->lastActivityMs;
    return in;
}
void SonosController::pollingTaskFunction(void* param) {
    SonosController* ctrl = (SonosController*)param;
    uint32_t tick = 0;

    Serial.printf("[SONOS] Polling task started\n");

    // Initial queue load
    vTaskDelay(pdMS_TO_TICKS(1000));
    ctrl->updateQueue();

    // Track previous URI to detect station changes
    static String previousURI = "";
    static bool s_stalled = false;   // playback position stopped advancing; see the stall block below

    while (1) {
        poll_heartbeat_ms = millis() | 1;   // every pass, including the skip branches
        // Check if shutdown requested (for OTA update)
        if (sonos_tasks_shutdown_requested) {
            Serial.println("[SONOS] Polling task shutdown requested - exiting");
            ctrl->pollingTaskHandle = NULL;
            vTaskDelete(NULL);
            return;
        }

        // Priority 3 wins network_mutex ties against the network task, so volume
        // work is also pumped from here instead of waiting to be scheduled there.
        ctrl->volumePump();
        SonosDevice* dev = ctrl->getCurrentDevice();
        {   // the UI reads link health of the transport target (the group coordinator) lock-free
            SonosDevice* tgt = ctrl->transportTarget();
            if (tgt && ctrl->devices) ctrl->transportTargetIdx = (int)(tgt - ctrl->devices);
        }
        // ── Link recovery (sonos_link_logic.h) ───────────────────────────────────
        // Gated on the transport target's monitor (the coordinator, where failures are
        // recorded), not on the selected speaker. Retries follow the 1, 2, 4, 8, 15, 30 s
        // back-off (sendSOAP refuses early polling-task calls), not a fixed 2 s hammer.
        // No NVS and no LVGL calls here: this task's stack is in PSRAM.
        {
            static int s_wifiPrev = -1;
            const int wifiNow = (WiFi.status() == WL_CONNECTED) ? 1 : 0;
            if (s_wifiPrev < 0) s_wifiPrev = wifiNow;
            if (wifiNow && !s_wifiPrev && ctrl->devices) {
                // Mid-run Wi-Fi reconnect: failures in the first WIFI_SETTLE_MS are not counted.
                const uint32_t t = millis();
                for (int i = 0; i < ctrl->deviceCount && i < MAX_SONOS_DEVICES; i++)
                    ctrl->devices[i].link.onWifiUp(t);
            }
            s_wifiPrev = wifiNow;
            SonosDevice* lk = ctrl->transportTarget();
            if (!lk) lk = dev;
            if (lk) {
                bool wasLost = false;
                if (lk->link.takeRecovered(&wasLost)) {
                    g_link_stats.reconnects.fetch_add(1);
                    Serial.printf("[LINK] recovered after %u ms\n", (unsigned)lk->link.recoveredAfterMs);
                    ctrl->pollNudge();
                    ctrl->requestVolumeRefresh();
                    if (wasLost) ctrl->updateQueue();
                    sonosEventsResync(SEV_RESYNC_OTHER);
                }
                // Independent probe of a different endpoint once the failures are corroborated
                // (2+ failures over 6+ s, 10 s apart), never while another transfer has the radio.
                if (lk->link.probeDue(millis()) && !art_download_in_progress &&
                    !clock_photo_in_progress && !lyrics_fetching) {
                    if (!ctrl->probeSpeaker(lk) && lk->link.resolveDue(millis())) {
                        // Topology through the other members, then SSDP, then a scan: runs on
                        // the internal-stack SpkSync task, which may write NVS.
                        g_link_stats.resolves.fetch_add(1);
                        Serial.println("[LINK] probe failed - asking other speakers for the topology");
                        sonosSyncRequestUrgentRefresh();
                    }
                }
                const sonos_link::State ls = lk->link.state();
                const bool linkBad = (ls == sonos_link::RECONNECTING || ls == sonos_link::LOST);
                if (linkBad && !lk->link.attemptAllowed(millis(), true)) {
                    vTaskDelay(pdMS_TO_TICKS(POLL_BASE_INTERVAL_MS));   // not due yet
                    continue;
                }
                if (dev && !dev->connected) {
                    // Not connected: the retry is one GetPositionInfo/GetTransportInfo pass.
                    // When the link is OK (first contact after boot) at most every 2 s.
                    static uint32_t s_nextIdleRetry = 0;
                    const uint32_t nowR = millis();
                    if (!linkBad && s_nextIdleRetry && (int32_t)(nowR - s_nextIdleRetry) < 0) {
                        vTaskDelay(pdMS_TO_TICKS(POLL_BASE_INTERVAL_MS));
                        continue;
                    }
                    s_nextIdleRetry = (nowR + 2000) | 1;
                    Serial.println("[SONOS] Attempting to reconnect...");
                    ctrl->updateTrackInfo();
                    if (dev->connected) Serial.println("[SONOS] Reconnected successfully!");
                }
                // Connected but RECONNECTING: the normal cycle below is the retry.
            }
        }
        // Idle back-off (include/poll_policy.h): only when nothing is playing, the panel
        // is dimmed or on the clock screen, and no command or wake for ACTIVITY_GRACE_MS.
        // Otherwise every path below is the pre-existing one.
        const bool idle_backoff = poll_policy::backoff(pollInputs(ctrl, dev));
        {
            static bool s_was_backoff = false;
            if (idle_backoff != s_was_backoff) {
                s_was_backoff = idle_backoff;
                DMA_LOG("[POLL] idle back-off %s\n", idle_backoff ? "start" : "stop");
            }
        }
        if (dev && dev->connected) {
            // ── Per-cycle DMA snapshot ────────────────────────────────────────────
            // Log DMA at the START of every poll cycle (before any SOAP fires).
            // This pinpoints exactly when/where the mystery 68KB drop occurs.
            {
                static size_t cycle_session_start = 0;
                static uint32_t cycle_count = 0;
                size_t dma_cycle = heap_caps_get_free_size(MALLOC_CAP_DMA);
                if (cycle_session_start == 0) cycle_session_start = dma_cycle;
                cycle_count++;
                int cycle_delta = (int)((long)dma_cycle - (long)cycle_session_start);
                // Log: every cycle when DMA < 60KB (danger zone), else every 20 cycles
                if (dma_cycle < 60000 || cycle_count % 20 == 0) {
                    DMA_LOG("[POLL/DMA] cycle=%u dma=%uKB session=%+dKB art_dl=%d\n",
                                  (unsigned)cycle_count,
                                  (unsigned)(dma_cycle / 1024),
                                  cycle_delta / 1024,
                                  (int)art_download_in_progress);
                }
            }
            // ── SDIO early-exit guard ─────────────────────────────────────────────
            // 500-storm early-exit was removed (caused SDIO idle → DMA clock-gate);
            // 500 protection is handled by the inside-mutex 200ms post-500 drain in art,
            // art_download_in_progress suppression during downloads, and the post-SOAP-1
            // (in_500_now) guard skipping updatePlaybackState below.
            // Watchdog on art_download_in_progress (issue #158).
            //
            // The art task sets that flag around a download and the branch below
            // skips ALL SOAPs while it is true. If a download hangs, nothing
            // clears it: the only clears live at the top of the art task's next
            // loop iteration, which a hung task never reaches. One user's log
            // showed 338 consecutive "[POLL] Skip: art_dl=1 post_dl=0
            // settling=0" lines over nine minutes with no [ART] line after the
            // flag was set - the UI frozen on the last track until they pulled
            // the plug.
            //
            // Timed here rather than at the set sites so the art task keeps its
            // SDIO/DMA timing exactly as the crash-defence layers expect. The
            // consumer notices it has been starved and takes its own poll back.
            // Art may still be mid-flight; a stale cover is a far smaller price
            // than a panel that needs a power cycle.
            {
                // Function-level statics, so they survive the polling task being
                // destroyed and recreated (OTA suspend/resume). If that happened
                // while the flag was true, a timestamp from the previous session
                // would look ancient and clear the flag on the very first check -
                // letting polling run during a genuine download, the exact thing
                // the flag exists to prevent. Re-arming whenever the gap since the
                // last check exceeds the ceiling catches it: the task was not
                // running, so it has no standing to judge how long this has held.
                static unsigned long art_flag_since = 0;
                static unsigned long art_flag_last_seen = 0;
                const unsigned long now_ms = millis();

                if (art_flag_last_seen != 0 &&
                    now_ms - art_flag_last_seen > ART_FLAG_MAX_HOLD_MS) {
                    art_flag_since = 0;          // we were not watching; start over
                }
                art_flag_last_seen = now_ms;

                if (!art_download_in_progress) {
                    art_flag_since = 0;
                } else if (art_flag_since == 0) {
                    art_flag_since = now_ms;
                } else if (now_ms - art_flag_since > ART_FLAG_MAX_HOLD_MS) {
                    Serial.printf("[POLL] art_dl held %lums (> %dms) - art task is "
                                  "stuck; resuming polling (issue #158)\n",
                                  now_ms - art_flag_since, ART_FLAG_MAX_HOLD_MS);
                    art_download_in_progress = false;
                    art_flag_since = 0;
                }
            }

            // The same watchdog for the clock photo's flag, kept SEPARATE on
            // purpose. Merging them into one timer would break both: if art
            // clears while the photo is still set, a shared art_flag_since
            // never resets and the timer then measures the wrong interval.
            // Two timers tick on the same poll cycles, so the combined ceiling
            // is max(45s, 60s), not the sum.
            {
                static unsigned long photo_flag_since = 0;
                static unsigned long photo_flag_last_seen = 0;
                const unsigned long now_ms = millis();

                // Same re-arm as above: these are function statics, so they
                // survive the polling task being destroyed and recreated across
                // OTA. A timestamp from the previous session would look ancient
                // and clear the flag on the first check, letting polling run
                // during a genuine photo download.
                if (photo_flag_last_seen != 0 &&
                    now_ms - photo_flag_last_seen > CLOCK_PHOTO_FLAG_MAX_HOLD_MS) {
                    photo_flag_since = 0;
                }
                photo_flag_last_seen = now_ms;

                if (!clock_photo_in_progress) {
                    photo_flag_since = 0;
                } else if (photo_flag_since == 0) {
                    photo_flag_since = now_ms;
                } else if (now_ms - photo_flag_since > CLOCK_PHOTO_FLAG_MAX_HOLD_MS) {
                    Serial.printf("[POLL] clock photo flag held %lums (> %dms) - "
                                  "clockBgTask is stuck; resuming polling\n",
                                  now_ms - photo_flag_since, CLOCK_PHOTO_FLAG_MAX_HOLD_MS);
                    clock_photo_in_progress = false;
                    photo_flag_since = 0;
                }
            }

            {
                bool post_download  = last_art_download_end_ms > 0 &&
                                      millis() - last_art_download_end_ms < SDIO_INTER_DOWNLOAD_MS;
                bool track_settling = last_track_change_ms > 0 &&
                                      millis() - last_track_change_ms < SDIO_TRACK_CHANGE_SETTLE_MS;

                // Art downloading (or post-download residue): skip ALL SOAPs, short sleep.
                if (art_download_in_progress || clock_photo_in_progress ||
                    post_download || track_settling) {
                    static unsigned long last_poll_skip_log = 0;
                    if (millis() - last_poll_skip_log > 2000) {
                        // photo= is in this log deliberately: the last two
                        // suppression bugs were diagnosed from this line, and
                        // without it a bench log cannot say which flag is
                        // holding polling down.
                        Serial.printf("[POLL] Skip: art_dl=%d photo=%d post_dl=%d settling=%d\n",
                            (int)art_download_in_progress, (int)clock_photo_in_progress,
                            (int)post_download, (int)track_settling);
                        last_poll_skip_log = millis();
                    }
                    vTaskDelay(pdMS_TO_TICKS(track_settling ? 1000 : POLL_BASE_INTERVAL_MS));
                    continue;
                }
            }
            // ─────────────────────────────────────────────────────────────────────

            if (idle_backoff) {
                // Idle: one GetTransportInfo; GetPositionInfo only if it says playing
                // (a start from another app). Everything after this block is unchanged.
                ctrl->updatePlaybackState();
                if (dev->isPlaying) ctrl->updateTrackInfo();
                ctrl->volumePump();
            } else {
            // Track info every cycle for instant updates when changing sources
            ctrl->updateTrackInfo();
            // Position stall: the duration is known and a newer reading, at least 700 ms after
            // the previous one, shows the same second. Playback has stopped (an external pause) or
            // froze, so GetTransportInfo is brought forward (poll_policy::transportDue).
            {
                static int s_prev_rel = -1;
                static uint32_t s_prev_read = 0;
                const uint32_t rd = dev->posReadMs;
                if (rd != 0 && rd != s_prev_read) {
                    if (s_prev_read == 0 || (uint32_t)(rd - s_prev_read) >= 700) {
                        s_stalled = dev->isPlaying && dev->durationSeconds > 0 &&
                                    s_prev_read != 0 && dev->relTimeSeconds == s_prev_rel;
                        s_prev_rel = dev->relTimeSeconds;
                        s_prev_read = rd;
                    }
                }
                if (!dev->isPlaying) { s_stalled = false; s_prev_read = 0; }
            }
            ctrl->volumePump();   // between the two mandatory SOAPs

            // ── Post-SOAP-1 guard ─────────────────────────────────────────────────
            // updateTrackInfo() calls onSonosUpdate() which may set pending_art_url
            // synchronously (same task). If a track just changed, skip GetTransportInfo
            // this cycle — its SOAP response + UPnP NOTIFY burst overlap in pkt_rxbuff.
            // Guard uses pending != last (not just isEmpty) so it clears once the art
            // task downloads and syncs them. isEmpty() never cleared → d->isPlaying stuck.
            // in_500_now: also skip GetTransportInfo when GetPositionInfo just returned
            // 500 — both SOAP responses + Sonos NOTIFYs in same cycle overflow pkt_rxbuff.
            // Timeout (10s): if art permanently fails (DMA floor), guard would fire forever
            // → updatePlaybackState() never runs → progress bar freezes. After 10s we give
            // up waiting and let GetTransportInfo through so playback state stays live.
            {
                bool in_500_now = last_transient_500_ms > 0 &&
                                  millis() - last_transient_500_ms < SDIO_STORM_COOLDOWN_MS;
                bool art_still_pending = isAlbumArtPending() &&
                                         last_track_change_ms > 0 &&
                                         millis() - last_track_change_ms < 10000;
                if (art_still_pending || in_500_now) {
                    tick++;
                    vTaskDelay(pdMS_TO_TICKS(POLL_BASE_INTERVAL_MS));
                    continue;
                }
            }

            {
                // While playing, GetTransportInfo runs every Nth cycle (include/poll_policy.h);
                // commands, wake, track changes and a state change bring it forward.
                static uint32_t s_last_transport_ms = 0;
                static uint32_t s_cycles_since_read = 0;
                static bool s_prev_playing = false;
                s_cycles_since_read++;
                poll_policy::TransportInputs ti;
                ti.playing           = dev->isPlaying;
                ti.stateChanged      = (dev->isPlaying != s_prev_playing);
                ti.nowMs             = millis();
                ti.cyclesSinceRead   = s_cycles_since_read;
                ti.lastTransportMs   = s_last_transport_ms;
                ti.lastActivityMs    = ctrl->lastActivityMs;
                ti.lastTrackChangeMs = (uint32_t)last_track_change_ms;
                ti.panelIdle         = ui_idle::idle();
                ti.positionStalled   = s_stalled;
                if (poll_policy::transportDue(ti)) {
                    if (ctrl->updatePlaybackState()) {
                        s_last_transport_ms = millis() | 1;   // |1: 0 means "none yet"
                        s_cycles_since_read = 0;
                        s_stalled = false;
                    }
                }
                s_prev_playing = dev->isPlaying;
            }
            }   // !idle_backoff

            // ── On-demand queue window fetch ──────────────────────────────────────
            // Placed here (after both mandatory SOAPs, BEFORE mid-cycle guard) so
            // it executes even during stable playback when pending==last_art_url.
            // Two triggers:
            //   (a) User opens queue screen / taps refresh → ev_queue() sets flag
            //   (b) Track number changed → auto-set below so Next Up stays current
            {
                static int lastQueuedTrackNum = -1;
                // Auto-trigger when track number changes (keeps Next Up populated)
                if (!dev->isRadioStation && dev->currentTrackNumber > 0 &&
                    dev->currentTrackNumber != lastQueuedTrackNum) {
                    int half  = SONOS_QUEUE_BATCH_SIZE / 2;
                    int start = dev->currentTrackNumber - half;
                    if (start < 0) start = 0;
                    if (dev->totalTracks > 0 && start + SONOS_QUEUE_BATCH_SIZE > dev->totalTracks)
                        start = dev->totalTracks - SONOS_QUEUE_BATCH_SIZE;
                    if (start < 0) start = 0;
                    queue_fetch_start_index = start;
                    queue_fetch_requested   = true;
                    lastQueuedTrackNum = dev->currentTrackNumber;
                }

                if (queue_fetch_requested) {
                    queue_fetch_requested = false;
                    size_t dma_now = heap_caps_get_free_size(MALLOC_CAP_DMA);
                    if (dma_now >= ART_MIN_DMA_PRE_BURST) {
                        ctrl->updateQueue(queue_fetch_start_index);
                        vTaskDelay(pdMS_TO_TICKS(SDIO_POST_QUEUE_DRAIN_MS));
                    } else {
                        // Throttled to once per 2s, like the [POLL] Skip: line above.
                        // The flag re-arms unconditionally, so once it is set with DMA
                        // below the gate this printed on EVERY 300ms cycle for the rest
                        // of the session — and free DMA sits at 38-42KB from song two
                        // onwards by design, i.e. below ART_MIN_DMA_PRE_BURST (56KB).
                        // So the steady state was ~3.3 lines/s into the USB CDC forever.
                        // The retry behaviour below is unchanged; only the log is gated.
                        static uint32_t last_defer_log_ms = 0;
                        if (millis() - last_defer_log_ms >= 2000) {
                            last_defer_log_ms = millis();
                            Serial.printf("[POLL] Queue fetch deferred: DMA too low (%uKB)\n",
                                          (unsigned)(dma_now / 1024));
                        }
                        queue_fetch_requested = true;  // retry next cycle
                    }
                }
            }

            // ── Mid-cycle guard ───────────────────────────────────────────────────
            // Skip optional SOAPs while a new track's art is still pending download.
            // Guard clears once the art task downloads and syncs pending_art_url=last_art_url.
            // Uses != last_art_url (NOT !isEmpty()): isEmpty() is true for any stream with
            // art → would block volume/transport/queue polling forever during stable playback.
            // The vTaskDelay is OUTSIDE the connected-device block (bottom of the while
            // loop), so `continue` here skips it entirely — this guard must delay itself
            // or it spins the optional-SOAP section with zero inter-cycle pause (the exact
            // SOAP storm the rest of this architecture exists to prevent). The sibling
            // guards above both delay before continuing.
            // Bounded by the same 10s window as the guard above: art abort paths leave
            // art_download_in_progress set deliberately, and isAlbumArtPending() also
            // returns true on art_mutex timeout — without a bound, either one stalls
            // volume/transport/queue polling forever.
            if ((art_download_in_progress || clock_photo_in_progress || isAlbumArtPending()) &&
                last_track_change_ms > 0 && millis() - last_track_change_ms < 10000) {
                tick++;
                vTaskDelay(pdMS_TO_TICKS(POLL_BASE_INTERVAL_MS));
                continue;
            }
            // ─────────────────────────────────────────────────────────────────────

            // ── Battery (issue #165) ─────────────────────────────────────────────
            // After the mid-cycle guard, so never alongside an art download. At most
            // one small GET per BATTERY_PROBE_SPACING_MS, and only when a speaker is
            // due: a system without portables is probed once per speaker, then never.
            if (batteryPollStep()) {
                vTaskDelay(pdMS_TO_TICKS(200));  // let the network settle, as after GetMediaInfo
            }

            // ── Sleep timer (issue #173) ─────────────────────────────────────────
            // Same slot and the same reasoning as battery: one small SOAP, never
            // alongside an art download. See sleepPollDue() for the cadence.
            if (ctrl->sleepPollDue()) {
                ctrl->sleepPollNow = false;
                ctrl->updateSleepTimer();
                vTaskDelay(pdMS_TO_TICKS(200));
            }

            // Detect station change and fetch station name immediately
            if (dev->isRadioStation && dev->currentURI != previousURI) {
                Serial.printf("[RADIO] Station changed - fetching station name immediately\n");
                ctrl->updateMediaInfo();
                previousURI = dev->currentURI;
                vTaskDelay(pdMS_TO_TICKS(200));  // Allow network to recover after GetMediaInfo
            }

            // Media info for radio (station name) periodic refresh
            if (tick % POLL_MEDIA_INFO_MODULO == 0 && dev->isRadioStation) {
                ctrl->updateMediaInfo();
                vTaskDelay(pdMS_TO_TICKS(200));
            }

            // Clear previous URI when not on radio
            if (!dev->isRadioStation && previousURI.length() > 0) {
                previousURI = "";
            }

            // Volume polling
            if (sonos_vol::elapsed(millis(), ctrl->volLastReadMs,
                                   sonosEventsHealthy() ? VOL_POLL_HEALTHY_MS : VOL_POLL_MS)) {
                ctrl->updateVolume();
            }

            // Transport settings polling
            if (tick % POLL_TRANSPORT_MODULO == 0) {
                ctrl->updateTransportSettings();
            }

            // Background queue refresh every POLL_QUEUE_MODULO cycles (60s).
            // Uses windowed fetch centred on currentTrackNumber — same window as on-demand.
            //
            // Radio no longer skips this outright (issue #198). It used to, to
            // save the ~20KB DIDL parse when there is no next-track to show -
            // but the QUEUE still exists while radio plays, and the player's
            // Next-up panel still renders from the cached copy. Clear the queue
            // in the Sonos app with a station playing and nothing ever re-read
            // it: the stale "next" sat there until the user opened the Queue
            // screen, whose refresh button fires CMD_UPDATE_QUEUE by hand. That
            // is exactly what the reporter described, including the workaround.
            //
            // So on radio we ask only for the COUNT, and do the expensive fetch
            // only when it actually moved. Costs one small SOAP a minute on a
            // path that was doing none, and keeps the DMA saving the guard was
            // added for in the usual case where nothing changed.
            if (tick % POLL_QUEUE_MODULO == 0) {
                size_t dma_now = heap_caps_get_free_size(MALLOC_CAP_DMA);
                bool   do_full = !dev->isRadioStation;

                if (dev->isRadioStation && dma_now >= ART_MIN_DMA_PRE_BURST) {
                    const int n = ctrl->queueTrackCount();
                    // -1 is "the speaker did not answer", NOT "zero tracks" -
                    // treating a busy speaker as an emptied queue would wipe a
                    // perfectly good Next-up on one dropped SOAP.
                    if (n >= 0 && n != dev->totalTracks) {
                        Serial.printf("[POLL] Queue changed under radio: %d -> %d\n",
                                      dev->totalTracks, n);
                        do_full = true;
                    }
                    vTaskDelay(pdMS_TO_TICKS(SDIO_POST_QUEUE_DRAIN_MS));
                }

                if (do_full && dma_now >= ART_MIN_DMA_PRE_BURST) {
                    int half  = SONOS_QUEUE_BATCH_SIZE / 2;
                    int start = (dev->currentTrackNumber > 0) ? (dev->currentTrackNumber - half) : 0;
                    if (start < 0) start = 0;
                    if (dev->totalTracks > 0 && start + SONOS_QUEUE_BATCH_SIZE > dev->totalTracks)
                        start = dev->totalTracks - SONOS_QUEUE_BATCH_SIZE;
                    if (start < 0) start = 0;
                    ctrl->updateQueue(start);
                    vTaskDelay(pdMS_TO_TICKS(SDIO_POST_QUEUE_DRAIN_MS));
                } else {
                    Serial.printf("[POLL] Queue poll skipped: DMA too low (%uKB < %uKB)\n",
                                  (unsigned)(dma_now / 1024), (unsigned)(ART_MIN_DMA_PRE_BURST / 1024));
                }
            }

            tick++;
        }

        if (poll_policy::backoff(pollInputs(ctrl, dev))) {
            // Idle wait; pollNudge() ends it early (command dequeued, screen woke).
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(poll_policy::IDLE_MS));
        } else {
            vTaskDelay(pdMS_TO_TICKS(POLL_BASE_INTERVAL_MS));
        }
    }
}

void SonosController::handleNetworkError(const char* msg) {
    Serial.printf("[SONOS] Error: %s\n", msg);
}

void SonosController::resetErrorCount() {
    SonosDevice* dev = getCurrentDevice();
    if (dev) dev->errorCount = 0;
}

bool SonosController::suspendTasks(bool allowForce) {
    // Request clean shutdown and WAIT for tasks to exit
    // This ensures HTTPClient destructors run and SDIO buffers are freed properly
    Serial.println("[SONOS] Requesting background tasks to stop...");
    // The events task goes first: it holds a listening socket and uses network_mutex.
    if (!sonosEventsStop(5000, allowForce)) {
        Serial.println("[SONOS] Events task still busy after 5 s - not force-deleting");
        return false;
    }
    sonos_tasks_shutdown_requested = true;

    // Wait up to 5 seconds for tasks to exit cleanly
    int wait_count = 0;
    while ((pollingTaskHandle != NULL || networkTaskHandle != NULL) && wait_count < 50) {
        vTaskDelay(pdMS_TO_TICKS(100));
        wait_count++;
    }

    // The supervisor path must never delete a task that may hold network_mutex:
    // leave the survivor alone and let the caller bring the exited task back.
    if (!allowForce && (pollingTaskHandle != NULL || networkTaskHandle != NULL)) {
        Serial.println("[SONOS] Tasks still busy after 5 s - not force-deleting");
        return false;
    }
    // Force-delete any tasks that didn't exit in time
    bool forced = false;
    if (pollingTaskHandle != NULL) {
        Serial.println("[SONOS] WARNING: Force-deleting polling task (didn't exit in time)");
        vTaskDelete(pollingTaskHandle);
        pollingTaskHandle = NULL;
        forced = true;
    }
    if (networkTaskHandle != NULL) {
        Serial.println("[SONOS] WARNING: Force-deleting network task (didn't exit in time)");
        vTaskDelete(networkTaskHandle);
        networkTaskHandle = NULL;
        forced = true;
    }

    // H-5: a force-deleted task may have died mid-sendSOAP/updateTrackInfo holding
    // deviceMutex, poisoning it (all SonosDevice access would deadlock after resumeTasks).
    // Both background tasks are now gone and no other task takes deviceMutex during the
    // OTA shutdown window, so recreate it from a clean state. (network_mutex is recreated
    // unconditionally by the OTA caller, which also covers the force-killed clock-bg task.)
    if (forced && deviceMutex != NULL) {
        vSemaphoreDelete(deviceMutex);
        deviceMutex = xSemaphoreCreateMutex();
        Serial.println("[SONOS] deviceMutex recreated after force-delete (clean state)");
    }

    Serial.println("[SONOS] ✓ Background tasks stopped, WiFi buffers freed");
    return true;
}

void SonosController::resumeTasks() {
    // Recreate tasks after failed OTA (successful OTA reboots device)
    Serial.println("[SONOS] Recreating background tasks");
    sonos_tasks_shutdown_requested = false;  // Reset shutdown flag
    // The tasks suspendTasks() waited on deleted themselves, and a self-deleted
    // task's static TCB stays on the termination list until the idle task reaps
    // it. Recreating on the same networkTaskTCB/pollingTaskTCB before that can
    // corrupt the list. Same grace lyrics.cpp (requestLyrics, ~491-503) applies.
    vTaskDelay(pdMS_TO_TICKS(LYRICS_TCB_REAP_MS));
    startTasks();  // This will recreate polling and network tasks
    Serial.println("[SONOS] ✓ Background tasks recreated");
}

// ============================================================================
// Group Management
// ============================================================================

bool SonosController::joinGroup(int deviceIndex, int coordinatorIndex) {
    if (deviceIndex < 0 || deviceIndex >= deviceCount) return false;
    if (coordinatorIndex < 0 || coordinatorIndex >= deviceCount) return false;
    if (deviceIndex == coordinatorIndex) return false;  // Can't join self

    SonosDevice* device = &devices[deviceIndex];
    SonosDevice* coordinator = &devices[coordinatorIndex];

    if (coordinator->rinconID.length() == 0) {
        Serial.println("[GROUP] Coordinator has no RINCON ID");
        return false;
    }

    // Build the x-rincon URI to join the coordinator
    char uri[128];
    snprintf(uri, sizeof(uri), "x-rincon:%s", coordinator->rinconID.c_str());

    // Send SetAVTransportURI to the device we want to join
    // This tells it to follow the coordinator's playback
    char args[256];
    snprintf(args, sizeof(args),
        "<InstanceID>0</InstanceID>"
        "<CurrentURI>%s</CurrentURI>"
        "<CurrentURIMetaData></CurrentURIMetaData>",
        uri);

    // Send to the device being joined, addressed explicitly (H-7 — no index swap).
    String resp = sendSOAP(device, "AVTransport", "SetAVTransportURI", args);

    bool success = (resp.length() > 0 && resp.indexOf("Fault") < 0);

    if (success) {
        Serial.printf("[GROUP] %s joined group with coordinator %s\n",
            device->roomName.c_str(), coordinator->roomName.c_str());

        // Update group info
        if (xSemaphoreTake(deviceMutex, pdMS_TO_TICKS(100))) {
            device->groupCoordinatorUUID = coordinator->rinconID;
            device->isGroupCoordinator = false;
            coordinator->isGroupCoordinator = true;
            xSemaphoreGive(deviceMutex);
        }

        notifyUI(UPDATE_GROUPS);
    } else {
        Serial.printf("[GROUP] Failed to join %s to group\n", device->roomName.c_str());
    }

    return success;
}

// Move a speaker into another group, taking its own group members along.
//
// The Groups screen used to offer only standalone speakers as join targets, so this case
// could not arise from the UI. Now that a speaker already in another group can be picked,
// joining just that one speaker would strand the rest of its group behind a coordinator
// that is no longer theirs. Sonos would eventually elect a replacement, but the user
// asked for the group to move, so move it.
int SonosController::joinGroupCascade(int deviceIndex, int coordinatorIndex) {
    if (deviceIndex < 0 || deviceIndex >= deviceCount) return 0;
    if (coordinatorIndex < 0 || coordinatorIndex >= deviceCount) return 0;
    if (deviceIndex == coordinatorIndex) return 0;

    // Snapshot the followers BEFORE the first join — joinGroup() rewrites the very
    // membership fields this loop reads.
    int followers[MAX_SONOS_DEVICES];
    int followerCount = 0;
    if (devices[deviceIndex].isGroupCoordinator) {
        String lead = devices[deviceIndex].rinconID;
        for (int i = 0; i < deviceCount && followerCount < MAX_SONOS_DEVICES; i++) {
            if (i == deviceIndex || i == coordinatorIndex) continue;
            if (uuidEquals(devices[i].groupCoordinatorUUID, lead)) followers[followerCount++] = i;
        }
    }

    int moved = 0;
    if (joinGroup(deviceIndex, coordinatorIndex)) moved++;

    for (int i = 0; i < followerCount; i++) {
        vTaskDelay(pdMS_TO_TICKS(150));      // same spacing as the other group SOAP loops
        if (joinGroup(followers[i], coordinatorIndex)) moved++;
    }

    if (followerCount > 0) {
        Serial.printf("[GROUP] Cascaded %d of %d speaker(s) into %s\n",
                      moved, followerCount + 1, devices[coordinatorIndex].roomName.c_str());
    }
    return moved;
}

bool SonosController::leaveGroup(int deviceIndex) {
    if (deviceIndex < 0 || deviceIndex >= deviceCount) return false;

    SonosDevice* device = &devices[deviceIndex];

    // BecomeCoordinatorOfStandaloneGroup makes the device leave its group
    // and become a standalone player. Addressed explicitly (H-7 — no index swap).
    String resp = sendSOAP(device, "AVTransport", "BecomeCoordinatorOfStandaloneGroup",
        "<InstanceID>0</InstanceID>");

    bool success = (resp.length() > 0 && resp.indexOf("Fault") < 0);

    if (success) {
        Serial.printf("[GROUP] %s left group (now standalone)\n", device->roomName.c_str());

        if (xSemaphoreTake(deviceMutex, pdMS_TO_TICKS(100))) {
            device->groupCoordinatorUUID = "";
            device->isGroupCoordinator = true;  // Standalone = coordinator of self
            device->groupMemberCount = 1;
            xSemaphoreGive(deviceMutex);
        }

        notifyUI(UPDATE_GROUPS);
    } else {
        Serial.printf("[GROUP] Failed to remove %s from group\n", device->roomName.c_str());
    }

    return success;
}

void SonosController::updateGroupInfo() {
    // Prefer the single-call topology read: one SOAP instead of one per device, and it
    // reports membership directly rather than inferring it from transport URIs. force=true
    // because the caller is an explicit user action (opening Groups, or just after a
    // join/leave) and must not be served stale data.
    if (refreshGroupTopology(/*force=*/true)) {
        notifyUI(UPDATE_GROUPS);
        return;
    }
    // Topology unavailable (older firmware, or the call failed) — fall back to the
    // original per-device inference below.
    Serial.println("[GROUP] Topology unavailable — falling back to per-device GetMediaInfo");

    // Query each device for its group coordinator
    for (int i = 0; i < deviceCount; i++) {
        SonosDevice* dev = &devices[i];

        // GetMediaInfo contains the current transport URI which tells us about grouping.
        // Addressed explicitly (H-7 — no currentDeviceIndex swap that polling could read).
        String resp = sendSOAP(dev, "AVTransport", "GetMediaInfo", "<InstanceID>0</InstanceID>");

        if (resp.length() > 0) {
            String currentURI = extractXML(resp, "CurrentURI");

            if (xSemaphoreTake(deviceMutex, pdMS_TO_TICKS(100))) {
                // Check if this device is following another (x-rincon:RINCON_xxx format)
                if (currentURI.startsWith("x-rincon:")) {
                    // Extract coordinator RINCON from URI
                    // Canonicalised for the same reason as the topology path.
                    dev->groupCoordinatorUUID = canonicalUuid(currentURI.substring(9));
                    dev->isGroupCoordinator = false;
                } else {
                    // Not following anyone - either standalone or is a coordinator
                    dev->groupCoordinatorUUID = dev->rinconID;  // Self
                    dev->isGroupCoordinator = true;
                }
                xSemaphoreGive(deviceMutex);
            }
        }

        vTaskDelay(pdMS_TO_TICKS(50));  // Small delay between queries
    }

    // Now count members for each coordinator
    for (int i = 0; i < deviceCount; i++) {
        if (devices[i].isGroupCoordinator) {
            int count = 1;  // Count self
            for (int j = 0; j < deviceCount; j++) {
                if (i != j && uuidEquals(devices[j].groupCoordinatorUUID, devices[i].rinconID)) {
                    count++;
                }
            }
            devices[i].groupMemberCount = count;
        } else {
            devices[i].groupMemberCount = 0;  // Non-coordinators don't have members
        }
    }

    notifyUI(UPDATE_GROUPS);
}

// ============================================================================
// RINCON UUID comparison — read this before touching group membership
// ----------------------------------------------------------------------------
// rinconID is stored exactly as the speaker's device description spells it
// (<UDN>uuid:RINCON_B8E937...</UDN> — uppercase). But we learn the SAME id from other
// sources that do not agree on case:
//
//   - refreshGroupTopology() lowercases its whole GetZoneGroupState response before
//     parsing, because RINCON case varies between firmwares;
//   - fetchTopologyCoordinators() in sonos_discovery.cpp lowercases too;
//   - the x-rincon: transport URI carries whatever the speaker felt like sending.
//
// Eight places across the controller and the UI decided membership with a plain
// case-sensitive String ==, e.g.
//
//     member->groupCoordinatorUUID == dev->rinconID          (ui_groups_screen.cpp)
//
// In v1.15.1 refreshGroupTopology() started storing its lowercase UUIDs directly, and
// all eight silently returned false: the group row rendered "Standalone", its member
// list came up empty, and so did "Add speakers" — the follow-up report on issue #140,
// "12 speakers, 1 group" with nothing under it.
//
// Two layers, because fixing only one leaves the trap armed:
//
//   uuidEquals()   — every membership comparison goes through it, so a future writer
//                    storing an odd casing cannot break the screens again. This is the
//                    layer that matters. Never write `a == b` on a RINCON id.
//   canonicalUuid() — normalises on the way IN, so what is stored is tidy and any code
//                    that formats a UUID into a URI gets the spelling Sonos expects.
// ============================================================================
bool SonosController::uuidEquals(const String& a, const String& b) {
    return sonos_topology::uuidEquals(a.c_str(), a.length(), b.c_str(), b.length());
}

String SonosController::canonicalUuid(const String& uuid) {
    if (uuid.length() == 0) return uuid;
    for (int i = 0; i < deviceCount; i++) {
        if (uuidEquals(devices[i].rinconID, uuid)) return devices[i].rinconID;
    }
    return uuid;   // a speaker we never discovered — keep what the topology said
}

// ============================================================================
// Group topology — one call, authoritative
// ----------------------------------------------------------------------------
// updateGroupInfo() infers grouping from each device's transport URI: one
// GetMediaInfo per device, 50ms apart, so N SOAPs for N speakers. It is also only
// ever called from the Groups screen, which means a group created in the Sonos app
// stays invisible to us until the user happens to open that screen — and the volume
// slider lives on the main screen.
//
// GetZoneGroupState returns the whole topology in a single response:
//
//   <ZoneGroup Coordinator="RINCON_A" ID="RINCON_A:1">
//     <ZoneGroupMember UUID="RINCON_A" ZoneName="Kitchen" .../>
//     <ZoneGroupMember UUID="RINCON_B" ZoneName="Lounge"  .../>
//   </ZoneGroup>
//
// so coordinator, membership and member count all come from one SOAP.
// ============================================================================
// When group membership was last read, by either path (refreshGroupTopology or
// the background speaker refresh, which parses the same payload).
static unsigned long s_group_refresh_ms = 0;

bool SonosController::refreshGroupTopology(bool force) {
    if (!devices || deviceCount == 0) return false;

    // Throttle: topology changes are rare and a stale read is harmless, but this can
    // be called from UI paths that fire repeatedly (slider drags, screen loads).
    if (!force && s_group_refresh_ms != 0 &&
        (millis() - s_group_refresh_ms) < GROUP_TOPOLOGY_TTL_MS) {
        return true;   // cached state is still fresh enough
    }

    // Goes through sendSOAP so it inherits network_mutex and the SDIO cooldowns.
    // (fetchTopologyCoordinators() in sonos_discovery.cpp issues its own raw
    // HTTPClient request and does NOT — that is the known CR-2 discovery path, and
    // is not a pattern to copy here.)
    String resp = sendSOAP("ZoneGroupTopology", "GetZoneGroupState", "");
    if (resp.length() == 0) return false;

    // Decode + parse through sonos_topology.h, which is framework-free and covered
    // by host tests (test/test_topology). Both defects fixed in v1.15.2 lived in
    // this parsing - the case-sensitive comparison and the satellite miscount - so
    // it is the part that most needed to become testable off-device.
    //
    // decodeInPlace() resolves the entity encoding and lowercases in ONE pass. The
    // four String::replace() calls it replaces were order-dependent: &amp; had to
    // run last or "&amp;lt;" double-decoded into a tag the payload never contained.
    size_t declen = sonos_topology::decodeInPlace(&resp[0], resp.length());
    return applyGroupTopology(resp.c_str(), declen) > 0;
}

int SonosController::applyGroupTopology(const char* buf, size_t declen) {
    // Reset before parsing: a speaker that has left a group must not keep stale
    // membership from the previous scan.
    if (xSemaphoreTake(deviceMutex, pdMS_TO_TICKS(200)) != pdTRUE) return 0;
    for (int i = 0; i < deviceCount; i++) {
        devices[i].isGroupCoordinator  = true;          // standalone until proven otherwise
        devices[i].groupCoordinatorUUID = devices[i].rinconID;
        devices[i].groupMemberCount    = 1;
    }

    // static, not stack: this runs on the polling task (SONOS_POLL_TASK_STACK) and
    // the network task, and this project has a history of stack-pressure faults.
    // Safe because every access below is inside the deviceMutex we now hold.
    static sonos_topology::Group  s_groups[MAX_SONOS_DEVICES];
    static sonos_topology::Slice  s_members[MAX_SONOS_DEVICES * 2];

    int unmatched = 0;
    int groups = sonos_topology::parseZoneGroups(
        buf, declen,
        s_groups,  MAX_SONOS_DEVICES,
        s_members, MAX_SONOS_DEVICES * 2);

    for (int g = 0; g < groups; g++) {
        const sonos_topology::Slice& coord = s_groups[g].coordinator;

        // Canonical spelling to STORE; the parsed slice is lowercase and is only
        // ever used for matching. See canonicalUuid() for why that matters.
        //
        // Copied through a bounded buffer, NOT String(coord.ptr): the slice points
        // into the response and is not null-terminated, so that would read to the
        // end of the whole payload and allocate it before trimming.
        char cbuf[64];
        size_t clen = coord.len < sizeof(cbuf) - 1 ? coord.len : sizeof(cbuf) - 1;
        memcpy(cbuf, coord.ptr, clen);
        cbuf[clen] = '\0';
        String coordUuid = canonicalUuid(String(cbuf));

        for (int m = 0; m < s_groups[g].memberCount; m++) {
            const sonos_topology::Slice& mem = s_members[s_groups[g].firstMember + m];
            bool matched = false;
            for (int i = 0; i < deviceCount; i++) {
                if (sonos_topology::uuidEquals(devices[i].rinconID.c_str(),
                                               devices[i].rinconID.length(),
                                               mem.ptr, mem.len)) {
                    devices[i].groupCoordinatorUUID = coordUuid;
                    devices[i].isGroupCoordinator =
                        sonos_topology::uuidEquals(mem.ptr, mem.len, coord.ptr, coord.len);
                    matched = true;
                    break;
                }
            }
            // A member we cannot place stays standalone by the reset above, so a
            // real group would render as N standalone speakers with nothing in
            // the log to say why.
            //
            // Added while chasing #140, which turned out NOT to be this - the
            // user had made a Sonos *saved group*, which is a preset and does
            // not group anything until it is applied, so the panel was right to
            // show them separate. Kept because ruling this out took a day and a
            // half of log-reading that one line would have ended: it says
            // outright whether the speaker was never discovered, or whether its
            // RINCON is spelled differently from the one topology reports.
            if (!matched) {
                char mbuf[64];
                size_t mlen = mem.len < sizeof(mbuf) - 1 ? mem.len : sizeof(mbuf) - 1;
                memcpy(mbuf, mem.ptr, mlen);
                mbuf[mlen] = '\0';
                Serial.printf("[GROUP] Unmatched member %s (coordinator %s) - "
                              "not in our %d discovered device(s)\n",
                              mbuf, coordUuid.c_str(), deviceCount);
                unmatched++;
            }
        }

        // Member count belongs on the coordinator - that is what the volume path reads.
        for (int i = 0; i < deviceCount; i++) {
            if (sonos_topology::uuidEquals(devices[i].rinconID.c_str(),
                                           devices[i].rinconID.length(),
                                           coord.ptr, coord.len)) {
                devices[i].groupMemberCount = s_groups[g].memberCount;
                break;
            }
        }
    }
    xSemaphoreGive(deviceMutex);

    s_group_refresh_ms = millis();
    Serial.printf("[GROUP] Topology refreshed: %d group(s) across %d known device(s)%s\n",
                  groups, deviceCount,
                  unmatched ? " - SOME MEMBERS UNMATCHED, see above" : "");
    pollNudge();   // the next cycle reads transport from the (possibly new) coordinator
    notifyUI(UPDATE_GROUPS);
    return groups;
}

SonosDevice* SonosController::transportTarget() {
    SonosDevice* dev = getCurrentDevice();
    if (!dev) return nullptr;
    // Same cached-topology read the volume path uses; no refresh here, because
    // this is called from the polling task on every cycle.
    return isInMultiSpeakerGroup(dev) ? groupCoordinatorFor(dev) : dev;
}

SonosDevice* SonosController::groupCoordinatorFor(SonosDevice* dev) {
    if (!dev) return nullptr;
    if (dev->isGroupCoordinator) return dev;

    // Snapshot under deviceMutex: refreshGroupTopology() reassigns this String from a
    // different task, and an Arduino String assignment reallocs — so an unlocked read
    // here can touch a freed buffer, not merely a stale one. Same class as the
    // dev->currentURI race fixed in playPlaylist()/playContainer().
    String want;
    if (xSemaphoreTake(deviceMutex, pdMS_TO_TICKS(50)) == pdTRUE) {
        want = dev->groupCoordinatorUUID;
        xSemaphoreGive(deviceMutex);
    }
    if (want.length() == 0) return dev;
    for (int i = 0; i < deviceCount; i++) {
        if (uuidEquals(devices[i].rinconID, want)) return &devices[i];
    }
    // Coordinator is a speaker we never discovered (deduped away as a stereo-pair
    // slave, or off-network). Falling back to dev keeps today's behaviour rather
    // than dropping the command.
    return dev;
}

bool SonosController::isInMultiSpeakerGroup(SonosDevice* dev) {
    if (!dev) return false;
    if (!dev->isGroupCoordinator) return true;          // we follow someone => grouped
    return dev->groupMemberCount > 1;                   // we lead others => grouped
}

int SonosController::getGroupMemberCount(int coordinatorIndex) {
    if (coordinatorIndex < 0 || coordinatorIndex >= deviceCount) return 0;

    SonosDevice* coordinator = &devices[coordinatorIndex];
    if (!coordinator->isGroupCoordinator) return 0;

    int count = 1;  // Count coordinator itself
    for (int i = 0; i < deviceCount; i++) {
        if (i != coordinatorIndex &&
            uuidEquals(devices[i].groupCoordinatorUUID, coordinator->rinconID)) {
            count++;
        }
    }
    return count;
}

bool SonosController::isDeviceInGroup(int deviceIndex, int coordinatorIndex) {
    if (deviceIndex < 0 || deviceIndex >= deviceCount) return false;
    if (coordinatorIndex < 0 || coordinatorIndex >= deviceCount) return false;

    if (deviceIndex == coordinatorIndex) return true;  // Coordinator is in own group

    SonosDevice* device = &devices[deviceIndex];
    SonosDevice* coordinator = &devices[coordinatorIndex];

    return uuidEquals(device->groupCoordinatorUUID, coordinator->rinconID);
}

// Queue tracks one at a time from a generator (Plex). The queue shape is playContainer()'s:
// pre-switch, clear, enqueue, point the transport at the queue, seek, play. Differences:
//  - Track 1 is enqueued and played first, so music starts after one SOAP, then 2..N append.
//  - A read timeout is never resent (issue #169). For track 1 the queue itself says whether it
//    landed; for later tracks queueTrackCount() is compared with the expected length, and a
//    single resend happens only when it is exactly one short.
//  - The generator runs here and may allocate, but must not touch the speaker. Callers fetch
//    everything from the media server BEFORE calling, so a server failure leaves the queue alone.
// Returns true when the first track is queued (and, with replace, playing). A later failure
// leaves a shorter queue and still returns true; callers compare queueTrackCount() to report it.
bool SonosController::playEnqueued(int count, QueueEntryFn fn, void* ctx, bool replace) {
    if (count <= 0 || !fn) return false;
    PlayLockGuard play_lock("PLEX");
    if (!play_lock.ok) return false;
    SonosDevice* dev = getCurrentDevice();
    if (!dev || !dev->connected) {
        Serial.println("[PLEX] Device not available");
        return false;
    }
    String rincon, uriNow;
    if (xSemaphoreTake(deviceMutex, pdMS_TO_TICKS(50))) {
        uriNow = dev->currentURI;
        rincon = dev->rinconID;
        xSemaphoreGive(deviceMutex);
    }
    if (rincon.length() == 0) {
        Serial.println("[PLEX] Device ID unavailable - not loading");
        return false;
    }
    const String queueArgs = String("<InstanceID>0</InstanceID><CurrentURI>x-rincon-queue:")
                           + rincon + "#0</CurrentURI><CurrentURIMetaData></CurrentURIMetaData>";
    int expected = 0;     // tracks the speaker should hold after the ones sent so far; -1 = unknown
    if (replace) {
        if (uriNow.indexOf("rincon-queue") < 0) {
            static const int preDelays[] = {200, 350, 500};
            for (int a = 0; a < 3; a++) {
                String r = sendSOAP(transportTarget(), "AVTransport", "SetAVTransportURI", queueArgs.c_str());
                if (r.length() > 0 && r.indexOf("Fault") < 0) break;
                vTaskDelay(pdMS_TO_TICKS(preDelays[a]));
            }
            vTaskDelay(pdMS_TO_TICKS(300));
        }
        sendSOAP(transportTarget(), "AVTransport", "RemoveAllTracksFromQueue", "<InstanceID>0</InstanceID>");
        vTaskDelay(pdMS_TO_TICKS(500));
    } else {
        expected = queueTrackCount();   // -1 when the speaker did not answer
    }
    int landed = 0;
    for (int i = 0; i < count; i++) {
        String uri, didl;
        if (!fn(i, uri, didl, ctx)) break;
        encodeXML(uri);
        encodeXML(didl);
        const String args = String("<InstanceID>0</InstanceID>")
                          + "<EnqueuedURI>" + uri + "</EnqueuedURI>"
                          + "<EnqueuedURIMetaData>" + didl + "</EnqueuedURIMetaData>"
                          + "<DesiredFirstTrackNumberEnqueued>" + ((replace && i == 0) ? "1" : "0")
                          + "</DesiredFirstTrackNumberEnqueued><EnqueueAsNext>0</EnqueueAsNext>";
        if (args.length() > SOAP_MAX_ARGS) {
            Serial.printf("[PLEX] Track %d too large for one SOAP - skipped\n", i + 1);
            if (i == 0) return false;
            continue;
        }
        const int want = expected >= 0 ? expected + 1 : -1;
        bool ok = false, resent = false;
        for (int attempt = 0; attempt < 3 && !ok; attempt++) {
            int soap_code = 0;
            const String resp = sendSOAP(transportTarget(), "AVTransport", "AddURIToQueue",
                                         args.c_str(), &soap_code);
            if (resp.length() > 0 && resp.indexOf("Fault") < 0) { ok = true; break; }
            if (enqueueShouldRetry(soap_code, resp)) {
                Serial.printf("[PLEX] Track %d attempt %d refused (%d)\n", i + 1, attempt + 1, soap_code);
                vTaskDelay(pdMS_TO_TICKS(400));
                continue;
            }
            // No answer: it may have landed. Ask the queue instead of sending again.
            Serial.printf("[PLEX] Track %d did not answer (%d) - checking the queue\n", i + 1, soap_code);
            if (replace && i == 0) { ok = waitForQueueToFill(SONOS_ENQUEUE_SETTLE_MS) > 0; break; }
            if (want < 0) break;
            const int n = queueTrackCount();
            if (n >= want) { ok = true; break; }
            if (n == want - 1 && !resent) { resent = true; continue; }   // did not land: one resend
            break;
        }
        if (!ok) {
            Serial.printf("[PLEX] Track %d not queued - stopping at %d\n", i + 1, landed);
            if (landed == 0) return false;
            break;
        }
        landed++;
        if (expected >= 0) expected++;
        if (replace && i == 0) {
            // Point the transport at the queue and start, then append the rest while it plays.
            vTaskDelay(pdMS_TO_TICKS(200));
            String setResp;
            for (int attempt = 0; attempt < 3; attempt++) {
                setResp = sendSOAP(transportTarget(), "AVTransport", "SetAVTransportURI", queueArgs.c_str());
                if (setResp.length() > 0 && setResp.indexOf("Fault") < 0) break;
                vTaskDelay(pdMS_TO_TICKS(400));
            }
            if (setResp.length() == 0 || setResp.indexOf("Fault") >= 0) {
                Serial.println("[PLEX] Failed to point transport at the queue");
                return false;
            }
            vTaskDelay(pdMS_TO_TICKS(100));
            sendSOAP(transportTarget(), "AVTransport", "Seek",
                     "<InstanceID>0</InstanceID><Unit>TRACK_NR</Unit><Target>1</Target>");
            vTaskDelay(pdMS_TO_TICKS(100));
            sendSOAP(transportTarget(), "AVTransport", "Play", "<InstanceID>0</InstanceID><Speed>1</Speed>");
        }
    }
    vTaskDelay(pdMS_TO_TICKS(300));
    updateTrackInfo();
    updateQueue();
    Serial.printf("[PLEX] Queued %d of %d tracks\n", landed, count);
    return landed > 0;
}
