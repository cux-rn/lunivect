/*
 * Lunivect Core - 2D vector path validation (RFC-0007 §7).
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/core/path.h"

#include <math.h>

LnvResult lnv_path_validate(const LnvPathData *path)
{
    uint32_t i;
    uint64_t expected_points = 0u;

    if (path == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (path->verb_count > 0u && path->verbs == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (path->point_count > 0u && path->points == NULL) return LNV_ERR_INVALID_ARGUMENT;

    for (i = 0u; i < path->verb_count; ++i) {
        switch (path->verbs[i]) {
            case LNV_PATH_MOVE_TO:
            case LNV_PATH_LINE_TO:
                expected_points += 1u;
                break;
            case LNV_PATH_QUAD_TO:
                expected_points += 2u;
                break;
            case LNV_PATH_CUBIC_TO:
                expected_points += 3u;
                break;
            case LNV_PATH_CLOSE:
                break;
            default:
                return LNV_ERR_INVALID_ARGUMENT;
        }
        if (expected_points > (uint64_t)path->point_count) {
            return LNV_ERR_INVALID_ARGUMENT;
        }
    }

    if (expected_points != (uint64_t)path->point_count) {
        return LNV_ERR_INVALID_ARGUMENT;
    }

    for (i = 0u; i < path->point_count; ++i) {
        float x = path->points[i].x;
        float y = path->points[i].y;
        if (isnan(x) || isinf(x) || isnan(y) || isinf(y)) {
            return LNV_ERR_INVALID_ARGUMENT;
        }
    }
    return LNV_OK;
}
