/**
 * Host tests for include/geo_locale_logic.h and include/tz_table.h
 *
 *     pio test -e native -f test_geo_locale
 */
#include <string.h>
#include <unity.h>
#include "geo_locale_logic.h"

using namespace geo;

void setUp(void) {}
void tearDown(void) {}

static void expectZone(const char* iana, const char* posix) {
    const char* p = posixForIana(iana);
    TEST_ASSERT_NOT_NULL_MESSAGE(p, iana);
    TEST_ASSERT_EQUAL_STRING_MESSAGE(posix, p, iana);
}

void test_zones_north_america(void) {
    expectZone("America/New_York", "EST5EDT,M3.2.0,M11.1.0");
    expectZone("America/Chicago", "CST6CDT,M3.2.0,M11.1.0");
    expectZone("America/Los_Angeles", "PST8PDT,M3.2.0,M11.1.0");
    expectZone("America/Toronto", "EST5EDT,M3.2.0,M11.1.0");
    expectZone("America/Phoenix", "MST7");
}

void test_zones_europe(void) {
    expectZone("Europe/London", "GMT0BST,M3.5.0/1,M10.5.0");
    expectZone("Europe/Berlin", "CET-1CEST,M3.5.0,M10.5.0/3");
    expectZone("Europe/Paris", "CET-1CEST,M3.5.0,M10.5.0/3");
    expectZone("Europe/Kiev", "EET-2EEST,M3.5.0/3,M10.5.0/4");
}

void test_zones_asia_pacific(void) {
    expectZone("Australia/Sydney", "AEST-10AEDT,M10.1.0,M4.1.0/3");
    expectZone("Pacific/Auckland", "NZST-12NZDT,M9.5.0,M4.1.0/3");
    expectZone("Asia/Kolkata", "IST-5:30");
    expectZone("Asia/Calcutta", "IST-5:30");
    expectZone("Asia/Tokyo", "JST-9");
    expectZone("Asia/Saigon", "<+07>-7");
    expectZone("Asia/Singapore", "<+08>-8");
}

void test_zones_brazil_no_dst(void) {
    expectZone("America/Sao_Paulo", "<-03>3");
}

void test_clock_zones_names_all_resolve(void) {
    // Names from CLOCK_ZONES that the generator must carry (spot check across regions).
    const char* names[] = {"UTC", "Africa/Cairo", "America/St_Johns", "Asia/Kathmandu", "Atlantic/Azores",
                           "Australia/Adelaide", "America/Argentina/Buenos_Aires"};
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++)
        TEST_ASSERT_NOT_NULL_MESSAGE(posixForIana(names[i]), names[i]);
}

void test_unknown_and_null_zone(void) {
    TEST_ASSERT_NULL(posixForIana("Mars/Olympus_Mons"));
    TEST_ASSERT_NULL(posixForIana(""));
    TEST_ASSERT_NULL(posixForIana(nullptr));
}

void test_offset_fallback(void) {
    char b[32];
    TEST_ASSERT_TRUE(resolvePosix("Mars/Olympus_Mons", 19800, b, sizeof(b)));
    TEST_ASSERT_EQUAL_STRING("<+0530>-5:30", b);
    TEST_ASSERT_TRUE(resolvePosix("Mars/Olympus_Mons", -12600, b, sizeof(b)));
    TEST_ASSERT_EQUAL_STRING("<-0330>3:30", b);
    TEST_ASSERT_TRUE(resolvePosix("Mars/Olympus_Mons", 0, b, sizeof(b)));
    TEST_ASSERT_EQUAL_STRING("<+0000>0", b);
    TEST_ASSERT_TRUE(resolvePosix("Mars/Olympus_Mons", -18000, b, sizeof(b)));
    TEST_ASSERT_EQUAL_STRING("<-0500>5", b);
    TEST_ASSERT_TRUE(resolvePosix("Mars/Olympus_Mons", 45900, b, sizeof(b)));
    TEST_ASSERT_EQUAL_STRING("<+1245>-12:45", b);
}

