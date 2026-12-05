/*
 * Lunivect tests - Multi-DPI Render2D Golden scenes (task T2-R2D-01).
 * SPDX-License-Identifier: MIT
 *
 * Renders one 160x160 DIP showcase (4x4 grid covering every T2-R2D-01 primitive, gradient,
 * shadow, blend mode, clip, snapping, atlas RGBA8/A8 image, nine-patch and offscreen draw_texture)
 * at four DPI scales: 1.0 (160x160), 1.25 (200x200), 1.5 (240x240) and 2.0 (320x320).
 * References live under tests/golden/ref/<backend>/r2d_all_{100,125,150,200}.png.
 */
#include "golden.h"
#include "lnv_test.h"
#include "lunivect/core.h"
#include "lunivect/gpu.h"
#include "lunivect/render2d.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define R2D_G_DIP 160u
#define R2D_G_PI 3.14159265358979323846f

typedef struct R2dGLog {
    int warnings;
    char last[1024];
} R2dGLog;

static void r2d_g_log_write(void *user, const LnvLogRecord *rec)
{
    R2dGLog *l = (R2dGLog *)user;
    if (rec->message != NULL && strncmp(rec->message, "LNV_ERR_", 8) == 0) return;
    if (rec->level >= LNV_LOG_WARN) {
        l->warnings++;
        (void)snprintf(l->last, sizeof(l->last), "%s", rec->message != NULL ? rec->message : "");
    }
}

static bool r2d_g_env_on(const char *name)
{
    const char *v = getenv(name);
    return v != NULL && v[0] != '\0' && strcmp(v, "0") != 0;
}

static uint32_t r2d_g_device_flags(LnvGpuBackend backend)
{
    uint32_t flags = LNV_GPU_DEVICE_DEBUG;
    if (backend == LNV_GPU_BACKEND_D3D11) {
        if (!r2d_g_env_on("LNV_GOLDEN_HARDWARE")) flags |= LNV_GPU_DEVICE_SOFTWARE;
    } else if (backend == LNV_GPU_BACKEND_VULKAN) {
        if (!r2d_g_env_on("LNV_GOLDEN_HARDWARE")) flags |= LNV_GPU_DEVICE_SOFTWARE;
        if (!r2d_g_env_on("LNV_TEST_VK_VALIDATION")) flags &= ~LNV_GPU_DEVICE_DEBUG;
    } else if (backend == LNV_GPU_BACKEND_METAL) {
        /* Metal has no software device (RFC-0006). */
    }
    return flags;
}

static const char *r2d_g_backend_name(LnvGpuBackend backend)
{
    switch (backend) {
    case LNV_GPU_BACKEND_D3D11:  return "d3d11";
    case LNV_GPU_BACKEND_VULKAN: return "vulkan";
    case LNV_GPU_BACKEND_METAL:  return "metal";
    default:                     return "unknown";
    }
}

