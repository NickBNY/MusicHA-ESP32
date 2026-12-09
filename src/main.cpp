/**
 * ESP32-P4 Sonos Controller
 * 480x800 MIPI DSI Display with Touch
 * Modern UI matching reference design
 */

#include "ui_common.h"
#include "config.h"
#include "reboot_log.h"
#include <esp_app_desc.h>
#include "lyrics.h"
#include "clock_screen.h"
#include "clock_face.h"
#include "ui_theme.h"
#include "ui_boot_screen.h"
#include <esp_flash.h>
#include <esp_ota_ops.h>    // OTA trial-run validation
#include <esp_app_format.h> // esp_image_header_t: the declared chip revision range
#include <esp_partition.h>
#include <esp_attr.h>
#include <esp_core_dump.h>  // stored crash reporting
#include <esp_system.h>   // esp_reset_reason()
#include <hal/efuse_hal.h>  // efuse_hal_chip_revision() - silicon rev log (#203)
#include <esp_task_wdt.h>
#include "ui_fonts.h"
#include "screenshot.h"
#include "analytics.h"
#include "sonos_sync.h"
#include "sonos_sync_logic.h"
#include "net_supervisor_logic.h"
#include "net_supervisor.h"
#include "chip_rev_logic.h"
#include "esphome_api.h"
#include "favorites.h"
#include "ui_idle.h"
#include "touch_driver.h"
#include "sonos_events.h"
#if DEBUG_DMA_TELEMETRY
#include "telemetry.h"
#include "src/misc/lv_timer_private.h"   // lv_timer_t::period, for the timer census below
#endif
#if SCREEN_SIZE == 7
#include "../lib/jd9165_lcd/jd9165_panels.h"
#endif

static volatile bool sonos_started = false;  // true once Sonos tasks are running (written by deferred task, read by mainAppTask)
// Back-off between failed bring-up attempts. Written by deferredDiscoveryTask
// before it clears deferred_discovery_running, read by mainAppTask only after.
static volatile uint32_t deferred_next_try_ms = 0;
static volatile uint8_t  deferred_failures = 0;   // 0 = no back-off pending
static volatile uint32_t deferred_since = 0;  // millis() | 1 when the guard below was set
static volatile bool deferred_discovery_running = false;  // guards the one-shot deferred discovery task (issue #69)
static TaskHandle_t mainAppTaskHandle = nullptr;
static void mainAppTask(void* param);            // forward declaration — defined after loop()
static void deferredDiscoveryTask(void* param);  // forward declaration — one-shot, runs off mainAppTask

// Why the chip started. Printed on every boot because the console is USB CDC:
// the peripheral belongs to the chip, so a reset tears the port down and anything
// the panic handler printed on the way out is lost before it reaches the host. The
// serial log of a spontaneous reboot therefore shows a clean run, a dropped port,
// and a fresh boot - with no indication of what happened. This survives the reset
// and says which it was.
// ============================================================================
// OTA trial run
// ----------------------------------------------------------------------------
// The bootloader has rollback enabled (CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE),
// so a freshly flashed image boots in PENDING_VERIFY and reverts to the previous
// build unless something confirms it. The Arduino core confirms it inside
// initArduino() - before setup(), before WiFi, before the display. That only
// protects against an image too broken to reach Arduino init at all. An image
// that boots, confirms itself, and then dies in setup() is a brick that needs a
// USB cable, which is the worst outcome available to a fleet this size.
//
// verifyRollbackLater() is a weak symbol in cores/esp32/esp32-hal-misc.c.
// Overriding it to return true stops the core confirming, and hands the decision
// to loop() below.
//
// extern "C" is REQUIRED, not stylistic: the default is defined in a .c file, so
// a C++-mangled symbol would not override it. The build would link, the core
// would keep confirming during init, and this whole mechanism would be silently
// inert. Verified after building by checking firmware.map resolves the symbol to
// main.cpp.o rather than esp32-hal-misc.c.o.
// ============================================================================
static const uint32_t OTA_TRIAL_MS = 60000;   // healthy runtime before confirming

static bool s_ota_on_trial   = false;
static bool s_ota_confirmed  = false;
static uint32_t s_ota_next_try_ms = 0;

extern "C" bool verifyRollbackLater() {
    return true;   // defer to loop(); see the block comment above
}

static void beginOtaTrial() {
    const esp_partition_t* running = esp_ota_get_running_partition();
    esp_ota_img_states_t st;
    const bool known = running && esp_ota_get_state_partition(running, &st) == ESP_OK;

    // Arm unless we positively know this image is NOT on trial.
    //
    // The two failure directions are not symmetric. Confirming an image that was
    // already valid is a no-op - the call just restates that the app works. NOT
    // confirming an image that was on trial reverts a build that may be perfectly
    // fine, on every device that took the update. So an unreadable OTA state must
    // fall through to confirming, never to silence.
    if (known && st != ESP_OTA_IMG_PENDING_VERIFY) {
        return;   // definitively a normal boot, nothing on trial
    }
    if (!known) {
        Serial.println("[OTA] OTA state unreadable - arming the trial anyway (fail-safe).");
    }

    s_ota_on_trial = true;
    Serial.printf("[OTA] Image on trial from '%s'.\n",
                  running ? running->label : "unknown");
    Serial.printf("[OTA] Confirming after %us of healthy runtime; a crash or hang\n",
                  (unsigned)(OTA_TRIAL_MS / 1000));
    Serial.println("[OTA] before then rolls back to the previous build automatically.");
}

// Called from loop(). Retries on failure rather than giving up: leaving the image
// unconfirmed would roll back a build that is actually fine.
static void confirmOtaIfDue() {
    if (!s_ota_on_trial || s_ota_confirmed) return;
    uint32_t now = millis();
    if (now < OTA_TRIAL_MS || now < s_ota_next_try_ms) return;

    esp_err_t e = esp_ota_mark_app_valid_cancel_rollback();
    if (e == ESP_OK) {
        s_ota_confirmed = true;
        Serial.println("[OTA] Image confirmed good - rollback cancelled.");
    } else {
        s_ota_next_try_ms = now + 10000;    // back off, but keep trying
        Serial.printf("[OTA] Could not confirm image (%s) - retrying in 10s\n",
                      esp_err_to_name(e));
    }
}

// ============================================================================
// Stored crash reporting
// ----------------------------------------------------------------------------
// Core dumps have been enabled to flash this whole time
// (CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH, ELF format, CRC32, 64KB partition), and
// nothing has ever read one back. Every panic the firmware has taken was written
// down and then ignored.
//
// The dump is NOT erased here. It stays until the next panic overwrites it, so it
// can still be pulled off the device in full afterwards; this only surfaces its
// existence and the headline facts, which is what turns "it rebooted, no idea
// why" into something actionable from a pasted log.
// ============================================================================
static void reportStoredCoreDump() {
    size_t addr = 0, size = 0;
    if (esp_core_dump_image_get(&addr, &size) != ESP_OK) {
        return;   // ESP_ERR_NOT_FOUND: no dump stored, which is the normal case
    }

    Serial.println("[COREDUMP] *** A CRASH FROM A PREVIOUS RUN IS STORED ON THIS DEVICE ***");
    Serial.printf("[COREDUMP] %u bytes at flash offset 0x%06X\n",
                  (unsigned)size, (unsigned)addr);

    if (esp_core_dump_image_check() != ESP_OK) {
        Serial.println("[COREDUMP] Stored image fails its checksum - cannot summarise it.");
        return;
    }

    // ~1KB of stack dump inside; heap it rather than spend that on loopTask.
    esp_core_dump_summary_t* sum =
        (esp_core_dump_summary_t*)malloc(sizeof(esp_core_dump_summary_t));
    if (!sum) {
        Serial.println("[COREDUMP] Not enough heap to summarise; raw dump is still readable.");
        return;
    }

    if (esp_core_dump_get_summary(sum) == ESP_OK) {
        Serial.printf("[COREDUMP]   task   : %.16s\n", sum->exc_task);
        Serial.printf("[COREDUMP]   PC     : 0x%08X\n", (unsigned)sum->exc_pc);
        Serial.printf("[COREDUMP]   mcause : 0x%08X   mtval : 0x%08X\n",
                      (unsigned)sum->ex_info.mcause, (unsigned)sum->ex_info.mtval);
        Serial.printf("[COREDUMP]   ra     : 0x%08X   sp    : 0x%08X\n",
                      (unsigned)sum->ex_info.ra, (unsigned)sum->ex_info.sp);

        // Which firmware crashed. The dump is never erased, so without this a
        // crash stored weeks ago reads exactly like one from this morning.
        char running[APP_ELF_SHA256_SZ] = {0};
        esp_app_get_elf_sha256(running, sizeof(running));
        const bool same = strncmp((const char*)sum->app_elf_sha256, running,
                                  sizeof(running)) == 0;
        Serial.printf("[COREDUMP]   build  : %.*s - %s\n", (int)(sizeof(running) - 1),
                      (const char*)sum->app_elf_sha256,
                      same ? "this firmware" : "a DIFFERENT firmware, not this version");
    } else {
        Serial.println("[COREDUMP] Summary unavailable; the raw dump is still readable.");
    }
    free(sum);

    Serial.println("[COREDUMP] Full backtrace: read the partition and decode it against");
    Serial.println("[COREDUMP]   .pio/build/<env>/firmware.elf  (see docs/COREDUMP.md)");
}

