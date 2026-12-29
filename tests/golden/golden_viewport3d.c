/*
 * Lunivect tests - Golden scenes of Viewport3D, a scene inside of a UI (T6-VAL-01, RFC-0024 §5).
 * SPDX-License-Identifier: MIT
 *
 *   v3d_plain_100, v3d_plain_125: a lit scene with shadows on the background of the widget, at two scales
 *   v3d_layers_100: a view without a background, with round corners and half transparent, between other things of the UI
 */
#include "golden.h"
#include "lnv_test.h"
#include "lunivect/core.h"
#include "lunivect/ext/viewport3d.h"
#include "lunivect/gpu.h"
#include "lunivect/ui_widgets.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define V3D_G_RINGS 16u
#define V3D_G_PARTS 24u
#define V3D_G_PI 3.14159265358979323846f

typedef struct V3dGScene_ {
    LnvR3dMesh ball, box;
    LnvR3dMaterial mat[4];
} V3dGScene_;

static bool v3d_g_env_on(const char *name)
{
    const char *v = getenv(name);
    return v != NULL && v[0] != '\0' && strcmp(v, "0") != 0;
}

static uint32_t v3d_g_device_flags(LnvGpuBackend backend)
{
    uint32_t flags = LNV_GPU_DEVICE_DEBUG;
    if (backend != LNV_GPU_BACKEND_METAL && !v3d_g_env_on("LNV_GOLDEN_HARDWARE")) flags |= LNV_GPU_DEVICE_SOFTWARE;
    if (backend == LNV_GPU_BACKEND_VULKAN && !v3d_g_env_on("LNV_TEST_VK_VALIDATION")) flags &= ~(uint32_t)LNV_GPU_DEVICE_DEBUG;
    return flags;
}

/* The unit sphere. */
static LnvR3dMesh v3d_g_ball(LnvRender3D *r3d)
{
    enum { COUNT = (V3D_G_RINGS + 1u) * (V3D_G_PARTS + 1u) };
    static LnvVec3 pos[COUNT];
    static uint16_t idx[V3D_G_RINGS * V3D_G_PARTS * 6u];
    LnvR3dMeshDesc md = lnv_r3d_mesh_desc_init();
    LnvR3dMesh m = {0u};
    uint32_t r, p, n = 0u;
    for (r = 0u; r <= V3D_G_RINGS; ++r) {
        const float down = V3D_G_PI * (float)r / (float)V3D_G_RINGS;
        for (p = 0u; p <= V3D_G_PARTS; ++p) {
            const float round = 2.0f * V3D_G_PI * (float)p / (float)V3D_G_PARTS;
            pos[r * (V3D_G_PARTS + 1u) + p] = lnv_vec3(sinf(down) * sinf(round), cosf(down), sinf(down) * cosf(round));
        }
    }
    for (r = 0u; r < V3D_G_RINGS; ++r) {
        for (p = 0u; p < V3D_G_PARTS; ++p) {
            const uint32_t a = r * (V3D_G_PARTS + 1u) + p, b = a + V3D_G_PARTS + 1u;
            idx[n++] = (uint16_t)a; idx[n++] = (uint16_t)b; idx[n++] = (uint16_t)(b + 1u);
            idx[n++] = (uint16_t)a; idx[n++] = (uint16_t)(b + 1u); idx[n++] = (uint16_t)(a + 1u);
        }
    }
    md.positions = pos;
    md.normals = pos;
    md.vertex_count = COUNT;
    md.index_format = LNV_R3D_INDEX_UINT16;
    md.indices = idx;
    md.index_count = n;
    LNV_CHECK_OK(lnv_r3d_mesh_create(r3d, &md, &m));
    return m;
}

