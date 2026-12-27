/*
 * Tests: base (results, version, overflow) and allocators.
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lunivect/core.h"

#include <setjmp.h>
#include <string.h>

/* ---- base ---------------------------------------------------------------------- */

static void test_result_names(void)
{
    static const LnvResult codes[] = {
#define X_(name, value, desc) name,
        LNV_RESULT_LIST(X_)
#undef X_
    };
    size_t i, j;
    for (i = 0; i < LNV_ARRAY_COUNT(codes); ++i) {
        const char *n = lnv_result_name(codes[i]);
        LNV_CHECK(strncmp(n, "LNV_", 4) == 0);
        LNV_CHECK(strcmp(n, "LNV_ERR_UNKNOWN") != 0);
        LNV_CHECK(lnv_result_description(codes[i])[0] != '\0');
        for (j = i + 1; j < LNV_ARRAY_COUNT(codes); ++j) LNV_CHECK(codes[i] != codes[j]);
    }
    LNV_CHECK(strcmp(lnv_result_name(LNV_OK), "LNV_OK") == 0);
    LNV_CHECK(strcmp(lnv_result_name(-9999), "LNV_ERR_UNKNOWN") == 0);
}

static void test_version(void)
{
    LNV_CHECK_EQ_U64(lnv_version(), LNV_VERSION);
    LNV_CHECK(strstr(lnv_build_info(), "Lunivect") != NULL);
}

static void test_overflow(void)
{
    size_t out;
    LNV_CHECK(!lnv_add_overflow_size(1, 2, &out) && out == 3);
    LNV_CHECK(lnv_add_overflow_size(SIZE_MAX, 1, &out) && out == 0);
    LNV_CHECK(!lnv_mul_overflow_size(0, SIZE_MAX, &out) && out == 0);
    LNV_CHECK(lnv_mul_overflow_size(SIZE_MAX / 2 + 1, 2, &out));
    LNV_CHECK(!lnv_align_up_size(17, 16, &out) && out == 32);
    LNV_CHECK(lnv_align_up_size(SIZE_MAX - 3, 16, &out));
    LNV_CHECK(lnv_is_pow2_size(64) && !lnv_is_pow2_size(0) && !lnv_is_pow2_size(12));
    LNV_CHECK_EQ_U64(lnv_next_pow2_size(17), 32);
    LNV_CHECK_EQ_U64(lnv_next_pow2_size(1), 1);
}

static void test_desc_has(void)
{
    LnvContextDesc d = lnv_context_desc_default();
    LNV_CHECK(LNV_DESC_HAS(&d, LnvContextDesc, flags));
    d.size = (uint32_t)offsetof(LnvContextDesc, flags);
    LNV_CHECK(!LNV_DESC_HAS(&d, LnvContextDesc, flags));
}

static void test_event_shared_types(void)
{
    /* LnvSystemCursor (moved from platform.h, RFC-0011) and LnvWindowHit live in core/event.h. */
    LnvSystemCursor cur = LNV_CURSOR_DEFAULT;
    LnvWindowHit hit = LNV_WINDOW_HIT_CLIENT;
    LNV_CHECK_EQ_U64(cur, 0u);
    LNV_CHECK_EQ_U64(LNV_CURSOR_TEXT, 1u);
    LNV_CHECK_EQ_U64(LNV_CURSOR_WAIT, 2u);
    LNV_CHECK_EQ_U64(LNV_CURSOR_CROSSHAIR, 3u);
    LNV_CHECK_EQ_U64(LNV_CURSOR_PROGRESS, 4u);
    LNV_CHECK_EQ_U64(LNV_CURSOR_RESIZE_NWSE, 5u);
    LNV_CHECK_EQ_U64(LNV_CURSOR_RESIZE_NESW, 6u);
    LNV_CHECK_EQ_U64(LNV_CURSOR_RESIZE_EW, 7u);
    LNV_CHECK_EQ_U64(LNV_CURSOR_RESIZE_NS, 8u);
    LNV_CHECK_EQ_U64(LNV_CURSOR_MOVE, 9u);
    LNV_CHECK_EQ_U64(LNV_CURSOR_NOT_ALLOWED, 10u);
    LNV_CHECK_EQ_U64(LNV_CURSOR_POINTER, 11u);
    LNV_CHECK_EQ_U64(LNV_CURSOR_HIDDEN, 12u);
    LNV_CHECK_EQ_U64(LNV_CURSOR_GRAB, 13u);
    LNV_CHECK_EQ_U64(LNV_CURSOR_GRABBING, 14u);
    LNV_CHECK_EQ_U64(LNV_CURSOR_COUNT, 15u);

    LNV_CHECK_EQ_U64(hit, 0u);
    LNV_CHECK_EQ_U64(LNV_WINDOW_HIT_CAPTION, 1u);
    LNV_CHECK_EQ_U64(LNV_WINDOW_HIT_MINIMIZE, 2u);
    LNV_CHECK_EQ_U64(LNV_WINDOW_HIT_MAXIMIZE, 3u);
    LNV_CHECK_EQ_U64(LNV_WINDOW_HIT_CLOSE, 4u);
}

