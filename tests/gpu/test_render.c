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
#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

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
    bool use_bgra;
    LNV_REQUIRE(render_fx_init(&f, backend));
    use_bgra = (lnv_gpu_device_format_features(f.dev, LNV_GPU_FORMAT_BGRA8_UNORM) & LNV_GPU_FORMAT_FEATURE_RENDER_TARGET) != 0u;
    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = use_bgra ? LNV_GPU_FORMAT_BGRA8_UNORM : LNV_GPU_FORMAT_RGBA8_UNORM;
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
        rp = lnv_gpu_render_pass_desc_default();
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
            if (texel[use_bgra ? 2 : 0] != (unsigned char)(frame % 256u) || texel[3] != 255) bad++;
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
/* A device that can only time whole frames (Metal, OpenGL). */
static void timing_of_frames(LnvGpuBackend backend, RenderFx *f)
{
    LnvGpuFrameTiming ft;
    LnvGpuTimingScope scope;
    uint32_t round, measured = 0u;
    LNV_CHECK_OK(lnv_gpu_set_timing(f->dev, true));
    for (round = 0u; round < 12u; ++round) {
        LnvGpuFrameInfo info;
        LnvGpuCommandBuffer *cmd = NULL;
        LnvGpuTransient vt;
        LnvGpuColorAttachment att;
        LnvGpuRenderPassDesc rp;
        Params p;
        LnvResult r;
        uint32_t i;
        if (round == 6u) {      /* the queries are gone with the device, and come back with it */
            LNV_CHECK_OK(lnv_gpu_device_simulate_loss(f->dev));
            LNV_REQUIRE(lnv_gpu_device_recover(f->dev) == LNV_OK);
        }
        LNV_REQUIRE(lnv_gpu_begin_frame(f->dev, &info) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_frame_alloc(f->dev, 6 * sizeof(Vtx), 16, &vt) == LNV_OK);
        render_quad((Vtx *)vt.data, -1.0f, -1.0f, 1.0f, 1.0f);
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f->dev, &cmd) == LNV_OK);
        memset(&att, 0, sizeof(att));
        att.texture = f->rt;
        att.load = LNV_GPU_LOAD_CLEAR;
        att.store = LNV_GPU_STORE_STORE;
        rp = lnv_gpu_render_pass_desc_default();
        rp.color = &att;
        rp.color_count = 1;
        memset(&p, 0, sizeof(p));
        p.color[3] = 1.0f;
        lnv_gpu_cmd_begin_timing(cmd, "dropped");
        lnv_gpu_cmd_begin_render_pass(cmd, &rp);
        lnv_gpu_cmd_set_pipeline(cmd, f->color);
        lnv_gpu_cmd_set_vertex_buffer(cmd, 0, vt.buffer, vt.offset);
        lnv_gpu_cmd_push_uniforms(cmd, 0, 0, &p, sizeof(p));
        for (i = 0; i < 1000u; ++i) lnv_gpu_cmd_draw(cmd, 6, 1, 0, 0);
        lnv_gpu_cmd_end_render_pass(cmd);
        lnv_gpu_cmd_end_timing(cmd);
        LNV_CHECK_OK(lnv_gpu_submit(f->dev, cmd));
        LNV_CHECK_OK(lnv_gpu_end_frame(f->dev));
        LNV_REQUIRE(lnv_gpu_wait_idle(f->dev) == LNV_OK);
        r = lnv_gpu_frame_timing(f->dev, info.frame, &ft, &scope, 1u);
        LNV_CHECK(r == LNV_OK || r == LNV_ERR_NOT_FOUND);       /* the clock of a GPU may change its speed meanwhile */
        if (r == LNV_OK) {
            measured |= round < 6u ? 1u : 2u;
            LNV_CHECK(ft.gpu_ns > 0u && ft.gpu_ns < 10000000000u && ft.scope_count == 0u && ft.dropped_scopes == 1u);
            if (round == 5u || round == 11u) printf("  timing of frames (%s): gpu_ns=%llu\n", lnv_gpu_backend_name(backend), (unsigned long long)ft.gpu_ns);
        }
    }
    LNV_CHECK_EQ_INT(measured, 3);
    LNV_CHECK_OK(lnv_gpu_set_timing(f->dev, false));
}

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
    caps = lnv_gpu_caps_init();
    LNV_REQUIRE(lnv_gpu_device_caps(f.dev, &caps) == LNV_OK);
    if (!caps.timestamp_queries) {
        const char *opt = getenv("LNV_TEST_TIMESTAMPS_OPTIONAL");
        if ((caps.features & LNV_GPU_FEAT_FRAME_TIMING) != 0u) {
            timing_of_frames(backend, &f);
            render_fx_destroy(&f, __LINE__);
            return;
        }
        LNV_CHECK(backend != LNV_GPU_BACKEND_METAL);
        /* Per RFC-0005 / ADR-0020 §5: verify LNV_ERR_UNSUPPORTED on devices without timestamp queries.
         * GLES 3.0 core has no timestamp queries by design; other backends require LNV_TEST_TIMESTAMPS_OPTIONAL=1. */
        LNV_CHECK_EQ_INT(lnv_gpu_set_timing(f.dev, true), LNV_ERR_UNSUPPORTED);
        if (backend == LNV_GPU_BACKEND_GLES3 || (opt != NULL && strcmp(opt, "1") == 0)) {
            printf("  SKIP gpu.%s.timing (RFC-0005): timestamp_queries is false\n",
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
    rp = lnv_gpu_render_pass_desc_default();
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

static void t_shader_format_pruning(LnvGpuBackend backend)
{
    LnvGpuShaderDesc d;
    LnvGpuShaderFormat active = LNV_GPU_SHADER_NONE;
    if (backend == LNV_GPU_BACKEND_D3D11) active = LNV_GPU_SHADER_DXBC;
    else if (backend == LNV_GPU_BACKEND_D3D12) active = LNV_GPU_SHADER_DXIL;
    else if (backend == LNV_GPU_BACKEND_VULKAN) active = LNV_GPU_SHADER_SPIRV;
    else if (backend == LNV_GPU_BACKEND_METAL) active = LNV_GPU_SHADER_MSL;
    else if (backend == LNV_GPU_BACKEND_GLES3) {
#if defined(LNV_GPU_HAS_GLES3_ES)
        active = LNV_GPU_SHADER_GLSL_ES3;
#elif defined(LNV_GPU_HAS_GLES3_330)
        active = LNV_GPU_SHADER_GLSL_330;
#endif
    }
    LNV_REQUIRE(active != LNV_GPU_SHADER_NONE);

    memset(&d, 0, sizeof(d));
    LNV_CHECK(lnv_shader_basic_vs_main(active, &d));
    LNV_CHECK(d.code != NULL && d.code_size > 0u);

#if defined(LNV_GPU_HAS_D3D11) || defined(LNV_GPU_HAS_D3D12) || defined(LNV_GPU_HAS_VULKAN) || defined(LNV_GPU_HAS_METAL) || defined(LNV_GPU_HAS_GLES3)
#  if !defined(LNV_GPU_HAS_D3D11)
    LNV_CHECK(!lnv_shader_basic_vs_main(LNV_GPU_SHADER_DXBC, &d));
    LNV_CHECK(d.code == NULL && d.code_size == 0u);
#  endif
#  if !defined(LNV_GPU_HAS_D3D12)
    LNV_CHECK(!lnv_shader_basic_vs_main(LNV_GPU_SHADER_DXIL, &d));
    LNV_CHECK(d.code == NULL && d.code_size == 0u);
#  endif
#  if !defined(LNV_GPU_HAS_VULKAN)
    LNV_CHECK(!lnv_shader_basic_vs_main(LNV_GPU_SHADER_SPIRV, &d));
    LNV_CHECK(d.code == NULL && d.code_size == 0u);
#  endif
#  if !defined(LNV_GPU_HAS_METAL)
    LNV_CHECK(!lnv_shader_basic_vs_main(LNV_GPU_SHADER_MSL, &d));
    LNV_CHECK(d.code == NULL && d.code_size == 0u);
#  endif
#  if !defined(LNV_GPU_HAS_GLES3_ES)
    LNV_CHECK(!lnv_shader_basic_vs_main(LNV_GPU_SHADER_GLSL_ES3, &d));
    LNV_CHECK(d.code == NULL && d.code_size == 0u);
#  endif
#  if !defined(LNV_GPU_HAS_GLES3_330)
    LNV_CHECK(!lnv_shader_basic_vs_main(LNV_GPU_SHADER_GLSL_330, &d));
    LNV_CHECK(d.code == NULL && d.code_size == 0u);
#  endif
#endif
}

/* RFC-0022 Part 2: standard-Z, reverse-Z, and device-loss recovery of depth textures/pipelines. */
static void t_depth_and_reverse_z(LnvGpuBackend backend)
{
    RenderFx f;
    static unsigned char px[RT_SIZE * RT_SIZE * 4];
    LnvGpuTextureDesc td;
    LnvGpuTexture depth = {0};
    LnvGpuShader vs_d = {0};
    LnvGpuVertexBufferLayout vbl = {sizeof(Vtx), LNV_GPU_STEP_VERTEX};
    LnvGpuVertexAttribute va[2] = {{0, LNV_GPU_VERTEX_FLOAT2, 0, 0}, {1, LNV_GPU_VERTEX_FLOAT2, 8, 0}};
    LnvGpuColorTarget ct;
    LnvGpuDepthStencilState dss;
    LnvGpuPipelineDesc pd;
    LnvGpuPipeline pipe_std = {0}, pipe_rev = {0};
    int mode;
    LNV_REQUIRE(render_fx_init(&f, backend));

    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = LNV_GPU_FORMAT_D32_FLOAT;
    td.width = RT_SIZE;
    td.height = RT_SIZE;
    td.usage = LNV_GPU_TEXTURE_DEPTH_STENCIL;
    td.debug_name = "depth32f";
    LNV_REQUIRE(lnv_gpu_texture_create(f.dev, &td, NULL, &depth) == LNV_OK);

    vs_d = render_shader(f.dev, lnv_shader_basic_vs_depth);
    LNV_REQUIRE(vs_d.id != 0);

    memset(&ct, 0, sizeof(ct));
    ct.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    memset(&dss, 0, sizeof(dss));
    dss.format = LNV_GPU_FORMAT_D32_FLOAT;
    dss.depth_test = true;
    dss.depth_write = true;
    dss.depth_compare = LNV_GPU_COMPARE_LESS;
    memset(&pd, 0, sizeof(pd));
    pd.size = (uint32_t)sizeof(pd);
    pd.vertex_shader = vs_d;
    pd.fragment_shader = f.ps_color;
    pd.vertex_buffers = &vbl;
    pd.vertex_buffer_count = 1u;
    pd.attributes = va;
    pd.attribute_count = 2u;
    pd.color_targets = &ct;
    pd.color_target_count = 1u;
    pd.depth_stencil = &dss;
    LNV_REQUIRE(lnv_gpu_pipeline_create(f.dev, &pd, &pipe_std) == LNV_OK);

    dss.depth_compare = LNV_GPU_COMPARE_GREATER;
    LNV_REQUIRE(lnv_gpu_pipeline_create(f.dev, &pd, &pipe_rev) == LNV_OK);

    /* mode 0: standard-Z (clear 1.0, LESS); mode 1: reverse-Z (clear 0.0, GREATER);
     * mode 2: reverse-Z again after simulated device loss + recovery. */
    for (mode = 0; mode < 3; ++mode) {
        LnvGpuCommandBuffer *cmd = NULL;
        LnvGpuColorAttachment ca;
        LnvGpuDepthStencilAttachment da;
        LnvGpuRenderPassDesc rp;
        LnvGpuTransient vt;
        Params p;
        bool rev = (mode != 0);
        if (mode == 2) {
            LNV_CHECK_OK(lnv_gpu_device_simulate_loss(f.dev));
            LNV_CHECK_OK(lnv_gpu_device_recover(f.dev));
        }
        LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_frame_alloc(f.dev, 6u * sizeof(Vtx), 16u, &vt) == LNV_OK);
        render_quad((Vtx *)vt.data, -1.0f, -1.0f, 1.0f, 1.0f);
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f.dev, &cmd) == LNV_OK);
        memset(&ca, 0, sizeof(ca));
        ca.texture = f.rt;
        ca.load = LNV_GPU_LOAD_CLEAR;
        ca.clear[3] = 1.0f;
        memset(&da, 0, sizeof(da));
        da.texture = depth;
        da.depth_load = LNV_GPU_LOAD_CLEAR;
        da.depth_store = LNV_GPU_STORE_DONT_CARE;
        da.clear_depth = rev ? 0.0f : 1.0f;
        rp = lnv_gpu_render_pass_desc_default();
        rp.color = &ca;
        rp.color_count = 1u;
        rp.depth_stencil = &da;
        lnv_gpu_cmd_begin_render_pass(cmd, &rp);
        lnv_gpu_cmd_set_pipeline(cmd, rev ? pipe_rev : pipe_std);
        lnv_gpu_cmd_set_vertex_buffer(cmd, 0u, vt.buffer, vt.offset);

        /* 1) Mid-depth red quad (passes). */
        memset(&p, 0, sizeof(p));
        p.color[0] = 1.0f;
        p.color[3] = 1.0f;
        p.offset[2] = rev ? 0.7f : 0.3f;
        lnv_gpu_cmd_push_uniforms(cmd, 0u, 0u, &p, sizeof(p));
        lnv_gpu_cmd_draw(cmd, 6u, 1u, 0u, 0u);

        /* 2) Farther green quad (occluded by red). */
        p.color[0] = 0.0f;
        p.color[1] = 1.0f;
        p.offset[2] = rev ? 0.2f : 0.8f;
        lnv_gpu_cmd_push_uniforms(cmd, 0u, 0u, &p, sizeof(p));
        lnv_gpu_cmd_draw(cmd, 6u, 1u, 0u, 0u);

        /* 3) Closer blue quad over right half (passes on right half only). */
        p.color[1] = 0.0f;
        p.color[2] = 1.0f;
        p.offset[0] = 1.0f;
        p.offset[2] = rev ? 0.9f : 0.1f;
        lnv_gpu_cmd_push_uniforms(cmd, 0u, 0u, &p, sizeof(p));
        lnv_gpu_cmd_draw(cmd, 6u, 1u, 0u, 0u);

        lnv_gpu_cmd_end_render_pass(cmd);
        LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
        LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
        LNV_REQUIRE(render_read_rt(&f, px));
        CHECK_PX(px, 16, 32, 255, 0, 0, 255); /* red kept; farther green occluded */
        CHECK_PX(px, 48, 32, 0, 0, 255, 255); /* closer blue overwrote right half */
    }

    lnv_gpu_pipeline_destroy(f.dev, pipe_rev);
    lnv_gpu_pipeline_destroy(f.dev, pipe_std);
    lnv_gpu_shader_destroy(f.dev, vs_d);
    lnv_gpu_texture_destroy(f.dev, depth);
    render_fx_destroy(&f, __LINE__);
}

