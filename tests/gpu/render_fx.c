/*
 * Lunivect tests - shared rendering fixture (see render_fx.h).
 * SPDX-License-Identifier: MIT
 */
#include "render_fx.h"
#include "shaders/generated/basic.h"

#if defined(LNV_TEST_D3D11)
#  include "lunivect/gpu_d3d11.h"
#  define COBJMACROS
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#  include <d3d11_1.h>
#  include <d3d11sdklayers.h>
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void render_log_write(void *user, const LnvLogRecord *rec)
{
    RenderLog *l = (RenderLog *)user;
    /* Failed calls are logged as "LNV_ERR_...: ..."; the tests check those results themselves.
     * Everything else (validation messages, leaks, fallbacks) counts. */
    if (strncmp(rec->message, "LNV_ERR_", 8) == 0) return;
    l->warnings++;
    (void)snprintf(l->last, sizeof(l->last), "%s", rec->message);
}

static bool env_is(const char *name, const char *value)
{
    const char *v = getenv(name);
    return v != NULL && strcmp(v, value) == 0;
}

uint32_t render_device_flags(LnvGpuBackend backend)
{
    if (backend == LNV_GPU_BACKEND_D3D11) {
        return (env_is("LNV_TEST_D3D11_HARDWARE", "1") ? LNV_GPU_DEVICE_REQUIRE_HARDWARE : LNV_GPU_DEVICE_SOFTWARE) |
               LNV_GPU_DEVICE_DEBUG;
    }
    if (backend == LNV_GPU_BACKEND_D3D12) {
        return (env_is("LNV_TEST_D3D12_HARDWARE", "1") ? LNV_GPU_DEVICE_REQUIRE_HARDWARE : LNV_GPU_DEVICE_SOFTWARE) |
               LNV_GPU_DEVICE_DEBUG;
    }
    if (backend == LNV_GPU_BACKEND_METAL) {
        /* Metal has no software device (RFC-0006); API validation is enabled via MTL_DEBUG_LAYER=1. */
        return LNV_GPU_DEVICE_DEBUG;
    }
    if (backend == LNV_GPU_BACKEND_GLES3) {
#if defined(__linux__) && !defined(__ANDROID__)
        return env_is("LNV_TEST_GLES3_HARDWARE", "1") ? LNV_GPU_DEVICE_REQUIRE_HARDWARE : LNV_GPU_DEVICE_SOFTWARE;
#else
        return 0u;
#endif
    }
    return (env_is("LNV_TEST_VK_HARDWARE", "1") ? LNV_GPU_DEVICE_REQUIRE_HARDWARE : LNV_GPU_DEVICE_SOFTWARE) |
           (env_is("LNV_TEST_VK_VALIDATION", "1") ? LNV_GPU_DEVICE_DEBUG : 0u);
}

bool render_skip(LnvGpuBackend backend)
{
    static int vulkan_state = -1;   /* -1 unknown, 0 available, 1 skip */
    static int gles3_state = -1;
#if defined(_WIN32)
    if (backend == LNV_GPU_BACKEND_GLES3 && !env_is("LNV_TEST_GLES3_REQUIRED", "1")) {
        if (gles3_state < 0) {
            LnvContext *ctx = NULL;
            LnvContextDesc cd = lnv_context_desc_default();
            LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();
            LnvGpuDevice *dev = NULL;
            LnvResult r;
            gles3_state = 1;
            if (lnv_context_create(&cd, &ctx) == LNV_OK) {
                dd.backend = LNV_GPU_BACKEND_GLES3;
                dd.flags = render_device_flags(LNV_GPU_BACKEND_GLES3);
                r = lnv_gpu_device_create(ctx, &dd, &dev);
                if (r == LNV_OK) {
                    gles3_state = 0;
                    lnv_gpu_device_destroy(dev);
                } else if (r == LNV_ERR_UNSUPPORTED) {
                    printf("  SKIP GLES3 tests (win32 lacks OpenGL 3.3 Core): %s\n", lnv_context_last_error(ctx));
                } else {
                    gles3_state = 0;
                }
                lnv_context_destroy(ctx);
            }
        }
        return gles3_state == 1;
    }
#else
    (void)gles3_state;
#endif
    if (backend != LNV_GPU_BACKEND_VULKAN || !env_is("LNV_TEST_VK_OPTIONAL", "1")) return false;
    if (vulkan_state < 0) {
        LnvContext *ctx = NULL;
        LnvContextDesc cd = lnv_context_desc_default();
        LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();
        LnvGpuDevice *dev = NULL;
        vulkan_state = 1;
        if (lnv_context_create(&cd, &ctx) == LNV_OK) {
            dd.backend = LNV_GPU_BACKEND_VULKAN;
            dd.flags = render_device_flags(LNV_GPU_BACKEND_VULKAN) & ~LNV_GPU_DEVICE_DEBUG;
            if (lnv_gpu_device_create(ctx, &dd, &dev) == LNV_OK) {
                vulkan_state = 0;
                lnv_gpu_device_destroy(dev);
            } else {
                printf("  SKIP Vulkan tests (LNV_TEST_VK_OPTIONAL=1, T1-GPU-03): %s\n", lnv_context_last_error(ctx));
            }
            lnv_context_destroy(ctx);
        }
    }
    return vulkan_state == 1;
}