/* 07-memory-and-lifetime §1: every destroy accepts NULL and returns, like free(NULL). */
static void test_destroy_accepts_null(void)
{
    lnv_vec_destroy(NULL);
    lnv_hashmap_u64_destroy(NULL);
    lnv_spsc_ring_destroy(NULL);
    lnv_mpmc_queue_destroy(NULL);
    lnv_arena_destroy(NULL);
    lnv_pool_destroy(NULL);
    lnv_handle_table_destroy(NULL);
    lnv_strbuf_destroy(NULL);
    lnv_str_intern_destroy(NULL);
    lnv_mutex_destroy(NULL);
    lnv_cond_destroy(NULL);
    lnv_semaphore_destroy(NULL);
    LNV_CHECK(true);
}

/* lnv_panic must hand each handler the user pointer installed with it, even while another thread
 * replaces the pair. The handlers jump back into the test instead of letting lnv_panic abort. */
static jmp_buf g_panic_jump;
static int g_panic_user_a;
static int g_panic_user_b;
static uint32_t g_panic_mismatches;
static LnvAtomicU32 g_panic_stop;

static void panic_handler_a(const char *file, int line, const char *message, void *user)
{
    LNV_UNUSED(file);
    LNV_UNUSED(line);
    LNV_UNUSED(message);
    if (user != &g_panic_user_a) g_panic_mismatches++;
    longjmp(g_panic_jump, 1);
}

static void panic_handler_b(const char *file, int line, const char *message, void *user)
{
    LNV_UNUSED(file);
    LNV_UNUSED(line);
    LNV_UNUSED(message);
    if (user != &g_panic_user_b) g_panic_mismatches++;
    longjmp(g_panic_jump, 1);
}

static void panic_handler_swapper(void *user)
{
    LNV_UNUSED(user);
    while (lnv_atomic_load_u32(&g_panic_stop, LNV_ORDER_ACQUIRE) == 0u) {
        lnv_set_panic_handler(panic_handler_a, &g_panic_user_a);
        lnv_set_panic_handler(panic_handler_b, &g_panic_user_b);
    }
}

static void test_panic_handler_pair(void)
{
    LnvThread *swapper = NULL;
    volatile uint32_t rounds = 0;
    int64_t deadline;
    g_panic_mismatches = 0;
    lnv_atomic_store_u32(&g_panic_stop, 0, LNV_ORDER_RELAXED);
    lnv_set_panic_handler(panic_handler_a, &g_panic_user_a);
    LNV_REQUIRE(lnv_thread_create(NULL, panic_handler_swapper, NULL, "panic-swap", &swapper) == LNV_OK);
    deadline = lnv_time_now_ns() + 200 * LNV_NS_PER_MS;
    while (lnv_time_now_ns() < deadline && g_panic_mismatches == 0) {
        if (setjmp(g_panic_jump) == 0) lnv_panic(__FILE__, __LINE__, "test panic");
        rounds = rounds + 1u;
    }
    lnv_atomic_store_u32(&g_panic_stop, 1, LNV_ORDER_RELEASE);
    lnv_thread_join(swapper);
    lnv_set_panic_handler(NULL, NULL);
    LNV_CHECK(rounds > 0u);
    LNV_CHECK_EQ_U64(g_panic_mismatches, 0);
}

