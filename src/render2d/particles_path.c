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

static uint32_t r2d_p_scan_row(const LnvR2dScanEdge_ *edges, uint32_t edge_count, uint32_t *cursor,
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
    if (n <= 16u) {
        uint32_t j;
        for (i = 1u; i < n; ++i) {
            R2dPScanCross_ key = cross[i];
            j = i;
            while (j > 0u && cross[j - 1u].x > key.x) {
                cross[j] = cross[j - 1u];
                j--;
            }
            cross[j] = key;
        }
    } else {
        qsort(cross, n, sizeof(R2dPScanCross_), r2d_p_cmp_cross_x);
    }
    return n;
}

static uint64_t r2d_p_scan_pass(const LnvR2dScanEdge_ *edges, uint32_t edge_count, double min_x, double max_x,
                                double min_y, double max_y, double s, LnvFillRule rule, LnvColor8 color,
                                R2dPScanCross_ *cross, uint32_t cross_cap, LnvParticleHome *out, uint32_t max,
                                uint32_t *out_written)
{
    uint64_t total = 0u;
    uint32_t written = 0u;
    uint32_t cursor = 0u;
    int64_t row = 0;
    double y;

    while ((y = min_y + ((double)row + 0.5) * s) < max_y) {
        uint32_t nc, k;
        int32_t winding = 0;

        while (cursor < edge_count && edges[cursor].ymax <= y) cursor++;
        if (cursor >= edge_count) break;
        if (edges[cursor].ymin > y) {
            /* Jump across empty vertical gaps between contours in O(1). */
            int64_t next_row = (int64_t)ceil((edges[cursor].ymin - min_y) / s - 0.5);
            row = next_row > row ? next_row : (row + 1);
            continue;
        }

        nc = r2d_p_scan_row(edges, edge_count, &cursor, y, cross, cross_cap);
        for (k = 0u; k + 1u < nc; ++k) {
            bool inside;
            winding += cross[k].dir;
            inside = (rule == LNV_FILL_EVEN_ODD) ? ((winding & 1) != 0) : (winding != 0);
            if (inside && cross[k + 1u].x > cross[k].x) {
                double xa = cross[k].x;
                double xb = cross[k + 1u].x;
                int64_t c0 = (int64_t)ceil((xa - min_x) / s - 0.5);
                int64_t c1 = (int64_t)floor((xb - min_x) / s - 0.5);
                if (c0 < 0) c0 = 0;
                while (c0 > 0 && min_x + ((double)(c0 - 1) + 0.5) * s >= xa) c0--;
                while (min_x + ((double)c0 + 0.5) * s < xa) c0++;
                while (c1 >= c0 && (min_x + ((double)c1 + 0.5) * s >= xb || min_x + ((double)c1 + 0.5) * s >= max_x)) c1--;
                if (c1 >= c0) {
                    uint64_t span = (uint64_t)(c1 - c0 + 1);
                    total += span;
                    if (out != NULL && written < max) {
                        int64_t c;
                        for (c = c0; c <= c1 && written < max; ++c) {
                            out[written].at.x = (float)(min_x + ((double)c + 0.5) * s);
                            out[written].at.y = (float)y;
                            out[written].color = color;
                            written++;
                        }
                    }
                }
            }
        }
        row++;
    }
    if (out_written != NULL) *out_written = written;
    return total;
}

