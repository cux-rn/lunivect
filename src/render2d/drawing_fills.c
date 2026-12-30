/*
 * Lunivect Render2D - the part of drawings with shapes that are filled with a stretched radial gradient (RFC-0056 §2): it brings in
 * the shader of styled fills.
 * SPDX-License-Identifier: MIT
 */
#include "drawing_internal.h"

static void lnvd_fill_shape_(LnvCanvas *c, const LnvDrawingShape_ *s)
{
    LnvCanvasPaint p = lnvd_canvas_paint_(s);
    lnv_canvas_fill_shape(c, &s->shape, &p);
}

static const LnvDrawingPart k_lnvd_fills_ = {LNV_LNVD_NEEDS_FILLS, lnvd_fill_shape_, NULL, NULL};

const LnvDrawingPart *lnv_drawing_part_fills(void) { return &k_lnvd_fills_; }
