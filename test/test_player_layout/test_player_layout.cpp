/**
 * Host tests for include/player_layout_logic.h
 *
 *     pio test -e native -f test_player_layout
 *
 * Layout: the exact rectangles for the two panels, and the rules that keep the
 * left column from overlapping (clock band, art, transport row), the touch
 * targets large enough for a finger, and everything inside the panel.
 * Idle: when the favorites grid replaces the art, and when it must not.
 */
#include <unity.h>
#include <stdint.h>
#include "player_layout_logic.h"
using namespace plr;
using namespace transport_link;
void setUp(void) {}
void tearDown(void) {}

static const int PW[2] = { 800, 1024 };
static const int PH[2] = { 480, 600 };

static void expectRect(const Rect& r, int x, int y, int w, int h) {
    TEST_ASSERT_EQUAL_INT(x, r.x);
    TEST_ASSERT_EQUAL_INT(y, r.y);
    TEST_ASSERT_EQUAL_INT(w, r.w);
    TEST_ASSERT_EQUAL_INT(h, r.h);
}

// ── exact values, 800x480 ────────────────────────────────────────────────────
void test_values_4inch(void) {
    const Layout L = compute(800, 480);
    TEST_ASSERT_EQUAL_INT(344, L.col_w);
    expectRect(L.band, 0, 0, 344, 60);
    expectRect(L.art, 4, 60, 336, 336);
    expectRect(L.row, 0, 396, 344, 84);
    expectRect(L.btn[0], 16, 418, 40, 40);
    expectRect(L.btn[1], 76, 416, 44, 44);
    expectRect(L.btn[2], 140, 406, 64, 64);
    expectRect(L.btn[3], 224, 416, 44, 44);
    expectRect(L.btn[4], 288, 418, 40, 40);
    TEST_ASSERT_EQUAL_INT(6, L.btn_ext);
    expectRect(L.scrim, 4, 300, 336, 96);
    expectRect(L.chip, 248, 68, 84, 32);
    expectRect(L.status, 12, 68, 228, 32);
    expectRect(L.fav_chip, 236, 68, 96, 32);
    expectRect(L.fav_tile[0], 12, 108, 156, 88);
    expectRect(L.fav_tile[1], 176, 108, 156, 88);
    expectRect(L.fav_tile[2], 12, 204, 156, 88);
    expectRect(L.fav_tile[4], 12, 300, 156, 88);
    expectRect(L.fav_tile[5], 176, 300, 156, 88);
    expectRect(L.rcol, 370, 0, 408, 480);
    expectRect(L.next_up, 442, 218, 268, 16);
    expectRect(L.ring, 486, 244, 176, 176);
    TEST_ASSERT_EQUAL_INT(22, L.arc_w);
    expectRect(L.root, 478, 236, 192, 192);
    expectRect(L.tiles, 370, 428, 408, 44);
    expectRect(L.slot_l, 370, 236, 108, 192);
    expectRect(L.slot_r, 670, 236, 108, 192);
}

// ── exact values, 1024x600 ───────────────────────────────────────────────────
void test_values_7inch(void) {
    const Layout L = compute(1024, 600);
    TEST_ASSERT_EQUAL_INT(430, L.col_w);
    expectRect(L.band, 0, 0, 430, 75);
    expectRect(L.art, 5, 75, 420, 420);
    expectRect(L.row, 0, 495, 430, 105);
    expectRect(L.btn[0], 20, 522, 50, 50);
    expectRect(L.btn[1], 95, 520, 55, 55);
    expectRect(L.btn[2], 175, 507, 80, 80);
    expectRect(L.btn[3], 280, 520, 55, 55);
    expectRect(L.btn[4], 360, 522, 50, 50);
    TEST_ASSERT_EQUAL_INT(7, L.btn_ext);
    expectRect(L.scrim, 5, 375, 420, 120);
    expectRect(L.chip, 310, 85, 105, 40);
    expectRect(L.status, 15, 85, 285, 40);
    expectRect(L.fav_chip, 295, 85, 120, 40);
    expectRect(L.fav_tile[0], 15, 135, 195, 110);
    expectRect(L.fav_tile[1], 220, 135, 195, 110);
    expectRect(L.fav_tile[2], 15, 255, 195, 110);
    expectRect(L.fav_tile[4], 15, 375, 195, 110);
    expectRect(L.rcol, 473, 0, 522, 600);
    expectRect(L.next_up, 565, 272, 343, 18);
    expectRect(L.ring, 624, 305, 220, 220);
    TEST_ASSERT_EQUAL_INT(27, L.arc_w);
    expectRect(L.root, 614, 295, 240, 240);
    expectRect(L.tiles, 473, 535, 522, 55);
    expectRect(L.slot_l, 473, 295, 141, 240);
    expectRect(L.slot_r, 854, 295, 141, 240);
}

