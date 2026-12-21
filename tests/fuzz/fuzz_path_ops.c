/*
 * Fuzz target: Core 2D vector path operations (T6-FX-02, RFC-0029 §2.3).
 * Checks output validity, fill_rule invariant, boolean point-oracle consistency on probe points
 * well away from edges, zero leaks via a counting allocator, and crash/UB freedom.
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
    if (p != NULL) a->live_bytes = (uint64_t)((int64_t)a->live_bytes - (int64_t)os + (int64_t)ns);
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

static uint32_t fz_collect_segs_(const LnvPathData *p, FzSeg_ *out, uint32_t cap)
{
    uint32_t vi, pi = 0u, n = 0u;
    double cx = 0.0, cy = 0.0, sx = 0.0, sy = 0.0;
    bool open = false;
    for (vi = 0u; vi < p->verb_count; ++vi) {
        LnvPathVerb v = p->verbs[vi];
        if (v == LNV_PATH_MOVE_TO) {
            if (open && hypot(sx - cx, sy - cy) > 0.0 && n < cap) {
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
        } else if (v == LNV_PATH_CLOSE) {
            if (open && hypot(sx - cx, sy - cy) > 0.0 && n < cap) {
                out[n].x0 = cx; out[n].y0 = cy; out[n].x1 = sx; out[n].y1 = sy; n++;
            }
            cx = sx; cy = sy; open = false;
        }
    }
    if (open && hypot(sx - cx, sy - cy) > 0.0 && n < cap) {
        out[n].x0 = cx; out[n].y0 = cy; out[n].x1 = sx; out[n].y1 = sy; n++;
    }
    return n;
}

static bool fz_inside_(const FzSeg_ *segs, uint32_t n, LnvFillRule rule, double px, double py)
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
    return (rule == LNV_FILL_EVEN_ODD) ? ((w & 1) != 0) : (w != 0);
}

static uint32_t fz_build_poly_(const uint8_t *data, size_t size, size_t *off,
                               LnvPathVerb *verbs, LnvVec2 *pts, uint32_t max_v)
{
    uint32_t n, i;
    if (*off >= size) return 0u;
    n = 3u + (uint32_t)(data[(*off)++] % 6u);
    if (n + 1u > max_v) n = max_v - 1u;
    for (i = 0u; i < n; ++i) {
        float x = 0.0f, y = 0.0f;
        if (*off + 2u <= size) {
            x = (float)((int)data[(*off)++] - 128);
            y = (float)((int)data[(*off)++] - 128);
        }
        verbs[i] = (LnvPathVerb)((i == 0u) ? LNV_PATH_MOVE_TO : LNV_PATH_LINE_TO);
        pts[i].x = x;
        pts[i].y = y;
    }
    verbs[n] = LNV_PATH_CLOSE;
    return n + 1u;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    FzAlloc_ fa;
    LnvPathVerb va[16], vb[16];
    LnvVec2 pa[16], pb[16];
    size_t off = 0u;
    uint32_t nva, nvb, op, ar, br, k;
    LnvPathData da, db, od;
    LnvPathOwned out = lnv_path_owned_default();
    LnvPathMeasure *m = NULL;
    LnvPathStrokeDesc sd = lnv_path_stroke_desc_default();

    if (size < 8u) return 0;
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
    nva = fz_build_poly_(data, size, &off, va, pa, 16u);
    nvb = fz_build_poly_(data, size, &off, vb, pb, 16u);
    da.verbs = va; da.verb_count = nva; da.points = pa; da.point_count = nva > 0u ? nva - 1u : 0u;
    db.verbs = vb; db.verb_count = nvb; db.points = pb; db.point_count = nvb > 0u ? nvb - 1u : 0u;

    if (lnv_path_boolean(&fa.iface, &da, ar, &db, br, op, 0.25f, &out) == LNV_OK) {
        FzSeg_ sa[32], sb[32], so[512];
        uint32_t na = fz_collect_segs_(&da, sa, 32u);
        uint32_t nb = fz_collect_segs_(&db, sb, 32u);
        uint32_t no;
        od = lnv_path_owned_data(&out);
        if (lnv_path_validate(&od) != LNV_OK) abort();
        if (out.fill_rule != LNV_FILL_NONZERO) abort();
        no = fz_collect_segs_(&od, so, 512u);
        if (no < 512u) {
            for (k = 0u; k < 16u; ++k) {
                double px = -120.0 + 16.0 * (double)(k & 3u) * 4.0 + 3.17;
                double py = -120.0 + 16.0 * (double)(k >> 2) * 4.0 + 2.41;
                bool ok = true, ia, ib, exp_in, got;
                uint32_t si;
                for (si = 0u; si < na; ++si) if (fz_dist_seg_(px, py, sa[si]) < 2.0) { ok = false; break; }
                for (si = 0u; ok && si < nb; ++si) if (fz_dist_seg_(px, py, sb[si]) < 2.0) { ok = false; break; }
                for (si = 0u; ok && si < no; ++si) if (fz_dist_seg_(px, py, so[si]) < 2.0) { ok = false; break; }
                if (!ok) continue;
                ia = fz_inside_(sa, na, ar, px, py);
                ib = fz_inside_(sb, nb, br, px, py);
                exp_in = (op == 0u) ? (ia || ib) : (op == 1u) ? (ia && !ib) : (op == 2u) ? (ia && ib) : (ia != ib);
                got = fz_inside_(so, no, LNV_FILL_NONZERO, px, py);
                if (got != exp_in) abort();
            }
        }
    }

    (void)lnv_path_offset(&fa.iface, &da, ar, (float)((int)(data[0] % 21u) - 10),
                          (LnvStrokeJoin)(data[1] % 3u), 4.0f, 0.25f, &out);
    sd.width = 1.0f + (float)(data[2] % 12u);
    sd.align = (LnvStrokeAlign)(data[3] % 3u);
    sd.cap = (LnvStrokeCap)(data[4] % 3u);
    sd.join = (LnvStrokeJoin)(data[5] % 3u);
    (void)lnv_path_stroke_to_outline(&fa.iface, &da, &sd, &out);
    (void)lnv_path_simplify(&fa.iface, &da, (float)(data[6] % 8u), &out);
    if (lnv_path_measure_create(&fa.iface, &da, 0.25f, &m) == LNV_OK && m != NULL) {
        LnvPathSample samp;
        float len = lnv_path_measure_length(m);
        (void)lnv_path_measure_sample(m, len * 0.5f, &samp);
        (void)lnv_path_measure_segment(m, 0.0f, len * 0.75f, false, &out);
        lnv_path_measure_destroy(m);
    }
    lnv_path_owned_free(&out);
    if (fa.live_bytes != 0u) abort();
    return 0;
}
