/*
 * Lunivect Render2D tests - random programs with everything of RFC-0029 §5 (T6-FX-06): strokes, fills, blend modes, borders, meshes and
 * fading edges between layers, clips, filters and what was there before. They run under ASan, UBSan and the validation of D3D and
 * Vulkan; the pictures are not checked, but the same program has to give the same one twice.
 * SPDX-License-Identifier: MIT
 */
#include "styles_fixture.h"

/* Without the filters there are only the blend modes of the GPU. */
#if defined(LNV_RENDER2D_HAS_FILTERS) && !LNV_RENDER2D_HAS_FILTERS
#  define RP_FILTERS 0
#  define RP_BLENDS 4u
#else
#  define RP_FILTERS 1
#  define RP_BLENDS 36u
#endif

typedef struct RpSeen {
    uint64_t kinds, blends;    /* one bit for each that has been drawn */
    uint32_t turns;            /* blend modes in the last program */
} RpSeen;

typedef struct RpCase {
    uint32_t seed;
    uint32_t blend;            /* the first mode: they take turns, so that few rounds have all of them */
    RpSeen *seen;
    bool wild;                 /* also numbers that make no sense */
    LnvRender2DImage image[2];
} RpCase;

typedef struct RpState {
    uint32_t seed;
    bool wild;
    LnvVec2 points[80];
    LnvPathVerb verbs[80];
    float dashes[64];
    LnvCanvasCurve curves[40];
    LnvGradientStop stops[6];
    LnvColor8 colors[64];
    LnvPathData path;
} RpState;

static uint32_t rp_next(RpState *s, uint32_t below)
{
    s->seed = s->seed * 1664525u + 1013904223u;
    return (s->seed >> 12) % below;
}

static float rp_float(RpState *s, float lo, float hi)
{
    static const float odd[12] = {0.0f, -1.0f, 1e-30f, 1e-6f, 1e6f, 1e20f, -1e20f, 3e38f, -3e38f, NAN, INFINITY, -INFINITY};
    if (s->wild && rp_next(s, 60u) == 0u) return odd[rp_next(s, 12u)];
    return lo + (hi - lo) * (float)rp_next(s, 10001u) / 10000.0f;
}

/* From here on no two numbers are taken in the arguments of one call: a compiler may take the second one first, and every compiler is to
 * draw the same. */
static LnvVec2 rp_point(RpState *s, float x0, float x1, float y0, float y1)
{
    const float x = rp_float(s, x0, x1), y = rp_float(s, y0, y1);
    return lnv_vec2(x, y);
}

static LnvColor8 rp_color(RpState *s)
{
    const uint32_t r = rp_next(s, 256u), g = rp_next(s, 256u), b = rp_next(s, 256u);
    return lnv_color8((uint8_t)r, (uint8_t)g, (uint8_t)b, rp_next(s, 3u) == 0u ? 255u : (uint8_t)rp_next(s, 256u));
}

static LnvRect rp_rect(RpState *s)
{
    const LnvVec2 at = rp_point(s, -30.0f, 140.0f, -30.0f, 100.0f), size = rp_point(s, 0.0f, 120.0f, 0.0f, 90.0f);
    return lnv_rect(at.x, at.y, size.x, size.y);
}

static LnvMat3 rp_matrix(RpState *s)
{
    LnvVec2 v = rp_point(s, -20.0f, 40.0f, -20.0f, 40.0f);
    LnvMat3 m = lnv_mat3_translate(v.x, v.y);
    if (rp_next(s, 2u) == 0u) m = lnv_mat3_mul(m, lnv_mat3_rotate(rp_float(s, -3.0f, 3.0f)));
    if (rp_next(s, 2u) == 0u) {
        v = rp_point(s, -1.5f, 1.8f, 0.2f, 1.6f);
        m = lnv_mat3_mul(m, lnv_mat3_scale(v.x, v.y));
    }
    return m;
}

static LnvCornerRadii rp_radii(RpState *s)
{
    LnvCornerRadii r;
    r.top_left = rp_float(s, 0.0f, 40.0f);
    r.top_right = rp_next(s, 2u) == 0u ? 0.0f : rp_float(s, 0.0f, 40.0f);
    r.bottom_right = rp_float(s, 0.0f, 40.0f);
    r.bottom_left = rp_float(s, 0.0f, 40.0f);
    return r;
}

