/*
 * Lunivect Render2D - pictures that are brighter than white (RFC-0055 section 8.3).
 * In its own file, as programs that never call lnv_render2d_image_create_hdr are linked without it.
 * SPDX-License-Identifier: MIT
 */
#include "render2d_internal.h"

#include <math.h>
#include <string.h>

/* LnvR2dImageRec_::draw_hdr: a picture that is brighter than the target goes through the shader for video, for its tone curve. */
static void r2d_draw_hdr_image(LnvCanvas *c, const LnvR2dImageRec_ *rec, LnvRect sr, LnvRect dst, LnvColor8 tint, LnvCanvasSampling sampling)
{
    const float w = (float)rec->width, h = (float)rec->height;
    const float peak = floorf(lnv_clampf(rec->max_light * c->white_nits, c->white_nits, 10000.0f) + 0.5f);
    bool axis_aligned = false;
    LnvR2dYuvInst_ yinst;
    if (c->scissor_empty || c->opacity <= 0.0f) return;
    memset(&yinst, 0, sizeof(yinst));
    if (!lnv_r2d_yuv_place_(c, dst, &yinst, &axis_aligned)) return;
    yinst.uv_y[0] = sr.x / w;
    yinst.uv_y[1] = sr.y / h;
    yinst.uv_y[2] = (sr.x + sr.w) / w;
    yinst.uv_y[3] = (sr.y + sr.h) / h;
    memcpy(yinst.uv_y_clamp, yinst.uv_y, sizeof(yinst.uv_y_clamp));   /* as pictures are drawn that are not HDR */
    memcpy(yinst.uv_c, yinst.uv_y, sizeof(yinst.uv_c));
    memcpy(yinst.uv_c_clamp, yinst.uv_y, sizeof(yinst.uv_c_clamp));
    yinst.tint[0] = (float)(((uint32_t)tint.r << 16) | ((uint32_t)tint.g << 8) | tint.b);
    yinst.tint[1] = ((float)tint.a / 255.0f) * c->opacity;
    yinst.tint[2] = lnv_minf(c->white_nits * c->headroom, 10000.0f);
    yinst.tint[3] = c->white_nits;
    yinst.meta[2] = (float)(LNV_YUV_LAYOUT_RGBA8 | ((sampling == LNV_CANVAS_SAMPLING_NEAREST ? 1u : 0u) << 6) | ((axis_aligned ? 1u : 0u) << 7) |
                            (3u << 9) | ((c->extended ? 1u : 0u) << 13));
    yinst.meta[3] = (float)c->clip_index + 256.0f * peak;
    lnv_r2d_yuv_push_(c, &yinst, rec->dedicated_tex.id, 0u, 0u, "lnv_canvas_draw_image");
}

LnvResult lnv_render2d_image_create_hdr(LnvRender2D *r, const LnvRender2DImageDesc *desc, float max_light, LnvRender2DImage *out_image)
{
    LnvR2dImageRec_ *rec;
    LnvResult res;
    if (out_image != NULL) out_image->id = 0u;
    if (r == NULL || desc == NULL || out_image == NULL || !LNV_DESC_HAS(desc, LnvRender2DImageDesc, debug_name) ||
        desc->format != LNV_RENDER2D_IMAGE_RGBA16F || !(max_light >= 1.0f) || !isfinite(max_light)) {
        return lnv_r2d_fail_(r, LNV_ERR_INVALID_ARGUMENT, "lnv_render2d_image_create_hdr: need RGBA16F, and a max_light of at least 1");
    }
    res = lnv_render2d_image_create(r, desc, out_image);
    if (res != LNV_OK) return res;
    rec = lnv_r2d_image_get_(r, *out_image);
    LNV_ASSERT(rec != NULL);
    if (rec == NULL) return LNV_ERR_STALE_HANDLE; /* it has just been made: this is for the compiler */
    rec->max_light = max_light;
    rec->draw_hdr = r2d_draw_hdr_image;
    return LNV_OK;
}
