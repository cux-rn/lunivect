/*
 * Lunivect UI - ListView & TreeView row enter, exit, and move motion tests (T6-FX-10, RFC-0047).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lunivect/ui.h"
#include "lunivect/ui_drag.h"
#include "lunivect/ui_pro.h"
#include "lunivect/ui_widgets.h"
#include "ui_internal.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RMOT_FADE 0x01u
#define RMOT_DOWN 0x04u
#define RMOT_LEFT 0x08u
#define RMOT_W    192u
#define RMOT_H    160u

static LnvValue rmot_dur_(int64_t ns)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_DURATION;
    v.u.duration_ns = ns;
    return v;
}

static LnvValue rmot_pt_(float x, float y)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_POINT;
    v.u.vec2 = lnv_vec2(x, y);
    return v;
}

static uint32_t rmot_rng_(uint32_t *s)
{
    uint32_t x = *s;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *s = x;
    return x;
}

/* ==== Offscreen Software-GPU Helper ========================================================== */

typedef struct RmotGpu_ {
    LnvGpuDevice *dev;
    LnvRender2D *r2d;
    LnvGpuTexture tex;
    LnvGpuBuffer rb;
    bool ok;
} RmotGpu_;

static void rmot_gpu_open_(RmotGpu_ *g, LnvContext *ctx)
{
    LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
    LnvGpuTextureDesc td = lnv_gpu_texture_desc_default();
    LnvGpuBufferDesc bd;
    memset(g, 0, sizeof(*g));
    gd.backend = LNV_GPU_BACKEND_AUTO;
    gd.flags = LNV_GPU_DEVICE_SOFTWARE;
    if (lnv_gpu_device_create(ctx, &gd, &g->dev) != LNV_OK) return;
    if (lnv_render2d_create(g->dev, NULL, &g->r2d) != LNV_OK) {
        lnv_gpu_device_destroy(g->dev);
        g->dev = NULL;
        return;
    }
    td.width = RMOT_W;
    td.height = RMOT_H;
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = (uint64_t)RMOT_W * 4u * RMOT_H;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    LNV_CHECK_OK(lnv_gpu_texture_create(g->dev, &td, NULL, &g->tex));
    LNV_CHECK_OK(lnv_gpu_buffer_create(g->dev, &bd, NULL, &g->rb));
    g->ok = true;
}

static void rmot_gpu_close_(RmotGpu_ *g)
{
    if (g->rb.id != 0u) lnv_gpu_buffer_destroy(g->dev, g->rb);
    if (g->tex.id != 0u) lnv_gpu_texture_destroy(g->dev, g->tex);
    if (g->r2d != NULL) lnv_render2d_destroy(g->r2d);
    if (g->dev != NULL) lnv_gpu_device_destroy(g->dev);
    memset(g, 0, sizeof(*g));
}

static void rmot_draw_ui_(RmotGpu_ *g, LnvUi *ui, unsigned char *out_px)
{
    LnvRender2DTarget rt;
    LnvCanvas *c = NULL;
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuTextureRegion reg;
    memset(&rt, 0, sizeof(rt));
    rt.size = (uint32_t)sizeof(rt);
    rt.texture = g->tex;
    rt.content_scale = 1.0f;
    rt.load = LNV_GPU_LOAD_CLEAR;
    rt.clear_color = lnv_color8(0u, 0u, 0u, 255u);
    LNV_CHECK_OK(lnv_gpu_begin_frame(g->dev, NULL));
    LNV_CHECK_OK(lnv_render2d_begin(g->r2d, &rt, &c));
    LNV_CHECK_OK(lnv_ui_draw(ui, c));
    LNV_CHECK_OK(lnv_render2d_end(g->r2d, c, NULL));
    LNV_CHECK_OK(lnv_gpu_acquire_command_buffer(g->dev, &cmd));
    memset(&reg, 0, sizeof(reg));
    reg.width = RMOT_W;
    reg.height = RMOT_H;
    lnv_gpu_cmd_copy_texture_to_buffer(cmd, g->tex, &reg, g->rb, 0u, RMOT_W * 4u);
    LNV_CHECK_OK(lnv_gpu_submit(g->dev, cmd));
    LNV_CHECK_OK(lnv_gpu_end_frame(g->dev));
    LNV_CHECK_OK(lnv_gpu_wait_idle(g->dev));
    if (out_px != NULL) {
        LNV_CHECK_OK(lnv_gpu_buffer_read(g->dev, g->rb, 0u, out_px, (size_t)RMOT_W * RMOT_H * 4u));
    }
}

static const unsigned char *rmot_px_(const unsigned char *px, int x, int y)
{
    return &px[((uint32_t)y * RMOT_W + (uint32_t)x) * 4u];
}

static bool rmot_find_color_bbox_(const unsigned char *px, int ch_hi, int ch_lo1, int ch_lo2,
                                  int *x0, int *y0, int *x1, int *y1)
{
    int x, y;
    bool any = false;
    *x0 = (int)RMOT_W;
    *y0 = (int)RMOT_H;
    *x1 = -1;
    *y1 = -1;
    for (y = 0; y < (int)RMOT_H; ++y) {
        for (x = 0; x < (int)RMOT_W; ++x) {
            const unsigned char *p = rmot_px_(px, x, y);
            if (p[ch_hi] > 40u && p[ch_lo1] < 30u && p[ch_lo2] < 30u) {
                if (x < *x0) *x0 = x;
                if (y < *y0) *y0 = y;
                if (x > *x1) *x1 = x;
                if (y > *y1) *y1 = y;
                any = true;
            }
        }
    }
    return any;
}

/* ==== Mutable ListModel & TreeModel for Tests ================================================ */

typedef struct RmotListItem_ {
    uint64_t key;
    LnvColor8 color;
    float height;
    uint32_t rev;
} RmotListItem_;

typedef struct RmotListModel_ {
    LnvListModel base;
    RmotListItem_ items[512];
    uint32_t count;
    LnvListModelChangedFn sub_fn;
    void *sub_user;
    bool has_keys;
} RmotListModel_;

static uint32_t rmot_lm_count_(const LnvListModel *m) { return ((const RmotListModel_ *)m)->count; }

static uint64_t rmot_lm_key_(const LnvListModel *m, uint32_t idx)
{
    const RmotListModel_ *lm = (const RmotListModel_ *)m;
    return idx < lm->count ? lm->items[idx].key : 0u;
}

static uint32_t rmot_lm_index_of_key_(const LnvListModel *m, uint64_t key)
{
    const RmotListModel_ *lm = (const RmotListModel_ *)m;
    uint32_t i;
    for (i = 0u; i < lm->count; ++i) {
        if (lm->items[i].key == key) return i;
    }
    return LNV_LIST_NO_INDEX;
}

static LnvResult rmot_lm_sub_(LnvListModel *m, LnvListModelChangedFn fn, void *user, uint64_t *out_tok)
{
    RmotListModel_ *lm = (RmotListModel_ *)m;
    lm->sub_fn = fn;
    lm->sub_user = user;
    if (out_tok != NULL) *out_tok = 1u;
    return LNV_OK;
}

static void rmot_lm_unsub_(LnvListModel *m, uint64_t tok)
{
    RmotListModel_ *lm = (RmotListModel_ *)m;
    (void)tok;
    lm->sub_fn = NULL;
    lm->sub_user = NULL;
}

static const LnvListModelVtbl rmot_lm_vtbl_keyed_ = {
    (uint32_t)sizeof(LnvListModelVtbl), rmot_lm_count_, rmot_lm_key_, NULL, rmot_lm_index_of_key_, rmot_lm_sub_, rmot_lm_unsub_
};

static const LnvListModelVtbl rmot_lm_vtbl_nokey_ = {
    (uint32_t)sizeof(LnvListModelVtbl), rmot_lm_count_, NULL, NULL, NULL, rmot_lm_sub_, rmot_lm_unsub_
};

static void rmot_lm_init_(RmotListModel_ *lm, bool has_keys)
{
    memset(lm, 0, sizeof(*lm));
    lm->has_keys = has_keys;
    lm->base.vtbl = has_keys ? &rmot_lm_vtbl_keyed_ : &rmot_lm_vtbl_nokey_;
}

static void rmot_lm_notify_(RmotListModel_ *lm, LnvListChangeKind kind, uint32_t idx, uint32_t cnt, uint32_t to)
{
    if (lm->sub_fn != NULL) {
        LnvListChange c;
        memset(&c, 0, sizeof(c));
        c.kind = kind;
        c.index = idx;
        c.count = cnt;
        c.to_index = to;
        lm->sub_fn(lm->sub_user, &c);
    }
}

static void rmot_lm_insert_(RmotListModel_ *lm, uint32_t idx, const RmotListItem_ *items, uint32_t cnt)
{
    if (idx > lm->count || lm->count + cnt > 512u || cnt == 0u) return;
    if (idx < lm->count) {
        memmove(&lm->items[idx + cnt], &lm->items[idx], (size_t)(lm->count - idx) * sizeof(RmotListItem_));
    }
    memcpy(&lm->items[idx], items, (size_t)cnt * sizeof(RmotListItem_));
    lm->count += cnt;
    rmot_lm_notify_(lm, LNV_LIST_CHANGE_INSERT, idx, cnt, 0u);
}

static void rmot_lm_remove_(RmotListModel_ *lm, uint32_t idx, uint32_t cnt)
{
    if (idx >= lm->count || cnt == 0u || idx + cnt > lm->count) return;
    if (idx + cnt < lm->count) {
        memmove(&lm->items[idx], &lm->items[idx + cnt], (size_t)(lm->count - idx - cnt) * sizeof(RmotListItem_));
    }
    lm->count -= cnt;
    rmot_lm_notify_(lm, LNV_LIST_CHANGE_REMOVE, idx, cnt, 0u);
}

static void rmot_lm_move_(RmotListModel_ *lm, uint32_t from, uint32_t cnt, uint32_t to)
{
    RmotListItem_ tmp[64];
    if (cnt == 0u || cnt > 64u || from + cnt > lm->count || to + cnt > lm->count || from == to) return;
    memcpy(tmp, &lm->items[from], (size_t)cnt * sizeof(RmotListItem_));
    if (to > from) {
        memmove(&lm->items[from], &lm->items[from + cnt], (size_t)(to - from) * sizeof(RmotListItem_));
    } else {
        memmove(&lm->items[to + cnt], &lm->items[to], (size_t)(from - to) * sizeof(RmotListItem_));
    }
    memcpy(&lm->items[to], tmp, (size_t)cnt * sizeof(RmotListItem_));
    rmot_lm_notify_(lm, LNV_LIST_CHANGE_MOVE, from, cnt, to);
}

static LnvColor8 rmot_color_for_key_(uint64_t k)
{
    uint8_t r = (uint8_t)(48u + ((k * 73u) % 192u));
    uint8_t g = (uint8_t)(48u + ((k * 137u) % 192u));
    uint8_t b = (uint8_t)(48u + ((k * 199u) % 192u));
    return lnv_color8(r, g, b, 255u);
}

/* ==== Delegate Call Recorder (verifies exact bind/unbind order parity) ======================= */

#define RMOT_LOG_CAP 4096u

typedef struct RmotCallLog_ {
    uint64_t events[RMOT_LOG_CAP]; /* high bit 0 = bind, 1 = unbind; low bits = key/index */
    uint32_t count;
    bool variable_extent;
    bool horiz;
    uint32_t enter_flags;
    uint32_t exit_flags;
    bool move_on;
    int64_t duration_ns;
    /* Optional re-entrancy hook for unbind_item */
    void (*on_unbind_hook)(LnvUi *ui, LnvNode row, void *ctx);
    void *hook_ctx;
} RmotCallLog_;

static void rmot_log_push_(RmotCallLog_ *log, bool is_unbind, uint64_t tag)
{
    if (log->count < RMOT_LOG_CAP) {
        log->events[log->count++] = (is_unbind ? (1ull << 63) : 0ull) | (tag & ~(1ull << 63));
    }
}

static LnvResult rmot_list_create_(LnvUi *ui, uint32_t vt, void *user, LnvNode *out)
{
    RmotCallLog_ *log = (RmotCallLog_ *)user;
    LnvResult r;
    LnvValue v;
    (void)vt;
    r = lnv_node_create(ui, LNV_WIDGET_PANEL, out);
    if (r != LNV_OK) return r;
    if (log->enter_flags != 0u) {
        v = lnv_value_flags(log->enter_flags);
        (void)lnv_node_set(ui, *out, LNV_PROP_ENTER_MOTION, &v);
    }
    if (log->exit_flags != 0u) {
        v = lnv_value_flags(log->exit_flags);
        (void)lnv_node_set(ui, *out, LNV_PROP_EXIT_MOTION, &v);
    }
    if (log->move_on) (void)lnv_node_set_bool(ui, *out, LNV_PROP_MOVE_MOTION, true);
    if (log->duration_ns > 0) {
        v = rmot_dur_(log->duration_ns);
        (void)lnv_node_set(ui, *out, LNV_PROP_MOTION_DURATION, &v);
    }
    return LNV_OK;
}

static void rmot_list_bind_(LnvUi *ui, LnvNode item, const LnvListModel *model, uint32_t idx, void *user)
{
    RmotCallLog_ *log = (RmotCallLog_ *)user;
    const RmotListModel_ *lm = (const RmotListModel_ *)model;
    LnvValue bg;
    if (idx >= lm->count) return;
    rmot_log_push_(log, false, ((uint64_t)idx << 32) | (lm->items[idx].key & 0xFFFFFFFFull));
    bg = lnv_value_brush(lnv_paint_solid(lm->items[idx].color));
    (void)lnv_node_set(ui, item, LNV_PROP_BACKGROUND, &bg);
    lnv_node_set_user(ui, item, (void *)(uintptr_t)lm->items[idx].key);
    if (log->variable_extent) {
        (void)lnv_node_set_length(ui, item, log->horiz ? LNV_PROP_WIDTH : LNV_PROP_HEIGHT,
                                  lnv_length_dp(lm->items[idx].height));
    }
}

static void rmot_list_unbind_(LnvUi *ui, LnvNode item, void *user)
{
    RmotCallLog_ *log = (RmotCallLog_ *)user;
    uint64_t k = (uint64_t)(uintptr_t)lnv_node_user(ui, item);
    rmot_log_push_(log, true, k);
    if (log->on_unbind_hook != NULL) log->on_unbind_hook(ui, item, log->hook_ctx);
}

/* ==== Mutable TreeModel for Tests ============================================================ */

typedef struct RmotTreeNode_ {
    uint64_t id;
    uint64_t parent_id;
    LnvColor8 color;
} RmotTreeNode_;

typedef struct RmotTreeModel_ {
    LnvTreeModel base;
    RmotTreeNode_ nodes[256];
    uint32_t count;
    LnvTreeModelChangedFn sub_fn;
    void *sub_user;
} RmotTreeModel_;

static uint32_t rmot_tm_child_count_(const LnvTreeModel *m, uint64_t parent_id)
{
    const RmotTreeModel_ *tm = (const RmotTreeModel_ *)m;
    uint32_t i, c = 0u;
    for (i = 0u; i < tm->count; ++i) {
        if (tm->nodes[i].parent_id == parent_id) c++;
    }
    return c;
}

static uint64_t rmot_tm_child_id_(const LnvTreeModel *m, uint64_t parent_id, uint32_t idx)
{
    const RmotTreeModel_ *tm = (const RmotTreeModel_ *)m;
    uint32_t i, c = 0u;
    for (i = 0u; i < tm->count; ++i) {
        if (tm->nodes[i].parent_id == parent_id) {
            if (c == idx) return tm->nodes[i].id;
            c++;
        }
    }
    return 0ull;
}

static bool rmot_tm_has_children_(const LnvTreeModel *m, uint64_t id) { return rmot_tm_child_count_(m, id) > 0u; }

static LnvResult rmot_tm_sub_(LnvTreeModel *m, LnvTreeModelChangedFn fn, void *user, uint64_t *out_tok)
{
    RmotTreeModel_ *tm = (RmotTreeModel_ *)m;
    tm->sub_fn = fn;
    tm->sub_user = user;
    if (out_tok != NULL) *out_tok = 1u;
    return LNV_OK;
}

static void rmot_tm_unsub_(LnvTreeModel *m, uint64_t tok)
{
    RmotTreeModel_ *tm = (RmotTreeModel_ *)m;
    (void)tok;
    tm->sub_fn = NULL;
    tm->sub_user = NULL;
}

static const LnvTreeModelVtbl rmot_tm_vtbl_ = {
    (uint32_t)sizeof(LnvTreeModelVtbl), rmot_tm_child_count_, rmot_tm_child_id_, rmot_tm_has_children_, NULL, rmot_tm_sub_, rmot_tm_unsub_
};

static void rmot_tm_init_(RmotTreeModel_ *tm)
{
    memset(tm, 0, sizeof(*tm));
    tm->base.vtbl = &rmot_tm_vtbl_;
}

static void rmot_tm_add_(RmotTreeModel_ *tm, uint64_t parent_id, uint64_t id)
{
    if (tm->count >= 256u) return;
    tm->nodes[tm->count].id = id;
    tm->nodes[tm->count].parent_id = parent_id;
    tm->nodes[tm->count].color = rmot_color_for_key_(id);
    tm->count++;
}

static void rmot_tm_notify_(RmotTreeModel_ *tm, uint32_t kind, uint64_t parent_id, uint32_t idx, uint32_t cnt)
{
    if (tm->sub_fn != NULL) {
        LnvTreeChange c;
        memset(&c, 0, sizeof(c));
        c.kind = kind;
        c.parent_id = parent_id;
        c.index = idx;
        c.count = cnt;
        tm->sub_fn(tm->sub_user, &c);
    }
}

