/*
 * Lunivect Core - default and tracking allocators.
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/core/alloc.h"
#include "lunivect/core/thread.h"

#include <stdlib.h>
#include <string.h>

#if defined(LNV_PLATFORM_WINDOWS)
#  include <malloc.h>
#endif

/* Alignment that plain malloc guarantees on all supported 64-bit targets. */
#define LNV_ALLOC_MALLOC_ALIGN 16u

/* ---- Default allocator ----------------------------------------------------------- */

static void *lnv_alloc_default_alloc_(void *user, size_t size, size_t align)
{
    LNV_UNUSED(user);
    if (align <= LNV_ALLOC_MALLOC_ALIGN) return malloc(size);
#if defined(LNV_PLATFORM_WINDOWS)
    return _aligned_malloc(size, align);
#else
    {
        void *p = NULL;
        size_t a = align < sizeof(void *) ? sizeof(void *) : align;
        if (posix_memalign(&p, a, size) != 0) return NULL;
        return p;
    }
#endif
}

static void lnv_alloc_default_free_(void *user, void *ptr, size_t size, size_t align)
{
    LNV_UNUSED(user);
    LNV_UNUSED(size);
#if defined(LNV_PLATFORM_WINDOWS)
    if (align > LNV_ALLOC_MALLOC_ALIGN) { _aligned_free(ptr); return; }
#else
    LNV_UNUSED(align);
#endif
    free(ptr);
}

static void *lnv_alloc_default_realloc_(void *user, void *ptr, size_t old_size, size_t new_size, size_t align)
{
    LNV_UNUSED(user);
    if (align <= LNV_ALLOC_MALLOC_ALIGN) return realloc(ptr, new_size);
#if defined(LNV_PLATFORM_WINDOWS)
    LNV_UNUSED(old_size);
    return _aligned_realloc(ptr, new_size, align);
#else
    {
        void *p = lnv_alloc_default_alloc_(NULL, new_size, align);
        if (p == NULL) return NULL;
        memcpy(p, ptr, old_size < new_size ? old_size : new_size);
        free(ptr);
        return p;
    }
#endif
}

LNV_STATIC_ASSERT(LNV_ALLOCATOR_SIZE_1_0 <= sizeof(LnvAllocator),
                  "RFC-0021: frozen 1.0 baseline must never exceed current sizeof");
/* Pre-1.0 baseline check only: remove when appending 1.1+ fields; NEVER modify LNV_ALLOCATOR_SIZE_1_0. */
LNV_STATIC_ASSERT(LNV_ALLOCATOR_SIZE_1_0 == sizeof(LnvAllocator),
                  "RFC-0021 1.0 baseline: remove when appending 1.1+ fields; do not modify LNV_ALLOCATOR_SIZE_1_0");

static const LnvAllocator lnv_alloc_default_ = {
    (uint32_t)sizeof(LnvAllocator),
    lnv_alloc_default_alloc_, lnv_alloc_default_realloc_, lnv_alloc_default_free_, NULL
};

const LnvAllocator *lnv_default_allocator(void)
{
    return &lnv_alloc_default_;
}

/* ---- Tracking allocator -----------------------------------------------------------
 * Each block: [padding][header][user data]. The header sits immediately before the user
 * pointer; `offset` is the distance from the block start to the user pointer.
 */
#define LNV_TRACKING_MAGIC 0x4C4E5654u   /* 'LNVT' */
#define LNV_TRACKING_DEAD 0xDEADDEADu

struct LnvTrackingHeader_ {
    LnvTrackingHeader_ *prev;
    LnvTrackingHeader_ *next;
    uint64_t sequence;
    size_t size;
    size_t offset;
    size_t align;
    uint32_t magic;
    uint32_t reserved;
};

static size_t lnv_tracking_offset_(size_t align)
{
    size_t a = align > LNV_ALIGNOF(LnvTrackingHeader_) ? align : LNV_ALIGNOF(LnvTrackingHeader_);
    size_t off = 0;
    (void)lnv_align_up_size(sizeof(LnvTrackingHeader_), a, &off);
    return off;
}

