/*
 * Lunivect Image - asynchronous image provider implementation (T5-OPUS-I, RFC-0034).
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/image_provider.h"

#include <math.h>
#include <string.h>

#define LNV_IMG_MAX_URI_BYTES_        1024u
#define LNV_IMG_MAX_SCHEME_BYTES_     32u
#define LNV_IMG_MAX_WORKERS_          8u
#define LNV_IMG_MAX_QUEUED_CAP_       4096u
#define LNV_IMG_DEFAULT_CACHE_BYTES_  (64u * 1024u * 1024u)
#define LNV_IMG_DEFAULT_DECODE_BYTES_ (128u * 1024u * 1024u)
#define LNV_IMG_DEFAULT_SOURCE_BYTES_ (16u * 1024u * 1024u)
#define LNV_IMG_DEFAULT_QUEUED_       512u
#define LNV_IMG_DEFAULT_TARGET_DIM_   2048u
#define LNV_IMG_PRIORITY_COUNT_       3u
#define LNV_IMG_HASH_BUCKETS_         256u

typedef struct LnvImgScheme_ {
    char name[LNV_IMG_MAX_SCHEME_BYTES_ + 1u];
    size_t name_len;
    LnvImageSchemeFetchFn fetch;
    void *user;
} LnvImgScheme_;

typedef struct LnvImgKey_ {
    char *uri;
    size_t uri_len;
    uint32_t target_w;
    uint32_t target_h;
    uint32_t fit_mode;
    LnvImageAlpha output_alpha;
    bool exact;
    uint64_t hash;
} LnvImgKey_;

typedef struct LnvImgEntry_ {
    LnvImgKey_ key;
    uint32_t width;
    uint32_t height;
    uint8_t *pixels;
    size_t byte_size;
    uint32_t refcount;
    bool in_lru;
    struct LnvImgEntry_ *lru_prev;
    struct LnvImgEntry_ *lru_next;
    struct LnvImgEntry_ *hash_next;
} LnvImgEntry_;

typedef struct LnvImgFailEntry_ {
    LnvImgKey_ key;
    LnvResult error;
    struct LnvImgFailEntry_ *prev;
    struct LnvImgFailEntry_ *next;
    struct LnvImgFailEntry_ *hash_next;
} LnvImgFailEntry_;

typedef struct LnvImgPin_ {
    LnvImageReqId req_id;
    LnvImgEntry_ *entry;
    struct LnvImgPin_ *hash_next;
} LnvImgPin_;

typedef struct LnvImgReadyNode_ {
    LnvImageReqId req_id;
    LnvImageStatus status;
    LnvResult error;
    LnvImgEntry_ *entry; /* pinned if status == READY */
    struct LnvImgReadyNode_ *next;
} LnvImgReadyNode_;

typedef struct LnvImgJob_ LnvImgJob_;

typedef struct LnvImgWaiter_ {
    LnvImageReqId req_id;
    LnvImagePriority priority;
    bool cancelled;
    bool emitted;
    LnvImgJob_ *job;
    struct LnvImgWaiter_ *next;
    struct LnvImgWaiter_ *id_hash_next;
} LnvImgWaiter_;

struct LnvImgJob_ {
    LnvImgKey_ key;
    LnvImageSchemeFetchFn fetch;
    void *fetch_user;
    LnvImagePriority priority;
    bool started;
    bool invalidated;
    LnvAtomicU32 cancel_flag;
    LnvImgWaiter_ *waiters;
    struct LnvImgJob_ *prev;
    struct LnvImgJob_ *next;
    struct LnvImgJob_ *key_hash_next;
};

typedef struct LnvImgPullSlot_ {
    LnvJob job;
    LnvImageProvider *provider;
    bool in_use;
} LnvImgPullSlot_;

struct LnvImageProvider {
    LnvContext *ctx;
    const LnvAllocator *alloc;
    const LnvJobExecutor *exec;
    LnvJobPool *owned_pool;
    bool needs_lazy_pool;
    LnvJobGroup job_group;
    bool group_inited;
    uint32_t worker_count;
    uint32_t concurrency;
    LnvImageReadyNotifyFn on_ready;
    void *on_ready_user;
    size_t cache_budget_bytes;
    size_t max_decode_bytes;
    size_t max_source_bytes;
    uint32_t max_queued_requests;
    uint32_t max_target_dim;
    LnvImageAlpha output_alpha;
    LnvImageLimits decode_limits;

    LnvMutex mu;
    bool mu_inited;
    LnvCondVar decode_cv;
    bool cv_inited;

    bool stopping;
    uint32_t submitting_count;
    uint32_t active_pull_jobs;
    uint32_t active_workers;
    size_t active_decode_bytes;
    LnvImageReqId next_id;

    LnvImgScheme_ schemes[LNV_IMAGE_PROVIDER_MAX_SCHEMES];
    uint32_t scheme_count;

    LnvImgPullSlot_ *pull_slots;

    /* Pending priority queues (HEAD = newest LIFO pop, TAIL = oldest eviction). */
    LnvImgJob_ *q_head[LNV_IMG_PRIORITY_COUNT_];
    LnvImgJob_ *q_tail[LNV_IMG_PRIORITY_COUNT_];
    uint32_t queued_count;

    LnvImgJob_ *inflight_head;
    uint32_t inflight_count;
    LnvImgJob_ *job_buckets[LNV_IMG_HASH_BUCKETS_];
    LnvImgWaiter_ *waiter_buckets[LNV_IMG_HASH_BUCKETS_];

    LnvImgEntry_ *lru_head;
    LnvImgEntry_ *lru_tail;
    LnvImgEntry_ *lru_buckets[LNV_IMG_HASH_BUCKETS_];
    size_t lru_bytes;
    size_t pinned_bytes;

    LnvImgFailEntry_ *fail_head;
    LnvImgFailEntry_ *fail_tail;
    LnvImgFailEntry_ *fail_buckets[LNV_IMG_HASH_BUCKETS_];
    uint32_t fail_count;

    LnvImgPin_ *pin_buckets[LNV_IMG_HASH_BUCKETS_];

    LnvImgReadyNode_ *ready_head;
    LnvImgReadyNode_ *ready_tail;
    uint32_t ready_count;

    /* Stats */
    uint64_t cache_hits;
    uint64_t cache_misses;
    uint64_t failed_cache_hits;
    uint64_t inflight_dedups;
    uint64_t completed_count;
    uint64_t failed_count;
    uint64_t cancelled_count;
    uint64_t evicted_count;
    uint64_t total_decode_ns;
};

/* ---- Helpers: hashing, validation, bucketing ------------------------------------------------ */

static uint64_t lnv_img_hash_mix_(uint64_t h, uint64_t v)
{
    uint32_t i;
    for (i = 0u; i < 8u; ++i) {
        h ^= (v >> (i * 8u)) & 0xFFu;
        h *= 1099511628211ull;
    }
    return h;
}

static uint64_t lnv_img_compute_hash_(const char *uri, size_t uri_len,
                                      uint32_t tw, uint32_t th,
                                      uint32_t fit_mode, LnvImageAlpha alpha, bool exact)
{
    uint64_t h = 14695981039346656037ull;
    size_t i;
    for (i = 0u; i < uri_len; ++i) {
        h ^= (uint64_t)(unsigned char)uri[i];
        h *= 1099511628211ull;
    }
    h = lnv_img_hash_mix_(h, (uint64_t)tw);
    h = lnv_img_hash_mix_(h, (uint64_t)th);
    h = lnv_img_hash_mix_(h, (uint64_t)fit_mode);
    h = lnv_img_hash_mix_(h, (uint64_t)alpha);
    h = lnv_img_hash_mix_(h, exact ? 1ull : 0ull);
    return h;
}

static bool lnv_img_key_eq_(const LnvImgKey_ *a, const LnvImgKey_ *b)
{
    return a->hash == b->hash &&
           a->uri_len == b->uri_len &&
           a->target_w == b->target_w &&
           a->target_h == b->target_h &&
           a->fit_mode == b->fit_mode &&
           a->output_alpha == b->output_alpha &&
           a->exact == b->exact &&
           memcmp(a->uri, b->uri, a->uri_len) == 0;
}

static bool lnv_img_key_copy_(const LnvAllocator *alloc, LnvImgKey_ *dst, const LnvImgKey_ *src)
{
    char *u = (char *)lnv_alloc(alloc, src->uri_len + 1u, 1u);
    if (u == NULL) return false;
    memcpy(u, src->uri, src->uri_len);
    u[src->uri_len] = '\0';
    *dst = *src;
    dst->uri = u;
    return true;
}

static void lnv_img_key_free_(const LnvAllocator *alloc, LnvImgKey_ *k)
{
    if (k->uri != NULL) {
        lnv_free(alloc, k->uri, k->uri_len + 1u, 1u);
        k->uri = NULL;
        k->uri_len = 0u;
    }
}

static bool lnv_img_valid_scheme_(const char *s, size_t len)
{
    size_t i;
    unsigned char c;
    if (s == NULL || len == 0u || len > LNV_IMG_MAX_SCHEME_BYTES_) return false;
    c = (unsigned char)s[0];
    if (!(c >= 'a' && c <= 'z')) return false;
    for (i = 1u; i < len; ++i) {
        c = (unsigned char)s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
              c == '+' || c == '-' || c == '.')) {
            return false;
        }
    }
    return true;
}

static bool lnv_img_valid_uri_(const char *uri, size_t *out_len, size_t *out_scheme_len)
{
    size_t len = 0u, i;
    const char *colon = NULL;
    if (uri == NULL) return false;
    while (len <= LNV_IMG_MAX_URI_BYTES_ && uri[len] != '\0') {
        unsigned char c = (unsigned char)uri[len];
        if (c < 0x20u || c == 0x7Fu) return false;
        if (colon == NULL && c == ':') colon = uri + len;
        len++;
    }
    if (len == 0u || len > LNV_IMG_MAX_URI_BYTES_) return false;
    if (!lnv_utf8_validate(uri, len, NULL)) return false;
    if (colon == NULL) return false;
    i = (size_t)(colon - uri);
    if (!lnv_img_valid_scheme_(uri, i)) return false;
    *out_len = len;
    *out_scheme_len = i;
    return true;
}

static uint32_t lnv_img_bucket_dim_(uint32_t dim, uint32_t max_dim, bool exact)
{
    uint32_t step, b;
    if (dim == 0u) return 0u;
    if (dim >= max_dim) return max_dim;
    if (exact) return dim;
    if (dim <= 64u) step = 8u;
    else if (dim <= 256u) step = 32u;
    else step = 64u;
    b = ((dim + step - 1u) / step) * step;
    if (b > max_dim) b = max_dim;
    return b;
}

