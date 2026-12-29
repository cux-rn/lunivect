/*
 * Lunivect tests - the golden scenes once more, drawn as in a window with wide colours, or from kept shapes. See golden_wide.h.
 * SPDX-License-Identifier: MIT
 */
#define LNV_GOLDEN_WIDE_IMPLEMENTATION
#include "golden.h"
#include "golden_wide.h"
#if defined(LNV_GOLDEN_HAS_RENDER2D_INTERNAL)
#include "render2d_internal.h"
#endif

#include <string.h>

static LnvGpuDevice *gw_device;      /* of the Render2D that was created last: a scene has one */
static LnvGpuTexture gw_wide, gw_target;

LnvResult golden_r2d_create(LnvGpuDevice *device, const LnvRender2DDesc *desc, LnvRender2D **out)
{
    LnvResult r;
    gw_device = device;
    r = lnv_render2d_create(device, desc, out);
#if defined(LNV_GOLDEN_HAS_RENDER2D_INTERNAL)
    if (r == LNV_OK) (*out)->keep_at_once = golden_kept_on();
#endif
    return r;
}

LnvResult golden_r2d_begin(LnvRender2D *r2d, const LnvRender2DTarget *target, LnvCanvas **out)
{
    LnvRender2DTarget t;
    LnvGpuTextureDesc td;
    LnvResult r;
    gw_wide.id = 0u;
    if (!golden_wide_on() || target == NULL || target->load != LNV_GPU_LOAD_CLEAR) return lnv_render2d_begin(r2d, target, out);
    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    r = lnv_gpu_texture_desc(gw_device, target->texture, &td);
    if (r != LNV_OK) return r;
    if (td.format != LNV_GPU_FORMAT_RGBA8_UNORM && td.format != LNV_GPU_FORMAT_BGRA8_UNORM) return lnv_render2d_begin(r2d, target, out);
    td.format = LNV_GPU_FORMAT_RGBA16_FLOAT;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_SAMPLED;
    td.debug_name = "golden.wide";
    r = lnv_gpu_texture_create(gw_device, &td, NULL, &gw_wide);
    if (r != LNV_OK) return r;
    memset(&t, 0, sizeof(t));
    memcpy(&t, target, target->size < sizeof(t) ? target->size : sizeof(t));
    t.size = (uint32_t)sizeof(t);
    t.texture = gw_wide;
    t.encoding = LNV_GPU_ENCODING_EXTENDED_SRGB;
    gw_target = target->texture;
    return lnv_render2d_begin(r2d, &t, out);
}

LnvResult golden_r2d_end(LnvRender2D *r2d, LnvCanvas *canvas, LnvGpuCommandBuffer *cmd)
{
    LnvRender2DOutputDesc d = lnv_render2d_output_desc_default();
    LnvResult r = lnv_render2d_end(r2d, canvas, cmd);
    if (gw_wide.id == 0u) return r;
    d.source = gw_wide;
    d.target = gw_target;
    if (r == LNV_OK) r = lnv_render2d_output(r2d, cmd, &d);
    lnv_gpu_texture_destroy(gw_device, gw_wide);   /* the GPU keeps it until the frame is done */
    gw_wide.id = 0u;
    return r;
}
