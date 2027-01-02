/*
 * iconc - Draws the data of a picture (drawing_internal.h) without a graphics card.
 * SPDX-License-Identifier: MIT
 *
 * A computer that builds programs often has no graphics card, so the canvas of Lunivect cannot make the icons. This draws the same twelve
 * commands, slowly and exactly: a shape becomes polygons, and how much of a pixel they cover is counted on lines through the pixel, exactly
 * along each line. Colours are premultiplied and mixed as they are written (sRGB), as the canvas does. The data comes from lnv_svg_compile
 * in the same program, which does not make broken ones; lnv_drawing_create is where data from elsewhere is checked.
 */
#include "iconc.h"
#include "../../src/render2d/drawing_internal.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define IC_PI 3.14159265358979323846
#define IC_MAX_LAYERS 8u           /* more than LNV_LNVD_MAX_LAYERS, and the picture itself */

typedef struct IcPoint { double x, y; } IcPoint;
typedef struct IcMatrix { double a, b, c, d, e, f; } IcMatrix;      /* x' = a x + c y + e, as in SVG */

typedef struct IcEdge {
    double x0, y0, x1, y1;         /* y0 < y1 */
    int turn;                      /* +1 down, -1 up */
} IcEdge;

typedef struct IcPaint {
    uint32_t kind;                 /* LNV_LNVD_PAINT_* */
    float color[4];                /* premultiplied, 0..1 */
    IcMatrix back;                 /* from pixels to where the gradient is written */
    IcPoint p0, p1;
    double radius;
    uint32_t stops, spread;
    float at[LNV_CANVAS_MAX_GRADIENT_STOPS];
    float colors[LNV_CANVAS_MAX_GRADIENT_STOPS][4];
} IcPaint;

typedef struct IcDraw {
    uint32_t size;                 /* of the picture, in pixels each way */
    bool failed;                   /* no memory */
    IcEdge *edges;
    size_t edge_count, edge_room;
    IcPoint *line;                 /* the points of one contour */
    size_t line_count, line_room;
    uint32_t *order;               /* edges by their top, then the ones that are on the line */
    double *cross;
    int *cross_turn;
    size_t order_room;
    float *cover;                  /* of one row, one more than it has pixels */
    float *layers[IC_MAX_LAYERS];  /* premultiplied RGBA; [0] is the picture */
    uint32_t layer;
    float *clips[LNV_LNVD_MAX_DEPTH + IC_MAX_LAYERS];      /* NULL: everything */
    uint32_t clip;
    IcMatrix at[LNV_LNVD_MAX_DEPTH + 2u];
    uint32_t depth;
    const uint32_t *commands, *commands_end;
    const LnvVec2 *points;
    const uint8_t *verbs;
    const LnvGradientStop *stops;
    const float *dashes;
} IcDraw;

/* ==== Numbers ================================================================================= */

static float ic_float(uint32_t bits)
{
    float f;
    memcpy(&f, &bits, sizeof(f));
    return f;
}

static IcMatrix ic_mul(IcMatrix m, IcMatrix in)      /* first `in`, then `m` */
{
    IcMatrix r;
    r.a = m.a * in.a + m.c * in.b;
    r.b = m.b * in.a + m.d * in.b;
    r.c = m.a * in.c + m.c * in.d;
    r.d = m.b * in.c + m.d * in.d;
    r.e = m.a * in.e + m.c * in.f + m.e;
    r.f = m.b * in.e + m.d * in.f + m.f;
    return r;
}

static IcPoint ic_apply(IcMatrix m, double x, double y)
{
    IcPoint p;
    p.x = m.a * x + m.c * y + m.e;
    p.y = m.b * x + m.d * y + m.f;
    return p;
}

/* A matrix that makes everything flat gives one that puts every pixel in one place. */
static IcMatrix ic_inverse(IcMatrix m)
{
    const double det = m.a * m.d - m.b * m.c;
    IcMatrix r = {0.0, 0.0, 0.0, 0.0, 0.0, 0.0};
    if (fabs(det) < 1e-300) return r;
    r.a = m.d / det;
    r.b = -m.b / det;
    r.c = -m.c / det;
    r.d = m.a / det;
    r.e = (m.c * m.f - m.d * m.e) / det;
    r.f = (m.b * m.e - m.a * m.f) / det;
    return r;
}

/* How many times larger a length can become. */
static double ic_scale(IcMatrix m)
{
    const double x = hypot(m.a, m.b), y = hypot(m.c, m.d);
    return x > y ? x : y;
}

static IcMatrix ic_matrix(const uint32_t *w)
{
    IcMatrix m;
    m.a = ic_float(w[0]);
    m.b = ic_float(w[1]);
    m.c = ic_float(w[2]);
    m.d = ic_float(w[3]);
    m.e = ic_float(w[4]);
    m.f = ic_float(w[5]);
    return m;
}

/* `data`, or a larger one with the same in it. Without memory it stays as it is, and d->failed says so. */
static void *ic_room(IcDraw *d, void *data, size_t *room, size_t count, size_t size)
{
    size_t want = *room != 0u ? *room : 256u;
    void *more;
    if (d->failed || count <= *room) return data;
    while (want < count) want *= 2u;
    more = want <= SIZE_MAX / size ? realloc(data, want * size) : NULL;
    if (more == NULL) {
        d->failed = true;
        return data;
    }
    *room = want;
    return more;
}

