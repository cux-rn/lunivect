/*
 * Tests: rendering through the public GPU API on every built-in backend (D3D11 on WARP, Vulkan on
 * lavapipe, Metal on macOS; render_fx.h lists the environment switches). The same test bodies run
 * once per backend, as gpu.<backend>.<name>, so the backends are held to one behavior.
 * SPDX-License-Identifier: MIT
 */
#include "render_fx.h"
#include "shaders/generated/basic.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void t_clear(LnvGpuBackend backend)
{
    RenderFx f;
    static unsigned char px[RT_SIZE * RT_SIZE * 4];
    LnvGpuCommandBuffer *cmd;
    LNV_REQUIRE(render_fx_init(&f, backend));
    LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
    cmd = render_begin_rt_pass(&f, 0.25f, 0.5f, 0.75f, 1.0f);
    LNV_REQUIRE(cmd != NULL);
    lnv_gpu_cmd_end_render_pass(cmd);
    LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    LNV_REQUIRE(render_read_rt(&f, px));
    CHECK_PX(px, 0, 0, 64, 128, 191, 255);
    CHECK_PX(px, 63, 63, 64, 128, 191, 255);
    render_fx_destroy(&f, __LINE__);
}

static void t_uniform_quad(LnvGpuBackend backend)
{
    RenderFx f;
    static unsigned char px[RT_SIZE * RT_SIZE * 4];
    LnvGpuCommandBuffer *cmd;
    LnvGpuTransient vt;
    Params p;
    LNV_REQUIRE(render_fx_init(&f, backend));
    LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_frame_alloc(f.dev, 6 * sizeof(Vtx), 16, &vt) == LNV_OK);
    render_quad((Vtx *)vt.data, -0.5f, -0.5f, 0.5f, 0.5f);   /* pixels 16..47 */
    cmd = render_begin_rt_pass(&f, 0, 0, 0, 1);
    LNV_REQUIRE(cmd != NULL);
    lnv_gpu_cmd_set_pipeline(cmd, f.color);
    lnv_gpu_cmd_set_vertex_buffer(cmd, 0, vt.buffer, vt.offset);
    memset(&p, 0, sizeof(p));
    p.color[0] = 1.0f;
    p.color[3] = 1.0f;
    lnv_gpu_cmd_push_uniforms(cmd, 0, 0, &p, sizeof(p));
    lnv_gpu_cmd_draw(cmd, 6, 1, 0, 0);
    /* second draw: same vertices moved up-right by 0.5 NDC (16 px), green */
    p.color[0] = 0.0f;
    p.color[1] = 1.0f;
    p.offset[0] = 0.5f;
    p.offset[1] = 0.5f;
    lnv_gpu_cmd_push_uniforms(cmd, 0, 0, &p, sizeof(p));
    lnv_gpu_cmd_draw(cmd, 6, 1, 0, 0);
    lnv_gpu_cmd_end_render_pass(cmd);
    LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    LNV_REQUIRE(render_read_rt(&f, px));
    CHECK_PX(px, 2, 2, 0, 0, 0, 255);          /* outside both */
    CHECK_PX(px, 20, 44, 255, 0, 0, 255);      /* red only (bottom-left part): NDC y points up */
    CHECK_PX(px, 40, 24, 0, 255, 0, 255);      /* green drawn last over red */
    CHECK_PX(px, 60, 4, 0, 255, 0, 255);       /* green only (top-right) */
    CHECK_PX(px, 60, 60, 0, 0, 0, 255);
    render_fx_destroy(&f, __LINE__);
}

static void t_texture(LnvGpuBackend backend)
{
    RenderFx f;
    static unsigned char px[RT_SIZE * RT_SIZE * 4];
    static const unsigned char texels[16] = {255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255, 255, 255, 255};
    static const unsigned char black[4] = {0, 0, 0, 255};
    LnvGpuTextureDesc td;
    LnvGpuTextureData init;
    LnvGpuTextureRegion one;
    LnvGpuTexture tex = {0}, unused = {0};
    int round;
    LNV_REQUIRE(render_fx_init(&f, backend));
    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.width = 2;
    td.height = 2;
    td.usage = LNV_GPU_TEXTURE_SAMPLED | LNV_GPU_TEXTURE_COPY_DST;
    td.debug_name = "2x2";
    init.data = texels;
    init.row_pitch = 8;
    LNV_REQUIRE(lnv_gpu_texture_create(f.dev, &td, &init, &tex) == LNV_OK);
    /* initial data of a texture destroyed before any use must not reach the GPU */
    LNV_REQUIRE(lnv_gpu_texture_create(f.dev, &td, &init, &unused) == LNV_OK);
    lnv_gpu_texture_destroy(f.dev, unused);
    for (round = 0; round < 2; ++round) {
        LnvGpuCommandBuffer *cmd;
        LnvGpuTransient vt;
        LnvGpuBindGroupEntry e[2];
        LnvGpuBindGroupDesc g;
        Params p;
        LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
        if (round == 1) {   /* replace the bottom-right texel */
            memset(&one, 0, sizeof(one));
            one.mip = 0;
            one.x = 1;
            one.y = 1;
            one.width = 1;
            one.height = 1;
            LNV_CHECK_OK(lnv_gpu_texture_update(f.dev, tex, &one, black, 4));
        }
        LNV_REQUIRE(lnv_gpu_frame_alloc(f.dev, 6 * sizeof(Vtx), 16, &vt) == LNV_OK);
        render_quad((Vtx *)vt.data, -1, -1, 1, 1);
        cmd = render_begin_rt_pass(&f, 0, 0, 0, 0);
        LNV_REQUIRE(cmd != NULL);
        lnv_gpu_cmd_set_pipeline(cmd, f.tex);
        lnv_gpu_cmd_set_vertex_buffer(cmd, 0, vt.buffer, vt.offset);
        memset(&p, 0, sizeof(p));
        lnv_gpu_cmd_push_uniforms(cmd, 0, 0, &p, sizeof(p));
        memset(e, 0, sizeof(e));
        e[0].binding = 0;
        e[0].texture = tex;
        e[1].binding = 1;
        e[1].sampler = f.nearest;
        g.entries = e;
        g.entry_count = 2;
        lnv_gpu_cmd_set_bind_group(cmd, 1, &g);
        lnv_gpu_cmd_draw(cmd, 6, 1, 0, 0);
        lnv_gpu_cmd_end_render_pass(cmd);
        LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
        LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
        LNV_REQUIRE(render_read_rt(&f, px));
        CHECK_PX(px, 16, 16, 255, 0, 0, 255);   /* texel (0,0) at the top-left */
        CHECK_PX(px, 48, 16, 0, 255, 0, 255);
        CHECK_PX(px, 16, 48, 0, 0, 255, 255);
        if (round == 0) CHECK_PX(px, 48, 48, 255, 255, 255, 255);
        else CHECK_PX(px, 48, 48, 0, 0, 0, 255);
    }
    lnv_gpu_texture_destroy(f.dev, tex);
    render_fx_destroy(&f, __LINE__);
}

