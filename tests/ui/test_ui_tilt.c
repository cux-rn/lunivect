/*
 * Lunivect UI tests - TiltView and MirrorView (T6-FX-08, T6-FX-04b, RFC-0053 §3, §4).
 * SPDX-License-Identifier: MIT
 */
#include "ui_internal.h"
#include "lnv_test.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

enum { TV_W = 320, TV_H = 240, TV_PITCH = 1280 };

typedef struct TvFx_ {
    LnvContext *ctx;
    LnvGpuDevice *dev;
    LnvRender2D *r2d;
    LnvUi *ui;
    LnvGpuTexture tex;
    LnvGpuBuffer rb;
    uint8_t *px;
    int64_t now_ns;
} TvFx_;

static LnvValue tv_float(float f) { LnvValue v; memset(&v, 0, sizeof(v)); v.type = LNV_VALUE_FLOAT; v.u.f = f; return v; }
static LnvValue tv_len(float dip) { LnvValue v; memset(&v, 0, sizeof(v)); v.type = LNV_VALUE_LENGTH; v.u.length.value = dip; v.u.length.unit = LNV_UNIT_DP; return v; }

static void tv_set(TvFx_ *f, LnvNode n, LnvPropId id, LnvValue v) { LNV_CHECK_OK(lnv_node_set(f->ui, n, id, &v)); }

static bool tv_open(TvFx_ *f, bool gpu)
{
    LnvUiDesc ud = lnv_ui_desc_default();
    memset(f, 0, sizeof(*f));
    f->now_ns = 1000LL * LNV_NS_PER_MS;
    if (lnv_context_create(NULL, &f->ctx) != LNV_OK) return false;
#if defined(LNV_GPU_HAS_D3D11) || defined(LNV_GPU_HAS_VULKAN) || defined(LNV_GPU_HAS_METAL)
    if (gpu) {
        LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();
        LnvGpuTextureDesc td;
        LnvGpuBufferDesc bd;
#  if defined(LNV_GPU_HAS_D3D11)
        dd.backend = LNV_GPU_BACKEND_D3D11;
        dd.flags = LNV_GPU_DEVICE_SOFTWARE;
#  elif defined(LNV_GPU_HAS_VULKAN)
        dd.backend = LNV_GPU_BACKEND_VULKAN;
        dd.flags = LNV_GPU_DEVICE_SOFTWARE;
#  else
        dd.backend = LNV_GPU_BACKEND_METAL;
#  endif
        if (lnv_gpu_device_create(f->ctx, &dd, &f->dev) != LNV_OK || lnv_render2d_create(f->dev, NULL, &f->r2d) != LNV_OK) return false;
        memset(&td, 0, sizeof(td));
        td.size = (uint32_t)sizeof(td);
        td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
        td.width = TV_W;
        td.height = TV_H;
        td.mip_levels = td.sample_count = 1u;
        td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
        memset(&bd, 0, sizeof(bd));
        bd.size = (uint32_t)sizeof(bd);
        bd.byte_size = (uint64_t)TV_PITCH * TV_H;
        bd.usage = LNV_GPU_BUFFER_COPY_DST;
        bd.memory = LNV_GPU_MEMORY_READBACK;
        if (lnv_gpu_texture_create(f->dev, &td, NULL, &f->tex) != LNV_OK || lnv_gpu_buffer_create(f->dev, &bd, NULL, &f->rb) != LNV_OK) return false;
        f->px = (uint8_t *)calloc(TV_PITCH, TV_H);
        if (f->px == NULL) return false;
        ud.render2d = f->r2d;
    }
#else
    if (gpu) return false;
#endif
    if (lnv_ui_create(f->ctx, &ud, &f->ui) != LNV_OK) return false;
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(f->ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC));
    LNV_CHECK_OK(lnv_ui_register_widget_tilt_view(f->ui));
    LNV_CHECK_OK(lnv_ui_register_widget_mirror_view(f->ui));
    {
        const LnvValue black = lnv_value_brush(lnv_paint_solid(lnv_color8(0u, 0u, 0u, 255u)));
        LNV_CHECK_OK(lnv_node_set(f->ui, lnv_ui_root(f->ui), LNV_PROP_BACKGROUND, &black));
    }
    return true;
}

