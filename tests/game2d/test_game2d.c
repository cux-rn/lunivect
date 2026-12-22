/*
 * Lunivect Game2D - comprehensive tests for fixed-step loop, timestamp-preserving input,
 * Camera2D, SAT collision & spatial grid, Sprite/Atlas/Nine-Patch/Anim/TileMap/Particles
 * headless rendering & steady-state zero allocation, async scene-scoped assets, and SFX pool
 * (T4-G2D-01, RFC-0020 §8).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lunivect/core/atomic.h"
#include "lunivect/core/pak.h"
#include "lunivect/game2d.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static LnvContext *g2d_make_ctx_(LnvTrackingAllocator *tr)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    if (lnv_tracking_allocator_init(tr, lnv_default_allocator()) != LNV_OK) return NULL;
    cd.allocator = &tr->iface;
    if (lnv_context_create(&cd, &ctx) != LNV_OK) {
        lnv_tracking_allocator_destroy(tr);
        return NULL;
    }
    return ctx;
}

static void g2d_destroy_ctx_(LnvContext *ctx, LnvTrackingAllocator *tr)
{
    LnvAllocStats st;
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_stats(tr, &st);
    LNV_CHECK_EQ_U64(st.live_bytes, 0u);
    LNV_CHECK_EQ_U64(st.live_count, 0u);
    lnv_tracking_allocator_destroy(tr);
}

static bool g2d_env_truthy_(const char *name)
{
    const char *v = getenv(name);
    return v != NULL && v[0] != '\0' && strcmp(v, "0") != 0;
}

static uint32_t g2d_collect_backends_(LnvGpuBackend out[5])
{
    uint32_t n = 0u;
#if defined(LNV_TEST_G2D_D3D11)
    out[n++] = LNV_GPU_BACKEND_D3D11;
#endif
#if defined(LNV_TEST_G2D_D3D12)
    out[n++] = LNV_GPU_BACKEND_D3D12;
#endif
#if defined(LNV_TEST_G2D_VULKAN)
    out[n++] = LNV_GPU_BACKEND_VULKAN;
#endif
#if defined(LNV_TEST_G2D_METAL)
    out[n++] = LNV_GPU_BACKEND_METAL;
#endif
#if defined(LNV_TEST_G2D_GLES3)
    out[n++] = LNV_GPU_BACKEND_GLES3;
#endif
    return n;
}

static bool g2d_try_open_backend_(LnvGpuBackend backend, const char *test_name,
                                  LnvContext **out_ctx, LnvGpuDevice **out_dev, LnvRender2D **out_r2d)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();
    LnvResult r;
    *out_ctx = NULL;
    *out_dev = NULL;
    *out_r2d = NULL;
    if (lnv_context_create(&cd, out_ctx) != LNV_OK) {
        lnv_test_failf(__FILE__, __LINE__, "%s: lnv_context_create failed", test_name);
        return false;
    }
    dd.backend = backend;
#if !defined(__APPLE__) && !defined(__ANDROID__)
    dd.flags = LNV_GPU_DEVICE_SOFTWARE;
#endif
    r = lnv_gpu_device_create(*out_ctx, &dd, out_dev);
    if (r != LNV_OK) {
        bool gles3_req = g2d_env_truthy_("LNV_TEST_GLES3_REQUIRED");
        if (backend == LNV_GPU_BACKEND_VULKAN && r == LNV_ERR_UNSUPPORTED) {
            printf("  SKIP %s: Vulkan unavailable (%s)\n", test_name, lnv_result_name(r));
        } else if (backend == LNV_GPU_BACKEND_GLES3 && r == LNV_ERR_UNSUPPORTED && !gles3_req) {
            printf("  SKIP %s: GLES3 unavailable (%s)\n", test_name, lnv_result_name(r));
        } else {
            lnv_test_failf(__FILE__, __LINE__, "%s: GPU device create failed on %s (%s): %s",
                           test_name, lnv_gpu_backend_name(backend), lnv_result_name(r),
                           lnv_context_last_error(*out_ctx));
        }
        lnv_context_destroy(*out_ctx);
        *out_ctx = NULL;
        return false;
    }
    r = lnv_render2d_create(*out_dev, NULL, out_r2d);
    if (r != LNV_OK) {
        lnv_test_failf(__FILE__, __LINE__, "%s: lnv_render2d_create failed on %s (%s): %s",
                       test_name, lnv_gpu_backend_name(backend), lnv_result_name(r),
                       lnv_context_last_error(*out_ctx));
        lnv_gpu_device_destroy(*out_dev);
        lnv_context_destroy(*out_ctx);
        *out_dev = NULL;
        *out_ctx = NULL;
        return false;
    }
    return true;
}

/* ==== 1. Fixed-Step Loop Determinism (60 / 144 / 240 Hz) & Spiral-of-Death Clamp ========= */

typedef struct SimState_ {
    double pos;
    double vel;
    uint64_t ticks;
} SimState_;

static void step_sim_(int64_t fixed_dt_ns, uint64_t tick_index, void *user)
{
    SimState_ *s = (SimState_ *)user;
    double dt = (double)fixed_dt_ns * 1e-9;
    s->vel += 9.81 * dt;
    s->pos += s->vel * dt;
    s->ticks = tick_index;
}

static void test_g2d_loop(void)
{
    const int rates[3] = {60, 144, 240};
    SimState_ results[3];
    int r;

    for (r = 0; r < 3; ++r) {
        LnvG2dLoopDesc ld;
        LnvG2dLoop loop;
        LnvG2dLoopResult lr;
        int64_t total_ns = LNV_NS_PER_SEC; /* exact 1.0 s */
        int frames = rates[r];
        int f;

        memset(&ld, 0, sizeof(ld));
        ld.size = sizeof(ld);
        ld.fixed_dt_ns = LNV_NS_PER_SEC / 240; /* 240 Hz fixed simulation step */
        ld.max_frame_dt_ns = 100 * LNV_NS_PER_MS;
        ld.max_steps_per_frame = 16u;

        LNV_CHECK_OK(lnv_g2d_loop_init(&loop, &ld));
        memset(&results[r], 0, sizeof(results[r]));

        /* Anchor at t = 0 */
        LNV_CHECK_OK(lnv_g2d_loop_advance(&loop, 0, step_sim_, &results[r], &lr));
        LNV_CHECK_EQ_U64(lr.steps_executed, 0u);
        LNV_CHECK(!lr.clamped);

        for (f = 1; f <= frames; ++f) {
            int64_t t = (total_ns * f) / frames;
            LNV_CHECK_OK(lnv_g2d_loop_advance(&loop, t, step_sim_, &results[r], &lr));
            LNV_CHECK(lr.alpha >= 0.0f && lr.alpha < 1.0f);
            LNV_CHECK(!lr.clamped);
        }
    }

    /* All three display refresh rates execute the exact same ticks and reach identical physics state. */
    LNV_CHECK_EQ_U64(results[0].ticks, results[1].ticks);
    LNV_CHECK_EQ_U64(results[1].ticks, results[2].ticks);
    LNV_CHECK(fabs(results[0].pos - results[1].pos) < 1e-12);
    LNV_CHECK(fabs(results[1].pos - results[2].pos) < 1e-12);

    /* Spiral-of-death clamp test */
    {
        LnvG2dLoopDesc ld;
        LnvG2dLoop loop;
        LnvG2dLoopResult lr;
        SimState_ st;
        memset(&ld, 0, sizeof(ld));
        memset(&st, 0, sizeof(st));
        ld.size = sizeof(ld);
        ld.fixed_dt_ns = 10 * LNV_NS_PER_MS;
        ld.max_frame_dt_ns = 50 * LNV_NS_PER_MS;
        ld.max_steps_per_frame = 3u;
        LNV_CHECK_OK(lnv_g2d_loop_init(&loop, &ld));
        lnv_g2d_loop_reset(&loop, 0);
        LNV_CHECK_OK(lnv_g2d_loop_advance(&loop, 2 * LNV_NS_PER_SEC, step_sim_, &st, &lr));
        LNV_CHECK(lr.clamped);
        LNV_CHECK_EQ_U64(lr.steps_executed, 3u);
        LNV_CHECK(loop.accumulator_ns < loop.fixed_dt_ns);
    }
}

/* ==== 2. Timestamp-Preserving Input, Raw Dedup & Focus-Lost Release ====================== */

static void test_g2d_input(void)
{
    LnvTrackingAllocator tr;
    LnvContext *ctx = g2d_make_ctx_(&tr);
    LnvG2dInput *in = NULL;
    LnvG2dBinding b_key = {LNV_G2D_BIND_SCANCODE, LNV_SCANCODE_A};
    LnvG2dBinding b_btn = {LNV_G2D_BIND_MOUSE_BUTTON, LNV_BUTTON_LEFT};
    LnvG2dInputEdge edges[8];
    int64_t ts = 0;
    LnvEvent ev;
    LnvAllocStats before, after;

    LNV_REQUIRE(ctx != NULL);
    LNV_CHECK_OK(lnv_g2d_input_create(ctx, &in));
    LNV_CHECK_OK(lnv_g2d_input_bind(in, 0u, b_key));
    LNV_CHECK_OK(lnv_g2d_input_bind(in, 0u, b_btn));

    lnv_tracking_allocator_stats(&tr, &before);

    /* Multiple press/release edges in the SAME frame preserve exact OS timestamps */
    lnv_g2d_input_begin_frame(in);
    lnv_g2d_input_push_key_edge(in, LNV_SCANCODE_A, true, false, 1001000);
    lnv_g2d_input_push_key_edge(in, LNV_SCANCODE_A, false, false, 1002500);
    lnv_g2d_input_push_key_edge(in, LNV_SCANCODE_A, true, false, 1004250);

    LNV_CHECK(lnv_g2d_input_action_down(in, 0u));
    LNV_CHECK(lnv_g2d_input_action_pressed(in, 0u, &ts));
    LNV_CHECK_EQ_U64((uint64_t)ts, 1001000u);
    LNV_CHECK(lnv_g2d_input_action_released(in, 0u, &ts));
    LNV_CHECK_EQ_U64((uint64_t)ts, 1002500u);
    LNV_CHECK_EQ_U64(lnv_g2d_input_action_edges(in, 0u, edges, 8u), 3u);
    LNV_CHECK(edges[0].pressed && !edges[0].synthetic && edges[0].timestamp_ns == 1001000);
    LNV_CHECK(!edges[1].pressed && !edges[1].synthetic && edges[1].timestamp_ns == 1002500);
    LNV_CHECK(edges[2].pressed && !edges[2].synthetic && edges[2].timestamp_ns == 1004250);

    /* Raw keyboard dedup ignores LNV_EVENT_KEY_DOWN/UP while still handling mouse & focus */
    lnv_g2d_input_begin_frame(in);
    lnv_g2d_input_set_raw_keyboard_active(in, true);
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_KEY_UP;
    ev.timestamp_ns = 2000000;
    ev.u.key.scancode = LNV_SCANCODE_A;
    lnv_g2d_input_push_event(in, &ev);
    LNV_CHECK(lnv_g2d_input_action_down(in, 0u)); /* ignored because raw_keyboard_active == true */
    LNV_CHECK_EQ_U64(lnv_g2d_input_action_edges(in, 0u, edges, 8u), 0u);

    /* Pointer move & FOCUS_LOST synthetic release */
    ev.type = LNV_EVENT_POINTER_MOVE;
    ev.u.pointer.x = 321.5f;
    ev.u.pointer.y = 123.25f;
    lnv_g2d_input_push_event(in, &ev);
    LNV_CHECK(fabsf(lnv_g2d_input_pointer_pos(in).x - 321.5f) < 1e-4f);
    LNV_CHECK(fabsf(lnv_g2d_input_pointer_pos(in).y - 123.25f) < 1e-4f);

    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_WINDOW_FOCUS_LOST;
    ev.timestamp_ns = 3000500;
    lnv_g2d_input_push_event(in, &ev);
    LNV_CHECK(!lnv_g2d_input_action_down(in, 0u));
    LNV_CHECK_EQ_U64(lnv_g2d_input_action_edges(in, 0u, edges, 8u), 1u);
    LNV_CHECK(!edges[0].pressed && edges[0].synthetic && edges[0].timestamp_ns == 3000500);

    /* Zero heap allocation during entire input processing */
    lnv_tracking_allocator_stats(&tr, &after);
    LNV_CHECK_EQ_U64(after.total_count, before.total_count);

    lnv_g2d_input_destroy(in);
    g2d_destroy_ctx_(ctx, &tr);
}

