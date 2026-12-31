/*
 * Lunivect Render2D layer filter and backdrop benchmark (T6-FX-03, T6-FX-05, RFC-0029 §10.1; ready-made effects, RFC-0052 §6; tilted
 * layers, RFC-0053 §5).
 * SPDX-License-Identifier: MIT
 *
 * Draws one scene per row at 1920x1080 and reports, as medians over the measured frames:
 *   gpu_ms     time of the frame on the GPU (timestamp queries; 0 where the device has none)
 *   extra_ms   gpu_ms minus that of the same content in a plain layer (backdrops: without them)
 *   cpu_ms     recording and submitting (lnv_render2d_begin to _end)
 *   wall_ms    the whole frame until the device is idle; the only GPU figure without timestamp queries
 * the render passes besides the one of the target and the memory of their textures, and the batches and heap allocations of one
 * steady-state frame.
 *
 * Usage: bench-render2d-filters [--backend d3d11|d3d12|vulkan|metal|gles3] [--software]
 *                               [--frames 120] [--warmup 30] [--scene NAME] [--queued] [--csv]
 * With --scene only that row is measured, or those: NAME,NAME. extra_ms equals gpu_ms if the plain one is not among them. --csv prints comma-separated rows instead
 * of the table.
 * With --queued the frames follow each other as in a window, without waiting for the device: wall_ms is then the mean from the first
 * measured frame to when all of them are done, and shows whether a frame has to wait for what the one before does.
 */
#include "bench_render2d_filters.h"
#include "lunivect/core.h"
#include "lunivect/gpu.h"
#include "lunivect/render2d.h"
#include "lunivect/render2d_effects.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BW 1920u
#define BH 1080u
#define MAX_FRAMES 2000u

typedef struct Scene {
    const char *name;
    int kind;        /* 0 = one full-screen layer, 1 = 24 cards of 240 x 160, 2 = one panel of 400 x 300,
                      * 3 = a page of 2,000 items under `filter` = 1: a bar at the top, 2: the full screen, 3: 8 panes of
                      * 240 x 160, 0: nothing; 4 = the same with 20,000 items; 5 = as 3, but every item is a batch of its own;
                      * with liquid glass instead 4: a floating bar and a button, 5: the 8 panes, 6: the 8 panes as one;
                      * 9 = one full-screen layer that holds no more than a line of small bars, 10 = one that holds a
                      * translucent card, 11 = a line of text: bars in a layer of 480 x 32, 12 = the 24 cards in one
                      * layer: the same picture with the passes of one */
    int filter;      /* 0 = none, 1 = blur, 2 = drop shadow, 3 = inner shadow, 4 = colour matrix, 5 = shadow with spread,
                      * 6 = curves, 7 = colour cube, 8 = outline, 9 = fade, 10 = noise, 11 = outline inside,
                      * 12 = bloom, 13 = bloom of what is brighter than half, 14 and more: see g_effects; -1 = none, but the
                      * layer is turned by `sigma` radians around the vertical line and seen in perspective */
    float sigma;     /* of an outline: its width; of a bloom: its radius */
    int plain;       /* index of the scene to subtract */
} Scene;

