/*
 * Tests: base (results, version, overflow) and allocators.
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lunivect/core.h"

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
    LNV_CHECK_EQ_U64(LNV_CURSOR_COUNT, 13u);

    LNV_CHECK_EQ_U64(hit, 0u);
    LNV_CHECK_EQ_U64(LNV_WINDOW_HIT_CAPTION, 1u);
    LNV_CHECK_EQ_U64(LNV_WINDOW_HIT_MINIMIZE, 2u);
    LNV_CHECK_EQ_U64(LNV_WINDOW_HIT_MAXIMIZE, 3u);
    LNV_CHECK_EQ_U64(LNV_WINDOW_HIT_CLOSE, 4u);
}

LNV_TEST_SUITE(base) = {
    {"base.result_names", test_result_names},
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

LNV_TEST_SUITE(alloc) = {
    {"alloc.default_alignment", test_default_alignment},
    {"alloc.tracking", test_tracking},
    {"alloc.tracking_fail_injection", test_tracking_fail_injection},
};
LNV_TEST_SUITE_COUNT(alloc);
