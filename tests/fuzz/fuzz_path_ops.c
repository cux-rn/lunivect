/*
 * Fuzz target: Core 2D vector path operations (T6-FX-02, RFC-0029 §2.3).
 * Checks output validity, fill_rule invariant, zero proper crossings in fixed-point grid space,
 * winding strictly in {0, 1} (interior on right in y-down), EVEN_ODD == NONZERO coverage,
 * boolean point-oracle consistency (float coords, multi-contour, curves, near-degenerate inputs),
 * stroke and offset distance oracles on PRNG-randomized probe points, zero leaks, and UB freedom.
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/core.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

typedef struct FzAlloc_ {
    LnvAllocator iface;
    const LnvAllocator *inner;
    uint64_t live_bytes;
} FzAlloc_;

static void *fz_alloc_(void *u, size_t sz, size_t al)
{
    FzAlloc_ *a = (FzAlloc_ *)u;
    void *p = lnv_alloc(a->inner, sz, al);
    if (p != NULL) a->live_bytes += (uint64_t)sz;
    return p;
}

static void *fz_realloc_(void *u, void *ptr, size_t os, size_t ns, size_t al)
{
    FzAlloc_ *a = (FzAlloc_ *)u;
    void *p = lnv_realloc(a->inner, ptr, os, ns, al);
    if (p != NULL) {
        a->live_bytes += (uint64_t)ns;
        a->live_bytes -= (uint64_t)os;
    }
    return p;
}

static void fz_free_(void *u, void *ptr, size_t sz, size_t al)
{
    FzAlloc_ *a = (FzAlloc_ *)u;
    if (ptr != NULL) {
        a->live_bytes -= (uint64_t)sz;
        lnv_free(a->inner, ptr, sz, al);
    }
}

typedef struct FzSeg_ { double x0, y0, x1, y1; } FzSeg_;

static uint64_t fz_rng_next_(uint64_t *st)
{
    uint64_t x = *st;
    if (x == 0u) x = 0x9e3779b97f4a7c15ull;
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    *st = x;
    return x * 2685821657736338717ull;
}

static double fz_rng_range_(uint64_t *st, double lo, double hi)
{
    double u = (double)(fz_rng_next_(st) >> 11) / 9007199254740992.0;
    return lo + (hi - lo) * u;
}

static uint8_t fz_byte_(const uint8_t *data, size_t size, size_t *off)
{
    if (*off >= size) return 0u;
    return data[(*off)++];
}

static double fz_dist_seg_(double px, double py, FzSeg_ s)
{
    double dx = s.x1 - s.x0, dy = s.y1 - s.y0;
    double l2 = dx * dx + dy * dy;
    double t;
    if (l2 <= 1e-24) return hypot(px - s.x0, py - s.y0);
    t = ((px - s.x0) * dx + (py - s.y0) * dy) / l2;
    if (t < 0.0) t = 0.0;
    if (t > 1.0) t = 1.0;
    return hypot(px - (s.x0 + t * dx), py - (s.y0 + t * dy));
}

static double fz_min_dist_(const FzSeg_ *segs, uint32_t n, double px, double py)
{
    double best = 1e30;
    uint32_t i;
    for (i = 0u; i < n; ++i) {
        double d = fz_dist_seg_(px, py, segs[i]);
        if (d < best) best = d;
    }
    return best;
}

static uint32_t fz_collect_segs_(const LnvPathData *p, FzSeg_ *out, uint32_t cap, bool close_open)
{
    uint32_t vi, pi = 0u, n = 0u;
    double cx = 0.0, cy = 0.0, sx = 0.0, sy = 0.0;
    bool open = false;
    for (vi = 0u; vi < p->verb_count; ++vi) {
        LnvPathVerb v = p->verbs[vi];
        if (v == LNV_PATH_MOVE_TO) {
            if (close_open && open && hypot(sx - cx, sy - cy) > 0.0 && n < cap) {
                out[n].x0 = cx; out[n].y0 = cy; out[n].x1 = sx; out[n].y1 = sy; n++;
            }
            cx = sx = p->points[pi].x; cy = sy = p->points[pi].y;
            pi++; open = true;
        } else if (v == LNV_PATH_LINE_TO) {
            if (n < cap) {
                out[n].x0 = cx; out[n].y0 = cy; out[n].x1 = p->points[pi].x; out[n].y1 = p->points[pi].y; n++;
            }
            cx = p->points[pi].x; cy = p->points[pi].y;
            pi++;
        } else if (v == LNV_PATH_QUAD_TO) {
            double x1 = p->points[pi].x, y1 = p->points[pi].y;
            double x2 = p->points[pi + 1u].x, y2 = p->points[pi + 1u].y;
            double px = cx, py = cy;
            int k;
            for (k = 1; k <= 16; ++k) {
                double t = (double)k / 16.0, u = 1.0 - t;
                double nx = u * u * cx + 2.0 * u * t * x1 + t * t * x2;
                double ny = u * u * cy + 2.0 * u * t * y1 + t * t * y2;
                if (n < cap) { out[n].x0 = px; out[n].y0 = py; out[n].x1 = nx; out[n].y1 = ny; n++; }
                px = nx; py = ny;
            }
            cx = x2; cy = y2;
            pi += 2u;
        } else if (v == LNV_PATH_CUBIC_TO) {
            double x1 = p->points[pi].x, y1 = p->points[pi].y;
            double x2 = p->points[pi + 1u].x, y2 = p->points[pi + 1u].y;
            double x3 = p->points[pi + 2u].x, y3 = p->points[pi + 2u].y;
            double px = cx, py = cy;
            int k;
            for (k = 1; k <= 24; ++k) {
                double t = (double)k / 24.0, u = 1.0 - t;
                double nx = u * u * u * cx + 3.0 * u * u * t * x1 + 3.0 * u * t * t * x2 + t * t * t * x3;
                double ny = u * u * u * cy + 3.0 * u * u * t * y1 + 3.0 * u * t * t * y2 + t * t * t * y3;
                if (n < cap) { out[n].x0 = px; out[n].y0 = py; out[n].x1 = nx; out[n].y1 = ny; n++; }
                px = nx; py = ny;
            }
            cx = x3; cy = y3;
            pi += 3u;
        } else if (v == LNV_PATH_CLOSE) {
            if (open && hypot(sx - cx, sy - cy) > 0.0 && n < cap) {
                out[n].x0 = cx; out[n].y0 = cy; out[n].x1 = sx; out[n].y1 = sy; n++;
            }
            cx = sx; cy = sy; open = false;
        }
    }
    if (close_open && open && hypot(sx - cx, sy - cy) > 0.0 && n < cap) {
        out[n].x0 = cx; out[n].y0 = cy; out[n].x1 = sx; out[n].y1 = sy; n++;
    }
    return n;
}

static int fz_winding_(const FzSeg_ *segs, uint32_t n, double px, double py)
{
    int w = 0;
    uint32_t i;
    for (i = 0u; i < n; ++i) {
        FzSeg_ s = segs[i];
        if (s.y0 <= py) {
            if (s.y1 > py && (s.x1 - s.x0) * (py - s.y0) - (px - s.x0) * (s.y1 - s.y0) > 0.0) w++;
        } else if (s.y1 <= py && (s.x1 - s.x0) * (py - s.y0) - (px - s.x0) * (s.y1 - s.y0) < 0.0) {
            w--;
        }
    }
    return w;
}

static double fz_min_vertex_dist_(const FzSeg_ *segs, uint32_t n, double px, double py)
{
    double best = 1e30;
    uint32_t i;
    for (i = 0u; i < n; ++i) {
        double d0 = hypot(px - segs[i].x0, py - segs[i].y0);
        double d1 = hypot(px - segs[i].x1, py - segs[i].y1);
        if (d0 < best) best = d0;
        if (d1 < best) best = d1;
    }
    return best;
}

static bool fz_inside_(const FzSeg_ *segs, uint32_t n, LnvFillRule rule, double px, double py)
{
    int w = fz_winding_(segs, n, px, py);
    return (rule == LNV_FILL_EVEN_ODD) ? ((w & 1) != 0) : (w != 0);
}

static int fz_sgn_cross_i64_(int64_t ax, int64_t ay, int64_t bx, int64_t by)
{
    /* Coordinates are in [-200..200] * 1024 (~2^18), so products fit comfortably in int64_t. */
    int64_t c = ax * by - ay * bx;
    return (c > 0) ? 1 : ((c < 0) ? -1 : 0);
}

