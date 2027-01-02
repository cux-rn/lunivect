/*
 * The page for a computer (T7-MAC-01): what somebody does with the mouse, the keyboard, other programs and the system, one thing after the
 * other, and what has come of it. What can be seen by the program it ticks itself; for the rest there are two buttons. No window and no
 * system: desk_program.c does what the buttons ask for, and tests/apps/test_device_test.c does it in a test.
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_EXAMPLE_DEVICE_TEST_DESK_H
#define LUNIVECT_EXAMPLE_DEVICE_TEST_DESK_H

#include "pages.h"

LNV_EXTERN_C_BEGIN

#define DT_DESK_MENU 0u
#define DT_DESK_DROP 1u
#define DT_DESK_DRAG 2u
#define DT_DESK_DOCK 3u
#define DT_DESK_CLIP 4u
#define DT_DESK_TYPE 5u
#define DT_DESK_GLASS 6u
#define DT_DESK_SIZE 7u
#define DT_DESK_FULL 8u
#define DT_DESK_LOCK 9u
#define DT_DESK_PLAY 10u
#define DT_DESK_HEAR 11u            /* DT_DESK_COUNT: pages.h */

/* The halves of a thing to do: it is done when all that it has are there. */
#define DT_DESK_FIRST 1u
#define DT_DESK_SECOND 2u
#define DT_DESK_SEEN 4u          /* somebody says that it looks right */

/* What the buttons ask for. */
#define DT_DESK_ACT_COPY 0u
#define DT_DESK_ACT_PASTE 1u
#define DT_DESK_ACT_GLASS 2u
#define DT_DESK_ACT_FULL 3u
#define DT_DESK_ACT_COUNT 4u

typedef struct DtDeskHost {
    void *user;
    LnvResult (*act)(void *user, uint32_t what);
    void (*answer)(void *user);                /* the question in full screen has an answer */
    const char *file;                          /* where the file is made that is dragged out, in a folder that is there; NULL: none is */
} DtDeskHost;

LnvResult dt_desk_register(DtPages *p);        /* before the layout is made */
void dt_desk_begin(DtPages *p);                /* when there is a store */
LnvResult dt_desk_create(DtPages *p);          /* when there are the nodes */
/* This is a computer: the pages for a phone are gone, and there is this one. Borrows `host`. */
void dt_desk_set(DtPages *p, const DtDeskHost *host);

/* A half of it has happened. */
void dt_desk_done(DtPages *p, uint32_t what, uint32_t half);
/* Nothing of it has happened. */
void dt_desk_forget(DtPages *p, uint32_t what);
/* Summary of one live-resize drag for DT_DESK_SIZE (KI-2412). */
typedef struct DtDeskResize {
    uint32_t steps;            /* distinct sizes seen during the drag */
    uint32_t frames;           /* live-resize frames drawn during the drag */
    double avg_gap_ms;         /* average interval between consecutive size changes */
    double max_gap_ms;         /* longest interval between consecutive size changes */
    double wait_ms;            /* average swapchain wait time per frame */
    double layout_ms;          /* average UI layout/update time per frame */
    double next_ms;            /* average nextDrawable time per frame */
    double draw_ms;            /* average record + submit time per frame */
    double sched_ms;           /* average waitUntilScheduled time per frame */
    double present_ms;         /* average swapchain present time per frame */
} DtDeskResize;

/* What has been measured or has gone wrong: below it, and in the report. */
void dt_desk_say(DtPages *p, uint32_t what, const char *format, ...) LNV_PRINTF_FORMAT(3, 4);
/* Writes the one-line resize pacing summary below DT_DESK_SIZE and into the report. */
void dt_desk_resize_tell(DtPages *p, const DtDeskResize *r);
/* The other pages have got further: typing, sound and the screen reader. Cheap; now and then. */
void dt_desk_look(DtPages *p);
/* Two lines at the top of the page. */
void dt_desk_head(DtPages *p, const char *text);

LNV_EXTERN_C_END

#endif /* LUNIVECT_EXAMPLE_DEVICE_TEST_DESK_H */
