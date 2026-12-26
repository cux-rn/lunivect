/*
 * Lunivect UI - Phase 3 extended widget tests: LnvListModel, ListView & SplitView (T3-UI-03, RFC-0014).
 * SPDX-License-Identifier: MIT
 */
#include "../ui_derived.h"
#include "lnv_test.h"
#include "test_synth_font.h"
#include "lunivect/ui.h"

#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ==== Counting Allocator (Tracks Both Allocation Count & Live Active Bytes) ================== */

typedef struct WxAllocStats {
    uint64_t allocs;
    uint64_t reallocs;
    uint64_t frees;
    int64_t live_bytes;
} WxAllocStats;

static void *wx_alloc(void *user, size_t size, size_t align)
{
    WxAllocStats *s = (WxAllocStats *)user;
    LNV_UNUSED(align);
    s->allocs++;
    s->live_bytes += (int64_t)size;
    return malloc(size == 0u ? 1u : size);
}

static void *wx_realloc(void *user, void *ptr, size_t old_size, size_t new_size, size_t align)
{
    WxAllocStats *s = (WxAllocStats *)user;
    LNV_UNUSED(align);
    s->reallocs++;
    s->live_bytes += (int64_t)new_size - (int64_t)old_size;
    return realloc(ptr, new_size == 0u ? 1u : new_size);
}

static void wx_free(void *user, void *ptr, size_t size, size_t align)
{
    WxAllocStats *s = (WxAllocStats *)user;
    LNV_UNUSED(align);
    if (ptr != NULL) {
        s->frees++;
        s->live_bytes -= (int64_t)size;
        free(ptr);
    }
}

static void wx_step(LnvUi *ui, float w, float h, int64_t t_ns)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    fi.width = w;
    fi.height = h;
    fi.content_scale = 1.0f;
    fi.time_ns = t_ns;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
}

/* ==== Synthetic List Model (Supports 1M rows, Optional index_of_key, View Types, Mutate) ===== */

typedef struct WxListModel {
    LnvListModel base;
    uint32_t count;
    bool variable_heights;
    bool alternating_view_types;
    bool reversed;
    uint64_t *custom_keys; /* optional explicit key array for small mutable/reset tests */
    uint32_t custom_cap;
    LnvListModelChangedFn cb;
    void *cb_user;
    uint64_t next_token;
} WxListModel;

static uint32_t wx_lm_count(const LnvListModel *m)
{
    return ((const WxListModel *)m)->count;
}

static uint64_t wx_lm_key(const LnvListModel *m, uint32_t idx)
{
    const WxListModel *lm = (const WxListModel *)m;
    if (lm->custom_keys != NULL && idx < lm->count) return lm->custom_keys[idx];
    if (lm->reversed && idx < lm->count) return (uint64_t)(lm->count - 1u - idx) + 100u;
    return (uint64_t)idx + 100u;
}

static uint32_t wx_lm_view_type(const LnvListModel *m, uint32_t idx)
{
    const WxListModel *lm = (const WxListModel *)m;
    if (lm->alternating_view_types) return (idx % 5u == 0u) ? 1u : 0u;
    return 0u;
}

static uint32_t wx_lm_index_of_key(const LnvListModel *m, uint64_t key)
{
    const WxListModel *lm = (const WxListModel *)m;
    uint32_t i;
    if (lm->custom_keys != NULL) {
        for (i = 0u; i < lm->count; ++i) {
            if (lm->custom_keys[i] == key) return i;
        }
        return LNV_LIST_NO_INDEX;
    }
    if (key < 100u || key - 100u >= (uint64_t)lm->count) return LNV_LIST_NO_INDEX;
    i = (uint32_t)(key - 100u);
    return lm->reversed ? (lm->count - 1u - i) : i;
}

static LnvResult wx_lm_sub(LnvListModel *m, LnvListModelChangedFn fn, void *user, uint64_t *out_token)
{
    WxListModel *lm = (WxListModel *)m;
    lm->cb = fn;
    lm->cb_user = user;
    *out_token = ++lm->next_token;
    return LNV_OK;
}

static void wx_lm_unsub(LnvListModel *m, uint64_t token)
{
    WxListModel *lm = (WxListModel *)m;
    LNV_UNUSED(token);
    lm->cb = NULL;
    lm->cb_user = NULL;
}

static const LnvListModelVtbl g_wx_lm_vtbl_with_lookup = {
    (uint32_t)sizeof(LnvListModelVtbl),
    wx_lm_count,
    wx_lm_key,
    wx_lm_view_type,
    wx_lm_index_of_key,
    wx_lm_sub,
    wx_lm_unsub,
};

static const LnvListModelVtbl g_wx_lm_vtbl_no_lookup = {
    (uint32_t)sizeof(LnvListModelVtbl),
    wx_lm_count,
    wx_lm_key,
    wx_lm_view_type,
    NULL,
    wx_lm_sub,
    wx_lm_unsub,
};

static void wx_lm_notify(WxListModel *lm, LnvListChangeKind kind, uint32_t index, uint32_t count)
{
    if (lm->cb != NULL) {
        LnvListChange ch;
        ch.kind = kind;
        ch.index = index;
        ch.count = count;
        ch.to_index = 0u;
        lm->cb(lm->cb_user, &ch);
    }
}

/* ==== Delegates: Non-Text (Tier 1 Zero-Alloc) & Text (Tier 2 Bounded Live Bytes) ============= */

typedef struct WxDelegateStats {
    uint32_t created;
    uint32_t bound;
    uint32_t unbound;
    bool variable_heights;
} WxDelegateStats;

static LnvResult wx_del_notext_create(LnvUi *ui, uint32_t view_type, void *user, LnvNode *out_node)
{
    WxDelegateStats *ds = (WxDelegateStats *)user;
    LnvNode p = {0u};
    LnvResult r = lnv_node_create(ui, LNV_WIDGET_PANEL, &p);
    if (r != LNV_OK) return r;
    LNV_CHECK_OK(lnv_node_set_length(ui, p, LNV_PROP_HEIGHT, lnv_length_dp(view_type == 1u ? 44.0f : 28.0f)));
    ds->created++;
    *out_node = p;
    return LNV_OK;
}

static void wx_del_notext_bind(LnvUi *ui, LnvNode item, const LnvListModel *model, uint32_t idx, void *user)
{
    WxDelegateStats *ds = (WxDelegateStats *)user;
    LNV_UNUSED(model);
    ds->bound++;
    if (ds->variable_heights) {
        float h = (idx % 3u == 0u) ? 24.0f : ((idx % 3u == 1u) ? 48.0f : 36.0f);
        (void)lnv_node_set_length(ui, item, LNV_PROP_HEIGHT, lnv_length_dp(h));
    }
}

static void wx_del_notext_unbind(LnvUi *ui, LnvNode item, void *user)
{
    WxDelegateStats *ds = (WxDelegateStats *)user;
    LNV_UNUSED(ui);
    LNV_UNUSED(item);
    ds->unbound++;
}

static LnvResult wx_del_text_create(LnvUi *ui, uint32_t view_type, void *user, LnvNode *out_node)
{
    WxDelegateStats *ds = (WxDelegateStats *)user;
    LnvNode t = {0u};
    LnvResult r = lnv_node_create(ui, LNV_WIDGET_TEXT, &t);
    LNV_UNUSED(view_type);
    if (r != LNV_OK) return r;
    LNV_CHECK_OK(lnv_node_set_length(ui, t, LNV_PROP_HEIGHT, lnv_length_dp(28.0f)));
    ds->created++;
    *out_node = t;
    return LNV_OK;
}

static void wx_del_text_bind(LnvUi *ui, LnvNode item, const LnvListModel *model, uint32_t idx, void *user)
{
    WxDelegateStats *ds = (WxDelegateStats *)user;
    char buf[64];
    LNV_UNUSED(model);
    ds->bound++;
    snprintf(buf, sizeof(buf), "Track #%06u - Artist %03u", (unsigned)idx, (unsigned)(idx % 128u));
    (void)lnv_node_set_string(ui, item, LNV_PROP_TEXT, buf);
}

/* ==== Test 1: Registration, Content=None Guard & Semantics Scope ============================= */

static void test_list_view_registration_and_semantics(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode lv = {0u}, child = {0u};
    WxListModel lm;
    WxDelegateStats ds;
    LnvListViewDelegate del = lnv_list_view_delegate_default();
    LnvSemantics sem;
    LnvNode sem_kids[128];
    uint32_t sem_cnt;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED));
    /* Idempotent second registration. */
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_EXTENDED));

    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_LIST_VIEW, &lv));
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), lv));
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_PANEL, &child));
    /* ListView has content=none: external append MUST fail with INVALID_ARGUMENT (RFC-0014 §3.1). */
    LNV_CHECK_EQ_INT(lnv_node_append(ui, lv, child), LNV_ERR_INVALID_ARGUMENT);
    lnv_node_destroy(ui, child);

    memset(&lm, 0, sizeof(lm));
    lm.base.vtbl = &g_wx_lm_vtbl_with_lookup;
    lm.count = 1000000u;
    memset(&ds, 0, sizeof(ds));
    del.create_item = wx_del_notext_create;
    del.bind_item = wx_del_notext_bind;
    del.unbind_item = wx_del_notext_unbind;
    del.user = &ds;

    LNV_CHECK_OK(lnv_node_set_float(ui, lv, LNV_PROP_ITEM_EXTENT, 28.0f));
    LNV_CHECK_OK(lnv_list_view_set_delegate(ui, lv, &del));
    LNV_CHECK_OK(lnv_list_view_set_model(ui, lv, &lm.base));
    wx_step(ui, 400.0f, 300.0f, 16000000LL);

    /* Semantics: role == LNV_ROLE_LIST and only realized children appear (never 1,000,000). */
    LNV_CHECK_OK(lnv_ui_semantics(ui, lv, &sem));
    LNV_CHECK_EQ_U64(sem.role, LNV_ROLE_LIST);
    sem_cnt = lnv_ui_semantic_children(ui, lv, sem_kids, 128u);
    LNV_CHECK(sem_cnt > 0u && sem_cnt < 64u);

    LNV_CHECK_OK(lnv_list_view_set_model(ui, lv, NULL));
    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
}

/* ==== Test 2: Tier 1 Zero-Allocation Steady-State Scroll (Non-Text Rows, 200 Frames) ========= */