static void fz_check_output_invariants_(const LnvPathOwned *out, FzSeg_ *so, uint32_t *out_no,
                                        uint32_t max_no, uint64_t *rng)
{
    LnvPathData od = lnv_path_owned_data(out);
    uint32_t vi, no, i, j, k;
    if (lnv_path_validate(&od) != LNV_OK) abort();
    if (out->fill_rule != LNV_FILL_NONZERO) abort();
    for (vi = 0u; vi < od.verb_count; ++vi) {
        if (od.verbs[vi] != LNV_PATH_MOVE_TO &&
            od.verbs[vi] != LNV_PATH_LINE_TO &&
            od.verbs[vi] != LNV_PATH_CLOSE) {
            abort();
        }
    }
    no = fz_collect_segs_(&od, so, max_no, true);
    *out_no = no;
    if (no == 0u || no >= max_no) return;

    /* No proper interior crossings in fixed-point 1/1024 grid space. */
    if (no <= 256u) {
        for (i = 0u; i < no; ++i) {
            int64_t ax0 = (int64_t)llround(so[i].x0 * 1024.0);
            int64_t ay0 = (int64_t)llround(so[i].y0 * 1024.0);
            int64_t ax1 = (int64_t)llround(so[i].x1 * 1024.0);
            int64_t ay1 = (int64_t)llround(so[i].y1 * 1024.0);
            for (j = i + 1u; j < no; ++j) {
                int64_t bx0 = (int64_t)llround(so[j].x0 * 1024.0);
                int64_t by0 = (int64_t)llround(so[j].y0 * 1024.0);
                int64_t bx1 = (int64_t)llround(so[j].x1 * 1024.0);
                int64_t by1 = (int64_t)llround(so[j].y1 * 1024.0);
                int s1, s2, s3, s4;
                if ((ax0 == bx0 && ay0 == by0) || (ax0 == bx1 && ay0 == by1) ||
                    (ax1 == bx0 && ay1 == by0) || (ax1 == bx1 && ay1 == by1)) {
                    continue;
                }
                s1 = fz_sgn_cross_i64_(ax1 - ax0, ay1 - ay0, bx0 - ax0, by0 - ay0);
                s2 = fz_sgn_cross_i64_(ax1 - ax0, ay1 - ay0, bx1 - ax0, by1 - ay0);
                s3 = fz_sgn_cross_i64_(bx1 - bx0, by1 - by0, ax0 - bx0, ay0 - by0);
                s4 = fz_sgn_cross_i64_(bx1 - bx0, by1 - by0, ax1 - bx0, ay1 - by0);
                if (s1 * s2 < 0 && s3 * s4 < 0) abort();
            }
        }
    }

    /* Output winding at points away from boundary must be strictly 0 or 1 (interior on right). */
    for (k = 0u; k < 24u; ++k) {
        double px = fz_rng_range_(rng, -130.0, 130.0);
        double py = fz_rng_range_(rng, -130.0, 130.0);
        int w;
        if (fz_min_dist_(so, no, px, py) < 1.0) continue;
        w = fz_winding_(so, no, px, py);
        if (w != 0 && w != 1) abort();
    }
}

