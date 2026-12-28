/*
 * Lunivect Render2D - lnv_render2d_output: from a target with wide colours to a swapchain (RFC-0055 section 7).
 * SPDX-License-Identifier: MIT
 */
#include "render2d_internal.h"

#include "shaders/generated/render2d_output.h"

#define R2D_OUTPUT_DITHER (0.875f / 255.0f)   /* as in fx.c */

typedef struct LnvR2dOutput_ {
    LnvGpuShader vs;
    LnvGpuShader ps[2];              /* half floats, 8 bits */
    LnvGpuPipeline pipelines[3];     /* RGBA8, BGRA8, RGBA16F */
} LnvR2dOutput_;

typedef struct LnvR2dOutputParams_ {
    float size[4];
    float light[4];
    float rows[3][4];
} LnvR2dOutputParams_;

static void r2d_output_destroy(LnvRender2D *r)
{
    LnvR2dOutput_ *o = r->output;
    uint32_t i;
    for (i = 0u; i < 3u; ++i) {
        if (o->pipelines[i].id != 0u) lnv_gpu_pipeline_destroy(r->device, o->pipelines[i]);
    }
    for (i = 0u; i < 2u; ++i) {
        if (o->ps[i].id != 0u) lnv_gpu_shader_destroy(r->device, o->ps[i]);
    }
    if (o->vs.id != 0u) lnv_gpu_shader_destroy(r->device, o->vs);
    lnv_free(r->alloc, o, sizeof(*o), LNV_R2D_ALIGNOF(LnvR2dOutput_));
    r->output = NULL;
}

static LnvResult r2d_output_pipeline(LnvRender2D *r, LnvGpuFormat fmt, LnvGpuPipeline *out)
{
    const LnvGpuShaderFormat sf = r->caps.shader_format;
    const uint32_t which = fmt == LNV_GPU_FORMAT_RGBA16_FLOAT ? 2u : (fmt == LNV_GPU_FORMAT_BGRA8_UNORM ? 1u : 0u), code = which == 2u ? 0u : 1u;
    LnvR2dOutput_ *o = r->output;
    LnvGpuShaderDesc sd;
    LnvGpuColorTarget ct;
    LnvGpuPipelineDesc pd;
    LnvResult res;
    if (o == NULL) {
        o = (LnvR2dOutput_ *)lnv_r2d_alloc_zero_(r->alloc, sizeof(*o), LNV_R2D_ALIGNOF(LnvR2dOutput_));
        if (o == NULL) return LNV_ERR_OUT_OF_MEMORY;
        r->output = o;
        r->output_destroy = r2d_output_destroy;
    }
    if (o->pipelines[which].id == 0u) {
        if (o->vs.id == 0u) {
            if (!lnv_shader_render2d_output_vs_output(sf, &sd)) return lnv_r2d_fail_(r, LNV_ERR_UNSUPPORTED, "lnv_render2d_output: no shaders for this device");
            res = lnv_gpu_shader_create(r->device, &sd, &o->vs);
            if (res != LNV_OK) return res;
        }
        if (o->ps[code].id == 0u) {
            if (!(code == 0u ? lnv_shader_render2d_output_ps_output_linear(sf, &sd) : lnv_shader_render2d_output_ps_output_8bit(sf, &sd))) {
                return lnv_r2d_fail_(r, LNV_ERR_UNSUPPORTED, "lnv_render2d_output: no shaders for this device");
            }
            res = lnv_gpu_shader_create(r->device, &sd, &o->ps[code]);
            if (res != LNV_OK) return res;
        }
        memset(&ct, 0, sizeof(ct));
        ct.format = fmt;
        memset(&pd, 0, sizeof(pd));
        pd.size = (uint32_t)sizeof(pd);
        pd.vertex_shader = o->vs;
        pd.fragment_shader = o->ps[code];
        pd.topology = LNV_GPU_TOPOLOGY_TRIANGLE_LIST;
        pd.cull_mode = LNV_GPU_CULL_NONE;
        pd.front_face = LNV_GPU_FRONT_CCW;
        pd.color_targets = &ct;
        pd.color_target_count = 1u;
        pd.sample_count = 1u;
        pd.debug_name = "render2d.output";
        res = lnv_gpu_pipeline_create(r->device, &pd, &o->pipelines[which]);
        if (res != LNV_OK) return res;
    }
    *out = o->pipelines[which];
    return LNV_OK;
}

