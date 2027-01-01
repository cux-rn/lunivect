/*
 * Lunivect UI tests - AnimatedImage widget & image_ui.h bridge (T6-FX-11, RFC-0049 §4, §8).
 * SPDX-License-Identifier: MIT
 */
#include "ui_internal.h"
#include "ui_gpu.h"
#include "lnv_test.h"
#if defined(LNV_TEST_HAS_IMAGE)
#  include "lunivect/image_ui.h"
#endif

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* ---- Fake frame source for deterministic clock, skip, dirty, and re-entrancy tests ---------- */

enum { AI_W = 16, AI_H = 16 };

typedef struct AiFakeSource_ {
    uint8_t frames[3][AI_W * AI_H * 4];
    int64_t durations[3];
    uint32_t dirty_x[3], dirty_y[3], dirty_w[3], dirty_h[3];
    uint32_t frame_count;
    uint32_t cursor;
    uint32_t next_calls;
    uint32_t release_calls;
    /* Optional re-entrancy hook fired on a specific `next` call count. */
    uint32_t hook_at_call;
    LnvUi *hook_ui;
    LnvNode hook_node;
    int hook_action; /* 0=none, 1=swap to hook_swap, 2=destroy node, 3=turn it off */
    LnvUiFrames hook_swap;
} AiFakeSource_;

static void ai_fill_rgba_(uint8_t *buf, uint32_t x0, uint32_t y0, uint32_t w, uint32_t h, LnvColor8 c)
{
    uint32_t y, x;
    for (y = y0; y < y0 + h; ++y) {
        for (x = x0; x < x0 + w; ++x) {
            size_t o = ((size_t)y * AI_W + x) * 4u;
            buf[o] = c.r; buf[o + 1u] = c.g; buf[o + 2u] = c.b; buf[o + 3u] = c.a;
        }
    }
}

static void ai_fake_init_(AiFakeSource_ *s)
{
    memset(s, 0, sizeof(*s));
    s->frame_count = 3u;
    /* Frame 0: full red. */
    ai_fill_rgba_(s->frames[0], 0u, 0u, AI_W, AI_H, lnv_color8(230u, 30u, 30u, 255u));
    s->durations[0] = 100LL * LNV_NS_PER_MS;
    s->dirty_x[0] = 0u; s->dirty_y[0] = 0u; s->dirty_w[0] = AI_W; s->dirty_h[0] = AI_H;
    /* Frame 1: red with a green center square (dirty sub-rect only). */
    memcpy(s->frames[1], s->frames[0], sizeof(s->frames[0]));
    ai_fill_rgba_(s->frames[1], 4u, 4u, 8u, 8u, lnv_color8(30u, 220u, 40u, 255u));
    s->durations[1] = 100LL * LNV_NS_PER_MS;
    s->dirty_x[1] = 4u; s->dirty_y[1] = 4u; s->dirty_w[1] = 8u; s->dirty_h[1] = 8u;
    /* Frame 2: full blue. */
    ai_fill_rgba_(s->frames[2], 0u, 0u, AI_W, AI_H, lnv_color8(30u, 60u, 235u, 255u));
    s->durations[2] = 100LL * LNV_NS_PER_MS;
    s->dirty_x[2] = 0u; s->dirty_y[2] = 0u; s->dirty_w[2] = AI_W; s->dirty_h[2] = AI_H;
}

static LnvResult ai_fake_next_(void *user, bool restart, LnvUiFrame *out)
{
    AiFakeSource_ *s = (AiFakeSource_ *)user;
    uint32_t idx;
    s->next_calls++;
    if (s->hook_action != 0 && s->next_calls == s->hook_at_call) {
        int act = s->hook_action;
        LnvUi *ui = s->hook_ui;
        LnvNode node = s->hook_node;
        LnvUiFrames sw = s->hook_swap;
        s->hook_action = 0;
        if (act == 1) {
            (void)lnv_animated_image_set_frames(ui, node, &sw);
        } else if (act == 2) {
            lnv_node_destroy(ui, node);
        } else if (act == 3) {
            LNV_CHECK_OK(lnv_node_set_bool(ui, node, LNV_PROP_PLAYING, false));
        }
    }
    if (restart) s->cursor = 0u;
    if (s->cursor >= s->frame_count) return LNV_ERR_NOT_FOUND;
    idx = s->cursor++;
    out->pixels = s->frames[idx];
    out->row_pitch = AI_W * 4u;
    out->duration_ns = s->durations[idx];
    out->dirty_x = s->dirty_x[idx];
    out->dirty_y = s->dirty_y[idx];
    out->dirty_width = s->dirty_w[idx];
    out->dirty_height = s->dirty_h[idx];
    return LNV_OK;
}

static void ai_fake_release_(void *user)
{
    AiFakeSource_ *s = (AiFakeSource_ *)user;
    s->release_calls++;
}

static LnvUiFrames ai_make_frames_(AiFakeSource_ *s, uint32_t loop_count)
{
    LnvUiFrames f;
    f.size = (uint32_t)sizeof(f);
    f.user = s;
    f.width = AI_W;
    f.height = AI_H;
    f.loop_count = loop_count;
    f.next = ai_fake_next_;
    f.release = ai_fake_release_;
    return f;
}

static void ai_on_finish_count_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LNV_UNUSED(ui); LNV_UNUSED(ev);
    (*(int *)user)++;
}

static void ai_on_finish_destroy_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    (*(int *)user)++;
    lnv_node_destroy(ui, ev->target);
}

/* ---- Software GPU helper for pixel, scroll-clip, and device-lost tests ---------------------- */

enum { AI_RT_W = 64, AI_RT_H = 64, AI_RT_PITCH = 256 };

typedef struct AiGpuFixture_ {
    LnvContext *ctx;
    LnvGpuDevice *dev;
    LnvRender2D *r2d;
    LnvUi *ui;
    LnvGpuTexture tex;
    LnvGpuBuffer rb;
    uint8_t *px;
    int64_t now_ns;
} AiGpuFixture_;

