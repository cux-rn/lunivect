/*
 * Lunivect UI tests: ListView with several items in a row (RFC-0037 §6): minTileExtent, crossGap, tileAspect.
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lunivect/ui.h"
#include "lunivect/ui_widgets.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#define TL_FRAME 16666667LL
#define TL_IDS 4096u

typedef struct TlMem_ {
    uint64_t calls;
    int64_t live;
} TlMem_;

typedef struct TlModel_ {
    LnvListModel base;
    uint32_t count;
    bool listed;           /* false: item i is i, as many as there are */
    uint32_t ids[TL_IDS];
    uint32_t next_id;
    LnvListModelChangedFn changed;
    void *user;
} TlModel_;

typedef struct TlRig_ {
    TlMem_ mem;
    LnvAllocator alloc;
    LnvContext *ctx;
    LnvUi *ui;
    LnvNode list;
    TlModel_ m;
    int64_t t;
    uint32_t creates, binds;
    uint32_t bound[TL_IDS]; /* by item: how often it was bound */
    bool measured;          /* the items have heights of their own */
    float w, h;             /* of the list */
    LnvEvent last_event;
} TlRig_;

static void *tl_alloc_(void *user, size_t size, size_t align)
{
    TlMem_ *m = (TlMem_ *)user;
    void *p = lnv_alloc(lnv_default_allocator(), size, align);
    m->calls++;
    if (p != NULL) m->live += (int64_t)size;
    return p;
}

static void *tl_realloc_(void *user, void *ptr, size_t old_size, size_t new_size, size_t align)
{
    TlMem_ *m = (TlMem_ *)user;
    void *p = lnv_realloc(lnv_default_allocator(), ptr, old_size, new_size, align);
    m->calls++;
    if (p != NULL) m->live += (int64_t)new_size - (int64_t)old_size;
    return p;
}

static void tl_free_(void *user, void *ptr, size_t size, size_t align)
{
    if (ptr != NULL) ((TlMem_ *)user)->live -= (int64_t)size;
    lnv_free(lnv_default_allocator(), ptr, size, align);
}

static uint32_t tl_count_(const LnvListModel *m)
{
    return ((const TlModel_ *)m)->count;
}

static uint32_t tl_id_(const TlModel_ *m, uint32_t index)
{
    return m->listed ? m->ids[index] : index;
}

static uint64_t g_tl_asked_; /* how often a model was asked for a key */

static uint64_t tl_key_(const LnvListModel *m, uint32_t index)
{
    g_tl_asked_++;
    return (uint64_t)tl_id_((const TlModel_ *)m, index) + 1u;
}

static uint32_t tl_index_of_(const LnvListModel *base, uint64_t key)
{
    const TlModel_ *m = (const TlModel_ *)base;
    uint32_t i;
    if (!m->listed) return key != 0u && key <= m->count ? (uint32_t)(key - 1u) : LNV_LIST_NO_INDEX;
    for (i = 0u; i < m->count; ++i) {
        if ((uint64_t)m->ids[i] + 1u == key) return i;
    }
    return LNV_LIST_NO_INDEX;
}

static LnvResult tl_subscribe_(LnvListModel *m, LnvListModelChangedFn cb, void *user, uint64_t *out_token)
{
    ((TlModel_ *)m)->changed = cb;
    ((TlModel_ *)m)->user = user;
    if (out_token != NULL) *out_token = 1u;
    return LNV_OK;
}

static void tl_unsubscribe_(LnvListModel *m, uint64_t token)
{
    LNV_UNUSED(token);
    ((TlModel_ *)m)->changed = NULL;
}

static const LnvListModelVtbl g_tl_vtbl_ = {
    (uint32_t)sizeof(LnvListModelVtbl), tl_count_, tl_key_, NULL, tl_index_of_, tl_subscribe_, tl_unsubscribe_,
};

/* 20, 35, 50, 65 or 80 */
static float tl_height_(uint32_t id)
{
    return 20.0f + (float)((id * 7u + id / 5u) % 5u) * 15.0f;
}

static LnvResult tl_create_(LnvUi *ui, uint32_t view_type, void *user, LnvNode *out_node)
{
    TlRig_ *g = (TlRig_ *)user;
    LNV_UNUSED(view_type);
    g->creates++;
    return lnv_node_create(ui, LNV_WIDGET_COLUMN, out_node);
}

static void tl_bind_(LnvUi *ui, LnvNode item, const LnvListModel *model, uint32_t index, void *user)
{
    TlRig_ *g = (TlRig_ *)user;
    uint32_t id = tl_id_((const TlModel_ *)model, index);
    g->binds++;
    if (id < TL_IDS) g->bound[id]++;
    LNV_CHECK_OK(lnv_node_set_length(ui, item, LNV_PROP_MIN_HEIGHT, lnv_length_dp(g->measured ? tl_height_(id) : 0.0f)));
}

static void tl_frame_(TlRig_ *g)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    g->t += TL_FRAME;
    fi.time_ns = g->t;
    fi.width = 4000.0f;
    fi.height = 3000.0f;
    LNV_CHECK_OK(lnv_ui_begin_frame(g->ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(g->ui));
}

/* Frames until it is at rest; returns how many. */
static int tl_settle_(TlRig_ *g)
{
    int64_t deadline;
    int n = 0;
    do {
        tl_frame_(g);
        n++;
    } while (n < 200 && lnv_ui_needs_frame(g->ui, &deadline));
    LNV_CHECK(n < 200);
    return n;
}

static void tl_size_(TlRig_ *g, float w, float h)
{
    g->w = w;
    g->h = h;
    LNV_CHECK_OK(lnv_node_set_length(g->ui, g->list, LNV_PROP_WIDTH, lnv_length_dp(w)));
    LNV_CHECK_OK(lnv_node_set_length(g->ui, g->list, LNV_PROP_HEIGHT, lnv_length_dp(h)));
}

static void tl_tiles_(TlRig_ *g, float min_tile, float cross_gap, float gap, float aspect, float extent)
{
    LNV_CHECK_OK(lnv_node_set_float(g->ui, g->list, LNV_PROP_MIN_TILE_EXTENT, min_tile));
    LNV_CHECK_OK(lnv_node_set_float(g->ui, g->list, LNV_PROP_CROSS_GAP, cross_gap));
    LNV_CHECK_OK(lnv_node_set_float(g->ui, g->list, LNV_PROP_GAP, gap));
    LNV_CHECK_OK(lnv_node_set_float(g->ui, g->list, LNV_PROP_TILE_ASPECT, aspect));
    LNV_CHECK_OK(lnv_node_set_float(g->ui, g->list, LNV_PROP_ITEM_EXTENT, extent));
}

/* A list without a border of `w` x `h` at the top left of the window, with overlay bars; its tiles are up to the test. */
static void tl_open_(TlRig_ *g, uint32_t count, float w, float h, bool rtl)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvListViewDelegate d = lnv_list_view_delegate_default();
    LnvValue v;
    memset(g, 0, sizeof(*g));
    g->alloc = lnv_allocator_init();
    g->alloc.alloc = tl_alloc_;
    g->alloc.realloc = tl_realloc_;
    g->alloc.free = tl_free_;
    g->alloc.user = &g->mem;
    cd.allocator = &g->alloc;
    g->t = 1000000000LL;
    LNV_REQUIRE(lnv_context_create(&cd, &g->ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(g->ctx, NULL, &g->ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(g->ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED) == LNV_OK);
    if (rtl) LNV_CHECK_OK(lnv_node_set_enum(g->ui, lnv_ui_root(g->ui), LNV_PROP_DIRECTION, 2u));
    LNV_REQUIRE(lnv_node_create(g->ui, LNV_WIDGET_LIST_VIEW, &g->list) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_enum(g->ui, g->list, LNV_PROP_H_ALIGN, 1u));
    LNV_CHECK_OK(lnv_node_set_enum(g->ui, g->list, LNV_PROP_V_ALIGN, 1u));
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_THICKNESS;
    LNV_CHECK_OK(lnv_node_set(g->ui, g->list, LNV_PROP_BORDER_THICKNESS, &v));
    LNV_CHECK_OK(lnv_node_set_enum(g->ui, g->list, LNV_PROP_SCROLL_BAR_STYLE, LNV_PROP_SCROLL_BAR_STYLE_OVERLAY));
    LNV_CHECK_OK(lnv_node_set_bool(g->ui, g->list, LNV_PROP_SMOOTH_SCROLL, false));
    tl_size_(g, w, h);
    g->m.base.vtbl = &g_tl_vtbl_;
    g->m.count = count;
    d.create_item = tl_create_;
    d.bind_item = tl_bind_;
    d.user = g;
    LNV_CHECK_OK(lnv_list_view_set_delegate(g->ui, g->list, &d));
    LNV_CHECK_OK(lnv_list_view_set_model(g->ui, g->list, &g->m.base));
    LNV_CHECK_OK(lnv_node_append(g->ui, lnv_ui_root(g->ui), g->list));
}

/* Whether items have a height of their own, from now on. */
static void tl_measured_(TlRig_ *g, bool measured)
{
    g->measured = measured;
    LNV_CHECK_OK(lnv_list_view_set_model(g->ui, g->list, NULL));
    LNV_CHECK_OK(lnv_list_view_set_model(g->ui, g->list, &g->m.base));
}

/* To the very end. Rows that are measured on the way there may move it further away. */
static void tl_scroll_(TlRig_ *g, float y);
static void tl_end_(TlRig_ *g)
{
    int i;
    for (i = 0; i < 6; ++i) {
        tl_scroll_(g, 1e7f);
        (void)tl_settle_(g);
    }
}

static void tl_close_(TlRig_ *g)
{
    LNV_CHECK_OK(lnv_list_view_set_model(g->ui, g->list, NULL));
    lnv_ui_destroy(g->ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(g->ctx), 0u);
    lnv_context_destroy(g->ctx);
    LNV_CHECK(g->mem.live == 0);
}

/* The items that exist, by index, relative to the list; returns how many. They have to be in order. */
typedef struct TlItem_ {
    uint32_t index;
    LnvRect r;
    LnvNode node;
} TlItem_;

#define TL_ITEMS 9000u
static TlItem_ g_tl_items_[TL_ITEMS];

static uint32_t tl_items_(const TlRig_ *g)
{
    LnvRect b = lnv_node_window_bounds(g->ui, g->list);
    LnvNode c = lnv_node_first_child(g->ui, g->list);
    uint32_t n = 0u;
    for (; c.id != 0u; c = lnv_node_next_sibling(g->ui, c)) {
        LnvSemanticInfo info = lnv_semantic_info_init();
        LNV_CHECK_OK(lnv_ui_semantic_info(g->ui, lnv_semantic_id_node(c), &info));
        LNV_CHECK(info.pos_in_set >= 1u && info.set_size == g->m.count);
        if (n >= TL_ITEMS || info.pos_in_set == 0u) break;
        g_tl_items_[n].index = info.pos_in_set - 1u;
        g_tl_items_[n].r = lnv_node_window_bounds(g->ui, c);
        g_tl_items_[n].r.x -= b.x;
        g_tl_items_[n].r.y -= b.y;
        g_tl_items_[n].node = c;
        if (n > 0u) LNV_CHECK(g_tl_items_[n].index == g_tl_items_[n - 1u].index + 1u);
        n++;
    }
    return n;
}

static const TlItem_ *tl_item_(const TlRig_ *g, uint32_t index)
{
    uint32_t i, n = tl_items_(g);
    for (i = 0u; i < n; ++i) {
        if (g_tl_items_[i].index == index) return &g_tl_items_[i];
    }
    return NULL;
}

/* An item that has to be there; else one that is nowhere, so that the checks fail and nothing is read through NULL. */
static const TlItem_ *tl_there_(const TlRig_ *g, uint32_t index)
{
    static const TlItem_ none = {UINT32_MAX, {-1.0e6f, -1.0e6f, 0.0f, 0.0f}, {0u}};
    const TlItem_ *it = tl_item_(g, index);
    LNV_CHECK(it != NULL);
    return it != NULL ? it : &none;
}

static float tl_at_(const TlRig_ *g)
{
    LnvValue v;
    LNV_CHECK_OK(lnv_node_get(g->ui, g->list, LNV_PROP_SCROLL_OFFSET, &v));
    return v.u.vec2.y;
}

static void tl_scroll_(TlRig_ *g, float y)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_POINT;
    v.u.vec2 = lnv_vec2(0.0f, y);
    LNV_CHECK_OK(lnv_node_set(g->ui, g->list, LNV_PROP_SCROLL_OFFSET, &v));
}

