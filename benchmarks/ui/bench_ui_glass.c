/*
 * Lunivect UI - glass benchmark (T6-FX-10, RFC-0054 §5): a 1920 x 1080 page of 400 coloured tiles, drawn to a texture, with
 * different numbers of GlassViews over it.
 * SPDX-License-Identifier: MIT
 *
 *   gpu_ms     time of the frame on the GPU (timestamp queries; 0 where the device has none)
 *   extra_ms   gpu_ms minus that of the page with the same panes in one colour
 *   cpu_ms     lnv_ui_update + lnv_ui_draw + lnv_render2d_end
 *   passes     filter passes of the frame
 *
 * Usage: bench-ui-glass [--backend d3d11|d3d12|vulkan|metal|gles3] [--software] [--frames N] [--warmup N]
 */
#include "lunivect/gpu.h"
#include "lunivect/render2d.h"
#include "lunivect/ui.h"
#include "lunivect/ui_widgets.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { BG_W = 1920, BG_H = 1080, BG_FRAMES = 400 };

typedef struct BgScene {
    const char *name;
    int kind;                              /* 0: none, 1: panes alone, 2: groups of three buttons, 3: all in one group, 4: one toolbar */
    bool glass;
} BgScene;

static const BgScene bg_scenes[] = {
    {"page", 0, false},
    {"toolbar_plain", 4, false},
    {"toolbar", 4, true},
    {"20_panes_plain", 1, false},
    {"20_panes", 1, true},
    {"20_groups_plain", 2, false},
    {"20_groups_of_3", 2, true},
    {"1_group_of_20", 3, true},
};
#define BG_SCENES ((uint32_t)(sizeof(bg_scenes) / sizeof(bg_scenes[0])))

static LnvResult bg_result = LNV_OK;

static void bg_ok(LnvResult r)
{
    if (r != LNV_OK && bg_result == LNV_OK) bg_result = r;
}

static LnvValue bg_len(float dip)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_LENGTH;
    v.u.length.value = dip;
    v.u.length.unit = LNV_UNIT_DP;
    return v;
}

static LnvNode bg_add(LnvUi *ui, LnvNode parent, LnvWidgetClassId cls, LnvRect at, const LnvColor8 *ground)
{
    LnvNode n = {0u};
    LnvValue v;
    bg_ok(lnv_node_create(ui, cls, &n));
    v = bg_len(at.x);
    bg_ok(lnv_node_set(ui, n, LNV_PROP_ABSOLUTE_LEFT, &v));
    v = bg_len(at.y);
    bg_ok(lnv_node_set(ui, n, LNV_PROP_ABSOLUTE_TOP, &v));
    v = bg_len(at.w);
    bg_ok(lnv_node_set(ui, n, LNV_PROP_WIDTH, &v));
    v = bg_len(at.h);
    bg_ok(lnv_node_set(ui, n, LNV_PROP_HEIGHT, &v));
    if (ground != NULL) {
        v = lnv_value_brush(lnv_paint_solid(*ground));
        bg_ok(lnv_node_set(ui, n, LNV_PROP_BACKGROUND, &v));
    }
    bg_ok(lnv_node_append(ui, parent, n));
    return n;
}

static void bg_pane(LnvUi *ui, LnvNode parent, LnvRect at, float radius, bool glass)
{
    const LnvColor8 tint = {30u, 40u, 60u, 90u};
    const LnvNode n = bg_add(ui, parent, glass ? LNV_WIDGET_GLASS_VIEW : LNV_WIDGET_ABSOLUTE, at, &tint);
    LnvValue v;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_CORNER_RADII;
    v.u.radii = lnv_corner_radii(radius);
    bg_ok(lnv_node_set(ui, n, LNV_PROP_CORNER_RADIUS, &v));
}

static LnvNode bg_group(LnvUi *ui, LnvNode page, LnvRect at, bool glass)
{
    const LnvNode n = bg_add(ui, page, glass ? LNV_WIDGET_GLASS_VIEW : LNV_WIDGET_ABSOLUTE, at, NULL);
    if (!glass) return n;
    bg_ok(lnv_node_set_bool(ui, n, LNV_PROP_GLASS_GROUP, true));
    bg_ok(lnv_node_set_float(ui, n, LNV_PROP_GLASS_MERGE, 14.0f));
    return bg_add(ui, n, LNV_WIDGET_ABSOLUTE, lnv_rect(0.0f, 0.0f, at.w, at.h), NULL);
}

