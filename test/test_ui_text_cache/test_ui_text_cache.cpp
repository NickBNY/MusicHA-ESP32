/**
 * Host tests for the framework-free part of include/ui_text_cache.h
 *
 *     pio test -e native -f test_ui_text_cache
 */
#include <unity.h>
#include "ui_text_cache.h"
using ui_text::textChanged;
void setUp(void) {}
void tearDown(void) {}
void test_equal_text_is_unchanged(void) {
    TEST_ASSERT_FALSE(textChanged("12:34", "12:34"));
    TEST_ASSERT_FALSE(textChanged("", ""));
}
void test_different_text_is_changed(void) {
    TEST_ASSERT_TRUE(textChanged("12:34", "12:35"));
    TEST_ASSERT_TRUE(textChanged("12:34", "12:3"));
    TEST_ASSERT_TRUE(textChanged("12:3", "12:34"));
    TEST_ASSERT_TRUE(textChanged("", "x"));
}
void test_null_current_is_changed(void) {
    TEST_ASSERT_TRUE(textChanged(nullptr, "x"));
    TEST_ASSERT_TRUE(textChanged(nullptr, ""));
    TEST_ASSERT_TRUE(textChanged(nullptr, nullptr));
}
void test_null_next_is_empty(void) {
    TEST_ASSERT_FALSE(textChanged("", nullptr));
    TEST_ASSERT_TRUE(textChanged("x", nullptr));
}
int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_equal_text_is_unchanged);
    RUN_TEST(test_different_text_is_changed);
    RUN_TEST(test_null_current_is_changed);
    RUN_TEST(test_null_next_is_empty);
    return UNITY_END();
}
