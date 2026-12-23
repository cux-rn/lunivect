/*
 * Unit tests: Core 2D vector path operations (T6-FX-02, RFC-0029 §2.3).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lunivect/core.h"

#include <float.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PO_TEST_PI 3.14159265358979323846

typedef struct PoCntAlloc_ {
    LnvAllocator iface;
    const LnvAllocator *inner;
    LnvAtomicU64 alloc_count;
    LnvAtomicU64 realloc_count;
    LnvAtomicU64 free_count;
    LnvAtomicU64 live_bytes;
} PoCntAlloc_;

static uint64_t po_cnt_load_(const LnvAtomicU64 *a)
{
    return lnv_atomic_load_u64(a, LNV_ORDER_RELAXED);
}

static void *po_cnt_alloc_(void *user, size_t size, size_t align)
{
    PoCntAlloc_ *c = (PoCntAlloc_ *)user;
    void *p = lnv_alloc(c->inner, size, align);
    if (p != NULL) {
        (void)lnv_atomic_fetch_add_u64(&c->alloc_count, 1u, LNV_ORDER_RELAXED);
        (void)lnv_atomic_fetch_add_u64(&c->live_bytes, (uint64_t)size, LNV_ORDER_RELAXED);
    }
    return p;
}

static void *po_cnt_realloc_(void *user, void *ptr, size_t old_size, size_t new_size, size_t align)
{
    PoCntAlloc_ *c = (PoCntAlloc_ *)user;
    void *p = lnv_realloc(c->inner, ptr, old_size, new_size, align);
    if (p != NULL) {
        (void)lnv_atomic_fetch_add_u64(&c->realloc_count, 1u, LNV_ORDER_RELAXED);
        (void)lnv_atomic_fetch_add_u64(&c->live_bytes, (uint64_t)new_size, LNV_ORDER_RELAXED);
        (void)lnv_atomic_fetch_sub_u64(&c->live_bytes, (uint64_t)old_size, LNV_ORDER_RELAXED);
    }
    return p;
}

static void po_cnt_free_(void *user, void *ptr, size_t size, size_t align)
{
    PoCntAlloc_ *c = (PoCntAlloc_ *)user;
    if (ptr != NULL) {
        (void)lnv_atomic_fetch_add_u64(&c->free_count, 1u, LNV_ORDER_RELAXED);
        (void)lnv_atomic_fetch_sub_u64(&c->live_bytes, (uint64_t)size, LNV_ORDER_RELAXED);
        lnv_free(c->inner, ptr, size, align);
    }
}

static void po_cnt_init_(PoCntAlloc_ *c)
{
    memset(c, 0, sizeof(*c));
    c->inner = lnv_default_allocator();
    c->iface.size = (uint32_t)sizeof(LnvAllocator);
    c->iface.user = c;
    c->iface.alloc = po_cnt_alloc_;
    c->iface.realloc = po_cnt_realloc_;
    c->iface.free = po_cnt_free_;
}

/* Brute-force polygonized reference helpers for independent oracle verification. */
typedef struct PoSeg_ {
    double x0, y0, x1, y1;
} PoSeg_;

static double po_ref_dist_seg_(double px, double py, PoSeg_ s)
{
    double dx = s.x1 - s.x0, dy = s.y1 - s.y0;
    double len2 = dx * dx + dy * dy;
    double t, qx, qy;
    if (len2 <= 1e-24) return hypot(px - s.x0, py - s.y0);
    t = ((px - s.x0) * dx + (py - s.y0) * dy) / len2;
    if (t < 0.0) t = 0.0;
    if (t > 1.0) t = 1.0;
    qx = s.x0 + t * dx;
    qy = s.y0 + t * dy;
    return hypot(px - qx, py - qy);
}

static uint32_t po_ref_flatten_segs_(const LnvPathData *p, PoSeg_ *out, uint32_t cap)
{
    uint32_t vi, pi = 0u, n = 0u;
    double cx = 0.0, cy = 0.0, sx = 0.0, sy = 0.0;
    bool open = false;
    for (vi = 0u; vi < p->verb_count; ++vi) {
        switch (p->verbs[vi]) {
            case LNV_PATH_MOVE_TO:
                cx = sx = p->points[pi].x;
                cy = sy = p->points[pi].y;
                pi += 1u;
                open = true;
                break;
            case LNV_PATH_LINE_TO:
                if (n < cap) {
                    out[n].x0 = cx; out[n].y0 = cy;
                    out[n].x1 = p->points[pi].x; out[n].y1 = p->points[pi].y;
                    n++;
                }
                cx = p->points[pi].x;
                cy = p->points[pi].y;
                pi += 1u;
                break;
            case LNV_PATH_QUAD_TO: {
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
                break;
            }
            case LNV_PATH_CUBIC_TO: {
                double x1 = p->points[pi].x, y1 = p->points[pi].y;
                double x2 = p->points[pi + 1u].x, y2 = p->points[pi + 1u].y;
                double x3 = p->points[pi + 2u].x, y3 = p->points[pi + 2u].y;
                double px = cx, py = cy;
                int k;
                for (k = 1; k <= 24; ++k) {
                    double t = (double)k / 24.0, u = 1.0 - t;
                    double nx = u * u * u * cx + 3.0 * u * u * t * x1 + 3.0 * u * t * t * x2 + t * t * t * x3;
                    double ny = u * u * u * cy + 3.0 * u * u * t * y1 + 3.0 * u * t * t * y2 + t * t * t * y3;
                    if (n < cap) { out[n].x0 = px; out[n].y0 = py; out[n].y1 = ny; out[n].x1 = nx; n++; }
                    px = nx; py = ny;
                }
                cx = x3; cy = y3;
                pi += 3u;
                break;
            }
            case LNV_PATH_CLOSE:
                if (open && hypot(sx - cx, sy - cy) > 0.0 && n < cap) {
                    out[n].x0 = cx; out[n].y0 = cy; out[n].x1 = sx; out[n].y1 = sy; n++;
                }
                cx = sx; cy = sy;
                open = false;
                break;
            default:
                break;
        }
    }
    return n;
}

static bool po_ref_inside_(const PoSeg_ *segs, uint32_t n, LnvFillRule rule, double px, double py)
{
    int winding = 0;
    uint32_t i;
    for (i = 0u; i < n; ++i) {
        PoSeg_ s = segs[i];
        if (s.y0 <= py) {
            if (s.y1 > py) {
                double cr = (s.x1 - s.x0) * (py - s.y0) - (px - s.x0) * (s.y1 - s.y0);
                if (cr > 0.0) winding++;
            }
        } else {
            if (s.y1 <= py) {
                double cr = (s.x1 - s.x0) * (py - s.y0) - (px - s.x0) * (s.y1 - s.y0);
                if (cr < 0.0) winding--;
            }
        }
    }
    return (rule == LNV_FILL_EVEN_ODD) ? ((winding & 1) != 0) : (winding != 0);
}

static double po_ref_min_dist_(const PoSeg_ *segs, uint32_t n, double px, double py)
{
    double best = 1e30;
    uint32_t i;
    for (i = 0u; i < n; ++i) {
        double d = po_ref_dist_seg_(px, py, segs[i]);
        if (d < best) best = d;
    }
    return best;
}

static void po_check_bool_oracle_(const LnvPathData *a, LnvFillRule ar,
                                  const LnvPathData *b, LnvFillRule br,
                                  LnvPathBoolOp op,
                                  const LnvPathOwned *out,
                                  double xmin, double ymin, double xmax, double ymax)
{
    PoSeg_ sa[512], sb[512], so[2048];
    uint32_t na = po_ref_flatten_segs_(a, sa, 512u);
    uint32_t nb = po_ref_flatten_segs_(b, sb, 512u);
    LnvPathData od = lnv_path_owned_data(out);
    uint32_t no = po_ref_flatten_segs_(&od, so, 2048u);
    uint32_t vi;
    int gx, gy;

    LNV_CHECK_OK(lnv_path_validate(&od));
    LNV_CHECK_EQ_U64((uint64_t)out->fill_rule, (uint64_t)LNV_FILL_NONZERO);
    for (vi = 0u; vi < od.verb_count; ++vi) {
        LNV_CHECK(od.verbs[vi] == LNV_PATH_MOVE_TO ||
                  od.verbs[vi] == LNV_PATH_LINE_TO ||
                  od.verbs[vi] == LNV_PATH_CLOSE);
    }
    for (gy = 0; gy <= 20; ++gy) {
        double py = ymin + (ymax - ymin) * ((double)gy + 0.37) / 21.0;
        for (gx = 0; gx <= 20; ++gx) {
            double px = xmin + (xmax - xmin) * ((double)gx + 0.61) / 21.0;
            bool in_a, in_b, exp_in, got_nz, got_eo;
            if (po_ref_min_dist_(sa, na, px, py) < 1.0) continue;
            if (po_ref_min_dist_(sb, nb, px, py) < 1.0) continue;
            if (po_ref_min_dist_(so, no, px, py) < 1.0) continue;
            in_a = po_ref_inside_(sa, na, ar, px, py);
            in_b = po_ref_inside_(sb, nb, br, px, py);
            switch (op) {
                case LNV_PATH_BOOL_UNION:     exp_in = in_a || in_b; break;
                case LNV_PATH_BOOL_DIFF:      exp_in = in_a && !in_b; break;
                case LNV_PATH_BOOL_INTERSECT: exp_in = in_a && in_b; break;
                default:                      exp_in = (in_a != in_b); break;
            }
            got_nz = po_ref_inside_(so, no, LNV_FILL_NONZERO, px, py);
            got_eo = po_ref_inside_(so, no, LNV_FILL_EVEN_ODD, px, py);
            LNV_CHECK(got_nz == exp_in);
            LNV_CHECK(got_eo == exp_in);
        }
    }
}

static double po_signed_area_contour_(const LnvPathOwned *out, uint32_t contour_idx)
{
    uint32_t vi, pi = 0u, cur_c = 0u;
    double sx = 0.0, sy = 0.0, cx = 0.0, cy = 0.0, area2 = 0.0;
    bool in_target = false;
    for (vi = 0u; vi < out->verb_count; ++vi) {
        switch (out->verbs[vi]) {
            case LNV_PATH_MOVE_TO:
                in_target = (cur_c == contour_idx);
                cx = sx = out->points[pi].x;
                cy = sy = out->points[pi].y;
                pi += 1u;
                break;
            case LNV_PATH_LINE_TO:
                if (in_target) area2 += cx * out->points[pi].y - out->points[pi].x * cy;
                cx = out->points[pi].x;
                cy = out->points[pi].y;
                pi += 1u;
                break;
            case LNV_PATH_CLOSE:
                if (in_target) {
                    area2 += cx * sy - sx * cy;
                    return 0.5 * area2;
                }
                cur_c++;
                break;
            default:
                break;
        }
    }
    return 0.5 * area2;
}

