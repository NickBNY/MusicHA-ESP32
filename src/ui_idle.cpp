#include "ui_idle.h"
#include "ui_common.h"
#include "clock_screen.h"

namespace {
constexpr int kMaxSlots = 12;
lv_timer_t** s_slots[kMaxSlots];
lv_timer_t*  s_paused[kMaxSlots];   // the exact timer tick() paused for each slot
int          s_count = 0;
bool         s_was_idle = false;
}

namespace ui_idle {

bool idle() {
    return screen_dimmed || clock_state == CLOCK_ACTIVE;
}

void attach(lv_timer_t** slot) {
    if (!slot) return;
    for (int i = 0; i < s_count; i++) {
        if (s_slots[i] == slot) return;
    }
    if (s_count >= kMaxSlots) {
        Serial.println("[IDLE] attach: slot table full, timer not gated");
        return;
    }
    s_slots[s_count] = slot;
    s_paused[s_count] = nullptr;
    s_count++;
}

void tick() {
    const bool now_idle = idle();
    if (now_idle == s_was_idle) return;
    s_was_idle = now_idle;
    for (int i = 0; i < s_count; i++) {
        lv_timer_t* t = *s_slots[i];
        if (now_idle) {
            if (t) {
                lv_timer_pause(t);
                s_paused[i] = t;
            }
        } else {
            // Resume only a timer this module paused and that is still the live one.
            // A deleted-and-recreated timer starts running on its own.
            if (s_paused[i] && t == s_paused[i]) {
                lv_timer_resume(t);
                lv_timer_ready(t);
            }
            s_paused[i] = nullptr;
        }
    }
}

}  // namespace ui_idle