static void tv_close(TvFx_ *f)
{
    if (f->ui != NULL) lnv_ui_destroy(f->ui);
    free(f->px);
    if (f->rb.id != 0u) lnv_gpu_buffer_destroy(f->dev, f->rb);
    if (f->tex.id != 0u) lnv_gpu_texture_destroy(f->dev, f->tex);
    if (f->r2d != NULL) lnv_render2d_destroy(f->r2d);
    if (f->dev != NULL) lnv_gpu_device_destroy(f->dev);
    lnv_context_destroy(f->ctx);
}

static void tv_step(TvFx_ *f, int ms)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    f->now_ns += ms * LNV_NS_PER_MS;
    fi.width = (float)TV_W;
    fi.height = (float)TV_H;
    fi.time_ns = f->now_ns;
    LNV_CHECK_OK(lnv_ui_begin_frame(f->ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(f->ui));
}

static void tv_draw(TvFx_ *f)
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
    reg.width = TV_W;
    reg.height = TV_H;
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f->dev, &cmd) == LNV_OK);
    lnv_gpu_cmd_copy_texture_to_buffer(cmd, f->tex, &reg, f->rb, 0u, TV_PITCH);
    LNV_REQUIRE(lnv_gpu_submit(f->dev, cmd) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_end_frame(f->dev) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_wait_idle(f->dev) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_buffer_read(f->dev, f->rb, 0u, f->px, (uint64_t)TV_PITCH * TV_H) == LNV_OK);
}

static const uint8_t *tv_at(const TvFx_ *f, int x, int y) { return f->px + (size_t)y * TV_PITCH + (size_t)x * 4u; }

static LnvNode tv_add(TvFx_ *f, LnvNode parent, LnvWidgetClassId cls, float w, float h)
{
    LnvNode n = {0u};
    LNV_CHECK_OK(lnv_node_create(f->ui, cls, &n));
    if (w > 0.0f) tv_set(f, n, LNV_PROP_WIDTH, tv_len(w));
    if (h > 0.0f) tv_set(f, n, LNV_PROP_HEIGHT, tv_len(h));
    LNV_CHECK_OK(lnv_node_append(f->ui, parent, n));
    return n;
}

static void tv_place(TvFx_ *f, LnvNode n, float x, float y)
{
    tv_set(f, n, LNV_PROP_ABSOLUTE_LEFT, tv_len(x));
    tv_set(f, n, LNV_PROP_ABSOLUTE_TOP, tv_len(y));
}

static void tv_ground(TvFx_ *f, LnvNode n, LnvColor8 c) { tv_set(f, n, LNV_PROP_BACKGROUND, lnv_value_brush(lnv_paint_solid(c))); }

static void tv_pointer(TvFx_ *f, LnvEventType type, LnvVec2 at, LnvPointerType kind)
{
    LnvEvent e;
    memset(&e, 0, sizeof(e));
    e.type = type;
    e.timestamp_ns = f->now_ns;
    e.u.pointer.pointer_id = 1u;
    e.u.pointer.pointer_type = kind;
    e.u.pointer.x = at.x;
    e.u.pointer.y = at.y;
    if (type != LNV_EVENT_POINTER_MOVE) e.u.pointer.button = LNV_BUTTON_LEFT;
    LNV_CHECK_OK(lnv_ui_push_event(f->ui, &e));
    tv_step(f, 1);
}

static void tv_on_click(LnvUi *ui, LnvUiEvent *e, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(e);
    ++*(int *)user;
}

/* A page with a TiltView of 160 x 120 at 80, 60: the front has four buttons, the back has two. */
typedef struct TvCard_ {
    LnvNode page, tilt, front, back, button[6];
    int clicks[6];
} TvCard_;

static const LnvRect tv_spot[6] = {{6, 6, 50, 30}, {100, 10, 54, 30}, {8, 80, 60, 34}, {92, 80, 60, 32}, {10, 10, 40, 30}, {90, 70, 60, 40}};

