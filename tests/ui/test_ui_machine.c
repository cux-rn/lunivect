/*
 * Lunivect UI tests - translateX, translateY, rotate, scale of every node, and state machines (T6-PAR-10, RFC-0058).
 * SPDX-License-Identifier: MIT
 */
#include "ui_internal.h"
#include "ui_gpu.h"
#include "lnv_test.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

enum { SM_W = 240, SM_H = 180, SM_PITCH = 1024 };

typedef struct SmFx_ {
    LnvContext *ctx;
    LnvGpuDevice *dev;
    LnvRender2D *r2d;
    LnvUi *ui;
    LnvGpuTexture tex;
    LnvGpuBuffer rb;
    uint8_t *px;
    int64_t now_ns;
    LnvNode page;
} SmFx_;

static LnvValue sm_len(float dip)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_LENGTH;
    v.u.length = lnv_length_dp(dip);
    return v;
}

static LnvValue sm_xf(LnvMat3 m)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_TRANSFORM;
    v.u.transform = m;
    return v;
}

static void sm_set(SmFx_ *f, LnvNode n, LnvPropId id, LnvValue v) { LNV_CHECK_OK(lnv_node_set(f->ui, n, id, &v)); }
static void sm_num(SmFx_ *f, LnvNode n, LnvPropId id, float x) { sm_set(f, n, id, lnv_value_float(x)); }

static float sm_get(const SmFx_ *f, LnvNode n, LnvPropId id)
{
    LnvValue v;
    if (lnv_node_get(f->ui, n, id, &v) != LNV_OK || v.type != LNV_VALUE_FLOAT) return NAN;
    return v.u.f;
}

static LnvNode sm_add(SmFx_ *f, LnvNode parent, LnvWidgetClassId cls, LnvRect at)
{
    LnvNode n = {0u};
    LNV_CHECK_OK(lnv_node_create(f->ui, cls, &n));
    sm_set(f, n, LNV_PROP_WIDTH, sm_len(at.w));
    sm_set(f, n, LNV_PROP_HEIGHT, sm_len(at.h));
    LNV_CHECK_OK(lnv_node_append(f->ui, parent, n));
    sm_set(f, n, LNV_PROP_ABSOLUTE_LEFT, sm_len(at.x));
    sm_set(f, n, LNV_PROP_ABSOLUTE_TOP, sm_len(at.y));
    return n;
}

static void sm_ground(SmFx_ *f, LnvNode n, LnvColor8 c) { sm_set(f, n, LNV_PROP_BACKGROUND, lnv_value_brush(lnv_paint_solid(c))); }

static bool sm_open(SmFx_ *f, bool gpu)
{
    LnvUiDesc ud = lnv_ui_desc_default();
    memset(f, 0, sizeof(*f));
    f->now_ns = 1000LL * LNV_NS_PER_MS;
    if (lnv_context_create(NULL, &f->ctx) != LNV_OK) return false;
#if defined(LNV_GPU_HAS_D3D11) || defined(LNV_GPU_HAS_VULKAN) || defined(LNV_GPU_HAS_METAL)
    if (gpu) {
        LnvGpuDeviceDesc dd = ui_test_gpu_desc();
        LnvGpuTextureDesc td = lnv_gpu_texture_desc_default();
        LnvGpuBufferDesc bd;
        if (lnv_gpu_device_create(f->ctx, &dd, &f->dev) != LNV_OK || lnv_render2d_create(f->dev, NULL, &f->r2d) != LNV_OK) return false;
        td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
        td.width = SM_W;
        td.height = SM_H;
        td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
        memset(&bd, 0, sizeof(bd));
        bd.size = (uint32_t)sizeof(bd);
        bd.byte_size = (uint64_t)SM_PITCH * SM_H;
        bd.usage = LNV_GPU_BUFFER_COPY_DST;
        bd.memory = LNV_GPU_MEMORY_READBACK;
        if (lnv_gpu_texture_create(f->dev, &td, NULL, &f->tex) != LNV_OK || lnv_gpu_buffer_create(f->dev, &bd, NULL, &f->rb) != LNV_OK) return false;
        f->px = (uint8_t *)calloc(SM_PITCH, SM_H);
        if (f->px == NULL) return false;
        ud.render2d = f->r2d;
    }
#else
    if (gpu) return false;
#endif
    if (lnv_ui_create(f->ctx, &ud, &f->ui) != LNV_OK) return false;
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(f->ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED));
    sm_ground(f, lnv_ui_root(f->ui), lnv_color8(0u, 0u, 0u, 255u));
    LNV_CHECK_OK(lnv_node_create(f->ui, LNV_WIDGET_ABSOLUTE, &f->page));
    LNV_CHECK_OK(lnv_node_append(f->ui, lnv_ui_root(f->ui), f->page));
    return true;
}

