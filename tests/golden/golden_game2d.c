/*
 * Lunivect tests - Phase 4 Game2D Golden scene (task T4-G2D-01, RFC-0020).
 * SPDX-License-Identifier: MIT
 *
 * Renders a deterministic 320x200 offscreen Game2D scene combining:
 *   - 2-layer parallax LnvG2dScene + LnvG2dCamera2D (non-zero offset & zoom)
 *   - 2-layer LnvG2dTileMap with H/V tile flips
 *   - LnvG2dDrawSprites (normal, rotated, FLIP_X/FLIP_Y, tinted, depth-sorted, 9-patch)
 *   - Deterministic seeded LnvG2dEmitter SDF particles
 * across D3D11 (WARP), Vulkan (lavapipe), and Metal.
 * References live under tests/golden/ref/<backend>/g2d_scene_100.png.
 */
#include "golden.h"
#include "lnv_test.h"
#include "lunivect/core.h"
#include "lunivect/game2d.h"
#include "lunivect/gpu.h"
#include "lunivect/render2d.h"
#include "golden_wide.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define G2D_G_W 320u
#define G2D_G_H 200u

static bool g2d_g_env_on(const char *name)
{
    const char *v = getenv(name);
    return v != NULL && v[0] != '\0' && strcmp(v, "0") != 0;
}

static uint32_t g2d_g_device_flags(LnvGpuBackend backend)
{
    uint32_t flags = LNV_GPU_DEVICE_DEBUG;
    if (backend == LNV_GPU_BACKEND_D3D11 || backend == LNV_GPU_BACKEND_D3D12) {
        if (!g2d_g_env_on("LNV_GOLDEN_HARDWARE")) flags |= LNV_GPU_DEVICE_SOFTWARE;
    } else if (backend == LNV_GPU_BACKEND_VULKAN) {
        if (!g2d_g_env_on("LNV_GOLDEN_HARDWARE")) flags |= LNV_GPU_DEVICE_SOFTWARE;
        if (!g2d_g_env_on("LNV_TEST_VK_VALIDATION")) flags &= ~LNV_GPU_DEVICE_DEBUG;
    }
    return flags;
}

static const char *g2d_g_backend_name(LnvGpuBackend backend)
{
    switch (backend) {
    case LNV_GPU_BACKEND_D3D11:  return "d3d11";
    case LNV_GPU_BACKEND_D3D12:  return "d3d12";
    case LNV_GPU_BACKEND_VULKAN: return "vulkan";
    case LNV_GPU_BACKEND_METAL:  return "metal";
    default:                     return "unknown";
    }
}

/* Build a crisp 32x32 2x2 tile atlas (4 distinct 16x16 tiles with asymmetric markers). */
static void g2d_g_build_atlas_pixels(uint8_t px[32 * 32 * 4])
{
    uint32_t y, x;
    for (y = 0u; y < 32u; ++y) {
        for (x = 0u; x < 32u; ++x) {
            uint32_t tx = x >> 4;
            uint32_t ty = y >> 4;
            uint32_t lx = x & 15u;
            uint32_t ly = y & 15u;
            uint8_t r = 0u, g = 0u, b = 0u, a = 255u;
            bool border = (lx < 2u || lx >= 14u || ly < 2u || ly >= 14u);
            if (tx == 0u && ty == 0u) {
                /* Tile 1: deep slate floor tile with subtle bevel */
                r = border ? 48u : 30u;
                g = border ? 62u : 40u;
                b = border ? 86u : 58u;
                if (lx >= 3u && lx <= 5u && ly >= 3u && ly <= 5u) { r = 90u; g = 118u; b = 152u; }
            } else if (tx == 1u && ty == 0u) {
                /* Tile 2: emerald accent tile with asymmetric top-left arrow */
                r = border ? 32u : 22u;
                g = border ? 140u : 94u;
                b = border ? 96u : 68u;
                if (lx >= 3u && lx <= 9u && ly >= 3u && ly <= 5u) { r = 180u; g = 245u; b = 200u; }
                if (lx >= 3u && lx <= 5u && ly >= 3u && ly <= 9u) { r = 180u; g = 245u; b = 200u; }
            } else if (tx == 0u && ty == 1u) {
                /* Tile 3: amber character sprite tile with asymmetric visor */
                r = border ? 245u : 220u;
                g = border ? 175u : 132u;
                b = border ? 52u : 36u;
                if (lx >= 8u && lx <= 13u && ly >= 4u && ly <= 7u) { r = 24u; g = 34u; b = 52u; }
                if (lx >= 4u && lx <= 7u && ly >= 10u && ly <= 12u) { r = 255u; g = 235u; b = 180u; }
            } else {
                /* Tile 4: 9-patch crisp violet panel frame */
                bool outer = (lx < 3u || lx >= 13u || ly < 3u || ly >= 13u);
                bool inner = (lx == 3u || lx == 12u || ly == 3u || ly == 12u);
                if (outer) {
                    r = 166u; g = 112u; b = 242u;
                } else if (inner) {
                    r = 235u; g = 210u; b = 255u;
                } else {
                    r = 52u; g = 36u; b = 88u;
                }
            }
            px[(y * 32u + x) * 4u + 0u] = r;
            px[(y * 32u + x) * 4u + 1u] = g;
            px[(y * 32u + x) * 4u + 2u] = b;
            px[(y * 32u + x) * 4u + 3u] = a;
        }
    }
}

