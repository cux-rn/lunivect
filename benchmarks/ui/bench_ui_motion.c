/*
 * Lunivect UI motion benchmark: 10,000 nodes with 0 and 1,000 simultaneously animating
 * (T6-FX-10, RFC-0046 §9: <= 1 ms added overhead in lnv_ui_update + lnv_ui_draw).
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
    printf("delta_static_ms=%.4f delta_active_ms=%.4f\n", on_s - off_s, on_a - off_a);
    return 0;
}
