/**
 * Host tests for include/wifi_creds_logic.h: the "never lose the saved Wi-Fi
 * password" rules and the reconnect gate.
 *
 *     pio test -e native -f test_wifi_creds
 */
#include <unity.h>
#include <string.h>
#include <map>
#include <string>
#include "wifi_creds_logic.h"
using namespace wifi_creds;
void setUp(void) {}
void tearDown(void) {}
// A map-backed store. failPutAt: that put and all after it are dropped (power
// loss); corruptKey/corruptValue: that key reads back wrong while it holds that value.
struct MapStore {
    std::map<std::string, std::string> m;
    int puts = 0;
    int failPutAt = 0;
    std::string corruptKey, corruptValue;
    bool get(const char* k, char* out, size_t cap) {
        auto it = m.find(k);
        if (it == m.end()) return false;
        std::string v = it->second;
        if (corruptKey == k && v == corruptValue) v += "x";
        strncpy(out, v.c_str(), cap - 1); out[cap - 1] = 0;
        return true;
    }
    bool put(const char* k, const char* v) {
        puts++;
        if (failPutAt && puts >= failPutAt) return false;
        m[k] = v; return true;
    }
    void remove(const char* k) { m.erase(k); }
};
static Pair cur(MapStore& s) { Pair p; readCurrent(s, p); return p; }
static Pair bak(MapStore& s) { Pair p; readBackup(s, p); return p; }
void test_first_save_writes_pair_and_check(void) {
    MapStore s;
    TEST_ASSERT_EQUAL(SAVE_OK, save(s, Pair("Home", "secret1")));
    TEST_ASSERT_EQUAL_STRING("Home", cur(s).ssid);
    TEST_ASSERT_EQUAL_STRING("secret1", cur(s).pass);
    TEST_ASSERT_TRUE(bak(s).empty());
    uint32_t ck; TEST_ASSERT_TRUE(readCheck(s, ck));
    TEST_ASSERT_EQUAL_UINT32(hashPair(Pair("Home", "secret1")), ck);
}
void test_empty_ssid_refused(void) {
    MapStore s;
    TEST_ASSERT_EQUAL(SAVE_EMPTY, save(s, Pair("", "x")));
    TEST_ASSERT_EQUAL(0, (int)s.m.size());
}
void test_same_pair_writes_nothing(void) {
    MapStore s;
    save(s, Pair("Home", "pw"));
    const int before = s.puts;
    TEST_ASSERT_EQUAL(SAVE_UNCHANGED, save(s, Pair("Home", "pw")));
    TEST_ASSERT_EQUAL(before, s.puts);
}
void test_new_pair_moves_old_to_backup(void) {
    MapStore s;
    save(s, Pair("Home", "pw1"));
    TEST_ASSERT_EQUAL(SAVE_OK, save(s, Pair("Office", "pw2")));
    TEST_ASSERT_EQUAL_STRING("Office", cur(s).ssid);
    TEST_ASSERT_EQUAL_STRING("Home", bak(s).ssid);
    TEST_ASSERT_EQUAL_STRING("pw1", bak(s).pass);
}
void test_failed_new_password_keeps_old(void) {
    // A failed attempt never reaches save(): the Pending is dropped and the
    // store is untouched.
    MapStore s;
    save(s, Pair("Home", "good"));
    const auto snapshot = s.m;
    Pending p; p.arm(Pair("Home", "typo"));
    TEST_ASSERT_FALSE(p.due(false, ""));
    p.drop();
    TEST_ASSERT_FALSE(p.due(true, "Home"));
    TEST_ASSERT_TRUE(snapshot == s.m);
}
void test_pending_only_persists_for_the_connected_ssid(void) {
    // The old loss path: failed try on B, saved network A reconnects, the pending B pair was written over A.
    Pending p; p.arm(Pair("B", "wrong"));
    TEST_ASSERT_FALSE(p.due(true, "A"));
    TEST_ASSERT_TRUE(p.due(true, "B"));
    TEST_ASSERT_FALSE(p.due(false, "B"));
    TEST_ASSERT_FALSE(p.due(true, nullptr));
}
void test_rollback_restores_backup(void) {
    MapStore s;
    save(s, Pair("Home", "pw1"));
    save(s, Pair("Guest", "pw2"));
    TEST_ASSERT_EQUAL(RB_OK, rollback(s));
    TEST_ASSERT_EQUAL_STRING("Home", cur(s).ssid);
    TEST_ASSERT_EQUAL_STRING("pw1", cur(s).pass);
    TEST_ASSERT_EQUAL_STRING("Home", bak(s).ssid);
    TEST_ASSERT_EQUAL(REC_NONE, recover(s));
}
void test_rollback_without_backup(void) {
    MapStore s;
    save(s, Pair("Home", "pw1"));
    TEST_ASSERT_EQUAL(RB_NO_BACKUP, rollback(s));
    TEST_ASSERT_EQUAL_STRING("Home", cur(s).ssid);
}
void test_forget_removes_everything(void) {
    MapStore s;
    save(s, Pair("Home", "pw1"));
    save(s, Pair("Office", "pw2"));
    forget(s);
    TEST_ASSERT_EQUAL(0, (int)s.m.size());
}
void test_readback_mismatch_restores_previous(void) {
    MapStore s;
    save(s, Pair("Home", "pw1"));
    s.corruptKey = "ssid"; s.corruptValue = "Office";
    TEST_ASSERT_EQUAL(SAVE_VERIFY_FAILED, save(s, Pair("Office", "pw2")));
    s.corruptKey = "";
    TEST_ASSERT_EQUAL_STRING("Home", cur(s).ssid);
    TEST_ASSERT_EQUAL_STRING("pw1", cur(s).pass);
}
void test_backup_write_failure_leaves_current_untouched(void) {
    MapStore s;
    save(s, Pair("Home", "pw1"));
    s.failPutAt = s.puts + 2;         // check write ok, first backup put fails
    TEST_ASSERT_EQUAL(SAVE_BACKUP_FAILED, save(s, Pair("Office", "pw2")));
    s.failPutAt = 0;
    TEST_ASSERT_EQUAL_STRING("Home", cur(s).ssid);
    TEST_ASSERT_EQUAL_STRING("pw1", cur(s).pass);
}
void test_torn_write_is_rolled_back_at_boot(void) {
    // Power loss at every put of a save: after recover() the pair is old or new, never mixed.
    for (int cut = 1; cut <= 9; cut++) {
        MapStore s;
        save(s, Pair("Home", "pw1"));
        s.failPutAt = s.puts + cut;
        save(s, Pair("Office", "pw2"));
        s.failPutAt = 0;
        recover(s);
        const Pair c = cur(s);
        const bool old = c.same(Pair("Home", "pw1"));
        const bool fresh = c.same(Pair("Office", "pw2"));
        TEST_ASSERT_TRUE_MESSAGE(old || fresh, "mixed pair after recover");
    }
}
void test_interrupted_rollback_completes_at_boot(void) {
    MapStore s;
    save(s, Pair("Home", "pw1"));
    save(s, Pair("Guest", "pw2"));
    s.failPutAt = s.puts + 3;         // check ok, pass ok, ssid lost
    rollback(s);
    s.failPutAt = 0;
    recover(s);
    TEST_ASSERT_EQUAL_STRING("Home", cur(s).ssid);
    TEST_ASSERT_EQUAL_STRING("pw1", cur(s).pass);
}
void test_recover_ignores_legacy_store(void) {
    MapStore s;                        // saved by older firmware: no check word
    s.m["ssid"] = "Home"; s.m["pass"] = "pw";
    TEST_ASSERT_EQUAL(REC_NONE, recover(s));
    TEST_ASSERT_EQUAL_STRING("Home", cur(s).ssid);
}
void test_outcome_text(void) {
    TEST_ASSERT_EQUAL_STRING("Connected", outcomeText(outcomeFor(true, true, true)));
    TEST_ASSERT_EQUAL_STRING("Wrong password", outcomeText(outcomeFor(false, true, true)));
    TEST_ASSERT_EQUAL_STRING("Network not found", outcomeText(outcomeFor(false, false, true)));
    TEST_ASSERT_EQUAL_STRING("Timed out", outcomeText(outcomeFor(false, false, false)));
}
void test_gate_busy_and_cooldown(void) {
    ReconnectGate g;
    TEST_ASSERT_EQUAL(GATE_GO, g.tryStart(1000, 5000));
    TEST_ASSERT_EQUAL(GATE_BUSY, g.tryStart(1001, 5000));
    g.end(20000);
    TEST_ASSERT_EQUAL(GATE_COOLDOWN, g.tryStart(24999, 5000));
    TEST_ASSERT_EQUAL_UINT32(1, g.cooldownLeftS(24999, 5000));
    TEST_ASSERT_EQUAL(GATE_GO, g.tryStart(25000, 5000));
}
void test_gate_survives_millis_wrap(void) {
    ReconnectGate g;
    g.tryStart(0xFFFFF000u, 5000);
    g.end(0xFFFFFF00u);
    TEST_ASSERT_EQUAL(GATE_COOLDOWN, g.tryStart(0x00000100u, 5000));   // 512 ms after, across the wrap
    TEST_ASSERT_EQUAL(GATE_GO, g.tryStart(0x00001400u, 5000));          // 5.4 s after
}
void test_gate_long_idle_age_is_go(void) {
    ReconnectGate g;
    g.tryStart(1000, 5000);
    g.end(1000);
    TEST_ASSERT_EQUAL(GATE_GO, g.tryStart(1000u + 0x90000000u, 5000));   // 41 days idle
    TEST_ASSERT_EQUAL_UINT32(0, g.cooldownLeftS(1000u + 0x90000000u, 5000));
}
void test_gate_short_age_across_wrap_stays_cooldown(void) {
    ReconnectGate g;
    g.tryStart(0xFFFFFC00u, 5000);
    g.end(0xFFFFFC00u);
    TEST_ASSERT_EQUAL(GATE_COOLDOWN, g.tryStart(0x00000400u, 5000));     // 2 s after, across the wrap
    TEST_ASSERT_EQUAL_UINT32(3, g.cooldownLeftS(0x00000400u, 5000));
}
int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_first_save_writes_pair_and_check);
    RUN_TEST(test_empty_ssid_refused);
    RUN_TEST(test_same_pair_writes_nothing);
    RUN_TEST(test_new_pair_moves_old_to_backup);
    RUN_TEST(test_failed_new_password_keeps_old);
    RUN_TEST(test_pending_only_persists_for_the_connected_ssid);
    RUN_TEST(test_rollback_restores_backup);
    RUN_TEST(test_rollback_without_backup);
    RUN_TEST(test_forget_removes_everything);
    RUN_TEST(test_readback_mismatch_restores_previous);
    RUN_TEST(test_backup_write_failure_leaves_current_untouched);
    RUN_TEST(test_torn_write_is_rolled_back_at_boot);
    RUN_TEST(test_interrupted_rollback_completes_at_boot);
    RUN_TEST(test_recover_ignores_legacy_store);
    RUN_TEST(test_outcome_text);
    RUN_TEST(test_gate_busy_and_cooldown);
    RUN_TEST(test_gate_survives_millis_wrap);
    RUN_TEST(test_gate_long_idle_age_is_go);
    RUN_TEST(test_gate_short_age_across_wrap_stays_cooldown);
    return UNITY_END();
}
