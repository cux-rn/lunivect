/*
 * Lunivect UI tests - ParticleView widget (T6-FX-08, RFC-0051 §3 & §5).
 * SPDX-License-Identifier: MIT
 */
#include "ui_internal.h"
#include "lnv_test.h"
#include "lunivect/render2d_particles.h"

#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* ---- GPU render helper (matches test_ui_animated_image.c) ----------------------------------- */

enum { PV_RT_W = 128, PV_RT_H = 128, PV_RT_PITCH = 512 };

typedef struct PvGpuFixture_ {
    LnvTrackingAllocator track;
    LnvContext *ctx;
    LnvGpuDevice *dev;
    LnvRender2D *r2d;
    LnvUi *ui;
    LnvGpuTexture tex;
    LnvGpuBuffer rb;
    uint8_t *px;
    int64_t now_ns;
} PvGpuFixture_;

static bool pv_gpu_open_(PvGpuFixture_ *f)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvGpuTextureDesc td;
    LnvGpuBufferDesc bd;

    memset(f, 0, sizeof(*f));
    f->now_ns = 1000LL * LNV_NS_PER_MS;
    if (lnv_tracking_allocator_init(&f->track, NULL) != LNV_OK) return false;
    cd.allocator = &f->track.iface;
    if (lnv_context_create(&cd, &f->ctx) != LNV_OK) return false;
#if defined(LNV_GPU_HAS_D3D11)
    dd.backend = LNV_GPU_BACKEND_D3D11;
    dd.flags = LNV_GPU_DEVICE_SOFTWARE;
#elif defined(LNV_GPU_HAS_VULKAN)
    dd.backend = LNV_GPU_BACKEND_VULKAN;
    dd.flags = LNV_GPU_DEVICE_SOFTWARE;
#elif defined(LNV_GPU_HAS_METAL)
    dd.backend = LNV_GPU_BACKEND_METAL;
#else
    lnv_context_destroy(f->ctx);
    lnv_tracking_allocator_destroy(&f->track);
    return false;
#endif
    if (lnv_gpu_device_create(f->ctx, &dd, &f->dev) != LNV_OK) {
        lnv_context_destroy(f->ctx);
        lnv_tracking_allocator_destroy(&f->track);
        return false;
    }
    if (lnv_render2d_create(f->dev, NULL, &f->r2d) != LNV_OK) {
        lnv_gpu_device_destroy(f->dev);
        lnv_context_destroy(f->ctx);
        lnv_tracking_allocator_destroy(&f->track);
        return false;
    }
    ud.render2d = f->r2d;
    if (lnv_ui_create(f->ctx, &ud, &f->ui) != LNV_OK) {
        lnv_render2d_destroy(f->r2d);
        lnv_gpu_device_destroy(f->dev);
        lnv_context_destroy(f->ctx);
        lnv_tracking_allocator_destroy(&f->track);
        return false;
    }
    {
        LnvValue bg = lnv_value_brush(lnv_paint_solid(lnv_color8(0u, 0u, 0u, 255u)));
        (void)lnv_node_set(f->ui, lnv_ui_root(f->ui), LNV_PROP_BACKGROUND, &bg);
    }
    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.width = PV_RT_W;
    td.height = PV_RT_H;
    td.mip_levels = 1u;
    td.sample_count = 1u;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = (uint64_t)PV_RT_PITCH * PV_RT_H;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    if (lnv_gpu_texture_create(f->dev, &td, NULL, &f->tex) != LNV_OK ||
        lnv_gpu_buffer_create(f->dev, &bd, NULL, &f->rb) != LNV_OK) {
        return false;
    }
    f->px = (uint8_t *)calloc(PV_RT_PITCH, PV_RT_H);
    return f->px != NULL;
}

