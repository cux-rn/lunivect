/*
 * Lunivect Render2D - lnv_canvas_stroke_shape: dashes, trimming and every paint (RFC-0029 §5.2).
 * SPDX-License-Identifier: MIT
 *
 * The line is not cut into dashes here. A rectangle, a circle or a line is one instance, a path one for each straight piece, and
 * shaders/render2d_stroke.hlsl finds the dashes from the length along the line. The pattern, its offset and the trimming are in
 * the table of styles (fx.c), so that the geometry of a long path can stay on the GPU while only they change.
 */
#include "render2d_internal.h"
#include "shaders/generated/render2d_stroke.h"

#include <float.h>

#define R2D_STK_FAR 1e9f                       /* FAR in the shader */
#define R2D_STK_TOL_PX 0.1                     /* of curves: how far a dash is off depends on it */
#define R2D_STK_SMOOTH_COS 0.93969262          /* 20 degrees: up to here two pieces belong to a curve */
#define R2D_STK_MAX_DASH 1e7

/* The same numbers as in the shader. */
#define R2D_STK_PIECE 0.0f
#define R2D_STK_RRECT 1.0f
#define R2D_STK_ARC 2.0f
#define R2D_STK_OPEN 0u
#define R2D_STK_SMOOTH 1u
#define R2D_STK_CORNER 2u
#define R2D_STK_JOIN_MITER 0u
#define R2D_STK_JOIN_ROUND 1u
#define R2D_STK_JOIN_BEVEL 2u
#define R2D_STK_FAR_ROUND 1u
#define R2D_STK_FAR_SQUARE 2u

/* Geometry that is kept (kept.c): from so many pieces on, as soon as it comes again in a later frame. */
#define R2D_STK_KEEP_MIN_PIECES 256u

/* KI-2220: for shapes up to 254 pieces, publish the pieces into StyleTable so each pixel resolves ownership only among
 * pieces that actually draw there (capped at 16 overlapping neighbors per piece). */
#define R2D_STK_TABLE_MAX_PIECES 254u
#define R2D_STK_MAX_NEIGHBORS 16u

/* Pixels inside of a rectangle from which on it is drawn as a frame. */
#define R2D_STK_FRAME_MIN 2048.0

/* One call of lnv_canvas_stroke_shape. */
typedef struct R2dStk_ {
    LnvCanvas *c;
    const LnvCanvasStroke *stroke;
    LnvR2dShaderRec_ *shader;
    LnvMat3 phys;
    bool snap;
    double period;                             /* DIP; 0 = solid */
    bool whole;                                /* not trimmed */
    double from, to;                           /* the part that is drawn, in lengths of the shape: 0 <= from < 1, from < to <= from + 1 */
    LnvR2dFxStyle_ style;                      /* complete but for half of the width and the trimming */
} R2dStk_;

static const char r2d_stk_fn[] = "lnv_canvas_stroke_shape";

/* ---- Pattern and style ------------------------------------------------------------------------ */

static double r2d_stk_dash(const LnvCanvasStroke *s, uint32_t i)
{
    double d = (double)s->dashes[i % s->dash_count];
    return d < R2D_STK_MAX_DASH ? d : R2D_STK_MAX_DASH;
}

/* The rows of the style that say where the dashes are. */
static void r2d_stk_pattern(R2dStk_ *k)
{
    const LnvCanvasStroke *s = k->stroke;
    float (*row)[4] = &k->style.row[LNV_R2D_FX_PAINT_ROWS];
    uint32_t i, n = 0u, count = s->dash_count + (s->dash_count & 1u) * s->dash_count;
    double at = 0.0, on = 0.0, phase, grow = 1.0;

    row[0][1] = (float)s->stroke.cap;
    k->style.rows = LNV_R2D_FX_PAINT_ROWS + LNV_R2D_FX_STROKE_ROWS;
    for (i = 0u; i < count; ++i) k->period += r2d_stk_dash(s, i);
    if (k->period <= 0.0) return;   /* solid, also if every length is 0 (SVG) */

    phase = fmod((double)s->dash_offset, k->period);
    if (phase < 0.0) phase += k->period;
    if (k->period < 1e-6) grow = 1e-6 / k->period;   /* only the mean is seen, and it stays the same */
    for (i = 0u; i < count; i += 2u) {
        double len = r2d_stk_dash(s, i);
        if (len > 0.0 || s->stroke.cap != LNV_STROKE_CAP_BUTT) {
            float *q = row[LNV_R2D_FX_STROKE_ROWS + n / 2u] + (n % 2u) * 2u;
            q[0] = (float)(at * grow);
            q[1] = (float)((at + len) * grow);
            on += len;
            n++;
        }
        at += len + r2d_stk_dash(s, i + 1u);
    }
    row[0][2] = (float)n;
    row[0][3] = (float)(on * grow);
    row[1][0] = (float)(k->period * grow);
    row[1][1] = (float)(phase * grow);
    if (row[1][1] >= row[1][0]) row[1][1] = 0.0f;
    k->period *= grow;
    k->style.rows += (n + 1u) / 2u;
}

/* Put the style into a table. `total`: length of the whole shape, like half_w in units of the instances. `out_index`: NULL for
 * pieces with a buffer of their own, which may be kept for later frames. */
static bool r2d_stk_style_extra(R2dStk_ *k, double half_w, double total, const float (*extra)[4], uint32_t extra_rows,
                                LnvR2dDrawItem_ *item, uint32_t *out_index)
{
    float (*row)[4] = &k->style.row[LNV_R2D_FX_PAINT_ROWS];
    row[0][0] = (float)half_w;
    row[1][2] = extra_rows > 0u ? (float)(k->style.rows + k->style.stop_rows) : 0.0f;
    row[1][3] = 0.0f;
    row[2][0] = -R2D_STK_FAR;
    row[2][1] = R2D_STK_FAR;
    row[2][2] = 1.0f;
    row[2][3] = 0.0f;
    if (!k->whole) {
        if (k->from > 0.0) row[2][0] = (float)(k->from * total);
        if (k->to < 1.0) {
            row[2][1] = (float)(k->to * total);
        } else if (k->to > 1.0) {   /* over the end: go on at the beginning */
            row[2][2] = -R2D_STK_FAR;
            row[2][3] = (float)((k->to - 1.0) * total);
        }
    }
    item->custom_shader = k->shader;
    return lnv_r2d_fx_style_extra_(k->c, &k->style, extra, extra_rows, r2d_stk_fn, item, out_index);
}

static bool r2d_stk_style(R2dStk_ *k, double half_w, double total, LnvR2dDrawItem_ *item, uint32_t *out_index)
{
    return r2d_stk_style_extra(k, half_w, total, NULL, 0u, item, out_index);
}

/* How much longer the dashes of a closed contour are drawn, so that a whole number of patterns fits. */
static double r2d_stk_fit(const R2dStk_ *k, double unit, double total, bool closed)
{
    double n, period = k->period * unit;
    if (!closed || (k->stroke->flags & LNV_CANVAS_STROKE_FIT_DASHES) == 0u || !(period > 0.0) || !(total > 0.0)) return 1.0;
    n = floor(total / period + 0.5);
    if (n < 1.0) n = 1.0;
    return total / (n * period);
}

/* The inside of a large rectangle is left out: four quads around it. Every pixel would cost nearly as much as one on the line, on a
 * phone some 10 ms for a selection as large as the screen. Only without a rotation, and cut between pixels, so that no pixel is in two
 * of them. Returns how many. */
