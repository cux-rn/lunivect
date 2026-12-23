/*
 * Tests: arena, pool, handle table.
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lunivect/core.h"

#include <setjmp.h>
#include <string.h>

static void test_arena_basic(void)
{
    LnvArena a;
    size_t i;
    lnv_arena_init(&a, NULL, 256, 0);
    for (i = 0; i < 100; ++i) {
        size_t align = (size_t)1 << (i % 8);
        unsigned char *p = (unsigned char *)lnv_arena_alloc(&a, i + 1, align);
        LNV_REQUIRE(p != NULL);
        LNV_CHECK(((uintptr_t)p & (align - 1u)) == 0);
        memset(p, (int)i, i + 1);
    }
    LNV_CHECK(lnv_arena_alloc(&a, 10, 3) == NULL);   /* bad alignment */
    LNV_CHECK(lnv_arena_alloc(&a, 0, 8) != NULL);
    {   /* larger than a block */
        unsigned char *big = (unsigned char *)lnv_arena_alloc(&a, 10000, 64);
        LNV_REQUIRE(big != NULL);
        LNV_CHECK(((uintptr_t)big & 63u) == 0);
        memset(big, 1, 10000);
    }
    {
        char *s = lnv_arena_strndup(&a, "hello world", 5);
        LNV_REQUIRE(s != NULL);
        LNV_CHECK(strcmp(s, "hello") == 0);
    }
    lnv_arena_destroy(&a);
}

static void test_arena_reset_reuses_blocks(void)
{
    LnvTrackingAllocator t;
    LnvAllocStats before, after;
    LnvArena a;
    int round;
    memset(&before, 0, sizeof(before));
    LNV_CHECK_OK(lnv_tracking_allocator_init(&t, NULL));
    lnv_arena_init(&a, &t.iface, 1024, 0);
    for (round = 0; round < 3; ++round) {
        int i;
        if (round == 1) lnv_tracking_allocator_stats(&t, &before);
        for (i = 0; i < 50; ++i) LNV_CHECK(lnv_arena_alloc(&a, 100, 16) != NULL);
        lnv_arena_reset(&a);
        LNV_CHECK_EQ_U64(lnv_arena_used(&a), 0);
    }
    lnv_tracking_allocator_stats(&t, &after);
    LNV_CHECK_EQ_U64(after.total_count, before.total_count);   /* steady state: no new allocations */
    lnv_arena_destroy(&a);
    LNV_CHECK_EQ_U64(lnv_tracking_allocator_report(&t, NULL, NULL), 0);
    lnv_tracking_allocator_destroy(&t);
}

static void test_arena_mark_rewind(void)
{
    LnvArena a;
    LnvArenaMark m;
    unsigned char *p1, *p2, *p3;
    lnv_arena_init(&a, NULL, 128, 0);
    p1 = (unsigned char *)lnv_arena_alloc(&a, 64, 8);
    m = lnv_arena_mark(&a);
    p2 = (unsigned char *)lnv_arena_alloc(&a, 64, 8);
    (void)lnv_arena_alloc(&a, 500, 8);   /* spills into a new block */
    lnv_arena_rewind(&a, m);
    p3 = (unsigned char *)lnv_arena_alloc(&a, 64, 8);
    LNV_CHECK(p1 != NULL && p2 != NULL);
    LNV_CHECK(p3 == p2);
    lnv_arena_destroy(&a);
}

static void test_arena_limit(void)
{
    LnvArena a;
    lnv_arena_init(&a, NULL, 1024, 4096);
    LNV_CHECK(lnv_arena_alloc(&a, 1000, 8) != NULL);
    LNV_CHECK(lnv_arena_alloc(&a, 8000, 8) == NULL);   /* would exceed max_total */
    LNV_CHECK(lnv_arena_reserved(&a) <= 4096);
    lnv_arena_destroy(&a);
}

