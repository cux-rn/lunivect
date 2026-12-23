/*
 * Tests: vec, hash map, SPSC ring, MPMC queue.
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lunivect/core.h"

#include <string.h>

static void test_vec_ops(void)
{
    LnvVec v;
    int x, i, *e;
    lnv_vec_init(&v, NULL, sizeof(int), LNV_ALIGNOF(int));
    for (i = 0; i < 100; ++i) LNV_CHECK_OK(lnv_vec_push(&v, &i));
    LNV_CHECK_EQ_U64(v.count, 100);
    x = -1;
    LNV_CHECK_OK(lnv_vec_insert(&v, 0, &x));
    LNV_CHECK_EQ_INT(*LNV_VEC_AT(&v, int, 0), -1);
    LNV_CHECK_EQ_INT(*LNV_VEC_AT(&v, int, 1), 0);
    lnv_vec_remove(&v, 0);
    LNV_CHECK_EQ_INT(*LNV_VEC_AT(&v, int, 0), 0);
    lnv_vec_swap_remove(&v, 0);
    LNV_CHECK_EQ_INT(*LNV_VEC_AT(&v, int, 0), 99);
    LNV_CHECK_EQ_U64(v.count, 99);
    LNV_CHECK(lnv_vec_pop(&v, &x));
    LNV_CHECK_EQ_INT(x, 98);
    LNV_CHECK_OK(lnv_vec_resize(&v, 200));
    LNV_CHECK_EQ_INT(*LNV_VEC_AT(&v, int, 150), 0);   /* zero-filled */
    LNV_CHECK_OK(lnv_vec_emplace(&v, (void **)&e));
    LNV_CHECK(*e == 0 && v.count == 201);
    LNV_CHECK_EQ_INT(lnv_vec_insert(&v, 500, &x), LNV_ERR_INVALID_ARGUMENT);
    lnv_vec_clear(&v);
    LNV_CHECK(!lnv_vec_pop(&v, NULL));
    lnv_vec_destroy(&v);
}

static void test_vec_oom_keeps_contents(void)
{
    LnvTrackingAllocator t;
    LnvVec v;
    int i;
    LnvResult r = LNV_OK;
    LNV_CHECK_OK(lnv_tracking_allocator_init(&t, NULL));
    lnv_vec_init(&v, &t.iface, sizeof(int), LNV_ALIGNOF(int));
    lnv_tracking_allocator_fail_after(&t, 3);
    for (i = 0; i < 1000 && r == LNV_OK; ++i) r = lnv_vec_push(&v, &i);
    LNV_CHECK_EQ_INT(r, LNV_ERR_OUT_OF_MEMORY);
    for (i = 0; i < (int)v.count; ++i) LNV_CHECK_EQ_INT(*LNV_VEC_AT(&v, int, i), i);
    lnv_tracking_allocator_fail_after(&t, -1);
    lnv_vec_destroy(&v);
    LNV_CHECK_EQ_U64(lnv_tracking_allocator_report(&t, NULL, NULL), 0);
    lnv_tracking_allocator_destroy(&t);
}

/* Overwrites what it frees, so that a read of a freed block gives a wrong value and not the old one by luck. */
static void *vec_poison_alloc_(void *user, size_t size, size_t align)
{
    (void)user;
    return lnv_alloc(lnv_default_allocator(), size, align);
}
static void vec_poison_free_(void *user, void *ptr, size_t size, size_t align)
{
    (void)user;
    if (ptr != NULL) memset(ptr, 0xEE, size);
    lnv_free(lnv_default_allocator(), ptr, size, align);
}
static void *vec_poison_realloc_(void *user, void *ptr, size_t old_size, size_t new_size, size_t align)
{
    void *p = vec_poison_alloc_(user, new_size, align);
    if (p == NULL) return NULL;
    memcpy(p, ptr, old_size < new_size ? old_size : new_size);
    vec_poison_free_(user, ptr, old_size, align);
    return p;
}

