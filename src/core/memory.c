/*
 * Lunivect Core - arena, pool, generational handle table.
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/core/memory.h"

#include <string.h>

/* ==== Arena ======================================================================== */

struct LnvArenaBlock_ {
    LnvArenaBlock_ *next;
    size_t capacity;  /* usable bytes after the header */
    size_t used;
    size_t reserved_; /* keeps the data start 16-byte aligned on 32- and 64-bit targets */
};

#define LNV_ARENA_DEFAULT_BLOCK ((size_t)64 * 1024)
#define LNV_ARENA_BLOCK_ALIGN ((size_t)LNV_DEFAULT_ALIGN)

static unsigned char *lnv_arena_block_data_(LnvArenaBlock_ *b)
{
    return (unsigned char *)(b + 1);
}

/* Offset within block `b` where an allocation of (size, align) would start, or SIZE_MAX if it does not fit. */
static size_t lnv_arena_fit_(LnvArenaBlock_ *b, size_t size, size_t align)
{
    uintptr_t base = (uintptr_t)lnv_arena_block_data_(b);
    uintptr_t cur = base + b->used;
    uintptr_t aligned = (cur + (align - 1u)) & ~(uintptr_t)(align - 1u);
    size_t start = (size_t)(aligned - base);
    if (start < b->used || start > b->capacity || size > b->capacity - start) return SIZE_MAX;
    return start;
}

void lnv_arena_init(LnvArena *arena, const LnvAllocator *allocator, size_t block_size, size_t max_total)
{
    memset(arena, 0, sizeof(*arena));
    arena->allocator = allocator != NULL ? allocator : lnv_default_allocator();
    arena->block_size_ = block_size != 0 ? block_size : LNV_ARENA_DEFAULT_BLOCK;
    arena->max_total_ = max_total;
}

void lnv_arena_destroy(LnvArena *arena)
{
    LnvArenaBlock_ *b;
    if (arena == NULL) return;
    b = arena->first_;
    while (b != NULL) {
        LnvArenaBlock_ *next = b->next;
        lnv_free(arena->allocator, b, sizeof(LnvArenaBlock_) + b->capacity, LNV_ARENA_BLOCK_ALIGN);
        b = next;
    }
    arena->first_ = arena->current_ = NULL;
    arena->total_reserved_ = 0;
}

static LnvArenaBlock_ *lnv_arena_new_block_(LnvArena *arena, size_t size, size_t align)
{
    size_t need, capacity, bytes;
    LnvArenaBlock_ *b;
    if (lnv_add_overflow_size(size, align, &need)) return NULL;
    capacity = need > arena->block_size_ ? need : arena->block_size_;
    if (lnv_add_overflow_size(capacity, sizeof(LnvArenaBlock_), &bytes)) return NULL;
    if (arena->max_total_ != 0 &&
        (bytes > arena->max_total_ || arena->total_reserved_ > arena->max_total_ - bytes)) {
        /* Retry with exactly what is needed before giving up on the limit. */
        capacity = need;
        if (lnv_add_overflow_size(capacity, sizeof(LnvArenaBlock_), &bytes)) return NULL;
        if (bytes > arena->max_total_ || arena->total_reserved_ > arena->max_total_ - bytes) return NULL;
    }
    b = (LnvArenaBlock_ *)lnv_alloc(arena->allocator, bytes, LNV_ARENA_BLOCK_ALIGN);
    if (b == NULL) return NULL;
    b->next = NULL;
    b->capacity = capacity;
    b->used = 0;
    b->reserved_ = 0;
    arena->total_reserved_ += bytes;
    return b;
}

void *lnv_arena_alloc(LnvArena *arena, size_t size, size_t align)
{
    LnvArenaBlock_ *b;
    size_t start;
    if (!lnv_is_pow2_size(align)) return NULL;

    if (arena->current_ != NULL) {
        start = lnv_arena_fit_(arena->current_, size, align);
        if (start != SIZE_MAX) {
            arena->current_->used = start + size;
            return lnv_arena_block_data_(arena->current_) + start;
        }
        /* Blocks after `current` are empty (released by reset/rewind): reuse one that fits. */
        for (b = arena->current_->next; b != NULL; b = b->next) {
            start = lnv_arena_fit_(b, size, align);
            if (start != SIZE_MAX) {
                arena->current_ = b;
                b->used = start + size;
                return lnv_arena_block_data_(b) + start;
            }
        }
    }

    b = lnv_arena_new_block_(arena, size, align);
    if (b == NULL) return NULL;
    if (arena->current_ == NULL) {
        b->next = arena->first_;   /* keep any (empty) blocks after the new one */
        arena->first_ = b;
    } else {
        b->next = arena->current_->next;
        arena->current_->next = b;
    }
    arena->current_ = b;
    start = lnv_arena_fit_(b, size, align);
    LNV_ASSERT(start != SIZE_MAX);
    b->used = start + size;
    return lnv_arena_block_data_(b) + start;
}