/* From -1 to 1. */
static LnvR3dMesh v3d_g_box(LnvRender3D *r3d)
{
    LnvVec3 pos[24], nrm[24];
    uint16_t idx[36];
    LnvR3dMeshDesc md = lnv_r3d_mesh_desc_init();
    LnvR3dMesh m = {0u};
    uint32_t f, c, n = 0u;
    for (f = 0u; f < 6u; ++f) {
        const uint32_t axis = f / 2u, u = (axis + 1u) % 3u, v = (axis + 2u) % 3u;
        const float side = (f & 1u) != 0u ? -1.0f : 1.0f;
        for (c = 0u; c < 4u; ++c) {
            float p[3] = {0.0f, 0.0f, 0.0f};
            p[axis] = side;
            p[u] = (c == 1u || c == 2u ? 1.0f : -1.0f) * side;
            p[v] = c >= 2u ? 1.0f : -1.0f;
            pos[f * 4u + c] = lnv_vec3(p[0], p[1], p[2]);
            p[u] = p[v] = 0.0f;
            nrm[f * 4u + c] = lnv_vec3(p[0], p[1], p[2]);
        }
        for (c = 1u; c < 3u; ++c) {
            idx[n++] = (uint16_t)(f * 4u);
            idx[n++] = (uint16_t)(f * 4u + c);
            idx[n++] = (uint16_t)(f * 4u + c + 1u);
        }
    }
    md.positions = pos;
    md.normals = nrm;
    md.vertex_count = 24u;
    md.index_format = LNV_R3D_INDEX_UINT16;
    md.indices = idx;
    md.index_count = n;
    LNV_CHECK_OK(lnv_r3d_mesh_create(r3d, &md, &m));
    return m;
}

static void v3d_g_put(LnvScene3D *scene, LnvR3dMesh mesh, LnvR3dMaterial mat, LnvVec3 at, LnvVec3 size)
{
    LnvS3dTransform t = lnv_s3d_transform_init();
    LnvS3dNode n = {0u};
    LNV_CHECK_OK(lnv_s3d_node_create(scene, (LnvS3dNode){0u}, NULL, &n));
    LNV_CHECK_OK(lnv_s3d_node_set_mesh(scene, n, mesh, &mat, 1u));
    t.translation = at;
    t.scale = size;
    LNV_CHECK_OK(lnv_s3d_node_set_trs(scene, n, &t));
}

/* A floor, a golden ball, a blue box, and a red ball that lets through what is behind it. */
static void v3d_g_fill(LnvRender3D *r3d, LnvScene3D *scene, bool floor, V3dGScene_ *s)
{
    static const struct { float r, g, b, a, metallic, roughness; } k[4] = {
        {0.55f, 0.56f, 0.60f, 1.0f, 0.0f, 0.9f},
        {1.00f, 0.70f, 0.25f, 1.0f, 0.6f, 0.35f},
        {0.10f, 0.30f, 0.90f, 1.0f, 0.0f, 0.5f},
        {0.95f, 0.10f, 0.12f, 0.5f, 0.0f, 0.3f},
    };
    LnvR3dLight sun = lnv_r3d_light_init();
    LnvS3dNode n = {0u};
    uint32_t i;
    s->ball = v3d_g_ball(r3d);
    s->box = v3d_g_box(r3d);
    for (i = 0u; i < 4u; ++i) {
        LnvR3dMaterialDesc md = lnv_r3d_material_desc_init();
        md.base_color_factor.r = k[i].r;
        md.base_color_factor.g = k[i].g;
        md.base_color_factor.b = k[i].b;
        md.base_color_factor.a = k[i].a;
        md.metallic_factor = k[i].metallic;
        md.roughness_factor = k[i].roughness;
        if (k[i].a < 1.0f) {
            md.alpha_mode = LNV_R3D_ALPHA_BLEND;
            md.cast_shadows = false;
        }
        LNV_CHECK_OK(lnv_r3d_material_create(r3d, &md, &s->mat[i]));
    }
    if (floor) v3d_g_put(scene, s->box, s->mat[0], lnv_vec3(0.0f, -0.05f, 0.0f), lnv_vec3(2.6f, 0.05f, 1.6f));
    v3d_g_put(scene, s->ball, s->mat[1], lnv_vec3(-1.1f, 0.8f, 0.0f), lnv_vec3(0.8f, 0.8f, 0.8f));
    v3d_g_put(scene, s->box, s->mat[2], lnv_vec3(0.9f, 0.55f, -0.5f), lnv_vec3(0.55f, 0.55f, 0.55f));
    v3d_g_put(scene, s->ball, s->mat[3], lnv_vec3(0.5f, 0.5f, 0.8f), lnv_vec3(0.5f, 0.5f, 0.5f));
    sun.direction = lnv_vec3(-0.45f, -0.8f, -0.4f);
    sun.intensity = 3.0f;
    sun.cast_shadows = true;
    LNV_CHECK_OK(lnv_s3d_node_create(scene, (LnvS3dNode){0u}, "sun", &n));
    LNV_CHECK_OK(lnv_s3d_node_set_light(scene, n, &sun));
}

