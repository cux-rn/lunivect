/*
 * Lunivect Render2D - 2D vector path flattening, hole bridging, ear-clipping triangulation,
 * 1-physical-pixel AA fringe generation, and stroke expansion (T2-R2D-02, RFC-0007 §7).
 * SPDX-License-Identifier: MIT
 */
#include "render2d_internal.h"

#include "lunivect/core/overflow.h"

#include <float.h>

/* Flattening and safety limits (RFC-0007 §7 & §10; bounded against adversarial fuzz inputs). */
#define R2D_FLAT_TOL_PX 0.25
#define R2D_MAX_CURVE_SEGS 256u
#define R2D_MAX_FLAT_POINTS 262144u
#define R2D_MAX_SUBPATHS 4096u
#define R2D_MAX_CONTOUR_VERTS 65536u
#define R2D_MAX_OUTPUT_TRIS 524288u
#define R2D_COORD_LIMIT 1e7

/* ---- Internal geometry types ----------------------------------------------------------------- */

typedef struct R2dPt_ {
    double px, py;       /* physical pixel coordinates (geometric) */
    double dx, dy;       /* DIP coordinates (for gradient paint evaluation) */
    double in_px, in_py; /* 0.5-px inset physical coordinates (for centered AA fill interior) */
} R2dPt_;

typedef struct R2dSubpath_ {
    uint32_t first;
    uint32_t count;
    bool closed;
} R2dSubpath_;

typedef struct R2dPtBuf_ {
    LnvArena *arena;
    R2dPt_ *data;
    uint32_t count;
    uint32_t cap;
    double tol_px;       /* of curves */
} R2dPtBuf_;

typedef struct R2dSubBuf_ {
    LnvArena *arena;
    R2dSubpath_ *data;
    uint32_t count;
    uint32_t cap;
} R2dSubBuf_;

typedef struct R2dTriBuf_ {
    LnvArena *arena;
    LnvR2dTessVert_ *verts;
    uint32_t tri_count;
    uint32_t tri_cap;
    float min_px, min_py, max_px, max_py;
    bool has_bounds;
    bool overflowed;
} R2dTriBuf_;

typedef struct R2dContour_ {
    R2dPt_ *pts;
    uint32_t count;
    double signed_area;
    double abs_area;
    double min_x, min_y, max_x, max_y;
    int32_t parent;
    bool is_outer;
    bool is_hole;
    bool active;
} R2dContour_;

typedef struct R2dEarNode_ {
    R2dPt_ pt;
    struct R2dEarNode_ *prev;
    struct R2dEarNode_ *next;
    int32_t z;
    struct R2dEarNode_ *prev_z;
    struct R2dEarNode_ *next_z;
} R2dEarNode_;

/* ---- Arena growable buffer helpers ----------------------------------------------------------- */

static bool r2d_ptbuf_push(R2dPtBuf_ *b, R2dPt_ pt)
{
    if (b->count >= R2D_MAX_FLAT_POINTS) return false;
    if (b->count == b->cap) {
        uint32_t nc = b->cap == 0u ? 64u : b->cap * 2u;
        size_t bytes = 0u;
        R2dPt_ *nd;
        if (nc > R2D_MAX_FLAT_POINTS) nc = R2D_MAX_FLAT_POINTS;
        if (nc <= b->cap || lnv_mul_overflow_size((size_t)nc, sizeof(R2dPt_), &bytes)) return false;
        nd = (R2dPt_ *)lnv_arena_alloc(b->arena, bytes, LNV_R2D_ALIGNOF(R2dPt_));
        if (nd == NULL) return false;
        if (b->count > 0u) memcpy(nd, b->data, (size_t)b->count * sizeof(R2dPt_));
        b->data = nd;
        b->cap = nc;
    }
    b->data[b->count++] = pt;
    return true;
}

static bool r2d_subbuf_push(R2dSubBuf_ *b, R2dSubpath_ sp)
{
    if (b->count >= R2D_MAX_SUBPATHS) return false;
    if (b->count == b->cap) {
        uint32_t nc = b->cap == 0u ? 16u : b->cap * 2u;
        size_t bytes = 0u;
        R2dSubpath_ *nd;
        if (nc > R2D_MAX_SUBPATHS) nc = R2D_MAX_SUBPATHS;
        if (nc <= b->cap || lnv_mul_overflow_size((size_t)nc, sizeof(R2dSubpath_), &bytes)) return false;
        nd = (R2dSubpath_ *)lnv_arena_alloc(b->arena, bytes, LNV_R2D_ALIGNOF(R2dSubpath_));
        if (nd == NULL) return false;
        if (b->count > 0u) memcpy(nd, b->data, (size_t)b->count * sizeof(R2dSubpath_));
        b->data = nd;
        b->cap = nc;
    }
    b->data[b->count++] = sp;
    return true;
}

static void r2d_tribuf_update_bounds(R2dTriBuf_ *tb, float px, float py)
{
    if (!tb->has_bounds) {
        tb->min_px = tb->max_px = px;
        tb->min_py = tb->max_py = py;
        tb->has_bounds = true;
    } else {
        if (px < tb->min_px) tb->min_px = px;
        if (px > tb->max_px) tb->max_px = px;
        if (py < tb->min_py) tb->min_py = py;
        if (py > tb->max_py) tb->max_py = py;
    }
}

static bool r2d_tribuf_emit(R2dTriBuf_ *tb, LnvR2dTessVert_ a, LnvR2dTessVert_ b, LnvR2dTessVert_ c)
{
    if (!isfinite(a.px) || !isfinite(a.py) || !isfinite(a.dx) || !isfinite(a.dy) ||
        !isfinite(b.px) || !isfinite(b.py) || !isfinite(b.dx) || !isfinite(b.dy) ||
        !isfinite(c.px) || !isfinite(c.py) || !isfinite(c.dx) || !isfinite(c.dy)) {
        return true; /* silently skip degenerate non-finite triangle */
    }
    if (tb->tri_count >= R2D_MAX_OUTPUT_TRIS) {
        tb->overflowed = true;
        return false;
    }
    if (tb->tri_count == tb->tri_cap) {
        uint32_t nc = tb->tri_cap == 0u ? 128u : tb->tri_cap * 2u;
        size_t vcount = 0u, bytes = 0u;
        LnvR2dTessVert_ *nv;
        if (nc > R2D_MAX_OUTPUT_TRIS) nc = R2D_MAX_OUTPUT_TRIS;
        if (nc <= tb->tri_cap || lnv_mul_overflow_size((size_t)nc, 3u, &vcount) ||
            lnv_mul_overflow_size(vcount, sizeof(LnvR2dTessVert_), &bytes)) {
            tb->overflowed = true;
            return false;
        }
        nv = (LnvR2dTessVert_ *)lnv_arena_alloc(tb->arena, bytes, LNV_R2D_ALIGNOF(LnvR2dTessVert_));
        if (nv == NULL) return false;
        if (tb->tri_count > 0u) {
            memcpy(nv, tb->verts, (size_t)tb->tri_count * 3u * sizeof(LnvR2dTessVert_));
        }
        tb->verts = nv;
        tb->tri_cap = nc;
    }
    {
        size_t base = (size_t)tb->tri_count * 3u;
        tb->verts[base + 0u] = a;
        tb->verts[base + 1u] = b;
        tb->verts[base + 2u] = c;
        tb->tri_count++;
        r2d_tribuf_update_bounds(tb, a.px, a.py);
        r2d_tribuf_update_bounds(tb, b.px, b.py);
        r2d_tribuf_update_bounds(tb, c.px, c.py);
    }
    return true;
}

static LnvR2dTessVert_ r2d_make_vert(double px, double py, double dx, double dy, float cov)
{
    LnvR2dTessVert_ v;
    v.px = (float)px;
    v.py = (float)py;
    v.dx = (float)dx;
    v.dy = (float)dy;
    v.cov = cov;
    return v;
}

/* ---- Geometric predicates (double precision, y-down screen coordinates) ---------------------- */

static double r2d_cross2(double ax, double ay, double bx, double by, double cx, double cy)
{
    return (bx - ax) * (cy - ay) - (by - ay) * (cx - ax);
}

static bool r2d_pts_equal(R2dPt_ a, R2dPt_ b, double eps2)
{
    double dx = a.px - b.px;
    double dy = a.py - b.py;
    return dx * dx + dy * dy <= eps2;
}

static bool r2d_xform_pt(const LnvMat3 *mp, LnvVec2 dip, R2dPt_ *out)
{
    double dx = (double)dip.x;
    double dy = (double)dip.y;
    double px = (double)mp->m[0] * dx + (double)mp->m[3] * dy + (double)mp->m[6];
    double py = (double)mp->m[1] * dx + (double)mp->m[4] * dy + (double)mp->m[7];
    if (!isfinite(dx) || !isfinite(dy) || !isfinite(px) || !isfinite(py)) return false;
    if (fabs(px) > R2D_COORD_LIMIT || fabs(py) > R2D_COORD_LIMIT ||
        fabs(dx) > R2D_COORD_LIMIT || fabs(dy) > R2D_COORD_LIMIT) {
        return false;
    }
    out->px = px;
    out->py = py;
    out->dx = dx;
    out->dy = dy;
    out->in_px = px;
    out->in_py = py;
    return true;
}

/* ---- Stage 1: Scale-adaptive Bezier flattening (Wang's formula, 0.25 px tolerance) ----------- */

static bool r2d_push_subpath_pt(R2dPtBuf_ *pb, uint32_t sp_first, R2dPt_ pt)
{
    if (pb->count > sp_first && r2d_pts_equal(pb->data[pb->count - 1u], pt, 1e-8)) {
        return true;
    }
    return r2d_ptbuf_push(pb, pt);
}

static bool r2d_flatten_quad(R2dPtBuf_ *pb, uint32_t sp_first, R2dPt_ p0, R2dPt_ p1, R2dPt_ p2)
{
    double ddx = p0.px - 2.0 * p1.px + p2.px;
    double ddy = p0.py - 2.0 * p1.py + p2.py;
    double d = hypot(ddx, ddy);
    double n_f = ceil(sqrt(d / (8.0 * pb->tol_px)));
    uint32_t n = 1u, k;
    if (isfinite(n_f) && n_f > 1.0) {
        n = n_f >= (double)R2D_MAX_CURVE_SEGS ? R2D_MAX_CURVE_SEGS : (uint32_t)n_f;
    }
    for (k = 1u; k <= n; ++k) {
        double t = (double)k / (double)n;
        double u = 1.0 - t;
        double b0 = u * u;
        double b1 = 2.0 * u * t;
        double b2 = t * t;
        R2dPt_ q;
        q.px = b0 * p0.px + b1 * p1.px + b2 * p2.px;
        q.py = b0 * p0.py + b1 * p1.py + b2 * p2.py;
        q.dx = b0 * p0.dx + b1 * p1.dx + b2 * p2.dx;
        q.dy = b0 * p0.dy + b1 * p1.dy + b2 * p2.dy;
        q.in_px = q.px;
        q.in_py = q.py;
        if (!r2d_push_subpath_pt(pb, sp_first, q)) return false;
    }
    return true;
}