static const Scene g_scenes[] = {
    {"full_plain", 0, 0, 0.0f, 0},       {"full_blur_3", 0, 1, 3.0f, 0},      {"full_blur_6", 0, 1, 6.0f, 0},
    {"full_blur_12", 0, 1, 12.0f, 0},    {"full_blur_24", 0, 1, 24.0f, 0},    {"full_blur_64", 0, 1, 64.0f, 0},
    {"full_matrix", 0, 4, 0.0f, 0},      {"cards_plain", 1, 0, 0.0f, 7},      {"cards_shadow_8", 1, 2, 8.0f, 7},
    {"cards_shadow_24", 1, 2, 24.0f, 7}, {"cards_spread_8", 1, 5, 8.0f, 7},   {"cards_inner_4", 1, 3, 4.0f, 7},
    {"panel_plain", 2, 0, 0.0f, 12},     {"panel_blur_20", 2, 1, 20.0f, 12},  {"full_curves", 0, 6, 0.0f, 0},
    {"full_cube", 0, 7, 0.0f, 0},        {"full_fade", 0, 9, 0.0f, 0},        {"full_noise", 0, 10, 0.0f, 0},
    {"full_outline_2", 0, 8, 2.0f, 0},   {"full_outline_16", 0, 8, 16.0f, 0}, {"cards_outline_2", 1, 8, 2.0f, 7},
    {"cards_outline_8", 1, 8, 8.0f, 7},  {"page_plain", 3, 0, 0.0f, 22},      {"page_bar_20", 3, 1, 20.0f, 22},
    {"page_full_20", 3, 2, 20.0f, 22},   {"page_panes_20", 3, 3, 20.0f, 22},  {"page20k_plain", 4, 0, 0.0f, 26},
    {"page20k_bar_20", 4, 1, 20.0f, 26}, {"page20k_panes_20", 4, 3, 20.0f, 26}, {"mixed_plain", 5, 0, 0.0f, 29},
    {"mixed_bar_20", 5, 1, 20.0f, 29},   {"mixed_panes_20", 5, 3, 20.0f, 29}, {"full_inline_2", 0, 11, 2.0f, 0},
    {"full_inline_16", 0, 11, 16.0f, 0}, {"sparse_plain", 9, 0, 0.0f, 34},    {"sparse_outline_2", 9, 8, 2.0f, 34},
    {"sparse_outline_16", 9, 8, 16.0f, 34}, {"sparse_outline_64", 9, 8, 64.0f, 34},
    {"pale_plain", 10, 0, 0.0f, 38},     {"pale_inline_2", 10, 11, 2.0f, 38}, {"pale_inline_16", 10, 11, 16.0f, 38},
    {"page_glass_bar", 3, 4, 3.0f, 22},  {"page_glass_8", 3, 5, 3.0f, 22},    {"page_glass_1x8", 3, 6, 3.0f, 22},
    {"full_bloom_8", 0, 12, 8.0f, 0},    {"full_bloom_24", 0, 12, 24.0f, 0},  {"full_bloom_64", 0, 12, 64.0f, 0},
    {"full_bloom_256", 0, 12, 256.0f, 0}, {"full_bloom_24_thr", 0, 13, 24.0f, 0}, {"cards_bloom_24", 1, 12, 24.0f, 7},
    {"line_plain", 11, 0, 0.0f, 50},     {"line_bloom_12", 11, 12, 12.0f, 50}, {"line_bloom_24", 11, 12, 24.0f, 50},
    {"full_vignette", 0, 14, 0.0f, 0},   {"full_directional", 0, 15, 0.0f, 0}, {"full_zoom", 0, 16, 0.0f, 0},
    {"full_spin", 0, 17, 0.0f, 0},       {"full_progressive", 0, 18, 0.0f, 0}, {"full_wave", 0, 19, 0.0f, 0},
    {"full_convolve", 0, 20, 0.0f, 0},   {"full_bevel", 0, 21, 0.0f, 0},       {"full_hsl", 0, 22, 0.0f, 0},
    {"panel_flat", 2, -1, 0.0f, 12},     {"panel_tilt", 2, -1, 0.6f, 12},      {"panel_steep", 2, -1, 1.4f, 12},
    {"cards_tilt", 1, -1, 0.6f, 7},      {"full_tilt", 0, -1, 0.6f, 0},
    {"onelayer_plain", 12, 0, 0.0f, 67}, {"onelayer_shadow_8", 12, 2, 8.0f, 67}, {"onelayer_shadow_24", 12, 2, 24.0f, 67},
};
#define SCENE_COUNT ((uint32_t)(sizeof(g_scenes) / sizeof(g_scenes[0])))

#define CUBE 33u
static LnvGpuTexture g_curves, g_cube;

/* The colours are of no importance; the size of the textures is. */
static LnvResult make_tables(LnvGpuDevice *dev)
{
    static unsigned char texels[CUBE * CUBE * CUBE * 4u];
    LnvGpuTextureDesc td = lnv_gpu_texture_desc_default();
    LnvGpuTextureData init;
    LnvResult r;
    uint32_t i;
    for (i = 0u; i < (uint32_t)sizeof(texels); ++i) texels[i] = (unsigned char)(i * 7u);
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.usage = LNV_GPU_TEXTURE_SAMPLED;
    td.width = 256u;
    td.height = 1u;
    init.data = texels;
    init.row_pitch = td.width * 4u;
    r = lnv_gpu_texture_create(dev, &td, &init, &g_curves);
    if (r != LNV_OK) return r;
    td.width = CUBE * CUBE;
    td.height = CUBE;
    init.row_pitch = td.width * 4u;
    return lnv_gpu_texture_create(dev, &td, &init, &g_cube);
}

