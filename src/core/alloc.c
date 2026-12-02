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

static const LnvAllocator lnv_alloc_default_ = {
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

    lnv_tracking_lock_(t);
    if (t->fail_after_ == 0) {
        t->stats_.failed_count++;
        lnv_tracking_unlock_(t);
        return NULL;
    }
    lnv_tracking_unlock_(t);

    if (lnv_add_overflow_size(size, offset, &total)) {
        lnv_tracking_lock_(t);
        t->stats_.failed_count++;
        lnv_tracking_unlock_(t);
        return NULL;
    }
    block = (unsigned char *)t->parent->alloc(t->parent->user, total, block_align);

    lnv_tracking_lock_(t);
    if (block == NULL) {
        t->stats_.failed_count++;
        lnv_tracking_unlock_(t);
        return NULL;
    }
    if (t->fail_after_ > 0) t->fail_after_--;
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

    if (ptr == NULL) return;
    h = lnv_tracking_header_(ptr);
    if (h->magic != LNV_TRACKING_MAGIC) {
        LNV_PANIC(h->magic == LNV_TRACKING_DEAD ? "tracking allocator: double free"
                                                : "tracking allocator: pointer not owned by this allocator");
    }
    if (h->size != size || h->align != align) {
        LNV_PANIC("tracking allocator: free size/alignment does not match the allocation");
    }
    lnv_tracking_lock_(t);
    if (h->prev != NULL) h->prev->next = h->next; else t->head_ = h->next;
    if (h->next != NULL) h->next->prev = h->prev;
    t->stats_.live_bytes -= h->size;
    t->stats_.live_count--;
    lnv_tracking_unlock_(t);

    h->magic = LNV_TRACKING_DEAD;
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

uint64_t lnv_tracking_allocator_report(LnvTrackingAllocator *t, LnvLeakFn fn, void *user)
{
    uint64_t n = 0;
    const LnvTrackingHeader_ *h;
    lnv_tracking_lock_(t);
    for (h = t->head_; h != NULL; h = h->next) {
        if (fn != NULL) fn(user, (const unsigned char *)h + sizeof(LnvTrackingHeader_), h->size, h->sequence);
        n++;
    }
    lnv_tracking_unlock_(t);
    return n;
}
