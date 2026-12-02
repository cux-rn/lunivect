/*
 * Lunivect - unit test runner.
 * Usage: lnv_unit_tests [--list] [prefix ...]   (runs tests whose name starts with any prefix)
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define LNV_DECLARE_SUITE(name)                    \
    extern const LnvTestCase lnv_suite_##name[];   \
    extern const size_t lnv_suite_##name##_count;

LNV_DECLARE_SUITE(base)
LNV_DECLARE_SUITE(alloc)
LNV_DECLARE_SUITE(memory)
LNV_DECLARE_SUITE(containers)
LNV_DECLARE_SUITE(text)
LNV_DECLARE_SUITE(math)
LNV_DECLARE_SUITE(thread)
LNV_DECLARE_SUITE(time)
LNV_DECLARE_SUITE(fs)
LNV_DECLARE_SUITE(context)
LNV_DECLARE_SUITE(job)
LNV_DECLARE_SUITE(logring)
LNV_DECLARE_SUITE(diag)

typedef struct Suite {
    const LnvTestCase *cases;
    const size_t *count;
} Suite;

static const Suite g_suites[] = {
    {lnv_suite_base, &lnv_suite_base_count},
    {lnv_suite_alloc, &lnv_suite_alloc_count},
    {lnv_suite_memory, &lnv_suite_memory_count},
    {lnv_suite_containers, &lnv_suite_containers_count},
    {lnv_suite_text, &lnv_suite_text_count},
    {lnv_suite_math, &lnv_suite_math_count},
    {lnv_suite_thread, &lnv_suite_thread_count},
    {lnv_suite_time, &lnv_suite_time_count},
    {lnv_suite_fs, &lnv_suite_fs_count},
    {lnv_suite_context, &lnv_suite_context_count},
    {lnv_suite_job, &lnv_suite_job_count},
    {lnv_suite_logring, &lnv_suite_logring_count},
    {lnv_suite_diag, &lnv_suite_diag_count},
};

static int g_current_failed;
static const char *g_current_name;

void lnv_test_fail(const char *file, int line, const char *expr)
{
    lnv_test_failf(file, line, "%s", expr);
}

void lnv_test_failf(const char *file, int line, const char *fmt, ...)
{
    va_list args;
    if (g_current_failed < 20) {
        fprintf(stderr, "  FAIL %s (%s:%d): ", g_current_name, file, line);
        va_start(args, fmt);
        vfprintf(stderr, fmt, args);
        va_end(args);
        fputc('\n', stderr);
    }
    g_current_failed++;
}

int lnv_test_current_failed(void)
{
    return g_current_failed;
}

static int matches(const char *name, int argc, char **argv)
{
    int i, any = 0;
    for (i = 1; i < argc; ++i) {
        if (argv[i][0] == '-') continue;
        any = 1;
        if (strncmp(name, argv[i], strlen(argv[i])) == 0) return 1;
    }
    return !any;
}

int main(int argc, char **argv)
{
    size_t s, i;
    int list = 0, run = 0, failed = 0;
    for (i = 1; i < (size_t)argc; ++i) {
        if (strcmp(argv[i], "--list") == 0) list = 1;
    }
    for (s = 0; s < sizeof(g_suites) / sizeof(g_suites[0]); ++s) {
        for (i = 0; i < *g_suites[s].count; ++i) {
            const LnvTestCase *tc = &g_suites[s].cases[i];
            if (!matches(tc->name, argc, argv)) continue;
            if (list) { printf("%s\n", tc->name); continue; }
            g_current_name = tc->name;
            g_current_failed = 0;
            tc->fn();
            run++;
            if (g_current_failed) {
                failed++;
                printf("[FAIL] %s (%d checks)\n", tc->name, g_current_failed);
            } else {
                printf("[ ok ] %s\n", tc->name);
            }
            fflush(stdout);
        }
    }
    if (list) return 0;
    printf("\n%d tests, %d failed\n", run, failed);
    if (run == 0) {
        fprintf(stderr, "no tests matched\n");
        return 2;
    }
    return failed == 0 ? 0 : 1;
}
