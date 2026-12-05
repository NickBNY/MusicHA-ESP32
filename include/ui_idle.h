/**
 * UI idle registry: pauses periodic LVGL timers while nothing on the panel is
 * visible, and resumes them when the panel wakes.
 *
 * "Idle" means the screen is dimmed or the clock screensaver is fully up. In
 * both states the timers registered here only repaint widgets nobody can see.
 *
 * Threading: attach() and tick() run on the LVGL task (mainAppTask) only.
 * idle() reads two word-sized globals and may be called from any task.
 *
 * Owners register the ADDRESS of their own static timer handle, never the
 * lv_timer_t*. A timer that is deleted and re-created, or nulled, is therefore
 * picked up or skipped correctly and nothing dangles. Only timers that tick()
 * itself paused are resumed, so an owner that pauses its own timer is not
 * overridden.
 */
#pragma once
#include <lvgl.h>

namespace ui_idle {
// True while screen_dimmed or the clock screen is active.
bool idle();
// Register a timer handle slot. Duplicates are ignored; overflow logs a warning.
void attach(lv_timer_t** slot);
// Call once per mainAppTask pass, before lv_timer_handler().
void tick();
}
