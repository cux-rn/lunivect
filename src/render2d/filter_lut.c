/*
 * Lunivect Render2D - LNV_FILTER_COLOR_LUT: its shaders and what it draws, so that a program without it contains neither
 * (LnvFilterCode).
 * SPDX-License-Identifier: MIT
 */
#include "filter_internal.h"
#if LNV_RENDER2D_HAS_FILTERS
#  include "shaders/generated/render2d_filter.h"
#endif

#if LNV_RENDER2D_HAS_FILTERS

static bool r2d_flt_lut_shader(LnvR2dFilterShader_ which, LnvGpuShaderFormat format, LnvGpuShaderDesc *out)
{
    (void)which;
    return lnv_shader_render2d_filter_ps_filter_lut(format, out);
}

#endif /* LNV_RENDER2D_HAS_FILTERS */

static const LnvR2dFilterPart_ k_r2d_flt_lut_part = {
    LNV_FILTER_COLOR_LUT,
#if LNV_RENDER2D_HAS_FILTERS
    r2d_flt_lut_shader,
    NULL,   /* one pass, like the other filters that work on single pixels */
#endif
};

const void *lnv_filter_color_lut_code(void) { return &k_r2d_flt_lut_part; }
