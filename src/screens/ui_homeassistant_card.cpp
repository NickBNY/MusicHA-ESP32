/**
 * Settings > General > Home Assistant card.
 *
 * Lets the panel appear in Home Assistant as an ESPHome device. Off by
 * default. "Debug information" adds memory, task stack, reboot and sync
 * entities to that device. "Allow Home Assistant control" adds the encrypted
 * control entities and shows the encryption key; "Allow restart from HA" adds
 * the restart button. The LVGL callbacks run on mainAppTask, which is where the
 * NVS writes in haSetEnabled()/haSetControl() are safe.
 *
 * The key is shown only on request: the label points at a static 45-byte buffer
 * (lv_label_set_text_static, so LVGL keeps no copy), which is cleared when the
 * key is hidden again, 30 s after it was shown, and when the screen unloads. It
 * is never passed to Serial.
 */

#include "ui_common.h"
#include "config.h"
#include "ui_settings_card.h"
#include "ui_fonts.h"
#include "amber.h"
#include "esphome_api.h"

static lv_obj_t* sw_ha_enable;
static lv_obj_t* sw_ha_debug;
static lv_obj_t* sw_ha_control;
static lv_obj_t* sw_ha_show;
static lv_obj_t* sw_ha_restart;
static lv_obj_t* lbl_ha_key;
static lv_obj_t* lbl_ha_enable_desc;
static lv_obj_t* btn_ha_newkey;
static lv_timer_t* tmr_ha_mask;
static uint32_t armed_newkey_ms;
static char key_buf[45];
static const char kKeyMask[] = "********************************************";   // 44 characters
static lv_obj_t* lbl_ha_status;
static lv_obj_t* lbl_ha_address;

static void setSwitch(lv_obj_t* sw, bool on) {
    if (!sw) return;
    // add/remove_state do not raise VALUE_CHANGED, so this cannot loop back
    // into the handlers below.
    if (on) lv_obj_add_state(sw, LV_STATE_CHECKED);
    else    lv_obj_remove_state(sw, LV_STATE_CHECKED);
}

static void setDisabled(lv_obj_t* o, bool disabled) {
    if (!o) return;
    if (disabled) lv_obj_add_state(o, LV_STATE_DISABLED);
    else          lv_obj_remove_state(o, LV_STATE_DISABLED);
}

static void hideKey() {
    if (tmr_ha_mask) {
        lv_timer_delete(tmr_ha_mask);
        tmr_ha_mask = NULL;
    }
    if (lbl_ha_key) lv_label_set_text_static(lbl_ha_key, kKeyMask);   // drop the pointer first
    memset(key_buf, 0, sizeof(key_buf));
    setSwitch(sw_ha_show, false);
}

static void showKey() {
    if (!lbl_ha_key || !haKeyBase64(key_buf)) {
        setSwitch(sw_ha_show, false);
        return;
    }
    lv_label_set_text_static(lbl_ha_key, key_buf);
    if (tmr_ha_mask) lv_timer_delete(tmr_ha_mask);
    tmr_ha_mask = lv_timer_create([](lv_timer_t*) {
        tmr_ha_mask = NULL;   // repeat_count 1: LVGL deletes the timer after this call
        hideKey();
    }, 30000, NULL);
    lv_timer_set_repeat_count(tmr_ha_mask, 1);
}

static void resetNewKeyButton() {
    armed_newkey_ms = 0;
    if (!btn_ha_newkey) return;
    lv_obj_t* l = lv_obj_get_child(btn_ha_newkey, 0);
    if (l) {
        lv_label_set_text(l, "Generate");
        lv_obj_set_style_text_color(l, AMB_TEXT2, 0);
    }
    lv_obj_set_style_border_color(btn_ha_newkey, AMB_BORDER, 0);
    lv_obj_set_style_bg_color(btn_ha_newkey, AMB_RAISED, 0);
}