static bool r2d_flatten_cubic(R2dPtBuf_ *pb, uint32_t sp_first, R2dPt_ p0, R2dPt_ p1, R2dPt_ p2, R2dPt_ p3)
{
    double d1 = hypot(p0.px - 2.0 * p1.px + p2.px, p0.py - 2.0 * p1.py + p2.py);
    double d2 = hypot(p1.px - 2.0 * p2.px + p3.px, p1.py - 2.0 * p2.py + p3.py);
    double d = d1 > d2 ? d1 : d2;
    double n_f = ceil(sqrt((0.75 * d) / pb->tol_px));
    uint32_t n = 1u, k;
    if (isfinite(n_f) && n_f > 1.0) {
        n = n_f >= (double)R2D_MAX_CURVE_SEGS ? R2D_MAX_CURVE_SEGS : (uint32_t)n_f;
    }
    for (k = 1u; k <= n; ++k) {
        double t = (double)k / (double)n;
        double u = 1.0 - t;
        double b0 = u * u * u;
        double b1 = 3.0 * u * u * t;
        double b2 = 3.0 * u * t * t;
        double b3 = t * t * t;
        R2dPt_ q;
        q.px = b0 * p0.px + b1 * p1.px + b2 * p2.px + b3 * p3.px;
        q.py = b0 * p0.py + b1 * p1.py + b2 * p2.py + b3 * p3.py;
        q.dx = b0 * p0.dx + b1 * p1.dx + b2 * p2.dx + b3 * p3.dx;
        q.dy = b0 * p0.dy + b1 * p1.dy + b2 * p2.dy + b3 * p3.dy;
        q.in_px = q.px;
        q.in_py = q.py;
        if (!r2d_push_subpath_pt(pb, sp_first, q)) return false;
    }
    return true;
}

static LnvResult r2d_flatten_path(LnvArena *arena, const LnvPathData *path, const LnvMat3 *mp, double tol_px,
                                  R2dPtBuf_ *pb, R2dSubBuf_ *sb)
{
    uint32_t vi, pi = 0u;
    bool in_sub = false;
    uint32_t cur_first = 0u;
    R2dPt_ cur_pt;
    R2dPt_ start_pt;

    memset(pb, 0, sizeof(*pb));
    memset(sb, 0, sizeof(*sb));
    pb->arena = arena;
    pb->tol_px = tol_px;
    sb->arena = arena;
    memset(&cur_pt, 0, sizeof(cur_pt));
    memset(&start_pt, 0, sizeof(start_pt));

    for (vi = 0u; vi < path->verb_count; ++vi) {
        LnvPathVerb v = path->verbs[vi];
        if (v == LNV_PATH_MOVE_TO) {
            R2dPt_ p;
            if (in_sub && pb->count > cur_first) {
                R2dSubpath_ sp;
                sp.first = cur_first;
                sp.count = pb->count - cur_first;
                sp.closed = false;
                if (!r2d_subbuf_push(sb, sp)) return LNV_ERR_LIMIT_EXCEEDED;
            }
            if (!r2d_xform_pt(mp, path->points[pi++], &p)) return LNV_ERR_LIMIT_EXCEEDED;
            cur_first = pb->count;
            if (!r2d_ptbuf_push(pb, p)) return LNV_ERR_LIMIT_EXCEEDED;
            cur_pt = p;
            start_pt = p;
            in_sub = true;
        } else if (v == LNV_PATH_LINE_TO) {
            R2dPt_ p;
            if (!r2d_xform_pt(mp, path->points[pi++], &p)) return LNV_ERR_LIMIT_EXCEEDED;
            if (!in_sub) {
                R2dPt_ orig;
                if (!r2d_xform_pt(mp, lnv_vec2(0.0f, 0.0f), &orig)) return LNV_ERR_LIMIT_EXCEEDED;
                cur_first = pb->count;
                if (!r2d_ptbuf_push(pb, orig)) return LNV_ERR_LIMIT_EXCEEDED;
                cur_pt = orig;
                start_pt = orig;
                in_sub = true;
            }
            if (!r2d_push_subpath_pt(pb, cur_first, p)) return LNV_ERR_LIMIT_EXCEEDED;
            cur_pt = p;
        } else if (v == LNV_PATH_QUAD_TO) {
            R2dPt_ c1, p2;
            if (!r2d_xform_pt(mp, path->points[pi], &c1) ||
                !r2d_xform_pt(mp, path->points[pi + 1u], &p2)) {
                return LNV_ERR_LIMIT_EXCEEDED;
            }
            pi += 2u;
            if (!in_sub) {
                R2dPt_ orig;
                if (!r2d_xform_pt(mp, lnv_vec2(0.0f, 0.0f), &orig)) return LNV_ERR_LIMIT_EXCEEDED;
                cur_first = pb->count;
                if (!r2d_ptbuf_push(pb, orig)) return LNV_ERR_LIMIT_EXCEEDED;
                cur_pt = orig;
                start_pt = orig;
                in_sub = true;
            }
            if (!r2d_flatten_quad(pb, cur_first, cur_pt, c1, p2)) return LNV_ERR_LIMIT_EXCEEDED;
            cur_pt = p2;
        } else if (v == LNV_PATH_CUBIC_TO) {
            R2dPt_ c1, c2, p3;
            if (!r2d_xform_pt(mp, path->points[pi], &c1) ||
                !r2d_xform_pt(mp, path->points[pi + 1u], &c2) ||
                !r2d_xform_pt(mp, path->points[pi + 2u], &p3)) {
                return LNV_ERR_LIMIT_EXCEEDED;
            }
            pi += 3u;
            if (!in_sub) {
                R2dPt_ orig;
                if (!r2d_xform_pt(mp, lnv_vec2(0.0f, 0.0f), &orig)) return LNV_ERR_LIMIT_EXCEEDED;
                cur_first = pb->count;
                if (!r2d_ptbuf_push(pb, orig)) return LNV_ERR_LIMIT_EXCEEDED;
                cur_pt = orig;
                start_pt = orig;
                in_sub = true;
            }
            if (!r2d_flatten_cubic(pb, cur_first, cur_pt, c1, c2, p3)) return LNV_ERR_LIMIT_EXCEEDED;
            cur_pt = p3;
        } else if (v == LNV_PATH_CLOSE) {
            if (in_sub && pb->count > cur_first) {
                R2dSubpath_ sp;
                sp.first = cur_first;
                sp.count = pb->count - cur_first;
                sp.closed = true;
                if (!r2d_subbuf_push(sb, sp)) return LNV_ERR_LIMIT_EXCEEDED;
                cur_pt = start_pt;
                in_sub = false;
            }
        }
    }

    if (in_sub && pb->count > cur_first) {
        R2dSubpath_ sp;
        sp.first = cur_first;
        sp.count = pb->count - cur_first;
        sp.closed = false;
        if (!r2d_subbuf_push(sb, sp)) return LNV_ERR_LIMIT_EXCEEDED;
    }
    return LNV_OK;
}

LnvResult lnv_r2d_path_flatten_(LnvArena *arena, const LnvPathData *path, const LnvMat3 *phys_from_dip, double tol_px,
                                LnvR2dFlatPath_ *out)
{
    R2dPtBuf_ pb;
    R2dSubBuf_ sb;
    uint32_t i;
    LnvResult res = r2d_flatten_path(arena, path, phys_from_dip, tol_px, &pb, &sb);
    memset(out, 0, sizeof(*out));
    if (res != LNV_OK || sb.count == 0u) return res;
    out->points = (double (*)[2])lnv_arena_alloc(arena, (size_t)pb.count * sizeof(*out->points), LNV_R2D_ALIGNOF(double));
    out->contours = (LnvR2dFlatContour_ *)lnv_arena_alloc(arena, (size_t)sb.count * sizeof(LnvR2dFlatContour_),
                                                          LNV_R2D_ALIGNOF(LnvR2dFlatContour_));
    if (out->points == NULL || out->contours == NULL) return LNV_ERR_OUT_OF_MEMORY;
    for (i = 0u; i < pb.count; ++i) {
        out->points[i][0] = pb.data[i].dx;
        out->points[i][1] = pb.data[i].dy;
    }
    for (i = 0u; i < sb.count; ++i) {
        out->contours[i].first = sb.data[i].first;
        out->contours[i].count = sb.data[i].count;
        out->contours[i].closed = sb.data[i].closed;
    }
    out->point_count = pb.count;
    out->contour_count = sb.count;
    return LNV_OK;
}

/* ---- Stage 2: Contour analysis, winding & Eberly hole bridging ------------------------------- */

static double r2d_contour_signed_area(const R2dPt_ *pts, uint32_t n)
{
    double sum = 0.0;
    uint32_t i;
    for (i = 0u; i < n; ++i) {
        uint32_t j = (i + 1u == n) ? 0u : i + 1u;
        sum += pts[i].px * pts[j].py - pts[j].px * pts[i].py;
    }
    return 0.5 * sum;
}

static void r2d_reverse_pts(R2dPt_ *pts, uint32_t n)
{
    uint32_t i = 0u, j = n > 0u ? n - 1u : 0u;
    while (i < j) {
        R2dPt_ tmp = pts[i];
        pts[i] = pts[j];
        pts[j] = tmp;
        ++i;
        --j;
    }
}

/* Winding number of contour `c` around point `(px, py)` (positive in y-down for CW contours). */
static int32_t r2d_winding_number(const R2dContour_ *c, double px, double py)
{
    int32_t wn = 0;
    uint32_t i;
    if (px < c->min_x || px > c->max_x || py < c->min_y || py > c->max_y) return 0;
    for (i = 0u; i < c->count; ++i) {
        const R2dPt_ *a = &c->pts[i];
        const R2dPt_ *b = &c->pts[(i + 1u == c->count) ? 0u : i + 1u];
        if (a->py <= py) {
            if (b->py > py && r2d_cross2(a->px, a->py, b->px, b->py, px, py) > 0.0) {
                wn++;
            }
        } else {
            if (b->py <= py && r2d_cross2(a->px, a->py, b->px, b->py, px, py) < 0.0) {
                wn--;
            }
        }
    }
    return wn;
}

static bool r2d_point_in_tri(R2dPt_ a, R2dPt_ b, R2dPt_ c, R2dPt_ p)
{
    /* Triangle (a, b, c) has positive orientation in y-down (cross(a, b, c) >= 0). */
    return r2d_cross2(a.px, a.py, b.px, b.py, p.px, p.py) >= 0.0 &&
           r2d_cross2(b.px, b.py, c.px, c.py, p.px, p.py) >= 0.0 &&
           r2d_cross2(c.px, c.py, a.px, a.py, p.px, p.py) >= 0.0;
}