LnvGpuShader render_shader(LnvGpuDevice *dev, bool (*fn)(LnvGpuShaderFormat, LnvGpuShaderDesc *))
{
    LnvGpuCaps caps = lnv_gpu_caps_init();
    LnvGpuShaderDesc d;
    LnvGpuShader s = {0};
    if (lnv_gpu_device_caps(dev, &caps) == LNV_OK && fn(caps.shader_format, &d)) {
        (void)lnv_gpu_shader_create(dev, &d, &s);
    }
    return s;
}

static const LnvGpuVertexBufferLayout k_vb_layout = {16, LNV_GPU_STEP_VERTEX};
static const LnvGpuVertexAttribute k_attrs[] = {{0, LNV_GPU_VERTEX_FLOAT2, 0, 0}, {1, LNV_GPU_VERTEX_FLOAT2, 8, 0}};

static LnvGpuPipeline render_pipeline(RenderFx *f, LnvGpuShader fs, bool blend)
{
    LnvGpuPipelineDesc d;
    LnvGpuColorTarget t;
    LnvGpuPipeline p = {0};
    memset(&d, 0, sizeof(d));
    memset(&t, 0, sizeof(t));
    t.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    if (blend) {
        t.blend.enabled = true;
        t.blend.src_color = LNV_GPU_BLEND_SRC_ALPHA;
        t.blend.dst_color = LNV_GPU_BLEND_ONE_MINUS_SRC_ALPHA;
        t.blend.src_alpha = LNV_GPU_BLEND_ONE;
        t.blend.dst_alpha = LNV_GPU_BLEND_ONE_MINUS_SRC_ALPHA;
    }
    d.size = (uint32_t)sizeof(d);
    d.vertex_shader = f->vs;
    d.fragment_shader = fs;
    d.vertex_buffers = &k_vb_layout;
    d.vertex_buffer_count = 1;
    d.attributes = k_attrs;
    d.attribute_count = 2;
    d.color_targets = &t;
    d.color_target_count = 1;
    d.debug_name = blend ? "blend" : "solid";
    (void)lnv_gpu_pipeline_create(f->dev, &d, &p);
    return p;
}

bool render_fx_context(RenderFx *f)
{
    LnvContextDesc cd = lnv_context_desc_default();
    memset(f, 0, sizeof(*f));
    f->sink = lnv_log_sink_init();
    f->sink.write = render_log_write;
    f->sink.user = &f->log;
    f->sink.min_level = LNV_LOG_WARN;
    cd.log = &f->sink;
    cd.flags = LNV_CONTEXT_CHECK_THREAD;
    return lnv_context_create(&cd, &f->ctx) == LNV_OK;
}

