/*
 * Lunivect Render2D - scanline sampling of particle homes from vector paths (T6-FX-08, RFC-0051 §2).
 * SPDX-License-Identifier: MIT
 */
#include "particles_internal.h"

#include <stdlib.h>

typedef struct R2dPScanCross_ {
    double x;
    int32_t dir;
} R2dPScanCross_;

static int r2d_p_cmp_edge_ymin(const void *a, const void *b)
{
    const LnvR2dScanEdge_ *ea = (const LnvR2dScanEdge_ *)a;
    const LnvR2dScanEdge_ *eb = (const LnvR2dScanEdge_ *)b;
    return (ea->ymin > eb->ymin) - (ea->ymin < eb->ymin);
}

static int r2d_p_cmp_cross_x(const void *a, const void *b)
{
    const R2dPScanCross_ *ca = (const R2dPScanCross_ *)a;
    const R2dPScanCross_ *cb = (const R2dPScanCross_ *)b;
    return (ca->x > cb->x) - (ca->x < cb->x);
}

void lnv_r2d_sort_scan_edges_(LnvR2dScanEdge_ *edges, uint32_t edge_count)
{
    if (edge_count > 1u) qsort(edges, edge_count, sizeof(LnvR2dScanEdge_), r2d_p_cmp_edge_ymin);
}

static R2D_P_NOINLINE uint32_t r2d_p_scan_row(const LnvR2dScanEdge_ *edges, uint32_t edge_count, uint32_t *cursor,
                                              double y, R2dPScanCross_ *cross, uint32_t cross_cap)
{
    uint32_t n = 0u, i;
    while (*cursor < edge_count && edges[*cursor].ymax <= y) (*cursor)++;
    for (i = *cursor; i < edge_count && edges[i].ymin <= y; ++i) {
        if (edges[i].ymax > y && n < cross_cap) {
            cross[n].x = edges[i].x_at_ymin + (y - edges[i].ymin) * edges[i].inv_slope;
            cross[n].dir = edges[i].dir;
            n++;
        }
    }
    if (n > 1u) qsort(cross, n, sizeof(R2dPScanCross_), r2d_p_cmp_cross_x);
    return n;
}

static R2D_P_NOINLINE void r2d_p_push_edge(LnvR2dScanEdge_ *edges, uint32_t *io_n, double x0, double y0, double x1, double y1,
                                           double *min_x, double *max_x, double *min_y, double *max_y)
{
    if (x0 < *min_x) *min_x = x0;
    if (x0 > *max_x) *max_x = x0;
    if (y0 < *min_y) *min_y = y0;
    if (y0 > *max_y) *max_y = y0;
    if (y0 == y1) return;
    {
        LnvR2dScanEdge_ *e = &edges[(*io_n)++];
        e->ymin = y0 < y1 ? y0 : y1;
        e->ymax = y0 < y1 ? y1 : y0;
        e->x_at_ymin = y0 < y1 ? x0 : x1;
        e->inv_slope = (x1 - x0) / (y1 - y0);
        e->dir = y0 < y1 ? 1 : -1;
    }
}

static R2D_P_NOINLINE void r2d_p_emit_home(LnvParticleHome *out, uint32_t *written, uint32_t max, float x, float y, LnvColor8 color)
{
    if (out != NULL && *written < max) {
        LnvParticleHome *h = &out[(*written)++];
        h->at.x = x;
        h->at.y = y;
        h->color = color;
    }
}

static R2D_P_NOINLINE uint64_t r2d_p_scan_pass(const LnvR2dScanEdge_ *edges, uint32_t edge_count, double min_x,
                                               double max_x, double min_y, double max_y, double s, LnvFillRule rule,
                                               LnvColor8 color, R2dPScanCross_ *cross, uint32_t cross_cap,
                                               LnvParticleHome *out, uint32_t max, uint32_t *out_written)
{
    uint64_t total = 0u;
    uint32_t written = 0u, cursor = 0u;
    int64_t row = 0;
    double y;

    while ((y = min_y + ((double)row + 0.5) * s) < max_y) {
        uint32_t nc, k;
        int32_t winding = 0;
        while (cursor < edge_count && edges[cursor].ymax <= y) cursor++;
        if (cursor >= edge_count) break;
        if (edges[cursor].ymin > y) {
            int64_t next_row = (int64_t)ceil((edges[cursor].ymin - min_y) / s - 0.5);
            row = next_row > row ? next_row : (row + 1);
            continue;
        }
        nc = r2d_p_scan_row(edges, edge_count, &cursor, y, cross, cross_cap);
        for (k = 0u; k + 1u < nc; ++k) {
            double xa, xb;
            int64_t c0, c1, c;
            winding += cross[k].dir;
            if (!((rule == LNV_FILL_EVEN_ODD) ? ((winding & 1) != 0) : (winding != 0))) continue;
            xa = cross[k].x;
            xb = cross[k + 1u].x;
            if (!(xb > xa)) continue;
            c0 = (int64_t)ceil((xa - min_x) / s - 0.5);
            c1 = (int64_t)floor((xb - min_x) / s - 0.5);
            if (c0 < 0) c0 = 0;
            if (c0 > 0 && min_x + ((double)c0 - 0.5) * s >= xa) c0--;
            if (min_x + ((double)c0 + 0.5) * s < xa) c0++;
            while (c1 >= c0 && (min_x + ((double)c1 + 0.5) * s >= xb || min_x + ((double)c1 + 0.5) * s >= max_x)) c1--;
            if (c1 < c0) continue;
            total += (uint64_t)(c1 - c0 + 1);
            for (c = c0; out != NULL && written < max && c <= c1; ++c) {
                r2d_p_emit_home(out, &written, max, (float)(min_x + ((double)c + 0.5) * s), (float)y, color);
            }
        }
        row++;
    }
    if (out_written != NULL) *out_written = written;
    return total;
}

