/*
 * Lunivect Core - 2D vector path operations, measurement, interpolation, and parametric shapes
 * (T6-FX-02, RFC-0029 §2.3).
 * SPDX-License-Identifier: MIT
 *
 * Self-authored pure C17 (also valid C++17), zero external dependencies:
 *   - Fixed-point exact winding arrangement (|coord| <= 2^20, scale 1024, portable 128-bit math)
 *   - Boolean UNION / DIFF / INTERSECT / XOR with CW-outer / CCW-hole y-down normalization
 *   - Isotropic offset and stroke-to-outline built over the same exact boolean engine
 *   - Iterative Ramer-Douglas-Peucker simplification per contour
 *   - Reusable immutable LnvPathMeasure with O(log n) arc-length sampling and de Casteljau splitting
 *   - Topology-preserving path interpolation (with arbitrary finite extrapolation)
 *   - Regular polygon, star, and cubic-Bezier arc/sector/annulus generators
 */
#include "lunivect/core/path_ops.h"
#include "lunivect/core/overflow.h"

#include <float.h>
#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define PO_SCALE_           1024.0
#define PO_PI_              3.14159265358979323846
#define PO_TWO_PI_          6.28318530717958647692
#define PO_HALF_PI_         1.57079632679489661923
#define PO_QUAD_MAX_DEPTH_  10u
#define PO_CUBIC_MAX_DEPTH_ 12u
#define PO_MAX_WORK_EDGES_  LNV_PATH_OPS_MAX_OUTPUT_POINTS

/* ==== Portable 128-bit signed integer arithmetic (C17 + C++17, zero extensions) ================ */

typedef struct PoI128_ {
    uint64_t lo;
    int64_t hi;
} PoI128_;

static PoI128_ po_i128_from_i64_(int64_t v)
{
    PoI128_ r;
    r.lo = (uint64_t)v;
    r.hi = (v < 0) ? -1 : 0;
    return r;
}

static PoI128_ po_i128_neg_(PoI128_ a)
{
    PoI128_ r;
    r.lo = 0u - a.lo;
    r.hi = (int64_t)(0u - (uint64_t)a.hi - (a.lo != 0u ? 1u : 0u));
    return r;
}

static PoI128_ po_i128_add_(PoI128_ a, PoI128_ b)
{
    PoI128_ r;
    r.lo = a.lo + b.lo;
    r.hi = (int64_t)((uint64_t)a.hi + (uint64_t)b.hi + (r.lo < a.lo ? 1u : 0u));
    return r;
}

static PoI128_ po_i128_sub_(PoI128_ a, PoI128_ b)
{
    PoI128_ r;
    r.lo = a.lo - b.lo;
    r.hi = (int64_t)((uint64_t)a.hi - (uint64_t)b.hi - (a.lo < b.lo ? 1u : 0u));
    return r;
}

static int po_i128_cmp_(PoI128_ a, PoI128_ b)
{
    if (a.hi < b.hi) return -1;
    if (a.hi > b.hi) return 1;
    if (a.lo < b.lo) return -1;
    if (a.lo > b.lo) return 1;
    return 0;
}

static int po_i128_sgn_(PoI128_ a)
{
    if (a.hi < 0) return -1;
    if (a.hi > 0 || a.lo != 0u) return 1;
    return 0;
}

static PoI128_ po_u64_mul_(uint64_t a, uint64_t b)
{
    uint64_t a0 = a & 0xFFFFFFFFull;
    uint64_t a1 = a >> 32;
    uint64_t b0 = b & 0xFFFFFFFFull;
    uint64_t b1 = b >> 32;
    uint64_t p00 = a0 * b0;
    uint64_t p01 = a0 * b1;
    uint64_t p10 = a1 * b0;
    uint64_t p11 = a1 * b1;
    uint64_t mid = (p00 >> 32) + (p01 & 0xFFFFFFFFull) + (p10 & 0xFFFFFFFFull);
    PoI128_ r;
    r.lo = (p00 & 0xFFFFFFFFull) | (mid << 32);
    r.hi = (int64_t)(p11 + (p01 >> 32) + (p10 >> 32) + (mid >> 32));
    return r;
}

static PoI128_ po_i128_mul64_(int64_t a, int64_t b)
{
    bool neg = ((a < 0) != (b < 0));
    uint64_t ua = a < 0 ? (0u - (uint64_t)a) : (uint64_t)a;
    uint64_t ub = b < 0 ? (0u - (uint64_t)b) : (uint64_t)b;
    PoI128_ r = po_u64_mul_(ua, ub);
    return neg ? po_i128_neg_(r) : r;
}

static double po_i128_to_double_(PoI128_ a)
{
    bool neg = a.hi < 0;
    PoI128_ m = neg ? po_i128_neg_(a) : a;
    double v = (double)(uint64_t)m.hi * 18446744073709551616.0 + (double)m.lo;
    return neg ? -v : v;
}

static PoI128_ po_cross128_(int64_t ax, int64_t ay, int64_t bx, int64_t by)
{
    return po_i128_sub_(po_i128_mul64_(ax, by), po_i128_mul64_(ay, bx));
}

static PoI128_ po_dot128_(int64_t ax, int64_t ay, int64_t bx, int64_t by)
{
    return po_i128_add_(po_i128_mul64_(ax, bx), po_i128_mul64_(ay, by));
}

static PoI128_ po_i128_mul_i64_(PoI128_ a, int64_t b)
{
    bool neg = ((a.hi < 0) != (b < 0));
    PoI128_ ua = (a.hi < 0) ? po_i128_neg_(a) : a;
    uint64_t ub = (b < 0) ? (0u - (uint64_t)b) : (uint64_t)b;
    PoI128_ p_lo = po_u64_mul_(ua.lo, ub);
    PoI128_ p_hi = po_u64_mul_((uint64_t)ua.hi, ub);
    PoI128_ r;
    r.lo = p_lo.lo;
    r.hi = (int64_t)((uint64_t)p_lo.hi + p_hi.lo);
    return neg ? po_i128_neg_(r) : r;
}

/* ==== Common geometry helpers and owned output management ====================================== */

typedef struct PoD2_ {
    double x, y;
} PoD2_;

typedef struct PoI2_ {
    int64_t x, y;
} PoI2_;

static PoD2_ po_d2_(double x, double y)
{
    PoD2_ p;
    p.x = x;
    p.y = y;
    return p;
}

static LnvVec2 po_v2_(double x, double y)
{
    LnvVec2 p;
    p.x = (float)x;
    p.y = (float)y;
    return p;
}

static bool po_pt_eq_(PoI2_ a, PoI2_ b)
{
    return a.x == b.x && a.y == b.y;
}

static int po_pt_cmp_yx_(PoI2_ a, PoI2_ b)
{
    if (a.y < b.y) return -1;
    if (a.y > b.y) return 1;
    if (a.x < b.x) return -1;
    if (a.x > b.x) return 1;
    return 0;
}

static LnvResult po_norm_tol_(float tol, float *out_tol)
{
    if (!isfinite(tol) || tol < 0.0f) return LNV_ERR_INVALID_ARGUMENT;
    *out_tol = (tol == 0.0f) ? LNV_PATH_OPS_DEFAULT_TOLERANCE : tol;
    return LNV_OK;
}

static LnvResult po_validate_input_(const LnvPathData *path)
{
    LnvResult r = lnv_path_validate(path);
    if (r != LNV_OK) return r;
    if (path->verb_count > LNV_PATH_OPS_MAX_VERBS || path->point_count > LNV_PATH_OPS_MAX_POINTS) {
        return LNV_ERR_LIMIT_EXCEEDED;
    }
    return LNV_OK;
}

static bool po_coord_in_range_(double x, double y)
{
    return isfinite(x) && isfinite(y) &&
           fabs(x) <= (double)LNV_PATH_OPS_COORD_LIMIT &&
           fabs(y) <= (double)LNV_PATH_OPS_COORD_LIMIT;
}

static LnvResult po_quantize_(double x, double y, PoI2_ *out)
{
    if (!po_coord_in_range_(x, y)) return LNV_ERR_LIMIT_EXCEEDED;
    out->x = (int64_t)llround(x * PO_SCALE_);
    out->y = (int64_t)llround(y * PO_SCALE_);
    return LNV_OK;
}

void lnv_path_owned_free(LnvPathOwned *owned)
{
    const LnvAllocator *a;
    if (owned == NULL) return;
    a = owned->alloc;
    if (a != NULL) {
        if (owned->verbs != NULL && owned->verb_cap > 0u) {
            lnv_free(a, owned->verbs, (size_t)owned->verb_cap * sizeof(LnvPathVerb), LNV_ALIGNOF(LnvPathVerb));
        }
        if (owned->points != NULL && owned->point_cap > 0u) {
            lnv_free(a, owned->points, (size_t)owned->point_cap * sizeof(LnvVec2), LNV_ALIGNOF(LnvVec2));
        }
    }
    *owned = lnv_path_owned_default();
}

static void po_out_fail_(LnvPathOwned *out_path)
{
    if (out_path != NULL) {
        lnv_path_owned_free(out_path);
    }
}

