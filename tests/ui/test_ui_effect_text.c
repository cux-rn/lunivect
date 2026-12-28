/*
 * Lunivect UI tests - EffectText widget: fill, outline, reveal, marquee (T6-FX-07, RFC-0048 §3).
 * SPDX-License-Identifier: MIT
 */
#include "ui_internal.h"
#include "lnv_test.h"
#include "test_synth_font.h"
#include "lunivect/ui_pro.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

static void test_et_register_defaults_and_inherit(void)
{
    LnvTrackingAllocator tracker;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode et = {0u};
    LnvValue v;
    LnvSemanticInfo si;
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();

    lnv_tracking_allocator_init(&tracker, lnv_default_allocator());
    cd.allocator = &tracker.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);

    /* Standalone registration auto-registers base Text. */
    LNV_CHECK_OK(lnv_ui_register_widget_effect_text(ui));
    LNV_CHECK_EQ_INT(lnv_ui_register_widget_effect_text(ui), LNV_ERR_ALREADY_EXISTS);
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_PRO));

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_EFFECT_TEXT, &et) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), et));
    LNV_CHECK_OK(lnv_node_set_string(ui, et, LNV_PROP_TEXT, "Hello Effects"));

    /* Defaults from RFC-0048 §3. */
    LNV_CHECK_OK(lnv_node_get(ui, et, LNV_PROP_TEXT_OUTLINE_WIDTH, &v));
    LNV_CHECK(v.type == LNV_VALUE_FLOAT && v.u.f == 0.0f);
    LNV_CHECK_OK(lnv_node_get(ui, et, LNV_PROP_TEXT_OUTLINE_COLOR, &v));
    LNV_CHECK(v.type == LNV_VALUE_COLOR && v.u.color.r == 0u && v.u.color.g == 0u && v.u.color.b == 0u && v.u.color.a == 255u);
    LNV_CHECK_OK(lnv_node_get(ui, et, LNV_PROP_TEXT_REVEAL, &v));
    LNV_CHECK(v.type == LNV_VALUE_FLOAT && v.u.f == 1.0f);
    LNV_CHECK_OK(lnv_node_get(ui, et, LNV_PROP_TEXT_REVEAL_MODE, &v));
    LNV_CHECK(v.type == LNV_VALUE_ENUM && v.u.bits == LNV_PROP_TEXT_REVEAL_MODE_TYPE);
    LNV_CHECK_OK(lnv_node_get(ui, et, LNV_PROP_TEXT_REST_COLOR, &v));
    LNV_CHECK(v.type == LNV_VALUE_COLOR && v.u.color.a == 0u);
    LNV_CHECK_OK(lnv_node_get(ui, et, LNV_PROP_MARQUEE, &v));
    LNV_CHECK(v.type == LNV_VALUE_BOOL && !v.u.b);
    LNV_CHECK_OK(lnv_node_get(ui, et, LNV_PROP_MARQUEE_SPEED, &v));
    LNV_CHECK(v.type == LNV_VALUE_FLOAT && v.u.f == 40.0f);
    LNV_CHECK_OK(lnv_node_get(ui, et, LNV_PROP_MARQUEE_GAP, &v));
    LNV_CHECK(v.type == LNV_VALUE_FLOAT && v.u.f == 48.0f);

    /* Animatable properties accept lnv_node_animate_to. */
    {
        LnvValue to_w = lnv_value_float(4.0f);
        LnvValue to_c = lnv_value_color(lnv_color8(255u, 0u, 0u, 255u));
        LnvValue to_r = lnv_value_float(1.0f);
        LNV_CHECK_OK(lnv_node_animate_to(ui, et, LNV_PROP_TEXT_OUTLINE_WIDTH, &to_w, 200000000LL, lnv_easing_preset(LNV_EASE_LINEAR), NULL));
        LNV_CHECK_OK(lnv_node_animate_to(ui, et, LNV_PROP_TEXT_OUTLINE_COLOR, &to_c, 200000000LL, lnv_easing_preset(LNV_EASE_LINEAR), NULL));
        LNV_CHECK_OK(lnv_node_animate_to(ui, et, LNV_PROP_TEXT_REVEAL, &to_r, 200000000LL, lnv_easing_preset(LNV_EASE_LINEAR), NULL));
    }

    /* Semantics inherited from Text: role == TEXT and screen reader always sees full text. */
    fi.width = 240.0f;
    fi.height = 80.0f;
    fi.time_ns = 100000000LL;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
    memset(&si, 0, sizeof(si));
    si.size = (uint32_t)sizeof(si);
    {
        LnvSemanticId sid;
        sid.node = et;
        sid.sub_id = 0u;
        sid.reserved = 0u;
        LNV_CHECK_OK(lnv_ui_semantic_info(ui, sid, &si));
        LNV_CHECK_EQ_U64(si.base.role, LNV_ROLE_TEXT);
        LNV_CHECK(si.base.name != NULL && strcmp(si.base.name, "Hello Effects") == 0);
    }

    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
    {
        LnvAllocStats st;
        lnv_tracking_allocator_stats(&tracker, &st);
        LNV_CHECK_EQ_U64(st.live_bytes, 0u);
    }
    lnv_tracking_allocator_destroy(&tracker);
}

#define ET_W 200u
#define ET_H 80u
#define ET_PITCH 1024u /* 200 * 4 rounded up to 256 */

typedef struct EtGpuFx {
    LnvTrackingAllocator tracker;
    LnvContext *ctx;
    LnvGpuDevice *dev;
    LnvRender2D *r2d;
    LnvTextEngine *teng;
    LnvFontCollection *fcol;
    uint8_t *ttf;
    LnvUi *ui;
    LnvGpuTexture rt;
    LnvGpuBuffer rb;
    uint8_t *px;
    int64_t now_ns;
} EtGpuFx;