/* ==== 3. Camera2D Round-Trip, Visible Bounds & Deterministic Shake ======================= */

static void test_g2d_camera(void)
{
    LnvG2dCamera2D cam = lnv_g2d_camera_default(lnv_rect(40.0f, 20.0f, 800.0f, 600.0f));
    LnvG2dCamera2D cam2;
    LnvVec2 pts[4] = {{0.0f, 0.0f}, {125.5f, -88.25f}, {-412.0f, 300.0f}, {50.0f, 50.0f}};
    LnvRect vis;
    int i;

    cam.position = lnv_vec2(120.0f, -64.0f);
    cam.zoom = 1.75f;
    cam.rotation_rad = 0.63f;
    lnv_g2d_camera_add_trauma(&cam, 0.8f);
    cam2 = cam;
    lnv_g2d_camera_step_shake(&cam, 0.016f);
    lnv_g2d_camera_step_shake(&cam2, 0.016f);
    LNV_CHECK(cam.shake_offset_.x == cam2.shake_offset_.x && cam.shake_offset_.y == cam2.shake_offset_.y &&
              cam.shake_angle_ == cam2.shake_angle_);

    for (i = 0; i < 4; ++i) {
        LnvVec2 s = lnv_g2d_camera_world_to_screen(&cam, pts[i]);
        LnvVec2 w = lnv_g2d_camera_screen_to_world(&cam, s);
        LNV_CHECK(fabsf(w.x - pts[i].x) < 1e-4f && fabsf(w.y - pts[i].y) < 1e-4f);
    }

    vis = lnv_g2d_camera_visible_bounds(&cam, 1.0f, 1.0f);
    LNV_CHECK(vis.w > 0.0f && vis.h > 0.0f);
    /* Viewport center maps to world cam.position (modulo shake), well inside visible bounds */
    {
        LnvVec2 center_w = lnv_g2d_camera_screen_to_world(&cam, lnv_vec2(440.0f, 320.0f));
        LNV_CHECK(center_w.x >= vis.x && center_w.x <= vis.x + vis.w);
        LNV_CHECK(center_w.y >= vis.y && center_w.y <= vis.y + vis.h);
    }

    lnv_g2d_camera_follow(&cam, lnv_vec2(220.0f, -64.0f), 10.0f, 0.1f);
    LNV_CHECK(cam.position.x > 120.0f && cam.position.x < 220.0f);
}

/* ==== 4. Narrow-Phase SAT Collision & Uniform Spatial Hash Grid ========================== */

static void test_g2d_collision_and_grid(void)
{
    LnvG2dShape box, circ, tri, bad;
    LnvG2dManifold mf;
    LnvG2dRayHit rh;
    LnvVec2 tri_v[3] = {{0.0f, 0.0f}, {20.0f, 0.0f}, {10.0f, 20.0f}};
    LnvVec2 cw_v[3] = {{0.0f, 0.0f}, {10.0f, 20.0f}, {20.0f, 0.0f}};
    LnvVec2 concave_v[4] = {{0.0f, 0.0f}, {20.0f, 0.0f}, {10.0f, 5.0f}, {10.0f, 20.0f}};
    LnvVec2 collinear_v[3] = {{0.0f, 0.0f}, {10.0f, 0.0f}, {20.0f, 0.0f}};

    /* Convex polygon validation */
    LNV_CHECK_OK(lnv_g2d_shape_convex_poly(tri_v, 3u, &tri));
    LNV_CHECK_EQ_INT(lnv_g2d_shape_convex_poly(cw_v, 3u, &bad), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_g2d_shape_convex_poly(concave_v, 4u, &bad), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_g2d_shape_convex_poly(collinear_v, 3u, &bad), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_g2d_shape_convex_poly(tri_v, 2u, &bad), LNV_ERR_INVALID_ARGUMENT);

    memset(&box, 0, sizeof(box));
    box.kind = LNV_G2D_SHAPE_AABB;
    box.u.aabb.half_extents = lnv_vec2(10.0f, 10.0f);

    memset(&circ, 0, sizeof(circ));
    circ.kind = LNV_G2D_SHAPE_CIRCLE;
    circ.u.circle.radius = 10.0f;

    /* Exact tangent touch -> hit == true, depth == 0 */
    {
        LnvG2dTransform2D t0 = {{0.0f, 0.0f}, 0.0f};
        LnvG2dTransform2D t1 = {{20.0f, 0.0f}, 0.0f};
        LNV_CHECK(lnv_g2d_collide(&circ, t0, &circ, t1, &mf));
        LNV_CHECK(mf.hit && fabsf(mf.depth) < 1e-5f && fabsf(mf.normal.x - 1.0f) < 1e-5f);

        LNV_CHECK(lnv_g2d_collide(&box, t0, &box, t1, &mf));
        LNV_CHECK(mf.hit && fabsf(mf.depth) < 1e-5f);
    }

    /* Overlap & MTV separation for Poly vs Circle and Poly vs AABB */
    {
        LnvG2dTransform2D t_tri = {{0.0f, 0.0f}, 0.25f};
        LnvG2dTransform2D t_cir = {{12.0f, 8.0f}, 0.0f};
        LnvG2dTransform2D t_box = {{14.0f, 10.0f}, 0.0f};
        LNV_CHECK(lnv_g2d_collide(&tri, t_tri, &circ, t_cir, &mf));
        LNV_CHECK(mf.hit && mf.depth > 0.0f);
        /* Moving A by -normal*(depth + eps) separates A and B */
        t_tri.position.x -= mf.normal.x * (mf.depth + 0.01f);
        t_tri.position.y -= mf.normal.y * (mf.depth + 0.01f);
        LNV_CHECK(!lnv_g2d_collide(&tri, t_tri, &circ, t_cir, NULL));

        t_tri.position = lnv_vec2(0.0f, 0.0f);
        LNV_CHECK(lnv_g2d_collide(&tri, t_tri, &box, t_box, &mf));
        LNV_CHECK(mf.hit && mf.depth > 0.0f);
        t_tri.position.x -= mf.normal.x * (mf.depth + 0.01f);
        t_tri.position.y -= mf.normal.y * (mf.depth + 0.01f);
        LNV_CHECK(!lnv_g2d_collide(&tri, t_tri, &box, t_box, NULL));
    }

    /* Point-in-shape & Raycast */
    {
        LnvG2dTransform2D t0 = {{10.0f, 0.0f}, 0.0f};
        LNV_CHECK(lnv_g2d_point_in_shape(&circ, t0, lnv_vec2(15.0f, 0.0f)));
        LNV_CHECK(!lnv_g2d_point_in_shape(&circ, t0, lnv_vec2(25.0f, 0.0f)));
        LNV_CHECK(lnv_g2d_raycast_shape(&circ, t0, lnv_vec2(-20.0f, 0.0f), lnv_vec2(1.0f, 0.0f), 100.0f, &rh));
        LNV_CHECK(rh.hit && fabsf(rh.t - 20.0f) < 1e-4f && fabsf(rh.normal.x + 1.0f) < 1e-4f);
        LNV_CHECK(!lnv_g2d_raycast_shape(&circ, t0, lnv_vec2(-20.0f, 0.0f), lnv_vec2(1.0f, 0.0f), 15.0f, &rh));
        LNV_CHECK(lnv_g2d_raycast_shape(&tri, (LnvG2dTransform2D){{0.0f, 0.0f}, 0.0f},
                                        lnv_vec2(10.0f, -10.0f), lnv_vec2(0.0f, 1.0f), 50.0f, &rh));
        LNV_CHECK(rh.hit && fabsf(rh.t - 10.0f) < 1e-4f);
    }

    /* Uniform Spatial Hash Grid vs Brute-Force 100% Parity + Steady-State Zero Alloc */
    {
        LnvTrackingAllocator tr;
        LnvContext *ctx = g2d_make_ctx_(&tr);
        LnvG2dSpatialGrid *grid = NULL;
        LnvG2dGridDesc gd;
        LnvRect bodies[200];
        uint32_t layers[200];
        uint64_t rng = UINT64_C(0x123456789ABCDEF0);
        uint32_t i, q;
        LnvAllocStats s0, s1;

        LNV_REQUIRE(ctx != NULL);
        memset(&gd, 0, sizeof(gd));
        gd.size = sizeof(gd);
        gd.cell_size = 32.0f;
        gd.initial_bodies = 256u;
        gd.bucket_count = 1024u;
        LNV_CHECK_OK(lnv_g2d_grid_create(ctx, &gd, &grid));

        for (i = 0u; i < 200u; ++i) {
            rng = lnv_hash_u64(rng + 1u);
            float x = (float)((int)(rng & 511u) - 256);
            rng = lnv_hash_u64(rng + 1u);
            float y = (float)((int)(rng & 511u) - 256);
            float w = 8.0f + (float)((rng >> 10) & 31u);
            float h = 8.0f + (float)((rng >> 16) & 31u);
            bodies[i] = lnv_rect(x, y, w, h);
            layers[i] = 1u << (i & 3u);
            LNV_CHECK_OK(lnv_g2d_grid_upsert(grid, (uint64_t)(i + 1u), bodies[i], layers[i]));
        }

        /* Warm-up clear + re-insert then assert 0 heap allocs on steady-state rebuild + queries */
        lnv_g2d_grid_clear(grid);
        lnv_tracking_allocator_stats(&tr, &s0);
        for (i = 0u; i < 200u; ++i) {
            LNV_CHECK_OK(lnv_g2d_grid_upsert(grid, (uint64_t)(i + 1u), bodies[i], layers[i]));
        }

        for (q = 0u; q < 20u; ++q) {
            LnvRect qr = lnv_rect(-120.0f + (float)q * 11.0f, -100.0f + (float)q * 9.0f, 85.0f, 70.0f);
            uint32_t lmask = (q & 1u) ? 0x5u : 0u;
            uint64_t ids[256];
            uint32_t gn = lnv_g2d_grid_query_aabb(grid, qr, lmask, ids, 256u);
            uint32_t bn = 0u;
            for (i = 0u; i < 200u; ++i) {
                bool ov = !(bodies[i].x + bodies[i].w < qr.x || qr.x + qr.w < bodies[i].x ||
                            bodies[i].y + bodies[i].h < qr.y || qr.y + qr.h < bodies[i].y);
                if (ov && (lmask == 0u || (layers[i] & lmask) != 0u)) ++bn;
            }
            LNV_CHECK_EQ_U64(gn, bn);

            /* Point query parity */
            {
                LnvVec2 pt = lnv_vec2(qr.x + 20.0f, qr.y + 15.0f);
                uint32_t pgn = lnv_g2d_grid_query_point(grid, pt, lmask, ids, 256u);
                uint32_t pbn = 0u;
                for (i = 0u; i < 200u; ++i) {
                    bool hit = pt.x >= bodies[i].x && pt.x <= bodies[i].x + bodies[i].w &&
                               pt.y >= bodies[i].y && pt.y <= bodies[i].y + bodies[i].h;
                    if (hit && (lmask == 0u || (layers[i] & lmask) != 0u)) ++pbn;
                }
                LNV_CHECK_EQ_U64(pgn, pbn);
            }

            /* DDA ray query parity */
            {
                LnvVec2 orig = lnv_vec2(-260.0f, -180.0f + (float)q * 18.0f);
                LnvVec2 dir = lnv_vec2(1.0f, 0.35f);
                uint32_t rgn = lnv_g2d_grid_query_ray(grid, orig, dir, 600.0f, lmask, ids, 256u);
                uint32_t rbn = 0u;
                for (i = 0u; i < 200u; ++i) {
                    LnvG2dShape ab;
                    LnvG2dTransform2D at;
                    if (lmask != 0u && (layers[i] & lmask) == 0u) continue;
                    ab.kind = LNV_G2D_SHAPE_AABB;
                    ab.u.aabb.half_extents = lnv_vec2(bodies[i].w * 0.5f, bodies[i].h * 0.5f);
                    at.position = lnv_vec2(bodies[i].x + bodies[i].w * 0.5f, bodies[i].y + bodies[i].h * 0.5f);
                    at.rotation_rad = 0.0f;
                    if (lnv_g2d_raycast_shape(&ab, at, orig, dir, 600.0f, NULL)) ++rbn;
                }
                LNV_CHECK_EQ_U64(rgn, rbn);
            }
        }

        lnv_tracking_allocator_stats(&tr, &s1);
        LNV_CHECK_EQ_U64(s1.total_count, s0.total_count);

        lnv_g2d_grid_destroy(grid);
        g2d_destroy_ctx_(ctx, &tr);
    }
}