static LnvCanvasShape rp_shape(RpState *s)
{
    LnvCanvasShape shape;
    LnvRect box;
    float r, from;
    uint32_t i, n, p = 0u;
    for (i = 0u; i < 80u; ++i) s->points[i] = rp_point(s, -10.0f, 170.0f, -10.0f, 130.0f);
    switch (rp_next(s, 7u)) {
    case 0: return lnv_canvas_shape_rect(rp_rect(s));
    case 1:
        box = rp_rect(s);
        return lnv_canvas_shape_rounded_rect(box, rp_radii(s));
    case 2: return lnv_canvas_shape_ellipse(rp_rect(s));
    case 3:
        r = rp_float(s, 0.0f, 60.0f);
        from = rp_float(s, -7.0f, 7.0f);
        return lnv_canvas_shape_arc(s->points[0], r, from, rp_float(s, -8.0f, 8.0f));
    case 4: return lnv_canvas_shape_line(s->points[0], rp_next(s, 8u) == 0u ? s->points[0] : s->points[1]);
    case 5:
        n = rp_next(s, 30u);
        return lnv_canvas_shape_polyline(s->points, n, rp_next(s, 2u) == 0u);
    default:
        n = rp_next(s, 24u);
        for (i = 0u; i < n && p < 76u; ++i) {
            LnvPathVerb v = i == 0u ? LNV_PATH_MOVE_TO : (LnvPathVerb)rp_next(s, 5u);
            s->verbs[i] = v;
            p += v == LNV_PATH_CLOSE ? 0u : v == LNV_PATH_QUAD_TO ? 2u : v == LNV_PATH_CUBIC_TO ? 3u : 1u;
        }
        memset(&s->path, 0, sizeof(s->path));
        s->path.verbs = s->verbs;
        s->path.verb_count = i;
        s->path.points = s->points;
        s->path.point_count = p;
        shape = lnv_canvas_shape_path(&s->path);
        shape.fill_rule = (LnvFillRule)rp_next(s, 2u);
        return shape;
    }
}

static LnvCanvasPaint rp_paint(RpState *s, const RpCase *k)
{
    LnvCanvasPaint p = lnv_canvas_paint_solid(rp_color(s));
    uint32_t i;
    float at = 0.0f;
    if (rp_next(s, 3u) == 0u) return p;
    p.paint.kind = 1u + rp_next(s, 5u);
    p.flags = rp_next(s, 2u);
    p.paint.p0 = rp_point(s, 0.0f, 160.0f, 0.0f, 120.0f);
    p.paint.p1 = rp_point(s, 0.0f, 160.0f, 0.0f, 120.0f);
    p.paint.radius = rp_float(s, 1.0f, 90.0f);
    p.paint.angle = rp_float(s, -4.0f, 4.0f);
    p.paint.spread = rp_next(s, 3u);
    p.paint.stop_count = 2u + rp_next(s, 5u);
    p.paint.stops = s->stops;
    for (i = 0u; i < 6u; ++i) {
        s->stops[i].offset = at;
        s->stops[i].color = rp_color(s);
        at += (1.0f - at) * 0.4f;
    }
    if (rp_next(s, 2u) == 0u) p.transform = rp_matrix(s);
    if (p.paint.kind == LNV_PAINT_PATTERN) {
        p.image = k->image[rp_next(s, 2u)];
        if (rp_next(s, 2u) == 0u) {
            const LnvVec2 from = rp_point(s, 0.0f, 20.0f, 0.0f, 20.0f), size = rp_point(s, 1.0f, 50.0f, 1.0f, 50.0f);
            p.tile = lnv_rect(from.x, from.y, size.x, size.y);
        }
        p.tile_x = rp_next(s, 4u);
        p.tile_y = rp_next(s, 4u);
        p.sampling = rp_next(s, 2u);
    }
    return p;
}

