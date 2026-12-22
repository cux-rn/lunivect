/*
 * Lunivect UI - VideoView widget tests (T4-MED-03 PR 2, RFC-0019 §6.1-§6.2).
 * Zero dependency on Lunivect::Media; verifies synthetic YUV frames, 5 fit modes,
 * rounded-rect clip, stale GPU handle guard, and steady-state zero-alloc subtitles.
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "test_synth_font.h"
#include "ui_internal.h"
#include "lunivect/core.h"
#include "lunivect/gpu.h"
#include "lunivect/render2d.h"
#include "lunivect/text.h"
#include "lunivect/ui.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

static void vv_step_(LnvUi *ui, float w, float h, int64_t t_ns)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    fi.width = w;
    fi.height = h;
    fi.content_scale = 1.0f;
    fi.time_ns = t_ns;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
}

static LnvResult vv_create_gpu_device_(LnvContext *ctx, LnvGpuDevice **out_dev)
{
    LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();
#if defined(__APPLE__) || defined(__ANDROID__)
    dd.flags = 0u;
#else
    dd.flags = LNV_GPU_DEVICE_SOFTWARE;
#endif
    return lnv_gpu_device_create(ctx, &dd, out_dev);
}

static void vv_fill_nv12_bars_(uint8_t *y_plane, uint8_t *uv_plane, uint32_t w, uint32_t h)
{
    /* BT.709 limited-range solid bright color bars: red, green, blue, yellow. */
    static const uint8_t k_y[4]  = { 63u, 173u,  32u, 219u };
    static const uint8_t k_u[4]  = {102u,  42u, 240u,  16u };
    static const uint8_t k_v[4]  = {240u,  26u, 118u, 138u };
    uint32_t x, y;
    for (y = 0u; y < h; ++y) {
        for (x = 0u; x < w; ++x) {
            uint32_t bar = (x * 4u) / w;
            if (bar > 3u) bar = 3u;
            y_plane[y * w + x] = k_y[bar];
        }
    }
    for (y = 0u; y < h / 2u; ++y) {
        for (x = 0u; x < w / 2u; ++x) {
            uint32_t bar = (x * 4u) / (w / 2u);
            if (bar > 3u) bar = 3u;
            uv_plane[(y * (w / 2u) + x) * 2u + 0u] = k_u[bar];
            uv_plane[(y * (w / 2u) + x) * 2u + 1u] = k_v[bar];
        }
    }
}

