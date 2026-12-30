/*
 * Lunivect Render3D benchmarks (T6-VAL-01, docs/performance/01-budget.md section 5), drawn to a texture without a window.
 * SPDX-License-Identifier: MIT
 *
 *   --scene model   B-R3D-MODEL: a Viewport3D as large as the picture with 100 rings of 5,000 triangles in 5 materials, a sky that
 *                   lights them, a sun with one shadow cascade, tone mapping and 4 samples; some panels of the UI over it. The camera
 *                   turns, so that the view is drawn in every frame.
 *   --scene voxel   B-R3D-VOXEL: a fixed landscape of 16 x 16 chunks of 16 x 16 columns up to 128 blocks high, one mesh for each chunk
 *                   with only the faces that can be seen, one texture, a sun with two shadow cascades, sky and fog, drawn with
 *                   Render3D as a game does it, and a HUD drawn with Render2D. The camera flies along one side and looks across.
 *
 * All of it is made by this program. Times in milliseconds:
 *   frame_ms   from the end of one frame to the end of the next one. Two frames may be on their way, and nothing waits for a screen
 *   cpu_ms     recording and handing over, without waiting for the GPU
 *   gpu_ms     timestamp queries; -1 where the device has none
 *
 * Usage: bench-render3d --scene model|voxel [--width 1920] [--height 1080] [--frames 600] [--warmup 60] [--seconds 8]
 *                       [--backend d3d11|d3d12|vulkan|metal|gles3] [--software] [--csv out.csv] [--picture last.ppm]
 */
#include "lunivect/core.h"
#include "lunivect/ext/viewport3d.h"
#include "lunivect/gpu.h"
#include "lunivect/render2d.h"
#include "lunivect/render3d.h"
#include "lunivect/scene3d.h"
#include "lunivect/ui.h"
#include "lunivect/ui_widgets.h"
#include "bench_picture.h"
#if defined(_WIN32)
#  include "bench_vram_win.h"
#endif

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define B3_PI 3.14159265358979323846f
enum {
    B3_FRAMES = 4000,
    B3_SEG = 50,                          /* a ring has 50 x 50 x 2 triangles */
    B3_RINGS = 100, B3_MATS = 5,
    B3_CHUNKS = 16, B3_BLOCKS = 16, B3_SPAN = B3_CHUNKS * B3_BLOCKS, B3_TOP = 128,
    B3_QUADS = 8192                       /* in one chunk, at most */
};

typedef struct B3Row {
    double frame_ms, cpu_ms, gpu_ms;
    uint64_t gpu_frame, allocs;
    uint32_t draws, shadow_draws, triangles;
} B3Row;

typedef struct B3 {
    LnvGpuDevice *dev;
    LnvRender2D *r2d;
    LnvRender3D *r3d;
    LnvGpuTexture target;
    uint32_t w, h;
    /* model */
    LnvScene3D *scene;
    LnvUi *ui;
    LnvNode view;
    LnvR3dMesh ring;
    /* both */
    LnvR3dMaterial mat[B3_MATS];
    LnvR3dEnv sky;
    /* voxel */
    LnvR3dMesh chunk[B3_CHUNKS * B3_CHUNKS];
    LnvGpuTexture atlas;
    LnvGpuSampler nearest;
    uint32_t quads;
} B3;

static B3Row b3_rows[B3_FRAMES];
static LnvResult b3_result = LNV_OK;
static const char *b3_where = "";

static bool b3_ok(LnvResult r, const char *what)
{
    if (r != LNV_OK && b3_result == LNV_OK) {
        b3_result = r;
        b3_where = what;
    }
    return r == LNV_OK;
}

static void b3_sky(B3 *b, LnvVec3 sun)
{
    LnvR3dProceduralSkyDesc d = lnv_r3d_procedural_sky_desc_init();
    d.sun_direction = lnv_vec3(-sun.x, -sun.y, -sun.z);
    d.cubemap_size = 128u;
    (void)b3_ok(lnv_r3d_env_create_procedural_sky(b->r3d, &d, &b->sky), "sky");
}

/* ==== B-R3D-MODEL ========================================================================== */

static LnvValue b3_len(float dip)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_LENGTH;
    v.u.length.value = dip;
    v.u.length.unit = LNV_UNIT_DP;
    return v;
}

static LnvNode b3_box(LnvUi *ui, LnvNode parent, LnvWidgetClassId cls, LnvRect at, LnvColor8 fill)
{
    static const LnvPropId side[4] = {LNV_PROP_ABSOLUTE_LEFT, LNV_PROP_ABSOLUTE_TOP, LNV_PROP_WIDTH, LNV_PROP_HEIGHT};
    const float dip[4] = {at.x, at.y, at.w, at.h};
    LnvNode n = {0u};
    LnvValue v;
    int i;
    (void)b3_ok(lnv_node_create(ui, cls, &n), "a control");
    for (i = 0; i < 4; ++i) {
        v = b3_len(dip[i]);
        (void)b3_ok(lnv_node_set(ui, n, side[i], &v), "a place");
    }
    v = lnv_value_brush(lnv_paint_solid(fill));
    (void)b3_ok(lnv_node_set(ui, n, LNV_PROP_BACKGROUND, &v), "a colour");
    (void)b3_ok(lnv_node_append(ui, parent, n), "a child");
    return n;
}

