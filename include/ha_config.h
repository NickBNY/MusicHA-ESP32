#pragma once
/**
 * Home Assistant (ESPHome native API) budgets and timings.
 *
 * Kept out of config.h so that file stays small. Framework-free: no Arduino,
 * FreeRTOS, lwIP or LVGL include, so the host tests can read these numbers.
 * The reasoning behind each value is in the design note for this feature
 * (Decision 2: SDIO/DMA safety).
 */

// TCP port of the ESPHome native API.
#define HA_PORT                    6053

// Internal (DMA-capable) memory the feature may use. The task starts only
// when free DMA >= ART_MIN_DMA_PRE_BURST + HA_DMA_BUDGET_BYTES.
#define HA_DMA_BUDGET_BYTES        8192

// A client is accepted only when free DMA >= ART_MIN_DMA_PRE_BURST + this.
#define HA_ACCEPT_DMA_MARGIN       4096

// Session buffers (PSRAM). RX also caps the frame payload size.
#define HA_RX_BUF_BYTES            1024
#define HA_TX_BUF_BYTES            1536

// Largest single send(): one TCP segment (MSS is 1436).
#define HA_TX_CHUNK_BYTES          1400

// HA task stack (PSRAM, the task never touches NVS or flash). 8 KB: the X25519
// scalar multiplication of the Noise handshake needs about 1.2 KB of stack.
#define HA_TASK_STACK_BYTES        8192

// Close a client that sends no Hello within this time.
#define HA_HELLO_TIMEOUT_MS        5000

// Close a client that sends no bytes for this long (HA pings every 20 s).
#define HA_IDLE_TIMEOUT_MS         120000

// Close a client whose owed replies stay deferred by the radio gate this long.
#define HA_DEFER_LIMIT_MS          30000

// Consecutive quiet-radio samples (1 s apart) below the art DMA floor that
// shed the feature.
#define HA_SHED_SAMPLES            3

// Back-off after a shed or a start failure.
#define HA_BACKOFF_MS              60000

// SO_RCVBUF for the mDNS UDP socket.
#define HA_MDNS_RCVBUF_BYTES       2048

// ---------------------------------------------------------------------------
// Control (commands from Home Assistant). Reasoning: design note, Decision 3.
// ---------------------------------------------------------------------------

// Command ring between the HA task and mainAppTask.
#define HA_CTL_SLOTS               8

// Fixed room slots (room_volume_N, room_name_N).
#define HA_ROOM_SLOTS              8

// Longest accepted media URL, in bytes (the ring holds one more for the NUL).
#define HA_URL_MAX                 512

// Select options: at most HA_OPT_MAX entries (rooms, favorites, recents), each
// cut at HA_OPT_LEN bytes, and at most HA_OPT_BYTES_MAX bytes of option text
// (each option counted with 2 bytes of protobuf framing) in one list frame.
// The design note said 1000; the list frame also carries about 55 bytes of
// object id, key, name and icon, and a Noise frame payload is capped at 1024
// bytes (NoiseResponder::kMaxSealPayload), so the cap is 960.
#define HA_OPT_MAX                 24
#define HA_OPT_LEN                 40
#define HA_OPT_BYTES_MAX           960

// A touch within this window keeps Home Assistant from changing the panel's
// volume, room or music selection.
#define HA_PANEL_GUARD_MS          1500

// A queued command older than this when popped is dropped.
#define HA_CMD_STALE_MS            3000

// State push cadence: fast while a command was accepted in the last
// HA_FAST_WINDOW_MS, normal otherwise.
#define HA_FAST_PUSH_MS            250
#define HA_FAST_WINDOW_MS          3000
#define HA_PUSH_MS                 1000

// Per-session command rate limit, in millitokens: burst 10, 5 per second.
#define HA_BUCKET_CAPACITY_MT      10000
#define HA_BUCKET_REFILL_MT_PER_MS 5
#define HA_BUCKET_COST_MT          1000

// Noise handshake limits: spacing between attempts, failures per window, and
// the lockout (new connections accepted and closed) after too many failures.
#define HA_HANDSHAKE_SPACING_MS    2000
#define HA_HANDSHAKE_FAIL_MAX      5
#define HA_HANDSHAKE_FAIL_WINDOW_MS 60000
#define HA_HANDSHAKE_LOCKOUT_MS    60000

// A changed select option list must stay unchanged this long, and at least
// HA_RELIST_SPACING_MS must pass since the last relist, before the client is
// closed so Home Assistant lists the entities again.
#define HA_RELIST_STABLE_MS        5000
#define HA_RELIST_SPACING_MS       60000