/* RFC-0022 Part 2: stencil write/test + dynamic stencil reference + pass-start reset to 0. */
static void t_stencil_mask(LnvGpuBackend backend)
{
    RenderFx f;
    static unsigned char px[RT_SIZE * RT_SIZE * 4];
    LnvGpuFormat ds_fmt = LNV_GPU_FORMAT_UNDEFINED;
    LnvGpuTextureDesc td;
    LnvGpuTexture ds = {0};
    LnvGpuVertexBufferLayout vbl = {sizeof(Vtx), LNV_GPU_STEP_VERTEX};
    LnvGpuVertexAttribute va[2] = {{0, LNV_GPU_VERTEX_FLOAT2, 0, 0}, {1, LNV_GPU_VERTEX_FLOAT2, 8, 0}};
    LnvGpuColorTarget ct;
    LnvGpuDepthStencilState dss;
    LnvGpuPipelineDesc pd;
    LnvGpuPipeline pipe_mark = {0}, pipe_test = {0};
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuColorAttachment ca;
    LnvGpuDepthStencilAttachment da;
    LnvGpuRenderPassDesc rp;
    LnvGpuTransient vt;
    Params p;
    LNV_REQUIRE(render_fx_init(&f, backend));

    if (lnv_gpu_device_format_features(f.dev, LNV_GPU_FORMAT_D24_UNORM_S8_UINT) & LNV_GPU_FORMAT_FEATURE_DEPTH_STENCIL) {
        ds_fmt = LNV_GPU_FORMAT_D24_UNORM_S8_UINT;
    } else if (lnv_gpu_device_format_features(f.dev, LNV_GPU_FORMAT_D32_FLOAT_S8_UINT) & LNV_GPU_FORMAT_FEATURE_DEPTH_STENCIL) {
        ds_fmt = LNV_GPU_FORMAT_D32_FLOAT_S8_UINT;
    }
    LNV_REQUIRE(ds_fmt != LNV_GPU_FORMAT_UNDEFINED);

    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = ds_fmt;
    td.width = RT_SIZE;
    td.height = RT_SIZE;
    td.usage = LNV_GPU_TEXTURE_DEPTH_STENCIL;
    LNV_REQUIRE(lnv_gpu_texture_create(f.dev, &td, NULL, &ds) == LNV_OK);

    memset(&ct, 0, sizeof(ct));
    ct.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    ct.write_mask = LNV_GPU_WRITE_NONE;
    memset(&dss, 0, sizeof(dss));
    dss.format = ds_fmt;
    dss.stencil_test = true;
    dss.stencil_read_mask = 0xFFu;
    dss.stencil_write_mask = 0xFFu;
    dss.stencil_front.compare = LNV_GPU_COMPARE_ALWAYS;
    dss.stencil_front.pass_op = LNV_GPU_STENCIL_REPLACE;
    dss.stencil_back = dss.stencil_front;
    memset(&pd, 0, sizeof(pd));
    pd.size = (uint32_t)sizeof(pd);
    pd.vertex_shader = f.vs;
    pd.fragment_shader = f.ps_color;
    pd.vertex_buffers = &vbl;
    pd.vertex_buffer_count = 1u;
    pd.attributes = va;
    pd.attribute_count = 2u;
    pd.color_targets = &ct;
    pd.color_target_count = 1u;
    pd.depth_stencil = &dss;
    LNV_REQUIRE(lnv_gpu_pipeline_create(f.dev, &pd, &pipe_mark) == LNV_OK);

    ct.write_mask = 0u;
    dss.stencil_write_mask = 0x00u;
    dss.stencil_front.compare = LNV_GPU_COMPARE_EQUAL;
    dss.stencil_front.pass_op = LNV_GPU_STENCIL_KEEP;
    dss.stencil_back = dss.stencil_front;
    LNV_REQUIRE(lnv_gpu_pipeline_create(f.dev, &pd, &pipe_test) == LNV_OK);

    LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_frame_alloc(f.dev, 12u * sizeof(Vtx), 16u, &vt) == LNV_OK);
    render_quad((Vtx *)vt.data, -1.0f, -1.0f, 0.0f, 1.0f);       /* vertices 0..5: left half */
    render_quad((Vtx *)vt.data + 6, -1.0f, -1.0f, 1.0f, 1.0f);   /* vertices 6..11: full screen */
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f.dev, &cmd) == LNV_OK);

    memset(&ca, 0, sizeof(ca));
    ca.texture = f.rt;
    ca.load = LNV_GPU_LOAD_CLEAR;
    ca.clear[3] = 1.0f;
    memset(&da, 0, sizeof(da));
    da.texture = ds;
    da.depth_load = LNV_GPU_LOAD_CLEAR;
    da.depth_store = LNV_GPU_STORE_DONT_CARE;
    da.clear_depth = 1.0f;
    da.stencil_load = LNV_GPU_LOAD_CLEAR;
    da.stencil_store = LNV_GPU_STORE_STORE;
    da.clear_stencil = 0u;
    rp = lnv_gpu_render_pass_desc_default();
    rp.color = &ca;
    rp.color_count = 1u;
    rp.depth_stencil = &da;
    lnv_gpu_cmd_begin_render_pass(cmd, &rp);
    lnv_gpu_cmd_set_vertex_buffer(cmd, 0u, vt.buffer, vt.offset);
    /* Write stencil = 0x2A on left half (no color write). */
    lnv_gpu_cmd_set_pipeline(cmd, pipe_mark);
    lnv_gpu_cmd_set_stencil_reference(cmd, 0x2Au);
    memset(&p, 0, sizeof(p));
    p.color[0] = 1.0f;
    p.color[3] = 1.0f;
    lnv_gpu_cmd_push_uniforms(cmd, 0u, 0u, &p, sizeof(p));
    lnv_gpu_cmd_draw(cmd, 6u, 1u, 0u, 0u);
    /* Draw full-screen green only where stencil == 0x2A. */
    lnv_gpu_cmd_set_pipeline(cmd, pipe_test);
    p.color[0] = 0.0f;
    p.color[1] = 1.0f;
    lnv_gpu_cmd_push_uniforms(cmd, 0u, 0u, &p, sizeof(p));
    lnv_gpu_cmd_draw(cmd, 6u, 1u, 6u, 0u);
    lnv_gpu_cmd_end_render_pass(cmd);

    /* Second pass loads color & stencil WITHOUT calling set_stencil_reference: ref must reset to 0,
     * so drawing blue full-screen paints ONLY the right half (where stencil == 0)! */
    ca.load = LNV_GPU_LOAD_LOAD;
    da.stencil_load = LNV_GPU_LOAD_LOAD;
    da.stencil_store = LNV_GPU_STORE_DONT_CARE;
    lnv_gpu_cmd_begin_render_pass(cmd, &rp);
    lnv_gpu_cmd_set_vertex_buffer(cmd, 0u, vt.buffer, vt.offset);
    lnv_gpu_cmd_set_pipeline(cmd, pipe_test);
    p.color[1] = 0.0f;
    p.color[2] = 1.0f;
    lnv_gpu_cmd_push_uniforms(cmd, 0u, 0u, &p, sizeof(p));
    lnv_gpu_cmd_draw(cmd, 6u, 1u, 6u, 0u);
    lnv_gpu_cmd_end_render_pass(cmd);

    LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    LNV_REQUIRE(render_read_rt(&f, px));
    CHECK_PX(px, 16, 32, 0, 255, 0, 255); /* left: stencil 0x2A -> green */
    CHECK_PX(px, 48, 32, 0, 0, 255, 255); /* right: stencil 0 (ref reset) -> blue */

    lnv_gpu_pipeline_destroy(f.dev, pipe_test);
    lnv_gpu_pipeline_destroy(f.dev, pipe_mark);
    lnv_gpu_texture_destroy(f.dev, ds);
    render_fx_destroy(&f, __LINE__);
}

