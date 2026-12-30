/*
 * Lunivect tests - the golden scenes once more, drawn as in a window with wide colours (RFC-0055 section 15).
 * SPDX-License-Identifier: MIT
 *
 * With LNV_GOLDEN_WIDE=1 every canvas is drawn into half floats with LNV_GPU_ENCODING_EXTENDED_SRGB, and lnv_render2d_output converts it
 * for the target of the scene. A program that has only ordinary colours must look the same in both: the references and the rule are the
 * same (two scenes may differ in more pixels, see golden_wide_ratio in golden.c). Include this before the functions are used.
 *
 * With LNV_GOLDEN_KEPT=1 every shape is kept the first time it comes, and drawn from what is kept (src/render2d/kept.c), as it is from
 * the second frame on in a window. That must look the same too. It needs the internal header, so not with the shared library.
 */
#ifndef LUNIVECT_TESTS_GOLDEN_WIDE_H
#define LUNIVECT_TESTS_GOLDEN_WIDE_H

#include "lunivect/render2d.h"

LnvResult golden_r2d_create(LnvGpuDevice *device, const LnvRender2DDesc *desc, LnvRender2D **out);
LnvResult golden_r2d_begin(LnvRender2D *r2d, const LnvRender2DTarget *target, LnvCanvas **out);
LnvResult golden_r2d_end(LnvRender2D *r2d, LnvCanvas *canvas, LnvGpuCommandBuffer *cmd);

#ifndef LNV_GOLDEN_WIDE_IMPLEMENTATION
#define lnv_render2d_create golden_r2d_create
#define lnv_render2d_begin golden_r2d_begin
#define lnv_render2d_end golden_r2d_end
#endif

#endif
