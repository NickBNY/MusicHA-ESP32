#ifndef SONOS_CONTROLLER_H
#define SONOS_CONTROLLER_H

#include <Arduino.h>
#include <WiFi.h>
#include <WiFiUdp.h>
#include <HTTPClient.h>
#include <Preferences.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "sonos_volume_logic.h"
#include "transport_link_logic.h"
#include "sonos_link_logic.h"
#include "sonos_events.h"
#include "lazy_array.h"

#define MAX_SONOS_DEVICES 32
#define QUEUE_ITEMS_MAX 50  // Keep at 50 for stable performance

// Command queue for network task
typedef enum {
    CMD_PLAY,
    CMD_PAUSE,
    CMD_NEXT,
    CMD_PREV,
    CMD_SET_VOLUME,
    CMD_SET_MUTE,
    CMD_SET_SHUFFLE,
    CMD_SET_REPEAT,
    CMD_SEEK,
    CMD_PLAY_QUEUE_ITEM,
    CMD_UPDATE_QUEUE,   // Refresh queue from network (safe: runs in network task, not UI thread)
    CMD_UPDATE_STATE,
    CMD_JOIN_GROUP,
    CMD_LEAVE_GROUP,
    CMD_SET_DEVICE_VOLUME,   // value = level, value2 = device index
    CMD_CLEAR_QUEUE,
    CMD_SET_SLEEP_TIMER      // value = seconds; 0 turns the timer off (issue #173)
} SonosCommand_e;

typedef struct {
    SonosCommand_e type;
    int32_t value;
    int32_t value2;  // Secondary value for group commands (target device index)
    uint32_t queuedMs;  // millis() | 1 when queued (postCommand); processCommand drops a stale one
} CommandRequest_t;

// UI update notifications
typedef enum {
    UPDATE_TRACK_INFO,
    UPDATE_PLAYBACK_STATE,
    UPDATE_VOLUME,
    UPDATE_TRANSPORT,
    UPDATE_QUEUE,
    UPDATE_ALBUM_ART,
    UPDATE_ERROR,
    UPDATE_GROUPS
} UIUpdateType_e;

typedef struct {
    UIUpdateType_e type;
    char message[128];
} UIUpdate_t;

struct QueueItem {
    String title;
    String artist;
    String album;
    String duration;
    int trackNumber;
    String albumArtURL;
};

struct SonosDevice {
    IPAddress ip;
    // The other half of a stereo pair. Discovery keeps one speaker per room and
    // drops its twin; this keeps the twin's address so a portable pair's second
    // battery can still be read (issue #165). 0.0.0.0 when there is none.
    IPAddress pairIP;
    String name;
    String roomName;
    String rinconID;

    // Playback state
    bool isPlaying;
    // What the speaker reported at its last GetTransportInfo (transport_link::TransportState).
    // isPlaying is exactly (transportState == TS_PLAYING); the button reads this so
    // TRANSITIONING and PAUSED are told apart.
    volatile uint8_t transportState = 0;
    // Link health of this speaker as a SOAP target, millis() | 1, 0 = never. Stamped in
    // sendSOAP (any task), read lock-free by the UI: single 32-bit words.
    volatile uint32_t lastOkMs   = 0;   // last 200 or 500 answer
    volatile uint32_t lastFailMs = 0;   // last failed attempt (not a mutex timeout)
    int volume;              // what the UI shows for the selected speaker: the GROUP volume when
                             // it is in a multi-speaker group, its own (room) volume otherwise
    int roomVolume = -1;     // this speaker's own Master volume; -1 until read or set
    int groupVolumeCache = -1;  // on a coordinator: the group volume last read or set; -1 unknown
    bool isMuted;
    bool shuffleMode;
    String repeatMode;       // "NONE", "ONE", "ALL"
    