static void test_path_ops_boolean_oracle(void)
{
    PoCntAlloc_ ca;
    static const LnvPathVerb sq_v[] = {
        LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE
    };
    static const LnvVec2 a_p[] = {{0, 0}, {100, 0}, {100, 100}, {0, 100}};
    static const LnvVec2 b_p[] = {{50, 25}, {150, 25}, {150, 125}, {50, 125}};
    /* Collinear touching square sharing x = 100. */
    static const LnvVec2 touch_p[] = {{100, 0}, {180, 0}, {180, 100}, {100, 100}};
    /* Nested inner square (same CW winding -> hole under EVEN_ODD, solid under NONZERO). */
    static const LnvPathVerb nested_v[] = {
        LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE,
        LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE
    };
    static const LnvVec2 nested_p[] = {
        {0, 0}, {100, 0}, {100, 100}, {0, 100},
        {30, 30}, {70, 30}, {70, 70}, {30, 70}
    };
    static const LnvVec2 oob_p[] = {{0, 0}, {1048577.0f, 0}, {1048577.0f, 10}, {0, 10}};
    LnvPathData da = {sq_v, 5u, a_p, 4u};
    LnvPathData db = {sq_v, 5u, b_p, 4u};
    LnvPathData dt = {sq_v, 5u, touch_p, 4u};
    LnvPathData dn = {nested_v, 10u, nested_p, 8u};
    LnvPathData doob = {sq_v, 5u, oob_p, 4u};
    LnvPathData empty = {NULL, 0u, NULL, 0u};
    LnvPathOwned out = lnv_path_owned_default();
    LnvPathBoolOp op;
    double a0, a1;

    po_cnt_init_(&ca);

    for (op = LNV_PATH_BOOL_UNION; op <= LNV_PATH_BOOL_XOR; ++op) {
        LNV_CHECK_OK(lnv_path_boolean(&ca.iface, &da, LNV_FILL_NONZERO, &db, LNV_FILL_NONZERO, op, 0.0f, &out));
        po_check_bool_oracle_(&da, LNV_FILL_NONZERO, &db, LNV_FILL_NONZERO, op, &out, -20, -20, 170, 150);
    }

    /* Collinear shared edge union merges cleanly into one CW rectangle. */
    LNV_CHECK_OK(lnv_path_boolean(&ca.iface, &da, LNV_FILL_NONZERO, &dt, LNV_FILL_NONZERO,
                                  LNV_PATH_BOOL_UNION, 0.25f, &out));
    po_check_bool_oracle_(&da, LNV_FILL_NONZERO, &dt, LNV_FILL_NONZERO, LNV_PATH_BOOL_UNION, &out, -20, -20, 200, 120);
    LNV_CHECK(po_signed_area_contour_(&out, 0u) > 17900.0);

    /* Nested same-direction squares: EVEN_ODD yields outer CW (+) and inner hole CCW (-). */
    LNV_CHECK_OK(lnv_path_boolean(&ca.iface, &dn, LNV_FILL_EVEN_ODD, &empty, LNV_FILL_NONZERO,
                                  LNV_PATH_BOOL_UNION, 0.25f, &out));
    po_check_bool_oracle_(&dn, LNV_FILL_EVEN_ODD, &empty, LNV_FILL_NONZERO, LNV_PATH_BOOL_UNION, &out, -10, -10, 110, 110);
    a0 = po_signed_area_contour_(&out, 0u);
    a1 = po_signed_area_contour_(&out, 1u);
    LNV_CHECK(a0 * a1 < 0.0);
    LNV_CHECK(fabs(fabs(a0) - 10000.0) < 5.0 || fabs(fabs(a1) - 10000.0) < 5.0);

    /* Four wedges sharing vertex (0,0): output contours must not cross/interleave at (0,0) (PR #397 Item 3). */
    {
        static const LnvPathVerb wv[] = {
            LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE,
            LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE,
            LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE,
            LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE
        };
        static const LnvVec2 wp[] = {
            {0.0f, 0.0f}, {10.0f, -3.0f}, {10.0f, 3.0f},
            {0.0f, 0.0f}, {3.0f, 10.0f}, {-3.0f, 10.0f},
            {0.0f, 0.0f}, {-10.0f, 3.0f}, {-10.0f, -3.0f},
            {0.0f, 0.0f}, {-3.0f, -10.0f}, {3.0f, -10.0f}
        };
        LnvPathData wd = {wv, 16u, wp, 12u};
        double ang_in[16], ang_out[16];
        uint32_t pairs = 0u, vi, pi = 0u, cn = 0u, i, j;
        LnvVec2 cpts[64];
        LNV_CHECK_OK(lnv_path_boolean(&ca.iface, &wd, LNV_FILL_NONZERO, &empty, LNV_FILL_NONZERO,
                                      LNV_PATH_BOOL_UNION, 0.25f, &out));
        for (vi = 0u; vi < out.verb_count; ++vi) {
            if (out.verbs[vi] == LNV_PATH_MOVE_TO) {
                cn = 0u;
                cpts[cn++] = out.points[pi++];
            } else if (out.verbs[vi] == LNV_PATH_LINE_TO) {
                if (cn < 64u) cpts[cn++] = out.points[pi++];
            } else if (out.verbs[vi] == LNV_PATH_CLOSE) {
                for (i = 0u; i < cn; ++i) {
                    if (fabsf(cpts[i].x) < 1e-3f && fabsf(cpts[i].y) < 1e-3f && pairs < 16u) {
                        LnvVec2 pr = cpts[(i + cn - 1u) % cn];
                        LnvVec2 nx = cpts[(i + 1u) % cn];
                        ang_in[pairs] = atan2((double)pr.y, (double)pr.x);
                        ang_out[pairs] = atan2((double)nx.y, (double)nx.x);
                        pairs++;
                    }
                }
            }
        }
        LNV_CHECK_EQ_U64((uint64_t)pairs, 4u);
        for (i = 0u; i < pairs; ++i) {
            for (j = i + 1u; j < pairs; ++j) {
                double p0 = ang_in[i], p1 = ang_out[i], q0 = ang_in[j], q1 = ang_out[j];
                bool in0, in1;
                if (p0 > p1) { double t = p0; p0 = p1; p1 = t; }
                if (q0 > q1) { double t = q0; q0 = q1; q1 = t; }
                in0 = (q0 > p0 && q0 < p1);
                in1 = (q1 > p0 && q1 < p1);
                LNV_CHECK(in0 == in1);
            }
        }
    }

    /* Dense coincident and collinear-overlapping rectangles (PR #397 item 2). */
    {
        uint32_t max_v = 10000u, max_p = 8000u, vi, pi, i;
        LnvPathVerb *rv = (LnvPathVerb *)malloc((size_t)max_v * sizeof(LnvPathVerb));
        LnvVec2 *rp = (LnvVec2 *)malloc((size_t)max_p * sizeof(LnvVec2));
        LNV_REQUIRE(rv != NULL && rp != NULL);

        /* (a) 1,000 rects with 7 x offsets forming T-junctions -> 4 points. */
        vi = pi = 0u;
        for (i = 0u; i < 1000u; ++i) {
            float x0 = (float)(i % 7u) * 10.0f;
            rv[vi++] = LNV_PATH_MOVE_TO;  rp[pi].x = x0;         rp[pi].y = 0.0f;   pi++;
            rv[vi++] = LNV_PATH_LINE_TO;  rp[pi].x = x0 + 40.0f; rp[pi].y = 0.0f;   pi++;
            rv[vi++] = LNV_PATH_LINE_TO;  rp[pi].x = x0 + 40.0f; rp[pi].y = 100.0f; pi++;
            rv[vi++] = LNV_PATH_LINE_TO;  rp[pi].x = x0;         rp[pi].y = 100.0f; pi++;
            rv[vi++] = LNV_PATH_CLOSE;
        }
        {
            LnvPathData rd = {rv, vi, rp, pi};
            LNV_CHECK_OK(lnv_path_boolean(&ca.iface, &rd, LNV_FILL_NONZERO, &empty, LNV_FILL_NONZERO,
                                          LNV_PATH_BOOL_UNION, 0.25f, &out));
            LNV_CHECK_EQ_U64((uint64_t)out.point_count, 4u);
        }

        /* (b) R1=[0,1000]x[0,10] and R2=[500,1500]x[-10,0] x 1,000 copies (10,000 verbs) -> 8 points. */
        vi = pi = 0u;
        for (i = 0u; i < 1000u; ++i) {
            rv[vi++] = LNV_PATH_MOVE_TO;  rp[pi].x = 0.0f;    rp[pi].y = 0.0f;  pi++;
            rv[vi++] = LNV_PATH_LINE_TO;  rp[pi].x = 1000.0f; rp[pi].y = 0.0f;  pi++;
            rv[vi++] = LNV_PATH_LINE_TO;  rp[pi].x = 1000.0f; rp[pi].y = 10.0f; pi++;
            rv[vi++] = LNV_PATH_LINE_TO;  rp[pi].x = 0.0f;    rp[pi].y = 10.0f; pi++;
            rv[vi++] = LNV_PATH_CLOSE;
            rv[vi++] = LNV_PATH_MOVE_TO;  rp[pi].x = 500.0f;  rp[pi].y = -10.0f; pi++;
            rv[vi++] = LNV_PATH_LINE_TO;  rp[pi].x = 1500.0f; rp[pi].y = -10.0f; pi++;
            rv[vi++] = LNV_PATH_LINE_TO;  rp[pi].x = 1500.0f; rp[pi].y = 0.0f;   pi++;
            rv[vi++] = LNV_PATH_LINE_TO;  rp[pi].x = 500.0f;  rp[pi].y = 0.0f;   pi++;
            rv[vi++] = LNV_PATH_CLOSE;
        }
        {
            LnvPathData rd = {rv, vi, rp, pi};
            LNV_CHECK_OK(lnv_path_boolean(&ca.iface, &rd, LNV_FILL_NONZERO, &empty, LNV_FILL_NONZERO,
                                          LNV_PATH_BOOL_UNION, 0.25f, &out));
            LNV_CHECK_EQ_U64((uint64_t)out.point_count, 8u);
        }

        /* (c) 1,000 nested squares sharing corner (0,0) -> 4 points. */
        vi = pi = 0u;
        for (i = 0u; i < 1000u; ++i) {
            float s = 10.0f + (float)i;
            rv[vi++] = LNV_PATH_MOVE_TO;  rp[pi].x = 0.0f; rp[pi].y = 0.0f; pi++;
            rv[vi++] = LNV_PATH_LINE_TO;  rp[pi].x = s;    rp[pi].y = 0.0f; pi++;
            rv[vi++] = LNV_PATH_LINE_TO;  rp[pi].x = s;    rp[pi].y = s;    pi++;
            rv[vi++] = LNV_PATH_LINE_TO;  rp[pi].x = 0.0f; rp[pi].y = s;    pi++;
            rv[vi++] = LNV_PATH_CLOSE;
        }
        {
            LnvPathData rd = {rv, vi, rp, pi};
            LNV_CHECK_OK(lnv_path_boolean(&ca.iface, &rd, LNV_FILL_NONZERO, &empty, LNV_FILL_NONZERO,
                                          LNV_PATH_BOOL_UNION, 0.25f, &out));
            LNV_CHECK_EQ_U64((uint64_t)out.point_count, 4u);
        }

        free(rv);
        free(rp);
    }

    /* Coord beyond 2^20 returns LNV_ERR_LIMIT_EXCEEDED and resets out_path to empty. */
    LNV_CHECK_EQ_INT(lnv_path_boolean(&ca.iface, &doob, LNV_FILL_NONZERO, &empty, LNV_FILL_NONZERO,
                                      LNV_PATH_BOOL_UNION, 0.25f, &out),
                     LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK(out.verb_count == 0u && out.verbs == NULL && out.alloc == NULL);

    /* Invalid tolerance and op rejected. */
    LNV_CHECK_EQ_INT(lnv_path_boolean(&ca.iface, &da, LNV_FILL_NONZERO, &db, LNV_FILL_NONZERO,
                                      LNV_PATH_BOOL_UNION, -0.1f, &out),
                     LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_path_boolean(&ca.iface, &da, LNV_FILL_NONZERO, &db, LNV_FILL_NONZERO,
                                      99u, 0.25f, &out),
                     LNV_ERR_INVALID_ARGUMENT);

    lnv_path_owned_free(&out);
    LNV_CHECK_EQ_U64(po_cnt_load_(&ca.live_bytes), 0u);
}

static void test_path_ops_offset_and_collapse(void)
{
    PoCntAlloc_ ca;
    static const LnvPathVerb sq_v[] = {
        LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE
    };
    static const LnvVec2 sq_p[] = {{0, 0}, {100, 0}, {100, 100}, {0, 100}};
    LnvPathData sq = {sq_v, 5u, sq_p, 4u};
    PoSeg_ in_segs[16];
    uint32_t in_n = po_ref_flatten_segs_(&sq, in_segs, 16u);
    LnvPathOwned out = lnv_path_owned_default();
    LnvStrokeJoin joins[3] = {LNV_STROKE_JOIN_ROUND, LNV_STROKE_JOIN_MITER, LNV_STROKE_JOIN_BEVEL};
    int ji;
    uint32_t i;

    po_cnt_init_(&ca);

    for (ji = 0; ji < 3; ++ji) {
        double max_allowed = (joins[ji] == LNV_STROKE_JOIN_MITER) ? (10.0 * sqrt(2.0) + 0.5) : (10.0 + 0.5);
        double min_allowed = (joins[ji] == LNV_STROKE_JOIN_BEVEL) ? (10.0 / sqrt(2.0) - 0.5) : (10.0 - 0.5);
        LNV_CHECK_OK(lnv_path_offset(&ca.iface, &sq, LNV_FILL_NONZERO, 10.0f, joins[ji], 4.0f, 0.25f, &out));
        LNV_CHECK(out.point_count >= 4u);
        for (i = 0u; i < out.point_count; ++i) {
            double d = po_ref_min_dist_(in_segs, in_n, out.points[i].x, out.points[i].y);
            LNV_CHECK(d >= min_allowed && d <= max_allowed);
        }
    }

    /* Shrink by 10 -> 80x80 inner square (area = 6400) within +/-tolerance. */
    LNV_CHECK_OK(lnv_path_offset(&ca.iface, &sq, LNV_FILL_NONZERO, -10.0f, LNV_STROKE_JOIN_MITER, 4.0f, 0.25f, &out));
    LNV_CHECK(fabs(po_signed_area_contour_(&out, 0u) - 6400.0) < 10.0);
    for (i = 0u; i < out.point_count; ++i) {
        double d = po_ref_min_dist_(in_segs, in_n, out.points[i].x, out.points[i].y);
        LNV_CHECK(fabs(d - 10.0) <= 0.25 + 1e-3);
    }

    /* Excessive inward offset collapses cleanly to empty. */
    LNV_CHECK_OK(lnv_path_offset(&ca.iface, &sq, LNV_FILL_NONZERO, -60.0f, LNV_STROKE_JOIN_ROUND, 4.0f, 0.25f, &out));
    LNV_CHECK_EQ_U64((uint64_t)out.verb_count, 0u);

    /* 180-degree hairpin slit has zero area: offset returns empty (Report 54 #2);
     * check the semicircular ROUND caps on stroke_to_outline instead. */
    {
        static const LnvPathVerb slit_v[] = {
            LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE
        };
        static const LnvVec2 slit_p[] = {{-48.0f, -48.0f}, {-48.0f, -36.0f}, {-48.0f, -48.0f}};
        LnvPathData slit_d = {slit_v, 4u, slit_p, 3u};
        LnvPathStrokeDesc s_desc = lnv_path_stroke_desc_default();
        PoSeg_ out_segs[256];
        uint32_t out_n;
        LnvPathData od;
        LNV_CHECK_OK(lnv_path_offset(&ca.iface, &slit_d, LNV_FILL_NONZERO, 8.0f,
                                     LNV_STROKE_JOIN_ROUND, 4.0f, 0.25f, &out));
        LNV_CHECK_EQ_U64((uint64_t)out.verb_count, 0u);
        s_desc.width = 16.0f;
        s_desc.cap = LNV_STROKE_CAP_ROUND;
        s_desc.join = LNV_STROKE_JOIN_ROUND;
        LNV_CHECK_OK(lnv_path_stroke_to_outline(&ca.iface, &slit_d, &s_desc, &out));
        od = lnv_path_owned_data(&out);
        out_n = po_ref_flatten_segs_(&od, out_segs, 256u);
        LNV_CHECK(po_ref_inside_(out_segs, out_n, LNV_FILL_NONZERO, -48.0, -30.0));
        LNV_CHECK(po_ref_inside_(out_segs, out_n, LNV_FILL_NONZERO, -48.0, -54.0));
    }

    /* Report 54 #2: offset must normalize the region boundary first (overlapping/self-intersecting/cancelled contours). */
    {
        static const LnvPathVerb two_v[] = {
            LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE,
            LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE
        };
        static const LnvVec2 ov_p[] = {
            {0, 0}, {100, 0}, {100, 100}, {0, 100},
            {50, 0}, {150, 0}, {150, 100}, {50, 100}
        };
        static const LnvVec2 same_p[] = {
            {0, 0}, {100, 0}, {100, 100}, {0, 100},
            {0, 0}, {100, 0}, {100, 100}, {0, 100}
        };
        static const LnvVec2 c_p[] = {
            {0, 0}, {100, 0}, {100, 100}, {0, 100},
            {50, 25}, {50, 75}, {100, 75}, {100, 25}
        };
        static const LnvPathVerb star_v[] = {
            LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE
        };
        LnvVec2 star_p[5];
        LnvPathData ov_d = {two_v, 10u, ov_p, 8u};
        LnvPathData same_d = {two_v, 10u, same_p, 8u};
        LnvPathData c_d = {two_v, 10u, c_p, 8u};
        LnvPathData star_d = {star_v, 6u, star_p, 5u};
        PoSeg_ segs[512];
        uint32_t ns, ci, k;
        double tot_area;
        LnvPathData od;

        for (k = 0u; k < 5u; ++k) {
            double ang = -1.5707963267948966 + (double)k * 4.0 * 3.14159265358979323846 / 5.0;
            star_p[k] = lnv_vec2((float)(100.0 * cos(ang)), (float)(100.0 * sin(ang)));
        }

        /* 1. Overlapping rects NONZERO -10 -> single rect [10,140]x[10,90], area 10400. */
        LNV_CHECK_OK(lnv_path_offset(&ca.iface, &ov_d, LNV_FILL_NONZERO, -10.0f,
                                     LNV_STROKE_JOIN_MITER, 4.0f, 0.25f, &out));
        od = lnv_path_owned_data(&out);
        ns = po_ref_flatten_segs_(&od, segs, 512u);
        LNV_CHECK(fabs(po_signed_area_contour_(&out, 0u) - 10400.0) < 20.0);
        LNV_CHECK(po_ref_inside_(segs, ns, LNV_FILL_NONZERO, 50.0, 50.0));
        LNV_CHECK(po_ref_inside_(segs, ns, LNV_FILL_NONZERO, 100.0, 50.0));

        /* 2. Pentagram NONZERO -8 -> 1 contour, area ~6166. */
        LNV_CHECK_OK(lnv_path_offset(&ca.iface, &star_d, LNV_FILL_NONZERO, -8.0f,
                                     LNV_STROKE_JOIN_MITER, 4.0f, 0.25f, &out));
        {
            uint32_t contours = 0u;
            tot_area = 0.0;
            for (ci = 0u; ci < out.verb_count; ++ci) {
                if (out.verbs[ci] == LNV_PATH_MOVE_TO) {
                    tot_area += po_signed_area_contour_(&out, contours);
                    contours++;
                }
            }
            LNV_CHECK_EQ_U64((uint64_t)contours, 1u);
            LNV_CHECK(fabs(tot_area - 6166.0) < 60.0);
        }

        /* 3. C-shape NONZERO +5 -> shared notch edge stays open. */
        LNV_CHECK_OK(lnv_path_offset(&ca.iface, &c_d, LNV_FILL_NONZERO, 5.0f,
                                     LNV_STROKE_JOIN_MITER, 4.0f, 0.25f, &out));
        od = lnv_path_owned_data(&out);
        ns = po_ref_flatten_segs_(&od, segs, 512u);
        LNV_CHECK(!po_ref_inside_(segs, ns, LNV_FILL_NONZERO, 97.0, 50.0));
        LNV_CHECK(!po_ref_inside_(segs, ns, LNV_FILL_NONZERO, 102.0, 50.0));

        /* 4. Overlapping rects EVEN_ODD +10 -> area ~16800. */
        LNV_CHECK_OK(lnv_path_offset(&ca.iface, &ov_d, LNV_FILL_EVEN_ODD, 10.0f,
                                     LNV_STROKE_JOIN_MITER, 4.0f, 0.25f, &out));
        {
            uint32_t contours = 0u;
            tot_area = 0.0;
            for (ci = 0u; ci < out.verb_count; ++ci) {
                if (out.verbs[ci] == LNV_PATH_MOVE_TO) {
                    tot_area += po_signed_area_contour_(&out, contours);
                    contours++;
                }
            }
            LNV_CHECK(fabs(tot_area - 16800.0) < 80.0);
        }

        /* 5. Identical rects EVEN_ODD +10 -> empty. */
        LNV_CHECK_OK(lnv_path_offset(&ca.iface, &same_d, LNV_FILL_EVEN_ODD, 10.0f,
                                     LNV_STROKE_JOIN_MITER, 4.0f, 0.25f, &out));
        LNV_CHECK_EQ_U64((uint64_t)out.verb_count, 0u);
    }

    lnv_path_owned_free(&out);
    LNV_CHECK_EQ_U64(po_cnt_load_(&ca.live_bytes), 0u);
}

static void test_path_ops_stroke_to_outline(void)
{
    PoCntAlloc_ ca;
    static const LnvPathVerb sq_v[] = {
        LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE
    };
    static const LnvVec2 sq_p[] = {{0, 0}, {100, 0}, {100, 100}, {0, 100}};
    static const LnvPathVerb ln_v[] = {LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO};
    static const LnvVec2 ln_p[] = {{0, 0}, {100, 0}};
    static const float odd_dash[3] = {20.0f, 10.0f, 5.0f};
    float too_many_dashes[LNV_PATH_OPS_MAX_DASHES + 1u];
    LnvPathData sq = {sq_v, 5u, sq_p, 4u};
    LnvPathData ln = {ln_v, 2u, ln_p, 2u};
    LnvPathStrokeDesc sd = lnv_path_stroke_desc_default();
    LnvPathOwned out = lnv_path_owned_default();
    PoSeg_ segs[512];
    uint32_t ns;
    LnvPathData od;

    po_cnt_init_(&ca);
    memset(too_many_dashes, 0, sizeof(too_many_dashes));
    too_many_dashes[0] = 5.0f;

    /* CENTER: width 20 on 100x100 square -> outside [-10..110], hole [10..90]. */
    sd.width = 20.0f;
    sd.align = LNV_STROKE_CENTER;
    LNV_CHECK_OK(lnv_path_stroke_to_outline(&ca.iface, &sq, &sd, &out));
    od = lnv_path_owned_data(&out);
    ns = po_ref_flatten_segs_(&od, segs, 512u);
    LNV_CHECK(po_ref_inside_(segs, ns, LNV_FILL_NONZERO, -5.0, 50.0));
    LNV_CHECK(po_ref_inside_(segs, ns, LNV_FILL_NONZERO, 5.0, 50.0));
    LNV_CHECK(!po_ref_inside_(segs, ns, LNV_FILL_NONZERO, 50.0, 50.0));

    /* INSIDE: width 20 -> [0..100] minus [20..80]. */
    sd.align = LNV_STROKE_INSIDE;
    LNV_CHECK_OK(lnv_path_stroke_to_outline(&ca.iface, &sq, &sd, &out));
    od = lnv_path_owned_data(&out);
    ns = po_ref_flatten_segs_(&od, segs, 512u);
    LNV_CHECK(!po_ref_inside_(segs, ns, LNV_FILL_NONZERO, -5.0, 50.0));
    LNV_CHECK(po_ref_inside_(segs, ns, LNV_FILL_NONZERO, 10.0, 50.0));
    LNV_CHECK(!po_ref_inside_(segs, ns, LNV_FILL_NONZERO, 30.0, 50.0));

    /* OUTSIDE: width 20 -> [-20..120] minus [0..100]. */
    sd.align = LNV_STROKE_OUTSIDE;
    LNV_CHECK_OK(lnv_path_stroke_to_outline(&ca.iface, &sq, &sd, &out));
    od = lnv_path_owned_data(&out);
    ns = po_ref_flatten_segs_(&od, segs, 512u);
    LNV_CHECK(po_ref_inside_(segs, ns, LNV_FILL_NONZERO, -10.0, 50.0));
    LNV_CHECK(!po_ref_inside_(segs, ns, LNV_FILL_NONZERO, 10.0, 50.0));

    /* Caps on open segment: SQUARE extends past x=0 and x=100; ROUND covers semicircle; BUTT stops at 0/100. */
    sd.align = LNV_STROKE_CENTER;
    sd.cap = LNV_STROKE_CAP_BUTT;
    LNV_CHECK_OK(lnv_path_stroke_to_outline(&ca.iface, &ln, &sd, &out));
    od = lnv_path_owned_data(&out);
    ns = po_ref_flatten_segs_(&od, segs, 512u);
    LNV_CHECK(!po_ref_inside_(segs, ns, LNV_FILL_NONZERO, -3.0, 0.0));

    sd.cap = LNV_STROKE_CAP_SQUARE;
    LNV_CHECK_OK(lnv_path_stroke_to_outline(&ca.iface, &ln, &sd, &out));
    od = lnv_path_owned_data(&out);
    ns = po_ref_flatten_segs_(&od, segs, 512u);
    LNV_CHECK(po_ref_inside_(segs, ns, LNV_FILL_NONZERO, -5.0, 5.0));

    sd.cap = LNV_STROKE_CAP_ROUND;
    LNV_CHECK_OK(lnv_path_stroke_to_outline(&ca.iface, &ln, &sd, &out));
    od = lnv_path_owned_data(&out);
    ns = po_ref_flatten_segs_(&od, segs, 512u);
    LNV_CHECK(po_ref_inside_(segs, ns, LNV_FILL_NONZERO, -5.0, 0.0));
    LNV_CHECK(!po_ref_inside_(segs, ns, LNV_FILL_NONZERO, -9.0, -9.0));

    /* Dashed stroke (odd dash_count doubles pattern). */
    sd.cap = LNV_STROKE_CAP_BUTT;
    sd.dashes = odd_dash;
    sd.dash_count = 3u;
    sd.dash_offset = 0.0f;
    LNV_CHECK_OK(lnv_path_stroke_to_outline(&ca.iface, &ln, &sd, &out));
    od = lnv_path_owned_data(&out);
    ns = po_ref_flatten_segs_(&od, segs, 512u);
    LNV_CHECK(po_ref_inside_(segs, ns, LNV_FILL_NONZERO, 10.0, 0.0));
    LNV_CHECK(!po_ref_inside_(segs, ns, LNV_FILL_NONZERO, 25.0, 0.0));
    LNV_CHECK(po_ref_inside_(segs, ns, LNV_FILL_NONZERO, 32.5, 0.0));

    /* Reject dash_count > LNV_PATH_OPS_MAX_DASHES. */
    sd.dashes = too_many_dashes;
    sd.dash_count = LNV_PATH_OPS_MAX_DASHES + 1u;
    LNV_CHECK_EQ_INT(lnv_path_stroke_to_outline(&ca.iface, &ln, &sd, &out), LNV_ERR_INVALID_ARGUMENT);

    /* Wide triangle stroke & offset and folded hook: unified CW piece winding leaves zero holes
     * anywhere strictly inside distance < w/2 - 0.5 from centerline (PR #397 Item 1). */
    {
        static const LnvPathVerb tri_v[] = {
            LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE
        };
        static const LnvVec2 tri_p[] = {{0.0f, 0.0f}, {10.0f, 0.0f}, {5.0f, 8.0f}};
        static const LnvPathVerb hook_v[] = {
            LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO
        };
        static const LnvVec2 hook_p[] = {{0.0f, 0.0f}, {60.0f, 0.0f}, {4.0f, 4.0f}, {55.0f, 10.0f}};
        LnvPathData td = {tri_v, 4u, tri_p, 3u};
        LnvPathData hd = {hook_v, 4u, hook_p, 4u};
        PoSeg_ in_segs[16];
        uint32_t in_n;
        int ix, iy;

        sd = lnv_path_stroke_desc_default();
        sd.width = 100.0f;
        sd.align = LNV_STROKE_CENTER;
        sd.cap = LNV_STROKE_CAP_ROUND;
        sd.join = LNV_STROKE_JOIN_ROUND;
        LNV_CHECK_OK(lnv_path_stroke_to_outline(&ca.iface, &td, &sd, &out));
        od = lnv_path_owned_data(&out);
        ns = po_ref_flatten_segs_(&od, segs, 512u);
        in_n = po_ref_flatten_segs_(&td, in_segs, 16u);
        for (iy = -50; iy <= 58; iy += 4) {
            for (ix = -50; ix <= 60; ix += 4) {
                double d = po_ref_min_dist_(in_segs, in_n, (double)ix, (double)iy);
                if (d < 49.5) {
                    LNV_CHECK(po_ref_inside_(segs, ns, LNV_FILL_NONZERO, (double)ix, (double)iy));
                }
            }
        }

        LNV_CHECK_OK(lnv_path_offset(&ca.iface, &td, LNV_FILL_NONZERO, 50.0f,
                                     LNV_STROKE_JOIN_ROUND, 4.0f, 0.25f, &out));
        od = lnv_path_owned_data(&out);
        ns = po_ref_flatten_segs_(&od, segs, 512u);
        for (iy = -50; iy <= 58; iy += 4) {
            for (ix = -50; ix <= 60; ix += 4) {
                double d = po_ref_min_dist_(in_segs, in_n, (double)ix, (double)iy);
                if (d < 49.5 || po_ref_inside_(in_segs, in_n, LNV_FILL_NONZERO, (double)ix, (double)iy)) {
                    LNV_CHECK(po_ref_inside_(segs, ns, LNV_FILL_NONZERO, (double)ix, (double)iy));
                }
            }
        }

        sd.width = 40.0f;
        LNV_CHECK_OK(lnv_path_stroke_to_outline(&ca.iface, &hd, &sd, &out));
        od = lnv_path_owned_data(&out);
        ns = po_ref_flatten_segs_(&od, segs, 512u);
        in_n = po_ref_flatten_segs_(&hd, in_segs, 16u);
        for (iy = -20; iy <= 30; iy += 2) {
            for (ix = -20; ix <= 80; ix += 2) {
                double d = po_ref_min_dist_(in_segs, in_n, (double)ix, (double)iy);
                if (d < 19.5) {
                    LNV_CHECK(po_ref_inside_(segs, ns, LNV_FILL_NONZERO, (double)ix, (double)iy));
                }
            }
        }
    }

    /* 5-point polyline (exact hex floats), width 0x1.dd0134p+2, BUTT cap, BEVEL join:
     * returns 0 verbs on 0a6d93a15 and 12 verbs with hot-pixel snap-rounding (PR #397 Item 2 / B2). */
    {
        static const LnvPathVerb p5_v[] = {
            LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO
        };
        static const LnvVec2 p5_p[] = {
            {-0x1.54dd16p+4f, 0x1.5d3c5ap+4f},
            {-0x1.525e38p+3f, 0x1.cecbfcp+3f},
            {-0x1.2f2672p+3f, 0x1.2926ep+4f},
            { 0x1.0851dcp+4f, 0x1.4768b6p+4f},
            {-0x1.ec5f34p+1f, 0x1.02970ep+4f}
        };
        LnvPathData p5d = {p5_v, 5u, p5_p, 5u};
        sd = lnv_path_stroke_desc_default();
        sd.width = 0x1.dd0134p+2f;
        sd.cap = LNV_STROKE_CAP_BUTT;
        sd.join = LNV_STROKE_JOIN_BEVEL;
        LNV_CHECK_OK(lnv_path_stroke_to_outline(&ca.iface, &p5d, &sd, &out));
        LNV_CHECK_EQ_U64((uint64_t)out.verb_count, 12u);
        od = lnv_path_owned_data(&out);
        LNV_CHECK_OK(lnv_path_validate(&od));
    }

    /* SVG-consistent dash and single-point semantics (PR #397 Item 7). */
    {
        static const LnvPathVerb pt_v[] = {LNV_PATH_MOVE_TO};
        static const LnvVec2 pt_p[] = {{0.0f, 0.0f}};
        static const float d_zero_on[2] = {0.0f, 20.0f};
        static const float d_all_zero[2] = {0.0f, 0.0f};
        static const float d_wrap[2] = {40.0f, 40.0f};
        static const float d_all_on[2] = {500.0f, 10.0f};
        LnvPathData pt_d = {pt_v, 1u, pt_p, 1u};

        /* 7a: Zero-length on-dash emits dot (ROUND) or square (SQUARE); nothing for BUTT. */
        sd = lnv_path_stroke_desc_default();
        sd.width = 10.0f;
        sd.dashes = d_zero_on;
        sd.dash_count = 2u;
        sd.cap = LNV_STROKE_CAP_ROUND;
        LNV_CHECK_OK(lnv_path_stroke_to_outline(&ca.iface, &ln, &sd, &out));
        od = lnv_path_owned_data(&out);
        ns = po_ref_flatten_segs_(&od, segs, 512u);
        LNV_CHECK(po_ref_inside_(segs, ns, LNV_FILL_NONZERO, 0.0, 0.0));
        LNV_CHECK(po_ref_inside_(segs, ns, LNV_FILL_NONZERO, 20.0, 0.0));
        LNV_CHECK(!po_ref_inside_(segs, ns, LNV_FILL_NONZERO, 10.0, 0.0));

        sd.cap = LNV_STROKE_CAP_SQUARE;
        LNV_CHECK_OK(lnv_path_stroke_to_outline(&ca.iface, &ln, &sd, &out));
        od = lnv_path_owned_data(&out);
        ns = po_ref_flatten_segs_(&od, segs, 512u);
        LNV_CHECK(po_ref_inside_(segs, ns, LNV_FILL_NONZERO, 4.0, 4.0));
        LNV_CHECK(po_ref_inside_(segs, ns, LNV_FILL_NONZERO, 24.0, 4.0));

        /* 7b: Single-point subpath with SQUARE cap draws a square. */
        sd.dashes = NULL;
        sd.dash_count = 0u;
        sd.cap = LNV_STROKE_CAP_SQUARE;
        LNV_CHECK_OK(lnv_path_stroke_to_outline(&ca.iface, &pt_d, &sd, &out));
        od = lnv_path_owned_data(&out);
        ns = po_ref_flatten_segs_(&od, segs, 512u);
        LNV_CHECK(po_ref_inside_(segs, ns, LNV_FILL_NONZERO, 4.0, 4.0));
        LNV_CHECK(!po_ref_inside_(segs, ns, LNV_FILL_NONZERO, 6.0, 0.0));

        /* 7c: All-zero dash array is treated as a solid line. */
        sd.cap = LNV_STROKE_CAP_BUTT;
        sd.dashes = d_all_zero;
        sd.dash_count = 2u;
        LNV_CHECK_OK(lnv_path_stroke_to_outline(&ca.iface, &ln, &sd, &out));
        od = lnv_path_owned_data(&out);
        ns = po_ref_flatten_segs_(&od, segs, 512u);
        LNV_CHECK(po_ref_inside_(segs, ns, LNV_FILL_NONZERO, 50.0, 0.0));

        /* 7d: Closed contour dash wrapping past start (and all-on dash) joins corner (0,0). */
        sd.cap = LNV_STROKE_CAP_BUTT;
        sd.join = LNV_STROKE_JOIN_MITER;
        sd.dashes = d_wrap;
        sd.dash_count = 2u;
        sd.dash_offset = 20.0f;
        LNV_CHECK_OK(lnv_path_stroke_to_outline(&ca.iface, &sq, &sd, &out));
        od = lnv_path_owned_data(&out);
        ns = po_ref_flatten_segs_(&od, segs, 512u);
        LNV_CHECK(po_ref_inside_(segs, ns, LNV_FILL_NONZERO, -3.0, -3.0));

        sd.dashes = d_all_on;
        sd.dash_offset = 0.0f;
        LNV_CHECK_OK(lnv_path_stroke_to_outline(&ca.iface, &sq, &sd, &out));
        od = lnv_path_owned_data(&out);
        ns = po_ref_flatten_segs_(&od, segs, 512u);
        LNV_CHECK(po_ref_inside_(segs, ns, LNV_FILL_NONZERO, -3.0, -3.0));
    }

    /* Sharp corner stroke joins: MITER extends past bevel; low miter_limit falls back to bevel. */
    {
        static const LnvPathVerb cv[] = {LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO};
        static const LnvVec2 cp[] = {{0.0f, 0.0f}, {50.0f, 0.0f}, {0.0f, 12.0f}};
        LnvPathData cd = {cv, 3u, cp, 3u};
        sd = lnv_path_stroke_desc_default();
        sd.width = 20.0f;
        sd.cap = LNV_STROKE_CAP_BUTT;
        sd.join = LNV_STROKE_JOIN_MITER;
        sd.miter_limit = 12.0f;
        LNV_CHECK_OK(lnv_path_stroke_to_outline(&ca.iface, &cd, &sd, &out));
        od = lnv_path_owned_data(&out);
        ns = po_ref_flatten_segs_(&od, segs, 512u);
        LNV_CHECK(po_ref_inside_(segs, ns, LNV_FILL_NONZERO, 75.0, 2.0));

        sd.miter_limit = 2.0f;
        LNV_CHECK_OK(lnv_path_stroke_to_outline(&ca.iface, &cd, &sd, &out));
        od = lnv_path_owned_data(&out);
        ns = po_ref_flatten_segs_(&od, segs, 512u);
        LNV_CHECK(!po_ref_inside_(segs, ns, LNV_FILL_NONZERO, 75.0, 2.0));
    }

    /* Report 54 #7: dashed ROUND stroke of coincident-point contours must match solid dot. */
    {
        static const LnvPathVerb dv1[] = {LNV_PATH_MOVE_TO};
        static const LnvPathVerb dv2[] = {LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO};
        static const LnvPathVerb dv3[] = {LNV_PATH_MOVE_TO, LNV_PATH_CLOSE};
        static const LnvPathVerb dv4[] = {LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE};
        static const LnvVec2 dp1[] = {{10.0f, 10.0f}};
        static const LnvVec2 dp2[] = {{10.0f, 10.0f}, {10.0f, 10.0f}};
        static const float dash_pat[2] = {5.0f, 5.0f};
        LnvPathData dlist[4];
        uint32_t di;
        dlist[0].verbs = dv1; dlist[0].verb_count = 1u; dlist[0].points = dp1; dlist[0].point_count = 1u;
        dlist[1].verbs = dv2; dlist[1].verb_count = 2u; dlist[1].points = dp2; dlist[1].point_count = 2u;
        dlist[2].verbs = dv3; dlist[2].verb_count = 2u; dlist[2].points = dp1; dlist[2].point_count = 1u;
        dlist[3].verbs = dv4; dlist[3].verb_count = 3u; dlist[3].points = dp2; dlist[3].point_count = 2u;
        for (di = 0u; di < 4u; ++di) {
            double a_solid, a_dash;
            LnvPathStrokeDesc sdd = lnv_path_stroke_desc_default();
            sdd.width = 10.0f;
            sdd.cap = LNV_STROKE_CAP_ROUND;
            LNV_CHECK_OK(lnv_path_stroke_to_outline(&ca.iface, &dlist[di], &sdd, &out));
            a_solid = po_signed_area_contour_(&out, 0u);
            sdd.dashes = dash_pat;
            sdd.dash_count = 2u;
            LNV_CHECK_OK(lnv_path_stroke_to_outline(&ca.iface, &dlist[di], &sdd, &out));
            a_dash = out.verb_count > 0u ? po_signed_area_contour_(&out, 0u) : 0.0;
            LNV_CHECK(a_solid > 50.0 && fabs(a_dash - a_solid) < 1.0);
        }
    }

    /* Report 54 #3: open contours are always stroked as CENTER regardless of align;
     * closed contours in the same path still honor INSIDE/OUTSIDE. */
    {
        static const LnvPathVerb ov2[] = {LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO};
        static const LnvVec2 op2[] = {{0, 0}, {100, 0}};
        static const LnvPathVerb ov3[] = {LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO};
        static const LnvVec2 op3[] = {{0, 0}, {100, 0}, {100, 100}};
        static const LnvPathVerb mix_v[] = {
            LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE,
            LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO
        };
        static const LnvVec2 mix_p[] = {
            {0, 0}, {100, 0}, {100, 100}, {0, 100},
            {150, 0}, {250, 0}
        };
        LnvPathData d_seg = {ov2, 2u, op2, 2u};
        LnvPathData d_l = {ov3, 3u, op3, 3u};
        LnvPathData d_mix = {mix_v, 7u, mix_p, 6u};
        uint32_t al;
        for (al = 0u; al < 3u; ++al) {
            LnvPathStrokeDesc sda = lnv_path_stroke_desc_default();
            double a_seg, a_l;
            uint32_t ci, ccnt;
            sda.width = 10.0f;
            sda.align = (LnvStrokeAlign)al;
            LNV_CHECK_OK(lnv_path_stroke_to_outline(&ca.iface, &d_seg, &sda, &out));
            a_seg = out.verb_count > 0u ? po_signed_area_contour_(&out, 0u) : 0.0;
            LNV_CHECK(fabs(a_seg - 1000.0) < 1.0);

            LNV_CHECK_OK(lnv_path_stroke_to_outline(&ca.iface, &d_l, &sda, &out));
            a_l = 0.0; ccnt = 0u;
            for (ci = 0u; ci < out.verb_count; ++ci) {
                if (out.verbs[ci] == LNV_PATH_MOVE_TO) a_l += po_signed_area_contour_(&out, ccnt++);
            }
            LNV_CHECK(fabs(a_l - 2000.0) < 20.0);
        }
        {
            LnvPathStrokeDesc sdm = lnv_path_stroke_desc_default();
            double a_mix = 0.0;
            uint32_t ci, ccnt = 0u;
            sdm.width = 10.0f;
            sdm.align = LNV_STROKE_INSIDE;
            LNV_CHECK_OK(lnv_path_stroke_to_outline(&ca.iface, &d_mix, &sdm, &out));
            for (ci = 0u; ci < out.verb_count; ++ci) {
                if (out.verbs[ci] == LNV_PATH_MOVE_TO) a_mix += po_signed_area_contour_(&out, ccnt++);
            }
            /* Closed 100x100 INSIDE w=10 -> 100^2 - 80^2 = 3600; open seg 100x10 CENTER -> 1000. */
            LNV_CHECK(fabs(a_mix - 4600.0) < 20.0);
        }
    }

    lnv_path_owned_free(&out);
    LNV_CHECK_EQ_U64(po_cnt_load_(&ca.live_bytes), 0u);
}

static void test_path_ops_simplify(void)
{
    PoCntAlloc_ ca;
    static const LnvPathVerb col_v[] = {
        LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE
    };
    static const LnvVec2 col_p[] = {{0, 0}, {50, 0}, {50, 0}, {100, 0}};
    static const LnvPathVerb tri_v[] = {
        LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO,
        LNV_PATH_LINE_TO, LNV_PATH_CLOSE
    };
    static const LnvVec2 tri_p[] = {{0, 0}, {50, 0}, {100, 0}, {100, 50}, {100, 100}};
    static const LnvPathVerb c_v[] = {LNV_PATH_MOVE_TO, LNV_PATH_CUBIC_TO};
    static const LnvVec2 c_p[] = {{0, 0}, {33, 60}, {66, -60}, {100, 0}};
    LnvPathData dt = {tri_v, 6u, tri_p, 5u};
    LnvPathData dcol = {col_v, 5u, col_p, 4u};
    LnvPathData dc = {c_v, 2u, c_p, 4u};
    LnvPathOwned out = lnv_path_owned_default();
    volatile float zero_v = 0.0f;
    float nan_v = zero_v / zero_v;
    PoSeg_ s_segs[64];
    uint32_t ns, k;
    LnvPathData od;

    po_cnt_init_(&ca);

    /* epsilon == 0 removes duplicates and collinear vertices while keeping CLOSE. */
    LNV_CHECK_OK(lnv_path_simplify(&ca.iface, &dt, 0.0f, &out));
    LNV_CHECK_EQ_U64((uint64_t)out.point_count, 3u);
    LNV_CHECK_EQ_U64((uint64_t)out.verbs[out.verb_count - 1u], (uint64_t)LNV_PATH_CLOSE);

    LNV_CHECK_OK(lnv_path_simplify(&ca.iface, &dcol, 0.0f, &out));
    LNV_CHECK_EQ_U64((uint64_t)out.point_count, 2u);

    /* Curve flattened at epsilon / 4 stays within epsilon of simplified polyline. */
    LNV_CHECK_OK(lnv_path_simplify(&ca.iface, &dc, 2.0f, &out));
    od = lnv_path_owned_data(&out);
    ns = po_ref_flatten_segs_(&od, s_segs, 64u);
    for (k = 0u; k <= 40u; ++k) {
        double t = (double)k / 40.0, u = 1.0 - t;
        double x = u * u * u * 0.0 + 3.0 * u * u * t * 33.0 + 3.0 * u * t * t * 66.0 + t * t * t * 100.0;
        double y = u * u * u * 0.0 + 3.0 * u * u * t * 60.0 + 3.0 * u * t * t * (-60.0) + t * t * t * 0.0;
        LNV_CHECK(po_ref_min_dist_(s_segs, ns, x, y) <= 2.6);
    }

    /* Report 54 #4: simplify(0) collinearity must be scale-invariant based on float ulp rounding. */
    {
        LnvPathVerb lv[11];
        LnvVec2 lp[11];
        LnvPathData ld;
        static const LnvPathVerb sq_v[] = {
            LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE
        };
        LnvVec2 sp[4] = {{0.0f, 0.0f}, {1e-5f, 0.0f}, {1e-5f, 1e-5f}, {0.0f, 1e-5f}};
        LnvPathData sd = {sq_v, 5u, sp, 4u};
        uint32_t i;
        for (i = 0u; i < 11u; ++i) {
            lv[i] = (LnvPathVerb)(i == 0u ? LNV_PATH_MOVE_TO : LNV_PATH_LINE_TO);
            lp[i] = lnv_vec2((float)(1000.0 * (double)i / 10.0), (float)(1000.0 * (double)i / 30.0));
        }
        ld.verbs = lv; ld.verb_count = 11u; ld.points = lp; ld.point_count = 11u;
        LNV_CHECK_OK(lnv_path_simplify(&ca.iface, &ld, 0.0f, &out));
        LNV_CHECK_EQ_U64((uint64_t)out.point_count, 2u);
        LNV_CHECK_OK(lnv_path_simplify(&ca.iface, &sd, 0.0f, &out));
        LNV_CHECK_EQ_U64((uint64_t)out.point_count, 4u);
    }

    /* Gently curved outlines of many short lines: each point is within the rounding of its neighbours' line, but not all
     * of them together may go. What is dropped stays on the outline. */
    {
        static const struct {
            double cx, cy, radius;
            uint32_t count;
        } arcs[4] = {{5000.0, 5000.0, 200.0, 2500u}, {0.0, 0.0, 1000.0, 3900u}, {10000.0, 10000.0, 1.0, 90u},
                     {0.0, 40000.0, 9000.0, 3900u}};
        static LnvPathVerb av[4002];
        static LnvVec2 ap[4001];
        static PoSeg_ as[4001];
        uint32_t c, i, closed;
        for (c = 0u; c < 4u; ++c) {
            for (closed = 0u; closed < 2u; ++closed) {
                uint32_t n = arcs[c].count, no;
                double span = closed != 0u ? 6.283185307179586 : 3.0, worst = 0.0, size = 0.0;
                LnvPathData ad;
                for (i = 0u; i < n; ++i) {
                    double t = span * (double)i / (double)n;
                    av[i] = (LnvPathVerb)(i == 0u ? LNV_PATH_MOVE_TO : LNV_PATH_LINE_TO);
                    ap[i] = lnv_vec2((float)(arcs[c].cx + arcs[c].radius * cos(t)),
                                     (float)(arcs[c].cy + arcs[c].radius * sin(t)));
                    size = fmax(size, fmax(fabs((double)ap[i].x), fabs((double)ap[i].y)));
                }
                av[n] = LNV_PATH_CLOSE;
                ad.verbs = av; ad.verb_count = n + closed; ad.points = ap; ad.point_count = n;
                LNV_CHECK_OK(lnv_path_simplify(&ca.iface, &ad, 0.0f, &out));
                LNV_CHECK(out.point_count >= 16u && out.point_count <= n);
                od = lnv_path_owned_data(&out);
                no = po_ref_flatten_segs_(&od, as, 4001u);
                for (i = 0u; i < n; ++i) {
                    worst = fmax(worst, po_ref_min_dist_(as, no, (double)ap[i].x, (double)ap[i].y));
                }
                LNV_CHECK(worst <= size * 2.5e-7);   /* four times half an ulp */
            }
        }
    }

    LNV_CHECK_EQ_INT(lnv_path_simplify(&ca.iface, &dc, -1.0f, &out), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_path_simplify(&ca.iface, &dc, nan_v, &out), LNV_ERR_INVALID_ARGUMENT);

    lnv_path_owned_free(&out);
    LNV_CHECK_EQ_U64(po_cnt_load_(&ca.live_bytes), 0u);
}

typedef struct PoMtCtx_ {
    const LnvPathMeasure *m;
    float total;
    volatile int failed;
} PoMtCtx_;

static void po_mt_worker_(void *user)
{
    PoMtCtx_ *c = (PoMtCtx_ *)user;
    LnvPathSample s;
    LnvPathOwned seg = lnv_path_owned_default();
    int i;
    for (i = 0; i < 64; ++i) {
        float d = c->total * ((float)i / 63.0f);
        if (lnv_path_measure_sample(c->m, d, &s) != LNV_OK) { c->failed = 1; break; }
        if (!isfinite(s.position.x) || !isfinite(s.tangent.x)) { c->failed = 1; break; }
        if (lnv_path_measure_segment(c->m, d * 0.5f, d, false, &seg) != LNV_OK) { c->failed = 1; break; }
    }
    lnv_path_owned_free(&seg);
}

static void test_path_ops_measure_and_segment(void)
{
    PoCntAlloc_ ca, cb;
    /* Two contours: closed triangle (with CLOSE) + cubic Bezier curve. */
    static const LnvPathVerb mv[] = {
        LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE,
        LNV_PATH_MOVE_TO, LNV_PATH_QUAD_TO, LNV_PATH_CUBIC_TO
    };
    static const LnvVec2 mp[] = {
        {0, 0}, {30, 0}, {30, 40},
        {100, 0}, {150, 50}, {200, 0},
        {230, 80}, {270, -80}, {300, 0}
    };
    LnvPathData md = {mv, 7u, mp, 9u};
    LnvPathMeasure *m = NULL, *m_part = NULL;
    LnvPathOwned out = lnv_path_owned_default(), other_out = lnv_path_owned_default();
    LnvPathSample samp;
    float total, l1, l2, l3;
    uint32_t i, move_count = 0u, close_count = 0u;
    bool has_quad = false, has_cubic = false;
    uint64_t a0, r0;
    volatile float zero_v = 0.0f;
    float nan_v = zero_v / zero_v;
    LnvThread *t1 = NULL, *t2 = NULL;
    PoMtCtx_ mt;
    LnvPathData od;

    po_cnt_init_(&ca);
    po_cnt_init_(&cb);

    LNV_REQUIRE(lnv_path_measure_create(&ca.iface, &md, 0.0f, &m) == LNV_OK && m != NULL);
    total = lnv_path_measure_length(m);
    LNV_CHECK(total > 200.0f);

    /* Non-finite distance rejected. */
    LNV_CHECK_EQ_INT(lnv_path_measure_sample(m, nan_v, &samp), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_path_measure_segment(m, nan_v, 10.0f, false, &out), LNV_ERR_INVALID_ARGUMENT);

    /* Full segment retains original QUAD_TO and CUBIC_TO verbs, emits MOVE at each contour, NO CLOSE. */
    LNV_CHECK_OK(lnv_path_measure_segment(m, 0.0f, total, false, &out));
    for (i = 0u; i < out.verb_count; ++i) {
        if (out.verbs[i] == LNV_PATH_MOVE_TO) move_count++;
        if (out.verbs[i] == LNV_PATH_CLOSE) close_count++;
        if (out.verbs[i] == LNV_PATH_QUAD_TO) has_quad = true;
        if (out.verbs[i] == LNV_PATH_CUBIC_TO) has_cubic = true;
    }
    LNV_CHECK_EQ_U64((uint64_t)move_count, 2u);
    LNV_CHECK_EQ_U64((uint64_t)close_count, 0u);
    LNV_CHECK(has_quad && has_cubic);

    od = lnv_path_owned_data(&out);
    LNV_REQUIRE(lnv_path_measure_create(&ca.iface, &od, 0.0f, &m_part) == LNV_OK);
    LNV_CHECK(fabsf(lnv_path_measure_length(m_part) - total) < 0.05f);
    lnv_path_measure_destroy(m_part);

    /* Partitioned segment lengths sum to total. */
    LNV_CHECK_OK(lnv_path_measure_segment(m, 0.0f, total / 3.0f, false, &out));
    od = lnv_path_owned_data(&out);
    LNV_REQUIRE(lnv_path_measure_create(&ca.iface, &od, 0.05f, &m_part) == LNV_OK);
    l1 = lnv_path_measure_length(m_part);
    lnv_path_measure_destroy(m_part);

    LNV_CHECK_OK(lnv_path_measure_segment(m, total / 3.0f, 2.0f * total / 3.0f, false, &out));
    od = lnv_path_owned_data(&out);
    LNV_REQUIRE(lnv_path_measure_create(&ca.iface, &od, 0.05f, &m_part) == LNV_OK);
    l2 = lnv_path_measure_length(m_part);
    lnv_path_measure_destroy(m_part);

    LNV_CHECK_OK(lnv_path_measure_segment(m, 2.0f * total / 3.0f, total, false, &out));
    od = lnv_path_owned_data(&out);
    LNV_REQUIRE(lnv_path_measure_create(&ca.iface, &od, 0.05f, &m_part) == LNV_OK);
    l3 = lnv_path_measure_length(m_part);
    lnv_path_measure_destroy(m_part);

    LNV_CHECK(fabsf((l1 + l2 + l3) - total) < 1.5f);

    /* Zero-allocation steady state on second same-size call to segment. */
    LNV_CHECK_OK(lnv_path_measure_segment(m, 0.0f, total, false, &out));
    a0 = po_cnt_load_(&ca.alloc_count);
    r0 = po_cnt_load_(&ca.realloc_count);
    LNV_CHECK_OK(lnv_path_measure_segment(m, 0.0f, total, false, &out));
    LNV_CHECK_EQ_U64(po_cnt_load_(&ca.alloc_count), a0);
    LNV_CHECK_EQ_U64(po_cnt_load_(&ca.realloc_count), r0);

    /* Allocator mismatch rejected for BOTH append == false and append == true. */
    LNV_CHECK_OK(lnv_path_measure_segment(m, 0.0f, 10.0f, false, &out));
    other_out = lnv_path_owned_default();
    LNV_CHECK_OK(lnv_path_interpolate(&cb.iface, &md, &md, 0.5f, &other_out));
    LNV_CHECK_EQ_INT(lnv_path_measure_segment(m, 0.0f, 10.0f, false, &other_out), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_path_measure_segment(m, 0.0f, 10.0f, true, &other_out), LNV_ERR_INVALID_ARGUMENT);
    lnv_path_owned_free(&other_out);

    /* Append mode concatenates onto existing path. */
    {
        uint32_t prev_v;
        LNV_CHECK_OK(lnv_path_measure_segment(m, 0.0f, 20.0f, false, &out));
        prev_v = out.verb_count;
        LNV_CHECK_OK(lnv_path_measure_segment(m, 20.0f, 40.0f, true, &out));
        LNV_CHECK(out.verb_count > prev_v);
    }

    /* Concurrent immutable reads across worker threads. */
    mt.m = m;
    mt.total = total;
    mt.failed = 0;
    LNV_REQUIRE(lnv_thread_create(lnv_default_allocator(), po_mt_worker_, &mt, "po-mt1", &t1) == LNV_OK);
    LNV_REQUIRE(lnv_thread_create(lnv_default_allocator(), po_mt_worker_, &mt, "po-mt2", &t2) == LNV_OK);
    lnv_thread_join(t1);
    lnv_thread_join(t2);
    LNV_CHECK_EQ_INT(mt.failed, 0);

    /* lnv_path_measure_segment(NULL, ...) resets out_path to empty. */
    LNV_CHECK_OK(lnv_path_measure_segment(m, 0.0f, 10.0f, false, &out));
    LNV_CHECK_EQ_INT(lnv_path_measure_segment(NULL, 0.0f, 10.0f, false, &out), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(out.verbs == NULL && out.verb_count == 0u && out.alloc == NULL);

    /* Empty path measure returns 0 length and unit tangent (1, 0). */
    lnv_path_measure_destroy(m);
    m = NULL;
    {
        LnvPathData empty = {NULL, 0u, NULL, 0u};
        LNV_REQUIRE(lnv_path_measure_create(&ca.iface, &empty, 0.25f, &m) == LNV_OK);
        LNV_CHECK(lnv_path_measure_length(m) == 0.0f);
        LNV_CHECK_OK(lnv_path_measure_sample(m, 0.0f, &samp));
        LNV_CHECK(samp.tangent.x == 1.0f);
        LNV_CHECK(samp.tangent.y == 0.0f);
        lnv_path_measure_destroy(m);
    }

    /* Report 54 #6: huge finite segment length must clamp to FLT_MAX instead of returning inf. */
    {
        static const LnvPathVerb lv[] = {LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO};
        LnvVec2 lp[2] = {{-2e38f, 0.0f}, {2e38f, 0.0f}};
        LnvPathData ld = {lv, 2u, lp, 2u};
        LnvPathMeasure *hm = NULL;
        LnvPathSample hs;
        float hlen;
        LNV_REQUIRE(lnv_path_measure_create(&ca.iface, &ld, 0.25f, &hm) == LNV_OK);
        hlen = lnv_path_measure_length(hm);
        LNV_CHECK(isfinite(hlen) && hlen > 0.0f);
        LNV_CHECK_OK(lnv_path_measure_sample(hm, hlen, &hs));
        lnv_path_measure_destroy(hm);
    }

    lnv_path_owned_free(&out);
    LNV_CHECK_EQ_U64(po_cnt_load_(&ca.live_bytes), 0u);
    LNV_CHECK_EQ_U64(po_cnt_load_(&cb.live_bytes), 0u);
}

static void test_path_ops_interpolate_and_zero_alloc(void)
{
    PoCntAlloc_ ca;
    static const LnvPathVerb v[] = {LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE};
    static const LnvPathVerb v_bad[] = {LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO};
    static const LnvVec2 pa[] = {{0, 0}, {10, 20}};
    static const LnvVec2 pb[] = {{100, -20}, {50, 100}};
    LnvPathData da = {v, 3u, pa, 2u};
    LnvPathData db = {v, 3u, pb, 2u};
    LnvPathData dbad = {v_bad, 2u, pb, 2u};
    LnvPathOwned out = lnv_path_owned_default();
    uint64_t a0, r0;
    volatile float zero_v = 0.0f;
    float nan_v = zero_v / zero_v;

    po_cnt_init_(&ca);

    LNV_CHECK_OK(lnv_path_interpolate(&ca.iface, &da, &db, 0.0f, &out));
    LNV_CHECK_EQ_U64((uint64_t)out.point_count, (uint64_t)da.point_count);
    LNV_CHECK(memcmp(out.points, pa, sizeof(pa)) == 0);

    /* Steady-state second call allocates zero times; t = 1 matches b bit-for-bit. */
    a0 = po_cnt_load_(&ca.alloc_count);
    r0 = po_cnt_load_(&ca.realloc_count);
    LNV_CHECK_OK(lnv_path_interpolate(&ca.iface, &da, &db, 1.0f, &out));
    LNV_CHECK_EQ_U64(po_cnt_load_(&ca.alloc_count), a0);
    LNV_CHECK_EQ_U64(po_cnt_load_(&ca.realloc_count), r0);
    LNV_CHECK(memcmp(out.points, pb, sizeof(pb)) == 0);

    /* In-place aliasing (a == view of out) is safe via memmove when capacity suffices. */
    {
        LnvPathData view = lnv_path_owned_data(&out);
        LNV_CHECK_OK(lnv_path_interpolate(&ca.iface, &view, &view, 0.0f, &out));
        LNV_CHECK(memcmp(out.points, pb, sizeof(pb)) == 0);
    }

    /* Extrapolation t = 1.5 and t = -0.5. */
    LNV_CHECK_OK(lnv_path_interpolate(&ca.iface, &da, &db, 1.5f, &out));
    LNV_CHECK(fabsf(out.points[0].x - 150.0f) <= 1e-4f);
    LNV_CHECK(fabsf(out.points[1].y - 140.0f) <= 1e-4f);

    /* Mismatched topology resets out_path to empty. */
    LNV_CHECK_EQ_INT(lnv_path_interpolate(&ca.iface, &da, &dbad, 0.5f, &out), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(out.verbs == NULL && out.verb_count == 0u && out.alloc == NULL);

    /* Non-finite t rejected. */
    LNV_CHECK_EQ_INT(lnv_path_interpolate(&ca.iface, &da, &db, nan_v, &out), LNV_ERR_INVALID_ARGUMENT);

    lnv_path_owned_free(&out);
    LNV_CHECK_EQ_U64(po_cnt_load_(&ca.live_bytes), 0u);
}

static void test_path_ops_parametric_shapes_and_validation(void)
{
    PoCntAlloc_ ca;
    LnvPathPolygonDesc pd = lnv_path_polygon_desc_default();
    LnvPathStarDesc sd = lnv_path_star_desc_default();
    LnvPathArcDesc ad = lnv_path_arc_desc_default();
    LnvPathOwned out = lnv_path_owned_default();
    LnvPathData od;
    uint32_t i, close_n = 0u;
    bool has_cubic = false;

    po_cnt_init_(&ca);

    /* Polygon: rotation +pi/2 moves vertex 0 to (cx, cy + radius) in y-down. */
    pd.center.x = 10.0f; pd.center.y = 20.0f;
    pd.radius = 50.0f; pd.sides = 6u;
    pd.rotation_rad = (float)(PO_TEST_PI * 0.5);
    LNV_CHECK_OK(lnv_path_make_polygon(&ca.iface, &pd, &out));
    LNV_CHECK(fabsf(out.points[0].x - 10.0f) <= 1e-3f);
    LNV_CHECK(fabsf(out.points[0].y - 70.0f) <= 1e-3f);

    /* Rounded polygon clamps oversized corner_radius cleanly. */
    pd.corner_radius = 1000.0f;
    LNV_CHECK_OK(lnv_path_make_polygon(&ca.iface, &pd, &out));
    od = lnv_path_owned_data(&out);
    LNV_CHECK_OK(lnv_path_validate(&od));
    for (i = 0u; i < out.verb_count; ++i) {
        if (out.verbs[i] == LNV_PATH_CUBIC_TO) has_cubic = true;
    }
    LNV_CHECK(has_cubic);

    /* Star: invalid inner_radius > outer_radius rejected. */
    sd.outer_radius = 50.0f; sd.inner_radius = 60.0f; sd.points = 5u;
    LNV_CHECK_EQ_INT(lnv_path_make_star(&ca.iface, &sd, &out), LNV_ERR_INVALID_ARGUMENT);
    sd.inner_radius = 20.0f;
    sd.corner_radius = 5.0f;
    LNV_CHECK_OK(lnv_path_make_star(&ca.iface, &sd, &out));
    od = lnv_path_owned_data(&out);
    LNV_CHECK_OK(lnv_path_validate(&od));

    /* Arc: open arc rejects inner_radius > 0; full annulus emits 2 closed contours. */
    ad.radius = 40.0f; ad.inner_radius = 20.0f; ad.sweep_angle_rad = (float)(PO_TEST_PI);
    ad.closed_sector = false;
    LNV_CHECK_EQ_INT(lnv_path_make_arc(&ca.iface, &ad, &out), LNV_ERR_INVALID_ARGUMENT);

    ad.closed_sector = true;
    ad.sweep_angle_rad = (float)(-2.0 * PO_TEST_PI);
    LNV_CHECK_OK(lnv_path_make_arc(&ca.iface, &ad, &out));
    od = lnv_path_owned_data(&out);
    LNV_CHECK_OK(lnv_path_validate(&od));
    for (i = 0u; i < out.verb_count; ++i) {
        if (out.verbs[i] == LNV_PATH_CLOSE) close_n++;
    }
    LNV_CHECK_EQ_U64((uint64_t)close_n, 2u);

    /* Parametric winding sign, non-finite LIMIT_EXCEEDED, allocator mismatch, and verb limit. */
    {
        PoCntAlloc_ cb;
        LnvPathOwned other = lnv_path_owned_default();
        LnvPathPolygonDesc pd2 = lnv_path_polygon_desc_default();
        LnvPathArcDesc ad2 = lnv_path_arc_desc_default();
        LnvPathStarDesc sd2 = lnv_path_star_desc_default();
        LnvPathStrokeDesc strd = lnv_path_stroke_desc_default();
        LnvPathData empty = {NULL, 0u, NULL, 0u};
        PoSeg_ segs[256];
        uint32_t ns;
        double a0, a1;
        static const LnvPathVerb sq_v[] = {
            LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE
        };
        static const LnvVec2 sq_p[] = {{0, 0}, {10, 0}, {10, 10}, {0, 10}};
        LnvPathData sqd = {sq_v, 5u, sq_p, 4u};
        po_cnt_init_(&cb);

        pd2.radius = 50.0f; pd2.sides = 6u;
        LNV_CHECK_OK(lnv_path_make_polygon(&ca.iface, &pd2, &out));
        LNV_CHECK(po_signed_area_contour_(&out, 0u) > 0.0);

        ad2.radius = 40.0f; ad2.inner_radius = 20.0f;
        ad2.sweep_angle_rad = (float)(2.0 * PO_TEST_PI);
        ad2.closed_sector = true;
        LNV_CHECK_OK(lnv_path_make_arc(&ca.iface, &ad2, &out));
        od = lnv_path_owned_data(&out);
        ns = po_ref_flatten_segs_(&od, segs, 256u);
        LNV_CHECK(po_ref_inside_(segs, ns, LNV_FILL_NONZERO, 30.0, 0.0));
        LNV_CHECK(!po_ref_inside_(segs, ns, LNV_FILL_NONZERO, 0.0, 0.0));
        {
            uint32_t vi, pi = 0u, cur_c = 0u;
            double cx = 0.0, cy = 0.0, sx = 0.0, sy = 0.0, areas[2] = {0.0, 0.0};
            for (vi = 0u; vi < od.verb_count; ++vi) {
                LnvPathVerb v = od.verbs[vi];
                if (v == LNV_PATH_MOVE_TO) {
                    cx = sx = od.points[pi].x; cy = sy = od.points[pi].y; pi++;
                } else if (v == LNV_PATH_CUBIC_TO) {
                    double x1 = od.points[pi].x, y1 = od.points[pi].y;
                    double x2 = od.points[pi + 1u].x, y2 = od.points[pi + 1u].y;
                    double x3 = od.points[pi + 2u].x, y3 = od.points[pi + 2u].y;
                    double px = cx, py = cy;
                    int k;
                    for (k = 1; k <= 16; ++k) {
                        double t = (double)k / 16.0, u = 1.0 - t;
                        double nx = u * u * u * cx + 3.0 * u * u * t * x1 + 3.0 * u * t * t * x2 + t * t * t * x3;
                        double ny = u * u * u * cy + 3.0 * u * u * t * y1 + 3.0 * u * t * t * y2 + t * t * t * y3;
                        if (cur_c < 2u) areas[cur_c] += px * ny - nx * py;
                        px = nx; py = ny;
                    }
                    cx = x3; cy = y3; pi += 3u;
                } else if (v == LNV_PATH_CLOSE) {
                    if (cur_c < 2u) areas[cur_c] += cx * sy - sx * cy;
                    cur_c++;
                }
            }
            a0 = 0.5 * areas[0];
            a1 = 0.5 * areas[1];
            LNV_CHECK(a0 > 0.0 && a1 < 0.0);
        }

        pd2 = lnv_path_polygon_desc_default();
        pd2.center.x = FLT_MAX; pd2.radius = FLT_MAX * 0.5f; pd2.sides = 4u;
        LNV_CHECK_EQ_INT(lnv_path_make_polygon(&ca.iface, &pd2, &out), LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK(out.verbs == NULL && out.verb_count == 0u && out.alloc == NULL);

        sd2 = lnv_path_star_desc_default();
        sd2.center.x = FLT_MAX; sd2.outer_radius = FLT_MAX * 0.5f; sd2.inner_radius = 1.0f; sd2.points = 5u;
        LNV_CHECK_EQ_INT(lnv_path_make_star(&ca.iface, &sd2, &out), LNV_ERR_LIMIT_EXCEEDED);

        ad2 = lnv_path_arc_desc_default();
        ad2.center.x = FLT_MAX; ad2.radius = FLT_MAX * 0.5f; ad2.sweep_angle_rad = 1.0f;
        LNV_CHECK_EQ_INT(lnv_path_make_arc(&ca.iface, &ad2, &out), LNV_ERR_LIMIT_EXCEEDED);

        LNV_CHECK_OK(lnv_path_make_polygon(&cb.iface, &pd, &other));
        LNV_CHECK_EQ_INT(lnv_path_boolean(&ca.iface, &sqd, LNV_FILL_NONZERO, &empty, LNV_FILL_NONZERO,
                                          LNV_PATH_BOOL_UNION, 0.25f, &other), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_path_offset(&ca.iface, &sqd, LNV_FILL_NONZERO, 1.0f, LNV_STROKE_JOIN_ROUND,
                                         4.0f, 0.25f, &other), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_path_stroke_to_outline(&ca.iface, &sqd, &strd, &other), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_path_simplify(&ca.iface, &sqd, 0.5f, &other), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_path_interpolate(&ca.iface, &sqd, &sqd, 0.5f, &other), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_path_make_polygon(&ca.iface, &pd, &other), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_path_make_star(&ca.iface, &sd, &other), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_path_make_arc(&ca.iface, &ad, &other), LNV_ERR_INVALID_ARGUMENT);
        lnv_path_owned_free(&other);

        {
            uint32_t over_n = LNV_PATH_OPS_MAX_VERBS + 1u;
            LnvPathVerb *ov = (LnvPathVerb *)malloc((size_t)over_n * sizeof(LnvPathVerb));
            LnvVec2 *op = (LnvVec2 *)calloc((size_t)over_n, sizeof(LnvVec2));
            if (ov != NULL && op != NULL) {
                LnvPathData overd;
                ov[0] = LNV_PATH_MOVE_TO;
                memset(ov + 1u, LNV_PATH_LINE_TO, (size_t)(over_n - 1u));
                overd.verbs = ov; overd.verb_count = over_n;
                overd.points = op; overd.point_count = over_n;
                LNV_CHECK_EQ_INT(lnv_path_boolean(&ca.iface, &overd, LNV_FILL_NONZERO, &empty,
                                                  LNV_FILL_NONZERO, LNV_PATH_BOOL_UNION, 0.25f, &out),
                                 LNV_ERR_LIMIT_EXCEEDED);
            }
            free(ov);
            free(op);
        }
        LNV_CHECK_EQ_U64(po_cnt_load_(&cb.live_bytes), 0u);
    }

    /* Null / empty free safety. */
    lnv_path_owned_free(NULL);
    lnv_path_owned_free(&out);
    lnv_path_owned_free(&out);
    LNV_CHECK_EQ_U64(po_cnt_load_(&ca.live_bytes), 0u);
}

typedef struct PoFailAlloc_ {
    LnvAllocator iface;
    uint64_t calls;
    uint64_t fail_at;
    uint64_t live_bytes;
} PoFailAlloc_;

static void *po_fa_alloc_(void *u, size_t n, size_t al)
{
    PoFailAlloc_ *c = (PoFailAlloc_ *)u;
    void *p;
    if (++c->calls == c->fail_at) return NULL;
    p = lnv_alloc(lnv_default_allocator(), n, al);
    if (p != NULL) c->live_bytes += (uint64_t)n;
    return p;
}

static void *po_fa_realloc_(void *u, void *q, size_t on, size_t n, size_t al)
{
    PoFailAlloc_ *c = (PoFailAlloc_ *)u;
    void *p;
    if (++c->calls == c->fail_at) return NULL;
    p = lnv_realloc(lnv_default_allocator(), q, on, n, al);
    if (p != NULL) c->live_bytes = c->live_bytes - (uint64_t)on + (uint64_t)n;
    return p;
}

static void po_fa_free_(void *u, void *q, size_t n, size_t al)
{
    PoFailAlloc_ *c = (PoFailAlloc_ *)u;
    if (q == NULL) return;
    c->live_bytes -= (uint64_t)n;
    lnv_free(lnv_default_allocator(), q, n, al);
}

static void test_path_ops_oom_zero_leak(void)
{
    static const LnvPathVerb sq_v[] = {
        LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE
    };
    static const LnvVec2 sq_p[] = {{0, 0}, {100, 0}, {100, 100}, {0, 100}};
    LnvPathData sq = {sq_v, 5u, sq_p, 4u};
    uint32_t kind;
    for (kind = 0u; kind < 6u; ++kind) {
        uint64_t fail_at;
        for (fail_at = 1u; fail_at < 200u; ++fail_at) {
            PoFailAlloc_ fa;
            LnvPathOwned out = lnv_path_owned_default();
            LnvResult r;
            memset(&fa, 0, sizeof(fa));
            fa.fail_at = fail_at;
            fa.iface.size = (uint32_t)sizeof(LnvAllocator);
            fa.iface.user = &fa;
            fa.iface.alloc = po_fa_alloc_;
            fa.iface.realloc = po_fa_realloc_;
            fa.iface.free = po_fa_free_;
            if (kind == 0u) {
                r = lnv_path_interpolate(&fa.iface, &sq, &sq, 0.5f, &out);
            } else if (kind == 1u) {
                r = lnv_path_boolean(&fa.iface, &sq, LNV_FILL_NONZERO, &sq, LNV_FILL_NONZERO,
                                     LNV_PATH_BOOL_UNION, 0.25f, &out);
            } else if (kind == 2u) {
                r = lnv_path_offset(&fa.iface, &sq, LNV_FILL_NONZERO, 5.0f,
                                    LNV_STROKE_JOIN_MITER, 0.0f, 0.25f, &out);
            } else if (kind == 3u) {
                LnvPathStrokeDesc sd = lnv_path_stroke_desc_default();
                sd.width = 4.0f;
                r = lnv_path_stroke_to_outline(&fa.iface, &sq, &sd, &out);
            } else if (kind == 4u) {
                r = lnv_path_simplify(&fa.iface, &sq, 0.5f, &out);
            } else {
                LnvPathPolygonDesc pd = lnv_path_polygon_desc_default();
                r = lnv_path_make_polygon(&fa.iface, &pd, &out);
            }
            lnv_path_owned_free(&out);
            LNV_CHECK_EQ_U64(fa.live_bytes, 0u);
            if (r == LNV_OK) break;
        }
    }
}

LNV_TEST_SUITE(path_ops) = {
    {"path_ops.boolean_oracle", test_path_ops_boolean_oracle},
    {"path_ops.offset_and_collapse", test_path_ops_offset_and_collapse},
    {"path_ops.stroke_to_outline", test_path_ops_stroke_to_outline},
    {"path_ops.simplify", test_path_ops_simplify},
    {"path_ops.measure_and_segment", test_path_ops_measure_and_segment},
    {"path_ops.interpolate_and_zero_alloc", test_path_ops_interpolate_and_zero_alloc},
    {"path_ops.parametric_shapes_and_validation", test_path_ops_parametric_shapes_and_validation},
    {"path_ops.oom_zero_leak", test_path_ops_oom_zero_leak},
};
LNV_TEST_SUITE_COUNT(path_ops);