static void test_list_view_tier1_zero_alloc_scroll(void)
{
    WxAllocStats stats;
    LnvAllocator alloc;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode lv = {0u};
    WxListModel lm;
    WxDelegateStats ds;
    LnvListViewDelegate del = lnv_list_view_delegate_default();
    uint32_t f;
    uint64_t a0, r0;
    int64_t t_ns = 16000000LL;

    memset(&stats, 0, sizeof(stats));
    alloc = lnv_allocator_init();
    alloc.alloc = wx_alloc;
    alloc.realloc = wx_realloc;
    alloc.free = wx_free;
    alloc.user = &stats;
    cd.allocator = &alloc;

    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED));

    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_LIST_VIEW, &lv));
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), lv));
    LNV_CHECK_OK(lnv_node_set_float(ui, lv, LNV_PROP_ITEM_EXTENT, 30.0f));
    LNV_CHECK_OK(lnv_node_set_float(ui, lv, LNV_PROP_OVERSCAN, 120.0f));

    memset(&lm, 0, sizeof(lm));
    lm.base.vtbl = &g_wx_lm_vtbl_with_lookup;
    lm.count = 10000u;
    lm.alternating_view_types = true;
    memset(&ds, 0, sizeof(ds));
    del.create_item = wx_del_notext_create;
    del.bind_item = wx_del_notext_bind;
    del.unbind_item = wx_del_notext_unbind;
    del.user = &ds;

    LNV_CHECK_OK(lnv_list_view_set_delegate(ui, lv, &del));
    LNV_CHECK_OK(lnv_list_view_set_model(ui, lv, &lm.base));

    /* Warm up both view_type recycle pools across 25 frames of scrolling. */
    for (f = 0u; f < 25u; ++f) {
        LnvEvent ev;
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_POINTER_WHEEL;
        ev.timestamp_ns = t_ns;
        ev.u.pointer.x = 100.0f;
        ev.u.pointer.y = 100.0f;
        ev.u.pointer.wheel_y = -1.0f;
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
        wx_step(ui, 400.0f, 300.0f, t_ns);
        t_ns += 16000000LL;
    }

    /* Steady state: scroll 200 consecutive frames across both view_types -> STRICTLY 0 heap allocs! */
    a0 = stats.allocs;
    r0 = stats.reallocs;
    for (f = 0u; f < 200u; ++f) {
        LnvEvent ev;
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_POINTER_WHEEL;
        ev.timestamp_ns = t_ns;
        ev.u.pointer.x = 100.0f;
        ev.u.pointer.y = 100.0f;
        ev.u.pointer.wheel_y = (f < 100u) ? -1.0f : 1.0f;
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
        wx_step(ui, 400.0f, 300.0f, t_ns);
        t_ns += 16000000LL;
    }
    LNV_CHECK_EQ_U64(stats.allocs - a0, 0u);
    LNV_CHECK_EQ_U64(stats.reallocs - r0, 0u);
    LNV_CHECK(ds.created < 64u);
    LNV_CHECK(ds.bound > 200u);

    LNV_CHECK_OK(lnv_list_view_set_model(ui, lv, NULL));
    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
    LNV_CHECK_EQ_INT(stats.live_bytes, 0);
}

/* ==== Test 3: Tier 2 Text-Row Bounded Live Bytes Across 10,000-Row Back-and-Forth Scroll ===== */

static void test_list_view_tier2_text_rows_no_growth(void)
{
    WxAllocStats stats;
    LnvAllocator alloc;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvTextEngine *te = NULL;
    LnvFontCollection *fc = NULL;
    uint8_t *ttf = NULL;
    size_t ttf_sz = 0u;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvUi *ui = NULL;
    LnvNode lv = {0u};
    WxListModel lm;
    WxDelegateStats ds;
    LnvListViewDelegate del = lnv_list_view_delegate_default();
    uint32_t row;
    int64_t t_ns = 16000000LL;
    int64_t live_after_pass1 = 0, live_after_pass2 = 0;

    memset(&stats, 0, sizeof(stats));
    alloc = lnv_allocator_init();
    alloc.alloc = wx_alloc;
    alloc.realloc = wx_realloc;
    alloc.free = wx_free;
    alloc.user = &stats;
    cd.allocator = &alloc;

    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &te) == LNV_OK);
    ttf = lnv_build_synth_multiscript_ttf("ListTestFont", &ttf_sz);
    LNV_REQUIRE(ttf != NULL && ttf_sz > 0u);
    {
        LnvFontSource src;
        LnvFontCollectionDesc fcd;
        memset(&src, 0, sizeof(src));
        memset(&fcd, 0, sizeof(fcd));
        src.data = ttf;
        src.data_size = ttf_sz;
        fcd.size = (uint32_t)sizeof(fcd);
        fcd.sources = &src;
        fcd.source_count = 1u;
        fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
        LNV_REQUIRE(lnv_font_collection_create(te, &fcd, &fc) == LNV_OK);
    }

    ud.text = te;
    ud.fonts = fc;
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED));

    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_LIST_VIEW, &lv));
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), lv));
    LNV_CHECK_OK(lnv_node_set_float(ui, lv, LNV_PROP_ITEM_EXTENT, 28.0f));
    LNV_CHECK_OK(lnv_node_set_float(ui, lv, LNV_PROP_OVERSCAN, 60.0f));

    memset(&lm, 0, sizeof(lm));
    lm.base.vtbl = &g_wx_lm_vtbl_with_lookup;
    lm.count = 10000u;
    memset(&ds, 0, sizeof(ds));
    del.create_item = wx_del_text_create;
    del.bind_item = wx_del_text_bind;
    del.user = &ds;

    LNV_CHECK_OK(lnv_list_view_set_delegate(ui, lv, &del));
    LNV_CHECK_OK(lnv_list_view_set_model(ui, lv, &lm.base));
    wx_step(ui, 400.0f, 280.0f, t_ns);
    t_ns += 16000000LL;

    /* Pass 1: scroll through 10,000 rows forward and back to 0 to warm string/layout pools. */
    for (row = 0u; row < 10000u; row += 100u) {
        LNV_CHECK_OK(lnv_list_view_scroll_to_index(ui, lv, row, LNV_LIST_SCROLL_START, false));
        wx_step(ui, 400.0f, 280.0f, t_ns);
        t_ns += 16000000LL;
    }
    LNV_CHECK_OK(lnv_list_view_scroll_to_index(ui, lv, 0u, LNV_LIST_SCROLL_START, false));
    wx_step(ui, 400.0f, 280.0f, t_ns);
    t_ns += 16000000LL;
    live_after_pass1 = stats.live_bytes;

    /* Pass 2: repeat full 10,000-row round-trip -> live active bytes must NOT grow! */
    for (row = 0u; row < 10000u; row += 100u) {
        LNV_CHECK_OK(lnv_list_view_scroll_to_index(ui, lv, row, LNV_LIST_SCROLL_START, false));
        wx_step(ui, 400.0f, 280.0f, t_ns);
        t_ns += 16000000LL;
    }
    for (row = 9900u; row > 0u; row -= 100u) {
        LNV_CHECK_OK(lnv_list_view_scroll_to_index(ui, lv, row, LNV_LIST_SCROLL_START, false));
        wx_step(ui, 400.0f, 280.0f, t_ns);
        t_ns += 16000000LL;
    }
    LNV_CHECK_OK(lnv_list_view_scroll_to_index(ui, lv, 0u, LNV_LIST_SCROLL_START, false));
    wx_step(ui, 400.0f, 280.0f, t_ns);
    live_after_pass2 = stats.live_bytes;

    /* Allow small constant tolerance for string-pool hash bucket steady-state, zero per-row leak. */
    LNV_CHECK(live_after_pass2 <= live_after_pass1 + 4096);
    LNV_CHECK(ds.created < 64u);

    LNV_CHECK_OK(lnv_list_view_set_model(ui, lv, NULL));
    lnv_ui_destroy(ui);
    lnv_font_collection_release(fc);
    lnv_text_engine_destroy(te);
    lnv_context_destroy(ctx);
    free(ttf);
    LNV_CHECK_EQ_INT(stats.live_bytes, 0);
}

/* ==== Test 4: 1,000,000 Rows (Fixed-Extent O(1) & Variable-Extent Fenwick Tree) ============== */

static void test_list_view_one_million_fixed_and_variable(void)
{
    WxAllocStats stats;
    LnvAllocator alloc;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode lv = {0u};
    WxListModel lm;
    WxDelegateStats ds;
    LnvListViewDelegate del = lnv_list_view_delegate_default();
    int64_t fixed_live_bytes, var_live_bytes;
    LnvValue off_v;

    memset(&stats, 0, sizeof(stats));
    alloc = lnv_allocator_init();
    alloc.alloc = wx_alloc;
    alloc.realloc = wx_realloc;
    alloc.free = wx_free;
    alloc.user = &stats;
    cd.allocator = &alloc;

    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED));

    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_LIST_VIEW, &lv));
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), lv));

    memset(&lm, 0, sizeof(lm));
    lm.base.vtbl = &g_wx_lm_vtbl_with_lookup;
    lm.count = 1000000u;
    memset(&ds, 0, sizeof(ds));
    del.create_item = wx_del_notext_create;
    del.bind_item = wx_del_notext_bind;
    del.unbind_item = wx_del_notext_unbind;
    del.user = &ds;

    /* A. Fixed extent (1,000,000 rows x 28 dp): ZERO per-row array -> tiny memory! */
    LNV_CHECK_OK(lnv_node_set_float(ui, lv, LNV_PROP_ITEM_EXTENT, 28.0f));
    LNV_CHECK_OK(lnv_list_view_set_delegate(ui, lv, &del));
    LNV_CHECK_OK(lnv_list_view_set_model(ui, lv, &lm.base));
    wx_step(ui, 400.0f, 300.0f, 16000000LL);
    LNV_CHECK_OK(lnv_list_view_scroll_to_index(ui, lv, 999999u, LNV_LIST_SCROLL_END, false));
    wx_step(ui, 400.0f, 300.0f, 32000000LL);
    fixed_live_bytes = stats.live_bytes;
    LNV_CHECK(fixed_live_bytes < 512 * 1024); /* < 512 KiB for 1,000,000 fixed-extent rows! */
    LNV_CHECK(lnv_node_child_count(ui, lv) > 0u && lnv_node_child_count(ui, lv) < 64u);
    LNV_CHECK_OK(lnv_node_get(ui, lv, LNV_PROP_SCROLL_OFFSET, &off_v));
    LNV_CHECK(off_v.type == LNV_VALUE_POINT && off_v.u.vec2.y > 27000000.0f);

    /* B. Variable extent (1,000,000 rows, Fenwick tree): ~8 MB for 1M floats x 2. */
    ds.variable_heights = true;
    LNV_CHECK_OK(lnv_node_set_float(ui, lv, LNV_PROP_ITEM_EXTENT, 0.0f));
    LNV_CHECK_OK(lnv_node_set_float(ui, lv, LNV_PROP_ESTIMATED_ITEM_EXTENT, 32.0f));
    LNV_CHECK_OK(lnv_list_view_scroll_to_index(ui, lv, 0u, LNV_LIST_SCROLL_START, false));
    wx_step(ui, 400.0f, 300.0f, 48000000LL);
    LNV_CHECK_OK(lnv_list_view_scroll_to_index(ui, lv, 500000u, LNV_LIST_SCROLL_CENTER, false));
    wx_step(ui, 400.0f, 300.0f, 64000000LL);
    LNV_CHECK_OK(lnv_list_view_scroll_to_index(ui, lv, 999999u, LNV_LIST_SCROLL_END, false));
    wx_step(ui, 400.0f, 300.0f, 80000000LL);
    var_live_bytes = stats.live_bytes;
    LNV_CHECK(var_live_bytes > 7 * 1024 * 1024 && var_live_bytes < 12 * 1024 * 1024);
    LNV_CHECK(lnv_node_child_count(ui, lv) > 0u && lnv_node_child_count(ui, lv) < 64u);

    LNV_CHECK_OK(lnv_list_view_set_model(ui, lv, NULL));
    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
    LNV_CHECK_EQ_INT(stats.live_bytes, 0);
}