static void et_gpu_close(EtGpuFx *f)
{
    if (f->dev != NULL) (void)lnv_gpu_wait_idle(f->dev);
    if (f->ui != NULL) lnv_ui_destroy(f->ui);
    if (f->fcol != NULL) lnv_font_collection_release(f->fcol);
    if (f->teng != NULL) lnv_text_engine_destroy(f->teng);
    if (f->dev != NULL) {
        if (f->rb.id != 0u) lnv_gpu_buffer_destroy(f->dev, f->rb);
        if (f->rt.id != 0u) lnv_gpu_texture_destroy(f->dev, f->rt);
        if (f->r2d != NULL) lnv_render2d_destroy(f->r2d);
        lnv_gpu_device_destroy(f->dev);
    }
    if (f->ctx != NULL) {
        LnvAllocStats st;
        lnv_context_destroy(f->ctx);
        lnv_tracking_allocator_stats(&f->tracker, &st);
        LNV_CHECK_EQ_U64(st.live_bytes, 0u);
        lnv_tracking_allocator_destroy(&f->tracker);
    }
    free(f->ttf);
    free(f->px);
    memset(f, 0, sizeof(*f));
}

static bool et_gpu_open(EtGpuFx *f)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();
    LnvGpuTextureDesc td;
    LnvGpuBufferDesc bd;
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvFontSource fsrc;
    LnvFontCollectionDesc fcd = lnv_font_collection_desc_default();
    size_t ttf_sz = 0u;

    memset(f, 0, sizeof(*f));
    f->px = (uint8_t *)calloc(ET_PITCH, ET_H);
    if (f->px == NULL) return false;
    lnv_tracking_allocator_init(&f->tracker, lnv_default_allocator());
    cd.allocator = &f->tracker.iface;
    if (lnv_context_create(&cd, &f->ctx) != LNV_OK) { et_gpu_close(f); return false; }
    dd.backend = LNV_GPU_BACKEND_AUTO;
    dd.flags = LNV_GPU_DEVICE_SOFTWARE;
    if (lnv_gpu_device_create(f->ctx, &dd, &f->dev) != LNV_OK ||
        lnv_render2d_create(f->dev, NULL, &f->r2d) != LNV_OK ||
        lnv_text_engine_create(f->ctx, NULL, &f->teng) != LNV_OK) {
        et_gpu_close(f);
        return false;
    }
    f->ttf = lnv_build_synth_multiscript_ttf("EtFont", &ttf_sz);
    memset(&fsrc, 0, sizeof(fsrc));
    fsrc.data = f->ttf;
    fsrc.data_size = ttf_sz;
    fcd.sources = &fsrc;
    fcd.source_count = 1u;
    fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
    if (lnv_font_collection_create(f->teng, &fcd, &f->fcol) != LNV_OK) { et_gpu_close(f); return false; }

    ud.render2d = f->r2d;
    ud.text = f->teng;
    ud.fonts = f->fcol;
    if (lnv_ui_create(f->ctx, &ud, &f->ui) != LNV_OK ||
        lnv_ui_register_builtin_widgets(f->ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) != LNV_OK ||
        lnv_ui_register_widget_effect_text(f->ui) != LNV_OK) {
        et_gpu_close(f);
        return false;
    }
    {
        LnvValue bg = lnv_value_brush(lnv_paint_solid(lnv_color8(0u, 0u, 0u, 255u)));
        (void)lnv_node_set(f->ui, lnv_ui_root(f->ui), LNV_PROP_BACKGROUND, &bg);
    }
    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.width = ET_W;
    td.height = ET_H;
    td.mip_levels = 1u;
    td.sample_count = 1u;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = (uint64_t)ET_PITCH * ET_H;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    if (lnv_gpu_texture_create(f->dev, &td, NULL, &f->rt) != LNV_OK ||
        lnv_gpu_buffer_create(f->dev, &bd, NULL, &f->rb) != LNV_OK) {
        et_gpu_close(f);
        return false;
    }
    return true;
}

static void et_gpu_draw(EtGpuFx *f, int64_t dt_ms)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    LnvRender2DTarget t;
    LnvCanvas *c = NULL;
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuTextureRegion reg;

    f->now_ns += dt_ms * 1000000LL;
    fi.width = (float)ET_W;
    fi.height = (float)ET_H;
    fi.time_ns = f->now_ns;
    LNV_CHECK_OK(lnv_ui_begin_frame(f->ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(f->ui));

    memset(&t, 0, sizeof(t));
    t.size = (uint32_t)sizeof(t);
    t.texture = f->rt;
    t.load = LNV_GPU_LOAD_CLEAR;
    t.clear_color = lnv_color8(0u, 0u, 0u, 255u);
    t.content_scale = 1.0f;
    LNV_CHECK_OK(lnv_gpu_begin_frame(f->dev, NULL));
    LNV_CHECK_OK(lnv_render2d_begin(f->r2d, &t, &c));
    LNV_CHECK_OK(lnv_ui_draw(f->ui, c));
    LNV_CHECK_OK(lnv_render2d_end(f->r2d, c, NULL));
    LNV_CHECK_OK(lnv_gpu_end_frame(f->dev));

    LNV_CHECK_OK(lnv_gpu_begin_frame(f->dev, NULL));
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f->dev, &cmd) == LNV_OK);
    memset(&reg, 0, sizeof(reg));
    reg.width = ET_W;
    reg.height = ET_H;
    lnv_gpu_cmd_copy_texture_to_buffer(cmd, f->rt, &reg, f->rb, 0u, ET_PITCH);
    LNV_CHECK_OK(lnv_gpu_submit(f->dev, cmd));
    LNV_CHECK_OK(lnv_gpu_end_frame(f->dev));
    LNV_CHECK_OK(lnv_gpu_wait_idle(f->dev));
    LNV_CHECK_OK(lnv_gpu_buffer_read(f->dev, f->rb, 0u, f->px, (uint64_t)ET_PITCH * ET_H));
}

