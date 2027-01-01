/*
 * What the device-test writes down: every line at once in a file that is still there after a crash, and the times of frames. No UI, no
 * system calls but those of a file: tests/apps/test_device_test.c tests it on a desktop.
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_EXAMPLE_DEVICE_TEST_REPORT_H
#define LUNIVECT_EXAMPLE_DEVICE_TEST_REPORT_H

#include "lunivect/core.h"

#include <stdio.h>

LNV_EXTERN_C_BEGIN

#define DT_REPORT_NAME "lunivect-test.txt"      /* in the folder that the user can see */
#define DT_REPORT_OLD_NAME "lunivect-test-old.txt"
#define DT_REPORT_ASK_NAME "self-test"          /* put there by a computer that cannot give the program an argument */
#define DT_REPORT_MAX_BYTES (1024u * 1024u)     /* a file larger than this becomes the old one when the program starts */

/* What the program was doing last. A run whose last word is ACTIVE has not ended by itself: iOS ends only programs in the background. */
typedef uint32_t DtMark;
#define DT_MARK_ACTIVE 0u
#define DT_MARK_BACKGROUND 1u
#define DT_MARK_END 2u

typedef struct DtReport {
    const LnvAllocator *allocator;
    FILE *file;
    LnvStrBuf path;
    int64_t begin_ns;
    uint32_t run;                /* 1: the first time */
    bool broke_off;              /* the run before this one: it was in the foreground, and then there is nothing more */
} DtReport;

/*
 * Open (or make) the file in the folder `dir`, and write a line that a new run begins. Nothing before it is lost.
 * LNV_ERR_IO: it cannot be written; dt_report_line does nothing then.
 */
LnvResult dt_report_open(DtReport *r, const LnvAllocator *allocator, const char *dir);
void dt_report_close(DtReport *r);
/* There was a file DT_REPORT_ASK_NAME in the folder `dir`. It is gone now, so it counts once. */
bool dt_report_asked(const char *dir);

/* One line, on the disk when this returns: the seconds since the program began, then the text. Longer than 400 bytes: cut. Line breaks in
 * it become spaces. Any thread. */
void dt_report_line(DtReport *r, const char *format, ...) LNV_PRINTF_FORMAT(2, 3);
void dt_report_mark(DtReport *r, DtMark mark);

/* The report goes to other people. From now on every line has "***" in the place of this word: the name of the user, of their computer. Copied;
 * nothing after the eighth. NULL or "": nothing happens. */
void dt_report_hide(const char *name);
/* What dt_report_line does to each line: those words, and every path in which a name can be, with all that is behind it. It gets no longer. */
void dt_report_clean(char *text);

/* Of `text`, all that has been written so far: how many runs, and whether the last one broke off. */
void dt_report_scan(const char *text, size_t len, uint32_t *out_runs, bool *out_broke_off);

/* ==== Frames ================================================================================== */

typedef struct DtFrames {
    int64_t period_ns;           /* what the display could do at best */
    int64_t begin_ns, last_ns;   /* 0: no frame yet */
    int64_t sum_ns, worst_ns;
    uint32_t count, late;        /* late: at least one and a half periods after the one before */
    int64_t lag_ns, worst_lag_ns;    /* of `lagged` frames, all together: from taking the input to being seen */
    uint32_t lagged;
} DtFrames;

#define DT_FRAMES_WARM_UP_NS (500 * LNV_NS_PER_MS)  /* not counted: the display is still getting faster */

void dt_frames_begin(DtFrames *f, uint32_t max_fps);
void dt_frames_add(DtFrames *f, int64_t shown_ns);
/* The frame that has just been added was drawn with what the fingers had done until `taken_ns`. */
void dt_frames_lag(DtFrames *f, int64_t taken_ns);
/* 0 before two frames have been counted. */
float dt_frames_per_second(const DtFrames *f);
/* As fast as the display can, within 3 %. */
bool dt_frames_full_speed(const DtFrames *f);
/* The same for a display that runs at `hz` although it can do more: a system may give no more than that. */
bool dt_frames_at(const DtFrames *f, float hz);

/* ==== Fingers ================================================================================= */

#define DT_FINGERS 10u
#define DT_TRAIL 256u

typedef struct DtFinger {
    uint64_t id;                 /* of the system's */
    bool down;
    uint32_t count, next;        /* a ring of the places it was in */
    LnvVec2 trail[DT_TRAIL];
} DtFinger;

typedef struct DtFingers {
    DtFinger finger[DT_FINGERS]; /* [0] is number 1: the lowest number that is free when a finger comes */
    uint32_t down, most;         /* now, and at the same time at most */
    uint32_t events, cancelled;
} DtFingers;

/* The number of the finger, 1..DT_FINGERS; 0: too many, or it is not known. */
uint32_t dt_fingers_down(DtFingers *f, uint64_t id, LnvVec2 at);
uint32_t dt_fingers_move(DtFingers *f, uint64_t id, LnvVec2 at);
uint32_t dt_fingers_up(DtFingers *f, uint64_t id, bool cancelled);
/* The `index`-th oldest of the places that are kept, index < count. */
LnvVec2 dt_finger_place(const DtFinger *finger, uint32_t index);

LNV_EXTERN_C_END

#endif /* LUNIVECT_EXAMPLE_DEVICE_TEST_REPORT_H */
