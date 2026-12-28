/*
 * Lunivect Render2D + Text - the letters of a layout as homes of particles (T6-FX-08, RFC-0051 §2).
 * SPDX-License-Identifier: MIT
 */
#include "particles_internal.h"
#include "lunivect/render2d_text.h"

LnvResult lnv_particle_homes_from_text(LnvTextEngine *engine, const LnvTextLayout *layout, LnvVec2 origin,
                                       float spacing, LnvParticleHome *out, uint32_t max, uint32_t *out_count)
{
    const LnvAllocator *alloc = lnv_default_allocator();
    LnvR2dScan_ scan;
    LnvR2dScanPart_ *parts;
    uint32_t runs, used = 0u, i, g;
    LnvResult r = LNV_OK;
    if (out_count != NULL) *out_count = 0u;
    if (engine == NULL || layout == NULL || out_count == NULL || (max > 0u && out == NULL) || !isfinite(origin.x) ||
        !isfinite(origin.y) || !isfinite(spacing) || spacing < 0.0f) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    runs = lnv_text_layout_run_count(layout);
    if (max == 0u || runs == 0u) return LNV_OK;
    parts = (LnvR2dScanPart_ *)lnv_alloc(alloc, (size_t)runs * sizeof(*parts), LNV_R2D_ALIGNOF(LnvR2dScanPart_));
    if (parts == NULL) return LNV_ERR_OUT_OF_MEMORY;
    lnv_r2d_scan_init_(&scan);
    for (i = 0u; i < runs && r == LNV_OK; ++i) {
        LnvR2dScanPart_ *part = &parts[used];
        LnvGlyphRun run;
        if (!lnv_text_layout_run(layout, i, &run) || run.face == NULL || lnv_font_face_has_color(run.face)) continue;
        part->first = scan.count;
        part->color = run.color;
        for (g = 0u; g < run.glyph_count && r == LNV_OK; ++g) {
            LnvPathData path;
            r = lnv_text_glyph_outline(engine, run.face, run.glyphs[g], run.size, run.synthesis, &path);
            if (r == LNV_ERR_NOT_FOUND || r == LNV_ERR_INVALID_DATA) r = LNV_OK;   /* this one has no outline */
            else if (r == LNV_OK) {
                r = lnv_r2d_scan_add_(&scan, &path, (double)origin.x + run.positions[g].x, (double)origin.y + run.positions[g].y);
            }
        }
        part->count = scan.count - part->first;
        if (part->count > 0u) used++;
    }
    if (r == LNV_OK) r = lnv_r2d_scan_homes_(&scan, parts, used, LNV_FILL_NONZERO, spacing, out, max, out_count);
    lnv_r2d_scan_free_(&scan);
    lnv_free(alloc, parts, (size_t)runs * sizeof(*parts), LNV_R2D_ALIGNOF(LnvR2dScanPart_));
    return r;
}