static void logResetReason() {
    esp_reset_reason_t r = esp_reset_reason();
    const char* why;
    const char* note = "";
    switch (r) {
        case ESP_RST_POWERON:  why = "POWERON";   note = " - power applied, or the reset button"; break;
        case ESP_RST_SW:       why = "SW";        note = " - deliberate esp_restart() (OTA, settings)"; break;
        case ESP_RST_PANIC:    why = "PANIC";     note = " - CRASH: exception or assert"; break;
        case ESP_RST_INT_WDT:  why = "INT_WDT";   note = " - interrupt watchdog: ISR or critical section ran too long"; break;
        case ESP_RST_TASK_WDT: why = "TASK_WDT";  note = " - task watchdog: a subscribed task stopped feeding it"; break;
        case ESP_RST_WDT:      why = "OTHER_WDT"; note = " - another watchdog"; break;
        case ESP_RST_BROWNOUT: why = "BROWNOUT";  note = " - SUPPLY DIPPED: cable, PSU or USB port"; break;
        case ESP_RST_DEEPSLEEP: why = "DEEPSLEEP"; break;
        case ESP_RST_EXT:      why = "EXT";       note = " - external reset pin"; break;
        case ESP_RST_SDIO:     why = "SDIO";      break;
        // The table used to stop at SDIO, so everything below printed as
        // "UNKNOWN (11)" and then tripped the ABNORMALLY banner. USB is the
        // one that matters in practice: attaching the web debug console
        // resets the board through the USB-Serial-JTAG peripheral, which is
        // exactly what it is meant to do. Reporting a normal console
        // connection as a crash sent someone hunting a fault that was not
        // there (issue #140).
        case ESP_RST_USB:      why = "USB";       note = " - USB peripheral reset the chip; normal when a serial console or flasher attaches"; break;
        case ESP_RST_JTAG:     why = "JTAG";      note = " - debugger reset"; break;
        case ESP_RST_EFUSE:    why = "EFUSE";     note = " - efuse error"; break;
        case ESP_RST_PWR_GLITCH: why = "PWR_GLITCH"; note = " - SUPPLY GLITCH: cable, PSU or USB port"; break;
        case ESP_RST_CPU_LOCKUP: why = "CPU_LOCKUP"; note = " - CRASH: double exception"; break;
        default:               why = "UNKNOWN";   break;
    }
    Serial.printf("[BOOT] Reset reason: %s (%d)%s\n", why, (int)r, note);

    // Anything other than a power-on, a reset we asked for, or a host tool
    // attaching over USB/JTAG is a fault worth calling out, so it is
    // greppable in a user's pasted log.
    if (r != ESP_RST_POWERON && r != ESP_RST_SW && r != ESP_RST_EXT &&
        r != ESP_RST_USB && r != ESP_RST_JTAG) {
        Serial.println("[BOOT] *** PREVIOUS RUN ENDED ABNORMALLY ***");
    }
}

// ── Chip revision guard (#203) ──────────────────────────────────────────────
// Kept in RTC memory across a reset (random after power-on, which is cleared
// below). Set while the guard screen is being drawn: if display init aborts, the
// next boot sees it and stays serial-only instead of resetting in a loop.
static RTC_NOINIT_ATTR uint32_t s_chip_guard_marker;
static const uint32_t CHIP_GUARD_MAGIC = 0x43474431u;   // "CGD1"

// Revision range declared by the running image's header, read from flash. This
// toolchain builds the header open (0..65535), which prints as "open".
static void readImageRevRange(unsigned& minFull, unsigned& maxFull) {
    minFull = 0;
    maxFull = chiprev::REV_OPEN;
    const esp_partition_t* part = esp_ota_get_running_partition();
    esp_image_header_t hdr;
    if (part && esp_partition_read(part, 0, &hdr, sizeof(hdr)) == ESP_OK &&
        hdr.magic == ESP_IMAGE_HEADER_MAGIC) {
        minFull = hdr.min_chip_rev_full;
        maxFull = hdr.max_chip_rev_full;
    }
}

// Wrong silicon family for this image. Never returns, never restarts: a reset
// would only repeat it. Shows a message once if the display comes up.
static void chipGuardHalt(unsigned chipRev) {
    char have[12], want[24];
    chiprev::formatRev(have, sizeof(have), chipRev);
#if CONFIG_ESP32P4_SELECTS_REV_LESS_V3
    snprintf(want, sizeof(want), "v0.x and v1.x");
    const char* asset = "firmware-4inch-r3.bin";
#else
    snprintf(want, sizeof(want), "v3.x");
    const char* asset = SCREEN_SIZE == 7 ? "none for the 7 inch panel" : "firmware-4inch.bin";
#endif
    const bool attempted = s_chip_guard_marker == CHIP_GUARD_MAGIC &&
                           esp_reset_reason() != ESP_RST_POWERON;
    if (!attempted) {
        s_chip_guard_marker = CHIP_GUARD_MAGIC;
        uiFontsInit();
        lv_init();
        if (display_init()) {
            lv_obj_t* scr = lv_screen_active();
            lv_obj_set_style_bg_color(scr, lv_color_black(), 0);
            lv_obj_t* title = lv_label_create(scr);
            lv_obj_set_style_text_font(title, &font_text_32, 0);
            lv_obj_set_style_text_color(title, lv_color_white(), 0);
            lv_label_set_text(title, "Wrong firmware for this chip");
            lv_obj_align(title, LV_ALIGN_CENTER, 0, -SY(60));
            lv_obj_t* body = lv_label_create(scr);
            lv_obj_set_width(body, DISPLAY_WIDTH - SX(80));
            lv_obj_set_style_text_font(body, &font_text_20, 0);
            lv_obj_set_style_text_color(body, lv_color_white(), 0);
            lv_obj_set_style_text_align(body, LV_TEXT_ALIGN_CENTER, 0);
            lv_label_set_text_fmt(body, "This chip is %s, this image is for %s.\nInstall %s from the release page.",
                                  have, want, asset);
            lv_obj_align(body, LV_ALIGN_CENTER, 0, SY(20));
            lv_timer_handler();
            display_set_brightness(brightness_level > 0 ? brightness_level : 100);
            lv_timer_handler();
        }
        s_chip_guard_marker = 0;
    }
    for (;;) {
        Serial.printf("[CHIP] Wrong firmware: chip %s, image for %s. Install %s\n", have, want, asset);
        delay(30000);
    }
}

// "Wi-Fi not connected, restarting in N s" on the top layer while the supervisor
// counts down. mainAppTask only (LVGL is not thread-safe).
static void wifiRestartNoticeTick() {
    static lv_obj_t* notice = nullptr;
    const uint32_t secs = netSupervisorWifiRestartSecs();
    if (secs == 0) {
        if (notice) { lv_obj_delete(notice); notice = nullptr; }
        return;
    }
    if (!notice) {
        notice = lv_label_create(lv_layer_top());
        lv_obj_set_style_text_font(notice, &font_text_20, 0);
        lv_obj_set_style_text_color(notice, COL_TEXT, 0);
        lv_obj_set_style_bg_color(notice, COL_CARD, 0);
        lv_obj_set_style_bg_opa(notice, LV_OPA_COVER, 0);
        lv_obj_set_style_border_color(notice, COL_WARN, 0);
        lv_obj_set_style_border_width(notice, 2, 0);
        lv_obj_set_style_radius(notice, SY(10), 0);
        lv_obj_set_style_pad_all(notice, SY(10), 0);
        lv_obj_align(notice, LV_ALIGN_BOTTOM_MID, 0, -SY(30));
    }
    lv_label_set_text_fmt(notice, "Wi-Fi not connected, restarting in %u s", (unsigned)secs);
}