static uint32_t lnv_img_default_workers_(void)
{
    uint32_t def = lnv_job_pool_default_thread_count();
    if (def < 1u) def = 1u;
    if (def > 4u) def = 4u;
    return def;
}

/* Only deterministically repeatable fetch/decode errors enter the failure cache. */
static bool lnv_img_is_cacheable_error_(LnvResult r)
{
    return r == LNV_ERR_NOT_FOUND ||
           r == LNV_ERR_ACCESS_DENIED ||
           r == LNV_ERR_INVALID_DATA ||
           r == LNV_ERR_UNSUPPORTED ||
           r == LNV_ERR_LIMIT_EXCEEDED;
}

static LnvImageReqId lnv_img_alloc_id_locked_(LnvImageProvider *p)
{
    LnvImageReqId id = p->next_id++;
    if (p->next_id == 0u) p->next_id = 1u;
    if (id == 0u) {
        id = p->next_id++;
        if (p->next_id == 0u) p->next_id = 1u;
    }
    return id;
}

static size_t lnv_img_bucket_u64_(uint64_t h) { return (size_t)(h & (LNV_IMG_HASH_BUCKETS_ - 1u)); }
static size_t lnv_img_bucket_id_(LnvImageReqId id) { return (size_t)(((uint32_t)id * 2654435761u) & (LNV_IMG_HASH_BUCKETS_ - 1u)); }

/* ---- Queue, waiter, LRU, failure cache, pin helpers (caller holds p->mu) -------------------- */

static void lnv_img_q_push_head_locked_(LnvImageProvider *p, LnvImgJob_ *j)
{
    uint32_t pr = (uint32_t)j->priority;
    j->prev = NULL;
    j->next = p->q_head[pr];
    if (p->q_head[pr] != NULL) p->q_head[pr]->prev = j;
    else p->q_tail[pr] = j;
    p->q_head[pr] = j;
    p->queued_count++;
}

static void lnv_img_q_remove_locked_(LnvImageProvider *p, LnvImgJob_ *j)
{
    uint32_t pr = (uint32_t)j->priority;
    if (j->prev != NULL) j->prev->next = j->next;
    else p->q_head[pr] = j->next;
    if (j->next != NULL) j->next->prev = j->prev;
    else p->q_tail[pr] = j->prev;
    j->prev = NULL;
    j->next = NULL;
    p->queued_count--;
}

static void lnv_img_job_hash_add_locked_(LnvImageProvider *p, LnvImgJob_ *j)
{
    size_t b = lnv_img_bucket_u64_(j->key.hash);
    j->key_hash_next = p->job_buckets[b];
    p->job_buckets[b] = j;
}

static void lnv_img_job_hash_remove_locked_(LnvImageProvider *p, LnvImgJob_ *j)
{
    size_t b = lnv_img_bucket_u64_(j->key.hash);
    LnvImgJob_ **cur = &p->job_buckets[b];
    while (*cur != NULL) {
        if (*cur == j) {
            *cur = j->key_hash_next;
            j->key_hash_next = NULL;
            return;
        }
        cur = &(*cur)->key_hash_next;
    }
}

static LnvImgJob_ *lnv_img_job_find_locked_(const LnvImageProvider *p, const LnvImgKey_ *k)
{
    LnvImgJob_ *j = p->job_buckets[lnv_img_bucket_u64_(k->hash)];
    while (j != NULL) {
        if (!j->invalidated && lnv_img_key_eq_(&j->key, k)) return j;
        j = j->key_hash_next;
    }
    return NULL;
}

static void lnv_img_waiter_hash_add_locked_(LnvImageProvider *p, LnvImgWaiter_ *w)
{
    size_t b = lnv_img_bucket_id_(w->req_id);
    w->id_hash_next = p->waiter_buckets[b];
    p->waiter_buckets[b] = w;
}

static void lnv_img_waiter_hash_remove_locked_(LnvImageProvider *p, LnvImgWaiter_ *w)
{
    size_t b = lnv_img_bucket_id_(w->req_id);
    LnvImgWaiter_ **cur = &p->waiter_buckets[b];
    while (*cur != NULL) {
        if (*cur == w) {
            *cur = w->id_hash_next;
            w->id_hash_next = NULL;
            return;
        }
        cur = &(*cur)->id_hash_next;
    }
}

static LnvImgWaiter_ *lnv_img_waiter_find_locked_(const LnvImageProvider *p, LnvImageReqId id)
{
    LnvImgWaiter_ *w = p->waiter_buckets[lnv_img_bucket_id_(id)];
    while (w != NULL) {
        if (w->req_id == id) return w;
        w = w->id_hash_next;
    }
    return NULL;
}

static void lnv_img_lru_link_head_locked_(LnvImageProvider *p, LnvImgEntry_ *e)
{
    e->lru_prev = NULL;
    e->lru_next = p->lru_head;
    if (p->lru_head != NULL) p->lru_head->lru_prev = e;
    else p->lru_tail = e;
    p->lru_head = e;
}

static void lnv_img_lru_unlink_locked_(LnvImageProvider *p, LnvImgEntry_ *e)
{
    if (e->lru_prev != NULL) e->lru_prev->lru_next = e->lru_next;
    else p->lru_head = e->lru_next;
    if (e->lru_next != NULL) e->lru_next->lru_prev = e->lru_prev;
    else p->lru_tail = e->lru_prev;
    e->lru_prev = NULL;
    e->lru_next = NULL;
}

static void lnv_img_lru_hash_add_locked_(LnvImageProvider *p, LnvImgEntry_ *e)
{
    size_t b = lnv_img_bucket_u64_(e->key.hash);
    e->hash_next = p->lru_buckets[b];
    p->lru_buckets[b] = e;
}

static void lnv_img_lru_hash_remove_locked_(LnvImageProvider *p, LnvImgEntry_ *e)
{
    size_t b = lnv_img_bucket_u64_(e->key.hash);
    LnvImgEntry_ **cur = &p->lru_buckets[b];
    while (*cur != NULL) {
        if (*cur == e) {
            *cur = e->hash_next;
            e->hash_next = NULL;
            return;
        }
        cur = &(*cur)->hash_next;
    }
}

static LnvImgEntry_ *lnv_img_lru_find_locked_(const LnvImageProvider *p, const LnvImgKey_ *k)
{
    LnvImgEntry_ *e = p->lru_buckets[lnv_img_bucket_u64_(k->hash)];
    while (e != NULL) {
        if (lnv_img_key_eq_(&e->key, k)) return e;
        e = e->hash_next;
    }
    return NULL;
}

static void lnv_img_entry_free_(const LnvAllocator *alloc, LnvImgEntry_ *e)
{
    if (e->pixels != NULL) lnv_free(alloc, e->pixels, e->byte_size, 16u);
    lnv_img_key_free_(alloc, &e->key);
    lnv_free(alloc, e, sizeof(*e), LNV_ALIGNOF(LnvImgEntry_));
}

static void lnv_img_evict_lru_locked_(LnvImageProvider *p)
{
    LnvImgEntry_ *e = p->lru_tail;
    while (e != NULL && (p->pinned_bytes >= p->cache_budget_bytes ||
                         p->lru_bytes > p->cache_budget_bytes - p->pinned_bytes)) {
        LnvImgEntry_ *prev = e->lru_prev;
        if (e->refcount == 0u) {
            lnv_img_lru_unlink_locked_(p, e);
            lnv_img_lru_hash_remove_locked_(p, e);
            e->in_lru = false;
            p->lru_bytes -= e->byte_size;
            p->evicted_count++;
            lnv_img_entry_free_(p->alloc, e);
        }
        e = prev;
    }
}

static void lnv_img_entry_detach_or_drop_locked_(LnvImageProvider *p, LnvImgEntry_ *e)
{
    if (e->in_lru) {
        lnv_img_lru_unlink_locked_(p, e);
        lnv_img_lru_hash_remove_locked_(p, e);
        e->in_lru = false;
        if (e->refcount == 0u) {
            p->lru_bytes -= e->byte_size;
            lnv_img_entry_free_(p->alloc, e);
        }
        /* If refcount > 0, bytes remain in pinned_bytes until last release frees it. */
    }
}

static void lnv_img_fail_unlink_locked_(LnvImageProvider *p, LnvImgFailEntry_ *f)
{
    size_t b = lnv_img_bucket_u64_(f->key.hash);
    LnvImgFailEntry_ **cur = &p->fail_buckets[b];
    if (f->prev != NULL) f->prev->next = f->next;
    else p->fail_head = f->next;
    if (f->next != NULL) f->next->prev = f->prev;
    else p->fail_tail = f->prev;
    while (*cur != NULL) {
        if (*cur == f) {
            *cur = f->hash_next;
            break;
        }
        cur = &(*cur)->hash_next;
    }
    p->fail_count--;
}

static LnvImgFailEntry_ *lnv_img_fail_find_locked_(const LnvImageProvider *p, const LnvImgKey_ *k)
{
    LnvImgFailEntry_ *f = p->fail_buckets[lnv_img_bucket_u64_(k->hash)];
    while (f != NULL) {
        if (lnv_img_key_eq_(&f->key, k)) return f;
        f = f->hash_next;
    }
    return NULL;
}

static void lnv_img_fail_put_locked_(LnvImageProvider *p, const LnvImgKey_ *k, LnvResult err)
{
    LnvImgFailEntry_ *existing = lnv_img_fail_find_locked_(p, k);
    LnvImgFailEntry_ *f;
    size_t b;
    if (existing != NULL) {
        existing->error = err;
        if (existing != p->fail_head) {
            lnv_img_fail_unlink_locked_(p, existing);
            existing->prev = NULL;
            existing->next = p->fail_head;
            if (p->fail_head != NULL) p->fail_head->prev = existing;
            else p->fail_tail = existing;
            p->fail_head = existing;
            b = lnv_img_bucket_u64_(existing->key.hash);
            existing->hash_next = p->fail_buckets[b];
            p->fail_buckets[b] = existing;
            p->fail_count++;
        }
        return;
    }
    while (p->fail_count >= LNV_IMAGE_PROVIDER_MAX_FAILED_ENTRIES && p->fail_tail != NULL) {
        LnvImgFailEntry_ *old = p->fail_tail;
        lnv_img_fail_unlink_locked_(p, old);
        lnv_img_key_free_(p->alloc, &old->key);
        lnv_free(p->alloc, old, sizeof(*old), LNV_ALIGNOF(LnvImgFailEntry_));
    }
    f = (LnvImgFailEntry_ *)lnv_alloc(p->alloc, sizeof(*f), LNV_ALIGNOF(LnvImgFailEntry_));
    if (f == NULL) return;
    memset(f, 0, sizeof(*f));
    if (!lnv_img_key_copy_(p->alloc, &f->key, k)) {
        lnv_free(p->alloc, f, sizeof(*f), LNV_ALIGNOF(LnvImgFailEntry_));
        return;
    }
    f->error = err;
    f->next = p->fail_head;
    if (p->fail_head != NULL) p->fail_head->prev = f;
    else p->fail_tail = f;
    p->fail_head = f;
    b = lnv_img_bucket_u64_(f->key.hash);
    f->hash_next = p->fail_buckets[b];
    p->fail_buckets[b] = f;
    p->fail_count++;
}

