/*
 * Lunivect Render2D benchmark (task T2-R2D-01, docs/rendering/02-renderer2d.md §11 row 1).
 * SPDX-License-Identifier: MIT
 *
 * Workload: 10,000 mixed UI primitives + 2,000 A8 atlas quads (standing in for glyphs until
 * T2-TEXT-01 / T2-R2D-03) on a 2560x1440 target across 10 scissor-clipped UI sections.
 * Measures CPU recording time (begin + 12,000 canvas calls), batch+submit time (end), total CPU
 * time (begin -> end), batch/instance counts, and steady-state heap allocations.
 *
 * Usage:
 *   bench-render2d [--backend d3d11|vulkan|metal|gles3] [--software]
 *                  [--frames 200] [--warmup 20] [--gradients 16] [--csv out.csv]
 */
#include "lunivect/core.h"
#include "lunivect/gpu.h"
#include "lunivect/render2d.h"
#if defined(_WIN32)
#  include "bench_vram_win.h"
#endif
#if defined(LNV_HAS_TEXT)
#  include "lunivect/text.h"
#  include "lunivect/render2d_text.h"
#  include "test_synth_font.h"
#endif

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BENCH_W 2560u
#define BENCH_H 1440u
#define BENCH_CARDS 500u          /* 25 x 20 cards -> 10,000 UI primitives + 2,000 A8 glyph quads */
#define BENCH_SECTIONS 10u        /* 50 cards per scissor section -> 10 batches */
#define BENCH_MAX_GRADS 256u

typedef struct BenchOpts {
    LnvGpuBackend backend;
    bool software;
    uint32_t frames;
    uint32_t warmup;
    uint32_t grad_count;
    const char *csv_path;
    const char *path_csv_path;
    const char *text128_csv_path;
} BenchOpts;

static LnvGpuBackend default_backend(void)
{
#if defined(_WIN32)
    return LNV_GPU_BACKEND_D3D11;
#elif defined(__APPLE__)
    return LNV_GPU_BACKEND_METAL;
#else
    return LNV_GPU_BACKEND_VULKAN;
#endif
}

