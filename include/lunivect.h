/*
 * Lunivect - umbrella header. Includes every module enabled in this build.
 * SPDX-License-Identifier: MIT
 *
 * Status: Core and the GPU common layer exist so far (see docs/status/feature-matrix.md).
 * Module headers are included when the module's CMake target is linked (it defines LNV_HAS_<MODULE>).
 */
#ifndef LUNIVECT_H
#define LUNIVECT_H

#include "lunivect/core.h"
#if defined(LNV_HAS_GPU)
#  include "lunivect/gpu.h"
#endif

#endif /* LUNIVECT_H */
