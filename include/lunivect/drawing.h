/*
 * Lunivect Render2D - drawings: icons and illustrations that stay sharp at every size (RFC-0056).
 *
 * A drawing is a list of paths, shapes and paints in one block of bytes ("LNVD") that is drawn with the functions of the canvas;
 * there is no bitmap. The bytes are made from an .svg file: by tools/svgc and lnv_add_svg() (CMake) when the program is built, or by
 * lnv_svg_load (lunivect/ext/svg.h) while it runs.
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_DRAWING_H
#define LUNIVECT_DRAWING_H

#include "lunivect/render2d.h"

LNV_EXTERN_C_BEGIN

/**
 * Something to draw that does not change. Counted: lnv_drawing_retain, lnv_drawing_release. It has nothing to do with a window or a
 * device, so that one drawing serves all of them.
 * @stability experimental
 */
typedef struct LnvDrawing LnvDrawing;

/**
 * Code that only some drawings need. Name the parts that the data needs, and the others are not in the program. svgc and
 * lnv_svg_load do that by themselves.
 * @stability experimental
 */
typedef struct LnvDrawingPart LnvDrawingPart;

/** Shapes that are filled with a radial gradient that is stretched or skewed. @return Never NULL. @ownership Static. @thread any-thread
 * @stability experimental */
LNV_API const LnvDrawingPart *lnv_drawing_part_fills(void);

/** Dashed lines, and lines in such a gradient. @return Never NULL. @ownership Static. @thread any-thread @stability experimental */
LNV_API const LnvDrawingPart *lnv_drawing_part_strokes(void);

/** Masks. @return Never NULL. @ownership Static. @thread any-thread @stability experimental */
LNV_API const LnvDrawingPart *lnv_drawing_part_masks(void);

/** @stability experimental */
typedef struct LnvDrawingDesc {
    uint32_t size;                        /* = sizeof(LnvDrawingDesc) */
    const void *data;                     /* LNVD; with `borrow` aligned to 4 bytes */
    size_t data_size;
    bool borrow;                          /* `data` outlives the drawing and does not change, as data in the program: no copy */
    const LnvDrawingPart *const *parts;   /* borrowed for the call */
    uint32_t part_count;                  /* 0..8; more parts than are needed do no harm */
} LnvDrawingDesc;

/** No data. @return Value. @ownership Value return. @thread any-thread @stability experimental */
LNV_INLINE LnvDrawingDesc lnv_drawing_desc_default(void)
{
    LnvDrawingDesc d;
    memset(&d, 0, sizeof(d));
    d.size = (uint32_t)sizeof(LnvDrawingDesc);
    return d;
}

/**
 * Make a drawing. All of the data is checked first, so it may come from a file that nobody knows.
 * @param ctx Gets the message of an error, which says what is wrong and where. Must outlive the drawing.
 * @param desc What it is made of.
 * @param out_drawing The drawing, with one reference; NULL after an error.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_INVALID_DATA (broken), LNV_ERR_UNSUPPORTED (made for a newer version of
 *         Lunivect, or `parts` lacks one that it needs), LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY.
 * @ownership Caller owns `*out_drawing`; give it back with lnv_drawing_release. Copies the data unless `borrow` is set.
 * @thread any-thread
 * @stability experimental
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_drawing_create(LnvContext *ctx, const LnvDrawingDesc *desc, LnvDrawing **out_drawing);

/** One reference more. @param drawing NULL is ignored. @return void. @ownership The caller has to release it once more.
 * @thread any-thread @stability experimental */
LNV_API void lnv_drawing_retain(LnvDrawing *drawing);

/** One reference less; the last one frees it. @param drawing NULL is ignored. @return void. @ownership Takes the reference.
 * @thread any-thread @stability experimental */
LNV_API void lnv_drawing_release(LnvDrawing *drawing);

/** @return Its natural size in DIP, both > 0; (0, 0) for NULL. @ownership Value return. @thread any-thread @stability experimental */
LNV_API LnvVec2 lnv_drawing_size(const LnvDrawing *drawing);

/** @return Whether LnvDrawingDrawDesc::current changes anything without LNV_DRAWING_RECOLOR: false for NULL. @ownership None.
 * @thread any-thread @stability experimental */
LNV_API bool lnv_drawing_uses_current_color(const LnvDrawing *drawing);

/** @stability experimental */
typedef uint32_t LnvDrawingFlags;
#define LNV_DRAWING_RECOLOR 0x1u          /* everything in `current`, only how opaque it is stays: for icons that are drawn in black */

/** @stability experimental */
typedef struct LnvDrawingDrawDesc {
    uint32_t size;                        /* = sizeof(LnvDrawingDrawDesc) */
    LnvColor8 current;                    /* what `currentColor` in the SVG is */
    LnvColor8 tint;                       /* multiplies every color, one by one: where two translucent shapes overlap, both show */
    LnvDrawingFlags flags;                /* LNV_DRAWING_* */
} LnvDrawingDrawDesc;

/** `current` black, `tint` white, no flags. @return Value. @ownership Value return. @thread any-thread @stability experimental */
LNV_INLINE LnvDrawingDrawDesc lnv_drawing_draw_desc_default(void)
{
    LnvDrawingDrawDesc d;
    d.size = (uint32_t)sizeof(LnvDrawingDrawDesc);
    d.current.r = d.current.g = d.current.b = 0u;
    d.tint.r = d.tint.g = d.tint.b = 255u;
    d.current.a = d.tint.a = 255u;
    d.flags = 0u;
    return d;
}

/**
 * Draw it over `dst`, stretched if `dst` has other proportions than lnv_drawing_size. While the canvas snaps to pixels and is not
 * turned, the upper left corner of `dst` goes to the nearest pixel, and what is in the drawing is not moved against each other.
 * Takes up to 32 places of the state stack and 6 layers; if they are not there, it is not drawn (LNV_ERR_LIMIT_EXCEEDED).
 * @param canvas Where to draw.
 * @param drawing What to draw.
 * @param dst DIP in the current transform; nothing is drawn if it is empty.
 * @param desc Colors; NULL: lnv_drawing_draw_desc_default.
 * @return void (errors recorded on canvas).
 * @ownership Borrows its arguments for the call: the drawing may be released right after it.
 * @thread owner thread
 * @stability experimental
 */
LNV_API void lnv_canvas_draw_drawing(LnvCanvas *canvas, const LnvDrawing *drawing, LnvRect dst, const LnvDrawingDrawDesc *desc);

/**
 * An image whose content is a drawing, for whatever takes an image: the Image control, lnv_canvas_draw_image. Its size is that of
 * the drawing, rounded. It has no pixels: lnv_canvas_draw_nine_patch, patterns and lnv_render2d_image_update report
 * LNV_ERR_UNSUPPORTED. `currentColor` is black in lnv_canvas_draw_image, and the foreground of the control in an Image. It needs no
 * memory of the device, and nothing has to be done after a device is lost.
 * @param render2d Where the image belongs to.
 * @param drawing What it shows.
 * @param out_image The image; id 0 after an error.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_LIMIT_EXCEEDED (too many images).
 * @ownership Caller owns the image; destroy it with lnv_render2d_image_destroy. It holds a reference to `drawing`.
 * @thread owner thread
 * @stability experimental
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_render2d_image_from_drawing(LnvRender2D *render2d, LnvDrawing *drawing, LnvRender2DImage *out_image);

LNV_EXTERN_C_END

#endif /* LUNIVECT_DRAWING_H */