/* ==== From shapes to edges ==================================================================== */

static void ic_edge(IcDraw *d, IcPoint a, IcPoint b)
{
    IcEdge *e;
    if (a.y == b.y) return;
    d->edges = (IcEdge *)ic_room(d, d->edges, &d->edge_room, d->edge_count + 1u, sizeof(*d->edges));
    if (d->failed) return;
    e = &d->edges[d->edge_count++];
    e->turn = a.y < b.y ? 1 : -1;
    e->x0 = a.y < b.y ? a.x : b.x;
    e->y0 = a.y < b.y ? a.y : b.y;
    e->x1 = a.y < b.y ? b.x : a.x;
    e->y1 = a.y < b.y ? b.y : a.y;
}

static void ic_point(IcDraw *d, double x, double y)
{
    d->line = (IcPoint *)ic_room(d, d->line, &d->line_room, d->line_count + 1u, sizeof(*d->line));
    if (d->failed) return;
    d->line[d->line_count].x = x;
    d->line[d->line_count++].y = y;
}

/* In how many pieces a curve is cut, so that none is further than 1/40 of a pixel from it: `bend` is the largest second difference of its
 * points in pixels, `of` is 8 for a cubic one (6 / 8 of it) and 4 for a quadratic one. */
static uint32_t ic_pieces(double bend, double of)
{
    const double n = ceil(sqrt(bend * of));
    return n < 1.0 ? 1u : n > 400.0 ? 400u : (uint32_t)n;
}

static void ic_cubic(IcDraw *d, IcPoint a, IcPoint b, IcPoint c, IcPoint e, double scale)
{
    const double one = hypot(a.x - 2.0 * b.x + c.x, a.y - 2.0 * b.y + c.y), two = hypot(b.x - 2.0 * c.x + e.x, b.y - 2.0 * c.y + e.y);
    const uint32_t n = ic_pieces((one > two ? one : two) * scale, 30.0);
    uint32_t i;
    for (i = 1u; i <= n; ++i) {
        const double t = (double)i / n, s = 1.0 - t;
        const double wa = s * s * s, wb = 3.0 * s * s * t, wc = 3.0 * s * t * t, we = t * t * t;
        ic_point(d, i == n ? e.x : wa * a.x + wb * b.x + wc * c.x + we * e.x, i == n ? e.y : wa * a.y + wb * b.y + wc * c.y + we * e.y);
    }
}

static void ic_quad(IcDraw *d, IcPoint a, IcPoint b, IcPoint c, double scale)
{
    const uint32_t n = ic_pieces(hypot(a.x - 2.0 * b.x + c.x, a.y - 2.0 * b.y + c.y) * scale, 10.0);
    uint32_t i;
    for (i = 1u; i <= n; ++i) {
        const double t = (double)i / n, s = 1.0 - t;
        ic_point(d, i == n ? c.x : s * s * a.x + 2.0 * s * t * b.x + t * t * c.x, i == n ? c.y : s * s * a.y + 2.0 * s * t * b.y + t * t * c.y);
    }
}

/* From `from` on, `sweep` radians. The first point is not added. */
static void ic_arc(IcDraw *d, double cx, double cy, double rx, double ry, double from, double sweep, double scale)
{
    const double r = (rx > ry ? rx : ry) * scale, turn = r > 0.05 ? 2.0 * acos(1.0 - 0.025 / r) : 1.0;
    const double n = ceil(fabs(sweep) / (turn > 0.005 ? turn : 0.005));
    uint32_t i;
    for (i = 1u; i <= (uint32_t)n; ++i) ic_point(d, cx + rx * cos(from + sweep * i / n), cy + ry * sin(from + sweep * i / n));
}

/* The contour as it is, closed: what a fill takes. */
static void ic_fill_contour(IcDraw *d, IcMatrix m)
{
    size_t i;
    for (i = 0u; i < d->line_count; ++i) {
        const IcPoint a = d->line[i], b = d->line[i + 1u < d->line_count ? i + 1u : 0u];
        ic_edge(d, ic_apply(m, a.x, a.y), ic_apply(m, b.x, b.y));
    }
}

typedef struct IcPen {
    IcMatrix m;
    double half, miter;
    uint32_t cap, join;
    const float *dashes;
    uint32_t dash_count;
    double offset;
} IcPen;

/* One part of a stroke. All parts turn the same way, so that where they overlap is filled once (LNV_FILL_NONZERO). */
static void ic_part(IcDraw *d, IcMatrix m, const IcPoint *p, uint32_t n)
{
    IcPoint q[4];
    double area = 0.0;
    uint32_t i;
    for (i = 0u; i < n; ++i) q[i] = ic_apply(m, p[i].x, p[i].y);
    for (i = 0u; i < n; ++i) area += q[i].x * q[(i + 1u) % n].y - q[(i + 1u) % n].x * q[i].y;
    for (i = 0u; i < n; ++i) ic_edge(d, area > 0.0 ? q[i] : q[(i + 1u) % n], area > 0.0 ? q[(i + 1u) % n] : q[i]);
}