void setup() {
    Serial.begin(SERIAL_BAUD_RATE);
    delay(500);

    // Issue #164. Attaching a serial console resets the chip through the
    // USB-Serial-JTAG peripheral, and the firmware then answers by pushing its
    // whole boot banner into a CDC link the host is still bringing up. That has
    // store-faulted hw_cdc_isr_handler writing USB_SERIAL_JTAG.ep1.
    //
    // v2.0.6 moved the two LONG reports (coredump summary, reboot history) out to
    // mainAppTask at BOOT_REPORT_DELAY_MS, which removed the largest burst. What
    // is left is still nine back-to-back writes and ~600 bytes -- banner, reset
    // reason, reboot line, heap, flash ID, the two NVS settings lines, backlight
    // note -- and the first real pause in setup() is WIFI_INIT_DELAY_MS, which
    // comes after all of it and exists for SDIO timing, not for the console.
    //
    // The race is in the Arduino core's ISR and cannot be closed from here (the
    // upstream fix, arduino-esp32 #12606, is not in our pinned 3.3.8, and the
    // platform pin is blocked on the P4 linker regression). What we control is
    // how hard we hit it, so on a USB or JTAG reset -- the case where a host is
    // demonstrably mid-handshake -- give it longer to settle first. Every other
    // reset reason is unaffected, including the ordinary power-on path.
    const esp_reset_reason_t boot_reason = esp_reset_reason();
    if (boot_reason == ESP_RST_USB || boot_reason == ESP_RST_JTAG) {
        delay(BOOT_CDC_SETTLE_MS);
    }

    Serial.println("\n=== SONOS CONTROLLER ===");
    logResetReason();
    rebootLogBoot();   // why the last run ended - see reboot_log.h
    beginOtaTrial();
    Serial.printf("Free heap: %d, PSRAM: %d\n", (int)esp_get_free_heap_size(), heap_caps_get_free_size(MALLOC_CAP_SPIRAM));

    // Detect flash chip - auto-suspend only works with specific chips
    uint32_t flash_id = 0;
    esp_err_t ret = esp_flash_read_id(esp_flash_default_chip, &flash_id);

    if (ret == ESP_OK) {
        uint8_t mfg_id = (flash_id >> 16) & 0xFF;
        uint8_t capacity_id = flash_id & 0xFF;
        int flash_size_mb = (1 << capacity_id) / (1024 * 1024);

        const char* mfg_name;
        switch(mfg_id) {
            case 0x68: mfg_name = "Boya BY25Q"; break;
            case 0xC8: mfg_name = "GigaDevice GD25"; break;
            case 0x20: mfg_name = "XMC XM25"; break;
            case 0xEF: mfg_name = "Winbond W25"; break;
            case 0x1C: mfg_name = "EON EN25"; break;
            case 0xA1: mfg_name = "Fudan FM25"; break;
            default:   mfg_name = "Unknown"; break;
        }

        // Check if flash supports auto-suspend (ESP-IDF: GD25QxxE, XM25QxxC, FM25Q32)
        bool suspend_ok = (mfg_id == 0xC8 || mfg_id == 0x20 || mfg_id == 0xA1);
        Serial.printf("[FLASH] %s %dMB (0x%06X) - Auto-suspend: %s\n",
                      mfg_name, flash_size_mb, (unsigned)flash_id, suspend_ok ? "YES" : "NO");
    }

    // Silicon revision, and which revision THIS image was built for (#203).
    //
    // Logged because the failure it guards against is completely silent: a
    // pre-rev3 image on rev3 silicon is refused by the BOOTLOADER, before any
    // of our code runs, so the only symptom is a dark panel and a log with
    // nothing of ours in it. Printing both numbers means any future log answers
    // "is this board/image pair even compatible" on its first line, instead of
    // someone losing an evening to it as in #203.
    //
    // The CONFIG_* values come from the board's chip_variant: esp32-p4 ->
    // esp32p4_es (declares v1.0..v1.99), esp32-p4_r3 -> esp32p4 (v3.1..v3.99).
    // One line, one write: the USB-CDC link has crashed on log bursts (#164).
    // cfg = compile-time setting of the libs, not a measurement. req = what
    // F_CPU asked for; a request the chip family does not accept is dropped
    // and cpu shows the clock actually running (the 400 vs 360 case).
    const unsigned chip_rev = efuse_hal_chip_revision();
    unsigned img_min = 0, img_max = chiprev::REV_OPEN;
    readImageRevRange(img_min, img_max);
#if CONFIG_ESP32P4_SELECTS_REV_LESS_V3
    const bool build_rev3 = false;
#else
    const bool build_rev3 = true;
#endif
    const chiprev::Fit chip_fit = chiprev::fit(chip_rev, build_rev3,
                                               CONFIG_ESP32P4_REV_MIN_FULL, CONFIG_ESP32P4_REV_MAX_FULL);
    {
        char r[12], lo[12], hi[12], ilo[12], ihi[12];
        chiprev::formatRev(r, sizeof(r), chip_rev);
        chiprev::formatRev(lo, sizeof(lo), CONFIG_ESP32P4_REV_MIN_FULL);
        chiprev::formatRev(hi, sizeof(hi), CONFIG_ESP32P4_REV_MAX_FULL);
        chiprev::formatRev(ilo, sizeof(ilo), img_min);
        chiprev::formatRev(ihi, sizeof(ihi), img_max);
        Serial.printf("[CHIP] %s cpu %uMHz (req %lu) flash %luMHz psram %uMHz(cfg) libs %s..%s hdr %s..%s %s fit:%s\n",
                      r, (unsigned)getCpuFrequencyMhz(), (unsigned long)(F_CPU / 1000000UL),
                      (unsigned long)(ESP.getFlashChipSpeed() / 1000000UL),
                      (unsigned)(CONFIG_SPIRAM_SPEED), lo, hi, ilo, ihi,
                      build_rev3 ? "rev3-build" : "pre-rev3-build", chiprev::fitName(chip_fit));
    }
    if (chip_fit == chiprev::FIT_WARN_OUT_OF_RANGE) Serial.println("[CHIP] Warning: revision outside the range this build declares, continuing");

    // Create network mutex to serialize WiFi access (prevents SDIO buffer overflow)
    network_mutex = xSemaphoreCreateMutex();

    // Create OTA progress mutex to protect OTA state and UI updates
    ota_progress_mutex = xSemaphoreCreateMutex();

    // Initialize preferences with debug logging
    wifiPrefs.begin(NVS_NAMESPACE, false);
    wifiCredsRecover();   // finish or undo a credential write that power loss cut short
    String ssid = wifiPrefs.getString(NVS_KEY_SSID, DEFAULT_WIFI_SSID);
    String pass = wifiPrefs.getString(NVS_KEY_PASSWORD, DEFAULT_WIFI_PASSWORD);

    // Debug: Log what was loaded from NVS
    if (ssid.length() > 0) {
        Serial.printf("[WIFI] Loaded from NVS: SSID='%s' (pass length: %d)\n", ssid.c_str(), pass.length());
    } else {
        Serial.println("[WIFI] No saved credentials found in NVS, using defaults");
    }

    // Load display settings from NVS
    brightness_level = wifiPrefs.getInt(NVS_KEY_BRIGHTNESS, DEFAULT_BRIGHTNESS);
    brightness_dimmed = wifiPrefs.getInt(NVS_KEY_BRIGHTNESS_DIM, DEFAULT_BRIGHTNESS_DIM);
    autodim_timeout = wifiPrefs.getInt(NVS_KEY_AUTODIM, DEFAULT_AUTODIM_SEC);
    night_enabled      = wifiPrefs.getBool(NVS_KEY_NIGHT_ON,    (bool)DEFAULT_NIGHT_ON);
    night_from_min     = wifiPrefs.getInt(NVS_KEY_NIGHT_FROM,   DEFAULT_NIGHT_FROM);
    night_to_min       = wifiPrefs.getInt(NVS_KEY_NIGHT_TO,     DEFAULT_NIGHT_TO);
    night_level        = wifiPrefs.getInt(NVS_KEY_NIGHT_LEVEL,  BRIGHTNESS_DIM_MIN);
    night_touch_level  = wifiPrefs.getInt(NVS_KEY_NIGHT_TOUCH,  DEFAULT_NIGHT_TOUCH);
    lyrics_enabled = wifiPrefs.getBool(NVS_KEY_LYRICS, true);
    auto_update_enabled = wifiPrefs.getBool(NVS_KEY_AUTO_UPDATE, true);
    amber_shelf_clock = wifiPrefs.getBool(NVS_KEY_SHELF_CLOCK, false);
    analytics_enabled = wifiPrefs.getBool(NVS_KEY_ANALYTICS, ANALYTICS_ENABLED);
    blur_bg_enabled = wifiPrefs.getBool(NVS_KEY_BLUR_BG, true);   // #49, defaults on
    // 7" panel variant. MUST be loaded before display_init() — it selects the
    // panel init sequence and DSI timings.
    panel_variant = wifiPrefs.getInt(NVS_KEY_PANEL_VAR, PANEL_VARIANT_DEFAULT);
#if SCREEN_SIZE == 7
    panel_variant = jd9165PanelClamp(panel_variant);   // survives a shrunk registry
#else
    panel_variant = PANEL_VARIANT_DEFAULT;
#endif
    Serial.printf("[DISPLAY] Loaded settings from NVS: brightness=%d%%, dimmed=%d%%, autodim=%dsec, lyrics=%s\n",
                  brightness_level, brightness_dimmed, autodim_timeout, lyrics_enabled ? "on" : "off");

    // Load clock settings from NVS
    clock_mode           = wifiPrefs.getInt(NVS_KEY_CLOCK_MODE,    CLOCK_DEFAULT_MODE);
    clock_timeout_min    = wifiPrefs.getInt(NVS_KEY_CLOCK_TIMEOUT,  CLOCK_DEFAULT_TIMEOUT);
    clock_tz_idx         = wifiPrefs.getInt(NVS_KEY_CLOCK_TZ,       CLOCK_DEFAULT_TZ_IDX);
    clock_picsum_enabled = wifiPrefs.getBool(NVS_KEY_CLOCK_PICSUM,  (bool)CLOCK_DEFAULT_PICSUM);
    clock_refresh_min    = wifiPrefs.getInt(NVS_KEY_CLOCK_REFRESH,  CLOCK_DEFAULT_REFRESH);
    clock_bg_kw_idx      = wifiPrefs.getInt(NVS_KEY_CLOCK_KW,       CLOCK_DEFAULT_KW_IDX);
    clock_12h            = wifiPrefs.getBool(NVS_KEY_CLOCK_12H,     (bool)CLOCK_DEFAULT_12H);
    clock_style          = wifiPrefs.getInt(NVS_KEY_CLOCK_STYLE,   CLOCK_DEFAULT_STYLE);
    clockFaceMigrate();      // rewrite pre-1.11 indices (Classic was removed)
    clockFaceClampStyle();   // registry-driven: survives a face being removed by a downgrade
    // Clamp indices in case lists changed between firmware versions
    if (clock_tz_idx    < 0 || clock_tz_idx    >= CLOCK_ZONES_COUNT)   clock_tz_idx    = 0;
    // The photo list changed from 25 keywords to 13 regions when the source moved
    // from loremflickr to Bing, so an existing device very likely holds an index
    // past the end of the new list. This clamp is what catches that.
    if (clock_bg_kw_idx < 0 || clock_bg_kw_idx >= CLOCK_BG_REGION_COUNT) clock_bg_kw_idx = 0;
    clock_weather_enabled  = wifiPrefs.getBool(NVS_KEY_CLOCK_WEATHER_EN,   (bool)CLOCK_DEFAULT_WEATHER_EN);
    clock_weather_city_idx = wifiPrefs.getInt(NVS_KEY_CLOCK_WEATHER_CITY,  CLOCK_DEFAULT_WEATHER_CITY);
    // Index range: 0..CLOCK_CITY_COUNT-1 = predefined cities (0 = Auto); CLOCK_CITY_COUNT = Custom (issue #74).
    if (clock_weather_city_idx < 0 || clock_weather_city_idx > CLOCK_LOC_CUSTOM_IDX) clock_weather_city_idx = 0;
    clock_wx_fahrenheit    = wifiPrefs.getBool(NVS_KEY_CLOCK_WEATHER_FAHR, (bool)CLOCK_DEFAULT_WEATHER_FAHR);
    // Custom location override (#74) — load as String from NVS (text form, full precision),
    // then parse into the atomic float globals the bg task reads. 0.0f = unset.
    {
        String lat_s  = wifiPrefs.getString(NVS_KEY_CLOCK_WX_CUSTOM_LAT,  "");
        String lon_s  = wifiPrefs.getString(NVS_KEY_CLOCK_WX_CUSTOM_LON,  "");
        String name_s = wifiPrefs.getString(NVS_KEY_CLOCK_WX_CUSTOM_NAME, "");
        clock_custom_lat = (lat_s.length() > 0) ? lat_s.toFloat() : 0.0f;
        clock_custom_lon = (lon_s.length() > 0) ? lon_s.toFloat() : 0.0f;
        strlcpy(clock_custom_name, name_s.c_str(), sizeof(clock_custom_name));
    }
    Serial.printf("[CLOCK] mode=%d timeout=%dmin tz=%s photo=%s refresh=%dmin region=%s 12h=%s weather=%s city=%s\n",
                  clock_mode, clock_timeout_min,
                  CLOCK_ZONES[clock_tz_idx].name,
                  clock_picsum_enabled ? "on" : "off", clock_refresh_min,
                  CLOCK_BG_REGIONS[clock_bg_kw_idx].label,
                  clock_12h ? "yes" : "no",
                  clock_weather_enabled ? "on" : "off",
                  // Custom is a sentinel index one PAST the array, so it must not
                  // be dereferenced. Every other consumer special-cases it; this
                  // boot log did not, and it runs before display_init() — so the
                  // fault would present as a black screen with no diagnostic.
                  clock_weather_city_idx == CLOCK_LOC_CUSTOM_IDX
                      ? (clock_custom_name[0] ? clock_custom_name : "Custom")
                      : CLOCK_CITIES[clock_weather_city_idx].label);

    // Brightness will be set after display_init() is called
    Serial.println("[DISPLAY] ESP32-P4 uses ST7701 backlight control (no PWM needed)");

    // Wrong silicon family: stay up with a message, do not touch Wi-Fi or OTA.
    // Here, not at the [CHIP] line, because the panel variant is read from NVS
    // above and display_init() needs it. (A wrong-family image can also fault
    // before setup() runs; this catches the ones that get this far.)
    // Wrong silicon family: stay up with a message, do not touch Wi-Fi or OTA.
    // (A wrong-family image can fault before setup(); this catches the rest.)
    if (chip_fit == chiprev::FIT_REFUSE_FAMILY) chipGuardHalt(chip_rev);

    WiFi.mode(WIFI_STA);
    WiFi.setSleep(false);  // keep C6 radio always active — no modem sleep on mains-powered device

    // Mesh networks: join the STRONGEST node, not the first one heard (#196).
    //
    // arduino-esp32 defaults to WIFI_FAST_SCAN, which stops at the first AP
    // matching the SSID while walking the channels. On a mesh — several APs
    // sharing one SSID, which is the whole point of a mesh — that is whichever
    // node answers first, not the best one. A panel in a far room can sit on a
    // distant node with a weak link while a strong one is in the next room.
    // WIFI_CONNECT_AP_BY_SIGNAL has no effect at all under FAST_SCAN.
    //
    // Set ONCE, here, rather than before each WiFi.begin(). STAClass keeps
    // these as members and applies them inside connect() (STA.cpp: conf.sta.
    // scan_method / sort_method), so they are sticky and cover all five
    // begin() sites — three retry paths in this file, the OTA stall retry, and
    // the Wi-Fi setup screen. Per-call-site would mean the next begin() added
    // silently gets the old behaviour.
    //
    // Costs about a second on connect: a full scan of every channel instead of
    // stopping at the first hit. Paid once at boot, and on a reconnect that was
    // already going to be slow.
    WiFi.setScanMethod(WIFI_ALL_CHANNEL_SCAN);
    WiFi.setSortMethod(WIFI_CONNECT_AP_BY_SIGNAL);
    // ESP32-C6 WiFi initialization delay - fixes ESP-Hosted SDIO timing issues
    vTaskDelay(pdMS_TO_TICKS(WIFI_INIT_DELAY_MS));
    WiFi.begin(ssid.c_str(), pass.c_str());
    Serial.printf("[WIFI] Connecting to '%s'", ssid.c_str());
    int tries = 0;
    while (WiFi.status() != WL_CONNECTED && tries++ < WIFI_CONNECT_RETRIES) {
        vTaskDelay(pdMS_TO_TICKS(WIFI_CONNECT_TIMEOUT_MS));
        Serial.print(".");
    }
    if (WiFi.status() == WL_CONNECTED) {
        Serial.printf("\n[WIFI] Connected - IP: %s\n", WiFi.localIP().toString().c_str());
        // Start NTP sync (SNTP daemon — no HTTPS, tiny UDP packets)
        configTime(0, 0, "pool.ntp.org", "time.nist.gov");
        // Apply user-selected timezone via POSIX TZ string
        setenv("TZ", CLOCK_ZONES[clock_tz_idx].posix, 1);
        tzset();
        Serial.printf("[NTP] Sync started, TZ=%s\n", CLOCK_ZONES[clock_tz_idx].name);
    } else {
        if (ssid.length() > 0)
            Serial.println("\n[WIFI] Connection failed - restarting if it stays down (limit 2 per 6 h)");
        else
            Serial.println("\n[WIFI] Not configured - set up Wi-Fi from settings");
    }

    wifiPowerSaveLogBoot();   // one line: "[WIFI] PS: none", read back from the driver
    // === Memory map logged once at boot (post-WiFi, pre-LVGL) ===
    // Used to diagnose DMA depletion: compare to runtime [ART/*/MEM] logs.
    // DMA SRAM is the crash-critical pool — WiFi/TCP/JPEG all draw from it.
    {
        size_t dma_free    = heap_caps_get_free_size(MALLOC_CAP_DMA);
        size_t dma_total   = heap_caps_get_total_size(MALLOC_CAP_DMA);
        size_t psram_free  = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
        size_t psram_total = heap_caps_get_total_size(MALLOC_CAP_SPIRAM);
        size_t int_free    = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
        size_t int_total   = heap_caps_get_total_size(MALLOC_CAP_INTERNAL);
        size_t wifi_used   = dma_total > dma_free ? dma_total - dma_free : 0;
        Serial.println("\n=== MEMORY MAP (post-WiFi, pre-LVGL) ===");
        Serial.printf("  DMA SRAM:   %4uKB free / %4uKB total  (WiFi permanent: %uKB)\n",
                      dma_free/1024, dma_total/1024, wifi_used/1024);
        Serial.printf("  PSRAM:      %4uKB free / %4uKB total\n",
                      psram_free/1024, psram_total/1024);
        Serial.printf("  IRAM/DRAM:  %4uKB free / %4uKB total\n",
                      int_free/1024, int_total/1024);
        Serial.println("  --- DMA SRAM consumer estimates ---");
        Serial.printf("  WiFi/SDIO permanent:     ~%uKB (pkt_rxbuff, DMA descs, HMAC, LMAC)\n",
                      wifi_used/1024);
        Serial.printf("  lwIP TIME_WAIT PCBs:     0-??KB (variable; use [SOAP/DMA] logs)\n");
        Serial.printf("  Art TCP SO_RCVBUF=%uKB:   ~9KB  (during art HTTP download only)\n",
                      ART_TCP_RCVBUF/1024);
        Serial.printf("  JPEG HW decode output:   ~??KB (log [ART/pre-decode vs post-decode] MEM)\n");
        Serial.printf("  mbedTLS HTTPS session:   ~5KB  (during lyrics/clock HTTPS only)\n");
        // ART_MIN_DMA_PRE_BURST is the gate a download must actually clear.
        // ART_MIN_FREE_DMA (8KB) was printed here for years and is not a gate at
        // all -- config.h says so in as many words -- which understated the real
        // floor sevenfold to anyone diagnosing DMA depletion from a pasted log.
        Serial.printf("  Download gate:           ~%uKB (ART_MIN_DMA_PRE_BURST)\n",
                      ART_MIN_DMA_PRE_BURST/1024);
        Serial.printf("  Abort floor:             ~%uKB (ART_TCP_RCVBUF_DL_SAFETY)\n",
                      ART_TCP_RCVBUF_DL_SAFETY/1024);
        Serial.println("  --- PSRAM consumer estimates ---");
        // The 4" allocates THREE full framebuffers: buf1, buf2 and rotate_buf for
        // the PPA path. The 7" is native landscape and allocates two.
#if SCREEN_SIZE == 7
        const unsigned fb_count = 2;
#else
        const unsigned fb_count = 3;
#endif
        Serial.printf("  LVGL frame bufs: ~%uKB (%u x %ux%ux2)\n",
                      fb_count*DISPLAY_WIDTH*DISPLAY_HEIGHT*2/1024,
                      fb_count, DISPLAY_WIDTH, DISPLAY_HEIGHT);
        // Derived, not remembered: this said "~230KB (2 slots x 240x240x2)" while
        // art is decoded at ART_PX -- 420 on the 4", 525 on the 7" -- so the true
        // figure was three to four times larger.
        Serial.printf("  Art LRU cache:   ~%uKB (2 slots x %ux%ux2)\n",
                      (unsigned)(2*ART_PX*ART_PX*2/1024), (unsigned)ART_PX, (unsigned)ART_PX);
        Serial.printf("  Art task stack:    %uKB\n", ART_TASK_STACK_SIZE/1024);
        Serial.printf("  Art download buf:  %uKB max (alloc+free per download)\n",
                      ART_MAX_DOWNLOAD_SIZE/1024);
        // mainAppTask is the ONLY task on an internal stack, and deliberately so:
        // NVS writes assert if the calling task's stack is in cache-mapped PSRAM.
        // The other four are static PSRAM allocations, which is the whole reason
        // there is DMA SRAM headroom for SDIO at all. Listing them under "Internal
        // SRAM" implied five tasks competing for the crash-critical pool, which is
        // the opposite of the truth.
        Serial.println("  --- Task stacks ---");
        Serial.printf("  mainAppTask: %uKB (internal SRAM — NVS-write safe)\n",
                      MAIN_APP_TASK_STACK/1024);
        Serial.printf("  PSRAM stacks: SonosPoll %uKB  SonosNet %uKB  Lyrics %uKB  ClockBG %uKB\n",
                      SONOS_POLL_TASK_STACK/1024, SONOS_NET_TASK_STACK/1024,
                      LYRICS_TASK_STACK/1024, CLOCK_BG_TASK_STACK/1024);
        Serial.println("=========================================\n");
    }

    // Wire the Latin-1 / Latin-Ext-A fallbacks onto the text fonts. Must run before
    // any screen is built, since builders capture &font_text_* at creation time —
    // and before lv_init(), because LV_FONT_DEFAULT now points at font_text_16 and
    // the default theme captures that pointer while initialising.
    uiFontsInit();
    lv_init();
    if (!display_init()) { Serial.println("Display FAIL"); while(1) delay(1000); }
    if (!touch_init()) { Serial.println("Touch FAIL"); while(1) delay(1000); }

    // Initialize hardware watchdog timer - auto-reboot if system hangs
    esp_task_wdt_config_t wdt_config = {
        .timeout_ms = WATCHDOG_TIMEOUT_SEC * 1000,
        .idle_core_mask = 0,  // Don't watch idle tasks
        .trigger_panic = true // Reboot on timeout
    };
    esp_task_wdt_reconfigure(&wdt_config);
    // mainAppTask registers itself with the watchdog on startup (not loopTask — it becomes idle)
    Serial.printf("[WDT] Watchdog configured: %d sec timeout\n", WATCHDOG_TIMEOUT_SEC);

    // Panel confirmation. After touch (I2C, so it works regardless of what the
    // LCD is doing - that is what makes a blind confirmation possible) and after
    // the watchdog is configured, since this can block setup() for ~20s. Runs
    // before the UI is built.
    runPanelWizard();

    // Set initial brightness
    setBrightness(brightness_level);
    Serial.printf("[DISPLAY] Initial brightness: %d%%\n", brightness_level);

    // Amber boot sequence (design artboard 1a). Owns the screen, the progress
    // hairline and the four subsystem check lines; see ui_boot_screen.h.
    bootScreenCreate();
    bootScreenProgress(10);  // Initial display

    // The display is up by definition — this is the first thing drawn on it.
    bootScreenCheck(BOOT_CHECK_DISPLAY, DISPLAY_MODEL);

    // Wi-Fi resolved before the panel existed, so its line can land straight
    // away, carrying the SSID and signal it actually got rather than a tick.
    {
        char wifi_val[80];
        const bool wifi_ok = (WiFi.status() == WL_CONNECTED);
        if (wifi_ok)
            snprintf(wifi_val, sizeof(wifi_val), "%s · %d dBm",
                     WiFi.SSID().c_str(), (int)WiFi.RSSI());
        else
            snprintf(wifi_val, sizeof(wifi_val), "%s",
                     ssid.length() ? "Not connected" : "Not configured");
        bootScreenCheck(BOOT_CHECK_WIFI, wifi_val, wifi_ok);
    }

    // Add global touch callback for screen wake
    lv_display_add_event_cb(lv_display_get_default(), [](lv_event_t* e) {
        if (lv_event_get_code(e) == LV_EVENT_PRESSED) {
            resetScreenTimeout();
        }
    }, LV_EVENT_PRESSED, NULL);

    bootScreenProgress(20);  // Callbacks ready

    // Initialize lyrics PSRAM buffer before creating screens
    initLyrics();

    // Resolve the saved player theme BEFORE the first build — createMainScreen()
    // dispatches to the active theme's builder. Clamps stale/invalid indices.
    themeMigrate();   // rewrite pre-1.16 indices (Ambient was removed)
    themeLoad();

    createMainScreen();
    playbackPositionInit();   // the timer that keeps the progress bar moving
    bootScreenProgress(35);

    createDevicesScreen();
    bootScreenProgress(45);

    createQueueScreen();
    bootScreenProgress(55);

    createSettingsScreen();
    bootScreenProgress(65);

    createDisplaySettingsScreen();
    bootScreenProgress(70);

    createWiFiScreen();
    bootScreenProgress(75);

    createOTAScreen();
    bootScreenProgress(80);

    // Hand the wordmark over to the check list here rather than at the first
    // check. The display check resolves within milliseconds of the panel coming
    // up, so revealing on it meant the wordmark flashed past; the screens above
    // take long enough to build that it now gets a proper couple of seconds.
    bootScreenReveal();

    // =========================================================================
    // BOOT OTA FAST PATH — before any background tasks start
    // =========================================================================
    // If ev_install_update() saved a URL to NVS and restarted, run the OTA
    // download RIGHT HERE, before art/Sonos/lyrics tasks are created.
    //
    // Why this matters (DMA budget):
    //   With tasks running: ~105KB DMA free → TLS uses ~71KB → ~34KB post-TLS
    //     → SDIO RX pool + AES alignment + Update.begin() all fight over 34KB → crash
    //   At this boot point: ~125KB DMA free → TLS uses ~71KB → ~54KB post-TLS
    //     → plenty of headroom for SDIO (~16KB) + AES + Update.begin() (~6KB)
    //
    // PSRAM is irrelevant: flash writes and TLS buffers use DMA SRAM only.
    // wifiPrefs is already open (read-write) from setup() — no new handle needed.
    //
    // If OTA is pending but the initial WiFi connect timed out, wait up to 30 extra seconds.
    // Some routers/channels take 30–40s to assign an IP — the 20s initial window can be too short.
    // We must NOT call triggerPendingOTA() without WiFi — it would silently fail and clear the URL.
    if (wifiPrefs.getBool(NVS_KEY_OTA_PENDING, false) && WiFi.status() != WL_CONNECTED) {
        Serial.println("[OTA] Boot OTA pending — waiting for WiFi...");
        char ota_msg[96];
        snprintf(ota_msg, sizeof(ota_msg), "Waiting for WiFi: %s ...", ssid.c_str());
        bootScreenStatus(ota_msg);
        int ota_wifi_tries = 0;
        while (WiFi.status() != WL_CONNECTED && ota_wifi_tries++ < 120) {  // up to 60s extra
            vTaskDelay(pdMS_TO_TICKS(500));
            // At 15s: if still not connected, disconnect and retry WiFi.begin()
            // Handles SDIO/C6 re-init stall after OTA firmware flash + restart
            if (ota_wifi_tries == 30) {
                Serial.println("[OTA] WiFi stalled — retrying WiFi.begin()");
                snprintf(ota_msg, sizeof(ota_msg), "Retrying WiFi: %s ...", ssid.c_str());
                bootScreenStatus(ota_msg);
                WiFi.disconnect();
                vTaskDelay(pdMS_TO_TICKS(WIFI_INIT_DELAY_MS));
                WiFi.setSleep(false);   // never Wi-Fi power save
                WiFi.begin(ssid.c_str(), pass.c_str());
            }
        }
        if (WiFi.status() == WL_CONNECTED) {
            Serial.printf("[OTA] WiFi connected — IP: %s\n", WiFi.localIP().toString().c_str());
            configTime(0, 0, "pool.ntp.org", "time.nist.gov");
            setenv("TZ", CLOCK_ZONES[clock_tz_idx].posix, 1);
            tzset();
        } else {
            Serial.println("[OTA] WiFi still not connected after 60s — skipping boot OTA");
            wifiPrefs.putBool(NVS_KEY_OTA_PENDING, false);  // clear flag to avoid infinite reboot loop
        }
        bootScreenStatus(nullptr);
    }
    if (WiFi.status() == WL_CONNECTED && wifiPrefs.getBool(NVS_KEY_OTA_PENDING, false)) {
        wifiPrefs.putBool(NVS_KEY_OTA_PENDING, false);  // clear immediately — prevent reboot loops
        Serial.printf("[OTA] Boot OTA: %d bytes DMA free (pre-task)\n",
                      heap_caps_get_free_size(MALLOC_CAP_DMA));
        esp_task_wdt_add(NULL);  // subscribe loopTask — performOTAUpdate() calls esp_task_wdt_reset()
                                 // which spams "task not found" errors if the calling task isn't subscribed
        triggerPendingOTA();  // loads saved URL → performOTAUpdate() → ESP.restart() on success
        // If we reach here, all download retries failed (otaRecovery() was called).
        // Restart to return to normal operation; NVS_KEY_OTA_PENDING is already false.
        rebootNoteCause(reboot_log::CAUSE_OTA_FAILED);
        vTaskDelay(pdMS_TO_TICKS(5000));  // let user read the error message
        // Backlight off before every restart in this file: between the reset and
        // the boot screen's first paint the LCD controller shows its power-on
        // state, a flat blue field (ui_general_screen.cpp:286-291).
        display_set_brightness(0);
        vTaskDelay(pdMS_TO_TICKS(100));
        ESP.restart();
    }

    createSourcesScreen();
    bootScreenProgress(83);

    createGroupsScreen();
    createGeneralScreen();
    createClockScreen();
    createClockSettingsScreen();
    bootScreenProgress(85);

    art_mutex = xSemaphoreCreateMutex();
    createArtTask();  // PSRAM stack — frees 20KB internal SRAM for SDIO/WiFi DMA
    bootScreenProgress(90);

    sonos.begin();
    netSupervisorBegin();   // after the reboot log, before mainAppTask exists
    bootScreenProgress(95);

    if (WiFi.status() != WL_CONNECTED) {
        Serial.println("[SONOS] WiFi not connected at boot - deferring discovery");
    } else {
        // Try to load cached device first for fast boot (~2s vs ~15s)
        bool loadedFromCache = sonos.tryLoadCachedDevice();
        if (loadedFromCache) {
            sonos.selectDevice(0);
            sonos.startTasks();
            sonos_started = true;
        } else {
            // Cache miss or unreachable - skip SSDP during boot (the speaker may not be
            // ready yet). deferredDiscoveryTask picks this up once the UI is running
            // and scans in the background, with a back-off between attempts.
            Serial.println("[SONOS] Cached device unreachable at boot - will scan in the background");
        }
    }

    // Name the rooms that actually answered, or say why none did. The check
    // lines are the boot log the user can see, so "no speakers" has to be as
    // legible here as a successful discovery.
    {
        char spk[96];
        SonosDevice* dev = sonos_started ? sonos.getCurrentDevice() : nullptr;

        // Snapshot under deviceMutex: startTasks() has already run by here on the
        // cached-boot path, so the polling task is alive and roomName is a String
        // another task can reassign underneath this read.
        String room;
        if (dev && xSemaphoreTake(sonos.getDeviceMutex(), pdMS_TO_TICKS(100))) {
            room = dev->roomName;
            xSemaphoreGive(sonos.getDeviceMutex());
        }

        const bool spk_ok = room.length() > 0;
        if (spk_ok)
            snprintf(spk, sizeof(spk), "%s", room.c_str());
        else if (WiFi.status() != WL_CONNECTED)
            snprintf(spk, sizeof(spk), "%s", "Waiting for network");
        else
            snprintf(spk, sizeof(spk), "%s", "None - scan in Settings");
        bootScreenCheck(BOOT_CHECK_SPEAKERS, spk, spk_ok);
    }

    bootScreenProgress(100);  // Complete!
    delay(300);  // Show 100% briefly

    bootScreenFinish(scr_main);   // cross-fade to the player, then free the boot screen
    Serial.println("Ready!");

    // Launch mainAppTask in internal SRAM (NOT PSRAM).
    // NVS writes (OTA settings, brightness, etc.) call spi_flash_disable_interrupts_caches_and_other_cpu()
    // which asserts esp_task_stack_is_sane_cache_disabled() if the calling task's stack is in
    // cache-mapped PSRAM. Art task (PSRAM, 20KB) already freed the critical DMA SRAM headroom,
    // so 16KB here no longer triggers SDIO DMA boot crashes. HWM shows < 5KB actually used.
    xTaskCreatePinnedToCore(mainAppTask, "Main", MAIN_APP_TASK_STACK, NULL,
                            MAIN_APP_TASK_PRIORITY, &mainAppTaskHandle, 1);

}