static void tl_wheel_(TlRig_ *g, float dy)
{
    LnvRect b = lnv_node_window_bounds(g->ui, g->list);
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_POINTER_WHEEL;
    ev.timestamp_ns = g->t;
    ev.u.pointer.pointer_id = 1u;
    ev.u.pointer.x = b.x + 10.0f;
    ev.u.pointer.y = b.y + 10.0f;
    ev.u.pointer.wheel_y = -dy;
    ev.u.pointer.wheel_unit_dip = 1.0f;
    ev.u.pointer.wheel_flags = LNV_WHEEL_PRECISE;
    LNV_CHECK_OK(lnv_ui_push_event(g->ui, &ev));
}

static uint32_t tl_key_down_(TlRig_ *g, LnvKey key, LnvKeyMods mods)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_KEY_DOWN;
    ev.timestamp_ns = g->t;
    ev.u.key.key = key;
    ev.u.key.mods = mods;
    LNV_CHECK_OK(lnv_ui_push_event(g->ui, &ev));
    tl_frame_(g);
    tl_frame_(g);
    return lnv_list_view_focused_index(g->ui, g->list);
}

static void tl_click_(TlRig_ *g, uint32_t index, LnvKeyMods mods)
{
    const TlItem_ *it = tl_item_(g, index);
    LnvRect b = lnv_node_window_bounds(g->ui, g->list);
    LnvEvent ev;
    int k;
    LNV_REQUIRE(it != NULL && it->r.y + 0.5f * it->r.h < b.h);
    memset(&ev, 0, sizeof(ev));
    ev.u.pointer.x = b.x + it->r.x + 0.5f * it->r.w;
    ev.u.pointer.y = b.y + it->r.y + 0.5f * it->r.h;
    ev.u.pointer.pointer_id = 1u;
    ev.u.pointer.button = LNV_BUTTON_LEFT;
    ev.u.pointer.mods = mods;
    for (k = 0; k < 2; ++k) {
        ev.type = k == 0 ? LNV_EVENT_POINTER_DOWN : LNV_EVENT_POINTER_UP;
        ev.timestamp_ns = g->t;
        LNV_CHECK_OK(lnv_ui_push_event(g->ui, &ev));
    }
    tl_frame_(g);
}

/* Every item is where the formula of the RFC puts it, up to rounding to pixels; all that can be seen are there. */
static void tl_check_tiles_(const TlRig_ *g, double width, uint32_t cols, double cross_gap, double gap, double row_h, bool rtl)
{
    double tile = (width - (double)(cols - 1u) * cross_gap) / (double)cols, at = (double)tl_at_(g);
    uint32_t i, n = tl_items_(g), seen_first, seen_last;
    LNV_REQUIRE(n > 0u);
    for (i = 0u; i < n; ++i) {
        const TlItem_ *it = &g_tl_items_[i];
        uint32_t col = it->index % cols, row = it->index / cols;
        double x = (double)(rtl ? cols - 1u - col : col) * (tile + cross_gap), y = (double)row * (row_h + gap) - at;
        LNV_CHECK_NEAR(it->r.x, x, 0.51);
        LNV_CHECK_NEAR(it->r.x + it->r.w, x + tile, 0.51);
        LNV_CHECK_NEAR(it->r.y, y, 0.51);
        LNV_CHECK_NEAR(it->r.y + it->r.h, y + row_h, 0.51);
    }
    seen_first = (uint32_t)floor((at + 0.01) / (row_h + gap)) * cols;
    seen_last = (uint32_t)floor((at + (double)g->h - 0.01) / (row_h + gap)) * cols + cols - 1u;
    if (seen_last >= g->m.count) seen_last = g->m.count - 1u;
    LNV_CHECK(g_tl_items_[0].index <= seen_first && g_tl_items_[n - 1u].index >= seen_last);
    LNV_CHECK_EQ_U64(g_tl_items_[0].index % cols, 0u); /* only whole rows */
    LNV_CHECK(g_tl_items_[n - 1u].index % cols == cols - 1u || g_tl_items_[n - 1u].index == g->m.count - 1u);
}

/* How many columns, how wide, and where. */
static void test_tiles_columns(void)
{
    static const struct { float w, min, gap; uint32_t cols; } k[] = {
        {290.0f, 90.0f, 10.0f, 3u},  {289.0f, 90.0f, 10.0f, 2u},  {300.0f, 100.0f, 0.0f, 3u},   {299.0f, 100.0f, 0.0f, 2u},
        {100.0f, 100.0f, 50.0f, 1u}, {99.0f, 100.0f, 50.0f, 1u},  {250.0f, 100.0f, 50.0f, 2u},  {249.0f, 100.0f, 50.0f, 1u},
        {1000.0f, 160.0f, 16.0f, 5u}, {334.0f, 33.4f, 0.0f, 10u}, {400.0f, 5000.0f, 8.0f, 1u}, {400.0f, 90.0f, 5000.0f, 1u},
    };
    uint32_t c, rtl;
    for (c = 0u; c < sizeof(k) / sizeof(k[0]); ++c) {
        for (rtl = 0u; rtl < 2u; ++rtl) {
            TlRig_ g;
            tl_open_(&g, 101u, k[c].w, 240.0f, rtl != 0u);
            tl_tiles_(&g, k[c].min, k[c].gap, 6.0f, 0.0f, 50.0f);
            LNV_CHECK(tl_settle_(&g) < 4);
            tl_check_tiles_(&g, (double)k[c].w, k[c].cols, (double)k[c].gap, 6.0, 50.0, rtl != 0u);
            tl_scroll_(&g, 133.0f);
            (void)tl_settle_(&g);
            LNV_CHECK_NEAR(tl_at_(&g), 133.0f, 0.0f);
            tl_check_tiles_(&g, (double)k[c].w, k[c].cols, (double)k[c].gap, 6.0, 50.0, rtl != 0u);
            /* The end is that of the last row, whether it is full or not. */
            tl_scroll_(&g, 1e6f);
            (void)tl_settle_(&g);
            LNV_CHECK_NEAR(tl_at_(&g), (float)((101u + k[c].cols - 1u) / k[c].cols) * 56.0f - 6.0f - 240.0f, 0.01f);
            tl_check_tiles_(&g, (double)k[c].w, k[c].cols, (double)k[c].gap, 6.0, 50.0, rtl != 0u);
            tl_close_(&g);
        }
    }
}

/* tileAspect and itemExtent add up; without them a row is as high as its highest item, and all of its items are. */
static void test_tiles_row_height(void)
{
    static const struct { float aspect, extent, h; } k[] = {
        {1.0f, 0.0f, 95.0f}, {1.0f, 40.0f, 135.0f}, {0.5f, 0.0f, 47.5f}, {0.0f, 33.0f, 33.0f}};
    TlRig_ g;
    uint32_t c, i, n;
    for (c = 0u; c < sizeof(k) / sizeof(k[0]); ++c) {
        tl_open_(&g, 100u, 400.0f, 300.0f, false); /* 4 x 95 + 3 x 6.67 */
        tl_tiles_(&g, 90.0f, 20.0f / 3.0f, 8.0f, k[c].aspect, k[c].extent);
        (void)tl_settle_(&g);
        tl_check_tiles_(&g, 400.0, 4u, (double)(20.0f / 3.0f), 8.0, (double)k[c].h, false);
        tl_close_(&g);
    }
    tl_open_(&g, 4000u, 400.0f, 300.0f, false); /* a tenth of a DIP is not a height: 1 is the least one */
    tl_tiles_(&g, 90.0f, 0.0f, 0.0f, 0.001f, 0.0f);
    (void)tl_settle_(&g);
    tl_check_tiles_(&g, 400.0, 4u, 0.0, 0.0, 1.0, false);
    tl_close_(&g);

    tl_open_(&g, 200u, 400.0f, 300.0f, false);
    g.measured = true;
    tl_tiles_(&g, 90.0f, 0.0f, 8.0f, 0.0f, 0.0f);
    for (c = 0u; c < 3u; ++c) {
        float bottom = 0.0f;
        uint32_t row = UINT32_MAX;
        if (c == 1u) tl_scroll_(&g, 700.0f);
        if (c == 2u) tl_end_(&g);
        (void)tl_settle_(&g);
        n = tl_items_(&g);
        LNV_REQUIRE(n > 8u);
        for (i = 0u; i < n; ++i) {
            const TlItem_ *it = &g_tl_items_[i];
            if (it->index / 4u != row) {
                float highest = 0.0f;
                uint32_t j;
                for (j = i; j < n && g_tl_items_[j].index / 4u == it->index / 4u; ++j) highest = fmaxf(highest, tl_height_(g_tl_items_[j].index));
                LNV_CHECK_NEAR(it->r.h, highest, 0.01f);
                if (row != UINT32_MAX) LNV_CHECK_NEAR(it->r.y, bottom + 8.0f, 0.01f);
                row = it->index / 4u;
                bottom = it->r.y + it->r.h;
            } else {
                LNV_CHECK_NEAR(it->r.h, g_tl_items_[i - 1u].r.h, 0.01f);
                LNV_CHECK_NEAR(it->r.y, g_tl_items_[i - 1u].r.y, 0.01f);
            }
        }
        LNV_CHECK(g_tl_items_[0].r.y <= 0.01f && bottom >= 299.9f);
        if (c == 2u) LNV_CHECK_NEAR(bottom, 300.0f, 0.51f);
    }
    tl_close_(&g);
}

/* Values that make no sense do not break anything, one after the other and together. */
static void test_tiles_strange_values(void)
{
    static const float k[] = {0.0f, -5.0f, 1e-30f, 0.001f, 0.7f, 1e9f, 3e38f, 50.0f};
    static const LnvPropId props[] = {LNV_PROP_MIN_TILE_EXTENT, LNV_PROP_CROSS_GAP, LNV_PROP_TILE_ASPECT, LNV_PROP_ITEM_EXTENT};
    static const LnvKey keys[] = {LNV_KEY_DOWN, LNV_KEY_RIGHT, LNV_KEY_PAGEDOWN, LNV_KEY_END, LNV_KEY_UP, LNV_KEY_PAGEUP, LNV_KEY_HOME};
    uint32_t a, p, round;
    for (round = 0u; round < 2u; ++round) {
        TlRig_ g;
        tl_open_(&g, 1000u, 300.0f, 200.0f, round != 0u);
        LNV_CHECK_OK(lnv_node_focus(g.ui, g.list, LNV_FOCUS_PROGRAM));
        for (p = 0u; p < 4u; ++p) {
            for (a = 0u; a < sizeof(k) / sizeof(k[0]); ++a) {
                uint32_t i, n;
                float v = k[a];
                g.measured = round != 0u;
                tl_tiles_(&g, 60.0f, 4.0f, 4.0f, round == 0u ? 1.0f : 0.0f, 0.0f);
                (void)lnv_node_set_float(g.ui, g.list, props[p], v); /* it may refuse a negative one */
                if (round != 0u && p > 0u) (void)lnv_node_set_float(g.ui, g.list, props[p - 1u], v);
                for (i = 0u; i < 3u; ++i) tl_frame_(&g);
                n = tl_items_(&g);
                LNV_CHECK(n > 0u);
                for (i = 0u; i < n; ++i) {
                    LnvRect r = g_tl_items_[i].r;
                    LNV_CHECK(isfinite(r.x) && isfinite(r.y) && isfinite(r.w) && isfinite(r.h) && r.w >= 0.0f && r.h >= 0.0f);
                }
                for (i = 0u; i < sizeof(keys) / sizeof(keys[0]); ++i) {
                    uint32_t at = tl_key_down_(&g, keys[i], 0u);
                    LNV_CHECK(at < 1000u);
                    if (keys[i] == LNV_KEY_END) LNV_CHECK_EQ_U64(at, 999u);
                    LNV_CHECK(isfinite(tl_at_(&g)) && tl_at_(&g) >= 0.0f);
                }
                LNV_CHECK_EQ_U64(lnv_list_view_focused_index(g.ui, g.list), 0u);
                tl_wheel_(&g, 1e6f);
                tl_frame_(&g);
                tl_scroll_(&g, 0.0f);
                tl_frame_(&g);
                LNV_CHECK(tl_item_(&g, 0u) != NULL);
            }
            LNV_CHECK(lnv_node_set_float(g.ui, g.list, props[p], (float)NAN) != LNV_OK);
            LNV_CHECK(lnv_node_set_float(g.ui, g.list, props[p], INFINITY) != LNV_OK);
        }
        /* Off again: a plain list. */
        tl_measured_(&g, false);
        tl_tiles_(&g, 0.0f, 50.0f, 4.0f, 3.0f, 30.0f);
        (void)tl_settle_(&g);
        tl_check_tiles_(&g, 300.0, 1u, 0.0, 4.0, 30.0, false);
        tl_close_(&g);
    }
}