static bool parse_args(int argc, char **argv, BenchOpts *o)
{
    int i;
    o->backend = default_backend();
    o->software = false;
    o->frames = 200u;
    o->warmup = 20u;
    o->grad_count = 16u;
    o->csv_path = NULL;
    o->path_csv_path = NULL;
    o->text128_csv_path = NULL;

    for (i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--software") == 0) {
            o->software = true;
        } else if (strcmp(argv[i], "--backend") == 0 && i + 1 < argc) {
            const char *b = argv[++i];
            if (strcmp(b, "d3d11") == 0) o->backend = LNV_GPU_BACKEND_D3D11;
            else if (strcmp(b, "vulkan") == 0) o->backend = LNV_GPU_BACKEND_VULKAN;
            else if (strcmp(b, "metal") == 0) o->backend = LNV_GPU_BACKEND_METAL;
            else if (strcmp(b, "gles3") == 0) o->backend = LNV_GPU_BACKEND_GLES3;
            else {
                fprintf(stderr, "bench-render2d: unknown backend '%s'\n", b);
                return false;
            }
        } else if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc) {
            o->frames = (uint32_t)strtoul(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--warmup") == 0 && i + 1 < argc) {
            o->warmup = (uint32_t)strtoul(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--gradients") == 0 && i + 1 < argc) {
            o->grad_count = (uint32_t)strtoul(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--csv") == 0 && i + 1 < argc) {
            o->csv_path = argv[++i];
        } else if (strcmp(argv[i], "--path-csv") == 0 && i + 1 < argc) {
            o->path_csv_path = argv[++i];
        } else if (strcmp(argv[i], "--text128-csv") == 0 && i + 1 < argc) {
            o->text128_csv_path = argv[++i];
        } else {
            fprintf(stderr, "bench-render2d: unknown option '%s'\n", argv[i]);
            return false;
        }
    }
    if (o->frames == 0u) o->frames = 1u;
    if (o->grad_count == 0u) o->grad_count = 1u;
    if (o->grad_count > BENCH_MAX_GRADS) o->grad_count = BENCH_MAX_GRADS;
    return true;
}

static int cmp_double(const void *a, const void *b)
{
    double da = *(const double *)a;
    double db = *(const double *)b;
    return (da < db) ? -1 : (da > db ? 1 : 0);
}

static double pct_sorted(const double *s, uint32_t n, double p)
{
    double idx = (double)(n - 1u) * (p / 100.0);
    uint32_t lo = (uint32_t)idx;
    uint32_t hi = (lo + 1u < n) ? (lo + 1u) : lo;
    double frac = idx - (double)lo;
    return s[lo] + (s[hi] - s[lo]) * frac;
}

int main(int argc, char **argv)
{
    BenchOpts opt;
    LnvTrackingAllocator tracker;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();
    LnvGpuTextureDesc td;
    LnvRender2DImageDesc idesc;
    LnvRender2DTarget target;
    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    LnvRender2D *r2d = NULL;
    LnvGpuTexture rt = {0};
    LnvRender2DImage img_icon = {0}, img_nine = {0}, img_glyph = {0};
    unsigned char icon_px[16u * 16u * 4u];
    unsigned char nine_px[9u * 9u * 4u];
    unsigned char glyph_px[16u * 16u];
    LnvGradientStop grad_stops[BENCH_MAX_GRADS][3];
    LnvPaint solid_card, solid_row, solid_border, solid_avatar, solid_badge, solid_line;
    LnvStroke st_1, st_2, st_spark;
    LnvBoxShadow card_shadow;
    LnvCornerRadii card_rad = lnv_corner_radii(6.0f);
    LnvCornerRadii btn_rad = lnv_corner_radii(4.0f);
    LnvInsets nine_src = {3.0f, 3.0f, 3.0f, 3.0f};
    LnvInsets nine_dst = {4.0f, 4.0f, 4.0f, 4.0f};
    LnvColor8 white = lnv_color8(255, 255, 255, 255);
    LnvColor8 glyph_tint = lnv_color8(28, 36, 52, 255);
    double *rec_ms = NULL;
    double *sub_ms = NULL;
    double *tot_ms = NULL;
    double *gpu_ms = NULL;
    uint64_t *gpu_frames = NULL;
    uint32_t *row_batches = NULL;
    uint32_t *row_instances = NULL;
    uint64_t *row_upload = NULL;
    uint64_t *row_allocs = NULL;
    LnvGpuCaps caps;
    bool timing_enabled = false;
    uint32_t next_unresolved = 0u;
    LnvAllocStats alloc_before = {0}, alloc_after = {0};
    LnvRender2DStats last_stats = lnv_render2d_stats_init();
    FILE *csv = NULL;
    uint32_t i, f, total_frames;
    LnvResult r;
#if defined(_WIN32)
    BenchVramInfo vram;
    memset(&vram, 0, sizeof(vram));
#endif
    memset(&caps, 0, sizeof(caps));

    if (!parse_args(argc, argv, &opt)) return 2;

    lnv_tracking_allocator_init(&tracker, lnv_default_allocator());
    cd.allocator = &tracker.iface;
    r = lnv_context_create(&cd, &ctx);
    if (r != LNV_OK) {
        fprintf(stderr, "bench-render2d: lnv_context_create failed: %s\n", lnv_result_name(r));
        lnv_tracking_allocator_destroy(&tracker);
        return 1;
    }

    dd.backend = opt.backend;
    dd.flags = opt.software ? LNV_GPU_DEVICE_SOFTWARE : 0u;
    r = lnv_gpu_device_create(ctx, &dd, &dev);
    if (r != LNV_OK) {
        const char *vk_opt = getenv("LNV_TEST_VK_OPTIONAL");
        if (opt.backend == LNV_GPU_BACKEND_VULKAN && vk_opt != NULL && vk_opt[0] == '1') {
            printf("SKIP bench-render2d (LNV_TEST_VK_OPTIONAL=1): %s\n", lnv_context_last_error(ctx));
            lnv_context_destroy(ctx);
            lnv_tracking_allocator_destroy(&tracker);
            return 0;
        }
        fprintf(stderr, "bench-render2d: lnv_gpu_device_create(%s) failed: %s (%s)\n",
                lnv_gpu_backend_name(opt.backend), lnv_result_name(r), lnv_context_last_error(ctx));
        lnv_context_destroy(ctx);
        lnv_tracking_allocator_destroy(&tracker);
        return 1;
    }
    caps = lnv_gpu_caps_init();
    if (lnv_gpu_device_caps(dev, &caps) != LNV_OK) {
        fprintf(stderr, "bench-render2d: lnv_gpu_device_caps failed\n");
        lnv_gpu_device_destroy(dev);
        lnv_context_destroy(ctx);
        lnv_tracking_allocator_destroy(&tracker);
        return 1;
    }
    if ((caps.features & LNV_GPU_FEAT_FRAME_TIMING) != 0u && lnv_gpu_set_timing(dev, true) == LNV_OK) {
        timing_enabled = true;
    }

    r = lnv_render2d_create(dev, NULL, &r2d);
    if (r != LNV_OK) {
        fprintf(stderr, "bench-render2d: lnv_render2d_create failed: %s (%s)\n",
                lnv_result_name(r), lnv_context_last_error(ctx));
        lnv_gpu_device_destroy(dev);
        lnv_context_destroy(ctx);
        lnv_tracking_allocator_destroy(&tracker);
        return 1;
    }

    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.width = BENCH_W;
    td.height = BENCH_H;
    td.mip_levels = 1u;
    td.sample_count = 1u;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET;
    td.debug_name = "bench.r2d.rt";
    r = lnv_gpu_texture_create(dev, &td, NULL, &rt);
    if (r != LNV_OK) {
        fprintf(stderr, "bench-render2d: target create failed: %s\n", lnv_result_name(r));
        lnv_render2d_destroy(r2d);
        lnv_gpu_device_destroy(dev);
        lnv_context_destroy(ctx);
        lnv_tracking_allocator_destroy(&tracker);
        return 1;
    }

    /* Procedural atlas assets: 16x16 RGBA8 icon, 9x9 nine-patch, 16x16 A8 glyph mask. */
    memset(icon_px, 200, sizeof(icon_px));
    memset(nine_px, 220, sizeof(nine_px));
    memset(glyph_px, 192, sizeof(glyph_px));

    memset(&idesc, 0, sizeof(idesc));
    idesc.size = (uint32_t)sizeof(idesc);
    idesc.width = 16u;
    idesc.height = 16u;
    idesc.format = LNV_RENDER2D_IMAGE_RGBA8;
    idesc.pixels = icon_px;
    r = lnv_render2d_image_create(r2d, &idesc, &img_icon);
    if (r == LNV_OK) {
        idesc.width = 9u;
        idesc.height = 9u;
        idesc.pixels = nine_px;
        r = lnv_render2d_image_create(r2d, &idesc, &img_nine);
    }
    if (r == LNV_OK) {
        idesc.width = 16u;
        idesc.height = 16u;
        idesc.format = LNV_RENDER2D_IMAGE_A8;
        idesc.pixels = glyph_px;
        r = lnv_render2d_image_create(r2d, &idesc, &img_glyph);
    }
    if (r != LNV_OK) {
        fprintf(stderr, "bench-render2d: image create failed: %s\n", lnv_result_name(r));
        lnv_gpu_texture_destroy(dev, rt);
        lnv_render2d_destroy(r2d);
        lnv_gpu_device_destroy(dev);
        lnv_context_destroy(ctx);
        lnv_tracking_allocator_destroy(&tracker);
        return 1;
    }

    for (i = 0u; i < opt.grad_count; ++i) {
        uint8_t c0 = (uint8_t)((i * 37u + 40u) & 0xFFu);
        uint8_t c1 = (uint8_t)((i * 73u + 90u) & 0xFFu);
        uint8_t c2 = (uint8_t)((i * 113u + 140u) & 0xFFu);
        grad_stops[i][0].offset = 0.0f;
        grad_stops[i][0].color = lnv_color8(c0, c1, 220u, 255u);
        grad_stops[i][1].offset = 0.5f;
        grad_stops[i][1].color = lnv_color8(c1, c2, c0, 255u);
        grad_stops[i][2].offset = 1.0f;
        grad_stops[i][2].color = lnv_color8(48u, c0, c2, 255u);
    }

    solid_card = lnv_paint_solid(lnv_color8(252, 253, 255, 255));
    solid_row = lnv_paint_solid(lnv_color8(232, 237, 246, 255));
    solid_border = lnv_paint_solid(lnv_color8(196, 204, 218, 255));
    solid_avatar = lnv_paint_solid(lnv_color8(66, 134, 244, 255));
    solid_badge = lnv_paint_solid(lnv_color8(52, 184, 118, 255));
    solid_line = lnv_paint_solid(lnv_color8(168, 178, 196, 255));
    st_1.width = 1.0f; st_1.align = LNV_STROKE_INSIDE; st_1.cap = LNV_STROKE_CAP_BUTT; st_1.join = LNV_STROKE_JOIN_ROUND; st_1.miter_limit = 4.0f;
    st_2.width = 2.0f; st_2.align = LNV_STROKE_CENTER; st_2.cap = LNV_STROKE_CAP_ROUND; st_2.join = LNV_STROKE_JOIN_ROUND; st_2.miter_limit = 4.0f;
    st_spark.width = 1.5f; st_spark.align = LNV_STROKE_CENTER; st_spark.cap = LNV_STROKE_CAP_ROUND; st_spark.join = LNV_STROKE_JOIN_ROUND; st_spark.miter_limit = 4.0f;
    card_shadow.offset = lnv_vec2(0.0f, 2.0f);
    card_shadow.blur = 4.0f;
    card_shadow.spread = 0.0f;
    card_shadow.color = lnv_color8(15, 24, 48, 48);

    memset(&target, 0, sizeof(target));
    target.size = (uint32_t)sizeof(target);
    target.texture = rt;
    target.load = LNV_GPU_LOAD_CLEAR;
    target.clear_color = lnv_color8(240, 243, 248, 255);
    target.content_scale = 1.0f;

    rec_ms = (double *)malloc((size_t)opt.frames * sizeof(double));
    sub_ms = (double *)malloc((size_t)opt.frames * sizeof(double));
    tot_ms = (double *)malloc((size_t)opt.frames * sizeof(double));
    gpu_ms = (double *)malloc((size_t)opt.frames * sizeof(double));
    gpu_frames = (uint64_t *)calloc((size_t)opt.frames, sizeof(uint64_t));
    row_batches = (uint32_t *)calloc((size_t)opt.frames, sizeof(uint32_t));
    row_instances = (uint32_t *)calloc((size_t)opt.frames, sizeof(uint32_t));
    row_upload = (uint64_t *)calloc((size_t)opt.frames, sizeof(uint64_t));
    row_allocs = (uint64_t *)calloc((size_t)opt.frames, sizeof(uint64_t));
    if (rec_ms == NULL || sub_ms == NULL || tot_ms == NULL || gpu_ms == NULL || gpu_frames == NULL ||
        row_batches == NULL || row_instances == NULL || row_upload == NULL || row_allocs == NULL) {
        fprintf(stderr, "bench-render2d: out of memory\n");
        return 1;
    }

    total_frames = opt.warmup + opt.frames;
    last_stats = lnv_render2d_stats_init();
    for (f = 0u; f < total_frames; ++f) {
        LnvCanvas *c = NULL;
        LnvGpuFrameInfo ginfo;
        LnvAllocStats f_before = {0}, f_after = {0};
        uint64_t t0, t1, t2;
        uint32_t sec;

        if (f == opt.warmup) {
            lnv_tracking_allocator_stats(&tracker, &alloc_before);
        }
        lnv_tracking_allocator_stats(&tracker, &f_before);

        memset(&ginfo, 0, sizeof(ginfo));
        r = lnv_gpu_begin_frame(dev, &ginfo);
        if (r != LNV_OK) {
            fprintf(stderr, "bench-render2d: begin_frame failed: %s\n", lnv_result_name(r));
            return 1;
        }
        if (timing_enabled && ginfo.completed_frame > 0u && f > opt.warmup) {
            uint32_t ready = f - opt.warmup;
            while (next_unresolved < ready && gpu_frames[next_unresolved] > 0u &&
                   gpu_frames[next_unresolved] <= ginfo.completed_frame) {
                LnvGpuFrameTiming ft;
                LnvResult tr = lnv_gpu_frame_timing(dev, gpu_frames[next_unresolved], &ft, NULL, 0u);
                if (tr == LNV_OK) {
                    gpu_ms[next_unresolved] = (double)ft.gpu_ns * 1e-6;
                    next_unresolved++;
                } else if (tr == LNV_ERR_BUSY) {
                    break;
                } else {
                    gpu_ms[next_unresolved] = -1.0;
                    next_unresolved++;
                }
            }
        }

        t0 = lnv_time_now_ns();
        r = lnv_render2d_begin(r2d, &target, &c);
        if (r != LNV_OK) {
            fprintf(stderr, "bench-render2d: render2d_begin failed: %s\n", lnv_result_name(r));
            return 1;
        }

        /* 10 scissor sections x 50 cards = 500 cards -> 10,000 UI primitives + 2,000 A8 glyph quads */
        for (sec = 0u; sec < BENCH_SECTIONS; ++sec) {
            uint32_t row0 = sec * 2u;
            uint32_t k;
            lnv_canvas_push_clip_rect(c, lnv_rect(0.0f, (float)(row0 * 72u), (float)BENCH_W, 144.0f));
            for (k = 0u; k < BENCH_CARDS / BENCH_SECTIONS; ++k) {
                uint32_t card = sec * (BENCH_CARDS / BENCH_SECTIONS) + k;
                uint32_t col = card % 25u;
                uint32_t row = card / 25u;
                float x = (float)(col * 102u) + 4.0f;
                float y = (float)(row * 72u) + 4.0f;
                uint32_t gi = card % opt.grad_count;
                LnvPaint gp_lin, gp_rad;
                LnvVec2 spark[4];

                memset(&gp_lin, 0, sizeof(gp_lin));
                gp_lin.kind = LNV_PAINT_LINEAR_GRADIENT;
                gp_lin.p0 = lnv_vec2(x, y);
                gp_lin.p1 = lnv_vec2(x + 94.0f, y);
                gp_lin.stops = grad_stops[gi];
                gp_lin.stop_count = 3u;

                memset(&gp_rad, 0, sizeof(gp_rad));
                gp_rad.kind = LNV_PAINT_RADIAL_GRADIENT;
                gp_rad.p0 = lnv_vec2(x + 82.0f, y + 14.0f);
                gp_rad.radius = 8.0f;
                gp_rad.stops = grad_stops[(gi + 1u) % opt.grad_count];
                gp_rad.stop_count = 3u;

                /* 20 mixed UI primitives per card */
                lnv_canvas_draw_box_shadow(c, lnv_rect(x, y, 94.0f, 64.0f), card_rad, &card_shadow);
                lnv_canvas_fill_rounded_rect(c, lnv_rect(x, y, 94.0f, 64.0f), card_rad, &solid_card);
                lnv_canvas_stroke_rounded_rect(c, lnv_rect(x, y, 94.0f, 64.0f), card_rad, &st_1, &solid_border);
                lnv_canvas_fill_rounded_rect(c, lnv_rect(x + 4.0f, y + 4.0f, 86.0f, 12.0f), btn_rad, &gp_lin);
                lnv_canvas_fill_rounded_rect(c, lnv_rect(x + 4.0f, y + 48.0f, 40.0f, 12.0f), btn_rad, &gp_lin);
                lnv_canvas_fill_rect(c, lnv_rect(x + 4.0f, y + 20.0f, 52.0f, 6.0f), &solid_row);
                lnv_canvas_fill_rect(c, lnv_rect(x + 4.0f, y + 29.0f, 44.0f, 6.0f), &solid_row);
                lnv_canvas_fill_rect(c, lnv_rect(x + 4.0f, y + 38.0f, 36.0f, 6.0f), &solid_row);
                lnv_canvas_stroke_rect(c, lnv_rect(x + 4.0f, y + 20.0f, 52.0f, 6.0f), &st_1, &solid_border);
                lnv_canvas_stroke_rect(c, lnv_rect(x + 48.0f, y + 48.0f, 42.0f, 12.0f), &st_1, &solid_border);
                lnv_canvas_fill_ellipse(c, lnv_rect(x + 74.0f, y + 6.0f, 14.0f, 14.0f), &gp_rad);
                lnv_canvas_fill_ellipse(c, lnv_rect(x + 60.0f, y + 22.0f, 8.0f, 8.0f), &solid_badge);
                lnv_canvas_stroke_ellipse(c, lnv_rect(x + 74.0f, y + 6.0f, 14.0f, 14.0f), &st_1, &solid_avatar);
                lnv_canvas_stroke_arc(c, lnv_vec2(x + 81.0f, y + 32.0f), 6.0f, 0.0f, 4.2f, &st_2, &solid_avatar);
                lnv_canvas_stroke_line(c, lnv_vec2(x + 4.0f, y + 18.0f), lnv_vec2(x + 90.0f, y + 18.0f), &st_1, &solid_line);
                lnv_canvas_stroke_line(c, lnv_vec2(x + 4.0f, y + 46.0f), lnv_vec2(x + 90.0f, y + 46.0f), &st_1, &solid_line);
                spark[0] = lnv_vec2(x + 56.0f, y + 42.0f);
                spark[1] = lnv_vec2(x + 64.0f, y + 34.0f);
                spark[2] = lnv_vec2(x + 72.0f, y + 40.0f);
                spark[3] = lnv_vec2(x + 80.0f, y + 31.0f);
                lnv_canvas_stroke_polyline(c, spark, 4u, &st_spark, &solid_avatar);
                lnv_canvas_draw_image(c, img_icon, NULL, lnv_rect(x + 6.0f, y + 5.0f, 10.0f, 10.0f), white, LNV_CANVAS_SAMPLING_LINEAR);
                lnv_canvas_draw_image(c, img_icon, NULL, lnv_rect(x + 20.0f, y + 5.0f, 10.0f, 10.0f), white, LNV_CANVAS_SAMPLING_LINEAR);
                lnv_canvas_draw_nine_patch(c, img_nine, nine_src, lnv_rect(x + 48.0f, y + 48.0f, 42.0f, 12.0f), nine_dst, white);

                /* 4 A8 atlas quads per card = 2,000 glyph-scale quads across the frame */
                lnv_canvas_draw_image(c, img_glyph, NULL, lnv_rect(x + 6.0f, y + 21.0f, 8.0f, 8.0f), glyph_tint, LNV_CANVAS_SAMPLING_LINEAR);
                lnv_canvas_draw_image(c, img_glyph, NULL, lnv_rect(x + 15.0f, y + 21.0f, 8.0f, 8.0f), glyph_tint, LNV_CANVAS_SAMPLING_LINEAR);
                lnv_canvas_draw_image(c, img_glyph, NULL, lnv_rect(x + 24.0f, y + 21.0f, 8.0f, 8.0f), glyph_tint, LNV_CANVAS_SAMPLING_LINEAR);
                lnv_canvas_draw_image(c, img_glyph, NULL, lnv_rect(x + 33.0f, y + 21.0f, 8.0f, 8.0f), glyph_tint, LNV_CANVAS_SAMPLING_LINEAR);
            }
            lnv_canvas_pop(c);
        }

        t1 = lnv_time_now_ns();
        r = lnv_render2d_end(r2d, c, NULL);
        t2 = lnv_time_now_ns();
        if (r != LNV_OK) {
            fprintf(stderr, "bench-render2d: render2d_end failed: %s\n", lnv_result_name(r));
            return 1;
        }
        r = lnv_gpu_end_frame(dev);
        if (r != LNV_OK) {
            fprintf(stderr, "bench-render2d: end_frame failed: %s\n", lnv_result_name(r));
            return 1;
        }

        lnv_render2d_stats(r2d, &last_stats);
        lnv_tracking_allocator_stats(&tracker, &f_after);

        if (f >= opt.warmup) {
            uint32_t idx = f - opt.warmup;
            rec_ms[idx] = (double)(t1 - t0) / 1e6;
            sub_ms[idx] = (double)(t2 - t1) / 1e6;
            tot_ms[idx] = (double)(t2 - t0) / 1e6;
            gpu_ms[idx] = -1.0;
            gpu_frames[idx] = timing_enabled ? ginfo.frame : 0u;
            row_batches[idx] = last_stats.batches;
            row_instances[idx] = last_stats.instances;
            row_upload[idx] = last_stats.upload_bytes;
            row_allocs[idx] = (uint64_t)(f_after.total_count - f_before.total_count);
        }
    }

    lnv_tracking_allocator_stats(&tracker, &alloc_after);
    (void)lnv_gpu_wait_idle(dev);
    if (timing_enabled) {
        while (next_unresolved < opt.frames) {
            LnvGpuFrameTiming ft;
            if (gpu_frames[next_unresolved] > 0u &&
                lnv_gpu_frame_timing(dev, gpu_frames[next_unresolved], &ft, NULL, 0u) == LNV_OK) {
                gpu_ms[next_unresolved] = (double)ft.gpu_ns * 1e-6;
            }
            next_unresolved++;
        }
    }
#if defined(_WIN32)
    (void)bench_vram_query_process(caps.device_name, opt.software, &vram);
    bench_vram_print(&vram);
#endif
    if (opt.csv_path != NULL) {
        csv = fopen(opt.csv_path, "wb");
        if (csv == NULL) {
            fprintf(stderr, "bench-render2d: cannot open '%s' for writing\n", opt.csv_path);
            return 1;
        }
        fprintf(csv, "frame,record_ms,batch_submit_ms,total_ms,gpu_time_ms,batches,instances,upload_bytes,alloc_delta\n");
        for (i = 0u; i < opt.frames; ++i) {
            fprintf(csv, "%u,%.6f,%.6f,%.6f,%.6f,%u,%u,%llu,%llu\n",
                    i, rec_ms[i], sub_ms[i], tot_ms[i], gpu_ms[i],
                    (unsigned)row_batches[i], (unsigned)row_instances[i],
                    (unsigned long long)row_upload[i], (unsigned long long)row_allocs[i]);
        }
        fclose(csv);
    }

    qsort(rec_ms, opt.frames, sizeof(double), cmp_double);
    qsort(sub_ms, opt.frames, sizeof(double), cmp_double);
    qsort(tot_ms, opt.frames, sizeof(double), cmp_double);

    printf("bench-render2d: backend=%s software=%d frames=%u warmup=%u gradients=%u "
           "batches=%u instances=%u upload_bytes=%llu steady_allocs=%llu "
           "record_p50_ms=%.4f batch_submit_p50_ms=%.4f total_p50_ms=%.4f total_p95_ms=%.4f total_p99_ms=%.4f\n",
           lnv_gpu_backend_name(opt.backend), opt.software ? 1 : 0,
           (unsigned)opt.frames, (unsigned)opt.warmup, (unsigned)opt.grad_count,
           (unsigned)last_stats.batches, (unsigned)last_stats.instances,
           (unsigned long long)last_stats.upload_bytes,
           (unsigned long long)(alloc_after.total_count - alloc_before.total_count),
           pct_sorted(rec_ms, opt.frames, 50.0),
           pct_sorted(sub_ms, opt.frames, 50.0),
           pct_sorted(tot_ms, opt.frames, 50.0),
           pct_sorted(tot_ms, opt.frames, 95.0),
           pct_sorted(tot_ms, opt.frames, 99.0));

    free(row_allocs);
    free(row_upload);
    free(row_instances);
    free(row_batches);
    free(gpu_frames);
    free(gpu_ms);
    free(rec_ms);
    free(sub_ms);
    free(tot_ms);

    /* Optional path tessellation benchmark (KI-043 / T2-R2D-02 PR 4: 4096 & 65535 pts). */
    if (opt.path_csv_path != NULL) {
        static const struct {
            const char *name;
            uint32_t n;
            bool sawtooth;
            uint32_t iters_full;
        } cases[4] = {
            {"convex_4096", 4096u, false, 30u},
            {"convex_65535", 65535u, false, 10u},
            {"sawtooth_4096", 4096u, true, 30u},
            {"sawtooth_65535", 65535u, true, 10u},
        };
        FILE *pcsv = fopen(opt.path_csv_path, "wb");
        uint32_t ci;
        if (pcsv == NULL) {
            fprintf(stderr, "bench-render2d: failed to open '%s'\n", opt.path_csv_path);
            return 1;
        }
        fprintf(pcsv, "case,iter,tess_ms,total_ms,path_triangles\n");
        for (ci = 0u; ci < 4u; ++ci) {
            uint32_t n = cases[ci].n;
            uint32_t iters = opt.frames < 50u ? 3u : cases[ci].iters_full;
            uint32_t warm = opt.warmup < 5u ? 1u : 3u;
            LnvPathVerb *verbs = (LnvPathVerb *)malloc((size_t)(n + 1u) * sizeof(LnvPathVerb));
            LnvVec2 *pts = (LnvVec2 *)malloc((size_t)n * sizeof(LnvVec2));
            double *samples = (double *)malloc((size_t)iters * sizeof(double));
            LnvPathData pd;
            uint32_t k, it;
            if (verbs == NULL || pts == NULL || samples == NULL) {
                fprintf(stderr, "bench-render2d: out of memory allocating path case %s\n", cases[ci].name);
                fclose(pcsv);
                free(verbs); free(pts); free(samples);
                return 1;
            }
            verbs[0] = LNV_PATH_MOVE_TO;
            for (k = 1u; k < n; ++k) verbs[k] = LNV_PATH_LINE_TO;
            verbs[n] = LNV_PATH_CLOSE;
            for (k = 0u; k < n; ++k) {
                double ang = (2.0 * 3.14159265358979323846 * (double)k) / (double)n;
                double rad = cases[ci].sawtooth ? (((k & 1u) == 0u) ? 500.0 : 300.0) : 500.0;
                pts[k].x = (float)(1280.0 + rad * cos(ang));
                pts[k].y = (float)(720.0 + rad * sin(ang));
            }
            pd.verbs = verbs;
            pd.verb_count = n + 1u;
            pd.points = pts;
            pd.point_count = n;

            for (it = 0u; it < warm + iters; ++it) {
                LnvCanvas *c = NULL;
                int64_t t0, t1, t2;
                LnvRender2DStats ps = lnv_render2d_stats_init();
                r = lnv_gpu_begin_frame(dev, NULL);
                if (r != LNV_OK) { fprintf(stderr, "bench-render2d: path begin_frame failed\n"); return 1; }
                r = lnv_render2d_begin(r2d, &target, &c);
                if (r != LNV_OK) { fprintf(stderr, "bench-render2d: path begin failed\n"); return 1; }
                t0 = lnv_time_now_ns();
                lnv_canvas_fill_path(c, &pd, LNV_FILL_NONZERO, &solid_avatar);
                t1 = lnv_time_now_ns();
                r = lnv_render2d_end(r2d, c, NULL);
                t2 = lnv_time_now_ns();
                if (r != LNV_OK) { fprintf(stderr, "bench-render2d: path end failed: %s\n", lnv_result_name(r)); return 1; }
                r = lnv_gpu_end_frame(dev);
                if (r != LNV_OK) { fprintf(stderr, "bench-render2d: path end_frame failed\n"); return 1; }
                lnv_render2d_stats(r2d, &ps);
                if (it >= warm) {
                    double tm = (double)(t1 - t0) / 1e6;
                    double tot = (double)(t2 - t0) / 1e6;
                    samples[it - warm] = tm;
                    fprintf(pcsv, "%s,%u,%.6f,%.6f,%u\n",
                            cases[ci].name, (unsigned)(it - warm), tm, tot, (unsigned)ps.path_triangles);
                }
            }
            qsort(samples, iters, sizeof(double), cmp_double);
            printf("bench-render2d-path: case=%s points=%u iters=%u tess_p50_ms=%.4f tess_p95_ms=%.4f\n",
                   cases[ci].name, (unsigned)n, (unsigned)iters,
                   pct_sorted(samples, iters, 50.0), pct_sorted(samples, iters, 95.0));
            free(verbs);
            free(pts);
            free(samples);
        }
        fclose(pcsv);
    }

#if defined(LNV_HAS_TEXT)
    /* Optional 128 px text line CPU benchmark (RFC-0008 §8: 0.5 ms threshold for triangulation cache). */
    if (opt.text128_csv_path != NULL) {
        static const char *kHeadline = "Lunivect 2D Vector Text 01234567";
        LnvTextEngine *teng = NULL;
        LnvFontCollection *fcol = NULL;
        LnvFontCollectionDesc fcd;
        LnvFontSource fsrc;
        size_t ttf_sz = 0u;
        uint8_t *ttf = lnv_build_synth_multiscript_ttf("BenchHeadlineFont", &ttf_sz);
        FILE *tcsv = fopen(opt.text128_csv_path, "wb");
        uint32_t ci;
        if (tcsv == NULL || ttf == NULL) {
            fprintf(stderr, "bench-render2d: failed to initialize text128 benchmark\n");
            if (tcsv != NULL) fclose(tcsv);
            free(ttf);
            return 1;
        }
        r = lnv_text_engine_create(ctx, NULL, &teng);
        if (r != LNV_OK) { fprintf(stderr, "bench-render2d: text engine failed\n"); fclose(tcsv); free(ttf); return 1; }
        memset(&fsrc, 0, sizeof(fsrc));
        fsrc.data = ttf;
        fsrc.data_size = ttf_sz;
        memset(&fcd, 0, sizeof(fcd));
        fcd.size = (uint32_t)sizeof(fcd);
        fcd.sources = &fsrc;
        fcd.source_count = 1u;
        fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
        r = lnv_font_collection_create(teng, &fcd, &fcol);
        if (r != LNV_OK) { fprintf(stderr, "bench-render2d: font collection failed\n"); fclose(tcsv); lnv_text_engine_destroy(teng); free(ttf); return 1; }

        fprintf(tcsv, "case,iter,record_ms,total_ms,glyph_paths,path_triangles,steady_allocs\n");
        for (ci = 0u; ci < 4u; ++ci) {
            bool use_system = (ci >= 2u);
            bool uncached = ((ci & 1u) == 0u);
            const char *cname = (ci == 0u) ? "synth_128px_uncached"
                              : (ci == 1u) ? "synth_128px_cached"
                              : (ci == 2u) ? "system_128px_uncached"
                                           : "system_128px_cached";
            LnvTextStyle st;
            LnvTextLayoutDesc ld;
            LnvTextLayout *ly = NULL;
            uint32_t iters = opt.frames < 50u ? 10u : opt.frames;
            uint32_t warm = opt.warmup < 5u ? 2u : opt.warmup;
            double *rec_s = (double *)malloc((size_t)iters * sizeof(double));
            double *tot_s = (double *)malloc((size_t)iters * sizeof(double));
            LnvAllocStats ab = {0}, aa = {0};
            LnvRender2DStats last_ts = lnv_render2d_stats_init();
            uint32_t it;

            memset(&st, 0, sizeof(st));
            st.font.family = use_system ? "Segoe UI, sans-serif" : "BenchHeadlineFont";
            st.font.weight = 400u;
            st.size = 128.0f;
            st.color = lnv_color8(24, 30, 42, 255);
            memset(&ld, 0, sizeof(ld));
            ld.size = (uint32_t)sizeof(ld);
            ld.fonts = use_system ? NULL : fcol;
            ld.text = kHeadline;
            ld.text_len = strlen(kHeadline);
            ld.styles = &st;
            ld.style_count = 1u;
            if (lnv_text_layout_create(teng, &ld, &ly) != LNV_OK || lnv_text_layout_run_count(ly) == 0u) {
                if (ly != NULL) lnv_text_layout_destroy(ly);
                free(rec_s); free(tot_s);
                continue;
            }
            last_ts = lnv_render2d_stats_init();
            for (it = 0u; it < warm + iters; ++it) {
                LnvCanvas *c = NULL;
                int64_t t0, t1, t2;
                if (it == warm) lnv_tracking_allocator_stats(&tracker, &ab);
                r = lnv_gpu_begin_frame(dev, NULL);
                if (r != LNV_OK) { fprintf(stderr, "bench-render2d: text128 begin_frame failed\n"); return 1; }
                r = lnv_render2d_begin(r2d, &target, &c);
                if (r != LNV_OK) { fprintf(stderr, "bench-render2d: text128 begin failed\n"); return 1; }
                t0 = lnv_time_now_ns();
                if (uncached) {
                    /* Tiny rotation forces direct per-frame triangulation without cache reuse. */
                    LnvMat3 xf = lnv_mat3_rotate(0.0001f);
                    lnv_canvas_push_transform(c, &xf);
                    lnv_canvas_draw_text_layout(c, ly, lnv_vec2(40.0f, 200.0f));
                    lnv_canvas_pop(c);
                } else {
                    lnv_canvas_draw_text_layout(c, ly, lnv_vec2(40.0f, 200.0f));
                }
                t1 = lnv_time_now_ns();
                r = lnv_render2d_end(r2d, c, NULL);
                t2 = lnv_time_now_ns();
                if (r != LNV_OK) { fprintf(stderr, "bench-render2d: text128 end failed\n"); return 1; }
                r = lnv_gpu_end_frame(dev);
                if (r != LNV_OK) { fprintf(stderr, "bench-render2d: text128 end_frame failed\n"); return 1; }
                lnv_render2d_stats(r2d, &last_ts);
                if (it >= warm) {
                    rec_s[it - warm] = (double)(t1 - t0) / 1e6;
                    tot_s[it - warm] = (double)(t2 - t0) / 1e6;
                    fprintf(tcsv, "%s,%u,%.6f,%.6f,%u,%u,0\n",
                            cname, (unsigned)(it - warm), rec_s[it - warm], tot_s[it - warm],
                            (unsigned)last_ts.glyph_paths, (unsigned)last_ts.path_triangles);
                }
            }
            lnv_tracking_allocator_stats(&tracker, &aa);
            qsort(rec_s, iters, sizeof(double), cmp_double);
            qsort(tot_s, iters, sizeof(double), cmp_double);
            printf("bench-render2d-text128: case=%s iters=%u glyph_paths=%u path_tris=%u "
                   "steady_allocs=%llu record_p50_ms=%.4f total_p50_ms=%.4f total_p95_ms=%.4f\n",
                   cname, (unsigned)iters, (unsigned)last_ts.glyph_paths, (unsigned)last_ts.path_triangles,
                   (unsigned long long)(aa.total_count - ab.total_count),
                   pct_sorted(rec_s, iters, 50.0), pct_sorted(tot_s, iters, 50.0),
                   pct_sorted(tot_s, iters, 95.0));
            free(rec_s);
            free(tot_s);
            lnv_text_layout_destroy(ly);
        }
        fclose(tcsv);
        lnv_font_collection_release(fcol);
        lnv_text_engine_destroy(teng);
        free(ttf);
    }
#endif /* LNV_HAS_TEXT */

    (void)lnv_gpu_wait_idle(dev);
    lnv_render2d_image_destroy(r2d, img_icon);
    lnv_render2d_image_destroy(r2d, img_nine);
    lnv_render2d_image_destroy(r2d, img_glyph);
    lnv_gpu_texture_destroy(dev, rt);
    lnv_render2d_destroy(r2d);
    lnv_gpu_device_destroy(dev);
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_destroy(&tracker);
    return 0;
}
