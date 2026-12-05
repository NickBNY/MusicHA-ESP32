#pragma once
/**
 * UPnP (GENA) event subscription settings for Sonos speakers.
 *
 * Kept out of config.h (another workflow owns it). Framework-free: no Arduino,
 * FreeRTOS or lwIP include. The reasoning for each value is in the header of
 * src/sonos_events.cpp.
 *
 * The listener is OFF unless the user switches it on (NVS key below). A build
 * can change the default with -DSONOS_EVENTS_DEFAULT_ON=1 without editing this
 * file.
 */
#ifndef SONOS_EVENTS_DEFAULT_ON
#define SONOS_EVENTS_DEFAULT_ON      0
#endif
// NVS key (namespace "sonos", the controller's own Preferences object).
#define SONOS_EVT_NVS_KEY            "sonos_evt"
// TCP port the speakers send NOTIFY to. 3400 is the port Sonos controllers use.
#define SONOS_EVT_PORT               3400
// Optional services. AVTransport and ZoneGroupTopology NOTIFYs are several KB
// and coincide with track change and artwork, so they stay off; polling owns
// transport and track. Their parsers exist and are tested.
#define SONOS_EVT_AVTRANSPORT        0
#define SONOS_EVT_TOPOLOGY           0
// Task stack (PSRAM). The task runs HTTPClient for SUBSCRIBE, which needs more
// than the HA task's 6144 bytes.
#define SONOS_EVT_TASK_STACK_BYTES   8192
// Receive buffer for one NOTIFY (PSRAM): headers plus the body.
#define SONOS_EVT_RX_BYTES           6144
// Minimum gap between two outbound SUBSCRIBE / renew / UNSUBSCRIBE requests, so
// the speaker's initial NOTIFY never overlaps the next request.
#define SONOS_EVT_SPACING_MS         1500
// TIMEOUT requested from the speaker, seconds. Renewal is at half the grant.
#define SONOS_EVT_TIMEOUT_REQ_S      1800
// Internal (DMA-capable) memory the feature may use. The task starts only when
// free DMA >= ART_MIN_DMA_PRE_BURST + SONOS_EVT_DMA_BUDGET_BYTES.
#define SONOS_EVT_DMA_BUDGET_BYTES   6144
// A NOTIFY connection is accepted only when free DMA >= ART_MIN_DMA_PRE_BURST + this.
#define SONOS_EVT_ACCEPT_DMA_MARGIN  2048
// Consecutive quiet-radio samples (1 s apart) below the art DMA floor that shed
// the feature.
#define SONOS_EVT_SHED_SAMPLES       3
// Back-off after a shed, a start failure or a port error.
#define SONOS_EVT_BACKOFF_MS         60000
// Wi-Fi must be connected with an unchanged IP this long before subscribing.
#define SONOS_EVT_WIFI_STABLE_MS     5000
// A NOTIFY connection that does not finish its request in this time is closed.
#define SONOS_EVT_CONN_TIMEOUT_MS    3000
// Wait for network_mutex before answering a NOTIFY.
#define SONOS_EVT_REPLY_MUTEX_MS     500
// Wait for network_mutex before an outbound SUBSCRIBE / renew / UNSUBSCRIBE.
#define SONOS_EVT_REQ_MUTEX_MS       1500
// Volume poll period while every subscription is healthy (a silent
// subscription then still heals within this time).
#define SONOS_EVT_SLOW_POLL_MS       10000