    // Track info
    String currentTrack;
    String currentArtist;
    String currentAlbum;
    String albumArtURL;
    String relTime;          // Current position "0:02:15"
    String trackDuration;    // Total duration "0:03:47"
    int relTimeSeconds;      // Current position in seconds
    int durationSeconds;     // Total duration in seconds
    // millis() when relTimeSeconds was last written. The UI interpolates
    // between readings to move the progress bar and cue lyrics smoothly
    // (include/position_estimate.h), and for that it has to know how old a
    // reading is and whether it is new - RelTime alone cannot say, since two
    // polls 300ms apart legitimately report the same second. Written by the
    // polling task under deviceMutex, read lock-free by the UI: a single
    // 32-bit word, like every other scalar here. 0 means never read.
    volatile uint32_t posReadMs;

    // Radio station info
    bool isRadioStation;          // True if playing radio (detected by URI pattern)
    bool isLineIn;                // True if playing from line-in (x-rincon-stream: URI)
    bool hasLineIn;               // Player HAS a physical line-in (Five/Amp/Port/Beam; not One/SL)
    bool lineInKnown;             // hasLineIn came from a fetched description (false: a default,
                                  // persisted as '?' and asked again on the next refresh)
    bool isTvAudio;               // True if playing TV audio (x-sonos-htastream: URI)
    String currentURI;            // Track URI (needed for radio detection)
    String radioStationName;      // Station name from GetMediaInfo's CurrentURIMetaData
    String radioStationArtURL;    // Station logo URL (fallback when song has no art)
    String streamContent;         // Current song from r:streamContent (if available)

    // Queue
    int currentTrackNumber;
    int totalTracks;
    // Allocated on first use (lazy_array.h): only the selected speaker has a queue.
    LazyArray<QueueItem, QUEUE_ITEMS_MAX> queue;
    int queueSize;
    
    // Connection state
    bool connected;
    uint32_t lastUpdateTime;
    uint32_t errorCount;
    // Corroborated link health (slow / reconnecting / lost), see sonos_link_logic.h.
    // Written in sendSOAP and the polling task; slots are reset where they are filled.
    sonos_link::Monitor link;

    // Group info
    String groupCoordinatorUUID;  // RINCON ID of the group coordinator (empty if standalone)
    bool isGroupCoordinator;      // True if this device is the coordinator of its group
    int groupMemberCount;         // Number of members in this device's group (1 if standalone)
};

class SonosController {
private:
    // Allocated in PSRAM to preserve DMA-capable SRAM for SDIO WiFi ring buffers.
    // MAX_SONOS_DEVICES × ~3.5KB = ~112KB - too large for DMA SRAM (~160KB total free).
    SonosDevice* devices;
    int deviceCount;
    int currentDeviceIndex;
    // True while discoverDevices() or the background speaker refresh rewrites
    // devices[] (issue #165). The battery poll on the polling task reads the list
    // and has to stay out meanwhile. Set only through tryBeginScan().
    volatile bool discovering = false;

    // Sleep timer (issue #173). The speaker holds the countdown; these hold the
    // last reading of it. Written by the Sonos tasks, read by the UI - each a
    // single 32-bit word, so no lock: the worst a torn read can do is show a
    // minute that is corrected at the next second's refresh.
    volatile int32_t  sleepLeftAtRead = -1;   // seconds left when read; -1 unknown, 0 none
    volatile uint32_t sleepReadMs     = 0;    // millis() of that reading
    volatile uint32_t sleepForIp      = 0;    // the selected speaker it was read for
    volatile uint32_t sleepPolledMs   = 0;    // last GetRemainingSleepTimerDuration attempt
    volatile uint32_t sleepSetMs      = 0;    // last setSleepTimer() from the UI
    volatile bool     sleepPollNow    = true; // read at the next chance: boot, room change, sheet
    WiFiUDP udp;
    WiFiClient client;
    Preferences prefs;