static LnvNode v3d_g_add(LnvUi *ui, LnvNode parent, LnvWidgetClassId cls, LnvRect at, float radius, LnvColor8 fill)
{
    LnvNode n = {0u};
    LnvValue v;
    LNV_CHECK_OK(lnv_node_create(ui, cls, &n));
    LNV_CHECK_OK(lnv_node_set_length(ui, n, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(at.x)));
    LNV_CHECK_OK(lnv_node_set_length(ui, n, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(at.y)));
    LNV_CHECK_OK(lnv_node_set_length(ui, n, LNV_PROP_WIDTH, lnv_length_dp(at.w)));
    LNV_CHECK_OK(lnv_node_set_length(ui, n, LNV_PROP_HEIGHT, lnv_length_dp(at.h)));
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_CORNER_RADII;
    v.u.radii = lnv_corner_radii(radius);
    LNV_CHECK_OK(lnv_node_set(ui, n, LNV_PROP_CORNER_RADIUS, &v));
    v.type = LNV_VALUE_BRUSH;
    v.u.brush = lnv_paint_solid(fill);
    LNV_CHECK_OK(lnv_node_set(ui, n, LNV_PROP_BACKGROUND, &v));
    LNV_CHECK_OK(lnv_node_append(ui, parent, n));
    return n;
}

static void v3d_g_draw(LnvGpuDevice *dev, LnvRender2D *r2d, LnvUi *ui, LnvGpuTexture tex, uint32_t w, uint32_t h, float scale,
                       int64_t time_ns, bool wide)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    LnvRender2DTarget target;
    LnvCanvas *canvas = NULL;
    fi.width = (float)w / scale;
    fi.height = (float)h / scale;
    fi.content_scale = scale;
    fi.time_ns = time_ns;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
    LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
    memset(&target, 0, sizeof(target));
    target.size = (uint32_t)sizeof(target);
    target.texture = tex;
    target.load = LNV_GPU_LOAD_CLEAR;
    target.clear_color = lnv_color8(238u, 240u, 244u, 255u);
    target.content_scale = scale;
    target.time_ns = time_ns;
    if (wide) {
        target.encoding = LNV_GPU_ENCODING_EXTENDED_SRGB;
        target.headroom = 4.0f;
    }
    LNV_REQUIRE(lnv_render2d_begin(r2d, &target, &canvas) == LNV_OK);
    LNV_CHECK_OK(lnv_ui_draw(ui, canvas));
    LNV_CHECK_OK(lnv_render2d_end(r2d, canvas, NULL));
    LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);
}

static float v3d_g_half(const unsigned char *p)
{
    const uint32_t v = (uint32_t)p[0] | ((uint32_t)p[1] << 8), e = (v >> 10) & 31u;
    const float m = (float)(v & 1023u) / 1024.0f, x = e == 0u ? ldexpf(m, -14) : ldexpf(1.0f + m, (int)e - 15);
    return (v & 0x8000u) != 0u ? -x : x;
}

/* `wide`: from half floats to 8 bits; false if one is not from 0 to 1. */
static bool v3d_g_read(LnvGpuDevice *dev, LnvGpuTexture tex, uint32_t w, uint32_t h, bool wide, unsigned char *out)
{
    const uint32_t pitch = (w * (wide ? 8u : 4u) + 255u) & ~255u;
    bool inside = true;
    LnvGpuBufferDesc bd;
    LnvGpuBuffer rb = {0u};
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuTextureRegion reg;
    unsigned char *raw = (unsigned char *)malloc((size_t)pitch * h);
    uint32_t y, x;
    if (raw == NULL) return false;
    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = (uint64_t)pitch * h;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    LNV_CHECK_OK(lnv_gpu_buffer_create(dev, &bd, NULL, &rb));
    memset(&reg, 0, sizeof(reg));
    reg.width = w;
    reg.height = h;
    LNV_CHECK_OK(lnv_gpu_begin_frame(dev, NULL));
    LNV_CHECK_OK(lnv_gpu_acquire_command_buffer(dev, &cmd));
    lnv_gpu_cmd_copy_texture_to_buffer(cmd, tex, &reg, rb, 0u, pitch);
    LNV_CHECK_OK(lnv_gpu_submit(dev, cmd));
    LNV_CHECK_OK(lnv_gpu_end_frame(dev));
    LNV_CHECK_OK(lnv_gpu_wait_idle(dev));
    LNV_CHECK_OK(lnv_gpu_buffer_read(dev, rb, 0u, raw, (uint64_t)pitch * h));
    for (y = 0u; y < h; ++y) {
        const unsigned char *row = raw + (size_t)y * pitch;
        if (!wide) memcpy(out + (size_t)y * w * 4u, row, (size_t)w * 4u);
        for (x = 0u; wide && x < w * 4u; ++x) {
            const float v = v3d_g_half(row + (size_t)x * 2u);
            if (!(v >= -0.002f && v <= 1.002f)) inside = false;
            out[(size_t)y * w * 4u + x] = (unsigned char)(fminf(fmaxf(v, 0.0f), 1.0f) * 255.0f + 0.5f);
        }
    }
    lnv_gpu_buffer_destroy(dev, rb);
    free(raw);
    return inside;
}