static void pv_gpu_step_(PvGpuFixture_ *f, int64_t step_ms, bool do_draw)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    f->now_ns += step_ms * LNV_NS_PER_MS;
    fi.width = (float)PV_RT_W;
    fi.height = (float)PV_RT_H;
    fi.time_ns = f->now_ns;
    LNV_CHECK_OK(lnv_ui_begin_frame(f->ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(f->ui));
    if (!do_draw) return;
    {
        LnvRender2DTarget rt;
        LnvCanvas *canvas = NULL;
        LnvGpuCommandBuffer *cmd = NULL;
        LnvGpuTextureRegion reg;
        LNV_REQUIRE(lnv_gpu_begin_frame(f->dev, NULL) == LNV_OK);
        memset(&rt, 0, sizeof(rt));
        rt.size = (uint32_t)sizeof(rt);
        rt.texture = f->tex;
        rt.load = LNV_GPU_LOAD_CLEAR;
        rt.clear_color = lnv_color8(0u, 0u, 0u, 255u);
        rt.content_scale = 1.0f;
        rt.time_ns = f->now_ns;
        LNV_REQUIRE(lnv_render2d_begin(f->r2d, &rt, &canvas) == LNV_OK);
        LNV_CHECK_OK(lnv_ui_draw(f->ui, canvas));
        LNV_CHECK_OK(lnv_render2d_end(f->r2d, canvas, NULL));
        memset(&reg, 0, sizeof(reg));
        reg.width = PV_RT_W;
        reg.height = PV_RT_H;
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f->dev, &cmd) == LNV_OK);
        lnv_gpu_cmd_copy_texture_to_buffer(cmd, f->tex, &reg, f->rb, 0u, PV_RT_PITCH);
        LNV_REQUIRE(lnv_gpu_submit(f->dev, cmd) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_end_frame(f->dev) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_wait_idle(f->dev) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_buffer_read(f->dev, f->rb, 0u, f->px, (uint64_t)PV_RT_PITCH * PV_RT_H) == LNV_OK);
    }
}

static LnvColor8 pv_gpu_px_(const PvGpuFixture_ *f, uint32_t x, uint32_t y)
{
    const uint8_t *p = f->px + (size_t)y * PV_RT_PITCH + (size_t)x * 4u;
    return lnv_color8(p[0], p[1], p[2], p[3]);
}

static void pv_gpu_close_(PvGpuFixture_ *f)
{
    LnvAllocStats st;
    free(f->px);
    if (f->rb.id != 0u) lnv_gpu_buffer_destroy(f->dev, f->rb);
    if (f->tex.id != 0u) lnv_gpu_texture_destroy(f->dev, f->tex);
    if (f->ui != NULL) lnv_ui_destroy(f->ui);
    if (f->r2d != NULL) lnv_render2d_destroy(f->r2d);
    if (f->dev != NULL) lnv_gpu_device_destroy(f->dev);
    if (f->ctx != NULL) lnv_context_destroy(f->ctx);
    lnv_tracking_allocator_stats(&f->track, &st);
    LNV_CHECK_EQ_U64(st.live_bytes, 0u);
    lnv_tracking_allocator_destroy(&f->track);
}

/* ---- 1. Registration, defaults, hit-test pass-through, decorative semantics ----------------- */
static void test_pv_register_defaults_hittest_semantics(void)
{
    LnvTrackingAllocator track;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode stack = {0u}, btn = {0u}, pv = {0u};
    LnvValue v;
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    LnvAllocStats st;

    LNV_REQUIRE(lnv_tracking_allocator_init(&track, NULL) == LNV_OK);
    cd.allocator = &track.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);

    /* Not in LNV_WIDGETS_PRO; standalone registration works and refuses duplicates. */
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_PRO));
    LNV_CHECK_EQ_INT(lnv_node_create(ui, LNV_WIDGET_PARTICLE_VIEW, &pv), LNV_ERR_NOT_FOUND);
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC));
    LNV_CHECK_OK(lnv_ui_register_widget_particle_view(ui));
    LNV_CHECK_EQ_INT(lnv_ui_register_widget_particle_view(ui), LNV_ERR_ALREADY_EXISTS);

    /* Stack with Button underneath and ParticleView overlay on top. */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_STACK, &stack) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &btn) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PARTICLE_VIEW, &pv) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_string(ui, btn, LNV_PROP_TEXT, "Click"));
    LNV_CHECK_OK(lnv_node_set_length(ui, btn, LNV_PROP_WIDTH, lnv_length_dp(100.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, btn, LNV_PROP_HEIGHT, lnv_length_dp(40.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, pv, LNV_PROP_WIDTH, lnv_length_dp(100.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, pv, LNV_PROP_HEIGHT, lnv_length_dp(40.0f)));
    LNV_CHECK_OK(lnv_node_append(ui, stack, btn));
    LNV_CHECK_OK(lnv_node_append(ui, stack, pv));
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), stack));

    /* Defaults: hitTestVisible = false, playing = true, playbackSpeed = 1.0. */
    LNV_CHECK_OK(lnv_node_get(ui, pv, LNV_PROP_HIT_TEST_VISIBLE, &v));
    LNV_CHECK(v.type == LNV_VALUE_BOOL && v.u.b == false);
    LNV_CHECK_OK(lnv_node_get(ui, pv, LNV_PROP_PLAYING, &v));
    LNV_CHECK(v.type == LNV_VALUE_BOOL && v.u.b == true);
    LNV_CHECK_OK(lnv_node_get(ui, pv, LNV_PROP_PLAYBACK_SPEED, &v));
    LNV_CHECK(v.type == LNV_VALUE_FLOAT && fabsf(v.u.f - 1.0f) < 1e-6f);

    /* ParticleView overlay does NOT block hit testing on Button below it. */
    fi.width = 200.0f;
    fi.height = 100.0f;
    fi.time_ns = 1000LL * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
    {
        LnvNode hit = lnv_ui_hit_test(ui, lnv_vec2(20.0f, 20.0f));
        LNV_CHECK_EQ_U64(hit.id, btn.id);
    }

    /* Decorative: screen reader semantic tree skips ParticleView. */
    {
        LnvNode kids[8];
        uint32_t n = lnv_ui_semantic_children(ui, lnv_ui_root(ui), kids, 8u), i;
        for (i = 0u; i < n; ++i) {
            LNV_CHECK(kids[i].id != pv.id);
        }
    }

    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_stats(&track, &st);
    LNV_CHECK_EQ_U64(st.live_bytes, 0u);
    lnv_tracking_allocator_destroy(&track);
}