static void ai_gpu_open_(AiGpuFixture_ *f)
{
    LnvGpuDeviceDesc gd = ui_test_gpu_desc();
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvGpuTextureDesc td;
    LnvGpuBufferDesc bd;
    LnvValue bg;

    memset(f, 0, sizeof(*f));
    LNV_REQUIRE(lnv_context_create(NULL, &f->ctx) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_device_create(f->ctx, &gd, &f->dev) == LNV_OK);
    LNV_REQUIRE(lnv_render2d_create(f->dev, NULL, &f->r2d) == LNV_OK);
    ud.render2d = f->r2d;
    LNV_REQUIRE(lnv_ui_create(f->ctx, &ud, &f->ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(f->ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_widget_animated_image(f->ui) == LNV_OK);

    bg = lnv_value_brush(lnv_paint_solid(lnv_color8(0u, 0u, 0u, 255u)));
    LNV_CHECK_OK(lnv_node_set(f->ui, lnv_ui_root(f->ui), LNV_PROP_BACKGROUND, &bg));

    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.width = AI_RT_W; td.height = AI_RT_H;
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    LNV_REQUIRE(lnv_gpu_texture_create(f->dev, &td, NULL, &f->tex) == LNV_OK);

    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = (uint64_t)AI_RT_PITCH * AI_RT_H;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    LNV_REQUIRE(lnv_gpu_buffer_create(f->dev, &bd, NULL, &f->rb) == LNV_OK);

    f->px = (uint8_t *)malloc((size_t)AI_RT_PITCH * AI_RT_H);
    LNV_REQUIRE(f->px != NULL);
}

static void ai_gpu_draw_(AiGpuFixture_ *f, int64_t step_ms)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    LnvRender2DTarget rt;
    LnvCanvas *canvas = NULL;
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuTextureRegion reg;

    f->now_ns += step_ms * LNV_NS_PER_MS;
    fi.width = (float)AI_RT_W;
    fi.height = (float)AI_RT_H;
    fi.time_ns = f->now_ns;
    LNV_CHECK_OK(lnv_ui_begin_frame(f->ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(f->ui));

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
    reg.width = AI_RT_W; reg.height = AI_RT_H;
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f->dev, &cmd) == LNV_OK);
    lnv_gpu_cmd_copy_texture_to_buffer(cmd, f->tex, &reg, f->rb, 0u, AI_RT_PITCH);
    LNV_REQUIRE(lnv_gpu_submit(f->dev, cmd) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_end_frame(f->dev) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_wait_idle(f->dev) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_buffer_read(f->dev, f->rb, 0u, f->px, (uint64_t)AI_RT_PITCH * AI_RT_H) == LNV_OK);
}

static LnvColor8 ai_gpu_px_(const AiGpuFixture_ *f, uint32_t x, uint32_t y)
{
    const uint8_t *p = f->px + (size_t)y * AI_RT_PITCH + (size_t)x * 4u;
    return lnv_color8(p[0], p[1], p[2], p[3]);
}

static void ai_gpu_close_(AiGpuFixture_ *f)
{
    free(f->px);
    lnv_gpu_buffer_destroy(f->dev, f->rb);
    lnv_gpu_texture_destroy(f->dev, f->tex);
    lnv_ui_destroy(f->ui);
    lnv_render2d_destroy(f->r2d);
    lnv_gpu_device_destroy(f->dev);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(f->ctx), 0u);
    lnv_context_destroy(f->ctx);
}

/* ---- Tests ---------------------------------------------------------------------------------- */

static void test_register_defaults_and_limits(void)
{
    LnvTrackingAllocator track;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode node = {0u};
    LnvValue v;
    LnvSemanticInfo si;
    AiFakeSource_ src;
    LnvUiFrames fr;
    LnvAllocStats st;

    LNV_REQUIRE(lnv_tracking_allocator_init(&track, NULL) == LNV_OK);
    cd.allocator = &track.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);

    /* Not included in LNV_WIDGETS_PRO; must be registered standalone. */
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_PRO));
    LNV_CHECK_EQ_INT(lnv_node_create(ui, LNV_WIDGET_ANIMATED_IMAGE, &node), LNV_ERR_NOT_FOUND);

    /* Standalone registration auto-registers Image and refuses duplicates. */
    LNV_CHECK_OK(lnv_ui_register_widget_animated_image(ui));
    LNV_CHECK_EQ_INT(lnv_ui_register_widget_animated_image(ui), LNV_ERR_ALREADY_EXISTS);

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ANIMATED_IMAGE, &node) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), node));

    /* Defaults: playing = true, playbackSpeed = 1.0, role = image. */
    LNV_CHECK_OK(lnv_node_get(ui, node, LNV_PROP_PLAYING, &v));
    LNV_CHECK(v.type == LNV_VALUE_BOOL && v.u.b == true);
    LNV_CHECK_OK(lnv_node_get(ui, node, LNV_PROP_PLAYBACK_SPEED, &v));
    LNV_CHECK(v.type == LNV_VALUE_FLOAT && fabsf(v.u.f - 1.0f) < 1e-6f);
    {
        LnvSemanticId sid;
        sid.node = node;
        sid.sub_id = 0u;
        sid.reserved = 0u;
        memset(&si, 0, sizeof(si));
        si.size = (uint32_t)sizeof(si);
        LNV_CHECK_OK(lnv_ui_semantic_info(ui, sid, &si));
        LNV_CHECK_EQ_INT((int)si.base.role, (int)LNV_ROLE_IMAGE);
    }

    /* Dimensions > LNV_GPU_TEXTURE_SIZE_LIMIT return LNV_ERR_LIMIT_EXCEEDED without calling release. */
    ai_fake_init_(&src);
    fr = ai_make_frames_(&src, 0u);
    fr.width = LNV_GPU_TEXTURE_SIZE_LIMIT + 1u;
    LNV_CHECK_EQ_INT(lnv_animated_image_set_frames(ui, node, &fr), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK_EQ_U64(src.release_calls, 0u);

    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_stats(&track, &st);
    LNV_CHECK_EQ_U64(st.live_bytes, 0u);
    lnv_tracking_allocator_destroy(&track);
}

