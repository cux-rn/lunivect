/*
 * Lunivect - test runner shared by the test executables.
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#if defined(_MSC_VER)
#  include <crtdbg.h>
#  include <stdlib.h>
#endif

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
        if (strncmp(argv[i], "--skip=", 7) == 0 && strncmp(name, argv[i] + 7, strlen(argv[i] + 7)) == 0) return 0;
    }
    for (i = 1; i < argc; ++i) {
        if (argv[i][0] == '-') continue;
        any = 1;
        if (strncmp(name, argv[i], strlen(argv[i])) == 0) return 1;
    }
    return !any;
}

/* A panic or a failed assertion ends the program with a message. By default the debug runtime of Windows opens a dialog
 * and waits, which stops an unattended run and gets in the way of whoever sits at the machine. */
static void no_dialogs(void)
{
#if defined(_MSC_VER)
    _set_abort_behavior(0u, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    (void)_CrtSetReportMode(_CRT_WARN, _CRTDBG_MODE_FILE | _CRTDBG_MODE_DEBUG);
    (void)_CrtSetReportFile(_CRT_WARN, _CRTDBG_FILE_STDERR);
    (void)_CrtSetReportMode(_CRT_ERROR, _CRTDBG_MODE_FILE | _CRTDBG_MODE_DEBUG);
    (void)_CrtSetReportFile(_CRT_ERROR, _CRTDBG_FILE_STDERR);
    (void)_CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE | _CRTDBG_MODE_DEBUG);
    (void)_CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
#endif
}

int lnv_test_run(const LnvTestSuiteRef *suites, size_t suite_count, int argc, char **argv)
{
    size_t s, i;
    int list = 0, run = 0, failed = 0;
    no_dialogs();
    for (i = 1; i < (size_t)argc; ++i) {
        if (strcmp(argv[i], "--list") == 0) list = 1;
    }
    for (s = 0; s < suite_count; ++s) {
        for (i = 0; i < *suites[s].count; ++i) {
            const LnvTestCase *tc = &suites[s].cases[i];
            if (!matches(tc->name, argc, argv)) continue;
            if (list) {
                printf("%s\n", tc->name);
                continue;
            }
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