void homeAssistantCardRefresh() {
    if (!sw_ha_enable) return;
    const bool enabled = haIsEnabled();
    setSwitch(sw_ha_enable, enabled);
    setSwitch(sw_ha_debug, haIsDebug());
    setDisabled(sw_ha_debug, !enabled);

    const bool control = haIsControl();
    setSwitch(sw_ha_control, control);
    setSwitch(sw_ha_restart, haIsRestartAllowed());
    setDisabled(sw_ha_control, !enabled);
    setDisabled(sw_ha_show, !control);
    setDisabled(sw_ha_restart, !control);
    setDisabled(btn_ha_newkey, !control);
    if (!control) hideKey();
    if (!control || !enabled) resetNewKeyButton();
    if (lbl_ha_enable_desc) {
        lv_label_set_text(lbl_ha_enable_desc,
                          control ? "Shows this panel in Home Assistant as an ESPHome device. "
                                    "Encrypted. Needs the key below."
                                  : "Shows this panel in Home Assistant as an ESPHome device "
                                    "with now playing, volume, Wi-Fi signal and uptime. "
                                    "The connection is unencrypted and read-only, so use it "
                                    "only on a trusted home network.");
    }
    if (lbl_ha_key && !tmr_ha_mask) lv_label_set_text_static(lbl_ha_key, kKeyMask);

    char buf[64];
    haStatus(buf, sizeof(buf));
    if (haKeyError()) snprintf(buf, sizeof(buf), "Could not create key");
    lv_label_set_text(lbl_ha_status, buf);
    haAddress(buf, sizeof(buf));
    lv_label_set_text(lbl_ha_address, buf);
}

