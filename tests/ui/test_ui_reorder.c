/*
 * Lunivect UI tests - rows that change places: by dragging, with the keyboard, by a command and by a screen reader
 * (RFC-0040 §5, §8.2, §8.3 and §14 item 2).
 * SPDX-License-Identifier: MIT
 */
#include "ui_drag_internal.h"
#include "ui_derived.h"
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

/* Many rows from far away on both sides, with more rows that stay in between than rows that are moved. */
static void test_move_items_far_apart(void)
{
    uint32_t list[RO_ITEMS], want[RO_ITEMS], i;
    LnvListRange r[20];
    RoMove m;
    for (i = 0u; i < RO_ITEMS; ++i) list[i] = want[i] = i;
    for (i = 0u; i < 20u; ++i) {
        r[i].first = i < 10u ? i * 2u : 150u + i * 2u;
        r[i].count = 1u;
    }
    ro_one_by_one(want, RO_ITEMS, r, 20u, 100u);
    LNV_CHECK_OK(lnv_list_move_items(list, sizeof(list[0]), RO_ITEMS, r, 20u, 100u, NULL, NULL, NULL));
    LNV_CHECK(memcmp(list, want, sizeof(list)) == 0);
    /* Many that follow each other and stay where they are: nobody hears of anything. */
    for (i = 0u; i < 20u; ++i) r[i].first = 5u + i;
    memset(&m, 0, sizeof(m));
    for (i = 5u; i <= 25u; ++i) LNV_CHECK_OK(lnv_list_move_items(list, sizeof(list[0]), RO_ITEMS, r, 20u, i, ro_changed, &m, NULL));
    LNV_CHECK_EQ_U64(m.calls, 0u);
    LNV_CHECK(memcmp(list, want, sizeof(list)) == 0);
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
    lnv_tracking_allocator_fail_after(&t, 0); /* a few rows need none, however long the list is */
    r[0].first = 0u;
    r[0].count = 1u;
    LNV_CHECK_OK(lnv_list_move_items(items, 40u, 40u * 15u, r, 1u, 40u * 15u, NULL, NULL, &t.iface));
    lnv_tracking_allocator_fail_after(&t, -1);
    lnv_tracking_allocator_stats(&t, &stats);
    LNV_CHECK_EQ_U64(stats.live_bytes, 0u);
    lnv_tracking_allocator_destroy(&t);
}

/* ==== Fixture ================================================================================= */

#define RL_ROWS 64u
#define RL_ROW_H 20.0f

typedef enum RlKind {
    RL_LIST = 0, RL_GRID, RL_SIDEWAYS, RL_SIDE_GRID, RL_TABLE, RL_TREE,
    RL_KINDS,                        /* those above have rows of a model, and one or more of them are selected */
    RL_TABS = RL_KINDS,              /* a row is a tab, and its number is the title of the page */
    RL_ALL_KINDS
} RlKind;
#define RL_IS_COLUMN(kind) ((kind) == RL_LIST || (kind) == RL_TABLE || (kind) == RL_TREE) /* one row below the other, as wide as it */

typedef struct RlUi RlUi;
typedef void (*RlHook)(RlUi *f);

typedef struct RlModel {
    LnvListModel base;               /* first */
    LnvTreeModel tree;               /* the same rows, as the children of the root */
    uint32_t ids[RL_ROWS];
    uint32_t count;
    struct {
        LnvListModelChangedFn fn;
        void *user;
    } subs[4];
    struct {
        LnvTreeModelChangedFn fn;
        void *user;
    } tree_subs[4];
    uint32_t key_calls;
    uint32_t turn;                   /* with this one of the next questions where a row is all are turned round; 0: never */
    uint32_t grow_at;                /* with this one of the next questions for a key a row comes in front; 0: never */
    RlHook act;                      /* or this happens */
    RlUi *act_on;
} RlModel;

struct RlUi {
    LnvTrackingAllocator tracker;
    LnvContext *ctx;
    LnvUi *ui;
    int64_t now;
    RlKind kind;
    RlModel model;
    RlModel other;                   /* a second one, to change to */
    LnvNode board;
    LnvNode list;
    LnvNode slot;                    /* another target, right of the list */
    LnvNode nested;                  /* a list in one of the rows, or id 0 */
    LnvUi *from;                     /* the rows come from this UI; NULL: from `ui` */
    bool moves;                      /* onDrop moves the rows of the model */
    LnvLogSink sink;
    bool quiet;
    bool boxes;                      /* the delegate makes nodes that can have others inside */
    bool none;                       /* it says that all is well, but makes nothing */
    bool uneven;                     /* rows are 10, 20, 30 or 40 high, by their id */
    bool no_memory;                  /* a frame may fail for that */
    char said[128];                  /* to users of a screen reader */
    LnvDragAction answer;            /* 0xFF: does not answer */
    int32_t made;                    /* nodes that the delegate has made and that still are */
    int32_t bound;                   /* calls of bind without unbind */
    uint32_t binds;                  /* all calls of bind */
    uint32_t add;                    /* to the numbers that rows show */
    bool half;                       /* rows want a half of their room, both ways */
    uint32_t turns;                  /* see rl_turn_round */
    uint32_t keys;                   /* that have come as far as the board */
    uint32_t prepares, overs, leaves, drops, finishes, selections;
    LnvDropPlace place;              /* of the last onDragOver or onDrop */
    char rows[128];                  /* of the last onDrop: "2-4,6" */
    char log[4096];
    size_t len;
    RlHook hook[8];                  /* by callback, see RL_IN_* */
    uint32_t in_hook;
};

enum { RL_IN_PREPARE = 0, RL_IN_OVER, RL_IN_LEAVE, RL_IN_DROP, RL_IN_FINISH, RL_IN_CREATE, RL_IN_BIND, RL_IN_UNBIND, RL_INS };

static void rl_log(RlUi *f, const char *fmt, ...) LNV_PRINTF_FORMAT(2, 3);
static void rl_log(RlUi *f, const char *fmt, ...)
{
    va_list args;
    int n;
    if (f->quiet || f->len >= sizeof(f->log) - 1u) return;
    if (f->len > 0u) f->log[f->len++] = ' ';
    va_start(args, fmt);
    n = vsnprintf(f->log + f->len, sizeof(f->log) - f->len, fmt, args);
    va_end(args);
    if (n > 0) f->len += (size_t)n < sizeof(f->log) - f->len ? (size_t)n : sizeof(f->log) - f->len - 1u;
}

static void rl_expect_at(RlUi *f, int line, const char *want)
{
    f->log[f->len] = '\0';
    if (strcmp(f->log, want) != 0) lnv_test_failf(__FILE__, line, "kind %d heard:\n    %s\n  wanted:\n    %s", (int)f->kind, f->log, want);
    f->len = 0u;
    f->log[0] = '\0';
}
#define RL_EXPECT(f, want) rl_expect_at((f), __LINE__, (want))

static void rl_same_at(int line, const char *got, const char *want)
{
    if (strcmp(got, want) != 0) lnv_test_failf(__FILE__, line, "\"%s\", not \"%s\"", got, want);
}
#define RL_SAME(got, want) rl_same_at(__LINE__, (got), (want))

static void rl_hook(RlUi *f, uint32_t where)
{
    RlHook hook = f->hook[where];
    if (hook == NULL) return;
    f->hook[where] = NULL; /* once */
    f->in_hook++;
    hook(f);
    f->in_hook--;
}

/* ---- the model */

static uint32_t rl_model_count(const LnvListModel *m) { return ((const RlModel *)m)->count; }

static void rl_insert(RlModel *m, uint32_t at, uint32_t id);

static uint64_t rl_model_key(const LnvListModel *m, uint32_t index)
{
    RlModel *q = (RlModel *)(uintptr_t)m;
    q->key_calls++;
    if (q->grow_at > 0u && --q->grow_at == 0u) {
        if (q->act != NULL) q->act(q->act_on);
        else rl_insert(q, 0u, 40u);
    }
    return 1000u + q->ids[index];
}

static void rl_reverse(RlModel *m);

static uint32_t rl_model_find(const LnvListModel *m, uint64_t key)
{
    RlModel *q = (RlModel *)(uintptr_t)m;
    uint32_t i;
    if (q->turn > 0u && --q->turn == 0u) rl_reverse(q);
    for (i = 0u; i < q->count; ++i) {
        if (1000u + (uint64_t)q->ids[i] == key) return i;
    }
    return LNV_LIST_NO_INDEX;
}

static LnvResult rl_model_subscribe(LnvListModel *m, LnvListModelChangedFn fn, void *user, uint64_t *out_token)
{
    RlModel *q = (RlModel *)m;
    uint32_t i;
    for (i = 0u; i < 4u; ++i) {
        if (q->subs[i].fn != NULL) continue;
        q->subs[i].fn = fn;
        q->subs[i].user = user;
        *out_token = i + 1u;
        return LNV_OK;
    }
    return LNV_ERR_LIMIT_EXCEEDED;
}

static void rl_model_unsubscribe(LnvListModel *m, uint64_t token) { ((RlModel *)m)->subs[token - 1u].fn = NULL; }

static const LnvListModelVtbl rl_with_keys = { (uint32_t)sizeof(LnvListModelVtbl), rl_model_count, rl_model_key, NULL,
                                               rl_model_find, rl_model_subscribe, rl_model_unsubscribe };
static const LnvListModelVtbl rl_without_keys = { (uint32_t)sizeof(LnvListModelVtbl), rl_model_count, NULL, NULL, NULL,
                                                  rl_model_subscribe, rl_model_unsubscribe };
static const LnvListModelVtbl rl_one_way_keys = { (uint32_t)sizeof(LnvListModelVtbl), rl_model_count, rl_model_key, NULL, NULL,
                                                  rl_model_subscribe, rl_model_unsubscribe };

static uint32_t rl_model_type(const LnvListModel *m, uint32_t index) { return ((const RlModel *)m)->ids[index] % 2u; }
static const LnvListModelVtbl rl_two_types = { (uint32_t)sizeof(LnvListModelVtbl), rl_model_count, rl_model_key, rl_model_type,
                                               rl_model_find, rl_model_subscribe, rl_model_unsubscribe };

/* As a tree: a node has the key of its row. */

static RlModel *rl_of_tree(const LnvTreeModel *t)
{
    return (RlModel *)(void *)((char *)(uintptr_t)t - offsetof(RlModel, tree));
}

static uint32_t rl_tree_children(const LnvTreeModel *t, uint64_t node) { return node == LNV_TREE_ROOT_ID ? rl_of_tree(t)->count : 0u; }
static uint64_t rl_tree_child(const LnvTreeModel *t, uint64_t node, uint32_t index)
{
    const RlModel *q = rl_of_tree(t);
    LNV_CHECK(node == LNV_TREE_ROOT_ID);
    return index < q->count ? 1000u + q->ids[index] : 0u;
}
static bool rl_tree_has_children(const LnvTreeModel *t, uint64_t node) { LNV_UNUSED(t); return node == LNV_TREE_ROOT_ID; }

static LnvResult rl_tree_subscribe(LnvTreeModel *t, LnvTreeModelChangedFn fn, void *user, uint64_t *out_token)
{
    RlModel *q = rl_of_tree(t);
    uint32_t i;
    for (i = 0u; i < 4u; ++i) {
        if (q->tree_subs[i].fn != NULL) continue;
        q->tree_subs[i].fn = fn;
        q->tree_subs[i].user = user;
        *out_token = i + 1u;
        return LNV_OK;
    }
    return LNV_ERR_LIMIT_EXCEEDED;
}
static void rl_tree_unsubscribe(LnvTreeModel *t, uint64_t token) { rl_of_tree(t)->tree_subs[token - 1u].fn = NULL; }

static const LnvTreeModelVtbl rl_as_tree = { (uint32_t)sizeof(LnvTreeModelVtbl), rl_tree_children, rl_tree_child, rl_tree_has_children,
                                             NULL, rl_tree_subscribe, rl_tree_unsubscribe };

static void rl_tell_tree(RlModel *m, uint32_t kind, uint32_t index, uint32_t count)
{
    LnvTreeChange c;
    uint32_t i;
    memset(&c, 0, sizeof(c));
    c.kind = kind;
    c.parent_id = LNV_TREE_ROOT_ID;
    c.index = index;
    c.count = count;
    for (i = 0u; i < 4u; ++i) {
        if (m->tree_subs[i].fn != NULL) m->tree_subs[i].fn(m->tree_subs[i].user, &c);
    }
}

static void rl_model_init(RlModel *m, uint32_t count, uint32_t first_id)
{
    uint32_t i;
    memset(m, 0, sizeof(*m));
    m->base.vtbl = &rl_with_keys;
    m->tree.vtbl = &rl_as_tree;
    m->count = count;
    for (i = 0u; i < count; ++i) m->ids[i] = first_id + i;
}

static void rl_tell(void *user, const LnvListChange *change)
{
    RlModel *m = (RlModel *)user;
    uint32_t i;
    for (i = 0u; i < 4u; ++i) {
        if (m->subs[i].fn != NULL) m->subs[i].fn(m->subs[i].user, change);
    }
    switch (change->kind) {
    case LNV_LIST_CHANGE_INSERT: rl_tell_tree(m, LNV_TREE_CHANGE_CHILDREN_INSERT, change->index, change->count); break;
    case LNV_LIST_CHANGE_REMOVE: rl_tell_tree(m, LNV_TREE_CHANGE_CHILDREN_REMOVE, change->index, change->count); break;
    case LNV_LIST_CHANGE_MOVE:
        rl_tell_tree(m, LNV_TREE_CHANGE_CHILDREN_REMOVE, change->index, change->count);
        rl_tell_tree(m, LNV_TREE_CHANGE_CHILDREN_INSERT, change->to_index, change->count);
        break;
    case LNV_LIST_CHANGE_UPDATE: rl_tell_tree(m, LNV_TREE_CHANGE_NODE_UPDATE, change->index, change->count); break;
    default: rl_tell_tree(m, LNV_TREE_CHANGE_RESET, 0u, 0u); break;
    }
}

static void rl_change(RlModel *m, LnvListChangeKind kind, uint32_t index, uint32_t count, uint32_t to)
{
    LnvListChange c;
    memset(&c, 0, sizeof(c));
    c.kind = kind;
    c.index = index;
    c.count = count;
    c.to_index = to;
    rl_tell(m, &c);
}

static void rl_insert(RlModel *m, uint32_t at, uint32_t id)
{
    memmove(&m->ids[at + 1u], &m->ids[at], (m->count - at) * sizeof(m->ids[0]));
    m->ids[at] = id;
    m->count++;
    rl_change(m, LNV_LIST_CHANGE_INSERT, at, 1u, 0u);
}

static void rl_remove(RlModel *m, uint32_t at, uint32_t count)
{
    memmove(&m->ids[at], &m->ids[at + count], (m->count - at - count) * sizeof(m->ids[0]));
    m->count -= count;
    rl_change(m, LNV_LIST_CHANGE_REMOVE, at, count, 0u);
}

static void rl_move_rows(RlModel *m, const LnvListRange *ranges, uint32_t range_count, uint32_t to)
{
    LNV_CHECK_OK(lnv_list_move_items(m->ids, sizeof(m->ids[0]), m->count, ranges, range_count, to, rl_tell, m, NULL));
}

static void rl_reverse(RlModel *m) /* and a RESET */
{
    uint32_t i;
    for (i = 0u; i < m->count / 2u; ++i) {
        uint32_t id = m->ids[i];
        m->ids[i] = m->ids[m->count - 1u - i];
        m->ids[m->count - 1u - i] = id;
    }
    rl_change(m, LNV_LIST_CHANGE_RESET, 0u, 0u, 0u);
}

static LnvNode rl_page(const RlUi *f, uint32_t row)
{
    LnvNode page = lnv_node_first_child(f->ui, f->list);
    while (page.id != 0u && row-- > 0u) page = lnv_node_next_sibling(f->ui, page);
    return page;
}

static void rl_order_at(RlUi *f, int line, const char *want)
{
    char got[RL_ROWS * 4u];
    size_t len = 0u;
    uint32_t i;
    for (i = 0u; f->kind == RL_TABS && i < f->model.count; ++i) {
        const char *title = lnv_node_get_string(f->ui, rl_page(f, i), LNV_PROP_TAB_VIEW_TITLE, NULL);
        f->model.ids[i] = title != NULL ? (uint32_t)atoi(title) : 99u;
    }
    got[0] = '\0';
    for (i = 0u; i < f->model.count && len + 8u < sizeof(got); ++i) {
        int n = snprintf(got + len, sizeof(got) - len, i > 0u ? " %u" : "%u", (unsigned)f->model.ids[i]);
        if (n < 0 || (size_t)n >= sizeof(got) - len) break;
        len += (size_t)n;
    }
    if (strcmp(got, want) != 0) lnv_test_failf(__FILE__, line, "kind %d, the rows are:\n    %s\n  wanted:\n    %s", (int)f->kind, got, want);
}
#define RL_ORDER(f, want) rl_order_at((f), __LINE__, (want))

/* ---- the delegates */

static LnvResult rl_make_node(RlUi *f, LnvNode *out)
{
    LnvResult r;
    if (f->none) {
        out->id = 0u;
        return LNV_OK;
    }
    r = lnv_node_create(f->ui, f->boxes ? LNV_WIDGET_ABSOLUTE : LNV_WIDGET_TEXT, out);
    if (r == LNV_OK) f->made++;
    rl_hook(f, RL_IN_CREATE);
    return r;
}

static void rl_bind_node(RlUi *f, LnvNode node, const LnvListModel *model, uint32_t row)
{
    char text[16];
    LNV_CHECK(node.id != 0u && model != NULL && row < model->vtbl->count(model));
    (void)snprintf(text, sizeof(text), "%u", row < RL_ROWS ? (unsigned)((const RlModel *)model)->ids[row] + f->add : (unsigned)row);
    f->bound++;
    f->binds++;
    (void)lnv_node_set_string(f->ui, node, LNV_PROP_TEXT, text);
    if (f->uneven) {
        uint32_t high = 1u + ((const RlModel *)model)->ids[row] % 4u;
        (void)lnv_node_set_length(f->ui, node, LNV_PROP_HEIGHT, lnv_length_dp(10.0f * (float)high));
    }
    if (f->half) {
        (void)lnv_node_set_length(f->ui, node, LNV_PROP_WIDTH, lnv_length(50.0f, LNV_UNIT_PERCENT));
        (void)lnv_node_set_length(f->ui, node, LNV_PROP_HEIGHT, lnv_length(50.0f, LNV_UNIT_PERCENT));
    }
    rl_hook(f, RL_IN_BIND);
}

static LnvResult rl_create_item(LnvUi *ui, uint32_t view_type, void *user, LnvNode *out)
{
    LnvResult r = rl_make_node((RlUi *)user, out);
    if (r == LNV_OK && view_type == 1u) (void)lnv_node_set_string(ui, *out, LNV_PROP_DROP_TYPES, "app/odd");
    return r;
}

static void rl_bind_item(LnvUi *ui, LnvNode node, const LnvListModel *model, uint32_t index, void *user)
{
    if (model->vtbl == &rl_two_types) {
        const char *type = lnv_node_get_string(ui, node, LNV_PROP_DROP_TYPES, NULL);
        LNV_CHECK_EQ_U64(type != NULL && strcmp(type, "app/odd") == 0 ? 1u : 0u, rl_model_type(model, index));
    }
    rl_bind_node((RlUi *)user, node, model, index);
}

static void rl_unbind_item(LnvUi *ui, LnvNode node, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(node);
    ((RlUi *)user)->bound--;
    rl_hook((RlUi *)user, RL_IN_UNBIND);
}

static LnvResult rl_create_cell(LnvUi *ui, uint32_t column_id, void *user, LnvNode *out)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(column_id);
    return rl_make_node((RlUi *)user, out);
}

static void rl_bind_cell(LnvUi *ui, LnvNode cell, const LnvListModel *model, uint32_t row, uint32_t column_id, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(column_id);
    rl_bind_node((RlUi *)user, cell, model, row);
}

static void rl_unbind_cell(LnvUi *ui, LnvNode cell, uint32_t column_id, void *user)
{
    LNV_UNUSED(column_id);
    rl_unbind_item(ui, cell, user);
}

/* ---- events */

/* Where a node of a tree is among the rows of the model; RL_ROWS: it is not there. */
static uint32_t rl_row_of(const RlUi *f, uint64_t node)
{
    uint32_t i;
    for (i = 0u; i < f->model.count; ++i) {
        if (1000u + (uint64_t)f->model.ids[i] == node) return i;
    }
    return RL_ROWS;
}

/* What a tree says about nodes, as a list would. */
static void rl_as_ranges(const RlUi *f, LnvDragItems *items, LnvListRange ranges[RL_ROWS])
{
    uint32_t i;
    if (f->kind != RL_TREE || items->ids == NULL) return;
    LNV_CHECK(items->ranges == NULL && items->range_count == 0u);
    for (i = 0u; i < items->count && i < RL_ROWS; ++i) {
        uint32_t row = rl_row_of(f, items->ids[i]);
        LnvListRange *last = items->range_count > 0u ? &ranges[items->range_count - 1u] : NULL;
        if (last != NULL && last->first + last->count == row) {
            last->count++;
        } else {
            ranges[items->range_count].first = row;
            ranges[items->range_count++].count = 1u;
        }
    }
    items->ids = NULL;
    items->ranges = ranges;
}

static void rl_rows_text(const RlUi *f, char out[128], const LnvDragItems *from)
{
    LnvListRange ranges[RL_ROWS];
    LnvDragItems all = *from;
    const LnvDragItems *items = &all;
    size_t len = 0u;
    uint32_t i;
    out[0] = '\0';
    rl_as_ranges(f, &all, ranges);
    for (i = 0u; i < items->range_count && len + 24u < 128u; ++i) {
        const LnvListRange *r = &items->ranges[i];
        int n = r->count > 1u ? snprintf(out + len, 128u - len, "%s%u-%u", i > 0u ? "," : "", (unsigned)r->first,
                                         (unsigned)(r->first + r->count - 1u))
                              : snprintf(out + len, 128u - len, "%s%u", i > 0u ? "," : "", (unsigned)r->first);
        if (n < 0 || (size_t)n >= 128u - len) break;
        len += (size_t)n;
    }
}

static const char *rl_action(LnvDragAction a)
{
    return a == LNV_DRAG_ACTION_MOVE ? "move" : a == LNV_DRAG_ACTION_COPY ? "copy" : a == LNV_DRAG_ACTION_NONE ? "none" : "?";
}

static void rl_place_text(char out[24], const LnvDropPlace *p)
{
    (void)snprintf(out, 24u, p->where == LNV_DROP_CONTROL ? "all" : p->where == LNV_DROP_ON ? "on%u" : "%u", (unsigned)p->index);
}

/* What every handler can rely on. */
static void rl_check_items(RlUi *f, const LnvDragItems *items)
{
    uint32_t i, count = 0u;
    for (i = 0u; i < items->range_count; ++i) {
        LNV_CHECK(items->ranges[i].count > 0u);
        LNV_CHECK(i == 0u || items->ranges[i].first > items->ranges[i - 1u].first + items->ranges[i - 1u].count);
        count += items->ranges[i].count;
    }
    if (items->ids == NULL) LNV_CHECK_EQ_U64(items->count, count);
    if (f->kind == RL_TREE) {
        LNV_CHECK(items->ranges == NULL && items->range_count == 0u);
        LNV_CHECK((items->count > 0u) == (items->ids != NULL) || items->list.id != f->list.id);
        count = items->count;
    }
    if (count > 0u && f->from != NULL) LNV_CHECK(items->ui == f->from);
    else LNV_CHECK(count == 0u || (items->ui == f->ui && (items->list.id == f->list.id || items->list.id == f->nested.id)));
}

static void rl_handler(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    RlUi *f = (RlUi *)user;
    const char *who = ev->current.id == f->list.id ? "" : ev->current.id == f->slot.id ? "slot " : "board ";
    char place[24], rows[128];
    switch (ev->type) {
    case LNV_UI_EVENT_DRAG_PREPARE:
        f->prepares++;
        rl_check_items(f, ((const LnvDragPrepareEventArgs *)ev->args)->items);
        rl_rows_text(f, rows, ((const LnvDragPrepareEventArgs *)ev->args)->items);
        rl_log(f, "prepare(%s%s)", who, rows);
        rl_hook(f, RL_IN_PREPARE);
        break;
    case LNV_UI_EVENT_DRAG_OVER: {
        const LnvDragOverEventArgs *a = (const LnvDragOverEventArgs *)ev->args;
        f->overs++;
        rl_check_items(f, a->items);
        f->place = a->place;
        LNV_CHECK(a->place.where == LNV_DROP_CONTROL || a->place.index != LNV_LIST_NO_INDEX);
        if (ev->current.id == f->list.id && f->model.base.vtbl->item_key != NULL && a->place.where != LNV_DROP_CONTROL) {
            LnvUiRows_ now;
            memset(&now, 0, sizeof(now));
            lnv_uidrag_rows_(ui, lnv_ui_get_node_(ui, f->list))->info(ui, lnv_ui_get_node_(ui, f->list), &now);
            if ((now.model == &f->model.base || now.tree == &f->model.tree) && f->model.act == NULL && !now.ahead) {
                LNV_CHECK_EQ_U64(a->place.key, a->place.index < f->model.count ? 1000u + f->model.ids[a->place.index] : 0u);
            }
        }
        rl_place_text(place, &a->place);
        rl_rows_text(f, rows, a->items);
        rl_log(f, "over(%s%s%s %s '%s' %s)", who, place, (a->flags & LNV_DRAG_OVER_ENTERED) != 0u ? " new" : "",
               rl_action(a->proposed), a->type, rows);
        if (f->answer != 0xFFu) (void)lnv_ui_drop_accept(ui, f->answer & a->allowed, NULL);
        rl_hook(f, RL_IN_OVER);
        break;
    }
    case LNV_UI_EVENT_DRAG_LEAVE:
        f->leaves++;
        rl_log(f, "leave(%s)", who);
        rl_hook(f, RL_IN_LEAVE);
        break;
    case LNV_UI_EVENT_DROP: {
        const LnvDropEventArgs *a = (const LnvDropEventArgs *)ev->args;
        uint64_t ids[RL_ROWS];
        if (a->items->ids != NULL) memcpy(ids, a->items->ids, (a->items->count < RL_ROWS ? a->items->count : RL_ROWS) * sizeof(ids[0]));
        f->drops++;
        rl_check_items(f, a->items);
        f->place = a->place;
        rl_place_text(place, &a->place);
        rl_rows_text(f, f->rows, a->items);
        rl_log(f, "drop(%s%s %s '%s' %s)", who, place, rl_action(a->action), a->type, f->rows);
        LNV_CHECK(a->type[0] != '\0' || (a->data == NULL && a->data_size == 0u && a->files == NULL && a->file_count == 0u));
        if (a->items->ui == ui && a->items->list.id == ev->current.id) {
            const LnvUiNode_ *n = lnv_ui_get_node_(ui, ev->current);
            uint64_t key = a->place.index < f->model.count ? 1000u + f->model.ids[a->place.index] : 0u;
            LnvUiRows_ now;
            memset(&now, 0, sizeof(now));
            lnv_uidrag_rows_(ui, n)->info(ui, n, &now);
            if ((now.model == &f->model.base || now.tree == &f->model.tree) && f->model.base.vtbl->item_key != NULL) {
                LNV_CHECK_EQ_U64(a->place.key, a->place.where != LNV_DROP_CONTROL ? key : 0u);
            }
            LNV_CHECK_EQ_U64(a->place.parent, 0u);
            if (f->moves && a->place.where == LNV_DROP_BEFORE) {
                LnvListRange ranges[RL_ROWS];
                LnvDragItems items = *a->items;
                rl_as_ranges(f, &items, ranges);
                if (f->kind != RL_TABS) rl_move_rows(&f->model, items.ranges, items.range_count, a->place.index);
                else LNV_CHECK_OK(lnv_node_insert_before(ui, f->list, rl_page(f, items.ranges[0].first), rl_page(f, a->place.index)));
            }
        }
        rl_hook(f, RL_IN_DROP);
        /* What has been given to the handler is still what it was. */
        if (a->items->ids == NULL) {
            rl_rows_text(f, rows, a->items);
            RL_SAME(rows, f->rows);
        } else {
            LNV_CHECK(memcmp(ids, a->items->ids, (a->items->count < RL_ROWS ? a->items->count : RL_ROWS) * sizeof(ids[0])) == 0);
        }
        break;
    }
    case LNV_UI_EVENT_DRAG_FINISH: {
        const LnvDragFinishEventArgs *a = (const LnvDragFinishEventArgs *)ev->args;
        f->finishes++;
        rl_check_items(f, a->items);
        rl_rows_text(f, rows, a->items);
        rl_log(f, "finish(%s%s%s %s)", rl_action(a->action), a->remove_source ? " remove" : "", a->cancelled ? " cancelled" : "",
               rows);
        rl_hook(f, RL_IN_FINISH);
        break;
    }
    case LNV_UI_EVENT_SELECTION_CHANGE: f->selections++; break;
    default: break;
    }
}

static void rl_heard(LnvUi *ui, const LnvSemanticEvent *events, uint32_t count, void *user)
{
    RlUi *f = (RlUi *)user;
    uint32_t i;
    LNV_UNUSED(ui);
    for (i = 0u; i < count; ++i) {
        if (events[i].kind == LNV_SEM_EVENT_LIVE_REGION) (void)snprintf(f->said, sizeof(f->said), "%s", events[i].announcement);
    }
}

static void rl_step(RlUi *f, int64_t ms)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    LnvResult r;
    f->now += ms * 1000000LL;
    fi.width = 400.0f;
    fi.height = 300.0f;
    fi.time_ns = f->now;
    LNV_CHECK_OK(lnv_ui_begin_frame(f->ui, &fi));
    r = lnv_ui_update(f->ui);
    LNV_CHECK(r == LNV_OK || (f->no_memory && r == LNV_ERR_OUT_OF_MEMORY));
}

static LnvNode rl_child(RlUi *f, LnvWidgetClassId widget, LnvRect r)
{
    LnvNode n = { 0u };
    LNV_CHECK_OK(lnv_node_create(f->ui, widget, &n));
    LNV_CHECK_OK(lnv_node_append(f->ui, f->board, n));
    LNV_CHECK_OK(lnv_node_set_length(f->ui, n, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(r.x)));
    LNV_CHECK_OK(lnv_node_set_length(f->ui, n, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(r.y)));
    LNV_CHECK_OK(lnv_node_set_length(f->ui, n, LNV_PROP_WIDTH, lnv_length_dp(r.w)));
    LNV_CHECK_OK(lnv_node_set_length(f->ui, n, LNV_PROP_HEIGHT, lnv_length_dp(r.h)));
    return n;
}

static void rl_listen(RlUi *f, LnvNode node)
{
    static const LnvUiEventType types[] = { LNV_UI_EVENT_DRAG_PREPARE, LNV_UI_EVENT_DRAG_OVER,   LNV_UI_EVENT_DRAG_LEAVE,
                                            LNV_UI_EVENT_DROP,         LNV_UI_EVENT_DRAG_FINISH, LNV_UI_EVENT_SELECTION_CHANGE };
    size_t i;
    for (i = 0u; i < sizeof(types) / sizeof(types[0]); ++i) LNV_CHECK_OK(lnv_node_on(f->ui, node, types[i], 0u, rl_handler, f, NULL));
}

static void rl_bind_tree(LnvUi *ui, LnvNode node, const LnvTreeModel *model, uint64_t id, uint32_t depth, bool expanded,
                         bool has_children, void *user)
{
    const RlModel *m = rl_of_tree(model);
    uint32_t row;
    LNV_UNUSED(ui);
    for (row = 0u; row < m->count && 1000u + (uint64_t)m->ids[row] != id; ++row) {}
    LNV_CHECK(depth == 0u && !expanded && !has_children && row < m->count);
    if (row < m->count) rl_bind_node((RlUi *)user, node, &m->base, row);
}

static void rl_unbind_tree(LnvUi *ui, LnvNode node, uint64_t id, void *user)
{
    LNV_UNUSED(id);
    rl_unbind_item(ui, node, user);
}

static void rl_set_delegate(RlUi *f)
{
    if (f->kind == RL_TABS) return;
    if (f->kind == RL_TREE) {
        LnvTreeViewDelegate dg = lnv_tree_view_delegate_default();
        dg.create_item = rl_create_item;
        dg.bind_item = rl_bind_tree;
        dg.unbind_item = rl_unbind_tree;
        dg.user = f;
        LNV_CHECK_OK(lnv_tree_view_set_delegate(f->ui, f->list, &dg));
    } else if (f->kind == RL_TABLE) {
        LnvTableCellDelegate dg = lnv_table_cell_delegate_default();
        dg.create_cell = rl_create_cell;
        dg.bind_cell = rl_bind_cell;
        dg.unbind_cell = rl_unbind_cell;
        dg.user = f;
        LNV_CHECK_OK(lnv_table_view_set_delegate(f->ui, f->list, &dg));
    } else {
        LnvListViewDelegate dg = lnv_list_view_delegate_default();
        dg.create_item = rl_create_item;
        dg.bind_item = rl_bind_item;
        dg.unbind_item = rl_unbind_item;
        dg.user = f;
        LNV_CHECK_OK(lnv_list_view_set_delegate(f->ui, f->list, &dg));
    }
}

static LnvResult rl_set_model(RlUi *f, LnvListModel *m)
{
    if (f->kind == RL_TABS) return LNV_OK;
    if (f->kind == RL_TREE) return lnv_tree_view_set_model(f->ui, f->list, m != NULL ? &((RlModel *)m)->tree : NULL);
    return f->kind == RL_TABLE ? lnv_table_view_set_model(f->ui, f->list, m) : lnv_list_view_set_model(f->ui, f->list, m);
}

static void (*g_rl_log)(void *user, const LnvLogRecord *record); /* for the next context, or NULL */
static const LnvUiDragHost *g_rl_host;                           /* for the next UI, or NULL */

/* A list of `count` rows at (0, 0). Rows are 20 high (a table: below a header of 20) and 200 wide; tiles of a grid 50 by 20;
 * columns of a list that goes sideways 25 wide. */
static bool rl_open_with(RlUi *f, RlKind kind, uint32_t count, bool enable)
{
    LnvContextDesc desc = lnv_context_desc_default();
    const float edge = kind == RL_TABLE || kind == RL_TREE ? 0.0f : 1.0f; /* the border of a list; a table and a tree draw it over the rows */
    memset(f, 0, sizeof(*f));
    f->sink.size = (uint32_t)sizeof(f->sink);
    f->sink.write = g_rl_log;
    f->sink.min_level = LNV_LOG_WARN;
    if (g_rl_log != NULL) desc.log = &f->sink;
    f->kind = kind;
    f->answer = 0xFFu;
    f->moves = true;
    lnv_tracking_allocator_init(&f->tracker, NULL);
    desc.allocator = &f->tracker.iface;
    desc.flags |= LNV_CONTEXT_CHECK_THREAD; /* in a release build as well */
    LNV_CHECK_OK(lnv_context_create(&desc, &f->ctx));
    if (f->ctx == NULL) return false;
    LNV_CHECK_OK(lnv_ui_create(f->ctx, NULL, &f->ui));
    if (f->ui == NULL) return false;
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(f->ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO));
    if (enable) LNV_CHECK_OK(lnv_ui_enable_drag_drop(f->ui, g_rl_host));
    LNV_CHECK_OK(lnv_ui_set_semantic_observer(f->ui, rl_heard, f));
    rl_model_init(&f->model, count, 0u);
    rl_model_init(&f->other, 5u, 50u);
    LNV_CHECK_OK(lnv_node_create(f->ui, LNV_WIDGET_ABSOLUTE, &f->board));
    LNV_CHECK_OK(lnv_node_append(f->ui, lnv_ui_root(f->ui), f->board));
    LNV_CHECK_OK(lnv_node_set_length(f->ui, f->board, LNV_PROP_WIDTH, lnv_length_dp(400.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f->ui, f->board, LNV_PROP_HEIGHT, lnv_length_dp(300.0f)));
    f->list = kind == RL_TABS ? rl_child(f, LNV_WIDGET_TAB_VIEW, lnv_rect(0.0f, 100.0f, 400.0f, 200.0f))
                              : rl_child(f, kind == RL_TREE    ? LNV_WIDGET_TREE_VIEW
                                            : kind == RL_TABLE ? LNV_WIDGET_TABLE_VIEW
                                                               : LNV_WIDGET_LIST_VIEW,
                                         lnv_rect(-edge, -edge, 200.0f + 2.0f * edge, 200.0f + 2.0f * edge));
    f->slot = rl_child(f, LNV_WIDGET_PANEL, lnv_rect(300.0f, 0.0f, 80.0f, 80.0f));
    LNV_CHECK_OK(lnv_node_set_string(f->ui, f->slot, LNV_PROP_DROP_TYPES, "app/row, text/plain"));
    if (kind != RL_TABS) LNV_CHECK_OK(lnv_node_set_enum(f->ui, f->list, LNV_PROP_SELECTION_MODE, 2u));
    LNV_CHECK_OK(lnv_node_set_bool(f->ui, f->list, LNV_PROP_CAN_REORDER, true));
    if (kind == RL_TABS) {
        uint32_t i;
        for (i = 0u; i < count; ++i) {
            LnvNode page = { 0u };
            char title[8];
            (void)snprintf(title, sizeof(title), "%u", (unsigned)i);
            LNV_CHECK_OK(lnv_node_create(f->ui, LNV_WIDGET_PANEL, &page));
            LNV_CHECK_OK(lnv_node_set_string(f->ui, page, LNV_PROP_TAB_VIEW_TITLE, title));
            LNV_CHECK_OK(lnv_node_append(f->ui, f->list, page));
        }
    } else if (kind == RL_TABLE) {
        LnvTableColumnDesc cols[2];
        cols[0] = lnv_table_column_desc_default();
        cols[0].column_id = 1u;
        cols[0].title_utf8 = "a";
        cols[0].width_dip = 80.0f;
        cols[1] = cols[0];
        cols[1].column_id = 2u;
        LNV_CHECK_OK(lnv_node_set_float(f->ui, f->list, LNV_PROP_ROW_HEIGHT, RL_ROW_H));
        LNV_CHECK_OK(lnv_node_set_float(f->ui, f->list, LNV_PROP_HEADER_HEIGHT, RL_ROW_H));
        LNV_CHECK_OK(lnv_table_view_set_columns(f->ui, f->list, cols, 2u));
    } else if (kind == RL_TREE) {
        LNV_CHECK_OK(lnv_node_set_float(f->ui, f->list, LNV_PROP_ITEM_EXTENT, RL_ROW_H));
        LNV_CHECK_OK(lnv_node_set_enum(f->ui, f->list, LNV_PROP_DROP_PLACES, LNV_PROP_DROP_PLACES_BEFORE)); /* as the others */
    } else {
        LNV_CHECK_OK(lnv_node_set_float(f->ui, f->list, LNV_PROP_ITEM_EXTENT, kind == RL_SIDEWAYS ? 25.0f : RL_ROW_H));
        if (kind == RL_SIDEWAYS || kind == RL_SIDE_GRID) LNV_CHECK_OK(lnv_node_set_enum(f->ui, f->list, LNV_PROP_ORIENTATION, 0u));
        if (kind == RL_GRID || kind == RL_SIDE_GRID) LNV_CHECK_OK(lnv_node_set_float(f->ui, f->list, LNV_PROP_MIN_TILE_EXTENT, 50.0f));
    }
    rl_set_delegate(f);
    LNV_CHECK_OK(rl_set_model(f, &f->model.base));
    rl_listen(f, f->list);
    rl_listen(f, f->slot);
    rl_step(f, 16);
    f->len = 0u;
    return true;
}

static bool rl_open(RlUi *f, RlKind kind, uint32_t count) { return rl_open_with(f, kind, count, true); }

static void rl_close(RlUi *f)
{
    LnvAllocStats stats;
    memset(f->hook, 0, sizeof(f->hook));
    lnv_ui_destroy(f->ui);
    lnv_context_destroy(f->ctx);
    lnv_tracking_allocator_stats(&f->tracker, &stats);
    LNV_CHECK_EQ_U64(stats.live_bytes, 0u);
    lnv_tracking_allocator_destroy(&f->tracker);
}

/* ---- input */

static void rl_pointer(RlUi *f, LnvEventType type, LnvPointerType kind, float x, float y, LnvKeyMods mods)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.timestamp_ns = f->now;
    ev.u.pointer.pointer_type = kind;
    ev.u.pointer.pointer_id = kind == LNV_POINTER_TOUCH ? 7u : 0u;
    ev.u.pointer.button = type == LNV_EVENT_POINTER_MOVE ? LNV_BUTTON_NONE : LNV_BUTTON_LEFT;
    ev.u.pointer.x = x;
    ev.u.pointer.y = y;
    ev.u.pointer.mods = mods;
    ev.u.pointer.clicks = 1u;
    (void)lnv_ui_push_event(f->ui, &ev);
}

static void rl_down(RlUi *f, LnvVec2 at, LnvKeyMods mods)
{
    rl_pointer(f, LNV_EVENT_POINTER_DOWN, LNV_POINTER_MOUSE, at.x, at.y, mods);
    rl_step(f, 16);
}

static void rl_to(RlUi *f, LnvVec2 at)
{
    rl_pointer(f, LNV_EVENT_POINTER_MOVE, LNV_POINTER_MOUSE, at.x, at.y, 0u);
    rl_step(f, 16);
}

static void rl_up(RlUi *f, LnvVec2 at)
{
    rl_pointer(f, LNV_EVENT_POINTER_UP, LNV_POINTER_MOUSE, at.x, at.y, 0u);
    rl_step(f, 16);
}

static void rl_click(RlUi *f, LnvVec2 at, LnvKeyMods mods)
{
    rl_down(f, at, mods);
    rl_up(f, at);
}

static void rl_key(RlUi *f, LnvKey key, LnvKeyMods mods)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_KEY_DOWN;
    ev.timestamp_ns = f->now;
    ev.u.key.key = key;
    ev.u.key.mods = mods;
    (void)lnv_ui_push_event(f->ui, &ev);
    ev.type = LNV_EVENT_KEY_UP;
    (void)lnv_ui_push_event(f->ui, &ev);
    rl_step(f, 16);
}

/* In the middle of a row; `part`: how far along the rows, 0 .. 1. Nothing is scrolled. */
static LnvVec2 rl_at(const RlUi *f, uint32_t row, float part)
{
    if (f->kind == RL_TABS) {
        LnvSemanticInfo tab;
        memset(&tab, 0, sizeof(tab));
        tab.size = (uint32_t)sizeof(tab);
        LNV_CHECK_OK(lnv_ui_semantic_info(f->ui, lnv_semantic_id_virtual(f->list, row + 1u), &tab));
        LNV_CHECK(tab.bounds_dip.w > 20.0f);
        return lnv_vec2(tab.bounds_dip.x + part * tab.bounds_dip.w, tab.bounds_dip.y + 0.5f * tab.bounds_dip.h);
    }
    switch (f->kind) {
    case RL_GRID: return lnv_vec2(((float)(row % 4u) + part) * 50.0f, ((float)(row / 4u) + 0.5f) * RL_ROW_H);
    case RL_SIDEWAYS: return lnv_vec2(((float)row + part) * 25.0f, 60.0f);
    case RL_SIDE_GRID: return lnv_vec2(((float)(row / 4u) + 0.5f) * RL_ROW_H, ((float)(row % 4u) + part) * 50.0f);
    case RL_TABLE: return lnv_vec2(30.0f, ((float)row + 1.0f + part) * RL_ROW_H);
    default: return lnv_vec2(30.0f, ((float)row + part) * RL_ROW_H);
    }
}

/* Press `row`, and go far enough for a drag to begin. */
static void rl_lift(RlUi *f, uint32_t row)
{
    LnvVec2 at = rl_at(f, row, 0.5f);
    rl_down(f, at, 0u);
    rl_to(f, lnv_vec2(at.x + 9.0f, at.y));
}

static void rl_select(RlUi *f, uint32_t first, uint32_t last)
{
    rl_click(f, rl_at(f, first, 0.5f), 0u);
    if (last != first) rl_click(f, rl_at(f, last, 0.5f), LNV_MOD_SHIFT);
}

/* The selected rows, by number: "2-4,6". */
static const char *rl_selected(RlUi *f, char out[128])
{
    LnvUiNode_ *n = lnv_ui_get_node_(f->ui, f->list);
    LnvListRange ranges[RL_ROWS];
    LnvDragItems items;
    LnvVec found;
    size_t i;
    if (f->kind == RL_TABS) {
        (void)snprintf(out, 128u, "%d", (int)lnv_node_get_int(f->ui, f->list, LNV_PROP_SELECTED_INDEX));
        return out;
    }
    lnv_vec_init(&found, f->ui->alloc, sizeof(LnvUiListRange_), LNV_ALIGNOF(LnvUiListRange_));
    LNV_CHECK_OK(lnv_uidrag_rows_(f->ui, n)->selected(f->ui, n, &found));
    lnv_w_list_ranges_sort_(&found);
    memset(&items, 0, sizeof(items));
    for (i = 0u; i < found.count && i < RL_ROWS; ++i) {
        const LnvUiListRange_ *r = LNV_VEC_AT(&found, LnvUiListRange_, i);
        ranges[i].first = r->start;
        ranges[i].count = r->end - r->start + 1u;
    }
    items.ranges = ranges;
    items.range_count = (uint32_t)i;
    lnv_vec_destroy(&found);
    rl_rows_text(f, out, &items);
    return out;
}
#define RL_SELECTED(f, want)                                                                                                   \
    do {                                                                                                                       \
        char rl_text_[128];                                                                                                    \
        RL_SAME(rl_selected((f), rl_text_), (want));                                                                     \
    } while (0)

static bool rl_dragging(const RlUi *f) { return lnv_uidrag_get_(f->ui)->own != NULL; }

/* ==== Every way to move rows ================================================================= */

/* Row 2 goes behind row 4, or by one where only that is possible. */
static void test_every_way(void)
{
    enum { MOUSE, PEN, TOUCH, KEY, COMMAND, READER, WAYS };
    int kind, way;
    for (kind = 0; kind < RL_ALL_KINDS; ++kind) {
        for (way = 0; way < WAYS; ++way) {
            RlUi f;
            LnvVec2 from, to;
            char want[256];
            bool pointer = way <= TOUCH;
            if (!rl_open(&f, (RlKind)kind, 7u)) return;
            from = rl_at(&f, 2u, 0.5f);
            to = rl_at(&f, 3u, 0.75f);
            if (way == MOUSE || way == PEN) {
                LnvPointerType type = way == PEN ? LNV_POINTER_PEN : LNV_POINTER_MOUSE;
                rl_pointer(&f, LNV_EVENT_POINTER_DOWN, type, from.x, from.y, 0u);
                rl_pointer(&f, LNV_EVENT_POINTER_MOVE, type, to.x, to.y, 0u);
                rl_step(&f, 16);
                rl_pointer(&f, LNV_EVENT_POINTER_UP, type, to.x, to.y, 0u);
            } else if (way == TOUCH) {
                rl_pointer(&f, LNV_EVENT_POINTER_DOWN, LNV_POINTER_TOUCH, from.x, from.y, 0u);
                rl_step(&f, 600);
                rl_pointer(&f, LNV_EVENT_POINTER_MOVE, LNV_POINTER_TOUCH, to.x, to.y, 0u);
                rl_step(&f, 16);
                rl_pointer(&f, LNV_EVENT_POINTER_UP, LNV_POINTER_TOUCH, to.x, to.y, 0u);
            } else {
                rl_select(&f, 2u, 2u);
                f.len = 0u;
                if (way == KEY) {
                    LnvKey key = RL_IS_COLUMN(kind) || kind == RL_SIDE_GRID ? LNV_KEY_DOWN : LNV_KEY_RIGHT;
                    rl_key(&f, key, LNV_MOD_ALT);
                } else if (way == COMMAND) {
                    LNV_CHECK_OK(lnv_ui_move_selected(f.ui, f.list, 1));
                } else {
                    LnvSemanticId id = lnv_semantic_id_node(f.list);
                    if (kind == RL_TABLE || kind == RL_TREE || kind == RL_TABS) {
                        id.sub_id = 3u;
                    } else {
                        LnvVec2 at = rl_at(&f, 2u, 0.5f);
                        id = lnv_semantic_id_node(lnv_ui_hit_test(f.ui, at));
                    }
                    LNV_CHECK_OK(lnv_ui_semantic_action_ex(f.ui, id, LNV_SEM_ACTION_MOVE_FORWARD, NULL));
                }
            }
            rl_step(&f, 16);
            (void)snprintf(want, sizeof(want), "%sover(4 new move '' 2) drop(4 move '' 2)%s", pointer ? "prepare(2) " : "",
                           pointer ? " finish(move 3)" : "");
            RL_EXPECT(&f, want);
            RL_ORDER(&f, "0 1 3 2 4 5 6");
            LNV_CHECK_EQ_INT(f.place.where, LNV_DROP_BEFORE);
            RL_SELECTED(&f, "3");
            LNV_CHECK(!rl_dragging(&f));
            rl_close(&f);
        }
    }
}

/* Several rows, up and down, in one block and scattered. */
static void test_several_rows(void)
{
    int kind;
    for (kind = 0; kind < RL_KINDS; ++kind) {
        RlUi f;
        if (!rl_open(&f, (RlKind)kind, 8u)) return;
        rl_select(&f, 1u, 3u);
        f.len = 0u;
        rl_lift(&f, 2u);
        LNV_CHECK(rl_dragging(&f));
        rl_to(&f, rl_at(&f, 6u, 0.75f));
        rl_up(&f, rl_at(&f, 6u, 0.75f));
        RL_ORDER(&f, "0 4 5 6 1 2 3 7");
        RL_SAME(f.rows, "1-3");
        LNV_CHECK_EQ_U64(f.place.index, 7u);
        RL_SELECTED(&f, "4-6");
        rl_lift(&f, 5u);
        rl_to(&f, rl_at(&f, 0u, 0.25f));
        rl_up(&f, rl_at(&f, 0u, 0.25f));
        RL_ORDER(&f, "1 2 3 0 4 5 6 7");
        RL_SELECTED(&f, "0-2");
        rl_click(&f, rl_at(&f, 1u, 0.5f), LNV_MOD_CTRL); /* 1 3, and then 5 */
        rl_click(&f, rl_at(&f, 5u, 0.5f), LNV_MOD_CTRL);
        RL_SELECTED(&f, "0,2,5");
        rl_lift(&f, 5u);
        rl_to(&f, rl_at(&f, 4u, 0.25f));
        rl_up(&f, rl_at(&f, 4u, 0.25f));
        RL_SAME(f.rows, "0,2,5");
        RL_ORDER(&f, "2 0 1 3 5 4 6 7");
        RL_SELECTED(&f, "2-4");
        rl_close(&f);
    }
}

/* ==== Selection when the button goes up ====================================================== */

static void rl_turn_round(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    RlUi *f = (RlUi *)user;
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    if (f->turns == 0u) return;
    f->turns--;
    rl_reverse(&f->model);
}

static void test_single_on_release(void)
{
    int kind, on, held;
    LnvSubscription sub;
    for (kind = 0; kind < 2; ++kind) {
        for (on = 0; on < 2; ++on) { /* it is the same in lists whose rows stay where they are */
            RlUi f;
            uint32_t before;
            if (!rl_open(&f, kind == 0 ? RL_LIST : RL_TABLE, 8u)) return;
            LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.list, LNV_PROP_CAN_REORDER, on == 1));
            rl_select(&f, 1u, 4u);
            RL_SELECTED(&f, "1-4");
            before = f.selections;
            rl_down(&f, rl_at(&f, 2u, 0.5f), 0u);
            RL_SELECTED(&f, "1-4");
            LNV_CHECK_EQ_U64(f.selections, before);
            rl_up(&f, rl_at(&f, 2u, 0.5f));
            RL_SELECTED(&f, "2");
            LNV_CHECK_EQ_U64(f.selections, before + 1u);
            /* A row that is not selected, and the only one that is: at once. */
            rl_down(&f, rl_at(&f, 5u, 0.5f), 0u);
            RL_SELECTED(&f, "5");
            LNV_CHECK_EQ_U64(f.selections, before + 2u);
            rl_up(&f, rl_at(&f, 5u, 0.5f));
            LNV_CHECK_EQ_U64(f.selections, before + 2u);
            /* The keys and a finger are as they were. */
            rl_select(&f, 1u, 4u);
            rl_down(&f, rl_at(&f, 2u, 0.5f), LNV_MOD_CTRL);
            RL_SELECTED(&f, "1,3-4");
            rl_up(&f, rl_at(&f, 2u, 0.5f));
            RL_SELECTED(&f, "1,3-4");
            rl_select(&f, 1u, 4u);
            rl_pointer(&f, LNV_EVENT_POINTER_DOWN, LNV_POINTER_TOUCH, 30.0f, rl_at(&f, 2u, 0.5f).y, 0u);
            rl_step(&f, 16);
            RL_SELECTED(&f, "2");
            rl_pointer(&f, LNV_EVENT_POINTER_UP, LNV_POINTER_TOUCH, 30.0f, rl_at(&f, 2u, 0.5f).y, 0u);
            /* What the application selects meanwhile counts. */
            rl_select(&f, 1u, 4u);
            rl_down(&f, rl_at(&f, 2u, 0.5f), 0u);
            if (kind == 0) {
                const uint32_t rows[2] = { 6u, 7u };
                LNV_CHECK_OK(lnv_list_view_set_selection(f.ui, f.list, rows, 2u));
            } else {
                LNV_CHECK_OK(lnv_table_view_set_selected_row(f.ui, f.list, 6u, true));
                LNV_CHECK_OK(lnv_table_view_set_selected_row(f.ui, f.list, 7u, false));
            }
            rl_up(&f, rl_at(&f, 2u, 0.5f));
            RL_SELECTED(&f, "6-7");
            if (kind == 0) { /* also nothing */
                rl_select(&f, 1u, 4u);
                rl_down(&f, rl_at(&f, 2u, 0.5f), 0u);
                LNV_CHECK_OK(lnv_list_view_clear_selection(f.ui, f.list));
                rl_up(&f, rl_at(&f, 2u, 0.5f));
                RL_SELECTED(&f, "");
            }
            rl_select(&f, 1u, 4u); /* and in another model nothing has been pressed */
            rl_down(&f, rl_at(&f, 2u, 0.5f), 0u);
            LNV_CHECK_OK(rl_set_model(&f, &f.other.base));
            LNV_CHECK_OK(rl_set_model(&f, &f.model.base));
            rl_up(&f, rl_at(&f, 2u, 0.5f));
            RL_SELECTED(&f, "");
            /* So does what the keys select. */
            for (held = 0; held < 3; ++held) {
                const char *want = held == 0 ? "0-7" : "0-1,3-7";
                rl_select(&f, 0u, 7u);
                rl_down(&f, rl_at(&f, 2u, 0.5f), 0u);
                rl_key(&f, held == 0 ? (LnvKey)'a' : LNV_KEY_SPACE, LNV_MOD_CTRL);
                if (held == 2) rl_key(&f, LNV_KEY_DOWN, LNV_MOD_CTRL);
                RL_SELECTED(&f, want);
                rl_up(&f, rl_at(&f, 2u, 0.5f));
                RL_SELECTED(&f, want);
            }
            /* A finger selects at once, as before (RFC-0040 §16.1 no. 4). */
            rl_select(&f, 1u, 4u);
            rl_pointer(&f, LNV_EVENT_POINTER_DOWN, LNV_POINTER_TOUCH, rl_at(&f, 2u, 0.5f).x, rl_at(&f, 2u, 0.5f).y, 0u);
            rl_step(&f, 16);
            RL_SELECTED(&f, "2");
            rl_pointer(&f, LNV_EVENT_POINTER_UP, LNV_POINTER_TOUCH, rl_at(&f, 2u, 0.5f).x, rl_at(&f, 2u, 0.5f).y, 0u);
            rl_step(&f, 16);
            /* A list that has become one for a single row does not wait. */
            rl_select(&f, 1u, 4u);
            LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.list, LNV_PROP_SELECTION_MODE, 1u));
            rl_down(&f, rl_at(&f, 2u, 0.5f), 0u);
            RL_SELECTED(&f, "2");
            rl_up(&f, rl_at(&f, 2u, 0.5f));
            LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.list, LNV_PROP_SELECTION_MODE, 2u));
            rl_select(&f, 1u, 4u);
            rl_down(&f, rl_at(&f, 2u, 0.5f), 0u);
            rl_key(&f, LNV_KEY_DOWN, LNV_MOD_CTRL); /* only the row of the keyboard is another one */
            rl_up(&f, rl_at(&f, 2u, 0.5f));
            RL_SELECTED(&f, "1-4");
            /* The row moves while it is held. */
            rl_select(&f, 1u, 4u);
            rl_down(&f, rl_at(&f, 2u, 0.5f), 0u);
            rl_insert(&f.model, 0u, 30u);
            rl_up(&f, rl_at(&f, 2u, 0.5f));
            RL_SELECTED(&f, "3");
            rl_select(&f, 1u, 4u);
            rl_down(&f, rl_at(&f, 2u, 0.5f), 0u);
            rl_reverse(&f.model); /* 9 rows: it is row 6 now */
            rl_up(&f, rl_at(&f, 2u, 0.5f));
            RL_SELECTED(&f, "6");
            /* It is removed while it is held: the row that has come into its place was not pressed. */
            for (held = 0; held < 2; ++held) {
                rl_select(&f, 1u, 4u);
                rl_down(&f, rl_at(&f, 2u, 0.5f), 0u);
                rl_remove(&f.model, 2u, 1u);
                if (held == 1) rl_step(&f, 16);
                rl_up(&f, rl_at(&f, 2u, 0.5f));
                RL_SELECTED(&f, "1-3");
            }
            /* All are turned round again while the list asks where they are, and the button is up before the next update. */
            rl_select(&f, 1u, 4u);
            rl_down(&f, rl_at(&f, 2u, 0.5f), 0u);
            held = (int)f.model.ids[2];
            f.model.turn = 1u;
            rl_reverse(&f.model);
            LNV_CHECK_EQ_U64(f.model.turn, 0u);
            rl_up(&f, rl_at(&f, 2u, 0.5f));
            {
                char want[16];
                uint32_t i;
                for (i = 0u; i < f.model.count && f.model.ids[i] != (uint32_t)held; ++i) {}
                (void)snprintf(want, sizeof(want), "%u", (unsigned)i);
                RL_SELECTED(&f, want);
            }
            /* A row that is not selected does not wait, whatever else is. */
            rl_select(&f, 1u, 4u);
            rl_down(&f, rl_at(&f, 6u, 0.5f), 0u);
            RL_SELECTED(&f, "6");
            rl_up(&f, rl_at(&f, 6u, 0.5f));
            /* Nor does Shift. */
            rl_select(&f, 1u, 4u);
            rl_down(&f, rl_at(&f, 3u, 0.5f), LNV_MOD_SHIFT);
            RL_SELECTED(&f, "1-3");
            rl_up(&f, rl_at(&f, 3u, 0.5f));
            RL_SELECTED(&f, "1-3");
            /* The rows are turned round in the same update as the button comes up. */
            rl_select(&f, 1u, 4u);
            rl_down(&f, rl_at(&f, 2u, 0.5f), 0u);
            LNV_CHECK_OK(lnv_node_on(f.ui, f.board, LNV_UI_EVENT_POINTER_UP, LNV_HANDLER_PREVIEW, rl_turn_round, &f, &sub));
            f.turns = 1u;
            rl_up(&f, rl_at(&f, 2u, 0.5f));
            LNV_CHECK_EQ_U64(f.turns, 0u);
            lnv_ui_unsubscribe(f.ui, sub);
            {
                char want[16];
                (void)snprintf(want, sizeof(want), "%u", (unsigned)f.model.count - 3u);
                RL_SELECTED(&f, want);
            }
            /* The list has stopped selecting anything while the row was held. */
            rl_select(&f, 1u, 4u);
            rl_down(&f, rl_at(&f, 2u, 0.5f), 0u);
            LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.list, LNV_PROP_SELECTION_MODE, 0u));
            before = f.selections;
            rl_up(&f, rl_at(&f, 2u, 0.5f));
            LNV_CHECK_EQ_U64(f.selections, before);
            LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.list, LNV_PROP_SELECTION_MODE, 2u));
            /* Cancelled: nothing changes. */
            rl_select(&f, 1u, 4u);
            rl_down(&f, rl_at(&f, 2u, 0.5f), 0u);
            rl_pointer(&f, LNV_EVENT_POINTER_CANCEL, LNV_POINTER_MOUSE, 30.0f, 50.0f, 0u);
            rl_step(&f, 16);
            RL_SELECTED(&f, "1-4");
            rl_close(&f);
        }
    }
}

/* ==== Places ================================================================================= */

static void rl_place_is(RlUi *f, int line, LnvVec2 at, const char *want)
{
    char got[24];
    rl_to(f, at);
    rl_place_text(got, &f->place);
    if (lnv_uidrag_get_(f->ui)->target.id != f->list.id) (void)snprintf(got, sizeof(got), "-");
    if (strcmp(got, want) != 0) lnv_test_failf(__FILE__, line, "the place at %.0f, %.0f is %s, not %s", (double)at.x, (double)at.y, got, want);
}
#define RL_PLACE(f, at, want) rl_place_is((f), __LINE__, (at), (want))

static void rl_mark_is(RlUi *f, int line, float x, float y, float w, float h)
{
    const LnvUiDrag_ *d = lnv_uidrag_get_(f->ui);
    LnvRect m = d->asks.count > 0u ? LNV_VEC_AT(&d->asks, LnvUiDropAsk_, 0u)->mark : lnv_rect(-1.0f, -1.0f, -1.0f, -1.0f);
    if (fabsf(m.x - x) > 0.01f || fabsf(m.y - y) > 0.01f || fabsf(m.w - w) > 0.01f || fabsf(m.h - h) > 0.01f) {
        lnv_test_failf(__FILE__, line, "kind %d: the mark is %.1f %.1f %.1f %.1f, not %.1f %.1f %.1f %.1f", (int)f->kind, (double)m.x,
                       (double)m.y, (double)m.w, (double)m.h, (double)x, (double)y, (double)w, (double)h);
    }
}
#define RL_MARK(f, x, y, w, h) rl_mark_is((f), __LINE__, (x), (y), (w), (h))

/* Where the line is: in the middle of the gap, as long as a row is wide or a tile is high. The first tile is at (1, 1), inside
 * the border of the list. */
static void test_marks(void)
{
    static const LnvRect before_2[RL_KINDS] = { { 1.0f, 41.0f, 200.0f, 0.0f }, { 101.0f, 1.0f, 0.0f, 20.0f }, { 51.0f, 1.0f, 0.0f, 200.0f },
                                                { 1.0f, 101.0f, 20.0f, 0.0f }, { 0.0f, 60.0f, 200.0f, 0.0f }, { 6.0f, 40.0f, 194.0f, 0.0f } };
    static const LnvRect at_end[RL_KINDS] = { { 1.0f, 121.0f, 200.0f, 0.0f }, { 101.0f, 21.0f, 0.0f, 20.0f }, { 151.0f, 1.0f, 0.0f, 200.0f },
                                              { 21.0f, 101.0f, 20.0f, 0.0f }, { 0.0f, 140.0f, 200.0f, 0.0f }, { 6.0f, 120.0f, 194.0f, 0.0f } };
    static const LnvRect on_1[RL_KINDS] = { { 1.0f, 21.0f, 200.0f, 20.0f }, { 51.0f, 1.0f, 50.0f, 20.0f }, { 26.0f, 1.0f, 25.0f, 200.0f },
                                            { 1.0f, 51.0f, 20.0f, 50.0f }, { 0.0f, 40.0f, 200.0f, 20.0f }, { 0.0f, 20.0f, 200.0f, 20.0f } };
    int kind;
    RlUi f;
    for (kind = 0; kind < RL_KINDS; ++kind) {
        if (!rl_open(&f, (RlKind)kind, 6u)) return;
        rl_lift(&f, 0u);
        rl_to(&f, rl_at(&f, 1u, 0.6f));
        RL_MARK(&f, before_2[kind].x, before_2[kind].y, before_2[kind].w, before_2[kind].h);
        rl_to(&f, rl_at(&f, 2u, 0.4f)); /* the other half of it */
        RL_MARK(&f, before_2[kind].x, before_2[kind].y, before_2[kind].w, before_2[kind].h);
        rl_to(&f, RL_IS_COLUMN(kind) ? lnv_vec2(150.0f, 190.0f) : lnv_vec2(190.0f, 190.0f));
        RL_MARK(&f, at_end[kind].x, at_end[kind].y, at_end[kind].w, at_end[kind].h);
        LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.list, LNV_PROP_DROP_PLACES, LNV_PROP_DROP_PLACES_ON));
        rl_to(&f, rl_at(&f, 1u, 0.6f));
        RL_MARK(&f, on_1[kind].x, on_1[kind].y, on_1[kind].w, on_1[kind].h);
        rl_close(&f);
    }
    if (!rl_open(&f, RL_LIST, 6u)) return;
    LNV_CHECK_OK(lnv_node_set_float(f.ui, f.list, LNV_PROP_GAP, 10.0f));
    rl_step(&f, 16);
    rl_lift(&f, 0u);
    rl_to(&f, lnv_vec2(30.0f, 45.0f)); /* row 1 is from 30 to 50 */
    RL_MARK(&f, 1.0f, 56.0f, 200.0f, 0.0f);
    rl_to(&f, lnv_vec2(30.0f, 3.0f)); /* and nothing is drawn outside of the list */
    RL_MARK(&f, 1.0f, 0.0f, 200.0f, 0.0f);
    rl_close(&f);
    if (!rl_open(&f, RL_GRID, 6u)) return; /* from the right: tile 1 is from 100 to 150 */
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.list, LNV_PROP_DIRECTION, 2u));
    rl_step(&f, 16);
    rl_down(&f, lnv_vec2(175.0f, 10.0f), 0u);
    rl_to(&f, lnv_vec2(130.0f, 10.0f));
    RL_MARK(&f, 151.0f, 1.0f, 0.0f, 20.0f);
    rl_to(&f, lnv_vec2(110.0f, 10.0f));
    RL_MARK(&f, 101.0f, 1.0f, 0.0f, 20.0f);
    rl_close(&f);
}

static void test_places_of_rows(void)
{
    int kind;
    for (kind = 0; kind < RL_KINDS; ++kind) {
        RlUi f;
        LnvVec2 blank;
        if (!rl_open(&f, (RlKind)kind, 6u)) return;
        /* Behind the last row, or tile, but in the list. */
        blank = RL_IS_COLUMN(kind) ? lnv_vec2(150.0f, 190.0f) : lnv_vec2(190.0f, 190.0f);
        rl_lift(&f, 0u);
        RL_PLACE(&f, rl_at(&f, 1u, 0.4f), "1");
        RL_PLACE(&f, rl_at(&f, 1u, 0.6f), "2");
        RL_PLACE(&f, rl_at(&f, 2u, 0.1f), "2");
        RL_PLACE(&f, rl_at(&f, 2u, 0.9f), "3");
        RL_PLACE(&f, blank, "6");
        LNV_CHECK_EQ_U64(f.place.key, 0u);
        if (kind == RL_GRID) RL_PLACE(&f, lnv_vec2(200.5f, 10.0f), "4"); /* on the border: the last tile of the line */
        LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.list, LNV_PROP_DROP_PLACES, LNV_PROP_DROP_PLACES_BOTH));
        RL_PLACE(&f, rl_at(&f, 1u, 0.2f), "1");
        RL_PLACE(&f, rl_at(&f, 1u, 0.3f), "on1");
        RL_PLACE(&f, rl_at(&f, 1u, 0.7f), "on1");
        RL_PLACE(&f, rl_at(&f, 1u, 0.8f), "2");
        RL_PLACE(&f, rl_at(&f, 0u, 0.3f), "0"); /* not on itself, but around it */
        RL_PLACE(&f, rl_at(&f, 0u, 0.7f), "1");
        RL_PLACE(&f, blank, "6");
        LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.list, LNV_PROP_DROP_PLACES, LNV_PROP_DROP_PLACES_ON));
        RL_PLACE(&f, rl_at(&f, 1u, 0.1f), "on1");
        RL_PLACE(&f, rl_at(&f, 1u, 0.9f), "on1");
        RL_PLACE(&f, rl_at(&f, 0u, 0.5f), "-");
        RL_PLACE(&f, blank, "all");
        rl_to(&f, rl_at(&f, 1u, 0.5f));
        rl_up(&f, rl_at(&f, 1u, 0.5f));
        LNV_CHECK_EQ_U64(f.drops, 1u);
        LNV_CHECK_EQ_INT(f.place.where, LNV_DROP_ON);
        LNV_CHECK_EQ_U64(f.place.index, 1u);
        rl_close(&f);
    }
}

/* Rows that are scrolled below a header are not there: they cannot be taken, and nothing goes in front of them. Rows in the
 * padding of a list are seen, and are like the others. */
static void test_rows_that_are_hidden(void)
{
    int kind;
    for (kind = 0; kind < 3; ++kind) { /* 2: a list with contentInsets, which makes only the rows that are seen */
        RlUi f;
        LnvValue v;
        if (!rl_open(&f, kind != 1 ? RL_LIST : RL_TABLE, 40u)) return;
        memset(&v, 0, sizeof(v));
        if (kind != 1) {
            v.type = LNV_VALUE_THICKNESS;
            v.u.thickness.top = 20.0f;
            LNV_CHECK_OK(lnv_node_set(f.ui, f.list, kind == 0 ? LNV_PROP_PADDING : LNV_PROP_CONTENT_INSETS, &v));
        }
        rl_step(&f, 16);
        memset(&v, 0, sizeof(v));
        v.type = LNV_VALUE_POINT;
        v.u.vec2 = lnv_vec2(0.0f, kind == 2 ? 64.0f : 60.0f);
        if (kind == 2) LNV_CHECK_OK(lnv_node_set_float(f.ui, f.list, LNV_PROP_OVERSCAN, 1.0f));
        LNV_CHECK_OK(lnv_node_set(f.ui, f.list, LNV_PROP_SCROLL_OFFSET, &v));
        rl_step(&f, 16);
        rl_down(&f, lnv_vec2(30.0f, 8.0f), 0u);
        rl_to(&f, lnv_vec2(60.0f, 9.0f));
        LNV_CHECK((lnv_ui_hit_test(f.ui, lnv_vec2(30.0f, 8.0f)).id != f.list.id) == (kind != 1)); /* it has a node */
        LNV_CHECK(rl_dragging(&f) == (kind != 1));
        LNV_CHECK_OK(lnv_ui_cancel_drag(f.ui));
        rl_up(&f, lnv_vec2(60.0f, 9.0f));
        rl_down(&f, lnv_vec2(30.0f, 110.0f), 0u);
        rl_to(&f, lnv_vec2(60.0f, 110.0f));
        LNV_CHECK(rl_dragging(&f));
        RL_PLACE(&f, lnv_vec2(60.0f, 5.0f), kind != 1 ? "2" : "3");
        rl_close(&f);
    }
}

/* ---- controls of the application around the list */

static uint32_t g_rl_wrap_count;

static bool rl_wrap_items(const LnvWidgetSelf *self, LnvVec2 pt, LnvDragItems *out)
{
    static uint64_t id;
    LNV_UNUSED(pt);
    id = self->node.id;
    out->ids = &id;
    out->count = g_rl_wrap_count;
    return g_rl_wrap_count < 2u;
}

static void rl_note_items(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LnvDragItems *out = (LnvDragItems *)user;
    LNV_UNUSED(ui);
    *out = *((const LnvDragPrepareEventArgs *)ev->args)->items;
    if (out->ids != NULL && out->count > 0u) out->range_count = out->ids[0] == out->list.id ? 1u : 0u; /* `ids` ends here */
}

/* Between two rows there is none: a press there drags nothing, and a drag puts them there. */
static void test_between_rows(void)
{
    static const RlKind kinds[2] = { RL_LIST, RL_GRID };
    int i;
    for (i = 0; i < 2; ++i) {
        RlUi f;
        LnvVec2 gap = lnv_vec2(30.0f, 25.0f);
        if (!rl_open(&f, kinds[i], 8u)) return;
        LNV_CHECK_OK(lnv_node_set_float(f.ui, f.list, LNV_PROP_GAP, 10.0f)); /* rows, or lines of tiles, at 0, 30 */
        rl_step(&f, 16);
        rl_down(&f, gap, 0u);
        rl_to(&f, lnv_vec2(30.0f, 70.0f));
        LNV_CHECK(!rl_dragging(&f));
        rl_up(&f, lnv_vec2(30.0f, 70.0f));
        LNV_CHECK_EQ_U64(f.drops, 0u);
        rl_down(&f, lnv_vec2(30.0f, 40.0f), 0u);
        rl_to(&f, lnv_vec2(30.0f, 50.0f));
        LNV_CHECK(rl_dragging(&f));
        if (i == 0) RL_PLACE(&f, gap, "1");
        rl_close(&f);
    }
}

/* What is dragged is told by the nearest control that has rows or things, by no other, and by none if it has nothing there. */
static void test_nearest_control(void)
{
    RlUi f;
    LnvWidgetCallbacks cb = lnv_widget_callbacks_init();
    LnvWidgetClassDesc cd;
    LnvWidgetClassId id = 0u;
    LnvNode outer, inner;
    LnvDragItems got;
    uint32_t i;
    if (!rl_open(&f, RL_LIST, 4u)) return;
    cb.drag_items = rl_wrap_items;
    memset(&cd, 0, sizeof(cd));
    cd.size = (uint32_t)sizeof(cd);
    cd.name = "TestWrap";
    cd.base = "Absolute";
    cd.content = LNV_CONTENT_MULTIPLE;
    cd.callbacks = &cb;
    LNV_CHECK_OK(lnv_ui_register_widget(f.ui, &cd, &id));
    outer = rl_child(&f, id, lnv_rect(0.0f, 0.0f, 300.0f, 250.0f));
    LNV_CHECK_OK(lnv_node_create(f.ui, id, &inner));
    LNV_CHECK_OK(lnv_node_append(f.ui, outer, inner));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, inner, LNV_PROP_WIDTH, lnv_length_dp(250.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, inner, LNV_PROP_HEIGHT, lnv_length_dp(250.0f)));
    LNV_CHECK_OK(lnv_node_detach(f.ui, f.list));
    LNV_CHECK_OK(lnv_node_append(f.ui, inner, f.list));
    LNV_CHECK_OK(lnv_node_on(f.ui, outer, LNV_UI_EVENT_DRAG_PREPARE, 0u, rl_note_items, &got, NULL));
    rl_step(&f, 16);
    f.len = 0u;
    g_rl_wrap_count = 1u;
    rl_lift(&f, 1u);
    RL_EXPECT(&f, "prepare(1) over(2 new move '' 1)");
    LNV_CHECK_OK(lnv_ui_cancel_drag(f.ui));
    rl_up(&f, rl_at(&f, 1u, 0.5f));
    memset(&got, 0xA5, sizeof(got));
    rl_down(&f, lnv_vec2(30.0f, 180.0f), 0u); /* the blank space of the list */
    rl_to(&f, lnv_vec2(60.0f, 180.0f));
    rl_up(&f, lnv_vec2(60.0f, 180.0f));
    LNV_CHECK(got.count == 0u && got.ids == NULL && got.ui == NULL && got.list.id == 0u);
    rl_down(&f, lnv_vec2(230.0f, 180.0f), 0u); /* beside the list */
    rl_to(&f, lnv_vec2(230.0f, 200.0f));
    rl_up(&f, lnv_vec2(230.0f, 200.0f));
    LNV_CHECK(got.count == 1u && got.list.id == inner.id && got.range_count == 1u);
    for (i = 0u; i < 2u; ++i) { /* true with nothing, and false */
        g_rl_wrap_count = i * 2u;
        memset(&got, 0xA5, sizeof(got));
        rl_down(&f, lnv_vec2(230.0f, 180.0f), 0u);
        rl_to(&f, lnv_vec2(230.0f, 200.0f));
        rl_up(&f, lnv_vec2(230.0f, 200.0f));
        LNV_CHECK(got.count == 0u && got.ids == NULL && got.ui == NULL && got.list.id == 0u);
    }
    rl_close(&f);
}

/* From right to left the first tile of a line is on the right. */
static void test_grid_from_the_right(void)
{
    RlUi f;
    if (!rl_open(&f, RL_GRID, 6u)) return;
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.list, LNV_PROP_DIRECTION, 2u));
    rl_step(&f, 16);
    rl_down(&f, lnv_vec2(175.0f, 10.0f), 0u); /* tile 0 */
    RL_SELECTED(&f, "0");
    rl_to(&f, lnv_vec2(160.0f, 10.0f));
    RL_PLACE(&f, lnv_vec2(130.0f, 10.0f), "1"); /* the right half of tile 1 */
    RL_PLACE(&f, lnv_vec2(110.0f, 10.0f), "2");
    RL_PLACE(&f, lnv_vec2(130.0f, 30.0f), "5");
    RL_PLACE(&f, lnv_vec2(110.0f, 30.0f), "6");
    RL_PLACE(&f, lnv_vec2(20.0f, 30.0f), "6");
    rl_to(&f, lnv_vec2(110.0f, 10.0f));
    rl_up(&f, lnv_vec2(110.0f, 10.0f));
    RL_ORDER(&f, "1 0 2 3 4 5");
    /* The keys go where the tiles are seen to go. */
    rl_key(&f, LNV_KEY_LEFT, LNV_MOD_ALT);
    RL_ORDER(&f, "1 2 0 3 4 5");
    rl_key(&f, LNV_KEY_RIGHT, LNV_MOD_ALT);
    RL_ORDER(&f, "1 0 2 3 4 5");
    rl_close(&f);
    /* Tiles that follow each other downwards are not turned round. */
    if (!rl_open(&f, RL_SIDE_GRID, 8u)) return;
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.list, LNV_PROP_DIRECTION, 2u));
    rl_step(&f, 16);
    rl_lift(&f, 5u);
    RL_PLACE(&f, rl_at(&f, 2u, 0.2f), "2");
    RL_PLACE(&f, rl_at(&f, 3u, 0.2f), "3");
    LNV_CHECK_OK(lnv_ui_cancel_drag(f.ui));
    rl_up(&f, rl_at(&f, 3u, 0.2f));
    rl_select(&f, 5u, 5u);
    rl_key(&f, LNV_KEY_DOWN, LNV_MOD_ALT);
    RL_ORDER(&f, "0 1 2 3 4 6 5 7");
    rl_key(&f, LNV_KEY_UP, LNV_MOD_ALT);
    RL_ORDER(&f, "0 1 2 3 4 5 6 7");
    rl_close(&f);
    /* The cells of the picture are as they are in the table: the first column is on the right. */
    if (!rl_open(&f, RL_TABLE, 6u)) return;
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.list, LNV_PROP_DIRECTION, 2u));
    rl_step(&f, 16);
    rl_down(&f, lnv_vec2(150.0f, 50.0f), 0u);
    rl_to(&f, lnv_vec2(150.0f, 70.0f));
    LNV_REQUIRE(lnv_uidrag_get_(f.ui)->parts.count == 2u);
    LNV_CHECK_NEAR(LNV_VEC_AT(&lnv_uidrag_get_(f.ui)->parts, LnvUiRowPart_, 0u)->rect.x, 88.0f, 0.01f);
    LNV_CHECK_NEAR(LNV_VEC_AT(&lnv_uidrag_get_(f.ui)->parts, LnvUiRowPart_, 1u)->rect.x, 8.0f, 0.01f);
    rl_close(&f);
    /* In a list the direction changes nothing. */
    if (!rl_open(&f, RL_LIST, 6u)) return;
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.list, LNV_PROP_DIRECTION, 2u));
    rl_step(&f, 16);
    rl_lift(&f, 0u);
    RL_PLACE(&f, rl_at(&f, 2u, 0.4f), "2");
    rl_up(&f, rl_at(&f, 2u, 0.4f));
    RL_ORDER(&f, "1 0 2 3 4 5");
    rl_key(&f, LNV_KEY_DOWN, LNV_MOD_ALT);
    RL_ORDER(&f, "1 2 0 3 4 5");
    rl_close(&f);
}

/* Rows of 10, 20, 30 and 40. */
static void test_uneven_rows(void)
{
    RlUi f;
    if (!rl_open(&f, RL_LIST, 8u)) return;
    f.uneven = true;
    LNV_CHECK_OK(lnv_node_set_float(f.ui, f.list, LNV_PROP_ITEM_EXTENT, 0.0f));
    rl_set_delegate(&f);
    rl_step(&f, 16);
    rl_step(&f, 16);
    rl_down(&f, lnv_vec2(30.0f, 80.0f), 0u); /* row 3: 60 .. 100 */
    RL_SELECTED(&f, "3");
    rl_to(&f, lnv_vec2(45.0f, 80.0f));
    RL_PLACE(&f, lnv_vec2(45.0f, 4.0f), "0");
    RL_PLACE(&f, lnv_vec2(45.0f, 6.0f), "1");
    RL_PLACE(&f, lnv_vec2(45.0f, 44.0f), "2");
    RL_PLACE(&f, lnv_vec2(45.0f, 46.0f), "3");
    RL_PLACE(&f, lnv_vec2(45.0f, 113.0f), "5");
    RL_PLACE(&f, lnv_vec2(45.0f, 119.0f), "5");
    RL_PLACE(&f, lnv_vec2(45.0f, 121.0f), "6");
    rl_up(&f, lnv_vec2(45.0f, 6.0f));
    RL_ORDER(&f, "0 3 1 2 4 5 6 7");
    rl_close(&f);
}

static void test_empty_list(void)
{
    int kind;
    for (kind = 0; kind < 2; ++kind) {
        RlUi f;
        LnvVec2 on_slot = lnv_vec2(340.0f, 40.0f);
        LnvUiDragDesc desc = lnv_ui_drag_desc_default();
        if (!rl_open(&f, kind == 0 ? RL_LIST : RL_TABLE, 0u)) return;
        LNV_CHECK_OK(lnv_node_set_string(f.ui, f.list, LNV_PROP_DROP_TYPES, "text/plain"));
        rl_key(&f, LNV_KEY_DOWN, LNV_MOD_ALT);
        LNV_CHECK_OK(lnv_ui_move_selected(f.ui, f.list, 1));
        rl_down(&f, on_slot, 0u);
        desc.text = "x";
        LNV_CHECK_OK(lnv_ui_start_drag(f.ui, f.slot, &desc));
        RL_PLACE(&f, lnv_vec2(50.0f, 50.0f), "all");
        rl_up(&f, lnv_vec2(50.0f, 50.0f));
        LNV_CHECK_EQ_U64(f.drops, 1u);
        LNV_CHECK_EQ_INT(f.place.where, LNV_DROP_CONTROL);
        rl_close(&f);
    }
}

/* A handler moves rows with a command while the pointer is about to drag one: it is still that one, and not the one that is there now. */
static void rl_do_two_down(RlUi *f) { LNV_CHECK_OK(lnv_ui_move_selected(f->ui, f->list, 2)); }

static void test_command_before_the_drag(void)
{
    int kind;
    for (kind = 0; kind < RL_ALL_KINDS; ++kind) {
        RlUi f;
        if (!rl_open(&f, (RlKind)kind, 6u)) return;
        f.hook[RL_IN_PREPARE] = rl_do_two_down;
        rl_lift(&f, 1u);
        LNV_CHECK_EQ_U64(f.drops, 1u);
        RL_ORDER(&f, "0 2 3 1 4 5");
        rl_to(&f, rl_at(&f, 0u, 0.1f));
        rl_up(&f, rl_at(&f, 0u, 0.1f));
        RL_ORDER(&f, "1 0 2 3 4 5");
        LNV_CHECK_EQ_U64(f.drops, 2u);
        rl_close(&f);
    }
}

/* ==== What is not a move ===================================================================== */

static void test_put_back(void)
{
    int kind;
    for (kind = 0; kind < RL_KINDS; ++kind) {
        RlUi f;
        uint32_t i;
        static const float parts[4][2] = { { 2.0f, 0.9f }, { 3.0f, 0.1f }, { 4.0f, 0.9f }, { 5.0f, 0.1f } };
        if (!rl_open(&f, (RlKind)kind, 8u)) return;
        rl_select(&f, 3u, 4u);
        for (i = 0u; i < 4u; ++i) {
            LnvVec2 at = rl_at(&f, (uint32_t)parts[i][0], parts[i][1]);
            f.len = 0u;
            rl_lift(&f, 3u);
            rl_to(&f, at);
            LNV_CHECK(rl_dragging(&f));
            rl_up(&f, at);
            LNV_CHECK_EQ_U64(f.drops, 0u);
            LNV_CHECK_EQ_U64(f.finishes, i + 1u);
            LNV_CHECK_EQ_U64(f.leaves, i + 1u);
            LNV_CHECK(strstr(f.log, "leave() finish(none 3-4)") != NULL);
            RL_SELECTED(&f, "3-4");
        }
        RL_ORDER(&f, "0 1 2 3 4 5 6 7");
        /* Two that are apart: also between them something changes. */
        rl_click(&f, rl_at(&f, 6u, 0.5f), LNV_MOD_CTRL);
        rl_lift(&f, 3u);
        rl_to(&f, rl_at(&f, 3u, 0.1f));
        rl_up(&f, rl_at(&f, 3u, 0.1f));
        LNV_CHECK_EQ_U64(f.drops, 1u);
        RL_ORDER(&f, "0 1 2 3 4 6 5 7");
        rl_close(&f);
    }
}

static void test_refused(void)
{
    int kind;
    for (kind = 0; kind < RL_ALL_KINDS; ++kind) {
        const LnvKey next = RL_IS_COLUMN(kind) || kind == RL_SIDE_GRID ? LNV_KEY_DOWN : LNV_KEY_RIGHT;
        RlUi f;
        if (!rl_open(&f, (RlKind)kind, 6u)) return;
        f.answer = LNV_DRAG_ACTION_NONE;
        rl_lift(&f, 1u);
        rl_to(&f, rl_at(&f, 3u, 0.9f));
        rl_up(&f, rl_at(&f, 3u, 0.9f));
        LNV_CHECK_EQ_U64(f.drops, 0u);
        LNV_CHECK_EQ_U64(f.finishes, 1u);
        f.len = 0u;
        rl_key(&f, next, LNV_MOD_ALT);
        RL_EXPECT(&f, "over(3 new move '' 1) leave()");
        RL_ORDER(&f, "0 1 2 3 4 5");
        /* One that says nothing about the rows it does not want: nobody has to move them. */
        f.answer = 0xFFu;
        f.moves = false;
        rl_key(&f, next, LNV_MOD_ALT);
        RL_EXPECT(&f, "over(3 new move '' 1) drop(3 move '' 1)");
        RL_ORDER(&f, "0 1 2 3 4 5");
        rl_close(&f);
    }
}

/* One row stays where it is, also when there is nowhere to go. */
static void test_nowhere_to_go(void)
{
    int kind;
    for (kind = 0; kind < RL_ALL_KINDS; ++kind) {
        const LnvKey next = RL_IS_COLUMN(kind) || kind == RL_SIDE_GRID ? LNV_KEY_DOWN : LNV_KEY_RIGHT;
        RlUi f;
        if (!rl_open(&f, (RlKind)kind, 6u)) return;
        rl_lift(&f, 2u);
        rl_to(&f, rl_at(&f, 3u, 0.9f));
        rl_to(&f, rl_at(&f, 2u, 0.6f));
        rl_up(&f, rl_at(&f, 2u, 0.6f));
        LNV_CHECK_EQ_U64(f.drops, 0u);
        LNV_CHECK(strstr(f.log, "leave() finish(none 2)") != NULL);
        RL_SELECTED(&f, "2");
        rl_select(&f, 5u, 5u);
        f.len = 0u;
        f.log[0] = '\0';
        rl_key(&f, next, LNV_MOD_ALT);
        LNV_CHECK_OK(lnv_ui_move_selected(f.ui, f.list, 1));
        LNV_CHECK_OK(lnv_ui_move_selected(f.ui, f.list, 0));
        RL_EXPECT(&f, "");
        LNV_CHECK_OK(lnv_ui_move_selected(f.ui, f.list, -9)); /* as far as it goes */
        RL_EXPECT(&f, "over(0 new move '' 5) drop(0 move '' 5)");
        RL_ORDER(&f, "5 0 1 2 3 4");
        rl_close(&f);
    }
}

/* ==== The keyboard, commands and readers ===================================================== */

static void rl_count_keys(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    ((RlUi *)user)->keys++;
}

static void test_keys(void)
{
    RlUi f;
    int kind;
    for (kind = 0; kind < 2; ++kind) {
        if (!rl_open(&f, kind == 0 ? RL_LIST : RL_TABLE, 7u)) return;
        LNV_CHECK_OK(lnv_node_on(f.ui, f.board, LNV_UI_EVENT_KEY_DOWN, 0u, rl_count_keys, &f, NULL));
        rl_select(&f, 1u, 2u);
        rl_key(&f, LNV_KEY_UP, LNV_MOD_ALT);
        RL_ORDER(&f, "1 2 0 3 4 5 6");
        rl_key(&f, LNV_KEY_UP, LNV_MOD_ALT); /* they are there */
        LNV_CHECK_EQ_U64(f.drops, 1u);
        LNV_CHECK_EQ_U64(f.overs, 1u);
        rl_key(&f, LNV_KEY_DOWN, LNV_MOD_ALT);
        rl_key(&f, LNV_KEY_DOWN, LNV_MOD_ALT);
        RL_ORDER(&f, "0 3 1 2 4 5 6");
        RL_SELECTED(&f, "2-3");
        /* Rows that are apart: first they come together, at the one that is furthest. */
        rl_click(&f, rl_at(&f, 6u, 0.5f), LNV_MOD_CTRL);
        rl_click(&f, rl_at(&f, 0u, 0.5f), LNV_MOD_CTRL);
        RL_SELECTED(&f, "0,2-3,6");
        rl_key(&f, LNV_KEY_DOWN, LNV_MOD_ALT);
        RL_ORDER(&f, "3 4 5 0 1 2 6");
        RL_SELECTED(&f, "3-6");
        rl_click(&f, rl_at(&f, 1u, 0.5f), LNV_MOD_CTRL);
        RL_SELECTED(&f, "1,3-6");
        LNV_CHECK_OK(lnv_ui_move_selected(f.ui, f.list, -3));
        rl_step(&f, 16);
        RL_ORDER(&f, "3 4 0 1 2 6 5");
        /* The selected rows are meant, not the one with the focus. */
        rl_select(&f, 2u, 2u);
        rl_key(&f, LNV_KEY_DOWN, LNV_MOD_CTRL);
        rl_key(&f, LNV_KEY_DOWN, LNV_MOD_CTRL);
        RL_SELECTED(&f, "2");
        rl_key(&f, LNV_KEY_UP, LNV_MOD_ALT);
        RL_ORDER(&f, "3 0 4 1 2 6 5");
        rl_key(&f, LNV_KEY_DOWN, LNV_MOD_ALT);
        RL_ORDER(&f, "3 4 0 1 2 6 5");
        LNV_CHECK_EQ_U64(f.keys, 0u); /* and nobody else hears of any of these keys */
        rl_key(&f, LNV_KEY_LEFT, LNV_MOD_ALT);
        RL_ORDER(&f, "3 4 0 1 2 6 5");
        if (kind == 0) LNV_CHECK_EQ_U64(f.keys, 1u); /* but one that a list has no use for goes on; a table has columns */
        /* With other keys it is not that. */
        rl_select(&f, 2u, 2u);
        rl_key(&f, LNV_KEY_DOWN, (LnvKeyMods)(LNV_MOD_ALT | LNV_MOD_SHIFT));
        rl_key(&f, LNV_KEY_DOWN, (LnvKeyMods)(LNV_MOD_ALT | LNV_MOD_CTRL));
        rl_key(&f, LNV_KEY_DOWN, 0u);
        RL_ORDER(&f, "3 4 0 1 2 6 5");
        if (kind == 1) { /* and other keys do not move rows */
            rl_key(&f, LNV_KEY_HOME, LNV_MOD_ALT);
            rl_key(&f, LNV_KEY_RIGHT, LNV_MOD_ALT);
            RL_ORDER(&f, "3 4 0 1 2 6 5");
        }
        /* Not without canReorder, where Alt is as before. */
        LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.list, LNV_PROP_CAN_REORDER, false));
        rl_select(&f, 2u, 2u);
        rl_key(&f, LNV_KEY_DOWN, LNV_MOD_ALT);
        RL_ORDER(&f, "3 4 0 1 2 6 5");
        RL_SELECTED(&f, "3");
        rl_close(&f);
    }
}

static void test_keys_in_a_grid(void)
{
    RlUi f;
    if (!rl_open(&f, RL_GRID, 10u)) return;
    rl_select(&f, 1u, 1u);
    rl_key(&f, LNV_KEY_DOWN, LNV_MOD_ALT); /* one line, four tiles */
    RL_ORDER(&f, "0 2 3 4 5 1 6 7 8 9");
    rl_key(&f, LNV_KEY_DOWN, LNV_MOD_ALT);
    RL_ORDER(&f, "0 2 3 4 5 6 7 8 9 1");
    RL_SELECTED(&f, "9");
    rl_key(&f, LNV_KEY_DOWN, LNV_MOD_ALT); /* the last line */
    LNV_CHECK_EQ_U64(f.drops, 2u);
    rl_key(&f, LNV_KEY_UP, LNV_MOD_ALT);
    RL_SELECTED(&f, "5");
    rl_key(&f, LNV_KEY_UP, LNV_MOD_ALT);
    RL_ORDER(&f, "0 1 2 3 4 5 6 7 8 9");
    rl_key(&f, LNV_KEY_UP, LNV_MOD_ALT);
    LNV_CHECK_EQ_U64(f.drops, 4u);
    /* From the end of a line to the next one. */
    rl_select(&f, 3u, 3u);
    rl_key(&f, LNV_KEY_RIGHT, LNV_MOD_ALT);
    RL_ORDER(&f, "0 1 2 4 3 5 6 7 8 9");
    /* The last line has two: the end is as far as it goes. */
    rl_select(&f, 7u, 7u);
    rl_key(&f, LNV_KEY_DOWN, LNV_MOD_ALT);
    RL_ORDER(&f, "0 1 2 4 3 5 6 8 9 7");
    rl_close(&f);
    /* Sideways, the lines follow each other to the right. */
    if (!rl_open(&f, RL_SIDE_GRID, 10u)) return;
    rl_select(&f, 1u, 1u);
    rl_key(&f, LNV_KEY_RIGHT, LNV_MOD_ALT);
    RL_ORDER(&f, "0 2 3 4 5 1 6 7 8 9");
    rl_key(&f, LNV_KEY_DOWN, LNV_MOD_ALT);
    RL_ORDER(&f, "0 2 3 4 5 6 1 7 8 9");
    rl_close(&f);
    /* A list that goes sideways has both pairs of keys. */
    if (!rl_open(&f, RL_SIDEWAYS, 4u)) return;
    rl_select(&f, 1u, 1u);
    rl_key(&f, LNV_KEY_RIGHT, LNV_MOD_ALT);
    RL_ORDER(&f, "0 2 1 3");
    rl_key(&f, LNV_KEY_UP, LNV_MOD_ALT);
    RL_ORDER(&f, "0 1 2 3");
    rl_close(&f);
    /* And one that goes down has not. */
    if (!rl_open(&f, RL_LIST, 4u)) return;
    rl_select(&f, 1u, 1u);
    rl_key(&f, LNV_KEY_RIGHT, LNV_MOD_ALT);
    RL_ORDER(&f, "0 1 2 3");
    rl_close(&f);
}

static void test_move_selected(void)
{
    RlUi f;
    int kind;
    for (kind = 0; kind < 2; ++kind) {
        if (!rl_open(&f, kind == 0 ? RL_LIST : RL_TABLE, 7u)) return;
        LNV_CHECK_OK(lnv_ui_move_selected(f.ui, f.list, 1)); /* nothing is selected */
        LNV_CHECK_EQ_U64(f.overs, 0u);
        rl_select(&f, 1u, 1u);
        LNV_CHECK_OK(lnv_ui_move_selected(f.ui, f.list, 0));
        LNV_CHECK_EQ_U64(f.overs, 0u);
        LNV_CHECK_OK(lnv_ui_move_selected(f.ui, f.list, 3));
        RL_ORDER(&f, "0 2 3 4 1 5 6");
        LNV_CHECK_OK(lnv_ui_move_selected(f.ui, f.list, INT32_MAX));
        RL_ORDER(&f, "0 2 3 4 5 6 1");
        LNV_CHECK_OK(lnv_ui_move_selected(f.ui, f.list, 1));
        LNV_CHECK_OK(lnv_ui_move_selected(f.ui, f.list, INT32_MIN));
        RL_ORDER(&f, "1 0 2 3 4 5 6");
        LNV_CHECK_EQ_U64(f.drops, 3u);
        LNV_CHECK_EQ_INT(lnv_ui_move_selected(f.ui, f.slot, 1), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_ui_move_selected(NULL, f.list, 1), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.list, LNV_PROP_CAN_REORDER, false));
        LNV_CHECK_EQ_INT(lnv_ui_move_selected(f.ui, f.list, 1), LNV_ERR_PRECONDITION);
        LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.list, LNV_PROP_CAN_REORDER, true));
        rl_lift(&f, 0u);
        LNV_CHECK_EQ_INT(lnv_ui_move_selected(f.ui, f.list, 1), LNV_ERR_BUSY);
        LNV_CHECK_OK(lnv_ui_cancel_drag(f.ui));
        rl_up(&f, rl_at(&f, 0u, 0.5f));
        lnv_node_destroy(f.ui, f.list);
        LNV_CHECK_EQ_INT(lnv_ui_move_selected(f.ui, f.list, 1), LNV_ERR_STALE_HANDLE);
        rl_close(&f);
    }
    /* Without a selection the row with the focus is meant. A table has none then. */
    if (!rl_open(&f, RL_TABLE, 5u)) return;
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.list, LNV_PROP_SELECTION_MODE, 0u));
    rl_click(&f, rl_at(&f, 2u, 0.5f), 0u);
    LNV_CHECK_OK(lnv_ui_move_selected(f.ui, f.list, 1));
    rl_key(&f, LNV_KEY_DOWN, LNV_MOD_ALT);
    LNV_CHECK_EQ_U64(f.overs, 0u);
    rl_close(&f);
    if (!rl_open(&f, RL_LIST, 5u)) return;
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.list, LNV_PROP_SELECTION_MODE, 0u));
    LNV_CHECK_OK(lnv_ui_move_selected(f.ui, f.list, 1));
    LNV_CHECK_EQ_U64(f.overs, 0u);
    rl_click(&f, rl_at(&f, 2u, 0.5f), 0u);
    rl_key(&f, LNV_KEY_DOWN, LNV_MOD_ALT);
    RL_ORDER(&f, "0 1 3 2 4");
    LNV_CHECK_OK(lnv_ui_move_selected(f.ui, f.list, -1));
    RL_ORDER(&f, "0 1 2 3 4");
    rl_step(&f, 16);
    rl_lift(&f, 3u); /* and it can be dragged */
    rl_to(&f, rl_at(&f, 0u, 0.1f));
    rl_up(&f, rl_at(&f, 0u, 0.1f));
    RL_ORDER(&f, "3 0 1 2 4");
    rl_close(&f);
}

typedef struct RlCall {
    RlUi *f;
    LnvResult result;
} RlCall;

static void rl_move_elsewhere(void *user)
{
    RlCall *c = (RlCall *)user;
    c->result = lnv_ui_move_selected(c->f->ui, c->f->list, 1);
}

/* Not from another thread, not while the tree can only be read, and not without the widgets. */
/* The rows change with one of the questions that a command asks, or in onDrop. Whoever has heard onDragOver hears onDrop or
 * onDragLeave, and the next command works. */
static void rl_do_insert(RlUi *f);
static void rl_do_remove(RlUi *f);
static void rl_do_remove_all(RlUi *f);
static void rl_do_reverse(RlUi *f);
static void rl_do_cancel(RlUi *f) { LNV_CHECK_OK(lnv_ui_cancel_drag(f->ui)); }
static void rl_do_swap(RlUi *f) /* the last two, with a RESET, as an application does it that has no keys */
{
    uint32_t n = f->model.count, id = f->model.ids[n - 1u];
    f->model.ids[n - 1u] = f->model.ids[n - 2u];
    f->model.ids[n - 2u] = id;
    rl_change(&f->model, LNV_LIST_CHANGE_RESET, 0u, 0u, 0u);
}

static void test_commands_and_changes(void)
{
    static const RlHook acts[4] = { rl_do_insert, rl_do_remove, rl_do_remove_all, rl_do_reverse };
    int kind, i;
    uint32_t at;
    LnvValue v;
    for (kind = 0; kind < 2; ++kind) {
        RlUi f;
        for (i = 0; i < 4; ++i) {
            for (at = 0u; at < 12u; ++at) { /* 0: nothing changes, but it is refused */
                if (!rl_open(&f, kind == 0 ? RL_LIST : RL_TABLE, 9u)) return;
                if (i % 2 == 1) LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.list, LNV_PROP_SELECTION_MODE, 1u));
                rl_select(&f, 3u, 3u);
                if (at == 0u) f.answer = LNV_DRAG_ACTION_NONE;
                f.model.act = acts[i];
                f.model.act_on = &f;
                f.model.grow_at = at;
                LNV_CHECK_OK(lnv_ui_move_selected(f.ui, f.list, 1));
                f.model.grow_at = 0u;
                f.model.act = NULL;
                f.answer = 0xFFu;
                LNV_CHECK_EQ_U64(f.overs, f.leaves + f.drops);
                LNV_CHECK(at != 0u || (f.leaves == 1u && f.drops == 0u));
                LNV_CHECK(f.drops == 0u || strlen(f.rows) == 1u); /* it is still one row */
                rl_step(&f, 16);
                rl_select(&f, 0u, 0u);
                f.drops = 0u;
                LNV_CHECK_OK(lnv_ui_move_selected(f.ui, f.list, 1));
                LNV_CHECK_EQ_U64(f.drops, 1u);
                if (lnv_test_current_failed()) {
                    printf("  kind %d, change %d, question %u\n", kind, i, (unsigned)at);
                    rl_close(&f);
                    return;
                }
                rl_close(&f);
            }
        }
        /* A command is no drag: there is nothing to be cancelled. */
        if (!rl_open(&f, kind == 0 ? RL_LIST : RL_TABLE, 9u)) return;
        rl_select(&f, 3u, 3u);
        f.hook[RL_IN_OVER] = rl_do_cancel;
        LNV_CHECK_OK(lnv_ui_move_selected(f.ui, f.list, 1));
        RL_ORDER(&f, "0 1 2 4 3 5 6 7 8");
        LNV_CHECK_EQ_U64(f.finishes, 0u);
        rl_close(&f);
        /* The rows are turned round when a table asks where the selected ones are: it is still those, and no other. */
        for (at = 1u; kind == 1 && at < 3u; ++at) {
            if (!rl_open(&f, RL_TABLE, 9u)) return;
            rl_select(&f, 2u, 3u);
            f.model.turn = at;
            LNV_CHECK_OK(lnv_ui_move_selected(f.ui, f.list, 1));
            LNV_CHECK_EQ_U64(f.model.turn, 0u);
            RL_SAME(f.rows, "5-6");
            RL_ORDER(&f, "8 7 6 5 4 1 3 2 0");
            rl_close(&f);
        }
        /* One more row has come: the last place is behind that. */
        for (at = 1u; at < 9u; ++at) {
            if (!rl_open(&f, kind == 0 ? RL_LIST : RL_TABLE, 9u)) return;
            rl_select(&f, 7u, 7u);
            f.model.act = rl_do_insert;
            f.model.act_on = &f;
            f.model.grow_at = at;
            LNV_CHECK_OK(lnv_ui_move_selected(f.ui, f.list, 1));
            LNV_CHECK_EQ_U64(f.model.ids[f.model.count - 1u], 7u);
            rl_close(&f);
        }
        /* Nobody knows where the rows are after onDrop, but where they were to go. */
        if (!rl_open(&f, kind == 0 ? RL_LIST : RL_TABLE, 9u)) return;
        LNV_CHECK_OK(rl_set_model(&f, NULL));
        f.model.base.vtbl = &rl_without_keys;
        LNV_CHECK_OK(rl_set_model(&f, &f.model.base));
        rl_step(&f, 16);
        rl_select(&f, 7u, 7u);
        f.moves = false;
        f.hook[RL_IN_DROP] = rl_do_swap;
        f.said[0] = '\0';
        LNV_CHECK_OK(lnv_ui_move_selected(f.ui, f.list, 1));
        rl_step(&f, 16);
        RL_ORDER(&f, "0 1 2 3 4 5 6 8 7");
        RL_SAME(f.said, "Moved to 9 of 9");
        rl_close(&f);
        /* The rows can be seen afterwards, on both sides. */
        if (!rl_open(&f, kind == 0 ? RL_LIST : RL_TABLE, 40u)) return;
        rl_select(&f, 1u, 1u);
        LNV_CHECK_OK(lnv_ui_move_selected(f.ui, f.list, 28));
        rl_step(&f, 16);
        LNV_CHECK_OK(lnv_node_get(f.ui, f.list, LNV_PROP_SCROLL_OFFSET, &v));
        LNV_CHECK_NEAR(v.u.vec2.y, (30.0f - (kind == 0 ? 10.0f : 9.0f)) * RL_ROW_H, 0.01f);
        LNV_CHECK_OK(lnv_ui_move_selected(f.ui, f.list, -26));
        rl_step(&f, 16);
        LNV_CHECK_OK(lnv_node_get(f.ui, f.list, LNV_PROP_SCROLL_OFFSET, &v));
        LNV_CHECK_NEAR(v.u.vec2.y, 3.0f * RL_ROW_H, 0.01f);
        rl_close(&f);
    }
}

static void test_move_selected_refuses(void)
{
    RlUi f;
    RlCall call;
    LnvThread *thread = NULL;
    LnvUi *plain = NULL;
    if (!rl_open(&f, RL_LIST, 5u)) return;
    rl_select(&f, 1u, 1u);
    call.f = &f;
    call.result = LNV_OK;
    LNV_REQUIRE(lnv_thread_create(NULL, rl_move_elsewhere, &call, "ui_reorder", &thread) == LNV_OK);
    lnv_thread_join(thread);
    LNV_CHECK_EQ_INT(call.result, LNV_ERR_WRONG_THREAD);
    lnv_ui_begin_read_only_(f.ui);
    LNV_CHECK_EQ_INT(lnv_ui_move_selected(f.ui, f.list, 1), LNV_ERR_PRECONDITION);
    lnv_ui_end_read_only_(f.ui);
    LNV_CHECK_EQ_U64(f.overs + f.drops, 0u);
    LNV_CHECK_OK(lnv_ui_create(f.ctx, NULL, &plain));
    LNV_CHECK_OK(lnv_ui_enable_drag_drop(plain, NULL));
    LNV_CHECK_EQ_INT(lnv_ui_move_selected(plain, lnv_ui_root(plain), 1), LNV_ERR_INVALID_ARGUMENT);
    lnv_ui_destroy(plain);
    rl_close(&f);
}

/* A reader moves the row that it is on: with the selection, if that is a part of it. */
static void test_reader_actions(void)
{
    int kind;
    for (kind = 0; kind < 2; ++kind) {
        RlUi f;
        uint32_t row;
        if (!rl_open(&f, kind == 0 ? RL_LIST : RL_TABLE, 7u)) return;
        rl_select(&f, 1u, 2u);
        for (row = 5u; row > 0u; row = row == 5u ? 2u : 0u) {
            LnvSemanticId id = lnv_semantic_id_node(f.list);
            LnvSemanticInfo info;
            memset(&info, 0, sizeof(info));
            info.size = (uint32_t)sizeof(info);
            if (kind == 1) id.sub_id = row + 1u;
            else id = lnv_semantic_id_node(lnv_ui_hit_test(f.ui, rl_at(&f, row, 0.5f)));
            LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, id, &info));
            LNV_CHECK((info.base.actions & LNV_SEM_ACTION_MOVE_BACKWARD) != 0u && (info.base.actions & LNV_SEM_ACTION_MOVE_FORWARD) != 0u);
            LNV_CHECK_OK(lnv_ui_semantic_action_ex(f.ui, id, LNV_SEM_ACTION_MOVE_BACKWARD, NULL));
            RL_SAME(f.rows, row == 5u ? "5" : "1-2");
            rl_step(&f, 16);
        }
        RL_ORDER(&f, "1 2 0 3 5 4 6");
        {   /* the other actions are what they were */
            LnvSemanticId id = lnv_semantic_id_node(f.list);
            if (kind == 1) id.sub_id = 4u;
            else id = lnv_semantic_id_node(lnv_ui_hit_test(f.ui, rl_at(&f, 3u, 0.5f)));
            LNV_CHECK_OK(lnv_ui_semantic_action_ex(f.ui, id, LNV_SEM_ACTION_SELECT, NULL));
            RL_SELECTED(&f, kind == 0 ? "0-1,3" : "3");
            RL_ORDER(&f, "1 2 0 3 5 4 6");
        }
        LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.list, LNV_PROP_CAN_REORDER, false));
        {
            LnvSemanticId id = lnv_semantic_id_node(f.list);
            LnvSemanticInfo info;
            if (kind == 1) id.sub_id = 2u;
            else id = lnv_semantic_id_node(lnv_ui_hit_test(f.ui, rl_at(&f, 1u, 0.5f)));
            LNV_CHECK(lnv_ui_semantic_action_ex(f.ui, id, LNV_SEM_ACTION_MOVE_BACKWARD, NULL) != LNV_OK);
            memset(&info, 0, sizeof(info));
            info.size = (uint32_t)sizeof(info);
            LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, id, &info));
            LNV_CHECK_EQ_U64(info.base.actions & (LNV_SEM_ACTION_MOVE_BACKWARD | LNV_SEM_ACTION_MOVE_FORWARD), 0u);
        }
        rl_close(&f);
    }
}

#define RL_SAID(f, want)                                                                                                       \
    do {                                                                                                                       \
        rl_step((f), 16);                                                                                                      \
        RL_SAME((f)->said, (want));                                                                                            \
        (f)->said[0] = '\0';                                                                                                   \
    } while (0)

static void test_announcements(void)
{
    RlUi f;
    LnvUiDragDesc desc = lnv_ui_drag_desc_default();
    LnvUiStringEntry words[2];
    static const char *const types[] = { "text/plain" };
    LnvDropInput in = lnv_drop_input_default();
    LnvDropReply reply;
    LnvVec2 at;
    if (!rl_open(&f, RL_LIST, 6u)) return;
    f.said[0] = '\0';
    rl_select(&f, 1u, 2u);
    rl_key(&f, LNV_KEY_DOWN, LNV_MOD_ALT);
    RL_SAID(&f, "Moved to 3 of 6");
    rl_key(&f, LNV_KEY_DOWN, LNV_MOD_ALT);
    rl_key(&f, LNV_KEY_DOWN, LNV_MOD_ALT);
    RL_SAID(&f, "Moved to 5 of 6");
    rl_key(&f, LNV_KEY_DOWN, LNV_MOD_ALT);
    RL_SAID(&f, "");
    rl_lift(&f, 5u);
    rl_to(&f, rl_at(&f, 0u, 0.1f));
    RL_SAID(&f, ""); /* only what comes of it */
    rl_up(&f, rl_at(&f, 0u, 0.1f));
    RL_SAID(&f, "Moved to 1 of 6");
    rl_lift(&f, 0u); /* put back */
    rl_to(&f, rl_at(&f, 1u, 0.5f));
    rl_up(&f, rl_at(&f, 1u, 0.5f));
    RL_SAID(&f, "");
    rl_lift(&f, 0u);
    rl_to(&f, lnv_vec2(250.0f, 100.0f));
    rl_up(&f, lnv_vec2(250.0f, 100.0f));
    RL_SAID(&f, "Cannot drop here");
    rl_lift(&f, 0u);
    rl_key(&f, LNV_KEY_ESCAPE, 0u);
    rl_up(&f, rl_at(&f, 0u, 0.5f));
    RL_SAID(&f, "Drag cancelled");
    /* A finger that has only pressed long has not dragged anything. */
    at = rl_at(&f, 2u, 0.5f);
    rl_pointer(&f, LNV_EVENT_POINTER_DOWN, LNV_POINTER_TOUCH, at.x, at.y, 0u);
    rl_step(&f, 16);
    rl_step(&f, 600);
    LNV_CHECK(rl_dragging(&f));
    rl_pointer(&f, LNV_EVENT_POINTER_UP, LNV_POINTER_TOUCH, at.x, at.y, 0u);
    rl_step(&f, 16);
    LNV_CHECK(!rl_dragging(&f));
    RL_SAID(&f, "");
    /* Something else, elsewhere. */
    rl_select(&f, 2u, 4u);
    rl_down(&f, rl_at(&f, 3u, 0.5f), 0u);
    desc.text = "x";
    LNV_CHECK_OK(lnv_ui_start_drag(f.ui, f.list, &desc));
    rl_to(&f, lnv_vec2(340.0f, 40.0f));
    rl_up(&f, lnv_vec2(340.0f, 40.0f));
    RL_SAID(&f, "Dropped 3 items");
    /* From another program, which does not say how many. */
    in.phase = LNV_DROP_PHASE_DROP;
    in.position = lnv_vec2(340.0f, 40.0f);
    in.allowed = LNV_DRAG_ACTION_COPY;
    in.types = types;
    in.type_count = 1u;
    in.type = types[0];
    in.phase = LNV_DROP_PHASE_OVER;
    LNV_CHECK_OK(lnv_ui_drop_input(f.ui, LNV_VIEWPORT_MAIN, &in, &reply));
    LNV_CHECK_EQ_INT(lnv_ui_move_selected(f.ui, f.list, 1), LNV_ERR_BUSY); /* one drag at a time */
    in.phase = LNV_DROP_PHASE_DROP;
    in.data = (const uint8_t *)"x";
    in.data_size = 1u;
    LNV_CHECK_OK(lnv_ui_drop_input(f.ui, LNV_VIEWPORT_MAIN, &in, &reply));
    LNV_CHECK_EQ_INT(reply.action, LNV_DRAG_ACTION_COPY);
    RL_SAID(&f, "Dropped 1 items");
    LNV_CHECK_OK(lnv_node_set_string(f.ui, f.slot, LNV_PROP_DROP_TYPES, "text/html"));
    LNV_CHECK_OK(lnv_ui_drop_input(f.ui, LNV_VIEWPORT_MAIN, &in, &reply));
    LNV_CHECK_EQ_INT(reply.action, LNV_DRAG_ACTION_NONE);
    RL_SAID(&f, "");
    /* In another language, and with the numbers the other way round. */
    words[0].id = LNV_UI_STR_DRAG_MOVED;
    words[0].utf8 = "{1} Zeilen (1}, jetzt {0}{2}";
    words[1].id = LNV_UI_STR_DRAG_CANCELLED;
    words[1].utf8 = "";
    LNV_CHECK_OK(lnv_ui_set_string_overrides(f.ui, words, 2u));
    rl_select(&f, 1u, 1u);
    rl_key(&f, LNV_KEY_UP, LNV_MOD_ALT);
    RL_SAID(&f, "6 Zeilen (1}, jetzt 1{2}");
    rl_close(&f);
}

/* ==== What is dragged besides the rows ======================================================= */

/* A list that gives files away and changes the order of its own rows as well: one handler for both. */
static LnvUiDragDesc g_rl_desc;
static LnvResult g_rl_started;

static void rl_start_with_desc(RlUi *f) { g_rl_started = lnv_ui_start_drag(f->ui, f->list, &g_rl_desc); }

static void rl_set_actions(RlUi *f, LnvDragAction actions)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_FLAGS;
    v.u.bits = actions;
    LNV_CHECK_OK(lnv_node_set(f->ui, f->list, LNV_PROP_DROP_ACTIONS, &v));
}

static void test_with_content(void)
{
    int kind;
    for (kind = 0; kind < 2; ++kind) {
        RlUi f;
        if (!rl_open(&f, kind == 0 ? RL_LIST : RL_TABLE, 6u)) return;
        LNV_CHECK_OK(lnv_node_set_string(f.ui, f.list, LNV_PROP_DROP_TYPES, "app/row, text/plain"));
        rl_set_actions(&f, LNV_DRAG_ACTION_COPY);
        g_rl_desc = lnv_ui_drag_desc_default();
        g_rl_desc.allowed = LNV_DRAG_ACTION_COPY;
        g_rl_desc.text = "row";
        g_rl_desc.local_type = "app/row";
        g_rl_desc.local = &f;
        f.hook[RL_IN_PREPARE] = rl_start_with_desc;
        rl_lift(&f, 1u);
        LNV_CHECK_OK(g_rl_started);
        rl_pointer(&f, LNV_EVENT_POINTER_MOVE, LNV_POINTER_MOUSE, 30.0f, rl_at(&f, 3u, 0.9f).y, LNV_MOD_CTRL);
        rl_step(&f, 16);
        f.len = 0u;
        rl_up(&f, rl_at(&f, 3u, 0.9f));
        RL_EXPECT(&f, "over(4 move '' 1) drop(4 move '' 1) finish(move 3)"); /* never `remove`: they are still there */
        RL_ORDER(&f, "0 2 3 1 4 5");
        f.hook[RL_IN_PREPARE] = rl_start_with_desc;
        rl_lift(&f, 0u);
        rl_to(&f, lnv_vec2(340.0f, 40.0f));
        f.len = 0u;
        rl_up(&f, lnv_vec2(340.0f, 40.0f));
        RL_EXPECT(&f, "drop(slot all copy 'app/row' 0) finish(copy 0)");
        /* Without canReorder it is as the application says. */
        LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.list, LNV_PROP_CAN_REORDER, false));
        f.moves = false;
        f.hook[RL_IN_PREPARE] = rl_start_with_desc;
        rl_lift(&f, 0u);
        rl_to(&f, rl_at(&f, 3u, 0.9f));
        f.len = 0u;
        rl_up(&f, rl_at(&f, 3u, 0.9f));
        RL_EXPECT(&f, "drop(4 copy 'app/row' 0) finish(copy 0)");
        rl_close(&f);
    }
}

static void rl_ask_for_text(RlUi *f) { LNV_CHECK_OK(lnv_ui_drop_accept(f->ui, LNV_DRAG_ACTION_MOVE, "text/plain")); }
static void rl_ask_for_nothing(RlUi *f) { LNV_CHECK_OK(lnv_ui_drop_accept(f->ui, LNV_DRAG_ACTION_MOVE, "")); }

static void rl_ask_for_both(RlUi *f) /* the last word counts */
{
    rl_ask_for_text(f);
    rl_ask_for_nothing(f);
}

static void rl_ask_wrongly(RlUi *f)
{
    LNV_CHECK_EQ_INT(lnv_ui_drop_accept(f->ui, LNV_DRAG_ACTION_COPY, NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_ui_drop_accept(f->ui, LNV_DRAG_ACTION_MOVE, "text/html"), LNV_ERR_INVALID_ARGUMENT);
}

static void test_asking_for_a_type(void)
{
    static const RlHook hooks[4] = { rl_ask_for_text, rl_ask_for_nothing, rl_ask_wrongly, rl_ask_for_both };
    static const char *const want[4] = { "drop(4 move 'text/plain' 1) finish(move 3)", "drop(4 move '' 1) finish(move 3)",
                                         "drop(4 move '' 1) finish(move 3)", "drop(4 move '' 1) finish(move 3)" };
    int i;
    for (i = 0; i < 4; ++i) {
        RlUi f;
        if (!rl_open(&f, RL_LIST, 6u)) return;
        g_rl_desc = lnv_ui_drag_desc_default();
        g_rl_desc.text = "row";
        f.hook[RL_IN_PREPARE] = rl_start_with_desc;
        rl_down(&f, rl_at(&f, 1u, 0.5f), 0u);
        f.hook[RL_IN_OVER] = hooks[i];
        rl_to(&f, rl_at(&f, 3u, 0.9f));
        f.len = 0u;
        rl_up(&f, rl_at(&f, 3u, 0.9f));
        RL_EXPECT(&f, want[i]);
        rl_close(&f);
    }
}

static void rl_handle_prepare(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(user);
    ev->handled = true;
}

/* Who gets onDragPrepare: everybody up to the list, and nobody around it. */
static int g_rl_errors;

static void rl_count_errors(void *user, const LnvLogRecord *record)
{
    LNV_UNUSED(user);
    if (record->level >= LNV_LOG_ERROR) g_rl_errors++;
}

static void rl_bad_start(RlUi *f);
static void rl_bad_off(RlUi *f);
static void rl_bad_destroy(RlUi *f);

static void rl_start_and_cancel(RlUi *f)
{
    rl_bad_start(f);
    LNV_CHECK_OK(lnv_ui_cancel_drag(f->ui));
}

static void test_who_starts(void)
{
    RlUi f;
    LnvSubscription sub = { 0u };
    int i;
    g_rl_errors = 0;
    g_rl_log = rl_count_errors;
    if (!rl_open(&f, RL_LIST, 6u)) return;
    g_rl_log = NULL;
    rl_listen(&f, f.board);
    rl_lift(&f, 1u);
    LNV_CHECK(rl_dragging(&f));
    RL_EXPECT(&f, "prepare(1) over(2 new move '' 1)");
    LNV_CHECK_OK(lnv_ui_cancel_drag(f.ui));
    rl_up(&f, rl_at(&f, 1u, 0.5f));
    f.len = 0u;
    /* The blank space has no rows: then the ones around it are asked. */
    rl_down(&f, lnv_vec2(30.0f, 180.0f), 0u);
    rl_to(&f, lnv_vec2(60.0f, 180.0f));
    LNV_CHECK(!rl_dragging(&f));
    RL_EXPECT(&f, "prepare() prepare(board )");
    rl_up(&f, lnv_vec2(60.0f, 180.0f));
    /* An application that uses the movement for something else. */
    LNV_CHECK_OK(lnv_node_on(f.ui, f.list, LNV_UI_EVENT_DRAG_PREPARE, 0u, rl_handle_prepare, NULL, &sub));
    rl_lift(&f, 1u);
    LNV_CHECK(!rl_dragging(&f));
    rl_up(&f, rl_at(&f, 1u, 0.5f));
    lnv_ui_unsubscribe(f.ui, sub);
    for (i = 0; i < 4; ++i) { /* a handler of onDragPrepare that begins a drag, begins and ends one, or changes the list */
        static const RlHook hooks[4] = { rl_bad_start, rl_start_and_cancel, rl_bad_off, rl_bad_destroy };
        f.hook[RL_IN_PREPARE] = hooks[i];
        f.finishes = 0u;
        rl_lift(&f, 1u);
        LNV_CHECK(rl_dragging(&f) == (i == 0));
        LNV_CHECK_EQ_U64(f.finishes, i == 1 ? 1u : 0u);
        LNV_CHECK_OK(lnv_ui_cancel_drag(f.ui));
        rl_up(&f, rl_at(&f, 1u, 0.5f));
        if (i == 2) LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.list, LNV_PROP_CAN_REORDER, true));
    }
    rl_close(&f);
    if (!rl_open(&f, RL_LIST, 6u)) return;
    rl_listen(&f, f.board);
    /* A list that nobody can put in order is as before. */
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.list, LNV_PROP_CAN_REORDER, false));
    rl_lift(&f, 1u);
    LNV_CHECK(!rl_dragging(&f));
    RL_EXPECT(&f, "prepare(1) prepare(board 1)");
    rl_close(&f);
    LNV_CHECK_EQ_INT(g_rl_errors, 0); /* nothing has been tried that cannot work */
}

/* ==== The rows change while they are dragged ================================================= */

/* ---- a host */

typedef struct RlHost {
    LnvDataOffer offer;
    void *session;
    uint32_t prepared, started, cancelled;
} RlHost;

static void rl_host_prepare(void *user, LnvViewportId viewport)
{
    LNV_UNUSED(viewport);
    ((RlHost *)user)->prepared++;
}

static LnvResult rl_host_start(void *user, LnvViewportId viewport, const LnvDataOffer *offer, LnvDragAction allowed, void *session,
                               uint64_t *out_drag_id)
{
    RlHost *h = (RlHost *)user;
    LNV_UNUSED(viewport);
    LNV_UNUSED(allowed);
    h->session = session;
    h->offer = *offer;
    h->started++;
    *out_drag_id = 1u;
    return LNV_OK;
}

static void rl_host_cancel(void *user, uint64_t drag_id)
{
    LNV_UNUSED(drag_id);
    ((RlHost *)user)->cancelled++;
}

/* Rows without content are of no use in another window. With content they are like any other drag, and once the system has it
 * there is nothing to be said to users of a screen reader. */
static void test_leaves_the_window(void)
{
    int kind;
    for (kind = 0; kind < 2; ++kind) {
        RlUi f;
        RlHost h;
        LnvUiDragHost host = lnv_ui_drag_host_default();
        bool opened;
        memset(&h, 0, sizeof(h));
        host.user = &h;
        host.prepare = rl_host_prepare;
        host.start = rl_host_start;
        host.cancel = rl_host_cancel;
        g_rl_host = &host;
        opened = rl_open(&f, kind == 0 ? RL_LIST : RL_TABLE, 7u);
        g_rl_host = NULL;
        if (!opened) return;
        rl_lift(&f, 2u);
        rl_to(&f, lnv_vec2(-50.0f, -50.0f));
        rl_step(&f, 16);
        LNV_CHECK(rl_dragging(&f) && h.started == 0u && h.prepared == 0u);
        rl_to(&f, rl_at(&f, 4u, 0.9f)); /* and back */
        rl_up(&f, rl_at(&f, 4u, 0.9f));
        RL_ORDER(&f, "0 1 3 4 2 5 6");
        g_rl_desc = lnv_ui_drag_desc_default();
        g_rl_desc.text = "row";
        f.hook[RL_IN_PREPARE] = rl_start_with_desc;
        rl_lift(&f, 2u);
        LNV_CHECK_EQ_U64(h.prepared, 1u);
        f.said[0] = '\0';
        rl_to(&f, lnv_vec2(-50.0f, -50.0f));
        rl_step(&f, 16);
        LNV_CHECK_EQ_U64(h.started, 1u);
        LNV_CHECK_OK(lnv_ui_cancel_drag(f.ui));
        rl_step(&f, 16);
        LNV_CHECK_EQ_U64(h.cancelled, 1u);
        LNV_CHECK(!rl_dragging(&f));
        RL_SAME(f.said, "");
        if (h.offer.release != NULL) h.offer.release(h.offer.user);
        rl_close(&f);
    }
}

/* The places of another list have nothing to do with the numbers of the dragged rows. */
static void rl_refuse(LnvUi *ui, LnvUiEvent *ev, void *user);
static void rl_do_insert(RlUi *f);

static void test_to_another_list(void)
{
    int kind;
    for (kind = 0; kind < 4; ++kind) { /* 2, 3: while it lands a row comes in where it is from, which is not where it goes to */
        RlUi f;
        LnvNode mine, there;
        LnvVec2 at;
        if (!rl_open(&f, kind % 2 == 0 ? RL_LIST : RL_TABLE, 7u)) return;
        mine = f.list;
        there = rl_child(&f, kind % 2 == 0 ? LNV_WIDGET_LIST_VIEW : LNV_WIDGET_TABLE_VIEW, lnv_rect(210.0f, 100.0f, 80.0f, 180.0f));
        LNV_CHECK_OK(lnv_node_set_string(f.ui, there, LNV_PROP_DROP_TYPES, "text/plain"));
        if (kind % 2 == 0) {
            LNV_CHECK_OK(lnv_node_set_float(f.ui, there, LNV_PROP_ITEM_EXTENT, RL_ROW_H));
        } else {
            LnvTableColumnDesc col = lnv_table_column_desc_default();
            col.column_id = 1u;
            col.title_utf8 = "a";
            LNV_CHECK_OK(lnv_node_set_float(f.ui, there, LNV_PROP_ROW_HEIGHT, RL_ROW_H));
            LNV_CHECK_OK(lnv_node_set_float(f.ui, there, LNV_PROP_HEADER_HEIGHT, RL_ROW_H));
            LNV_CHECK_OK(lnv_table_view_set_columns(f.ui, there, &col, 1u));
        }
        rl_listen(&f, there);
        f.list = there;
        rl_set_delegate(&f);
        LNV_CHECK_OK(rl_set_model(&f, &f.other.base));
        f.list = mine;
        rl_step(&f, 16);
        g_rl_desc = lnv_ui_drag_desc_default();
        g_rl_desc.text = "row";
        f.hook[RL_IN_PREPARE] = rl_start_with_desc;
        rl_lift(&f, 2u);
        at = lnv_vec2(250.0f, 100.0f + (kind % 2 == 0 ? 0.0f : RL_ROW_H) + 2.1f * RL_ROW_H); /* before the third row there, too */
        rl_to(&f, at);
        if (kind >= 2) {
            LnvNode inside = lnv_ui_hit_test(f.ui, at);
            LNV_REQUIRE(inside.id != there.id);
            LNV_CHECK_OK(lnv_node_set_string(f.ui, inside, LNV_PROP_DROP_TYPES, "text/plain"));
            LNV_CHECK_OK(lnv_node_on(f.ui, inside, LNV_UI_EVENT_DRAG_OVER, 0u, rl_refuse, &f, NULL));
            LNV_CHECK_OK(lnv_node_on(f.ui, inside, LNV_UI_EVENT_DRAG_LEAVE, 0u, rl_refuse, &f, NULL));
            rl_step(&f, 16);
            f.hook[RL_IN_LEAVE] = rl_do_insert;
        }
        f.len = 0u;
        f.said[0] = '\0';
        rl_up(&f, at);
        RL_EXPECT(&f, kind < 2 ? "drop(board 2 move 'text/plain' 2) finish(move remove 2)"
                               : "drop(board 2 move 'text/plain' 3) finish(move remove 3)");
        RL_SAME(f.said, "Dropped 1 items");
        rl_close(&f);
    }
}

static void rl_do_insert(RlUi *f) { rl_insert(&f->model, 1u, 40u); }
static void rl_do_insert_inside(RlUi *f) { rl_insert(&f->model, 4u, 40u); }
static void rl_do_remove(RlUi *f) { rl_remove(&f->model, 0u, 2u); }
static void rl_do_remove_some(RlUi *f) { rl_remove(&f->model, 2u, 2u); }
static void rl_do_remove_all(RlUi *f) { rl_remove(&f->model, 2u, 4u); }
static void rl_do_remove_next(RlUi *f) { rl_remove(&f->model, 5u, 1u); }
static void rl_do_remove_four(RlUi *f) { rl_remove(&f->model, 4u, 1u); }
static void rl_do_front(RlUi *f) /* row 3 */
{
    const LnvListRange one = { 3u, 1u };
    rl_move_rows(&f->model, &one, 1u, 0u);
}
static void rl_do_reverse(RlUi *f) { rl_reverse(&f->model); }
static void rl_do_update(RlUi *f) { rl_change(&f->model, LNV_LIST_CHANGE_UPDATE, 0u, f->model.count, 0u); }

static void rl_do_move(RlUi *f)
{
    LnvListRange r;
    r.first = 4u;
    r.count = 3u;
    rl_move_rows(&f->model, &r, 1u, 0u);
}

/* A RESET in which two of the rows are gone. */
static void rl_do_reset_without_some(RlUi *f)
{
    memmove(&f->model.ids[3], &f->model.ids[5], (f->model.count - 5u) * sizeof(f->model.ids[0]));
    f->model.count -= 2u;
    rl_change(&f->model, LNV_LIST_CHANGE_RESET, 0u, 0u, 0u);
}

static void rl_do_other_model(RlUi *f) { LNV_CHECK_OK(rl_set_model(f, &f->other.base)); }
static void rl_do_no_model(RlUi *f) { LNV_CHECK_OK(rl_set_model(f, NULL)); }
static void rl_do_delegate(RlUi *f) { rl_set_delegate(f); }

/* Rows 2 to 5 of 9 are dragged from the third on; then the change; then they are dropped in front of row 0. */
static void test_changes_while_dragging(void)
{
    static const struct {
        RlHook change;
        const char *rows;          /* the ones that are dragged now; NULL: cancelled */
        const char *order;         /* in the end */
    } cases[] = {
        { rl_do_insert, "3-6", "2 3 4 5 0 40 1 6 7 8" },
        { rl_do_insert_inside, "2-3,5-6", "2 3 4 5 0 1 40 6 7 8" },
        { rl_do_remove, "0-3", NULL },
        { rl_do_remove_some, "2-3", "4 5 0 1 6 7 8" },
        { rl_do_remove_all, NULL, "0 1 6 7 8" },
        { rl_do_move, "0-1,5-6", "4 5 2 3 6 0 1 7 8" },
        { rl_do_reverse, "3-6", "5 4 3 2 8 7 6 1 0" },
        { rl_do_reset_without_some, "2-3", "2 5 0 1 6 7 8" },
        { rl_do_update, "2-5", "2 3 4 5 0 1 6 7 8" },
        { rl_do_other_model, NULL, "0 1 2 3 4 5 6 7 8" },
        { rl_do_no_model, NULL, "0 1 2 3 4 5 6 7 8" },
        { rl_do_delegate, "2-5", "2 3 4 5 0 1 6 7 8" },
    };
    size_t i;
    int kind;
    for (kind = 0; kind < 2; ++kind) {
        for (i = 0u; i < sizeof(cases) / sizeof(cases[0]); ++i) {
            RlUi f;
            char got[128];
            if (!rl_open(&f, kind == 0 ? RL_LIST : RL_TABLE, 9u)) return;
            rl_select(&f, 2u, 5u);
            rl_lift(&f, 3u);
            rl_to(&f, rl_at(&f, 7u, 0.9f));
            LNV_CHECK(rl_dragging(&f));
            f.len = 0u;
            cases[i].change(&f);
            if (cases[i].rows != NULL) {
                LNV_REQUIRE(rl_dragging(&f));
                rl_rows_text(&f, got, &lnv_uidrag_get_(f.ui)->own->items);
                RL_SAME(got, cases[i].rows);
                rl_to(&f, rl_at(&f, 0u, 0.1f));
                rl_step(&f, 16);
                f.len = 0u;
                rl_up(&f, rl_at(&f, 0u, 0.1f));
                if (cases[i].order == NULL) { /* they are there already */
                    LNV_CHECK_EQ_U64(f.drops, 0u);
                } else {
                    LNV_CHECK_EQ_U64(f.drops, 1u);
                    RL_SAME(f.rows, cases[i].rows);
                    RL_ORDER(&f, cases[i].order);
                }
            } else {
                rl_step(&f, 16);
                LNV_CHECK(!rl_dragging(&f));
                RL_EXPECT(&f, "leave() finish(none cancelled )");
                rl_up(&f, rl_at(&f, 0u, 0.1f));
                LNV_CHECK_EQ_U64(f.drops, 0u);
                RL_ORDER(&f, cases[i].order);
            }
            LNV_CHECK_EQ_U64(f.finishes, 1u);
            rl_close(&f);
        }
    }
}

/* Without keys nobody knows where the rows are after a RESET. */
static void rl_refuse(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    RlUi *f = (RlUi *)user;
    if (ev->type == LNV_UI_EVENT_DRAG_OVER) LNV_CHECK_OK(lnv_ui_drop_accept(ui, LNV_DRAG_ACTION_NONE, NULL));
    else rl_hook(f, RL_IN_LEAVE);
}

/* Something in a row has refused the content, and the list takes the rows. Before its onDrop the other one gets onDragLeave,
 * where the application changes the model: the list hears where the place is now, or nothing if nobody knows. */
/* What was between the rows goes, during a drag and before: they are one block then. */
static void test_rows_come_together(void)
{
    int kind, when;
    for (kind = 0; kind < 2; ++kind) {
        for (when = 0; when < 2; ++when) {
            RlUi f;
            if (!rl_open(&f, kind == 0 ? RL_LIST : RL_TABLE, 9u)) return;
            rl_select(&f, 1u, 6u);
            rl_click(&f, rl_at(&f, 3u, 0.5f), LNV_MOD_CTRL);
            rl_click(&f, rl_at(&f, 4u, 0.5f), LNV_MOD_CTRL);
            RL_SELECTED(&f, "1-2,5-6");
            if (when == 0) rl_remove(&f.model, 3u, 2u);
            rl_lift(&f, 2u);
            if (when == 1) rl_remove(&f.model, 3u, 2u);
            rl_to(&f, rl_at(&f, 6u, 0.9f));
            rl_up(&f, rl_at(&f, 6u, 0.9f));
            RL_SAME(f.rows, "1-4");
            RL_ORDER(&f, "0 7 8 1 2 5 6");
            RL_SELECTED(&f, "3-6");
            rl_close(&f);
        }
    }
}

/* The same for each kind of place: it stays with the row that it belongs to, and the list itself stays the list itself. Then a
 * drag that is just over it when the rows change. */
static void test_place_follows_its_row(void)
{
    static const RlHook hooks[7] = { rl_do_insert, rl_do_remove, rl_do_front, rl_do_reverse, rl_do_remove_next, rl_do_move, rl_do_remove_four };
    static const LnvDropWhere where[3] = { LNV_DROP_BEFORE, LNV_DROP_ON, LNV_DROP_CONTROL };
    int kind, i, k;
    for (kind = 0; kind < 2; ++kind) {
        for (i = 0; i < 7; ++i) {
            for (k = 0; k < 3; ++k) {
                RlUi f;
                LnvNode inside;
                LnvVec2 to;
                uint32_t want = 0u;
                bool lost;
                if (!rl_open(&f, kind == 0 ? RL_LIST : RL_TABLE, k == 2 ? 7u : 8u)) return; /* one more leaves some blank */
                f.moves = false;
                LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.list, LNV_PROP_DROP_PLACES, k == 0 ? 0u : 1u));
                rl_step(&f, 16);
                to = k == 2 ? lnv_vec2(30.0f, 190.0f) : rl_at(&f, 4u, 0.8f);
                inside = k == 2 ? f.board : lnv_ui_hit_test(f.ui, to); /* it refuses, so the list hears of the drop, and that leaves */
                LNV_CHECK_OK(lnv_node_set_string(f.ui, inside, LNV_PROP_DROP_TYPES, "text/plain"));
                LNV_CHECK_OK(lnv_node_on(f.ui, inside, LNV_UI_EVENT_DRAG_OVER, 0u, rl_refuse, &f, NULL));
                LNV_CHECK_OK(lnv_node_on(f.ui, inside, LNV_UI_EVENT_DRAG_LEAVE, 0u, rl_refuse, &f, NULL));
                g_rl_desc = lnv_ui_drag_desc_default();
                g_rl_desc.text = "row";
                f.hook[RL_IN_PREPARE] = rl_start_with_desc;
                rl_lift(&f, k == 2 ? 6u : 7u);
                rl_to(&f, to);
                LNV_CHECK_EQ_INT(f.place.where, where[k]);
                memset(&f.place, 0xFF, sizeof(f.place));
                if (k == 2) hooks[i](&f); /* the board is not asked: the list has taken it */
                else f.hook[RL_IN_LEAVE] = hooks[i];
                rl_up(&f, to);
                while (want < f.model.count && f.model.ids[want] != (k == 0 ? 5u : 4u)) want++;
                if (k == 0 && hooks[i] == rl_do_remove_next) want = 5u; /* that one has gone: where it was */
                if (k == 2) want = 0u;
                lost = (hooks[i] == rl_do_reverse && k != 2) || (hooks[i] == rl_do_remove_four && k == 1); /* it was on that one */
                LNV_CHECK_EQ_U64(f.drops, lost ? 0u : 1u);
                if (!lost) {
                    LNV_CHECK_EQ_INT(f.place.where, where[k]);
                    LNV_CHECK_EQ_U64(f.place.index, want);
                    LNV_CHECK_EQ_U64(f.place.key, k == 2 ? 0u : 1000u + f.model.ids[want]);
                }
                if (lnv_test_current_failed()) {
                    printf("  kind %d, change %d, place %d\n", kind, i, k);
                    rl_close(&f);
                    return;
                }
                rl_close(&f);
            }
        }
    }
}

static void test_rows_change_before_the_drop(void)
{
    static const RlHook hooks[5] = { rl_do_insert, rl_do_remove, rl_do_reverse, rl_do_remove_all, rl_do_remove_next };
    static const char *const want[5] = { "drop(6 move '' 3) finish(move 5)", "drop(3 move '' 0) finish(move 2)",
                                         "leave() finish(none 5)", "leave() finish(none )", "drop(5 move '' 2) finish(move 4)" };
    int kind, i;
    for (kind = 0; kind < 2; ++kind) {
        for (i = 0; i < 5; ++i) {
            RlUi f;
            LnvNode inside;
            if (!rl_open(&f, kind == 0 ? RL_LIST : RL_TABLE, 8u)) return;
            inside = lnv_ui_hit_test(f.ui, rl_at(&f, 4u, 0.5f));
            LNV_REQUIRE(inside.id != f.list.id);
            LNV_CHECK_OK(lnv_node_set_string(f.ui, inside, LNV_PROP_DROP_TYPES, "text/plain"));
            LNV_CHECK_OK(lnv_node_on(f.ui, inside, LNV_UI_EVENT_DRAG_OVER, 0u, rl_refuse, &f, NULL));
            LNV_CHECK_OK(lnv_node_on(f.ui, inside, LNV_UI_EVENT_DRAG_LEAVE, 0u, rl_refuse, &f, NULL));
            g_rl_desc = lnv_ui_drag_desc_default();
            g_rl_desc.text = "row";
            f.hook[RL_IN_PREPARE] = rl_start_with_desc;
            rl_lift(&f, 2u);
            rl_to(&f, rl_at(&f, 4u, 0.8f));
            f.len = 0u;
            f.hook[RL_IN_LEAVE] = hooks[i];
            rl_up(&f, rl_at(&f, 4u, 0.8f));
            RL_EXPECT(&f, want[i]);
            rl_close(&f);
        }
    }
}

/* A row comes in front while the list or the drag asks the model for a key, whichever question it is. The rows that were
 * taken are moved and no others, also when they are let go before the next update; a RESET finds them, and no others. */
static void test_model_changes_with_a_key(void)
{
    int kind, way;
    uint32_t at, i;
    for (kind = 0; kind < 2; ++kind) {
        for (way = 0; way < 4; ++way) {
            for (at = 1u; at < 24u; ++at) {
                RlUi f;
                char got[128];
                uint32_t first = 0u;
                bool all = true;
                if (!rl_open(&f, kind == 0 ? RL_LIST : RL_TABLE, 9u)) return;
                rl_select(&f, 2u, 4u);
                if (way < 3) rl_down(&f, rl_at(&f, 3u, 0.5f), 0u);
                if (way != 1) f.model.grow_at = at;
                if (way < 3) {
                    rl_to(&f, rl_at(&f, 6u, 0.5f));
                    LNV_REQUIRE(rl_dragging(&f));
                }
                if (way == 3) { /* by one row, whatever their numbers are */
                    char want[32];
                    rl_key(&f, LNV_KEY_DOWN, LNV_MOD_ALT);
                    f.model.grow_at = 0u;
                    (void)snprintf(want, sizeof(want), "%s0 1 5 2 3 4 6 7 8", f.model.count == 9u ? "" : "40 ");
                    RL_ORDER(&f, want);
                } else if (way == 0) {
                    f.model.grow_at = 0u;
                    rl_step(&f, 16);
                    rl_rows_text(&f, got, &lnv_uidrag_get_(f.ui)->own->items);
                    RL_SAME(got, f.model.count == 9u ? "2-4" : "3-5");
                    rl_reverse(&f.model);
                    rl_step(&f, 16);
                    rl_rows_text(&f, got, &lnv_uidrag_get_(f.ui)->own->items);
                    RL_SAME(got, "4-6"); /* 8 7 6 5 [4 3 2] 1 0, with or without a 40 behind them */
                } else {
                    if (way == 1) f.model.grow_at = at;
                    rl_up(&f, rl_at(&f, 6u, 0.5f));
                    f.model.grow_at = 0u;
                    LNV_CHECK_EQ_U64(f.drops, 1u);
                    while (first < f.model.count && f.model.ids[first] != 2u) first++;
                    for (i = 0u; i < 3u; ++i) all = all && first + i < f.model.count && f.model.ids[first + i] == 2u + i;
                    LNV_CHECK(all && first >= 4u); /* behind row 5, or the one that is there now */
                }
                rl_close(&f);
                if (lnv_test_current_failed()) {
                    printf("  kind %d, way %d, question %u\n", kind, way, (unsigned)at);
                    return;
                }
            }
        }
    }
}

/* The release is somewhere else than the last movement. In that onDragOver all the dragged rows go. */
static void test_rows_go_at_the_end(void)
{
    int kind;
    for (kind = 0; kind < 2; ++kind) {
        RlUi f;
        if (!rl_open(&f, kind == 0 ? RL_LIST : RL_TABLE, 9u)) return;
        rl_select(&f, 2u, 5u);
        rl_lift(&f, 3u);
        rl_to(&f, rl_at(&f, 7u, 0.9f));
        f.len = 0u;
        f.hook[RL_IN_OVER] = rl_do_remove_all;
        rl_up(&f, rl_at(&f, 0u, 0.1f));
        LNV_CHECK(!lnv_uidrag_get_(f.ui)->dead); /* the button is up: there is no rest of this press */
        RL_EXPECT(&f, "over(0 move '' 2-5) leave() finish(none cancelled )");
        RL_ORDER(&f, "0 1 6 7 8");
        rl_close(&f);
        /* They go in the very first one: there never was a picture of them. */
        if (!rl_open(&f, kind == 0 ? RL_LIST : RL_TABLE, 9u)) return;
        rl_select(&f, 2u, 5u);
        rl_down(&f, rl_at(&f, 3u, 0.5f), 0u);
        f.len = 0u;
        f.hook[RL_IN_OVER] = rl_do_remove_all;
        rl_to(&f, rl_at(&f, 7u, 0.9f));
        LNV_CHECK_EQ_U64(lnv_uidrag_get_(f.ui)->parts.count, 0u);
        rl_step(&f, 16);
        LNV_CHECK(!rl_dragging(&f));
        RL_EXPECT(&f, "prepare(2-5) over(8 new move '' 2-5) leave() finish(none cancelled )");
        rl_close(&f);
    }
}

static void test_reset_without_keys(void)
{
    static const LnvListModelVtbl *const vtbls[2] = { &rl_without_keys, &rl_one_way_keys };
    int kind, i;
    for (kind = 0; kind < 2; ++kind) {
        for (i = 0; i < 2; ++i) {
            RlUi f;
            if (!rl_open(&f, kind == 0 ? RL_LIST : RL_TABLE, 9u)) return;
            LNV_CHECK_OK(rl_set_model(&f, NULL));
            f.model.base.vtbl = vtbls[i];
            LNV_CHECK_OK(rl_set_model(&f, &f.model.base));
            rl_step(&f, 16);
            rl_select(&f, 2u, 5u);
            RL_SELECTED(&f, "2-5");
            rl_lift(&f, 3u);
            rl_insert(&f.model, 0u, 40u); /* that is no difficulty */
            rl_step(&f, 16);
            LNV_CHECK(rl_dragging(&f));
            rl_reverse(&f.model);
            rl_step(&f, 16);
            LNV_CHECK(!rl_dragging(&f));
            LNV_CHECK_EQ_U64(f.finishes, 1u);
            rl_up(&f, rl_at(&f, 0u, 0.1f));
            LNV_CHECK_EQ_U64(f.drops, 0u);
            /* In onDrop it is too late to stop, and still known where they should be now. */
            rl_select(&f, 2u, 3u);
            rl_lift(&f, 3u);
            f.hook[RL_IN_DROP] = rl_do_reverse;
            rl_to(&f, rl_at(&f, 5u, 0.9f));
            f.said[0] = '\0';
            rl_up(&f, rl_at(&f, 5u, 0.9f));
            LNV_CHECK_EQ_U64(f.drops, 1u);
            RL_SAME(f.said, "Moved to 5 of 10");
            rl_close(&f);
        }
    }
}

/* A row is known by its number, and that changes: the selection goes with the rows all the same. */
/* One row after the other is pressed, and all stay selected, because each time a drag is cancelled. The last one is the one
 * where the keys go on, also when the rows have been put in another order. */
static void test_last_pressed_row(void)
{
    int kind;
    uint32_t a, b;
    RlUi f;
    for (kind = 0; kind < 2; ++kind) {
        for (a = 1u; a < 5u; ++a) {
            for (b = 1u; b < 5u; ++b) {
                char want[8];
                if (!rl_open(&f, kind == 0 ? RL_LIST : RL_TABLE, 9u)) return;
                rl_select(&f, 1u, 4u);
                rl_lift(&f, a);
                LNV_CHECK_OK(lnv_ui_cancel_drag(f.ui));
                rl_up(&f, rl_at(&f, a, 0.5f));
                rl_lift(&f, b);
                LNV_CHECK_OK(lnv_ui_cancel_drag(f.ui));
                rl_up(&f, rl_at(&f, b, 0.5f));
                RL_SELECTED(&f, "1-4");
                rl_reverse(&f.model);
                rl_step(&f, 16);
                RL_SELECTED(&f, "4-7");
                rl_key(&f, LNV_KEY_DOWN, 0u);
                (void)snprintf(want, sizeof(want), "%u", 9u - b);
                RL_SELECTED(&f, want);
                rl_close(&f);
            }
        }
    }
    /* Without keys the last one is known by its number, which changes. Without it the other one is the last. */
    for (a = 0u; a < 3u; ++a) {
        const LnvListRange first = { 0u, 1u };
        char want[8];
        b = a == 0u ? 3u : 1u; /* where row 2 is afterwards */
        if (!rl_open(&f, RL_TABLE, 9u)) return;
        LNV_CHECK_OK(rl_set_model(&f, NULL));
        f.model.base.vtbl = &rl_without_keys;
        LNV_CHECK_OK(rl_set_model(&f, &f.model.base));
        rl_step(&f, 16);
        rl_click(&f, rl_at(&f, 2u, 0.5f), 0u);
        rl_click(&f, rl_at(&f, 5u, 0.5f), LNV_MOD_CTRL);
        if (a == 0u) rl_insert(&f.model, 0u, 40u);
        else if (a == 1u) rl_remove(&f.model, 0u, 1u);
        else rl_move_rows(&f.model, &first, 1u, 9u);
        rl_step(&f, 16);
        rl_click(&f, rl_at(&f, b + 3u, 0.5f), LNV_MOD_CTRL);
        (void)snprintf(want, sizeof(want), "%u", (unsigned)b);
        RL_SELECTED(&f, want);
        rl_key(&f, LNV_KEY_DOWN, 0u);
        (void)snprintf(want, sizeof(want), "%u", (unsigned)b + 1u);
        RL_SELECTED(&f, want);
        rl_close(&f);
    }
}

/* Rows come, go and move between the press and the first movement: the row that was pressed is dragged, not the one that is now
 * at that place; none if it has gone. */
static void test_model_changes_after_the_press(void)
{
    static const struct {
        RlHook change;
        uint32_t row;               /* 9: none */
        const char *order;
    } cases[] = {
        { rl_do_insert, 4u, "0 40 1 2 4 5 3 6 7 8" }, { rl_do_remove, 1u, "2 4 5 6 7 8 3" },   { rl_do_remove_some, 9u, "0 1 4 5 6 7 8" },
        { rl_do_remove_next, 3u, "0 1 2 4 6 7 3 8" }, { rl_do_reverse, 5u, "8 7 6 5 4 2 3 1 0" }, { rl_do_front, 0u, "0 1 2 4 5 6 3 7 8" },
        { rl_do_other_model, 9u, "0 1 2 3 4 5 6 7 8" },
    };
    const size_t n = sizeof(cases) / sizeof(cases[0]);
    int kind;
    size_t i;
    for (kind = 0; kind < 2; ++kind) {
        for (i = 0u; i < 4u * n; ++i) {
            const size_t c = i % n;
            const bool lost = i >= 2u * n && cases[c].change == rl_do_reverse; /* without keys */
            const uint32_t row = lost ? 9u : cases[c].row;
            RlUi f;
            LnvVec2 at;
            uint32_t k;
            char want[8];
            if (!rl_open(&f, kind == 0 ? RL_LIST : RL_TABLE, 9u)) return;
            if (i >= 2u * n) {
                LNV_CHECK_OK(rl_set_model(&f, NULL));
                f.model.base.vtbl = i < 3u * n ? &rl_without_keys : &rl_one_way_keys;
                LNV_CHECK_OK(rl_set_model(&f, &f.model.base));
            }
            for (k = 0u; k < f.other.count; ++k) f.other.ids[k] = k; /* the same rows; but they are others */
            if (i >= n) LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.list, LNV_PROP_SELECTION_MODE, 0u)); /* nor does the selection tell it */
            rl_step(&f, 16);
            at = rl_at(&f, 3u, 0.5f);
            if (kind == 1 && i % 2u == 1u) at.x = 2.0f; /* beside the cell */
            rl_down(&f, at, 0u);
            cases[c].change(&f);
            rl_step(&f, 16);
            f.len = 0u;
            rl_to(&f, rl_at(&f, 6u, 0.9f));
            rl_up(&f, rl_at(&f, 6u, 0.9f));
            if (kind == 0 && cases[c].change == rl_do_reverse) { /* a RESET takes the nodes away from the rows, and ends the press */
                LNV_CHECK_EQ_U64(f.drops, 0u);
                rl_close(&f);
                continue;
            }
            LNV_CHECK_EQ_U64(f.drops, row < 9u ? 1u : 0u);
            if (row < 9u) {
                (void)snprintf(want, sizeof(want), "%u", (unsigned)row);
                RL_SAME(f.rows, want);
            }
            RL_ORDER(&f, lost ? "8 7 6 5 4 3 2 1 0" : cases[c].order);
            rl_close(&f);
            if (lnv_test_current_failed()) {
                printf("  kind %d, case %u\n", kind, (unsigned)i);
                return;
            }
        }
    }
}

/* A finger comes down where the mouse was pressed before, while that drags a row. When the drag is over the finger takes the
 * row that it has pressed. */
static void test_finger_after_the_mouse(void)
{
    int kind;
    for (kind = 0; kind < 2; ++kind) {
        RlUi f;
        LnvVec2 at;
        if (!rl_open(&f, kind == 0 ? RL_LIST : RL_TABLE, 9u)) return;
        at = rl_at(&f, 1u, 0.5f);
        rl_lift(&f, 1u);
        rl_insert(&f.model, 0u, 40u);
        rl_step(&f, 16);
        rl_pointer(&f, LNV_EVENT_POINTER_DOWN, LNV_POINTER_TOUCH, at.x, at.y, 0u);
        rl_step(&f, 16);
        LNV_CHECK_EQ_U64(lnv_uidrag_get_(f.ui)->pressed_row, 2u); /* of the drag; the picture shows it */
        LNV_CHECK_OK(lnv_ui_cancel_drag(f.ui));
        f.len = 0u;
        rl_step(&f, 600);
        rl_step(&f, 16);
        RL_EXPECT(&f, "prepare(1)");
        rl_close(&f);
    }
}

/* Two fingers come down one after the other: the first one drags the row that is below it. */
static void test_two_fingers(void)
{
    int kind;
    for (kind = 0; kind < 4; ++kind) { /* 2, 3: the second one is somewhere else */
        RlUi f;
        LnvEvent ev;
        LnvVec2 at;
        if (!rl_open(&f, kind % 2 == 0 ? RL_LIST : RL_TABLE, 9u)) return;
        at = rl_at(&f, 1u, 0.5f);
        rl_pointer(&f, LNV_EVENT_POINTER_DOWN, LNV_POINTER_TOUCH, at.x, at.y, 0u);
        rl_step(&f, 200);
        at = kind < 2 ? rl_at(&f, 3u, 0.5f) : lnv_vec2(340.0f, 40.0f);
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_POINTER_DOWN;
        ev.timestamp_ns = f.now;
        ev.u.pointer.pointer_type = LNV_POINTER_TOUCH;
        ev.u.pointer.pointer_id = 8u;
        ev.u.pointer.button = LNV_BUTTON_LEFT;
        ev.u.pointer.x = at.x;
        ev.u.pointer.y = at.y;
        ev.u.pointer.clicks = 1u;
        (void)lnv_ui_push_event(f.ui, &ev);
        rl_step(&f, 16);
        f.len = 0u;
        rl_step(&f, 300);
        rl_step(&f, 16);
        RL_EXPECT(&f, "prepare(1)");
        LNV_CHECK(rl_dragging(&f));
        LNV_CHECK_EQ_U64(lnv_uidrag_get_(f.ui)->pressed_row, 1u);
        rl_insert(&f.model, 0u, 40u);
        rl_step(&f, 16);
        LNV_CHECK_EQ_U64(lnv_uidrag_get_(f.ui)->pressed_row, 2u);
        rl_close(&f);
    }
}

/* A row has a list inside, which cannot be put in order: its rows are not those of the one around it. */
static void test_list_in_a_row(void)
{
    RlUi f;
    LnvNode mine, inner, row;
    if (!rl_open(&f, RL_LIST, 0u)) return;
    f.boxes = true;
    LNV_CHECK_OK(rl_set_model(&f, NULL));
    rl_model_init(&f.model, 7u, 0u);
    LNV_CHECK_OK(rl_set_model(&f, &f.model.base));
    rl_step(&f, 16);
    mine = f.list;
    row = lnv_ui_hit_test(f.ui, rl_at(&f, 2u, 0.5f));
    LNV_REQUIRE(row.id != mine.id);
    inner = rl_child(&f, LNV_WIDGET_LIST_VIEW, lnv_rect(0.0f, 0.0f, 100.0f, 20.0f));
    LNV_CHECK_OK(lnv_node_detach(f.ui, inner));
    LNV_CHECK_OK(lnv_node_append(f.ui, row, inner));
    LNV_CHECK_OK(lnv_node_set_float(f.ui, inner, LNV_PROP_ITEM_EXTENT, 8.0f));
    f.list = inner;
    rl_set_delegate(&f);
    LNV_CHECK_OK(rl_set_model(&f, &f.other.base));
    f.list = mine;
    f.nested = inner;
    rl_step(&f, 16);
    LNV_CHECK(lnv_ui_hit_test(f.ui, lnv_vec2(30.0f, 53.0f)).id != row.id);
    rl_down(&f, lnv_vec2(30.0f, 53.0f), 0u);
    LNV_CHECK(lnv_uidrag_get_(f.ui)->pressed_list.id == inner.id && lnv_uidrag_get_(f.ui)->pressed_row == 1u);
    rl_to(&f, rl_at(&f, 5u, 0.2f));
    LNV_CHECK(rl_dragging(&f));
    rl_up(&f, rl_at(&f, 5u, 0.2f));
    RL_SAME(f.rows, "2");
    RL_ORDER(&f, "0 1 3 4 2 5 6");
    rl_close(&f);
}

/* What is inside of an item or a cell belongs to the row. */
static void test_control_in_a_row(void)
{
    int kind;
    for (kind = 0; kind < 2; ++kind) {
        RlUi f;
        LnvNode cell, inside;
        if (!rl_open(&f, kind == 0 ? RL_LIST : RL_TABLE, 0u)) return;
        f.boxes = true;
        LNV_CHECK_OK(rl_set_model(&f, NULL));
        rl_model_init(&f.model, 7u, 0u);
        LNV_CHECK_OK(rl_set_model(&f, &f.model.base));
        rl_step(&f, 16);
        cell = lnv_ui_hit_test(f.ui, rl_at(&f, 2u, 0.5f));
        LNV_REQUIRE(cell.id != f.list.id);
        inside = rl_child(&f, LNV_WIDGET_PANEL, lnv_rect(0.0f, 0.0f, 60.0f, 20.0f));
        LNV_CHECK_OK(lnv_node_detach(f.ui, inside));
        LNV_CHECK_OK(lnv_node_append(f.ui, cell, inside));
        rl_step(&f, 16);
        LNV_CHECK(lnv_ui_hit_test(f.ui, rl_at(&f, 2u, 0.5f)).id == inside.id);
        rl_lift(&f, 2u);
        LNV_CHECK(rl_dragging(&f));
        rl_insert(&f.model, 0u, 40u); /* the cell shows another row now */
        rl_to(&f, rl_at(&f, 5u, 0.8f));
        rl_up(&f, rl_at(&f, 5u, 0.8f));
        RL_ORDER(&f, "40 0 1 3 4 2 5 6");
        /* Unless the application drags that itself: then it is no row. */
        inside = lnv_ui_hit_test(f.ui, rl_at(&f, 2u, 0.5f));
        LNV_REQUIRE(inside.id != f.list.id);
        g_rl_desc = lnv_ui_drag_desc_default();
        g_rl_desc.text = "thing";
        rl_down(&f, rl_at(&f, 2u, 0.5f), 0u);
        LNV_CHECK_OK(lnv_ui_start_drag(f.ui, inside, &g_rl_desc));
        LNV_CHECK(rl_dragging(&f) && lnv_uidrag_get_(f.ui)->own->items.count == 0u);
        rl_close(&f);
    }
}

/* Which row the first one is afterwards, also if they are dropped between rows that move as well. */
static void test_new_row(void)
{
    struct {
        LnvUiDragRanges_ head; /* the ranges are behind it */
        LnvListRange ranges[2];
    } block;
    static const uint32_t want[] = { 0u, 1u, 2u, 2u, 2u, 2u, 3u, 4u, 4u, 5u };
    LnvUiDragPayload_ p;
    LnvDropPlace place;
    uint32_t i;
    memset(&p, 0, sizeof(p));
    memset(&place, 0, sizeof(place));
    memset(&block, 0, sizeof(block));
    block.head.range_count = 2u;
    block.ranges[0].first = 2u;
    block.ranges[0].count = 3u;
    block.ranges[1].first = 7u;
    block.ranges[1].count = 1u;
    p.ranges = &block.head;
    for (i = 0u; i < sizeof(want) / sizeof(want[0]); ++i) {
        place.index = i;
        LNV_CHECK_EQ_U64(lnv_uidrag_new_row_(NULL, NULL, &p, &place), want[i]);
    }
}

static LnvResult rl_own_init(const LnvWidgetSelf *self) { LNV_UNUSED(self); return LNV_OK; }
static void rl_own_fini(const LnvWidgetSelf *self) { LNV_UNUSED(self); }
static LnvMeasureResult rl_own_measure(const LnvWidgetSelf *self, LnvConstraints c)
{
    LnvMeasureResult r;
    LNV_UNUSED(self);
    r.size = lnv_vec2(c.max_width, c.max_height);
    r.baseline = NAN;
    return r;
}
static void rl_own_arrange(const LnvWidgetSelf *self, LnvRect content) { LNV_UNUSED(self); LNV_UNUSED(content); }
static void rl_own_draw(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds) { LNV_UNUSED(self); LNV_UNUSED(canvas); LNV_UNUSED(bounds); }
static bool rl_own_event(const LnvWidgetSelf *self, LnvUiEvent *event) { LNV_UNUSED(self); LNV_UNUSED(event); return false; }
static void rl_own_semantics(const LnvWidgetSelf *self, LnvSemantics *out) { LNV_UNUSED(self); LNV_UNUSED(out); }
static void rl_own_changed(const LnvWidgetSelf *self, LnvPropId prop) { LNV_UNUSED(self); LNV_UNUSED(prop); }
static bool rl_own_hit(const LnvWidgetSelf *self, LnvVec2 at) { LNV_UNUSED(self); LNV_UNUSED(at); return true; }
static uint32_t rl_own_children(const LnvWidgetSelf *self, uint32_t *out, uint32_t max) { LNV_UNUSED(self); LNV_UNUSED(out); LNV_UNUSED(max); return 0u; }
static LnvResult rl_own_info(const LnvWidgetSelf *self, uint32_t sub, LnvSemanticInfo *info) { LNV_UNUSED(self); LNV_UNUSED(sub); LNV_UNUSED(info); return LNV_OK; }
static LnvResult rl_own_action(const LnvWidgetSelf *self, uint32_t sub, uint32_t action, const LnvValue *arg)
{
    LNV_UNUSED(self); LNV_UNUSED(sub); LNV_UNUSED(action); LNV_UNUSED(arg);
    return LNV_ERR_UNSUPPORTED;
}
static uint32_t rl_own_focused(const LnvWidgetSelf *self) { LNV_UNUSED(self); return 0u; }
static uint32_t rl_own_hit_sub(const LnvWidgetSelf *self, LnvVec2 at) { LNV_UNUSED(self); LNV_UNUSED(at); return 0u; }
static LnvResult rl_own_text_hit(const LnvWidgetSelf *self, uint32_t sub, LnvVec2 at, uint32_t *out)
{
    LNV_UNUSED(self); LNV_UNUSED(sub); LNV_UNUSED(at); LNV_UNUSED(out);
    return LNV_ERR_UNSUPPORTED;
}

/* canReorder is known to a class that an application derives from one of these, but nothing moves in one that has all the callbacks
 * itself and does not extend its base: only these classes tell their rows. Keys go on to others then, nothing is offered to a screen
 * reader that would not work, and no function takes the state of such a class for that of its base (KI-2139). */
static void test_derived_classes(void)
{
    static const char *const bases[RL_ALL_KINDS] = { "ListView", "TableView", "ListView", "ListView", "ListView", "TreeView", "TabView" };
    static const LnvKey keys[] = { LNV_KEY_UP, LNV_KEY_DOWN, LNV_KEY_LEFT, LNV_KEY_RIGHT };
    int kind;
    for (kind = 0; kind < RL_ALL_KINDS; ++kind) {
        LnvWidgetClassDesc d;
        LnvWidgetCallbacks cb;
        LnvWidgetClassId id = 0u;
        LnvSemanticInfo info;
        RlUi f;
        LnvNode mine = { 0u }, page = { 0u };
        void *state = NULL;
        size_t i;
        if (!rl_open(&f, (RlKind)kind, 5u)) return;
        memset(&d, 0, sizeof(d));
        d.size = (uint32_t)sizeof(d);
        d.name = "Mine";
        d.content = LNV_CONTENT_MULTIPLE;
        d.base = bases[kind];
        d.focusable = true;
        d.state_size = 4u;
        d.state_align = 4u;
        d.callbacks = &cb;
        cb = lnv_widget_callbacks_init();
        cb.init = rl_own_init;
        cb.fini = rl_own_fini;
        cb.measure = rl_own_measure;
        cb.arrange = rl_own_arrange;
        cb.draw = rl_own_draw;
        cb.event = rl_own_event;
        cb.semantics = rl_own_semantics;
        cb.property_changed = rl_own_changed;
        cb.hit_test = rl_own_hit;
        cb.semantic_virtual_children = rl_own_children;
        cb.semantic_info = rl_own_info;
        cb.semantic_action = rl_own_action;
        cb.semantic_focused_sub_id = rl_own_focused;
        cb.semantic_hit_test_sub_id = rl_own_hit_sub;
        cb.semantic_text_hit_test = rl_own_text_hit;
        LNV_CHECK_OK(lnv_ui_register_widget(f.ui, &d, &id));
        LNV_CHECK_OK(lnv_node_create(f.ui, id, &mine));
        LNV_REQUIRE(lnv_node_widget_state(f.ui, mine, id, &state) == LNV_OK && state != NULL);
        *(uint32_t *)state = 0x600DF00Du;
        if (kind == RL_TREE) {
            LNV_CHECK_EQ_INT(lnv_tree_view_set_model(f.ui, mine, &f.model.tree), LNV_ERR_INVALID_ARGUMENT);
        } else if (kind == RL_TABLE) {
            LNV_CHECK_EQ_INT(lnv_table_view_set_model(f.ui, mine, &f.model.base), LNV_ERR_INVALID_ARGUMENT);
        } else if (kind != RL_TABS) {
            LNV_CHECK_EQ_INT(lnv_list_view_set_model(f.ui, mine, &f.model.base), LNV_ERR_INVALID_ARGUMENT);
        }
        LNV_CHECK_OK(lnv_node_set_length(f.ui, mine, LNV_PROP_WIDTH, lnv_length_dp(100.0f)));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, mine, LNV_PROP_HEIGHT, lnv_length_dp(80.0f)));
        LNV_CHECK_OK(lnv_node_set_bool(f.ui, mine, LNV_PROP_CAN_REORDER, true));
        LNV_CHECK_OK(lnv_node_append(f.ui, f.slot, mine));
        if (kind == RL_TABS) {
            LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &page));
            LNV_CHECK_OK(lnv_node_append(f.ui, mine, page));
        }
        rl_step(&f, 16);
        LNV_CHECK_OK(lnv_node_focus(f.ui, mine, LNV_FOCUS_PROGRAM));
        LNV_CHECK_OK(lnv_node_on(f.ui, f.board, LNV_UI_EVENT_KEY_DOWN, 0u, rl_count_keys, &f, NULL));
        f.len = 0u;
        for (i = 0u; i < sizeof(keys) / sizeof(keys[0]); ++i) rl_key(&f, keys[i], LNV_MOD_ALT);
        rl_down(&f, lnv_vec2(320.0f, 16.0f), 0u);
        rl_to(&f, lnv_vec2(350.0f, 30.0f));
        LNV_CHECK(!rl_dragging(&f));
        rl_up(&f, lnv_vec2(350.0f, 30.0f));
        LNV_CHECK_EQ_INT(lnv_ui_move_selected(f.ui, mine, 1), LNV_ERR_INVALID_ARGUMENT);
        memset(&info, 0, sizeof(info));
        info.size = (uint32_t)sizeof(info);
        if (kind == RL_TABS && lnv_ui_semantic_info(f.ui, lnv_semantic_id_virtual(mine, 1u), &info) == LNV_OK) {
            LNV_CHECK_EQ_U64(info.base.actions & (LNV_SEM_ACTION_MOVE_BACKWARD | LNV_SEM_ACTION_MOVE_FORWARD), 0u);
        }
        LNV_CHECK_EQ_U64(f.drops, 0u);
        LNV_CHECK_EQ_U64(f.keys, 4u);
        LNV_CHECK_EQ_U64(*(uint32_t *)state, 0x600DF00Du);
        rl_close(&f);
        if (lnv_test_current_failed()) {
            printf("kind %d\n", kind);
            return;
        }
    }
}

/* What is in the page of a TabView is no tab, but belongs to the row that the TabView is in. */
static void test_tab_view_in_a_row(void)
{
    int kind, pass;
    for (kind = 0; kind < 2; ++kind) {
        for (pass = 0; pass < 2; ++pass) {
            RlUi f;
            LnvNode cell, tabs, page = { 0u };
            if (!rl_open(&f, kind == 0 ? RL_LIST : RL_TABLE, 0u)) return;
            f.boxes = true;
            LNV_CHECK_OK(rl_set_model(&f, NULL));
            rl_model_init(&f.model, 7u, 0u);
            LNV_CHECK_OK(rl_set_model(&f, &f.model.base));
            rl_step(&f, 16);
            cell = lnv_ui_hit_test(f.ui, rl_at(&f, 2u, 0.5f));
            LNV_REQUIRE(cell.id != f.list.id);
            tabs = rl_child(&f, LNV_WIDGET_TAB_VIEW, lnv_rect(0.0f, -36.0f, 60.0f, 60.0f)); /* only the page is in the row */
            LNV_CHECK_OK(lnv_node_set_bool(f.ui, tabs, LNV_PROP_CAN_REORDER, pass == 1));
            LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &page));
            LNV_CHECK_OK(lnv_node_append(f.ui, tabs, page));
            LNV_CHECK_OK(lnv_node_detach(f.ui, tabs));
            LNV_CHECK_OK(lnv_node_append(f.ui, cell, tabs));
            rl_step(&f, 16);
            LNV_CHECK(lnv_ui_hit_test(f.ui, rl_at(&f, 2u, 0.5f)).id == page.id);
            f.len = 0u;
            rl_lift(&f, 2u);
            LNV_CHECK(rl_dragging(&f));
            RL_EXPECT(&f, "prepare(2) over(3 new move '' 2)");
            rl_to(&f, rl_at(&f, 5u, 0.8f));
            rl_up(&f, rl_at(&f, 5u, 0.8f));
            RL_ORDER(&f, "0 1 3 4 5 2 6");
            rl_close(&f);
        }
    }
}

/* A report that cannot be true says nothing about the rows, so these are looked for by their keys. */
static void test_reports_that_do_not_fit(void)
{
    static const LnvListChange wrong[5] = { { LNV_LIST_CHANGE_INSERT, 30u, 2u, 0u }, { LNV_LIST_CHANGE_REMOVE, 8u, 5u, 0u },
                                            { LNV_LIST_CHANGE_MOVE, 2u, 3u, 30u }, { LNV_LIST_CHANGE_MOVE, 7u, 5u, 0u },
                                            { LNV_LIST_CHANGE_INSERT, 2u, 50u, 0u } };
    int kind, i;
    for (kind = 0; kind < 2; ++kind) {
        for (i = 0; i < 4 + kind; ++i) { /* only a table counts them */
            RlUi f;
            if (!rl_open(&f, kind == 0 ? RL_LIST : RL_TABLE, 9u)) return;
            rl_lift(&f, 3u);
            LNV_CHECK(rl_dragging(&f));
            rl_change(&f.model, wrong[i].kind, wrong[i].index, wrong[i].count, wrong[i].to_index);
            rl_step(&f, 16);
            RL_SELECTED(&f, "3");
            LNV_REQUIRE(rl_dragging(&f) && lnv_uidrag_get_(f.ui)->own->items.range_count == 1u);
            LNV_CHECK_EQ_U64(lnv_uidrag_get_(f.ui)->own->items.ranges[0].first, 3u);
            LNV_CHECK_EQ_U64(lnv_uidrag_get_(f.ui)->own->items.count, 1u);
            rl_to(&f, rl_at(&f, 0u, 0.2f));
            rl_up(&f, rl_at(&f, 0u, 0.2f));
            RL_ORDER(&f, "3 0 1 2 4 5 6 7 8");
            rl_close(&f);
        }
    }
}

/* Each time when it is asked for a key the first row goes to the end. Nobody knows then which key a row has: after a RESET none
 * of them is found, instead of another one. And a list, which takes a change in when it has asked, never has the numbers of the model:
 * no row of it can be lifted. */
static void rl_do_turn(RlUi *f)
{
    const LnvListRange one = { 0u, 1u };
    f->model.act = NULL;
    rl_move_rows(&f->model, &one, 1u, f->model.count);
    f->model.act = rl_do_turn;
    f->model.grow_at = 1u;
}

static void test_model_never_rests(void)
{
    int kind, press;
    for (kind = 0; kind < 2; ++kind) {
        for (press = 0; press < 2; ++press) {
            RlUi f;
            if (!rl_open(&f, kind == 0 ? RL_LIST : RL_TABLE, 9u)) return;
            LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.list, LNV_PROP_SELECTION_MODE, 0u));
            rl_step(&f, 16);
            f.model.act = rl_do_turn;
            f.model.act_on = &f;
            f.model.grow_at = 1u;
            f.model.key_calls = 0u;
            if (press != 0) rl_pointer(&f, LNV_EVENT_POINTER_DOWN, LNV_POINTER_MOUSE, 30.0f, rl_at(&f, 3u, 0.5f).y, 0u);
            else rl_lift(&f, 3u);
            if (press != 0) rl_step(&f, 16);
            LNV_CHECK(f.model.key_calls >= 4u);
            f.model.act = NULL;
            f.model.grow_at = 0u;
            LNV_CHECK_EQ_U64(rl_dragging(&f), press == 0 && kind == 1);
            rl_reverse(&f.model);
            rl_step(&f, 16);
            if (press != 0) rl_to(&f, rl_at(&f, 6u, 0.9f));
            LNV_CHECK(!rl_dragging(&f));
            LNV_CHECK_EQ_U64(f.drops, 0u);
            if (lnv_test_current_failed()) printf("  kind %d, press %d, keys %u\n", kind, press, (unsigned)f.model.key_calls);
            rl_close(&f);
        }
    }
}

/* The row that was pressed goes with one of the questions that a drag begins with: no drag of nothing begins. */
static void rl_do_remove_three(RlUi *f) { rl_remove(&f->model, 3u, 1u); }

static void test_row_goes_while_it_is_lifted(void)
{
    int kind;
    uint32_t at, drags = 0u;
    for (kind = 0; kind < 2; ++kind) {
        for (at = 1u; at < 12u; ++at) {
            RlUi f;
            const LnvUiDrag_ *d;
            bool gone;
            if (!rl_open(&f, kind == 0 ? RL_LIST : RL_TABLE, 9u)) return;
            LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.list, LNV_PROP_SELECTION_MODE, 0u));
            rl_down(&f, rl_at(&f, 3u, 0.5f), 0u);
            f.model.grow_at = at;
            f.model.act = rl_do_remove_three;
            f.model.act_on = &f;
            rl_to(&f, rl_at(&f, 6u, 0.9f));
            d = lnv_uidrag_get_(f.ui);
            LNV_CHECK(d->own == NULL || d->own->items.count > 0u || d->rows_lost);
            if (d->own != NULL) drags++;
            gone = f.model.count == 8u;
            f.model.grow_at = 0u;
            if (gone) {
                rl_step(&f, 16);
                LNV_CHECK(!rl_dragging(&f));
            }
            rl_up(&f, rl_at(&f, 6u, 0.9f));
            LNV_CHECK_EQ_U64(f.drops, gone ? 0u : 1u);
            rl_close(&f);
        }
    }
    LNV_CHECK(drags > 0u);
}

/* The list itself is dragged, by its blank space: that has no rows, and does not depend on any. */
static void test_list_itself(void)
{
    int kind;
    for (kind = 0; kind < 2; ++kind) {
        RlUi f;
        if (!rl_open(&f, kind == 0 ? RL_LIST : RL_TABLE, 3u)) return;
        rl_lift(&f, 1u); /* one of a row does not change what comes after it */
        LNV_CHECK_OK(lnv_ui_cancel_drag(f.ui));
        rl_up(&f, rl_at(&f, 1u, 0.5f));
        g_rl_desc = lnv_ui_drag_desc_default();
        g_rl_desc.text = "list";
        f.hook[RL_IN_PREPARE] = rl_start_with_desc;
        rl_down(&f, lnv_vec2(30.0f, 180.0f), 0u);
        rl_to(&f, lnv_vec2(320.0f, 30.0f));
        LNV_CHECK(rl_dragging(&f));
        LNV_CHECK_EQ_U64(lnv_uidrag_get_(f.ui)->own->items.count, 0u);
        rl_insert(&f.model, 0u, 40u);
        rl_step(&f, 16);
        rl_reverse(&f.model);
        rl_step(&f, 16);
        LNV_CHECK(rl_dragging(&f));
        rl_up(&f, lnv_vec2(320.0f, 30.0f));
        LNV_CHECK_EQ_U64(f.drops, 1u);
        rl_close(&f);
    }
}

/* The application sets another model when the list asks for the key of the row that is pressed: nothing is selected there. */
static void rl_bad_model(RlUi *f);

static void test_model_changes_with_a_press(void)
{
    int kind;
    uint32_t at;
    for (kind = 0; kind < 2; ++kind) {
        for (at = 1u; at < 8u; ++at) {
            RlUi f;
            LnvUiRows_ now;
            bool other;
            if (!rl_open(&f, kind == 0 ? RL_LIST : RL_TABLE, 9u)) return;
            rl_select(&f, 1u, 4u);
            f.model.grow_at = at;
            f.model.act = rl_bad_model; /* it is refused where nothing can be changed */
            f.model.act_on = &f;
            rl_pointer(&f, LNV_EVENT_POINTER_DOWN, LNV_POINTER_MOUSE, rl_at(&f, 2u, 0.5f).x, rl_at(&f, 2u, 0.5f).y, 0u);
            rl_step(&f, 16);
            f.model.grow_at = 0u;
            memset(&now, 0, sizeof(now));
            lnv_uidrag_rows_(f.ui, lnv_ui_get_node_(f.ui, f.list))->info(f.ui, lnv_ui_get_node_(f.ui, f.list), &now);
            other = now.model == &f.other.base;
            RL_SELECTED(&f, other ? "" : "1-4");
            rl_up(&f, rl_at(&f, 2u, 0.5f));
            RL_SELECTED(&f, other ? "" : "2");
            if (lnv_test_current_failed()) {
                printf("  kind %d, question %u, other %d\n", kind, (unsigned)at, (int)other);
                rl_close(&f);
                return;
            }
            rl_close(&f);
        }
    }
}

static void test_selection_without_keys(void)
{
    int kind, i;
    for (kind = 0; kind < 2; ++kind) {
        for (i = 0; i < 2; ++i) {
            RlUi f;
            if (!rl_open(&f, kind == 0 ? RL_LIST : RL_TABLE, 9u)) return;
            LNV_CHECK_OK(rl_set_model(&f, NULL));
            f.model.base.vtbl = i == 0 ? &rl_without_keys : &rl_one_way_keys;
            LNV_CHECK_OK(rl_set_model(&f, &f.model.base));
            rl_step(&f, 16);
            rl_select(&f, 2u, 3u);
            rl_key(&f, LNV_KEY_DOWN, LNV_MOD_ALT);
            RL_SELECTED(&f, "3-4");
            rl_key(&f, LNV_KEY_DOWN, LNV_MOD_ALT);
            RL_SELECTED(&f, "4-5");
            RL_ORDER(&f, "0 1 4 5 2 3 6 7 8");
            rl_insert(&f.model, 5u, 40u);
            RL_SELECTED(&f, "4,6");
            if (kind == 1) { /* that says nothing about the rows there are; for a list it is a RESET */
                rl_change(&f.model, LNV_LIST_CHANGE_UPDATE, 100u, 5u, 0u);
                rl_change(&f.model, LNV_LIST_CHANGE_INSERT, 4u, 0u, 0u);
            }
            RL_SELECTED(&f, "4,6");
            rl_remove(&f.model, 0u, 3u);
            RL_SELECTED(&f, "1,3");
            rl_remove(&f.model, 1u, 1u);
            RL_SELECTED(&f, "2");
            rl_key(&f, LNV_KEY_UP, LNV_MOD_ALT);
            RL_ORDER(&f, "5 3 40 6 7 8");
            rl_close(&f);
        }
    }
}

/* The row that was pressed scrolls away, and its node shows another one. */
static void test_source_scrolls_away(void)
{
    int kind;
    for (kind = 0; kind < 2; ++kind) {
        RlUi f;
        LnvValue offset;
        int i;
        if (!rl_open(&f, kind == 0 ? RL_LIST : RL_TABLE, 60u)) return;
        memset(&offset, 0, sizeof(offset));
        offset.type = LNV_VALUE_POINT;
        offset.u.vec2 = lnv_vec2(0.0f, 600.0f);
        rl_lift(&f, 1u);
        for (i = 0; i < 200; ++i) rl_to(&f, lnv_vec2(30.0f + (float)(i % 2), 198.0f)); /* the edge scrolls */
        LNV_CHECK(rl_dragging(&f));
        LNV_CHECK_OK(lnv_node_set(f.ui, f.list, LNV_PROP_SCROLL_OFFSET, &offset));
        rl_to(&f, lnv_vec2(30.0f, 101.0f)); /* a table: 81 below its header */
        rl_up(&f, lnv_vec2(30.0f, 101.0f));
        LNV_CHECK_EQ_U64(f.drops, 1u);
        RL_SAME(f.rows, "1");
        LNV_CHECK_EQ_U64(f.place.index, kind == 0 ? 35u : 34u);
        LNV_CHECK_EQ_U64(f.model.ids[kind == 0 ? 34 : 33], 1u);
        rl_close(&f);
    }
}

/* ==== The picture ============================================================================ */

static void test_picture_of_rows(void)
{
    int kind;
    for (kind = 0; kind < RL_KINDS; ++kind) {
        RlUi f;
        LnvVec2 size = { 0.0f, 0.0f }, hot = { 0.0f, 0.0f };
        int32_t made, bound;
        LnvVec2 at;
        size_t i;
        int pass;
        float w = kind == RL_LIST ? 200.0f : kind == RL_TREE ? 174.0f : kind == RL_TABLE ? 160.0f : kind == RL_SIDE_GRID ? 20.0f : kind == RL_SIDEWAYS ? 25.0f : 50.0f;
        float h = kind == RL_SIDEWAYS ? 200.0f : kind == RL_SIDE_GRID ? 50.0f : 20.0f;
        if (!rl_open(&f, (RlKind)kind, 7u)) return;
        at = rl_at(&f, 2u, 0.5f);
        rl_down(&f, at, 0u); /* a table binds its cells again, because it has the focus now */
        made = f.made;
        bound = f.bound;
        rl_to(&f, lnv_vec2(at.x + 9.0f, at.y));
        LNV_CHECK_OK(lnv_ui_draw_drag_image(f.ui, NULL, &size, &hot));
        LNV_CHECK_NEAR(size.x, w, 0.01f);
        LNV_CHECK_NEAR(size.y, h, 0.01f);
        LNV_CHECK_NEAR(hot.x, kind == RL_TREE ? at.x - 26.0f : RL_IS_COLUMN(kind) ? at.x : w * 0.5f, 0.01f); /* a tree: without the indentation */
        LNV_CHECK_NEAR(hot.y, kind == RL_SIDEWAYS ? at.y : kind == RL_SIDE_GRID ? 25.0f : 10.0f, 0.01f);
        LNV_CHECK_EQ_INT(f.bound, bound + (kind == RL_TABLE ? 2 : 1)); /* one row, not the list */
        for (i = 0u; i < lnv_uidrag_get_(f.ui)->parts.count; ++i) {
            const LnvUiRowPart_ *part = LNV_VEC_AT(&lnv_uidrag_get_(f.ui)->parts, LnvUiRowPart_, i);
            LnvRect got = lnv_ui_get_node_(f.ui, part->node)->layout.bounds;
            LnvRect want = kind != RL_TABLE ? lnv_rect(0.0f, 0.0f, w, h) : lnv_rect(8.0f + 80.0f * (float)i, 0.0f, 64.0f, 20.0f);
            if (kind == RL_TREE) { /* a tree puts what is lower than the row into its middle, there as here */
                want = lnv_node_bounds(f.ui, lnv_ui_hit_test(f.ui, at));
                LNV_CHECK_NEAR(want.x, 26.0f, 0.01f);
                want.x = 0.0f;
                want.y -= 40.0f;
            }
            LNV_CHECK(memcmp(&got, &want, sizeof(got)) == 0);
        }
        rl_to(&f, rl_at(&f, 4u, 0.9f));
        rl_step(&f, 16);
        LNV_CHECK_EQ_INT(f.bound, bound + (kind == RL_TABLE ? 2 : 1));
        LNV_CHECK_OK(lnv_ui_cancel_drag(f.ui));
        LNV_CHECK_EQ_INT(f.bound, bound);
        rl_up(&f, at);
        /* Two of three rows peep out below the first one, and there is a number. */
        rl_select(&f, 1u, 4u);
        rl_down(&f, at, 0u);
        bound = f.bound;
        rl_to(&f, lnv_vec2(at.x + 9.0f, at.y));
        LNV_CHECK_OK(lnv_ui_draw_drag_image(f.ui, NULL, &size, &hot));
        LNV_CHECK_NEAR(size.x, w + 8.0f + 6.0f, 0.01f);
        LNV_CHECK_NEAR(size.y, h + 8.0f + 6.0f, 0.01f);
        LNV_CHECK_OK(lnv_ui_cancel_drag(f.ui));
        LNV_CHECK_EQ_INT(f.bound, bound);
        LNV_CHECK(f.made - made <= (kind == RL_TABLE ? 4 : kind == RL_TREE ? 2 : 1)); /* a list keeps its node for the next time */
        rl_up(&f, at);
        if (kind == RL_SIDEWAYS) { /* it can be cut off at the end of a line, but not where the next column begins */
            LNV_CHECK_OK(lnv_node_set_float(f.ui, f.list, LNV_PROP_ITEM_EXTENT, 300.0f));
            rl_step(&f, 16);
            rl_lift(&f, 0u);
            LNV_CHECK_OK(lnv_ui_draw_drag_image(f.ui, NULL, &size, NULL));
            LNV_CHECK_NEAR(size.x, 256.0f, 0.01f);
            LNV_CHECK(size.y < 171.0f && size.y > 150.0f); /* as much smaller as it is less wide; there is a scroll bar */
            LNV_CHECK_OK(lnv_ui_cancel_drag(f.ui));
            LNV_CHECK_OK(lnv_node_set_float(f.ui, f.list, LNV_PROP_ITEM_EXTENT, 25.0f));
            rl_step(&f, 16);
            rl_up(&f, at);
        }
        /* The application shows something else: the pointer is where it was in the list, or where the application says. */
        for (pass = 0; pass < 3; ++pass) {
            g_rl_desc = lnv_ui_drag_desc_default();
            if (pass < 2) g_rl_desc.preview = f.slot;
            if (pass > 0) g_rl_desc.hotspot = lnv_vec2(3.0f, 4.0f);
            rl_click(&f, at, 0u);
            f.hook[RL_IN_PREPARE] = rl_start_with_desc;
            rl_down(&f, at, 0u);
            bound = f.bound;
            rl_to(&f, lnv_vec2(at.x + 9.0f, at.y));
            LNV_CHECK_OK(g_rl_started);
            LNV_CHECK((f.bound == bound) == (pass < 2)); /* then nobody needs the row */
            LNV_CHECK_OK(lnv_ui_draw_drag_image(f.ui, NULL, &size, &hot));
            LNV_CHECK_NEAR(size.x, pass < 2 ? 80.0f : w, 0.01f);
            LNV_CHECK_NEAR(size.y, pass < 2 ? 80.0f : h, 0.01f);
            LNV_CHECK_NEAR(hot.x, pass > 0 ? 3.0f : fminf(at.x + (kind == RL_TABLE || kind == RL_TREE ? 0.0f : 1.0f), 80.0f), 0.01f);
            LNV_CHECK_NEAR(hot.y, pass > 0 ? 4.0f : fminf(at.y + (kind == RL_TABLE || kind == RL_TREE ? 0.0f : 1.0f), 80.0f), 0.01f);
            LNV_CHECK_OK(lnv_ui_cancel_drag(f.ui));
            rl_up(&f, at);
        }
        rl_close(&f);
    }
}

/* A percentage in a row is of the room that the row has, as it is in the list. */
static void test_picture_of_half_rows(void)
{
    int kind;
    for (kind = 0; kind < RL_KINDS; ++kind) {
        RlUi f;
        LnvVec2 size = { 0.0f, 0.0f }, at;
        LnvRect shown, got;
        size_t i;
        if (!rl_open(&f, (RlKind)kind, 7u)) return;
        f.half = true;
        rl_change(&f.model, LNV_LIST_CHANGE_RESET, 0u, 0u, 0u);
        rl_step(&f, 16);
        got = lnv_uidrag_rows_(f.ui, lnv_ui_get_node_(f.ui, f.list))->rect(f.ui, lnv_ui_get_node_(f.ui, f.list), 2u);
        at = lnv_vec2(got.x + (kind == RL_TREE ? 30.0f : fminf(got.w * 0.3f, 20.0f)), got.y + got.h * 0.3f); /* there, be it at the edge or in the middle */
        shown = lnv_node_bounds(f.ui, lnv_ui_hit_test(f.ui, at));
        LNV_CHECK(lnv_ui_hit_test(f.ui, at).id != f.list.id);
        rl_down(&f, at, 0u);
        rl_to(&f, lnv_vec2(at.x + 9.0f, at.y));
        LNV_CHECK_OK(lnv_ui_draw_drag_image(f.ui, NULL, &size, NULL));
        LNV_REQUIRE(lnv_uidrag_get_(f.ui)->parts.count > 0u);
        for (i = 0u; i < lnv_uidrag_get_(f.ui)->parts.count; ++i) {
            got = lnv_ui_get_node_(f.ui, LNV_VEC_AT(&lnv_uidrag_get_(f.ui)->parts, LnvUiRowPart_, i)->node)->layout.bounds;
            LNV_CHECK_NEAR(got.w, shown.w, 0.01f);
            LNV_CHECK_NEAR(got.h, shown.h, 0.01f);
        }
        LNV_CHECK_OK(lnv_ui_cancel_drag(f.ui));
        rl_close(&f);
    }
}

/* What the row shows changes: so does the picture. */
static void test_kinds_of_rows(void)
{
    RlUi f;
    LnvValue v;
    LnvTableColumnDesc cols[3];
    const LnvUiRowPart_ *part;
    uint32_t i;
    if (!rl_open(&f, RL_LIST, 0u)) return;
    LNV_CHECK_OK(rl_set_model(&f, NULL));
    rl_model_init(&f.model, 5u, 0u);
    f.model.base.vtbl = &rl_two_types;
    LNV_CHECK_OK(rl_set_model(&f, &f.model.base));
    rl_step(&f, 16);
    for (i = 1u; i < 5u; ++i) { /* the node of the picture is one for that kind, and is used for that kind afterwards */
        rl_lift(&f, i);
        LNV_CHECK_EQ_U64(lnv_uidrag_get_(f.ui)->parts.count, 1u);
        LNV_CHECK_OK(lnv_ui_cancel_drag(f.ui));
        rl_up(&f, rl_at(&f, i, 0.5f));
        rl_insert(&f.model, 0u, 40u + i * 2u);
        rl_insert(&f.model, 0u, 41u + i * 2u);
        rl_step(&f, 16);
        rl_remove(&f.model, 0u, 2u);
        rl_step(&f, 16);
    }
    rl_close(&f);
    /* A column that is hidden is not in the picture either. */
    if (!rl_open(&f, RL_TABLE, 5u)) return;
    for (i = 0u; i < 3u; ++i) {
        cols[i] = lnv_table_column_desc_default();
        cols[i].column_id = i + 1u;
        cols[i].title_utf8 = "a";
        cols[i].width_dip = 80.0f;
        cols[i].hidden = i == 0u;
    }
    LNV_CHECK_OK(lnv_table_view_set_columns(f.ui, f.list, cols, 3u));
    rl_step(&f, 16);
    rl_lift(&f, 1u);
    LNV_REQUIRE(lnv_uidrag_get_(f.ui)->parts.count == 2u);
    LNV_CHECK_EQ_U64(LNV_VEC_AT(&lnv_uidrag_get_(f.ui)->parts, LnvUiRowPart_, 0u)->tag, 2u);
    LNV_CHECK_NEAR(lnv_uidrag_get_(f.ui)->parts_size.x, 160.0f, 0.01f);
    rl_close(&f);
    /* A node that has shown a selected row is not selected in the picture; and that is not wider than it may be. */
    if (!rl_open(&f, RL_LIST, 60u)) return;
    LNV_CHECK_OK(lnv_node_set_length(f.ui, f.list, LNV_PROP_WIDTH, lnv_length_dp(390.0f)));
    rl_step(&f, 16);
    rl_click(&f, rl_at(&f, 1u, 0.5f), 0u);
    rl_key(&f, (LnvKey)'a', LNV_MOD_CTRL);
    rl_click(&f, rl_at(&f, 1u, 0.5f), LNV_MOD_CTRL);
    RL_SELECTED(&f, "0,2-59");
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_POINT;
    for (i = 0u; i < 4u; ++i) {
        v.u.vec2.y = i % 2u == 0u ? 700.0f : 0.0f;
        LNV_CHECK_OK(lnv_node_set(f.ui, f.list, LNV_PROP_SCROLL_OFFSET, &v));
        rl_step(&f, 16);
        rl_lift(&f, 3u);
        LNV_REQUIRE(lnv_uidrag_get_(f.ui)->parts.count == 1u);
        part = LNV_VEC_AT(&lnv_uidrag_get_(f.ui)->parts, LnvUiRowPart_, 0u);
        LNV_CHECK_EQ_U64(lnv_ui_get_node_(f.ui, part->node)->states & (LNV_STATE_SELECTED | LNV_STATE_DRAGGED), 0u);
        LNV_CHECK(part->rect.w <= LNV_UIDRAG_PREVIEW_MAX_ && lnv_uidrag_get_(f.ui)->parts_size.x <= LNV_UIDRAG_PREVIEW_MAX_);
        LNV_CHECK_OK(lnv_ui_cancel_drag(f.ui));
        rl_up(&f, rl_at(&f, 3u, 0.5f));
    }
    rl_close(&f);
}

static void rl_do_front_row(RlUi *f);

static void test_picture_follows(void)
{
    int kind;
    for (kind = 0; kind < 2; ++kind) {
        RlUi f;
        const LnvUiDrag_ *d;
        LnvNode node, mine;
        uint32_t binds, i;
        int32_t bound;
        if (!rl_open(&f, kind == 0 ? RL_LIST : RL_TABLE, 40u)) return;
        rl_select(&f, 2u, 3u);
        rl_lift(&f, 3u);
        d = lnv_uidrag_get_(f.ui);
        LNV_REQUIRE(d->parts.count > 0u);
        node = LNV_VEC_AT(&d->parts, LnvUiRowPart_, 0u)->node;
        RL_SAME(lnv_node_get_string(f.ui, node, LNV_PROP_TEXT, NULL), "3");
        for (i = 0u; i < 2u; ++i) { /* a RESET: it is somewhere else, and shows something else */
            f.add = 100u - i * 100u;
            rl_reverse(&f.model);
            rl_step(&f, 16);
            LNV_CHECK_EQ_U64(d->pressed_row, i == 0u ? 36u : 3u);
            LNV_REQUIRE(d->parts.count > 0u);
            node = LNV_VEC_AT(&d->parts, LnvUiRowPart_, 0u)->node;
            RL_SAME(lnv_node_get_string(f.ui, node, LNV_PROP_TEXT, NULL), i == 0u ? "103" : "3");
        }
        bound = f.bound;
        f.model.ids[3] = 44u;
        rl_change(&f.model, LNV_LIST_CHANGE_UPDATE, 3u, 1u, 0u);
        rl_step(&f, 16);
        LNV_CHECK_EQ_INT(f.bound, bound + 1 + kind); /* the row in the list, again; the picture before this one has gone back */
        LNV_REQUIRE(d->parts.count > 0u);
        node = LNV_VEC_AT(&d->parts, LnvUiRowPart_, 0u)->node;
        RL_SAME(lnv_node_get_string(f.ui, node, LNV_PROP_TEXT, NULL), "44");
        binds = f.binds;
        rl_change(&f.model, LNV_LIST_CHANGE_UPDATE, 30u, 5u, 0u); /* rows that nobody sees */
        rl_step(&f, 16);
        LNV_CHECK_EQ_U64(f.binds, binds);
        mine = f.list; /* nor when another list gets a delegate */
        f.list = rl_child(&f, kind == 0 ? LNV_WIDGET_LIST_VIEW : LNV_WIDGET_TABLE_VIEW, lnv_rect(210.0f, 100.0f, 80.0f, 100.0f));
        rl_set_delegate(&f);
        LNV_CHECK_OK(rl_set_model(&f, &f.other.base));
        f.list = mine;
        rl_step(&f, 16);
        rl_insert(&f.other, 0u, 45u); /* nor are its rows these */
        rl_step(&f, 16);
        LNV_CHECK_EQ_U64(d->pressed_row, 3u);
        LNV_CHECK_EQ_U64(d->own->items.ranges[0].first, 2u);
        for (i = 0u; i < 3u; ++i) { /* it is still that row, wherever it is now: before 2 3, then 1 2 3, then 3 2 */
            const LnvListRange one = { 3u, 1u };
            char want[8];
            if (i < 2u) rl_insert(&f.model, i == 0u ? 0u : 4u, 50u + i);
            else rl_move_rows(&f.model, &one, 1u, 20u);
            LNV_REQUIRE(lnv_uidrag_get_(f.ui)->pressed_row == (i == 0u ? 4u : i == 1u ? 5u : 4u));
            f.model.ids[i == 1u ? 5u : 4u] = 60u + i;
            rl_change(&f.model, LNV_LIST_CHANGE_UPDATE, i == 1u ? 5u : 4u, 1u, 0u);
            rl_step(&f, 16);
            LNV_REQUIRE(d->parts.count > 0u);
            node = LNV_VEC_AT(&d->parts, LnvUiRowPart_, 0u)->node;
            (void)snprintf(want, sizeof(want), "%u", 60u + i);
            RL_SAME(lnv_node_get_string(f.ui, node, LNV_PROP_TEXT, NULL), want);
        }
        rl_set_delegate(&f); /* there is no picture before the next update, and nothing is left of the last one */
        LNV_CHECK_EQ_INT(lnv_ui_draw_drag_image(f.ui, NULL, NULL, NULL), LNV_ERR_NOT_FOUND);
        rl_step(&f, 16);
        LNV_CHECK_OK(lnv_ui_draw_drag_image(f.ui, NULL, NULL, NULL));
        rl_remove(&f.model, 4u, 1u); /* the other one is left */
        rl_step(&f, 16);
        LNV_REQUIRE(d->parts.count > 0u);
        node = LNV_VEC_AT(&d->parts, LnvUiRowPart_, 0u)->node;
        RL_SAME(lnv_node_get_string(f.ui, node, LNV_PROP_TEXT, NULL), "2");
        LNV_CHECK(rl_dragging(&f));
        for (i = 0u; i < 2u; ++i) { /* rows come in front while it is made: it is made once more */
            char want[8];
            rl_set_delegate(&f);
            f.hook[i == 0u ? RL_IN_CREATE : RL_IN_BIND] = rl_do_front_row;
            rl_step(&f, 16);
            rl_step(&f, 16);
            LNV_REQUIRE(d->parts.count > 0u);
            node = LNV_VEC_AT(&d->parts, LnvUiRowPart_, 0u)->node;
            (void)snprintf(want, sizeof(want), "%u", (unsigned)f.model.ids[d->pressed_row != LNV_LIST_NO_INDEX ? d->pressed_row : d->own->items.ranges[0].first]);
            RL_SAME(lnv_node_get_string(f.ui, node, LNV_PROP_TEXT, NULL), want);
            RL_SAME(want, "2");
        }
        lnv_node_destroy(f.ui, f.list); /* and when the list goes nothing of it is left */
        rl_step(&f, 16);
        LNV_CHECK(!rl_dragging(&f) && lnv_ui_get_node_(f.ui, node) == NULL);
        LNV_CHECK_EQ_U64(d->parts.count, 0u);
        rl_close(&f);
    }
}

/* A list that is disabled does not let go of its rows, and neither does one in something that is disabled. */
static void test_disabled(void)
{
    int kind, on;
    for (kind = 0; kind < 2; ++kind) {
        for (on = 0; on < 3; ++on) {
            RlUi f;
            if (!rl_open(&f, kind == 0 ? RL_LIST : RL_TABLE, 9u)) return;
            LNV_CHECK_OK(lnv_node_set_bool(f.ui, on == 1 ? f.board : f.list, LNV_PROP_ENABLED, on == 2));
            rl_step(&f, 16);
            rl_lift(&f, 3u);
            LNV_CHECK(rl_dragging(&f) == (on == 2));
            rl_up(&f, rl_at(&f, 6u, 0.9f));
            LNV_CHECK_EQ_U64(f.drops, on == 2 ? 1u : 0u);
            if (on == 2) rl_lift(&f, 3u);
            f.said[0] = '\0';
            rl_close(&f);
            RL_SAME(f.said, ""); /* nor does anybody hear of a drag that ends with the UI */
        }
    }
}

/* The rows that are dragged are dimmed, wherever they are, and not any longer than that. */
static void rl_make_many(RlUi *f) /* so many nodes that the others are somewhere else afterwards */
{
    uint32_t i;
    for (i = 0u; i < 4000u; ++i) {
        LnvNode n;
        LNV_CHECK_OK(lnv_node_create(f->ui, LNV_WIDGET_PANEL, &n));
    }
}

static void rl_do_front_row(RlUi *f) { rl_insert(&f->model, 0u, 63u); }

static void test_picture_with_many_nodes(void)
{
    int kind, i;
    for (kind = 0; kind < 2; ++kind) {
        RlUi f;
        LnvVec2 size;
        if (!rl_open(&f, kind == 0 ? RL_LIST : RL_TABLE, 7u)) return;
        rl_select(&f, 2u, 3u);
        rl_down(&f, rl_at(&f, 3u, 0.5f), 0u);
        f.hook[RL_IN_BIND] = rl_make_many;
        rl_to(&f, rl_at(&f, 5u, 0.5f));
        LNV_CHECK(f.hook[RL_IN_BIND] == NULL);
        LNV_CHECK_OK(lnv_ui_draw_drag_image(f.ui, NULL, &size, NULL));
        LNV_CHECK_NEAR(size.y, 20.0f + 4.0f + 6.0f, 0.01f);
        rl_close(&f);
        /* Rows come in front while only the picture is made. */
        for (i = 0; i < 2; ++i) {
            const LnvVec *parts;
            if (!rl_open(&f, kind == 0 ? RL_LIST : RL_TABLE, 7u)) return;
            rl_down(&f, rl_at(&f, 3u, 0.5f), 0u);
            f.hook[i == 0 ? RL_IN_BIND : RL_IN_CREATE] = rl_do_front_row;
            rl_to(&f, rl_at(&f, 5u, 0.5f));
            LNV_CHECK_EQ_U64(f.model.count, 8u);
            rl_step(&f, 16);
            parts = &lnv_uidrag_get_(f.ui)->parts;
            LNV_REQUIRE(parts->count > 0u);
            RL_SAME(lnv_node_get_string(f.ui, LNV_VEC_AT(parts, LnvUiRowPart_, 0u)->node, LNV_PROP_TEXT, NULL), "3");
            rl_close(&f);
        }
        /* The delegate makes none: there is nothing in the picture. */
        if (!rl_open(&f, kind == 0 ? RL_LIST : RL_TABLE, 7u)) return;
        f.none = true;
        rl_lift(&f, 3u);
        LNV_CHECK(rl_dragging(&f) && lnv_uidrag_get_(f.ui)->parts.count == 0u);
        rl_to(&f, rl_at(&f, 5u, 0.8f));
        rl_up(&f, rl_at(&f, 5u, 0.8f));
        LNV_CHECK_EQ_U64(f.drops, 1u);
        rl_close(&f);
    }
}

/* The delegate destroys the list while the picture is being made. It is gone when that update is over, not later. */
static void test_picture_destroys_the_list(void)
{
    int kind;
    for (kind = 0; kind < 2; ++kind) {
        RlUi f;
        if (!rl_open(&f, kind == 0 ? RL_LIST : RL_TABLE, 7u)) return;
        rl_down(&f, rl_at(&f, 3u, 0.5f), 0u);
        f.hook[RL_IN_BIND] = rl_bad_destroy;
        rl_to(&f, rl_at(&f, 5u, 0.5f));
        LNV_CHECK(f.hook[RL_IN_BIND] == NULL);
        LNV_CHECK(lnv_ui_get_node_(f.ui, f.list) == NULL);
        LNV_CHECK(!rl_dragging(&f) && lnv_uidrag_get_(f.ui)->parts.count == 0u);
        LNV_CHECK_EQ_U64(f.finishes, 1u);
        rl_close(&f);
    }
}

static void rl_handle_cancel(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    rl_bad_destroy((RlUi *)user);
}

/* What handlers destroy in these calls is gone when they return. */
static void test_calls_that_destroy_the_list(void)
{
    int kind, start;
    for (kind = 0; kind < 2; ++kind) {
        for (start = 0; start < 2; ++start) {
            RlUi f;
            LnvUiDragDesc desc = lnv_ui_drag_desc_default();
            if (!rl_open(&f, kind == 0 ? RL_LIST : RL_TABLE, 7u)) return;
            rl_down(&f, rl_at(&f, 3u, 0.5f), 0u);
            if (start != 0) LNV_CHECK_OK(lnv_node_on(f.ui, f.list, LNV_UI_EVENT_POINTER_CANCEL, 0u, rl_handle_cancel, &f, NULL));
            LNV_CHECK_OK(lnv_ui_start_drag(f.ui, f.list, &desc));
            if (start == 0) {
                f.hook[RL_IN_FINISH] = rl_bad_destroy;
                LNV_CHECK_OK(lnv_ui_cancel_drag(f.ui));
            }
            LNV_CHECK(lnv_ui_get_node_(f.ui, f.list) == NULL);
            LNV_CHECK(!rl_dragging(&f));
            rl_close(&f);
        }
    }
}

static void test_dimmed_rows(void)
{
    int kind;
    for (kind = 0; kind < 4; ++kind) {
        RlUi f;
        uint32_t row, pass;
        if (!rl_open(&f, kind % 2 == 0 ? RL_LIST : RL_TABLE, 7u)) return;
        rl_select(&f, 2u, 3u);
        rl_click(&f, rl_at(&f, 0u, 0.5f), LNV_MOD_CTRL);
        rl_click(&f, rl_at(&f, 5u, 0.5f), LNV_MOD_CTRL);
        if (kind >= 2) { /* the application shows something else */
            g_rl_desc = lnv_ui_drag_desc_default();
            g_rl_desc.preview = f.slot;
            f.hook[RL_IN_PREPARE] = rl_start_with_desc;
        }
        rl_lift(&f, 3u);
        for (pass = 0u; pass < 3u; ++pass) {
            rl_step(&f, 16);
            for (row = 0u; row < 7u; ++row) {
                LnvNode n = lnv_ui_hit_test(f.ui, rl_at(&f, row, 0.5f));
                bool dim = (lnv_node_states(f.ui, n) & LNV_STATE_DRAGGED) != 0u;
                uint32_t was = row - pass; /* a row has come in front of them after the first pass */
                LNV_CHECK(dim == (pass < 2u && (was == 0u || was == 2u || was == 3u || was == 5u)));
            }
            LNV_CHECK((lnv_node_states(f.ui, f.list) & LNV_STATE_DRAGGED) == 0u);
            if (pass == 0u) rl_insert(&f.model, 0u, 40u);
            if (pass == 1u) {
                rl_to(&f, lnv_vec2(250.0f, 200.0f)); /* away from the list: it is not drawn again for that */
                LNV_CHECK(f.ui->drag->rows_of.id == f.list.id);
                LNV_CHECK_OK(lnv_ui_cancel_drag(f.ui));
                LNV_CHECK(f.ui->drag->rows_of.id == 0u);
            }
        }
        rl_close(&f);
    }
}

/* ==== It is not on =========================================================================== */

static int g_rl_warnings;

static void rl_logged(void *user, const LnvLogRecord *record)
{
    LNV_UNUSED(user);
    if (strstr(record->message, "canReorder") != NULL && strstr(record->message, "lnv_ui_enable_drag_drop") != NULL &&
        strstr(record->message, "lnv_app_enable_drag_drop") != NULL) {
        g_rl_warnings++;
    }
}

static void test_not_enabled(void)
{
    int kind;
    for (kind = 0; kind < 2; ++kind) {
        RlUi f;
        LnvSemanticInfo info;
        LnvSemanticId id;
        g_rl_log = rl_logged;
        if (!rl_open_with(&f, kind == 0 ? RL_LIST : RL_TABLE, 7u, false)) return;
        g_rl_log = NULL;
        g_rl_warnings = 0;
        LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.list, LNV_PROP_CAN_REORDER, false));
        rl_select(&f, 1u, 1u);
        LNV_CHECK_EQ_INT(g_rl_warnings, 0);
        LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.list, LNV_PROP_CAN_REORDER, true));
        rl_lift(&f, 1u);
        rl_to(&f, rl_at(&f, 4u, 0.5f));
        rl_up(&f, rl_at(&f, 4u, 0.5f));
        LNV_CHECK_EQ_INT(g_rl_warnings, 1); /* once is enough */
        rl_select(&f, 1u, 1u);
        rl_key(&f, LNV_KEY_DOWN, LNV_MOD_ALT);
        LNV_CHECK_EQ_INT(g_rl_warnings, 1);
        RL_SELECTED(&f, "2"); /* as without canReorder */
        LNV_CHECK_EQ_INT(lnv_ui_move_selected(f.ui, f.list, 1), LNV_ERR_PRECONDITION);
        RL_ORDER(&f, "0 1 2 3 4 5 6");
        LNV_CHECK_EQ_U64(f.overs + f.drops + f.prepares, 0u);
        memset(&info, 0, sizeof(info));
        info.size = (uint32_t)sizeof(info);
        id = lnv_semantic_id_node(kind == 0 ? lnv_ui_hit_test(f.ui, rl_at(&f, 1u, 0.5f)) : f.list);
        if (kind == 1) id.sub_id = 2u;
        LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, id, &info));
        LNV_CHECK_EQ_U64(info.base.actions & (LNV_SEM_ACTION_MOVE_BACKWARD | LNV_SEM_ACTION_MOVE_FORWARD), 0u);
        LNV_CHECK(lnv_ui_semantic_action_ex(f.ui, id, LNV_SEM_ACTION_MOVE_FORWARD, NULL) != LNV_OK);
        RL_ORDER(&f, "0 1 2 3 4 5 6");
        rl_close(&f);
    }
}

/* ==== Handlers that do the worst ============================================================= */

static void rl_bad_destroy(RlUi *f) { lnv_node_destroy(f->ui, f->list); }
static void rl_bad_model(RlUi *f) { (void)rl_set_model(f, &f->other.base); }
static void rl_bad_no_model(RlUi *f) { (void)rl_set_model(f, NULL); }
static void rl_bad_reset(RlUi *f) { rl_reverse(&f->model); }
static void rl_bad_cancel(RlUi *f) { (void)lnv_ui_cancel_drag(f->ui); }
static void rl_bad_move(RlUi *f) { (void)lnv_ui_move_selected(f->ui, f->list, 1); }
static void rl_bad_off(RlUi *f) { (void)lnv_node_set_bool(f->ui, f->list, LNV_PROP_CAN_REORDER, false); }
static void rl_bad_columns(RlUi *f) { if (f->kind == RL_TABLE) (void)lnv_table_view_set_columns(f->ui, f->list, NULL, 0u); }

static void rl_bad_remove(RlUi *f)
{
    while (f->model.count > 1u) rl_remove(&f->model, f->model.count - 1u, 1u);
}

static void rl_bad_delegate(RlUi *f)
{
    if (f->kind == RL_TABLE) (void)lnv_table_view_set_delegate(f->ui, f->list, NULL);
    else (void)lnv_list_view_set_delegate(f->ui, f->list, NULL);
}

static void rl_bad_start(RlUi *f)
{
    LnvUiDragDesc desc = lnv_ui_drag_desc_default();
    desc.text = "x";
    (void)lnv_ui_start_drag(f->ui, f->list, &desc);
}

static void test_the_worst_handlers(void)
{
    static const RlHook hooks[] = { rl_bad_destroy, rl_bad_model, rl_bad_no_model, rl_bad_reset, rl_bad_cancel, rl_bad_move,
                                    rl_bad_off,     rl_bad_columns, rl_bad_remove, rl_bad_delegate, rl_bad_start };
    uint32_t kind, where, way;
    size_t i;
    for (kind = 0u; kind < 2u; ++kind) {
        for (where = 0u; where < RL_INS; ++where) {
            for (i = 0u; i < sizeof(hooks) / sizeof(hooks[0]); ++i) {
                for (way = 0u; way < 5u; ++way) { /* at three points of a drag, then a key, then a reader */
                    RlUi f;
                    LnvSemanticId id;
                    if (!rl_open(&f, kind == 0u ? RL_LIST : RL_TABLE, 12u)) return;
                    rl_select(&f, 1u, 2u);
                    f.quiet = true;
                    if (way == 0u) f.hook[where] = hooks[i];
                    if (way < 3u) {
                        rl_down(&f, rl_at(&f, 2u, 0.5f), 0u);
                        rl_to(&f, rl_at(&f, 4u, 0.9f));
                        if (way == 1u) f.hook[where] = hooks[i];
                        rl_to(&f, lnv_vec2(250.0f, 100.0f));
                        rl_to(&f, rl_at(&f, 5u, 0.9f));
                        if (way == 2u) f.hook[where] = hooks[i];
                        rl_up(&f, rl_at(&f, 6u, 0.9f));
                    } else {
                        f.hook[where] = hooks[i];
                        id = lnv_semantic_id_node(kind == 0u ? lnv_ui_hit_test(f.ui, rl_at(&f, 2u, 0.5f)) : f.list);
                        if (kind == 1u) id.sub_id = 3u;
                        if (way == 3u) rl_key(&f, LNV_KEY_DOWN, LNV_MOD_ALT);
                        else (void)lnv_ui_semantic_action_ex(f.ui, id, LNV_SEM_ACTION_MOVE_BACKWARD, NULL);
                    }
                    rl_step(&f, 16);
                    rl_step(&f, 16);
                    memset(f.hook, 0, sizeof(f.hook));
                    if (lnv_uidrag_get_(f.ui)->own != NULL) {
                        LNV_CHECK_OK(lnv_ui_cancel_drag(f.ui));
                    }
                    LNV_CHECK(!lnv_uidrag_get_(f.ui)->over && lnv_uidrag_get_(f.ui)->parts.count == 0u);
                    rl_close(&f); /* and nothing is left behind */
                }
            }
        }
    }
}

/* ==== Without memory ========================================================================= */

/* Memory runs out at every single point of a move. The handler gets all the rows or is not called. */
static void test_out_of_memory(void)
{
    uint32_t kind, way;
    for (kind = 0u; kind < 2u; ++kind) {
        for (way = 0u; way < 3u; ++way) { /* a command, a key, a drag */
            bool enough = false;
            int64_t k;
            for (k = 0; !enough && k < 2000; ++k) {
                RlUi f;
                LnvResult r = LNV_OK;
                if (!rl_open(&f, kind == 0u ? RL_LIST : RL_TABLE, 9u)) return;
                rl_select(&f, 1u, 2u);
                rl_click(&f, rl_at(&f, 4u, 0.5f), LNV_MOD_CTRL);
                f.no_memory = true;
                f.len = 0u;
                lnv_tracking_allocator_fail_after(&f.tracker, k);
                if (way == 0u) {
                    r = lnv_ui_move_selected(f.ui, f.list, 1);
                    LNV_CHECK(r == LNV_OK || r == LNV_ERR_OUT_OF_MEMORY);
                    LNV_CHECK_EQ_U64(f.drops, r == LNV_OK ? 1u : 0u); /* it does not keep quiet about it */
                } else if (way == 1u) {
                    rl_key(&f, LNV_KEY_DOWN, LNV_MOD_ALT);
                } else {
                    rl_down(&f, rl_at(&f, 2u, 0.5f), 0u);
                    rl_to(&f, rl_at(&f, 4u, 0.9f));
                    rl_up(&f, rl_at(&f, 4u, 0.9f));
                }
                enough = f.tracker.fail_after_ > 0;
                lnv_tracking_allocator_fail_after(&f.tracker, -1);
                LNV_CHECK_OK(lnv_ui_cancel_drag(f.ui));
                rl_step(&f, 16);
                f.no_memory = false;
                rl_step(&f, 16);
                LNV_CHECK(f.drops <= 1u && !lnv_uidrag_get_(f.ui)->over);
                if (f.drops == 1u) RL_SAME(f.rows, "1-2,4");
                RL_ORDER(&f, f.drops == 0u ? "0 1 2 3 4 5 6 7 8" : "0 3 1 2 4 5 6 7 8");
                LNV_CHECK(!enough || (f.drops == 1u && r == LNV_OK));
                rl_close(&f);
            }
            LNV_CHECK(enough && k > 3);
        }
    }
}

/* ==== At random ============================================================================== */

/* A drag, with changes in between, compared with moving the rows by hand: whatever is dragged goes where it was dropped, in
 * the same order, and the others stay in theirs. */
static void test_random_drags(void)
{
    uint32_t round;
    g_ro_seed = 0x5EED0040u;
    for (round = 0u; round < 1500u; ++round) {
        RlUi f;
        RlKind kind = (RlKind)ro_random(RL_KINDS);
        uint32_t count = 4u + ro_random(4u), i, changes, next_id = 40u, dragged_count = 0u, want_count = 0u, to;
        bool dragged[RL_ROWS];
        uint32_t want[RL_ROWS];
        if (!rl_open(&f, kind, count)) return;
        f.quiet = true;
        memset(dragged, 0, sizeof(dragged)); /* by id */
        rl_select(&f, ro_random(count), 0u);
        rl_click(&f, rl_at(&f, ro_random(count), 0.5f), 0u);
        for (i = ro_random(4u); i > 0u; --i) rl_click(&f, rl_at(&f, ro_random(count), 0.5f), LNV_MOD_CTRL);
        {
            uint32_t pressed = ro_random(count);
            LnvUiNode_ *n = lnv_ui_get_node_(f.ui, f.list);
            const LnvUiRowsHooks_ *rows = lnv_uidrag_rows_(f.ui, n);
            if (rows->is_selected(f.ui, n, pressed)) {
                for (i = 0u; i < count; ++i) dragged[f.model.ids[i]] = rows->is_selected(f.ui, n, i);
            } else {
                dragged[f.model.ids[pressed]] = true;
            }
            rl_lift(&f, pressed);
        }
        LNV_REQUIRE(rl_dragging(&f));
        for (changes = ro_random(5u); changes > 0u && f.model.count > 1u; --changes) {
            uint32_t at = ro_random(f.model.count);
            switch (ro_random(4u)) {
            case 0u: /* all of them are in view, and nothing scrolls */
                if (f.model.count < 8u) rl_insert(&f.model, at, next_id++);
                break;
            case 1u: rl_remove(&f.model, at, 1u); break;
            case 2u: {
                LnvListRange r;
                r.first = at;
                r.count = 1u + ro_random(f.model.count - at);
                rl_move_rows(&f.model, &r, 1u, ro_random(f.model.count + 1u));
                break;
            }
            default: rl_reverse(&f.model); break;
            }
            if (ro_random(2u) == 0u) rl_to(&f, rl_at(&f, ro_random(f.model.count), 0.3f));
        }
        for (i = 0u; i < f.model.count; ++i) dragged_count += dragged[f.model.ids[i]] ? 1u : 0u;
        if (dragged_count == 0u) {
            rl_step(&f, 16);
            LNV_CHECK(!rl_dragging(&f));
        } else {
            uint32_t row = ro_random(f.model.count);
            bool after = ro_random(2u) == 0u, same = true;
            to = row + (after ? 1u : 0u);
            for (i = 0u; i < to; ++i) if (!dragged[f.model.ids[i]]) want[want_count++] = f.model.ids[i];
            for (i = 0u; i < f.model.count; ++i) if (dragged[f.model.ids[i]]) want[want_count++] = f.model.ids[i];
            for (i = to; i < f.model.count; ++i) if (!dragged[f.model.ids[i]]) want[want_count++] = f.model.ids[i];
            for (i = 0u; i < f.model.count; ++i) same = same && want[i] == f.model.ids[i];
            rl_step(&f, 16);
            rl_to(&f, rl_at(&f, row, after ? 0.8f : 0.2f));
            rl_up(&f, rl_at(&f, row, after ? 0.8f : 0.2f));
            LNV_CHECK_EQ_U64(f.drops, same ? 0u : 1u);
            for (i = 0u; i < f.model.count; ++i) {
                if (want[i] != f.model.ids[i]) {
                    lnv_test_failf(__FILE__, __LINE__, "round %u, kind %d: row %u is %u, not %u", (unsigned)round, (int)kind, (unsigned)i,
                                   (unsigned)f.model.ids[i], (unsigned)want[i]);
                    break;
                }
            }
        }
        LNV_CHECK_EQ_U64(f.finishes, 1u);
        rl_close(&f);
        if (lnv_test_current_failed()) return;
    }
}

/* ==== Very many rows ========================================================================= */

static uint32_t rl_many_count(const LnvListModel *m) { LNV_UNUSED(m); return 10000000u; }
static uint64_t rl_many_key(const LnvListModel *m, uint32_t index)
{
    ((RlModel *)(uintptr_t)m)->key_calls++;
    return index + 1u;
}
static uint32_t rl_many_find(const LnvListModel *m, uint64_t key) { LNV_UNUSED(m); return (uint32_t)(key - 1u); }

/* Half of ten million rows are one range: nobody goes through them one by one. */
static void test_ten_million_rows(void)
{
    static const LnvListModelVtbl vtbl = { (uint32_t)sizeof(LnvListModelVtbl), rl_many_count, rl_many_key, NULL, rl_many_find,
                                           rl_model_subscribe, rl_model_unsubscribe };
    RlUi f;
    RlModel many;
    LnvAllocStats before, after;
    int i;
    if (!rl_open(&f, RL_LIST, 1u)) return;
    memset(&many, 0, sizeof(many));
    many.base.vtbl = &vtbl;
    LNV_CHECK_OK(rl_set_model(&f, &many.base));
    f.moves = false;
    rl_step(&f, 16);
    rl_click(&f, rl_at(&f, 1u, 0.5f), 0u);
    LNV_CHECK_OK(lnv_list_view_scroll_to_index(f.ui, f.list, 5000000u, LNV_LIST_SCROLL_CENTER, false));
    rl_step(&f, 16);
    rl_click(&f, rl_at(&f, 5u, 0.5f), LNV_MOD_SHIFT);
    LNV_CHECK(lnv_list_view_selected_count(f.ui, f.list) > 4999990u);
    lnv_tracking_allocator_stats(&f.tracker, &before);
    many.key_calls = 0u;
    rl_lift(&f, 3u);
    LNV_CHECK(rl_dragging(&f));
    for (i = 0; i < 20; ++i) rl_to(&f, rl_at(&f, (uint32_t)i % 10u, 0.6f));
    lnv_tracking_allocator_stats(&f.tracker, &after);
    LNV_CHECK(many.key_calls < 1000u);
    LNV_CHECK(after.live_bytes - before.live_bytes < 65536u);
    f.len = 0u;
    rl_key(&f, LNV_KEY_ESCAPE, 0u);
    rl_up(&f, rl_at(&f, 2u, 0.5f));
    rl_key(&f, LNV_KEY_UP, LNV_MOD_ALT);
    LNV_CHECK(many.key_calls < 1000u);
    LNV_CHECK_EQ_U64(f.drops, 1u);
    LNV_CHECK_OK(rl_set_model(&f, NULL));
    rl_close(&f);
}

/* ==== Found in the review ===================================================================== */

static LnvResult g_rl_result;

static void rl_do_insert_first(RlUi *f) { rl_insert(&f->model, 0u, 40u); }
static void rl_do_keep_last(RlUi *f) { rl_remove(&f->model, 0u, f->model.count - 1u); }
static void rl_do_destroy(RlUi *f) { lnv_node_destroy(f->ui, f->list); }

/* All of the row is in view. */
static bool rl_is_seen(const RlUi *f, uint32_t row)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(f->ui, f->list);
    const LnvUiRowsHooks_ *hooks = lnv_uidrag_rows_(f->ui, n);
    LnvUiRows_ rows;
    LnvRect r = hooks->rect(f->ui, n, row);
    memset(&rows, 0, sizeof(rows));
    hooks->info(f->ui, n, &rows);
    return r.x >= rows.area.x - 0.01f && r.y >= rows.area.y - 0.01f && r.y + r.h <= rows.area.y + rows.area.h + 0.01f &&
           (f->kind == RL_TABLE || r.x + r.w <= rows.area.x + rows.area.w + 0.01f);
}

/* With the next update a row is filled anew, and the application changes the model in there: that is only taken in with the one
 * after it, or when somebody needs the numbers. */
static void rl_fall_behind(RlUi *f, uint32_t row, RlHook change)
{
    rl_change(&f->model, LNV_LIST_CHANGE_UPDATE, row, 1u, 0u);
    f->hook[RL_IN_BIND] = change;
}

static bool rl_is_behind(const RlUi *f)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(f->ui, f->list);
    LnvUiRows_ rows;
    memset(&rows, 0, sizeof(rows));
    lnv_uidrag_rows_(f->ui, n)->info(f->ui, n, &rows);
    return rows.ahead;
}

/* A row is filled anew, and the application adds one in front in there: the list knows that only with the next update, and
 * has the old numbers when the rows are let go or a command comes. */
static void test_rows_come_before_the_drop(void)
{
    static const uint32_t order[7] = { 40u, 0u, 2u, 1u, 3u, 4u, 5u };
    int how;
    for (how = 0; how < 3; ++how) {
        RlUi f;
        if (!rl_open(&f, RL_LIST, 6u)) return;
        rl_select(&f, 1u, 1u);
        if (how == 0) {
            rl_lift(&f, 1u);
            rl_to(&f, rl_at(&f, 2u, 0.8f));
            rl_change(&f.model, LNV_LIST_CHANGE_UPDATE, 5u, 1u, 0u);
            f.hook[RL_IN_BIND] = rl_do_insert_first;
            rl_up(&f, rl_at(&f, 2u, 0.8f));
        } else {
            rl_set_delegate(&f); /* all rows are made anew in the layout */
            f.hook[RL_IN_BIND] = rl_do_insert_first;
            rl_step(&f, 16);
            if (how == 1) LNV_CHECK_OK(lnv_ui_move_selected(f.ui, f.list, 1));
            else rl_key(&f, LNV_KEY_DOWN, LNV_MOD_ALT);
        }
        LNV_CHECK_EQ_U64(f.drops, 1u);
        LNV_CHECK(f.model.count == 7u && memcmp(f.model.ids, order, sizeof(order)) == 0);
        rl_step(&f, 16);
        RL_SELECTED(&f, "3");
        RL_SAME(f.said, "Moved to 4 of 7");
        LNV_CHECK(rl_is_seen(&f, 3u));
        rl_close(&f);
    }
}

/* The picture is not made of a row that the model does not have any more. (rl_bind_node checks the number.) */
static void test_picture_waits_for_the_rows(void)
{
    RlUi f;
    if (!rl_open(&f, RL_LIST, 6u)) return;
    rl_down(&f, rl_at(&f, 5u, 0.5f), 0u);
    rl_change(&f.model, LNV_LIST_CHANGE_UPDATE, 0u, 1u, 0u);
    f.hook[RL_IN_BIND] = rl_do_keep_last;
    rl_to(&f, lnv_vec2(60.0f, 100.0f));
    LNV_CHECK(rl_dragging(&f));
    rl_step(&f, 16);
    LNV_CHECK_EQ_U64(lnv_uidrag_get_(f.ui)->parts.count, 1u); /* and now it is there */
    rl_close(&f);
}

/* A control of the application in the row that is shown below the pointer ends the drag when it hears of its styles. */
static bool g_rl_stop;
static void rl_stop_changed(const LnvWidgetSelf *self, LnvPropId prop)
{
    LNV_UNUSED(prop);
    if (!g_rl_stop) return;
    g_rl_stop = false;
    g_rl_result = lnv_ui_cancel_drag(self->ui);
}

static LnvResult rl_create_stop(LnvUi *ui, uint32_t view_type, void *user, LnvNode *out)
{
    LnvResult r = lnv_node_create_by_name(ui, "Stop", out);
    LNV_UNUSED(view_type);
    if (r == LNV_OK) ((RlUi *)user)->made++;
    return r;
}

static void rl_bind_stop(LnvUi *ui, LnvNode node, const LnvListModel *model, uint32_t index, void *user)
{
    LNV_UNUSED(node);
    LNV_UNUSED(model);
    LNV_UNUSED(index);
    ((RlUi *)user)->bound++;
    g_rl_stop = lnv_uidrag_get_(ui)->own != NULL; /* the picture gets its styles next */
}

static void test_picture_ends_the_drag(void)
{
    RlUi f;
    LnvWidgetCallbacks cb = lnv_widget_callbacks_init();
    LnvWidgetClassDesc desc;
    LnvWidgetClassId id;
    LnvListViewDelegate dg = lnv_list_view_delegate_default();
    if (!rl_open(&f, RL_LIST, 6u)) return;
    cb.property_changed = rl_stop_changed;
    memset(&desc, 0, sizeof(desc));
    desc.size = (uint32_t)sizeof(desc);
    desc.name = "Stop";
    desc.base = "Button";
    desc.callbacks = &cb;
    desc.flags = LNV_WIDGET_CLASS_EXTENDS_BASE;
    LNV_CHECK_OK(lnv_ui_register_widget(f.ui, &desc, &id));
    dg.create_item = rl_create_stop;
    dg.bind_item = rl_bind_stop;
    dg.unbind_item = rl_unbind_item;
    dg.user = &f;
    LNV_CHECK_OK(lnv_list_view_set_delegate(f.ui, f.list, &dg));
    rl_step(&f, 16);
    g_rl_stop = false;
    g_rl_result = LNV_ERR_NOT_FOUND;
    rl_lift(&f, 1u);
    LNV_CHECK_OK(g_rl_result);
    LNV_CHECK(!rl_dragging(&f));
    LNV_CHECK_EQ_U64(f.finishes, 1u);
    g_rl_stop = false;
    rl_close(&f);
}

/* item_view_type is a call of the delegate like the others: the list keeps the one that it has. */
static RlUi *g_rl_ui;
static uint32_t rl_type_without_delegate(const LnvListModel *m, uint32_t index)
{
    LNV_UNUSED(m);
    LNV_UNUSED(index);
    if (!g_rl_ui->ui->in_update && lnv_uidrag_get_(g_rl_ui->ui)->own != NULL) g_rl_result = lnv_list_view_set_delegate(g_rl_ui->ui, g_rl_ui->list, NULL);
    return 0u;
}

static void test_no_delegate_in_view_type(void)
{
    LnvListModelVtbl v = rl_with_keys;
    RlUi f;
    if (!rl_open(&f, RL_LIST, 6u)) return;
    v.item_view_type = rl_type_without_delegate;
    LNV_CHECK_OK(rl_set_model(&f, NULL));
    f.model.base.vtbl = &v;
    g_rl_ui = &f;
    g_rl_result = LNV_OK;
    LNV_CHECK_OK(rl_set_model(&f, &f.model.base));
    rl_step(&f, 16);
    rl_lift(&f, 1u);
    LNV_CHECK_EQ_INT(g_rl_result, LNV_ERR_PRECONDITION);
    LNV_CHECK(rl_dragging(&f));
    rl_close(&f);
}

/* A table gets another delegate while the picture is made: what the first one has made does not go to the second one. */
static uint32_t g_rl_strange;
static LnvNode g_rl_mine[64];
static uint32_t g_rl_mine_count;

static LnvResult rl_create_other(LnvUi *ui, uint32_t column_id, void *user, LnvNode *out)
{
    LnvResult r = lnv_node_create(ui, LNV_WIDGET_TEXT, out);
    LNV_UNUSED(column_id);
    LNV_UNUSED(user);
    if (r == LNV_OK && g_rl_mine_count < 64u) g_rl_mine[g_rl_mine_count++] = *out;
    return r;
}

static void rl_unbind_other(LnvUi *ui, LnvNode cell, uint32_t column_id, void *user)
{
    uint32_t i;
    LNV_UNUSED(ui);
    LNV_UNUSED(column_id);
    LNV_UNUSED(user);
    for (i = 0u; i < g_rl_mine_count; ++i) {
        if (g_rl_mine[i].id == cell.id) return;
    }
    g_rl_strange++;
}

static void rl_do_other_delegate(RlUi *f)
{
    LnvTableCellDelegate dg = lnv_table_cell_delegate_default();
    dg.create_cell = rl_create_other;
    dg.unbind_cell = rl_unbind_other;
    LNV_CHECK_OK(lnv_table_view_set_delegate(f->ui, f->list, &dg));
}

static void test_picture_of_another_delegate(void)
{
    static const uint32_t where[2] = { RL_IN_CREATE, RL_IN_BIND };
    int i;
    for (i = 0; i < 2; ++i) {
        RlUi f;
        if (!rl_open(&f, RL_TABLE, 6u)) return;
        g_rl_strange = g_rl_mine_count = 0u;
        rl_down(&f, rl_at(&f, 1u, 0.5f), 0u);
        f.hook[where[i]] = rl_do_other_delegate;
        rl_to(&f, lnv_vec2(60.0f, 50.0f));
        LNV_CHECK(rl_dragging(&f) && f.hook[where[i]] == NULL);
        rl_step(&f, 16);
        LNV_CHECK_EQ_U64(lnv_uidrag_get_(f.ui)->parts.count, 2u); /* of the second one */
        rl_up(&f, rl_at(&f, 1u, 0.5f));
        LNV_CHECK_EQ_U64(g_rl_strange, 0u);
        rl_close(&f);
    }
}

/* While a table gives cells back to its delegate, it does not take another one: the application could free what the first one still
 * uses. */
typedef struct RlOwner {
    RlUi *f;
    bool again;                  /* the next cell that comes back has the table change its delegate */
    bool freed;                  /* that has been done */
    uint32_t late;               /* cells after that */
    uint32_t cells;
    LnvResult result;
} RlOwner;

static LnvResult rl_create_owned(LnvUi *ui, uint32_t column_id, void *user, LnvNode *out)
{
    LNV_UNUSED(column_id);
    LNV_UNUSED(user);
    return lnv_node_create(ui, LNV_WIDGET_TEXT, out);
}

static void rl_unbind_owned(LnvUi *ui, LnvNode cell, uint32_t column_id, void *user)
{
    RlOwner *o = (RlOwner *)user;
    LNV_UNUSED(ui);
    LNV_UNUSED(cell);
    LNV_UNUSED(column_id);
    o->cells++;
    if (o->freed) o->late++;
    if (!o->again) return;
    o->again = false;
    o->result = lnv_table_view_set_delegate(o->f->ui, o->f->list, NULL);
    o->freed = o->result == LNV_OK;
}

static void test_no_delegate_while_cells_come_back(void)
{
    int how;
    for (how = 0; how < 3; ++how) {
        LnvTableCellDelegate dg = lnv_table_cell_delegate_default();
        RlOwner first, second;
        RlUi f;
        if (!rl_open(&f, RL_TABLE, 6u)) return;
        memset(&first, 0, sizeof(first));
        first.f = &f;
        first.result = LNV_OK;
        second = first;
        dg.create_cell = rl_create_owned;
        dg.unbind_cell = rl_unbind_owned;
        dg.user = &first;
        LNV_CHECK_OK(lnv_table_view_set_delegate(f.ui, f.list, &dg));
        rl_step(&f, 16);
        if (how == 2) rl_lift(&f, 1u);
        first.cells = 0u;
        first.again = true;
        if (how == 0) { /* another one comes */
            dg.user = &second;
            LNV_CHECK_OK(lnv_table_view_set_delegate(f.ui, f.list, &dg));
            LNV_CHECK_EQ_U64(first.cells, 12u);
            rl_step(&f, 16);
            rl_remove(&f.model, 5u, 1u);
        } else if (how == 1) { /* there are fewer rows */
            rl_remove(&f.model, 4u, 2u);
        } else { /* the picture of a row is not needed any more */
            LNV_CHECK_OK(lnv_ui_cancel_drag(f.ui));
            LNV_CHECK_EQ_U64(first.cells, 2u);
        }
        rl_step(&f, 16);
        LNV_CHECK_EQ_INT(first.result, LNV_ERR_PRECONDITION);
        LNV_CHECK(!first.again && first.late == 0u);
        LNV_CHECK(how != 0 || second.cells > 0u);
        LNV_CHECK_OK(lnv_table_view_set_delegate(f.ui, f.list, NULL)); /* afterwards it does */
        rl_close(&f);
    }
}

/* After a RESET the rows are looked for by their keys, and a row comes in front in one of these questions. */
static uint32_t rl_find_and_grow(const LnvListModel *m, uint64_t key)
{
    RlModel *q = (RlModel *)(uintptr_t)m;
    uint32_t row = rl_model_find(m, key);
    if (q->grow_at > 0u && --q->grow_at == 0u) rl_insert(q, 0u, 45u);
    return row;
}

static RlModel *g_rl_resets;
static uint32_t rl_find_and_reset(const LnvListModel *m, uint64_t key) /* the model begins anew twice, the second time while it is asked */
{
    RlModel *q = g_rl_resets;
    g_rl_resets = NULL;
    if (q != NULL) {
        rl_insert(q, 0u, 45u);
        rl_change(q, LNV_LIST_CHANGE_RESET, 0u, 0u, 0u);
    }
    return rl_model_find(m, key);
}
static void rl_reset_on_key(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    RlModel *m = (RlModel *)user;
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    g_rl_resets = m;
    rl_change(m, LNV_LIST_CHANGE_RESET, 0u, 0u, 0u);
}

static void test_rows_come_while_they_are_found(void)
{
    LnvListModelVtbl v = rl_with_keys;
    uint32_t at;
    v.index_of_key = rl_find_and_grow;
    for (at = 1u; at <= 4u; ++at) {
        RlUi f;
        const LnvDragItems *items;
        if (!rl_open(&f, RL_TABLE, 6u)) return;
        LNV_CHECK_OK(rl_set_model(&f, NULL));
        f.model.base.vtbl = &v;
        LNV_CHECK_OK(rl_set_model(&f, &f.model.base));
        rl_step(&f, 16);
        rl_lift(&f, 1u);
        f.model.grow_at = at;
        rl_reverse(&f.model);
        f.model.grow_at = 0u;
        LNV_CHECK(rl_dragging(&f));
        items = &lnv_uidrag_get_(f.ui)->own->items;
        LNV_CHECK(items->range_count == 1u && items->ranges[0].count == 1u && f.model.ids[items->ranges[0].first] == 1u);
        rl_close(&f);
        /* The same between the press and the beginning of the drag. */
        if (!rl_open(&f, RL_TABLE, 6u)) return;
        LNV_CHECK_OK(rl_set_model(&f, NULL));
        f.model.base.vtbl = &v;
        LNV_CHECK_OK(rl_set_model(&f, &f.model.base));
        rl_step(&f, 16);
        rl_down(&f, rl_at(&f, 1u, 0.5f), 0u);
        f.model.grow_at = at;
        rl_reverse(&f.model);
        f.model.grow_at = 0u;
        LNV_CHECK_EQ_U64(f.model.ids[lnv_uidrag_get_(f.ui)->pressed_row], 1u);
        rl_close(&f);
    }
    /* It is the last row, and with one more in front its number is one that the list does not have yet. */
    for (at = 1u; at <= 16u; ++at) {
        RlUi f;
        const RlKind kind = (at & 1u) != 0u ? RL_LIST : RL_TABLE;
        if (!rl_open(&f, kind, 6u)) return;
        LNV_CHECK_OK(rl_set_model(&f, NULL));
        f.model.base.vtbl = &v;
        LNV_CHECK_OK(rl_set_model(&f, &f.model.base));
        rl_step(&f, 16);
        rl_lift(&f, 5u);
        f.model.grow_at = (at + 1u) / 2u;
        rl_change(&f.model, LNV_LIST_CHANGE_RESET, 0u, 0u, 0u);
        f.model.grow_at = 0u;
        rl_step(&f, 16);
        LNV_REQUIRE(rl_dragging(&f) && !lnv_uidrag_get_(f.ui)->rows_lost);
        RL_PLACE(&f, rl_at(&f, 1u, 0.1f), "1");
        rl_up(&f, rl_at(&f, 1u, 0.1f));
        LNV_CHECK(f.drops == 1u && f.model.ids[1] == 5u);
        rl_close(&f);
    }
    /* Several rows: those that have been found before the model has grown are looked for once more, and are not there twice. */
    for (at = 1u; at <= 16u; ++at) {
        RlUi f;
        const LnvDragItems *items;
        uint32_t i;
        if (!rl_open(&f, (at & 1u) != 0u ? RL_LIST : RL_TABLE, 6u)) return;
        LNV_CHECK_OK(rl_set_model(&f, NULL));
        f.model.base.vtbl = &v;
        LNV_CHECK_OK(rl_set_model(&f, &f.model.base));
        rl_step(&f, 16);
        rl_click(&f, rl_at(&f, 1u, 0.5f), 0u);
        rl_click(&f, rl_at(&f, 3u, 0.5f), LNV_MOD_CTRL);
        rl_click(&f, rl_at(&f, 5u, 0.5f), LNV_MOD_CTRL);
        rl_lift(&f, 3u);
        f.model.grow_at = (at + 1u) / 2u;
        rl_reverse(&f.model);
        f.model.grow_at = 0u;
        rl_step(&f, 16);
        LNV_REQUIRE(rl_dragging(&f));
        items = &lnv_uidrag_get_(f.ui)->own->items;
        LNV_CHECK(items->count == 3u && items->range_count == 3u);
        for (i = 0u; i < items->range_count; ++i) LNV_CHECK_EQ_U64(f.model.ids[items->ranges[i].first], 5u - 2u * i);
        LNV_CHECK_EQ_U64(f.model.ids[lnv_uidrag_get_(f.ui)->pressed_row], 3u);
        rl_close(&f);
    }
    /* The same in the update itself, before that looks whether there are still any rows. */
    {
        RlUi f;
        if (!rl_open(&f, RL_LIST, 6u)) return;
        LNV_CHECK_OK(rl_set_model(&f, NULL));
        v.index_of_key = rl_find_and_reset;
        f.model.base.vtbl = &v;
        LNV_CHECK_OK(rl_set_model(&f, &f.model.base));
        LNV_CHECK_OK(lnv_node_on(f.ui, f.list, LNV_UI_EVENT_KEY_DOWN, 0u, rl_reset_on_key, &f.model, NULL));
        rl_step(&f, 16);
        rl_lift(&f, 5u);
        LNV_CHECK_OK(lnv_node_focus(f.ui, f.list, LNV_FOCUS_POINTER));
        rl_key(&f, (LnvKey)'q', 0u);
        LNV_CHECK(g_rl_resets == NULL && f.model.count == 7u);
        LNV_REQUIRE(rl_dragging(&f));
        LNV_CHECK_EQ_U64(lnv_uidrag_get_(f.ui)->own->items.ranges[0].first, 6u);
        rl_close(&f);
    }
}

/* The list is destroyed, and once more in what this calls: afterwards it is gone, and its delegate is not called any more. */
static void rl_destroy_current(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LNV_UNUSED(user);
    lnv_node_destroy(ui, ev->current);
}

static void test_destroyed_twice(void)
{
    static const RlKind kinds[2] = { RL_LIST, RL_TABLE };
    int i;
    {
        LnvPopupDesc pd = lnv_popup_desc_default();
        RlUi f;
        if (!rl_open(&f, RL_LIST, 6u)) return;
        LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &pd.content));
        pd.placement = LNV_POPUP_CENTER;
        LNV_CHECK_OK(lnv_ui_open_popup(f.ui, &pd));
        LNV_CHECK_OK(lnv_node_on(f.ui, pd.content, LNV_UI_EVENT_POPUP_CLOSED, 0u, rl_destroy_current, NULL, NULL));
        rl_step(&f, 16);
        lnv_node_destroy(f.ui, pd.content);
        LNV_CHECK(!lnv_node_is_valid(f.ui, pd.content));
        LNV_CHECK_EQ_U64(f.ui->deferred_destroys.count, 0u);
        rl_close(&f);
    }
    for (i = 0; i < 2; ++i) {
        RlUi f;
        if (!rl_open(&f, kinds[i], 6u)) return;
        rl_lift(&f, 1u);
        f.hook[RL_IN_UNBIND] = rl_do_destroy;
        lnv_node_destroy(f.ui, f.list);
        LNV_CHECK(!lnv_node_is_valid(f.ui, f.list));
        LNV_CHECK_EQ_U64(f.ui->deferred_destroys.count, 0u);
        rl_close(&f);
    }
}

static float rl_scrolled(const RlUi *f)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    LNV_CHECK_OK(lnv_node_get(f->ui, f->list, LNV_PROP_SCROLL_OFFSET, &v));
    return v.u.vec2.x + v.u.vec2.y;
}

/* The handler moves row `id` and says only that everything is different now. */
static void rl_move_and_reset(RlUi *f, uint32_t id)
{
    LnvListRange one = { 0u, 1u };
    while (one.first < f->model.count && f->model.ids[one.first] != id) one.first++;
    LNV_CHECK_OK(lnv_list_move_items(f->model.ids, sizeof(f->model.ids[0]), f->model.count, &one, 1u, f->place.index, NULL, NULL, NULL));
    rl_change(&f->model, LNV_LIST_CHANGE_RESET, 0u, 0u, 0u);
}
static void rl_do_reset_1(RlUi *f) { rl_move_and_reset(f, 1u); }
static void rl_do_reset_48(RlUi *f) { rl_move_and_reset(f, 48u); }

static void rl_drop_keys(RlUi *f)
{
    LNV_CHECK_OK(rl_set_model(f, NULL));
    f->model.base.vtbl = &rl_without_keys;
    LNV_CHECK_OK(rl_set_model(f, &f->model.base));
    rl_step(f, 16);
}

static void test_dropped_rows_are_seen(void)
{
    int kind;
    for (kind = 0; kind < RL_KINDS; ++kind) {
        RlUi f;
        float was;
        if (!rl_open(&f, (RlKind)kind, 60u)) return;
        rl_lift(&f, 5u);
        rl_to(&f, rl_at(&f, 0u, 0.1f));
        rl_up(&f, rl_at(&f, 0u, 0.1f));
        rl_step(&f, 16);
        LNV_CHECK(f.drops == 1u && f.place.index == 0u && f.model.ids[0] != 0u);
        LNV_CHECK(rl_is_seen(&f, 0u));
        /* An application that has said yes and does it later, or puts them elsewhere: nothing is to be shown yet. */
        rl_lift(&f, 5u);
        rl_to(&f, rl_at(&f, 7u, 0.9f));
        f.moves = false;
        f.hook[RL_IN_DROP] = rl_do_front_row;
        was = rl_scrolled(&f);
        rl_up(&f, rl_at(&f, 7u, 0.9f));
        rl_step(&f, 16);
        LNV_CHECK_EQ_U64(f.drops, 2u);
        if (kind == RL_LIST) LNV_CHECK_NEAR(rl_scrolled(&f), was + RL_ROW_H, 0.01f); /* what was in view stays there */
        rl_close(&f);
    }
    /* A list without keys has begun anew in onDrop, at its first row. */
    for (kind = 0; kind < 2; ++kind) {
        RlUi f;
        if (!rl_open(&f, kind == 0 ? RL_LIST : RL_TABLE, 60u)) return;
        rl_drop_keys(&f);
        if (kind == 0) LNV_CHECK_OK(lnv_list_view_scroll_to_index(f.ui, f.list, 45u, LNV_LIST_SCROLL_START, false));
        rl_step(&f, 16);
        if (kind == 0) {
            rl_lift(&f, 3u); /* which is row 48 */
            f.moves = false;
            f.hook[RL_IN_DROP] = rl_do_reset_48;
            rl_to(&f, rl_at(&f, 5u, 0.9f));
            rl_up(&f, rl_at(&f, 5u, 0.9f));
            rl_step(&f, 16);
            LNV_CHECK_EQ_U64(f.model.ids[50], 48u);
            LNV_CHECK(rl_is_seen(&f, 50u));
            RL_SAME(f.said, "Moved to 51 of 60");
        }
        rl_close(&f);
    }
}

/* The application puts them somewhere else than asked: it is said where that is. After a drop nothing scrolls, the user has just seen
 * the place; after a command the rows are to be seen wherever they are, and if they do not fit, the end in the direction of the move. */
static void rl_do_put_at_the_end(RlUi *f)
{
    LnvListRange r = { 0u, 1u };
    while (r.first < f->model.count && f->model.ids[r.first] != 5u) r.first++;
    rl_move_rows(&f->model, &r, 1u, f->model.count);
}

static void test_put_elsewhere(void)
{
    int kind;
    for (kind = 0; kind < 2; ++kind) {
        RlUi f;
        float was;
        uint32_t i;
        if (!rl_open(&f, kind == 0 ? RL_LIST : RL_TABLE, 60u)) return;
        f.moves = false;
        rl_lift(&f, 5u);
        rl_to(&f, rl_at(&f, 3u, 0.1f));
        f.hook[RL_IN_DROP] = rl_do_put_at_the_end;
        was = rl_scrolled(&f);
        rl_up(&f, rl_at(&f, 3u, 0.1f));
        rl_step(&f, 16);
        RL_SAME(f.said, "Moved to 60 of 60");
        LNV_CHECK_NEAR(rl_scrolled(&f), was, 0.01f);
        rl_close(&f);
        if (!rl_open(&f, kind == 0 ? RL_LIST : RL_TABLE, 60u)) return;
        f.moves = false;
        rl_select(&f, 5u, 5u);
        f.hook[RL_IN_DROP] = rl_do_put_at_the_end;
        LNV_CHECK_OK(lnv_ui_move_selected(f.ui, f.list, 1));
        rl_step(&f, 16);
        RL_SAME(f.said, "Moved to 60 of 60");
        LNV_CHECK(rl_is_seen(&f, 59u));
        rl_close(&f);
        if (!rl_open(&f, kind == 0 ? RL_LIST : RL_TABLE, 60u)) return;
        rl_select(&f, 1u, 1u);
        for (i = 1u; i < 30u; ++i) rl_key(&f, LNV_KEY_DOWN, LNV_MOD_SHIFT);
        LNV_CHECK_OK(lnv_ui_move_selected(f.ui, f.list, 1));
        rl_step(&f, 16);
        RL_SAME(f.said, "Moved to 3 of 60");
        LNV_CHECK(rl_is_seen(&f, 31u) && !rl_is_seen(&f, 2u));
        LNV_CHECK_OK(lnv_ui_move_selected(f.ui, f.list, -1));
        rl_step(&f, 16);
        LNV_CHECK(rl_is_seen(&f, 1u) && !rl_is_seen(&f, 30u));
        rl_close(&f);
    }
}

/* The numbers of a drop are those that it has at the end: for the handler, for what is said, and for what is shown. */
static void test_said_where_they_went(void)
{
    RlUi f;
    if (!rl_open(&f, RL_LIST, 6u)) return;
    rl_drop_keys(&f);
    rl_lift(&f, 1u);
    rl_to(&f, rl_at(&f, 2u, 0.8f));
    f.moves = false;
    f.hook[RL_IN_DROP] = rl_do_reset_1;
    f.said[0] = '\0';
    rl_fall_behind(&f, 5u, rl_do_insert_first);
    rl_up(&f, rl_at(&f, 2u, 0.8f));
    rl_step(&f, 16);
    RL_ORDER(&f, "40 0 2 1 3 4 5");
    RL_SAME(f.said, "Moved to 4 of 7");
    rl_close(&f);
}

/* onDragPrepare and onDragOver have the numbers of the model as well, which handlers use for looking into their arrays. The place is
 * the one that the user has seen, and goes along with its row; in the next frame there is another row below the pointer. */
static void rl_do_update_last(RlUi *f) { rl_change(&f->model, LNV_LIST_CHANGE_UPDATE, 5u, 1u, 0u); }

static void rl_do_insert_twice(RlUi *f)
{
    rl_do_insert_first(f);
    rl_fall_behind(f, 5u, rl_do_insert_first);
}

static void test_numbers_of_the_model(void)
{
    RlUi f;
    LnvNode node;
    if (!rl_open(&f, RL_LIST, 6u)) return;
    rl_down(&f, rl_at(&f, 1u, 0.5f), 0u);
    f.len = 0u;
    rl_fall_behind(&f, 5u, rl_do_insert_first);
    rl_to(&f, lnv_vec2(45.0f, 30.0f));
    RL_EXPECT(&f, "prepare(2) over(2 new move '' 2)");
    rl_to(&f, rl_at(&f, 3u, 0.9f));
    RL_EXPECT(&f, "over(4 move '' 2)");
    rl_fall_behind(&f, 5u, rl_do_insert_first);
    rl_to(&f, rl_at(&f, 4u, 0.9f));
    RL_EXPECT(&f, "over(6 move '' 3)");
    rl_up(&f, rl_at(&f, 4u, 0.9f));
    RL_EXPECT(&f, "over(5 move '' 3) drop(5 move '' 3) finish(move 4)");
    RL_ORDER(&f, "40 40 0 2 1 3 4 5");
    rl_close(&f);
    /* While the list takes that in, the model changes again. */
    if (!rl_open(&f, RL_LIST, 6u)) return;
    rl_lift(&f, 1u);
    rl_fall_behind(&f, 5u, rl_do_insert_twice);
    rl_to(&f, rl_at(&f, 3u, 0.9f));
    LNV_CHECK_EQ_U64(f.place.index, 6u);
    LNV_CHECK_EQ_U64(lnv_uidrag_get_(f.ui)->own->items.ranges[0].first, 3u);
    rl_close(&f);
    /* A reader says that a row goes down: it is that row, whatever number it has by now. */
    if (!rl_open(&f, RL_LIST, 6u)) return;
    node = lnv_ui_hit_test(f.ui, rl_at(&f, 1u, 0.5f));
    rl_fall_behind(&f, 5u, rl_do_insert_first);
    rl_step(&f, 16);
    LNV_CHECK(rl_is_behind(&f));
    LNV_CHECK_OK(lnv_ui_semantic_action_ex(f.ui, lnv_semantic_id_node(node), LNV_SEM_ACTION_MOVE_FORWARD, NULL));
    RL_ORDER(&f, "40 0 2 1 3 4 5");
    rl_fall_behind(&f, 6u, rl_do_insert_first);
    rl_step(&f, 16);
    LNV_CHECK(rl_is_behind(&f));
    LNV_CHECK_OK(lnv_ui_semantic_action_ex(f.ui, lnv_semantic_id_node(node), LNV_SEM_ACTION_MOVE_BACKWARD, NULL));
    RL_ORDER(&f, "40 40 0 1 2 3 4 5");
    rl_close(&f);
    /* A change that leaves the numbers as they are is waiting: the place has its key all the same. */
    if (!rl_open(&f, RL_LIST, 6u)) return;
    rl_lift(&f, 1u);
    rl_fall_behind(&f, 5u, rl_do_update_last);
    rl_to(&f, rl_at(&f, 3u, 0.9f));
    LNV_CHECK_EQ_U64(f.place.index, 4u);
    LNV_CHECK_EQ_U64(f.place.key, 1004u);
    rl_close(&f);
}

/* What is destroyed in a delegate goes a bit later, and that calls the application as well: not between looking up the numbers and the
 * handler that gets them. */
static LnvNode g_rl_there;
static void rl_do_destroy_there(RlUi *f) { lnv_node_destroy(f->ui, g_rl_there); }
static void rl_do_insert_and_destroy_there(RlUi *f)
{
    rl_do_insert_first(f);
    rl_fall_behind(f, 5u, rl_do_destroy_there); /* when the list takes that in */
}
static void rl_unsubscribe_and_insert(LnvListModel *m, uint64_t token)
{
    rl_model_unsubscribe(m, token);
    rl_do_insert_first(((RlModel *)m)->act_on);
}

static void test_a_list_goes_in_between(void)
{
    LnvUiDragHost host = lnv_ui_drag_host_default();
    LnvDragOutEventData end;
    RlHost h;
    int when;
    memset(&h, 0, sizeof(h));
    host.user = &h;
    host.start = rl_host_start;
    for (when = 0; when < 5; ++when) { /* 4: without keys the place looks as before, and nobody is asked once more before the drop */
        LnvListModelVtbl v = rl_with_keys;
        RlUi f;
        bool opened;
        g_rl_host = when == 3 ? &host : NULL;
        opened = rl_open(&f, RL_LIST, 6u);
        g_rl_host = NULL;
        if (!opened) return;
        if (when == 4) rl_drop_keys(&f);
        v.unsubscribe = rl_unsubscribe_and_insert;
        f.other.base.vtbl = &v;
        f.other.act_on = &f;
        g_rl_there = rl_child(&f, LNV_WIDGET_LIST_VIEW, lnv_rect(210.0f, 100.0f, 80.0f, 180.0f));
        LNV_CHECK_OK(lnv_list_view_set_model(f.ui, g_rl_there, &f.other.base));
        rl_step(&f, 16);
        if (when == 3) {
            g_rl_desc = lnv_ui_drag_desc_default();
            g_rl_desc.text = "row";
            f.hook[RL_IN_PREPARE] = rl_start_with_desc;
        }
        if (when == 0) rl_down(&f, rl_at(&f, 1u, 0.5f), 0u);
        else rl_lift(&f, 1u);
        if (when == 2 || when == 4) rl_to(&f, rl_at(&f, 3u, 0.9f));
        if (when == 3) {
            rl_to(&f, lnv_vec2(-50.0f, -50.0f));
            rl_step(&f, 16);
            LNV_REQUIRE(h.started == 1u);
        }
        f.len = 0u;
        rl_fall_behind(&f, 5u, rl_do_insert_and_destroy_there);
        if (when == 0) {
            rl_to(&f, lnv_vec2(45.0f, 30.0f));
            RL_EXPECT(&f, "prepare(3) over(2 new move '' 3)");
        } else if (when == 1) {
            rl_to(&f, rl_at(&f, 3u, 0.9f));
            RL_EXPECT(&f, "over(6 move '' 3)");
        } else if (when == 2 || when == 4) {
            rl_up(&f, rl_at(&f, 3u, 0.9f));
            RL_EXPECT(&f, when == 2 ? "over(6 move '' 3) drop(6 move '' 3) finish(move 5)" : "drop(6 move '' 3) finish(move 5)");
            RL_ORDER(&f, "40 40 0 2 3 1 4 5");
        } else {
            rl_step(&f, 16);
            LNV_CHECK(rl_is_behind(&f));
            memset(&end, 0, sizeof(end));
            end.drag_id = 1u;
            end.accepted = true;
            end.action = LNV_DRAG_ACTION_COPY;
            LNV_CHECK_OK(lnv_ui_drag_out_finished(f.ui, &end));
            RL_EXPECT(&f, "finish(copy 3)");
            h.offer.release(h.offer.user);
        }
        LNV_CHECK(!lnv_node_is_valid(f.ui, g_rl_there) && f.model.count == 8u);
        rl_close(&f);
    }
}

/* While a list takes in what has changed, and when that lets something else go, the application ends the drag, destroys the list or
 * the row that is pressed, or begins another drag: whoever has asked for the numbers does not go on with the old one. */
enum { RL_END_CANCEL = 0, RL_END_LIST, RL_END_ROW, RL_END_START, RL_ENDS };
static int g_rl_end;
static LnvNode g_rl_pressed; /* the node of the row */
static LnvResult g_rl_end_result;
static void rl_do_end(RlUi *f)
{
    LnvUiDragDesc desc = lnv_ui_drag_desc_default();
    f->len = 0u; /* what comes from here on */
    desc.text = "other";
    switch (g_rl_end) {
    case RL_END_CANCEL: LNV_CHECK_OK(lnv_ui_cancel_drag(f->ui)); break;
    case RL_END_LIST: lnv_node_destroy(f->ui, f->list); break;
    case RL_END_ROW: lnv_node_destroy(f->ui, g_rl_pressed); break;
    default:
        LNV_CHECK_OK(lnv_ui_cancel_drag(f->ui));
        g_rl_end_result = lnv_ui_start_drag(f->ui, f->slot, &desc);
        break;
    }
}
static void rl_unsubscribe_and_end(LnvListModel *m, uint64_t token)
{
    rl_model_unsubscribe(m, token);
    rl_do_end(((RlModel *)m)->act_on);
}
static void rl_do_insert_and_end(RlUi *f)
{
    rl_do_insert_first(f);
    rl_fall_behind(f, 5u, rl_do_end); /* when the list takes that in */
}

static void test_ended_while_rows_are_taken_in(void)
{
    static const char *const over = "leave() finish(none cancelled 2)", *const closed = "finish(none cancelled 2)";
    static const char *const names[] = { "prepare", "over", "drop", "finish", "start", "drop without keys", "command" };
    LnvUiDragHost host = lnv_ui_drag_host_default();
    LnvDragOutEventData end;
    int when, late;
    host.start = rl_host_start;
    memset(&end, 0, sizeof(end));
    end.drag_id = 1u;
    for (when = 0; when < 7; ++when) {
        for (late = 0; late < 2; ++late) {
            for (g_rl_end = 0; g_rl_end < RL_ENDS; ++g_rl_end) {
                LnvListModelVtbl v = rl_with_keys;
                LnvUiDragDesc desc = lnv_ui_drag_desc_default();
                RlHost h;
                RlUi f;
                bool opened;
                LnvResult r = LNV_OK, want_r = LNV_OK;
                const char *want;
                memset(&h, 0, sizeof(h));
                host.user = &h;
                g_rl_host = when == 3 ? &host : NULL;
                opened = rl_open(&f, RL_LIST, 6u);
                g_rl_host = NULL;
                if (!opened) return;
                if (when == 5) rl_drop_keys(&f);
                v.unsubscribe = rl_unsubscribe_and_end;
                f.other.base.vtbl = &v;
                f.other.act_on = &f;
                g_rl_there = rl_child(&f, LNV_WIDGET_LIST_VIEW, lnv_rect(210.0f, 100.0f, 80.0f, 180.0f));
                LNV_CHECK_OK(lnv_list_view_set_model(f.ui, g_rl_there, &f.other.base));
                rl_step(&f, 16);
                g_rl_desc = lnv_ui_drag_desc_default();
                g_rl_desc.text = "row";
                g_rl_pressed = lnv_ui_hit_test(f.ui, rl_at(&f, 1u, 0.5f));
                if (when == 3) f.hook[RL_IN_PREPARE] = rl_start_with_desc;
                if (when == 6) rl_select(&f, 1u, 1u);
                else if (when == 0 || when == 4) rl_down(&f, rl_at(&f, 1u, 0.5f), 0u);
                else rl_lift(&f, 1u);
                if (when == 2 || when == 5) rl_to(&f, rl_at(&f, 3u, 0.9f));
                if (when == 3) rl_to(&f, lnv_vec2(-50.0f, -50.0f));
                if (when == 3) rl_step(&f, 16);
                g_rl_end_result = LNV_ERR_NOT_FOUND;
                rl_fall_behind(&f, 5u, late != 0 ? rl_do_insert_and_destroy_there : rl_do_insert_and_end);
                if (when == 0) rl_to(&f, lnv_vec2(45.0f, 30.0f));
                if (when == 1) rl_to(&f, rl_at(&f, 3u, 0.9f));
                if (when == 2 || when == 5) rl_up(&f, rl_at(&f, 3u, 0.9f));
                if (when == 3 || when == 4 || when == 6) rl_step(&f, 16);
                if (when == 3) r = lnv_ui_drag_out_finished(f.ui, &end);
                if (when == 4) r = lnv_ui_start_drag(f.ui, f.list, &desc);
                if (when == 6) r = lnv_ui_move_selected(f.ui, f.list, 1);
                switch (when) {
                case 0: want = g_rl_end == RL_END_CANCEL ? "prepare(2) over(2 new move '' 2)" : ""; break; /* there was nothing to end */
                case 1: want = g_rl_end == RL_END_ROW ? "over(5 move '' 2)" : over; break;
                case 2: want = g_rl_end == RL_END_ROW ? "over(5 move '' 2) drop(5 move '' 2) finish(move 4)" : over; break;
                case 3:
                    want = closed;
                    if (late == 0 && g_rl_end != RL_END_ROW) want_r = LNV_ERR_NOT_FOUND; /* else it is this end that it hears of */
                    break;
                case 5: want = g_rl_end == RL_END_LIST ? "finish(none 2)" : "drop(5 move '' 2) finish(move 4)"; break; /* it is dropped already */
                case 6: /* late: it is through when that goes */
                    want = late != 0 || g_rl_end == RL_END_LIST ? "" : "over(4 new move '' 2) drop(4 move '' 2)";
                    if (late == 0 && g_rl_end == RL_END_LIST) want_r = LNV_ERR_STALE_HANDLE;
                    break;
                default: /* late: it has begun when that goes */
                    want = late != 0 && g_rl_end != RL_END_ROW ? closed : "";
                    if (late == 0 && g_rl_end == RL_END_LIST) want_r = LNV_ERR_STALE_HANDLE;
                    if (late == 0 && g_rl_end == RL_END_ROW) want_r = LNV_ERR_PRECONDITION;
                    if (late == 0 && g_rl_end == RL_END_START) want_r = LNV_ERR_BUSY;
                    break;
                }
                f.log[f.len] = '\0';
                if (strcmp(f.log, want) != 0 || r != want_r) {
                    lnv_test_failf(__FILE__, __LINE__, "%s, end %d%s: %d, heard:\n    %s\n  wanted: %d\n    %s", names[when], g_rl_end,
                                   late != 0 ? " late" : "", (int)r, f.log, (int)want_r, want);
                }
                if (rl_dragging(&f)) { /* the one that has begun in there, or the first one if nothing has ended it */
                    LNV_CHECK(g_rl_end == RL_END_ROW || g_rl_end_result == LNV_OK || (g_rl_end == RL_END_CANCEL && (when == 0 || when == 4)));
                    LNV_CHECK_EQ_U64(lnv_uidrag_get_(f.ui)->own->source.id, g_rl_end_result == LNV_OK ? f.slot.id : f.list.id);
                } else {
                    LNV_CHECK(g_rl_end_result != LNV_OK);
                }
                if (h.started > 0u) h.offer.release(h.offer.user);
                rl_close(&f);
            }
        }
    }
}

/* The same in the hit test: the list is not behind when its place is looked up, and begins anew without keys before anybody hears of it.
 * Then nobody knows the place or the rows. */
static void rl_unsubscribe_and_reset(LnvListModel *m, uint64_t token)
{
    rl_model_unsubscribe(m, token);
    rl_change(&((RlModel *)m)->act_on->model, LNV_LIST_CHANGE_RESET, 0u, 0u, 0u);
}

static RlUi *g_rl_of_hit;
static bool rl_hit_and_destroy(const LnvWidgetSelf *self, LnvVec2 p)
{
    RlUi *f = g_rl_of_hit;
    LNV_UNUSED(self);
    LNV_UNUSED(p);
    g_rl_of_hit = NULL;
    if (f != NULL) rl_do_destroy_there(f);
    return false; /* the list below is there as well */
}

static void test_a_list_goes_in_the_hit_test(void)
{
    LnvListModelVtbl v = rl_with_keys;
    LnvWidgetClassDesc desc;
    LnvWidgetCallbacks cb;
    LnvWidgetClassId id = 0u;
    RlUi f;
    if (!rl_open(&f, RL_LIST, 6u)) return;
    rl_drop_keys(&f);
    memset(&cb, 0, sizeof(cb));
    cb.size = (uint32_t)sizeof(cb);
    cb.hit_test = rl_hit_and_destroy;
    memset(&desc, 0, sizeof(desc));
    desc.size = (uint32_t)sizeof(desc);
    desc.name = "RlHit";
    desc.callbacks = &cb;
    LNV_CHECK_OK(lnv_ui_register_widget(f.ui, &desc, &id));
    v.unsubscribe = rl_unsubscribe_and_reset;
    f.other.base.vtbl = &v;
    f.other.act_on = &f;
    g_rl_there = rl_child(&f, LNV_WIDGET_LIST_VIEW, lnv_rect(210.0f, 100.0f, 80.0f, 180.0f));
    LNV_CHECK_OK(lnv_list_view_set_model(f.ui, g_rl_there, &f.other.base));
    rl_step(&f, 16);
    rl_lift(&f, 1u);
    (void)rl_child(&f, id, lnv_rect(0.0f, 0.0f, 200.0f, 200.0f));
    rl_step(&f, 16);
    f.len = 0u;
    rl_to(&f, rl_at(&f, 3u, 0.8f));
    f.len = 0u;
    g_rl_of_hit = &f;
    rl_to(&f, rl_at(&f, 3u, 0.9f));
    LNV_CHECK(g_rl_of_hit == NULL && !lnv_node_is_valid(f.ui, g_rl_there));
    RL_EXPECT(&f, "");
    rl_step(&f, 16);
    RL_EXPECT(&f, "leave() finish(none cancelled )");
    LNV_CHECK(!rl_dragging(&f));
    rl_close(&f);
}

/* The model changes whenever a row is filled, and each change has all of them filled again: the list never has its numbers. Then
 * nothing is moved, rather than another row. */
static bool g_rl_restless;
static uint32_t g_rl_outside;                /* questions for rows that the model does not have */
static void rl_never_rests(RlUi *f)
{
    const LnvListRange first = { 0u, 1u };
    if (!g_rl_restless) return;
    f->hook[RL_IN_BIND] = rl_never_rests;
    rl_move_rows(&f->model, &first, 1u, f->model.count);
    rl_change(&f->model, LNV_LIST_CHANGE_UPDATE, 0u, f->model.count, 0u);
}

static void test_never_up_to_date(void)
{
    int how;
    for (how = 0; how < 5; ++how) {
        RlUi f;
        uint32_t i, there = 0u;
        LnvNode node;
        if (!rl_open(&f, RL_LIST, 6u)) return;
        rl_select(&f, 1u, 1u);
        rl_step(&f, 16);
        node = lnv_ui_hit_test(f.ui, rl_at(&f, 1u, 0.5f));
        if (how == 0) {
            rl_lift(&f, 1u);
            rl_to(&f, rl_at(&f, 2u, 0.8f));
        }
        if (how >= 3) rl_down(&f, rl_at(&f, 1u, 0.5f), 0u);
        f.len = 0u;
        g_rl_restless = true;
        rl_fall_behind(&f, 5u, rl_never_rests);
        if (how == 0) {
            rl_up(&f, rl_at(&f, 2u, 0.8f));
            RL_EXPECT(&f, "leave() finish(none )");
        } else if (how == 3) { /* nobody knows which row it is */
            rl_to(&f, lnv_vec2(45.0f, 30.0f));
            RL_EXPECT(&f, "prepare()");
            LNV_CHECK(!rl_dragging(&f));
        } else {
            rl_step(&f, 16);
            LNV_CHECK(rl_is_behind(&f));
            if (how == 1) {
                LNV_CHECK_EQ_INT(lnv_ui_move_selected(f.ui, f.list, 1), LNV_ERR_BUSY);
            } else if (how == 4) {
                LnvUiDragDesc desc = lnv_ui_drag_desc_default();
                LNV_CHECK_EQ_INT(lnv_ui_start_drag(f.ui, f.list, &desc), LNV_ERR_BUSY);
                rl_up(&f, rl_at(&f, 1u, 0.5f));
            } else LNV_CHECK_EQ_INT(lnv_ui_semantic_action_ex(f.ui, lnv_semantic_id_node(node), LNV_SEM_ACTION_MOVE_FORWARD, NULL), LNV_ERR_BUSY);
            RL_EXPECT(&f, "");
        }
        g_rl_restless = false;
        LNV_CHECK_EQ_U64(f.drops, 0u);
        for (i = 0u; i < 6u; ++i) there |= 1u << f.model.ids[i];
        LNV_CHECK_EQ_U64(there, 63u);
        for (i = 0u; i < 6u; ++i) rl_step(&f, 16);
        LNV_CHECK_OK(lnv_ui_move_selected(f.ui, f.list, 1)); /* as soon as it rests */
        rl_close(&f);
    }
}

/* In one of its functions the model has changed, and the list has not: commands and drags have to wait, instead of asking for
 * rows that are not there any more. */
static RlHook g_rl_count_act;
static LnvResult g_rl_result_2;
static uint32_t rl_count_and_act(const LnvListModel *m)
{
    RlHook act = g_rl_count_act;
    g_rl_count_act = NULL;
    if (act != NULL) act(((const RlModel *)m)->act_on);
    return ((const RlModel *)m)->count;
}
static uint64_t rl_key_inside(const LnvListModel *m, uint32_t index)
{
    if (index >= ((const RlModel *)m)->count) g_rl_outside++;
    return index < ((const RlModel *)m)->count ? 1000u + ((const RlModel *)m)->ids[index] : 0u;
}
static void rl_do_command(RlUi *f) { g_rl_result = lnv_ui_move_selected(f->ui, f->list, -1); }
static void rl_do_command_and_start(RlUi *f)
{
    LnvUiDragDesc desc = lnv_ui_drag_desc_default();
    desc.text = "x";
    g_rl_result_2 = lnv_ui_start_drag(f->ui, f->list, &desc);
    rl_do_command(f);
}

static void rl_do_insert_and_command(RlUi *f)
{
    rl_do_insert_first(f);
    rl_do_command_and_start(f);
}
static void rl_do_remove_and_command(RlUi *f)
{
    rl_remove(&f->model, 0u, 2u);
    rl_do_command_and_start(f);
}

static void test_commands_inside_the_model(void)
{
    int kind;
    /* 2, 3: another list with the same model asks, and this one has not heard anything yet. 4, 5: as many rows as before. */
    for (kind = 0; kind < 6; ++kind) {
        LnvListModelVtbl v = rl_with_keys;
        RlUi f;
        if (!rl_open(&f, kind % 2 == 0 ? RL_LIST : RL_TABLE, 6u)) return;
        v.count = rl_count_and_act;
        v.item_key = rl_key_inside;
        LNV_CHECK_OK(rl_set_model(&f, NULL));
        f.model.base.vtbl = &v;
        f.model.act_on = &f;
        if (kind == 2 || kind == 3) {
            LnvNode first = rl_child(&f, LNV_WIDGET_LIST_VIEW, lnv_rect(210.0f, 100.0f, 80.0f, 180.0f));
            LNV_CHECK_OK(lnv_list_view_set_model(f.ui, first, &f.model.base));
        }
        LNV_CHECK_OK(rl_set_model(&f, &f.model.base));
        rl_step(&f, 16);
        rl_select(&f, 5u, 5u);
        rl_down(&f, rl_at(&f, 5u, 0.5f), 0u);
        g_rl_outside = 0u;
        g_rl_result = g_rl_result_2 = LNV_ERR_NOT_FOUND;
        if (kind < 4) f.model.count = 2u; /* and the list hears of it with a RESET: that asks for the count */
        g_rl_count_act = rl_do_command_and_start;
        rl_change(&f.model, LNV_LIST_CHANGE_RESET, 0u, 0u, 0u);
        LNV_CHECK_EQ_INT(g_rl_result, LNV_ERR_BUSY);
        LNV_CHECK_EQ_INT(g_rl_result_2, LNV_ERR_BUSY);
        LNV_CHECK_EQ_U64(g_rl_outside, 0u);
        LNV_CHECK_EQ_U64(f.overs + f.drops, 0u);
        rl_up(&f, rl_at(&f, 5u, 0.5f));
        rl_close(&f);
    }    /* The list is filling a row when it hears of the change, and takes that in when it is through: not again in there. */
    for (kind = 0; kind < 2; ++kind) {
        RlUi f;
        if (!rl_open(&f, RL_LIST, 6u)) return;
        rl_select(&f, 5u, 5u);
        rl_down(&f, rl_at(&f, 5u, 0.5f), 0u);
        g_rl_result = g_rl_result_2 = LNV_ERR_NOT_FOUND;
        rl_fall_behind(&f, 5u, kind == 0 ? rl_do_insert_and_command : rl_do_remove_and_command);
        rl_step(&f, 16);
        LNV_CHECK_EQ_INT(g_rl_result, LNV_ERR_BUSY);
        LNV_CHECK_EQ_INT(g_rl_result_2, LNV_ERR_BUSY);
        LNV_CHECK_EQ_U64(f.overs + f.drops, 0u);
        rl_up(&f, rl_at(&f, 5u, 0.5f));
        rl_step(&f, 16);
        RL_ORDER(&f, kind == 0 ? "40 0 1 2 3 4 5" : "2 3 4 5");
        rl_close(&f);
    }
}

/* Rows of another UI are dropped here, and there the list does not have the numbers of its model. Its onDragFinish tells the
 * application which ones to delete. */
static void test_rows_from_another_ui(void)
{
    static const char *const types[] = { "text/plain" };
    LnvUiDragHost host = lnv_ui_drag_host_default();
    LnvDropInput in = lnv_drop_input_default();
    LnvDragOutEventData end;
    LnvDropReply reply;
    RlHost h;
    RlUi a, b;
    bool opened;
    memset(&h, 0, sizeof(h));
    host.user = &h;
    host.start = rl_host_start;
    g_rl_host = &host;
    opened = rl_open(&a, RL_LIST, 6u);
    g_rl_host = NULL;
    if (!opened) return;
    if (!rl_open(&b, RL_LIST, 3u)) {
        rl_close(&a);
        return;
    }
    b.from = a.ui;
    g_rl_desc = lnv_ui_drag_desc_default();
    g_rl_desc.text = "row";
    a.hook[RL_IN_PREPARE] = rl_start_with_desc;
    rl_lift(&a, 1u);
    rl_to(&a, lnv_vec2(-50.0f, -50.0f));
    rl_step(&a, 16);
    LNV_REQUIRE(h.started == 1u && h.session != NULL);
    in.phase = LNV_DROP_PHASE_OVER;
    in.position = lnv_vec2(340.0f, 40.0f);
    in.allowed = LNV_DRAG_ACTION_MOVE;
    in.types = types;
    in.type_count = 1u;
    in.session = h.session;
    b.len = 0u;
    LNV_CHECK_OK(lnv_ui_drop_input(b.ui, LNV_VIEWPORT_MAIN, &in, &reply));
    RL_EXPECT(&b, "over(slot all new move 'text/plain' 1)");
    rl_fall_behind(&a, 5u, rl_do_insert_first);
    rl_step(&a, 16);
    LNV_CHECK(rl_is_behind(&a));
    in.position.x += 1.0f;
    LNV_CHECK_OK(lnv_ui_drop_input(b.ui, LNV_VIEWPORT_MAIN, &in, &reply));
    RL_EXPECT(&b, "over(slot all move 'text/plain' 2)");
    rl_fall_behind(&a, 6u, rl_do_insert_first);
    rl_step(&a, 16);
    LNV_CHECK(rl_is_behind(&a));
    in.phase = LNV_DROP_PHASE_DROP;
    LNV_CHECK_OK(lnv_ui_drop_input(b.ui, LNV_VIEWPORT_MAIN, &in, &reply));
    LNV_CHECK_EQ_INT(reply.action, LNV_DRAG_ACTION_MOVE);
    RL_EXPECT(&b, "drop(slot all move 'text/plain' 3)");
    rl_fall_behind(&a, 7u, rl_do_insert_first);
    rl_step(&a, 16);
    LNV_CHECK(rl_is_behind(&a));
    a.len = 0u;
    memset(&end, 0, sizeof(end));
    end.drag_id = 1u;
    end.accepted = true;
    end.action = LNV_DRAG_ACTION_MOVE;
    LNV_CHECK_OK(lnv_ui_drag_out_finished(a.ui, &end));
    RL_EXPECT(&a, "finish(move remove 4)");
    LNV_CHECK_EQ_U64(a.model.ids[4], 1u);
    if (h.offer.release != NULL) h.offer.release(h.offer.user);
    rl_close(&b);
    rl_close(&a);
}

/* A handler of a drag that is just leaving, or about to be dropped, gives a command: that is one too many. */
static void rl_say_no(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LNV_UNUSED(user);
    if (((const LnvDragOverEventArgs *)ev->args)->external) LNV_CHECK_OK(lnv_ui_drop_accept(ui, LNV_DRAG_ACTION_NONE, NULL));
}

static void test_commands_while_another_drag_leaves(void)
{
    static const char *const types[] = { "text/plain" };
    int drop;
    for (drop = 0; drop < 2; ++drop) {
        LnvDropInput in = lnv_drop_input_default();
        LnvDropReply reply;
        RlUi f;
        if (!rl_open(&f, RL_LIST, 6u)) return;
        rl_select(&f, 1u, 1u);
        rl_listen(&f, f.board);
        LNV_CHECK_OK(lnv_node_set_string(f.ui, f.board, LNV_PROP_DROP_TYPES, "text/plain"));
        LNV_CHECK_OK(lnv_node_set_string(f.ui, f.list, LNV_PROP_DROP_TYPES, "text/plain"));
        LNV_CHECK_OK(lnv_node_on(f.ui, f.list, LNV_UI_EVENT_DRAG_OVER, 0u, rl_say_no, &f, NULL));
        in.phase = LNV_DROP_PHASE_OVER;
        in.position = rl_at(&f, 4u, 0.8f);
        in.allowed = LNV_DRAG_ACTION_COPY;
        in.types = types;
        in.type_count = 1u;
        f.len = 0u;
        LNV_CHECK_OK(lnv_ui_drop_input(f.ui, LNV_VIEWPORT_MAIN, &in, &reply));
        RL_EXPECT(&f, "over(5 new copy 'text/plain' ) over(board all new copy 'text/plain' )");
        f.hook[RL_IN_LEAVE] = rl_do_command;
        g_rl_result = LNV_OK;
        in.phase = drop ? LNV_DROP_PHASE_DROP : LNV_DROP_PHASE_LEAVE;
        in.type = types[0];
        in.data = (const uint8_t *)"x";
        in.data_size = 1u;
        LNV_CHECK_OK(lnv_ui_drop_input(f.ui, LNV_VIEWPORT_MAIN, &in, &reply));
        LNV_CHECK_EQ_INT(g_rl_result, LNV_ERR_BUSY);
        RL_EXPECT(&f, drop ? "leave() drop(board all copy 'text/plain' )" : "leave() leave(board )");
        LNV_CHECK_OK(lnv_ui_move_selected(f.ui, f.list, -1)); /* and now it can be done */
        RL_ORDER(&f, "1 0 2 3 4 5");
        rl_close(&f);
    }
}

/* Between letting go and onDrop the list stops being one whose rows can be moved. */
static void test_no_reorder_at_the_last_moment(void)
{
    int kind;
    for (kind = 0; kind < 2; ++kind) {
        RlUi f;
        LnvNode inside;
        LnvVec2 at;
        if (!rl_open(&f, kind == 0 ? RL_LIST : RL_TABLE, 6u)) return;
        at = rl_at(&f, 3u, 0.8f);
        inside = lnv_ui_hit_test(f.ui, at);
        LNV_REQUIRE(inside.id != f.list.id);
        LNV_CHECK_OK(lnv_node_set_string(f.ui, inside, LNV_PROP_DROP_TYPES, "text/plain"));
        LNV_CHECK_OK(lnv_node_on(f.ui, inside, LNV_UI_EVENT_DRAG_OVER, 0u, rl_refuse, &f, NULL));
        LNV_CHECK_OK(lnv_node_on(f.ui, inside, LNV_UI_EVENT_DRAG_LEAVE, 0u, rl_refuse, &f, NULL));
        g_rl_desc = lnv_ui_drag_desc_default();
        g_rl_desc.text = "row";
        f.hook[RL_IN_PREPARE] = rl_start_with_desc;
        rl_lift(&f, 1u);
        rl_to(&f, at);
        f.len = 0u;
        f.hook[RL_IN_LEAVE] = rl_bad_off;
        rl_up(&f, at);
        RL_EXPECT(&f, "leave() finish(none 1)");
        RL_ORDER(&f, "0 1 2 3 4 5");
        rl_close(&f);
    }
}

/* Pressing one of several selected rows is no selection: after a drag that has been cancelled, Shift goes from the same row as
 * before it. */
static void test_shift_after_a_cancelled_drag(void)
{
    int kind;
    for (kind = 0; kind < 2; ++kind) {
        RlUi f;
        if (!rl_open(&f, kind == 0 ? RL_LIST : RL_TABLE, 8u)) return;
        rl_select(&f, 1u, 5u);
        rl_lift(&f, 3u);
        rl_key(&f, LNV_KEY_ESCAPE, 0u);
        rl_up(&f, rl_at(&f, 3u, 0.5f));
        RL_SELECTED(&f, "1-5");
        rl_click(&f, rl_at(&f, 7u, 0.5f), LNV_MOD_SHIFT);
        RL_SELECTED(&f, "1-7");
        /* Let go without a drag it is one: from there. */
        rl_click(&f, rl_at(&f, 3u, 0.5f), 0u);
        rl_click(&f, rl_at(&f, 6u, 0.5f), LNV_MOD_SHIFT);
        RL_SELECTED(&f, "3-6");
        rl_close(&f);
    }
}

/* Three tiles of 60 by 20 in a line, and 10 between them: what is between two lines, or two tiles, belongs to the nearer one. */
static void test_gaps_of_a_grid(void)
{
    int kind;
    for (kind = 0; kind < 3; ++kind) {
        RlUi f;
        const bool side = kind == 1;
#define RL_XY(x, y) (side ? lnv_vec2((y), (x)) : lnv_vec2((x), (y)))
        if (!rl_open(&f, kind == 0 ? RL_GRID : kind == 1 ? RL_SIDE_GRID : RL_LIST, 7u)) return;
        LNV_CHECK_OK(lnv_node_set_float(f.ui, f.list, LNV_PROP_GAP, 10.0f));
        if (kind < 2) LNV_CHECK_OK(lnv_node_set_float(f.ui, f.list, LNV_PROP_CROSS_GAP, 10.0f));
        rl_step(&f, 16);
        rl_down(&f, RL_XY(120.0f, 40.0f), 0u); /* row 4, or 1 */
        rl_to(&f, RL_XY(135.0f, 40.0f));
        LNV_REQUIRE(rl_dragging(&f));
        if (kind < 2) {
            RL_PLACE(&f, RL_XY(63.0f, 23.0f), "1");
            RL_MARK(&f, side ? 1.0f : 66.0f, side ? 66.0f : 1.0f, side ? 20.0f : 0.0f, side ? 0.0f : 20.0f);
            RL_PLACE(&f, RL_XY(63.0f, 28.0f), "4");
            RL_MARK(&f, side ? 31.0f : 66.0f, side ? 66.0f : 31.0f, side ? 20.0f : 0.0f, side ? 0.0f : 20.0f);
            RL_PLACE(&f, RL_XY(67.0f, 28.0f), "4");
            RL_MARK(&f, side ? 31.0f : 66.0f, side ? 66.0f : 31.0f, side ? 20.0f : 0.0f, side ? 0.0f : 20.0f);
            RL_PLACE(&f, RL_XY(67.0f, 23.0f), "1");
        } else { /* the same line from both sides */
            RL_PLACE(&f, lnv_vec2(30.0f, 83.0f), "3");
            RL_MARK(&f, 1.0f, 86.0f, 200.0f, 0.0f);
            RL_PLACE(&f, lnv_vec2(30.0f, 88.0f), "3");
            RL_MARK(&f, 1.0f, 86.0f, 200.0f, 0.0f);
        }
        LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.list, LNV_PROP_DROP_PLACES, LNV_PROP_DROP_PLACES_ON));
        RL_PLACE(&f, RL_XY(20.0f, 83.0f), kind == 2 ? "on2" : "all");
        if (kind == 2) RL_PLACE(&f, RL_XY(20.0f, 88.0f), "on3");
        if (kind < 2) {
            RL_PLACE(&f, RL_XY(20.0f, 23.0f), "on0");
            RL_PLACE(&f, RL_XY(20.0f, 28.0f), "on3");
            RL_PLACE(&f, RL_XY(63.0f, 10.0f), "on0");
            RL_PLACE(&f, RL_XY(67.0f, 10.0f), "on1");
        }
        rl_close(&f);
        /* A press between them is on none. */
        if (!rl_open(&f, kind == 0 ? RL_GRID : kind == 1 ? RL_SIDE_GRID : RL_LIST, 7u)) return;
        LNV_CHECK_OK(lnv_node_set_float(f.ui, f.list, LNV_PROP_GAP, 10.0f));
        rl_step(&f, 16);
        rl_down(&f, RL_XY(20.0f, 28.0f), 0u);
        rl_to(&f, RL_XY(35.0f, 28.0f));
        LNV_CHECK(!rl_dragging(&f));
        rl_close(&f);
#undef RL_XY
    }
}

/* The content is made when it is dropped, and with that a row comes in front of the others in the list where it goes to. */
static RlModel *g_rl_grows;
static LnvResult rl_provide_and_insert(void *user, const char *type, LnvStrBuf *out)
{
    RlModel *m = g_rl_grows;
    LNV_UNUSED(user);
    LNV_UNUSED(type);
    g_rl_grows = NULL;
    if (m != NULL) rl_insert(m, 0u, 41u);
    return lnv_strbuf_append_cstr(out, "x");
}

static LnvResult rl_provide_and_remove(void *user, const char *type, LnvStrBuf *out)
{
    RlModel *m = g_rl_grows;
    LNV_UNUSED(user);
    LNV_UNUSED(type);
    g_rl_grows = NULL;
    if (m != NULL) rl_remove(m, 2u, 1u);
    return lnv_strbuf_append_cstr(out, "x");
}

static void test_content_that_changes_the_rows(void)
{
    static const char *const types[] = { "text/plain" };
    LnvDataOffer offer;
    RlUi f;
    LnvNode mine, there;
    LnvVec2 at;
    memset(&offer, 0, sizeof(offer));
    offer.size = (uint32_t)sizeof(offer);
    offer.types = types;
    offer.type_count = 1u;
    offer.provide = rl_provide_and_insert;
    if (!rl_open(&f, RL_LIST, 7u)) return;
    mine = f.list;
    there = rl_child(&f, LNV_WIDGET_LIST_VIEW, lnv_rect(210.0f, 100.0f, 80.0f, 180.0f));
    LNV_CHECK_OK(lnv_node_set_string(f.ui, there, LNV_PROP_DROP_TYPES, "text/plain"));
    LNV_CHECK_OK(lnv_node_set_float(f.ui, there, LNV_PROP_ITEM_EXTENT, RL_ROW_H));
    rl_listen(&f, there);
    f.list = there;
    rl_set_delegate(&f);
    LNV_CHECK_OK(rl_set_model(&f, &f.other.base));
    f.list = mine;
    rl_step(&f, 16);
    g_rl_desc = lnv_ui_drag_desc_default();
    g_rl_desc.offer = &offer;
    f.hook[RL_IN_PREPARE] = rl_start_with_desc;
    rl_lift(&f, 2u);
    at = lnv_vec2(250.0f, 100.0f + 2.1f * RL_ROW_H);
    rl_to(&f, at);
    LNV_CHECK_EQ_U64(f.place.index, 2u);
    g_rl_grows = &f.other;
    f.len = 0u;
    rl_up(&f, at);
    LNV_CHECK(g_rl_grows == NULL);
    RL_EXPECT(&f, "drop(board 3 move 'text/plain' 2) finish(move remove 2)");
    LNV_CHECK_EQ_U64(f.place.key, 1052u);
    LNV_CHECK_EQ_U64(f.other.ids[3], 52u);
    offer.provide = rl_provide_and_remove; /* the row that is dragged, by now the second one there */
    f.hook[RL_IN_PREPARE] = rl_start_with_desc;
    rl_step(&f, 600);
    rl_lift(&f, 2u);
    rl_to(&f, at);
    g_rl_grows = &f.model;
    f.len = 0u;
    rl_up(&f, at);
    LNV_CHECK(g_rl_grows == NULL);
    RL_EXPECT(&f, "leave(board ) finish(none )");
    LNV_CHECK(!rl_dragging(&f));
    rl_close(&f);
}

/* A row comes exactly where the others are to go: the place stays in front of the same row, at once and not only with the next
 * update; also when they are let go already. */
static void rl_do_insert_4(RlUi *f) { rl_insert(&f->model, 4u, 40u); }

static void test_row_comes_at_the_place(void)
{
    int kind, landing;
    for (kind = 0; kind < 2; ++kind) {
        for (landing = 0; landing < 2; ++landing) {
            RlUi f;
            LnvNode inside;
            LnvVec2 at;
            if (!rl_open(&f, kind == 0 ? RL_LIST : RL_TABLE, 6u)) return;
            at = rl_at(&f, 3u, 0.8f);
            inside = lnv_ui_hit_test(f.ui, at);
            LNV_CHECK_OK(lnv_node_set_string(f.ui, inside, LNV_PROP_DROP_TYPES, "text/plain"));
            LNV_CHECK_OK(lnv_node_on(f.ui, inside, LNV_UI_EVENT_DRAG_OVER, 0u, rl_refuse, &f, NULL));
            LNV_CHECK_OK(lnv_node_on(f.ui, inside, LNV_UI_EVENT_DRAG_LEAVE, 0u, rl_refuse, &f, NULL));
            g_rl_desc = lnv_ui_drag_desc_default();
            g_rl_desc.text = "row";
            f.hook[RL_IN_PREPARE] = rl_start_with_desc;
            rl_lift(&f, 1u);
            rl_to(&f, at);
            LNV_CHECK_EQ_U64(f.place.index, 4u);
            if (landing == 1) {
                f.hook[RL_IN_LEAVE] = rl_do_insert_4;
                rl_up(&f, at);
                LNV_CHECK_EQ_U64(f.place.index, 5u);
                LNV_CHECK_EQ_U64(f.place.key, 1004u);
                RL_ORDER(&f, "0 2 3 40 1 4 5");
            } else {
                const LnvUiDrag_ *d = lnv_uidrag_get_(f.ui);
                size_t i;
                rl_insert(&f.model, 4u, 40u);
                LNV_CHECK_EQ_U64(d->asks.count, 2u);
                for (i = 0u; i < d->asks.count; ++i) {
                    const LnvUiDropAsk_ *e = LNV_VEC_AT(&d->asks, LnvUiDropAsk_, i);
                    LNV_CHECK_EQ_U64(e->place.index, e->node.id == f.list.id ? 5u : 0u);
                }
            }
            rl_close(&f);
        }
    }
}

/* Where a row goes is asked for with the numbers that hold when the answer is there. */
static void test_place_while_rows_come(void)
{
    RlUi f;
    if (!rl_open(&f, RL_LIST, 40u)) return;
    LNV_CHECK_OK(lnv_list_view_scroll_to_index(f.ui, f.list, 10u, LNV_LIST_SCROLL_START, false));
    rl_step(&f, 16);
    rl_lift(&f, 1u);
    f.model.grow_at = 1u; /* with the next question for a key a row comes in front, and the list keeps what is in view */
    RL_PLACE(&f, rl_at(&f, 4u, 0.8f), "16");
    LNV_CHECK_EQ_U64(f.model.grow_at, 0u);
    LNV_CHECK_EQ_U64(f.place.key, 1015u);
    rl_close(&f);
}

/* Which one of the rows was pressed is still known after a RESET: its picture is shown. */
static void test_pressed_row_is_found(void)
{
    int kind;
    uint32_t id;
    for (kind = 0; kind < 2; ++kind) {
        for (id = 1u; id <= 3u; ++id) {
            RlUi f;
            if (!rl_open(&f, kind == 0 ? RL_LIST : RL_TABLE, 6u)) return;
            rl_select(&f, 1u, 3u);
            rl_lift(&f, id);
            rl_reverse(&f.model);
            rl_step(&f, 16);
            LNV_REQUIRE(rl_dragging(&f) && lnv_uidrag_get_(f.ui)->pressed_row < f.model.count);
            LNV_CHECK_EQ_U64(f.model.ids[lnv_uidrag_get_(f.ui)->pressed_row], id);
            rl_close(&f);
        }
    }
}

/* A press on one of several selected rows waits for this button, and counts for the row that it has hit. */
static void test_release_of_several(void)
{
    int kind;
    for (kind = 0; kind < 2; ++kind) {
        LnvVec2 at;
        LnvEvent ev;
        RlUi f;
        if (!rl_open(&f, kind == 0 ? RL_LIST : RL_TABLE, 8u)) return;
        at = rl_at(&f, 2u, 0.5f);
        rl_select(&f, 1u, 4u);
        rl_down(&f, at, 0u);
        memset(&ev, 0, sizeof(ev));
        ev.timestamp_ns = f.now;
        ev.u.pointer.button = LNV_BUTTON_RIGHT;
        ev.u.pointer.x = at.x;
        ev.u.pointer.y = at.y;
        ev.u.pointer.clicks = 1u;
        ev.type = LNV_EVENT_POINTER_DOWN;
        (void)lnv_ui_push_event(f.ui, &ev);
        ev.type = LNV_EVENT_POINTER_UP;
        (void)lnv_ui_push_event(f.ui, &ev);
        rl_step(&f, 16);
        RL_SELECTED(&f, "1-4");
        rl_up(&f, at);
        if (kind == 0) { /* a row comes in front just before the button is up */
            rl_select(&f, 1u, 4u);
            rl_down(&f, at, 0u);
            rl_fall_behind(&f, 7u, rl_do_insert_first);
            rl_up(&f, at);
            RL_SELECTED(&f, "3");
            LNV_CHECK_EQ_U64(f.model.ids[3], 2u);
        }
        rl_close(&f);
    }
}

/* The scroll bar of a table is not one of its rows. */
static void test_beside_the_bar(void)
{
    RlUi f;
    LnvUiRows_ rows;
    const LnvUiNode_ *n;
    if (!rl_open(&f, RL_TABLE, 40u)) return;
    n = lnv_ui_get_node_(f.ui, f.list);
    memset(&rows, 0, sizeof(rows));
    lnv_uidrag_rows_(f.ui, n)->info(f.ui, n, &rows);
    LNV_CHECK(rows.area.w > 150.0f && rows.area.w < 199.0f);
    LNV_CHECK_EQ_U64(lnv_uidrag_row_at_(f.ui, n, lnv_uidrag_rows_(f.ui, n), f.list, lnv_vec2(rows.area.w - 1.0f, 50.0f)), 1u);
    LNV_CHECK_EQ_U64(lnv_uidrag_row_at_(f.ui, n, lnv_uidrag_rows_(f.ui, n), f.list, lnv_vec2(rows.area.w + 1.0f, 50.0f)), LNV_LIST_NO_INDEX);
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.list, LNV_PROP_DROP_PLACES, LNV_PROP_DROP_PLACES_ON));
    rl_lift(&f, 1u);
    RL_PLACE(&f, rl_at(&f, 4u, 0.5f), "on4");
    RL_MARK(&f, 0.0f, 100.0f, rows.area.w, 20.0f);
    rl_close(&f);
}

/* The application starts a drag in the onDragLeave of another one, which the list ends to start its own. */
static uint32_t g_rl_released;
static void rl_count_release(void *user) { LNV_UNUSED(user); g_rl_released++; }
static LnvResult rl_provide_x(void *user, const char *type, LnvStrBuf *out)
{
    LNV_UNUSED(user);
    LNV_UNUSED(type);
    return lnv_strbuf_append_cstr(out, "x");
}

static void rl_start_with_offer(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    static const char *const types[] = { "text/plain" };
    LnvUiDragDesc desc = lnv_ui_drag_desc_default();
    LnvDataOffer offer;
    LNV_UNUSED(ev);
    LNV_UNUSED(user);
    if (g_rl_ui == NULL) return;
    memset(&offer, 0, sizeof(offer));
    offer.size = (uint32_t)sizeof(offer);
    offer.types = types;
    offer.type_count = 1u;
    offer.provide = rl_provide_x;
    offer.release = rl_count_release;
    desc.offer = &offer;
    g_rl_result = lnv_ui_start_drag(ui, g_rl_ui->slot, &desc);
    g_rl_ui = NULL;
}

static void test_start_while_the_list_starts(void)
{
    static const char *const types[] = { "text/plain" };
    LnvDropInput in = lnv_drop_input_default();
    LnvDropReply reply;
    RlUi f;
    if (!rl_open(&f, RL_LIST, 6u)) return;
    LNV_CHECK_OK(lnv_node_on(f.ui, f.slot, LNV_UI_EVENT_DRAG_LEAVE, 0u, rl_start_with_offer, &f, NULL));
    g_rl_ui = NULL;
    rl_down(&f, rl_at(&f, 1u, 0.5f), 0u);
    in.phase = LNV_DROP_PHASE_OVER;
    in.position = lnv_vec2(340.0f, 40.0f);
    in.allowed = LNV_DRAG_ACTION_COPY;
    in.types = types;
    in.type_count = 1u;
    LNV_CHECK_OK(lnv_ui_drop_input(f.ui, LNV_VIEWPORT_MAIN, &in, &reply));
    g_rl_ui = &f;
    g_rl_released = 0u;
    g_rl_result = LNV_ERR_NOT_FOUND;
    rl_to(&f, lnv_vec2(60.0f, 30.0f));
    rl_up(&f, lnv_vec2(60.0f, 30.0f));
    rl_step(&f, 16);
    LNV_CHECK_OK(g_rl_result);
    LNV_CHECK_EQ_U64(g_rl_released, 1u);
    rl_close(&f);
}

/* A handler of onDragOver makes the model begin anew, and then the rows come in or go one by one: nobody knows the place any more, and
 * it does not come back when others are counted. In a tree it is in front of the same node as before. */
static void rl_do_begin_anew(RlUi *f)
{
    rl_reverse(&f->model); /* RESET */
    rl_insert(&f->model, 0u, 40u);
    rl_insert(&f->model, 0u, 41u);
}

static void rl_do_begin_anew_with_less(RlUi *f)
{
    rl_reverse(&f->model);
    rl_remove(&f->model, 0u, 2u);
}

static void test_place_is_lost_for_good(void)
{
    static const RlHook hooks[2] = { rl_do_begin_anew, rl_do_begin_anew_with_less };
    int kind, how;
    for (kind = 0; kind < RL_KINDS; ++kind) {
        for (how = 0; how < 2; ++how) {
            RlUi f;
            if (!rl_open(&f, (RlKind)kind, 8u)) return;
            rl_lift(&f, 5u);
            rl_to(&f, rl_at(&f, 3u, 0.1f));
            LNV_CHECK(rl_dragging(&f));
            f.hook[RL_IN_OVER] = hooks[how];
            rl_up(&f, rl_at(&f, 2u, 0.1f)); /* asked once more, and dropped at once */
            LNV_CHECK(f.hook[RL_IN_OVER] == NULL);
            LNV_CHECK_EQ_U64(f.drops, kind == RL_TREE ? 1u : 0u);
            if (kind == RL_TREE) RL_ORDER(&f, how == 0 ? "41 40 7 6 4 3 5 2 1 0" : "4 3 5 2 1 0");
            LNV_CHECK_EQ_U64(f.finishes, 1u);
            rl_close(&f);
        }
    }
}

typedef struct RlInDropCtx {
    RlUi *target;
    LnvNode row_node;
    LnvDragAction want_accept;
    uint32_t over_calls;
    uint32_t drop_calls;
    LnvResult over_drop_input_r;
    LnvResult over_move_r;
    LnvResult move_r;
    LnvResult sem_fwd_r;
    LnvResult sem_bwd_r;
    LnvResult drop_input_r;
    LnvResult accept_r;
    uint8_t first_byte;
    uint8_t last_byte;
} RlInDropCtx;

static void rl_in_drop_over_cb(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    RlInDropCtx *c = (RlInDropCtx *)user;
    LnvDropInput probe = lnv_drop_input_default();
    LnvDropReply rep;
    LNV_UNUSED(ev);
    c->over_calls++;
    c->over_drop_input_r = lnv_ui_drop_input(ui, LNV_VIEWPORT_MAIN, &probe, &rep);
    c->over_move_r = lnv_ui_move_selected(ui, c->target->list, 1);
}

static void rl_in_drop_cb(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    RlInDropCtx *c = (RlInDropCtx *)user;
    const LnvDropEventArgs *a = (const LnvDropEventArgs *)ev->args;
    LnvDropInput probe = lnv_drop_input_default();
    LnvDropReply rep;
    c->drop_calls++;
    c->move_r = lnv_ui_move_selected(ui, c->target->list, 1);
    c->sem_fwd_r = lnv_ui_semantic_action_ex(ui, lnv_semantic_id_node(c->row_node), LNV_SEM_ACTION_MOVE_FORWARD, NULL);
    c->sem_bwd_r = lnv_ui_semantic_action_ex(ui, lnv_semantic_id_node(c->row_node), LNV_SEM_ACTION_MOVE_BACKWARD, NULL);
    c->drop_input_r = lnv_ui_drop_input(ui, LNV_VIEWPORT_MAIN, &probe, &rep);
    if (a->data != NULL && a->data_size > 0u) {
        c->first_byte = a->data[0];
        c->last_byte = a->data[a->data_size - 1u];
    }
    c->accept_r = lnv_ui_drop_accept(ui, c->want_accept, NULL);
    ev->handled = true;
}

/* KI-1214: calling lnv_ui_move_selected or semantic move actions during onDrop must return LNV_ERR_BUSY and never
 * clobber d->asking/d->answer or free the outer drop buffer. */
static void test_commands_in_drop(void)
{
    static const char *const types[] = { "text/plain" };
    char *big = (char *)malloc(70001u);
    int mode;
    LNV_REQUIRE(big != NULL);
    memset(big, 'Z', 70000u);
    big[70000] = '\0';

    for (mode = 0; mode < 2; ++mode) {
        LnvUiDragHost host = lnv_ui_drag_host_default();
        LnvDropInput in = lnv_drop_input_default();
        LnvDragOutEventData end;
        LnvDropReply reply;
        RlHost h;
        RlUi a, b;
        RlInDropCtx ctx;
        LnvNode slot;
        bool opened;
        memset(&h, 0, sizeof(h));
        host.user = &h;
        host.start = rl_host_start;
        g_rl_host = &host;
        opened = rl_open(&a, RL_LIST, 4u);
        g_rl_host = NULL;
        if (!opened) {
            free(big);
            return;
        }
        if (!rl_open(&b, RL_LIST, 4u)) {
            rl_close(&a);
            free(big);
            return;
        }
        rl_select(&b, 1u, 1u);
        rl_step(&b, 16);
        slot = rl_child(&b, LNV_WIDGET_PANEL, lnv_rect(320.0f, 120.0f, 70.0f, 70.0f));
        LNV_CHECK_OK(lnv_node_set_string(b.ui, slot, LNV_PROP_DROP_TYPES, "text/plain"));
        memset(&ctx, 0, sizeof(ctx));
        ctx.target = &b;
        ctx.row_node = lnv_ui_hit_test(b.ui, rl_at(&b, 1u, 0.5f));
        ctx.want_accept = mode == 1 ? LNV_DRAG_ACTION_NONE : LNV_DRAG_ACTION_COPY;
        LNV_REQUIRE(ctx.row_node.id != 0u);
        LNV_CHECK_OK(lnv_node_on(b.ui, slot, LNV_UI_EVENT_DRAG_OVER, 0u, rl_in_drop_over_cb, &ctx, NULL));
        LNV_CHECK_OK(lnv_node_on(b.ui, slot, LNV_UI_EVENT_DROP, 0u, rl_in_drop_cb, &ctx, NULL));
        rl_step(&b, 16);

        g_rl_desc = lnv_ui_drag_desc_default();
        g_rl_desc.allowed = LNV_DRAG_ACTION_COPY | LNV_DRAG_ACTION_MOVE;
        g_rl_desc.text = big;
        a.hook[RL_IN_PREPARE] = rl_start_with_desc;
        rl_lift(&a, 0u);
        rl_to(&a, lnv_vec2(-50.0f, -50.0f));
        rl_step(&a, 16);
        LNV_REQUIRE(h.started == 1u && h.session != NULL);

        in.phase = LNV_DROP_PHASE_OVER;
        in.position = lnv_vec2(340.0f, 140.0f);
        in.allowed = LNV_DRAG_ACTION_COPY | LNV_DRAG_ACTION_MOVE;
        in.proposed = LNV_DRAG_ACTION_COPY;
        in.types = types;
        in.type_count = 1u;
        in.session = h.session;
        LNV_CHECK_OK(lnv_ui_drop_input(b.ui, LNV_VIEWPORT_MAIN, &in, &reply));
        LNV_CHECK_EQ_INT(reply.action, LNV_DRAG_ACTION_COPY);
        LNV_CHECK_EQ_U64(ctx.over_calls, 1u);
        LNV_CHECK_EQ_INT(ctx.over_drop_input_r, LNV_ERR_PRECONDITION);
        LNV_CHECK_EQ_INT(ctx.over_move_r, LNV_ERR_BUSY);

        in.phase = LNV_DROP_PHASE_DROP;
        LNV_CHECK_OK(lnv_ui_drop_input(b.ui, LNV_VIEWPORT_MAIN, &in, &reply));
        LNV_CHECK_EQ_U64(ctx.drop_calls, 1u);
        LNV_CHECK_EQ_INT(ctx.move_r, LNV_ERR_BUSY);
        LNV_CHECK_EQ_INT(ctx.sem_fwd_r, LNV_ERR_BUSY);
        LNV_CHECK_EQ_INT(ctx.sem_bwd_r, LNV_ERR_BUSY);
        LNV_CHECK_EQ_INT(ctx.drop_input_r, LNV_ERR_PRECONDITION);
        LNV_CHECK_EQ_INT(ctx.accept_r, LNV_OK);
        LNV_CHECK_EQ_U64(ctx.first_byte, (uint8_t)'Z');
        LNV_CHECK_EQ_U64(ctx.last_byte, (uint8_t)'Z');
        LNV_CHECK_EQ_INT(reply.action, ctx.want_accept);
        RL_ORDER(&b, "0 1 2 3");

        memset(&end, 0, sizeof(end));
        end.drag_id = 1u;
        end.accepted = ctx.want_accept != LNV_DRAG_ACTION_NONE;
        end.action = ctx.want_accept;
        LNV_CHECK_OK(lnv_ui_drag_out_finished(a.ui, &end));
        LNV_CHECK_EQ_U64(a.finishes, 1u);
        if (h.offer.release != NULL) h.offer.release(h.offer.user);

        /* After the drop ends, moving rows works again. */
        LNV_CHECK_OK(lnv_ui_move_selected(b.ui, b.list, 1));
        RL_ORDER(&b, "0 2 1 3");
        rl_close(&b);
        rl_close(&a);
    }
    free(big);
}

typedef struct RlStuckCtx {
    RlUi *f;
    bool armed;
    uint32_t enters;
} RlStuckCtx;

static void rl_stuck_remove_row1(RlUi *f) { rl_remove(&f->model, 1u, 1u); }

static void rl_stuck_reinsert_reset(RlUi *f)
{
    if (f->model.count < RL_ROWS) {
        memmove(f->model.ids + 1u, f->model.ids, f->model.count * sizeof(f->model.ids[0]));
        f->model.ids[0] = 1u;
        f->model.count++;
        rl_change(&f->model, LNV_LIST_CHANGE_RESET, 0u, 0u, 0u);
    }
}

static void rl_stuck_enter(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    RlStuckCtx *c = (RlStuckCtx *)user;
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    if (!c->armed) return;
    c->armed = false;
    c->enters++;
    rl_stuck_reinsert_reset(c->f);
}

/* KI-1216 (ListView): removing the dragged row during POINTER_UP's onDragOver sets rows_lost=true, then restoring it via
 * RESET during onPointerEnter clears rows_lost=false before lnv_uidrag_step_. Also checks release outside viewport with a
 * host enabled so POINTER_UP never transitions to WANT_OUT and starts a system drag. */
static void test_list_stuck_on_release(void)
{
    int mode;
    for (mode = 0; mode < 2; ++mode) {
        LnvUiDragHost host = lnv_ui_drag_host_default();
        RlHost h;
        RlUi f;
        RlStuckCtx c;
        bool opened;
        memset(&h, 0, sizeof(h));
        host.user = &h;
        host.start = rl_host_start;
        g_rl_host = mode == 1 ? &host : NULL;
        opened = rl_open(&f, RL_LIST, 6u);
        g_rl_host = NULL;
        if (!opened) return;
        memset(&c, 0, sizeof(c));
        c.f = &f;
        LNV_CHECK_OK(lnv_node_on(f.ui, f.list, LNV_UI_EVENT_POINTER_ENTER, 0u, rl_stuck_enter, &c, NULL));
        if (mode == 1) {
            g_rl_desc = lnv_ui_drag_desc_default();
            g_rl_desc.text = "row";
            f.hook[RL_IN_PREPARE] = rl_start_with_desc;
        }
        rl_lift(&f, 1u);
        rl_to(&f, rl_at(&f, 3u, 0.8f));
        LNV_REQUIRE(rl_dragging(&f));
        if (mode == 0) {
            f.hook[RL_IN_OVER] = rl_stuck_remove_row1;
            c.armed = true;
            rl_up(&f, rl_at(&f, 3u, 0.9f));
        } else {
            /* Mark rows_lost before releasing outside the viewport, then restore via RESET before step_. */
            rl_stuck_remove_row1(&f);
            rl_pointer(&f, LNV_EVENT_POINTER_UP, LNV_POINTER_MOUSE, -50.0f, -50.0f, 0u);
            rl_stuck_reinsert_reset(&f);
            rl_step(&f, 16);
        }
        rl_step(&f, 16);
        if (mode == 0) LNV_CHECK_EQ_U64(c.enters, 1u);
        else LNV_CHECK_EQ_U64(h.started, 0u);
        LNV_CHECK(!rl_dragging(&f));
        LNV_CHECK_EQ_U64(f.finishes, 1u);
        /* Must be able to start and finish another drag immediately. */
        rl_lift(&f, 0u);
        LNV_CHECK(rl_dragging(&f));
        rl_up(&f, rl_at(&f, 2u, 0.8f));
        rl_step(&f, 16);
        LNV_CHECK(!rl_dragging(&f));
        LNV_CHECK_EQ_U64(f.finishes, 2u);
        if (h.started > 0u && h.offer.release != NULL) h.offer.release(h.offer.user);
        rl_close(&f);
    }
}

typedef struct RlRandCbCtx {
    RlUi *f;
    uint32_t seed;
    uint32_t next_id;
    uint32_t lifted_id;
    bool active;
} RlRandCbCtx;

static RlRandCbCtx *g_rl_rand_cb;

static uint32_t rl_rand_cb_u32(RlRandCbCtx *c, uint32_t below)
{
    c->seed ^= c->seed << 13;
    c->seed ^= c->seed >> 17;
    c->seed ^= c->seed << 5;
    return below == 0u ? 0u : c->seed % below;
}

static void rl_rand_cb_mutate(RlUi *f)
{
    RlRandCbCtx *c = g_rl_rand_cb;
    uint32_t act;
    if (c == NULL || !c->active) return;
    act = rl_rand_cb_u32(c, 6u);
    if (act == 0u && f->model.count < 16u) {
        rl_insert(&f->model, rl_rand_cb_u32(c, f->model.count + 1u), c->next_id++);
    } else if (act == 1u && f->model.count > 2u) {
        uint32_t at = rl_rand_cb_u32(c, f->model.count);
        rl_remove(&f->model, at, 1u);
    } else if (act == 2u && f->model.count > 2u) {
        /* Remove the lifted row if present. */
        uint32_t i;
        for (i = 0u; i < f->model.count; ++i) {
            if (f->model.ids[i] == c->lifted_id) {
                rl_remove(&f->model, i, 1u);
                break;
            }
        }
    } else if (act == 3u && f->model.count < 16u) {
        /* Re-insert the lifted row with RESET so rows_lost can flip back to false. */
        uint32_t i;
        bool has = false;
        for (i = 0u; i < f->model.count; ++i) has = has || f->model.ids[i] == c->lifted_id;
        if (!has) {
            uint32_t at = rl_rand_cb_u32(c, f->model.count + 1u);
            memmove(f->model.ids + at + 1u, f->model.ids + at, (f->model.count - at) * sizeof(f->model.ids[0]));
            f->model.ids[at] = c->lifted_id;
            f->model.count++;
            rl_change(&f->model, LNV_LIST_CHANGE_RESET, 0u, 0u, 0u);
        }
    } else if (act == 4u && f->model.count > 2u) {
        LnvListRange r;
        r.first = rl_rand_cb_u32(c, f->model.count);
        r.count = 1u;
        rl_move_rows(&f->model, &r, 1u, rl_rand_cb_u32(c, f->model.count + 1u));
    } else if (f->model.count > 1u) {
        rl_reverse(&f->model);
    }
}

static void rl_rand_cb_rearm(RlUi *f)
{
    rl_rand_cb_mutate(f);
    if (g_rl_rand_cb != NULL && g_rl_rand_cb->active) {
        f->hook[RL_IN_OVER] = rl_rand_cb_rearm;
        f->hook[RL_IN_LEAVE] = rl_rand_cb_rearm;
        f->hook[RL_IN_DROP] = rl_rand_cb_rearm;
    }
}

static void rl_rand_cb_enter(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    rl_rand_cb_mutate((RlUi *)user);
}

/* KI-1216 randomized: mutate/insert/remove/move rows in every callback; within at most 2 lnv_ui_update calls after
 * POINTER_UP, every started drag must receive onDragFinish exactly once and allow a new drag immediately. */
static void test_random_callbacks_release(void)
{
    uint32_t round;
    uint32_t seed = 0x51A9D3C7u;
    for (round = 0u; round < 80u; ++round) {
        RlUi f;
        RlRandCbCtx ctx;
        uint32_t steps, s, start_row;
        bool had_drag = false;
        if (!rl_open(&f, (round % 3u == 0u) ? RL_TABLE : RL_LIST, 6u)) return;
        if (round % 4u == 0u) rl_drop_keys(&f);
        memset(&ctx, 0, sizeof(ctx));
        ctx.f = &f;
        ctx.seed = seed ^ (round * 2654435761u + 1u);
        ctx.next_id = 100u;
        ctx.active = true;
        g_rl_rand_cb = &ctx;
        LNV_CHECK_OK(lnv_node_on(f.ui, f.list, LNV_UI_EVENT_POINTER_ENTER, 0u, rl_rand_cb_enter, &f, NULL));

        start_row = rl_rand_cb_u32(&ctx, f.model.count);
        ctx.lifted_id = f.model.ids[start_row];
        f.hook[RL_IN_PREPARE] = rl_rand_cb_rearm;
        f.hook[RL_IN_OVER] = rl_rand_cb_rearm;
        f.hook[RL_IN_LEAVE] = rl_rand_cb_rearm;
        f.hook[RL_IN_DROP] = rl_rand_cb_rearm;

        rl_down(&f, rl_at(&f, start_row, 0.5f), 0u);
        steps = 2u + rl_rand_cb_u32(&ctx, 4u);
        for (s = 0u; s < steps; ++s) {
            uint32_t target = f.model.count > 0u ? rl_rand_cb_u32(&ctx, f.model.count) : 0u;
            rl_to(&f, rl_at(&f, target, 0.2f + 0.6f * (float)(s & 1u)));
            if (rl_dragging(&f)) had_drag = true;
        }
        /* Release pointer, then run at most 2 lnv_ui_update calls. */
        {
            LnvVec2 up_at = rl_at(&f, f.model.count > 0u ? rl_rand_cb_u32(&ctx, f.model.count) : 0u, 0.8f);
            rl_pointer(&f, LNV_EVENT_POINTER_UP, LNV_POINTER_MOUSE, up_at.x, up_at.y, 0u);
        }
        rl_step(&f, 16);
        if (rl_dragging(&f)) rl_step(&f, 16);
        ctx.active = false;
        memset(f.hook, 0, sizeof(f.hook));
        LNV_CHECK(!rl_dragging(&f));
        if (had_drag || f.finishes > 0u) LNV_CHECK_EQ_U64(f.finishes, 1u);

        /* Must be able to start and complete a fresh drag afterwards. */
        if (f.model.count < 2u) {
            rl_insert(&f.model, 0u, ctx.next_id++);
            rl_insert(&f.model, 0u, ctx.next_id++);
            rl_step(&f, 16);
        }
        {
            uint32_t before_fin = f.finishes;
            rl_lift(&f, 0u);
            LNV_CHECK(rl_dragging(&f));
            rl_up(&f, rl_at(&f, 1u, 0.9f));
            rl_step(&f, 16);
            LNV_CHECK(!rl_dragging(&f));
            LNV_CHECK_EQ_U64(f.finishes, before_fin + 1u);
        }
        g_rl_rand_cb = NULL;
        seed = ctx.seed;
        rl_close(&f);
        if (lnv_test_current_failed()) {
            printf("round %u\n", (unsigned)round);
            return;
        }
    }
}

/* KI-1220: dragging a reorderable row out to a system drag and dropping it back onto its original slot
 * must suppress onDrop (reply NONE + onDragLeave), matching in-window release. */
static void test_system_drag_back_to_same_slot(void)
{
    static const char *const types[] = { "text/plain" };
    int slot;
    for (slot = 0; slot < 3; ++slot) {
        LnvUiDragHost host = lnv_ui_drag_host_default();
        LnvDropInput in = lnv_drop_input_default();
        LnvDragOutEventData end;
        LnvDropReply reply;
        RlHost h;
        RlUi a;
        bool opened;
        memset(&h, 0, sizeof(h));
        host.user = &h;
        host.start = rl_host_start;
        g_rl_host = &host;
        opened = rl_open(&a, RL_LIST, 6u);
        g_rl_host = NULL;
        if (!opened) return;
        g_rl_desc = lnv_ui_drag_desc_default();
        g_rl_desc.text = "row";
        a.hook[RL_IN_PREPARE] = rl_start_with_desc;
        rl_lift(&a, 1u);
        rl_to(&a, lnv_vec2(-50.0f, -50.0f));
        rl_step(&a, 16);
        LNV_REQUIRE(h.started == 1u && h.session != NULL);
        in.phase = LNV_DROP_PHASE_OVER;
        in.position = slot == 0 ? rl_at(&a, 1u, 0.2f) : (slot == 1 ? rl_at(&a, 1u, 0.8f) : rl_at(&a, 4u, 0.8f));
        in.allowed = LNV_DRAG_ACTION_MOVE;
        in.types = types;
        in.type_count = 1u;
        in.session = h.session;
        a.drops = 0u;
        LNV_CHECK_OK(lnv_ui_drop_input(a.ui, LNV_VIEWPORT_MAIN, &in, &reply));
        LNV_CHECK_EQ_INT(reply.action, LNV_DRAG_ACTION_MOVE);
        in.phase = LNV_DROP_PHASE_DROP;
        LNV_CHECK_OK(lnv_ui_drop_input(a.ui, LNV_VIEWPORT_MAIN, &in, &reply));
        if (slot < 2) {
            LNV_CHECK_EQ_INT(reply.action, LNV_DRAG_ACTION_NONE);
            LNV_CHECK_EQ_U64(a.drops, 0u);
        } else {
            LNV_CHECK_EQ_INT(reply.action, LNV_DRAG_ACTION_MOVE);
            LNV_CHECK_EQ_U64(a.drops, 1u);
        }
        memset(&end, 0, sizeof(end));
        end.drag_id = 1u;
        end.accepted = reply.action != LNV_DRAG_ACTION_NONE;
        end.action = reply.action;
        LNV_CHECK_OK(lnv_ui_drag_out_finished(a.ui, &end));
        if (h.offer.release != NULL) h.offer.release(h.offer.user);
        rl_close(&a);
    }
}

static void rl_finish_remove_two(RlUi *f)
{
    if (f->model.count >= 2u) rl_remove(&f->model, 0u, 2u);
}

/* KI-2088 #2: mutating the model inside onDragFinish must not corrupt the drop announcement ("Moved to 8 of 6"). */
static void test_finish_changes_model_announcement(void)
{
    int kind;
    for (kind = 0; kind < 2; ++kind) {
        RlUi f;
        if (!rl_open(&f, kind == 0 ? RL_LIST : RL_TABLE, 8u)) return;
        f.hook[RL_IN_FINISH] = rl_finish_remove_two;
        rl_lift(&f, 0u);
        rl_to(&f, rl_at(&f, 7u, 0.75f));
        f.said[0] = '\0';
        rl_up(&f, rl_at(&f, 7u, 0.75f));
        RL_SAID(&f, "Moved to 8 of 8");
        LNV_CHECK_EQ_U64(f.model.count, 6u);
        rl_close(&f);
    }
}

LNV_TEST_SUITE(ui_reorder) = {
    {"ui.reorder.move_items_random", test_move_items_random},
    {"ui.reorder.move_items_far_apart", test_move_items_far_apart},
    {"ui.reorder.move_items_arguments", test_move_items_arguments},
    {"ui.reorder.move_items_ranges_that_change", test_move_items_ranges_that_change},
    {"ui.reorder.move_items_out_of_memory", test_move_items_out_of_memory},
    {"ui.reorder.every_way", test_every_way},
    {"ui.reorder.several_rows", test_several_rows},
    {"ui.reorder.single_on_release", test_single_on_release},
    {"ui.reorder.places", test_places_of_rows},
    {"ui.reorder.marks", test_marks},
    {"ui.reorder.rows_that_are_hidden", test_rows_that_are_hidden},
    {"ui.reorder.between_rows", test_between_rows},
    {"ui.reorder.nearest_control", test_nearest_control},
    {"ui.reorder.grid_from_the_right", test_grid_from_the_right},
    {"ui.reorder.uneven_rows", test_uneven_rows},
    {"ui.reorder.empty_list", test_empty_list},
    {"ui.reorder.put_back", test_put_back},
    {"ui.reorder.refused", test_refused},
    {"ui.reorder.nowhere_to_go", test_nowhere_to_go},
    {"ui.reorder.keys", test_keys},
    {"ui.reorder.keys_in_a_grid", test_keys_in_a_grid},
    {"ui.reorder.move_selected", test_move_selected},
    {"ui.reorder.move_selected_refuses", test_move_selected_refuses},
    {"ui.reorder.reader_actions", test_reader_actions},
    {"ui.reorder.announcements", test_announcements},
    {"ui.reorder.with_content", test_with_content},
    {"ui.reorder.asking_for_a_type", test_asking_for_a_type},
    {"ui.reorder.who_starts", test_who_starts},
    {"ui.reorder.leaves_the_window", test_leaves_the_window},
    {"ui.reorder.to_another_list", test_to_another_list},
    {"ui.reorder.changes_while_dragging", test_changes_while_dragging},
    {"ui.reorder.rows_change_before_the_drop", test_rows_change_before_the_drop},
    {"ui.reorder.model_changes_with_a_key", test_model_changes_with_a_key},
    {"ui.reorder.rows_go_at_the_end", test_rows_go_at_the_end},
    {"ui.reorder.reset_without_keys", test_reset_without_keys},
    {"ui.reorder.last_pressed_row", test_last_pressed_row},
    {"ui.reorder.command_before_the_drag", test_command_before_the_drag},
    {"ui.reorder.model_changes_with_a_press", test_model_changes_with_a_press},
    {"ui.reorder.model_changes_after_the_press", test_model_changes_after_the_press},
    {"ui.reorder.finger_after_the_mouse", test_finger_after_the_mouse},
    {"ui.reorder.two_fingers", test_two_fingers},
    {"ui.reorder.list_in_a_row", test_list_in_a_row},
    {"ui.reorder.control_in_a_row", test_control_in_a_row},
    {"ui.reorder.tab_view_in_a_row", test_tab_view_in_a_row},
    {"ui.reorder.derived_classes", test_derived_classes},
    {"ui.reorder.new_row", test_new_row},
    {"ui.reorder.reports_that_do_not_fit", test_reports_that_do_not_fit},
    {"ui.reorder.model_never_rests", test_model_never_rests},
    {"ui.reorder.row_goes_while_it_is_lifted", test_row_goes_while_it_is_lifted},
    {"ui.reorder.list_itself", test_list_itself},
    {"ui.reorder.disabled", test_disabled},
    {"ui.reorder.place_follows_its_row", test_place_follows_its_row},
    {"ui.reorder.rows_come_together", test_rows_come_together},
    {"ui.reorder.commands_and_changes", test_commands_and_changes},
    {"ui.reorder.kinds_of_rows", test_kinds_of_rows},
    {"ui.reorder.selection_without_keys", test_selection_without_keys},
    {"ui.reorder.source_scrolls_away", test_source_scrolls_away},
    {"ui.reorder.picture", test_picture_of_rows},
    {"ui.reorder.picture_of_half_rows", test_picture_of_half_rows},
    {"ui.reorder.picture_follows", test_picture_follows},
    {"ui.reorder.picture_with_many_nodes", test_picture_with_many_nodes},
    {"ui.reorder.picture_destroys_the_list", test_picture_destroys_the_list},
    {"ui.reorder.calls_that_destroy_the_list", test_calls_that_destroy_the_list},
    {"ui.reorder.dimmed_rows", test_dimmed_rows},
    {"ui.reorder.not_enabled", test_not_enabled},
    {"ui.reorder.the_worst_handlers", test_the_worst_handlers},
    {"ui.reorder.out_of_memory", test_out_of_memory},
    {"ui.reorder.random_drags", test_random_drags},
    {"ui.reorder.ten_million_rows", test_ten_million_rows},
    {"ui.reorder.rows_come_before_the_drop", test_rows_come_before_the_drop},
    {"ui.reorder.picture_waits_for_the_rows", test_picture_waits_for_the_rows},
    {"ui.reorder.picture_ends_the_drag", test_picture_ends_the_drag},
    {"ui.reorder.no_delegate_in_view_type", test_no_delegate_in_view_type},
    {"ui.reorder.picture_of_another_delegate", test_picture_of_another_delegate},
    {"ui.reorder.rows_come_while_they_are_found", test_rows_come_while_they_are_found},
    {"ui.reorder.destroyed_twice", test_destroyed_twice},
    {"ui.reorder.dropped_rows_are_seen", test_dropped_rows_are_seen},
    {"ui.reorder.start_while_the_list_starts", test_start_while_the_list_starts},
    {"ui.reorder.put_elsewhere", test_put_elsewhere},
    {"ui.reorder.said_where_they_went", test_said_where_they_went},
    {"ui.reorder.numbers_of_the_model", test_numbers_of_the_model},
    {"ui.reorder.a_list_goes_in_between", test_a_list_goes_in_between},
    {"ui.reorder.ended_while_rows_are_taken_in", test_ended_while_rows_are_taken_in},
    {"ui.reorder.a_list_goes_in_the_hit_test", test_a_list_goes_in_the_hit_test},
    {"ui.reorder.never_up_to_date", test_never_up_to_date},
    {"ui.reorder.commands_inside_the_model", test_commands_inside_the_model},
    {"ui.reorder.rows_from_another_ui", test_rows_from_another_ui},
    {"ui.reorder.commands_while_another_drag_leaves", test_commands_while_another_drag_leaves},
    {"ui.reorder.no_reorder_at_the_last_moment", test_no_reorder_at_the_last_moment},
    {"ui.reorder.shift_after_a_cancelled_drag", test_shift_after_a_cancelled_drag},
    {"ui.reorder.gaps_of_a_grid", test_gaps_of_a_grid},
    {"ui.reorder.content_that_changes_the_rows", test_content_that_changes_the_rows},
    {"ui.reorder.row_comes_at_the_place", test_row_comes_at_the_place},
    {"ui.reorder.place_while_rows_come", test_place_while_rows_come},
    {"ui.reorder.pressed_row_is_found", test_pressed_row_is_found},
    {"ui.reorder.release_of_several", test_release_of_several},
    {"ui.reorder.beside_the_bar", test_beside_the_bar},
    {"ui.reorder.no_delegate_while_cells_come_back", test_no_delegate_while_cells_come_back},
    {"ui.reorder.place_is_lost_for_good", test_place_is_lost_for_good},
    {"ui.reorder.commands_in_drop", test_commands_in_drop},
    {"ui.reorder.list_stuck_on_release", test_list_stuck_on_release},
    {"ui.reorder.random_callbacks_release", test_random_callbacks_release},
    {"ui.reorder.system_drag_back_to_same_slot", test_system_drag_back_to_same_slot},
    {"ui.reorder.finish_changes_model_announcement", test_finish_changes_model_announcement},
};
LNV_TEST_SUITE_COUNT(ui_reorder);
