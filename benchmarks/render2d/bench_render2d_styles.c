/*
 * Lunivect Render2D benchmark of strokes, fills, blend modes, borders and fading edges (T6-FX-06, RFC-0029 §5, §10.1), and of
 * text with paints, outlines and letters that move (T6-FX-07, RFC-0048 §4).
 * SPDX-License-Identifier: MIT
 *
 * Draws one scene per row at 1920x1080 and reports, as medians over the measured frames:
 *   gpu_ms     time of the frame on the GPU (timestamp queries; 0 where the device has none)
 *   extra_ms   gpu_ms minus that of the row it is compared with
 *   cpu_ms     recording and submitting (lnv_render2d_begin to _end)
 *   wall_ms    the whole frame until the device is idle; the only GPU figure without timestamp queries
 * and the batches, instances, bytes sent to the GPU and heap allocations of one steady-state frame.
 *
 * Usage: bench-render2d-styles [--backend d3d11|d3d12|vulkan|metal|gles3] [--software]
 *                              [--frames 120] [--warmup 30] [--scene NAME] [--csv]
 */
#include "lunivect/core.h"
#include "lunivect/gpu.h"
#include "lunivect/render2d.h"
#if defined(LNV_BENCH_FONT_PATH)
#include "lunivect/render2d_text.h"
#endif

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BW 1920u
#define BH 1080u
#define MAX_FRAMES 2000u
#define PATH_PIECES 6000u
#define MAX_WIRES 10000u

enum { CHART, LINES, PATH, RECTS, FILL, MESH, LAYER, BORDERS, FADE, WIRES, TEXT, WAVES };

typedef struct Scene {
    const char *name;
    int kind;
    int variant;     /* 0 = without what is measured */
    uint32_t mode;   /* LAYER: the blend mode; FILL, LINES: the kind of the paint */
    const char *plain;
} Scene;