static void sm_close(SmFx_ *f)
{
    if (f->ui != NULL) lnv_ui_destroy(f->ui);
    free(f->px);
    if (f->rb.id != 0u) lnv_gpu_buffer_destroy(f->dev, f->rb);
    if (f->tex.id != 0u) lnv_gpu_texture_destroy(f->dev, f->tex);
    if (f->r2d != NULL) lnv_render2d_destroy(f->r2d);
    if (f->dev != NULL) lnv_gpu_device_destroy(f->dev);
    lnv_context_destroy(f->ctx);
}

static void sm_step_ns(SmFx_ *f, int64_t ns)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    f->now_ns += ns;
    fi.width = (float)SM_W;
    fi.height = (float)SM_H;
    fi.time_ns = f->now_ns;
    LNV_CHECK_OK(lnv_ui_begin_frame(f->ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(f->ui));
}

static void sm_step(SmFx_ *f, int ms) { sm_step_ns(f, ms * LNV_NS_PER_MS); }

static void sm_draw(SmFx_ *f, uint8_t *out)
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
    reg.width = SM_W;
    reg.height = SM_H;
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f->dev, &cmd) == LNV_OK);
    lnv_gpu_cmd_copy_texture_to_buffer(cmd, f->tex, &reg, f->rb, 0u, SM_PITCH);
    LNV_REQUIRE(lnv_gpu_submit(f->dev, cmd) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_end_frame(f->dev) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_wait_idle(f->dev) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_buffer_read(f->dev, f->rb, 0u, f->px, (uint64_t)SM_PITCH * SM_H) == LNV_OK);
    memcpy(out, f->px, (size_t)SM_PITCH * SM_H);
}

/* ==== The four properties (§9) =============================================================== */

typedef struct SmBox_ {
    LnvNode box, inner;
} SmBox_;

static SmBox_ sm_box(SmFx_ *f)
{
    SmBox_ b;
    b.box = sm_add(f, f->page, LNV_WIDGET_ABSOLUTE, lnv_rect(70.0f, 50.0f, 90.0f, 60.0f));
    b.inner = sm_add(f, b.box, LNV_WIDGET_ABSOLUTE, lnv_rect(10.0f, 5.0f, 30.0f, 20.0f));
    sm_ground(f, b.box, lnv_color8(200u, 60u, 40u, 255u));
    sm_ground(f, b.inner, lnv_color8(30u, 180u, 220u, 255u));
    return b;
}

typedef struct SmMove_ {
    float x, y, turn, scale;
    bool own;                     /* and a `transform` of its own inside of that */
    LnvVec2 origin;
} SmMove_;

static const SmMove_ sm_moves[] = {
    {12.0f, -7.0f, 0.0f, 1.0f, false, {0.5f, 0.5f}}, {0.0f, 0.0f, 30.0f, 1.0f, false, {0.5f, 0.5f}},
    {0.0f, 0.0f, 0.0f, 0.6f, false, {0.5f, 0.5f}},   {9.0f, 14.0f, -40.0f, 1.3f, false, {0.0f, 1.0f}},
    {5.0f, 3.0f, 75.0f, 0.8f, true, {0.25f, 0.5f}},  {0.0f, 0.0f, 0.0f, -1.0f, true, {0.5f, 0.5f}},
};

static LnvMat3 sm_own(void) { return lnv_mat3_mul(lnv_mat3_translate(6.0f, -4.0f), lnv_mat3_scale(1.2f, 0.7f)); }