static R2dEarNode_ *r2d_ring_from_pts(LnvArena *arena, const R2dPt_ *pts, uint32_t n)
{
    R2dEarNode_ *nodes;
    size_t bytes = 0u;
    uint32_t i;
    if (n < 3u || lnv_mul_overflow_size((size_t)n, sizeof(R2dEarNode_), &bytes)) return NULL;
    nodes = (R2dEarNode_ *)lnv_arena_alloc(arena, bytes, LNV_R2D_ALIGNOF(R2dEarNode_));
    if (nodes == NULL) return NULL;
    for (i = 0u; i < n; ++i) {
        nodes[i].pt = pts[i];
        nodes[i].prev = &nodes[(i == 0u) ? (n - 1u) : (i - 1u)];
        nodes[i].next = &nodes[(i + 1u == n) ? 0u : (i + 1u)];
        nodes[i].z = 0;
        nodes[i].prev_z = NULL;
        nodes[i].next_z = NULL;
    }
    return &nodes[0];
}

/* Find the rightmost vertex of a hole ring (highest px, tie-break lowest py). */
static R2dEarNode_ *r2d_find_rightmost(R2dEarNode_ *head)
{
    R2dEarNode_ *best = head;
    R2dEarNode_ *cur = head->next;
    while (cur != head) {
        if (cur->pt.px > best->pt.px || (cur->pt.px == best->pt.px && cur->pt.py < best->pt.py)) {
            best = cur;
        }
        cur = cur->next;
    }
    return best;
}

/* Check if point `p` lies strictly inside the local interior cone at vertex `v` of a positive-area ring. */
static bool r2d_locally_inside(const R2dEarNode_ *v, R2dPt_ p)
{
    double c = r2d_cross2(v->prev->pt.px, v->prev->pt.py, v->pt.px, v->pt.py, v->next->pt.px, v->next->pt.py);
    if (c >= 0.0) {
        /* Convex vertex in y-down positive-area ring: interior is right of (prev->v) and right of (v->next). */
        return r2d_cross2(v->prev->pt.px, v->prev->pt.py, v->pt.px, v->pt.py, p.px, p.py) >= 0.0 &&
               r2d_cross2(v->pt.px, v->pt.py, v->next->pt.px, v->next->pt.py, p.px, p.py) >= 0.0;
    }
    /* Reflex vertex: exterior is left of both edges, so interior is the complement. */
    return r2d_cross2(v->prev->pt.px, v->prev->pt.py, v->pt.px, v->pt.py, p.px, p.py) >= 0.0 ||
           r2d_cross2(v->pt.px, v->pt.py, v->next->pt.px, v->next->pt.py, p.px, p.py) >= 0.0;
}

/* Find mutually visible vertex on `outer` from rightmost hole vertex `hole_m` (Eberly +X ray). */
static R2dEarNode_ *r2d_find_hole_bridge(R2dEarNode_ *outer, R2dEarNode_ *hole_m)
{
    double mx = hole_m->pt.px;
    double my = hole_m->pt.py;
    double best_ix = DBL_MAX;
    R2dEarNode_ *best_node = NULL;
    R2dEarNode_ *cur = outer;

    /* 1. Cast horizontal ray +X from hole_m to find closest intersecting downward/crossing edge. */
    do {
        R2dEarNode_ *nxt = cur->next;
        double y0 = cur->pt.py;
        double y1 = nxt->pt.py;
        if ((y0 <= my && y1 >= my) || (y1 <= my && y0 >= my)) {
            if (y0 == y1) {
                double ex = cur->pt.px < nxt->pt.px ? cur->pt.px : nxt->pt.px;
                if (ex >= mx && ex < best_ix) {
                    best_ix = ex;
                    best_node = (cur->pt.px >= nxt->pt.px) ? cur : nxt;
                }
            } else {
                double ix = cur->pt.px + (my - y0) * (nxt->pt.px - cur->pt.px) / (y1 - y0);
                if (ix >= mx - 1e-9 && ix <= best_ix) {
                    R2dEarNode_ *cand = (cur->pt.px >= nxt->pt.px) ? cur : nxt;
                    if (ix < best_ix || (best_node != NULL && cand->pt.px < best_node->pt.px)) {
                        best_ix = ix;
                        best_node = cand;
                    }
                }
            }
        }
        cur = nxt;
    } while (cur != outer);

    if (best_node == NULL) return outer;

    /* If the ray hit a vertex directly, check if it's already visible; else test reflex vertices in (M, I, E). */
    if (best_node->pt.px == best_ix && best_node->pt.py == my) {
        return best_node;
    }

    {
        R2dPt_ m_pt = hole_m->pt;
        R2dPt_ i_pt = hole_m->pt;
        R2dPt_ e_pt = best_node->pt;
        R2dEarNode_ *visible = best_node;
        double best_tan = DBL_MAX;
        double best_dist2 = DBL_MAX;
        double tri_sign;

        i_pt.px = best_ix;
        tri_sign = r2d_cross2(m_pt.px, m_pt.py, i_pt.px, i_pt.py, e_pt.px, e_pt.py);
        if (fabs(tri_sign) > 1e-12) {
            R2dPt_ ta = m_pt;
            R2dPt_ tb = (tri_sign > 0.0) ? i_pt : e_pt;
            R2dPt_ tc = (tri_sign > 0.0) ? e_pt : i_pt;
            cur = outer;
            do {
                if (cur != best_node && cur->pt.px >= mx &&
                    !r2d_pts_equal(cur->pt, m_pt, 1e-12) &&
                    !r2d_pts_equal(cur->pt, e_pt, 1e-12) &&
                    r2d_point_in_tri(ta, tb, tc, cur->pt) &&
                    r2d_locally_inside(cur, m_pt)) {
                    double dx = cur->pt.px - mx;
                    double dy = fabs(cur->pt.py - my);
                    double tan_val = (dx > 1e-12) ? (dy / dx) : DBL_MAX;
                    double dist2 = dx * dx + dy * dy;
                    if (tan_val < best_tan - 1e-12 ||
                        (fabs(tan_val - best_tan) <= 1e-12 && dist2 < best_dist2)) {
                        best_tan = tan_val;
                        best_dist2 = dist2;
                        visible = cur;
                    }
                }
                cur = cur->next;
            } while (cur != outer);
        }
        return visible;
    }
}

/* Splice `hole_m` into `outer` at `bridge_v` by duplicating bridge_v and hole_m. */
static bool r2d_splice_hole(LnvArena *arena, R2dEarNode_ *bridge_v, R2dEarNode_ *hole_m)
{
    R2dEarNode_ *v_dup = (R2dEarNode_ *)lnv_arena_alloc(arena, sizeof(R2dEarNode_), LNV_R2D_ALIGNOF(R2dEarNode_));
    R2dEarNode_ *m_dup = (R2dEarNode_ *)lnv_arena_alloc(arena, sizeof(R2dEarNode_), LNV_R2D_ALIGNOF(R2dEarNode_));
    R2dEarNode_ *v_next;
    R2dEarNode_ *m_prev;
    if (v_dup == NULL || m_dup == NULL) return false;

    v_dup->pt = bridge_v->pt;
    v_dup->z = 0;
    v_dup->prev_z = NULL;
    v_dup->next_z = NULL;
    m_dup->pt = hole_m->pt;
    m_dup->z = 0;
    m_dup->prev_z = NULL;
    m_dup->next_z = NULL;

    v_next = bridge_v->next;
    m_prev = hole_m->prev;

    /* bridge_v -> hole_m -> ... -> m_prev -> m_dup -> v_dup -> v_next */
    bridge_v->next = hole_m;
    hole_m->prev = bridge_v;

    m_prev->next = m_dup;
    m_dup->prev = m_prev;

    m_dup->next = v_dup;
    v_dup->prev = m_dup;

    v_dup->next = v_next;
    v_next->prev = v_dup;
    return true;
}

/* ---- Stage 3: Ear-clipping triangulation with 64x64 bitmasked reflex-only spatial grid -------- */

#define R2D_GRID_DIM 64u
#define R2D_GRID_CELLS (R2D_GRID_DIM * R2D_GRID_DIM)

typedef struct R2dReflexGrid_ {
    R2dEarNode_ **cells;
    uint64_t row_mask[R2D_GRID_DIM];
    double min_x, min_y;
    double inv_dx, inv_dy;
    uint32_t reflex_count;
} R2dReflexGrid_;

static uint32_t r2d_ctz64(uint64_t x)
{
    static const uint8_t debruijn[64] = {
        0u,  1u, 48u,  2u, 57u, 49u, 28u,  3u,
       61u, 58u, 50u, 42u, 38u, 29u, 17u,  4u,
       62u, 55u, 59u, 36u, 53u, 51u, 43u, 22u,
       45u, 39u, 33u, 30u, 24u, 18u, 12u,  5u,
       63u, 47u, 56u, 27u, 60u, 41u, 37u, 16u,
       54u, 35u, 52u, 21u, 44u, 32u, 23u, 11u,
       46u, 26u, 40u, 15u, 34u, 20u, 31u, 10u,
       25u, 14u, 19u,  9u, 13u,  8u,  7u,  6u,
    };
    return (uint32_t)debruijn[((x & (0ULL - x)) * 0x03F79D71B4CB0A89ULL) >> 58];
}

static uint32_t r2d_grid_coord(double v, double vmin, double inv_span)
{
    double f = (v - vmin) * inv_span;
    if (f <= 0.0) return 0u;
    if (f >= 63.0) return 63u;
    return (uint32_t)f;
}

static bool r2d_node_is_reflex(const R2dEarNode_ *n)
{
    /* Conservative threshold: treat reflex and near-collinear vertices as potential blockers. */
    return r2d_cross2(n->prev->pt.px, n->prev->pt.py, n->pt.px, n->pt.py, n->next->pt.px, n->next->pt.py) <= 1e-9;
}

static void r2d_grid_insert(R2dReflexGrid_ *g, R2dEarNode_ *node)
{
    uint32_t cx = r2d_grid_coord(node->pt.px, g->min_x, g->inv_dx);
    uint32_t cy = r2d_grid_coord(node->pt.py, g->min_y, g->inv_dy);
    uint32_t cell = (cy << 6) | cx;
    R2dEarNode_ *head = g->cells[cell];
    node->z = (int32_t)cell;
    node->prev_z = NULL;
    node->next_z = head;
    if (head != NULL) head->prev_z = node;
    g->cells[cell] = node;
    g->row_mask[cy] |= (1ULL << cx);
    g->reflex_count++;
}