static void tl_check_in_view_(const TlRig_ *g, uint32_t index, float top, float bottom)
{
    const TlItem_ *it = tl_item_(g, index);
    LNV_CHECK(it != NULL);
    if (it != NULL) LNV_CHECK(it->r.y >= top - 0.51f && it->r.y + it->r.h <= g->h - bottom + 0.51f);
}

/* How high row `row` of four is if its items are measured. */
static float tl_row_of_four_(uint32_t row, uint32_t count)
{
    float h = 0.0f;
    uint32_t i;
    for (i = 4u * row; i < 4u * row + 4u && i < count; ++i) h = fmaxf(h, tl_height_(i));
    return h;
}

/* Where a page of 250 leads to from item `at` of 42: to the first row that is not in view as a whole if the row of `at` is
 * at the other end of the view. Gaps of 10. */
static uint32_t tl_page_from_(uint32_t at, bool forward)
{
    int row = (int)(at / 4u), other = row;
    float sum = tl_row_of_four_((uint32_t)row, 42u);
    for (;;) {
        other += forward ? 1 : -1;
        if (other < 0 || other > 10) break;
        sum += 10.0f + tl_row_of_four_((uint32_t)other, 42u);
        if (sum > 250.0f) break;
    }
    if (other < 0) other = 0;
    if (other > 10) other = 10;
    return (uint32_t)other * 4u + at % 4u < 42u ? (uint32_t)other * 4u + at % 4u : 41u;
}

/* Left and right go to the next item, up and down to another row, pages are whole rows; the last row is not full. */
static void test_tiles_keyboard(void)
{
    uint32_t rtl, measured, i;
    for (rtl = 0u; rtl < 2u; ++rtl) {
        for (measured = 0u; measured < 2u; ++measured) {
            LnvKey on = rtl != 0u ? LNV_KEY_LEFT : LNV_KEY_RIGHT, back = rtl != 0u ? LNV_KEY_RIGHT : LNV_KEY_LEFT;
            uint32_t at, picked[64], n;
            LnvValue v;
            TlRig_ g;
            tl_open_(&g, 42u, 400.0f, 250.0f, rtl != 0u); /* 4 columns, 10 rows and 2 items */
            g.measured = measured != 0u;
            tl_tiles_(&g, 90.0f, 10.0f, 10.0f, 0.0f, measured != 0u ? 0.0f : 50.0f);
            LNV_CHECK_OK(lnv_node_set_enum(g.ui, g.list, LNV_PROP_SELECTION_MODE, 2u));
            (void)tl_settle_(&g);
            LNV_CHECK_OK(lnv_node_focus(g.ui, g.list, LNV_FOCUS_PROGRAM));

            LNV_CHECK_EQ_U64(tl_key_down_(&g, LNV_KEY_DOWN, 0u), 0u); /* the first key goes to the first item */
            LNV_CHECK_EQ_U64(tl_key_down_(&g, back, 0u), 0u);
            LNV_CHECK_EQ_U64(tl_key_down_(&g, on, 0u), 1u);
            LNV_CHECK_EQ_U64(tl_key_down_(&g, LNV_KEY_DOWN, 0u), 5u);
            LNV_CHECK_EQ_U64(tl_key_down_(&g, LNV_KEY_DOWN, 0u), 9u);
            LNV_CHECK_EQ_U64(tl_key_down_(&g, LNV_KEY_UP, 0u), 5u);
            for (i = 6u; i <= 41u; ++i) { /* also from the end of one row to the start of the next one */
                LNV_CHECK_EQ_U64(tl_key_down_(&g, on, 0u), i);
                tl_check_in_view_(&g, i, 0.0f, 0.0f);
            }
            LNV_CHECK_EQ_U64(tl_key_down_(&g, on, 0u), 41u);
            LNV_CHECK_EQ_U64(tl_key_down_(&g, LNV_KEY_DOWN, 0u), 41u);
            LNV_CHECK_EQ_U64(tl_key_down_(&g, back, 0u), 40u);
            LNV_CHECK_EQ_U64(tl_key_down_(&g, LNV_KEY_UP, 0u), 36u);
            LNV_CHECK_EQ_U64(tl_key_down_(&g, back, 0u), 35u);
            LNV_CHECK_EQ_U64(tl_key_down_(&g, LNV_KEY_DOWN, 0u), 39u);
            LNV_CHECK_EQ_U64(tl_key_down_(&g, LNV_KEY_DOWN, 0u), 41u); /* there is none in the fourth column */
            LNV_CHECK_EQ_U64(tl_key_down_(&g, LNV_KEY_UP, 0u), 37u);
            LNV_CHECK_EQ_U64(tl_key_down_(&g, LNV_KEY_HOME, 0u), 0u);
            LNV_CHECK_NEAR(tl_at_(&g), 0.0f, 0.0f);
            LNV_CHECK_EQ_U64(tl_key_down_(&g, LNV_KEY_UP, 0u), 0u);
            LNV_CHECK_EQ_U64(tl_key_down_(&g, LNV_KEY_END, 0u), 41u);
            tl_check_in_view_(&g, 41u, 0.0f, 0.0f);
            LNV_CHECK_EQ_U64(tl_key_down_(&g, LNV_KEY_HOME, 0u), 0u);

            /* Pages: as many rows as fit, here four of 50 with gaps of 10, and always in the third column. */
            LNV_CHECK_EQ_U64(tl_key_down_(&g, on, 0u), 1u);
            LNV_CHECK_EQ_U64(tl_key_down_(&g, on, 0u), 2u);
            at = tl_key_down_(&g, LNV_KEY_PAGEDOWN, 0u);
            LNV_CHECK_EQ_U64(at % 4u, 2u);
            if (measured == 0u) LNV_CHECK_EQ_U64(at, 18u);
            else LNV_CHECK(at >= 10u && at <= 18u);
            tl_check_in_view_(&g, at, 0.0f, 0.0f);
            LNV_CHECK_EQ_U64(tl_key_down_(&g, LNV_KEY_PAGEUP, 0u) % 4u, 2u);
            if (measured != 0u) {
                LNV_CHECK_EQ_U64(tl_key_down_(&g, LNV_KEY_HOME, 0u), 0u);
                for (at = 0u; at < 41u;) {
                    uint32_t to = tl_page_from_(at, true);
                    LNV_CHECK_EQ_U64(tl_key_down_(&g, LNV_KEY_PAGEDOWN, 0u), to);
                    if (to <= at) break;
                    at = to == 40u ? tl_key_down_(&g, on, 0u) : to;
                }
                for (at = 41u; at > 3u;) {
                    uint32_t to = tl_page_from_(at, false);
                    LNV_CHECK_EQ_U64(tl_key_down_(&g, LNV_KEY_PAGEUP, 0u), to);
                    if (to >= at) break;
                    at = to;
                }
            }
            if (measured == 0u) LNV_CHECK_EQ_U64(lnv_list_view_focused_index(g.ui, g.list), 2u);
            for (i = 0u; i < 8u; ++i) at = tl_key_down_(&g, LNV_KEY_PAGEDOWN, 0u);
            LNV_CHECK_EQ_U64(at, 41u);
            for (i = 0u; i < 8u; ++i) at = tl_key_down_(&g, LNV_KEY_PAGEUP, 0u);
            LNV_CHECK_EQ_U64(at, 1u);

            /* Shift selects by number, not a rectangle. */
            LNV_CHECK_EQ_U64(tl_key_down_(&g, LNV_KEY_DOWN, LNV_MOD_SHIFT), 5u);
            n = lnv_list_view_selected_indices(g.ui, g.list, picked, 64u);
            LNV_CHECK_EQ_U64(n, 5u);
            for (i = 0u; i < n && i < 64u; ++i) LNV_CHECK_EQ_U64(picked[i], i + 1u);
            tl_click_(&g, 6u, 0u);
            tl_click_(&g, 11u, LNV_MOD_SHIFT);
            n = lnv_list_view_selected_indices(g.ui, g.list, picked, 64u);
            LNV_CHECK_EQ_U64(n, 6u);
            for (i = 0u; i < n && i < 64u; ++i) LNV_CHECK_EQ_U64(picked[i], i + 6u);

            /* What is under the insets is not in view. */
            memset(&v, 0, sizeof(v));
            v.type = LNV_VALUE_THICKNESS;
            v.u.thickness = lnv_thickness(0.0f, 30.0f, 0.0f, 60.0f);
            LNV_CHECK_OK(lnv_node_set(g.ui, g.list, LNV_PROP_CONTENT_INSETS, &v));
            tl_frame_(&g);
            LNV_CHECK_EQ_U64(tl_key_down_(&g, LNV_KEY_HOME, 0u), 0u);
            tl_check_in_view_(&g, 0u, 30.0f, 60.0f);
            if (measured == 0u) LNV_CHECK_EQ_U64(tl_key_down_(&g, LNV_KEY_PAGEDOWN, 0u), 8u); /* 160 high: two rows */
            LNV_CHECK_EQ_U64(tl_key_down_(&g, LNV_KEY_HOME, 0u), 0u);
            for (i = 0u; i < 12u; ++i) {
                at = tl_key_down_(&g, LNV_KEY_DOWN, 0u);
                tl_check_in_view_(&g, at, 30.0f, 60.0f);
            }
            LNV_CHECK_EQ_U64(at, 40u);

            /* One column is still a grid: the same keys. */
            tl_size_(&g, 100.0f, 250.0f);
            (void)tl_settle_(&g);
            LNV_CHECK_EQ_U64(tl_key_down_(&g, back, 0u), 39u);
            LNV_CHECK_EQ_U64(tl_key_down_(&g, LNV_KEY_DOWN, 0u), 40u);
            LNV_CHECK_EQ_U64(tl_key_down_(&g, on, 0u), 41u);
            tl_close_(&g);
        }
    }
}