/* `lines`: 1000 of them, 240 long. Variants: 1 = dashes, 2 = dashes that march, 3 = dots, 4 = a function of before this task. */
static const Scene g_scenes[] = {
    {"chart_spiky_solid", CHART, 0, 0u, "chart_spiky_solid"},
    {"chart_spiky_dashed", CHART, 1, 0u, "chart_spiky_solid"},
    {"chart_smooth_dashed", CHART, 11, 0u, "chart_spiky_solid"},
    {"chart_dense_dashed", CHART, 21, 0u, "chart_spiky_solid"},
    {"lines_solid", LINES, 0, 0u, "lines_solid"},
    {"lines_solid_old", LINES, 4, 0u, "lines_solid"},
    {"lines_dashed", LINES, 1, 0u, "lines_solid"},
    {"lines_marching", LINES, 2, 0u, "lines_solid"},
    {"lines_dotted", LINES, 3, 0u, "lines_solid"},
    {"lines_gradient", LINES, 0, LNV_PAINT_LINEAR_GRADIENT, "lines_solid"},
    {"path_solid", PATH, 0, 0u, "path_solid"},
    {"path_solid_old", PATH, 4, 0u, "path_solid"},
    {"path_marching", PATH, 2, 0u, "path_solid"},
    {"rects_solid", RECTS, 0, 0u, "rects_solid"},
    {"rects_marching", RECTS, 2, 0u, "rects_solid"},
    {"selection_solid", RECTS, 4, 0u, "selection_solid"},
    {"selection_marching", RECTS, 6, 0u, "selection_solid"},
    {"full_solid", FILL, 0, 0u, "full_solid"},
    {"full_linear_old", FILL, 4, LNV_PAINT_LINEAR_GRADIENT, "full_solid"},
    {"full_linear", FILL, 1, LNV_PAINT_LINEAR_GRADIENT, "full_solid"},
    {"full_diamond", FILL, 1, LNV_PAINT_DIAMOND_GRADIENT, "full_solid"},
    {"full_image", FILL, 2, 0u, "full_solid"},
    {"full_pattern", FILL, 1, LNV_PAINT_PATTERN, "full_image"},
    {"full_mesh_4x4", MESH, 4, 0u, "full_solid"},
    {"full_mesh_8x8", MESH, 8, 0u, "full_solid"},
    {"layer_none", LAYER, 0, 0u, "layer_none"},
    {"layer_normal", LAYER, 1, LNV_CANVAS_BLEND_NORMAL, "layer_none"},
    {"layer_multiply", LAYER, 2, LNV_CANVAS_BLEND_MULTIPLY, "layer_normal"},
    {"layer_overlay", LAYER, 2, LNV_CANVAS_BLEND_OVERLAY, "layer_normal"},
    {"layer_soft_light", LAYER, 2, LNV_CANVAS_BLEND_SOFT_LIGHT, "layer_normal"},
    {"layer_luminosity", LAYER, 2, LNV_CANVAS_BLEND_LUMINOSITY, "layer_normal"},
    {"layer_xor", LAYER, 2, LNV_CANVAS_BLEND_XOR, "layer_normal"},
    {"borders_stroke", BORDERS, 0, 0u, "borders_stroke"},
    {"borders_four", BORDERS, 1, 0u, "borders_stroke"},
    {"fade_clip", FADE, 0, 0u, "fade_clip"},
    {"fade_two_edges", FADE, 1, 0u, "fade_clip"},
    /* `mode` cubic curves, 60 x 30: 0 = lnv_canvas_stroke_path, 1 = the same with a gradient, 2 = cut into 16 lines by hand,
     * 3 = lnv_canvas_stroke_curves, 4 = the same outside of the canvas. */
    {"wires_path", WIRES, 0, 1000u, "wires_path"},
    {"wires_gradient", WIRES, 1, 1000u, "wires_path"},
    {"wires_polyline", WIRES, 2, 1000u, "wires_path"},
    {"wires_curves", WIRES, 3, 1000u, "wires_path"},
    {"wires_path_10000", WIRES, 0, 10000u, "wires_path_10000"},
    {"wires_curves_10000", WIRES, 3, 10000u, "wires_path_10000"},
    {"wires_hidden_10000", WIRES, 4, 10000u, "wires_path_10000"},
#if defined(LNV_BENCH_FONT_PATH)
    {"text_plain", TEXT, 0, 0u, "text_plain"},
    {"text_asked", TEXT, 1, 0u, "text_plain"},
    {"text_moved", TEXT, 2, 0u, "text_plain"},
    {"text_gradient", TEXT, 3, 0u, "text_plain"},
    {"text_outline", TEXT, 4, 0u, "text_plain"},
    {"text_outline_half", TEXT, 5, 0u, "text_plain"},
    {"text_growing", TEXT, 6, 0u, "text_plain"},
    {"text_growing_outline", TEXT, 7, 0u, "text_plain"},
    {"text_plain_5000", TEXT, 10, 0u, "text_plain_5000"},
    {"text_moved_5000", TEXT, 12, 0u, "text_plain_5000"},
    /* Only the lines under 1 000 words (KI-2241): straight ones; waves that stay; that move by whole pixels, by parts of one; that are turned. */
    {"marks_straight", WAVES, 0, 0u, "marks_straight"},
    {"marks_still", WAVES, 1, 0u, "marks_straight"},
    {"marks_scrolled", WAVES, 2, 0u, "marks_straight"},
    {"marks_gliding", WAVES, 3, 0u, "marks_straight"},
    {"marks_turned", WAVES, 4, 0u, "marks_straight"},
#endif
};
#define SCENE_COUNT ((uint32_t)(sizeof(g_scenes) / sizeof(g_scenes[0])))

typedef struct Bench {
    LnvRender2DImage image;
    LnvVec2 points[PATH_PIECES + 1u];
    LnvPathVerb verbs[PATH_PIECES + 1u];
    LnvPathData path;
    float offset;              /* grows with each frame */
} Bench;

static const LnvGradientStop g_stops[3] = {{0.0f, {240u, 70u, 90u, 255u}}, {0.5f, {250u, 200u, 60u, 255u}}, {1.0f, {50u, 130u, 240u, 255u}}};

static LnvCanvasStroke make_stroke(const Bench *b, const Scene *s, float width)
{
    static const float dash[2] = {8.0f, 5.0f}, dots[2] = {0.0f, 6.0f};
    LnvCanvasStroke k = lnv_canvas_stroke_default(width);
    if ((s->variant >= 1 && s->variant <= 3) || s->variant == 6) {
        k.dashes = s->variant == 3 ? dots : dash;
        k.dash_count = 2u;
        if (s->variant == 2 || s->variant == 6) k.dash_offset = b->offset;
        if (s->variant == 3) k.stroke.cap = LNV_STROKE_CAP_ROUND;
    }
    return k;
}