static const uint8_t *et_px(const EtGpuFx *f, uint32_t x, uint32_t y)
{
    return f->px + (size_t)y * ET_PITCH + (size_t)x * 4u;
}

static void test_et_gradient_and_outline_pixels(void)
{
    EtGpuFx f;
    LnvNode et = {0u};
    LnvGradientStop stops[2];
    LnvPaint brush;
    uint32_t x, y;
    int left_red = 0, right_blue = 0, red_outline = 0, white_core = 0;

    if (!et_gpu_open(&f)) return;
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_EFFECT_TEXT, &et) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), et));
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, et, LNV_PROP_H_ALIGN, LNV_PROP_H_ALIGN_START));
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, et, LNV_PROP_V_ALIGN, LNV_PROP_V_ALIGN_START));
    LNV_CHECK_OK(lnv_node_set_string(f.ui, et, LNV_PROP_FONT_FAMILY, "EtFont"));
    LNV_CHECK_OK(lnv_node_set_float(f.ui, et, LNV_PROP_FONT_SIZE, 36.0f));
    LNV_CHECK_OK(lnv_node_set_string(f.ui, et, LNV_PROP_TEXT, "MMMM"));
    {
        LnvValue vm = lnv_value_thickness(lnv_thickness(16.0f, 16.0f, 0.0f, 0.0f));
        LNV_CHECK_OK(lnv_node_set(f.ui, et, LNV_PROP_MARGIN, &vm));
    }

    /* 1. Gradient textPaint spans the whole text: red on left, blue on right. */
    et_gpu_draw(&f, 16);
    {
        LnvRect b = lnv_node_bounds(f.ui, et);
        LnvValue vb;
        uint32_t mid_x = (uint32_t)(b.x + b.w * 0.5f);
        stops[0].offset = 0.0f; stops[0].color = lnv_color8(255u, 0u, 0u, 255u);
        stops[1].offset = 1.0f; stops[1].color = lnv_color8(0u, 0u, 255u, 255u);
        memset(&brush, 0, sizeof(brush));
        brush.kind = LNV_PAINT_LINEAR_GRADIENT;
        brush.p0 = lnv_vec2(0.0f, 0.0f);
        brush.p1 = lnv_vec2(b.w, 0.0f);
        brush.stops = stops;
        brush.stop_count = 2u;
        brush.spread = LNV_GRADIENT_PAD;
        vb = lnv_value_brush(brush);
        LNV_CHECK_OK(lnv_node_set(f.ui, et, LNV_PROP_TEXT_PAINT, &vb));
        et_gpu_draw(&f, 16);
        for (y = 0u; y < ET_H; ++y) {
            for (x = 0u; x < ET_W; ++x) {
                const uint8_t *p = et_px(&f, x, y);
                if (x < mid_x && p[0] > 160u && p[2] < 80u) left_red++;
                else if (x > mid_x && p[2] > 160u && p[0] < 80u) right_blue++;
            }
        }
        LNV_CHECK(left_red > 30);
        LNV_CHECK(right_blue > 30);
    }

    /* 2. Outline stroke (red, 4 DIP) around white foreground text; even with a filter layer,
     * the outline outside the widget box is preserved. */
    {
        LnvValue vc = lnv_value_brush(lnv_paint_solid(lnv_color8(0u, 0u, 0u, 0u)));
        LNV_CHECK_OK(lnv_node_set(f.ui, et, LNV_PROP_TEXT_PAINT, &vc));
    }
    LNV_CHECK_OK(lnv_node_set_color(f.ui, et, LNV_PROP_FOREGROUND, lnv_color8(255u, 255u, 255u, 255u)));
    LNV_CHECK_OK(lnv_node_set_float(f.ui, et, LNV_PROP_TEXT_OUTLINE_WIDTH, 4.0f));
    LNV_CHECK_OK(lnv_node_set_color(f.ui, et, LNV_PROP_TEXT_OUTLINE_COLOR, lnv_color8(240u, 20u, 20u, 255u)));
    {
        LnvFilterOp drop = lnv_filter_drop_shadow(lnv_vec2(0.0f, 2.0f), 2.0f, lnv_color8(0u, 0u, 180u, 180u));
        LnvValue vf = lnv_value_filters(&drop, 1u);
        LNV_CHECK_OK(lnv_node_set(f.ui, et, LNV_PROP_FILTER, &vf));
    }
    et_gpu_draw(&f, 16);
    for (y = 0u; y < ET_H; ++y) {
        for (x = 0u; x < ET_W; ++x) {
            const uint8_t *p = et_px(&f, x, y);
            if (p[0] > 180u && p[1] < 60u && p[2] < 60u) red_outline++;
            if (p[0] > 230u && p[1] > 230u && p[2] > 230u) white_core++;
        }
    }
    LNV_CHECK(red_outline > 40);
    LNV_CHECK(white_core > 40);

    et_gpu_close(&f);
}

static int et_count_rgb(const EtGpuFx *f, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1,
                        int r_min, int g_max, int b_max)
{
    uint32_t x, y;
    int n = 0;
    if (x1 > ET_W) x1 = ET_W;
    if (y1 > ET_H) y1 = ET_H;
    for (y = y0; y < y1; ++y) {
        for (x = x0; x < x1; ++x) {
            const uint8_t *p = et_px(f, x, y);
            if ((int)p[0] >= r_min && (int)p[1] <= g_max && (int)p[2] <= b_max) n++;
        }
    }
    return n;
}

