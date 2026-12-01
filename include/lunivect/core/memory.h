/*
 * Lunivect Core - arena, fixed-size pool and generational handle table.
 * SPDX-License-Identifier: MIT
 *
 * Ownership rules: docs/architecture/07-memory-and-lifetime.md.
 * None of these types are internally synchronized; they belong to one thread at a time.
 */
#ifndef LUNIVECT_CORE_MEMORY_H
#define LUNIVECT_CORE_MEMORY_H

#include "lunivect/core/alloc.h"

LNV_EXTERN_C_BEGIN

/* ---- Arena ---------------------------------------------------------------------
 * Linear allocator for frame-temporary and parse-temporary data. Individual frees are
 * not supported; use marks or reset. Blocks are kept across reset/rewind so a steady
 * workload performs no heap allocation after warm-up.
 */
typedef struct LnvArenaBlock_ LnvArenaBlock_;

typedef struct LnvArena {
    const LnvAllocator *allocator;
    LnvArenaBlock_ *first_;
    LnvArenaBlock_ *current_;
    size_t block_size_;     /* default capacity of new blocks */
    size_t max_total_;      /* 0 = unlimited; caps total reserved bytes (untrusted input) */
    size_t total_reserved_;
} LnvArena;

typedef struct LnvArenaMark {
    LnvArenaBlock_ *block_;
    size_t used_;
} LnvArenaMark;

/**
 * @param allocator  NULL = default allocator.
 * @param block_size Default block capacity in bytes; 0 = 64 KiB.
 * @param max_total  Maximum total bytes reserved from the allocator; 0 = unlimited.
 */
LNV_API void lnv_arena_init(LnvArena *arena, const LnvAllocator *allocator, size_t block_size, size_t max_total);
LNV_API void lnv_arena_destroy(LnvArena *arena);
/** @return Pointer aligned to `align` (power of two), or NULL on OOM / limit / bad align. size 0 is allowed. */
LNV_API void *lnv_arena_alloc(LnvArena *arena, size_t size, size_t align);
LNV_API void *lnv_arena_alloc_zero(LnvArena *arena, size_t size, size_t align);
/** Copy `len` bytes and append a NUL terminator. */
LNV_API char *lnv_arena_strndup(LnvArena *arena, const char *s, size_t len);
LNV_API LnvArenaMark lnv_arena_mark(const LnvArena *arena);
/** Release everything allocated after `mark`. Marks taken after `mark` become invalid. */
LNV_API void lnv_arena_rewind(LnvArena *arena, LnvArenaMark mark);
/** Release everything; keeps the blocks for reuse. */
LNV_API void lnv_arena_reset(LnvArena *arena);
/** Bytes handed out since the last reset (excluding alignment padding is not guaranteed). */
LNV_API size_t lnv_arena_used(const LnvArena *arena);
LNV_API size_t lnv_arena_reserved(const LnvArena *arena);

/* ---- Pool -------------------------------------------------------------------------
 * Fixed-size object pool with O(1) alloc/free and stable addresses.
 */
typedef struct LnvPoolChunk_ LnvPoolChunk_;

typedef struct LnvPool {
    const LnvAllocator *allocator;
    size_t item_size_;      /* rounded up, >= sizeof(void*) */
    size_t item_align_;
    size_t items_per_chunk_;
    void *free_list_;
    LnvPoolChunk_ *chunks_;
    size_t live_count_;
    size_t capacity_;
} LnvPool;

/** @param items_per_chunk 0 = 64. */
LNV_API LnvResult lnv_pool_init(LnvPool *pool, const LnvAllocator *allocator, size_t item_size, size_t item_align,
                                size_t items_per_chunk);
LNV_API void lnv_pool_destroy(LnvPool *pool);
/** @return Uninitialized item or NULL on OOM. */
LNV_API void *lnv_pool_alloc(LnvPool *pool);
/** `item` must come from this pool and must not be freed twice. Accepts NULL. */
LNV_API void lnv_pool_free(LnvPool *pool, void *item);
LNV_API size_t lnv_pool_live_count(const LnvPool *pool);

/* ---- Generational handle table ---------------------------------------------------
 * Maps 64-bit handles to fixed-size payloads with stable addresses. Handle layout:
 *   bits 63..32  slot index + 1   (so the all-zero handle is never valid)
 *   bits 31..8   generation (1..0xFFFFFF), incremented on release
 *   bits  7..0   type tag (1..255) of the table
 * A released handle is detected as stale forever (until the generation counter of that
 * slot would wrap, at which point the slot is retired instead of reused).
 */
#define LNV_HANDLE_NULL ((uint64_t)0)
#define LNV_HANDLE_MAX_GENERATION 0xFFFFFFu

LNV_INLINE uint32_t lnv_handle_type_tag(uint64_t h) { return (uint32_t)(h & 0xFFu); }
LNV_INLINE uint32_t lnv_handle_generation(uint64_t h) { return (uint32_t)((h >> 8) & 0xFFFFFFu); }

typedef struct LnvHandleTable {
    const LnvAllocator *allocator;
    size_t payload_size_;
    size_t stride_;
    size_t align_;
    uint32_t type_tag_;
    uint32_t max_slots_;
    uint32_t slot_count_;
    uint32_t live_count_;
    uint32_t free_head_;     /* slot index + 1; 0 = empty */
    uint32_t chunk_count_;
    uint32_t chunk_capacity_;
    unsigned char **chunks_;
} LnvHandleTable;

/**
 * @param type_tag  1..255; identifies the object type (handles of other tables are rejected).
 * @param max_slots Upper bound on simultaneously existing + retired slots; 0 = 2^24.
 */
LNV_API LnvResult lnv_handle_table_init(LnvHandleTable *table, const LnvAllocator *allocator, size_t payload_size,
                                        size_t payload_align, uint32_t type_tag, uint32_t max_slots);
LNV_API void lnv_handle_table_destroy(LnvHandleTable *table);
/** Create an entry with a zeroed payload. @return LNV_OK, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_LIMIT_EXCEEDED. */
LNV_API LnvResult lnv_handle_table_create(LnvHandleTable *table, uint64_t *out_handle, void **out_payload);
/** @return Payload, or NULL if the handle is null, stale, out of range or of another type. */
LNV_API void *lnv_handle_table_get(const LnvHandleTable *table, uint64_t handle);
/** @return LNV_OK or LNV_ERR_STALE_HANDLE. */
LNV_API LnvResult lnv_handle_table_release(LnvHandleTable *table, uint64_t handle);
LNV_API uint32_t lnv_handle_table_count(const LnvHandleTable *table);
/**
 * Iterate live entries. Start with *cursor = 0. Releasing the current entry during
 * iteration is allowed; creating entries during iteration may or may not visit them.
 * @return false when done.
 */
LNV_API bool lnv_handle_table_next(const LnvHandleTable *table, uint32_t *cursor, uint64_t *out_handle,
                                   void **out_payload);

LNV_EXTERN_C_END

#endif /* LUNIVECT_CORE_MEMORY_H */
