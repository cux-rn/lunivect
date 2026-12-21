/*
 * Lunivect Core - corner shape and curvature helpers (RFC-0029 Rev 2 §2.1).
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/core/shape_params.h"

#include <math.h>

float lnv_corner_smoothing_to_exponent(float smoothing)
{
    const double one_minus_inv_sqrt2 = 0.29289321881345247560; /* 1 - 1/sqrt(2) */
    double s;
    double ratio;
    double denom;
    double n;

    if (!isfinite(smoothing) || smoothing <= 0.0f) {
        return 2.0f;
    }
    s = (smoothing >= 1.0f) ? 1.0 : (double)smoothing;
    ratio = one_minus_inv_sqrt2 / (1.0 + s);
    denom = log2(1.0 - ratio);
    if (!isfinite(denom) || denom >= 0.0) {
        return 2.0f;
    }
    n = -1.0 / denom;
    if (!isfinite(n) || n < 2.0) {
        return 2.0f;
    }
    return (float)n;
}