static void t_indexed_scissor_blend(LnvGpuBackend backend)
{
    RenderFx f;
    static unsigned char px[RT_SIZE * RT_SIZE * 4];
    static const Vtx verts[4] = {{-1, 1, 0, 0}, {1, 1, 1, 0}, {1, -1, 1, 1}, {-1, -1, 0, 1}};
    static const uint16_t idx[6] = {0, 1, 2, 0, 2, 3};
    LnvGpuBufferDesc bd;
    LnvGpuBuffer vb = {0}, ib = {0};
    LnvGpuCommandBuffer *cmd;
    Params p;
    LNV_REQUIRE(render_fx_init(&f, backend));
    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = sizeof(verts);
    bd.usage = LNV_GPU_BUFFER_VERTEX;
    bd.debug_name = "quad-vb";
    LNV_REQUIRE(lnv_gpu_buffer_create(f.dev, &bd, verts, &vb) == LNV_OK);
    bd.byte_size = sizeof(idx);
    bd.usage = LNV_GPU_BUFFER_INDEX;
    bd.debug_name = "quad-ib";
    LNV_REQUIRE(lnv_gpu_buffer_create(f.dev, &bd, idx, &ib) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
    cmd = render_begin_rt_pass(&f, 0, 0, 0, 1);
    LNV_REQUIRE(cmd != NULL);
    lnv_gpu_cmd_set_pipeline(cmd, f.color_blend);
    lnv_gpu_cmd_set_vertex_buffer(cmd, 0, vb, 0);
    lnv_gpu_cmd_set_index_buffer(cmd, ib, 0, LNV_GPU_INDEX_U16);
    lnv_gpu_cmd_set_scissor(cmd, 0, 0, 32, 64);   /* left half */
    memset(&p, 0, sizeof(p));
    p.color[0] = p.color[1] = p.color[2] = 1.0f;
    p.color[3] = 0.5f;
    lnv_gpu_cmd_push_uniforms(cmd, 0, 0, &p, sizeof(p));
    lnv_gpu_cmd_draw_indexed(cmd, 6, 1, 0, 0, 0);
    lnv_gpu_cmd_end_render_pass(cmd);
    LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    LNV_REQUIRE(render_read_rt(&f, px));
    CHECK_PX(px, 10, 30, 128, 128, 128, 255);   /* white at 50% over black; alpha 0.5 + 1 x 0.5 */
    CHECK_PX(px, 31, 63, 128, 128, 128, 255);
    CHECK_PX(px, 32, 0, 0, 0, 0, 255);          /* outside the scissor */
    CHECK_PX(px, 50, 30, 0, 0, 0, 255);
    lnv_gpu_buffer_destroy(f.dev, vb);
    lnv_gpu_buffer_destroy(f.dev, ib);
    render_fx_destroy(&f, __LINE__);
}

/* A uniform buffer in GPU memory, bound at offset 256, filled by an update; buffer copies. */
static void t_gpu_uniforms_and_copies(LnvGpuBackend backend)
{
    RenderFx f;
    static unsigned char px[RT_SIZE * RT_SIZE * 4];
    LnvGpuBufferDesc bd;
    LnvGpuBuffer ub = {0}, src = {0}, back = {0};
    LnvGpuBindGroupEntry e;
    LnvGpuBindGroupDesc g;
    LnvGpuTransient vt;
    LnvGpuCommandBuffer *cmd;
    Params p;
    uint32_t data[64], out[64], i;
    LNV_REQUIRE(render_fx_init(&f, backend));
    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = 272;   /* not a multiple of 256: D3D11 rounds its constant buffer up */
    bd.usage = LNV_GPU_BUFFER_UNIFORM | LNV_GPU_BUFFER_COPY_DST;
    bd.debug_name = "ubo";
    LNV_REQUIRE(lnv_gpu_buffer_create(f.dev, &bd, NULL, &ub) == LNV_OK);
    bd.byte_size = sizeof(data);
    bd.usage = LNV_GPU_BUFFER_COPY_SRC | LNV_GPU_BUFFER_COPY_DST;
    bd.debug_name = "src";
    LNV_REQUIRE(lnv_gpu_buffer_create(f.dev, &bd, NULL, &src) == LNV_OK);
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    bd.debug_name = "back";
    LNV_REQUIRE(lnv_gpu_buffer_create(f.dev, &bd, NULL, &back) == LNV_OK);
    for (i = 0; i < 64; ++i) data[i] = 0xC0FFEE00u + i;

    LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
    memset(&p, 0, sizeof(p));
    p.color[2] = 1.0f;
    p.color[3] = 1.0f;
    LNV_CHECK_OK(lnv_gpu_buffer_update(f.dev, ub, 256, &p, 16));   /* only `color`: offset stays 0 */
    LNV_CHECK_OK(lnv_gpu_buffer_update(f.dev, src, 0, data, sizeof(data)));
    LNV_REQUIRE(lnv_gpu_frame_alloc(f.dev, 6 * sizeof(Vtx), 16, &vt) == LNV_OK);
    render_quad((Vtx *)vt.data, -1, -1, 1, 1);
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f.dev, &cmd) == LNV_OK);
    lnv_gpu_cmd_copy_buffer(cmd, src, 0, back, 0, sizeof(data));
    LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
    cmd = render_begin_rt_pass(&f, 0, 0, 0, 1);
    LNV_REQUIRE(cmd != NULL);
    lnv_gpu_cmd_set_pipeline(cmd, f.color);
    lnv_gpu_cmd_set_vertex_buffer(cmd, 0, vt.buffer, vt.offset);
    memset(&e, 0, sizeof(e));
    e.binding = 0;
    e.buffer = ub;
    e.offset = 256;
    e.range = 16;   /* the shader reads 32: rejected below, then fixed */
    g.entries = &e;
    g.entry_count = 1;
    lnv_gpu_cmd_set_bind_group(cmd, 0, &g);
    lnv_gpu_cmd_draw(cmd, 6, 1, 0, 0);
    LNV_CHECK_EQ_INT(lnv_gpu_submit(f.dev, cmd), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(strstr(lnv_context_last_error(f.ctx), "binds 16 bytes; the shader reads 32") != NULL);
    cmd = render_begin_rt_pass(&f, 0, 0, 0, 1);
    LNV_REQUIRE(cmd != NULL);
    lnv_gpu_cmd_set_pipeline(cmd, f.color);
    lnv_gpu_cmd_set_vertex_buffer(cmd, 0, vt.buffer, vt.offset);
    e.range = 0;   /* to the end: 16 bytes are left after 256 ... */
    lnv_gpu_cmd_set_bind_group(cmd, 0, &g);
    lnv_gpu_cmd_draw(cmd, 6, 1, 0, 0);
    LNV_CHECK_EQ_INT(lnv_gpu_submit(f.dev, cmd), LNV_ERR_INVALID_ARGUMENT);   /* ... still less than 32 */
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    LNV_CHECK_OK(lnv_gpu_wait_idle(f.dev));
    LNV_CHECK_OK(lnv_gpu_buffer_read(f.dev, back, 0, out, sizeof(out)));
    LNV_CHECK(memcmp(out, data, sizeof(data)) == 0);
    lnv_gpu_buffer_destroy(f.dev, ub);

    /* now a buffer large enough: 512 bytes, color at 256, offset zeros after it */
    bd.byte_size = 512;
    bd.usage = LNV_GPU_BUFFER_UNIFORM | LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_GPU;
    bd.debug_name = "ubo2";
    LNV_REQUIRE(lnv_gpu_buffer_create(f.dev, &bd, NULL, &ub) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
    LNV_CHECK_OK(lnv_gpu_buffer_update(f.dev, ub, 256, &p, sizeof(p)));
    LNV_REQUIRE(lnv_gpu_frame_alloc(f.dev, 6 * sizeof(Vtx), 16, &vt) == LNV_OK);
    render_quad((Vtx *)vt.data, -1, -1, 1, 1);
    cmd = render_begin_rt_pass(&f, 0, 0, 0, 1);
    LNV_REQUIRE(cmd != NULL);
    lnv_gpu_cmd_set_pipeline(cmd, f.color);
    lnv_gpu_cmd_set_vertex_buffer(cmd, 0, vt.buffer, vt.offset);
    e.buffer = ub;
    e.range = 32;
    lnv_gpu_cmd_set_bind_group(cmd, 0, &g);
    lnv_gpu_cmd_draw(cmd, 6, 1, 0, 0);
    lnv_gpu_cmd_end_render_pass(cmd);
    LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    LNV_REQUIRE(render_read_rt(&f, px));
    CHECK_PX(px, 32, 32, 0, 0, 255, 255);
    lnv_gpu_buffer_destroy(f.dev, ub);
    lnv_gpu_buffer_destroy(f.dev, src);
    lnv_gpu_buffer_destroy(f.dev, back);
    render_fx_destroy(&f, __LINE__);
}

/* Many frames with temporary render targets and readbacks: frame completion, deferred
 * destruction and readback on the real backend. */
static void t_frames(LnvGpuBackend backend)
{
    RenderFx f;
    LnvGpuTextureDesc td;
    LnvGpuBufferDesc bd;
    LnvGpuBuffer rb = {0};
    uint32_t frame, bad = 0;
    LNV_REQUIRE(render_fx_init(&f, backend));
    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = LNV_GPU_FORMAT_BGRA8_UNORM;
    td.width = 16;
    td.height = 16;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = 256u * 16u;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    LNV_REQUIRE(lnv_gpu_buffer_create(f.dev, &bd, NULL, &rb) == LNV_OK);
    for (frame = 1; frame <= 300; ++frame) {
        LnvGpuTexture t = {0};
        LnvGpuCommandBuffer *cmd = NULL;
        LnvGpuColorAttachment att;
        LnvGpuRenderPassDesc rp;
        LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_texture_create(f.dev, &td, NULL, &t) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f.dev, &cmd) == LNV_OK);
        memset(&att, 0, sizeof(att));
        att.texture = t;
        att.clear[0] = (float)(frame % 256u) / 255.0f;   /* red channel encodes the frame */
        att.clear[3] = 1.0f;
        rp.color = &att;
        rp.color_count = 1;
        lnv_gpu_cmd_begin_render_pass(cmd, &rp);
        lnv_gpu_cmd_end_render_pass(cmd);
        if (frame % 50u == 0) lnv_gpu_cmd_copy_texture_to_buffer(cmd, t, NULL, rb, 0, 256);
        LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
        lnv_gpu_texture_destroy(f.dev, t);   /* still used by this frame: released later */
        LNV_REQUIRE(lnv_gpu_end_frame(f.dev) == LNV_OK);
        if (frame % 50u == 0) {
            unsigned char texel[4];
            LNV_REQUIRE(lnv_gpu_wait_idle(f.dev) == LNV_OK);
            LNV_REQUIRE(lnv_gpu_buffer_read(f.dev, rb, 256u * 7u + 4u * 9u, texel, 4) == LNV_OK);
            if (texel[2] != (unsigned char)(frame % 256u) || texel[3] != 255) bad++;   /* BGRA */
        }
    }
    LNV_CHECK_EQ_U64(bad, 0);
    lnv_gpu_buffer_destroy(f.dev, rb);
    render_fx_destroy(&f, __LINE__);
}