static uint32_t r2d_stk_frame(const LnvR2dInstance_ *inst, double half_w, float quads[4][4])
{
    const float *m = inst->xform_m, *q = inst->quad;
    double radius = 0.0, cut[2][2];
    uint32_t i;
    if (inst->meta[0] != R2D_STK_RRECT || m[1] != 0.0f || m[2] != 0.0f || m[0] == 0.0f || m[3] == 0.0f) return 0u;
    for (i = 0u; i < 4u; ++i) radius = fmax(radius, (double)inst->params[i]);
    for (i = 0u; i < 2u; ++i) {   /* in pixels, then back */
        double scale = fabs((double)m[3u * i]), at = inst->xform_t_size[i], in = (inst->xform_t_size[2u + i] - radius - half_w) * scale - 2.0;
        cut[i][0] = ceil(at - in);
        cut[i][1] = floor(at + in);
        if (!(cut[i][1] > cut[i][0])) return 0u;
    }
    if ((cut[0][1] - cut[0][0]) * (cut[1][1] - cut[1][0]) < R2D_STK_FRAME_MIN) return 0u;
    for (i = 0u; i < 2u; ++i) {
        double a = (cut[i][0] - inst->xform_t_size[i]) / m[3u * i], b = (cut[i][1] - inst->xform_t_size[i]) / m[3u * i];
        cut[i][0] = a < b ? a : b;   /* the other way round if it is mirrored */
        cut[i][1] = a < b ? b : a;
    }
    for (i = 0u; i < 4u; ++i) {
        uint32_t across = i < 2u ? 1u : 0u;   /* the upper and the lower one have the corners */
        double lo = (i & 1u) == 0u ? -(double)q[2u + across] : cut[across][1], hi = (i & 1u) == 0u ? cut[across][0] : (double)q[2u + across];
        double from = across == 1u ? -(double)q[2] : cut[1][0], to = across == 1u ? (double)q[2] : cut[1][1];
        quads[i][across] = (float)(0.5 * (lo + hi));
        quads[i][2u + across] = (float)(0.5 * (hi - lo));
        quads[i][1u - across] = (float)(0.5 * (from + to));
        quads[i][3u - across] = (float)(0.5 * (to - from));
    }
    return 4u;
}

/* An instance with all of a shape. `unit`: its units in a DIP. */
static void r2d_stk_emit(R2dStk_ *k, LnvR2dInstance_ *inst, double half_w, double unit, double total, bool closed)
{
    LnvR2dDrawItem_ item;
    float quads[4][4];
    uint32_t index = 0u, i, n;
    memset(&item, 0, sizeof(item));
    if (!r2d_stk_style(k, half_w, total, &item, &index)) return;
    inst->extra[1] = (float)index;
    inst->extra[2] = (float)total;
    inst->meta[1] = (float)(unit * r2d_stk_fit(k, unit, total, closed));
    item.inst = *inst;
    n = r2d_stk_frame(inst, half_w, quads);
    if (n == 0u) lnv_r2d_fx_push_(k->c, &item, r2d_stk_fn);
    for (i = 0u; i < n && k->c->error == LNV_OK; ++i) {
        memcpy(item.inst.quad, quads[i], sizeof(quads[i]));
        lnv_r2d_fx_push_(k->c, &item, r2d_stk_fn);
    }
}

/* ---- Rectangles, circles, lines --------------------------------------------------------------- */

static float r2d_stk_out(float w, LnvStrokeAlign align, bool snap)
{
    if (align == LNV_STROKE_INSIDE) return 0.0f;
    if (align == LNV_STROKE_OUTSIDE) return w;
    return snap ? floorf(0.5f * w) : 0.5f * w;
}

static float r2d_stk_middle(float radius, float out, float half_w, float *outer)
{
    *outer = radius > 1e-5f ? radius + out : 0.0f;
    return *outer > half_w ? *outer - half_w : 0.0f;
}

/* Where the edges are is as in r2d_draw_rrect_impl. */
static void r2d_stk_rect(R2dStk_ *k, LnvRect rect, LnvCornerRadii radii)
{
    LnvR2dInstance_ inst;
    float w = k->stroke->stroke.width, hx, hy, half_w, out, unit = 1.0f, mx = 1.5f, my = 1.5f, straight;
    const float *m = k->phys.m;

    if (rect.w <= 0.0f || rect.h <= 0.0f) return;
    memset(&inst, 0, sizeof(inst));
    radii = lnv_r2d_clamp_radii_(radii, rect.w, rect.h);
    if (k->snap) {
        float x0 = floorf(m[6] + rect.x * m[0] + 0.5f), x1 = floorf(m[6] + (rect.x + rect.w) * m[0] + 0.5f);
        float y0 = floorf(m[7] + rect.y * m[4] + 0.5f), y1 = floorf(m[7] + (rect.y + rect.h) * m[4] + 0.5f);
        if (!(x1 > x0) || !(y1 > y0)) return;
        unit = m[0] < m[4] ? m[0] : m[4];
        w = floorf(w * unit + 0.5f);
        if (!(w >= 1.0f)) w = 1.0f;
        hx = 0.5f * (x1 - x0);
        hy = 0.5f * (y1 - y0);
        radii.top_left *= unit;
        radii.top_right *= unit;
        radii.bottom_right *= unit;
        radii.bottom_left *= unit;
        radii = lnv_r2d_clamp_radii_(radii, 2.0f * hx, 2.0f * hy);
        inst.xform_m[0] = inst.xform_m[3] = 1.0f;
        inst.xform_t_size[0] = 0.5f * (x0 + x1);
        inst.xform_t_size[1] = 0.5f * (y0 + y1);
    } else {
        LnvVec2 at = lnv_mat3_transform_point(k->phys, lnv_vec2(rect.x + 0.5f * rect.w, rect.y + 0.5f * rect.h));
        hx = 0.5f * rect.w;
        hy = 0.5f * rect.h;
        inst.xform_m[0] = m[0];
        inst.xform_m[1] = m[1];
        inst.xform_m[2] = m[3];
        inst.xform_m[3] = m[4];
        inst.xform_t_size[0] = at.x;
        inst.xform_t_size[1] = at.y;
        lnv_r2d_aa_margin_(inst.xform_m, 1.5f, &mx, &my);
    }
    out = r2d_stk_out(w, k->stroke->stroke.align, k->snap);
    hx += out;
    hy += out;
    inst.quad[2] = hx + mx;
    inst.quad[3] = hy + my;
    /* A line that is wider than the rectangle fills it; its middle keeps a length, so that there is something to measure. */
    half_w = 0.5f * w;
    if (half_w > 0.999f * hx) half_w = 0.999f * hx;
    if (half_w > 0.999f * hy) half_w = 0.999f * hy;
    hx -= half_w;
    hy -= half_w;
    inst.params[0] = r2d_stk_middle(radii.top_left, out, half_w, &inst.paint0[0]);
    inst.params[1] = r2d_stk_middle(radii.top_right, out, half_w, &inst.paint0[1]);
    inst.params[2] = r2d_stk_middle(radii.bottom_right, out, half_w, &inst.paint0[2]);
    inst.params[3] = r2d_stk_middle(radii.bottom_left, out, half_w, &inst.paint0[3]);
    straight = inst.params[0] + inst.params[1] + inst.params[2] + inst.params[3];
    inst.xform_t_size[2] = hx;
    inst.xform_t_size[3] = hy;
    inst.meta[0] = R2D_STK_RRECT;
    r2d_stk_emit(k, &inst, half_w, unit, 4.0 * ((double)hx + hy) - (2.0 - 0.5 * (double)LNV_R2D_PI) * straight, true);
}

/* An arc from `start` over `sweep`, |sweep| <= 2 pi. */
static void r2d_stk_arc(R2dStk_ *k, LnvVec2 center, double radius, double start, double sweep)
{
    LnvR2dInstance_ inst;
    const float *m = k->phys.m;
    bool closed = fabs(sweep) >= (double)LNV_R2D_TWO_PI;
    double ca = cos(start), sa = sin(start), flip = sweep < 0.0 ? -1.0 : 1.0, half_w = 0.5 * (double)k->stroke->stroke.width, ext;
    LnvVec2 at = lnv_mat3_transform_point(k->phys, center);
    float mx, my;

    if (!(radius > 0.0) || sweep == 0.0) return;
    memset(&inst, 0, sizeof(inst));
    inst.xform_m[0] = (float)(m[0] * ca + m[3] * sa);
    inst.xform_m[1] = (float)(m[1] * ca + m[4] * sa);
    inst.xform_m[2] = (float)((-m[0] * sa + m[3] * ca) * flip);
    inst.xform_m[3] = (float)((-m[1] * sa + m[4] * ca) * flip);
    inst.xform_t_size[0] = at.x;
    inst.xform_t_size[1] = at.y;
    inst.xform_t_size[2] = (float)radius;
    inst.xform_t_size[3] = closed ? LNV_R2D_TWO_PI : (float)fabs(sweep);
    lnv_r2d_aa_margin_(inst.xform_m, 1.5f, &mx, &my);
    ext = radius + half_w;
    inst.quad[2] = (float)ext + mx;
    inst.quad[3] = (float)ext + my;
    inst.meta[0] = R2D_STK_ARC;
    inst.meta[2] = closed ? 1.0f : 0.0f;
    r2d_stk_emit(k, &inst, half_w, 1.0, radius * (double)inst.xform_t_size[3], closed);
}