static bool lnv_img_pin_add_locked_(LnvImageProvider *p, LnvImageReqId req_id, LnvImgEntry_ *e)
{
    LnvImgPin_ *pin = (LnvImgPin_ *)lnv_alloc(p->alloc, sizeof(*pin), LNV_ALIGNOF(LnvImgPin_));
    size_t b;
    if (pin == NULL) return false;
    pin->req_id = req_id;
    pin->entry = e;
    b = lnv_img_bucket_id_(req_id);
    pin->hash_next = p->pin_buckets[b];
    p->pin_buckets[b] = pin;
    return true;
}

static void lnv_img_entry_dec_ref_locked_(LnvImageProvider *p, LnvImgEntry_ *e)
{
    if (e->refcount == 0u) return;
    e->refcount--;
    if (e->refcount == 0u) {
        p->pinned_bytes -= e->byte_size;
        if (e->in_lru) {
            p->lru_bytes += e->byte_size;
            lnv_img_evict_lru_locked_(p);
        } else {
            lnv_img_entry_free_(p->alloc, e);
        }
    }
}

static bool lnv_img_ready_push_locked_(LnvImageProvider *p, LnvImageReqId req_id,
                                       LnvImageStatus status, LnvResult error,
                                       LnvImgEntry_ *entry)
{
    LnvImgReadyNode_ *n = (LnvImgReadyNode_ *)lnv_alloc(p->alloc, sizeof(*n), LNV_ALIGNOF(LnvImgReadyNode_));
    if (n == NULL) return false;
    n->req_id = req_id;
    n->status = status;
    n->error = error;
    n->entry = entry;
    n->next = NULL;
    if (p->ready_tail != NULL) p->ready_tail->next = n;
    else p->ready_head = n;
    p->ready_tail = n;
    p->ready_count++;
    return true;
}

static void lnv_img_job_free_(const LnvAllocator *alloc, LnvImgJob_ *j)
{
    LnvImgWaiter_ *w = j->waiters;
    while (w != NULL) {
        LnvImgWaiter_ *nx = w->next;
        lnv_free(alloc, w, sizeof(*w), LNV_ALIGNOF(LnvImgWaiter_));
        w = nx;
    }
    lnv_img_key_free_(alloc, &j->key);
    lnv_free(alloc, j, sizeof(*j), LNV_ALIGNOF(LnvImgJob_));
}

/* ---- Premultiplied sRGB box + bilinear resampler ------------------------------------------- */

static uint8_t lnv_img_clamp_u8_(float v)
{
    int i = (int)(v + 0.5f);
    if (i < 0) return 0u;
    if (i > 255) return 255u;
    return (uint8_t)i;
}

static void lnv_img_unpremultiply_(uint8_t *px, size_t count)
{
    size_t i;
    for (i = 0u; i < count; ++i) {
        uint8_t *p = px + i * 4u;
        uint32_t a = p[3];
        if (a == 0u) {
            p[0] = p[1] = p[2] = 0u;
        } else if (a < 255u) {
            uint32_t r = (p[0] * 255u + a / 2u) / a;
            uint32_t g = (p[1] * 255u + a / 2u) / a;
            uint32_t b = (p[2] * 255u + a / 2u) / a;
            p[0] = (uint8_t)(r > 255u ? 255u : r);
            p[1] = (uint8_t)(g > 255u ? 255u : g);
            p[2] = (uint8_t)(b > 255u ? 255u : b);
        }
    }
}

static void lnv_img_compute_dims_(uint32_t src_w, uint32_t src_h,
                                  uint32_t req_w, uint32_t req_h,
                                  uint32_t fit_mode, uint32_t max_dim,
                                  uint32_t *out_w, uint32_t *out_h,
                                  double *out_crop_x, double *out_crop_y,
                                  double *out_crop_w, double *out_crop_h)
{
    uint32_t dw = src_w, dh = src_h;
    double cx = 0.0, cy = 0.0, cw = (double)src_w, ch = (double)src_h;
    if (req_w == 0u && req_h == 0u) {
        dw = src_w > max_dim ? max_dim : src_w;
        dh = src_h > max_dim ? max_dim : src_h;
    } else if (req_w > 0u && req_h == 0u) {
        dw = req_w;
        dh = (uint32_t)((double)src_h * ((double)req_w / (double)src_w) + 0.5);
        if (dh == 0u) dh = 1u;
        if (dh > max_dim) dh = max_dim;
    } else if (req_w == 0u && req_h > 0u) {
        dh = req_h;
        dw = (uint32_t)((double)src_w * ((double)req_h / (double)src_h) + 0.5);
        if (dw == 0u) dw = 1u;
        if (dw > max_dim) dw = max_dim;
    } else if (fit_mode == 1u) {
        /* Cover: output fills (req_w, req_h) with aspect-preserving center crop. */
        double sx = (double)req_w / (double)src_w;
        double sy = (double)req_h / (double)src_h;
        double sc = sx > sy ? sx : sy;
        dw = req_w;
        dh = req_h;
        cw = (double)req_w / sc;
        ch = (double)req_h / sc;
        if (cw > (double)src_w) cw = (double)src_w;
        if (ch > (double)src_h) ch = (double)src_h;
        cx = ((double)src_w - cw) * 0.5;
        cy = ((double)src_h - ch) * 0.5;
    } else {
        /* Contain: fit inside (req_w, req_h) preserving aspect ratio. */
        double sx = (double)req_w / (double)src_w;
        double sy = (double)req_h / (double)src_h;
        double sc = sx < sy ? sx : sy;
        dw = (uint32_t)((double)src_w * sc + 0.5);
        dh = (uint32_t)((double)src_h * sc + 0.5);
        if (dw == 0u) dw = 1u;
        if (dh == 0u) dh = 1u;
        if (dw > req_w) dw = req_w;
        if (dh > req_h) dh = req_h;
    }
    *out_w = dw;
    *out_h = dh;
    *out_crop_x = cx;
    *out_crop_y = cy;
    *out_crop_w = cw;
    *out_crop_h = ch;
}

static LnvResult lnv_img_scale_premult_(const LnvAllocator *alloc,
                                        uint8_t *src_px, uint32_t src_w, uint32_t src_h,
                                        size_t src_bytes,
                                        uint32_t req_w, uint32_t req_h,
                                        uint32_t fit_mode, uint32_t max_dim,
                                        LnvImageAlpha out_alpha,
                                        uint8_t **out_px, uint32_t *out_w, uint32_t *out_h,
                                        size_t *out_bytes, bool *out_took_src)
{
    uint32_t dw = 0u, dh = 0u;
    double cx = 0.0, cy = 0.0, cw = 0.0, ch = 0.0;
    uint8_t *cur = src_px;
    uint32_t cur_w = src_w, cur_h = src_h;
    size_t cur_bytes = src_bytes;
    bool cur_is_src = true;
    size_t dst_px_count = 0u, dst_bytes = 0u;
    uint8_t *dst = NULL;
    uint32_t y, x;

    *out_px = NULL;
    *out_w = 0u;
    *out_h = 0u;
    *out_bytes = 0u;
    *out_took_src = false;

    lnv_img_compute_dims_(src_w, src_h, req_w, req_h, fit_mode, max_dim,
                          &dw, &dh, &cx, &cy, &cw, &ch);

    /* Fast path: exact dimensions and no crop. */
    if (dw == src_w && dh == src_h && cx == 0.0 && cy == 0.0 &&
        cw == (double)src_w && ch == (double)src_h) {
        *out_px = src_px;
        *out_w = src_w;
        *out_h = src_h;
        *out_bytes = src_bytes;
        *out_took_src = true;
        return LNV_OK;
    }

    /* Repeated integer 2x box prefilter while source crop region is >= 2x target size. */
    while (cw >= (double)dw * 2.0 && ch >= (double)dh * 2.0 && cur_w >= 2u && cur_h >= 2u) {
        uint32_t nw = cur_w / 2u;
        uint32_t nh = cur_h / 2u;
        size_t npx = 0u, nbytes = 0u;
        uint8_t *nbuf;
        if (lnv_mul_overflow_size((size_t)nw, (size_t)nh, &npx) ||
            lnv_mul_overflow_size(npx, 4u, &nbytes)) {
            if (!cur_is_src) lnv_free(alloc, cur, cur_bytes, 16u);
            return LNV_ERR_OVERFLOW;
        }
        nbuf = (uint8_t *)lnv_alloc(alloc, nbytes, 16u);
        if (nbuf == NULL) {
            if (!cur_is_src) lnv_free(alloc, cur, cur_bytes, 16u);
            return LNV_ERR_OUT_OF_MEMORY;
        }
        for (y = 0u; y < nh; ++y) {
            const uint8_t *r0 = cur + ((size_t)y * 2u) * (size_t)cur_w * 4u;
            const uint8_t *r1 = r0 + (size_t)cur_w * 4u;
            uint8_t *dr = nbuf + (size_t)y * (size_t)nw * 4u;
            for (x = 0u; x < nw; ++x) {
                const uint8_t *p00 = r0 + (size_t)x * 8u;
                const uint8_t *p10 = p00 + 4u;
                const uint8_t *p01 = r1 + (size_t)x * 8u;
                const uint8_t *p11 = p01 + 4u;
                dr[(size_t)x * 4u + 0u] = (uint8_t)((p00[0] + p10[0] + p01[0] + p11[0] + 2u) / 4u);
                dr[(size_t)x * 4u + 1u] = (uint8_t)((p00[1] + p10[1] + p01[1] + p11[1] + 2u) / 4u);
                dr[(size_t)x * 4u + 2u] = (uint8_t)((p00[2] + p10[2] + p01[2] + p11[2] + 2u) / 4u);
                dr[(size_t)x * 4u + 3u] = (uint8_t)((p00[3] + p10[3] + p01[3] + p11[3] + 2u) / 4u);
            }
        }
        if (!cur_is_src) lnv_free(alloc, cur, cur_bytes, 16u);
        cur = nbuf;
        cur_w = nw;
        cur_h = nh;
        cur_bytes = nbytes;
        cur_is_src = false;
        cx *= 0.5;
        cy *= 0.5;
        cw *= 0.5;
        ch *= 0.5;
    }

    if (lnv_mul_overflow_size((size_t)dw, (size_t)dh, &dst_px_count) ||
        lnv_mul_overflow_size(dst_px_count, 4u, &dst_bytes)) {
        if (!cur_is_src) lnv_free(alloc, cur, cur_bytes, 16u);
        return LNV_ERR_OVERFLOW;
    }
    dst = (uint8_t *)lnv_alloc(alloc, dst_bytes, 16u);
    if (dst == NULL) {
        if (!cur_is_src) lnv_free(alloc, cur, cur_bytes, 16u);
        return LNV_ERR_OUT_OF_MEMORY;
    }

    for (y = 0u; y < dh; ++y) {
        double sy = cy + (((double)y + 0.5) * ch / (double)dh) - 0.5;
        int iy0, iy1;
        float fy;
        if (sy < 0.0) sy = 0.0;
        if (sy > (double)(cur_h - 1u)) sy = (double)(cur_h - 1u);
        iy0 = (int)floor(sy);
        iy1 = iy0 + 1 < (int)cur_h ? iy0 + 1 : iy0;
        fy = (float)(sy - (double)iy0);
        for (x = 0u; x < dw; ++x) {
            double sx = cx + (((double)x + 0.5) * cw / (double)dw) - 0.5;
            int ix0, ix1;
            float fx;
            const uint8_t *p00, *p10, *p01, *p11;
            uint32_t c;
            uint8_t *outp = dst + ((size_t)y * (size_t)dw + (size_t)x) * 4u;
            if (sx < 0.0) sx = 0.0;
            if (sx > (double)(cur_w - 1u)) sx = (double)(cur_w - 1u);
            ix0 = (int)floor(sx);
            ix1 = ix0 + 1 < (int)cur_w ? ix0 + 1 : ix0;
            fx = (float)(sx - (double)ix0);
            p00 = cur + ((size_t)iy0 * (size_t)cur_w + (size_t)ix0) * 4u;
            p10 = cur + ((size_t)iy0 * (size_t)cur_w + (size_t)ix1) * 4u;
            p01 = cur + ((size_t)iy1 * (size_t)cur_w + (size_t)ix0) * 4u;
            p11 = cur + ((size_t)iy1 * (size_t)cur_w + (size_t)ix1) * 4u;
            for (c = 0u; c < 4u; ++c) {
                float v0 = (float)p00[c] + ((float)p10[c] - (float)p00[c]) * fx;
                float v1 = (float)p01[c] + ((float)p11[c] - (float)p01[c]) * fx;
                outp[c] = lnv_img_clamp_u8_(v0 + (v1 - v0) * fy);
            }
        }
    }
    if (!cur_is_src) lnv_free(alloc, cur, cur_bytes, 16u);
    if (out_alpha == LNV_IMAGE_ALPHA_STRAIGHT) {
        lnv_img_unpremultiply_(dst, dst_px_count);
    }
    *out_px = dst;
    *out_w = dw;
    *out_h = dh;
    *out_bytes = dst_bytes;
    return LNV_OK;
}