/* ==== Test 5: RESET (With & Without index_of_key), Scroll Anchoring & Selection ============== */

static void wx_sel_cb(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    (*(uint32_t *)user)++;
}

static void wx_act_cb(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    const LnvListItemEventArgs *a = (const LnvListItemEventArgs *)ev->args;
    LNV_UNUSED(ui);
    if (a != NULL) *(uint32_t *)user = a->index;
}

static void test_list_view_reset_anchoring_selection_and_keys(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode lv = {0u};
    WxListModel lm;
    WxDelegateStats ds;
    LnvListViewDelegate del = lnv_list_view_delegate_default();
    uint32_t sel_events = 0u, activated_idx = LNV_LIST_NO_INDEX;
    uint32_t sel_in[2] = {2u, 5u};
    uint32_t sel_out[8];
    LnvValue off_before, off_after;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED));

    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_LIST_VIEW, &lv));
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), lv));
    LNV_CHECK_OK(lnv_node_set_float(ui, lv, LNV_PROP_ITEM_EXTENT, 30.0f));
    LNV_CHECK_OK(lnv_node_set_enum(ui, lv, LNV_PROP_SELECTION_MODE, 2u)); /* multiple */
    LNV_CHECK_OK(lnv_node_on(ui, lv, LNV_UI_EVENT_SELECTION_CHANGE, 0u, wx_sel_cb, &sel_events, NULL));
    LNV_CHECK_OK(lnv_node_on(ui, lv, LNV_UI_EVENT_ITEM_ACTIVATE, 0u, wx_act_cb, &activated_idx, NULL));

    memset(&lm, 0, sizeof(lm));
    lm.base.vtbl = &g_wx_lm_vtbl_with_lookup;
    lm.count = 100u;
    memset(&ds, 0, sizeof(ds));
    del.create_item = wx_del_notext_create;
    del.bind_item = wx_del_notext_bind;
    del.user = &ds;

    LNV_CHECK_OK(lnv_list_view_set_delegate(ui, lv, &del));
    LNV_CHECK_OK(lnv_list_view_set_model(ui, lv, &lm.base));
    wx_step(ui, 400.0f, 300.0f, 16000000LL);

    /* Select rows 2 and 5, scroll to row 20. */
    LNV_CHECK_OK(lnv_list_view_set_selection(ui, lv, sel_in, 2u));
    LNV_CHECK_EQ_U64(lnv_list_view_selected_count(ui, lv), 2u);
    LNV_CHECK(lnv_list_view_is_selected(ui, lv, 2u));
    LNV_CHECK(lnv_list_view_is_selected(ui, lv, 5u));
    LNV_CHECK_OK(lnv_list_view_scroll_to_index(ui, lv, 20u, LNV_LIST_SCROLL_START, false));
    wx_step(ui, 400.0f, 300.0f, 32000000LL);

    /* A. RESET WITH index_of_key: reverse the 100-row model -> indices 2 & 5 remap to 97 & 94; anchor 20 -> 79! */
    lm.reversed = true;
    wx_lm_notify(&lm, LNV_LIST_CHANGE_RESET, 0u, 0u);
    wx_step(ui, 400.0f, 300.0f, 48000000LL);
    LNV_CHECK_EQ_U64(lnv_list_view_selected_count(ui, lv), 2u);
    LNV_CHECK(lnv_list_view_is_selected(ui, lv, 94u));
    LNV_CHECK(lnv_list_view_is_selected(ui, lv, 97u));
    LNV_CHECK_EQ_U64(lnv_list_view_selected_indices(ui, lv, sel_out, 8u), 2u);
    LNV_CHECK_EQ_U64(sel_out[0], 94u);
    LNV_CHECK_EQ_U64(sel_out[1], 97u);
    LNV_CHECK_OK(lnv_node_get(ui, lv, LNV_PROP_SCROLL_OFFSET, &off_after));
    LNV_CHECK(fabsf(off_after.u.vec2.y - 79.0f * 30.0f) < 1.0f);

    /* B. Scroll anchoring on INSERT above viewport: insert 5 rows at index 0 -> scroll shifts +150 dp! */
    LNV_CHECK_OK(lnv_node_get(ui, lv, LNV_PROP_SCROLL_OFFSET, &off_before));
    lm.count = 105u;
    wx_lm_notify(&lm, LNV_LIST_CHANGE_INSERT, 0u, 5u);
    wx_step(ui, 400.0f, 300.0f, 64000000LL);
    LNV_CHECK_OK(lnv_node_get(ui, lv, LNV_PROP_SCROLL_OFFSET, &off_after));
    LNV_CHECK(fabsf((off_after.u.vec2.y - off_before.u.vec2.y) - 150.0f) < 1.0f);

    /* C. Keyboard navigation + Ctrl+A selects all 105 rows in 1 range + Enter activates focused row. */
    LNV_CHECK_OK(lnv_node_focus(ui, lv, LNV_FOCUS_TAB));
    {
        LnvEvent ke;
        memset(&ke, 0, sizeof(ke));
        ke.type = LNV_EVENT_KEY_DOWN;
        ke.timestamp_ns = 80000000LL;
        ke.u.key.key = (LnvKey)'a';
        ke.u.key.mods = LNV_MOD_CTRL;
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ke));
        wx_step(ui, 400.0f, 300.0f, 80000000LL);
        LNV_CHECK_EQ_U64(lnv_list_view_selected_count(ui, lv), 105u);

        ke.timestamp_ns = 96000000LL;
        ke.u.key.key = LNV_KEY_DOWN;
        ke.u.key.mods = 0u;
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ke));
        ke.timestamp_ns = 97000000LL;
        ke.u.key.key = LNV_KEY_RETURN;
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ke));
        wx_step(ui, 400.0f, 300.0f, 98000000LL);
        LNV_CHECK_EQ_U64(activated_idx, lnv_list_view_focused_index(ui, lv));
    }

    /* D. RESET WITHOUT index_of_key: clears selection, fires onSelectionChange, scrolls back to top (RFC-0014 §2). */
    lm.base.vtbl = &g_wx_lm_vtbl_no_lookup;
    LNV_CHECK_OK(lnv_list_view_set_model(ui, lv, &lm.base));
    wx_step(ui, 400.0f, 300.0f, 112000000LL);
    LNV_CHECK_OK(lnv_list_view_set_selection(ui, lv, sel_in, 1u));
    LNV_CHECK_OK(lnv_list_view_scroll_to_index(ui, lv, 40u, LNV_LIST_SCROLL_START, false));
    wx_step(ui, 400.0f, 300.0f, 128000000LL);
    {
        uint32_t before_ev = sel_events;
        wx_lm_notify(&lm, LNV_LIST_CHANGE_RESET, 0u, 0u);
        wx_step(ui, 400.0f, 300.0f, 144000000LL);
        LNV_CHECK_EQ_U64(lnv_list_view_selected_count(ui, lv), 0u);
        LNV_CHECK_EQ_U64(lnv_list_view_focused_index(ui, lv), LNV_LIST_NO_INDEX);
        LNV_CHECK(sel_events > before_ev);
        LNV_CHECK_OK(lnv_node_get(ui, lv, LNV_PROP_SCROLL_OFFSET, &off_after));
        LNV_CHECK(fabsf(off_after.u.vec2.y) < 0.5f);
    }

    /* Selection mode guards: none -> PRECONDITION, single count>1 -> INVALID_ARGUMENT. */
    LNV_CHECK_OK(lnv_node_set_enum(ui, lv, LNV_PROP_SELECTION_MODE, 0u));
    LNV_CHECK_EQ_INT(lnv_list_view_set_selection(ui, lv, sel_in, 1u), LNV_ERR_PRECONDITION);
    LNV_CHECK_OK(lnv_node_set_enum(ui, lv, LNV_PROP_SELECTION_MODE, 1u));
    LNV_CHECK_EQ_INT(lnv_list_view_set_selection(ui, lv, sel_in, 2u), LNV_ERR_INVALID_ARGUMENT);

    LNV_CHECK_OK(lnv_list_view_set_model(ui, lv, NULL));
    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
}

/* ==== Test 6: SplitView (Length Validation, Drag Zero-Alloc, Collapse, RTL, Keyboard) ======== */

typedef struct WxHostCursor {
    LnvSystemCursor last;
    uint32_t calls;
} WxHostCursor;