/* Where the line is is as in r2d_emit_line_seg, but it keeps its direction. */
static void r2d_stk_line(R2dStk_ *k, LnvVec2 from, LnvVec2 to)
{
    LnvR2dInstance_ inst;
    const float *m = k->phys.m;
    double dx = (double)to.x - from.x, dy = (double)to.y - from.y, len = hypot(dx, dy), unit = 1.0;
    double half_w = 0.5 * (double)k->stroke->stroke.width, ext;
    float mx = 1.5f, my = 1.5f;

    memset(&inst, 0, sizeof(inst));
    if (len < 1e-6) {
        if (k->stroke->stroke.cap == LNV_STROKE_CAP_BUTT) return;
        dx = 1.0;
        dy = len = 0.0;
    } else {
        dx /= len;
        dy /= len;
    }
    if (k->snap && len > 0.0 && (fabs(dx) * len < 1e-6 || fabs(dy) * len < 1e-6)) {
        bool flat = fabs(dy) < fabs(dx);
        float w = floorf(k->stroke->stroke.width * (flat ? m[4] : m[0]) + 0.5f), x0, y0, x1, y1, across;
        bool odd;
        if (!(w >= 1.0f)) w = 1.0f;
        odd = w < 16777216.0f && ((uint32_t)w & 1u) != 0u;
        x0 = m[6] + from.x * m[0];
        y0 = m[7] + from.y * m[4];
        x1 = m[6] + to.x * m[0];
        y1 = m[7] + to.y * m[4];
        across = flat ? y0 : x0;
        across = odd ? floorf(across) + 0.5f : floorf(across + 0.5f);
        x0 = flat ? floorf(x0 + 0.5f) : across;
        x1 = flat ? floorf(x1 + 0.5f) : across;
        y0 = flat ? across : floorf(y0 + 0.5f);
        y1 = flat ? across : floorf(y1 + 0.5f);
        dx = flat ? (dx < 0.0 ? -1.0 : 1.0) : 0.0;
        dy = flat ? 0.0 : (dy < 0.0 ? -1.0 : 1.0);
        len = fabs((double)x1 - x0) + fabs((double)y1 - y0);
        unit = flat ? m[0] : m[4];
        half_w = 0.5 * (double)w;
        inst.xform_m[0] = (float)dx;
        inst.xform_m[1] = (float)dy;
        inst.xform_m[2] = (float)-dy;
        inst.xform_m[3] = (float)dx;
        inst.xform_t_size[0] = x0;
        inst.xform_t_size[1] = y0;
    } else {
        LnvVec2 at = lnv_mat3_transform_point(k->phys, from);
        inst.xform_m[0] = (float)(m[0] * dx + m[3] * dy);
        inst.xform_m[1] = (float)(m[1] * dx + m[4] * dy);
        inst.xform_m[2] = (float)(-m[0] * dy + m[3] * dx);
        inst.xform_m[3] = (float)(-m[1] * dy + m[4] * dx);
        inst.xform_t_size[0] = at.x;
        inst.xform_t_size[1] = at.y;
        lnv_r2d_aa_margin_(inst.xform_m, 1.5f, &mx, &my);
    }
    ext = k->stroke->stroke.cap == LNV_STROKE_CAP_BUTT ? 0.0 : half_w;
    inst.xform_t_size[2] = (float)len;
    inst.quad[0] = (float)(0.5 * len);
    inst.quad[2] = (float)(0.5 * len + ext) + mx;
    inst.quad[3] = (float)half_w + my;
    inst.meta[0] = R2D_STK_PIECE;
    r2d_stk_emit(k, &inst, half_w, unit, len, false);
}

/* ---- Straight pieces -------------------------------------------------------------------------- */

/* What two pieces that meet have in common: the line between the pixels of the one and of the other, the same for both. */
typedef struct R2dStkCorner_ {
    uint32_t type;                             /* R2D_STK_OPEN .. */
    uint32_t join;
    uint32_t beyond;                           /* what the piece behind it needs to know: is there something round or square? */
    double reach;                              /* how far the line sticks out over the corner */
    float divide[3];                           /* pixels with xy . pixel > z belong to the second piece */
} R2dStkCorner_;

static void r2d_stk_corner(const R2dStk_ *k, const double at[2], const double d0[2], const double d1[2], double half_w,
                           R2dStkCorner_ *out)
{
    const float *m = k->phys.m;
    const LnvStroke *s = &k->stroke->stroke;
    double turn = d0[0] * d1[0] + d0[1] * d1[1], nx = d0[0] + d1[0], ny = d0[1] + d1[1], len = hypot(nx, ny), px, py, half;
    if (len < 1e-6) {   /* straight back */
        nx = -d1[1];
        ny = d1[0];
        len = 1.0;
    }
    nx /= len;
    ny /= len;
    /* Normals go with the inverse of the matrix, turned over; its determinant does not matter but for the sign. */
    px = (double)m[4] * nx - (double)m[1] * ny;
    py = -(double)m[3] * nx + (double)m[0] * ny;
    if ((double)m[0] * m[4] - (double)m[1] * m[3] < 0.0) {
        px = -px;
        py = -py;
    }
    len = hypot(px, py);
    if (len > 0.0) {
        px /= len;
        py /= len;
    }
    out->divide[0] = (float)px;
    out->divide[1] = (float)py;
    out->divide[2] = (float)(px * ((double)m[0] * at[0] + (double)m[3] * at[1] + m[6]) + py * ((double)m[1] * at[0] + (double)m[4] * at[1] + m[7]));
    half = sqrt(0.5 * (1.0 + (turn > -1.0 ? turn : -1.0)));   /* cosine of half the turn */
    if (turn > R2D_STK_SMOOTH_COS) {
        out->type = R2D_STK_SMOOTH;
        out->join = R2D_STK_JOIN_MITER;
        out->reach = half_w * 0.18;                          /* tan(10 degrees) */
    } else {
        double limit = s->miter_limit == 0.0f ? 4.0 : (double)s->miter_limit;
        out->type = R2D_STK_CORNER;
        out->join = s->join == LNV_STROKE_JOIN_ROUND ? R2D_STK_JOIN_ROUND
                  : s->join == LNV_STROKE_JOIN_MITER && half > 1e-6 && 1.0 / half <= limit ? R2D_STK_JOIN_MITER : R2D_STK_JOIN_BEVEL;
        out->reach = half_w;
        if (out->join == R2D_STK_JOIN_MITER) {
            double t = half_w * sqrt(1.0 - half * half) / half;
            if (t > out->reach) out->reach = t;
        }
    }
    out->beyond = out->type == R2D_STK_CORNER && out->join == R2D_STK_JOIN_ROUND ? R2D_STK_FAR_ROUND : 0u;
}

/* A contour without points that are the same as the one before. */
typedef struct R2dStkContour_ {
    const double (*pts)[2];
    uint32_t count;                            /* of points */
    uint32_t pieces;
    bool closed;
    double length;
} R2dStkContour_;

static double r2d_stk_dir(const R2dStkContour_ *q, uint32_t i, double out[2])
{
    const double *a = q->pts[i], *b = q->pts[i + 1u == q->count ? 0u : i + 1u];
    double dx = b[0] - a[0], dy = b[1] - a[1], len = hypot(dx, dy);
    if (len > 0.0) {
        out[0] = dx / len;
        out[1] = dy / len;
    } else {   /* a contour that is a point */
        out[0] = 1.0;
        out[1] = 0.0;
    }
    return len;
}

/* The corner at point `j`; `j` may be over the end of a closed contour. */
static void r2d_stk_vertex(const R2dStk_ *k, const R2dStkContour_ *q, uint32_t j, double half_w, R2dStkCorner_ *out)
{
    double d0[2], d1[2];
    memset(out, 0, sizeof(*out));
    if (!q->closed && (j == 0u || j >= q->pieces)) {
        out->beyond = k->stroke->stroke.cap == LNV_STROKE_CAP_ROUND ? R2D_STK_FAR_ROUND
                    : k->stroke->stroke.cap == LNV_STROKE_CAP_SQUARE ? R2D_STK_FAR_SQUARE : 0u;
        return;
    }
    j %= q->pieces;
    (void)r2d_stk_dir(q, j == 0u ? q->pieces - 1u : j - 1u, d0);
    (void)r2d_stk_dir(q, j, d1);
    r2d_stk_corner(k, q->pts[j], d0, d1, half_w, out);
    if (q->closed && q->pieces == 2u && j == 1u) {   /* there and back: both corners divide along one line, with the same numbers */
        r2d_stk_corner(k, q->pts[0], d1, d0, half_w, out);
        out->divide[0] = -out->divide[0];
        out->divide[1] = -out->divide[1];
        out->divide[2] = -out->divide[2] - 1.0f / 1024.0f;   /* the step of owns() in the shader: one of the two gets a pixel on the line */
    }
}