    // FreeRTOS synchronization
    SemaphoreHandle_t deviceMutex;
    QueueHandle_t commandQueue;
    QueueHandle_t uiUpdateQueue;
    TaskHandle_t  networkTaskHandle;
    TaskHandle_t  pollingTaskHandle;
    StaticTask_t  networkTaskTCB;           // TCB in internal SRAM (~88 bytes)
    StaticTask_t  pollingTaskTCB;           // TCB in internal SRAM (~88 bytes)
    StackType_t*  networkTaskStack = nullptr;  // Stack in PSRAM — allocated once in startTasks()
    StackType_t*  pollingTaskStack = nullptr;  // Stack in PSRAM — allocated once in startTasks()
    
    // Internal methods
    String sendSOAP(const char* service, const char* action, const char* args);
    // H-7: explicit-target overload — addresses a specific device without mutating the
    // shared currentDeviceIndex that the polling task reads concurrently.
    // out_code, when given, receives this call's HTTP result. Use it instead of
    // lastSoapHttpCode() whenever the value decides anything - see below.
    //
    // mutexTimeoutMs: how long to wait for network_mutex; 0 means the default
    // NETWORK_MUTEX_TIMEOUT_MS. The volume pump passes 1500 so it retries rather
    // than sitting behind a long download for 5 s.
    String sendSOAP(SonosDevice* dev, const char* service, const char* action,
                    const char* args, int* out_code = nullptr, uint32_t mutexTimeoutMs = 0);
    // Why the last sendSOAP() failed. It returns an empty String for every
    // failure - a refusal by the speaker and a timeout we gave up on look
    // identical to the caller - and AddURIToQueue has to tell them apart: a 500
    // is worth retrying, a timeout must never be (issue #169).
    //
    // NOT SAFE TO READ AFTER sendSOAP() RETURNS. One shared value across the
    // three tasks that call sendSOAP(). The old comment here claimed it was safe
    // because "the code is written while the mutex is still held, and read by the
    // same task immediately on return" - but the read happens AFTER
    // xSemaphoreGive(), and that give unblocks the polling task, which runs at
    // priority 3 against mainAppTask's 1 and preempts before the caller's next
    // statement. A -11 read timeout on AddURIToQueue could therefore be replaced
    // by the poller's HTTP 500 from GetPositionInfo, making enqueueShouldRetry()
    // see 500 >= 400, retry a call that must never be retried, and enqueue the
    // favourite two or three times - the exact regression #169 exists to prevent.
    //
    // Kept for logging, where a stale value is harmless. Anything that DECIDES on
    // the code must pass out_code and read its own local.
    int last_soap_http_code = 0;

    // Waits for the queue to stop being empty, polling Browse Q:0 once a second
    // with the mutex released between calls. Returns the track count, or 0 if it
    // never filled. Only meaningful when the caller emptied the queue
    // immediately beforehand.
    int waitForQueueToFill(uint32_t timeout_ms);
    // Returns false when the device description could not be fetched or parsed,
    // in which case dev->hasLineIn is a DEFAULT (false) and not a result. Callers
    // that persist the flag must check this, or one timed-out 3s fetch is cached
    // as "this speaker has no line-in" for good. dev->lineInKnown records which
    // of the two it is (set on HTTP 200, cleared on a failed GET).
    bool getRoomName(SonosDevice* dev);
    int loadCachedDeviceList();      // appends remembered speakers after slot 0; returns how many
    // One scan/refresh at a time (discoverDevices, refreshSpeakers*). Atomic
    // test-and-set of `discovering`; endScan() clears it.
    bool tryBeginScan();
    void endScan();
    // Applies one GetZoneGroupState response (raw SOAP body) to devices[]: rooms
    // added / renamed / re-addressed / removed, then groups. Caller holds the scan
    // slot. Returns the room count, or -1 when the payload lists no rooms.
    int applySpeakerTopology(String& resp);
    // Group membership from an entity-decoded, lowercased ZoneGroupState buffer.
    // Shared by refreshGroupTopology() and the speaker refresh, which already has
    // the payload and so saves a second SOAP. Returns the group count.
    int applyGroupTopology(const char* buf, size_t len);
    // Short SSDP M-SEARCH that only collects responder addresses; never touches
    // devices[]. Returns how many were written to `out`.
    int ssdpProbe(IPAddress* out, int maxOut, uint32_t listenMs);
    // hidden/hiddenCount (optional) receive the RINCON of every bonded Sub, surround
    // and invisible pair half in the same payload (issue #211).
    int fetchTopologyCoordinators(IPAddress ip, String* coordinatorRINCONs, int maxCount,
                                  String* hidden = nullptr, int maxHidden = 0,
                                  int* hiddenCount = nullptr);
    bool fetchDevicePlayingState(SonosDevice* dev);
    int timeToSeconds(const String& time);
    void notifyUI(UIUpdateType_e type);
    bool updateSleepTimer();         // GetRemainingSleepTimerDuration -> sleepLeftAtRead
    bool sleepPollDue();