static void b3_ring(B3 *b)
{
    static LnvVec3 pos[(B3_SEG + 1) * (B3_SEG + 1)], nrm[(B3_SEG + 1) * (B3_SEG + 1)];
    static uint16_t idx[B3_SEG * B3_SEG * 6];
    LnvR3dMeshDesc d = lnv_r3d_mesh_desc_init();
    uint32_t i, k, n = 0u;
    for (i = 0u; i <= (uint32_t)B3_SEG; ++i) {
        const float a = 2.0f * B3_PI * (float)i / (float)B3_SEG;
        for (k = 0u; k <= (uint32_t)B3_SEG; ++k) {
            const float t = 2.0f * B3_PI * (float)k / (float)B3_SEG;
            nrm[n] = lnv_vec3(cosf(t) * sinf(a), sinf(t), cosf(t) * cosf(a));
            pos[n] = lnv_vec3(sinf(a) + 0.4f * nrm[n].x, 0.4f * nrm[n].y, cosf(a) + 0.4f * nrm[n].z);
            ++n;
        }
    }
    for (i = 0u, n = 0u; i < (uint32_t)B3_SEG; ++i) {
        for (k = 0u; k < (uint32_t)B3_SEG; ++k) {
            const uint32_t p = i * ((uint32_t)B3_SEG + 1u) + k, q = p + (uint32_t)B3_SEG + 1u;
            idx[n++] = (uint16_t)p; idx[n++] = (uint16_t)q; idx[n++] = (uint16_t)(q + 1u);
            idx[n++] = (uint16_t)p; idx[n++] = (uint16_t)(q + 1u); idx[n++] = (uint16_t)(p + 1u);
        }
    }
    d.positions = pos;
    d.normals = nrm;
    d.vertex_count = (uint32_t)LNV_ARRAY_COUNT(pos);
    d.index_format = LNV_R3D_INDEX_UINT16;
    d.indices = idx;
    d.index_count = n;
    (void)b3_ok(lnv_r3d_mesh_create(b->r3d, &d, &b->ring), "the ring");
}

static void b3_model_make(B3 *b, LnvContext *ctx)
{
    static const float look[B3_MATS][5] = {{1.0f, 0.72f, 0.3f, 1.0f, 0.25f}, {0.9f, 0.9f, 0.92f, 1.0f, 0.1f}, {0.8f, 0.1f, 0.08f, 0.0f, 0.35f},
                                           {0.1f, 0.25f, 0.7f, 0.0f, 0.6f}, {0.95f, 0.55f, 0.4f, 1.0f, 0.5f}};
    const LnvS3dNode none = {0u};
    const LnvColor8 dark = {30u, 34u, 42u, 255u}, panel = {250u, 250u, 252u, 235u}, line = {120u, 130u, 150u, 255u};
    LnvViewport3DConfig cfg = lnv_viewport3d_config_init();
    LnvR3dLight sun = lnv_r3d_light_init();
    LnvS3dNode lamp = {0u};
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvNode page;
    uint32_t i;
    sun.direction = lnv_vec3(-0.48f, -0.8f, -0.36f);
    sun.intensity = 3.0f;
    sun.cast_shadows = true;
    b3_ring(b);
    b3_sky(b, sun.direction);
    if (!b3_ok(lnv_s3d_create(b->r3d, NULL, &b->scene), "the scene")) return;
    for (i = 0u; i < (uint32_t)B3_MATS; ++i) {
        LnvR3dMaterialDesc m = lnv_r3d_material_desc_init();
        m.base_color_factor.r = look[i][0];
        m.base_color_factor.g = look[i][1];
        m.base_color_factor.b = look[i][2];
        m.metallic_factor = look[i][3];
        m.roughness_factor = look[i][4];
        (void)b3_ok(lnv_r3d_material_create(b->r3d, &m, &b->mat[i]), "a material");
    }
    for (i = 0u; i < (uint32_t)B3_RINGS; ++i) {
        LnvS3dTransform t = lnv_s3d_transform_init();
        LnvS3dNode n = {0u};
        t.translation = lnv_vec3(3.2f * ((float)(i % 10u) - 4.5f), 0.5f * (float)(i % 3u), 3.2f * ((float)(i / 10u) - 4.5f));
        (void)b3_ok(lnv_s3d_node_create(b->scene, none, "ring", &n), "a node");
        (void)b3_ok(lnv_s3d_node_set_trs(b->scene, n, &t), "a place in the scene");
        (void)b3_ok(lnv_s3d_node_set_mesh(b->scene, n, b->ring, &b->mat[i % (uint32_t)B3_MATS], 1u), "a mesh of the scene");
    }
    (void)b3_ok(lnv_s3d_node_create(b->scene, none, "sun", &lamp), "the sun");
    (void)b3_ok(lnv_s3d_node_set_light(b->scene, lamp, &sun), "the sun");

    ud.render2d = b->r2d;
    if (!b3_ok(lnv_ui_create(ctx, &ud, &b->ui), "the UI")) return;
    (void)b3_ok(lnv_ui_register_builtin_widgets(b->ui, LNV_WIDGETS_LAYOUT), "the controls");
    (void)b3_ok(lnv_ui_register_widget_viewport3d(b->ui), "Viewport3D");
    page = b3_box(b->ui, lnv_ui_root(b->ui), LNV_WIDGET_ABSOLUTE, lnv_rect(0.0f, 0.0f, (float)b->w, (float)b->h), dark);
    b->view = b3_box(b->ui, page, LNV_WIDGET_VIEWPORT3D, lnv_rect(0.0f, 0.0f, (float)b->w, (float)b->h), dark);
    (void)b3_box(b->ui, page, LNV_WIDGET_ABSOLUTE, lnv_rect(12.0f, 12.0f, 260.0f, (float)b->h - 24.0f), panel);
    for (i = 0u; i < 40u; ++i) {
        (void)b3_box(b->ui, page, LNV_WIDGET_ABSOLUTE, lnv_rect(28.0f, 32.0f + 24.0f * (float)i, 100.0f + (float)(i * 37u % 120u), 10.0f), line);
    }
    cfg.env = b->sky;
    cfg.draw_skybox = true;
    cfg.shadows.cascade_count = 1u;
    (void)b3_ok(lnv_viewport3d_set_config(b->ui, b->view, &cfg), "the view");
    (void)b3_ok(lnv_viewport3d_bind(b->ui, b->view, b->scene, none), "the view");
}