/* ==== 5. Headless GPU Rendering & Steady-State Zero Allocation (1k Sprites + TileMap + 2k Particles) */

/* Parent allocator that refuses any single request above 64 MiB, so tests can ask for absurd
 * sizes without the sanitizer runtime trying to satisfy them. */
static void *g2d_small_alloc_(void *user, size_t size, size_t align)
{
    (void)user;
    if (size > ((size_t)64u << 20)) return NULL;
    return lnv_default_allocator()->alloc(lnv_default_allocator()->user, size, align);
}
static void *g2d_small_realloc_(void *user, void *ptr, size_t old_size, size_t new_size, size_t align)
{
    (void)user;
    if (new_size > ((size_t)64u << 20)) return NULL;
    return lnv_default_allocator()->realloc(lnv_default_allocator()->user, ptr, old_size, new_size, align);
}
static void g2d_small_free_(void *user, void *ptr, size_t size, size_t align)
{
    (void)user;
    lnv_default_allocator()->free(lnv_default_allocator()->user, ptr, size, align);
}
static const LnvAllocator g2d_small_allocator_ = {
    (uint32_t)sizeof(LnvAllocator), g2d_small_alloc_, g2d_small_realloc_, g2d_small_free_, NULL
};

/* T5-QA-01 (Gemini [14] g2d_collision.c lnv_g2d_grid_create): initial_bodies * 4 wrapped in 32 bits,
 * the map size was truncated to 32 bits, and the out-of-memory path freed `bodies` with size 0. */
