/*
 * Lunivect Render2D tests - lnv_canvas_stroke_shape: dashes, trimming, alignment (T6-FX-06, RFC-0029 §5.2).
 * SPDX-License-Identifier: MIT
 *
 * The reference knows nothing of the shader: lnv_path_stroke_to_outline (path_ops.h) turns the line and its dashes into polygons, and
 * their coverage of each pixel is calculated here from areas.
 */
#include "styles_fixture.h"
#if defined(LNV_TEST_RENDER2D_INTERNAL)
#  include "render2d_internal.h"
#endif

#define SK_MAX_POINTS 8192
#define SK_ROWS 16            /* rows of the reference in a pixel */
#define SK_PI 3.14159265358979323846

/* ---- The reference ---------------------------------------------------------------------------- */

typedef struct SkPoly {
    LnvPathVerb verbs[SK_MAX_POINTS + 64];
    LnvVec2 pts[SK_MAX_POINTS];
    uint32_t verb_count, count;
} SkPoly;

static void sk_move(SkPoly *p, double x, double y)
{
    LNV_REQUIRE(p->count < SK_MAX_POINTS && p->verb_count < SK_MAX_POINTS);
    p->verbs[p->verb_count++] = LNV_PATH_MOVE_TO;
    p->pts[p->count++] = lnv_vec2((float)x, (float)y);
}

static void sk_line(SkPoly *p, double x, double y)
{
    sk_move(p, x, y);
    p->verbs[p->verb_count - 1u] = LNV_PATH_LINE_TO;
}

static void sk_close(SkPoly *p)
{
    LNV_REQUIRE(p->verb_count < SK_MAX_POINTS);
    p->verbs[p->verb_count++] = LNV_PATH_CLOSE;
}

/* An arc from angle a0 to a1, in fine steps; the first point only if `start`. */
static void sk_arc(SkPoly *p, double cx, double cy, double r, double a0, double a1, bool start)
{
    int n = (int)ceil(fabs(a1 - a0) / 0.02) + 1, i;
    for (i = start ? 0 : 1; i <= n; ++i) {
        double a = a0 + (a1 - a0) * i / n;
        if (i == 0) sk_move(p, cx + r * cos(a), cy + r * sin(a));
        else sk_line(p, cx + r * cos(a), cy + r * sin(a));
    }
}

/* The middle of the line of a rounded rectangle, clockwise from the left end of the upper side. */
static void sk_rrect(SkPoly *p, double x0, double y0, double x1, double y1, const double r[4])
{
    sk_move(p, x0 + r[0], y0);
    sk_line(p, x1 - r[1], y0);
    if (r[1] > 0.0) sk_arc(p, x1 - r[1], y0 + r[1], r[1], -0.5 * SK_PI, 0.0, false);
    sk_line(p, x1, y1 - r[2]);
    if (r[2] > 0.0) sk_arc(p, x1 - r[2], y1 - r[2], r[2], 0.0, 0.5 * SK_PI, false);
    sk_line(p, x0 + r[3], y1);
    if (r[3] > 0.0) sk_arc(p, x0 + r[3], y1 - r[3], r[3], 0.5 * SK_PI, SK_PI, false);
    sk_line(p, x0, y0 + r[0]);
    if (r[0] > 0.0) sk_arc(p, x0 + r[0], y0 + r[0], r[0], SK_PI, 1.5 * SK_PI, false);
    sk_close(p);
}

typedef struct SkEdge {
    double x0, y0, x1, y1;
    int dir;
} SkEdge;

typedef struct SkCross {
    double x;
    int dir;
} SkCross;

static int sk_by_x(const void *a, const void *b)
{
    double d = ((const SkCross *)a)->x - ((const SkCross *)b)->x;
    return d < 0.0 ? -1 : d > 0.0 ? 1 : 0;
}

/* Add the coverage of the area with a winding number other than 0; `m` maps points to pixels. */
static void sk_cover(float *cov, const LnvPathOwned *path, const LnvMat3 *m)
{
    SkEdge *e = (SkEdge *)malloc(((size_t)path->point_count + 1u) * sizeof(SkEdge));
    SkCross *x = (SkCross *)malloc(((size_t)path->point_count + 1u) * sizeof(SkCross));
    uint32_t n = 0u, v, i = 0u, first = 0u;
    int row, sub;
    LNV_REQUIRE(e != NULL && x != NULL);
    for (v = 0u; v <= path->verb_count; ++v) {
        bool ends = v == path->verb_count || path->verbs[v] == LNV_PATH_MOVE_TO || path->verbs[v] == LNV_PATH_CLOSE;
        LnvVec2 a, b;
        if (ends) {
            if (i <= first) goto next;
            a = lnv_mat3_transform_point(*m, path->points[i - 1u]);   /* back to the beginning */
            b = lnv_mat3_transform_point(*m, path->points[first]);
        } else {
            a = lnv_mat3_transform_point(*m, path->points[i - 1u]);
            b = lnv_mat3_transform_point(*m, path->points[i]);
        }
        e[n].dir = b.y > a.y ? 1 : -1;
        e[n].x0 = b.y > a.y ? a.x : b.x;
        e[n].y0 = b.y > a.y ? a.y : b.y;
        e[n].x1 = b.y > a.y ? b.x : a.x;
        e[n].y1 = b.y > a.y ? b.y : a.y;
        n++;
    next:
        if (ends) first = i;
        if (v < path->verb_count && path->verbs[v] != LNV_PATH_CLOSE) i++;
    }
    for (row = 0; row < SF_H; ++row) {
        for (sub = 0; sub < SK_ROWS; ++sub) {
            double y = row + (sub + 0.5) / SK_ROWS;
            uint32_t k = 0u, j;
            int wind = 0;
            for (j = 0u; j < n; ++j) {
                if (y < e[j].y0 || y >= e[j].y1) continue;
                x[k].x = e[j].x0 + (e[j].x1 - e[j].x0) * (y - e[j].y0) / (e[j].y1 - e[j].y0);
                x[k++].dir = e[j].dir;
            }
            qsort(x, k, sizeof(x[0]), sk_by_x);
            for (j = 0u; j + 1u < k; ++j) {
                double x0 = x[j].x, x1 = x[j + 1u].x;
                int c;
                wind += x[j].dir;
                if (wind == 0 || x1 <= 0.0 || x0 >= SF_W) continue;
                if (x0 < 0.0) x0 = 0.0;
                if (x1 > SF_W) x1 = SF_W;
                for (c = (int)x0; c < SF_W && c < x1; ++c) {
                    double lo = x0 > c ? x0 : c, hi = x1 < c + 1 ? x1 : c + 1;
                    if (hi > lo) cov[row * SF_W + c] += (float)((hi - lo) / SK_ROWS);
                }
            }
        }
    }
    free(e);
    free(x);
}

typedef struct SkCase {
    LnvCanvasShape shape;
    LnvCanvasStroke stroke;
    LnvMat3 transform;
    float scale;
    bool snapping;
    bool old;                  /* lnv_canvas_stroke_path and so on instead of stroke_shape */
    const LnvCanvasCurve *curves;   /* lnv_canvas_stroke_curves instead */
    uint32_t curve_count;
    float exact_area;          /* in pixels; 0 = that of the reference, whose 16 rows in a pixel are few for a thin level line */
    bool dots;                 /* small discs: smoothed by distance, they have 2.5 % more */
    LnvColor8 color;
} SkCase;

static SkCase sk_case(LnvCanvasShape shape, float width)
{
    SkCase k;
    memset(&k, 0, sizeof(k));
    k.shape = shape;
    k.stroke = lnv_canvas_stroke_default(width);
    k.transform = lnv_mat3_identity();
    k.scale = 1.0f;
    k.color = lnv_color8(0, 0, 0, 255);
    return k;
}

/* The same with the functions from before `stroke_shape`. */
static void sk_draw_old(LnvCanvas *c, void *user)
{
    const SkCase *k = (const SkCase *)user;
    const LnvCanvasShape *s = &k->shape;
    const LnvStroke *st = &k->stroke.stroke;
    LnvPaint ink = lnv_paint_solid(k->color);
    lnv_canvas_push_snapping(c, k->snapping);
    lnv_canvas_push_transform(c, &k->transform);
    if (s->kind == LNV_CANVAS_SHAPE_RECT) lnv_canvas_stroke_rect(c, s->rect, st, &ink);
    else if (s->kind == LNV_CANVAS_SHAPE_ROUNDED_RECT) lnv_canvas_stroke_rounded_rect(c, s->rect, s->radii, st, &ink);
    else if (s->kind == LNV_CANVAS_SHAPE_ELLIPSE) lnv_canvas_stroke_ellipse(c, s->rect, st, &ink);
    else if (s->kind == LNV_CANVAS_SHAPE_ARC) lnv_canvas_stroke_arc(c, s->p0, s->radius, s->start_angle, s->sweep_angle, st, &ink);
    else if (s->kind == LNV_CANVAS_SHAPE_LINE) lnv_canvas_stroke_line(c, s->p0, s->p1, st, &ink);
    else if (s->kind == LNV_CANVAS_SHAPE_POLYLINE) lnv_canvas_stroke_polyline(c, s->points, s->point_count, st, &ink);
    else lnv_canvas_stroke_path(c, s->path, st, &ink);
    lnv_canvas_pop(c);
    lnv_canvas_pop(c);
}

static void sk_draw(LnvCanvas *c, void *user)
{
    const SkCase *k = (const SkCase *)user;
    LnvCanvasPaint ink = lnv_canvas_paint_solid(k->color);
    if (k->old) {
        sk_draw_old(c, user);
        return;
    }
    lnv_canvas_push_snapping(c, k->snapping);
    lnv_canvas_push_transform(c, &k->transform);
    if (k->curves != NULL) lnv_canvas_stroke_curves(c, k->curves, k->curve_count);
    else lnv_canvas_stroke_shape(c, &k->shape, &k->stroke, &ink);
    lnv_canvas_pop(c);
    lnv_canvas_pop(c);
}

/* `poly` is the middle of the line. The dashes of it, as an area. */
static void sk_outline(float *cov, const SkCase *k, const SkPoly *poly, double offset)
{
    LnvPathStrokeDesc d;
    LnvPathOwned out = lnv_path_owned_default();
    LnvPathData path;
    LnvMat3 m = lnv_mat3_mul(lnv_mat3_scale(k->scale, k->scale), k->transform);
    LnvResult r;
    memset(&d, 0, sizeof(d));
    d.size = (uint32_t)sizeof(d);
    d.width = k->stroke.stroke.width;
    d.cap = k->stroke.stroke.cap;
    d.join = k->stroke.stroke.join;
    d.miter_limit = k->stroke.stroke.miter_limit;
    d.dashes = k->stroke.dashes;
    d.dash_count = k->stroke.dash_count;
    d.dash_offset = (float)offset;
    d.tolerance = 0.02f;
    memset(&path, 0, sizeof(path));
    path.verbs = poly->verbs;
    path.verb_count = poly->verb_count;
    path.points = poly->pts;
    path.point_count = poly->count;
    r = lnv_path_stroke_to_outline(lnv_default_allocator(), &path, &d, &out);
    if (r != LNV_OK) lnv_test_failf(__FILE__, __LINE__, "the reference failed: %d", (int)r);
    sk_cover(cov, &out, &m);
    lnv_path_owned_free(&out);
}

/* The part of `from` between two lengths, as a line of its own. `from` has one contour of straight pieces. */
static void sk_part(SkPoly *out, const SkPoly *from, double a, double b, bool start)
{
    bool closed = from->verbs[from->verb_count - 1u] == LNV_PATH_CLOSE;
    uint32_t i, n = closed ? from->count : from->count - 1u;
    double s = 0.0;
    for (i = 0u; i < n; ++i) {
        LnvVec2 p = from->pts[i], q = from->pts[(i + 1u) % from->count];
        double len = hypot((double)q.x - p.x, (double)q.y - p.y);
        double lo = a > s ? a : s, hi = b < s + len ? b : s + len;
        if (hi > lo || (a == b && a >= s && a < s + len)) {   /* or a dot */
            if (start) sk_move(out, p.x + (q.x - p.x) * (lo - s) / len, p.y + (q.y - p.y) * (lo - s) / len);
            start = false;
            sk_line(out, p.x + (q.x - p.x) * (hi - s) / len, p.y + (q.y - p.y) * (hi - s) / len);
        }
        s += len;
    }
}

static double sk_length(const SkPoly *p)
{
    LnvPathMeasure *m = NULL;
    LnvPathData path;
    double len;
    memset(&path, 0, sizeof(path));
    path.verbs = p->verbs;
    path.verb_count = p->verb_count;
    path.points = p->pts;
    path.point_count = p->count;
    if (lnv_path_measure_create(lnv_default_allocator(), &path, 0.01f, &m) != LNV_OK) return 1.0;
    len = (double)lnv_path_measure_length(m);
    lnv_path_measure_destroy(m);
    return len;
}

/* A closed line that is drawn before and behind its beginning goes on there: one dash with a corner in it. path_ops.h begins and
 * ends it with caps, so the dashes are cut here. False if there is no such dash. */
static bool sk_outline_joined(float *cov, const SkCase *k, const SkPoly *p)
{
    SkPoly *q = (SkPoly *)malloc(sizeof(SkPoly));
    SkCase solid = *k;
    double total = sk_length(p), period = 0.0, at, first = -1.0;
    uint32_t i, n = k->stroke.dash_count;
    int pass;
    bool res = false;
    if (q == NULL) return false;
    q->count = q->verb_count = 0u;
    for (i = 0u; i < n; ++i) period += (double)k->stroke.dashes[i];
    for (pass = 0; pass < 2 && n > 0u && (n & 1u) == 0u; ++pass) {   /* first look whether there is one, then draw */
        at = -fmod(fmod((double)k->stroke.dash_offset, period) + period, period);
        for (i = 0u; at < total; i = (i + 1u) % n) {
            double len = (double)k->stroke.dashes[i], a = at > 0.0 ? at : 0.0, b = at + len < total ? at + len : total;
            at += len;
            /* A dot has no length; any other dash that has none is what rounding leaves at the end. */
            if ((i & 1u) != 0u || (len > 0.0 ? b - a < 1e-3 : b < a || a <= 0.0)) continue;
            if (pass == 0) {
                if (a <= 0.0) first = b;
                if (b >= total && first >= 0.0) res = true;
            } else if (a > 0.0) {
                sk_part(q, p, a, b, true);
                if (b >= total) sk_part(q, p, 0.0, first, false);
            }
        }
        if (!res) break;
    }
    if (res) {
        solid.stroke.dash_count = 0u;
        sk_outline(cov, &solid, q, 0.0);
    }
    free(q);
    return res;
}

typedef struct SkDiff {
    float max;
    int x, y;
    int over;                  /* pixels that differ by more than 0.13 */
    float area, ref_area;
    float want, got;           /* where the difference is largest */
} SkDiff;

static SkDiff sk_diff(const SfFx *f, const float *cov)
{
    SkDiff d;
    int x, y;
    memset(&d, 0, sizeof(d));
    for (y = 0; y < SF_H; ++y) {
        for (x = 0; x < SF_W; ++x) {
            float want = cov[y * SF_W + x] > 1.0f ? 1.0f : cov[y * SF_W + x], got = 1.0f - (float)sf_at(f, x, y)[0] / 255.0f;
            float e = fabsf(want - got);
            d.area += got;
            d.ref_area += want;
            if (e > 0.13f) d.over++;
            if (e > d.max) {
                d.max = e;
                d.x = x;
                d.y = y;
                d.want = want;
                d.got = got;
            }
        }
    }
    return d;
}

/* Edges that are not along the pixels are smoothed by distance, not by area, so that single pixels differ. */
static void sk_expect(SfFx *f, SkCase *k, const float *cov, const char *what, float max, int over)
{
    SkDiff d;
    LnvResult r = sf_render(f, k->scale, lnv_color8(255, 255, 255, 255), sk_draw, k);
    if (r != LNV_OK) {
        lnv_test_failf(__FILE__, __LINE__, "%s: %d %s", what, (int)r, lnv_context_last_error(f->ctx));
        return;
    }
    sf_read(f);
    d = sk_diff(f, cov);
    if (k->exact_area > 0.0f) d.ref_area = k->exact_area;
    if (d.max > max || d.over > over || fabsf(d.area - d.ref_area) > (k->dots ? 0.032f : 0.022f) * d.ref_area + 1.0f || d.ref_area < 4.0f) {
        lnv_test_failf(__FILE__, __LINE__, "%s: %.3f instead of %.3f at (%d, %d), %d pixels off by more than 0.13, area %.1f instead of %.1f", what,
                       (double)d.got, (double)d.want, d.x, d.y, d.over, (double)d.area, (double)d.ref_area);
    }
}

static void sk_check(SfFx *f, SkCase *k, const SkPoly *poly, const char *what, float max, int over)
{
    float *cov = (float *)calloc((size_t)SF_W * SF_H, sizeof(float));
    LNV_REQUIRE(cov != NULL);
    if (poly->verbs[poly->verb_count - 1u] != LNV_PATH_CLOSE || !sk_outline_joined(cov, k, poly)) {
        sk_outline(cov, k, poly, k->stroke.dash_offset);
    }
    sk_expect(f, k, cov, what, max, over);
    free(cov);
}

static const char *const sk_caps[3] = {"butt", "round", "square"};
static const char *const sk_joins[3] = {"round", "miter", "bevel"};

/* ---- Cases ------------------------------------------------------------------------------------- */

static void run_stroke_lines(LnvGpuBackend backend)
{
    static const float dash[4] = {13.0f, 7.0f, 3.0f, 9.0f}, odd[3] = {10.0f, 5.0f, 2.0f}, dots[2] = {0.0f, 11.0f};
    static const float ends[4][4] = {{12.0f, 20.0f, 148.0f, 20.0f}, {140.0f, 100.0f, 9.0f, 31.0f}, {30.0f, 110.0f, 30.0f, 12.0f}, {20.3f, 15.7f, 111.2f, 104.9f}};
    SfFx f;
    int line, cap, n;
    SkPoly *p = (SkPoly *)malloc(sizeof(SkPoly));
    if (p == NULL || !sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) { free(p); return; }
    for (line = 0; line < 4; ++line) {
        for (cap = 0; cap < 3; ++cap) {
            for (n = 0; n < 4; ++n) {
                char what[80];
                SkCase k = sk_case(lnv_canvas_shape_line(lnv_vec2(ends[line][0], ends[line][1]), lnv_vec2(ends[line][2], ends[line][3])), 6.0f);
                k.stroke.stroke.cap = (LnvStrokeCap)cap;
                k.stroke.dashes = n == 1 ? odd : n == 2 ? dots : dash;
                k.stroke.dash_count = n == 1 ? 3u : n == 2 ? 2u : 4u;
                k.stroke.dash_offset = n == 0 ? 0.0f : n == 1 ? 4.0f : n == 2 ? -3.0f : 1234.5f;
                if (n == 2 && cap == 0) continue;   /* a dash without length and caps is nothing */
                p->count = p->verb_count = 0u;
                sk_move(p, ends[line][0], ends[line][1]);
                sk_line(p, ends[line][2], ends[line][3]);
                snprintf(what, sizeof(what), "line %d, %s, dashes %d", line, sk_caps[cap], n);
                sk_check(&f, &k, p, what, 0.22f, 12);
                k.scale = 1.5f;
                k.transform = lnv_mat3_scale(0.6f, 0.6f);
                sk_check(&f, &k, p, what, 0.22f, 12);
            }
        }
    }
    sf_destroy(&f);
    free(p);
}

/* LNV_CANVAS_STROKE_FIT_DASHES: on a closed shape the pattern is as much longer or shorter as is needed for a whole number of them. */
static void sk_expect_fitted(SfFx *f, SkPoly *p)
{
    static const LnvVec2 ring[4] = {{20.0f, 15.0f}, {140.0f, 30.0f}, {110.0f, 105.0f}, {35.0f, 85.0f}};
    static const float dash[2] = {17.0f, 11.0f};
    static const double round[4] = {20.0, 20.0, 20.0, 20.0};
    int shape, n;
    for (shape = 0; shape < 3; ++shape) {
        for (n = 0; n < 4; ++n) {
            float *cov = (float *)calloc((size_t)SF_W * SF_H, sizeof(float)), fitted[2];
            SkCase k = sk_case(lnv_canvas_shape_polyline(ring, 4u, true), 5.0f), want;
            double total, factor;
            char what[48];
            LNV_REQUIRE(cov != NULL);
            p->count = p->verb_count = 0u;
            if (shape == 0) {
                sk_move(p, ring[0].x, ring[0].y);
                sk_line(p, ring[1].x, ring[1].y);
                sk_line(p, ring[2].x, ring[2].y);
                sk_line(p, ring[3].x, ring[3].y);
                sk_close(p);
            } else if (shape == 1) {
                k.shape = lnv_canvas_shape_rounded_rect(lnv_rect(20.0f, 18.0f, 116.0f, 74.0f), lnv_corner_radii(20.0f));
                sk_rrect(p, 20.0, 18.0, 136.0, 92.0, round);
            } else {
                k.shape = lnv_canvas_shape_ellipse(lnv_rect(30.0f, 10.0f, 100.0f, 100.0f));
                sk_arc(p, 80.0, 60.0, 50.0, 0.0, 2.0 * SK_PI, true);
                sk_close(p);
            }
            if (n == 3) k.scale = 1.2f, k.transform = lnv_mat3_scale(0.8f, 0.8f);
            k.stroke.flags = LNV_CANVAS_STROKE_FIT_DASHES;
            k.stroke.dashes = dash;
            k.stroke.dash_count = 2u;
            k.stroke.dash_offset = 9.7f * (float)n;
            total = sk_length(p);
            factor = total / (floor(total / 28.0 + 0.5) * 28.0);
            LNV_CHECK(fabs(factor - 1.0) > 0.002);   /* there is something to see */
            want = k;
            fitted[0] = (float)(17.0 * factor);
            fitted[1] = (float)(11.0 * factor);
            want.stroke.dashes = fitted;
            want.stroke.dash_offset = (float)(9.7 * n * factor);
            if (!sk_outline_joined(cov, &want, p)) sk_outline(cov, &want, p, want.stroke.dash_offset);
            snprintf(what, sizeof(what), "fitted, shape %d, offset %d", shape, n);
            sk_expect(f, &k, cov, what, 0.42f, 14);
            free(cov);
        }
    }
}

