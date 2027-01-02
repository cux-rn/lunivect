/*
 * Lunivect Core - containers: dynamic array, u64 hash map, lock-free queues.
 * SPDX-License-Identifier: MIT
 *
 * LnvVec and LnvHashMapU64 are not synchronized. LnvSpscRing and LnvMpmcQueue are
 * lock-free for their documented producer/consumer counts and are [realtime-safe] after
 * initialization (no allocation, no locks).
 * @stability stable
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

/**
 * Initialize an empty dynamic array.
 * @param allocator NULL = default allocator. elem_align must be a power of two.
 * @thread owner-thread (unsynchronized)
 * @ownership Initializes caller-owned `v`; `allocator` (if non-NULL) must outlive `v`.
 * @return None.
 */
LNV_API void lnv_vec_init(LnvVec *v, const LnvAllocator *allocator, size_t elem_size, size_t elem_align);
/**
 * Release the backing buffer of `v` and reset it to empty.
 * @thread owner-thread (unsynchronized)
 * @ownership Releases storage owned by `v`.
 * @return None.
 */
LNV_API void lnv_vec_destroy(LnvVec *v);
/**
 * Ensure `v` can hold at least `min_capacity` elements without reallocating.
 * @thread owner-thread (unsynchronized)
 * @ownership Borrows `v`.
 * @return LNV_OK, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_OVERFLOW, or LNV_ERR_INVALID_ARGUMENT.
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_vec_reserve(LnvVec *v, size_t min_capacity);
/**
 * Grow (new elements zeroed) or shrink `v` to `count`.
 * @thread owner-thread (unsynchronized)
 * @ownership Borrows `v`.
 * @return LNV_OK, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_OVERFLOW, or LNV_ERR_INVALID_ARGUMENT.
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_vec_resize(LnvVec *v, size_t count);
/**
 * Append a copy of `elem` to `v`. `elem` may be an element of `v`.
 * @thread owner-thread (unsynchronized)
 * @ownership Copies bytes from `elem` into `v`.
 * @return LNV_OK, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_OVERFLOW, or LNV_ERR_INVALID_ARGUMENT.
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_vec_push(LnvVec *v, const void *elem);
/**
 * Append `n` contiguous elements from `elems` to `v`. They may be elements of `v`.
 * @thread owner-thread (unsynchronized)
 * @ownership Copies bytes from `elems` into `v`.
 * @return LNV_OK, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_OVERFLOW, or LNV_ERR_INVALID_ARGUMENT.
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_vec_push_n(LnvVec *v, const void *elems, size_t n);
/**
 * Append a zeroed element and return a pointer to it via `out_elem`.
 * @thread owner-thread (unsynchronized)
 * @ownership Returned `*out_elem` is borrowed from `v` and invalidated by reallocation or destroy.
 * @return LNV_OK, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_OVERFLOW, or LNV_ERR_INVALID_ARGUMENT.
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_vec_emplace(LnvVec *v, void **out_elem);
/**
 * Insert a copy of `elem` at `index`, shifting subsequent elements right. `elem` may be an element of `v`.
 * @thread owner-thread (unsynchronized)
 * @ownership Copies bytes from `elem` into `v`.
 * @return LNV_OK, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_OVERFLOW, or LNV_ERR_INVALID_ARGUMENT.
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_vec_insert(LnvVec *v, size_t index, const void *elem);
/**
 * Order-preserving removal at `index`.
 * @thread owner-thread (unsynchronized)
 * @ownership Borrows `v`.
 * @return None.
 */
LNV_API void lnv_vec_remove(LnvVec *v, size_t index);
/**
 * O(1) removal; moves the last element into `index`.
 * @thread owner-thread (unsynchronized)
 * @ownership Borrows `v`.
 * @return None.
 */