// ── rules, both panels ───────────────────────────────────────────────────────
void test_left_column_stacks_without_overlap(void) {
    for (int p = 0; p < 2; p++) {
        const Layout L = compute(PW[p], PH[p]);
        TEST_ASSERT_TRUE(L.band.b() <= L.art.y);
        TEST_ASSERT_TRUE(L.art.b() <= L.row.y);
        TEST_ASSERT_TRUE(L.row.b() <= PH[p]);
        TEST_ASSERT_EQUAL_INT(PH[p], L.band.h + L.art.h + L.row.h);
        TEST_ASSERT_EQUAL_INT(L.art.w, L.art.h);
        TEST_ASSERT_TRUE(L.col_w < L.rcol.x);
        TEST_ASSERT_TRUE(L.art.r() <= L.col_w);
    }
}

void test_buttons_disjoint_inside_row_and_play_centred(void) {
    for (int p = 0; p < 2; p++) {
        const Layout L = compute(PW[p], PH[p]);
        for (int i = 0; i < N_BTN; i++) {
            TEST_ASSERT_TRUE(contains(L.row, L.btn[i]));
            TEST_ASSERT_TRUE(L.btn[i].b() + L.btn_ext <= PH[p]);
            const Rect ei = { L.btn[i].x - L.btn_ext, L.btn[i].y - L.btn_ext,
                              L.btn[i].w + 2 * L.btn_ext, L.btn[i].h + 2 * L.btn_ext };
            TEST_ASSERT_TRUE(ei.w >= 44);
            for (int j = i + 1; j < N_BTN; j++) {
                const Rect ej = { L.btn[j].x - L.btn_ext, L.btn[j].y - L.btn_ext,
                                  L.btn[j].w + 2 * L.btn_ext, L.btn[j].h + 2 * L.btn_ext };
                TEST_ASSERT_FALSE(overlaps(ei, ej));
                TEST_ASSERT_FALSE(overlaps(L.btn[i], L.btn[j]));
            }
            if (i != BTN_PLAY) TEST_ASSERT_TRUE(L.btn[BTN_PLAY].w > L.btn[i].w);
        }
        const int pc = L.btn[BTN_PLAY].x + L.btn[BTN_PLAY].w / 2;
        TEST_ASSERT_INT_WITHIN(1, L.col_w / 2, pc);
    }
}

void test_everything_inside_panel(void) {
    for (int p = 0; p < 2; p++) {
        const Layout L = compute(PW[p], PH[p]);
        const Rect panel = { 0, 0, PW[p], PH[p] };
        TEST_ASSERT_TRUE(contains(panel, L.band));
        TEST_ASSERT_TRUE(contains(panel, L.art));
        TEST_ASSERT_TRUE(contains(panel, L.row));
        TEST_ASSERT_TRUE(contains(panel, L.rcol));
        TEST_ASSERT_TRUE(contains(panel, L.next_up));
        TEST_ASSERT_TRUE(contains(panel, L.ring));
        TEST_ASSERT_TRUE(contains(panel, L.root));
        TEST_ASSERT_TRUE(contains(panel, L.tiles));
        TEST_ASSERT_TRUE(contains(L.rcol, L.root));
        TEST_ASSERT_TRUE(contains(L.rcol, L.tiles));
        TEST_ASSERT_TRUE(contains(L.rcol, L.next_up));
    }
}

void test_ring_and_tiles(void) {
    for (int p = 0; p < 2; p++) {
        const Layout L = compute(PW[p], PH[p]);
        const int old_d = smin(148, PW[p], PH[p]);
        TEST_ASSERT_TRUE(L.ring.w * 100 >= old_d * 115);   // at least 1.15x the old ring
        TEST_ASSERT_EQUAL_INT(L.ring.w, L.ring.h);
        TEST_ASSERT_TRUE(L.arc_w >= 18);
        TEST_ASSERT_TRUE(contains(L.root, L.ring));
        TEST_ASSERT_TRUE(L.root.b() <= L.tiles.y);          // ring sits above the tiles
        TEST_ASSERT_TRUE(L.next_up.b() < L.root.y);         // text block clears the ring
        TEST_ASSERT_TRUE(L.tiles.h >= 44);
        TEST_ASSERT_TRUE(L.slot_l.w >= smin(100, PW[p], PH[p]));
        TEST_ASSERT_TRUE(L.slot_r.w >= smin(100, PW[p], PH[p]));
        TEST_ASSERT_FALSE(overlaps(L.slot_l, L.root));
        TEST_ASSERT_FALSE(overlaps(L.slot_r, L.root));
        TEST_ASSERT_FALSE(overlaps(L.slot_l, L.tiles));
        TEST_ASSERT_FALSE(overlaps(L.slot_r, L.tiles));
    }
}

