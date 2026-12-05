#pragma once
/**
 * Per-row "joining / leaving" feedback for the group picker.
 * Header-only, host-tested (test_group_pending). Time is a parameter, compared wrap-safe.
 *
 *   IDLE -> PENDING -> CONFIRMED | FAILED -> IDLE
 *
 * A row goes PENDING when the user toggles it. It is CONFIRMED once the observed
 * membership equals the wanted one, FAILED if that has not happened within
 * action_fb::TIMEOUT_START_MS (a topology change takes longer than a toggle).
 */
#include <stdint.h>
#include "action_feedback_logic.h"
namespace grouppick {
enum Phase { IDLE = 0, PENDING = 1, CONFIRMED = 2, FAILED = 3 };
struct RowPending {
    Phase    ph      = IDLE;
    bool     want    = false;
    uint32_t t_begin = 0;
    uint32_t t_phase = 0;
    void begin(uint32_t now, bool wantMember) {
        want = wantMember; t_begin = now; t_phase = now; ph = PENDING;
    }
    void reset() { ph = IDLE; }
    bool busy() const { return ph != IDLE; }
    Phase phase() const { return ph; }
    Phase update(uint32_t now, bool isMember) {
        if (ph == IDLE) return ph;
        if (ph == CONFIRMED) {
            if ((uint32_t)(int32_t)(now - t_phase) >= action_fb::CONFIRMED_MS) ph = IDLE;
            return ph;
        }
        if (ph == FAILED) {
            if ((uint32_t)(int32_t)(now - t_phase) >= action_fb::FAILED_MS) ph = IDLE;
            return ph;
        }
        if (isMember == want) { ph = CONFIRMED; t_phase = now; }
        else if ((uint32_t)(int32_t)(now - t_begin) >= action_fb::TIMEOUT_START_MS) { ph = FAILED; t_phase = now; }
        return ph;
    }
};
}  // namespace grouppick