static void test_video_view_lifecycle_and_props(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode root, col, vv, btn;
    LnvGpuYuvFrame frame;
    LnvSemantics sem;
    LnvRect bb;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED) ==
                LNV_OK);
    /* Direct registration is idempotent. */
    LNV_CHECK_EQ_INT(lnv_ui_register_widget_video_view(ui), LNV_ERR_ALREADY_EXISTS);

    root = lnv_ui_root(ui);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &col) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_VIDEO_VIEW, &vv) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &btn) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, root, col));
    LNV_CHECK_OK(lnv_node_append(ui, col, vv));
    LNV_CHECK_OK(lnv_node_append(ui, col, btn));

    /* Defaults per RFC-0019 §6.1: clip=true, showSubtitles=true, subtitleFontSize=20, marginBottom=24, bg=#000000B3. */
    LNV_CHECK(lnv_node_get_bool(ui, vv, LNV_PROP_CLIP));
    LNV_CHECK(lnv_node_get_bool(ui, vv, LNV_PROP_SHOW_SUBTITLES));
    LNV_CHECK(fabsf(lnv_node_get_float(ui, vv, LNV_PROP_SUBTITLE_FONT_SIZE) - 20.0f) < 0.01f);
    LNV_CHECK(fabsf(lnv_node_get_float(ui, vv, LNV_PROP_SUBTITLE_MARGIN_BOTTOM) - 24.0f) < 0.01f);
    {
        LnvValue v;
        LNV_CHECK_OK(lnv_node_get(ui, vv, LNV_PROP_SUBTITLE_BACKGROUND, &v));
        LNV_CHECK_EQ_U64(v.type, LNV_VALUE_COLOR);
        LNV_CHECK(v.u.color.r == 0u && v.u.color.g == 0u && v.u.color.b == 0u && v.u.color.a == 0xB3u);
    }

    /* Non-VideoView node rejected. */
    memset(&frame, 0, sizeof(frame));
    frame.size = (uint32_t)sizeof(frame);
    frame.layout = LNV_YUV_LAYOUT_NV12;
    frame.width = 160u;
    frame.height = 90u;
    frame.plane_count = 2u;
    LNV_CHECK_EQ_INT(lnv_video_view_set_frame(ui, btn, &frame, 160u, 90u), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_video_view_set_subtitle(ui, btn, NULL, 0u), LNV_ERR_INVALID_ARGUMENT);

    /* Intrinsic size tracks display_width x display_height (SAR-adjusted) when not stretched. */
    LNV_CHECK_OK(lnv_node_set_enum(ui, vv, LNV_PROP_H_ALIGN, LNV_PROP_H_ALIGN_START));
    LNV_CHECK_OK(lnv_node_set_enum(ui, vv, LNV_PROP_V_ALIGN, LNV_PROP_V_ALIGN_START));
    LNV_CHECK_OK(lnv_video_view_set_frame(ui, vv, &frame, 200u, 100u));
    vv_step_(ui, 400.0f, 300.0f, 16 * LNV_NS_PER_MS);
    bb = lnv_node_bounds(ui, vv);
    LNV_CHECK(fabsf(bb.w - 200.0f) < 0.5f && fabsf(bb.h - 100.0f) < 0.5f);

    /* Semantic role is LNV_ROLE_IMAGE (RFC-0019 §6.1). */
    LNV_CHECK_OK(lnv_ui_semantics(ui, vv, &sem));
    LNV_CHECK_EQ_U64(sem.role, LNV_ROLE_IMAGE);

    /* Clear frame & stale handle check. */
    LNV_CHECK_OK(lnv_video_view_set_frame(ui, vv, NULL, 0u, 0u));
    lnv_node_destroy(ui, vv);
    LNV_CHECK_EQ_INT(lnv_video_view_set_frame(ui, vv, NULL, 0u, 0u), LNV_ERR_STALE_HANDLE);
    LNV_CHECK_EQ_INT(lnv_video_view_set_subtitle(ui, vv, NULL, 0u), LNV_ERR_STALE_HANDLE);

    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
}