LNV_TEST_SUITE(base) = {
    {"base.result_names", test_result_names},
    {"base.panic_handler_pair", test_panic_handler_pair},
    {"base.destroy_accepts_null", test_destroy_accepts_null},
    {"base.version", test_version},
    {"base.overflow", test_overflow},
    {"base.desc_has", test_desc_has},
    {"base.event_shared_types", test_event_shared_types},
};
LNV_TEST_SUITE_COUNT(base);

/* ---- alloc ---------------------------------------------------------------------- */

static void test_default_alignment(void)
{
    const LnvAllocator *a = lnv_default_allocator();
    size_t align;
    for (align = 1; align <= 4096; align *= 2) {
        unsigned char *p = (unsigned char *)lnv_alloc(a, 100, align);
        LNV_REQUIRE(p != NULL);
        LNV_CHECK(((uintptr_t)p & (align - 1u)) == 0);
        memset(p, 0xAB, 100);
        p = (unsigned char *)lnv_realloc(a, p, 100, 5000, align);
        LNV_REQUIRE(p != NULL);
        LNV_CHECK(((uintptr_t)p & (align - 1u)) == 0);
        LNV_CHECK(p[99] == 0xAB);
        lnv_free(a, p, 5000, align);
    }
    LNV_CHECK(lnv_alloc(a, 0, 16) == NULL);
    LNV_CHECK(lnv_alloc(a, 16, 3) == NULL);
    LNV_CHECK(lnv_alloc_array(a, SIZE_MAX / 2, 4, 4) == NULL);
}

typedef struct LeakCollect { size_t bytes; uint64_t count; } LeakCollect;
static void collect_leak(void *user, const void *ptr, size_t size, uint64_t seq)
{
    LeakCollect *c = (LeakCollect *)user;
    (void)ptr;
    (void)seq;
    c->bytes += size;
    c->count++;
}

static void test_tracking(void)
{
    LnvTrackingAllocator t;
    LnvAllocStats st;
    LeakCollect lc = {0, 0};
    void *a, *b;
    LNV_CHECK_OK(lnv_tracking_allocator_init(&t, NULL));
    a = lnv_alloc(&t.iface, 100, 16);
    b = lnv_alloc(&t.iface, 30, 256);
    LNV_REQUIRE(a != NULL && b != NULL);
    LNV_CHECK(((uintptr_t)b & 255u) == 0);
    lnv_tracking_allocator_stats(&t, &st);
    LNV_CHECK_EQ_U64(st.live_bytes, 130);
    LNV_CHECK_EQ_U64(st.live_count, 2);
    a = lnv_realloc(&t.iface, a, 100, 1000, 16);
    LNV_REQUIRE(a != NULL);
    lnv_tracking_allocator_stats(&t, &st);
    LNV_CHECK_EQ_U64(st.live_bytes, 1030);
    LNV_CHECK_EQ_U64(st.peak_bytes, 1130);
    lnv_free(&t.iface, a, 1000, 16);
    LNV_CHECK_EQ_U64(lnv_tracking_allocator_report(&t, collect_leak, &lc), 1);
    LNV_CHECK_EQ_U64(lc.bytes, 30);
    lnv_free(&t.iface, b, 30, 256);
    LNV_CHECK_EQ_U64(lnv_tracking_allocator_report(&t, NULL, NULL), 0);
    lnv_tracking_allocator_destroy(&t);
}