/* True if a trim or dash boundary can fall within `half_w` of contour length `at`, so a smooth vertex needs `half_w` quad reach. */
static bool r2d_stk_cap_near(const R2dStk_ *k, double at, double before, double contour_len, double shape_total, double half_w)
{
    if (k->stroke->stroke.cap == LNV_STROKE_CAP_BUTT) return false;
    if (k->period > 0.0 && k->period < contour_len + 2.0 * half_w) return true;
    if (!k->whole) {
        double s = at + before;
        double t0 = k->from > 0.0 ? k->from * shape_total : -R2D_STK_FAR;
        double t1 = k->to < 1.0 ? k->to * shape_total : R2D_STK_FAR;
        if (fabs(s - t0) <= half_w + 1.0 || fabs(s - t1) <= half_w + 1.0) return true;
        if (k->to > 1.0 && fabs(s - (k->to - 1.0) * shape_total) <= half_w + 1.0) return true;
    }
    return false;
}

/* Write the instances of a contour. `before`: length of the contours before it. When `seg_rows` is non-NULL, also fill
 * 3 StyleTable rows and a DIP bounding box per piece for KI-2220 drawn-segment ownership. */
static LnvR2dInstance_ *r2d_stk_write(const R2dStk_ *k, const R2dStkContour_ *q, double half_w, double before,
                                      double shape_total, uint32_t base_idx, float (*seg_rows)[4], float (*dip_boxes)[4],
                                      LnvR2dInstance_ *dst, float box[4])
{
    const float *m = k->phys.m;
    R2dStkCorner_ before0, at0, at1, after1;   /* at the point before the piece, at its two, and at the one after it */
    double dir[2], prev[2] = {0.0, 0.0}, next[2], len, len_prev = 0.0, len_next = 0.0, s = 0.0;
    float fit = (float)r2d_stk_fit(k, 1.0, q->length, q->closed);
    bool square = k->stroke->stroke.cap == LNV_STROKE_CAP_SQUARE;
    uint32_t i;

    len = r2d_stk_dir(q, 0u, dir);
    if (q->closed) len_prev = r2d_stk_dir(q, q->pieces - 1u, prev);
    r2d_stk_vertex(k, q, q->closed ? q->pieces - 1u : 0u, half_w, &before0);
    r2d_stk_vertex(k, q, 0u, half_w, &at0);
    r2d_stk_vertex(k, q, 1u, half_w, &at1);
    for (i = 0u; i < q->pieces; ++i) {
        LnvR2dInstance_ inst;
        bool last = i + 1u == q->pieces;
        const double *a = q->pts[i];
        const double *b = q->count == 1u ? a : q->pts[i + 1u == q->count ? 0u : i + 1u];
        double ext0, ext1, wide = half_w, turned[2], flags;
        float mx, my, cx, cy, ax, ay;

        next[0] = next[1] = 0.0;
        if (!last || q->closed) len_next = r2d_stk_dir(q, last ? 0u : i + 1u, next);
        r2d_stk_vertex(k, q, i + 2u, half_w, &after1);
        memset(&inst, 0, sizeof(inst));
        inst.xform_m[0] = (float)(m[0] * dir[0] + m[3] * dir[1]);
        inst.xform_m[1] = (float)(m[1] * dir[0] + m[4] * dir[1]);
        inst.xform_m[2] = (float)(-m[0] * dir[1] + m[3] * dir[0]);
        inst.xform_m[3] = (float)(-m[1] * dir[1] + m[4] * dir[0]);
        inst.xform_t_size[0] = (float)((double)m[0] * a[0] + (double)m[3] * a[1] + m[6]);
        inst.xform_t_size[1] = (float)((double)m[1] * a[0] + (double)m[4] * a[1] + m[7]);
        inst.xform_t_size[2] = (float)len;
        ext0 = at0.type == R2D_STK_OPEN ? (k->stroke->stroke.cap == LNV_STROKE_CAP_BUTT ? 0.0 : half_w) : at0.reach;
        ext1 = at1.type == R2D_STK_OPEN ? (k->stroke->stroke.cap == LNV_STROKE_CAP_BUTT ? 0.0 : half_w) : at1.reach;
        if (ext0 < half_w && r2d_stk_cap_near(k, s, before, q->length, shape_total, half_w)) ext0 = half_w;
        if (ext1 < half_w && r2d_stk_cap_near(k, s + len, before, q->length, shape_total, half_w)) ext1 = half_w;
        if (square && (at0.type == R2D_STK_CORNER || at1.type == R2D_STK_CORNER)) {
            /* The corners of a square cap of the piece beside this one are further away than half the width. */
            wide = half_w * 1.4143;
            if (ext0 < wide) ext0 = wide;
            if (ext1 < wide) ext1 = wide;
        }
        lnv_r2d_aa_margin_(inst.xform_m, 1.5f, &mx, &my);
        inst.quad[0] = (float)(0.5 * (len + ext1 - ext0));
        inst.quad[2] = (float)(0.5 * (len + ext1 + ext0)) + mx;
        inst.quad[3] = (float)wide + my;
        /* The points before and after, seen from the first point in the direction of the piece. */
        turned[0] = prev[0] * dir[0] + prev[1] * dir[1];
        turned[1] = prev[1] * dir[0] - prev[0] * dir[1];
        inst.params[0] = (float)(-turned[0] * len_prev);
        inst.params[1] = (float)(-turned[1] * len_prev);
        turned[0] = next[0] * dir[0] + next[1] * dir[1];
        turned[1] = next[1] * dir[0] - next[0] * dir[1];
        inst.params[2] = (float)(len + turned[0] * len_next);
        inst.params[3] = (float)(turned[1] * len_next);
        inst.extra[0] = (float)s;
        inst.extra[2] = (float)q->length;
        inst.extra[3] = (float)before;
        inst.paint0[0] = at0.divide[0];
        inst.paint0[1] = at0.divide[1];
        inst.paint0[2] = at0.divide[2];
        inst.paint1[2] = at1.divide[0];
        inst.paint1[3] = at1.divide[1];
        inst.paint1[0] = at1.divide[2];
        flags = (double)(at0.type | at1.type << 2 | at0.join << 4 | at1.join << 6 | (q->closed && i == 0u ? 0x100u : 0u) |
                         (q->closed && last ? 0x200u : 0u) | (q->closed ? 0x400u : 0u) | before0.beyond << 11 | after1.beyond << 13);
        inst.meta[0] = R2D_STK_PIECE;
        inst.meta[1] = fit;
        inst.meta[2] = (float)flags;

        if (seg_rows != NULL) {
            uint32_t idx = base_idx + i;
            uint32_t prev_idx = at0.type == R2D_STK_OPEN ? 255u : (i == 0u ? base_idx + q->pieces - 1u : idx - 1u);
            uint32_t next_idx = at1.type == R2D_STK_OPEN ? 255u : (last ? base_idx : idx + 1u);
            double lx = 0.5 * (len + ext1 - ext0), hx = 0.5 * (len + ext1 + ext0) + (double)mx, hy = wide + (double)my;
            double dcx = a[0] + lx * dir[0], dcy = a[1] + lx * dir[1];
            double dex = fabs(dir[0]) * hx + fabs(dir[1]) * hy, dey = fabs(dir[1]) * hx + fabs(dir[0]) * hy;
            float (*sr)[4] = seg_rows + (size_t)idx * 3u;
            inst.xform_t_size[3] = (float)idx;
            sr[0][0] = (float)a[0];
            sr[0][1] = (float)a[1];
            sr[0][2] = (float)b[0];
            sr[0][3] = (float)b[1];
            sr[1][0] = (float)s;
            sr[1][1] = (float)q->length;
            sr[1][2] = (float)before;
            sr[1][3] = fit;
            sr[2][0] = (float)flags;
            sr[2][1] = (float)(prev_idx + next_idx * 256u);
            sr[2][2] = (float)ext0;
            sr[2][3] = (float)ext1;
            dip_boxes[idx][0] = (float)(dcx - dex);
            dip_boxes[idx][1] = (float)(dcy - dey);
            dip_boxes[idx][2] = (float)(dcx + dex);
            dip_boxes[idx][3] = (float)(dcy + dey);
        }

        cx = inst.xform_t_size[0] + inst.xform_m[0] * inst.quad[0];
        cy = inst.xform_t_size[1] + inst.xform_m[1] * inst.quad[0];
        ax = fabsf(inst.xform_m[0] * inst.quad[2]) + fabsf(inst.xform_m[2] * inst.quad[3]);
        ay = fabsf(inst.xform_m[1] * inst.quad[2]) + fabsf(inst.xform_m[3] * inst.quad[3]);
        if (!isfinite(fabsf(cx) + fabsf(cy) + ax + ay)) box[0] = -INFINITY;   /* it is refused; NaN alone would not be seen here */
        if (cx - ax < box[0]) box[0] = cx - ax;
        if (cy - ay < box[1]) box[1] = cy - ay;
        if (cx + ax > box[2]) box[2] = cx + ax;
        if (cy + ay > box[3]) box[3] = cy + ay;
        *dst++ = inst;

        s += len;
        prev[0] = dir[0];
        prev[1] = dir[1];
        dir[0] = next[0];
        dir[1] = next[1];
        len_prev = len;
        len = len_next;
        before0 = at0;
        at0 = at1;
        at1 = after1;
    }
    return dst;
}

