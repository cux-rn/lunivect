/*
 * The scenes of frame_scenes.h one after the other in one window of an LnvApp, and what LnvApp and the display say about their frames
 * (T6-RFC-05, T7-IOS-01): on a desktop, an iPad, an Android device.
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_BENCH_FRAME_WINDOW_H
#define LUNIVECT_BENCH_FRAME_WINDOW_H

#include "frame_scenes.h"
#include "lunivect/app.h"

LNV_EXTERN_C_BEGIN

typedef struct FwRun {
    /* The caller's. The window has a UI, and nothing in it. */
    LnvContext *ctx;
    LnvApp *app;
    LnvWindow *win;
    const char *scene;                              /* the name of one, or "all" */
    double seconds;                                 /* for each, 0.5 to 20 */
    uint32_t heat_s;                                /* not 0: for so long instead, and a line every 10 seconds */
    uint32_t stall_ms;                              /* the application is busy for so long every half a second */
    void (*line)(void *user, const char *text);     /* the results, line by line */
    const char *(*warmth)(void *user);              /* how warm the device is, for heat_s; NULL: nobody knows */
    void *user;                                     /* of these two */
    void (*done)(void *done_user);                  /* fp_result tells whether it went well */
    void *done_user;
    /* Its own, zeroed. */
    Fp fp;
    uint32_t index, phase, frame, seen;
    int64_t t_scene_ns, t_from_ns, t_to_ns;
} FwRun;

/* The first scene begins with the next frame. */
LnvResult fw_start(FwRun *run);
/* After the window is gone: what the last scene had. */
void fw_end(FwRun *run);

/* Sort `n` values; and the one at `p` (0 to 1) of sorted ones, -1 if there are none. */
void fw_sort(double *v, uint32_t n);
double fw_at(const double *sorted, uint32_t n, double p);

LNV_EXTERN_C_END

#endif /* LUNIVECT_BENCH_FRAME_WINDOW_H */