static void ic_dot(IcDraw *d, const IcPen *pen, IcPoint at)
{
    const double r = pen->half * ic_scale(pen->m), turn = r > 0.05 ? 2.0 * acos(1.0 - 0.025 / r) : 1.0;
    const uint32_t n = (uint32_t)ceil(2.0 * IC_PI / (turn > 0.005 ? turn : 0.005));
    uint32_t i;
    for (i = 0u; i < n; ++i) {
        IcPoint p[3];
        p[0] = at;
        p[1].x = at.x + pen->half * cos(2.0 * IC_PI * i / n);
        p[1].y = at.y + pen->half * sin(2.0 * IC_PI * i / n);
        p[2].x = at.x + pen->half * cos(2.0 * IC_PI * (i + 1u) / n);
        p[2].y = at.y + pen->half * sin(2.0 * IC_PI * (i + 1u) / n);
        ic_part(d, pen->m, p, 3u);
    }
}

/* The line from a to b, and as much more as `more` at its two ends. */
static void ic_bar(IcDraw *d, const IcPen *pen, IcPoint a, IcPoint b, double before, double after)
{
    const double len = hypot(b.x - a.x, b.y - a.y);
    const double x = len > 0.0 ? (b.x - a.x) / len : 1.0, y = len > 0.0 ? (b.y - a.y) / len : 0.0, h = pen->half;
    IcPoint p[4];
    a.x -= x * before;
    a.y -= y * before;
    b.x += x * after;
    b.y += y * after;
    p[0].x = a.x - y * h;
    p[0].y = a.y + x * h;
    p[1].x = b.x - y * h;
    p[1].y = b.y + x * h;
    p[2].x = b.x + y * h;
    p[2].y = b.y - x * h;
    p[3].x = a.x + y * h;
    p[3].y = a.y - x * h;
    ic_part(d, pen->m, p, 4u);
}

/* What is missing on the outside of the corner at b. */
static void ic_corner(IcDraw *d, const IcPen *pen, IcPoint a, IcPoint b, IcPoint c)
{
    const double l0 = hypot(b.x - a.x, b.y - a.y), l1 = hypot(c.x - b.x, c.y - b.y);
    double x0, y0, x1, y1, cross, dot, side, h = pen->half;
    IcPoint p[4];
    if (l0 <= 0.0 || l1 <= 0.0) return;
    x0 = (b.x - a.x) / l0;
    y0 = (b.y - a.y) / l0;
    x1 = (c.x - b.x) / l1;
    y1 = (c.y - b.y) / l1;
    cross = x0 * y1 - y0 * x1;
    dot = x0 * x1 + y0 * y1;
    if (pen->join == LNV_STROKE_JOIN_ROUND) {
        if (dot < 0.9999) ic_dot(d, pen, b);
        return;
    }
    if (fabs(cross) < 1e-9 && dot > 0.0) return;
    side = cross > 0.0 ? -1.0 : 1.0;
    p[0] = b;
    p[1].x = b.x - side * y0 * h;
    p[1].y = b.y + side * x0 * h;
    p[3].x = b.x - side * y1 * h;
    p[3].y = b.y + side * x1 * h;
    /* 1 / sin(half the angle between the lines) is the length of the tip in widths of the line. */
    if (pen->join == LNV_STROKE_JOIN_MITER && dot > -0.999999 && sqrt(2.0 / (1.0 + dot)) <= pen->miter) {
        const double mx = -side * (y0 + y1), my = side * (x0 + x1), k = h * 2.0 / (mx * mx + my * my);
        p[2].x = b.x + mx * k;
        p[2].y = b.y + my * k;
        ic_part(d, pen->m, p, 4u);
    } else {
        p[2] = p[3];
        ic_part(d, pen->m, p, 3u);
    }
}

static void ic_cap(IcDraw *d, const IcPen *pen, IcPoint at)
{
    if (pen->cap == LNV_STROKE_CAP_ROUND) ic_dot(d, pen, at);
}

/* The points from[0..n), one after the other; no two of them in the same place. */
static void ic_stroke_line(IcDraw *d, const IcPen *pen, const IcPoint *from, size_t n, bool closed)
{
    const double more = pen->cap == LNV_STROKE_CAP_SQUARE ? pen->half : 0.0;
    size_t i;
    if (n == 0u) return;
    if (n == 1u) {                 /* a line without a length: its caps are to be seen */
        if (pen->cap == LNV_STROKE_CAP_SQUARE) ic_bar(d, pen, from[0], from[0], pen->half, pen->half);
        ic_cap(d, pen, from[0]);
        return;
    }
    for (i = 0u; i + 1u < n; ++i) {
        ic_bar(d, pen, from[i], from[i + 1u], i == 0u && !closed ? more : 0.0, i + 2u == n && !closed ? more : 0.0);
        if (i != 0u) ic_corner(d, pen, from[i - 1u], from[i], from[i + 1u]);
    }
    if (closed) {
        ic_bar(d, pen, from[n - 1u], from[0], 0.0, 0.0);
        ic_corner(d, pen, from[n - 2u], from[n - 1u], from[0]);
        ic_corner(d, pen, from[n - 1u], from[0], from[1]);
    } else {
        ic_cap(d, pen, from[0]);
        ic_cap(d, pen, from[n - 1u]);
    }
}

