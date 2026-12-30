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
#include "golden_wide.h"
#if defined(LNV_HAS_TEXT)
#  include "lunivect/text.h"
#  include "lunivect/render2d_text.h"
#  include "test_synth_font.h"
#  if defined(LNV_HAS_IMAGE)
#    include "test_color_fonts.h"
#  endif
#endif
#include "../render2d/shaders/generated/r2d_test_custom.h"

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

static bool r2d_g_optional_skip(LnvGpuBackend backend, LnvResult r, LnvContext *ctx, const char *scene_name)
{
    if (backend == LNV_GPU_BACKEND_VULKAN && r2d_g_env_on("LNV_TEST_VK_OPTIONAL")) {
        printf("  SKIP golden.vulkan.%s (LNV_TEST_VK_OPTIONAL=1): %s\n", scene_name, lnv_context_last_error(ctx));
        return true;
    }
    if (backend == LNV_GPU_BACKEND_GLES3 && r == LNV_ERR_UNSUPPORTED && !r2d_g_env_on("LNV_TEST_GLES3_REQUIRED")) {
        printf("  SKIP golden.gles3.%s (GL 3.3 unavailable; set LNV_TEST_GLES3_REQUIRED=1 to fail): %s\n",
               scene_name, lnv_context_last_error(ctx));
        return true;
    }
    return false;
}

static uint32_t r2d_g_device_flags(LnvGpuBackend backend)
{
    uint32_t flags = LNV_GPU_DEVICE_DEBUG;
    if (backend == LNV_GPU_BACKEND_D3D11 || backend == LNV_GPU_BACKEND_D3D12) {
        if (!r2d_g_env_on("LNV_GOLDEN_HARDWARE")) flags |= LNV_GPU_DEVICE_SOFTWARE;
    } else if (backend == LNV_GPU_BACKEND_VULKAN) {
        if (!r2d_g_env_on("LNV_GOLDEN_HARDWARE")) flags |= LNV_GPU_DEVICE_SOFTWARE;
        if (!r2d_g_env_on("LNV_TEST_VK_VALIDATION")) flags &= ~LNV_GPU_DEVICE_DEBUG;
    } else if (backend == LNV_GPU_BACKEND_METAL) {
        /* Metal has no software device (RFC-0006). */
    } else if (backend == LNV_GPU_BACKEND_GLES3) {
        if (!r2d_g_env_on("LNV_GOLDEN_HARDWARE")) flags |= LNV_GPU_DEVICE_SOFTWARE;
    }
    return flags;
}