static void tv_card(TvFx_ *f, TvCard_ *c)
{
    int i;
    memset(c, 0, sizeof(*c));
    c->page = tv_add(f, lnv_ui_root(f->ui), LNV_WIDGET_ABSOLUTE, 0.0f, 0.0f);
    c->tilt = tv_add(f, c->page, LNV_WIDGET_TILT_VIEW, 0.0f, 0.0f);
    tv_place(f, c->tilt, 80.0f, 60.0f);
    c->front = tv_add(f, c->tilt, LNV_WIDGET_ABSOLUTE, 160.0f, 120.0f);
    c->back = tv_add(f, c->tilt, LNV_WIDGET_ABSOLUTE, 160.0f, 120.0f);
    tv_ground(f, c->front, lnv_color8(200u, 40u, 40u, 255u));
    tv_ground(f, c->back, lnv_color8(40u, 60u, 200u, 255u));
    for (i = 0; i < 6; ++i) {
        c->button[i] = tv_add(f, i < 4 ? c->front : c->back, LNV_WIDGET_BUTTON, tv_spot[i].w, tv_spot[i].h);
        tv_place(f, c->button[i], tv_spot[i].x, tv_spot[i].y);
        LNV_CHECK_OK(lnv_node_on(f->ui, c->button[i], LNV_UI_EVENT_CLICK, 0u, tv_on_click, &c->clicks[i], NULL));
    }
    tv_step(f, 16);
    tv_step(f, 16);
}

static float tv_rand(uint32_t *s)
{
    *s = *s * 1664525u + 1013904223u;
    return (float)(*s >> 8) / 16777216.0f;
}

/* Where a point of the card is seen, by turning it in space: not the way of the library. False: not on this side. */
static bool tv_where(LnvVec2 p, bool back, float deg_x, float deg_y, float eye, LnvVec2 *out)
{
    const double rx = deg_x * 3.14159265358979 / 180.0, ry = deg_y * 3.14159265358979 / 180.0;
    double x = p.x - 80.0, y = p.y - 60.0, z, t, facing = cos(rx) * cos(ry);
    if (back != (facing < 0.0) || fabs(facing) < 0.2) return false;
    if (back && cos(ry) < 0.0) x = -x;
    else if (back) y = -y;
    /* about the vertical line first: > 0 takes the right side away from the eye, which is at z = eye */
    z = -x * sin(ry);
    x = x * cos(ry);
    /* then about the horizontal line: > 0 takes the upper side away */
    t = y * cos(rx) - z * sin(rx);
    z = y * sin(rx) + z * cos(rx);
    y = t;
    if (eye > 0.0f) {
        x = x * eye / (eye - z);
        y = y * eye / (eye - z);
    }
    *out = lnv_vec2((float)(80.0 + 80.0 + x), (float)(60.0 + 60.0 + y));
    return true;
}

static void test_tilt_presses(void)
{
    TvFx_ f;
    TvCard_ c;
    uint32_t rng = 7u;
    int round, i, done = 0, behind = 0;
    LNV_REQUIRE(tv_open(&f, false));
    tv_card(&f, &c);
    for (round = 0; round < 400; ++round) {
        const float dx = 760.0f * tv_rand(&rng) - 380.0f, dy = round % 3 == 0 ? 0.0f : 760.0f * tv_rand(&rng) - 380.0f;
        const float eye = round % 7 == 0 ? 0.0f : 260.0f + 900.0f * tv_rand(&rng);
        tv_set(&f, c.tilt, LNV_PROP_ROTATE_X, tv_float(dx));
        tv_set(&f, c.tilt, LNV_PROP_ROTATE_Y, tv_float(dy));
        tv_set(&f, c.tilt, LNV_PROP_PERSPECTIVE, tv_float(eye));
        tv_step(&f, 16);
        for (i = 0; i < 6; ++i) {
            LnvVec2 at;
            const int before = c.clicks[i];
            const LnvVec2 middle = lnv_vec2(tv_spot[i].x + 0.5f * tv_spot[i].w, tv_spot[i].y + 0.5f * tv_spot[i].h);
            if (!tv_where(middle, i >= 4, dx, dy, eye, &at)) continue;
            if (at.x < 0.0f || at.y < 0.0f || at.x >= (float)TV_W || at.y >= (float)TV_H) continue;
            tv_pointer(&f, LNV_EVENT_POINTER_MOVE, at, LNV_POINTER_MOUSE);
            tv_pointer(&f, LNV_EVENT_POINTER_DOWN, at, LNV_POINTER_MOUSE);
            tv_pointer(&f, LNV_EVENT_POINTER_UP, at, LNV_POINTER_MOUSE);
            if (c.clicks[i] != before + 1) lnv_test_failf(__FILE__, __LINE__, "round %d, button %d: %g %g, eye %g, at %g %g", round, i, dx, dy, eye, at.x, at.y);
            done++;
            behind += i >= 4;
        }
    }
    LNV_CHECK(done > 600 && behind > 100);
    /* From the side there is nothing to press, but the view itself is still under the pointer. */
    tv_set(&f, c.tilt, LNV_PROP_ROTATE_X, tv_float(0.0f));
    tv_set(&f, c.tilt, LNV_PROP_ROTATE_Y, tv_float(90.0f));
    tv_step(&f, 16);
    tv_pointer(&f, LNV_EVENT_POINTER_MOVE, lnv_vec2(160.0f, 120.0f), LNV_POINTER_MOUSE);
    LNV_CHECK_EQ_U64(f.ui->hovered_node.id, c.tilt.id);
    tv_close(&f);
}