static void test_tracking_fail_injection(void)
{
    LnvTrackingAllocator t;
    LnvAllocStats st;
    void *p[3];
    LNV_CHECK_OK(lnv_tracking_allocator_init(&t, NULL));
    lnv_tracking_allocator_fail_after(&t, 2);
    p[0] = lnv_alloc(&t.iface, 8, 8);
    p[1] = lnv_alloc(&t.iface, 8, 8);
    p[2] = lnv_alloc(&t.iface, 8, 8);
    LNV_CHECK(p[0] != NULL && p[1] != NULL && p[2] == NULL);
    lnv_tracking_allocator_stats(&t, &st);
    LNV_CHECK_EQ_U64(st.failed_count, 1);
    lnv_tracking_allocator_fail_after(&t, -1);
    p[2] = lnv_alloc(&t.iface, 8, 8);
    LNV_CHECK(p[2] != NULL);
    lnv_free(&t.iface, p[0], 8, 8);
    lnv_free(&t.iface, p[1], 8, 8);
    lnv_free(&t.iface, p[2], 8, 8);
    lnv_tracking_allocator_destroy(&t);
}

/* The report callback may use the allocator it reports on (a log sink that allocates, a stats read). */
typedef struct ReentrantReport {
    LnvTrackingAllocator *t;
    uint64_t calls;
    uint64_t size_sum;
    bool alloc_ok;
} ReentrantReport;

static void reentrant_leak(void *user, const void *ptr, size_t size, uint64_t sequence)
{
    ReentrantReport *rr = (ReentrantReport *)user;
    LnvAllocStats st;
    void *p;
    LNV_UNUSED(ptr);
    LNV_UNUSED(sequence);
    rr->calls++;
    rr->size_sum += size;
    lnv_tracking_allocator_stats(rr->t, &st);
    p = lnv_alloc(&rr->t->iface, 24, 8);
    if (p == NULL) rr->alloc_ok = false;
    lnv_free(&rr->t->iface, p, 24, 8);
}

static void test_tracking_report_reentrant(void)
{
    enum { BLOCKS = 150 };
    LnvTrackingAllocator t;
    ReentrantReport rr;
    void *blocks[BLOCKS];
    uint64_t expected_sum = 0;
    int i;
    LNV_REQUIRE(lnv_tracking_allocator_init(&t, NULL) == LNV_OK);
    for (i = 0; i < BLOCKS; ++i) {
        blocks[i] = lnv_alloc(&t.iface, (size_t)i + 1u, 8);
        LNV_REQUIRE(blocks[i] != NULL);
        expected_sum += (uint64_t)i + 1u;
    }
    memset(&rr, 0, sizeof(rr));
    rr.t = &t;
    rr.alloc_ok = true;
    LNV_CHECK_EQ_U64(lnv_tracking_allocator_report(&t, reentrant_leak, &rr), BLOCKS);
    LNV_CHECK_EQ_U64(rr.calls, BLOCKS);
    LNV_CHECK_EQ_U64(rr.size_sum, expected_sum);
    LNV_CHECK(rr.alloc_ok);
    for (i = 0; i < BLOCKS; ++i) lnv_free(&t.iface, blocks[i], (size_t)i + 1u, 8);
    LNV_CHECK_EQ_U64(lnv_tracking_allocator_report(&t, NULL, NULL), 0);
    lnv_tracking_allocator_destroy(&t);
}

/* Parent allocator that holds the first caller until a second caller arrives (or 300 ms pass), so two
 * allocations through the tracking allocator overlap deterministically. */
static LnvAtomicU32 g_gate_armed;
static LnvAtomicU32 g_gate_entered;

static void *gate_alloc(void *user, size_t size, size_t align)
{
    int64_t deadline = lnv_time_now_ns() + 300 * LNV_NS_PER_MS;
    LNV_UNUSED(user);
    if (lnv_atomic_load_u32(&g_gate_armed, LNV_ORDER_ACQUIRE) == 0u) {
        return lnv_default_allocator()->alloc(lnv_default_allocator()->user, size, align);
    }
    (void)lnv_atomic_fetch_add_u32(&g_gate_entered, 1, LNV_ORDER_ACQ_REL);
    while (lnv_atomic_load_u32(&g_gate_entered, LNV_ORDER_ACQUIRE) < 2u && lnv_time_now_ns() < deadline) {
        lnv_thread_yield();
    }
    return lnv_default_allocator()->alloc(lnv_default_allocator()->user, size, align);
}

static void gate_free(void *user, void *ptr, size_t size, size_t align)
{
    LNV_UNUSED(user);
    lnv_default_allocator()->free(lnv_default_allocator()->user, ptr, size, align);
}