static int et_count_grey(const EtGpuFx *f, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1)
{
    uint32_t x, y;
    int n = 0;
    if (x1 > ET_W) x1 = ET_W;
    if (y1 > ET_H) y1 = ET_H;
    for (y = y0; y < y1; ++y) {
        for (x = x0; x < x1; ++x) {
            const uint8_t *p = et_px(f, x, y);
            if (p[0] >= 70u && p[0] <= 150u && abs((int)p[0] - (int)p[1]) <= 12 && abs((int)p[0] - (int)p[2]) <= 12) {
                n++;
            }
        }
    }
    return n;
}

static int et_sum_r(const EtGpuFx *f, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1)
{
    uint32_t x, y;
    int sum = 0;
    if (x1 > ET_W) x1 = ET_W;
    if (y1 > ET_H) y1 = ET_H;
    for (y = y0; y < y1; ++y) {
        for (x = x0; x < x1; ++x) sum += (int)et_px(f, x, y)[0];
    }
    return sum;
}

static void test_et_reveal_modes(void)
{
    EtGpuFx f;
    LnvNode et = {0u};
    LnvRect b_full, b_half;
    LnvSemanticInfo si;
    LnvSemanticId sid;

    if (!et_gpu_open(&f)) return;
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_EFFECT_TEXT, &et) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), et));
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, et, LNV_PROP_H_ALIGN, LNV_PROP_H_ALIGN_START));
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, et, LNV_PROP_V_ALIGN, LNV_PROP_V_ALIGN_START));
    LNV_CHECK_OK(lnv_node_set_string(f.ui, et, LNV_PROP_FONT_FAMILY, "EtFont"));
    LNV_CHECK_OK(lnv_node_set_float(f.ui, et, LNV_PROP_FONT_SIZE, 24.0f));
    LNV_CHECK_OK(lnv_node_set_color(f.ui, et, LNV_PROP_FOREGROUND, lnv_color8(255u, 40u, 40u, 255u)));
    LNV_CHECK_OK(lnv_node_set_string(f.ui, et, LNV_PROP_TEXT, "MMMMMMMM"));
    {
        LnvValue vm = lnv_value_thickness(lnv_thickness(10.0f, 10.0f, 0.0f, 0.0f));
        LNV_CHECK_OK(lnv_node_set(f.ui, et, LNV_PROP_MARGIN, &vm));
    }

    /* Layout size and semantics are invariant to textReveal. */
    et_gpu_draw(&f, 16);
    b_full = lnv_node_bounds(f.ui, et);
    LNV_CHECK_OK(lnv_node_set_float(f.ui, et, LNV_PROP_TEXT_REVEAL, 0.5f));
    et_gpu_draw(&f, 16);
    b_half = lnv_node_bounds(f.ui, et);
    LNV_CHECK(fabsf(b_full.w - b_half.w) < 0.01f && fabsf(b_full.h - b_half.h) < 0.01f);
    memset(&si, 0, sizeof(si));
    si.size = (uint32_t)sizeof(si);
    sid.node = et; sid.sub_id = 0u; sid.reserved = 0u;
    LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, sid, &si));
    LNV_CHECK(si.base.name != NULL && strcmp(si.base.name, "MMMMMMMM") == 0);

    /* 1. type mode at 0.5: left half drawn red, right half blank. */
    {
        uint32_t mid = (uint32_t)(b_full.x + b_full.w * 0.5f);
        LNV_CHECK(et_count_rgb(&f, (uint32_t)b_full.x, 0u, mid, ET_H, 180, 90, 90) > 30);
        LNV_CHECK_EQ_INT(et_count_rgb(&f, mid + 2u, 0u, ET_W, ET_H, 40, 255, 255), 0);
    }

    /* 2. fade mode at 0.45: staggered window — early pieces brighter than late pieces. */
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, et, LNV_PROP_TEXT_REVEAL_MODE, LNV_PROP_TEXT_REVEAL_MODE_FADE));
    LNV_CHECK_OK(lnv_node_set_float(f.ui, et, LNV_PROP_TEXT_REVEAL, 0.45f));
    et_gpu_draw(&f, 16);
    {
        uint32_t x0 = (uint32_t)b_full.x;
        uint32_t q1 = (uint32_t)(b_full.x + b_full.w * 0.25f);
        uint32_t q3 = (uint32_t)(b_full.x + b_full.w * 0.75f);
        uint32_t x1 = (uint32_t)(b_full.x + b_full.w);
        int early = et_sum_r(&f, x0, 0u, q1, ET_H);
        int late = et_sum_r(&f, q3, 0u, x1, ET_H);
        LNV_CHECK(early > late * 2);
    }

    /* 3. rise mode at 0.45: ink extends downward past the resting baseline/box vs fade. */
    {
        uint32_t low_y = (uint32_t)(b_full.y + b_full.h) - 2u;
        int fade_low = et_sum_r(&f, (uint32_t)b_full.x, low_y, (uint32_t)(b_full.x + b_full.w), ET_H);
        int rise_low;
        LNV_CHECK_OK(lnv_node_set_enum(f.ui, et, LNV_PROP_TEXT_REVEAL_MODE, LNV_PROP_TEXT_REVEAL_MODE_RISE));
        LNV_CHECK_OK(lnv_node_set_float(f.ui, et, LNV_PROP_TEXT_REVEAL, 0.45f));
        et_gpu_draw(&f, 16);
        rise_low = et_sum_r(&f, (uint32_t)b_full.x, low_y, (uint32_t)(b_full.x + b_full.w), ET_H);
        LNV_CHECK_EQ_INT(fade_low, 0);
        LNV_CHECK(rise_low > 500);
    }

    /* 4. wipe mode (karaoke): LTR single line, multi-line proportional sweep, and RTL right-to-left sweep. */
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, et, LNV_PROP_TEXT_REVEAL_MODE, LNV_PROP_TEXT_REVEAL_MODE_WIPE));
    LNV_CHECK_OK(lnv_node_set_color(f.ui, et, LNV_PROP_TEXT_REST_COLOR, lnv_color8(110u, 110u, 110u, 255u)));
    LNV_CHECK_OK(lnv_node_set_float(f.ui, et, LNV_PROP_TEXT_REVEAL, 0.5f));
    et_gpu_draw(&f, 16);
    {
        uint32_t mid = (uint32_t)(b_full.x + b_full.w * 0.5f);
        LNV_CHECK(et_count_rgb(&f, (uint32_t)b_full.x, 0u, mid - 1u, ET_H, 180, 90, 90) > 30);
        LNV_CHECK_EQ_INT(et_count_grey(&f, (uint32_t)b_full.x, 0u, mid - 1u, ET_H), 0);
        LNV_CHECK(et_count_grey(&f, mid + 2u, 0u, ET_W, ET_H) > 30);
        LNV_CHECK_EQ_INT(et_count_rgb(&f, mid + 2u, 0u, ET_W, ET_H, 180, 90, 90), 0);
    }

    /* Multi-line karaoke: at reveal = 0.25, line 0 is half red/grey and line 1 is all grey;
     * at reveal = 0.75, line 0 is all red and line 1 is half red/grey. */
    LNV_CHECK_OK(lnv_node_set_string(f.ui, et, LNV_PROP_TEXT, "MMMM\nMMMM"));
    LNV_CHECK_OK(lnv_node_set_float(f.ui, et, LNV_PROP_TEXT_REVEAL, 0.25f));
    et_gpu_draw(&f, 16);
    {
        LnvRect bm = lnv_node_bounds(f.ui, et);
        uint32_t mid_y = (uint32_t)(bm.y + bm.h * 0.5f);
        LNV_CHECK(et_count_rgb(&f, 0u, 0u, ET_W, mid_y, 180, 90, 90) > 20);
        LNV_CHECK_EQ_INT(et_count_rgb(&f, 0u, mid_y + 1u, ET_W, ET_H, 180, 90, 90), 0);
        LNV_CHECK(et_count_grey(&f, 0u, mid_y + 1u, ET_W, ET_H) > 30);

        LNV_CHECK_OK(lnv_node_set_float(f.ui, et, LNV_PROP_TEXT_REVEAL, 0.75f));
        et_gpu_draw(&f, 16);
        LNV_CHECK_EQ_INT(et_count_grey(&f, 0u, 0u, ET_W, mid_y - 1u), 0);
        LNV_CHECK(et_count_rgb(&f, 0u, mid_y + 1u, ET_W, ET_H, 180, 90, 90) > 20);
        LNV_CHECK(et_count_grey(&f, 0u, mid_y + 1u, ET_W, ET_H) > 20);
    }

    /* RTL wipe sweeps from right to left. */
    LNV_CHECK_OK(lnv_node_set_string(f.ui, et, LNV_PROP_TEXT,
                                     "\xD8\xA8\xD8\xA8\xD8\xA8\xD8\xA8\xD8\xA8\xD8\xA8"));
    LNV_CHECK_OK(lnv_node_set_float(f.ui, et, LNV_PROP_TEXT_REVEAL, 0.5f));
    et_gpu_draw(&f, 16);
    {
        LnvRect br = lnv_node_bounds(f.ui, et);
        uint32_t mid_x = (uint32_t)(br.x + br.w * 0.5f);
        LNV_CHECK(et_count_grey(&f, (uint32_t)br.x, 0u, mid_x - 1u, ET_H) > 20);
        LNV_CHECK_EQ_INT(et_count_rgb(&f, (uint32_t)br.x, 0u, mid_x - 1u, ET_H, 180, 90, 90), 0);
        LNV_CHECK(et_count_rgb(&f, mid_x + 2u, 0u, ET_W, ET_H, 180, 90, 90) > 20);
        LNV_CHECK_EQ_INT(et_count_grey(&f, mid_x + 2u, 0u, ET_W, ET_H), 0);
    }

    et_gpu_close(&f);
}

