/*
 * Lunivect UI tests - rows that change places: by dragging, with the keyboard, by a command and by a screen reader
 * (RFC-0040 §5, §8.2, §8.3 and §14 item 2).
 * SPDX-License-Identifier: MIT
 */
#include "ui_drag_internal.h"
#include "lnv_test.h"
#include "lunivect/ui_pro.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ==== lnv_list_move_items ==================================================================== */

#define RO_ITEMS 200u
#define RO_MAX_SIZE 40u

static uint32_t g_ro_seed;

static uint32_t ro_random(uint32_t below)
{
    g_ro_seed ^= g_ro_seed << 13;
    g_ro_seed ^= g_ro_seed >> 17;
    g_ro_seed ^= g_ro_seed << 5;
    return below == 0u ? 0u : g_ro_seed % below;
}

typedef struct RoMove {
    const uint8_t *items;
    size_t size;
    uint32_t count;
    uint32_t copy[RO_ITEMS];        /* another copy of the array, changed only by what is reported */
    uint32_t calls;
    uint32_t resets;
    bool wrong;                     /* a report did not match the array at that time */
} RoMove;

static void ro_put(uint8_t *items, size_t size, uint32_t at, uint32_t value)
{
    size_t i;
    for (i = 0u; i < size; ++i) items[at * size + i] = (uint8_t)(value * 31u + i * 7u + (value >> (i % 4u) * 8u));
}

static bool ro_is(const uint8_t *items, size_t size, uint32_t at, uint32_t value)
{
    uint8_t want[RO_MAX_SIZE];
    ro_put(want, size, 0u, value);
    return memcmp(items + at * size, want, size) == 0;
}

static bool ro_same(const RoMove *m)
{
    uint32_t i;
    for (i = 0u; i < m->count; ++i) {
        if (!ro_is(m->items, m->size, i, m->copy[i])) return false;
    }
    return true;
}

static void ro_changed(void *user, const LnvListChange *c)
{
    RoMove *m = (RoMove *)user;
    uint32_t block[RO_ITEMS];
    m->calls++;
    if (c->kind == LNV_LIST_CHANGE_RESET) {
        m->resets++;
        return;
    }
    if (c->kind != LNV_LIST_CHANGE_MOVE || c->count == 0u || c->index + c->count > m->count ||
        c->to_index > m->count - c->count || c->to_index == c->index) {
        m->wrong = true;
        return;
    }
    memcpy(block, m->copy + c->index, c->count * sizeof(block[0]));
    memmove(m->copy + c->index, m->copy + c->index + c->count, (m->count - c->index - c->count) * sizeof(block[0]));
    memmove(m->copy + c->to_index + c->count, m->copy + c->to_index, (m->count - c->count - c->to_index) * sizeof(block[0]));
    memcpy(m->copy + c->to_index, block, c->count * sizeof(block[0]));
    if (!ro_same(m)) m->wrong = true;
}

/* The same, one item after the other: each is taken out and put in front of the first item that stays behind `to`. */
static void ro_one_by_one(uint32_t *list, uint32_t count, const LnvListRange *ranges, uint32_t range_count, uint32_t to)
{
    uint32_t anchor = UINT32_MAX, i, k, at;
    for (i = to; i < count && anchor == UINT32_MAX; ++i) {
        bool taken = false;
        for (k = 0u; k < range_count; ++k) taken = taken || (i >= ranges[k].first && i - ranges[k].first < ranges[k].count);
        if (!taken) anchor = list[i];
    }
    for (k = 0u; k < range_count; ++k) {
        for (i = 0u; i < ranges[k].count; ++i) {
            uint32_t value = ranges[k].first + i; /* the array begins as 0, 1, 2 ... */
            for (at = 0u; list[at] != value; ++at) {}
            for (; at + 1u < count; ++at) list[at] = list[at + 1u];
            for (at = 0u; at + 1u < count && list[at] != anchor; ++at) {}
            memmove(list + at + 1u, list + at, (count - 1u - at) * sizeof(list[0]));
            list[at] = value;
        }
    }
}