static void b3_model_frame(B3 *b, uint32_t f)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    LnvViewport3DOrbit o;
    LnvRender2DTarget t;
    LnvCanvas *c = NULL;
    memset(&o, 0, sizeof(o));
    memset(&t, 0, sizeof(t));
    o.distance = 31.0f;
    o.yaw_rad = 0.01f * (float)f;
    o.pitch_rad = 0.6f;
    (void)b3_ok(lnv_viewport3d_set_orbit(b->ui, b->view, &o, false), "the camera");
    t.size = (uint32_t)sizeof(t);
    t.texture = b->target;
    t.load = LNV_GPU_LOAD_CLEAR;
    t.content_scale = 1.0f;
    fi.width = (float)b->w;
    fi.height = (float)b->h;
    fi.time_ns = t.time_ns = (int64_t)(f + 1u) * 8LL * LNV_NS_PER_MS;
    (void)b3_ok(lnv_ui_begin_frame(b->ui, &fi), "the UI");
    (void)b3_ok(lnv_ui_update(b->ui), "the UI");
    if (!b3_ok(lnv_render2d_begin(b->r2d, &t, &c), "the canvas")) return;
    (void)b3_ok(lnv_ui_draw(b->ui, c), "drawing the UI");
    (void)b3_ok(lnv_render2d_end(b->r2d, c, NULL), "the canvas");
}

/* ==== B-R3D-VOXEL ========================================================================== */

static float b3_bump(float x, float z, float size, uint32_t seed)
{
    const float fx = x / size, fz = z / size;
    const int ix = (int)floorf(fx), iz = (int)floorf(fz);
    float v[4], u = fx - (float)ix, w = fz - (float)iz;
    int i;
    for (i = 0; i < 4; ++i) {
        uint32_t n = (uint32_t)(ix + (i & 1)) * 374761393u + (uint32_t)(iz + (i >> 1)) * 668265263u + seed * 2246822519u;
        n = (n ^ (n >> 13)) * 1274126177u;
        v[i] = (float)((n ^ (n >> 16)) & 0xFFFFu) / 65535.0f;
    }
    u = u * u * (3.0f - 2.0f * u);
    w = w * w * (3.0f - 2.0f * w);
    return (v[0] * (1.0f - u) + v[1] * u) * (1.0f - w) + (v[2] * (1.0f - u) + v[3] * u) * w;
}

/* How many blocks lie at that column. */
static int b3_height(int x, int z)
{
    const float h = 30.0f + 54.0f * b3_bump((float)x, (float)z, 64.0f, 1u) + 14.0f * b3_bump((float)x, (float)z, 19.0f, 2u) +
                    4.0f * b3_bump((float)x, (float)z, 6.0f, 3u);
    const int n = (int)h;
    return n < 1 ? 1 : (n > (int)B3_TOP ? (int)B3_TOP : n);
}

typedef struct B3Faces {
    LnvVec3 pos[B3_QUADS * 4], nrm[B3_QUADS * 4];
    LnvVec2 uv[B3_QUADS * 4];
    uint16_t idx[B3_QUADS * 6];
    uint32_t quads;
} B3Faces;

