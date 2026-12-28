/*
 * Lunivect UI motion benchmark: 10,000 nodes with 0 and 1,000 simultaneously animating
 * (T6-FX-10, RFC-0046 §9: <= 1 ms added overhead in lnv_ui_update + lnv_ui_draw).
 * Rows of a list, which RFC-0047 §7 allows 0.2 ms for each change: one row of a million, one cell of a grid that shows
 * thousands, and 20,000 rows that are put in one by one before the next update.
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/gpu.h"
#include "lunivect/render2d.h"
#include "lunivect/ui.h"
#include "lunivect/ui_widgets.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int cmp_d_(const void *a, const void *b)
{
    double da = *(const double *)a, db = *(const double *)b;
    return (da > db) - (da < db);
}

static void run_case_(const char *name, bool enable_motion, uint32_t total_nodes, uint32_t anim_nodes,
                      uint32_t warmup, uint32_t frames, double *out_mean_ms)
{
    const uint32_t W = 640u, H = 480u;
    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    LnvRender2D *r2d = NULL;
    LnvUi *ui = NULL;
    LnvGpuTexture tex = {0u};
    LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
    LnvGpuTextureDesc td;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    LnvNode root, page;
    LnvNode *nodes = NULL;
    double *ms = NULL;
    LnvValue v_true = lnv_value_bool(true);
    LnvValue v_dur;
    LnvValue bg;
    uint32_t i, f;
    double sum = 0.0;

    memset(&v_dur, 0, sizeof(v_dur));
    v_dur.type = LNV_VALUE_DURATION;
    v_dur.u.duration_ns = 400000000LL;
    bg = lnv_value_brush(lnv_paint_solid(lnv_color8(48u, 112u, 224u, 255u)));

    if (lnv_context_create(NULL, &ctx) != LNV_OK) return;
    gd.backend = LNV_GPU_BACKEND_AUTO;
    gd.flags = LNV_GPU_DEVICE_SOFTWARE;
    if (lnv_gpu_device_create(ctx, &gd, &dev) != LNV_OK) { lnv_context_destroy(ctx); return; }
    if (lnv_render2d_create(dev, NULL, &r2d) != LNV_OK) { lnv_gpu_device_destroy(dev); lnv_context_destroy(ctx); return; }

    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.width = W; td.height = H;
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET;
    (void)lnv_gpu_texture_create(dev, &td, NULL, &tex);

    ud.render2d = r2d;
    (void)lnv_ui_create(ctx, &ud, &ui);
    (void)lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC);
    if (enable_motion) (void)lnv_ui_enable_motion(ui);

    root = lnv_ui_root(ui);
    (void)lnv_node_create(ui, LNV_WIDGET_ABSOLUTE, &page);
    (void)lnv_node_append(ui, root, page);

    nodes = (LnvNode *)calloc(total_nodes, sizeof(LnvNode));
    ms = (double *)calloc(frames, sizeof(double));
    for (i = 0u; i < total_nodes; ++i) {
        LnvNode n = {0u};
        (void)lnv_node_create(ui, LNV_WIDGET_PANEL, &n);
        (void)lnv_node_set_length(ui, n, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp((float)((i % 100u) * 6u)));
        (void)lnv_node_set_length(ui, n, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp((float)((i / 100u) * 4u)));
        (void)lnv_node_set_length(ui, n, LNV_PROP_WIDTH, lnv_length_dp(4.0f));
        (void)lnv_node_set_length(ui, n, LNV_PROP_HEIGHT, lnv_length_dp(3.0f));
        (void)lnv_node_set(ui, n, LNV_PROP_BACKGROUND, &bg);
        if (i < anim_nodes) {
            (void)lnv_node_set(ui, n, LNV_PROP_MOVE_MOTION, &v_true);
            (void)lnv_node_set(ui, n, LNV_PROP_MOTION_DURATION, &v_dur);
        }
        (void)lnv_node_append(ui, page, n);
        nodes[i] = n;
    }

    fi.width = (float)W; fi.height = (float)H; fi.content_scale = 1.0f; fi.time_ns = 1000000000LL;
    /* Prime frame 0 so all nodes are shown before triggering moves. */
    (void)lnv_ui_begin_frame(ui, &fi);
    (void)lnv_ui_update(ui);
    {
        LnvRender2DTarget rt;
        LnvCanvas *c = NULL;
        memset(&rt, 0, sizeof(rt));
        rt.size = (uint32_t)sizeof(rt); rt.texture = tex; rt.content_scale = 1.0f; rt.load = LNV_GPU_LOAD_CLEAR;
        (void)lnv_gpu_begin_frame(dev, NULL);
        if (lnv_render2d_begin(r2d, &rt, &c) == LNV_OK) { (void)lnv_ui_draw(ui, c); (void)lnv_render2d_end(r2d, c, NULL); }
        (void)lnv_gpu_end_frame(dev);
        (void)lnv_gpu_wait_idle(dev);
    }

    /* Trigger all `anim_nodes` moving simultaneously! */
    if (anim_nodes > 0u) {
        for (i = 0u; i < anim_nodes; ++i) {
            (void)lnv_node_set_length(ui, nodes[i], LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp((float)((i % 100u) * 6u) + 40.0f));
        }
        fi.time_ns += 16000000LL;
        (void)lnv_ui_begin_frame(ui, &fi);
        (void)lnv_ui_update(ui);
        {
            LnvRender2DTarget rt;
            LnvCanvas *c = NULL;
            memset(&rt, 0, sizeof(rt));
            rt.size = (uint32_t)sizeof(rt); rt.texture = tex; rt.content_scale = 1.0f; rt.load = LNV_GPU_LOAD_CLEAR;
            (void)lnv_gpu_begin_frame(dev, NULL);
            if (lnv_render2d_begin(r2d, &rt, &c) == LNV_OK) { (void)lnv_ui_draw(ui, c); (void)lnv_render2d_end(r2d, c, NULL); }
            (void)lnv_gpu_end_frame(dev);
            (void)lnv_gpu_wait_idle(dev);
        }
    }

    for (f = 0u; f < warmup + frames; ++f) {
        LnvRender2DTarget rt;
        LnvCanvas *c = NULL;
        int64_t t0, t1;
        /* Keep springs moving across long runs by retargeting every 15 frames. */
        if (anim_nodes > 0u && (f % 15u) == 14u) {
            float shift = ((f / 15u) & 1u) ? 40.0f : 80.0f;
            for (i = 0u; i < anim_nodes; ++i) {
                (void)lnv_node_set_length(ui, nodes[i], LNV_PROP_ABSOLUTE_LEFT,
                                          lnv_length_dp((float)((i % 100u) * 6u) + shift));
            }
        }
        fi.time_ns += 8000000LL;
        memset(&rt, 0, sizeof(rt));
        rt.size = (uint32_t)sizeof(rt); rt.texture = tex; rt.content_scale = 1.0f; rt.load = LNV_GPU_LOAD_CLEAR;
        (void)lnv_gpu_begin_frame(dev, NULL);
        (void)lnv_render2d_begin(r2d, &rt, &c);
        t0 = lnv_time_now_ns();
        (void)lnv_ui_begin_frame(ui, &fi);
        (void)lnv_ui_update(ui);
        (void)lnv_ui_draw(ui, c);
        t1 = lnv_time_now_ns();
        (void)lnv_render2d_end(r2d, c, NULL);
        (void)lnv_gpu_end_frame(dev);
        (void)lnv_gpu_wait_idle(dev);
        if (f >= warmup) ms[f - warmup] = (double)(t1 - t0) * 1e-6;
    }

    qsort(ms, frames, sizeof(double), cmp_d_);
    for (f = 0u; f < frames; ++f) sum += ms[f];
    *out_mean_ms = sum / (double)frames;
    printf("scenario=%-22s nodes=%u anim=%u mean_ms=%.4f p50_ms=%.4f p95_ms=%.4f\n",
           name, (unsigned)total_nodes, (unsigned)anim_nodes, *out_mean_ms, ms[frames / 2u],
           ms[(frames * 95u) / 100u]);

    free(ms);
    free(nodes);
    lnv_ui_destroy(ui);
    lnv_gpu_texture_destroy(dev, tex);
    lnv_render2d_destroy(r2d);
    lnv_gpu_device_destroy(dev);
    lnv_context_destroy(ctx);
}