/* The contour in dashes. What is behind d->line is used for the one that is being made. */
static void ic_dash_contour(IcDraw *d, const IcPen *pen, bool closed)
{
    const size_t n = d->line_count, last = closed ? n : n - 1u;
    const uint32_t round = pen->dash_count;      /* even: the reader has written an odd number twice */
    size_t first_end = 0u, start = n, i;
    bool first_on = false, whole = true;
    double total = 0.0, left;
    uint32_t k = 0u, j;
    for (j = 0u; j < round; ++j) total += pen->dashes[j];
    if (!(total > 0.0)) {
        ic_stroke_line(d, pen, d->line, n, closed);
        return;
    }
    left = fmod(pen->offset, total);
    if (left < 0.0) left += total;
    while (left >= pen->dashes[k]) {
        left -= pen->dashes[k];
        k = (k + 1u) % round;
    }
    left = pen->dashes[k] - left;
    if (k % 2u == 0u) {
        ic_point(d, d->line[0].x, d->line[0].y);
        first_on = true;
    }
    for (i = 0u; i < last && !d->failed; ++i) {
        const IcPoint a = d->line[i], b = d->line[i + 1u < n ? i + 1u : 0u];
        const double len = hypot(b.x - a.x, b.y - a.y);
        double done = 0.0;
        while (len - done > left && !d->failed) {
            done += left;
            ic_point(d, a.x + (b.x - a.x) * done / len, a.y + (b.y - a.y) * done / len);
            if (k % 2u == 0u) {
                if (whole && first_on && closed) {
                    first_end = d->line_count;      /* it may go on where the contour ends */
                    start = d->line_count;
                } else if (!d->failed) {
                    ic_stroke_line(d, pen, d->line + start, d->line_count - start, false);
                    d->line_count = start;
                }
                whole = false;
            }
            k = (k + 1u) % round;
            left = pen->dashes[k];
            if (k % 2u != 0u) d->line_count = start;
        }
        left -= len - done;
        if (k % 2u == 0u) ic_point(d, b.x, b.y);
    }
    if (!d->failed && k % 2u == 0u && d->line_count > start) {
        if (closed && whole && first_on) {
            ic_stroke_line(d, pen, d->line, n, true);      /* one dash is longer than all of it */
            first_end = 0u;
        } else {
            /* The last one and the first one are one. */
            for (i = n + 1u; first_end != 0u && i < first_end; ++i) ic_point(d, d->line[i].x, d->line[i].y);
            if (!d->failed) ic_stroke_line(d, pen, d->line + start, d->line_count - start, false);
            first_end = 0u;
        }
    }
    if (!d->failed && first_end != 0u) ic_stroke_line(d, pen, d->line + n, first_end - n, false);
}

/* What is in d->line is one contour: into edges with it. */
static void ic_contour(IcDraw *d, IcMatrix m, const IcPen *pen, bool closed)
{
    size_t i, n = 0u;
    if (d->failed || d->line_count == 0u) {
        d->line_count = 0u;
        return;
    }
    if (pen == NULL) {
        ic_fill_contour(d, m);
    } else {
        for (i = 0u; i < d->line_count; ++i) {
            if (n == 0u || d->line[i].x != d->line[n - 1u].x || d->line[i].y != d->line[n - 1u].y) d->line[n++] = d->line[i];
        }
        while (closed && n > 1u && d->line[n - 1u].x == d->line[0].x && d->line[n - 1u].y == d->line[0].y) --n;
        d->line_count = n;
        closed = closed && n > 1u;
        if (pen->dash_count != 0u && n > 1u) ic_dash_contour(d, pen, closed);
        else ic_stroke_line(d, pen, d->line, n, closed);
    }
    d->line_count = 0u;
}

/* path = first verb, verbs, first point, points */
static void ic_path(IcDraw *d, const uint32_t *w, IcMatrix m, const IcPen *pen)
{
    const uint8_t *verbs = d->verbs + w[0];
    const LnvVec2 *pts = d->points + w[2];
    const double scale = ic_scale(m);
    IcPoint at = {0.0, 0.0}, begin = {0.0, 0.0}, p[3];
    uint32_t i, j, n = 0u;
    bool open = false;
    d->line_count = 0u;
    for (i = 0u; i < w[1]; ++i) {
        static const uint8_t k_points[5] = {1u, 1u, 2u, 3u, 0u};
        for (j = 0u; j < k_points[verbs[i]]; ++j, ++n) {
            p[j].x = pts[n].x;
            p[j].y = pts[n].y;
        }
        if (verbs[i] == LNV_PATH_MOVE_TO) {
            if (open) ic_contour(d, m, pen, false);
            begin = at = p[0];
            open = false;
            continue;
        }
        if (verbs[i] == LNV_PATH_CLOSE) {
            if (!open) ic_point(d, begin.x, begin.y);
            ic_contour(d, m, pen, true);
            at = begin;
            open = false;
            continue;
        }
        if (!open) ic_point(d, at.x, at.y);
        open = true;
        if (verbs[i] == LNV_PATH_LINE_TO) ic_point(d, p[0].x, p[0].y);
        else if (verbs[i] == LNV_PATH_QUAD_TO) ic_quad(d, at, p[0], p[1], scale);
        else ic_cubic(d, at, p[0], p[1], p[2], scale);
        at = p[k_points[verbs[i]] - 1u];
    }
    if (open) ic_contour(d, m, pen, false);
}