/* A list that scrolls sideways: its rows are columns on the screen, and the keys do what they look like. */
static void test_tiles_horizontal(void)
{
    TlRig_ g;
    uint32_t i, n;
    tl_open_(&g, 42u, 300.0f, 200.0f, false);
    LNV_CHECK_OK(lnv_node_set_enum(g.ui, g.list, LNV_PROP_ORIENTATION, 0u));
    tl_tiles_(&g, 60.0f, 10.0f, 5.0f, 1.0f, 20.0f); /* 2 x 95: with a third one they would be 60 */
    tl_size_(&g, 300.0f, 199.0f);
    (void)tl_settle_(&g);
    n = tl_items_(&g);
    LNV_REQUIRE(n >= 6u);
    for (i = 0u; i < n; ++i) {
        LnvRect r = g_tl_items_[i].r;
        LNV_CHECK_NEAR(r.y, (float)(i % 2u) * 104.5f, 0.51f);
        LNV_CHECK_NEAR(r.x, (float)(i / 2u) * 119.5f, 0.51f);
        LNV_CHECK_NEAR(r.w, 114.5f, 1.01f);
        LNV_CHECK_NEAR(r.h, 94.5f, 1.01f);
    }
    LNV_CHECK_OK(lnv_node_focus(g.ui, g.list, LNV_FOCUS_PROGRAM));
    LNV_CHECK_EQ_U64(tl_key_down_(&g, LNV_KEY_DOWN, 0u), 0u);
    LNV_CHECK_EQ_U64(tl_key_down_(&g, LNV_KEY_DOWN, 0u), 1u);
    LNV_CHECK_EQ_U64(tl_key_down_(&g, LNV_KEY_RIGHT, 0u), 3u);
    LNV_CHECK_EQ_U64(tl_key_down_(&g, LNV_KEY_UP, 0u), 2u);
    LNV_CHECK_EQ_U64(tl_key_down_(&g, LNV_KEY_LEFT, 0u), 0u);
    LNV_CHECK_EQ_U64(tl_key_down_(&g, LNV_KEY_END, 0u), 41u);
    LNV_CHECK_NEAR(tl_there_(&g, 41u)->r.x + 114.5f, 300.0f, 0.51f);
    tl_close_(&g);
}

/* How the first item in view lies: its row, and how much of that is out of view. */
static double tl_share_(const TlRig_ *g, uint32_t index, double gap)
{
    const TlItem_ *it = tl_item_(g, index);
    LNV_CHECK(it != NULL);
    return it != NULL ? -(double)it->r.y / ((double)it->r.h + gap) : -1000.0;
}

/* Another width gives other columns and other rows. The item at the start of the view stays there, those that can still be
 * seen are not bound again, and when the width is what it was, so is the position. */
static void test_tiles_resize_keeps_place(void)
{
    static const float widths[] = {500.0f, 390.0f, 610.0f, 200.0f, 90.0f, 1200.0f, 333.0f, 405.0f, 404.0f, 400.0f};
    uint32_t rtl, measured, w, i, n;
    for (rtl = 0u; rtl < 2u; ++rtl) {
        for (measured = 0u; measured < 2u; ++measured) {
            TlRig_ g;
            uint32_t first, before_n, before_first;
            double share;
            float start;
            tl_open_(&g, 4000u, 400.0f, 300.0f, rtl != 0u);
            g.measured = measured != 0u;
            tl_tiles_(&g, 90.0f, 10.0f, 10.0f, measured != 0u ? 0.0f : 1.0f, 0.0f);
            (void)tl_settle_(&g);
            LNV_CHECK_OK(lnv_list_view_scroll_to_index(g.ui, g.list, 2001u, LNV_LIST_SCROLL_START, false));
            (void)tl_settle_(&g);
            tl_wheel_(&g, 13.0f);
            (void)tl_settle_(&g);
            start = tl_at_(&g);
            first = 2000u; /* the first of four in its row */
            share = tl_share_(&g, first, 10.0);
            LNV_CHECK(share > 0.0 && share < 0.7);
            for (w = 0u; w < sizeof(widths) / sizeof(widths[0]); ++w) {
                uint32_t kept = 0u, creates = g.creates;
                n = tl_items_(&g);
                before_first = g_tl_items_[0].index;
                before_n = n;
                memset(g.bound, 0, sizeof(g.bound));
                if (w == 3u && measured == 0u) { /* scrolled and resized in one frame: by the old layout, then the new one */
                    double row = (610.0 - 50.0) / 6.0 + 10.0;
                    tl_wheel_(&g, (float)(2.0 * row));
                    first = (first / 6u + 2u) * 6u;
                }
                tl_size_(&g, widths[w], 300.0f);
                tl_frame_(&g);
                n = tl_items_(&g);
                for (i = 0u; i < n; ++i) {
                    uint32_t at = g_tl_items_[i].index;
                    if (at >= before_first && at < before_first + before_n) {
                        LNV_CHECK_EQ_U64(g.bound[at], 0u);
                        kept++;
                    }
                }
                LNV_CHECK(kept > 0u);
                if (before_n >= n) LNV_CHECK_EQ_U64(g.creates, creates);
                LNV_CHECK_NEAR(tl_share_(&g, first, 10.0), share, 0.012); /* half a pixel of the lowest row */
                (void)tl_settle_(&g);
                LNV_CHECK_NEAR(tl_share_(&g, first, 10.0), share, 0.012);
            }
            if (measured == 0u) LNV_CHECK_NEAR(tl_share_(&g, first, 10.0), share, 0.012);
            else LNV_CHECK(tl_at_(&g) > 0.0f);

            /* Back and forth between two widths does not drift, and the start stays the start. */
            tl_size_(&g, 400.0f, 300.0f);
            (void)tl_settle_(&g);
            start = tl_at_(&g);
            for (i = 0u; i < 40u; ++i) {
                tl_size_(&g, i % 2u == 0u ? 520.0f : 400.0f, 300.0f);
                (void)tl_settle_(&g);
            }
            LNV_CHECK_NEAR(tl_at_(&g), start, measured == 0u ? 0.01f : 1.0f);

            /* Larger tiles, as with a slider for their size. */
            LNV_CHECK_OK(lnv_node_set_float(g.ui, g.list, LNV_PROP_MIN_TILE_EXTENT, 150.0f));
            (void)tl_settle_(&g);
            LNV_CHECK_NEAR(tl_share_(&g, first, 10.0), share, 0.012);
            LNV_CHECK_OK(lnv_node_set_float(g.ui, g.list, LNV_PROP_MIN_TILE_EXTENT, 90.0f));
            (void)tl_settle_(&g);
            LNV_CHECK_NEAR(tl_at_(&g), start, measured == 0u ? 0.01f : 1.0f);

            tl_scroll_(&g, 0.0f);
            (void)tl_settle_(&g);
            tl_size_(&g, 700.0f, 300.0f);
            (void)tl_settle_(&g);
            LNV_CHECK_NEAR(tl_at_(&g), 0.0f, 0.0f);

            /* The end is not beyond the end. */
            tl_end_(&g);
            tl_size_(&g, 1500.0f, 300.0f);
            (void)tl_settle_(&g);
            {
                const TlItem_ *last = tl_item_(&g, 3999u);
                LNV_CHECK(last != NULL && last->r.y + last->r.h >= 299.4f);
            }

            /* A position that the app asks for is one of the new layout, also if both come in the same frame. */
            tl_size_(&g, 400.0f, 300.0f);
            tl_scroll_(&g, 1234.0f);
            (void)tl_settle_(&g);
            if (measured == 0u) LNV_CHECK_NEAR(tl_at_(&g), 1234.0f, 0.01f);
            tl_close_(&g);
        }
    }
}

/* A row that begins where the view does stays there however often the window gets another width. Row times height,
 * divided by the height, is often a little less than the row, and the scrollOffset that an app has kept is a float. */
static void test_tiles_resize_many_times(void)
{
    uint32_t gap, kept, i;
    for (gap = 0u; gap <= 12u; gap += 12u) {
        for (kept = 0u; kept < 2u; ++kept) {
            uint32_t item = kept != 0u ? 9600u : 5000u, lost = 0u; /* 1600 rows of 1000 / 6 are more than their float */
            float w = kept != 0u ? 1000.0f : 700.0f, start;
            TlRig_ g;
            tl_open_(&g, 10000u, w, 500.0f, false);
            tl_tiles_(&g, 150.0f, (float)gap, (float)gap, 1.0f, 40.0f);
            (void)tl_settle_(&g);
            LNV_CHECK_OK(lnv_list_view_scroll_to_index(g.ui, g.list, item, LNV_LIST_SCROLL_START, false));
            (void)tl_settle_(&g);
            start = tl_at_(&g);
            if (kept != 0u) {
                tl_scroll_(&g, 0.0f);
                (void)tl_settle_(&g);
                tl_scroll_(&g, start);
                (void)tl_settle_(&g);
            }
            for (i = 0u; i < 1200u; ++i) {
                const TlItem_ *it;
                tl_size_(&g, floorf(w + 300.0f * sinf((float)i * 0.02f)), 500.0f);
                tl_frame_(&g);
                it = tl_item_(&g, item);
                if (it == NULL || fabsf(it->r.y) > 0.51f) lost++;
            }
            LNV_CHECK_EQ_U64(lost, 0u);
            tl_size_(&g, w, 500.0f);
            (void)tl_settle_(&g);
            LNV_CHECK_NEAR(tl_at_(&g), start, 0.05f);
            tl_close_(&g);
        }
    }
}

/* A key that did not have to scroll is not what the next resize goes by. */
static void test_tiles_key_then_resize(void)
{
    float at[2];
    uint32_t k;
    for (k = 0u; k < 2u; ++k) {
        TlRig_ g;
        float before;
        tl_open_(&g, 10000u, 1000.0f, 700.0f, false);
        tl_tiles_(&g, 150.0f, 16.0f, 16.0f, 1.0f, 40.0f);
        (void)tl_settle_(&g);
        LNV_CHECK_OK(lnv_list_view_scroll_to_index(g.ui, g.list, 5000u, LNV_LIST_SCROLL_START, false));
        (void)tl_settle_(&g);
        before = tl_at_(&g);
        if (k == 1u) {
            tl_click_(&g, 5013u, 0u);
            (void)tl_settle_(&g);
            LNV_CHECK_EQ_U64(tl_key_down_(&g, LNV_KEY_RIGHT, 0u), 5014u);
            (void)tl_settle_(&g);
            LNV_CHECK_NEAR(tl_at_(&g), before, 0.0f);
        }
        tl_size_(&g, 800.0f, 700.0f);
        (void)tl_settle_(&g);
        at[k] = tl_at_(&g);
        tl_close_(&g);
    }
    LNV_CHECK_NEAR(at[1], at[0], 0.01f);
}

