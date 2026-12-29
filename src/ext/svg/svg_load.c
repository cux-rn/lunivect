/*
 * Lunivect Ext::Svg - lnv_svg_load. In a file of its own: whoever only wants the data (svgc) needs no Render2D.
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/ext/svg.h"

LnvResult lnv_svg_load(LnvContext *ctx, const LnvSvgDesc *desc, LnvDrawing **out_drawing, LnvSvgReport *report)
{
    const LnvDrawingPart *parts[3];
    LnvDrawingDesc dd = lnv_drawing_desc_default();
    uint8_t *data = NULL;
    size_t size = 0u;
    LnvResult r;
    if (out_drawing == NULL) return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_svg_load: out_drawing is NULL");
    *out_drawing = NULL;
    r = lnv_svg_compile(ctx, desc, &data, &size, report);
    if (r != LNV_OK) return r;
    parts[0] = lnv_drawing_part_fills();
    parts[1] = lnv_drawing_part_strokes();
    parts[2] = lnv_drawing_part_masks();
    dd.data = data;
    dd.data_size = size;
    dd.parts = parts;
    dd.part_count = 3u;
    r = lnv_drawing_create(ctx, &dd, out_drawing);
    lnv_free(lnv_context_allocator(ctx), data, size, 4u);
    return r;
}