LnvResult lnv_render2d_output(LnvRender2D *r, LnvGpuCommandBuffer *cmd, const LnvRender2DOutputDesc *desc)
{
    static const float to_p3[3][4] = {{0.8224619687143623f, 0.1775380312856377f, 0.0f, 0.0f},
                                      {0.0331941988509616f, 0.9668058011490385f, 0.0f, 0.0f},
                                      {0.0170826307212003f, 0.0723974406639635f, 0.9105199286148362f, 0.0f}};
    LnvGpuTextureDesc from, to;
    LnvR2dOutputParams_ params;
    LnvGpuPipeline pipeline;
    LnvGpuTransient tr;
    LnvGpuBindGroupEntry e;
    LnvGpuBindGroupDesc g;
    LnvGpuColorAttachment att;
    LnvGpuRenderPassDesc rp;
    LnvGpuCommandBuffer *use = cmd;
    float white, headroom = 1.0f;
    bool linear;
    LnvResult res;

    if (r == NULL || desc == NULL || !LNV_DESC_HAS(desc, LnvRender2DOutputDesc, headroom)) {
        return lnv_r2d_fail_(r, LNV_ERR_INVALID_ARGUMENT, "lnv_render2d_output: NULL, or the size of the descriptor is too small");
    }
    memset(&from, 0, sizeof(from));
    from.size = (uint32_t)sizeof(from);
    to = from;
    res = lnv_gpu_texture_desc(r->device, desc->source, &from);
    if (res == LNV_OK) res = lnv_gpu_texture_desc(r->device, desc->target, &to);
    if (res != LNV_OK) return res;
    linear = desc->color_space == LNV_GPU_COLOR_SPACE_SCRGB_LINEAR;
    if (desc->color_space > LNV_GPU_COLOR_SPACE_SCRGB_LINEAR || from.format != LNV_GPU_FORMAT_RGBA16_FLOAT ||
        (from.usage & LNV_GPU_TEXTURE_SAMPLED) == 0u || from.width != to.width || from.height != to.height ||
        desc->source.id == desc->target.id || (to.usage & LNV_GPU_TEXTURE_RENDER_TARGET) == 0u ||
        !(linear ? to.format == LNV_GPU_FORMAT_RGBA16_FLOAT
                 : (to.format == LNV_GPU_FORMAT_RGBA8_UNORM || to.format == LNV_GPU_FORMAT_BGRA8_UNORM))) {
        return lnv_r2d_fail_(r, LNV_ERR_INVALID_ARGUMENT,
                             "lnv_render2d_output: source and target do not have the same size, or not the formats for this colour space");
    }
    white = desc->white > 0.0f ? lnv_minf(desc->white, 125.0f) : 1.0f;   /* false for NaN; 125 = 10000 cd/m2 */
    if (linear && desc->headroom > 1.0f) headroom = lnv_minf(desc->headroom, 50.0f);

    res = r2d_output_pipeline(r, to.format, &pipeline);
    if (res != LNV_OK) return res;
    res = lnv_gpu_frame_alloc(r->device, sizeof(params), r->caps.uniform_offset_alignment, &tr);
    if (res != LNV_OK) return res;
    memset(&params, 0, sizeof(params));
    params.size[0] = (float)to.width;
    params.size[1] = (float)to.height;
    params.size[2] = 1.1f * lnv_linear_to_srgb(headroom);   /* 1.1: the red of P3 is 1.093 */
    params.size[3] = desc->color_space == LNV_GPU_COLOR_SPACE_DISPLAY_P3 ? R2D_OUTPUT_DITHER : 0.0f;   /* sRGB comes from 8 bits, mostly */
    params.light[0] = white;
    params.light[1] = headroom;
    if (desc->color_space == LNV_GPU_COLOR_SPACE_DISPLAY_P3) memcpy(params.rows, to_p3, sizeof(params.rows));
    else params.rows[0][0] = params.rows[1][1] = params.rows[2][2] = 1.0f;
    memcpy(tr.data, &params, sizeof(params));

    if (use == NULL) {
        res = lnv_gpu_acquire_command_buffer(r->device, &use);
        if (res != LNV_OK) return res;
    }
    memset(&att, 0, sizeof(att));
    att.texture = desc->target;
    att.load = LNV_GPU_LOAD_DONT_CARE;
    att.store = LNV_GPU_STORE_STORE;
    rp = lnv_gpu_render_pass_desc_default();
    rp.color = &att;
    rp.color_count = 1u;
    lnv_gpu_cmd_begin_render_pass(use, &rp);
    lnv_gpu_cmd_set_viewport(use, 0.0f, 0.0f, (float)to.width, (float)to.height, 0.0f, 1.0f);
    lnv_gpu_cmd_set_scissor(use, 0u, 0u, to.width, to.height);
    lnv_gpu_cmd_set_pipeline(use, pipeline);
    g.entries = &e;
    g.entry_count = 1u;
    memset(&e, 0, sizeof(e));
    e.buffer = tr.buffer;
    e.offset = tr.offset;
    e.range = sizeof(params);
    lnv_gpu_cmd_set_bind_group(use, 0u, &g);
    memset(&e, 0, sizeof(e));
    e.texture = desc->source;
    lnv_gpu_cmd_set_bind_group(use, 1u, &g);
    lnv_gpu_cmd_draw(use, 3u, 1u, 0u, 0u);
    lnv_gpu_cmd_end_render_pass(use);
    return cmd == NULL ? lnv_gpu_submit(r->device, use) : lnv_gpu_cmd_error(use);
}