static void draw_content(LnvCanvas *c, LnvRect r)
{
    LnvPaint card = lnv_paint_solid(lnv_color8(250u, 250u, 252u, 255u));
    LnvPaint ink = lnv_paint_solid(lnv_color8(40u, 90u, 200u, 255u));
    int i;
    lnv_canvas_fill_rounded_rect(c, r, lnv_corner_radii(12.0f), &card);
    for (i = 0; i < 6; ++i) {
        lnv_canvas_fill_rounded_rect(c, lnv_rect(r.x + 16.0f, r.y + 16.0f + (float)i * (r.h - 32.0f) / 6.0f, r.w * 0.6f, 8.0f),
                                     lnv_corner_radii(4.0f), &ink);
    }
}

/* The most expensive kinds of lunivect/render2d_effects.h and a few of the others. */
static LnvFilterOp effect(int filter)
{
    static const float emboss[9] = {-2.0f, -1.0f, 0.0f, -1.0f, 1.0f, 1.0f, 0.0f, 1.0f, 2.0f};
    const LnvVec2 middle = lnv_vec2((float)BW * 0.5f, (float)BH * 0.5f);
    switch (filter) {
    case 14: return lnv_effect_vignette(0.7f, 0.4f, 0.6f, lnv_color8(0u, 0u, 0u, 255u));
    case 15: return lnv_effect_directional_blur(0.5f, 80.0f);
    case 16: return lnv_effect_zoom_blur(middle, 0.2f);
    case 17: return lnv_effect_spin_blur(middle, 0.2f);
    case 18: return lnv_effect_progressive_blur(lnv_vec2(0.0f, 0.0f), lnv_vec2(0.0f, (float)BH), 24.0f, 0.0f);
    case 19: return lnv_effect_wave(0.0f, 6.0f, 60.0f, 1.0f);
    case 20: return lnv_effect_convolve(emboss, 0.0f, 0.0f);
    case 21: return lnv_effect_bevel(6.0f, -2.2f, 0.7f, 0.6f);
    default: return lnv_effect_hsl(1.0f, 0.3f, 0.0f);
    }
}

static LnvRect card(int i) { return lnv_rect(60.0f + 300.0f * (float)(i % 6), 60.0f + 250.0f * (float)(i / 6), 240.0f, 160.0f); }