static void bg_build(LnvUi *ui, const BgScene *s)
{
    const LnvNode page = bg_add(ui, lnv_ui_root(ui), LNV_WIDGET_ABSOLUTE, lnv_rect(0.0f, 0.0f, (float)BG_W, (float)BG_H), NULL);
    LnvNode on;
    uint32_t i, k;
    for (i = 0u; i < 400u; ++i) {
        const LnvColor8 c = {(uint8_t)(i * 37u), (uint8_t)(i * 71u), (uint8_t)(i * 113u), 255u};
        (void)bg_add(ui, page, LNV_WIDGET_ABSOLUTE, lnv_rect(96.0f * (float)(i % 20u), 54.0f * (float)(i / 20u), 90.0f, 48.0f), &c);
    }
    if (s->kind == 4) bg_pane(ui, page, lnv_rect(560.0f, 980.0f, 800.0f, 72.0f), 36.0f, s->glass);
    on = s->kind == 3 ? bg_group(ui, page, lnv_rect(0.0f, 0.0f, (float)BG_W, (float)BG_H), s->glass) : page;
    for (i = 0u; i < 20u && s->kind >= 1 && s->kind <= 3; ++i) {
        const LnvRect at = lnv_rect(60.0f + 370.0f * (float)(i % 5u), 60.0f + 250.0f * (float)(i / 5u), 240.0f, 160.0f);
        if (s->kind != 2) {
            bg_pane(ui, on, at, 24.0f, s->glass);
            continue;
        }
        on = bg_group(ui, page, at, s->glass);
        for (k = 0u; k < 3u; ++k) bg_pane(ui, on, lnv_rect(58.0f * (float)k, 0.0f, 50.0f, 50.0f), 25.0f, s->glass);
    }
}

static int bg_compare(const void *a, const void *b)
{
    const double x = *(const double *)a, y = *(const double *)b;
    return x < y ? -1 : (x > y ? 1 : 0);
}

static double bg_median(double *v, uint32_t n)
{
    if (n == 0u) return 0.0;
    qsort(v, n, sizeof(double), bg_compare);
    return v[n / 2u];
}

/* One frame; its times in milliseconds. */
static void bg_frame(LnvGpuDevice *dev, LnvRender2D *r2d, LnvUi *ui, LnvGpuTexture tex, uint32_t f, double *cpu, double *gpu)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    LnvGpuFrameInfo info;
    LnvGpuFrameTiming ft;
    LnvRender2DTarget t;
    LnvCanvas *c = NULL;
    int64_t t0;
    memset(&info, 0, sizeof(info));
    memset(&ft, 0, sizeof(ft));
    memset(&t, 0, sizeof(t));
    t.size = (uint32_t)sizeof(t);
    t.texture = tex;
    t.load = LNV_GPU_LOAD_CLEAR;
    t.clear_color = lnv_color8(200u, 210u, 225u, 255u);
    t.content_scale = 1.0f;
    fi.width = (float)BG_W;
    fi.height = (float)BG_H;
    fi.time_ns = t.time_ns = (int64_t)(f + 1u) * 16LL * LNV_NS_PER_MS;
    bg_ok(lnv_gpu_begin_frame(dev, &info));
    t0 = lnv_time_now_ns();
    bg_ok(lnv_ui_begin_frame(ui, &fi));
    bg_ok(lnv_ui_update(ui));
    bg_ok(lnv_render2d_begin(r2d, &t, &c));
    if (c != NULL) {
        bg_ok(lnv_ui_draw(ui, c));
        bg_ok(lnv_render2d_end(r2d, c, NULL));
    }
    *cpu = (double)(lnv_time_now_ns() - t0) * 1e-6;
    bg_ok(lnv_gpu_end_frame(dev));
    bg_ok(lnv_gpu_wait_idle(dev));
    *gpu = lnv_gpu_frame_timing(dev, info.frame, &ft, NULL, 0u) == LNV_OK ? (double)ft.gpu_ns * 1e-6 : 0.0;
}