static void r2d_grid_remove(R2dReflexGrid_ *g, R2dEarNode_ *node)
{
    uint32_t cell, cy, cx;
    if (node->z < 0) return;
    cell = (uint32_t)node->z;
    cy = cell >> 6;
    cx = cell & 63u;
    if (node->prev_z != NULL) node->prev_z->next_z = node->next_z;
    else g->cells[cell] = node->next_z;
    if (node->next_z != NULL) node->next_z->prev_z = node->prev_z;
    if (g->cells[cell] == NULL) g->row_mask[cy] &= ~(1ULL << cx);
    node->z = -1;
    node->prev_z = NULL;
    node->next_z = NULL;
    if (g->reflex_count > 0u) g->reflex_count--;
}

static void r2d_grid_update_vertex(R2dReflexGrid_ *g, R2dEarNode_ *node)
{
    bool reflex = r2d_node_is_reflex(node);
    if (reflex && node->z < 0) {
        r2d_grid_insert(g, node);
    } else if (!reflex && node->z >= 0) {
        r2d_grid_remove(g, node);
    }
}

static void r2d_remove_node(R2dEarNode_ *p)
{
    p->next->prev = p->prev;
    p->prev->next = p->next;
}

static R2dEarNode_ *r2d_filter_ring(R2dEarNode_ *start, uint32_t *io_count)
{
    R2dEarNode_ *p = start;
    R2dEarNode_ *end = start;
    bool again;
    if (start == NULL || *io_count < 3u) return start;

    do {
        again = false;
        if (*io_count < 3u) break;
        if (r2d_pts_equal(p->pt, p->next->pt, 1e-12)) {
            R2dEarNode_ *rem = p->next;
            r2d_remove_node(rem);
            if (rem == start) start = p;
            end = p;
            (*io_count)--;
            again = true;
            continue;
        }
        p = p->next;
    } while (again || p != end);

    return start;
}

static bool r2d_is_ear(const R2dEarNode_ *ear)
{
    const R2dEarNode_ *a = ear->prev;
    const R2dEarNode_ *b = ear;
    const R2dEarNode_ *c = ear->next;
    double area = r2d_cross2(a->pt.px, a->pt.py, b->pt.px, b->pt.py, c->pt.px, c->pt.py);
    double min_x, max_x, min_y, max_y;
    const R2dEarNode_ *p;

    if (area <= 1e-12) return false; /* reflex or collinear */

    min_x = a->pt.px < b->pt.px ? a->pt.px : b->pt.px;
    if (c->pt.px < min_x) min_x = c->pt.px;
    max_x = a->pt.px > b->pt.px ? a->pt.px : b->pt.px;
    if (c->pt.px > max_x) max_x = c->pt.px;
    min_y = a->pt.py < b->pt.py ? a->pt.py : b->pt.py;
    if (c->pt.py < min_y) min_y = c->pt.py;
    max_y = a->pt.py > b->pt.py ? a->pt.py : b->pt.py;
    if (c->pt.py > max_y) max_y = c->pt.py;

    p = c->next;
    while (p != a) {
        if (p->pt.px >= min_x && p->pt.px <= max_x && p->pt.py >= min_y && p->pt.py <= max_y) {
            if (!r2d_pts_equal(p->pt, a->pt, 1e-12) &&
                !r2d_pts_equal(p->pt, b->pt, 1e-12) &&
                !r2d_pts_equal(p->pt, c->pt, 1e-12)) {
                if (r2d_point_in_tri(a->pt, b->pt, c->pt, p->pt)) {
                    return false;
                }
            }
        }
        p = p->next;
    }
    return true;
}

static bool r2d_is_ear_grid(const R2dEarNode_ *ear, const R2dReflexGrid_ *g)
{
    const R2dEarNode_ *a = ear->prev;
    const R2dEarNode_ *b = ear;
    const R2dEarNode_ *c = ear->next;
    double area = r2d_cross2(a->pt.px, a->pt.py, b->pt.px, b->pt.py, c->pt.px, c->pt.py);
    double tmin_x, tmax_x, tmin_y, tmax_y;
    uint32_t cx0, cx1, cy0, cy1, cy, span;
    uint64_t xmask;

    if (area <= 1e-12) return false; /* reflex or collinear */
    /* Convex polygon fast path: if no reflex vertices remain, every convex triple is an ear. */
    if (g->reflex_count == 0u) return true;

    tmin_x = a->pt.px < b->pt.px ? a->pt.px : b->pt.px;
    if (c->pt.px < tmin_x) tmin_x = c->pt.px;
    tmax_x = a->pt.px > b->pt.px ? a->pt.px : b->pt.px;
    if (c->pt.px > tmax_x) tmax_x = c->pt.px;
    tmin_y = a->pt.py < b->pt.py ? a->pt.py : b->pt.py;
    if (c->pt.py < tmin_y) tmin_y = c->pt.py;
    tmax_y = a->pt.py > b->pt.py ? a->pt.py : b->pt.py;
    if (c->pt.py > tmax_y) tmax_y = c->pt.py;

    cx0 = r2d_grid_coord(tmin_x, g->min_x, g->inv_dx);
    cx1 = r2d_grid_coord(tmax_x, g->min_x, g->inv_dx);
    cy0 = r2d_grid_coord(tmin_y, g->min_y, g->inv_dy);
    cy1 = r2d_grid_coord(tmax_y, g->min_y, g->inv_dy);
    span = cx1 - cx0 + 1u;
    xmask = (span >= 64u) ? ~0ULL : (((1ULL << span) - 1ULL) << cx0);

    for (cy = cy0; cy <= cy1; ++cy) {
        uint64_t bits = g->row_mask[cy] & xmask;
        uint32_t row_base = cy << 6;
        while (bits != 0ULL) {
            uint32_t cx = r2d_ctz64(bits);
            const R2dEarNode_ *p = g->cells[row_base | cx];
            bits &= (bits - 1ULL);
            while (p != NULL) {
                if (p != a && p != b && p != c &&
                    p->pt.px >= tmin_x && p->pt.px <= tmax_x &&
                    p->pt.py >= tmin_y && p->pt.py <= tmax_y &&
                    r2d_point_in_tri(a->pt, b->pt, c->pt, p->pt) &&
                    !r2d_pts_equal(p->pt, a->pt, 1e-12) &&
                    !r2d_pts_equal(p->pt, b->pt, 1e-12) &&
                    !r2d_pts_equal(p->pt, c->pt, 1e-12)) {
                    return false;
                }
                p = p->next_z;
            }
        }
    }
    return true;
}

static bool r2d_emit_interior_tri(R2dTriBuf_ *tb, R2dPt_ a, R2dPt_ b, R2dPt_ c, bool use_inset)
{
    double ax = use_inset ? a.in_px : a.px;
    double ay = use_inset ? a.in_py : a.py;
    double bx = use_inset ? b.in_px : b.px;
    double by = use_inset ? b.in_py : b.py;
    double cx = use_inset ? c.in_px : c.px;
    double cy = use_inset ? c.in_py : c.py;
    LnvR2dTessVert_ va = r2d_make_vert(ax, ay, a.dx, a.dy, 1.0f);
    LnvR2dTessVert_ vb = r2d_make_vert(bx, by, b.dx, b.dy, 1.0f);
    LnvR2dTessVert_ vc = r2d_make_vert(cx, cy, c.dx, c.dy, 1.0f);
    double area;
    if (!isfinite(va.px) || !isfinite(va.py) || !isfinite(vb.px) || !isfinite(vb.py) ||
        !isfinite(vc.px) || !isfinite(vc.py)) {
        return true;
    }
    area = ((double)vb.px - (double)va.px) * ((double)vc.py - (double)va.py) -
           ((double)vb.py - (double)va.py) * ((double)vc.px - (double)va.px);
    if (!isfinite(area) || fabs(area) <= 1e-12) return true;
    if (use_inset) {
        double geom_area = r2d_cross2(a.px, a.py, b.px, b.py, c.px, c.py);
        /* If 0.5-px AA inward shift inverted a sub-pixel sliver relative to its geometric winding,
         * skip the inverted interior triangle; the centered AA fringe still covers the sliver. */
        if (geom_area > 1e-12 && area < 0.0) {
            return true;
        }
    }
    /* Always emit with positive y-down orientation after double -> float vertex quantization
     * so no interior triangle is ever flipped even on nearly-collinear vertices. */
    if (area < 0.0) {
        LnvR2dTessVert_ tmp = vb;
        vb = vc;
        vc = tmp;
    }
    return r2d_tribuf_emit(tb, va, vb, vc);
}