static LnvTrackingHeader_ *lnv_tracking_header_(void *user_ptr)
{
    return (LnvTrackingHeader_ *)(void *)((unsigned char *)user_ptr - sizeof(LnvTrackingHeader_));
}

static void lnv_tracking_lock_(LnvTrackingAllocator *t) { lnv_mutex_lock((LnvMutex *)t->lock_); }
static void lnv_tracking_unlock_(LnvTrackingAllocator *t) { lnv_mutex_unlock((LnvMutex *)t->lock_); }

static void *lnv_tracking_alloc_(void *user, size_t size, size_t align)
{
    LnvTrackingAllocator *t = (LnvTrackingAllocator *)user;
    size_t offset = lnv_tracking_offset_(align);
    size_t block_align = align > LNV_ALIGNOF(LnvTrackingHeader_) ? align : LNV_ALIGNOF(LnvTrackingHeader_);
    size_t total;
    unsigned char *block;
    LnvTrackingHeader_ *h;
    bool reserved = false;

    /* Take one successful allocation from fail_after_ under the same lock as the check, so concurrent
     * callers cannot both pass a budget of one; give it back if the allocation fails after all. */
    lnv_tracking_lock_(t);
    if (t->fail_after_ == 0) {
        t->stats_.failed_count++;
        lnv_tracking_unlock_(t);
        return NULL;
    }
    if (t->fail_after_ > 0) {
        t->fail_after_--;
        reserved = true;
    }
    lnv_tracking_unlock_(t);

    block = NULL;
    if (!lnv_add_overflow_size(size, offset, &total)) {
        block = (unsigned char *)t->parent->alloc(t->parent->user, total, block_align);
    }

    lnv_tracking_lock_(t);
    if (block == NULL) {
        if (reserved && t->fail_after_ >= 0) t->fail_after_++;
        t->stats_.failed_count++;
        lnv_tracking_unlock_(t);
        return NULL;
    }
    h = lnv_tracking_header_(block + offset);
    h->sequence = t->next_seq_++;
    h->size = size;
    h->offset = offset;
    h->align = align;
    h->magic = LNV_TRACKING_MAGIC;
    h->reserved = 0;
    h->prev = NULL;
    h->next = t->head_;
    if (t->head_ != NULL) t->head_->prev = h;
    t->head_ = h;
    t->stats_.live_bytes += size;
    t->stats_.live_count++;
    t->stats_.total_count++;
    if (t->stats_.live_bytes > t->stats_.peak_bytes) t->stats_.peak_bytes = t->stats_.live_bytes;
    lnv_tracking_unlock_(t);
    return block + offset;
}

static void lnv_tracking_free_(void *user, void *ptr, size_t size, size_t align)
{
    LnvTrackingAllocator *t = (LnvTrackingAllocator *)user;
    LnvTrackingHeader_ *h;
    unsigned char *block;
    size_t total, block_align;

    const char *wrong = NULL;

    if (ptr == NULL) return;
    h = lnv_tracking_header_(ptr);
    /* The check and the mark belong together, so that of two threads that free the same block one is told. The message comes after
     * the lock: a panic handler may ask this allocator for its report. */
    lnv_tracking_lock_(t);
    if (h->magic == LNV_TRACKING_DEAD) wrong = "tracking allocator: double free";
    else if (h->magic != LNV_TRACKING_MAGIC) wrong = "tracking allocator: pointer not owned by this allocator";
    else if (h->size != size || h->align != align) wrong = "tracking allocator: free size/alignment does not match the allocation";
    if (wrong != NULL) {
        lnv_tracking_unlock_(t);
        LNV_PANIC(wrong);
    }
    h->magic = LNV_TRACKING_DEAD;
    if (h->prev != NULL) h->prev->next = h->next; else t->head_ = h->next;
    if (h->next != NULL) h->next->prev = h->prev;
    t->stats_.live_bytes -= h->size;
    t->stats_.live_count--;
    lnv_tracking_unlock_(t);

    block = (unsigned char *)ptr - h->offset;
    total = h->size + h->offset;
    block_align = h->align > LNV_ALIGNOF(LnvTrackingHeader_) ? h->align : LNV_ALIGNOF(LnvTrackingHeader_);
    t->parent->free(t->parent->user, block, total, block_align);
}

