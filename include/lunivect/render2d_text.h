/*
 * Lunivect Render2D + Text - glyph and text layout drawing (T2-R2D-03, RFC-0008 §8).
 * SPDX-License-Identifier: MIT
 *
 * Compiled and installed only when both Lunivect::Render2D and Lunivect::Text are enabled.
 * Text itself does not depend on Render2D or GPU.
 *
 * @stability stable
 */
#ifndef LUNIVECT_RENDER2D_TEXT_H
#define LUNIVECT_RENDER2D_TEXT_H

#include "lunivect/render2d.h"
#include "lunivect/render2d_particles.h"
#include "lunivect/text.h"

LNV_EXTERN_C_BEGIN

/**
 * Draw every positioned glyph run and decoration rectangle of `layout` at `origin` (DIP, in the
 * canvas's current transform). The layout's engine must belong to the same LnvContext as the
 * canvas's Render2D (otherwise records LNV_ERR_INVALID_ARGUMENT and draws nothing).
 * @return void (errors recorded on canvas).
 * @ownership Borrows `layout` for the call.
 * @thread owner thread
 * @stability stable
 */
LNV_API void lnv_canvas_draw_text_layout(LnvCanvas *canvas, const LnvTextLayout *layout, LnvVec2 origin);

/**
 * Draw a single positioned glyph run at `origin` (DIP, in the canvas's current transform), using
 * `engine` to rasterize or extract outlines for uncached glyphs. `engine` must belong to the same
 * LnvContext as the canvas's Render2D, and `run->face` must belong to a collection of `engine`
 * (otherwise records LNV_ERR_INVALID_ARGUMENT and draws nothing).
 * @return void (errors recorded on canvas).
 * @ownership Borrows `engine` and `run` (and its glyph/position arrays) for the call.
 * @thread owner thread
 * @stability stable
 */
LNV_API void lnv_canvas_draw_glyph_run(LnvCanvas *canvas, LnvTextEngine *engine, const LnvGlyphRun *run,
                                       LnvVec2 origin);

/**
 * Draw the decorations of `layout` as lnv_canvas_draw_text_layout does, without the text: for a
 * widget that draws the glyph runs itself. `color` with alpha 0: the colours of the layout.
 * @return void (errors recorded on canvas).
 * @ownership Borrows `layout` for the call.
 * @thread same thread as the canvas
 * @stability experimental
 */
LNV_API void lnv_canvas_draw_text_decorations(LnvCanvas *canvas, const LnvTextLayout *layout,
                                              LnvVec2 origin, LnvColor8 color);

/** What to do with a piece of text. Set to "as it is" before each call. @stability experimental */
typedef struct LnvGlyphChange {
    LnvVec2 offset;                  /* DIP */
    LnvVec2 scale;                   /* about the centre of the box; 1, 1 */
    float rotation;                  /* radians, about the centre of the box */
    float opacity;                   /* 0..1 */
} LnvGlyphChange;

/**
 * Called while drawing, once per piece, in reading order. It must not allocate memory or use the canvas. A piece with a number that
 * is not finite is not drawn.
 * @stability experimental
 */
typedef void (*LnvGlyphChangeFn)(void *user, const LnvGlyphPiece *piece, LnvGlyphChange *io_change);

/**
 * Paints `area`, or as much of it as shall be seen; the letters are cut out of that. (0, 0) is the layout origin. It pops what it
 * pushes, and draws no text of its own.
 * @thread the thread that draws
 * @stability experimental
 */
typedef void (*LnvTextPaintFn)(void *user, LnvCanvas *canvas, LnvRect area);

/** How to draw a text layout. @stability experimental */
typedef struct LnvTextDrawDesc {
    uint32_t size;                   /* = sizeof(LnvTextDrawDesc) */
    const LnvPaint *fill;            /* one paint for the whole text, (0, 0) is the layout origin; NULL: the colours of the layout.
                                      * Emoji and decorations that were given a colour keep theirs */
    LnvTextPaintFn paint;            /* instead of `fill`, for a picture, a pattern, several gradients; NULL: none */
    const LnvPaint *outline;         /* under all letters; NULL: none. Letters that are not opaque show it through. Emoji have none */
    float outline_width;             /* DIP, outside the letters; 0: none */
    LnvGlyphChangeFn change;         /* NULL: none. Decorations follow offset and opacity only, a space goes with the piece at its left */
    void *user;                      /* of both functions */
} LnvTextDrawDesc;

/** The colours of the layout, no outline, nothing changed. @return Value. @ownership Value return. @thread any-thread
 * @stability experimental */
LNV_INLINE LnvTextDrawDesc lnv_text_draw_desc_default(void)
{
    LnvTextDrawDesc d;
    d.size = (uint32_t)sizeof(LnvTextDrawDesc);
    d.fill = NULL;
    d.paint = NULL;
    d.outline = NULL;
    d.outline_width = 0.0f;
    d.change = NULL;
    d.user = NULL;
    return d;
}

/**
 * lnv_canvas_draw_text_layout with a gradient or an image instead of colours, an outline, and pieces that move by themselves
 * (RFC-0048 §2). A paint that is not one colour takes two layers. `desc` NULL: as lnv_canvas_draw_text_layout.
 * An `outline_width` that is negative or not finite is LNV_ERR_INVALID_ARGUMENT, and nothing is drawn.
 * @return void (errors recorded on canvas).
 * @ownership Borrows its arguments for the call.
 * @thread owner thread
 * @stability experimental
 */
LNV_API void lnv_canvas_draw_text_layout_ex(LnvCanvas *canvas, const LnvTextLayout *layout, LnvVec2 origin,
                                            const LnvTextDrawDesc *desc);

/**
 * Sample grid-aligned particle homes from the glyph outlines of `layout` shifted by `origin` (RFC-0051 §2).
 * Each home takes its run's colour; colour/emoji glyphs are omitted. Automatically widens `spacing`
 * (clamped >= 0.25 DIP) if more than `max` points fit, as lnv_particle_homes_from_path does. Where letters of different colours overlap
 * there is a home for each of them.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED (as lnv_particle_homes_from_path), or LNV_ERR_OUT_OF_MEMORY.
 * @ownership Borrows `engine` and `layout`; writes into caller-owned `out`.
 * @thread owner thread of `engine`
 * @stability experimental
 */
LNV_API LnvResult lnv_particle_homes_from_text(LnvTextEngine *engine, const LnvTextLayout *layout, LnvVec2 origin,
                                               float spacing, LnvParticleHome *out, uint32_t max, uint32_t *out_count);

LNV_EXTERN_C_END

#endif /* LUNIVECT_RENDER2D_TEXT_H */