static LnvResult wx_set_cursor(void *user, LnvSystemCursor cur)
{
    WxHostCursor *hc = (WxHostCursor *)user;
    hc->last = cur;
    hc->calls++;
    return LNV_OK;
}

static void wx_split_resize_cb(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LNV_UNUSED(ui);
    if (ev->args != NULL) {
        *(LnvSplitResizeEventArgs *)user = *(const LnvSplitResizeEventArgs *)ev->args;
    }
}

static void test_split_view_layout_drag_collapse_rtl_and_keys(void)
{
    WxAllocStats stats;
    LnvAllocator alloc;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvUiHostServices host;
    WxHostCursor hc;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode sv = {0u}, p0 = {0u}, p1 = {0u}, p2 = {0u};
    LnvSplitResizeEventArgs last_rs;
    LnvRect b0, b1, b2;
    uint64_t a0, r0;
    int64_t t_ns = 16000000LL;

    memset(&stats, 0, sizeof(stats));
    alloc = lnv_allocator_init();
    alloc.alloc = wx_alloc;
    alloc.realloc = wx_realloc;
    alloc.free = wx_free;
    alloc.user = &stats;
    cd.allocator = &alloc;

    memset(&hc, 0, sizeof(hc));
    memset(&host, 0, sizeof(host));
    host.size = (uint32_t)sizeof(host);
    host.user = &hc;
    host.set_cursor = wx_set_cursor;
    ud.host = &host;

    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED));

    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_SPLIT_VIEW, &sv));
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), sv));
    LNV_CHECK_OK(lnv_node_set_float(ui, sv, LNV_PROP_SPLITTER_THICKNESS, 4.0f));
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_PANEL, &p0));
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_PANEL, &p1));
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_PANEL, &p2));

    /* Length validation on SplitView.minSize / maxSize (RFC-0014 §4.1). */
    LNV_CHECK_EQ_INT(lnv_node_set_length(ui, p0, LNV_PROP_SPLIT_VIEW_MIN_SIZE, lnv_length_fill(1.0f)), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_node_set_length(ui, p0, LNV_PROP_SPLIT_VIEW_MIN_SIZE, lnv_length_auto()), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_node_set_length(ui, p0, LNV_PROP_SPLIT_VIEW_MAX_SIZE, lnv_length_fill(1.0f)), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_OK(lnv_node_set_length(ui, p0, LNV_PROP_SPLIT_VIEW_MIN_SIZE, lnv_length_dp(80.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, p0, LNV_PROP_SPLIT_VIEW_MAX_SIZE, lnv_length_auto()));
    LNV_CHECK_OK(lnv_node_set_length(ui, p0, LNV_PROP_SPLIT_VIEW_SIZE, lnv_length_dp(150.0f)));
    LNV_CHECK_OK(lnv_node_set_bool(ui, p0, LNV_PROP_SPLIT_VIEW_COLLAPSIBLE, true));

    LNV_CHECK_OK(lnv_node_set_length(ui, p1, LNV_PROP_SPLIT_VIEW_SIZE, lnv_length_fill(1.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, p2, LNV_PROP_SPLIT_VIEW_SIZE, lnv_length_fill(2.0f)));
    LNV_CHECK_OK(lnv_node_append(ui, sv, p0));
    LNV_CHECK_OK(lnv_node_append(ui, sv, p1));
    LNV_CHECK_OK(lnv_node_append(ui, sv, p2));

    memset(&last_rs, 0, sizeof(last_rs));
    LNV_CHECK_OK(lnv_node_on(ui, sv, LNV_UI_EVENT_RESIZE, 0u, wx_split_resize_cb, &last_rs, NULL));

    /* Width = 608 -> 2 splitters (8 dp) -> 600 dp avail: p0=150, p1=150 (1/3 of 450), p2=300 (2/3 of 450). */
    wx_step(ui, 608.0f, 300.0f, t_ns);
    t_ns += 16000000LL;
    b0 = lnv_node_bounds(ui, p0);
    b1 = lnv_node_bounds(ui, p1);
    b2 = lnv_node_bounds(ui, p2);
    LNV_CHECK(fabsf(b0.w - 150.0f) < 1.0f);
    LNV_CHECK(fabsf(b1.w - 150.0f) < 1.0f);
    LNV_CHECK(fabsf(b2.w - 300.0f) < 1.0f);

    /* Hover splitter 0 (x=152) -> resize cursor set; warm up drag once then verify 0 steady-state allocs! */
    {
        LnvEvent ev;
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_POINTER_MOVE;
        ev.timestamp_ns = t_ns;
        ev.u.pointer.x = 152.0f;
        ev.u.pointer.y = 100.0f;
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
        wx_step(ui, 608.0f, 300.0f, t_ns);
        t_ns += 16000000LL;
        LNV_CHECK_EQ_U64(hc.last, LNV_CURSOR_RESIZE_EW);

        ev.type = LNV_EVENT_POINTER_DOWN;
        ev.timestamp_ns = t_ns;
        ev.u.pointer.button = LNV_BUTTON_LEFT;
        ev.u.pointer.buttons = LNV_BUTTON_MASK(LNV_BUTTON_LEFT);
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
        wx_step(ui, 608.0f, 300.0f, t_ns);
        t_ns += 16000000LL;

        /* Warm first drag move (ensures p0/p1 SplitView.size own slot exists). */
        ev.type = LNV_EVENT_POINTER_MOVE;
        ev.timestamp_ns = t_ns;
        ev.u.pointer.x = 162.0f;
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
        wx_step(ui, 608.0f, 300.0f, t_ns);
        t_ns += 16000000LL;

        /* Steady-state drag: 20 moves -> STRICTLY 0 heap allocations! */
        a0 = stats.allocs;
        r0 = stats.reallocs;
        {
            int k;
            for (k = 0; k < 20; ++k) {
                ev.timestamp_ns = t_ns;
                ev.u.pointer.x = 162.0f + (float)(k + 1) * 2.0f;
                LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
                wx_step(ui, 608.0f, 300.0f, t_ns);
                t_ns += 16000000LL;
            }
        }
        LNV_CHECK_EQ_U64(stats.allocs - a0, 0u);
        LNV_CHECK_EQ_U64(stats.reallocs - r0, 0u);

        ev.type = LNV_EVENT_POINTER_UP;
        ev.timestamp_ns = t_ns;
        ev.u.pointer.button = LNV_BUTTON_LEFT;
        ev.u.pointer.buttons = 0u;
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
        wx_step(ui, 608.0f, 300.0f, t_ns);
        t_ns += 16000000LL;
    }
    b0 = lnv_node_bounds(ui, p0);
    b1 = lnv_node_bounds(ui, p1);
    b2 = lnv_node_bounds(ui, p2);
    LNV_CHECK(fabsf(b0.w - 200.0f) < 2.0f);
    LNV_CHECK(fabsf(b1.w - 100.0f) < 2.0f);
    LNV_CHECK(fabsf(b2.w - 300.0f) < 2.0f);
    LNV_CHECK(fabsf(last_rs.before_size - 200.0f) < 2.0f);

    /* Same-drag collapse and reverse-drag automatic expand (RFC-0014 §4.2, PR #107 #10). */
    {
        LnvEvent ev;
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_POINTER_DOWN;
        ev.timestamp_ns = t_ns;
        ev.u.pointer.x = 202.0f;
        ev.u.pointer.y = 100.0f;
        ev.u.pointer.button = LNV_BUTTON_LEFT;
        ev.u.pointer.buttons = LNV_BUTTON_MASK(LNV_BUTTON_LEFT);
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
        wx_step(ui, 608.0f, 300.0f, t_ns);
        t_ns += 16000000LL;

        /* Drag past 50% minSize (80 * 0.5 = 40) -> collapses p0. */
        ev.type = LNV_EVENT_POINTER_MOVE;
        ev.timestamp_ns = t_ns;
        ev.u.pointer.x = 20.0f;
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
        wx_step(ui, 608.0f, 300.0f, t_ns);
        t_ns += 16000000LL;
        LNV_CHECK(lnv_node_get_bool(ui, p0, LNV_PROP_SPLIT_VIEW_COLLAPSED));
        LNV_CHECK(lnv_node_bounds(ui, p0).w < 0.5f);

        /* Without releasing, drag back past threshold -> auto-expands p0! */
        ev.timestamp_ns = t_ns;
        ev.u.pointer.x = 120.0f;
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
        wx_step(ui, 608.0f, 300.0f, t_ns);
        t_ns += 16000000LL;
        LNV_CHECK(!lnv_node_get_bool(ui, p0, LNV_PROP_SPLIT_VIEW_COLLAPSED));
        LNV_CHECK(fabsf(lnv_node_bounds(ui, p0).w - 118.0f) < 3.0f);

        /* Return to 200 and release for subsequent tests. */
        ev.timestamp_ns = t_ns;
        ev.u.pointer.x = 202.0f;
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
        ev.type = LNV_EVENT_POINTER_UP;
        ev.timestamp_ns = t_ns + 1000000LL;
        ev.u.pointer.buttons = 0u;
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
        wx_step(ui, 608.0f, 300.0f, t_ns + 1000000LL);
        t_ns += 16000000LL;
    }

    /* Non-live resize: drag does not relayout until POINTER_UP. */
    LNV_CHECK_OK(lnv_node_set_bool(ui, sv, LNV_PROP_LIVE_RESIZE, false));
    {
        LnvEvent ev;
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_POINTER_DOWN;
        ev.timestamp_ns = t_ns;
        ev.u.pointer.x = 202.0f;
        ev.u.pointer.y = 100.0f;
        ev.u.pointer.button = LNV_BUTTON_LEFT;
        ev.u.pointer.buttons = LNV_BUTTON_MASK(LNV_BUTTON_LEFT);
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
        ev.type = LNV_EVENT_POINTER_MOVE;
        ev.timestamp_ns = t_ns + 1000000LL;
        ev.u.pointer.x = 182.0f;
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
        wx_step(ui, 608.0f, 300.0f, t_ns + 2000000LL);
        LNV_CHECK(fabsf(lnv_node_bounds(ui, p0).w - 200.0f) < 2.0f); /* unchanged during drag! */

        ev.type = LNV_EVENT_POINTER_UP;
        ev.timestamp_ns = t_ns + 16000000LL;
        ev.u.pointer.buttons = 0u;
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
        wx_step(ui, 608.0f, 300.0f, t_ns + 16000000LL);
        t_ns += 32000000LL;
        LNV_CHECK(fabsf(lnv_node_bounds(ui, p0).w - 180.0f) < 2.0f); /* applied on release! */
    }

    /* Keyboard Home collapses collapsible p0 (width -> 0), then drag edge splitter back open (PR #107 #10). */
    LNV_CHECK_OK(lnv_node_focus(ui, sv, LNV_FOCUS_TAB));
    {
        LnvEvent ke;
        memset(&ke, 0, sizeof(ke));
        ke.type = LNV_EVENT_KEY_DOWN;
        ke.timestamp_ns = t_ns;
        ke.u.key.key = LNV_KEY_HOME;
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ke));
        wx_step(ui, 608.0f, 300.0f, t_ns);
        t_ns += 16000000LL;
    }
    LNV_CHECK(lnv_node_get_bool(ui, p0, LNV_PROP_SPLIT_VIEW_COLLAPSED));
    LNV_CHECK(lnv_node_bounds(ui, p0).w < 0.5f);

    /* Grab edge splitter 0 (at x=2) and drag right past threshold -> expands collapsed p0! */
    LNV_CHECK_OK(lnv_node_set_bool(ui, sv, LNV_PROP_LIVE_RESIZE, true));
    {
        LnvEvent ev;
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_POINTER_DOWN;
        ev.timestamp_ns = t_ns;
        ev.u.pointer.x = 2.0f;
        ev.u.pointer.y = 100.0f;
        ev.u.pointer.button = LNV_BUTTON_LEFT;
        ev.u.pointer.buttons = LNV_BUTTON_MASK(LNV_BUTTON_LEFT);
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
        ev.type = LNV_EVENT_POINTER_MOVE;
        ev.timestamp_ns = t_ns + 1000000LL;
        ev.u.pointer.x = 102.0f;
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
        ev.type = LNV_EVENT_POINTER_UP;
        ev.timestamp_ns = t_ns + 2000000LL;
        ev.u.pointer.buttons = 0u;
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
        wx_step(ui, 608.0f, 300.0f, t_ns + 2000000LL);
        t_ns += 16000000LL;
    }
    LNV_CHECK(!lnv_node_get_bool(ui, p0, LNV_PROP_SPLIT_VIEW_COLLAPSED));
    LNV_CHECK(fabsf(lnv_node_bounds(ui, p0).w - 100.0f) < 3.0f);

    /* Tab traverses from splitter 0 to splitter 1, then Right resizes p1/p2 while leaving p0 untouched (PR #107 #11). */
    {
        float p0_before = lnv_node_bounds(ui, p0).w;
        float p1_before = lnv_node_bounds(ui, p1).w;
        float p2_before = lnv_node_bounds(ui, p2).w;
        LnvEvent ke;
        LNV_CHECK_OK(lnv_node_focus(ui, sv, LNV_FOCUS_TAB));
        memset(&ke, 0, sizeof(ke));
        ke.type = LNV_EVENT_KEY_DOWN;
        ke.timestamp_ns = t_ns;
        ke.u.key.key = LNV_KEY_TAB;
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ke));
        ke.timestamp_ns = t_ns + 1000000LL;
        ke.u.key.key = LNV_KEY_RIGHT;
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ke));
        wx_step(ui, 608.0f, 300.0f, t_ns + 2000000LL);
        t_ns += 16000000LL;
        LNV_CHECK(fabsf(lnv_node_bounds(ui, p0).w - p0_before) < 1.5f);
        LNV_CHECK(fabsf((lnv_node_bounds(ui, p1).w - p1_before) - 10.0f) < 2.0f);
        LNV_CHECK(fabsf((p2_before - lnv_node_bounds(ui, p2).w) - 10.0f) < 2.0f);
    }

    LNV_CHECK_OK(lnv_node_set_enum(ui, sv, LNV_PROP_DIRECTION, 2u)); /* RTL */
    wx_step(ui, 608.0f, 300.0f, t_ns);
    b0 = lnv_node_bounds(ui, p0);
    b2 = lnv_node_bounds(ui, p2);
    LNV_CHECK(b0.x > b2.x); /* p0 mirrored to right edge! */

    /* Nested SplitView inside p2 (regression: inner SplitView must safely grow ui->split_scratch without invalidating outer!). */
    {
        LnvNode inner_sv = {0u}, ip0 = {0u}, ip1 = {0u};
        LnvRect ib0, ib1;
        LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_SPLIT_VIEW, &inner_sv));
        LNV_CHECK_OK(lnv_node_set_enum(ui, inner_sv, LNV_PROP_ORIENTATION, 1u)); /* vertical */
        LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_PANEL, &ip0));
        LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_PANEL, &ip1));
        LNV_CHECK_OK(lnv_node_append(ui, inner_sv, ip0));
        LNV_CHECK_OK(lnv_node_append(ui, inner_sv, ip1));
        LNV_CHECK_OK(lnv_node_append(ui, p2, inner_sv));
        t_ns += 16000000LL;
        wx_step(ui, 608.0f, 300.0f, t_ns);
        ib0 = lnv_node_bounds(ui, ip0);
        ib1 = lnv_node_bounds(ui, ip1);
        LNV_CHECK(ib0.h > 100.0f && ib1.h > 100.0f && ib1.y > ib0.y);
    }

    /* Verify LNV_POPUP_SCRIM flag is accepted cleanly by lnv_ui_open_popup (RFC-0014 §6). */
    {
        LnvNode pop = {0u};
        LnvPopupDesc pd = lnv_popup_desc_default();
        LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_PANEL, &pop));
        pd.content = pop;
        pd.placement = LNV_POPUP_CENTER;
        pd.flags = LNV_POPUP_MODAL | LNV_POPUP_SCRIM;
        LNV_CHECK_OK(lnv_ui_open_popup(ui, &pd));
        lnv_ui_close_popup(ui, pop);
        lnv_node_destroy(ui, pop);
    }

    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
    LNV_CHECK_EQ_INT(stats.live_bytes, 0);
}