/* The same in a window with wide colours: nothing of the scene is brighter there, or another colour (RFC-0055). `off`: levels; 2 where
 * half transparent things lie over each other, as with 8 bits each of them is rounded. */
static void v3d_g_wide(LnvGpuDevice *dev, LnvRender2D *r2d, LnvUi *ui, const char *bname, uint32_t w, uint32_t h, float scale,
                       const unsigned char *plain, int off)
{
    LnvGpuTextureDesc td = lnv_gpu_texture_desc_default();
    LnvGpuTexture tex = {0u};
    unsigned char *rgba = (unsigned char *)malloc((size_t)w * h * 4u);
    size_t i;
    int worst = 0;
    if (rgba == NULL) return;
    td.format = LNV_GPU_FORMAT_RGBA16_FLOAT;
    td.width = w;
    td.height = h;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    if (lnv_gpu_texture_create(dev, &td, NULL, &tex) == LNV_OK) {
        v3d_g_draw(dev, r2d, ui, tex, w, h, scale, 80 * LNV_NS_PER_MS, true);
        LNV_CHECK(v3d_g_read(dev, tex, w, h, true, rgba));
        for (i = 0u; i < (size_t)w * h * 4u; ++i) {
            const int d = abs((int)rgba[i] - (int)plain[i]);
            if (d > worst) worst = d;
        }
        if (worst > off) lnv_test_failf(__FILE__, __LINE__, "%s: the wide picture is up to %d levels off", bname, worst);
        lnv_gpu_texture_destroy(dev, tex);
    }
    free(rgba);
}

