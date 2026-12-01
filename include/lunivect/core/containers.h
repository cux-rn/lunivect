/*
 * Lunivect Core - containers: dynamic array, u64 hash map, lock-free queues.
 * SPDX-License-Identifier: MIT
 *
 * LnvVec and LnvHashMapU64 are not synchronized. LnvSpscRing and LnvMpmcQueue are
 * lock-free for their documented producer/consumer counts and are [realtime-safe] after
 * initialization (no allocation, no locks).
 */
#ifndef LUNIVECT_CORE_CONTAINERS_H
#define LUNIVECT_CORE_CONTAINERS_H

#include "lunivect/core/alloc.h"
#include "lunivect/core/atomic.h"

LNV_EXTERN_C_BEGIN

/* ---- Dynamic array (type-erased) ------------------------------------------------ */
typedef struct LnvVec {
    void *data;
    size_t count;
    size_t capacity;
    size_t elem_size;
    size_t elem_align;
    const LnvAllocator *allocator;
} LnvVec;

/** @param allocator NULL = default allocator. elem_align must be a power of two. */
LNV_API void lnv_vec_init(LnvVec *v, const LnvAllocator *allocator, size_t elem_size, size_t elem_align);
LNV_API void lnv_vec_destroy(LnvVec *v);
LNV_API LnvResult lnv_vec_reserve(LnvVec *v, size_t min_capacity);
/** Grow (new elements zeroed) or shrink to `count`. */
LNV_API LnvResult lnv_vec_resize(LnvVec *v, size_t count);
LNV_API LnvResult lnv_vec_push(LnvVec *v, const void *elem);
LNV_API LnvResult lnv_vec_push_n(LnvVec *v, const void *elems, size_t n);
/** Append a zeroed element and return a pointer to it via out_elem. */
LNV_API LnvResult lnv_vec_emplace(LnvVec *v, void **out_elem);
LNV_API LnvResult lnv_vec_insert(LnvVec *v, size_t index, const void *elem);
/** Order-preserving removal. */
LNV_API void lnv_vec_remove(LnvVec *v, size_t index);
/** O(1) removal; moves the last element into `index`. */
LNV_API void lnv_vec_swap_remove(LnvVec *v, size_t index);
/** @return false if empty. out_elem may be NULL. */
LNV_API bool lnv_vec_pop(LnvVec *v, void *out_elem);
LNV_API void lnv_vec_clear(LnvVec *v);

LNV_INLINE void *lnv_vec_at(const LnvVec *v, size_t index)
{
    LNV_ASSERT(index < v->count);
    return (unsigned char *)v->data + index * v->elem_size;
}
#define LNV_VEC_AT(vec, T, index) ((T *)lnv_vec_at((vec), (index)))

/* ---- Hash map: uint64 -> uint64 (Robin Hood, backward-shift deletion) ----------- */
typedef struct LnvHashMapU64 {
    uint64_t *keys_;
    uint64_t *values_;
    uint32_t *dist_;     /* 0 = empty, otherwise probe distance + 1 (32-bit: can never overflow) */
    size_t capacity_;    /* power of two or 0 */
    size_t count_;
    const LnvAllocator *allocator;
} LnvHashMapU64;

LNV_API void lnv_hashmap_u64_init(LnvHashMapU64 *m, const LnvAllocator *allocator);
LNV_API void lnv_hashmap_u64_destroy(LnvHashMapU64 *m);
LNV_API void lnv_hashmap_u64_clear(LnvHashMapU64 *m);
LNV_API LnvResult lnv_hashmap_u64_reserve(LnvHashMapU64 *m, size_t count);
/** Insert or overwrite. On LNV_ERR_OUT_OF_MEMORY the map is unchanged. */
LNV_API LnvResult lnv_hashmap_u64_set(LnvHashMapU64 *m, uint64_t key, uint64_t value);
LNV_API bool lnv_hashmap_u64_get(const LnvHashMapU64 *m, uint64_t key, uint64_t *out_value);
LNV_API bool lnv_hashmap_u64_remove(LnvHashMapU64 *m, uint64_t key, uint64_t *out_value);
LNV_API size_t lnv_hashmap_u64_count(const LnvHashMapU64 *m);
/** Iterate; start with *cursor = 0. Do not modify the map while iterating. */
LNV_API bool lnv_hashmap_u64_next(const LnvHashMapU64 *m, size_t *cursor, uint64_t *out_key, uint64_t *out_value);

/* ---- Single-producer single-consumer ring (fixed element size) ----------------- */
typedef struct LnvSpscRing {
    LnvAtomicU64 head_;                           /* consumer position */
    unsigned char pad0_[LNV_CACHE_LINE - sizeof(LnvAtomicU64)];
    LnvAtomicU64 tail_;                           /* producer position */
    unsigned char pad1_[LNV_CACHE_LINE - sizeof(LnvAtomicU64)];
    unsigned char *buffer_;
    size_t elem_size_;
    size_t mask_;
    const LnvAllocator *allocator;
} LnvSpscRing;

/** @param capacity Rounded up to a power of two. */
LNV_API LnvResult lnv_spsc_ring_init(LnvSpscRing *r, const LnvAllocator *allocator, size_t elem_size, size_t capacity);
LNV_API void lnv_spsc_ring_destroy(LnvSpscRing *r);
/** Producer only. @return false if full. [realtime-safe] */
LNV_API bool lnv_spsc_ring_push(LnvSpscRing *r, const void *elem);
/** Consumer only. @return false if empty. [realtime-safe] */
LNV_API bool lnv_spsc_ring_pop(LnvSpscRing *r, void *out_elem);
/** Approximate number of queued elements. */
LNV_API size_t lnv_spsc_ring_count(LnvSpscRing *r);
LNV_API size_t lnv_spsc_ring_capacity(const LnvSpscRing *r);

/* ---- Bounded multi-producer multi-consumer queue (D. Vyukov's algorithm) ------- */
typedef struct LnvMpmcQueue {
    LnvAtomicU64 enqueue_pos_;
    unsigned char pad0_[LNV_CACHE_LINE - sizeof(LnvAtomicU64)];
    LnvAtomicU64 dequeue_pos_;
    unsigned char pad1_[LNV_CACHE_LINE - sizeof(LnvAtomicU64)];
    unsigned char *cells_;
    size_t cell_stride_;
    size_t elem_size_;
    size_t mask_;
    const LnvAllocator *allocator;
} LnvMpmcQueue;

/** @param capacity Rounded up to a power of two, minimum 2. */
LNV_API LnvResult lnv_mpmc_queue_init(LnvMpmcQueue *q, const LnvAllocator *allocator, size_t elem_size, size_t capacity);
LNV_API void lnv_mpmc_queue_destroy(LnvMpmcQueue *q);
/** @return false if full. [any-thread] [realtime-safe] */
LNV_API bool lnv_mpmc_queue_push(LnvMpmcQueue *q, const void *elem);
/** @return false if empty. [any-thread] [realtime-safe] */
LNV_API bool lnv_mpmc_queue_pop(LnvMpmcQueue *q, void *out_elem);

LNV_EXTERN_C_END

#endif /* LUNIVECT_CORE_CONTAINERS_H */