void *lnv_arena_alloc_zero(LnvArena *arena, size_t size, size_t align)
{
    void *p = lnv_arena_alloc(arena, size, align);
    if (p != NULL && size != 0) memset(p, 0, size);
    return p;
}

char *lnv_arena_strndup(LnvArena *arena, const char *s, size_t len)
{
    size_t bytes;
    char *p;
    if (lnv_add_overflow_size(len, 1u, &bytes)) return NULL;
    p = (char *)lnv_arena_alloc(arena, bytes, 1u);
    if (p == NULL) return NULL;
    if (len != 0) memcpy(p, s, len);
    p[len] = '\0';
    return p;
}

LnvArenaMark lnv_arena_mark(const LnvArena *arena)
{
    LnvArenaMark m;
    m.block_ = arena->current_;
    m.used_ = arena->current_ != NULL ? arena->current_->used : 0;
    return m;
}

void lnv_arena_rewind(LnvArena *arena, LnvArenaMark mark)
{
    LnvArenaBlock_ *b;
    if (mark.block_ == NULL) {
        lnv_arena_reset(arena);
        return;
    }
    mark.block_->used = mark.used_;
    for (b = mark.block_->next; b != NULL; b = b->next) b->used = 0;
    arena->current_ = mark.block_;
}

void lnv_arena_reset(LnvArena *arena)
{
    LnvArenaBlock_ *b;
    for (b = arena->first_; b != NULL; b = b->next) b->used = 0;
    arena->current_ = NULL;   /* first allocation scans from `first_` via the reuse path */
    if (arena->first_ != NULL) arena->current_ = arena->first_;
}

size_t lnv_arena_used(const LnvArena *arena)
{
    size_t total = 0;
    const LnvArenaBlock_ *b;
    for (b = arena->first_; b != NULL; b = b->next) total += b->used;
    return total;
}

size_t lnv_arena_reserved(const LnvArena *arena)
{
    return arena->total_reserved_;
}

/* ==== Pool ========================================================================= */

struct LnvPoolChunk_ {
    LnvPoolChunk_ *next;
    size_t bytes;
};

static size_t lnv_pool_header_size_(size_t item_align)
{
    size_t h = 0;
    size_t a = item_align > LNV_ALIGNOF(LnvPoolChunk_) ? item_align : LNV_ALIGNOF(LnvPoolChunk_);
    (void)lnv_align_up_size(sizeof(LnvPoolChunk_), a, &h);
    return h;
}

LnvResult lnv_pool_init(LnvPool *pool, const LnvAllocator *allocator, size_t item_size, size_t item_align,
                        size_t items_per_chunk)
{
    size_t size;
    LNV_VERIFY_ARG(pool != NULL);
    LNV_VERIFY_ARG(item_size > 0);
    LNV_VERIFY_ARG(lnv_is_pow2_size(item_align));
    LNV_VERIFY_ARG(allocator == NULL || (allocator->size >= LNV_ALLOCATOR_SIZE_1_0
                                         && allocator->alloc != NULL && allocator->free != NULL));
    memset(pool, 0, sizeof(*pool));
    if (item_align < LNV_ALIGNOF(void *)) item_align = LNV_ALIGNOF(void *);
    size = item_size < sizeof(void *) ? sizeof(void *) : item_size;
    if (lnv_align_up_size(size, item_align, &size)) return LNV_ERR_OVERFLOW;
    pool->allocator = allocator != NULL ? allocator : lnv_default_allocator();
    pool->item_size_ = size;
    pool->item_align_ = item_align;
    pool->items_per_chunk_ = items_per_chunk != 0 ? items_per_chunk : 64u;
    return LNV_OK;
}

