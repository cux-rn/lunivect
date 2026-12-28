/*
 * Lunivect Render2D - what Render2D and UI know of a drawing without being linked with the code that plays it (RFC-0056 §2.2, §6).
 * Only lnv_drawing_create brings that code into a program, and it leaves the way to it in the drawing.
 * SPDX-License-Identifier: MIT
 */
#ifndef LNV_RENDER2D_DRAWING_OPS_H
#define LNV_RENDER2D_DRAWING_OPS_H

#include "lunivect/drawing.h"

typedef struct LnvDrawingOps_ {
    void (*retain)(LnvDrawing *d);
    void (*release)(LnvDrawing *d);
    void (*draw)(LnvCanvas *c, const LnvDrawing *d, LnvRect dst, const LnvDrawingDrawDesc *desc);
} LnvDrawingOps_;

struct LnvDrawing {
    const LnvDrawingOps_ *ops;
    LnvVec2 size;
    bool uses_current;
    /* drawing_internal.h: more behind it */
};

/* What `currentColor` is in the drawings that lnv_canvas_draw_image draws. Returns what it was; lnv_render2d_begin makes it black. */
LnvColor8 lnv_r2d_canvas_set_current_(LnvCanvas *c, LnvColor8 current);

#endif /* LNV_RENDER2D_DRAWING_OPS_H */