LNV_API void lnv_vec_swap_remove(LnvVec *v, size_t index);
/**
 * Pop the last element into `out_elem` (may be NULL).
 * @thread owner-thread (unsynchronized)
 * @ownership Copies removed element into caller-owned `out_elem` if non-NULL.
 * @return false if empty, true otherwise.
 */
LNV_API bool lnv_vec_pop(LnvVec *v, void *out_elem);
/**
 * Remove all elements while retaining allocated capacity.
 * @thread owner-thread (unsynchronized)
 * @ownership Borrows `v`.
 * @return None.
 */
LNV_API void lnv_vec_clear(LnvVec *v);

LNV_INLINE void *lnv_vec_at(const LnvVec *v, size_t index)
{
    LNV_ASSERT(index < v->count);
    return (unsigned char *)v->data + index * v->elem_size;
}
/* For LNV_VEC_AT: debug builds check that the element type is as large as the one the array was made for. */
LNV_INLINE void *lnv_vec_at_sized_(const LnvVec *v, size_t index, size_t elem_size)
{
    LNV_ASSERT(elem_size == v->elem_size);
    LNV_UNUSED(elem_size);
    return lnv_vec_at(v, index);
}
#define LNV_VEC_AT(vec, T, index) ((T *)lnv_vec_at_sized_((vec), (index), sizeof(T)))

/* ---- Hash map: uint64 -> uint64 (Robin Hood, backward-shift deletion) ----------- */
typedef struct LnvHashMapU64 {
    uint64_t *keys_;
    uint64_t *values_;
    uint32_t *dist_;     /* 0 = empty, otherwise probe distance + 1 (32-bit: can never overflow) */
    size_t capacity_;    /* power of two or 0 */
    size_t count_;
    const LnvAllocator *allocator;
} LnvHashMapU64;

/**
 * Initialize an empty uint64 -> uint64 hash map.
 * @thread owner-thread (unsynchronized)
 * @ownership Initializes caller-owned `m`; `allocator` (if non-NULL) must outlive `m`.
 * @return None.
 */
LNV_API void lnv_hashmap_u64_init(LnvHashMapU64 *m, const LnvAllocator *allocator);
/**
 * Release all memory owned by `m`.
 * @thread owner-thread (unsynchronized)
 * @ownership Releases storage owned by `m`.
 * @return None.
 */
LNV_API void lnv_hashmap_u64_destroy(LnvHashMapU64 *m);
/**
 * Remove all entries while retaining capacity.
 * @thread owner-thread (unsynchronized)
 * @ownership Borrows `m`.
 * @return None.
 */
LNV_API void lnv_hashmap_u64_clear(LnvHashMapU64 *m);
/**
 * Reserve bucket capacity for at least `count` entries.
 * @thread owner-thread (unsynchronized)
 * @ownership Borrows `m`.
 * @return LNV_OK, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_OVERFLOW.
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_hashmap_u64_reserve(LnvHashMapU64 *m, size_t count);
/**
 * Insert or overwrite `key` with `value`. On LNV_ERR_OUT_OF_MEMORY the map is unchanged.
 * @thread owner-thread (unsynchronized)
 * @ownership Borrows `m`.
 * @return LNV_OK, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_OVERFLOW.
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_hashmap_u64_set(LnvHashMapU64 *m, uint64_t key, uint64_t value);
/**
 * Look up `key` in `m`.
 * @thread owner-thread (unsynchronized; concurrent reads safe if unmodified)
 * @ownership Borrows `m`; writes `*out_value` if non-NULL and found.
 * @return true if found, false otherwise.
 */
LNV_API bool lnv_hashmap_u64_get(const LnvHashMapU64 *m, uint64_t key, uint64_t *out_value);
/**
 * Remove `key` from `m`.
 * @thread owner-thread (unsynchronized)
 * @ownership Borrows `m`; writes removed value to `*out_value` if non-NULL and found.
 * @return true if removed, false if not found.
 */
