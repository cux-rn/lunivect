/*
 * Lunivect Core - math internals: the scalar reference versions of the functions that have SSE2
 * or NEON implementations (06-core.md: the scalar version is the baseline; SIMD versions must match
 * it within a tolerance). Tests compare both in the same binary. Not installed.
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_SRC_CORE_MATH_INTERNAL_H
#define LUNIVECT_SRC_CORE_MATH_INTERNAL_H

#include "lunivect/core/math.h"

LNV_EXTERN_C_BEGIN

/* Which implementation lnv_mat4_mul / lnv_mat4_transform use in this build: "sse2", "neon" or "scalar". */
const char *lnv_math_simd_name_(void);
LnvMat4 lnv_math_mat4_mul_scalar_(LnvMat4 a, LnvMat4 b);
LnvVec4 lnv_math_mat4_transform_scalar_(LnvMat4 m, LnvVec4 v);

LNV_EXTERN_C_END

#endif /* LUNIVECT_SRC_CORE_MATH_INTERNAL_H */