typedef struct Rows_ {
    LnvListModel base;
    uint32_t count;
    uint64_t moved; /* in front of the row with this key one has been put in */
    LnvListModelChangedFn fn;
    void *user;
} Rows_;

static uint32_t rows_count_(const LnvListModel *m) { return ((const Rows_ *)m)->count; }
static uint64_t rows_key_(const LnvListModel *m, uint32_t i) { return i < 2u ? i + 1u : (uint64_t)i + 1u - ((const Rows_ *)m)->moved; }
static LnvResult rows_sub_(LnvListModel *m, LnvListModelChangedFn fn, void *user, uint64_t *out)
{
    Rows_ *r = (Rows_ *)m;
    r->fn = fn;
    r->user = user;
    *out = 1u;
    return LNV_OK;
}
static void rows_unsub_(LnvListModel *m, uint64_t token)
{
    (void)token;
    ((Rows_ *)m)->fn = NULL;
}
static const LnvListModelVtbl rows_vtbl_ = {(uint32_t)sizeof(LnvListModelVtbl), rows_count_, rows_key_, NULL, NULL, rows_sub_, rows_unsub_};

static LnvResult rows_create_(LnvUi *ui, uint32_t type, void *user, LnvNode *out)
{
    const LnvValue fade = lnv_value_flags(1u);
    LnvResult r = lnv_node_create(ui, LNV_WIDGET_PANEL, out);
    (void)type;
    (void)user;
    if (r == LNV_OK) r = lnv_node_set(ui, *out, LNV_PROP_ENTER_MOTION, &fade);
    if (r == LNV_OK) r = lnv_node_set(ui, *out, LNV_PROP_EXIT_MOTION, &fade);
    if (r == LNV_OK) r = lnv_node_set_bool(ui, *out, LNV_PROP_MOVE_MOTION, true);
    return r;
}
static void rows_bind_(LnvUi *ui, LnvNode item, const LnvListModel *m, uint32_t i, void *user)
{
    (void)ui; (void)item; (void)m; (void)i; (void)user;
}