static LnvCanvasStroke rp_stroke(RpState *s, const LnvCanvasShape *shape)
{
    LnvCanvasStroke k = lnv_canvas_stroke_default(rp_float(s, 0.0f, 16.0f));
    uint32_t i;
    k.stroke.cap = (LnvStrokeCap)rp_next(s, 3u);
    k.stroke.join = (LnvStrokeJoin)rp_next(s, 3u);
    if (shape->kind <= LNV_CANVAS_SHAPE_ELLIPSE) k.stroke.align = (LnvStrokeAlign)rp_next(s, 3u);
    k.stroke.miter_limit = rp_float(s, 0.0f, 6.0f);
    k.flags = rp_next(s, 2u);
    if (rp_next(s, 4u) != 0u) {
        k.dash_count = rp_next(s, 10u) == 0u ? 64u : rp_next(s, 6u);
        for (i = 0u; i < k.dash_count; ++i) s->dashes[i] = rp_next(s, 5u) == 0u ? 0.0f : rp_float(s, 0.0f, rp_next(s, 4u) == 0u ? 0.5f : 20.0f);
        k.dashes = s->dashes;
        k.dash_offset = rp_float(s, -100.0f, 100.0f);
    }
    if (rp_next(s, 3u) == 0u) {
        k.trim_start = rp_float(s, -0.2f, 0.8f);
        k.trim_end = rp_float(s, 0.1f, 1.2f);
        k.trim_offset = rp_float(s, -3.0f, 3.0f);
    }
    return k;
}

/* `what`: 0..4 = a stroke, 5..7 = a fill, 8 = a mesh, 9 = a border, 10, 11 = what there was before, 12 = many curves, 13 = a path with
 * the function for an LnvPaint. */
static void rp_draw_what(LnvCanvas *c, RpState *s, const RpCase *k, uint32_t what)
{
    LnvCanvasPaint paint = rp_paint(s, k);
    LnvRect box;
    uint32_t i;
    k->seen->kinds |= 1ull << what;
    if (what < 5u) {
        LnvCanvasShape shape = rp_shape(s);
        LnvCanvasStroke stroke = rp_stroke(s, &shape);
        lnv_canvas_stroke_shape(c, &shape, &stroke, &paint);
    } else if (what < 8u) {
        LnvCanvasShape shape = rp_shape(s);
        if (shape.kind > LNV_CANVAS_SHAPE_ELLIPSE && shape.kind != LNV_CANVAS_SHAPE_PATH) shape = lnv_canvas_shape_rect(rp_rect(s));
        lnv_canvas_fill_shape(c, &shape, &paint);
    } else if (what == 8u) {
        uint32_t w = 2u + rp_next(s, 7u), h = 2u + rp_next(s, 7u);
        LnvCanvasMeshGradient g = lnv_canvas_mesh_gradient_default(rp_rect(s), w, h, s->colors);
        for (i = 0u; i < 64u; ++i) {
            s->colors[i] = rp_color(s);
            s->points[i] = rp_point(s, -15.0f, 15.0f, -15.0f, 15.0f);
            s->points[i].x += 160.0f * (float)(i % w) / (float)w;
            s->points[i].y += 120.0f * (float)(i / w) / (float)h;
        }
        if (rp_next(s, 2u) == 0u) g.points = s->points;
        g.flags = rp_next(s, 2u);
        lnv_canvas_draw_mesh_gradient(c, &g);
    } else if (what == 9u) {
        LnvInsets w;
        LnvCanvasBorder b;
        w.left = rp_float(s, 0.0f, 20.0f);
        w.top = rp_next(s, 3u) == 0u ? 0.0f : rp_float(s, 0.0f, 20.0f);
        w.right = rp_float(s, 0.0f, 20.0f);
        w.bottom = rp_float(s, 0.0f, 20.0f);
        box = rp_rect(s);
        b = lnv_canvas_border_default(box, w, rp_color(s));
        b.radii = rp_radii(s);
        b.top = rp_color(s);
        b.bottom = rp_color(s);
        lnv_canvas_draw_border(c, &b);
    } else if (what == 10u) {
        LnvPaint plain = lnv_paint_solid(rp_color(s));
        const LnvCornerRadii radii = rp_radii(s);
        lnv_canvas_fill_rounded_rect(c, rp_rect(s), radii, &plain);
    } else if (what == 11u) {
        const LnvRender2DImage image = k->image[rp_next(s, 2u)];
        const LnvColor8 tint = rp_color(s);
        box = rp_rect(s);
        lnv_canvas_draw_image(c, image, NULL, box, tint, rp_next(s, 2u));
    } else if (what == 12u) {
        uint32_t count = rp_next(s, 40u), n;
        for (i = 0u; i < count; ++i) {
            float wide = rp_next(s, 8u) == 0u ? 2000.0f : 60.0f;
            LnvVec2 at = rp_point(s, -30.0f, 180.0f, -30.0f, 140.0f);
            for (n = 0u; n < 4u; ++n) {
                const LnvVec2 by = rp_point(s, -wide, wide, -wide, wide);
                s->curves[i].p[n] = lnv_vec2(at.x + by.x, at.y + by.y);
            }
            if (rp_next(s, 5u) == 0u) s->curves[i].p[1 + rp_next(s, 3u)] = s->curves[i].p[0];
            s->curves[i].from = rp_color(s);
            s->curves[i].to = rp_next(s, 2u) == 0u ? s->curves[i].from : rp_color(s);
            s->curves[i].width = rp_float(s, 0.0f, 9.0f);
        }
        lnv_canvas_stroke_curves(c, s->curves, count);
    } else {
        LnvCanvasShape shape = rp_shape(s);
        LnvCanvasStroke stroke = rp_stroke(s, &shape);
        stroke.stroke.align = LNV_STROKE_CENTER;
        paint.paint.kind %= 4u;   /* the others are not for this function */
        if (shape.kind == LNV_CANVAS_SHAPE_PATH && stroke.stroke.width > 0.0f) lnv_canvas_stroke_path(c, shape.path, &stroke.stroke, &paint.paint);
        else if (stroke.stroke.width > 0.0f) lnv_canvas_stroke_line(c, paint.paint.p0, paint.paint.p1, &stroke.stroke, &paint.paint);
    }
}