static void test_pool(void)
{
    LnvPool p;
    void *items[300];
    size_t i;
    LNV_CHECK_OK(lnv_pool_init(&p, NULL, 24, 32, 16));
    for (i = 0; i < 300; ++i) {
        items[i] = lnv_pool_alloc(&p);
        LNV_REQUIRE(items[i] != NULL);
        LNV_CHECK(((uintptr_t)items[i] & 31u) == 0);
        memset(items[i], (int)i, 24);
    }
    LNV_CHECK_EQ_U64(lnv_pool_live_count(&p), 300);
    for (i = 0; i < 300; i += 2) lnv_pool_free(&p, items[i]);
    LNV_CHECK_EQ_U64(lnv_pool_live_count(&p), 150);
    for (i = 0; i < 150; ++i) LNV_CHECK(lnv_pool_alloc(&p) != NULL);
    LNV_CHECK(p.capacity_ <= 304);   /* freed items were reused, no growth beyond 19 chunks */
    lnv_pool_destroy(&p);
}

#if defined(LNV_DEBUG)
static jmp_buf g_pool_jump;
static void pool_panic_(const char *file, int line, const char *message, void *user)
{
    LNV_UNUSED(file);
    LNV_UNUSED(line);
    LNV_UNUSED(message);
    LNV_UNUSED(user);
    longjmp(g_pool_jump, 1);
}
static bool pool_free_panics_(LnvPool *p, void *item)
{
    volatile bool caught = false;
    lnv_set_panic_handler(pool_panic_, NULL);
    if (setjmp(g_pool_jump) == 0) lnv_pool_free(p, item);
    else caught = true;
    lnv_set_panic_handler(NULL, NULL);
    return caught;
}

/* Debug builds report what would hand one slot out twice, before the free list is changed. */
static void test_pool_reports_wrong_frees(void)
{
    LnvPool p, other;
    unsigned char *a, *b, *c, *o;
    LNV_CHECK_OK(lnv_pool_init(&p, NULL, 24, 8, 16));
    LNV_CHECK_OK(lnv_pool_init(&other, NULL, 24, 8, 16));
    a = (unsigned char *)lnv_pool_alloc(&p);
    b = (unsigned char *)lnv_pool_alloc(&p);
    c = (unsigned char *)lnv_pool_alloc(&p);
    o = (unsigned char *)lnv_pool_alloc(&other);
    LNV_REQUIRE(a != NULL && b != NULL && c != NULL && o != NULL);
    lnv_pool_free(&p, a);
    lnv_pool_free(&p, b);
    LNV_CHECK(pool_free_panics_(&p, b));        /* twice in a row */
    LNV_CHECK(pool_free_panics_(&p, a));        /* twice, with another one in between */
    LNV_CHECK(pool_free_panics_(&p, o));        /* of another pool */
    LNV_CHECK(pool_free_panics_(&p, c + 8));    /* not the start of a slot */
    LNV_CHECK_EQ_U64(lnv_pool_live_count(&p), 1);

    /* Not an error: a slot that nobody wrote to since it was handed out again. */
    LNV_CHECK(lnv_pool_alloc(&p) == b);
    LNV_CHECK(!pool_free_panics_(&p, b));
    LNV_CHECK(!pool_free_panics_(&p, c));
    LNV_CHECK(lnv_pool_alloc(&p) == c && lnv_pool_alloc(&p) == b && lnv_pool_alloc(&p) == a);
    lnv_pool_destroy(&other);
    lnv_pool_destroy(&p);
}
#endif

typedef struct Obj { int value; char name[20]; } Obj;