static void ic_rect(IcDraw *d, const uint32_t *w, const uint32_t *radii, IcMatrix m)
{
    const double x = ic_float(w[0]), y = ic_float(w[1]), r = x + ic_float(w[2]), b = y + ic_float(w[3]), scale = ic_scale(m);
    const double most = (r - x < b - y ? r - x : b - y) * 0.5;
    double k[4];
    uint32_t i;
    for (i = 0u; i < 4u; ++i) {
        k[i] = radii != NULL ? ic_float(radii[i]) : 0.0;
        if (k[i] > most) k[i] = most;
    }
    d->line_count = 0u;
    ic_point(d, x, y + k[0]);
    if (k[0] > 0.0) ic_arc(d, x + k[0], y + k[0], k[0], k[0], IC_PI, IC_PI * 0.5, scale);
    ic_point(d, r - k[1], y);
    if (k[1] > 0.0) ic_arc(d, r - k[1], y + k[1], k[1], k[1], -IC_PI * 0.5, IC_PI * 0.5, scale);
    ic_point(d, r, b - k[2]);
    if (k[2] > 0.0) ic_arc(d, r - k[2], b - k[2], k[2], k[2], 0.0, IC_PI * 0.5, scale);
    ic_point(d, x + k[3], b);
    if (k[3] > 0.0) ic_arc(d, x + k[3], b - k[3], k[3], k[3], IC_PI * 0.5, IC_PI * 0.5, scale);
    ic_contour(d, m, NULL, true);
}

static void ic_ellipse(IcDraw *d, const uint32_t *w, IcMatrix m)
{
    const double rx = ic_float(w[2]) * 0.5, ry = ic_float(w[3]) * 0.5;
    d->line_count = 0u;
    ic_arc(d, ic_float(w[0]) + rx, ic_float(w[1]) + ry, rx, ry, 0.0, 2.0 * IC_PI, ic_scale(m));
    ic_contour(d, m, NULL, true);
}

/* ==== From edges to pixels ==================================================================== */

static IcEdge *ic_sorting;         /* qsort has no place for it, and there is one thread */

static int ic_by_top(const void *a, const void *b)
{
    const double x = ic_sorting[*(const uint32_t *)a].y0, y = ic_sorting[*(const uint32_t *)b].y0;
    return (x > y) - (x < y);
}

/* `weight` of a line from x0 to x1 into the pixels of a row. */
static void ic_span(float *cover, uint32_t size, double x0, double x1, double weight)
{
    uint32_t a, b, i;
    if (x0 < 0.0) x0 = 0.0;
    if (x1 > size) x1 = size;
    if (x1 <= x0) return;
    a = (uint32_t)x0;
    b = (uint32_t)x1;
    if (a == b) {
        cover[a] += (float)((x1 - x0) * weight);
        return;
    }
    cover[a] += (float)((a + 1.0 - x0) * weight);
    for (i = a + 1u; i < b; ++i) cover[i] += (float)weight;
    cover[b] += (float)((x1 - b) * weight);      /* there is one place more than pixels */
}

typedef void (*IcRow)(IcDraw *d, uint32_t y, const float *cover, void *user);

/* Calls `row` for every row that the edges touch, and forgets them. */
static void ic_cover(IcDraw *d, uint32_t rule, IcRow row, void *user)
{
    const uint32_t lines = d->size <= 64u ? 64u : d->size <= 256u ? 32u : 16u;
    size_t next = 0u, on = 0u, i, n = d->edge_count;
    double top = d->size, bottom = 0.0;
    uint32_t y, y_end, k;
    d->edge_count = 0u;
    if (n == 0u || n > UINT32_MAX / 2u) return;
    if (n > d->order_room || d->order == NULL) {
        free(d->order);
        free(d->cross);
        free(d->cross_turn);
        d->order_room = n;
        d->order = (uint32_t *)malloc(n * 2u * sizeof(uint32_t));
        d->cross = (double *)malloc(n * sizeof(double));
        d->cross_turn = (int *)malloc(n * sizeof(int));
        if (d->order == NULL || d->cross == NULL || d->cross_turn == NULL) {
            d->failed = true;
            d->order_room = 0u;
        }
    }
    if (d->failed) return;
    for (i = 0u; i < n; ++i) {
        d->order[i] = (uint32_t)i;
        if (d->edges[i].y0 < top) top = d->edges[i].y0;
        if (d->edges[i].y1 > bottom) bottom = d->edges[i].y1;
    }
    ic_sorting = d->edges;
    qsort(d->order, n, sizeof(uint32_t), ic_by_top);
    y = top > 0.0 ? (uint32_t)top : 0u;
    y_end = bottom < d->size ? (bottom > 0.0 ? (uint32_t)ceil(bottom) : 0u) : d->size;
    for (; y < y_end; ++y) {
        uint32_t *active = d->order + n;
        memset(d->cover, 0, (d->size + 1u) * sizeof(float));
        for (k = 0u; k < lines; ++k) {
            const double at = y + (k + 0.5) / lines;
            size_t m = 0u, j;
            int turn = 0;
            while (next < n && d->edges[d->order[next]].y0 <= at) active[on++] = d->order[next++];
            for (i = 0u, j = 0u; i < on; ++i) {
                const IcEdge *e = &d->edges[active[i]];
                double x;
                size_t to;
                if (e->y1 <= at) continue;      /* it is over */
                active[j++] = active[i];
                x = e->x0 + (e->x1 - e->x0) * ((at - e->y0) / (e->y1 - e->y0));
                for (to = m++; to > 0u && d->cross[to - 1u] > x; --to) {
                    d->cross[to] = d->cross[to - 1u];
                    d->cross_turn[to] = d->cross_turn[to - 1u];
                }
                d->cross[to] = x;
                d->cross_turn[to] = e->turn;
            }
            on = j;
            for (i = 0u; i + 1u < m; ++i) {
                turn += d->cross_turn[i];
                if (rule == LNV_FILL_EVEN_ODD ? (i % 2u == 0u) : turn != 0) ic_span(d->cover, d->size, d->cross[i], d->cross[i + 1u], 1.0 / lines);
            }
        }
        row(d, y, d->cover, user);
    }
}