// WiFi auto-reconnection check (runs every WIFI_CHECK_INTERVAL_MS when disconnected)
static unsigned long lastWifiCheck = 0;

void checkWiFiReconnect() {
    if (millis() - lastWifiCheck < WIFI_CHECK_INTERVAL_MS) return;
    lastWifiCheck = millis();
    // A user Wi-Fi scan or connect is in flight (ui_handlers.cpp). They used to
    // block this task, so a background WiFi.reconnect() could never race them;
    // now that they run without blocking, keep it that way by standing aside.
    if (wifi_user_op_in_progress) return;

    if (WiFi.status() != WL_CONNECTED) {
        Serial.println("[WIFI] Connection lost, attempting reconnect...");
        WiFi.setSleep(false);   // never Wi-Fi power save
        WiFi.reconnect();
        return;
    }

    // Issue #85: a flaky radio can associate AFTER the WiFi-setup dialog's connect loop
    // has timed out. Persist the entered pair now that the link is up, but only when the
    // link is up on THAT SSID (a different saved network reconnecting must never write
    // it over the saved pair). Runs on mainAppTask (SRAM stack): NVS-write-safe.
    wifiCredsPersistPendingIfDue();
    if (!sonos_started && !deferred_discovery_running &&
        (deferred_failures == 0 || sonos_sync::due(millis(), deferred_next_try_ms))) {
        // WiFi connected but Sonos not yet started (WiFi was down at boot).
        // tryLoadCachedDevice() does a blocking HTTP reachability GET (up to 5s). Running it
        // here — on mainAppTask, the same thread as lv_timer_handler() — froze LVGL and blocked
        // touch for the full timeout (issue #69). Hand it to a one-shot background task so the
        // UI thread stays responsive. The guard flag ensures only one task is ever in
        // flight. A failed attempt sets a back-off (30 s doubling to 10 min) instead of
        // retrying on every 10 s tick, which was the retry storm in the #200/#208 logs.
        deferred_since = millis() | 1;
        deferred_discovery_running = true;
        if (xTaskCreatePinnedToCore(deferredDiscoveryTask, "DefDisc", 8192, NULL, 1, NULL, 1) != pdPASS) {
            // No internal block for the stack: back off like a failed attempt
            // instead of leaving the guard set (which would block bring-up for good).
            deferred_since = 0;
            deferred_discovery_running = false;
            if (deferred_failures < 16) deferred_failures = deferred_failures + 1;
            deferred_next_try_ms = millis() + sonos_sync::backoffMs(
                deferred_failures, DEFERRED_BACKOFF_BASE_MS, SPEAKER_ZERO_RETRY_MS);
            Serial.println("[SONOS] Could not start deferred discovery - backing off");
        }
    }
}