static void test_et_marquee_clock_and_conditions(void)
{
    EtGpuFx f;
    LnvNode et = {0u};
    int64_t deadline = INT64_MAX;
    uint8_t *snap_start, *snap_mid;
    int diff_px = 0;
    uint32_t x, y;

    if (!et_gpu_open(&f)) return;
    snap_start = (uint8_t *)calloc(ET_PITCH, ET_H);
    snap_mid = (uint8_t *)calloc(ET_PITCH, ET_H);
    LNV_REQUIRE(snap_start != NULL && snap_mid != NULL);

    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_EFFECT_TEXT, &et) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), et));
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, et, LNV_PROP_H_ALIGN, LNV_PROP_H_ALIGN_START));
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, et, LNV_PROP_V_ALIGN, LNV_PROP_V_ALIGN_START));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, et, LNV_PROP_WIDTH, lnv_length_dp(100.0f)));
    LNV_CHECK_OK(lnv_node_set_string(f.ui, et, LNV_PROP_FONT_FAMILY, "EtFont"));
    LNV_CHECK_OK(lnv_node_set_float(f.ui, et, LNV_PROP_FONT_SIZE, 20.0f));
    LNV_CHECK_OK(lnv_node_set_color(f.ui, et, LNV_PROP_FOREGROUND, lnv_color8(255u, 255u, 255u, 255u)));
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, et, LNV_PROP_TEXT_WRAP, LNV_TEXT_WRAP_NONE));
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, et, LNV_PROP_TEXT_OVERFLOW, LNV_TEXT_OVERFLOW_ELLIPSIS));
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, et, LNV_PROP_MARQUEE, true));
    LNV_CHECK_OK(lnv_node_set_float(f.ui, et, LNV_PROP_MARQUEE_SPEED, 40.0f));
    LNV_CHECK_OK(lnv_node_set_float(f.ui, et, LNV_PROP_MARQUEE_GAP, 48.0f));

    /* 1. Short text that fits: marquee does nothing, needs_frame is false with INT64_MAX deadline. */
    LNV_CHECK_OK(lnv_node_set_string(f.ui, et, LNV_PROP_TEXT, "Hi"));
    et_gpu_draw(&f, 16);
    et_gpu_draw(&f, 16);
    deadline = 0;
    LNV_CHECK(!lnv_ui_needs_frame(f.ui, &deadline));
    LNV_CHECK(deadline == INT64_MAX);

    /* 2. Overflowing single-line text: 1.5 s pause (needs_frame false + exact deadline), then scrolls (needs_frame true). */
    LNV_CHECK_OK(lnv_node_set_string(f.ui, et, LNV_PROP_TEXT, "ABCDEFGHIJKLMNOPQRSTUVWXYZ"));
    et_gpu_draw(&f, 16); /* initializes marquee at t = now */
    et_gpu_draw(&f, 16); /* still inside 1.5 s pause */
    memcpy(snap_start, f.px, (size_t)ET_PITCH * ET_H);
    deadline = INT64_MAX;
    LNV_CHECK(!lnv_ui_needs_frame(f.ui, &deadline));
    LNV_CHECK(deadline > f.now_ns && deadline <= f.now_ns + 1500000000LL);

    /* Step past the 1.5 s initial pause -> scrolling begins and needs_frame becomes true. */
    et_gpu_draw(&f, 1600);
    LNV_CHECK(lnv_ui_needs_frame(f.ui, &deadline));

    /* Advance 500 ms while scrolling: pixels shift visibly (and both left/right edge fades are active). */
    et_gpu_draw(&f, 500);
    memcpy(snap_mid, f.px, (size_t)ET_PITCH * ET_H);
    for (y = 0u; y < ET_H; ++y) {
        for (x = 0u; x < 100u; ++x) {
            if (abs((int)snap_mid[(size_t)y * ET_PITCH + (size_t)x * 4u] -
                    (int)snap_start[(size_t)y * ET_PITCH + (size_t)x * 4u]) > 20) {
                diff_px++;
            }
        }
    }
    LNV_CHECK(diff_px > 40);

    /* 3. Disabled pauses marquee and stops requesting frames. */
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, et, LNV_PROP_ENABLED, false));
    et_gpu_draw(&f, 16);
    et_gpu_draw(&f, 16);
    deadline = 0;
    LNV_CHECK(!lnv_ui_needs_frame(f.ui, &deadline));
    LNV_CHECK(deadline == INT64_MAX);
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, et, LNV_PROP_ENABLED, true));
    et_gpu_draw(&f, 16);
    et_gpu_draw(&f, 16);
    LNV_CHECK(lnv_ui_needs_frame(f.ui, &deadline));

    /* 4. Window not drawn (update without draw) pauses marquee after one frame. */
    {
        LnvUiFrameInfo fi = lnv_ui_frame_info_default();
        f.now_ns += 16000000LL;
        fi.width = (float)ET_W; fi.height = (float)ET_H; fi.time_ns = f.now_ns;
        LNV_CHECK_OK(lnv_ui_begin_frame(f.ui, &fi));
        LNV_CHECK_OK(lnv_ui_update(f.ui));
        /* One more update without draw sees !marquee_drawn and stops. */
        f.now_ns += 16000000LL;
        fi.time_ns = f.now_ns;
        LNV_CHECK_OK(lnv_ui_begin_frame(f.ui, &fi));
        LNV_CHECK_OK(lnv_ui_update(f.ui));
        deadline = 0;
        LNV_CHECK(!lnv_ui_needs_frame(f.ui, &deadline));
        LNV_CHECK(deadline == INT64_MAX);
    }

    /* 5. Reduced motion disables marquee completely. */
    lnv_anim_driver_set_reduced_motion(f.ui->anim_driver, true);
    et_gpu_draw(&f, 16);
    et_gpu_draw(&f, 16);
    deadline = 0;
    LNV_CHECK(!lnv_ui_needs_frame(f.ui, &deadline));
    LNV_CHECK(deadline == INT64_MAX);
    lnv_anim_driver_set_reduced_motion(f.ui->anim_driver, false);

    /* 6. Multi-line text disables marquee. */
    LNV_CHECK_OK(lnv_node_set_string(f.ui, et, LNV_PROP_TEXT, "Line One Overflowing\nLine Two"));
    et_gpu_draw(&f, 16);
    et_gpu_draw(&f, 16);
    deadline = 0;
    LNV_CHECK(!lnv_ui_needs_frame(f.ui, &deadline));
    LNV_CHECK(deadline == INT64_MAX);

    free(snap_start);
    free(snap_mid);
    et_gpu_close(&f);
}