static bool r2d_earclip_ring(R2dTriBuf_ *tb, R2dEarNode_ *ear, uint32_t count, bool use_inset)
{
    R2dEarNode_ *stop;
    uint32_t pass = 0u;
    R2dReflexGrid_ grid;
    bool use_grid = false;

    if (ear == NULL || count < 3u) return true;
    ear = r2d_filter_ring(ear, &count);
    if (count < 3u) return true;

    memset(&grid, 0, sizeof(grid));
    if (count > 64u) {
        double max_x = ear->pt.px, max_y = ear->pt.py;
        double dx, dy;
        R2dEarNode_ *p = ear->next;
        grid.min_x = ear->pt.px;
        grid.min_y = ear->pt.py;
        while (p != ear) {
            if (p->pt.px < grid.min_x) grid.min_x = p->pt.px;
            if (p->pt.px > max_x) max_x = p->pt.px;
            if (p->pt.py < grid.min_y) grid.min_y = p->pt.py;
            if (p->pt.py > max_y) max_y = p->pt.py;
            p = p->next;
        }
        dx = max_x - grid.min_x;
        dy = max_y - grid.min_y;
        grid.cells = (R2dEarNode_ **)lnv_arena_alloc(
            tb->arena, R2D_GRID_CELLS * sizeof(R2dEarNode_ *), LNV_R2D_ALIGNOF(R2dEarNode_ *));
        if (grid.cells != NULL && isfinite(dx) && isfinite(dy)) {
            memset(grid.cells, 0, R2D_GRID_CELLS * sizeof(R2dEarNode_ *));
            grid.inv_dx = (dx > 1e-12) ? (63.999999 / dx) : 0.0;
            grid.inv_dy = (dy > 1e-12) ? (63.999999 / dy) : 0.0;
            p = ear;
            do {
                p->z = -1;
                p->prev_z = NULL;
                p->next_z = NULL;
                if (r2d_node_is_reflex(p)) {
                    r2d_grid_insert(&grid, p);
                }
                p = p->next;
            } while (p != ear);
            use_grid = true;
        }
    }

    stop = ear;
    while (count >= 3u) {
        R2dEarNode_ *prev = ear->prev;
        R2dEarNode_ *next = ear->next;

        if (count == 3u) {
            return r2d_emit_interior_tri(tb, prev->pt, ear->pt, next->pt, use_inset);
        }

        if (use_grid ? r2d_is_ear_grid(ear, &grid) : r2d_is_ear(ear)) {
            if (!r2d_emit_interior_tri(tb, prev->pt, ear->pt, next->pt, use_inset)) return false;
            if (use_grid) r2d_grid_remove(&grid, ear);
            r2d_remove_node(ear);
            if (use_grid) {
                r2d_grid_update_vertex(&grid, prev);
                r2d_grid_update_vertex(&grid, next);
            }
            count--;
            /* Advance by 2 (Earcut stride-2) to produce balanced chord triangles. */
            ear = next->next;
            stop = next->next;
            pass = 0u;
            continue;
        }

        ear = next;
        if (ear == stop) {
            if (pass == 0u) {
                /* Pass 1: strip collinear / zero-area vertices that can stall strict ear checks. */
                R2dEarNode_ *cur = ear;
                uint32_t removed = 0u;
                uint32_t steps = count;
                while (steps > 0u && count >= 3u) {
                    R2dEarNode_ *cn = cur->next;
                    double c_area = r2d_cross2(cur->prev->pt.px, cur->prev->pt.py,
                                               cur->pt.px, cur->pt.py, cn->pt.px, cn->pt.py);
                    if (fabs(c_area) <= 1e-9 || r2d_pts_equal(cur->pt, cn->pt, 1e-12)) {
                        R2dEarNode_ *cp = cur->prev;
                        if (use_grid) r2d_grid_remove(&grid, cur);
                        r2d_remove_node(cur);
                        if (use_grid) {
                            r2d_grid_update_vertex(&grid, cp);
                            r2d_grid_update_vertex(&grid, cn);
                        }
                        count--;
                        removed++;
                    }
                    cur = cn;
                    steps--;
                }
                ear = cur;
                stop = cur;
                if (removed > 0u) {
                    pass = 0u;
                    continue;
                }
                pass = 1u;
            } else {
                /* Self-intersecting / degenerate fallback: deterministically clip the best convex
                 * (or smallest-area) vertex so termination is strictly guaranteed. */
                R2dEarNode_ *best = NULL;
                double best_abs = DBL_MAX;
                R2dEarNode_ *cur = ear;
                uint32_t steps = count;
                R2dEarNode_ *bp, *bn;
                while (steps > 0u) {
                    double a = r2d_cross2(cur->prev->pt.px, cur->prev->pt.py,
                                          cur->pt.px, cur->pt.py, cur->next->pt.px, cur->next->pt.py);
                    if (a > 0.0 && a < best_abs) {
                        best_abs = a;
                        best = cur;
                    }
                    cur = cur->next;
                    steps--;
                }
                if (best == NULL) {
                    /* All remaining vertices are negative-area (inverted self-intersection loop):
                     * clip deterministically and preserve non-flipped orientation. */
                    best = ear;
                }
                bp = best->prev;
                bn = best->next;
                if (!r2d_emit_interior_tri(tb, bp->pt, best->pt, bn->pt, use_inset)) return false;
                if (use_grid) r2d_grid_remove(&grid, best);
                r2d_remove_node(best);
                if (use_grid) {
                    r2d_grid_update_vertex(&grid, bp);
                    r2d_grid_update_vertex(&grid, bn);
                }
                ear = bn;
                stop = ear;
                count--;
                pass = 0u;
            }
        }
    }
    return true;
}

/* ---- Stage 4: Centered 1-physical-pixel AA fringe (0.5 px inward + 0.5 px outward) ----------- */

/* Compute miter extrusion vector (mx, my) at vertex `idx` of a closed contour.
 * For angle >= 90 deg (d2 >= 0.5), scale = 1/d2 <= 2.0 is exact (zero overlap, matches SDF
 * box_aa_cov pixel-for-pixel). Acute convex corners (d2 < 0.5, turn > 0) clamp miter scale and
 * set *out_bevel = true so the outer fringe bevels cleanly without long spikes. */
static void r2d_vertex_aa_miter(const R2dPt_ *pts, uint32_t n, uint32_t idx,
                                double *out_mx, double *out_my, bool *out_bevel,
                                double *out_pnx, double *out_pny, double *out_cnx, double *out_cny)
{
    const R2dPt_ *a = &pts[idx];
    const R2dPt_ *prev = &pts[(idx == 0u) ? (n - 1u) : (idx - 1u)];
    const R2dPt_ *next = &pts[(idx + 1u == n) ? 0u : (idx + 1u)];
    double pex = a->px - prev->px;
    double pey = a->py - prev->py;
    double plen = hypot(pex, pey);
    double cex = next->px - a->px;
    double cey = next->py - a->py;
    double clen = hypot(cex, cey);
    double pnx = 0.0, pny = 0.0, cnx = 0.0, cny = 0.0;
    bool has_p = plen > 1e-9;
    bool has_c = clen > 1e-9;

    if (has_p) {
        pnx = pey / plen;
        pny = -pex / plen;
    }
    if (has_c) {
        cnx = cey / clen;
        cny = -cex / clen;
    }
    if (!has_p && !has_c) {
        *out_mx = 0.0; *out_my = 0.0;
        *out_bevel = false;
        *out_pnx = 0.0; *out_pny = 0.0;
        *out_cnx = 0.0; *out_cny = 0.0;
        return;
    }
    if (!has_p) { pnx = cnx; pny = cny; }
    if (!has_c) { cnx = pnx; cny = pny; }

    *out_pnx = pnx; *out_pny = pny;
    *out_cnx = cnx; *out_cny = cny;

    {
        double dmx = 0.5 * (pnx + cnx);
        double dmy = 0.5 * (pny + cny);
        double d2 = dmx * dmx + dmy * dmy;
        double turn = pnx * cny - pny * cnx; /* > 0 at convex outer corner in y-down */
        if (d2 > 1e-6) {
            double scale = 1.0 / d2;
            bool sharp = (d2 < 0.5 - 1e-6);
            if (scale > 2.0) scale = 2.0;
            *out_mx = dmx * scale;
            *out_my = dmy * scale;
            *out_bevel = sharp && (turn > 1e-4);
        } else {
            *out_mx = cnx;
            *out_my = cny;
            *out_bevel = (turn > 1e-4);
        }
    }
}

static void r2d_compute_contour_aa_offsets(R2dContour_ *c, bool emit_aa_fringe)
{
    uint32_t i;
    double inset_h = 0.5;
    double min_dim;
    if (!emit_aa_fringe) {
        for (i = 0u; i < c->count; ++i) {
            c->pts[i].in_px = c->pts[i].px;
            c->pts[i].in_py = c->pts[i].py;
        }
        return;
    }
    min_dim = (c->max_x - c->min_x) < (c->max_y - c->min_y) ? (c->max_x - c->min_x) : (c->max_y - c->min_y);
    if (min_dim < 1.0) {
        inset_h = 0.45 * min_dim;
        if (inset_h < 0.0) inset_h = 0.0;
    }
    for (i = 0u; i < c->count; ++i) {
        double mx, my, pnx, pny, cnx, cny;
        bool bevel;
        r2d_vertex_aa_miter(c->pts, c->count, i, &mx, &my, &bevel, &pnx, &pny, &cnx, &cny);
        c->pts[i].in_px = c->pts[i].px - inset_h * mx;
        c->pts[i].in_py = c->pts[i].py - inset_h * my;
    }
}

static bool r2d_emit_aa_fringe_contour(R2dTriBuf_ *tb, const R2dPt_ *pts, uint32_t n)
{
    uint32_t i;
    double amx, amy, apnx, apny, acnx, acny;
    double first_mx, first_my, first_pnx, first_pny, first_cnx, first_cny;
    bool abevel, first_bevel;
    if (n < 3u) return true;

    r2d_vertex_aa_miter(pts, n, 0u, &first_mx, &first_my, &first_bevel,
                        &first_pnx, &first_pny, &first_cnx, &first_cny);
    amx = first_mx; amy = first_my; abevel = first_bevel;
    apnx = first_pnx; apny = first_pny; acnx = first_cnx; acny = first_cny;

    for (i = 0u; i < n; ++i) {
        uint32_t j = (i + 1u == n) ? 0u : (i + 1u);
        const R2dPt_ *a = &pts[i];
        const R2dPt_ *b = &pts[j];
        double ex = b->px - a->px;
        double ey = b->py - a->py;
        double bmx, bmy, bpnx, bpny, bcnx, bcny;
        bool bbevel;

        if (j == 0u) {
            bmx = first_mx; bmy = first_my; bbevel = first_bevel;
            bpnx = first_pnx; bpny = first_pny; bcnx = first_cnx; bcny = first_cny;
        } else {
            r2d_vertex_aa_miter(pts, n, j, &bmx, &bmy, &bbevel, &bpnx, &bpny, &bcnx, &bcny);
        }

        if (ex * ex + ey * ey > 1e-12) {
            double aox = abevel ? (a->px + 0.5 * acnx) : (a->px + 0.5 * amx);
            double aoy = abevel ? (a->py + 0.5 * acny) : (a->py + 0.5 * amy);
            double box = bbevel ? (b->px + 0.5 * bpnx) : (b->px + 0.5 * bmx);
            double boy = bbevel ? (b->py + 0.5 * bpny) : (b->py + 0.5 * bmy);
            LnvR2dTessVert_ vai = r2d_make_vert(a->in_px, a->in_py, a->dx, a->dy, 1.0f);
            LnvR2dTessVert_ vbi = r2d_make_vert(b->in_px, b->in_py, b->dx, b->dy, 1.0f);
            LnvR2dTessVert_ vao = r2d_make_vert(aox, aoy, a->dx, a->dy, 0.0f);
            LnvR2dTessVert_ vbo = r2d_make_vert(box, boy, b->dx, b->dy, 0.0f);

            if (!r2d_tribuf_emit(tb, vai, vbi, vbo)) return false;
            if (!r2d_tribuf_emit(tb, vai, vbo, vao)) return false;

            if (abevel) {
                LnvR2dTessVert_ vpo = r2d_make_vert(a->px + 0.5 * apnx, a->py + 0.5 * apny, a->dx, a->dy, 0.0f);
                if (!r2d_tribuf_emit(tb, vai, vao, vpo)) return false;
            }
        }

        amx = bmx; amy = bmy; abevel = bbevel;
        apnx = bpnx; apny = bpny; acnx = bcnx; acny = bcny;
    }
    return true;
}

/* ---- Public internal API: Fill tessellation -------------------------------------------------- */