static LnvCanvasPaint make_paint(const Bench *b, uint32_t kind, LnvColor8 color)
{
    LnvCanvasPaint p = lnv_canvas_paint_solid(color);
    p.paint.kind = kind;
    if (kind == LNV_PAINT_SOLID) return p;
    p.paint.stops = g_stops;
    p.paint.stop_count = 3u;
    p.paint.p0 = kind == LNV_PAINT_DIAMOND_GRADIENT ? lnv_vec2(960.0f, 540.0f) : lnv_vec2(0.0f, 0.0f);
    p.paint.p1 = lnv_vec2((float)BW, (float)BH);
    p.paint.radius = 900.0f;
    if (kind == LNV_PAINT_PATTERN) {
        p.image = b->image;
        p.tile = lnv_rect(0.0f, 0.0f, 24.0f, 24.0f);
    }
    return p;
}

/* What is under a layer or in a list: 600 small shapes. */
static void draw_page(LnvCanvas *c)
{
    LnvPaint a = lnv_paint_solid(lnv_color8(40u, 90u, 200u, 255u)), b = lnv_paint_solid(lnv_color8(220u, 120u, 40u, 255u));
    int i;
    for (i = 0; i < 600; ++i) {
        lnv_canvas_fill_rounded_rect(c, lnv_rect(4.0f + 64.0f * (float)(i % 30), 4.0f + 54.0f * (float)(i / 30), 50.0f, 36.0f), lnv_corner_radii(6.0f),
                                     i % 7 == 0 ? &b : &a);
    }
}

static void draw_wires(LnvCanvas *c, const Scene *s)
{
    static const LnvPathVerb verbs[2] = {LNV_PATH_MOVE_TO, LNV_PATH_CUBIC_TO};
    static LnvCanvasCurve all[MAX_WIRES];
    LnvGradientStop stops[2] = {{0.0f, {30u, 40u, 60u, 255u}}, {1.0f, {200u, 120u, 40u, 255u}}};
    LnvStroke st;
    uint32_t i, k, rows = (s->mode + 124u) / 125u;
    memset(&st, 0, sizeof(st));
    st.width = 2.0f;
    for (i = 0u; i < s->mode; ++i) {
        float x = (float)(i % 125u) * 14.8f + (s->variant == 4 ? 4000.0f : 0.0f), y = (float)(i / 125u) * 1040.0f / (float)rows;
        LnvVec2 p[4], line[17];
        LnvPaint paint = lnv_paint_solid(stops[0].color);
        LnvPathData path;
        p[0] = lnv_vec2(x, y);
        p[1] = lnv_vec2(x + 30.0f, y);
        p[2] = lnv_vec2(x + 30.0f, y + 30.0f);
        p[3] = lnv_vec2(x + 60.0f, y + 30.0f);
        if (s->variant >= 3) {
            memcpy(all[i].p, p, sizeof(p));
            all[i].from = stops[0].color;
            all[i].to = stops[1].color;
            all[i].width = 2.0f;
            continue;
        }
        if (s->variant == 2) {
            for (k = 0u; k <= 16u; ++k) {
                float t = (float)k / 16.0f, u = 1.0f - t, a = 3.0f * u * u * t, d = 3.0f * u * t * t, e = t * t * t;
                line[k] = lnv_vec2(x + 30.0f * (a + d) + 60.0f * e, y + 30.0f * (d + e));
            }
            lnv_canvas_stroke_polyline(c, line, 17u, &st, &paint);
            continue;
        }
        if (s->variant == 1) {
            paint.kind = LNV_PAINT_LINEAR_GRADIENT;
            paint.p0 = p[0];
            paint.p1 = p[3];
            paint.stops = stops;
            paint.stop_count = 2u;
        }
        path.verbs = verbs;
        path.verb_count = 2u;
        path.points = p;
        path.point_count = 4u;
        lnv_canvas_stroke_path(c, &path, &st, &paint);
    }
    if (s->variant >= 3) lnv_canvas_stroke_curves(c, all, s->mode);
}

