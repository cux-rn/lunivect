/*
 * Lunivect Core - allocator interface and tracking allocator.
 * SPDX-License-Identifier: MIT
 *
 * All heap memory in Lunivect goes through an LnvAllocator so that hosts can inject their
 * own allocator (docs/architecture/05-context-and-embedding.md). Sizes and alignments are
 * passed back on free/realloc, which enables sized deallocation and cheap tracking.
 */
#ifndef LUNIVECT_CORE_ALLOC_H
#define LUNIVECT_CORE_ALLOC_H

#include "lunivect/core/base.h"
#include "lunivect/core/overflow.h"
#include "lunivect/core/atomic.h"

LNV_EXTERN_C_BEGIN

/**
 * Allocator interface. `align` is a power of two. `alloc` returns NULL on failure.
 * `realloc` returns NULL on failure and leaves the old block untouched.
 * `free` accepts NULL. Implementations used by more than one thread must be thread-safe.
 */
typedef struct LnvAllocator {
    void *(*alloc)(void *user, size_t size, size_t align);
    void *(*realloc)(void *user, void *ptr, size_t old_size, size_t new_size, size_t align);
    void (*free)(void *user, void *ptr, size_t size, size_t align);
    void *user;
} LnvAllocator;

/** System allocator (malloc / aligned allocation). Thread-safe. Never NULL. @thread any-thread */
LNV_API const LnvAllocator *lnv_default_allocator(void);

LNV_INLINE void *lnv_alloc(const LnvAllocator *a, size_t size, size_t align)
{
    if (size == 0 || !lnv_is_pow2_size(align)) return NULL;
    return a->alloc(a->user, size, align);
}

LNV_INLINE void *lnv_realloc(const LnvAllocator *a, void *ptr, size_t old_size, size_t new_size, size_t align)
{
    if (new_size == 0 || !lnv_is_pow2_size(align)) return NULL;
    if (ptr == NULL) return a->alloc(a->user, new_size, align);
    return a->realloc(a->user, ptr, old_size, new_size, align);
}

LNV_INLINE void lnv_free(const LnvAllocator *a, void *ptr, size_t size, size_t align)
{
    if (ptr != NULL) a->free(a->user, ptr, size, align);
}

/** Allocate count*elem_size bytes with overflow check. */
LNV_INLINE void *lnv_alloc_array(const LnvAllocator *a, size_t count, size_t elem_size, size_t align)
{
    size_t bytes;
    if (lnv_mul_overflow_size(count, elem_size, &bytes)) return NULL;
    return lnv_alloc(a, bytes, align);
}

/* ---- Tracking allocator ----------------------------------------------------- */

typedef struct LnvAllocStats {
    uint64_t live_bytes;
    uint64_t live_count;
    uint64_t peak_bytes;
    uint64_t total_count;   /* successful allocations, including reallocs */
    uint64_t failed_count;  /* failures, including injected ones */
} LnvAllocStats;

typedef struct LnvTrackingHeader_ LnvTrackingHeader_;

/**
 * Wraps a parent allocator, counts allocations, records every live block (for leak
 * reports) and can inject failures to test out-of-memory paths. Thread-safe.
 * Use `&tracking.iface` wherever an LnvAllocator is expected.
 */
typedef struct LnvTrackingAllocator {
    LnvAllocator iface;
    const LnvAllocator *parent;
    void *lock_;                  /* internal LnvMutex, allocated from parent */
    LnvTrackingHeader_ *head_;
    LnvAllocStats stats_;
    uint64_t next_seq_;
    int64_t fail_after_;          /* < 0: disabled; otherwise successful allocations left before failing */
} LnvTrackingAllocator;

/** @param parent NULL = default allocator. */
LNV_API LnvResult lnv_tracking_allocator_init(LnvTrackingAllocator *t, const LnvAllocator *parent);
/** Releases internal state. Live blocks are NOT freed (they belong to the leaking code). */
LNV_API void lnv_tracking_allocator_destroy(LnvTrackingAllocator *t);
LNV_API void lnv_tracking_allocator_stats(LnvTrackingAllocator *t, LnvAllocStats *out_stats);
/** After `count` more successful allocations every allocation fails; count < 0 disables. */
LNV_API void lnv_tracking_allocator_fail_after(LnvTrackingAllocator *t, int64_t count);

typedef void (*LnvLeakFn)(void *user, const void *ptr, size_t size, uint64_t sequence);
/** Calls `fn` for every live block (oldest first is not guaranteed). @return number of live blocks. */
LNV_API uint64_t lnv_tracking_allocator_report(LnvTrackingAllocator *t, LnvLeakFn fn, void *user);

LNV_EXTERN_C_END

#endif /* LUNIVECT_CORE_ALLOC_H */