/* ---- 2. Ownership (take=true/false), failure keeps ownership, UI destroy -------------------- */
static void test_pv_ownership_and_errors(void)
{
    LnvTrackingAllocator track;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode pv = {0u}, btn = {0u};
    LnvParticleStyle ps = lnv_particle_style_default();
    LnvParticles *p1 = NULL, *p2 = NULL, *p3 = NULL;
    LnvAllocStats st;

    LNV_REQUIRE(lnv_tracking_allocator_init(&track, NULL) == LNV_OK);
    cd.allocator = &track.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_BASIC));
    LNV_CHECK_OK(lnv_ui_register_widget_particle_view(ui));
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PARTICLE_VIEW, &pv) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &btn) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), pv));
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), btn));

    LNV_REQUIRE(lnv_particles_create(ctx, 16u, 1u, &ps, &p1) == LNV_OK);
    LNV_REQUIRE(lnv_particles_create(ctx, 16u, 2u, &ps, &p2) == LNV_OK);
    LNV_REQUIRE(lnv_particles_create(ctx, 16u, 3u, &ps, &p3) == LNV_OK);

    /* Burst without attached particles fails with precondition. */
    LNV_CHECK_EQ_INT(lnv_particle_view_burst(ui, pv, lnv_vec2(0.0f, 0.0f), 4u), LNV_ERR_PRECONDITION);

    /* Error on wrong widget class keeps p1 owned by caller even with take = true. */
    LNV_CHECK_EQ_INT(lnv_particle_view_set(ui, btn, p1, true), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_U64(lnv_particles_burst(p1, lnv_vec2(0.0f, 0.0f), 2u), 2u); /* still alive */

    /* Attach p1 with take = false -> replacing with p2 (take = true) must NOT destroy p1. */
    LNV_CHECK_OK(lnv_particle_view_set(ui, pv, p1, false));
    LNV_CHECK(lnv_particle_view_particles(ui, pv) == p1);
    LNV_CHECK_OK(lnv_particle_view_set(ui, pv, p2, true));
    LNV_CHECK(lnv_particle_view_particles(ui, pv) == p2);
    LNV_CHECK_EQ_U64(lnv_particles_count(p1), 2u); /* p1 still valid */

    /* Re-setting same pointer p2 must NOT double-destroy it. */
    LNV_CHECK_OK(lnv_particle_view_set(ui, pv, p2, true));
    LNV_CHECK(lnv_particle_view_particles(ui, pv) == p2);

    /* Replacing p2 (owned) with p3 (owned) destroys p2; UI destroy destroys p3. */
    LNV_CHECK_OK(lnv_particle_view_set(ui, pv, p3, true));
    LNV_CHECK(lnv_particle_view_particles(ui, pv) == p3);

    /* Bad burst coords rejected. */
    LNV_CHECK_EQ_INT(lnv_particle_view_burst(ui, pv, lnv_vec2(strtof("NAN", NULL), 0.0f), 2u), LNV_ERR_INVALID_ARGUMENT);

    /* Destroying UI cleans up owned p3 without leaks; caller frees unowned p1. */
    lnv_ui_destroy(ui);
    lnv_particles_destroy(p1);
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_stats(&track, &st);
    LNV_CHECK_EQ_U64(st.live_bytes, 0u);
    lnv_tracking_allocator_destroy(&track);
}

/* ---- 3. at_rest -> needs_frame false, hidden 10s -> 1 step, onFinish once, invalidate ------- */
static void pv_on_finish_count_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    (*(int *)user)++;
}