/* `a`, `b` go round the face so that it is seen from where `n` points; `tile`: of the 4 x 4 in the texture. */
static void b3_face(B3Faces *f, LnvVec3 at, LnvVec3 a, LnvVec3 b, LnvVec3 n, uint32_t tile)
{
    const uint32_t v = f->quads * 4u, i = f->quads * 6u;
    const float u0 = 0.25f * (float)(tile % 4u), v0 = 0.25f * (float)(tile / 4u);
    uint32_t k;
    if (f->quads >= (uint32_t)B3_QUADS) {
        (void)b3_ok(LNV_ERR_LIMIT_EXCEEDED, "the faces of a chunk");
        return;
    }
    f->pos[v] = at;
    f->pos[v + 1u] = lnv_vec3(at.x + a.x, at.y + a.y, at.z + a.z);
    f->pos[v + 2u] = lnv_vec3(at.x + a.x + b.x, at.y + a.y + b.y, at.z + a.z + b.z);
    f->pos[v + 3u] = lnv_vec3(at.x + b.x, at.y + b.y, at.z + b.z);
    f->uv[v] = lnv_vec2(u0, v0 + 0.25f);
    f->uv[v + 1u] = lnv_vec2(u0 + 0.25f, v0 + 0.25f);
    f->uv[v + 2u] = lnv_vec2(u0 + 0.25f, v0);
    f->uv[v + 3u] = lnv_vec2(u0, v0);
    for (k = 0u; k < 4u; ++k) f->nrm[v + k] = n;
    f->idx[i] = (uint16_t)v;
    f->idx[i + 1u] = (uint16_t)(v + 1u);
    f->idx[i + 2u] = (uint16_t)(v + 2u);
    f->idx[i + 3u] = (uint16_t)v;
    f->idx[i + 4u] = (uint16_t)(v + 2u);
    f->idx[i + 5u] = (uint16_t)(v + 3u);
    ++f->quads;
}