LNV_API bool lnv_hashmap_u64_remove(LnvHashMapU64 *m, uint64_t key, uint64_t *out_value);
/**
 * Return the number of live entries in `m`.
 * @thread owner-thread (unsynchronized; concurrent reads safe if unmodified)
 * @ownership Borrows `m`.
 * @return Entry count.
 */
LNV_API size_t lnv_hashmap_u64_count(const LnvHashMapU64 *m);
/**
 * Iterate entries; start with `*cursor = 0`. Do not modify the map while iterating.
 * @thread owner-thread (unsynchronized)
 * @ownership Borrows `m`; updates `*cursor`, `*out_key`, and `*out_value`.
 * @return true if an entry was yielded, false when done.
 */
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

/**
 * Initialize a single-producer single-consumer lock-free ring buffer.
 * @param capacity Rounded up to a power of two.
 * @thread owner-thread (exclusive during init)
 * @ownership Initializes caller-owned `r`; `allocator` (if non-NULL) must outlive `r`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_OVERFLOW, or LNV_ERR_OUT_OF_MEMORY.
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_spsc_ring_init(LnvSpscRing *r, const LnvAllocator *allocator, size_t elem_size, size_t capacity);
/**
 * Release the ring buffer storage.
 * @thread owner-thread (exclusive; no producer/consumer in flight)
 * @ownership Releases storage owned by `r`.
 * @return None.
 */
LNV_API void lnv_spsc_ring_destroy(LnvSpscRing *r);
/**
 * Push one element. [realtime-safe]
 * @thread single producer thread
 * @ownership Copies bytes from `elem` into `r`.
 * @return true on success, false if full.
 */
LNV_API bool lnv_spsc_ring_push(LnvSpscRing *r, const void *elem);
/**
 * Pop one element. [realtime-safe]
 * @thread single consumer thread
 * @ownership Copies bytes from `r` into caller-owned `out_elem`.
 * @return true on success, false if empty.
 */
LNV_API bool lnv_spsc_ring_pop(LnvSpscRing *r, void *out_elem);
/**
 * Approximate number of queued elements, 0 to capacity; exact only on the producer or consumer
 * thread while the other side is idle. [realtime-safe]
 * @thread any-thread
 * @ownership Borrows `r`.
 * @return Approximate queued element count.
 */
LNV_API size_t lnv_spsc_ring_count(LnvSpscRing *r);
/**
 * Return the fixed slot capacity of `r`.
 * @thread any-thread (immutable after init)
 * @ownership Borrows `r`.
 * @return Element capacity.
 */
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

/**
 * Initialize a bounded multi-producer multi-consumer lock-free queue.
 * @param capacity Rounded up to a power of two, minimum 2.
 * @thread owner-thread (exclusive during init)
 * @ownership Initializes caller-owned `q`; `allocator` (if non-NULL) must outlive `q`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_OVERFLOW, or LNV_ERR_OUT_OF_MEMORY.
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_mpmc_queue_init(LnvMpmcQueue *q, const LnvAllocator *allocator, size_t elem_size, size_t capacity);
/**
 * Release queue storage.
 * @thread owner-thread (exclusive; no producers/consumers in flight)
 * @ownership Releases storage owned by `q`.
 * @return None.
 */
LNV_API void lnv_mpmc_queue_destroy(LnvMpmcQueue *q);
/**
 * Enqueue one element. [realtime-safe]
 * @thread any-thread
 * @ownership Copies bytes from `elem` into `q`.
 * @return true on success, false if full.
 */
LNV_API bool lnv_mpmc_queue_push(LnvMpmcQueue *q, const void *elem);
/**
 * Dequeue one element. [realtime-safe]
 * @thread any-thread
 * @ownership Copies bytes from `q` into caller-owned `out_elem`.
 * @return true on success, false if empty.
 */
LNV_API bool lnv_mpmc_queue_pop(LnvMpmcQueue *q, void *out_elem);

LNV_EXTERN_C_END

#endif /* LUNIVECT_CORE_CONTAINERS_H */