/* Fill each piece's paint0[0..3] with up to R2D_STK_MAX_NEIGHBORS overlapping neighbor indices (3x8-bit per float, 255 = end). */
static void r2d_stk_pack_neighbors(LnvR2dInstance_ *insts, const float (*dip_boxes)[4], const float (*seg_rows)[4], uint32_t count)
{
    uint32_t i, j, k;
    for (i = 0u; i < count; ++i) {
        uint32_t nb[R2D_STK_MAX_NEIGHBORS];
        uint32_t rank[R2D_STK_MAX_NEIGHBORS];
        uint32_t nb_count = 0u;
        uint32_t pn = (uint32_t)(seg_rows[(size_t)i * 3u + 2u][1] + 0.5f);
        uint32_t p0 = pn & 255u, p1 = (pn >> 8) & 255u;
        const float *bi = dip_boxes[i];
        for (j = 0u; j < count; ++j) {
            const float *bj;
            uint32_t d, rnk, pos;
            if (j == i) continue;
            bj = dip_boxes[j];
            if (bi[2] < bj[0] || bj[2] < bi[0] || bi[3] < bj[1] || bj[3] < bi[1]) continue;
            d = j > i ? j - i : i - j;
            if (count - d < d) d = count - d;
            rnk = (j == p0 || j == p1) ? 0u : d;
            if (nb_count < R2D_STK_MAX_NEIGHBORS) {
                pos = nb_count++;
            } else if (rnk < rank[R2D_STK_MAX_NEIGHBORS - 1u]) {
                pos = R2D_STK_MAX_NEIGHBORS - 1u;
            } else {
                continue;
            }
            while (pos > 0u && rnk < rank[pos - 1u]) {
                nb[pos] = nb[pos - 1u];
                rank[pos] = rank[pos - 1u];
                pos--;
            }
            nb[pos] = j;
            rank[pos] = rnk;
        }
        while (nb_count < R2D_STK_MAX_NEIGHBORS) nb[nb_count++] = 255u;
        /* Pack 2 indices per float (max 65535) across paint0[0..3] and paint1[0..3] (16 neighbors total). */
        for (k = 0u; k < 4u; ++k) {
            insts[i].paint0[k] = (float)(nb[k * 2u] + nb[k * 2u + 1u] * 256u);
            insts[i].paint1[k] = (float)(nb[8u + k * 2u] + nb[8u + k * 2u + 1u] * 256u);
        }
    }
}

/* ---- Polylines and paths ---------------------------------------------------------------------- */

static void r2d_stk_push_run(R2dStk_ *k, double half_w, uint64_t buffer, uint64_t offset, uint32_t count, double total,
                             const float (*extra)[4], uint32_t extra_rows, const float box[4])
{
    LnvR2dDrawItem_ item;
    memset(&item, 0, sizeof(item));
    if (!r2d_stk_style_extra(k, half_w, total, extra, extra_rows, &item, NULL)) return;
    item.draw_kind = LNV_R2D_DRAW_RUN;
    item.fx.inst_buf = buffer;
    item.fx.inst_off = offset;
    item.fx.inst_count = count;
    item.fx.vert_count = 4u;
    memcpy(item.inst.quad, box, sizeof(item.inst.quad));
    item.inst.xform_m[0] = 1.0f;   /* `quad` is the box already (r2d_replay_sees) */
    lnv_r2d_fx_push_(k->c, &item, r2d_stk_fn);
}

/* Memory for the instances of this frame. */
static bool r2d_stk_frame_mem(R2dStk_ *k, uint64_t pieces, LnvGpuTransient *out)
{
    LnvRender2D *r = k->c->r2d;
    LnvResult res = lnv_gpu_frame_alloc(r->device, pieces * sizeof(LnvR2dInstance_), 16u, out);
    if (res != LNV_OK) {
        lnv_r2d_canvas_fail_(k->c, res, "%s: no memory for %u straight pieces", r2d_stk_fn, (unsigned)pieces);
        return false;
    }
    r->pending_upload_bytes_for_pass += pieces * sizeof(LnvR2dInstance_);
    return true;
}

/* Return true if the stroke shape may have non-adjacent overlapping segments, acute corners/short segments
 * with dashes or trim, tiny dash gaps at bevel/round corners, or non-center alignment (KI-2220). Simple
 * obtuse non-overlapping strokes stay on the fast 1-row StyleTable path without extra GPU batch flushes. */
static bool r2d_stk_needs_table(const R2dStk_ *k, const R2dStkContour_ *list, uint32_t n, uint32_t pieces,
                                double half_w)
{
    const LnvCanvasStroke *cs = k->stroke;
    bool has_breaks = cs->dash_count > 0u || !k->whole;
    uint32_t i;
    if (pieces <= 1u) return false;
    if (n > 1u || cs->stroke.align != LNV_STROKE_CENTER) return true;
    if (cs->dash_count > 0u &&
        (cs->stroke.join == LNV_STROKE_JOIN_BEVEL || cs->stroke.join == LNV_STROKE_JOIN_ROUND)) {
        uint32_t di;
        for (di = 1u; di < cs->dash_count; di += 2u) {
            if ((double)cs->dashes[di] < 2.0 * half_w) return true;
        }
        if ((cs->dash_count & 1u) != 0u) {
            for (di = 0u; di < cs->dash_count; di += 2u) {
                if ((double)cs->dashes[di] < 2.0 * half_w) return true;
            }
        }
    }
    {
        const R2dStkContour_ *q = &list[0];
        double prev_d[2] = {0.0, 0.0};
        uint32_t m = q->pieces;
        if (q->closed) (void)r2d_stk_dir(q, m - 1u, prev_d);
        for (i = 0u; i < m; ++i) {
            double d[2], len = r2d_stk_dir(q, i, d);
            if (has_breaks && len < 4.0 * half_w) return true;
            if ((q->closed || i > 0u) && prev_d[0] * d[0] + prev_d[1] * d[1] < 0.0) return true;
            prev_d[0] = d[0];
            prev_d[1] = d[1];
        }
        if (m >= 4u || (m == 3u && !q->closed)) {
            double pad = 2.0 * half_w + 2.0;
            uint32_t a, b;
            for (a = 0u; a < m; ++a) {
                const double *a0 = q->pts[a], *a1 = q->pts[(a + 1u) % q->count];
                double ax0 = fmin(a0[0], a1[0]) - pad, ax1 = fmax(a0[0], a1[0]) + pad;
                double ay0 = fmin(a0[1], a1[1]) - pad, ay1 = fmax(a0[1], a1[1]) + pad;
                for (b = a + 2u; b < m; ++b) {
                    const double *b0, *b1;
                    double bx0, bx1, by0, by1;
                    if (q->closed && a == 0u && b + 1u == m) continue;
                    b0 = q->pts[b];
                    b1 = q->pts[(b + 1u) % q->count];
                    bx0 = fmin(b0[0], b1[0]);
                    bx1 = fmax(b0[0], b1[0]);
                    by0 = fmin(b0[1], b1[1]);
                    by1 = fmax(b0[1], b1[1]);
                    if (ax1 >= bx0 && bx1 >= ax0 && ay1 >= by0 && by1 >= ay0) return true;
                }
            }
        }
    }
    return false;
}

