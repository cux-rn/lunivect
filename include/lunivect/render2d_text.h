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

LNV_EXTERN_C_END

#endif /* LUNIVECT_RENDER2D_TEXT_H */