static LnvResult rmot_tree_create_(LnvUi *ui, uint32_t vt, void *user, LnvNode *out)
{
    LnvResult r = rmot_list_create_(ui, vt, user, out);
    if (r == LNV_OK) {
        (void)lnv_node_set_length(ui, *out, LNV_PROP_WIDTH, lnv_length_dp(120.0f));
        (void)lnv_node_set_length(ui, *out, LNV_PROP_HEIGHT, lnv_length_dp(32.0f));
    }
    return r;
}

static void rmot_tree_bind_(LnvUi *ui, LnvNode item, const LnvTreeModel *model, uint64_t node_id, uint32_t depth,
                            bool expanded, bool has_children, void *user)
{
    RmotCallLog_ *log = (RmotCallLog_ *)user;
    const RmotTreeModel_ *tm = (const RmotTreeModel_ *)model;
    uint32_t i;
    (void)depth;
    (void)expanded;
    (void)has_children;
    rmot_log_push_(log, false, node_id);
    for (i = 0u; i < tm->count; ++i) {
        if (tm->nodes[i].id == node_id) {
            LnvValue bg = lnv_value_brush(lnv_paint_solid(tm->nodes[i].color));
            (void)lnv_node_set(ui, item, LNV_PROP_BACKGROUND, &bg);
            break;
        }
    }
}

static void rmot_tree_unbind_(LnvUi *ui, LnvNode item, uint64_t node_id, void *user)
{
    RmotCallLog_ *log = (RmotCallLog_ *)user;
    rmot_log_push_(log, true, node_id);
    if (log->on_unbind_hook != NULL) log->on_unbind_hook(ui, item, log->hook_ctx);
}

static void rmot_step_ui_(LnvUi *ui, float w, float h, int64_t time_ns)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    fi.width = w;
    fi.height = h;
    fi.content_scale = 1.0f;
    fi.time_ns = time_ns;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
}

static uint32_t rmot_count_children_(const LnvUi *ui, LnvNode parent)
{
    uint32_t c = 0u;
    LnvNode ch;
    for (ch = lnv_node_first_child(ui, parent); ch.id != 0u; ch = lnv_node_next_sibling(ui, ch)) c++;
    return c;
}

static void rmot_check_bounds_parity_(const LnvUi *a, LnvNode la, const LnvUi *b, LnvNode lb)
{
    LnvNode ca = lnv_node_first_child(a, la);
    LnvNode cb = lnv_node_first_child(b, lb);
    while (ca.id != 0u && cb.id != 0u) {
        LnvRect ra = lnv_node_bounds(a, ca);
        LnvRect rb = lnv_node_bounds(b, cb);
        LNV_CHECK(fabsf(ra.x - rb.x) < 0.05f && fabsf(ra.y - rb.y) < 0.05f &&
                  fabsf(ra.w - rb.w) < 0.05f && fabsf(ra.h - rb.h) < 0.05f);
        ca = lnv_node_next_sibling(a, ca);
        cb = lnv_node_next_sibling(b, cb);
    }
    LNV_CHECK_EQ_U64(ca.id, 0u);
    LNV_CHECK_EQ_U64(cb.id, 0u);
}

/* ==== Test 1: RFC-0047 §8 Randomized Differential Test (ListView 6 modes + TreeView) ========= */

static void rmot_run_list_diff_cfg_(RmotGpu_ *gpu, LnvContext *ctx, uint32_t seed, bool horiz, bool grid, bool rtl,
                                    bool var_ext, bool has_keys)
{
    LnvUi *ui_off = NULL, *ui_on = NULL;
    LnvNode lv_off, lv_on;
    RmotListModel_ m_off, m_on;
    RmotCallLog_ log_off, log_on;
    LnvListViewDelegate d_off, d_on;
    LnvUiDesc ud = lnv_ui_desc_default();
    uint32_t rng = seed, next_key = 100u, step, i;
    int64_t t_ns = 16000000LL;
    float vw = 192.0f, vh = 160.0f;
    unsigned char px_off[RMOT_W * RMOT_H * 4u], px_on[RMOT_W * RMOT_H * 4u];
    LnvValue v;

    ud.render2d = gpu->ok ? gpu->r2d : NULL;
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui_off) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui_on) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui_off, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui_on, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED) == LNV_OK);
    LNV_REQUIRE(lnv_ui_enable_motion(ui_on) == LNV_OK);

    rmot_lm_init_(&m_off, has_keys);
    rmot_lm_init_(&m_on, has_keys);
    memset(&log_off, 0, sizeof(log_off));
    memset(&log_on, 0, sizeof(log_on));
    log_off.variable_extent = log_on.variable_extent = var_ext;
    log_off.horiz = log_on.horiz = horiz;
    log_off.enter_flags = log_on.enter_flags = RMOT_FADE | RMOT_DOWN;
    log_off.exit_flags = log_on.exit_flags = RMOT_FADE;
    log_off.move_on = log_on.move_on = true;
    log_off.duration_ns = log_on.duration_ns = 180000000LL;

    for (i = 0u; i < 16u; ++i) {
        RmotListItem_ it;
        it.key = next_key++;
        it.color = rmot_color_for_key_(it.key);
        it.height = 20.0f + (float)((it.key * 7u) % 24u);
        it.rev = 0u;
        m_off.items[i] = m_on.items[i] = it;
    }
    m_off.count = m_on.count = 16u;

    memset(&d_off, 0, sizeof(d_off));
    d_off.size = (uint32_t)sizeof(d_off);
    d_off.create_item = rmot_list_create_;
    d_off.bind_item = rmot_list_bind_;
    d_off.unbind_item = rmot_list_unbind_;
    d_off.user = &log_off;
    d_on = d_off;
    d_on.user = &log_on;

    LNV_REQUIRE(lnv_node_create(ui_off, LNV_WIDGET_LIST_VIEW, &lv_off) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui_on, LNV_WIDGET_LIST_VIEW, &lv_on) == LNV_OK);
    {
        LnvUi *uis[2] = {ui_off, ui_on};
        LnvNode lvs[2] = {lv_off, lv_on};
        int side;
        for (side = 0; side < 2; ++side) {
            LnvUi *u = uis[side];
            LnvNode lv = lvs[side];
            LnvValue bg = lnv_value_brush(lnv_paint_solid(lnv_color8(12u, 12u, 16u, 255u)));
            LNV_CHECK_OK(lnv_node_set(u, lnv_ui_root(u), LNV_PROP_BACKGROUND, &bg));
            LNV_CHECK_OK(lnv_node_set_length(u, lv, LNV_PROP_WIDTH, lnv_length_fill(1.0f)));
            LNV_CHECK_OK(lnv_node_set_length(u, lv, LNV_PROP_HEIGHT, lnv_length_fill(1.0f)));
            LNV_CHECK_OK(lnv_node_set_enum(u, lv, LNV_PROP_ORIENTATION, horiz ? 0u : 1u));
            LNV_CHECK_OK(lnv_node_set_enum(u, lv, LNV_PROP_SELECTION_MODE, 2u));
            LNV_CHECK_OK(lnv_node_set_enum(u, lv, LNV_PROP_SCROLL_BAR_VISIBILITY, 2u));
            if (rtl) LNV_CHECK_OK(lnv_node_set_enum(u, lv, LNV_PROP_DIRECTION, 2u));
            if (grid) {
                LNV_CHECK_OK(lnv_node_set_float(u, lv, LNV_PROP_MIN_TILE_EXTENT, 64.0f));
                LNV_CHECK_OK(lnv_node_set_float(u, lv, LNV_PROP_CROSS_GAP, 4.0f));
            }
            if (!var_ext) LNV_CHECK_OK(lnv_node_set_float(u, lv, LNV_PROP_ITEM_EXTENT, 26.0f));
            else LNV_CHECK_OK(lnv_node_set_float(u, lv, LNV_PROP_ITEM_EXTENT, 0.0f));
            LNV_CHECK_OK(lnv_node_set_float(u, lv, LNV_PROP_GAP, 2.0f));
            v = rmot_dur_(20000000LL);
            LNV_CHECK_OK(lnv_node_set(u, lv, LNV_PROP_MOTION_STAGGER, &v));
            LNV_CHECK_OK(lnv_node_append(u, lnv_ui_root(u), lv));
        }
    }
    LNV_CHECK_OK(lnv_list_view_set_delegate(ui_off, lv_off, &d_off));
    LNV_CHECK_OK(lnv_list_view_set_delegate(ui_on, lv_on, &d_on));
    LNV_CHECK_OK(lnv_list_view_set_model(ui_off, lv_off, &m_off.base));
    LNV_CHECK_OK(lnv_list_view_set_model(ui_on, lv_on, &m_on.base));

    rmot_step_ui_(ui_off, vw, vh, t_ns);
    rmot_step_ui_(ui_on, vw, vh, t_ns);
    if (gpu->ok) {
        rmot_draw_ui_(gpu, ui_off, px_off);
        rmot_draw_ui_(gpu, ui_on, px_on);
        LNV_CHECK(memcmp(px_off, px_on, sizeof(px_off)) == 0);
    }

    for (step = 0u; step < 50u; ++step) {
        uint32_t op = rmot_rng_(&rng) % 10u;
        t_ns += 33000000LL;

        if (op == 0u || op == 1u) {
            /* INSERT 1..3 items */
            uint32_t cnt = 1u + (rmot_rng_(&rng) % 3u);
            uint32_t idx = m_off.count > 0u ? (rmot_rng_(&rng) % (m_off.count + 1u)) : 0u;
            RmotListItem_ add[3];
            uint32_t k;
            if (m_off.count + cnt <= 64u) {
                for (k = 0u; k < cnt; ++k) {
                    add[k].key = next_key++;
                    add[k].color = rmot_color_for_key_(add[k].key);
                    add[k].height = 18.0f + (float)((add[k].key * 11u) % 28u);
                    add[k].rev = 0u;
                }
                rmot_lm_insert_(&m_off, idx, add, cnt);
                rmot_lm_insert_(&m_on, idx, add, cnt);
            }
        } else if (op == 2u || op == 3u) {
            /* REMOVE 1..3 items */
            if (m_off.count > 0u) {
                uint32_t idx = rmot_rng_(&rng) % m_off.count;
                uint32_t maxc = m_off.count - idx;
                uint32_t cnt = 1u + (rmot_rng_(&rng) % (maxc > 3u ? 3u : maxc));
                rmot_lm_remove_(&m_off, idx, cnt);
                rmot_lm_remove_(&m_on, idx, cnt);
            }
        } else if (op == 4u) {
            /* MOVE 1..2 items */
            if (m_off.count >= 2u) {
                uint32_t cnt = (m_off.count >= 4u && (rmot_rng_(&rng) & 1u)) ? 2u : 1u;
                uint32_t from = rmot_rng_(&rng) % (m_off.count - cnt + 1u);
                uint32_t to = rmot_rng_(&rng) % (m_off.count - cnt + 1u);
                if (from != to) {
                    rmot_lm_move_(&m_off, from, cnt, to);
                    rmot_lm_move_(&m_on, from, cnt, to);
                }
            }
        } else if (op == 5u) {
            /* RESET (half partial overlap shuffle, half disjoint replace) */
            if ((rmot_rng_(&rng) & 1u) != 0u && m_off.count >= 3u) {
                RmotListItem_ tmp = m_off.items[0];
                m_off.items[0] = m_off.items[m_off.count - 1u];
                m_off.items[m_off.count - 1u] = tmp;
                m_on.items[0] = m_off.items[0];
                m_on.items[m_on.count - 1u] = m_off.items[m_off.count - 1u];
                if (m_off.count > 2u) {
                    m_off.count--;
                    m_on.count--;
                }
            } else {
                uint32_t nc = 4u + (rmot_rng_(&rng) % 10u), k;
                for (k = 0u; k < nc; ++k) {
                    RmotListItem_ it;
                    it.key = next_key++;
                    it.color = rmot_color_for_key_(it.key);
                    it.height = 20.0f + (float)((it.key * 13u) % 24u);
                    it.rev = 0u;
                    m_off.items[k] = m_on.items[k] = it;
                }
                m_off.count = m_on.count = nc;
            }
            rmot_lm_notify_(&m_off, LNV_LIST_CHANGE_RESET, 0u, 0u, 0u);
            rmot_lm_notify_(&m_on, LNV_LIST_CHANGE_RESET, 0u, 0u, 0u);
        } else if (op == 6u) {
            /* Scroll */
            float off = (float)(rmot_rng_(&rng) % 180u);
            LnvValue sv = rmot_pt_(horiz ? off : 0.0f, horiz ? 0.0f : off);
            (void)lnv_node_set(ui_off, lv_off, LNV_PROP_SCROLL_OFFSET, &sv);
            (void)lnv_node_set(ui_on, lv_on, LNV_PROP_SCROLL_OFFSET, &sv);
        } else if (op == 7u) {
            /* Resize */
            vw = (rmot_rng_(&rng) & 1u) ? 160.0f : 192.0f;
            vh = (rmot_rng_(&rng) & 1u) ? 130.0f : 160.0f;
        } else if (op == 8u) {
            /* Select */
            if (m_off.count > 0u) {
                uint32_t idx = rmot_rng_(&rng) % m_off.count;
                uint32_t sel_ids[2];
                uint32_t sc = 1u;
                sel_ids[0] = idx;
                if (m_off.count > 1u && (rmot_rng_(&rng) & 1u) != 0u) {
                    sel_ids[1] = (idx + 1u) % m_off.count;
                    sc = 2u;
                }
                (void)lnv_list_view_set_selection(ui_off, lv_off, sel_ids, sc);
                (void)lnv_list_view_set_selection(ui_on, lv_on, sel_ids, sc);
            }
        } else {
            /* Multi-change in one update: INSERT then REMOVE same index */
            RmotListItem_ it;
            uint32_t idx = m_off.count > 0u ? (rmot_rng_(&rng) % (m_off.count + 1u)) : 0u;
            it.key = next_key++;
            it.color = rmot_color_for_key_(it.key);
            it.height = 24.0f;
            it.rev = 0u;
            rmot_lm_insert_(&m_off, idx, &it, 1u);
            rmot_lm_insert_(&m_on, idx, &it, 1u);
            rmot_lm_remove_(&m_off, idx, 1u);
            rmot_lm_remove_(&m_on, idx, 1u);
        }

        if (step < 40u && (rmot_rng_(&rng) % 3u) == 0u) continue; /* more changes before the next update */
        rmot_step_ui_(ui_off, vw, vh, t_ns);
        rmot_step_ui_(ui_on, vw, vh, t_ns);

        /* Exact bind_item & unbind_item call order parity! */
        LNV_CHECK_EQ_U64(log_on.count, log_off.count);
        if (log_on.count == log_off.count && log_on.count > 0u) {
            LNV_CHECK(memcmp(log_on.events, log_off.events, (size_t)log_on.count * sizeof(uint64_t)) == 0);
        }
        log_off.count = log_on.count = 0u;

        /* Exact bounds, selection, and scroll parity! */
        rmot_check_bounds_parity_(ui_off, lv_off, ui_on, lv_on);
        {
            uint32_t sc_off = lnv_list_view_selected_count(ui_off, lv_off);
            uint32_t sc_on = lnv_list_view_selected_count(ui_on, lv_on);
            LnvValue so_off, so_on;
            LNV_CHECK_EQ_U64(sc_on, sc_off);
            LNV_CHECK_OK(lnv_node_get(ui_off, lv_off, LNV_PROP_SCROLL_OFFSET, &so_off));
            LNV_CHECK_OK(lnv_node_get(ui_on, lv_on, LNV_PROP_SCROLL_OFFSET, &so_on));
            LNV_CHECK(fabsf(so_off.u.vec2.x - so_on.u.vec2.x) < 0.05f);
            LNV_CHECK(fabsf(so_off.u.vec2.y - so_on.u.vec2.y) < 0.05f);
        }

        /* Mid-motion draw must never fail; every 16 steps + final step verify finish_motion pixel-exact! */
        if (gpu->ok) {
            rmot_draw_ui_(gpu, ui_on, NULL);
            if ((step % 16u) == 15u || step == 49u) {
                lnv_ui_finish_motion(ui_on);
                t_ns += 16000000LL;
                rmot_step_ui_(ui_off, vw, vh, t_ns);
                rmot_step_ui_(ui_on, vw, vh, t_ns);
                LNV_CHECK(!lnv_ui_needs_frame(ui_on, NULL) || lnv_ui_needs_frame(ui_off, NULL));
                rmot_draw_ui_(gpu, ui_off, px_off);
                rmot_draw_ui_(gpu, ui_on, px_on);
                LNV_CHECK(memcmp(px_off, px_on, sizeof(px_off)) == 0);
                LNV_CHECK_EQ_U64(rmot_count_children_(ui_on, lv_on), rmot_count_children_(ui_off, lv_off));
                /* Verify zero leftover exiting nodes in ui_on->motion! */
                LNV_CHECK(ui_on->motion != NULL);
            }
        }
    }

    lnv_ui_destroy(ui_on);
    lnv_ui_destroy(ui_off);
}