void test_resolve_prefers_table_and_rejects_bad_offset(void) {
    char b[32] = "keep";
    TEST_ASSERT_TRUE(resolvePosix("Asia/Kolkata", 3600, b, sizeof(b)));
    TEST_ASSERT_EQUAL_STRING("IST-5:30", b);
    TEST_ASSERT_FALSE(resolvePosix("Mars/Olympus_Mons", 15 * 3600, b, sizeof(b)));
    TEST_ASSERT_EQUAL_STRING("IST-5:30", b);  // untouched on failure
    TEST_ASSERT_FALSE(resolvePosix("Mars/Olympus_Mons", 3600, b, 8));
}

static const char* OK_JSON =
    "{\"status\":\"success\",\"lat\":51.5,\"lon\":-0.12,\"city\":\"London\",\"timezone\":\"Europe/London\","
    "\"countryCode\":\"GB\",\"offset\":3600}";

void test_parse_success(void) {
    IpGeo g;
    memset(&g, 0, sizeof(g));
    TEST_ASSERT_TRUE(parseIpApi(OK_JSON, strlen(OK_JSON), g));
    TEST_ASSERT_TRUE(g.ok);
    TEST_ASSERT_EQUAL_STRING("London", g.city);
    TEST_ASSERT_EQUAL_STRING("Europe/London", g.iana);
    TEST_ASSERT_EQUAL_STRING("GB", g.country);
    TEST_ASSERT_EQUAL_INT32(3600, g.offsetSec);
    TEST_ASSERT_FLOAT_WITHIN(0.01f, 51.5f, g.lat);
    TEST_ASSERT_FLOAT_WITHIN(0.01f, -0.12f, g.lon);
}

static void expectRejected(const char* json) {
    IpGeo g;
    memset(&g, 0, sizeof(g));
    strcpy(g.city, "sentinel");
    g.offsetSec = 42;
    TEST_ASSERT_FALSE_MESSAGE(parseIpApi(json, strlen(json), g), json);
    TEST_ASSERT_FALSE(g.ok);
    TEST_ASSERT_EQUAL_STRING("sentinel", g.city);
    TEST_ASSERT_EQUAL_INT32(42, g.offsetSec);
}

void test_parse_rejects_bad_input(void) {
    expectRejected("{\"status\":\"fail\",\"message\":\"reserved range\"}");
    expectRejected("<html><body>captive portal</body></html>");
    expectRejected("{\"status\":\"success\",\"lat\":51.5,\"lon\":-0.12,\"city\":\"Lon");  // truncated
    expectRejected("");
    expectRejected("[]");
    // bad charset / length / ranges
    expectRejected("{\"status\":\"success\",\"lat\":1,\"lon\":1,\"city\":\"x\",\"timezone\":\"Europe/Lon don\","
                   "\"countryCode\":\"GB\",\"offset\":0}");
    expectRejected("{\"status\":\"success\",\"lat\":1,\"lon\":1,\"city\":\"x\",\"timezone\":\"A/BBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBB\","
                   "\"countryCode\":\"GB\",\"offset\":0}");
    expectRejected("{\"status\":\"success\",\"lat\":1,\"lon\":1,\"city\":\"x\",\"timezone\":\"Europe/London\","
                   "\"countryCode\":\"gb\",\"offset\":0}");
    expectRejected("{\"status\":\"success\",\"lat\":1,\"lon\":1,\"city\":\"x\",\"timezone\":\"Europe/London\","
                   "\"countryCode\":\"GBR\",\"offset\":0}");
    expectRejected("{\"status\":\"success\",\"lat\":91,\"lon\":1,\"city\":\"x\",\"timezone\":\"Europe/London\","
                   "\"countryCode\":\"GB\",\"offset\":0}");
    expectRejected("{\"status\":\"success\",\"lat\":1,\"lon\":181,\"city\":\"x\",\"timezone\":\"Europe/London\","
                   "\"countryCode\":\"GB\",\"offset\":0}");
    expectRejected("{\"status\":\"success\",\"lat\":1,\"lon\":1,\"city\":\"x\",\"timezone\":\"Europe/London\","
                   "\"countryCode\":\"GB\",\"offset\":54000}");
    expectRejected("{\"status\":\"success\",\"lat\":1,\"lon\":1,\"city\":\"x\",\"countryCode\":\"GB\",\"offset\":0}");
}