static void test_clock_skip_loops_and_finish(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode node = {0u};
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    AiFakeSource_ src;
    LnvUiFrames fr;
    int64_t t_ns = 1000LL * LNV_NS_PER_MS, deadline = 0;
    int finish_count = 0;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_widget_animated_image(ui) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ANIMATED_IMAGE, &node) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), node));
    LNV_CHECK_OK(lnv_node_on(ui, node, LNV_UI_EVENT_FINISH, 0u, ai_on_finish_count_, &finish_count, NULL));

    ai_fake_init_(&src);
    fr = ai_make_frames_(&src, 2u); /* 2 loops x 3 frames = 6 frames total */
    LNV_REQUIRE(lnv_animated_image_set_frames(ui, node, &fr) == LNV_OK);
    LNV_CHECK_EQ_U64(src.next_calls, 1u); /* frame 0 fetched immediately */

    /* First frame starts the timer: deadline = t0 + 100 ms, needs_frame == false. */
    fi.width = 100.0f; fi.height = 100.0f; fi.time_ns = t_ns;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
    deadline = 0;
    LNV_CHECK(!lnv_ui_needs_frame(ui, &deadline));
    LNV_CHECK(deadline == t_ns + 100LL * LNV_NS_PER_MS);
    LNV_CHECK_EQ_U64(src.next_calls, 1u);

    /* +50 ms: not due yet. */
    t_ns += 50LL * LNV_NS_PER_MS;
    fi.time_ns = t_ns;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
    LNV_CHECK_EQ_U64(src.next_calls, 1u);

    /* +50 ms (total 100 ms): advances to frame 1, next deadline = t + 100 ms. */
    t_ns += 50LL * LNV_NS_PER_MS;
    fi.time_ns = t_ns;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
    LNV_CHECK_EQ_U64(src.next_calls, 2u);
    LNV_CHECK(!lnv_ui_needs_frame(ui, &deadline));
    LNV_CHECK(deadline == t_ns + 100LL * LNV_NS_PER_MS);

    /* playbackSpeed = 2.0 -> 100 ms frame becomes 50 ms. */
    LNV_CHECK_OK(lnv_node_set_float(ui, node, LNV_PROP_PLAYBACK_SPEED, 2.0f));
    t_ns += 50LL * LNV_NS_PER_MS;
    fi.time_ns = t_ns;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
    LNV_CHECK_EQ_U64(src.next_calls, 3u); /* frame 2 (last of loop 1) */

    /* Pause with playing = false -> no deadline requested, frame stays fixed even after +500 ms. */
    LNV_CHECK_OK(lnv_node_set_bool(ui, node, LNV_PROP_PLAYING, false));
    t_ns += 500LL * LNV_NS_PER_MS;
    fi.time_ns = t_ns;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
    deadline = 0;
    LNV_CHECK(!lnv_ui_needs_frame(ui, &deadline));
    LNV_CHECK(deadline == INT64_MAX);
    LNV_CHECK_EQ_U64(src.next_calls, 3u);

    /* Resume at 1x speed and finish loop 2 -> fires onFinish once and stops. */
    LNV_CHECK_OK(lnv_node_set_float(ui, node, LNV_PROP_PLAYBACK_SPEED, 1.0f));
    LNV_CHECK_OK(lnv_node_set_bool(ui, node, LNV_PROP_PLAYING, true));
    fi.time_ns = t_ns;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
    /* Loop 2: frame 0 (restart), frame 1, frame 2, then finish. */
    {
        int step;
        for (step = 0; step < 5; ++step) {
            t_ns += 100LL * LNV_NS_PER_MS;
            fi.time_ns = t_ns;
            LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
            LNV_CHECK_OK(lnv_ui_update(ui));
        }
    }
    LNV_CHECK_EQ_INT(finish_count, 1);
    deadline = 0;
    LNV_CHECK(!lnv_ui_needs_frame(ui, &deadline));
    LNV_CHECK(deadline == INT64_MAX);

    /* Lag / frame-skip cap: infinite animation jumping +1000 ms decodes at most 4 frames in one
     * update and schedules the next deadline from `now` (does not accelerate to catch up). */
    {
        AiFakeSource_ src2;
        uint32_t before;
        ai_fake_init_(&src2);
        fr = ai_make_frames_(&src2, 0u);
        LNV_REQUIRE(lnv_animated_image_set_frames(ui, node, &fr) == LNV_OK);
        LNV_CHECK_EQ_U64(src.release_calls, 1u);
        fi.time_ns = t_ns;
        LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
        LNV_CHECK_OK(lnv_ui_update(ui));
        before = src2.next_calls;
        t_ns += 1000LL * LNV_NS_PER_MS;
        fi.time_ns = t_ns;
        LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
        LNV_CHECK_OK(lnv_ui_update(ui));
        /* At most 4 frames decoded (at most 1 extra restart call per loop wrap). */
        LNV_CHECK(src2.next_calls - before >= 4u && src2.next_calls - before <= 6u);
        LNV_CHECK(!lnv_ui_needs_frame(ui, &deadline));
        LNV_CHECK(deadline == t_ns + 100LL * LNV_NS_PER_MS);
        lnv_ui_destroy(ui);
        LNV_CHECK_EQ_U64(src2.release_calls, 1u);
    }
    lnv_context_destroy(ctx);
}

static void test_gpu_visibility_reduced_motion_and_device_lost(void)
{
    AiGpuFixture_ f;
    LnvNode sa = {0u}, col = {0u}, spacer = {0u}, node = {0u};
    AiFakeSource_ src;
    LnvUiFrames fr;
    LnvColor8 c_edge, c_mid;
    int64_t deadline = 0;

    ai_gpu_open_(&f);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_SCROLL_VIEW, &sa) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_COLUMN, &col) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &spacer) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_ANIMATED_IMAGE, &node) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, sa, LNV_PROP_WIDTH, lnv_length_dp(64.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, sa, LNV_PROP_HEIGHT, lnv_length_dp(64.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, spacer, LNV_PROP_WIDTH, lnv_length_dp(16.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, spacer, LNV_PROP_HEIGHT, lnv_length_dp(200.0f)));
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, node, LNV_PROP_H_ALIGN, LNV_PROP_H_ALIGN_START));
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, node, LNV_PROP_V_ALIGN, LNV_PROP_V_ALIGN_START));
    LNV_CHECK_OK(lnv_node_append(f.ui, col, node));
    LNV_CHECK_OK(lnv_node_append(f.ui, col, spacer));
    LNV_CHECK_OK(lnv_node_append(f.ui, sa, col));
    LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), sa));

    ai_fake_init_(&src);
    fr = ai_make_frames_(&src, 0u);
    LNV_REQUIRE(lnv_animated_image_set_frames(f.ui, node, &fr) == LNV_OK);

    /* Frame 0: full red. */
    ai_gpu_draw_(&f, 16);
    c_edge = ai_gpu_px_(&f, 1u, 1u);
    c_mid = ai_gpu_px_(&f, 8u, 8u);
    LNV_CHECK(c_edge.r > 200u && c_edge.g < 50u && c_mid.r > 200u && c_mid.g < 50u);

    /* +100 ms -> Frame 1: red border, green center (partial dirty sub-rect upload). */
    ai_gpu_draw_(&f, 100);
    c_edge = ai_gpu_px_(&f, 1u, 1u);
    c_mid = ai_gpu_px_(&f, 8u, 8u);
    LNV_CHECK(c_edge.r > 200u && c_edge.g < 50u);
    LNV_CHECK(c_mid.g > 200u && c_mid.r < 50u);

    /* +100 ms -> Frame 2: full blue. */
    ai_gpu_draw_(&f, 100);
    c_mid = ai_gpu_px_(&f, 8u, 8u);
    LNV_CHECK(c_mid.b > 200u && c_mid.r < 50u && c_mid.g < 80u);

    /* Hidden pauses playback and clears deadline. */
    {
        uint32_t calls_before = src.next_calls;
        LNV_CHECK_OK(lnv_node_set_enum(f.ui, node, LNV_PROP_VISIBILITY, LNV_PROP_VISIBILITY_HIDDEN));
        ai_gpu_draw_(&f, 200);
        deadline = 0;
        LNV_CHECK(!lnv_ui_needs_frame(f.ui, &deadline));
        LNV_CHECK(deadline == INT64_MAX);
        LNV_CHECK_EQ_U64(src.next_calls, calls_before);
        LNV_CHECK_OK(lnv_node_set_enum(f.ui, node, LNV_PROP_VISIBILITY, LNV_PROP_VISIBILITY_VISIBLE));
        ai_gpu_draw_(&f, 16);
    }

    /* Scrolled completely out of ScrollView viewport pauses playback; scrolling back resumes. */
    {
        uint32_t calls_before;
        LNV_CHECK_OK(lnv_scroll_view_scroll_to(f.ui, sa, lnv_vec2(0.0f, 150.0f), false));
        ai_gpu_draw_(&f, 120); /* not drawn -> pauses */
        calls_before = src.next_calls;
        ai_gpu_draw_(&f, 250);
        LNV_CHECK_EQ_U64(src.next_calls, calls_before);
        LNV_CHECK_OK(lnv_scroll_view_scroll_to(f.ui, sa, lnv_vec2(0.0f, 0.0f), false));
        ai_gpu_draw_(&f, 16);
        ai_gpu_draw_(&f, 120);
        LNV_CHECK(src.next_calls > calls_before);
    }

    /* Reduced motion stops on frame 0; setting playing false -> true overrides it. */
    lnv_anim_driver_set_reduced_motion(f.ui->anim_driver, true);
    ai_fake_init_(&src);
    fr = ai_make_frames_(&src, 0u);
    LNV_REQUIRE(lnv_animated_image_set_frames(f.ui, node, &fr) == LNV_OK);
    ai_gpu_draw_(&f, 16);
    ai_gpu_draw_(&f, 300);
    LNV_CHECK_EQ_U64(src.next_calls, 1u);
    c_mid = ai_gpu_px_(&f, 8u, 8u);
    LNV_CHECK(c_mid.r > 200u && c_mid.g < 50u); /* stayed on frame 0 (red) */

    LNV_CHECK_OK(lnv_node_set_bool(f.ui, node, LNV_PROP_PLAYING, false));
    ai_gpu_draw_(&f, 16);
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, node, LNV_PROP_PLAYING, true));
    ai_gpu_draw_(&f, 16);
    ai_gpu_draw_(&f, 110);
    LNV_CHECK(src.next_calls >= 2u); /* now playing despite reduced motion */
    c_mid = ai_gpu_px_(&f, 8u, 8u);
    LNV_CHECK(c_mid.g > 200u && c_mid.r < 50u); /* frame 1 (green) */
    lnv_anim_driver_set_reduced_motion(f.ui->anim_driver, false);

    /* Device lost + recovery: pause on current frame (green center), lose & recover GPU device.
     * Draw 1 detects generation change, gives the texture all of the last frame, and marks UI dirty so the
     * next frame flushes and renders the preserved green center + red border. */
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, node, LNV_PROP_PLAYING, false));
    ai_gpu_draw_(&f, 16);
    (void)lnv_gpu_device_simulate_loss(f.dev);
    LNV_REQUIRE(lnv_gpu_device_recover(f.dev) == LNV_OK);
    ai_gpu_draw_(&f, 16);
    LNV_CHECK(lnv_ui_needs_frame(f.ui, NULL));
    ai_gpu_draw_(&f, 16);
    c_edge = ai_gpu_px_(&f, 1u, 1u);
    c_mid = ai_gpu_px_(&f, 8u, 8u);
    LNV_CHECK(c_edge.r > 200u && c_edge.g < 50u);
    LNV_CHECK(c_mid.g > 200u && c_mid.r < 50u);

    ai_gpu_close_(&f);
}

