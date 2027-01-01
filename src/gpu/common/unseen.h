/*
 * Lunivect GPU - the frames that a display was given and has not shown yet, for the systems that have to be asked about each one: Android,
 * with Vulkan and with EGL (KI-2275, RFC-0033 §3.3). It says when each was seen, and when the next one may begin. Internal, and plain C:
 * the tests of every system include it and put a display of their own behind it.
 * SPDX-License-Identifier: MIT
 *
 * Left alone, a program that draws all the time fills every picture that the swapchain has, and what it draws is seen that many refreshes
 * later. So no frame begins before at most `level` of those before it are still to be seen. How many that have to be is not the same
 * everywhere: with 60 Hz one is enough for each device that was measured, with 120 Hz a frame may take so long, together with what the system
 * does with it, that one costs every fourth frame and two cost none. Nothing tells which it is, so it is tried: one fewer when all went
 * well, and back, for longer each time, if more refreshes go by without a new picture than before; one more when too many do for longer than a
 * moment, and back if that is no better (then it is the drawing that is slow, and more frames in the queue would only make them late).
 */
#ifndef LNV_GPU_UNSEEN_H
#define LNV_GPU_UNSEEN_H

#include "lunivect/gpu.h"

/* Android tells of a frame up to eight later. One that is older than these is not asked about any more. */
#define LNV_GPU_UNSEEN_MAX_ 32u
/* Nothing was told of so many: the window is covered, or the display sleeps. Then nobody waits for it. */
#define LNV_GPU_UNSEEN_SILENT_ 16u

typedef struct LnvGpuUnseenFrame_ {
    uint64_t id;                /* what the system calls it; each is greater than the one before */
    uint64_t present;           /* what lnv_gpu_swapchain_present_count says after it */
    int64_t begun_ns;
    uint32_t round;             /* 0: not one to judge by */
} LnvGpuUnseenFrame_;

typedef struct LnvGpuUnseen_ {
    LnvGpuUnseenFrame_ at[LNV_GPU_UNSEEN_MAX_];
    uint32_t count;
    uint64_t presents;          /* all of them, those that nobody can ask about, too */
    LnvGpuPresentFeedback told[LNV_GPU_UNSEEN_MAX_];
    uint32_t told_count;
    bool report;                /* somebody wants to have `told` */
    /* the last one that was told of */
    uint64_t seen;
    int64_t seen_ns;            /* 0: nobody knows when */
    int64_t refresh_ns;         /* 0: not known, and nothing waits */
    uint64_t refresh_at;        /* the present to look again with */
    /* the next one */
    int64_t asked_ns;           /* when somebody wanted to begin it; 0: nobody yet */
    int64_t begun_ns;           /* when there was room for it */
    int64_t given_ns;           /* when the one before it was given */
    bool room;
    /* how many to allow: see above */
    uint32_t level, base, round, frames, missed, base_missed;
    uint32_t bad;               /* how many windows after each other too many were missed in */
    int64_t lower_ns, lower_pause_ns, raise_ns, raise_pause_ns;
} LnvGpuUnseen_;

/* The swapchain has had `presents` of them so far; nothing else is known. */
void lnv_gpu_unseen_reset_(LnvGpuUnseen_ *u, uint64_t presents);
/* Whether lnv_gpu_unseen_take_ is to have something to give. */
void lnv_gpu_unseen_report_(LnvGpuUnseen_ *u, bool on);
/* Whether to look how long a refresh takes: at first, and now and then, as the system may change it. */
bool lnv_gpu_unseen_wants_refresh_(LnvGpuUnseen_ *u);
/* So long. 0: it does not say. */
void lnv_gpu_unseen_refresh_(LnvGpuUnseen_ *u, int64_t refresh_ns);

/* 0: the next one can begin. Else how long to wait before asking again. */
int64_t lnv_gpu_unseen_wait_(LnvGpuUnseen_ *u, int64_t now_ns);
/* It was presented. `named`: the system will know it by `id`. */
void lnv_gpu_unseen_given_(LnvGpuUnseen_ *u, bool named, uint64_t id, int64_t now_ns);
/* The system told of `id`: seen at `at_ns`, or negative and not known, with `flags` as in LnvGpuPresentFeedback. Those before it are not
 * waited for any longer. One that it did not get from here, or told of before, changes nothing. */
void lnv_gpu_unseen_told_(LnvGpuUnseen_ *u, uint64_t id, int64_t at_ns, uint32_t flags);
/* Sleeps until the next one can begin, `timeout_ns` at most (< 0: no limit). LNV_OK or LNV_ERR_TIMEOUT. */
LnvResult lnv_gpu_unseen_sleep_(LnvGpuUnseen_ *u, int64_t timeout_ns);
/* What was told since the last time, oldest first. */
uint32_t lnv_gpu_unseen_take_(LnvGpuUnseen_ *u, LnvGpuPresentFeedback *out, uint32_t capacity);

#endif /* LNV_GPU_UNSEEN_H */