static void test_pv_rest_hidden_and_finish(void)
{
    PvGpuFixture_ f;
    LnvNode pv = {0u};
    LnvParticleStyle ps = lnv_particle_style_default();
    LnvParticles *p = NULL;
    int finishes = 0, i;
    int64_t deadline = 0;

    if (!pv_gpu_open_(&f)) return;
    LNV_CHECK_OK(lnv_ui_register_widget_particle_view(f.ui));
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PARTICLE_VIEW, &pv) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, pv, LNV_PROP_WIDTH, lnv_length_dp(100.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, pv, LNV_PROP_HEIGHT, lnv_length_dp(100.0f)));
    LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), pv));
    LNV_CHECK_OK(lnv_node_on(f.ui, pv, LNV_UI_EVENT_FINISH, 0u, pv_on_finish_count_, &finishes, NULL));

    ps.life_min = ps.life_max = 0.25f;
    ps.speed_min = ps.speed_max = 0.0f;
    ps.size_min = ps.size_max = 16.0f;
    ps.colors[0] = lnv_color8(255u, 80u, 40u, 255u);
    LNV_REQUIRE(lnv_particles_create(f.ctx, 16u, 1u, &ps, &p) == LNV_OK);
    LNV_CHECK_OK(lnv_particle_view_set(f.ui, pv, p, true));

    /* At rest initially: after one update+draw, needs_frame is false and deadline is INT64_MAX. */
    pv_gpu_step_(&f, 16, true);
    LNV_CHECK(!lnv_ui_needs_frame(f.ui, &deadline));
    LNV_CHECK(deadline == INT64_MAX);
    LNV_CHECK_EQ_INT(finishes, 0);

    /* Burst wakes view, draws visible pixels, runs until expiry, fires onFinish ONCE, then sleeps. */
    LNV_CHECK_OK(lnv_particle_view_burst(f.ui, pv, lnv_vec2(40.0f, 40.0f), 1u));
    LNV_CHECK(lnv_ui_needs_frame(f.ui, &deadline));
    pv_gpu_step_(&f, 16, true); /* drawn at t0 -> pixel visible */
    LNV_CHECK(pv_gpu_px_(&f, 40u, 40u).r > 200u);
    LNV_CHECK(lnv_ui_needs_frame(f.ui, &deadline));

    for (i = 0; i < 10; ++i) pv_gpu_step_(&f, 50, true);
    LNV_CHECK_EQ_U64(lnv_particles_count(p), 0u);
    LNV_CHECK_EQ_INT(finishes, 1);
    /* One more frame draws empty and stops asking for frames; onFinish stays 1. */
    pv_gpu_step_(&f, 16, true);
    LNV_CHECK(!lnv_ui_needs_frame(f.ui, &deadline));
    LNV_CHECK_EQ_INT(finishes, 1);

    /* Hidden for 10 seconds -> does NOT advance while hidden, and at most 100 ms on reappear! */
    ps.life_min = ps.life_max = 0.5f;
    LNV_CHECK_OK(lnv_particles_set_style(p, &ps));
    LNV_CHECK_OK(lnv_particle_view_burst(f.ui, pv, lnv_vec2(40.0f, 40.0f), 1u));
    pv_gpu_step_(&f, 16, true); /* visible frame 0 */
    pv_gpu_step_(&f, 16, true); /* advances 16ms */
    LNV_CHECK_EQ_U64(lnv_particles_count(p), 1u);

    /* Hide via visibility = collapsed and jump 10 seconds! */
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, pv, LNV_PROP_VISIBILITY, LNV_PROP_VISIBILITY_COLLAPSED));
    pv_gpu_step_(&f, 16, true);
    LNV_CHECK(!lnv_ui_needs_frame(f.ui, &deadline));
    pv_gpu_step_(&f, 10000, true); /* 10 seconds pass while hidden */
    LNV_CHECK_EQ_U64(lnv_particles_count(p), 1u); /* did NOT expire! */

    /* Show again: only 1 small step (<= 100 ms), particle is STILL alive! */
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, pv, LNV_PROP_VISIBILITY, LNV_PROP_VISIBILITY_VISIBLE));
    pv_gpu_step_(&f, 16, true);
    pv_gpu_step_(&f, 16, true);
    LNV_CHECK_EQ_U64(lnv_particles_count(p), 1u);

    /* Direct burst + lnv_node_invalidate_render wakes view from rest. */
    for (i = 0; i < 15; ++i) pv_gpu_step_(&f, 50, true);
    LNV_CHECK(lnv_particles_at_rest(p));
    pv_gpu_step_(&f, 16, true);
    LNV_CHECK(!lnv_ui_needs_frame(f.ui, &deadline));
    LNV_CHECK_EQ_U64(lnv_particles_burst(p, lnv_vec2(40.0f, 40.0f), 1u), 1u);
    lnv_node_invalidate_render(f.ui, pv);
    LNV_CHECK(lnv_ui_needs_frame(f.ui, &deadline));
    pv_gpu_step_(&f, 16, true);
    LNV_CHECK(lnv_ui_needs_frame(f.ui, &deadline));

    pv_gpu_close_(&f);
}