/* ==== Test 7: MOVE, Immediate Index Sync, Multi-Change Keys, Semantics, DOM Order & Var Anchor */

typedef struct WxArrModel {
    LnvListModel base;
    uint64_t keys[512];
    uint32_t count;
    LnvListModelChangedFn cb;
    void *cb_user;
} WxArrModel;

static uint32_t wx_am_count(const LnvListModel *m) { return ((const WxArrModel *)m)->count; }
static uint64_t wx_am_key(const LnvListModel *m, uint32_t idx)
{
    const WxArrModel *am = (const WxArrModel *)m;
    return idx < am->count ? am->keys[idx] : 0u;
}
static uint32_t wx_am_index_of_key(const LnvListModel *m, uint64_t key)
{
    const WxArrModel *am = (const WxArrModel *)m;
    uint32_t i;
    for (i = 0u; i < am->count; ++i) {
        if (am->keys[i] == key) return i;
    }
    return LNV_LIST_NO_INDEX;
}
static LnvResult wx_am_subscribe(LnvListModel *m, LnvListModelChangedFn cb, void *user, uint64_t *out_tok)
{
    WxArrModel *am = (WxArrModel *)m;
    am->cb = cb;
    am->cb_user = user;
    if (out_tok != NULL) *out_tok = 1u;
    return LNV_OK;
}
static void wx_am_unsubscribe(LnvListModel *m, uint64_t tok)
{
    WxArrModel *am = (WxArrModel *)m;
    LNV_UNUSED(tok);
    am->cb = NULL;
    am->cb_user = NULL;
}

static const LnvListModelVtbl g_wx_am_vtbl_with_lookup = {
    (uint32_t)sizeof(LnvListModelVtbl), wx_am_count, wx_am_key, NULL, wx_am_index_of_key, wx_am_subscribe, wx_am_unsubscribe,
};
static const LnvListModelVtbl g_wx_am_vtbl_no_lookup = {
    (uint32_t)sizeof(LnvListModelVtbl), wx_am_count, wx_am_key, NULL, NULL, wx_am_subscribe, wx_am_unsubscribe,
};

static void wx_am_move(WxArrModel *am, uint32_t from, uint32_t cnt, uint32_t to)
{
    uint64_t tmp[64];
    LnvListChange ch;
    memcpy(tmp, &am->keys[from], (size_t)cnt * sizeof(uint64_t));
    if (to > from) {
        memmove(&am->keys[from], &am->keys[from + cnt], (size_t)(to - from) * sizeof(uint64_t));
    } else if (to < from) {
        memmove(&am->keys[to + cnt], &am->keys[to], (size_t)(from - to) * sizeof(uint64_t));
    }
    memcpy(&am->keys[to], tmp, (size_t)cnt * sizeof(uint64_t));
    memset(&ch, 0, sizeof(ch));
    ch.kind = LNV_LIST_CHANGE_MOVE;
    ch.index = from;
    ch.count = cnt;
    ch.to_index = to;
    if (am->cb != NULL) am->cb(am->cb_user, &ch);
}

static void wx_del_tall60_bind(LnvUi *ui, LnvNode item, const LnvListModel *m, uint32_t index, void *user)
{
    LNV_UNUSED(m);
    LNV_UNUSED(index);
    LNV_UNUSED(user);
    (void)lnv_node_set_length(ui, item, LNV_PROP_HEIGHT, lnv_length_dp(60.0f));
}

