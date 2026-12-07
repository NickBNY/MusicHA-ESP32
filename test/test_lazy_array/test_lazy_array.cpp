/**
 * Host tests for include/lazy_array.h
 *
 *     pio test -e native -f test_lazy_array
 */
#include <unity.h>
#include <string>
#include "lazy_array.h"

using Arr = LazyArray<std::string, 4>;

static int s_alloc_calls = 0;
static void* failing_alloc(size_t) { s_alloc_calls++; return nullptr; }

void setUp(void) { lazy_array_detail::alloc_override = nullptr; s_alloc_calls = 0; }
void tearDown(void) { lazy_array_detail::alloc_override = nullptr; }

void test_starts_unallocated(void) {
    Arr a;
    TEST_ASSERT_FALSE(a.allocated());
}
void test_const_read_does_not_allocate(void) {
    const Arr a;
    TEST_ASSERT_EQUAL_STRING("", a[2].c_str());
    TEST_ASSERT_FALSE(a.allocated());
}
void test_ensure_allocates_once(void) {
    Arr a;
    TEST_ASSERT_TRUE(a.ensure());
    TEST_ASSERT_TRUE(a.allocated());
    a[1] = "x";
    TEST_ASSERT_TRUE(a.ensure());   // second call keeps contents
    TEST_ASSERT_EQUAL_STRING("x", a[1].c_str());
}
void test_nonconst_access_allocates_and_stores(void) {
    Arr a;
    a[3] = "last";
    TEST_ASSERT_TRUE(a.allocated());
    const Arr& c = a;
    TEST_ASSERT_EQUAL_STRING("last", c[3].c_str());
    TEST_ASSERT_EQUAL_STRING("", c[0].c_str());
}
void test_copy_is_deep(void) {
    Arr a;
    a[0] = "one";
    Arr b(a);
    b[0] = "changed";
    TEST_ASSERT_EQUAL_STRING("one", a[0].c_str());
    TEST_ASSERT_EQUAL_STRING("changed", b[0].c_str());
}
void test_copy_of_unallocated_allocates_nothing(void) {
    Arr a;
    Arr b(a);
    TEST_ASSERT_FALSE(b.allocated());
}
void test_assignment_is_deep(void) {
    Arr a, b;
    a[2] = "two";
    b = a;
    a[2] = "mutated";
    TEST_ASSERT_EQUAL_STRING("two", b[2].c_str());
}
void test_assign_unallocated_frees_target(void) {
    Arr a, b;
    b[0] = "stale";
    TEST_ASSERT_TRUE(b.allocated());
    b = a;
    TEST_ASSERT_FALSE(b.allocated());
}
void test_self_assignment_keeps_contents(void) {
    Arr a;
    a[1] = "keep";
    Arr& r = a;
    a = r;
    TEST_ASSERT_TRUE(a.allocated());
    TEST_ASSERT_EQUAL_STRING("keep", a[1].c_str());
    Arr u;
    Arr& ur = u;
    u = ur;
    TEST_ASSERT_FALSE(u.allocated());
}
void test_allocation_failure(void) {
    lazy_array_detail::alloc_override = failing_alloc;
    Arr a;
    TEST_ASSERT_FALSE(a.ensure());
    TEST_ASSERT_FALSE(a.allocated());
    // operator[] still returns something usable and does not store.
    a[0] = "lost";
    TEST_ASSERT_FALSE(a.allocated());
    TEST_ASSERT_TRUE(s_alloc_calls >= 2);
}
void test_assign_when_allocation_fails_ends_empty(void) {
    Arr src;
    src[0] = "v";
    Arr dst;
    lazy_array_detail::alloc_override = failing_alloc;
    dst = src;
    TEST_ASSERT_FALSE(dst.allocated());
    Arr cp(src);
    TEST_ASSERT_FALSE(cp.allocated());
}
void test_destructor_runs_for_every_element(void) {
    // Elements with heap storage: a leak or double free shows under sanitizers; here
    // it at least exercises construct/destroy of long strings across a copy.
    for (int i = 0; i < 100; i++) {
        Arr a;
        a[0] = std::string(200, 'a');
        a[3] = std::string(200, 'b');
        Arr b = a;
        b = Arr();
    }
    TEST_PASS();
}
int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_starts_unallocated);
    RUN_TEST(test_const_read_does_not_allocate);
    RUN_TEST(test_ensure_allocates_once);
    RUN_TEST(test_nonconst_access_allocates_and_stores);
    RUN_TEST(test_copy_is_deep);
    RUN_TEST(test_copy_of_unallocated_allocates_nothing);
    RUN_TEST(test_assignment_is_deep);
    RUN_TEST(test_assign_unallocated_frees_target);
    RUN_TEST(test_self_assignment_keeps_contents);
    RUN_TEST(test_allocation_failure);
    RUN_TEST(test_assign_when_allocation_fails_ends_empty);
    RUN_TEST(test_destructor_runs_for_every_element);
    return UNITY_END();
}
