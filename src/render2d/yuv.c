/*
 * Lunivect Render2D - video frames, and what pictures that are brighter than white share with them (RFC-0019, RFC-0055 section 9).
 * In its own file, as programs that draw neither are linked without it and without its shaders (58 KB on Windows).
 * SPDX-License-Identifier: MIT
 */
#include "render2d_internal.h"

#include "shaders/generated/render2d_yuv.h"

#include <math.h>
#include <string.h>

static LnvResult r2d_yuv_shaders(LnvRender2D *r)
{
    LnvGpuShaderDesc desc;
    LnvResult res;
    if (r->yuv_vs.id == 0u) {
        if (!lnv_shader_render2d_yuv_vs_yuv(r->caps.shader_format, &desc)) goto unsupported;
        res = lnv_gpu_shader_create(r->device, &desc, &r->yuv_vs);
        if (res != LNV_OK) return res;
    }
    if (r->yuv_ps.id == 0u) {
        if (!lnv_shader_render2d_yuv_ps_yuv(r->caps.shader_format, &desc)) goto unsupported;
        res = lnv_gpu_shader_create(r->device, &desc, &r->yuv_ps);
        if (res != LNV_OK) return res;
    }
    return LNV_OK;
unsupported:
    return lnv_r2d_fail_(r, LNV_ERR_UNSUPPORTED, "render2d: no shader for video in the format %u of this device", (unsigned)r->caps.shader_format);
}

/* LnvRender2D::yuv_pipeline */
static LnvResult r2d_yuv_pipeline(LnvRender2D *r, LnvGpuFormat fmt, LnvCanvasBlend blend, LnvGpuPipeline *out_pipe)
{
    int fi = lnv_r2d_target_format_index_(fmt);
    LnvGpuVertexBufferLayout vbl;
    LnvGpuVertexAttribute attrs[8];
    LnvGpuColorTarget ct;
    LnvGpuPipelineDesc pd;
    uint32_t i;
    LnvResult res;
    if (fi < 0 || blend >= LNV_R2D_BLEND_STATE_COUNT) {
        return lnv_r2d_fail_(r, LNV_ERR_INVALID_ARGUMENT, "render2d: unsupported YUV target format or blend mode");
    }
    if (r->yuv_pipelines[fi][blend].id != 0u) {
        *out_pipe = r->yuv_pipelines[fi][blend];
        return LNV_OK;
    }
    res = r2d_yuv_shaders(r);
    if (res != LNV_OK) return res;
    vbl.stride = (uint32_t)sizeof(LnvR2dYuvInst_);
    vbl.step = LNV_GPU_STEP_INSTANCE;
    for (i = 0u; i < 8u; ++i) {
        attrs[i].location = i;
        attrs[i].format = LNV_GPU_VERTEX_FLOAT4;
        attrs[i].offset = i * 16u;
        attrs[i].buffer = 0u;
    }
    memset(&ct, 0, sizeof(ct));
    ct.format = fmt;
    ct.blend = lnv_r2d_blend_state_(blend);
    ct.write_mask = 0u;

    memset(&pd, 0, sizeof(pd));
    pd.size = (uint32_t)sizeof(pd);
    pd.vertex_shader = r->yuv_vs;
    pd.fragment_shader = r->yuv_ps;
    pd.vertex_buffers = &vbl;
    pd.vertex_buffer_count = 1u;
    pd.attributes = attrs;
    pd.attribute_count = 8u;
    pd.topology = LNV_GPU_TOPOLOGY_TRIANGLE_STRIP;
    pd.cull_mode = LNV_GPU_CULL_NONE;
    pd.front_face = LNV_GPU_FRONT_CCW;
    pd.color_targets = &ct;
    pd.color_target_count = 1u;
    pd.sample_count = 1u;
    pd.debug_name = "render2d.yuv";

    res = lnv_gpu_pipeline_create(r->device, &pd, &r->yuv_pipelines[fi][blend]);
    if (res != LNV_OK) return res;
    *out_pipe = r->yuv_pipelines[fi][blend];
    return LNV_OK;
}