static void v3d_g_run(LnvGpuBackend backend, uint32_t mode)
{
    static const struct { const char *name; uint32_t w, h; float scale; } modes[3] = {
        {"v3d_plain_100", 320u, 220u, 1.0f}, {"v3d_plain_125", 400u, 275u, 1.25f}, {"v3d_layers_100", 320u, 220u, 1.0f},
    };
    const char *const bname = backend == LNV_GPU_BACKEND_D3D11 ? "d3d11" : backend == LNV_GPU_BACKEND_D3D12 ? "d3d12"
                            : backend == LNV_GPU_BACKEND_VULKAN ? "vulkan" : backend == LNV_GPU_BACKEND_METAL ? "metal" : "gles3";
    const uint32_t w = modes[mode].w, h = modes[mode].h;
    const bool layers = mode == 2u;
    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    LnvRender2D *r2d = NULL;
    LnvRender3D *r3d = NULL;
    LnvScene3D *scene = NULL;
    LnvUi *ui = NULL;
    LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
    LnvGpuTextureDesc td = lnv_gpu_texture_desc_default();
    LnvGpuTexture tex = {0u};
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvNode page = {0u}, view;
    LnvR3dBounds box;
    V3dGScene_ made;
    unsigned char *rgba;
    char msg[512];
    int i;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    gd.backend = backend;
    gd.flags = v3d_g_device_flags(backend);
    if (lnv_gpu_device_create(ctx, &gd, &dev) != LNV_OK) {
        LNV_CHECK(backend == LNV_GPU_BACKEND_GLES3 && !v3d_g_env_on("LNV_TEST_GLES3_REQUIRED"));
        printf("  SKIP golden.%s.%s (no device): %s\n", bname, modes[mode].name, lnv_context_last_error(ctx));
        lnv_context_destroy(ctx);
        return;
    }
    LNV_REQUIRE(lnv_render2d_create(dev, NULL, &r2d) == LNV_OK);
    LNV_REQUIRE(lnv_r3d_create(dev, NULL, &r3d) == LNV_OK);
    LNV_REQUIRE(lnv_s3d_create(r3d, NULL, &scene) == LNV_OK);
    v3d_g_fill(r3d, scene, !layers, &made);
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.width = w;
    td.height = h;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &tex) == LNV_OK);
    ud.render2d = r2d;
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_widget_viewport3d(ui) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ABSOLUTE, &page) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, lnv_ui_root(ui), page) == LNV_OK);
    if (layers) {
        for (i = 0; i < 8; ++i) {
            (void)v3d_g_add(ui, page, LNV_WIDGET_ABSOLUTE, lnv_rect(20.0f + 36.0f * (float)i, 0.0f, 18.0f, 220.0f), 0.0f,
                            lnv_color8((uint8_t)(40 + 24 * i), 150u, (uint8_t)(220 - 20 * i), 255u));
        }
    }
    view = v3d_g_add(ui, page, LNV_WIDGET_VIEWPORT3D, lnv_rect(12.0f, 10.0f, 296.0f, 200.0f), layers ? 32.0f : 6.0f,
                     layers ? lnv_color8(255u, 255u, 255u, 90u) : lnv_color8(28u, 32u, 40u, 255u));
    LNV_CHECK_OK(lnv_viewport3d_bind(ui, view, scene, (LnvS3dNode){0u}));
    box.min = lnv_vec3(-2.0f, 0.0f, -1.2f);
    box.max = lnv_vec3(1.6f, 1.6f, 1.4f);
    LNV_CHECK_OK(lnv_viewport3d_fit_bounds(ui, view, box, false));
    if (layers) {
        LNV_CHECK_OK(lnv_node_set_float(ui, view, LNV_PROP_OPACITY, 0.75f));
        (void)v3d_g_add(ui, page, LNV_WIDGET_ABSOLUTE, lnv_rect(170.0f, 120.0f, 120.0f, 70.0f), 12.0f, lnv_color8(20u, 24u, 32u, 140u));
    }
    for (i = 1; i <= 3; ++i) v3d_g_draw(dev, r2d, ui, tex, w, h, modes[mode].scale, (int64_t)i * 16 * LNV_NS_PER_MS, false);
    rgba = (unsigned char *)malloc((size_t)w * h * 4u);
    LNV_REQUIRE(rgba != NULL);
    (void)v3d_g_read(dev, tex, w, h, false, rgba);
    if (!golden_check(bname, modes[mode].name, rgba, w, h, msg, sizeof(msg))) lnv_test_failf(__FILE__, __LINE__, "%s", msg);
    v3d_g_wide(dev, r2d, ui, bname, w, h, modes[mode].scale, rgba, layers ? 2 : 1);
    free(rgba);
    lnv_ui_destroy(ui);
    lnv_s3d_destroy(scene);
    for (i = 0; i < 4; ++i) lnv_r3d_material_destroy(r3d, made.mat[i]);
    lnv_r3d_mesh_destroy(r3d, made.ball);
    lnv_r3d_mesh_destroy(r3d, made.box);
    lnv_gpu_texture_destroy(dev, tex);
    lnv_r3d_destroy(r3d);
    lnv_render2d_destroy(r2d);
    lnv_gpu_device_destroy(dev);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

#define V3D_G_SUITE(name, id)                                               \
    static void test_v3d_g_plain_##name(void) { v3d_g_run(id, 0u); }        \
    static void test_v3d_g_125_##name(void) { v3d_g_run(id, 1u); }          \
    static void test_v3d_g_layers_##name(void) { v3d_g_run(id, 2u); }       \
    LNV_TEST_SUITE(golden_viewport3d_##name) = {                            \
        {"golden." #name ".v3d_plain_100", test_v3d_g_plain_##name},        \
        {"golden." #name ".v3d_plain_125", test_v3d_g_125_##name},          \
        {"golden." #name ".v3d_layers_100", test_v3d_g_layers_##name},      \
    };                                                                      \
    LNV_TEST_SUITE_COUNT(golden_viewport3d_##name)

#if defined(LNV_GOLDEN_D3D11)
V3D_G_SUITE(d3d11, LNV_GPU_BACKEND_D3D11);
#endif
#if defined(LNV_GOLDEN_D3D12)
V3D_G_SUITE(d3d12, LNV_GPU_BACKEND_D3D12);
#endif
#if defined(LNV_GOLDEN_VULKAN)
V3D_G_SUITE(vulkan, LNV_GPU_BACKEND_VULKAN);
#endif
#if defined(LNV_GOLDEN_METAL)
V3D_G_SUITE(metal, LNV_GPU_BACKEND_METAL);
#endif
#if defined(LNV_GOLDEN_GLES3)
V3D_G_SUITE(gles3, LNV_GPU_BACKEND_GLES3);
#endif