/* From a plain list to a grid and back: the item at the start of the view stays there as well. */
static void test_tiles_on_and_off(void)
{
    TlRig_ g;
    tl_open_(&g, 4000u, 400.0f, 300.0f, false);
    tl_tiles_(&g, 0.0f, 10.0f, 0.0f, 1.0f, 30.0f);
    (void)tl_settle_(&g);
    tl_scroll_(&g, 30.0f * 1000.0f);
    (void)tl_settle_(&g);
    LNV_CHECK_NEAR(tl_there_(&g, 1000u)->r.y, 0.0f, 0.0f);
    LNV_CHECK_OK(lnv_node_set_float(g.ui, g.list, LNV_PROP_MIN_TILE_EXTENT, 90.0f));
    (void)tl_settle_(&g);
    tl_check_tiles_(&g, 400.0, 4u, 10.0, 0.0, 122.5, false);
    LNV_CHECK_NEAR(tl_there_(&g, 1000u)->r.y, 0.0f, 0.51f);
    LNV_CHECK_OK(lnv_node_set_float(g.ui, g.list, LNV_PROP_MIN_TILE_EXTENT, 0.0f));
    (void)tl_settle_(&g);
    LNV_CHECK_NEAR(tl_there_(&g, 1000u)->r.y, 0.0f, 0.51f);

    /* Left and right are for others in a plain list. */
    LNV_CHECK_OK(lnv_node_focus(g.ui, g.list, LNV_FOCUS_PROGRAM));
    tl_click_(&g, 1002u, 0u);
    LNV_CHECK_EQ_U64(tl_key_down_(&g, LNV_KEY_RIGHT, 0u), 1002u);
    LNV_CHECK_EQ_U64(tl_key_down_(&g, LNV_KEY_LEFT, 0u), 1002u);
    LNV_CHECK_EQ_U64(tl_key_down_(&g, LNV_KEY_DOWN, 0u), 1003u);

    /* The grid is set up and told where to go in one step, before and after the first layout. */
    LNV_CHECK_OK(lnv_node_set_float(g.ui, g.list, LNV_PROP_MIN_TILE_EXTENT, 90.0f));
    LNV_CHECK_OK(lnv_list_view_scroll_to_index(g.ui, g.list, 3001u, LNV_LIST_SCROLL_START, false));
    (void)tl_settle_(&g);
    LNV_CHECK_NEAR(tl_there_(&g, 3001u)->r.y, 0.0f, 0.51f);
    LNV_CHECK_OK(lnv_node_set_float(g.ui, g.list, LNV_PROP_MIN_TILE_EXTENT, 0.0f));
    LNV_CHECK_OK(lnv_list_view_scroll_to_index(g.ui, g.list, 2001u, LNV_LIST_SCROLL_START, false));
    (void)tl_settle_(&g);
    LNV_CHECK_NEAR(tl_there_(&g, 2001u)->r.y, 0.0f, 0.51f);
    tl_close_(&g);

    tl_open_(&g, 4000u, 400.0f, 300.0f, false);
    tl_tiles_(&g, 90.0f, 10.0f, 0.0f, 1.0f, 30.0f);
    LNV_CHECK_OK(lnv_list_view_scroll_to_index(g.ui, g.list, 3001u, LNV_LIST_SCROLL_START, false));
    (void)tl_settle_(&g);
    LNV_CHECK_NEAR(tl_there_(&g, 3001u)->r.y, 0.0f, 0.51f);
    tl_close_(&g);
}

/* Rows of measured heights get another height, or another guess: the item at the start of the view stays there, also if
 * someone scrolls in the same frame. */
static void test_tiles_new_heights_keep_place(void)
{
    static const LnvPropId props[] = {LNV_PROP_TILE_ASPECT, LNV_PROP_ITEM_EXTENT, LNV_PROP_ESTIMATED_ITEM_EXTENT};
    static const float values[] = {1.0f, 120.0f, 70.0f};
    uint32_t i, scrolls;
    for (i = 0u; i < 3u; ++i) {
        for (scrolls = 0u; scrolls < 2u; ++scrolls) {
            TlRig_ g;
            tl_open_(&g, 4000u, 400.0f, 300.0f, false);
            g.measured = true;
            tl_tiles_(&g, 90.0f, 10.0f, 10.0f, 0.0f, 0.0f);
            (void)tl_settle_(&g);
            LNV_CHECK_OK(lnv_list_view_scroll_to_index(g.ui, g.list, 2000u, LNV_LIST_SCROLL_START, false));
            (void)tl_settle_(&g);
            tl_wheel_(&g, 60.0f); /* of a row of 80, and the next one has 65 */
            (void)tl_settle_(&g);
            LNV_CHECK_NEAR(tl_share_(&g, 2000u, 10.0), 60.0 / 90.0, 0.012);
            LNV_CHECK_OK(lnv_node_set_float(g.ui, g.list, props[i], values[i]));
            if (scrolls != 0u) tl_wheel_(&g, 60.0f);
            tl_frame_(&g);
            LNV_CHECK_NEAR(tl_share_(&g, scrolls != 0u ? 2004u : 2000u, 10.0), scrolls != 0u ? 30.0 / 75.0 : 60.0 / 90.0, 0.012);
            (void)tl_settle_(&g);
            LNV_CHECK_NEAR(tl_share_(&g, scrolls != 0u ? 2004u : 2000u, 10.0), scrolls != 0u ? 30.0 / 75.0 : 60.0 / 90.0, 0.012);
            tl_close_(&g);
        }
    }
}

/* scroll_to_index brings the row of the item to where it was asked to be. */
static void test_tiles_scroll_to(void)
{
    static const LnvListScrollAlign to[] = {LNV_LIST_SCROLL_START, LNV_LIST_SCROLL_CENTER, LNV_LIST_SCROLL_END, LNV_LIST_SCROLL_NEAREST};
    uint32_t measured, animate, a, i;
    for (measured = 0u; measured < 2u; ++measured) {
        for (animate = 0u; animate < 2u; ++animate) {
            TlRig_ g;
            tl_open_(&g, 2000u, 400.0f, 300.0f, false);
            g.measured = measured != 0u;
            tl_tiles_(&g, 90.0f, 10.0f, 10.0f, measured != 0u ? 0.0f : 0.5f, 0.0f);
            (void)tl_settle_(&g);
            for (a = 0u; a < 4u; ++a) {
                for (i = 0u; i < 4u; ++i) { /* each item of the row */
                    const TlItem_ *it;
                    LNV_CHECK_OK(lnv_list_view_scroll_to_index(g.ui, g.list, a == 3u ? 1600u + i : 1000u + i, to[a], animate != 0u));
                    (void)tl_settle_(&g);
                    it = tl_item_(&g, a == 3u ? 1600u + i : 1000u + i);
                    LNV_CHECK(it != NULL);
                    if (it == NULL) continue;
                    LNV_CHECK_NEAR(it->r.x, (float)i * 102.5f, 0.51f);
                    if (a == 0u) LNV_CHECK_NEAR(it->r.y, 0.0f, 0.51f);
                    if (a == 1u) LNV_CHECK_NEAR(it->r.y + 0.5f * it->r.h, 150.0f, 0.51f);
                    if (a >= 2u) LNV_CHECK_NEAR(it->r.y + it->r.h, 300.0f, 0.51f);
                }
            }
            tl_close_(&g);
        }
    }
}

static uint32_t tl_rand_(uint32_t *seed)
{
    *seed = *seed * 1664525u + 1013904223u;
    return *seed >> 8;
}

/* One change of the model, as an app would make it. */
static void tl_change_(TlRig_ *g, LnvListChangeKind kind, uint32_t at, uint32_t count, uint32_t to)
{
    TlModel_ *m = &g->m;
    LnvListChange c;
    uint32_t i;
    memset(&c, 0, sizeof(c));
    c.kind = kind;
    c.index = at;
    c.count = count;
    c.to_index = to;
    if (kind == LNV_LIST_CHANGE_INSERT) {
        memmove(m->ids + at + count, m->ids + at, (size_t)(m->count - at) * sizeof(uint32_t));
        for (i = 0u; i < count; ++i) m->ids[at + i] = m->next_id++ % TL_IDS;
        m->count += count;
    } else if (kind == LNV_LIST_CHANGE_REMOVE) {
        memmove(m->ids + at, m->ids + at + count, (size_t)(m->count - at - count) * sizeof(uint32_t));
        m->count -= count;
    } else {
        static uint32_t part[TL_IDS];
        memcpy(part, m->ids + at, (size_t)count * sizeof(uint32_t));
        memmove(m->ids + at, m->ids + at + count, (size_t)(m->count - at - count) * sizeof(uint32_t));
        memmove(m->ids + to + count, m->ids + to, (size_t)(m->count - count - to) * sizeof(uint32_t));
        memcpy(m->ids + to, part, (size_t)count * sizeof(uint32_t));
    }
    m->changed(m->user, &c);
}

/* Items come, go and move while the grid is somewhere in the middle: the rows stay consistent, every item shows what the
 * model has there, and the item that was first in view keeps its height on the screen. */
static void test_tiles_model_changes(void)
{
    uint32_t measured, seed = 12345u;
    for (measured = 0u; measured < 2u; ++measured) {
        TlRig_ g;
        uint32_t round, i, held = UINT32_MAX;
        tl_open_(&g, 0u, 400.0f, 300.0f, false);
        g.measured = measured != 0u;
        g.m.listed = true;
        for (i = 0u; i < 1000u; ++i) g.m.ids[i] = i;
        g.m.next_id = 1000u;
        g.m.count = 1000u;
        LNV_CHECK_OK(lnv_list_view_set_model(g.ui, g.list, NULL));
        LNV_CHECK_OK(lnv_list_view_set_model(g.ui, g.list, &g.m.base));
        tl_tiles_(&g, 90.0f, 10.0f, 10.0f, measured != 0u ? 0.0f : 0.5f, 0.0f);
        (void)tl_settle_(&g);
        LNV_CHECK_OK(lnv_list_view_scroll_to_index(g.ui, g.list, 500u, LNV_LIST_SCROLL_START, false));
        (void)tl_settle_(&g);
        tl_wheel_(&g, 7.0f);
        (void)tl_settle_(&g);

        for (round = 0u; round < 300u; ++round) {
            uint32_t n = tl_items_(&g), first = 0u, id, count = 1u + tl_rand_(&seed) % 9u, kind = tl_rand_(&seed) % 3u;
            uint32_t at, to = 0u, row = UINT32_MAX, now;
            float y, bottom = 0.0f;
            const TlItem_ *it;
            while (first < n && g_tl_items_[first].r.y + g_tl_items_[first].r.h <= 0.0f) first++;
            LNV_REQUIRE(first < n);
            at = g_tl_items_[first].index;
            y = g_tl_items_[first].r.y;
            id = g.m.ids[at];
            /* The same item for as long as it is in this row: with one item more before it, over and over, the view
               would otherwise go up by a row now and then. */
            for (i = first; i < n && i < first + 4u; ++i) {
                if (g.m.ids[g_tl_items_[i].index] == held) id = held;
            }
            held = id;
            /* Before the row, or far behind it. What happens in the row itself moves its items to other rows. */
            if (kind == 0u && g.m.count < 1500u) {
                tl_change_(&g, LNV_LIST_CHANGE_INSERT, tl_rand_(&seed) % (at + 1u), count, 0u);
            } else if (kind == 1u && at > 100u) {
                tl_change_(&g, LNV_LIST_CHANGE_REMOVE, tl_rand_(&seed) % (at - count), count, 0u);
            } else {
                uint32_t from = tl_rand_(&seed) % (at - count);
                to = round % 2u == 0u ? tl_rand_(&seed) % (at - count) : at + 200u;
                tl_change_(&g, LNV_LIST_CHANGE_MOVE, from, count, to);
            }
            tl_frame_(&g);
            now = tl_index_of_(&g.m.base, (uint64_t)id + 1u);
            it = tl_item_(&g, now);
            LNV_CHECK(it != NULL);
            if (it != NULL) LNV_CHECK_NEAR(it->r.y, y, 1.01f);
            (void)tl_settle_(&g);

            n = tl_items_(&g);
            for (i = 0u; i < n; ++i) {
                const TlItem_ *c = &g_tl_items_[i];
                LnvValue v;
                if (measured != 0u) {
                    LNV_CHECK_OK(lnv_node_get(g.ui, c->node, LNV_PROP_MIN_HEIGHT, &v));
                    LNV_CHECK_NEAR(v.u.length.value, tl_height_(g.m.ids[c->index]), 0.0f);
                }
                LNV_CHECK_NEAR(c->r.x, (float)(c->index % 4u) * 102.5f, 0.51f);
                if (c->index / 4u != row) {
                    if (row != UINT32_MAX) LNV_CHECK_NEAR(c->r.y, bottom + 10.0f, 1.01f);
                    row = c->index / 4u;
                } else {
                    LNV_CHECK_NEAR(c->r.y, g_tl_items_[i - 1u].r.y, 0.0f);
                }
                bottom = c->r.y + c->r.h;
            }
            if (lnv_test_current_failed()) break;
        }
        /* The end is where the last row ends. */
        tl_end_(&g);
        {
            const TlItem_ *last = tl_item_(&g, g.m.count - 1u);
            LNV_CHECK(last != NULL);
            if (last != NULL) LNV_CHECK_NEAR(last->r.y + last->r.h, 300.0f, 0.51f);
        }
        tl_close_(&g);
    }
}