#if defined(LNV_BENCH_FONT_PATH)
static uint32_t g_frame;
static LnvTextLayout *g_text[4];   /* 200 letters in five lines; 5000 in one; 1000 words with a line, with a wave */

static LnvResult setup_text(LnvContext *ctx, LnvTextEngine **out_engine, LnvFontCollection **out_fonts)
{
    static char many[6000];
    LnvFontSource src;
    LnvFontCollectionDesc fcd;
    LnvTextStyle style;
    LnvTextLayoutDesc d = lnv_text_layout_desc_default();
    LnvResult r = lnv_text_engine_create(ctx, NULL, out_engine);
    uint32_t i, n;
    memset(&src, 0, sizeof(src));
    src.path = LNV_BENCH_FONT_PATH;
    memset(&fcd, 0, sizeof(fcd));
    fcd.size = (uint32_t)sizeof(fcd);
    fcd.sources = &src;
    fcd.source_count = 1u;
    fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
    if (r == LNV_OK) r = lnv_font_collection_create(*out_engine, &fcd, out_fonts);
    memset(&style, 0, sizeof(style));
    style.font.family = "IBM Plex Sans";
    style.size = 32.0f;
    style.color = lnv_color8(20u, 24u, 32u, 255u);
    for (i = 0u; i < 2u && r == LNV_OK; ++i) {
        uint32_t letters = 0u;
        for (n = 0u; letters < (i == 0u ? 200u : 5000u); ++n) {
            many[n] = i == 0u && n % 48u == 47u ? '\n' : n % 6u == 5u ? ' ' : (char)('a' + (n * 7u) % 26u);
            if (many[n] != ' ' && many[n] != '\n') letters++;
        }
        many[n] = '\0';
        d.fonts = *out_fonts;
        d.text = many;
        d.text_len = n;
        d.styles = &style;
        d.style_count = 1u;
        d.wrap = LNV_TEXT_WRAP_NONE;
        r = lnv_text_layout_create(*out_engine, &d, &g_text[i]);
    }
    for (; i < 4u && r == LNV_OK; ++i) {
        static LnvTextStyleRun runs[2000];
        LnvTextStyle two[2];
        uint32_t k, letters;
        style.size = 15.0f;
        two[0] = two[1] = style;
        two[1].decoration = LNV_TEXT_UNDERLINE;
        two[1].decoration_style = i == 2u ? LNV_TEXT_DECORATION_SOLID : LNV_TEXT_DECORATION_WAVY;
        two[1].decoration_color = lnv_color8(220u, 40u, 40u, 255u);
        for (k = n = 0u; k < 1000u; ++k) {
            runs[2u * k].start = n;
            for (letters = 0u; letters < 3u + k % 4u; ++letters) many[n] = (char)('a' + (n * 7u) % 26u), ++n;
            runs[2u * k].end = runs[2u * k + 1u].start = n;
            many[n++] = ' ';
            runs[2u * k + 1u].end = n;
            runs[2u * k].style = 1u;
            runs[2u * k + 1u].style = 0u;
        }
        many[n] = '\0';
        d.text_len = n;
        d.styles = two;
        d.style_count = 2u;
        d.runs = runs;
        d.run_count = 2000u;
        d.max_width = 1800.0f;
        d.wrap = LNV_TEXT_WRAP_WORD;
        r = lnv_text_layout_create(*out_engine, &d, &g_text[i]);
    }
    return r;
}

static void draw_waves(LnvCanvas *c, const Scene *s)
{
    const LnvMat3 turn = lnv_mat3_rotate(0.02f);
    LnvVec2 at = lnv_vec2(40.0f, 40.0f);
    g_frame++;
    if (s->variant == 2) at.y -= (float)(g_frame % 32u) * 3.0f;
    if (s->variant == 3) at.y -= (float)(g_frame % 32u) * 3.37f;
    if (s->variant == 4) lnv_canvas_push_transform(c, &turn);
    lnv_canvas_draw_text_decorations(c, g_text[s->variant == 0 ? 2 : 3], at, lnv_color8(0u, 0u, 0u, 0u));
    if (s->variant == 4) lnv_canvas_pop(c);
}