static void *lnv_tracking_realloc_(void *user, void *ptr, size_t old_size, size_t new_size, size_t align)
{
    void *p = lnv_tracking_alloc_(user, new_size, align);
    if (p == NULL) return NULL;
    memcpy(p, ptr, old_size < new_size ? old_size : new_size);
    lnv_tracking_free_(user, ptr, old_size, align);
    return p;
}

LnvResult lnv_tracking_allocator_init(LnvTrackingAllocator *t, const LnvAllocator *parent)
{
    LnvMutex *lock;
    LnvResult r;
    LNV_VERIFY_ARG(t != NULL);
    LNV_VERIFY_ARG(parent == NULL || (parent->size >= LNV_ALLOCATOR_SIZE_1_0
                                      && parent->alloc != NULL && parent->realloc != NULL && parent->free != NULL));
    memset(t, 0, sizeof(*t));
    t->parent = parent != NULL ? parent : lnv_default_allocator();
    lock = (LnvMutex *)lnv_alloc(t->parent, sizeof(LnvMutex), LNV_ALIGNOF(LnvMutex));
    if (lock == NULL) return LNV_ERR_OUT_OF_MEMORY;
    r = lnv_mutex_init(lock);
    if (r != LNV_OK) {
        lnv_free(t->parent, lock, sizeof(LnvMutex), LNV_ALIGNOF(LnvMutex));
        return r;
    }
    t->lock_ = lock;
    t->fail_after_ = -1;
    t->next_seq_ = 1;
    t->iface.size = (uint32_t)sizeof(LnvAllocator);
    t->iface.alloc = lnv_tracking_alloc_;
    t->iface.realloc = lnv_tracking_realloc_;
    t->iface.free = lnv_tracking_free_;
    t->iface.user = t;
    return LNV_OK;
}

void lnv_tracking_allocator_destroy(LnvTrackingAllocator *t)
{
    if (t == NULL || t->lock_ == NULL) return;
    lnv_mutex_destroy((LnvMutex *)t->lock_);
    lnv_free(t->parent, t->lock_, sizeof(LnvMutex), LNV_ALIGNOF(LnvMutex));
    t->lock_ = NULL;
}

void lnv_tracking_allocator_stats(LnvTrackingAllocator *t, LnvAllocStats *out_stats)
{
    lnv_tracking_lock_(t);
    *out_stats = t->stats_;
    lnv_tracking_unlock_(t);
}

void lnv_tracking_allocator_fail_after(LnvTrackingAllocator *t, int64_t count)
{
    lnv_tracking_lock_(t);
    t->fail_after_ = count < 0 ? -1 : count;
    lnv_tracking_unlock_(t);
}

/*
 * `fn` runs without the lock: it may allocate, free or read the stats through this allocator (a
 * log sink usually does). The live list is sorted by sequence, newest first, so each pass copies
 * the next blocks below the last sequence reported and keeps no pointer into the list.
 */
uint64_t lnv_tracking_allocator_report(LnvTrackingAllocator *t, LnvLeakFn fn, void *user)
{
    enum { CHUNK = 64 };
    struct { const void *ptr; size_t size; uint64_t sequence; } chunk[CHUNK];
    uint64_t n = 0, below = UINT64_MAX;
    const LnvTrackingHeader_ *h;
    size_t count, i;
    if (fn == NULL) {
        lnv_tracking_lock_(t);
        for (h = t->head_; h != NULL; h = h->next) n++;
        lnv_tracking_unlock_(t);
        return n;
    }
    do {
        count = 0;
        lnv_tracking_lock_(t);
        for (h = t->head_; h != NULL && count < CHUNK; h = h->next) {
            if (h->sequence >= below) continue;   /* reported already, or allocated since */
            chunk[count].ptr = (const unsigned char *)h + sizeof(LnvTrackingHeader_);
            chunk[count].size = h->size;
            chunk[count].sequence = h->sequence;
            count++;
        }
        lnv_tracking_unlock_(t);
        for (i = 0; i < count; ++i) fn(user, chunk[i].ptr, chunk[i].size, chunk[i].sequence);
        if (count > 0) below = chunk[count - 1u].sequence;
        n += count;
    } while (count == CHUNK);
    return n;
}