static void test_reentrancy_release_and_bridge(void)
{
    LnvTrackingAllocator track;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode node = {0u};
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    AiFakeSource_ s1, s2;
    LnvUiFrames f1, f2;
    int64_t t_ns = 100LL * LNV_NS_PER_MS;
    LnvAllocStats st;

    LNV_REQUIRE(lnv_tracking_allocator_init(&track, NULL) == LNV_OK);
    cd.allocator = &track.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_widget_animated_image(ui) == LNV_OK);

    /* 1. Swap frames inside `next` callback: old source released once, new source takes over cleanly. */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ANIMATED_IMAGE, &node) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), node));
    ai_fake_init_(&s1);
    ai_fake_init_(&s2);
    f2 = ai_make_frames_(&s2, 0u);
    s1.hook_at_call = 2u;
    s1.hook_ui = ui;
    s1.hook_node = node;
    s1.hook_action = 1;
    s1.hook_swap = f2;
    f1 = ai_make_frames_(&s1, 0u);
    LNV_REQUIRE(lnv_animated_image_set_frames(ui, node, &f1) == LNV_OK);
    fi.width = 64.0f; fi.height = 64.0f; fi.time_ns = t_ns;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
    t_ns += 120LL * LNV_NS_PER_MS;
    fi.time_ns = t_ns;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
    LNV_CHECK_EQ_U64(s1.release_calls, 1u);
    LNV_CHECK_EQ_U64(s2.next_calls, 1u);
    LNV_CHECK_EQ_U64(s2.release_calls, 0u);

    /* Clear with NULL releases s2 exactly once. */
    LNV_CHECK_OK(lnv_animated_image_set_frames(ui, node, NULL));
    LNV_CHECK_EQ_U64(s2.release_calls, 1u);

    /* 2. Destroy node inside `next` callback: released exactly once, no UAF. */
    ai_fake_init_(&s1);
    s1.hook_at_call = 2u;
    s1.hook_ui = ui;
    s1.hook_node = node;
    s1.hook_action = 2;
    f1 = ai_make_frames_(&s1, 0u);
    LNV_REQUIRE(lnv_animated_image_set_frames(ui, node, &f1) == LNV_OK);
    fi.time_ns = t_ns;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
    t_ns += 120LL * LNV_NS_PER_MS;
    fi.time_ns = t_ns;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
    LNV_CHECK_EQ_U64(s1.release_calls, 1u);

    /* 3. Destroy node inside `onFinish` callback. */
    {
        int fin = 0;
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ANIMATED_IMAGE, &node) == LNV_OK);
        LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), node));
        LNV_CHECK_OK(lnv_node_on(ui, node, LNV_UI_EVENT_FINISH, 0u, ai_on_finish_destroy_, &fin, NULL));
        ai_fake_init_(&s1);
        s1.frame_count = 1u;
        f1 = ai_make_frames_(&s1, 1u);
        LNV_REQUIRE(lnv_animated_image_set_frames(ui, node, &f1) == LNV_OK);
        fi.time_ns = t_ns;
        LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
        LNV_CHECK_OK(lnv_ui_update(ui));
        t_ns += 120LL * LNV_NS_PER_MS;
        fi.time_ns = t_ns;
        LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
        LNV_CHECK_OK(lnv_ui_update(ui));
        LNV_CHECK_EQ_INT(fin, 1);
        LNV_CHECK_EQ_U64(s1.release_calls, 1u);
    }