static void test_list_view_move_immediate_semantics_and_var_anchor(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode lv = {0u};
    WxArrModel am;
    WxDelegateStats ds;
    LnvListViewDelegate del = lnv_list_view_delegate_default();
    uint32_t i;
    int64_t t_ns = 16000000LL;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED));
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_LIST_VIEW, &lv));
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), lv));
    LNV_CHECK_OK(lnv_node_set_float(ui, lv, LNV_PROP_ITEM_EXTENT, 30.0f));
    LNV_CHECK_OK(lnv_node_set_enum(ui, lv, LNV_PROP_SELECTION_MODE, 2u));

    memset(&ds, 0, sizeof(ds));
    del.create_item = wx_del_notext_create;
    del.bind_item = wx_del_notext_bind;
    del.user = &ds;
    LNV_CHECK_OK(lnv_list_view_set_delegate(ui, lv, &del));

    /* A. MOVE with AND without index_of_key: preserves selection, focus, and scroll anchor (PR #107 #1). */
    for (i = 0u; i < 2u; ++i) {
        uint32_t k, sel_in[2] = {2u, 3u};
        LnvValue off_before, off_after;
        memset(&am, 0, sizeof(am));
        am.base.vtbl = (i == 0u) ? &g_wx_am_vtbl_with_lookup : &g_wx_am_vtbl_no_lookup;
        am.count = 100u;
        for (k = 0u; k < am.count; ++k) am.keys[k] = (uint64_t)(k + 1000u);

        LNV_CHECK_OK(lnv_list_view_set_model(ui, lv, &am.base));
        wx_step(ui, 400.0f, 300.0f, t_ns);
        t_ns += 16000000LL;

        LNV_CHECK_OK(lnv_list_view_set_selection(ui, lv, sel_in, 2u));
        LNV_CHECK_OK(lnv_list_view_scroll_to_index(ui, lv, 20u, LNV_LIST_SCROLL_START, false));
        wx_step(ui, 400.0f, 300.0f, t_ns);
        t_ns += 16000000LL;
        LNV_CHECK_OK(lnv_node_get(ui, lv, LNV_PROP_SCROLL_OFFSET, &off_before));

        /* Move [2, 3] to index 8 -> selected rows must remap to [8, 9], scroll anchor must NOT reset to 0! */
        wx_am_move(&am, 2u, 2u, 8u);
        LNV_CHECK_EQ_U64(lnv_list_view_selected_count(ui, lv), 2u);
        LNV_CHECK(lnv_list_view_is_selected(ui, lv, 8u));
        LNV_CHECK(lnv_list_view_is_selected(ui, lv, 9u));
        wx_step(ui, 400.0f, 300.0f, t_ns);
        t_ns += 16000000LL;
        LNV_CHECK_OK(lnv_node_get(ui, lv, LNV_PROP_SCROLL_OFFSET, &off_after));
        LNV_CHECK(fabsf(off_after.u.vec2.y - off_before.u.vec2.y) < 1.0f);

        /* Move [8, 9] backward to index 1 -> selected rows remap to [1, 2]. */
        wx_am_move(&am, 8u, 2u, 1u);
        LNV_CHECK_EQ_U64(lnv_list_view_selected_count(ui, lv), 2u);
        LNV_CHECK(lnv_list_view_is_selected(ui, lv, 1u));
        LNV_CHECK(lnv_list_view_is_selected(ui, lv, 2u));
        wx_step(ui, 400.0f, 300.0f, t_ns);
        t_ns += 16000000LL;
    }

    /* B. Immediate index sync on INSERT / REMOVE and multi-change key accuracy before RESET (PR #107 #2 & #3). */
    {
        uint32_t k, sel_one;
        LnvListChange ch;
        memset(&am, 0, sizeof(am));
        am.base.vtbl = &g_wx_am_vtbl_with_lookup;
        am.count = 100u;
        for (k = 0u; k < am.count; ++k) am.keys[k] = (uint64_t)(k + 2000u);
        LNV_CHECK_OK(lnv_list_view_set_model(ui, lv, &am.base));
        wx_step(ui, 400.0f, 300.0f, t_ns);
        t_ns += 16000000LL;

        /* Notify INSERT(100, 1) -> immediately set_selection({100}) BEFORE lnv_ui_update must succeed! */
        am.keys[100] = 9999u;
        am.count = 101u;
        memset(&ch, 0, sizeof(ch));
        ch.kind = LNV_LIST_CHANGE_INSERT;
        ch.index = 100u;
        ch.count = 1u;
        am.cb(am.cb_user, &ch);
        sel_one = 100u;
        LNV_CHECK_OK(lnv_list_view_set_selection(ui, lv, &sel_one, 1u));
        LNV_CHECK(lnv_list_view_is_selected(ui, lv, 100u));

        /* Notify REMOVE(0, 1) -> immediately select new index 5 -> after update, selection MUST stay 5 (not 4)! */
        memmove(&am.keys[0], &am.keys[1], 100u * sizeof(uint64_t));
        am.count = 100u;
        ch.kind = LNV_LIST_CHANGE_REMOVE;
        ch.index = 0u;
        ch.count = 1u;
        am.cb(am.cb_user, &ch);
        sel_one = 5u;
        LNV_CHECK_OK(lnv_list_view_set_selection(ui, lv, &sel_one, 1u));
        wx_step(ui, 400.0f, 300.0f, t_ns);
        t_ns += 16000000LL;
        LNV_CHECK_EQ_U64(lnv_list_view_selected_count(ui, lv), 1u);
        LNV_CHECK(lnv_list_view_is_selected(ui, lv, 5u));

        /* Same-frame REMOVE(5, 1) + INSERT(0, 1) then RESET (reverse): selected key must map accurately! */
        {
            uint32_t s2[2] = {5u, 7u};
            uint64_t kept_key = am.keys[7];
            LNV_CHECK_OK(lnv_list_view_set_selection(ui, lv, s2, 2u));

            /* Remove index 5 (selected) -> only kept_key (now at index 6) remains selected. */
            memmove(&am.keys[5], &am.keys[6], (size_t)(am.count - 6u) * sizeof(uint64_t));
            am.count--;
            ch.kind = LNV_LIST_CHANGE_REMOVE;
            ch.index = 5u;
            ch.count = 1u;
            am.cb(am.cb_user, &ch);

            /* Insert new row at 0 in the SAME frame -> kept_key moves to index 7. */
            memmove(&am.keys[1], &am.keys[0], (size_t)am.count * sizeof(uint64_t));
            am.keys[0] = 8888u;
            am.count++;
            ch.kind = LNV_LIST_CHANGE_INSERT;
            ch.index = 0u;
            ch.count = 1u;
            am.cb(am.cb_user, &ch);

            /* Reverse model + RESET -> kept_key moves to (count - 1 - 7) = 92! */
            for (k = 0u; k < am.count / 2u; ++k) {
                uint64_t tmp = am.keys[k];
                am.keys[k] = am.keys[am.count - 1u - k];
                am.keys[am.count - 1u - k] = tmp;
            }
            ch.kind = LNV_LIST_CHANGE_RESET;
            ch.index = 0u;
            ch.count = 0u;
            am.cb(am.cb_user, &ch);
            wx_step(ui, 400.0f, 300.0f, t_ns);
            t_ns += 16000000LL;
            LNV_CHECK_EQ_U64(lnv_list_view_selected_count(ui, lv), 1u);
            LNV_CHECK(lnv_list_view_is_selected(ui, lv, wx_am_index_of_key(&am.base, kept_key)));
        }
    }

    /* C. Semantics LNV_ROLE_LIST_ITEM + LNV_SEM_STATE_SELECTED & ascending DOM child order on upward scroll (#6, #7). */
    {
        LnvNode sem_children[64];
        uint32_t sc, s0 = 10u;
        LnvNode ch_h;
        float prev_y = -1e9f;
        uint32_t seen_selected = 0u;

        LNV_CHECK_OK(lnv_list_view_set_selection(ui, lv, &s0, 1u));
        LNV_CHECK_OK(lnv_list_view_scroll_to_index(ui, lv, 30u, LNV_LIST_SCROLL_START, false));
        wx_step(ui, 400.0f, 300.0f, t_ns);
        t_ns += 16000000LL;
        /* Scroll UP to row 8 so new top rows are inserted above existing realized rows. */
        LNV_CHECK_OK(lnv_list_view_scroll_to_index(ui, lv, 8u, LNV_LIST_SCROLL_START, false));
        wx_step(ui, 400.0f, 300.0f, t_ns);
        t_ns += 16000000LL;

        sc = lnv_ui_semantic_children(ui, lv, sem_children, 64u);
        LNV_CHECK(sc > 0u);
        for (i = 0u; i < sc && i < 64u; ++i) {
            LnvSemantics sem;
            LNV_CHECK_OK(lnv_ui_semantics(ui, sem_children[i], &sem));
            LNV_CHECK_EQ_U64(sem.role, LNV_ROLE_LIST_ITEM);
            if ((sem.states & LNV_SEM_STATE_SELECTED) != 0u) seen_selected++;
        }
        LNV_CHECK_EQ_U64(seen_selected, 1u);

        ch_h = lnv_node_first_child(ui, lv);
        while (ch_h.id != 0u) {
            LnvRect b = lnv_node_bounds(ui, ch_h);
            LNV_CHECK(b.y > prev_y);
            prev_y = b.y;
            ch_h = lnv_node_next_sibling(ui, ch_h);
        }
    }

    /* D. >4096 selection cap on RESET degrades cleanly to primary row (KI-049, PR #107 #4). */
    {
        WxListModel big_m;
        uint32_t all_cnt;
        LnvEvent ke;
        memset(&big_m, 0, sizeof(big_m));
        big_m.base.vtbl = &g_wx_lm_vtbl_with_lookup;
        big_m.count = 5000u;
        LNV_CHECK_OK(lnv_list_view_set_model(ui, lv, &big_m.base));
        wx_step(ui, 400.0f, 300.0f, t_ns);
        t_ns += 16000000LL;
        LNV_CHECK_OK(lnv_node_focus(ui, lv, LNV_FOCUS_TAB));
        memset(&ke, 0, sizeof(ke));
        ke.type = LNV_EVENT_KEY_DOWN;
        ke.timestamp_ns = t_ns;
        ke.u.key.key = (LnvKey)'a';
        ke.u.key.mods = LNV_MOD_CTRL;
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ke));
        wx_step(ui, 400.0f, 300.0f, t_ns);
        t_ns += 16000000LL;
        all_cnt = lnv_list_view_selected_count(ui, lv);
        LNV_CHECK_EQ_U64(all_cnt, 5000u);
        big_m.reversed = true;
        wx_lm_notify(&big_m, LNV_LIST_CHANGE_RESET, 0u, 0u);
        wx_step(ui, 400.0f, 300.0f, t_ns);
        t_ns += 16000000LL;
        LNV_CHECK(lnv_list_view_selected_count(ui, lv) <= 1u);
        LNV_CHECK_OK(lnv_list_view_set_model(ui, lv, NULL));
    }

    /* E. Variable-height upward scroll anchor stability: est=32, actual=60 -> scroll up 1 wheel step = +48 dp (PR #107 #5). */
    {
        WxListModel vm;
        LnvListViewDelegate vdel = lnv_list_view_delegate_default();
        LnvNode anchor_child = {0u};
        float anchor_y_before = 0.0f, anchor_y_after = 0.0f;
        LnvNode ch_h;
        LnvEvent we;
        memset(&vm, 0, sizeof(vm));
        vm.base.vtbl = &g_wx_lm_vtbl_with_lookup;
        vm.count = 1000u;
        vdel.create_item = wx_del_notext_create;
        vdel.bind_item = wx_del_tall60_bind;
        vdel.user = &ds;
        LNV_CHECK_OK(lnv_node_set_float(ui, lv, LNV_PROP_ITEM_EXTENT, 0.0f));
        LNV_CHECK_OK(lnv_node_set_float(ui, lv, LNV_PROP_ESTIMATED_ITEM_EXTENT, 32.0f));
        LNV_CHECK_OK(lnv_list_view_set_delegate(ui, lv, &vdel));
        LNV_CHECK_OK(lnv_list_view_set_model(ui, lv, &vm.base));
        wx_step(ui, 400.0f, 300.0f, t_ns);
        t_ns += 16000000LL;

        /* Jump to middle (row 500) where rows above 500 are still unmeasured (est=32). */
        LNV_CHECK_OK(lnv_list_view_scroll_to_index(ui, lv, 500u, LNV_LIST_SCROLL_START, false));
        wx_step(ui, 400.0f, 300.0f, t_ns);
        t_ns += 16000000LL;

        /* Find first visible child (bounds.y closest to >= 0). */
        ch_h = lnv_node_first_child(ui, lv);
        while (ch_h.id != 0u) {
            LnvRect b = lnv_node_bounds(ui, ch_h);
            if (b.y >= -1.0f && b.y < 60.0f) {
                anchor_child = ch_h;
                anchor_y_before = b.y;
                break;
            }
            ch_h = lnv_node_next_sibling(ui, ch_h);
        }
        LNV_REQUIRE(anchor_child.id != 0u);

        /* Scroll UP by 1 wheel notch (+1.0 -> -48 dp scroll offset -> visible row moves DOWN by +48 dp). */
        lnv_anim_driver_set_reduced_motion(lnv_ui_anim_driver(ui), true); /* the wheel moves at once */
        memset(&we, 0, sizeof(we));
        we.type = LNV_EVENT_POINTER_WHEEL;
        we.timestamp_ns = t_ns;
        we.u.pointer.x = 200.0f;
        we.u.pointer.y = 150.0f;
        we.u.pointer.wheel_y = 1.0f;
        LNV_CHECK_OK(lnv_ui_push_event(ui, &we));
        wx_step(ui, 400.0f, 300.0f, t_ns);
        t_ns += 16000000LL;

        anchor_y_after = lnv_node_bounds(ui, anchor_child).y;
        LNV_CHECK(fabsf((anchor_y_after - anchor_y_before) - 48.0f) < 1.5f);
        LNV_CHECK_OK(lnv_list_view_set_model(ui, lv, NULL));
    }

    /* F. PR #107 follow-up 1: MOVE when the current scroll anchor row itself is inside [from, from+cnt)
     * must pick the first visible non-moved row as anchor instead of chasing the moved row to the end. */
    {
        WxListModel mm;
        LnvListViewDelegate fdel = lnv_list_view_delegate_default();
        LnvValue sv_before, sv_after;
        memset(&mm, 0, sizeof(mm));
        mm.base.vtbl = &g_wx_lm_vtbl_with_lookup;
        mm.count = 100u;
        fdel.create_item = wx_del_notext_create;
        fdel.bind_item = wx_del_notext_bind;
        fdel.user = &ds;
        LNV_CHECK_OK(lnv_node_set_float(ui, lv, LNV_PROP_ITEM_EXTENT, 30.0f));
        LNV_CHECK_OK(lnv_list_view_set_delegate(ui, lv, &fdel));
        LNV_CHECK_OK(lnv_list_view_set_model(ui, lv, &mm.base));
        wx_step(ui, 400.0f, 300.0f, t_ns);
        t_ns += 16000000LL;

        /* Scroll to row 20 (offset 600 dp; rows 20..29 visible; row 20 is the top visible anchor). */
        LNV_CHECK_OK(lnv_list_view_scroll_to_index(ui, lv, 20u, LNV_LIST_SCROLL_START, false));
        wx_step(ui, 400.0f, 300.0f, t_ns);
        t_ns += 16000000LL;
        LNV_CHECK_OK(lnv_node_get(ui, lv, LNV_PROP_SCROLL_OFFSET, &sv_before));
        LNV_CHECK_NEAR(sv_before.u.vec2.y, 600.0f, 1.0f);

        /* Move [20, 22) (including the anchor row 20!) to the end (to_index = 98).
         * Row 22 (first visible non-moved row) shifts from index 22 (660 dp) to index 20 (600 dp),
         * so viewport should shift by -60 dp to 540 dp (staying right where row 22 is!), NOT jump to ~2940 dp! */
        {
            LnvListChange ch;
            memset(&ch, 0, sizeof(ch));
            ch.kind = LNV_LIST_CHANGE_MOVE;
            ch.index = 20u;
            ch.count = 2u;
            ch.to_index = 98u;
            if (mm.cb != NULL) mm.cb(mm.cb_user, &ch);
        }
        wx_step(ui, 400.0f, 300.0f, t_ns);
        t_ns += 16000000LL;
        LNV_CHECK_OK(lnv_node_get(ui, lv, LNV_PROP_SCROLL_OFFSET, &sv_after));
        LNV_CHECK_NEAR(sv_after.u.vec2.y, 540.0f, 1.5f);
        LNV_CHECK_OK(lnv_list_view_set_model(ui, lv, NULL));
    }

    LNV_CHECK_OK(lnv_list_view_set_model(ui, lv, NULL));
    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
}