/* [KI-381] What is added may lie in the array itself, also when the array has to move for it. */
static void test_vec_adds_its_own_elements(void)
{
    LnvAllocator a;
    LnvVec v;
    int i;
    memset(&a, 0, sizeof(a));
    a.size = (uint32_t)sizeof(a);
    a.alloc = vec_poison_alloc_;
    a.realloc = vec_poison_realloc_;
    a.free = vec_poison_free_;
    lnv_vec_init(&v, &a, sizeof(int), LNV_ALIGNOF(int));

    for (i = 0; i < 4; ++i) LNV_CHECK_OK(lnv_vec_push(&v, &i));
    LNV_REQUIRE(v.count == v.capacity);
    LNV_CHECK_OK(lnv_vec_push(&v, lnv_vec_at(&v, 1)));                /* 0 1 2 3 1 */
    LNV_CHECK_EQ_INT(*LNV_VEC_AT(&v, int, 4), 1);
    LNV_CHECK_OK(lnv_vec_push_n(&v, lnv_vec_at(&v, 1), 3u));          /* 0 1 2 3 1 1 2 3 */
    LNV_REQUIRE(v.count == 8u);
    for (i = 0; i < 3; ++i) LNV_CHECK_EQ_INT(*LNV_VEC_AT(&v, int, 5 + i), 1 + i);

    /* One before the place, the one at the place, one after it; with room and without. */
    for (i = 0; i < 40; ++i) {
        const size_t at = v.count / 2u;
        const size_t from = at + (size_t)(i % 3) - 1u;
        int want, x = 100 + i;
        LNV_CHECK_OK(lnv_vec_push(&v, &x));
        want = *LNV_VEC_AT(&v, int, from);
        LNV_CHECK_OK(lnv_vec_insert(&v, at, lnv_vec_at(&v, from)));
        LNV_CHECK_EQ_INT(*LNV_VEC_AT(&v, int, at), want);
        LNV_CHECK_EQ_INT(*LNV_VEC_AT(&v, int, v.count - 1u), x);
    }
    lnv_vec_destroy(&v);

    /* Every element to every place of 0 1 2 3, first with room for one more and then without. */
    for (i = 0; i < 2 * 4 * 5; ++i) {
        const int from = i / 2 % 4, at = i / 2 / 4;
        int k;
        lnv_vec_init(&v, &a, sizeof(int), LNV_ALIGNOF(int));
        if (i % 2 == 0) LNV_CHECK_OK(lnv_vec_reserve(&v, 8u));
        for (k = 0; k < 4; ++k) LNV_CHECK_OK(lnv_vec_push(&v, &k));
        LNV_REQUIRE((v.count == v.capacity) == (i % 2 != 0));
        LNV_CHECK_OK(lnv_vec_insert(&v, (size_t)at, lnv_vec_at(&v, (size_t)from)));
        LNV_REQUIRE(v.count == 5u);
        for (k = 0; k < 5; ++k) LNV_CHECK_EQ_INT(*LNV_VEC_AT(&v, int, k), k < at ? k : (k == at ? from : k - 1));
        lnv_vec_destroy(&v);
    }
}

/* xorshift for deterministic pseudo-random keys */
static uint64_t rng_next(uint64_t *s)
{
    uint64_t x = *s;
    x ^= x << 13; x ^= x >> 7; x ^= x << 17;
    return *s = x;
}

