/*
 * Between the iOS backend, which has UIKit, and lnv_ios_main in App, which has the loop (T7-IOS-01, RFC-0025 §3.1.2): Platform does not
 * know App, so App gives it three functions.
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_PLATFORM_IOS_INTERNAL_H
#define LUNIVECT_PLATFORM_IOS_INTERNAL_H

#include "lunivect/core.h"

LNV_EXTERN_C_BEGIN

/* All on the main thread, never one inside another. */
typedef struct LnvIosLoop_ {
    void *user;
    /* The program comes to the front for the first time, and its view has a size. False: it cannot run. */
    bool (*start)(void *user);
    /* Look once: events, update, frame. `*out_next_ns`: when again, on the clock of lnv_time_now_ns; 0 with the next frame, INT64_MAX when
     * lnv_platform_wake is called or something comes from the system. `*out_limit`: more frames a second than that are not wanted; 0: as
     * many as the display can. False: it is over. */
    bool (*turn)(void *user, int64_t *out_next_ns, float *out_limit);
    /* Once, after start was true: the process ends after it. */
    void (*stop)(void *user);
} LnvIosLoop_;

/* What a screen reader finds in the view of the window (RFC-0059 §3). App gives it, as Platform does not know the UI. The objects are
 * those of UIKit, autoreleased; they are void here because App has this header in C, too. */
typedef struct LnvIosReader_ {
    void *user;
    void *(*elements)(void *user);                         /* NSArray; NULL: there is nothing */
    void *(*hit)(void *user, float x, float y);            /* what is there, in the window; NULL: nothing */
    bool (*escape)(void *user);                            /* two fingers have drawn a Z: away with what is on top. False: there is nothing */
    void (*editing)(void *user);                           /* lnv_ios_editing_view_ says something else now */
} LnvIosReader_;

#if defined(LNV_PLATFORM_IOS)
void lnv_ios_set_reader_(const LnvIosReader_ *reader);     /* copied; NULL: none */
void *lnv_ios_view_(void);                                 /* the UIView of the window; NULL: there is none */
void *lnv_ios_editing_view_(void);                         /* the UIView in which UIKit edits a text now; NULL: none is edited */
/* Hand the thread to UIKit for good. It returns only if it cannot begin: LNV_ERR_WRONG_THREAD, LNV_ERR_BUSY. `loop` is borrowed forever. */
LnvResult lnv_ios_run_(int argc, char **argv, const LnvIosLoop_ *loop);
#endif

LNV_EXTERN_C_END

#endif /* LUNIVECT_PLATFORM_IOS_INTERNAL_H */