/* With insets the columns share what is left between them; rows go on behind them, where they can be clicked as well. */
static void test_tiles_insets(void)
{
    uint32_t rtl, i, n;
    for (rtl = 0u; rtl < 2u; ++rtl) {
        double tile = (340.0 - 2.0 * 10.0) / 3.0;
        TlRig_ g;
        LnvValue v;
        float at;
        tl_open_(&g, 100u, 400.0f, 300.0f, rtl != 0u);
        memset(&v, 0, sizeof(v));
        v.type = LNV_VALUE_THICKNESS;
        v.u.thickness = lnv_thickness(20.0f, 30.0f, 40.0f, 50.0f);
        LNV_CHECK_OK(lnv_node_set(g.ui, g.list, LNV_PROP_CONTENT_INSETS, &v));
        tl_tiles_(&g, 90.0f, 10.0f, 10.0f, 0.0f, 60.0f);
        for (i = 0u; i < 3u; ++i) {
            uint32_t k;
            if (i == 1u) tl_scroll_(&g, 100.0f);
            if (i == 2u) tl_end_(&g);
            (void)tl_settle_(&g);
            at = tl_at_(&g);
            n = tl_items_(&g);
            LNV_REQUIRE(n > 0u);
            for (k = 0u; k < n; ++k) {
                uint32_t col = g_tl_items_[k].index % 3u;
                LNV_CHECK_NEAR(g_tl_items_[k].r.x, 20.0 + (double)(rtl != 0u ? 2u - col : col) * (tile + 10.0), 0.51);
                LNV_CHECK_NEAR(g_tl_items_[k].r.w, tile, 1.01);
                LNV_CHECK_NEAR(g_tl_items_[k].r.y, 30.0f + (float)(g_tl_items_[k].index / 3u) * 70.0f - at, 0.51f);
            }
            LNV_CHECK(g_tl_items_[0].index == 0u || g_tl_items_[0].r.y <= 0.0f);
            LNV_CHECK(g_tl_items_[n - 1u].index == 99u || g_tl_items_[n - 1u].r.y + g_tl_items_[n - 1u].r.h >= 300.0f);
            if (i == 1u) { /* the first row ends at -10, the second one at 60, under the inset of 30 for the most part */
                LnvRect r = tl_there_(&g, 4u)->r;
                LNV_CHECK_NEAR(r.y, 0.0f, 0.51f);
                tl_click_(&g, 4u, 0u);
                LNV_CHECK_EQ_U64(lnv_list_view_focused_index(g.ui, g.list), 4u);
                tl_scroll_(&g, 100.0f);
                (void)tl_settle_(&g);
            }
        }
        LNV_CHECK_NEAR(tl_there_(&g, 99u)->r.y + 60.0f, 250.0f, 0.51f); /* above the bottom inset */

        /* Also with next to nothing prepared outside the view there are tiles behind a high inset. */
        v.u.thickness = lnv_thickness(0.0f, 200.0f, 0.0f, 0.0f);
        LNV_CHECK_OK(lnv_node_set(g.ui, g.list, LNV_PROP_CONTENT_INSETS, &v));
        LNV_CHECK_OK(lnv_node_set_float(g.ui, g.list, LNV_PROP_OVERSCAN, 1.0f));
        tl_scroll_(&g, 700.0f);
        (void)tl_settle_(&g);
        n = tl_items_(&g);
        LNV_CHECK(n > 0u && g_tl_items_[0].index > 0u && g_tl_items_[0].r.y <= 0.0f);
        tl_close_(&g);

        /* A page is as many rows as fit with the gaps between them: 4 x 50 + 3 x 10. */
        tl_open_(&g, 100u, 400.0f, 230.0f, rtl != 0u);
        tl_tiles_(&g, 90.0f, 10.0f, 10.0f, 0.0f, 50.0f);
        (void)tl_settle_(&g);
        LNV_CHECK_OK(lnv_node_focus(g.ui, g.list, LNV_FOCUS_PROGRAM));
        LNV_CHECK_EQ_U64(tl_key_down_(&g, LNV_KEY_HOME, 0u), 0u);
        LNV_CHECK_EQ_U64(tl_key_down_(&g, LNV_KEY_PAGEDOWN, 0u), 16u);
        tl_close_(&g);
    }
}

static void tl_pointer_(TlRig_ *g, LnvEventType type, float x, float y)
{
    LnvRect b = lnv_node_window_bounds(g->ui, g->list);
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.timestamp_ns = g->t;
    ev.u.pointer.pointer_id = 1u;
    ev.u.pointer.x = b.x + x;
    ev.u.pointer.y = b.y + y;
    ev.u.pointer.button = type == LNV_EVENT_POINTER_MOVE ? LNV_BUTTON_NONE : LNV_BUTTON_LEFT;
    LNV_CHECK_OK(lnv_ui_push_event(g->ui, &ev));
    tl_frame_(g);
}

/* The bar goes to the last row and back to the first one, also over rows that nobody has measured. */
static void test_tiles_drag_bar(void)
{
    uint32_t rtl, measured, k;
    for (rtl = 0u; rtl < 2u; ++rtl) {
        for (measured = 0u; measured < 2u; ++measured) {
            const float x = 396.0f; /* at the right in both directions */
            const TlItem_ *last;
            TlRig_ g;
            tl_open_(&g, 2000u, 400.0f, 300.0f, rtl != 0u);
            LNV_CHECK_OK(lnv_node_set_enum(g.ui, g.list, LNV_PROP_SCROLL_BAR_STYLE, LNV_PROP_SCROLL_BAR_STYLE_CLASSIC));
            g.measured = measured != 0u;
            tl_tiles_(&g, 90.0f, 10.0f, 10.0f, 0.0f, measured != 0u ? 0.0f : 60.0f);
            (void)tl_settle_(&g);
            LNV_CHECK_EQ_U64(tl_there_(&g, 3u)->index, 3u); /* four in a row beside the bar */
            for (k = 0u; k < 2u; ++k) {
                tl_pointer_(&g, LNV_EVENT_POINTER_DOWN, x, 5.0f);
                tl_pointer_(&g, LNV_EVENT_POINTER_MOVE, x, 150.0f);
                LNV_CHECK(tl_item_(&g, 0u) == NULL && tl_item_(&g, 1999u) == NULL);
                tl_pointer_(&g, LNV_EVENT_POINTER_MOVE, x, 400.0f);
                tl_pointer_(&g, LNV_EVENT_POINTER_MOVE, x, 401.0f);
                tl_pointer_(&g, LNV_EVENT_POINTER_MOVE, x, 402.0f);
                last = tl_item_(&g, 1999u);
                LNV_CHECK(last != NULL && last->r.y < 300.0f);
                if (last != NULL && measured == 0u) LNV_CHECK_NEAR(last->r.y + last->r.h, 300.0f, 0.51f);
                tl_pointer_(&g, LNV_EVENT_POINTER_MOVE, x, -50.0f);
                LNV_CHECK_NEAR(tl_at_(&g), 0.0f, 0.0f);
                LNV_CHECK(tl_item_(&g, 0u) != NULL);
                tl_pointer_(&g, LNV_EVENT_POINTER_UP, x, -50.0f);
                (void)tl_settle_(&g);
                LNV_CHECK_NEAR(tl_at_(&g), 0.0f, 0.0f);
            }
            tl_close_(&g);
        }
    }
}

/* The item that a resize goes back to is the one that was first in view, until someone scrolls. */
static void test_tiles_anchor(void)
{
    uint32_t scrolled;
    for (scrolled = 0u; scrolled < 2u; ++scrolled) {
        TlRig_ g;
        tl_open_(&g, 400u, 100.0f, 300.0f, false);
        tl_tiles_(&g, 90.0f, 10.0f, 0.0f, 0.0f, 50.0f);
        (void)tl_settle_(&g);
        tl_wheel_(&g, 150.0f);
        (void)tl_settle_(&g);
        LNV_CHECK_NEAR(tl_there_(&g, 3u)->r.y, 0.0f, 0.0f);
        tl_size_(&g, 400.0f, 300.0f); /* it is the last one of the first row now */
        (void)tl_settle_(&g);
        LNV_CHECK_NEAR(tl_at_(&g), 0.0f, 0.0f);
        if (scrolled != 0u) {
            tl_wheel_(&g, 20.0f);
            (void)tl_settle_(&g);
            tl_wheel_(&g, -20.0f);
            (void)tl_settle_(&g);
        }
        tl_size_(&g, 100.0f, 300.0f);
        (void)tl_settle_(&g);
        LNV_CHECK_NEAR(tl_at_(&g), scrolled != 0u ? 0.0f : 150.0f, 0.0f);

        /* Less height at the end: the position stays, and with more it goes back no further than it has to. */
        tl_size_(&g, 400.0f, 300.0f);
        tl_end_(&g);
        LNV_CHECK_NEAR(tl_at_(&g), 100.0f * 50.0f - 300.0f, 0.0f);
        tl_size_(&g, 400.0f, 120.0f);
        (void)tl_settle_(&g);
        LNV_CHECK_NEAR(tl_at_(&g), 100.0f * 50.0f - 300.0f, 0.0f);
        tl_size_(&g, 400.0f, 500.0f);
        (void)tl_settle_(&g);
        LNV_CHECK_NEAR(tl_at_(&g), 100.0f * 50.0f - 500.0f, 0.0f);
        tl_size_(&g, 100.0f, 500.0f); /* and it is the item that is first in view now that keeps its place */
        (void)tl_settle_(&g);
        LNV_CHECK_NEAR(tl_at_(&g), 360.0f * 50.0f, 0.0f);
        tl_close_(&g);
    }
}

/* The tiles change, and before the list is laid out again it is scrolled, or the model changes. Near the end, where the new
 * layout is much shorter: the position still counts in the old one, and the item that it leads to is the one in view. */
static void test_tiles_change_and_scroll(void)
{
    static const float from[] = {190.0f, 0.0f, 90.0f}, to[] = {90.0f, 90.0f, 0.0f}; /* 0: a plain list */
    static const uint32_t cols_of[] = {2u, 1u, 4u};
    uint32_t c, insert;
    for (c = 0u; c < 3u; ++c) {
        for (insert = 0u; insert < 2u; ++insert) {
            uint32_t cols = cols_of[c], first = 3800u, i;
            const TlItem_ *it;
            TlRig_ g;
            tl_open_(&g, 0u, 400.0f, 300.0f, false);
            g.m.listed = true;
            for (i = 0u; i < 4000u; ++i) g.m.ids[i] = i;
            g.m.next_id = 4000u;
            g.m.count = 4000u;
            tl_measured_(&g, false); /* set the model again: it has items now */
            tl_tiles_(&g, from[c], 10.0f, 0.0f, 0.0f, 50.0f);
            (void)tl_settle_(&g);
            tl_scroll_(&g, (float)(first / cols) * 50.0f);
            (void)tl_settle_(&g);
            LNV_CHECK_NEAR(tl_there_(&g, first)->r.y, 0.0f, 0.0f);

            LNV_CHECK_OK(lnv_node_set_float(g.ui, g.list, LNV_PROP_MIN_TILE_EXTENT, to[c]));
            if (insert != 0u) {
                tl_change_(&g, LNV_LIST_CHANGE_INSERT, 10u, 8u, 0u);
                first += 8u;
            } else {
                tl_wheel_(&g, 100.0f);
                first += 2u * cols;
            }
            tl_frame_(&g);
            it = tl_item_(&g, first);
            LNV_CHECK(it != NULL);
            if (it != NULL) LNV_CHECK_NEAR(it->r.y, 0.0f, 0.51f);
            (void)tl_settle_(&g);
            it = tl_item_(&g, first);
            LNV_CHECK(it != NULL && fabsf(it->r.y) <= 0.51f);
            tl_close_(&g);
        }
    }
}

