/*
 * Lunivect Render2D - points of a grid inside of paths, as homes of particles (T6-FX-08, RFC-0051 §2).
 * SPDX-License-Identifier: MIT
 */
#include "particles_internal.h"

#include <stdlib.h>

typedef struct R2dPCross_ {   /* where an edge meets the row */
    double x;
    uint32_t edge;
} R2dPCross_;

static int r2d_p_cmp_edge(const void *a, const void *b)
{
    const LnvR2dScanEdge_ *ea = (const LnvR2dScanEdge_ *)a, *eb = (const LnvR2dScanEdge_ *)b;
    return (ea->y0 > eb->y0) - (ea->y0 < eb->y0);
}

static int r2d_p_cmp_cross(const void *a, const void *b)
{
    const R2dPCross_ *ca = (const R2dPCross_ *)a, *cb = (const R2dPCross_ *)b;
    return (ca->x > cb->x) - (ca->x < cb->x);
}

void lnv_r2d_scan_init_(LnvR2dScan_ *scan)
{
    memset(scan, 0, sizeof(*scan));
    lnv_arena_init(&scan->scratch, lnv_default_allocator(), 16384u, 0u);
    scan->x0 = scan->y0 = INFINITY;
    scan->x1 = scan->y1 = -INFINITY;
}

void lnv_r2d_scan_free_(LnvR2dScan_ *scan)
{
    lnv_free(lnv_default_allocator(), scan->edges, (size_t)scan->capacity * sizeof(*scan->edges), LNV_R2D_ALIGNOF(LnvR2dScanEdge_));
    lnv_arena_destroy(&scan->scratch);
}

/* Room for `more` edges. */
static bool r2d_p_reserve(LnvR2dScan_ *scan, uint32_t more)
{
    const uint64_t need = (uint64_t)scan->count + more;
    const uint64_t cap = need > (uint64_t)scan->capacity * 2u ? need : (uint64_t)scan->capacity * 2u;
    size_t bytes = 0u;
    void *p;
    if (need <= scan->capacity) return true;
    if (cap > UINT32_MAX || lnv_mul_overflow_size((size_t)cap, sizeof(*scan->edges), &bytes)) return false;
    p = lnv_realloc(lnv_default_allocator(), scan->edges, (size_t)scan->capacity * sizeof(*scan->edges), bytes, LNV_R2D_ALIGNOF(LnvR2dScanEdge_));
    if (p == NULL) return false;
    scan->edges = (LnvR2dScanEdge_ *)p;
    scan->capacity = (uint32_t)cap;
    return true;
}

LnvResult lnv_r2d_scan_add_(LnvR2dScan_ *scan, const LnvPathData *path, double dx, double dy)
{
    const LnvMat3 id = lnv_mat3_identity();
    LnvR2dFlatPath_ flat;
    uint32_t c, i;
    LnvResult r;
    lnv_arena_reset(&scan->scratch);
    r = lnv_r2d_path_flatten_(&scan->scratch, path, &id, 0.1, &flat);
    if (r != LNV_OK) return r;
    if (!r2d_p_reserve(scan, flat.point_count)) return LNV_ERR_OUT_OF_MEMORY;
    for (c = 0u; c < flat.contour_count; ++c) {
        const double (*pts)[2] = (const double (*)[2])flat.points + flat.contours[c].first;
        const uint32_t n = flat.contours[c].count;
        for (i = 0u; n >= 2u && i < n; ++i) {   /* the last one closes it */
            const double *a = pts[i], *b = pts[i + 1u == n ? 0u : i + 1u];
            const double *up = a[1] < b[1] ? a : b, *down = a[1] < b[1] ? b : a;
            LnvR2dScanEdge_ *e;
            scan->x0 = fmin(scan->x0, a[0] + dx);
            scan->y0 = fmin(scan->y0, a[1] + dy);
            scan->x1 = fmax(scan->x1, a[0] + dx);
            scan->y1 = fmax(scan->y1, a[1] + dy);
            if (!(up[1] + dy < down[1] + dy)) continue;
            e = &scan->edges[scan->count++];
            e->y0 = up[1] + dy;
            e->y1 = down[1] + dy;
            e->x0 = up[0] + dx;
            e->slope = (down[0] - up[0]) / (down[1] - up[1]);
            e->dir = up == a ? 1 : -1;
            scan->height += e->y1 - e->y0;
        }
    }
    return LNV_OK;
}

/* The first column (or row) whose middle is not before `x`; the first one of all begins at `from`. */
static uint32_t r2d_p_line(double x, double from, double s)
{
    const double k = ceil((x - from) / s - 0.5);
    return k > 0.0 ? (uint32_t)fmin(k, LNV_R2D_SCAN_MAX_LINES_) : 0u;
}

