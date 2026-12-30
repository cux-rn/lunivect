/*
 * Lunivect - minimal test framework (no third-party dependencies, no static constructors).
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_TESTS_LNV_TEST_H
#define LUNIVECT_TESTS_LNV_TEST_H

#include "lunivect/config.h"

#include <stddef.h>
#include <stdint.h>

typedef void (*LnvTestFn)(void);
typedef struct LnvTestCase {
    const char *name;
    LnvTestFn fn;
} LnvTestCase;

void lnv_test_fail(const char *file, int line, const char *expr);
void lnv_test_failf(const char *file, int line, const char *fmt, ...) LNV_PRINTF_FORMAT(3, 4);
int lnv_test_current_failed(void);
/* Adds text at `buf + at` and returns where the next piece goes. What does not fit is a failure of the test and is left out, so that
 * the sum never gets past the end of `buf` (the return value of snprintf does). */
size_t lnv_test_addf(char *buf, size_t cap, size_t at, const char *fmt, ...) LNV_PRINTF_FORMAT(4, 5);

#define LNV_CHECK(cond) \
    do { if (!(cond)) lnv_test_fail(__FILE__, __LINE__, #cond); } while (0)
#define LNV_REQUIRE(cond) \
    do { if (!(cond)) { lnv_test_fail(__FILE__, __LINE__, #cond); return; } } while (0)
#define LNV_CHECK_EQ_INT(a, b)                                                                          \
    do {                                                                                                \
        long long lnv_a_ = (long long)(a), lnv_b_ = (long long)(b);                                    \
        if (lnv_a_ != lnv_b_) lnv_test_failf(__FILE__, __LINE__, "%s == %s (%lld vs %lld)", #a, #b, lnv_a_, lnv_b_); \
    } while (0)
#define LNV_CHECK_EQ_U64(a, b)                                                                          \
    do {                                                                                                \
        unsigned long long lnv_a_ = (unsigned long long)(a), lnv_b_ = (unsigned long long)(b);         \
        if (lnv_a_ != lnv_b_) lnv_test_failf(__FILE__, __LINE__, "%s == %s (%llu vs %llu)", #a, #b, lnv_a_, lnv_b_); \
    } while (0)
#define LNV_CHECK_NEAR(a, b, eps)                                                                        \
    do {                                                                                                \
        double lnv_a_ = (double)(a), lnv_b_ = (double)(b), lnv_d_ = lnv_a_ - lnv_b_;                    \
        if (lnv_d_ < 0) lnv_d_ = -lnv_d_;                                                               \
        if (!(lnv_d_ <= (double)(eps))) lnv_test_failf(__FILE__, __LINE__, "%s ~= %s (%.9g vs %.9g)", #a, #b, lnv_a_, lnv_b_); \
    } while (0)
#define LNV_CHECK_OK(expr)                                                                              \
    do {                                                                                                \
        int lnv_r_ = (int)(expr);                                                                       \
        if (lnv_r_ != 0) lnv_test_failf(__FILE__, __LINE__, "%s returned %d", #expr, lnv_r_);          \
    } while (0)

/* Each test file exports one suite table. */
#if !defined(_WIN32)
/* Where a test makes its own folder. Android has no "/tmp". */
#  if defined(__ANDROID__)
#    define LNV_TEST_TEMP "/data/local/tmp"
#  else
#    define LNV_TEST_TEMP "/tmp"
#  endif
#endif

#define LNV_TEST_SUITE(name) const LnvTestCase lnv_suite_##name[]
#define LNV_TEST_SUITE_COUNT(name) const size_t lnv_suite_##name##_count = sizeof(lnv_suite_##name) / sizeof(lnv_suite_##name[0])
#define LNV_DECLARE_SUITE(name)                    \
    extern const LnvTestCase lnv_suite_##name[];   \
    extern const size_t lnv_suite_##name##_count;
#define LNV_SUITE_REF(name) {lnv_suite_##name, &lnv_suite_##name##_count}

typedef struct LnvTestSuiteRef {
    const LnvTestCase *cases;
    const size_t *count;
} LnvTestSuiteRef;

/* Runner (lnv_test_runner.c). Usage: <exe> [--list] [[--filter] prefix ...] [--skip=prefix ...]: runs tests whose name starts with any
 * prefix. An option that it does not know runs nothing. */
int lnv_test_run(const LnvTestSuiteRef *suites, size_t suite_count, int argc, char **argv);

#endif