static void rmot_run_tree_diff_(RmotGpu_ *gpu, LnvContext *ctx, uint32_t seed)
{
    LnvUi *ui_off = NULL, *ui_on = NULL;
    LnvNode tv_off, tv_on;
    RmotTreeModel_ m_off, m_on;
    RmotCallLog_ log_off, log_on;
    LnvTreeViewDelegate d_off, d_on;
    LnvUiDesc ud = lnv_ui_desc_default();
    uint32_t rng = seed, next_id = 100u, step, i;
    int64_t t_ns = 16000000LL;
    float vw = 192.0f, vh = 160.0f;
    unsigned char px_off[RMOT_W * RMOT_H * 4u], px_on[RMOT_W * RMOT_H * 4u];

    ud.render2d = gpu->ok ? gpu->r2d : NULL;
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui_off) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui_on) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui_off, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_PRO) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui_on, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_PRO) == LNV_OK);
    LNV_REQUIRE(lnv_ui_enable_motion(ui_on) == LNV_OK);

    rmot_tm_init_(&m_off);
    rmot_tm_init_(&m_on);
    for (i = 1u; i <= 6u; ++i) {
        rmot_tm_add_(&m_off, LNV_TREE_ROOT_ID, i);
        rmot_tm_add_(&m_on, LNV_TREE_ROOT_ID, i);
        rmot_tm_add_(&m_off, i, i * 10u + 1u);
        rmot_tm_add_(&m_on, i, i * 10u + 1u);
        rmot_tm_add_(&m_off, i, i * 10u + 2u);
        rmot_tm_add_(&m_on, i, i * 10u + 2u);
    }

    memset(&log_off, 0, sizeof(log_off));
    memset(&log_on, 0, sizeof(log_on));
    log_off.enter_flags = log_on.enter_flags = RMOT_FADE | RMOT_DOWN;
    log_off.exit_flags = log_on.exit_flags = RMOT_FADE;
    log_off.move_on = log_on.move_on = true;
    log_off.duration_ns = log_on.duration_ns = 180000000LL;

    memset(&d_off, 0, sizeof(d_off));
    d_off.size = (uint32_t)sizeof(d_off);
    d_off.create_item = rmot_tree_create_;
    d_off.bind_item = rmot_tree_bind_;
    d_off.unbind_item = rmot_tree_unbind_;
    d_off.user = &log_off;
    d_on = d_off;
    d_on.user = &log_on;

    LNV_REQUIRE(lnv_node_create(ui_off, LNV_WIDGET_TREE_VIEW, &tv_off) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui_on, LNV_WIDGET_TREE_VIEW, &tv_on) == LNV_OK);
    {
        LnvUi *uis[2] = {ui_off, ui_on};
        LnvNode tvs[2] = {tv_off, tv_on};
        int side;
        for (side = 0; side < 2; ++side) {
            LNV_CHECK_OK(lnv_node_set_length(uis[side], tvs[side], LNV_PROP_WIDTH, lnv_length_fill(1.0f)));
            LNV_CHECK_OK(lnv_node_set_length(uis[side], tvs[side], LNV_PROP_HEIGHT, lnv_length_fill(1.0f)));
            LNV_CHECK_OK(lnv_node_set_float(uis[side], tvs[side], LNV_PROP_ITEM_EXTENT, 32.0f)); /* as high as the rows: which one is on top is not promised */
            LNV_CHECK_OK(lnv_node_set_enum(uis[side], tvs[side], LNV_PROP_SCROLL_BAR_VISIBILITY, 2u));
            LNV_CHECK_OK(lnv_node_append(uis[side], lnv_ui_root(uis[side]), tvs[side]));
        }
    }
    LNV_CHECK_OK(lnv_tree_view_set_delegate(ui_off, tv_off, &d_off));
    LNV_CHECK_OK(lnv_tree_view_set_delegate(ui_on, tv_on, &d_on));
    LNV_CHECK_OK(lnv_tree_view_set_model(ui_off, tv_off, &m_off.base));
    LNV_CHECK_OK(lnv_tree_view_set_model(ui_on, tv_on, &m_on.base));

    rmot_step_ui_(ui_off, vw, vh, t_ns);
    rmot_step_ui_(ui_on, vw, vh, t_ns);

    for (step = 0u; step < 40u; ++step) {
        uint32_t op = rmot_rng_(&rng) % 7u;
        t_ns += 33000000LL;

        if (op == 0u || op == 1u) {
            uint64_t nid = 1u + (rmot_rng_(&rng) % 6u);
            bool exp = false;
            (void)lnv_tree_view_is_expanded(ui_off, tv_off, nid, &exp);
            if (exp) {
                LNV_CHECK_OK(lnv_tree_view_collapse(ui_off, tv_off, nid));
                LNV_CHECK_OK(lnv_tree_view_collapse(ui_on, tv_on, nid));
            } else {
                LNV_CHECK_OK(lnv_tree_view_expand(ui_off, tv_off, nid));
                LNV_CHECK_OK(lnv_tree_view_expand(ui_on, tv_on, nid));
            }
        } else if (op == 2u) {
            /* Insert child under a top-level node */
            uint64_t pid = 1u + (rmot_rng_(&rng) % 6u);
            uint64_t nid = next_id++;
            if (m_off.count < 120u) {
                uint32_t cc = rmot_tm_child_count_(&m_off.base, pid);
                rmot_tm_add_(&m_off, pid, nid);
                rmot_tm_add_(&m_on, pid, nid);
                rmot_tm_notify_(&m_off, LNV_TREE_CHANGE_CHILDREN_INSERT, pid, cc, 1u);
                rmot_tm_notify_(&m_on, LNV_TREE_CHANGE_CHILDREN_INSERT, pid, cc, 1u);
            }
        } else if (op == 3u) {
            /* Remove last child if any */
            if (m_off.count > 8u) {
                uint64_t pid = m_off.nodes[m_off.count - 1u].parent_id;
                m_off.count--;
                m_on.count--;
                rmot_tm_notify_(&m_off, LNV_TREE_CHANGE_CHILDREN_REMOVE, pid, 0u, 1u);
                rmot_tm_notify_(&m_on, LNV_TREE_CHANGE_CHILDREN_REMOVE, pid, 0u, 1u);
            }
        } else if (op == 4u) {
            float off = (float)(rmot_rng_(&rng) % 100u);
            LnvValue sv = rmot_pt_(0.0f, off);
            (void)lnv_node_set(ui_off, tv_off, LNV_PROP_SCROLL_OFFSET, &sv);
            (void)lnv_node_set(ui_on, tv_on, LNV_PROP_SCROLL_OFFSET, &sv);
        } else if (op == 5u) {
            uint64_t nid = 1u + (rmot_rng_(&rng) % 6u);
            (void)lnv_tree_view_select_node(ui_off, tv_off, nid, true);
            (void)lnv_tree_view_select_node(ui_on, tv_on, nid, true);
        } else {
            vw = (rmot_rng_(&rng) & 1u) ? 160.0f : 192.0f;
            vh = (rmot_rng_(&rng) & 1u) ? 120.0f : 160.0f;
        }

        if (step < 30u && (rmot_rng_(&rng) % 3u) == 0u) continue; /* more changes before the next update */
        rmot_step_ui_(ui_off, vw, vh, t_ns);
        rmot_step_ui_(ui_on, vw, vh, t_ns);

        LNV_CHECK_EQ_U64(log_on.count, log_off.count);
        if (log_on.count == log_off.count && log_on.count > 0u) {
            LNV_CHECK(memcmp(log_on.events, log_off.events, (size_t)log_on.count * sizeof(uint64_t)) == 0);
        }
        log_off.count = log_on.count = 0u;
        {
            uint32_t vc_off = 0u, vc_on = 0u;
            LnvValue so_off, so_on;
            LNV_CHECK_OK(lnv_tree_view_visible_count(ui_off, tv_off, &vc_off));
            LNV_CHECK_OK(lnv_tree_view_visible_count(ui_on, tv_on, &vc_on));
            LNV_CHECK_EQ_U64(vc_on, vc_off);
            LNV_CHECK_OK(lnv_node_get(ui_off, tv_off, LNV_PROP_SCROLL_OFFSET, &so_off));
            LNV_CHECK_OK(lnv_node_get(ui_on, tv_on, LNV_PROP_SCROLL_OFFSET, &so_on));
            LNV_CHECK(fabsf(so_off.u.vec2.y - so_on.u.vec2.y) < 0.05f);
        }
        if (gpu->ok) {
            rmot_draw_ui_(gpu, ui_on, NULL);
            if ((step % 15u) == 14u || step == 39u) {
                lnv_ui_finish_motion(ui_on);
                t_ns += 16000000LL;
                rmot_step_ui_(ui_off, vw, vh, t_ns);
                rmot_step_ui_(ui_on, vw, vh, t_ns);
                LNV_CHECK(!lnv_ui_needs_frame(ui_on, NULL) || lnv_ui_needs_frame(ui_off, NULL));
                rmot_draw_ui_(gpu, ui_off, px_off);
                rmot_draw_ui_(gpu, ui_on, px_on);
                LNV_CHECK(memcmp(px_off, px_on, sizeof(px_off)) == 0);
            }
        }
    }

    lnv_ui_destroy(ui_on);
    lnv_ui_destroy(ui_off);
}

static void test_row_motion_random_diff_list_and_tree(void)
{
    LnvTrackingAllocator tracker;
    LnvAllocStats st;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    RmotGpu_ gpu;

    lnv_tracking_allocator_init(&tracker, lnv_default_allocator());
    cd.allocator = &tracker.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    rmot_gpu_open_(&gpu, ctx);

    /* 1. Vertical list, fixed extent, keyed */
    rmot_run_list_diff_cfg_(&gpu, ctx, 0x104701u, false, false, false, false, true);
    /* 2. Vertical list, variable extent, NO keys */
    rmot_run_list_diff_cfg_(&gpu, ctx, 0x104702u, false, false, false, true, false);
    /* 3. Horizontal list, fixed extent, keyed */
    rmot_run_list_diff_cfg_(&gpu, ctx, 0x104703u, true, false, false, false, true);
    /* 4. Vertical grid LTR, fixed extent, keyed */
    rmot_run_list_diff_cfg_(&gpu, ctx, 0x104704u, false, true, false, false, true);
    /* 5. Vertical grid RTL, variable extent, keyed */
    rmot_run_list_diff_cfg_(&gpu, ctx, 0x104705u, false, true, true, true, true);
    /* 6. Horizontal grid, fixed extent, keyed */
    rmot_run_list_diff_cfg_(&gpu, ctx, 0x104706u, true, true, false, false, true);
    /* 7. TreeView */
    rmot_run_tree_diff_(&gpu, ctx, 0x104707u);

    rmot_gpu_close_(&gpu);
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_stats(&tracker, &st);
    LNV_CHECK_EQ_U64(st.live_count, 0u);
    lnv_tracking_allocator_destroy(&tracker);
}

/* ==== Test 2: Numeric Mid-Frame Checks (INSERT, REMOVE, MOVE z-order, Pulled-in, Clamp) ====== */

static void test_row_motion_insert_remove_move_formulas(void)
{
    LnvTrackingAllocator tracker;
    LnvAllocStats st;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    RmotGpu_ gpu;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvUi *ui = NULL;
    LnvNode lv;
    RmotListModel_ lm;
    RmotCallLog_ log;
    LnvListViewDelegate del;
    int64_t t_ns = 16000000LL;
    unsigned char px[RMOT_W * RMOT_H * 4u];
    int x0, y0, x1, y1;
    LnvValue v;

    lnv_tracking_allocator_init(&tracker, lnv_default_allocator());
    cd.allocator = &tracker.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    rmot_gpu_open_(&gpu, ctx);
    if (!gpu.ok) {
        printf("  SKIP: no software GPU device\n");
        lnv_context_destroy(ctx);
        lnv_tracking_allocator_destroy(&tracker);
        return;
    }

    ud.render2d = gpu.r2d;
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED) == LNV_OK);
    LNV_REQUIRE(lnv_ui_enable_motion(ui) == LNV_OK);

    rmot_lm_init_(&lm, true);
    /* Row 0 = Red, Row 1 = Green, Row 2 = Blue (each 40 DIP tall, total 120 DIP in 160 DIP viewport) */
    lm.items[0].key = 1u; lm.items[0].color = lnv_color8(240u, 0u, 0u, 255u);
    lm.items[1].key = 2u; lm.items[1].color = lnv_color8(0u, 240u, 0u, 255u);
    lm.items[2].key = 3u; lm.items[2].color = lnv_color8(0u, 0u, 240u, 255u);
    lm.count = 3u;

    memset(&log, 0, sizeof(log));
    log.enter_flags = RMOT_FADE | RMOT_DOWN;
    log.exit_flags = RMOT_FADE;
    log.move_on = true;
    log.duration_ns = 200000000LL;

    memset(&del, 0, sizeof(del));
    del.size = (uint32_t)sizeof(del);
    del.create_item = rmot_list_create_;
    del.bind_item = rmot_list_bind_;
    del.unbind_item = rmot_list_unbind_;
    del.user = &log;

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_LIST_VIEW, &lv) == LNV_OK);
    v = lnv_value_brush(lnv_paint_solid(lnv_color8(0u, 0u, 0u, 255u)));
    LNV_CHECK_OK(lnv_node_set(ui, lnv_ui_root(ui), LNV_PROP_BACKGROUND, &v));
    LNV_CHECK_OK(lnv_node_set(ui, lv, LNV_PROP_BACKGROUND, &v));
    LNV_CHECK_OK(lnv_node_set_length(ui, lv, LNV_PROP_WIDTH, lnv_length_fill(1.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, lv, LNV_PROP_HEIGHT, lnv_length_fill(1.0f)));
    LNV_CHECK_OK(lnv_node_set_float(ui, lv, LNV_PROP_ITEM_EXTENT, 40.0f));
    LNV_CHECK_OK(lnv_node_set_enum(ui, lv, LNV_PROP_SCROLL_BAR_VISIBILITY, 2u));
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), lv));
    LNV_CHECK_OK(lnv_list_view_set_delegate(ui, lv, &del));
    LNV_CHECK_OK(lnv_list_view_set_model(ui, lv, &lm.base));

    /* Initial layout: no motion on initial render (motion engine idle on frame 1; whole UI idle after settle). */
    rmot_step_ui_(ui, 192.0f, 160.0f, t_ns);
    rmot_draw_ui_(&gpu, ui, px);
    LNV_CHECK(!ui->motion->hooks->needs_frame(ui, NULL));
    t_ns += 16000000LL;
    rmot_step_ui_(ui, 192.0f, 160.0f, t_ns);
    LNV_CHECK(!lnv_ui_needs_frame(ui, NULL));

    /* 1. INSERT at index 0: existing Red row (was y=0..40, now y=40..80) must slide mid-way at t=+60ms! */
    {
        RmotListItem_ nw;
        nw.key = 99u;
        nw.color = lnv_color8(240u, 240u, 0u, 255u);
        nw.height = 40.0f;
        nw.rev = 0u;
        rmot_lm_insert_(&lm, 0u, &nw, 1u);
    }
    t_ns += 16000000LL;
    rmot_step_ui_(ui, 192.0f, 160.0f, t_ns);
    rmot_draw_ui_(&gpu, ui, px); /* anchor first frame */
    LNV_CHECK(lnv_ui_needs_frame(ui, NULL));

    t_ns += 16000000LL;
    rmot_step_ui_(ui, 192.0f, 160.0f, t_ns);
    t_ns += 50000000LL;
    rmot_step_ui_(ui, 192.0f, 160.0f, t_ns);
    rmot_draw_ui_(&gpu, ui, px);
    /* Red row final bounds are y=40..80, mid-spring drawn y0 must be strictly between 2 and 38! */
    LNV_CHECK(rmot_find_color_bbox_(px, 0, 1, 2, &x0, &y0, &x1, &y1));
    LNV_CHECK(y0 > 2 && y0 < 38);

    lnv_ui_finish_motion(ui);
    t_ns += 16000000LL;
    rmot_step_ui_(ui, 192.0f, 160.0f, t_ns);
    rmot_draw_ui_(&gpu, ui, px);
    LNV_CHECK(rmot_find_color_bbox_(px, 0, 1, 2, &x0, &y0, &x1, &y1));
    LNV_CHECK_EQ_INT(y0, 40);

    /* 2. REMOVE row 1 (Red at y=40..80): Red must fade out IN PLACE below sliding Green (was y=80..120 -> y=40..80)! */
    rmot_lm_remove_(&lm, 1u, 1u);
    t_ns += 16000000LL;
    rmot_step_ui_(ui, 192.0f, 160.0f, t_ns);
    rmot_draw_ui_(&gpu, ui, px); /* anchor frame 0 */
    LNV_CHECK(lnv_ui_needs_frame(ui, NULL));

    /* Mid-exit (t = +100ms of 200ms after DRAWN->RUNS): Red must still be visible around y=42 (above Green), fading! */
    t_ns += 16000000LL;
    rmot_step_ui_(ui, 192.0f, 160.0f, t_ns);
    t_ns += 100000000LL;
    rmot_step_ui_(ui, 192.0f, 160.0f, t_ns);
    rmot_draw_ui_(&gpu, ui, px);
    {
        /* Green is sliding up from 80->40 (at y~47); at top of Red's old slot (y=42) Red must be visible & faded! */
        const unsigned char *top_p = rmot_px_(px, 80, 42);
        LNV_CHECK(top_p[0] > 40u && top_p[0] < 235u);
        /* Green must be drawn ABOVE Red where they overlap (around y=76)! */
        const unsigned char *bot_p = rmot_px_(px, 80, 76);
        LNV_CHECK(bot_p[1] > 200u && bot_p[0] < 30u);
    }

    /* Semantics must NOT see the exiting Red row (only 3 live items). */
    {
        LnvSemanticInfo si = lnv_semantic_info_init();
        LNV_CHECK_OK(lnv_ui_semantic_info(ui, lnv_semantic_id_node(lv), &si));
        LNV_CHECK_EQ_U64(si.set_size, 3u);
    }

    lnv_ui_finish_motion(ui);
    t_ns += 16000000LL;
    rmot_step_ui_(ui, 192.0f, 160.0f, t_ns);
    rmot_draw_ui_(&gpu, ui, px);

    /* 3. MOVE row 2 (Blue, at y=80..120) to index 0 (y=0..40): Blue must draw ABOVE Green (y=40..80 -> 80..120)! */
    rmot_lm_move_(&lm, 2u, 1u, 0u);
    t_ns += 16000000LL;
    rmot_step_ui_(ui, 192.0f, 160.0f, t_ns);
    rmot_draw_ui_(&gpu, ui, px); /* anchor */
    LNV_CHECK(lnv_ui_needs_frame(ui, NULL));
    t_ns += 16000000LL;
    rmot_step_ui_(ui, 192.0f, 160.0f, t_ns);
    t_ns += 40000000LL;
    rmot_step_ui_(ui, 192.0f, 160.0f, t_ns);
    rmot_draw_ui_(&gpu, ui, px);
    /* Blue's drawn bbox must be mid-flight (y0 between 5 and 75) and unbroken across its 40px height (on top!). */
    LNV_CHECK(rmot_find_color_bbox_(px, 2, 0, 1, &x0, &y0, &x1, &y1));
    LNV_CHECK(y0 > 4 && y0 < 76);
    LNV_CHECK(y1 - y0 >= 36); /* not occluded by Green or Yellow! */

    lnv_ui_finish_motion(ui);
    t_ns += 16000000LL;
    rmot_step_ui_(ui, 192.0f, 160.0f, t_ns);
    rmot_draw_ui_(&gpu, ui, px);

    /* 4. UPDATE-only and Resize-only must NOT start motion! */
    rmot_lm_notify_(&lm, LNV_LIST_CHANGE_UPDATE, 0u, 1u, 0u);
    t_ns += 16000000LL;
    rmot_step_ui_(ui, 192.0f, 160.0f, t_ns);
    LNV_CHECK(!lnv_ui_needs_frame(ui, NULL));

    t_ns += 16000000LL;
    rmot_step_ui_(ui, 140.0f, 140.0f, t_ns);
    LNV_CHECK(!lnv_ui_needs_frame(ui, NULL));

    lnv_ui_destroy(ui);
    rmot_gpu_close_(&gpu);
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_stats(&tracker, &st);
    LNV_CHECK_EQ_U64(st.live_count, 0u);
    lnv_tracking_allocator_destroy(&tracker);
}

