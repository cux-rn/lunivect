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
#define R2D_MAX_SUBPATHS LNV_CANVAS_MAX_PATH_POINTS
#define R2D_MAX_CONTOUR_VERTS 65536u
#define R2D_MAX_OUTPUT_TRIS LNV_R2D_MAX_PATH_TRIS
#define R2D_COARSER 5   /* a path that needs too many points or triangles is tried again, each time with a quarter of the precision */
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
    uint32_t curve_extra; /* interior vertices added by curve flattening (n > 1) */
    double tol_px;       /* of curves */
    bool no_memory;      /* why a push failed: otherwise there are too many */
} R2dPtBuf_;

typedef struct R2dSubBuf_ {
    LnvArena *arena;
    R2dSubpath_ *data;
    uint32_t count;
    uint32_t cap;
    bool no_memory;
} R2dSubBuf_;

typedef struct R2dTriBuf_ {
    LnvArena *arena;
    LnvR2dTessVert_ *verts;
    uint32_t tri_count;
    uint32_t tri_cap;
    float min_px, min_py, max_px, max_py;
    bool has_bounds;
    bool overflowed;
    double folded;            /* square pixels of triangles that have folded over */
    bool cover, thin;         /* if they do, the shape can be drawn by coverage, and should be (KI-2248) */
    double inv[4];            /* linear part of phys -> DIP for moved AA vertices (KI-2192) */
    double tx, ty;
    bool has_inv;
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
        if (nd == NULL) {
            b->no_memory = true;
            return false;
        }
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
        if (nd == NULL) {
            b->no_memory = true;
            return false;
        }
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

/* Compute DIP paint coordinates from the actual physical vertex position when AA offsets moved it (KI-2192). */
static LnvR2dTessVert_ r2d_fill_vert(const R2dTriBuf_ *tb, double px, double py, double fallback_dx, double fallback_dy, float cov)
{
    if (tb->has_inv) {
        double lx = px - tb->tx;
        double ly = py - tb->ty;
        return r2d_make_vert(px, py, tb->inv[0] * lx + tb->inv[2] * ly, tb->inv[1] * lx + tb->inv[3] * ly, cov);
    }
    return r2d_make_vert(px, py, fallback_dx, fallback_dy, cov);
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
    if (n > 1u) pb->curve_extra += n - 1u;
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
    if (n > 1u) pb->curve_extra += n - 1u;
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

static LnvResult r2d_flatten_verbs(LnvArena *arena, const LnvPathData *path, const LnvMat3 *mp, double tol_px,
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

static LnvResult r2d_flatten_path(LnvArena *arena, const LnvPathData *path, const LnvMat3 *mp, double tol_px,
                                  R2dPtBuf_ *pb, R2dSubBuf_ *sb)
{
    LnvResult res = r2d_flatten_verbs(arena, path, mp, tol_px, pb, sb);
    return res != LNV_OK && (pb->no_memory || sb->no_memory) ? LNV_ERR_OUT_OF_MEMORY : res;
}

static bool r2d_path_has_curves(const LnvPathData *path)
{
    uint32_t i;
    for (i = 0u; i < path->verb_count; ++i) {
        if (path->verbs[i] == LNV_PATH_QUAD_TO || path->verbs[i] == LNV_PATH_CUBIC_TO) return true;
    }
    return false;
}

/* KI-2233: O(N) in-place corridor simplification in physical pixels over runs of sub-pixel edges (<= 1 px).
 * Normal paths with all edges > 1 px are left untouched. Every dropped vertex is guaranteed to lie within
 * `tol_px` (0.04 px, well under 0.1 px) of its replacement segment, and direction reversals are preserved. */
#define R2D_MERGE_TOL_PX 0.04

static void r2d_simplify_subpaths(R2dPtBuf_ *pb, R2dSubBuf_ *sb, double tol_px)
{
    double tol2 = tol_px * tol_px;
    uint32_t si;
    for (si = 0u; si < sb->count; ++si) {
        R2dSubpath_ *sp = &sb->data[si];
        R2dPt_ *pts = pb->data + sp->first;
        uint32_t n = sp->count, out = 1u, k = 1u;
        R2dPt_ anchor;
        bool has_cone = false;
        double lox = 0.0, loy = 0.0, hix = 0.0, hiy = 0.0, rdx = 0.0, rdy = 0.0, max_proj = 0.0;
        if (n <= 4u) continue;
        {
            bool has_subpx = false;
            uint32_t e, edges = sp->closed ? n : n - 1u;
            for (e = 0u; e < edges; ++e) {
                const R2dPt_ *a = &pts[e], *b = &pts[e + 1u == n ? 0u : e + 1u];
                double dx = b->px - a->px, dy = b->py - a->py;
                if (dx * dx + dy * dy <= 1.0) { has_subpx = true; break; }
            }
            if (!has_subpx) continue;
        }
        anchor = pts[0];
        while (k < n) {
            double sdx = pts[k].px - pts[k - 1u].px;
            double sdy = pts[k].py - pts[k - 1u].py;
            double vx = pts[k].px - anchor.px;
            double vy = pts[k].py - anchor.py;
            double d2 = vx * vx + vy * vy;
            if (sdx * sdx + sdy * sdy > 1.0) {
                if (!r2d_pts_equal(pts[out - 1u], pts[k - 1u], 1e-12)) {
                    pts[out++] = pts[k - 1u];
                }
                anchor = pts[k];
                pts[out++] = anchor;
                has_cone = false;
                ++k;
                continue;
            }
            if (!has_cone) {
                if (d2 <= tol2) {
                    ++k;
                    continue;
                }
                {
                    double d = sqrt(d2), ux = vx / d, uy = vy / d;
                    double sa = tol_px / d, ca = sqrt(1.0 - sa * sa);
                    lox = ux * ca + uy * sa;
                    loy = uy * ca - ux * sa;
                    hix = ux * ca - uy * sa;
                    hiy = uy * ca + ux * sa;
                    rdx = ux;
                    rdy = uy;
                    max_proj = d;
                    has_cone = true;
                    ++k;
                    continue;
                }
            }
            {
                double proj = vx * rdx + vy * rdy;
                bool keep_prev = (proj < max_proj - tol_px) ||
                                 (lox * vy - loy * vx < 0.0) ||
                                 (vx * hiy - vy * hix < 0.0);
                if (!keep_prev && d2 > tol2) {
                    double d = sqrt(d2), ux = vx / d, uy = vy / d;
                    double sa = tol_px / d, ca = sqrt(1.0 - sa * sa);
                    double nlx = ux * ca + uy * sa, nly = uy * ca - ux * sa;
                    double nhx = ux * ca - uy * sa, nhy = uy * ca + ux * sa;
                    if (lox * nly - loy * nlx > 0.0) { lox = nlx; loy = nly; }
                    if (nhx * hiy - nhy * hix > 0.0) { hix = nhx; hiy = nhy; }
                    if (lox * hiy - loy * hix < 0.0) keep_prev = true;
                }
                if (keep_prev) {
                    anchor = pts[k - 1u];
                    pts[out++] = anchor;
                    has_cone = false;
                } else {
                    if (proj > max_proj) max_proj = proj;
                    ++k;
                }
            }
        }
        if (sp->closed && out >= 3u) {
            double cdx = pts[n - 1u].px - pts[0].px;
            double cdy = pts[n - 1u].py - pts[0].py;
            bool close_inside = (cdx * cdx + cdy * cdy <= tol2);
            if (!close_inside && cdx * cdx + cdy * cdy <= 1.0 && has_cone) {
                double vx = pts[0].px - anchor.px, vy = pts[0].py - anchor.py;
                double proj = vx * rdx + vy * rdy;
                if (proj >= max_proj - tol_px &&
                    lox * vy - loy * vx >= 0.0 &&
                    vx * hiy - vy * hix >= 0.0) {
                    close_inside = true;
                }
            }
            if (!close_inside && !r2d_pts_equal(pts[out - 1u], pts[n - 1u], 1e-12)) {
                pts[out++] = pts[n - 1u];
            }
        } else if (out == 1u || !r2d_pts_equal(pts[out - 1u], pts[n - 1u], 1e-12)) {
            pts[out++] = pts[n - 1u];
        }
        sp->count = out;
    }
}

static LnvResult r2d_flatten_out(LnvArena *arena, const LnvPathData *path, const LnvMat3 *phys_from_dip, double tol_px,
                                 bool simplify, LnvR2dFlatPath_ *out)
{
    R2dPtBuf_ pb;
    R2dSubBuf_ sb;
    bool has_curves = r2d_path_has_curves(path);
    uint32_t i, total_pts = 0u, dst = 0u;
    LnvResult res;
    for (i = 0u; ; ++i) {
        LnvArenaMark mark = lnv_arena_mark(arena);
        res = r2d_flatten_path(arena, path, phys_from_dip, tol_px, &pb, &sb);
        if (res != LNV_ERR_LIMIT_EXCEEDED || !has_curves || pb.curve_extra == 0u || i >= R2D_COARSER) break;
        lnv_arena_rewind(arena, mark);
        tol_px *= 4.0;
    }
    memset(out, 0, sizeof(*out));
    if (res != LNV_OK || sb.count == 0u) return res;
    if (simplify) r2d_simplify_subpaths(&pb, &sb, R2D_MERGE_TOL_PX);
    for (i = 0u; i < sb.count; ++i) total_pts += sb.data[i].count;
    out->points = (double (*)[2])lnv_arena_alloc(arena, (size_t)total_pts * sizeof(*out->points), LNV_R2D_ALIGNOF(double));
    out->contours = (LnvR2dFlatContour_ *)lnv_arena_alloc(arena, (size_t)sb.count * sizeof(LnvR2dFlatContour_),
                                                          LNV_R2D_ALIGNOF(LnvR2dFlatContour_));
    if (out->points == NULL || out->contours == NULL) return LNV_ERR_OUT_OF_MEMORY;
    for (i = 0u; i < sb.count; ++i) {
        uint32_t j;
        out->contours[i].first = dst;
        out->contours[i].count = sb.data[i].count;
        out->contours[i].closed = sb.data[i].closed;
        for (j = 0u; j < sb.data[i].count; ++j) {
            out->points[dst][0] = pb.data[sb.data[i].first + j].dx;
            out->points[dst][1] = pb.data[sb.data[i].first + j].dy;
            dst++;
        }
    }
    out->point_count = total_pts;
    out->contour_count = sb.count;
    return LNV_OK;
}

LnvResult lnv_r2d_path_flatten_(LnvArena *arena, const LnvPathData *path, const LnvMat3 *phys_from_dip, double tol_px,
                                LnvR2dFlatPath_ *out)
{
    return r2d_flatten_out(arena, path, phys_from_dip, tol_px, false, out);
}

LnvResult lnv_r2d_path_flatten_simplified_(LnvArena *arena, const LnvPathData *path, const LnvMat3 *phys_from_dip, double tol_px,
                                           LnvR2dFlatPath_ *out)
{
    return r2d_flatten_out(arena, path, phys_from_dip, tol_px, true, out);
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

/* `inset`: of the points half a pixel inside of the outline. */
static R2dEarNode_ *r2d_ring_from_pts(LnvArena *arena, const R2dPt_ *pts, uint32_t n, bool inset)
{
    R2dEarNode_ *nodes;
    size_t bytes = 0u;
    uint32_t i;
    if (n < 3u || lnv_mul_overflow_size((size_t)n, sizeof(R2dEarNode_), &bytes)) return NULL;
    nodes = (R2dEarNode_ *)lnv_arena_alloc(arena, bytes, LNV_R2D_ALIGNOF(R2dEarNode_));
    if (nodes == NULL) return NULL;
    for (i = 0u; i < n; ++i) {
        nodes[i].pt = pts[i];
        if (inset) {
            nodes[i].pt.px = pts[i].in_px;
            nodes[i].pt.py = pts[i].in_py;
        }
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

/* [KI-2247] Every bridge that ends in a vertex splits it into two nodes, each with a part of its angle. The next bridge to the same place has
 * to end in the one that has `p` in its part; in another one it would cross the bridges that are there. */
static R2dEarNode_ *r2d_node_towards(R2dEarNode_ *v, R2dPt_ p)
{
    R2dEarNode_ *best = v, *cur = v;
    double most = -1.0;
    do {
        if (cur->pt.px == v->pt.px && cur->pt.py == v->pt.py) {
            const double before = r2d_cross2(cur->prev->pt.px, cur->prev->pt.py, cur->pt.px, cur->pt.py, p.px, p.py);
            const double after = r2d_cross2(cur->pt.px, cur->pt.py, cur->next->pt.px, cur->next->pt.py, p.px, p.py);
            const double turn = r2d_cross2(cur->prev->pt.px, cur->prev->pt.py, cur->pt.px, cur->pt.py, cur->next->pt.px, cur->next->pt.py);
            const double inside = turn >= 0.0 ? fmin(before, after) : fmax(before, after);     /* > 0: in it, 0: at its edge */
            if (inside > most) {
                most = inside;
                best = cur;
            }
        }
        cur = cur->next;
    } while (cur != v);
    return best;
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
        return r2d_node_towards(best_node, hole_m->pt);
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
        return r2d_node_towards(visible, m_pt);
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
    LnvR2dTessVert_ va = r2d_fill_vert(tb, ax, ay, a.dx, a.dy, 1.0f);
    LnvR2dTessVert_ vb = r2d_fill_vert(tb, bx, by, b.dx, b.dy, 1.0f);
    LnvR2dTessVert_ vc = r2d_fill_vert(tb, cx, cy, c.dx, c.dy, 1.0f);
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
        if (area < 0.0) tb->folded -= 0.5 * area;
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

#define R2D_WASTED 524288u             /* looks for an ear all around a ring that has none: these, */
#define R2D_WASTED_EACH 4u             /* and as many for each point */

/* `gave_up` != NULL: it only takes ears, and sets this if there are none in what is left.
 *
 * An outline that does not cross itself always has an ear. In one that crosses itself thousands of times there is hardly any, and to go
 * around in vain for each point takes minutes (KI-2250). Its triangles are wrong in any case (RFC-0007 section 7): after `enough` of that the
 * points are taken as they come. */
static bool r2d_earclip_ring(R2dTriBuf_ *tb, R2dEarNode_ *ear, uint32_t count, bool use_inset, bool *gave_up)
{
    const uint64_t enough = R2D_WASTED + (uint64_t)count * R2D_WASTED_EACH;
    uint64_t wasted = 0u;
    bool any = false;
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
            if (gave_up != NULL && r2d_cross2(prev->pt.px, prev->pt.py, ear->pt.px, ear->pt.py, next->pt.px, next->pt.py) < -1e-6) *gave_up = true;
            return r2d_emit_interior_tri(tb, prev->pt, ear->pt, next->pt, use_inset);
        }

        if (any || (use_grid ? r2d_is_ear_grid(ear, &grid) : r2d_is_ear(ear))) {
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
                        if (use_inset) tb->folded += 0.5 * fabs(r2d_cross2(cp->pt.in_px, cp->pt.in_py, cur->pt.in_px, cur->pt.in_py, cn->pt.in_px, cn->pt.in_py));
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
                if (gave_up != NULL) {
                    *gave_up = true;
                    return true;
                }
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
                wasted += (uint64_t)count * 2u;
                any = wasted > enough;
                if (any) use_grid = false;
                count--;
                pass = 0u;
            }
        }
    }
    return true;
}

/* Of a ring with more points the triangles are not chosen again: that would take milliseconds. */
#define R2D_SECOND_LOOK 8192u

/* One ring of an outline and its holes: each hole, the rightmost first (Eberly), gets a bridge to what is there. NULL: no memory. */
static R2dEarNode_ *r2d_joined_ring(LnvArena *arena, const R2dContour_ *contours, uint32_t outer, const uint32_t *hole_ids, uint32_t hole_count, bool inset, uint32_t *out_count)
{
    R2dEarNode_ *ring = r2d_ring_from_pts(arena, contours[outer].pts, contours[outer].count, inset);
    R2dEarNode_ **right = hole_count == 0u ? NULL : (R2dEarNode_ **)lnv_arena_alloc(arena, (size_t)hole_count * sizeof(R2dEarNode_ *), LNV_R2D_ALIGNOF(R2dEarNode_ *));
    uint32_t h;
    if (ring == NULL || (hole_count != 0u && right == NULL)) return NULL;
    *out_count = contours[outer].count;
    for (h = 0u; h < hole_count; ++h) {
        const R2dContour_ *hole = &contours[hole_ids[h]];
        R2dEarNode_ *node = r2d_ring_from_pts(arena, hole->pts, hole->count, inset);
        uint32_t k = h;
        if (node == NULL) return NULL;
        node = r2d_find_rightmost(node);
        for (; k > 0u && right[k - 1u]->pt.px < node->pt.px; --k) right[k] = right[k - 1u];
        right[k] = node;
        *out_count += hole->count + 2u;
    }
    for (h = 0u; h < hole_count; ++h) {
        if (!r2d_splice_hole(arena, r2d_find_hole_bridge(ring, right[h]), right[h])) return NULL;
    }
    return ring;
}

/* The inside of a shape. With smooth edges, the triangles are chosen between the points of the outline and drawn between those half a pixel
 * inside. A triangle with less than a pixel of height, as between two holes with the same upper edge, may fold over by that, and is then in
 * the way of its neighbours: not to be seen, unless the paint is translucent (KI-2247). Then the triangles are chosen again, between the
 * points inside. Where a part of the shape is thinner than a pixel, these cross each other, and the first triangles stay. */
static bool r2d_fill_inside(R2dTriBuf_ *tb, const R2dContour_ *contours, uint32_t outer, const uint32_t *hole_ids, uint32_t hole_count, bool smooth)
{
    const uint32_t before = tb->tri_count;
    uint32_t count = 0u, first;
    bool gave_up = false;
    R2dEarNode_ *ring = r2d_joined_ring(tb->arena, contours, outer, hole_ids, hole_count, false, &count);
    tb->folded = 0.0;
    if (ring == NULL || !r2d_earclip_ring(tb, ring, count, smooth, NULL)) return false;
    tb->thin = tb->cover && tb->folded >= 0.25;
    if (tb->thin) return true;
    if (tb->folded < 1.0 || count > R2D_SECOND_LOOK) return true;
    first = tb->tri_count;
    ring = r2d_joined_ring(tb->arena, contours, outer, hole_ids, hole_count, true, &count);
    if (ring == NULL) return false;
    if (!r2d_earclip_ring(tb, ring, count, false, &gave_up)) {
        if (!tb->overflowed) return false;
        tb->overflowed = false;
        gave_up = true;
    }
    if (gave_up) {
        tb->tri_count = first;
        return true;
    }
    tb->tri_count = before + (tb->tri_count - first);
    memmove(&tb->verts[(size_t)before * 3u], &tb->verts[(size_t)first * 3u], (size_t)(tb->tri_count - before) * 3u * sizeof(tb->verts[0]));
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

/* tan(turn / 2) of a convex corner: how far along each of its edges the lines beside them meet, for lines one pixel away. 0: not convex. */
static double r2d_corner_reach(const R2dPt_ *pts, uint32_t n, uint32_t idx)
{
    const R2dPt_ *p = &pts[idx == 0u ? n - 1u : idx - 1u], *a = &pts[idx], *q = &pts[idx + 1u == n ? 0u : idx + 1u];
    const double ux = a->px - p->px, uy = a->py - p->py, vx = q->px - a->px, vy = q->py - a->py;
    const double turn = ux * vy - uy * vx, straight = hypot(ux, uy) * hypot(vx, vy) + ux * vx + uy * vy;
    if (!(turn > 0.0)) return 0.0;
    return turn < 1e6 * straight ? turn / straight : 1e6;
}

/* [KI-2246] At a convex corner of less than 90 degrees, r2d_vertex_aa_miter goes less far than to where the lines half a pixel inside of its
 * edges meet. With that alone the inner lines come closer to the edges all the way to such a corner, and the shape gets bolder towards it.
 * Here they are parallel, unless an edge is too short for the corners at both ends of it: then they share it. */
static void r2d_sharp_inset(const R2dPt_ *pts, uint32_t n, uint32_t idx, double inset_h, double *mx, double *my)
{
    const uint32_t prev = idx == 0u ? n - 1u : idx - 1u, next = idx + 1u == n ? 0u : idx + 1u;
    const double own = r2d_corner_reach(pts, n, idx), len = hypot(*mx, *my);
    const double ax = pts[prev].px - pts[idx].px, ay = pts[prev].py - pts[idx].py, bx = pts[next].px - pts[idx].px, by = pts[next].py - pts[idx].py;
    const double before = hypot(ax, ay), after = hypot(bx, by);
    double part = 1.0, x, y, to;
    if (!(own > 0.0 && before > 1e-9 && after > 1e-9)) return;
    part = fmin(part, before / (inset_h * (own + r2d_corner_reach(pts, n, prev))));
    part = fmin(part, after / (inset_h * (own + r2d_corner_reach(pts, n, next))));
    x = ax / before + bx / after;          /* into the corner: also where the two edges lie on each other, and *mx, *my are across them */
    y = ay / before + by / after;
    to = (len + part * (hypot(1.0, own) - len)) / hypot(x, y);
    *mx = -x * to;
    *my = -y * to;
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
        if (bevel && inset_h > 0.0) r2d_sharp_inset(c->pts, c->count, i, inset_h, &mx, &my);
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
            LnvR2dTessVert_ vai = r2d_fill_vert(tb, a->in_px, a->in_py, a->dx, a->dy, 1.0f);
            LnvR2dTessVert_ vbi = r2d_fill_vert(tb, b->in_px, b->in_py, b->dx, b->dy, 1.0f);
            LnvR2dTessVert_ vao = r2d_fill_vert(tb, aox, aoy, a->dx, a->dy, 0.0f);
            LnvR2dTessVert_ vbo = r2d_fill_vert(tb, box, boy, b->dx, b->dy, 0.0f);

            if (!r2d_tribuf_emit(tb, vai, vbi, vbo)) return false;
            if (!r2d_tribuf_emit(tb, vai, vbo, vao)) return false;

            if (abevel) {
                LnvR2dTessVert_ vpo = r2d_fill_vert(tb, a->px + 0.5 * apnx, a->py + 0.5 * apny, a->dx, a->dy, 0.0f);
                if (!r2d_tribuf_emit(tb, vai, vao, vpo)) return false;
            }
        }

        amx = bmx; amy = bmy; abevel = bbevel;
        apnx = bpnx; apny = bpny; acnx = bcnx; acny = bcny;
    }
    return true;
}

/* ---- Coverage of small and thin shapes ------------------------------------------------------- */

/* [KI-2248] The smooth edge of a mesh is a pixel wide. Where a shape, or a gap in it, is thinner than that, the edges of both sides lie over
 * each other, and what is a tenth of a pixel wide looks like three quarters of one. So a small shape, or one with such parts that is not
 * large, is drawn by the area that it has in each pixel, the pixels with the same area in one rectangle. That is right for every shape,
 * also one that crosses itself. */
#define R2D_COVER_ALWAYS 1024.0        /* square pixels around the shape: an icon of 32 x 32 */
#define R2D_COVER_THIN 65536.0
#define R2D_COVER_ROWS 16u             /* at a time */

typedef struct R2dRun_ {
    uint32_t x0, x1, y, cov;           /* y: its first row; cov: 1..255 */
} R2dRun_;

typedef struct R2dCover_ {
    R2dTriBuf_ *tb;
    double x, y;                       /* of the first pixel */
    double inv[6];                     /* from pixels to DIP */
} R2dCover_;

/* No NaN comes here, and the functions of the C library are calls into a DLL: they took a fifth of the time. */
static double r2d_min(double a, double b) { return a < b ? a : b; }
static double r2d_max(double a, double b) { return a > b ? a : b; }

/* What the edge has to its right in each pixel of `rows` rows, as differences along the row. */
static void r2d_cover_edge(float *acc, uint32_t stride, uint32_t rows, double x0, double y0, double x1, double y1)
{
    double sign = 1.0, slope, x;
    uint32_t row;
    if (y0 > y1) {
        double t = x0; x0 = x1; x1 = t;
        t = y0; y0 = y1; y1 = t;
        sign = -1.0;
    }
    if (y1 <= 0.0 || y0 >= (double)rows || y0 == y1) return;
    slope = (x1 - x0) / (y1 - y0);
    x = y0 < 0.0 ? x0 - y0 * slope : x0;
    y0 = r2d_max(y0, 0.0);
    y1 = r2d_min(y1, (double)rows);
    for (row = (uint32_t)y0; row < rows && (double)row < y1; ++row) {
        const double high = r2d_min((double)row + 1.0, y1) - r2d_max((double)row, y0), next = x + slope * high, most = (double)(stride - 2u);
        const double left = r2d_min(r2d_max(r2d_min(x, next), 0.0), most), right = r2d_min(r2d_max(r2d_max(x, next), 0.0), most);
        const uint32_t first = (uint32_t)left;
        const double d = sign * high;
        float *a = acc + (size_t)row * stride;
        if (right <= (double)first + 1.0) {
            const double part = d * (0.5 * (left + right) - (double)first);
            a[first] += (float)(d - part);
            a[first + 1u] += (float)part;
        } else {
            const double each = d / (right - left);
            double before = 0.0, at = left;    /* the area on the right side of the edge, in the pixels so far */
            uint32_t k;
            for (k = first; (double)k < right; ++k) {
                const double end = r2d_min((double)k + 1.0, right), wide = end - at;
                const double area = each * (wide * ((double)k + 1.0 - end) + 0.5 * wide * wide) + (at - left) * each;
                a[k] += (float)(area - before);
                before = area;
                at = end;
            }
            a[k] += (float)(d - before);
        }
        x = next;
    }
}

static bool r2d_cover_emit(const R2dCover_ *c, const R2dRun_ *run, uint32_t end)
{
    const double x[2] = {c->x + (double)run->x0, c->x + (double)run->x1}, y[2] = {c->y + (double)run->y, c->y + (double)end};
    LnvR2dTessVert_ v[4];
    uint32_t i;
    for (i = 0u; i < 4u; ++i) {
        const double px = x[i == 1u || i == 2u], py = y[i >= 2u];
        v[i] = r2d_make_vert(px, py, c->inv[0] * px + c->inv[2] * py + c->inv[4], c->inv[1] * px + c->inv[3] * py + c->inv[5], (float)run->cov / 255.0f);
    }
    return r2d_tribuf_emit(c->tb, v[0], v[1], v[2]) && r2d_tribuf_emit(c->tb, v[0], v[2], v[3]);
}

static LnvResult r2d_cover(R2dTriBuf_ *tb, const R2dPtBuf_ *pb, const R2dSubBuf_ *sb, LnvFillRule rule, const LnvMat3 *mp)
{
    const double det = (double)mp->m[0] * (double)mp->m[4] - (double)mp->m[1] * (double)mp->m[3];
    double max_x = -DBL_MAX, max_y = -DBL_MAX;
    uint32_t w, h, i, k, y, before = 0u;
    R2dRun_ *runs, *last;
    R2dCover_ c;
    float *acc;
    c.tb = tb;
    c.x = c.y = DBL_MAX;
    for (i = 0u; i < sb->count; ++i) {
        for (k = 0u; k < sb->data[i].count; ++k) {
            const R2dPt_ *p = &pb->data[sb->data[i].first + k];
            c.x = r2d_min(c.x, p->px);
            c.y = r2d_min(c.y, p->py);
            max_x = r2d_max(max_x, p->px);
            max_y = r2d_max(max_y, p->py);
        }
    }
    if (!(max_x > c.x) || !(max_y > c.y) || !(fabs(det) > 0.0)) return LNV_OK;
    c.x = floor(c.x);
    c.y = floor(c.y);
    w = (uint32_t)(ceil(max_x) - c.x);
    h = (uint32_t)(ceil(max_y) - c.y);
    c.inv[0] = (double)mp->m[4] / det;
    c.inv[1] = -(double)mp->m[1] / det;
    c.inv[2] = -(double)mp->m[3] / det;
    c.inv[3] = (double)mp->m[0] / det;
    c.inv[4] = -(c.inv[0] * (double)mp->m[6] + c.inv[2] * (double)mp->m[7]);
    c.inv[5] = -(c.inv[1] * (double)mp->m[6] + c.inv[3] * (double)mp->m[7]);
    acc = (float *)lnv_arena_alloc(tb->arena, ((size_t)w + 2u) * R2D_COVER_ROWS * sizeof(float), LNV_R2D_ALIGNOF(float));
    runs = (R2dRun_ *)lnv_arena_alloc(tb->arena, (size_t)w * 2u * sizeof(R2dRun_), LNV_R2D_ALIGNOF(R2dRun_));
    if (acc == NULL || runs == NULL) return LNV_ERR_OUT_OF_MEMORY;
    last = runs + w;
    for (y = 0u; y < h; ++y) {
        const uint32_t row = y % R2D_COVER_ROWS;
        const float *a = acc + (size_t)row * (w + 2u);
        uint32_t count = 0u, j = 0u, now = 0u;
        double sum = 0.0;
        R2dRun_ *swap;
        if (row == 0u) {
            memset(acc, 0, ((size_t)w + 2u) * R2D_COVER_ROWS * sizeof(float));
            for (i = 0u; i < sb->count; ++i) {
                const R2dPt_ *p = &pb->data[sb->data[i].first];
                const uint32_t n = sb->data[i].count;
                for (k = 0u; k < n; ++k) {
                    const R2dPt_ *q = &p[k + 1u == n ? 0u : k + 1u];
                    r2d_cover_edge(acc, w + 2u, R2D_COVER_ROWS, p[k].px - c.x, p[k].py - c.y - (double)y, q->px - c.x, q->py - c.y - (double)y);
                }
            }
        }
        for (k = 0u; k < w; ++k) {
            double cov;
            uint32_t level;
            while (k + 1u < w && a[k] == 0.0f && a[k + 1u] == 0.0f) k += 2u;    /* no edge here: it goes on as before */
            if (k == w) break;
            if (a[k] == 0.0f) continue;
            sum += (double)a[k];
            cov = fabs(sum);
            if (rule == LNV_FILL_EVEN_ODD) {
                cov = fmod(cov, 2.0);
                if (cov > 1.0) cov = 2.0 - cov;
            }
            level = (uint32_t)(r2d_min(cov, 1.0) * 255.0 + 0.5);
            if (level == now) continue;
            if (now != 0u) runs[count - 1u].x1 = k;
            if (level != 0u) {
                runs[count].x0 = k;
                runs[count].x1 = w;
                runs[count].y = y;
                runs[count++].cov = level;
            }
            now = level;
        }
        for (k = 0u; k < before; ++k) {        /* a run goes on, or ends above this row */
            while (j < count && runs[j].x0 < last[k].x0) ++j;
            if (j < count && runs[j].x0 == last[k].x0 && runs[j].x1 == last[k].x1 && runs[j].cov == last[k].cov) runs[j].y = last[k].y;
            else if (!r2d_cover_emit(&c, &last[k], y)) return tb->overflowed ? LNV_ERR_LIMIT_EXCEEDED : LNV_ERR_OUT_OF_MEMORY;
        }
        swap = last;
        last = runs;
        runs = swap;
        before = count;
    }
    for (k = 0u; k < before; ++k) {
        if (!r2d_cover_emit(&c, &last[k], h)) return tb->overflowed ? LNV_ERR_LIMIT_EXCEEDED : LNV_ERR_OUT_OF_MEMORY;
    }
    return LNV_OK;
}

static void r2d_give_mesh(const R2dTriBuf_ *tb, LnvR2dTessMesh_ *out_mesh)
{
    out_mesh->verts = tb->verts;
    out_mesh->tri_count = tb->tri_count;
    out_mesh->min_px = tb->min_px;
    out_mesh->min_py = tb->min_py;
    out_mesh->max_px = tb->max_px;
    out_mesh->max_py = tb->max_py;
}

static LnvResult r2d_cover_mesh(R2dTriBuf_ *tb, const R2dPtBuf_ *pb, const R2dSubBuf_ *sb, LnvFillRule rule, const LnvMat3 *mp, LnvR2dTessMesh_ *out_mesh)
{
    LnvResult res;
    tb->tri_count = 0u;
    tb->has_bounds = false;
    res = r2d_cover(tb, pb, sb, rule, mp);
    if (res == LNV_OK) r2d_give_mesh(tb, out_mesh);
    return res;
}

/* Square pixels of the box around a path. What says that an outline is small has to be right: the pixels of the box are gone through. */
static double r2d_box_area(const LnvPathData *path, const LnvMat3 *mp)
{
    double x0 = DBL_MAX, y0 = DBL_MAX, x1 = -DBL_MAX, y1 = -DBL_MAX;
    uint32_t i;
    for (i = 0u; i < path->verb_count; ++i) {      /* r2d_flatten_verbs begins at 0, 0 where there is no MOVE_TO */
        if (path->verbs[i] != LNV_PATH_MOVE_TO && path->verbs[i] != LNV_PATH_CLOSE && (i == 0u || path->verbs[i - 1u] == LNV_PATH_CLOSE)) {
            x0 = y0 = x1 = y1 = 0.0;
            break;
        }
    }
    for (i = 0u; i < path->point_count; ++i) {
        const double x = (double)path->points[i].x, y = (double)path->points[i].y;
        const double px = (double)mp->m[0] * x + (double)mp->m[3] * y, py = (double)mp->m[1] * x + (double)mp->m[4] * y;
        x0 = fmin(x0, px);
        x1 = fmax(x1, px);
        y0 = fmin(y0, py);
        y1 = fmax(y1, py);
    }
    return (x1 - x0 + 1.0) * (y1 - y0 + 1.0);
}

/* r2d_cover takes a step for each row that a line crosses, and looks at each line once for every R2D_COVER_ROWS rows. That is little for what
 * people draw. Thousands of lines that go up and down through a high shape are done sooner as triangles (KI-2250). */
static bool r2d_cover_pays(const R2dPtBuf_ *pb, const R2dSubBuf_ *sb)
{
    double steps = 0.0, lines = 0.0, y0 = DBL_MAX, y1 = -DBL_MAX;
    uint32_t i, k;
    for (i = 0u; i < sb->count; ++i) {
        const R2dPt_ *p = &pb->data[sb->data[i].first];
        const uint32_t n = sb->data[i].count;
        for (k = 0u; k < n; ++k) {
            steps += fabs(p[k + 1u == n ? 0u : k + 1u].py - p[k].py);
            y0 = r2d_min(y0, p[k].py);
            y1 = r2d_max(y1, p[k].py);
        }
        lines += (double)n;
    }
    return steps + lines * (y1 - y0) / (double)R2D_COVER_ROWS <= 131072.0 + 512.0 * lines;
}

/* A contour that is thinner than a pixel, or on average so thin that a part of it will be. */
static bool r2d_thin_contour(const R2dContour_ *c)
{
    double around = 0.0;
    uint32_t i;
    if (fmin(c->max_x - c->min_x, c->max_y - c->min_y) < 1.0) return true;
    for (i = 0u; i < c->count; ++i) {
        const R2dPt_ *p = &c->pts[i], *q = &c->pts[i + 1u == c->count ? 0u : i + 1u];
        around += hypot(q->px - p->px, q->py - p->py);
    }
    return 2.0 * c->abs_area < 1.25 * around;
}

/* ---- Public internal API: Fill tessellation -------------------------------------------------- */

static LnvResult r2d_tessellate_fill(LnvArena *arena, const LnvPathData *path, LnvFillRule rule,
                                        const LnvMat3 *phys_from_dip, bool emit_aa_fringe, bool by_coverage, double tol_px,
                                        bool *out_worth_retry, LnvR2dTessMesh_ *out_mesh)
{
    R2dPtBuf_ pb;
    R2dSubBuf_ sb;
    R2dTriBuf_ tb;
    R2dContour_ *contours = NULL;
    uint32_t c_count = 0u, i, j;
    double scale_x, scale_y, around;
    LnvResult res;

    memset(out_mesh, 0, sizeof(*out_mesh));
    if (out_worth_retry != NULL) *out_worth_retry = false;
    if (arena == NULL || path == NULL || phys_from_dip == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (rule != LNV_FILL_NONZERO && rule != LNV_FILL_EVEN_ODD) return LNV_ERR_INVALID_ARGUMENT;
    if (path->verb_count == 0u || path->point_count == 0u) return LNV_OK;

    scale_x = hypot((double)phys_from_dip->m[0], (double)phys_from_dip->m[1]);
    scale_y = hypot((double)phys_from_dip->m[3], (double)phys_from_dip->m[4]);
    if (!isfinite(scale_x) || !isfinite(scale_y) || (scale_x < 1e-9 && scale_y < 1e-9)) {
        return LNV_OK;
    }

    memset(&tb, 0, sizeof(tb));
    tb.arena = arena;
    if (emit_aa_fringe) {
        double det = (double)phys_from_dip->m[0] * (double)phys_from_dip->m[4] -
                     (double)phys_from_dip->m[1] * (double)phys_from_dip->m[3];
        if (isfinite(det) && fabs(det) > 0.0) {
            double i0 = (double)phys_from_dip->m[4] / det;
            double i1 = -(double)phys_from_dip->m[1] / det;
            double i2 = -(double)phys_from_dip->m[3] / det;
            double i3 = (double)phys_from_dip->m[0] / det;
            if (isfinite(i0) && isfinite(i1) && isfinite(i2) && isfinite(i3)) {
                tb.inv[0] = i0;
                tb.inv[1] = i1;
                tb.inv[2] = i2;
                tb.inv[3] = i3;
                tb.tx = (double)phys_from_dip->m[6];
                tb.ty = (double)phys_from_dip->m[7];
                tb.has_inv = true;
            }
        }
    }
    around = by_coverage ? r2d_box_area(path, phys_from_dip) : DBL_MAX;
    tb.cover = around <= R2D_COVER_THIN;
    tb.thin = around <= R2D_COVER_ALWAYS;
    res = r2d_flatten_path(arena, path, phys_from_dip, tb.thin ? 0.4 * tol_px : tol_px, &pb, &sb);
    if (res != LNV_OK) {
        if (res == LNV_ERR_LIMIT_EXCEEDED && out_worth_retry != NULL) *out_worth_retry = (pb.curve_extra > 0u);
        return res;
    }
    if (sb.count == 0u) return LNV_OK;
    r2d_simplify_subpaths(&pb, &sb, tb.thin ? 0.01 : R2D_MERGE_TOL_PX);
    if (tb.cover && !r2d_cover_pays(&pb, &sb)) tb.cover = tb.thin = false;
    if (tb.thin) {
        res = r2d_cover_mesh(&tb, &pb, &sb, rule, phys_from_dip, out_mesh);
        if (res == LNV_ERR_LIMIT_EXCEEDED && out_worth_retry != NULL) *out_worth_retry = (pb.curve_extra > 0u);
        return res;
    }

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
    for (i = 0u; i < c_count && tb.cover && !tb.thin; ++i) tb.thin = r2d_thin_contour(&contours[i]);
    if (tb.thin) return r2d_cover_mesh(&tb, &pb, &sb, rule, phys_from_dip, out_mesh);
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

    /* For each OUTER contour, gather its direct holes, bridge rightmost-first, ear-clip, and emit AA fringe. */
    for (i = 0u; i < c_count; ++i) {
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
        }

        if (!r2d_fill_inside(&tb, contours, i, hole_ids, hole_count, emit_aa_fringe)) {
            if (tb.overflowed && out_worth_retry != NULL) *out_worth_retry = (pb.curve_extra > 0u);
            return tb.overflowed ? LNV_ERR_LIMIT_EXCEEDED : LNV_ERR_OUT_OF_MEMORY;
        }
        if (tb.thin) {                 /* once more: some contours have been turned around, which matters here */
            res = r2d_flatten_path(arena, path, phys_from_dip, tol_px, &pb, &sb);
            if (res == LNV_OK) {
                r2d_simplify_subpaths(&pb, &sb, 0.01);
                res = r2d_cover_mesh(&tb, &pb, &sb, rule, phys_from_dip, out_mesh);
            }
            if (res == LNV_ERR_LIMIT_EXCEEDED && out_worth_retry != NULL) *out_worth_retry = (pb.curve_extra > 0u);
            return res;
        }

        if (emit_aa_fringe) {
            if (!r2d_emit_aa_fringe_contour(&tb, contours[i].pts, contours[i].count)) {
                if (tb.overflowed && out_worth_retry != NULL) *out_worth_retry = (pb.curve_extra > 0u);
                return tb.overflowed ? LNV_ERR_LIMIT_EXCEEDED : LNV_ERR_OUT_OF_MEMORY;
            }
            for (h = 0u; h < hole_count; ++h) {
                R2dContour_ *hc = &contours[hole_ids[h]];
                if (!r2d_emit_aa_fringe_contour(&tb, hc->pts, hc->count)) {
                    if (tb.overflowed && out_worth_retry != NULL) *out_worth_retry = (pb.curve_extra > 0u);
                    return tb.overflowed ? LNV_ERR_LIMIT_EXCEEDED : LNV_ERR_OUT_OF_MEMORY;
                }
            }
        }
    }

    r2d_give_mesh(&tb, out_mesh);
    return LNV_OK;
}

static LnvResult r2d_fill_mesh(LnvArena *arena, const LnvPathData *path, LnvFillRule rule, const LnvMat3 *phys_from_dip, bool emit_aa_fringe, bool by_coverage, LnvR2dTessMesh_ *out_mesh)
{
    double tol_px = R2D_FLAT_TOL_PX;
    bool has_curves = path != NULL && r2d_path_has_curves(path);
    uint32_t i;
    LnvResult res;
    for (i = 0u; ; ++i) {
        LnvArenaMark mark = lnv_arena_mark(arena);
        bool worth_retry = false;
        res = r2d_tessellate_fill(arena, path, rule, phys_from_dip, emit_aa_fringe, by_coverage, tol_px, &worth_retry, out_mesh);
        if (res != LNV_ERR_LIMIT_EXCEEDED || !has_curves || !worth_retry || i >= R2D_COARSER) {
            if (res != LNV_OK) lnv_arena_rewind(arena, mark);
            break;
        }
        lnv_arena_rewind(arena, mark);
        tol_px *= 4.0;
    }
    return res;
}

LnvResult lnv_r2d_path_tessellate_fill_(LnvArena *arena, const LnvPathData *path, LnvFillRule rule,
                                        const LnvMat3 *phys_from_dip, bool emit_aa_fringe,
                                        LnvR2dTessMesh_ *out_mesh)
{
    return r2d_fill_mesh(arena, path, rule, phys_from_dip, emit_aa_fringe, false, out_mesh);
}

LnvResult lnv_r2d_path_fill_here_(LnvArena *arena, const LnvPathData *path, LnvFillRule rule, const LnvMat3 *phys_from_dip, LnvR2dTessMesh_ *out_mesh)
{
    const LnvArenaMark mark = lnv_arena_mark(arena);
    const LnvResult res = r2d_fill_mesh(arena, path, rule, phys_from_dip, true, true, out_mesh);
    if (res == LNV_OK && out_mesh->tri_count != 0u) {   /* a frame keeps the mesh, but not what it was made with */
        const size_t bytes = (size_t)out_mesh->tri_count * 3u * sizeof(LnvR2dTessVert_);
        LnvR2dTessVert_ *kept;
        lnv_arena_rewind(arena, mark);
        kept = (LnvR2dTessVert_ *)lnv_arena_alloc(arena, bytes, LNV_R2D_ALIGNOF(LnvR2dTessVert_));    /* it fits at least where it is */
        if (kept == NULL) return LNV_ERR_OUT_OF_MEMORY;
        memmove(kept, out_mesh->verts, bytes);
        out_mesh->verts = kept;
    }
    return res;
}

/* ---- Stage 5: Path stroke expansion (caps, joins, miter_limit, non-overlapping bends) -------- */

/* All of it in physical pixels. An edge of the stroke is two lines: `in`, half a pixel inside of the outline, where the coverage begins
 * to fall, and `out`, half a pixel outside, where it is 0. Widths, joins and caps are those of the outline, which lies between them. */
#define R2D_LINE_IN  0
#define R2D_LINE_OUT 1

typedef struct R2dSeg_ {
    double p[2][2];           /* start and end */
    double t[2], n[2];        /* unit tangent, and unit normal on the left side */
    double dt[2];             /* unit tangent in DIP */
    double len;
    double h;                 /* outline half-width along n in physical pixels */
    double dist[2];           /* of the two lines from the middle */
    double at[2][2][2][2];    /* corners: [start, end][left, right][in, out], from the start or the end */
    float cov;                /* less than 1 if the line is thinner than a pixel */
    bool mid_split[2];        /* true when the end meets a fan at p[end] so body splits that edge at mid (KI-2236) */
} R2dSeg_;

typedef struct R2dStroke_ {
    R2dTriBuf_ tb;
    const LnvMat3 *mp;
    double inv[4];            /* linear part of the way back to DIP */
    double hw;                /* half of the width in DIP */
    double half_px;           /* 0.5, or 0 without smooth edges */
    double max_scale;
    double miter_limit;
    LnvStrokeJoin join;
} R2dStroke_;

static double r2d_dot2(const double a[2], const double b[2]) { return a[0] * b[0] + a[1] * b[1]; }

/* A direction or an offset from DIP to pixels. */
static void r2d_stroke_map(const R2dStroke_ *k, double dx, double dy, double out[2])
{
    out[0] = (double)k->mp->m[0] * dx + (double)k->mp->m[3] * dy;
    out[1] = (double)k->mp->m[1] * dx + (double)k->mp->m[4] * dy;
}

/* The unit normal of a line with direction `d`, on the side of `towards`. */
static void r2d_stroke_normal(const double d[2], const double towards[2], double out[2])
{
    double len = hypot(d[0], d[1]);
    out[0] = d[1] / len;
    out[1] = -d[0] / len;
    if (r2d_dot2(out, towards) < 0.0) {
        out[0] = -out[0];
        out[1] = -out[1];
    }
}

/* Distances of the two lines of an edge from the middle, if the outline is at `h`. The inner one stops at the middle. */
static void r2d_stroke_lines(const R2dStroke_ *k, double h, double dist[2])
{
    dist[R2D_LINE_IN] = h > k->half_px ? h - k->half_px : 0.0;
    dist[R2D_LINE_OUT] = dist[R2D_LINE_IN] + 2.0 * k->half_px;
}

/* Where the lines with the unit normals a and b, at the distances da and db, cross. False if they are parallel but for rounding, as
 * where a line goes back on itself: they would cross 1e16 pixels away, on either side. */
static bool r2d_stroke_cross(const double a[2], double da, const double b[2], double db, double out[2])
{
    double det = a[0] * b[1] - a[1] * b[0];
    if (!(fabs(det) > 1e-9)) return false;
    out[0] = (da * b[1] - db * a[1]) / det;
    out[1] = (db * a[0] - da * b[0]) / det;
    return isfinite(out[0]) && isfinite(out[1]);
}

static LnvR2dTessVert_ r2d_stroke_vert(const R2dStroke_ *k, const double c[2], const double q[2], float cov)
{
    double x = c[0] + q[0], y = c[1] + q[1];
    double lx = x - (double)k->mp->m[6], ly = y - (double)k->mp->m[7];
    return r2d_make_vert(x, y, k->inv[0] * lx + k->inv[2] * ly, k->inv[1] * lx + k->inv[3] * ly, cov);
}

static bool r2d_stroke_tri(R2dStroke_ *k, LnvR2dTessVert_ a, LnvR2dTessVert_ b, LnvR2dTessVert_ c)
{
    double area = ((double)b.px - (double)a.px) * ((double)c.py - (double)a.py) - ((double)b.py - (double)a.py) * ((double)c.px - (double)a.px);
    if (!(fabs(area) > 1e-12)) return true;
    return area > 0.0 ? r2d_tribuf_emit(&k->tb, a, b, c) : r2d_tribuf_emit(&k->tb, a, c, b);
}

/* From the inner line, a to b, to the outer one. */
static bool r2d_stroke_fringe(R2dStroke_ *k, LnvR2dTessVert_ a, LnvR2dTessVert_ b, LnvR2dTessVert_ b_out, LnvR2dTessVert_ a_out)
{
    return r2d_stroke_tri(k, a, b, b_out) && r2d_stroke_tri(k, a, b_out, a_out);
}

/* A sector around c: angles in DIP, where it is a circle. When `at_start`/`at_end` are given, use those exact
 * inner/outer corner offsets at i == 0 and i == steps so the fan shares vertices bit-identically with the segment. */
static bool r2d_stroke_fan(R2dStroke_ *k, const double c[2], double a0, double sweep, float cov,
                           double (*at_start)[2], double (*at_end)[2])
{
    static const double zero[2] = {0.0, 0.0};
    double r_px = k->hw * k->max_scale;
    double chord_ang = (r_px > R2D_FLAT_TOL_PX) ? (2.0 * acos(1.0 - R2D_FLAT_TOL_PX / r_px)) : LNV_R2D_PI;
    LnvR2dTessVert_ mid = r2d_stroke_vert(k, c, zero, cov), prev_in = mid, prev_out = mid;
    uint32_t steps = 2u, i;

    if (isfinite(chord_ang) && chord_ang > 1e-4) {
        double nf = ceil(fabs(sweep) / chord_ang);
        if (nf > 2.0) steps = nf > 32.0 ? 32u : (uint32_t)nf;
    }
    for (i = 0u; i <= steps; ++i) {
        LnvR2dTessVert_ in, out;
        if (i == 0u && at_start != NULL) {
            in = r2d_stroke_vert(k, c, at_start[R2D_LINE_IN], cov);
            out = r2d_stroke_vert(k, c, at_start[R2D_LINE_OUT], 0.0f);
        } else if (i == steps && at_end != NULL) {
            in = r2d_stroke_vert(k, c, at_end[R2D_LINE_IN], cov);
            out = r2d_stroke_vert(k, c, at_end[R2D_LINE_OUT], 0.0f);
        } else {
            double ang = a0 + sweep * ((double)i / (double)steps);
            double b[2], along[2], n[2], h, q[2];
            r2d_stroke_map(k, cos(ang) * k->hw, sin(ang) * k->hw, b);
            r2d_stroke_map(k, -sin(ang), cos(ang), along);
            r2d_stroke_normal(along, b, n);
            h = fmin(r2d_dot2(b, n), k->half_px);
            q[0] = b[0] - h * n[0];
            q[1] = b[1] - h * n[1];
            in = r2d_stroke_vert(k, c, q, cov);
            q[0] += 2.0 * k->half_px * n[0];
            q[1] += 2.0 * k->half_px * n[1];
            out = r2d_stroke_vert(k, c, q, 0.0f);
        }
        if (i > 0u && (!r2d_stroke_tri(k, mid, prev_in, in) || !r2d_stroke_fringe(k, prev_in, in, out, prev_out))) return false;
        prev_in = in;
        prev_out = out;
    }
    return true;
}

static void r2d_stroke_seg(const R2dStroke_ *k, const R2dPt_ *a, const R2dPt_ *b, double tx, double ty, R2dSeg_ *s)
{
    double along[2], over[2], h;
    int end, side, line;
    s->p[0][0] = a->px; s->p[0][1] = a->py;
    s->p[1][0] = b->px; s->p[1][1] = b->py;
    s->dt[0] = tx;
    s->dt[1] = ty;
    r2d_stroke_map(k, tx, ty, along);
    r2d_stroke_map(k, -ty * k->hw, tx * k->hw, over);
    h = hypot(along[0], along[1]);
    s->t[0] = along[0] / h;
    s->t[1] = along[1] / h;
    r2d_stroke_normal(along, over, s->n);
    s->len = hypot(b->px - a->px, b->py - a->py);
    h = r2d_dot2(over, s->n);
    s->h = h;
    r2d_stroke_lines(k, h, s->dist);
    s->cov = 2.0 * h < 2.0 * k->half_px ? (float)(2.0 * h) : 1.0f;
    s->mid_split[0] = false;
    s->mid_split[1] = false;
    for (line = 0; line < 2; ++line) {   /* cut straight across, in DIP */
        for (side = 0; side < 2; ++side) {
            double sign = side == 0 ? 1.0 : -1.0;
            for (end = 0; end < 2; ++end) {
                s->at[end][side][line][0] = sign * (over[0] + (s->dist[line] - h) * s->n[0]);
                s->at[end][side][line][1] = sign * (over[1] + (s->dist[line] - h) * s->n[1]);
            }
        }
    }
}

static bool r2d_stroke_in_segs(R2dSeg_ *const s[2], const double q[2], double pad)
{
    double a = -r2d_dot2(q, s[0]->t), b = r2d_dot2(q, s[1]->t);
    return a >= -pad && a < 0.95 * s[0]->len && b >= -pad && b < 0.95 * s[1]->len;
}

static double r2d_stroke_out_off_(double off, double half_px)
{
    if (off > 2.0 * half_px) return 2.0 * half_px;
    if (off < 0.0) return 0.0;
    return off;
}

/* Intersects segment edge (n0, d0, h0) with bevel/cap edge (n1, d1, h1) around geometric corner `g`.
 * Preserves exact pre-KI-2235 intersections when both stay within `max_aa` of `g`; otherwise bounds
 * the outer AA vertices near `g` and bridges them with one triangle (KI-2235). */
static bool r2d_stroke_corner_(R2dStroke_ *k, const double c[2], const double g[2], float cov,
                               const double n0[2], const double d0[2], double h0,
                               const double n1[2], const double d1[2], double h1,
                               const R2dSeg_ *len_seg, double max_aa,
                               double at_in[2], double at_out[2],
                               LnvR2dTessVert_ *out_in, LnvR2dTessVert_ *out_out)
{
    double q_in[2], q_out[2];
    bool has_in = r2d_stroke_cross(n0, d0[R2D_LINE_IN], n1, d1[R2D_LINE_IN], q_in);
    bool has_out = r2d_stroke_cross(n0, d0[R2D_LINE_OUT], n1, d1[R2D_LINE_OUT], q_out);
    bool far_in = has_in && hypot(q_in[0] - g[0], q_in[1] - g[1]) > max_aa;
    bool far_out = has_out && hypot(q_out[0] - g[0], q_out[1] - g[1]) > max_aa;

    if (!far_in && !far_out) {
        if (has_in && (len_seg == NULL || fabs(r2d_dot2(q_in, len_seg->t)) < 0.95 * len_seg->len + 1.0)) {
            memcpy(at_in, q_in, sizeof(q_in));
        }
        if (has_out && (len_seg == NULL || fabs(r2d_dot2(q_out, len_seg->t)) < 0.95 * len_seg->len + 1.0)) {
            memcpy(at_out, q_out, sizeof(q_out));
        }
        *out_in = r2d_stroke_vert(k, c, at_in, cov);
        *out_out = r2d_stroke_vert(k, c, at_out, 0.0f);
        return true;
    }
    {
        double off0 = r2d_stroke_out_off_(d0[R2D_LINE_OUT] - h0, k->half_px);
        double off1 = r2d_stroke_out_off_(d1[R2D_LINE_OUT] - h1, k->half_px);
        double edge1_out[2];
        LnvR2dTessVert_ seg_out;
        if (has_in && !far_in && (len_seg == NULL || fabs(r2d_dot2(q_in, len_seg->t)) < 0.95 * len_seg->len + 1.0)) {
            memcpy(at_in, q_in, sizeof(q_in));
        } else if (far_in && len_seg == NULL) {
            double sc = max_aa / hypot(q_in[0] - g[0], q_in[1] - g[1]);
            at_in[0] = g[0] + (q_in[0] - g[0]) * sc;
            at_in[1] = g[1] + (q_in[1] - g[1]) * sc;
        }
        if (len_seg == NULL) {
            at_out[0] = g[0] + off0 * n0[0];
            at_out[1] = g[1] + off0 * n0[1];
        }
        edge1_out[0] = g[0] + off1 * n1[0];
        edge1_out[1] = g[1] + off1 * n1[1];
        *out_in = r2d_stroke_vert(k, c, at_in, cov);
        *out_out = r2d_stroke_vert(k, c, edge1_out, 0.0f);
        seg_out = r2d_stroke_vert(k, c, at_out, 0.0f);
        return k->half_px <= 0.0 || r2d_stroke_tri(k, *out_in, seg_out, *out_out);
    }
}

/* Moves the corners between s[0] and s[1] on one side to where their lines meet; `limited`: only if neither of the two is too short
 * for that. Scales the allowed outer AA corner offset by the DIP miter ratio so uniform scales match pre-KI-2235 bit-for-bit,
 * while clamping extreme anisotropic scale overshoot (KI-2235). */
static bool r2d_stroke_meet(R2dStroke_ *k, R2dSeg_ *const s[2], int side, bool limited, bool *out_met)
{
    double sign = side == 0 ? 1.0 : -1.0, n[2][2], g[2], q_in[2], q_out[2];
    double dot = r2d_dot2(s[0]->dt, s[1]->dt);
    double m = sqrt(2.0 / fmax(1.0 + dot, 1e-12));
    double max_aa;
    bool has_g, ok_in, ok_out;
    int i;
    if (m > fmax(k->miter_limit, 1.0)) m = fmax(k->miter_limit, 1.0);
    max_aa = 2.8 * k->half_px * m + 1e-6;
    *out_met = false;
    for (i = 0; i < 2; ++i) {
        n[i][0] = sign * s[i]->n[0];
        n[i][1] = sign * s[i]->n[1];
    }
    has_g = r2d_stroke_cross(n[0], s[0]->h, n[1], s[1]->h, g);
    if (!has_g) return true;
    if (limited) {
        /* Inner side of a bend: both IN and OUT must stay between the two segments (not past the corner). */
        ok_in = r2d_stroke_cross(n[0], s[0]->dist[R2D_LINE_IN], n[1], s[1]->dist[R2D_LINE_IN], q_in) &&
                r2d_stroke_in_segs(s, q_in, max_aa);
        if (!ok_in) return true;
        for (i = 0; i < 2; ++i) memcpy(s[i]->at[1 - i][side][R2D_LINE_IN], q_in, sizeof(q_in));
        *out_met = true;
        if (r2d_stroke_cross(n[0], s[0]->dist[R2D_LINE_OUT], n[1], s[1]->dist[R2D_LINE_OUT], q_out) &&
            r2d_stroke_in_segs(s, q_out, max_aa)) {
            for (i = 0; i < 2; ++i) memcpy(s[i]->at[1 - i][side][R2D_LINE_OUT], q_out, sizeof(q_out));
        }
        return true;
    }
    /* Outer side of a MITER join: scale-matched limit preserves uniform miters while clamping anisotropic overshoot. */
    ok_in = r2d_stroke_cross(n[0], s[0]->dist[R2D_LINE_IN], n[1], s[1]->dist[R2D_LINE_IN], q_in) &&
            hypot(q_in[0] - g[0], q_in[1] - g[1]) <= fmin(s[0]->len, s[1]->len) + max_aa;
    ok_out = ok_in &&
             r2d_stroke_cross(n[0], s[0]->dist[R2D_LINE_OUT], n[1], s[1]->dist[R2D_LINE_OUT], q_out) &&
             hypot(q_out[0] - g[0], q_out[1] - g[1]) <= max_aa;
    if (ok_in && ok_out) {
        for (i = 0; i < 2; ++i) {
            memcpy(s[i]->at[1 - i][side][R2D_LINE_IN], q_in, sizeof(q_in));
            memcpy(s[i]->at[1 - i][side][R2D_LINE_OUT], q_out, sizeof(q_out));
        }
        *out_met = true;
        return true;
    }
    {
        const double *pin = ok_in ? q_in : g;
        double pout[2][2];
        for (i = 0; i < 2; ++i) {
            double out_off = r2d_stroke_out_off_(s[i]->dist[R2D_LINE_OUT] - s[i]->h, k->half_px);
            pout[i][0] = g[0] + out_off * n[i][0];
            pout[i][1] = g[1] + out_off * n[i][1];
            memcpy(s[i]->at[1 - i][side][R2D_LINE_IN], pin, sizeof(g));
            memcpy(s[i]->at[1 - i][side][R2D_LINE_OUT], pout[i], sizeof(g));
        }
        *out_met = true;
        if (k->half_px > 0.0) {
            LnvR2dTessVert_ vi = r2d_stroke_vert(k, s[0]->p[1], pin, s[0]->cov);
            LnvR2dTessVert_ v0 = r2d_stroke_vert(k, s[0]->p[1], pout[0], 0.0f);
            LnvR2dTessVert_ v1 = r2d_stroke_vert(k, s[0]->p[1], pout[1], 0.0f);
            if (!r2d_stroke_tri(k, vi, v0, v1)) return false;
        }
    }
    return true;
}

/* Moves the corners between s0 and s1 to where their edges meet and fills what is open between them. */
static bool r2d_stroke_join(R2dStroke_ *k, R2dSeg_ *s0, R2dSeg_ *s1)
{
    static const double zero[2] = {0.0, 0.0};
    R2dSeg_ *s[2];
    const double *c = s0->p[1];
    double turn = s0->dt[0] * s1->dt[1] - s0->dt[1] * s1->dt[0]; /* > 0: bends towards the left side */
    double dot = r2d_dot2(s0->dt, s1->dt), sign = turn >= 0.0 ? -1.0 : 1.0;
    int outer = turn >= 0.0 ? 1 : 0, inner = 1 - outer, i;
    LnvR2dTessVert_ mid, v[2][2];
    bool cut = false;

    if (fabs(turn) < 1e-6 && dot > 0.0) return true; /* straight continuation */
    s[0] = s0; /* its end, at[1], is here */
    s[1] = s1; /* and the start of this one, at[0] */
    /* Inside of the bend the two are cut where they meet, so that nothing is covered twice, unless one is too short for that. */
    if (!r2d_stroke_meet(k, s, inner, true, &cut)) return false;
    mid = r2d_stroke_vert(k, c, zero, s0->cov);
    if (k->join == LNV_STROKE_JOIN_ROUND) {
        double a0 = atan2(sign * s0->dt[0], -sign * s0->dt[1]);
        double sw = atan2(sign * s1->dt[0], -sign * s1->dt[1]) - a0;
        if (turn >= 0.0) {
            if (sw < 0.0) sw += (double)LNV_R2D_TWO_PI;
            if (sw > (double)LNV_R2D_PI + 1e-5) sw -= (double)LNV_R2D_TWO_PI;
        } else {
            if (sw > 0.0) sw -= (double)LNV_R2D_TWO_PI;
            if (sw < -(double)LNV_R2D_PI - 1e-5) sw += (double)LNV_R2D_TWO_PI;
        }
        if (!r2d_stroke_fan(k, c, a0, sw, s0->cov, s0->at[1][outer], s1->at[0][outer])) return false;
        if (!cut) {
            s0->mid_split[1] = true;
            s1->mid_split[0] = true;
        }
    } else if (k->join == LNV_STROKE_JOIN_MITER && k->miter_limit >= 1.0 && fabs(turn) >= 1e-6 &&
               2.0 <= k->miter_limit * k->miter_limit * (1.0 + dot)) {
        bool outer_met = false;
        if (!r2d_stroke_meet(k, s, outer, false, &outer_met)) return false;
        if (cut) return true; /* they end in the same line, through the middle */
    } else { /* BEVEL, or beyond the miter limit: an edge between the corners of the outline */
        double b[2][2], edge[2], n[2], dist[2], h_bev;
        double cos_half = sqrt(fmax(0.5 * (1.0 + dot), 1e-12));
        double max_aa = fmin(4.0, 2.8 * k->half_px / cos_half) + 1e-6;
        for (i = 0; i < 2; ++i) r2d_stroke_map(k, -sign * s[i]->dt[1] * k->hw, sign * s[i]->dt[0] * k->hw, b[i]);
        edge[0] = b[1][0] - b[0][0];
        edge[1] = b[1][1] - b[0][1];
        r2d_stroke_normal(edge, s0->t, n); /* s0 runs towards it */
        h_bev = r2d_dot2(b[0], n);
        r2d_stroke_lines(k, h_bev, dist);
        for (i = 0; i < 2; ++i) {
            double side[2];
            side[0] = sign * s[i]->n[0];
            side[1] = sign * s[i]->n[1];
            if (!r2d_stroke_corner_(k, c, b[i], s[i]->cov, side, s[i]->dist, s[i]->h, n, dist, h_bev,
                                    s[i], max_aa, s[i]->at[1 - i][outer][R2D_LINE_IN],
                                    s[i]->at[1 - i][outer][R2D_LINE_OUT],
                                    &v[i][R2D_LINE_IN], &v[i][R2D_LINE_OUT])) {
                return false;
            }
        }
        if (!r2d_stroke_tri(k, mid, v[0][R2D_LINE_IN], v[1][R2D_LINE_IN]) ||
            !r2d_stroke_fringe(k, v[0][R2D_LINE_IN], v[1][R2D_LINE_IN], v[1][R2D_LINE_OUT], v[0][R2D_LINE_OUT])) {
            return false;
        }
    }
    /* From the middle to the ends of both, which no longer pass through it. */
    for (i = 0; i < 2; ++i) {
        LnvR2dTessVert_ x = r2d_stroke_vert(k, c, s[i]->at[1 - i][inner][R2D_LINE_IN], s[i]->cov);
        LnvR2dTessVert_ y = r2d_stroke_vert(k, c, s[i]->at[1 - i][outer][R2D_LINE_IN], s[i]->cov);
        if (!r2d_stroke_tri(k, mid, x, y)) return false;
    }
    return true;
}

/* The start (end = 0) or the end of an open line. `alone`: the other end of this segment has a cap, too. */
static bool r2d_stroke_cap(R2dStroke_ *k, R2dSeg_ *s, int end, LnvStrokeCap cap, bool alone)
{
    double sign = end == 1 ? 1.0 : -1.0;
    double dx = sign * s->dt[0], dy = sign * s->dt[1];
    double over[2], over_hw[2], out[2], n[2], dist[2], reach, extent;
    double max_aa = 3.2 * k->half_px + 1e-6;
    LnvR2dTessVert_ v[2][2];
    int side;

    if (cap == LNV_STROKE_CAP_ROUND) {
        s->mid_split[end] = true;
        return r2d_stroke_fan(k, s->p[end], atan2(dx, -dy), -(double)LNV_R2D_PI, s->cov,
                              s->at[end][1 - end], s->at[end][end]);
    }
    r2d_stroke_map(k, -dy, dx, over);
    r2d_stroke_map(k, -s->dt[1] * k->hw, s->dt[0] * k->hw, over_hw);
    r2d_stroke_map(k, dx * k->hw, dy * k->hw, out);
    r2d_stroke_normal(over, out, n);
    reach = cap == LNV_STROKE_CAP_SQUARE ? r2d_dot2(out, n) : 0.0;
    extent = fabs((s->p[1][0] - s->p[0][0]) * n[0] + (s->p[1][1] - s->p[0][1]) * n[1]) + (alone ? 2.0 : 1.0) * reach;
    if (alone) extent *= 0.5;
    dist[R2D_LINE_IN] = reach - fmin(k->half_px, extent);
    dist[R2D_LINE_OUT] = dist[R2D_LINE_IN] + 2.0 * k->half_px;
    for (side = 0; side < 2; ++side) {
        double edge[2], b_cap[2];
        double ssign = side == 0 ? 1.0 : -1.0;
        edge[0] = ssign * s->n[0];
        edge[1] = ssign * s->n[1];
        b_cap[0] = ssign * over_hw[0] + (cap == LNV_STROKE_CAP_SQUARE ? out[0] : 0.0);
        b_cap[1] = ssign * over_hw[1] + (cap == LNV_STROKE_CAP_SQUARE ? out[1] : 0.0);
        if (!r2d_stroke_corner_(k, s->p[end], b_cap, s->cov, edge, s->dist, s->h, n, dist, reach,
                                NULL, max_aa, s->at[end][side][R2D_LINE_IN], s->at[end][side][R2D_LINE_OUT],
                                &v[side][R2D_LINE_IN], &v[side][R2D_LINE_OUT])) {
            return false;
        }
    }
    return r2d_stroke_fringe(k, v[0][R2D_LINE_IN], v[1][R2D_LINE_IN], v[1][R2D_LINE_OUT], v[0][R2D_LINE_OUT]);
}

static bool r2d_stroke_body(R2dStroke_ *k, const R2dSeg_ *s)
{
    static const double zero[2] = {0.0, 0.0};
    LnvR2dTessVert_ v[2][2][2]; /* as `at` */
    int end, side, line;
    for (end = 0; end < 2; ++end) {
        for (side = 0; side < 2; ++side) {
            for (line = 0; line < 2; ++line) {
                v[end][side][line] = r2d_stroke_vert(k, s->p[end], s->at[end][side][line], line == R2D_LINE_IN ? s->cov : 0.0f);
            }
        }
    }
    for (side = 0; side < 2; ++side) {
        if (!r2d_stroke_fringe(k, v[0][side][0], v[1][side][0], v[1][side][1], v[0][side][1])) return false;
    }
    /* When an end meets a round-cap or uncut round-join fan centered at p[end], split that end edge at mid so
     * no T-junction crack can drop a pixel on the diameter (KI-2236). */
    if (!s->mid_split[0] && !s->mid_split[1]) {
        return r2d_stroke_tri(k, v[0][0][0], v[1][0][0], v[1][1][0]) &&
               r2d_stroke_tri(k, v[0][0][0], v[1][1][0], v[0][1][0]);
    }
    if (s->mid_split[0] && s->mid_split[1]) {
        LnvR2dTessVert_ m0 = r2d_stroke_vert(k, s->p[0], zero, s->cov);
        LnvR2dTessVert_ m1 = r2d_stroke_vert(k, s->p[1], zero, s->cov);
        return r2d_stroke_tri(k, m0, v[0][0][0], v[1][0][0]) &&
               r2d_stroke_tri(k, m0, v[1][0][0], m1) &&
               r2d_stroke_tri(k, m0, m1, v[1][1][0]) &&
               r2d_stroke_tri(k, m0, v[1][1][0], v[0][1][0]);
    }
    if (s->mid_split[0]) {
        LnvR2dTessVert_ m0 = r2d_stroke_vert(k, s->p[0], zero, s->cov);
        return r2d_stroke_tri(k, m0, v[0][0][0], v[1][0][0]) &&
               r2d_stroke_tri(k, m0, v[1][0][0], v[1][1][0]) &&
               r2d_stroke_tri(k, m0, v[1][1][0], v[0][1][0]);
    }
    {
        LnvR2dTessVert_ m1 = r2d_stroke_vert(k, s->p[1], zero, s->cov);
        return r2d_stroke_tri(k, m1, v[1][1][0], v[0][1][0]) &&
               r2d_stroke_tri(k, m1, v[0][1][0], v[0][0][0]) &&
               r2d_stroke_tri(k, m1, v[0][0][0], v[1][0][0]);
    }
}

/* A line of `count` segments, which it changes. Adds how many segments had their bodies emitted to `*io_done_segs`. */
static bool r2d_stroke_run(R2dStroke_ *k, R2dSeg_ *segs, uint32_t count, bool closed, LnvStrokeCap cap,
                           uint32_t *io_done_segs)
{
    uint32_t joins = closed ? count : count - 1u, i;
    for (i = 0u; i < joins; ++i) {
        if (!r2d_stroke_join(k, &segs[i], &segs[i + 1u == count ? 0u : i + 1u])) return false;
    }
    if (!closed) {
        bool alone = count == 1u;
        if (alone && cap != LNV_STROKE_CAP_ROUND) { /* shorter than a pixel: as with the width */
            double len = segs[0].len + (cap == LNV_STROKE_CAP_SQUARE ? 2.0 * k->hw * hypot((double)k->mp->m[0] * segs[0].dt[0] + (double)k->mp->m[3] * segs[0].dt[1], (double)k->mp->m[1] * segs[0].dt[0] + (double)k->mp->m[4] * segs[0].dt[1]) : 0.0);
            if (len < 2.0 * k->half_px) segs[0].cov *= (float)len;
        }
        if (!r2d_stroke_cap(k, &segs[0], 0, cap, alone) || !r2d_stroke_cap(k, &segs[count - 1u], 1, cap, alone)) return false;
    }
    for (i = 0u; i < count; ++i) {
        if (!r2d_stroke_body(k, &segs[i])) {
            *io_done_segs += i;
            return false;
        }
    }
    *io_done_segs += count;
    return true;
}

static LnvResult r2d_tessellate_stroke(LnvArena *arena, const LnvPathData *path, const LnvStroke *stroke,
                                          const LnvMat3 *phys_from_dip, bool emit_aa_fringe, double tol_px,
                                          bool *out_worth_retry, LnvR2dTessMesh_ *out_mesh)
{
    R2dPtBuf_ pb;
    R2dSubBuf_ sb;
    R2dStroke_ k;
    double scale_x, scale_y, det;
    uint32_t si, total_edges = 0u, done_segs = 0u;
    LnvResult res;

    memset(out_mesh, 0, sizeof(*out_mesh));
    if (out_worth_retry != NULL) *out_worth_retry = false;
    if (arena == NULL || path == NULL || stroke == NULL || phys_from_dip == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (!isfinite(stroke->width) || stroke->width <= 0.0f) return LNV_ERR_INVALID_ARGUMENT;
    if (path->verb_count == 0u || path->point_count == 0u) return LNV_OK;

    memset(&k, 0, sizeof(k));
    scale_x = hypot((double)phys_from_dip->m[0], (double)phys_from_dip->m[1]);
    scale_y = hypot((double)phys_from_dip->m[3], (double)phys_from_dip->m[4]);
    k.max_scale = scale_x > scale_y ? scale_x : scale_y;
    if (!isfinite(k.max_scale) || k.max_scale < 1e-9) return LNV_OK;
    det = (double)phys_from_dip->m[0] * (double)phys_from_dip->m[4] - (double)phys_from_dip->m[1] * (double)phys_from_dip->m[3];
    k.inv[0] = (double)phys_from_dip->m[4] / det;
    k.inv[1] = -(double)phys_from_dip->m[1] / det;
    k.inv[2] = -(double)phys_from_dip->m[3] / det;
    k.inv[3] = (double)phys_from_dip->m[0] / det;
    if (!isfinite(k.inv[0]) || !isfinite(k.inv[1]) || !isfinite(k.inv[2]) || !isfinite(k.inv[3])) return LNV_OK; /* nothing has an area */

    k.tb.arena = arena;
    k.mp = phys_from_dip;
    k.hw = (double)stroke->width * 0.5;
    k.half_px = emit_aa_fringe ? 0.5 : 0.0;
    k.miter_limit = (stroke->miter_limit == 0.0f) ? 4.0 : (double)stroke->miter_limit;
    k.join = stroke->join;

    res = r2d_flatten_path(arena, path, phys_from_dip, tol_px, &pb, &sb);
    if (res != LNV_OK) {
        if (res == LNV_ERR_LIMIT_EXCEEDED && out_worth_retry != NULL) *out_worth_retry = (pb.curve_extra > 0u);
        return res;
    }
    r2d_simplify_subpaths(&pb, &sb, R2D_MERGE_TOL_PX);
    for (si = 0u; si < sb.count; ++si) {
        uint32_t n = sb.data[si].count;
        if (n > 0u) total_edges += sb.data[si].closed ? n : n - 1u;
    }

    for (si = 0u; si < sb.count; ++si) {
        const R2dPt_ *pts = pb.data + sb.data[si].first;
        uint32_t n = sb.data[si].count;
        bool closed = sb.data[si].closed, ok = true;
        R2dSeg_ dot, *segs = &dot;
        uint32_t seg_count = 0u, i, edges;

        if (n == 0u) continue;
        if (closed && n > 1u && r2d_pts_equal(pts[0], pts[n - 1u], 1e-8)) n--;
        edges = closed ? n : n - 1u;
        if (edges > 0u) {
            segs = (R2dSeg_ *)lnv_arena_alloc(arena, (size_t)edges * sizeof(R2dSeg_), LNV_R2D_ALIGNOF(R2dSeg_));
            if (segs == NULL) return LNV_ERR_OUT_OF_MEMORY;
            for (i = 0u; i < edges; ++i) {
                const R2dPt_ *a = &pts[i], *b = &pts[i + 1u == n ? 0u : i + 1u];
                double dx = b->dx - a->dx, dy = b->dy - a->dy, len = hypot(dx, dy);
                if (len > 1e-6) r2d_stroke_seg(&k, a, b, dx / len, dy / len, &segs[seg_count++]);
            }
        }
        if (seg_count == 0u) { /* no length (incl. M x y Z): a dot with ROUND and SQUARE caps, as in SVG and Canvas (KI-2236) */
            if (stroke->cap == LNV_STROKE_CAP_BUTT) continue;
            r2d_stroke_seg(&k, &pts[0], &pts[0], 1.0, 0.0, &dot);
            segs = &dot;
            seg_count = 1u;
            closed = false;
        }
        ok = r2d_stroke_run(&k, segs, seg_count, closed, stroke->cap, &done_segs);
        if (!ok) {
            if (k.tb.overflowed && out_worth_retry != NULL) {
                /* Each curve-flattened vertex contributes at most 98 fan/join + 8 body = 106 tris, while each
                 * remaining segment still needs at least 6 tris (2 without AA). Skip coarser retry if hopeless (KI-2234). */
                uint32_t rem = total_edges > done_segs ? total_edges - done_segs : 0u;
                uint64_t min_rem_tris = (uint64_t)rem * (uint64_t)(emit_aa_fringe ? 6u : 2u);
                uint64_t max_curve_save = (uint64_t)pb.curve_extra * 106ULL;
                *out_worth_retry = (pb.curve_extra > 0u) && (min_rem_tris <= max_curve_save);
            }
            return k.tb.overflowed ? LNV_ERR_LIMIT_EXCEEDED : LNV_ERR_OUT_OF_MEMORY;
        }
    }

    out_mesh->verts = k.tb.verts;
    out_mesh->tri_count = k.tb.tri_count;
    out_mesh->min_px = k.tb.min_px;
    out_mesh->min_py = k.tb.min_py;
    out_mesh->max_px = k.tb.max_px;
    out_mesh->max_py = k.tb.max_py;
    return LNV_OK;
}

LnvResult lnv_r2d_path_tessellate_stroke_(LnvArena *arena, const LnvPathData *path, const LnvStroke *stroke,
                                          const LnvMat3 *phys_from_dip, bool emit_aa_fringe,
                                          LnvR2dTessMesh_ *out_mesh)
{
    const LnvArenaMark base_mark = lnv_arena_mark(arena);
    double tol_px = R2D_FLAT_TOL_PX;
    bool has_curves = path != NULL && r2d_path_has_curves(path);
    uint32_t i;
    LnvResult res;
    for (i = 0u; ; ++i) {
        bool worth_retry = false;
        res = r2d_tessellate_stroke(arena, path, stroke, phys_from_dip, emit_aa_fringe, tol_px, &worth_retry, out_mesh);
        if (res != LNV_ERR_LIMIT_EXCEEDED || !has_curves || !worth_retry || i >= R2D_COARSER) {
            if (res != LNV_OK) lnv_arena_rewind(arena, base_mark);
            break;
        }
        lnv_arena_rewind(arena, base_mark);
        tol_px *= 4.0;
    }
    if (res == LNV_OK && out_mesh->tri_count != 0u) {
        const size_t bytes = (size_t)out_mesh->tri_count * 3u * sizeof(LnvR2dTessVert_);
        LnvR2dTessVert_ *kept;
        lnv_arena_rewind(arena, base_mark);
        kept = (LnvR2dTessVert_ *)lnv_arena_alloc(arena, bytes, LNV_R2D_ALIGNOF(LnvR2dTessVert_));
        if (kept == NULL) return LNV_ERR_OUT_OF_MEMORY;
        memmove(kept, out_mesh->verts, bytes);
        out_mesh->verts = kept;
    }
    return res;
}

/* ---- Stage 6: Cached single-period wavy underline tessellation (KI-2241) --------------------- */

struct LnvR2dWavePeriod_ {
    double step;
    double px_step_x, px_step_y;
    double inv[4];
    double hw;
    double max_scale;
    float amp;
    LnvMat3 mp_lin;
    uint32_t seg_count;
    uint32_t mid_seg;          /* vertex/segment index at x == step (boundary between even/odd half-waves) */
    uint32_t vert_count;
    size_t slab_bytes;
    LnvVec2 *pts_dip;          /* seg_count + 1 */
    R2dSeg_ *segs;             /* seg_count (with periodic joins applied) */
    uint32_t *seg_off;         /* seg_count + 1: start of body_i in verts; seg_off[M] = vert_count */
    uint32_t *seg_body_end;    /* seg_count: end of body_i (= start of join_i) */
    LnvR2dWaveVert_ *verts;    /* compact [body_0, join_0, ..., body_{M-1}, seam_join] */
};

static bool r2d_wave_align_up_(size_t val, size_t align, size_t *out)
{
    size_t tmp = 0u;
    if (align <= 1u) {
        *out = val;
        return true;
    }
    if (lnv_add_overflow_size(val, align - 1u, &tmp)) return false;
    *out = tmp & ~(align - 1u);
    return true;
}

static int64_t r2d_wave_floor_div2_(int64_t k)
{
    return (k >= 0) ? (k / 2) : ((k - 1) / 2);
}

static void r2d_wave_half_cubic_(double step, float amp, bool odd, double x_off, double u0, double u1, LnvVec2 cpts[4])
{
    const float ya = odd ? amp : -amp;
    const float dy = odd ? (-2.0f * amp) : (2.0f * amp);
    const float xa = (float)(x_off + u0 * step);
    const float xb = (float)(x_off + u1 * step);
    const float dx = (xb - xa) * (1.0f / 3.0f);
    const float fu0 = (float)u0, fu1 = (float)u1, du = fu1 - fu0;
    const float y0 = ya + dy * (fu0 * fu0 * (3.0f - 2.0f * fu0));
    const float y3 = ya + dy * (fu1 * fu1 * (3.0f - 2.0f * fu1));
    cpts[0] = lnv_vec2(xa, y0);
    cpts[1] = lnv_vec2(xa + dx, y0 + 2.0f * dy * fu0 * (1.0f - fu0) * du);
    cpts[2] = lnv_vec2(xb - dx, y3 - 2.0f * dy * fu1 * (1.0f - fu1) * du);
    cpts[3] = lnv_vec2(xb, y3);
}

void lnv_r2d_wave_period_free_(const LnvAllocator *alloc, LnvR2dWavePeriod_ *wp)
{
    if (wp == NULL) return;
    lnv_free(alloc, wp, wp->slab_bytes, LNV_R2D_ALIGNOF(LnvR2dWavePeriod_));
}

LnvResult lnv_r2d_wave_period_build_(const LnvAllocator *alloc, LnvArena *scratch,
                                     double step, float amp, float width,
                                     const LnvMat3 *mp_lin, LnvR2dWavePeriod_ **out_wp)
{
    const LnvArenaMark mark = lnv_arena_mark(scratch);
    LnvVec2 cpts[7];
    LnvPathVerb cverbs[3];
    LnvPathData pd;
    R2dPtBuf_ pb;
    R2dSubBuf_ sb;
    R2dStroke_ k;
    double scale_x, scale_y, det, px_step_x, px_step_y;
    const R2dPt_ *fpts;
    uint32_t fn, i, seg_count = 0u, mid_seg = 0u;
    R2dSeg_ *segs;
    LnvVec2 *pts_dip;
    uint32_t *j_off, *b_off;
    LnvR2dTessVert_ *j_verts, *b_verts;
    uint32_t j_vcount, b_vcount, total_v;
    LnvResult res;
    LnvR2dWavePeriod_ *wp;
    size_t off, segs_off, pts_off, soff_off, bend_off, verts_off, slab_sz;
    uint8_t *slab;

    *out_wp = NULL;
    if (alloc == NULL || scratch == NULL || mp_lin == NULL ||
        !isfinite(step) || step <= 1e-6 || !isfinite(amp) || amp <= 0.0f ||
        !isfinite(width) || width <= 0.0f) {
        return LNV_ERR_UNSUPPORTED;
    }

    memset(&k, 0, sizeof(k));
    scale_x = hypot((double)mp_lin->m[0], (double)mp_lin->m[1]);
    scale_y = hypot((double)mp_lin->m[3], (double)mp_lin->m[4]);
    k.max_scale = scale_x > scale_y ? scale_x : scale_y;
    if (!isfinite(k.max_scale) || k.max_scale < 1e-9) return LNV_ERR_UNSUPPORTED;
    det = (double)mp_lin->m[0] * (double)mp_lin->m[4] - (double)mp_lin->m[1] * (double)mp_lin->m[3];
    k.inv[0] = (double)mp_lin->m[4] / det;
    k.inv[1] = -(double)mp_lin->m[1] / det;
    k.inv[2] = -(double)mp_lin->m[3] / det;
    k.inv[3] = (double)mp_lin->m[0] / det;
    if (!isfinite(k.inv[0]) || !isfinite(k.inv[1]) || !isfinite(k.inv[2]) || !isfinite(k.inv[3])) {
        return LNV_ERR_UNSUPPORTED;
    }

    /* Two cubic Hermite half-waves spanning one full period [0, 2*step] around y = 0. */
    {
        LnvVec2 h0[4], h1[4];
        r2d_wave_half_cubic_(step, amp, false, 0.0, 0.0, 1.0, h0);
        r2d_wave_half_cubic_(step, amp, true, step, 0.0, 1.0, h1);
        cpts[0] = h0[0];
        cpts[1] = h0[1];
        cpts[2] = h0[2];
        cpts[3] = h0[3];
        cpts[4] = h1[1];
        cpts[5] = h1[2];
        cpts[6] = h1[3];
        cverbs[0] = LNV_PATH_MOVE_TO;
        cverbs[1] = LNV_PATH_CUBIC_TO;
        cverbs[2] = LNV_PATH_CUBIC_TO;
        pd.verbs = cverbs;
        pd.verb_count = 3u;
        pd.points = cpts;
        pd.point_count = 7u;
    }

    res = r2d_flatten_path(scratch, &pd, mp_lin, R2D_FLAT_TOL_PX, &pb, &sb);
    if (res != LNV_OK) {
        lnv_arena_rewind(scratch, mark);
        return res == LNV_ERR_OUT_OF_MEMORY ? res : LNV_ERR_UNSUPPORTED;
    }
    r2d_simplify_subpaths(&pb, &sb, R2D_MERGE_TOL_PX);
    if (sb.count != 1u || sb.data[0].count < 3u) {
        lnv_arena_rewind(scratch, mark);
        return LNV_ERR_UNSUPPORTED;
    }

    fpts = pb.data + sb.data[0].first;
    fn = sb.data[0].count;
    segs = (R2dSeg_ *)lnv_arena_alloc(scratch, (size_t)(fn - 1u) * sizeof(R2dSeg_), LNV_R2D_ALIGNOF(R2dSeg_));
    pts_dip = (LnvVec2 *)lnv_arena_alloc(scratch, (size_t)fn * sizeof(LnvVec2), LNV_R2D_ALIGNOF(LnvVec2));
    if (segs == NULL || pts_dip == NULL) {
        lnv_arena_rewind(scratch, mark);
        return LNV_ERR_OUT_OF_MEMORY;
    }

    k.tb.arena = scratch;
    k.mp = mp_lin;
    k.hw = (double)width * 0.5;
    k.half_px = 0.5;
    k.miter_limit = 4.0;
    k.join = LNV_STROKE_JOIN_ROUND;

    for (i = 0u; i + 1u < fn; ++i) {
        double dx = fpts[i + 1u].dx - fpts[i].dx;
        double dy = fpts[i + 1u].dy - fpts[i].dy;
        double len = hypot(dx, dy);
        if (len <= 1e-6) continue;
        if (dx <= 1e-9) {
            lnv_arena_rewind(scratch, mark);
            return LNV_ERR_UNSUPPORTED;
        }
        if (seg_count == 0u) pts_dip[0] = lnv_vec2((float)fpts[i].dx, (float)fpts[i].dy);
        r2d_stroke_seg(&k, &fpts[i], &fpts[i + 1u], dx / len, dy / len, &segs[seg_count]);
        seg_count++;
        pts_dip[seg_count] = lnv_vec2((float)fpts[i + 1u].dx, (float)fpts[i + 1u].dy);
    }
    for (i = 1u; i < seg_count; ++i) {
        if (fabs((double)pts_dip[i].x - step) < 1e-4) {
            mid_seg = i;
            break;
        }
    }
    if (seg_count < 2u || mid_seg == 0u || mid_seg >= seg_count) {
        lnv_arena_rewind(scratch, mark);
        return LNV_ERR_UNSUPPORTED;
    }

    px_step_x = (double)mp_lin->m[0] * (2.0 * step);
    px_step_y = (double)mp_lin->m[1] * (2.0 * step);

    j_off = (uint32_t *)lnv_arena_alloc(scratch, (size_t)(seg_count + 1u) * sizeof(uint32_t), LNV_R2D_ALIGNOF(uint32_t));
    b_off = (uint32_t *)lnv_arena_alloc(scratch, (size_t)(seg_count + 1u) * sizeof(uint32_t), LNV_R2D_ALIGNOF(uint32_t));
    if (j_off == NULL || b_off == NULL) {
        lnv_arena_rewind(scratch, mark);
        return LNV_ERR_OUT_OF_MEMORY;
    }

    /* Pass 1: interior joins plus periodic wrap-around join (seg[M-1] -> seg[0] + 2*step). */
    for (i = 0u; i + 1u < seg_count; ++i) {
        j_off[i] = k.tb.tri_count * 3u;
        if (!r2d_stroke_join(&k, &segs[i], &segs[i + 1u])) {
            lnv_arena_rewind(scratch, mark);
            return k.tb.overflowed ? LNV_ERR_UNSUPPORTED : LNV_ERR_OUT_OF_MEMORY;
        }
    }
    {
        R2dSeg_ s0_wrap = segs[0];
        s0_wrap.p[0][0] += px_step_x;
        s0_wrap.p[0][1] += px_step_y;
        s0_wrap.p[1][0] += px_step_x;
        s0_wrap.p[1][1] += px_step_y;
        j_off[seg_count - 1u] = k.tb.tri_count * 3u;
        if (!r2d_stroke_join(&k, &segs[seg_count - 1u], &s0_wrap)) {
            lnv_arena_rewind(scratch, mark);
            return k.tb.overflowed ? LNV_ERR_UNSUPPORTED : LNV_ERR_OUT_OF_MEMORY;
        }
        memcpy(segs[0].at[0], s0_wrap.at[0], sizeof(segs[0].at[0]));
        segs[0].mid_split[0] = s0_wrap.mid_split[0];
    }
    j_off[seg_count] = k.tb.tri_count * 3u;
    j_verts = k.tb.verts;
    j_vcount = j_off[seg_count];

    /* Pass 2: segment bodies with the periodic join corners already applied. */
    memset(&k.tb, 0, sizeof(k.tb));
    k.tb.arena = scratch;
    for (i = 0u; i < seg_count; ++i) {
        b_off[i] = k.tb.tri_count * 3u;
        if (!r2d_stroke_body(&k, &segs[i])) {
            lnv_arena_rewind(scratch, mark);
            return k.tb.overflowed ? LNV_ERR_UNSUPPORTED : LNV_ERR_OUT_OF_MEMORY;
        }
    }
    b_off[seg_count] = k.tb.tri_count * 3u;
    b_verts = k.tb.verts;
    b_vcount = b_off[seg_count];

    if (j_vcount > UINT32_MAX - b_vcount) {
        lnv_arena_rewind(scratch, mark);
        return LNV_ERR_UNSUPPORTED;
    }
    total_v = j_vcount + b_vcount;

    off = sizeof(LnvR2dWavePeriod_);
    if (!r2d_wave_align_up_(off, LNV_R2D_ALIGNOF(R2dSeg_), &segs_off) ||
        lnv_add_overflow_size(segs_off, (size_t)seg_count * sizeof(R2dSeg_), &off) ||
        !r2d_wave_align_up_(off, LNV_R2D_ALIGNOF(LnvVec2), &pts_off) ||
        lnv_add_overflow_size(pts_off, (size_t)(seg_count + 1u) * sizeof(LnvVec2), &off) ||
        !r2d_wave_align_up_(off, LNV_R2D_ALIGNOF(uint32_t), &soff_off) ||
        lnv_add_overflow_size(soff_off, (size_t)(seg_count + 1u) * sizeof(uint32_t), &off) ||
        !r2d_wave_align_up_(off, LNV_R2D_ALIGNOF(uint32_t), &bend_off) ||
        lnv_add_overflow_size(bend_off, (size_t)seg_count * sizeof(uint32_t), &off) ||
        !r2d_wave_align_up_(off, LNV_R2D_ALIGNOF(LnvR2dWaveVert_), &verts_off) ||
        lnv_add_overflow_size(verts_off, (size_t)total_v * sizeof(LnvR2dWaveVert_), &slab_sz)) {
        lnv_arena_rewind(scratch, mark);
        return LNV_ERR_OVERFLOW;
    }

    slab = (uint8_t *)lnv_alloc(alloc, slab_sz, LNV_R2D_ALIGNOF(LnvR2dWavePeriod_));
    if (slab == NULL) {
        lnv_arena_rewind(scratch, mark);
        return LNV_ERR_OUT_OF_MEMORY;
    }
    wp = (LnvR2dWavePeriod_ *)(void *)slab;
    memset(wp, 0, sizeof(*wp));
    wp->step = step;
    wp->px_step_x = px_step_x;
    wp->px_step_y = px_step_y;
    memcpy(wp->inv, k.inv, sizeof(wp->inv));
    wp->hw = k.hw;
    wp->max_scale = k.max_scale;
    wp->amp = amp;
    wp->mp_lin = *mp_lin;
    wp->seg_count = seg_count;
    wp->mid_seg = mid_seg;
    wp->vert_count = total_v;
    wp->slab_bytes = slab_sz;
    wp->segs = (R2dSeg_ *)(void *)(slab + segs_off);
    wp->pts_dip = (LnvVec2 *)(void *)(slab + pts_off);
    wp->seg_off = (uint32_t *)(void *)(slab + soff_off);
    wp->seg_body_end = (uint32_t *)(void *)(slab + bend_off);
    wp->verts = (LnvR2dWaveVert_ *)(void *)(slab + verts_off);

    memcpy(wp->segs, segs, (size_t)seg_count * sizeof(R2dSeg_));
    memcpy(wp->pts_dip, pts_dip, (size_t)(seg_count + 1u) * sizeof(LnvVec2));

    /* Interleave [body_i, join_i] as compact {px, py, cov} so any interior slice copies directly. */
    {
        uint32_t cur = 0u, vi;
        for (i = 0u; i < seg_count; ++i) {
            const uint32_t b0 = b_off[i], b1 = b_off[i + 1u];
            const uint32_t j0 = j_off[i], j1 = j_off[i + 1u];
            wp->seg_off[i] = cur;
            for (vi = b0; vi < b1; ++vi) {
                wp->verts[cur].px = b_verts[vi].px;
                wp->verts[cur].py = b_verts[vi].py;
                wp->verts[cur].cov = b_verts[vi].cov;
                cur++;
            }
            wp->seg_body_end[i] = cur;
            for (vi = j0; vi < j1; ++vi) {
                wp->verts[cur].px = j_verts[vi].px;
                wp->verts[cur].py = j_verts[vi].py;
                wp->verts[cur].cov = j_verts[vi].cov;
                cur++;
            }
        }
        wp->seg_off[seg_count] = cur;
    }

    lnv_arena_rewind(scratch, mark);
    *out_wp = wp;
    return LNV_OK;
}

static R2dPt_ r2d_wave_make_pt_(const LnvR2dWavePeriod_ *wp, double dx, double dy)
{
    R2dPt_ pt;
    pt.dx = dx;
    pt.dy = dy;
    pt.px = (double)wp->mp_lin.m[0] * dx + (double)wp->mp_lin.m[3] * dy;
    pt.py = (double)wp->mp_lin.m[1] * dx + (double)wp->mp_lin.m[4] * dy;
    return pt;
}

static void r2d_wave_shift_range_(LnvR2dTessVert_ *verts, uint32_t from_v, uint32_t to_v, float ox, float oy)
{
    uint32_t i;
    for (i = from_v; i < to_v; ++i) {
        verts[i].px += ox;
        verts[i].py += oy;
    }
}

LnvResult lnv_r2d_wave_emit_span_(LnvArena *arena, const LnvR2dWavePeriod_ *wp,
                                  double rx0, double rx1, double phase0, double ym,
                                  const LnvMat3 *mp, LnvR2dTessMesh_ *out_ends,
                                  LnvR2dWaveMid_ *out_mid)
{
    const double step = wp->step;
    const double P = 2.0 * step;
    const uint32_t M = wp->seg_count;
    int64_t k_first, k_last, nh, p_first;
    double x_pfirst, ox_first, oy_first;
    R2dStroke_ k;
    bool short_span;

    memset(out_ends, 0, sizeof(*out_ends));
    memset(out_mid, 0, sizeof(*out_mid));
    if (rx1 <= rx0 + 1e-9 || M < 2u) return LNV_OK;

    k_first = (int64_t)floor((rx0 - phase0) / step);
    if (phase0 + (double)(k_first + 1) * step <= rx0 + 1e-9) k_first++;
    k_last = (int64_t)floor((rx1 - phase0) / step);
    if (phase0 + (double)k_last * step >= rx1 - 1e-9) k_last--;
    if (k_last < k_first) return LNV_OK;

    nh = k_last - k_first + 1;
    p_first = r2d_wave_floor_div2_(k_first);
    x_pfirst = phase0 + (double)p_first * P;
    ox_first = (double)mp->m[0] * x_pfirst + (double)mp->m[3] * ym + (double)mp->m[6];
    oy_first = (double)mp->m[1] * x_pfirst + (double)mp->m[4] * ym + (double)mp->m[7];

    memset(&k, 0, sizeof(k));
    k.tb.arena = arena;
    k.mp = &wp->mp_lin;
    memcpy(k.inv, wp->inv, sizeof(k.inv));
    k.hw = wp->hw;
    k.half_px = 0.5;
    k.max_scale = wp->max_scale;
    k.miter_limit = 4.0;
    k.join = LNV_STROKE_JOIN_ROUND;

    short_span = (nh <= 2) || (nh == 3 && (wp->mid_seg < 2u || M - wp->mid_seg < 2u));
    if (short_span) {
        LnvVec2 cpts[10];
        LnvPathVerb cverbs[4];
        LnvPathData pd;
        R2dPtBuf_ pb;
        R2dSubBuf_ sb;
        LnvResult res;
        uint32_t wn = 0u, i, sc = 0u, done = 0u;
        int64_t hk;
        for (hk = k_first; hk <= k_last; ++hk) {
            const double sx0 = phase0 + (double)hk * step;
            const double x0 = sx0 > rx0 ? sx0 : rx0;
            const double x1 = (sx0 + step) < rx1 ? (sx0 + step) : rx1;
            if (x1 > x0) {
                const double u0 = (x0 - sx0) / step;
                const double u1 = (x1 - sx0) / step;
                const double x_off = (double)(hk - 2 * p_first) * step;
                LnvVec2 h[4];
                r2d_wave_half_cubic_(step, wp->amp, (hk & 1) != 0, x_off, u0, u1, h);
                if (wn == 0u) {
                    cpts[0] = h[0];
                    cverbs[0] = LNV_PATH_MOVE_TO;
                }
                cpts[3u * wn + 1u] = h[1];
                cpts[3u * wn + 2u] = h[2];
                cpts[3u * wn + 3u] = h[3];
                cverbs[++wn] = LNV_PATH_CUBIC_TO;
            }
        }
        if (wn == 0u) return LNV_OK;
        pd.verbs = cverbs;
        pd.verb_count = wn + 1u;
        pd.points = cpts;
        pd.point_count = 3u * wn + 1u;
        res = r2d_flatten_path(arena, &pd, &wp->mp_lin, R2D_FLAT_TOL_PX, &pb, &sb);
        if (res != LNV_OK) return res;
        r2d_simplify_subpaths(&pb, &sb, R2D_MERGE_TOL_PX);
        if (sb.count == 1u && sb.data[0].count >= 2u) {
            const R2dPt_ *fpts = pb.data + sb.data[0].first;
            const uint32_t fn = sb.data[0].count;
            R2dSeg_ *segs = (R2dSeg_ *)lnv_arena_alloc(arena, (size_t)(fn - 1u) * sizeof(R2dSeg_), LNV_R2D_ALIGNOF(R2dSeg_));
            if (segs == NULL) return LNV_ERR_OUT_OF_MEMORY;
            for (i = 0u; i + 1u < fn; ++i) {
                const double dx = fpts[i + 1u].dx - fpts[i].dx;
                const double dy = fpts[i + 1u].dy - fpts[i].dy;
                const double len = hypot(dx, dy);
                if (len > 1e-6) r2d_stroke_seg(&k, &fpts[i], &fpts[i + 1u], dx / len, dy / len, &segs[sc++]);
            }
            if (sc > 0u) {
                if (!r2d_stroke_run(&k, segs, sc, false, LNV_STROKE_CAP_BUTT, &done)) {
                    return k.tb.overflowed ? LNV_ERR_LIMIT_EXCEEDED : LNV_ERR_OUT_OF_MEMORY;
                }
                r2d_wave_shift_range_(k.tb.verts, 0u, k.tb.tri_count * 3u, (float)ox_first, (float)oy_first);
            }
        }
        out_ends->verts = k.tb.verts;
        out_ends->tri_count = k.tb.tri_count;
        return LNV_OK;
    }

    /* Long span (nh >= 3): tessellate only the two ends against exact half-wave cubics,
     * and describe all interior slices and full periods via out_mid for zero-copy stamping. */
    {
        const bool odd_first = (k_first & 1) != 0;
        const bool odd_last = (k_last & 1) != 0;
        const int64_t p_last = r2d_wave_floor_div2_(k_last);
        const double ox_last = ox_first + (double)(p_last - p_first) * wp->px_step_x;
        const double oy_last = oy_first + (double)(p_last - p_first) * wp->px_step_y;
        double u0 = (rx0 - (phase0 + (double)k_first * step)) / step;
        double u1 = (rx1 - (phase0 + (double)k_last * step)) / step;
        int64_t p_mid0, p_mid1;
        uint32_t vtx_start, vtx_end;

        if (u0 < 0.0) u0 = 0.0;
        if (u0 > 1.0) u0 = 1.0;
        if (u1 < 0.0) u1 = 0.0;
        if (u1 > 1.0) u1 = 1.0;

        /* 1. Left end (half-wave k_first). */
        if (u0 <= 1e-7) {
            const uint32_t s0 = odd_first ? wp->mid_seg : 0u;
            const R2dPt_ pa = r2d_wave_make_pt_(wp, (double)wp->pts_dip[s0].x, (double)wp->pts_dip[s0].y);
            const R2dPt_ pb_pt = r2d_wave_make_pt_(wp, (double)wp->pts_dip[s0 + 1u].x, (double)wp->pts_dip[s0 + 1u].y);
            const double dx = pb_pt.dx - pa.dx, dy = pb_pt.dy - pa.dy, len = hypot(dx, dy);
            const uint32_t v0 = k.tb.tri_count * 3u;
            R2dSeg_ sa;
            r2d_stroke_seg(&k, &pa, &pb_pt, dx / len, dy / len, &sa);
            memcpy(sa.at[1], wp->segs[s0].at[1], sizeof(sa.at[1]));
            sa.mid_split[1] = wp->segs[s0].mid_split[1];
            if (!r2d_stroke_cap(&k, &sa, 0, LNV_STROKE_CAP_BUTT, false) || !r2d_stroke_body(&k, &sa)) {
                return k.tb.overflowed ? LNV_ERR_LIMIT_EXCEEDED : LNV_ERR_OUT_OF_MEMORY;
            }
            r2d_wave_shift_range_(k.tb.verts, v0, k.tb.tri_count * 3u, (float)ox_first, (float)oy_first);
            p_mid0 = p_first;
            vtx_start = wp->seg_body_end[s0];
        } else {
            const int64_t k_next = k_first + 1;
            const int64_t p_next = r2d_wave_floor_div2_(k_next);
            const uint32_t s_next = ((k_next & 1) != 0) ? wp->mid_seg : 0u;
            const double next_shift = odd_first ? P : 0.0;
            const uint32_t v0 = k.tb.tri_count * 3u;
            LnvVec2 cpts[4];
            LnvPathVerb cverbs[2] = {LNV_PATH_MOVE_TO, LNV_PATH_CUBIC_TO};
            LnvPathData pd;
            R2dPtBuf_ pb;
            R2dSubBuf_ sb;
            R2dSeg_ *lsegs;
            uint32_t fn = 0u, sc = 0u, i;
            LnvResult res;

            r2d_wave_half_cubic_(step, wp->amp, odd_first, odd_first ? step : 0.0, u0, 1.0, cpts);
            pd.verbs = cverbs;
            pd.verb_count = 2u;
            pd.points = cpts;
            pd.point_count = 4u;
            res = r2d_flatten_path(arena, &pd, &wp->mp_lin, R2D_FLAT_TOL_PX, &pb, &sb);
            if (res != LNV_OK) return res;
            r2d_simplify_subpaths(&pb, &sb, R2D_MERGE_TOL_PX);
            fn = (sb.count == 1u) ? sb.data[0].count : 0u;
            lsegs = (R2dSeg_ *)lnv_arena_alloc(arena, (size_t)(fn + 1u) * sizeof(R2dSeg_), LNV_R2D_ALIGNOF(R2dSeg_));
            if (lsegs == NULL) return LNV_ERR_OUT_OF_MEMORY;
            if (fn >= 2u) {
                const R2dPt_ *fpts = pb.data + sb.data[0].first;
                for (i = 0u; i + 1u < fn; ++i) {
                    const double dx = fpts[i + 1u].dx - fpts[i].dx;
                    const double dy = fpts[i + 1u].dy - fpts[i].dy;
                    const double len = hypot(dx, dy);
                    if (len > 1e-6) r2d_stroke_seg(&k, &fpts[i], &fpts[i + 1u], dx / len, dy / len, &lsegs[sc++]);
                }
            }
            {
                const R2dPt_ pn0 = r2d_wave_make_pt_(wp, (double)wp->pts_dip[s_next].x + next_shift, (double)wp->pts_dip[s_next].y);
                const R2dPt_ pn1 = r2d_wave_make_pt_(wp, (double)wp->pts_dip[s_next + 1u].x + next_shift, (double)wp->pts_dip[s_next + 1u].y);
                const double dx = pn1.dx - pn0.dx, dy = pn1.dy - pn0.dy, len = hypot(dx, dy);
                r2d_stroke_seg(&k, &pn0, &pn1, dx / len, dy / len, &lsegs[sc]);
                memcpy(lsegs[sc].at[1], wp->segs[s_next].at[1], sizeof(lsegs[sc].at[1]));
                lsegs[sc].mid_split[1] = wp->segs[s_next].mid_split[1];
                sc++;
            }
            for (i = 0u; i + 1u < sc; ++i) {
                if (!r2d_stroke_join(&k, &lsegs[i], &lsegs[i + 1u])) {
                    return k.tb.overflowed ? LNV_ERR_LIMIT_EXCEEDED : LNV_ERR_OUT_OF_MEMORY;
                }
            }
            if (!r2d_stroke_cap(&k, &lsegs[0], 0, LNV_STROKE_CAP_BUTT, false)) {
                return k.tb.overflowed ? LNV_ERR_LIMIT_EXCEEDED : LNV_ERR_OUT_OF_MEMORY;
            }
            for (i = 0u; i < sc; ++i) {
                if (!r2d_stroke_body(&k, &lsegs[i])) {
                    return k.tb.overflowed ? LNV_ERR_LIMIT_EXCEEDED : LNV_ERR_OUT_OF_MEMORY;
                }
            }
            r2d_wave_shift_range_(k.tb.verts, v0, k.tb.tri_count * 3u, (float)ox_first, (float)oy_first);
            p_mid0 = p_next;
            vtx_start = wp->seg_body_end[s_next];
        }

        /* 2. Right end (half-wave k_last). */
        if (u1 >= 1.0 - 1e-7) {
            const uint32_t s1 = odd_last ? (M - 1u) : (wp->mid_seg - 1u);
            const R2dPt_ pa = r2d_wave_make_pt_(wp, (double)wp->pts_dip[s1].x, (double)wp->pts_dip[s1].y);
            const R2dPt_ pb_pt = r2d_wave_make_pt_(wp, (double)wp->pts_dip[s1 + 1u].x, (double)wp->pts_dip[s1 + 1u].y);
            const double dx = pb_pt.dx - pa.dx, dy = pb_pt.dy - pa.dy, len = hypot(dx, dy);
            const uint32_t v0 = k.tb.tri_count * 3u;
            R2dSeg_ sb_seg;
            r2d_stroke_seg(&k, &pa, &pb_pt, dx / len, dy / len, &sb_seg);
            memcpy(sb_seg.at[0], wp->segs[s1].at[0], sizeof(sb_seg.at[0]));
            sb_seg.mid_split[0] = wp->segs[s1].mid_split[0];
            if (!r2d_stroke_cap(&k, &sb_seg, 1, LNV_STROKE_CAP_BUTT, false) || !r2d_stroke_body(&k, &sb_seg)) {
                return k.tb.overflowed ? LNV_ERR_LIMIT_EXCEEDED : LNV_ERR_OUT_OF_MEMORY;
            }
            r2d_wave_shift_range_(k.tb.verts, v0, k.tb.tri_count * 3u, (float)ox_last, (float)oy_last);
            p_mid1 = p_last;
            vtx_end = wp->seg_off[s1];
        } else {
            const int64_t k_prev = k_last - 1;
            const int64_t p_prev = r2d_wave_floor_div2_(k_prev);
            const uint32_t s_prev = ((k_prev & 1) != 0) ? (M - 1u) : (wp->mid_seg - 1u);
            const double prev_shift = (!odd_last) ? -P : 0.0;
            const uint32_t v0 = k.tb.tri_count * 3u;
            LnvVec2 cpts[4];
            LnvPathVerb cverbs[2] = {LNV_PATH_MOVE_TO, LNV_PATH_CUBIC_TO};
            LnvPathData pd;
            R2dPtBuf_ pb;
            R2dSubBuf_ sb;
            R2dSeg_ *rsegs;
            uint32_t fn = 0u, sc = 0u, i;
            LnvResult res;

            r2d_wave_half_cubic_(step, wp->amp, odd_last, odd_last ? step : 0.0, 0.0, u1, cpts);
            pd.verbs = cverbs;
            pd.verb_count = 2u;
            pd.points = cpts;
            pd.point_count = 4u;
            res = r2d_flatten_path(arena, &pd, &wp->mp_lin, R2D_FLAT_TOL_PX, &pb, &sb);
            if (res != LNV_OK) return res;
            r2d_simplify_subpaths(&pb, &sb, R2D_MERGE_TOL_PX);
            fn = (sb.count == 1u) ? sb.data[0].count : 0u;
            rsegs = (R2dSeg_ *)lnv_arena_alloc(arena, (size_t)(fn + 1u) * sizeof(R2dSeg_), LNV_R2D_ALIGNOF(R2dSeg_));
            if (rsegs == NULL) return LNV_ERR_OUT_OF_MEMORY;
            {
                const R2dPt_ pp0 = r2d_wave_make_pt_(wp, (double)wp->pts_dip[s_prev].x + prev_shift, (double)wp->pts_dip[s_prev].y);
                const R2dPt_ pp1 = r2d_wave_make_pt_(wp, (double)wp->pts_dip[s_prev + 1u].x + prev_shift, (double)wp->pts_dip[s_prev + 1u].y);
                const double dx = pp1.dx - pp0.dx, dy = pp1.dy - pp0.dy, len = hypot(dx, dy);
                r2d_stroke_seg(&k, &pp0, &pp1, dx / len, dy / len, &rsegs[0]);
                memcpy(rsegs[0].at[0], wp->segs[s_prev].at[0], sizeof(rsegs[0].at[0]));
                rsegs[0].mid_split[0] = wp->segs[s_prev].mid_split[0];
                sc = 1u;
            }
            if (fn >= 2u) {
                const R2dPt_ *fpts = pb.data + sb.data[0].first;
                for (i = 0u; i + 1u < fn; ++i) {
                    const double dx = fpts[i + 1u].dx - fpts[i].dx;
                    const double dy = fpts[i + 1u].dy - fpts[i].dy;
                    const double len = hypot(dx, dy);
                    if (len > 1e-6) r2d_stroke_seg(&k, &fpts[i], &fpts[i + 1u], dx / len, dy / len, &rsegs[sc++]);
                }
            }
            for (i = 0u; i + 1u < sc; ++i) {
                if (!r2d_stroke_join(&k, &rsegs[i], &rsegs[i + 1u])) {
                    return k.tb.overflowed ? LNV_ERR_LIMIT_EXCEEDED : LNV_ERR_OUT_OF_MEMORY;
                }
            }
            if (!r2d_stroke_cap(&k, &rsegs[sc - 1u], 1, LNV_STROKE_CAP_BUTT, false)) {
                return k.tb.overflowed ? LNV_ERR_LIMIT_EXCEEDED : LNV_ERR_OUT_OF_MEMORY;
            }
            for (i = 0u; i < sc; ++i) {
                if (!r2d_stroke_body(&k, &rsegs[i])) {
                    return k.tb.overflowed ? LNV_ERR_LIMIT_EXCEEDED : LNV_ERR_OUT_OF_MEMORY;
                }
            }
            r2d_wave_shift_range_(k.tb.verts, v0, k.tb.tri_count * 3u, (float)ox_last, (float)oy_last);
            p_mid1 = p_prev;
            vtx_end = wp->seg_off[s_prev];
        }

        /* 3. Describe cached interior slices and full periods for direct stamping. */
        out_mid->verts = wp->verts;
        out_mid->period_verts = wp->vert_count;
        out_mid->px_step_x = wp->px_step_x;
        out_mid->px_step_y = wp->px_step_y;
        if (p_mid0 == p_mid1) {
            if (vtx_end > vtx_start) {
                out_mid->head_off = vtx_start;
                out_mid->head_count = vtx_end - vtx_start;
                out_mid->head_ox = (float)(ox_first + (double)(p_mid0 - p_first) * wp->px_step_x);
                out_mid->head_oy = (float)(oy_first + (double)(p_mid0 - p_first) * wp->px_step_y);
            }
        } else if (p_mid1 > p_mid0) {
            if (wp->vert_count > vtx_start) {
                out_mid->head_off = vtx_start;
                out_mid->head_count = wp->vert_count - vtx_start;
                out_mid->head_ox = (float)(ox_first + (double)(p_mid0 - p_first) * wp->px_step_x);
                out_mid->head_oy = (float)(oy_first + (double)(p_mid0 - p_first) * wp->px_step_y);
            }
            if (p_mid1 > p_mid0 + 1) {
                const uint64_t fc = (uint64_t)(p_mid1 - p_mid0 - 1);
                if (fc > UINT32_MAX) return LNV_ERR_LIMIT_EXCEEDED;
                out_mid->full_count = (uint32_t)fc;
                out_mid->full_ox = ox_first + (double)(p_mid0 + 1 - p_first) * wp->px_step_x;
                out_mid->full_oy = oy_first + (double)(p_mid0 + 1 - p_first) * wp->px_step_y;
            }
            if (vtx_end > 0u) {
                out_mid->tail_count = vtx_end;
                out_mid->tail_ox = (float)(ox_first + (double)(p_mid1 - p_first) * wp->px_step_x);
                out_mid->tail_oy = (float)(oy_first + (double)(p_mid1 - p_first) * wp->px_step_y);
            }
        }
    }

    out_ends->verts = k.tb.verts;
    out_ends->tri_count = k.tb.tri_count;
    return LNV_OK;
}