/* ==== Paint =================================================================================== */

static void ic_premultiplied(float out[4], LnvColor8 c)
{
    const float a = (float)c.a / 255.0f;
    out[0] = (float)c.r / 255.0f * a;
    out[1] = (float)c.g / 255.0f * a;
    out[2] = (float)c.b / 255.0f * a;
    out[3] = a;
}

static void ic_paint(const IcDraw *d, const uint32_t *w, IcPaint *p)
{
    const LnvColor8 black = {0u, 0u, 0u, 255u};      /* an icon is in no text: what has the color of the text is black */
    LnvColor8 c = black;
    IcMatrix m = d->at[d->depth];
    uint32_t i;
    memset(p, 0, sizeof(*p));
    p->kind = w[0];
    if (w[0] == LNV_LNVD_PAINT_COLOR) {
        memcpy(&c, &w[1], sizeof(c));
        ic_premultiplied(p->color, c);
        return;
    }
    if (w[0] == LNV_LNVD_PAINT_CURRENT) {
        c.a = (uint8_t)w[1];
        ic_premultiplied(p->color, c);
        return;
    }
    p->stops = w[2] & 0xFFu;
    p->spread = w[2] >> 8;
    for (i = 0u; i < p->stops; ++i) {
        const LnvGradientStop *s = &d->stops[w[1] + i];
        c = s->color;
        if ((w[3] >> i & 1u) != 0u) {
            c = black;
            c.a = s->color.a;
        }
        p->at[i] = s->offset;
        ic_premultiplied(p->colors[i], c);
    }
    p->p0.x = ic_float(w[4]);
    p->p0.y = ic_float(w[5]);
    if (w[0] == LNV_LNVD_PAINT_LINEAR) {
        p->p1.x = ic_float(w[6]);
        p->p1.y = ic_float(w[7]);
    } else {
        p->radius = ic_float(w[6]);
        m = ic_mul(m, ic_matrix(w + 7));
    }
    p->back = ic_inverse(m);
}

static void ic_color_at(const IcPaint *p, uint32_t x, uint32_t y, float out[4])
{
    IcPoint q;
    double t;
    uint32_t i, k;
    if (p->kind < LNV_LNVD_PAINT_LINEAR) {
        memcpy(out, p->color, sizeof(p->color));
        return;
    }
    q = ic_apply(p->back, x + 0.5, y + 0.5);
    if (p->kind == LNV_LNVD_PAINT_LINEAR) {
        const double dx = p->p1.x - p->p0.x, dy = p->p1.y - p->p0.y, len = dx * dx + dy * dy;
        t = len > 0.0 ? ((q.x - p->p0.x) * dx + (q.y - p->p0.y) * dy) / len : 1.0;
    } else {
        t = p->radius > 0.0 ? hypot(q.x - p->p0.x, q.y - p->p0.y) / p->radius : 1.0;
    }
    if (p->spread == LNV_GRADIENT_REPEAT) {
        t -= floor(t);
    } else if (p->spread == LNV_GRADIENT_REFLECT) {
        t = fabs(t - 2.0 * floor(t * 0.5 + 0.5));
    }
    for (i = 0u; i < p->stops && p->at[i] <= t; ++i) {}
    if (i == 0u || i == p->stops) {
        memcpy(out, p->colors[i == 0u ? 0u : i - 1u], sizeof(p->colors[0]));
        return;
    }
    t = (t - p->at[i - 1u]) / (p->at[i] - p->at[i - 1u]);
    for (k = 0u; k < 4u; ++k) out[k] = (float)(p->colors[i - 1u][k] + (p->colors[i][k] - p->colors[i - 1u][k]) * t);
}