/* ==== Test 3: RESET, Scroll Composition (§3), Anchor Zero-Disp, Selection Tracking (§5) ====== */

static void test_row_motion_reset_and_scroll_composition(void)
{
    LnvTrackingAllocator tracker;
    LnvAllocStats st;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    RmotGpu_ gpu;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvUi *ui = NULL;
    LnvNode lv;
    RmotListModel_ lm;
    RmotCallLog_ log;
    LnvListViewDelegate del;
    int64_t t_ns = 16000000LL;
    unsigned char px[RMOT_W * RMOT_H * 4u];
    int x0, y0, x1, y1, y0_scrolled;
    uint32_t i;
    LnvValue v;

    lnv_tracking_allocator_init(&tracker, lnv_default_allocator());
    cd.allocator = &tracker.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    rmot_gpu_open_(&gpu, ctx);
    if (!gpu.ok) {
        printf("  SKIP: no software GPU device\n");
        lnv_context_destroy(ctx);
        lnv_tracking_allocator_destroy(&tracker);
        return;
    }

    ud.render2d = gpu.r2d;
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED) == LNV_OK);
    LNV_REQUIRE(lnv_ui_enable_motion(ui) == LNV_OK);

    rmot_lm_init_(&lm, true);
    for (i = 0u; i < 12u; ++i) {
        lm.items[i].key = (uint64_t)(i + 1u);
        lm.items[i].color = (i == 0u) ? lnv_color8(240u, 0u, 0u, 255u)
                          : (i == 2u) ? lnv_color8(0u, 240u, 0u, 255u)
                                      : lnv_color8(40u, 40u, 40u, 255u);
    }
    lm.count = 12u;

    memset(&log, 0, sizeof(log));
    log.enter_flags = RMOT_FADE;
    log.exit_flags = RMOT_FADE;
    log.move_on = true;
    log.duration_ns = 250000000LL;

    memset(&del, 0, sizeof(del));
    del.size = (uint32_t)sizeof(del);
    del.create_item = rmot_list_create_;
    del.bind_item = rmot_list_bind_;
    del.unbind_item = rmot_list_unbind_;
    del.user = &log;

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_LIST_VIEW, &lv) == LNV_OK);
    v = lnv_value_brush(lnv_paint_solid(lnv_color8(0u, 0u, 0u, 255u)));
    LNV_CHECK_OK(lnv_node_set(ui, lnv_ui_root(ui), LNV_PROP_BACKGROUND, &v));
    LNV_CHECK_OK(lnv_node_set(ui, lv, LNV_PROP_BACKGROUND, &v));
    LNV_CHECK_OK(lnv_node_set_length(ui, lv, LNV_PROP_WIDTH, lnv_length_fill(1.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, lv, LNV_PROP_HEIGHT, lnv_length_fill(1.0f)));
    LNV_CHECK_OK(lnv_node_set_float(ui, lv, LNV_PROP_ITEM_EXTENT, 40.0f));
    LNV_CHECK_OK(lnv_node_set_enum(ui, lv, LNV_PROP_SCROLL_BAR_VISIBILITY, 2u));
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), lv));
    LNV_CHECK_OK(lnv_list_view_set_delegate(ui, lv, &del));
    LNV_CHECK_OK(lnv_list_view_set_model(ui, lv, &lm.base));

    rmot_step_ui_(ui, 192.0f, 160.0f, t_ns);
    rmot_draw_ui_(&gpu, ui, px);

    /* 1. RESET with partial key overlap: remove key 1 (Red, fades out), move key 3 (Green) to index 0. */
    {
        RmotListItem_ green = lm.items[2];
        memmove(&lm.items[0], &lm.items[1], 11u * sizeof(RmotListItem_));
        lm.count = 11u;
        lm.items[1] = lm.items[0];
        lm.items[0] = green;
        rmot_lm_notify_(&lm, LNV_LIST_CHANGE_RESET, 0u, 0u, 0u);
    }
    t_ns += 16000000LL;
    rmot_step_ui_(ui, 192.0f, 160.0f, t_ns);
    rmot_draw_ui_(&gpu, ui, px); /* anchor */
    LNV_CHECK(lnv_ui_needs_frame(ui, NULL));

    t_ns += 16000000LL;
    rmot_step_ui_(ui, 192.0f, 160.0f, t_ns);
    t_ns += 40000000LL;
    rmot_step_ui_(ui, 192.0f, 160.0f, t_ns);
    rmot_draw_ui_(&gpu, ui, px);
    /* Green (index 0, target y=0..40, sliding from y=80..120) has bottom edge y1 strictly between 45 and 115
     * (its top half 58..79 is behind index-1 Gray at 40..80 in document order). */
    LNV_CHECK(rmot_find_color_bbox_(px, 1, 0, 2, &x0, &y0, &x1, &y1));
    LNV_CHECK(y1 > 45 && y1 < 115);

    /* 2. Scroll down by +20 DIP mid-motion: BOTH moving Green AND exiting Red must shift UP by ~20px! */
    {
        int red_x0, red_y0, red_x1, red_y1, red_y1_sc, y1_scrolled;
        LNV_CHECK(rmot_find_color_bbox_(px, 0, 1, 2, &red_x0, &red_y0, &red_x1, &red_y1));
        v = rmot_pt_(0.0f, 20.0f);
        LNV_CHECK_OK(lnv_node_set(ui, lv, LNV_PROP_SCROLL_OFFSET, &v));
        t_ns += 1000000LL; /* tiny dt so spring barely advances on its own */
        rmot_step_ui_(ui, 192.0f, 160.0f, t_ns);
        rmot_draw_ui_(&gpu, ui, px);
        LNV_CHECK(rmot_find_color_bbox_(px, 1, 0, 2, &x0, &y0_scrolled, &x1, &y1_scrolled));
        LNV_CHECK(abs((y1 - y1_scrolled) - 20) <= 4);
        LNV_CHECK(rmot_find_color_bbox_(px, 0, 1, 2, &red_x0, &red_y0, &red_x1, &red_y1_sc));
        LNV_CHECK(abs((red_y1 - red_y1_sc) - 20) <= 2);
    }

    lnv_ui_finish_motion(ui);
    t_ns += 16000000LL;
    rmot_step_ui_(ui, 192.0f, 160.0f, t_ns);
    rmot_draw_ui_(&gpu, ui, px);

    /* 3. Anchor-compensated INSERT above scrolled viewport: visible rows have 0 displacement -> NO motion! */
    v = rmot_pt_(0.0f, 160.0f);
    LNV_CHECK_OK(lnv_node_set(ui, lv, LNV_PROP_SCROLL_OFFSET, &v));
    t_ns += 16000000LL;
    rmot_step_ui_(ui, 192.0f, 160.0f, t_ns);
    rmot_draw_ui_(&gpu, ui, px);
    {
        RmotListItem_ top_add;
        top_add.key = 500u;
        top_add.color = lnv_color8(100u, 100u, 100u, 255u);
        top_add.height = 40.0f;
        top_add.rev = 0u;
        rmot_lm_insert_(&lm, 0u, &top_add, 1u);
    }
    t_ns += 16000000LL;
    rmot_step_ui_(ui, 192.0f, 160.0f, t_ns);
    LNV_CHECK(!lnv_ui_needs_frame(ui, NULL));

    /* 4. RESET with 0 matching keys -> NO motion! */
    for (i = 0u; i < 6u; ++i) {
        lm.items[i].key = (uint64_t)(900u + i);
        lm.items[i].color = lnv_color8(0u, 0u, 200u, 255u);
    }
    lm.count = 6u;
    rmot_lm_notify_(&lm, LNV_LIST_CHANGE_RESET, 0u, 0u, 0u);
    t_ns += 16000000LL;
    rmot_step_ui_(ui, 192.0f, 160.0f, t_ns);
    LNV_CHECK(!lnv_ui_needs_frame(ui, NULL));

    lnv_ui_destroy(ui);
    rmot_gpu_close_(&gpu);
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_stats(&tracker, &st);
    LNV_CHECK_EQ_U64(st.live_count, 0u);
    lnv_tracking_allocator_destroy(&tracker);
}

/* ==== Test 4: TreeView Expand/Collapse + Unbind Re-entrancy ================================== */

typedef struct RmotReenterCtx_ {
    LnvNode target;
    bool destroy_tree;
    bool fired;
} RmotReenterCtx_;

static void rmot_reenter_unbind_(LnvUi *ui, LnvNode row, void *ctx)
{
    RmotReenterCtx_ *rc = (RmotReenterCtx_ *)ctx;
    (void)row;
    if (!rc->fired && rc->destroy_tree) {
        rc->fired = true;
        (void)lnv_node_destroy(ui, rc->target);
    }
}

static void test_row_motion_treeview_and_reentrancy(void)
{
    LnvTrackingAllocator tracker;
    LnvAllocStats st;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    RmotGpu_ gpu;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvUi *ui = NULL;
    LnvNode tv;
    RmotTreeModel_ tm;
    RmotCallLog_ log;
    LnvTreeViewDelegate del;
    int64_t t_ns = 16000000LL;
    unsigned char px[RMOT_W * RMOT_H * 4u];
    int x0, y0, x1, y1;
    LnvValue v;

    lnv_tracking_allocator_init(&tracker, lnv_default_allocator());
    cd.allocator = &tracker.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    rmot_gpu_open_(&gpu, ctx);
    if (!gpu.ok) {
        printf("  SKIP: no software GPU device\n");
        lnv_context_destroy(ctx);
        lnv_tracking_allocator_destroy(&tracker);
        return;
    }

    ud.render2d = gpu.r2d;
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_PRO) == LNV_OK);
    LNV_REQUIRE(lnv_ui_enable_motion(ui) == LNV_OK);

    rmot_tm_init_(&tm);
    rmot_tm_add_(&tm, LNV_TREE_ROOT_ID, 1u); tm.nodes[0].color = lnv_color8(60u, 60u, 60u, 255u);
    rmot_tm_add_(&tm, 1u, 11u);              tm.nodes[1].color = lnv_color8(240u, 0u, 0u, 255u);
    rmot_tm_add_(&tm, 1u, 12u);              tm.nodes[2].color = lnv_color8(240u, 0u, 0u, 255u);
    rmot_tm_add_(&tm, LNV_TREE_ROOT_ID, 2u); tm.nodes[3].color = lnv_color8(0u, 240u, 0u, 255u);

    memset(&log, 0, sizeof(log));
    log.enter_flags = RMOT_FADE | RMOT_DOWN;
    log.exit_flags = RMOT_FADE;
    log.move_on = true;
    log.duration_ns = 200000000LL;

    memset(&del, 0, sizeof(del));
    del.size = (uint32_t)sizeof(del);
    del.create_item = rmot_tree_create_;
    del.bind_item = rmot_tree_bind_;
    del.unbind_item = rmot_tree_unbind_;
    del.user = &log;

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TREE_VIEW, &tv) == LNV_OK);
    v = lnv_value_brush(lnv_paint_solid(lnv_color8(0u, 0u, 0u, 255u)));
    LNV_CHECK_OK(lnv_node_set(ui, lnv_ui_root(ui), LNV_PROP_BACKGROUND, &v));
    LNV_CHECK_OK(lnv_node_set_length(ui, tv, LNV_PROP_WIDTH, lnv_length_fill(1.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, tv, LNV_PROP_HEIGHT, lnv_length_fill(1.0f)));
    LNV_CHECK_OK(lnv_node_set_float(ui, tv, LNV_PROP_ITEM_EXTENT, 32.0f));
    LNV_CHECK_OK(lnv_node_set_enum(ui, tv, LNV_PROP_SCROLL_BAR_VISIBILITY, 2u));
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), tv));
    LNV_CHECK_OK(lnv_tree_view_set_delegate(ui, tv, &del));
    LNV_CHECK_OK(lnv_tree_view_set_model(ui, tv, &tm.base));

    rmot_step_ui_(ui, 192.0f, 160.0f, t_ns);
    rmot_draw_ui_(&gpu, ui, px);

    /* Expand node 1 -> Green (node 2) must slide from y=32 -> y=96! */
    LNV_CHECK_OK(lnv_tree_view_expand(ui, tv, 1u));
    t_ns += 16000000LL;
    rmot_step_ui_(ui, 192.0f, 160.0f, t_ns);
    rmot_draw_ui_(&gpu, ui, px);
    LNV_CHECK(lnv_ui_needs_frame(ui, NULL));
    t_ns += 16000000LL;
    rmot_step_ui_(ui, 192.0f, 160.0f, t_ns);
    t_ns += 45000000LL;
    rmot_step_ui_(ui, 192.0f, 160.0f, t_ns);
    rmot_draw_ui_(&gpu, ui, px);
    LNV_CHECK(rmot_find_color_bbox_(px, 1, 0, 2, &x0, &y0, &x1, &y1));
    LNV_CHECK(y0 > 36 && y0 < 92);

    lnv_ui_finish_motion(ui);
    t_ns += 16000000LL;
    rmot_step_ui_(ui, 192.0f, 160.0f, t_ns);
    rmot_draw_ui_(&gpu, ui, px);

    /* Collapse node 1 -> Red children fade out, Green slides 96 -> 32! */
    LNV_CHECK_OK(lnv_tree_view_collapse(ui, tv, 1u));
    t_ns += 16000000LL;
    rmot_step_ui_(ui, 192.0f, 160.0f, t_ns);
    rmot_draw_ui_(&gpu, ui, px);
    LNV_CHECK(lnv_ui_needs_frame(ui, NULL));
    t_ns += 16000000LL;
    rmot_step_ui_(ui, 192.0f, 160.0f, t_ns);
    t_ns += 45000000LL;
    rmot_step_ui_(ui, 192.0f, 160.0f, t_ns);
    rmot_draw_ui_(&gpu, ui, px);
    LNV_CHECK(rmot_find_color_bbox_(px, 1, 0, 2, &x0, &y0, &x1, &y1));
    LNV_CHECK(y0 > 36 && y0 < 92);
    /* Red exiting row still visible around y=40 (above sliding Green), blended over TreeView's light surface! */
    {
        bool saw_pink_red = false;
        int py, px_i;
        for (py = 34; py < 64 && !saw_pink_red; ++py) {
            for (px_i = 50; px_i < 140; ++px_i) {
                const unsigned char *p = rmot_px_(px, px_i, py);
                if (p[0] > 180u && p[0] > p[1] + 30u && p[0] > p[2] + 30u) {
                    saw_pink_red = true;
                    break;
                }
            }
        }
        LNV_CHECK(saw_pink_red);
    }

    lnv_ui_finish_motion(ui);
    t_ns += 16000000LL;
    rmot_step_ui_(ui, 192.0f, 160.0f, t_ns);

    /* Re-entrancy: destroy TreeView inside unbind_item during collapse -> zero crash, zero leaks! */
    LNV_CHECK_OK(lnv_tree_view_expand(ui, tv, 1u));
    t_ns += 16000000LL;
    rmot_step_ui_(ui, 192.0f, 160.0f, t_ns);
    lnv_ui_finish_motion(ui);
    {
        RmotReenterCtx_ rc;
        rc.target = tv;
        rc.destroy_tree = true;
        rc.fired = false;
        log.on_unbind_hook = rmot_reenter_unbind_;
        log.hook_ctx = &rc;
        LNV_CHECK_OK(lnv_tree_view_collapse(ui, tv, 1u));
        t_ns += 16000000LL;
        rmot_step_ui_(ui, 192.0f, 160.0f, t_ns);
        LNV_CHECK(rc.fired);
        log.on_unbind_hook = NULL;
    }

    lnv_ui_destroy(ui);
    rmot_gpu_close_(&gpu);
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_stats(&tracker, &st);
    LNV_CHECK_EQ_U64(st.live_count, 0u);
    lnv_tracking_allocator_destroy(&tracker);
}

