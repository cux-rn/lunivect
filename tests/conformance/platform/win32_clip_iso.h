/*
 * What the files of the isolated clipboard helper share: win32_clip_iso_helper.c has the window station and the older suites.
 * SPDX-License-Identifier: MIT
 *
 * Include <windows.h> before this.
 */
#ifndef LUNIVECT_TESTS_WIN32_CLIP_ISO_H
#define LUNIVECT_TESTS_WIN32_CLIP_ISO_H

#include "lunivect/core.h"

#include <stdio.h>

#define ISO_CHECK(cond)                                                                                \
    do {                                                                                               \
        if (!(cond)) {                                                                                 \
            fprintf(stderr, "win32_clip_iso_helper FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
            return 1;                                                                                  \
        }                                                                                              \
    } while (0)

/* Whether this process is in a window station of its own. Every mode asks before it touches a clipboard. */
bool iso_assert_not_winsta0_(void);
bool iso_enter_private_winsta_(wchar_t out_desktop[256], HWINSTA *out_ws, HDESK *out_desk);
/* This program again, with one argument, on that desktop; waits up to 30 s for its end. */
bool iso_spawn_child_on_desktop_(wchar_t *desktop, const wchar_t *arg, DWORD *out_exit);
bool iso_open_clipboard_retry_(void);
bool iso_list_contains_(const LnvStrBuf *sb, const char *needle);
/* Replaces the clipboard by one format that holds these bytes. */
bool iso_set_raw_win32_fmt_(UINT fmt, const void *bytes, size_t sz);

/* win32_clip_iso_formats.c; false: not a mode of that file. */
bool iso_run_formats_(const char *mode, int *out_rc);
/* win32_clip_iso_offers.c, which also plays the other program. */
bool iso_run_offers_(int argc, char **argv, int *out_rc);
/* win32_clip_iso_drops.c. */
bool iso_run_drops_(const char *mode, int *out_rc);
/* win32_clip_iso_out.c. */
bool iso_run_out_(const char *mode, int *out_rc);

#endif /* LUNIVECT_TESTS_WIN32_CLIP_ISO_H */
