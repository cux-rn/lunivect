/*
 * lnv_canvas_draw_text_layout_ex with what only the widgets of Lunivect::UI need.
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_RENDER2D_TEXT_DRAW_EX_H
#define LUNIVECT_RENDER2D_TEXT_DRAW_EX_H

#include "lunivect/render2d_text.h"

LNV_EXTERN_C_BEGIN

#define LNV_R2D_TEXT_OUTLINE 1u
#define LNV_R2D_TEXT_FILL 2u
#define LNV_R2D_TEXT_ALL 3u

typedef struct LnvR2dTextDraw_ {
    uint32_t parts;                  /* LNV_R2D_TEXT_*: outlines belong under all letters, also under those of another call */
    const LnvCanvasPaint *fill;      /* these as in LnvTextDrawDesc */
    const LnvCanvasPaint *outline;
    float outline_width;
    void (*paint)(LnvCanvas *canvas, LnvRect rect, const LnvCanvasPaint *paint);   /* fills `rect`; whoever has only the kinds of
                                      * LnvPaint does not need the shaders of lnv_canvas_fill_shape */
    LnvGlyphChangeFn change;
    void *user;
    LnvColor8 decoration_color;      /* of all decorations; a = 0: they have their own, or that of the text */
    float (*line_dx)(const void *user, uint32_t line);   /* moves each line by itself; NULL: none */
    const void *line_user;
} LnvR2dTextDraw_;

/* For an outline and letters that are half visible, or blended: the outline must not be seen through the letters over it. True: pop
 * after them. False if there is no need. */
bool lnv_r2d_text_push_group_(LnvCanvas *canvas, LnvRect bounds);

void lnv_r2d_draw_text_ex_(LnvCanvas *canvas, const LnvTextLayout *layout, LnvVec2 origin, const LnvR2dTextDraw_ *draw);

LNV_EXTERN_C_END

#endif /* LUNIVECT_RENDER2D_TEXT_DRAW_EX_H */