static void test_tilt_sides(void)
{
    TvFx_ f;
    TvCard_ c;
    LnvNode third;
    LNV_REQUIRE(tv_open(&f, false));
    tv_card(&f, &c);
    /* The focus goes along to the side that comes into view. */
    LNV_CHECK_OK(lnv_node_focus(f.ui, c.button[2], LNV_FOCUS_TAB));
    tv_set(&f, c.tilt, LNV_PROP_ROTATE_Y, tv_float(89.0f));
    LNV_CHECK_EQ_U64(lnv_ui_focused(f.ui).id, c.button[2].id);
    tv_set(&f, c.tilt, LNV_PROP_ROTATE_Y, tv_float(91.0f));
    LNV_CHECK_EQ_U64(lnv_ui_focused(f.ui).id, c.button[4].id);
    LNV_CHECK_EQ_INT(lnv_node_focus(f.ui, c.button[0], LNV_FOCUS_TAB), LNV_ERR_PRECONDITION);
    tv_step(&f, 16);
    LNV_CHECK_EQ_U64(lnv_ui_focused(f.ui).id, c.button[4].id);
    tv_set(&f, c.tilt, LNV_PROP_ROTATE_X, tv_float(180.0f));   /* turned over twice: the front, upside down */
    LNV_CHECK_EQ_U64(lnv_ui_focused(f.ui).id, c.button[0].id);
    tv_set(&f, c.tilt, LNV_PROP_ROTATE_Y, tv_float(-360.0f));
    LNV_CHECK_EQ_U64(lnv_ui_focused(f.ui).id, c.button[4].id);
    tv_set(&f, c.tilt, LNV_PROP_ROTATE_X, tv_float(0.0f));
    /* An animation turns it over, too. */
    {
        const LnvValue to = tv_float(180.0f);
        int i;
        LNV_CHECK_OK(lnv_node_animate_to(f.ui, c.tilt, LNV_PROP_ROTATE_Y, &to, 200 * LNV_NS_PER_MS, lnv_easing_preset(LNV_EASE_LINEAR), NULL));
        for (i = 0; i < 11; ++i) tv_step(&f, 16);
        LNV_CHECK_EQ_U64(lnv_ui_focused(f.ui).id, c.button[4].id);
        for (i = 0; i < 11; ++i) tv_step(&f, 16);
        LNV_CHECK_EQ_U64(lnv_ui_focused(f.ui).id, c.button[0].id);   /* over: it is as before */
        tv_set(&f, c.tilt, LNV_PROP_ROTATE_Y, tv_float(0.0f));
        tv_step(&f, 16);
        /* As in the guide: the animation first, then the value it is to have afterwards. */
        LNV_CHECK_EQ_U64(lnv_ui_focused(f.ui).id, c.button[0].id);
        LNV_CHECK_OK(lnv_node_animate_to(f.ui, c.tilt, LNV_PROP_ROTATE_Y, &to, 200 * LNV_NS_PER_MS, lnv_easing_preset(LNV_EASE_EASE_IN_OUT), NULL));
        tv_set(&f, c.tilt, LNV_PROP_ROTATE_Y, to);
        LNV_CHECK_EQ_U64(lnv_ui_focused(f.ui).id, c.button[0].id);   /* still the front */
        tv_step(&f, 16);
        LNV_CHECK_EQ_U64(lnv_ui_focused(f.ui).id, c.button[0].id);
        for (i = 0; i < 24; ++i) tv_step(&f, 16);
        LNV_CHECK_EQ_U64(lnv_ui_focused(f.ui).id, c.button[4].id);
        LNV_CHECK(!lnv_ui_needs_frame(f.ui, NULL));
        tv_set(&f, c.tilt, LNV_PROP_ROTATE_Y, tv_float(0.0f));
        tv_step(&f, 16);
    }
    /* A third child is never seen, and one that is left alone is the front, from both sides. */
    third = tv_add(&f, c.tilt, LNV_WIDGET_BUTTON, 20.0f, 20.0f);
    tv_step(&f, 16);
    LNV_CHECK_EQ_INT(lnv_node_focus(f.ui, third, LNV_FOCUS_TAB), LNV_ERR_PRECONDITION);
    lnv_node_destroy(f.ui, third);
    lnv_node_destroy(f.ui, c.front);
    tv_step(&f, 16);
    LNV_CHECK_OK(lnv_node_focus(f.ui, c.button[5], LNV_FOCUS_TAB));
    tv_set(&f, c.tilt, LNV_PROP_ROTATE_Y, tv_float(180.0f));
    tv_step(&f, 16);
    LNV_CHECK_EQ_U64(lnv_ui_focused(f.ui).id, c.button[5].id);
    lnv_node_destroy(f.ui, c.back);
    tv_step(&f, 16);
    tv_close(&f);
}