static void g2d_g_run_scene(LnvGpuBackend backend)
{
    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    LnvRender2D *r2d = NULL;
    LnvG2dWorld *world = NULL;
    LnvGpuTexture tex = {0u};
    LnvGpuBuffer readback = {0u};
    LnvRender2DImage atlas_img = {0u};
    LnvG2dAtlas atlas = {0u};
    LnvG2dScene scene = {0u};
    LnvG2dTileMap tmap = {0u};
    LnvG2dEmitter emitter = {0u};
    LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
    LnvGpuTextureDesc td;
    LnvGpuBufferDesc bd;
    LnvRender2DImageDesc idesc;
    LnvRender2DTarget rt;
    LnvCanvas *canvas = NULL;
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuTextureRegion reg;
    LnvG2dCamera2D cam;
    LnvG2dSprite sprites[6];
    uint8_t atlas_px[32 * 32 * 4];
    size_t row_bytes, total_bytes;
    unsigned char *rgba = NULL;
    char msg[256];
    uint32_t i;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    gd.backend = backend;
    gd.flags = g2d_g_device_flags(backend);
    LNV_REQUIRE(lnv_gpu_device_create(ctx, &gd, &dev) == LNV_OK);
    LNV_REQUIRE(lnv_render2d_create(dev, NULL, &r2d) == LNV_OK);
    LNV_REQUIRE(lnv_g2d_world_create(ctx, r2d, &world) == LNV_OK);

    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.width = G2D_G_W;
    td.height = G2D_G_H;
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &tex) == LNV_OK);

    row_bytes = ((size_t)G2D_G_W * 4u + 255u) & ~(size_t)255u;
    total_bytes = row_bytes * (size_t)G2D_G_H;
    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = (uint64_t)total_bytes;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, NULL, &readback) == LNV_OK);

    g2d_g_build_atlas_pixels(atlas_px);
    memset(&idesc, 0, sizeof(idesc));
    idesc.size = (uint32_t)sizeof(idesc);
    idesc.width = 32u;
    idesc.height = 32u;
    idesc.format = LNV_RENDER2D_IMAGE_RGBA8;
    idesc.pixels = atlas_px;
    LNV_REQUIRE(lnv_render2d_image_create(r2d, &idesc, &atlas_img) == LNV_OK);
    LNV_REQUIRE(lnv_g2d_atlas_create_grid(world, atlas_img, 16u, 16u, 2u, 2u, &atlas) == LNV_OK);

    /* 2-layer parallax scene */
    {
        LnvG2dSceneLayerDesc ld0 = {0.5f, 0.5f, 1.0f, true};
        LnvG2dSceneLayerDesc ld1 = {1.0f, 1.0f, 1.0f, true};
        uint32_t l0 = 99u, l1 = 99u;
        LNV_REQUIRE(lnv_g2d_scene_create(world, &scene) == LNV_OK);
        LNV_REQUIRE(lnv_g2d_scene_add_layer(world, scene, &ld0, &l0) == LNV_OK);
        LNV_REQUIRE(lnv_g2d_scene_add_layer(world, scene, &ld1, &l1) == LNV_OK);
        LNV_REQUIRE(l0 == 0u && l1 == 1u);
    }

    /* 16x10 TileMap across 2 layers (floor + flipped emerald markers) */
    {
        LnvG2dTileMapDesc tmd;
        uint32_t floor_tiles[16 * 10];
        uint32_t y, x;
        memset(&tmd, 0, sizeof(tmd));
        tmd.size = (uint32_t)sizeof(tmd);
        tmd.tileset = atlas;
        tmd.width = 16u;
        tmd.height = 10u;
        tmd.layer_count = 2u;
        /* Exact 2x integer scale of 16x16 nearest-neighbor tiles (samples land at n +- 0.25 texels,
           avoiding Vulkan subTexelPrecisionBits rounding ambiguity at fractional 3:2 boundaries; KI-186). */
        tmd.tile_width = 32.0f;
        tmd.tile_height = 32.0f;
        tmd.origin = lnv_vec2(-160.0f, -100.0f);
        LNV_REQUIRE(lnv_g2d_tilemap_create(world, &tmd, &tmap) == LNV_OK);
        for (y = 0u; y < 10u; ++y) {
            for (x = 0u; x < 16u; ++x) {
                floor_tiles[y * 16u + x] = ((x + y) & 1u) ? 1u : 0u;
            }
        }
        LNV_REQUIRE(lnv_g2d_tilemap_set_layer_data(world, tmap, 0u, floor_tiles, 160u) == LNV_OK);
        LNV_REQUIRE(lnv_g2d_tilemap_set_tile(world, tmap, 1u, 2u, 1u, 2u) == LNV_OK);
        LNV_REQUIRE(lnv_g2d_tilemap_set_tile(world, tmap, 1u, 4u, 1u, 2u | LNV_G2D_TILE_FLIP_H) == LNV_OK);
        LNV_REQUIRE(lnv_g2d_tilemap_set_tile(world, tmap, 1u, 6u, 1u, 2u | LNV_G2D_TILE_FLIP_V) == LNV_OK);
        LNV_REQUIRE(lnv_g2d_tilemap_set_tile(world, tmap, 1u, 8u, 1u,
                                             2u | LNV_G2D_TILE_FLIP_H | LNV_G2D_TILE_FLIP_V) == LNV_OK);
    }

    /* Deterministic particle burst emitter */
    {
        LnvG2dEmitterDesc ed;
        memset(&ed, 0, sizeof(ed));
        ed.size = (uint32_t)sizeof(ed);
        ed.max_particles = 256u;
        ed.seed = 0x20261210ULL;
        ed.blend = LNV_CANVAS_BLEND_NORMAL;
        ed.world_space = true;
        ed.rate_per_sec = 120.0f;
        ed.life_min_s = 0.6f;
        ed.life_max_s = 1.1f;
        ed.speed_min = 24.0f;
        ed.speed_max = 76.0f;
        ed.angle_rad = -1.55f;
        ed.spread_rad = 1.7f;
        ed.gravity = lnv_vec2(0.0f, 95.0f);
        ed.size_start = 8.0f;
        ed.size_end = 2.0f;
        ed.color_start = lnv_color8(255u, 220u, 90u, 255u);
        ed.color_end = lnv_color8(240u, 64u, 110u, 180u);
        LNV_REQUIRE(lnv_g2d_emitter_create(world, &ed, &emitter) == LNV_OK);
        LNV_REQUIRE(lnv_g2d_emitter_set_position(world, emitter, lnv_vec2(68.0f, 12.0f)) == LNV_OK);
        LNV_REQUIRE(lnv_g2d_emitter_set_emitting(world, emitter, true) == LNV_OK);
        for (i = 0u; i < 30u; ++i) {
            LNV_REQUIRE(lnv_g2d_emitter_step(world, emitter, 16 * LNV_NS_PER_MS) == LNV_OK);
        }
    }

    /* Sprites: normal, flip X, rotated, depth-sorted overlap, tinted, and 9-patch */
    memset(sprites, 0, sizeof(sprites));
    /* [0] 9-patch HUD panel at bottom-left */
    sprites[0].image = atlas_img;
    sprites[0].src_px = lnv_rect(16.0f, 16.0f, 16.0f, 16.0f);
    sprites[0].position = lnv_vec2(-68.0f, 44.0f);
    sprites[0].size = lnv_vec2(124.0f, 52.0f);
    sprites[0].pivot = lnv_vec2(0.5f, 0.5f);
    sprites[0].tint = lnv_color8(255u, 255u, 255u, 255u);
    sprites[0].flags = LNV_G2D_SPRITE_NINE_PATCH;
    sprites[0].layer = 0;
    sprites[0].sort_key = 10u;
    sprites[0].nine_src_px = lnv_insets(4.0f, 4.0f, 4.0f, 4.0f);
    sprites[0].nine_dst = lnv_insets(8.0f, 8.0f, 8.0f, 8.0f);

    /* [1] Normal hero sprite */
    sprites[1].image = atlas_img;
    sprites[1].src_px = lnv_rect(0.0f, 16.0f, 16.0f, 16.0f);
    sprites[1].position = lnv_vec2(-102.0f, -26.0f);
    sprites[1].size = lnv_vec2(36.0f, 36.0f);
    sprites[1].pivot = lnv_vec2(0.5f, 0.5f);
    sprites[1].tint = lnv_color8(255u, 255u, 255u, 255u);
    sprites[1].layer = 1;
    sprites[1].sort_key = 20u;

    /* [2] Horizontally flipped hero sprite */
    sprites[2] = sprites[1];
    sprites[2].position = lnv_vec2(-52.0f, -26.0f);
    sprites[2].flags = LNV_G2D_SPRITE_FLIP_X;
    sprites[2].sort_key = 21u;

    /* [3] Rotated hero sprite */
    sprites[3] = sprites[1];
    sprites[3].position = lnv_vec2(-2.0f, -26.0f);
    sprites[3].rotation_rad = 0.45f;
    sprites[3].sort_key = 22u;

    /* [4] Foreground overlapping card (higher layer -> drawn ON TOP of [5] despite earlier array slot) */
    sprites[4].image = atlas_img;
    sprites[4].src_px = lnv_rect(16.0f, 0.0f, 16.0f, 16.0f);
    sprites[4].position = lnv_vec2(68.0f, 44.0f);
    sprites[4].size = lnv_vec2(44.0f, 44.0f);
    sprites[4].pivot = lnv_vec2(0.5f, 0.5f);
    sprites[4].tint = lnv_color8(255u, 255u, 255u, 255u);
    sprites[4].layer = 2;
    sprites[4].sort_key = 5u;

    /* [5] Background overlapping tinted card (lower layer -> drawn BEHIND [4]) */
    sprites[5].image = atlas_img;
    sprites[5].src_px = lnv_rect(0.0f, 16.0f, 16.0f, 16.0f);
    sprites[5].position = lnv_vec2(52.0f, 34.0f);
    sprites[5].size = lnv_vec2(44.0f, 44.0f);
    sprites[5].pivot = lnv_vec2(0.5f, 0.5f);
    sprites[5].tint = lnv_color8(120u, 200u, 255u, 255u);
    sprites[5].layer = 1;
    sprites[5].sort_key = 99u;

    cam = lnv_g2d_camera_default(lnv_rect(0.0f, 0.0f, (float)G2D_G_W, (float)G2D_G_H));
    cam.position = lnv_vec2(8.0f, 4.0f);
    cam.zoom = 1.0f;

    memset(&rt, 0, sizeof(rt));
    rt.size = (uint32_t)sizeof(rt);
    rt.texture = tex;
    rt.load = LNV_GPU_LOAD_CLEAR;
    rt.clear_color = lnv_color8(16u, 20u, 32u, 255u);
    rt.content_scale = 1.0f;

    LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_render2d_begin(r2d, &rt, &canvas) == LNV_OK);

    LNV_REQUIRE(lnv_g2d_scene_layer_push(world, scene, 0u, canvas, &cam) == LNV_OK);
    LNV_REQUIRE(lnv_g2d_tilemap_draw(world, canvas, &cam, tmap, 1u << 0) == LNV_OK);
    LNV_REQUIRE(lnv_g2d_tilemap_draw(world, canvas, &cam, tmap, 1u << 1) == LNV_OK);
    lnv_g2d_scene_layer_pop(canvas);

    LNV_REQUIRE(lnv_g2d_scene_layer_push(world, scene, 1u, canvas, &cam) == LNV_OK);
    LNV_REQUIRE(lnv_g2d_draw_sprites(world, canvas, &cam, sprites, 6u) == LNV_OK);
    LNV_REQUIRE(lnv_g2d_emitter_draw(world, canvas, &cam, emitter) == LNV_OK);
    lnv_g2d_scene_layer_pop(canvas);

    LNV_REQUIRE(lnv_render2d_end(r2d, canvas, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);

    LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
    memset(&reg, 0, sizeof(reg));
    reg.width = G2D_G_W;
    reg.height = G2D_G_H;
    lnv_gpu_cmd_copy_texture_to_buffer(cmd, tex, &reg, readback, 0u, (uint32_t)row_bytes);
    LNV_REQUIRE(lnv_gpu_submit(dev, cmd) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_wait_idle(dev) == LNV_OK);

    rgba = (unsigned char *)malloc((size_t)G2D_G_W * (size_t)G2D_G_H * 4u);
    LNV_REQUIRE(rgba != NULL);
    {
        unsigned char *raw = (unsigned char *)malloc(total_bytes);
        uint32_t y;
        LNV_REQUIRE(raw != NULL);
        LNV_REQUIRE(lnv_gpu_buffer_read(dev, readback, 0u, raw, (uint64_t)total_bytes) == LNV_OK);
        for (y = 0u; y < G2D_G_H; ++y) {
            memcpy(rgba + (size_t)y * (size_t)G2D_G_W * 4u, raw + (size_t)y * row_bytes, (size_t)G2D_G_W * 4u);
        }
        free(raw);
    }

    if (!golden_check(g2d_g_backend_name(backend), "g2d_scene_100", rgba, G2D_G_W, G2D_G_H, msg, sizeof(msg))) {
        lnv_test_failf(__FILE__, __LINE__, "%s", msg);
    }
    free(rgba);

    lnv_g2d_emitter_destroy(world, emitter);
    lnv_g2d_tilemap_destroy(world, tmap);
    lnv_g2d_scene_destroy(world, scene);
    lnv_g2d_atlas_destroy(world, atlas);
    lnv_g2d_world_destroy(world);
    lnv_render2d_image_destroy(r2d, atlas_img);
    lnv_gpu_buffer_destroy(dev, readback);
    lnv_gpu_texture_destroy(dev, tex);
    lnv_render2d_destroy(r2d);
    lnv_gpu_device_destroy(dev);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

#if defined(LNV_GOLDEN_D3D11)
static void test_golden_g2d_d3d11(void) { g2d_g_run_scene(LNV_GPU_BACKEND_D3D11); }
LNV_TEST_SUITE(golden_game2d_d3d11) = {
    {"golden.d3d11.g2d_scene_100", test_golden_g2d_d3d11},
};
LNV_TEST_SUITE_COUNT(golden_game2d_d3d11);
#endif

#if defined(LNV_GOLDEN_D3D12)
static void test_golden_g2d_d3d12(void) { g2d_g_run_scene(LNV_GPU_BACKEND_D3D12); }
LNV_TEST_SUITE(golden_game2d_d3d12) = {
    {"golden.d3d12.g2d_scene_100", test_golden_g2d_d3d12},
};
LNV_TEST_SUITE_COUNT(golden_game2d_d3d12);
#endif

#if defined(LNV_GOLDEN_VULKAN)
static void test_golden_g2d_vulkan(void) { g2d_g_run_scene(LNV_GPU_BACKEND_VULKAN); }
LNV_TEST_SUITE(golden_game2d_vulkan) = {
    {"golden.vulkan.g2d_scene_100", test_golden_g2d_vulkan},
};
LNV_TEST_SUITE_COUNT(golden_game2d_vulkan);
#endif

#if defined(LNV_GOLDEN_METAL)
static void test_golden_g2d_metal(void) { g2d_g_run_scene(LNV_GPU_BACKEND_METAL); }
LNV_TEST_SUITE(golden_game2d_metal) = {
    {"golden.metal.g2d_scene_100", test_golden_g2d_metal},
};
LNV_TEST_SUITE_COUNT(golden_game2d_metal);
#endif