void lnv_pool_destroy(LnvPool *pool)
{
    LnvPoolChunk_ *c;
    size_t align;
    if (pool == NULL) return;
    c = pool->chunks_;
    align = pool->item_align_ > LNV_ALIGNOF(LnvPoolChunk_) ? pool->item_align_ : LNV_ALIGNOF(LnvPoolChunk_);
    while (c != NULL) {
        LnvPoolChunk_ *next = c->next;
        lnv_free(pool->allocator, c, c->bytes, align);
        c = next;
    }
    pool->chunks_ = NULL;
    pool->free_list_ = NULL;
    pool->live_count_ = 0;
    pool->capacity_ = 0;
}

static bool lnv_pool_grow_(LnvPool *pool)
{
    size_t header = lnv_pool_header_size_(pool->item_align_);
    size_t align = pool->item_align_ > LNV_ALIGNOF(LnvPoolChunk_) ? pool->item_align_ : LNV_ALIGNOF(LnvPoolChunk_);
    size_t items_bytes, bytes, i;
    unsigned char *mem;
    LnvPoolChunk_ *c;
    if (lnv_mul_overflow_size(pool->item_size_, pool->items_per_chunk_, &items_bytes)) return false;
    if (lnv_add_overflow_size(items_bytes, header, &bytes)) return false;
    mem = (unsigned char *)lnv_alloc(pool->allocator, bytes, align);
    if (mem == NULL) return false;
    c = (LnvPoolChunk_ *)(void *)mem;
    c->bytes = bytes;
    c->next = pool->chunks_;
    pool->chunks_ = c;
    /* Push items in reverse so allocation order follows address order. */
    for (i = pool->items_per_chunk_; i-- > 0;) {
        void **item = (void **)(void *)(mem + header + i * pool->item_size_);
        *item = pool->free_list_;
        pool->free_list_ = item;
    }
    pool->capacity_ += pool->items_per_chunk_;
    return true;
}

void *lnv_pool_alloc(LnvPool *pool)
{
    void **item;
    if (pool->free_list_ == NULL && !lnv_pool_grow_(pool)) return NULL;
    item = (void **)pool->free_list_;
    pool->free_list_ = *item;
    pool->live_count_++;
#if defined(LNV_DEBUG)
    memset(item, 0xCD, pool->item_size_);   /* so that it does not look like a freed one */
#endif
    return item;
}

#if defined(LNV_DEBUG)
#define LNV_POOL_CHECKED_CHUNKS_ 256u

/* Only the newest chunks are looked at, so that freeing many items of a large pool stays fast. */
static bool lnv_pool_owns_(const LnvPool *pool, const void *item)
{
    const size_t header = lnv_pool_header_size_(pool->item_align_);
    const uintptr_t at = (uintptr_t)item;
    const LnvPoolChunk_ *c;
    uint32_t left = LNV_POOL_CHECKED_CHUNKS_;
    for (c = pool->chunks_; c != NULL && left > 0u; c = c->next, --left) {
        const uintptr_t first = (uintptr_t)c + header;
        if (at >= first && at - first < c->bytes - header) return (at - first) % pool->item_size_ == 0u;
    }
    return c != NULL;   /* there are more: not known */
}

/* A freed slot holds the next free one and then 0xDD. Only what looks like that is searched for in the free list, which may be
 * long. A slot that has room for the pointer alone shows nothing and is not searched for. */
static bool lnv_pool_is_free_(const LnvPool *pool, const void *item)
{
    const unsigned char *const bytes = (const unsigned char *)item;
    const void *f;
    size_t i;
    if (pool->item_size_ <= sizeof(void *)) return false;
    for (i = sizeof(void *); i < pool->item_size_; ++i) {
        if (bytes[i] != 0xDDu) return false;
    }
    for (f = pool->free_list_; f != NULL; f = *(void *const *)f) {
        if (f == item) return true;
    }
    return false;
}
#endif

void lnv_pool_free(LnvPool *pool, void *item)
{
    if (item == NULL) return;
    LNV_ASSERT(pool->live_count_ > 0);
#if defined(LNV_DEBUG)
    LNV_ASSERT(lnv_pool_owns_(pool, item));
    LNV_ASSERT(!lnv_pool_is_free_(pool, item));
    memset(item, 0xDD, pool->item_size_);
#endif
    *(void **)item = pool->free_list_;
    pool->free_list_ = item;
    pool->live_count_--;
}

size_t lnv_pool_live_count(const LnvPool *pool)
{
    return pool->live_count_;
}

/* ==== Generational handle table ===================================================== */

