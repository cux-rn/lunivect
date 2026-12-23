/*
 * Lunivect Core - dynamic array, hash map, queues.
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/core/containers.h"
#include "lunivect/core/text.h"

#include <string.h>

/* ==== LnvVec ======================================================================= */

void lnv_vec_init(LnvVec *v, const LnvAllocator *allocator, size_t elem_size, size_t elem_align)
{
    memset(v, 0, sizeof(*v));
    v->allocator = allocator != NULL ? allocator : lnv_default_allocator();
    v->elem_size = elem_size;
    v->elem_align = lnv_is_pow2_size(elem_align) ? elem_align : 1u;
}

void lnv_vec_destroy(LnvVec *v)
{
    if (v == NULL) return;
    if (v->data != NULL) lnv_free(v->allocator, v->data, v->capacity * v->elem_size, v->elem_align);
    v->data = NULL;
    v->count = v->capacity = 0;
}

LnvResult lnv_vec_reserve(LnvVec *v, size_t min_capacity)
{
    size_t new_cap, old_bytes, new_bytes;
    void *p;
    if (min_capacity <= v->capacity) return LNV_OK;
    if (v->elem_size == 0) return LNV_ERR_INVALID_ARGUMENT;
    new_cap = v->capacity < 4u ? 4u : v->capacity + v->capacity / 2u;
    if (new_cap < v->capacity || new_cap < min_capacity) new_cap = min_capacity;
    if (lnv_mul_overflow_size(new_cap, v->elem_size, &new_bytes)) return LNV_ERR_OVERFLOW;
    old_bytes = v->capacity * v->elem_size;
    p = lnv_realloc(v->allocator, v->data, old_bytes, new_bytes, v->elem_align);
    if (p == NULL) return LNV_ERR_OUT_OF_MEMORY;
    v->data = p;
    v->capacity = new_cap;
    return LNV_OK;
}

LnvResult lnv_vec_resize(LnvVec *v, size_t count)
{
    if (count > v->count) {
        LnvResult r = lnv_vec_reserve(v, count);
        if (r != LNV_OK) return r;
        memset((unsigned char *)v->data + v->count * v->elem_size, 0, (count - v->count) * v->elem_size);
    }
    v->count = count;
    return LNV_OK;
}

/* Is `elem` in the elements of `v`? They may move when the array grows, and an insertion shifts them. */
static bool lnv_vec_has_(const LnvVec *v, const void *elem, size_t *out_offset)
{
    const uintptr_t first = (uintptr_t)v->data;
    const uintptr_t at = (uintptr_t)elem;
    *out_offset = 0;
    if (v->data == NULL || at < first || at - first >= v->count * v->elem_size) return false;
    *out_offset = (size_t)(at - first);
    return true;
}

LnvResult lnv_vec_push(LnvVec *v, const void *elem)
{
    return lnv_vec_push_n(v, elem, 1u);
}

LnvResult lnv_vec_push_n(LnvVec *v, const void *elems, size_t n)
{
    size_t needed;
    if (n == 0) return LNV_OK;
    if (lnv_add_overflow_size(v->count, n, &needed)) return LNV_ERR_OVERFLOW;
    if (needed > v->capacity) {
        size_t offset;
        const bool own = lnv_vec_has_(v, elems, &offset);
        const LnvResult r = lnv_vec_reserve(v, needed);
        if (r != LNV_OK) return r;
        if (own) elems = (const unsigned char *)v->data + offset;
    }
    memcpy((unsigned char *)v->data + v->count * v->elem_size, elems, n * v->elem_size);
    v->count = needed;
    return LNV_OK;
}

LnvResult lnv_vec_emplace(LnvVec *v, void **out_elem)
{
    LnvResult r;
    if (out_elem != NULL) *out_elem = NULL;
    LNV_VERIFY_ARG(v != NULL && out_elem != NULL);
    r = lnv_vec_resize(v, v->count + 1u);
    if (r == LNV_OK) *out_elem = lnv_vec_at(v, v->count - 1u);
    return r;
}