static void run_stroke_corners(LnvGpuBackend backend)
{
    static const LnvVec2 zig[5] = {{14.0f, 20.0f}, {70.0f, 95.0f}, {84.0f, 22.0f}, {146.0f, 88.0f}, {146.0f, 14.0f}};
    static const LnvVec2 ring[4] = {{20.0f, 15.0f}, {140.0f, 30.0f}, {110.0f, 105.0f}, {35.0f, 85.0f}};
    static const float dash[2] = {17.0f, 11.0f};
    SfFx f;
    int closed, cap, join, n;
    uint32_t i;
    SkPoly *p = (SkPoly *)malloc(sizeof(SkPoly));
    if (p == NULL || !sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) { free(p); return; }
    for (closed = 0; closed < 2; ++closed) {
        const LnvVec2 *pts = closed ? ring : zig;
        uint32_t count = closed ? 4u : 5u;
        p->count = p->verb_count = 0u;
        for (i = 0u; i < count; ++i) (i == 0u ? sk_move : sk_line)(p, pts[i].x, pts[i].y);
        if (closed) sk_close(p);
        for (cap = 0; cap < 3; ++cap) {
            for (join = 0; join < 3; ++join) {
                for (n = 0; n < 5; ++n) {
                    char what[96];
                    SkCase k = sk_case(lnv_canvas_shape_polyline(pts, count, closed != 0), 8.0f);
                    k.stroke.stroke.cap = (LnvStrokeCap)cap;
                    k.stroke.stroke.join = (LnvStrokeJoin)join;
                    k.stroke.dashes = dash;
                    k.stroke.dash_count = 2u;
                    k.stroke.dash_offset = 5.3f * (float)n;
                    snprintf(what, sizeof(what), "%s, %s, %s, offset %d", closed ? "ring" : "zigzag", sk_caps[cap], sk_joins[join], n);
                    sk_check(&f, &k, p, what, 0.42f, 12);
                }
            }
        }
    }
    sk_expect_fitted(&f, p);
    sf_destroy(&f);
    free(p);
}

static void run_stroke_rects(LnvGpuBackend backend)
{
    static const float dash[2] = {12.0f, 8.0f};
    static const LnvCornerRadii radii[4] = {{0.0f, 0.0f, 0.0f, 0.0f}, {20.0f, 20.0f, 20.0f, 20.0f}, {30.0f, 0.0f, 12.0f, 5.0f}, {37.0f, 37.0f, 37.0f, 37.0f}};
    SfFx f;
    int shape, align, cap, n;
    SkPoly *p = (SkPoly *)malloc(sizeof(SkPoly));
    if (p == NULL || !sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) { free(p); return; }
    for (shape = 0; shape < 4; ++shape) {
        for (align = 0; align < 3; ++align) {
            for (cap = 0; cap < 3; ++cap) {
                for (n = 0; n < 4; ++n) {
                    char what[96];
                    double in = align == 0 ? 0.0 : align == 1 ? 3.0 : -3.0, r[4];
                    SkCase k = sk_case(lnv_canvas_shape_rounded_rect(lnv_rect(20.0f, 18.0f, 116.0f, 74.0f), radii[shape]), 6.0f);
                    if (shape == 0) k.shape = lnv_canvas_shape_rect(k.shape.rect);
                    r[0] = radii[shape].top_left > 0.0f ? radii[shape].top_left - in : 0.0;
                    r[1] = radii[shape].top_right > 0.0f ? radii[shape].top_right - in : 0.0;
                    r[2] = radii[shape].bottom_right > 0.0f ? radii[shape].bottom_right - in : 0.0;
                    r[3] = radii[shape].bottom_left > 0.0f ? radii[shape].bottom_left - in : 0.0;
                    p->count = p->verb_count = 0u;
                    sk_rrect(p, 20.0 + in, 18.0 + in, 136.0 - in, 92.0 - in, r);
                    k.stroke.stroke.align = (LnvStrokeAlign)align;
                    k.stroke.stroke.cap = (LnvStrokeCap)cap;
                    k.stroke.dashes = dash;
                    k.stroke.dash_count = 2u;
                    k.stroke.dash_offset = 6.1f * (float)n;
                    k.snapping = n == 1;
                    snprintf(what, sizeof(what), "rect %d, align %d, %s, offset %d", shape, align, sk_caps[cap], n);
                    /* Square ends follow the round corners. */
                    sk_check(&f, &k, p, what, cap == 2 && shape > 0 ? 1.01f : 0.37f, cap == 2 && shape > 0 ? 60 : 14);
                }
            }
        }
    }
    sf_destroy(&f);
    free(p);
}

static void run_stroke_curves(LnvGpuBackend backend)
{
    static const float dash[2] = {9.0f, 6.0f};
    static const LnvPathVerb verbs[3] = {LNV_PATH_MOVE_TO, LNV_PATH_CUBIC_TO, LNV_PATH_CUBIC_TO};
    static const LnvVec2 pts[7] = {{12.0f, 60.0f}, {40.0f, -10.0f}, {60.0f, 150.0f}, {90.0f, 60.0f}, {105.0f, 15.0f}, {140.0f, 30.0f}, {146.0f, 104.0f}};
    SfFx f;
    int cap, i;
    SkPoly *p = (SkPoly *)malloc(sizeof(SkPoly));
    LnvPathData path;
    if (p == NULL || !sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) { free(p); return; }
    memset(&path, 0, sizeof(path));
    path.verbs = verbs;
    path.verb_count = 3u;
    path.points = pts;
    path.point_count = 7u;
    for (cap = 0; cap < 2; ++cap) {   /* square ends follow a curve: another shape */
        SkCase k = sk_case(lnv_canvas_shape_ellipse(lnv_rect(30.0f, 10.0f, 100.0f, 100.0f)), 5.0f);
        k.stroke.stroke.cap = (LnvStrokeCap)cap;
        k.stroke.stroke.join = LNV_STROKE_JOIN_ROUND;
        k.stroke.dashes = dash;
        k.stroke.dash_count = 2u;
        k.stroke.dash_offset = 2.0f;
        p->count = p->verb_count = 0u;
        sk_arc(p, 80.0, 60.0, 50.0, 0.0, 2.0 * SK_PI, true);
        sk_close(p);
        sk_check(&f, &k, p, cap ? "circle, round" : "circle, butt", 0.20f, 14);
        k.shape = lnv_canvas_shape_arc(lnv_vec2(80.0f, 60.0f), 42.0f, 0.7f, -3.9f);
        p->count = p->verb_count = 0u;
        sk_arc(p, 80.0, 60.0, 42.0, 0.7, 0.7 - 3.9, true);
        sk_check(&f, &k, p, cap ? "arc, round" : "arc, butt", 0.20f, 14);
        k.shape = lnv_canvas_shape_ellipse(lnv_rect(12.0f, 30.0f, 136.0f, 62.0f));
        p->count = p->verb_count = 0u;
        for (i = 0; i < 700; ++i) {
            double a = 2.0 * SK_PI * i / 700.0;
            (i == 0 ? sk_move : sk_line)(p, 80.0 + 68.0 * cos(a), 61.0 + 31.0 * sin(a));
        }
        sk_close(p);
        sk_check(&f, &k, p, cap ? "ellipse, round" : "ellipse, butt", 0.36f, 40);
        k.shape = lnv_canvas_shape_path(&path);
        p->count = p->verb_count = 0u;
        for (i = 0; i <= 800; ++i) {
            const LnvVec2 *q = pts + (i <= 400 ? 0 : 3);
            double t = (i <= 400 ? i : i - 400) / 400.0, u = 1.0 - t;
            double b0 = u * u * u, b1 = 3.0 * u * u * t, b2 = 3.0 * u * t * t, b3 = t * t * t;
            (i == 0 ? sk_move : sk_line)(p, b0 * q[0].x + b1 * q[1].x + b2 * q[2].x + b3 * q[3].x, b0 * q[0].y + b1 * q[1].y + b2 * q[2].y + b3 * q[3].y);
        }
        sk_check(&f, &k, p, cap ? "path, round" : "path, butt", 0.36f, 40);
    }
    sf_destroy(&f);
    free(p);
}

/* Dots, dashes without a length, that go along a curve in small steps: none is ever lost where two straight pieces of it meet. */
static void run_stroke_dots(LnvGpuBackend backend)
{
    static const float dashes[4] = {9.0f, 6.0f, 0.0f, 6.0f}, dots[2] = {0.0f, 7.5f};
    static const LnvPathVerb verbs[4] = {LNV_PATH_MOVE_TO, LNV_PATH_CUBIC_TO, LNV_PATH_CUBIC_TO, LNV_PATH_CLOSE};
    static const LnvVec2 pts[7] = {{80.0f, 104.0f}, {8.0f, 60.0f}, {36.0f, -8.0f}, {80.0f, 40.0f}, {124.0f, -8.0f}, {152.0f, 60.0f}, {80.0f, 104.0f}};
    SkPoly *p = (SkPoly *)malloc(sizeof(SkPoly));
    LnvPathData path;
    SfFx f;
    int i;
    if (p == NULL || !sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) { free(p); return; }
    memset(&path, 0, sizeof(path));
    path.verbs = verbs;
    path.verb_count = 4u;
    path.points = pts;
    path.point_count = 7u;
    p->count = p->verb_count = 0u;
    for (i = 0; i <= 799; ++i) {
        const LnvVec2 *q = pts + (i <= 400 ? 0 : 3);
        double t = (i <= 400 ? i : i - 400) / 400.0, u = 1.0 - t;
        double b0 = u * u * u, b1 = 3.0 * u * u * t, b2 = 3.0 * u * t * t, b3 = t * t * t;
        (i == 0 ? sk_move : sk_line)(p, b0 * q[0].x + b1 * q[1].x + b2 * q[2].x + b3 * q[3].x, b0 * q[0].y + b1 * q[1].y + b2 * q[2].y + b3 * q[3].y);
    }
    sk_close(p);
    for (i = 0; i < 60; ++i) {
        char what[48];
        double end;
        SkCase k = sk_case(lnv_canvas_shape_path(&path), i % 2 == 0 ? 5.0f : 4.0f);
        k.stroke.stroke.cap = LNV_STROKE_CAP_ROUND;
        k.stroke.stroke.join = LNV_STROKE_JOIN_ROUND;
        k.stroke.dashes = i % 2 == 0 ? dots : dashes;
        k.stroke.dash_count = i % 2 == 0 ? 2u : 4u;
        k.stroke.dash_offset = 0.26f * (float)i;
        k.dots = true;
        end = fmod(sk_length(p) + (double)k.stroke.dash_offset, i % 2 == 0 ? 7.5 : 21.0);
        if (end < 0.6 || (i % 2 == 1 && fabs(end - 15.0) < 0.6)) continue;   /* it depends on rounding whether the last dot is before the end */
        snprintf(what, sizeof(what), "dots, step %d", i);
        sk_check(&f, &k, p, what, 0.46f, 60);
    }
    sf_destroy(&f);
    free(p);
}

/* ---- Tips, corners and ends -------------------------------------------------------------------- */

/* Wide lines have a tip at each sharp corner, 1.41 times as far out as the line is wide. */
static void run_stroke_tips(LnvGpuBackend backend)
{
    static const float nothing[2] = {0.0f, 10.0f}, one[2] = {131.0f, 19.0f};   /* the corner is in a dash */
    static const LnvVec2 two[2][2] = {{{40.0f, 50.0f}, {110.0f, 70.0f}}, {{40.0f, 50.5f}, {110.0f, 50.5f}}};
    static const LnvPathVerb closed[3] = {LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE};
    static const double sharp[4] = {0.0, 0.0, 0.0, 0.0};
    SkPoly *p = (SkPoly *)malloc(sizeof(SkPoly));
    LnvVec2 chart[80];
    LnvPathData path;
    uint32_t seed = 7u;
    SfFx f;
    int i, n;
    if (p == NULL || !sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) { free(p); return; }
    for (i = 0; i < 12; ++i) {
        char what[64];
        SkCase k = sk_case(lnv_canvas_shape_rect(lnv_rect(35.0f, 30.0f, 90.0f, 60.0f)), 4.0f + 4.0f * (float)i);
        k.stroke.dashes = one;
        k.stroke.dash_count = 2u;
        if (i % 2 != 0) k.transform = lnv_mat3_mul(lnv_mat3_translate(40.0f, -20.0f), lnv_mat3_rotate(0.45f));
        p->count = p->verb_count = 0u;
        sk_rrect(p, 35.0, 30.0, 125.0, 90.0, sharp);
        snprintf(what, sizeof(what), "a rectangle, %g wide", (double)k.stroke.stroke.width);
        sk_check(&f, &k, p, what, 0.40f, 20);
    }
    {   /* only gaps: nothing */
        SkCase k = sk_case(lnv_canvas_shape_rect(lnv_rect(35.0f, 30.0f, 90.0f, 60.0f)), 6.0f);
        int x, y, drawn = 0;
        k.stroke.dashes = nothing;
        k.stroke.dash_count = 2u;
        LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(255, 255, 255, 255), sk_draw, &k));
        sf_read(&f);
        for (y = 0; y < SF_H; ++y) for (x = 0; x < SF_W; ++x) drawn += sf_at(&f, x, y)[0] != 255;
        LNV_CHECK_EQ_INT(drawn, 0);
    }
    for (n = 0; n < 2; ++n) {   /* there and back again: both ends are corners. Once exactly through the middle of pixels */
        SkCase k;
        memset(&path, 0, sizeof(path));
        path.verbs = closed;
        path.verb_count = 3u;
        path.points = two[n];
        path.point_count = 2u;
        k = sk_case(lnv_canvas_shape_path(&path), 24.0f);
        k.stroke.stroke.join = LNV_STROKE_JOIN_ROUND;
        p->count = p->verb_count = 0u;
        sk_move(p, two[n][0].x, two[n][0].y);
        sk_line(p, two[n][1].x, two[n][1].y);
        sk_close(p);
        sk_check(&f, &k, p, n == 0 ? "there and back" : "there and back, level", 0.35f, 30);
    }
    for (n = 0; n < 2; ++n) {   /* an arc that is nearly a circle: its round ends reach over the middle of the gap */
        SkCase k = sk_case(lnv_canvas_shape_arc(lnv_vec2(80.0f, 60.0f), 40.0f, 0.3f, 6.2f), 14.0f);
        k.stroke.stroke.cap = LNV_STROKE_CAP_ROUND;
        p->count = p->verb_count = 0u;
        if (n == 0) {
            k.stroke.trim_end = 0.5f;
            sk_arc(p, 80.0, 60.0, 40.0, 0.3, 3.4, true);
        } else {
            k.stroke.trim_start = 0.5f;
            sk_arc(p, 80.0, 60.0, 40.0, 3.4, 6.5, true);
        }
        sk_check(&f, &k, p, n == 0 ? "the beginning of an arc" : "the end of an arc", 0.22f, 30);
    }
    {   /* trimming goes on from contour to contour: 100 and 50 long, drawn from 75 to 135 */
        static const LnvPathVerb verbs[4] = {LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO};
        static const LnvVec2 pts[4] = {{10.0f, 30.0f}, {110.0f, 30.0f}, {10.0f, 70.0f}, {60.0f, 70.0f}};
        SkCase k;
        memset(&path, 0, sizeof(path));
        path.verbs = verbs;
        path.verb_count = 4u;
        path.points = pts;
        path.point_count = 4u;
        k = sk_case(lnv_canvas_shape_path(&path), 8.0f);
        k.stroke.trim_start = 0.5f;
        k.stroke.trim_end = 0.9f;
        p->count = p->verb_count = 0u;
        sk_move(p, 85.0, 30.0);
        sk_line(p, 110.0, 30.0);
        sk_move(p, 10.0, 70.0);
        sk_line(p, 45.0, 70.0);
        sk_check(&f, &k, p, "two contours, trimmed", 0.05f, 4);
    }
    for (n = 0; n < 9; ++n) {   /* pieces that are shorter than the line is wide */
        char what[64];
        uint32_t count = n < 3 ? 70u : 35u;
        SkCase k = sk_case(lnv_canvas_shape_polyline(chart, count, false), n < 3 ? 6.0f : n < 6 ? 5.0f : 9.0f);
        p->count = p->verb_count = 0u;
        for (i = 0; i < (int)count; ++i) {
            seed = seed * 1664525u + 1013904223u;
            chart[i] = lnv_vec2(10.0f + (n < 3 ? 2.0f : 4.0f) * (float)i, 60.0f + 25.0f * sinf(0.09f * (float)i) + (float)(seed >> 24) / 256.0f * 24.0f - 12.0f);
            (i == 0 ? sk_move : sk_line)(p, chart[i].x, chart[i].y);
        }
        k.stroke.stroke.join = (LnvStrokeJoin)(n % 3);
        snprintf(what, sizeof(what), "a chart, %s, %d", sk_joins[n % 3], n / 3);
        sk_check(&f, &k, p, what, 0.55f, 220);
    }
    for (n = 0; n < 24; ++n) {   /* round ends beside the beginning of a curve whose pieces are short */
        static const float dash[2] = {11.0f, 23.0f};
        char what[64];
        SkCase k = sk_case(lnv_canvas_shape_ellipse(lnv_rect(20.0f, 20.0f, 120.0f, 80.0f)), 12.0f);
        k.stroke.stroke.cap = LNV_STROKE_CAP_ROUND;
        k.stroke.stroke.join = LNV_STROKE_JOIN_ROUND;
        k.stroke.dashes = dash;
        k.stroke.dash_count = 2u;
        k.stroke.dash_offset = 1.45f * (float)n;
        p->count = p->verb_count = 0u;
        for (i = 0; i < 700; ++i) {
            double a = 2.0 * SK_PI * i / 700.0;
            (i == 0 ? sk_move : sk_line)(p, 80.0 + 60.0 * cos(a), 60.0 + 40.0 * sin(a));
        }
        sk_close(p);
        snprintf(what, sizeof(what), "ends on an ellipse, step %d", n);
        sk_check(&f, &k, p, what, 0.45f, 60);
    }
    for (n = 0; n < 24; ++n) {   /* round ends that meet in the gap over the beginning, longer than one piece of the curve */
        static const float dash[2] = {18.0f, 18.3f};
        char what[64];
        SkCase k = sk_case(lnv_canvas_shape_ellipse(lnv_rect(37.0f, 14.0f, 86.0f, 92.0f)), 22.0f);
        k.stroke.stroke.cap = LNV_STROKE_CAP_ROUND;
        k.stroke.stroke.join = LNV_STROKE_JOIN_ROUND;
        k.stroke.dashes = dash;
        k.stroke.dash_count = 2u;
        k.stroke.dash_offset = 1.51f * (float)n;
        p->count = p->verb_count = 0u;
        for (i = 0; i < 700; ++i) {
            double a = 2.0 * SK_PI * i / 700.0;
            (i == 0 ? sk_move : sk_line)(p, 80.0 + 43.0 * cos(a), 60.0 + 46.0 * sin(a));
        }
        sk_close(p);
        snprintf(what, sizeof(what), "ends that meet, step %d", n);
        sk_check(&f, &k, p, what, 0.46f, 80);
    }
    sf_destroy(&f);
    free(p);
}

/* ---- Ellipses ----------------------------------------------------------------------------------- */

/* How far a point is from the edge of an ellipse with half axes a and b around 0; negative inside. The nearest point of the edge is
 * (a a x / (t + a a), b b y / (t + b b)), and t is found by halving. */
static double sk_ellipse_distance(double x, double y, double a, double b)
{
    double lo, hi, t = 0.0, u, v;
    int i;
    x = fabs(x);
    y = fabs(y);
    if (x < 1e-9) x = 1e-9;
    if (y < 1e-9) y = 1e-9;
    lo = -(a < b ? a * a : b * b);
    hi = hypot(a * x, b * y);
    for (i = 0; i < 48; ++i) {
        t = 0.5 * (lo + hi);
        u = a * x / (t + a * a);
        v = b * y / (t + b * b);
        if (u * u + v * v > 1.0) lo = t;
        else hi = t;
    }
    u = a * a * x / (t + a * a);
    v = b * b * y / (t + b * b);
    return hypot(x - u, y - v) * (x * x / (a * a) + y * y / (b * b) < 1.0 ? -1.0 : 1.0);
}

static void sk_draw_in_clip(LnvCanvas *c, void *user)
{
    lnv_canvas_push_clip_rounded_rect(c, lnv_rect(-20.0f, -20.0f, 200.0f, 160.0f), lnv_corner_radii(12.0f));
    sk_draw(c, user);
    lnv_canvas_pop(c);
}

static void sk_draw_deep(LnvCanvas *c, void *user)
{
    const LnvCanvasLayer l = lnv_canvas_layer_default();
    uint32_t i;
    for (i = 0u; i < LNV_CANVAS_MAX_LAYER_DEPTH; ++i) lnv_canvas_push_layer(c, &l);
    sk_draw_in_clip(c, user);
    for (i = 0u; i < LNV_CANVAS_MAX_LAYER_DEPTH; ++i) lnv_canvas_pop(c);
}