/* RFC-0022 Part 2: depth-only shadow pass (0 color attachments, null FS) + comparison sampler PCF. */
static void t_shadow_depth_only_and_pcf(LnvGpuBackend backend)
{
    RenderFx f;
    static unsigned char px[RT_SIZE * RT_SIZE * 4];
    LnvGpuTextureDesc td;
    LnvGpuTexture shadow = {0};
    LnvGpuSamplerDesc smpd;
    LnvGpuSampler cmp_smp = {0};
    LnvGpuShader vs_d = {0}, ps_cmp = {0};
    LnvGpuVertexBufferLayout vbl = {sizeof(Vtx), LNV_GPU_STEP_VERTEX};
    LnvGpuVertexAttribute va[2] = {{0, LNV_GPU_VERTEX_FLOAT2, 0, 0}, {1, LNV_GPU_VERTEX_FLOAT2, 8, 0}};
    LnvGpuColorTarget ct;
    LnvGpuDepthStencilState dss;
    LnvGpuPipelineDesc pd;
    LnvGpuPipeline pipe_shadow = {0}, pipe_lit = {0};
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuColorAttachment ca;
    LnvGpuDepthStencilAttachment da;
    LnvGpuRenderPassDesc rp;
    LnvGpuTransient vt;
    LnvGpuBindGroupEntry bge[2];
    LnvGpuBindGroupDesc bgd;
    Params p;
    LNV_REQUIRE(render_fx_init(&f, backend));

    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = LNV_GPU_FORMAT_D32_FLOAT;
    td.width = RT_SIZE;
    td.height = RT_SIZE;
    td.usage = LNV_GPU_TEXTURE_DEPTH_STENCIL | LNV_GPU_TEXTURE_SAMPLED;
    td.debug_name = "shadow_map";
    LNV_REQUIRE(lnv_gpu_texture_create(f.dev, &td, NULL, &shadow) == LNV_OK);

    memset(&smpd, 0, sizeof(smpd));
    smpd.size = (uint32_t)sizeof(smpd);
    smpd.min_filter = LNV_GPU_FILTER_LINEAR;
    smpd.mag_filter = LNV_GPU_FILTER_LINEAR;
    smpd.compare = LNV_GPU_COMPARE_LESS_EQUAL;
    LNV_REQUIRE(lnv_gpu_sampler_create(f.dev, &smpd, &cmp_smp) == LNV_OK);

    vs_d = render_shader(f.dev, lnv_shader_basic_vs_depth);
    ps_cmp = render_shader(f.dev, lnv_shader_basic_ps_depth_cmp);
    LNV_REQUIRE(vs_d.id != 0 && ps_cmp.id != 0);

    /* Depth-only pipeline: color_target_count = 0, fragment_shader = {0}. */
    memset(&dss, 0, sizeof(dss));
    dss.format = LNV_GPU_FORMAT_D32_FLOAT;
    dss.depth_test = true;
    dss.depth_write = true;
    dss.depth_compare = LNV_GPU_COMPARE_LESS;
    dss.depth_bias = 0;
    memset(&pd, 0, sizeof(pd));
    pd.size = (uint32_t)sizeof(pd);
    pd.vertex_shader = vs_d;
    pd.vertex_buffers = &vbl;
    pd.vertex_buffer_count = 1u;
    pd.attributes = va;
    pd.attribute_count = 2u;
    pd.depth_stencil = &dss;
    LNV_REQUIRE(lnv_gpu_pipeline_create(f.dev, &pd, &pipe_shadow) == LNV_OK);

    /* Receiver pipeline sampling shadow map via SamplerComparisonState. */
    memset(&ct, 0, sizeof(ct));
    ct.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    pd.vertex_shader = f.vs;
    pd.fragment_shader = ps_cmp;
    pd.color_targets = &ct;
    pd.color_target_count = 1u;
    pd.depth_stencil = NULL;
    LNV_REQUIRE(lnv_gpu_pipeline_create(f.dev, &pd, &pipe_lit) == LNV_OK);

    LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_frame_alloc(f.dev, 12u * sizeof(Vtx), 16u, &vt) == LNV_OK);
    render_quad((Vtx *)vt.data, -1.0f, -1.0f, 0.0f, 1.0f);       /* blocker on left half */
    render_quad((Vtx *)vt.data + 6, -1.0f, -1.0f, 1.0f, 1.0f);   /* full-screen receiver */
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f.dev, &cmd) == LNV_OK);

    /* Pass 1: depth-only shadow pass writes z = 0.3 on left half (right half stays 1.0). */
    memset(&da, 0, sizeof(da));
    da.texture = shadow;
    da.depth_load = LNV_GPU_LOAD_CLEAR;
    da.depth_store = LNV_GPU_STORE_STORE;
    da.clear_depth = 1.0f;
    rp = lnv_gpu_render_pass_desc_default();
    rp.depth_stencil = &da;
    lnv_gpu_cmd_begin_render_pass(cmd, &rp);
    lnv_gpu_cmd_set_pipeline(cmd, pipe_shadow);
    lnv_gpu_cmd_set_vertex_buffer(cmd, 0u, vt.buffer, vt.offset);
    memset(&p, 0, sizeof(p));
    p.offset[2] = 0.3f;
    lnv_gpu_cmd_push_uniforms(cmd, 0u, 0u, &p, sizeof(p));
    lnv_gpu_cmd_draw(cmd, 6u, 1u, 0u, 0u);
    lnv_gpu_cmd_end_render_pass(cmd);

    /* Pass 2: sample shadow map comparing ref = 0.5 <= depth (left: 0.5<=0.3 -> 0; right: 0.5<=1.0 -> 1). */
    memset(&ca, 0, sizeof(ca));
    ca.texture = f.rt;
    ca.load = LNV_GPU_LOAD_CLEAR;
    ca.clear[3] = 1.0f;
    rp = lnv_gpu_render_pass_desc_default();
    rp.color = &ca;
    rp.color_count = 1u;
    lnv_gpu_cmd_begin_render_pass(cmd, &rp);
    lnv_gpu_cmd_set_pipeline(cmd, pipe_lit);
    lnv_gpu_cmd_set_vertex_buffer(cmd, 0u, vt.buffer, vt.offset);
    p.offset[2] = 0.5f;
    lnv_gpu_cmd_push_uniforms(cmd, 0u, 0u, &p, sizeof(p));
    memset(bge, 0, sizeof(bge));
    bge[0].binding = 0u;
    bge[0].texture = shadow;
    bge[1].binding = 3u;
    bge[1].sampler = cmp_smp;
    bgd.entries = bge;
    bgd.entry_count = 2u;
    lnv_gpu_cmd_set_bind_group(cmd, 1u, &bgd);
    lnv_gpu_cmd_draw(cmd, 6u, 1u, 6u, 0u);
    lnv_gpu_cmd_end_render_pass(cmd);

    LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    LNV_REQUIRE(render_read_rt(&f, px));
    CHECK_PX(px, 16, 32, 0, 0, 0, 255);       /* occluded by blocker at z=0.3 */
    CHECK_PX(px, 48, 32, 255, 255, 255, 255); /* unoccluded (z=1.0) */

    lnv_gpu_pipeline_destroy(f.dev, pipe_lit);
    lnv_gpu_pipeline_destroy(f.dev, pipe_shadow);
    lnv_gpu_shader_destroy(f.dev, ps_cmp);
    lnv_gpu_shader_destroy(f.dev, vs_d);
    lnv_gpu_sampler_destroy(f.dev, cmp_smp);
    lnv_gpu_texture_destroy(f.dev, shadow);
    render_fx_destroy(&f, __LINE__);
}

