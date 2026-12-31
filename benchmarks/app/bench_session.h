/*
 * frame_window.h and bench_render2d_filters.h one after the other, as one line of arguments says: for programs that are started once on a
 * phone or a tablet, and tell the results themselves (T7-IOS-01).
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_BENCH_SESSION_H
#define LUNIVECT_BENCH_SESSION_H

#include "bench_arguments.h"
#include "frame_window.h"

LNV_EXTERN_C_BEGIN

typedef struct BsRun {
    /* The caller's; `line` is also called on another thread. */
    LnvContext *ctx;
    LnvApp *app;
    LnvWindow *win;                                 /* with a UI, and nothing in it */
    void (*line)(void *user, const char *text);
    const char *(*warmth)(void *user);              /* see FwRun */
    void (*done)(void *user, bool good);            /* on the thread of the application */
    void *user;
    /* Its own, zeroed. */
    FwRun frames;
    BsWhat what;
    bool good;
    LnvThread *thread;
} BsRun;

/* `arguments`: see bs_read. */
LnvResult bs_start(BsRun *run, const char *arguments);
/* After the window is gone. */
void bs_end(BsRun *run);

LNV_EXTERN_C_END

#endif /* LUNIVECT_BENCH_SESSION_H */