static float fz_coord_(const uint8_t *data, size_t size, size_t *off, uint32_t mode)
{
    uint8_t b0 = fz_byte_(data, size, off);
    if (mode == 1u) {
        /* Sub-pixel float coordinates. */
        uint8_t b1 = fz_byte_(data, size, off);
        return (float)((int)b0 - 128) * 0.75f + (float)((int)b1 - 128) / 256.0f;
    }
    if (mode == 3u) {
        /* Near-degenerate / quantized collinear grid. */
        return (float)(((int)b0 % 9) - 4) * 12.0f + ((b0 & 16u) ? 0.001f : 0.0f);
    }
    return (float)((int)b0 - 128) * 0.75f;
}

static void fz_build_path_(const uint8_t *data, size_t size, size_t *off,
                           LnvPathVerb *verbs, uint32_t *out_vc,
                           LnvVec2 *pts, uint32_t *out_pc,
                           uint32_t max_v, uint32_t max_p,
                           uint32_t mode, bool *out_has_curves, bool *out_all_closed)
{
    uint32_t contours = (mode == 2u) ? (1u + (uint32_t)(fz_byte_(data, size, off) % 3u)) : 1u;
    uint32_t c, vc = 0u, pc = 0u;
    *out_has_curves = false;
    *out_all_closed = true;

    for (c = 0u; c < contours; ++c) {
        uint32_t segs = 2u + (uint32_t)(fz_byte_(data, size, off) % 5u);
        uint32_t s;
        if (vc + 2u >= max_v || pc + 1u >= max_p) break;
        verbs[vc++] = LNV_PATH_MOVE_TO;
        pts[pc].x = fz_coord_(data, size, off, mode);
        pts[pc].y = fz_coord_(data, size, off, mode);
        pc++;
        for (s = 0u; s < segs; ++s) {
            uint8_t kind = (mode == 2u || mode == 1u) ? (fz_byte_(data, size, off) % 5u) : 0u;
            if (kind == 3u && vc + 2u <= max_v && pc + 2u <= max_p) {
                verbs[vc++] = LNV_PATH_QUAD_TO;
                pts[pc].x = fz_coord_(data, size, off, mode); pts[pc].y = fz_coord_(data, size, off, mode); pc++;
                pts[pc].x = fz_coord_(data, size, off, mode); pts[pc].y = fz_coord_(data, size, off, mode); pc++;
                *out_has_curves = true;
            } else if (kind == 4u && vc + 2u <= max_v && pc + 3u <= max_p) {
                verbs[vc++] = LNV_PATH_CUBIC_TO;
                pts[pc].x = fz_coord_(data, size, off, mode); pts[pc].y = fz_coord_(data, size, off, mode); pc++;
                pts[pc].x = fz_coord_(data, size, off, mode); pts[pc].y = fz_coord_(data, size, off, mode); pc++;
                pts[pc].x = fz_coord_(data, size, off, mode); pts[pc].y = fz_coord_(data, size, off, mode); pc++;
                *out_has_curves = true;
            } else if (vc + 2u <= max_v && pc + 1u <= max_p) {
                verbs[vc++] = LNV_PATH_LINE_TO;
                pts[pc].x = fz_coord_(data, size, off, mode); pts[pc].y = fz_coord_(data, size, off, mode); pc++;
            }
        }
        if (vc < max_v) verbs[vc++] = LNV_PATH_CLOSE;
        else *out_all_closed = false;
    }
    *out_vc = vc;
    *out_pc = pc;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    FzAlloc_ fa;
    LnvPathVerb va[40], vb[40];
    LnvVec2 pa[80], pb[80];
    size_t off = 0u;
    uint32_t nva = 0u, npa = 0u, nvb = 0u, npb = 0u, op, ar, br, mode, k;
    bool has_curves_a = false, has_curves_b = false, closed_a = true, closed_b = true;
    LnvPathData da, db;
    LnvPathOwned out = lnv_path_owned_default();
    LnvPathMeasure *m = NULL;
    LnvPathStrokeDesc sd = lnv_path_stroke_desc_default();
    uint64_t rng = 0x517cc1b727220a95ull;
    FzSeg_ sa[256], sb[256], so[512];
    uint32_t na, nb, no = 0u;
    float off_dist;
    LnvStrokeJoin off_join;

    if (size < 12u) return 0;
    for (k = 0u; k < size && k < 8u; ++k) rng = (rng << 8) ^ (uint64_t)data[k];

    fa.inner = lnv_default_allocator();
    fa.live_bytes = 0u;
    fa.iface.size = (uint32_t)sizeof(LnvAllocator);
    fa.iface.user = &fa;
    fa.iface.alloc = fz_alloc_;
    fa.iface.realloc = fz_realloc_;
    fa.iface.free = fz_free_;

    op = (uint32_t)(data[off++] & 3u);
    ar = (uint32_t)(data[off++] & 1u);
    br = (uint32_t)(data[off++] & 1u);
    mode = (uint32_t)(data[off++] & 3u);
    fz_build_path_(data, size, &off, va, &nva, pa, &npa, 40u, 80u, mode, &has_curves_a, &closed_a);
    fz_build_path_(data, size, &off, vb, &nvb, pb, &npb, 40u, 80u, mode, &has_curves_b, &closed_b);
    da.verbs = va; da.verb_count = nva; da.points = pa; da.point_count = npa;
    db.verbs = vb; db.verb_count = nvb; db.points = pb; db.point_count = npb;
    (void)closed_b;

    na = fz_collect_segs_(&da, sa, 256u, true);
    nb = fz_collect_segs_(&db, sb, 256u, true);

    /* 1. Boolean oracle: small fuzz inputs must return LNV_OK (never spurious LIMIT_EXCEEDED). */
    if (lnv_path_boolean(&fa.iface, &da, ar, &db, br, op, 0.25f, &out) != LNV_OK) abort();
    {
        double edge_pad = (has_curves_a || has_curves_b) ? 3.0 : 1.5;
        fz_check_output_invariants_(&out, so, &no, 512u, &rng);
        if (no < 512u && na < 256u && nb < 256u) {
            for (k = 0u; k < 32u; ++k) {
                double px = fz_rng_range_(&rng, -110.0, 110.0);
                double py = fz_rng_range_(&rng, -110.0, 110.0);
                bool ia, ib, exp_in, got_nz, got_eo;
                if (fz_min_dist_(sa, na, px, py) < edge_pad) continue;
                if (fz_min_dist_(sb, nb, px, py) < edge_pad) continue;
                if (fz_min_dist_(so, no, px, py) < 1.5) continue;
                ia = fz_inside_(sa, na, ar, px, py);
                ib = fz_inside_(sb, nb, br, px, py);
                exp_in = (op == 0u) ? (ia || ib) : (op == 1u) ? (ia && !ib) : (op == 2u) ? (ia && ib) : (ia != ib);
                got_nz = fz_inside_(so, no, LNV_FILL_NONZERO, px, py);
                got_eo = fz_inside_(so, no, LNV_FILL_EVEN_ODD, px, py);
                if (got_nz != got_eo || got_nz != exp_in) abort();
            }
        }
    }

    /* 2. Offset distance oracle (against normalized region boundary, Report 54 #2). */
    off_dist = (float)((int)(data[0] % 25u) - 12);
    off_join = (LnvStrokeJoin)(data[1] % 3u);
    if (lnv_path_offset(&fa.iface, &da, ar, off_dist, off_join, 4.0f, 0.25f, &out) != LNV_OK) abort();
    {
        LnvPathData empty = {NULL, 0u, NULL, 0u}, rd;
        LnvPathOwned reg_a = lnv_path_owned_default();
        FzSeg_ sr[256];
        uint32_t nr = 0u;
        double ad = fabs((double)off_dist);
        double max_out = (off_join == LNV_STROKE_JOIN_MITER) ? (ad * 4.0) : ad;
        double pad = has_curves_a ? 2.0 : 1.0;
        if (lnv_path_boolean(&fa.iface, &da, ar, &empty, LNV_FILL_NONZERO,
                             LNV_PATH_BOOL_UNION, 0.25f, &reg_a) != LNV_OK) abort();
        rd = lnv_path_owned_data(&reg_a);
        nr = fz_collect_segs_(&rd, sr, 256u, true);
        fz_check_output_invariants_(&out, so, &no, 512u, &rng);
        if (ad >= 3.0 && no < 512u && nr < 256u) {
            for (k = 0u; k < 24u; ++k) {
                double px = fz_rng_range_(&rng, -120.0, 120.0);
                double py = fz_rng_range_(&rng, -120.0, 120.0);
                double d = fz_min_dist_(sr, nr, px, py);
                double dv = fz_min_vertex_dist_(sr, nr, px, py);
                bool away_from_bevel = (off_join == LNV_STROKE_JOIN_ROUND) || (dv > ad + pad);
                bool in_src = fz_inside_(sr, nr, LNV_FILL_NONZERO, px, py);
                bool in_out = fz_inside_(so, no, LNV_FILL_NONZERO, px, py);
                if (fz_min_dist_(so, no, px, py) < 1.0) continue;
                if (off_dist > 0.0f) {
                    if ((in_src && d > pad) || (away_from_bevel && d < ad - pad)) {
                        if (!in_out) abort();
                    } else if (!in_src && d > max_out + pad) {
                        if (in_out) abort();
                    }
                } else {
                    if (in_src && d > max_out + pad) {
                        if (!in_out) abort();
                    } else if ((!in_src && d > pad) || (away_from_bevel && d < ad - pad)) {
                        if (in_out) abort();
                    }
                }
            }
        }
        lnv_path_owned_free(&reg_a);
    }

    /* 3. Stroke distance oracle (CENTER, solid). */
    sd.width = 1.0f + (float)(data[2] % 20u);
    sd.align = (LnvStrokeAlign)(data[3] % 3u);
    sd.cap = (LnvStrokeCap)(data[4] % 3u);
    sd.join = (LnvStrokeJoin)(data[5] % 3u);
    sd.miter_limit = 4.0f;
    if (lnv_path_stroke_to_outline(&fa.iface, &da, &sd, &out) != LNV_OK) abort();
    {
        double hw = 0.5 * (double)sd.width;
        double max_reach = (sd.join == LNV_STROKE_JOIN_MITER) ? (hw * 4.0) : (hw * 1.42);
        double pad = has_curves_a ? 2.0 : 1.0;
        fz_check_output_invariants_(&out, so, &no, 512u, &rng);
        if (sd.align == LNV_STROKE_CENTER && sd.width >= 3.0f && no < 512u && na < 256u) {
            bool has_len = false;
            uint32_t si;
            for (si = 0u; si < na; ++si) {
                if (hypot(sa[si].x1 - sa[si].x0, sa[si].y1 - sa[si].y0) > 1e-3) {
                    has_len = true;
                    break;
                }
            }
            for (k = 0u; k < 24u; ++k) {
                double px = fz_rng_range_(&rng, -120.0, 120.0);
                double py = fz_rng_range_(&rng, -120.0, 120.0);
                double d = fz_min_dist_(sa, na, px, py);
                double dv = fz_min_vertex_dist_(sa, na, px, py);
                bool away_from_bevel = (sd.join == LNV_STROKE_JOIN_ROUND) || (dv > hw + pad);
                bool away_from_open_butt = closed_a || (sd.cap != LNV_STROKE_CAP_BUTT) || (dv > hw + pad);
                bool in_out = fz_inside_(so, no, LNV_FILL_NONZERO, px, py);
                if (fz_min_dist_(so, no, px, py) < 1.0) continue;
                if (away_from_bevel && away_from_open_butt &&
                    (has_len || sd.cap != LNV_STROKE_CAP_BUTT) && d < hw - pad) {
                    if (!in_out) abort();
                } else if (d > max_reach + pad) {
                    if (in_out) abort();
                }
            }
        }
    }

    if (lnv_path_simplify(&fa.iface, &da, (float)(data[6] % 8u), &out) != LNV_OK) abort();
    if (!has_curves_a) {
        LnvPathData od;
        uint32_t si;
        if (lnv_path_simplify(&fa.iface, &da, 0.0f, &out) != LNV_OK) abort();
        od = lnv_path_owned_data(&out);
        no = fz_collect_segs_(&od, so, 512u, true);
        for (si = 0u; si < na; ++si) {   /* only points on the outline may go */
            if (hypot(sa[si].x1 - sa[si].x0, sa[si].y1 - sa[si].y0) <= 1e-3) continue;
            if (fz_min_dist_(so, no, sa[si].x0, sa[si].y0) > 1e-2) abort();
        }
    }
    if (lnv_path_measure_create(&fa.iface, &da, 0.25f, &m) != LNV_OK || m == NULL) abort();
    {
        LnvPathSample samp;
        float len = lnv_path_measure_length(m);
        if (lnv_path_measure_sample(m, len * 0.5f, &samp) != LNV_OK) abort();
        if (lnv_path_measure_segment(m, 0.0f, len * 0.75f, false, &out) != LNV_OK) abort();
        lnv_path_measure_destroy(m);
    }
    lnv_path_owned_free(&out);
    if (fa.live_bytes != 0u) abort();
    return 0;
}