#if defined(LNV_TEST_HAS_IMAGE)
    /* 4. Header-only bridge `lunivect/image_ui.h`: lnv_animated_image_set takes ownership of LnvImageAnimation. */
    {
        /* Minimal valid 2x2 2-frame GIF89a (red -> green, 50 ms each, 1 play). */
        static const uint8_t k_tiny_gif[] = {
            0x47, 0x49, 0x46, 0x38, 0x39, 0x61, 0x02, 0x00, 0x02, 0x00, 0x81, 0x00, 0x00, 0xFF, 0x00, 0x00,
            0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x21, 0xFF, 0x0B, 0x4E, 0x45, 0x54, 0x53,
            0x43, 0x41, 0x50, 0x45, 0x32, 0x2E, 0x30, 0x03, 0x01, 0x01, 0x00, 0x00, 0x21, 0xF9, 0x04, 0x00,
            0x05, 0x00, 0x00, 0x00, 0x2C, 0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x02, 0x00, 0x00, 0x08, 0x06,
            0x00, 0x01, 0x08, 0x04, 0x10, 0x10, 0x00, 0x21, 0xF9, 0x04, 0x01, 0x05, 0x00, 0x01, 0x00, 0x2C,
            0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x02, 0x00, 0x81, 0x00, 0xFF, 0x00, 0x00, 0x00, 0x00, 0x00,
            0x00, 0x00, 0x00, 0x00, 0x00, 0x08, 0x06, 0x00, 0x01, 0x08, 0x04, 0x10, 0x10, 0x00, 0x3B
        };
        const LnvImageCodec *c_gif = lnv_image_codec_gif();
        LnvImageAnimationDesc ad = lnv_image_animation_desc_default();
        LnvImageAnimation *anim = NULL;

        ad.codecs = &c_gif;
        ad.codec_count = 1u;
        LNV_REQUIRE(lnv_image_animation_create(ctx, k_tiny_gif, sizeof(k_tiny_gif), &ad, &anim) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ANIMATED_IMAGE, &node) == LNV_OK);
        LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), node));
        lnv_node_destroy(ui, node);
        LNV_CHECK_EQ_INT(lnv_animated_image_set(ui, node, anim), LNV_ERR_STALE_HANDLE); /* it still belongs to the caller */
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ANIMATED_IMAGE, &node) == LNV_OK);
        LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), node));
        LNV_REQUIRE(lnv_animated_image_set(ui, node, anim) == LNV_OK);
        LNV_CHECK_OK(lnv_animated_image_set(ui, node, anim)); /* the same again */
        fi.time_ns = t_ns;
        LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
        LNV_CHECK_OK(lnv_ui_update(ui));
        lnv_node_destroy(ui, node); /* must destroy `anim` cleanly */
    }
#endif

    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_stats(&track, &st);
    LNV_CHECK_EQ_U64(st.live_bytes, 0u);
    lnv_tracking_allocator_destroy(&track);
}

/* ---- Clock, errors, the same source again ------------------------------------------------------ */

typedef struct AiClock_ {
    LnvContext *ctx;
    LnvUi *ui;
    LnvNode node;
    int64_t now_ms;
    int finished;
} AiClock_;