static void sm_move(SmFx_ *f, LnvNode n, const SmMove_ *m, bool as_one)
{
    LnvValue at;
    memset(&at, 0, sizeof(at));
    at.type = LNV_VALUE_POINT;
    at.u.vec2 = m->origin;
    sm_set(f, n, LNV_PROP_TRANSFORM_ORIGIN, at);
    if (as_one) {
        LnvMat3 all = lnv_mat3_mul(lnv_mat3_translate(m->x, m->y),
                                   lnv_mat3_mul(lnv_mat3_rotate(m->turn * 3.14159265358979f / 180.0f), lnv_mat3_scale(m->scale, m->scale)));
        sm_set(f, n, LNV_PROP_TRANSFORM, sm_xf(m->own ? lnv_mat3_mul(all, sm_own()) : all));
        return;
    }
    sm_num(f, n, LNV_PROP_TRANSLATE_X, m->x);
    sm_num(f, n, LNV_PROP_TRANSLATE_Y, m->y);
    sm_num(f, n, LNV_PROP_ROTATE, m->turn);
    sm_num(f, n, LNV_PROP_SCALE, m->scale);
    if (m->own) sm_set(f, n, LNV_PROP_TRANSFORM, sm_xf(sm_own()));
}

/* The same as one `transform` made of them, for the picture, the pointer and a screen reader. */
static void test_move_same_as_transform(void)
{
    size_t k;
    for (k = 0u; k < sizeof(sm_moves) / sizeof(sm_moves[0]); ++k) {
        SmFx_ f[2];
        SmBox_ b[2];
        uint8_t *px[2];
        int i, x, y, worst = 0, hits = 0;
        for (i = 0; i < 2; ++i) {
            const bool ok = sm_open(&f[i], true);
            LNV_REQUIRE(ok);
            b[i] = sm_box(&f[i]);
            sm_move(&f[i], b[i].box, &sm_moves[k], i == 1);
            sm_step(&f[i], 16);
            px[i] = (uint8_t *)calloc(SM_PITCH, SM_H);
            LNV_REQUIRE(px[i] != NULL);
            sm_draw(&f[i], px[i]);
        }
        for (y = 0; y < SM_H; ++y) {
            for (x = 0; x < SM_W; ++x) {
                const uint8_t *a = px[0] + y * SM_PITCH + x * 4, *c = px[1] + y * SM_PITCH + x * 4;
                int j;
                for (j = 0; j < 3; ++j) worst = abs(a[j] - c[j]) > worst ? abs(a[j] - c[j]) : worst;
            }
        }
        LNV_CHECK(worst <= 2);
        for (y = 1; y < SM_H; y += 3) {
            for (x = 1; x < SM_W; x += 3) {
                const LnvVec2 at = lnv_vec2((float)x + 0.37f, (float)y + 0.41f);
                const uint64_t a = lnv_ui_hit_test(f[0].ui, at).id, c = lnv_ui_hit_test(f[1].ui, at).id;
                LNV_CHECK((a == b[0].box.id) == (c == b[1].box.id) && (a == b[0].inner.id) == (c == b[1].inner.id));
                hits += a == b[0].inner.id;
            }
        }
        LNV_CHECK(hits > 10);
        for (i = 0; i < 2; ++i) {
            free(px[i]);
            sm_close(&f[i]);
        }
    }
}

static bool sm_hits(SmFx_ *f, LnvNode n, float x, float y) { return lnv_ui_hit_test(f->ui, lnv_vec2(x, y)).id == n.id; }