static bool r2d_yuv_format_is_rgba_(LnvGpuFormat fmt)
{
    return fmt == LNV_GPU_FORMAT_RGBA8_UNORM || fmt == LNV_GPU_FORMAT_RGBA8_UNORM_SRGB ||
           fmt == LNV_GPU_FORMAT_BGRA8_UNORM || fmt == LNV_GPU_FORMAT_BGRA8_UNORM_SRGB ||
           fmt == LNV_GPU_FORMAT_RGBA16_FLOAT;
}

/* How bright the brightest pixel of HDR content is, in cd/m2. */
static uint32_t r2d_yuv_peak_(LnvColorTransfer transfer, const LnvHdrMetadata *hdr)
{
    float peak = 1000.0f;   /* of HLG by definition, of PQ when the file says nothing */
    if (transfer == LNV_COLOR_TRANSFER_PQ && hdr != NULL) {
        if (hdr->max_content_nits > 0.0f) peak = hdr->max_content_nits;   /* false for NaN */
        else if (hdr->mastering_max_nits > 0.0f) peak = hdr->mastering_max_nits;
    }
    return (uint32_t)(lnv_clampf(peak, LNV_R2D_WHITE_NITS, 10000.0f) + 0.5f);
}

static void r2d_yuv_clamp_bounds_(float x0, float y0, float x1, float y1, float tw, float th, float out[4])
{
    float inv_w = 1.0f / tw;
    float inv_h = 1.0f / th;
    float u0 = (x0 + 0.5f) * inv_w;
    float u1 = (x1 - 0.5f) * inv_w;
    float v0 = (y0 + 0.5f) * inv_h;
    float v1 = (y1 - 0.5f) * inv_h;
    if (u0 > u1) {
        u0 = u1 = 0.5f * (x0 + x1) * inv_w;
    }
    if (v0 > v1) {
        v0 = v1 = 0.5f * (y0 + y1) * inv_h;
    }
    out[0] = u0;
    out[1] = v0;
    out[2] = u1;
    out[3] = v1;
}

/* Where the quad of a video or an HDR picture lies. false: it is less than a pixel. */
bool lnv_r2d_yuv_place_(const LnvCanvas *c, LnvRect dst, LnvR2dYuvInst_ *yinst, bool *out_axis_aligned)
{
    const LnvMat3 mp = lnv_r2d_canvas_phys_transform_(c);
    if (c->snapping && lnv_r2d_canvas_is_axis_aligned_positive_(&c->transform)) {
        float scx = mp.m[0], scy = mp.m[4];
        float px0 = floorf(mp.m[6] + dst.x * scx + 0.5f);
        float py0 = floorf(mp.m[7] + dst.y * scy + 0.5f);
        float px1 = floorf(mp.m[6] + (dst.x + dst.w) * scx + 0.5f);
        float py1 = floorf(mp.m[7] + (dst.y + dst.h) * scy + 0.5f);
        float pw = px1 - px0;
        float ph = py1 - py0;
        if (pw <= 0.0f || ph <= 0.0f) return false;
        yinst->xform_m[0] = 1.0f; yinst->xform_m[1] = 0.0f;
        yinst->xform_m[2] = 0.0f; yinst->xform_m[3] = 1.0f;
        yinst->xform_t_size[0] = 0.5f * (px0 + px1);
        yinst->xform_t_size[1] = 0.5f * (py0 + py1);
        yinst->xform_t_size[2] = pw * 0.5f;
        yinst->xform_t_size[3] = ph * 0.5f;
        yinst->meta[0] = 1.5f;
        yinst->meta[1] = 1.5f;
        *out_axis_aligned = true;
    } else {
        float cx = dst.x + dst.w * 0.5f;
        float cy = dst.y + dst.h * 0.5f;
        float hx = dst.w * 0.5f;
        float hy = dst.h * 0.5f;
        float mx, my;
        LnvVec2 ctr_phys = lnv_mat3_transform_point(mp, lnv_vec2(cx, cy));
        yinst->xform_m[0] = mp.m[0]; yinst->xform_m[1] = mp.m[1];
        yinst->xform_m[2] = mp.m[3]; yinst->xform_m[3] = mp.m[4];
        yinst->xform_t_size[0] = ctr_phys.x;
        yinst->xform_t_size[1] = ctr_phys.y;
        yinst->xform_t_size[2] = hx;
        yinst->xform_t_size[3] = hy;
        lnv_r2d_aa_margin_(yinst->xform_m, 1.5f, &mx, &my);
        yinst->meta[0] = mx;
        yinst->meta[1] = my;
        *out_axis_aligned = lnv_r2d_is_axis_aligned_any_(&c->transform);
    }
    return true;
}