/* Boxes for popups, the input method and screen readers are around what is seen; that of the layout does not change. */
static void test_tilt_places(void)
{
    static const float k_turn[4][2] = {{0.0f, 50.0f}, {-40.0f, 20.0f}, {0.0f, 160.0f}, {150.0f, 0.0f}};
    TvFx_ f;
    TvCard_ c;
    int i, k;
    LNV_REQUIRE(tv_open(&f, false));
    tv_card(&f, &c);
    tv_set(&f, c.tilt, LNV_PROP_PERSPECTIVE, tv_float(400.0f));
    for (i = 0; i < 4; ++i) {
        tv_set(&f, c.tilt, LNV_PROP_ROTATE_X, tv_float(k_turn[i][0]));
        tv_set(&f, c.tilt, LNV_PROP_ROTATE_Y, tv_float(k_turn[i][1]));
        tv_step(&f, 16);
        for (k = 0; k < 6; ++k) {
            LnvSemanticInfo info = lnv_semantic_info_init();
            const LnvRect r = tv_spot[k], at = lnv_node_window_bounds(f.ui, c.button[k]);
            float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
            LnvVec2 p = {0.0f, 0.0f};
            int j;
            bool there = true;
            LNV_CHECK(at.x == 80.0f + r.x && at.y == 60.0f + r.y && at.w == r.w && at.h == r.h);
            for (j = 0; j < 4; ++j) {
                there = there && tv_where(lnv_vec2(r.x + ((j & 1) != 0 ? r.w : 0.0f), r.y + (j > 1 ? r.h : 0.0f)), k >= 4, k_turn[i][0], k_turn[i][1], 400.0f, &p);
                x0 = fminf(x0, p.x);
                y0 = fminf(y0, p.y);
                x1 = fmaxf(x1, p.x);
                y1 = fmaxf(y1, p.y);
            }
            if (!there) continue;
            LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, lnv_semantic_id_node(c.button[k]), &info));
            LNV_CHECK_NEAR(info.bounds_dip.x, x0, 0.01f);
            LNV_CHECK_NEAR(info.bounds_dip.y, y0, 0.01f);
            LNV_CHECK_NEAR(info.bounds_dip.w, x1 - x0, 0.01f);
            LNV_CHECK_NEAR(info.bounds_dip.h, y1 - y0, 0.01f);
            LNV_CHECK_EQ_U64(lnv_ui_semantic_hit_test(f.ui, lnv_vec2(0.5f * (x0 + x1), 0.5f * (y0 + y1))).node.id, c.button[k].id);
        }
    }
    /* A plain `transform` around it counts as well. */
    {
        LnvValue v;
        LnvSemanticInfo info = lnv_semantic_info_init();
        tv_set(&f, c.tilt, LNV_PROP_ROTATE_X, tv_float(0.0f));
        tv_set(&f, c.tilt, LNV_PROP_ROTATE_Y, tv_float(0.0f));
        memset(&v, 0, sizeof(v));
        v.type = LNV_VALUE_TRANSFORM;
        v.u.transform = lnv_mat3_scale(0.5f, 2.0f);   /* around the middle */
        tv_set(&f, c.tilt, LNV_PROP_TRANSFORM, v);
        tv_step(&f, 16);
        LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, lnv_semantic_id_node(c.button[0]), &info));
        LNV_CHECK_NEAR(info.bounds_dip.x, 160.0f + 0.5f * (6.0f - 80.0f), 0.01f);
        LNV_CHECK_NEAR(info.bounds_dip.y, 120.0f + 2.0f * (6.0f - 60.0f), 0.01f);
        LNV_CHECK_NEAR(info.bounds_dip.w, 25.0f, 0.01f);
        LNV_CHECK_NEAR(info.bounds_dip.h, 60.0f, 0.01f);
    }
    tv_close(&f);
}