static void draw_layer(LnvCanvas *c, const Scene *s, LnvRect r)
{
    LnvCanvasLayer l = lnv_canvas_layer_default();
    LnvFilterOp op = lnv_filter_blur(s->sigma);
    LnvColor8 dark = lnv_color8(0u, 0u, 0u, 90u);
    if (s->filter == 2 || s->filter == 5) op = lnv_filter_drop_shadow(lnv_vec2(0.0f, 6.0f), s->sigma, dark);
    if (s->filter == 5) op.u.shadow.spread = 6.0f;
    if (s->filter == 3) op = lnv_filter_inner_shadow(lnv_vec2(0.0f, 2.0f), s->sigma, dark);
    if (s->filter == 4) op = lnv_filter_saturate(0.4f);
    if (s->filter == 6) op = lnv_filter_color_lut(g_curves, LNV_FILTER_LUT_CURVES);
    if (s->filter == 7) op = lnv_filter_color_lut(g_cube, LNV_FILTER_LUT_CUBE);
    if (s->filter == 8) op = lnv_filter_outline(s->sigma, dark);
    if (s->filter == 11) {
        op = lnv_filter_outline(0.0f, dark);
        op.u.outline.inner = s->sigma;
    }
    if (s->filter == 9) op = lnv_filter_fade(lnv_vec2(r.x, r.y), lnv_vec2(r.x, r.y + 40.0f));
    if (s->filter == 10) op = lnv_filter_noise(0.1f);
    if (s->filter == 12 || s->filter == 13) op = lnv_filter_bloom(s->sigma, 1.5f);
    if (s->filter == 13) op.u.bloom.threshold = 0.5f;
    if (s->filter >= 14) op = effect(s->filter);
    l.bounds = r;
    if (s->filter > 0) {
        l.filters = &op;
        l.filter_count = 1u;
    }
    if (s->filter < 0) {
        const LnvMat4 m = lnv_mat4_tilt(lnv_vec2(r.x + r.w * 0.5f, r.y + r.h * 0.5f), 0.0f, s->sigma, 2.0f * r.w);
        LnvCanvasWarp warp = lnv_canvas_warp_default();
        warp.matrix = &m;
        lnv_canvas_push_warp_layer(c, &l, &warp);
    } else {
        lnv_canvas_push_layer(c, &l);
    }
    if (s->kind == 9) {
        LnvPaint ink = lnv_paint_solid(lnv_color8(40u, 90u, 200u, 255u));
        int i;
        for (i = 0; i < 60; ++i) lnv_canvas_fill_rect(c, lnv_rect(300.0f + 20.0f * (float)i, 500.0f, 6.0f, 40.0f), &ink);
    } else if (s->kind == 11) {
        LnvPaint ink = lnv_paint_solid(lnv_color8(40u, 90u, 200u, 255u));
        int i;
        for (i = 0; i < 40; ++i) lnv_canvas_fill_rect(c, lnv_rect(r.x + 12.0f * (float)i, r.y + 6.0f, 7.0f, 20.0f), &ink);
    } else if (s->kind == 10) {
        LnvPaint ink = lnv_paint_solid(lnv_color8(40u, 90u, 200u, 100u));
        lnv_canvas_fill_rounded_rect(c, lnv_rect(r.x + 8.0f, r.y + 8.0f, r.w - 16.0f, r.h - 16.0f), lnv_corner_radii(16.0f), &ink);
    } else if (s->kind == 12) {
        int i;
        for (i = 0; i < 24; ++i) draw_content(c, card(i));
    } else {
        draw_content(c, r);
    }
    lnv_canvas_pop(c);
}

static void draw_glass(LnvCanvas *c, const Scene *s, LnvRect *rects)
{
    LnvFilterOp op = lnv_filter_blur(s->sigma);
    LnvGlassShape shapes[8];
    LnvCanvasGlass g = lnv_canvas_glass_default();
    uint32_t i, count = s->filter == 4 ? 2u : 8u;
    rects[8] = lnv_rect(560.0f, 980.0f, 700.0f, 72.0f);
    rects[9] = lnv_rect(1270.0f, 980.0f, 72.0f, 72.0f);
    for (i = 0u; i < count; ++i) {
        shapes[i].rect = rects[s->filter == 4 ? 8u + i : i];
        shapes[i].radii = lnv_corner_radii(36.0f);
    }
    g.filters = &op;
    g.filter_count = 1u;
    g.merge = s->filter == 4 ? 16.0f : 0.0f;
    g.shape_count = s->filter == 5 ? 1u : count;
    for (i = 0u; i < (s->filter == 5 ? count : 1u); ++i) {
        g.shapes = &shapes[i];
        lnv_canvas_draw_glass(c, &g);
    }
}