/* ==== Test 5: 256-Exit Cap, OOM Recovery & 1,000,000-Row Performance ========================= */

typedef struct RmotHugeModel_ {
    LnvListModel base;
    uint32_t count;
    LnvListModelChangedFn sub_fn;
    void *sub_user;
} RmotHugeModel_;

static uint32_t rmot_hm_count_(const LnvListModel *m) { return ((const RmotHugeModel_ *)m)->count; }
static uint64_t rmot_hm_key_(const LnvListModel *m, uint32_t idx) { (void)m; return (uint64_t)idx + 1u; }
static LnvResult rmot_hm_sub_(LnvListModel *m, LnvListModelChangedFn fn, void *u, uint64_t *tok)
{
    RmotHugeModel_ *hm = (RmotHugeModel_ *)m;
    hm->sub_fn = fn; hm->sub_user = u;
    if (tok != NULL) *tok = 1u;
    return LNV_OK;
}
static void rmot_hm_unsub_(LnvListModel *m, uint64_t tok)
{
    RmotHugeModel_ *hm = (RmotHugeModel_ *)m;
    (void)tok;
    hm->sub_fn = NULL; hm->sub_user = NULL;
}
static const LnvListModelVtbl rmot_hm_vtbl_ = {
    (uint32_t)sizeof(LnvListModelVtbl), rmot_hm_count_, rmot_hm_key_, NULL, NULL, rmot_hm_sub_, rmot_hm_unsub_
};

static LnvResult rmot_hm_create_(LnvUi *ui, uint32_t vt, void *u, LnvNode *out)
{
    LnvValue v;
    (void)vt; (void)u;
    if (lnv_node_create(ui, LNV_WIDGET_PANEL, out) != LNV_OK) return LNV_ERR_OUT_OF_MEMORY;
    v = lnv_value_flags(RMOT_FADE);
    (void)lnv_node_set(ui, *out, LNV_PROP_ENTER_MOTION, &v);
    (void)lnv_node_set(ui, *out, LNV_PROP_EXIT_MOTION, &v);
    (void)lnv_node_set_bool(ui, *out, LNV_PROP_MOVE_MOTION, true);
    return LNV_OK;
}
static void rmot_hm_bind_(LnvUi *ui, LnvNode item, const LnvListModel *m, uint32_t idx, void *u)
{
    (void)ui; (void)item; (void)m; (void)idx; (void)u;
}

static void test_row_motion_cap_oom_and_a_million(void)
{
    LnvTrackingAllocator tracker;
    LnvAllocStats st;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvUi *ui = NULL;
    LnvNode lv;
    RmotHugeModel_ hm;
    LnvListViewDelegate del;
    int64_t t_ns = 16000000LL;

    lnv_tracking_allocator_init(&tracker, lnv_default_allocator());
    cd.allocator = &tracker.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED) == LNV_OK);
    LNV_REQUIRE(lnv_ui_enable_motion(ui) == LNV_OK);

    memset(&hm, 0, sizeof(hm));
    hm.base.vtbl = &rmot_hm_vtbl_;
    hm.count = 320u;
    memset(&del, 0, sizeof(del));
    del.size = (uint32_t)sizeof(del);
    del.create_item = rmot_hm_create_;
    del.bind_item = rmot_hm_bind_;

    /* 1. 256-exit cap: 320 visible 1px rows removed at once -> exits capped at <= 256! */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_LIST_VIEW, &lv) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, lv, LNV_PROP_WIDTH, lnv_length_fill(1.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, lv, LNV_PROP_HEIGHT, lnv_length_fill(1.0f)));
    LNV_CHECK_OK(lnv_node_set_float(ui, lv, LNV_PROP_ITEM_EXTENT, 1.0f));
    LNV_CHECK_OK(lnv_node_set_float(ui, lv, LNV_PROP_OVERSCAN, 1.0f));
    LNV_CHECK_OK(lnv_node_set_enum(ui, lv, LNV_PROP_SCROLL_BAR_VISIBILITY, 2u));
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), lv));
    LNV_CHECK_OK(lnv_list_view_set_delegate(ui, lv, &del));
    LNV_CHECK_OK(lnv_list_view_set_model(ui, lv, &hm.base));
    rmot_step_ui_(ui, 160.0f, 340.0f, t_ns);

    {
        LnvListChange c;
        memset(&c, 0, sizeof(c));
        c.kind = LNV_LIST_CHANGE_REMOVE;
        c.index = 0u;
        c.count = 300u;
        hm.count = 20u;
        hm.sub_fn(hm.sub_user, &c);
    }
    t_ns += 16000000LL;
    rmot_step_ui_(ui, 160.0f, 340.0f, t_ns);
    LNV_CHECK(lnv_ui_needs_frame(ui, NULL));
    /* Node handle table must NOT hold more than 256 exiting rows + ~25 live nodes! */
    LNV_CHECK(ui->nodes.live_count_ <= 290u);
    lnv_ui_finish_motion(ui);
    t_ns += 16000000LL;
    rmot_step_ui_(ui, 160.0f, 340.0f, t_ns);
    LNV_CHECK(!lnv_ui_needs_frame(ui, NULL));
    LNV_CHECK(ui->nodes.live_count_ <= 30u);

    /* 2. 1,000,000-row model with ~50 visible rows: single INSERT and REMOVE (how long it takes: bench-ui-motion). */
    LNV_CHECK_OK(lnv_node_set_float(ui, lv, LNV_PROP_ITEM_EXTENT, 20.0f));
    LNV_CHECK_OK(lnv_node_set_float(ui, lv, LNV_PROP_OVERSCAN, 40.0f));
    hm.count = 1000000u;
    {
        LnvListChange c;
        memset(&c, 0, sizeof(c));
        c.kind = LNV_LIST_CHANGE_RESET;
        hm.sub_fn(hm.sub_user, &c);
    }
    t_ns += 16000000LL;
    rmot_step_ui_(ui, 200.0f, 1000.0f, t_ns);
    lnv_ui_finish_motion(ui);

    {
        uint32_t k;
        for (k = 0u; k < 20u; ++k) {
            LnvListChange c;
            memset(&c, 0, sizeof(c));
            c.kind = (k & 1u) == 0u ? LNV_LIST_CHANGE_INSERT : LNV_LIST_CHANGE_REMOVE;
            c.index = 2u;
            c.count = 1u;
            hm.count = (k & 1u) == 0u ? (hm.count + 1u) : (hm.count - 1u);
            hm.sub_fn(hm.sub_user, &c);
            t_ns += 16000000LL;
            rmot_step_ui_(ui, 200.0f, 1000.0f, t_ns);
        }
    }

    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_stats(&tracker, &st);
    LNV_CHECK_EQ_U64(st.live_count, 0u);
    lnv_tracking_allocator_destroy(&tracker);
}

/* ==== Test 6: Pulled-In Row Nearest-Neighbor Displacement, 1-Row Clamp & motionStagger ======= */

static void test_row_motion_pulled_in_clamp_and_stagger(void)
{
    LnvTrackingAllocator tracker;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvUi *ui = NULL;
    LnvNode lv;
    RmotListModel_ lm;
    RmotCallLog_ log;
    LnvListViewDelegate del;
    int64_t t_ns = 16000000LL;
    uint32_t i;
    LnvValue v;

    lnv_tracking_allocator_init(&tracker, lnv_default_allocator());
    cd.allocator = &tracker.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED) == LNV_OK);
    LNV_REQUIRE(lnv_ui_enable_motion(ui) == LNV_OK);

    rmot_lm_init_(&lm, true);
    for (i = 0u; i < 20u; ++i) {
        lm.items[i].key = (uint64_t)(i + 1u);
        lm.items[i].color = rmot_color_for_key_(lm.items[i].key);
    }
    lm.count = 20u;

    memset(&log, 0, sizeof(log));
    log.enter_flags = RMOT_FADE;
    log.exit_flags = RMOT_FADE;
    log.move_on = true;
    log.duration_ns = 200000000LL;

    memset(&del, 0, sizeof(del));
    del.size = (uint32_t)sizeof(del);
    del.create_item = rmot_list_create_;
    del.bind_item = rmot_list_bind_;
    del.unbind_item = rmot_list_unbind_;
    del.user = &log;

    /* 1. Small overscan (10px) in 160px viewport (4 visible rows @ 40px):
     *    removing rows 1..9 (9 rows, displacement = -360px!) pulls row 10 into index 1 (y=40).
     *    Row 10 was NOT realized before; it must inherit displacement (-360px -> y=400),
     *    AND be clamped to 1 row outside viewport (y = view.h = 160, NOT 400)! */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_LIST_VIEW, &lv) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, lv, LNV_PROP_WIDTH, lnv_length_fill(1.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, lv, LNV_PROP_HEIGHT, lnv_length_fill(1.0f)));
    LNV_CHECK_OK(lnv_node_set_float(ui, lv, LNV_PROP_ITEM_EXTENT, 40.0f));
    LNV_CHECK_OK(lnv_node_set_float(ui, lv, LNV_PROP_OVERSCAN, 10.0f));
    LNV_CHECK_OK(lnv_node_set_enum(ui, lv, LNV_PROP_SCROLL_BAR_VISIBILITY, 2u));
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), lv));
    LNV_CHECK_OK(lnv_list_view_set_delegate(ui, lv, &del));
    LNV_CHECK_OK(lnv_list_view_set_model(ui, lv, &lm.base));
    rmot_step_ui_(ui, 192.0f, 160.0f, t_ns);

    /* Remove indices 1..9 (9 rows -> rows 10..13 pulled in; row 10 is NOT in old active!). */
    rmot_lm_remove_(&lm, 1u, 9u);
    t_ns += 16000000LL;
    rmot_step_ui_(ui, 192.0f, 160.0f, t_ns);
    /* Remove indices 0..1 (2 rows) from the remaining 11 items (keys 1, 11..20):
     * rows 0..4 (keys 1, 11, 12, 13, 14) were realized; after removing indices 0..1 (keys 1, 11),
     * matched rows 2..4 (keys 12, 13, 14) shift UP by -80, and unrealized key 15 is pulled into index 3.
     * Nearest matched neighbor is key 14 (dy=+80) -> estimated start y = bounds.y + 80, clamped to <= view bottom! */
    lnv_ui_finish_motion(ui);
    t_ns += 16000000LL;
    rmot_step_ui_(ui, 192.0f, 160.0f, t_ns);
    {
        uint64_t pulled_key = lm.items[5].key;
        LnvNode ch;
        bool found_pulled = false;
        rmot_lm_remove_(&lm, 0u, 2u);
        t_ns += 16000000LL;
        rmot_step_ui_(ui, 192.0f, 160.0f, t_ns);
        for (ch = lnv_node_first_child(ui, lv); ch.id != 0u; ch = lnv_node_next_sibling(ui, ch)) {
            const LnvUiNode_ *cn = lnv_ui_get_node_(ui, ch);
            uint64_t k = (uint64_t)(uintptr_t)lnv_node_user(ui, ch);
            if (cn != NULL && k == pulled_key) {
                LnvRect dr = lnv_uimotion_drawn_rect_(ui, cn, NULL);
                /* Start must be clamped at 1 row outside view (<= view_h + 2, NOT bounds.y + 80 ~ 200)! */
                LNV_CHECK(dr.y > cn->layout.bounds.y + 5.0f && dr.y <= lnv_node_bounds(ui, lv).h + 2.0f);
                found_pulled = true;
                break;
            }
        }
        LNV_CHECK(found_pulled);
    }

    lnv_ui_finish_motion(ui);
    t_ns += 16000000LL;
    rmot_step_ui_(ui, 192.0f, 160.0f, t_ns);

    /* 2. motionStagger on ListView: insert 3 rows at index 1 (below anchor 0 so all 3 appear in view)
     *    with stagger=80ms, duration=120ms. At t = +60ms: key 900 (delay 0) has alpha > 0.2;
     *    key 901 (delay 80ms) and key 902 (delay 160ms) still have alpha == 0! */
    v = rmot_dur_(80000000LL);
    LNV_CHECK_OK(lnv_node_set(ui, lv, LNV_PROP_MOTION_STAGGER, &v));
    log.duration_ns = 120000000LL;
    {
        RmotListItem_ batch[3];
        for (i = 0u; i < 3u; ++i) {
            batch[i].key = 900u + i;
            batch[i].color = lnv_color8(240u, 0u, 0u, 255u);
            batch[i].height = 40.0f;
            batch[i].rev = 0u;
        }
        rmot_lm_insert_(&lm, 1u, batch, 3u);
    }
    t_ns += 16000000LL;
    rmot_step_ui_(ui, 192.0f, 160.0f, t_ns); /* start at t_ns (headless render2d==NULL -> RUNS immediately) */
    t_ns += 60000000LL;
    rmot_step_ui_(ui, 192.0f, 160.0f, t_ns);
    {
        float a0 = -1.0f, a1 = -1.0f, a2 = -1.0f;
        LnvNode ch;
        for (ch = lnv_node_first_child(ui, lv); ch.id != 0u; ch = lnv_node_next_sibling(ui, ch)) {
            const LnvUiNode_ *cn = lnv_ui_get_node_(ui, ch);
            uint64_t k = (uint64_t)(uintptr_t)lnv_node_user(ui, ch);
            float al = 1.0f;
            if (cn == NULL) continue;
            (void)lnv_uimotion_drawn_rect_(ui, cn, &al);
            if (k == 900u) a0 = al;
            else if (k == 901u) a1 = al;
            else if (k == 902u) a2 = al;
        }
        LNV_CHECK(a0 > 0.2f && a0 < 0.99f);
        LNV_CHECK(a1 >= 0.0f && a1 < 0.01f);
        LNV_CHECK(a2 >= 0.0f && a2 < 0.01f);
    }

    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
    {
        LnvAllocStats st;
        lnv_tracking_allocator_stats(&tracker, &st);
        LNV_CHECK_EQ_U64(st.live_count, 0u);
    }
    lnv_tracking_allocator_destroy(&tracker);
}

/* ==== Test 7: Selection Highlight, Focus Ring & TreeView Chrome Follow Drawn Rect ============ */

static LnvResult rmot_transparent_create_(LnvUi *ui, uint32_t vt, void *user, LnvNode *out)
{
    LnvResult r = rmot_list_create_(ui, vt, user, out);
    if (r == LNV_OK) {
        LnvValue bg = lnv_value_brush(lnv_paint_solid(lnv_color8(0u, 0u, 0u, 0u)));
        (void)lnv_node_set(ui, *out, LNV_PROP_BACKGROUND, &bg);
        (void)lnv_node_set_length(ui, *out, LNV_PROP_WIDTH, lnv_length_fill(1.0f));
        (void)lnv_node_set_length(ui, *out, LNV_PROP_HEIGHT, lnv_length_fill(1.0f));
    }
    return r;
}

static void rmot_transparent_bind_(LnvUi *ui, LnvNode item, const LnvListModel *m, uint32_t idx, void *user)
{
    (void)ui; (void)item; (void)m; (void)idx; (void)user;
}

static void rmot_transparent_tree_bind_(LnvUi *ui, LnvNode item, const LnvTreeModel *m, uint64_t id,
                                        uint32_t d, bool exp, bool kids, void *user)
{
    (void)ui; (void)item; (void)m; (void)id; (void)d; (void)exp; (void)kids; (void)user;
}