/* Face culling: with FRONT_CCW and CULL_BACK, a triangle counter-clockwise on screen is drawn and a
 * clockwise one is not, on every backend (Vulkan flips its viewport; the winding must not flip). */
static void t_cull_winding(LnvGpuBackend backend)
{
    RenderFx f;
    static unsigned char px[RT_SIZE * RT_SIZE * 4];
    static const LnvGpuVertexBufferLayout vb = {16, LNV_GPU_STEP_VERTEX};
    static const LnvGpuVertexAttribute attrs[] = {{0, LNV_GPU_VERTEX_FLOAT2, 0, 0}, {1, LNV_GPU_VERTEX_FLOAT2, 8, 0}};
    /* left: counter-clockwise as seen (NDC y up); right: clockwise */
    static const Vtx tris[6] = {{-0.9f, -0.9f, 0, 0}, {-0.1f, -0.9f, 0, 0}, {-0.5f, 0.9f, 0, 0},
                                {0.1f, -0.9f, 0, 0},  {0.5f, 0.9f, 0, 0},   {0.9f, -0.9f, 0, 0}};
    LnvGpuPipelineDesc pd;
    LnvGpuColorTarget t;
    LnvGpuPipeline pipe = {0};
    LnvGpuTransient vt;
    LnvGpuCommandBuffer *cmd;
    Params p;
    LNV_REQUIRE(render_fx_init(&f, backend));
    memset(&pd, 0, sizeof(pd));
    memset(&t, 0, sizeof(t));
    t.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    pd.size = (uint32_t)sizeof(pd);
    pd.vertex_shader = f.vs;
    pd.fragment_shader = f.ps_color;
    pd.vertex_buffers = &vb;
    pd.vertex_buffer_count = 1;
    pd.attributes = attrs;
    pd.attribute_count = 2;
    pd.cull_mode = LNV_GPU_CULL_BACK;
    pd.front_face = LNV_GPU_FRONT_CCW;
    pd.color_targets = &t;
    pd.color_target_count = 1;
    pd.debug_name = "cull-back";
    LNV_REQUIRE(lnv_gpu_pipeline_create(f.dev, &pd, &pipe) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_frame_alloc(f.dev, sizeof(tris), 16, &vt) == LNV_OK);
    memcpy(vt.data, tris, sizeof(tris));
    cmd = render_begin_rt_pass(&f, 0, 0, 0, 1);
    LNV_REQUIRE(cmd != NULL);
    lnv_gpu_cmd_set_pipeline(cmd, pipe);
    lnv_gpu_cmd_set_vertex_buffer(cmd, 0, vt.buffer, vt.offset);
    memset(&p, 0, sizeof(p));
    p.color[0] = p.color[1] = p.color[3] = 1.0f;
    lnv_gpu_cmd_push_uniforms(cmd, 0, 0, &p, sizeof(p));
    lnv_gpu_cmd_draw(cmd, 6, 1, 0, 0);
    lnv_gpu_cmd_end_render_pass(cmd);
    LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    LNV_REQUIRE(render_read_rt(&f, px));
    CHECK_PX(px, 16, 48, 255, 255, 0, 255);   /* inside the left (counter-clockwise) triangle */
    CHECK_PX(px, 48, 48, 0, 0, 0, 255);       /* the right (clockwise) one was culled */
    lnv_gpu_pipeline_destroy(f.dev, pipe);
    render_fx_destroy(&f, __LINE__);
}

