/*
 * Lunivect Render2D - the part of drawings with masks (RFC-0056 §2): it brings in the layers that are blended.
 * SPDX-License-Identifier: MIT
 */
#include "drawing_internal.h"

#include "lunivect/render2d_effects.h"

/* What lies under it stays where the mask is opaque, and by how much. */
static void lnvd_push_mask_(LnvCanvas *c, LnvRect bounds, bool by_brightness)
{
    LnvCanvasLayer layer = lnv_canvas_layer_default();
    LnvFilterOp filter;
    layer.bounds = bounds;
    layer.blend = LNV_CANVAS_BLEND_DST_IN;
    if (by_brightness) {
        filter = lnv_effect_luminance_to_alpha();
        layer.filters = &filter;
        layer.filter_count = 1u;
    }
    lnv_canvas_push_blend_layer(c, &layer);
}

static const LnvDrawingPart k_lnvd_masks_ = {LNV_LNVD_NEEDS_MASKS, NULL, NULL, lnvd_push_mask_};

const LnvDrawingPart *lnv_drawing_part_masks(void) { return &k_lnvd_masks_; }