static void test_move_items_random(void)
{
    uint8_t *items = (uint8_t *)malloc((size_t)(RO_ITEMS + 2u) * RO_MAX_SIZE);
    uint32_t round, bad = 0u, quiet = 0u, resets = 0u;
    LNV_REQUIRE(items != NULL);
    g_ro_seed = 0x2F6E2B1u;
    for (round = 0u; round < 100000u && bad < 5u; ++round) {
        uint32_t count = ro_random(round % 7u == 0u ? RO_ITEMS + 1u : 24u), to = ro_random(count + 1u), i, ranges = 0u, at = 0u;
        size_t size = 1u + ro_random(RO_MAX_SIZE);
        uint8_t *list = items + size;
        LnvListRange r[64];
        uint32_t want[RO_ITEMS];
        RoMove m;
        LnvResult res;
        bool moves = false;
        memset(&m, 0, sizeof(m));
        m.items = list;
        m.size = size;
        m.count = count;
        memset(items, 0xA5, (size_t)(RO_ITEMS + 2u) * RO_MAX_SIZE);
        for (i = 0u; i < count; ++i) {
            ro_put(list, size, i, i);
            m.copy[i] = want[i] = i;
        }
        while (ranges < 64u && at < count && ro_random(12u) != 0u) {
            r[ranges].first = at + ro_random(4u);
            r[ranges].count = ro_random(4u);
            if (r[ranges].first + r[ranges].count > count) break;
            at = r[ranges].first + r[ranges].count;
            ranges++;
        }
        ro_one_by_one(want, count, r, ranges, to);
        for (i = 0u; i < count; ++i) moves = moves || want[i] != i;
        res = lnv_list_move_items(list, size, count, r, ranges, to, ro_changed, &m, NULL);
        if (m.resets > 0u) memcpy(m.copy, want, sizeof(want));
        for (i = 0u; i < size && !m.wrong; ++i) m.wrong = items[i] != 0xA5 || list[count * size + i] != 0xA5;
        if (res != LNV_OK || m.wrong || memcmp(m.copy, want, count * sizeof(want[0])) != 0 || !ro_same(&m) ||
            (m.calls != 0u) != moves || m.calls > ranges + 1u || (m.resets != 0u) != (moves && ranges > 16u) ||
            (m.resets != 0u && m.calls != 1u)) {
            printf("round %u: %u items of %u bytes, %u ranges to %u: result %d, %u calls, %u resets, wrong %d\n", (unsigned)round,
                   (unsigned)count, (unsigned)size, (unsigned)ranges, (unsigned)to, (int)res, (unsigned)m.calls,
                   (unsigned)m.resets, (int)m.wrong);
            bad++;
        }
        quiet += moves ? 0u : 1u;
        resets += m.resets;
    }
    LNV_CHECK_EQ_INT(bad, 0);
    LNV_CHECK(quiet > 1000u && resets > 100u); /* the numbers above reach both */
    free(items);
}