/* Whichever layer the value comes from, and none is left behind when it goes. */
static void test_move_layers(void)
{
    SmFx_ f;
    LnvNode n;
    LnvAnim a = {0u};
    const LnvValue far_away = lnv_value_float(100.0f);
    const LnvAnimValue none = lnv_anim_value_f32(0.0f), all = lnv_anim_value_f32(100.0f);
    LnvAnimDesc d;
    const bool ok = sm_open(&f, false);
    LNV_REQUIRE(ok);
    n = sm_add(&f, f.page, LNV_WIDGET_PANEL, lnv_rect(20.0f, 20.0f, 40.0f, 40.0f));
    sm_ground(&f, n, lnv_color8(200u, 60u, 40u, 255u));
    sm_step(&f, 16);
    LNV_CHECK(sm_hits(&f, n, 40.0f, 40.0f) && !sm_hits(&f, n, 140.0f, 40.0f));
    /* set here */
    sm_set(&f, n, LNV_PROP_TRANSLATE_X, far_away);
    LNV_CHECK(!sm_hits(&f, n, 40.0f, 40.0f) && sm_hits(&f, n, 140.0f, 40.0f)); /* at once, without a layout */
    LNV_CHECK_OK(lnv_node_clear(f.ui, n, LNV_PROP_TRANSLATE_X));
    LNV_CHECK(sm_hits(&f, n, 40.0f, 40.0f) && !sm_hits(&f, n, 140.0f, 40.0f));
    /* a style */
    {
        LnvStyleSetter set;
        LnvStyleRule rule;
        LnvThemeDesc td = lnv_theme_desc_default();
        LnvTheme *base = NULL, *theme = NULL;
        memset(&set, 0, sizeof(set));
        memset(&rule, 0, sizeof(rule));
        set.property = "translateX";
        set.value = far_away;
        rule.style_class = "moved";
        rule.setters = &set;
        rule.setter_count = 1u;
        LNV_REQUIRE(lnv_theme_create_builtin(f.ctx, LNV_BUILTIN_THEME_LIGHT, NULL, &base) == LNV_OK);
        td.base = base;
        td.rules = &rule;
        td.rule_count = 1u;
        LNV_REQUIRE(lnv_theme_create(f.ctx, &td, &theme) == LNV_OK);
        LNV_CHECK_OK(lnv_ui_set_theme(f.ui, theme));
        lnv_theme_release(theme);
        lnv_theme_release(base);
    }
    LNV_CHECK_OK(lnv_node_add_class(f.ui, n, "moved"));
    sm_step(&f, 16);
    LNV_CHECK(!sm_hits(&f, n, 40.0f, 40.0f) && sm_hits(&f, n, 140.0f, 40.0f));
    LNV_CHECK_OK(lnv_node_remove_class(f.ui, n, "moved"));
    sm_step(&f, 16);
    LNV_CHECK(sm_hits(&f, n, 40.0f, 40.0f) && !sm_hits(&f, n, 140.0f, 40.0f));
    /* an animation */
    memset(&d, 0, sizeof(d));
    d.size = (uint32_t)sizeof(d);
    d.from = none;
    d.to = all;
    d.duration_ns = 100 * LNV_NS_PER_MS;
    d.easing = lnv_easing_preset(LNV_EASE_LINEAR);
    LNV_CHECK_OK(lnv_node_animate(f.ui, n, LNV_PROP_TRANSLATE_X, &d, &a));
    sm_step(&f, 0);
    sm_step(&f, 95);
    LNV_CHECK_NEAR(sm_get(&f, n, LNV_PROP_TRANSLATE_X), 95.0f, 0.5f);
    LNV_CHECK(!sm_hits(&f, n, 40.0f, 40.0f) && sm_hits(&f, n, 134.0f, 40.0f));
    sm_step(&f, 10);
    LNV_CHECK(sm_hits(&f, n, 40.0f, 40.0f) && !sm_hits(&f, n, 134.0f, 40.0f));
    /* nothing of it with a size of 0 */
    sm_num(&f, n, LNV_PROP_SCALE, 0.0f);
    LNV_CHECK(!sm_hits(&f, n, 40.0f, 40.0f));
    sm_num(&f, n, LNV_PROP_SCALE, 1.0f);
    LNV_CHECK(sm_hits(&f, n, 40.0f, 40.0f));
    sm_close(&f);
}

/* The default of a class of the application. */
static void test_move_class_default(void)
{
    SmFx_ f;
    LnvNode n;
    LnvWidgetClassId cls = 0u;
    LnvPropertyDesc p;
    LnvWidgetClassDesc cd = lnv_widget_class_desc_default();
    const bool ok = sm_open(&f, false);
    LNV_REQUIRE(ok);
    memset(&p, 0, sizeof(p));
    p.name = "translateX";
    p.type = LNV_VALUE_FLOAT;
    p.default_value = lnv_value_float(100.0f);
    p.flags = LNV_PROP_AFFECTS_RENDER | LNV_PROP_ANIMATABLE;
    cd.name = "Shifted";
    cd.base = "Absolute";
    cd.properties = &p;
    cd.property_count = 1u;
    LNV_REQUIRE(lnv_ui_register_widget(f.ui, &cd, &cls) == LNV_OK);
    n = sm_add(&f, f.page, cls, lnv_rect(20.0f, 20.0f, 40.0f, 40.0f));
    sm_ground(&f, n, lnv_color8(200u, 60u, 40u, 255u));
    sm_step(&f, 16);
    LNV_CHECK(!sm_hits(&f, n, 40.0f, 40.0f) && sm_hits(&f, n, 140.0f, 40.0f));
    sm_close(&f);
}

LNV_TEST_SUITE(ui_machine) = {
    {"ui.move.same_as_transform", test_move_same_as_transform},
    {"ui.move.layers", test_move_layers},
    {"ui.move.class_default", test_move_class_default},
};
LNV_TEST_SUITE_COUNT(ui_machine);