static void test_handles(void)
{
    LnvHandleTable t, other;
    uint64_t h[1000], h_other;
    void *payload;
    size_t i;
    uint32_t cursor = 0, seen = 0;
    LNV_CHECK_OK(lnv_handle_table_init(&t, NULL, sizeof(Obj), LNV_ALIGNOF(Obj), 7, 0));
    LNV_CHECK_OK(lnv_handle_table_init(&other, NULL, sizeof(Obj), LNV_ALIGNOF(Obj), 8, 0));
    for (i = 0; i < 1000; ++i) {
        Obj *o;
        LNV_CHECK_OK(lnv_handle_table_create(&t, &h[i], &payload));
        o = (Obj *)payload;
        LNV_REQUIRE(o != NULL);
        LNV_CHECK(o->value == 0);   /* zeroed */
        o->value = (int)i;
        LNV_CHECK(lnv_handle_type_tag(h[i]) == 7);
    }
    for (i = 0; i < 1000; ++i) {
        Obj *o = (Obj *)lnv_handle_table_get(&t, h[i]);
        LNV_REQUIRE(o != NULL);
        LNV_CHECK_EQ_INT(o->value, (int)i);
    }
    LNV_CHECK_OK(lnv_handle_table_create(&other, &h_other, NULL));
    LNV_CHECK(lnv_handle_table_get(&t, h_other) == NULL);          /* wrong type */
    LNV_CHECK(lnv_handle_table_get(&t, LNV_HANDLE_NULL) == NULL);
    LNV_CHECK(lnv_handle_table_get(&t, h[0] + ((uint64_t)5000 << 32)) == NULL);   /* out of range */

    for (i = 0; i < 1000; i += 3) LNV_CHECK_OK(lnv_handle_table_release(&t, h[i]));
    LNV_CHECK_EQ_INT(lnv_handle_table_release(&t, h[0]), LNV_ERR_STALE_HANDLE);   /* double release */
    LNV_CHECK(lnv_handle_table_get(&t, h[3]) == NULL);                              /* stale */
    {   /* slot reuse gives a different handle; old one stays stale */
        uint64_t nh;
        LNV_CHECK_OK(lnv_handle_table_create(&t, &nh, NULL));
        LNV_CHECK(nh != h[999 - (999 % 3)]);
        LNV_CHECK(lnv_handle_generation(nh) == 2);
        LNV_CHECK(lnv_handle_table_get(&t, h[999 - (999 % 3)]) == NULL);
    }
    while (lnv_handle_table_next(&t, &cursor, NULL, NULL)) seen++;
    LNV_CHECK_EQ_U64(seen, lnv_handle_table_count(&t));
    LNV_CHECK_EQ_U64(seen, 1000 - 334 + 1);
    lnv_handle_table_destroy(&t);
    lnv_handle_table_destroy(&other);
}

static void test_handle_limit(void)
{
    LnvHandleTable t;
    uint64_t h;
    int i;
    LNV_CHECK_OK(lnv_handle_table_init(&t, NULL, 4, 4, 1, 10));
    for (i = 0; i < 10; ++i) LNV_CHECK_OK(lnv_handle_table_create(&t, &h, NULL));
    LNV_CHECK_EQ_INT(lnv_handle_table_create(&t, &h, NULL), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK(h == LNV_HANDLE_NULL);
    LNV_CHECK_EQ_INT(lnv_handle_table_init(&t, NULL, 4, 4, 0, 10), LNV_ERR_INVALID_ARGUMENT);
    lnv_handle_table_destroy(&t);
}

LNV_TEST_SUITE(memory) = {
    {"memory.arena_basic", test_arena_basic},
    {"memory.arena_reset_reuses_blocks", test_arena_reset_reuses_blocks},
    {"memory.arena_mark_rewind", test_arena_mark_rewind},
    {"memory.arena_limit", test_arena_limit},
    {"memory.pool", test_pool},
#if defined(LNV_DEBUG)
    {"memory.pool_reports_wrong_frees", test_pool_reports_wrong_frees},
#endif
    {"memory.handles", test_handles},
    {"memory.handle_limit", test_handle_limit},
};
LNV_TEST_SUITE_COUNT(memory);