static const char *r2d_g_backend_name(LnvGpuBackend backend)
{
    switch (backend) {
    case LNV_GPU_BACKEND_D3D11:  return "d3d11";
    case LNV_GPU_BACKEND_D3D12:  return "d3d12";
    case LNV_GPU_BACKEND_VULKAN: return "vulkan";
    case LNV_GPU_BACKEND_METAL:  return "metal";
    case LNV_GPU_BACKEND_GLES3:  return "gles3";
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
    LnvRender2DStats stats = lnv_render2d_stats_init();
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
    sink = lnv_log_sink_init();
    sink.write = r2d_g_log_write;
    sink.user = &log;
    sink.min_level = LNV_LOG_WARN;
    cd.log = &sink;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);

    dd.backend = backend;
    dd.flags = r2d_g_device_flags(backend);
    r = lnv_gpu_device_create(ctx, &dd, &dev);
    if (r != LNV_OK) {
        if (r2d_g_optional_skip(backend, r, ctx, scene_name)) {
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

/* ---- T2-R2D-02 Golden Showcase: nested clips, layers, paths, R8 clip masks, custom shaders --- */

typedef struct R2dGCustomUbuf {
    float tint[4];
    float params[4];
} R2dGCustomUbuf;

static void r2d_g_draw_v2_showcase(LnvCanvas *c, LnvRender2DShader custom_sh, LnvGpuTexture off_tex)
{
    /* Subtle 4x4 grid divider */
    {
        LnvPaint grid = lnv_paint_solid(lnv_color8(210, 216, 226, 255));
        LnvStroke st = {1.0f, LNV_STROKE_CENTER, LNV_STROKE_CAP_BUTT, LNV_STROKE_JOIN_ROUND, 4.0f};
        float p;
        for (p = 40.0f; p < 160.0f; p += 40.0f) {
            lnv_canvas_stroke_line(c, lnv_vec2(p, 0.0f), lnv_vec2(p, 160.0f), &st, &grid);
            lnv_canvas_stroke_line(c, lnv_vec2(0.0f, p), lnv_vec2(160.0f, p), &st, &grid);
        }
    }

    /* Row 0: Clips (nested rounded/rotated SDF, single R8 path clip, nested R8 x R8, R8 x SDF) */
    {
        LnvPaint gold = lnv_paint_solid(lnv_color8(242, 184, 48, 255));
        LnvPaint teal = lnv_paint_solid(lnv_color8(38, 178, 154, 255));
        LnvPaint coral = lnv_paint_solid(lnv_color8(232, 84, 72, 255));
        LnvPaint indigo = lnv_paint_solid(lnv_color8(64, 86, 212, 255));
        LnvPaint slate = lnv_paint_solid(lnv_color8(52, 64, 84, 255));

        /* Cell (0,0): 3-level nested rounded + rotated clip */
        lnv_canvas_fill_rect(c, lnv_rect(4, 4, 32, 32), &slate);
        lnv_canvas_push_clip_rounded_rect(c, lnv_rect(4, 4, 28, 28), lnv_corner_radii(9.0f));
        lnv_canvas_push_clip_rounded_rect(c, lnv_rect(10, 10, 26, 26), lnv_corner_radii(9.0f));
        {
            LnvMat3 rot = lnv_mat3_mul(lnv_mat3_translate(20.0f, 20.0f), lnv_mat3_rotate(0.55f));
            lnv_canvas_push_transform(c, &rot);
            lnv_canvas_push_clip_rect(c, lnv_rect(-10.0f, -10.0f, 20.0f, 20.0f));
            lnv_canvas_fill_rect(c, lnv_rect(-20.0f, -20.0f, 40.0f, 40.0f), &gold);
            lnv_canvas_pop(c);
            lnv_canvas_pop(c);
        }
        lnv_canvas_pop(c);
        lnv_canvas_pop(c);

        /* Cell (1,0): R8 path clip (star path) over linear gradient */
        {
            LnvPathVerb sv[11] = {
                LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO,
                LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO,
                LNV_PATH_CLOSE
            };
            LnvVec2 sp[10] = {
                {60, 4}, {64.5f, 14.5f}, {76, 15.5f}, {67, 23}, {70, 34},
                {60, 28}, {50, 34}, {53, 23}, {44, 15.5f}, {55.5f, 14.5f}
            };
            LnvPathData star = {sv, 11u, sp, 10u};
            LnvGradientStop stops[2] = {{0.0f, lnv_color8(240, 72, 92, 255)}, {1.0f, lnv_color8(52, 132, 240, 255)}};
            LnvPaint gp;
            memset(&gp, 0, sizeof(gp));
            gp.kind = LNV_PAINT_LINEAR_GRADIENT;
            gp.p0 = lnv_vec2(44, 4); gp.p1 = lnv_vec2(76, 36);
            gp.stops = stops; gp.stop_count = 2u;
            lnv_canvas_push_clip_path(c, &star, LNV_FILL_NONZERO);
            lnv_canvas_fill_rect(c, lnv_rect(42, 2, 36, 36), &gp);
            lnv_canvas_pop(c);
        }

        /* Cell (2,0): Nested R8 x R8 diamond clip intersection */
        {
            LnvPathVerb dv[5] = {LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE};
            LnvVec2 d1[4] = {{96, 4}, {112, 20}, {96, 36}, {80, 20}};
            LnvVec2 d2[4] = {{104, 4}, {120, 20}, {104, 36}, {88, 20}};
            LnvPathData p1 = {dv, 5u, d1, 4u};
            LnvPathData p2 = {dv, 5u, d2, 4u};
            lnv_canvas_fill_path(c, &p1, LNV_FILL_NONZERO, &slate);
            lnv_canvas_push_clip_path(c, &p1, LNV_FILL_NONZERO);
            lnv_canvas_push_clip_path(c, &p2, LNV_FILL_NONZERO);
            lnv_canvas_fill_rect(c, lnv_rect(80, 4, 40, 32), &teal);
            lnv_canvas_pop(c);
            lnv_canvas_pop(c);
        }

        /* Cell (3,0): R8 path clip combined with analytical rounded rect clip + MULTIPLY blend */
        {
            LnvPathVerb dv[5] = {LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE};
            LnvVec2 d[4] = {{140, 4}, {156, 20}, {140, 36}, {124, 20}};
            LnvPathData pd = {dv, 5u, d, 4u};
            lnv_canvas_push_clip_path(c, &pd, LNV_FILL_NONZERO);
            lnv_canvas_push_clip_rounded_rect(c, lnv_rect(126, 8, 28, 24), lnv_corner_radii(7.0f));
            lnv_canvas_fill_rect(c, lnv_rect(124, 4, 32, 32), &coral);
            lnv_canvas_push_blend(c, LNV_CANVAS_BLEND_MULTIPLY);
            lnv_canvas_fill_rect(c, lnv_rect(138, 4, 20, 32), &indigo);
            lnv_canvas_pop(c);
            lnv_canvas_pop(c);
            lnv_canvas_pop(c);
        }
    }

    /* Row 1: Layers (group opacity vs push_opacity, ADD/MULTIPLY, nested layers, offscreen draw_texture) */
    {
        LnvPaint red = lnv_paint_solid(lnv_color8(230, 52, 52, 255));
        LnvPaint blue = lnv_paint_solid(lnv_color8(44, 108, 232, 255));
        LnvPaint green = lnv_paint_solid(lnv_color8(44, 192, 92, 255));
        LnvPaint dark = lnv_paint_solid(lnv_color8(36, 44, 62, 255));
        LnvCanvasLayer ly;

        /* Cell (0,1): push_layer(0.5) group opacity -> clean overlap without bleed-through */
        memset(&ly, 0, sizeof(ly));
        ly.size = (uint32_t)sizeof(ly);
        ly.bounds = lnv_rect(4, 44, 32, 32);
        ly.opacity = 0.5f;
        ly.blend = LNV_CANVAS_BLEND_NORMAL;
        lnv_canvas_push_layer(c, &ly);
        lnv_canvas_fill_rounded_rect(c, lnv_rect(5, 45, 22, 22), lnv_corner_radii(4.0f), &red);
        lnv_canvas_fill_rounded_rect(c, lnv_rect(13, 53, 22, 22), lnv_corner_radii(4.0f), &blue);
        lnv_canvas_pop(c);

        /* Cell (1,1): ADD layer over dark card */
        lnv_canvas_fill_rounded_rect(c, lnv_rect(44, 44, 32, 32), lnv_corner_radii(5.0f), &dark);
        ly.bounds = lnv_rect(44, 44, 32, 32);
        ly.opacity = 0.85f;
        ly.blend = LNV_CANVAS_BLEND_ADD;
        lnv_canvas_push_layer(c, &ly);
        lnv_canvas_fill_ellipse(c, lnv_rect(46, 46, 20, 20), &red);
        lnv_canvas_fill_ellipse(c, lnv_rect(54, 54, 20, 20), &green);
        lnv_canvas_pop(c);

        /* Cell (2,1): Nested MULTIPLY layer inside NORMAL layer */
        lnv_canvas_fill_rect(c, lnv_rect(84, 44, 32, 32), &green);
        ly.bounds = lnv_rect(84, 44, 32, 32);
        ly.opacity = 0.75f;
        ly.blend = LNV_CANVAS_BLEND_MULTIPLY;
        lnv_canvas_push_layer(c, &ly);
        {
            LnvCanvasLayer inner = ly;
            inner.opacity = 0.8f;
            inner.blend = LNV_CANVAS_BLEND_NORMAL;
            lnv_canvas_push_layer(c, &inner);
            lnv_canvas_fill_rounded_rect(c, lnv_rect(88, 48, 24, 24), lnv_corner_radii(6.0f), &red);
            lnv_canvas_pop(c);
        }
        lnv_canvas_pop(c);

        /* Cell (3,1): Offscreen texture rendered in earlier pass */
        lnv_canvas_draw_texture(c, off_tex, NULL, lnv_rect(124, 44, 32, 32),
                                lnv_color8(255, 255, 255, 255), LNV_CANVAS_SAMPLING_LINEAR);
    }

    /* Row 2: Paths (hole EVEN_ODD/NONZERO, cubic Bezier blob, stroked caps/joins, polyline MITER/BEVEL) */
    {
        LnvPaint crimson = lnv_paint_solid(lnv_color8(216, 48, 86, 255));
        LnvPaint ocean = lnv_paint_solid(lnv_color8(32, 128, 212, 255));
        LnvPaint forest = lnv_paint_solid(lnv_color8(36, 156, 96, 255));
        LnvPaint ink = lnv_paint_solid(lnv_color8(32, 38, 54, 255));

        /* Cell (0,2): Same-winding donut under EVEN_ODD (hole visible) */
        {
            LnvPathVerb dv[10] = {
                LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE,
                LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE
            };
            LnvVec2 dp[8] = {
                {5, 85}, {35, 85}, {35, 115}, {5, 115},
                {13, 93}, {27, 93}, {27, 107}, {13, 107}
            };
            LnvPathData donut = {dv, 10u, dp, 8u};
            lnv_canvas_fill_path(c, &donut, LNV_FILL_EVEN_ODD, &crimson);
        }

        /* Cell (1,2): Cubic Bezier teardrop with linear gradient */
        {
            LnvPathVerb bv[4] = {LNV_PATH_MOVE_TO, LNV_PATH_CUBIC_TO, LNV_PATH_CUBIC_TO, LNV_PATH_CLOSE};
            LnvVec2 bp[7] = {
                {60, 84},
                {78, 96}, {76, 116}, {60, 116},
                {44, 116}, {42, 96}, {60, 84}
            };
            LnvPathData drop = {bv, 4u, bp, 7u};
            LnvGradientStop stops[2] = {{0.0f, lnv_color8(64, 216, 200, 255)}, {1.0f, lnv_color8(44, 82, 216, 255)}};
            LnvPaint gp;
            memset(&gp, 0, sizeof(gp));
            gp.kind = LNV_PAINT_LINEAR_GRADIENT;
            gp.p0 = lnv_vec2(60, 84); gp.p1 = lnv_vec2(60, 116);
            gp.stops = stops; gp.stop_count = 2u;
            lnv_canvas_fill_path(c, &drop, LNV_FILL_NONZERO, &gp);
        }

        /* Cell (2,2): Stroked open Bezier wave (ROUND cap) + closed triangle (MITER join) */
        {
            LnvPathVerb wv[2] = {LNV_PATH_MOVE_TO, LNV_PATH_CUBIC_TO};
            LnvVec2 wp[4] = {{84, 92}, {94, 82}, {106, 102}, {116, 92}};
            LnvPathData wave = {wv, 2u, wp, 4u};
            LnvPathVerb tv[4] = {LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE};
            LnvVec2 tp[3] = {{100, 99}, {114, 114}, {86, 114}};
            LnvPathData tri = {tv, 4u, tp, 3u};
            LnvStroke sr = {3.0f, LNV_STROKE_CENTER, LNV_STROKE_CAP_ROUND, LNV_STROKE_JOIN_ROUND, 4.0f};
            LnvStroke sm = {2.5f, LNV_STROKE_CENTER, LNV_STROKE_CAP_BUTT, LNV_STROKE_JOIN_MITER, 4.0f};
            lnv_canvas_stroke_path(c, &wave, &sr, &ocean);
            lnv_canvas_stroke_path(c, &tri, &sm, &ink);
        }

        /* Cell (3,2): Polylines with MITER (top) and BEVEL (bottom) joins */
        {
            LnvVec2 p_top[4] = {{124, 98}, {134, 86}, {144, 98}, {154, 86}};
            LnvVec2 p_bot[4] = {{124, 114}, {134, 102}, {144, 114}, {154, 102}};
            LnvStroke sm = {4.0f, LNV_STROKE_CENTER, LNV_STROKE_CAP_SQUARE, LNV_STROKE_JOIN_MITER, 4.0f};
            LnvStroke sb = {4.0f, LNV_STROKE_CENTER, LNV_STROKE_CAP_BUTT, LNV_STROKE_JOIN_BEVEL, 4.0f};
            lnv_canvas_stroke_polyline(c, p_top, 4u, &sm, &crimson);
            lnv_canvas_stroke_polyline(c, p_bot, 4u, &sb, &forest);
        }
    }

    /* Row 3: Custom fragment shaders (procedural, tex0 mix, rounded clip, R8 path clip + layer) */
    {
        R2dGCustomUbuf u;
        LnvGpuTexture zero_tex = {0};

        /* Cell (0,3): Procedural wave + ring custom shader */
        memset(&u, 0, sizeof(u));
        u.tint[0] = 0.92f; u.tint[1] = 0.34f; u.tint[2] = 0.18f; u.tint[3] = 1.0f;
        u.params[0] = 0.0f; u.params[1] = 2.0f; u.params[2] = 1.8f; u.params[3] = 1.0f;
        lnv_canvas_draw_custom(c, lnv_rect(4, 124, 32, 32), custom_sh, &u, zero_tex, zero_tex);

        /* Cell (1,3): Custom shader blending procedural with off_tex (tex0) */
        u.tint[0] = 0.25f; u.tint[1] = 0.65f; u.tint[2] = 0.95f; u.tint[3] = 1.0f;
        u.params[0] = 0.55f; u.params[1] = 1.5f; u.params[2] = 1.4f; u.params[3] = 1.0f;
        lnv_canvas_draw_custom(c, lnv_rect(44, 124, 32, 32), custom_sh, &u, off_tex, zero_tex);

        /* Cell (2,3): Custom shader clipped by analytical rounded rect */
        u.tint[0] = 0.18f; u.tint[1] = 0.82f; u.tint[2] = 0.42f; u.tint[3] = 1.0f;
        u.params[0] = 0.2f; u.params[1] = 3.0f; u.params[2] = 2.0f; u.params[3] = 1.0f;
        lnv_canvas_push_clip_rounded_rect(c, lnv_rect(84, 124, 32, 32), lnv_corner_radii(10.0f));
        lnv_canvas_draw_custom(c, lnv_rect(84, 124, 32, 32), custom_sh, &u, off_tex, zero_tex);
        lnv_canvas_pop(c);

        /* Cell (3,3): Custom shader clipped by R8 path mask inside a group-opacity layer */
        {
            LnvPathVerb hv[7] = {
                LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO,
                LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE
            };
            LnvVec2 hp[6] = {
                {140, 124}, {154, 132}, {154, 148}, {140, 156}, {126, 148}, {126, 132}
            };
            LnvPathData hex = {hv, 7u, hp, 6u};
            LnvCanvasLayer ly;
            memset(&ly, 0, sizeof(ly));
            ly.size = (uint32_t)sizeof(ly);
            ly.bounds = lnv_rect(124, 124, 32, 32);
            ly.opacity = 0.75f;
            ly.blend = LNV_CANVAS_BLEND_NORMAL;
            u.tint[0] = 0.82f; u.tint[1] = 0.22f; u.tint[2] = 0.88f; u.tint[3] = 1.0f;
            u.params[0] = 0.0f; u.params[1] = 2.5f; u.params[2] = 1.6f; u.params[3] = 1.0f;
            lnv_canvas_push_layer(c, &ly);
            lnv_canvas_push_clip_path(c, &hex, LNV_FILL_NONZERO);
            lnv_canvas_draw_custom(c, lnv_rect(124, 124, 32, 32), custom_sh, &u, zero_tex, zero_tex);
            lnv_canvas_pop(c);
            lnv_canvas_pop(c);
        }
    }
}

static void r2d_g_run_v2_dpi(LnvGpuBackend backend, const char *scene_name, float scale, uint32_t phys_sz)
{
    LnvContextDesc cd;
    LnvContext *ctx = NULL;
    LnvLogSink sink;
    R2dGLog log;
    LnvGpuDeviceDesc dd;
    LnvGpuDevice *dev = NULL;
    LnvRender2D *r2d = NULL;
    LnvGpuTextureDesc td;
    LnvGpuTexture rt = {0}, off_tex = {0};
    LnvGpuBufferDesc bd;
    LnvGpuBuffer rb = {0};
    LnvGpuShaderDesc frags[LNV_SHADERC_MAX_FORMATS];
    LnvRender2DShaderDesc shd;
    LnvRender2DShader custom_sh = {0};
    LnvRender2DTarget t;
    LnvCanvas *c = NULL;
    LnvRender2DStats stats = lnv_render2d_stats_init();
    uint32_t pitch = ((phys_sz * 4u) + 255u) & ~255u;
    unsigned char *raw = NULL;
    unsigned char *packed = NULL;
    uint32_t y;
    char msg[512];
    LnvResult res;

    memset(&log, 0, sizeof(log));
    sink = lnv_log_sink_init();
    sink.write = r2d_g_log_write;
    sink.user = &log;
    sink.min_level = LNV_LOG_WARN;

    cd = lnv_context_desc_default();
    cd.log = &sink;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);

    memset(&dd, 0, sizeof(dd));
    dd.size = (uint32_t)sizeof(dd);
    dd.backend = backend;
    dd.flags = r2d_g_device_flags(backend);
    res = lnv_gpu_device_create(ctx, &dd, &dev);
    if (res != LNV_OK) {
        if (r2d_g_optional_skip(backend, res, ctx, scene_name)) {
            lnv_context_destroy(ctx);
            return;
        }
        lnv_test_failf(__FILE__, __LINE__, "lnv_gpu_device_create(%s) failed: %s",
                       r2d_g_backend_name(backend), lnv_context_last_error(ctx));
        lnv_context_destroy(ctx);
        return;
    }

    LNV_REQUIRE(lnv_render2d_create(dev, NULL, &r2d) == LNV_OK);

    lnv_r2d_custom_shader_r2d_test_custom(frags, &shd);
    LNV_REQUIRE(lnv_render2d_shader_create(r2d, &shd, &custom_sh) == LNV_OK);

    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.width = phys_sz;
    td.height = phys_sz;
    td.mip_levels = 1u;
    td.sample_count = 1u;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    td.dimension = LNV_GPU_TEXTURE_DIMENSION_2D;
    td.array_layers = 1u;
    td.debug_name = scene_name;
    LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &rt) == LNV_OK);

    td.width = 32u;
    td.height = 32u;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_SAMPLED;
    td.debug_name = "r2d_v2_golden.offscreen";
    LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &off_tex) == LNV_OK);

    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = (uint64_t)pitch * (uint64_t)phys_sz;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    bd.debug_name = "r2d_v2_golden.readback";
    LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, NULL, &rb) == LNV_OK);

    LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);

    memset(&t, 0, sizeof(t));
    t.size = (uint32_t)sizeof(t);
    t.texture = off_tex;
    t.load = LNV_GPU_LOAD_CLEAR;
    t.clear_color = lnv_color8(28, 42, 74, 255);
    t.content_scale = 1.0f;
    t.time_ns = 1250000000LL;
    LNV_REQUIRE(lnv_render2d_begin(r2d, &t, &c) == LNV_OK);
    {
        LnvPaint gold = lnv_paint_solid(lnv_color8(248, 198, 56, 255));
        LnvPaint teal = lnv_paint_solid(lnv_color8(44, 204, 180, 255));
        lnv_canvas_fill_rounded_rect(c, lnv_rect(3.0f, 3.0f, 26.0f, 26.0f), lnv_corner_radii(6.0f), &teal);
        lnv_canvas_fill_ellipse(c, lnv_rect(8.0f, 8.0f, 16.0f, 16.0f), &gold);
    }
    LNV_REQUIRE(lnv_render2d_end(r2d, c, NULL) == LNV_OK);

    t.texture = rt;
    t.load = LNV_GPU_LOAD_CLEAR;
    t.clear_color = lnv_color8(242, 244, 248, 255);
    t.content_scale = scale;
    t.time_ns = 1250000000LL;
    LNV_REQUIRE(lnv_render2d_begin(r2d, &t, &c) == LNV_OK);
    r2d_g_draw_v2_showcase(c, custom_sh, off_tex);
    LNV_REQUIRE(lnv_render2d_end(r2d, c, NULL) == LNV_OK);

    lnv_render2d_stats(r2d, &stats);
    LNV_CHECK(stats.layers >= 8u);
    LNV_CHECK(stats.path_triangles > 0u);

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
    lnv_render2d_shader_destroy(r2d, custom_sh);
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