static void rp_draw_one(LnvCanvas *c, RpState *s, const RpCase *k)
{
    uint32_t i, pops;
    if (!s->wild || rp_next(s, 6u) != 0u) {
        rp_draw_what(c, s, k, rp_next(s, 14u));
        return;
    }
    /* A widget whose pushes and pops do not fit. */
    lnv_canvas_push_guard(c, "Wild");
    if (rp_next(s, 2u) == 0u) lnv_canvas_push_opacity(c, rp_float(s, 0.0f, 1.0f));
    if (rp_next(s, 2u) == 0u) lnv_canvas_push_clip_rect(c, rp_rect(s));
    rp_draw_what(c, s, k, rp_next(s, 14u));
    for (i = 0u, pops = rp_next(s, 5u); i < pops; ++i) lnv_canvas_pop(c);
    rp_draw_what(c, s, k, rp_next(s, 14u));
    lnv_canvas_pop_guard(c);
}

static void rp_draw(LnvCanvas *c, void *user)
{
    const RpCase *k = (const RpCase *)user;
    LnvFilterOp ops[2];
    RpState *s = (RpState *)calloc(1u, sizeof(RpState));
    int depth = 0, layers = 0, kinds[64], n;
    uint32_t turns = 0u;
    if (s == NULL) return;
    s->seed = k->seed;
    s->wild = k->wild;
    for (n = 10 + (int)rp_next(s, 40u); n > 0; --n) {
        uint32_t what = rp_next(s, 16u);
        LnvCanvasLayer l = lnv_canvas_layer_default();
        LnvInsets w;
        LnvRect box;
        LnvVec2 shadow;
        int layer = 0;
        if (what == 0u && depth > 0) {
            lnv_canvas_pop(c);
            layers -= kinds[--depth];
            continue;
        }
        if (what > 7u || depth >= 40 || layers >= 5) {
            rp_draw_one(c, s, k);
            continue;
        }
        if (rp_next(s, 2u) == 0u) l.bounds = rp_rect(s);
        l.opacity = rp_next(s, 2u) == 0u ? 1.0f : rp_float(s, 0.0f, 1.0f);
        if (rp_next(s, 4u) == 0u && RP_FILTERS != 0) {
            ops[0] = rp_next(s, 2u) == 0u ? lnv_filter_blur(rp_float(s, 0.0f, 9.0f)) : lnv_filter_saturate(rp_float(s, 0.0f, 2.0f));
            shadow = rp_point(s, -9.0f, 9.0f, 0.0f, 5.0f);
            ops[1] = lnv_filter_drop_shadow(lnv_vec2(shadow.x, 4.0f), shadow.y, rp_color(s));
            l.filters = ops;
            l.filter_count = 1u + rp_next(s, 2u);
        }
        switch (what) {
        case 1: {
            LnvMat3 m = rp_matrix(s);
            lnv_canvas_push_transform(c, &m);
            break;
        }
        case 2:
            box = rp_rect(s);
            lnv_canvas_push_clip_rounded_rect(c, box, rp_radii(s));
            layer = 1;
            break;
        case 3: {
            LnvCanvasShape shape = rp_shape(s);
            if (shape.kind != LNV_CANVAS_SHAPE_PATH) lnv_canvas_push_clip_rect(c, rp_rect(s));
            else lnv_canvas_push_clip_path(c, shape.path, shape.fill_rule);
            layer = 1;
            break;
        }
        case 4:
            l.blend = rp_next(s, 4u);
            lnv_canvas_push_layer(c, &l);
            layer = 1;
            break;
        case 5:
            w.left = rp_float(s, 0.0f, 30.0f);
            w.top = rp_float(s, 0.0f, 30.0f);
            w.right = rp_float(s, 0.0f, 30.0f);
            w.bottom = rp_next(s, 2u) == 0u ? 0.0f : rp_float(s, 0.0f, 30.0f);
            lnv_canvas_push_edge_fade(c, rp_rect(s), w);
            layer = 2;
            break;
        default:
            l.blend = (k->blend + turns++) % RP_BLENDS;
            k->seen->blends |= 1ull << l.blend;
            lnv_canvas_push_blend_layer(c, &l);
            layer = 1;
            break;
        }
        kinds[depth++] = layer;
        layers += layer;
    }
    while (depth-- > 0) lnv_canvas_pop(c);
    k->seen->turns = turns;
    free(s);
}