    // Task functions
    static void networkTaskFunction(void* parameter);
    static void pollingTaskFunction(void* parameter);
    void processCommand(CommandRequest_t* cmd);
    // The one place commands enter commandQueue. Refuses while the link is down and
    // stamps queuedMs so a command that waited longer than CMD_STALE_MS is dropped.
    bool postCommand(CommandRequest_t cmd);
    // ---- Volume pipeline (include/sonos_volume_logic.h) -------------------------
    // volTargets[0..MAX_SONOS_DEVICES-1] hold the per-room target of each speaker;
    // volTargets[MAX_SONOS_DEVICES] is the selected speaker's GROUP target.
    // volMutex guards the Target structs only, is taken for a few ms and never
    // across a SOAP. volumePump() sends due values, reads them back and retries;
    // it runs on the network task and on the polling task (the poller wins
    // network_mutex ties, so volume must not wait for the network task to be
    // scheduled). volPumpLock keeps the two from running it at once.
    static constexpr int VOL_GROUP_TARGET = MAX_SONOS_DEVICES;
    static constexpr uint32_t VOL_POLL_MS = 2000;       // time-based volume read of the selected speaker
    static constexpr uint32_t VOL_POLL_HEALTHY_MS = 10000;  // same, while every event subscription is healthy
    bool eventsOn = false;                               // cached NVS flag (SONOS_EVT_NVS_KEY); read by any task
    static constexpr uint32_t VOL_READBACK_MS = 400;    // read-back after the last send
    static constexpr uint32_t VOL_MUTEX_WAIT_MS = 1500; // network_mutex wait for volume SOAPs
    sonos_vol::Target volTargets[MAX_SONOS_DEVICES + 1];
    uint32_t volReadAtMs[MAX_SONOS_DEVICES + 1] = {0};  // when to read target back
    bool     volReadArmed[MAX_SONOS_DEVICES + 1] = {false};
    SemaphoreHandle_t volMutex = nullptr;
    SemaphoreHandle_t volPumpLock = nullptr;
    volatile bool volumeUrgent = false;
    volatile bool volRefreshRequested = false;
    uint32_t volRefreshAtMs = 0;                         // earliest time for the next refresh pass
    uint32_t volLastReadMs = 0;                          // last time-based poll of the selected speaker
    void (*volFailCb)(int) = nullptr;
    void volumePump();
    bool volSendTarget(int t, int value);                // one SetVolume / SetGroupVolume SOAP
    bool volReadTarget(int t, int* out, uint32_t waitMs);  // one GetVolume / GetGroupVolume SOAP (0 = default wait)
    bool volFeedReading(int t, int v, bool fromEvent, int* shown);  // onReading under volMutex; true = current
    void volApplyReading(int t, int v);                  // write an accepted reading to the device fields
    void volRefreshAll();                                // body of requestVolumeRefresh()
    int  volSelectedTarget();                            // target index the selected speaker's slider uses
    bool volTargetLocked() { return volMutex && xSemaphoreTake(volMutex, pdMS_TO_TICKS(20)) == pdTRUE; }
    void volTargetUnlock() { xSemaphoreGive(volMutex); }
    
public:
    // The HTTP status of the last SOAP request: 200, 500, or a negative
    // HTTPClient error such as HTTPC_ERROR_READ_TIMEOUT (-11). See the member.
    int lastSoapHttpCode() const { return last_soap_http_code; }