void test_art_overlays_inside_art_and_disjoint(void) {
    for (int p = 0; p < 2; p++) {
        const Layout L = compute(PW[p], PH[p]);
        TEST_ASSERT_TRUE(contains(L.art, L.scrim));
        TEST_ASSERT_TRUE(contains(L.art, L.chip));
        TEST_ASSERT_TRUE(contains(L.art, L.status));
        TEST_ASSERT_TRUE(contains(L.art, L.fav_caption));
        TEST_ASSERT_TRUE(contains(L.art, L.fav_chip));
        TEST_ASSERT_FALSE(overlaps(L.chip, L.status));
        TEST_ASSERT_FALSE(overlaps(L.chip, L.scrim));
        TEST_ASSERT_FALSE(overlaps(L.status, L.scrim));
        TEST_ASSERT_FALSE(overlaps(L.fav_chip, L.fav_caption));
        for (int i = 0; i < N_FAV; i++) {
            TEST_ASSERT_TRUE(contains(L.art, L.fav_tile[i]));
            TEST_ASSERT_TRUE(L.fav_tile[i].w >= 44 && L.fav_tile[i].h >= 44);
            TEST_ASSERT_FALSE(overlaps(L.fav_tile[i], L.fav_chip));
            TEST_ASSERT_FALSE(overlaps(L.fav_tile[i], L.fav_caption));
            for (int j = i + 1; j < N_FAV; j++)
                TEST_ASSERT_FALSE(overlaps(L.fav_tile[i], L.fav_tile[j]));
        }
    }
}

// ── idle decision ────────────────────────────────────────────────────────────
static IdleIn in(TransportState ts, int queue = 0, bool stream = false,
                 bool link_down = false, bool have = true) {
    IdleIn i; i.ts = ts; i.queue = queue; i.stream = stream;
    i.linkDown = link_down; i.haveDevice = have;
    return i;
}

void test_isidle_table(void) {
    TEST_ASSERT_TRUE(isIdle(in(TS_STOPPED), false));
    TEST_ASSERT_TRUE(isIdle(in(TS_NO_MEDIA), false));
    TEST_ASSERT_FALSE(isIdle(in(TS_STOPPED, 5), true));          // queue to resume
    TEST_ASSERT_FALSE(isIdle(in(TS_STOPPED, 0, true), true));    // radio, line-in, TV
    TEST_ASSERT_FALSE(isIdle(in(TS_PAUSED), true));
    TEST_ASSERT_FALSE(isIdle(in(TS_PLAYING), true));
    TEST_ASSERT_FALSE(isIdle(in(TS_TRANSITIONING), true));
}

void test_isidle_keeps_last_without_a_reading(void) {
    TEST_ASSERT_TRUE(isIdle(in(TS_PLAYING, 0, false, true), true));
    TEST_ASSERT_FALSE(isIdle(in(TS_STOPPED, 0, false, true), false));
    TEST_ASSERT_TRUE(isIdle(in(TS_STOPPED, 0, false, false, false), true));
    TEST_ASSERT_FALSE(isIdle(in(TS_STOPPED, 0, false, false, false), false));
    TEST_ASSERT_TRUE(isIdle(in(TS_UNKNOWN), true));
    TEST_ASSERT_FALSE(isIdle(in(TS_UNKNOWN), false));
}

void test_gate_shows_only_after_2s(void) {
    IdleGate g;
    TEST_ASSERT_FALSE(g.update(in(TS_STOPPED), 1000));
    TEST_ASSERT_FALSE(g.update(in(TS_STOPPED), 2999));
    TEST_ASSERT_TRUE(g.update(in(TS_STOPPED), 3000));
    TEST_ASSERT_TRUE(g.update(in(TS_NO_MEDIA), 9000));
}

void test_gate_leaves_at_once(void) {
    IdleGate g;
    g.update(in(TS_STOPPED), 0);
    TEST_ASSERT_TRUE(g.update(in(TS_STOPPED), 2500));
    TEST_ASSERT_FALSE(g.update(in(TS_TRANSITIONING), 2600));
    TEST_ASSERT_FALSE(g.update(in(TS_PLAYING), 2700));
}

