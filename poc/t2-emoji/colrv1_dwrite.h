/* PoC-T2: Scheme B - Windows DirectWrite / Direct2D (ID2D1DeviceContext7) COLRv1 rasterizer + WIC PNG writer.
 * Experimental PoC code -- must not be referenced or copied by src/.
 * SPDX-License-Identifier: MIT */

#ifndef POC_T2_COLRV1_DWRITE_H
#define POC_T2_COLRV1_DWRITE_H

#include "colrv1_ft.h"

#include <cstdint>
#include <string>
#include <vector>

struct PocDwContext;

struct PocDwInfo {
    bool has_factory8 = false;
    bool has_dc7 = false;
    int paint_feature_level = 0; /* 0=NONE, 1=COLR_V0, 2=COLR_V1 */
};

PocDwContext *poc_dw_create(const std::wstring &font_path, PocDwInfo &out_info);
void poc_dw_destroy(PocDwContext *ctx);

/* Render one glyph into a reusable WIC bitmap target of size `canvas_w x canvas_h`,
 * returning premultiplied RGBA8 pixels. */
bool poc_dw_render_color_glyph(PocDwContext *ctx,
                               uint32_t glyph_id,
                               float size_px,
                               int canvas_w,
                               int canvas_h,
                               float base_x,
                               float base_y,
                               PocRgbaImage &out_img,
                               uint32_t *out_dw_image_format = nullptr);

/* Render a batch of glyphs onto a single WIC atlas target in one BeginDraw/EndDraw + single Lock readback. */
bool poc_dw_render_batch_atlas(PocDwContext *ctx,
                               const std::vector<uint32_t> &glyph_ids,
                               float size_px,
                               int cell_w,
                               int cell_h,
                               int cols,
                               float base_x,
                               float base_y,
                               PocRgbaImage &out_atlas);

/* Save straight-alpha RGBA8 pixels to a PNG file using WIC. */
bool poc_save_rgba_png(const std::string &utf8_path,
                       int width,
                       int height,
                       const uint8_t *rgba_pixels);

#endif /* POC_T2_COLRV1_DWRITE_H */
