/* PoC-T2: Scheme A - FreeType COLRv1 paint-tree traversal + CPU rasterizer.
 * Experimental PoC code -- must not be referenced or copied by src/.
 * SPDX-License-Identifier: MIT */

#ifndef POC_T2_COLRV1_FT_H
#define POC_T2_COLRV1_FT_H

#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_COLOR_H

#include <cstdint>
#include <string>
#include <vector>

struct PocColrAuditStats {
    uint32_t total_glyphs = 0;
    uint32_t colr_v1_glyphs = 0;
    uint32_t colr_v0_only_glyphs = 0;
    uint32_t clipbox_glyphs = 0;
    uint32_t max_depth = 0;
    uint32_t max_layers_in_glyph = 0;
    uint32_t max_stops = 0;
    uint32_t format_counts[FT_COLR_PAINT_FORMAT_MAX + 1] = {};
    uint32_t unsupported_format_count = 0;
    uint32_t composite_mode_counts[FT_COLR_COMPOSITE_MAX] = {};
    uint32_t extend_counts[3] = {};
    uint32_t non_src_over_glyphs = 0;
    uint32_t sweep_glyphs = 0;
    uint32_t skew_glyphs = 0;
    std::vector<uint32_t> sample_composite_gids;
    std::vector<uint32_t> sample_sweep_gids;
    std::vector<uint32_t> sample_skew_gids;
    uint32_t max_layers_gid = 0;
};

struct PocRgbaImage {
    int width = 0;
    int height = 0;
    /* Premultiplied RGBA8 (4 bytes per pixel, top-down). */
    std::vector<uint8_t> pixels;
};

/* Audit every glyph in `face` for COLRv1 paint-tree feature usage. */
void poc_ft_audit_colr(FT_Face face, PocColrAuditStats &out_stats);

/* Rasterize a single COLRv1 (or COLRv0 fallback) glyph into `out_img` (premultiplied RGBA8)
 * on a canvas of size `canvas_w x canvas_h` with pen baseline at `(base_x, base_y)` (y-down). */
bool poc_ft_render_color_glyph(FT_Library ft_lib,
                               FT_Face face,
                               uint32_t glyph_id,
                               float size_px,
                               int canvas_w,
                               int canvas_h,
                               float base_x,
                               float base_y,
                               PocRgbaImage &out_img,
                               bool *out_used_v1 = nullptr);

#endif /* POC_T2_COLRV1_FT_H */