void addHomeAssistantCard(lv_obj_t* content) {
    lv_obj_t* card = addCard(content, "Home Assistant");

    lv_obj_t* slot = addSettingRow(card, "Enable",
                                   "Shows this panel in Home Assistant as an ESPHome device "
                                   "with now playing, volume, Wi-Fi signal and uptime. "
                                   "The connection is unencrypted and read-only, so use it "
                                   "only on a trusted home network.",
                                   true);
    lbl_ha_enable_desc = settingRowDesc(slot);
    sw_ha_enable = addSwitch(slot, false);
    lv_obj_add_event_cb(sw_ha_enable, [](lv_event_t* e) {
        lv_obj_t* sw = (lv_obj_t*)lv_event_get_target(e);
        const bool on = lv_obj_has_state(sw, LV_STATE_CHECKED);
        haSetEnabled(on);
        homeAssistantCardRefresh();
    }, LV_EVENT_VALUE_CHANGED, NULL);

    slot = addSettingRow(card, "Allow Home Assistant control",
                         "Lets Home Assistant start music, pick rooms and change volume. "
                         "Needs the encryption key below. Anyone who has the key can "
                         "control the speakers.",
                         true);
    sw_ha_control = addSwitch(slot, false);
    lv_obj_add_state(sw_ha_control, LV_STATE_DISABLED);
    lv_obj_add_event_cb(sw_ha_control, [](lv_event_t* e) {
        lv_obj_t* sw = (lv_obj_t*)lv_event_get_target(e);
        const bool on = lv_obj_has_state(sw, LV_STATE_CHECKED);
        if (!haSetControl(on) && on) {
            // Enable is off or no key could be made: the switch goes back.
            Serial.println("[HA] control not enabled");
        }
        homeAssistantCardRefresh();
    }, LV_EVENT_VALUE_CHANGED, NULL);

    // The key is typed into Home Assistant, never on the panel.
    slot = addSettingRow(card, "Encryption key", NULL, true);
    lbl_ha_key = addValueLabel(slot, kKeyMask);
    lv_label_set_text_static(lbl_ha_key, kKeyMask);
    lv_obj_set_style_text_align(lbl_ha_key, LV_TEXT_ALIGN_RIGHT, 0);
    sw_ha_show = addSwitch(slot, false);
    lv_obj_add_state(sw_ha_show, LV_STATE_DISABLED);
    lv_obj_add_event_cb(sw_ha_show, [](lv_event_t* e) {
        lv_obj_t* sw = (lv_obj_t*)lv_event_get_target(e);
        if (lv_obj_has_state(sw, LV_STATE_CHECKED)) showKey();
        else hideKey();
    }, LV_EVENT_VALUE_CHANGED, NULL);
    // Leaving the page or deleting the card hides the key.
    lv_obj_add_event_cb(lv_obj_get_screen(card), [](lv_event_t*) { hideKey(); },
                        LV_EVENT_SCREEN_UNLOAD_START, NULL);
    lv_obj_add_event_cb(sw_ha_show, [](lv_event_t*) {
        tmr_ha_mask = NULL;   // the page is gone: its timer must not fire on a stale card
        lbl_ha_key = NULL;
        memset(key_buf, 0, sizeof(key_buf));
    }, LV_EVENT_DELETE, NULL);

    slot = addSettingRow(card, "Generate new key",
                         "Replaces the key. Home Assistant must be given the new one. "
                         "Tap twice to confirm.",
                         true);
    btn_ha_newkey = lv_button_create(slot);
    lv_obj_set_size(btn_ha_newkey, SX(132), SY(40));
    lv_obj_set_style_radius(btn_ha_newkey, SMIN(20), 0);
    lv_obj_set_style_bg_color(btn_ha_newkey, AMB_RAISED, 0);
    lv_obj_set_style_border_width(btn_ha_newkey, 1, 0);
    lv_obj_set_style_border_color(btn_ha_newkey, AMB_BORDER, 0);
    lv_obj_set_style_shadow_width(btn_ha_newkey, 0, 0);
    lv_obj_t* nk = lv_label_create(btn_ha_newkey);
    lv_label_set_text(nk, "Generate");
    lv_obj_set_style_text_font(nk, &font_text_14, 0);
    lv_obj_set_style_text_color(nk, AMB_TEXT2, 0);
    lv_obj_center(nk);
    lv_obj_add_state(btn_ha_newkey, LV_STATE_DISABLED);
    lv_obj_add_event_cb(btn_ha_newkey, [](lv_event_t* e) {
        lv_obj_t* b = (lv_obj_t*)lv_event_get_target(e);
        lv_obj_t* l = lv_obj_get_child(b, 0);
        const bool armed = armed_newkey_ms && (uint32_t)(millis() - armed_newkey_ms) < RESTART_ARM_MS;
        if (!armed) {
            armed_newkey_ms = millis() | 1u;
            if (l) {
                lv_label_set_text(l, "Tap to confirm");
                lv_obj_set_style_text_color(l, AMB_ACCENT, 0);
            }
            lv_obj_set_style_border_color(b, AMB_ACCENT_DIM, 0);
            lv_obj_set_style_bg_color(b, AMB_ACCENT_WASH, 0);
            return;
        }
        resetNewKeyButton();
        hideKey();
        if (!haRegenerateKey() && l) lv_label_set_text(l, "Failed");
        homeAssistantCardRefresh();
    }, LV_EVENT_CLICKED, NULL);

    slot = addSettingRow(card, "Allow restart from HA",
                         "Adds a Restart button to Home Assistant. Anyone with the key "
                         "could restart the panel.",
                         true);
    sw_ha_restart = addSwitch(slot, false);
    lv_obj_add_state(sw_ha_restart, LV_STATE_DISABLED);
    lv_obj_add_event_cb(sw_ha_restart, [](lv_event_t* e) {
        lv_obj_t* sw = (lv_obj_t*)lv_event_get_target(e);
        haSetRestartAllowed(lv_obj_has_state(sw, LV_STATE_CHECKED));
    }, LV_EVENT_VALUE_CHANGED, NULL);

    slot = addSettingRow(card, "Debug information",
                         "Adds memory, task stack, restart history and speaker sync "
                         "readings to the device in Home Assistant.",
                         true);
    sw_ha_debug = addSwitch(slot, false);
    lv_obj_add_state(sw_ha_debug, LV_STATE_DISABLED);
    lv_obj_add_event_cb(sw_ha_debug, [](lv_event_t* e) {
        lv_obj_t* sw = (lv_obj_t*)lv_event_get_target(e);
        haSetDebug(lv_obj_has_state(sw, LV_STATE_CHECKED));
    }, LV_EVENT_VALUE_CHANGED, NULL);

    slot = addSettingRow(card, "Status", NULL, true);
    lbl_ha_status = addValueLabel(slot, "Off");

    // No description on this row: the address is long and needs the width.
    slot = addSettingRow(card, "Address", NULL, true);
    lbl_ha_address = addValueLabel(slot, "Not connected");
    lv_obj_set_style_text_align(lbl_ha_address, LV_TEXT_ALIGN_RIGHT, 0);
    addDescLabel(card, "If Home Assistant does not find the panel on its own, add the "
                       "ESPHome integration there and enter this address.");
}