static void test_video_view_synthetic_yuv_and_stale_guard(void)
{
    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    LnvRender2D *r2d = NULL;
    LnvUi *ui = NULL;
    LnvGpuTexture rt_tex = {0u}, y_tex = {0u}, uv_tex = {0u};
    LnvGpuBuffer rb = {0u};
    LnvGpuTextureDesc td;
    LnvGpuBufferDesc bd;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvNode root, vv;
    LnvGpuYuvFrame frame;
    uint8_t y_px[64 * 36];
    uint8_t uv_px[32 * 18 * 2];
    uint32_t fit;
    size_t row_bytes, total_bytes;
    LnvResult r;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    r = vv_create_gpu_device_(ctx, &dev);
    if (r == LNV_ERR_NOT_IMPLEMENTED || r == LNV_ERR_UNSUPPORTED) {
        lnv_context_destroy(ctx);
        return;
    }
    LNV_REQUIRE(r == LNV_OK && dev != NULL);
    LNV_REQUIRE(lnv_render2d_create(dev, NULL, &r2d) == LNV_OK);

    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.width = 128u;
    td.height = 96u;
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &rt_tex) == LNV_OK);

    vv_fill_nv12_bars_(y_px, uv_px, 64u, 36u);
    {
        LnvGpuTextureData init_y = {y_px, 64u};
        LnvGpuTextureData init_uv = {uv_px, 64u};
        td.width = 64u;
        td.height = 36u;
        td.format = LNV_GPU_FORMAT_R8_UNORM;
        td.usage = LNV_GPU_TEXTURE_SAMPLED | LNV_GPU_TEXTURE_COPY_DST;
        LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, &init_y, &y_tex) == LNV_OK);

        td.width = 32u;
        td.height = 18u;
        td.format = LNV_GPU_FORMAT_RG8_UNORM;
        LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, &init_uv, &uv_tex) == LNV_OK);
    }

    row_bytes = ((size_t)128u * 4u + 255u) & ~(size_t)255u;
    total_bytes = row_bytes * 96u;
    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = (uint64_t)total_bytes;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, NULL, &rb) == LNV_OK);

    ud.render2d = r2d;
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_EXTENDED) == LNV_OK);

    root = lnv_ui_root(ui);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_VIDEO_VIEW, &vv) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, vv, LNV_PROP_WIDTH, lnv_length_dp(120.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, vv, LNV_PROP_HEIGHT, lnv_length_dp(88.0f)));
    {
        LnvValue crv;
        memset(&crv, 0, sizeof(crv));
        crv.type = LNV_VALUE_CORNER_RADII;
        crv.u.radii = lnv_corner_radii(10.0f);
        LNV_CHECK_OK(lnv_node_set(ui, vv, LNV_PROP_CORNER_RADIUS, &crv));
    }
    LNV_CHECK_OK(lnv_node_append(ui, root, vv));

    memset(&frame, 0, sizeof(frame));
    frame.size = (uint32_t)sizeof(frame);
    frame.layout = LNV_YUV_LAYOUT_NV12;
    frame.color_space.matrix = LNV_COLOR_MATRIX_BT709;
    frame.color_space.range = LNV_COLOR_RANGE_LIMITED;
    frame.color_space.transfer = LNV_COLOR_TRANSFER_SDR_SRGB;
    frame.width = 64u;
    frame.height = 36u;
    frame.plane_count = 2u;
    frame.planes[0] = y_tex;
    frame.planes[1] = uv_tex;
    LNV_CHECK_OK(lnv_video_view_set_frame(ui, vv, &frame, 64u, 36u));

    /* Draw all 5 fit modes + both sampling modes and verify non-black colored output on fit=fill. */
    for (fit = 0u; fit < 5u; ++fit) {
        LnvRender2DTarget rt;
        LnvCanvas *canvas = NULL;
        LNV_CHECK_OK(lnv_node_set_enum(ui, vv, LNV_PROP_FIT, fit));
        LNV_CHECK_OK(lnv_node_set_enum(ui, vv, LNV_PROP_SAMPLING,
                                       (fit & 1u) ? LNV_CANVAS_SAMPLING_NEAREST : LNV_CANVAS_SAMPLING_LINEAR));
        vv_step_(ui, 128.0f, 96.0f, (int64_t)(fit + 1u) * 16 * LNV_NS_PER_MS);

        LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
        memset(&rt, 0, sizeof(rt));
        rt.size = (uint32_t)sizeof(rt);
        rt.texture = rt_tex;
        rt.load = LNV_GPU_LOAD_CLEAR;
        rt.clear_color = lnv_color8(0u, 0u, 0u, 255u);
        rt.content_scale = 1.0f;
        LNV_REQUIRE(lnv_render2d_begin(r2d, &rt, &canvas) == LNV_OK);
        LNV_CHECK_OK(lnv_ui_draw(ui, canvas));
        LNV_CHECK_EQ_INT(lnv_canvas_error(canvas), LNV_OK);
        LNV_CHECK_OK(lnv_render2d_end(r2d, canvas, NULL));
        if (fit == 2u) {
            LnvGpuCommandBuffer *cmd = NULL;
            LnvGpuTextureRegion reg;
            memset(&reg, 0, sizeof(reg));
            reg.width = 128u;
            reg.height = 96u;
            LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
            lnv_gpu_cmd_copy_texture_to_buffer(cmd, rt_tex, &reg, rb, 0u, (uint32_t)row_bytes);
            LNV_REQUIRE(lnv_gpu_submit(dev, cmd) == LNV_OK);
        }
        LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);
    }
    LNV_REQUIRE(lnv_gpu_wait_idle(dev) == LNV_OK);

    {
        unsigned char *raw = (unsigned char *)malloc(total_bytes);
        uint32_t non_black = 0u, px;
        LNV_REQUIRE(raw != NULL);
        LNV_REQUIRE(lnv_gpu_buffer_read(dev, rb, 0u, raw, (uint64_t)total_bytes) == LNV_OK);
        /* Inspect middle row (y = 44): should contain colorful RGB bars. */
        for (px = 10u; px < 110u; ++px) {
            const unsigned char *p = raw + 44u * row_bytes + px * 4u;
            if (p[0] > 40u || p[1] > 40u || p[2] > 40u) non_black++;
        }
        LNV_CHECK(non_black > 80u);
        free(raw);
    }

    /* Stale GPU handle guard (RFC-0019 §6.2): destroy plane textures while still bound, draw must stay LNV_OK. */
    lnv_gpu_texture_destroy(dev, y_tex);
    lnv_gpu_texture_destroy(dev, uv_tex);
    y_tex.id = 0u;
    uv_tex.id = 0u;
    {
        LnvRender2DTarget rt;
        LnvCanvas *canvas = NULL;
        lnv_node_invalidate_render(ui, vv);
        vv_step_(ui, 128.0f, 96.0f, 128 * LNV_NS_PER_MS);
        LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
        memset(&rt, 0, sizeof(rt));
        rt.size = (uint32_t)sizeof(rt);
        rt.texture = rt_tex;
        rt.load = LNV_GPU_LOAD_CLEAR;
        rt.clear_color = lnv_color8(12u, 14u, 18u, 255u);
        rt.content_scale = 1.0f;
        LNV_REQUIRE(lnv_render2d_begin(r2d, &rt, &canvas) == LNV_OK);
        LNV_CHECK_OK(lnv_ui_draw(ui, canvas));
        LNV_CHECK_EQ_INT(lnv_canvas_error(canvas), LNV_OK);
        LNV_CHECK_OK(lnv_render2d_end(r2d, canvas, NULL));
        LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);
    }
    LNV_REQUIRE(lnv_gpu_wait_idle(dev) == LNV_OK);

    lnv_ui_destroy(ui);
    lnv_gpu_buffer_destroy(dev, rb);
    lnv_gpu_texture_destroy(dev, rt_tex);
    lnv_render2d_destroy(r2d);
    lnv_gpu_device_destroy(dev);
    lnv_context_destroy(ctx);
}