static void test_move_items_arguments(void)
{
    uint32_t items[8] = { 0u, 1u, 2u, 3u, 4u, 5u, 6u, 7u };
    LnvListRange r[2] = { { 1u, 2u }, { 4u, 1u } };
    RoMove m;
    memset(&m, 0, sizeof(m));
    LNV_CHECK_OK(lnv_list_move_items(items, sizeof(items[0]), 8u, r, 2u, 8u, NULL, NULL, NULL)); /* nobody wants to know */
    LNV_CHECK(items[0] == 0u && items[1] == 3u && items[4] == 7u && items[5] == 1u && items[6] == 2u && items[7] == 4u);
    LNV_CHECK_OK(lnv_list_move_items(items, sizeof(items[0]), 8u, NULL, 0u, 3u, ro_changed, &m, NULL));
    LNV_CHECK_OK(lnv_list_move_items(NULL, sizeof(items[0]), 0u, NULL, 0u, 0u, ro_changed, &m, NULL));
    LNV_CHECK_EQ_INT(lnv_list_move_items(NULL, sizeof(items[0]), 8u, r, 2u, 0u, ro_changed, &m, NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_list_move_items(items, 0u, 8u, r, 2u, 0u, ro_changed, &m, NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_list_move_items(items, sizeof(items[0]), 8u, NULL, 2u, 0u, ro_changed, &m, NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_list_move_items(items, sizeof(items[0]), 8u, r, 2u, 9u, ro_changed, &m, NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_list_move_items(items, sizeof(items[0]), 4u, r, 2u, 0u, ro_changed, &m, NULL), LNV_ERR_INVALID_ARGUMENT);
    r[1].first = 2u; /* they overlap */
    LNV_CHECK_EQ_INT(lnv_list_move_items(items, sizeof(items[0]), 8u, r, 2u, 0u, ro_changed, &m, NULL), LNV_ERR_INVALID_ARGUMENT);
    r[1].first = 7u;
    r[1].count = UINT32_MAX;
    LNV_CHECK_EQ_INT(lnv_list_move_items(items, sizeof(items[0]), 8u, r, 2u, 0u, ro_changed, &m, NULL), LNV_ERR_INVALID_ARGUMENT);
    r[1].count = 1u;
    LNV_CHECK_EQ_INT(lnv_list_move_items(items, SIZE_MAX / 4u, 8u, r, 2u, 0u, ro_changed, &m, NULL), LNV_ERR_OVERFLOW);
    LNV_CHECK_EQ_INT(m.calls, 0);
}

/* The ranges of a drag follow the array while it changes: what is read has to be read before the first report. */
typedef struct RoFollow {
    LnvListRange r[3];
} RoFollow;

static void ro_follow_changed(void *user, const LnvListChange *c)
{
    RoFollow *f = (RoFollow *)user;
    (void)c;
    memset(f->r, 0xFF, sizeof(f->r));
}

static void test_move_items_ranges_that_change(void)
{
    uint32_t items[10], i;
    static const uint32_t want[10] = { 0u, 2u, 1u, 4u, 8u, 3u, 5u, 6u, 7u, 9u };
    RoFollow f = { { { 1u, 1u }, { 4u, 1u }, { 8u, 1u } } };
    for (i = 0u; i < 10u; ++i) items[i] = i;
    LNV_CHECK_OK(lnv_list_move_items(items, sizeof(items[0]), 10u, f.r, 3u, 3u, ro_follow_changed, &f, NULL));
    for (i = 0u; i < 10u; ++i) LNV_CHECK_EQ_INT(items[i], want[i]);
}

typedef struct RoBig {
    uint8_t b[600];
} RoBig;

static void test_move_items_out_of_memory(void)
{
    LnvTrackingAllocator t;
    LnvAllocStats stats;
    RoBig items[40];
    LnvListRange r[20];
    RoMove m;
    uint32_t i, pass;
    lnv_tracking_allocator_init(&t, NULL);
    for (pass = 0u; pass < 2u; ++pass) { /* step by step, and all at once */
        uint32_t ranges = pass == 0u ? 2u : 20u;
        memset(&m, 0, sizeof(m));
        m.items = items[0].b;
        m.size = sizeof(RoBig);
        m.count = 40u;
        for (i = 0u; i < 40u; ++i) {
            ro_put(items[0].b, 40u, i * 15u, i); /* the first bytes of each */
            m.copy[i] = i;
        }
        for (i = 0u; i < ranges; ++i) {
            r[i].first = i * 2u;
            r[i].count = 1u;
        }
        lnv_tracking_allocator_fail_after(&t, 0);
        LNV_CHECK_EQ_INT(lnv_list_move_items(items, sizeof(RoBig), 40u, r, ranges, 40u, ro_changed, &m, &t.iface),
                         LNV_ERR_OUT_OF_MEMORY);
        LNV_CHECK_EQ_INT(m.calls, 0);
        for (i = 0u; i < 40u; ++i) LNV_CHECK(ro_is(items[0].b, 40u, i * 15u, i));
        lnv_tracking_allocator_fail_after(&t, -1);
        LNV_CHECK_OK(lnv_list_move_items(items, sizeof(RoBig), 40u, r, ranges, 40u, NULL, NULL, &t.iface));
        LNV_CHECK(ro_is(items[0].b, 40u, 0u, 1u) && ro_is(items[0].b, 40u, 39u * 15u, pass == 0u ? 2u : 38u));
    }
    lnv_tracking_allocator_stats(&t, &stats);
    LNV_CHECK_EQ_U64(stats.live_bytes, 0u);
    lnv_tracking_allocator_destroy(&t);
}

LNV_TEST_SUITE(ui_reorder) = {
    {"ui.reorder.move_items_random", test_move_items_random},
    {"ui.reorder.move_items_arguments", test_move_items_arguments},
    {"ui.reorder.move_items_ranges_that_change", test_move_items_ranges_that_change},
    {"ui.reorder.move_items_out_of_memory", test_move_items_out_of_memory},
};
LNV_TEST_SUITE_COUNT(ui_reorder);