typedef struct RpCells {
    RpCase k;
    int only;                  /* -1 = all of them */
    int count;                 /* of rp_draw_stack */
} RpCells;

/* What the i-th drawing of a frame is: strokes, fills, meshes, borders and old functions take turns, so that each frame has several
 * styles of each. The strokes are of all shapes, and those of paths and polylines keep their pieces in a buffer of their own. */
static uint32_t rp_kind(int i) { static const uint32_t kinds[10] = {0u, 5u, 12u, 1u, 8u, 9u, 13u, 2u, 6u, 10u}; return kinds[i % 10]; }

/* Forty drawings, one over the other. */
static void rp_draw_stack(LnvCanvas *c, void *user)
{
    const RpCells *k = (const RpCells *)user;
    RpState *s = (RpState *)calloc(1u, sizeof(RpState));
    int i;
    if (s == NULL) return;
    for (i = 0; i < k->count; ++i) {
        if (k->only >= 0 && k->only != i) continue;
        s->seed = k->k.seed * 40u + (uint32_t)i;
        rp_draw_what(c, s, &k->k, rp_kind(i));
    }
    free(s);
}

/* Twelve cells of 40 x 40, each with a drawing of its own that cannot leave it. */
static void rp_draw_cells(LnvCanvas *c, void *user)
{
    const RpCells *k = (const RpCells *)user;
    RpState *s = (RpState *)calloc(1u, sizeof(RpState));
    int i, n;
    if (s == NULL) return;
    for (i = 0; i < 12; ++i) {
        LnvMat3 m = lnv_mat3_mul(lnv_mat3_translate(40.0f * (float)(i % 4), 40.0f * (float)(i / 4)), lnv_mat3_scale(0.3f, 0.3f));
        LnvCanvasLayer l = lnv_canvas_layer_default();
        LnvInsets w = {4.0f, 0.0f, 9.0f, 6.0f};
        uint32_t with;
        if (k->only >= 0 && k->only != i) continue;
        s->seed = k->k.seed * 12u + (uint32_t)i;
        with = (uint32_t)(i + (int)k->k.seed) % 3u;   /* a blend mode, a fading edge, nothing */
        l.opacity = 0.8f;
        lnv_canvas_push_clip_rect(c, lnv_rect(40.0f * (float)(i % 4), 40.0f * (float)(i / 4), 40.0f, 40.0f));
        lnv_canvas_push_transform(c, &m);
        for (n = 0; n < 3; ++n) {
            if (with == 1u) {   /* four cells of a frame, three modes in each */
                l.blend = (k->k.blend + (uint32_t)(i / 3 * 3 + n)) % RP_BLENDS;
                k->k.seen->blends |= 1ull << l.blend;
                lnv_canvas_push_blend_layer(c, &l);
            }
            if (n == 1 && with == 2u) lnv_canvas_push_edge_fade(c, lnv_rect(2.0f, 2.0f, 36.0f, 36.0f), w);
            rp_draw_what(c, s, &k->k, rp_kind(i * 3 + n));
            if (with == 1u) lnv_canvas_pop(c);
        }
        if (with == 2u) lnv_canvas_pop(c);
        lnv_canvas_pop(c);
        lnv_canvas_pop(c);
    }
    free(s);
}