/* Lines of small shapes over the whole canvas, like text in a list, then frosted glass over a part of it. */
static void draw_page(LnvCanvas *c, const Scene *s)
{
    int cols = s->kind != 4 ? 50 : 160, rows = s->kind != 4 ? 40 : 125, i, n = 0;
    float w = (float)BW / (float)cols, h = (float)BH / (float)rows;
    LnvPaint a = lnv_paint_solid(lnv_color8(40u, 90u, 200u, 255u)), b = lnv_paint_solid(lnv_color8(220u, 120u, 40u, 255u));
    LnvFilterOp ops[2];
    LnvCanvasBackdrop g = lnv_canvas_backdrop_default();
    LnvRect panes[10];
    for (i = 0; i < cols * rows; ++i) {
        if (s->kind == 5 && (i & 1) != 0) {   /* a path between two rectangles: none of them can be drawn together */
            static const LnvPathVerb verbs[4] = {LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE};
            float x = (float)(i % cols) * w, y = (float)(i / cols) * h;
            LnvVec2 pts[3];
            LnvPathData d;
            pts[0] = lnv_vec2(x, y);
            pts[1] = lnv_vec2(x + w * 0.8f, y + h * 0.3f);
            pts[2] = lnv_vec2(x, y + h * 0.6f);
            memset(&d, 0, sizeof(d));
            d.verbs = verbs;
            d.verb_count = 4u;
            d.points = pts;
            d.point_count = 3u;
            lnv_canvas_fill_path(c, &d, LNV_FILL_NONZERO, &a);
            continue;
        }
        lnv_canvas_fill_rounded_rect(c, lnv_rect((float)(i % cols) * w, (float)(i / cols) * h, w * 0.8f, h * 0.6f), lnv_corner_radii(2.0f),
                                     i % 7 == 0 ? &b : &a);
    }
    for (i = 0; i < 8; ++i) panes[i] = lnv_rect(100.0f + 440.0f * (float)(i % 4), 200.0f + 400.0f * (float)(i / 4), 240.0f, 160.0f);
    if (s->filter >= 4) {
        draw_glass(c, s, panes);
        return;
    }
    ops[0] = lnv_filter_blur(s->sigma);
    ops[1] = lnv_filter_saturate(1.6f);
    g.filters = ops;
    g.filter_count = 2u;
    if (s->filter == 1) g.rect = lnv_rect(0.0f, 0.0f, (float)BW, 64.0f);
    if (s->filter == 2) g.rect = lnv_rect(0.0f, 0.0f, (float)BW, (float)BH);
    if (s->filter == 3) g.radii = lnv_corner_radii(12.0f);
    if (s->filter != 0) n = s->filter == 3 ? 8 : 1;
    for (i = 0; i < n; ++i) {
        if (s->filter == 3) g.rect = panes[i];
        lnv_canvas_draw_backdrop(c, &g);
    }
}

static void draw_scene(LnvCanvas *c, const Scene *s)
{
    int i;
    if (s->kind >= 3 && s->kind <= 5) {
        draw_page(c, s);
        return;
    }
    if (s->kind == 11) {
        draw_layer(c, s, lnv_rect(720.0f, 520.0f, 480.0f, 32.0f));
    } else if (s->kind == 0 || s->kind >= 9) {
        draw_layer(c, s, lnv_rect(0.0f, 0.0f, (float)BW, (float)BH));
    } else if (s->kind == 1) {
        for (i = 0; i < 24; ++i) draw_layer(c, s, card(i));
    } else {
        draw_layer(c, s, lnv_rect(760.0f, 390.0f, 400.0f, 300.0f));
    }
}

static int cmp_double(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;
    return x < y ? -1 : (x > y ? 1 : 0);
}

static double median(double *v, uint32_t n)
{
    if (n == 0u) return 0.0;
    qsort(v, n, sizeof(double), cmp_double);
    return v[n / 2u];
}

typedef struct Out {
    void (*line)(void *user, const char *text);
    void *user;
} Out;

LNV_PRINTF_FORMAT(2, 3) static void say(const Out *out, const char *fmt, ...)
{
    char text[256];
    va_list args;
    va_start(args, fmt);
    (void)vsnprintf(text, sizeof(text), fmt, args);
    va_end(args);
    out->line(out->user, text);
}

/* `name` is one of `names`, which commas are between. */
static bool among(const char *names, const char *name)
{
    const size_t n = strlen(name);
    const char *at = names;
    while (at != NULL) {
        if (strncmp(at, name, n) == 0 && (at[n] == '\0' || at[n] == ',')) return true;
        at = strchr(at, ',');
        if (at != NULL) ++at;
    }
    return false;
}