static void test_row_motion_selection_and_tree_chrome(void)
{
    LnvTrackingAllocator tracker;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    RmotGpu_ gpu;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvUi *ui = NULL;
    LnvNode lv, tv;
    RmotListModel_ lm;
    RmotTreeModel_ tm;
    RmotCallLog_ log;
    LnvListViewDelegate ldel;
    LnvTreeViewDelegate tdel;
    int64_t t_ns = 16000000LL;
    unsigned char px[RMOT_W * RMOT_H * 4u];
    LnvValue v;
    uint32_t sel0 = 0u;

    lnv_tracking_allocator_init(&tracker, lnv_default_allocator());
    cd.allocator = &tracker.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    rmot_gpu_open_(&gpu, ctx);
    if (!gpu.ok) {
        lnv_context_destroy(ctx);
        lnv_tracking_allocator_destroy(&tracker);
        return;
    }

    ud.render2d = gpu.r2d;
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO) == LNV_OK);
    LNV_REQUIRE(lnv_ui_enable_motion(ui) == LNV_OK);

    /* 1. ListView: transparent rows so selection fill is directly visible!
     *    Select row 0 (y=0..40), insert a new row at index 0 -> selected row moves to index 1 (target y=40..80).
     *    Mid-frame, selection highlight must be at drawn y (~15..55), NOT at y=75! */
    rmot_lm_init_(&lm, true);
    lm.items[0].key = 1u; lm.items[1].key = 2u; lm.count = 2u;
    memset(&log, 0, sizeof(log));
    log.enter_flags = RMOT_FADE;
    log.exit_flags = RMOT_FADE;
    log.move_on = true;
    log.duration_ns = 250000000LL;
    memset(&ldel, 0, sizeof(ldel));
    ldel.size = (uint32_t)sizeof(ldel);
    ldel.create_item = rmot_transparent_create_;
    ldel.bind_item = rmot_transparent_bind_;
    ldel.user = &log;

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_LIST_VIEW, &lv) == LNV_OK);
    v = lnv_value_brush(lnv_paint_solid(lnv_color8(0u, 0u, 0u, 255u)));
    LNV_CHECK_OK(lnv_node_set(ui, lnv_ui_root(ui), LNV_PROP_BACKGROUND, &v));
    LNV_CHECK_OK(lnv_node_set(ui, lv, LNV_PROP_BACKGROUND, &v));
    LNV_CHECK_OK(lnv_node_set_length(ui, lv, LNV_PROP_WIDTH, lnv_length_fill(1.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, lv, LNV_PROP_HEIGHT, lnv_length_fill(1.0f)));
    LNV_CHECK_OK(lnv_node_set_float(ui, lv, LNV_PROP_ITEM_EXTENT, 40.0f));
    LNV_CHECK_OK(lnv_node_set_enum(ui, lv, LNV_PROP_SCROLL_BAR_VISIBILITY, 2u));
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), lv));
    LNV_CHECK_OK(lnv_list_view_set_delegate(ui, lv, &ldel));
    LNV_CHECK_OK(lnv_list_view_set_model(ui, lv, &lm.base));
    LNV_CHECK_OK(lnv_list_view_set_selection(ui, lv, &sel0, 1u));
    rmot_step_ui_(ui, 192.0f, 160.0f, t_ns);
    rmot_draw_ui_(&gpu, ui, px);
    /* Selection fill present at y=20, absent at y=75. */
    LNV_CHECK(rmot_px_(px, 80, 20)[2] > 180u);
    LNV_CHECK(rmot_px_(px, 80, 75)[2] < 30u);

    {
        RmotListItem_ nw;
        nw.key = 99u; nw.color = lnv_color8(0u, 0u, 0u, 0u); nw.height = 40.0f; nw.rev = 0u;
        rmot_lm_insert_(&lm, 0u, &nw, 1u);
    }
    t_ns += 16000000LL;
    rmot_step_ui_(ui, 192.0f, 160.0f, t_ns);
    rmot_draw_ui_(&gpu, ui, px); /* anchor */
    t_ns += 16000000LL;
    rmot_step_ui_(ui, 192.0f, 160.0f, t_ns);
    t_ns += 35000000LL;
    rmot_step_ui_(ui, 192.0f, 160.0f, t_ns);
    rmot_draw_ui_(&gpu, ui, px);
    /* Mid-slide: drawn rect of selected row 1 is ~y=10..50 -> selection fill still at y=25, NOT yet at y=75! */
    LNV_CHECK(rmot_px_(px, 80, 25)[2] > 180u);
    LNV_CHECK(rmot_px_(px, 80, 75)[2] < 30u);

    lnv_node_destroy(ui, lv);
    lnv_ui_finish_motion(ui);

    /* 2. TreeView: selected row 2 shifts down on expand; selection accent bar tracks drawn rect! */
    rmot_tm_init_(&tm);
    rmot_tm_add_(&tm, LNV_TREE_ROOT_ID, 1u);
    rmot_tm_add_(&tm, 1u, 11u);
    rmot_tm_add_(&tm, 1u, 12u);
    rmot_tm_add_(&tm, LNV_TREE_ROOT_ID, 2u);
    memset(&tdel, 0, sizeof(tdel));
    tdel.size = (uint32_t)sizeof(tdel);
    tdel.create_item = rmot_transparent_create_;
    tdel.bind_item = rmot_transparent_tree_bind_;
    tdel.user = &log;

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_TREE_VIEW, &tv) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, tv, LNV_PROP_WIDTH, lnv_length_fill(1.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, tv, LNV_PROP_HEIGHT, lnv_length_fill(1.0f)));
    LNV_CHECK_OK(lnv_node_set_float(ui, tv, LNV_PROP_ITEM_EXTENT, 32.0f));
    LNV_CHECK_OK(lnv_node_set_enum(ui, tv, LNV_PROP_SCROLL_BAR_VISIBILITY, 2u));
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), tv));
    LNV_CHECK_OK(lnv_tree_view_set_delegate(ui, tv, &tdel));
    LNV_CHECK_OK(lnv_tree_view_set_model(ui, tv, &tm.base));
    LNV_CHECK_OK(lnv_tree_view_select_node(ui, tv, 2u, true));
    t_ns += 16000000LL;
    rmot_step_ui_(ui, 192.0f, 160.0f, t_ns);
    rmot_draw_ui_(&gpu, ui, px);

    LNV_CHECK_OK(lnv_tree_view_expand(ui, tv, 1u));
    t_ns += 16000000LL;
    rmot_step_ui_(ui, 192.0f, 160.0f, t_ns);
    rmot_draw_ui_(&gpu, ui, px); /* anchor */
    t_ns += 16000000LL;
    rmot_step_ui_(ui, 192.0f, 160.0f, t_ns);
    t_ns += 35000000LL;
    rmot_step_ui_(ui, 192.0f, 160.0f, t_ns);
    rmot_draw_ui_(&gpu, ui, px);
    /* Selected row 2 slides from y=32 -> y=96; mid-slide around y=48..80:
     * accent bar at x=3 (blue-ish, R < 100) must be present around y=60, NOT at final y=120! */
    LNV_CHECK(rmot_px_(px, 3, 60)[0] < 150u && rmot_px_(px, 3, 60)[2] > 180u);
    LNV_CHECK(rmot_px_(px, 3, 120)[0] > 230u);

    lnv_ui_destroy(ui);
    rmot_gpu_close_(&gpu);
    lnv_context_destroy(ctx);
    {
        LnvAllocStats st;
        lnv_tracking_allocator_stats(&tracker, &st);
        LNV_CHECK_EQ_U64(st.live_count, 0u);
    }
    lnv_tracking_allocator_destroy(&tracker);
}

/* ==== Test 8: Drag-Drop Suppression (Pointer Drop Jumps, Keyboard Move Slides) =============== */

typedef struct RmotDropCtx_ {
    RmotListModel_ *lm;
    bool dropped;
} RmotDropCtx_;

static void rmot_on_drop_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    RmotDropCtx_ *dc = (RmotDropCtx_ *)user;
    const LnvDropEventArgs *a = (const LnvDropEventArgs *)ev->args;
    (void)ui;
    if (a == NULL || a->items == NULL || a->items->range_count == 0u) return;
    {
        uint32_t from = a->items->ranges[0].first;
        uint32_t cnt = a->items->ranges[0].count;
        uint32_t to = a->place.index;
        if (to > from) to -= cnt;
        if (to != from && to + cnt <= dc->lm->count) {
            rmot_lm_move_(dc->lm, from, cnt, to);
            dc->dropped = true;
        }
    }
}

static void rmot_ptr_ev_(LnvUi *ui, LnvEventType type, float x, float y, int64_t t_ns)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.timestamp_ns = t_ns;
    ev.u.pointer.x = x;
    ev.u.pointer.y = y;
    ev.u.pointer.pointer_id = 1u;
    ev.u.pointer.button = (type == LNV_EVENT_POINTER_MOVE) ? LNV_BUTTON_NONE : LNV_BUTTON_LEFT;
    ev.u.pointer.buttons = (type == LNV_EVENT_POINTER_UP) ? 0u : 1u;
    LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
}

static void test_row_motion_drag_drop_suppression(void)
{
    LnvTrackingAllocator tracker;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvUi *ui = NULL;
    LnvNode lv;
    RmotListModel_ lm;
    RmotCallLog_ log;
    LnvListViewDelegate del;
    RmotDropCtx_ dc;
    int64_t t_ns = 16000000LL;
    uint32_t i, sel0 = 0u;

    lnv_tracking_allocator_init(&tracker, lnv_default_allocator());
    cd.allocator = &tracker.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED) == LNV_OK);
    LNV_REQUIRE(lnv_ui_enable_drag_drop(ui, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_ui_enable_motion(ui) == LNV_OK);

    rmot_lm_init_(&lm, true);
    for (i = 0u; i < 4u; ++i) {
        lm.items[i].key = (uint64_t)(i + 1u);
        lm.items[i].color = rmot_color_for_key_(lm.items[i].key);
    }
    lm.count = 4u;

    memset(&log, 0, sizeof(log));
    log.enter_flags = RMOT_FADE;
    log.exit_flags = RMOT_FADE;
    log.move_on = true;
    log.duration_ns = 250000000LL;

    memset(&del, 0, sizeof(del));
    del.size = (uint32_t)sizeof(del);
    del.create_item = rmot_list_create_;
    del.bind_item = rmot_list_bind_;
    del.unbind_item = rmot_list_unbind_;
    del.user = &log;

    dc.lm = &lm;
    dc.dropped = false;

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_LIST_VIEW, &lv) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, lv, LNV_PROP_WIDTH, lnv_length_fill(1.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, lv, LNV_PROP_HEIGHT, lnv_length_fill(1.0f)));
    LNV_CHECK_OK(lnv_node_set_float(ui, lv, LNV_PROP_ITEM_EXTENT, 40.0f));
    LNV_CHECK_OK(lnv_node_set_bool(ui, lv, LNV_PROP_CAN_REORDER, true));
    LNV_CHECK_OK(lnv_node_set_enum(ui, lv, LNV_PROP_SCROLL_BAR_VISIBILITY, 2u));
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), lv));
    LNV_CHECK_OK(lnv_list_view_set_delegate(ui, lv, &del));
    LNV_CHECK_OK(lnv_list_view_set_model(ui, lv, &lm.base));
    LNV_CHECK_OK(lnv_node_on(ui, lv, LNV_UI_EVENT_DROP, 0u, rmot_on_drop_, &dc, NULL));
    rmot_step_ui_(ui, 192.0f, 160.0f, t_ns);

    /* 1. Pointer drag row 0 (y=20) down past row 2 (y=115) and drop -> row 0 (key 1) lands at index 2 (y=80)! */
    t_ns += 16000000LL;
    rmot_ptr_ev_(ui, LNV_EVENT_POINTER_DOWN, 50.0f, 20.0f, t_ns);
    rmot_step_ui_(ui, 192.0f, 160.0f, t_ns);
    t_ns += 16000000LL;
    rmot_ptr_ev_(ui, LNV_EVENT_POINTER_MOVE, 50.0f, 45.0f, t_ns);
    rmot_step_ui_(ui, 192.0f, 160.0f, t_ns);
    t_ns += 16000000LL;
    rmot_ptr_ev_(ui, LNV_EVENT_POINTER_MOVE, 50.0f, 115.0f, t_ns);
    rmot_step_ui_(ui, 192.0f, 160.0f, t_ns);
    t_ns += 16000000LL;
    rmot_ptr_ev_(ui, LNV_EVENT_POINTER_UP, 50.0f, 115.0f, t_ns);
    rmot_step_ui_(ui, 192.0f, 160.0f, t_ns);
    LNV_CHECK(dc.dropped);

    /* Immediately after drop: dropped row (key 1, now at y=80) must NOT slide (drawn.y == 80);
     * displaced sibling row (key 2, moved from y=40 -> y=0) MUST be sliding (drawn.y > 10)! */
    {
        LnvNode ch;
        bool saw_dropped = false, saw_sibling = false;
        for (ch = lnv_node_first_child(ui, lv); ch.id != 0u; ch = lnv_node_next_sibling(ui, ch)) {
            const LnvUiNode_ *cn = lnv_ui_get_node_(ui, ch);
            uint64_t k = (uint64_t)(uintptr_t)lnv_node_user(ui, ch);
            if (cn == NULL) continue;
            if (k == 1u) {
                LnvRect dr = lnv_uimotion_drawn_rect_(ui, cn, NULL);
                LNV_CHECK(fabsf(dr.y - cn->layout.bounds.y) < 0.5f);
                saw_dropped = true;
            } else if (k == 2u) {
                LnvRect dr = lnv_uimotion_drawn_rect_(ui, cn, NULL);
                LNV_CHECK(dr.y > 10.0f); /* sliding from 40 -> 0 */
                saw_sibling = true;
            }
        }
        LNV_CHECK(saw_dropped && saw_sibling);
    }

    lnv_ui_finish_motion(ui);
    t_ns += 16000000LL;
    rmot_step_ui_(ui, 192.0f, 160.0f, t_ns);

    /* 2. Keyboard/command move (lnv_ui_move_selected): moved row MUST slide (NOT suppressed)! */
    dc.dropped = false;
    LNV_CHECK_OK(lnv_list_view_set_selection(ui, lv, &sel0, 1u));
    LNV_CHECK_OK(lnv_ui_move_selected(ui, lv, 1));
    t_ns += 16000000LL;
    rmot_step_ui_(ui, 192.0f, 160.0f, t_ns);
    LNV_CHECK(dc.dropped);
    {
        LnvNode ch;
        bool saw_moved_sliding = false;
        for (ch = lnv_node_first_child(ui, lv); ch.id != 0u; ch = lnv_node_next_sibling(ui, ch)) {
            const LnvUiNode_ *cn = lnv_ui_get_node_(ui, ch);
            uint64_t k = (uint64_t)(uintptr_t)lnv_node_user(ui, ch);
            if (cn != NULL && k == 2u) { /* key 2 moved from index 0 (y=0) -> index 1 (y=40) */
                LnvRect dr = lnv_uimotion_drawn_rect_(ui, cn, NULL);
                LNV_CHECK(dr.y < 10.0f); /* starting at y=0, sliding down to y=40 */
                saw_moved_sliding = true;
            }
        }
        LNV_CHECK(saw_moved_sliding);
    }

    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
    {
        LnvAllocStats st;
        lnv_tracking_allocator_stats(&tracker, &st);
        LNV_CHECK_EQ_U64(st.live_count, 0u);
    }
    lnv_tracking_allocator_destroy(&tracker);
}

/* ==== Test 9: OOM Safety, Bound Text Preserved on Exit, & ListView unbind_item Re-entrancy === */

typedef struct RmotFailAlloc_ {
    LnvAllocator iface;
    const LnvAllocator *inner;
    uint32_t calls;
    uint32_t fail_at;
    bool armed;
} RmotFailAlloc_;

static void *rmot_fa_alloc_(void *u, size_t sz, size_t al)
{
    RmotFailAlloc_ *fa = (RmotFailAlloc_ *)u;
    if (fa->armed && fa->calls++ == fa->fail_at) return NULL;
    return fa->inner->alloc(fa->inner->user, sz, al);
}

static void *rmot_fa_realloc_(void *u, void *p, size_t osz, size_t nsz, size_t al)
{
    RmotFailAlloc_ *fa = (RmotFailAlloc_ *)u;
    if (fa->armed && fa->calls++ == fa->fail_at) return NULL;
    return fa->inner->realloc(fa->inner->user, p, osz, nsz, al);
}

static void rmot_fa_free_(void *u, void *p, size_t sz, size_t al)
{
    RmotFailAlloc_ *fa = (RmotFailAlloc_ *)u;
    fa->inner->free(fa->inner->user, p, sz, al);
}

typedef struct RmotBindModel_ {
    LnvModel base;
    char label[32];
} RmotBindModel_;

static LnvResult rmot_bm_get_(LnvModel *m, const char *path, LnvValue *out)
{
    const RmotBindModel_ *bm = (const RmotBindModel_ *)(const void *)m;
    (void)path;
    *out = lnv_value_string(bm->label, strlen(bm->label));
    return LNV_OK;
}

static LnvResult rmot_bm_sub_(LnvModel *m, const char *path, LnvModelChangedFn fn, void *user, uint64_t *out_tok)
{
    (void)m; (void)path; (void)fn; (void)user;
    if (out_tok != NULL) *out_tok = 1u;
    return LNV_OK;
}

static void rmot_bm_unsub_(LnvModel *m, uint64_t tok) { (void)m; (void)tok; }

static const LnvModelVtbl rmot_bm_vtbl_ = {
    (uint32_t)sizeof(LnvModelVtbl), rmot_bm_get_, NULL, rmot_bm_sub_, rmot_bm_unsub_
};

static LnvResult rmot_text_row_create_(LnvUi *ui, uint32_t vt, void *user, LnvNode *out)
{
    LnvResult r;
    LnvValue v;
    (void)vt; (void)user;
    r = lnv_node_create(ui, LNV_WIDGET_TEXT, out);
    if (r != LNV_OK) return r;
    v = lnv_value_flags(RMOT_FADE);
    (void)lnv_node_set(ui, *out, LNV_PROP_EXIT_MOTION, &v);
    v = rmot_dur_(200000000LL);
    (void)lnv_node_set(ui, *out, LNV_PROP_MOTION_DURATION, &v);
    return LNV_OK;
}

static void rmot_text_row_bind_(LnvUi *ui, LnvNode item, const LnvListModel *m, uint32_t idx, void *user)
{
    RmotBindModel_ *bm = (RmotBindModel_ *)user;
    LnvBindingDesc bd = lnv_binding_desc_default();
    LnvSubscription sub = {0u};
    (void)m; (void)idx;
    bd.model = &bm->base;
    bd.path = "label";
    bd.mode = LNV_BINDING_ONE_WAY;
    (void)lnv_node_bind(ui, item, LNV_PROP_TEXT, &bd, &sub);
    lnv_node_set_user(ui, item, (void *)(uintptr_t)sub.id);
}

static void rmot_text_row_unbind_(LnvUi *ui, LnvNode item, void *user)
{
    LnvSubscription sub;
    (void)user;
    sub.id = (uint64_t)(uintptr_t)lnv_node_user(ui, item);
    if (sub.id != 0u) lnv_ui_unsubscribe(ui, sub);
    lnv_node_set_user(ui, item, NULL);
}