/* Together and apart are not the same: with which drawing does it begin, and what are the numbers there? Only for the log. */
static void rp_find_first(SfFx *f, RpCells *k, int tolerance)
{
    static unsigned char apart[(size_t)SF_PITCH * SF_H], before[(size_t)SF_PITCH * SF_H];
    const LnvColor8 white = lnv_color8(255, 255, 255, 255);
    int x, y, n;
    memset(before, 255, sizeof(before));
    for (k->count = 1; k->count <= 40; ++k->count) {
        for (k->only = 0; k->only < k->count; ++k->only) {
            f->load = k->only == 0 ? LNV_GPU_LOAD_CLEAR : LNV_GPU_LOAD_LOAD;
            LNV_CHECK_OK(sf_render(f, 1.0f, white, rp_draw_stack, k));
        }
        f->load = LNV_GPU_LOAD_CLEAR;
        sf_read(f);
        memcpy(apart, f->px, sizeof(apart));
        k->only = -1;
        LNV_CHECK_OK(sf_render(f, 1.0f, white, rp_draw_stack, k));
        sf_read(f);
        for (y = 0; y < SF_H; ++y) {
            for (x = 0; x < SF_W; ++x) {
                const unsigned char *a = apart + (size_t)y * SF_PITCH + (size_t)x * 4u, *b = before + (size_t)y * SF_PITCH + (size_t)x * 4u, *t = sf_at(f, x, y);
                for (n = 0; n < 4 && abs((int)a[n] - (int)t[n]) <= tolerance; ++n) { }
                if (n == 4) continue;
                printf("  first with drawing %d (kind %u of rp_draw_what, seed %u), at (%d, %d): apart %d %d %d %d, together %d %d %d %d, before it %d %d %d %d\n",
                       k->count - 1, (unsigned)rp_kind(k->count - 1), (unsigned)(k->k.seed * 40u + (uint32_t)k->count - 1u), x, y, a[0], a[1], a[2], a[3], t[0],
                       t[1], t[2], t[3], b[0], b[1], b[2], b[3]);
                k->count = 40;
                return;
            }
        }
        memcpy(before, apart, sizeof(before));
    }
    printf("  not again\n");
    k->count = 40;
}