static void test_video_view_subtitles_zero_alloc_and_limits(void)
{
    LnvTrackingAllocator ta;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    LnvRender2D *r2d = NULL;
    LnvTextEngine *te = NULL;
    LnvFontCollection *fc = NULL;
    void *ttf = NULL;
    size_t ttf_size = 0u;
    LnvUi *ui = NULL;
    LnvGpuTexture rt_tex = {0u};
    LnvGpuTextureDesc td;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvNode root, vv;
    LnvVideoSubtitleCue cues[2];
    LnvVideoSubtitleSpan spans[2];
    LnvAllocStats st0, st1;
    LnvResult r;

    LNV_REQUIRE(lnv_tracking_allocator_init(&ta, lnv_default_allocator()) == LNV_OK);
    cd.allocator = &ta.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);

    r = vv_create_gpu_device_(ctx, &dev);
    if (r == LNV_ERR_NOT_IMPLEMENTED || r == LNV_ERR_UNSUPPORTED) {
        lnv_context_destroy(ctx);
        lnv_tracking_allocator_destroy(&ta);
        return;
    }
    LNV_REQUIRE(r == LNV_OK && dev != NULL);
    LNV_REQUIRE(lnv_render2d_create(dev, NULL, &r2d) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(ctx, NULL, &te) == LNV_OK);

    ttf = lnv_build_synth_multiscript_ttf("TestSynth", &ttf_size);
    LNV_REQUIRE(ttf != NULL && ttf_size > 0u);
    {
        LnvFontSource fs;
        LnvFontCollectionDesc fcd;
        memset(&fs, 0, sizeof(fs));
        memset(&fcd, 0, sizeof(fcd));
        fs.data = (const uint8_t *)ttf;
        fs.data_size = ttf_size;
        fcd.size = (uint32_t)sizeof(fcd);
        fcd.sources = &fs;
        fcd.source_count = 1u;
        fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
        LNV_REQUIRE(lnv_font_collection_create(te, &fcd, &fc) == LNV_OK);
    }

    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.width = 240u;
    td.height = 140u;
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET;
    LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &rt_tex) == LNV_OK);

    ud.render2d = r2d;
    ud.text = te;
    ud.fonts = fc;
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_EXTENDED) == LNV_OK);

    root = lnv_ui_root(ui);
    LNV_CHECK_OK(lnv_node_set_string(ui, root, LNV_PROP_FONT_FAMILY, "TestSynth"));
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_VIDEO_VIEW, &vv) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, vv, LNV_PROP_WIDTH, lnv_length_dp(240.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, vv, LNV_PROP_HEIGHT, lnv_length_dp(140.0f)));
    LNV_CHECK_OK(lnv_node_append(ui, root, vv));

    /* Limit rejections: > 8 cues, > 4096 bytes/cue, > 64 spans/cue. */
    {
        LnvVideoSubtitleCue over_cues[LNV_VIDEO_VIEW_MAX_SUBTITLE_CUES + 1u];
        LnvVideoSubtitleCue big_cue;
        memset(over_cues, 0, sizeof(over_cues));
        LNV_CHECK_EQ_INT(lnv_video_view_set_subtitle(ui, vv, over_cues, LNV_VIDEO_VIEW_MAX_SUBTITLE_CUES + 1u),
                         LNV_ERR_LIMIT_EXCEEDED);
        memset(&big_cue, 0, sizeof(big_cue));
        big_cue.utf8 = "x";
        big_cue.utf8_size = LNV_VIDEO_VIEW_MAX_SUBTITLE_CUE_BYTES + 1u;
        big_cue.line_percent = -1.0f;
        LNV_CHECK_EQ_INT(lnv_video_view_set_subtitle(ui, vv, &big_cue, 1u), LNV_ERR_LIMIT_EXCEEDED);
        big_cue.utf8_size = 1u;
        big_cue.spans = spans;
        big_cue.span_count = LNV_VIDEO_VIEW_MAX_SUBTITLE_SPANS + 1u;
        LNV_CHECK_EQ_INT(lnv_video_view_set_subtitle(ui, vv, &big_cue, 1u), LNV_ERR_LIMIT_EXCEEDED);
    }

    /* Set 2 styled cues and warm up layout + glyph cache on frame 1. */
    memset(spans, 0, sizeof(spans));
    spans[0].byte_offset = 0u;
    spans[0].byte_len = 5u;
    spans[0].style_flags = LNV_VIDEO_SUB_STYLE_BOLD | LNV_VIDEO_SUB_STYLE_COLOR;
    spans[0].color = lnv_color8(255u, 224u, 64u, 255u);
    spans[1].byte_offset = 6u;
    spans[1].byte_len = 5u;
    spans[1].style_flags = LNV_VIDEO_SUB_STYLE_ITALIC | LNV_VIDEO_SUB_STYLE_UNDERLINE;

    memset(cues, 0, sizeof(cues));
    cues[0].utf8 = "Hello World";
    cues[0].utf8_size = 11u;
    cues[0].spans = spans;
    cues[0].span_count = 2u;
    cues[0].align = 0u;
    cues[0].line_percent = -1.0f;

    cues[1].utf8 = "Top Note";
    cues[1].utf8_size = 8u;
    cues[1].align = 1u;
    cues[1].line_percent = 10.0f;

    LNV_CHECK_OK(lnv_video_view_set_subtitle(ui, vv, cues, 2u));
    vv_step_(ui, 240.0f, 140.0f, 16 * LNV_NS_PER_MS);
    {
        LnvRender2DTarget rt;
        LnvCanvas *canvas = NULL;
        LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
        memset(&rt, 0, sizeof(rt));
        rt.size = (uint32_t)sizeof(rt);
        rt.texture = rt_tex;
        rt.load = LNV_GPU_LOAD_CLEAR;
        rt.clear_color = lnv_color8(10u, 10u, 10u, 255u);
        rt.content_scale = 1.0f;
        LNV_REQUIRE(lnv_render2d_begin(r2d, &rt, &canvas) == LNV_OK);
        LNV_CHECK_OK(lnv_ui_draw(ui, canvas));
        LNV_CHECK_EQ_INT(lnv_canvas_error(canvas), LNV_OK);
        LNV_CHECK_OK(lnv_render2d_end(r2d, canvas, NULL));
        LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);
    }

    /* Byte-identical set_subtitle -> 0 heap allocations (RFC-0019 §6.2). */
    lnv_tracking_allocator_stats(&ta, &st0);
    LNV_CHECK_OK(lnv_video_view_set_subtitle(ui, vv, cues, 2u));
    LNV_CHECK_OK(lnv_video_view_set_subtitle(ui, vv, cues, 2u));
    lnv_tracking_allocator_stats(&ta, &st1);
    LNV_CHECK_EQ_U64(st1.total_count, st0.total_count);

    /* Steady-state redraw with cached subtitle layouts -> 0 UI/Text allocations. */
    lnv_node_invalidate_render(ui, vv);
    vv_step_(ui, 240.0f, 140.0f, 32 * LNV_NS_PER_MS);
    {
        LnvRender2DTarget rt;
        LnvCanvas *canvas = NULL;
        LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
        memset(&rt, 0, sizeof(rt));
        rt.size = (uint32_t)sizeof(rt);
        rt.texture = rt_tex;
        rt.load = LNV_GPU_LOAD_CLEAR;
        rt.clear_color = lnv_color8(10u, 10u, 10u, 255u);
        rt.content_scale = 1.0f;
        LNV_REQUIRE(lnv_render2d_begin(r2d, &rt, &canvas) == LNV_OK);
        lnv_tracking_allocator_stats(&ta, &st0);
        LNV_CHECK_OK(lnv_ui_draw(ui, canvas));
        lnv_tracking_allocator_stats(&ta, &st1);
        LNV_CHECK_EQ_U64(st1.total_count, st0.total_count);
        LNV_CHECK_EQ_INT(lnv_canvas_error(canvas), LNV_OK);
        LNV_CHECK_OK(lnv_render2d_end(r2d, canvas, NULL));
        LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);
    }
    LNV_REQUIRE(lnv_gpu_wait_idle(dev) == LNV_OK);

    /* Clear subtitles cleanly. */
    LNV_CHECK_OK(lnv_video_view_set_subtitle(ui, vv, NULL, 0u));

    lnv_ui_destroy(ui);
    lnv_font_collection_release(fc);
    free(ttf);
    lnv_text_engine_destroy(te);
    lnv_gpu_texture_destroy(dev, rt_tex);
    lnv_render2d_destroy(r2d);
    lnv_gpu_device_destroy(dev);
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_stats(&ta, &st1);
    LNV_CHECK_EQ_U64(st1.live_count, 0u);
    LNV_CHECK_EQ_U64(st1.live_bytes, 0u);
    lnv_tracking_allocator_destroy(&ta);
}