    // sendSOAP() returns "" for EVERY failure, and the HTTP code is how callers
    // tell them apart. A request that never left the panel - the network mutex
    // timed out before it was built - used to leave the PREVIOUS call's code
    // standing, so enqueueShouldRetry() judged it on an unrelated number.
    // Distinct from any HTTPClient error, which are small negatives.
    static constexpr int SOAP_NOT_SENT = -50;

    SonosController();
    ~SonosController();
    
    // Initialization
    void begin();
    void startTasks();
    
    // Discovery
    // background = true when called off the UI task (the periodic refresh): it
    // never touches LVGL and never feeds the task watchdog it is not part of.
    int discoverDevices(bool background = false);

    // ── Speaker memory ──────────────────────────────────────────────────────
    // The whole speaker list, each speaker's group and the last selection are
    // kept in NVS, so a reboot (or a speaker that is asleep at boot) no longer
    // leaves the panel with one cached room and an empty Groups screen.
    void cacheDeviceList();
    // Non-destructive refresh from ONE GetZoneGroupState call: updates names and
    // addresses, adds new rooms, drops rooms that left the system (never the
    // selected one) and re-reads groups from the same payload. No SSDP, so it is
    // cheap enough to run in the background while music plays. Asks the selected
    // speaker first, then up to two others. Returns the number of rooms, or -1
    // when none of them answered. Never empties the list.
    int refreshSpeakersFromTopology();
    // Fallback when no known speaker answers: a short SSDP probe (no listing, no
    // per-speaker fetches) finds any speaker, and the same topology call is made to
    // it. Same return convention; the list is untouched on -1.
    int refreshSpeakersViaProbe();
    // Re-select the speaker that was selected last (by RINCON, then IP) when
    // nothing is selected. Returns true when a selection exists afterwards.
    bool selectLastSelection();
    // True once the Sonos network and polling tasks have been started.
    bool tasksRunning() const { return pollingTaskHandle != nullptr; }
    String getCachedDeviceIP();
    void cacheDeviceIP(String ip);
    bool tryLoadCachedDevice();        // Try to load cached device from NVS (fast boot)
    void cacheSelectedDevice();        // Save selected device to NVS
    int getDeviceCount() { return deviceCount; }
    bool isDiscovering() const { return discovering; }
    SonosDevice* getDevice(int index);
    SonosDevice* getCurrentDevice();
    SemaphoreHandle_t getDeviceMutex() { return deviceMutex; }  // CR-1: let UI snapshot device fields under the lock
    void selectDevice(int index);
    
    // Playback control (non-blocking, queued)
    void play();
    void pause();
    void next();
    void previous();
    void seek(int seconds);
    void setShuffle(bool enable);
    void setRepeat(const char* mode);  // "NONE", "ONE", "ALL"
    void playQueueItem(int index);     // Play specific track from queue (1-based)
    void requestQueueUpdate();         // Async queue refresh (runs in network task, safe from UI thread)
    bool saveCurrentTrack(const char* playlistName = "Favorites");  // Save current track to playlist
    String browseContent(const char* objectID, int startIndex = 0, int count = 100);  // Browse ContentDirectory
    bool playURI(const char* uri, const char* metadata = "");  // Play URI with optional metadata
    bool playPlaylist(const char* playlistID, const char* title = "Playlist");  // Play a Sonos playlist by ID (e.g., "SQ:25")
    bool playContainer(const char* containerURI, const char* metadata = "");  // Play a container URI with DIDL metadata
    // Queue tracks one by one from a generator (Plex). fn(index, uri, didl, ctx) fills the raw
    // (unescaped) track URI and DIDL for track `index` (0-based) and returns false to stop.
    // replace=true clears the queue and plays track 1; false appends only.
    typedef bool (*QueueEntryFn)(int index, String& uri, String& didl, void* ctx);
    bool playEnqueued(int count, QueueEntryFn fn, void* ctx, bool replace);
    String listMusicServices();  // List available music services
    String getCurrentTrackInfo();  // Get current track URI and metadata for analysis