/* It leans towards the mouse, comes to rest, and then wants no frames. */
static void test_tilt_pointer(void)
{
    TvFx_ f;
    TvCard_ c;
    LnvMat3 m;
    const LnvUiNode_ *n;
    const LnvUiClassEntry_ *cls;
    int i;
    LNV_REQUIRE(tv_open(&f, false));
    tv_card(&f, &c);
    n = lnv_ui_get_node_(f.ui, c.tilt);
    cls = lnv_uireg_class_by_slot_(f.ui, n->class_slot);
    LNV_REQUIRE(cls->project != NULL);
    tv_pointer(&f, LNV_EVENT_POINTER_MOVE, lnv_vec2(230.0f, 70.0f), LNV_POINTER_MOUSE);
    tv_step(&f, 16);
    LNV_CHECK(!cls->project->matrix(f.ui, n, &m));   /* not asked for */
    tv_set(&f, c.tilt, LNV_PROP_POINTER_TILT, tv_float(10.0f));
    tv_pointer(&f, LNV_EVENT_POINTER_MOVE, lnv_vec2(232.0f, 72.0f), LNV_POINTER_MOUSE);
    for (i = 0; i < 100 && (i == 0 || f.ui->late != NULL); ++i) tv_step(&f, 16);
    LNV_CHECK(i > 8 && i < 60);
    LNV_CHECK(cls->project->matrix(f.ui, n, &m));
    LNV_CHECK_NEAR(m.m[0], cosf(9.0f * 0.0174532925f) + 80.0f * m.m[2], 1e-3f);   /* 72 of 80 to the right */
    LNV_CHECK(m.m[2] > 0.0f && m.m[5] < 0.0f);   /* the right side and the upper side are farther away */
    tv_step(&f, 16);
    LNV_CHECK(f.ui->late == NULL);
    /* A button that is pressed there still gets the press. */
    tv_pointer(&f, LNV_EVENT_POINTER_DOWN, lnv_vec2(206.0f, 85.0f), LNV_POINTER_MOUSE);
    tv_pointer(&f, LNV_EVENT_POINTER_UP, lnv_vec2(206.0f, 85.0f), LNV_POINTER_MOUSE);
    LNV_CHECK_EQ_INT(c.clicks[1], 1);
    tv_pointer(&f, LNV_EVENT_POINTER_MOVE, lnv_vec2(20.0f, 20.0f), LNV_POINTER_MOUSE);
    for (i = 0; i < 100 && (i == 0 || f.ui->late != NULL); ++i) tv_step(&f, 16);
    LNV_CHECK(i > 8 && i < 60 && !cls->project->matrix(f.ui, n, &m));   /* exactly flat again */
    /* Not for a finger. */
    tv_pointer(&f, LNV_EVENT_POINTER_DOWN, lnv_vec2(230.0f, 165.0f), LNV_POINTER_TOUCH);
    tv_pointer(&f, LNV_EVENT_POINTER_MOVE, lnv_vec2(231.0f, 166.0f), LNV_POINTER_TOUCH);
    tv_step(&f, 16);
    LNV_CHECK(!cls->project->matrix(f.ui, n, &m));
    tv_pointer(&f, LNV_EVENT_POINTER_UP, lnv_vec2(231.0f, 166.0f), LNV_POINTER_TOUCH);
    /* Taken away while it leans. */
    tv_pointer(&f, LNV_EVENT_POINTER_MOVE, lnv_vec2(100.0f, 70.0f), LNV_POINTER_MOUSE);
    for (i = 0; i < 5; ++i) tv_step(&f, 16);
    LNV_CHECK(cls->project->matrix(f.ui, n, &m));
    tv_set(&f, c.tilt, LNV_PROP_POINTER_TILT, tv_float(0.0f));
    for (i = 0; i < 100 && (i == 0 || f.ui->late != NULL); ++i) tv_step(&f, 16);
    LNV_CHECK(i < 60 && !cls->project->matrix(f.ui, n, &m));
    tv_close(&f);
}

