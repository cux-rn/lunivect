/*
 * Lunivect Render2D - an image whose content is a drawing (RFC-0056 §2.2). canvas.c draws it and atlas.c lets it go through the
 * functions in LnvDrawing::ops.
 * SPDX-License-Identifier: MIT
 */
#include "render2d_internal.h"

#include <math.h>

static uint32_t r2d_drawing_side(float v)   /* a side is at most 1048576 */
{
    return v < 1.0f ? 1u : (uint32_t)(v + 0.5f);
}

LnvResult lnv_render2d_image_from_drawing(LnvRender2D *r, LnvDrawing *drawing, LnvRender2DImage *out_image)
{
    LnvR2dImageRec_ *rec;
    void *payload = NULL;
    uint64_t id = 0u;
    LnvResult res;
    if (out_image != NULL) out_image->id = 0u;
    if (r == NULL || drawing == NULL || out_image == NULL) return lnv_r2d_fail_(r, LNV_ERR_INVALID_ARGUMENT, "lnv_render2d_image_from_drawing: NULL argument");
    res = lnv_handle_table_create(&r->images, &id, &payload);
    if (res != LNV_OK) return lnv_r2d_fail_(r, res, "lnv_render2d_image_from_drawing: no place for another image");
    rec = (LnvR2dImageRec_ *)payload;
    rec->width = r2d_drawing_side(drawing->size.x);
    rec->height = r2d_drawing_side(drawing->size.y);
    rec->drawing = drawing;
    drawing->ops->retain(drawing);
    out_image->id = id;
    return LNV_OK;
}