// One-shot deferred Sonos init — runs off mainAppTask to avoid freezing touch (issue #69).
// Pinned to internal SRAM (default xTaskCreate): tryLoadCachedDevice() reads NVS and
// startTasks() may touch flash, both of which assert if the calling stack is in PSRAM.
// Self-deletes when done; deferred_discovery_running gates re-entry.
static void deferredDiscoveryTask(void* /*param*/) {
    // (Re)start NTP sync now that we have connectivity. Once: a retry after a
    // failed bring-up has nothing to gain from restarting SNTP.
    static bool ntp_started = false;
    if (!ntp_started) {
        ntp_started = true;
        configTime(0, 0, "pool.ntp.org", "time.nist.gov");
        setenv("TZ", CLOCK_ZONES[clock_tz_idx].posix, 1);
        tzset();
    }
    Serial.println("[SONOS] WiFi now connected - attempting deferred discovery from cache");
    bool loadedFromCache = sonos.tryLoadCachedDevice();
    bool up = false;
    if (loadedFromCache) {
        sonos.selectDevice(0);
        sonos.startTasks();
        sonos_started = true;
        up = true;
        Serial.println("[SONOS] Deferred discovery succeeded from cache");
    } else {
        // The remembered speaker did not answer (asleep, moved, or never cached).
        // Scan for the system in the background instead of waiting for someone to
        // press Scan. Background mode keeps LVGL and the watchdog out of it.
        Serial.println("[SONOS] Cached speaker unavailable - scanning in the background");
        if (sonos.discoverDevices(true) > 0) {
            sonos.selectLastSelection();
            sonos.startTasks();
            sonos_started = true;
            up = true;
            Serial.println("[SONOS] Background scan found the system");
        }
    }
    // Back off between failures. The bring-up used to retry its HTTP probe every
    // 10 s; with a speaker that is simply switched off that is a steady stream of
    // traffic over the SDIO link, the load the crash defences exist to keep down
    // (#200, #208). Each failed attempt now also runs a background SSDP scan, so
    // the first two retries (30 s, 1 min) carry more traffic than the old probe;
    // from about 8 min after the first failure the average falls below the old
    // rate, and it settles at one attempt per 10 min.
    if (up) {
        deferred_failures = 0;
    } else {
        if (deferred_failures < 16) deferred_failures = deferred_failures + 1;
        // 30 s, 1, 2, 4, 8 min, then every 10 min (sonos_sync_logic.h, host-tested)
        const uint32_t wait = sonos_sync::backoffMs(deferred_failures, DEFERRED_BACKOFF_BASE_MS,
                                                    SPEAKER_ZERO_RETRY_MS);
        deferred_next_try_ms = millis() + wait;
        Serial.printf("[SONOS] No speakers yet - next attempt in %lus\n", (unsigned long)(wait / 1000));
    }
    deferred_since = 0;
    deferred_discovery_running = false;
    vTaskDelete(NULL);
}
// Frees deferred_discovery_running when the task has not ended within 180 s. A
// pass is a bounded reachability GET plus a scan; a hung task would otherwise stop
// Sonos bring-up for good. Counts as a failed attempt so the back-off applies.
bool deferredDiscoveryGuardsHeal(uint32_t now) {
    if (!deferred_discovery_running || !netsup::guardExpired(now, deferred_since, 180000UL)) return false;
    Serial.println("[SONOS] Deferred discovery overran its limit - clearing the guard");
    deferred_since = 0;
    deferred_discovery_running = false;
    if (deferred_failures < 16) deferred_failures = deferred_failures + 1;
    deferred_next_try_ms = now + sonos_sync::backoffMs(
        deferred_failures, DEFERRED_BACKOFF_BASE_MS, SPEAKER_ZERO_RETRY_MS);
    return true;
}