/* `key`: NULL if it is not worth keeping. */
static void r2d_stk_contours(R2dStk_ *k, const LnvR2dFlatPath_ *flat, const LnvR2dShapeKey_ *key)
{
    LnvCanvas *c = k->c;
    LnvRender2D *r = c->r2d;
    R2dStkContour_ *list;
    LnvR2dKeptShape_ *entry = NULL;
    double half_w = 0.5 * (double)k->stroke->stroke.width, total = 0.0, before = 0.0;
    uint64_t before_frame, bytes, pieces = 0u;
    uint32_t i, j, n = 0u;
    LnvGpuTransient mem;
    LnvR2dInstance_ *dst, *own = NULL;
    float box[4] = {FLT_MAX, FLT_MAX, -FLT_MAX, -FLT_MAX};   /* left, top, right, bottom */

    if (flat->contour_count == 0u) return;
    list = (R2dStkContour_ *)lnv_arena_alloc(&r->frame_arena, (size_t)flat->contour_count * sizeof(*list), LNV_R2D_ALIGNOF(R2dStkContour_));
    if (list == NULL) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", r2d_stk_fn);
        return;
    }
    for (i = 0u; i < flat->contour_count; ++i) {
        const LnvR2dFlatContour_ *f = &flat->contours[i];
        double (*p)[2] = flat->points + f->first;
        R2dStkContour_ *q = &list[n];
        double d[2];
        uint32_t m = 0u;
        for (j = 0u; j < f->count; ++j) {   /* in place: the array is ours */
            if (m > 0u && hypot(p[j][0] - p[m - 1u][0], p[j][1] - p[m - 1u][1]) <= 1e-6) continue;
            p[m][0] = p[j][0];
            p[m][1] = p[j][1];
            m++;
        }
        if (f->closed && m > 1u && hypot(p[m - 1u][0] - p[0][0], p[m - 1u][1] - p[0][1]) <= 1e-6) m--;
        if (m == 0u || (m == 1u && k->stroke->stroke.cap == LNV_STROKE_CAP_BUTT)) continue;
        q->pts = (const double (*)[2])p;
        q->count = m;
        q->closed = f->closed && m > 1u;
        q->pieces = q->closed || m == 1u ? m : m - 1u;
        q->length = 0.0;
        for (j = 0u; j < q->pieces; ++j) q->length += r2d_stk_dir(q, j, d);
        total += q->length;
        pieces += q->pieces;
        n++;
    }
    if (n == 0u) return;
    if (pieces > LNV_CANVAS_MAX_STROKE_SEGMENTS) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_LIMIT_EXCEEDED, "%s: the path has more than %u straight pieces", r2d_stk_fn,
                             (unsigned)LNV_CANVAS_MAX_STROKE_SEGMENTS);
        return;
    }
    bytes = pieces * sizeof(LnvR2dInstance_);

    if (key != NULL && pieces >= R2D_STK_KEEP_MIN_PIECES) {
        entry = lnv_r2d_kept_find_(r, key, &before_frame);
        if (entry != NULL && entry->state == LNV_R2D_SHAPE_SEEN && before_frame != 0u && before_frame != entry->frame && lnv_r2d_kept_fits_(r, (size_t)bytes)) {
            own = (LnvR2dInstance_ *)lnv_arena_alloc(&r->frame_arena, (size_t)bytes, 16u);   /* the second time: keep it */
        }
    }
    memset(&mem, 0, sizeof(mem));
    if (own == NULL && !r2d_stk_frame_mem(k, pieces, &mem)) return;
    dst = own != NULL ? own : (LnvR2dInstance_ *)mem.data;
    {
        float (*extra_rows)[4] = NULL;
        float (*dip_boxes)[4] = NULL;
        uint32_t extra_count = 0u, base_idx = 0u;
        const float *pm = k->phys.m;
        double m00 = pm[0], m10 = pm[1], m01 = pm[3], m11 = pm[4], tx = pm[6], ty = pm[7];
        double det = m00 * m11 - m10 * m01;
        double scale2 = m00 * m00 + m10 * m10 + m01 * m01 + m11 * m11;
        uint32_t style_total = k->style.rows + k->style.stop_rows;
        if (own == NULL && pieces <= R2D_STK_TABLE_MAX_PIECES &&
            style_total + 2u + (uint32_t)pieces * 3u <= LNV_R2D_FX_TABLE_ROWS &&
            isfinite(det) && fabs(det) > 1e-12 * scale2 &&
            r2d_stk_needs_table(k, list, n, (uint32_t)pieces, half_w)) {
            uint32_t ec = 2u + (uint32_t)pieces * 3u;
            extra_rows = (float (*)[4])lnv_arena_alloc(&r->frame_arena, (size_t)ec * sizeof(*extra_rows), 16u);
            dip_boxes = (float (*)[4])lnv_arena_alloc(&r->frame_arena, (size_t)pieces * sizeof(*dip_boxes), 16u);
            if (extra_rows != NULL && dip_boxes != NULL) {
                double im00 = m11 / det, im10 = -m10 / det, im01 = -m01 / det, im11 = m00 / det;
                extra_rows[0][0] = (float)im00;
                extra_rows[0][1] = (float)im10;
                extra_rows[0][2] = (float)im01;
                extra_rows[0][3] = (float)im11;
                extra_rows[1][0] = (float)-(im00 * tx + im01 * ty);
                extra_rows[1][1] = (float)-(im10 * tx + im11 * ty);
                extra_rows[1][2] = 0.0f;
                extra_rows[1][3] = 0.0f;
                extra_count = ec;
            } else {
                extra_rows = NULL;
                dip_boxes = NULL;
            }
        }
        {
            LnvR2dInstance_ *start_dst = dst;
            for (i = 0u; i < n; ++i) {
                dst = r2d_stk_write(k, &list[i], half_w, before, total, base_idx,
                                    extra_count > 0u ? extra_rows + 2u : NULL, dip_boxes, dst, box);
                base_idx += list[i].pieces;
                before += list[i].length;
            }
            if (extra_count > 0u) {
                r2d_stk_pack_neighbors(start_dst, dip_boxes, extra_rows + 2u, (uint32_t)pieces);
            }
        }
        if (own != NULL) {
            LnvGpuBufferDesc bd;
            memset(&bd, 0, sizeof(bd));
            bd.size = (uint32_t)sizeof(bd);
            bd.byte_size = bytes;
            bd.usage = LNV_GPU_BUFFER_VERTEX | LNV_GPU_BUFFER_COPY_DST;
            bd.memory = LNV_GPU_MEMORY_GPU;
            bd.debug_name = "render2d.stroke";
            if (lnv_gpu_buffer_create(r->device, &bd, own, &entry->buffer) == LNV_OK) {
                r->kept->bytes += (size_t)bytes;
                entry->bytes = (size_t)bytes;
                entry->state = LNV_R2D_SHAPE_BUFFER;
                r->pending_upload_bytes_for_pass += bytes;
                mem.buffer = entry->buffer;
            } else {   /* it can be drawn without */
                entry->buffer.id = 0u;
                entry->state = LNV_R2D_SHAPE_NEVER;
                if (!r2d_stk_frame_mem(k, pieces, &mem)) return;
                memcpy(mem.data, own, (size_t)bytes);
            }
        }
        if (entry != NULL) {
            entry->count = (uint32_t)pieces;
            entry->total = total;
            memcpy(entry->box, box, sizeof(entry->box));
        }
        r2d_stk_push_run(k, half_w, mem.buffer.id, mem.offset, (uint32_t)pieces, total,
                         extra_rows, extra_count, box);
    }
}