static void test_tilt_pixels(void)
{
    TvFx_ f;
    TvCard_ c;
    uint8_t *flat;
    int x, y, i, red = 0, blue = 0;
    LnvVec2 p;
    if (!tv_open(&f, true)) {
        tv_close(&f);
        return;
    }
    tv_card(&f, &c);
    for (i = 0; i < 6; ++i) lnv_node_destroy(f.ui, c.button[i]);
    for (i = 0; i < 2; ++i) {   /* a mark in the upper left corner of both sides */
        const LnvNode mark = tv_add(&f, i == 0 ? c.front : c.back, LNV_WIDGET_ABSOLUTE, 30.0f, 20.0f);
        tv_place(&f, mark, 10.0f, 10.0f);
        tv_ground(&f, mark, lnv_color8(255u, 255u, 255u, 255u));
    }
    tv_step(&f, 16);
    tv_draw(&f);
    LNV_CHECK(tv_at(&f, 80, 60)[0] == 200u && tv_at(&f, 79, 60)[0] == 0u && tv_at(&f, 95, 75)[1] == 255u);
    flat = (uint8_t *)malloc((size_t)TV_PITCH * TV_H);
    LNV_REQUIRE(flat != NULL);
    memcpy(flat, f.px, (size_t)TV_PITCH * TV_H);
    /* Turned over: the back, with its mark in the upper left corner as well, whichever way. */
    for (i = 0; i < 2; ++i) {
        tv_set(&f, c.tilt, LNV_PROP_ROTATE_X, tv_float(i == 0 ? 0.0f : 180.0f));
        tv_set(&f, c.tilt, LNV_PROP_ROTATE_Y, tv_float(i == 0 ? 180.0f : 0.0f));
        tv_step(&f, 16);
        tv_draw(&f);
        LNV_CHECK(tv_at(&f, 82, 62)[2] == 200u && tv_at(&f, 237, 177)[2] == 200u && tv_at(&f, 78, 60)[2] == 0u);
        LNV_CHECK(tv_at(&f, 95, 75)[1] == 255u && tv_at(&f, 225, 75)[1] == 60u && tv_at(&f, 95, 165)[1] == 60u);
    }
    tv_set(&f, c.tilt, LNV_PROP_ROTATE_X, tv_float(20.0f));
    tv_set(&f, c.tilt, LNV_PROP_ROTATE_Y, tv_float(50.0f));
    tv_step(&f, 16);
    tv_draw(&f);
    LNV_CHECK(tv_where(lnv_vec2(25.0f, 20.0f), false, 20.0f, 50.0f, 800.0f, &p) && tv_at(&f, (int)p.x, (int)p.y)[1] == 255u);
    LNV_CHECK(tv_where(lnv_vec2(150.0f, 110.0f), false, 20.0f, 50.0f, 800.0f, &p) && tv_at(&f, (int)p.x, (int)p.y)[0] == 200u);
    for (y = 0; y < TV_H; ++y) {
        for (x = 0; x < TV_W; ++x) {
            red += tv_at(&f, x, y)[0] > 100u;
            blue += tv_at(&f, x, y)[2] > 100u && tv_at(&f, x, y)[0] < 50u;
        }
    }
    LNV_CHECK(blue == 0 && red > 9000 && red < 14000);   /* 19200 cos 50 cos 20 = 11600 */
    tv_set(&f, c.tilt, LNV_PROP_ROTATE_X, tv_float(0.0f));
    tv_set(&f, c.tilt, LNV_PROP_ROTATE_Y, tv_float(0.0f));
    tv_step(&f, 16);
    tv_draw(&f);
    LNV_CHECK(memcmp(flat, f.px, (size_t)TV_PITCH * TV_H) == 0);
    free(flat);
    tv_close(&f);
}

