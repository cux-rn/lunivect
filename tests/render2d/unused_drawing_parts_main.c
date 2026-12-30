/*
 * A program that draws a drawing which needs none of the parts (RFC-0056 section 2). drawing.unused_parts looks into its link map:
 * the shaders for dashes and the layers that are blended must not be in it. With LNV_TEST_USE_ALL_PARTS it names the parts, which
 * proves that the check can see them; with LNV_TEST_USE_FILLS only the one that most pictures need, which must not bring in the shader
 * for dashes (drawing.unused_strokes). Nobody runs these programs.
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/drawing.h"

int main(int argc, char **argv)
{
    LnvDrawingDesc desc = lnv_drawing_desc_default();
    LnvDrawing *drawing = NULL;
    LnvRender2D *r2d = NULL;
    LnvCanvas *c = NULL;
    int r = lnv_version() == 0u; /* the check looks for it, to know that it reads the right map */
    LNV_UNUSED(argv);
#if defined(LNV_TEST_USE_ALL_PARTS)
    const LnvDrawingPart *parts[3];
    parts[0] = lnv_drawing_part_fills();
    parts[1] = lnv_drawing_part_strokes();
    parts[2] = lnv_drawing_part_masks();
    desc.parts = parts;
    desc.part_count = 3u;
#elif defined(LNV_TEST_USE_FILLS)
    const LnvDrawingPart *parts[1];
    parts[0] = lnv_drawing_part_fills();
    desc.parts = parts;
    desc.part_count = 1u;
#endif
    r += (int)lnv_render2d_create(NULL, NULL, &r2d);
    r += (int)lnv_render2d_begin(r2d, NULL, &c);
    r += (int)lnv_drawing_create(NULL, &desc, &drawing);
    lnv_canvas_draw_drawing(c, drawing, lnv_rect(0.0f, 0.0f, (float)argc, 1.0f), NULL);
    r += (int)lnv_render2d_end(r2d, c, NULL);
    lnv_drawing_release(drawing);
    lnv_render2d_destroy(r2d);
    return r;
}