/* Everything that the instances depend on. */
static LnvR2dShapeKey_ r2d_stk_key(const R2dStk_ *k, const LnvCanvasShape *shape)
{
    LnvR2dShapeKey_ h = {0x243F6A8885A308D3ULL, 0x13198A2E03707344ULL};
    const LnvStroke *s = &k->stroke->stroke;
    uint32_t v[4];
    float f[2];
    double fit = (k->stroke->flags & LNV_CANVAS_STROKE_FIT_DASHES) != 0u ? k->period : 0.0;
    v[0] = shape->kind;
    v[1] = s->cap | s->join << 4 | (shape->closed ? 0x100u : 0u);
    v[2] = shape->kind == LNV_CANVAS_SHAPE_PATH ? shape->path->verb_count : 0u;
    v[3] = shape->kind == LNV_CANVAS_SHAPE_PATH ? shape->path->point_count : shape->point_count;
    f[0] = s->width;
    f[1] = s->miter_limit;
    lnv_r2d_key_add_(&h, v, sizeof(v));
    lnv_r2d_key_add_(&h, f, sizeof(f));
    lnv_r2d_key_add_(&h, &fit, sizeof(fit));
    lnv_r2d_key_add_(&h, k->phys.m, sizeof(k->phys.m));
    if (shape->kind == LNV_CANVAS_SHAPE_PATH) {
        lnv_r2d_key_add_(&h, shape->path->verbs, (size_t)v[2] * sizeof(shape->path->verbs[0]));
        lnv_r2d_key_add_(&h, shape->path->points, (size_t)v[3] * sizeof(LnvVec2));
    } else {
        lnv_r2d_key_add_(&h, shape->points, (size_t)v[3] * sizeof(LnvVec2));
    }
    return h;
}

/* Draw geometry that is kept already. */
static bool r2d_stk_kept(R2dStk_ *k, const LnvR2dShapeKey_ *key)
{
    LnvR2dKeptShape_ *e = lnv_r2d_kept_get_(k->c->r2d, key);
    if (e == NULL || e->state != LNV_R2D_SHAPE_BUFFER) return false;
    e->frame = lnv_gpu_current_frame(k->c->r2d->device);
    r2d_stk_push_run(k, 0.5 * (double)k->stroke->stroke.width, e->buffer.id, 0u, e->count, e->total, NULL, 0u, e->box);
    return true;
}

static void r2d_stk_points(R2dStk_ *k, const LnvCanvasShape *shape)
{
    LnvArena *arena = &k->c->r2d->frame_arena;
    LnvR2dShapeKey_ key = r2d_stk_key(k, shape);
    LnvR2dFlatPath_ flat;
    LnvR2dFlatContour_ one;
    LnvResult res = LNV_OK;
    uint32_t i;

    if (r2d_stk_kept(k, &key)) return;
    if (shape->kind == LNV_CANVAS_SHAPE_PATH) {
        res = lnv_r2d_path_flatten_(arena, shape->path, &k->phys, R2D_STK_TOL_PX, &flat);
    } else {
        memset(&flat, 0, sizeof(flat));
        flat.points = (double (*)[2])lnv_arena_alloc(arena, (size_t)shape->point_count * sizeof(*flat.points), LNV_R2D_ALIGNOF(double));
        if (flat.points == NULL) res = LNV_ERR_OUT_OF_MEMORY;
        for (i = 0u; res == LNV_OK && i < shape->point_count; ++i) {
            flat.points[i][0] = shape->points[i].x;
            flat.points[i][1] = shape->points[i].y;
        }
        one.first = 0u;
        one.count = shape->point_count;
        one.closed = shape->closed;
        flat.contours = &one;
        flat.point_count = shape->point_count;
        flat.contour_count = 1u;
    }
    if (res != LNV_OK) {
        lnv_r2d_canvas_fail_(k->c, res, "%s: the path is too large, or there is no memory for it", r2d_stk_fn);
        return;
    }
    r2d_stk_contours(k, &flat, &key);
}

static bool r2d_stk_is_circle(LnvRect b)
{
    return fabs((double)b.w - (double)b.h) <= 1e-5 * (double)(b.w > b.h ? b.w : b.h);
}

static void r2d_stk_ellipse(R2dStk_ *k, LnvRect b)
{
    LnvArena *arena = &k->c->r2d->frame_arena;
    const float *m = k->phys.m;
    double cx = (double)b.x + 0.5 * b.w, cy = (double)b.y + 0.5 * b.h, rx = 0.5 * (double)b.w, ry = 0.5 * (double)b.h;
    double off = (double)r2d_stk_out(k->stroke->stroke.width, k->stroke->stroke.align, false) - 0.5 * (double)k->stroke->stroke.width;
    double big = rx > ry ? rx : ry, scale = hypot(hypot(m[0], m[1]), hypot(m[3], m[4])), n;
    LnvR2dFlatPath_ flat;
    LnvR2dFlatContour_ one;
    uint32_t i;

    if (b.w <= 0.0f || b.h <= 0.0f) return;
    if (r2d_stk_is_circle(b)) {
        r2d_stk_arc(k, lnv_vec2((float)cx, (float)cy), rx + off > 1e-3 * rx ? rx + off : 1e-3 * rx, 0.0, (double)LNV_R2D_TWO_PI);
        return;
    }
    n = ceil((double)LNV_R2D_TWO_PI * sqrt((big + fabs(off)) * scale / (8.0 * R2D_STK_TOL_PX)));
    if (!(n > 16.0)) n = 16.0;
    if (n > 2048.0) n = 2048.0;
    memset(&flat, 0, sizeof(flat));
    flat.point_count = (uint32_t)n;
    flat.points = (double (*)[2])lnv_arena_alloc(arena, (size_t)flat.point_count * sizeof(*flat.points), LNV_R2D_ALIGNOF(double));
    if (flat.points == NULL) {
        lnv_r2d_canvas_fail_(k->c, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", r2d_stk_fn);
        return;
    }
    for (i = 0u; i < flat.point_count; ++i) {
        double a = (double)LNV_R2D_TWO_PI * i / n, x = cos(a), y = sin(a), len = hypot(ry * x, rx * y);
        flat.points[i][0] = cx + rx * x + off * ry * x / len;
        flat.points[i][1] = cy + ry * y + off * rx * y / len;
    }
    one.first = 0u;
    one.count = flat.point_count;
    one.closed = true;
    flat.contours = &one;
    flat.contour_count = 1u;
    r2d_stk_contours(k, &flat, NULL);
}

/* ---- The function ----------------------------------------------------------------------------- */

/* What the functions with LnvPaint can draw, they draw, if they draw the same: a line that draws itself must not jump at its end.
 * Polylines and paths have other pixels at their edges there, and flat ellipses have another shape (KI-2221). */
static bool r2d_stk_is_plain(const LnvCanvasShape *shape)
{
    return shape->kind <= LNV_CANVAS_SHAPE_LINE && (shape->kind != LNV_CANVAS_SHAPE_ELLIPSE || r2d_stk_is_circle(shape->rect));
}

static void r2d_stk_plain(LnvCanvas *c, const LnvCanvasShape *shape, const LnvStroke *s, const LnvPaint *paint)
{
    switch (shape->kind) {
    case LNV_CANVAS_SHAPE_RECT:
        lnv_canvas_stroke_rect(c, shape->rect, s, paint);
        break;
    case LNV_CANVAS_SHAPE_ROUNDED_RECT:
        lnv_canvas_stroke_rounded_rect(c, shape->rect, shape->radii, s, paint);
        break;
    case LNV_CANVAS_SHAPE_ELLIPSE:
        lnv_canvas_stroke_ellipse(c, shape->rect, s, paint);
        break;
    case LNV_CANVAS_SHAPE_ARC:
        lnv_canvas_stroke_arc(c, shape->p0, shape->radius, shape->start_angle, shape->sweep_angle, s, paint);
        break;
    default:
        lnv_canvas_stroke_line(c, shape->p0, shape->p1, s, paint);
        break;
    }
}

static bool r2d_stk_check(LnvCanvas *c, const LnvCanvasShape *shape, const LnvCanvasStroke *s)
{
    LnvStroke line;
    uint32_t i;
    if (s == NULL || !LNV_DESC_HAS(s, LnvCanvasStroke, trim_offset)) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "%s: stroke is NULL or its size is too small", r2d_stk_fn);
        return false;
    }
    line = s->stroke;
    if (line.width == 0.0f) line.width = 1.0f;   /* allowed here: nothing is drawn */
    if (!lnv_r2d_check_stroke_(c, &line, r2d_stk_fn)) return false;
    if ((s->flags & ~LNV_CANVAS_STROKE_FIT_DASHES) != 0u || !isfinite(s->dash_offset) || !isfinite(s->trim_start) ||
        !isfinite(s->trim_end) || !isfinite(s->trim_offset) || (s->dash_count > 0u && s->dashes == NULL)) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "%s: unknown flags, no dashes, or a number that is not finite", r2d_stk_fn);
        return false;
    }
    if (s->dash_count > LNV_CANVAS_MAX_DASHES) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_LIMIT_EXCEEDED, "%s: more than %u dashes", r2d_stk_fn, (unsigned)LNV_CANVAS_MAX_DASHES);
        return false;
    }
    for (i = 0u; i < s->dash_count; ++i) {
        if (!isfinite(s->dashes[i]) || s->dashes[i] < 0.0f) {
            lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "%s: dash %u is negative or not finite", r2d_stk_fn, (unsigned)i);
            return false;
        }
    }
    if (line.align != LNV_STROKE_CENTER && shape->kind > LNV_CANVAS_SHAPE_ELLIPSE) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_UNSUPPORTED,
                             "%s: only rectangles and ellipses have INSIDE and OUTSIDE; for this shape fill the result of "
                             "lnv_path_stroke_to_outline (lunivect/core/path_ops.h)", r2d_stk_fn);
        return false;
    }
    return true;
}