/* ---- Scheduling & worker execution ---------------------------------------------------------- */

static uint32_t lnv_img_reserve_pull_jobs_locked_(LnvImageProvider *p, LnvJob **out_jobs, uint32_t max_out)
{
    uint32_t n = 0u, i;
    if (p->stopping) return 0u;
    while (p->active_pull_jobs < p->concurrency &&
           p->active_pull_jobs < p->queued_count &&
           n < max_out) {
        LnvImgPullSlot_ *slot = NULL;
        for (i = 0u; i < p->concurrency; ++i) {
            if (!p->pull_slots[i].in_use) {
                slot = &p->pull_slots[i];
                break;
            }
        }
        if (slot == NULL) break;
        slot->in_use = true;
        p->active_pull_jobs++;
        p->submitting_count++;
        out_jobs[n++] = &slot->job;
    }
    return n;
}

static LnvImgJob_ *lnv_img_pop_best_pending_locked_(LnvImageProvider *p)
{
    int pr;
    for (pr = (int)LNV_IMAGE_PRIORITY_HIGH; pr >= 0; --pr) {
        LnvImgJob_ *j = p->q_head[pr];
        if (j != NULL) {
            lnv_img_q_remove_locked_(p, j);
            j->started = true;
            j->prev = NULL;
            j->next = p->inflight_head;
            if (p->inflight_head != NULL) p->inflight_head->prev = j;
            p->inflight_head = j;
            p->inflight_count++;
            return j;
        }
    }
    return NULL;
}

static void lnv_img_unlink_inflight_locked_(LnvImageProvider *p, LnvImgJob_ *j)
{
    if (j->prev != NULL) j->prev->next = j->next;
    else p->inflight_head = j->next;
    if (j->next != NULL) j->next->prev = j->prev;
    j->prev = NULL;
    j->next = NULL;
    p->inflight_count--;
}

static void lnv_img_submit_reserved_(LnvImageProvider *p, LnvJob **jobs, uint32_t count)
{
    uint32_t i;
    for (i = 0u; i < count; ++i) {
        LnvResult sr = lnv_job_submit(p->exec, &p->job_group, jobs[i], 1u);
        lnv_mutex_lock(&p->mu);
        p->submitting_count--;
        if (sr != LNV_OK) {
            LnvImgPullSlot_ *slot = (LnvImgPullSlot_ *)jobs[i]->user;
            slot->in_use = false;
            p->active_pull_jobs--;
        }
        if (p->submitting_count == 0u) lnv_cond_broadcast(&p->decode_cv);
        lnv_mutex_unlock(&p->mu);
    }
}

