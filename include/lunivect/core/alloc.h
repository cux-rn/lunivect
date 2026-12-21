/*
 * Lunivect Core - allocator interface and tracking allocator.
 * SPDX-License-Identifier: MIT
 *
 * All heap memory in Lunivect goes through an LnvAllocator so that hosts can inject their
 * own allocator (docs/architecture/05-context-and-embedding.md). Sizes and alignments are
 * passed back on free/realloc, which enables sized deallocation and cheap tracking.
 * @stability stable
 */
#ifndef LUNIVECT_CORE_ALLOC_H
#define LUNIVECT_CORE_ALLOC_H

#include "lunivect/core/base.h"
#include "lunivect/core/overflow.h"
#include "lunivect/core/atomic.h"

LNV_EXTERN_C_BEGIN

/**
 * Allocator interface (RFC-0021 §3.2 / §4.2 class ③, frozen in 1.x).
 * Set `size = sizeof(LnvAllocator)` (or use lnv_allocator_init()). No trailing fields will be added
 * in 1.x so value-embedded wrappers such as `LnvTrackingAllocator` remain ABI-stable.
 * `align` is a power of two. `alloc` returns NULL on failure.
 * `realloc` returns NULL on failure and leaves the old block untouched.
 * `free` accepts NULL. Implementations used by more than one thread must be thread-safe.
 */
typedef struct LnvAllocator {
    uint32_t size; /* = sizeof(LnvAllocator) */
    void *(*alloc)(void *user, size_t size, size_t align);
    void *(*realloc)(void *user, void *ptr, size_t old_size, size_t new_size, size_t align);
    void (*free)(void *user, void *ptr, size_t size, size_t align);
    void *user;
} LnvAllocator;

/** Frozen 1.0 minimum byte size of LnvAllocator (RFC-0021 §3.3). Never update when appending 1.1+ fields. */
#if !defined(LNV_TEST_ALLOW_SIZE_1_0_OVERRIDE_) || !defined(LNV_ALLOCATOR_SIZE_1_0)
#  define LNV_ALLOCATOR_SIZE_1_0 ((uint32_t)LNV_SIZE_THROUGH(LnvAllocator, user))
#endif

LNV_INLINE LnvAllocator lnv_allocator_init(void)
{
    LnvAllocator a;
    a.size = (uint32_t)sizeof(LnvAllocator);
    a.alloc = NULL;
    a.realloc = NULL;
    a.free = NULL;
    a.user = NULL;
    return a;
}

/** System allocator (malloc / aligned allocation). Thread-safe. Never NULL. @thread any-thread @ownership Returned pointer has static storage duration. @return Non-NULL borrowed allocator pointer. */
LNV_API const LnvAllocator *lnv_default_allocator(void);

LNV_INLINE void *lnv_alloc(const LnvAllocator *a, size_t size, size_t align)
{
    if (size == 0 || !lnv_is_pow2_size(align)) return NULL;
    LNV_ASSERT(a != NULL && a->size >= LNV_ALLOCATOR_SIZE_1_0 && a->alloc != NULL);
    if (LNV_UNLIKELY(a == NULL || a->size < LNV_ALLOCATOR_SIZE_1_0 || a->alloc == NULL)) return NULL;
    return a->alloc(a->user, size, align);
}

LNV_INLINE void *lnv_realloc(const LnvAllocator *a, void *ptr, size_t old_size, size_t new_size, size_t align)
{
    if (new_size == 0 || !lnv_is_pow2_size(align)) return NULL;
    LNV_ASSERT(a != NULL && a->size >= LNV_ALLOCATOR_SIZE_1_0);
    if (LNV_UNLIKELY(a == NULL || a->size < LNV_ALLOCATOR_SIZE_1_0)) return NULL;
    if (ptr == NULL) {
        LNV_ASSERT(a->alloc != NULL);
        if (LNV_UNLIKELY(a->alloc == NULL)) return NULL;
        return a->alloc(a->user, new_size, align);
    }
    LNV_ASSERT(a->realloc != NULL);
    if (LNV_UNLIKELY(a->realloc == NULL)) return NULL;
    return a->realloc(a->user, ptr, old_size, new_size, align);
}

/**
 * Release a block allocated from `a`. Accepts NULL `ptr`.
 * Contract (RFC-0021 §3.3 / OQ-4): if `a` has an invalid `size` (`< LNV_ALLOCATOR_SIZE_1_0`),
 * Debug builds assert via LNV_ASSERT, while Release builds safely skip the call without
 * out-of-bounds reads — which silently leaks `ptr`. Callers must initialize `a->size = sizeof(LnvAllocator)`.
 */
LNV_INLINE void lnv_free(const LnvAllocator *a, void *ptr, size_t size, size_t align)
{
    if (ptr == NULL) return;
    LNV_ASSERT(a != NULL && a->size >= LNV_ALLOCATOR_SIZE_1_0 && a->free != NULL);
    if (LNV_UNLIKELY(a == NULL || a->size < LNV_ALLOCATOR_SIZE_1_0 || a->free == NULL)) return;
    a->free(a->user, ptr, size, align);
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

/** @param parent NULL = default allocator. @thread any-thread (exclusive during init) @ownership Initializes caller-owned `t`; `parent` (if non-NULL) must outlive `t`. @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_OUT_OF_MEMORY. */
LNV_API LnvResult lnv_tracking_allocator_init(LnvTrackingAllocator *t, const LnvAllocator *parent);
/** Releases internal state. Live blocks are NOT freed (they belong to the leaking code). @thread any-thread (exclusive) @ownership Releases internal state owned by `t`. @return None. */
LNV_API void lnv_tracking_allocator_destroy(LnvTrackingAllocator *t);
/** Copy current allocation statistics into `*out_stats`. @thread any-thread @ownership Borrows `t`; writes caller-owned `*out_stats`. @return None. */
LNV_API void lnv_tracking_allocator_stats(LnvTrackingAllocator *t, LnvAllocStats *out_stats);
/** After `count` more successful allocations every allocation fails; count < 0 disables. @thread any-thread @ownership Borrows `t`. @return None. */
LNV_API void lnv_tracking_allocator_fail_after(LnvTrackingAllocator *t, int64_t count);

/** Called on the thread that calls lnv_tracking_allocator_report, without the allocator's lock held:
 *  it may use the allocator. `ptr` identifies the block; another thread may free it meanwhile. */
typedef void (*LnvLeakFn)(void *user, const void *ptr, size_t size, uint64_t sequence);
/** Calls `fn` for every block live when the report starts and still live when reached (newest first;
 *  blocks allocated during the report are skipped). @thread any-thread @ownership Borrows `t` and `user`. @return number of blocks reported. */
LNV_API uint64_t lnv_tracking_allocator_report(LnvTrackingAllocator *t, LnvLeakFn fn, void *user);

LNV_EXTERN_C_END

#endif /* LUNIVECT_CORE_ALLOC_H */