    // Helper methods (public for UI)
    String extractXML(const String& xml, const char* tag);
    String extractXMLRange(const String& xml, const char* tag, int rangeStart, int rangeEnd);
    String decodeHTML(String text);

    // Volume control. None of these block and none use commandQueue: the value
    // is shown at once (optimistic), a newer call before the send replaces the
    // pending one, and volumePump() sends, confirms by read-back (tolerance 2)
    // and retries once. Safe from the UI task; no SOAP happens on the caller.
    //
    // The selected speaker's volume. In a multi-speaker group this is the GROUP
    // volume (GroupRenderingControl on the coordinator); otherwise its own.
    void setVolume(int volume);
    // Volume of ONE room: the per-row sliders on Speakers, Groups and the Rooms
    // overlay, and the per-speaker ring. Always RenderingControl on that speaker,
    // also for a member of a group (it does not move the group).
    void setDeviceVolume(int deviceIndex, int volume);
    // Speakers in the selected speaker's group, coordinator first, written into
    // outIdx (indexes for getDevice()). A standalone speaker returns just itself.
    // Returns the count, at most maxN. Takes deviceMutex briefly.
    int groupMembers(int outIdx[], int maxN);
    // The selected speaker's group volume as shown (equals getVolume()).
    int groupVolume();
    // Same as setVolume() for a multi-speaker group; a single speaker falls back
    // to its own volume.
    void setGroupVolume(int volume);
    // One room's own volume. Falls back to the shown volume when not read yet and
    // the speaker is not grouped; -1 when unknown and grouped.
    int deviceVolume(int deviceIndex);
    // Where a volume change stands: VOL_PENDING until the speaker reads back the
    // value, VOL_CONFIRMED once it did, VOL_FAILED after the retry ran out.
    enum VolumeState_e { VOL_IDLE = 0, VOL_PENDING, VOL_CONFIRMED, VOL_FAILED };
    // deviceIndex -1 means the group target of the selected speaker.
    VolumeState_e volumeState(int deviceIndex);
    // millis() when that target was last confirmed; 0 if never.
    uint32_t volumeConfirmedMs(int deviceIndex = -1);
    // Called once when a change turned FAILED. target is -1 for the group target,
    // else the device index. Runs on a Sonos task: the callback must only set a
    // flag, never call LVGL.
    void setVolumeFailedCallback(void (*cb)(int target));
    // Read the group volume and every member's own volume at the next pump pass
    // (selection change, group change, a volume screen opening).
    void requestVolumeRefresh();

    // ---- UPnP event subscriptions (src/sonos_events.cpp, include/sonos_events.h) ----
    // Off by default (NVS key "sonos_evt", compile default in sonos_events_config.h).
    // With it off no task, socket or subscription exists and polling is the only
    // path. With it on, the selected group's volume changes arrive as NOTIFYs and
    // the volume poll slows to 10 s while every subscription is healthy.
    bool eventsEnabled() const { return eventsOn; }
    // Persists the flag (NVS write on the CALLER's task: call it from the UI task,
    // never from a Sonos task) and starts or stops the events task at once.
    void setEventsEnabled(bool on);
    // SEV_OFF, SEV_LISTENING, ... for a settings row. Safe from any task.
    SonosEventsState eventsState() const { return sonosEventsState(); }
    // Called by the events task for each parsed NOTIFY. Pass -1 for a value the
    // event did not carry. roomVol is that speaker's own Master volume; groupVol
    // is the group volume on its coordinator; mute is 0 or 1. Each value goes
    // through the same guard as a poll (sonos_vol::onReading, fromEvent=true), so
    // an echo of the user's own change does not move the slider. Never touches
    // LVGL or NVS; the UI hears about it through notifyUI(UPDATE_VOLUME).
    void applyVolumeEvent(int deviceIdx, int roomVol, int groupVol, int mute);
    // Empties the current queue (AVTransport::RemoveAllTracksFromQueue).
    void clearQueue();