/* ---- 4. onFinish re-entrancy: destroy self, swap pool, burst again -------------------------- */
typedef struct PvFinishHook_ {
    int action; /* 0=destroy, 1=swap, 2=reburst */
    int count;
    LnvNode node;
    LnvParticles *swap_p;
} PvFinishHook_;

static void pv_finish_hook_cb_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    PvFinishHook_ *h = (PvFinishHook_ *)user;
    LNV_UNUSED(ev);
    h->count++;
    if (h->action == 0) {
        lnv_node_destroy(ui, h->node);
    } else if (h->action == 1 && h->swap_p != NULL) {
        LnvParticles *sp = h->swap_p;
        h->swap_p = NULL;
        LNV_CHECK_OK(lnv_particle_view_set(ui, h->node, sp, true));
    } else if (h->action == 2 && h->count == 1) {
        LNV_CHECK_OK(lnv_particle_view_burst(ui, h->node, lnv_vec2(10.0f, 10.0f), 1u));
    }
}

static void test_pv_finish_reentrancy(void)
{
    int mode;
    for (mode = 0; mode < 3; ++mode) {
        PvGpuFixture_ f;
        LnvNode pv = {0u};
        LnvParticleStyle ps = lnv_particle_style_default();
        LnvParticles *p = NULL;
        PvFinishHook_ hk;
        int i;

        if (!pv_gpu_open_(&f)) return;
        LNV_CHECK_OK(lnv_ui_register_widget_particle_view(f.ui));
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PARTICLE_VIEW, &pv) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_length(f.ui, pv, LNV_PROP_WIDTH, lnv_length_dp(64.0f)));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, pv, LNV_PROP_HEIGHT, lnv_length_dp(64.0f)));
        LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), pv));

        ps.life_min = ps.life_max = 0.1f;
        LNV_REQUIRE(lnv_particles_create(f.ctx, 8u, 1u, &ps, &p) == LNV_OK);
        LNV_CHECK_OK(lnv_particle_view_set(f.ui, pv, p, true));

        memset(&hk, 0, sizeof(hk));
        hk.action = mode;
        hk.node = pv;
        if (mode == 1) {
            LNV_REQUIRE(lnv_particles_create(f.ctx, 8u, 2u, &ps, &hk.swap_p) == LNV_OK);
        }
        LNV_CHECK_OK(lnv_node_on(f.ui, pv, LNV_UI_EVENT_FINISH, 0u, pv_finish_hook_cb_, &hk, NULL));

        LNV_CHECK_OK(lnv_particle_view_burst(f.ui, pv, lnv_vec2(20.0f, 20.0f), 1u));
        for (i = 0; i < 12; ++i) pv_gpu_step_(&f, 40, true);

        if (mode == 0) {
            LNV_CHECK_EQ_INT(hk.count, 1);
            LNV_CHECK(!lnv_node_is_valid(f.ui, pv));
        } else if (mode == 1) {
            LNV_CHECK_EQ_INT(hk.count, 1);
            LNV_CHECK(hk.swap_p == NULL);
            LNV_CHECK(lnv_particle_view_particles(f.ui, pv) != NULL);
            LNV_CHECK(lnv_particle_view_particles(f.ui, pv) != p);
        } else {
            LNV_CHECK_EQ_INT(hk.count, 2);
        }
        pv_gpu_close_(&f);
    }
}