/* Rows are counted, not items: 100 rows of 80 and then 100 of 20, with gaps of 10. Items that come or move within the first
 * ones do not make a row of 20 one of 80, or the other way round. */
static void test_tiles_heights_by_row(void)
{
    uint32_t insert, i;
    for (insert = 0u; insert < 2u; ++insert) {
        uint32_t high = 0u, low = 0u;
        TlRig_ g;
        tl_open_(&g, 0u, 400.0f, 300.0f, false);
        g.m.listed = true;
        for (i = 0u; i < 2100u; ++i) {
            if (tl_height_(i) == 80.0f && high < 400u) g.m.ids[high++] = i;
            if (tl_height_(i) == 20.0f && low < 400u) g.m.ids[400u + low++] = i;
        }
        LNV_REQUIRE(high == 400u && low == 400u);
        g.m.next_id = 2100u;
        g.m.count = 800u;
        tl_measured_(&g, true);
        tl_tiles_(&g, 90.0f, 10.0f, 10.0f, 0.0f, 0.0f);
        (void)tl_settle_(&g);
        for (i = 0u; i < 800u; i += 8u) { /* see all of them */
            LNV_CHECK_OK(lnv_list_view_scroll_to_index(g.ui, g.list, i, LNV_LIST_SCROLL_START, false));
            (void)tl_settle_(&g);
        }
        LNV_CHECK_OK(lnv_list_view_scroll_to_index(g.ui, g.list, 600u, LNV_LIST_SCROLL_START, false));
        (void)tl_settle_(&g);
        LNV_CHECK_NEAR(tl_at_(&g), 100.0f * 90.0f + 50.0f * 30.0f, 0.51f);
        if (insert != 0u) { /* 25 rows more before the one in view */
            tl_change_(&g, LNV_LIST_CHANGE_INSERT, 50u, 100u, 0u);
            (void)tl_settle_(&g);
            LNV_CHECK_NEAR(tl_at_(&g), 100.0f * 90.0f + 75.0f * 30.0f, 100.0f);
        } else {
            tl_change_(&g, LNV_LIST_CHANGE_MOVE, 50u, 50u, 150u);
            (void)tl_settle_(&g);
            LNV_CHECK_NEAR(tl_at_(&g), 100.0f * 90.0f + 50.0f * 30.0f, 0.51f);
        }
        tl_close_(&g);
    }
}

/* What is known about the rows that are not in view: it stays as a guess when items come, go and move, as the thumb would
 * jump otherwise; it goes with the columns that it was for, and its memory with the need for it. */
static void test_tiles_known_heights(void)
{
    uint32_t kind, i, n;
    for (kind = 0u; kind < 4u; ++kind) {
        float was, at;
        TlRig_ g;
        tl_open_(&g, 0u, 400.0f, 300.0f, false);
        g.m.listed = true;
        for (i = 0u; i < 800u; ++i) g.m.ids[i] = i;
        g.m.next_id = 800u;
        g.m.count = 800u;
        tl_measured_(&g, true);
        tl_tiles_(&g, 90.0f, 10.0f, 10.0f, 0.0f, 0.0f);
        (void)tl_settle_(&g);
        for (i = 0u; i < 200u; i += 3u) { /* see all of them */
            LNV_CHECK_OK(lnv_list_view_scroll_to_index(g.ui, g.list, 4u * i, LNV_LIST_SCROLL_START, false));
            (void)tl_settle_(&g);
        }
        LNV_CHECK_OK(lnv_list_view_scroll_to_index(g.ui, g.list, 400u, LNV_LIST_SCROLL_START, false));
        (void)tl_settle_(&g);
        was = tl_at_(&g);
        LNV_CHECK(was > 100.0f * 70.0f); /* 100 rows, 65 to 80 high for the most part, and not 32 */
        if (kind < 3u) {
            tl_change_(&g, kind == 0u ? LNV_LIST_CHANGE_INSERT : (kind == 1u ? LNV_LIST_CHANGE_REMOVE : LNV_LIST_CHANGE_MOVE), 1u, 1u, 700u);
            (void)tl_settle_(&g);
            LNV_CHECK_NEAR(tl_at_(&g), was, 200.0f);
        } else {
            int64_t live = 0;
            double known = 0.0;
            tl_size_(&g, 800.0f, 300.0f); /* eight in a row */
            tl_frame_(&g);
            n = tl_items_(&g); /* more than it needs: the next frame gives some of those back, and their heights stay known */
            for (i = 0u; i < n && g_tl_items_[i].index < 400u; i += 8u) known += (double)g_tl_items_[i].r.h - 32.0;
            LNV_CHECK(known > 150.0);
            (void)tl_settle_(&g);
            at = tl_at_(&g);
            LNV_CHECK_NEAR(at, 50.0 * 42.0 + known, 150.0);
            /* Twice, as the pool for items that are not in view grows the first time. */
            for (i = 0u; i < 2u; ++i) {
                LNV_CHECK_OK(lnv_node_set_float(g.ui, g.list, LNV_PROP_TILE_ASPECT, 0.0f));
                (void)tl_settle_(&g);
                live = g.mem.live;
                LNV_CHECK_OK(lnv_node_set_float(g.ui, g.list, LNV_PROP_TILE_ASPECT, 1.0f));
                (void)tl_settle_(&g);
            }
            LNV_CHECK(g.mem.live <= live - 100 * (int64_t)sizeof(float));
        }
        tl_close_(&g);
    }
}

/* A million items cost no more than a thousand: neither memory, nor questions to the model, nor nodes. */
static void test_tiles_a_million(void)
{
    static TlRig_ g[2];
    uint64_t asked[2][3], calls[2][3];
    int64_t live[2];
    uint32_t k, s;
    for (k = 0u; k < 2u; ++k) {
        uint32_t count = k == 0u ? 1000u : 1000000u;
        tl_open_(&g[k], count, 1000.0f, 700.0f, false);
        tl_tiles_(&g[k], 160.0f, 16.0f, 16.0f, 1.0f, 40.0f);
        for (s = 0u; s < 3u; ++s) {
            uint64_t a = g_tl_asked_, c = g[k].mem.calls;
            if (s > 0u) LNV_CHECK_OK(lnv_list_view_scroll_to_index(g[k].ui, g[k].list, s == 1u ? count / 2u : count - 1u, LNV_LIST_SCROLL_END, false));
            (void)tl_settle_(&g[k]);
            asked[k][s] = g_tl_asked_ - a;
            calls[k][s] = g[k].mem.calls - c;
        }
        LNV_CHECK(tl_item_(&g[k], count - 1u) != NULL);
        LNV_CHECK_NEAR(tl_there_(&g[k], count - 1u)->r.x, 812.8f, 0.51f); /* the fifth of 187.2 with gaps of 16 */
        LNV_CHECK_NEAR(tl_there_(&g[k], count - 1u)->r.y + tl_there_(&g[k], count - 1u)->r.h, 700.0f, 0.51f);
        live[k] = g[k].mem.live;
    }
    for (s = 0u; s < 3u; ++s) {
        LNV_CHECK_EQ_U64(asked[1][s], asked[0][s]);
        LNV_CHECK_EQ_U64(calls[1][s], calls[0][s]);
    }
    LNV_CHECK_EQ_U64(g[1].creates, g[0].creates);
    LNV_CHECK_EQ_U64(g[1].binds, g[0].binds);
    LNV_CHECK(live[1] == live[0]);
    for (k = 0u; k < 2u; ++k) tl_close_(&g[k]);
}

/* 10,000 covers, one view further: each frame binds exactly the tiles that come in, and nothing is created or allocated. */
static void test_tiles_steady_scroll(void)
{
    TlRig_ g;
    uint32_t i, frames = 0u, bound = 0u;
    tl_open_(&g, 10000u, 1000.0f, 700.0f, false);
    tl_tiles_(&g, 160.0f, 16.0f, 16.0f, 1.0f, 40.0f); /* 5 columns of 187.2, rows of 227.2 and 16 */
    (void)tl_settle_(&g);
    for (i = 0u; i < 60u; ++i) { /* there and back once, so that everything is warm */
        tl_wheel_(&g, i < 40u ? 97.0f : -97.0f);
        tl_frame_(&g);
    }
    for (i = 0u; i < 40u; ++i) {
        uint32_t binds = g.binds, creates = g.creates, n = tl_items_(&g), first = g_tl_items_[0].index, end = first + n, fresh;
        uint64_t calls = g.mem.calls;
        tl_wheel_(&g, 17.5f); /* 40 x 17.5 = 700 */
        tl_frame_(&g);
        LNV_CHECK_EQ_U64(g.mem.calls, calls);
        n = tl_items_(&g);
        fresh = g_tl_items_[0].index + n - end;
        LNV_CHECK(g_tl_items_[0].index >= first && fresh % 5u == 0u && fresh <= 5u);
        LNV_CHECK_EQ_U64(g.binds - binds, fresh);
        LNV_CHECK_EQ_U64(g.creates, creates);
        frames++;
        bound += fresh;
    }
    LNV_CHECK(bound >= 10u && bound <= 20u); /* 700 / 243.2 rows of five */
    (void)printf("  tiles_steady_scroll: %u frames, %u bound, 0 created, 0 allocations\n", frames, bound);
    tl_close_(&g);
}

/* Whether there is a scrollbar depends on the columns, and these on the scrollbar. It comes to rest. */
static void test_tiles_and_the_bar(void)
{
    TlRig_ g;
    uint32_t i;
    LnvSemanticInfo info;
    tl_open_(&g, 8u, 400.0f, 210.0f, false); /* four in a row and two rows: 2 x 100 + 10, exactly */
    LNV_CHECK_OK(lnv_node_set_enum(g.ui, g.list, LNV_PROP_SCROLL_BAR_STYLE, LNV_PROP_SCROLL_BAR_STYLE_CLASSIC));
    tl_tiles_(&g, 100.0f, 0.0f, 10.0f, 1.0f, 0.0f);
    LNV_CHECK(tl_settle_(&g) < 4);
    tl_check_tiles_(&g, 400.0, 4u, 0.0, 10.0, 100.0, false);
    info = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(g.ui, lnv_semantic_id_node(g.list), &info));
    LNV_CHECK_NEAR(info.scroll_v_percent, -1.0f, 0.0f);

    /* Two DIP less, and the bar leaves room for three only: three rows. */
    tl_size_(&g, 400.0f, 208.0f);
    LNV_CHECK(tl_settle_(&g) < 4);
    tl_check_tiles_(&g, 392.0, 3u, 0.0, 10.0, 392.0 / 3.0, false);
    LNV_CHECK_OK(lnv_ui_semantic_info(g.ui, lnv_semantic_id_node(g.list), &info));
    LNV_CHECK_NEAR(info.scroll_v_percent, 0.0f, 0.0f);

    /* With the bar the tiles become smaller, and all of them would fit: it stays all the same, or it would flicker. */
    tl_tiles_(&g, 90.0f, 0.0f, 10.0f, 1.0f, 0.0f);
    tl_size_(&g, 400.0f, 209.0f);
    for (i = 0u; i < 5u; ++i) {
        tl_size_(&g, 400.0f, i % 2u == 0u ? 208.5f : 209.0f);
        LNV_CHECK(tl_settle_(&g) < 4);
        tl_check_tiles_(&g, 392.0, 4u, 0.0, 10.0, 98.0, false);
    }

    /* Once there is room for all of them it goes, although what was measured had the bar beside it. */
    tl_measured_(&g, true);
    tl_tiles_(&g, 100.0f, 0.0f, 10.0f, 0.0f, 0.0f);
    tl_size_(&g, 400.0f, 100.0f);
    (void)tl_settle_(&g);
    LNV_CHECK_NEAR(tl_there_(&g, 3u)->r.x, 0.0f, 0.51f); /* three in a row */
    tl_size_(&g, 400.0f, 600.0f);
    LNV_CHECK(tl_settle_(&g) < 6);
    LNV_CHECK_NEAR(tl_there_(&g, 3u)->r.x, 300.0f, 0.51f);

    /* Rows that turn out to be higher than expected need the bar with the first frame that knows. */
    tl_measured_(&g, true);
    tl_tiles_(&g, 90.0f, 0.0f, 10.0f, 0.0f, 0.0f);
    tl_size_(&g, 400.0f, 100.0f);
    LNV_CHECK(tl_settle_(&g) < 6);
    LNV_CHECK_NEAR(tl_there_(&g, 3u)->r.x + tl_there_(&g, 3u)->r.w, 392.0f, 0.51f);
    tl_close_(&g);

    tl_open_(&g, 8u, 400.0f, 100.0f, false);
    LNV_CHECK_OK(lnv_node_set_enum(g.ui, g.list, LNV_PROP_SCROLL_BAR_STYLE, LNV_PROP_SCROLL_BAR_STYLE_CLASSIC));
    g.measured = true;
    tl_tiles_(&g, 90.0f, 0.0f, 10.0f, 0.0f, 0.0f); /* two rows, thought to be 32 high each */
    LNV_CHECK(tl_settle_(&g) < 6);
    LNV_CHECK_NEAR(tl_there_(&g, 3u)->r.x + tl_there_(&g, 3u)->r.w, 392.0f, 0.51f);
    tl_close_(&g);
}