    // Sleep timer (issue #173). Queued like every command, and sent to the
    // group's coordinator, which owns the countdown. seconds <= 0 turns it off.
    void setSleepTimer(int seconds);

    // Seconds left on the selected room's timer: 0 when none is running, -1 when
    // not known yet (just booted, or the room just changed). Safe from the UI.
    int sleepTimerRemaining();

    // Ask the speaker at the next poll rather than the next scheduled one. The
    // sleep sheet calls this as it opens, so it shows what is true now.
    void refreshSleepTimer() { sleepPollNow = true; }

    void volumeUp(int step = 5);
    void volumeDown(int step = 5);
    void setMute(bool mute);
    int getVolume();
    bool getMute();
    
    // State queries (thread-safe)
    bool updateTrackInfo();
    bool updateMediaInfo();          // Get station name for radio from GetMediaInfo
    bool updatePlaybackState();
    bool updateVolume();
    bool updateQueue(int startIndex = 0);  // startIndex: 0-based SOAP StartingIndex for windowed fetch

    // How many tracks the speaker says are in the queue, without fetching any
    // of them. Browse Q:0 with RequestedCount 0 returns TotalMatches alone, so
    // this is a small fixed-size response rather than updateQueue()'s ~20KB
    // DIDL parse. Returns -1 when the speaker did not answer.
    // Network task only - takes network_mutex via sendSOAP().
    int queueTrackCount();
    bool updateTransportSettings();
    
    // Queue access
    QueueHandle_t getCommandQueue() { return commandQueue; }
    QueueHandle_t getUIUpdateQueue() { return uiUpdateQueue; }

    // Task handles for stack monitoring
    TaskHandle_t getNetworkTaskHandle() { return networkTaskHandle; }
    TaskHandle_t getPollingTaskHandle() { return pollingTaskHandle; }
    // Ends an idle back-off wait early: stamps lastActivityMs and wakes the polling
    // task. Call when a command is dequeued or the panel wakes. Task context only
    // (never from an ISR); safe when the polling task does not exist.
    void pollNudge();
    // One GET of /xml/device_description.xml on port 1400 (a different endpoint than SOAP),
    // inside the same network_mutex and cooldown envelope as sendSOAP. Feeds
    // dev->link.onProbe(). True when the speaker answered with any HTTP code. Polling task.
    bool probeSpeaker(SonosDevice* dev);
    // ── Link health and transport truth (include/transport_link_logic.h) ─────────
    // Lock-free snapshot for the UI: word reads of the transport target (the group
    // coordinator) and of the supervisor. Safe on the LVGL task every few hundred ms.
    transport_link::LinkInputs linkSnapshot();
    bool linkDown() { return transport_link::linkDown(linkSnapshot()); }
    // True when a play/pause SOAP was refused or unanswered after ms (millis()).
    bool cmdRejectedSince(uint32_t ms) const {
        return lastCmdRejectMs != 0 && (int32_t)(lastCmdRejectMs - ms) >= 0;
    }
    // Empties the command queue and cancels wanted volumes: nothing is replayed when
    // the speaker comes back. Called on the link-down edge.
    void dropPendingCommands();
    volatile uint32_t lastCmdRejectMs = 0;
    volatile int      transportTargetIdx = -1;   // index of transportTarget(), set by the polling task
    volatile uint32_t selectedSinceMs = 0;       // millis() | 1 of the last selectDevice()
    volatile uint32_t lastActivityMs = 0;   // millis() | 1 of the last nudge; 0 = none
    
    // Error handling
    void handleNetworkError(const char* message);
    void resetErrorCount();