#define LNV_HT_CHUNK_SLOTS 256u
#define LNV_HT_ALIVE 0xFFFFFFFFu
#define LNV_HT_RETIRED 0xFFFFFFFEu
#define LNV_HT_DEFAULT_MAX_SLOTS (1u << 24)

typedef struct LnvHtSlot_ {
    uint32_t generation;
    uint32_t next_free;   /* LNV_HT_ALIVE, LNV_HT_RETIRED, or next free slot index + 1 */
} LnvHtSlot_;

static size_t lnv_ht_payload_offset_(size_t align)
{
    size_t off = 0;
    (void)lnv_align_up_size(sizeof(LnvHtSlot_), align, &off);
    return off;
}

static LnvHtSlot_ *lnv_ht_slot_(const LnvHandleTable *t, uint32_t index)
{
    unsigned char *chunk = t->chunks_[index / LNV_HT_CHUNK_SLOTS];
    return (LnvHtSlot_ *)(void *)(chunk + (size_t)(index % LNV_HT_CHUNK_SLOTS) * t->stride_);
}

static void *lnv_ht_payload_(const LnvHandleTable *t, LnvHtSlot_ *slot)
{
    return (unsigned char *)slot + lnv_ht_payload_offset_(t->align_);
}

LnvResult lnv_handle_table_init(LnvHandleTable *table, const LnvAllocator *allocator, size_t payload_size,
                                size_t payload_align, uint32_t type_tag, uint32_t max_slots)
{
    size_t stride;
    LNV_VERIFY_ARG(table != NULL);
    LNV_VERIFY_ARG(type_tag >= 1u && type_tag <= 255u);
    LNV_VERIFY_ARG(lnv_is_pow2_size(payload_align));
    LNV_VERIFY_ARG(allocator == NULL || (allocator->size >= LNV_ALLOCATOR_SIZE_1_0
                                         && allocator->alloc != NULL && allocator->free != NULL));
    memset(table, 0, sizeof(*table));
    if (payload_align < LNV_ALIGNOF(LnvHtSlot_)) payload_align = LNV_ALIGNOF(LnvHtSlot_);
    if (lnv_add_overflow_size(lnv_ht_payload_offset_(payload_align), payload_size, &stride) ||
        lnv_align_up_size(stride, payload_align, &stride)) {
        return LNV_ERR_OVERFLOW;
    }
    table->allocator = allocator != NULL ? allocator : lnv_default_allocator();
    table->payload_size_ = payload_size;
    table->stride_ = stride;
    table->align_ = payload_align;
    table->type_tag_ = type_tag;
    table->max_slots_ = (max_slots == 0 || max_slots > LNV_HT_DEFAULT_MAX_SLOTS) ? LNV_HT_DEFAULT_MAX_SLOTS : max_slots;
    return LNV_OK;
}

void lnv_handle_table_destroy(LnvHandleTable *table)
{
    uint32_t i;
    if (table == NULL) return;
    for (i = 0; i < table->chunk_count_; ++i) {
        lnv_free(table->allocator, table->chunks_[i], table->stride_ * LNV_HT_CHUNK_SLOTS, table->align_);
    }
    if (table->chunks_ != NULL) {
        lnv_free(table->allocator, table->chunks_, sizeof(unsigned char *) * table->chunk_capacity_,
                 LNV_ALIGNOF(unsigned char *));
    }
    table->chunks_ = NULL;
    table->chunk_count_ = table->chunk_capacity_ = 0;
    table->slot_count_ = table->live_count_ = table->free_head_ = 0;
}

static LnvResult lnv_ht_add_chunk_(LnvHandleTable *t)
{
    unsigned char *chunk;
    if (t->chunk_count_ == t->chunk_capacity_) {
        uint32_t new_cap = t->chunk_capacity_ == 0 ? 4u : t->chunk_capacity_ * 2u;
        unsigned char **arr = (unsigned char **)lnv_alloc_array(t->allocator, new_cap, sizeof(unsigned char *),
                                                                LNV_ALIGNOF(unsigned char *));
        if (arr == NULL) return LNV_ERR_OUT_OF_MEMORY;
        if (t->chunks_ != NULL) {
            memcpy(arr, t->chunks_, sizeof(unsigned char *) * t->chunk_count_);
            lnv_free(t->allocator, t->chunks_, sizeof(unsigned char *) * t->chunk_capacity_, LNV_ALIGNOF(unsigned char *));
        }
        t->chunks_ = arr;
        t->chunk_capacity_ = new_cap;
    }
    chunk = (unsigned char *)lnv_alloc_array(t->allocator, LNV_HT_CHUNK_SLOTS, t->stride_, t->align_);
    if (chunk == NULL) return LNV_ERR_OUT_OF_MEMORY;
    t->chunks_[t->chunk_count_++] = chunk;
    return LNV_OK;
}