static void move_letter(void *user, const LnvGlyphPiece *piece, LnvGlyphChange *io)
{
    if (*(const int *)user == 2) io->offset.y = (float)(piece->index % 7u);
    if (*(const int *)user >= 6) {   /* they grow, each at a time of its own, and turn */
        io->scale.x = io->scale.y = 0.75f + 0.5f * (float)((piece->index * 37u + g_frame) % 100u) / 100.0f;
        io->rotation = 0.05f * (float)(piece->index % 5u);
    }
}

/* Variants: 1 = asked about each letter, 2 = moved, 3 = gradient, 4 = outline, 5 = outline that is half transparent,
 * 6 = growing, 7 = growing with an outline; + 10: the long line. */
static void draw_text(LnvCanvas *c, const Scene *s)
{
    const LnvTextLayout *ly = g_text[s->variant >= 10 ? 1 : 0];
    LnvTextDrawDesc d = lnv_text_draw_desc_default();
    LnvPaint g = lnv_paint_solid(lnv_color8(0u, 0u, 0u, 255u));
    LnvPaint outline;
    int moved = s->variant % 10;
    g.kind = LNV_PAINT_LINEAR_GRADIENT;
    g.p1 = lnv_vec2(900.0f, 0.0f);
    g.stops = g_stops;
    g.stop_count = 3u;
    outline = lnv_paint_solid(lnv_color8(250u, 200u, 60u, s->variant == 5 ? 128u : 255u));
    if (moved == 1 || moved == 2 || moved >= 6) d.change = move_letter;
    d.user = &moved;
    g_frame++;
    if (s->variant == 3) d.fill = &g;
    if (s->variant == 4 || s->variant == 5 || s->variant == 7) d.outline = &outline;
    d.outline_width = 2.0f;
    lnv_canvas_draw_text_layout_ex(c, ly, lnv_vec2(40.0f, 40.0f), s->variant % 10 == 0 ? NULL : &d);
}
#endif

/* Ten lines of a chart, 200 values each. Tens of the variant: 0 = values that jump, 9 apart, 1 = a smooth curve, 2 = values
 * that jump, 3 apart (KI-2220: a line that crosses itself this often costs the most when it is cut into outlines). */
static void draw_charts(LnvCanvas *c, const Scene *s, const Bench *b)
{
    LnvVec2 pts[200];
    Scene t = *s;
    LnvCanvasPaint paint = make_paint(b, LNV_PAINT_SOLID, lnv_color8(30u, 40u, 60u, 255u));
    const int shape = s->variant / 10, n = (int)(sizeof(pts) / sizeof(pts[0]));
    const float step = shape == 2 ? 3.0f : 9.0f;
    uint32_t seed = 7u;
    LnvCanvasStroke k;
    int i, j;
    t.variant = s->variant % 10;
    k = make_stroke(b, &t, 2.0f);
    for (i = 0; i < 10; ++i) {
        LnvCanvasShape sh;
        for (j = 0; j < n; ++j) {
            float y;
            seed = seed * 1664525u + 1013904223u;
            y = shape == 1 ? 40.0f * sinf((float)j * 0.1f) : (float)(seed >> 24) * 0.35f;
            pts[j] = lnv_vec2(30.0f + step * (float)j, 20.0f + 100.0f * (float)i + y);
        }
        sh = lnv_canvas_shape_polyline(pts, (uint32_t)n, false);
        lnv_canvas_stroke_shape(c, &sh, &k, &paint);
    }
}