/* How many points of the grid are inside, added to `total`; one of `every` is written, as long as there is room. */
static uint64_t r2d_p_scan(const LnvR2dScan_ *scan, const LnvR2dScanPart_ *part, double s, LnvFillRule rule, R2dPCross_ *cross,
                           uint64_t total, uint64_t every, LnvParticleHome *out, uint32_t max, uint32_t *io_written)
{
    const LnvR2dScanEdge_ *edges = scan->edges + part->first;
    const uint32_t rows = r2d_p_line(scan->y1, scan->y0, s);
    uint32_t row, i, next = 0u, n = 0u;
    for (row = 0u; row < rows; ++row) {
        const double y = scan->y0 + ((double)row + 0.5) * s;
        uint32_t kept = 0u;
        int32_t winding = 0;
        for (; next < part->count && edges[next].y0 <= y; ++next) cross[n++].edge = next;
        for (i = 0u; i < n; ++i) {
            const LnvR2dScanEdge_ *e = &edges[cross[i].edge];
            if (e->y1 <= y) continue;
            cross[kept].edge = cross[i].edge;
            cross[kept++].x = e->x0 + (y - e->y0) * e->slope;
        }
        n = kept;
        if (n > 1u) qsort(cross, n, sizeof(*cross), r2d_p_cmp_cross);
        for (i = 0u; i + 1u < n; ++i) {
            uint32_t a, b;
            uint64_t k;
            winding += edges[cross[i].edge].dir;
            if (rule == LNV_FILL_EVEN_ODD ? (winding & 1) == 0 : winding == 0) continue;
            a = r2d_p_line(cross[i].x, scan->x0, s);
            b = r2d_p_line(cross[i + 1u].x, scan->x0, s);
            if (a >= b) continue;
            /* From one that is taken to the next: there can be 2^32 of them. */
            for (k = (every - total % every) % every; k < b - a && *io_written < max; k += every) {
                LnvParticleHome *h = &out[(*io_written)++];
                h->at = lnv_vec2((float)(scan->x0 + ((double)(a + k) + 0.5) * s), (float)y);
                h->color = part->color;
            }
            total += b - a;
        }
    }
    return total;
}

LnvResult lnv_r2d_scan_homes_(LnvR2dScan_ *scan, const LnvR2dScanPart_ *parts, uint32_t part_count, LnvFillRule rule, float spacing,
                              LnvParticleHome *out, uint32_t max, uint32_t *out_count)
{
    const double side = fmax(scan->x1 - scan->x0, scan->y1 - scan->y0);
    double s = fmax(fmax(spacing, 0.25), fmax(side / LNV_R2D_SCAN_MAX_LINES_, scan->height / LNV_R2D_SCAN_MAX_MET_)), before = s;
    uint64_t had = 0u, every = 1u;
    R2dPCross_ *cross;
    uint32_t i;
    if (scan->count == 0u || max == 0u) return LNV_OK;
    lnv_arena_reset(&scan->scratch);
    cross = (R2dPCross_ *)lnv_arena_alloc(&scan->scratch, (size_t)scan->count * sizeof(*cross), LNV_R2D_ALIGNOF(R2dPCross_));
    if (cross == NULL) return LNV_ERR_OUT_OF_MEMORY;
    for (i = 0u; i < part_count; ++i) qsort(scan->edges + parts[i].first, parts[i].count, sizeof(*scan->edges), r2d_p_cmp_edge);
    for (;;) {   /* no row is left as soon as `s` is twice the height */
        uint32_t written = 0u;
        uint64_t total = 0u;
        for (i = 0u; i < part_count; ++i) total = r2d_p_scan(scan, &parts[i], s, rule, cross, total, every, out, max, &written);
        if (every == 1u && lnv_r2d_scan_misses_(had, total, max)) {
            s = before;
            every = (had + max - 1u) / max;
            continue;
        }
        if (total <= max || every > 1u) {
            *out_count = written;
            return LNV_OK;
        }
        had = total;
        before = s;
        s *= fmax(1.05, sqrt((double)total / (double)max) * 1.04);
    }
}

LnvResult lnv_particle_homes_from_path(const LnvPathData *path, LnvFillRule rule, float spacing, LnvColor8 color,
                                       LnvParticleHome *out, uint32_t max, uint32_t *out_count)
{
    LnvR2dScan_ scan;
    LnvR2dScanPart_ all;
    LnvResult r;
    uint32_t i;
    if (out_count != NULL) *out_count = 0u;
    if (path == NULL || out_count == NULL || (max > 0u && out == NULL) || (rule != LNV_FILL_NONZERO && rule != LNV_FILL_EVEN_ODD) ||
        !isfinite(spacing) || spacing < 0.0f || lnv_path_validate(path) != LNV_OK) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    for (i = 0u; i < path->point_count; ++i) {
        if (!isfinite(path->points[i].x) || !isfinite(path->points[i].y)) return LNV_ERR_INVALID_ARGUMENT;
    }
    lnv_r2d_scan_init_(&scan);
    r = lnv_r2d_scan_add_(&scan, path, 0.0, 0.0);
    all.first = 0u;
    all.count = scan.count;
    all.color = color;
    if (r == LNV_OK) r = lnv_r2d_scan_homes_(&scan, &all, 1u, rule, spacing, out, max, out_count);
    lnv_r2d_scan_free_(&scan);
    return r;
}