/* ---- 5. Reduced motion: no draw, no time advance, burst fires onFinish on next update -------- */
static void test_pv_reduced_motion(void)
{
    PvGpuFixture_ f;
    LnvNode pv = {0u};
    LnvParticleStyle ps = lnv_particle_style_default();
    LnvParticles *p = NULL;
    int finishes = 0;
    int64_t deadline = 0;

    if (!pv_gpu_open_(&f)) return;
    lnv_anim_driver_set_reduced_motion(f.ui->anim_driver, true);
    LNV_CHECK_OK(lnv_ui_register_widget_particle_view(f.ui));

    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PARTICLE_VIEW, &pv) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, pv, LNV_PROP_WIDTH, lnv_length_dp(100.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, pv, LNV_PROP_HEIGHT, lnv_length_dp(100.0f)));
    LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), pv));
    LNV_CHECK_OK(lnv_node_on(f.ui, pv, LNV_UI_EVENT_FINISH, 0u, pv_on_finish_count_, &finishes, NULL));

    ps.size_min = ps.size_max = 20.0f;
    ps.colors[0] = lnv_color8(255u, 255u, 255u, 255u);
    LNV_REQUIRE(lnv_particles_create(f.ctx, 8u, 1u, &ps, &p) == LNV_OK);
    LNV_CHECK_OK(lnv_particle_view_set(f.ui, pv, p, true));

    LNV_CHECK_OK(lnv_particle_view_burst(f.ui, pv, lnv_vec2(40.0f, 40.0f), 4u));
    LNV_CHECK_EQ_INT(finishes, 0);
    pv_gpu_step_(&f, 16, true);
    /* Next update fires onFinish once, nothing drawn, and needs_frame becomes false. */
    LNV_CHECK_EQ_INT(finishes, 1);
    LNV_CHECK_EQ_U64(pv_gpu_px_(&f, 40u, 40u).r, 0u);
    LNV_CHECK(!lnv_ui_needs_frame(f.ui, &deadline));

    /* With homes under reduced motion: particles snap straight home and ARE drawn without advancing time. */
    {
        LnvParticleHome h = {{60.0f, 60.0f}, {40u, 220u, 80u, 255u}};
        ps.home_time = 1.0f;
        LNV_CHECK_OK(lnv_particles_set_style(p, &ps));
        LNV_CHECK_OK(lnv_particles_set_homes(p, &h, 1u));
        lnv_particles_kick(p, lnv_vec2(0.0f, 0.0f), 500.0f);
        lnv_particles_advance(p, 100LL * LNV_NS_PER_MS); /* move away from (60, 60) */
        lnv_node_invalidate_render(f.ui, pv);
        pv_gpu_step_(&f, 16, true);
        LNV_CHECK(pv_gpu_px_(&f, 60u, 60u).g > 180u); /* snapped directly home and drawn! */
        pv_gpu_step_(&f, 16, true);                   /* and the one who waits hears that it is over */
        LNV_CHECK_EQ_INT(finishes, 2);
        LNV_CHECK(!lnv_ui_needs_frame(f.ui, &deadline));
    }

    pv_gpu_close_(&f);
}