/* ---- Who waits, spaces, opacity, filters ------------------------------------------------------- */

static LnvNode et_node(EtGpuFx *f, const char *text, float size)
{
    LnvNode et = {0u};
    LnvValue m = lnv_value_thickness(lnv_thickness(16.0f, 16.0f, 0.0f, 0.0f));
    LNV_CHECK_OK(lnv_node_create(f->ui, LNV_WIDGET_EFFECT_TEXT, &et));
    LNV_CHECK_OK(lnv_node_append(f->ui, lnv_ui_root(f->ui), et));
    LNV_CHECK_OK(lnv_node_set_enum(f->ui, et, LNV_PROP_H_ALIGN, LNV_PROP_H_ALIGN_START));
    LNV_CHECK_OK(lnv_node_set_enum(f->ui, et, LNV_PROP_V_ALIGN, LNV_PROP_V_ALIGN_START));
    LNV_CHECK_OK(lnv_node_set(f->ui, et, LNV_PROP_MARGIN, &m));
    LNV_CHECK_OK(lnv_node_set_string(f->ui, et, LNV_PROP_FONT_FAMILY, "EtFont"));
    LNV_CHECK_OK(lnv_node_set_float(f->ui, et, LNV_PROP_FONT_SIZE, size));
    LNV_CHECK_OK(lnv_node_set_color(f->ui, et, LNV_PROP_FOREGROUND, lnv_color8(255u, 255u, 255u, 255u)));
    LNV_CHECK_OK(lnv_node_set_string(f->ui, et, LNV_PROP_TEXT, text));
    return et;
}