static void r2d_g_draw_showcase(LnvCanvas *c, LnvRender2DImage img_rgba, LnvRender2DImage img_a8,
                                LnvRender2DImage img_nine, LnvGpuTexture off_tex)
{
    /* Cell borders (subtle 1-DIP hairline grid dividing the 4x4 showcase) */
    {
        LnvPaint grid = lnv_paint_solid(lnv_color8(210, 216, 226, 255));
        LnvStroke st = {1.0f, LNV_STROKE_CENTER, LNV_STROKE_CAP_BUTT, LNV_STROKE_JOIN_ROUND, 4.0f};
        float p;
        for (p = 40.0f; p < 160.0f; p += 40.0f) {
            lnv_canvas_stroke_line(c, lnv_vec2(p, 0.0f), lnv_vec2(p, 160.0f), &st, &grid);
            lnv_canvas_stroke_line(c, lnv_vec2(0.0f, p), lnv_vec2(160.0f, p), &st, &grid);
        }
    }

    /* ---- Row 0: Rects, Rounded Rects, Ellipses, Arcs ---- */

    /* Cell (0,0): fill_rect + 1 DIP stroke_rect (CENTER, INSIDE, OUTSIDE) -> tests DPI pixel snapping */
    {
        LnvPaint fill_p = lnv_paint_solid(lnv_color8(54, 118, 224, 255));
        LnvPaint st_p = lnv_paint_solid(lnv_color8(24, 42, 74, 255));
        LnvPaint out_p = lnv_paint_solid(lnv_color8(224, 92, 64, 255));
        LnvStroke s_center = {1.0f, LNV_STROKE_CENTER, LNV_STROKE_CAP_BUTT, LNV_STROKE_JOIN_ROUND, 4.0f};
        LnvStroke s_inside = {2.0f, LNV_STROKE_INSIDE, LNV_STROKE_CAP_BUTT, LNV_STROKE_JOIN_ROUND, 4.0f};
        LnvStroke s_outside = {2.0f, LNV_STROKE_OUTSIDE, LNV_STROKE_CAP_BUTT, LNV_STROKE_JOIN_ROUND, 4.0f};

        lnv_canvas_fill_rect(c, lnv_rect(4.0f, 4.0f, 14.0f, 14.0f), &fill_p);
        lnv_canvas_stroke_rect(c, lnv_rect(4.0f, 4.0f, 14.0f, 14.0f), &s_inside, &st_p);

        lnv_canvas_stroke_rect(c, lnv_rect(22.0f, 5.0f, 13.0f, 13.0f), &s_center, &st_p);

        lnv_canvas_fill_rect(c, lnv_rect(8.0f, 23.0f, 24.0f, 10.0f), &fill_p);
        lnv_canvas_stroke_rect(c, lnv_rect(8.0f, 23.0f, 24.0f, 10.0f), &s_outside, &out_p);
    }

    /* Cell (1,0): asymmetric 4-corner rounded rect fill + INSIDE stroke */
    {
        LnvPaint fill_p = lnv_paint_solid(lnv_color8(44, 168, 132, 255));
        LnvPaint st_p = lnv_paint_solid(lnv_color8(18, 72, 58, 255));
        LnvCornerRadii rad = {2.0f, 8.0f, 14.0f, 5.0f};
        LnvStroke st = {2.0f, LNV_STROKE_INSIDE, LNV_STROKE_CAP_BUTT, LNV_STROKE_JOIN_ROUND, 4.0f};
        lnv_canvas_fill_rounded_rect(c, lnv_rect(45.0f, 6.0f, 30.0f, 28.0f), rad, &fill_p);
        lnv_canvas_stroke_rounded_rect(c, lnv_rect(45.0f, 6.0f, 30.0f, 28.0f), rad, &st, &st_p);
    }

    /* Cell (2,0): fill_ellipse + stroke_ellipse + rotated ellipse */
    {
        LnvPaint fill_p = lnv_paint_solid(lnv_color8(232, 162, 42, 255));
        LnvPaint st_p = lnv_paint_solid(lnv_color8(116, 62, 16, 255));
        LnvPaint rot_p = lnv_paint_solid(lnv_color8(152, 82, 214, 200));
        LnvStroke st = {2.0f, LNV_STROKE_CENTER, LNV_STROKE_CAP_BUTT, LNV_STROKE_JOIN_ROUND, 4.0f};

        lnv_canvas_fill_ellipse(c, lnv_rect(84.0f, 5.0f, 18.0f, 14.0f), &fill_p);
        lnv_canvas_stroke_ellipse(c, lnv_rect(84.0f, 5.0f, 18.0f, 14.0f), &st, &st_p);

        {
            LnvMat3 m = lnv_mat3_mul(lnv_mat3_translate(105.0f, 25.0f), lnv_mat3_rotate(0.55f));
            lnv_canvas_push_transform(c, &m);
            lnv_canvas_fill_ellipse(c, lnv_rect(-12.0f, -6.0f, 24.0f, 12.0f), &rot_p);
            lnv_canvas_pop(c);
        }
    }

    /* Cell (3,0): stroke_arc with BUTT, ROUND, SQUARE caps + full ring */
    {
        LnvPaint p1 = lnv_paint_solid(lnv_color8(216, 56, 82, 255));
        LnvPaint p2 = lnv_paint_solid(lnv_color8(36, 134, 218, 255));
        LnvPaint p3 = lnv_paint_solid(lnv_color8(44, 162, 88, 255));
        LnvPaint p4 = lnv_paint_solid(lnv_color8(84, 92, 110, 255));
        LnvStroke sb = {3.0f, LNV_STROKE_CENTER, LNV_STROKE_CAP_BUTT, LNV_STROKE_JOIN_ROUND, 4.0f};
        LnvStroke sr = {3.0f, LNV_STROKE_CENTER, LNV_STROKE_CAP_ROUND, LNV_STROKE_JOIN_ROUND, 4.0f};
        LnvStroke ss = {3.0f, LNV_STROKE_CENTER, LNV_STROKE_CAP_SQUARE, LNV_STROKE_JOIN_ROUND, 4.0f};
        LnvStroke sf = {2.0f, LNV_STROKE_CENTER, LNV_STROKE_CAP_BUTT, LNV_STROKE_JOIN_ROUND, 4.0f};

        lnv_canvas_stroke_arc(c, lnv_vec2(140.0f, 20.0f), 14.0f, -R2D_G_PI * 0.75f, R2D_G_PI * 0.55f, &sb, &p1);
        lnv_canvas_stroke_arc(c, lnv_vec2(140.0f, 20.0f), 14.0f, -R2D_G_PI * 0.05f, R2D_G_PI * 0.55f, &sr, &p2);
        lnv_canvas_stroke_arc(c, lnv_vec2(140.0f, 20.0f), 14.0f, R2D_G_PI * 0.65f, R2D_G_PI * 0.45f, &ss, &p3);
        lnv_canvas_stroke_arc(c, lnv_vec2(140.0f, 20.0f), 6.0f, 0.0f, R2D_G_PI * 2.0f, &sf, &p4);
    }

    /* ---- Row 1: Lines, Polylines, Box Shadows ---- */

    /* Cell (0,1): 1 DIP snapped axis-aligned lines + diagonal AA lines with 3 cap styles */
    {
        LnvPaint dark = lnv_paint_solid(lnv_color8(28, 34, 48, 255));
        LnvPaint blue = lnv_paint_solid(lnv_color8(36, 112, 214, 255));
        LnvPaint red = lnv_paint_solid(lnv_color8(208, 64, 64, 255));
        LnvStroke s1 = {1.0f, LNV_STROKE_CENTER, LNV_STROKE_CAP_BUTT, LNV_STROKE_JOIN_ROUND, 4.0f};
        LnvStroke sr = {3.0f, LNV_STROKE_CENTER, LNV_STROKE_CAP_ROUND, LNV_STROKE_JOIN_ROUND, 4.0f};
        LnvStroke ss = {3.0f, LNV_STROKE_CENTER, LNV_STROKE_CAP_SQUARE, LNV_STROKE_JOIN_ROUND, 4.0f};
        LnvStroke sb = {3.0f, LNV_STROKE_CENTER, LNV_STROKE_CAP_BUTT, LNV_STROKE_JOIN_ROUND, 4.0f};

        lnv_canvas_stroke_line(c, lnv_vec2(4.0f, 46.0f), lnv_vec2(36.0f, 46.0f), &s1, &dark);
        lnv_canvas_stroke_line(c, lnv_vec2(6.0f, 50.0f), lnv_vec2(6.0f, 76.0f), &s1, &dark);
        lnv_canvas_stroke_line(c, lnv_vec2(12.0f, 52.0f), lnv_vec2(34.0f, 60.0f), &sb, &blue);
        lnv_canvas_stroke_line(c, lnv_vec2(12.0f, 60.0f), lnv_vec2(34.0f, 68.0f), &sr, &red);
        lnv_canvas_stroke_line(c, lnv_vec2(12.0f, 68.0f), lnv_vec2(34.0f, 75.0f), &ss, &dark);
    }

    /* Cell (1,1): multi-segment polyline with 3-stop linear gradient stroke */
    {
        LnvVec2 pts[5] = {
            {44.0f, 72.0f}, {52.0f, 48.0f}, {60.0f, 70.0f}, {68.0f, 50.0f}, {76.0f, 72.0f}
        };
        LnvGradientStop stops[3] = {
            {0.0f, lnv_color8(230, 64, 96, 255)},
            {0.5f, lnv_color8(64, 148, 232, 255)},
            {1.0f, lnv_color8(44, 184, 112, 255)}
        };
        LnvPaint gp;
        LnvStroke st = {3.0f, LNV_STROKE_CENTER, LNV_STROKE_CAP_ROUND, LNV_STROKE_JOIN_ROUND, 4.0f};
        memset(&gp, 0, sizeof(gp));
        gp.kind = LNV_PAINT_LINEAR_GRADIENT;
        gp.p0 = lnv_vec2(44.0f, 48.0f);
        gp.p1 = lnv_vec2(76.0f, 72.0f);
        gp.stops = stops;
        gp.stop_count = 3u;
        lnv_canvas_stroke_polyline(c, pts, 5u, &st, &gp);
    }

    /* Cell (2,1): soft Gaussian box shadow under white rounded card */
    {
        LnvRect card = lnv_rect(88.0f, 48.0f, 24.0f, 22.0f);
        LnvCornerRadii rad = lnv_corner_radii(5.0f);
        LnvBoxShadow sh = {{2.0f, 3.0f}, 5.0f, 1.0f, lnv_color8(20, 32, 64, 160)};
        LnvPaint white = lnv_paint_solid(lnv_color8(255, 255, 255, 255));
        lnv_canvas_draw_box_shadow(c, card, rad, &sh);
        lnv_canvas_fill_rounded_rect(c, card, rad, &white);
    }

    /* Cell (3,1): sharp spread shadow (blur=0) + colored soft glow */
    {
        LnvRect box = lnv_rect(128.0f, 48.0f, 24.0f, 22.0f);
        LnvCornerRadii rad = lnv_corner_radii(4.0f);
        LnvBoxShadow sh_sharp = {{0.0f, 0.0f}, 0.0f, 3.0f, lnv_color8(232, 110, 44, 210)};
        LnvBoxShadow sh_soft = {{0.0f, 2.0f}, 4.0f, 0.0f, lnv_color8(40, 80, 180, 140)};
        LnvPaint card = lnv_paint_solid(lnv_color8(248, 250, 255, 255));
        lnv_canvas_draw_box_shadow(c, box, rad, &sh_soft);
        lnv_canvas_draw_box_shadow(c, box, rad, &sh_sharp);
        lnv_canvas_fill_rounded_rect(c, box, rad, &card);
    }

    /* ---- Row 2: Gradients & Blend Modes ---- */

    /* Cell (0,2): Linear gradients (PAD top, REPEAT bottom) */
    {
        LnvGradientStop s1[3] = {
            {0.0f, lnv_color8(240, 72, 72, 255)},
            {0.5f, lnv_color8(248, 212, 54, 255)},
            {1.0f, lnv_color8(48, 168, 232, 255)}
        };
        LnvPaint gp;
        memset(&gp, 0, sizeof(gp));
        gp.kind = LNV_PAINT_LINEAR_GRADIENT;
        gp.spread = LNV_GRADIENT_PAD;
        gp.p0 = lnv_vec2(4.0f, 84.0f);
        gp.p1 = lnv_vec2(36.0f, 96.0f);
        gp.stops = s1;
        gp.stop_count = 3u;
        lnv_canvas_fill_rounded_rect(c, lnv_rect(4.0f, 84.0f, 32.0f, 14.0f), lnv_corner_radii(3.0f), &gp);

        gp.spread = LNV_GRADIENT_REPEAT;
        gp.p0 = lnv_vec2(4.0f, 102.0f);
        gp.p1 = lnv_vec2(13.3f, 102.0f);
        lnv_canvas_fill_rounded_rect(c, lnv_rect(4.0f, 102.0f, 32.0f, 14.0f), lnv_corner_radii(3.0f), &gp);
    }

    /* Cell (1,2): Radial gradient (REFLECT) on ellipse */
    {
        LnvGradientStop stops[2] = {
            {0.0f, lnv_color8(255, 240, 96, 255)},
            {1.0f, lnv_color8(56, 72, 210, 255)}
        };
        LnvPaint gp;
        memset(&gp, 0, sizeof(gp));
        gp.kind = LNV_PAINT_RADIAL_GRADIENT;
        gp.spread = LNV_GRADIENT_REFLECT;
        gp.p0 = lnv_vec2(60.0f, 100.0f);
        gp.radius = 6.0f;
        gp.stops = stops;
        gp.stop_count = 2u;
        lnv_canvas_fill_ellipse(c, lnv_rect(44.0f, 84.0f, 32.0f, 32.0f), &gp);
    }

    /* Cell (2,2): Conic gradient color wheel */
    {
        LnvGradientStop stops[4] = {
            {0.0f,  lnv_color8(240, 56, 72, 255)},
            {0.33f, lnv_color8(56, 200, 96, 255)},
            {0.66f, lnv_color8(56, 112, 240, 255)},
            {1.0f,  lnv_color8(240, 56, 72, 255)}
        };
        LnvPaint gp;
        memset(&gp, 0, sizeof(gp));
        gp.kind = LNV_PAINT_CONIC_GRADIENT;
        gp.p0 = lnv_vec2(100.0f, 100.0f);
        gp.angle = 0.0f;
        gp.stops = stops;
        gp.stop_count = 4u;
        lnv_canvas_fill_ellipse(c, lnv_rect(84.0f, 84.0f, 32.0f, 32.0f), &gp);
    }

    /* Cell (3,2): Blend modes (ADD, SCREEN, MULTIPLY) + opacity stack */
    {
        LnvPaint bg = lnv_paint_solid(lnv_color8(120, 128, 148, 255));
        LnvPaint r = lnv_paint_solid(lnv_color8(210, 60, 60, 255));
        LnvPaint g = lnv_paint_solid(lnv_color8(60, 196, 88, 255));
        LnvPaint b = lnv_paint_solid(lnv_color8(60, 100, 220, 255));

        lnv_canvas_fill_rounded_rect(c, lnv_rect(123.0f, 83.0f, 34.0f, 34.0f), lnv_corner_radii(4.0f), &bg);
        lnv_canvas_push_opacity(c, 0.75f);
        lnv_canvas_fill_ellipse(c, lnv_rect(126.0f, 86.0f, 16.0f, 16.0f), &r);
        lnv_canvas_push_blend(c, LNV_CANVAS_BLEND_ADD);
        lnv_canvas_fill_ellipse(c, lnv_rect(136.0f, 86.0f, 16.0f, 16.0f), &g);
        lnv_canvas_pop(c);
        lnv_canvas_push_blend(c, LNV_CANVAS_BLEND_MULTIPLY);
        lnv_canvas_fill_ellipse(c, lnv_rect(126.0f, 98.0f, 16.0f, 16.0f), &b);
        lnv_canvas_pop(c);
        lnv_canvas_push_blend(c, LNV_CANVAS_BLEND_SCREEN);
        lnv_canvas_fill_ellipse(c, lnv_rect(136.0f, 98.0f, 16.0f, 16.0f), &r);
        lnv_canvas_pop(c);
        lnv_canvas_pop(c);
    }

    /* ---- Row 3: Clips, Atlas RGBA8 & A8 Images, Nine-Patch, Offscreen draw_texture ---- */

    /* Cell (0,3): Scissor clip + 1-level analytical rounded-rect SDF clip */
    {
        LnvPaint p1 = lnv_paint_solid(lnv_color8(44, 96, 212, 255));
        LnvPaint p2 = lnv_paint_solid(lnv_color8(244, 184, 48, 255));
        LnvPaint rim = lnv_paint_solid(lnv_color8(28, 42, 74, 255));
        LnvStroke st = {1.0f, LNV_STROKE_CENTER, LNV_STROKE_CAP_BUTT, LNV_STROKE_JOIN_ROUND, 4.0f};
        LnvRect clip_r = lnv_rect(5.0f, 125.0f, 30.0f, 30.0f);

        lnv_canvas_push_clip_rect(c, lnv_rect(3.0f, 123.0f, 34.0f, 34.0f));
        lnv_canvas_push_clip_rounded_rect(c, clip_r, lnv_corner_radii(10.0f));
        lnv_canvas_fill_rect(c, lnv_rect(0.0f, 120.0f, 40.0f, 40.0f), &p1);
        {
            LnvMat3 m = lnv_mat3_mul(lnv_mat3_translate(20.0f, 140.0f), lnv_mat3_rotate(0.6f));
            lnv_canvas_push_transform(c, &m);
            lnv_canvas_fill_rect(c, lnv_rect(-22.0f, -6.0f, 44.0f, 12.0f), &p2);
            lnv_canvas_pop(c);
        }
        lnv_canvas_pop(c);
        lnv_canvas_pop(c);
        lnv_canvas_stroke_rounded_rect(c, clip_r, lnv_corner_radii(10.0f), &st, &rim);
    }

    /* Cell (1,3): Atlas RGBA8 image (bilinear) + Atlas A8 tinted mask */
    {
        lnv_canvas_draw_image(c, img_rgba, NULL, lnv_rect(44.0f, 124.0f, 22.0f, 22.0f),
                              lnv_color8(255, 255, 255, 255), LNV_CANVAS_SAMPLING_LINEAR);
        lnv_canvas_draw_image(c, img_a8, NULL, lnv_rect(56.0f, 136.0f, 20.0f, 20.0f),
                              lnv_color8(236, 76, 86, 255), LNV_CANVAS_SAMPLING_LINEAR);
    }

    /* Cell (2,3): Nine-patch stretched with fixed 4 DIP corners */
    {
        LnvInsets src_ins = {3.0f, 3.0f, 3.0f, 3.0f};
        LnvInsets dst_ins = {4.0f, 4.0f, 4.0f, 4.0f};
        lnv_canvas_draw_nine_patch(c, img_nine, src_ins, lnv_rect(84.0f, 124.0f, 32.0f, 32.0f),
                                   dst_ins, lnv_color8(255, 255, 255, 255));
    }

    /* Cell (3,3): Offscreen texture via lnv_canvas_draw_texture (rotated + tinted) */
    {
        LnvMat3 m = lnv_mat3_mul(lnv_mat3_translate(140.0f, 140.0f), lnv_mat3_rotate(-0.25f));
        lnv_canvas_push_transform(c, &m);
        lnv_canvas_draw_texture(c, off_tex, NULL, lnv_rect(-12.0f, -12.0f, 24.0f, 24.0f),
                                lnv_color8(255, 255, 255, 255), LNV_CANVAS_SAMPLING_LINEAR);
        lnv_canvas_pop(c);
    }
}