static void *gate_realloc(void *user, void *ptr, size_t old_size, size_t new_size, size_t align)
{
    LNV_UNUSED(user);
    return lnv_default_allocator()->realloc(lnv_default_allocator()->user, ptr, old_size, new_size, align);
}

typedef struct GateAllocJob {
    LnvTrackingAllocator *t;
    void *result;
} GateAllocJob;

static void gate_alloc_thread(void *user)
{
    GateAllocJob *job = (GateAllocJob *)user;
    job->result = lnv_alloc(&job->t->iface, 16, 8);
}

/* fail_after(1) lets exactly one allocation succeed, also when two threads allocate at the same time. */
static void test_tracking_fail_after_concurrent(void)
{
    LnvAllocator parent = lnv_allocator_init();
    LnvTrackingAllocator t;
    GateAllocJob jobs[2];
    LnvThread *threads[2];
    int i, succeeded = 0;
    parent.alloc = gate_alloc;
    parent.realloc = gate_realloc;
    parent.free = gate_free;
    lnv_atomic_store_u32(&g_gate_armed, 0, LNV_ORDER_RELAXED);
    lnv_atomic_store_u32(&g_gate_entered, 0, LNV_ORDER_RELAXED);
    LNV_REQUIRE(lnv_tracking_allocator_init(&t, &parent) == LNV_OK);
    lnv_tracking_allocator_fail_after(&t, 1);
    lnv_atomic_store_u32(&g_gate_armed, 1, LNV_ORDER_RELEASE);
    for (i = 0; i < 2; ++i) {
        jobs[i].t = &t;
        jobs[i].result = NULL;
        LNV_REQUIRE(lnv_thread_create(NULL, gate_alloc_thread, &jobs[i], "alloc-gate", &threads[i]) == LNV_OK);
    }
    for (i = 0; i < 2; ++i) lnv_thread_join(threads[i]);
    lnv_atomic_store_u32(&g_gate_armed, 0, LNV_ORDER_RELEASE);
    for (i = 0; i < 2; ++i) {
        if (jobs[i].result != NULL) {
            succeeded++;
            lnv_free(&t.iface, jobs[i].result, 16, 8);
        }
    }
    LNV_CHECK_EQ_INT(succeeded, 1);
    lnv_tracking_allocator_destroy(&t);
}

/* The parent keeps what is freed until the end: the second thread looks at a block that the first one has freed. */
enum { TWICE_ROUNDS = 300 }; /* more than half of them failed before the fix */
typedef struct TwiceFree {
    LnvTrackingAllocator t;
    struct { void *p; size_t size, align; } kept[TWICE_ROUNDS + 8]; /* the tracking allocator has something of its own */
    uint32_t kept_count;
    LnvAtomicU32 parent_frees, panics;
    LnvAtomicU32 round, done;
    void *block;
} TwiceFree;

static LNV_THREAD_LOCAL jmp_buf g_twice_jump;