static void lnv_img_pull_job_fn_(void *user)
{
    LnvImgPullSlot_ *slot = (LnvImgPullSlot_ *)user;
    LnvImageProvider *p = slot->provider;
    LnvImgJob_ *j = NULL;
    uint8_t *enc_bytes = NULL;
    size_t enc_size = 0u;
    LnvImageInfo info;
    size_t est_px = 0u, est_bytes = 0u;
    bool reserved_decode = false;
    LnvImage decoded;
    uint8_t *out_px = NULL;
    uint32_t out_w = 0u, out_h = 0u;
    size_t out_bytes = 0u;
    bool took_src = false;
    LnvResult err = LNV_OK;
    int64_t t0 = 0, t_dec_ns = 0;
    bool notify = false;
    LnvJob *resubmit[1];
    uint32_t n_resub = 0u;

    memset(&info, 0, sizeof(info));
    memset(&decoded, 0, sizeof(decoded));

    lnv_mutex_lock(&p->mu);
    if (!p->stopping) {
        j = lnv_img_pop_best_pending_locked_(p);
    }
    if (j == NULL) {
        slot->in_use = false;
        p->active_pull_jobs--;
        lnv_mutex_unlock(&p->mu);
        return;
    }
    p->active_workers++;
    lnv_mutex_unlock(&p->mu);

    /* 1. Fetch encoded bytes outside mutex. */
    if (lnv_atomic_load_u32(&j->cancel_flag, LNV_ORDER_ACQUIRE) != 0u) {
        err = LNV_ERR_CANCELLED;
    } else {
        err = j->fetch(j->fetch_user, j->key.uri, &j->cancel_flag,
                       p->max_source_bytes, p->alloc, &enc_bytes, &enc_size);
        if (err == LNV_OK) {
            if (enc_bytes == NULL && enc_size > 0u) {
                err = LNV_ERR_INVALID_DATA;
            } else if (enc_size > p->max_source_bytes) {
                err = LNV_ERR_LIMIT_EXCEEDED;
            } else if (enc_size == 0u || enc_bytes == NULL) {
                err = LNV_ERR_INVALID_DATA;
            }
        }
    }

    /* 2. Inspect header and acquire decode peak-memory budget. */
    if (err == LNV_OK && lnv_atomic_load_u32(&j->cancel_flag, LNV_ORDER_ACQUIRE) != 0u) {
        err = LNV_ERR_CANCELLED;
    }
    if (err == LNV_OK) {
        err = lnv_image_info(p->ctx, enc_bytes, enc_size, &info);
    }
    if (err == LNV_OK) {
        uint32_t max_w = p->decode_limits.max_width != 0u ? p->decode_limits.max_width : LNV_IMAGE_DEFAULT_MAX_DIMENSION;
        uint32_t max_h = p->decode_limits.max_height != 0u ? p->decode_limits.max_height : LNV_IMAGE_DEFAULT_MAX_DIMENSION;
        uint64_t max_px = p->decode_limits.max_pixels != 0u ? p->decode_limits.max_pixels : LNV_IMAGE_DEFAULT_MAX_PIXELS;
        uint64_t px = (uint64_t)info.width * (uint64_t)info.height;
        if (info.width == 0u || info.height == 0u || info.width > max_w || info.height > max_h || px > max_px) {
            err = LNV_ERR_LIMIT_EXCEEDED;
        } else if (lnv_mul_overflow_size((size_t)info.width, (size_t)info.height, &est_px) ||
                   lnv_mul_overflow_size(est_px, 4u, &est_bytes)) {
            err = LNV_ERR_OVERFLOW;
        }
    }
    if (err == LNV_OK) {
        lnv_mutex_lock(&p->mu);
        for (;;) {
            if (p->stopping || lnv_atomic_load_u32(&j->cancel_flag, LNV_ORDER_ACQUIRE) != 0u) {
                err = LNV_ERR_CANCELLED;
                break;
            }
            if (p->active_decode_bytes == 0u) break;
            if (est_bytes <= p->max_decode_bytes &&
                p->active_decode_bytes <= p->max_decode_bytes - est_bytes) {
                break;
            }
            lnv_cond_wait(&p->decode_cv, &p->mu);
        }
        if (err == LNV_OK) {
            p->active_decode_bytes += est_bytes;
            reserved_decode = true;
        }
        lnv_mutex_unlock(&p->mu);
    }

    /* 3. Decode straight RGBA8, premultiply, downsample (sRGB values), release raw immediately. */
    if (err == LNV_OK) {
        LnvImageDecodeDesc dd = lnv_image_decode_desc_default();
        dd.alpha = LNV_IMAGE_ALPHA_STRAIGHT;
        dd.limits = p->decode_limits;
        t0 = lnv_time_now_ns();
        err = lnv_image_decode(p->ctx, enc_bytes, enc_size, &dd, &decoded);
        if (err == LNV_OK && lnv_atomic_load_u32(&j->cancel_flag, LNV_ORDER_ACQUIRE) != 0u) {
            err = LNV_ERR_CANCELLED;
        }
        if (err == LNV_OK) {
            uint32_t dw = 0u, dh = 0u;
            double cx = 0.0, cy = 0.0, cw = 0.0, ch = 0.0;
            bool exact_copy;
            lnv_img_compute_dims_(decoded.width, decoded.height,
                                  j->key.target_w, j->key.target_h,
                                  j->key.fit_mode, p->max_target_dim,
                                  &dw, &dh, &cx, &cy, &cw, &ch);
            exact_copy = (dw == decoded.width && dh == decoded.height &&
                          cx == 0.0 && cy == 0.0 &&
                          cw == (double)decoded.width && ch == (double)decoded.height);
            if (!exact_copy || j->key.output_alpha == LNV_IMAGE_ALPHA_PREMULTIPLIED) {
                size_t px_n = (size_t)decoded.width * (size_t)decoded.height;
                lnv_image_premultiply_rgba8(decoded.pixels, px_n);
            }
            err = lnv_img_scale_premult_(p->alloc, decoded.pixels, decoded.width, decoded.height,
                                         decoded.pixels_size,
                                         j->key.target_w, j->key.target_h,
                                         j->key.fit_mode, p->max_target_dim,
                                         j->key.output_alpha,
                                         &out_px, &out_w, &out_h, &out_bytes, &took_src);
            if (took_src) {
                /* Ownership transferred from `decoded` to `out_px`; match alignment?
                 * `lnv_image_decode` allocates via context allocator; avoid cross-align free by
                 * allocating a clean 16-byte aligned copy only if needed. */
                uint8_t *copy = (uint8_t *)lnv_alloc(p->alloc, out_bytes, 16u);
                if (copy == NULL) {
                    out_px = NULL;
                    err = LNV_ERR_OUT_OF_MEMORY;
                } else {
                    memcpy(copy, decoded.pixels, out_bytes);
                    lnv_image_free(&decoded);
                    out_px = copy;
                }
            }
        }
        t_dec_ns = lnv_time_now_ns() - t0;
        if (decoded.pixels != NULL) lnv_image_free(&decoded);
    }
    if (enc_bytes != NULL) {
        lnv_free(p->alloc, enc_bytes, enc_size, 1u);
        enc_bytes = NULL;
    }

    /* 4. Commit result, update decode budget/caches/ready queue, release slot. */
    lnv_mutex_lock(&p->mu);
    if (reserved_decode) {
        p->active_decode_bytes -= est_bytes;
        lnv_cond_broadcast(&p->decode_cv);
    }
    p->active_workers--;
    if (t_dec_ns > 0) p->total_decode_ns += (uint64_t)t_dec_ns;

    lnv_img_unlink_inflight_locked_(p, j);
    lnv_img_job_hash_remove_locked_(p, j);

    {
        bool ready_was_empty = (p->ready_count == 0u);
        uint32_t live_waiters = 0u;
        LnvImgWaiter_ *w;
        for (w = j->waiters; w != NULL; w = w->next) {
            lnv_img_waiter_hash_remove_locked_(p, w);
            if (!w->emitted && !w->cancelled) live_waiters++;
        }

        if (p->stopping || live_waiters == 0u) {
            if (out_px != NULL) {
                lnv_free(p->alloc, out_px, out_bytes, 16u);
                out_px = NULL;
            }
            for (w = j->waiters; w != NULL; w = w->next) {
                if (!w->emitted && !w->cancelled) {
                    p->cancelled_count++;
                }
            }
        } else if (err == LNV_OK && out_px != NULL) {
            LnvImgEntry_ *e = (LnvImgEntry_ *)lnv_alloc(p->alloc, sizeof(*e), LNV_ALIGNOF(LnvImgEntry_));
            if (e == NULL || !lnv_img_key_copy_(p->alloc, &e->key, &j->key)) {
                if (e != NULL) lnv_free(p->alloc, e, sizeof(*e), LNV_ALIGNOF(LnvImgEntry_));
                lnv_free(p->alloc, out_px, out_bytes, 16u);
                out_px = NULL;
                err = LNV_ERR_OUT_OF_MEMORY;
                for (w = j->waiters; w != NULL; w = w->next) {
                    if (!w->emitted && !w->cancelled) {
                        w->emitted = true;
                        p->failed_count++;
                        (void)lnv_img_ready_push_locked_(p, w->req_id, LNV_IMAGE_STATUS_FAILED, err, NULL);
                    }
                }
            } else {
                uint32_t delivered = 0u;
                e->width = out_w;
                e->height = out_h;
                e->pixels = out_px;
                e->byte_size = out_bytes;
                e->refcount = 0u;
                e->in_lru = false;
                e->lru_prev = e->lru_next = e->hash_next = NULL;
                out_px = NULL;
                if (!j->invalidated) {
                    LnvImgEntry_ *dup = lnv_img_lru_find_locked_(p, &e->key);
                    if (dup != NULL) {
                        lnv_img_entry_detach_or_drop_locked_(p, dup);
                    }
                    e->in_lru = true;
                    lnv_img_lru_link_head_locked_(p, e);
                    lnv_img_lru_hash_add_locked_(p, e);
                }
                for (w = j->waiters; w != NULL; w = w->next) {
                    if (!w->emitted && !w->cancelled) {
                        w->emitted = true;
                        if (lnv_img_ready_push_locked_(p, w->req_id, LNV_IMAGE_STATUS_READY, LNV_OK, e)) {
                            delivered++;
                            p->completed_count++;
                        }
                    }
                }
                e->refcount = delivered;
                if (delivered > 0u) {
                    p->pinned_bytes += e->byte_size;
                    if (e->in_lru) lnv_img_evict_lru_locked_(p);
                } else if (e->in_lru) {
                    p->lru_bytes += e->byte_size;
                    lnv_img_evict_lru_locked_(p);
                } else {
                    lnv_img_entry_free_(p->alloc, e);
                }
            }
        } else {
            LnvResult final_err = (err != LNV_OK) ? err : LNV_ERR_INVALID_DATA;
            if (out_px != NULL) {
                lnv_free(p->alloc, out_px, out_bytes, 16u);
                out_px = NULL;
            }
            if (!j->invalidated && lnv_img_is_cacheable_error_(final_err)) {
                lnv_img_fail_put_locked_(p, &j->key, final_err);
            }
            for (w = j->waiters; w != NULL; w = w->next) {
                if (!w->emitted && !w->cancelled) {
                    w->emitted = true;
                    if (final_err == LNV_ERR_CANCELLED) {
                        p->cancelled_count++;
                        (void)lnv_img_ready_push_locked_(p, w->req_id, LNV_IMAGE_STATUS_CANCELLED, LNV_OK, NULL);
                    } else {
                        p->failed_count++;
                        (void)lnv_img_ready_push_locked_(p, w->req_id, LNV_IMAGE_STATUS_FAILED, final_err, NULL);
                    }
                }
            }
        }
        if (ready_was_empty && p->ready_count > 0u && p->on_ready != NULL && !p->stopping) {
            notify = true;
        }
    }

    slot->in_use = false;
    p->active_pull_jobs--;
    if (!p->stopping && p->queued_count > 0u) {
        n_resub = lnv_img_reserve_pull_jobs_locked_(p, resubmit, 1u);
    }
    lnv_mutex_unlock(&p->mu);

    lnv_img_job_free_(p->alloc, j);
    if (n_resub > 0u) lnv_img_submit_reserved_(p, resubmit, n_resub);
    if (notify) p->on_ready(p->on_ready_user);
}

/* ---- Public API ----------------------------------------------------------------------------- */

