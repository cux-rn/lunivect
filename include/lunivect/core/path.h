/*
 * Lunivect Core - 2D vector path data and validation (RFC-0007 §7, RFC-0008 §7).
 * SPDX-License-Identifier: MIT
 *
 * Shared by Text (glyph outlines), Render2D (path fill/stroke), and future SVG/vector parsers.
 * @stability stable
 */
#ifndef LUNIVECT_CORE_PATH_H
#define LUNIVECT_CORE_PATH_H

#include "lunivect/core/math.h"

LNV_EXTERN_C_BEGIN

/* ==== 2D path data ============================================================================ */

typedef uint8_t LnvPathVerb;
#define LNV_PATH_MOVE_TO 0u    /* 1 point */
#define LNV_PATH_LINE_TO 1u    /* 1 point */
#define LNV_PATH_QUAD_TO 2u    /* 2 points: control, end */
#define LNV_PATH_CUBIC_TO 3u   /* 3 points: control 1, control 2, end */
#define LNV_PATH_CLOSE 4u      /* 0 points */

typedef struct LnvPathData {     /* borrowed for the call */
    const LnvPathVerb *verbs;
    uint32_t verb_count;
    const LnvVec2 *points;       /* in the user's coordinate space (for Render2D: DIP, current transform) */
    uint32_t point_count;        /* must equal the points the verbs consume */
} LnvPathData;

/* ==== Fill rule and stroke enumerations (moved from render2d.h, FX02-OQ-1 B) =================== */

/** Winding fill rule for vector paths and clip masks. @stability stable */
typedef uint32_t LnvFillRule;
#define LNV_FILL_NONZERO 0u
#define LNV_FILL_EVEN_ODD 1u

/** Stroke alignment for closed shapes. The functions of Render2D have it for rects, rounded rects and ellipses: lnv_canvas_stroke_path
 * always draws CENTER, whatever is asked for, and lnv_canvas_stroke_shape says LNV_ERR_UNSUPPORTED. For a path use
 * lnv_path_stroke_to_outline (path_ops.h) and fill the result. @stability stable */
typedef uint32_t LnvStrokeAlign;     /* closed shapes: rects, rounded rects, ellipses */
#define LNV_STROKE_CENTER 0u         /* with pixel snapping on, odd physical widths shift 0.5 px inward so both edges align */
#define LNV_STROKE_INSIDE 1u         /* CSS borders */
#define LNV_STROKE_OUTSIDE 2u

/** Stroke end-cap style for open shapes. @stability stable */
typedef uint32_t LnvStrokeCap;       /* open shapes: lines, polylines, arcs */
#define LNV_STROKE_CAP_BUTT 0u
#define LNV_STROKE_CAP_ROUND 1u
#define LNV_STROKE_CAP_SQUARE 2u

/** Stroke corner-join style for polylines and paths. @stability stable */
typedef uint32_t LnvStrokeJoin;      /* polylines and paths */
#define LNV_STROKE_JOIN_ROUND 0u
#define LNV_STROKE_JOIN_MITER 1u
#define LNV_STROKE_JOIN_BEVEL 2u

/**
 * Check that `path` is well-formed: every verb is known, `point_count` equals the exact number of
 * points consumed by `verbs` (without overflow), and every coordinate is finite.
 * @return LNV_OK, or LNV_ERR_INVALID_ARGUMENT if malformed.
 * @ownership Borrows `path` and its arrays for the call.
 * @thread any
 * @stability stable
 */
LNV_API LnvResult lnv_path_validate(const LnvPathData *path);

LNV_EXTERN_C_END

#endif /* LUNIVECT_CORE_PATH_H */