LnvResult lnv_vec_insert(LnvVec *v, size_t index, const void *elem)
{
    unsigned char *base;
    size_t offset;
    const bool own = lnv_vec_has_(v, elem, &offset);
    LnvResult r;
    if (index > v->count) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_vec_reserve(v, v->count + 1u);
    if (r != LNV_OK) return r;
    base = (unsigned char *)v->data;
    memmove(base + (index + 1u) * v->elem_size, base + index * v->elem_size, (v->count - index) * v->elem_size);
    if (own) elem = base + offset + (offset >= index * v->elem_size ? v->elem_size : 0u);
    memcpy(base + index * v->elem_size, elem, v->elem_size);
    v->count++;
    return LNV_OK;
}

void lnv_vec_remove(LnvVec *v, size_t index)
{
    unsigned char *base = (unsigned char *)v->data;
    LNV_ASSERT(index < v->count);
    if (index >= v->count) return;
    memmove(base + index * v->elem_size, base + (index + 1u) * v->elem_size, (v->count - index - 1u) * v->elem_size);
    v->count--;
}

void lnv_vec_swap_remove(LnvVec *v, size_t index)
{
    unsigned char *base = (unsigned char *)v->data;
    LNV_ASSERT(index < v->count);
    if (index >= v->count) return;
    if (index != v->count - 1u) {
        memcpy(base + index * v->elem_size, base + (v->count - 1u) * v->elem_size, v->elem_size);
    }
    v->count--;
}

bool lnv_vec_pop(LnvVec *v, void *out_elem)
{
    if (v->count == 0) return false;
    v->count--;
    if (out_elem != NULL) memcpy(out_elem, (unsigned char *)v->data + v->count * v->elem_size, v->elem_size);
    return true;
}

void lnv_vec_clear(LnvVec *v)
{
    v->count = 0;
}

/* ==== LnvHashMapU64 ================================================================= */

/* Invariants: capacity is 0 or a power of two >= 16; load factor <= 7/8, so an insert always
 * finds an empty slot and never fails once capacity is reserved. Probe distances are stored
 * in 32 bits and therefore cannot overflow (they are bounded by the capacity). */
#define LNV_HM_MIN_CAPACITY 16u

static size_t lnv_hm_home_(const LnvHashMapU64 *m, uint64_t key)
{
    return (size_t)lnv_hash_u64(key) & (m->capacity_ - 1u);
}

