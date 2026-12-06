/*
 * Lunivect Core - 2D vector path data and validation (RFC-0007 §7, RFC-0008 §7).
 * SPDX-License-Identifier: MIT
 *
 * Shared by Text (glyph outlines), Render2D (path fill/stroke), and future SVG/vector parsers.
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

/**
 * Check that `path` is well-formed: every verb is known, `point_count` equals the exact number of
 * points consumed by `verbs` (without overflow), and every coordinate is finite.
 * @return LNV_OK, or LNV_ERR_INVALID_ARGUMENT if malformed.
 * @ownership Borrows `path` and its arrays for the call.
 * @thread any
 * @stability experimental
 */
LNV_API LnvResult lnv_path_validate(const LnvPathData *path);

LNV_EXTERN_C_END

#endif /* LUNIVECT_CORE_PATH_H */