/* Into the list: what draw_yuv and an HDR picture have in common. */
void lnv_r2d_yuv_push_(LnvCanvas *c, const LnvR2dYuvInst_ *yinst, uint64_t tex0, uint64_t tex1, uint64_t tex2, const char *fn)
{
    LnvR2dDrawItem_ item;
    LnvResult res;
    c->r2d->yuv_pipeline = r2d_yuv_pipeline;
    memset(&item, 0, sizeof(item));
    memcpy(&item.inst, yinst, sizeof(*yinst));
    item.draw_kind = LNV_R2D_DRAW_YUV;
    item.blend = c->blend;
    item.scissor[0] = c->scissor[0];
    item.scissor[1] = c->scissor[1];
    item.scissor[2] = c->scissor[2];
    item.scissor[3] = c->scissor[3];
    item.clip_chunk = c->clip_chunk;
    item.pass_idx = c->current_pass;
    item.extra_tex_id = tex0;
    item.custom_tex0_id = tex1;
    item.custom_tex1_id = tex2;
    item.mask_tex_id = c->has_mask_clip ? c->mask_tex_id : 0u;
    if (c->has_mask_clip) c->mask_used = true;

    res = lnv_r2d_push_item_(c->r2d, &item);
    if (res != LNV_OK) {
        lnv_r2d_canvas_fail_(c, res, "%s: no memory to record it, or a corner that is infinitely far away in pixels", fn);
    }
}