LnvResult lnv_r2d_path_tessellate_fill_(LnvArena *arena, const LnvPathData *path, LnvFillRule rule,
                                        const LnvMat3 *phys_from_dip, bool emit_aa_fringe,
                                        LnvR2dTessMesh_ *out_mesh)
{
    R2dPtBuf_ pb;
    R2dSubBuf_ sb;
    R2dTriBuf_ tb;
    R2dContour_ *contours = NULL;
    uint32_t c_count = 0u, i, j;
    double scale_x, scale_y;
    LnvResult res;

    memset(out_mesh, 0, sizeof(*out_mesh));
    if (arena == NULL || path == NULL || phys_from_dip == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (rule != LNV_FILL_NONZERO && rule != LNV_FILL_EVEN_ODD) return LNV_ERR_INVALID_ARGUMENT;
    if (path->verb_count == 0u || path->point_count == 0u) return LNV_OK;

    scale_x = hypot((double)phys_from_dip->m[0], (double)phys_from_dip->m[1]);
    scale_y = hypot((double)phys_from_dip->m[3], (double)phys_from_dip->m[4]);
    if (!isfinite(scale_x) || !isfinite(scale_y) || (scale_x < 1e-9 && scale_y < 1e-9)) {
        return LNV_OK;
    }

    res = r2d_flatten_path(arena, path, phys_from_dip, R2D_FLAT_TOL_PX, &pb, &sb);
    if (res != LNV_OK) return res;
    if (sb.count == 0u) return LNV_OK;

    contours = (R2dContour_ *)lnv_arena_alloc(arena, (size_t)sb.count * sizeof(R2dContour_),
                                              LNV_R2D_ALIGNOF(R2dContour_));
    if (contours == NULL) return LNV_ERR_OUT_OF_MEMORY;

    /* Extract non-degenerate closed contours. */
    for (i = 0u; i < sb.count; ++i) {
        R2dPt_ *pts = pb.data + sb.data[i].first;
        uint32_t n = sb.data[i].count;
        double area;
        if (n > 1u && r2d_pts_equal(pts[0], pts[n - 1u], 1e-8)) {
            n--;
        }
        if (n < 3u || n > R2D_MAX_CONTOUR_VERTS) continue;
        area = r2d_contour_signed_area(pts, n);
        if (!isfinite(area) || fabs(area) <= 1e-6) continue;

        {
            R2dContour_ *c = &contours[c_count++];
            uint32_t k;
            memset(c, 0, sizeof(*c));
            c->pts = pts;
            c->count = n;
            c->signed_area = area;
            c->abs_area = fabs(area);
            c->min_x = c->max_x = pts[0].px;
            c->min_y = c->max_y = pts[0].py;
            for (k = 1u; k < n; ++k) {
                if (pts[k].px < c->min_x) c->min_x = pts[k].px;
                if (pts[k].px > c->max_x) c->max_x = pts[k].px;
                if (pts[k].py < c->min_y) c->min_y = pts[k].py;
                if (pts[k].py > c->max_y) c->max_y = pts[k].py;
            }
            c->parent = -1;
            c->active = true;
        }
    }
    if (c_count == 0u) return LNV_OK;

    /* Sort contours by descending |area| (insertion sort: fast for typical counts, deterministic). */
    for (i = 1u; i < c_count; ++i) {
        R2dContour_ key = contours[i];
        int32_t k = (int32_t)i - 1;
        while (k >= 0 && contours[k].abs_area < key.abs_area) {
            contours[k + 1] = contours[k];
            --k;
        }
        contours[k + 1] = key;
    }

    /* Classify each contour as OUTER, HOLE, or redundant using larger contours' winding. */
    for (i = 0u; i < c_count; ++i) {
        int32_t enc_wn = 0;
        int32_t enc_parity = 0;
        int32_t best_parent = -1;
        double px = contours[i].pts[0].px;
        double py = contours[i].pts[0].py;
        /* Only check enclosing contours with strictly larger area (indices 0..i-1). */
        for (j = 0u; j < i; ++j) {
            int32_t w = r2d_winding_number(&contours[j], px, py);
            if (w != 0) {
                enc_wn += w;
                if ((w & 1) != 0) enc_parity++;
                best_parent = (int32_t)j; /* smallest enclosing area since sorted descending */
            }
        }
        contours[i].parent = best_parent;
        if (rule == LNV_FILL_EVEN_ODD) {
            if ((enc_parity & 1) == 0) {
                contours[i].is_outer = true;
            } else if (best_parent >= 0) {
                contours[i].is_hole = true;
            }
        } else {
            int32_t own_sign = contours[i].signed_area > 0.0 ? 1 : -1;
            int32_t w_in = enc_wn + own_sign;
            if (enc_wn == 0 && w_in != 0) {
                contours[i].is_outer = true;
            } else if (enc_wn != 0 && w_in == 0 && best_parent >= 0) {
                contours[i].is_hole = true;
            } else if (enc_wn != 0 && w_in != 0) {
                /* Same-winding subpath whose first vertex lies inside an enclosing contour:
                 * skip as redundant ONLY if every vertex lies inside enclosing contours (nonzero
                 * winding). Partially overlapping subpaths (e.g. variable-font glyphs) must be
                 * drawn as outer contours so protruding regions are never dropped. */
                bool all_inside = true;
                uint32_t vk;
                for (vk = 1u; vk < contours[i].count; ++vk) {
                    int32_t wn_v = 0;
                    double vpx = contours[i].pts[vk].px;
                    double vpy = contours[i].pts[vk].py;
                    for (j = 0u; j < i; ++j) {
                        wn_v += r2d_winding_number(&contours[j], vpx, vpy);
                    }
                    if (wn_v == 0) {
                        all_inside = false;
                        break;
                    }
                }
                if (!all_inside) {
                    contours[i].is_outer = true;
                    contours[i].parent = -1;
                }
            }
        }
    }

    /* Normalize orientations: OUTER -> positive area, HOLE -> negative area; compute centered AA offsets. */
    for (i = 0u; i < c_count; ++i) {
        if (contours[i].is_outer && contours[i].signed_area < 0.0) {
            r2d_reverse_pts(contours[i].pts, contours[i].count);
            contours[i].signed_area = -contours[i].signed_area;
        } else if (contours[i].is_hole && contours[i].signed_area > 0.0) {
            r2d_reverse_pts(contours[i].pts, contours[i].count);
            contours[i].signed_area = -contours[i].signed_area;
        }
        if (contours[i].is_outer || contours[i].is_hole) {
            r2d_compute_contour_aa_offsets(&contours[i], emit_aa_fringe);
        }
    }

    memset(&tb, 0, sizeof(tb));
    tb.arena = arena;

    /* For each OUTER contour, gather its direct holes, bridge rightmost-first, ear-clip, and emit AA fringe. */
    for (i = 0u; i < c_count; ++i) {
        R2dEarNode_ *outer_ring;
        uint32_t total_verts;
        uint32_t *hole_ids = NULL;
        uint32_t hole_count = 0u;
        uint32_t h;

        if (!contours[i].is_outer) continue;

        /* Count direct holes whose parent is this outer contour (or a redundant contour inside it). */
        for (j = i + 1u; j < c_count; ++j) {
            if (!contours[j].is_hole) continue;
            {
                int32_t anc = contours[j].parent;
                while (anc >= 0 && !contours[anc].is_outer && !contours[anc].is_hole) {
                    anc = contours[anc].parent;
                }
                if (anc == (int32_t)i) {
                    hole_count++;
                }
            }
        }

        outer_ring = r2d_ring_from_pts(arena, contours[i].pts, contours[i].count);
        if (outer_ring == NULL) return LNV_ERR_OUT_OF_MEMORY;
        total_verts = contours[i].count;

        if (hole_count > 0u) {
            uint32_t idx = 0u;
            hole_ids = (uint32_t *)lnv_arena_alloc(arena, (size_t)hole_count * sizeof(uint32_t),
                                                   LNV_R2D_ALIGNOF(uint32_t));
            if (hole_ids == NULL) return LNV_ERR_OUT_OF_MEMORY;
            for (j = i + 1u; j < c_count; ++j) {
                if (!contours[j].is_hole) continue;
                {
                    int32_t anc = contours[j].parent;
                    while (anc >= 0 && !contours[anc].is_outer && !contours[anc].is_hole) {
                        anc = contours[anc].parent;
                    }
                    if (anc == (int32_t)i) {
                        hole_ids[idx++] = j;
                    }
                }
            }
            /* Sort holes by rightmost max_x descending (Eberly guarantee). */
            for (h = 1u; h < hole_count; ++h) {
                uint32_t key = hole_ids[h];
                int32_t k = (int32_t)h - 1;
                while (k >= 0 && contours[hole_ids[k]].max_x < contours[key].max_x) {
                    hole_ids[k + 1] = hole_ids[k];
                    --k;
                }
                hole_ids[k + 1] = key;
            }
            for (h = 0u; h < hole_count; ++h) {
                R2dContour_ *hc = &contours[hole_ids[h]];
                R2dEarNode_ *h_ring = r2d_ring_from_pts(arena, hc->pts, hc->count);
                R2dEarNode_ *h_right;
                R2dEarNode_ *bridge_v;
                if (h_ring == NULL) return LNV_ERR_OUT_OF_MEMORY;
                h_right = r2d_find_rightmost(h_ring);
                bridge_v = r2d_find_hole_bridge(outer_ring, h_right);
                if (!r2d_splice_hole(arena, bridge_v, h_right)) return LNV_ERR_OUT_OF_MEMORY;
                total_verts += hc->count + 2u;
            }
        }

        if (!r2d_earclip_ring(&tb, outer_ring, total_verts, emit_aa_fringe)) {
            return tb.overflowed ? LNV_ERR_LIMIT_EXCEEDED : LNV_ERR_OUT_OF_MEMORY;
        }

        if (emit_aa_fringe) {
            if (!r2d_emit_aa_fringe_contour(&tb, contours[i].pts, contours[i].count)) {
                return tb.overflowed ? LNV_ERR_LIMIT_EXCEEDED : LNV_ERR_OUT_OF_MEMORY;
            }
            for (h = 0u; h < hole_count; ++h) {
                R2dContour_ *hc = &contours[hole_ids[h]];
                if (!r2d_emit_aa_fringe_contour(&tb, hc->pts, hc->count)) {
                    return tb.overflowed ? LNV_ERR_LIMIT_EXCEEDED : LNV_ERR_OUT_OF_MEMORY;
                }
            }
        }
    }

    out_mesh->verts = tb.verts;
    out_mesh->tri_count = tb.tri_count;
    out_mesh->min_px = tb.min_px;
    out_mesh->min_py = tb.min_py;
    out_mesh->max_px = tb.max_px;
    out_mesh->max_py = tb.max_py;
    return LNV_OK;
}

/* ---- Stage 5: Path stroke expansion (caps, joins, miter_limit, non-overlapping bends) -------- */

static R2dPt_ r2d_dip_to_pt(const LnvMat3 *mp, double dx, double dy)
{
    R2dPt_ p;
    p.dx = dx;
    p.dy = dy;
    p.px = (double)mp->m[0] * dx + (double)mp->m[3] * dy + (double)mp->m[6];
    p.py = (double)mp->m[1] * dx + (double)mp->m[4] * dy + (double)mp->m[7];
    p.in_px = p.px;
    p.in_py = p.py;
    return p;
}

/* Emit an outer AA fringe quad on a physical edge (a -> b) with outward normal pointing left/right.
 * `outward_hint` is a vector pointing toward the exterior in physical pixels. */
static bool r2d_emit_edge_aa(R2dTriBuf_ *tb, R2dPt_ a, R2dPt_ b, double hint_px, double hint_py)
{
    double ex = b.px - a.px;
    double ey = b.py - a.py;
    double elen = hypot(ex, ey);
    double nx, ny;
    LnvR2dTessVert_ va, vb, vao, vbo;
    if (elen <= 1e-6) return true;
    nx = ey / elen;
    ny = -ex / elen;
    if (nx * hint_px + ny * hint_py < 0.0) {
        nx = -nx;
        ny = -ny;
    }
    va = r2d_make_vert(a.px, a.py, a.dx, a.dy, 1.0f);
    vb = r2d_make_vert(b.px, b.py, b.dx, b.dy, 1.0f);
    vao = r2d_make_vert(a.px + nx, a.py + ny, a.dx, a.dy, 0.0f);
    vbo = r2d_make_vert(b.px + nx, b.py + ny, b.dx, b.dy, 0.0f);
    if (!r2d_tribuf_emit(tb, va, vb, vbo)) return false;
    return r2d_tribuf_emit(tb, va, vbo, vao);
}

static bool r2d_emit_round_fan(R2dTriBuf_ *tb, const LnvMat3 *mp, double cx, double cy,
                               double r_dip, double a0, double sweep, double max_scale, bool emit_aa)
{
    double r_px = r_dip * max_scale;
    double chord_ang = (r_px > R2D_FLAT_TOL_PX) ? (2.0 * acos(1.0 - R2D_FLAT_TOL_PX / r_px)) : LNV_R2D_PI;
    uint32_t steps = 2u, k;
    R2dPt_ ctr = r2d_dip_to_pt(mp, cx, cy);
    R2dPt_ prev;

    if (isfinite(chord_ang) && chord_ang > 1e-4) {
        double nf = ceil(fabs(sweep) / chord_ang);
        if (nf > 2.0) {
            steps = nf > 32.0 ? 32u : (uint32_t)nf;
        }
    }
    prev = r2d_dip_to_pt(mp, cx + cos(a0) * r_dip, cy + sin(a0) * r_dip);
    for (k = 1u; k <= steps; ++k) {
        double ang = a0 + sweep * ((double)k / (double)steps);
        R2dPt_ cur = r2d_dip_to_pt(mp, cx + cos(ang) * r_dip, cy + sin(ang) * r_dip);
        if (!r2d_emit_interior_tri(tb, ctr, prev, cur, false)) return false;
        if (emit_aa) {
            double mx = 0.5 * (prev.px + cur.px) - ctr.px;
            double my = 0.5 * (prev.py + cur.py) - ctr.py;
            if (!r2d_emit_edge_aa(tb, prev, cur, mx, my)) return false;
        }
        prev = cur;
    }
    return true;
}

typedef struct R2dSeg_ {
    double x0, y0, x1, y1; /* DIP endpoints */
    double tx, ty;         /* unit tangent in DIP */
    double nx, ny;         /* left normal (-ty, tx) in DIP */
    double len;
    /* Left/right start/end corners in DIP (inner corners may be miter-trimmed to prevent overlap). */
    double l0x, l0y, r0x, r0y;
    double l1x, l1y, r1x, r1y;
} R2dSeg_;

static bool r2d_emit_stroke_join(R2dTriBuf_ *tb, const LnvMat3 *mp, const R2dSeg_ *s0, const R2dSeg_ *s1,
                                 double hw, LnvStrokeJoin join, double miter_lim, double max_scale, bool emit_aa)
{
    double turn = s0->tx * s1->ty - s0->ty * s1->tx; /* > 0: bends toward +n (right in y-down); outer is -n */
    double dot = s0->tx * s1->tx + s0->ty * s1->ty;
    double sign = (turn >= 0.0) ? -1.0 : 1.0; /* outer normal side */
    double o0x = s0->nx * sign * hw;
    double o0y = s0->ny * sign * hw;
    double o1x = s1->nx * sign * hw;
    double o1y = s1->ny * sign * hw;
    double jx = s0->x1, jy = s0->y1;
    /* Inner pivot matches the trimmed inner corner shared by s0 and s1 (closes corner with zero gap/overlap). */
    double in_x = (turn > 0.0) ? s0->l1x : s0->r1x;
    double in_y = (turn > 0.0) ? s0->l1y : s0->r1y;
    R2dPt_ pc = r2d_dip_to_pt(mp, jx, jy);
    R2dPt_ pin = r2d_dip_to_pt(mp, in_x, in_y);
    R2dPt_ p0 = r2d_dip_to_pt(mp, jx + o0x, jy + o0y);
    R2dPt_ p1 = r2d_dip_to_pt(mp, jx + o1x, jy + o1y);

    if (fabs(turn) < 1e-6 && dot > 0.0) return true; /* straight continuation */

    if (join == LNV_STROKE_JOIN_ROUND) {
        double a0 = atan2(o0y, o0x);
        double a1 = atan2(o1y, o1x);
        double sw = a1 - a0;
        if (turn >= 0.0) {
            if (sw < 0.0) sw += (double)LNV_R2D_TWO_PI;
            if (sw > (double)LNV_R2D_PI + 1e-5) sw -= (double)LNV_R2D_TWO_PI;
        } else {
            if (sw > 0.0) sw -= (double)LNV_R2D_TWO_PI;
            if (sw < -(double)LNV_R2D_PI - 1e-5) sw += (double)LNV_R2D_TWO_PI;
        }
        /* Bridge trimmed inner corner to the arc center before emitting the round fan. */
        if (!r2d_emit_interior_tri(tb, pin, p0, pc, false)) return false;
        if (!r2d_emit_interior_tri(tb, pin, pc, p1, false)) return false;
        return r2d_emit_round_fan(tb, mp, jx, jy, hw, a0, sw, max_scale, emit_aa);
    }

    if (join == LNV_STROKE_JOIN_MITER && miter_lim >= 1.0 && fabs(turn) > 1e-6) {
        /* Intersect P0 + t*s0.t with P1 + u*s1.t: (o1 - o0) x s1.t / (s0.t x s1.t). */
        double s = ((o1x - o0x) * s1->ty - (o1y - o0y) * s1->tx) / turn;
        double mx = o0x + s * s0->tx;
        double my = o0y + s * s0->ty;
        double mlen = hypot(mx, my);
        if (s > 0.0 && isfinite(mlen) && mlen <= miter_lim * hw) {
            R2dPt_ pm = r2d_dip_to_pt(mp, jx + mx, jy + my);
            if (!r2d_emit_interior_tri(tb, pin, p0, pm, false)) return false;
            if (!r2d_emit_interior_tri(tb, pin, pm, p1, false)) return false;
            if (emit_aa) {
                R2dPt_ ho0 = r2d_dip_to_pt(mp, jx + o0x * 2.0, jy + o0y * 2.0);
                R2dPt_ ho1 = r2d_dip_to_pt(mp, jx + o1x * 2.0, jy + o1y * 2.0);
                if (!r2d_emit_edge_aa(tb, p0, pm, ho0.px - pc.px, ho0.py - pc.py)) return false;
                if (!r2d_emit_edge_aa(tb, pm, p1, ho1.px - pc.px, ho1.py - pc.py)) return false;
            }
            return true;
        }
    }

    /* BEVEL (or miter fallback). */
    if (!r2d_emit_interior_tri(tb, pin, p0, p1, false)) return false;
    if (emit_aa) {
        double hx = 0.5 * (p0.px + p1.px) - pc.px;
        double hy = 0.5 * (p0.py + p1.py) - pc.py;
        if (!r2d_emit_edge_aa(tb, p0, p1, hx, hy)) return false;
    }
    return true;
}

static bool r2d_emit_stroke_cap(R2dTriBuf_ *tb, const LnvMat3 *mp, double ex, double ey,
                                double dir_x, double dir_y, double hw, LnvStrokeCap cap,
                                double max_scale, bool emit_aa)
{
    double nx = -dir_y;
    double ny = dir_x;
    R2dPt_ pl = r2d_dip_to_pt(mp, ex + nx * hw, ey + ny * hw);
    R2dPt_ pr = r2d_dip_to_pt(mp, ex - nx * hw, ey - ny * hw);
    R2dPt_ tip = r2d_dip_to_pt(mp, ex + dir_x * hw, ey + dir_y * hw);
    R2dPt_ ctr = r2d_dip_to_pt(mp, ex, ey);

    if (cap == LNV_STROKE_CAP_BUTT) {
        if (emit_aa) {
            return r2d_emit_edge_aa(tb, pl, pr, tip.px - ctr.px, tip.py - ctr.py);
        }
        return true;
    }
    if (cap == LNV_STROKE_CAP_SQUARE) {
        R2dPt_ ql = r2d_dip_to_pt(mp, ex + (nx + dir_x) * hw, ey + (ny + dir_y) * hw);
        R2dPt_ qr = r2d_dip_to_pt(mp, ex + (-nx + dir_x) * hw, ey + (-ny + dir_y) * hw);
        if (!r2d_emit_interior_tri(tb, pl, pr, qr, false)) return false;
        if (!r2d_emit_interior_tri(tb, pl, qr, ql, false)) return false;
        if (emit_aa) {
            if (!r2d_emit_edge_aa(tb, pl, ql, pl.px - ctr.px, pl.py - ctr.py)) return false;
            if (!r2d_emit_edge_aa(tb, ql, qr, tip.px - ctr.px, tip.py - ctr.py)) return false;
            if (!r2d_emit_edge_aa(tb, qr, pr, pr.px - ctr.px, pr.py - ctr.py)) return false;
        }
        return true;
    }
    /* ROUND cap */
    {
        double a0 = atan2(ny, nx);
        return r2d_emit_round_fan(tb, mp, ex, ey, hw, a0, -(double)LNV_R2D_PI, max_scale, emit_aa);
    }
}

LnvResult lnv_r2d_path_tessellate_stroke_(LnvArena *arena, const LnvPathData *path, const LnvStroke *stroke,
                                          const LnvMat3 *phys_from_dip, bool emit_aa_fringe,
                                          LnvR2dTessMesh_ *out_mesh)
{
    R2dPtBuf_ pb;
    R2dSubBuf_ sb;
    R2dTriBuf_ tb;
    double scale_x, scale_y, max_scale;
    double hw, miter_lim;
    uint32_t si;
    LnvResult res;

    memset(out_mesh, 0, sizeof(*out_mesh));
    if (arena == NULL || path == NULL || stroke == NULL || phys_from_dip == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (!isfinite(stroke->width) || stroke->width <= 0.0f) return LNV_ERR_INVALID_ARGUMENT;
    if (path->verb_count == 0u || path->point_count == 0u) return LNV_OK;

    scale_x = hypot((double)phys_from_dip->m[0], (double)phys_from_dip->m[1]);
    scale_y = hypot((double)phys_from_dip->m[3], (double)phys_from_dip->m[4]);
    max_scale = scale_x > scale_y ? scale_x : scale_y;
    if (!isfinite(max_scale) || max_scale < 1e-9) return LNV_OK;

    hw = (double)stroke->width * 0.5;
    miter_lim = (stroke->miter_limit == 0.0f) ? 4.0 : (double)stroke->miter_limit;

    res = r2d_flatten_path(arena, path, phys_from_dip, R2D_FLAT_TOL_PX, &pb, &sb);
    if (res != LNV_OK) return res;
    if (sb.count == 0u) return LNV_OK;

    memset(&tb, 0, sizeof(tb));
    tb.arena = arena;

    for (si = 0u; si < sb.count; ++si) {
        const R2dPt_ *pts = pb.data + sb.data[si].first;
        uint32_t n = sb.data[si].count;
        bool closed = sb.data[si].closed;
        R2dSeg_ *segs;
        uint32_t seg_count = 0u, k;
        uint32_t edge_iters;

        if (n == 0u) continue;
        if (closed && n > 1u && r2d_pts_equal(pts[0], pts[n - 1u], 1e-8)) {
            n--;
        }

        edge_iters = closed ? n : (n > 0u ? n - 1u : 0u);
        if (edge_iters == 0u) {
            /* Zero-length subpath: draw dot for ROUND/SQUARE cap (SVG/Canvas convention). */
            if (stroke->cap == LNV_STROKE_CAP_ROUND) {
                if (!r2d_emit_round_fan(&tb, phys_from_dip, pts[0].dx, pts[0].dy, hw, 0.0,
                                        (double)LNV_R2D_TWO_PI, max_scale, emit_aa_fringe)) {
                    return tb.overflowed ? LNV_ERR_LIMIT_EXCEEDED : LNV_ERR_OUT_OF_MEMORY;
                }
            } else if (stroke->cap == LNV_STROKE_CAP_SQUARE) {
                R2dPt_ p0 = r2d_dip_to_pt(phys_from_dip, pts[0].dx - hw, pts[0].dy - hw);
                R2dPt_ p1 = r2d_dip_to_pt(phys_from_dip, pts[0].dx + hw, pts[0].dy - hw);
                R2dPt_ p2 = r2d_dip_to_pt(phys_from_dip, pts[0].dx + hw, pts[0].dy + hw);
                R2dPt_ p3 = r2d_dip_to_pt(phys_from_dip, pts[0].dx - hw, pts[0].dy + hw);
                if (!r2d_emit_interior_tri(&tb, p0, p1, p2, false) || !r2d_emit_interior_tri(&tb, p0, p2, p3, false)) {
                    return tb.overflowed ? LNV_ERR_LIMIT_EXCEEDED : LNV_ERR_OUT_OF_MEMORY;
                }
                if (emit_aa_fringe) {
                    R2dPt_ ctr = pts[0];
                    if (!r2d_emit_edge_aa(&tb, p0, p1, 0.5 * (p0.px + p1.px) - ctr.px, 0.5 * (p0.py + p1.py) - ctr.py) ||
                        !r2d_emit_edge_aa(&tb, p1, p2, 0.5 * (p1.px + p2.px) - ctr.px, 0.5 * (p1.py + p2.py) - ctr.py) ||
                        !r2d_emit_edge_aa(&tb, p2, p3, 0.5 * (p2.px + p3.px) - ctr.px, 0.5 * (p2.py + p3.py) - ctr.py) ||
                        !r2d_emit_edge_aa(&tb, p3, p0, 0.5 * (p3.px + p0.px) - ctr.px, 0.5 * (p3.py + p0.py) - ctr.py)) {
                        return tb.overflowed ? LNV_ERR_LIMIT_EXCEEDED : LNV_ERR_OUT_OF_MEMORY;
                    }
                }
            }
            continue;
        }

        segs = (R2dSeg_ *)lnv_arena_alloc(arena, (size_t)edge_iters * sizeof(R2dSeg_), LNV_R2D_ALIGNOF(R2dSeg_));
        if (segs == NULL) return LNV_ERR_OUT_OF_MEMORY;

        for (k = 0u; k < edge_iters; ++k) {
            const R2dPt_ *a = &pts[k];
            const R2dPt_ *b = &pts[(k + 1u == n) ? 0u : (k + 1u)];
            double dx = b->dx - a->dx;
            double dy = b->dy - a->dy;
            double len = hypot(dx, dy);
            if (len <= 1e-6) continue;
            {
                R2dSeg_ *s = &segs[seg_count++];
                s->x0 = a->dx; s->y0 = a->dy;
                s->x1 = b->dx; s->y1 = b->dy;
                s->len = len;
                s->tx = dx / len;
                s->ty = dy / len;
                s->nx = -s->ty;
                s->ny = s->tx;
                s->l0x = s->x0 + s->nx * hw; s->l0y = s->y0 + s->ny * hw;
                s->r0x = s->x0 - s->nx * hw; s->r0y = s->y0 - s->ny * hw;
                s->l1x = s->x1 + s->nx * hw; s->l1y = s->y1 + s->ny * hw;
                s->r1x = s->x1 - s->nx * hw; s->r1y = s->y1 - s->ny * hw;
            }
        }
        if (seg_count == 0u) continue;

        /* Trim inner miter corners where safe so adjacent segments do not overlap on translucent paints. */
        {
            uint32_t join_count = closed ? seg_count : (seg_count > 1u ? seg_count - 1u : 0u);
            for (k = 0u; k < join_count; ++k) {
                R2dSeg_ *s0 = &segs[k];
                R2dSeg_ *s1 = &segs[(k + 1u == seg_count) ? 0u : (k + 1u)];
                double turn = s0->tx * s1->ty - s0->ty * s1->tx;
                if (fabs(turn) <= 1e-5) continue;
                {
                    /* Inner side is +n when turn > 0, -n when turn < 0. */
                    double in_sign = (turn > 0.0) ? 1.0 : -1.0;
                    double i0x = s0->nx * in_sign * hw;
                    double i0y = s0->ny * in_sign * hw;
                    double i1x = s1->nx * in_sign * hw;
                    double i1y = s1->ny * in_sign * hw;
                    /* Intersect inner line of s0 (at s0.end) with inner line of s1 (at s1.start). */
                    double s = ((i1x - i0x) * s1->ty - (i1y - i0y) * s1->tx) / turn;
                    double u = ((i1x - i0x) * s0->ty - (i1y - i0y) * s0->tx) / turn;
                    /* Valid non-overshooting trim: s in (-s0.len, 0) and u in (0, s1.len). */
                    if (s < 0.0 && -s < s0->len * 0.95 && u > 0.0 && u < s1->len * 0.95) {
                        double ix = s0->x1 + i0x + s * s0->tx;
                        double iy = s0->y1 + i0y + s * s0->ty;
                        if (in_sign > 0.0) {
                            s0->l1x = ix; s0->l1y = iy;
                            s1->l0x = ix; s1->l0y = iy;
                        } else {
                            s0->r1x = ix; s0->r1y = iy;
                            s1->r0x = ix; s1->r0y = iy;
                        }
                    }
                }
            }
        }

        /* Emit segment quads + outer left/right AA fringes. */
        for (k = 0u; k < seg_count; ++k) {
            const R2dSeg_ *s = &segs[k];
            R2dPt_ pl0 = r2d_dip_to_pt(phys_from_dip, s->l0x, s->l0y);
            R2dPt_ pr0 = r2d_dip_to_pt(phys_from_dip, s->r0x, s->r0y);
            R2dPt_ pl1 = r2d_dip_to_pt(phys_from_dip, s->l1x, s->l1y);
            R2dPt_ pr1 = r2d_dip_to_pt(phys_from_dip, s->r1x, s->r1y);
            R2dPt_ p_mid = r2d_dip_to_pt(phys_from_dip, 0.5 * (s->x0 + s->x1), 0.5 * (s->y0 + s->y1));

            if (!r2d_emit_interior_tri(&tb, pl0, pl1, pr1, false) || !r2d_emit_interior_tri(&tb, pl0, pr1, pr0, false)) {
                return tb.overflowed ? LNV_ERR_LIMIT_EXCEEDED : LNV_ERR_OUT_OF_MEMORY;
            }
            if (emit_aa_fringe) {
                if (!r2d_emit_edge_aa(&tb, pl0, pl1, 0.5 * (pl0.px + pl1.px) - p_mid.px,
                                      0.5 * (pl0.py + pl1.py) - p_mid.py) ||
                    !r2d_emit_edge_aa(&tb, pr1, pr0, 0.5 * (pr0.px + pr1.px) - p_mid.px,
                                      0.5 * (pr0.py + pr1.py) - p_mid.py)) {
                    return tb.overflowed ? LNV_ERR_LIMIT_EXCEEDED : LNV_ERR_OUT_OF_MEMORY;
                }
            }
        }

        /* Emit joins. */
        {
            uint32_t join_count = closed ? seg_count : (seg_count > 1u ? seg_count - 1u : 0u);
            for (k = 0u; k < join_count; ++k) {
                const R2dSeg_ *s0 = &segs[k];
                const R2dSeg_ *s1 = &segs[(k + 1u == seg_count) ? 0u : (k + 1u)];
                if (!r2d_emit_stroke_join(&tb, phys_from_dip, s0, s1, hw, stroke->join, miter_lim,
                                          max_scale, emit_aa_fringe)) {
                    return tb.overflowed ? LNV_ERR_LIMIT_EXCEEDED : LNV_ERR_OUT_OF_MEMORY;
                }
            }
        }

        /* Emit start and end caps for open subpaths. */
        if (!closed) {
            const R2dSeg_ *first = &segs[0];
            const R2dSeg_ *last = &segs[seg_count - 1u];
            if (!r2d_emit_stroke_cap(&tb, phys_from_dip, first->x0, first->y0, -first->tx, -first->ty, hw,
                                     stroke->cap, max_scale, emit_aa_fringe) ||
                !r2d_emit_stroke_cap(&tb, phys_from_dip, last->x1, last->y1, last->tx, last->ty, hw,
                                     stroke->cap, max_scale, emit_aa_fringe)) {
                return tb.overflowed ? LNV_ERR_LIMIT_EXCEEDED : LNV_ERR_OUT_OF_MEMORY;
            }
        }
    }

    out_mesh->verts = tb.verts;
    out_mesh->tri_count = tb.tri_count;
    out_mesh->min_px = tb.min_px;
    out_mesh->min_py = tb.min_py;
    out_mesh->max_px = tb.max_px;
    out_mesh->max_py = tb.max_py;
    return LNV_OK;
}