typedef struct ArrayInst {
    float ox, oy, sx, sy;
    float layer;
} ArrayInst;

static void fill_solid(unsigned char *dst, uint32_t count, unsigned char r, unsigned char g, unsigned char b, unsigned char a)
{
    uint32_t i;
    for (i = 0; i < count; ++i) {
        dst[i * 4u + 0u] = r;
        dst[i * 4u + 1u] = g;
        dst[i * 4u + 2u] = b;
        dst[i * 4u + 3u] = a;
    }
}

/* 2D texture arrays (RFC-0005): initial upload across 4 layers, instanced sampling, single-layer
 * 2D_ARRAY view, per-layer texture_update and readback (mip 0 and mip 1), and device loss recovery. */
static void t_texture_array(LnvGpuBackend backend)
{
    RenderFx f;
    static unsigned char px[RT_SIZE * RT_SIZE * 4];
    static const LnvGpuVertexBufferLayout vbs[2] = {{16, LNV_GPU_STEP_VERTEX}, {20, LNV_GPU_STEP_INSTANCE}};
    static const LnvGpuVertexAttribute attrs[4] = {
        {0, LNV_GPU_VERTEX_FLOAT2, 0, 0},
        {1, LNV_GPU_VERTEX_FLOAT2, 8, 0},
        {2, LNV_GPU_VERTEX_FLOAT4, 0, 1},
        {3, LNV_GPU_VERTEX_FLOAT, 16, 1},
    };
    /* Four instances placing layers 0..3 into TL, TR, BL, BR quadrants of f.rt (64x64). */
    static const ArrayInst quads4[4] = {
        {-0.5f, 0.5f, 0.5f, 0.5f, 0.0f},
        {0.5f, 0.5f, 0.5f, 0.5f, 1.0f},
        {-0.5f, -0.5f, 0.5f, 0.5f, 2.0f},
        {0.5f, -0.5f, 0.5f, 0.5f, 3.0f},
    };
    static const ArrayInst quad1 = {0.0f, 0.0f, 1.0f, 1.0f, 0.0f};
    unsigned char layers[4][4 * 4 * 4];
    unsigned char upd_cyan[4 * 4 * 4], upd_white[4 * 4 * 4], upd_mip1[2 * 2 * 4], one_mag[4 * 4 * 4];
    unsigned char rb_slice[256 * 4];
    LnvGpuTextureData init4[4], init1;
    LnvGpuTextureDesc td;
    LnvGpuTexture arr4 = {0}, arr1 = {0};
    LnvGpuBuffer rb = {0};
    LnvGpuBufferDesc bd;
    LnvGpuShader vs_arr = {0}, ps_arr = {0};
    LnvGpuPipeline pipe = {0};
    LnvGpuPipelineDesc pd;
    LnvGpuColorTarget ct;
    LnvGpuTransient vt, it;
    LnvGpuCommandBuffer *cmd;
    LnvGpuBindGroupEntry e[2];
    LnvGpuBindGroupDesc bg;
    uint32_t i;
    LNV_REQUIRE(render_fx_init(&f, backend));

    vs_arr = render_shader(f.dev, lnv_shader_basic_vs_array);
    ps_arr = render_shader(f.dev, lnv_shader_basic_ps_tex_array);
    LNV_REQUIRE(vs_arr.id != 0 && ps_arr.id != 0);
    memset(&pd, 0, sizeof(pd));
    memset(&ct, 0, sizeof(ct));
    ct.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    pd.size = (uint32_t)sizeof(pd);
    pd.vertex_shader = vs_arr;
    pd.fragment_shader = ps_arr;
    pd.vertex_buffers = vbs;
    pd.vertex_buffer_count = 2;
    pd.attributes = attrs;
    pd.attribute_count = 4;
    pd.color_targets = &ct;
    pd.color_target_count = 1;
    pd.debug_name = "tex-array";
    LNV_REQUIRE(lnv_gpu_pipeline_create(f.dev, &pd, &pipe) == LNV_OK);

    fill_solid(layers[0], 16, 220, 30, 30, 255);    /* red */
    fill_solid(layers[1], 16, 30, 200, 40, 255);    /* green */
    fill_solid(layers[2], 16, 40, 80, 230, 255);    /* blue */
    fill_solid(layers[3], 16, 240, 210, 20, 255);   /* yellow */
    for (i = 0; i < 4; ++i) {
        init4[i].data = layers[i];
        init4[i].row_pitch = 16;
    }
    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.width = 4;
    td.height = 4;
    td.mip_levels = 2;
    td.usage = LNV_GPU_TEXTURE_SAMPLED | LNV_GPU_TEXTURE_COPY_DST | LNV_GPU_TEXTURE_COPY_SRC;
    td.dimension = LNV_GPU_TEXTURE_DIMENSION_2D_ARRAY;
    td.array_layers = 4;
    td.debug_name = "arr4";
    LNV_REQUIRE(lnv_gpu_texture_create(f.dev, &td, init4, &arr4) == LNV_OK);

    /* Draw 4 instances sampling layers 0..3 from initial data. */
    LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_frame_alloc(f.dev, 6 * sizeof(Vtx), 16, &vt) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_frame_alloc(f.dev, sizeof(quads4), 16, &it) == LNV_OK);
    render_quad((Vtx *)vt.data, -1.0f, -1.0f, 1.0f, 1.0f);
    memcpy(it.data, quads4, sizeof(quads4));
    cmd = render_begin_rt_pass(&f, 0, 0, 0, 1);
    LNV_REQUIRE(cmd != NULL);
    lnv_gpu_cmd_set_pipeline(cmd, pipe);
    lnv_gpu_cmd_set_vertex_buffer(cmd, 0, vt.buffer, vt.offset);
    lnv_gpu_cmd_set_vertex_buffer(cmd, 1, it.buffer, it.offset);
    memset(e, 0, sizeof(e));
    e[0].binding = 1;
    e[0].sampler = f.nearest;
    e[1].binding = 2;
    e[1].texture = arr4;
    bg.entries = e;
    bg.entry_count = 2;
    lnv_gpu_cmd_set_bind_group(cmd, 1, &bg);
    lnv_gpu_cmd_draw(cmd, 6, 4, 0, 0);
    lnv_gpu_cmd_end_render_pass(cmd);
    LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    LNV_REQUIRE(render_read_rt(&f, px));
    CHECK_PX(px, 16, 16, 220, 30, 30, 255);    /* TL = layer 0 */
    CHECK_PX(px, 48, 16, 30, 200, 40, 255);    /* TR = layer 1 */
    CHECK_PX(px, 16, 48, 40, 80, 230, 255);    /* BL = layer 2 */
    CHECK_PX(px, 48, 48, 240, 210, 20, 255);   /* BR = layer 3 */

    /* 1-layer 2D_ARRAY must still get a Texture2DArray view (RFC-0005). */
    fill_solid(one_mag, 16, 210, 40, 190, 255);
    init1.data = one_mag;
    init1.row_pitch = 16;
    td.mip_levels = 1;
    td.array_layers = 1;
    td.debug_name = "arr1";
    LNV_REQUIRE(lnv_gpu_texture_create(f.dev, &td, &init1, &arr1) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_frame_alloc(f.dev, 6 * sizeof(Vtx), 16, &vt) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_frame_alloc(f.dev, sizeof(quad1), 16, &it) == LNV_OK);
    render_quad((Vtx *)vt.data, -1.0f, -1.0f, 1.0f, 1.0f);
    memcpy(it.data, &quad1, sizeof(quad1));
    cmd = render_begin_rt_pass(&f, 0, 0, 0, 1);
    LNV_REQUIRE(cmd != NULL);
    lnv_gpu_cmd_set_pipeline(cmd, pipe);
    lnv_gpu_cmd_set_vertex_buffer(cmd, 0, vt.buffer, vt.offset);
    lnv_gpu_cmd_set_vertex_buffer(cmd, 1, it.buffer, it.offset);
    e[1].texture = arr1;
    lnv_gpu_cmd_set_bind_group(cmd, 1, &bg);
    lnv_gpu_cmd_draw(cmd, 6, 1, 0, 0);
    lnv_gpu_cmd_end_render_pass(cmd);
    LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    LNV_REQUIRE(render_read_rt(&f, px));
    CHECK_PX(px, 32, 32, 210, 40, 190, 255);

    /* Per-layer texture_update (mip 0 on layers 1 and 3, mip 1 on layer 2) + per-layer readback. */
    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = 256u * 4u * 5u;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    bd.debug_name = "arr-rb";
    LNV_REQUIRE(lnv_gpu_buffer_create(f.dev, &bd, NULL, &rb) == LNV_OK);
    fill_solid(upd_cyan, 16, 20, 230, 240, 255);
    fill_solid(upd_white, 16, 250, 250, 250, 255);
    fill_solid(upd_mip1, 4, 150, 60, 200, 255);
    LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
    {
        LnvGpuTextureRegion reg;
        memset(&reg, 0, sizeof(reg));
        reg.layer = 1;
        LNV_CHECK_OK(lnv_gpu_texture_update(f.dev, arr4, &reg, upd_cyan, 16));
        reg.layer = 3;
        LNV_CHECK_OK(lnv_gpu_texture_update(f.dev, arr4, &reg, upd_white, 16));
        reg.mip = 1;
        reg.layer = 2;
        LNV_CHECK_OK(lnv_gpu_texture_update(f.dev, arr4, &reg, upd_mip1, 8));
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f.dev, &cmd) == LNV_OK);
        for (i = 0; i < 4; ++i) {
            memset(&reg, 0, sizeof(reg));
            reg.layer = i;
            lnv_gpu_cmd_copy_texture_to_buffer(cmd, arr4, &reg, rb, (uint64_t)i * 1024u, 256);
        }
        memset(&reg, 0, sizeof(reg));
        reg.mip = 1;
        reg.layer = 2;
        lnv_gpu_cmd_copy_texture_to_buffer(cmd, arr4, &reg, rb, 4096u, 256);
        LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
    }
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    LNV_REQUIRE(lnv_gpu_wait_idle(f.dev) == LNV_OK);
    for (i = 0; i < 4; ++i) {
        const unsigned char *exp = i == 0 ? layers[0] : i == 1 ? upd_cyan : i == 2 ? layers[2] : upd_white;
        LNV_CHECK_OK(lnv_gpu_buffer_read(f.dev, rb, (uint64_t)i * 1024u, rb_slice, sizeof(rb_slice)));
        LNV_CHECK(memcmp(rb_slice, exp, 16) == 0);
        LNV_CHECK(memcmp(rb_slice + 256 * 3, exp + 16 * 3, 16) == 0);
    }
    LNV_CHECK_OK(lnv_gpu_buffer_read(f.dev, rb, 4096u, rb_slice, 512));
    LNV_CHECK(memcmp(rb_slice, upd_mip1, 8) == 0);
    LNV_CHECK(memcmp(rb_slice + 256, upd_mip1 + 8, 8) == 0);

    /* Device loss recovery: arr4 handle survives with dimension/layers preserved and renders after re-upload. */
    LNV_CHECK_OK(lnv_gpu_device_simulate_loss(f.dev));
    LNV_CHECK_OK(lnv_gpu_device_recover(f.dev));
    {
        LnvGpuTextureDesc got;
        LNV_CHECK_OK(lnv_gpu_texture_desc(f.dev, arr4, &got));
        LNV_CHECK(got.dimension == LNV_GPU_TEXTURE_DIMENSION_2D_ARRAY && got.array_layers == 4 && got.mip_levels == 2);
    }
    LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
    for (i = 0; i < 4; ++i) {
        LnvGpuTextureRegion reg;
        memset(&reg, 0, sizeof(reg));
        reg.layer = i;
        LNV_CHECK_OK(lnv_gpu_texture_update(f.dev, arr4, &reg, layers[(i + 1u) % 4u], 16));
    }
    LNV_REQUIRE(lnv_gpu_frame_alloc(f.dev, 6 * sizeof(Vtx), 16, &vt) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_frame_alloc(f.dev, sizeof(quads4), 16, &it) == LNV_OK);
    render_quad((Vtx *)vt.data, -1.0f, -1.0f, 1.0f, 1.0f);
    memcpy(it.data, quads4, sizeof(quads4));
    cmd = render_begin_rt_pass(&f, 0, 0, 0, 1);
    LNV_REQUIRE(cmd != NULL);
    lnv_gpu_cmd_set_pipeline(cmd, pipe);
    lnv_gpu_cmd_set_vertex_buffer(cmd, 0, vt.buffer, vt.offset);
    lnv_gpu_cmd_set_vertex_buffer(cmd, 1, it.buffer, it.offset);
    e[1].texture = arr4;
    lnv_gpu_cmd_set_bind_group(cmd, 1, &bg);
    lnv_gpu_cmd_draw(cmd, 6, 4, 0, 0);
    lnv_gpu_cmd_end_render_pass(cmd);
    LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    LNV_REQUIRE(render_read_rt(&f, px));
    CHECK_PX(px, 16, 16, 30, 200, 40, 255);    /* rotated: layer 0 has green */
    CHECK_PX(px, 48, 16, 40, 80, 230, 255);    /* layer 1 has blue */
    CHECK_PX(px, 16, 48, 240, 210, 20, 255);   /* layer 2 has yellow */
    CHECK_PX(px, 48, 48, 220, 30, 30, 255);    /* layer 3 has red */

    lnv_gpu_buffer_destroy(f.dev, rb);
    lnv_gpu_texture_destroy(f.dev, arr1);
    lnv_gpu_texture_destroy(f.dev, arr4);
    lnv_gpu_pipeline_destroy(f.dev, pipe);
    lnv_gpu_shader_destroy(f.dev, ps_arr);
    lnv_gpu_shader_destroy(f.dev, vs_arr);
    render_fx_destroy(&f, __LINE__);
}