LnvResult lnv_handle_table_create(LnvHandleTable *table, uint64_t *out_handle, void **out_payload)
{
    uint32_t index;
    LnvHtSlot_ *slot;
    void *payload;
    if (out_handle != NULL) *out_handle = LNV_HANDLE_NULL;
    if (out_payload != NULL) *out_payload = NULL;
    LNV_VERIFY_ARG(table != NULL && out_handle != NULL);

    if (table->free_head_ != 0) {
        index = table->free_head_ - 1u;
        slot = lnv_ht_slot_(table, index);
        table->free_head_ = slot->next_free;
    } else {
        if (table->slot_count_ >= table->max_slots_) return LNV_ERR_LIMIT_EXCEEDED;
        if (table->slot_count_ == table->chunk_count_ * LNV_HT_CHUNK_SLOTS) {
            LnvResult r = lnv_ht_add_chunk_(table);
            if (r != LNV_OK) return r;
        }
        index = table->slot_count_++;
        slot = lnv_ht_slot_(table, index);
        slot->generation = 1;
    }
    slot->next_free = LNV_HT_ALIVE;
    payload = lnv_ht_payload_(table, slot);
    if (table->payload_size_ != 0) memset(payload, 0, table->payload_size_);
    table->live_count_++;
    *out_handle = ((uint64_t)(index + 1u) << 32) | ((uint64_t)slot->generation << 8) | (uint64_t)table->type_tag_;
    if (out_payload != NULL) *out_payload = payload;
    return LNV_OK;
}

static LnvHtSlot_ *lnv_ht_lookup_(const LnvHandleTable *t, uint64_t h)
{
    uint32_t index_plus_one = (uint32_t)(h >> 32);
    LnvHtSlot_ *slot;
    if (h == LNV_HANDLE_NULL || lnv_handle_type_tag(h) != t->type_tag_) return NULL;
    if (index_plus_one == 0 || index_plus_one > t->slot_count_) return NULL;
    slot = lnv_ht_slot_(t, index_plus_one - 1u);
    if (slot->next_free != LNV_HT_ALIVE || slot->generation != lnv_handle_generation(h)) return NULL;
    return slot;
}

void *lnv_handle_table_get(const LnvHandleTable *table, uint64_t handle)
{
    LnvHtSlot_ *slot = lnv_ht_lookup_(table, handle);
    return slot != NULL ? lnv_ht_payload_(table, slot) : NULL;
}

LnvResult lnv_handle_table_release(LnvHandleTable *table, uint64_t handle)
{
    LnvHtSlot_ *slot = lnv_ht_lookup_(table, handle);
    uint32_t index;
    if (slot == NULL) return LNV_ERR_STALE_HANDLE;
    index = (uint32_t)(handle >> 32) - 1u;
#if defined(LNV_DEBUG)
    if (table->payload_size_ != 0) memset(lnv_ht_payload_(table, slot), 0xDD, table->payload_size_);
#endif
    table->live_count_--;
    if (slot->generation >= LNV_HANDLE_MAX_GENERATION) {
        slot->next_free = LNV_HT_RETIRED;   /* never reuse: avoids generation wrap-around (ABA) */
        return LNV_OK;
    }
    slot->generation++;
    slot->next_free = table->free_head_;
    table->free_head_ = index + 1u;
    return LNV_OK;
}

uint32_t lnv_handle_table_count(const LnvHandleTable *table)
{
    return table->live_count_;
}

bool lnv_handle_table_next(const LnvHandleTable *table, uint32_t *cursor, uint64_t *out_handle, void **out_payload)
{
    while (*cursor < table->slot_count_) {
        uint32_t index = (*cursor)++;
        LnvHtSlot_ *slot = lnv_ht_slot_(table, index);
        if (slot->next_free == LNV_HT_ALIVE) {
            if (out_handle != NULL) {
                *out_handle = ((uint64_t)(index + 1u) << 32) | ((uint64_t)slot->generation << 8) |
                              (uint64_t)table->type_tag_;
            }
            if (out_payload != NULL) *out_payload = lnv_ht_payload_(table, slot);
            return true;
        }
    }
    return false;
}