static LnvResult po_out_check_alloc_(const LnvAllocator *alloc, const LnvPathOwned *out_path)
{
    if (alloc == NULL || out_path == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (out_path->alloc != NULL && out_path->alloc != alloc) return LNV_ERR_INVALID_ARGUMENT;
    return LNV_OK;
}

static LnvResult po_out_reserve_(const LnvAllocator *alloc,
                                 LnvPathOwned *out_path,
                                 uint32_t need_verbs,
                                 uint32_t need_points,
                                 bool preserve_existing)
{
    LnvPathVerb *new_v = out_path->verbs;
    uint32_t new_vcap = out_path->verb_cap;
    LnvVec2 *new_p = out_path->points;
    uint32_t new_pcap = out_path->point_cap;
    size_t vbytes = 0u, pbytes = 0u;

    out_path->size = (uint32_t)sizeof(LnvPathOwned);
    out_path->alloc = alloc;
    if (need_points > LNV_PATH_OPS_MAX_OUTPUT_POINTS) {
        po_out_fail_(out_path);
        return LNV_ERR_LIMIT_EXCEEDED;
    }
    if (need_verbs > out_path->verb_cap) {
        uint32_t cap = out_path->verb_cap == 0u ? need_verbs : out_path->verb_cap;
        while (cap < need_verbs) {
            if (cap > UINT32_MAX / 2u) {
                cap = need_verbs;
                break;
            }
            cap *= 2u;
        }
        if (lnv_mul_overflow_size((size_t)cap, sizeof(LnvPathVerb), &vbytes)) {
            po_out_fail_(out_path);
            return LNV_ERR_LIMIT_EXCEEDED;
        }
        if (preserve_existing && out_path->verbs != NULL && out_path->verb_cap > 0u) {
            size_t old_bytes = (size_t)out_path->verb_cap * sizeof(LnvPathVerb);
            new_v = (LnvPathVerb *)lnv_realloc(alloc, out_path->verbs, old_bytes, vbytes, LNV_ALIGNOF(LnvPathVerb));
            if (new_v == NULL) {
                po_out_fail_(out_path);
                return LNV_ERR_OUT_OF_MEMORY;
            }
            out_path->verbs = new_v;
            out_path->verb_cap = cap;
            new_vcap = cap;
        } else {
            new_v = (LnvPathVerb *)lnv_alloc(alloc, vbytes, LNV_ALIGNOF(LnvPathVerb));
            if (new_v == NULL) {
                po_out_fail_(out_path);
                return LNV_ERR_OUT_OF_MEMORY;
            }
            if (out_path->verbs != NULL && out_path->verb_cap > 0u) {
                lnv_free(alloc, out_path->verbs, (size_t)out_path->verb_cap * sizeof(LnvPathVerb),
                         LNV_ALIGNOF(LnvPathVerb));
            }
            out_path->verbs = new_v;
            out_path->verb_cap = cap;
            new_vcap = cap;
        }
    }
    if (need_points > out_path->point_cap) {
        uint32_t cap = out_path->point_cap == 0u ? need_points : out_path->point_cap;
        while (cap < need_points) {
            if (cap > LNV_PATH_OPS_MAX_OUTPUT_POINTS / 2u) {
                cap = LNV_PATH_OPS_MAX_OUTPUT_POINTS;
                break;
            }
            cap *= 2u;
        }
        if (cap < need_points) cap = need_points;
        if (lnv_mul_overflow_size((size_t)cap, sizeof(LnvVec2), &pbytes)) {
            po_out_fail_(out_path);
            return LNV_ERR_LIMIT_EXCEEDED;
        }
        if (preserve_existing && out_path->points != NULL && out_path->point_cap > 0u) {
            size_t old_bytes = (size_t)out_path->point_cap * sizeof(LnvVec2);
            new_p = (LnvVec2 *)lnv_realloc(alloc, out_path->points, old_bytes, pbytes, LNV_ALIGNOF(LnvVec2));
            if (new_p == NULL) {
                po_out_fail_(out_path);
                return LNV_ERR_OUT_OF_MEMORY;
            }
            out_path->points = new_p;
            out_path->point_cap = cap;
            new_pcap = cap;
        } else {
            new_p = (LnvVec2 *)lnv_alloc(alloc, pbytes, LNV_ALIGNOF(LnvVec2));
            if (new_p == NULL) {
                po_out_fail_(out_path);
                return LNV_ERR_OUT_OF_MEMORY;
            }
            if (out_path->points != NULL && out_path->point_cap > 0u) {
                lnv_free(alloc, out_path->points, (size_t)out_path->point_cap * sizeof(LnvVec2),
                         LNV_ALIGNOF(LnvVec2));
            }
            out_path->points = new_p;
            out_path->point_cap = cap;
            new_pcap = cap;
        }
    }
    LNV_UNUSED(new_vcap);
    LNV_UNUSED(new_pcap);
    return LNV_OK;
}

static LnvResult po_out_push_verb_(const LnvAllocator *alloc,
                                   LnvPathOwned *out_path,
                                   LnvPathVerb verb,
                                   const LnvVec2 *pts,
                                   uint32_t npts)
{
    uint32_t nv = out_path->verb_count;
    uint32_t np = out_path->point_count;
    LnvResult r;
    if (nv == UINT32_MAX || np > UINT32_MAX - npts) {
        po_out_fail_(out_path);
        return LNV_ERR_LIMIT_EXCEEDED;
    }
    r = po_out_reserve_(alloc, out_path, nv + 1u, np + npts, true);
    if (r != LNV_OK) return r;
    out_path->verbs[nv] = verb;
    if (npts > 0u) memcpy(out_path->points + np, pts, (size_t)npts * sizeof(LnvVec2));
    out_path->verb_count = nv + 1u;
    out_path->point_count = np + npts;
    return LNV_OK;
}

/* ==== Generic growable temporary buffers ======================================================= */

typedef struct PoD2Vec_ {
    const LnvAllocator *alloc;
    PoD2_ *data;
    uint32_t count;
    uint32_t cap;
} PoD2Vec_;

static void po_d2vec_free_(PoD2Vec_ *v)
{
    if (v->data != NULL && v->cap > 0u) {
        lnv_free(v->alloc, v->data, (size_t)v->cap * sizeof(PoD2_), LNV_ALIGNOF(PoD2_));
    }
    v->data = NULL;
    v->count = 0u;
    v->cap = 0u;
}

static LnvResult po_d2vec_push_(PoD2Vec_ *v, PoD2_ p, uint32_t limit)
{
    if (v->count >= limit) return LNV_ERR_LIMIT_EXCEEDED;
    if (v->count == v->cap) {
        uint32_t nc = v->cap == 0u ? 32u : v->cap;
        size_t old_b = 0u, new_b = 0u;
        PoD2_ *nd;
        if (v->cap > 0u) nc = (v->cap > limit / 2u) ? limit : v->cap * 2u;
        if (nc > limit) nc = limit;
        if (nc <= v->cap) return LNV_ERR_LIMIT_EXCEEDED;
        if (lnv_mul_overflow_size((size_t)v->cap, sizeof(PoD2_), &old_b) ||
            lnv_mul_overflow_size((size_t)nc, sizeof(PoD2_), &new_b)) {
            return LNV_ERR_LIMIT_EXCEEDED;
        }
        nd = (PoD2_ *)lnv_realloc(v->alloc, v->data, old_b, new_b, LNV_ALIGNOF(PoD2_));
        if (nd == NULL) return LNV_ERR_OUT_OF_MEMORY;
        v->data = nd;
        v->cap = nc;
    }
    v->data[v->count++] = p;
    return LNV_OK;
}

typedef struct PoContourSpan_ {
    uint32_t first;
    uint32_t count;
    bool closed;
} PoContourSpan_;

typedef struct PoContourVec_ {
    const LnvAllocator *alloc;
    PoContourSpan_ *data;
    uint32_t count;
    uint32_t cap;
} PoContourVec_;

static void po_cvec_free_(PoContourVec_ *v)
{
    if (v->data != NULL && v->cap > 0u) {
        lnv_free(v->alloc, v->data, (size_t)v->cap * sizeof(PoContourSpan_), LNV_ALIGNOF(PoContourSpan_));
    }
    v->data = NULL;
    v->count = 0u;
    v->cap = 0u;
}

static LnvResult po_cvec_push_(PoContourVec_ *v, PoContourSpan_ c)
{
    if (v->count >= PO_MAX_WORK_EDGES_) return LNV_ERR_LIMIT_EXCEEDED;
    if (v->count == v->cap) {
        uint32_t nc = v->cap == 0u ? 16u : v->cap;
        size_t old_b = 0u, new_b = 0u;
        PoContourSpan_ *nd;
        if (v->cap > 0u) nc = (v->cap > PO_MAX_WORK_EDGES_ / 2u) ? PO_MAX_WORK_EDGES_ : v->cap * 2u;
        if (nc <= v->cap) return LNV_ERR_LIMIT_EXCEEDED;
        if (lnv_mul_overflow_size((size_t)v->cap, sizeof(PoContourSpan_), &old_b) ||
            lnv_mul_overflow_size((size_t)nc, sizeof(PoContourSpan_), &new_b)) {
            return LNV_ERR_LIMIT_EXCEEDED;
        }
        nd = (PoContourSpan_ *)lnv_realloc(v->alloc, v->data, old_b, new_b, LNV_ALIGNOF(PoContourSpan_));
        if (nd == NULL) return LNV_ERR_OUT_OF_MEMORY;
        v->data = nd;
        v->cap = nc;
    }
    v->data[v->count++] = c;
    return LNV_OK;
}

/* ==== Iterative de Casteljau curve flattening ================================================== */

static double po_dist_pt_seg_(PoD2_ p, PoD2_ a, PoD2_ b)
{
    double dx = b.x - a.x;
    double dy = b.y - a.y;
    double len2 = dx * dx + dy * dy;
    double t, px, py;
    if (len2 <= 1e-30) return hypot(p.x - a.x, p.y - a.y);
    t = ((p.x - a.x) * dx + (p.y - a.y) * dy) / len2;
    if (t < 0.0) t = 0.0;
    else if (t > 1.0) t = 1.0;
    px = a.x + t * dx;
    py = a.y + t * dy;
    return hypot(p.x - px, p.y - py);
}

static PoD2_ po_mid_(PoD2_ a, PoD2_ b)
{
    return po_d2_(0.5 * (a.x + b.x), 0.5 * (a.y + b.y));
}

static LnvResult po_flatten_quad_(PoD2_ p0, PoD2_ p1, PoD2_ p2, double tol, PoD2Vec_ *out, uint32_t limit)
{
    typedef struct {
        PoD2_ a, b, c;
        uint32_t depth;
    } QItem_;
    QItem_ stack[PO_QUAD_MAX_DEPTH_ + 2u];
    uint32_t sp = 0u;
    stack[sp].a = p0;
    stack[sp].b = p1;
    stack[sp].c = p2;
    stack[sp].depth = 0u;
    sp++;
    while (sp > 0u) {
        QItem_ cur = stack[--sp];
        double err = 0.25 * (fabs(cur.a.x - 2.0 * cur.b.x + cur.c.x) +
                             fabs(cur.a.y - 2.0 * cur.b.y + cur.c.y));
        if (err <= tol || cur.depth >= PO_QUAD_MAX_DEPTH_) {
            LnvResult r = po_d2vec_push_(out, cur.c, limit);
            if (r != LNV_OK) return r;
        } else {
            PoD2_ ab = po_mid_(cur.a, cur.b);
            PoD2_ bc = po_mid_(cur.b, cur.c);
            PoD2_ abc = po_mid_(ab, bc);
            /* Push right first so left is emitted first. */
            stack[sp].a = abc;
            stack[sp].b = bc;
            stack[sp].c = cur.c;
            stack[sp].depth = cur.depth + 1u;
            sp++;
            stack[sp].a = cur.a;
            stack[sp].b = ab;
            stack[sp].c = abc;
            stack[sp].depth = cur.depth + 1u;
            sp++;
        }
    }
    return LNV_OK;
}

static LnvResult po_flatten_cubic_(PoD2_ p0, PoD2_ p1, PoD2_ p2, PoD2_ p3, double tol, PoD2Vec_ *out, uint32_t limit)
{
    typedef struct {
        PoD2_ a, b, c, d;
        uint32_t depth;
    } CItem_;
    CItem_ stack[PO_CUBIC_MAX_DEPTH_ + 2u];
    uint32_t sp = 0u;
    stack[sp].a = p0;
    stack[sp].b = p1;
    stack[sp].c = p2;
    stack[sp].d = p3;
    stack[sp].depth = 0u;
    sp++;
    while (sp > 0u) {
        CItem_ cur = stack[--sp];
        double ux = 3.0 * cur.b.x - 2.0 * cur.a.x - cur.d.x;
        double uy = 3.0 * cur.b.y - 2.0 * cur.a.y - cur.d.y;
        double vx = 3.0 * cur.c.x - 2.0 * cur.d.x - cur.a.x;
        double vy = 3.0 * cur.c.y - 2.0 * cur.d.y - cur.a.y;
        double err2 = (ux * ux + uy * uy > vx * vx + vy * vy ? ux * ux + uy * uy : vx * vx + vy * vy) / 16.0;
        if (err2 <= tol * tol || cur.depth >= PO_CUBIC_MAX_DEPTH_) {
            LnvResult r = po_d2vec_push_(out, cur.d, limit);
            if (r != LNV_OK) return r;
        } else {
            PoD2_ ab = po_mid_(cur.a, cur.b);
            PoD2_ bc = po_mid_(cur.b, cur.c);
            PoD2_ cd = po_mid_(cur.c, cur.d);
            PoD2_ abc = po_mid_(ab, bc);
            PoD2_ bcd = po_mid_(bc, cd);
            PoD2_ abcd = po_mid_(abc, bcd);
            stack[sp].a = abcd;
            stack[sp].b = bcd;
            stack[sp].c = cd;
            stack[sp].d = cur.d;
            stack[sp].depth = cur.depth + 1u;
            sp++;
            stack[sp].a = cur.a;
            stack[sp].b = ab;
            stack[sp].c = abc;
            stack[sp].d = abcd;
            stack[sp].depth = cur.depth + 1u;
            sp++;
        }
    }
    return LNV_OK;
}

static LnvResult po_flatten_path_(const LnvPathData *path,
                                  double tol,
                                  bool check_coord_limit,
                                  uint32_t limit,
                                  PoD2Vec_ *pts,
                                  PoContourVec_ *contours)
{
    uint32_t vi, pi = 0u;
    bool open = false;
    PoD2_ cur = po_d2_(0.0, 0.0);
    PoD2_ start = po_d2_(0.0, 0.0);
    PoContourSpan_ cs = {0u, 0u, false};
    LnvResult r;

    for (vi = 0u; vi < path->verb_count; ++vi) {
        LnvPathVerb v = path->verbs[vi];
        switch (v) {
            case LNV_PATH_MOVE_TO: {
                PoD2_ p = po_d2_((double)path->points[pi].x, (double)path->points[pi].y);
                pi += 1u;
                if (check_coord_limit && !po_coord_in_range_(p.x, p.y)) return LNV_ERR_LIMIT_EXCEEDED;
                if (open && cs.count > 0u) {
                    r = po_cvec_push_(contours, cs);
                    if (r != LNV_OK) return r;
                }
                cs.first = pts->count;
                cs.count = 0u;
                cs.closed = false;
                r = po_d2vec_push_(pts, p, limit);
                if (r != LNV_OK) return r;
                cs.count = 1u;
                cur = p;
                start = p;
                open = true;
                break;
            }
            case LNV_PATH_LINE_TO: {
                PoD2_ p = po_d2_((double)path->points[pi].x, (double)path->points[pi].y);
                pi += 1u;
                if (check_coord_limit && !po_coord_in_range_(p.x, p.y)) return LNV_ERR_LIMIT_EXCEEDED;
                if (!open) {
                    cs.first = pts->count;
                    cs.count = 0u;
                    cs.closed = false;
                    r = po_d2vec_push_(pts, cur, limit);
                    if (r != LNV_OK) return r;
                    cs.count = 1u;
                    start = cur;
                    open = true;
                }
                r = po_d2vec_push_(pts, p, limit);
                if (r != LNV_OK) return r;
                cs.count = pts->count - cs.first;
                cur = p;
                break;
            }
            case LNV_PATH_QUAD_TO: {
                PoD2_ p1 = po_d2_((double)path->points[pi].x, (double)path->points[pi].y);
                PoD2_ p2 = po_d2_((double)path->points[pi + 1u].x, (double)path->points[pi + 1u].y);
                pi += 2u;
                if (check_coord_limit && (!po_coord_in_range_(p1.x, p1.y) || !po_coord_in_range_(p2.x, p2.y))) {
                    return LNV_ERR_LIMIT_EXCEEDED;
                }
                if (!open) {
                    cs.first = pts->count;
                    cs.count = 0u;
                    cs.closed = false;
                    r = po_d2vec_push_(pts, cur, limit);
                    if (r != LNV_OK) return r;
                    cs.count = 1u;
                    start = cur;
                    open = true;
                }
                r = po_flatten_quad_(cur, p1, p2, tol, pts, limit);
                if (r != LNV_OK) return r;
                cs.count = pts->count - cs.first;
                cur = p2;
                break;
            }
            case LNV_PATH_CUBIC_TO: {
                PoD2_ p1 = po_d2_((double)path->points[pi].x, (double)path->points[pi].y);
                PoD2_ p2 = po_d2_((double)path->points[pi + 1u].x, (double)path->points[pi + 1u].y);
                PoD2_ p3 = po_d2_((double)path->points[pi + 2u].x, (double)path->points[pi + 2u].y);
                pi += 3u;
                if (check_coord_limit &&
                    (!po_coord_in_range_(p1.x, p1.y) || !po_coord_in_range_(p2.x, p2.y) ||
                     !po_coord_in_range_(p3.x, p3.y))) {
                    return LNV_ERR_LIMIT_EXCEEDED;
                }
                if (!open) {
                    cs.first = pts->count;
                    cs.count = 0u;
                    cs.closed = false;
                    r = po_d2vec_push_(pts, cur, limit);
                    if (r != LNV_OK) return r;
                    cs.count = 1u;
                    start = cur;
                    open = true;
                }
                r = po_flatten_cubic_(cur, p1, p2, p3, tol, pts, limit);
                if (r != LNV_OK) return r;
                cs.count = pts->count - cs.first;
                cur = p3;
                break;
            }
            case LNV_PATH_CLOSE:
                if (open && cs.count > 0u) {
                    cs.closed = true;
                    r = po_cvec_push_(contours, cs);
                    if (r != LNV_OK) return r;
                    open = false;
                    cs.count = 0u;
                    cur = start;
                }
                break;
            default:
                return LNV_ERR_INVALID_ARGUMENT;
        }
    }
    if (open && cs.count > 0u) {
        r = po_cvec_push_(contours, cs);
        if (r != LNV_OK) return r;
    }
    return LNV_OK;
}

/* ==== Exact fixed-point boolean winding arrangement ============================================ */

typedef struct PoEdge_ {
    PoI2_ a;       /* canonicalized a < b by (y, x) */
    PoI2_ b;
    int32_t da;    /* signed winding delta for source A (down=+1 for non-horiz; right=+1 for horiz) */
    int32_t db;    /* signed winding delta for source B */
} PoEdge_;

typedef struct PoEdgeVec_ {
    const LnvAllocator *alloc;
    PoEdge_ *data;
    uint32_t count;
    uint32_t cap;
} PoEdgeVec_;

static void po_evec_free_(PoEdgeVec_ *v)
{
    if (v->data != NULL && v->cap > 0u) {
        lnv_free(v->alloc, v->data, (size_t)v->cap * sizeof(PoEdge_), LNV_ALIGNOF(PoEdge_));
    }
    v->data = NULL;
    v->count = 0u;
    v->cap = 0u;
}

static LnvResult po_evec_push_(PoEdgeVec_ *v, PoEdge_ e)
{
    if (v->count >= PO_MAX_WORK_EDGES_) return LNV_ERR_LIMIT_EXCEEDED;
    if (v->count == v->cap) {
        uint32_t nc = v->cap == 0u ? 64u : v->cap;
        size_t old_b = 0u, new_b = 0u;
        PoEdge_ *nd;
        if (v->cap > 0u) nc = (v->cap > PO_MAX_WORK_EDGES_ / 2u) ? PO_MAX_WORK_EDGES_ : v->cap * 2u;
        if (nc <= v->cap) return LNV_ERR_LIMIT_EXCEEDED;
        if (lnv_mul_overflow_size((size_t)v->cap, sizeof(PoEdge_), &old_b) ||
            lnv_mul_overflow_size((size_t)nc, sizeof(PoEdge_), &new_b)) {
            return LNV_ERR_LIMIT_EXCEEDED;
        }
        nd = (PoEdge_ *)lnv_realloc(v->alloc, v->data, old_b, new_b, LNV_ALIGNOF(PoEdge_));
        if (nd == NULL) return LNV_ERR_OUT_OF_MEMORY;
        v->data = nd;
        v->cap = nc;
    }
    v->data[v->count++] = e;
    return LNV_OK;
}

typedef struct PoSplitPt_ {
    uint32_t edge_idx;
    PoI2_ p;
    double t_key;
} PoSplitPt_;

typedef struct PoSplitVec_ {
    const LnvAllocator *alloc;
    PoSplitPt_ *data;
    uint32_t count;
    uint32_t cap;
} PoSplitVec_;

static void po_svec_free_(PoSplitVec_ *v)
{
    if (v->data != NULL && v->cap > 0u) {
        lnv_free(v->alloc, v->data, (size_t)v->cap * sizeof(PoSplitPt_), LNV_ALIGNOF(PoSplitPt_));
    }
    v->data = NULL;
    v->count = 0u;
    v->cap = 0u;
}

static LnvResult po_svec_push_(PoSplitVec_ *v, PoSplitPt_ s)
{
    if (v->count >= PO_MAX_WORK_EDGES_) return LNV_ERR_LIMIT_EXCEEDED;
    if (v->count == v->cap) {
        uint32_t nc = v->cap == 0u ? 64u : v->cap;
        size_t old_b = 0u, new_b = 0u;
        PoSplitPt_ *nd;
        if (v->cap > 0u) nc = (v->cap > PO_MAX_WORK_EDGES_ / 2u) ? PO_MAX_WORK_EDGES_ : v->cap * 2u;
        if (nc <= v->cap) return LNV_ERR_LIMIT_EXCEEDED;
        if (lnv_mul_overflow_size((size_t)v->cap, sizeof(PoSplitPt_), &old_b) ||
            lnv_mul_overflow_size((size_t)nc, sizeof(PoSplitPt_), &new_b)) {
            return LNV_ERR_LIMIT_EXCEEDED;
        }
        nd = (PoSplitPt_ *)lnv_realloc(v->alloc, v->data, old_b, new_b, LNV_ALIGNOF(PoSplitPt_));
        if (nd == NULL) return LNV_ERR_OUT_OF_MEMORY;
        v->data = nd;
        v->cap = nc;
    }
    v->data[v->count++] = s;
    return LNV_OK;
}

static int64_t po_i64_min_(int64_t a, int64_t b) { return a < b ? a : b; }
static int64_t po_i64_max_(int64_t a, int64_t b) { return a > b ? a : b; }
static int64_t po_i64_clamp_(int64_t v, int64_t lo, int64_t hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static int po_edge_cmp_canon_(const void *pa, const void *pb)
{
    const PoEdge_ *ea = (const PoEdge_ *)pa;
    const PoEdge_ *eb = (const PoEdge_ *)pb;
    int c = po_pt_cmp_yx_(ea->a, eb->a);
    if (c != 0) return c;
    return po_pt_cmp_yx_(ea->b, eb->b);
}

static int po_split_cmp_(const void *pa, const void *pb)
{
    const PoSplitPt_ *sa = (const PoSplitPt_ *)pa;
    const PoSplitPt_ *sb = (const PoSplitPt_ *)pb;
    if (sa->edge_idx < sb->edge_idx) return -1;
    if (sa->edge_idx > sb->edge_idx) return 1;
    if (sa->t_key < sb->t_key) return -1;
    if (sa->t_key > sb->t_key) return 1;
    return po_pt_cmp_yx_(sa->p, sb->p);
}

static LnvResult po_add_raw_edge_(PoEdgeVec_ *edges, PoI2_ p0, PoI2_ p1, int src)
{
    PoEdge_ e;
    int cmp;
    if (po_pt_eq_(p0, p1)) return LNV_OK;
    cmp = po_pt_cmp_yx_(p0, p1);
    if (cmp < 0) {
        e.a = p0;
        e.b = p1;
        e.da = (src == 0) ? 1 : 0;
        e.db = (src == 1) ? 1 : 0;
    } else {
        e.a = p1;
        e.b = p0;
        e.da = (src == 0) ? -1 : 0;
        e.db = (src == 1) ? -1 : 0;
    }
    return po_evec_push_(edges, e);
}

static LnvResult po_add_contours_to_edges_(PoEdgeVec_ *edges,
                                           const PoD2Vec_ *pts,
                                           const PoContourVec_ *contours,
                                           int src)
{
    uint32_t ci;
    for (ci = 0u; ci < contours->count; ++ci) {
        const PoContourSpan_ *cs = &contours->data[ci];
        uint32_t i;
        PoI2_ first_q, prev_q, cur_q;
        LnvResult r;
        if (cs->count < 2u) continue;
        r = po_quantize_(pts->data[cs->first].x, pts->data[cs->first].y, &first_q);
        if (r != LNV_OK) return r;
        prev_q = first_q;
        for (i = 1u; i < cs->count; ++i) {
            r = po_quantize_(pts->data[cs->first + i].x, pts->data[cs->first + i].y, &cur_q);
            if (r != LNV_OK) return r;
            r = po_add_raw_edge_(edges, prev_q, cur_q, src);
            if (r != LNV_OK) return r;
            prev_q = cur_q;
        }
        /* Boolean regions treat every contour as closed. */
        r = po_add_raw_edge_(edges, prev_q, first_q, src);
        if (r != LNV_OK) return r;
    }
    return LNV_OK;
}

static bool po_point_in_seg_bbox_(PoI2_ p, PoI2_ a, PoI2_ b)
{
    return p.x >= po_i64_min_(a.x, b.x) && p.x <= po_i64_max_(a.x, b.x) &&
           p.y >= po_i64_min_(a.y, b.y) && p.y <= po_i64_max_(a.y, b.y);
}

static double po_proj_t_(PoI2_ a, PoI2_ b, PoI2_ p)
{
    double dx = (double)(b.x - a.x);
    double dy = (double)(b.y - a.y);
    double len2 = dx * dx + dy * dy;
    if (len2 <= 0.0) return 0.0;
    return ((double)(p.x - a.x) * dx + (double)(p.y - a.y) * dy) / len2;
}

/* ==== Exact hot-pixel snap-rounding with flat iterative BVH ==================================== */

typedef struct PoPtVec_ {
    const LnvAllocator *alloc;
    PoI2_ *data;
    uint32_t count;
    uint32_t cap;
} PoPtVec_;

static void po_ptvec_free_(PoPtVec_ *v)
{
    if (v->data != NULL && v->cap > 0u) {
        lnv_free(v->alloc, v->data, (size_t)v->cap * sizeof(PoI2_), LNV_ALIGNOF(PoI2_));
    }
    v->data = NULL;
    v->count = 0u;
    v->cap = 0u;
}

static LnvResult po_ptvec_push_(PoPtVec_ *v, PoI2_ p)
{
    uint32_t max_pts = PO_MAX_WORK_EDGES_ * 2u;
    if (v->count >= max_pts) return LNV_ERR_LIMIT_EXCEEDED;
    if (v->count == v->cap) {
        uint32_t nc = v->cap == 0u ? 64u : v->cap;
        size_t old_b = 0u, new_b = 0u;
        PoI2_ *nd;
        if (v->cap > 0u) nc = (v->cap > max_pts / 2u) ? max_pts : v->cap * 2u;
        if (nc <= v->cap) return LNV_ERR_LIMIT_EXCEEDED;
        if (lnv_mul_overflow_size((size_t)v->cap, sizeof(PoI2_), &old_b) ||
            lnv_mul_overflow_size((size_t)nc, sizeof(PoI2_), &new_b)) {
            return LNV_ERR_LIMIT_EXCEEDED;
        }
        nd = (PoI2_ *)lnv_realloc(v->alloc, v->data, old_b, new_b, LNV_ALIGNOF(PoI2_));
        if (nd == NULL) return LNV_ERR_OUT_OF_MEMORY;
        v->data = nd;
        v->cap = nc;
    }
    v->data[v->count++] = p;
    return LNV_OK;
}

static int po_pt_qsort_cmp_(const void *pa, const void *pb)
{
    return po_pt_cmp_yx_(*(const PoI2_ *)pa, *(const PoI2_ *)pb);
}

static void po_ptvec_sort_unique_(PoPtVec_ *v)
{
    uint32_t i, out_n = 0u;
    if (v->count == 0u) return;
    qsort(v->data, v->count, sizeof(PoI2_), po_pt_qsort_cmp_);
    for (i = 0u; i < v->count; ++i) {
        if (out_n == 0u || !po_pt_eq_(v->data[out_n - 1u], v->data[i])) {
            v->data[out_n++] = v->data[i];
        }
    }
    v->count = out_n;
}

/* Quantized coordinates satisfy |coord| <= 2^20 * 2^10 = 2^30 < INT32_MAX. */
typedef struct PoBvhBox_ {
    int32_t minx, miny, maxx, maxy;
    uint32_t item;
} PoBvhBox_;

typedef struct PoBvhNode_ {
    int32_t minx, miny, maxx, maxy;
    uint32_t start; /* leaf: offset in boxes[]; internal: left child index */
    uint32_t count; /* leaf: > 0; internal: 0 */
    uint32_t right; /* internal: right child index */
} PoBvhNode_;

typedef struct PoBvh_ {
    const LnvAllocator *alloc;
    PoBvhBox_ *boxes;
    uint32_t box_count;
    PoBvhNode_ *nodes;
    uint32_t node_count;
    uint32_t node_cap;
} PoBvh_;

typedef struct PoBvhTask_ {
    uint32_t node;
    uint32_t start;
    uint32_t end;
} PoBvhTask_;

static void po_bvh_free_(PoBvh_ *bvh)
{
    if (bvh->boxes != NULL && bvh->box_count > 0u) {
        lnv_free(bvh->alloc, bvh->boxes, (size_t)bvh->box_count * sizeof(PoBvhBox_), LNV_ALIGNOF(PoBvhBox_));
    }
    if (bvh->nodes != NULL && bvh->node_cap > 0u) {
        lnv_free(bvh->alloc, bvh->nodes, (size_t)bvh->node_cap * sizeof(PoBvhNode_), LNV_ALIGNOF(PoBvhNode_));
    }
    bvh->boxes = NULL;
    bvh->box_count = 0u;
    bvh->nodes = NULL;
    bvh->node_count = 0u;
    bvh->node_cap = 0u;
}

static int32_t po_bvh_key_(const PoBvhBox_ *b, bool use_x)
{
    return use_x ? (int32_t)(((int64_t)b->minx + (int64_t)b->maxx) / 2)
                 : (int32_t)(((int64_t)b->miny + (int64_t)b->maxy) / 2);
}

static void po_bvh_partition_mid_(PoBvhBox_ *arr, uint32_t start, uint32_t end, uint32_t mid, bool use_x)
{
    uint32_t lo = start, hi = end;
    while (lo + 1u < hi) {
        uint32_t pivot_i = lo + (hi - lo) / 2u;
        int32_t pivot = po_bvh_key_(&arr[pivot_i], use_x);
        uint32_t lt = lo, i = lo, gt = hi;
        while (i < gt) {
            int32_t k = po_bvh_key_(&arr[i], use_x);
            if (k < pivot) {
                PoBvhBox_ tmp = arr[lt]; arr[lt] = arr[i]; arr[i] = tmp;
                lt++;
                i++;
            } else if (k > pivot) {
                gt--;
                {
                    PoBvhBox_ tmp = arr[i]; arr[i] = arr[gt]; arr[gt] = tmp;
                }
            } else {
                i++;
            }
        }
        if (mid < lt) {
            hi = lt;
        } else if (mid >= gt) {
            lo = gt;
        } else {
            break;
        }
    }
}

static LnvResult po_bvh_build_(const LnvAllocator *alloc, PoBvhBox_ *boxes, uint32_t count, PoBvh_ *out)
{
    PoBvhTask_ stk[64];
    uint32_t sp = 0u;
    size_t node_bytes = 0u;

    out->alloc = alloc;
    out->boxes = boxes;
    out->box_count = count;
    out->nodes = NULL;
    out->node_count = 0u;
    out->node_cap = 0u;
    if (count == 0u) return LNV_OK;

    out->node_cap = (count <= 8u) ? 1u : (2u * ((count + 3u) / 4u) + 4u);
    if (lnv_mul_overflow_size((size_t)out->node_cap, sizeof(PoBvhNode_), &node_bytes)) {
        out->boxes = NULL;
        out->box_count = 0u;
        return LNV_ERR_LIMIT_EXCEEDED;
    }
    out->nodes = (PoBvhNode_ *)lnv_alloc(alloc, node_bytes, LNV_ALIGNOF(PoBvhNode_));
    if (out->nodes == NULL) {
        out->boxes = NULL;
        out->box_count = 0u;
        return LNV_ERR_OUT_OF_MEMORY;
    }

    out->node_count = 1u;
    stk[sp].node = 0u;
    stk[sp].start = 0u;
    stk[sp].end = count;
    sp++;

    while (sp > 0u) {
        PoBvhTask_ t = stk[--sp];
        PoBvhNode_ *nd = &out->nodes[t.node];
        uint32_t i, n = t.end - t.start;
        int32_t minx = boxes[t.start].minx, maxx = boxes[t.start].maxx;
        int32_t miny = boxes[t.start].miny, maxy = boxes[t.start].maxy;
        for (i = t.start + 1u; i < t.end; ++i) {
            if (boxes[i].minx < minx) minx = boxes[i].minx;
            if (boxes[i].maxx > maxx) maxx = boxes[i].maxx;
            if (boxes[i].miny < miny) miny = boxes[i].miny;
            if (boxes[i].maxy > maxy) maxy = boxes[i].maxy;
        }
        nd->minx = minx;
        nd->miny = miny;
        nd->maxx = maxx;
        nd->maxy = maxy;
        if (n <= 8u || sp + 2u >= 64u || out->node_count + 2u > out->node_cap) {
            nd->start = t.start;
            nd->count = n;
            nd->right = 0u;
        } else {
            int64_t sx = (int64_t)maxx - (int64_t)minx;
            int64_t sy = (int64_t)maxy - (int64_t)miny;
            uint32_t mid = t.start + n / 2u;
            uint32_t left = out->node_count++;
            uint32_t right = out->node_count++;
            po_bvh_partition_mid_(boxes, t.start, t.end, mid, sx >= sy);
            nd->start = left;
            nd->count = 0u;
            nd->right = right;
            stk[sp].node = left;  stk[sp].start = t.start; stk[sp].end = mid;   sp++;
            stk[sp].node = right; stk[sp].start = mid;     stk[sp].end = t.end; sp++;
        }
    }
    return LNV_OK;
}

/* Exact rounding of a + (t_num / den) * dx (den > 0, 0 <= t_num <= den) to floor(p + 0.5). */
static int64_t po_round_coord_(int64_t ax, int64_t dx, PoI128_ t_num, PoI128_ den, int64_t lo, int64_t hi)
{
    double t = po_i128_to_double_(t_num) / po_i128_to_double_(den);
    int64_t hx = ax + (int64_t)llround(t * (double)dx);
    PoI128_ lhs = po_i128_mul_i64_(t_num, 2 * dx);
    int iter;
    hx = po_i64_clamp_(hx, lo, hi);
    for (iter = 0; iter < 4; ++iter) {
        int64_t k = 2 * (hx - ax);
        PoI128_ bound_lo = po_i128_mul_i64_(den, k - 1);
        PoI128_ bound_hi = po_i128_mul_i64_(den, k + 1);
        if (po_i128_cmp_(lhs, bound_lo) < 0 && hx > lo) {
            hx--;
        } else if (po_i128_cmp_(lhs, bound_hi) >= 0 && hx < hi) {
            hx++;
        } else {
            break;
        }
    }
    return hx;
}

typedef struct PoRatBound_ {
    int64_t n;
    int64_t d; /* strictly positive */
    bool strict;
} PoRatBound_;

static int po_rat_cmp_(PoRatBound_ a, PoRatBound_ b)
{
    return po_i128_cmp_(po_i128_mul64_(a.n, b.d), po_i128_mul64_(b.n, a.d));
}

static bool po_clip_axis_(int64_t a2, int64_t d2, int64_t lo2, int64_t hi2,
                          PoRatBound_ *t_lo, PoRatBound_ *t_hi)
{
    PoRatBound_ c_lo, c_hi;
    int cmp;
    if (d2 == 0) return (a2 >= lo2 && a2 < hi2);
    if (d2 > 0) {
        c_lo.n = lo2 - a2; c_lo.d = d2; c_lo.strict = false;
        c_hi.n = hi2 - a2; c_hi.d = d2; c_hi.strict = true;
    } else {
        int64_t ad = -d2;
        c_lo.n = a2 - hi2; c_lo.d = ad; c_lo.strict = true;
        c_hi.n = a2 - lo2; c_hi.d = ad; c_hi.strict = false;
    }
    cmp = po_rat_cmp_(c_lo, *t_lo);
    if (cmp > 0 || (cmp == 0 && c_lo.strict)) *t_lo = c_lo;
    cmp = po_rat_cmp_(c_hi, *t_hi);
    if (cmp < 0 || (cmp == 0 && c_hi.strict)) *t_hi = c_hi;
    cmp = po_rat_cmp_(*t_lo, *t_hi);
    return (cmp < 0) || (cmp == 0 && !t_lo->strict && !t_hi->strict);
}

/* Exact Liang-Barsky test: does segment ab intersect half-open unit pixel [h.x-0.5,h.x+0.5) x [h.y-0.5,h.y+0.5)? */
static bool po_seg_hits_pixel_(PoI2_ a, PoI2_ b, PoI2_ h)
{
    PoRatBound_ t_lo = {0, 1, false};
    PoRatBound_ t_hi = {1, 1, false};
    int64_t ax2 = 2 * a.x, ay2 = 2 * a.y;
    int64_t dx2 = 2 * (b.x - a.x), dy2 = 2 * (b.y - a.y);
    if (!po_clip_axis_(ax2, dx2, 2 * h.x - 1, 2 * h.x + 1, &t_lo, &t_hi)) return false;
    return po_clip_axis_(ay2, dy2, 2 * h.y - 1, 2 * h.y + 1, &t_lo, &t_hi);
}

static bool po_pt_on_open_seg_(PoI2_ p, PoI2_ a, PoI2_ b)
{
    int64_t abx = b.x - a.x, aby = b.y - a.y;
    int64_t apx = p.x - a.x, apy = p.y - a.y;
    PoI128_ dot, len2;
    if (po_pt_eq_(p, a) || po_pt_eq_(p, b)) return false;
    if (!po_point_in_seg_bbox_(p, a, b)) return false;
    if (po_i128_sgn_(po_cross128_(abx, aby, apx, apy)) != 0) return false;
    dot = po_dot128_(apx, apy, abx, aby);
    len2 = po_dot128_(abx, aby, abx, aby);
    return po_i128_sgn_(dot) > 0 && po_i128_cmp_(dot, len2) < 0;
}

typedef struct PoHitPt_ {
    PoI2_ p;
    PoI128_ dot_key;
} PoHitPt_;

static int po_hit_cmp_(const void *pa, const void *pb)
{
    const PoHitPt_ *a = (const PoHitPt_ *)pa;
    const PoHitPt_ *b = (const PoHitPt_ *)pb;
    int c = po_i128_cmp_(a->dot_key, b->dot_key);
    if (c != 0) return c;
    return po_pt_cmp_yx_(a->p, b->p);
}

static LnvResult po_bvh_build_edges_(const LnvAllocator *alloc, const PoEdgeVec_ *edges, PoBvh_ *out)
{
    size_t bytes = 0u;
    PoBvhBox_ *boxes;
    uint32_t i;
    LnvResult r;
    out->alloc = alloc;
    out->boxes = NULL;
    out->box_count = 0u;
    out->nodes = NULL;
    out->node_count = 0u;
    out->node_cap = 0u;
    if (edges->count == 0u) return LNV_OK;
    if (lnv_mul_overflow_size((size_t)edges->count, sizeof(PoBvhBox_), &bytes)) {
        return LNV_ERR_LIMIT_EXCEEDED;
    }
    boxes = (PoBvhBox_ *)lnv_alloc(alloc, bytes, LNV_ALIGNOF(PoBvhBox_));
    if (boxes == NULL) return LNV_ERR_OUT_OF_MEMORY;
    for (i = 0u; i < edges->count; ++i) {
        const PoEdge_ *e = &edges->data[i];
        boxes[i].minx = (int32_t)po_i64_min_(e->a.x, e->b.x);
        boxes[i].maxx = (int32_t)po_i64_max_(e->a.x, e->b.x);
        boxes[i].miny = (int32_t)e->a.y; /* canonical: a.y <= b.y */
        boxes[i].maxy = (int32_t)e->b.y;
        boxes[i].item = i;
    }
    r = po_bvh_build_(alloc, boxes, edges->count, out);
    if (r != LNV_OK) {
        lnv_free(alloc, boxes, bytes, LNV_ALIGNOF(PoBvhBox_));
    }
    return r;
}

static LnvResult po_bvh_build_points_(const LnvAllocator *alloc, const PoPtVec_ *pts, PoBvh_ *out)
{
    size_t bytes = 0u;
    PoBvhBox_ *boxes;
    uint32_t i;
    LnvResult r;
    out->alloc = alloc;
    out->boxes = NULL;
    out->box_count = 0u;
    out->nodes = NULL;
    out->node_count = 0u;
    out->node_cap = 0u;
    if (pts->count == 0u) return LNV_OK;
    if (lnv_mul_overflow_size((size_t)pts->count, sizeof(PoBvhBox_), &bytes)) {
        return LNV_ERR_LIMIT_EXCEEDED;
    }
    boxes = (PoBvhBox_ *)lnv_alloc(alloc, bytes, LNV_ALIGNOF(PoBvhBox_));
    if (boxes == NULL) return LNV_ERR_OUT_OF_MEMORY;
    for (i = 0u; i < pts->count; ++i) {
        boxes[i].minx = (int32_t)pts->data[i].x;
        boxes[i].maxx = (int32_t)pts->data[i].x;
        boxes[i].miny = (int32_t)pts->data[i].y;
        boxes[i].maxy = (int32_t)pts->data[i].y;
        boxes[i].item = i;
    }
    r = po_bvh_build_(alloc, boxes, pts->count, out);
    if (r != LNV_OK) {
        lnv_free(alloc, boxes, bytes, LNV_ALIGNOF(PoBvhBox_));
    }
    return r;
}

static void po_edge_merge_and_prune_(PoEdgeVec_ *edges)
{
    uint32_t i, out_n = 0u;
    if (edges->count == 0u) return;
    qsort(edges->data, edges->count, sizeof(PoEdge_), po_edge_cmp_canon_);
    for (i = 0u; i < edges->count; ++i) {
        if (out_n > 0u &&
            po_pt_eq_(edges->data[out_n - 1u].a, edges->data[i].a) &&
            po_pt_eq_(edges->data[out_n - 1u].b, edges->data[i].b)) {
            edges->data[out_n - 1u].da += edges->data[i].da;
            edges->data[out_n - 1u].db += edges->data[i].db;
        } else {
            edges->data[out_n++] = edges->data[i];
        }
    }
    edges->count = out_n;
    out_n = 0u;
    for (i = 0u; i < edges->count; ++i) {
        if (edges->data[i].da != 0 || edges->data[i].db != 0) {
            edges->data[out_n++] = edges->data[i];
        }
    }
    edges->count = out_n;
}

static LnvResult po_emit_canon_subedge_(PoEdgeVec_ *dst, PoI2_ p0, PoI2_ p1, int32_t da, int32_t db)
{
    PoEdge_ sub;
    if (po_pt_eq_(p0, p1)) return LNV_OK;
    if (po_pt_cmp_yx_(p0, p1) < 0) {
        sub.a = p0; sub.b = p1; sub.da = da; sub.db = db;
    } else {
        sub.a = p1; sub.b = p0; sub.da = -da; sub.db = -db;
    }
    return po_evec_push_(dst, sub);
}

static uint64_t po_u64_gcd_(uint64_t a, uint64_t b)
{
    while (b != 0u) {
        uint64_t t = a % b;
        a = b;
        b = t;
    }
    return a;
}

typedef struct PoLineKey_ {
    int64_t ux;
    int64_t uy;
    PoI128_ c; /* ux * a.y - uy * a.x */
    uint32_t edge_idx;
} PoLineKey_;

typedef struct PoLineEv_ {
    PoI2_ p;
    int64_t da;
    int64_t db;
} PoLineEv_;

static int po_line_key_cmp_(const void *pa, const void *pb)
{
    const PoLineKey_ *a = (const PoLineKey_ *)pa;
    const PoLineKey_ *b = (const PoLineKey_ *)pb;
    int cc;
    if (a->ux < b->ux) return -1;
    if (a->ux > b->ux) return 1;
    if (a->uy < b->uy) return -1;
    if (a->uy > b->uy) return 1;
    cc = po_i128_cmp_(a->c, b->c);
    if (cc != 0) return cc;
    if (a->edge_idx < b->edge_idx) return -1;
    if (a->edge_idx > b->edge_idx) return 1;
    return 0;
}

static int po_line_ev_cmp_(const void *pa, const void *pb)
{
    return po_pt_cmp_yx_(((const PoLineEv_ *)pa)->p, ((const PoLineEv_ *)pb)->p);
}

/* Group canonical edges by exact supporting line (ux, uy, c) and sweep each group into
 * disjoint non-overlapping segments, dropping cancelled zero-delta intervals (PR #397 item 2c). */
static LnvResult po_merge_collinear_edges_(const LnvAllocator *alloc, PoEdgeVec_ *edges)
{
    PoLineKey_ *keys = NULL;
    PoLineEv_ *evs = NULL;
    uint32_t ev_cap = 0u;
    size_t keys_bytes = 0u;
    PoEdgeVec_ out = {alloc, NULL, 0u, 0u};
    uint32_t i, g0;
    LnvResult r = LNV_OK;

    if (edges->count <= 1u) return LNV_OK;
    if (lnv_mul_overflow_size((size_t)edges->count, sizeof(PoLineKey_), &keys_bytes)) {
        return LNV_ERR_LIMIT_EXCEEDED;
    }
    keys = (PoLineKey_ *)lnv_alloc(alloc, keys_bytes, LNV_ALIGNOF(PoLineKey_));
    if (keys == NULL) return LNV_ERR_OUT_OF_MEMORY;

    for (i = 0u; i < edges->count; ++i) {
        const PoEdge_ *e = &edges->data[i];
        int64_t dx = e->b.x - e->a.x;
        int64_t dy = e->b.y - e->a.y;
        uint64_t adx = (dx < 0) ? (0u - (uint64_t)dx) : (uint64_t)dx;
        uint64_t ady = (dy < 0) ? (0u - (uint64_t)dy) : (uint64_t)dy;
        int64_t g = (int64_t)po_u64_gcd_(adx, ady);
        int64_t ux = dx / g;
        int64_t uy = dy / g;
        keys[i].ux = ux;
        keys[i].uy = uy;
        keys[i].c = po_cross128_(ux, uy, e->a.x, e->a.y);
        keys[i].edge_idx = i;
    }
    qsort(keys, edges->count, sizeof(PoLineKey_), po_line_key_cmp_);

    for (g0 = 0u; g0 < edges->count; ) {
        uint32_t g1 = g0 + 1u;
        uint32_t m;
        while (g1 < edges->count &&
               keys[g1].ux == keys[g0].ux &&
               keys[g1].uy == keys[g0].uy &&
               po_i128_cmp_(keys[g1].c, keys[g0].c) == 0) {
            g1++;
        }
        m = g1 - g0;
        if (m == 1u) {
            const PoEdge_ *e = &edges->data[keys[g0].edge_idx];
            if (e->da != 0 || e->db != 0) {
                r = po_evec_push_(&out, *e);
                if (r != LNV_OK) goto fail;
            }
        } else {
            uint32_t need = 0u, en = 0u, k;
            int64_t cur_da = 0, cur_db = 0;
            if (m > UINT32_MAX / 2u) { r = LNV_ERR_LIMIT_EXCEEDED; goto fail; }
            need = m * 2u;
            if (need > ev_cap) {
                size_t old_b = 0u, new_b = 0u;
                PoLineEv_ *ne;
                if (lnv_mul_overflow_size((size_t)ev_cap, sizeof(PoLineEv_), &old_b) ||
                    lnv_mul_overflow_size((size_t)need, sizeof(PoLineEv_), &new_b)) {
                    r = LNV_ERR_LIMIT_EXCEEDED;
                    goto fail;
                }
                ne = (PoLineEv_ *)lnv_realloc(alloc, evs, old_b, new_b, LNV_ALIGNOF(PoLineEv_));
                if (ne == NULL) { r = LNV_ERR_OUT_OF_MEMORY; goto fail; }
                evs = ne;
                ev_cap = need;
            }
            for (k = g0; k < g1; ++k) {
                const PoEdge_ *e = &edges->data[keys[k].edge_idx];
                evs[en].p = e->a; evs[en].da = (int64_t)e->da;  evs[en].db = (int64_t)e->db;  en++;
                evs[en].p = e->b; evs[en].da = -(int64_t)e->da; evs[en].db = -(int64_t)e->db; en++;
            }
            qsort(evs, en, sizeof(PoLineEv_), po_line_ev_cmp_);
            for (k = 0u; k < en; ) {
                PoI2_ p_cur = evs[k].p;
                while (k < en && po_pt_eq_(evs[k].p, p_cur)) {
                    cur_da += evs[k].da;
                    cur_db += evs[k].db;
                    k++;
                }
                if (k < en && (cur_da != 0 || cur_db != 0)) {
                    PoEdge_ se;
                    if (cur_da > (int64_t)INT32_MAX || cur_da < (int64_t)INT32_MIN ||
                        cur_db > (int64_t)INT32_MAX || cur_db < (int64_t)INT32_MIN) {
                        r = LNV_ERR_LIMIT_EXCEEDED;
                        goto fail;
                    }
                    se.a = p_cur;
                    se.b = evs[k].p;
                    se.da = (int32_t)cur_da;
                    se.db = (int32_t)cur_db;
                    r = po_evec_push_(&out, se);
                    if (r != LNV_OK) goto fail;
                }
            }
        }
        g0 = g1;
    }

    if (evs != NULL && ev_cap > 0u) {
        lnv_free(alloc, evs, (size_t)ev_cap * sizeof(PoLineEv_), LNV_ALIGNOF(PoLineEv_));
    }
    lnv_free(alloc, keys, keys_bytes, LNV_ALIGNOF(PoLineKey_));
    po_evec_free_(edges);
    *edges = out;
    return LNV_OK;

fail:
    if (evs != NULL && ev_cap > 0u) {
        lnv_free(alloc, evs, (size_t)ev_cap * sizeof(PoLineEv_), LNV_ALIGNOF(PoLineEv_));
    }
    lnv_free(alloc, keys, keys_bytes, LNV_ALIGNOF(PoLineKey_));
    po_evec_free_(&out);
    return r;
}

static LnvResult po_collect_initial_hot_(const LnvAllocator *alloc, const PoEdgeVec_ *orig, PoPtVec_ *hot)
{
    PoBvh_ bvh = {alloc, NULL, 0u, NULL, 0u, 0u};
    uint32_t i;
    LnvResult r = LNV_OK;

    for (i = 0u; i < orig->count; ++i) {
        r = po_ptvec_push_(hot, orig->data[i].a); if (r != LNV_OK) return r;
        r = po_ptvec_push_(hot, orig->data[i].b); if (r != LNV_OK) return r;
    }
    r = po_bvh_build_edges_(alloc, orig, &bvh);
    if (r != LNV_OK) return r;

    for (i = 0u; i < orig->count; ++i) {
        const PoEdge_ *ei = &orig->data[i];
        int32_t ix0 = (int32_t)po_i64_min_(ei->a.x, ei->b.x);
        int32_t ix1 = (int32_t)po_i64_max_(ei->a.x, ei->b.x);
        int32_t iy0 = (int32_t)ei->a.y;
        int32_t iy1 = (int32_t)ei->b.y;
        int64_t d1x = ei->b.x - ei->a.x;
        int64_t d1y = ei->b.y - ei->a.y;
        uint32_t stk[64];
        uint32_t sp = 0u;
        if (bvh.node_count == 0u) break;
        stk[sp++] = 0u;
        while (sp > 0u) {
            const PoBvhNode_ *nd = &bvh.nodes[stk[--sp]];
            uint32_t k;
            if (nd->maxx < ix0 || nd->minx > ix1 || nd->maxy < iy0 || nd->miny > iy1) continue;
            if (nd->count == 0u) {
                stk[sp++] = nd->start;
                stk[sp++] = nd->right;
                continue;
            }
            for (k = nd->start; k < nd->start + nd->count; ++k) {
                uint32_t j = bvh.boxes[k].item;
                const PoEdge_ *ej;
                int64_t d2x, d2y, rx, ry;
                PoI128_ den, t_num, u_num;
                if (j <= i) continue;
                ej = &orig->data[j];
                if (bvh.boxes[k].maxx < ix0 || bvh.boxes[k].minx > ix1 ||
                    bvh.boxes[k].maxy < iy0 || bvh.boxes[k].miny > iy1) {
                    continue;
                }
                if (po_pt_eq_(ei->a, ej->a) || po_pt_eq_(ei->a, ej->b) ||
                    po_pt_eq_(ei->b, ej->a) || po_pt_eq_(ei->b, ej->b)) {
                    continue;
                }
                d2x = ej->b.x - ej->a.x;
                d2y = ej->b.y - ej->a.y;
                rx = ej->a.x - ei->a.x;
                ry = ej->a.y - ei->a.y;
                den = po_cross128_(d1x, d1y, d2x, d2y);
                if (po_i128_sgn_(den) == 0) continue;
                t_num = po_cross128_(rx, ry, d2x, d2y);
                u_num = po_cross128_(rx, ry, d1x, d1y);
                if (po_i128_sgn_(den) < 0) {
                    den = po_i128_neg_(den);
                    t_num = po_i128_neg_(t_num);
                    u_num = po_i128_neg_(u_num);
                }
                if (po_i128_sgn_(t_num) >= 0 && po_i128_cmp_(t_num, den) <= 0 &&
                    po_i128_sgn_(u_num) >= 0 && po_i128_cmp_(u_num, den) <= 0) {
                    /* Endpoint intersections are already hot pixels; skip to avoid queue blowup
                     * on dense T-junctions and coincident vertices (PR #397 item 2a). */
                    if (po_i128_sgn_(t_num) == 0 || po_i128_cmp_(t_num, den) == 0 ||
                        po_i128_sgn_(u_num) == 0 || po_i128_cmp_(u_num, den) == 0) {
                        continue;
                    }
                    PoI2_ h;
                    int64_t ox0 = po_i64_max_(ix0, bvh.boxes[k].minx);
                    int64_t ox1 = po_i64_min_(ix1, bvh.boxes[k].maxx);
                    int64_t oy0 = po_i64_max_(iy0, bvh.boxes[k].miny);
                    int64_t oy1 = po_i64_min_(iy1, bvh.boxes[k].maxy);
                    h.x = po_round_coord_(ei->a.x, d1x, t_num, den, ox0, ox1);
                    h.y = po_round_coord_(ei->a.y, d1y, t_num, den, oy0, oy1);
                    r = po_ptvec_push_(hot, h);
                    if (r != LNV_OK) { po_bvh_free_(&bvh); return r; }
                }
            }
        }
    }
    po_bvh_free_(&bvh);
    po_ptvec_sort_unique_(hot);
    return LNV_OK;
}

static LnvResult po_route_edges_hot_(const LnvAllocator *alloc,
                                     const PoEdgeVec_ *orig,
                                     const PoPtVec_ *hot,
                                     PoEdgeVec_ *out)
{
    PoBvh_ hbvh = {alloc, NULL, 0u, NULL, 0u, 0u};
    PoHitPt_ *hits = NULL;
    uint32_t hit_cap = 0u;
    uint32_t i;
    LnvResult r = po_bvh_build_points_(alloc, hot, &hbvh);
    if (r != LNV_OK) return r;

    for (i = 0u; i < orig->count; ++i) {
        const PoEdge_ *ei = &orig->data[i];
        int32_t ix0 = (int32_t)po_i64_min_(ei->a.x, ei->b.x);
        int32_t ix1 = (int32_t)po_i64_max_(ei->a.x, ei->b.x);
        int32_t iy0 = (int32_t)ei->a.y;
        int32_t iy1 = (int32_t)ei->b.y;
        int64_t dx = ei->b.x - ei->a.x;
        int64_t dy = ei->b.y - ei->a.y;
        uint32_t hit_n = 0u;
        uint32_t stk[64];
        uint32_t sp = 0u;

        if (hbvh.node_count > 0u) stk[sp++] = 0u;
        while (sp > 0u) {
            const PoBvhNode_ *nd = &hbvh.nodes[stk[--sp]];
            uint32_t k;
            if (nd->maxx < ix0 || nd->minx > ix1 || nd->maxy < iy0 || nd->miny > iy1) continue;
            if (nd->count == 0u) {
                stk[sp++] = nd->start;
                stk[sp++] = nd->right;
                continue;
            }
            for (k = nd->start; k < nd->start + nd->count; ++k) {
                PoI2_ h = hot->data[hbvh.boxes[k].item];
                if (h.x < ix0 || h.x > ix1 || h.y < iy0 || h.y > iy1) continue;
                if (po_pt_eq_(h, ei->a) || po_pt_eq_(h, ei->b)) continue;
                if (!po_seg_hits_pixel_(ei->a, ei->b, h)) continue;
                if (hit_n == hit_cap) {
                    uint32_t nc = (hit_cap == 0u) ? 32u : (hit_cap * 2u);
                    size_t old_b = 0u, new_b = 0u;
                    PoHitPt_ *nh;
                    if (lnv_mul_overflow_size((size_t)hit_cap, sizeof(PoHitPt_), &old_b) ||
                        lnv_mul_overflow_size((size_t)nc, sizeof(PoHitPt_), &new_b)) {
                        r = LNV_ERR_LIMIT_EXCEEDED;
                        goto done;
                    }
                    nh = (PoHitPt_ *)lnv_realloc(alloc, hits, old_b, new_b, LNV_ALIGNOF(PoHitPt_));
                    if (nh == NULL) { r = LNV_ERR_OUT_OF_MEMORY; goto done; }
                    hits = nh;
                    hit_cap = nc;
                }
                hits[hit_n].p = h;
                hits[hit_n].dot_key = po_dot128_(h.x - ei->a.x, h.y - ei->a.y, dx, dy);
                hit_n++;
            }
        }

        if (hit_n == 0u) {
            r = po_evec_push_(out, *ei);
            if (r != LNV_OK) goto done;
        } else {
            PoI2_ prev = ei->a;
            uint32_t hi;
            if (hit_n > 1u) qsort(hits, hit_n, sizeof(PoHitPt_), po_hit_cmp_);
            for (hi = 0u; hi < hit_n; ++hi) {
                r = po_emit_canon_subedge_(out, prev, hits[hi].p, ei->da, ei->db);
                if (r != LNV_OK) goto done;
                prev = hits[hi].p;
            }
            r = po_emit_canon_subedge_(out, prev, ei->b, ei->da, ei->db);
            if (r != LNV_OK) goto done;
        }
    }

done:
    if (hits != NULL && hit_cap > 0u) {
        lnv_free(alloc, hits, (size_t)hit_cap * sizeof(PoHitPt_), LNV_ALIGNOF(PoHitPt_));
    }
    po_bvh_free_(&hbvh);
    return r;
}

static LnvResult po_verify_and_split_collinear_(const LnvAllocator *alloc,
                                                PoEdgeVec_ *edges,
                                                PoPtVec_ *extra_hot,
                                                bool *out_has_crossing,
                                                bool *out_did_split)
{
    PoBvh_ bvh = {alloc, NULL, 0u, NULL, 0u, 0u};
    PoSplitVec_ splits = {alloc, NULL, 0u, 0u};
    uint32_t i;
    LnvResult r = LNV_OK;
    *out_has_crossing = false;
    *out_did_split = false;

    r = po_bvh_build_edges_(alloc, edges, &bvh);
    if (r != LNV_OK) return r;

    for (i = 0u; i < edges->count; ++i) {
        const PoEdge_ *ei = &edges->data[i];
        int32_t ix0 = (int32_t)po_i64_min_(ei->a.x, ei->b.x);
        int32_t ix1 = (int32_t)po_i64_max_(ei->a.x, ei->b.x);
        int32_t iy0 = (int32_t)ei->a.y;
        int32_t iy1 = (int32_t)ei->b.y;
        int64_t d1x = ei->b.x - ei->a.x;
        int64_t d1y = ei->b.y - ei->a.y;
        uint32_t stk[64];
        uint32_t sp = 0u;
        if (bvh.node_count == 0u) break;
        stk[sp++] = 0u;
        while (sp > 0u) {
            const PoBvhNode_ *nd = &bvh.nodes[stk[--sp]];
            uint32_t k;
            if (nd->maxx < ix0 || nd->minx > ix1 || nd->maxy < iy0 || nd->miny > iy1) continue;
            if (nd->count == 0u) {
                stk[sp++] = nd->start;
                stk[sp++] = nd->right;
                continue;
            }
            for (k = nd->start; k < nd->start + nd->count; ++k) {
                uint32_t j = bvh.boxes[k].item;
                const PoEdge_ *ej;
                int64_t d2x, d2y, rx, ry;
                PoI128_ den, t_num, u_num;
                if (j <= i) continue;
                ej = &edges->data[j];
                if (bvh.boxes[k].maxx < ix0 || bvh.boxes[k].minx > ix1 ||
                    bvh.boxes[k].maxy < iy0 || bvh.boxes[k].miny > iy1) {
                    continue;
                }
                d2x = ej->b.x - ej->a.x;
                d2y = ej->b.y - ej->a.y;
                rx = ej->a.x - ei->a.x;
                ry = ej->a.y - ei->a.y;
                den = po_cross128_(d1x, d1y, d2x, d2y);
                if (po_i128_sgn_(den) == 0) {
                    if (po_i128_sgn_(po_cross128_(rx, ry, d1x, d1y)) == 0) {
                        PoSplitPt_ sp_item;
                        if (po_pt_on_open_seg_(ej->a, ei->a, ei->b)) {
                            sp_item.edge_idx = i; sp_item.p = ej->a; sp_item.t_key = po_proj_t_(ei->a, ei->b, ej->a);
                            r = po_svec_push_(&splits, sp_item); if (r != LNV_OK) goto done;
                        }
                        if (po_pt_on_open_seg_(ej->b, ei->a, ei->b)) {
                            sp_item.edge_idx = i; sp_item.p = ej->b; sp_item.t_key = po_proj_t_(ei->a, ei->b, ej->b);
                            r = po_svec_push_(&splits, sp_item); if (r != LNV_OK) goto done;
                        }
                        if (po_pt_on_open_seg_(ei->a, ej->a, ej->b)) {
                            sp_item.edge_idx = j; sp_item.p = ei->a; sp_item.t_key = po_proj_t_(ej->a, ej->b, ei->a);
                            r = po_svec_push_(&splits, sp_item); if (r != LNV_OK) goto done;
                        }
                        if (po_pt_on_open_seg_(ei->b, ej->a, ej->b)) {
                            sp_item.edge_idx = j; sp_item.p = ei->b; sp_item.t_key = po_proj_t_(ej->a, ej->b, ei->b);
                            r = po_svec_push_(&splits, sp_item); if (r != LNV_OK) goto done;
                        }
                    }
                    continue;
                }
                if (po_pt_eq_(ei->a, ej->a) || po_pt_eq_(ei->a, ej->b) ||
                    po_pt_eq_(ei->b, ej->a) || po_pt_eq_(ei->b, ej->b)) {
                    continue;
                }
                t_num = po_cross128_(rx, ry, d2x, d2y);
                u_num = po_cross128_(rx, ry, d1x, d1y);
                if (po_i128_sgn_(den) < 0) {
                    den = po_i128_neg_(den);
                    t_num = po_i128_neg_(t_num);
                    u_num = po_i128_neg_(u_num);
                }
                if (po_i128_sgn_(t_num) >= 0 && po_i128_cmp_(t_num, den) <= 0 &&
                    po_i128_sgn_(u_num) >= 0 && po_i128_cmp_(u_num, den) <= 0) {
                    int ts = po_i128_sgn_(t_num);
                    int tc = po_i128_cmp_(t_num, den);
                    int us = po_i128_sgn_(u_num);
                    int uc = po_i128_cmp_(u_num, den);
                    bool t_end = (ts == 0 || tc == 0);
                    bool u_end = (us == 0 || uc == 0);
                    if (t_end && u_end) continue;
                    if (u_end && !t_end) {
                        PoSplitPt_ sp_item;
                        sp_item.edge_idx = i;
                        sp_item.p = (us == 0) ? ej->a : ej->b;
                        sp_item.t_key = po_proj_t_(ei->a, ei->b, sp_item.p);
                        r = po_svec_push_(&splits, sp_item);
                        if (r != LNV_OK) goto done;
                    } else if (t_end && !u_end) {
                        PoSplitPt_ sp_item;
                        sp_item.edge_idx = j;
                        sp_item.p = (ts == 0) ? ei->a : ei->b;
                        sp_item.t_key = po_proj_t_(ej->a, ej->b, sp_item.p);
                        r = po_svec_push_(&splits, sp_item);
                        if (r != LNV_OK) goto done;
                    } else {
                        PoI2_ h;
                        int64_t ox0 = po_i64_max_(ix0, bvh.boxes[k].minx);
                        int64_t ox1 = po_i64_min_(ix1, bvh.boxes[k].maxx);
                        int64_t oy0 = po_i64_max_(iy0, bvh.boxes[k].miny);
                        int64_t oy1 = po_i64_min_(iy1, bvh.boxes[k].maxy);
                        h.x = po_round_coord_(ei->a.x, d1x, t_num, den, ox0, ox1);
                        h.y = po_round_coord_(ei->a.y, d1y, t_num, den, oy0, oy1);
                        r = po_ptvec_push_(extra_hot, h);
                        if (r != LNV_OK) goto done;
                        *out_has_crossing = true;
                    }
                }
            }
        }
    }

    if (!*out_has_crossing && splits.count > 0u) {
        PoEdgeVec_ next = {alloc, NULL, 0u, 0u};
        uint32_t s_idx = 0u;
        qsort(splits.data, splits.count, sizeof(PoSplitPt_), po_split_cmp_);
        for (i = 0u; i < edges->count; ++i) {
            const PoEdge_ *ei = &edges->data[i];
            PoI2_ prev = ei->a;
            while (s_idx < splits.count && splits.data[s_idx].edge_idx == i) {
                PoI2_ cur = splits.data[s_idx++].p;
                if (!po_pt_eq_(prev, cur)) {
                    r = po_emit_canon_subedge_(&next, prev, cur, ei->da, ei->db);
                    if (r != LNV_OK) { po_evec_free_(&next); goto done; }
                    prev = cur;
                }
            }
            r = po_emit_canon_subedge_(&next, prev, ei->b, ei->da, ei->db);
            if (r != LNV_OK) { po_evec_free_(&next); goto done; }
        }
        po_edge_merge_and_prune_(&next);
        po_evec_free_(edges);
        *edges = next;
        *out_did_split = true;
    }

done:
    po_svec_free_(&splits);
    po_bvh_free_(&bvh);
    return r;
}

static LnvResult po_split_and_merge_edges_(const LnvAllocator *alloc, PoEdgeVec_ *edges)
{
    PoEdgeVec_ orig = *edges;
    PoPtVec_ hot = {alloc, NULL, 0u, 0u};
    PoEdgeVec_ work = {alloc, NULL, 0u, 0u};
    uint32_t pass;
    LnvResult r;

    edges->data = NULL;
    edges->count = 0u;
    edges->cap = 0u;
    if (orig.count == 0u) {
        po_evec_free_(&orig);
        return LNV_OK;
    }

    /* Collapse identical duplicates and collinear overlapping segments before hot-pixel
     * collection and routing (PR #397 item 2b/2c). */
    po_edge_merge_and_prune_(&orig);
    r = po_merge_collinear_edges_(alloc, &orig);
    if (r != LNV_OK) goto fail;
    if (orig.count == 0u) {
        po_evec_free_(&orig);
        return LNV_OK;
    }

    r = po_collect_initial_hot_(alloc, &orig, &hot);
    if (r != LNV_OK) goto fail;

    /* Hobby hot-pixel snap-rounding always routes the ORIGINAL unsplit edges through the
     * monotonically-growing hot pixel set, avoiding iterative drift/oscillation. */
    for (pass = 0u; pass < 8u; ++pass) {
        uint32_t prev_hot_n = hot.count;
        uint32_t col_pass;
        bool converged = false;
        bool need_resnap = false;

        po_evec_free_(&work);
        r = po_route_edges_hot_(alloc, &orig, &hot, &work);
        if (r != LNV_OK) goto fail;
        po_edge_merge_and_prune_(&work);

        for (col_pass = 0u; col_pass < 4u; ++col_pass) {
            bool has_crossing = false;
            bool did_split = false;
            r = po_verify_and_split_collinear_(alloc, &work, &hot, &has_crossing, &did_split);
            if (r != LNV_OK) goto fail;
            if (has_crossing) {
                po_ptvec_sort_unique_(&hot);
                if (hot.count <= prev_hot_n) {
                    r = LNV_ERR_LIMIT_EXCEEDED;
                    goto fail;
                }
                need_resnap = true;
                break;
            }
            if (!did_split) {
                converged = true;
                break;
            }
        }
        if (converged) {
            po_evec_free_(&orig);
            po_ptvec_free_(&hot);
            *edges = work;
            return LNV_OK;
        }
        if (!need_resnap) {
            r = LNV_ERR_LIMIT_EXCEEDED;
            goto fail;
        }
    }

    r = LNV_ERR_LIMIT_EXCEEDED;
fail:
    po_evec_free_(&work);
    po_ptvec_free_(&hot);
    po_evec_free_(&orig);
    return r;
}

static bool po_fill_hit_(LnvFillRule rule, int64_t winding)
{
    if (rule == LNV_FILL_EVEN_ODD) return (winding & 1) != 0;
    return winding != 0;
}

static bool po_bool_eval_(LnvPathBoolOp op, bool a_in, bool b_in)
{
    switch (op) {
        case LNV_PATH_BOOL_UNION:     return a_in || b_in;
        case LNV_PATH_BOOL_DIFF:      return a_in && !b_in;
        case LNV_PATH_BOOL_INTERSECT: return a_in && b_in;
        case LNV_PATH_BOOL_XOR:       return a_in != b_in;
        default:                      return false;
    }
}

typedef struct PoDirEdge_ {
    PoI2_ u;
    PoI2_ v;
    bool used;
} PoDirEdge_;

typedef struct PoDirVec_ {
    const LnvAllocator *alloc;
    PoDirEdge_ *data;
    uint32_t count;
    uint32_t cap;
} PoDirVec_;

static void po_dvec_free_(PoDirVec_ *v)
{
    if (v->data != NULL && v->cap > 0u) {
        lnv_free(v->alloc, v->data, (size_t)v->cap * sizeof(PoDirEdge_), LNV_ALIGNOF(PoDirEdge_));
    }
    v->data = NULL;
    v->count = 0u;
    v->cap = 0u;
}

static LnvResult po_dvec_push_(PoDirVec_ *v, PoDirEdge_ e)
{
    if (v->count >= PO_MAX_WORK_EDGES_) return LNV_ERR_LIMIT_EXCEEDED;
    if (v->count == v->cap) {
        uint32_t nc = v->cap == 0u ? 64u : v->cap;
        size_t old_b = 0u, new_b = 0u;
        PoDirEdge_ *nd;
        if (v->cap > 0u) nc = (v->cap > PO_MAX_WORK_EDGES_ / 2u) ? PO_MAX_WORK_EDGES_ : v->cap * 2u;
        if (nc <= v->cap) return LNV_ERR_LIMIT_EXCEEDED;
        if (lnv_mul_overflow_size((size_t)v->cap, sizeof(PoDirEdge_), &old_b) ||
            lnv_mul_overflow_size((size_t)nc, sizeof(PoDirEdge_), &new_b)) {
            return LNV_ERR_LIMIT_EXCEEDED;
        }
        nd = (PoDirEdge_ *)lnv_realloc(v->alloc, v->data, old_b, new_b, LNV_ALIGNOF(PoDirEdge_));
        if (nd == NULL) return LNV_ERR_OUT_OF_MEMORY;
        v->data = nd;
        v->cap = nc;
    }
    v->data[v->count++] = e;
    return LNV_OK;
}

static int po_dir_cmp_u_(const void *pa, const void *pb)
{
    const PoDirEdge_ *ea = (const PoDirEdge_ *)pa;
    const PoDirEdge_ *eb = (const PoDirEdge_ *)pb;
    int c = po_pt_cmp_yx_(ea->u, eb->u);
    if (c != 0) return c;
    return po_pt_cmp_yx_(ea->v, eb->v);
}

/* Choose outgoing vector making the rightmost turn (smallest CCW angle from `back` = prev - cur,
 * equivalently largest CW angle) so contours sharing a vertex hug the interior on the right in
 * y-down without crossing each other. */
static bool po_turn_cw_better_(int64_t bx, int64_t by,
                               int64_t ax, int64_t ay,
                               int64_t cx, int64_t cy)
{
    PoI128_ ba_cr = po_cross128_(bx, by, ax, ay);
    PoI128_ bc_cr = po_cross128_(bx, by, cx, cy);
    PoI128_ ba_dt = po_dot128_(bx, by, ax, ay);
    PoI128_ bc_dt = po_dot128_(bx, by, cx, cy);
    int sa = po_i128_sgn_(ba_cr);
    int sc = po_i128_sgn_(bc_cr);
    int ha = (sa > 0 || (sa == 0 && po_i128_sgn_(ba_dt) > 0)) ? 0 : 1;
    int hc = (sc > 0 || (sc == 0 && po_i128_sgn_(bc_dt) > 0)) ? 0 : 1;
    if (hc != ha) return hc > ha;
    return po_i128_sgn_(po_cross128_(ax, ay, cx, cy)) > 0;
}

static int32_t po_find_first_outgoing_(const PoDirVec_ *dirs, PoI2_ u)
{
    uint32_t lo = 0u, hi = dirs->count;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        if (po_pt_cmp_yx_(dirs->data[mid].u, u) < 0) lo = mid + 1u;
        else hi = mid;
    }
    if (lo < dirs->count && po_pt_eq_(dirs->data[lo].u, u)) return (int32_t)lo;
    return -1;
}

static LnvResult po_chain_and_emit_(const LnvAllocator *alloc,
                                    PoDirVec_ *dirs,
                                    LnvPathOwned *out_path)
{
    uint32_t i;
    PoI2_ *ring = NULL;
    uint32_t ring_cap = 0u;
    size_t ring_bytes = 0u;
    LnvResult r = LNV_OK;

    out_path->verb_count = 0u;
    out_path->point_count = 0u;
    out_path->fill_rule = LNV_FILL_NONZERO;
    if (dirs->count == 0u) {
        out_path->size = (uint32_t)sizeof(LnvPathOwned);
        out_path->alloc = alloc;
        return LNV_OK;
    }

    qsort(dirs->data, dirs->count, sizeof(PoDirEdge_), po_dir_cmp_u_);

    ring_cap = dirs->count + 1u;
    if (ring_cap > LNV_PATH_OPS_MAX_OUTPUT_POINTS + 1u) {
        r = LNV_ERR_LIMIT_EXCEEDED;
        goto fail;
    }
    if (lnv_mul_overflow_size((size_t)ring_cap, sizeof(PoI2_), &ring_bytes)) {
        r = LNV_ERR_LIMIT_EXCEEDED;
        goto fail;
    }
    ring = (PoI2_ *)lnv_alloc(alloc, ring_bytes, LNV_ALIGNOF(PoI2_));
    if (ring == NULL) {
        r = LNV_ERR_OUT_OF_MEMORY;
        goto fail;
    }

    for (i = 0u; i < dirs->count; ++i) {
        uint32_t rc = 0u;
        uint32_t cur_e = i;
        PoI2_ start_u, prev_u, cur_v;
        uint32_t clean_n, k;
        if (dirs->data[i].used) continue;

        start_u = dirs->data[i].u;
        ring[rc++] = start_u;
        dirs->data[cur_e].used = true;
        prev_u = start_u;
        cur_v = dirs->data[cur_e].v;

        while (!po_pt_eq_(cur_v, start_u)) {
            int32_t first = po_find_first_outgoing_(dirs, cur_v);
            int32_t best = -1;
            int64_t bx = prev_u.x - cur_v.x;
            int64_t by = prev_u.y - cur_v.y;
            uint32_t s;
            if (first < 0) break;
            for (s = (uint32_t)first; s < dirs->count && po_pt_eq_(dirs->data[s].u, cur_v); ++s) {
                if (dirs->data[s].used) continue;
                if (best < 0) {
                    best = (int32_t)s;
                } else {
                    int64_t ax = dirs->data[best].v.x - cur_v.x;
                    int64_t ay = dirs->data[best].v.y - cur_v.y;
                    int64_t cx = dirs->data[s].v.x - cur_v.x;
                    int64_t cy = dirs->data[s].v.y - cur_v.y;
                    if (po_turn_cw_better_(bx, by, ax, ay, cx, cy)) {
                        best = (int32_t)s;
                    }
                }
            }
            if (best < 0 || rc >= ring_cap) break;
            ring[rc++] = cur_v;
            dirs->data[best].used = true;
            prev_u = cur_v;
            cur_v = dirs->data[best].v;
        }

        if (!po_pt_eq_(cur_v, start_u) || rc < 3u) {
            /* Never silently drop an unclosed or degenerate directed chain as LNV_OK. */
            r = LNV_ERR_LIMIT_EXCEEDED;
            goto fail;
        }

        /* Remove collinear consecutive vertices around the closed ring. */
        clean_n = rc;
        {
            bool changed = true;
            while (changed && clean_n >= 3u) {
                uint32_t w = 0u;
                changed = false;
                for (k = 0u; k < clean_n; ++k) {
                    PoI2_ p = ring[(k + clean_n - 1u) % clean_n];
                    PoI2_ c = ring[k];
                    PoI2_ n = ring[(k + 1u) % clean_n];
                    int64_t ux = c.x - p.x, uy = c.y - p.y;
                    int64_t vx = n.x - c.x, vy = n.y - c.y;
                    if (po_i128_sgn_(po_cross128_(ux, uy, vx, vy)) == 0 &&
                        po_i128_sgn_(po_dot128_(ux, uy, vx, vy)) >= 0) {
                        changed = true;
                    } else {
                        ring[w++] = c;
                    }
                }
                clean_n = w;
            }
        }
        if (clean_n < 3u) continue;

        /* Skip zero-area degenerate rings. */
        {
            PoI128_ area2 = po_i128_from_i64_(0);
            for (k = 0u; k < clean_n; ++k) {
                PoI2_ p = ring[k];
                PoI2_ n = ring[(k + 1u) % clean_n];
                area2 = po_i128_add_(area2, po_cross128_(p.x, p.y, n.x, n.y));
            }
            if (po_i128_sgn_(area2) == 0) continue;
        }

        for (k = 0u; k < clean_n; ++k) {
            LnvVec2 pt = po_v2_((double)ring[k].x / PO_SCALE_, (double)ring[k].y / PO_SCALE_);
            r = po_out_push_verb_(alloc, out_path, (LnvPathVerb)(k == 0u ? LNV_PATH_MOVE_TO : LNV_PATH_LINE_TO), &pt, 1u);
            if (r != LNV_OK) goto fail;
        }
        r = po_out_push_verb_(alloc, out_path, LNV_PATH_CLOSE, NULL, 0u);
        if (r != LNV_OK) goto fail;
    }

    lnv_free(alloc, ring, ring_bytes, LNV_ALIGNOF(PoI2_));
    return LNV_OK;

fail:
    if (ring != NULL) lnv_free(alloc, ring, ring_bytes, LNV_ALIGNOF(PoI2_));
    po_out_fail_(out_path);
    return r;
}

/* ==== O(E log E) scanline + parent-pointer augmented treap for winding classification ========== */

#define PO_TR_NONE_ UINT32_MAX

typedef struct PoTrNode_ {
    uint32_t left;
    uint32_t right;
    uint32_t parent;
    uint32_t prio;
    uint32_t edge_idx;
    int64_t da;
    int64_t db;
    int64_t sum_da;
    int64_t sum_db;
} PoTrNode_;

typedef struct PoSweepEvent_ {
    int64_t pos;    /* exact doubled coordinate (2*y or 2*x, or midpoint a+b) */
    uint32_t kind;  /* 0 = DEL, 1 = ADD, 2 = QUERY */
    uint32_t edge_idx;
} PoSweepEvent_;

static int po_sweep_ev_cmp_(const void *pa, const void *pb)
{
    const PoSweepEvent_ *a = (const PoSweepEvent_ *)pa;
    const PoSweepEvent_ *b = (const PoSweepEvent_ *)pb;
    if (a->pos < b->pos) return -1;
    if (a->pos > b->pos) return 1;
    if (a->kind < b->kind) return -1;
    if (a->kind > b->kind) return 1;
    if (a->edge_idx < b->edge_idx) return -1;
    if (a->edge_idx > b->edge_idx) return 1;
    return 0;
}

static uint32_t po_tr_next_prio_(uint32_t *state)
{
    uint32_t x = *state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *state = x;
    return x;
}

static void po_tr_pull_(PoTrNode_ *nodes, uint32_t idx)
{
    PoTrNode_ *n = &nodes[idx];
    int64_t sda = n->da;
    int64_t sdb = n->db;
    if (n->left != PO_TR_NONE_) {
        sda += nodes[n->left].sum_da;
        sdb += nodes[n->left].sum_db;
    }
    if (n->right != PO_TR_NONE_) {
        sda += nodes[n->right].sum_da;
        sdb += nodes[n->right].sum_db;
    }
    n->sum_da = sda;
    n->sum_db = sdb;
}

static void po_tr_rot_left_(PoTrNode_ *nodes, uint32_t *root, uint32_t x)
{
    uint32_t y = nodes[x].right;
    uint32_t p = nodes[x].parent;
    nodes[x].right = nodes[y].left;
    if (nodes[y].left != PO_TR_NONE_) nodes[nodes[y].left].parent = x;
    nodes[y].left = x;
    nodes[x].parent = y;
    nodes[y].parent = p;
    if (p == PO_TR_NONE_) *root = y;
    else if (nodes[p].left == x) nodes[p].left = y;
    else nodes[p].right = y;
    po_tr_pull_(nodes, x);
    po_tr_pull_(nodes, y);
}

static void po_tr_rot_right_(PoTrNode_ *nodes, uint32_t *root, uint32_t x)
{
    uint32_t y = nodes[x].left;
    uint32_t p = nodes[x].parent;
    nodes[x].left = nodes[y].right;
    if (nodes[y].right != PO_TR_NONE_) nodes[nodes[y].right].parent = x;
    nodes[y].right = x;
    nodes[x].parent = y;
    nodes[y].parent = p;
    if (p == PO_TR_NONE_) *root = y;
    else if (nodes[p].left == x) nodes[p].left = y;
    else nodes[p].right = y;
    po_tr_pull_(nodes, x);
    po_tr_pull_(nodes, y);
}

typedef int (*PoEdgeAtCmpFn_)(const PoEdgeVec_ *edges, uint32_t i1, uint32_t i2, int64_t pos2);

static int po_cmp_nonhoriz_at_y_(const PoEdgeVec_ *edges, uint32_t i1, uint32_t i2, int64_t y2)
{
    const PoEdge_ *e1 = &edges->data[i1];
    const PoEdge_ *e2 = &edges->data[i2];
    int64_t dx1 = e1->b.x - e1->a.x, dy1 = e1->b.y - e1->a.y;
    int64_t dx2 = e2->b.x - e2->a.x, dy2 = e2->b.y - e2->a.y;
    PoI128_ x1_num = po_i128_add_(po_i128_mul64_(2 * e1->a.x, dy1), po_i128_mul64_(y2 - 2 * e1->a.y, dx1));
    PoI128_ x2_num = po_i128_add_(po_i128_mul64_(2 * e2->a.x, dy2), po_i128_mul64_(y2 - 2 * e2->a.y, dx2));
    int c = po_i128_cmp_(po_i128_mul_i64_(x1_num, dy2), po_i128_mul_i64_(x2_num, dy1));
    if (c != 0) return c;
    c = po_i128_cmp_(po_i128_mul64_(dx1, dy2), po_i128_mul64_(dx2, dy1));
    if (c != 0) return c;
    return (i1 < i2) ? -1 : ((i1 > i2) ? 1 : 0);
}

static int po_cmp_horiz_at_x_(const PoEdgeVec_ *edges, uint32_t i1, uint32_t i2, int64_t x2)
{
    const PoEdge_ *e1 = &edges->data[i1];
    const PoEdge_ *e2 = &edges->data[i2];
    int64_t lx1, ly1, rx1, ry1, lx2, ly2, rx2, ry2;
    int64_t dx1, dy1, dx2, dy2;
    PoI128_ y1_num, y2_num;
    int c;
    if (e1->a.x < e1->b.x) { lx1 = e1->a.x; ly1 = e1->a.y; rx1 = e1->b.x; ry1 = e1->b.y; }
    else { lx1 = e1->b.x; ly1 = e1->b.y; rx1 = e1->a.x; ry1 = e1->a.y; }
    if (e2->a.x < e2->b.x) { lx2 = e2->a.x; ly2 = e2->a.y; rx2 = e2->b.x; ry2 = e2->b.y; }
    else { lx2 = e2->b.x; ly2 = e2->b.y; rx2 = e2->a.x; ry2 = e2->a.y; }
    dx1 = rx1 - lx1; dy1 = ry1 - ly1;
    dx2 = rx2 - lx2; dy2 = ry2 - ly2;
    y1_num = po_i128_add_(po_i128_mul64_(2 * ly1, dx1), po_i128_mul64_(x2 - 2 * lx1, dy1));
    y2_num = po_i128_add_(po_i128_mul64_(2 * ly2, dx2), po_i128_mul64_(x2 - 2 * lx2, dy2));
    c = po_i128_cmp_(po_i128_mul_i64_(y1_num, dx2), po_i128_mul_i64_(y2_num, dx1));
    if (c != 0) return c;
    c = po_i128_cmp_(po_i128_mul64_(dy1, dx2), po_i128_mul64_(dy2, dx1));
    if (c != 0) return c;
    return (i1 < i2) ? -1 : ((i1 > i2) ? 1 : 0);
}

static void po_tr_insert_(PoTrNode_ *nodes, uint32_t *root, uint32_t idx,
                          const PoEdgeVec_ *edges, PoEdgeAtCmpFn_ cmp_fn, int64_t pos2)
{
    uint32_t cur = *root;
    uint32_t parent = PO_TR_NONE_;
    bool go_left = false;
    while (cur != PO_TR_NONE_) {
        parent = cur;
        if (cmp_fn(edges, nodes[idx].edge_idx, nodes[cur].edge_idx, pos2) < 0) {
            go_left = true;
            cur = nodes[cur].left;
        } else {
            go_left = false;
            cur = nodes[cur].right;
        }
    }
    nodes[idx].parent = parent;
    nodes[idx].left = PO_TR_NONE_;
    nodes[idx].right = PO_TR_NONE_;
    nodes[idx].sum_da = nodes[idx].da;
    nodes[idx].sum_db = nodes[idx].db;
    if (parent == PO_TR_NONE_) {
        *root = idx;
        return;
    }
    if (go_left) nodes[parent].left = idx;
    else nodes[parent].right = idx;
    while (nodes[idx].parent != PO_TR_NONE_ && nodes[idx].prio < nodes[nodes[idx].parent].prio) {
        uint32_t p = nodes[idx].parent;
        if (nodes[p].left == idx) po_tr_rot_right_(nodes, root, p);
        else po_tr_rot_left_(nodes, root, p);
    }
    for (cur = nodes[idx].parent; cur != PO_TR_NONE_; cur = nodes[cur].parent) {
        po_tr_pull_(nodes, cur);
    }
}

static void po_tr_erase_(PoTrNode_ *nodes, uint32_t *root, uint32_t idx)
{
    uint32_t p, cur;
    while (nodes[idx].left != PO_TR_NONE_ || nodes[idx].right != PO_TR_NONE_) {
        uint32_t l = nodes[idx].left;
        uint32_t r = nodes[idx].right;
        if (l == PO_TR_NONE_) {
            po_tr_rot_left_(nodes, root, idx);
        } else if (r == PO_TR_NONE_) {
            po_tr_rot_right_(nodes, root, idx);
        } else if (nodes[l].prio < nodes[r].prio) {
            po_tr_rot_right_(nodes, root, idx);
        } else {
            po_tr_rot_left_(nodes, root, idx);
        }
    }
    p = nodes[idx].parent;
    if (p == PO_TR_NONE_) {
        *root = PO_TR_NONE_;
    } else if (nodes[p].left == idx) {
        nodes[p].left = PO_TR_NONE_;
    } else {
        nodes[p].right = PO_TR_NONE_;
    }
    nodes[idx].parent = PO_TR_NONE_;
    for (cur = p; cur != PO_TR_NONE_; cur = nodes[cur].parent) {
        po_tr_pull_(nodes, cur);
    }
}

static void po_tr_prefix_before_(const PoTrNode_ *nodes, uint32_t idx, int64_t *out_da, int64_t *out_db)
{
    int64_t sda = 0;
    int64_t sdb = 0;
    uint32_t cur = idx;
    if (nodes[idx].left != PO_TR_NONE_) {
        sda += nodes[nodes[idx].left].sum_da;
        sdb += nodes[nodes[idx].left].sum_db;
    }
    while (nodes[cur].parent != PO_TR_NONE_) {
        uint32_t p = nodes[cur].parent;
        if (nodes[p].right == cur) {
            sda += nodes[p].da;
            sdb += nodes[p].db;
            if (nodes[p].left != PO_TR_NONE_) {
                sda += nodes[nodes[p].left].sum_da;
                sdb += nodes[nodes[p].left].sum_db;
            }
        }
        cur = p;
    }
    *out_da = sda;
    *out_db = sdb;
}

static LnvResult po_eval_boolean_edges_(const LnvAllocator *alloc,
                                        PoEdgeVec_ *edges,
                                        LnvFillRule a_rule,
                                        LnvFillRule b_rule,
                                        LnvPathBoolOp op,
                                        LnvPathOwned *out_path)
{
    PoDirVec_ dirs = {alloc, NULL, 0u, 0u};
    PoTrNode_ *nodes = NULL;
    PoSweepEvent_ *evs = NULL;
    size_t nodes_bytes = 0u, evs_bytes = 0u;
    uint32_t ev_cap = 0u, ev_n = 0u, root = PO_TR_NONE_, rng = 0x9e3779b9u;
    uint32_t i, horiz_count = 0u;
    LnvResult r;

    r = po_split_and_merge_edges_(alloc, edges);
    if (r != LNV_OK) {
        po_out_fail_(out_path);
        return r;
    }
    if (edges->count == 0u) {
        r = po_chain_and_emit_(alloc, &dirs, out_path);
        po_dvec_free_(&dirs);
        return r;
    }

    if (edges->count > PO_MAX_WORK_EDGES_ ||
        lnv_mul_overflow_size((size_t)edges->count, 3u, &evs_bytes) ||
        evs_bytes > (size_t)UINT32_MAX) {
        po_out_fail_(out_path);
        return LNV_ERR_LIMIT_EXCEEDED;
    }
    ev_cap = (uint32_t)evs_bytes;
    if (lnv_mul_overflow_size((size_t)edges->count, sizeof(PoTrNode_), &nodes_bytes) ||
        lnv_mul_overflow_size((size_t)ev_cap, sizeof(PoSweepEvent_), &evs_bytes)) {
        po_out_fail_(out_path);
        return LNV_ERR_LIMIT_EXCEEDED;
    }
    nodes = (PoTrNode_ *)lnv_alloc(alloc, nodes_bytes, LNV_ALIGNOF(PoTrNode_));
    evs = (PoSweepEvent_ *)lnv_alloc(alloc, evs_bytes, LNV_ALIGNOF(PoSweepEvent_));
    if (nodes == NULL || evs == NULL) {
        if (nodes != NULL) lnv_free(alloc, nodes, nodes_bytes, LNV_ALIGNOF(PoTrNode_));
        if (evs != NULL) lnv_free(alloc, evs, evs_bytes, LNV_ALIGNOF(PoSweepEvent_));
        po_out_fail_(out_path);
        return LNV_ERR_OUT_OF_MEMORY;
    }

    /* Pass 1: sweep non-horizontal edges along y (exact doubled coords). */
    for (i = 0u; i < edges->count; ++i) {
        const PoEdge_ *e = &edges->data[i];
        if (e->a.y < e->b.y) {
            nodes[i].left = PO_TR_NONE_;
            nodes[i].right = PO_TR_NONE_;
            nodes[i].parent = PO_TR_NONE_;
            nodes[i].prio = po_tr_next_prio_(&rng);
            nodes[i].edge_idx = i;
            nodes[i].da = (int64_t)e->da;
            nodes[i].db = (int64_t)e->db;
            nodes[i].sum_da = (int64_t)e->da;
            nodes[i].sum_db = (int64_t)e->db;
            evs[ev_n].pos = 2 * e->a.y; evs[ev_n].kind = 1u; evs[ev_n].edge_idx = i; ev_n++;
            evs[ev_n].pos = e->a.y + e->b.y; evs[ev_n].kind = 2u; evs[ev_n].edge_idx = i; ev_n++;
            evs[ev_n].pos = 2 * e->b.y; evs[ev_n].kind = 0u; evs[ev_n].edge_idx = i; ev_n++;
        } else {
            horiz_count++;
        }
    }
    if (ev_n > 0u) {
        qsort(evs, ev_n, sizeof(PoSweepEvent_), po_sweep_ev_cmp_);
        for (i = 0u; i < ev_n; ++i) {
            uint32_t ei = evs[i].edge_idx;
            if (evs[i].kind == 0u) {
                po_tr_erase_(nodes, &root, ei);
            } else if (evs[i].kind == 1u) {
                po_tr_insert_(nodes, &root, ei, edges, po_cmp_nonhoriz_at_y_, evs[i].pos);
            } else {
                const PoEdge_ *e = &edges->data[ei];
                int64_t sda = 0, sdb = 0, wa_l, wb_l, wa_r, wb_r;
                bool in_side0, in_side1;
                PoDirEdge_ de;
                po_tr_prefix_before_(nodes, ei, &sda, &sdb);
                wa_l = -sda;
                wb_l = -sdb;
                wa_r = wa_l - e->da;
                wb_r = wb_l - e->db;
                in_side0 = po_bool_eval_(op, po_fill_hit_(a_rule, wa_l), po_fill_hit_(b_rule, wb_l));
                in_side1 = po_bool_eval_(op, po_fill_hit_(a_rule, wa_r), po_fill_hit_(b_rule, wb_r));
                if (in_side0 == in_side1) continue;
                if (in_side0 && !in_side1) { de.u = e->a; de.v = e->b; }
                else { de.u = e->b; de.v = e->a; }
                de.used = false;
                r = po_dvec_push_(&dirs, de);
                if (r != LNV_OK) goto fail;
            }
        }
    }

    /* Pass 2: sweep non-vertical edges along x (only needed if horizontal edges exist). */
    if (horiz_count > 0u) {
        ev_n = 0u;
        root = PO_TR_NONE_;
        for (i = 0u; i < edges->count; ++i) {
            const PoEdge_ *e = &edges->data[i];
            int64_t lx, rx, fda, fdb;
            if (e->a.x == e->b.x) continue;
            if (e->a.x < e->b.x) {
                lx = e->a.x; rx = e->b.x; fda = (int64_t)e->da; fdb = (int64_t)e->db;
            } else {
                lx = e->b.x; rx = e->a.x; fda = -(int64_t)e->da; fdb = -(int64_t)e->db;
            }
            nodes[i].left = PO_TR_NONE_;
            nodes[i].right = PO_TR_NONE_;
            nodes[i].parent = PO_TR_NONE_;
            nodes[i].prio = po_tr_next_prio_(&rng);
            nodes[i].edge_idx = i;
            nodes[i].da = fda;
            nodes[i].db = fdb;
            nodes[i].sum_da = fda;
            nodes[i].sum_db = fdb;
            evs[ev_n].pos = 2 * lx; evs[ev_n].kind = 1u; evs[ev_n].edge_idx = i; ev_n++;
            if (e->a.y == e->b.y) {
                evs[ev_n].pos = lx + rx; evs[ev_n].kind = 2u; evs[ev_n].edge_idx = i; ev_n++;
            }
            evs[ev_n].pos = 2 * rx; evs[ev_n].kind = 0u; evs[ev_n].edge_idx = i; ev_n++;
        }
        qsort(evs, ev_n, sizeof(PoSweepEvent_), po_sweep_ev_cmp_);
        for (i = 0u; i < ev_n; ++i) {
            uint32_t ei = evs[i].edge_idx;
            if (evs[i].kind == 0u) {
                po_tr_erase_(nodes, &root, ei);
            } else if (evs[i].kind == 1u) {
                po_tr_insert_(nodes, &root, ei, edges, po_cmp_horiz_at_x_, evs[i].pos);
            } else {
                const PoEdge_ *e = &edges->data[ei];
                int64_t wa_up = 0, wb_up = 0, wa_dn, wb_dn;
                bool in_side0, in_side1;
                PoDirEdge_ de;
                po_tr_prefix_before_(nodes, ei, &wa_up, &wb_up);
                wa_dn = wa_up + e->da;
                wb_dn = wb_up + e->db;
                in_side0 = po_bool_eval_(op, po_fill_hit_(a_rule, wa_up), po_fill_hit_(b_rule, wb_up));
                in_side1 = po_bool_eval_(op, po_fill_hit_(a_rule, wa_dn), po_fill_hit_(b_rule, wb_dn));
                if (in_side0 == in_side1) continue;
                if (in_side1 && !in_side0) { de.u = e->a; de.v = e->b; }
                else { de.u = e->b; de.v = e->a; }
                de.used = false;
                r = po_dvec_push_(&dirs, de);
                if (r != LNV_OK) goto fail;
            }
        }
    }

    lnv_free(alloc, evs, evs_bytes, LNV_ALIGNOF(PoSweepEvent_));
    lnv_free(alloc, nodes, nodes_bytes, LNV_ALIGNOF(PoTrNode_));
    r = po_chain_and_emit_(alloc, &dirs, out_path);
    po_dvec_free_(&dirs);
    return r;

fail:
    lnv_free(alloc, evs, evs_bytes, LNV_ALIGNOF(PoSweepEvent_));
    lnv_free(alloc, nodes, nodes_bytes, LNV_ALIGNOF(PoTrNode_));
    po_dvec_free_(&dirs);
    po_out_fail_(out_path);
    return r;
}

LnvResult lnv_path_boolean(const LnvAllocator *alloc,
                           const LnvPathData *a,
                           LnvFillRule a_rule,
                           const LnvPathData *b,
                           LnvFillRule b_rule,
                           LnvPathBoolOp op,
                           float tolerance,
                           LnvPathOwned *out_path)
{
    float tol = 0.0f;
    PoD2Vec_ pts_a = {alloc, NULL, 0u, 0u}, pts_b = {alloc, NULL, 0u, 0u};
    PoContourVec_ ca = {alloc, NULL, 0u, 0u}, cb = {alloc, NULL, 0u, 0u};
    PoEdgeVec_ edges = {alloc, NULL, 0u, 0u};
    LnvResult r;

    r = po_out_check_alloc_(alloc, out_path);
    if (r != LNV_OK) return r;
    if (a == NULL || b == NULL ||
        (a_rule != LNV_FILL_NONZERO && a_rule != LNV_FILL_EVEN_ODD) ||
        (b_rule != LNV_FILL_NONZERO && b_rule != LNV_FILL_EVEN_ODD) ||
        op > LNV_PATH_BOOL_XOR) {
        po_out_fail_(out_path);
        return LNV_ERR_INVALID_ARGUMENT;
    }
    r = po_norm_tol_(tolerance, &tol);
    if (r != LNV_OK) { po_out_fail_(out_path); return r; }
    r = po_validate_input_(a);
    if (r != LNV_OK) { po_out_fail_(out_path); return r; }
    r = po_validate_input_(b);
    if (r != LNV_OK) { po_out_fail_(out_path); return r; }

    r = po_flatten_path_(a, (double)tol, true, LNV_PATH_OPS_MAX_POINTS, &pts_a, &ca);
    if (r == LNV_OK) r = po_flatten_path_(b, (double)tol, true, LNV_PATH_OPS_MAX_POINTS, &pts_b, &cb);
    if (r == LNV_OK) r = po_add_contours_to_edges_(&edges, &pts_a, &ca, 0);
    if (r == LNV_OK) r = po_add_contours_to_edges_(&edges, &pts_b, &cb, 1);

    po_d2vec_free_(&pts_a);
    po_d2vec_free_(&pts_b);
    po_cvec_free_(&ca);
    po_cvec_free_(&cb);

    if (r != LNV_OK) {
        po_evec_free_(&edges);
        po_out_fail_(out_path);
        return r;
    }
    r = po_eval_boolean_edges_(alloc, &edges, a_rule, b_rule, op, out_path);
    po_evec_free_(&edges);
    return r;
}

/* ==== Stroke ribbon builder (reused by stroke_to_outline and offset) =========================== */

static LnvResult po_add_poly_to_edges_(PoEdgeVec_ *edges, const PoD2_ *poly, uint32_t n, int src)
{
    PoI2_ qbuf[80];
    PoI2_ *q = qbuf;
    size_t q_bytes = 0u;
    uint32_t i, qn = 0u;
    PoI128_ area2;
    bool reverse;
    LnvResult r = LNV_OK;

    if (n < 3u) return LNV_OK;
    if (n > 80u) {
        if (lnv_mul_overflow_size((size_t)n, sizeof(PoI2_), &q_bytes)) return LNV_ERR_LIMIT_EXCEEDED;
        q = (PoI2_ *)lnv_alloc(edges->alloc, q_bytes, LNV_ALIGNOF(PoI2_));
        if (q == NULL) return LNV_ERR_OUT_OF_MEMORY;
    }

    for (i = 0u; i < n; ++i) {
        PoI2_ pt;
        r = po_quantize_(poly[i].x, poly[i].y, &pt);
        if (r != LNV_OK) goto done;
        if (qn > 0u && po_pt_eq_(q[qn - 1u], pt)) continue;
        q[qn++] = pt;
    }
    while (qn > 1u && po_pt_eq_(q[qn - 1u], q[0])) qn--;
    if (qn < 3u) goto done;

    /* Normalize every stroke/offset piece to CW positive signed area in y-down so overlapping
     * segment quads, caps, and joins reinforce under NONZERO instead of cancelling into holes. */
    area2 = po_i128_from_i64_(0);
    for (i = 0u; i < qn; ++i) {
        PoI2_ a = q[i];
        PoI2_ b = q[(i + 1u) % qn];
        area2 = po_i128_add_(area2, po_cross128_(a.x, a.y, b.x, b.y));
    }
    if (po_i128_sgn_(area2) == 0) goto done;
    reverse = (po_i128_sgn_(area2) < 0);

    if (!reverse) {
        for (i = 0u; i < qn; ++i) {
            r = po_add_raw_edge_(edges, q[i], q[(i + 1u) % qn], src);
            if (r != LNV_OK) goto done;
        }
    } else {
        for (i = 0u; i < qn; ++i) {
            uint32_t i0 = (i == 0u) ? 0u : (qn - i);
            uint32_t i1 = qn - 1u - i;
            r = po_add_raw_edge_(edges, q[i0], q[i1], src);
            if (r != LNV_OK) goto done;
        }
    }

done:
    if (q != qbuf) lnv_free(edges->alloc, q, q_bytes, LNV_ALIGNOF(PoI2_));
    return r;
}

static uint32_t po_arc_segs_(double radius, double angle, double tol)
{
    double abs_a = fabs(angle);
    double half_ang, n;
    uint32_t segs;
    if (abs_a <= 1e-9) return 0u;
    if (radius <= tol) {
        segs = (uint32_t)ceil(abs_a / (PO_PI_ * 0.5));
    } else {
        double c = 1.0 - tol / radius;
        if (c < -1.0) c = -1.0;
        if (c > 1.0) c = 1.0;
        half_ang = acos(c);
        if (half_ang < 1e-4) half_ang = 1e-4;
        n = ceil(abs_a / (2.0 * half_ang));
        segs = (n > 64.0) ? 64u : (uint32_t)n;
    }
    if (segs < 2u) segs = 2u;
    if (segs > 64u) segs = 64u;
    return segs;
}

static LnvResult po_add_round_cap_(PoEdgeVec_ *edges, PoD2_ center, PoD2_ n_start, double r, double tol, int src)
{
    uint32_t segs = po_arc_segs_(r, PO_PI_, tol);
    double base_ang = atan2(n_start.y, n_start.x);
    PoD2_ poly[66];
    uint32_t i;
    if (segs > 64u) segs = 64u;
    for (i = 0u; i <= segs; ++i) {
        double a = base_ang + PO_PI_ * ((double)i / (double)segs);
        poly[i] = po_d2_(center.x + r * cos(a), center.y + r * sin(a));
    }
    return po_add_poly_to_edges_(edges, poly, segs + 1u, src);
}

static LnvResult po_add_join_(PoEdgeVec_ *edges,
                              PoD2_ p,
                              PoD2_ d_in,
                              PoD2_ d_out,
                              double r,
                              LnvStrokeJoin join,
                              double miter_limit,
                              double tol,
                              int src)
{
    double cr = d_in.x * d_out.y - d_in.y * d_out.x;
    double dt = d_in.x * d_out.x + d_in.y * d_out.y;
    PoD2_ n1, n2, q1, q2;
    if (fabs(cr) < 1e-9 && dt > 0.0) return LNV_OK;
    if (fabs(cr) < 1e-9 && dt < 0.0) {
        /* Exact 180-degree hairpin reversal: ROUND join draws the outward semicircle around `d_in`. */
        if (join == LNV_STROKE_JOIN_ROUND) {
            return po_add_round_cap_(edges, p, po_d2_(d_in.y, -d_in.x), r, tol, src);
        }
        return LNV_OK;
    }
    if (cr > 0.0) {
        /* CW turn in y-down: outer side is -normal (left side of vector). */
        n1 = po_d2_(d_in.y, -d_in.x);
        n2 = po_d2_(d_out.y, -d_out.x);
    } else {
        /* CCW turn in y-down: outer side is +normal (right side of vector). */
        n1 = po_d2_(-d_in.y, d_in.x);
        n2 = po_d2_(-d_out.y, d_out.x);
    }
    q1 = po_d2_(p.x + n1.x * r, p.y + n1.y * r);
    q2 = po_d2_(p.x + n2.x * r, p.y + n2.y * r);

    if (join == LNV_STROKE_JOIN_ROUND) {
        double a1 = atan2(n1.y, n1.x);
        double a2 = atan2(n2.y, n2.x);
        double da = a2 - a1;
        uint32_t segs, i;
        PoD2_ poly[67];
        while (da <= -PO_PI_) da += PO_TWO_PI_;
        while (da > PO_PI_) da -= PO_TWO_PI_;
        segs = po_arc_segs_(r, da, tol);
        if (segs == 0u) return LNV_OK;
        poly[0] = p;
        for (i = 0u; i <= segs; ++i) {
            double a = a1 + da * ((double)i / (double)segs);
            poly[1u + i] = po_d2_(p.x + r * cos(a), p.y + r * sin(a));
        }
        return po_add_poly_to_edges_(edges, poly, segs + 2u, src);
    }
    if (join == LNV_STROKE_JOIN_MITER) {
        double denom = d_in.x * d_out.y - d_in.y * d_out.x;
        double cos_turn = d_in.x * d_out.x + d_in.y * d_out.y;
        double sin_half2 = 0.5 * (1.0 + cos_turn);
        if (sin_half2 > 1e-12 && fabs(denom) > 1e-12) {
            double inv_sin_half = 1.0 / sqrt(sin_half2);
            if (inv_sin_half <= miter_limit) {
                double rx = q2.x - q1.x;
                double ry = q2.y - q1.y;
                double t = (rx * d_out.y - ry * d_out.x) / denom;
                PoD2_ apex = po_d2_(q1.x + t * d_in.x, q1.y + t * d_in.y);
                PoD2_ quad[4];
                quad[0] = p;
                quad[1] = q1;
                quad[2] = apex;
                quad[3] = q2;
                return po_add_poly_to_edges_(edges, quad, 4u, src);
            }
        }
    }
    /* Bevel (also fallback for miter limit exceeded or hairpin reversal). */
    {
        PoD2_ tri[3];
        tri[0] = p;
        tri[1] = q1;
        tri[2] = q2;
        return po_add_poly_to_edges_(edges, tri, 3u, src);
    }
}

static LnvResult po_add_zero_len_cap_(PoEdgeVec_ *edges,
                                      PoD2_ center,
                                      double ux,
                                      double uy,
                                      double half_w,
                                      LnvStrokeCap cap,
                                      double tol,
                                      int src)
{
    if (cap == LNV_STROKE_CAP_ROUND) {
        uint32_t segs = po_arc_segs_(half_w, PO_TWO_PI_, tol);
        PoD2_ poly[64];
        uint32_t i;
        if (segs < 4u) segs = 4u;
        if (segs > 64u) segs = 64u;
        for (i = 0u; i < segs; ++i) {
            double a = PO_TWO_PI_ * ((double)i / (double)segs);
            poly[i] = po_d2_(center.x + half_w * cos(a), center.y + half_w * sin(a));
        }
        return po_add_poly_to_edges_(edges, poly, segs, src);
    }
    if (cap == LNV_STROKE_CAP_SQUARE) {
        double tx = ux * half_w, ty = uy * half_w;
        double nx = -uy * half_w, ny = ux * half_w;
        PoD2_ sq[4];
        sq[0] = po_d2_(center.x - tx + nx, center.y - ty + ny);
        sq[1] = po_d2_(center.x + tx + nx, center.y + ty + ny);
        sq[2] = po_d2_(center.x + tx - nx, center.y + ty - ny);
        sq[3] = po_d2_(center.x - tx - nx, center.y - ty - ny);
        return po_add_poly_to_edges_(edges, sq, 4u, src);
    }
    return LNV_OK;
}

static LnvResult po_add_polyline_stroke_(const LnvAllocator *alloc,
                                         PoEdgeVec_ *edges,
                                         const PoD2_ *pts,
                                         uint32_t count,
                                         bool closed,
                                         double half_w,
                                         LnvStrokeCap cap,
                                         LnvStrokeJoin join,
                                         double miter_limit,
                                         double tol,
                                         int src)
{
    PoD2Vec_ clean = {alloc, NULL, 0u, 0u};
    uint32_t i, n, seg_n;
    LnvResult r = LNV_OK;

    for (i = 0u; i < count; ++i) {
        if (clean.count > 0u) {
            PoD2_ prev = clean.data[clean.count - 1u];
            if (hypot(pts[i].x - prev.x, pts[i].y - prev.y) <= 1e-6) continue;
        }
        r = po_d2vec_push_(&clean, pts[i], LNV_PATH_OPS_MAX_OUTPUT_POINTS);
        if (r != LNV_OK) goto done;
    }
    if (closed && clean.count > 1u &&
        hypot(clean.data[clean.count - 1u].x - clean.data[0].x,
              clean.data[clean.count - 1u].y - clean.data[0].y) <= 1e-6) {
        clean.count--;
    }
    n = clean.count;
    if (n == 0u) goto done;
    if (n == 1u) {
        /* Degenerate single-point contour: ROUND draws a disk, SQUARE draws a square (SVG semantics). */
        r = po_add_zero_len_cap_(edges, clean.data[0], 1.0, 0.0, half_w, cap, tol, src);
        goto done;
    }

    seg_n = closed ? n : (n - 1u);
    for (i = 0u; i < seg_n; ++i) {
        PoD2_ a = clean.data[i];
        PoD2_ b = clean.data[(i + 1u) % n];
        double dx = b.x - a.x, dy = b.y - a.y;
        double len = hypot(dx, dy);
        double ux, uy, nx, ny;
        PoD2_ quad[4];
        PoD2_ sa = a, sb = b;
        if (len <= 1e-9) continue;
        ux = dx / len; uy = dy / len;
        nx = -uy * half_w; ny = ux * half_w;
        if (!closed && cap == LNV_STROKE_CAP_SQUARE) {
            if (i == 0u) { sa.x -= ux * half_w; sa.y -= uy * half_w; }
            if (i + 1u == seg_n) { sb.x += ux * half_w; sb.y += uy * half_w; }
        }
        quad[0] = po_d2_(sa.x + nx, sa.y + ny);
        quad[1] = po_d2_(sb.x + nx, sb.y + ny);
        quad[2] = po_d2_(sb.x - nx, sb.y - ny);
        quad[3] = po_d2_(sa.x - nx, sa.y - ny);
        r = po_add_poly_to_edges_(edges, quad, 4u, src);
        if (r != LNV_OK) goto done;

        if (!closed && cap == LNV_STROKE_CAP_ROUND) {
            if (i == 0u) {
                r = po_add_round_cap_(edges, a, po_d2_(-uy, ux), half_w, tol, src);
                if (r != LNV_OK) goto done;
            }
            if (i + 1u == seg_n) {
                r = po_add_round_cap_(edges, b, po_d2_(uy, -ux), half_w, tol, src);
                if (r != LNV_OK) goto done;
            }
        }
    }

    if (seg_n >= 2u || closed) {
        uint32_t j_start = closed ? 0u : 1u;
        uint32_t j_end = closed ? n : (n - 1u);
        for (i = j_start; i < j_end; ++i) {
            PoD2_ prev = clean.data[(i + n - 1u) % n];
            PoD2_ cur = clean.data[i];
            PoD2_ next = clean.data[(i + 1u) % n];
            double dx1 = cur.x - prev.x, dy1 = cur.y - prev.y;
            double dx2 = next.x - cur.x, dy2 = next.y - cur.y;
            double l1 = hypot(dx1, dy1), l2 = hypot(dx2, dy2);
            if (l1 <= 1e-9 || l2 <= 1e-9) continue;
            r = po_add_join_(edges, cur, po_d2_(dx1 / l1, dy1 / l1), po_d2_(dx2 / l2, dy2 / l2),
                             half_w, join, miter_limit, tol, src);
            if (r != LNV_OK) goto done;
        }
    }

done:
    po_d2vec_free_(&clean);
    return r;
}

static LnvResult po_emit_dashed_stroke_(const LnvAllocator *alloc,
                                        PoEdgeVec_ *edges,
                                        const PoD2_ *pts,
                                        uint32_t count,
                                        bool closed,
                                        const float *dashes,
                                        uint32_t dash_count,
                                        double dash_offset,
                                        double half_w,
                                        LnvStrokeCap cap,
                                        LnvStrokeJoin join,
                                        double miter_limit,
                                        double tol,
                                        int src)
{
    double pat[LNV_PATH_OPS_MAX_DASHES * 2u];
    uint32_t pat_n, i, seg_n, idx = 0u;
    double period = 0.0, off, rem;
    bool draw_on = true;
    bool started_on = false;
    bool capturing_first = false;
    bool hit_gap = false;
    bool first_was_zero = false;
    PoD2_ first_zero_pos = {0.0, 0.0};
    PoD2_ first_zero_u = {1.0, 0.0};
    PoD2Vec_ cur = {alloc, NULL, 0u, 0u};
    PoD2Vec_ first_dash = {alloc, NULL, 0u, 0u};
    uint32_t emitted_dashes = 0u;
    LnvResult r = LNV_OK;

    if (count == 0u) return LNV_OK;
    if ((dash_count & 1u) != 0u) {
        pat_n = dash_count * 2u;
        for (i = 0u; i < dash_count; ++i) {
            pat[i] = (double)dashes[i];
            pat[dash_count + i] = (double)dashes[i];
        }
    } else {
        pat_n = dash_count;
        for (i = 0u; i < dash_count; ++i) pat[i] = (double)dashes[i];
    }
    for (i = 0u; i < pat_n; ++i) period += pat[i];
    /* SVG semantics: an all-zero dash array renders as a solid stroke. */
    if (period <= 0.0) {
        return po_add_polyline_stroke_(alloc, edges, pts, count, closed,
                                       half_w, cap, join, miter_limit, tol, src);
    }

    off = fmod(dash_offset, period);
    if (off < 0.0) off += period;
    rem = pat[0];
    while (off >= rem && off > 0.0) {
        off -= rem;
        idx = (idx + 1u) % pat_n;
        draw_on = !draw_on;
        rem = pat[idx];
    }
    rem -= off;

    for (i = 1u; i < count && hypot(pts[i].x - pts[0].x, pts[i].y - pts[0].y) <= 1e-6; ++i) {}
    if (i == count) {
        if (draw_on) {
            return po_add_zero_len_cap_(edges, pts[0], 1.0, 0.0, half_w, cap, tol, src);
        }
        return LNV_OK;
    }

    started_on = draw_on;
    capturing_first = closed && draw_on;

    seg_n = closed ? count : (count - 1u);
    for (i = 0u; i < seg_n; ++i) {
        PoD2_ a = pts[i];
        PoD2_ b = pts[(i + 1u) % count];
        double dx = b.x - a.x, dy = b.y - a.y;
        double seg_len = hypot(dx, dy);
        double ux, uy;
        double pos = 0.0;
        if (seg_len <= 1e-9) continue;
        ux = dx / seg_len;
        uy = dy / seg_len;
        while (pos < seg_len - 1e-9) {
            double step;
            PoD2_ p_start, p_end;
            if (rem <= 1e-12) {
                if (draw_on) {
                    if (cur.count == 0u) {
                        /* Zero-length on-dash emits a ROUND dot or SQUARE cap along segment tangent. */
                        PoD2_ zp = po_d2_(a.x + ux * pos, a.y + uy * pos);
                        if (closed && capturing_first && !hit_gap) {
                            first_was_zero = true;
                            first_zero_pos = zp;
                            first_zero_u = po_d2_(ux, uy);
                        } else {
                            r = po_add_zero_len_cap_(edges, zp, ux, uy, half_w, cap, tol, src);
                            if (r != LNV_OK) goto done;
                        }
                    } else {
                        if (closed && capturing_first && !hit_gap) {
                            first_dash = cur;
                            cur.data = NULL; cur.count = 0u; cur.cap = 0u;
                        } else {
                            r = po_add_polyline_stroke_(alloc, edges, cur.data, cur.count, false,
                                                        half_w, cap, join, miter_limit, tol, src);
                            if (r != LNV_OK) goto done;
                            cur.count = 0u;
                        }
                    }
                    capturing_first = false;
                    hit_gap = true;
                } else {
                    if (cur.count > 0u) {
                        r = po_add_polyline_stroke_(alloc, edges, cur.data, cur.count, false,
                                                    half_w, cap, join, miter_limit, tol, src);
                        if (r != LNV_OK) goto done;
                        cur.count = 0u;
                    }
                    hit_gap = true;
                    capturing_first = false;
                }
                idx = (idx + 1u) % pat_n;
                draw_on = !draw_on;
                rem = pat[idx];
                if (++emitted_dashes > LNV_PATH_OPS_MAX_OUTPUT_POINTS) {
                    r = LNV_ERR_LIMIT_EXCEEDED;
                    goto done;
                }
                continue;
            }
            step = (rem < seg_len - pos) ? rem : (seg_len - pos);
            p_start = po_d2_(a.x + ux * pos, a.y + uy * pos);
            p_end = po_d2_(a.x + ux * (pos + step), a.y + uy * (pos + step));
            if (draw_on) {
                if (cur.count == 0u) {
                    r = po_d2vec_push_(&cur, p_start, LNV_PATH_OPS_MAX_OUTPUT_POINTS);
                    if (r != LNV_OK) goto done;
                }
                r = po_d2vec_push_(&cur, p_end, LNV_PATH_OPS_MAX_OUTPUT_POINTS);
                if (r != LNV_OK) goto done;
            }
            pos += step;
            rem -= step;
            if (rem <= 1e-12) {
                if (draw_on && cur.count >= 2u) {
                    if (closed && capturing_first && !hit_gap) {
                        first_dash = cur;
                        cur.data = NULL; cur.count = 0u; cur.cap = 0u;
                    } else {
                        r = po_add_polyline_stroke_(alloc, edges, cur.data, cur.count, false,
                                                    half_w, cap, join, miter_limit, tol, src);
                        if (r != LNV_OK) goto done;
                        cur.count = 0u;
                    }
                    capturing_first = false;
                    hit_gap = true;
                } else {
                    cur.count = 0u;
                    if (!draw_on) {
                        hit_gap = true;
                        capturing_first = false;
                    }
                }
                idx = (idx + 1u) % pat_n;
                draw_on = !draw_on;
                rem = pat[idx];
                if (++emitted_dashes > LNV_PATH_OPS_MAX_OUTPUT_POINTS) {
                    r = LNV_ERR_LIMIT_EXCEEDED;
                    goto done;
                }
            }
        }
    }

    if (closed) {
        if (started_on && !hit_gap) {
            /* Entire closed contour remained inside a single on-dash: keep it closed with start join. */
            if (cur.count >= 2u) {
                r = po_add_polyline_stroke_(alloc, edges, cur.data, cur.count, true,
                                            half_w, cap, join, miter_limit, tol, src);
            }
        } else if (started_on && draw_on && cur.count >= 2u) {
            /* Merge trailing dash wrapping across the start seam with the leading dash (no seam caps). */
            if (first_dash.count >= 2u) {
                uint32_t fi;
                for (fi = 1u; fi < first_dash.count; ++fi) {
                    r = po_d2vec_push_(&cur, first_dash.data[fi], LNV_PATH_OPS_MAX_OUTPUT_POINTS);
                    if (r != LNV_OK) goto done;
                }
            }
            r = po_add_polyline_stroke_(alloc, edges, cur.data, cur.count, false,
                                        half_w, cap, join, miter_limit, tol, src);
        } else {
            if (first_was_zero) {
                r = po_add_zero_len_cap_(edges, first_zero_pos, first_zero_u.x, first_zero_u.y,
                                         half_w, cap, tol, src);
                if (r != LNV_OK) goto done;
            } else if (first_dash.count >= 2u) {
                r = po_add_polyline_stroke_(alloc, edges, first_dash.data, first_dash.count, false,
                                            half_w, cap, join, miter_limit, tol, src);
                if (r != LNV_OK) goto done;
            }
            if (draw_on && cur.count >= 2u) {
                r = po_add_polyline_stroke_(alloc, edges, cur.data, cur.count, false,
                                            half_w, cap, join, miter_limit, tol, src);
            }
        }
    } else if (draw_on && cur.count >= 2u) {
        r = po_add_polyline_stroke_(alloc, edges, cur.data, cur.count, false,
                                    half_w, cap, join, miter_limit, tol, src);
    }

done:
    po_d2vec_free_(&first_dash);
    po_d2vec_free_(&cur);
    return r;
}

LnvResult lnv_path_stroke_to_outline(const LnvAllocator *alloc,
                                     const LnvPathData *path,
                                     const LnvPathStrokeDesc *desc,
                                     LnvPathOwned *out_path)
{
    float tol = 0.0f;
    double half_w, miter_limit;
    bool use_dashes = false;
    PoD2Vec_ pts = {alloc, NULL, 0u, 0u};
    PoContourVec_ contours = {alloc, NULL, 0u, 0u};
    PoEdgeVec_ edges = {alloc, NULL, 0u, 0u};
    uint32_t ci, i;
    LnvResult r;

    r = po_out_check_alloc_(alloc, out_path);
    if (r != LNV_OK) return r;
    if (path == NULL || desc == NULL || desc->size < (uint32_t)sizeof(LnvPathStrokeDesc) ||
        !isfinite(desc->width) || desc->width <= 0.0f ||
        desc->align > LNV_STROKE_OUTSIDE || desc->cap > LNV_STROKE_CAP_SQUARE ||
        desc->join > LNV_STROKE_JOIN_BEVEL ||
        !isfinite(desc->miter_limit) || desc->miter_limit < 0.0f ||
        desc->dash_count > LNV_PATH_OPS_MAX_DASHES ||
        (desc->dash_count > 0u && desc->dashes == NULL) ||
        !isfinite(desc->dash_offset)) {
        po_out_fail_(out_path);
        return LNV_ERR_INVALID_ARGUMENT;
    }
    for (i = 0u; i < desc->dash_count; ++i) {
        if (!isfinite(desc->dashes[i]) || desc->dashes[i] < 0.0f) {
            po_out_fail_(out_path);
            return LNV_ERR_INVALID_ARGUMENT;
        }
    }
    if (desc->dash_count > 0u) {
        double sum = 0.0;
        for (i = 0u; i < desc->dash_count; ++i) sum += (double)desc->dashes[i];
        /* SVG semantics: all-zero dash array is treated as a solid stroke. */
        use_dashes = (sum > 0.0);
    }
    r = po_norm_tol_(desc->tolerance, &tol);
    if (r != LNV_OK) { po_out_fail_(out_path); return r; }
    r = po_validate_input_(path);
    if (r != LNV_OK) { po_out_fail_(out_path); return r; }

    miter_limit = (desc->miter_limit == 0.0f) ? 4.0 : (double)desc->miter_limit;
    half_w = (desc->align == LNV_STROKE_CENTER) ? (0.5 * (double)desc->width) : (double)desc->width;

    r = po_flatten_path_(path, (double)tol, true, LNV_PATH_OPS_MAX_POINTS, &pts, &contours);
    if (r != LNV_OK) goto fail;

    if (contours.count == 0u) {
        po_d2vec_free_(&pts);
        po_cvec_free_(&contours);
        out_path->size = (uint32_t)sizeof(LnvPathOwned);
        out_path->alloc = alloc;
        out_path->verb_count = 0u;
        out_path->point_count = 0u;
        out_path->fill_rule = LNV_FILL_NONZERO;
        return LNV_OK;
    }

    if (desc->align == LNV_STROKE_CENTER) {
        for (ci = 0u; ci < contours.count; ++ci) {
            const PoContourSpan_ *cs = &contours.data[ci];
            if (use_dashes) {
                r = po_emit_dashed_stroke_(alloc, &edges, pts.data + cs->first, cs->count, cs->closed,
                                           desc->dashes, desc->dash_count, (double)desc->dash_offset,
                                           half_w, desc->cap, desc->join, miter_limit, (double)tol, 0);
            } else {
                r = po_add_polyline_stroke_(alloc, &edges, pts.data + cs->first, cs->count, cs->closed,
                                            half_w, desc->cap, desc->join, miter_limit, (double)tol, 0);
            }
            if (r != LNV_OK) goto fail;
        }
        r = po_eval_boolean_edges_(alloc, &edges, LNV_FILL_NONZERO, LNV_FILL_NONZERO,
                                   LNV_PATH_BOOL_UNION, out_path);
    } else {
        /* Closed contours use requested INSIDE/OUTSIDE alignment; open contours always stroke CENTER. */
        PoContourVec_ closed_c = {alloc, NULL, 0u, 0u};
        PoEdgeVec_ open_edges = {alloc, NULL, 0u, 0u};
        LnvPathOwned closed_out = lnv_path_owned_default();
        double center_hw = 0.5 * (double)desc->width;
        for (ci = 0u; ci < contours.count; ++ci) {
            const PoContourSpan_ *cs = &contours.data[ci];
            const PoD2_ *cp = pts.data + cs->first;
            bool is_closed = cs->closed ||
                             (cs->count >= 3u &&
                              hypot(cp[cs->count - 1u].x - cp[0].x, cp[cs->count - 1u].y - cp[0].y) <= 1e-6);
            if (is_closed) {
                if (closed_c.count == closed_c.cap) {
                    uint32_t nc = closed_c.cap == 0u ? 4u : closed_c.cap * 2u;
                    PoContourSpan_ *np = (PoContourSpan_ *)lnv_realloc(
                        alloc, closed_c.data,
                        (size_t)closed_c.cap * sizeof(PoContourSpan_),
                        (size_t)nc * sizeof(PoContourSpan_), LNV_ALIGNOF(PoContourSpan_));
                    if (np == NULL) { r = LNV_ERR_OUT_OF_MEMORY; goto align_done; }
                    closed_c.data = np;
                    closed_c.cap = nc;
                }
                closed_c.data[closed_c.count++] = *cs;
                if (use_dashes) {
                    r = po_emit_dashed_stroke_(alloc, &edges, cp, cs->count, true,
                                               desc->dashes, desc->dash_count, (double)desc->dash_offset,
                                               half_w, desc->cap, desc->join, miter_limit, (double)tol, 0);
                } else {
                    r = po_add_polyline_stroke_(alloc, &edges, cp, cs->count, true,
                                                half_w, desc->cap, desc->join, miter_limit, (double)tol, 0);
                }
            } else {
                if (use_dashes) {
                    r = po_emit_dashed_stroke_(alloc, &open_edges, cp, cs->count, false,
                                               desc->dashes, desc->dash_count, (double)desc->dash_offset,
                                               center_hw, desc->cap, desc->join, miter_limit, (double)tol, 1);
                } else {
                    r = po_add_polyline_stroke_(alloc, &open_edges, cp, cs->count, false,
                                                center_hw, desc->cap, desc->join, miter_limit, (double)tol, 1);
                }
            }
            if (r != LNV_OK) goto align_done;
        }
        if (closed_c.count == 0u) {
            r = po_eval_boolean_edges_(alloc, &open_edges, LNV_FILL_NONZERO, LNV_FILL_NONZERO,
                                       LNV_PATH_BOOL_UNION, out_path);
        } else {
            r = po_add_contours_to_edges_(&edges, &pts, &closed_c, 1);
            if (r == LNV_OK && open_edges.count == 0u) {
                r = po_eval_boolean_edges_(alloc, &edges, LNV_FILL_NONZERO, LNV_FILL_NONZERO,
                                           desc->align == LNV_STROKE_INSIDE ? LNV_PATH_BOOL_INTERSECT : LNV_PATH_BOOL_DIFF,
                                           out_path);
            } else if (r == LNV_OK) {
                LnvPathData cd;
                r = po_eval_boolean_edges_(alloc, &edges, LNV_FILL_NONZERO, LNV_FILL_NONZERO,
                                           desc->align == LNV_STROKE_INSIDE ? LNV_PATH_BOOL_INTERSECT : LNV_PATH_BOOL_DIFF,
                                           &closed_out);
                if (r == LNV_OK) {
                    cd = lnv_path_owned_data(&closed_out);
                    pts.count = 0u;
                    closed_c.count = 0u;
                    r = po_flatten_path_(&cd, (double)tol, true, LNV_PATH_OPS_MAX_OUTPUT_POINTS, &pts, &closed_c);
                }
                if (r == LNV_OK) r = po_add_contours_to_edges_(&open_edges, &pts, &closed_c, 0);
                if (r == LNV_OK) {
                    r = po_eval_boolean_edges_(alloc, &open_edges, LNV_FILL_NONZERO, LNV_FILL_NONZERO,
                                               LNV_PATH_BOOL_UNION, out_path);
                }
            }
        }
    align_done:
        po_cvec_free_(&closed_c);
        po_evec_free_(&open_edges);
        lnv_path_owned_free(&closed_out);
        if (r != LNV_OK) goto fail;
    }

    po_d2vec_free_(&pts);
    po_cvec_free_(&contours);
    po_evec_free_(&edges);
    return r;

fail:
    po_d2vec_free_(&pts);
    po_cvec_free_(&contours);
    po_evec_free_(&edges);
    po_out_fail_(out_path);
    return r;
}

LnvResult lnv_path_offset(const LnvAllocator *alloc,
                          const LnvPathData *path,
                          LnvFillRule fill_rule,
                          float distance,
                          LnvStrokeJoin join,
                          float miter_limit,
                          float tolerance,
                          LnvPathOwned *out_path)
{
    float tol = 0.0f;
    double ml;
    PoD2Vec_ pts = {alloc, NULL, 0u, 0u};
    PoContourVec_ contours = {alloc, NULL, 0u, 0u};
    PoEdgeVec_ edges = {alloc, NULL, 0u, 0u};
    LnvPathOwned region = lnv_path_owned_default();
    LnvPathData region_data;
    uint32_t ci;
    LnvResult r;

    r = po_out_check_alloc_(alloc, out_path);
    if (r != LNV_OK) return r;
    if (path == NULL ||
        (fill_rule != LNV_FILL_NONZERO && fill_rule != LNV_FILL_EVEN_ODD) ||
        !isfinite(distance) || join > LNV_STROKE_JOIN_BEVEL ||
        !isfinite(miter_limit) || miter_limit < 0.0f) {
        po_out_fail_(out_path);
        return LNV_ERR_INVALID_ARGUMENT;
    }
    r = po_norm_tol_(tolerance, &tol);
    if (r != LNV_OK) { po_out_fail_(out_path); return r; }
    r = po_validate_input_(path);
    if (r != LNV_OK) { po_out_fail_(out_path); return r; }
    ml = (miter_limit == 0.0f) ? 4.0 : (double)miter_limit;

    r = po_flatten_path_(path, (double)tol, true, LNV_PATH_OPS_MAX_POINTS, &pts, &contours);
    if (r != LNV_OK) goto fail;

    r = po_add_contours_to_edges_(&edges, &pts, &contours, 0);
    if (r != LNV_OK) goto fail;

    if (distance == 0.0f) {
        r = po_eval_boolean_edges_(alloc, &edges, fill_rule, LNV_FILL_NONZERO, LNV_PATH_BOOL_UNION, out_path);
    } else {
        double abs_d = fabs((double)distance);
        r = po_eval_boolean_edges_(alloc, &edges, fill_rule, LNV_FILL_NONZERO, LNV_PATH_BOOL_UNION, &region);
        if (r != LNV_OK) goto fail;
        region_data = lnv_path_owned_data(&region);
        edges.count = 0u;
        pts.count = 0u;
        contours.count = 0u;
        r = po_flatten_path_(&region_data, (double)tol, true, LNV_PATH_OPS_MAX_OUTPUT_POINTS, &pts, &contours);
        if (r == LNV_OK) r = po_add_contours_to_edges_(&edges, &pts, &contours, 0);
        if (r != LNV_OK) goto fail;
        /* Expand = P union stroke(dP, 2*d); Shrink = P diff stroke(dP, 2*|d|). */
        for (ci = 0u; ci < contours.count; ++ci) {
            const PoContourSpan_ *cs = &contours.data[ci];
            if (cs->count < 2u) continue;
            r = po_add_polyline_stroke_(alloc, &edges, pts.data + cs->first, cs->count, true,
                                        abs_d, LNV_STROKE_CAP_ROUND, join, ml, (double)tol, 1);
            if (r != LNV_OK) goto fail;
        }
        r = po_eval_boolean_edges_(alloc, &edges, LNV_FILL_NONZERO, LNV_FILL_NONZERO,
                                   distance > 0.0f ? LNV_PATH_BOOL_UNION : LNV_PATH_BOOL_DIFF,
                                   out_path);
    }

    po_d2vec_free_(&pts);
    po_cvec_free_(&contours);
    po_evec_free_(&edges);
    lnv_path_owned_free(&region);
    return r;

fail:
    po_d2vec_free_(&pts);
    po_cvec_free_(&contours);
    po_evec_free_(&edges);
    lnv_path_owned_free(&region);
    po_out_fail_(out_path);
    return r;
}

/* ==== Ramer-Douglas-Peucker simplification ===================================================== */

static bool po_is_collinear_on_seg_(PoD2_ a, PoD2_ b, PoD2_ c)
{
    double ux = b.x - a.x, uy = b.y - a.y;
    double vx = c.x - b.x, vy = c.y - b.y;
    double cr = ux * vy - uy * vx;
    double dt = ux * vx + uy * vy;
    /* Float coordinates carry an error of up to half an ulp (2^-24 of the largest coordinate) each. */
    double m = fmax(fmax(fmax(fabs(a.x), fabs(a.y)), fmax(fabs(b.x), fabs(b.y))),
                    fmax(fabs(c.x), fabs(c.y)));
    double err = 4.0 * m * 5.9604644775390625e-08;
    return fabs(cr) <= err * (hypot(ux, uy) + hypot(vx, vy)) && dt >= 0.0;
}

static LnvResult po_rdp_mark_(const LnvAllocator *alloc,
                              const PoD2_ *pts,
                              uint32_t count,
                              double eps,
                              uint8_t *keep)
{
    typedef struct {
        uint32_t lo, hi;
    } Range_;
    Range_ *stack = NULL;
    uint32_t cap = count < 16u ? 16u : count;
    uint32_t sp = 0u;
    size_t bytes = 0u;
    if (count < 3u) return LNV_OK;
    if (lnv_mul_overflow_size((size_t)cap, sizeof(Range_), &bytes)) return LNV_ERR_LIMIT_EXCEEDED;
    stack = (Range_ *)lnv_alloc(alloc, bytes, LNV_ALIGNOF(Range_));
    if (stack == NULL) return LNV_ERR_OUT_OF_MEMORY;

    stack[sp].lo = 0u;
    stack[sp].hi = count - 1u;
    sp++;
    while (sp > 0u) {
        Range_ rng = stack[--sp];
        double max_d = -1.0;
        uint32_t idx = rng.lo;
        uint32_t k;
        for (k = rng.lo + 1u; k < rng.hi; ++k) {
            double d = po_dist_pt_seg_(pts[k], pts[rng.lo], pts[rng.hi]);
            if (d > max_d) {
                max_d = d;
                idx = k;
            }
        }
        if (max_d > eps) {
            keep[idx] = 1u;
            if (idx > rng.lo + 1u && sp < cap) {
                stack[sp].lo = rng.lo;
                stack[sp].hi = idx;
                sp++;
            }
            if (rng.hi > idx + 1u && sp < cap) {
                stack[sp].lo = idx;
                stack[sp].hi = rng.hi;
                sp++;
            }
        }
    }
    lnv_free(alloc, stack, bytes, LNV_ALIGNOF(Range_));
    return LNV_OK;
}

LnvResult lnv_path_simplify(const LnvAllocator *alloc,
                            const LnvPathData *path,
                            float epsilon,
                            LnvPathOwned *out_path)
{
    double flat_tol;
    PoD2Vec_ pts = {alloc, NULL, 0u, 0u};
    PoContourVec_ contours = {alloc, NULL, 0u, 0u};
    uint32_t ci;
    LnvResult r;

    r = po_out_check_alloc_(alloc, out_path);
    if (r != LNV_OK) return r;
    if (path == NULL || !isfinite(epsilon) || epsilon < 0.0f) {
        po_out_fail_(out_path);
        return LNV_ERR_INVALID_ARGUMENT;
    }
    r = po_validate_input_(path);
    if (r != LNV_OK) { po_out_fail_(out_path); return r; }

    flat_tol = (epsilon == 0.0f) ? (double)LNV_PATH_OPS_DEFAULT_TOLERANCE : (0.25 * (double)epsilon);
    r = po_flatten_path_(path, flat_tol, false, LNV_PATH_OPS_MAX_OUTPUT_POINTS, &pts, &contours);
    if (r != LNV_OK) goto fail;

    out_path->size = (uint32_t)sizeof(LnvPathOwned);
    out_path->alloc = alloc;
    out_path->verb_count = 0u;
    out_path->point_count = 0u;
    out_path->fill_rule = LNV_FILL_NONZERO;

    for (ci = 0u; ci < contours.count; ++ci) {
        const PoContourSpan_ *cs = &contours.data[ci];
        PoD2Vec_ dedup = {alloc, NULL, 0u, 0u};
        PoD2Vec_ simp = {alloc, NULL, 0u, 0u};
        uint8_t *keep = NULL;
        uint32_t i, n;

        for (i = 0u; i < cs->count; ++i) {
            PoD2_ p = pts.data[cs->first + i];
            if (dedup.count > 0u &&
                dedup.data[dedup.count - 1u].x == p.x &&
                dedup.data[dedup.count - 1u].y == p.y) {
                continue;
            }
            r = po_d2vec_push_(&dedup, p, LNV_PATH_OPS_MAX_OUTPUT_POINTS);
            if (r != LNV_OK) { po_d2vec_free_(&dedup); goto fail; }
        }
        if (cs->closed && dedup.count > 1u &&
            dedup.data[dedup.count - 1u].x == dedup.data[0].x &&
            dedup.data[dedup.count - 1u].y == dedup.data[0].y) {
            dedup.count--;
        }
        n = dedup.count;
        if (n == 0u) {
            po_d2vec_free_(&dedup);
            continue;
        }

        if (epsilon == 0.0f) {
            if (n <= 2u) {
                for (i = 0u; i < n; ++i) {
                    r = po_d2vec_push_(&simp, dedup.data[i], LNV_PATH_OPS_MAX_OUTPUT_POINTS);
                    if (r != LNV_OK) { po_d2vec_free_(&dedup); po_d2vec_free_(&simp); goto fail; }
                }
            } else if (cs->closed) {
                for (i = 0u; i < n; ++i) {
                    PoD2_ p = dedup.data[(i + n - 1u) % n];
                    PoD2_ c = dedup.data[i];
                    PoD2_ nxt = dedup.data[(i + 1u) % n];
                    if (!po_is_collinear_on_seg_(p, c, nxt)) {
                        r = po_d2vec_push_(&simp, c, LNV_PATH_OPS_MAX_OUTPUT_POINTS);
                        if (r != LNV_OK) { po_d2vec_free_(&dedup); po_d2vec_free_(&simp); goto fail; }
                    }
                }
                /* Also drop collinear vertices created after removing neighbors. */
                {
                    bool changed = true;
                    while (changed && simp.count >= 3u) {
                        uint32_t w = 0u;
                        changed = false;
                        for (i = 0u; i < simp.count; ++i) {
                            PoD2_ p = simp.data[(i + simp.count - 1u) % simp.count];
                            PoD2_ c = simp.data[i];
                            PoD2_ nxt = simp.data[(i + 1u) % simp.count];
                            if (po_is_collinear_on_seg_(p, c, nxt)) changed = true;
                            else simp.data[w++] = c;
                        }
                        simp.count = w;
                    }
                }
            } else {
                r = po_d2vec_push_(&simp, dedup.data[0], LNV_PATH_OPS_MAX_OUTPUT_POINTS);
                if (r != LNV_OK) { po_d2vec_free_(&dedup); po_d2vec_free_(&simp); goto fail; }
                for (i = 1u; i + 1u < n; ++i) {
                    if (!po_is_collinear_on_seg_(simp.data[simp.count - 1u], dedup.data[i], dedup.data[i + 1u])) {
                        r = po_d2vec_push_(&simp, dedup.data[i], LNV_PATH_OPS_MAX_OUTPUT_POINTS);
                        if (r != LNV_OK) { po_d2vec_free_(&dedup); po_d2vec_free_(&simp); goto fail; }
                    }
                }
                r = po_d2vec_push_(&simp, dedup.data[n - 1u], LNV_PATH_OPS_MAX_OUTPUT_POINTS);
                if (r != LNV_OK) { po_d2vec_free_(&dedup); po_d2vec_free_(&simp); goto fail; }
            }
        } else if (n <= 2u) {
            for (i = 0u; i < n; ++i) {
                r = po_d2vec_push_(&simp, dedup.data[i], LNV_PATH_OPS_MAX_OUTPUT_POINTS);
                if (r != LNV_OK) { po_d2vec_free_(&dedup); po_d2vec_free_(&simp); goto fail; }
            }
        } else if (!cs->closed) {
            keep = (uint8_t *)lnv_alloc(alloc, (size_t)n, 1u);
            if (keep == NULL) { po_d2vec_free_(&dedup); r = LNV_ERR_OUT_OF_MEMORY; goto fail; }
            memset(keep, 0, (size_t)n);
            keep[0] = 1u;
            keep[n - 1u] = 1u;
            r = po_rdp_mark_(alloc, dedup.data, n, (double)epsilon, keep);
            if (r == LNV_OK) {
                for (i = 0u; i < n; ++i) {
                    if (keep[i]) {
                        r = po_d2vec_push_(&simp, dedup.data[i], LNV_PATH_OPS_MAX_OUTPUT_POINTS);
                        if (r != LNV_OK) break;
                    }
                }
            }
            lnv_free(alloc, keep, (size_t)n, 1u);
            if (r != LNV_OK) { po_d2vec_free_(&dedup); po_d2vec_free_(&simp); goto fail; }
        } else {
            /* Closed contour: split at vertex farthest from index 0, run RDP on both open chains. */
            uint32_t far_i = 0u, m1, m2;
            double far_d = -1.0;
            uint8_t *k1 = NULL, *k2 = NULL;
            PoD2_ *rev = NULL;
            size_t rev_b = 0u;
            for (i = 1u; i < n; ++i) {
                double d = hypot(dedup.data[i].x - dedup.data[0].x, dedup.data[i].y - dedup.data[0].y);
                if (d > far_d) { far_d = d; far_i = i; }
            }
            if (far_i == 0u) far_i = n / 2u;
            m1 = far_i + 1u;
            m2 = (n - far_i) + 1u;
            k1 = (uint8_t *)lnv_alloc(alloc, (size_t)m1, 1u);
            k2 = (uint8_t *)lnv_alloc(alloc, (size_t)m2, 1u);
            if (lnv_mul_overflow_size((size_t)m2, sizeof(PoD2_), &rev_b)) {
                if (k1) lnv_free(alloc, k1, (size_t)m1, 1u);
                if (k2) lnv_free(alloc, k2, (size_t)m2, 1u);
                po_d2vec_free_(&dedup);
                r = LNV_ERR_LIMIT_EXCEEDED;
                goto fail;
            }
            rev = (PoD2_ *)lnv_alloc(alloc, rev_b, LNV_ALIGNOF(PoD2_));
            if (k1 == NULL || k2 == NULL || rev == NULL) {
                if (k1) lnv_free(alloc, k1, (size_t)m1, 1u);
                if (k2) lnv_free(alloc, k2, (size_t)m2, 1u);
                if (rev) lnv_free(alloc, rev, rev_b, LNV_ALIGNOF(PoD2_));
                po_d2vec_free_(&dedup);
                r = LNV_ERR_OUT_OF_MEMORY;
                goto fail;
            }
            memset(k1, 0, (size_t)m1);
            memset(k2, 0, (size_t)m2);
            k1[0] = 1u; k1[m1 - 1u] = 1u;
            k2[0] = 1u; k2[m2 - 1u] = 1u;
            for (i = 0u; i < n - far_i; ++i) rev[i] = dedup.data[far_i + i];
            rev[n - far_i] = dedup.data[0];

            r = po_rdp_mark_(alloc, dedup.data, m1, (double)epsilon, k1);
            if (r == LNV_OK) r = po_rdp_mark_(alloc, rev, m2, (double)epsilon, k2);
            if (r == LNV_OK) {
                for (i = 0u; i < m1; ++i) {
                    if (k1[i]) {
                        r = po_d2vec_push_(&simp, dedup.data[i], LNV_PATH_OPS_MAX_OUTPUT_POINTS);
                        if (r != LNV_OK) break;
                    }
                }
            }
            if (r == LNV_OK) {
                for (i = 1u; i + 1u < m2; ++i) {
                    if (k2[i]) {
                        r = po_d2vec_push_(&simp, rev[i], LNV_PATH_OPS_MAX_OUTPUT_POINTS);
                        if (r != LNV_OK) break;
                    }
                }
            }
            lnv_free(alloc, k1, (size_t)m1, 1u);
            lnv_free(alloc, k2, (size_t)m2, 1u);
            lnv_free(alloc, rev, rev_b, LNV_ALIGNOF(PoD2_));
            if (r != LNV_OK) { po_d2vec_free_(&dedup); po_d2vec_free_(&simp); goto fail; }
        }

        for (i = 0u; i < simp.count; ++i) {
            LnvVec2 pt = po_v2_(simp.data[i].x, simp.data[i].y);
            r = po_out_push_verb_(alloc, out_path, (LnvPathVerb)(i == 0u ? LNV_PATH_MOVE_TO : LNV_PATH_LINE_TO), &pt, 1u);
            if (r != LNV_OK) { po_d2vec_free_(&dedup); po_d2vec_free_(&simp); goto fail; }
        }
        if (cs->closed && simp.count > 0u) {
            r = po_out_push_verb_(alloc, out_path, LNV_PATH_CLOSE, NULL, 0u);
            if (r != LNV_OK) { po_d2vec_free_(&dedup); po_d2vec_free_(&simp); goto fail; }
        }
        po_d2vec_free_(&dedup);
        po_d2vec_free_(&simp);
    }

    po_d2vec_free_(&pts);
    po_cvec_free_(&contours);
    return LNV_OK;

fail:
    po_d2vec_free_(&pts);
    po_cvec_free_(&contours);
    po_out_fail_(out_path);
    return r;
}

/* ==== Reusable immutable LnvPathMeasure ======================================================== */

typedef struct PoMeasSeg_ {
    LnvPathVerb verb;          /* LNV_PATH_LINE_TO, QUAD_TO, or CUBIC_TO (CLOSE stored as LINE_TO) */
    uint8_t is_contour_start;
    PoD2_ p[4];
    double start_dist;
    double end_dist;
    uint32_t sample_first;
    uint32_t sample_count;     /* number of flattened polyline intervals (>= 1) */
} PoMeasSeg_;

typedef struct PoMeasSample_ {
    double dist;               /* cumulative arc length at end of interval */
    double t;                  /* curve parameter in (0, 1] at end of interval */
    uint32_t seg_idx;
    PoD2_ pos;
} PoMeasSample_;

struct LnvPathMeasure {
    const LnvAllocator *alloc;
    PoMeasSeg_ *segs;
    uint32_t seg_count;
    uint32_t seg_cap;
    PoMeasSample_ *samples;    /* cumulative monotonic table for O(log n) lookup */
    uint32_t sample_count;
    uint32_t sample_cap;
    PoD2_ first_pos;
    bool has_pos;
    double total_length;
};

static PoD2_ po_eval_seg_pos_(const PoMeasSeg_ *s, double t)
{
    double u = 1.0 - t;
    if (s->verb == LNV_PATH_LINE_TO) {
        return po_d2_(s->p[0].x + (s->p[1].x - s->p[0].x) * t,
                      s->p[0].y + (s->p[1].y - s->p[0].y) * t);
    }
    if (s->verb == LNV_PATH_QUAD_TO) {
        return po_d2_(u * u * s->p[0].x + 2.0 * u * t * s->p[1].x + t * t * s->p[2].x,
                      u * u * s->p[0].y + 2.0 * u * t * s->p[1].y + t * t * s->p[2].y);
    }
    return po_d2_(u * u * u * s->p[0].x + 3.0 * u * u * t * s->p[1].x +
                  3.0 * u * t * t * s->p[2].x + t * t * t * s->p[3].x,
                  u * u * u * s->p[0].y + 3.0 * u * u * t * s->p[1].y +
                  3.0 * u * t * t * s->p[2].y + t * t * t * s->p[3].y);
}

static PoD2_ po_eval_seg_tan_(const PoMeasSeg_ *s, double t)
{
    double dx, dy, len;
    double u = 1.0 - t;
    if (s->verb == LNV_PATH_LINE_TO) {
        dx = s->p[1].x - s->p[0].x;
        dy = s->p[1].y - s->p[0].y;
    } else if (s->verb == LNV_PATH_QUAD_TO) {
        dx = 2.0 * u * (s->p[1].x - s->p[0].x) + 2.0 * t * (s->p[2].x - s->p[1].x);
        dy = 2.0 * u * (s->p[1].y - s->p[0].y) + 2.0 * t * (s->p[2].y - s->p[1].y);
    } else {
        dx = 3.0 * u * u * (s->p[1].x - s->p[0].x) +
             6.0 * u * t * (s->p[2].x - s->p[1].x) +
             3.0 * t * t * (s->p[3].x - s->p[2].x);
        dy = 3.0 * u * u * (s->p[1].y - s->p[0].y) +
             6.0 * u * t * (s->p[2].y - s->p[1].y) +
             3.0 * t * t * (s->p[3].y - s->p[2].y);
    }
    len = hypot(dx, dy);
    if (len <= 1e-12) return po_d2_(1.0, 0.0);
    return po_d2_(dx / len, dy / len);
}

static void po_split_quad_(PoD2_ p0, PoD2_ p1, PoD2_ p2, double t, PoD2_ left[3], PoD2_ right[3])
{
    PoD2_ p01 = po_d2_(p0.x + (p1.x - p0.x) * t, p0.y + (p1.y - p0.y) * t);
    PoD2_ p12 = po_d2_(p1.x + (p2.x - p1.x) * t, p1.y + (p2.y - p1.y) * t);
    PoD2_ p012 = po_d2_(p01.x + (p12.x - p01.x) * t, p01.y + (p12.y - p01.y) * t);
    left[0] = p0; left[1] = p01; left[2] = p012;
    right[0] = p012; right[1] = p12; right[2] = p2;
}

static void po_split_cubic_(PoD2_ p0, PoD2_ p1, PoD2_ p2, PoD2_ p3, double t, PoD2_ left[4], PoD2_ right[4])
{
    PoD2_ p01 = po_d2_(p0.x + (p1.x - p0.x) * t, p0.y + (p1.y - p0.y) * t);
    PoD2_ p12 = po_d2_(p1.x + (p2.x - p1.x) * t, p1.y + (p2.y - p1.y) * t);
    PoD2_ p23 = po_d2_(p2.x + (p3.x - p2.x) * t, p2.y + (p3.y - p2.y) * t);
    PoD2_ p012 = po_d2_(p01.x + (p12.x - p01.x) * t, p01.y + (p12.y - p01.y) * t);
    PoD2_ p123 = po_d2_(p12.x + (p23.x - p12.x) * t, p12.y + (p23.y - p12.y) * t);
    PoD2_ p0123 = po_d2_(p012.x + (p123.x - p012.x) * t, p012.y + (p123.y - p012.y) * t);
    left[0] = p0; left[1] = p01; left[2] = p012; left[3] = p0123;
    right[0] = p0123; right[1] = p123; right[2] = p23; right[3] = p3;
}

static LnvResult po_meas_push_seg_(LnvPathMeasure *m, PoMeasSeg_ seg, uint32_t *out_idx)
{
    if (m->seg_count >= PO_MAX_WORK_EDGES_) return LNV_ERR_LIMIT_EXCEEDED;
    if (m->seg_count == m->seg_cap) {
        uint32_t nc = m->seg_cap == 0u ? 16u : m->seg_cap * 2u;
        size_t old_b = 0u, new_b = 0u;
        PoMeasSeg_ *nd;
        if (lnv_mul_overflow_size((size_t)m->seg_cap, sizeof(PoMeasSeg_), &old_b) ||
            lnv_mul_overflow_size((size_t)nc, sizeof(PoMeasSeg_), &new_b)) {
            return LNV_ERR_LIMIT_EXCEEDED;
        }
        nd = (PoMeasSeg_ *)lnv_realloc(m->alloc, m->segs, old_b, new_b, LNV_ALIGNOF(PoMeasSeg_));
        if (nd == NULL) return LNV_ERR_OUT_OF_MEMORY;
        m->segs = nd;
        m->seg_cap = nc;
    }
    *out_idx = m->seg_count;
    m->segs[m->seg_count++] = seg;
    return LNV_OK;
}

static LnvResult po_meas_push_sample_(LnvPathMeasure *m, PoMeasSample_ s)
{
    if (m->sample_count >= LNV_PATH_OPS_MAX_OUTPUT_POINTS) return LNV_ERR_LIMIT_EXCEEDED;
    if (m->sample_count == m->sample_cap) {
        uint32_t nc = m->sample_cap == 0u ? 32u : m->sample_cap * 2u;
        size_t old_b = 0u, new_b = 0u;
        PoMeasSample_ *nd;
        if (nc > LNV_PATH_OPS_MAX_OUTPUT_POINTS) nc = LNV_PATH_OPS_MAX_OUTPUT_POINTS;
        if (lnv_mul_overflow_size((size_t)m->sample_cap, sizeof(PoMeasSample_), &old_b) ||
            lnv_mul_overflow_size((size_t)nc, sizeof(PoMeasSample_), &new_b)) {
            return LNV_ERR_LIMIT_EXCEEDED;
        }
        nd = (PoMeasSample_ *)lnv_realloc(m->alloc, m->samples, old_b, new_b, LNV_ALIGNOF(PoMeasSample_));
        if (nd == NULL) return LNV_ERR_OUT_OF_MEMORY;
        m->samples = nd;
        m->sample_cap = nc;
    }
    m->samples[m->sample_count++] = s;
    return LNV_OK;
}

static LnvResult po_meas_append_seg_(LnvPathMeasure *m,
                                     LnvPathVerb verb,
                                     bool is_contour_start,
                                     PoD2_ p0, PoD2_ p1, PoD2_ p2, PoD2_ p3,
                                     double tol)
{
    PoMeasSeg_ seg;
    uint32_t seg_idx = 0u;
    PoD2_ prev = p0;
    LnvResult r;

    memset(&seg, 0, sizeof(seg));
    seg.verb = verb;
    seg.is_contour_start = is_contour_start ? 1u : 0u;
    seg.p[0] = p0; seg.p[1] = p1; seg.p[2] = p2; seg.p[3] = p3;
    seg.start_dist = m->total_length;
    seg.sample_first = m->sample_count;
    r = po_meas_push_seg_(m, seg, &seg_idx);
    if (r != LNV_OK) return r;

    if (verb == LNV_PATH_LINE_TO) {
        double len = hypot(p1.x - p0.x, p1.y - p0.y);
        PoMeasSample_ s;
        m->total_length += len;
        s.dist = m->total_length;
        s.t = 1.0;
        s.seg_idx = seg_idx;
        s.pos = p1;
        r = po_meas_push_sample_(m, s);
        if (r != LNV_OK) return r;
    } else if (verb == LNV_PATH_QUAD_TO) {
        typedef struct { PoD2_ a, b, c; double t0, t1; uint32_t depth; } QSub_;
        QSub_ stack[PO_QUAD_MAX_DEPTH_ + 2u];
        uint32_t sp = 0u;
        stack[sp].a = p0; stack[sp].b = p1; stack[sp].c = p2;
        stack[sp].t0 = 0.0; stack[sp].t1 = 1.0; stack[sp].depth = 0u;
        sp++;
        while (sp > 0u) {
            QSub_ cur = stack[--sp];
            double err = 0.25 * (fabs(cur.a.x - 2.0 * cur.b.x + cur.c.x) +
                                 fabs(cur.a.y - 2.0 * cur.b.y + cur.c.y));
            if (err <= tol || cur.depth >= PO_QUAD_MAX_DEPTH_) {
                PoMeasSample_ s;
                m->total_length += hypot(cur.c.x - prev.x, cur.c.y - prev.y);
                prev = cur.c;
                s.dist = m->total_length;
                s.t = cur.t1;
                s.seg_idx = seg_idx;
                s.pos = cur.c;
                r = po_meas_push_sample_(m, s);
                if (r != LNV_OK) return r;
            } else {
                PoD2_ l[3], ri[3];
                double tm = 0.5 * (cur.t0 + cur.t1);
                po_split_quad_(cur.a, cur.b, cur.c, 0.5, l, ri);
                stack[sp].a = ri[0]; stack[sp].b = ri[1]; stack[sp].c = ri[2];
                stack[sp].t0 = tm; stack[sp].t1 = cur.t1; stack[sp].depth = cur.depth + 1u;
                sp++;
                stack[sp].a = l[0]; stack[sp].b = l[1]; stack[sp].c = l[2];
                stack[sp].t0 = cur.t0; stack[sp].t1 = tm; stack[sp].depth = cur.depth + 1u;
                sp++;
            }
        }
    } else {
        typedef struct { PoD2_ a, b, c, d; double t0, t1; uint32_t depth; } CSub_;
        CSub_ stack[PO_CUBIC_MAX_DEPTH_ + 2u];
        uint32_t sp = 0u;
        stack[sp].a = p0; stack[sp].b = p1; stack[sp].c = p2; stack[sp].d = p3;
        stack[sp].t0 = 0.0; stack[sp].t1 = 1.0; stack[sp].depth = 0u;
        sp++;
        while (sp > 0u) {
            CSub_ cur = stack[--sp];
            double ux = 3.0 * cur.b.x - 2.0 * cur.a.x - cur.d.x;
            double uy = 3.0 * cur.b.y - 2.0 * cur.a.y - cur.d.y;
            double vx = 3.0 * cur.c.x - 2.0 * cur.d.x - cur.a.x;
            double vy = 3.0 * cur.c.y - 2.0 * cur.d.y - cur.a.y;
            double err2 = (ux * ux + uy * uy > vx * vx + vy * vy ? ux * ux + uy * uy : vx * vx + vy * vy) / 16.0;
            if (err2 <= tol * tol || cur.depth >= PO_CUBIC_MAX_DEPTH_) {
                PoMeasSample_ s;
                m->total_length += hypot(cur.d.x - prev.x, cur.d.y - prev.y);
                prev = cur.d;
                s.dist = m->total_length;
                s.t = cur.t1;
                s.seg_idx = seg_idx;
                s.pos = cur.d;
                r = po_meas_push_sample_(m, s);
                if (r != LNV_OK) return r;
            } else {
                PoD2_ l[4], ri[4];
                double tm = 0.5 * (cur.t0 + cur.t1);
                po_split_cubic_(cur.a, cur.b, cur.c, cur.d, 0.5, l, ri);
                stack[sp].a = ri[0]; stack[sp].b = ri[1]; stack[sp].c = ri[2]; stack[sp].d = ri[3];
                stack[sp].t0 = tm; stack[sp].t1 = cur.t1; stack[sp].depth = cur.depth + 1u;
                sp++;
                stack[sp].a = l[0]; stack[sp].b = l[1]; stack[sp].c = l[2]; stack[sp].d = l[3];
                stack[sp].t0 = cur.t0; stack[sp].t1 = tm; stack[sp].depth = cur.depth + 1u;
                sp++;
            }
        }
    }

    m->segs[seg_idx].end_dist = m->total_length;
    m->segs[seg_idx].sample_count = m->sample_count - m->segs[seg_idx].sample_first;
    return LNV_OK;
}

LnvResult lnv_path_measure_create(const LnvAllocator *alloc,
                                  const LnvPathData *path,
                                  float tolerance,
                                  LnvPathMeasure **out_measure)
{
    float tol = 0.0f;
    LnvPathMeasure *m = NULL;
    uint32_t vi, pi = 0u;
    bool open = false, contour_first_seg = true;
    PoD2_ cur = po_d2_(0.0, 0.0), start = po_d2_(0.0, 0.0);
    LnvResult r;

    if (out_measure != NULL) *out_measure = NULL;
    if (alloc == NULL || path == NULL || out_measure == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = po_norm_tol_(tolerance, &tol);
    if (r != LNV_OK) return r;
    r = po_validate_input_(path);
    if (r != LNV_OK) return r;

    m = (LnvPathMeasure *)lnv_alloc(alloc, sizeof(LnvPathMeasure), LNV_ALIGNOF(LnvPathMeasure));
    if (m == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(m, 0, sizeof(*m));
    m->alloc = alloc;

    for (vi = 0u; vi < path->verb_count; ++vi) {
        LnvPathVerb v = path->verbs[vi];
        switch (v) {
            case LNV_PATH_MOVE_TO: {
                PoD2_ p = po_d2_((double)path->points[pi].x, (double)path->points[pi].y);
                pi += 1u;
                if (!m->has_pos) { m->first_pos = p; m->has_pos = true; }
                cur = p;
                start = p;
                open = true;
                contour_first_seg = true;
                break;
            }
            case LNV_PATH_LINE_TO: {
                PoD2_ p = po_d2_((double)path->points[pi].x, (double)path->points[pi].y);
                pi += 1u;
                if (!m->has_pos) { m->first_pos = cur; m->has_pos = true; }
                r = po_meas_append_seg_(m, LNV_PATH_LINE_TO, contour_first_seg, cur, p, p, p, (double)tol);
                if (r != LNV_OK) goto fail;
                cur = p;
                open = true;
                contour_first_seg = false;
                break;
            }
            case LNV_PATH_QUAD_TO: {
                PoD2_ p1 = po_d2_((double)path->points[pi].x, (double)path->points[pi].y);
                PoD2_ p2 = po_d2_((double)path->points[pi + 1u].x, (double)path->points[pi + 1u].y);
                pi += 2u;
                if (!m->has_pos) { m->first_pos = cur; m->has_pos = true; }
                r = po_meas_append_seg_(m, LNV_PATH_QUAD_TO, contour_first_seg, cur, p1, p2, p2, (double)tol);
                if (r != LNV_OK) goto fail;
                cur = p2;
                open = true;
                contour_first_seg = false;
                break;
            }
            case LNV_PATH_CUBIC_TO: {
                PoD2_ p1 = po_d2_((double)path->points[pi].x, (double)path->points[pi].y);
                PoD2_ p2 = po_d2_((double)path->points[pi + 1u].x, (double)path->points[pi + 1u].y);
                PoD2_ p3 = po_d2_((double)path->points[pi + 2u].x, (double)path->points[pi + 2u].y);
                pi += 3u;
                if (!m->has_pos) { m->first_pos = cur; m->has_pos = true; }
                r = po_meas_append_seg_(m, LNV_PATH_CUBIC_TO, contour_first_seg, cur, p1, p2, p3, (double)tol);
                if (r != LNV_OK) goto fail;
                cur = p3;
                open = true;
                contour_first_seg = false;
                break;
            }
            case LNV_PATH_CLOSE:
                if (open) {
                    if (hypot(start.x - cur.x, start.y - cur.y) > 0.0) {
                        r = po_meas_append_seg_(m, LNV_PATH_LINE_TO, contour_first_seg,
                                                cur, start, start, start, (double)tol);
                        if (r != LNV_OK) goto fail;
                    }
                    cur = start;
                    open = false;
                    contour_first_seg = true;
                }
                break;
            default:
                r = LNV_ERR_INVALID_ARGUMENT;
                goto fail;
        }
    }

    *out_measure = m;
    return LNV_OK;

fail:
    lnv_path_measure_destroy(m);
    return r;
}

void lnv_path_measure_destroy(LnvPathMeasure *measure)
{
    const LnvAllocator *a;
    if (measure == NULL) return;
    a = measure->alloc;
    if (measure->segs != NULL && measure->seg_cap > 0u) {
        lnv_free(a, measure->segs, (size_t)measure->seg_cap * sizeof(PoMeasSeg_), LNV_ALIGNOF(PoMeasSeg_));
    }
    if (measure->samples != NULL && measure->sample_cap > 0u) {
        lnv_free(a, measure->samples, (size_t)measure->sample_cap * sizeof(PoMeasSample_), LNV_ALIGNOF(PoMeasSample_));
    }
    lnv_free(a, measure, sizeof(LnvPathMeasure), LNV_ALIGNOF(LnvPathMeasure));
}

float lnv_path_measure_length(const LnvPathMeasure *measure)
{
    if (measure == NULL) return 0.0f;
    return measure->total_length < (double)FLT_MAX ? (float)measure->total_length : FLT_MAX;
}

static void po_meas_locate_(const LnvPathMeasure *m, double d, uint32_t *out_seg, double *out_t)
{
    uint32_t lo = 0u, hi = m->sample_count;
    const PoMeasSample_ *s;
    double prev_d, prev_t, span, frac;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        if (m->samples[mid].dist < d) lo = mid + 1u;
        else hi = mid;
    }
    if (lo >= m->sample_count) lo = m->sample_count - 1u;
    s = &m->samples[lo];
    if (lo == 0u || m->samples[lo - 1u].seg_idx != s->seg_idx) {
        prev_d = m->segs[s->seg_idx].start_dist;
        prev_t = 0.0;
    } else {
        prev_d = m->samples[lo - 1u].dist;
        prev_t = m->samples[lo - 1u].t;
    }
    span = s->dist - prev_d;
    frac = (span > 1e-18) ? ((d - prev_d) / span) : 0.0;
    if (frac < 0.0) frac = 0.0;
    if (frac > 1.0) frac = 1.0;
    *out_seg = s->seg_idx;
    *out_t = prev_t + (s->t - prev_t) * frac;
}

LnvResult lnv_path_measure_sample(const LnvPathMeasure *measure,
                                  float distance,
                                  LnvPathSample *out_sample)
{
    double d;
    uint32_t seg_idx = 0u;
    double t = 0.0;
    PoD2_ pos, tan;
    if (measure == NULL || out_sample == NULL || !isfinite(distance)) return LNV_ERR_INVALID_ARGUMENT;
    if (measure->sample_count == 0u || measure->total_length <= 0.0) {
        out_sample->position = measure->has_pos ? po_v2_(measure->first_pos.x, measure->first_pos.y) : po_v2_(0.0, 0.0);
        out_sample->tangent = po_v2_(1.0, 0.0);
        return LNV_OK;
    }
    d = (double)distance;
    if (d < 0.0) d = 0.0;
    if (d > measure->total_length) d = measure->total_length;
    po_meas_locate_(measure, d, &seg_idx, &t);
    pos = po_eval_seg_pos_(&measure->segs[seg_idx], t);
    tan = po_eval_seg_tan_(&measure->segs[seg_idx], t);
    out_sample->position = po_v2_(pos.x, pos.y);
    out_sample->tangent = po_v2_(tan.x, tan.y);
    return LNV_OK;
}

static void po_meas_subseg_(const PoMeasSeg_ *s, double t0, double t1, PoD2_ out_p[4])
{
    if (t0 <= 0.0 && t1 >= 1.0) {
        out_p[0] = s->p[0]; out_p[1] = s->p[1]; out_p[2] = s->p[2]; out_p[3] = s->p[3];
        return;
    }
    if (s->verb == LNV_PATH_LINE_TO) {
        out_p[0] = po_eval_seg_pos_(s, t0);
        out_p[1] = po_eval_seg_pos_(s, t1);
        out_p[2] = out_p[1];
        out_p[3] = out_p[1];
    } else if (s->verb == LNV_PATH_QUAD_TO) {
        PoD2_ l[3], ri[3];
        if (t1 < 1.0) {
            po_split_quad_(s->p[0], s->p[1], s->p[2], t1, l, ri);
            if (t0 > 0.0 && t1 > 0.0) {
                PoD2_ l2[3], r2[3];
                po_split_quad_(l[0], l[1], l[2], t0 / t1, l2, r2);
                out_p[0] = r2[0]; out_p[1] = r2[1]; out_p[2] = r2[2]; out_p[3] = r2[2];
            } else {
                out_p[0] = l[0]; out_p[1] = l[1]; out_p[2] = l[2]; out_p[3] = l[2];
            }
        } else {
            po_split_quad_(s->p[0], s->p[1], s->p[2], t0, l, ri);
            out_p[0] = ri[0]; out_p[1] = ri[1]; out_p[2] = ri[2]; out_p[3] = ri[2];
        }
    } else {
        PoD2_ l[4], ri[4];
        if (t1 < 1.0) {
            po_split_cubic_(s->p[0], s->p[1], s->p[2], s->p[3], t1, l, ri);
            if (t0 > 0.0 && t1 > 0.0) {
                PoD2_ l2[4], r2[4];
                po_split_cubic_(l[0], l[1], l[2], l[3], t0 / t1, l2, r2);
                out_p[0] = r2[0]; out_p[1] = r2[1]; out_p[2] = r2[2]; out_p[3] = r2[3];
            } else {
                out_p[0] = l[0]; out_p[1] = l[1]; out_p[2] = l[2]; out_p[3] = l[3];
            }
        } else {
            po_split_cubic_(s->p[0], s->p[1], s->p[2], s->p[3], t0, l, ri);
            out_p[0] = ri[0]; out_p[1] = ri[1]; out_p[2] = ri[2]; out_p[3] = ri[3];
        }
    }
}

LnvResult lnv_path_measure_segment(const LnvPathMeasure *measure,
                                   float start_distance,
                                   float end_distance,
                                   bool append,
                                   LnvPathOwned *out_path)
{
    double d0, d1;
    uint32_t s0 = 0u, s1 = 0u, i;
    double t0 = 0.0, t1 = 0.0;
    uint32_t add_verbs = 0u, add_points = 0u;
    uint32_t base_v, base_p;
    bool need_move = true;
    LnvResult r;

    if (measure == NULL || out_path == NULL) {
        if (out_path != NULL) po_out_fail_(out_path);
        return LNV_ERR_INVALID_ARGUMENT;
    }
    /* Regardless of `append`, out_path->alloc must be NULL or match measure->alloc. */
    if (out_path->alloc != NULL && out_path->alloc != measure->alloc) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (!isfinite(start_distance) || !isfinite(end_distance)) {
        po_out_fail_(out_path);
        return LNV_ERR_INVALID_ARGUMENT;
    }

    d0 = (double)start_distance;
    d1 = (double)end_distance;
    if (d0 < 0.0) d0 = 0.0;
    if (d1 > measure->total_length) d1 = measure->total_length;

    if (!append) {
        out_path->verb_count = 0u;
        out_path->point_count = 0u;
        out_path->fill_rule = LNV_FILL_NONZERO;
    }
    out_path->size = (uint32_t)sizeof(LnvPathOwned);
    out_path->alloc = measure->alloc;

    if (measure->sample_count == 0u || measure->total_length <= 0.0 || d0 >= d1) {
        return LNV_OK;
    }

    if (d0 <= 0.0) {
        s0 = 0u;
        t0 = 0.0;
    } else {
        po_meas_locate_(measure, d0, &s0, &t0);
    }
    if (d1 >= measure->total_length) {
        s1 = measure->seg_count - 1u;
        t1 = 1.0;
    } else {
        po_meas_locate_(measure, d1, &s1, &t1);
    }

    /* Pass 1: compute exact output counts so matching-capacity calls do zero allocations. */
    need_move = true;
    for (i = s0; i <= s1; ++i) {
        const PoMeasSeg_ *s = &measure->segs[i];
        double lt0 = (i == s0) ? t0 : 0.0;
        double lt1 = (i == s1) ? t1 : 1.0;
        uint32_t pts_n;
        if (lt1 <= lt0) continue;
        if (need_move || s->is_contour_start) {
            add_verbs += 1u;
            add_points += 1u;
            need_move = false;
        }
        pts_n = (s->verb == LNV_PATH_LINE_TO) ? 1u : (s->verb == LNV_PATH_QUAD_TO ? 2u : 3u);
        if (add_verbs > UINT32_MAX - 1u || add_points > LNV_PATH_OPS_MAX_OUTPUT_POINTS - pts_n) {
            po_out_fail_(out_path);
            return LNV_ERR_LIMIT_EXCEEDED;
        }
        add_verbs += 1u;
        add_points += pts_n;
    }

    base_v = out_path->verb_count;
    base_p = out_path->point_count;
    if (base_v > UINT32_MAX - add_verbs || base_p > LNV_PATH_OPS_MAX_OUTPUT_POINTS - add_points) {
        po_out_fail_(out_path);
        return LNV_ERR_LIMIT_EXCEEDED;
    }
    r = po_out_reserve_(measure->alloc, out_path, base_v + add_verbs, base_p + add_points, append);
    if (r != LNV_OK) return r;

    /* Pass 2: emit original verbs (CLOSE already stored as LINE_TO) with exact de Casteljau splits. */
    need_move = true;
    for (i = s0; i <= s1; ++i) {
        const PoMeasSeg_ *s = &measure->segs[i];
        double lt0 = (i == s0) ? t0 : 0.0;
        double lt1 = (i == s1) ? t1 : 1.0;
        PoD2_ sp[4];
        if (lt1 <= lt0) continue;
        po_meas_subseg_(s, lt0, lt1, sp);
        if (need_move || s->is_contour_start) {
            out_path->verbs[out_path->verb_count++] = LNV_PATH_MOVE_TO;
            out_path->points[out_path->point_count++] = po_v2_(sp[0].x, sp[0].y);
            need_move = false;
        }
        out_path->verbs[out_path->verb_count++] = s->verb;
        if (s->verb == LNV_PATH_LINE_TO) {
            out_path->points[out_path->point_count++] = po_v2_(sp[1].x, sp[1].y);
        } else if (s->verb == LNV_PATH_QUAD_TO) {
            out_path->points[out_path->point_count++] = po_v2_(sp[1].x, sp[1].y);
            out_path->points[out_path->point_count++] = po_v2_(sp[2].x, sp[2].y);
        } else {
            out_path->points[out_path->point_count++] = po_v2_(sp[1].x, sp[1].y);
            out_path->points[out_path->point_count++] = po_v2_(sp[2].x, sp[2].y);
            out_path->points[out_path->point_count++] = po_v2_(sp[3].x, sp[3].y);
        }
    }
    return LNV_OK;
}

/* ==== Path interpolation (supports finite extrapolation) ======================================= */

LnvResult lnv_path_interpolate(const LnvAllocator *alloc,
                               const LnvPathData *a,
                               const LnvPathData *b,
                               float t,
                               LnvPathOwned *out_path)
{
    uint32_t i;
    LnvResult r;
    r = po_out_check_alloc_(alloc, out_path);
    if (r != LNV_OK) return r;
    if (a == NULL || b == NULL || !isfinite(t)) {
        po_out_fail_(out_path);
        return LNV_ERR_INVALID_ARGUMENT;
    }
    r = po_validate_input_(a);
    if (r != LNV_OK) { po_out_fail_(out_path); return r; }
    r = po_validate_input_(b);
    if (r != LNV_OK) { po_out_fail_(out_path); return r; }
    if (a->verb_count != b->verb_count || a->point_count != b->point_count) {
        po_out_fail_(out_path);
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (a->verb_count > 0u && memcmp(a->verbs, b->verbs, (size_t)a->verb_count * sizeof(LnvPathVerb)) != 0) {
        po_out_fail_(out_path);
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (a->point_count > LNV_PATH_OPS_MAX_OUTPUT_POINTS) {
        po_out_fail_(out_path);
        return LNV_ERR_LIMIT_EXCEEDED;
    }
    r = po_out_reserve_(alloc, out_path, a->verb_count, a->point_count, false);
    if (r != LNV_OK) return r;
    if (a->verb_count > 0u) memmove(out_path->verbs, a->verbs, (size_t)a->verb_count * sizeof(LnvPathVerb));
    if (t == 0.0f) {
        if (a->point_count > 0u) memmove(out_path->points, a->points, (size_t)a->point_count * sizeof(LnvVec2));
    } else if (t == 1.0f) {
        if (b->point_count > 0u) memmove(out_path->points, b->points, (size_t)b->point_count * sizeof(LnvVec2));
    } else {
        double dt = (double)t;
        for (i = 0u; i < a->point_count; ++i) {
            double x = (double)a->points[i].x + ((double)b->points[i].x - (double)a->points[i].x) * dt;
            double y = (double)a->points[i].y + ((double)b->points[i].y - (double)a->points[i].y) * dt;
            float fx = (float)x;
            float fy = (float)y;
            if (!isfinite(fx) || !isfinite(fy)) {
                po_out_fail_(out_path);
                return LNV_ERR_LIMIT_EXCEEDED;
            }
            out_path->points[i].x = fx;
            out_path->points[i].y = fy;
        }
    }
    out_path->verb_count = a->verb_count;
    out_path->point_count = a->point_count;
    out_path->fill_rule = LNV_FILL_NONZERO;
    return LNV_OK;
}

/* ==== Parametric shape generators ============================================================== */

static LnvResult po_check_out_finite_(LnvPathOwned *out_path)
{
    uint32_t i;
    for (i = 0u; i < out_path->point_count; ++i) {
        if (!isfinite(out_path->points[i].x) || !isfinite(out_path->points[i].y)) {
            po_out_fail_(out_path);
            return LNV_ERR_LIMIT_EXCEEDED;
        }
    }
    return LNV_OK;
}

static LnvResult po_emit_rounded_polygon_(const LnvAllocator *alloc,
                                          const PoD2_ *verts,
                                          uint32_t n,
                                          double corner_radius,
                                          LnvPathOwned *out_path)
{
    uint32_t i;
    LnvResult r;
    out_path->size = (uint32_t)sizeof(LnvPathOwned);
    out_path->alloc = alloc;
    out_path->verb_count = 0u;
    out_path->point_count = 0u;
    out_path->fill_rule = LNV_FILL_NONZERO;

    if (corner_radius <= 0.0) {
        r = po_out_reserve_(alloc, out_path, n + 1u, n, false);
        if (r != LNV_OK) return r;
        for (i = 0u; i < n; ++i) {
            LnvVec2 p = po_v2_(verts[i].x, verts[i].y);
            out_path->verbs[out_path->verb_count++] = (LnvPathVerb)((i == 0u) ? LNV_PATH_MOVE_TO : LNV_PATH_LINE_TO);
            out_path->points[out_path->point_count++] = p;
        }
        out_path->verbs[out_path->verb_count++] = LNV_PATH_CLOSE;
        return LNV_OK;
    }

    r = po_out_reserve_(alloc, out_path, n * 2u + 1u, n * 4u, false);
    if (r != LNV_OK) return r;
    for (i = 0u; i < n; ++i) {
        PoD2_ prev = verts[(i + n - 1u) % n];
        PoD2_ cur = verts[i];
        PoD2_ next = verts[(i + 1u) % n];
        double ax = prev.x - cur.x, ay = prev.y - cur.y;
        double bx = next.x - cur.x, by = next.y - cur.y;
        double la = hypot(ax, ay), lb = hypot(bx, by);
        double max_d = 0.5 * (la < lb ? la : lb);
        PoD2_ p_in, p_out, c1, c2;
        if (la <= 1e-12 || lb <= 1e-12) {
            LnvVec2 pv = po_v2_(cur.x, cur.y);
            out_path->verbs[out_path->verb_count++] = (LnvPathVerb)((i == 0u) ? LNV_PATH_MOVE_TO : LNV_PATH_LINE_TO);
            out_path->points[out_path->point_count++] = pv;
            continue;
        }
        ax /= la; ay /= la;
        bx /= lb; by /= lb;
        {
            double dot = ax * bx + ay * by;
            double ang, half_ang, tan_h, d, turn, k;
            if (dot < -1.0) dot = -1.0;
            if (dot > 1.0) dot = 1.0;
            ang = acos(dot);
            half_ang = 0.5 * ang;
            tan_h = tan(half_ang);
            if (tan_h <= 1e-9) {
                LnvVec2 pv = po_v2_(cur.x, cur.y);
                out_path->verbs[out_path->verb_count++] = (LnvPathVerb)((i == 0u) ? LNV_PATH_MOVE_TO : LNV_PATH_LINE_TO);
                out_path->points[out_path->point_count++] = pv;
                continue;
            }
            d = corner_radius / tan_h;
            if (d > max_d) d = max_d;
            p_in = po_d2_(cur.x + ax * d, cur.y + ay * d);
            p_out = po_d2_(cur.x + bx * d, cur.y + by * d);
            turn = PO_PI_ - ang;
            k = (4.0 / 3.0) * tan(turn * 0.25) * (d * tan_h);
            c1 = po_d2_(p_in.x - ax * k, p_in.y - ay * k);
            c2 = po_d2_(p_out.x - bx * k, p_out.y - by * k);
            out_path->verbs[out_path->verb_count++] = (LnvPathVerb)((i == 0u) ? LNV_PATH_MOVE_TO : LNV_PATH_LINE_TO);
            out_path->points[out_path->point_count++] = po_v2_(p_in.x, p_in.y);
            out_path->verbs[out_path->verb_count++] = LNV_PATH_CUBIC_TO;
            out_path->points[out_path->point_count++] = po_v2_(c1.x, c1.y);
            out_path->points[out_path->point_count++] = po_v2_(c2.x, c2.y);
            out_path->points[out_path->point_count++] = po_v2_(p_out.x, p_out.y);
        }
    }
    out_path->verbs[out_path->verb_count++] = LNV_PATH_CLOSE;
    return LNV_OK;
}

LnvResult lnv_path_make_polygon(const LnvAllocator *alloc,
                                const LnvPathPolygonDesc *desc,
                                LnvPathOwned *out_path)
{
    PoD2_ stack_verts[64];
    PoD2_ *verts = stack_verts;
    size_t heap_bytes = 0u;
    uint32_t i;
    LnvResult r;
    r = po_out_check_alloc_(alloc, out_path);
    if (r != LNV_OK) return r;
    if (desc == NULL || desc->size < (uint32_t)sizeof(LnvPathPolygonDesc) ||
        !isfinite(desc->center.x) || !isfinite(desc->center.y) ||
        !isfinite(desc->radius) || desc->radius <= 0.0f ||
        desc->sides < 3u || desc->sides > LNV_PATH_OPS_MAX_POLY_SIDES ||
        !isfinite(desc->rotation_rad) || !isfinite(desc->corner_radius) ||
        desc->corner_radius < 0.0f) {
        po_out_fail_(out_path);
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (desc->sides > 64u) {
        if (lnv_mul_overflow_size((size_t)desc->sides, sizeof(PoD2_), &heap_bytes)) {
            po_out_fail_(out_path);
            return LNV_ERR_LIMIT_EXCEEDED;
        }
        verts = (PoD2_ *)lnv_alloc(alloc, heap_bytes, LNV_ALIGNOF(PoD2_));
        if (verts == NULL) {
            po_out_fail_(out_path);
            return LNV_ERR_OUT_OF_MEMORY;
        }
    }
    for (i = 0u; i < desc->sides; ++i) {
        double a = (double)desc->rotation_rad + PO_TWO_PI_ * ((double)i / (double)desc->sides);
        verts[i] = po_d2_((double)desc->center.x + (double)desc->radius * cos(a),
                          (double)desc->center.y + (double)desc->radius * sin(a));
    }
    r = po_emit_rounded_polygon_(alloc, verts, desc->sides, (double)desc->corner_radius, out_path);
    if (verts != stack_verts) lnv_free(alloc, verts, heap_bytes, LNV_ALIGNOF(PoD2_));
    return (r == LNV_OK) ? po_check_out_finite_(out_path) : r;
}

LnvResult lnv_path_make_star(const LnvAllocator *alloc,
                             const LnvPathStarDesc *desc,
                             LnvPathOwned *out_path)
{
    PoD2_ stack_verts[64];
    PoD2_ *verts = stack_verts;
    size_t heap_bytes = 0u;
    uint32_t n, i;
    LnvResult r;
    r = po_out_check_alloc_(alloc, out_path);
    if (r != LNV_OK) return r;
    if (desc == NULL || desc->size < (uint32_t)sizeof(LnvPathStarDesc) ||
        !isfinite(desc->center.x) || !isfinite(desc->center.y) ||
        !isfinite(desc->outer_radius) || desc->outer_radius <= 0.0f ||
        !isfinite(desc->inner_radius) || desc->inner_radius < 0.0f ||
        desc->inner_radius > desc->outer_radius ||
        desc->points < 3u || desc->points > LNV_PATH_OPS_MAX_POLY_SIDES ||
        !isfinite(desc->rotation_rad) || !isfinite(desc->corner_radius) ||
        desc->corner_radius < 0.0f) {
        po_out_fail_(out_path);
        return LNV_ERR_INVALID_ARGUMENT;
    }
    n = desc->points * 2u;
    if (n > 64u) {
        if (lnv_mul_overflow_size((size_t)n, sizeof(PoD2_), &heap_bytes)) {
            po_out_fail_(out_path);
            return LNV_ERR_LIMIT_EXCEEDED;
        }
        verts = (PoD2_ *)lnv_alloc(alloc, heap_bytes, LNV_ALIGNOF(PoD2_));
        if (verts == NULL) {
            po_out_fail_(out_path);
            return LNV_ERR_OUT_OF_MEMORY;
        }
    }
    for (i = 0u; i < n; ++i) {
        double a = (double)desc->rotation_rad + PO_PI_ * ((double)i / (double)desc->points);
        double rad = ((i & 1u) == 0u) ? (double)desc->outer_radius : (double)desc->inner_radius;
        verts[i] = po_d2_((double)desc->center.x + rad * cos(a),
                          (double)desc->center.y + rad * sin(a));
    }
    r = po_emit_rounded_polygon_(alloc, verts, n, (double)desc->corner_radius, out_path);
    if (verts != stack_verts) lnv_free(alloc, verts, heap_bytes, LNV_ALIGNOF(PoD2_));
    return (r == LNV_OK) ? po_check_out_finite_(out_path) : r;
}

static LnvResult po_emit_arc_cubics_(const LnvAllocator *alloc,
                                     LnvPathOwned *out_path,
                                     PoD2_ center,
                                     double radius,
                                     double start_rad,
                                     double sweep_rad,
                                     bool start_with_move)
{
    int segs = (int)ceil(fabs(sweep_rad) / PO_HALF_PI_);
    double step, a;
    int i;
    LnvResult r;
    if (segs < 1) segs = 1;
    if (segs > 4) segs = 4;
    step = sweep_rad / (double)segs;
    a = start_rad;
    if (start_with_move) {
        LnvVec2 p0 = po_v2_(center.x + radius * cos(a), center.y + radius * sin(a));
        r = po_out_push_verb_(alloc, out_path, LNV_PATH_MOVE_TO, &p0, 1u);
        if (r != LNV_OK) return r;
    } else {
        LnvVec2 p0 = po_v2_(center.x + radius * cos(a), center.y + radius * sin(a));
        r = po_out_push_verb_(alloc, out_path, LNV_PATH_LINE_TO, &p0, 1u);
        if (r != LNV_OK) return r;
    }
    for (i = 0; i < segs; ++i) {
        double a0 = a;
        double a1 = a + step;
        double k = (4.0 / 3.0) * tan(step * 0.25);
        double c0 = cos(a0), s0 = sin(a0);
        double c1 = cos(a1), s1 = sin(a1);
        LnvVec2 pts[3];
        pts[0] = po_v2_(center.x + radius * (c0 - k * s0), center.y + radius * (s0 + k * c0));
        pts[1] = po_v2_(center.x + radius * (c1 + k * s1), center.y + radius * (s1 - k * c1));
        pts[2] = po_v2_(center.x + radius * c1, center.y + radius * s1);
        r = po_out_push_verb_(alloc, out_path, LNV_PATH_CUBIC_TO, pts, 3u);
        if (r != LNV_OK) return r;
        a = a1;
    }
    return LNV_OK;
}

LnvResult lnv_path_make_arc(const LnvAllocator *alloc,
                            const LnvPathArcDesc *desc,
                            LnvPathOwned *out_path)
{
    double sweep, start;
    PoD2_ c;
    LnvResult r;
    r = po_out_check_alloc_(alloc, out_path);
    if (r != LNV_OK) return r;
    if (desc == NULL || desc->size < (uint32_t)sizeof(LnvPathArcDesc) ||
        !isfinite(desc->center.x) || !isfinite(desc->center.y) ||
        !isfinite(desc->radius) || desc->radius <= 0.0f ||
        !isfinite(desc->inner_radius) || desc->inner_radius < 0.0f ||
        desc->inner_radius >= desc->radius ||
        (!desc->closed_sector && desc->inner_radius > 0.0f) ||
        !isfinite(desc->start_angle_rad) || !isfinite(desc->sweep_angle_rad)) {
        po_out_fail_(out_path);
        return LNV_ERR_INVALID_ARGUMENT;
    }

    out_path->size = (uint32_t)sizeof(LnvPathOwned);
    out_path->alloc = alloc;
    out_path->verb_count = 0u;
    out_path->point_count = 0u;
    out_path->fill_rule = LNV_FILL_NONZERO;

    sweep = (double)desc->sweep_angle_rad;
    if (sweep > PO_TWO_PI_) sweep = PO_TWO_PI_;
    if (sweep < -PO_TWO_PI_) sweep = -PO_TWO_PI_;
    if (sweep == 0.0) return LNV_OK;

    c = po_d2_((double)desc->center.x, (double)desc->center.y);
    start = (double)desc->start_angle_rad;

    r = po_out_reserve_(alloc, out_path, 12u, 28u, false);
    if (r != LNV_OK) return r;

    if (!desc->closed_sector) {
        r = po_emit_arc_cubics_(alloc, out_path, c, (double)desc->radius, start, sweep, true);
        return (r == LNV_OK) ? po_check_out_finite_(out_path) : r;
    }

    if (fabs(sweep) >= PO_TWO_PI_ - 1e-6) {
        /* Full circle (CW in y-down) + optional inner hole circle (CCW in y-down). */
        r = po_emit_arc_cubics_(alloc, out_path, c, (double)desc->radius, start, PO_TWO_PI_, true);
        if (r != LNV_OK) return r;
        r = po_out_push_verb_(alloc, out_path, LNV_PATH_CLOSE, NULL, 0u);
        if (r != LNV_OK) return r;
        if (desc->inner_radius > 0.0f) {
            r = po_emit_arc_cubics_(alloc, out_path, c, (double)desc->inner_radius, start, -PO_TWO_PI_, true);
            if (r != LNV_OK) return r;
            r = po_out_push_verb_(alloc, out_path, LNV_PATH_CLOSE, NULL, 0u);
            if (r != LNV_OK) return r;
        }
        return po_check_out_finite_(out_path);
    }

    /* Closed pie or donut wedge: normalize outer arc CW in y-down (+sweep). */
    if (sweep < 0.0) {
        start += sweep;
        sweep = -sweep;
    }
    r = po_emit_arc_cubics_(alloc, out_path, c, (double)desc->radius, start, sweep, true);
    if (r != LNV_OK) return r;
    if (desc->inner_radius > 0.0f) {
        r = po_emit_arc_cubics_(alloc, out_path, c, (double)desc->inner_radius, start + sweep, -sweep, false);
        if (r != LNV_OK) return r;
    } else {
        LnvVec2 cv = po_v2_(c.x, c.y);
        r = po_out_push_verb_(alloc, out_path, LNV_PATH_LINE_TO, &cv, 1u);
        if (r != LNV_OK) return r;
    }
    r = po_out_push_verb_(alloc, out_path, LNV_PATH_CLOSE, NULL, 0u);
    return (r == LNV_OK) ? po_check_out_finite_(out_path) : r;
}