/* RFC-0005: GPU timestamps and scopes on real backends (WARP and lavapipe). */
static void t_timing(LnvGpuBackend backend)
{
    RenderFx f;
    LnvGpuCaps caps;
    LnvGpuFrameInfo info;
    LnvGpuFrameTiming ft;
    LnvGpuTimingScope scopes[8];
    LnvGpuCommandBuffer *cmd;
    LnvGpuTransient vt;
    LnvGpuColorAttachment att;
    LnvGpuRenderPassDesc rp;
    Params p;
    uint32_t i;
    LNV_REQUIRE(render_fx_init(&f, backend));
    lnv_gpu_device_caps(f.dev, &caps);
    if (!caps.timestamp_queries) {
        const char *opt = getenv("LNV_TEST_TIMESTAMPS_OPTIONAL");
        /* Per RFC-0005: verify LNV_ERR_UNSUPPORTED on devices without timestamp queries, then
         * fail unless LNV_TEST_TIMESTAMPS_OPTIONAL=1 explicitly allows skipping. */
        LNV_CHECK_EQ_INT(lnv_gpu_set_timing(f.dev, true), LNV_ERR_UNSUPPORTED);
        if (opt != NULL && strcmp(opt, "1") == 0) {
            printf("  SKIP gpu.%s.timing (RFC-0005, LNV_TEST_TIMESTAMPS_OPTIONAL=1): timestamp_queries is false\n",
                   lnv_gpu_backend_name(backend));
        } else {
            lnv_test_failf(__FILE__, __LINE__,
                           "timestamp_queries is false; set LNV_TEST_TIMESTAMPS_OPTIONAL=1 on devices without timestamp queries");
        }
        render_fx_destroy(&f, __LINE__);
        return;
    }

    LNV_CHECK_OK(lnv_gpu_set_timing(f.dev, true));

    /* Frame 1: outer scope containing an empty inner scope and a heavy 1000-draw inner scope. */
    LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, &info) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_frame_alloc(f.dev, 6 * sizeof(Vtx), 16, &vt) == LNV_OK);
    render_quad((Vtx *)vt.data, -1.0f, -1.0f, 1.0f, 1.0f);
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f.dev, &cmd) == LNV_OK);
    lnv_gpu_cmd_begin_timing(cmd, "frame_outer");

    lnv_gpu_cmd_begin_timing(cmd, "empty_scope");
    lnv_gpu_cmd_end_timing(cmd);

    lnv_gpu_cmd_begin_timing(cmd, "heavy_1000_draws");
    memset(&att, 0, sizeof(att));
    att.texture = f.rt;
    att.load = LNV_GPU_LOAD_CLEAR;
    att.store = LNV_GPU_STORE_STORE;
    att.clear[3] = 1.0f;
    rp.color = &att;
    rp.color_count = 1;
    lnv_gpu_cmd_begin_render_pass(cmd, &rp);
    lnv_gpu_cmd_set_pipeline(cmd, f.color);
    lnv_gpu_cmd_set_vertex_buffer(cmd, 0, vt.buffer, vt.offset);
    memset(&p, 0, sizeof(p));
    p.color[0] = 0.25f;
    p.color[1] = 0.75f;
    p.color[2] = 0.5f;
    p.color[3] = 1.0f;
    lnv_gpu_cmd_push_uniforms(cmd, 0, 0, &p, sizeof(p));
    for (i = 0; i < 1000u; ++i) {
        lnv_gpu_cmd_draw(cmd, 6, 1, 0, 0);
    }
    lnv_gpu_cmd_end_render_pass(cmd);
    lnv_gpu_cmd_end_timing(cmd);

    lnv_gpu_cmd_end_timing(cmd);
    LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    LNV_REQUIRE(lnv_gpu_wait_idle(f.dev) == LNV_OK);

    LNV_CHECK_OK(lnv_gpu_frame_timing(f.dev, info.frame, &ft, scopes, 8));
    printf("  timing: gpu_ns=%llu empty=%llu heavy=%llu\n", (unsigned long long)ft.gpu_ns,
           (unsigned long long)(scopes[1].end_ns - scopes[1].begin_ns),
           (unsigned long long)(scopes[2].end_ns - scopes[2].begin_ns));
    LNV_CHECK_EQ_U64(ft.frame, info.frame);
    LNV_CHECK(ft.gpu_ns > 0);
    LNV_CHECK_EQ_U64(ft.scope_count, 3);
    LNV_CHECK_EQ_U64(ft.dropped_scopes, 0);
    LNV_CHECK(strcmp(scopes[0].label, "frame_outer") == 0 && scopes[0].depth == 0);
    LNV_CHECK(strcmp(scopes[1].label, "empty_scope") == 0 && scopes[1].depth == 1);
    LNV_CHECK(strcmp(scopes[2].label, "heavy_1000_draws") == 0 && scopes[2].depth == 1);
    for (i = 0; i < 3; ++i) {
        LNV_CHECK(scopes[i].begin_ns <= scopes[i].end_ns);
        LNV_CHECK(scopes[i].end_ns <= ft.gpu_ns);
    }
    LNV_CHECK(scopes[0].begin_ns <= scopes[1].begin_ns && scopes[1].end_ns <= scopes[2].begin_ns &&
              scopes[2].end_ns <= scopes[0].end_ns);
    LNV_CHECK((scopes[2].end_ns - scopes[2].begin_ns) > (scopes[1].end_ns - scopes[1].begin_ns));

    /* Frame 2: empty frame (0 executes) -> LNV_OK with gpu_ns = 0, scope_count = 0. */
    LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, &info) == LNV_OK);
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    LNV_REQUIRE(lnv_gpu_wait_idle(f.dev) == LNV_OK);
    LNV_CHECK_OK(lnv_gpu_frame_timing(f.dev, info.frame, &ft, scopes, 8));
    LNV_CHECK_EQ_U64(ft.frame, info.frame);
    LNV_CHECK_EQ_U64(ft.gpu_ns, 0);
    LNV_CHECK_EQ_U64(ft.scope_count, 0);
    LNV_CHECK_EQ_U64(ft.dropped_scopes, 0);

    /* Device loss + recovery recreates timing queries and continues measuring. */
    LNV_CHECK_OK(lnv_gpu_device_simulate_loss(f.dev));
    LNV_CHECK_EQ_INT(lnv_gpu_frame_timing(f.dev, info.frame, &ft, NULL, 0), LNV_ERR_NOT_FOUND);
    LNV_CHECK_OK(lnv_gpu_device_recover(f.dev));
    LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, &info) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_frame_alloc(f.dev, 6 * sizeof(Vtx), 16, &vt) == LNV_OK);
    render_quad((Vtx *)vt.data, -1.0f, -1.0f, 1.0f, 1.0f);
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f.dev, &cmd) == LNV_OK);
    lnv_gpu_cmd_begin_timing(cmd, "after_recover");
    lnv_gpu_cmd_begin_render_pass(cmd, &rp);
    lnv_gpu_cmd_set_pipeline(cmd, f.color);
    lnv_gpu_cmd_set_vertex_buffer(cmd, 0, vt.buffer, vt.offset);
    lnv_gpu_cmd_push_uniforms(cmd, 0, 0, &p, sizeof(p));
    for (i = 0; i < 64u; ++i) lnv_gpu_cmd_draw(cmd, 6, 1, 0, 0);
    lnv_gpu_cmd_end_render_pass(cmd);
    lnv_gpu_cmd_end_timing(cmd);
    LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    LNV_REQUIRE(lnv_gpu_wait_idle(f.dev) == LNV_OK);
    LNV_CHECK_OK(lnv_gpu_frame_timing(f.dev, info.frame, &ft, scopes, 8));
    LNV_CHECK(ft.gpu_ns > 0 && ft.scope_count == 1 && strcmp(scopes[0].label, "after_recover") == 0);
    LNV_CHECK(scopes[0].begin_ns <= scopes[0].end_ns && scopes[0].end_ns <= ft.gpu_ns);

    render_fx_destroy(&f, __LINE__);
}