/* The greatest difference to `ref`, which becomes this picture if `keep`. */
static int et_differs(EtGpuFx *f, uint8_t *ref, bool keep)
{
    size_t i;
    int most = 0;
    for (i = 0u; i < (size_t)ET_PITCH * ET_H; ++i) {
        const int d = abs((int)f->px[i] - (int)ref[i]);
        if (d > most) most = d;
    }
    if (keep) memcpy(ref, f->px, (size_t)ET_PITCH * ET_H);
    return most;
}

static void et_mouse(EtGpuFx *f, float x, float y)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_POINTER_MOVE;
    ev.timestamp_ns = f->now_ns;
    ev.u.pointer.pointer_type = LNV_POINTER_MOUSE;
    ev.u.pointer.button = LNV_BUTTON_NONE;
    ev.u.pointer.x = x;
    ev.u.pointer.y = y;
    LNV_CHECK_OK(lnv_ui_push_event(f->ui, &ev));
}

static void test_et_marquee_waits(void)
{
    EtGpuFx f;
    LnvNode et;
    uint8_t *still, *last;
    int i;

    if (!et_gpu_open(&f)) return;
    still = (uint8_t *)calloc(ET_PITCH, ET_H);
    last = (uint8_t *)calloc(ET_PITCH, ET_H);
    LNV_REQUIRE(still != NULL && last != NULL);
    et = et_node(&f, "ABCDEFGHIJKLMNOPQRSTUVWXYZ", 20.0f);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, et, LNV_PROP_WIDTH, lnv_length_dp(100.0f)));
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, et, LNV_PROP_TEXT_WRAP, LNV_TEXT_WRAP_NONE));
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, et, LNV_PROP_TEXT_OVERFLOW, LNV_TEXT_OVERFLOW_ELLIPSIS));
    et_gpu_draw(&f, 16);
    (void)et_differs(&f, still, true);   /* with its ellipsis */
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, et, LNV_PROP_MARQUEE, true));
    for (i = 0; i < 4; ++i) et_gpu_draw(&f, 1000);
    LNV_CHECK(et_differs(&f, last, true) > 100);

    /* Under the pointer it stands still, however long; then it goes on from there, without a jump. */
    et_mouse(&f, 40.0f, 26.0f);
    et_gpu_draw(&f, 16);
    (void)et_differs(&f, last, true);
    et_gpu_draw(&f, 5000);
    LNV_CHECK_EQ_INT(et_differs(&f, last, true), 0);
    LNV_CHECK(!lnv_ui_needs_frame(f.ui, NULL));
    et_mouse(&f, 200.0f, 80.0f);
    et_gpu_draw(&f, 16);
    LNV_CHECK_EQ_INT(et_differs(&f, last, true), 0);
    LNV_CHECK(lnv_ui_needs_frame(f.ui, NULL));
    et_gpu_draw(&f, 1);
    et_gpu_draw(&f, 25);                 /* 40 DIP a second: one */
    LNV_CHECK(et_differs(&f, last, true) > 40);

    /* What can be selected does not run away from the pointer, and with less motion nothing runs: the ellipsis is back. */
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, et, LNV_PROP_SELECTABLE, true));
    et_gpu_draw(&f, 16);
    LNV_CHECK_EQ_INT(et_differs(&f, still, false), 0);
    et_gpu_draw(&f, 3000);
    LNV_CHECK(!lnv_ui_needs_frame(f.ui, NULL));
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, et, LNV_PROP_SELECTABLE, false));
    for (i = 0; i < 4; ++i) et_gpu_draw(&f, 1000);
    LNV_CHECK(et_differs(&f, still, false) > 100);
    lnv_anim_driver_set_reduced_motion(f.ui->anim_driver, true);
    et_gpu_draw(&f, 16);
    et_gpu_draw(&f, 16);
    LNV_CHECK_EQ_INT(et_differs(&f, still, false), 0);
    lnv_anim_driver_set_reduced_motion(f.ui->anim_driver, false);

    /* A new title starts at its beginning. */
    LNV_CHECK_OK(lnv_node_set_string(f.ui, et, LNV_PROP_TEXT, "NOPQRSTUVWXYZABCDEFGHIJKLM"));
    et_gpu_draw(&f, 16);
    et_gpu_draw(&f, 16);
    (void)et_differs(&f, last, true);
    et_gpu_draw(&f, 1400);
    LNV_CHECK_EQ_INT(et_differs(&f, last, true), 0);
    et_gpu_draw(&f, 200);
    LNV_CHECK(et_differs(&f, last, true) > 40);

    free(still);
    free(last);
    et_gpu_close(&f);
}

