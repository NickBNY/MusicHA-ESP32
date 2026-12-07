/**
 * Host tests for include/chip_rev_logic.h: image/silicon fit and OTA asset choice.
 *
 *     pio test -e native -f test_chip_rev
 */
#include <unity.h>
#include <string.h>
#include "chip_rev_logic.h"
using namespace chiprev;
void setUp(void) {}
void tearDown(void) {}

// The pre-rev3 libs declare v0.1..v1.99, the rev3 libs v3.1..v3.99.
static Fit preV3(unsigned chip) { return fit(chip, false, 1, 199); }
static Fit v3(unsigned chip)    { return fit(chip, true, 301, 399); }

void test_family(void) {
    TEST_ASSERT_FALSE(isRev3Family(100));
    TEST_ASSERT_FALSE(isRev3Family(103));
    TEST_ASSERT_TRUE(isRev3Family(300));
    TEST_ASSERT_TRUE(isRev3Family(302));
}
void test_v10_and_v13_fit_pre_v3_build(void) {
    TEST_ASSERT_EQUAL(FIT_OK, preV3(100));
    TEST_ASSERT_EQUAL(FIT_OK, preV3(103));
}
void test_v3x_fit_v3_build(void) {
    TEST_ASSERT_EQUAL(FIT_OK, v3(301));
    TEST_ASSERT_EQUAL(FIT_OK, v3(302));
}
void test_family_mismatch_refuses_both_ways(void) {
    TEST_ASSERT_EQUAL(FIT_REFUSE_FAMILY, preV3(302));
    TEST_ASSERT_EQUAL(FIT_REFUSE_FAMILY, preV3(300));
    TEST_ASSERT_EQUAL(FIT_REFUSE_FAMILY, v3(103));
    TEST_ASSERT_EQUAL(FIT_REFUSE_FAMILY, v3(100));
}
void test_v30_chip_on_301_build_warns_and_runs(void) {
    TEST_ASSERT_EQUAL(FIT_WARN_OUT_OF_RANGE, v3(300));
}
void test_unknown_revision_never_refuses(void) {
    TEST_ASSERT_EQUAL(FIT_UNKNOWN, preV3(0));
    TEST_ASSERT_EQUAL(FIT_UNKNOWN, v3(0));
}
void test_open_header_range_fits(void) {
    TEST_ASSERT_EQUAL(FIT_OK, fit(103, false, 0, REV_OPEN));
    TEST_ASSERT_EQUAL(FIT_REFUSE_FAMILY, fit(302, false, 0, REV_OPEN));
}
void test_format_rev(void) {
    char b[16];
    formatRev(b, sizeof b, 103);  TEST_ASSERT_EQUAL_STRING("v1.3", b);
    formatRev(b, sizeof b, 302);  TEST_ASSERT_EQUAL_STRING("v3.2", b);
    formatRev(b, sizeof b, 100);  TEST_ASSERT_EQUAL_STRING("v1.0", b);
    formatRev(b, sizeof b, REV_OPEN); TEST_ASSERT_EQUAL_STRING("open", b);
    formatRev(b, sizeof b, 0);    TEST_ASSERT_EQUAL_STRING("?", b);
    formatRev(b, 3, 103);         TEST_ASSERT_EQUAL_STRING("v1", b);   // truncates, stays terminated
}
void test_ota_asset_4inch(void) {
    OtaAsset a = otaAsset(false, 103, false);
    TEST_ASSERT_EQUAL_STRING("firmware-4inch.bin", a.asset);
    TEST_ASSERT_TRUE(a.allowLegacy);
    a = otaAsset(false, 302, true);
    TEST_ASSERT_EQUAL_STRING("firmware-4inch-r3.bin", a.asset);
    TEST_ASSERT_FALSE(a.allowLegacy);
}
void test_ota_asset_follows_silicon_not_build(void) {
    // A pre-rev3 build running on v3 silicon must be offered the r3 image.
    OtaAsset a = otaAsset(false, 302, false);
    TEST_ASSERT_EQUAL_STRING("firmware-4inch-r3.bin", a.asset);
    TEST_ASSERT_FALSE(a.allowLegacy);
    // And an r3 build on v1.3 silicon the pre-rev3 image.
    a = otaAsset(false, 103, true);
    TEST_ASSERT_EQUAL_STRING("firmware-4inch.bin", a.asset);
    TEST_ASSERT_TRUE(a.allowLegacy);
}
void test_ota_asset_unknown_silicon_uses_build_family(void) {
    TEST_ASSERT_EQUAL_STRING("firmware-4inch.bin", otaAsset(false, 0, false).asset);
    TEST_ASSERT_EQUAL_STRING("firmware-4inch-r3.bin", otaAsset(false, 0, true).asset);
}
void test_ota_asset_7inch(void) {
    OtaAsset a = otaAsset(true, 103, false);
    TEST_ASSERT_EQUAL_STRING("firmware-7inch.bin", a.asset);
    TEST_ASSERT_FALSE(a.allowLegacy);
    TEST_ASSERT_EQUAL_STRING("firmware-7inch.bin", otaAsset(true, 0, false).asset);
    // No 7" build exists for v3 silicon.
    TEST_ASSERT_EQUAL_STRING("", otaAsset(true, 302, false).asset);
    TEST_ASSERT_EQUAL_STRING("", otaAsset(true, 302, true).asset);
}
void test_asset_names_do_not_substring_match_each_other(void) {
    // ui_handlers.cpp matches with String::indexOf(), so the names must not nest.
    TEST_ASSERT_NULL(strstr("firmware-4inch-r3.bin", "firmware-4inch.bin"));
    TEST_ASSERT_NULL(strstr("firmware-4inch.bin", "firmware-4inch-r3.bin"));
    TEST_ASSERT_NULL(strstr("firmware-4inch.bin", "firmware.bin"));
}

int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_family);
    RUN_TEST(test_v10_and_v13_fit_pre_v3_build);
    RUN_TEST(test_v3x_fit_v3_build);
    RUN_TEST(test_family_mismatch_refuses_both_ways);
    RUN_TEST(test_v30_chip_on_301_build_warns_and_runs);
    RUN_TEST(test_unknown_revision_never_refuses);
    RUN_TEST(test_open_header_range_fits);
    RUN_TEST(test_format_rev);
    RUN_TEST(test_ota_asset_4inch);
    RUN_TEST(test_ota_asset_follows_silicon_not_build);
    RUN_TEST(test_ota_asset_unknown_silicon_uses_build_family);
    RUN_TEST(test_ota_asset_7inch);
    RUN_TEST(test_asset_names_do_not_substring_match_each_other);
    return UNITY_END();
}