int bench_render2d_filters(int argc, const char *const *argv, void (*line)(void *user, const char *text), void *user)
{
    Out out;
    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    LnvRender2D *r2d = NULL;
    LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();
    LnvContextDesc cd = lnv_context_desc_default();
    LnvTrackingAllocator tracker;
    LnvGpuCaps caps = lnv_gpu_caps_init();
    LnvGpuTextureDesc td;
    LnvGpuTexture rt;
    uint32_t frames = 120u, warmup = 30u, si, f;
    const char *only = NULL;
    double gpu_med[SCENE_COUNT];
    static double cpu[MAX_FRAMES], gpu[MAX_FRAMES], wall[MAX_FRAMES];
    bool timing = true, csv = false, queued = false;
    int i, code = 0;

    out.line = line;
    out.user = user;
    for (i = 1; i < argc; ++i) {
        const char *next = i + 1 < argc ? argv[i + 1] : NULL;
        if (strcmp(argv[i], "--software") == 0) {
            dd.flags |= LNV_GPU_DEVICE_SOFTWARE;
        } else if (strcmp(argv[i], "--frames") == 0 && next != NULL) {
            frames = (uint32_t)strtoul(next, NULL, 10);
            ++i;
        } else if (strcmp(argv[i], "--warmup") == 0 && next != NULL) {
            warmup = (uint32_t)strtoul(next, NULL, 10);
            ++i;
        } else if (strcmp(argv[i], "--scene") == 0 && next != NULL) {
            only = next;
            ++i;
        } else if (strcmp(argv[i], "--queued") == 0) {
            queued = true;
        } else if (strcmp(argv[i], "--csv") == 0) {
            csv = true;
        } else if (strcmp(argv[i], "--no-timing") == 0) {          /* what the timing costs: see wall_ms with and without */
            timing = false;
        } else if (strcmp(argv[i], "--backend") == 0 && next != NULL) {
            if (strcmp(next, "d3d11") == 0) dd.backend = LNV_GPU_BACKEND_D3D11;
            else if (strcmp(next, "d3d12") == 0) dd.backend = LNV_GPU_BACKEND_D3D12;
            else if (strcmp(next, "vulkan") == 0) dd.backend = LNV_GPU_BACKEND_VULKAN;
            else if (strcmp(next, "metal") == 0) dd.backend = LNV_GPU_BACKEND_METAL;
            else if (strcmp(next, "gles3") == 0) dd.backend = LNV_GPU_BACKEND_GLES3;
            else return 2;
            ++i;
        } else {
            say(&out, "usage: bench-render2d-filters [--backend NAME] [--software] [--frames N] [--warmup N] [--scene NAME[,NAME]] [--no-timing] [--queued] [--csv]");
            return 2;
        }
    }
    if (frames == 0u || frames > MAX_FRAMES) frames = 120u;

    lnv_tracking_allocator_init(&tracker, lnv_default_allocator());
    cd.allocator = &tracker.iface;
    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.width = BW;
    td.height = BH;
    td.mip_levels = 1u;
    td.sample_count = 1u;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_SAMPLED;
    td.debug_name = "bench.filters.rt";
    if (lnv_context_create(&cd, &ctx) != LNV_OK) return 1;
    if (lnv_gpu_device_create(ctx, &dd, &dev) != LNV_OK || lnv_render2d_create(dev, NULL, &r2d) != LNV_OK ||
        lnv_gpu_texture_create(dev, &td, NULL, &rt) != LNV_OK || lnv_gpu_device_caps(dev, &caps) != LNV_OK || make_tables(dev) != LNV_OK) {
        say(&out, "bench-render2d-filters: %s", lnv_context_last_error(ctx));
        return 1;
    }
    timing = timing && (caps.features & LNV_GPU_FEAT_FRAME_TIMING) != 0u && lnv_gpu_set_timing(dev, true) == LNV_OK;
    if (!csv) {
        say(&out, "bench-render2d-filters: %s on %s%s, %ux%u, %u frames, GPU timing %s", lnv_gpu_backend_name(caps.backend), caps.device_name,
            caps.software ? " (software)" : "", BW, BH, (unsigned)frames, timing ? "on" : "off");
    }
    if (csv) {
        say(&out, "scene,gpu_ms,extra_ms,cpu_ms,wall_ms,passes,layer_mib,batches,allocs");
    } else {
        say(&out, "%-18s %8s %9s %8s %8s %7s %9s %8s %7s", "scene", "gpu_ms", "extra_ms", "cpu_ms", "wall_ms", "passes", "layer_mib", "batches", "allocs");
    }
    for (si = 0u; si < SCENE_COUNT && code == 0; ++si) {
        const Scene *s = &g_scenes[si];
        LnvRender2DStats st = lnv_render2d_stats_init();
        uint32_t nc = 0u, ng = 0u, nw = 0u;
        double cpu_med, wall_med;
        uint64_t allocs = 0u;
        int64_t from = 0;
        gpu_med[si] = 0.0;
        if (only != NULL && !among(only, s->name)) continue;
        for (f = 0u; f < warmup + frames; ++f) {
            LnvGpuFrameInfo info;
            LnvRender2DTarget t;
            LnvCanvas *c = NULL;
            LnvAllocStats a0, a1;
            LnvGpuFrameTiming ft;
            int64_t t0, tf;
            memset(&info, 0, sizeof(info));
            memset(&t, 0, sizeof(t));
            t.size = (uint32_t)sizeof(t);
            t.texture = rt;
            t.load = LNV_GPU_LOAD_CLEAR;
            t.clear_color = lnv_color8(200u, 210u, 225u, 255u);
            t.content_scale = 1.0f;
            lnv_tracking_allocator_stats(&tracker, &a0);
            if (queued && f == warmup) {
                if (lnv_gpu_wait_idle(dev) != LNV_OK) { code = 1; break; }
                from = lnv_time_now_ns();
            }
            tf = lnv_time_now_ns();
            if (lnv_gpu_begin_frame(dev, &info) != LNV_OK) { code = 1; break; }
            t0 = lnv_time_now_ns();
            if (lnv_render2d_begin(r2d, &t, &c) != LNV_OK) { code = 1; break; }
            draw_scene(c, s);
            if (lnv_render2d_end(r2d, c, NULL) != LNV_OK) { code = 1; break; }
            if (f >= warmup) cpu[nc++] = (double)(lnv_time_now_ns() - t0) * 1e-6;
            if (lnv_gpu_end_frame(dev) != LNV_OK || ((!queued || f + 1u == warmup + frames) && lnv_gpu_wait_idle(dev) != LNV_OK)) { code = 1; break; }
            if (f >= warmup) wall[nw++] = (double)(lnv_time_now_ns() - tf) * 1e-6;
            memset(&ft, 0, sizeof(ft));
            if (timing && f >= warmup && lnv_gpu_frame_timing(dev, queued ? lnv_gpu_completed_frame(dev) : info.frame, &ft, NULL, 0u) == LNV_OK) {
                gpu[ng++] = (double)ft.gpu_ns * 1e-6;
            }
            lnv_tracking_allocator_stats(&tracker, &a1);
            allocs = a1.total_count - a0.total_count;
        }
        if (code != 0) {
            say(&out, "bench-render2d-filters: %s: %s", s->name, lnv_context_last_error(ctx));
            break;
        }
        lnv_render2d_stats(r2d, &st);
        gpu_med[si] = median(gpu, ng);
        cpu_med = median(cpu, nc);
        wall_med = queued ? (double)(lnv_time_now_ns() - from) * 1e-6 / (double)frames : median(wall, nw);
        say(&out, csv ? "%s,%.4f,%.4f,%.4f,%.4f,%u,%.2f,%u,%llu" : "%-18s %8.3f %9.3f %8.3f %8.3f %7u %9.2f %8u %7llu", s->name, gpu_med[si],
            gpu_med[si] - gpu_med[s->plain], cpu_med, wall_med, (unsigned)st.render_passes - 1u,
            (double)st.layer_bytes / (1024.0 * 1024.0), (unsigned)st.batches, (unsigned long long)allocs);
    }
    lnv_gpu_texture_destroy(dev, rt);
    lnv_gpu_texture_destroy(dev, g_curves);
    lnv_gpu_texture_destroy(dev, g_cube);
    lnv_render2d_destroy(r2d);
    lnv_gpu_device_destroy(dev);
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_destroy(&tracker);
    return code;
}

#if !defined(BENCH_FILTERS_LIBRARY)
static void print_line(void *user, const char *text)
{
    LNV_UNUSED(user);
    puts(text);
}

int main(int argc, char **argv)
{
    return bench_render2d_filters(argc, (const char *const *)argv, print_line, NULL);
}
#endif