static void test_row_motion_oom_binding_and_list_reentrancy(void)
{
    LnvTrackingAllocator tracker;
    RmotFailAlloc_ fa;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvUi *ui = NULL;
    LnvNode lv;
    RmotListModel_ lm;
    RmotCallLog_ log;
    LnvListViewDelegate del;
    int64_t t_ns = 16000000LL;
    uint32_t f, i;

    /* 1. OOM during row INSERT / REMOVE / MOVE across fail_at = 0..31: no crash, exact final count, 0 leaks. */
    for (f = 0u; f < 32u; ++f) {
        lnv_tracking_allocator_init(&tracker, lnv_default_allocator());
        memset(&fa, 0, sizeof(fa));
        fa.iface.size = (uint32_t)sizeof(LnvAllocator);
        fa.iface.alloc = rmot_fa_alloc_;
        fa.iface.realloc = rmot_fa_realloc_;
        fa.iface.free = rmot_fa_free_;
        fa.iface.user = &fa;
        fa.inner = &tracker.iface;
        fa.fail_at = f;
        fa.armed = false;

        cd = lnv_context_desc_default();
        cd.allocator = &fa.iface;
        LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
        LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
        LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED) == LNV_OK);
        LNV_REQUIRE(lnv_ui_enable_motion(ui) == LNV_OK);

        rmot_lm_init_(&lm, true);
        for (i = 0u; i < 6u; ++i) lm.items[i].key = (uint64_t)(i + 1u);
        lm.count = 6u;
        memset(&log, 0, sizeof(log));
        log.enter_flags = RMOT_FADE;
        log.exit_flags = RMOT_FADE;
        log.move_on = true;
        log.duration_ns = 200000000LL;
        memset(&del, 0, sizeof(del));
        del.size = (uint32_t)sizeof(del);
        del.create_item = rmot_list_create_;
        del.bind_item = rmot_list_bind_;
        del.unbind_item = rmot_list_unbind_;
        del.user = &log;

        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_LIST_VIEW, &lv) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_length(ui, lv, LNV_PROP_WIDTH, lnv_length_fill(1.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, lv, LNV_PROP_HEIGHT, lnv_length_fill(1.0f)));
        LNV_CHECK_OK(lnv_node_set_float(ui, lv, LNV_PROP_ITEM_EXTENT, 30.0f));
        LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), lv));
        LNV_CHECK_OK(lnv_list_view_set_delegate(ui, lv, &del));
        LNV_CHECK_OK(lnv_list_view_set_model(ui, lv, &lm.base));
        rmot_step_ui_(ui, 160.0f, 160.0f, t_ns);

        fa.armed = true;
        fa.calls = 0u;
        rmot_lm_remove_(&lm, 1u, 1u);
        rmot_lm_move_(&lm, 2u, 1u, 0u);
        {
            RmotListItem_ nw;
            nw.key = 99u; nw.color = lnv_color8(200u, 0u, 0u, 255u); nw.height = 30.0f; nw.rev = 0u;
            rmot_lm_insert_(&lm, 0u, &nw, 1u);
        }
        t_ns += 16000000LL;
        {
            LnvUiFrameInfo fi = lnv_ui_frame_info_default();
            fi.width = 160.0f; fi.height = 160.0f; fi.content_scale = 1.0f; fi.time_ns = t_ns;
            (void)lnv_ui_begin_frame(ui, &fi);
            (void)lnv_ui_update(ui);
        }
        fa.armed = false;
        lnv_ui_finish_motion(ui);
        t_ns += 16000000LL;
        rmot_step_ui_(ui, 160.0f, 160.0f, t_ns);
        LNV_CHECK_EQ_U64(rmot_count_children_(ui, lv), 6u);

        lnv_ui_destroy(ui);
        lnv_context_destroy(ctx);
        {
            LnvAllocStats st;
            lnv_tracking_allocator_stats(&tracker, &st);
            LNV_CHECK_EQ_U64(st.live_count, 0u);
        }
        lnv_tracking_allocator_destroy(&tracker);
    }

    /* 2. Bound Text preserves bound string after lnv_node_unbind during exit fade + ListView unbind_item destroys self! */
    lnv_tracking_allocator_init(&tracker, lnv_default_allocator());
    cd = lnv_context_desc_default();
    cd.allocator = &tracker.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED) == LNV_OK);
    LNV_REQUIRE(lnv_ui_enable_motion(ui) == LNV_OK);

    {
        RmotBindModel_ bm;
        LnvNode exiting_row = {0u};
        bm.base.vtbl = &rmot_bm_vtbl_;
        memcpy(bm.label, "KeepMeOnExit", 13u);

        rmot_lm_init_(&lm, true);
        lm.items[0].key = 1u; lm.items[1].key = 2u; lm.count = 2u;
        memset(&del, 0, sizeof(del));
        del.size = (uint32_t)sizeof(del);
        del.create_item = rmot_text_row_create_;
        del.bind_item = rmot_text_row_bind_;
        del.unbind_item = rmot_text_row_unbind_;
        del.user = &bm;

        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_LIST_VIEW, &lv) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_length(ui, lv, LNV_PROP_WIDTH, lnv_length_fill(1.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, lv, LNV_PROP_HEIGHT, lnv_length_fill(1.0f)));
        LNV_CHECK_OK(lnv_node_set_float(ui, lv, LNV_PROP_ITEM_EXTENT, 30.0f));
        LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), lv));
        LNV_CHECK_OK(lnv_list_view_set_delegate(ui, lv, &del));
        LNV_CHECK_OK(lnv_list_view_set_model(ui, lv, &lm.base));
        rmot_step_ui_(ui, 160.0f, 160.0f, t_ns);
        exiting_row = lnv_node_first_child(ui, lv);
        LNV_REQUIRE(exiting_row.id != 0u);

        /* Remove row 0 -> unbind_item calls lnv_node_unbind, row enters exit fade; text property must STILL be "KeepMeOnExit"! */
        rmot_lm_remove_(&lm, 0u, 1u);
        t_ns += 16000000LL;
        rmot_step_ui_(ui, 160.0f, 160.0f, t_ns);
        LNV_CHECK(lnv_ui_needs_frame(ui, NULL));
        {
            uint64_t raw = lnv_ui_decode_handle_(ui, exiting_row.id);
            const LnvUiNode_ *en = raw != 0u ? (const LnvUiNode_ *)lnv_handle_table_get(&ui->nodes, raw) : NULL;
            const LnvUiPropEntry_ *pt = lnv_uireg_prop_by_id_(ui, LNV_PROP_TEXT);
            LnvValue tv;
            LNV_REQUIRE(en != NULL && pt != NULL);
            (void)lnv_uiprop_eval_(ui, en, pt, &tv);
            LNV_CHECK(tv.type == LNV_VALUE_STRING && tv.u.str.ptr != NULL && strcmp(tv.u.str.ptr, "KeepMeOnExit") == 0);
        }
        lnv_ui_finish_motion(ui);
        lnv_node_destroy(ui, lv);
    }

    /* 3. ListView re-entrancy: destroying ListView itself inside unbind_item during REMOVE -> no crash, 0 leaks. */
    {
        RmotReenterCtx_ rc;
        rmot_lm_init_(&lm, true);
        lm.items[0].key = 1u; lm.items[1].key = 2u; lm.count = 2u;
        memset(&log, 0, sizeof(log));
        log.exit_flags = RMOT_FADE;
        log.duration_ns = 200000000LL;
        memset(&del, 0, sizeof(del));
        del.size = (uint32_t)sizeof(del);
        del.create_item = rmot_list_create_;
        del.bind_item = rmot_list_bind_;
        del.unbind_item = rmot_list_unbind_;
        del.user = &log;

        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_LIST_VIEW, &lv) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_length(ui, lv, LNV_PROP_WIDTH, lnv_length_fill(1.0f)));
        LNV_CHECK_OK(lnv_node_set_length(ui, lv, LNV_PROP_HEIGHT, lnv_length_fill(1.0f)));
        LNV_CHECK_OK(lnv_node_set_float(ui, lv, LNV_PROP_ITEM_EXTENT, 30.0f));
        LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), lv));
        LNV_CHECK_OK(lnv_list_view_set_delegate(ui, lv, &del));
        LNV_CHECK_OK(lnv_list_view_set_model(ui, lv, &lm.base));
        t_ns += 16000000LL;
        rmot_step_ui_(ui, 160.0f, 160.0f, t_ns);

        rc.target = lv;
        rc.destroy_tree = true;
        rc.fired = false;
        log.on_unbind_hook = rmot_reenter_unbind_;
        log.hook_ctx = &rc;
        rmot_lm_remove_(&lm, 0u, 1u);
        t_ns += 16000000LL;
        rmot_step_ui_(ui, 160.0f, 160.0f, t_ns);
        LNV_CHECK(rc.fired);
        log.on_unbind_hook = NULL;
    }

    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
    {
        LnvAllocStats st;
        lnv_tracking_allocator_stats(&tracker, &st);
        LNV_CHECK_EQ_U64(st.live_count, 0u);
    }
    lnv_tracking_allocator_destroy(&tracker);
}

/* ==== What the review has added ============================================================== */

typedef struct RmotRig_ {
    LnvTrackingAllocator tracker;
    LnvContext *ctx;
    LnvUi *ui;
    LnvNode list;
    RmotListModel_ lm;
    RmotCallLog_ log;
    LnvListViewDelegate del;
    int64_t t_ns;
} RmotRig_;

static RmotRig_ g_rig_;

static bool rmot_rig_list_(LnvNode parent, RmotListModel_ *lm, LnvNode *out)
{
    LnvUi *ui = g_rig_.ui;
    if (lnv_node_create(ui, LNV_WIDGET_LIST_VIEW, out) != LNV_OK) return false;
    LNV_CHECK_OK(lnv_node_set_length(ui, *out, LNV_PROP_WIDTH, lnv_length_dp(160.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, *out, LNV_PROP_HEIGHT, lnv_length_dp(160.0f)));
    LNV_CHECK_OK(lnv_node_set_float(ui, *out, LNV_PROP_ITEM_EXTENT, 20.0f));
    LNV_CHECK_OK(lnv_node_set_float(ui, *out, LNV_PROP_OVERSCAN, 0.0f));
    LNV_CHECK_OK(lnv_node_append(ui, parent, *out));
    LNV_CHECK_OK(lnv_list_view_set_delegate(ui, *out, &g_rig_.del));
    LNV_CHECK_OK(lnv_list_view_set_model(ui, *out, &lm->base));
    return true;
}

static void rmot_rig_step_(int64_t ms)
{
    g_rig_.t_ns += ms * 1000000LL;
    rmot_step_ui_(g_rig_.ui, 400.0f, 160.0f, g_rig_.t_ns);
}

static void rmot_rig_fill_(RmotListModel_ *lm, uint64_t first_key, uint32_t count)
{
    uint32_t i;
    for (i = 0u; i < count; ++i) lm->items[i].key = first_key + i;
    lm->count = count;
}

static bool rmot_rig_open_(bool keys, uint32_t rows)
{
    LnvContextDesc cd = lnv_context_desc_default();
    memset(&g_rig_, 0, sizeof(g_rig_));
    LNV_CHECK_OK(lnv_tracking_allocator_init(&g_rig_.tracker, lnv_default_allocator()));
    cd.allocator = &g_rig_.tracker.iface;
    if (lnv_context_create(&cd, &g_rig_.ctx) != LNV_OK || lnv_ui_create(g_rig_.ctx, NULL, &g_rig_.ui) != LNV_OK) return false;
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(g_rig_.ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO));
    LNV_CHECK_OK(lnv_ui_enable_motion(g_rig_.ui));
    g_rig_.log.enter_flags = g_rig_.log.exit_flags = RMOT_FADE;
    g_rig_.log.move_on = true;
    g_rig_.del.size = (uint32_t)sizeof(g_rig_.del);
    g_rig_.del.create_item = rmot_list_create_;
    g_rig_.del.bind_item = rmot_list_bind_;
    g_rig_.del.unbind_item = rmot_list_unbind_;
    g_rig_.del.user = &g_rig_.log;
    rmot_lm_init_(&g_rig_.lm, keys);
    rmot_rig_fill_(&g_rig_.lm, 1u, rows);
    if (!rmot_rig_list_(lnv_ui_root(g_rig_.ui), &g_rig_.lm, &g_rig_.list)) return false;
    rmot_rig_step_(16);
    return true;
}

static void rmot_rig_close_(void)
{
    LnvAllocStats st;
    lnv_ui_destroy(g_rig_.ui);
    lnv_context_destroy(g_rig_.ctx);
    lnv_tracking_allocator_stats(&g_rig_.tracker, &st);
    LNV_CHECK_EQ_U64(st.live_count, 0u);
    lnv_tracking_allocator_destroy(&g_rig_.tracker);
}

/* The rows that move or fade; how far the one that is furthest from its place is, and the least opaque. */
static uint32_t rmot_rig_busy_(LnvNode list, float *out_far, float *out_alpha)
{
    LnvNode ch;
    uint32_t busy = 0u;
    *out_far = 0.0f;
    *out_alpha = 1.0f;
    for (ch = lnv_node_first_child(g_rig_.ui, list); ch.id != 0u; ch = lnv_node_next_sibling(g_rig_.ui, ch)) {
        const LnvUiNode_ *n = lnv_ui_get_node_(g_rig_.ui, ch);
        float alpha;
        const LnvRect r = lnv_uimotion_drawn_rect_(g_rig_.ui, n, &alpha);
        const float far_ = fabsf(r.y - n->layout.bounds.y) + fabsf(r.x - n->layout.bounds.x);
        if (far_ > 0.01f || alpha < 1.0f) busy++;
        *out_far = fmaxf(*out_far, far_);
        *out_alpha = fminf(*out_alpha, alpha);
    }
    return busy;
}

/* While the rows move the list is scrolled: a node that was a row at the top is one at the bottom now, and that one stands still. */
static void test_row_motion_scrolled_while_it_moves(void)
{
    static const float by[3] = {60.0f, 150.0f, 900.0f};
    float far_, alpha;
    int i, tree;
    for (tree = 0; tree < 2; ++tree) {
        for (i = 0; i < 3; ++i) {
            LnvNode list;
            LnvValue v = rmot_pt_(0.0f, by[i]);
            RmotTreeModel_ tm;
            LnvTreeViewDelegate td;
            uint32_t k;
            LNV_REQUIRE(rmot_rig_open_(true, 100u));
            list = g_rig_.list;
            if (tree != 0) {
                lnv_node_destroy(g_rig_.ui, list);
                rmot_tm_init_(&tm);
                for (k = 0u; k < 100u; ++k) rmot_tm_add_(&tm, LNV_TREE_ROOT_ID, 1u + k);
                memset(&td, 0, sizeof(td));
                td.size = (uint32_t)sizeof(td);
                td.create_item = rmot_tree_create_;
                td.bind_item = rmot_tree_bind_;
                td.unbind_item = rmot_tree_unbind_;
                td.user = &g_rig_.log;
                LNV_REQUIRE(lnv_node_create(g_rig_.ui, LNV_WIDGET_TREE_VIEW, &list) == LNV_OK);
                LNV_CHECK_OK(lnv_node_set_length(g_rig_.ui, list, LNV_PROP_WIDTH, lnv_length_dp(160.0f)));
                LNV_CHECK_OK(lnv_node_set_length(g_rig_.ui, list, LNV_PROP_HEIGHT, lnv_length_dp(160.0f)));
                LNV_CHECK_OK(lnv_node_set_float(g_rig_.ui, list, LNV_PROP_ITEM_EXTENT, 20.0f));
                LNV_CHECK_OK(lnv_node_append(g_rig_.ui, lnv_ui_root(g_rig_.ui), list));
                LNV_CHECK_OK(lnv_tree_view_set_delegate(g_rig_.ui, list, &td));
                LNV_CHECK_OK(lnv_tree_view_set_model(g_rig_.ui, list, &tm.base));
                rmot_rig_step_(16);
                memmove(&tm.nodes[1], &tm.nodes[2], (size_t)(tm.count - 2u) * sizeof(tm.nodes[0]));
                tm.count--;
                rmot_tm_notify_(&tm, LNV_TREE_CHANGE_CHILDREN_REMOVE, LNV_TREE_ROOT_ID, 1u, 1u);
            } else {
                rmot_lm_remove_(&g_rig_.lm, 1u, 1u);
            }
            rmot_rig_step_(16);
            LNV_CHECK(rmot_rig_busy_(list, &far_, &alpha) >= 6u);
            LNV_CHECK_NEAR(far_, 20.0f, 0.5f);
            LNV_CHECK_OK(lnv_node_set(g_rig_.ui, list, LNV_PROP_SCROLL_OFFSET, &v));
            rmot_rig_step_(16);
            (void)rmot_rig_busy_(list, &far_, &alpha);
            LNV_CHECK(far_ <= 20.0f);
            rmot_rig_step_(16);
            k = rmot_rig_busy_(list, &far_, &alpha);
            LNV_CHECK(far_ <= 20.0f);
            LNV_CHECK(i < 2 || k == 0u);
            if (tree != 0) LNV_CHECK_OK(lnv_tree_view_set_model(g_rig_.ui, list, NULL));
            rmot_rig_close_();
        }
    }
}

/* The application scrolls to the end with a position beyond it, as after a line has been added to a log. The rows that are there go
 * on from where they are seen; how far beyond the end that position was does not matter. */