#if defined(LNV_HAS_TEXT)
static LnvTextLayout *r2d_g_make_layout(LnvTextEngine *eng, LnvFontCollection *col, const char *text,
                                        float size, LnvColor8 color, LnvTextDecorationLine dec_line,
                                        LnvTextDecorationStyle dec_style, LnvColor8 dec_color)
{
    LnvTextStyle st;
    LnvTextLayoutDesc ld;
    LnvTextLayout *ly = NULL;
    memset(&st, 0, sizeof(st));
    st.font.family = "GoldenMultiScript";
    st.font.weight = 400u;
    st.size = size;
    st.color = color;
    st.decoration = dec_line;
    st.decoration_style = dec_style;
    st.decoration_color = dec_color;
    memset(&ld, 0, sizeof(ld));
    ld.size = (uint32_t)sizeof(ld);
    ld.fonts = col;
    ld.text = text;
    ld.text_len = strlen(text);
    ld.styles = &st;
    ld.style_count = 1u;
    LNV_CHECK_EQ_INT(lnv_text_layout_create(eng, &ld, &ly), LNV_OK);
    return ly;
}

static void r2d_g_run_text_dpi(LnvGpuBackend backend, const char *scene_name, float scale, uint32_t phys_sz)
{
    LnvContextDesc cd;
    LnvContext *ctx = NULL;
    LnvLogSink sink;
    R2dGLog log;
    LnvGpuDeviceDesc dd;
    LnvGpuDevice *dev = NULL;
    LnvRender2D *r2d = NULL;
    LnvTextEngine *eng = NULL;
    LnvFontCollection *col = NULL;
    LnvFontCollectionDesc fcd;
    LnvFontSource fsrc;
    size_t ttf_sz = 0u;
    uint8_t *ttf = NULL;
    LnvGpuTextureDesc td;
    LnvGpuTexture rt = {0};
    LnvGpuBufferDesc bd;
    LnvGpuBuffer rb = {0};
    LnvRender2DTarget t;
    LnvCanvas *c = NULL;
    LnvRender2DStats stats = lnv_render2d_stats_init();
    uint32_t pitch = ((phys_sz * 4u) + 255u) & ~255u;
    unsigned char *raw = NULL;
    unsigned char *packed = NULL;
    uint32_t y;
    char msg[512];
    LnvResult res;

    memset(&log, 0, sizeof(log));
    sink = lnv_log_sink_init();
    sink.write = r2d_g_log_write;
    sink.user = &log;
    sink.min_level = LNV_LOG_WARN;

    cd = lnv_context_desc_default();
    cd.log = &sink;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);

    memset(&dd, 0, sizeof(dd));
    dd.size = (uint32_t)sizeof(dd);
    dd.backend = backend;
    dd.flags = r2d_g_device_flags(backend);
    res = lnv_gpu_device_create(ctx, &dd, &dev);
    if (res != LNV_OK) {
        if (r2d_g_optional_skip(backend, res, ctx, scene_name)) {
            lnv_context_destroy(ctx);
            return;
        }
        lnv_test_failf(__FILE__, __LINE__, "lnv_gpu_device_create(%s) failed: %s",
                       r2d_g_backend_name(backend), lnv_context_last_error(ctx));
        lnv_context_destroy(ctx);
        return;
    }

    LNV_REQUIRE(lnv_render2d_create(dev, NULL, &r2d) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &eng) == LNV_OK);

    ttf = lnv_build_synth_multiscript_ttf("GoldenMultiScript", &ttf_sz);
    LNV_REQUIRE(ttf != NULL && ttf_sz > 0u);
    memset(&fsrc, 0, sizeof(fsrc));
    fsrc.data = ttf;
    fsrc.data_size = ttf_sz;
    memset(&fcd, 0, sizeof(fcd));
    fcd.size = (uint32_t)sizeof(fcd);
    fcd.sources = &fsrc;
    fcd.source_count = 1u;
    fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
    LNV_REQUIRE(lnv_font_collection_create(eng, &fcd, &col) == LNV_OK);

    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.width = phys_sz;
    td.height = phys_sz;
    td.mip_levels = 1u;
    td.sample_count = 1u;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    td.dimension = LNV_GPU_TEXTURE_DIMENSION_2D;
    td.array_layers = 1u;
    td.debug_name = scene_name;
    LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &rt) == LNV_OK);

    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = (uint64_t)pitch * (uint64_t)phys_sz;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    bd.debug_name = "r2d_text_golden.readback";
    LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, NULL, &rb) == LNV_OK);

    {
        LnvColor8 ink = lnv_color8(20, 26, 36, 255);
        LnvColor8 red = lnv_color8(196, 44, 44, 255);
        LnvColor8 blue = lnv_color8(28, 92, 198, 255);
        LnvColor8 teal = lnv_color8(24, 148, 136, 255);
        LnvColor8 light_fg = lnv_color8(242, 244, 248, 255);
        LnvColor8 gold = lnv_color8(244, 196, 68, 255);
        LnvColor8 zero_c = lnv_color8(0, 0, 0, 0);

        /* Multi-script layouts: Latin+diacritic, Greek+Cyrillic, Arabic+Hebrew RTL,
         * Devanagari+Thai+CJK, dark-mode text, rotated text, .notdef, and >96px outline path. */
        LnvTextLayout *ly_lat = r2d_g_make_layout(eng, col, "Cafe\xCC\x81 0123", 13.0f, ink,
                                                  LNV_TEXT_UNDERLINE, LNV_TEXT_DECORATION_SOLID, blue);
        LnvTextLayout *ly_eu  = r2d_g_make_layout(eng, col, "\xCE\x91\xCE\xB2\xCE\x93 \xD0\x94\xD0\xB6\xD0\x97", 13.0f, ink,
                                                  LNV_TEXT_UNDERLINE, LNV_TEXT_DECORATION_THICK, teal);
        LnvTextLayout *ly_rtl = r2d_g_make_layout(eng, col, "\xD8\xA7\xD8\xA8\xD8\xAA \xD7\x90\xD7\x91\xD7\x92", 13.0f, ink,
                                                  LNV_TEXT_UNDERLINE, LNV_TEXT_DECORATION_DOTTED, red);
        LnvTextLayout *ly_as  = r2d_g_make_layout(eng, col, "\xE0\xA4\x85\xE0\xA4\x95 \xE0\xB8\x81\xE0\xB8\x82 \xE7\x9F\xA2\xE9\x87\x8F\xE6\x96\x87\xE6\x9C\xAC",
                                                  13.0f, ink, LNV_TEXT_STRIKETHROUGH, LNV_TEXT_DECORATION_SOLID, zero_c);
        LnvTextLayout *ly_dk  = r2d_g_make_layout(eng, col, "Dark \xE6\x96\x87\xE6\x9C\xAC", 12.0f, light_fg, 0u, 0u, zero_c);
        LnvTextLayout *ly_rot = r2d_g_make_layout(eng, col, "Rot", 12.0f, gold, 0u, 0u, zero_c);
        LnvTextLayout *ly_nd  = r2d_g_make_layout(eng, col, "\xE2\x98\x83", 14.0f, light_fg, 0u, 0u, zero_c);
        LnvTextLayout *ly_big = r2d_g_make_layout(eng, col, "O", 98.0f, lnv_color8(26, 58, 118, 255), 0u, 0u, zero_c);

        LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
        memset(&t, 0, sizeof(t));
        t.size = (uint32_t)sizeof(t);
        t.texture = rt;
        t.load = LNV_GPU_LOAD_CLEAR;
        t.clear_color = lnv_color8(246, 247, 250, 255);
        t.content_scale = scale;
        LNV_REQUIRE(lnv_render2d_begin(r2d, &t, &c) == LNV_OK);

        /* Top light panel: 4 multi-script lines with SOLID, THICK, DOTTED, LINE_THROUGH decorations. */
        lnv_canvas_draw_text_layout(c, ly_lat, lnv_vec2(6.0f, 4.0f));
        lnv_canvas_draw_text_layout(c, ly_eu,  lnv_vec2(6.0f, 22.0f));
        lnv_canvas_draw_text_layout(c, ly_rtl, lnv_vec2(6.0f, 40.0f));
        lnv_canvas_draw_text_layout(c, ly_as,  lnv_vec2(6.0f, 58.0f));

        /* Bottom-left dark panel: light-on-dark contrast, rotated text, and .notdef. */
        {
            LnvPaint dark_bg = lnv_paint_solid(lnv_color8(22, 27, 36, 255));
            LnvPaint big_bg = lnv_paint_solid(lnv_color8(232, 238, 246, 255));
            lnv_canvas_fill_rounded_rect(c, lnv_rect(4.0f, 82.0f, 84.0f, 74.0f), lnv_corner_radii(4.0f), &dark_bg);
            lnv_canvas_draw_text_layout(c, ly_dk, lnv_vec2(10.0f, 88.0f));
            {
                LnvMat3 xf = lnv_mat3_mul(lnv_mat3_translate(12.0f, 122.0f), lnv_mat3_rotate(-0.20f));
                lnv_canvas_push_transform(c, &xf);
                lnv_canvas_draw_text_layout(c, ly_rot, lnv_vec2(0.0f, 0.0f));
                lnv_canvas_pop(c);
            }
            lnv_canvas_draw_text_layout(c, ly_nd, lnv_vec2(60.0f, 120.0f));

            /* Bottom-right panel: >96 physical px large glyph drawn via vector outline path. */
            lnv_canvas_fill_rounded_rect(c, lnv_rect(92.0f, 82.0f, 64.0f, 74.0f), lnv_corner_radii(4.0f), &big_bg);
            lnv_canvas_push_clip_rect(c, lnv_rect(92.0f, 82.0f, 64.0f, 74.0f));
            lnv_canvas_draw_text_layout(c, ly_big, lnv_vec2(96.0f, 78.0f));
            lnv_canvas_pop(c);
        }

        LNV_REQUIRE(lnv_render2d_end(r2d, c, NULL) == LNV_OK);
        lnv_render2d_stats(r2d, &stats);
        LNV_CHECK(stats.glyph_cache_misses > 20u);
        LNV_CHECK_EQ_INT(stats.glyph_paths, 1u);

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

        lnv_text_layout_destroy(ly_big);
        lnv_text_layout_destroy(ly_nd);
        lnv_text_layout_destroy(ly_rot);
        lnv_text_layout_destroy(ly_dk);
        lnv_text_layout_destroy(ly_as);
        lnv_text_layout_destroy(ly_rtl);
        lnv_text_layout_destroy(ly_eu);
        lnv_text_layout_destroy(ly_lat);
    }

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
    lnv_gpu_buffer_destroy(dev, rb);
    lnv_gpu_texture_destroy(dev, rt);
    lnv_font_collection_release(col);
    lnv_text_engine_destroy(eng);
    lnv_render2d_destroy(r2d);
    lnv_gpu_device_destroy(dev);
    if (log.warnings != 0) {
        lnv_test_failf(__FILE__, __LINE__, "expected 0 warnings on %s.%s, got %d (last: %s)",
                       r2d_g_backend_name(backend), scene_name, log.warnings, log.last);
    }
    lnv_context_destroy(ctx);
    free(ttf);
}