void lnv_canvas_draw_yuv(LnvCanvas *c, const LnvGpuYuvFrame *frame, LnvRect dst,
                         LnvColor8 tint, LnvCanvasSampling sampling)
{
    LnvGpuTextureDesc td[3];
    uint32_t expected_planes = 0u;
    uint32_t sub_x = 1u, sub_y = 1u;
    uint32_t sx, sy, sw, sh;
    uint32_t k;
    LnvColorMatrix mat;
    LnvColorRange rng;
    LnvColorPrimaries primaries = LNV_COLOR_PRIMARIES_UNKNOWN;
    uint32_t transfer = 0u;      /* in the shader: 1 = PQ, 2 = HLG */
    bool already_linear = false;
    bool axis_aligned = false;
    uint32_t packed_cfg;
    LnvR2dYuvInst_ yinst;
    LnvResult res;

    LNV_STATIC_ASSERT(sizeof(LnvR2dYuvInst_) == sizeof(LnvR2dInstance_), "yuv_inst_matches_instance_size");

    if (!lnv_r2d_canvas_usable_(c)) return;
    if (frame == NULL || !LNV_DESC_HAS(frame, LnvGpuYuvFrame, src_height)) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "lnv_canvas_draw_yuv: invalid frame descriptor");
        return;
    }
    if (!isfinite(dst.x) || !isfinite(dst.y) || !isfinite(dst.w) || !isfinite(dst.h)) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "lnv_canvas_draw_yuv: non-finite dst rect");
        return;
    }
    if (sampling > LNV_CANVAS_SAMPLING_NEAREST) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "lnv_canvas_draw_yuv: unknown sampling %u",
                             (unsigned)sampling);
        return;
    }
    if (frame->width == 0u || frame->height == 0u) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "lnv_canvas_draw_yuv: frame width and height must be > 0");
        return;
    }
    if (frame->color_space.matrix > LNV_COLOR_MATRIX_BT2020_NCL ||
        frame->color_space.range > LNV_COLOR_RANGE_FULL ||
        frame->color_space.transfer > LNV_COLOR_TRANSFER_HLG) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "lnv_canvas_draw_yuv: unknown color space enum");
        return;
    }
    if (LNV_DESC_HAS(frame, LnvGpuYuvFrame, primaries)) primaries = frame->primaries;
    if (primaries > LNV_COLOR_PRIMARIES_P3_D65) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "lnv_canvas_draw_yuv: unknown primaries %u", (unsigned)primaries);
        return;
    }

    switch (frame->layout) {
    case LNV_YUV_LAYOUT_NV12:
    case LNV_YUV_LAYOUT_P010:
        expected_planes = 2u;
        sub_x = 2u;
        sub_y = 2u;
        break;
    case LNV_YUV_LAYOUT_I420:
    case LNV_YUV_LAYOUT_I420_10LE:
        expected_planes = 3u;
        sub_x = 2u;
        sub_y = 2u;
        break;
    case LNV_YUV_LAYOUT_I422:
        expected_planes = 3u;
        sub_x = 2u;
        sub_y = 1u;
        break;
    case LNV_YUV_LAYOUT_I444:
        expected_planes = 3u;
        sub_x = 1u;
        sub_y = 1u;
        break;
    case LNV_YUV_LAYOUT_RGBA8:
        expected_planes = 1u;
        sub_x = 1u;
        sub_y = 1u;
        break;
    default:
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "lnv_canvas_draw_yuv: unsupported layout %u",
                             (unsigned)frame->layout);
        return;
    }

    if (frame->plane_count != expected_planes) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT,
                             "lnv_canvas_draw_yuv: layout %u requires %u planes, got %u",
                             (unsigned)frame->layout, (unsigned)expected_planes, (unsigned)frame->plane_count);
        return;
    }

    memset(td, 0, sizeof(td));
    for (k = 0u; k < expected_planes; ++k) {
        if (frame->planes[k].id == 0u) {
            lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "lnv_canvas_draw_yuv: null plane %u handle", (unsigned)k);
            return;
        }
        res = lnv_gpu_texture_desc(c->r2d->device, frame->planes[k], &td[k]);
        if (res != LNV_OK) {
            lnv_r2d_canvas_fail_(c, res, "lnv_canvas_draw_yuv: invalid or stale plane %u handle", (unsigned)k);
            return;
        }
        if (td[k].dimension != LNV_GPU_TEXTURE_DIMENSION_2D || (td[k].usage & LNV_GPU_TEXTURE_SAMPLED) == 0u) {
            lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT,
                                 "lnv_canvas_draw_yuv: plane %u must be a 2D SAMPLED texture", (unsigned)k);
            return;
        }
    }

    /* Validate per-plane pixel formats against layout. */
    if (frame->layout == LNV_YUV_LAYOUT_NV12) {
        if (td[0].format != LNV_GPU_FORMAT_R8_UNORM || td[1].format != LNV_GPU_FORMAT_RG8_UNORM) {
            lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "lnv_canvas_draw_yuv: NV12 requires R8_UNORM + RG8_UNORM");
            return;
        }
    } else if (frame->layout == LNV_YUV_LAYOUT_P010) {
        if (td[0].format != LNV_GPU_FORMAT_R16_UNORM || td[1].format != LNV_GPU_FORMAT_RG16_UNORM) {
            lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "lnv_canvas_draw_yuv: P010 requires R16_UNORM + RG16_UNORM");
            return;
        }
    } else if (frame->layout == LNV_YUV_LAYOUT_I420_10LE) {
        if (td[0].format != LNV_GPU_FORMAT_R16_UNORM || td[1].format != LNV_GPU_FORMAT_R16_UNORM ||
            td[2].format != LNV_GPU_FORMAT_R16_UNORM) {
            lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "lnv_canvas_draw_yuv: I420_10LE requires 3x R16_UNORM");
            return;
        }
    } else if (frame->layout == LNV_YUV_LAYOUT_RGBA8) {
        if (!r2d_yuv_format_is_rgba_(td[0].format)) {
            lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "lnv_canvas_draw_yuv: RGBA8 requires an RGBA/BGRA/F16 texture");
            return;
        }
    } else {
        if (td[0].format != LNV_GPU_FORMAT_R8_UNORM || td[1].format != LNV_GPU_FORMAT_R8_UNORM ||
            td[2].format != LNV_GPU_FORMAT_R8_UNORM) {
            lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "lnv_canvas_draw_yuv: 8-bit 3-plane YUV requires 3x R8_UNORM");
            return;
        }
    }

    /* Validate visible dimensions against backing texture sizes (planes may have decoder padding). */
    if (td[0].width < frame->width || td[0].height < frame->height) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT,
                             "lnv_canvas_draw_yuv: luma texture %ux%u smaller than frame %ux%u",
                             (unsigned)td[0].width, (unsigned)td[0].height,
                             (unsigned)frame->width, (unsigned)frame->height);
        return;
    }
    if (expected_planes >= 2u) {
        uint32_t min_cw = (frame->width + sub_x - 1u) / sub_x;
        uint32_t min_ch = (frame->height + sub_y - 1u) / sub_y;
        if (td[1].width < min_cw || td[1].height < min_ch) {
            lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT,
                                 "lnv_canvas_draw_yuv: chroma plane 1 %ux%u smaller than required %ux%u",
                                 (unsigned)td[1].width, (unsigned)td[1].height,
                                 (unsigned)min_cw, (unsigned)min_ch);
            return;
        }
        if (expected_planes == 3u && (td[2].width != td[1].width || td[2].height != td[1].height)) {
            lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT,
                                 "lnv_canvas_draw_yuv: chroma plane 2 dimensions %ux%u mismatch plane 1 %ux%u",
                                 (unsigned)td[2].width, (unsigned)td[2].height,
                                 (unsigned)td[1].width, (unsigned)td[1].height);
            return;
        }
    }

    /* Resolve source crop rect (0,0,0,0 = full visible frame [0,0,width,height]). */
    if (frame->src_x == 0u && frame->src_y == 0u && frame->src_width == 0u && frame->src_height == 0u) {
        sx = 0u;
        sy = 0u;
        sw = frame->width;
        sh = frame->height;
    } else {
        if (frame->src_x > frame->width || frame->src_y > frame->height ||
            frame->src_width > frame->width - frame->src_x || frame->src_height > frame->height - frame->src_y) {
            lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "lnv_canvas_draw_yuv: source crop out of frame bounds");
            return;
        }
        sx = frame->src_x;
        sy = frame->src_y;
        sw = frame->src_width;
        sh = frame->src_height;
    }
    if (sw == 0u || sh == 0u || dst.w <= 0.0f || dst.h <= 0.0f || c->scissor_empty || c->opacity <= 0.0f) {
        return;
    }

    mat = frame->color_space.matrix;
    if (mat == LNV_COLOR_MATRIX_UNKNOWN && frame->color_space.transfer >= LNV_COLOR_TRANSFER_PQ) {
        mat = LNV_COLOR_MATRIX_BT2020_NCL;
    } else if (mat == LNV_COLOR_MATRIX_UNKNOWN) {
        mat = (frame->width >= 1280u || frame->height >= 720u) ? LNV_COLOR_MATRIX_BT709 : LNV_COLOR_MATRIX_BT601;
    }
    rng = frame->color_space.range;
    if (rng == LNV_COLOR_RANGE_UNKNOWN) {
        rng = LNV_COLOR_RANGE_LIMITED;
    }
    if (frame->layout == LNV_YUV_LAYOUT_RGBA8) {
        primaries = LNV_COLOR_PRIMARIES_BT709;
        already_linear = lnv_r2d_is_stored_(c, c->target_format, td[0].format);
    } else if (frame->color_space.transfer >= LNV_COLOR_TRANSFER_PQ) {
        transfer = frame->color_space.transfer - LNV_COLOR_TRANSFER_PQ + 1u;
        if (primaries == LNV_COLOR_PRIMARIES_UNKNOWN) primaries = LNV_COLOR_PRIMARIES_BT2020;
    }

    memset(&yinst, 0, sizeof(yinst));
    if (!lnv_r2d_yuv_place_(c, dst, &yinst, &axis_aligned)) return;

    /* Luma UV + 0.5-texel inset clamp. */
    {
        float tw0 = (float)td[0].width;
        float th0 = (float)td[0].height;
        yinst.uv_y[0] = (float)sx / tw0;
        yinst.uv_y[1] = (float)sy / th0;
        yinst.uv_y[2] = (float)(sx + sw) / tw0;
        yinst.uv_y[3] = (float)(sy + sh) / th0;
        r2d_yuv_clamp_bounds_((float)sx, (float)sy, (float)(sx + sw), (float)(sy + sh), tw0, th0, yinst.uv_y_clamp);
    }

    /* Chroma UV + 0.5-texel inset clamp (independent of luma plane padding). */
    if (expected_planes >= 2u) {
        float tw1 = (float)td[1].width;
        float th1 = (float)td[1].height;
        float cx0 = (float)sx / (float)sub_x;
        float cy0 = (float)sy / (float)sub_y;
        float cx1 = (float)(sx + sw) / (float)sub_x;
        float cy1 = (float)(sy + sh) / (float)sub_y;
        yinst.uv_c[0] = cx0 / tw1;
        yinst.uv_c[1] = cy0 / th1;
        yinst.uv_c[2] = cx1 / tw1;
        yinst.uv_c[3] = cy1 / th1;
        r2d_yuv_clamp_bounds_(cx0, cy0, cx1, cy1, tw1, th1, yinst.uv_c_clamp);
    } else {
        memcpy(yinst.uv_c, yinst.uv_y, sizeof(yinst.uv_c));
        memcpy(yinst.uv_c_clamp, yinst.uv_y_clamp, sizeof(yinst.uv_c_clamp));
    }

    if (already_linear) {
        float a = ((float)tint.a / 255.0f) * c->opacity;
        yinst.tint[0] = lnv_srgb_to_linear((float)tint.r / 255.0f) * a;
        yinst.tint[1] = lnv_srgb_to_linear((float)tint.g / 255.0f) * a;
        yinst.tint[2] = lnv_srgb_to_linear((float)tint.b / 255.0f) * a;
        yinst.tint[3] = a;
    } else if (transfer != 0u) {
        yinst.tint[0] = (float)(((uint32_t)tint.r << 16) | ((uint32_t)tint.g << 8) | tint.b);
        yinst.tint[1] = ((float)tint.a / 255.0f) * c->opacity;
        yinst.tint[2] = lnv_minf(c->white_nits * c->headroom, 10000.0f);
        yinst.tint[3] = c->white_nits;
    } else {
        const float a = ((float)tint.a / 255.0f) * c->opacity;
        yinst.tint[0] = ((float)tint.r / 255.0f) * a;
        yinst.tint[1] = ((float)tint.g / 255.0f) * a;
        yinst.tint[2] = ((float)tint.b / 255.0f) * a;
        yinst.tint[3] = a;
    }

    packed_cfg = (frame->layout & 7u) |
                 ((mat & 3u) << 3) |
                 (((rng == LNV_COLOR_RANGE_FULL) ? 1u : 0u) << 5) |
                 (((sampling == LNV_CANVAS_SAMPLING_NEAREST) ? 1u : 0u) << 6) |
                 ((axis_aligned ? 1u : 0u) << 7) |
                 ((already_linear ? 1u : 0u) << 8) |
                 (transfer << 9) |
                 ((primaries >= LNV_COLOR_PRIMARIES_BT2020 ? primaries - LNV_COLOR_PRIMARIES_BT709 : 0u) << 11) |
                 ((c->extended ? 1u : 0u) << 13);
    yinst.meta[2] = (float)packed_cfg;
    yinst.meta[3] = (float)c->clip_index;   /* at most LNV_R2D_CLIPS_PER_CHUNK, so less than 256 */
    if (transfer != 0u) {
        const LnvHdrMetadata *hdr = LNV_DESC_HAS(frame, LnvGpuYuvFrame, hdr) ? &frame->hdr : NULL;
        const uint32_t peak = r2d_yuv_peak_(frame->color_space.transfer, hdr);
        yinst.meta[3] += 256.0f * (float)peak;   /* exact: below 2^24 */
        if (c->extended && yinst.tint[1] > 0.0f) c->r2d->light = lnv_maxf(c->r2d->light, (float)peak / c->white_nits);
    }

    lnv_r2d_yuv_push_(c, &yinst, frame->planes[0].id, (expected_planes >= 2u) ? frame->planes[1].id : 0u,
                  (expected_planes >= 3u) ? frame->planes[2].id : 0u, "lnv_canvas_draw_yuv");
}