/* Random set/remove against a direct-mapped reference over a 16-bit key space. */
static void test_hashmap_against_reference(void)
{
    enum { KEYS = 65536, OPS = 300000 };
    static uint64_t ref_val[KEYS];
    static unsigned char ref_present[KEYS];
    LnvHashMapU64 m;
    uint64_t seed = 0x1234567u, k, v;
    size_t i, ref_count = 0, cursor = 0, iterated = 0;
    lnv_hashmap_u64_init(&m, NULL);
    memset(ref_present, 0, sizeof(ref_present));
    for (i = 0; i < OPS; ++i) {
        uint64_t r = rng_next(&seed);
        k = (r >> 8) & 0xFFFFu;
        if ((r & 3u) != 0u) {   /* 3/4 set, 1/4 remove */
            LNV_CHECK_OK(lnv_hashmap_u64_set(&m, k, i));
            if (!ref_present[k]) ref_count++;
            ref_present[k] = 1;
            ref_val[k] = i;
        } else {
            bool removed = lnv_hashmap_u64_remove(&m, k, &v);
            LNV_CHECK(removed == (ref_present[k] != 0));
            if (removed) { LNV_CHECK_EQ_U64(v, ref_val[k]); ref_count--; }
            ref_present[k] = 0;
        }
    }
    LNV_CHECK_EQ_U64(lnv_hashmap_u64_count(&m), ref_count);
    for (k = 0; k < KEYS; ++k) {
        bool found = lnv_hashmap_u64_get(&m, k, &v);
        LNV_CHECK(found == (ref_present[k] != 0));
        if (found && v != ref_val[k]) LNV_CHECK_EQ_U64(v, ref_val[k]);
    }
    while (lnv_hashmap_u64_next(&m, &cursor, &k, &v)) {
        iterated++;
        LNV_CHECK(k < KEYS && ref_present[k] && ref_val[k] == v);
    }
    LNV_CHECK_EQ_U64(iterated, ref_count);
    lnv_hashmap_u64_destroy(&m);
}

static void test_hashmap_exact(void)
{
    LnvHashMapU64 m;
    uint64_t i, v;
    lnv_hashmap_u64_init(&m, NULL);
    for (i = 0; i < 50000; ++i) LNV_CHECK_OK(lnv_hashmap_u64_set(&m, i * 7919u, i));
    LNV_CHECK_EQ_U64(lnv_hashmap_u64_count(&m), 50000);
    for (i = 0; i < 50000; ++i) {
        LNV_CHECK(lnv_hashmap_u64_get(&m, i * 7919u, &v));
        LNV_CHECK_EQ_U64(v, i);
    }
    LNV_CHECK(!lnv_hashmap_u64_get(&m, 1, &v));
    for (i = 0; i < 50000; i += 2) LNV_CHECK(lnv_hashmap_u64_remove(&m, i * 7919u, &v) && v == i);
    for (i = 0; i < 50000; ++i) LNV_CHECK(lnv_hashmap_u64_get(&m, i * 7919u, NULL) == ((i & 1u) == 1u));
    LNV_CHECK_OK(lnv_hashmap_u64_set(&m, 7919u, 42));   /* overwrite */
    LNV_CHECK(lnv_hashmap_u64_get(&m, 7919u, &v) && v == 42);
    LNV_CHECK_EQ_U64(lnv_hashmap_u64_count(&m), 25000);
    lnv_hashmap_u64_clear(&m);
    LNV_CHECK_EQ_U64(lnv_hashmap_u64_count(&m), 0);
    LNV_CHECK(!lnv_hashmap_u64_get(&m, 7919u, NULL));
    lnv_hashmap_u64_destroy(&m);
}

static void test_hashmap_oom_unchanged(void)
{
    LnvTrackingAllocator t;
    LnvHashMapU64 m;
    uint64_t i, n = 0;
    LnvResult r = LNV_OK;
    LNV_CHECK_OK(lnv_tracking_allocator_init(&t, NULL));
    lnv_hashmap_u64_init(&m, &t.iface);
    lnv_tracking_allocator_fail_after(&t, 7);
    for (i = 0; i < 100000 && r == LNV_OK; ++i) {
        r = lnv_hashmap_u64_set(&m, i, i + 1);
        if (r == LNV_OK) n++;
    }
    LNV_CHECK_EQ_INT(r, LNV_ERR_OUT_OF_MEMORY);
    LNV_CHECK_EQ_U64(lnv_hashmap_u64_count(&m), n);
    for (i = 0; i < n; ++i) {
        uint64_t v;
        LNV_CHECK(lnv_hashmap_u64_get(&m, i, &v) && v == i + 1);
    }
    lnv_tracking_allocator_fail_after(&t, -1);
    lnv_hashmap_u64_destroy(&m);
    LNV_CHECK_EQ_U64(lnv_tracking_allocator_report(&t, NULL, NULL), 0);
    lnv_tracking_allocator_destroy(&t);
}