/* ---- 6. onFinish comes whenever something has moved and now does not, and only then ----------- */
static void test_pv_finish_in_every_way(void)
{
    PvGpuFixture_ f;
    LnvNode pv = {0u};
    LnvParticleStyle ps = lnv_particle_style_default();
    LnvParticles *p = NULL;
    LnvParticleHome h[2] = {{{20.0f, 20.0f}, {255u, 0u, 0u, 255u}}, {{90.0f, 90.0f}, {0u, 255u, 0u, 255u}}};
    int finishes = 0, i;
    int64_t deadline = 0;

    if (!pv_gpu_open_(&f)) return;
    LNV_CHECK_OK(lnv_ui_register_widget_particle_view(f.ui));
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PARTICLE_VIEW, &pv) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, pv, LNV_PROP_WIDTH, lnv_length_dp(100.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, pv, LNV_PROP_HEIGHT, lnv_length_dp(100.0f)));
    LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), pv));
    LNV_CHECK_OK(lnv_node_on(f.ui, pv, LNV_UI_EVENT_FINISH, 0u, pv_on_finish_count_, &finishes, NULL));
    ps.home_time = 0.2f;
    ps.size_min = ps.size_max = 8.0f;
    LNV_REQUIRE(lnv_particles_create(f.ctx, 8u, 1u, &ps, &p) == LNV_OK);
    LNV_CHECK_OK(lnv_particle_view_set(f.ui, pv, p, true));

    /* The application takes them all away. */
    LNV_CHECK_OK(lnv_particle_view_burst(f.ui, pv, lnv_vec2(40.0f, 40.0f), 3u));
    for (i = 0; i < 3; ++i) pv_gpu_step_(&f, 16, true);
    lnv_particles_clear(p);
    for (i = 0; i < 3; ++i) pv_gpu_step_(&f, 16, true);
    LNV_CHECK_EQ_INT(finishes, 1);

    /* The user turns motion off while they fly. */
    LNV_CHECK_OK(lnv_particle_view_burst(f.ui, pv, lnv_vec2(40.0f, 40.0f), 3u));
    for (i = 0; i < 3; ++i) pv_gpu_step_(&f, 16, true);
    lnv_anim_driver_set_reduced_motion(f.ui->anim_driver, true);
    LNV_CHECK(lnv_ui_needs_frame(f.ui, &deadline));
    for (i = 0; i < 3; ++i) pv_gpu_step_(&f, 16, true);
    LNV_CHECK_EQ_INT(finishes, 2);
    LNV_CHECK_EQ_U64(lnv_particles_count(p), 0u);
    LNV_CHECK(!lnv_ui_needs_frame(f.ui, &deadline));

    /* One text becomes another: at once, and the one who waits for it hears that. */
    LNV_CHECK_OK(lnv_particles_set_homes(p, &h[0], 1u));
    lnv_node_invalidate_render(f.ui, pv);
    for (i = 0; i < 3; ++i) pv_gpu_step_(&f, 16, true);
    LNV_CHECK_EQ_INT(finishes, 2);   /* they were at home already */
    LNV_CHECK_OK(lnv_particles_set_homes(p, &h[1], 1u));
    lnv_node_invalidate_render(f.ui, pv);
    for (i = 0; i < 3; ++i) pv_gpu_step_(&f, 16, true);
    LNV_CHECK_EQ_INT(finishes, 3);
    LNV_CHECK(pv_gpu_px_(&f, 90u, 90u).g > 200u && pv_gpu_px_(&f, 20u, 20u).r < 20u);
    LNV_CHECK(!lnv_ui_needs_frame(f.ui, &deadline));

    /* Snow never ends: nothing is seen of it, no frames are needed for it, and nobody hears that it is over. */
    LNV_CHECK_OK(lnv_particles_set_homes(p, NULL, 0u));
    ps.rate = 100.0f;
    LNV_CHECK_OK(lnv_particles_set_style(p, &ps));
    lnv_node_invalidate_render(f.ui, pv);
    for (i = 0; i < 3; ++i) pv_gpu_step_(&f, 16, true);
    LNV_CHECK(!lnv_ui_needs_frame(f.ui, &deadline));
    LNV_CHECK_EQ_U64(lnv_particles_count(p), 0u);
    lnv_anim_driver_set_reduced_motion(f.ui->anim_driver, false);
    for (i = 0; i < 10; ++i) {
        LNV_CHECK(lnv_ui_needs_frame(f.ui, &deadline));
        pv_gpu_step_(&f, 16, true);
    }
    LNV_CHECK(lnv_particles_count(p) > 2u);
    lnv_anim_driver_set_reduced_motion(f.ui->anim_driver, true);
    for (i = 0; i < 4; ++i) pv_gpu_step_(&f, 16, true);
    LNV_CHECK(!lnv_ui_needs_frame(f.ui, &deadline));
    LNV_CHECK_EQ_INT(finishes, 3);

    /* It is paused; a burst then waits as well. */
    lnv_anim_driver_set_reduced_motion(f.ui->anim_driver, false);
    ps.rate = 0.0f;
    LNV_CHECK_OK(lnv_particles_set_style(p, &ps));
    lnv_particles_clear(p);
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, pv, LNV_PROP_PLAYING, false));
    LNV_CHECK_OK(lnv_particle_view_burst(f.ui, pv, lnv_vec2(40.0f, 40.0f), 3u));
    for (i = 0; i < 30; ++i) pv_gpu_step_(&f, 50, true);
    LNV_CHECK_EQ_U64(lnv_particles_count(p), 3u);
    LNV_CHECK(!lnv_ui_needs_frame(f.ui, &deadline));
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, pv, LNV_PROP_PLAYING, true));
    for (i = 0; i < 30; ++i) pv_gpu_step_(&f, 50, true);
    LNV_CHECK_EQ_INT(finishes, 4);
    LNV_CHECK(!lnv_ui_needs_frame(f.ui, &deadline));
    pv_gpu_close_(&f);
}

/* ---- 8. How fast, and that nothing goes on beyond the edge of the window ------------------------ */
static void test_pv_speed_and_out_of_sight(void)
{
    PvGpuFixture_ f;
    LnvNode pv = {0u};
    LnvParticleStyle ps = lnv_particle_style_default();
    LnvParticles *p = NULL;
    LnvValue margin = lnv_value_thickness(lnv_thickness(0.0f, 300.0f, 0.0f, 0.0f));
    int finishes = 0, i;
    uint32_t count;
    if (!pv_gpu_open_(&f)) return;
    LNV_CHECK_OK(lnv_ui_register_widget_particle_view(f.ui));
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PARTICLE_VIEW, &pv) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, pv, LNV_PROP_HEIGHT, lnv_length_dp(50.0f)));
    LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), pv));
    LNV_CHECK_OK(lnv_node_on(f.ui, pv, LNV_UI_EVENT_FINISH, 0u, pv_on_finish_count_, &finishes, NULL));
    ps.life_min = ps.life_max = 0.5f;
    LNV_REQUIRE(lnv_particles_create(f.ctx, 64u, 1u, &ps, &p) == LNV_OK);
    LNV_CHECK_OK(lnv_particle_view_set(f.ui, pv, p, true));
    LNV_CHECK_OK(lnv_node_set_float(f.ui, pv, LNV_PROP_PLAYBACK_SPEED, 4.0f));
    LNV_CHECK_OK(lnv_particle_view_burst(f.ui, pv, lnv_vec2(10.0f, 10.0f), 1u));
    for (i = 0; i < 7; ++i) pv_gpu_step_(&f, 16, true);
    LNV_CHECK_EQ_INT(finishes, 0);
    for (i = 0; i < 4; ++i) pv_gpu_step_(&f, 16, true);   /* 0.64 seconds for the particle */
    LNV_CHECK_EQ_INT(finishes, 1);

    ps.rate = 100.0f;
    LNV_CHECK_OK(lnv_particles_set_style(p, &ps));
    LNV_CHECK_OK(lnv_node_set(f.ui, pv, LNV_PROP_MARGIN, &margin));
    for (i = 0; i < 3; ++i) pv_gpu_step_(&f, 16, true);
    LNV_CHECK(!lnv_ui_needs_frame(f.ui, NULL));
    count = lnv_particles_count(p);
    pv_gpu_step_(&f, 90, true);
    LNV_CHECK_EQ_U64(lnv_particles_count(p), count);
    margin = lnv_value_thickness(lnv_thickness(0.0f, 0.0f, 0.0f, 0.0f));
    LNV_CHECK_OK(lnv_node_set(f.ui, pv, LNV_PROP_MARGIN, &margin));
    for (i = 0; i < 3; ++i) pv_gpu_step_(&f, 16, true);
    LNV_CHECK(lnv_ui_needs_frame(f.ui, NULL) && lnv_particles_count(p) > count);
    pv_gpu_close_(&f);
}