/* RFC-0022 Part 2: MSAA 4x rendering with automatic resolve into 1x color target. */
static void t_msaa_resolve(LnvGpuBackend backend)
{
    RenderFx f;
    LnvGpuCaps caps;
    static unsigned char px[RT_SIZE * RT_SIZE * 4];
    uint32_t samples;
    LnvGpuTextureDesc td;
    LnvGpuTexture msaa_rt = {0};
    LnvGpuVertexBufferLayout vbl = {sizeof(Vtx), LNV_GPU_STEP_VERTEX};
    LnvGpuVertexAttribute va[2] = {{0, LNV_GPU_VERTEX_FLOAT2, 0, 0}, {1, LNV_GPU_VERTEX_FLOAT2, 8, 0}};
    LnvGpuColorTarget ct;
    LnvGpuPipelineDesc pd;
    LnvGpuPipeline pipe = {0};
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuColorAttachment ca;
    LnvGpuRenderPassDesc rp;
    LnvGpuTransient vt;
    Params p;
    LNV_REQUIRE(render_fx_init(&f, backend));
    caps = lnv_gpu_caps_init();
    LNV_REQUIRE(lnv_gpu_device_caps(f.dev, &caps) == LNV_OK);
    samples = caps.max_msaa_samples >= 4u ? 4u : caps.max_msaa_samples;
    LNV_REQUIRE(samples >= 2u);
    LNV_CHECK((caps.features & LNV_GPU_FEATURE_MSAA_RESOLVE) != 0u);
    LNV_CHECK((lnv_gpu_device_format_features(f.dev, LNV_GPU_FORMAT_RGBA8_UNORM) & LNV_GPU_FORMAT_FEATURE_MSAA_RESOLVE) != 0u);

    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.width = RT_SIZE;
    td.height = RT_SIZE;
    td.sample_count = samples;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET;
    LNV_REQUIRE(lnv_gpu_texture_create(f.dev, &td, NULL, &msaa_rt) == LNV_OK);

    memset(&ct, 0, sizeof(ct));
    ct.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    memset(&pd, 0, sizeof(pd));
    pd.size = (uint32_t)sizeof(pd);
    pd.vertex_shader = f.vs;
    pd.fragment_shader = f.ps_color;
    pd.vertex_buffers = &vbl;
    pd.vertex_buffer_count = 1u;
    pd.attributes = va;
    pd.attribute_count = 2u;
    pd.color_targets = &ct;
    pd.color_target_count = 1u;
    pd.sample_count = samples;
    LNV_REQUIRE(lnv_gpu_pipeline_create(f.dev, &pd, &pipe) == LNV_OK);

    LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_frame_alloc(f.dev, 6u * sizeof(Vtx), 16u, &vt) == LNV_OK);
    /* Right edge lands at x = 32.5 px (half-pixel inside column 32) so MSAA produces partial coverage. */
    render_quad((Vtx *)vt.data, -1.0f, -1.0f, 1.0f / (float)RT_SIZE, 1.0f);
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f.dev, &cmd) == LNV_OK);
    memset(&ca, 0, sizeof(ca));
    ca.texture = msaa_rt;
    ca.load = LNV_GPU_LOAD_CLEAR;
    ca.store = LNV_GPU_STORE_DONT_CARE;
    ca.clear[3] = 1.0f;
    ca.resolve_texture = f.rt;
    rp = lnv_gpu_render_pass_desc_default();
    rp.color = &ca;
    rp.color_count = 1u;
    lnv_gpu_cmd_begin_render_pass(cmd, &rp);
    lnv_gpu_cmd_set_pipeline(cmd, pipe);
    lnv_gpu_cmd_set_vertex_buffer(cmd, 0u, vt.buffer, vt.offset);
    memset(&p, 0, sizeof(p));
    p.color[0] = 1.0f;
    p.color[3] = 1.0f;
    lnv_gpu_cmd_push_uniforms(cmd, 0u, 0u, &p, sizeof(p));
    lnv_gpu_cmd_draw(cmd, 6u, 1u, 0u, 0u);
    lnv_gpu_cmd_end_render_pass(cmd);
    LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));

    LNV_REQUIRE(render_read_rt(&f, px));
    CHECK_PX(px, 16, 32, 255, 0, 0, 255); /* fully covered */
    CHECK_PX(px, 48, 32, 0, 0, 0, 255);   /* uncovered */
    {
        const unsigned char *edge = px + (32 * RT_SIZE + 32) * 4;
        LNV_CHECK(edge[0] >= 50 && edge[0] <= 205); /* partial coverage on half-pixel edge */
    }

    lnv_gpu_pipeline_destroy(f.dev, pipe);
    lnv_gpu_texture_destroy(f.dev, msaa_rt);
    render_fx_destroy(&f, __LINE__);
}

/* RFC-0022 Part 2: CUBE/CUBE_ARRAY render target slices, cmd_copy_texture between faces, and sampling. */
static void t_cube_and_copy_texture(LnvGpuBackend backend)
{
    RenderFx f;
    LnvGpuCaps caps;
    static unsigned char px[RT_SIZE * RT_SIZE * 4];
    LnvGpuTextureDesc td;
    LnvGpuTexture cube = {0}, cube_arr = {0};
    LnvGpuShader ps_cube = {0}, ps_carr = {0};
    LnvGpuVertexBufferLayout vbl = {sizeof(Vtx), LNV_GPU_STEP_VERTEX};
    LnvGpuVertexAttribute va[2] = {{0, LNV_GPU_VERTEX_FLOAT2, 0, 0}, {1, LNV_GPU_VERTEX_FLOAT2, 8, 0}};
    LnvGpuColorTarget ct;
    LnvGpuPipelineDesc pd;
    LnvGpuPipeline pipe_cube = {0}, pipe_carr = {0};
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuColorAttachment ca;
    LnvGpuRenderPassDesc rp;
    LnvGpuTextureRegion sr, dr;
    LnvGpuTransient vt;
    LnvGpuBindGroupEntry bge[2];
    LnvGpuBindGroupDesc bgd;
    Params p;
    LNV_REQUIRE(render_fx_init(&f, backend));
    caps = lnv_gpu_caps_init();
    LNV_REQUIRE(lnv_gpu_device_caps(f.dev, &caps) == LNV_OK);
    LNV_CHECK((caps.features & LNV_GPU_FEATURE_TEXTURE_2D_ARRAY_RENDER_TARGET) != 0u);

    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.width = 16u;
    td.height = 16u;
    td.dimension = LNV_GPU_TEXTURE_DIMENSION_CUBE;
    td.array_layers = 6u;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_SAMPLED | LNV_GPU_TEXTURE_COPY_SRC | LNV_GPU_TEXTURE_COPY_DST;
    LNV_REQUIRE(lnv_gpu_texture_create(f.dev, &td, NULL, &cube) == LNV_OK);

    ps_cube = render_shader(f.dev, lnv_shader_basic_ps_tex_cube);
    LNV_REQUIRE(ps_cube.id != 0);
    memset(&ct, 0, sizeof(ct));
    ct.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    memset(&pd, 0, sizeof(pd));
    pd.size = (uint32_t)sizeof(pd);
    pd.vertex_shader = f.vs;
    pd.fragment_shader = ps_cube;
    pd.vertex_buffers = &vbl;
    pd.vertex_buffer_count = 1u;
    pd.attributes = va;
    pd.attribute_count = 2u;
    pd.color_targets = &ct;
    pd.color_target_count = 1u;
    LNV_REQUIRE(lnv_gpu_pipeline_create(f.dev, &pd, &pipe_cube) == LNV_OK);

    /* Clear face 0 (+X) to red, face 1 (-X) to green; copy face 0 -> face 2 (+Y) via cmd_copy_texture. */
    LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_frame_alloc(f.dev, 18u * sizeof(Vtx), 16u, &vt) == LNV_OK);
    render_quad((Vtx *)vt.data, -1.0f, -1.0f, -0.33f, 1.0f);     /* left third: +X */
    render_quad((Vtx *)vt.data + 6, -0.33f, -1.0f, 0.33f, 1.0f); /* mid third: -X */
    render_quad((Vtx *)vt.data + 12, 0.33f, -1.0f, 1.0f, 1.0f);  /* right third: +Y (copied from +X) */
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f.dev, &cmd) == LNV_OK);

    memset(&ca, 0, sizeof(ca));
    ca.texture = cube;
    ca.load = LNV_GPU_LOAD_CLEAR;
    ca.clear[0] = 1.0f;
    ca.clear[3] = 1.0f;
    ca.array_layer = 0u;
    rp = lnv_gpu_render_pass_desc_default();
    rp.color = &ca;
    rp.color_count = 1u;
    lnv_gpu_cmd_begin_render_pass(cmd, &rp);
    lnv_gpu_cmd_end_render_pass(cmd);

    ca.clear[0] = 0.0f;
    ca.clear[1] = 1.0f;
    ca.array_layer = 1u;
    lnv_gpu_cmd_begin_render_pass(cmd, &rp);
    lnv_gpu_cmd_end_render_pass(cmd);

    memset(&sr, 0, sizeof(sr));
    sr.layer = 0u;
    sr.width = 16u;
    sr.height = 16u;
    dr = sr;
    dr.layer = 2u;
    lnv_gpu_cmd_copy_texture(cmd, cube, &sr, cube, &dr);

    /* Sample all three faces into f.rt. */
    memset(&ca, 0, sizeof(ca));
    ca.texture = f.rt;
    ca.load = LNV_GPU_LOAD_CLEAR;
    ca.clear[3] = 1.0f;
    lnv_gpu_cmd_begin_render_pass(cmd, &rp);
    lnv_gpu_cmd_set_pipeline(cmd, pipe_cube);
    lnv_gpu_cmd_set_vertex_buffer(cmd, 0u, vt.buffer, vt.offset);
    memset(bge, 0, sizeof(bge));
    bge[0].binding = 1u;
    bge[0].sampler = f.nearest;
    bge[1].binding = 4u;
    bge[1].texture = cube;
    bgd.entries = bge;
    bgd.entry_count = 2u;
    lnv_gpu_cmd_set_bind_group(cmd, 1u, &bgd);

    memset(&p, 0, sizeof(p));
    p.color[0] = 1.0f; /* +X -> red */
    lnv_gpu_cmd_push_uniforms(cmd, 0u, 0u, &p, sizeof(p));
    lnv_gpu_cmd_draw(cmd, 6u, 1u, 0u, 0u);

    p.color[0] = -1.0f; /* -X -> green */
    lnv_gpu_cmd_push_uniforms(cmd, 0u, 0u, &p, sizeof(p));
    lnv_gpu_cmd_draw(cmd, 6u, 1u, 6u, 0u);

    p.color[0] = 0.0f;
    p.color[1] = 1.0f; /* +Y -> copied red */
    lnv_gpu_cmd_push_uniforms(cmd, 0u, 0u, &p, sizeof(p));
    lnv_gpu_cmd_draw(cmd, 6u, 1u, 12u, 0u);
    lnv_gpu_cmd_end_render_pass(cmd);

    LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    LNV_REQUIRE(render_read_rt(&f, px));
    CHECK_PX(px, 10, 32, 255, 0, 0, 255); /* +X: red */
    CHECK_PX(px, 32, 32, 0, 255, 0, 255); /* -X: green */
    CHECK_PX(px, 54, 32, 255, 0, 0, 255); /* +Y: copied from +X -> red */

    /* CUBE_ARRAY (2 cubes = 12 layers): clear cube 1 +X (layer 6) to blue and sample it. */
    if (caps.features & LNV_GPU_FEATURE_TEXTURE_CUBE_ARRAY) {
        td.dimension = LNV_GPU_TEXTURE_DIMENSION_CUBE_ARRAY;
        td.array_layers = 12u;
        LNV_REQUIRE(lnv_gpu_texture_create(f.dev, &td, NULL, &cube_arr) == LNV_OK);
        ps_carr = render_shader(f.dev, lnv_shader_basic_ps_tex_cube_array);
        LNV_REQUIRE(ps_carr.id != 0);
        pd.fragment_shader = ps_carr;
        LNV_REQUIRE(lnv_gpu_pipeline_create(f.dev, &pd, &pipe_carr) == LNV_OK);

        LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_frame_alloc(f.dev, 6u * sizeof(Vtx), 16u, &vt) == LNV_OK);
        render_quad((Vtx *)vt.data, -1.0f, -1.0f, 1.0f, 1.0f);
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f.dev, &cmd) == LNV_OK);

        memset(&ca, 0, sizeof(ca));
        ca.texture = cube_arr;
        ca.load = LNV_GPU_LOAD_CLEAR;
        ca.clear[2] = 1.0f;
        ca.clear[3] = 1.0f;
        ca.array_layer = 6u; /* cube 1, face +X */
        rp = lnv_gpu_render_pass_desc_default();
        rp.color = &ca;
        rp.color_count = 1u;
        lnv_gpu_cmd_begin_render_pass(cmd, &rp);
        lnv_gpu_cmd_end_render_pass(cmd);

        memset(&ca, 0, sizeof(ca));
        ca.texture = f.rt;
        ca.load = LNV_GPU_LOAD_CLEAR;
        ca.clear[3] = 1.0f;
        lnv_gpu_cmd_begin_render_pass(cmd, &rp);
        lnv_gpu_cmd_set_pipeline(cmd, pipe_carr);
        lnv_gpu_cmd_set_vertex_buffer(cmd, 0u, vt.buffer, vt.offset);
        bge[0].binding = 1u;
        bge[0].sampler = f.nearest;
        bge[1].binding = 5u;
        bge[1].texture = cube_arr;
        lnv_gpu_cmd_set_bind_group(cmd, 1u, &bgd);
        memset(&p, 0, sizeof(p));
        p.color[0] = 1.0f; /* +X */
        p.color[3] = 1.0f; /* cube index 1 */
        lnv_gpu_cmd_push_uniforms(cmd, 0u, 0u, &p, sizeof(p));
        lnv_gpu_cmd_draw(cmd, 6u, 1u, 0u, 0u);
        lnv_gpu_cmd_end_render_pass(cmd);

        LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
        LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
        LNV_REQUIRE(render_read_rt(&f, px));
        CHECK_PX(px, 32, 32, 0, 0, 255, 255);

        lnv_gpu_pipeline_destroy(f.dev, pipe_carr);
        lnv_gpu_shader_destroy(f.dev, ps_carr);
        lnv_gpu_texture_destroy(f.dev, cube_arr);
    }

    lnv_gpu_pipeline_destroy(f.dev, pipe_cube);
    lnv_gpu_shader_destroy(f.dev, ps_cube);
    lnv_gpu_texture_destroy(f.dev, cube);
    render_fx_destroy(&f, __LINE__);
}

