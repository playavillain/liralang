#ifndef LIRA_TEST_UTIL_H
#define LIRA_TEST_UTIL_H

#include <stdio.h>
#include <string.h>

#if defined(__GNUC__) || defined(__clang__)
#define LIRA_TEST_UNUSED __attribute__((unused))
#else
#define LIRA_TEST_UNUSED
#endif

static int tests_run = 0;
static int tests_failed = 0;

static LIRA_TEST_UNUSED void check_impl(int condition, const char *file,
                                        int line, const char *expression) {
    tests_run++;
    if (!condition) {
        tests_failed++;
        fprintf(stderr, "FAIL %s:%d: %s\n", file, line, expression);
    }
}

static LIRA_TEST_UNUSED void check_str_eq_impl(const char *actual,
                                               const char *expected,
                                               const char *file, int line) {
    tests_run++;
    if (!actual || !expected || strcmp(actual, expected) != 0) {
        tests_failed++;
        fprintf(stderr, "FAIL %s:%d: strings differ\n--- expected ---\n%s\n--- actual ---\n%s\n",
                file, line, expected ? expected : "(null)",
                actual ? actual : "(null)");
    }
}

static int test_summary(const char *suite) {
    if (tests_failed != 0) {
        fprintf(stderr, "%s: %d of %d checks FAILED\n", suite, tests_failed,
                tests_run);
        return 1;
    }
    printf("%s: %d checks passed\n", suite, tests_run);
    return 0;
}

#define CHECK(condition) check_impl((condition) != 0, __FILE__, __LINE__, #condition)
#define CHECK_STR_EQ(actual, expected) \
    check_str_eq_impl((actual), (expected), __FILE__, __LINE__)

#endif
