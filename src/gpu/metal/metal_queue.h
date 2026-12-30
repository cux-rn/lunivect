/*
 * Lunivect GPU - the frames that a CAMetalLayer has been given and that are not to be seen yet (KI-2271). Internal, and plain C: which of
 * them are counted does not need a Mac, so the tests of every system include it. Whoever calls holds the lock.
 * SPDX-License-Identifier: MIT
 *
 * The layer takes as many as it has pictures, and one more of them than needed stays there: every later frame is then seen one refresh
 * later, for as long as the animation lasts. So no frame begins before there are fewer than two on their way: one that is seen with the next
 * refresh, and the one that comes next.
 */
#ifndef LNV_GPU_METAL_QUEUE_H
#define LNV_GPU_METAL_QUEUE_H

#include "lunivect/core/time.h"

#define LNV_MTL_QUEUE_FULL_ 2u
#define LNV_MTL_QUEUE_PATIENCE_NS_ (100 * LNV_NS_PER_MS)

typedef struct LnvMtlQueue_ {
    uint64_t given, gone;      /* the last frame of each, counted from 1 */
    int64_t moved_ns;          /* the last time that one left, or that the first one came */
    bool silent;               /* nothing says what is seen: a window that is covered, a display that sleeps */
} LnvMtlQueue_;

/* A frame goes to the display. Its number. */
static uint64_t lnv_mtl_queue_give_(LnvMtlQueue_ *q, int64_t now_ns)
{
    if (q->given == q->gone) q->moved_ns = now_ns;
    return ++q->given;
}

/* `frame` was seen, or will never be: neither will one before it that nobody spoke of. */
static void lnv_mtl_queue_gone_(LnvMtlQueue_ *q, uint64_t frame, bool seen, int64_t now_ns)
{
    if (frame > q->gone) {
        q->gone = frame;
        q->moved_ns = now_ns;
    }
    if (seen) q->silent = false;
}

/* 0: there is room for another. Else how long to wait at most until asking again. */
static int64_t lnv_mtl_queue_wait_(LnvMtlQueue_ *q, int64_t now_ns)
{
    int64_t left;
    if (q->silent || q->given - q->gone < LNV_MTL_QUEUE_FULL_) return 0;
    left = q->moved_ns + LNV_MTL_QUEUE_PATIENCE_NS_ - now_ns;
    if (left > 0) return left;
    q->silent = true;
    return 0;
}

#endif /* LNV_GPU_METAL_QUEUE_H */