static void ai_clock_open_(AiClock_ *c)
{
    memset(c, 0, sizeof(*c));
    LNV_REQUIRE(lnv_context_create(NULL, &c->ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(c->ctx, NULL, &c->ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_widget_animated_image(c->ui) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(c->ui, LNV_WIDGET_ANIMATED_IMAGE, &c->node) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(c->ui, lnv_ui_root(c->ui), c->node));
    LNV_CHECK_OK(lnv_node_on(c->ui, c->node, LNV_UI_EVENT_FINISH, 0u, ai_on_finish_count_, &c->finished, NULL));
    c->now_ms = 5000;
}

/* What the UI waits for afterwards, in ms from then on; -1: nothing. */
static int ai_clock_step_(AiClock_ *c, int ms)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    int64_t deadline = 0;
    c->now_ms += ms;
    fi.width = fi.height = 64.0f;
    fi.time_ns = c->now_ms * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_ui_begin_frame(c->ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(c->ui));
    LNV_CHECK(!lnv_ui_needs_frame(c->ui, &deadline));
    return deadline == INT64_MAX ? -1 : (int)(deadline / LNV_NS_PER_MS - c->now_ms);
}

static LnvResult ai_bad_next_(void *user, bool restart, LnvUiFrame *out)   /* the third frame cannot be read */
{
    AiFakeSource_ *s = (AiFakeSource_ *)user;
    if (!restart && s->cursor == 2u) {
        s->next_calls++;
        return LNV_ERR_INVALID_DATA;
    }
    return ai_fake_next_(user, restart, out);
}

static LnvResult ai_no_pixels_next_(void *user, bool restart, LnvUiFrame *out)
{
    const LnvResult r = ai_fake_next_(user, restart, out);
    out->pixels = NULL;
    return r;
}

static void test_clock_errors_and_the_same_again(void)
{
    AiClock_ c;
    AiFakeSource_ a, b;
    LnvUiFrames f, g;
    int i;
    ai_clock_open_(&c);

    /* The time of a frame begins when it is shown first, however long ago the last update was. */
    LNV_CHECK_EQ_INT(ai_clock_step_(&c, 16), -1);
    ai_fake_init_(&a);
    f = ai_make_frames_(&a, 0u);
    LNV_CHECK_OK(lnv_animated_image_set_frames(c.ui, c.node, &f));
    LNV_CHECK_EQ_INT(ai_clock_step_(&c, 60000), 100);
    LNV_CHECK_EQ_U64(a.next_calls, 1u);

    /* The speed counts for the frame that is shown as well, slower and faster. */
    LNV_CHECK_EQ_INT(ai_clock_step_(&c, 50), 50);
    LNV_CHECK_OK(lnv_node_set_float(c.ui, c.node, LNV_PROP_PLAYBACK_SPEED, 0.25f));
    LNV_CHECK_EQ_INT(ai_clock_step_(&c, 50), 300);
    LNV_CHECK_EQ_U64(a.next_calls, 1u);
    LNV_CHECK_OK(lnv_node_set_float(c.ui, c.node, LNV_PROP_PLAYBACK_SPEED, 0.5f));
    LNV_CHECK_EQ_INT(ai_clock_step_(&c, 50), 50);
    LNV_CHECK_OK(lnv_node_set_float(c.ui, c.node, LNV_PROP_PLAYBACK_SPEED, 1.0f));
    LNV_CHECK_EQ_INT(ai_clock_step_(&c, 40), 10);        /* 190 ms: the second one since 90 ms */
    LNV_CHECK_EQ_U64(a.next_calls, 2u);

    /* Off, it stands; on again, the frame has all of its time. */
    LNV_CHECK_OK(lnv_node_set_bool(c.ui, c.node, LNV_PROP_PLAYING, false));
    LNV_CHECK_EQ_INT(ai_clock_step_(&c, 1000), -1);
    LNV_CHECK_OK(lnv_node_set_bool(c.ui, c.node, LNV_PROP_PLAYING, true));
    LNV_CHECK_EQ_INT(ai_clock_step_(&c, 1000), 100);
    LNV_CHECK_EQ_U64(a.next_calls, 2u);

    /* The same source again: it starts again, and is still needed. */
    LNV_CHECK_OK(lnv_animated_image_set_frames(c.ui, c.node, &f));
    LNV_CHECK_EQ_U64(a.release_calls, 0u);
    LNV_CHECK_EQ_U64(a.cursor, 1u);
    LNV_CHECK_EQ_INT(ai_clock_step_(&c, 16), 100);

    /* What has no first frame changes nothing. */
    ai_fake_init_(&b);
    g = ai_make_frames_(&b, 0u);
    b.frame_count = 0u;
    LNV_CHECK_EQ_INT(lnv_animated_image_set_frames(c.ui, c.node, &g), LNV_ERR_INVALID_DATA);
    b.frame_count = 3u;
    g.next = ai_no_pixels_next_;
    LNV_CHECK_EQ_INT(lnv_animated_image_set_frames(c.ui, c.node, &g), LNV_ERR_INVALID_DATA);
    g.size = 4u;
    LNV_CHECK_EQ_INT(lnv_animated_image_set_frames(c.ui, c.node, &g), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_U64(a.release_calls + b.release_calls, 0u);
    LNV_CHECK_EQ_INT(ai_clock_step_(&c, 100), 100);
    LNV_CHECK_EQ_U64(a.cursor, 2u);

    /* A frame that cannot be read ends the round, as the last one does. */
    ai_fake_init_(&b);
    g = ai_make_frames_(&b, 2u);
    g.next = ai_bad_next_;
    LNV_CHECK_OK(lnv_animated_image_set_frames(c.ui, c.node, &g));
    LNV_CHECK_EQ_U64(a.release_calls, 1u);
    LNV_CHECK_EQ_INT(ai_clock_step_(&c, 16), 100);
    for (i = 0; i < 3; ++i) {
        LNV_CHECK_EQ_INT(c.finished, 0);
        LNV_CHECK_EQ_INT(ai_clock_step_(&c, 100), 100);
        LNV_CHECK_EQ_U64(b.cursor, i == 1 ? 1u : 2u);
    }
    LNV_CHECK_EQ_INT(ai_clock_step_(&c, 100), -1);
    LNV_CHECK_EQ_INT(c.finished, 1);

    /* One picture for ever: nobody asks for it again and again, and nothing has finished. */
    ai_fake_init_(&a);
    a.frame_count = 1u;
    f = ai_make_frames_(&a, 0u);
    LNV_CHECK_OK(lnv_animated_image_set_frames(c.ui, c.node, &f));
    (void)ai_clock_step_(&c, 16);
    for (i = 0; i < 5; ++i) (void)ai_clock_step_(&c, 200);
    LNV_CHECK(a.next_calls <= 2u);
    LNV_CHECK_EQ_INT(ai_clock_step_(&c, 200), -1);
    LNV_CHECK_EQ_INT(c.finished, 1);

    /* All speeds and times, also those that make no sense. */
    {
        static const float speeds[2] = {0.1f, 10.0f};
        static const int64_t times[3] = {0, INT64_MIN, INT64_MAX};
        static const int waits[2][3] = {{1000, 1000, 6000000}, {10, 10, 60000}};
        LnvUiFrameInfo fi = lnv_ui_frame_info_default();
        int k;
        for (i = 0; i < 2; ++i) {
            for (k = 0; k < 3; ++k) {
                ai_fake_init_(&a);
                a.durations[0] = times[k];
                f = ai_make_frames_(&a, 0u);
                LNV_CHECK_OK(lnv_node_set_float(c.ui, c.node, LNV_PROP_PLAYBACK_SPEED, speeds[i]));
                LNV_CHECK_OK(lnv_animated_image_set_frames(c.ui, c.node, &f));
                LNV_CHECK(abs(ai_clock_step_(&c, 16) - waits[i][k]) <= 1);
            }
        }
        a.durations[0] = 1;     /* as fast as there are updates, and never more than four at once */
        LNV_CHECK_OK(lnv_animated_image_set_frames(c.ui, c.node, &f));
        a.durations[1] = a.durations[2] = 1;
        a.next_calls = 0u;
        for (i = 0; i < 9; ++i) {
            fi.time_ns = (++c.now_ms) * LNV_NS_PER_MS;
            LNV_CHECK_OK(lnv_ui_begin_frame(c.ui, &fi));
            LNV_CHECK_OK(lnv_ui_update(c.ui));
        }
        LNV_CHECK(a.next_calls >= 8u && a.next_calls <= 9u * 6u);
    }
    lnv_ui_destroy(c.ui);
    lnv_context_destroy(c.ctx);
}

/* Another function, as that of image_ui.h is in each file; not the same code, or a linker makes one of the two. */
static void ai_other_release_(void *user)
{
    AiFakeSource_ *s = (AiFakeSource_ *)user;
    s->hook_action = 0;
    s->release_calls++;
}

static void test_the_same_source_from_another_file(void)
{
    AiClock_ c;
    AiFakeSource_ a;
    LnvUiFrames f;
    ai_clock_open_(&c);
    ai_fake_init_(&a);
    f = ai_make_frames_(&a, 0u);
    LNV_CHECK_OK(lnv_animated_image_set_frames(c.ui, c.node, &f));
    f.release = ai_other_release_;
    LNV_CHECK_OK(lnv_animated_image_set_frames(c.ui, c.node, &f));
    LNV_CHECK_EQ_U64(a.release_calls, 0u);
    LNV_CHECK_EQ_INT(ai_clock_step_(&c, 16), 100);
    LNV_CHECK_EQ_INT(ai_clock_step_(&c, 100), 100);
    lnv_ui_destroy(c.ui);
    LNV_CHECK_EQ_U64(a.release_calls, 1u);
    lnv_context_destroy(c.ctx);
}

static void test_clocks_and_off_within_next(void)
{
    AiClock_ c;
    AiFakeSource_ a;
    LnvUiFrames f;
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    uint32_t i, calls;
    ai_clock_open_(&c);

    /* A clock that begins at 0. */
    c.now_ms = 0;
    ai_fake_init_(&a);
    f = ai_make_frames_(&a, 0u);
    LNV_CHECK_OK(lnv_animated_image_set_frames(c.ui, c.node, &f));
    LNV_CHECK_EQ_INT(ai_clock_step_(&c, 0), 100);
    LNV_CHECK_EQ_INT(ai_clock_step_(&c, 100), 100);
    LNV_CHECK_EQ_U64(a.next_calls, 2u);

    /* Another clock, which is far behind. */
    c.now_ms = 1000000;
    LNV_CHECK_EQ_INT(ai_clock_step_(&c, 0), 100);
    calls = a.next_calls;
    fi.width = fi.height = 64.0f;
    fi.clock_generation = 1u;
    for (i = 0u; i < 20u; ++i) {
        fi.time_ns = (int64_t)i * 50LL * LNV_NS_PER_MS;
        LNV_CHECK_OK(lnv_ui_begin_frame(c.ui, &fi));
        LNV_CHECK_OK(lnv_ui_update(c.ui));
    }
    LNV_CHECK(a.next_calls >= calls + 8u);

    /* It is turned off with the first of several frames that are due: that one stays. */
    ai_fake_init_(&a);
    a.hook_ui = c.ui;
    a.hook_node = c.node;
    a.hook_action = 3;
    a.hook_at_call = 2u;
    LNV_CHECK_OK(lnv_animated_image_set_frames(c.ui, c.node, &f));
    for (i = 0u; i < 3u; ++i) {
        fi.time_ns += (i == 2u ? 5000LL : 10LL) * LNV_NS_PER_MS;
        LNV_CHECK_OK(lnv_ui_begin_frame(c.ui, &fi));
        LNV_CHECK_OK(lnv_ui_update(c.ui));
    }
    LNV_CHECK_EQ_U64(a.next_calls, 2u);
    lnv_ui_destroy(c.ui);
    lnv_context_destroy(c.ctx);
}

/* ---- What is on the screen --------------------------------------------------------------------- */

typedef struct AiPatches_ {                  /* one buffer with wide rows; each frame changes a rectangle in it */
    uint8_t px[AI_H][AI_W * 4u + 12u];
    uint32_t seed, frames, count;
} AiPatches_;

static uint32_t ai_rnd_(uint32_t *seed, uint32_t n)
{
    *seed = *seed * 1664525u + 1013904223u;
    return (*seed >> 8) % n;
}

static LnvResult ai_patches_next_(void *user, bool restart, LnvUiFrame *out)
{
    AiPatches_ *s = (AiPatches_ *)user;
    uint32_t x, y, x0 = 0u, y0 = 0u, w = AI_W, h = AI_H, c;
    if (restart) s->count = 0u;
    if (s->count == s->frames) return LNV_ERR_NOT_FOUND;
    if (s->count++ > 0u) {
        x0 = ai_rnd_(&s->seed, AI_W);
        y0 = ai_rnd_(&s->seed, AI_H);
        w = ai_rnd_(&s->seed, AI_W + 1u - x0);
        h = ai_rnd_(&s->seed, AI_H + 1u - y0);
    }
    c = ai_rnd_(&s->seed, 1u << 24);
    for (y = y0; y < y0 + h; ++y) {
        for (x = x0; x < x0 + w; ++x) {
            uint8_t *p = &s->px[y][x * 4u];
            p[0] = (uint8_t)c;
            p[1] = (uint8_t)(c >> 8);
            p[2] = (uint8_t)(c >> 16);
            p[3] = 255u;
        }
    }
    out->pixels = s->px;
    out->row_pitch = (uint32_t)sizeof(s->px[0]);
    out->duration_ns = 10LL * LNV_NS_PER_MS;
    out->dirty_x = x0;
    out->dirty_y = y0;
    out->dirty_width = w == 0u ? 0u : w + (ai_rnd_(&s->seed, 4u) == 0u ? 1000u : 0u);   /* more than there is */
    out->dirty_height = h;
    return LNV_OK;
}

/* A GPU may round a colour to the next number. Two frames have colours that are nowhere near. */
static bool ai_same_colour_(const uint8_t *a, const uint8_t *b)
{
    uint32_t k;
    for (k = 0u; k < 4u; ++k) {
        if (abs((int)a[k] - (int)b[k]) > 1) return false;
    }
    return true;
}

/* Whatever frames are left out and however often the device goes, the last one that was given is seen, all of it. */
static void test_what_is_seen(void)
{
    AiGpuFixture_ f;
    AiPatches_ *s = (AiPatches_ *)calloc(1u, sizeof(*s));
    LnvNode node = {0u};
    LnvUiFrames fr;
    int64_t deadline = 0;
    uint32_t i, x, y, bad = 0u, seed = 7u, count;
    LNV_REQUIRE(s != NULL);
    ai_gpu_open_(&f);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_ANIMATED_IMAGE, &node) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, node, LNV_PROP_H_ALIGN, LNV_PROP_H_ALIGN_START));
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, node, LNV_PROP_V_ALIGN, LNV_PROP_V_ALIGN_START));
    LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), node));
    s->seed = 3u;
    s->frames = 23u;
    memset(&fr, 0, sizeof(fr));
    fr.size = (uint32_t)sizeof(fr);
    fr.user = s;
    fr.width = AI_W;
    fr.height = AI_H;
    fr.next = ai_patches_next_;
    LNV_REQUIRE(lnv_animated_image_set_frames(f.ui, node, &fr) == LNV_OK);
    for (i = 0u; i < 300u && bad == 0u; ++i) {
        const bool lost = i % 37u == 36u;
        if (lost) {
            (void)lnv_gpu_device_simulate_loss(f.dev);
            LNV_REQUIRE(lnv_gpu_device_recover(f.dev) == LNV_OK);
        }
        ai_gpu_draw_(&f, (int64_t)ai_rnd_(&seed, 60u));
        if (lost) ai_gpu_draw_(&f, 0);       /* it is there from the second one on */
        for (y = 0u; y < AI_H; ++y) {
            for (x = 0u; x < AI_W; ++x) bad += ai_same_colour_(&s->px[y][x * 4u], f.px + (size_t)y * AI_RT_PITCH + (size_t)x * 4u) ? 0u : 1u;
        }
        if (bad != 0u) lnv_test_failf(__FILE__, __LINE__, "picture %u: %u pixels are of another frame", (unsigned)i, (unsigned)bad);
    }

    /* A window that is updated and not drawn: one more frame, and then nothing. */
    count = s->count;
    for (i = 0u; i < 6u; ++i) {
        LnvUiFrameInfo fi = lnv_ui_frame_info_default();
        f.now_ns += 10LL * LNV_NS_PER_MS;
        fi.width = (float)AI_RT_W;
        fi.height = (float)AI_RT_H;
        fi.time_ns = f.now_ns;
        LNV_CHECK_OK(lnv_ui_begin_frame(f.ui, &fi));
        LNV_CHECK_OK(lnv_ui_update(f.ui));
    }
    LNV_CHECK((s->count + s->frames - count) % s->frames <= 1u);
    (void)lnv_ui_needs_frame(f.ui, &deadline);
    LNV_CHECK(deadline == INT64_MAX);
    ai_gpu_draw_(&f, 5000);
    LNV_CHECK(!lnv_ui_needs_frame(f.ui, &deadline) && deadline == f.now_ns + 10LL * LNV_NS_PER_MS);

    /* Beyond the edge of the window nobody sees it; one pixel of it is enough. */
    for (i = 0u; i < 4u; ++i) {
        LnvValue m = lnv_value_thickness(lnv_thickness(i == 0u ? 64.0f : i == 1u ? 63.0f : 0.0f, i == 2u ? 64.0f : i == 3u ? 63.0f : 0.0f, 0.0f, 0.0f));
        LNV_CHECK_OK(lnv_node_set(f.ui, node, LNV_PROP_MARGIN, &m));
        ai_gpu_draw_(&f, 5);
        ai_gpu_draw_(&f, 20);
        ai_gpu_draw_(&f, 20);
        (void)lnv_ui_needs_frame(f.ui, &deadline);
        LNV_CHECK((deadline == INT64_MAX) == (i % 2u == 0u));
    }
    ai_gpu_close_(&f);
    free(s);
}