/* RFC-0022 Part 3: compute pipelines, storage buffers (including VS RO), write-only storage
 * textures (2D mip 0/1 + 2D_ARRAY), GPU-driven indirect dispatch/draw/draw_indexed with non-zero
 * first_instance, and device loss recovery on D3D11, Vulkan, and Metal. */
static void t_compute_and_indirect(LnvGpuBackend backend)
{
    typedef struct VsSsboPos { float x, y; } VsSsboPos;
    typedef struct VsSsboInst { float r, g, b, a; } VsSsboInst;
    typedef struct CsArrayInst { float rx, ry, sx, sy, layer; } CsArrayInst;
    RenderFx f;
    LnvGpuCaps caps;
    static unsigned char px[RT_SIZE * RT_SIZE * 4];
    unsigned char mip1_px[4 * 4 * 4];
    unsigned char tex2_px[4 * 4 * 4];
    uint32_t out_vals[16];
    uint32_t align, in_size;
    LnvGpuShader cs_fill = {0}, cs_arr = {0}, cs_ind = {0}, vs_ssbo = {0}, ps_vcol = {0};
    LnvGpuShader vs_arr = {0}, ps_arr = {0};
    LnvGpuComputePipeline cpipe_fill = {0}, cpipe_arr = {0}, cpipe_ind = {0};
    LnvGpuPipeline pipe_ssbo = {0}, pipe_arr = {0};
    LnvGpuBuffer in_buf = {0}, out_buf = {0}, ind_in = {0}, ind_buf = {0};
    LnvGpuBuffer rb_u32 = {0}, rb_px = {0}, vb_left = {0}, vb_right = {0}, vb_inst = {0}, ib = {0};
    LnvGpuTexture rw_tex = {0}, rw_arr = {0}, rw_tex2 = {0};
    LnvGpuComputePipelineDesc cpd;
    LnvGpuBufferDesc bd;
    LnvGpuTextureDesc td;
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuBindGroupEntry bge[3];
    LnvGpuBindGroupDesc bgd;
    LnvGpuTextureRegion reg;
    uint32_t i;

    LNV_REQUIRE(render_fx_init(&f, backend));
    caps = lnv_gpu_caps_init();
    LNV_REQUIRE(lnv_gpu_device_caps(f.dev, &caps) == LNV_OK);
    if (backend == LNV_GPU_BACKEND_GLES3) {
        /* ADR-0020 §5: GLES 3.0 / GL 3.3 Core honestly reports 0 for compute/storage/indirect. */
        LNV_CHECK((caps.features & LNV_GPU_FEATURE_COMPUTE) == 0u);
        LNV_CHECK((caps.features & LNV_GPU_FEATURE_STORAGE_BUFFERS) == 0u);
        LNV_CHECK((caps.features & LNV_GPU_FEATURE_STORAGE_TEXTURES) == 0u);
        LNV_CHECK((caps.features & LNV_GPU_FEATURE_INDIRECT_DRAW) == 0u);
        LNV_CHECK((caps.features & LNV_GPU_FEATURE_VERTEX_STORAGE_BUFFERS) == 0u);
        LNV_CHECK((lnv_gpu_device_format_features(f.dev, LNV_GPU_FORMAT_RGBA8_UNORM) & LNV_GPU_FORMAT_FEATURE_STORAGE) == 0u);
        render_fx_destroy(&f, __LINE__);
        return;
    }
    LNV_CHECK((caps.features & LNV_GPU_FEATURE_COMPUTE) != 0u);
    LNV_CHECK((caps.features & LNV_GPU_FEATURE_STORAGE_BUFFERS) != 0u);
#if defined(TARGET_OS_SIMULATOR) && TARGET_OS_SIMULATOR
    /* No room for storage textures there (an Apple2 GPU): said so, refused when the shader is made, and the shaders without
     * them work. The rest of this test needs them. */
    {
        LnvGpuShaderDesc sd;
        LNV_CHECK((caps.features & LNV_GPU_FEATURE_STORAGE_TEXTURES) == 0u);
        LNV_CHECK(caps.max_storage_textures_per_stage == 0u);
        LNV_CHECK((lnv_gpu_device_format_features(f.dev, LNV_GPU_FORMAT_RGBA8_UNORM) & LNV_GPU_FORMAT_FEATURE_STORAGE) == 0u);
        LNV_REQUIRE(lnv_shader_basic_cs_fill(caps.shader_format, &sd));
        LNV_CHECK_EQ_INT(lnv_gpu_shader_create(f.dev, &sd, &cs_fill), LNV_ERR_UNSUPPORTED);
        LNV_CHECK(cs_fill.id == 0);
        cs_ind = render_shader(f.dev, lnv_shader_basic_cs_write_indirect);
        LNV_REQUIRE(cs_ind.id != 0);
        cpd = lnv_gpu_compute_pipeline_desc_default();
        cpd.compute_shader = cs_ind;
        LNV_CHECK_OK(lnv_gpu_compute_pipeline_create(f.dev, &cpd, &cpipe_ind));
        printf("  SKIP the rest of gpu.%s.compute_and_indirect: the simulator has no storage textures\n",
               lnv_gpu_backend_name(backend));
        lnv_gpu_compute_pipeline_destroy(f.dev, cpipe_ind);
        lnv_gpu_shader_destroy(f.dev, cs_ind);
        render_fx_destroy(&f, __LINE__);
        return;
    }
#endif
    LNV_CHECK((caps.features & LNV_GPU_FEATURE_STORAGE_TEXTURES) != 0u);
    LNV_CHECK((caps.features & LNV_GPU_FEATURE_INDIRECT_DRAW) != 0u);
    LNV_CHECK((caps.features & LNV_GPU_FEATURE_VERTEX_STORAGE_BUFFERS) != 0u);
    LNV_CHECK((lnv_gpu_device_format_features(f.dev, LNV_GPU_FORMAT_RGBA8_UNORM) & LNV_GPU_FORMAT_FEATURE_STORAGE) != 0u);
    LNV_CHECK((lnv_gpu_device_format_features(f.dev, LNV_GPU_FORMAT_RGBA8_UNORM_SRGB) & LNV_GPU_FORMAT_FEATURE_STORAGE) == 0u);
    LNV_CHECK(caps.storage_offset_alignment >= 4u && caps.storage_offset_alignment <= 256u);
    LNV_CHECK(caps.max_compute_workgroup_size[0] >= 64u && caps.max_compute_workgroup_invocations >= 64u);

    align = caps.storage_offset_alignment > 32u ? caps.storage_offset_alignment : 32u;
    in_size = align * 3u;

    /* Create shaders & pipelines */
    cs_fill = render_shader(f.dev, lnv_shader_basic_cs_fill);
    cs_arr = render_shader(f.dev, lnv_shader_basic_cs_fill_array);
    cs_ind = render_shader(f.dev, lnv_shader_basic_cs_write_indirect);
    vs_ssbo = render_shader(f.dev, lnv_shader_basic_vs_ssbo_inst);
    ps_vcol = render_shader(f.dev, lnv_shader_basic_ps_vcolor);
    vs_arr = render_shader(f.dev, lnv_shader_basic_vs_array);
    ps_arr = render_shader(f.dev, lnv_shader_basic_ps_tex_array);
    LNV_REQUIRE(cs_fill.id != 0 && cs_arr.id != 0 && cs_ind.id != 0 && vs_ssbo.id != 0 && ps_vcol.id != 0 &&
                vs_arr.id != 0 && ps_arr.id != 0);

    cpd = lnv_gpu_compute_pipeline_desc_default();
    cpd.compute_shader = cs_fill;
    cpd.debug_name = "cpipe_fill";
    LNV_REQUIRE(lnv_gpu_compute_pipeline_create(f.dev, &cpd, &cpipe_fill) == LNV_OK);
    cpd.compute_shader = cs_arr;
    cpd.debug_name = "cpipe_arr";
    LNV_REQUIRE(lnv_gpu_compute_pipeline_create(f.dev, &cpd, &cpipe_arr) == LNV_OK);
    cpd.compute_shader = cs_ind;
    cpd.debug_name = "cpipe_ind";
    LNV_REQUIRE(lnv_gpu_compute_pipeline_create(f.dev, &cpd, &cpipe_ind) == LNV_OK);

    {
        LnvGpuVertexBufferLayout vbl[2] = {
            {sizeof(VsSsboPos), LNV_GPU_STEP_VERTEX},
            {sizeof(VsSsboInst), LNV_GPU_STEP_INSTANCE},
        };
        LnvGpuVertexAttribute va[2] = {
            {0u, LNV_GPU_VERTEX_FLOAT2, 0u, 0u},
            {1u, LNV_GPU_VERTEX_FLOAT4, 0u, 1u},
        };
        LnvGpuColorTarget ct;
        LnvGpuPipelineDesc pd;
        memset(&ct, 0, sizeof(ct));
        ct.format = LNV_GPU_FORMAT_RGBA8_UNORM;
        memset(&pd, 0, sizeof(pd));
        pd.size = (uint32_t)sizeof(pd);
        pd.vertex_shader = vs_ssbo;
        pd.fragment_shader = ps_vcol;
        pd.vertex_buffers = vbl;
        pd.vertex_buffer_count = 2u;
        pd.attributes = va;
        pd.attribute_count = 2u;
        pd.color_targets = &ct;
        pd.color_target_count = 1u;
        LNV_REQUIRE(lnv_gpu_pipeline_create(f.dev, &pd, &pipe_ssbo) == LNV_OK);
    }
    {
        LnvGpuVertexBufferLayout vbl[2] = {
            {sizeof(Vtx), LNV_GPU_STEP_VERTEX},
            {sizeof(CsArrayInst), LNV_GPU_STEP_INSTANCE},
        };
        LnvGpuVertexAttribute va[4] = {
            {0u, LNV_GPU_VERTEX_FLOAT2, 0u, 0u},
            {1u, LNV_GPU_VERTEX_FLOAT2, 8u, 0u},
            {2u, LNV_GPU_VERTEX_FLOAT4, 0u, 1u},
            {3u, LNV_GPU_VERTEX_FLOAT, 16u, 1u},
        };
        LnvGpuColorTarget ct;
        LnvGpuPipelineDesc pd;
        memset(&ct, 0, sizeof(ct));
        ct.format = LNV_GPU_FORMAT_RGBA8_UNORM;
        memset(&pd, 0, sizeof(pd));
        pd.size = (uint32_t)sizeof(pd);
        pd.vertex_shader = vs_arr;
        pd.fragment_shader = ps_arr;
        pd.vertex_buffers = vbl;
        pd.vertex_buffer_count = 2u;
        pd.attributes = va;
        pd.attribute_count = 4u;
        pd.color_targets = &ct;
        pd.color_target_count = 1u;
        LNV_REQUIRE(lnv_gpu_pipeline_create(f.dev, &pd, &pipe_arr) == LNV_OK);
    }

    /* Storage buffers:
     * in_buf slice 0: [red (1,0,0,1), blue (0,0,1,1)] (used by cs_fill mip 0 & cs_fill_array)
     * in_buf slice 1 (offset = align): [blue (0,0,1,1)] (used by cs_fill mip 1)
     * in_buf slice 2 (offset = 2*align): [green (0,1,0,1)] (used by dispatch_indirect & vs_ssbo_inst white scale) */
    {
        unsigned char in_init[256 * 3];
        float red[4] = {1.0f, 0.0f, 0.0f, 1.0f};
        float green[4] = {0.0f, 1.0f, 0.0f, 1.0f};
        float blue[4] = {0.0f, 0.0f, 1.0f, 1.0f};
        float white[4] = {1.0f, 1.0f, 1.0f, 1.0f};
        memset(in_init, 0, sizeof(in_init));
        memcpy(in_init + 0u, red, sizeof(red));
        memcpy(in_init + 16u, blue, sizeof(blue));
        memcpy(in_init + align, blue, sizeof(blue));
        memcpy(in_init + align * 2u, green, sizeof(green));
        memcpy(in_init + align * 2u + 16u, white, sizeof(white));

        memset(&bd, 0, sizeof(bd));
        bd.size = (uint32_t)sizeof(bd);
        bd.byte_size = in_size;
        bd.memory = LNV_GPU_MEMORY_GPU;
        bd.usage = LNV_GPU_BUFFER_STORAGE | LNV_GPU_BUFFER_COPY_DST;
        LNV_REQUIRE(lnv_gpu_buffer_create(f.dev, &bd, in_init, &in_buf) == LNV_OK);
    }
    {
        /* Input args for cs_write_indirect:
         * offset 0:  DrawIndirect(6, 1, 0, 1) -> left half, first_instance=1 (green)
         * offset 16: DrawIndexedIndirect(6, 1, 0, 0) + offset 32: first_instance=2 (blue)
         * offset 48: DispatchIndirect(1, 1, 1, 0) */
        uint32_t ind_params[16] = {
            6u, 1u, 0u, 1u,
            6u, 1u, 0u, 0u,
            2u, 0u, 0u, 0u,
            1u, 1u, 1u, 0u,
        };
        memset(&bd, 0, sizeof(bd));
        bd.size = (uint32_t)sizeof(bd);
        bd.byte_size = sizeof(ind_params);
        bd.memory = LNV_GPU_MEMORY_GPU;
        bd.usage = LNV_GPU_BUFFER_STORAGE;
        LNV_REQUIRE(lnv_gpu_buffer_create(f.dev, &bd, ind_params, &ind_in) == LNV_OK);
    }

    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = 64u;
    bd.memory = LNV_GPU_MEMORY_GPU;
    bd.usage = LNV_GPU_BUFFER_STORAGE | LNV_GPU_BUFFER_COPY_SRC;
    LNV_REQUIRE(lnv_gpu_buffer_create(f.dev, &bd, NULL, &out_buf) == LNV_OK);

    bd.byte_size = 128u;
    bd.usage = LNV_GPU_BUFFER_STORAGE | LNV_GPU_BUFFER_INDIRECT;
    LNV_REQUIRE(lnv_gpu_buffer_create(f.dev, &bd, NULL, &ind_buf) == LNV_OK);

    bd.byte_size = 64u;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    LNV_REQUIRE(lnv_gpu_buffer_create(f.dev, &bd, NULL, &rb_u32) == LNV_OK);
    bd.byte_size = 4u * LNV_GPU_COPY_PITCH_ALIGNMENT;
    LNV_REQUIRE(lnv_gpu_buffer_create(f.dev, &bd, NULL, &rb_px) == LNV_OK);

    /* Vertex & index buffers for indirect draw test */
    {
        VsSsboPos left_v[6] = {
            {-1.0f, -1.0f}, {0.0f, -1.0f}, {0.0f, 1.0f},
            {-1.0f, -1.0f}, {0.0f, 1.0f}, {-1.0f, 1.0f},
        };
        VsSsboPos right_v[4] = {
            {0.0f, -1.0f}, {1.0f, -1.0f}, {1.0f, 1.0f}, {0.0f, 1.0f},
        };
        uint16_t right_idx[6] = {0u, 1u, 2u, 0u, 2u, 3u};
        VsSsboInst inst_v[3] = {
            {1.0f, 0.0f, 0.0f, 1.0f}, /* instance 0: red */
            {0.0f, 1.0f, 0.0f, 1.0f}, /* instance 1: green */
            {0.0f, 0.0f, 1.0f, 1.0f}, /* instance 2: blue */
        };
        memset(&bd, 0, sizeof(bd));
        bd.size = (uint32_t)sizeof(bd);
        bd.memory = LNV_GPU_MEMORY_GPU;
        bd.usage = LNV_GPU_BUFFER_VERTEX;
        bd.byte_size = sizeof(left_v);
        LNV_REQUIRE(lnv_gpu_buffer_create(f.dev, &bd, left_v, &vb_left) == LNV_OK);
        bd.byte_size = sizeof(right_v);
        LNV_REQUIRE(lnv_gpu_buffer_create(f.dev, &bd, right_v, &vb_right) == LNV_OK);
        bd.byte_size = sizeof(inst_v);
        LNV_REQUIRE(lnv_gpu_buffer_create(f.dev, &bd, inst_v, &vb_inst) == LNV_OK);
        bd.usage = LNV_GPU_BUFFER_INDEX;
        bd.byte_size = sizeof(right_idx);
        LNV_REQUIRE(lnv_gpu_buffer_create(f.dev, &bd, right_idx, &ib) == LNV_OK);
    }

    /* Storage textures: 8x8 2-mip 2D, 4x4 2-layer 2D_ARRAY, 4x4 1-mip 2D */
    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.width = 8u;
    td.height = 8u;
    td.mip_levels = 2u;
    td.usage = LNV_GPU_TEXTURE_STORAGE | LNV_GPU_TEXTURE_SAMPLED | LNV_GPU_TEXTURE_COPY_SRC;
    LNV_REQUIRE(lnv_gpu_texture_create(f.dev, &td, NULL, &rw_tex) == LNV_OK);

    td.width = 4u;
    td.height = 4u;
    td.mip_levels = 1u;
    td.dimension = LNV_GPU_TEXTURE_DIMENSION_2D_ARRAY;
    td.array_layers = 2u;
    LNV_REQUIRE(lnv_gpu_texture_create(f.dev, &td, NULL, &rw_arr) == LNV_OK);

    td.dimension = LNV_GPU_TEXTURE_DIMENSION_2D;
    td.array_layers = 1u;
    LNV_REQUIRE(lnv_gpu_texture_create(f.dev, &td, NULL, &rw_tex2) == LNV_OK);

    /* ---- Part A: Compute fill (2D mip 0/1 + 2D_ARRAY + SSBO) -> Render sample + Readback ---- */
    {
        LnvGpuTransient vt, inst_t;
        Params p;
        LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_frame_alloc(f.dev, 12u * sizeof(Vtx), 16u, &vt) == LNV_OK);
        render_quad((Vtx *)vt.data, -1.0f, -1.0f, 0.0f, 1.0f);       /* left half: rw_tex mip 0 */
        render_quad((Vtx *)vt.data + 6, 0.0f, -1.0f, 1.0f, 1.0f);    /* right half: rw_arr layer 1 */
        LNV_REQUIRE(lnv_gpu_frame_alloc(f.dev, sizeof(CsArrayInst), 16u, &inst_t) == LNV_OK);
        {
            CsArrayInst *ai = (CsArrayInst *)inst_t.data;
            ai->rx = 0.0f;
            ai->ry = 0.0f;
            ai->sx = 1.0f;
            ai->sy = 1.0f;
            ai->layer = 1.0f;
        }
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f.dev, &cmd) == LNV_OK);

        lnv_gpu_cmd_begin_compute_pass(cmd);
        lnv_gpu_cmd_set_compute_pipeline(cmd, cpipe_fill);
        /* Dispatch 1: fill rw_tex mip 0 red (8x8 = 2x2 groups of 4x4) */
        memset(bge, 0, sizeof(bge));
        bge[0].binding = 1u;
        bge[0].buffer = in_buf;
        bge[0].offset = 0u;
        bge[0].range = 16u;
        bge[1].binding = 2u;
        bge[1].buffer = out_buf;
        bge[1].offset = 0u;
        bge[1].range = 64u;
        bgd.entries = bge;
        bgd.entry_count = 2u;
        lnv_gpu_cmd_set_bind_group(cmd, 0u, &bgd);
        memset(bge, 0, sizeof(bge));
        bge[0].binding = 6u;
        bge[0].texture = rw_tex;
        bge[0].mip_level = 0u;
        bgd.entry_count = 1u;
        lnv_gpu_cmd_set_bind_group(cmd, 1u, &bgd);
        lnv_gpu_cmd_dispatch(cmd, 2u, 2u, 1u);

        /* Dispatch 2: fill rw_tex mip 1 blue (4x4 = 1x1 group) + writes out_buf[0..15] = 100..115 */
        memset(bge, 0, sizeof(bge));
        bge[0].binding = 1u;
        bge[0].buffer = in_buf;
        bge[0].offset = align;
        bge[0].range = 16u;
        bge[1].binding = 2u;
        bge[1].buffer = out_buf;
        bge[1].offset = 0u;
        bge[1].range = 64u;
        bgd.entry_count = 2u;
        lnv_gpu_cmd_set_bind_group(cmd, 0u, &bgd);
        memset(bge, 0, sizeof(bge));
        bge[0].binding = 6u;
        bge[0].texture = rw_tex;
        bge[0].mip_level = 1u;
        bgd.entry_count = 1u;
        lnv_gpu_cmd_set_bind_group(cmd, 1u, &bgd);
        lnv_gpu_cmd_dispatch(cmd, 1u, 1u, 1u);

        /* Dispatch 3: fill rw_arr 2 layers (layer 0 = red, layer 1 = blue) */
        lnv_gpu_cmd_set_compute_pipeline(cmd, cpipe_arr);
        memset(bge, 0, sizeof(bge));
        bge[0].binding = 1u;
        bge[0].buffer = in_buf;
        bge[0].offset = 0u;
        bge[0].range = 32u;
        bgd.entry_count = 1u;
        lnv_gpu_cmd_set_bind_group(cmd, 0u, &bgd);
        memset(bge, 0, sizeof(bge));
        bge[0].binding = 7u;
        bge[0].texture = rw_arr;
        bgd.entry_count = 1u;
        lnv_gpu_cmd_set_bind_group(cmd, 1u, &bgd);
        lnv_gpu_cmd_dispatch(cmd, 1u, 1u, 2u);
        lnv_gpu_cmd_end_compute_pass(cmd);

        /* Copy out_buf & rw_tex mip 1 to readback buffers */
        lnv_gpu_cmd_copy_buffer(cmd, out_buf, 0u, rb_u32, 0u, 64u);
        memset(&reg, 0, sizeof(reg));
        reg.mip = 1u;
        reg.width = 4u;
        reg.height = 4u;
        lnv_gpu_cmd_copy_texture_to_buffer(cmd, rw_tex, &reg, rb_px, 0u, LNV_GPU_COPY_PITCH_ALIGNMENT);

        /* Render pass: sample rw_tex (mip 0 -> red) on left half, rw_arr (layer 1 -> blue) on right half */
        {
            LnvGpuColorAttachment ca;
            LnvGpuRenderPassDesc rp;
            memset(&ca, 0, sizeof(ca));
            ca.texture = f.rt;
            ca.load = LNV_GPU_LOAD_CLEAR;
            ca.clear[3] = 1.0f;
            rp = lnv_gpu_render_pass_desc_default();
            rp.color = &ca;
            rp.color_count = 1u;
            lnv_gpu_cmd_begin_render_pass(cmd, &rp);
            lnv_gpu_cmd_set_pipeline(cmd, f.tex);
            lnv_gpu_cmd_set_vertex_buffer(cmd, 0u, vt.buffer, vt.offset);
            memset(&p, 0, sizeof(p));
            lnv_gpu_cmd_push_uniforms(cmd, 0u, 0u, &p, sizeof(p));
            memset(bge, 0, sizeof(bge));
            bge[0].binding = 0u;
            bge[0].texture = rw_tex;
            bge[1].binding = 1u;
            bge[1].sampler = f.nearest;
            bgd.entry_count = 2u;
            lnv_gpu_cmd_set_bind_group(cmd, 1u, &bgd);
            lnv_gpu_cmd_draw(cmd, 6u, 1u, 0u, 0u);

            lnv_gpu_cmd_set_pipeline(cmd, pipe_arr);
            lnv_gpu_cmd_set_vertex_buffer(cmd, 0u, vt.buffer, vt.offset + 6u * sizeof(Vtx));
            lnv_gpu_cmd_set_vertex_buffer(cmd, 1u, inst_t.buffer, inst_t.offset);
            memset(bge, 0, sizeof(bge));
            bge[0].binding = 1u;
            bge[0].sampler = f.nearest;
            bge[1].binding = 2u;
            bge[1].texture = rw_arr;
            bgd.entry_count = 2u;
            lnv_gpu_cmd_set_bind_group(cmd, 1u, &bgd);
            lnv_gpu_cmd_draw(cmd, 6u, 1u, 0u, 0u);
            lnv_gpu_cmd_end_render_pass(cmd);
        }
        LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
        LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
        LNV_CHECK_OK(lnv_gpu_wait_idle(f.dev));

        memset(out_vals, 0, sizeof(out_vals));
        LNV_CHECK_OK(lnv_gpu_buffer_read(f.dev, rb_u32, 0u, out_vals, sizeof(out_vals)));
        for (i = 0; i < 16u; ++i) LNV_CHECK_EQ_U64(out_vals[i], 100u + i);

        memset(mip1_px, 0, sizeof(mip1_px));
        LNV_CHECK_OK(lnv_gpu_buffer_read(f.dev, rb_px, 0u, mip1_px, sizeof(mip1_px)));
        LNV_CHECK_EQ_U64(mip1_px[0], 0u);
        LNV_CHECK_EQ_U64(mip1_px[1], 0u);
        LNV_CHECK_EQ_U64(mip1_px[2], 255u);
        LNV_CHECK_EQ_U64(mip1_px[3], 255u);

        LNV_REQUIRE(render_read_rt(&f, px));
        CHECK_PX(px, 16, 32, 255, 0, 0, 255); /* rw_tex mip 0 -> red */
        CHECK_PX(px, 48, 32, 0, 0, 255, 255); /* rw_arr layer 1 -> blue */
    }

    /* ---- Part B: GPU-driven indirect dispatch + draw_indirect + draw_indexed_indirect + VS SSBO ---- */
    {
        LnvGpuBuffer white_buf = {0};
        float white[4] = {1.0f, 1.0f, 1.0f, 1.0f};
        LnvGpuColorAttachment ca;
        LnvGpuRenderPassDesc rp;
        memset(&bd, 0, sizeof(bd));
        bd.size = (uint32_t)sizeof(bd);
        bd.byte_size = sizeof(white);
        bd.memory = LNV_GPU_MEMORY_GPU;
        bd.usage = LNV_GPU_BUFFER_STORAGE;
        LNV_REQUIRE(lnv_gpu_buffer_create(f.dev, &bd, white, &white_buf) == LNV_OK);

        LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f.dev, &cmd) == LNV_OK);

        lnv_gpu_cmd_begin_compute_pass(cmd);
        /* 1. Compute writes indirect args into ind_buf */
        lnv_gpu_cmd_set_compute_pipeline(cmd, cpipe_ind);
        memset(bge, 0, sizeof(bge));
        bge[0].binding = 1u;
        bge[0].buffer = ind_in;
        bge[1].binding = 2u;
        bge[1].buffer = ind_buf;
        bgd.entries = bge;
        bgd.entry_count = 2u;
        lnv_gpu_cmd_set_bind_group(cmd, 0u, &bgd);
        lnv_gpu_cmd_dispatch(cmd, 1u, 1u, 1u);

        /* 2. dispatch_indirect reads ind_buf[64] = (1,1,1) and fills rw_tex2 green */
        lnv_gpu_cmd_set_compute_pipeline(cmd, cpipe_fill);
        memset(bge, 0, sizeof(bge));
        bge[0].binding = 1u;
        bge[0].buffer = in_buf;
        bge[0].offset = align * 2u;
        bge[0].range = 16u;
        bge[1].binding = 2u;
        bge[1].buffer = out_buf;
        bgd.entry_count = 2u;
        lnv_gpu_cmd_set_bind_group(cmd, 0u, &bgd);
        memset(bge, 0, sizeof(bge));
        bge[0].binding = 6u;
        bge[0].texture = rw_tex2;
        bgd.entry_count = 1u;
        lnv_gpu_cmd_set_bind_group(cmd, 1u, &bgd);
        lnv_gpu_cmd_dispatch_indirect(cmd, ind_buf, 64u);
        lnv_gpu_cmd_end_compute_pass(cmd);

        /* Copy rw_tex2 -> rb_px */
        memset(&reg, 0, sizeof(reg));
        reg.width = 4u;
        reg.height = 4u;
        lnv_gpu_cmd_copy_texture_to_buffer(cmd, rw_tex2, &reg, rb_px, 0u, LNV_GPU_COPY_PITCH_ALIGNMENT);

        /* 3. Render pass in the SAME frame: draw_indirect (left, first_instance=1 -> green) &
         *    draw_indexed_indirect (right, first_instance=2 -> blue), reading white scale from VS SSBO. */
        memset(&ca, 0, sizeof(ca));
        ca.texture = f.rt;
        ca.load = LNV_GPU_LOAD_CLEAR;
        ca.clear[3] = 1.0f;
        rp = lnv_gpu_render_pass_desc_default();
        rp.color = &ca;
        rp.color_count = 1u;
        lnv_gpu_cmd_begin_render_pass(cmd, &rp);
        lnv_gpu_cmd_set_pipeline(cmd, pipe_ssbo);
        memset(bge, 0, sizeof(bge));
        bge[0].binding = 1u;
        bge[0].buffer = white_buf;
        bgd.entries = bge;
        bgd.entry_count = 1u;
        lnv_gpu_cmd_set_bind_group(cmd, 0u, &bgd);
        lnv_gpu_cmd_set_vertex_buffer(cmd, 0u, vb_left, 0u);
        lnv_gpu_cmd_set_vertex_buffer(cmd, 1u, vb_inst, 0u);
        lnv_gpu_cmd_draw_indirect(cmd, ind_buf, 0u);

        lnv_gpu_cmd_set_vertex_buffer(cmd, 0u, vb_right, 0u);
        lnv_gpu_cmd_set_index_buffer(cmd, ib, 0u, LNV_GPU_INDEX_U16);
        lnv_gpu_cmd_draw_indexed_indirect(cmd, ind_buf, 32u);
        lnv_gpu_cmd_end_render_pass(cmd);

        LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
        LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
        LNV_CHECK_OK(lnv_gpu_wait_idle(f.dev));

        memset(tex2_px, 0, sizeof(tex2_px));
        LNV_CHECK_OK(lnv_gpu_buffer_read(f.dev, rb_px, 0u, tex2_px, sizeof(tex2_px)));
        LNV_CHECK_EQ_U64(tex2_px[0], 0u);
        LNV_CHECK_EQ_U64(tex2_px[1], 255u);
        LNV_CHECK_EQ_U64(tex2_px[2], 0u);
        LNV_CHECK_EQ_U64(tex2_px[3], 255u);

        LNV_REQUIRE(render_read_rt(&f, px));
        CHECK_PX(px, 16, 32, 0, 255, 0, 255); /* draw_indirect first_instance=1 -> green */
        CHECK_PX(px, 48, 32, 0, 0, 255, 255); /* draw_indexed_indirect first_instance=2 -> blue */
        lnv_gpu_buffer_destroy(f.dev, white_buf);
    }

    /* ---- Part C: Device loss recovery with live compute pipeline & storage resources ---- */
    LNV_CHECK_OK(lnv_gpu_device_simulate_loss(f.dev));
    LNV_CHECK_OK(lnv_gpu_device_recover(f.dev));
    {
        float magenta[4] = {1.0f, 0.0f, 1.0f, 1.0f};
        LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
        LNV_CHECK_OK(lnv_gpu_buffer_update(f.dev, in_buf, 0u, magenta, sizeof(magenta)));
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f.dev, &cmd) == LNV_OK);
        lnv_gpu_cmd_begin_compute_pass(cmd);
        lnv_gpu_cmd_set_compute_pipeline(cmd, cpipe_fill);
        memset(bge, 0, sizeof(bge));
        bge[0].binding = 1u;
        bge[0].buffer = in_buf;
        bge[0].offset = 0u;
        bge[0].range = 16u;
        bge[1].binding = 2u;
        bge[1].buffer = out_buf;
        bgd.entries = bge;
        bgd.entry_count = 2u;
        lnv_gpu_cmd_set_bind_group(cmd, 0u, &bgd);
        memset(bge, 0, sizeof(bge));
        bge[0].binding = 6u;
        bge[0].texture = rw_tex2;
        bgd.entry_count = 1u;
        lnv_gpu_cmd_set_bind_group(cmd, 1u, &bgd);
        lnv_gpu_cmd_dispatch(cmd, 1u, 1u, 1u);
        lnv_gpu_cmd_end_compute_pass(cmd);
        lnv_gpu_cmd_copy_buffer(cmd, out_buf, 0u, rb_u32, 0u, 64u);
        memset(&reg, 0, sizeof(reg));
        reg.width = 4u;
        reg.height = 4u;
        lnv_gpu_cmd_copy_texture_to_buffer(cmd, rw_tex2, &reg, rb_px, 0u, LNV_GPU_COPY_PITCH_ALIGNMENT);
        LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
        LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
        LNV_CHECK_OK(lnv_gpu_wait_idle(f.dev));

        memset(out_vals, 0, sizeof(out_vals));
        LNV_CHECK_OK(lnv_gpu_buffer_read(f.dev, rb_u32, 0u, out_vals, sizeof(out_vals)));
        for (i = 0; i < 16u; ++i) LNV_CHECK_EQ_U64(out_vals[i], 100u + i);
        memset(tex2_px, 0, sizeof(tex2_px));
        LNV_CHECK_OK(lnv_gpu_buffer_read(f.dev, rb_px, 0u, tex2_px, sizeof(tex2_px)));
        LNV_CHECK_EQ_U64(tex2_px[0], 255u);
        LNV_CHECK_EQ_U64(tex2_px[1], 0u);
        LNV_CHECK_EQ_U64(tex2_px[2], 255u);
        LNV_CHECK_EQ_U64(tex2_px[3], 255u);
    }

    lnv_gpu_texture_destroy(f.dev, rw_tex2);
    lnv_gpu_texture_destroy(f.dev, rw_arr);
    lnv_gpu_texture_destroy(f.dev, rw_tex);
    lnv_gpu_buffer_destroy(f.dev, ib);
    lnv_gpu_buffer_destroy(f.dev, vb_inst);
    lnv_gpu_buffer_destroy(f.dev, vb_right);
    lnv_gpu_buffer_destroy(f.dev, vb_left);
    lnv_gpu_buffer_destroy(f.dev, rb_px);
    lnv_gpu_buffer_destroy(f.dev, rb_u32);
    lnv_gpu_buffer_destroy(f.dev, ind_buf);
    lnv_gpu_buffer_destroy(f.dev, ind_in);
    lnv_gpu_buffer_destroy(f.dev, out_buf);
    lnv_gpu_buffer_destroy(f.dev, in_buf);
    lnv_gpu_pipeline_destroy(f.dev, pipe_arr);
    lnv_gpu_pipeline_destroy(f.dev, pipe_ssbo);
    lnv_gpu_compute_pipeline_destroy(f.dev, cpipe_ind);
    lnv_gpu_compute_pipeline_destroy(f.dev, cpipe_arr);
    lnv_gpu_compute_pipeline_destroy(f.dev, cpipe_fill);
    lnv_gpu_shader_destroy(f.dev, ps_arr);
    lnv_gpu_shader_destroy(f.dev, vs_arr);
    lnv_gpu_shader_destroy(f.dev, ps_vcol);
    lnv_gpu_shader_destroy(f.dev, vs_ssbo);
    lnv_gpu_shader_destroy(f.dev, cs_ind);
    lnv_gpu_shader_destroy(f.dev, cs_arr);
    lnv_gpu_shader_destroy(f.dev, cs_fill);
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
    X(timing)           \
    X(shader_format_pruning) \
    X(depth_and_reverse_z) \
    X(stencil_mask)     \
    X(shadow_depth_only_and_pcf) \
    X(msaa_resolve)     \
    X(cube_and_copy_texture) \
    X(compute_and_indirect)