/* A line INSIDE of an ellipse that is wider than the ellipse is round at its ends, or wider than all of it: its middle would turn over
 * there, and the line would come out on the other side. */
static bool r2d_stk_comes_out(const LnvCanvasShape *shape, const LnvStroke *s)
{
    double a = 0.5 * (double)shape->rect.w, b = 0.5 * (double)shape->rect.h;
    return shape->kind == LNV_CANVAS_SHAPE_ELLIPSE && s->align == LNV_STROKE_INSIDE && a > 0.0 && b > 0.0 &&
           0.5 * (double)s->width * (a > b ? a : b) > (a < b ? a * a : b * b);
}

/* A line INSIDE of an ellipse that covers all of it. Drawn along the edge, its two sides would lie on each other. */
static bool r2d_stk_covers(const LnvCanvasShape *shape, const LnvStroke *s)
{
    const float half = 0.5f * lnv_minf(shape->rect.w, shape->rect.h);
    return shape->kind == LNV_CANVAS_SHAPE_ELLIPSE && s->align == LNV_STROKE_INSIDE && half > 0.0f && s->width >= half;
}

static void r2d_stk_shape(LnvCanvas *c, const LnvCanvasShape *shape, const LnvCanvasStroke *stroke, const LnvCanvasPaint *paint)
{
    R2dStk_ k;
    const LnvPaint *plain;
    LnvGpuShaderDesc sd;
    double from, to, turns;
    bool draw, covers;
    uint32_t i;

    memset(&k, 0, sizeof(k));
    draw = lnv_r2d_fx_paint_(c, paint, r2d_stk_fn, &k.style);
    if (!draw || stroke->stroke.width == 0.0f) return;
    k.c = c;
    k.stroke = stroke;

    from = stroke->trim_start > 0.0f ? (double)stroke->trim_start : 0.0;
    to = stroke->trim_end < 1.0f ? (double)stroke->trim_end : 1.0;
    if (!(to > from)) return;
    k.whole = from == 0.0 && to == 1.0;
    turns = (double)stroke->trim_offset - floor((double)stroke->trim_offset);
    k.from = from + turns;
    k.to = to + turns;
    if (k.from >= 1.0) {
        k.from -= 1.0;
        k.to -= 1.0;
    }

    r2d_stk_pattern(&k);
    /* Only dashes without a length, and nothing at their ends: the shader takes no dashes at all for a solid line. */
    if (k.period > 0.0 && k.style.row[LNV_R2D_FX_PAINT_ROWS][2] <= 0.0f) return;
    plain = lnv_r2d_fx_plain_paint_(paint);
    if (k.period <= 0.0 && k.whole && plain != NULL && r2d_stk_is_plain(shape)) {
        r2d_stk_plain(c, shape, &stroke->stroke, plain);
        return;
    }
    covers = k.period <= 0.0 && k.whole && r2d_stk_covers(shape, &stroke->stroke);
    if (covers || r2d_stk_comes_out(shape, &stroke->stroke)) {   /* in a clip to the ellipse: a circle that is squeezed */
        const LnvMat3 now = c->transform;
        const LnvRect b = shape->rect;
        const bool snapping = c->snapping;
        LnvCanvasStroke wide = *stroke;
        bool exact;
        wide.stroke.align = LNV_STROKE_CENTER;
        wide.stroke.width = 2.0f * lnv_minf(wide.stroke.width, lnv_maxf(b.w, b.h));
        c->transform = lnv_mat3_mul(now, lnv_mat3_mul(lnv_mat3_translate(b.x + 0.5f * b.w, b.y + 0.5f * b.h),
                                                      lnv_mat3_scale(0.5f * b.w, 0.5f * b.h)));
        c->snapping = false;   /* a clip that is put on whole pixels has round corners, but no elliptic ones */
        exact = lnv_r2d_canvas_push_clip_or_box_(c, lnv_rect(-1.0f, -1.0f, 2.0f, 2.0f), lnv_corner_radii(1.0f));
        c->snapping = snapping;
        c->transform = now;
        if (!lnv_r2d_canvas_usable_(c)) {   /* there is no place for the clip */
            lnv_canvas_pop(c);
            return;
        }
        if (exact && covers) {
            const LnvCanvasShape bar = lnv_canvas_shape_line(lnv_vec2(b.x - b.w, b.y + 0.5f * b.h), lnv_vec2(b.x + 2.0f * b.w, b.y + 0.5f * b.h));
            wide.stroke.width = 2.0f * b.h;
            wide.stroke.cap = LNV_STROKE_CAP_BUTT;
            r2d_stk_shape(c, &bar, &wide, paint);
        } else if (exact) {   /* twice as wide along the edge */
            r2d_stk_shape(c, shape, &wide, paint);
        }
        lnv_canvas_pop(c);
        if (exact) return;   /* else no layer is left, and the clip is a box: a line that comes out at the ends is nearer to it */
    }

    k.phys = lnv_r2d_canvas_phys_transform_(c);
    for (i = 0u; i < 9u; ++i) {
        if (!isfinite(k.phys.m[i])) return;
    }
    k.snap = c->snapping && lnv_r2d_canvas_is_axis_aligned_positive_(&c->transform);
    if (lnv_r2d_fx_(c, r2d_stk_fn) == NULL) return;
    k.shader = lnv_r2d_fx_shader_(c, LNV_R2D_FX_STROKE, lnv_shader_render2d_stroke_ps_stroke(c->r2d->caps.shader_format, &sd), &sd,
                                  "render2d.stroke", r2d_stk_fn);
    if (k.shader == NULL) return;

    switch (shape->kind) {
    case LNV_CANVAS_SHAPE_RECT:
        r2d_stk_rect(&k, shape->rect, lnv_corner_radii(0.0f));
        break;
    case LNV_CANVAS_SHAPE_ROUNDED_RECT:
        r2d_stk_rect(&k, shape->rect, shape->radii);
        break;
    case LNV_CANVAS_SHAPE_ELLIPSE:
        r2d_stk_ellipse(&k, shape->rect);
        break;
    case LNV_CANVAS_SHAPE_ARC: {
        double sweep = shape->sweep_angle, all = (double)LNV_R2D_TWO_PI;
        r2d_stk_arc(&k, shape->p0, shape->radius, shape->start_angle, sweep > all ? all : sweep < -all ? -all : sweep);
        break;
    }
    case LNV_CANVAS_SHAPE_LINE:
        r2d_stk_line(&k, shape->p0, shape->p1);
        break;
    case LNV_CANVAS_SHAPE_POLYLINE:
        if (shape->point_count < 2u) break;
        if (shape->point_count == 2u && !shape->closed) {
            r2d_stk_line(&k, shape->points[0], shape->points[1]);
            break;
        }
        r2d_stk_points(&k, shape);
        break;
    default:
        r2d_stk_points(&k, shape);
        break;
    }
}

void lnv_canvas_stroke_shape(LnvCanvas *c, const LnvCanvasShape *shape, const LnvCanvasStroke *stroke, const LnvCanvasPaint *paint)
{
    if (!lnv_r2d_canvas_usable_(c)) return;
    if (!lnv_r2d_check_shape_(c, shape, r2d_stk_fn) || !r2d_stk_check(c, shape, stroke)) return;
    r2d_stk_shape(c, shape, stroke, paint);
}