/* Small tiles on a large screen: there are more in view than is usual for a list, and none is missing. */
static void test_tiles_many_in_view(void)
{
    TlRig_ g;
    uint32_t n, cols = 48u;
    tl_open_(&g, 100000u, 1920.0f, 1080.0f, false);
    tl_tiles_(&g, 40.0f, 0.0f, 0.0f, 1.0f, 0.0f);
    (void)tl_settle_(&g);
    tl_scroll_(&g, 40000.0f);
    (void)tl_settle_(&g);
    n = tl_items_(&g);
    LNV_CHECK(g_tl_items_[0].r.y <= 0.0f && g_tl_items_[n - 1u].r.y + 40.0f >= 1080.0f);
    LNV_CHECK(n >= 27u * cols && n <= 2048u + 2u * cols);
    tl_check_tiles_(&g, 1920.0, cols, 0.0, 0.0, 40.0, false);

    /* Nor in a plain list with very low rows. */
    tl_tiles_(&g, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f);
    tl_scroll_(&g, 40000.0f);
    (void)tl_settle_(&g);
    tl_check_tiles_(&g, 1920.0, 1u, 0.0, 0.0, 1.0, false);
    LNV_CHECK(tl_items_(&g) <= 2050u);
    tl_close_(&g);
}

/* How high a grid wants to be if nothing limits it. */
static void test_tiles_natural_height(void)
{
    TlRig_ g;
    LnvNode outer = {0};
    tl_open_(&g, 10u, 400.0f, 300.0f, false);
    LNV_CHECK_OK(lnv_node_create(g.ui, LNV_WIDGET_SCROLL_VIEW, &outer));
    LNV_CHECK_OK(lnv_node_set_length(g.ui, outer, LNV_PROP_WIDTH, lnv_length_dp(300.0f)));
    LNV_CHECK_OK(lnv_node_set_length(g.ui, outer, LNV_PROP_HEIGHT, lnv_length_dp(50.0f)));
    LNV_CHECK_OK(lnv_node_detach(g.ui, g.list));
    LNV_CHECK_OK(lnv_node_append(g.ui, outer, g.list));
    LNV_CHECK_OK(lnv_node_append(g.ui, lnv_ui_root(g.ui), outer));
    LNV_CHECK_OK(lnv_node_set_length(g.ui, g.list, LNV_PROP_WIDTH, lnv_length_dp(300.0f)));
    LNV_CHECK_OK(lnv_node_set_length(g.ui, g.list, LNV_PROP_HEIGHT, lnv_length(0.0f, LNV_UNIT_AUTO)));
    tl_tiles_(&g, 90.0f, 0.0f, 10.0f, 0.5f, 5.0f); /* four rows of 55 */
    (void)tl_settle_(&g);
    LNV_CHECK_NEAR(lnv_node_window_bounds(g.ui, g.list).h, 4.0f * 55.0f + 30.0f, 0.01f);
    tl_close_(&g);
}

static LnvMeasureResult tl_wplus40_measure_(const LnvWidgetSelf *self, LnvConstraints c)
{
    LnvMeasureResult r;
    float w = isfinite(c.max_width) ? c.max_width : 100.0f;
    LNV_UNUSED(self);
    r.size = lnv_vec2(w, w + 40.0f);
    r.baseline = NAN;
    return r;
}

static LnvResult tl_wplus40_create_(LnvUi *ui, uint32_t view_type, void *user, LnvNode *out_node)
{
    LnvWidgetClassId cls = *(const LnvWidgetClassId *)user;
    LNV_UNUSED(view_type);
    return lnv_node_create(ui, cls, out_node);
}

static void tl_wplus40_bind_(LnvUi *ui, LnvNode item, const LnvListModel *m, uint32_t index, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(item);
    LNV_UNUSED(m);
    LNV_UNUSED(index);
    LNV_UNUSED(user);
}

static LnvResult tl_fixed80_create_(LnvUi *ui, uint32_t view_type, void *user, LnvNode *out_node)
{
    LnvResult r = tl_create_(ui, view_type, user, out_node);
    if (r == LNV_OK) {
        LNV_CHECK_OK(lnv_node_set_length(ui, *out_node, LNV_PROP_MIN_HEIGHT, lnv_length_dp(80.0f)));
    }
    return r;
}

/* KI-379: measured variable-height grid with classic scrollbar must neither flicker at the edge nor hide one layout late. */
static void test_tiles_scrollbar_edge_and_prompt_hide(void)
{
    /* 1. Edge case: 20 items, 700x1068, minTileExtent 150, height = width + 40 -> 5*215=1075 > 1068 without bar,
     * 5*213=1065 <= 1068 with bar. Updating an item 20 times must keep scrollbar state and tile width steady. */
    {
        TlRig_ g;
        LnvWidgetCallbacks cb;
        LnvWidgetClassDesc cd;
        LnvWidgetClassId wcls = 0u;
        LnvListViewDelegate del = lnv_list_view_delegate_default();
        uint32_t k;
        tl_open_(&g, 20u, 700.0f, 1068.0f, false);
        memset(&cb, 0, sizeof(cb));
        cb.size = (uint32_t)sizeof(cb);
        cb.measure = tl_wplus40_measure_;
        memset(&cd, 0, sizeof(cd));
        cd.size = (uint32_t)sizeof(cd);
        cd.name = "TlWPlus40";
        cd.base = "Control";
        cd.content = LNV_CONTENT_NONE;
        cd.callbacks = &cb;
        LNV_CHECK_OK(lnv_ui_register_widget(g.ui, &cd, &wcls));
        del.create_item = tl_wplus40_create_;
        del.bind_item = tl_wplus40_bind_;
        del.user = &wcls;
        LNV_CHECK_OK(lnv_list_view_set_delegate(g.ui, g.list, &del));
        LNV_CHECK_OK(lnv_node_set_enum(g.ui, g.list, LNV_PROP_SCROLL_BAR_STYLE, LNV_PROP_SCROLL_BAR_STYLE_CLASSIC));
        tl_tiles_(&g, 150.0f, 0.0f, 0.0f, 0.0f, 0.0f);
        LNV_CHECK(tl_settle_(&g) < 6);
        LNV_CHECK_NEAR(tl_there_(&g, 0u)->r.w, 173.0f, 0.5f);

        for (k = 0u; k < 20u; ++k) {
            LnvListChange ch;
            int64_t dl = INT64_MAX;
            memset(&ch, 0, sizeof(ch));
            ch.kind = LNV_LIST_CHANGE_UPDATE;
            ch.index = k % 20u;
            ch.count = 1u;
            g.m.changed(g.m.user, &ch);
            tl_frame_(&g);
            LNV_CHECK_NEAR(tl_there_(&g, 0u)->r.w, 173.0f, 0.5f);
            LNV_CHECK(!lnv_ui_needs_frame(g.ui, &dl));
        }

        /* Growing height so all 20 items fit even without the scrollbar (5*215 = 1075 <= 1100) removes the bar cleanly. */
        tl_size_(&g, 700.0f, 1100.0f);
        LNV_CHECK(tl_settle_(&g) < 6);
        LNV_CHECK_NEAR(tl_there_(&g, 0u)->r.w, 175.0f, 0.5f);
        tl_close_(&g);
    }

    /* 2. Prompt hide: 332 items, row height 80, 300x500 -> 1500x3000 (column count changes and all fit -> bar hides). */
    {
        TlRig_ g;
        LnvListViewDelegate del = lnv_list_view_delegate_default();
        tl_open_(&g, 332u, 300.0f, 500.0f, false);
        del.create_item = tl_fixed80_create_;
        del.bind_item = tl_wplus40_bind_;
        del.user = &g;
        LNV_CHECK_OK(lnv_list_view_set_delegate(g.ui, g.list, &del));
        LNV_CHECK_OK(lnv_node_set_enum(g.ui, g.list, LNV_PROP_SCROLL_BAR_STYLE, LNV_PROP_SCROLL_BAR_STYLE_CLASSIC));
        tl_tiles_(&g, 150.0f, 0.0f, 0.0f, 0.0f, 0.0f);
        (void)tl_settle_(&g);
        LNV_CHECK_NEAR(tl_there_(&g, 0u)->r.w, 292.0f, 0.5f);

        tl_size_(&g, 1500.0f, 3000.0f);
        LNV_CHECK(tl_settle_(&g) < 6);
        LNV_CHECK_NEAR(tl_there_(&g, 0u)->r.w, 150.0f, 0.5f);
        tl_close_(&g);
    }
}

LNV_TEST_SUITE(ui_widgets_tiles) = {
    {"ui.widgets.tiles.columns", test_tiles_columns},
    {"ui.widgets.tiles.row_height", test_tiles_row_height},
    {"ui.widgets.tiles.strange_values", test_tiles_strange_values},
    {"ui.widgets.tiles.keyboard", test_tiles_keyboard},
    {"ui.widgets.tiles.horizontal", test_tiles_horizontal},
    {"ui.widgets.tiles.resize_keeps_place", test_tiles_resize_keeps_place},
    {"ui.widgets.tiles.resize_many_times", test_tiles_resize_many_times},
    {"ui.widgets.tiles.key_then_resize", test_tiles_key_then_resize},
    {"ui.widgets.tiles.new_heights_keep_place", test_tiles_new_heights_keep_place},
    {"ui.widgets.tiles.on_and_off", test_tiles_on_and_off},
    {"ui.widgets.tiles.scroll_to", test_tiles_scroll_to},
    {"ui.widgets.tiles.model_changes", test_tiles_model_changes},
    {"ui.widgets.tiles.insets", test_tiles_insets},
    {"ui.widgets.tiles.drag_bar", test_tiles_drag_bar},
    {"ui.widgets.tiles.anchor", test_tiles_anchor},
    {"ui.widgets.tiles.change_and_scroll", test_tiles_change_and_scroll},
    {"ui.widgets.tiles.known_heights", test_tiles_known_heights},
    {"ui.widgets.tiles.heights_by_row", test_tiles_heights_by_row},
    {"ui.widgets.tiles.a_million", test_tiles_a_million},
    {"ui.widgets.tiles.steady_scroll", test_tiles_steady_scroll},
    {"ui.widgets.tiles.and_the_bar", test_tiles_and_the_bar},
    {"ui.widgets.tiles.many_in_view", test_tiles_many_in_view},
    {"ui.widgets.tiles.natural_height", test_tiles_natural_height},
    {"ui.widgets.tiles.scrollbar_edge_and_prompt_hide", test_tiles_scrollbar_edge_and_prompt_hide},
};
LNV_TEST_SUITE_COUNT(ui_widgets_tiles);