/* The faces of one chunk that touch the air. Chunks at the edge of the landscape have no walls there. */
static void b3_chunk(B3 *b, B3Faces *f, int cx, int cz)
{
    LnvR3dMeshDesc d = lnv_r3d_mesh_desc_init();
    int x, z, y, s;
    f->quads = 0u;
    for (z = cz * (int)B3_BLOCKS; z < (cz + 1) * (int)B3_BLOCKS; ++z) {
        for (x = cx * (int)B3_BLOCKS; x < (cx + 1) * (int)B3_BLOCKS; ++x) {
            const int h = b3_height(x, z);
            const float fx = (float)x, fz = (float)z;
            const uint32_t top = h > 72 ? 3u : (h < 44 ? 2u : 0u);   /* snow, sand, grass */
            b3_face(f, lnv_vec3(fx, (float)h, fz + 1.0f), lnv_vec3(1.0f, 0.0f, 0.0f), lnv_vec3(0.0f, 0.0f, -1.0f), lnv_vec3(0.0f, 1.0f, 0.0f), top);
            for (s = 0; s < 4; ++s) {
                static const int step[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
                const int nx = x + step[s][0], nz = z + step[s][1];
                if (nx < 0 || nz < 0 || nx >= (int)B3_SPAN || nz >= (int)B3_SPAN) continue;
                for (y = b3_height(nx, nz); y < h; ++y) {
                    const float fy = (float)y;
                    const uint32_t tile = y + 1 == h ? (top == 0u ? 1u : top) : (y + 4 > h ? 4u : 5u);   /* earth over stone */
                    const LnvVec3 up = lnv_vec3(0.0f, 1.0f, 0.0f), n = lnv_vec3((float)step[s][0], 0.0f, (float)step[s][1]);
                    switch (s) {
                    case 0: b3_face(f, lnv_vec3(fx + 1.0f, fy, fz + 1.0f), lnv_vec3(0.0f, 0.0f, -1.0f), up, n, tile); break;
                    case 1: b3_face(f, lnv_vec3(fx, fy, fz), lnv_vec3(0.0f, 0.0f, 1.0f), up, n, tile); break;
                    case 2: b3_face(f, lnv_vec3(fx, fy, fz + 1.0f), lnv_vec3(1.0f, 0.0f, 0.0f), up, n, tile); break;
                    default: b3_face(f, lnv_vec3(fx + 1.0f, fy, fz), lnv_vec3(-1.0f, 0.0f, 0.0f), up, n, tile); break;
                    }
                }
            }
        }
    }
    d.positions = f->pos;
    d.normals = f->nrm;
    d.uv0 = f->uv;
    d.vertex_count = f->quads * 4u;
    d.index_format = LNV_R3D_INDEX_UINT16;
    d.indices = f->idx;
    d.index_count = f->quads * 6u;
    (void)b3_ok(lnv_r3d_mesh_create(b->r3d, &d, &b->chunk[cz * (int)B3_CHUNKS + cx]), "a chunk");
    b->quads += f->quads;
}

static void b3_voxel_make(B3 *b)
{
    static const uint8_t tile[6][3] = {{92u, 158u, 60u}, {120u, 110u, 62u}, {218u, 204u, 150u}, {240u, 244u, 250u}, {128u, 92u, 62u}, {125u, 125u, 128u}};
    static uint8_t px[64 * 64 * 4];
    LnvGpuTextureDesc td = lnv_gpu_texture_desc_default();
    LnvGpuTextureData data;
    LnvGpuSamplerDesc sd = lnv_gpu_sampler_desc_default();
    LnvR3dMaterialDesc m = lnv_r3d_material_desc_init();
    B3Faces *f = (B3Faces *)malloc(sizeof(B3Faces));
    int x, y;
    if (f == NULL) {
        (void)b3_ok(LNV_ERR_OUT_OF_MEMORY, "memory");
        return;
    }
    for (y = 0; y < 64; ++y) {
        for (x = 0; x < 64; ++x) {
            const int t = (y / 16) * 4 + x / 16, shade = (int)(((uint32_t)(x * 7919 + y * 104729) * 2654435761u) >> 27) - 16;
            int k;
            for (k = 0; k < 3; ++k) {
                const int v = (int)tile[t < 6 ? t : 5][k] + shade;
                px[(y * 64 + x) * 4 + k] = (uint8_t)(v < 0 ? 0 : (v > 255 ? 255 : v));
            }
            px[(y * 64 + x) * 4 + 3] = 255u;
        }
    }
    memset(&data, 0, sizeof(data));
    data.data = px;
    data.row_pitch = 64u * 4u;
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM_SRGB;
    td.width = td.height = 64u;
    td.usage = LNV_GPU_TEXTURE_SAMPLED;
    sd.min_filter = sd.mag_filter = LNV_GPU_FILTER_NEAREST;
    (void)b3_ok(lnv_gpu_texture_create(b->dev, &td, &data, &b->atlas), "the texture");
    (void)b3_ok(lnv_gpu_sampler_create(b->dev, &sd, &b->nearest), "the sampler");
    m.metallic_factor = 0.0f;
    m.roughness_factor = 1.0f;
    m.base_color_tex.texture = b->atlas;
    m.base_color_tex.sampler = b->nearest;
    (void)b3_ok(lnv_r3d_material_create(b->r3d, &m, &b->mat[0]), "the material");
    for (y = 0; y < (int)B3_CHUNKS && b3_result == LNV_OK; ++y) {
        for (x = 0; x < (int)B3_CHUNKS && b3_result == LNV_OK; ++x) b3_chunk(b, f, x, y);
    }
    free(f);
    b3_sky(b, lnv_vec3(-0.5f, -0.72f, -0.48f));
}

static void b3_hud(B3 *b, uint32_t f)
{
    const float w = (float)b->w, h = (float)b->h;
    const LnvPaint glass = lnv_paint_solid(lnv_color8(0u, 0u, 0u, 120u)), white = lnv_paint_solid(lnv_color8(255u, 255u, 255u, 230u)),
                   red = lnv_paint_solid(lnv_color8(220u, 40u, 40u, 255u));
    LnvRender2DTarget t;
    LnvStroke stroke;
    LnvCanvas *c = NULL;
    uint32_t i;
    memset(&t, 0, sizeof(t));
    memset(&stroke, 0, sizeof(stroke));
    stroke.width = 2.0f;
    t.size = (uint32_t)sizeof(t);
    t.texture = b->target;
    t.load = LNV_GPU_LOAD_LOAD;
    t.content_scale = 1.0f;
    t.time_ns = (int64_t)(f + 1u) * 8LL * LNV_NS_PER_MS;
    if (!b3_ok(lnv_render2d_begin(b->r2d, &t, &c), "the HUD")) return;
    for (i = 0u; i < 9u; ++i) {
        const LnvRect slot = lnv_rect(0.5f * w - 9.0f * 28.0f + 56.0f * (float)i, h - 72.0f, 52.0f, 52.0f);
        lnv_canvas_fill_rounded_rect(c, slot, lnv_corner_radii(6.0f), &glass);
        if (i == (f / 60u) % 9u) lnv_canvas_stroke_rounded_rect(c, slot, lnv_corner_radii(6.0f), &stroke, &white);
    }
    for (i = 0u; i < 10u; ++i) {
        lnv_canvas_fill_rounded_rect(c, lnv_rect(0.5f * w - 252.0f + 24.0f * (float)i, h - 100.0f, 20.0f, 20.0f), lnv_corner_radii(10.0f), i < 7u ? &red : &glass);
    }
    lnv_canvas_fill_rect(c, lnv_rect(0.5f * w - 10.0f, 0.5f * h - 1.0f, 20.0f, 2.0f), &white);
    lnv_canvas_fill_rect(c, lnv_rect(0.5f * w - 1.0f, 0.5f * h - 10.0f, 2.0f, 20.0f), &white);
    (void)b3_ok(lnv_render2d_end(b->r2d, c, NULL), "the HUD");
}

static void b3_voxel_frame(B3 *b, uint32_t f)
{
    LnvR3dTarget t = lnv_r3d_target_init();
    LnvR3dCamera cam = lnv_r3d_camera_init();
    LnvR3dLight sun = lnv_r3d_light_init();
    LnvR3dFrame *frame = NULL;
    const LnvMat4 at = lnv_mat4_identity();
    const float way = 0.5f + 0.4f * sinf(0.004f * (float)f), span = (float)B3_SPAN;
    uint32_t i;
    sun.direction = lnv_vec3(-0.5f, -0.72f, -0.48f);
    sun.intensity = 3.0f;
    sun.cast_shadows = true;
    cam.view = lnv_r3d_mat4_look_at(lnv_vec3(way * span, 118.0f, span + 24.0f), lnv_vec3(0.5f * span, 40.0f, 0.4f * span), lnv_vec3(0.0f, 1.0f, 0.0f));
    cam.fov_y_rad = 70.0f * B3_PI / 180.0f;
    cam.z_near = 0.1f;
    cam.z_far = 600.0f;
    t.color_texture = b->target;
    t.env = b->sky;
    t.draw_skybox = true;
    t.shadows.cascade_count = 2u;
    t.shadows.max_distance = 160.0f;
    t.post.anti_alias = LNV_R3D_AA_FXAA;
    t.post.fog_mode = LNV_R3D_FOG_LINEAR;
    t.post.fog_color = lnv_vec3(0.62f, 0.72f, 0.86f);
    t.post.fog_start = 160.0f;
    t.post.fog_end = 420.0f;
    t.time_ns = (int64_t)(f + 1u) * 8LL * LNV_NS_PER_MS;
    if (!b3_ok(lnv_r3d_begin(b->r3d, &t, &cam, &frame), "the 3D frame")) return;
    lnv_r3d_frame_add_light(frame, &sun);
    for (i = 0u; i < (uint32_t)(B3_CHUNKS * B3_CHUNKS); ++i) lnv_r3d_frame_draw_mesh(frame, b->chunk[i], 0u, b->mat[0], &at);
    if (b3_ok(lnv_r3d_end(b->r3d, frame, NULL), "the 3D frame")) b3_hud(b, f);
}

/* ==== Both ================================================================================= */

static int b3_compare(const void *a, const void *b)
{
    const double x = *(const double *)a, y = *(const double *)b;
    return x < y ? -1 : (x > y ? 1 : 0);
}

static double b3_at(const double *sorted, uint32_t n, double p)
{
    return n == 0u ? 0.0 : sorted[(uint32_t)((double)(n - 1u) * p + 0.5)];
}

static void b3_print(const char *name, double *v, uint32_t n)
{
    qsort(v, n, sizeof(double), b3_compare);
    printf("%-9s p50 %8.3f  p95 %8.3f  p99 %8.3f  max %8.3f ms\n", name, b3_at(v, n, 0.5), b3_at(v, n, 0.95), b3_at(v, n, 0.99), b3_at(v, n, 1.0));
}

/* The times of the frames that the GPU has finished. */
static void b3_resolve(LnvGpuDevice *dev, uint32_t count, uint32_t *next)
{
    while (*next < count) {
        LnvGpuFrameTiming ft;
        LnvResult r;
        memset(&ft, 0, sizeof(ft));
        r = lnv_gpu_frame_timing(dev, b3_rows[*next].gpu_frame, &ft, NULL, 0u);
        if (r == LNV_ERR_BUSY) return;
        b3_rows[*next].gpu_ms = r == LNV_OK ? (double)ft.gpu_ns * 1e-6 : -1.0;
        ++*next;
    }
}

/* What the last frame looks like, to see that it is what is meant to be measured. */
static bool b3_picture(const B3 *b, const char *path)
{
    const uint32_t pitch = (b->w * 4u + 255u) & ~255u;
    LnvGpuBufferDesc bd = lnv_gpu_buffer_desc_default();
    LnvGpuTextureRegion all;
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuBuffer rb = {0u};
    uint8_t *px = (uint8_t *)malloc((size_t)pitch * b->h);
    bool ok;
    memset(&all, 0, sizeof(all));
    all.width = b->w;
    all.height = b->h;
    bd.byte_size = (uint64_t)pitch * b->h;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    ok = px != NULL && lnv_gpu_buffer_create(b->dev, &bd, NULL, &rb) == LNV_OK && lnv_gpu_begin_frame(b->dev, NULL) == LNV_OK;
    if (ok && lnv_gpu_acquire_command_buffer(b->dev, &cmd) == LNV_OK) {
        lnv_gpu_cmd_copy_texture_to_buffer(cmd, b->target, &all, rb, 0u, pitch);
        ok = lnv_gpu_submit(b->dev, cmd) == LNV_OK;
    }
    if (ok) {
        ok = lnv_gpu_end_frame(b->dev) == LNV_OK && lnv_gpu_wait_idle(b->dev) == LNV_OK &&
             lnv_gpu_buffer_read(b->dev, rb, 0u, px, (uint64_t)pitch * b->h) == LNV_OK;
    }
    if (ok) ok = bench_picture_write(path, px, pitch, b->w, b->h);
    lnv_gpu_buffer_destroy(b->dev, rb);
    free(px);
    return ok;
}

static int b3_usage(void)
{
    fprintf(stderr, "usage: bench-render3d --scene model|voxel [--width W] [--height H] [--frames N] [--warmup N] [--seconds S]\n"
                    "                      [--backend d3d11|d3d12|vulkan|metal|gles3] [--software] [--csv FILE] [--picture FILE.ppm]\n");
    return 2;
}

int main(int argc, char **argv)
{
    static B3 b;
    static double v[B3_FRAMES];
    LnvTrackingAllocator tracker;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();
    LnvGpuCaps caps = lnv_gpu_caps_init();
    LnvGpuTextureDesc td = lnv_gpu_texture_desc_default();
    LnvR3dDesc rd = lnv_r3d_desc_init();
    LnvContext *ctx = NULL;
    const char *csv = NULL, *picture = NULL, *scene = NULL;
    uint32_t frames = 600u, warmup = 60u, seconds = 8u, f, n = 0u, next = 0u, i;
    int64_t last = 0, t_begin, t_measured = 0;
    bool model;
    b.w = 1920u;
    b.h = 1080u;
    for (i = 1u; i < (uint32_t)argc; ++i) {
        const char *a = argv[i], *arg = i + 1u < (uint32_t)argc ? argv[i + 1u] : NULL;
        if (strcmp(a, "--software") == 0) {
            dd.flags |= LNV_GPU_DEVICE_SOFTWARE;
            continue;
        }
        if (arg == NULL) return b3_usage();
        if (strcmp(a, "--scene") == 0) scene = arg;
        else if (strcmp(a, "--csv") == 0) csv = arg;
        else if (strcmp(a, "--picture") == 0) picture = arg;
        else if (strcmp(a, "--width") == 0) b.w = (uint32_t)strtoul(arg, NULL, 10);
        else if (strcmp(a, "--height") == 0) b.h = (uint32_t)strtoul(arg, NULL, 10);
        else if (strcmp(a, "--frames") == 0) frames = (uint32_t)strtoul(arg, NULL, 10);
        else if (strcmp(a, "--warmup") == 0) warmup = (uint32_t)strtoul(arg, NULL, 10);
        else if (strcmp(a, "--seconds") == 0) seconds = (uint32_t)strtoul(arg, NULL, 10);
        else if (strcmp(a, "--backend") != 0) return b3_usage();
        else if (strcmp(arg, "d3d11") == 0) dd.backend = LNV_GPU_BACKEND_D3D11;
        else if (strcmp(arg, "d3d12") == 0) dd.backend = LNV_GPU_BACKEND_D3D12;
        else if (strcmp(arg, "vulkan") == 0) dd.backend = LNV_GPU_BACKEND_VULKAN;
        else if (strcmp(arg, "metal") == 0) dd.backend = LNV_GPU_BACKEND_METAL;
        else if (strcmp(arg, "gles3") == 0) dd.backend = LNV_GPU_BACKEND_GLES3;
        else return b3_usage();
        ++i;
    }
    if (scene == NULL || (strcmp(scene, "model") != 0 && strcmp(scene, "voxel") != 0) || b.w < 64u || b.h < 64u || b.w > 8192u || b.h > 8192u ||
        frames == 0u || frames > (uint32_t)B3_FRAMES || warmup > 10000u || seconds == 0u || seconds > 60u) {
        return b3_usage();
    }
    model = strcmp(scene, "model") == 0;

    t_begin = lnv_time_now_ns();
    lnv_tracking_allocator_init(&tracker, lnv_default_allocator());
    cd.allocator = &tracker.iface;
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.width = b.w;
    td.height = b.h;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_SAMPLED | LNV_GPU_TEXTURE_COPY_SRC;
    rd.default_msaa_samples = 1u;
    rd.shadow_map_size = 2048u;
    if (lnv_context_create(&cd, &ctx) != LNV_OK) return 1;
    if (lnv_gpu_device_create(ctx, &dd, &b.dev) != LNV_OK || lnv_gpu_device_caps(b.dev, &caps) != LNV_OK ||
        lnv_gpu_texture_create(b.dev, &td, NULL, &b.target) != LNV_OK || lnv_render2d_create(b.dev, NULL, &b.r2d) != LNV_OK ||
        lnv_r3d_create(b.dev, &rd, &b.r3d) != LNV_OK) {
        fprintf(stderr, "bench-render3d: %s\n", lnv_context_last_error(ctx));
        return 1;
    }
    if ((caps.features & LNV_GPU_FEAT_FRAME_TIMING) != 0u) (void)lnv_gpu_set_timing(b.dev, true);
    if (model) b3_model_make(&b, ctx);
    else b3_voxel_make(&b);

    for (f = 0u; f < warmup + frames && b3_result == LNV_OK; ++f) {
        LnvGpuFrameInfo info;
        LnvAllocStats before, after;
        LnvR3dStats st = lnv_r3d_stats_init();
        int64_t t0, t1;
        memset(&info, 0, sizeof(info));
        if (!b3_ok(lnv_gpu_begin_frame(b.dev, &info), "a frame")) break;
        b3_resolve(b.dev, n, &next);
        lnv_tracking_allocator_stats(&tracker, &before);
        t0 = lnv_time_now_ns();
        if (model) b3_model_frame(&b, f);
        else b3_voxel_frame(&b, f);
        (void)b3_ok(lnv_gpu_end_frame(b.dev), "a frame");
        t1 = lnv_time_now_ns();
        lnv_tracking_allocator_stats(&tracker, &after);
        (void)lnv_r3d_stats(b.r3d, &st);
        if (f >= warmup) {
            B3Row *row = &b3_rows[n++];
            row->frame_ms = (double)(t1 - last) * 1e-6;
            row->cpu_ms = (double)(t1 - t0) * 1e-6;
            row->gpu_ms = -1.0;
            row->gpu_frame = info.frame;
            row->allocs = (uint64_t)(after.total_count - before.total_count);
            row->draws = st.draw_calls;
            row->shadow_draws = st.shadow_draw_calls;
            row->triangles = st.triangles;
            t_measured += t1 - last;
            if (t_measured > (int64_t)seconds * LNV_NS_PER_SEC) break;
        }
        last = t1;
    }
    (void)lnv_gpu_wait_idle(b.dev);
    b3_resolve(b.dev, n, &next);
    if (b3_result != LNV_OK) {
        fprintf(stderr, "bench-render3d: %s: %s (%s)\n", b3_where, lnv_result_name(b3_result), lnv_context_last_error(ctx));
        return 1;
    }

    printf("bench-render3d: %s, %s on %s%s, %ux%u, %u frames after %u\n", scene, lnv_gpu_backend_name(caps.backend), caps.device_name,
           caps.software ? " (software)" : "", (unsigned)b.w, (unsigned)b.h, (unsigned)n, (unsigned)warmup);
    if (!model) printf("landscape: %u triangles in %u chunks\n", (unsigned)(b.quads * 2u), (unsigned)(B3_CHUNKS * B3_CHUNKS));
    for (f = 0u; f < n; ++f) v[f] = b3_rows[f].frame_ms;
    b3_print("frame_ms", v, n);
    for (f = 0u; f < n; ++f) v[f] = b3_rows[f].cpu_ms;
    b3_print("cpu_ms", v, n);
    for (f = 0u, i = 0u; f < n; ++f) {
        if (b3_rows[f].gpu_ms >= 0.0) v[i++] = b3_rows[f].gpu_ms;
    }
    if (i > 0u) b3_print("gpu_ms", v, i);
    else printf("gpu_ms    not measured: no timestamp queries\n");
    {
        uint64_t allocs = 0u;
        uint32_t draws = 0u, shadow = 0u, tris = 0u;
        for (f = 0u; f < n; ++f) {
            allocs += b3_rows[f].allocs;
            if (b3_rows[f].draws > draws) draws = b3_rows[f].draws;
            if (b3_rows[f].shadow_draws > shadow) shadow = b3_rows[f].shadow_draws;
            if (b3_rows[f].triangles > tris) tris = b3_rows[f].triangles;
        }
        if (tris == 0u) {
            fprintf(stderr, "bench-render3d: nothing was drawn\n");
            return 1;
        }
        printf("draw calls %u, for shadows %u, triangles %u, allocations %llu, all of it took %.1f s\n", (unsigned)draws, (unsigned)shadow,
               (unsigned)tris, (unsigned long long)allocs, (double)(lnv_time_now_ns() - t_begin) * 1e-9);
    }
#if defined(_WIN32)
    {
        BenchVramInfo vram;
        memset(&vram, 0, sizeof(vram));
        if (bench_vram_query_process(caps.device_name, (dd.flags & LNV_GPU_DEVICE_SOFTWARE) != 0u, &vram)) bench_vram_print(&vram);
    }
#endif
    if (picture != NULL && !b3_picture(&b, picture)) {
        fprintf(stderr, "bench-render3d: cannot write the picture\n");
        return 1;
    }
    if (csv != NULL) {
        LnvStrBuf out;
        LnvResult r;
        lnv_strbuf_init(&out, NULL);
        r = lnv_strbuf_append_cstr(&out, "frame,frame_ms,cpu_ms,gpu_ms,draw_calls,shadow_draw_calls,triangles,alloc_delta\n");
        for (f = 0u; r == LNV_OK && f < n; ++f) {
            const B3Row *row = &b3_rows[f];
            r = lnv_strbuf_appendf(&out, "%u,%.6f,%.6f,%.6f,%u,%u,%u,%llu\n", (unsigned)f, row->frame_ms, row->cpu_ms, row->gpu_ms,
                                   (unsigned)row->draws, (unsigned)row->shadow_draws, (unsigned)row->triangles,
                                   (unsigned long long)row->allocs);
        }
        if (r == LNV_OK) r = lnv_fs_write_all(csv, lnv_strbuf_cstr(&out), out.len, LNV_FS_REPLACE);
        lnv_strbuf_destroy(&out);
        if (r != LNV_OK) {
            fprintf(stderr, "bench-render3d: cannot write the CSV file (%s)\n", lnv_result_name(r));
            return 1;
        }
    }

    lnv_ui_destroy(b.ui);
    lnv_s3d_destroy(b.scene);
    lnv_r3d_destroy(b.r3d);
    lnv_render2d_destroy(b.r2d);
    lnv_gpu_sampler_destroy(b.dev, b.nearest);
    lnv_gpu_texture_destroy(b.dev, b.atlas);
    lnv_gpu_texture_destroy(b.dev, b.target);
    lnv_gpu_device_destroy(b.dev);
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_destroy(&tracker);
    return 0;
}