#if defined(LNV_HAS_IMAGE)
static LnvTextLayout *r2d_g_make_family_layout(LnvTextEngine *eng, LnvFontCollection *col, const char *family,
                                               const char *text, float size, LnvColor8 color)
{
    LnvTextStyle st;
    LnvTextLayoutDesc ld;
    LnvTextLayout *ly = NULL;
    memset(&st, 0, sizeof(st));
    st.font.family = family;
    st.font.weight = 400u;
    st.size = size;
    st.color = color;
    memset(&ld, 0, sizeof(ld));
    ld.size = (uint32_t)sizeof(ld);
    ld.fonts = col;
    ld.text = text;
    ld.text_len = strlen(text);
    ld.styles = &st;
    ld.style_count = 1u;
    LNV_CHECK_EQ_INT(lnv_text_layout_create(eng, &ld, &ly), LNV_OK);
    return ly;
}

static void r2d_g_run_color_text_dpi(LnvGpuBackend backend, const char *scene_name, float scale, uint32_t phys_sz)
{
    LnvContextDesc cd;
    LnvContext *ctx = NULL;
    LnvLogSink sink;
    R2dGLog log;
    LnvGpuDeviceDesc dd;
    LnvGpuDevice *dev = NULL;
    LnvRender2D *r2d = NULL;
    LnvTextEngine *eng = NULL;
    LnvFontCollection *col_v1 = NULL, *col_v0 = NULL, *col_cbdt = NULL, *col_sbix = NULL, *col_gray = NULL;
    LnvFontCollectionDesc fcd;
    LnvFontSource fsrc;
    size_t sz_v1 = 0u, sz_v0 = 0u, sz_cbdt = 0u, sz_sbix = 0u, sz_gray = 0u;
    uint8_t *ttf_v1 = NULL, *ttf_v0 = NULL, *ttf_cbdt = NULL, *ttf_sbix = NULL, *ttf_gray = NULL;
    LnvGpuTextureDesc td;
    LnvGpuTexture rt = {0};
    LnvGpuBufferDesc bd;
    LnvGpuBuffer rb = {0};
    LnvRender2DTarget t;
    LnvCanvas *c = NULL;
    LnvRender2DStats stats = lnv_render2d_stats_init();
    uint32_t pitch = ((phys_sz * 4u) + 255u) & ~255u;
    unsigned char *raw = NULL;
    unsigned char *packed = NULL;
    uint32_t y;
    char msg[512];
    LnvResult res;

    memset(&log, 0, sizeof(log));
    sink = lnv_log_sink_init();
    sink.write = r2d_g_log_write;
    sink.user = &log;
    sink.min_level = LNV_LOG_WARN;

    cd = lnv_context_desc_default();
    cd.log = &sink;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);

    memset(&dd, 0, sizeof(dd));
    dd.size = (uint32_t)sizeof(dd);
    dd.backend = backend;
    dd.flags = r2d_g_device_flags(backend);
    res = lnv_gpu_device_create(ctx, &dd, &dev);
    if (res != LNV_OK) {
        if (r2d_g_optional_skip(backend, res, ctx, scene_name)) {
            lnv_context_destroy(ctx);
            return;
        }
        lnv_test_failf(__FILE__, __LINE__, "lnv_gpu_device_create(%s) failed: %s",
                       r2d_g_backend_name(backend), lnv_context_last_error(ctx));
        lnv_context_destroy(ctx);
        return;
    }

    LNV_REQUIRE(lnv_render2d_create(dev, NULL, &r2d) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &eng) == LNV_OK);

    ttf_v1 = lnv_build_synth_colrv1_ttf("GoldenColrV1", &sz_v1);
    ttf_v0 = lnv_build_synth_colrv0_ttf("GoldenColrV0", &sz_v0);
    ttf_cbdt = lnv_build_synth_cbdt_ttf("GoldenCBDT", &sz_cbdt);
    ttf_sbix = lnv_build_synth_sbix_ttf("GoldenSbix", &sz_sbix);
    ttf_gray = lnv_build_synth_multiscript_ttf("GoldenGray", &sz_gray);
    LNV_REQUIRE(ttf_v1 && ttf_v0 && ttf_cbdt && ttf_sbix && ttf_gray);

    memset(&fsrc, 0, sizeof(fsrc));
    memset(&fcd, 0, sizeof(fcd));
    fcd.size = (uint32_t)sizeof(fcd);
    fcd.sources = &fsrc;
    fcd.source_count = 1u;
    fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;

    fsrc.data = ttf_v1; fsrc.data_size = sz_v1;
    LNV_REQUIRE(lnv_font_collection_create(eng, &fcd, &col_v1) == LNV_OK);
    fsrc.data = ttf_v0; fsrc.data_size = sz_v0;
    LNV_REQUIRE(lnv_font_collection_create(eng, &fcd, &col_v0) == LNV_OK);
    fsrc.data = ttf_cbdt; fsrc.data_size = sz_cbdt;
    LNV_REQUIRE(lnv_font_collection_create(eng, &fcd, &col_cbdt) == LNV_OK);
    fsrc.data = ttf_sbix; fsrc.data_size = sz_sbix;
    LNV_REQUIRE(lnv_font_collection_create(eng, &fcd, &col_sbix) == LNV_OK);
    fsrc.data = ttf_gray; fsrc.data_size = sz_gray;
    LNV_REQUIRE(lnv_font_collection_create(eng, &fcd, &col_gray) == LNV_OK);

    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.width = phys_sz;
    td.height = phys_sz;
    td.mip_levels = 1u;
    td.sample_count = 1u;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    td.dimension = LNV_GPU_TEXTURE_DIMENSION_2D;
    td.array_layers = 1u;
    td.debug_name = scene_name;
    LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &rt) == LNV_OK);

    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = (uint64_t)pitch * (uint64_t)phys_sz;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    bd.debug_name = "r2d_color_text_golden.readback";
    LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, NULL, &rb) == LNV_OK);

    {
        LnvColor8 ink = lnv_color8(20u, 26u, 36u, 255u);
        LnvColor8 blue = lnv_color8(28u, 92u, 198u, 255u);
        LnvColor8 emerald = lnv_color8(24u, 156u, 88u, 255u);
        LnvColor8 indigo = lnv_color8(56u, 52u, 180u, 255u);
        LnvColor8 light_fg = lnv_color8(242u, 244u, 248u, 255u);
        LnvColor8 alpha_half_green = lnv_color8(0u, 255u, 0u, 128u);

        /* Row 0: COLRv1 solid + 3 gradients x 3 extends (PAD/REPEAT/REFLECT). */
        LnvTextLayout *ly_grad = r2d_g_make_family_layout(eng, col_v1, "GoldenColrV1", "SLMNRQPWVU", 14.0f, ink);
        /* Row 1: USES_FOREGROUND in 2 colors, transforms+ColrGlyph, 3 composite modes (U+E003/E00F/E010), alpha=128. */
        LnvTextLayout *ly_fg1 = r2d_g_make_family_layout(eng, col_v1, "GoldenColrV1", "F", 18.0f, blue);
        LnvTextLayout *ly_fg2 = r2d_g_make_family_layout(eng, col_v1, "GoldenColrV1", "F", 18.0f, emerald);
        LnvTextLayout *ly_tg = r2d_g_make_family_layout(eng, col_v1, "GoldenColrV1", "TG", 18.0f, ink);
        LnvTextLayout *ly_cmp = r2d_g_make_family_layout(eng, col_v1, "GoldenColrV1",
                                                         "\xEE\x80\x83\xEE\x80\x8F\xEE\x80\x90", 16.0f, ink);
        LnvTextLayout *ly_a128 = r2d_g_make_family_layout(eng, col_v1, "GoldenColrV1", "S", 18.0f, alpha_half_green);
        /* Row 2: COLRv0, CBDT, sbix, monochrome glyph in color font, and regular grayscale text. */
        LnvTextLayout *ly_v0 = r2d_g_make_family_layout(eng, col_v0, "GoldenColrV0", "AB", 18.0f, emerald);
        LnvTextLayout *ly_cbdt = r2d_g_make_family_layout(eng, col_cbdt, "GoldenCBDT", "B", 18.0f, ink);
        LnvTextLayout *ly_sbix = r2d_g_make_family_layout(eng, col_sbix, "GoldenSbix", "S", 18.0f, ink);
        LnvTextLayout *ly_mono = r2d_g_make_family_layout(eng, col_v1, "GoldenColrV1", "X", 18.0f, indigo);
        LnvTextLayout *ly_hi = r2d_g_make_family_layout(eng, col_gray, "GoldenGray", "Hi", 15.0f, ink);
        /* Bottom dark card + large >96px-at-200% color glyph panel. */
        LnvTextLayout *ly_dk_lbl = r2d_g_make_family_layout(eng, col_gray, "GoldenGray", "Color", 12.0f, light_fg);
        LnvTextLayout *ly_dk_v1 = r2d_g_make_family_layout(eng, col_v1, "GoldenColrV1", "LRT", 14.0f, light_fg);
        LnvTextLayout *ly_rot = r2d_g_make_family_layout(eng, col_v1, "GoldenColrV1", "W", 16.0f, light_fg);
        LnvTextLayout *ly_op = r2d_g_make_family_layout(eng, col_v0, "GoldenColrV0", "A", 16.0f, light_fg);
        LnvTextLayout *ly_big = r2d_g_make_family_layout(eng, col_v1, "GoldenColrV1", "G", 50.0f, ink);

        LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
        memset(&t, 0, sizeof(t));
        t.size = (uint32_t)sizeof(t);
        t.texture = rt;
        t.load = LNV_GPU_LOAD_CLEAR;
        t.clear_color = lnv_color8(246u, 247u, 250u, 255u);
        t.content_scale = scale;
        LNV_REQUIRE(lnv_render2d_begin(r2d, &t, &c) == LNV_OK);

        /* Top light panel */
        lnv_canvas_draw_text_layout(c, ly_grad, lnv_vec2(8.0f, 4.0f));
        lnv_canvas_draw_text_layout(c, ly_fg1,  lnv_vec2(8.0f, 24.0f));
        lnv_canvas_draw_text_layout(c, ly_fg2,  lnv_vec2(28.0f, 24.0f));
        lnv_canvas_draw_text_layout(c, ly_tg,   lnv_vec2(48.0f, 24.0f));
        lnv_canvas_draw_text_layout(c, ly_cmp,  lnv_vec2(86.0f, 25.0f));
        lnv_canvas_draw_text_layout(c, ly_a128, lnv_vec2(136.0f, 24.0f));

        lnv_canvas_draw_text_layout(c, ly_v0,   lnv_vec2(8.0f, 50.0f));
        lnv_canvas_draw_text_layout(c, ly_cbdt, lnv_vec2(48.0f, 50.0f));
        lnv_canvas_draw_text_layout(c, ly_sbix, lnv_vec2(72.0f, 50.0f));
        lnv_canvas_draw_text_layout(c, ly_mono, lnv_vec2(96.0f, 50.0f));
        lnv_canvas_draw_text_layout(c, ly_hi,   lnv_vec2(120.0f, 52.0f));

        /* Bottom-left dark panel */
        {
            LnvPaint dark_bg = lnv_paint_solid(lnv_color8(22u, 27u, 36u, 255u));
            LnvPaint big_bg = lnv_paint_solid(lnv_color8(232u, 238u, 246u, 255u));
            lnv_canvas_fill_rounded_rect(c, lnv_rect(4.0f, 80.0f, 92.0f, 76.0f), lnv_corner_radii(4.0f), &dark_bg);
            lnv_canvas_draw_text_layout(c, ly_dk_lbl, lnv_vec2(10.0f, 84.0f));
            lnv_canvas_draw_text_layout(c, ly_dk_v1,  lnv_vec2(10.0f, 104.0f));
            lnv_canvas_draw_text_layout(c, ly_cbdt,   lnv_vec2(55.0f, 102.0f));
            lnv_canvas_draw_text_layout(c, ly_sbix,   lnv_vec2(75.0f, 102.0f));
            {
                LnvMat3 xf = lnv_mat3_mul(lnv_mat3_translate(18.0f, 130.0f), lnv_mat3_rotate(-0.25f));
                lnv_canvas_push_transform(c, &xf);
                lnv_canvas_draw_text_layout(c, ly_rot, lnv_vec2(0.0f, 0.0f));
                lnv_canvas_pop(c);
            }
            lnv_canvas_push_opacity(c, 0.6f);
            lnv_canvas_draw_text_layout(c, ly_op, lnv_vec2(52.0f, 128.0f));
            lnv_canvas_pop(c);

            /* Bottom-right panel: 50 DIP color glyph (100 physical px at 200% DPI -> stays bitmap). */
            lnv_canvas_fill_rounded_rect(c, lnv_rect(100.0f, 80.0f, 56.0f, 76.0f), lnv_corner_radii(4.0f), &big_bg);
            lnv_canvas_push_clip_rect(c, lnv_rect(100.0f, 80.0f, 56.0f, 76.0f));
            lnv_canvas_draw_text_layout(c, ly_big, lnv_vec2(103.0f, 92.0f));
            lnv_canvas_pop(c);
        }

        LNV_REQUIRE(lnv_render2d_end(r2d, c, NULL) == LNV_OK);
        lnv_render2d_stats(r2d, &stats);
        LNV_CHECK(stats.glyph_cache_misses > 15u);
        LNV_CHECK_EQ_INT(stats.glyph_paths, 0u);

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

        lnv_text_layout_destroy(ly_big);
        lnv_text_layout_destroy(ly_op);
        lnv_text_layout_destroy(ly_rot);
        lnv_text_layout_destroy(ly_dk_v1);
        lnv_text_layout_destroy(ly_dk_lbl);
        lnv_text_layout_destroy(ly_hi);
        lnv_text_layout_destroy(ly_mono);
        lnv_text_layout_destroy(ly_sbix);
        lnv_text_layout_destroy(ly_cbdt);
        lnv_text_layout_destroy(ly_v0);
        lnv_text_layout_destroy(ly_a128);
        lnv_text_layout_destroy(ly_cmp);
        lnv_text_layout_destroy(ly_tg);
        lnv_text_layout_destroy(ly_fg2);
        lnv_text_layout_destroy(ly_fg1);
        lnv_text_layout_destroy(ly_grad);
    }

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
    lnv_gpu_buffer_destroy(dev, rb);
    lnv_gpu_texture_destroy(dev, rt);
    lnv_font_collection_release(col_gray);
    lnv_font_collection_release(col_sbix);
    lnv_font_collection_release(col_cbdt);
    lnv_font_collection_release(col_v0);
    lnv_font_collection_release(col_v1);
    lnv_text_engine_destroy(eng);
    lnv_render2d_destroy(r2d);
    lnv_gpu_device_destroy(dev);
    if (log.warnings != 0) {
        lnv_test_failf(__FILE__, __LINE__, "expected 0 warnings on %s.%s, got %d (last: %s)",
                       r2d_g_backend_name(backend), scene_name, log.warnings, log.last);
    }
    lnv_context_destroy(ctx);
    free(ttf_gray);
    free(ttf_sbix);
    free(ttf_cbdt);
    free(ttf_v0);
    free(ttf_v1);
}
#endif /* LNV_HAS_IMAGE */
#endif /* LNV_HAS_TEXT */