static void ic_paint_row(IcDraw *d, uint32_t y, const float *cover, void *user)
{
    const IcPaint *p = (const IcPaint *)user;
    const float *clip = d->clips[d->clip] != NULL ? d->clips[d->clip] + (size_t)y * d->size : NULL;
    float *to = d->layers[d->layer] + (size_t)y * d->size * 4u;
    uint32_t x, k;
    for (x = 0u; x < d->size; ++x, to += 4) {
        float color[4], a = cover[x] > 1.0f ? 1.0f : cover[x];
        if (clip != NULL) a *= clip[x];
        if (a <= 0.0f) continue;
        ic_color_at(p, x, y, color);
        for (k = 0u; k < 4u; ++k) to[k] = color[k] * a + to[k] * (1.0f - color[3] * a);
    }
}

static void ic_clip_row(IcDraw *d, uint32_t y, const float *cover, void *user)
{
    const float *under = d->clip != 0u && d->clips[d->clip] != NULL ? d->clips[d->clip] + (size_t)y * d->size : NULL;
    float *to = (float *)user + (size_t)y * d->size;
    uint32_t x;
    for (x = 0u; x < d->size; ++x) to[x] = (cover[x] > 1.0f ? 1.0f : cover[x]) * (under != NULL ? under[x] : 1.0f);
}

/* ==== The commands ============================================================================ */

static float *ic_layer_memory(IcDraw *d, uint32_t channels)
{
    float *m = (float *)calloc((size_t)d->size * d->size * channels, sizeof(float));
    if (m == NULL) d->failed = true;
    return m;
}

static void ic_push_clip(IcDraw *d, uint32_t rule)
{
    float *m = ic_layer_memory(d, 1u);
    if (m == NULL) return;
    ic_cover(d, rule, ic_clip_row, m);
    d->clips[++d->clip] = m;
}

static void ic_pop_clip(IcDraw *d)
{
    free(d->clips[d->clip]);
    d->clips[d->clip--] = NULL;
}

/* A layer is drawn without the clip around it, which counts when it is put down; the clips of what is in it count inside. */
static void ic_push_layer(IcDraw *d)
{
    d->clips[++d->clip] = NULL;
    d->layers[d->layer + 1u] = ic_layer_memory(d, 4u);
    if (d->layers[d->layer + 1u] != NULL) d->layer++;
}

/* Takes the top layer and puts it on the one below, `opacity` of it, or (mask) leaves of the one below what the top one says. */
static void ic_pop_layer(IcDraw *d, float opacity, bool mask, bool by_brightness)
{
    const size_t count = (size_t)d->size * d->size;
    const float *from = d->layers[d->layer];
    float *to;
    size_t i;
    uint32_t k;
    ic_pop_clip(d);
    to = d->layers[d->layer - 1u];
    if (mask) {
        /* All of it: the reader has made a clip of the rectangle of the mask. */
        for (i = 0u; i < count; ++i) {
            const float light = by_brightness ? 0.2126f * from[i * 4u] + 0.7152f * from[i * 4u + 1u] + 0.0722f * from[i * 4u + 2u] : from[i * 4u + 3u];
            for (k = 0u; k < 4u; ++k) to[i * 4u + k] *= light;
        }
    } else {
        const float *clip = d->clips[d->clip];
        for (i = 0u; i < count; ++i) {
            const float a = clip != NULL ? opacity * clip[i] : opacity;
            const float under = 1.0f - from[i * 4u + 3u] * a;
            for (k = 0u; k < 4u; ++k) to[i * 4u + k] = from[i * 4u + k] * a + to[i * 4u + k] * under;
        }
    }
    free(d->layers[d->layer]);
    d->layers[d->layer--] = NULL;
}

static void ic_play_shape(IcDraw *d, uint32_t op, const uint32_t *w)
{
    const IcMatrix m = d->at[d->depth];
    uint32_t rule = LNV_FILL_NONZERO;
    const uint32_t *paint;
    IcPaint p;
    d->edge_count = 0u;
    switch (op) {
    case LNV_LNVD_FILL_PATH:
        ic_path(d, w + 1, m, NULL);
        rule = w[5];
        paint = w + 6;
        break;
    case LNV_LNVD_FILL_RECT:
        ic_rect(d, w + 1, w + 5, m);
        paint = w + 9;
        break;
    case LNV_LNVD_FILL_ELLIPSE:
        ic_ellipse(d, w + 1, m);
        paint = w + 5;
        break;
    default: {
        IcPen pen;
        memset(&pen, 0, sizeof(pen));
        pen.m = m;
        pen.half = ic_float(w[5]) * 0.5;
        pen.cap = w[6] & 0xFFu;
        pen.join = w[6] >> 8;
        pen.miter = ic_float(w[7]);
        if (op == LNV_LNVD_STROKE_DASHED) {
            pen.dashes = d->dashes + w[8];
            pen.dash_count = w[9];
            pen.offset = ic_float(w[10]);
        }
        if (pen.half <= 0.0) return;
        ic_path(d, w + 1, m, &pen);
        paint = w + (op == LNV_LNVD_STROKE_DASHED ? 11 : 8);
        break;
    }
    }
    ic_paint(d, paint, &p);
    ic_cover(d, rule, ic_paint_row, &p);
}