static LnvResult ai_one_buffer_next_(void *user, bool restart, LnvUiFrame *out)   /* as LnvImageAnimation; the third frame cannot be read */
{
    AiFakeSource_ *s = (AiFakeSource_ *)user;
    const LnvResult r = ai_bad_next_(user, restart, out);
    if (r == LNV_OK) memcpy(s->frames[2], s->frames[s->cursor - 1u], sizeof(s->frames[2]));
    else memset(s->frames[2], 0, sizeof(s->frames[2]));
    out->pixels = s->frames[2];
    return r;
}

/* The end of the file is damaged: it stands on the last frame that was good, also if updates were missed, and if the device goes then. */
static void test_a_bad_end(void)
{
    AiGpuFixture_ f;
    LnvNode node = {0u};
    AiFakeSource_ *src = (AiFakeSource_ *)calloc(1u, sizeof(*src));
    LnvUiFrames fr;
    int round, i;
    LNV_REQUIRE(src != NULL);
    ai_gpu_open_(&f);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_ANIMATED_IMAGE, &node) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, node, LNV_PROP_H_ALIGN, LNV_PROP_H_ALIGN_START));
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, node, LNV_PROP_V_ALIGN, LNV_PROP_V_ALIGN_START));
    LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), node));
    for (round = 0; round < 2; ++round) {
        ai_fake_init_(src);
        fr = ai_make_frames_(src, 1u);
        fr.next = ai_one_buffer_next_;
        LNV_REQUIRE(lnv_animated_image_set_frames(f.ui, node, &fr) == LNV_OK);
        ai_gpu_draw_(&f, 16);
        if (round == 0) ai_gpu_draw_(&f, 100);
        ai_gpu_draw_(&f, 250);                    /* the second time both the good frame and the bad one are due */
        for (i = 0; i < 3; ++i) ai_gpu_draw_(&f, 16);
        LNV_CHECK(ai_gpu_px_(&f, 8u, 8u).g > 200u && ai_gpu_px_(&f, 1u, 1u).r > 200u);
        (void)lnv_gpu_device_simulate_loss(f.dev);
        LNV_REQUIRE(lnv_gpu_device_recover(f.dev) == LNV_OK);
        for (i = 0; i < 4; ++i) ai_gpu_draw_(&f, 16);
        LNV_CHECK(ai_gpu_px_(&f, 8u, 8u).g > 200u && ai_gpu_px_(&f, 1u, 1u).r > 200u);
        LNV_CHECK(!lnv_ui_needs_frame(f.ui, NULL));
    }
    ai_gpu_close_(&f);
    free(src);
}