bool render_fx_setup(RenderFx *f)
{
    LnvGpuTextureDesc td;
    LnvGpuSamplerDesc sd;
    LnvGpuBufferDesc bd;
    f->vs = render_shader(f->dev, lnv_shader_basic_vs_main);
    f->ps_color = render_shader(f->dev, lnv_shader_basic_ps_color);
    f->ps_tex = render_shader(f->dev, lnv_shader_basic_ps_tex);
    f->color = render_pipeline(f, f->ps_color, false);
    f->color_blend = render_pipeline(f, f->ps_color, true);
    f->tex = render_pipeline(f, f->ps_tex, false);
    memset(&sd, 0, sizeof(sd));
    sd.size = (uint32_t)sizeof(sd);
    sd.debug_name = "nearest";
    (void)lnv_gpu_sampler_create(f->dev, &sd, &f->nearest);
    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.width = RT_SIZE;
    td.height = RT_SIZE;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    td.debug_name = "rt";
    (void)lnv_gpu_texture_create(f->dev, &td, NULL, &f->rt);
    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = 256u * RT_SIZE;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    bd.debug_name = "readback";
    (void)lnv_gpu_buffer_create(f->dev, &bd, NULL, &f->rb);
    if (!(f->vs.id && f->ps_color.id && f->ps_tex.id && f->color.id && f->color_blend.id && f->tex.id && f->nearest.id &&
          f->rt.id && f->rb.id)) {
        fprintf(stderr, "  setup: %s\n", lnv_context_last_error(f->ctx));
        return false;
    }
    return true;
}

bool render_fx_init(RenderFx *f, LnvGpuBackend backend)
{
    LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();
    if (!render_fx_context(f)) return false;
    dd.backend = backend;
    dd.flags = render_device_flags(backend);
    if (lnv_gpu_device_create(f->ctx, &dd, &f->dev) != LNV_OK) {
        fprintf(stderr, "  device (%s): %s\n", lnv_gpu_backend_name(backend), lnv_context_last_error(f->ctx));
        if (backend == LNV_GPU_BACKEND_VULKAN && (dd.flags & LNV_GPU_DEVICE_SOFTWARE)) {
            fprintf(stderr, "  the Vulkan tests run on lavapipe: install Mesa's lavapipe driver (on Windows point "
                            "VK_ADD_DRIVER_FILES at lvp_icd.x86_64.json; elevated processes ignore it, register the file "
                            "under HKLM\\SOFTWARE\\Khronos\\Vulkan\\Drivers instead), or set LNV_TEST_VK_HARDWARE=1\n");
        }
        return false;
    }
    return render_fx_setup(f);
}

void render_fx_destroy_objects(RenderFx *f)
{
    if (f->dev == NULL) return;
    lnv_gpu_pipeline_destroy(f->dev, f->color);
    lnv_gpu_pipeline_destroy(f->dev, f->color_blend);
    lnv_gpu_pipeline_destroy(f->dev, f->tex);
    lnv_gpu_shader_destroy(f->dev, f->vs);
    lnv_gpu_shader_destroy(f->dev, f->ps_color);
    lnv_gpu_shader_destroy(f->dev, f->ps_tex);
    lnv_gpu_sampler_destroy(f->dev, f->nearest);
    lnv_gpu_texture_destroy(f->dev, f->rt);
    lnv_gpu_buffer_destroy(f->dev, f->rb);
    memset(&f->vs, 0, sizeof(RenderFx) - offsetof(RenderFx, vs));
}

#if defined(LNV_TEST_D3D11)
/* Fails the test for every warning or error the D3D11 debug layer stored (if it is active). */
static void check_d3d11_debug_layer(LnvGpuDevice *dev, int line)
{
    static bool status_logged = false;
    ID3D11Device *d3d = lnv_gpu_d3d11_device(dev);
    ID3D11InfoQueue *q = NULL;
    UINT64 i, n;
    if (d3d == NULL) return;
    if (FAILED(ID3D11Device_QueryInterface(d3d, &IID_ID3D11InfoQueue, (void **)&q))) {
        if (!status_logged) {
            printf("  D3D11 debug layer: unavailable (ID3D11InfoQueue missing; Graphics Tools not installed; KI-016)\n");
            status_logged = true;
        }
        return;
    }
    if (!status_logged) {
        printf("  D3D11 debug layer: active (ID3D11InfoQueue zero-warning check enabled; KI-016)\n");
        status_logged = true;
    }
    n = ID3D11InfoQueue_GetNumStoredMessages(q);
    for (i = 0; i < n; ++i) {
        SIZE_T len = 0;
        D3D11_MESSAGE *m;
        (void)ID3D11InfoQueue_GetMessage(q, i, NULL, &len);
        m = (D3D11_MESSAGE *)malloc(len);
        if (m == NULL) break;
        if (SUCCEEDED(ID3D11InfoQueue_GetMessage(q, i, m, &len)) && m->Severity <= D3D11_MESSAGE_SEVERITY_WARNING) {
            lnv_test_failf(__FILE__, line, "D3D11 debug layer: %.*s", (int)m->DescriptionByteLength, m->pDescription);
        }
        free(m);
    }
    ID3D11InfoQueue_ClearStoredMessages(q);
    ID3D11InfoQueue_Release(q);
}
#endif