#if defined(LNV_HAS_TEXT) && defined(LNV_HAS_IMAGE)
#  define R2DG_DEFINE_COLOR_TEXT_FNS(name, backend_enum)                                                                   \
     static void r2dg_##name##_color_text_100(void) { r2d_g_run_color_text_dpi(backend_enum, "r2d_color_text_100", 1.00f, 160u); } \
     static void r2dg_##name##_color_text_125(void) { r2d_g_run_color_text_dpi(backend_enum, "r2d_color_text_125", 1.25f, 200u); } \
     static void r2dg_##name##_color_text_150(void) { r2d_g_run_color_text_dpi(backend_enum, "r2d_color_text_150", 1.50f, 240u); } \
     static void r2dg_##name##_color_text_200(void) { r2d_g_run_color_text_dpi(backend_enum, "r2d_color_text_200", 2.00f, 320u); }
#  define R2DG_REGISTER_COLOR_TEXT_ENTRIES(name)                               \
     {"golden." #name ".r2d_color_text_100", r2dg_##name##_color_text_100},    \
     {"golden." #name ".r2d_color_text_125", r2dg_##name##_color_text_125},    \
     {"golden." #name ".r2d_color_text_150", r2dg_##name##_color_text_150},    \
     {"golden." #name ".r2d_color_text_200", r2dg_##name##_color_text_200},
#else
#  define R2DG_DEFINE_COLOR_TEXT_FNS(name, backend_enum)
#  define R2DG_REGISTER_COLOR_TEXT_ENTRIES(name)
#endif

#if defined(LNV_HAS_TEXT)
#  define R2DG_DEFINE_TEXT_FNS(name, backend_enum)                                                           \
     static void r2dg_##name##_text_100(void) { r2d_g_run_text_dpi(backend_enum, "r2d_text_100", 1.00f, 160u); } \
     static void r2dg_##name##_text_125(void) { r2d_g_run_text_dpi(backend_enum, "r2d_text_125", 1.25f, 200u); } \
     static void r2dg_##name##_text_150(void) { r2d_g_run_text_dpi(backend_enum, "r2d_text_150", 1.50f, 240u); } \
     static void r2dg_##name##_text_200(void) { r2d_g_run_text_dpi(backend_enum, "r2d_text_200", 2.00f, 320u); } \
     R2DG_DEFINE_COLOR_TEXT_FNS(name, backend_enum)
#  define R2DG_REGISTER_TEXT_ENTRIES(name)                          \
     {"golden." #name ".r2d_text_100", r2dg_##name##_text_100},     \
     {"golden." #name ".r2d_text_125", r2dg_##name##_text_125},     \
     {"golden." #name ".r2d_text_150", r2dg_##name##_text_150},     \
     {"golden." #name ".r2d_text_200", r2dg_##name##_text_200},     \
     R2DG_REGISTER_COLOR_TEXT_ENTRIES(name)
#else
#  define R2DG_DEFINE_TEXT_FNS(name, backend_enum)
#  define R2DG_REGISTER_TEXT_ENTRIES(name)
#endif

#define DEFINE_R2D_GOLDEN_SUITE(name, backend_enum)                                                    \
    static void r2dg_##name##_100(void) { r2d_g_run_dpi(backend_enum, "r2d_all_100", 1.00f, 160u); }   \
    static void r2dg_##name##_125(void) { r2d_g_run_dpi(backend_enum, "r2d_all_125", 1.25f, 200u); }   \
    static void r2dg_##name##_150(void) { r2d_g_run_dpi(backend_enum, "r2d_all_150", 1.50f, 240u); }   \
    static void r2dg_##name##_200(void) { r2d_g_run_dpi(backend_enum, "r2d_all_200", 2.00f, 320u); }   \
    static void r2dg_##name##_v2_100(void) { r2d_g_run_v2_dpi(backend_enum, "r2d_v2_100", 1.00f, 160u); } \
    static void r2dg_##name##_v2_125(void) { r2d_g_run_v2_dpi(backend_enum, "r2d_v2_125", 1.25f, 200u); } \
    static void r2dg_##name##_v2_150(void) { r2d_g_run_v2_dpi(backend_enum, "r2d_v2_150", 1.50f, 240u); } \
    static void r2dg_##name##_v2_200(void) { r2d_g_run_v2_dpi(backend_enum, "r2d_v2_200", 2.00f, 320u); } \
    R2DG_DEFINE_TEXT_FNS(name, backend_enum)                                                           \
    LNV_TEST_SUITE(golden_render2d_##name) = {                                                         \
        {"golden." #name ".r2d_all_100", r2dg_##name##_100},                                           \
        {"golden." #name ".r2d_all_125", r2dg_##name##_125},                                           \
        {"golden." #name ".r2d_all_150", r2dg_##name##_150},                                           \
        {"golden." #name ".r2d_all_200", r2dg_##name##_200},                                           \
        {"golden." #name ".r2d_v2_100", r2dg_##name##_v2_100},                                         \
        {"golden." #name ".r2d_v2_125", r2dg_##name##_v2_125},                                         \
        {"golden." #name ".r2d_v2_150", r2dg_##name##_v2_150},                                         \
        {"golden." #name ".r2d_v2_200", r2dg_##name##_v2_200},                                         \
        R2DG_REGISTER_TEXT_ENTRIES(name)                                                               \
    };                                                                                                 \
    LNV_TEST_SUITE_COUNT(golden_render2d_##name);

#if defined(LNV_GOLDEN_D3D11)
DEFINE_R2D_GOLDEN_SUITE(d3d11, LNV_GPU_BACKEND_D3D11)
#endif
#if defined(LNV_GOLDEN_D3D12)
DEFINE_R2D_GOLDEN_SUITE(d3d12, LNV_GPU_BACKEND_D3D12)
#endif
#if defined(LNV_GOLDEN_VULKAN)
DEFINE_R2D_GOLDEN_SUITE(vulkan, LNV_GPU_BACKEND_VULKAN)
#endif
#if defined(LNV_GOLDEN_METAL)
DEFINE_R2D_GOLDEN_SUITE(metal, LNV_GPU_BACKEND_METAL)
#endif
#if defined(LNV_GOLDEN_GLES3)
DEFINE_R2D_GOLDEN_SUITE(gles3, LNV_GPU_BACKEND_GLES3)
#endif