// Periodic heap monitoring for debugging memory issues
static unsigned long lastHeapLog = 0;

void logHeapStatus() {
    if (millis() - lastHeapLog < HEAP_LOG_INTERVAL_MS) return;
    lastHeapLog = millis();

    size_t free_heap = esp_get_free_heap_size();
    size_t min_heap = esp_get_minimum_free_heap_size();
    size_t free_psram = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    size_t free_dma = heap_caps_get_free_size(MALLOC_CAP_DMA);

    DMA_LOG("[HEAP] Free: %dKB | Min: %dKB | PSRAM: %dKB | DMA: %dKB\n",
                  free_heap / 1024, min_heap / 1024, free_psram / 1024, free_dma / 1024);

    // Log task stack high water marks — minimum free bytes ever observed.
    // On ESP-IDF 5.x (ESP32-P4 RISC-V), uxTaskGetStackHighWaterMark returns bytes directly.
    // Lower number = more stack used, closer to overflow. 0 = already overflowed.
    DMA_LOG("[STACK] Main:%d ", uxTaskGetStackHighWaterMark(NULL));  // NULL = mainAppTask
    DMA_LOG("Art:%d ", albumArtTaskHandle ? uxTaskGetStackHighWaterMark(albumArtTaskHandle) : 0);
    DMA_LOG("Net:%d ", sonos.getNetworkTaskHandle() ? uxTaskGetStackHighWaterMark(sonos.getNetworkTaskHandle()) : 0);
    DMA_LOG("Poll:%d ", sonos.getPollingTaskHandle() ? uxTaskGetStackHighWaterMark(sonos.getPollingTaskHandle()) : 0);
    DMA_LOG("ClkBg:%d ", clockBgTaskHandle ? uxTaskGetStackHighWaterMark(clockBgTaskHandle) : 0);
    DMA_LOG("Lyrics:%d ", lyricsTaskHandle ? uxTaskGetStackHighWaterMark(lyricsTaskHandle) : 0);
    DMA_LOG("Touch:%u HA:%u Evt:%u bytes free\n", (unsigned)touch_stack_free(),
            (unsigned)haTaskStackFree(), (unsigned)sonosEventsStackFree());
#if DEBUG_DMA_TELEMETRY
    // Rates over the interval since the previous report, reported per minute, then the
    // counters restart. This function runs on mainAppTask, the LVGL task, so walking the
    // LVGL timer list below is allowed here.
    {
        static uint32_t s_prev_report_ms = 0;
        const uint32_t now_ms = millis();
        uint32_t el = (uint32_t)(now_ms - s_prev_report_ms);   // wrap-safe
        if (el == 0) el = 1;
        s_prev_report_ms = now_ms;
        const uint32_t fl = telemetry::flushes.exchange(0, std::memory_order_relaxed);
        telemetry::lastFlushesPerMin = (uint32_t)(((uint64_t)fl * 60000u) / el);
        Serial.printf("[PERF] flushes/min:%u", (unsigned)telemetry::lastFlushesPerMin);
        uint32_t soap_total = 0;
        const int used = telemetry::soapUsed.load(std::memory_order_acquire);
        for (int i = 0; i < telemetry::kMaxActions && i < used; i++) {
            if (!telemetry::soapReady[i].load(std::memory_order_acquire)) continue;
            const uint32_t c = telemetry::soapCount[i].exchange(0, std::memory_order_relaxed);
            soap_total += c;
            if (c) Serial.printf(" %s:%u", telemetry::soapName[i],
                                 (unsigned)(((uint64_t)c * 60000u) / el));
        }
        const uint32_t ov = telemetry::soapOverflow.exchange(0, std::memory_order_relaxed);
        soap_total += ov;
        telemetry::lastSoapPerMin = (uint32_t)(((uint64_t)soap_total * 60000u) / el);
        Serial.printf(" soap/min:%u (unnamed:%u)\n", (unsigned)telemetry::lastSoapPerMin, (unsigned)ov);
        {
            const SonosLinkStats ls = sonosLinkStats();
            Serial.printf("[PERF] link state:%u age:%us losses:%u recoveries:%u probe_fails:%u resolves:%u ignored:%u\n",
                          (unsigned)sonosLinkState(), (unsigned)sonosLinkAgeS(), (unsigned)ls.losses,
                          (unsigned)ls.reconnects, (unsigned)ls.probe_fails, (unsigned)ls.resolves,
                          (unsigned)ls.ignored);
        }
        Serial.printf("[PERF] DMA min:%uKB largest:%uKB\n",
                      (unsigned)(heap_caps_get_minimum_free_size(MALLOC_CAP_DMA) / 1024),
                      (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_DMA) / 1024));
        // Timer census: how many LVGL timers exist, how many are paused, shortest period.
        uint32_t n_timers = 0, n_paused = 0, shortest = 0xFFFFFFFFu;
        for (lv_timer_t* t = lv_timer_get_next(NULL); t; t = lv_timer_get_next(t)) {
            n_timers++;
            if (lv_timer_get_paused(t)) { n_paused++; continue; }
            if (t->period < shortest) shortest = t->period;
        }
        Serial.printf("[PERF] lv_timers:%u paused:%u shortest_active:%ums\n", (unsigned)n_timers,
                      (unsigned)n_paused, (unsigned)(shortest == 0xFFFFFFFFu ? 0 : shortest));
    }