/* Flat ones, too, with lines that are wider than their ends are round. INSIDE never comes out of the shape. */
static void run_stroke_ellipses(LnvGpuBackend backend)
{
    static const float cases[8][3] = {{140, 12, 10}, {140, 12, 40}, {120, 30, 14}, {100, 64, 10}, {30, 104, 20}, {90, 90, 30}, {90, 90, 100}, {60, 5, 3}};
    static const float whole[2] = {5000.0f, 1.0f};
    static const char *const names[3] = {"center", "inside", "outside"};
    float *cov = (float *)malloc((size_t)SF_W * SF_H * sizeof(float));
    unsigned char *seen = (unsigned char *)malloc((size_t)SF_PITCH * SF_H);
    SfFx f;
    int i, align, m, x, y, s;
    LNV_REQUIRE(cov != NULL && seen != NULL);
    if (!sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) { free(cov); free(seen); return; }
    for (i = 0; i < 8; ++i) {
        for (align = 0; align < 3; ++align) {
            const double a = 0.5 * cases[i][0], b = 0.5 * cases[i][1], w = cases[i][2];
            const double lo = align == LNV_STROKE_INSIDE ? -w : align == LNV_STROKE_OUTSIDE ? 0.0 : -0.5 * w;
            const LnvRect r = lnv_rect((float)-a, (float)-b, cases[i][0], cases[i][1]);
            const bool sharp = b * b < a;
            for (m = 0; m < 2; ++m) {
                const double angle = 0.4 * m, ca = cos(angle), sa = sin(angle);
                SkCase k = sk_case(lnv_canvas_shape_ellipse(r), cases[i][2]);
                char what[80];
                SkDiff d;
                if (align != LNV_STROKE_INSIDE && w > 20.0) continue;   /* off the canvas */
                k.stroke.stroke.align = (LnvStrokeAlign)align;
                k.stroke.dashes = whole;                                 /* one dash that is longer than the line: a circle is not passed on */
                k.stroke.dash_count = 2u;
                k.transform = lnv_mat3_mul(lnv_mat3_translate(80.0f, 60.0f), lnv_mat3_rotate((float)angle));
                k.snapping = m == 0;                                     /* as it is without lnv_canvas_push_snapping; nothing to an ellipse */
                for (y = 0; y < SF_H; ++y) {
                    for (x = 0; x < SF_W; ++x) {
                        int n = 0;
                        for (s = 0; s < 16; ++s) {
                            double px = x + (s % 4 + 0.5) / 4.0 - 80.0, py = y + (s / 4 + 0.5) / 4.0 - 60.0;   /* the inverse turns back */
                            double away = sk_ellipse_distance(px * ca + py * sa, py * ca - px * sa, a, b);
                            n += away >= lo && away <= lo + w;
                        }
                        cov[y * SF_W + x] = (float)n / 16.0f;
                    }
                }
                snprintf(what, sizeof(what), "ellipse %d, %s, %s", i, names[align], m ? "turned" : "upright");
                LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(255, 255, 255, 255), sk_draw, &k));
                sf_read(&f);
                d = sk_diff(&f, cov);
                /* Two of them are round with a radius below a pixel at their ends; and a clip smooths along its own normals. */
                if (d.max > (sharp ? 0.62f : 0.41f) || d.over > (sharp ? 200 : 120) || fabsf(d.area - d.ref_area) > (sharp ? 0.04f : 0.012f) * d.ref_area) {
                    lnv_test_failf(__FILE__, __LINE__, "%s: off by %.3f at (%d, %d), %d pixels by more than 0.13, area %.1f instead of %.1f", what,
                                   (double)d.max, d.x, d.y, d.over, (double)d.area, (double)d.ref_area);
                }
                memcpy(seen, f.px, (size_t)SF_PITCH * SF_H);
                LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(255, 255, 255, 255), sk_draw_in_clip, &k));   /* that clip and one inside of it */
                sf_read(&f);
                (void)sf_expect_near(&f, seen, what, 4);
                k.stroke.stroke.cap = LNV_STROKE_CAP_ROUND;              /* a line that draws itself does not jump at its end */
                k.stroke.trim_end = 0.9999f;
                LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(255, 255, 255, 255), sk_draw, &k));
                sf_read(&f);
                memcpy(seen, f.px, (size_t)SF_PITCH * SF_H);
                k.stroke.trim_end = 1.0f;
                k.stroke.dash_count = 0u;
                LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(255, 255, 255, 255), sk_draw, &k));
                sf_read(&f);
                /* A line that covers all of it is drawn once when it is whole; before, its edge is smoothed twice in a few pixels. */
                (void)sf_expect_near(&f, seen, what, sharp ? 160 : align == LNV_STROKE_INSIDE && w >= (a < b ? a : b) ? 80 : 30);
                if (align == LNV_STROKE_INSIDE && w >= (a < b ? a : b)) {   /* it covers all of the ellipse: only once */
                    int dark = 0;
                    k.color = lnv_color8(0, 0, 0, 128);
                    LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(255, 255, 255, 255), sk_draw, &k));
                    sf_read(&f);
                    for (y = 0; y < SF_H; ++y) for (x = 0; x < SF_W; ++x) dark += sf_at(&f, x, y)[0] < 125;
                    if (dark != 0) lnv_test_failf(__FILE__, __LINE__, "%s: %d pixels are drawn twice", what, dark);
                    k.color = lnv_color8(0, 0, 0, 255);
                    k.stroke.stroke.cap = LNV_STROKE_CAP_BUTT;
                    k.stroke.trim_end = 0.25f;                          /* only a part of it */
                    LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(255, 255, 255, 255), sk_draw, &k));
                    sf_read(&f);
                    d = sk_diff(&f, cov);
                    LNV_CHECK(d.area > 0.15f * d.ref_area && d.area < 0.85f * d.ref_area);
                }
            }
        }
    }
    for (i = 0; i < 2; ++i) {   /* a clip in a clip takes a layer. Without one the line may come out at the ends, but it is no box */
        SkCase k = sk_case(lnv_canvas_shape_ellipse(lnv_rect(10.0f, 40.0f, 140.0f, 40.0f)), i == 0 ? 12.0f : 25.0f);
        int out = 0;
        k.stroke.stroke.align = LNV_STROKE_INSIDE;
        LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(255, 255, 255, 255), sk_draw_deep, &k));
        sf_read(&f);
        for (y = 0; y < SF_H; ++y) {
            for (x = 0; x < SF_W; ++x) {
                const double u = (x + 0.5 - 80.0) / 71.0, v = (y + 0.5 - 60.0) / 21.0;
                out += u * u + v * v > 1.0 && sf_at(&f, x, y)[0] < 200;
            }
        }
        if (out > 150) lnv_test_failf(__FILE__, __LINE__, "no layer left: %d pixels outside of the ellipse", out);
    }
    /* KI-2221: lnv_canvas_stroke_ellipse on thin ellipses must match area-sampled exact distance (<= 0.1 per pixel),
     * and circles must match exact circle distance unchanged. */
    {
        static const float thin[6][3] = {
            {150.0f, 50.0f, 10.0f},
            {150.0f, 24.0f, 4.0f},
            {140.0f, 12.0f, 10.0f},
            {140.0f, 12.0f, 40.0f},
            {30.0f, 104.0f, 20.0f},
            {60.0f, 5.0f, 3.0f},
        };
        for (i = 0; i < 6; ++i) {
            for (align = 0; align < 3; ++align) {
                const double a = 0.5 * thin[i][0], b = 0.5 * thin[i][1], w = thin[i][2];
                const double lo = align == LNV_STROKE_INSIDE ? -w : align == LNV_STROKE_OUTSIDE ? 0.0 : -0.5 * w;
                const LnvRect r = lnv_rect((float)-a, (float)-b, thin[i][0], thin[i][1]);
                if (align != LNV_STROKE_INSIDE && w > 20.0) continue;
                for (m = 0; m < 2; ++m) {
                    const double angle = 0.35 * m, ca = cos(angle), sa = sin(angle);
                    SkCase k = sk_case(lnv_canvas_shape_ellipse(r), thin[i][2]);
                    char what[96];
                    float worst = 0.0f;
                    int wx = 0, wy = 0;
                    if (m == 1 && (i == 0 || i == 4)) continue; /* rotated corners leave canvas */
                    k.old = true;
                    k.stroke.stroke.align = (LnvStrokeAlign)align;
                    k.transform = lnv_mat3_mul(lnv_mat3_translate(80.0f, 60.0f), lnv_mat3_rotate((float)angle));
                    LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(255, 255, 255, 255), sk_draw, &k));
                    sf_read(&f);
                    for (y = 0; y < SF_H; ++y) {
                        for (x = 0; x < SF_W; ++x) {
                            const float got = 1.0f - (float)sf_at(&f, x, y)[0] / 255.0f;
                            const double px0 = x + 0.5 - 80.0, py0 = y + 0.5 - 60.0;
                            const double d0 = sk_ellipse_distance(px0 * ca + py0 * sa, py0 * ca - px0 * sa, a, b);
                            float ref;
                            if (d0 < lo - 2.0 || d0 > lo + w + 2.0) {
                                ref = 0.0f;
                            } else if (d0 > lo + 2.0 && d0 < lo + w - 2.0) {
                                ref = 1.0f;
                            } else {
                                int n = 0;
                                for (s = 0; s < 64; ++s) {
                                    const double px = x + (s % 8 + 0.5) / 8.0 - 80.0;
                                    const double py = y + (s / 8 + 0.5) / 8.0 - 60.0;
                                    const double away = sk_ellipse_distance(px * ca + py * sa, py * ca - px * sa, a, b);
                                    n += away >= lo && away <= lo + w;
                                }
                                ref = (float)n / 64.0f;
                            }
                            if (fabsf(got - ref) > worst) {
                                worst = fabsf(got - ref);
                                wx = x;
                                wy = y;
                            }
                        }
                    }
                    snprintf(what, sizeof(what), "stroke_ellipse %d (%gx%g w=%g) %s %s", i, (double)thin[i][0], (double)thin[i][1], (double)thin[i][2], names[align], m ? "rot" : "upright");
                    /* When the inner hole is <= 1 px tall and rotated, a single-sample SDF pixel can straddle the
                     * V-shaped medial-axis pinch where d folds back without crossing the inner boundary; every other
                     * thin ellipse case must stay within 0.1 per pixel vs 8x8 area sampling. */
                    {
                        const bool pinch = (m == 1 && align == LNV_STROKE_CENTER && fmin(a, b) - 0.5 * w <= 1.05);
                        const float lim = pinch ? 0.35f : 0.1f;
                        if (worst > lim) {
                            lnv_test_failf(__FILE__, __LINE__, "%s: max pixel diff %.3f at (%d, %d) > %.2f", what, (double)worst, wx, wy, (double)lim);
                        }
                    }
                }
            }
        }
        /* Circle invariance: exact match with analytical circle stroke SDF. */
        for (align = 0; align < 3; ++align) {
            const double rad = 45.0, w = 10.0;
            const double align_off = align == LNV_STROKE_INSIDE ? 0.5 * w : align == LNV_STROKE_OUTSIDE ? -0.5 * w : 0.0;
            SkCase k = sk_case(lnv_canvas_shape_ellipse(lnv_rect(-45.0f, -45.0f, 90.0f, 90.0f)), (float)w);
            k.old = true;
            k.stroke.stroke.align = (LnvStrokeAlign)align;
            k.transform = lnv_mat3_translate(80.0f, 60.0f);
            LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(255, 255, 255, 255), sk_draw, &k));
            sf_read(&f);
            for (y = 0; y < SF_H; ++y) {
                for (x = 0; x < SF_W; ++x) {
                    const double d = hypot(x + 0.5 - 80.0, y + 0.5 - 60.0) - rad;
                    const double ds = fabs(d + align_off) - 0.5 * w;
                    double want_cov = 0.5 - ds;
                    int want;
                    if (want_cov < 0.0) want_cov = 0.0;
                    if (want_cov > 1.0) want_cov = 1.0;
                    want = (int)floor((1.0 - want_cov) * 255.0 + 0.5);
                    if (abs((int)sf_at(&f, x, y)[0] - want) > 1) {
                        lnv_test_failf(__FILE__, __LINE__, "circle %s at (%d, %d): got %d want %d", names[align], x, y, (int)sf_at(&f, x, y)[0], want);
                        break;
                    }
                }
            }
        }
    }
    sf_destroy(&f);
    free(cov);
    free(seen);
}

/* ---- Trimming ----------------------------------------------------------------------------------- */

static void run_stroke_trim(LnvGpuBackend backend)
{
    static const LnvVec2 ring[4] = {{20.0f, 15.0f}, {140.0f, 30.0f}, {110.0f, 105.0f}, {35.0f, 85.0f}};
    static const LnvVec2 line[3] = {{12.0f, 100.0f}, {60.0f, 14.0f}, {148.0f, 70.0f}};
    static const float dash[2] = {14.0f, 9.0f};
    static const float trims[6][3] = {{0.0f, 0.4f, 0.0f}, {0.35f, 0.8f, 0.0f}, {0.1f, 0.5f, 0.75f}, {0.0f, 1.0f, 0.3f}, {0.6f, 1.0f, -0.25f}, {0.0f, 0.93f, 0.0f}};
    SfFx f;
    int shape, t, dashed, cap;
    SkPoly *p = (SkPoly *)malloc(sizeof(SkPoly)), *q = (SkPoly *)malloc(sizeof(SkPoly));
    float *cov = (float *)malloc((size_t)SF_W * SF_H * sizeof(float));
    unsigned char *whole = (unsigned char *)malloc((size_t)SF_PITCH * SF_H);
    LNV_REQUIRE(p != NULL && q != NULL && cov != NULL && whole != NULL);
    if (sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) {
        for (shape = 0; shape < 5; ++shape) {
            static const double round[4] = {18.0, 18.0, 18.0, 18.0}, sharp[4] = {0.0, 0.0, 0.0, 0.0};
            SkCase k = sk_case(lnv_canvas_shape_polyline(line, 3u, false), 7.0f);
            double total;
            uint32_t i;
            bool closed = shape > 0;
            p->count = p->verb_count = 0u;
            if (shape == 0) {
                for (i = 0u; i < 3u; ++i) (i == 0u ? sk_move : sk_line)(p, line[i].x, line[i].y);
            } else if (shape == 1) {
                k.shape = lnv_canvas_shape_polyline(ring, 4u, true);
                for (i = 0u; i < 4u; ++i) (i == 0u ? sk_move : sk_line)(p, ring[i].x, ring[i].y);
                sk_close(p);
            } else if (shape == 2) {
                k.shape = lnv_canvas_shape_rect(lnv_rect(25.0f, 20.0f, 110.0f, 80.0f));
                sk_rrect(p, 25.0, 20.0, 135.0, 100.0, sharp);
            } else if (shape == 3) {
                k.shape = lnv_canvas_shape_rounded_rect(lnv_rect(25.0f, 20.0f, 110.0f, 80.0f), lnv_corner_radii(18.0f));
                sk_rrect(p, 25.0, 20.0, 135.0, 100.0, round);
            } else {
                k.shape = lnv_canvas_shape_ellipse(lnv_rect(35.0f, 15.0f, 90.0f, 90.0f));
                sk_arc(p, 80.0, 60.0, 45.0, 0.0, 2.0 * SK_PI, true);
                p->count--;   /* the last point is the first */
                p->verb_count--;
                sk_close(p);
            }
            total = sk_length(p);
            for (dashed = 0; dashed < 2; ++dashed) {
                k.stroke.dashes = dash;
                k.stroke.dash_count = dashed ? 2u : 0u;
                k.stroke.dash_offset = 16.0f;   /* begins with a gap, so that no dash goes over the beginning */
                for (cap = 0; cap < 2; ++cap) {
                    k.stroke.stroke.cap = (LnvStrokeCap)cap;
                    for (t = 0; t < 6; ++t) {
                        char what[96];
                        double turn = (double)trims[t][2] - floor((double)trims[t][2]), a = trims[t][0] + turn, b = trims[t][1] + turn;
                        k.stroke.trim_start = trims[t][0];
                        k.stroke.trim_end = trims[t][1];
                        k.stroke.trim_offset = trims[t][2];
                        if (a >= 1.0) { a -= 1.0; b -= 1.0; }
                        memset(cov, 0, (size_t)SF_W * SF_H * sizeof(float));
                        if (trims[t][0] == 0.0f && trims[t][1] == 1.0f) {
                            sk_outline(cov, &k, p, 16.0);
                        } else {
                            q->count = q->verb_count = 0u;
                            sk_part(q, p, a * total, (b < 1.0 ? b : 1.0) * total, true);
                            sk_outline(cov, &k, q, 16.0 + a * total);
                            if (b > 1.0) {
                                if (closed && !dashed) {
                                    q->count = q->verb_count = 0u;
                                    sk_part(q, p, a * total, total, true);
                                    sk_part(q, p, 0.0, (b - 1.0) * total, false);
                                    memset(cov, 0, (size_t)SF_W * SF_H * sizeof(float));
                                    sk_outline(cov, &k, q, 0.0);
                                } else {
                                    q->count = q->verb_count = 0u;
                                    sk_part(q, p, 0.0, (b - 1.0) * total, true);
                                    sk_outline(cov, &k, q, 16.0);
                                }
                            }
                        }
                        snprintf(what, sizeof(what), "shape %d, trim %d, %s%s", shape, t, sk_caps[cap], dashed ? ", dashes" : "");
                        sk_expect(&f, &k, cov, what, 0.46f, 16);
                    }
                    /* The last frame of a line that draws itself, and any number of turns. */
                    {
                        size_t bytes = (size_t)SF_PITCH * SF_H;
                        k.stroke.trim_start = 0.0f;
                        k.stroke.trim_end = 1.0f;
                        k.stroke.trim_offset = 0.0f;
                        LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(255, 255, 255, 255), sk_draw, &k));
                        sf_read(&f);
                        memcpy(whole, f.px, bytes);
                        k.stroke.trim_end = 1.25f;
                        k.stroke.trim_offset = 0.37f;
                        LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(255, 255, 255, 255), sk_draw, &k));
                        sf_read(&f);
                        sf_expect_same(&f, whole, "a line that has drawn itself");
                        k.stroke.trim_end = 0.5f;
                        k.stroke.trim_offset = 0.25f;
                        LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(255, 255, 255, 255), sk_draw, &k));
                        sf_read(&f);
                        memcpy(whole, f.px, bytes);
                        k.stroke.trim_offset = 40000.25f;
                        k.stroke.dash_offset = 16.0f + 23.0f * 30000.0f;
                        LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(255, 255, 255, 255), sk_draw, &k));
                        sf_read(&f);
                        sf_expect_same(&f, whole, "any number of turns");
                        k.stroke.dash_offset = 16.0f;
                    }
                }
            }
        }
        sf_destroy(&f);
    }
    free(p);
    free(q);
    free(cov);
    free(whole);
}

/* ---- Solid strokes, transforms, translucent paint ------------------------------------------------ */

/* A shape of each kind, to try something on all of them. */
static LnvCanvasShape sk_shape(int i)
{
    static const LnvVec2 pts[4] = {{14.0f, 20.0f}, {70.0f, 95.0f}, {84.0f, 22.0f}, {146.0f, 88.0f}};
    static const LnvPathVerb verbs[4] = {LNV_PATH_MOVE_TO, LNV_PATH_CUBIC_TO, LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO};
    static const LnvVec2 curve[6] = {{12.0f, 60.0f}, {40.0f, -10.0f}, {60.0f, 150.0f}, {90.0f, 60.0f}, {100.0f, 20.0f}, {146.0f, 104.0f}};
    static LnvPathData path;
    memset(&path, 0, sizeof(path));
    path.verbs = verbs;
    path.verb_count = 4u;
    path.points = curve;
    path.point_count = 6u;
    switch (i) {
    case 0: return lnv_canvas_shape_rect(lnv_rect(20.4f, 15.0f, 100.0f, 80.0f));
    case 1: return lnv_canvas_shape_rounded_rect(lnv_rect(20.4f, 15.0f, 100.0f, 80.0f), lnv_corner_radii(17.0f));
    case 2: return lnv_canvas_shape_ellipse(lnv_rect(20.0f, 15.0f, 110.0f, 80.0f));
    case 3: return lnv_canvas_shape_arc(lnv_vec2(80.0f, 60.0f), 40.0f, 1.0f, 4.0f);
    case 4: return lnv_canvas_shape_line(lnv_vec2(20.0f, 33.0f), lnv_vec2(140.0f, 33.0f));
    case 5: return lnv_canvas_shape_polyline(pts, 4u, false);
    default: return lnv_canvas_shape_path(&path);
    }
}

/* Without anything new the pixels are those of the functions that everybody knows. */
static void run_stroke_plain(LnvGpuBackend backend)
{
    static const float none[3] = {0.0f, 0.0f, 0.0f};
    unsigned char *before = (unsigned char *)malloc((size_t)SF_PITCH * SF_H);
    SfFx f;
    int i, n;
    LNV_REQUIRE(before != NULL);
    if (sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) {
        for (i = 0; i < 5; ++i) {   /* paths and polylines are triangles there, and only nearly the same: style_stroke_triangles; flat ellipses: KI-2221 */
            for (n = 0; n < 2; ++n) {
                SkCase k = sk_case(i == 2 ? lnv_canvas_shape_ellipse(lnv_rect(20.0f, 15.0f, 90.0f, 90.0f)) : sk_shape(i), 5.0f);
                k.snapping = true;
                k.scale = n == 0 ? 1.0f : 1.5f;
                k.color = lnv_color8(20, 60, 200, 130);
                k.stroke.dashes = none;
                k.stroke.dash_count = n == 0 ? 0u : 3u;   /* no lengths: solid */
                if (i < 3) k.stroke.stroke.align = (LnvStrokeAlign)(1 + n);
                LNV_CHECK_OK(sf_render(&f, k.scale, lnv_color8(255, 255, 255, 255), sk_draw_old, &k));
                sf_read(&f);
                memcpy(before, f.px, (size_t)SF_PITCH * SF_H);
                LNV_CHECK_OK(sf_render(&f, k.scale, lnv_color8(255, 255, 255, 255), sk_draw, &k));
                sf_read(&f);
                {
                    char what[40];
                    snprintf(what, sizeof(what), "shape %d, %d", i, n);
                    sf_expect_same(&f, before, what);
                }
            }
        }
        sf_destroy(&f);
    }
    free(before);
}

static void sk_path_of(LnvPathData *path, const SkPoly *p)
{
    memset(path, 0, sizeof(*path));
    path->verbs = p->verbs;
    path->verb_count = p->verb_count;
    path->points = p->pts;
    path->point_count = p->count;
}

/* KI-2190: lnv_canvas_stroke_path, and polylines with MITER or BEVEL joins, are as wide as they should be, in every scale. */
typedef struct SkThin {
    LnvPathData path;
    float width;
    bool gradient;
} SkThin;

static void sk_draw_thin(LnvCanvas *c, void *user)
{
    const SkThin *t = (const SkThin *)user;
    const LnvColor8 blue = {30u, 60u, 220u, 255u};
    LnvGradientStop stops[3];
    LnvPaint paint = lnv_paint_solid(blue);
    LnvStroke st;
    int i;
    memset(&st, 0, sizeof(st));
    st.width = t->width;
    for (i = 0; i < 3; ++i) {
        stops[i].offset = 0.5f * (float)i;
        stops[i].color = blue;
    }
    if (t->gradient) {
        paint.kind = LNV_PAINT_LINEAR_GRADIENT;
        paint.p0 = lnv_vec2(20.0f, 0.0f);
        paint.p1 = lnv_vec2(140.0f, 0.0f);
        paint.stops = stops;
        paint.stop_count = 3u;
    }
    lnv_canvas_stroke_path(c, &t->path, &st, &paint);
}

/* How lnv_canvas_stroke_path divides a line into pieces. */
static void sk_expect_pieces(SfFx *f, SkPoly *p)
{
    static const LnvVec2 roof[3] = {{40.5f, 100.0f}, {80.5f, 30.0f}, {120.5f, 100.0f}};   /* half of the corner is a column of pixels */
    unsigned char *before = (unsigned char *)malloc((size_t)SF_PITCH * SF_H);
    LnvPathData path;
    SkThin thin;
    uint32_t seed = 7u;
    int i, x, y, darker = 0, holes = 0;
    LNV_REQUIRE(before != NULL);
    p->count = p->verb_count = 0u;
    for (i = 0; i < 3; ++i) (i == 0 ? sk_move : sk_line)(p, roof[i].x, roof[i].y);
    sk_path_of(&path, p);
    for (i = 0; i < 2; ++i) {   /* translucent: no pixel belongs to two pieces, and none to nobody */
        SkCase k = sk_case(lnv_canvas_shape_path(&path), 11.0f);
        k.old = true;
        k.color = lnv_color8(0, 0, 0, i ? 128 : 255);
        LNV_CHECK_OK(sf_render(f, 1.0f, lnv_color8(255, 255, 255, 255), sk_draw, &k));
        sf_read(f);
        if (i == 0) memcpy(before, f->px, (size_t)SF_PITCH * SF_H);
    }
    for (y = 0; y < SF_H; ++y) {
        for (x = 0; x < SF_W; ++x) {
            int v = sf_at(f, x, y)[0], w = before[(size_t)y * SF_PITCH + (size_t)x * 4u];
            darker += v < 125;
            holes += w == 0 && v > 130;
        }
    }
    if (darker != 0 || holes != 0) lnv_test_failf(__FILE__, __LINE__, "a roof: %d pixels drawn twice, %d holes", darker, holes);

    memset(&thin, 0, sizeof(thin));   /* thinner than a pixel: a gradient is as faint as one colour */
    thin.path = path;
    thin.width = 0.3f;
    for (i = 0; i < 2; ++i) {
        thin.gradient = i == 1;
        LNV_CHECK_OK(sf_render(f, 1.0f, lnv_color8(255, 255, 255, 255), sk_draw_thin, &thin));
        sf_read(f);
        if (i == 0) memcpy(before, f->px, (size_t)SF_PITCH * SF_H);
    }
    (void)sf_expect_near(f, before, "a thin line with a gradient", 2);

    p->count = p->verb_count = 0u;   /* pieces that are shorter than the line is wide are no pieces: they could not divide the pixels */
    for (i = 0; i < 35; ++i) {
        seed = seed * 1664525u + 1013904223u;
        (i == 0 ? sk_move : sk_line)(p, 10.0 + 4.0 * i, 60.0 + 25.0 * sin(0.09 * i) + (double)(seed >> 24) / 256.0 * 24.0 - 12.0);
    }
    sk_path_of(&path, p);
    for (i = 0; i < 2; ++i) {
        SkCase k = sk_case(lnv_canvas_shape_path(&path), 9.0f);
        k.old = true;
        k.stroke.stroke.join = i ? LNV_STROKE_JOIN_ROUND : LNV_STROKE_JOIN_MITER;
        sk_check(f, &k, p, i ? "a chart with round joins, with triangles" : "a chart, with triangles", 0.55f, 220);
    }

    p->count = p->verb_count = 0u;   /* a tip that is 4.6 times as long as the line is wide: cut off, or not */
    for (i = 0; i < 3; ++i) (i == 0 ? sk_move : sk_line)(p, 60.0 + 20.0 * i, i == 1 ? 27.0 : 112.0);
    sk_path_of(&path, p);
    for (i = 0; i < 2; ++i) {
        SkCase k = sk_case(lnv_canvas_shape_path(&path), 10.0f);
        k.old = true;
        k.stroke.stroke.miter_limit = i ? 6.0f : 0.0f;
        sk_check(f, &k, p, i ? "a long tip" : "a tip that is too long", 0.45f, 22);
    }
    free(before);
}