void test_imperial_countries(void) {
    const char* yes[] = {"US", "PR", "GU", "VI", "AS", "MP", "LR", "BS", "BZ", "KY", "PW", "FM", "MH"};
    for (size_t i = 0; i < sizeof(yes) / sizeof(yes[0]); i++)
        TEST_ASSERT_TRUE_MESSAGE(isImperialCountry(yes[i]), yes[i]);
    const char* no[] = {"GB", "CA", "MX", "DE", "AU", "IN", "", "us", "USA"};
    for (size_t i = 0; i < sizeof(no) / sizeof(no[0]); i++)
        TEST_ASSERT_FALSE_MESSAGE(isImperialCountry(no[i]), no[i]);
    TEST_ASSERT_FALSE(isImperialCountry(nullptr));
}

void test_default_12h_countries(void) {
    const char* yes[] = {"US", "PR", "GU", "VI", "AS", "MP", "CA", "AU", "NZ", "IN", "PH", "EG", "SA"};
    for (size_t i = 0; i < sizeof(yes) / sizeof(yes[0]); i++)
        TEST_ASSERT_TRUE_MESSAGE(default12hCountry(yes[i]), yes[i]);
    TEST_ASSERT_FALSE(default12hCountry("GB"));
    TEST_ASSERT_FALSE(default12hCountry("DE"));
    TEST_ASSERT_FALSE(default12hCountry(nullptr));
}

void test_table_sorted_and_unique(void) {
    TEST_ASSERT_TRUE(TZ_TABLE_COUNT > 400);
    for (unsigned i = 1; i < TZ_TABLE_COUNT; i++)
        TEST_ASSERT_TRUE_MESSAGE(strcmp(TZ_TABLE[i - 1].iana, TZ_TABLE[i].iana) < 0, TZ_TABLE[i].iana);
    for (unsigned i = 0; i < TZ_TABLE_COUNT; i++)
        TEST_ASSERT_TRUE(TZ_TABLE[i].posix < TZ_POSIX_COUNT);
    for (unsigned i = 1; i < TZ_POSIX_COUNT; i++)
        TEST_ASSERT_TRUE_MESSAGE(strcmp(TZ_POSIX[i - 1], TZ_POSIX[i]) < 0, TZ_POSIX[i]);
}

void test_every_table_name_is_found(void) {
    for (unsigned i = 0; i < TZ_TABLE_COUNT; i++)
        TEST_ASSERT_EQUAL_STRING(TZ_POSIX[TZ_TABLE[i].posix], posixForIana(TZ_TABLE[i].iana));
}

void test_decide_sequences(void) {
    char a[64], b[64], c[64];
    makeKey("Europe/London", "GB", a, sizeof(a));
    makeKey("America/New_York", "US", b, sizeof(b));
    makeKey("Europe/Paris", "FR", c, sizeof(c));
    TEST_ASSERT_EQUAL_STRING("Europe/London|GB", a);
    // no cache: first answer applies
    TEST_ASSERT_TRUE(decide(false, "", "", a, 0) == Verdict::Apply);
    // same as cache
    TEST_ASSERT_TRUE(decide(true, a, "", a, 100) == Verdict::Hold);
    // single different answer: confirm, not apply
    TEST_ASSERT_TRUE(decide(true, a, "", b, 100) == Verdict::Confirm);
    // second identical different answer: apply
    TEST_ASSERT_TRUE(decide(true, a, b, b, 100) == Verdict::Apply);
    // pending differs from the new result: confirm again
    TEST_ASSERT_TRUE(decide(true, a, b, c, 100) == Verdict::Confirm);
    // glitch then return to cache: hold
    TEST_ASSERT_TRUE(decide(true, a, b, a, 100) == Verdict::Hold);
    // unknown age (0) never stale
    TEST_ASSERT_TRUE(decide(true, a, "", b, 0) == Verdict::Confirm);
}