void render_fx_destroy(RenderFx *f, int line)
{
    if (f->dev != NULL) {
        (void)lnv_gpu_wait_idle(f->dev);
#if defined(LNV_TEST_D3D11)
        check_d3d11_debug_layer(f->dev, line);
#endif
    }
    render_fx_destroy_objects(f);
    lnv_gpu_device_destroy(f->dev);   /* leaks are logged as warnings */
    f->dev = NULL;
    if (f->log.warnings != 0) {
        lnv_test_failf(__FILE__, line, "%d warning(s) or error(s) were logged; the last: %s", f->log.warnings, f->log.last);
    }
    lnv_context_destroy(f->ctx);
    f->ctx = NULL;
}

void render_quad(Vtx *v, float x0, float y0, float x1, float y1)
{
    Vtx tl = {x0, y1, 0, 0}, tr = {x1, y1, 1, 0}, bl = {x0, y0, 0, 1}, br = {x1, y0, 1, 1};
    v[0] = tl;
    v[1] = tr;
    v[2] = bl;
    v[3] = bl;
    v[4] = tr;
    v[5] = br;
}

LnvGpuCommandBuffer *render_begin_rt_pass(RenderFx *f, float r, float g, float b, float a)
{
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuColorAttachment att;
    LnvGpuRenderPassDesc rp;
    if (lnv_gpu_acquire_command_buffer(f->dev, &cmd) != LNV_OK) return NULL;
    memset(&att, 0, sizeof(att));
    att.texture = f->rt;
    att.load = LNV_GPU_LOAD_CLEAR;
    att.clear[0] = r;
    att.clear[1] = g;
    att.clear[2] = b;
    att.clear[3] = a;
    rp = lnv_gpu_render_pass_desc_default();
    rp.color = &att;
    rp.color_count = 1;
    lnv_gpu_cmd_begin_render_pass(cmd, &rp);
    return cmd;
}

bool render_read_rt(RenderFx *f, unsigned char *px)
{
    LnvGpuCommandBuffer *cmd = NULL;
    static unsigned char raw[256 * RT_SIZE];
    int y;
    if (lnv_gpu_begin_frame(f->dev, NULL) != LNV_OK || lnv_gpu_acquire_command_buffer(f->dev, &cmd) != LNV_OK) return false;
    lnv_gpu_cmd_copy_texture_to_buffer(cmd, f->rt, NULL, f->rb, 0, 256);
    if (lnv_gpu_submit(f->dev, cmd) != LNV_OK || lnv_gpu_end_frame(f->dev) != LNV_OK) return false;
    if (lnv_gpu_wait_idle(f->dev) != LNV_OK) return false;
    if (lnv_gpu_buffer_read(f->dev, f->rb, 0, raw, sizeof(raw)) != LNV_OK) return false;
    for (y = 0; y < RT_SIZE; ++y) memcpy(px + y * RT_SIZE * 4, raw + y * 256, RT_SIZE * 4);
    return true;
}

bool render_px_near(const unsigned char *px, int x, int y, int r, int g, int b, int a)
{
    const unsigned char *p = px + (y * RT_SIZE + x) * 4;
    int d0 = p[0] - r, d1 = p[1] - g, d2 = p[2] - b, d3 = p[3] - a;
    return d0 >= -1 && d0 <= 1 && d1 >= -1 && d1 <= 1 && d2 >= -1 && d2 <= 1 && d3 >= -1 && d3 <= 1;
}