LnvResult lnv_image_provider_create(LnvContext *ctx,
                                    const LnvImageProviderDesc *desc,
                                    LnvImageProvider **out)
{
    LnvImageProviderDesc d = lnv_image_provider_desc_default();
    const LnvAllocator *alloc;
    const LnvJobExecutor *exec;
    LnvImageProvider *p;
    uint32_t i, def_w;
    LnvResult r;

    if (out == NULL) return LNV_ERR_INVALID_ARGUMENT;
    *out = NULL;
    if (ctx == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (lnv_context_check_thread(ctx) != LNV_OK) return LNV_ERR_WRONG_THREAD;

    if (desc != NULL) {
        if (desc->size < (uint32_t)sizeof(uint32_t)) return LNV_ERR_INVALID_ARGUMENT;
        if (LNV_DESC_HAS(desc, LnvImageProviderDesc, jobs)) d.jobs = desc->jobs;
        if (LNV_DESC_HAS(desc, LnvImageProviderDesc, worker_count)) d.worker_count = desc->worker_count;
        if (LNV_DESC_HAS(desc, LnvImageProviderDesc, concurrency)) d.concurrency = desc->concurrency;
        if (LNV_DESC_HAS(desc, LnvImageProviderDesc, on_ready)) d.on_ready = desc->on_ready;
        if (LNV_DESC_HAS(desc, LnvImageProviderDesc, on_ready_user)) d.on_ready_user = desc->on_ready_user;
        if (LNV_DESC_HAS(desc, LnvImageProviderDesc, cache_budget_bytes)) d.cache_budget_bytes = desc->cache_budget_bytes;
        if (LNV_DESC_HAS(desc, LnvImageProviderDesc, max_decode_bytes)) d.max_decode_bytes = desc->max_decode_bytes;
        if (LNV_DESC_HAS(desc, LnvImageProviderDesc, max_source_bytes)) d.max_source_bytes = desc->max_source_bytes;
        if (LNV_DESC_HAS(desc, LnvImageProviderDesc, max_queued_requests)) d.max_queued_requests = desc->max_queued_requests;
        if (LNV_DESC_HAS(desc, LnvImageProviderDesc, max_target_dim)) d.max_target_dim = desc->max_target_dim;
        if (LNV_DESC_HAS(desc, LnvImageProviderDesc, output_alpha)) d.output_alpha = desc->output_alpha;
        if (LNV_DESC_HAS(desc, LnvImageProviderDesc, decode_limits)) d.decode_limits = desc->decode_limits;
    }
    if (d.worker_count > LNV_IMG_MAX_WORKERS_) return LNV_ERR_LIMIT_EXCEEDED;
    if (d.max_queued_requests > LNV_IMG_MAX_QUEUED_CAP_) return LNV_ERR_LIMIT_EXCEEDED;
    if (d.output_alpha != LNV_IMAGE_ALPHA_STRAIGHT && d.output_alpha != LNV_IMAGE_ALPHA_PREMULTIPLIED) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (d.max_target_dim > LNV_IMAGE_DEFAULT_MAX_DIMENSION) return LNV_ERR_LIMIT_EXCEEDED;

    alloc = lnv_context_allocator(ctx);
    exec = d.jobs != NULL ? d.jobs : lnv_context_jobs(ctx);
    if (exec == NULL || exec->submit == NULL || exec->concurrency == 0u) {
        return LNV_ERR_INVALID_ARGUMENT;
    }

    p = (LnvImageProvider *)lnv_alloc(alloc, sizeof(*p), LNV_ALIGNOF(LnvImageProvider));
    if (p == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(p, 0, sizeof(*p));
    p->ctx = ctx;
    p->alloc = alloc;
    p->exec = exec;
    p->needs_lazy_pool = (exec == lnv_job_inline_executor());
    def_w = lnv_img_default_workers_();
    p->worker_count = d.worker_count != 0u ? d.worker_count : def_w;
    if (p->needs_lazy_pool) {
        p->concurrency = d.concurrency != 0u ? d.concurrency : p->worker_count;
    } else {
        uint32_t auto_c = p->worker_count < exec->concurrency ? p->worker_count : exec->concurrency;
        p->concurrency = d.concurrency != 0u ? d.concurrency : auto_c;
        if (p->concurrency > exec->concurrency) p->concurrency = exec->concurrency;
    }
    if (p->concurrency < 1u) p->concurrency = 1u;
    if (p->concurrency > LNV_IMG_MAX_WORKERS_) p->concurrency = LNV_IMG_MAX_WORKERS_;
    p->on_ready = d.on_ready;
    p->on_ready_user = d.on_ready_user;
    p->cache_budget_bytes = d.cache_budget_bytes != 0u ? d.cache_budget_bytes : LNV_IMG_DEFAULT_CACHE_BYTES_;
    p->max_decode_bytes = d.max_decode_bytes != 0u ? d.max_decode_bytes : LNV_IMG_DEFAULT_DECODE_BYTES_;
    p->max_source_bytes = d.max_source_bytes != 0u ? d.max_source_bytes : LNV_IMG_DEFAULT_SOURCE_BYTES_;
    p->max_queued_requests = d.max_queued_requests != 0u ? d.max_queued_requests : LNV_IMG_DEFAULT_QUEUED_;
    p->max_target_dim = d.max_target_dim != 0u ? d.max_target_dim : LNV_IMG_DEFAULT_TARGET_DIM_;
    p->output_alpha = d.output_alpha;
    p->decode_limits = d.decode_limits;
    p->next_id = 1u;

    r = lnv_mutex_init(&p->mu);
    if (r != LNV_OK) {
        lnv_free(alloc, p, sizeof(*p), LNV_ALIGNOF(LnvImageProvider));
        return r;
    }
    p->mu_inited = true;
    r = lnv_cond_init(&p->decode_cv);
    if (r != LNV_OK) {
        lnv_mutex_destroy(&p->mu);
        lnv_free(alloc, p, sizeof(*p), LNV_ALIGNOF(LnvImageProvider));
        return r;
    }
    p->cv_inited = true;
    r = lnv_job_group_init(&p->job_group);
    if (r != LNV_OK) {
        lnv_cond_destroy(&p->decode_cv);
        lnv_mutex_destroy(&p->mu);
        lnv_free(alloc, p, sizeof(*p), LNV_ALIGNOF(LnvImageProvider));
        return r;
    }
    p->group_inited = true;
    p->pull_slots = (LnvImgPullSlot_ *)lnv_alloc(alloc,
                                                 sizeof(LnvImgPullSlot_) * (size_t)p->concurrency,
                                                 LNV_ALIGNOF(LnvImgPullSlot_));
    if (p->pull_slots == NULL) {
        lnv_job_group_destroy(&p->job_group);
        lnv_cond_destroy(&p->decode_cv);
        lnv_mutex_destroy(&p->mu);
        lnv_free(alloc, p, sizeof(*p), LNV_ALIGNOF(LnvImageProvider));
        return LNV_ERR_OUT_OF_MEMORY;
    }
    memset(p->pull_slots, 0, sizeof(LnvImgPullSlot_) * (size_t)p->concurrency);
    for (i = 0u; i < p->concurrency; ++i) {
        p->pull_slots[i].provider = p;
        p->pull_slots[i].job = lnv_job_make(lnv_img_pull_job_fn_, &p->pull_slots[i], LNV_JOB_PRIORITY_NORMAL);
    }

    lnv_context_object_created(ctx);
    *out = p;
    return LNV_OK;
}

void lnv_image_provider_destroy(LnvImageProvider *p)
{
    uint32_t i;
    LnvImgReadyNode_ *rn;
    LnvImgFailEntry_ *fe;
    LnvImgEntry_ *le;
    LnvContext *ctx;
    const LnvAllocator *alloc;
    if (p == NULL) return;
    ctx = p->ctx;
    alloc = p->alloc;

    lnv_mutex_lock(&p->mu);
    p->stopping = true;
    for (i = 0u; i < LNV_IMG_PRIORITY_COUNT_; ++i) {
        while (p->q_head[i] != NULL) {
            LnvImgJob_ *j = p->q_head[i];
            LnvImgWaiter_ *w;
            lnv_img_q_remove_locked_(p, j);
            lnv_img_job_hash_remove_locked_(p, j);
            for (w = j->waiters; w != NULL; w = w->next) {
                lnv_img_waiter_hash_remove_locked_(p, w);
            }
            lnv_img_job_free_(alloc, j);
        }
    }
    {
        LnvImgJob_ *j = p->inflight_head;
        while (j != NULL) {
            lnv_atomic_store_u32(&j->cancel_flag, 1u, LNV_ORDER_RELEASE);
            j = j->next;
        }
    }
    lnv_cond_broadcast(&p->decode_cv);
    while (p->submitting_count > 0u) {
        lnv_cond_wait(&p->decode_cv, &p->mu);
    }
    lnv_mutex_unlock(&p->mu);

    if (p->group_inited) {
        lnv_job_group_wait(&p->job_group, p->exec);
    }
    if (p->owned_pool != NULL) {
        lnv_job_pool_destroy(p->owned_pool);
        p->owned_pool = NULL;
    }

    rn = p->ready_head;
    while (rn != NULL) {
        LnvImgReadyNode_ *nx = rn->next;
        if (rn->status == LNV_IMAGE_STATUS_READY && rn->entry != NULL) {
            lnv_img_entry_dec_ref_locked_(p, rn->entry);
        }
        lnv_free(alloc, rn, sizeof(*rn), LNV_ALIGNOF(LnvImgReadyNode_));
        rn = nx;
    }
    for (i = 0u; i < LNV_IMG_HASH_BUCKETS_; ++i) {
        LnvImgPin_ *pin = p->pin_buckets[i];
        while (pin != NULL) {
            LnvImgPin_ *nx = pin->hash_next;
            lnv_img_entry_dec_ref_locked_(p, pin->entry);
            lnv_free(alloc, pin, sizeof(*pin), LNV_ALIGNOF(LnvImgPin_));
            pin = nx;
        }
        p->pin_buckets[i] = NULL;
    }
    le = p->lru_head;
    while (le != NULL) {
        LnvImgEntry_ *nx = le->lru_next;
        lnv_img_entry_free_(alloc, le);
        le = nx;
    }
    fe = p->fail_head;
    while (fe != NULL) {
        LnvImgFailEntry_ *nx = fe->next;
        lnv_img_key_free_(alloc, &fe->key);
        lnv_free(alloc, fe, sizeof(*fe), LNV_ALIGNOF(LnvImgFailEntry_));
        fe = nx;
    }
    if (p->pull_slots != NULL) {
        lnv_free(alloc, p->pull_slots, sizeof(LnvImgPullSlot_) * (size_t)p->concurrency,
                 LNV_ALIGNOF(LnvImgPullSlot_));
    }
    if (p->group_inited) lnv_job_group_destroy(&p->job_group);
    if (p->cv_inited) lnv_cond_destroy(&p->decode_cv);
    if (p->mu_inited) lnv_mutex_destroy(&p->mu);
    lnv_free(alloc, p, sizeof(*p), LNV_ALIGNOF(LnvImageProvider));
    lnv_context_object_destroyed(ctx);
}

LnvResult lnv_image_provider_register_scheme(LnvImageProvider *p,
                                             const LnvImageSchemeDesc *scheme)
{
    size_t slen = 0u;
    uint32_t i;
    const char *name;
    LnvImageSchemeFetchFn fetch;
    void *user = NULL;

    if (p == NULL || scheme == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (lnv_context_check_thread(p->ctx) != LNV_OK) return LNV_ERR_WRONG_THREAD;
    if (scheme->size < (uint32_t)sizeof(uint32_t)) return LNV_ERR_INVALID_ARGUMENT;
    if (!LNV_DESC_HAS(scheme, LnvImageSchemeDesc, fetch)) return LNV_ERR_INVALID_ARGUMENT;
    name = scheme->scheme;
    fetch = scheme->fetch;
    if (LNV_DESC_HAS(scheme, LnvImageSchemeDesc, user)) user = scheme->user;
    if (name == NULL || fetch == NULL) return LNV_ERR_INVALID_ARGUMENT;
    while (slen <= LNV_IMG_MAX_SCHEME_BYTES_ && name[slen] != '\0') slen++;
    if (!lnv_img_valid_scheme_(name, slen)) return LNV_ERR_INVALID_ARGUMENT;

    lnv_mutex_lock(&p->mu);
    for (i = 0u; i < p->scheme_count; ++i) {
        if (p->schemes[i].name_len == slen && memcmp(p->schemes[i].name, name, slen) == 0) {
            lnv_mutex_unlock(&p->mu);
            return LNV_ERR_ALREADY_EXISTS;
        }
    }
    if (p->scheme_count >= LNV_IMAGE_PROVIDER_MAX_SCHEMES) {
        lnv_mutex_unlock(&p->mu);
        return LNV_ERR_LIMIT_EXCEEDED;
    }
    i = p->scheme_count++;
    memcpy(p->schemes[i].name, name, slen);
    p->schemes[i].name[slen] = '\0';
    p->schemes[i].name_len = slen;
    p->schemes[i].fetch = fetch;
    p->schemes[i].user = user;
    lnv_mutex_unlock(&p->mu);
    return LNV_OK;
}

LnvResult lnv_image_provider_request(LnvImageProvider *p,
                                     const LnvImageRequestDesc *req,
                                     LnvImageReqId *out_id,
                                     LnvImageReadyView *out_immediate)
{
    LnvImageRequestDesc rd = lnv_image_request_desc_default();
    size_t uri_len = 0u, scheme_len = 0u;
    uint32_t i;
    LnvImageSchemeFetchFn fetch = NULL;
    void *fetch_user = NULL;
    LnvImgKey_ key;
    LnvImgEntry_ *hit = NULL;
    LnvImgFailEntry_ *fhit = NULL;
    LnvImgJob_ *job = NULL;
    LnvImgWaiter_ *waiter = NULL;
    LnvJob *to_submit[1];
    uint32_t n_sub = 0u;
    LnvImageReqId id = 0u;
    bool exact;

    if (out_id != NULL) *out_id = 0u;
    if (out_immediate != NULL && out_immediate->size >= (uint32_t)sizeof(LnvImageReadyView)) {
        *out_immediate = lnv_image_ready_view_init();
    }
    if (p == NULL || req == NULL || out_id == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (lnv_context_check_thread(p->ctx) != LNV_OK) return LNV_ERR_WRONG_THREAD;
    if (req->size < (uint32_t)sizeof(uint32_t)) return LNV_ERR_INVALID_ARGUMENT;
    if (out_immediate != NULL && out_immediate->size < (uint32_t)sizeof(LnvImageReadyView)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (LNV_DESC_HAS(req, LnvImageRequestDesc, uri)) rd.uri = req->uri;
    if (LNV_DESC_HAS(req, LnvImageRequestDesc, target_width)) rd.target_width = req->target_width;
    if (LNV_DESC_HAS(req, LnvImageRequestDesc, target_height)) rd.target_height = req->target_height;
    if (LNV_DESC_HAS(req, LnvImageRequestDesc, fit_mode)) rd.fit_mode = req->fit_mode;
    if (LNV_DESC_HAS(req, LnvImageRequestDesc, priority)) rd.priority = req->priority;
    if (LNV_DESC_HAS(req, LnvImageRequestDesc, flags)) rd.flags = req->flags;

    if (!lnv_img_valid_uri_(rd.uri, &uri_len, &scheme_len)) return LNV_ERR_INVALID_ARGUMENT;
    if (rd.fit_mode > 1u) return LNV_ERR_INVALID_ARGUMENT;
    if (rd.priority > LNV_IMAGE_PRIORITY_HIGH) return LNV_ERR_INVALID_ARGUMENT;
    if ((rd.flags & ~LNV_IMAGE_REQUEST_EXACT_SIZE) != 0u) return LNV_ERR_INVALID_ARGUMENT;

    exact = (rd.flags & LNV_IMAGE_REQUEST_EXACT_SIZE) != 0u;
    memset(&key, 0, sizeof(key));
    key.uri = (char *)(uintptr_t)rd.uri;
    key.uri_len = uri_len;
    key.target_w = lnv_img_bucket_dim_(rd.target_width, p->max_target_dim, exact);
    key.target_h = lnv_img_bucket_dim_(rd.target_height, p->max_target_dim, exact);
    key.fit_mode = rd.fit_mode;
    key.output_alpha = p->output_alpha;
    key.exact = exact;
    key.hash = lnv_img_compute_hash_(rd.uri, uri_len, key.target_w, key.target_h,
                                     key.fit_mode, key.output_alpha, key.exact);

    lnv_mutex_lock(&p->mu);
    for (i = 0u; i < p->scheme_count; ++i) {
        if (p->schemes[i].name_len == scheme_len &&
            memcmp(p->schemes[i].name, rd.uri, scheme_len) == 0) {
            fetch = p->schemes[i].fetch;
            fetch_user = p->schemes[i].user;
            break;
        }
    }
    if (fetch == NULL) {
        lnv_mutex_unlock(&p->mu);
        return LNV_ERR_UNSUPPORTED;
    }

    /* 1. LRU cache hit. */
    hit = lnv_img_lru_find_locked_(p, &key);
    if (hit != NULL) {
        id = lnv_img_alloc_id_locked_(p);
        if (out_immediate != NULL) {
            if (!lnv_img_pin_add_locked_(p, id, hit)) {
                lnv_mutex_unlock(&p->mu);
                return LNV_ERR_OUT_OF_MEMORY;
            }
            if (hit->refcount == 0u) {
                p->lru_bytes -= hit->byte_size;
                p->pinned_bytes += hit->byte_size;
            }
            hit->refcount++;
            lnv_img_lru_unlink_locked_(p, hit);
            lnv_img_lru_link_head_locked_(p, hit);
            *out_immediate = lnv_image_ready_view_init();
            out_immediate->size = (uint32_t)sizeof(LnvImageReadyView);
            out_immediate->req_id = id;
            out_immediate->status = LNV_IMAGE_STATUS_READY;
            out_immediate->error = LNV_OK;
            out_immediate->width = hit->width;
            out_immediate->height = hit->height;
            out_immediate->alpha = hit->key.output_alpha;
            out_immediate->from_cache = true;
            out_immediate->rgba_pixels = hit->pixels;
            out_immediate->byte_size = hit->byte_size;
        } else {
            /* No out_immediate: push READY directly into ready queue for poll_ready. */
            if (!lnv_img_ready_push_locked_(p, id, LNV_IMAGE_STATUS_READY, LNV_OK, hit)) {
                lnv_mutex_unlock(&p->mu);
                return LNV_ERR_OUT_OF_MEMORY;
            }
            if (hit->refcount == 0u) {
                p->lru_bytes -= hit->byte_size;
                p->pinned_bytes += hit->byte_size;
            }
            hit->refcount++;
            lnv_img_lru_unlink_locked_(p, hit);
            lnv_img_lru_link_head_locked_(p, hit);
        }
        p->cache_hits++;
        lnv_mutex_unlock(&p->mu);
        *out_id = id;
        return LNV_OK;
    }

    /* 2. Repeatable failure cache hit. */
    fhit = lnv_img_fail_find_locked_(p, &key);
    if (fhit != NULL) {
        id = lnv_img_alloc_id_locked_(p);
        if (out_immediate != NULL) {
            *out_immediate = lnv_image_ready_view_init();
            out_immediate->size = (uint32_t)sizeof(LnvImageReadyView);
            out_immediate->req_id = id;
            out_immediate->status = LNV_IMAGE_STATUS_FAILED;
            out_immediate->error = fhit->error;
            out_immediate->from_cache = true;
        } else {
            if (!lnv_img_ready_push_locked_(p, id, LNV_IMAGE_STATUS_FAILED, fhit->error, NULL)) {
                lnv_mutex_unlock(&p->mu);
                return LNV_ERR_OUT_OF_MEMORY;
            }
        }
        p->failed_cache_hits++;
        lnv_mutex_unlock(&p->mu);
        *out_id = id;
        return LNV_OK;
    }

    /* 3. Cache miss: lazily create private LnvJobPool if executor is inline (OQ-2 = B). */
    if (p->needs_lazy_pool) {
        LnvJobPoolDesc pd = lnv_job_pool_desc_default();
        LnvJobPool *pool = NULL;
        LnvResult pr;
        pd.allocator = p->alloc;
        pd.thread_count = p->worker_count;
        pd.name = "lnv-img";
        lnv_mutex_unlock(&p->mu);
        pr = lnv_job_pool_create(&pd, &pool);
        if (pr != LNV_OK) return pr; /* never enters failure cache */
        lnv_mutex_lock(&p->mu);
        if (p->needs_lazy_pool) {
            p->owned_pool = pool;
            p->exec = lnv_job_pool_executor(pool);
            p->needs_lazy_pool = false;
        } else {
            lnv_mutex_unlock(&p->mu);
            lnv_job_pool_destroy(pool);
            lnv_mutex_lock(&p->mu);
        }
    }

    /* 4. Deduplicate against queued or in-flight job with the same key. */
    job = lnv_img_job_find_locked_(p, &key);
    if (job != NULL && !job->invalidated) {
        waiter = (LnvImgWaiter_ *)lnv_alloc(p->alloc, sizeof(*waiter), LNV_ALIGNOF(LnvImgWaiter_));
        if (waiter == NULL) {
            lnv_mutex_unlock(&p->mu);
            return LNV_ERR_OUT_OF_MEMORY;
        }
        memset(waiter, 0, sizeof(*waiter));
        id = lnv_img_alloc_id_locked_(p);
        waiter->req_id = id;
        waiter->priority = rd.priority;
        waiter->job = job;
        waiter->next = job->waiters;
        job->waiters = waiter;
        lnv_img_waiter_hash_add_locked_(p, waiter);
        if (!job->started && rd.priority > job->priority) {
            lnv_img_q_remove_locked_(p, job);
            job->priority = rd.priority;
            lnv_img_q_push_head_locked_(p, job);
        }
        p->inflight_dedups++;
        lnv_mutex_unlock(&p->mu);
        *out_id = id;
        return LNV_OK;
    }

    /* 5. Enqueue new job (evict oldest LOW queued job if full). */
    if (p->queued_count >= p->max_queued_requests) {
        LnvImgJob_ *victim = p->q_tail[LNV_IMAGE_PRIORITY_LOW];
        LnvImgWaiter_ *vw;
        if (victim == NULL) {
            lnv_mutex_unlock(&p->mu);
            return LNV_ERR_BUSY;
        }
        lnv_img_q_remove_locked_(p, victim);
        lnv_img_job_hash_remove_locked_(p, victim);
        for (vw = victim->waiters; vw != NULL; vw = vw->next) {
            lnv_img_waiter_hash_remove_locked_(p, vw);
            if (!vw->emitted && !vw->cancelled) {
                vw->emitted = true;
                p->cancelled_count++;
                (void)lnv_img_ready_push_locked_(p, vw->req_id, LNV_IMAGE_STATUS_CANCELLED, LNV_OK, NULL);
            }
        }
        lnv_img_job_free_(p->alloc, victim);
    }

    job = (LnvImgJob_ *)lnv_alloc(p->alloc, sizeof(*job), LNV_ALIGNOF(LnvImgJob_));
    if (job == NULL) {
        lnv_mutex_unlock(&p->mu);
        return LNV_ERR_OUT_OF_MEMORY;
    }
    memset(job, 0, sizeof(*job));
    if (!lnv_img_key_copy_(p->alloc, &job->key, &key)) {
        lnv_free(p->alloc, job, sizeof(*job), LNV_ALIGNOF(LnvImgJob_));
        lnv_mutex_unlock(&p->mu);
        return LNV_ERR_OUT_OF_MEMORY;
    }
    waiter = (LnvImgWaiter_ *)lnv_alloc(p->alloc, sizeof(*waiter), LNV_ALIGNOF(LnvImgWaiter_));
    if (waiter == NULL) {
        lnv_img_key_free_(p->alloc, &job->key);
        lnv_free(p->alloc, job, sizeof(*job), LNV_ALIGNOF(LnvImgJob_));
        lnv_mutex_unlock(&p->mu);
        return LNV_ERR_OUT_OF_MEMORY;
    }
    memset(waiter, 0, sizeof(*waiter));
    id = lnv_img_alloc_id_locked_(p);
    job->fetch = fetch;
    job->fetch_user = fetch_user;
    job->priority = rd.priority;
    lnv_atomic_store_u32(&job->cancel_flag, 0u, LNV_ORDER_RELAXED);
    waiter->req_id = id;
    waiter->priority = rd.priority;
    waiter->job = job;
    job->waiters = waiter;
    lnv_img_waiter_hash_add_locked_(p, waiter);
    lnv_img_job_hash_add_locked_(p, job);
    lnv_img_q_push_head_locked_(p, job);
    p->cache_misses++;

    n_sub = lnv_img_reserve_pull_jobs_locked_(p, to_submit, 1u);
    lnv_mutex_unlock(&p->mu);

    if (n_sub > 0u) lnv_img_submit_reserved_(p, to_submit, n_sub);
    *out_id = id;
    return LNV_OK;
}

void lnv_image_provider_set_priority(LnvImageProvider *p, LnvImageReqId id, LnvImagePriority priority)
{
    LnvImgWaiter_ *w;
    LnvImgJob_ *j;
    LnvImagePriority best = LNV_IMAGE_PRIORITY_LOW;
    LnvImgWaiter_ *it;
    if (p == NULL || id == 0u || priority > LNV_IMAGE_PRIORITY_HIGH) return;
    if (lnv_context_check_thread(p->ctx) != LNV_OK) return;

    lnv_mutex_lock(&p->mu);
    w = lnv_img_waiter_find_locked_(p, id);
    if (w != NULL && !w->cancelled && !w->emitted) {
        j = w->job;
        w->priority = priority;
        if (!j->started) {
            for (it = j->waiters; it != NULL; it = it->next) {
                if (!it->cancelled && !it->emitted && it->priority > best) {
                    best = it->priority;
                }
            }
            if (best != j->priority) {
                lnv_img_q_remove_locked_(p, j);
                j->priority = best;
                lnv_img_q_push_head_locked_(p, j);
            }
        }
    }
    lnv_mutex_unlock(&p->mu);
}

void lnv_image_provider_cancel(LnvImageProvider *p, LnvImageReqId id)
{
    LnvImgWaiter_ *w;
    LnvImgJob_ *j;
    LnvImgWaiter_ *it;
    bool any_live = false;
    LnvImgJob_ *free_job = NULL;

    if (p == NULL || id == 0u) return;
    if (lnv_context_check_thread(p->ctx) != LNV_OK) return;

    lnv_mutex_lock(&p->mu);
    w = lnv_img_waiter_find_locked_(p, id);
    if (w != NULL && !w->cancelled && !w->emitted) {
        j = w->job;
        w->cancelled = true;
        w->emitted = true;
        lnv_img_waiter_hash_remove_locked_(p, w);
        p->cancelled_count++;
        (void)lnv_img_ready_push_locked_(p, id, LNV_IMAGE_STATUS_CANCELLED, LNV_OK, NULL);
        for (it = j->waiters; it != NULL; it = it->next) {
            if (!it->cancelled && !it->emitted) {
                any_live = true;
                break;
            }
        }
        if (!any_live) {
            if (!j->started) {
                lnv_img_q_remove_locked_(p, j);
                lnv_img_job_hash_remove_locked_(p, j);
                free_job = j;
            } else {
                lnv_atomic_store_u32(&j->cancel_flag, 1u, LNV_ORDER_RELEASE);
                lnv_cond_broadcast(&p->decode_cv);
            }
        }
    }
    lnv_mutex_unlock(&p->mu);
    if (free_job != NULL) lnv_img_job_free_(p->alloc, free_job);
}

bool lnv_image_provider_poll_ready(LnvImageProvider *p, LnvImageReadyView *out_view)
{
    LnvImgReadyNode_ *n;
    if (p == NULL || out_view == NULL) return false;
    if (lnv_context_check_thread(p->ctx) != LNV_OK) return false;
    if (out_view->size < (uint32_t)sizeof(LnvImageReadyView)) return false;

    lnv_mutex_lock(&p->mu);
    n = p->ready_head;
    if (n == NULL) {
        lnv_mutex_unlock(&p->mu);
        return false;
    }
    p->ready_head = n->next;
    if (p->ready_head == NULL) p->ready_tail = NULL;
    p->ready_count--;

    *out_view = lnv_image_ready_view_init();
    out_view->size = (uint32_t)sizeof(LnvImageReadyView);
    out_view->req_id = n->req_id;
    out_view->status = n->status;
    out_view->error = n->error;
    if (n->status == LNV_IMAGE_STATUS_READY && n->entry != NULL) {
        if (lnv_img_pin_add_locked_(p, n->req_id, n->entry)) {
            out_view->width = n->entry->width;
            out_view->height = n->entry->height;
            out_view->alpha = n->entry->key.output_alpha;
            out_view->from_cache = false;
            out_view->rgba_pixels = n->entry->pixels;
            out_view->byte_size = n->entry->byte_size;
        } else {
            lnv_img_entry_dec_ref_locked_(p, n->entry);
            out_view->status = LNV_IMAGE_STATUS_FAILED;
            out_view->error = LNV_ERR_OUT_OF_MEMORY;
        }
    }
    lnv_mutex_unlock(&p->mu);
    lnv_free(p->alloc, n, sizeof(*n), LNV_ALIGNOF(LnvImgReadyNode_));
    return true;
}

void lnv_image_provider_release(LnvImageProvider *p, LnvImageReqId id)
{
    size_t b;
    LnvImgPin_ **cur;
    LnvImgPin_ *found = NULL;
    if (p == NULL || id == 0u) return;
    if (lnv_context_check_thread(p->ctx) != LNV_OK) return;

    lnv_mutex_lock(&p->mu);
    b = lnv_img_bucket_id_(id);
    cur = &p->pin_buckets[b];
    while (*cur != NULL) {
        if ((*cur)->req_id == id) {
            found = *cur;
            *cur = found->hash_next;
            break;
        }
        cur = &(*cur)->hash_next;
    }
    if (found != NULL) {
        lnv_img_entry_dec_ref_locked_(p, found->entry);
        lnv_free(p->alloc, found, sizeof(*found), LNV_ALIGNOF(LnvImgPin_));
    }
    lnv_mutex_unlock(&p->mu);
}

void lnv_image_provider_invalidate(LnvImageProvider *p, const char *uri)
{
    size_t ulen;
    LnvImgEntry_ *e;
    LnvImgFailEntry_ *f;
    LnvImgJob_ *j;
    uint32_t i;
    if (p == NULL || uri == NULL) return;
    if (lnv_context_check_thread(p->ctx) != LNV_OK) return;
    ulen = strlen(uri);

    lnv_mutex_lock(&p->mu);
    e = p->lru_head;
    while (e != NULL) {
        LnvImgEntry_ *nx = e->lru_next;
        if (e->key.uri_len == ulen && memcmp(e->key.uri, uri, ulen) == 0) {
            lnv_img_entry_detach_or_drop_locked_(p, e);
        }
        e = nx;
    }
    f = p->fail_head;
    while (f != NULL) {
        LnvImgFailEntry_ *nx = f->next;
        if (f->key.uri_len == ulen && memcmp(f->key.uri, uri, ulen) == 0) {
            lnv_img_fail_unlink_locked_(p, f);
            lnv_img_key_free_(p->alloc, &f->key);
            lnv_free(p->alloc, f, sizeof(*f), LNV_ALIGNOF(LnvImgFailEntry_));
        }
        f = nx;
    }
    for (i = 0u; i < LNV_IMG_PRIORITY_COUNT_; ++i) {
        for (j = p->q_head[i]; j != NULL; j = j->next) {
            if (j->key.uri_len == ulen && memcmp(j->key.uri, uri, ulen) == 0) {
                j->invalidated = true;
            }
        }
    }
    for (j = p->inflight_head; j != NULL; j = j->next) {
        if (j->key.uri_len == ulen && memcmp(j->key.uri, uri, ulen) == 0) {
            j->invalidated = true;
        }
    }
    lnv_mutex_unlock(&p->mu);
}

void lnv_image_provider_clear_cache(LnvImageProvider *p)
{
    LnvImgEntry_ *e;
    LnvImgFailEntry_ *f;
    if (p == NULL) return;
    if (lnv_context_check_thread(p->ctx) != LNV_OK) return;

    lnv_mutex_lock(&p->mu);
    e = p->lru_head;
    while (e != NULL) {
        LnvImgEntry_ *nx = e->lru_next;
        if (e->refcount == 0u) {
            lnv_img_lru_unlink_locked_(p, e);
            lnv_img_lru_hash_remove_locked_(p, e);
            e->in_lru = false;
            p->lru_bytes -= e->byte_size;
            lnv_img_entry_free_(p->alloc, e);
        }
        e = nx;
    }
    f = p->fail_head;
    while (f != NULL) {
        LnvImgFailEntry_ *nx = f->next;
        lnv_img_fail_unlink_locked_(p, f);
        lnv_img_key_free_(p->alloc, &f->key);
        lnv_free(p->alloc, f, sizeof(*f), LNV_ALIGNOF(LnvImgFailEntry_));
        f = nx;
    }
    lnv_mutex_unlock(&p->mu);
}

LnvResult lnv_image_provider_get_stats(const LnvImageProvider *p, LnvImageProviderStats *out)
{
    LnvImageProviderStats s = lnv_image_provider_stats_init();
    if (p == NULL || out == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (lnv_context_check_thread(p->ctx) != LNV_OK) return LNV_ERR_WRONG_THREAD;
    if (out->size < (uint32_t)sizeof(LnvImageProviderStats)) return LNV_ERR_INVALID_ARGUMENT;

    lnv_mutex_lock((LnvMutex *)(uintptr_t)&p->mu);
    s.size = (uint32_t)sizeof(LnvImageProviderStats);
    s.cache_hits = p->cache_hits;
    s.cache_misses = p->cache_misses;
    s.failed_cache_hits = p->failed_cache_hits;
    s.inflight_dedups = p->inflight_dedups;
    s.completed_count = p->completed_count;
    s.failed_count = p->failed_count;
    s.cancelled_count = p->cancelled_count;
    s.evicted_count = p->evicted_count;
    s.total_decode_ns = p->total_decode_ns;
    s.lru_bytes = p->lru_bytes;
    s.pinned_bytes = p->pinned_bytes;
    s.active_decode_bytes = p->active_decode_bytes;
    s.active_workers = p->active_workers;
    s.queued_requests = p->queued_count;
    s.inflight_requests = p->inflight_count;
    s.failed_cache_entries = p->fail_count;
    lnv_mutex_unlock((LnvMutex *)(uintptr_t)&p->mu);

    *out = s;
    return LNV_OK;
}