static void run_stroke_triangles(LnvGpuBackend backend)
{
    static const float widths[6] = {0.5f, 1.0f, 1.7f, 2.0f, 5.0f, 10.0f};
    static const LnvVec2 lines[4][2] = {{{12.0f, 60.0f}, {148.0f, 60.0f}}, {{12.0f, 40.5f}, {148.0f, 40.5f}}, {{70.3f, 110.0f}, {70.3f, 9.0f}}, {{20.3f, 15.7f}, {131.2f, 104.9f}}};
    static const LnvVec2 zig[5] = {{14.0f, 20.0f}, {70.0f, 95.0f}, {84.0f, 22.0f}, {146.0f, 88.0f}, {146.0f, 14.0f}};
    static const LnvVec2 ring[4] = {{20.0f, 15.0f}, {140.0f, 30.0f}, {110.0f, 105.0f}, {35.0f, 85.0f}};
    static const LnvVec2 curve[7] = {{12.0f, 60.0f}, {40.0f, -10.0f}, {60.0f, 150.0f}, {90.0f, 60.0f}, {105.0f, 15.0f}, {140.0f, 30.0f}, {146.0f, 104.0f}};
    static const LnvPathVerb curve_verbs[3] = {LNV_PATH_MOVE_TO, LNV_PATH_CUBIC_TO, LNV_PATH_CUBIC_TO};
    SfFx f;
    LnvPathData path;
    int i, w, cap, join, m;
    char what[96];
    SkPoly *p = (SkPoly *)malloc(sizeof(SkPoly));
    if (p == NULL || !sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) { free(p); return; }
    for (i = 0; i < 4; ++i) {
        for (w = 0; w < 6; ++w) {
            for (cap = 0; cap < 3; ++cap) {
                SkCase k = sk_case(lnv_canvas_shape_polyline(lines[i], 2u, false), widths[w]);
                p->count = p->verb_count = 0u;
                sk_move(p, lines[i][0].x, lines[i][0].y);
                sk_line(p, lines[i][1].x, lines[i][1].y);
                sk_path_of(&path, p);
                k.shape = lnv_canvas_shape_path(&path);
                k.old = true;
                k.stroke.stroke.cap = (LnvStrokeCap)cap;
                snprintf(what, sizeof(what), "path, line %d, width %.1f, %s", i, (double)widths[w], sk_caps[cap]);
                k.exact_area = widths[w] * hypotf(lines[i][1].x - lines[i][0].x, lines[i][1].y - lines[i][0].y) +
                               widths[w] * widths[w] * (cap == 0 ? 0.0f : cap == 1 ? (float)SK_PI / 4.0f : 1.0f);
                sk_check(&f, &k, p, what, 0.26f, 16);
                k.scale = 1.5f;
                k.transform = lnv_mat3_scale(0.6f, 0.6f);
                k.exact_area *= 0.9f * 0.9f;
                sk_check(&f, &k, p, what, 0.26f, 16);
            }
        }
    }
    for (i = 0; i < 2; ++i) {
        const LnvVec2 *pts = i ? ring : zig;
        uint32_t count = i ? 4u : 5u, n;
        p->count = p->verb_count = 0u;
        for (n = 0u; n < count; ++n) (n == 0u ? sk_move : sk_line)(p, pts[n].x, pts[n].y);
        if (i) sk_close(p);
        sk_path_of(&path, p);
        for (cap = 0; cap < 3; ++cap) {
            for (join = 0; join < 3; ++join) {
                for (w = 0; w < 6; ++w) {
                    SkCase k = sk_case(lnv_canvas_shape_path(&path), widths[w]);
                    k.old = true;
                    k.stroke.stroke.cap = (LnvStrokeCap)cap;
                    k.stroke.stroke.join = (LnvStrokeJoin)join;
                    snprintf(what, sizeof(what), "path, %s, %s, %s, width %.1f", i ? "ring" : "zigzag", sk_caps[cap], sk_joins[join], (double)widths[w]);
                    /* A round end of a line with BEVEL joins is a polygon, up to 0.25 pixels inside of the circle. */
                    sk_check(&f, &k, p, what, 0.42f, 18);
                    if (join == 0 || i == 1) continue;   /* with ROUND joins another function draws it */
                    k.shape = lnv_canvas_shape_polyline(pts, count, false);
                    sk_check(&f, &k, p, what + 6, 0.42f, 18);
                }
            }
        }
        for (m = 0; m < 4; ++m) {   /* a pixel is not as wide as it is high in the units of the path */
            LnvMat3 t = lnv_mat3_mul(lnv_mat3_translate(80.0f, 60.0f), lnv_mat3_mul(m == 0 ? lnv_mat3_rotate(0.5f) : m == 1 ? lnv_mat3_scale(1.05f, 0.4f) :
                                     m == 2 ? lnv_mat3_mul(lnv_mat3_rotate(-0.4f), lnv_mat3_scale(-1.0f, 0.8f)) : lnv_mat3_mul(lnv_mat3_scale(1.0f, 0.5f), lnv_mat3_rotate(0.7f)),
                                     lnv_mat3_translate(-80.0f, -60.0f)));
            for (join = 0; join < 3; ++join) {
                SkCase k = sk_case(lnv_canvas_shape_path(&path), 6.0f);
                k.old = true;
                k.transform = t;
                k.stroke.stroke.cap = (LnvStrokeCap)join;
                k.stroke.stroke.join = (LnvStrokeJoin)join;
                snprintf(what, sizeof(what), "path, %s, matrix %d, %s", i ? "ring" : "zigzag", m, sk_joins[join]);
                sk_check(&f, &k, p, what, 0.42f, 22);
            }
        }
    }
    memset(&path, 0, sizeof(path));
    path.verbs = curve_verbs;
    path.verb_count = 3u;
    path.points = curve;
    path.point_count = 7u;
    p->count = p->verb_count = 0u;
    for (i = 0; i <= 800; ++i) {
        const LnvVec2 *q = curve + (i <= 400 ? 0 : 3);
        double t = (i <= 400 ? i : i - 400) / 400.0, u = 1.0 - t;
        double b0 = u * u * u, b1 = 3.0 * u * u * t, b2 = 3.0 * u * t * t, b3 = t * t * t;
        (i == 0 ? sk_move : sk_line)(p, b0 * q[0].x + b1 * q[1].x + b2 * q[2].x + b3 * q[3].x, b0 * q[0].y + b1 * q[1].y + b2 * q[2].y + b3 * q[3].y);
    }
    for (join = 0; join < 3; ++join) {
        for (w = 1; w < 6; ++w) {
            SkCase k = sk_case(lnv_canvas_shape_path(&path), widths[w]);
            k.old = true;
            k.stroke.stroke.join = (LnvStrokeJoin)join;
            snprintf(what, sizeof(what), "path, curve, %s, width %.1f", sk_joins[join], (double)widths[w]);
            sk_check(&f, &k, p, what, 0.26f, 60);   /* straight pieces up to 0.25 pixels beside the curve, for a 380 pixels long line */
        }
    }
    sk_expect_pieces(&f, p);
    {   /* Triangles, because one corner is beyond the limit; at the pointed ones no pixel is drawn twice. */
        static const LnvPathVerb zig_verbs[5] = {LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO};
        SkCase k;
        int x, y, twice = 0;
        memset(&path, 0, sizeof(path));
        path.verbs = zig_verbs;
        path.verb_count = path.point_count = 5u;
        path.points = zig;
        k = sk_case(lnv_canvas_shape_path(&path), 10.0f);
        k.old = true;
        k.stroke.stroke.join = LNV_STROKE_JOIN_MITER;
        k.stroke.stroke.miter_limit = 2.6f;
        k.color.a = 128u;
        LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(255, 255, 255, 255), sk_draw, &k));
        sf_read(&f);
        for (y = 0; y < SF_H; ++y) for (x = 0; x < SF_W; ++x) twice += sf_at(&f, x, y)[0] < 120u;
        LNV_CHECK_EQ_INT(twice, 0);
    }
#if defined(LNV_TEST_RENDER2D_INTERNAL)
    {
        /* KI-2235: under extreme anisotropic scaling, the AA fringe of triangulated strokes
         * must stay within ~1 px of the un-antialiased geometric outline (never shoot out tens/thousands of px). */
        LnvArena arena;
        uint32_t seed = 0x2235u;
        int trial, shown = 0;
        lnv_arena_init(&arena, lnv_default_allocator(), 65536u, 0u);
        for (trial = 0; trial < 200; ++trial) {
            static const LnvPathVerb v5[5] = {LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO};
            LnvVec2 pts[5];
            LnvPathData pd;
            LnvStroke st;
            LnvMat3 xf;
            LnvR2dTessMesh_ sharp, smooth;
            float sx, sy, ang, over;
            int j;
            for (j = 0; j < 5; ++j) {
                seed = seed * 1664525u + 1013904223u;
                pts[j].x = (float)((int)(seed >> 20) % 41 - 20) * 0.25f;
                seed = seed * 1664525u + 1013904223u;
                pts[j].y = (float)((int)(seed >> 20) % 41 - 20) * 0.25f;
            }
            seed = seed * 1664525u + 1013904223u;
            sx = (seed & 1u) ? 80.0f : 0.8f;
            sy = (seed & 1u) ? 0.8f : 80.0f;
            seed = seed * 1664525u + 1013904223u;
            ang = (float)((seed >> 16) & 1023u) * (6.2831853f / 1024.0f);
            xf = lnv_mat3_mul(lnv_mat3_translate(80.0f, 60.0f),
                              lnv_mat3_mul(lnv_mat3_scale(sx, sy), lnv_mat3_rotate(ang)));
            memset(&pd, 0, sizeof(pd));
            pd.verbs = v5;
            pd.verb_count = 5u;
            pd.points = pts;
            pd.point_count = 5u;
            memset(&st, 0, sizeof(st));
            st.width = (trial % 4 == 0) ? 0.3f : (trial % 4 == 1) ? 1.5f : (trial % 4 == 2) ? 4.0f : 8.0f;
            st.join = (LnvStrokeJoin)(trial % 3);
            st.cap = (LnvStrokeCap)((trial / 3) % 3);
            st.miter_limit = (trial % 5 == 0) ? 2.0f : 4.0f;
            lnv_arena_reset(&arena);
            LNV_REQUIRE(lnv_r2d_path_tessellate_stroke_(&arena, &pd, &st, &xf, false, &sharp) == LNV_OK);
            LNV_REQUIRE(lnv_r2d_path_tessellate_stroke_(&arena, &pd, &st, &xf, true, &smooth) == LNV_OK);
            if (sharp.tri_count == 0u || smooth.tri_count == 0u) continue;
            over = fmaxf(fmaxf(sharp.min_px - smooth.min_px, smooth.max_px - sharp.max_px),
                         fmaxf(sharp.min_py - smooth.min_py, smooth.max_py - sharp.max_py));
            {
                float limit = fmaxf(4.5f, 1.5f * st.miter_limit);
                if (over > limit) {
                    if (shown < 10) {
                        lnv_test_failf(__FILE__, __LINE__, "KI-2235 trial %d (join=%d cap=%d w=%.1f): AA fringe sticks out %.2f px > %.2f",
                                       trial, (int)st.join, (int)st.cap, (double)st.width, (double)over, (double)limit);
                    }
                    shown++;
                }
            }
        }
        lnv_arena_destroy(&arena);
    }
    /* KI-2235: uniform-scale triangulation must produce the exact same vertices as pre-KI-2235 across
     * scales 1, 1.25, 2, rotation 0.4, joins MITER/BEVEL/ROUND, caps BUTT/SQUARE/ROUND, angles 15..150 deg. */
    {
        static const struct {
            uint32_t tris;
            double sx, sy, sc, wx, wy;
        } pre2235[60] = {
            { 16u, 2982.071888, 2646.748348, 30.000000, 76333.765659, 66599.562836}, /* s=1.00 deg=15 cfg=0 */
            { 20u, 3746.893723, 3311.350800, 39.000000, 111095.942760, 101135.471123}, /* s=1.00 deg=15 cfg=1 */
            { 49u, 8870.083511, 8025.047497, 102.000000, 623744.723961, 592299.785606}, /* s=1.00 deg=15 cfg=2 */
            { 11u, 2105.759163, 1832.022900, 6.000000, 35935.872646, 31528.668869}, /* s=1.00 deg=15 cfg=3 */
            { 16u, 2981.867790, 2764.093029, 30.000000, 76157.601223, 69749.734989}, /* s=1.00 deg=30 cfg=0 */
            { 21u, 4056.328957, 3645.069103, 42.000000, 125500.614365, 117864.067612}, /* s=1.00 deg=30 cfg=1 */
            { 49u, 8948.297295, 8430.878471, 102.000000, 632229.462578, 633041.641014}, /* s=1.00 deg=30 cfg=2 */
            { 10u, 1882.345242, 1728.523426, 5.600000, 30183.862103, 27573.542915}, /* s=1.00 deg=30 cfg=3 */
            { 16u, 3012.041706, 2877.492130, 30.000000, 76937.337074, 72839.145443}, /* s=1.00 deg=45 cfg=0 */
            { 21u, 4116.708527, 3775.282394, 42.000000, 127917.096382, 123368.023464}, /* s=1.00 deg=45 cfg=1 */
            { 49u, 9074.421902, 8802.240326, 102.000000, 644934.476837, 670156.046997}, /* s=1.00 deg=45 cfg=2 */
            { 10u, 1900.188915, 1797.116245, 5.600000, 30487.389790, 28799.524384}, /* s=1.00 deg=45 cfg=3 */
            { 16u, 3254.889656, 3121.186260, 30.000000, 83576.357079, 79487.408504}, /* s=1.00 deg=90 cfg=0 */
            { 21u, 4411.222908, 4037.598564, 42.000000, 140214.980991, 134570.566872}, /* s=1.00 deg=90 cfg=1 */
            { 46u, 9155.267487, 9046.135101, 96.000000, 639670.565231, 663977.330330}, /* s=1.00 deg=90 cfg=2 */
            { 10u, 2046.047001, 1945.119801, 5.600000, 33098.299557, 31449.952049}, /* s=1.00 deg=90 cfg=3 */
            { 16u, 3700.652344, 3063.289051, 30.000000, 95796.329117, 77831.898472}, /* s=1.00 deg=150 cfg=0 */
            { 21u, 4898.752312, 3964.992935, 42.000000, 160893.470562, 131644.730461}, /* s=1.00 deg=150 cfg=1 */
            { 46u, 10597.583534, 8848.776779, 96.000000, 769763.445816, 646764.567528}, /* s=1.00 deg=150 cfg=2 */
            { 10u, 2315.475826, 1911.648098, 5.600000, 37938.176937, 30831.329193}, /* s=1.00 deg=150 cfg=3 */
            { 16u, 2766.761559, 2588.396435, 30.000000, 71866.784443, 65606.208858}, /* s=1.25 deg=15 cfg=0 */
            { 20u, 3476.760452, 3237.356091, 39.000000, 102036.611450, 98919.716423}, /* s=1.25 deg=15 cfg=1 */
            { 52u, 8874.961330, 8367.824055, 108.000000, 638404.136120, 650408.161469}, /* s=1.25 deg=15 cfg=2 */
            { 11u, 1976.731159, 1796.438313, 7.500000, 33785.828938, 31017.964054}, /* s=1.25 deg=15 cfg=3 */
            { 16u, 2766.473579, 2735.109688, 30.000000, 71652.275574, 69547.728695}, /* s=1.25 deg=30 cfg=0 */
            { 21u, 3808.038136, 3611.022614, 42.000000, 116451.070904, 117086.737167}, /* s=1.25 deg=30 cfg=1 */
            { 49u, 8242.118320, 8332.657928, 102.000000, 572378.632614, 628099.627281}, /* s=1.25 deg=30 cfg=2 */
            { 10u, 1753.188583, 1710.559399, 7.000000, 28418.586639, 27486.761974}, /* s=1.25 deg=30 cfg=3 */
            { 16u, 2804.167603, 2876.898331, 30.000000, 72629.839024, 73411.664726}, /* s=1.25 deg=45 cfg=0 */
            { 21u, 3884.243675, 3774.047108, 42.000000, 119503.533710, 123977.745117}, /* s=1.25 deg=45 cfg=1 */
            { 49u, 8400.800526, 8797.322098, 102.000000, 588365.620411, 674541.338917}, /* s=1.25 deg=45 cfg=2 */
            { 10u, 1775.468525, 1796.205643, 7.000000, 28801.967117, 29019.705051}, /* s=1.25 deg=45 cfg=3 */
            { 16u, 3107.726501, 3181.651299, 30.000000, 80935.666126, 81724.683887}, /* s=1.25 deg=90 cfg=0 */
            { 21u, 4253.115520, 4102.122017, 42.000000, 134912.805557, 137987.532608}, /* s=1.25 deg=90 cfg=1 */
            { 46u, 8683.064602, 9237.700981, 96.000000, 607681.616253, 686167.419342}, /* s=1.25 deg=90 cfg=2 */
            { 10u, 1957.589653, 1981.005684, 7.000000, 32065.611664, 32332.469410}, /* s=1.25 deg=90 cfg=3 */
            { 16u, 3665.069344, 3109.388405, 30.000000, 96217.748463, 79651.769791}, /* s=1.25 deg=150 cfg=0 */
            { 21u, 4862.821480, 4011.328384, 42.000000, 160778.219341, 134323.195938}, /* s=1.25 deg=150 cfg=1 */
            { 46u, 10486.955364, 8990.791233, 96.000000, 770385.340923, 664628.528130}, /* s=1.25 deg=150 cfg=2 */
            { 10u, 2294.003563, 1939.212318, 7.000000, 38111.220566, 31564.056705}, /* s=1.25 deg=150 cfg=3 */
            { 16u, 2120.830603, 2413.340683, 30.000000, 58465.841143, 62626.146732}, /* s=2.00 deg=15 cfg=0 */
            { 21u, 2906.764521, 3195.486492, 42.000000, 83347.241550, 101684.766800}, /* s=2.00 deg=15 cfg=1 */
            { 61u, 7807.704872, 9097.779762, 126.000000, 575791.606483, 820866.552235}, /* s=2.00 deg=15 cfg=2 */
            { 11u, 1589.647015, 1689.684479, 12.000000, 27335.695747, 29485.848461}, /* s=2.00 deg=15 cfg=3 */
            { 16u, 2120.290947, 2648.159603, 30.000000, 58136.298012, 68941.707680}, /* s=2.00 deg=30 cfg=0 */
            { 21u, 3063.165618, 3508.883228, 42.000000, 89302.438489, 114754.749901}, /* s=2.00 deg=30 cfg=1 */
            { 58u, 7234.741112, 9512.116287, 120.000000, 530692.424276, 858112.201065}, /* s=2.00 deg=30 cfg=2 */
            { 10u, 1365.718498, 1656.667278, 11.200000, 23122.758947, 27226.418686}, /* s=2.00 deg=30 cfg=3 */
            { 16u, 2180.545290, 2875.116959, 30.000000, 59707.344479, 75129.223801}, /* s=2.00 deg=45 cfg=0 */
            { 21u, 3186.848635, 3770.341274, 42.000000, 94262.829802, 125806.912296}, /* s=2.00 deg=45 cfg=1 */
            { 58u, 7529.439472, 10395.190018, 120.000000, 566746.061749, 965694.241344}, /* s=2.00 deg=45 cfg=2 */
            { 10u, 1401.307266, 1793.473888, 11.200000, 23745.698317, 29680.248444}, /* s=2.00 deg=45 cfg=3 */
            { 16u, 2666.237207, 3363.046425, 30.000000, 73013.598372, 88436.510239}, /* s=2.00 deg=90 cfg=0 */
            { 21u, 3778.793013, 4295.692398, 42.000000, 119006.268400, 148238.431061}, /* s=2.00 deg=90 cfg=1 */
            { 55u, 8718.611935, 11719.560966, 114.000000, 718578.025434, 1083818.727600}, /* s=2.00 deg=90 cfg=2 */
            { 10u, 1692.217573, 2088.663342, 11.200000, 28967.548101, 34980.022194}, /* s=2.00 deg=90 cfg=3 */
            { 16u, 3558.320490, 3247.686523, 30.000000, 97482.009825, 85111.385571}, /* s=2.00 deg=150 cfg=0 */
            { 21u, 4755.028856, 4150.334599, 42.000000, 160432.462095, 142358.586983}, /* s=2.00 deg=150 cfg=1 */
            { 52u, 11416.750011, 10725.747002, 108.000000, 996809.111853, 933604.837906}, /* s=2.00 deg=150 cfg=2 */
            { 10u, 2229.586691, 2021.904873, 11.200000, 38630.350718, 33762.237602}, /* s=2.00 deg=150 cfg=3 */
        };
        static const float scales[3] = {1.0f, 1.25f, 2.0f};
        static const float degs[5] = {15.0f, 30.0f, 45.0f, 90.0f, 150.0f};
        static const struct { LnvStrokeJoin join; LnvStrokeCap cap; float width; float ml; } cfgs[4] = {
            {LNV_STROKE_JOIN_MITER, LNV_STROKE_CAP_BUTT, 4.0f, 10.0f},
            {LNV_STROKE_JOIN_BEVEL, LNV_STROKE_CAP_SQUARE, 4.0f, 4.0f},
            {LNV_STROKE_JOIN_ROUND, LNV_STROKE_CAP_ROUND, 4.0f, 4.0f},
            {LNV_STROKE_JOIN_MITER, LNV_STROKE_CAP_BUTT, 0.4f, 4.0f},
        };
        static const LnvPathVerb v3[3] = {LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO};
        LnvArena arena;
        int si, ai, ci, idx = 0;
        lnv_arena_init(&arena, lnv_default_allocator(), 65536u, 0u);
        for (si = 0; si < 3; ++si) {
            LnvMat3 xf = lnv_mat3_mul(lnv_mat3_translate(80.0f, 60.0f),
                                      lnv_mat3_mul(lnv_mat3_scale(scales[si], scales[si]), lnv_mat3_rotate(0.4f)));
            for (ai = 0; ai < 5; ++ai) {
                double rad = (double)degs[ai] * (3.14159265358979323846 / 180.0);
                LnvVec2 pts[3];
                LnvPathData pd;
                pts[0] = lnv_vec2(-30.0f, 0.0f);
                pts[1] = lnv_vec2(0.0f, 0.0f);
                pts[2] = lnv_vec2((float)(-30.0 * cos(rad)), (float)(30.0 * sin(rad)));
                memset(&pd, 0, sizeof(pd));
                pd.verbs = v3;
                pd.verb_count = 3u;
                pd.points = pts;
                pd.point_count = 3u;
                for (ci = 0; ci < 4; ++ci, ++idx) {
                    LnvStroke st;
                    LnvR2dTessMesh_ mesh;
                    double sx = 0.0, sy = 0.0, sc = 0.0, wx = 0.0, wy = 0.0;
                    uint32_t k, nv;
                    memset(&st, 0, sizeof(st));
                    st.width = cfgs[ci].width;
                    st.join = cfgs[ci].join;
                    st.cap = cfgs[ci].cap;
                    st.miter_limit = cfgs[ci].ml;
                    lnv_arena_reset(&arena);
                    LNV_REQUIRE(lnv_r2d_path_tessellate_stroke_(&arena, &pd, &st, &xf, true, &mesh) == LNV_OK);
                    nv = mesh.tri_count * 3u;
                    for (k = 0u; k < nv; ++k) {
                        double wt = (double)(k + 1u);
                        sx += (double)mesh.verts[k].px;
                        sy += (double)mesh.verts[k].py;
                        sc += (double)mesh.verts[k].cov;
                        wx += wt * (double)mesh.verts[k].px;
                        wy += wt * (double)mesh.verts[k].py;
                    }
                    if (mesh.tri_count != pre2235[idx].tris ||
                        fabs(sx - pre2235[idx].sx) > 1e-3 || fabs(sy - pre2235[idx].sy) > 1e-3 ||
                        fabs(sc - pre2235[idx].sc) > 1e-3 || fabs(wx - pre2235[idx].wx) > 1e-1 ||
                        fabs(wy - pre2235[idx].wy) > 1e-1) {
                        lnv_test_failf(__FILE__, __LINE__,
                                       "KI-2235 uniform s=%.2f deg=%.0f cfg=%d: tris %u vs %u, dsx=%.4f dsy=%.4f",
                                       (double)scales[si], (double)degs[ai], ci,
                                       (unsigned)mesh.tri_count, (unsigned)pre2235[idx].tris,
                                       sx - pre2235[idx].sx, sy - pre2235[idx].sy);
                    }
                }
            }
        }
        lnv_arena_destroy(&arena);
    }
