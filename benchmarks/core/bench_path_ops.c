/*
 * Benchmark: boolean union throughput for many circles (PR #397 item 5, RFC-0029 §2.3).
 * Verifies near-O(n log n) snap-rounding + scanline treap winding classification.
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/core.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BPO_TWO_PI 6.28318530717958647692

static uint32_t parse_u32_(const char *s, uint32_t def)
{
    char *end = NULL;
    unsigned long v;
    if (s == NULL) return def;
    v = strtoul(s, &end, 10);
    if (end == s || *end != '\0' || v == 0ul || v > 1000000ul) return def;
    return (uint32_t)v;
}

static bool build_circle_grid_(const LnvAllocator *al,
                               uint32_t start_idx,
                               uint32_t count,
                               uint32_t total_circles,
                               uint32_t sides,
                               bool overlap,
                               LnvPathVerb **out_v,
                               LnvVec2 **out_p,
                               uint32_t *out_vc,
                               uint32_t *out_pc)
{
    uint32_t cols = (uint32_t)ceil(sqrt((double)total_circles));
    uint32_t v_per = sides + 1u; /* MOVE + (sides-1)*LINE + CLOSE */
    uint32_t vc = count * v_per;
    uint32_t pc = count * sides;
    LnvPathVerb *v = NULL;
    LnvVec2 *p = NULL;
    uint32_t i, s, vi = 0u, pi = 0u;
    float spacing = overlap ? 14.0f : 24.0f;
    float radius = 10.0f;

    *out_v = NULL; *out_p = NULL; *out_vc = 0u; *out_pc = 0u;
    if (count == 0u) return true;
    v = (LnvPathVerb *)lnv_alloc(al, (size_t)vc * sizeof(LnvPathVerb), LNV_ALIGNOF(LnvPathVerb));
    p = (LnvVec2 *)lnv_alloc(al, (size_t)pc * sizeof(LnvVec2), LNV_ALIGNOF(LnvVec2));
    if (v == NULL || p == NULL) {
        if (v != NULL) lnv_free(al, v, (size_t)vc * sizeof(LnvPathVerb), LNV_ALIGNOF(LnvPathVerb));
        if (p != NULL) lnv_free(al, p, (size_t)pc * sizeof(LnvVec2), LNV_ALIGNOF(LnvVec2));
        return false;
    }
    for (i = 0u; i < count; ++i) {
        uint32_t gi = start_idx + i;
        float cx = (float)(gi % cols) * spacing;
        float cy = (float)(gi / cols) * spacing;
        for (s = 0u; s < sides; ++s) {
            double a = BPO_TWO_PI * ((double)s / (double)sides);
            v[vi++] = (LnvPathVerb)((s == 0u) ? LNV_PATH_MOVE_TO : LNV_PATH_LINE_TO);
            p[pi].x = cx + radius * (float)cos(a);
            p[pi].y = cy + radius * (float)sin(a);
            pi++;
        }
        v[vi++] = LNV_PATH_CLOSE;
    }
    *out_v = v; *out_p = p; *out_vc = vc; *out_pc = pc;
    return true;
}

int main(int argc, char **argv)
{
    uint32_t circles = 7900u;
    uint32_t sides = 7u; /* 7900 * (7 + 1) = 63200 <= LNV_PATH_OPS_MAX_VERBS (65536) */
    bool overlap = false;
    bool split_ab = false;
    int i;
    const LnvAllocator *al = lnv_default_allocator();
    uint32_t na, nb;
    LnvPathVerb *va = NULL, *vb = NULL;
    LnvVec2 *pa = NULL, *pb = NULL;
    uint32_t vca = 0u, pca = 0u, vcb = 0u, pcb = 0u;
    LnvPathData da, db;
    LnvPathOwned out = lnv_path_owned_default();
    uint32_t out_vc = 0u;
    int64_t t0, t1;
    double ms;
    LnvResult r;

    for (i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--circles") == 0 && i + 1 < argc) {
            circles = parse_u32_(argv[++i], circles);
        } else if (strcmp(argv[i], "--sides") == 0 && i + 1 < argc) {
            sides = parse_u32_(argv[++i], sides);
        } else if (strcmp(argv[i], "--overlap") == 0) {
            overlap = true;
        } else if (strcmp(argv[i], "--split") == 0) {
            split_ab = true;
        }
    }
    if (sides < 3u) sides = 3u;
    na = split_ab ? (circles / 2u) : circles;
    nb = split_ab ? (circles - na) : 0u;

    if (!build_circle_grid_(al, 0u, na, circles, sides, overlap, &va, &pa, &vca, &pca) ||
        !build_circle_grid_(al, na, nb, circles, sides, overlap, &vb, &pb, &vcb, &pcb)) {
        fprintf(stderr, "bench_path_ops: allocation failed\n");
        return 1;
    }

    da.verbs = va; da.verb_count = vca; da.points = pa; da.point_count = pca;
    db.verbs = vb; db.verb_count = vcb; db.points = pb; db.point_count = pcb;

    t0 = lnv_time_now_ns();
    r = lnv_path_boolean(al, &da, LNV_FILL_NONZERO, &db, LNV_FILL_NONZERO,
                         LNV_PATH_BOOL_UNION, 0.25f, &out);
    t1 = lnv_time_now_ns();
    ms = (double)(t1 - t0) / 1e6;

    printf("bench_path_ops: circles=%u sides=%u overlap=%d split=%d r=%d out_verbs=%u out_pts=%u elapsed_ms=%.2f\n",
           circles, sides, overlap ? 1 : 0, split_ab ? 1 : 0, (int)r,
           out.verb_count, out.point_count, ms);
    out_vc = out.verb_count;

    lnv_path_owned_free(&out);
    if (va != NULL) lnv_free(al, va, (size_t)vca * sizeof(LnvPathVerb), LNV_ALIGNOF(LnvPathVerb));
    if (pa != NULL) lnv_free(al, pa, (size_t)pca * sizeof(LnvVec2), LNV_ALIGNOF(LnvVec2));
    if (vb != NULL) lnv_free(al, vb, (size_t)vcb * sizeof(LnvPathVerb), LNV_ALIGNOF(LnvPathVerb));
    if (pb != NULL) lnv_free(al, pb, (size_t)pcb * sizeof(LnvVec2), LNV_ALIGNOF(LnvVec2));
    return (r == LNV_OK && out_vc == 0u && circles > 0u) ? 2 : (r == LNV_OK ? 0 : 1);
}