static void vv_check_rect_(LnvRect got, float x, float y, float w, float h)
{
    LNV_CHECK_NEAR(got.x, x, 0.01f);
    LNV_CHECK_NEAR(got.y, y, 0.01f);
    LNV_CHECK_NEAR(got.w, w, 0.01f);
    LNV_CHECK_NEAR(got.h, h, 0.01f);
}

static void test_video_view_fit_rect_math(void)
{
    /* Content rect with non-zero origin (10, 20) and 100x100 DIP box. */
    const LnvRect box = lnv_rect(10.0f, 20.0f, 100.0f, 100.0f);

    /* 1. Landscape video (200x100, larger than 100x100 box): all 5 fit modes. */
    vv_check_rect_(lnv_wvv_compute_fit_rect_(box, 200.0f, 100.0f, 0u),  10.0f, 45.0f, 100.0f,  50.0f); /* contain */
    vv_check_rect_(lnv_wvv_compute_fit_rect_(box, 200.0f, 100.0f, 1u), -40.0f, 20.0f, 200.0f, 100.0f); /* cover */
    vv_check_rect_(lnv_wvv_compute_fit_rect_(box, 200.0f, 100.0f, 2u),  10.0f, 20.0f, 100.0f, 100.0f); /* fill */
    vv_check_rect_(lnv_wvv_compute_fit_rect_(box, 200.0f, 100.0f, 3u), -40.0f, 20.0f, 200.0f, 100.0f); /* none (1px=1DIP) */
    vv_check_rect_(lnv_wvv_compute_fit_rect_(box, 200.0f, 100.0f, 4u),  10.0f, 45.0f, 100.0f,  50.0f); /* scaleDown (shrinks) */

    /* 2. Portrait video (100x200, larger than 100x100 box): all 5 fit modes. */
    vv_check_rect_(lnv_wvv_compute_fit_rect_(box, 100.0f, 200.0f, 0u),  35.0f,  20.0f,  50.0f, 100.0f); /* contain */
    vv_check_rect_(lnv_wvv_compute_fit_rect_(box, 100.0f, 200.0f, 1u),  10.0f, -30.0f, 100.0f, 200.0f); /* cover */
    vv_check_rect_(lnv_wvv_compute_fit_rect_(box, 100.0f, 200.0f, 2u),  10.0f,  20.0f, 100.0f, 100.0f); /* fill */
    vv_check_rect_(lnv_wvv_compute_fit_rect_(box, 100.0f, 200.0f, 3u),  10.0f, -30.0f, 100.0f, 200.0f); /* none (1px=1DIP) */
    vv_check_rect_(lnv_wvv_compute_fit_rect_(box, 100.0f, 200.0f, 4u),  35.0f,  20.0f,  50.0f, 100.0f); /* scaleDown (shrinks) */

    /* 3. Small landscape (40x20) & small portrait (20x40) inside 100x100: scaleDown does NOT upscale, contain DOES. */
    vv_check_rect_(lnv_wvv_compute_fit_rect_(box,  40.0f,  20.0f, 0u),  10.0f,  45.0f, 100.0f,  50.0f); /* contain upscales */
    vv_check_rect_(lnv_wvv_compute_fit_rect_(box,  40.0f,  20.0f, 4u),  40.0f,  60.0f,  40.0f,  20.0f); /* scaleDown keeps 1:1 */
    vv_check_rect_(lnv_wvv_compute_fit_rect_(box,  20.0f,  40.0f, 0u),  35.0f,  20.0f,  50.0f, 100.0f); /* contain upscales */
    vv_check_rect_(lnv_wvv_compute_fit_rect_(box,  20.0f,  40.0f, 4u),  50.0f,  50.0f,  20.0f,  40.0f); /* scaleDown keeps 1:1 */
}

LNV_TEST_SUITE(ui_video_view) = {
    {"ui.video_view.lifecycle_and_props", test_video_view_lifecycle_and_props},
    {"ui.video_view.fit_rect_math", test_video_view_fit_rect_math},
    {"ui.video_view.synthetic_yuv_and_stale_guard", test_video_view_synthetic_yuv_and_stale_guard},
    {"ui.video_view.subtitles_zero_alloc_and_limits", test_video_view_subtitles_zero_alloc_and_limits},
};
LNV_TEST_SUITE_COUNT(ui_video_view);
