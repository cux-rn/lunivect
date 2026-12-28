/*
 * Lunivect Render2D - the part of drawings with dashes and stretched radial gradients (RFC-0056 §2): it brings in fx.c with its
 * shaders.
 * SPDX-License-Identifier: MIT
 */
#include "drawing_internal.h"

static LnvCanvasPaint lnvd_canvas_paint_(const LnvDrawingShape_ *s)
{
    LnvCanvasPaint p = lnv_canvas_paint_from(*s->paint);
    p.flags = LNV_CANVAS_PAINT_NO_DITHER;   /* as the other gradients of a drawing */
    if (s->paint_transform != NULL) p.transform = *s->paint_transform;
    return p;
}

static void lnvd_fill_shape_(LnvCanvas *c, const LnvDrawingShape_ *s)
{
    LnvCanvasPaint p = lnvd_canvas_paint_(s);
    lnv_canvas_fill_shape(c, &s->shape, &p);
}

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

static const LnvDrawingPart k_lnvd_shapes_ = {LNV_LNVD_NEEDS_SHAPES, lnvd_fill_shape_, lnvd_stroke_shape_, NULL};

const LnvDrawingPart *lnv_drawing_part_shapes(void) { return &k_lnvd_shapes_; }
