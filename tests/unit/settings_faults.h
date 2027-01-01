/*
 * Lunivect - tests: the settings store once more, for what happens between two of its steps when a file is saved.
 * SPDX-License-Identifier: MIT
 *
 * settings_faults.c compiles src/core/settings.c again, with other names for the functions.
 */
#ifndef LUNIVECT_TESTS_SETTINGS_FAULTS_H
#define LUNIVECT_TESTS_SETTINGS_FAULTS_H

#include "lunivect/core/settings.h"

typedef struct SettingsFaults {
    int64_t now;                        /* what time() says, unless it is 0 */
    void (*before_last_step)(void);     /* optional: when the new file is written, and is about to get its name */
    void (*after_save_begin)(int call); /* optional: right after the temp file is written and before re-check/rename */
    int save_begins;
    bool last_step_fails;               /* it does not get it */
    bool no_moves;                      /* no file gets another name, and not because that is taken */
    int moves;                          /* how often that was tried */
    int no_opens;                       /* Windows: so many times a file that is opened to be read is said not to be there, ... */
    uint32_t no_open_error;             /* ... with this */
    int good_opens;                     /* Windows: so many work before that */
    int opens;                          /* how often opening a file was tried */
    size_t bytes_read;                  /* total bytes read by ReadFile/read in settings.c */
    bool new_numbers;                   /* the volume gives a file another number each time somebody asks */
    uint32_t numbers;                   /* how often somebody did */
#if !defined(_WIN32)
    void (*before_open)(const char *path, int call);    /* POSIX: called before open() in settings.c */
    int open_missing_flags;             /* POSIX: open() calls missing O_NONBLOCK or O_NOCTTY */
#endif
} SettingsFaults;

extern SettingsFaults settings_faults;

LnvResult faulty_settings_create(LnvContext *ctx, const LnvSettingsDesc *desc, LnvSettings **out_settings);
void faulty_settings_destroy(LnvSettings *settings);
LnvResult faulty_settings_set_i64(LnvSettings *s, LnvSettingsLayer layer, const char *key, int64_t v);
LnvResult faulty_settings_load_file(LnvSettings *s, LnvSettingsLayer layer, const char *path_utf8, LnvSettingsLoadReport *out_report);
LnvResult faulty_settings_save_file(LnvSettings *s, LnvSettingsLayer layer, const char *path_utf8);
bool faulty_settings_vp_depth_clamped(void);

#endif