/* What is drawn does not depend on what else is drawn in the frame. */
static void run_cells(LnvGpuBackend backend)
{
    if (!sf_has_filters()) return;
    static unsigned char apart[(size_t)SF_PITCH * SF_H], first[(size_t)SF_PITCH * SF_H];
    uint32_t pixels[7 * 5], i;
    RpCells k;
    RpSeen seen = {0u, 0u, 0u};
    SfFx f;
    /* A GPU of Apple can round once more or less when it blends into what the same pass has drawn: seen in 1 component of 12 rounds,
     * and never above, where nothing is covered. */
    int rounds = backend == LNV_GPU_BACKEND_METAL ? 1 : 0, round, b;
    memset(&k, 0, sizeof(k));
    k.k.seen = &seen;
    k.count = 40;
    for (i = 0u; i < 35u; ++i) pixels[i] = 0x80408020u * (i + 1u) | (i % 3u == 0u ? 0xFF000000u : 0u);
    if (!sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    for (i = 0u; i < 2u; ++i) {
        LnvRender2DImageDesc d = lnv_render2d_image_desc_default();
        d.width = 7u;
        d.height = 5u;
        d.pixels = pixels;
        d.flags = i == 0u ? 0u : LNV_RENDER2D_IMAGE_DEDICATED;
        LNV_CHECK_OK(lnv_render2d_image_create(f.r2d, &d, &k.k.image[i]));
    }
    for (round = 0; round < SF_ROUNDS(12, 3); ++round) {
        char what[40];
        memset(apart, 0, sizeof(apart));
        k.k.seed = 31u * (uint32_t)round + 5u;
        k.k.blend = 12u * (uint32_t)round;
        for (k.only = 0; k.only < 12; ++k.only) {
            LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(0, 0, 0, 0), rp_draw_cells, &k));
            sf_read(&f);
            /* A small shape that comes a second time comes out of the atlas (kept.c): one step in 255 is allowed for that, and only that. */
            memcpy(first, f.px, sizeof(first));
            LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(0, 0, 0, 0), rp_draw_cells, &k));
            sf_read(&f);
            sf_expect_near(&f, first, "the second time", 1);
            for (b = 0; b < (int)sizeof(apart); ++b) apart[b] = (unsigned char)(apart[b] + f.px[b]);
        }
        k.only = -1;
        LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(0, 0, 0, 0), rp_draw_cells, &k));
        sf_read(&f);
        snprintf(what, sizeof(what), "round %d, together and apart", round);
        /* Passes of filters that are drawn side by side read their pictures at another place, which can round once differently: 1 component
         * in 12 rounds with D3D11, 4 with a software Vulkan, of 76800 in each. Many are not that. */
        if (sf_expect_near(&f, apart, what, 1)) {
            int y, x, off = 0;
            for (y = 0; y < SF_H; ++y) {
                for (x = 0; x < SF_W * 4; ++x) off += apart[(size_t)y * SF_PITCH + (size_t)x] != f.px[(size_t)y * SF_PITCH + (size_t)x];
            }
            if (off > 16) lnv_test_failf(__FILE__, __LINE__, "%s: %d components are 1 off", what, off);
        }
        /* The same with drawings that cover each other: each into what the ones before have left in the target. */
        for (i = 0u; i < 80u; ++i) {   /* twice, for the same reason */
            k.only = (int)(i % 40u);
            f.load = k.only == 0 ? LNV_GPU_LOAD_CLEAR : LNV_GPU_LOAD_LOAD;
            LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(255, 255, 255, 255), rp_draw_stack, &k));
        }
        f.load = LNV_GPU_LOAD_CLEAR;
        sf_read(&f);
        memcpy(apart, f.px, sizeof(apart));
        k.only = -1;
        LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(255, 255, 255, 255), rp_draw_stack, &k));
        sf_read(&f);
        snprintf(what, sizeof(what), "round %d, one over the other", round);
        if (!sf_expect_near(&f, apart, what, rounds)) rp_find_first(&f, &k, rounds);
    }
    LNV_CHECK_EQ_U64(seen.blends, (1ull << RP_BLENDS) - 1ull);
    LNV_CHECK_EQ_U64(seen.kinds, 0x3767ull);   /* those of rp_kind */
    sf_destroy(&f);
}

