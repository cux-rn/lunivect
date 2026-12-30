/*
 * Lunivect Render2D - the format of a drawing, LNVD version 1 (RFC-0056 §2.3): what drawing.c checks and plays and svg_write.c
 * writes. Little endian, aligned to 4 bytes.
 * SPDX-License-Identifier: MIT
 */
#ifndef LNV_RENDER2D_DRAWING_INTERNAL_H
#define LNV_RENDER2D_DRAWING_INTERNAL_H

#include "drawing_ops.h"

#define LNV_LNVD_MAGIC 0x44564E4Cu          /* "LNVD" */
#define LNV_LNVD_VERSION 1u
#define LNV_LNVD_HEADER_SIZE 64u
#define LNV_LNVD_MAX_SIZE (16u * 1024u * 1024u)
#define LNV_LNVD_MAX_COORD 1048576.0f       /* no number in the data is larger */
#define LNV_LNVD_MIN_SIZE 0.001f            /* of the drawing: 1 / size has to be a number to calculate with */
#define LNV_LNVD_MAX_WALK 2097152u          /* points and verbs of the paths of all commands: a path counts as often as it is drawn */
#define LNV_LNVD_MAX_DEPTH 30u              /* commands 1..6 that are open at once; playing takes 2 places more */
#define LNV_LNVD_MAX_LAYERS 6u              /* of them commands 3, 4, 5, 6 */

#define LNV_LNVD_NEEDS_FILLS 0x1u
#define LNV_LNVD_NEEDS_MASKS 0x2u
#define LNV_LNVD_NEEDS_STROKES 0x4u
#define LNV_LNVD_NEEDS_ALL 0x7u

/* Byte offsets in the header */
#define LNV_LNVD_AT_VERSION 4u              /* u16 */
#define LNV_LNVD_AT_NEEDS 6u                /* u16 */
#define LNV_LNVD_AT_SIZE 8u
#define LNV_LNVD_AT_WIDTH 12u
#define LNV_LNVD_AT_HEIGHT 16u
#define LNV_LNVD_AT_FLAGS 20u               /* bit 0: something is in currentColor */
#define LNV_LNVD_AT_COUNTS 24u              /* words of commands, points, verbs, stops, dashes; then 5 words that are 0 */

/* The first word of a command is `op | words << 8`, with the words counted from the first one. */
enum {
    LNV_LNVD_TRANSFORM = 1u,   /* 6 floats: a b c d e f as in SVG */
    LNV_LNVD_CLIP_RECT,        /* x y w h */
    LNV_LNVD_CLIP_PATH,        /* path, rule */
    LNV_LNVD_LAYER,            /* x y w h of what is in it, opacity */
    LNV_LNVD_MASKED,           /* x y w h; from here to MASK: what is masked */
    LNV_LNVD_MASK,             /* 1 = by brightness; from here to POP: the mask */
    LNV_LNVD_POP,              /* the last of the commands above that is open (MASKED and MASK together) */
    LNV_LNVD_FILL_PATH,        /* path, rule, paint */
    LNV_LNVD_STROKE_PATH,      /* path, width, cap | join << 8, miter limit, paint */
    LNV_LNVD_STROKE_DASHED,    /* path, width, cap | join << 8, miter limit, first dash, dashes, offset, paint */
    LNV_LNVD_FILL_RECT,        /* x y w h, radii: top left, top right, bottom right, bottom left; paint */
    LNV_LNVD_FILL_ELLIPSE,     /* x y w h, paint */
    LNV_LNVD_OP_COUNT
};
/* path = first verb, verbs, first point, points */

enum {
    LNV_LNVD_PAINT_COLOR = 0u, /* rgba, r in the low byte */
    LNV_LNVD_PAINT_CURRENT,    /* how opaque, 0..255 */
    LNV_LNVD_PAINT_LINEAR,     /* first stop, stops | spread << 8, bits of the stops that are currentColor; x0 y0 x1 y1 */
    LNV_LNVD_PAINT_RADIAL,     /* the same three; cx cy r, a b c d e f of the gradient */
    LNV_LNVD_PAINT_COUNT
};

/* How to draw a path or a shape with what only fx.c can */
typedef struct LnvDrawingShape_ {
    LnvCanvasShape shape;
    const LnvPaint *paint;
    const LnvMat3 *paint_transform;
} LnvDrawingShape_;

struct LnvDrawingPart {
    uint32_t bit;              /* LNV_LNVD_NEEDS_* */
    void (*fill)(LnvCanvas *c, const LnvDrawingShape_ *s);
    void (*stroke)(LnvCanvas *c, const LnvDrawingShape_ *s, const LnvStroke *stroke, const float *dashes, uint32_t dash_count, float offset);
    void (*push_mask)(LnvCanvas *c, LnvRect bounds, bool by_brightness);
};

LNV_INLINE LnvCanvasPaint lnvd_canvas_paint_(const LnvDrawingShape_ *s)
{
    LnvCanvasPaint p = lnv_canvas_paint_from(*s->paint);
    p.flags = LNV_CANVAS_PAINT_NO_DITHER;   /* as the other gradients of a drawing */
    if (s->paint_transform != NULL) p.transform = *s->paint_transform;
    return p;
}

typedef struct LnvDrawingData_ {
    LnvDrawing base;           /* first */
    LnvContext *ctx;
    size_t alloc_size;
    LnvAtomicU32 refs;
    uint32_t depth, layers;    /* places on the stack of the canvas, and layers, that playing it takes */
    const LnvDrawingPart *fills, *strokes, *masks;
    const uint32_t *commands;
    uint32_t command_words;
    const LnvVec2 *points;
    const LnvPathVerb *verbs;
    const LnvGradientStop *stops;
    const float *dashes;
} LnvDrawingData_;

#endif /* LNV_RENDER2D_DRAWING_INTERNAL_H */
