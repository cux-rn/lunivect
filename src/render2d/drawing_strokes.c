/*
 * Lunivect Render2D - the part of drawings with dashed lines, and with lines in a stretched radial gradient (RFC-0056 §2): it brings
 * in the shader of styled strokes, which is the largest of all.
 * SPDX-License-Identifier: MIT
 */
#include "drawing_internal.h"

static void lnvd_stroke_shape_(LnvCanvas *c, const LnvDrawingShape_ *s, const LnvStroke *stroke, const float *dashes, uint32_t dash_count, float offset)
{
    LnvCanvasPaint p = lnvd_canvas_paint_(s);
    LnvCanvasStroke line = lnv_canvas_stroke_default(stroke->width);
    line.stroke = *stroke;
    line.dashes = dashes;
    line.dash_count = dash_count;
    line.dash_offset = offset;
    lnv_canvas_stroke_shape(c, &s->shape, &line, &p);
}

static const LnvDrawingPart k_lnvd_strokes_ = {LNV_LNVD_NEEDS_STROKES, NULL, lnvd_stroke_shape_, NULL};

const LnvDrawingPart *lnv_drawing_part_strokes(void) { return &k_lnvd_strokes_; }