void test_gate_500ms_gap_never_shows(void) {
    IdleGate g;
    // Playing, then a short HLS gap reported as stopped, then playing again.
    TEST_ASSERT_FALSE(g.update(in(TS_PLAYING), 0));
    TEST_ASSERT_FALSE(g.update(in(TS_STOPPED), 1000));
    TEST_ASSERT_FALSE(g.update(in(TS_STOPPED), 1500));
    TEST_ASSERT_FALSE(g.update(in(TS_PLAYING), 1500));
}

void test_gate_interrupted_run_restarts_the_2s(void) {
    IdleGate g;
    g.update(in(TS_STOPPED), 0);
    g.update(in(TS_STOPPED), 1500);
    g.update(in(TS_PAUSED), 1800);
    TEST_ASSERT_FALSE(g.update(in(TS_STOPPED), 2000));   // new run starts here
    TEST_ASSERT_FALSE(g.update(in(TS_STOPPED), 3999));
    TEST_ASSERT_TRUE(g.update(in(TS_STOPPED), 4000));
}

void test_gate_boot_with_unreachable_speaker_shows_nothing(void) {
    IdleGate g;
    TEST_ASSERT_FALSE(g.update(in(TS_UNKNOWN, 0, false, true, false), 0));
    TEST_ASSERT_FALSE(g.update(in(TS_UNKNOWN, 0, false, true, false), 60000));
}

void test_gate_link_down_keeps_the_grid(void) {
    IdleGate g;
    g.update(in(TS_STOPPED), 0);
    TEST_ASSERT_TRUE(g.update(in(TS_STOPPED), 2000));
    TEST_ASSERT_TRUE(g.update(in(TS_UNKNOWN, 0, false, true), 2100));
}

void test_gate_survives_millis_wrap(void) {
    IdleGate g;
    const uint32_t t0 = 0xFFFFFC00u;                     // 1024 ms before the wrap
    TEST_ASSERT_FALSE(g.update(in(TS_STOPPED), t0));
    TEST_ASSERT_FALSE(g.update(in(TS_STOPPED), t0 + 1500));   // wrapped
    TEST_ASSERT_TRUE(g.update(in(TS_STOPPED), t0 + 2000));
}

void test_gate_reset(void) {
    IdleGate g;
    g.update(in(TS_STOPPED), 0);
    g.update(in(TS_STOPPED), 2000);
    g.reset();
    TEST_ASSERT_FALSE(g.update(in(TS_UNKNOWN), 2100));
}

// ── favorites state ──────────────────────────────────────────────────────────
void test_favstate(void) {
    TEST_ASSERT_EQUAL_INT(FAV_GRID, favState(3, 100000, 0));
    TEST_ASSERT_EQUAL_INT(FAV_LOADING, favState(0, 0, 0));
    TEST_ASSERT_EQUAL_INT(FAV_LOADING, favState(0, 14999, 0));
    TEST_ASSERT_EQUAL_INT(FAV_EMPTY, favState(0, 15000, 0));
    TEST_ASSERT_EQUAL_INT(FAV_LOADING, favState(0, 0xFFFFFFF0u + 20, 0xFFFFFFF0u));   // wrap
    TEST_ASSERT_EQUAL_INT(FAV_EMPTY, favState(0, 15000u - 16u, 0xFFFFFFF0u));
}

int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_values_4inch);
    RUN_TEST(test_values_7inch);
    RUN_TEST(test_left_column_stacks_without_overlap);
    RUN_TEST(test_buttons_disjoint_inside_row_and_play_centred);
    RUN_TEST(test_everything_inside_panel);
    RUN_TEST(test_ring_and_tiles);
    RUN_TEST(test_art_overlays_inside_art_and_disjoint);
    RUN_TEST(test_isidle_table);
    RUN_TEST(test_isidle_keeps_last_without_a_reading);
    RUN_TEST(test_gate_shows_only_after_2s);
    RUN_TEST(test_gate_leaves_at_once);
    RUN_TEST(test_gate_500ms_gap_never_shows);
    RUN_TEST(test_gate_interrupted_run_restarts_the_2s);
    RUN_TEST(test_gate_boot_with_unreachable_speaker_shows_nothing);
    RUN_TEST(test_gate_link_down_keeps_the_grid);
    RUN_TEST(test_gate_survives_millis_wrap);
    RUN_TEST(test_gate_reset);
    RUN_TEST(test_favstate);
    return UNITY_END();
}