#define RENDER_TESTS(X) \
    X(clear)            \
    X(uniform_quad)     \
    X(texture)          \
    X(indexed_scissor_blend) \
    X(gpu_uniforms_and_copies) \
    X(frames)           \
    X(cull_winding)     \
    X(texture_array)    \
    X(timing)

#if defined(LNV_TEST_D3D11)
#  define D3D11_WRAP(name) static void d3d11_##name(void) { t_##name(LNV_GPU_BACKEND_D3D11); }
RENDER_TESTS(D3D11_WRAP)
#  define D3D11_ENTRY(name) {"gpu.d3d11." #name, d3d11_##name},
LNV_TEST_SUITE(gpu_render_d3d11) = {RENDER_TESTS(D3D11_ENTRY)};
LNV_TEST_SUITE_COUNT(gpu_render_d3d11);
#endif

#if defined(LNV_TEST_VULKAN)
#  define VULKAN_WRAP(name)                                              \
    static void vulkan_##name(void)                                      \
    {                                                                    \
        if (!render_skip(LNV_GPU_BACKEND_VULKAN)) t_##name(LNV_GPU_BACKEND_VULKAN); \
    }
RENDER_TESTS(VULKAN_WRAP)
#  define VULKAN_ENTRY(name) {"gpu.vulkan." #name, vulkan_##name},
LNV_TEST_SUITE(gpu_render_vulkan) = {RENDER_TESTS(VULKAN_ENTRY)};
LNV_TEST_SUITE_COUNT(gpu_render_vulkan);
#endif