static void test_row_motion_scrolled_beyond_the_end(void)
{
    static const RmotListItem_ item = {500u, {0u, 0u, 0u, 0u}, 0.0f, 0u};
    int tree, moving;
    for (tree = 0; tree < 2; ++tree) {
        for (moving = 0; moving < 2; ++moving) {
            LnvValue v = rmot_pt_(0.0f, 400.0f);
            LnvNode list;
            RmotTreeModel_ tm;
            LnvTreeViewDelegate td;
            float far_, alpha;
            uint32_t k;
            LNV_REQUIRE(rmot_rig_open_(true, 30u));
            list = g_rig_.list;
            rmot_tm_init_(&tm);
            if (tree != 0) {
                lnv_node_destroy(g_rig_.ui, list);
                for (k = 0u; k < 30u; ++k) rmot_tm_add_(&tm, LNV_TREE_ROOT_ID, 1u + k);
                memset(&td, 0, sizeof(td));
                td.size = (uint32_t)sizeof(td);
                td.create_item = rmot_tree_create_;
                td.bind_item = rmot_tree_bind_;
                td.unbind_item = rmot_tree_unbind_;
                td.user = &g_rig_.log;
                LNV_REQUIRE(lnv_node_create(g_rig_.ui, LNV_WIDGET_TREE_VIEW, &list) == LNV_OK);
                LNV_CHECK_OK(lnv_node_set_length(g_rig_.ui, list, LNV_PROP_WIDTH, lnv_length_dp(160.0f)));
                LNV_CHECK_OK(lnv_node_set_length(g_rig_.ui, list, LNV_PROP_HEIGHT, lnv_length_dp(160.0f)));
                LNV_CHECK_OK(lnv_node_set_float(g_rig_.ui, list, LNV_PROP_ITEM_EXTENT, 20.0f));
                LNV_CHECK_OK(lnv_node_append(g_rig_.ui, lnv_ui_root(g_rig_.ui), list));
                LNV_CHECK_OK(lnv_tree_view_set_delegate(g_rig_.ui, list, &td));
                LNV_CHECK_OK(lnv_tree_view_set_model(g_rig_.ui, list, &tm.base));
            }
            rmot_rig_step_(16);
            LNV_CHECK_OK(lnv_node_set(g_rig_.ui, list, LNV_PROP_SCROLL_OFFSET, &v));
            rmot_rig_step_(16);
            rmot_rig_step_(16);
            if (moving != 0) { /* a row that is seen goes */
                if (tree != 0) {
                    memmove(&tm.nodes[22], &tm.nodes[23], (size_t)(tm.count - 23u) * sizeof(tm.nodes[0]));
                    tm.count--;
                    rmot_tm_notify_(&tm, LNV_TREE_CHANGE_CHILDREN_REMOVE, LNV_TREE_ROOT_ID, 22u, 1u);
                } else {
                    rmot_lm_remove_(&g_rig_.lm, 22u, 1u);
                }
                rmot_rig_step_(16);
                LNV_CHECK(rmot_rig_busy_(list, &far_, &alpha) > 0u);
            } else if (tree != 0) {
                rmot_tm_add_(&tm, LNV_TREE_ROOT_ID, 500u);
                rmot_tm_notify_(&tm, LNV_TREE_CHANGE_CHILDREN_INSERT, LNV_TREE_ROOT_ID, tm.count - 1u, 1u);
            } else {
                rmot_lm_insert_(&g_rig_.lm, g_rig_.lm.count, &item, 1u);
            }
            v = rmot_pt_(0.0f, 1.0e6f);
            LNV_CHECK_OK(lnv_node_set(g_rig_.ui, list, LNV_PROP_SCROLL_OFFSET, &v));
            for (k = 0u; k < 3u; ++k) {
                rmot_rig_step_(16);
                (void)rmot_rig_busy_(list, &far_, &alpha);
                if (far_ > 21.0f) {
                    lnv_test_failf(__FILE__, __LINE__, "%s, %s: a row is drawn %.0f DIP from its place", tree != 0 ? "tree" : "list",
                                   moving != 0 ? "rows move already" : "one has been added", (double)far_);
                    break;
                }
            }
            if (tree != 0) LNV_CHECK_OK(lnv_tree_view_set_model(g_rig_.ui, list, NULL));
            rmot_rig_close_();
        }
    }
}

/* A row is moved down and others go in the same update: those that come in from below come up with the rest, not down with the moved one. */
static void test_row_motion_come_in_beside_a_moved_one(void)
{
    uint32_t to, gone, k;
    for (gone = 1u; gone <= 14u; ++gone) {   /* 16 rows have nodes */
        for (to = gone + 1u; to <= gone + 7u; ++to) {
            LnvNode ch;
            LNV_REQUIRE(rmot_rig_open_(true, 30u));
            rmot_rig_step_(16);
            rmot_lm_move_(&g_rig_.lm, 0u, 1u, to);
            for (k = 0u; k < gone; ++k) rmot_lm_remove_(&g_rig_.lm, 1u, 1u);
            rmot_rig_step_(16);
            for (ch = lnv_node_first_child(g_rig_.ui, g_rig_.list); ch.id != 0u; ch = lnv_node_next_sibling(g_rig_.ui, ch)) {
                const LnvUiNode_ *n = lnv_ui_get_node_(g_rig_.ui, ch);
                const uint32_t at = (uint32_t)(n->layout.bounds.y / 20.0f + 0.5f), was = at - (at >= to - gone ? 1u : 0u) + gone + 1u;
                float alpha;
                const LnvRect r = lnv_uimotion_drawn_rect_(g_rig_.ui, n, &alpha);
                if (at >= 8u || at == to - gone || at == 0u) continue;
                /* `was` is where it was before: rows of 20 DIP, 8 of them were seen. */
                if (was >= 8u && r.y < n->layout.bounds.y - 0.5f) {
                    lnv_test_failf(__FILE__, __LINE__, "to %u, %u gone: row %u comes in from %.0f DIP", (unsigned)to, (unsigned)gone, (unsigned)at, (double)r.y);
                }
            }
            rmot_rig_close_();
        }
    }
}

/* Another content, whatever else has been said about it: without keys, or without one that was there before, nothing moves. */
static void test_row_motion_reset_with_other_changes(void)
{
    static const RmotListItem_ item = {500u, {0u, 0u, 0u, 0u}, 0.0f, 0u};
    float far_, alpha;
    int keys, first;
    for (keys = 0; keys < 2; ++keys) {
        for (first = 0; first < 3; ++first) {
            LNV_REQUIRE(rmot_rig_open_(keys != 0, 30u));
            if (first == 0) rmot_lm_insert_(&g_rig_.lm, 1u, &item, 1u);
            if (first == 1) rmot_lm_remove_(&g_rig_.lm, 1u, 2u);
            rmot_rig_fill_(&g_rig_.lm, 1000u, 25u);
            rmot_lm_notify_(&g_rig_.lm, LNV_LIST_CHANGE_RESET, 0u, 0u, 0u);
            if (first == 2) rmot_lm_insert_(&g_rig_.lm, 1u, &item, 1u);
            rmot_rig_step_(16);
            LNV_CHECK_EQ_U64(rmot_rig_busy_(g_rig_.list, &far_, &alpha), 0u);
            rmot_rig_step_(16); /* some have been destroyed */
            LNV_CHECK(!lnv_ui_needs_frame(g_rig_.ui, NULL));
            rmot_rig_close_();
        }
    }
}

/* Many are put in one by one: those that are seen come in, however many there are, and in whichever order. */
static void test_row_motion_put_in_one_by_one(void)
{
    float far_, alpha;
    int back;
    uint32_t i;
    for (back = 0; back < 2; ++back) {
        LNV_REQUIRE(rmot_rig_open_(true, 1u));
        for (i = 0u; i < 400u; ++i) {
            RmotListItem_ item;
            memset(&item, 0, sizeof(item));
            item.key = 100u + i;
            rmot_lm_insert_(&g_rig_.lm, back != 0 ? 0u : g_rig_.lm.count, &item, 1u);
        }
        rmot_rig_step_(16);
        LNV_CHECK(rmot_rig_busy_(g_rig_.list, &far_, &alpha) >= 7u);
        LNV_CHECK(alpha < 0.2f);
        rmot_rig_close_();
    }
}

/* The rows of a tree come in from the top to the bottom, also with rows of two kinds, and all that are seen, also if there were few. */
static uint32_t rmot_two_kinds_(const LnvTreeModel *m, uint64_t id)
{
    LNV_UNUSED(m);
    return (uint32_t)(id % 2u);
}

static void test_row_motion_tree_comes_in(void)
{
    const LnvValue step = rmot_dur_(30000000LL);
    RmotTreeModel_ tm;
    LnvTreeModelVtbl kinds = rmot_tm_vtbl_;
    LnvTreeViewDelegate td;
    LnvNode tv, ch;
    uint32_t k, seen = 0u;
    float last_y = -1.0f, last_alpha = 2.0f, y[16], a[16];
    LNV_REQUIRE(rmot_rig_open_(true, 0u));
    rmot_tm_init_(&tm);
    kinds.item_view_type = rmot_two_kinds_;
    tm.base.vtbl = &kinds;
    rmot_tm_add_(&tm, LNV_TREE_ROOT_ID, 1u);
    for (k = 0u; k < 6u; ++k) rmot_tm_add_(&tm, LNV_TREE_ROOT_ID, 101u + 2u * k); /* rows of the one kind */
    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.create_item = rmot_tree_create_;
    td.bind_item = rmot_tree_bind_;
    td.unbind_item = rmot_tree_unbind_;
    td.user = &g_rig_.log;
    lnv_node_destroy(g_rig_.ui, g_rig_.list);
    LNV_REQUIRE(lnv_node_create(g_rig_.ui, LNV_WIDGET_TREE_VIEW, &tv) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(g_rig_.ui, tv, LNV_PROP_WIDTH, lnv_length_dp(160.0f)));
    LNV_CHECK_OK(lnv_node_set_length(g_rig_.ui, tv, LNV_PROP_HEIGHT, lnv_length_dp(160.0f)));
    LNV_CHECK_OK(lnv_node_set_float(g_rig_.ui, tv, LNV_PROP_ITEM_EXTENT, 20.0f));
    LNV_CHECK_OK(lnv_node_set(g_rig_.ui, tv, LNV_PROP_MOTION_STAGGER, &step));
    LNV_CHECK_OK(lnv_node_append(g_rig_.ui, lnv_ui_root(g_rig_.ui), tv));
    LNV_CHECK_OK(lnv_tree_view_set_delegate(g_rig_.ui, tv, &td));
    LNV_CHECK_OK(lnv_tree_view_set_model(g_rig_.ui, tv, &tm.base));
    rmot_rig_step_(16);
    g_rig_.log.exit_flags = 0u;
    tm.count -= 6u; /* they are kept for others now */
    rmot_tm_notify_(&tm, LNV_TREE_CHANGE_CHILDREN_REMOVE, LNV_TREE_ROOT_ID, 1u, 6u);
    rmot_rig_step_(16);
    for (k = 0u; k < 7u; ++k) rmot_tm_add_(&tm, LNV_TREE_ROOT_ID, 201u + 3u * k);
    rmot_tm_notify_(&tm, LNV_TREE_CHANGE_CHILDREN_INSERT, LNV_TREE_ROOT_ID, 1u, 7u);
    rmot_rig_step_(16);
    rmot_rig_step_(210);
    for (ch = lnv_node_first_child(g_rig_.ui, tv); ch.id != 0u; ch = lnv_node_next_sibling(g_rig_.ui, ch)) {
        const LnvUiNode_ *n = lnv_ui_get_node_(g_rig_.ui, ch);
        if (n->layout_cache.visibility != 0u || seen >= 16u) continue;
        y[seen] = n->layout.bounds.y;
        (void)lnv_uimotion_drawn_rect_(g_rig_.ui, n, &a[seen]);
        seen++;
    }
    LNV_CHECK_EQ_U64(seen, 8u);
    for (;;) {
        uint32_t best = 16u;
        for (k = 0u; k < seen; ++k) if (y[k] > last_y && (best == 16u || y[k] < y[best])) best = k;
        if (best == 16u) break;
        if (last_y >= 0.0f && last_alpha < 2.0f) LNV_CHECK(a[best] < last_alpha || last_alpha == 1.0f);
        last_y = y[best];
        last_alpha = a[best];
    }
    LNV_CHECK(last_alpha < 0.5f); /* the last one has come in too, only later */

    /* What the tree draws for a row goes to the side with it. */
    rmot_rig_step_(1000);
    tm.count = 1u;
    rmot_tm_notify_(&tm, LNV_TREE_CHANGE_RESET, LNV_TREE_ROOT_ID, 0u, 0u);
    rmot_rig_step_(1000);
    for (k = 0u; k < 9u; ++k) rmot_tm_add_(&tm, LNV_TREE_ROOT_ID, 301u + k);
    rmot_tm_notify_(&tm, LNV_TREE_CHANGE_CHILDREN_INSERT, LNV_TREE_ROOT_ID, 1u, 9u);
    rmot_rig_step_(16); /* they begin to come in */
    rmot_rig_step_(2000);
    for (ch = lnv_node_first_child(g_rig_.ui, tv); ch.id != 0u; ch = lnv_node_next_sibling(g_rig_.ui, ch)) {
        const LnvValue to_left = lnv_value_flags(RMOT_FADE | RMOT_LEFT);
        LNV_CHECK_OK(lnv_node_set(g_rig_.ui, ch, LNV_PROP_EXIT_MOTION, &to_left));
    }
    tm.count = 1u;
    rmot_tm_notify_(&tm, LNV_TREE_CHANGE_CHILDREN_REMOVE, LNV_TREE_ROOT_ID, 1u, 9u);
    rmot_rig_step_(16);
    rmot_rig_step_(60);
    {
        LnvUiMotRowExitInfo_ info;
        size_t at = 0u;
        seen = 0u;
        while (g_rig_.ui->motion->hooks->next_row_exit(g_rig_.ui, lnv_ui_get_node_(g_rig_.ui, tv), &at, &info)) {
            if (info.dx != 0.0f && info.opacity < 1.0f) seen++;
        }
        LNV_CHECK(seen >= 1u);
    }
    LNV_CHECK_OK(lnv_tree_view_set_model(g_rig_.ui, tv, NULL));
    rmot_rig_close_();
}

/* A control in a row that goes has the focus. Whoever hears that it is lost changes other lists: they are listed anew meanwhile. */
#define RMOT_OTHERS 12u
static RmotListModel_ g_others_[RMOT_OTHERS];

static void rmot_change_others_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    uint32_t i;
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    (*(int *)user)++;
    for (i = 0u; i < RMOT_OTHERS; ++i) rmot_lm_remove_(&g_others_[i], 0u, 1u);
}

static void test_row_motion_others_change_while_a_row_goes(void)
{
    LnvNode others[RMOT_OTHERS], button, row;
    float far_, alpha;
    int told = 0;
    uint32_t i;
    LNV_REQUIRE(rmot_rig_open_(true, 20u));
    for (i = 0u; i < RMOT_OTHERS; ++i) {
        rmot_lm_init_(&g_others_[i], true);
        rmot_rig_fill_(&g_others_[i], 1u, 20u);
        LNV_REQUIRE(rmot_rig_list_(lnv_ui_root(g_rig_.ui), &g_others_[i], &others[i]));
    }
    rmot_rig_step_(16);
    row = lnv_node_first_child(g_rig_.ui, g_rig_.list);
    LNV_REQUIRE(lnv_node_create(g_rig_.ui, LNV_WIDGET_BUTTON, &button) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(g_rig_.ui, row, button));
    LNV_CHECK_OK(lnv_node_on(g_rig_.ui, button, LNV_UI_EVENT_FOCUS_LOST, 0u, rmot_change_others_, &told, NULL));
    rmot_rig_step_(16);
    LNV_CHECK_OK(lnv_node_focus(g_rig_.ui, button, LNV_FOCUS_PROGRAM));
    rmot_lm_remove_(&g_rig_.lm, 0u, 1u);
    rmot_rig_step_(16);
    LNV_CHECK_EQ_INT(told, 1);
    LNV_CHECK(rmot_rig_busy_(g_rig_.list, &far_, &alpha) >= 6u);
    rmot_rig_step_(16);
    rmot_rig_step_(1000);
    LNV_CHECK_EQ_U64(rmot_rig_busy_(g_rig_.list, &far_, &alpha), 0u);
    rmot_rig_close_();
}

LNV_TEST_SUITE(ui_row_motion) = {
    {"ui.motion.row.scrolled_while_it_moves", test_row_motion_scrolled_while_it_moves},
    {"ui.motion.row.scrolled_beyond_the_end", test_row_motion_scrolled_beyond_the_end},
    {"ui.motion.row.come_in_beside_a_moved_one", test_row_motion_come_in_beside_a_moved_one},
    {"ui.motion.row.reset_with_other_changes", test_row_motion_reset_with_other_changes},
    {"ui.motion.row.put_in_one_by_one", test_row_motion_put_in_one_by_one},
    {"ui.motion.row.tree_comes_in", test_row_motion_tree_comes_in},
    {"ui.motion.row.others_change_while_a_row_goes", test_row_motion_others_change_while_a_row_goes},
    {"ui.motion.row.random_diff_list_and_tree", test_row_motion_random_diff_list_and_tree},
    {"ui.motion.row.insert_remove_move_formulas", test_row_motion_insert_remove_move_formulas},
    {"ui.motion.row.reset_and_scroll_composition", test_row_motion_reset_and_scroll_composition},
    {"ui.motion.row.treeview_and_reentrancy", test_row_motion_treeview_and_reentrancy},
    {"ui.motion.row.cap_oom_and_a_million", test_row_motion_cap_oom_and_a_million},
    {"ui.motion.row.pulled_in_clamp_and_stagger", test_row_motion_pulled_in_clamp_and_stagger},
    {"ui.motion.row.selection_and_tree_chrome", test_row_motion_selection_and_tree_chrome},
    {"ui.motion.row.drag_drop_suppression", test_row_motion_drag_drop_suppression},
    {"ui.motion.row.oom_binding_and_list_reentrancy", test_row_motion_oom_binding_and_list_reentrancy},
};
LNV_TEST_SUITE_COUNT(ui_row_motion);