/* ==== T5-QA-01 Regressions ================================================================== */

/* [10#1] An INSERT whose count does not fit beside the current row count (a model bug, or more rows than
   LNV_LIST_MAX_ITEMS) must not wrap the 32-bit row arithmetic and write past the Fenwick arrays: the view
   re-reads model->count() as for a RESET. */
static void test_list_view_insert_count_overflow(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode lv = {0u};
    WxListModel lm;
    WxDelegateStats ds;
    LnvListViewDelegate del = lnv_list_view_delegate_default();

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED));
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_LIST_VIEW, &lv));
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), lv));

    memset(&lm, 0, sizeof(lm));
    lm.base.vtbl = &g_wx_lm_vtbl_with_lookup;
    lm.count = 10u;
    memset(&ds, 0, sizeof(ds));
    ds.variable_heights = true; /* rows differ from the estimate, so the Fenwick arrays exist */
    del.create_item = wx_del_notext_create;
    del.bind_item = wx_del_notext_bind;
    del.unbind_item = wx_del_notext_unbind;
    del.user = &ds;
    LNV_CHECK_OK(lnv_node_set_float(ui, lv, LNV_PROP_ITEM_EXTENT, 0.0f));
    LNV_CHECK_OK(lnv_node_set_float(ui, lv, LNV_PROP_ESTIMATED_ITEM_EXTENT, 32.0f));
    LNV_CHECK_OK(lnv_list_view_set_delegate(ui, lv, &del));
    LNV_CHECK_OK(lnv_list_view_set_model(ui, lv, &lm.base));
    wx_step(ui, 400.0f, 300.0f, 16000000LL);
    wx_step(ui, 400.0f, 300.0f, 32000000LL);

    /* old_count + count wraps to 5 rows. */
    wx_lm_notify(&lm, LNV_LIST_CHANGE_INSERT, 5u, UINT32_MAX - 4u);
    wx_step(ui, 400.0f, 300.0f, 48000000LL);
    LNV_CHECK_OK(lnv_list_view_scroll_to_index(ui, lv, 9u, LNV_LIST_SCROLL_START, false));
    LNV_CHECK_EQ_INT(lnv_list_view_scroll_to_index(ui, lv, 10u, LNV_LIST_SCROLL_START, false),
                     LNV_ERR_INVALID_ARGUMENT);

    /* More rows than the cap: the clamped count is smaller than index + count. */
    wx_lm_notify(&lm, LNV_LIST_CHANGE_INSERT, 5u, LNV_LIST_MAX_ITEMS);
    wx_step(ui, 400.0f, 300.0f, 64000000LL);
    LNV_CHECK_EQ_INT(lnv_list_view_scroll_to_index(ui, lv, 10u, LNV_LIST_SCROLL_START, false),
                     LNV_ERR_INVALID_ARGUMENT);

    /* A well-formed INSERT still works afterwards. */
    lm.count = 12u;
    wx_lm_notify(&lm, LNV_LIST_CHANGE_INSERT, 10u, 2u);
    wx_step(ui, 400.0f, 300.0f, 80000000LL);
    LNV_CHECK_OK(lnv_list_view_scroll_to_index(ui, lv, 11u, LNV_LIST_SCROLL_END, false));
    wx_step(ui, 400.0f, 300.0f, 96000000LL);

    LNV_CHECK_OK(lnv_list_view_set_model(ui, lv, NULL));
    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
}

