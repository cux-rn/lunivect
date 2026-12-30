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

size_t lnv_test_addf(char *buf, size_t cap, size_t at, const char *fmt, ...)
{
    const size_t room = at < cap ? cap - at : 0u;
    va_list args;
    int n;
    if (buf == NULL || room == 0u) {
        lnv_test_failf(__FILE__, __LINE__, "no room for more text after %zu of %zu bytes", at, cap);
        return at;
    }
    va_start(args, fmt);
    n = vsnprintf(buf + at, room, fmt, args);
    va_end(args);
    if (n < 0 || (size_t)n >= room) {
        lnv_test_failf(__FILE__, __LINE__, "%d more bytes of text do not fit after %zu of %zu", n, at, cap);
        buf[at] = '\0';
        return at;
    }
    return at + (size_t)n;
}

#define USAGE                                                                                  \
    "usage: %s [--list] [[--filter] NAME ...] [--skip=NAME ...]\n"                             \
    "Runs the tests whose names begin with one of the NAMEs; without any, all of them.\n"      \
    "--list: only print the names. --skip=NAME: but not those that begin with this.\n"

/* What follows `option` in `arg`, or NULL if that is something else. */
static const char *after(const char *arg, const char *option)
{
    size_t n = strlen(option);
    return strncmp(arg, option, n) == 0 ? arg + n : NULL;
}

/* -1: run them; else what to exit with. Some of these programs open windows or use the clipboard: something that is not understood
 * must not start all of their tests, nor a variable of a script that is empty. */
static int check_options(int argc, char **argv)
{
    int i, bad = 0;
    for (i = 1; i < argc; ++i) {
        const char *arg = argv[i], *name = arg;
        if (strcmp(arg, "--help") == 0 || strcmp(arg, "-h") == 0 || strcmp(arg, "-?") == 0) {
            printf(USAGE, argv[0]);
            return 0;
        }
        if (strcmp(arg, "--list") == 0) continue;
        if (strcmp(arg, "--filter") == 0) name = i + 1 < argc ? argv[++i] : "";
        else if (after(arg, "--filter=") != NULL) name = after(arg, "--filter=");
        else if (after(arg, "--skip=") != NULL) name = after(arg, "--skip=");
        if (name[0] == '-' || name[0] == '\0') bad = i;
    }
    if (bad == 0) return -1;
    fprintf(stderr, "'%s': unknown option, or a name is missing; nothing has been run\n" USAGE, argv[bad], argv[0]);
    return 2;
}

static int matches(const char *name, int argc, char **argv)
{
    int i, any = 0;
    for (i = 1; i < argc; ++i) {
        const char *skip = after(argv[i], "--skip=");
        if (skip != NULL && after(name, skip) != NULL) return 0;
    }
    for (i = 1; i < argc; ++i) {
        const char *prefix = argv[i][0] == '-' ? after(argv[i], "--filter=") : argv[i];
        if (prefix == NULL) continue;
        any = 1;
        if (after(name, prefix) != NULL) return 1;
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
    int list = 0, run = 0, failed = 0, code = check_options(argc, argv);
    if (code >= 0) return code;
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