/* `each` changes before each of 40 updates; the time of one update with its changes. */
static double run_rows_(const char *name, bool motion, uint32_t rows, float extent, float cell, uint32_t each)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode list;
    Rows_ model;
    LnvListViewDelegate del;
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    double ms[40], sum = 0.0;
    uint32_t f, k;
    if (lnv_context_create(NULL, &ctx) != LNV_OK) return 0.0;
    if (lnv_ui_create(ctx, NULL, &ui) != LNV_OK) {
        lnv_context_destroy(ctx);
        return 0.0;
    }
    (void)lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED);
    if (motion) (void)lnv_ui_enable_motion(ui);
    memset(&model, 0, sizeof(model));
    model.base.vtbl = &rows_vtbl_;
    model.count = rows;
    memset(&del, 0, sizeof(del));
    del.size = (uint32_t)sizeof(del);
    del.create_item = rows_create_;
    del.bind_item = rows_bind_;
    (void)lnv_node_create(ui, LNV_WIDGET_LIST_VIEW, &list);
    (void)lnv_node_set_float(ui, list, LNV_PROP_ITEM_EXTENT, extent);
    if (cell > 0.0f) (void)lnv_node_set_float(ui, list, LNV_PROP_MIN_TILE_EXTENT, cell);
    (void)lnv_node_append(ui, lnv_ui_root(ui), list);
    (void)lnv_list_view_set_delegate(ui, list, &del);
    (void)lnv_list_view_set_model(ui, list, &model.base);
    fi.width = 1000.0f;
    fi.height = 1000.0f;
    fi.content_scale = 1.0f;
    for (f = 0u; f < 42u; ++f) {
        int64_t t0;
        fi.time_ns += 16000000LL;
        t0 = lnv_time_now_ns();
        for (k = 0u; f >= 2u && k < each; ++k) {
            LnvListChange c;
            memset(&c, 0, sizeof(c));
            c.kind = each > 1u || model.moved == 0u ? LNV_LIST_CHANGE_INSERT : LNV_LIST_CHANGE_REMOVE;
            c.index = each > 1u ? model.count : 2u;
            c.count = 1u;
            if (c.kind == LNV_LIST_CHANGE_INSERT) model.count++;
            else model.count--;
            if (each == 1u) model.moved ^= 1u;
            if (model.fn != NULL) model.fn(model.user, &c);
        }
        (void)lnv_ui_begin_frame(ui, &fi);
        (void)lnv_ui_update(ui);
        if (f >= 2u) ms[f - 2u] = (double)(lnv_time_now_ns() - t0) * 1e-6;
    }
    qsort(ms, 40u, sizeof(double), cmp_d_);
    for (f = 0u; f < 40u; ++f) sum += ms[f];
    printf("scenario=%-22s motion=%d mean_ms=%.4f p50_ms=%.4f p95_ms=%.4f\n", name, (int)motion, sum / 40.0, ms[20], ms[38]);
    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
    return ms[20];
}