static void run_random(LnvGpuBackend backend)
{
    static const LnvGpuFormat formats[2] = {LNV_GPU_FORMAT_RGBA8_UNORM, LNV_GPU_FORMAT_RGBA8_UNORM_SRGB};
    unsigned char *first = (unsigned char *)malloc((size_t)SF_PITCH * SF_H);
    uint32_t pixels[7 * 5];
    RpCase k;
    SfFx f;
    uint32_t i, fmt, fine = 0u;
    const uint32_t programs = SF_ROUNDS(160u, 40u);
    if (first == NULL) return;
    for (i = 0u; i < 35u; ++i) pixels[i] = 0x80408020u * (i + 1u) | (i % 3u == 0u ? 0xFF000000u : 0u);
    for (fmt = 0u; fmt < 2u; ++fmt) {
        RpSeen seen = {0u, 0u, 0u};
        if (!sf_init(&f, backend, formats[fmt])) break;
        memset(&k, 0, sizeof(k));
        k.seen = &seen;
        for (i = 0u; i < 2u; ++i) {
            LnvRender2DImageDesc d = lnv_render2d_image_desc_default();
            d.width = 7u;
            d.height = 5u;
            d.pixels = pixels;
            d.flags = i == 0u ? 0u : LNV_RENDER2D_IMAGE_DEDICATED;
            LNV_CHECK_OK(lnv_render2d_image_create(f.r2d, &d, &k.image[i]));
        }
        for (i = 0u; i < programs; ++i) {
            float scale = i % 3u == 1u ? 1.5f : 1.0f;
            LnvColor8 clear = i % 2u == 0u ? lnv_color8(255, 255, 255, 255) : lnv_color8(0, 0, 0, 0);
            LnvResult r;
            k.seed = 7919u * (i + 1u) + 104729u * fmt;
            k.wild = i % 4u == 3u;
            k.blend += seen.turns;
            r = sf_render(&f, scale, clear, rp_draw, &k);
            if (r != LNV_OK && !(k.wild && (r == LNV_ERR_INVALID_ARGUMENT || r == LNV_ERR_PRECONDITION)) && r != LNV_ERR_LIMIT_EXCEEDED) {
                lnv_test_failf(__FILE__, __LINE__, "program %u/%u: %d %s", (unsigned)fmt, (unsigned)i, (int)r, lnv_context_last_error(f.ctx));
            }
            if (r == LNV_OK) fine++;
            if (i % 8u != 0u && i % 8u != 3u) continue;   /* also some with errors: the rest is drawn */
            sf_read(&f);
            memcpy(first, f.px, (size_t)SF_PITCH * SF_H);
            LNV_CHECK_EQ_INT(sf_render(&f, scale, clear, rp_draw, &k), r);
            sf_read(&f);
            sf_expect_same(&f, first, "the same program again");
        }
        LNV_CHECK_EQ_U64(seen.blends, (1ull << RP_BLENDS) - 1ull);
        LNV_CHECK_EQ_U64(seen.kinds, 0x3FFFull);
        sf_destroy(&f);
    }
    if (fmt == 2u) LNV_CHECK(fine * 320u > 220u * 2u * programs);
    free(first);
}

#define DEFINE_RANDOM_SUITE(name, backend_enum)                                                      \
    static void rp_##name##_programs(void) { run_random(backend_enum); }                             \
    static void rp_##name##_cells(void) { run_cells(backend_enum); }                                 \
    LNV_TEST_SUITE(render2d_random_##name) = {                                                       \
        {"render2d." #name ".style_together", rp_##name##_cells},                                    \
        {"render2d." #name ".style_random", rp_##name##_programs},                                   \
    };                                                                                               \
    LNV_TEST_SUITE_COUNT(render2d_random_##name);

#if defined(LNV_TEST_D3D11)
DEFINE_RANDOM_SUITE(d3d11, LNV_GPU_BACKEND_D3D11)
#endif
#if defined(LNV_TEST_D3D12)
DEFINE_RANDOM_SUITE(d3d12, LNV_GPU_BACKEND_D3D12)
#endif
#if defined(LNV_TEST_VULKAN)
DEFINE_RANDOM_SUITE(vulkan, LNV_GPU_BACKEND_VULKAN)
#endif
#if defined(LNV_TEST_METAL)
DEFINE_RANDOM_SUITE(metal, LNV_GPU_BACKEND_METAL)
#endif
#if defined(LNV_TEST_GLES3)
DEFINE_RANDOM_SUITE(gles3, LNV_GPU_BACKEND_GLES3)
#endif