    // Group management
    bool joinGroup(int deviceIndex, int coordinatorIndex);   // Join device to coordinator's group

    // Join a device to a coordinator, bringing its own group with it. Plain joinGroup()
    // repoints one speaker; if that speaker was itself coordinating others, they would be
    // left following a coordinator that has moved. Returns the number of speakers moved.
    int joinGroupCascade(int deviceIndex, int coordinatorIndex);
    bool leaveGroup(int deviceIndex);                        // Remove device from its group (make standalone)
    void updateGroupInfo();                                  // Refresh group membership info for all devices
    int getGroupMemberCount(int coordinatorIndex);           // Get number of members in a group
    bool isDeviceInGroup(int deviceIndex, int coordinatorIndex);  // Check if device is in coordinator's group

    // Refresh group membership for EVERY device from a single GetZoneGroupState call.
    // updateGroupInfo() costs one GetMediaInfo per device (N SOAPs, 50ms apart); this
    // costs one, and is authoritative rather than inferred from transport URIs.
    // Throttled internally — call it freely. Returns true if the topology was parsed.
    bool refreshGroupTopology(bool force = false);

    // Compare two RINCON UUIDs. ALWAYS use this instead of ==; RINCON case is not
    // stable across the sources we read it from, and a case-sensitive compare is what
    // broke the Groups screen in v1.15.1. Allocation-free, so it is safe in render loops.
    static bool uuidEquals(const String& a, const String& b);

    // Canonical spelling of a RINCON UUID: the discovered device's own rinconID when we
    // know that speaker, else the input unchanged. Group UUIDs are stored through this so
    // the data is clean at rest; uuidEquals() is what makes reads safe regardless.
    String canonicalUuid(const String& uuid);

    // The device that owns group state for `dev` — itself when it coordinates, else the
    // coordinator it follows. Returns `dev` when the coordinator is not in our list.
    SonosDevice* groupCoordinatorFor(SonosDevice* dev);

    // Where an AVTransport command belongs. AVTransport is a coordinator-level
    // service: addressing a group MEMBER does not merely fail, SetAVTransportURI
    // makes that speaker LEAVE the group and start playing on its own. That is
    // "it removes that speaker from the sonos group and starts playing on that
    // speaker only" (issue #140).
    //
    // Reads route here too. A member reports its OWN transport state rather than
    // the group's, which is how a paused group came back showing as playing.
    //
    // Group management - joinGroup, BecomeCoordinatorOfStandaloneGroup and the
    // topology fetch - deliberately addresses one specific speaker and keeps
    // using the explicit-target sendSOAP() overload instead.
    SonosDevice* transportTarget();

    // True when dev participates in a multi-speaker group (as coordinator or member),
    // i.e. when GroupRenderingControl should be used instead of RenderingControl.
    bool isInMultiSpeakerGroup(SonosDevice* dev);

    // Task management for OTA
    // allowForce=false: never vTaskDelete a survivor; returns false if a task is still alive.
    bool suspendTasks(bool allowForce = true);  // Delete polling/network tasks for OTA (frees WiFi buffers immediately)
    void resumeTasks();   // Recreate polling/network tasks after OTA (only on failure)
};

// Link counters since boot (see sonos_link_logic.h). Lock-free snapshot, any task.
struct SonosLinkStats {
    uint32_t losses;
    uint32_t reconnects;
    uint32_t probes;
    uint32_t probe_fails;
    uint32_t resolves;
    uint32_t ignored;
};
SonosLinkStats sonosLinkStats();
// Link state of the transport target (sonos_link::State as a number, 0 = OK) and a short
// description for the UI. Read-only, any task; nothing is sent. State is 0 with no speaker.
uint8_t  sonosLinkState();
// Seconds since the first failure of the current episode, or since the last answer while
// the link is OK; 0 with no speaker or no history.
uint32_t sonosLinkAgeS();
void     sonosLinkSummary(char* buf, size_t n);
#endif // SONOS_CONTROLLER_H