static void r2d_g_run_dpi(LnvGpuBackend backend, const char *scene_name, float scale, uint32_t phys_sz)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();
    LnvGpuTextureDesc td;
    LnvGpuBufferDesc bd;
    LnvRender2DImageDesc idesc;
    LnvRender2DTarget t;
    LnvRender2DStats stats;
    R2dGLog log;
    LnvLogSink sink;
    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    LnvRender2D *r2d = NULL;
    LnvGpuTexture rt = {0}, off_tex = {0};
    LnvGpuBuffer rb = {0};
    LnvRender2DImage img_rgba = {0}, img_a8 = {0}, img_nine = {0};
    LnvCanvas *c = NULL;
    uint32_t pitch = ((phys_sz * 4u) + 255u) & ~255u;
    unsigned char *raw = NULL;
    unsigned char *packed = NULL;
    unsigned char rgba8[8u * 8u * 4u];
    unsigned char a8[8u * 8u];
    unsigned char nine9[9u * 9u * 4u];
    uint32_t x, y;
    LnvResult r;
    char msg[512];

    memset(&log, 0, sizeof(log));
    memset(&sink, 0, sizeof(sink));
    sink.write = r2d_g_log_write;
    sink.user = &log;
    sink.min_level = LNV_LOG_WARN;
    cd.log = &sink;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);

    dd.backend = backend;
    dd.flags = r2d_g_device_flags(backend);
    r = lnv_gpu_device_create(ctx, &dd, &dev);
    if (r != LNV_OK) {
        if (backend == LNV_GPU_BACKEND_VULKAN && r2d_g_env_on("LNV_TEST_VK_OPTIONAL")) {
            printf("  SKIP golden.vulkan.%s (LNV_TEST_VK_OPTIONAL=1): %s\n", scene_name, lnv_context_last_error(ctx));
            lnv_context_destroy(ctx);
            return;
        }
        lnv_test_failf(__FILE__, __LINE__, "lnv_gpu_device_create(%s) failed: %s (%s)",
                       r2d_g_backend_name(backend), lnv_result_name(r), lnv_context_last_error(ctx));
        lnv_context_destroy(ctx);
        return;
    }

    LNV_REQUIRE(lnv_render2d_create(dev, NULL, &r2d) == LNV_OK);

    /* Build procedural atlas assets (RGBA8 checker with straight-alpha center, A8 diamond, 9x9 nine-patch). */
    for (y = 0u; y < 8u; ++y) {
        for (x = 0u; x < 8u; ++x) {
            unsigned char *p = &rgba8[(y * 8u + x) * 4u];
            int chk = ((x >> 1) + (y >> 1)) & 1;
            int inner = (x >= 2u && x < 6u && y >= 2u && y < 6u);
            p[0] = chk ? 240u : 48u;
            p[1] = chk ? 120u : 196u;
            p[2] = chk ? 40u : 228u;
            p[3] = inner ? 160u : 255u;
            {
                int dx = (int)x * 2 - 7;
                int dy = (int)y * 2 - 7;
                int man = (dx < 0 ? -dx : dx) + (dy < 0 ? -dy : dy);
                a8[y * 8u + x] = (man <= 6) ? 255u : (man <= 8 ? 128u : 0u);
            }
        }
    }
    for (y = 0u; y < 9u; ++y) {
        for (x = 0u; x < 9u; ++x) {
            int cx = (x < 3u || x >= 6u);
            int cy = (y < 3u || y >= 6u);
            unsigned char *p = &nine9[(y * 9u + x) * 4u];
            if (cx && cy) {
                p[0] = 44u; p[1] = 86u; p[2] = 186u; p[3] = 255u;
            } else if (cx || cy) {
                p[0] = 96u; p[1] = 152u; p[2] = 236u; p[3] = 255u;
            } else {
                p[0] = 232u; p[1] = 242u; p[2] = 255u; p[3] = 255u;
            }
        }
    }

    memset(&idesc, 0, sizeof(idesc));
    idesc.size = (uint32_t)sizeof(idesc);
    idesc.width = 8u;
    idesc.height = 8u;
    idesc.format = LNV_RENDER2D_IMAGE_RGBA8;
    idesc.pixels = rgba8;
    idesc.debug_name = "golden.r2d.rgba8";
    LNV_REQUIRE(lnv_render2d_image_create(r2d, &idesc, &img_rgba) == LNV_OK);

    idesc.format = LNV_RENDER2D_IMAGE_A8;
    idesc.pixels = a8;
    idesc.debug_name = "golden.r2d.a8";
    LNV_REQUIRE(lnv_render2d_image_create(r2d, &idesc, &img_a8) == LNV_OK);

    idesc.width = 9u;
    idesc.height = 9u;
    idesc.format = LNV_RENDER2D_IMAGE_RGBA8;
    idesc.pixels = nine9;
    idesc.debug_name = "golden.r2d.nine9";
    LNV_REQUIRE(lnv_render2d_image_create(r2d, &idesc, &img_nine) == LNV_OK);

    /* Main render target & offscreen render-to-texture source */
    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.width = phys_sz;
    td.height = phys_sz;
    td.mip_levels = 1u;
    td.sample_count = 1u;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    td.debug_name = "golden.r2d.rt";
    LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &rt) == LNV_OK);

    td.width = 32u;
    td.height = 32u;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_SAMPLED;
    td.debug_name = "golden.r2d.offscreen";
    LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &off_tex) == LNV_OK);

    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = (uint64_t)pitch * (uint64_t)phys_sz;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    bd.debug_name = "golden.r2d.rb";
    LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, NULL, &rb) == LNV_OK);

    /* Frame: render offscreen icon first, then render the full 16-cell showcase at `scale`, then read back. */
    LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);

    memset(&t, 0, sizeof(t));
    t.size = (uint32_t)sizeof(t);
    t.texture = off_tex;
    t.load = LNV_GPU_LOAD_CLEAR;
    t.clear_color = lnv_color8(40, 52, 84, 255);
    t.content_scale = 1.0f;
    LNV_REQUIRE(lnv_render2d_begin(r2d, &t, &c) == LNV_OK);
    {
        LnvPaint gold = lnv_paint_solid(lnv_color8(248, 198, 56, 255));
        LnvPaint teal = lnv_paint_solid(lnv_color8(52, 206, 184, 255));
        lnv_canvas_fill_rounded_rect(c, lnv_rect(3.0f, 3.0f, 26.0f, 26.0f), lnv_corner_radii(6.0f), &teal);
        lnv_canvas_fill_ellipse(c, lnv_rect(8.0f, 8.0f, 16.0f, 16.0f), &gold);
    }
    LNV_REQUIRE(lnv_render2d_end(r2d, c, NULL) == LNV_OK);

    t.texture = rt;
    t.load = LNV_GPU_LOAD_CLEAR;
    t.clear_color = lnv_color8(242, 244, 248, 255);
    t.content_scale = scale;
    LNV_REQUIRE(lnv_render2d_begin(r2d, &t, &c) == LNV_OK);
    r2d_g_draw_showcase(c, img_rgba, img_a8, img_nine, off_tex);
    LNV_REQUIRE(lnv_render2d_end(r2d, c, NULL) == LNV_OK);

    lnv_render2d_stats(r2d, &stats);
    LNV_CHECK(stats.batches > 0u && stats.batches <= 12u);
    LNV_CHECK(stats.instances >= 30u);

    {
        LnvGpuCommandBuffer *cmd = NULL;
        LnvGpuTextureRegion reg;
        memset(&reg, 0, sizeof(reg));
        reg.width = phys_sz;
        reg.height = phys_sz;
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
        lnv_gpu_cmd_copy_texture_to_buffer(cmd, rt, &reg, rb, 0u, pitch);
        LNV_REQUIRE(lnv_gpu_submit(dev, cmd) == LNV_OK);
    }
    LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_wait_idle(dev) == LNV_OK);

    raw = (unsigned char *)malloc((size_t)pitch * (size_t)phys_sz);
    packed = (unsigned char *)malloc((size_t)phys_sz * (size_t)phys_sz * 4u);
    LNV_REQUIRE(raw != NULL && packed != NULL);
    LNV_REQUIRE(lnv_gpu_buffer_read(dev, rb, 0u, raw, (uint64_t)pitch * (uint64_t)phys_sz) == LNV_OK);
    for (y = 0u; y < phys_sz; ++y) {
        memcpy(packed + (size_t)y * (size_t)phys_sz * 4u, raw + (size_t)y * (size_t)pitch, (size_t)phys_sz * 4u);
    }

    if (!golden_check(r2d_g_backend_name(backend), scene_name, packed, phys_sz, phys_sz, msg, sizeof(msg))) {
        lnv_test_failf(__FILE__, __LINE__, "%s", msg);
    }

    free(packed);
    free(raw);
    lnv_render2d_image_destroy(r2d, img_rgba);
    lnv_render2d_image_destroy(r2d, img_a8);
    lnv_render2d_image_destroy(r2d, img_nine);
    lnv_gpu_buffer_destroy(dev, rb);
    lnv_gpu_texture_destroy(dev, off_tex);
    lnv_gpu_texture_destroy(dev, rt);
    lnv_render2d_destroy(r2d);
    lnv_gpu_device_destroy(dev);
    if (log.warnings != 0) {
        lnv_test_failf(__FILE__, __LINE__, "expected 0 warnings on %s.%s, got %d (last: %s)",
                       r2d_g_backend_name(backend), scene_name, log.warnings, log.last);
    }
    lnv_context_destroy(ctx);
}

