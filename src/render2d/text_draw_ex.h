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

/* How the letters of a run are drawn if it is not as in every text. */
typedef struct LnvR2dGlyphHow_ {
    float scale;       /* > 0: the pictures of the letters are made for so many pixels per DIP, not hinted, and scaled from there */
    float spread;      /* > 0: outlines instead of letters, DIP to both sides of the edge, made by the two below */
    /* Its picture, in the memory of the frame. `shift`: pixels to the right. */
    LnvResult (*picture)(LnvRender2D *r, LnvTextEngine *engine, const LnvGlyphRun *run, uint32_t glyph, float size_px, float shift,
                         float spread_px, LnvGlyphBitmap *out);
    /* Draws that of glyph `i` without one: it would be too large, or there is no room for it. */
    LnvResult (*path)(LnvCanvas *canvas, LnvTextEngine *engine, const LnvGlyphRun *run, uint32_t i, LnvVec2 origin, float spread);
} LnvR2dGlyphHow_;

/* glyph.c: what lnv_canvas_draw_glyph_run does after it has looked at its arguments. `how` NULL: as every text. */
void lnv_r2d_draw_glyphs_(LnvCanvas *canvas, LnvTextEngine *engine, const LnvGlyphRun *run, LnvVec2 origin, const LnvR2dGlyphHow_ *how);

/* For an outline and letters that are half visible, or blended: the outline must not be seen through the letters over it. True: pop
 * after them. False if there is no need. */
bool lnv_r2d_text_push_group_(LnvCanvas *canvas, LnvRect bounds);

void lnv_r2d_draw_text_ex_(LnvCanvas *canvas, const LnvTextLayout *layout, LnvVec2 origin, const LnvR2dTextDraw_ *draw);

LNV_EXTERN_C_END

#endif /* LUNIVECT_RENDER2D_TEXT_DRAW_EX_H */