int main(int argc, char **argv)
{
    static double cpu[BG_FRAMES], gpu[BG_FRAMES];
    double plain = 0.0;
    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    LnvRender2D *r2d = NULL;
    LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();
    LnvGpuCaps caps = lnv_gpu_caps_init();
    LnvGpuTextureDesc td;
    LnvGpuTexture tex = {0u};
    uint32_t frames = 120u, warmup = 30u, s, f;
    int i;

    for (i = 1; i < argc; ++i) {
        const char *next = i + 1 < argc ? argv[i + 1] : NULL;
        if (strcmp(argv[i], "--software") == 0) {
            dd.flags |= LNV_GPU_DEVICE_SOFTWARE;
            continue;
        }
        if (next != NULL && strcmp(argv[i], "--frames") == 0) {
            frames = (uint32_t)strtoul(next, NULL, 10);
        } else if (next != NULL && strcmp(argv[i], "--warmup") == 0) {
            warmup = (uint32_t)strtoul(next, NULL, 10);
        } else if (next != NULL && strcmp(argv[i], "--backend") == 0) {
            if (strcmp(next, "d3d11") == 0) dd.backend = LNV_GPU_BACKEND_D3D11;
            else if (strcmp(next, "d3d12") == 0) dd.backend = LNV_GPU_BACKEND_D3D12;
            else if (strcmp(next, "vulkan") == 0) dd.backend = LNV_GPU_BACKEND_VULKAN;
            else if (strcmp(next, "metal") == 0) dd.backend = LNV_GPU_BACKEND_METAL;
            else if (strcmp(next, "gles3") == 0) dd.backend = LNV_GPU_BACKEND_GLES3;
            else return 2;
        } else {
            fprintf(stderr, "usage: bench-ui-glass [--backend NAME] [--software] [--frames N] [--warmup N]\n");
            return 2;
        }
        ++i;
    }
    if (frames == 0u || frames > BG_FRAMES) frames = 120u;

    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.width = BG_W;
    td.height = BG_H;
    td.mip_levels = td.sample_count = 1u;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET;
    if (lnv_context_create(NULL, &ctx) != LNV_OK) return 1;
    if (lnv_gpu_device_create(ctx, &dd, &dev) != LNV_OK || lnv_gpu_device_caps(dev, &caps) != LNV_OK ||
        lnv_gpu_texture_create(dev, &td, NULL, &tex) != LNV_OK || lnv_render2d_create(dev, NULL, &r2d) != LNV_OK) {
        fprintf(stderr, "bench-ui-glass: %s\n", lnv_context_last_error(ctx));
        return 1;
    }
    if ((caps.features & LNV_GPU_FEAT_FRAME_TIMING) != 0u) (void)lnv_gpu_set_timing(dev, true);
    printf("bench-ui-glass: %s on %s%s, %dx%d, %u frames\n", lnv_gpu_backend_name(caps.backend), caps.device_name,
           caps.software ? " (software)" : "", (int)BG_W, (int)BG_H, (unsigned)frames);
    printf("%-18s %8s %9s %8s %7s\n", "scene", "gpu_ms", "extra_ms", "cpu_ms", "passes");
    for (s = 0u; s < BG_SCENES && bg_result == LNV_OK; ++s) {
        LnvRender2DStats st = lnv_render2d_stats_init();
        LnvUiDesc ud = lnv_ui_desc_default();
        LnvUi *ui = NULL;
        double g;
        ud.render2d = r2d;
        if (lnv_ui_create(ctx, &ud, &ui) != LNV_OK) return 1;
        bg_ok(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT));
        bg_ok(lnv_ui_register_widget_glass_view(ui));
        bg_build(ui, &bg_scenes[s]);
        for (f = 0u; f < warmup + frames; ++f) {
            const uint32_t at = f < warmup ? 0u : f - warmup;
            bg_frame(dev, r2d, ui, tex, f, &cpu[at], &gpu[at]);
        }
        lnv_render2d_stats(r2d, &st);
        g = bg_median(gpu, frames);
        if (!bg_scenes[s].glass) plain = g;
        printf("%-18s %8.3f %9.3f %8.3f %7u\n", bg_scenes[s].name, g, g - plain, bg_median(cpu, frames), (unsigned)st.render_passes - 1u);
        lnv_ui_destroy(ui);
    }
    if (bg_result != LNV_OK) fprintf(stderr, "bench-ui-glass: error %d: %s\n", (int)bg_result, lnv_context_last_error(ctx));
    lnv_render2d_destroy(r2d);
    lnv_gpu_texture_destroy(dev, tex);
    lnv_gpu_device_destroy(dev);
    lnv_context_destroy(ctx);
    return bg_result == LNV_OK ? 0 : 1;
}