#endif
    sf_destroy(&f);
    free(p);
}

static void run_stroke_transform(LnvGpuBackend backend)
{
    static const float dash[2] = {10.0f, 7.0f};
    static const LnvVec2 ring[4] = {{-50.0f, -40.0f}, {45.0f, -28.0f}, {30.0f, 36.0f}, {-38.0f, 30.0f}};
    static const double round[4] = {12.0, 12.0, 12.0, 12.0};
    SfFx f;
    int m, shape, cap;
    uint32_t i;
    SkPoly *p = (SkPoly *)malloc(sizeof(SkPoly));
    if (p == NULL || !sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) { free(p); return; }
    for (m = 0; m < 4; ++m) {
        LnvMat3 at = lnv_mat3_translate(80.0f, 60.0f), t;
        if (m == 0) t = lnv_mat3_rotate(0.5f);
        else if (m == 1) t = lnv_mat3_scale(1.35f, 0.7f);
        else if (m == 2) t = lnv_mat3_mul(lnv_mat3_rotate(-0.4f), lnv_mat3_scale(-1.0f, 0.8f));   /* mirrored */
        else t = lnv_mat3_mul(lnv_mat3_scale(1.2f, 0.75f), lnv_mat3_rotate(0.7f));                 /* sheared */
        for (shape = 0; shape < 3; ++shape) {
            for (cap = 0; cap < 2; ++cap) {
                char what[64];
                SkCase k = sk_case(lnv_canvas_shape_polyline(ring, 4u, true), 6.0f);
                k.transform = lnv_mat3_mul(at, t);
                k.stroke.dashes = dash;
                k.stroke.dash_count = 2u;
                k.stroke.dash_offset = 4.0f;
                k.stroke.stroke.cap = (LnvStrokeCap)cap;
                p->count = p->verb_count = 0u;
                if (shape == 0) {
                    for (i = 0u; i < 4u; ++i) (i == 0u ? sk_move : sk_line)(p, ring[i].x, ring[i].y);
                    sk_close(p);
                } else if (shape == 1) {
                    k.shape = lnv_canvas_shape_rounded_rect(lnv_rect(-45.0f, -30.0f, 90.0f, 60.0f), lnv_corner_radii(12.0f));
                    sk_rrect(p, -45.0, -30.0, 45.0, 30.0, round);
                } else {
                    k.shape = lnv_canvas_shape_arc(lnv_vec2(0.0f, 0.0f), 36.0f, 0.4f, 4.6f);
                    sk_arc(p, 0.0, 0.0, 36.0, 0.4, 5.0, true);
                }
                snprintf(what, sizeof(what), "matrix %d, shape %d, %s", m, shape, sk_caps[cap]);
                sk_check(&f, &k, p, what, 0.42f, 22);
            }
        }
    }
    sf_destroy(&f);
    free(p);
}

/* Half-transparent lines are nowhere darker than their colour, and without gaps where pieces meet. */
static void run_stroke_translucent(LnvGpuBackend backend)
{
    static const LnvVec2 pts[5] = {{20.0f, 20.0f}, {100.0f, 20.0f}, {100.0f, 100.0f}, {40.0f, 40.0f}, {20.0f, 100.0f}};
    static const float dash[2] = {1000.0f, 1.0f};
    LnvVec2 chart[35];
    uint32_t seed = 7u;
    SfFx f;
    int i, x, y;
    if (!sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    for (i = 0; i < 35; ++i) {   /* pieces that are shorter than the line is wide */
        seed = seed * 1664525u + 1013904223u;
        chart[i] = lnv_vec2(10.0f + 4.0f * (float)i, 60.0f + 25.0f * sinf(0.09f * (float)i) + (float)(seed >> 24) / 256.0f * 24.0f - 12.0f);
    }
    for (i = 0; i < 10; ++i) {
        SkCase k = sk_case(i < 7 ? sk_shape(i) : i == 9 ? lnv_canvas_shape_polyline(chart, 35u, false) : lnv_canvas_shape_polyline(pts, 5u, i == 8), 9.0f);
        unsigned char *once;
        int darker = 0, holes = 0, lo = 255;
        k.stroke.dashes = dash;
        k.stroke.dash_count = 2u;
        if (i == 6) k.shape.path = sk_shape(6).path;
        if (i == 9) k.stroke.stroke.join = LNV_STROKE_JOIN_ROUND;
        LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(255, 255, 255, 255), sk_draw, &k));
        sf_read(&f);
        once = (unsigned char *)malloc((size_t)SF_PITCH * SF_H);
        LNV_REQUIRE(once != NULL);
        memcpy(once, f.px, (size_t)SF_PITCH * SF_H);
        k.color = lnv_color8(0, 0, 0, 128);
        LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(255, 255, 255, 255), sk_draw, &k));
        sf_read(&f);
        for (y = 0; y < SF_H; ++y) {
            for (x = 0; x < SF_W; ++x) {
                int v = sf_at(&f, x, y)[0], w = once[(size_t)y * SF_PITCH + (size_t)x * 4u];
                if (v < lo) lo = v;
                if (v < 125) darker++;
                if (w == 0 && v > 130) holes++;
            }
        }
        /* The path has two contours that cross, and the chart lies on itself where it goes up and down within its width. */
        if ((i != 6 && i != 9 && darker != 0) || darker > (i == 9 ? 95 : 90) || holes != 0 || lo > 130) {
            lnv_test_failf(__FILE__, __LINE__, "shape %d: %d pixels darker, down to %d, %d holes", i, darker, lo, holes);
        }
        free(once);
    }
    sf_destroy(&f);
}

/* ---- Strokes of different styles in one frame ------------------------------------------------------- */

/* Eight shapes that do not touch each other. `only`: -1 = all, else that one. */
static void sk_draw_styles(LnvCanvas *c, void *user)
{
    static const float dashes[4][3] = {{7.0f, 4.0f, 0.0f}, {0.0f, 6.0f, 0.0f}, {9.0f, 3.0f, 2.0f}, {3.0f, 3.0f, 0.0f}};
    static const LnvGradientStop stops[3] = {{0.0f, {240u, 70u, 90u, 255u}}, {0.5f, {250u, 200u, 60u, 255u}}, {1.0f, {50u, 130u, 240u, 200u}}};
    const int *only = (const int *)user;
    int i;
    for (i = 0; i < 8; ++i) {
        float x = 6.0f + 40.0f * (float)(i % 4), y = 8.0f + 58.0f * (float)(i / 4);
        LnvVec2 pts[4];
        LnvCanvasPaint p = lnv_canvas_paint_solid(lnv_color8((uint8_t)(i * 30), 90, (uint8_t)(255 - i * 30), 255));
        LnvCanvasStroke s = lnv_canvas_stroke_default(1.5f + 0.5f * (float)i);
        LnvCanvasShape shape;
        if (*only >= 0 && *only != i) continue;
        pts[0] = lnv_vec2(x, y);
        pts[1] = lnv_vec2(x + 26.0f, y + 6.0f);
        pts[2] = lnv_vec2(x + 2.0f, y + 24.0f);
        pts[3] = lnv_vec2(x + 26.0f, y + 40.0f);
        s.stroke.cap = (LnvStrokeCap)(i % 3);
        s.stroke.join = (LnvStrokeJoin)((i + 1) % 3);
        if (i % 4 != 2) {
            s.dashes = dashes[i % 4];
            s.dash_count = i % 4 == 2 ? 3u : 2u;
            s.dash_offset = (float)i;
        } else {
            s.trim_start = 0.1f;
            s.trim_end = 0.8f;
        }
        if (i % 2 == 1) {
            p.paint.kind = i == 3 ? LNV_PAINT_CONIC_GRADIENT : LNV_PAINT_LINEAR_GRADIENT;
            p.paint.stops = stops;
            p.paint.stop_count = i == 5 ? 2u : 3u;
            p.paint.p0 = lnv_vec2(x + 13.0f, y + 20.0f);
            p.paint.p1 = lnv_vec2(x + 26.0f, y + 40.0f);
        }
        if (i < 2) shape = lnv_canvas_shape_rounded_rect(lnv_rect(x, y, 26.0f, 40.0f), lnv_corner_radii(7.0f * (float)i));
        else if (i == 2) shape = lnv_canvas_shape_ellipse(lnv_rect(x, y, 26.0f, 40.0f));
        else if (i == 3) shape = lnv_canvas_shape_arc(lnv_vec2(x + 13.0f, y + 20.0f), 13.0f, 0.5f, 4.0f);
        else if (i == 4) shape = lnv_canvas_shape_line(pts[0], pts[3]);
        else shape = lnv_canvas_shape_polyline(pts, 4u, i == 6);
        lnv_canvas_stroke_shape(c, &shape, &s, &p);
    }
}

/* A line, then another one and a polyline that share a style: a polyline keeps its style at a place that can be bound. */
static void sk_draw_shared(LnvCanvas *c, void *user)
{
    static const float dashes[2] = {7.0f, 4.0f};
    static const LnvVec2 pts[4] = {{60.0f, 20.0f}, {100.0f, 100.0f}, {120.0f, 20.0f}, {150.0f, 90.0f}};
    const int *only = (const int *)user;
    int i;
    for (i = 0; i < 3; ++i) {
        LnvCanvasPaint p = lnv_canvas_paint_solid(i == 0 ? lnv_color8(200, 30, 60, 255) : lnv_color8(20, 90, 220, 255));
        LnvCanvasStroke s = lnv_canvas_stroke_default(4.0f);
        LnvCanvasShape shape = i == 2 ? lnv_canvas_shape_polyline(pts, 4u, false) :
                               lnv_canvas_shape_line(lnv_vec2(10.0f + 20.0f * (float)i, 10.0f), lnv_vec2(16.0f + 20.0f * (float)i, 110.0f));
        if (*only >= 0 && *only != i) continue;
        s.dashes = dashes;
        s.dash_count = 2u;
        lnv_canvas_stroke_shape(c, &shape, &s, &p);
    }
}

static LnvRender2DImage sk_image;

/* Two strokes and a fill between them, all with one pattern: the record of the fill is the beginning of that of the strokes. */
static void sk_draw_between(LnvCanvas *c, void *user)
{
    static const float dashes[2] = {9.0f, 5.0f};
    const int *only = (const int *)user;
    int i;
    for (i = 0; i < 3; ++i) {
        LnvCanvasPaint p = lnv_canvas_paint_pattern(sk_image);
        LnvCanvasStroke s = lnv_canvas_stroke_default(5.0f);
        LnvCanvasShape shape = lnv_canvas_shape_rect(lnv_rect(10.0f + 50.0f * (float)i, 20.0f, 38.0f, 70.0f));
        if (*only >= 0 && *only != i) continue;
        s.dashes = dashes;
        s.dash_count = 2u;
        if (i == 1) lnv_canvas_fill_shape(c, &shape, &p);
        else lnv_canvas_stroke_shape(c, &shape, &s, &p);
    }
}

static void sk_expect_apart(SfFx *f, SfDraw draw, int count, const char *what)
{
    static unsigned char apart[(size_t)SF_PITCH * SF_H];
    int i, only;
    memset(apart, 0, sizeof(apart));
    for (only = 0; only < count; ++only) {
        LNV_CHECK_OK(sf_render(f, 1.0f, lnv_color8(0, 0, 0, 0), draw, &only));
        sf_read(f);
        for (i = 0; i < (int)sizeof(apart); ++i) apart[i] = (unsigned char)(apart[i] + f->px[i]);
    }
    only = -1;
    LNV_CHECK_OK(sf_render(f, 1.0f, lnv_color8(0, 0, 0, 0), draw, &only));
    sf_read(f);
    sf_expect_same(f, apart, what);
}