#if defined(LNV_TEST_D3D11)
#  define D3D11_WRAP(name) static void d3d11_##name(void) { t_##name(LNV_GPU_BACKEND_D3D11); }
RENDER_TESTS(D3D11_WRAP)
#  define D3D11_ENTRY(name) {"gpu.d3d11." #name, d3d11_##name},
LNV_TEST_SUITE(gpu_render_d3d11) = {RENDER_TESTS(D3D11_ENTRY)};
LNV_TEST_SUITE_COUNT(gpu_render_d3d11);
#endif

#if defined(LNV_TEST_D3D12)
#  define D3D12_WRAP(name) static void d3d12_##name(void) { t_##name(LNV_GPU_BACKEND_D3D12); }
RENDER_TESTS(D3D12_WRAP)
#  define D3D12_ENTRY(name) {"gpu.d3d12." #name, d3d12_##name},
LNV_TEST_SUITE(gpu_render_d3d12) = {RENDER_TESTS(D3D12_ENTRY)};
LNV_TEST_SUITE_COUNT(gpu_render_d3d12);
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

#if defined(LNV_TEST_GLES3)
#  define GLES3_WRAP(name)                                              \
    static void gles3_##name(void)                                      \
    {                                                                   \
        if (!render_skip(LNV_GPU_BACKEND_GLES3)) t_##name(LNV_GPU_BACKEND_GLES3); \
    }
RENDER_TESTS(GLES3_WRAP)
#  define GLES3_ENTRY(name) {"gpu.gles3." #name, gles3_##name},
LNV_TEST_SUITE(gpu_render_gles3) = {RENDER_TESTS(GLES3_ENTRY)};
LNV_TEST_SUITE_COUNT(gpu_render_gles3);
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
    caps = lnv_gpu_caps_init();
    LNV_CHECK_OK(lnv_gpu_device_caps(f.dev, &caps));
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
    caps = lnv_gpu_caps_init();
    LNV_CHECK_OK(lnv_gpu_device_caps(dev, &caps));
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