static void draw_scene(LnvCanvas *c, const Scene *s, const Bench *b)
{
    LnvPaint ink = lnv_paint_solid(lnv_color8(30u, 40u, 60u, 255u));
    LnvCanvasPaint paint = make_paint(b, s->kind == LAYER || s->kind == WIRES ? LNV_PAINT_SOLID : s->mode, ink.color);
    LnvRect full = lnv_rect(0.0f, 0.0f, (float)BW, (float)BH);
    LnvCanvasShape shape = lnv_canvas_shape_rect(full);
    LnvCanvasStroke k = make_stroke(b, s, s->kind == LINES ? 1.5f : 2.0f);
    int i;
    if (s->kind == WIRES) {
        draw_wires(c, s);
        return;
    }
    if (s->kind == CHART) {
        draw_charts(c, s, b);
        return;
    }
    switch (s->kind) {
    case LINES:
        for (i = 0; i < 1000; ++i) {
            LnvVec2 from = lnv_vec2(10.0f + 270.0f * (float)(i % 7), 4.0f + 7.4f * (float)(i / 7)), to = lnv_vec2(from.x + 240.0f, from.y + 5.0f);
            shape = lnv_canvas_shape_line(from, to);
            if (s->variant == 4) lnv_canvas_stroke_line(c, from, to, &k.stroke, &ink);
            else lnv_canvas_stroke_shape(c, &shape, &k, &paint);
        }
        break;
    case PATH:
        shape = lnv_canvas_shape_path(&b->path);
        if (s->variant == 4) lnv_canvas_stroke_path(c, &b->path, &k.stroke, &ink);
        else lnv_canvas_stroke_shape(c, &shape, &k, &paint);
        break;
    case RECTS:   /* + 4: one that is nearly as large as the screen */
        if (s->variant >= 4) {
            shape = lnv_canvas_shape_rect(lnv_rect(10.0f, 10.0f, (float)BW - 20.0f, (float)BH - 20.0f));
            lnv_canvas_stroke_shape(c, &shape, &k, &paint);
            break;
        }
        for (i = 0; i < 200; ++i) {
            shape = lnv_canvas_shape_rounded_rect(lnv_rect(8.0f + 95.0f * (float)(i % 20), 8.0f + 106.0f * (float)(i / 20), 80.0f, 90.0f), lnv_corner_radii(8.0f));
            lnv_canvas_stroke_shape(c, &shape, &k, &paint);
        }
        break;
    case FILL:
        if (s->variant == 1) lnv_canvas_fill_shape(c, &shape, &paint);
        else if (s->variant == 2) lnv_canvas_draw_image(c, b->image, NULL, full, lnv_color8(255u, 255u, 255u, 255u), LNV_CANVAS_SAMPLING_LINEAR);
        else lnv_canvas_fill_rect(c, full, &paint.paint);
        break;
    case MESH: {
        LnvColor8 colors[64];
        LnvCanvasMeshGradient g = lnv_canvas_mesh_gradient_default(full, (uint32_t)s->variant, (uint32_t)s->variant, colors);
        for (i = 0; i < 64; ++i) colors[i] = lnv_color8((uint8_t)(i * 53), (uint8_t)(i * 97), (uint8_t)(255 - i * 31), 255u);
        lnv_canvas_draw_mesh_gradient(c, &g);
        break;
    }
    case LAYER: {
        LnvCanvasLayer l = lnv_canvas_layer_default();
        LnvPaint glass = lnv_paint_solid(lnv_color8(200u, 120u, 60u, 160u));
        l.blend = s->mode;
        draw_page(c);
        if (s->variant == 1) lnv_canvas_push_layer(c, &l);
        if (s->variant == 2) lnv_canvas_push_blend_layer(c, &l);
        lnv_canvas_fill_rect(c, full, &glass);
        if (s->variant != 0) lnv_canvas_pop(c);
        break;
    }
    case BORDERS:
        for (i = 0; i < 200; ++i) {
            LnvRect r = lnv_rect(8.0f + 95.0f * (float)(i % 20), 8.0f + 106.0f * (float)(i / 20), 80.0f, 90.0f);
            LnvCanvasBorder border = lnv_canvas_border_default(r, lnv_insets(1.0f, 1.0f, 1.0f, 3.0f), ink.color);
            border.radii = lnv_corner_radii(8.0f);
            border.bottom = lnv_color8(40u, 90u, 200u, 255u);
            k.stroke.align = LNV_STROKE_INSIDE;
            if (s->variant == 0) lnv_canvas_stroke_rounded_rect(c, r, border.radii, &k.stroke, &ink);
            else lnv_canvas_draw_border(c, &border);
        }
        break;
    case TEXT:
#if defined(LNV_BENCH_FONT_PATH)
        draw_text(c, s);
#endif
        break;
    case WAVES:
#if defined(LNV_BENCH_FONT_PATH)
        draw_waves(c, s);
#endif
        break;
    default:
        if (s->variant == 0) lnv_canvas_push_clip_rect(c, full);
        else lnv_canvas_push_edge_fade(c, full, lnv_insets(0.0f, 48.0f, 0.0f, 48.0f));
        draw_page(c);
        lnv_canvas_pop(c);
        break;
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

static uint32_t find_scene(const char *name)
{
    uint32_t i = 0u;
    while (i + 1u < SCENE_COUNT && strcmp(g_scenes[i].name, name) != 0) ++i;
    return i;
}

static bool read_backend(const char *name, LnvGpuBackend *out)
{
    static const char *const names[5] = {"d3d11", "d3d12", "vulkan", "metal", "gles3"};
    static const LnvGpuBackend backends[5] = {LNV_GPU_BACKEND_D3D11, LNV_GPU_BACKEND_D3D12, LNV_GPU_BACKEND_VULKAN, LNV_GPU_BACKEND_METAL,
                                              LNV_GPU_BACKEND_GLES3};
    int i;
    for (i = 0; i < 5; ++i) {
        if (strcmp(name, names[i]) != 0) continue;
        *out = backends[i];
        return true;
    }
    return false;
}

static LnvResult setup(LnvRender2D *r2d, Bench *b)
{
    static uint32_t pixels[16u * 16u];
    LnvRender2DImageDesc d = lnv_render2d_image_desc_default();
    uint32_t i;
    for (i = 0u; i < 256u; ++i) pixels[i] = ((i % 16u) / 4u + i / 64u) % 2u == 0u ? 0xFFE0E4ECu : 0xFFB04020u;
    for (i = 0u; i <= PATH_PIECES; ++i) {   /* a spiral */
        double a = i * 0.012, r = 10.0 + i * 0.085;
        b->points[i] = lnv_vec2((float)(960.0 + r * cos(a)), (float)(540.0 + r * sin(a)));
        b->verbs[i] = (LnvPathVerb)(i == 0u ? LNV_PATH_MOVE_TO : LNV_PATH_LINE_TO);
    }
    b->path.verbs = b->verbs;
    b->path.verb_count = PATH_PIECES + 1u;
    b->path.points = b->points;
    b->path.point_count = PATH_PIECES + 1u;
    d.width = d.height = 16u;
    d.pixels = pixels;
    return lnv_render2d_image_create(r2d, &d, &b->image);
}

int main(int argc, char **argv)
{
    static Bench bench;
    static double cpu[MAX_FRAMES], gpu[MAX_FRAMES], wall[MAX_FRAMES];
    double gpu_med[SCENE_COUNT];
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
    bool timing, csv = false, usage = false;
#if defined(LNV_BENCH_FONT_PATH)
    LnvTextEngine *engine = NULL;
    LnvFontCollection *fonts = NULL;
#endif
    int i, code = 0;

    for (i = 1; i < argc; ++i) {
        const char *next = i + 1 < argc ? argv[i + 1] : NULL;
        if (strcmp(argv[i], "--software") == 0) {
            dd.flags |= LNV_GPU_DEVICE_SOFTWARE;
            continue;
        }
        if (strcmp(argv[i], "--csv") == 0) {
            csv = true;
            continue;
        }
        if (next == NULL) usage = true;
        else if (strcmp(argv[i], "--frames") == 0) frames = (uint32_t)strtoul(next, NULL, 10);
        else if (strcmp(argv[i], "--warmup") == 0) warmup = (uint32_t)strtoul(next, NULL, 10);
        else if (strcmp(argv[i], "--scene") == 0) only = next;
        else if (strcmp(argv[i], "--backend") != 0 || !read_backend(next, &dd.backend)) usage = true;
        ++i;
    }
    if (usage) {
        fprintf(stderr, "usage: bench-render2d-styles [--backend NAME] [--software] [--frames N] [--warmup N] [--scene NAME] [--csv]\n");
        return 2;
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
    td.debug_name = "bench.styles.rt";
    if (lnv_context_create(&cd, &ctx) != LNV_OK) return 1;
    if (lnv_gpu_device_create(ctx, &dd, &dev) != LNV_OK || lnv_render2d_create(dev, NULL, &r2d) != LNV_OK ||
        lnv_gpu_texture_create(dev, &td, NULL, &rt) != LNV_OK || lnv_gpu_device_caps(dev, &caps) != LNV_OK || setup(r2d, &bench) != LNV_OK) {
        fprintf(stderr, "bench-render2d-styles: %s\n", lnv_context_last_error(ctx));
        return 1;
    }
#if defined(LNV_BENCH_FONT_PATH)
    if (setup_text(ctx, &engine, &fonts) != LNV_OK) {
        fprintf(stderr, "bench-render2d-styles: %s\n", lnv_context_last_error(ctx));
        return 1;
    }
#endif
    timing = (caps.features & LNV_GPU_FEAT_FRAME_TIMING) != 0u && lnv_gpu_set_timing(dev, true) == LNV_OK;
    fprintf(csv ? stderr : stdout, "bench-render2d-styles: %s on %s%s, %ux%u, %u frames, GPU timing %s\n", lnv_gpu_backend_name(caps.backend),
            caps.device_name, caps.software ? " (software)" : "", BW, BH, (unsigned)frames, timing ? "on" : "off");
    if (csv) printf("scene,gpu_ms,extra_ms,cpu_ms,wall_ms,batches,instances,upload_bytes,allocs\n");
    else printf("%-18s %8s %9s %8s %8s %8s %9s %9s %7s\n", "scene", "gpu_ms", "extra_ms", "cpu_ms", "wall_ms", "batches", "instances", "upload", "allocs");
    for (si = 0u; si < SCENE_COUNT && code == 0; ++si) {
        const Scene *s = &g_scenes[si];
        LnvRender2DStats st = lnv_render2d_stats_init();
        uint32_t nc = 0u, ng = 0u, nw = 0u;
        uint64_t allocs = 0u;
        double extra;
        gpu_med[si] = 0.0;
        if (only != NULL && strcmp(only, s->name) != 0) continue;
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
            t.clear_color = lnv_color8(240u, 242u, 246u, 255u);
            t.content_scale = 1.0f;
            bench.offset = -0.4f * (float)f;
            lnv_tracking_allocator_stats(&tracker, &a0);
            tf = lnv_time_now_ns();
            if (lnv_gpu_begin_frame(dev, &info) != LNV_OK) { code = 1; break; }
            t0 = lnv_time_now_ns();
            if (lnv_render2d_begin(r2d, &t, &c) != LNV_OK) { code = 1; break; }
            draw_scene(c, s, &bench);
            if (lnv_render2d_end(r2d, c, NULL) != LNV_OK) { code = 1; break; }
            if (f >= warmup) cpu[nc++] = (double)(lnv_time_now_ns() - t0) * 1e-6;
            if (lnv_gpu_end_frame(dev) != LNV_OK || lnv_gpu_wait_idle(dev) != LNV_OK) { code = 1; break; }
            if (f >= warmup) wall[nw++] = (double)(lnv_time_now_ns() - tf) * 1e-6;
            memset(&ft, 0, sizeof(ft));
            if (timing && f >= warmup && lnv_gpu_frame_timing(dev, info.frame, &ft, NULL, 0u) == LNV_OK) gpu[ng++] = (double)ft.gpu_ns * 1e-6;
            lnv_tracking_allocator_stats(&tracker, &a1);
            allocs = a1.total_count - a0.total_count;
        }
        if (code != 0) {
            fprintf(stderr, "bench-render2d-styles: %s: %s\n", s->name, lnv_context_last_error(ctx));
            break;
        }
        lnv_render2d_stats(r2d, &st);
        gpu_med[si] = median(gpu, ng);
        extra = only != NULL ? 0.0 : gpu_med[si] - gpu_med[find_scene(s->plain)];
        printf(csv ? "%s,%.4f,%.4f,%.4f,%.4f,%u,%u,%llu,%llu\n" : "%-18s %8.3f %9.3f %8.3f %8.3f %8u %9u %9llu %7llu\n", s->name, gpu_med[si], extra,
               median(cpu, nc), median(wall, nw), (unsigned)st.batches, (unsigned)st.instances, (unsigned long long)st.upload_bytes,
               (unsigned long long)allocs);
    }
#if defined(LNV_BENCH_FONT_PATH)
    lnv_text_layout_destroy(g_text[0]);
    lnv_text_layout_destroy(g_text[1]);
    lnv_text_layout_destroy(g_text[2]);
    lnv_text_layout_destroy(g_text[3]);
    lnv_font_collection_release(fonts);
    lnv_text_engine_destroy(engine);
#endif
    lnv_gpu_texture_destroy(dev, rt);
    lnv_render2d_image_destroy(r2d, bench.image);
    lnv_render2d_destroy(r2d);
    lnv_gpu_device_destroy(dev);
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_destroy(&tracker);
    return code;
}