static void test_mirror(void)
{
    TvFx_ f;
    TvCard_ c;
    LnvNode mirror = {0u}, inside, again = {0u};
    LnvValue v;
    int x, y, wrong = 0;
    if (!tv_open(&f, true)) {
        tv_close(&f);
        return;
    }
    tv_card(&f, &c);
    tv_place(&f, c.tilt, 0.0f, 0.0f);
    mirror = tv_add(&f, c.page, LNV_WIDGET_MIRROR_VIEW, 0.0f, 0.0f);
    tv_place(&f, mirror, 160.0f, 120.0f);
    LNV_CHECK_EQ_INT(lnv_mirror_view_set_source(f.ui, c.front, c.front), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_OK(lnv_mirror_view_set_source(f.ui, mirror, c.front));
    tv_step(&f, 16);
    tv_draw(&f);
    LNV_CHECK_NEAR(lnv_node_bounds(f.ui, mirror).w, 160.0f, 0.0f);   /* as large as the source */
    LNV_CHECK_NEAR(lnv_node_bounds(f.ui, mirror).h, 120.0f, 0.0f);
    for (y = 0; y < 120; ++y) {
        for (x = 0; x < 160; ++x) wrong += memcmp(tv_at(&f, x, y), tv_at(&f, x + 160, y + 120), 4u) != 0;
    }
    LNV_CHECK_EQ_INT(wrong, 0);
    LNV_CHECK(tv_at(&f, 165, 125)[0] == 200u || tv_at(&f, 320 - 2, 238)[0] == 200u);
    /* It changes with the source, does not count its `transform`, and has the size of it one frame later. */
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_TRANSFORM;
    v.u.transform = lnv_mat3_rotate(0.5f);
    tv_set(&f, c.front, LNV_PROP_TRANSFORM, v);
    tv_ground(&f, c.front, lnv_color8(10u, 220u, 10u, 255u));
    tv_set(&f, c.front, LNV_PROP_WIDTH, tv_len(100.0f));
    tv_step(&f, 16);
    tv_draw(&f);
    tv_step(&f, 16);
    tv_draw(&f);
    LNV_CHECK_NEAR(lnv_node_bounds(f.ui, mirror).w, 100.0f, 0.0f);
    LNV_CHECK(tv_at(&f, 161, 239)[1] == 220u && tv_at(&f, 258, 121)[1] == 220u && tv_at(&f, 262, 121)[1] == 0u);
    LNV_CHECK(f.ui->late == NULL);
    /* Fitted into a box of its own. */
    tv_set(&f, mirror, LNV_PROP_WIDTH, tv_len(50.0f));
    tv_set(&f, mirror, LNV_PROP_HEIGHT, tv_len(100.0f));
    tv_step(&f, 16);
    tv_draw(&f);
    LNV_CHECK(tv_at(&f, 162, 170)[1] == 220u && tv_at(&f, 162, 137)[1] == 0u && tv_at(&f, 208, 197)[1] == 220u && tv_at(&f, 208, 203)[1] == 0u);
    /* In its own source, and two that show each other. */
    inside = tv_add(&f, c.front, LNV_WIDGET_MIRROR_VIEW, 40.0f, 40.0f);
    LNV_CHECK_OK(lnv_mirror_view_set_source(f.ui, inside, c.front));
    again = tv_add(&f, c.page, LNV_WIDGET_MIRROR_VIEW, 30.0f, 30.0f);
    LNV_CHECK_OK(lnv_mirror_view_set_source(f.ui, again, c.page));
    LNV_CHECK_OK(lnv_mirror_view_set_source(f.ui, mirror, c.page));
    tv_step(&f, 16);
    tv_draw(&f);
    /* Not visible, and gone. */
    LNV_CHECK_OK(lnv_mirror_view_set_source(f.ui, mirror, c.back));
    lnv_node_destroy(f.ui, again);
    tv_step(&f, 16);
    tv_draw(&f);
    LNV_CHECK(tv_at(&f, 180, 170)[2] == 0u);
    lnv_node_destroy(f.ui, c.back);
    tv_step(&f, 16);
    tv_draw(&f);
    LNV_CHECK_EQ_INT(lnv_mirror_view_set_source(f.ui, mirror, c.back), LNV_ERR_STALE_HANDLE);
    LNV_CHECK_OK(lnv_mirror_view_set_source(f.ui, mirror, lnv_ui_root(f.ui)));   /* with everything that is around it */
    tv_step(&f, 16);
    tv_draw(&f);
    tv_close(&f);
}

LNV_TEST_SUITE(ui_tilt) = {
    {"ui.tilt.presses", test_tilt_presses},
    {"ui.tilt.sides", test_tilt_sides},
    {"ui.tilt.places", test_tilt_places},
    {"ui.tilt.pointer", test_tilt_pointer},
    {"ui.tilt.pixels", test_tilt_pixels},
    {"ui.tilt.mirror", test_mirror},
};
LNV_TEST_SUITE_COUNT(ui_tilt);