static void run_stroke_styles(LnvGpuBackend backend)
{
    SfFx f;
    if (!sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    sk_expect_apart(&f, sk_draw_styles, 8, "styles, together and one by one");
    sk_expect_apart(&f, sk_draw_shared, 3, "a shared style, together and one by one");
    {
        static const uint8_t px[16] = {240, 70, 90, 255, 50, 130, 240, 255, 30, 200, 60, 255, 250, 200, 60, 255};
        LnvRender2DImageDesc d = lnv_render2d_image_desc_default();
        d.width = d.height = 2u;
        d.pixels = px;
        LNV_CHECK_OK(lnv_render2d_image_create(f.r2d, &d, &sk_image));
    }
    sk_expect_apart(&f, sk_draw_between, 3, "a fill between, together and one by one");
    sf_destroy(&f);
}

/* ---- Many lines, many dashes, long paths ---------------------------------------------------------- */

typedef struct SkMany {
    int kind;                  /* 0: lines; 1: one path of `count` pieces */
    int count;
    float offset;
    const float *dashes;
    LnvVec2 *pts;
    LnvPathVerb *verbs;
    LnvColor8 color;
    float dx;
} SkMany;

static void sk_draw_many(LnvCanvas *c, void *user)
{
    const SkMany *m = (const SkMany *)user;
    LnvCanvasStroke s = lnv_canvas_stroke_default(2.0f);
    LnvCanvasPaint ink = lnv_canvas_paint_solid(m->color);
    int i;
    s.dashes = m->dashes;
    s.dash_count = 2u;
    s.dash_offset = m->offset;
    if (m->kind == 0) {
        for (i = 0; i < m->count; ++i) {
            float y = 2.0f + 116.0f * (float)i / (float)m->count;
            LnvCanvasShape l = lnv_canvas_shape_line(lnv_vec2(4.0f, y), lnv_vec2(150.0f, y + 1.0f));
            lnv_canvas_stroke_shape(c, &l, &s, &ink);
        }
    } else {
        LnvPathData p;
        LnvCanvasShape l;
        memset(&p, 0, sizeof(p));
        p.verbs = m->verbs;
        p.verb_count = (uint32_t)m->count + 1u;
        p.points = m->pts;
        p.point_count = (uint32_t)m->count + 1u;
        l = lnv_canvas_shape_path(&p);
        {
            LnvMat3 move = lnv_mat3_translate(m->dx, 0.0f);
            lnv_canvas_push_transform(c, &move);
        }
        lnv_canvas_stroke_shape(c, &l, &s, &ink);
        lnv_canvas_pop(c);
    }
}

/* A large rectangle is a frame of four instances, unless it is turned; what is seen is the same as with one. */
static void sk_expect_frames(SfFx *f)
{
    static const float dash[2] = {9.0f, 6.0f};
    static const struct { float x, y, w, h, r, sx, sy, turn; uint32_t instances; } cases[8] = {
        {8.0f, 6.0f, 140.0f, 104.0f, 0.0f, 1.0f, 1.0f, 0.0f, 4u},   {8.3f, 6.7f, 140.0f, 104.0f, 12.0f, 1.0f, 1.0f, 0.0f, 4u},
        {-150.25f, 5.25f, 140.0f, 104.0f, 7.0f, -1.0f, 1.0f, 0.0f, 4u}, {10.0f, -80.2f, 110.0f, 75.0f, 9.0f, 1.3f, -1.4f, 0.0f, 4u},
        {30.0f, 30.0f, 40.0f, 40.0f, 0.0f, 1.0f, 1.0f, 0.0f, 1u},   {8.0f, 6.0f, 140.0f, 104.0f, 50.0f, 1.0f, 1.0f, 0.0f, 1u},
        {40.0f, -10.0f, 90.0f, 80.0f, 5.0f, 1.0f, 1.0f, 0.4f, 1u},  {8.0f, 6.0f, 140.0f, 104.0f, 3.0f, 1.0f, 1.0f, 0.0f, 4u}};
    LnvRender2DStats st = lnv_render2d_stats_init();
    int i, x, y;
    for (i = 0; i < 8; ++i) {
        SkCase k = sk_case(lnv_canvas_shape_rounded_rect(lnv_rect(cases[i].x, cases[i].y, cases[i].w, cases[i].h), lnv_corner_radii(cases[i].r)), 7.0f);
        int darker = 0, seen = 0;
        k.stroke.dashes = dash;
        k.stroke.dash_count = i == 7 ? 0u : 2u;
        k.stroke.trim_end = 0.97f;
        k.stroke.stroke.cap = LNV_STROKE_CAP_ROUND;
        k.transform = lnv_mat3_mul(lnv_mat3_rotate(cases[i].turn), lnv_mat3_scale(cases[i].sx, cases[i].sy));
        k.color = lnv_color8(0, 0, 0, 128);
        LNV_CHECK_OK(sf_render(f, 1.0f, lnv_color8(255, 255, 255, 255), sk_draw, &k));
        lnv_render2d_stats(f->r2d, &st);
        LNV_CHECK_EQ_U64(st.instances, cases[i].instances);
        sf_read(f);
        for (y = 0; y < SF_H; ++y) {
            for (x = 0; x < SF_W; ++x) {
                darker += sf_at(f, x, y)[0] < 125;   /* drawn twice */
                seen += sf_at(f, x, y)[0] < 200;
            }
        }
        if (darker != 0 || seen < 300) lnv_test_failf(__FILE__, __LINE__, "frame %d: %d pixels are drawn twice, %d are seen", i, darker, seen);
    }
}

/* A long zigzag line. `user`: 0, or what is different. */
static void sk_draw_zigzag(LnvCanvas *c, void *user)
{
    static const float dashes[2] = {31.0f, 9.0f};
    static LnvVec2 pts[300];
    const int v = *(const int *)user;
    LnvCanvasStroke s = lnv_canvas_stroke_default(v == 1 ? 3.0f : 2.0f);
    LnvCanvasPaint ink = lnv_canvas_paint_solid(lnv_color8(0, 0, 0, 255));
    LnvCanvasShape shape;
    LnvMat3 m = v == 7 ? lnv_mat3_scale(0.9f, 1.0f) : lnv_mat3_identity();
    int i;
    for (i = 0; i < 300; ++i) {
        pts[i] = lnv_vec2(8.0f + (float)(i % 30) * 4.8f, 6.0f + (float)(i / 30) * 11.0f + (i % 2 == 0 ? 0.0f : 7.0f));
    }
    if (v == 6) pts[140].y += 3.0f;
    shape = lnv_canvas_shape_polyline(pts, 300u, v == 2 || v == 8);
    s.dashes = dashes;
    s.dash_count = 2u;
    s.stroke.cap = v == 3 ? LNV_STROKE_CAP_SQUARE : LNV_STROKE_CAP_BUTT;
    s.stroke.join = v == 4 ? LNV_STROKE_JOIN_BEVEL : LNV_STROKE_JOIN_MITER;
    s.stroke.miter_limit = v == 5 ? 1.0f : 8.0f;
    if (v == 8) s.flags = LNV_CANVAS_STROKE_FIT_DASHES;
    lnv_canvas_push_transform(c, &m);
    lnv_canvas_stroke_shape(c, &shape, &s, &ink);
    lnv_canvas_pop(c);
}

/* What is kept of a line is only used for the same line. */
static void sk_expect_keys(SfFx *f)
{
    static const char *const names[9] = {"", "width", "closed", "cap", "join", "miter limit", "a point", "transform", "fitted dashes"};
    const size_t bytes = (size_t)SF_PITCH * SF_H;
    unsigned char *seen = (unsigned char *)malloc(bytes * 9u);
    LnvRender2DStats st = lnv_render2d_stats_init();
    int pass, i, v = 0;
    LNV_REQUIRE(seen != NULL);
    for (pass = 0; pass < 2; ++pass) {
        lnv_render2d_destroy(f->r2d);
        f->r2d = NULL;
        LNV_REQUIRE(lnv_render2d_create(f->dev, NULL, &f->r2d) == LNV_OK);
        for (v = 0, i = 0; pass == 0 && i < 3; ++i) LNV_CHECK_OK(sf_render(f, 1.0f, lnv_color8(255, 255, 255, 255), sk_draw_zigzag, &v));
        for (v = 1; v < 9; ++v) {
            LNV_CHECK_OK(sf_render(f, 1.0f, lnv_color8(255, 255, 255, 255), sk_draw_zigzag, &v));
            sf_read(f);
            if (pass == 0) memcpy(seen + bytes * (size_t)v, f->px, bytes);
            else sf_expect_same(f, seen + bytes * (size_t)v, names[v]);
        }
    }
    for (v = 0, i = 0; i < 3; ++i) LNV_CHECK_OK(sf_render(f, 1.0f, lnv_color8(255, 255, 255, 255), sk_draw_zigzag, &v));
    lnv_render2d_stats(f->r2d, &st);
    LNV_CHECK(st.upload_bytes < 34000u);   /* it is kept: only the table of styles */
    sf_read(f);
    memcpy(seen, f->px, bytes);
    LNV_CHECK_OK(lnv_gpu_device_simulate_loss(f->dev));
    LNV_CHECK_OK(lnv_gpu_device_recover(f->dev));
    for (i = 0; i < 3; ++i) {
        LNV_CHECK_OK(sf_render(f, 1.0f, lnv_color8(255, 255, 255, 255), sk_draw_zigzag, &v));
        sf_read(f);
        sf_expect_same(f, seen, "after the loss of the device");
    }
    lnv_render2d_stats(f->r2d, &st);
    LNV_CHECK(st.upload_bytes < 34000u);
    for (v = 1, i = 0; i < 12; ++i) LNV_CHECK_OK(sf_render(f, 1.0f, lnv_color8(255, 255, 255, 255), sk_draw_zigzag, &v));
    v = 0;   /* not drawn for a while: gone */
    LNV_CHECK_OK(sf_render(f, 1.0f, lnv_color8(255, 255, 255, 255), sk_draw_zigzag, &v));
    lnv_render2d_stats(f->r2d, &st);
    LNV_CHECK(st.upload_bytes > 34000u);
    free(seen);
}

/* More long lines in one frame than are kept. */
static void sk_draw_forty(LnvCanvas *c, void *user)
{
    SkCase k = *(const SkCase *)user;
    int i;
    for (i = 0; i < 40; ++i) {
        k.transform = lnv_mat3_translate(1.7f * (float)i - 30.0f, 0.9f * (float)i - 20.0f);
        k.color = lnv_color8((uint8_t)(6 * i), (uint8_t)(255 - 6 * i), 0, 255);
        sk_draw(c, &k);
    }
}

/* A long path that is kept: then another part of it is drawn, its dashes are fitted, one of its points moves at the same address. */
static void sk_expect_kept_path(SfFx *f)
{
    static const char *const names[6] = {"kept", "kept, a part of it", "kept, dashes and a part", "a point has moved", "kept, then fitted", "forty in a frame"};
    static const float dash[2] = {9.0f, 7.0f};
    const size_t bytes = (size_t)SF_PITCH * SF_H;
    unsigned char *seen = (unsigned char *)malloc(bytes);
    LnvPathVerb verbs[403];
    LnvVec2 pts[402];
    LnvRender2DStats st = lnv_render2d_stats_init();
    LnvPathData path;
    int v, i;
    LNV_REQUIRE(seen != NULL);
    for (i = 0; i < 402; ++i) {   /* two contours */
        double a = i * 0.031;
        pts[i] = lnv_vec2((float)(80.0 + (i < 250 ? 60.0 : 25.0) * cos(a)), (float)(60.0 + (i < 250 ? 45.0 : 20.0) * sin(1.3 * a)));
        verbs[i] = (LnvPathVerb)(i == 0 || i == 250 ? LNV_PATH_MOVE_TO : LNV_PATH_LINE_TO);
    }
    memset(&path, 0, sizeof(path));
    path.verbs = verbs;
    path.verb_count = 402u;
    path.points = pts;
    path.point_count = 402u;
    verbs[402] = LNV_PATH_CLOSE;
    for (v = 0; v < 6; ++v) {
        SkCase k = sk_case(lnv_canvas_shape_path(&path), 3.0f);
        SfDraw draw = v == 5 ? sk_draw_forty : sk_draw;
        if (v == 4) { path.verb_count = 403u; k.stroke.dashes = dash; k.stroke.dash_count = 2u; }
        for (i = 0; i < 3; ++i) LNV_CHECK_OK(sf_render(f, 1.0f, lnv_color8(255, 255, 255, 255), draw, &k));
        lnv_render2d_stats(f->r2d, &st);
        if (v != 5) LNV_CHECK(st.upload_bytes < 34000u);
        if (v == 1 || v == 2) { k.stroke.trim_start = 0.3f; k.stroke.trim_end = 0.8f; }
        if (v == 2) { k.stroke.dashes = dash; k.stroke.dash_count = 2u; }
        if (v == 3) pts[100] = lnv_vec2(12.0f, 100.0f);
        if (v == 4) k.stroke.flags = LNV_CANVAS_STROKE_FIT_DASHES;
        LNV_CHECK_OK(sf_render(f, 1.0f, lnv_color8(255, 255, 255, 255), draw, &k));
        sf_read(f);
        memcpy(seen, f->px, bytes);
        k.stroke.stroke.miter_limit = 4.001f + 0.001f * (float)v;   /* the same picture, but nothing that is kept: 0 means 4 */
        LNV_CHECK_OK(sf_render(f, 1.0f, lnv_color8(255, 255, 255, 255), draw, &k));
        sf_read(f);
        sf_expect_same(f, seen, names[v]);
    }
    free(seen);
}

static void run_stroke_many(LnvGpuBackend backend)
{
    static const float dash[2] = {5.0f, 3.0f};
    LnvRender2DStats st = lnv_render2d_stats_init();
    LnvAllocStats a0, a1;
    SkMany m;
    SfFx f;
    int i;
    unsigned char *fresh = (unsigned char *)malloc((size_t)SF_PITCH * SF_H);
    memset(&a0, 0, sizeof(a0));
    memset(&m, 0, sizeof(m));
    m.count = 6000;
    m.dashes = dash;
    m.color = lnv_color8(0, 0, 0, 255);
    m.pts = (LnvVec2 *)malloc(6001u * sizeof(LnvVec2));
    m.verbs = (LnvPathVerb *)malloc(6001u * sizeof(LnvPathVerb));
    LNV_REQUIRE(fresh != NULL && m.pts != NULL && m.verbs != NULL);
    for (i = 0; i <= 6000; ++i) {   /* a spiral */
        double a = i * 0.01, r = 3.0 + i * 0.009;
        m.pts[i] = lnv_vec2((float)(80.0 + r * cos(a)), (float)(60.0 + r * sin(a)));
        m.verbs[i] = (LnvPathVerb)(i == 0 ? LNV_PATH_MOVE_TO : LNV_PATH_LINE_TO);
    }
    if (sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) {
        m.count = 1000;
        LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(255, 255, 255, 255), sk_draw_many, &m));
        lnv_render2d_stats(f.r2d, &st);
        LNV_CHECK_EQ_U64(st.batches, 1u);
        LNV_CHECK_EQ_U64(st.instances, 1000u);

        sk_expect_frames(&f);
        sk_expect_keys(&f);
        sk_expect_kept_path(&f);
        /* A long path is sent to the GPU twice, then only its style: also with another offset or colour. */
        m.kind = 1;
        m.count = 6000;
        for (i = 0; i < 12; ++i) {
            m.offset = -0.7f * (float)i;
            m.color = lnv_color8(0, (uint8_t)(i * 9), 0, 255);
            LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(255, 255, 255, 255), sk_draw_many, &m));
            lnv_render2d_stats(f.r2d, &st);
            LNV_CHECK_EQ_U64(st.batches, 1u);
            LNV_CHECK_EQ_U64(st.instances, 6000u);
            if (i < 2) LNV_CHECK(st.upload_bytes > 6000u * 128u);
            else LNV_CHECK(st.upload_bytes < 40000u);
            if (i == 5) lnv_tracking_allocator_stats(&f.tracker, &a0);
        }
        lnv_tracking_allocator_stats(&f.tracker, &a1);
        LNV_CHECK_EQ_U64(a1.total_count, a0.total_count);
        sf_read(&f);
        memcpy(fresh, f.px, (size_t)SF_PITCH * SF_H);
        /* What is kept looks like what is made new. */
        lnv_render2d_destroy(f.r2d);
        f.r2d = NULL;
        LNV_REQUIRE(lnv_render2d_create(f.dev, NULL, &f.r2d) == LNV_OK);
        LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(255, 255, 255, 255), sk_draw_many, &m));
        sf_read(&f);
        sf_expect_same(&f, fresh, "kept geometry");
        /* A path that moves is another one in each frame, and nothing piles up. */
        for (i = 0; i < 80; ++i) {
            m.dx = 0.25f * (float)i;
            LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(255, 255, 255, 255), sk_draw_many, &m));
        }
        sf_destroy(&f);
    }
    free(fresh);
    free(m.pts);
    free(m.verbs);
}

/* So many dashes that nobody sees them: an even tone, and no more work. */
static void run_stroke_dense(LnvGpuBackend backend)
{
    static const float lens[5] = {0.4f, 1e-2f, 1e-6f, 1e-12f, 1e-38f};
    SfFx f;
    int i, cap, x, y;
    if (!sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    for (i = 0; i < 5; ++i) {
        for (cap = 0; cap < 2; ++cap) {
            float dash[2];
            SkCase k = sk_case(lnv_canvas_shape_line(lnv_vec2(10.0f, 60.0f), lnv_vec2(150.0f, 60.0f)), 20.0f);
            dash[0] = lens[i];
            dash[1] = lens[i] * 3.0f;
            k.stroke.dashes = dash;
            k.stroke.dash_count = 2u;
            k.stroke.stroke.cap = (LnvStrokeCap)cap;
            k.stroke.dash_offset = 0.123f;
            LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(255, 255, 255, 255), sk_draw, &k));
            sf_read(&f);
            for (y = 53; y < 67; ++y) {
                for (x = 20; x < 140; ++x) {
                    int v = sf_at(&f, x, y)[0], want = cap ? 0 : 191;
                    if (abs(v - want) > (i == 0 ? 60 : 3)) {
                        lnv_test_failf(__FILE__, __LINE__, "dashes of %g, %s: %d at (%d, %d)", (double)lens[i], sk_caps[cap], v, x, y);
                        x = 140;
                        y = 67;
                    }
                }
            }
        }
    }
    {   /* a thin line between two rows: half of it in each, and of that 0.1 + 0.2 for the caps in every 0.8 */
        static const float fine[2] = {0.1f, 0.7f};
        SkCase k = sk_case(lnv_canvas_shape_line(lnv_vec2(10.0f, 60.0f), lnv_vec2(150.0f, 60.0f)), 0.2f);
        k.stroke.dashes = fine;
        k.stroke.dash_count = 2u;
        k.stroke.stroke.cap = LNV_STROKE_CAP_SQUARE;
        LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(255, 255, 255, 255), sk_draw, &k));
        sf_read(&f);
        for (x = 20; x < 140; x += 7) {
            LNV_CHECK(abs(sf_at(&f, x, 59)[0] - 245) <= 2);
            LNV_CHECK(abs(sf_at(&f, x, 60)[0] - 245) <= 2);
        }
    }
    sf_destroy(&f);
}

/* ---- Errors ---------------------------------------------------------------------------------------- */

typedef struct SkBad {
    LnvContext *ctx;
    LnvCanvasShape shape;
    LnvCanvasStroke stroke;
    LnvCanvasPaint paint;
} SkBad;

static void sk_draw_bad(LnvCanvas *c, void *user)
{
    const SkBad *b = (const SkBad *)user;
    lnv_canvas_stroke_shape(c, &b->shape, &b->stroke, &b->paint);
    if (lnv_canvas_error(c) == LNV_ERR_UNSUPPORTED) LNV_CHECK(strstr(lnv_context_last_error(b->ctx), "lnv_path_stroke_to_outline") != NULL);
}

static void run_stroke_validation(LnvGpuBackend backend)
{
    static const float bad_dash[2] = {3.0f, -1.0f}, nan_dash[2] = {NAN, 2.0f}, big[2] = {3e38f, 3e38f}, ok[2] = {4.0f, 4.0f};
    static float many[65];
    LnvGradientStop stops[2];
    SfFx f;
    int i;
    if (!sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    stops[0].offset = 0.0f;
    stops[0].color = lnv_color8(255, 0, 0, 255);
    stops[1].offset = 1.0f;
    stops[1].color = lnv_color8(0, 0, 255, 255);
    for (i = 0; i < 40; ++i) {
        SkBad b;
        LnvResult want = LNV_ERR_INVALID_ARGUMENT, got;
        b.ctx = f.ctx;
        b.shape = sk_shape(0);
        b.stroke = lnv_canvas_stroke_default(4.0f);
        b.stroke.dashes = ok;
        b.stroke.dash_count = 2u;
        b.paint = lnv_canvas_paint_solid(lnv_color8(0, 0, 0, 255));
        switch (i) {
        case 0: b.shape.size = 4u; break;
        case 1: b.stroke.size = 8u; break;
        case 2: b.paint.size = 8u; break;
        case 3: b.shape.kind = 7u; break;
        case 4: b.shape.rect.w = NAN; break;
        case 5: b.stroke.stroke.width = -1.0f; break;
        case 6: b.stroke.stroke.width = INFINITY; break;
        case 7: b.stroke.flags = 2u; break;
        case 8: b.stroke.dashes = bad_dash; break;
        case 9: b.stroke.dashes = nan_dash; break;
        case 10: b.stroke.dashes = NULL; break;
        case 11: b.stroke.dashes = many; b.stroke.dash_count = 65u; want = LNV_ERR_LIMIT_EXCEEDED; break;
        case 12: b.stroke.dash_offset = NAN; break;
        case 13: b.stroke.trim_start = NAN; break;
        case 14: b.stroke.trim_offset = INFINITY; break;
        case 15: b.paint.flags = 4u; break;
        case 16: b.paint.paint.kind = 6u; break;
        case 17: b.paint.transform.m[0] = NAN; break;
        case 18: b.paint.paint.kind = LNV_PAINT_PATTERN; break;                 /* no image */
        case 19: b.paint = lnv_canvas_paint_diamond(lnv_vec2(1, 1), 0.0f, stops, 2u); break;
        case 20: b.shape = lnv_canvas_shape_path(NULL); break;
        case 21: b.shape = lnv_canvas_shape_polyline(NULL, 3u, false); break;
        case 22: b.shape = lnv_canvas_shape_polyline(NULL, 1025u, false); want = LNV_ERR_LIMIT_EXCEEDED; break;
        case 23: b.shape = lnv_canvas_shape_arc(lnv_vec2(0, 0), -1.0f, 0.0f, 1.0f); break;
        case 24: b.shape = sk_shape(4); b.stroke.stroke.align = LNV_STROKE_INSIDE; want = LNV_ERR_UNSUPPORTED; break;
        case 25: b.shape = sk_shape(6); b.stroke.stroke.align = LNV_STROKE_OUTSIDE; want = LNV_ERR_UNSUPPORTED; break;
        case 26: b.shape = sk_shape(5); b.stroke.stroke.align = LNV_STROKE_OUTSIDE; want = LNV_ERR_UNSUPPORTED; break;
        case 27: b.shape = sk_shape(3); b.stroke.stroke.align = LNV_STROKE_INSIDE; want = LNV_ERR_UNSUPPORTED; break;
        /* From here on it is only strange. */
        case 28: b.stroke.stroke.width = 0.0f; want = LNV_OK; break;
        case 29: b.stroke.dashes = big; b.stroke.dash_offset = 1e38f; want = LNV_OK; break;
        case 30: b.shape = lnv_canvas_shape_line(lnv_vec2(-3e38f, 0), lnv_vec2(3e38f, 50)); want = LNV_ERR_LIMIT_EXCEEDED; break;   /* its length is infinite */
        case 31: b.shape = lnv_canvas_shape_rect(lnv_rect(-1e30f, -1e30f, 2e30f, 2e30f)); want = LNV_OK; break;
        case 32: b.shape.rect.w = 0.0f; want = LNV_OK; break;
        case 33: b.shape = lnv_canvas_shape_polyline(NULL, 0u, true); want = LNV_OK; break;
        case 34: b.stroke.trim_start = 0.7f; b.stroke.trim_end = 0.2f; want = LNV_OK; break;
        case 35: b.paint.transform.m[0] = b.paint.transform.m[1] = 0.0f; want = LNV_OK; break;
        case 36: b.shape = lnv_canvas_shape_arc(lnv_vec2(50, 50), 1e-20f, 0.0f, 1e30f); want = LNV_OK; break;
        case 37: b.shape = lnv_canvas_shape_ellipse(lnv_rect(10, 10, 1e-20f, 50)); want = LNV_OK; break;
        case 38: b.stroke.stroke.width = 1e30f; want = LNV_OK; break;
        default: b.stroke.stroke.width = 1e-30f; want = LNV_OK; break;
        }
        got = sf_render(&f, 1.0f, lnv_color8(255, 255, 255, 255), sk_draw_bad, &b);
        if (got != want) lnv_test_failf(__FILE__, __LINE__, "case %d: %d instead of %d: %s", i, (int)got, (int)want, lnv_context_last_error(f.ctx));
        /* The next frame does not know of it. */
        b.shape = sk_shape(0);
        b.stroke = lnv_canvas_stroke_default(4.0f);
        b.stroke.dashes = ok;
        b.stroke.dash_count = 2u;
        b.paint = lnv_canvas_paint_solid(lnv_color8(0, 0, 0, 255));
        LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(255, 255, 255, 255), sk_draw_bad, &b));
    }
    sf_destroy(&f);
}

static void sk_draw_all(LnvCanvas *c, void *user)
{
    static const float dash[2] = {6.0f, 4.0f};
    LnvCanvasStroke s = lnv_canvas_stroke_default(3.0f);
    LnvCanvasPaint ink = lnv_canvas_paint_solid(lnv_color8(200, 30, 60, 200));
    int i;
    (void)user;
    s.dashes = dash;
    s.dash_count = 2u;
    for (i = 0; i < 7; ++i) {
        LnvCanvasShape shape = sk_shape(i);
        lnv_canvas_stroke_shape(c, &shape, &s, &ink);
    }
    {
        LnvCanvasCurve q[3];
        LnvPathData path;
        LnvPathVerb verbs[2] = {LNV_PATH_MOVE_TO, LNV_PATH_CUBIC_TO};
        LnvPaint plain = lnv_paint_solid(lnv_color8(0, 90, 0, 255));
        for (i = 0; i < 3; ++i) {
            q[i].p[0] = lnv_vec2(5.0f, 20.0f * (float)i);
            q[i].p[1] = lnv_vec2(900.0f * (float)i, 10.0f);
            q[i].p[2] = lnv_vec2(-20.0f, 110.0f);
            q[i].p[3] = lnv_vec2(150.0f, 100.0f);
            q[i].from = lnv_color8(0, 0, 200, 255);
            q[i].to = lnv_color8(200, 100, 0, 90);
            q[i].width = 2.0f + (float)i;
        }
        lnv_canvas_stroke_curves(c, q, 3u);
        memset(&path, 0, sizeof(path));
        path.verbs = verbs;
        path.verb_count = 2u;
        path.points = q[1].p;
        path.point_count = 4u;
        s.stroke.width = 5.0f;
        lnv_canvas_stroke_path(c, &path, &s.stroke, &plain);
    }
}

/* The second time that a long line comes it is kept in a buffer of its own. If there is no memory for that, it is drawn all the same,
 * from the memory of the frame, and the buffer is not asked for in every frame. */
static void sk_expect_no_buffer(SfFx *f)
{
    unsigned char *want = (unsigned char *)malloc((size_t)SF_PITCH * SF_H);
    LnvRender2DStats st = lnv_render2d_stats_init();
    LnvVec2 pts[400];
    SkCase k;
    int i, n, without = 0;
    LNV_REQUIRE(want != NULL);
    for (i = 0; i < 400; ++i) pts[i] = lnv_vec2(8.0f + 0.36f * (float)i, 60.0f + 45.0f * sinf(0.05f * (float)i));
    k = sk_case(lnv_canvas_shape_polyline(pts, 400u, false), 3.0f);
    for (i = 0; i < 12; ++i) {
        SkCase other = k;
        LnvResult r, at_once;
        bool kept;
        k.transform = lnv_mat3_translate(0.0f, 0.75f * (float)i);   /* another line, which has not been seen yet */
        LNV_CHECK_OK(sf_render(f, 1.0f, lnv_color8(255, 255, 255, 255), sk_draw, &k));
        sf_read(f);
        memcpy(want, f->px, (size_t)SF_PITCH * SF_H);
        for (n = 1; n <= 4; ++n) {   /* so that the memory of the frame does not hold the same line already */
            other.transform = lnv_mat3_translate(2.0f * (float)n, -3.0f - (float)i);
            LNV_CHECK_OK(sf_render(f, 1.0f, lnv_color8(255, 255, 255, 255), sk_draw, &other));
        }
        lnv_tracking_allocator_fail_after(&f->tracker, i);
        r = sf_render(f, 1.0f, lnv_color8(255, 255, 255, 255), sk_draw, &k);
        lnv_tracking_allocator_fail_after(&f->tracker, -1);
        at_once = r;
        for (n = 0; n < 3; ++n) {
            if (n > 0) r = sf_render(f, 1.0f, lnv_color8(255, 255, 255, 255), sk_draw, &k);
            if (r != LNV_OK && n == 0) continue;
            LNV_CHECK_OK(r);
            sf_read(f);
            sf_expect_same(f, want, "without a buffer");
        }
        lnv_render2d_stats(f->r2d, &st);
        kept = st.upload_bytes < 34000u;
        if (!kept) LNV_CHECK_OK(at_once);   /* also in the frame in which there is no memory for the buffer */
        without += !kept;
        if (kept && r == LNV_OK && i > 8) break;
    }
    LNV_CHECK(without >= 1 && i < 12);   /* it has failed there, and not only somewhere else */
    free(want);
}

/* Every allocation fails once; afterwards the same canvas draws the same picture. The device is lost, too. */
static void run_stroke_memory(LnvGpuBackend backend)
{
    unsigned char *want = (unsigned char *)malloc((size_t)SF_PITCH * SF_H);
    SfFx f;
    int i, failed = 0;
    LNV_REQUIRE(want != NULL);
    if (sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) {
        LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(255, 255, 255, 255), sk_draw_all, NULL));
        sf_read(&f);
        memcpy(want, f.px, (size_t)SF_PITCH * SF_H);
        for (i = 0; i < 60; i += sf_failure_step(backend, 5)) {
            LnvResult r;
            lnv_render2d_destroy(f.r2d);
            f.r2d = NULL;
            LNV_REQUIRE(lnv_render2d_create(f.dev, NULL, &f.r2d) == LNV_OK);
            lnv_tracking_allocator_fail_after(&f.tracker, i);
            r = sf_render(&f, 1.0f, lnv_color8(255, 255, 255, 255), sk_draw_all, NULL);
            lnv_tracking_allocator_fail_after(&f.tracker, -1);
            if (r == LNV_OK) break;
            failed++;
            if (r != LNV_ERR_OUT_OF_MEMORY) lnv_test_failf(__FILE__, __LINE__, "allocation %d: %d", i, (int)r);
            LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(255, 255, 255, 255), sk_draw_all, NULL));
            sf_read(&f);
            sf_expect_same(&f, want, "after allocation");
        }
        LNV_CHECK(failed > 0 && i > 3 && i < 60);
        sk_expect_no_buffer(&f);
        LNV_CHECK_OK(lnv_gpu_device_simulate_loss(f.dev));
        LNV_CHECK_OK(lnv_gpu_device_recover(f.dev));
        LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(255, 255, 255, 255), sk_draw_all, NULL));
        sf_read(&f);
        sf_expect_same(&f, want, "after the loss of the device");
        sf_destroy(&f);
    }
    free(want);
}