#if defined(LNV_TEST_METAL)
/* Standalone Metal device creation, SOFTWARE rejection (RFC-0006), AUTO selection, caps, and recovery. */
static void metal_device(void)
{
    RenderFx f;
    LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();
    LnvGpuDevice *dev = NULL;
    LnvGpuCaps caps;
    static unsigned char px[RT_SIZE * RT_SIZE * 4];
    LnvGpuCommandBuffer *cmd;
    LNV_REQUIRE(render_fx_init(&f, LNV_GPU_BACKEND_METAL));
    lnv_gpu_device_caps(f.dev, &caps);
    LNV_CHECK(caps.backend == LNV_GPU_BACKEND_METAL && caps.shader_format == LNV_GPU_SHADER_MSL);
    LNV_CHECK(!caps.software && caps.device_name[0] != '\0');
    LNV_CHECK(caps.max_texture_2d >= 8192u && caps.max_texture_array_layers >= 256u);
    LNV_CHECK(caps.uniform_offset_alignment == 256u && !caps.timestamp_queries);

    /* SOFTWARE is unsupported on Metal (RFC-0006). */
    dd.backend = LNV_GPU_BACKEND_METAL;
    dd.flags = LNV_GPU_DEVICE_SOFTWARE;
    LNV_CHECK_EQ_INT(lnv_gpu_device_create(f.ctx, &dd, &dev), LNV_ERR_UNSUPPORTED);
    LNV_CHECK(dev == NULL);

    /* AUTO picks Metal on Apple platforms. */
    dd = lnv_gpu_device_desc_default();
    dd.backend = LNV_GPU_BACKEND_AUTO;
    LNV_REQUIRE(lnv_gpu_device_create(f.ctx, &dd, &dev) == LNV_OK);
    lnv_gpu_device_caps(dev, &caps);
    LNV_CHECK(caps.backend == LNV_GPU_BACKEND_METAL);
    lnv_gpu_device_destroy(dev);

    /* Two rounds of simulated loss + recover: live handles stay valid and render afterwards. */
    {
        int round;
        for (round = 1; round <= 2; ++round) {
            LNV_CHECK_OK(lnv_gpu_device_simulate_loss(f.dev));
            LNV_CHECK_OK(lnv_gpu_device_recover(f.dev));
            LNV_CHECK_EQ_U64(lnv_gpu_device_generation(f.dev), (uint64_t)round);
            LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
            cmd = render_begin_rt_pass(&f, round == 1 ? 0.5f : 0.25f, 0.75f, 0.25f, 1.0f);
            LNV_REQUIRE(cmd != NULL);
            lnv_gpu_cmd_end_render_pass(cmd);
            LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
            LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
            LNV_REQUIRE(render_read_rt(&f, px));
            CHECK_PX(px, 32, 32, round == 1 ? 128 : 64, 191, 64, 255);
        }
    }
    render_fx_destroy(&f, __LINE__);
}

#  define METAL_WRAP(name) static void metal_##name(void) { t_##name(LNV_GPU_BACKEND_METAL); }
RENDER_TESTS(METAL_WRAP)
#  define METAL_ENTRY(name) {"gpu.metal." #name, metal_##name},
LNV_TEST_SUITE(gpu_render_metal) = {
    {"gpu.metal.device", metal_device},
    RENDER_TESTS(METAL_ENTRY)
};
LNV_TEST_SUITE_COUNT(gpu_render_metal);
#endif