static void test_g2d_grid_create_limits(void)
{
    LnvTrackingAllocator tr;
    LnvContext *ctx;
    LnvG2dSpatialGrid *grid = NULL;
    LnvG2dGridDesc gd;
    int64_t n;
    LnvResult r;

    LNV_REQUIRE(lnv_tracking_allocator_init(&tr, &g2d_small_allocator_) == LNV_OK);
    {
        LnvContextDesc cd = lnv_context_desc_default();
        cd.allocator = &tr.iface;
        ctx = NULL;
        LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    }
    memset(&gd, 0, sizeof(gd));
    gd.size = (uint32_t)sizeof(gd);
    gd.cell_size = 32.0f;

    /* Every allocation failure point: an error, no leak, no mismatched free. */
    gd.initial_bodies = 8u;
    for (n = 0; n < 16; ++n) {
        lnv_tracking_allocator_fail_after(&tr, n);
        r = lnv_g2d_grid_create(ctx, &gd, &grid);
        lnv_tracking_allocator_fail_after(&tr, -1);
        if (r == LNV_OK) {
            lnv_g2d_grid_destroy(grid);
            break;
        }
        LNV_CHECK_EQ_INT(r, LNV_ERR_OUT_OF_MEMORY);
        LNV_CHECK(grid == NULL);
    }
    LNV_CHECK(n < 16);

    /* Sizes whose arithmetic wraps are refused up front, not allocated with wrapped sizes. */
    gd.initial_bodies = 0x40000000u;   /* * 4 == 0 in 32 bits */
    LNV_CHECK_EQ_INT(lnv_g2d_grid_create(ctx, &gd, &grid), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK(grid == NULL);
    gd.initial_bodies = 0x80000001u;   /* next_pow2(* 2) == 2^33, truncated to 0 */
    LNV_CHECK_EQ_INT(lnv_g2d_grid_create(ctx, &gd, &grid), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK(grid == NULL);

    g2d_destroy_ctx_(ctx, &tr);
}

/* T5-QA-01 (Gemini [14][28#31] lnv_g2d_grid_upsert): when moving a body to new cells ran out of
 * memory, the body was already unlinked from its old cells and vanished from cell queries. */
static void test_g2d_grid_upsert_oom(void)
{
    LnvTrackingAllocator tr;
    LnvContext *ctx = g2d_make_ctx_(&tr);
    LnvG2dSpatialGrid *grid = NULL;
    LnvG2dGridDesc gd;
    uint64_t ids[4];

    LNV_REQUIRE(ctx != NULL);
    memset(&gd, 0, sizeof(gd));
    gd.size = (uint32_t)sizeof(gd);
    gd.cell_size = 10.0f;
    gd.initial_bodies = 1u;   /* 4 cell nodes */
    LNV_CHECK_OK(lnv_g2d_grid_create(ctx, &gd, &grid));
    LNV_CHECK_OK(lnv_g2d_grid_upsert(grid, 7u, lnv_rect(1.0f, 1.0f, 2.0f, 2.0f), 1u));
    LNV_CHECK_EQ_U64(lnv_g2d_grid_query_point(grid, lnv_vec2(2.0f, 2.0f), 0u, ids, 4u), 1u);

    /* Moving it over 10 x 10 cells needs more nodes than the pool has: fails, state unchanged. */
    lnv_tracking_allocator_fail_after(&tr, 0);
    LNV_CHECK_EQ_INT(lnv_g2d_grid_upsert(grid, 7u, lnv_rect(200.0f, 200.0f, 95.0f, 95.0f), 1u),
                     LNV_ERR_OUT_OF_MEMORY);
    lnv_tracking_allocator_fail_after(&tr, -1);
    LNV_CHECK_EQ_U64(lnv_g2d_grid_query_point(grid, lnv_vec2(2.0f, 2.0f), 0u, ids, 4u), 1u);
    LNV_CHECK_EQ_U64(lnv_g2d_grid_query_point(grid, lnv_vec2(250.0f, 250.0f), 0u, ids, 4u), 0u);
    LNV_CHECK_EQ_U64(lnv_g2d_grid_query_aabb(grid, lnv_rect(0.0f, 0.0f, 5.0f, 5.0f), 0u, ids, 4u), 1u);

    /* Without the failure the move succeeds. */
    LNV_CHECK_OK(lnv_g2d_grid_upsert(grid, 7u, lnv_rect(200.0f, 200.0f, 95.0f, 95.0f), 1u));
    LNV_CHECK_EQ_U64(lnv_g2d_grid_query_point(grid, lnv_vec2(2.0f, 2.0f), 0u, ids, 4u), 0u);
    LNV_CHECK_EQ_U64(lnv_g2d_grid_query_point(grid, lnv_vec2(250.0f, 250.0f), 0u, ids, 4u), 1u);

    lnv_g2d_grid_destroy(grid);
    g2d_destroy_ctx_(ctx, &tr);
}

/* T5-QA-01 (Gemini [14] g2d_collision.c:596-599,972,1061-1068): NaN or infinite cell coordinates
 * were converted to int32_t (undefined behaviour; UBSan float-cast-overflow). */
static void test_g2d_grid_nonfinite(void)
{
    LnvTrackingAllocator tr;
    LnvContext *ctx = g2d_make_ctx_(&tr);
    LnvG2dSpatialGrid *grid = NULL;
    LnvG2dGridDesc gd;
    uint64_t ids[4];
    const float inf = HUGE_VALF;
    const float nan = inf - inf;

    LNV_REQUIRE(ctx != NULL);
    memset(&gd, 0, sizeof(gd));
    gd.size = (uint32_t)sizeof(gd);
    /* A cell size whose reciprocal overflows to infinity (0 * inf would be NaN) is refused. */
    gd.cell_size = 1e-45f;
    LNV_CHECK_EQ_INT(lnv_g2d_grid_create(ctx, &gd, &grid), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(grid == NULL);

    gd.cell_size = 10.0f;
    LNV_CHECK_OK(lnv_g2d_grid_create(ctx, &gd, &grid));
    LNV_CHECK_OK(lnv_g2d_grid_upsert(grid, 1u, lnv_rect(0.0f, 0.0f, 5.0f, 5.0f), 1u));
    LNV_CHECK_EQ_U64(lnv_g2d_grid_query_aabb(grid, lnv_rect(0.0f, 0.0f, nan, 1.0f), 0u, ids, 4u), 0u);
    LNV_CHECK_EQ_U64(lnv_g2d_grid_query_aabb(grid, lnv_rect(0.0f, 0.0f, 1.0f, inf), 0u, ids, 4u), 0u);
    LNV_CHECK_EQ_U64(lnv_g2d_grid_query_ray(grid, lnv_vec2(1.0f, 1.0f), lnv_vec2(1.0f, 0.0f), inf, 0u, ids, 4u), 0u);
    LNV_CHECK_EQ_U64(lnv_g2d_grid_query_ray(grid, lnv_vec2(1.0f, 1.0f), lnv_vec2(1.0f, 0.0f), nan, 0u, ids, 4u), 0u);
    /* Finite input whose sum overflows still works (clamped to the outermost cell). */
    LNV_CHECK_EQ_U64(lnv_g2d_grid_query_aabb(grid, lnv_rect(0.0f, 0.0f, 3e38f, 3e38f), 0u, ids, 4u), 1u);

    lnv_g2d_grid_destroy(grid);
    g2d_destroy_ctx_(ctx, &tr);
}

static void test_g2d_render_and_zero_alloc_be_(LnvGpuBackend backend)
{
    LnvTrackingAllocator g2d_tr;
    LnvContext *gpu_ctx = NULL;
    LnvContext *g2d_ctx = NULL;
    LnvGpuDevice *dev = NULL;
    LnvRender2D *r2d = NULL;
    LnvG2dWorld *world = NULL;
    LnvGpuTexture target = {0u};
    LnvRender2DImage img = {0u};
    LnvG2dAtlas atlas = {0u};
    LnvG2dAnim anim = {0u};
    LnvG2dTileMap tmap = {0u};
    LnvG2dEmitter emitter = {0u};
    LnvG2dScene scene = {0u};
    LnvG2dSprite *sprites = NULL;
    LnvG2dCamera2D cam;
    uint8_t tex_px[32 * 32 * 4];
    uint32_t i, frame;

    if (!g2d_try_open_backend_(backend, "game2d.render_and_zero_alloc", &gpu_ctx, &dev, &r2d)) {
        return;
    }

    g2d_ctx = g2d_make_ctx_(&g2d_tr);
    LNV_REQUIRE(g2d_ctx != NULL);
    LNV_CHECK_OK(lnv_g2d_world_create(g2d_ctx, r2d, &world));

    /* Offscreen render target 256x256 */
    {
        LnvGpuTextureDesc td;
        memset(&td, 0, sizeof(td));
        td.size = sizeof(td);
        td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
        td.width = 256u;
        td.height = 256u;
        td.mip_levels = 1u;
        td.sample_count = 1u;
        td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
        LNV_CHECK_OK(lnv_gpu_texture_create(dev, &td, NULL, &target));
    }

    /* 32x32 checker image */
    for (i = 0u; i < 32u * 32u; ++i) {
        uint32_t x = i & 31u, y = i >> 5;
        bool hi = ((x >> 3) ^ (y >> 3)) & 1u;
        tex_px[i * 4u + 0u] = hi ? 240u : 40u;
        tex_px[i * 4u + 1u] = hi ? 180u : 120u;
        tex_px[i * 4u + 2u] = hi ? 60u : 220u;
        tex_px[i * 4u + 3u] = 255u;
    }
    {
        LnvRender2DImageDesc idesc;
        memset(&idesc, 0, sizeof(idesc));
        idesc.size = sizeof(idesc);
        idesc.width = 32u;
        idesc.height = 32u;
        idesc.format = LNV_RENDER2D_IMAGE_RGBA8;
        idesc.pixels = tex_px;
        LNV_CHECK_OK(lnv_render2d_image_create(r2d, &idesc, &img));
    }

    /* Grid atlas + named atlas + frame animation */
    LNV_CHECK_OK(lnv_g2d_atlas_create_grid(world, img, 16u, 16u, 2u, 2u, &atlas));
    {
        LnvRect rc;
        LNV_CHECK_OK(lnv_g2d_atlas_region(world, atlas, 3u, &rc));
        LNV_CHECK(rc.x == 16.0f && rc.y == 16.0f && rc.w == 16.0f && rc.h == 16.0f);
    }
    {
        LnvG2dAnimFrame frames[2] = {
            {{0.0f, 0.0f, 16.0f, 16.0f}, 100 * LNV_NS_PER_MS},
            {{16.0f, 0.0f, 16.0f, 16.0f}, 100 * LNV_NS_PER_MS},
        };
        LnvRect src_px;
        bool fin = false;
        LNV_CHECK_OK(lnv_g2d_anim_create(world, img, frames, 2u, LNV_G2D_ANIM_ONCE, &anim));
        LNV_CHECK_OK(lnv_g2d_anim_sample(world, anim, 50 * LNV_NS_PER_MS, NULL, &src_px, &fin));
        LNV_CHECK(src_px.x == 0.0f && !fin);
        LNV_CHECK_OK(lnv_g2d_anim_sample(world, anim, 250 * LNV_NS_PER_MS, NULL, &src_px, &fin));
        LNV_CHECK(src_px.x == 16.0f && fin);
    }

    /* TileMap 16x16 x 2 layers */
    {
        LnvG2dTileMapDesc tmd;
        uint32_t layer0[256];
        memset(&tmd, 0, sizeof(tmd));
        tmd.size = sizeof(tmd);
        tmd.tileset = atlas;
        tmd.width = 16u;
        tmd.height = 16u;
        tmd.layer_count = 2u;
        tmd.tile_width = 16.0f;
        tmd.tile_height = 16.0f;
        tmd.origin = lnv_vec2(-128.0f, -128.0f);
        LNV_CHECK_OK(lnv_g2d_tilemap_create(world, &tmd, &tmap));
        for (i = 0u; i < 256u; ++i) layer0[i] = (i & 3u) + 1u;
        LNV_CHECK_OK(lnv_g2d_tilemap_set_layer_data(world, tmap, 0u, layer0, 256u));
        LNV_CHECK_OK(lnv_g2d_tilemap_set_tile(world, tmap, 1u, 4u, 4u, 2u | LNV_G2D_TILE_FLIP_H));
    }

    /* Particle emitter: 2,000 pre-allocated particles */
    {
        LnvG2dEmitterDesc ed;
        memset(&ed, 0, sizeof(ed));
        ed.size = sizeof(ed);
        ed.max_particles = 2000u;
        ed.seed = 42u;
        ed.blend = LNV_CANVAS_BLEND_ADD;
        ed.world_space = true;
        ed.rate_per_sec = 0.0f;
        ed.life_min_s = 1.0f;
        ed.life_max_s = 2.0f;
        ed.speed_min = 10.0f;
        ed.speed_max = 80.0f;
        ed.spread_rad = 6.283185f;
        ed.size_start = 6.0f;
        ed.size_end = 1.0f;
        ed.color_start = lnv_color8(255u, 220u, 80u, 255u);
        ed.color_end = lnv_color8(255u, 40u, 20u, 0u);
        LNV_CHECK_OK(lnv_g2d_emitter_create(world, &ed, &emitter));
        LNV_CHECK_OK(lnv_g2d_emitter_burst(world, emitter, 2000u));
        LNV_CHECK_EQ_U64(lnv_g2d_emitter_alive_count(world, emitter), 2000u);
    }

    /* Parallax scene */
    {
        LnvG2dSceneLayerDesc ld = {0.5f, 0.5f, 1.0f, true};
        LnvG2dSceneLayerDesc ld2 = {1.0f, 1.0f, 1.0f, true};
        uint32_t l0 = 99u, l1 = 99u;
        LNV_CHECK_OK(lnv_g2d_scene_create(world, &scene));
        LNV_CHECK_OK(lnv_g2d_scene_add_layer(world, scene, &ld, &l0));
        LNV_CHECK_OK(lnv_g2d_scene_add_layer(world, scene, &ld2, &l1));
        LNV_CHECK(l0 == 0u && l1 == 1u);
    }

    /* 1,000 sprites (mix of normal, rotated, flipped, nine-patch, and off-screen culled) */
    sprites = (LnvG2dSprite *)calloc(1000u, sizeof(LnvG2dSprite));
    LNV_REQUIRE(sprites != NULL);
    for (i = 0u; i < 1000u; ++i) {
        sprites[i].image = img;
        sprites[i].position = lnv_vec2((float)((int)(i % 40u) * 16 - 300), (float)((int)(i / 40u) * 16 - 200));
        sprites[i].size = lnv_vec2(14.0f, 14.0f);
        sprites[i].pivot = lnv_vec2(0.5f, 0.5f);
        sprites[i].rotation_rad = (i % 7u == 0u) ? 0.4f : 0.0f;
        sprites[i].tint = lnv_color8(255u, 255u, 255u, 255u);
        sprites[i].flags = (i == 0u) ? LNV_G2D_SPRITE_NINE_PATCH : ((i % 5u == 0u) ? LNV_G2D_SPRITE_FLIP_X : 0u);
        sprites[i].layer = (int32_t)(i & 3u);
        sprites[i].sort_key = 1000u - i;
        sprites[i].nine_src_px = lnv_insets(4.0f, 4.0f, 4.0f, 4.0f);
        sprites[i].nine_dst = lnv_insets(4.0f, 4.0f, 4.0f, 4.0f);
    }

    cam = lnv_g2d_camera_default(lnv_rect(0.0f, 0.0f, 256.0f, 256.0f));

    /* Frame 0 warm-up (builds dirty tilemap cache + grows sprite sort scratch buffer once) */
    {
        LnvAllocStats before;
        memset(&before, 0, sizeof(before));
        for (frame = 0u; frame < 6u; ++frame) {
            LnvAllocStats after;
            LnvRender2DTarget rt;
            LnvCanvas *canvas = NULL;
            LnvGpuFrameInfo fi;
            memset(&rt, 0, sizeof(rt));
            rt.size = sizeof(rt);
            rt.texture = target;
            rt.load = LNV_GPU_LOAD_CLEAR;
            rt.clear_color = lnv_color8(12u, 16u, 24u, 255u);
            rt.content_scale = 1.0f;

            if (frame == 1u) {
                lnv_tracking_allocator_stats(&g2d_tr, &before);
            }

            LNV_CHECK_OK(lnv_gpu_begin_frame(dev, &fi));
            LNV_CHECK_OK(lnv_render2d_begin(r2d, &rt, &canvas));
            LNV_CHECK_OK(lnv_g2d_scene_layer_push(world, scene, 0u, canvas, &cam));
            LNV_CHECK_OK(lnv_g2d_tilemap_draw(world, canvas, &cam, tmap, 0u));
            lnv_g2d_scene_layer_pop(canvas);

            LNV_CHECK_OK(lnv_g2d_scene_layer_push(world, scene, 1u, canvas, &cam));
            LNV_CHECK_OK(lnv_g2d_draw_sprites(world, canvas, &cam, sprites, 1000u));
            LNV_CHECK_OK(lnv_g2d_emitter_step(world, emitter, 16 * LNV_NS_PER_MS));
            LNV_CHECK_OK(lnv_g2d_emitter_draw(world, canvas, &cam, emitter));
            lnv_g2d_scene_layer_pop(canvas);

            LNV_CHECK_OK(lnv_render2d_end(r2d, canvas, NULL));
            LNV_CHECK_OK(lnv_gpu_end_frame(dev));

            if (frame >= 1u) {
                lnv_tracking_allocator_stats(&g2d_tr, &after);
                /* Steady-state Game2D frame: ZERO heap allocations! */
                LNV_CHECK_EQ_U64(after.total_count, before.total_count);
                before = after;
            }
        }
    }

    /* Read back final rendered 256x256 frame and verify non-background Game2D pixels were drawn */
    {
        LnvGpuBufferDesc rb_desc;
        LnvGpuBuffer rb = {0u};
        LnvGpuCommandBuffer *cmd = NULL;
        LnvGpuTextureRegion reg;
        uint8_t *px = (uint8_t *)calloc(256u * 256u * 4u, 1u);
        uint32_t non_clear = 0u, p;
        LNV_REQUIRE(px != NULL);
        memset(&rb_desc, 0, sizeof(rb_desc));
        rb_desc.size = sizeof(rb_desc);
        rb_desc.byte_size = 256u * 256u * 4u;
        rb_desc.usage = LNV_GPU_BUFFER_COPY_DST;
        rb_desc.memory = LNV_GPU_MEMORY_READBACK;
        LNV_CHECK_OK(lnv_gpu_buffer_create(dev, &rb_desc, NULL, &rb));
        LNV_CHECK_OK(lnv_gpu_begin_frame(dev, NULL));
        LNV_CHECK_OK(lnv_gpu_acquire_command_buffer(dev, &cmd));
        memset(&reg, 0, sizeof(reg));
        reg.width = 256u;
        reg.height = 256u;
        lnv_gpu_cmd_copy_texture_to_buffer(cmd, target, &reg, rb, 0u, 256u * 4u);
        LNV_CHECK_OK(lnv_gpu_submit(dev, cmd));
        LNV_CHECK_OK(lnv_gpu_end_frame(dev));
        LNV_CHECK_OK(lnv_gpu_wait_idle(dev));
        LNV_CHECK_OK(lnv_gpu_buffer_read(dev, rb, 0u, px, 256u * 256u * 4u));
        for (p = 0u; p < 256u * 256u; ++p) {
            if (px[p * 4u + 0u] != 12u || px[p * 4u + 1u] != 16u || px[p * 4u + 2u] != 24u) {
                ++non_clear;
            }
        }
        LNV_CHECK(non_clear > 10000u);
        free(px);
        lnv_gpu_buffer_destroy(dev, rb);
    }

    lnv_gpu_wait_idle(dev);
    free(sprites);
    lnv_g2d_world_destroy(world);
    g2d_destroy_ctx_(g2d_ctx, &g2d_tr);

    lnv_render2d_image_destroy(r2d, img);
    lnv_gpu_texture_destroy(dev, target);
    lnv_render2d_destroy(r2d);
    lnv_gpu_device_destroy(dev);
    lnv_context_destroy(gpu_ctx);
}

static void test_g2d_render_and_zero_alloc(void)
{
    LnvGpuBackend backends[5];
    uint32_t i, nb = g2d_collect_backends_(backends);
    if (nb == 0u) {
        test_g2d_render_and_zero_alloc_be_(LNV_GPU_BACKEND_AUTO);
        return;
    }
    for (i = 0u; i < nb; ++i) test_g2d_render_and_zero_alloc_be_(backends[i]);
}

/* ==== 6. Async Scene-Scoped Asset Loader ================================================= */

/* Minimal valid 1x1 red RGBA PNG (67 bytes) */
static const uint8_t kG2dPng1x1[] = {
    0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 0x00, 0x00, 0x00, 0x0D, 0x49, 0x48, 0x44, 0x52,
    0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x08, 0x06, 0x00, 0x00, 0x00, 0x1F, 0x15, 0xC4,
    0x89, 0x00, 0x00, 0x00, 0x0D, 0x49, 0x44, 0x41, 0x54, 0x78, 0x9C, 0x63, 0xF8, 0xCF, 0xC0, 0xF0,
    0x1F, 0x00, 0x05, 0x00, 0x01, 0xFF, 0x89, 0x99, 0x3D, 0x1D, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45,
    0x4E, 0x44, 0xAE, 0x42, 0x60, 0x82
};

static void test_g2d_assets_be_(LnvGpuBackend backend)
{
    LnvContext *gpu_ctx = NULL;
    LnvGpuDevice *dev = NULL;
    LnvRender2D *r2d = NULL;
    LnvTrackingAllocator tr;
    LnvContext *ctx = NULL;
    LnvFileSystem *dfs = NULL;
    LnvG2dAssets *assets = NULL;
    LnvG2dAsset a_raw1 = {0u}, a_raw2 = {0u}, a_img = {0u}, a_miss = {0u};
    const void *bptr = NULL;
    size_t bsz = 0u;
    FILE *fp;
    int spin;

    if (!g2d_try_open_backend_(backend, "game2d.assets", &gpu_ctx, &dev, &r2d)) {
        return;
    }

    fp = fopen("lnv_g2d_test_raw.bin", "wb");
    LNV_REQUIRE(fp != NULL);
    (void)fwrite("chart-data-v1", 1u, 13u, fp);
    fclose(fp);
    fp = fopen("lnv_g2d_test_1x1.png", "wb");
    LNV_REQUIRE(fp != NULL);
    (void)fwrite(kG2dPng1x1, 1u, sizeof(kG2dPng1x1), fp);
    fclose(fp);

    ctx = g2d_make_ctx_(&tr);
    LNV_REQUIRE(ctx != NULL);
    LNV_CHECK_OK(lnv_dir_file_system_create(NULL, ".", &dfs));
    LNV_CHECK_OK(lnv_g2d_assets_create(ctx, r2d, dfs, &assets));

    /* Deduplication & multi-group refcounting */
    LNV_CHECK_OK(lnv_g2d_assets_load_async(assets, "lnv_g2d_test_raw.bin", LNV_G2D_ASSET_RAW_BYTES, 1u, &a_raw1));
    LNV_CHECK_OK(lnv_g2d_assets_load_async(assets, "lnv_g2d_test_raw.bin", LNV_G2D_ASSET_RAW_BYTES, 2u, &a_raw2));
    LNV_CHECK_EQ_U64(a_raw1.id, a_raw2.id);
    LNV_CHECK_OK(lnv_g2d_assets_load_async(assets, "does_not_exist.bin", LNV_G2D_ASSET_RAW_BYTES, 1u, &a_miss));
#if defined(LNV_HAS_IMAGE)
    LNV_CHECK_OK(lnv_g2d_assets_load_async(assets, "lnv_g2d_test_1x1.png", LNV_G2D_ASSET_IMAGE, 1u, &a_img));
#else
    LNV_CHECK_EQ_INT(lnv_g2d_assets_load_async(assets, "lnv_g2d_test_1x1.png", LNV_G2D_ASSET_IMAGE, 1u, &a_img),
                     LNV_ERR_UNSUPPORTED);
#endif

    for (spin = 0; spin < 200; ++spin) {
        uint32_t done_n = 0u;
        LNV_CHECK_OK(lnv_g2d_assets_poll(assets, 0u, &done_n));
        if (lnv_g2d_assets_state(assets, a_raw1, NULL) != LNV_G2D_ASSET_LOADING &&
            lnv_g2d_assets_state(assets, a_miss, NULL) != LNV_G2D_ASSET_LOADING
#if defined(LNV_HAS_IMAGE)
            && lnv_g2d_assets_state(assets, a_img, NULL) != LNV_G2D_ASSET_LOADING
#endif
        ) {
            break;
        }
        lnv_sleep_ns(2 * LNV_NS_PER_MS);
    }

    LNV_CHECK_EQ_U64(lnv_g2d_assets_state(assets, a_raw1, NULL), LNV_G2D_ASSET_READY);
    LNV_CHECK_OK(lnv_g2d_assets_get_bytes(assets, a_raw1, &bptr, &bsz));
    LNV_CHECK(bsz == 13u && memcmp(bptr, "chart-data-v1", 13u) == 0);

    {
        LnvResult err = LNV_OK;
        LNV_CHECK_EQ_U64(lnv_g2d_assets_state(assets, a_miss, &err), LNV_G2D_ASSET_FAILED);
        LNV_CHECK_EQ_INT(err, LNV_ERR_NOT_FOUND);
    }

#if defined(LNV_HAS_IMAGE)
    {
        LnvRender2DImage rimg = {0u};
        uint32_t iw = 0u, ih = 0u;
        LNV_CHECK_EQ_U64(lnv_g2d_assets_state(assets, a_img, NULL), LNV_G2D_ASSET_READY);
        LNV_CHECK_OK(lnv_g2d_assets_get_image(assets, a_img, &rimg));
        LNV_CHECK_OK(lnv_render2d_image_size(r2d, rimg, &iw, &ih));
        LNV_CHECK(iw == 1u && ih == 1u);
    }
#endif

    /* Unloading group 1 drops a_miss & a_img, but keeps a_raw1 alive because group 2 still holds it */
    lnv_g2d_assets_unload_group(assets, 1u);
    LNV_CHECK_EQ_U64(lnv_g2d_assets_state(assets, a_raw1, NULL), LNV_G2D_ASSET_READY);
    LNV_CHECK_EQ_INT(lnv_g2d_assets_get_bytes(assets, a_miss, &bptr, &bsz), LNV_ERR_STALE_HANDLE);
    lnv_g2d_assets_unload_group(assets, 2u);
    LNV_CHECK_EQ_INT(lnv_g2d_assets_get_bytes(assets, a_raw1, &bptr, &bsz), LNV_ERR_STALE_HANDLE);

    lnv_g2d_assets_destroy(assets);
    lnv_dir_file_system_destroy(dfs);
    g2d_destroy_ctx_(ctx, &tr);

    (void)remove("lnv_g2d_test_raw.bin");
    (void)remove("lnv_g2d_test_1x1.png");

    lnv_gpu_wait_idle(dev);
    lnv_render2d_destroy(r2d);
    lnv_gpu_device_destroy(dev);
    lnv_context_destroy(gpu_ctx);
}

static void test_g2d_assets(void)
{
    LnvGpuBackend backends[5];
    uint32_t i, nb = g2d_collect_backends_(backends);
    if (nb == 0u) {
        test_g2d_assets_be_(LNV_GPU_BACKEND_AUTO);
        return;
    }
    for (i = 0u; i < nb; ++i) test_g2d_assets_be_(backends[i]);
}

/* Shared headless GPU + Render2D for tests that only need a valid LnvRender2D. */
typedef struct G2dGpu_ {
    LnvContext *ctx;
    LnvGpuDevice *dev;
    LnvRender2D *r2d;
} G2dGpu_;

static bool g2d_gpu_open_(G2dGpu_ *g, const char *test_name)
{
    LnvGpuBackend backends[5];
    uint32_t i, nb = g2d_collect_backends_(backends);
    memset(g, 0, sizeof(*g));
    if (nb == 0u) {
        return g2d_try_open_backend_(LNV_GPU_BACKEND_AUTO, test_name, &g->ctx, &g->dev, &g->r2d);
    }
    for (i = 0u; i < nb; ++i) {
        if (g2d_try_open_backend_(backends[i], test_name, &g->ctx, &g->dev, &g->r2d)) {
            return true;
        }
    }
    return false;
}

static void g2d_gpu_close_(G2dGpu_ *g)
{
    lnv_gpu_wait_idle(g->dev);
    lnv_render2d_destroy(g->r2d);
    lnv_gpu_device_destroy(g->dev);
    lnv_context_destroy(g->ctx);
}

static void g2d_assets_wait_(LnvG2dAssets *assets, LnvG2dAsset a)
{
    int spin;
    for (spin = 0; spin < 500; ++spin) {
        LNV_CHECK_OK(lnv_g2d_assets_poll(assets, 0u, NULL));
        if (lnv_g2d_assets_state(assets, a, NULL) != LNV_G2D_ASSET_LOADING) return;
        lnv_sleep_ns(2 * LNV_NS_PER_MS);
    }
}

/* T5-QA-01 (Gemini [14] g2d_assets.c): lnv_g2d_assets_release must keep the per-group counts in
 * step with refcount, or lnv_g2d_assets_unload_group releases a reference twice and destroys an
 * asset that a global reference still holds; a 17th scene group must not be silently untracked. */
static void test_g2d_assets_refcounts(void)
{
    G2dGpu_ gpu;
    LnvTrackingAllocator tr;
    LnvContext *ctx = NULL;
    LnvFileSystem *dfs = NULL;
    LnvG2dAssets *assets = NULL;
    LnvG2dAsset a1 = {0u}, a2 = {0u}, a3 = {0u};
    const void *bptr = NULL;
    size_t bsz = 0u;
    uint32_t g;
    FILE *fp;

    if (!g2d_gpu_open_(&gpu, "game2d.assets_refcounts")) return;
    fp = fopen("lnv_g2d_qa_raw.bin", "wb");
    LNV_REQUIRE(fp != NULL);
    (void)fwrite("qa", 1u, 2u, fp);
    fclose(fp);
    ctx = g2d_make_ctx_(&tr);
    LNV_REQUIRE(ctx != NULL);
    LNV_CHECK_OK(lnv_dir_file_system_create(NULL, ".", &dfs));
    LNV_CHECK_OK(lnv_g2d_assets_create(ctx, gpu.r2d, dfs, &assets));

    /* Two references in group 1; one is released by hand (unambiguously a group-1 reference, as
     * the asset has no global reference yet); then a global reference is taken. */
    LNV_CHECK_OK(lnv_g2d_assets_load_async(assets, "lnv_g2d_qa_raw.bin", LNV_G2D_ASSET_RAW_BYTES, 1u, &a1));
    LNV_CHECK_OK(lnv_g2d_assets_load_async(assets, "lnv_g2d_qa_raw.bin", LNV_G2D_ASSET_RAW_BYTES, 1u, &a2));
    g2d_assets_wait_(assets, a1);
    lnv_g2d_assets_release(assets, a2);
    LNV_CHECK_OK(lnv_g2d_assets_load_async(assets, "lnv_g2d_qa_raw.bin", LNV_G2D_ASSET_RAW_BYTES, 0u, &a3));
    LNV_CHECK_EQ_U64(a1.id, a3.id);
    /* Group 1 holds one reference now: unloading it must leave the global reference alive. */
    lnv_g2d_assets_unload_group(assets, 1u);
    LNV_CHECK_OK(lnv_g2d_assets_get_bytes(assets, a3, &bptr, &bsz));
    LNV_CHECK(bsz == 2u);
    lnv_g2d_assets_release(assets, a3);
    LNV_CHECK_EQ_INT(lnv_g2d_assets_get_bytes(assets, a3, &bptr, &bsz), LNV_ERR_STALE_HANDLE);

    /* 16 scene groups fit; a 17th is refused instead of being counted without a group. */
    for (g = 1u; g <= 16u; ++g) {
        LNV_CHECK_OK(lnv_g2d_assets_load_async(assets, "lnv_g2d_qa_raw.bin", LNV_G2D_ASSET_RAW_BYTES, g, &a1));
    }
    LNV_CHECK_EQ_INT(lnv_g2d_assets_load_async(assets, "lnv_g2d_qa_raw.bin", LNV_G2D_ASSET_RAW_BYTES, 17u, &a2),
                     LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK_EQ_U64(a2.id, 0u);
    g2d_assets_wait_(assets, a1);
    for (g = 1u; g <= 16u; ++g) lnv_g2d_assets_unload_group(assets, g);
    /* Every reference was a group reference: the asset is gone once all 16 groups are unloaded. */
    LNV_CHECK_EQ_INT(lnv_g2d_assets_get_bytes(assets, a1, &bptr, &bsz), LNV_ERR_STALE_HANDLE);

    lnv_g2d_assets_destroy(assets);
    lnv_dir_file_system_destroy(dfs);
    g2d_destroy_ctx_(ctx, &tr);
    (void)remove("lnv_g2d_qa_raw.bin");
    g2d_gpu_close_(&gpu);
}

/* T5-QA-01 (Gemini [28#7] lnv_g2d_atlas_create): when the name-length array could not be
 * allocated, cleanup walked the not-yet-zeroed name array and freed garbage pointers. */
static void test_g2d_atlas_oom(void)
{
    G2dGpu_ gpu;
    LnvTrackingAllocator tr;
    LnvContext *ctx = NULL;
    LnvG2dWorld *world = NULL;
    LnvG2dAtlas atlas = {0u};
    LnvG2dAtlasRegion regions[3];
    LnvRender2DImage img = {0u};
    int64_t n;
    LnvResult r;

    if (!g2d_gpu_open_(&gpu, "game2d.atlas_oom")) return;
    ctx = g2d_make_ctx_(&tr);
    LNV_REQUIRE(ctx != NULL);
    LNV_CHECK_OK(lnv_g2d_world_create(ctx, gpu.r2d, &world));
    memset(regions, 0, sizeof(regions));
    regions[0].name = "idle";
    regions[0].rect_px = lnv_rect(0.0f, 0.0f, 8.0f, 8.0f);
    regions[1].rect_px = lnv_rect(8.0f, 0.0f, 8.0f, 8.0f);
    regions[2].name = "run";
    regions[2].rect_px = lnv_rect(16.0f, 0.0f, 8.0f, 8.0f);
    /* Warm the handle table so that the sweep below fails each of the atlas's own allocations
     * in turn (rects, names, name_lens, then each name copy). */
    LNV_CHECK_OK(lnv_g2d_atlas_create(world, img, regions, 3u, &atlas));
    lnv_g2d_atlas_destroy(world, atlas);
    for (n = 0; n < 32; ++n) {
        lnv_tracking_allocator_fail_after(&tr, n);
        r = lnv_g2d_atlas_create(world, img, regions, 3u, &atlas);
        lnv_tracking_allocator_fail_after(&tr, -1);
        if (r == LNV_OK) break;
        LNV_CHECK_EQ_INT(r, LNV_ERR_OUT_OF_MEMORY);
        LNV_CHECK_EQ_U64(atlas.id, 0u);
    }
    LNV_CHECK(n < 32);
    lnv_g2d_atlas_destroy(world, atlas);

    lnv_g2d_world_destroy(world);
    g2d_destroy_ctx_(ctx, &tr);
    g2d_gpu_close_(&gpu);
}

/* T5-QA-01 (Gemini [14] g2d_camera_scene.c:351-352): lnv_g2d_atlas_create_grid computed
 * c * cell_w and r * cell_h in 32 bits. */
static void test_g2d_atlas_grid_coords(void)
{
    G2dGpu_ gpu;
    LnvTrackingAllocator tr;
    LnvContext *ctx = NULL;
    LnvG2dWorld *world = NULL;
    LnvG2dAtlas atlas = {0u};
    LnvRender2DImage img = {0u};
    LnvRect rc;

    if (!g2d_gpu_open_(&gpu, "game2d.atlas_grid_coords")) return;
    ctx = g2d_make_ctx_(&tr);
    LNV_REQUIRE(ctx != NULL);
    LNV_CHECK_OK(lnv_g2d_world_create(ctx, gpu.r2d, &world));
    /* 2 * 0x80000000 wrapped to 0 in 32 bits: the third column started at x = 0. */
    LNV_CHECK_OK(lnv_g2d_atlas_create_grid(world, img, 0x80000000u, 0x80000000u, 3u, 3u, &atlas));
    LNV_CHECK_OK(lnv_g2d_atlas_region(world, atlas, 8u, &rc));
    LNV_CHECK(rc.x == 4294967296.0f && rc.y == 4294967296.0f);
    lnv_g2d_atlas_destroy(world, atlas);
    lnv_g2d_world_destroy(world);
    g2d_destroy_ctx_(ctx, &tr);
    g2d_gpu_close_(&gpu);
}

/* T5-QA-01 (Gemini [14] g2d_tilemap_particles.c:310-313,406-408): the emitter accepted non-finite
 * parameters, and lnv_g2d_emitter_step converted the emission accumulator to uint32_t unchecked
 * (infinite with an infinite rate; above UINT32_MAX after a long step). */
static void test_g2d_emitter_nonfinite(void)
{
    G2dGpu_ gpu;
    LnvTrackingAllocator tr;
    LnvContext *ctx = NULL;
    LnvG2dWorld *world = NULL;
    LnvG2dEmitter em = {0u};
    LnvG2dEmitterDesc d;
    const float inf = HUGE_VALF;

    if (!g2d_gpu_open_(&gpu, "game2d.emitter_nonfinite")) return;
    ctx = g2d_make_ctx_(&tr);
    LNV_REQUIRE(ctx != NULL);
    LNV_CHECK_OK(lnv_g2d_world_create(ctx, gpu.r2d, &world));
    memset(&d, 0, sizeof(d));
    d.size = (uint32_t)sizeof(d);
    d.max_particles = 64u;
    d.life_min_s = 1.0f;
    d.life_max_s = 2.0f;
    d.speed_min = 1.0f;
    d.speed_max = 2.0f;
    d.size_start = 1.0f;
    d.size_end = 1.0f;

    d.rate_per_sec = inf;
    LNV_CHECK_EQ_INT(lnv_g2d_emitter_create(world, &d, &em), LNV_ERR_INVALID_ARGUMENT);
    if (em.id != 0u) {   /* accepted before the fix: stepping it converted inf to uint32_t */
        LNV_CHECK_OK(lnv_g2d_emitter_step(world, em, LNV_NS_PER_MS));
        lnv_g2d_emitter_destroy(world, em);
    }
    d.rate_per_sec = 10.0f;
    d.gravity.y = inf - inf;
    LNV_CHECK_EQ_INT(lnv_g2d_emitter_create(world, &d, &em), LNV_ERR_INVALID_ARGUMENT);
    d.gravity.y = 0.0f;
    d.life_max_s = inf;
    LNV_CHECK_EQ_INT(lnv_g2d_emitter_create(world, &d, &em), LNV_ERR_INVALID_ARGUMENT);
    d.life_max_s = 2.0f;

    /* A finite rate over a very long step: capped by capacity, no out-of-range conversion. */
    d.rate_per_sec = 1000.0f;
    LNV_CHECK_OK(lnv_g2d_emitter_create(world, &d, &em));
    LNV_CHECK_OK(lnv_g2d_emitter_step(world, em, INT64_MAX));
    LNV_CHECK_OK(lnv_g2d_emitter_step(world, em, LNV_NS_PER_MS));
    lnv_g2d_emitter_destroy(world, em);

    lnv_g2d_world_destroy(world);
    g2d_destroy_ctx_(ctx, &tr);
    g2d_gpu_close_(&gpu);
}

/* ==== 7. LnvG2dAssets + lnv_pak_as_file_system Integration (map & seek paths) =========== */

typedef struct G2dPakSpy_ {
    const LnvFileSystem *inner;
    LnvAtomicU32         open_calls;
    LnvAtomicU32         read_calls;
    LnvAtomicU32         seek_calls;
    LnvAtomicU32         map_calls;
    LnvAtomicU32         unmap_calls;
} G2dPakSpy_;

static LnvResult g2d_spy_open_read_(void *user, const char *path, LnvFile **out_file)
{
    G2dPakSpy_ *s = (G2dPakSpy_ *)user;
    lnv_atomic_fetch_add_u32(&s->open_calls, 1u, LNV_ORDER_RELAXED);
    return s->inner->open_read(s->inner->user, path, out_file);
}
static void g2d_spy_close_(void *user, LnvFile *file)
{
    G2dPakSpy_ *s = (G2dPakSpy_ *)user;
    s->inner->close(s->inner->user, file);
}
static LnvResult g2d_spy_read_(void *user, LnvFile *file, void *buf, size_t bytes, size_t *out_read)
{
    G2dPakSpy_ *s = (G2dPakSpy_ *)user;
    lnv_atomic_fetch_add_u32(&s->read_calls, 1u, LNV_ORDER_RELAXED);
    return s->inner->read(s->inner->user, file, buf, bytes, out_read);
}
static LnvResult g2d_spy_size_(void *user, LnvFile *file, uint64_t *out_size)
{
    G2dPakSpy_ *s = (G2dPakSpy_ *)user;
    return s->inner->file_size(s->inner->user, file, out_size);
}
static LnvResult g2d_spy_map_(void *user, LnvFile *file, const void **out_data, uint64_t *out_size)
{
    G2dPakSpy_ *s = (G2dPakSpy_ *)user;
    lnv_atomic_fetch_add_u32(&s->map_calls, 1u, LNV_ORDER_RELAXED);
    return s->inner->map(s->inner->user, file, out_data, out_size);
}
static void g2d_spy_unmap_(void *user, const void *data, uint64_t size)
{
    G2dPakSpy_ *s = (G2dPakSpy_ *)user;
    lnv_atomic_fetch_add_u32(&s->unmap_calls, 1u, LNV_ORDER_RELAXED);
    s->inner->unmap(s->inner->user, data, size);
}
static LnvResult g2d_spy_seek_(void *user, LnvFile *file, uint64_t offset)
{
    G2dPakSpy_ *s = (G2dPakSpy_ *)user;
    lnv_atomic_fetch_add_u32(&s->seek_calls, 1u, LNV_ORDER_RELAXED);
    return s->inner->seek(s->inner->user, file, offset);
}

static LnvFileSystem g2d_make_spy_vfs_(G2dPakSpy_ *spy, const LnvFileSystem *inner)
{
    LnvFileSystem vfs;
    memset(spy, 0, sizeof(*spy));
    spy->inner = inner;
    vfs = lnv_file_system_init();
    vfs.user = spy;
    vfs.open_read = g2d_spy_open_read_;
    vfs.close = g2d_spy_close_;
    vfs.read = g2d_spy_read_;
    vfs.file_size = g2d_spy_size_;
    vfs.map = (inner->map != NULL) ? g2d_spy_map_ : NULL;
    vfs.unmap = (inner->unmap != NULL) ? g2d_spy_unmap_ : NULL;
    vfs.seek = (inner->seek != NULL) ? g2d_spy_seek_ : NULL;
    return vfs;
}

/* Streaming-only backing FS (map=NULL, seek!=NULL) to force LnvPak's seek+read streaming path. */
typedef struct G2dStreamMemFs_ {
    const uint8_t *data;
    size_t         size;
    LnvAtomicU32   seek_calls;
    LnvAtomicU32   read_calls;
} G2dStreamMemFs_;

typedef struct G2dStreamMemFile_ {
    uint64_t pos;
} G2dStreamMemFile_;

static LnvResult g2d_smem_open_read_(void *user, const char *path, LnvFile **out_file)
{
    G2dStreamMemFile_ *f;
    (void)user;
    if (strcmp(path, "game.lnvpak") != 0) return LNV_ERR_NOT_FOUND;
    f = (G2dStreamMemFile_ *)calloc(1u, sizeof(*f));
    if (f == NULL) return LNV_ERR_OUT_OF_MEMORY;
    *out_file = (LnvFile *)f;
    return LNV_OK;
}
static void g2d_smem_close_(void *user, LnvFile *file)
{
    (void)user;
    free(file);
}
static LnvResult g2d_smem_read_(void *user, LnvFile *file, void *buf, size_t bytes, size_t *out_read)
{
    G2dStreamMemFs_ *fs = (G2dStreamMemFs_ *)user;
    G2dStreamMemFile_ *f = (G2dStreamMemFile_ *)file;
    size_t avail, n;
    lnv_atomic_fetch_add_u32(&fs->read_calls, 1u, LNV_ORDER_RELAXED);
    if (f->pos >= (uint64_t)fs->size) {
        *out_read = 0u;
        return LNV_OK;
    }
    avail = fs->size - (size_t)f->pos;
    n = bytes < avail ? bytes : avail;
    if (n > 0u) memcpy(buf, fs->data + (size_t)f->pos, n);
    f->pos += (uint64_t)n;
    *out_read = n;
    return LNV_OK;
}
static LnvResult g2d_smem_size_(void *user, LnvFile *file, uint64_t *out_size)
{
    G2dStreamMemFs_ *fs = (G2dStreamMemFs_ *)user;
    (void)file;
    *out_size = (uint64_t)fs->size;
    return LNV_OK;
}
static LnvResult g2d_smem_seek_(void *user, LnvFile *file, uint64_t offset)
{
    G2dStreamMemFs_ *fs = (G2dStreamMemFs_ *)user;
    G2dStreamMemFile_ *f = (G2dStreamMemFile_ *)file;
    lnv_atomic_fetch_add_u32(&fs->seek_calls, 1u, LNV_ORDER_RELAXED);
    if (offset > (uint64_t)fs->size) return LNV_ERR_INVALID_ARGUMENT;
    f->pos = offset;
    return LNV_OK;
}

static void g2d_poll_until_done_(LnvG2dAssets *assets, const LnvG2dAsset *list, uint32_t count)
{
    int spin;
    for (spin = 0; spin < 400; ++spin) {
        uint32_t i, done_n = 0u;
        bool all_done = true;
        LNV_CHECK_OK(lnv_g2d_assets_poll(assets, 0u, &done_n));
        for (i = 0u; i < count; ++i) {
            if (list[i].id != 0u && lnv_g2d_assets_state(assets, list[i], NULL) == LNV_G2D_ASSET_LOADING) {
                all_done = false;
                break;
            }
        }
        if (all_done) break;
        lnv_sleep_ns(2 * LNV_NS_PER_MS);
    }
}

static void test_g2d_assets_pak_integration_be_(LnvGpuBackend backend)
{
    LnvContext *gpu_ctx = NULL;
    LnvGpuDevice *dev = NULL;
    LnvRender2D *r2d = NULL;
    LnvTrackingAllocator tr;
    LnvContext *ctx = NULL;
    LnvPakBuilder *builder = NULL;
    uint8_t *pak_buf = NULL;
    size_t pak_size = 0u;
    uint8_t level_payload[1024];
    uint8_t large_payload[16384];
    uint32_t i;

    if (!g2d_try_open_backend_(backend, "game2d.assets_pak", &gpu_ctx, &dev, &r2d)) {
        return;
    }

    for (i = 0u; i < sizeof(level_payload); ++i) level_payload[i] = (uint8_t)((i * 37u + 11u) & 0xFFu);
    for (i = 0u; i < sizeof(large_payload); ++i) large_payload[i] = (uint8_t)((i * 73u + 5u) & 0xFFu);

    ctx = g2d_make_ctx_(&tr);
    LNV_REQUIRE(ctx != NULL);

    /* Build .lnvpak in memory containing small raw, large raw, and 1x1 PNG */
    LNV_CHECK_OK(lnv_pak_builder_create(ctx, &builder));
    LNV_CHECK_OK(lnv_pak_builder_add_bytes(builder, "data/level.bin", LNV_PAK_ASSET_DATA,
                                           level_payload, sizeof(level_payload)));
    LNV_CHECK_OK(lnv_pak_builder_add_bytes(builder, "data/large.bin", LNV_PAK_ASSET_RAW,
                                           large_payload, sizeof(large_payload)));
    LNV_CHECK_OK(lnv_pak_builder_add_bytes(builder, "textures/hero.png", LNV_PAK_ASSET_IMAGE,
                                           kG2dPng1x1, sizeof(kG2dPng1x1)));
    LNV_CHECK_OK(lnv_pak_builder_write_memory(builder, lnv_context_allocator(ctx), &pak_buf, &pak_size));
    lnv_pak_builder_destroy(builder);

    /* --- Path A: Zero-copy map path (lnv_pak_open_memory -> lnv_pak_as_file_system -> LnvG2dAssets) --- */
    {
        LnvPak *pak = NULL;
        const LnvFileSystem *pak_vfs = NULL;
        G2dPakSpy_ spy;
        LnvFileSystem spy_vfs;
        LnvG2dAssets *assets = NULL;
        LnvG2dAsset list[3] = {{0u}, {0u}, {0u}};
        const void *bptr = NULL;
        size_t bsz = 0u;

        LNV_CHECK_OK(lnv_pak_open_memory(ctx, pak_buf, pak_size, NULL, &pak));
        pak_vfs = lnv_pak_as_file_system(pak);
        LNV_REQUIRE(pak_vfs != NULL && pak_vfs->map != NULL && pak_vfs->unmap != NULL && pak_vfs->seek != NULL);
        spy_vfs = g2d_make_spy_vfs_(&spy, pak_vfs);

        LNV_CHECK_OK(lnv_g2d_assets_create(ctx, r2d, &spy_vfs, &assets));
        LNV_CHECK_OK(lnv_g2d_assets_load_async(assets, "data/level.bin", LNV_G2D_ASSET_RAW_BYTES, 1u, &list[0]));
        LNV_CHECK_OK(lnv_g2d_assets_load_async(assets, "data/large.bin", LNV_G2D_ASSET_RAW_BYTES, 1u, &list[1]));
#if defined(LNV_HAS_IMAGE)
        LNV_CHECK_OK(lnv_g2d_assets_load_async(assets, "textures/hero.png", LNV_G2D_ASSET_IMAGE, 1u, &list[2]));
#endif
        g2d_poll_until_done_(assets, list, 3u);

        LNV_CHECK_EQ_U64(lnv_g2d_assets_state(assets, list[0], NULL), LNV_G2D_ASSET_READY);
        LNV_CHECK_OK(lnv_g2d_assets_get_bytes(assets, list[0], &bptr, &bsz));
        LNV_CHECK(bsz == sizeof(level_payload) && memcmp(bptr, level_payload, sizeof(level_payload)) == 0);
        /* Zero-copy proof: returned pointer points directly inside pak_buf! */
        LNV_CHECK((const uint8_t *)bptr >= (const uint8_t *)pak_buf &&
                  (const uint8_t *)bptr + bsz <= (const uint8_t *)pak_buf + pak_size);

        LNV_CHECK_EQ_U64(lnv_g2d_assets_state(assets, list[1], NULL), LNV_G2D_ASSET_READY);
        LNV_CHECK_OK(lnv_g2d_assets_get_bytes(assets, list[1], &bptr, &bsz));
        LNV_CHECK(bsz == sizeof(large_payload) && memcmp(bptr, large_payload, sizeof(large_payload)) == 0);

#if defined(LNV_HAS_IMAGE)
        {
            LnvRender2DImage rimg = {0u};
            uint32_t iw = 0u, ih = 0u;
            LNV_CHECK_EQ_U64(lnv_g2d_assets_state(assets, list[2], NULL), LNV_G2D_ASSET_READY);
            LNV_CHECK_OK(lnv_g2d_assets_get_image(assets, list[2], &rimg));
            LNV_CHECK_OK(lnv_render2d_image_size(r2d, rimg, &iw, &ih));
            LNV_CHECK(iw == 1u && ih == 1u);
        }
#endif
        LNV_CHECK(lnv_atomic_load_u32(&spy.map_calls, LNV_ORDER_RELAXED) >= 2u);
        LNV_CHECK_EQ_U64(lnv_atomic_load_u32(&spy.read_calls, LNV_ORDER_RELAXED), 0u);

        lnv_g2d_assets_unload_group(assets, 1u);
        LNV_CHECK_EQ_U64(lnv_atomic_load_u32(&spy.unmap_calls, LNV_ORDER_RELAXED),
                         lnv_atomic_load_u32(&spy.map_calls, LNV_ORDER_RELAXED));
        lnv_g2d_assets_destroy(assets);
        lnv_pak_destroy(pak);
    }

    /* --- Path B: Streaming seek+read path (backing map=NULL -> pak_vfs->map==NULL) --- */
    {
        G2dStreamMemFs_ smem;
        LnvFileSystem backing_vfs;
        LnvPak *pak = NULL;
        const LnvFileSystem *pak_vfs = NULL;
        G2dPakSpy_ spy;
        LnvFileSystem spy_vfs;
        LnvG2dAssets *assets = NULL;
        LnvG2dAsset list[3] = {{0u}, {0u}, {0u}};
        const void *bptr = NULL;
        size_t bsz = 0u;

        memset(&smem, 0, sizeof(smem));
        smem.data = pak_buf;
        smem.size = pak_size;
        backing_vfs = lnv_file_system_init();
        backing_vfs.user = &smem;
        backing_vfs.open_read = g2d_smem_open_read_;
        backing_vfs.close = g2d_smem_close_;
        backing_vfs.read = g2d_smem_read_;
        backing_vfs.file_size = g2d_smem_size_;
        backing_vfs.seek = g2d_smem_seek_;
        /* backing_vfs.map/unmap intentionally NULL to force streaming seek+read */

        LNV_CHECK_OK(lnv_pak_open_fs(ctx, &backing_vfs, "game.lnvpak", NULL, &pak));
        pak_vfs = lnv_pak_as_file_system(pak);
        LNV_REQUIRE(pak_vfs != NULL && pak_vfs->map == NULL && pak_vfs->unmap == NULL && pak_vfs->seek != NULL);
        spy_vfs = g2d_make_spy_vfs_(&spy, pak_vfs);

        /* Direct pak_vfs->seek verification on a streaming handle */
        {
            LnvFile *f = NULL;
            uint8_t slice[64];
            size_t got = 0u;
            LNV_CHECK_OK(spy_vfs.open_read(spy_vfs.user, "data/large.bin", &f));
            LNV_CHECK_OK(spy_vfs.seek(spy_vfs.user, f, 4096u));
            LNV_CHECK(!lnv_pak_file_crc_verified(f));
            LNV_CHECK_OK(spy_vfs.read(spy_vfs.user, f, slice, sizeof(slice), &got));
            LNV_CHECK(got == sizeof(slice) && memcmp(slice, large_payload + 4096u, sizeof(slice)) == 0);
            spy_vfs.close(spy_vfs.user, f);
            LNV_CHECK_EQ_U64(lnv_atomic_load_u32(&spy.seek_calls, LNV_ORDER_RELAXED), 1u);
        }

        /* Async concurrent LnvG2dAssets loads through streaming pak_vfs (triggers backing seek+read) */
        LNV_CHECK_OK(lnv_g2d_assets_create(ctx, r2d, &spy_vfs, &assets));
        LNV_CHECK_OK(lnv_g2d_assets_load_async(assets, "data/level.bin", LNV_G2D_ASSET_RAW_BYTES, 1u, &list[0]));
        LNV_CHECK_OK(lnv_g2d_assets_load_async(assets, "data/large.bin", LNV_G2D_ASSET_RAW_BYTES, 1u, &list[1]));
#if defined(LNV_HAS_IMAGE)
        LNV_CHECK_OK(lnv_g2d_assets_load_async(assets, "textures/hero.png", LNV_G2D_ASSET_IMAGE, 1u, &list[2]));
#endif
        g2d_poll_until_done_(assets, list, 3u);

        LNV_CHECK_EQ_U64(lnv_g2d_assets_state(assets, list[0], NULL), LNV_G2D_ASSET_READY);
        LNV_CHECK_OK(lnv_g2d_assets_get_bytes(assets, list[0], &bptr, &bsz));
        LNV_CHECK(bsz == sizeof(level_payload) && memcmp(bptr, level_payload, sizeof(level_payload)) == 0);

        LNV_CHECK_EQ_U64(lnv_g2d_assets_state(assets, list[1], NULL), LNV_G2D_ASSET_READY);
        LNV_CHECK_OK(lnv_g2d_assets_get_bytes(assets, list[1], &bptr, &bsz));
        LNV_CHECK(bsz == sizeof(large_payload) && memcmp(bptr, large_payload, sizeof(large_payload)) == 0);

#if defined(LNV_HAS_IMAGE)
        {
            LnvRender2DImage rimg = {0u};
            uint32_t iw = 0u, ih = 0u;
            LNV_CHECK_EQ_U64(lnv_g2d_assets_state(assets, list[2], NULL), LNV_G2D_ASSET_READY);
            LNV_CHECK_OK(lnv_g2d_assets_get_image(assets, list[2], &rimg));
            LNV_CHECK_OK(lnv_render2d_image_size(r2d, rimg, &iw, &ih));
            LNV_CHECK(iw == 1u && ih == 1u);
        }
#endif
        LNV_CHECK_EQ_U64(lnv_atomic_load_u32(&spy.map_calls, LNV_ORDER_RELAXED), 0u);
        LNV_CHECK(lnv_atomic_load_u32(&spy.read_calls, LNV_ORDER_RELAXED) >= 2u);
        LNV_CHECK(lnv_atomic_load_u32(&smem.seek_calls, LNV_ORDER_RELAXED) >= 2u);

        lnv_g2d_assets_unload_group(assets, 1u);
        lnv_g2d_assets_destroy(assets);
        lnv_pak_destroy(pak);
    }

    /* --- Path C: Corrupt entry CRC rejected by LnvG2dAssets on BOTH map and seek+read paths --- */
    {
        uint8_t *bad_buf = (uint8_t *)malloc(pak_size);
        LnvPak *pak = NULL;
        size_t off, payload_off = 0u;
        bool found_payload = false;
        LNV_REQUIRE(bad_buf != NULL);
        memcpy(bad_buf, pak_buf, pak_size);

        for (off = 64u; off + sizeof(level_payload) <= pak_size; ++off) {
            if (memcmp(bad_buf + off, level_payload, sizeof(level_payload)) == 0) {
                payload_off = off;
                found_payload = true;
                break;
            }
        }
        LNV_REQUIRE(found_payload);
        /* Flip one bit in data/level.bin payload without altering header/TOC */
        bad_buf[payload_off + 17u] ^= 0x01u;

        /* C1: map path detects corrupt entry CRC */
        {
            LnvG2dAssets *assets = NULL;
            LnvG2dAsset bad = {0u};
            LnvResult err = LNV_OK;
            LNV_CHECK_OK(lnv_pak_open_memory(ctx, bad_buf, pak_size, NULL, &pak));
            LNV_CHECK_OK(lnv_g2d_assets_create(ctx, r2d, lnv_pak_as_file_system(pak), &assets));
            LNV_CHECK_OK(lnv_g2d_assets_load_async(assets, "data/level.bin", LNV_G2D_ASSET_RAW_BYTES, 1u, &bad));
            g2d_poll_until_done_(assets, &bad, 1u);
            LNV_CHECK_EQ_U64(lnv_g2d_assets_state(assets, bad, &err), LNV_G2D_ASSET_FAILED);
            LNV_CHECK_EQ_INT(err, LNV_ERR_INVALID_DATA);
            lnv_g2d_assets_destroy(assets);
            lnv_pak_destroy(pak);
        }

        /* C2: seek+read streaming path detects corrupt entry CRC at EOF */
        {
            G2dStreamMemFs_ smem;
            LnvFileSystem backing_vfs;
            LnvG2dAssets *assets = NULL;
            LnvG2dAsset bad = {0u};
            LnvResult err = LNV_OK;
            memset(&smem, 0, sizeof(smem));
            smem.data = bad_buf;
            smem.size = pak_size;
            backing_vfs = lnv_file_system_init();
            backing_vfs.user = &smem;
            backing_vfs.open_read = g2d_smem_open_read_;
            backing_vfs.close = g2d_smem_close_;
            backing_vfs.read = g2d_smem_read_;
            backing_vfs.file_size = g2d_smem_size_;
            backing_vfs.seek = g2d_smem_seek_;
            LNV_CHECK_OK(lnv_pak_open_fs(ctx, &backing_vfs, "game.lnvpak", NULL, &pak));
            LNV_CHECK_OK(lnv_g2d_assets_create(ctx, r2d, lnv_pak_as_file_system(pak), &assets));
            LNV_CHECK_OK(lnv_g2d_assets_load_async(assets, "data/level.bin", LNV_G2D_ASSET_RAW_BYTES, 1u, &bad));
            g2d_poll_until_done_(assets, &bad, 1u);
            LNV_CHECK_EQ_U64(lnv_g2d_assets_state(assets, bad, &err), LNV_G2D_ASSET_FAILED);
            LNV_CHECK_EQ_INT(err, LNV_ERR_INVALID_DATA);
            lnv_g2d_assets_destroy(assets);
            lnv_pak_destroy(pak);
        }
        free(bad_buf);
    }

    lnv_free(lnv_context_allocator(ctx), pak_buf, pak_size, 1u);
    g2d_destroy_ctx_(ctx, &tr);
    lnv_gpu_wait_idle(dev);
    lnv_render2d_destroy(r2d);
    lnv_gpu_device_destroy(dev);
    lnv_context_destroy(gpu_ctx);
}

static void test_g2d_assets_pak_integration(void)
{
    LnvGpuBackend backends[5];
    uint32_t i, nb = g2d_collect_backends_(backends);
    if (nb == 0u) {
        test_g2d_assets_pak_integration_be_(LNV_GPU_BACKEND_AUTO);
        return;
    }
    for (i = 0u; i < nb; ++i) test_g2d_assets_pak_integration_be_(backends[i]);
}

/* ==== 8. Optional 2D SFX Pool (LNV_HAS_AUDIO, Offline Deterministic Verification) ======== */

#if defined(LNV_HAS_AUDIO)
static void g2d_sfx_on_audio_event_(LnvAudioOutput *output, const LnvAudioEvent *ev, void *user)
{
    uint64_t *underruns = (uint64_t *)user;
    LNV_UNUSED(output);
    if (ev != NULL && ev->kind == LNV_AUDIO_EVENT_UNDERRUN && underruns != NULL) {
        (*underruns)++;
    }
}
#endif

static void test_g2d_sfx_pool(void)
{
#if defined(LNV_HAS_AUDIO)
    LnvTrackingAllocator tr;
    LnvContext *ctx = g2d_make_ctx_(&tr);
    LnvAudioEngineDesc ed = lnv_audio_engine_desc_default();
    LnvAudioOutputDesc od = lnv_audio_output_desc_default();
    LnvAudioEngine *eng = NULL;
    LnvAudioOutput *out = NULL;
    LnvG2dSfxPool *pool = NULL;
    LnvG2dSfx sfx_s16 = {0u}, sfx_f32 = {0u};
    int16_t mono_s16[256];
    float stereo_f32[512];
    float mixed[512 * 2];
    LnvAudioSpec sp1, sp2;
    LnvAllocStats s0, s1;
    uint32_t i;
    float peak = 0.0f;
    uint64_t underrun_events = 0u;

    LNV_REQUIRE(ctx != NULL);
    ed.flags = LNV_AUDIO_ENGINE_OFFLINE;
    LNV_CHECK_OK(lnv_audio_engine_create(ctx, &ed, &eng));
    od.mode = LNV_AUDIO_MODE_STANDARD;
    od.on_event = g2d_sfx_on_audio_event_;
    od.user = &underrun_events;
    LNV_CHECK_OK(lnv_audio_output_open(eng, &od, &out));
    LNV_CHECK_OK(lnv_g2d_sfx_pool_create(ctx, out, 8u, &pool));

    for (i = 0u; i < 256u; ++i) {
        mono_s16[i] = (int16_t)(16000.0f * sinf((float)i * 0.25f));
        stereo_f32[i * 2u] = 0.5f * sinf((float)i * 0.15f);
        stereo_f32[i * 2u + 1u] = 0.5f * sinf((float)i * 0.15f);
    }

    sp1.format = LNV_AUDIO_FMT_S16;
    sp1.sample_rate = 48000u;
    sp1.channels = 1u;
    sp1.valid_bits = 16u;
    LNV_CHECK_OK(lnv_g2d_sfx_load_pcm(pool, &sp1, mono_s16, 256u, &sfx_s16));

    sp2.format = LNV_AUDIO_FMT_F32;
    sp2.sample_rate = 24000u; /* triggers load-time resample to 48000 */
    sp2.channels = 2u;
    sp2.valid_bits = 32u;
    LNV_CHECK_OK(lnv_g2d_sfx_load_pcm(pool, &sp2, stereo_f32, 256u, &sfx_f32));

    /* Steady-state zero allocation across 24 plays (including voice stealing > 8 voices) */
    lnv_tracking_allocator_stats(&tr, &s0);
    for (i = 0u; i < 24u; ++i) {
        float pan = -1.0f + 2.0f * ((float)(i % 5u) / 4.0f);
        LNV_CHECK_OK(lnv_g2d_sfx_play(pool, (i & 1u) ? sfx_f32 : sfx_s16, 0.75f, pan));
    }
    lnv_tracking_allocator_stats(&tr, &s1);
    LNV_CHECK_EQ_U64(s1.total_count, s0.total_count);

    /* Render offline well past the 256-frame clip length (4 x 512 frames):
     * one-shot voices must reach ENDED cleanly with 0 underrun events (KI-057). */
    for (i = 0u; i < 4u; ++i) {
        uint32_t j;
        LNV_CHECK_OK(lnv_audio_output_render_offline(out, mixed, 512u));
        if (i == 0u) {
            for (j = 0u; j < 512u * 2u; ++j) {
                if (fabsf(mixed[j]) > peak) peak = fabsf(mixed[j]);
            }
        }
        (void)lnv_audio_output_poll(out);
    }
    LNV_CHECK(peak > 0.05f);
    LNV_CHECK_EQ_U64(underrun_events, 0u);

    /* Playing again after all voices reached ENDED must still work with 0 alloc & 0 underruns. */
    LNV_CHECK_OK(lnv_g2d_sfx_play(pool, sfx_s16, 0.5f, 0.0f));
    LNV_CHECK_OK(lnv_audio_output_render_offline(out, mixed, 512u));
    (void)lnv_audio_output_poll(out);
    LNV_CHECK_EQ_U64(underrun_events, 0u);

    lnv_g2d_sfx_destroy(pool, sfx_s16);
    lnv_g2d_sfx_destroy(pool, sfx_f32);
    lnv_g2d_sfx_pool_destroy(pool);
    lnv_audio_output_close(out);
    lnv_audio_engine_destroy(eng);
    g2d_destroy_ctx_(ctx, &tr);
#endif
}

/* T5-QA-01 (Gemini [14] g2d_sfx.c:92,262-269): clips of up to 30 s were accepted, but each voice's
 * ring holds 500 ms and lnv_g2d_sfx_play writes the clip once, then marks end of stream: longer
 * clips were cut off silently. An accepted clip must play in full; a longer one is refused. */
static uint32_t g2d_sfx_audible_frames_(LnvAudioOutput *out, uint32_t max_frames)
{
    static float buf[1024u * 2u];
    uint32_t done = 0u, audible = 0u;
    while (done < max_frames) {
        uint32_t j;
        if (lnv_audio_output_render_offline(out, buf, 1024u) != LNV_OK) break;
        for (j = 0u; j < 1024u; ++j) {
            if (fabsf(buf[j * 2u]) > 0.05f) ++audible;
        }
        (void)lnv_audio_output_poll(out);
        done += 1024u;
    }
    return audible;
}

static void test_g2d_sfx_clip_length(void)
{
#if defined(LNV_HAS_AUDIO)
    LnvTrackingAllocator tr;
    LnvContext *ctx = g2d_make_ctx_(&tr);
    LnvAudioEngineDesc ed = lnv_audio_engine_desc_default();
    LnvAudioOutputDesc od = lnv_audio_output_desc_default();
    LnvAudioChainInfo ci;
    LnvAudioEngine *eng = NULL;
    LnvAudioOutput *out = NULL;
    LnvG2dSfxPool *pool = NULL;
    LnvG2dSfx sfx = {0u};
    LnvAudioSpec sp;
    float *pcm;
    uint32_t rate, i, frames;
    LnvResult r;

    LNV_REQUIRE(ctx != NULL);
    ed.flags = LNV_AUDIO_ENGINE_OFFLINE;
    LNV_CHECK_OK(lnv_audio_engine_create(ctx, &ed, &eng));
    od.mode = LNV_AUDIO_MODE_STANDARD;
    LNV_CHECK_OK(lnv_audio_output_open(eng, &od, &out));
    LNV_CHECK_OK(lnv_g2d_sfx_pool_create(ctx, out, 2u, &pool));
    memset(&ci, 0, sizeof(ci));
    LNV_CHECK_OK(lnv_audio_output_chain_info(out, &ci));
    rate = ci.device_spec.sample_rate != 0u ? ci.device_spec.sample_rate : 48000u;

    /* A 2 s constant-level mono clip at the output rate. */
    pcm = (float *)malloc((size_t)rate * 2u * sizeof(float));
    LNV_REQUIRE(pcm != NULL);
    for (i = 0u; i < rate * 2u; ++i) pcm[i] = 0.5f;
    sp.format = LNV_AUDIO_FMT_F32;
    sp.sample_rate = rate;
    sp.channels = 1u;
    sp.valid_bits = 32u;

    /* The longest clip a voice can hold (500 ms) is accepted and plays in full. */
    frames = rate / 2u;
    LNV_CHECK_OK(lnv_g2d_sfx_load_pcm(pool, &sp, pcm, frames, &sfx));
    LNV_CHECK_OK(lnv_g2d_sfx_play(pool, sfx, 1.0f, 0.0f));
    LNV_CHECK_EQ_U64(g2d_sfx_audible_frames_(out, frames + 4096u), frames);
    lnv_g2d_sfx_destroy(pool, sfx);

    /* A 2 s clip: refused, or else it must play in full (it used to stop after 500 ms). */
    frames = rate * 2u;
    r = lnv_g2d_sfx_load_pcm(pool, &sp, pcm, frames, &sfx);
    if (r == LNV_OK) {
        LNV_CHECK_OK(lnv_g2d_sfx_play(pool, sfx, 1.0f, 0.0f));
        LNV_CHECK_EQ_U64(g2d_sfx_audible_frames_(out, frames + 4096u), frames);
        lnv_g2d_sfx_destroy(pool, sfx);
    } else {
        LNV_CHECK_EQ_INT(r, LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK_EQ_U64(sfx.id, 0u);
    }
    /* Resampling counts too: 0.5 s at a quarter of the rate becomes 2 s at the output rate. */
    sp.sample_rate = rate / 4u;
    r = lnv_g2d_sfx_load_pcm(pool, &sp, pcm, rate / 2u, &sfx);
    if (r == LNV_OK) {
        LNV_CHECK_OK(lnv_g2d_sfx_play(pool, sfx, 1.0f, 0.0f));
        LNV_CHECK_EQ_U64(g2d_sfx_audible_frames_(out, rate * 2u + 4096u), rate * 2u);
        lnv_g2d_sfx_destroy(pool, sfx);
    } else {
        LNV_CHECK_EQ_INT(r, LNV_ERR_LIMIT_EXCEEDED);
    }

    free(pcm);
    lnv_g2d_sfx_pool_destroy(pool);
    lnv_audio_output_close(out);
    lnv_audio_engine_destroy(eng);
    g2d_destroy_ctx_(ctx, &tr);
#endif
}

LNV_TEST_SUITE(game2d) = {
    {"game2d.loop", test_g2d_loop},
    {"game2d.input", test_g2d_input},
    {"game2d.camera", test_g2d_camera},
    {"game2d.collision_and_grid", test_g2d_collision_and_grid},
    {"game2d.grid_create_limits", test_g2d_grid_create_limits},
    {"game2d.grid_upsert_oom", test_g2d_grid_upsert_oom},
    {"game2d.grid_nonfinite", test_g2d_grid_nonfinite},
    {"game2d.render_and_zero_alloc", test_g2d_render_and_zero_alloc},
    {"game2d.assets", test_g2d_assets},
    {"game2d.assets_refcounts", test_g2d_assets_refcounts},
    {"game2d.atlas_oom", test_g2d_atlas_oom},
    {"game2d.atlas_grid_coords", test_g2d_atlas_grid_coords},
    {"game2d.emitter_nonfinite", test_g2d_emitter_nonfinite},
    {"game2d.assets_pak", test_g2d_assets_pak_integration},
    {"game2d.sfx_pool", test_g2d_sfx_pool},
    {"game2d.sfx_clip_length", test_g2d_sfx_clip_length},
};
LNV_TEST_SUITE_COUNT(game2d);