/* ---- lnv_canvas_stroke_curves (RFC-0029 §5.6.4) ---- */

static LnvCanvasCurve sk_curve(const float p[8], float width)
{
    LnvCanvasCurve q;
    int i;
    for (i = 0; i < 4; ++i) q.p[i] = lnv_vec2(p[2 * i], p[2 * i + 1]);
    q.from = q.to = lnv_color8(0, 0, 0, 255);
    q.width = width;
    return q;
}

static void sk_poly_curve(SkPoly *p, const float q[8])
{
    int i;
    p->count = p->verb_count = 0u;
    for (i = 0; i <= 120; ++i) {
        double t = i / 120.0, u = 1.0 - t, b0 = u * u * u, b1 = 3.0 * u * u * t, b2 = 3.0 * u * t * t, b3 = t * t * t;
        (i == 0 ? sk_move : sk_line)(p, b0 * q[0] + b1 * q[2] + b2 * q[4] + b3 * q[6], b0 * q[1] + b1 * q[3] + b2 * q[5] + b3 * q[7]);
    }
}

/* No pixel is drawn twice: what is translucent has the coverage of what is not, times its alpha. */
static void sk_expect_once(SfFx *f, SkCase *k, LnvCanvasCurve *q, const char *what, int bends)
{
    unsigned char *want = (unsigned char *)malloc((size_t)SF_PITCH * SF_H);
    int x, y, n = 0, max = 0, at_x = 0, at_y = 0;
    LNV_REQUIRE(want != NULL);
    memcpy(want, f->px, (size_t)SF_PITCH * SF_H);   /* the last picture: black on white */
    q->from.a = q->to.a = 128u;
    LNV_CHECK_OK(sf_render(f, k->scale, lnv_color8(255, 255, 255, 255), sk_draw, k));
    sf_read(f);
    q->from.a = q->to.a = 255u;
    for (y = 0; y < SF_H; ++y) {
        for (x = 0; x < SF_W; ++x) {
            double cov = 255.0 - want[(size_t)y * SF_PITCH + (size_t)x * 4u], got = 255.0 - sf_at(f, x, y)[0];
            int d = (int)(fabs(got - cov * 128.0 / 255.0) + 0.5);
            if (d > 2) n++;
            if (d <= max) continue;
            max = d;
            at_x = x;
            at_y = y;
        }
    }
    if (n > bends || max > 115) lnv_test_failf(__FILE__, __LINE__, "%s, translucent: %d pixels off, up to %d at (%d, %d)", what, n, max, at_x, at_y);
    free(want);
}

static void run_curves_shape(LnvGpuBackend backend)
{
    static const float all[8][8] = {
        {20, 20, 80, 20, 80, 95, 140, 95},      /* a wire */
        {20, 90, 60, -20, 110, -10, 140, 100},  /* a hill */
        {130, 20, 10, 10, 10, 110, 130, 100},   /* a C */
        {15, 30, 150, 110, 5, 110, 140, 25},    /* with a loop */
        {20, 60, 20, 60, 140, 40, 140, 40},     /* straight, control points on the ends */
        {20, 100, 20, 100, 60, 20, 140, 30},    /* one of them */
        {140, 20, 100, 90, 20, 90, 20, 90},     /* the other */
        {70, 50, 74, 50, 74, 56, 80, 56},       /* a short one */
    };
    static const float widths[5] = {0.5f, 1.0f, 2.0f, 5.0f, 9.0f};
    SfFx f;
    SkPoly *p = (SkPoly *)malloc(sizeof(SkPoly));
    char what[96];
    int i, w, m;
    if (p == NULL || !sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) { free(p); return; }
    for (i = 0; i < 8; ++i) {
        sk_poly_curve(p, all[i]);
        for (w = 0; w < 5; ++w) {
            LnvCanvasCurve q = sk_curve(all[i], widths[w]);
            SkCase k = sk_case(lnv_canvas_shape_rect(lnv_rect(0, 0, 1, 1)), widths[w]);
            k.curves = &q;
            k.curve_count = 1u;
            for (m = 0; m < 6; ++m) {
                LnvMat3 t;
                if (m > 0 && w != 1 && w != 3) continue;   /* a thin line and a wide one; each of them takes 0.1 s */
                t = m == 0 ? lnv_mat3_identity() : m == 1 ? lnv_mat3_rotate(0.5f) : m == 2 ? lnv_mat3_scale(1.05f, 0.4f) :
                            m == 3 ? lnv_mat3_mul(lnv_mat3_rotate(-0.4f), lnv_mat3_scale(-1.0f, 0.8f)) :
                            m == 4 ? lnv_mat3_mul(lnv_mat3_scale(1.0f, 0.5f), lnv_mat3_rotate(0.7f)) : lnv_mat3_scale(0.3f, 0.3f);
                k.transform = lnv_mat3_mul(lnv_mat3_translate(80.0f, 60.0f), lnv_mat3_mul(t, lnv_mat3_translate(-80.0f, -60.0f)));
                k.scale = 1.0f;
                if (m == 5) {
                    if (w == 1 || i == 7) continue;
                    k.scale = 1.4f;
                    k.transform = lnv_mat3_scale(0.7f, 0.7f);
                }
                if (i == 7 && w == 0) continue;   /* too little to measure */
                snprintf(what, sizeof(what), "curve %d, width %.1f, matrix %d", i, (double)widths[w], m);
                /* Curve 3 turns by 180 degrees within two pixels. */
                sk_check(&f, &k, p, what, i == 3 ? 0.55f : i == 7 && w == 4 ? 0.5f : w == 4 ? 0.45f : 0.3f, 20);
                /* On the inner side of bends that are sharper than the line is wide, a few pixels are drawn twice, and none three times. */
                sk_expect_once(&f, &k, &q, what, i != 3 && (i != 2 || (m != 2 && m != 4)) && (i != 7 || w != 4) ? 0 : (int)(15.0f * widths[w]));
            }
        }
    }
    /* Much larger than the canvas: cut into parts, without a seam or a kink. */
    for (i = 0; i < 4; ++i) {
        for (m = 0; m < 2; ++m) {
            float zoom = m ? 700.0f : 60.0f, width = 6.0f;
            LnvCanvasCurve q = sk_curve(all[i], width / zoom);
            SkCase k = sk_case(lnv_canvas_shape_rect(lnv_rect(0, 0, 1, 1)), width / zoom);
            SkCase ref = sk_case(lnv_canvas_shape_rect(lnv_rect(0, 0, 1, 1)), width);   /* in pixels: floats are too coarse for its outline */
            float *cov = (float *)calloc((size_t)SF_W * SF_H, sizeof(float));
            double t = 0.37 + 0.2 * m, u = 1.0 - t, x = 0.0, y = 0.0, tx, ty;
            double b[4];
            int n;
            b[0] = u * u * u;
            b[1] = 3.0 * u * u * t;
            b[2] = 3.0 * u * t * t;
            b[3] = t * t * t;
            for (n = 0; n < 4; ++n) {
                x += b[n] * all[i][2 * n];
                y += b[n] * all[i][2 * n + 1];
            }
            k.curves = &q;
            k.curve_count = 1u;
            k.transform = lnv_mat3_mul(lnv_mat3_translate(80.0f, 60.0f), lnv_mat3_mul(lnv_mat3_scale(zoom, zoom), lnv_mat3_translate(-(float)x, -(float)y)));
            LNV_REQUIRE(cov != NULL);
            tx = k.transform.m[6];
            ty = k.transform.m[7];
            p->count = p->verb_count = 0u;   /* only the part that can be seen */
            for (n = -150; n <= 150; ++n) {
                double s = t + n * (m ? 3e-5 : 4e-4), v = 1.0 - s, c1 = 3.0 * v * v * s, c2 = 3.0 * v * s * s;
                (p->count == 0u ? sk_move : sk_line)(p, tx + zoom * (v * v * v * all[i][0] + c1 * all[i][2] + c2 * all[i][4] + s * s * s * all[i][6]),
                                                     ty + zoom * (v * v * v * all[i][1] + c1 * all[i][3] + c2 * all[i][5] + s * s * s * all[i][7]));
            }
            snprintf(what, sizeof(what), "curve %d, %d times as large", i, (int)zoom);
            sk_outline(cov, &ref, p, 0.0);
            sk_expect(&f, &k, cov, what, 0.3f, 30);
            free(cov);
        }
    }
    sf_destroy(&f);
    free(p);
}

typedef struct SkWires {
    const LnvCanvasCurve *curves;
    uint32_t count;
    bool one_by_one, clip;
    float opacity;
} SkWires;

static void sk_draw_curves(LnvCanvas *c, void *user)
{
    const SkWires *m = (const SkWires *)user;
    uint32_t i;
    if (m->clip) lnv_canvas_push_clip_rounded_rect(c, lnv_rect(20.0f, 20.0f, 100.0f, 80.0f), lnv_corner_radii(30.0f));
    lnv_canvas_push_opacity(c, m->opacity);
    for (i = 0u; m->one_by_one && i < m->count; ++i) lnv_canvas_stroke_curves(c, &m->curves[i], 1u);
    if (!m->one_by_one) lnv_canvas_stroke_curves(c, m->curves, m->count);
    lnv_canvas_pop(c);
    if (m->clip) lnv_canvas_pop(c);
}

static const unsigned char *sk_px(const SfFx *f, int x, int y)
{
    return f->px + (size_t)y * SF_PITCH + (size_t)x * 4u;
}

/* One curve with a number that is not finite is left out, and those behind it are drawn. */
static void sk_expect_bad_curve(SfFx *f)
{
    const float flat[8] = {10, 30, 50, 30, 90, 30, 130, 30};
    LnvCanvasCurve q[3];
    SkWires m;
    int i, n;
    memset(&m, 0, sizeof(m));
    m.curves = q;
    m.count = 3u;
    m.opacity = 1.0f;
    for (i = 0; i < 3; ++i) {
        q[i] = sk_curve(flat, 10.0f);
        for (n = 0; n < 4; ++n) q[i].p[n].y += 30.0f * (float)i;
    }
    q[1].p[2].x = NAN;
    LNV_CHECK_EQ_INT(sf_render(f, 1.0f, lnv_color8(255, 255, 255, 255), sk_draw_curves, &m), LNV_ERR_INVALID_ARGUMENT);
    sf_read(f);
    LNV_CHECK(sk_px(f, 70, 30)[0] == 0 && sk_px(f, 70, 60)[0] == 255 && sk_px(f, 70, 90)[0] == 0);
}

/* Curves that are much longer than the canvas: no part of them is taken for one that cannot be seen. */
static void sk_expect_long_curves(SfFx *f, unsigned char *before)
{
    static const LnvPathVerb verbs[2] = {LNV_PATH_MOVE_TO, LNV_PATH_CUBIC_TO};
    uint32_t seed = 11u;
    int i, n, x, y, seen = 0, wrong = 0;
    for (i = 0; i < 300; ++i) {
        float p[8], at[2], t, u;
        LnvCanvasCurve q;
        LnvPathData path;
        SkCase k;
        for (n = 0; n < 8; ++n) {
            seed = seed * 1664525u + 1013904223u;
            p[n] = ((float)(seed >> 16) / 65536.0f - 0.5f) * (i % 2 ? 6000.0f : 900.0f);
        }
        t = (float)(seed >> 8 & 0xFFu) / 256.0f;   /* this place of the curve is in the middle of the canvas */
        u = 1.0f - t;
        for (n = 0; n < 2; ++n) at[n] = u * u * u * p[n] + 3.0f * u * u * t * p[2 + n] + 3.0f * u * t * t * p[4 + n] + t * t * t * p[6 + n];
        for (n = 0; n < 8; ++n) p[n] += (n % 2 ? 60.0f : 80.0f) - at[n % 2];
        q = sk_curve(p, i % 3 ? 7.0f : 2.0f);
        memset(&path, 0, sizeof(path));
        path.verbs = verbs;
        path.verb_count = 2u;
        path.points = q.p;
        path.point_count = 4u;
        k = sk_case(lnv_canvas_shape_path(&path), q.width);
        k.old = true;
        LNV_CHECK_OK(sf_render(f, 1.0f, lnv_color8(255, 255, 255, 255), sk_draw, &k));
        sf_read(f);
        memcpy(before, f->px, (size_t)SF_PITCH * SF_H);
        k.curves = &q;
        k.curve_count = 1u;
        k.old = false;
        LNV_CHECK_OK(sf_render(f, 1.0f, lnv_color8(255, 255, 255, 255), sk_draw, &k));
        sf_read(f);
        for (y = 0; y < SF_H; ++y) {
            for (x = 0; x < SF_W; ++x) {
                int a = before[(size_t)y * SF_PITCH + (size_t)x * 4u], b = sk_px(f, x, y)[0];
                seen += a == 0;
                if (abs(a - b) < 230) continue;
                if (wrong++ == 0) lnv_test_failf(__FILE__, __LINE__, "long curve %d: %d instead of %d at (%d, %d)", i, b, a, x, y);
            }
        }
    }
    LNV_CHECK(seen > 20000);
}

/* Of the last picture, black on white: what is a pixel inside of the line around these points, joined by straight pieces, is drawn, and
 * what is a pixel outside is not. `skip` points at both ends are not looked at. In DIP: `pixel` is how large a pixel can be there. */
static void sk_expect_line(SfFx *f, const SkCase *k, const LnvVec2 *at, int count, int skip, double pixel, const char *what)
{
    const float *m = k->transform.m;
    double det = (double)m[0] * m[4] - (double)m[1] * m[3], half = 0.5 * k->stroke.stroke.width;
    int x, y, i, holes = 0, blots = 0, hole_x = 0, hole_y = 0, inside = 0;
    for (y = 0; y < SF_H; ++y) {
        for (x = 0; x < SF_W; ++x) {
            double px = x + 0.5 - m[6], py = y + 0.5 - m[7], best = 1e30, qx = (m[4] * px - m[3] * py) / det, qy = (m[0] * py - m[1] * px) / det;
            int near_to = 0, ink = 255 - sf_at(f, x, y)[0];
            for (i = 0; i + 1 < count; ++i) {
                double dx = (double)at[i + 1].x - at[i].x, dy = (double)at[i + 1].y - at[i].y, ex = qx - at[i].x, ey = qy - at[i].y;
                double t = dx * dx + dy * dy > 0.0 ? fmin(fmax((ex * dx + ey * dy) / (dx * dx + dy * dy), 0.0), 1.0) : 0.0, d = hypot(ex - t * dx, ey - t * dy);
                if (d >= best) continue;
                best = d;
                near_to = i + (t >= 1.0);
            }
            if (near_to < skip || near_to >= count - skip) continue;
            inside += best < half - pixel;
            if (best < half - pixel && ink < 128) {
                if (holes++ == 0) {
                    hole_x = x;
                    hole_y = y;
                }
            }
            blots += best > half + pixel && ink > 128;
        }
    }
    LNV_CHECK(inside > 20);
    if (holes + blots > 0) lnv_test_failf(__FILE__, __LINE__, "%s: %d pixels are missing, the first at (%d, %d), and %d too many", what, holes, hole_x, hole_y, blots);
}

/* Sharp bends: between the places where one would look for them, sharper than 256 pieces in all are enough for, next to an end, and
 * sharp only in DIP. */
static void run_curves_bends(LnvGpuBackend backend)
{
    static const struct { float p[8], width; bool skew; } all[10] = {
        {{98.1f, 98.8f, 114.3f, 109.4f, 27.5f, 14.2f, 148.7f, 31.4f}, 12.0f, false},
        {{33.4f, 69.8f, 32.8f, 86.3f, 20.3f, 17.8f, 62.2f, 89.1f}, 10.0f, false},
        {{108.2f, 69.8f, 123.5f, 63.4f, 41.7f, 77.1f, 127.2f, 108.1f}, 10.0f, false},
        {{91.4f, 59.4f, 13.8f, 98.1f, 81.6f, 63.1f, 114.1f, 50.9f}, 13.0f, false},
        {{38.5f, 84.3f, 38.3f, 108.7f, 50.5f, 13.0f, 50.8f, 31.0f}, 11.0f, false},
        {{52.1f, 39.0f, 40.1f, 24.6f, 85.8f, 95.1f, 98.2f, 86.3f}, 9.0f, false},
        {{74.6f, 89.6f, 73.6f, 105.4f, 93.0f, 72.4f, 47.8f, 77.0f}, 12.0f, true},
        {{91.4f, 59.4f, 13.8f, 98.1f, 81.6f, 63.1f, 114.1f, 50.9f}, 13.0f, true},
        {{38.5f, 84.3f, 38.3f, 108.7f, 50.5f, 13.0f, 50.8f, 31.0f}, 11.0f, true},
        {{20.0f, 100.0f, 140.0f, 20.0f, 20.0f, 20.0f, 139.0f, 100.0f}, 9.0f, false},   /* a cusp, but for a little */
    };
    SfFx f;
    LnvVec2 at[2001];
    char what[32];
    int i, n;
    if (!sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    for (i = 0; i < 10; ++i) {
        LnvCanvasCurve q = sk_curve(all[i].p, all[i].width), both[2];
        SkCase k = sk_case(lnv_canvas_shape_rect(lnv_rect(0, 0, 1, 1)), all[i].width);
        k.curves = both;
        k.curve_count = 2u;
        if (all[i].skew) {
            k.transform = lnv_mat3_mul(lnv_mat3_rotate(0.5f), lnv_mat3_mul(lnv_mat3_scale(1.4f, 0.5f), lnv_mat3_translate(-80.0f, -60.0f)));
            k.transform = lnv_mat3_mul(lnv_mat3_translate(80.0f, 60.0f), k.transform);
        }
        for (n = 0; n <= 2000; ++n) {
            double t = n / 2000.0, u = 1.0 - t, b0 = u * u * u, b1 = 3.0 * u * u * t, b2 = 3.0 * u * t * t, b3 = t * t * t;
            at[n] = lnv_vec2((float)(b0 * q.p[0].x + b1 * q.p[1].x + b2 * q.p[2].x + b3 * q.p[3].x), (float)(b0 * q.p[0].y + b1 * q.p[1].y + b2 * q.p[2].y + b3 * q.p[3].y));
        }
        both[1] = both[0] = q;   /* the first one is short, straight, and inside of the other: it needs fewer pieces than their draw call has */
        both[0].width = 1.0f;
        for (n = 1; n < 4; ++n) both[0].p[n] = lnv_vec2(q.p[0].x + (at[20].x - q.p[0].x) * (float)n / 3.0f, q.p[0].y + (at[20].y - q.p[0].y) * (float)n / 3.0f);
        LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(255, 255, 255, 255), sk_draw, &k));
        sf_read(&f);
        snprintf(what, sizeof(what), "bend %d", i);
        sk_expect_line(&f, &k, at, 2001, 10, all[i].skew ? 2.0 : 1.0, what);
    }
    {   /* only a part of its width is on the canvas */
        static const float beside[8] = {-4.0f, 20.0f, -4.0f, 50.0f, -4.0f, 70.0f, -4.0f, 100.0f};
        LnvCanvasCurve q = sk_curve(beside, 20.0f);
        SkCase k = sk_case(lnv_canvas_shape_rect(lnv_rect(0, 0, 1, 1)), 20.0f);
        k.curves = &q;
        k.curve_count = 1u;
        LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(255, 255, 255, 255), sk_draw, &k));
        sf_read(&f);
        LNV_CHECK(sf_at(&f, 3, 60)[0] == 0u && sf_at(&f, 8, 60)[0] == 255u);
    }
    for (i = 0; i < 40; ++i) {   /* Flat but for rounding: nothing is sent to the device. WARP takes minutes for corners at infinity. */
        LnvCanvasCurve q = sk_curve(all[i % 10].p, 6.0f);
        SkCase k = sk_case(lnv_canvas_shape_rect(lnv_rect(0, 0, 1, 1)), 6.0f);
        LnvRender2DStats st = lnv_render2d_stats_init();
        k.curves = &q;
        k.curve_count = 1u;
        k.transform = lnv_mat3_mul(lnv_mat3_rotate(0.3f + 0.1f * (float)i), lnv_mat3_mul(lnv_mat3_scale(1.0f, i % 2 ? 0.0f : -4e-8f), lnv_mat3_rotate(1.3f - 0.07f * (float)i)));
        LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(255, 255, 255, 255), sk_draw, &k));
        lnv_render2d_stats(f.r2d, &st);
        LNV_CHECK_EQ_INT(st.batches, 0u);
    }
    sf_destroy(&f);
}