LnvResult lnv_r2d_sample_flat_path_(const LnvR2dFlatPath_ *flat, LnvFillRule rule, float spacing, LnvColor8 color,
                                    LnvParticleHome *out, uint32_t max, uint32_t *out_count)
{
    LnvArena arena;
    LnvR2dScanEdge_ *edges;
    R2dPScanCross_ *cross;
    uint32_t max_edges = 0u, edge_count = 0u, ci, k;
    double min_x = INFINITY, min_y = INFINITY, max_x = -INFINITY, max_y = -INFINITY;
    double s;
    int iter;

    *out_count = 0u;
    if (flat == NULL || flat->contour_count == 0u || max == 0u) return LNV_OK;

    for (ci = 0u; ci < flat->contour_count; ++ci) {
        if (flat->contours[ci].count >= 2u) max_edges += flat->contours[ci].count;
    }
    if (max_edges == 0u) return LNV_OK;

    lnv_arena_init(&arena, lnv_default_allocator(), 16384u, 0u);
    edges = (LnvR2dScanEdge_ *)lnv_arena_alloc(&arena, (size_t)max_edges * sizeof(LnvR2dScanEdge_), LNV_R2D_ALIGNOF(LnvR2dScanEdge_));
    cross = (R2dPScanCross_ *)lnv_arena_alloc(&arena, (size_t)max_edges * sizeof(R2dPScanCross_), LNV_R2D_ALIGNOF(R2dPScanCross_));
    if (edges == NULL || cross == NULL) {
        lnv_arena_destroy(&arena);
        return LNV_ERR_OUT_OF_MEMORY;
    }

    for (ci = 0u; ci < flat->contour_count; ++ci) {
        uint32_t first = flat->contours[ci].first;
        uint32_t cnt = flat->contours[ci].count;
        if (cnt < 2u) continue;
        for (k = 0u; k < cnt; ++k) {
            uint32_t i0 = first + k;
            uint32_t i1 = first + (k + 1u == cnt ? 0u : k + 1u);
            double x0 = flat->points[i0][0], y0 = flat->points[i0][1];
            double x1 = flat->points[i1][0], y1 = flat->points[i1][1];
            if (!isfinite(x0) || !isfinite(y0) || !isfinite(x1) || !isfinite(y1)) {
                lnv_arena_destroy(&arena);
                return LNV_ERR_INVALID_ARGUMENT;
            }
            if (x0 < min_x) min_x = x0;
            if (x0 > max_x) max_x = x0;
            if (y0 < min_y) min_y = y0;
            if (y0 > max_y) max_y = y0;
            if (y0 == y1) continue;
            if (y0 < y1) {
                edges[edge_count].ymin = y0;
                edges[edge_count].ymax = y1;
                edges[edge_count].x_at_ymin = x0;
                edges[edge_count].inv_slope = (x1 - x0) / (y1 - y0);
                edges[edge_count].dir = 1;
            } else {
                edges[edge_count].ymin = y1;
                edges[edge_count].ymax = y0;
                edges[edge_count].x_at_ymin = x1;
                edges[edge_count].inv_slope = (x0 - x1) / (y0 - y1);
                edges[edge_count].dir = -1;
            }
            edge_count++;
        }
    }

    if (edge_count == 0u || !(max_x > min_x) || !(max_y > min_y) || !isfinite(max_x - min_x) || !isfinite(max_y - min_y)) {
        lnv_arena_destroy(&arena);
        return LNV_OK;
    }

    qsort(edges, edge_count, sizeof(LnvR2dScanEdge_), r2d_p_cmp_edge_ymin);
    s = spacing < 0.25f ? 0.25 : (double)spacing;

    /* For very tall bounding boxes (e.g., fuzzed giant shapes), estimate area with 64 rows first so we jump spacing cleanly. */
    if ((max_y - min_y) / s > 4096.0) {
        double pilot_step = (max_y - min_y) / 64.0;
        double est_area = 0.0;
        uint32_t r;
        for (r = 0u; r < 64u; ++r) {
            double y = min_y + ((double)r + 0.5) * pilot_step;
            uint32_t cur = 0u, nc = r2d_p_scan_row(edges, edge_count, &cur, y, cross, max_edges);
            int32_t w = 0;
            for (k = 0u; k + 1u < nc; ++k) {
                w += cross[k].dir;
                if (((rule == LNV_FILL_EVEN_ODD) ? ((w & 1) != 0) : (w != 0)) && cross[k + 1u].x > cross[k].x) {
                    est_area += (cross[k + 1u].x - cross[k].x) * pilot_step;
                }
            }
        }
        if (est_area > (double)max * s * s) {
            double est_s = sqrt(est_area / (double)max) * 0.85;
            if (est_s > s) s = est_s;
        }
    }

    for (iter = 0; iter < 32; ++iter) {
        uint32_t written = 0u;
        uint64_t total = r2d_p_scan_pass(edges, edge_count, min_x, max_x, min_y, max_y, s, rule, color,
                                         cross, max_edges, out, max, &written);
        if (total <= (uint64_t)max) {
            *out_count = written;
            lnv_arena_destroy(&arena);
            return LNV_OK;
        }
        {
            double scale = sqrt((double)total / (double)max) * 1.04;
            if (scale < 1.05) scale = 1.05;
            s *= scale;
        }
    }

    *out_count = 0u;
    lnv_arena_destroy(&arena);
    return LNV_OK;
}

LnvResult lnv_particle_homes_from_path(const LnvPathData *path, LnvFillRule rule, float spacing, LnvColor8 color,
                                       LnvParticleHome *out, uint32_t max, uint32_t *out_count)
{
    LnvArena arena;
    LnvR2dFlatPath_ flat;
    LnvMat3 id;
    uint32_t i;
    LnvResult res;

    if (out_count != NULL) *out_count = 0u;
    if (path == NULL || out_count == NULL || (max > 0u && out == NULL)) return LNV_ERR_INVALID_ARGUMENT;
    if (rule != LNV_FILL_NONZERO && rule != LNV_FILL_EVEN_ODD) return LNV_ERR_INVALID_ARGUMENT;
    if (!isfinite(spacing) || spacing < 0.0f) return LNV_ERR_INVALID_ARGUMENT;
    if (lnv_path_validate(path) != LNV_OK) return LNV_ERR_INVALID_ARGUMENT;
    for (i = 0u; i < path->point_count; ++i) {
        if (!isfinite(path->points[i].x) || !isfinite(path->points[i].y)) return LNV_ERR_INVALID_ARGUMENT;
    }
    if (path->verb_count == 0u || path->point_count == 0u || max == 0u) return LNV_OK;

    lnv_arena_init(&arena, lnv_default_allocator(), 16384u, 0u);
    id = lnv_mat3_identity();
    res = lnv_r2d_path_flatten_(&arena, path, &id, 0.1, &flat);
    if (res == LNV_OK) {
        res = lnv_r2d_sample_flat_path_(&flat, rule, spacing, color, out, max, out_count);
    }
    lnv_arena_destroy(&arena);
    return res;
}