/* ---- queues ------------------------------------------------------------------------ */

enum { QUEUE_ITEMS = 200000 };

typedef struct SpscCtx { LnvSpscRing ring; } SpscCtx;

static void spsc_producer(void *user)
{
    SpscCtx *c = (SpscCtx *)user;
    uint64_t i;
    for (i = 1; i <= QUEUE_ITEMS; ++i) {
        while (!lnv_spsc_ring_push(&c->ring, &i)) lnv_cpu_relax();
    }
}

static void test_spsc_threads(void)
{
    SpscCtx c;
    LnvThread *t;
    uint64_t expected = 1, v;
    LNV_CHECK_OK(lnv_spsc_ring_init(&c.ring, NULL, sizeof(uint64_t), 100));
    LNV_CHECK_EQ_U64(lnv_spsc_ring_capacity(&c.ring), 128);
    LNV_CHECK(!lnv_spsc_ring_pop(&c.ring, &v));
    LNV_CHECK_OK(lnv_thread_create(NULL, spsc_producer, &c, "spsc-producer", &t));
    while (expected <= QUEUE_ITEMS) {
        if (lnv_spsc_ring_pop(&c.ring, &v)) {
            if (v != expected) { LNV_CHECK_EQ_U64(v, expected); break; }
            expected++;
        } else {
            lnv_cpu_relax();
        }
    }
    lnv_thread_join(t);
    LNV_CHECK_EQ_U64(lnv_spsc_ring_count(&c.ring), 0);
    lnv_spsc_ring_destroy(&c.ring);
}

/* lnv_spsc_ring_count from a third thread: between its two loads the consumer can pop past the
 * tail it read first; tail - head then wrapped to almost 2^64. */
typedef struct SpscCountCtx {
    LnvSpscRing ring;
    LnvAtomicU32 done;
    size_t max_seen;
} SpscCountCtx;

static void spsc_count_producer(void *user)
{
    SpscCountCtx *c = (SpscCountCtx *)user;
    uint64_t i;
    for (i = 1; i <= QUEUE_ITEMS * 5u; ++i) {
        while (!lnv_spsc_ring_push(&c->ring, &i)) lnv_cpu_relax();
    }
}

static void spsc_count_observer(void *user)
{
    SpscCountCtx *c = (SpscCountCtx *)user;
    while (lnv_atomic_load_u32(&c->done, LNV_ORDER_ACQUIRE) == 0u) {
        size_t n = lnv_spsc_ring_count(&c->ring);
        if (n > c->max_seen) c->max_seen = n;
    }
}

static void test_spsc_count_observer(void)
{
    SpscCountCtx c;
    LnvThread *producer, *observer;
    uint64_t v, got = 0;
    memset(&c, 0, sizeof(c));
    LNV_CHECK_OK(lnv_spsc_ring_init(&c.ring, NULL, sizeof(uint64_t), 2));
    LNV_CHECK_OK(lnv_thread_create(NULL, spsc_count_observer, &c, "spsc-observer", &observer));
    LNV_CHECK_OK(lnv_thread_create(NULL, spsc_count_producer, &c, "spsc-producer", &producer));
    while (got < QUEUE_ITEMS * 5u) {
        if (lnv_spsc_ring_pop(&c.ring, &v)) {
            got++;
        } else {
            lnv_cpu_relax();
        }
    }
    lnv_thread_join(producer);
    lnv_atomic_store_u32(&c.done, 1u, LNV_ORDER_RELEASE);
    lnv_thread_join(observer);
    if (c.max_seen > lnv_spsc_ring_capacity(&c.ring)) {
        lnv_test_failf(__FILE__, __LINE__, "lnv_spsc_ring_count returned %llu for a ring of %llu",
                       (unsigned long long)c.max_seen, (unsigned long long)lnv_spsc_ring_capacity(&c.ring));
    }
    lnv_spsc_ring_destroy(&c.ring);
}