static void test_et_wipe_spaces_and_opacity(void)
{
    EtGpuFx f;
    LnvNode et;
    LnvRect b;
    LnvValue v;
    uint8_t *ref;
    uint32_t x, y;
    int grey = 0, red = 0, bad = 0;

    if (!et_gpu_open(&f)) return;
    ref = (uint8_t *)calloc(ET_PITCH, ET_H);
    LNV_REQUIRE(ref != NULL);

    /* Spaces take no time: half of it is the first word, wherever the second one is. */
    et = et_node(&f, "MM        MM", 16.0f);
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, et, LNV_PROP_TEXT_WRAP, LNV_TEXT_WRAP_NONE));
    LNV_CHECK_OK(lnv_node_set_color(f.ui, et, LNV_PROP_FOREGROUND, lnv_color8(255u, 40u, 40u, 255u)));
    LNV_CHECK_OK(lnv_node_set_color(f.ui, et, LNV_PROP_TEXT_REST_COLOR, lnv_color8(110u, 110u, 110u, 255u)));
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, et, LNV_PROP_TEXT_REVEAL_MODE, LNV_PROP_TEXT_REVEAL_MODE_WIPE));
    LNV_CHECK_OK(lnv_node_set_float(f.ui, et, LNV_PROP_TEXT_REVEAL, 0.5f));
    et_gpu_draw(&f, 16);
    b = lnv_node_bounds(f.ui, et);
    x = (uint32_t)(b.x + 0.5f * b.w);
    LNV_CHECK(et_count_rgb(&f, 0u, 0u, x, ET_H, 180, 90, 90) > 20);
    LNV_CHECK_EQ_INT(et_count_grey(&f, 0u, 0u, x, ET_H), 0);
    LNV_CHECK(et_count_grey(&f, x, 0u, ET_W, ET_H) > 20);
    LNV_CHECK_EQ_INT(et_count_rgb(&f, x, 0u, ET_W, ET_H, 180, 90, 90), 0);
    lnv_node_destroy(f.ui, et);

    /* Half visible in the middle of a wipe: its red outline is not seen through the white letters. */
    et = et_node(&f, "MMMM", 32.0f);
    LNV_CHECK_OK(lnv_node_set_float(f.ui, et, LNV_PROP_TEXT_OUTLINE_WIDTH, 4.0f));
    LNV_CHECK_OK(lnv_node_set_color(f.ui, et, LNV_PROP_TEXT_OUTLINE_COLOR, lnv_color8(255u, 0u, 0u, 255u)));
    LNV_CHECK_OK(lnv_node_set_color(f.ui, et, LNV_PROP_TEXT_REST_COLOR, lnv_color8(0u, 255u, 255u, 255u)));
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, et, LNV_PROP_TEXT_REVEAL_MODE, LNV_PROP_TEXT_REVEAL_MODE_WIPE));
    LNV_CHECK_OK(lnv_node_set_float(f.ui, et, LNV_PROP_TEXT_REVEAL, 0.5f));
    LNV_CHECK_OK(lnv_node_set_float(f.ui, et, LNV_PROP_OPACITY, 0.5f));
    et_gpu_draw(&f, 16);
    for (y = 0u; y < ET_H; ++y) {
        for (x = 0u; x < ET_W; ++x) {
            const uint8_t *p = et_px(&f, x, y);
            if (p[0] > 131u || p[1] > 131u || p[2] > 131u) bad++;
            if (p[1] >= 126u && p[0] >= 126u) grey++;
            if (p[1] <= 1u && p[0] >= 126u) red++;
        }
    }
    LNV_CHECK_EQ_INT(bad, 0);
    LNV_CHECK(grey > 40 && red > 40);
    LNV_CHECK(et_count_rgb(&f, 0u, 0u, ET_W, ET_H, 0, 255, 255) > 0);

    /* A filter does not cut off what is drawn beyond the box: the outline, and letters that come up. */
    LNV_CHECK_OK(lnv_node_set_float(f.ui, et, LNV_PROP_OPACITY, 1.0f));
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, et, LNV_PROP_TEXT_REVEAL_MODE, LNV_PROP_TEXT_REVEAL_MODE_RISE));
    LNV_CHECK_OK(lnv_node_set_float(f.ui, et, LNV_PROP_TEXT_OUTLINE_WIDTH, 24.0f));
    et_gpu_draw(&f, 16);
    (void)et_differs(&f, ref, true);
    {
        const LnvFilterOp far_shadow = lnv_filter_drop_shadow(lnv_vec2(0.0f, 900.0f), 0.0f, lnv_color8(0u, 255u, 0u, 255u));
        v = lnv_value_filters(&far_shadow, 1u);
        LNV_CHECK_OK(lnv_node_set(f.ui, et, LNV_PROP_FILTER, &v));
    }
    et_gpu_draw(&f, 16);
    LNV_CHECK(et_differs(&f, ref, false) <= 1);

    free(ref);
    et_gpu_close(&f);
}

LNV_TEST_SUITE(ui_effect_text) = {
    {"ui.effect_text.register_defaults_and_inherit", test_et_register_defaults_and_inherit},
    {"ui.effect_text.gradient_and_outline_pixels", test_et_gradient_and_outline_pixels},
    {"ui.effect_text.reveal_modes", test_et_reveal_modes},
    {"ui.effect_text.marquee_clock_and_conditions", test_et_marquee_clock_and_conditions},
    {"ui.effect_text.marquee_waits", test_et_marquee_waits},
    {"ui.effect_text.wipe_spaces_and_opacity", test_et_wipe_spaces_and_opacity},
};
LNV_TEST_SUITE_COUNT(ui_effect_text);
