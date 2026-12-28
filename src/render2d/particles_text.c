/*
 * Lunivect Render2D + Text - sampling particle homes from a LnvTextLayout (T6-FX-08, RFC-0051 §2).
 * SPDX-License-Identifier: MIT
 */
#include "particles_internal.h"
#include "lunivect/render2d_text.h"

typedef struct R2dPTextRunEdges_ {
    uint32_t first;
    uint32_t count;
    LnvColor8 color;
} R2dPTextRunEdges_;

LnvResult lnv_particle_homes_from_text(LnvTextEngine *engine, const LnvTextLayout *layout, LnvVec2 origin,
                                       float spacing, LnvParticleHome *out, uint32_t max, uint32_t *out_count)
{
    const LnvAllocator *alloc;
    LnvArena flat_arena, scratch;
    LnvR2dScanEdge_ *edges = NULL;
    R2dPTextRunEdges_ *runs = NULL;
    uint32_t edge_count = 0u, edge_cap = 0u, run_total, run_kept = 0u, ri, gi, ci, k;
    double min_x = INFINITY, min_y = INFINITY, max_x = -INFINITY, max_y = -INFINITY;
    double s;
    LnvMat3 id;
    int iter;
    LnvResult res = LNV_OK;

    if (out_count != NULL) *out_count = 0u;
    if (engine == NULL || layout == NULL || out_count == NULL || (max > 0u && out == NULL)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (!isfinite(origin.x) || !isfinite(origin.y) || !isfinite(spacing) || spacing < 0.0f) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (max == 0u) return LNV_OK;

    run_total = lnv_text_layout_run_count(layout);
    if (run_total == 0u) return LNV_OK;

    alloc = lnv_default_allocator();
    runs = (R2dPTextRunEdges_ *)lnv_alloc(alloc, (size_t)run_total * sizeof(R2dPTextRunEdges_),
                                          LNV_R2D_ALIGNOF(R2dPTextRunEdges_));
    if (runs == NULL) return LNV_ERR_OUT_OF_MEMORY;

    lnv_arena_init(&flat_arena, alloc, 16384u, 0u);
    lnv_arena_init(&scratch, alloc, 16384u, 0u);
    id = lnv_mat3_identity();

    for (ri = 0u; ri < run_total && res == LNV_OK; ++ri) {
        LnvGlyphRun run;
        uint32_t start_edge = edge_count;
        if (!lnv_text_layout_run(layout, ri, &run) || run.face == NULL || run.glyph_count == 0u) continue;
        /* Omit colour/emoji runs (RFC-0051 §2). */
        if (lnv_font_face_has_color(run.face)) continue;

        for (gi = 0u; gi < run.glyph_count && res == LNV_OK; ++gi) {
            LnvPathData path;
            LnvR2dFlatPath_ flat;
            double ox = (double)origin.x + (double)run.positions[gi].x;
            double oy = (double)origin.y + (double)run.positions[gi].y;
            LnvResult gr = lnv_text_glyph_outline(engine, run.face, run.glyphs[gi], run.size, run.synthesis, &path);
            if (gr == LNV_ERR_NOT_FOUND || gr == LNV_ERR_INVALID_DATA) continue;
            if (gr != LNV_OK) {
                res = gr;
                break;
            }
            if (path.verb_count == 0u || path.point_count == 0u) continue;

            lnv_arena_reset(&flat_arena);
            gr = lnv_r2d_path_flatten_(&flat_arena, &path, &id, 0.1, &flat);
            if (gr != LNV_OK) {
                res = gr;
                break;
            }
            for (ci = 0u; ci < flat.contour_count && res == LNV_OK; ++ci) {
                uint32_t first = flat.contours[ci].first;
                uint32_t cnt = flat.contours[ci].count;
                if (cnt < 2u) continue;
                for (k = 0u; k < cnt; ++k) {
                    uint32_t i0 = first + k;
                    uint32_t i1 = first + (k + 1u == cnt ? 0u : k + 1u);
                    double x0 = flat.points[i0][0] + ox, y0 = flat.points[i0][1] + oy;
                    double x1 = flat.points[i1][0] + ox, y1 = flat.points[i1][1] + oy;
                    if (!isfinite(x0) || !isfinite(y0) || !isfinite(x1) || !isfinite(y1)) continue;
                    if (x0 < min_x) min_x = x0;
                    if (x0 > max_x) max_x = x0;
                    if (y0 < min_y) min_y = y0;
                    if (y0 > max_y) max_y = y0;
                    if (y0 == y1) continue;
                    if (edge_count == edge_cap) {
                        uint32_t nc = edge_cap == 0u ? 256u : edge_cap * 2u;
                        size_t ob = (size_t)edge_cap * sizeof(LnvR2dScanEdge_);
                        size_t nb = 0u;
                        LnvR2dScanEdge_ *ne;
                        if (nc < edge_cap || lnv_mul_overflow_size((size_t)nc, sizeof(LnvR2dScanEdge_), &nb)) {
                            res = LNV_ERR_OUT_OF_MEMORY;
                            break;
                        }
                        ne = (LnvR2dScanEdge_ *)lnv_realloc(alloc, edges, ob, nb, LNV_R2D_ALIGNOF(LnvR2dScanEdge_));
                        if (ne == NULL) {
                            res = LNV_ERR_OUT_OF_MEMORY;
                            break;
                        }
                        edges = ne;
                        edge_cap = nc;
                    }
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
        }
        if (edge_count > start_edge) {
            lnv_r2d_sort_scan_edges_(edges + start_edge, edge_count - start_edge);
            runs[run_kept].first = start_edge;
            runs[run_kept].count = edge_count - start_edge;
            runs[run_kept].color = run.color;
            run_kept++;
        }
    }

    if (res == LNV_OK && run_kept > 0u && max_x > min_x && max_y > min_y) {
        s = spacing < 0.25f ? 0.25 : (double)spacing;
        for (iter = 0; iter < 32; ++iter) {
            uint64_t total = 0u;
            uint32_t written = 0u;
            for (ri = 0u; ri < run_kept; ++ri) {
                lnv_arena_reset(&scratch);
                total += lnv_r2d_scan_edges_(edges + runs[ri].first, runs[ri].count, min_x, max_x, min_y, max_y, s,
                                             LNV_FILL_NONZERO, runs[ri].color, out, max, &written, &scratch);
            }
            if (total <= (uint64_t)max) {
                *out_count = written;
                break;
            }
            {
                double scale = sqrt((double)total / (double)max) * 1.04;
                if (scale < 1.05) scale = 1.05;
                s *= scale;
            }
        }
    }

    lnv_arena_destroy(&scratch);
    lnv_arena_destroy(&flat_arena);
    if (edges != NULL) lnv_free(alloc, edges, (size_t)edge_cap * sizeof(LnvR2dScanEdge_), LNV_R2D_ALIGNOF(LnvR2dScanEdge_));
    lnv_free(alloc, runs, (size_t)run_total * sizeof(R2dPTextRunEdges_), LNV_R2D_ALIGNOF(R2dPTextRunEdges_));
    return res;
}