#endif

    // Warn if heap or DMA is getting low
    if (free_heap < 50000) {
        Serial.println("[HEAP] WARNING: Low memory!");
    }
    // Threshold is the genuinely abnormal floor, not the working one.
    //
    // This used to warn below ART_MIN_DMA_PRE_BURST (56KB), which is the gate a
    // download must clear, not a danger line. Free DMA sits at 38-42KB from song
    // two onwards by design -- config.h records those exact numbers -- so the
    // "DMA depleting" banner was the steady state, printing ~190 characters into
    // the USB CDC every 60 seconds for the life of the device and crying wolf at
    // anyone reading a log. ART_TCP_RCVBUF_DL_SAFETY is where things actually
    // start failing.
    if (free_dma < ART_TCP_RCVBUF_DL_SAFETY) {
        static uint32_t last_dma_warn_ms = 0;
        if (last_dma_warn_ms == 0 || millis() - last_dma_warn_ms >= 600000) {
            last_dma_warn_ms = millis();
            Serial.printf("[DMA] WARNING: DMA critically low (%dKB) — art/lyrics will abort. "
                          "WiFi reconnect fires at 3 consecutive aborts.\n",
                          (int)(free_dma / 1024));
        }
    }
}

// Offset from millis() to LVGL's clock, fixed when mainAppTask installs the tick
// callback (see there).
static uint32_t s_tick_off;