static void *twice_alloc_(void *user, size_t size, size_t align)
{
    TwiceFree *f = (TwiceFree *)user;
    void *p = f->kept_count < LNV_ARRAY_COUNT(f->kept) ? lnv_alloc(lnv_default_allocator(), size, align) : NULL;
    if (p != NULL) {
        f->kept[f->kept_count].p = p;
        f->kept[f->kept_count].size = size;
        f->kept[f->kept_count++].align = align;
    }
    return p;
}
static void *twice_realloc_(void *user, void *ptr, size_t old_size, size_t new_size, size_t align)
{
    LNV_UNUSED(user); LNV_UNUSED(ptr); LNV_UNUSED(old_size); LNV_UNUSED(new_size); LNV_UNUSED(align);
    return NULL;
}
static void twice_parent_free_(void *user, void *ptr, size_t size, size_t align)
{
    LNV_UNUSED(ptr); LNV_UNUSED(size); LNV_UNUSED(align);
    (void)lnv_atomic_fetch_add_u32(&((TwiceFree *)user)->parent_frees, 1u, LNV_ORDER_RELAXED);
}
static void twice_panic_(const char *file, int line, const char *message, void *user)
{
    TwiceFree *f = (TwiceFree *)user;
    LNV_UNUSED(file); LNV_UNUSED(line); LNV_UNUSED(message);
    (void)lnv_atomic_fetch_add_u32(&f->panics, 1u, LNV_ORDER_RELAXED);
    (void)lnv_tracking_allocator_report(&f->t, NULL, NULL);   /* takes the lock */
    longjmp(g_twice_jump, 1);
}
static void twice_free_once_(TwiceFree *f)
{
    if (setjmp(g_twice_jump) == 0) lnv_free(&f->t.iface, f->block, 48, 8);
}
static void twice_thread_(void *user)
{
    TwiceFree *f = (TwiceFree *)user;
    uint32_t i;
    for (i = 1; i <= TWICE_ROUNDS; ++i) {
        uint32_t spins = 0;
        while (lnv_atomic_load_u32(&f->round, LNV_ORDER_ACQUIRE) < i) {
            if (++spins > 2000u) lnv_thread_yield();
        }
        twice_free_once_(f);
        (void)lnv_atomic_fetch_add_u32(&f->done, 1u, LNV_ORDER_ACQ_REL);
    }
}

/* Of two threads that free the same block at the same time, one frees it and the other one is told. */
static void test_tracking_two_threads_free_one_block(void)
{
    static TwiceFree f;
    LnvAllocator parent = lnv_allocator_init();
    LnvThread *threads[2];
    uint32_t i;
    memset(&f, 0, sizeof(f));
    parent.alloc = twice_alloc_;
    parent.realloc = twice_realloc_;
    parent.free = twice_parent_free_;
    parent.user = &f;
    LNV_REQUIRE(lnv_tracking_allocator_init(&f.t, &parent) == LNV_OK);
    lnv_set_panic_handler(twice_panic_, &f);
    for (i = 0; i < 2u; ++i) LNV_REQUIRE(lnv_thread_create(NULL, twice_thread_, &f, "alloc-twice", &threads[i]) == LNV_OK);
    for (i = 1; i <= TWICE_ROUNDS; ++i) {
        f.block = lnv_alloc(&f.t.iface, 48, 8);
        if (f.block == NULL) break;
        lnv_atomic_store_u32(&f.round, i, LNV_ORDER_RELEASE);
        while (lnv_atomic_load_u32(&f.done, LNV_ORDER_ACQUIRE) < 2u * i) lnv_thread_yield();
    }
    LNV_CHECK_EQ_U64(i, TWICE_ROUNDS + 1u);
    lnv_atomic_store_u32(&f.round, TWICE_ROUNDS, LNV_ORDER_RELEASE); /* also if memory ran out */
    for (i = 0; i < 2u; ++i) lnv_thread_join(threads[i]);
    lnv_set_panic_handler(NULL, NULL);
    LNV_CHECK_EQ_U64(lnv_atomic_load_u32(&f.parent_frees, LNV_ORDER_RELAXED), TWICE_ROUNDS);
    LNV_CHECK_EQ_U64(lnv_atomic_load_u32(&f.panics, LNV_ORDER_RELAXED), TWICE_ROUNDS);
    LNV_CHECK_EQ_U64(lnv_tracking_allocator_report(&f.t, NULL, NULL), 0u);
    lnv_tracking_allocator_destroy(&f.t);
    for (i = 0; i < f.kept_count; ++i) lnv_free(lnv_default_allocator(), f.kept[i].p, f.kept[i].size, f.kept[i].align);
}

LNV_TEST_SUITE(alloc) = {
    {"alloc.default_alignment", test_default_alignment},
    {"alloc.tracking", test_tracking},
    {"alloc.tracking_fail_injection", test_tracking_fail_injection},
    {"alloc.tracking_fail_after_concurrent", test_tracking_fail_after_concurrent},
    {"alloc.tracking_report_reentrant", test_tracking_report_reentrant},
    {"alloc.tracking_two_threads_free_one_block", test_tracking_two_threads_free_one_block},
};
LNV_TEST_SUITE_COUNT(alloc);
