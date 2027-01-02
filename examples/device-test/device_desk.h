/*
 * What only the system of a computer knows and can do, for the page with the things to do by hand: device_macos.m, and device_other.c for
 * every other one. No phone has this.
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_EXAMPLE_DEVICE_TEST_DEVICE_DESK_H
#define LUNIVECT_EXAMPLE_DEVICE_TEST_DEVICE_DESK_H

#include "device.h"

LNV_EXTERN_C_BEGIN

/* The pages for a computer are the ones to show: on a Mac. */
bool dt_desk_is_one(void);

/* Keeps what is on the clipboard, all of it. LNV_ERR_UNSUPPORTED: something there could not be put back, such as what its program makes when
 * it is pasted; nothing is kept then. `out_empty`: there was nothing. */
LnvResult dt_desk_clip_keep(bool *out_empty);
/* A number that changes with everything that is copied. */
int64_t dt_desk_clip_count(void);
/* Puts it back, and forgets it. Nothing happens if nothing is kept. */
LnvResult dt_desk_clip_back(void);

#define DT_DESK_LOCKED 0u
#define DT_DESK_UNLOCKED 1u
#define DT_DESK_DARK 2u          /* the display sleeps */
#define DT_DESK_LIGHT 3u
#define DT_DESK_ASLEEP 4u        /* all of it */
#define DT_DESK_AWAKE 5u
/* Calls `fn` on this thread when that happens; NULL: no more. */
void dt_desk_watch(void (*fn)(void *user, uint32_t what), void *user);

/* The small window of Metal's in which it says how the picture comes to the display. LNV_ERR_UNSUPPORTED: there is none. */
LnvResult dt_desk_numbers(const LnvPlatformWindow *window, bool on);
/* The layer that takes the drags of other programs over this window, and that lies above all that is drawn. */
LnvResult dt_desk_drop_layer(const LnvPlatformWindow *window, bool on);

/* How long it takes to wait for one millisecond, in the ways that there are; a line for each (KI-1115). */
void dt_desk_waits(void (*tell)(void *user, const char *line), void *user);

/* Metal stage waits measured during one live-resize drag on macOS (KI-2412). */
typedef struct DtDeskResizeHw {
    double wait_ms;            /* average display-queue wait per call */
    double next_ms;            /* average nextDrawable per call */
    double sched_ms;           /* average waitUntilScheduled per call */
    uint32_t wait_calls;
    uint32_t next_calls;
    uint32_t sched_calls;
} DtDeskResizeHw;

/* Watches `window` for live resize start/end and measures Metal stage waits during it. `fn` runs on the main thread when a live resize
 * begins (`ended == false`) and when it ends (`ended == true`). Pass `window == NULL` or `fn == NULL` to stop. */
void dt_desk_resize_watch(const LnvPlatformWindow *window, void (*fn)(void *user, bool ended, const DtDeskResizeHw *hw), void *user);

/* What nobody else shall read: the names of the user and of the computer. `tell` is called for each. */
void dt_desk_names(void (*tell)(void *user, const char *name), void *user);

LNV_EXTERN_C_END

#endif /* LUNIVECT_EXAMPLE_DEVICE_TEST_DEVICE_DESK_H */