int main(int argc, char **argv)
{
    uint32_t nodes = 10000u, anim = 1000u, warmup = 5u, frames = 30u;
    double off_s = 0.0, on_s = 0.0, off_a = 0.0, on_a = 0.0;
    int i;
    for (i = 1; i + 1 < argc; i += 2) {
        if (strcmp(argv[i], "--nodes") == 0) nodes = (uint32_t)strtoul(argv[i + 1], NULL, 10);
        else if (strcmp(argv[i], "--anim") == 0) anim = (uint32_t)strtoul(argv[i + 1], NULL, 10);
        else if (strcmp(argv[i], "--warmup") == 0) warmup = (uint32_t)strtoul(argv[i + 1], NULL, 10);
        else if (strcmp(argv[i], "--frames") == 0) frames = (uint32_t)strtoul(argv[i + 1], NULL, 10);
    }
    run_case_("static_motion_off", false, nodes, 0u, warmup, frames, &off_s);
    run_case_("static_motion_on",  true,  nodes, 0u, warmup, frames, &on_s);
    run_case_("active_motion_off", false, nodes, anim, warmup, frames, &off_a);
    run_case_("active_motion_on",  true,  nodes, anim, warmup, frames, &on_a);
    for (i = 0; i < 3; ++i) {
        static const struct { const char *name; uint32_t rows; float extent, cell; uint32_t each; } c[3] = {
            {"rows_million", 1000000u, 20.0f, 0.0f, 1u}, {"rows_grid", 100000u, 20.0f, 20.0f, 1u}, {"rows_one_by_one", 10u, 20.0f, 0.0f, 20000u}};
        const double off = run_rows_(c[i].name, false, c[i].rows, c[i].extent, c[i].cell, c[i].each);
        printf("delta_%s_ms=%.4f\n", c[i].name, run_rows_(c[i].name, true, c[i].rows, c[i].extent, c[i].cell, c[i].each) - off);
    }
    printf("delta_static_ms=%.4f delta_active_ms=%.4f\n", on_s - off_s, on_a - off_a);
    return 0;
}