typedef struct MpmcCtx {
    LnvMpmcQueue q;
    LnvAtomicU64 consumed_sum;
    LnvAtomicU64 consumed_count;
    uint64_t base;
} MpmcCtx;

typedef struct MpmcProducerArg { MpmcCtx *c; uint64_t base; } MpmcProducerArg;

static void mpmc_producer(void *user)
{
    MpmcProducerArg *a = (MpmcProducerArg *)user;
    uint64_t i;
    for (i = 0; i < QUEUE_ITEMS / 4; ++i) {
        uint64_t v = a->base + i;
        while (!lnv_mpmc_queue_push(&a->c->q, &v)) lnv_thread_yield();
    }
}

static void mpmc_consumer(void *user)
{
    MpmcCtx *c = (MpmcCtx *)user;
    uint64_t v;
    while (lnv_atomic_load_u64(&c->consumed_count, LNV_ORDER_RELAXED) < QUEUE_ITEMS) {
        if (lnv_mpmc_queue_pop(&c->q, &v)) {
            (void)lnv_atomic_fetch_add_u64(&c->consumed_sum, v, LNV_ORDER_RELAXED);
            (void)lnv_atomic_fetch_add_u64(&c->consumed_count, 1, LNV_ORDER_RELAXED);
        } else {
            lnv_thread_yield();
        }
    }
}

static void test_mpmc_threads(void)
{
    MpmcCtx c;
    MpmcProducerArg args[4];
    LnvThread *threads[6];
    uint64_t expected_sum = 0, i;
    int k;
    memset(&c, 0, sizeof(c));
    LNV_CHECK_OK(lnv_mpmc_queue_init(&c.q, NULL, sizeof(uint64_t), 64));
    for (k = 0; k < 4; ++k) {
        args[k].c = &c;
        args[k].base = (uint64_t)k * 1000000u;
        for (i = 0; i < QUEUE_ITEMS / 4; ++i) expected_sum += args[k].base + i;
        LNV_CHECK_OK(lnv_thread_create(NULL, mpmc_producer, &args[k], "mpmc-producer", &threads[k]));
    }
    LNV_CHECK_OK(lnv_thread_create(NULL, mpmc_consumer, &c, "mpmc-consumer", &threads[4]));
    LNV_CHECK_OK(lnv_thread_create(NULL, mpmc_consumer, &c, "mpmc-consumer", &threads[5]));
    for (k = 0; k < 6; ++k) lnv_thread_join(threads[k]);
    LNV_CHECK_EQ_U64(lnv_atomic_load_u64(&c.consumed_count, LNV_ORDER_RELAXED), QUEUE_ITEMS);
    LNV_CHECK_EQ_U64(lnv_atomic_load_u64(&c.consumed_sum, LNV_ORDER_RELAXED), expected_sum);
    lnv_mpmc_queue_destroy(&c.q);
}

static void test_mpmc_full_empty(void)
{
    LnvMpmcQueue q;
    uint32_t i, v;
    LNV_CHECK_OK(lnv_mpmc_queue_init(&q, NULL, sizeof(uint32_t), 4));
    for (i = 0; i < 4; ++i) LNV_CHECK(lnv_mpmc_queue_push(&q, &i));
    LNV_CHECK(!lnv_mpmc_queue_push(&q, &i));
    for (i = 0; i < 4; ++i) LNV_CHECK(lnv_mpmc_queue_pop(&q, &v) && v == i);
    LNV_CHECK(!lnv_mpmc_queue_pop(&q, &v));
    lnv_mpmc_queue_destroy(&q);
}