static void ic_play(IcDraw *d)
{
    const uint32_t *open[LNV_LNVD_MAX_DEPTH];
    const uint32_t *w;
    uint32_t depth = 0u;
    for (w = d->commands; w < d->commands_end && !d->failed; w += w[0] >> 8) {
        const uint32_t op = w[0] & 0xFFu;
        if (op < LNV_LNVD_MASK) open[depth++] = w;
        switch (op) {
        case LNV_LNVD_TRANSFORM:
            d->at[d->depth + 1u] = ic_mul(d->at[d->depth], ic_matrix(w + 1));
            d->depth++;
            break;
        case LNV_LNVD_CLIP_RECT:
            d->edge_count = 0u;
            ic_rect(d, w + 1, NULL, d->at[d->depth]);
            ic_push_clip(d, LNV_FILL_NONZERO);
            break;
        case LNV_LNVD_CLIP_PATH:
            d->edge_count = 0u;
            ic_path(d, w + 1, d->at[d->depth], NULL);
            ic_push_clip(d, w[5]);
            break;
        case LNV_LNVD_LAYER:
        case LNV_LNVD_MASKED:
        case LNV_LNVD_MASK: ic_push_layer(d); break;
        case LNV_LNVD_POP: {
            const uint32_t *o = open[--depth];
            if ((o[0] & 0xFFu) == LNV_LNVD_TRANSFORM) {
                d->depth--;
            } else if ((o[0] & 0xFFu) == LNV_LNVD_LAYER) {
                ic_pop_layer(d, ic_float(o[5]), false, false);
            } else if ((o[0] & 0xFFu) == LNV_LNVD_MASKED) {
                const uint32_t *m = o;
                uint32_t nested = 0u;      /* the MASK that belongs to it */
                for (m += m[0] >> 8; (m[0] & 0xFFu) != LNV_LNVD_MASK || nested != 0u; m += m[0] >> 8) {
                    const uint32_t what = m[0] & 0xFFu;
                    if (what < LNV_LNVD_MASK) nested++;
                    else if (what == LNV_LNVD_POP) nested--;
                }
                ic_pop_layer(d, 1.0f, true, m[1] != 0u);
                ic_pop_layer(d, 1.0f, false, false);
            } else {
                ic_pop_clip(d);
            }
            break;
        }
        default: ic_play_shape(d, op, w); break;
        }
    }
}

/* ==== From outside ============================================================================ */

static uint32_t ic_u32(const uint8_t *data, uint32_t at)
{
    uint32_t v;
    memcpy(&v, data + at, sizeof(v));
    return v;
}

bool iconc_draw(const uint8_t *data, uint32_t size, unsigned char *out_rgba)
{
    const double w = ic_float(ic_u32(data, LNV_LNVD_AT_WIDTH)), h = ic_float(ic_u32(data, LNV_LNVD_AT_HEIGHT)), scale = size / (w > h ? w : h);
    uint32_t count[5], i, k;
    size_t at = LNV_LNVD_HEADER_SIZE, px;
    bool fine;
    IcDraw d;
    memset(&d, 0, sizeof(d));
    for (i = 0u; i < 5u; ++i) count[i] = ic_u32(data, LNV_LNVD_AT_COUNTS + i * 4u);
    d.size = size;
    d.points = (const LnvVec2 *)(const void *)(data + at);
    at += (size_t)count[1] * 8u;
    d.stops = (const LnvGradientStop *)(const void *)(data + at);
    at += (size_t)count[3] * 8u;
    d.dashes = (const float *)(const void *)(data + at);
    at += (size_t)count[4] * 4u;
    d.commands = (const uint32_t *)(const void *)(data + at);
    d.commands_end = d.commands + count[0];
    d.verbs = data + at + (size_t)count[0] * 4u;
    /* An icon is a square: what is not stands in the middle of one. */
    d.at[0].a = d.at[0].d = scale;
    d.at[0].e = (size - w * scale) * 0.5;
    d.at[0].f = (size - h * scale) * 0.5;
    d.layers[0] = ic_layer_memory(&d, 4u);
    d.cover = (float *)malloc((size + 1u) * sizeof(float));
    if (d.cover == NULL) d.failed = true;
    if (!d.failed) ic_play(&d);
    fine = !d.failed;
    for (px = 0u; fine && px < (size_t)size * size; ++px) {
        const float *from = d.layers[0] + px * 4u, a = from[3];
        for (k = 0u; k < 4u; ++k) {
            const float v = (k < 3u ? (a > 0.0f ? from[k] / a : 0.0f) : a) * 255.0f + 0.5f;
            out_rgba[px * 4u + k] = (unsigned char)(v <= 0.0f ? 0.0f : v >= 255.0f ? 255.0f : v);
        }
        if (out_rgba[px * 4u + 3u] == 0u) memset(out_rgba + px * 4u, 0, 4u);
    }
    for (i = 0u; i < IC_MAX_LAYERS; ++i) free(d.layers[i]);
    for (i = 0u; i < LNV_ARRAY_COUNT(d.clips); ++i) free(d.clips[i]);
    free(d.edges);
    free(d.line);
    free(d.order);
    free(d.cross);
    free(d.cross_turn);
    free(d.cover);
    return fine;
}