/* ---- 7. A panel fades out: with the particles of the view, but without those of the application --- */
static void test_pv_leaves(void)
{
    int own;
    for (own = 0; own < 2; ++own) {
        PvGpuFixture_ f;
        LnvNode panel = {0u}, pv = {0u};
        LnvParticleStyle ps = lnv_particle_style_default();
        LnvParticles *p = NULL;
        LnvValue fade = lnv_value_flags(1u), black = lnv_value_brush(lnv_paint_solid(lnv_color8(0u, 0u, 0u, 255u)));
        int i;
        if (!pv_gpu_open_(&f)) return;
        LNV_CHECK_OK(lnv_ui_register_builtin_widgets(f.ui, LNV_WIDGETS_BASIC));
        LNV_CHECK_OK(lnv_ui_register_widget_particle_view(f.ui));
        LNV_CHECK_OK(lnv_ui_enable_motion(f.ui));
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &panel) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PARTICLE_VIEW, &pv) == LNV_OK);
        LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), panel));
        LNV_CHECK_OK(lnv_node_append(f.ui, panel, pv));
        LNV_CHECK_OK(lnv_node_set(f.ui, panel, LNV_PROP_EXIT_MOTION, &fade));
        LNV_CHECK_OK(lnv_node_set(f.ui, panel, LNV_PROP_BACKGROUND, &black));
        ps.speed_min = ps.speed_max = 0.0f;
        ps.size_min = ps.size_max = 20.0f;
        ps.life_min = ps.life_max = 9.0f;
        LNV_REQUIRE(lnv_particles_create(f.ctx, 4u, 1u, &ps, &p) == LNV_OK);
        LNV_CHECK_OK(lnv_particle_view_set(f.ui, pv, p, own != 0));
        LNV_CHECK_OK(lnv_particle_view_burst(f.ui, pv, lnv_vec2(40.0f, 40.0f), 1u));
        for (i = 0; i < 3; ++i) pv_gpu_step_(&f, 16, true);
        LNV_CHECK(pv_gpu_px_(&f, 40u, 40u).r > 200u);
        lnv_node_destroy(f.ui, panel);
        pv_gpu_step_(&f, 1, true);
        LNV_CHECK((pv_gpu_px_(&f, 40u, 40u).r > 100u) == (own != 0));   /* nothing looks at `p` any more */
        if (own == 0) lnv_particles_destroy(p);
        for (i = 0; i < 40; ++i) pv_gpu_step_(&f, 16, true);
        LNV_CHECK(pv_gpu_px_(&f, 40u, 40u).r < 5u);
        LNV_CHECK(!lnv_ui_needs_frame(f.ui, NULL));
        pv_gpu_close_(&f);
    }
}

LNV_TEST_SUITE(ui_particles) = {
    {"ui.particles.leaves", test_pv_leaves},
    {"ui.particles.speed_and_out_of_sight", test_pv_speed_and_out_of_sight},
    {"ui.particles.finish_in_every_way", test_pv_finish_in_every_way},
    {"ui.particles.register_defaults_hittest_semantics", test_pv_register_defaults_hittest_semantics},
    {"ui.particles.ownership_and_errors", test_pv_ownership_and_errors},
    {"ui.particles.rest_hidden_and_finish", test_pv_rest_hidden_and_finish},
    {"ui.particles.finish_reentrancy", test_pv_finish_reentrancy},
    {"ui.particles.reduced_motion", test_pv_reduced_motion},
};
LNV_TEST_SUITE_COUNT(ui_particles);