/* [28#17] The ListView functions return LNV_ERR_INVALID_ARGUMENT for a NULL `ui` instead of reading through it. */
static void test_list_view_null_ui(void)
{
    LnvNode lv = {1u};
    uint32_t idx = 0u;
    LnvListViewDelegate del = lnv_list_view_delegate_default();
    LNV_CHECK_EQ_INT(lnv_list_view_set_model(NULL, lv, NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_list_view_set_delegate(NULL, lv, &del), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_list_view_scroll_to_index(NULL, lv, 0u, LNV_LIST_SCROLL_START, false), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_list_view_set_selection(NULL, lv, &idx, 1u), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_list_view_clear_selection(NULL, lv), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(!lnv_list_view_is_selected(NULL, lv, 0u));
    LNV_CHECK_EQ_U64(lnv_list_view_selected_count(NULL, lv), 0u);
    LNV_CHECK_EQ_U64(lnv_list_view_focused_index(NULL, lv), LNV_LIST_NO_INDEX);
}

/* Delegate that logs every bind, so a test can see one node bound to two rows in the same frame. */
typedef struct WxBindLog {
    uint32_t count;
    uint64_t nodes[512];
} WxBindLog;

static LnvResult wx_log_create(LnvUi *ui, uint32_t view_type, void *user, LnvNode *out_node)
{
    LNV_UNUSED(view_type);
    LNV_UNUSED(user);
    return lnv_node_create(ui, LNV_WIDGET_PANEL, out_node);
}

static void wx_log_bind(LnvUi *ui, LnvNode item, const LnvListModel *model, uint32_t idx, void *user)
{
    WxBindLog *log = (WxBindLog *)user;
    LNV_UNUSED(ui);
    LNV_UNUSED(model);
    LNV_UNUSED(idx);
    if (log->count < 512u) log->nodes[log->count++] = item.id;
}

static bool wx_log_has_duplicates(const WxBindLog *log)
{
    uint32_t i, j;
    for (i = 0u; i < log->count; ++i) {
        for (j = i + 1u; j < log->count; ++j) {
            if (log->nodes[i] == log->nodes[j]) return true;
        }
    }
    return false;
}

static void wx_step_any(LnvUi *ui, float h, int64_t t_ns)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    fi.width = 400.0f;
    fi.height = h;
    fi.content_scale = 1.0f;
    fi.time_ns = t_ns;
    (void)lnv_ui_begin_frame(ui, &fi);
    (void)lnv_ui_update(ui);
}

/* [10#12] When the row array for a frame cannot be allocated, the rows recycled earlier in that frame must not
   stay in the active list: the next frame recycled them again, the pool held each node twice and two rows were
   realized with the same node. Every allocation of the frame that scrolls and grows the list is failed in turn. */
static void test_list_view_realize_oom_no_double_recycle(void)
{
    int64_t step;
    bool frame_ok = false;
    for (step = 0; step < 4096 && !frame_ok; ++step) {
        LnvTrackingAllocator tracker;
        LnvContextDesc cd = lnv_context_desc_default();
        LnvContext *ctx = NULL;
        LnvUi *ui = NULL;
        LnvNode lv = {0u};
        WxListModel lm;
        WxBindLog log;
        LnvListViewDelegate del = lnv_list_view_delegate_default();
        LnvResult r;

        lnv_tracking_allocator_init(&tracker, NULL);
        cd.allocator = &tracker.iface;
        LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
        LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
        LNV_CHECK_OK(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED));
        LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_LIST_VIEW, &lv));
        LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), lv));
        memset(&lm, 0, sizeof(lm));
        lm.base.vtbl = &g_wx_lm_vtbl_with_lookup;
        lm.count = 200u;
        memset(&log, 0, sizeof(log));
        del.create_item = wx_log_create;
        del.bind_item = wx_log_bind;
        del.user = &log;
        LNV_CHECK_OK(lnv_node_set_float(ui, lv, LNV_PROP_ITEM_EXTENT, 30.0f));
        LNV_CHECK_OK(lnv_list_view_set_delegate(ui, lv, &del));
        LNV_CHECK_OK(lnv_list_view_set_model(ui, lv, &lm.base));
        wx_step(ui, 400.0f, 100.0f, 16000000LL);

        /* Rows 0.. leave the viewport (recycled) and more rows than before are needed. */
        LNV_CHECK_OK(lnv_list_view_scroll_to_index(ui, lv, 100u, LNV_LIST_SCROLL_START, false));
        lnv_tracking_allocator_fail_after(&tracker, step);
        {
            LnvUiFrameInfo fi = lnv_ui_frame_info_default();
            fi.width = 400.0f;
            fi.height = 600.0f;
            fi.content_scale = 1.0f;
            fi.time_ns = 32000000LL;
            r = lnv_ui_begin_frame(ui, &fi);
            if (r == LNV_OK) r = lnv_ui_update(ui);
        }
        lnv_tracking_allocator_fail_after(&tracker, -1);
        frame_ok = (r == LNV_OK);

        log.count = 0u;
        wx_step_any(ui, 600.0f, 48000000LL);
        LNV_CHECK(!wx_log_has_duplicates(&log));
        log.count = 0u;
        wx_lm_notify(&lm, LNV_LIST_CHANGE_RESET, 0u, 0u); /* rebind every realized row */
        wx_step_any(ui, 600.0f, 64000000LL);
        LNV_CHECK(log.count > 0u);
        LNV_CHECK(!wx_log_has_duplicates(&log));

        LNV_CHECK_OK(lnv_list_view_set_model(ui, lv, NULL));
        lnv_ui_destroy(ui);
        lnv_context_destroy(ctx);
        {
            LnvAllocStats stats;
            lnv_tracking_allocator_stats(&tracker, &stats);
            LNV_CHECK_EQ_U64(stats.live_count, 0u);
        }
        lnv_tracking_allocator_destroy(&tracker);
    }
    LNV_CHECK(frame_ok);
}

/* [28#11] A delegate callback that replaces the model or the delegate of its own list view used to recycle every
   row while the list view was still walking them, so the same rows were recycled again (or reused) afterwards.
   The list view refuses that call with LNV_ERR_PRECONDITION. */
typedef struct WxReenter {
    LnvNode lv;
    uint32_t mode; /* 1: bind replaces the model, 2: unbind replaces the model, 3: unbind replaces the delegate */
    uint32_t calls;
    LnvResult r;
    WxBindLog log;
} WxReenter;

static void wx_reenter_bind(LnvUi *ui, LnvNode item, const LnvListModel *model, uint32_t idx, void *user)
{
    WxReenter *re = (WxReenter *)user;
    LNV_UNUSED(model);
    LNV_UNUSED(idx);
    if (re->log.count < 512u) re->log.nodes[re->log.count++] = item.id;
    if (re->mode == 1u && re->calls++ == 0u) re->r = lnv_list_view_set_model(ui, re->lv, NULL);
}

static void wx_reenter_unbind(LnvUi *ui, LnvNode item, void *user)
{
    WxReenter *re = (WxReenter *)user;
    LNV_UNUSED(item);
    if (re->mode == 2u && re->calls++ == 0u) re->r = lnv_list_view_set_model(ui, re->lv, NULL);
    if (re->mode == 3u && re->calls++ == 0u) re->r = lnv_list_view_set_delegate(ui, re->lv, NULL);
}

static void test_list_view_delegate_cannot_replace_its_list(void)
{
    uint32_t mode;
    for (mode = 1u; mode <= 3u; ++mode) {
        LnvContext *ctx = NULL;
        LnvUi *ui = NULL;
        WxListModel lm;
        WxReenter re;
        LnvListViewDelegate del = lnv_list_view_delegate_default();

        LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
        LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
        LNV_CHECK_OK(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED));
        memset(&re, 0, sizeof(re));
        re.r = LNV_OK;
        LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_LIST_VIEW, &re.lv));
        LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), re.lv));
        memset(&lm, 0, sizeof(lm));
        lm.base.vtbl = &g_wx_lm_vtbl_with_lookup;
        lm.count = 200u;
        del.create_item = wx_log_create;
        del.bind_item = wx_reenter_bind;
        del.unbind_item = wx_reenter_unbind;
        del.user = &re;
        LNV_CHECK_OK(lnv_node_set_float(ui, re.lv, LNV_PROP_ITEM_EXTENT, 30.0f));
        LNV_CHECK_OK(lnv_list_view_set_delegate(ui, re.lv, &del));
        LNV_CHECK_OK(lnv_list_view_set_model(ui, re.lv, &lm.base));
        wx_step(ui, 400.0f, 300.0f, 16000000LL);
        re.mode = mode;
        LNV_CHECK_OK(lnv_list_view_scroll_to_index(ui, re.lv, 100u, LNV_LIST_SCROLL_START, false));
        wx_step(ui, 400.0f, 300.0f, 32000000LL);
        LNV_CHECK_EQ_U64(re.calls > 0u ? 1u : 0u, 1u);
        LNV_CHECK_EQ_INT(re.r, LNV_ERR_PRECONDITION);

        re.mode = 0u;
        re.log.count = 0u;
        LNV_CHECK_OK(lnv_list_view_scroll_to_index(ui, re.lv, 150u, LNV_LIST_SCROLL_START, false));
        wx_step(ui, 400.0f, 300.0f, 48000000LL);
        re.log.count = 0u;
        wx_lm_notify(&lm, LNV_LIST_CHANGE_RESET, 0u, 0u);
        wx_step(ui, 400.0f, 300.0f, 64000000LL);
        LNV_CHECK(re.log.count > 0u);
        LNV_CHECK(!wx_log_has_duplicates(&re.log));
        LNV_CHECK_EQ_U64(lnv_node_child_count(ui, re.lv), re.log.count);

        LNV_CHECK_OK(lnv_list_view_set_model(ui, re.lv, NULL));
        lnv_ui_destroy(ui);
        lnv_context_destroy(ctx);
    }
}

LNV_TEST_SUITE(ui_widgets_extended) = {
    {"ui.widgets.extended.list_view_registration_and_semantics", test_list_view_registration_and_semantics},
    {"ui.widgets.extended.list_view_tier1_zero_alloc_scroll", test_list_view_tier1_zero_alloc_scroll},
    {"ui.widgets.extended.list_view_tier2_text_rows_no_growth", test_list_view_tier2_text_rows_no_growth},
    {"ui.widgets.extended.list_view_one_million_fixed_and_variable", test_list_view_one_million_fixed_and_variable},
    {"ui.widgets.extended.list_view_reset_anchoring_selection_and_keys", test_list_view_reset_anchoring_selection_and_keys},
    {"ui.widgets.extended.split_view_layout_drag_collapse_rtl_and_keys", test_split_view_layout_drag_collapse_rtl_and_keys},
    {"ui.widgets.extended.list_view_move_immediate_semantics_and_var_anchor", test_list_view_move_immediate_semantics_and_var_anchor},
    {"ui.widgets.extended.list_view_insert_count_overflow", test_list_view_insert_count_overflow},
    {"ui.widgets.extended.list_view_null_ui", test_list_view_null_ui},
    {"ui.widgets.extended.list_view_realize_oom_no_double_recycle", test_list_view_realize_oom_no_double_recycle},
    {"ui.widgets.extended.list_view_delegate_cannot_replace_its_list", test_list_view_delegate_cannot_replace_its_list},
};
LNV_TEST_SUITE_COUNT(ui_widgets_extended);
