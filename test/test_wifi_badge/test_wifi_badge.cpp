/**
 * Host tests for include/wifi_badge_logic.h
 *
 *     pio test -e native -f test_wifi_badge
 *
 * The thresholds are the boundary cases: one dB either side must change the bar count.
 */
#include <unity.h>
#include "wifi_badge_logic.h"
using namespace wifibadge;
void setUp(void) {}
void tearDown(void) {}
void test_four_bars_above_minus_60(void) {
    TEST_ASSERT_EQUAL_INT(4, litBars(-59, true, true));
    TEST_ASSERT_EQUAL_INT(4, litBars(-30, true, true));
    TEST_ASSERT_EQUAL_INT(3, litBars(-60, true, true));
}
void test_three_bars_to_minus_66(void) {
    TEST_ASSERT_EQUAL_INT(3, litBars(-61, true, true));
    TEST_ASSERT_EQUAL_INT(3, litBars(-66, true, true));
    TEST_ASSERT_EQUAL_INT(2, litBars(-67, true, true));
}
void test_two_bars_to_minus_74(void) {
    TEST_ASSERT_EQUAL_INT(2, litBars(-74, true, true));
    TEST_ASSERT_EQUAL_INT(1, litBars(-75, true, true));
}
void test_one_bar_when_weak(void) {
    TEST_ASSERT_EQUAL_INT(1, litBars(-76, true, true));
    TEST_ASSERT_EQUAL_INT(1, litBars(-100, true, true));
}
void test_disconnected_is_zero_whatever_the_sample(void) {
    TEST_ASSERT_EQUAL_INT(0, litBars(-40, false, true));
    TEST_ASSERT_EQUAL_INT(0, litBars(-40, false, false));
    TEST_ASSERT_EQUAL_INT(0, litBars(-100, false, true));
}
void test_connected_without_sample_is_unknown(void) {
    TEST_ASSERT_EQUAL_INT(-1, litBars(0, true, false));
    TEST_ASSERT_EQUAL_INT(-1, litBars(-40, true, false));
}
int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_four_bars_above_minus_60);
    RUN_TEST(test_three_bars_to_minus_66);
    RUN_TEST(test_two_bars_to_minus_74);
    RUN_TEST(test_one_bar_when_weak);
    RUN_TEST(test_disconnected_is_zero_whatever_the_sample);
    RUN_TEST(test_connected_without_sample_is_unknown);
    return UNITY_END();
}