#define DEFINE_R2D_GOLDEN_SUITE(name, backend_enum)                                                    \
    static void r2dg_##name##_100(void) { r2d_g_run_dpi(backend_enum, "r2d_all_100", 1.00f, 160u); }   \
    static void r2dg_##name##_125(void) { r2d_g_run_dpi(backend_enum, "r2d_all_125", 1.25f, 200u); }   \
    static void r2dg_##name##_150(void) { r2d_g_run_dpi(backend_enum, "r2d_all_150", 1.50f, 240u); }   \
    static void r2dg_##name##_200(void) { r2d_g_run_dpi(backend_enum, "r2d_all_200", 2.00f, 320u); }   \
    LNV_TEST_SUITE(golden_render2d_##name) = {                                                         \
        {"golden." #name ".r2d_all_100", r2dg_##name##_100},                                           \
        {"golden." #name ".r2d_all_125", r2dg_##name##_125},                                           \
        {"golden." #name ".r2d_all_150", r2dg_##name##_150},                                           \
        {"golden." #name ".r2d_all_200", r2dg_##name##_200},                                           \
    };                                                                                                 \
    LNV_TEST_SUITE_COUNT(golden_render2d_##name);

#if defined(LNV_GOLDEN_D3D11)
DEFINE_R2D_GOLDEN_SUITE(d3d11, LNV_GPU_BACKEND_D3D11)
#endif
#if defined(LNV_GOLDEN_VULKAN)
DEFINE_R2D_GOLDEN_SUITE(vulkan, LNV_GPU_BACKEND_VULKAN)
#endif
#if defined(LNV_GOLDEN_METAL)
DEFINE_R2D_GOLDEN_SUITE(metal, LNV_GPU_BACKEND_METAL)
#endif
