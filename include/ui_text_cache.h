#pragma once
/**
 * Write a label's text only when it differs from what the label already shows.
 *
 * lv_label_set_text always invalidates the label, which re-runs layout and redraws it
 * even when the new text equals the old text. Several screens refresh labels from a
 * periodic timer or from every state update, so most of those writes change nothing.
 * Comparing against lv_label_get_text (not a remembered copy) means a widget that was
 * rebuilt, and therefore shows different text, is always repainted.
 *
 * Do not use this where the text is written to force a re-layout after a change of
 * font, width or long mode on the same label: skipping the write would skip the layout.
 *
 * The textChanged part is framework-free and host-tested (test_ui_text_cache). The
 * LVGL wrappers exist only in firmware builds.
 */
#include <cstring>

namespace ui_text {
// True when `next` must be written. A null `cur` (no text yet) counts as changed; a null
// `next` is treated as the empty string.
inline bool textChanged(const char* cur, const char* next) {
    if (!next) next = "";
    if (!cur) return true;
    return std::strcmp(cur, next) != 0;
}
}  // namespace ui_text

#ifdef ARDUINO
#include <lvgl.h>
#include <cstdarg>
#include <cstdio>

namespace ui_text {
// Returns true when the label was written. LVGL task only, like every lv_label call.
inline bool setTextIfChanged(lv_obj_t* label, const char* text) {
    if (!label) return false;
    if (!textChanged(lv_label_get_text(label), text)) return false;
    lv_label_set_text(label, text ? text : "");
    return true;
}

// printf-style variant. Output is truncated at 63 characters (64 B stack buffer).
inline bool setTextFmtIfChanged(lv_obj_t* label, const char* fmt, ...) __attribute__((format(printf, 2, 3)));
inline bool setTextFmtIfChanged(lv_obj_t* label, const char* fmt, ...) {
    if (!label) return false;
    char buf[64];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    return setTextIfChanged(label, buf);
}
}  // namespace ui_text
#endif