// ── Wi-Fi recovery steps ─────────────────────────────────────────────────────
// Shared by the DMA recovery handler in mainAppTask and by wifiFullCycle() (the
// network supervisor). All three pump LVGL in 5 ms ticks, so they run on
// mainAppTask only.
// esp_wifi_stop() releases ~51KB of WiFi dynamic RX buffers; give it 2 s to drain.
static void wifiStopAndDrain() {
    WiFi.disconnect(true);
    esp_task_wdt_reset();
    // Keep UI responsive during WiFi stop drain (2s), pump LVGL in 5ms ticks
    unsigned long t_drain = millis();
    while (millis() - t_drain < 2000) {
        lv_tick_inc(5); lv_timer_handler();
        esp_task_wdt_reset();
        vTaskDelay(pdMS_TO_TICKS(5));
    }
}
// Reconnect with the saved credentials; true when connected within timeoutMs.
static bool wifiBeginSaved(uint32_t timeoutMs) {
    Preferences prefs;
    prefs.begin(NVS_NAMESPACE, true);
    String ssid = prefs.getString(NVS_KEY_SSID, "");
    String pass = prefs.getString(NVS_KEY_PASSWORD, "");
    prefs.end();
    Serial.printf("[MAIN] Reconnecting WiFi to '%s'\n", ssid.c_str());
    WiFi.setSleep(false);   // never Wi-Fi power save
    WiFi.begin(ssid.c_str(), pass.c_str());
    // Keep UI responsive during reconnect, pump LVGL in 5ms ticks.
    // Retry WiFi.begin() at 15s: mesh routers (ORBI95 etc.) sometimes miss the
    // first scan but respond immediately to a second attempt.
    unsigned long t = millis();
    // Latch, not a time window: the old "elapsed >= 15000 && < 15100"
    // test stayed true for ~10-20 iterations of this ~5ms loop, firing
    // that many WiFi.begin() calls back-to-back at the C6 over SDIO,
    // during a DMA-depleted recovery, which is the worst possible moment.
    bool begin_retried = false;
    while (WiFi.status() != WL_CONNECTED && millis() - t < timeoutMs) {
        lv_tick_inc(5); lv_timer_handler();
        esp_task_wdt_reset();
        vTaskDelay(pdMS_TO_TICKS(5));
        if (!begin_retried && WiFi.status() != WL_CONNECTED && millis() - t >= 15000) {
            begin_retried = true;
            Serial.println("[MAIN] WiFi still not connected at 15s — retrying WiFi.begin()");
            WiFi.begin(ssid.c_str(), pass.c_str());
        }
    }
    return WiFi.status() == WL_CONNECTED;
}
// Wait for DMA to stabilise: with no new PCBs forming (flag set early),
// existing TIME_WAIT PCBs (TCP_MSL*2=12s) expire during this window.
// Expected DMA after PCB expiry: ~112KB (117KB WiFi-off - 49KB RX pool
// + 44KB recovered PCBs). Early-exit once above comfort threshold.
static void wifiStabiliseDma() {
    unsigned long t_stab = millis();
    const size_t kComfortDMA = ART_MIN_DMA_PRE_BURST + 4000;   // 68KB, reachable ceiling with WiFi connected
    while (millis() - t_stab < 15000) {
        lv_tick_inc(5); lv_timer_handler();
        esp_task_wdt_reset();
        vTaskDelay(pdMS_TO_TICKS(5));
        if (heap_caps_get_free_size(MALLOC_CAP_DMA) > kComfortDMA) break;
    }
    Serial.printf("[MAIN] Post-reconnect DMA: %uKB (stabilised in %lums)\n",
                  (unsigned)(heap_caps_get_free_size(MALLOC_CAP_DMA) / 1024),
                  millis() - t_stab);
}
// Supervisor rung: stop the radio, bring it back with the saved credentials.
// Never restarts the chip; the caller decides what a false return means. The
// art flag holds the poller off for the window, as in the DMA recovery.
bool wifiFullCycle() {
    if (ota_in_progress) return false;   // an update owns the radio
    art_download_in_progress = true;
    wifiStopAndDrain();
    bool up = wifiBeginSaved(30000);
    // Same reason as the DMA recovery: cool-downs measured from before the
    // outage would let the first art download and queue poll fire at once.
    last_art_download_end_ms = millis();
    last_queue_fetch_time    = millis();
    art_download_in_progress = false;
    return up && WiFi.status() == WL_CONNECTED;
}
// Supervisor rung: ask the driver to rejoin without stopping the radio.
void wifiSoftReconnect() {
    if (wifi_user_op_in_progress) return;   // a user scan or connect is in flight
    WiFi.setSleep(false);   // never Wi-Fi power save
    WiFi.reconnect();
}
// Main application task — runs all LVGL and UI logic with a 16KB internal SRAM stack.
// The Arduino loopTask (fixed 8KB) becomes idle below; it was regularly hitting
// only ~976 bytes free, causing Store access fault crashes via LVGL buffer corruption.
static void mainAppTask(void* param) {
    esp_task_wdt_add(NULL);  // Register this task with watchdog (not loopTask)

    // LVGL's clock is the real clock from here on. It used to advance by a fixed
    // 3 ms per loop pass, which both ran slow (the pass itself takes time) and tied
    // the loop to a 3 ms cadence. With a real tick the loop can sleep for as long as
    // LVGL says nothing is due, which is the pattern the LVGL docs prescribe and is
    // what lets an idle panel stop spinning 330 times a second.
    //
    // LV_TICK_CUSTOM in lv_conf.h does nothing in LVGL 9.6 (nothing under
    // lvgl/src reads it), so until this line the clock is whatever setup() and
    // ui_boot_screen.cpp fed lv_tick_inc() by hand. Once a callback is set,
    // lv_tick_get() returns the callback and lv_tick_inc() becomes harmless.
    // Returning bare millis() would jump the clock forward by every boot second
    // the hand-fed ticks missed, so timers and animations created in setup()
    // would all fire or finish at once. s_tick_off keeps lv_tick_get() continuous
    // across the switch.
    s_tick_off = lv_tick_get() - millis();
    lv_tick_set_cb([]() -> uint32_t { return millis() + s_tick_off; });
    uint32_t idle_wait_ms = 3;

    for (;;) {
        esp_task_wdt_reset();

        // One-second service gate. The housekeeping ticks below all work on
        // intervals of a second or more (or on a flag that a one-second delay does
        // not matter for), so running them on every 2-16 ms pass only burned
        // wake-ups. Nothing in this group counts passes: rebootLogTick,
        // wifiBootTick and sonosSyncTick compare millis() against their own
        // deadlines, and favoritesTick/recentsTick only test time gates and flags.
        // What stays on every pass, on purpose: the touch wake request, the LVGL
        // timers, processUpdates, checkAutoDim, checkClockTrigger (it samples
        // ui_playing to debounce 300-500 ms isPlaying=false blips), haTick
        // (haSnapshotTick counts edges per pass) and the DMA recovery block.
        // Wrap-safe: the unsigned difference stays correct across the 49-day wrap.
        static uint32_t last_svc_ms = 0;
        const uint32_t now_ms = millis();
        const bool svc_due = (uint32_t)(now_ms - last_svc_ms) >= 1000;
        if (svc_due) last_svc_ms = now_ms;
        if (svc_due) {
            rebootLogTick();   // RTC breadcrumb, at most once a second

            // The long boot reports, once, after the boot burst has drained (#164).
            static bool boot_reports_done = false;
            if (!boot_reports_done && millis() > BOOT_REPORT_DELAY_MS) {
                boot_reports_done = true;
                reportStoredCoreDump();
                rebootLogReport();
            }

            // Anonymous install counter — one HTTPS GET, once, 90s in. No-op until
            // then, and a no-op forever after it has fired. See include/analytics.h
            // for exactly what is sent (firmware version and panel size, nothing else).
            analyticsTick();

            // "A newer version is available" toast. No-op until its interval is due,
            // and the check itself is gated on WiFi, DMA and the radio being idle.
            otaBackgroundCheckTick();
        }

        // Skip LVGL timer during OTA to prevent PSRAM access during flash writes
        bool skip_updates = false;
        if (xSemaphoreTake(ota_progress_mutex, pdMS_TO_TICKS(10))) {
            skip_updates = ota_in_progress;
            xSemaphoreGive(ota_progress_mutex);
        }

        if (!skip_updates) {
            // Screen wake on behalf of the touch sampler, which runs on core 0 and
            // must not touch LVGL's animation list while we walk it here.
            if (touch_take_wake_request()) resetScreenTimeout();
            ui_idle::tick();   // pause/resume registered LVGL timers on the idle edge

            idle_wait_ms = lv_timer_handler();   // ms until LVGL next has work
            processUpdates();
            checkAutoDim();
            checkClockTrigger();
            if (svc_due) {
                checkWiFiReconnect();
                sonosSyncTick();   // speaker/group refresh, daily selection + memory check
                netSupervisorTick();   // Wi-Fi and speaker health, repair ladder (no I/O here)
                wifiRestartNoticeTick();   // "restarting in N s" notice while the supervisor counts down
            }
            haTick();          // Home Assistant (ESPHome API); one flag read while off (per pass: counts edges)
            if (svc_due) {
                favoritesTick();   // Favorites row data, last-source write
                logHeapStatus();  // Periodic memory monitoring
                screenshotPoll();  // serial "screenshot" command — no-op otherwise
            }

            // ── DMA recovery handler ─────────────────────────────────────────────
            // Art task (PSRAM stack) cannot call esp_restart() or Preferences.begin()
            // directly — both call spi_flash_disable_interrupts_caches_and_other_cpu()
            // which asserts esp_task_stack_is_sane_cache_disabled() → cache_utils.c:127.
            // mainAppTask has an internal SRAM stack so both are safe here.
            if (art_dma_recovery_requested) {
                // Set flag BEFORE disconnect: pollingTask must not fire any SOAPs during the
                // entire recovery window (disconnect + reconnect + stabilise = ~47s).
                // Without this, pollingTask fires ~11 SOAPs during the 30s reconnect wait,
                // creating ~44KB of TIME_WAIT PCBs.  Those PCBs survive WiFi stop (lwIP runs
                // independently) and are still live when WiFi reconnects, consuming extra DMA.
                // With flag set here, no new PCBs form; existing ones expire during the ~47s
                // window → DMA after reconnect ≈ 117KB - 49KB (WiFi RX pool) = 68KB > 64KB ✓.
                art_download_in_progress = true;
                Serial.println("[MAIN] DMA recovery: stopping WiFi to release dynamic RX pool");
                wifiStopAndDrain();   // esp_wifi_stop() releases ~51KB WiFi dynamic RX buffers
                size_t dma_after = heap_caps_get_free_size(MALLOC_CAP_DMA);
                Serial.printf("[MAIN] DMA after WiFi stop: %u (need >%u)\n",
                              (unsigned)dma_after, (unsigned)ART_MIN_DMA_PRE_BURST);

                if (dma_after > ART_MIN_DMA_PRE_BURST) {
                    // DMA recovered — reconnect using saved credentials (NVS safe from SRAM stack)
                    wifiBeginSaved(30000);
                    if (WiFi.status() == WL_CONNECTED) {
                        Serial.printf("[MAIN] WiFi reconnected — DMA=%uKB, stabilising...\n",
                                      (unsigned)(heap_caps_get_free_size(MALLOC_CAP_DMA) / 1024));
                        wifiStabiliseDma();
                        // If DMA is still below the art-download threshold after the full
                        // stabilisation window, the heap is permanently fragmented — the WiFi
                        // RX pool plus residual PCBs consume more DMA than the system has
                        // available.  Releasing the art task here would cause it to abort
                        // immediately and request another recovery cycle, looping indefinitely.
                        // A full restart is the only path that frees everything cleanly.
                        {
                            size_t dma_post = heap_caps_get_free_size(MALLOC_CAP_DMA);
                            if (dma_post < ART_MIN_DMA_PRE_BURST) {
                                Serial.printf("[MAIN] DMA still insufficient after stabilisation "
                                              "(%uKB < %uKB) — restarting\n",
                                              (unsigned)(dma_post / 1024),
                                              (unsigned)(ART_MIN_DMA_PRE_BURST / 1024));
                                rebootNoteCause(reboot_log::CAUSE_DMA_RECONNECT);
                                esp_task_wdt_reset();
                                vTaskDelay(pdMS_TO_TICKS(1000));
                                display_set_brightness(0);
                                vTaskDelay(pdMS_TO_TICKS(100));
                                esp_restart();
                            }
                        }
                        // Stamp network timestamps before releasing the art task.
                        // Both last_art_download_end_ms and last_queue_fetch_time are stale
                        // (from before the ~40s reconnect window), so all sdioPreWait
                        // cooldowns would be near-zero and art would fire immediately —
                        // concurrent with the polling task's first updateQueue() (which
                        // queued up during reconnect) → pkt_rxbuff overflow → :928.
                        // Setting them to now enforces the full inter-download (1s) and
                        // queue-poll (3s) cooldowns on the first post-reconnect download.
                        last_art_download_end_ms = millis();
                        last_queue_fetch_time    = millis();
                        // Release polling suppression before signalling art task.
                        // Art task re-sets the flag itself after sdioPreWait on its next iteration.
                        art_download_in_progress = false;
                        art_dma_recovery_requested = false;  // signal art task: retry download
                    } else {
                        Serial.println("[MAIN] WiFi reconnect timed out — restarting");
                        rebootNoteCause(reboot_log::CAUSE_WIFI_TIMEOUT);
                        esp_task_wdt_reset();
                        vTaskDelay(pdMS_TO_TICKS(1000));
                        display_set_brightness(0);
                        vTaskDelay(pdMS_TO_TICKS(100));
                        esp_restart();
                    }
                } else {
                    // WiFi.stop() didn't help — DMA permanently fragmented, restart required
                    Serial.printf("[MAIN] DMA still low after WiFi stop (%u) — restarting\n",
                                  (unsigned)dma_after);
                    rebootNoteCause(reboot_log::CAUSE_DMA_WIFI_STOP);
                    esp_task_wdt_reset();
                    vTaskDelay(pdMS_TO_TICKS(1000));
                    display_set_brightness(0);
                    vTaskDelay(pdMS_TO_TICKS(100));
                    esp_restart();
                }
            }
            // ────────────────────────────────────────────────────────────────────
        }

        // Sleep until LVGL's next timer is due, but never more than 16 ms: touch
        // wake requests, the sync tick and the OTA/clock state machines are polled
        // once per pass and 16 ms is already below what anyone can perceive. The cap
        // is not tied to LV_DEF_REFR_PERIOD (33 ms): it is the wake-up latency bound,
        // and the 20 ms indev read timer keeps lv_timer_handler() under it anyway.
        // The 2 ms floor keeps a runaway timer from starving the network tasks.
        if (idle_wait_ms < 2)  idle_wait_ms = 2;
        if (idle_wait_ms > 16) idle_wait_ms = 16;
        vTaskDelay(pdMS_TO_TICKS(idle_wait_ms));
    }
}

void loop() {
    // Idle — all UI/LVGL work is done in mainAppTask (32KB stack).
    // loopTask hard-coded 8KB stack cannot be changed via build flags.
    //
    // The one thing that does run here: confirming a freshly OTA'd image once it
    // has survived OTA_TRIAL_MS. This task existing and ticking IS the health
    // signal - if the firmware panics or hangs before then, loop() stops running,
    // nothing confirms, and the bootloader reverts on the next boot.
    confirmOtaIfDue();
    // 1 s is enough: OTA_TRIAL_MS is tens of seconds, so confirming up to a second
    // late changes nothing, and a hang still stops this task ticking. The 100 ms
    // cadence is kept only while a trial image waits for confirmation, so that
    // path behaves as before. A normal boot has no trial and waits 1 s throughout.
    vTaskDelay(pdMS_TO_TICKS((s_ota_on_trial && !s_ota_confirmed) ? 100 : 1000));
}