/* [28#36] Public LnvResult APIs in Core must validate NULL pointers and zero *out_* on every failure path. */
static void test_qa_out_params_zeroed_on_failure(void)
{
    LnvVec v;
    void *elem = (void *)(uintptr_t)0xDEADu;
    LnvStrIntern intern;
    uint32_t sid = 0xCAFEu;
    uint64_t handle = 0xBEEFu;
    void *payload = (void *)(uintptr_t)0xFEEDu;
    char buf[32];
    size_t olen = 99u;
    void *fdata = (void *)(uintptr_t)0x1234u;
    size_t fsz = 88u;
    LnvPakEntryInfo pinfo;
    LnvThread *th = (LnvThread *)(uintptr_t)0x5678u;

    lnv_vec_init(&v, NULL, sizeof(int), LNV_ALIGNOF(int));
    LNV_CHECK_EQ_INT(lnv_vec_emplace(&v, NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_vec_emplace(NULL, &elem), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(elem == NULL);
    lnv_vec_destroy(&v);

    lnv_str_intern_init(&intern, NULL, 0u);
    LNV_CHECK_EQ_INT(lnv_str_intern(&intern, LNV_STR("abc"), NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_str_intern(NULL, LNV_STR("abc"), &sid), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_U64(sid, 0u);
    sid = 0xCAFEu;
    LNV_CHECK_EQ_INT(lnv_str_intern(&intern, lnv_str_make(NULL, 3u), &sid), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_U64(sid, 0u);
    lnv_str_intern_destroy(&intern);

    LNV_CHECK_EQ_INT(lnv_handle_table_create(NULL, &handle, &payload), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_U64(handle, LNV_HANDLE_NULL);
    LNV_CHECK(payload == NULL);

    LNV_CHECK_EQ_INT(lnv_path_normalize(NULL, 3u, buf, sizeof(buf), &olen), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_U64(olen, 0u);
    olen = 77u;
    LNV_CHECK_EQ_INT(lnv_res_uri_to_path(NULL, 6u, buf, sizeof(buf), &olen), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_U64(olen, 0u);

    LNV_CHECK_EQ_INT(lnv_fs_read_all(NULL, "missing", NULL, 64u, &fdata, &fsz), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(fdata == NULL);
    LNV_CHECK_EQ_U64(fsz, 0u);

    memset(&pinfo, 0xAA, sizeof(pinfo));
    LNV_CHECK_EQ_INT(lnv_pak_entry_info(NULL, 0u, &pinfo), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(pinfo.path == NULL && pinfo.unpacked_size == 0u && pinfo.path_len == 0u);

    LNV_CHECK_EQ_INT(lnv_thread_create(NULL, NULL, NULL, "bad", &th), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(th == NULL);
}

LNV_TEST_SUITE(containers) = {
    {"containers.vec_ops", test_vec_ops},
    {"containers.vec_oom_keeps_contents", test_vec_oom_keeps_contents},
    {"containers.vec_adds_its_own_elements", test_vec_adds_its_own_elements},
    {"containers.hashmap_random_ops", test_hashmap_against_reference},
    {"containers.hashmap_exact", test_hashmap_exact},
    {"containers.hashmap_oom_unchanged", test_hashmap_oom_unchanged},
    {"containers.spsc_threads", test_spsc_threads},
    {"containers.spsc_count_observer", test_spsc_count_observer},
    {"containers.mpmc_threads", test_mpmc_threads},
    {"containers.mpmc_full_empty", test_mpmc_full_empty},
    {"containers.qa_out_params_zeroed_on_failure", test_qa_out_params_zeroed_on_failure},
};
LNV_TEST_SUITE_COUNT(containers);