uint64_t lnv_r2d_scan_edges_(LnvR2dScanEdge_ *edges, uint32_t edge_count, double min_x, double max_x,
                             double min_y, double max_y, double s, LnvFillRule rule, LnvColor8 color,
                             LnvParticleHome *out, uint32_t max, uint32_t *io_written, LnvArena *scratch)
{
    R2dPScanCross_ *cross;
    uint32_t base = io_written != NULL ? *io_written : 0u;
    uint32_t add = 0u;
    uint32_t room = (out != NULL && base < max) ? (max - base) : 0u;
    uint64_t total;
    if (edge_count == 0u) return 0u;
    cross = (R2dPScanCross_ *)lnv_arena_alloc(scratch, (size_t)edge_count * sizeof(R2dPScanCross_),
                                              LNV_R2D_ALIGNOF(R2dPScanCross_));
    if (cross == NULL) return 0u;
    total = r2d_p_scan_pass(edges, edge_count, min_x, max_x, min_y, max_y, s, rule, color,
                            cross, edge_count, room > 0u ? (out + base) : NULL, room, &add);
    if (io_written != NULL) *io_written = base + add;
    return total;
}

LnvResult lnv_particle_homes_from_path(const LnvPathData *path, LnvFillRule rule, float spacing, LnvColor8 color,
                                       LnvParticleHome *out, uint32_t max, uint32_t *out_count)
{
    LnvArena arena;
    LnvR2dFlatPath_ flat;
    LnvR2dScanEdge_ *edges;
    R2dPScanCross_ *cross;
    LnvMat3 id;
    uint32_t i, ci, k, max_edges = 0u, edge_count = 0u;
    double min_x = INFINITY, min_y = INFINITY, max_x = -INFINITY, max_y = -INFINITY, s;
    LnvResult res;

    if (out_count != NULL) *out_count = 0u;
    if (path == NULL || out_count == NULL || (max > 0u && out == NULL)) return LNV_ERR_INVALID_ARGUMENT;
    if (rule != LNV_FILL_NONZERO && rule != LNV_FILL_EVEN_ODD) return LNV_ERR_INVALID_ARGUMENT;
    if (!isfinite(spacing) || spacing < 0.0f || lnv_path_validate(path) != LNV_OK) return LNV_ERR_INVALID_ARGUMENT;
    for (i = 0u; i < path->point_count; ++i) {
        if (!isfinite(path->points[i].x) || !isfinite(path->points[i].y)) return LNV_ERR_INVALID_ARGUMENT;
    }
    if (path->verb_count == 0u || path->point_count == 0u || max == 0u) return LNV_OK;

    lnv_arena_init(&arena, lnv_default_allocator(), 16384u, 0u);
    id = lnv_mat3_identity();
    res = lnv_r2d_path_flatten_(&arena, path, &id, 0.1, &flat);
    if (res != LNV_OK || flat.contour_count == 0u) {
        lnv_arena_destroy(&arena);
        return res;
    }

    for (ci = 0u; ci < flat.contour_count; ++ci) {
        if (flat.contours[ci].count >= 2u) max_edges += flat.contours[ci].count;
    }
    edges = (LnvR2dScanEdge_ *)lnv_arena_alloc(&arena, (size_t)max_edges * sizeof(LnvR2dScanEdge_), LNV_R2D_ALIGNOF(LnvR2dScanEdge_));
    cross = (R2dPScanCross_ *)lnv_arena_alloc(&arena, (size_t)max_edges * sizeof(R2dPScanCross_), LNV_R2D_ALIGNOF(R2dPScanCross_));
    if (edges == NULL || cross == NULL) {
        lnv_arena_destroy(&arena);
        return LNV_ERR_OUT_OF_MEMORY;
    }

    for (ci = 0u; ci < flat.contour_count; ++ci) {
        uint32_t first = flat.contours[ci].first, cnt = flat.contours[ci].count;
        if (cnt < 2u) continue;
        for (k = 0u; k < cnt; ++k) {
            uint32_t i0 = first + k, i1 = first + (k + 1u == cnt ? 0u : k + 1u);
            r2d_p_push_edge(edges, &edge_count, flat.points[i0][0], flat.points[i0][1],
                            flat.points[i1][0], flat.points[i1][1], &min_x, &max_x, &min_y, &max_y);
        }
    }

    if (edge_count > 0u && max_x > min_x && max_y > min_y && isfinite(max_x - min_x) && isfinite(max_y - min_y)) {
        lnv_r2d_sort_scan_edges_(edges, edge_count);
        s = spacing < 0.25f ? 0.25 : (double)spacing;
        /* Coarse pilot pass reuses r2d_p_scan_pass to jump straight to target spacing on giant shapes. */
        if ((max_y - min_y) / s > 4096.0) {
            double ps = (max_y - min_y) / 64.0;
            uint64_t pilot = r2d_p_scan_pass(edges, edge_count, min_x, max_x, min_y, max_y, ps, rule, color,
                                             cross, max_edges, NULL, 0u, NULL);
            double est_s = sqrt((double)pilot * ps * ps / (double)max) * 0.85;
            if (est_s > s) s = est_s;
        }
        for (i = 0u; i < 32u; ++i) {
            uint32_t written = 0u;
            uint64_t total = r2d_p_scan_pass(edges, edge_count, min_x, max_x, min_y, max_y, s, rule, color,
                                             cross, max_edges, out, max, &written);
            if (total <= (uint64_t)max) {
                *out_count = written;
                break;
            }
            s *= fmax(1.05, sqrt((double)total / (double)max) * 1.04);
        }
    }
    lnv_arena_destroy(&arena);
    return LNV_OK;
}