/* A line that goes back on itself. Its two directions add up to 0 but for rounding, and so does the angle between them. */
static void run_stroke_back(LnvGpuBackend backend)
{
    static const LnvStrokeJoin joins[3] = {LNV_STROKE_JOIN_MITER, LNV_STROKE_JOIN_ROUND, LNV_STROKE_JOIN_BEVEL};
    static const LnvPathVerb verbs[3] = {LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO};
    SfFx f;
    uint32_t seed = 1u;
    char what[128];
    int i, n;
    if (!sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    for (i = 0; i < 400; ++i) {   /* 1 of 170 was wrong */
        LnvVec2 pts[3], at[41];
        LnvPathData path;
        SkCase k;
        float to[4];
        for (n = 0; n < 4; ++n) {
            seed = seed * 1664525u + 1013904223u;
            to[n] = (float)((seed >> 16) % (n < 2 ? 24u : 4u) + 1u);
        }
        if (i < 2) {   /* and these are known to be */
            static const float known[2][4] = {{4.0f, 9.0f, 3.0f, 3.0f}, {20.0f, 9.0f, 5.0f, 3.0f}};
            memcpy(to, known[i], sizeof(to));
        }
        pts[0] = lnv_vec2(0.0f, 0.0f);
        pts[1] = lnv_vec2(to[0] * to[2], to[1] * to[2]);
        pts[2] = lnv_vec2(to[0] * (fminf(to[3], to[2]) - 1.0f), to[1] * (fminf(to[3], to[2]) - 1.0f));
        memset(&path, 0, sizeof(path));
        path.verbs = verbs;
        path.points = pts;
        path.verb_count = path.point_count = 3u;
        k = sk_case(lnv_canvas_shape_path(&path), 5.0f);
        k.old = true;
        k.stroke.stroke.join = joins[i % 3];
        k.transform = i % 2 ? lnv_mat3_mul(lnv_mat3_translate(80.0f, 5.0f), lnv_mat3_rotate(0.01f * (float)(i % 90))) : lnv_mat3_translate(20.0f, 10.0f);
        LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(255, 255, 255, 255), sk_draw, &k));
        sf_read(&f);
        snprintf(what, sizeof(what), "back %d: (%g, %g) (%g, %g)", i, (double)pts[1].x, (double)pts[1].y, (double)pts[2].x, (double)pts[2].y);
        for (n = 0; n <= 40; ++n) at[n] = lnv_vec2(pts[1].x * (float)n / 40.0f, pts[1].y * (float)n / 40.0f);
        if (hypotf(pts[1].x, pts[1].y) > 20.0f) sk_expect_line(&f, &k, at, 41, 1, 1.0, what);
        /* KI-2236 (1): lnv_canvas_stroke_shape must also leave no missing pixels on 180-degree foldbacks. */
        k.old = false;
        LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(255, 255, 255, 255), sk_draw, &k));
        sf_read(&f);
        snprintf(what, sizeof(what), "shape back %d: (%g, %g) (%g, %g)", i, (double)pts[1].x, (double)pts[1].y, (double)pts[2].x, (double)pts[2].y);
        if (hypotf(pts[1].x, pts[1].y) > 20.0f) sk_expect_line(&f, &k, at, 41, 1, 1.0, what);
    }
    /* KI-2236 (2): round cap center/seam pixel must never be dropped (T-junction between r2d_stroke_fan and r2d_stroke_body). */
    {
        static const struct { LnvVec2 p0, p1, p2; float w; int cx, cy; } cap_cases[] = {
            {{40.091599f, 45.254486f}, {48.731186f, 49.938507f}, {46.348099f, 54.334076f}, 11.165951f, 40, 44},
            {{54.457474f, 53.618988f}, {51.278336f, 46.328186f}, {55.861557f, 44.329681f}, 11.793137f, 55, 43},
            {{46.567001f, 50.561157f}, {50.887604f, 45.928772f}, {54.544052f, 49.339111f}, 11.014090f, 46, 50},
            {{54.460159f, 49.324219f}, {60.402100f, 46.445953f}, {62.581818f, 50.945816f},  6.229963f, 63, 50},
        };
        static const LnvPathVerb v3[3] = {LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO};
        size_t ci;
        for (ci = 0u; ci < sizeof(cap_cases) / sizeof(cap_cases[0]); ++ci) {
            const LnvVec2 pts3[3] = {cap_cases[ci].p0, cap_cases[ci].p1, cap_cases[ci].p2};
            LnvPathData pd;
            SkCase k;
            memset(&pd, 0, sizeof(pd));
            pd.verbs = v3;
            pd.verb_count = 3u;
            pd.points = pts3;
            pd.point_count = 3u;
            k = sk_case(lnv_canvas_shape_path(&pd), cap_cases[ci].w);
            k.old = true;
            k.stroke.stroke.cap = LNV_STROKE_CAP_ROUND;
            k.stroke.stroke.join = ci < 2u ? LNV_STROKE_JOIN_BEVEL : LNV_STROKE_JOIN_ROUND;
            LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(255, 255, 255, 255), sk_draw, &k));
            sf_read(&f);
            if (sf_at(&f, cap_cases[ci].cx, cap_cases[ci].cy)[0] > 5u) {
                lnv_test_failf(__FILE__, __LINE__, "KI-2236 round cap seam missing (case %u at %d,%d): r=%u",
                               (unsigned)ci, cap_cases[ci].cx, cap_cases[ci].cy,
                               (unsigned)sf_at(&f, cap_cases[ci].cx, cap_cases[ci].cy)[0]);
            }
        }
    }
    /* KI-2236 (3): M x y Z with ROUND cap must draw a dot in both lnv_canvas_stroke_path (pieces + triangles) and lnv_canvas_stroke_shape. */
    {
        static const LnvPathVerb mz[2] = {LNV_PATH_MOVE_TO, LNV_PATH_CLOSE};
        static const LnvVec2 pt[1] = {{80.5f, 60.5f}};
        /* Second subpath with a BEVEL corner forces r2d_stroke_pieces to fall back to r2d_tessellate_stroke (path.c). */
        static const LnvPathVerb mz_tri[5] = {LNV_PATH_MOVE_TO, LNV_PATH_CLOSE, LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO};
        static const LnvVec2 pt_tri[4] = {{80.5f, 60.5f}, {10.0f, 10.0f}, {20.0f, 10.0f}, {20.0f, 20.0f}};
        int mode;
        for (mode = 0; mode < 3; ++mode) {
            LnvPathData pd;
            SkCase k;
            memset(&pd, 0, sizeof(pd));
            pd.verbs = mode == 1 ? mz_tri : mz;
            pd.verb_count = mode == 1 ? 5u : 2u;
            pd.points = mode == 1 ? pt_tri : pt;
            pd.point_count = mode == 1 ? 4u : 1u;
            k = sk_case(lnv_canvas_shape_path(&pd), 10.0f);
            k.old = mode != 2;
            k.stroke.stroke.cap = LNV_STROKE_CAP_ROUND;
            if (mode == 1) k.stroke.stroke.join = LNV_STROKE_JOIN_BEVEL;
            LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(255, 255, 255, 255), sk_draw, &k));
            sf_read(&f);
            if (sf_at(&f, 80, 60)[0] > 5u) {
                lnv_test_failf(__FILE__, __LINE__, "KI-2236 M x y Z round cap mode %d: expected dot at (80,60), got r=%u", mode, (unsigned)sf_at(&f, 80, 60)[0]);
            }
        }
    }
    sf_destroy(&f);
}

static void run_curves_many(LnvGpuBackend backend)
{
    enum { COUNT = 9000 };
    const LnvColor8 white = lnv_color8(255, 255, 255, 255), clear = lnv_color8(0, 0, 0, 0);
    LnvCanvasCurve *q = (LnvCanvasCurve *)calloc(COUNT, sizeof(LnvCanvasCurve));
    unsigned char *want = (unsigned char *)malloc((size_t)SF_PITCH * SF_H);
    LnvRender2DStats st = lnv_render2d_stats_init();
    SkWires m;
    SfFx f;
    uint32_t i;
    int x, n;
    if (q == NULL || want == NULL || !sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) {
        free(q);
        free(want);
        return;
    }
    memset(&m, 0, sizeof(m));
    m.curves = q;
    m.count = 1u;
    m.opacity = 1.0f;

    /* The colour between the ends: straight and with equal steps, so that the parameter is the way. Premultiplied, like gradients. */
    {
        const float flat[8] = {10, 60, 50, 60, 90, 60, 130, 60};
        q[0] = sk_curve(flat, 20.0f);
        q[0].from = lnv_color8(250, 20, 40, 255);
        q[0].to = lnv_color8(10, 200, 90, 51);
        for (n = 0; n < 2; ++n) {
            m.opacity = n ? 0.5f : 1.0f;
            LNV_CHECK_OK(sf_render(&f, 1.0f, clear, sk_draw_curves, &m));
            sf_read(&f);
            for (x = 12; x < 128; x += 5) {
                double t = (x + 0.5 - 10.0) / 120.0, o = m.opacity;
                double want_px[4];
                int j;
                want_px[0] = o * (250.0 + t * (10.0 * 0.2 - 250.0));
                want_px[1] = o * (20.0 + t * (200.0 * 0.2 - 20.0));
                want_px[2] = o * (40.0 + t * (90.0 * 0.2 - 40.0));
                want_px[3] = o * (255.0 + t * (51.0 - 255.0));
                for (j = 0; j < 4; ++j) {
                    if (fabs(sk_px(&f, x, 60)[j] - want_px[j]) > 1.6) {
                        lnv_test_failf(__FILE__, __LINE__, "opacity %.1f, x %d, component %d: %d instead of %.1f", o, x, j, sk_px(&f, x, 60)[j], want_px[j]);
                    }
                }
            }
        }
        m.opacity = 1.0f;
    }

    /* The order of the array, with ribbons of every length between each other, and a clip: the same picture as one by one. */
    for (i = 0u; i < COUNT; ++i) {
        float a = (float)(i % 97u) * 1.7f, b = (float)(i % 61u) * 2.0f, l = i % 7u == 0u ? 160.0f : 24.0f + (float)(i % 5u) * 9.0f;
        const float p[8] = {a, b, a + 0.6f * l, b, a + 0.4f * l, b + 0.7f * l, a + l, b + 0.7f * l};
        q[i] = sk_curve(p, 0.6f + 0.7f * (float)(i % 4u));
        q[i].from = lnv_color8((uint8_t)(i * 37u), (uint8_t)(i * 91u), (uint8_t)(i * 13u), (uint8_t)(i % 3u ? 255u : 120u));
        q[i].to = lnv_color8((uint8_t)(i * 11u), (uint8_t)(i * 53u), (uint8_t)(i * 7u), 200u);
    }
    m.count = 1200u;
    for (n = 0; n < 2; ++n) {
        m.clip = n != 0;
        m.one_by_one = true;
        LNV_CHECK_OK(sf_render(&f, 1.0f, white, sk_draw_curves, &m));
        sf_read(&f);
        memcpy(want, f.px, (size_t)SF_PITCH * SF_H);
        m.one_by_one = false;
        LNV_CHECK_OK(sf_render(&f, 1.0f, white, sk_draw_curves, &m));
        sf_read(&f);
        sf_expect_near(&f, want, "curves together and one by one", 10);
        if (n) LNV_CHECK(sk_px(&f, 21, 21)[0] == 255 && sk_px(&f, 21, 21)[1] == 255);   /* the corner of the clip */
    }
    m.clip = false;
    m.count = COUNT;
    LNV_CHECK_OK(sf_render(&f, 1.0f, white, sk_draw_curves, &m));
    lnv_render2d_stats(f.r2d, &st);
    LNV_CHECK(st.instances >= COUNT - 200u && st.instances <= COUNT + 200u);
    if (st.batches > 60u) lnv_test_failf(__FILE__, __LINE__, "%u draw calls for %d curves", (unsigned)st.batches, COUNT);

    /* Out of sight: nothing for the GPU. */
    for (i = 0u; i < COUNT; ++i) {
        for (n = 0; n < 4; ++n) q[i].p[n].x += i % 2u ? 500.0f : -500.0f;
    }
    LNV_CHECK_OK(sf_render(&f, 1.0f, white, sk_draw_curves, &m));
    lnv_render2d_stats(f.r2d, &st);
    LNV_CHECK_EQ_INT(st.instances, 0u);
    LNV_CHECK(st.upload_bytes < 4096u);
    sk_expect_bad_curve(&f);
    sk_expect_long_curves(&f, want);
    sf_destroy(&f);
    free(q);
    free(want);
}

/* KI-2220: dashed/trimmed polylines and paths with sharp corners (< 30 deg) or short segments (< 2 * width),
 * and INSIDE ellipses with width > minor_half_axis / 2, must not drop pixels. */
static void run_stroke_overlap(LnvGpuBackend backend)
{
    SfFx f;
    SkPoly *p = (SkPoly *)malloc(sizeof(SkPoly));
    SkPoly *q = (SkPoly *)malloc(sizeof(SkPoly));
    float *cov = (float *)malloc((size_t)SF_W * SF_H * sizeof(float));
    LNV_REQUIRE(p != NULL && q != NULL && cov != NULL);
    if (!sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) {
        free(p);
        free(q);
        free(cov);
        return;
    }
    /* 1. Acute hairpin polyline (< 30 deg corners, segments >= 30 px) with dashes and trimming. */
    {
        static const LnvVec2 sharp[4] = {
            {26.5f, 95.3f}, {28.8f, 26.2f}, {30.2f, 75.8f}, {119.5f, 73.8f}
        };
        static const float dash_s[2] = {12.6f, 9.1f};
        SkCase k = sk_case(lnv_canvas_shape_polyline(sharp, 4u, true), 5.5f);
        uint32_t i;
        k.stroke.stroke.cap = LNV_STROKE_CAP_BUTT;
        k.stroke.stroke.join = LNV_STROKE_JOIN_ROUND;
        k.stroke.dashes = dash_s;
        k.stroke.dash_count = 2u;
        k.stroke.dash_offset = 19.9f;
        p->count = p->verb_count = 0u;
        for (i = 0u; i < 4u; ++i) (i == 0u ? sk_move : sk_line)(p, sharp[i].x, sharp[i].y);
        sk_close(p);
        sk_check(&f, &k, p, "KI-2220 acute hairpin", 0.45f, 16);
    }
    /* 2. Short-segment closed polyline (segment length < 2 * width, KI-2220 reproduces 33 missing pixels on shader)
     * plus translucency (no double-blending) and extended gradient paint. */
    {
        static const LnvVec2 sh[6] = {
            {112.8f, 62.2f}, {104.1f, 41.6f}, {104.6f, 27.4f},
            {95.5f, 14.3f}, {101.2f, 15.5f}, {83.8f, 13.3f}
        };
        static const float dash[2] = {13.4f, 11.6f};
        SkCase k = sk_case(lnv_canvas_shape_polyline(sh, 6u, true), 13.7f);
        uint32_t i;
        int x, y, darker = 0;
        k.stroke.stroke.cap = LNV_STROKE_CAP_BUTT;
        k.stroke.stroke.join = LNV_STROKE_JOIN_MITER;
        k.stroke.dashes = dash;
        k.stroke.dash_count = 2u;
        k.stroke.dash_offset = 3.8f;
        p->count = p->verb_count = 0u;
        for (i = 0u; i < 6u; ++i) (i == 0u ? sk_move : sk_line)(p, sh[i].x, sh[i].y);
        sk_close(p);
        sk_check(&f, &k, p, "KI-2220 short closed polyline", 0.45f, 24);

        /* Trimmed + dashed open short polyline with semi-transparent ink must not double-blend. */
        k.shape = lnv_canvas_shape_polyline(sh, 6u, false);
        k.stroke.stroke.cap = LNV_STROKE_CAP_ROUND;
        k.stroke.stroke.join = LNV_STROKE_JOIN_ROUND;
        k.stroke.trim_start = 0.15f;
        k.stroke.trim_end = 0.85f;
        k.color = lnv_color8(0, 0, 0, 128);
        LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(255, 255, 255, 255), sk_draw, &k));
        sf_read(&f);
        for (y = 0; y < SF_H; ++y) {
            for (x = 0; x < SF_W; ++x) {
                if (sf_at(&f, x, y)[0] < 120) darker++;
            }
        }
        LNV_CHECK_EQ_INT(darker, 0);
    }
    /* 3. Wide INSIDE ellipse (123x14, width 99) with trimming and with dashes: no missing interior pixels. */
    {
        static const float dash[2] = {18.0f, 12.0f};
        int mode;
        for (mode = 0; mode < 2; ++mode) {
            SkCase k = sk_case(lnv_canvas_shape_ellipse(lnv_rect(18.0f, 50.0f, 123.0f, 14.0f)), 99.0f);
            SkCase ref_k = k;
            double tot;
            int i, x, y, missing = 0;
            k.stroke.stroke.align = LNV_STROKE_INSIDE;
            if (mode == 0) {
                k.stroke.trim_start = 0.1f;
                k.stroke.trim_end = 0.7f;
            } else {
                k.stroke.dashes = dash;
                k.stroke.dash_count = 2u;
                k.stroke.stroke.cap = LNV_STROKE_CAP_ROUND;
            }
            p->count = p->verb_count = 0u;
            for (i = 0; i < 256; ++i) {
                double a = 2.0 * SK_PI * (double)i / 256.0;
                (i == 0 ? sk_move : sk_line)(p, 18.0 + 61.5 + 61.5 * cos(a), 50.0 + 7.0 + 7.0 * sin(a));
            }
            sk_close(p);
            ref_k = k;
            ref_k.stroke.stroke.align = LNV_STROKE_CENTER;
            ref_k.stroke.stroke.width = 198.0f;
            memset(cov, 0, (size_t)SF_W * SF_H * sizeof(float));
            if (mode == 0) {
                tot = sk_length(p);
                q->count = q->verb_count = 0u;
                sk_part(q, p, 0.1 * tot, 0.7 * tot, true);
                sk_outline(cov, &ref_k, q, 0.0);
            } else {
                sk_outline(cov, &ref_k, p, 0.0);
            }
            LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(255, 255, 255, 255), sk_draw, &k));
            sf_read(&f);
            for (y = 0; y < SF_H; ++y) {
                for (x = 0; x < SF_W; ++x) {
                    double dx = ((double)x + 0.5 - (18.0 + 61.5)) / 61.5;
                    double dy = ((double)y + 0.5 - (50.0 + 7.0)) / 7.0;
                    float rc = (dx * dx + dy * dy < 0.85) ? (cov[y * SF_W + x] > 1.0f ? 1.0f : cov[y * SF_W + x]) : 0.0f;
                    float gc = 1.0f - (float)sf_at(&f, x, y)[0] / 255.0f;
                    if (rc - gc > 0.55f) missing++;
                }
            }
            if (missing > 0) {
                lnv_test_failf(__FILE__, __LINE__, "KI-2220 wide INSIDE ellipse 123x14 w=99 mode=%d: %d interior pixels missing",
                               mode, missing);
            }
        }
    }
    /* 4. Multi-contour path with sharp corner + wrap-around trim_offset. */
    {
        static const LnvPathVerb verbs[7] = {
            LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE,
            LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO
        };
        static const LnvVec2 pts[6] = {
            {20.0f, 30.0f}, {120.0f, 36.0f}, {26.0f, 48.0f},
            {30.0f, 80.0f}, {36.0f, 74.0f}, {42.0f, 82.0f}
        };
        LnvPathData pd;
        SkCase k;
        int x, y, drawn = 0;
        memset(&pd, 0, sizeof(pd));
        pd.verbs = verbs;
        pd.verb_count = 7u;
        pd.points = pts;
        pd.point_count = 6u;
        k = sk_case(lnv_canvas_shape_path(&pd), 10.0f);
        k.stroke.trim_start = 0.0f;
        k.stroke.trim_end = 0.6f;
        k.stroke.trim_offset = 0.75f;
        LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(255, 255, 255, 255), sk_draw, &k));
        sf_read(&f);
        for (y = 0; y < SF_H; ++y) for (x = 0; x < SF_W; ++x) drawn += sf_at(&f, x, y)[0] < 200;
        LNV_CHECK(drawn > 400);
    }
    sf_destroy(&f);
    free(p);
    free(q);
    free(cov);
}

#define DEFINE_STROKE_SUITE(name, backend_enum)                                                      \
    static void sk_##name##_lines(void) { run_stroke_lines(backend_enum); }                          \
    static void sk_##name##_corners(void) { run_stroke_corners(backend_enum); }                      \
    static void sk_##name##_rects(void) { run_stroke_rects(backend_enum); }                          \
    static void sk_##name##_curves(void) { run_stroke_curves(backend_enum); }                        \
    static void sk_##name##_dots(void) { run_stroke_dots(backend_enum); }                            \
    static void sk_##name##_tips(void) { run_stroke_tips(backend_enum); }                            \
    static void sk_##name##_ellipses(void) { run_stroke_ellipses(backend_enum); }                    \
    static void sk_##name##_trim(void) { run_stroke_trim(backend_enum); }                            \
    static void sk_##name##_plain(void) { run_stroke_plain(backend_enum); }                          \
    static void sk_##name##_triangles(void) { run_stroke_triangles(backend_enum); }                  \
    static void sk_##name##_transform(void) { run_stroke_transform(backend_enum); }                  \
    static void sk_##name##_translucent(void) { run_stroke_translucent(backend_enum); }              \
    static void sk_##name##_styles(void) { run_stroke_styles(backend_enum); }  \
    static void sk_##name##_many(void) { run_stroke_many(backend_enum); }                            \
    static void sk_##name##_dense(void) { run_stroke_dense(backend_enum); }                          \
    static void sk_##name##_validation(void) { run_stroke_validation(backend_enum); }                \
    static void sk_##name##_memory(void) { run_stroke_memory(backend_enum); }                        \
    static void sk_##name##_curves_shape(void) { run_curves_shape(backend_enum); }                   \
    static void sk_##name##_curves_many(void) { run_curves_many(backend_enum); }                     \
    static void sk_##name##_curves_bends(void) { run_curves_bends(backend_enum); }                   \
    static void sk_##name##_back(void) { run_stroke_back(backend_enum); }                            \
    static void sk_##name##_overlap(void) { run_stroke_overlap(backend_enum); }                      \
    LNV_TEST_SUITE(render2d_strokes_##name) = {                                                      \
        {"render2d." #name ".style_stroke_lines", sk_##name##_lines},                                \
        {"render2d." #name ".style_stroke_corners", sk_##name##_corners},                            \
        {"render2d." #name ".style_stroke_rects", sk_##name##_rects},                                \
        {"render2d." #name ".style_stroke_curves", sk_##name##_curves},                              \
        {"render2d." #name ".style_stroke_dots", sk_##name##_dots},                                  \
        {"render2d." #name ".style_stroke_tips", sk_##name##_tips},                                  \
        {"render2d." #name ".style_stroke_ellipses", sk_##name##_ellipses},                          \
        {"render2d." #name ".style_stroke_trim", sk_##name##_trim},                                  \
        {"render2d." #name ".style_stroke_plain", sk_##name##_plain},                                \
        {"render2d." #name ".style_stroke_triangles", sk_##name##_triangles},                        \
        {"render2d." #name ".style_stroke_transform", sk_##name##_transform},                        \
        {"render2d." #name ".style_stroke_translucent", sk_##name##_translucent},                    \
        {"render2d." #name ".style_stroke_styles", sk_##name##_styles},                              \
        {"render2d." #name ".style_stroke_many", sk_##name##_many},                                  \
        {"render2d." #name ".style_stroke_dense", sk_##name##_dense},                                \
        {"render2d." #name ".style_stroke_validation", sk_##name##_validation},                      \
        {"render2d." #name ".style_stroke_memory", sk_##name##_memory},                              \
        {"render2d." #name ".style_curves_shape", sk_##name##_curves_shape},                         \
        {"render2d." #name ".style_curves_many", sk_##name##_curves_many},                           \
        {"render2d." #name ".style_curves_bends", sk_##name##_curves_bends},                         \
        {"render2d." #name ".style_stroke_back", sk_##name##_back},                                  \
        {"render2d." #name ".style_stroke_overlap", sk_##name##_overlap},                            \
    };                                                                                               \
    LNV_TEST_SUITE_COUNT(render2d_strokes_##name);

#if defined(LNV_TEST_D3D11)
DEFINE_STROKE_SUITE(d3d11, LNV_GPU_BACKEND_D3D11)
#endif
#if defined(LNV_TEST_D3D12)
DEFINE_STROKE_SUITE(d3d12, LNV_GPU_BACKEND_D3D12)
#endif
#if defined(LNV_TEST_VULKAN)
DEFINE_STROKE_SUITE(vulkan, LNV_GPU_BACKEND_VULKAN)
#endif
#if defined(LNV_TEST_METAL)
DEFINE_STROKE_SUITE(metal, LNV_GPU_BACKEND_METAL)
#endif
#if defined(LNV_TEST_GLES3)
DEFINE_STROKE_SUITE(gles3, LNV_GPU_BACKEND_GLES3)
#endif