static void lnv_hm_free_arrays_(const LnvAllocator *a, uint64_t *keys, uint64_t *values, uint32_t *dist, size_t cap)
{
    if (cap == 0) return;
    lnv_free(a, keys, cap * sizeof(uint64_t), LNV_ALIGNOF(uint64_t));
    lnv_free(a, values, cap * sizeof(uint64_t), LNV_ALIGNOF(uint64_t));
    lnv_free(a, dist, cap * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
}

void lnv_hashmap_u64_init(LnvHashMapU64 *m, const LnvAllocator *allocator)
{
    memset(m, 0, sizeof(*m));
    m->allocator = allocator != NULL ? allocator : lnv_default_allocator();
}

void lnv_hashmap_u64_destroy(LnvHashMapU64 *m)
{
    if (m == NULL) return;
    lnv_hm_free_arrays_(m->allocator, m->keys_, m->values_, m->dist_, m->capacity_);
    m->keys_ = m->values_ = NULL;
    m->dist_ = NULL;
    m->capacity_ = m->count_ = 0;
}

void lnv_hashmap_u64_clear(LnvHashMapU64 *m)
{
    if (m->capacity_ != 0) memset(m->dist_, 0, m->capacity_ * sizeof(uint32_t));
    m->count_ = 0;
}

/* Insert a key known to be absent into a table known to have a free slot. Cannot fail. */
static void lnv_hm_insert_new_(LnvHashMapU64 *m, uint64_t key, uint64_t value)
{
    size_t mask = m->capacity_ - 1u;
    size_t i = lnv_hm_home_(m, key);
    uint32_t d = 1;
    for (;;) {
        if (m->dist_[i] == 0) {
            m->keys_[i] = key;
            m->values_[i] = value;
            m->dist_[i] = d;
            m->count_++;
            return;
        }
        if (m->dist_[i] < d) {   /* Robin Hood: the poorer entry takes the slot */
            uint64_t tk = m->keys_[i], tv = m->values_[i];
            uint32_t td = m->dist_[i];
            m->keys_[i] = key;
            m->values_[i] = value;
            m->dist_[i] = d;
            key = tk;
            value = tv;
            d = td;
        }
        i = (i + 1u) & mask;
        d++;
    }
}

static LnvResult lnv_hm_rehash_(LnvHashMapU64 *m, size_t new_cap)
{
    LnvHashMapU64 n;
    size_t i;
    n = *m;
    n.capacity_ = new_cap;
    n.count_ = 0;
    n.keys_ = (uint64_t *)lnv_alloc_array(m->allocator, new_cap, sizeof(uint64_t), LNV_ALIGNOF(uint64_t));
    n.values_ = (uint64_t *)lnv_alloc_array(m->allocator, new_cap, sizeof(uint64_t), LNV_ALIGNOF(uint64_t));
    n.dist_ = (uint32_t *)lnv_alloc_array(m->allocator, new_cap, sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    if (n.keys_ == NULL || n.values_ == NULL || n.dist_ == NULL) {
        if (n.keys_) lnv_free(m->allocator, n.keys_, new_cap * sizeof(uint64_t), LNV_ALIGNOF(uint64_t));
        if (n.values_) lnv_free(m->allocator, n.values_, new_cap * sizeof(uint64_t), LNV_ALIGNOF(uint64_t));
        if (n.dist_) lnv_free(m->allocator, n.dist_, new_cap * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
        return LNV_ERR_OUT_OF_MEMORY;   /* old table untouched */
    }
    memset(n.dist_, 0, new_cap * sizeof(uint32_t));
    for (i = 0; i < m->capacity_; ++i) {
        if (m->dist_[i] != 0) lnv_hm_insert_new_(&n, m->keys_[i], m->values_[i]);
    }
    lnv_hm_free_arrays_(m->allocator, m->keys_, m->values_, m->dist_, m->capacity_);
    *m = n;
    return LNV_OK;
}

LnvResult lnv_hashmap_u64_reserve(LnvHashMapU64 *m, size_t count)
{
    size_t need, cap;
    /* keep load factor <= 7/8 */
    if (count > SIZE_MAX / 8u) return LNV_ERR_OVERFLOW;
    need = count + count / 7u + 1u;
    if (need <= m->capacity_) return LNV_OK;
    cap = lnv_next_pow2_size(need < LNV_HM_MIN_CAPACITY ? LNV_HM_MIN_CAPACITY : need);
    if (cap == 0) return LNV_ERR_OVERFLOW;
    return lnv_hm_rehash_(m, cap);
}

static size_t lnv_hm_find_(const LnvHashMapU64 *m, uint64_t key)
{
    size_t mask, i;
    uint32_t d = 1;
    if (m->count_ == 0) return SIZE_MAX;
    mask = m->capacity_ - 1u;
    i = lnv_hm_home_(m, key);
    for (;;) {
        if (m->dist_[i] == 0 || m->dist_[i] < d) return SIZE_MAX;
        if (m->keys_[i] == key) return i;
        i = (i + 1u) & mask;
        d++;
    }
}

LnvResult lnv_hashmap_u64_set(LnvHashMapU64 *m, uint64_t key, uint64_t value)
{
    LnvResult r;
    size_t i = lnv_hm_find_(m, key);
    if (i != SIZE_MAX) {
        m->values_[i] = value;
        return LNV_OK;
    }
    r = lnv_hashmap_u64_reserve(m, m->count_ + 1u);
    if (r != LNV_OK) return r;
    lnv_hm_insert_new_(m, key, value);
    return LNV_OK;
}

bool lnv_hashmap_u64_get(const LnvHashMapU64 *m, uint64_t key, uint64_t *out_value)
{
    size_t i = lnv_hm_find_(m, key);
    if (i == SIZE_MAX) return false;
    if (out_value != NULL) *out_value = m->values_[i];
    return true;
}

bool lnv_hashmap_u64_remove(LnvHashMapU64 *m, uint64_t key, uint64_t *out_value)
{
    size_t mask, i, next;
    i = lnv_hm_find_(m, key);
    if (i == SIZE_MAX) return false;
    if (out_value != NULL) *out_value = m->values_[i];
    mask = m->capacity_ - 1u;
    /* backward-shift deletion */
    for (;;) {
        next = (i + 1u) & mask;
        if (m->dist_[next] <= 1u) {
            m->dist_[i] = 0;
            break;
        }
        m->keys_[i] = m->keys_[next];
        m->values_[i] = m->values_[next];
        m->dist_[i] = m->dist_[next] - 1u;
        i = next;
    }
    m->count_--;
    return true;
}

size_t lnv_hashmap_u64_count(const LnvHashMapU64 *m)
{
    return m->count_;
}

bool lnv_hashmap_u64_next(const LnvHashMapU64 *m, size_t *cursor, uint64_t *out_key, uint64_t *out_value)
{
    while (*cursor < m->capacity_) {
        size_t i = (*cursor)++;
        if (m->dist_[i] != 0) {
            if (out_key != NULL) *out_key = m->keys_[i];
            if (out_value != NULL) *out_value = m->values_[i];
            return true;
        }
    }
    return false;
}

/* ==== SPSC ring ==================================================================== */

LnvResult lnv_spsc_ring_init(LnvSpscRing *r, const LnvAllocator *allocator, size_t elem_size, size_t capacity)
{
    size_t cap;
    LNV_VERIFY_ARG(r != NULL && elem_size > 0 && capacity > 0);
    LNV_VERIFY_ARG(allocator == NULL || (allocator->size >= LNV_ALLOCATOR_SIZE_1_0
                                         && allocator->alloc != NULL && allocator->free != NULL));
    memset(r, 0, sizeof(*r));
    cap = lnv_next_pow2_size(capacity);
    if (cap == 0) return LNV_ERR_OVERFLOW;
    r->allocator = allocator != NULL ? allocator : lnv_default_allocator();
    r->buffer_ = (unsigned char *)lnv_alloc_array(r->allocator, cap, elem_size, LNV_DEFAULT_ALIGN);
    if (r->buffer_ == NULL) return LNV_ERR_OUT_OF_MEMORY;
    r->elem_size_ = elem_size;
    r->mask_ = cap - 1u;
    return LNV_OK;
}

void lnv_spsc_ring_destroy(LnvSpscRing *r)
{
    if (r == NULL) return;
    if (r->buffer_ != NULL) lnv_free(r->allocator, r->buffer_, (r->mask_ + 1u) * r->elem_size_, LNV_DEFAULT_ALIGN);
    r->buffer_ = NULL;
}

bool lnv_spsc_ring_push(LnvSpscRing *r, const void *elem)
{
    uint64_t tail = lnv_atomic_load_u64(&r->tail_, LNV_ORDER_RELAXED);
    uint64_t head = lnv_atomic_load_u64(&r->head_, LNV_ORDER_ACQUIRE);
    if (tail - head > r->mask_) return false;
    memcpy(r->buffer_ + (size_t)(tail & r->mask_) * r->elem_size_, elem, r->elem_size_);
    lnv_atomic_store_u64(&r->tail_, tail + 1u, LNV_ORDER_RELEASE);
    return true;
}

bool lnv_spsc_ring_pop(LnvSpscRing *r, void *out_elem)
{
    uint64_t head = lnv_atomic_load_u64(&r->head_, LNV_ORDER_RELAXED);
    uint64_t tail = lnv_atomic_load_u64(&r->tail_, LNV_ORDER_ACQUIRE);
    if (head == tail) return false;
    memcpy(out_elem, r->buffer_ + (size_t)(head & r->mask_) * r->elem_size_, r->elem_size_);
    lnv_atomic_store_u64(&r->head_, head + 1u, LNV_ORDER_RELEASE);
    return true;
}

size_t lnv_spsc_ring_count(LnvSpscRing *r)
{
    /* Head first: the tail loaded afterwards is at least the head, whichever thread calls this.
     * Loaded the other way round, a third thread could see the consumer pop past the tail it had
     * read, and tail - head wrapped. The producer may push past the loaded head meanwhile, so clamp. */
    uint64_t head = lnv_atomic_load_u64(&r->head_, LNV_ORDER_ACQUIRE);
    uint64_t tail = lnv_atomic_load_u64(&r->tail_, LNV_ORDER_ACQUIRE);
    uint64_t n = tail - head;
    return n > (uint64_t)r->mask_ + 1u ? r->mask_ + 1u : (size_t)n;
}

size_t lnv_spsc_ring_capacity(const LnvSpscRing *r)
{
    return r->mask_ + 1u;
}

/* ==== Bounded MPMC queue ============================================================ */

static LnvAtomicU64 *lnv_mpmc_seq_(const LnvMpmcQueue *q, size_t i)
{
    return (LnvAtomicU64 *)(void *)(q->cells_ + i * q->cell_stride_);
}

LnvResult lnv_mpmc_queue_init(LnvMpmcQueue *q, const LnvAllocator *allocator, size_t elem_size, size_t capacity)
{
    size_t cap, stride, i;
    LNV_VERIFY_ARG(q != NULL && elem_size > 0 && capacity > 0);
    LNV_VERIFY_ARG(allocator == NULL || (allocator->size >= LNV_ALLOCATOR_SIZE_1_0
                                         && allocator->alloc != NULL && allocator->free != NULL));
    memset(q, 0, sizeof(*q));
    cap = lnv_next_pow2_size(capacity < 2u ? 2u : capacity);
    if (cap == 0) return LNV_ERR_OVERFLOW;
    if (lnv_add_overflow_size(sizeof(LnvAtomicU64), elem_size, &stride) || lnv_align_up_size(stride, 8u, &stride)) {
        return LNV_ERR_OVERFLOW;
    }
    q->allocator = allocator != NULL ? allocator : lnv_default_allocator();
    q->cells_ = (unsigned char *)lnv_alloc_array(q->allocator, cap, stride, LNV_DEFAULT_ALIGN);
    if (q->cells_ == NULL) return LNV_ERR_OUT_OF_MEMORY;
    q->cell_stride_ = stride;
    q->elem_size_ = elem_size;
    q->mask_ = cap - 1u;
    for (i = 0; i < cap; ++i) lnv_atomic_store_u64(lnv_mpmc_seq_(q, i), (uint64_t)i, LNV_ORDER_RELAXED);
    lnv_atomic_thread_fence(LNV_ORDER_RELEASE);
    return LNV_OK;
}

void lnv_mpmc_queue_destroy(LnvMpmcQueue *q)
{
    if (q == NULL) return;
    if (q->cells_ != NULL) lnv_free(q->allocator, q->cells_, (q->mask_ + 1u) * q->cell_stride_, LNV_DEFAULT_ALIGN);
    q->cells_ = NULL;
}

bool lnv_mpmc_queue_push(LnvMpmcQueue *q, const void *elem)
{
    uint64_t pos = lnv_atomic_load_u64(&q->enqueue_pos_, LNV_ORDER_RELAXED);
    LnvAtomicU64 *seq;
    for (;;) {
        uint64_t s;
        int64_t diff;
        seq = lnv_mpmc_seq_(q, (size_t)(pos & q->mask_));
        s = lnv_atomic_load_u64(seq, LNV_ORDER_ACQUIRE);
        diff = (int64_t)(s - pos);
        if (diff == 0) {
            if (lnv_atomic_cas_u64(&q->enqueue_pos_, &pos, pos + 1u, LNV_ORDER_RELAXED)) break;
        } else if (diff < 0) {
            return false;   /* full */
        } else {
            pos = lnv_atomic_load_u64(&q->enqueue_pos_, LNV_ORDER_RELAXED);
        }
    }
    memcpy((unsigned char *)seq + sizeof(LnvAtomicU64), elem, q->elem_size_);
    lnv_atomic_store_u64(seq, pos + 1u, LNV_ORDER_RELEASE);
    return true;
}

bool lnv_mpmc_queue_pop(LnvMpmcQueue *q, void *out_elem)
{
    uint64_t pos = lnv_atomic_load_u64(&q->dequeue_pos_, LNV_ORDER_RELAXED);
    LnvAtomicU64 *seq;
    for (;;) {
        uint64_t s;
        int64_t diff;
        seq = lnv_mpmc_seq_(q, (size_t)(pos & q->mask_));
        s = lnv_atomic_load_u64(seq, LNV_ORDER_ACQUIRE);
        diff = (int64_t)(s - (pos + 1u));
        if (diff == 0) {
            if (lnv_atomic_cas_u64(&q->dequeue_pos_, &pos, pos + 1u, LNV_ORDER_RELAXED)) break;
        } else if (diff < 0) {
            return false;   /* empty */
        } else {
            pos = lnv_atomic_load_u64(&q->dequeue_pos_, LNV_ORDER_RELAXED);
        }
    }
    memcpy(out_elem, (unsigned char *)seq + sizeof(LnvAtomicU64), q->elem_size_);
    lnv_atomic_store_u64(seq, pos + q->mask_ + 1u, LNV_ORDER_RELEASE);
    return true;
}