void test_decide_stale_override_boundary(void) {
    const char* a = "Europe/London|GB";
    const char* b = "America/New_York|US";
    TEST_ASSERT_TRUE(decide(true, a, "", b, STALE_SEC) == Verdict::Confirm);
    TEST_ASSERT_TRUE(decide(true, a, "", b, STALE_SEC + 1) == Verdict::Apply);
    // 24 h old is not stale
    TEST_ASSERT_TRUE(decide(true, a, "", b, 24u * 3600u) == Verdict::Confirm);
}

void test_units_effective(void) {
    TEST_ASSERT_TRUE(unitsEffective(1, false, false));
    TEST_ASSERT_FALSE(unitsEffective(2, true, true));
    TEST_ASSERT_TRUE(unitsEffective(0, true, true));
    TEST_ASSERT_FALSE(unitsEffective(0, true, false));
    TEST_ASSERT_FALSE(unitsEffective(0, false, true));  // no cache: metric
}

void test_due_wraps(void) {
    TEST_ASSERT_TRUE(due(100, 100));
    TEST_ASSERT_FALSE(due(99, 100));
    // deadline set just before the 32-bit wrap, now just after
    TEST_ASSERT_TRUE(due(5u, 0xFFFFFFF0u + 4u));
    TEST_ASSERT_FALSE(due(0xFFFFFFF0u, 0xFFFFFFF0u + 20u));
}

void test_retry_delay_doubles_to_ceiling(void) {
    TEST_ASSERT_EQUAL_UINT32(RETRY_MIN_MS, retryDelayMs(0));
    TEST_ASSERT_EQUAL_UINT32(RETRY_MIN_MS, retryDelayMs(1));
    TEST_ASSERT_EQUAL_UINT32(2 * RETRY_MIN_MS, retryDelayMs(2));
    TEST_ASSERT_EQUAL_UINT32(4 * RETRY_MIN_MS, retryDelayMs(3));
    TEST_ASSERT_EQUAL_UINT32(RETRY_MAX_MS, retryDelayMs(5));
    TEST_ASSERT_EQUAL_UINT32(RETRY_MAX_MS, retryDelayMs(255));
}

int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_zones_north_america);
    RUN_TEST(test_zones_europe);
    RUN_TEST(test_zones_asia_pacific);
    RUN_TEST(test_zones_brazil_no_dst);
    RUN_TEST(test_clock_zones_names_all_resolve);
    RUN_TEST(test_unknown_and_null_zone);
    RUN_TEST(test_offset_fallback);
    RUN_TEST(test_resolve_prefers_table_and_rejects_bad_offset);
    RUN_TEST(test_parse_success);
    RUN_TEST(test_parse_rejects_bad_input);
    RUN_TEST(test_imperial_countries);
    RUN_TEST(test_default_12h_countries);
    RUN_TEST(test_table_sorted_and_unique);
    RUN_TEST(test_every_table_name_is_found);
    RUN_TEST(test_decide_sequences);
    RUN_TEST(test_decide_stale_override_boundary);
    RUN_TEST(test_units_effective);
    RUN_TEST(test_due_wraps);
    RUN_TEST(test_retry_delay_doubles_to_ceiling);
    return UNITY_END();
}