/* Drawn only when the UI asks for it, as an application does. */
static void test_less_motion_and_back(void)
{
    AiGpuFixture_ f;
    LnvNode node = {0u};
    AiFakeSource_ src;
    LnvUiFrames fr;
    int64_t deadline = 0;
    uint32_t calls[3], k;
    int i;
    ai_gpu_open_(&f);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_ANIMATED_IMAGE, &node) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), node));
    ai_fake_init_(&src);
    src.dirty_w[1] = 0u;      /* a frame that is like the one before does not stop it */
    fr = ai_make_frames_(&src, 0u);
    LNV_REQUIRE(lnv_animated_image_set_frames(f.ui, node, &fr) == LNV_OK);
    for (k = 0u; k < 3u; ++k) {
        lnv_anim_driver_set_reduced_motion(lnv_ui_anim_driver(f.ui), k == 1u);
        calls[k] = src.next_calls;
        for (i = 0; i < 50; ++i) {
            if (lnv_ui_needs_frame(f.ui, &deadline) || deadline <= f.now_ns + 20LL * LNV_NS_PER_MS) ai_gpu_draw_(&f, 20);
            else f.now_ns += 20LL * LNV_NS_PER_MS;
        }
        calls[k] = src.next_calls - calls[k];
    }
    LNV_CHECK(calls[0] >= 9u);
    LNV_CHECK(calls[1] <= 1u);
    LNV_CHECK(calls[2] >= 9u);
    ai_gpu_close_(&f);
}

/* What lnv_r2d_canvas_shows_ says: the soft edge of a slanted picture reaches a little into the window. */
static void test_a_slanted_edge_is_seen(void)
{
    AiGpuFixture_ f;
    LnvRender2DTarget rt;
    LnvCanvas *canvas = NULL;
    LnvMat3 shear = lnv_mat3_identity(), turn;
    const LnvRect rect = lnv_rect(4.231f, -9.53f, 20.18f, 9.53f), far_up = lnv_rect(4.231f, -39.53f, 20.18f, 9.53f);
    ai_gpu_open_(&f);
    LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
    memset(&rt, 0, sizeof(rt));
    rt.size = (uint32_t)sizeof(rt);
    rt.texture = f.tex;
    rt.load = LNV_GPU_LOAD_CLEAR;
    rt.content_scale = 1.5f;
    LNV_REQUIRE(lnv_render2d_begin(f.r2d, &rt, &canvas) == LNV_OK);
    LNV_CHECK(!lnv_r2d_canvas_shows_(canvas, rect));
    shear.m[3] = 0.9196f;
    lnv_canvas_push_transform(canvas, &shear);
    LNV_CHECK(lnv_r2d_canvas_shows_(canvas, rect));
    LNV_CHECK(!lnv_r2d_canvas_shows_(canvas, far_up));
    lnv_canvas_pop(canvas);
    LNV_CHECK(!lnv_r2d_canvas_shows_(canvas, lnv_rect(50.0f, 10.0f, 8.0f, 8.0f)));   /* 75 pixels from the left of 64 */
    LNV_CHECK(lnv_r2d_canvas_shows_(canvas, lnv_rect(40.0f, 10.0f, 8.0f, 8.0f)));
    turn = lnv_mat3_mul(lnv_mat3_translate(-6.0f, 20.0f), lnv_mat3_rotate(0.78539816f));
    lnv_canvas_push_transform(canvas, &turn);
    LNV_CHECK(lnv_r2d_canvas_shows_(canvas, lnv_rect(-10.0f, -10.0f, 20.0f, 20.0f)));   /* it stands on a corner, and one is inside */
    LNV_CHECK(!lnv_r2d_canvas_shows_(canvas, lnv_rect(-2.0f, -2.0f, 4.0f, 4.0f)));
    lnv_canvas_push_opacity(canvas, 0.0f);
    LNV_CHECK(!lnv_r2d_canvas_shows_(canvas, lnv_rect(-10.0f, -10.0f, 20.0f, 20.0f)));
    lnv_canvas_pop(canvas);
    lnv_canvas_pop(canvas);
    LNV_CHECK_OK(lnv_render2d_end(f.r2d, canvas, NULL));
    LNV_REQUIRE(lnv_gpu_end_frame(f.dev) == LNV_OK);
    ai_gpu_close_(&f);
}

LNV_TEST_SUITE(ui_animated_image) = {
    {"ui.animated_image.the_same_source_from_another_file", test_the_same_source_from_another_file},
    {"ui.animated_image.clocks_and_off_within_next", test_clocks_and_off_within_next},
    {"ui.animated_image.a_bad_end", test_a_bad_end},
    {"ui.animated_image.less_motion_and_back", test_less_motion_and_back},
    {"ui.animated_image.a_slanted_edge_is_seen", test_a_slanted_edge_is_seen},
    {"ui.animated_image.clock_errors_and_the_same_again", test_clock_errors_and_the_same_again},
    {"ui.animated_image.what_is_seen", test_what_is_seen},
    {"ui.animated_image.register_defaults_and_limits", test_register_defaults_and_limits},
    {"ui.animated_image.clock_skip_loops_and_finish", test_clock_skip_loops_and_finish},
    {"ui.animated_image.gpu_visibility_reduced_motion_and_device_lost", test_gpu_visibility_reduced_motion_and_device_lost},
    {"ui.animated_image.reentrancy_release_and_bridge", test_reentrancy_release_and_bridge},
};
LNV_TEST_SUITE_COUNT(ui_animated_image);
