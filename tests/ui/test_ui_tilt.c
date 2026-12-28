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
    LnvRect caret;             /* what the window has been told last, and how often */
    int carets;
    LnvSystemCursor cursor;
} TvFx_;

static LnvValue tv_float(float f) { LnvValue v; memset(&v, 0, sizeof(v)); v.type = LNV_VALUE_FLOAT; v.u.f = f; return v; }
static LnvValue tv_len(float dip) { LnvValue v; memset(&v, 0, sizeof(v)); v.type = LNV_VALUE_LENGTH; v.u.length.value = dip; v.u.length.unit = LNV_UNIT_DP; return v; }

static void tv_set(TvFx_ *f, LnvNode n, LnvPropId id, LnvValue v) { LNV_CHECK_OK(lnv_node_set(f->ui, n, id, &v)); }

static LnvResult tv_text_input(void *user, bool enabled, LnvRect caret)
{
    TvFx_ *f = (TvFx_ *)user;
    if (enabled) {
        f->caret = caret;
        f->carets++;
    }
    return LNV_OK;
}

static LnvResult tv_cursor(void *user, LnvSystemCursor cursor)
{
    ((TvFx_ *)user)->cursor = cursor;
    return LNV_OK;
}

static bool tv_open(TvFx_ *f, bool gpu)
{
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvUiHostServices host;
    memset(f, 0, sizeof(*f));
    memset(&host, 0, sizeof(host));
    host.size = (uint32_t)sizeof(host);
    host.user = f;
    host.set_text_input = tv_text_input;
    host.set_cursor = tv_cursor;
    ud.host = &host;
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
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(f->ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED));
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

static LnvRect tv_seen(const TvFx_ *f, LnvNode n)
{
    return lnv_uiev_seen_box_(f->ui, lnv_ui_get_node_(f->ui, n), lnv_node_window_bounds(f->ui, n));
}

static LnvValue tv_move(float x, float y)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_TRANSFORM;
    v.u.transform = lnv_mat3_translate(x, y);
    return v;
}

static void tv_window(TvFx_ *f, LnvEventType type)
{
    LnvEvent e;
    memset(&e, 0, sizeof(e));
    e.type = type;
    e.timestamp_ns = f->now_ns;
    LNV_CHECK_OK(lnv_ui_push_event(f->ui, &e));
    tv_step(f, 1);
}

/* The caret that the window knows is in the box of the field as it is seen. */
#define TV_CARET_IN(f, field)                                                                                                         \
    do {                                                                                                                              \
        const LnvRect at_ = tv_seen(f, field);                                                                                        \
        LNV_CHECK((f)->caret.x >= at_.x - 0.01f && (f)->caret.x <= at_.x + at_.w && (f)->caret.y >= at_.y - 1.0f &&                      \
                  (f)->caret.y <= at_.y + at_.h);                                                                                     \
    } while (0)

/* Nothing of this needs a layout: the caret of the input method and a menu go where the control is seen. */
static void test_follow(void)
{
    TvFx_ f;
    TvCard_ c;
    LnvNode field, pop = {0u};
    LnvPopupDesc d = lnv_popup_desc_default();
    LnvRect flat, now, at;
    const LnvValue over = tv_float(180.0f);
    int i, calls;
    LNV_REQUIRE(tv_open(&f, false));
    tv_card(&f, &c);
    field = tv_add(&f, c.front, LNV_WIDGET_TEXT_FIELD, 50.0f, 24.0f);
    tv_place(&f, field, 100.0f, 45.0f);
    tv_step(&f, 16);
    LNV_CHECK_OK(lnv_node_focus(f.ui, field, LNV_FOCUS_TAB));
    tv_step(&f, 16);
    flat = f.caret;
    TV_CARET_IN(&f, field);
    tv_set(&f, c.tilt, LNV_PROP_ROTATE_Y, tv_float(60.0f));
    tv_step(&f, 16);
    LNV_CHECK(fabsf(f.caret.x - flat.x) > 10.0f);
    TV_CARET_IN(&f, field);
    calls = f.carets;
    for (i = 0; i < 5; ++i) tv_step(&f, 16);
    LNV_CHECK_EQ_INT(f.carets, calls);   /* told once */
    tv_set(&f, c.tilt, LNV_PROP_ROTATE_Y, tv_float(0.0f));
    tv_set(&f, c.tilt, LNV_PROP_TRANSFORM, tv_move(50.0f, 30.0f));
    tv_step(&f, 16);
    LNV_CHECK_NEAR(f.caret.x, flat.x + 50.0f, 0.01f);
    LNV_CHECK_NEAR(f.caret.y, flat.y + 30.0f, 0.01f);
    /* The menu of a text field opens at the pointer, and at the caret for the key. */
    for (i = 0; i < 2; ++i) {
        const LnvRect in = tv_seen(&f, field);
        LnvVec2 p = lnv_vec2(in.x + 5.0f, in.y + 6.0f);
        if (i == 0) {
            LnvEvent e;
            memset(&e, 0, sizeof(e));
            e.type = LNV_EVENT_POINTER_DOWN;
            e.timestamp_ns = f.now_ns;
            e.u.pointer.pointer_id = 1u;
            e.u.pointer.pointer_type = LNV_POINTER_MOUSE;
            e.u.pointer.button = LNV_BUTTON_RIGHT;
            e.u.pointer.x = p.x;
            e.u.pointer.y = p.y;
            LNV_CHECK_OK(lnv_ui_push_event(f.ui, &e));
            tv_step(&f, 1);
            e.type = LNV_EVENT_POINTER_UP;
            LNV_CHECK_OK(lnv_ui_push_event(f.ui, &e));
        } else {
            LnvEvent e;
            memset(&e, 0, sizeof(e));
            e.type = LNV_EVENT_KEY_DOWN;
            e.timestamp_ns = f.now_ns;
            e.u.key.key = (LNV_KEY_F1 + 9u);
            e.u.key.mods = LNV_MOD_SHIFT;
            LNV_CHECK_OK(lnv_ui_push_event(f.ui, &e));
            p = lnv_vec2(f.caret.x, in.y + in.h * 0.5f);
        }
        tv_step(&f, 16);
        LNV_REQUIRE(f.ui->popups.count == 1u);
        now = lnv_node_window_bounds(f.ui, LNV_VEC_AT(&f.ui->popups, LnvUiPopupEntry_, 0u)->content);
        /* There is no room to the right and below, so its lower right corner lies there. */
        LNV_CHECK_NEAR(now.x + now.w, p.x, 0.51f);
        LNV_CHECK(now.y + now.h > p.y - 0.51f && now.y + now.h < (i == 0 ? p.y + 0.51f : in.y + in.h));
        lnv_ui_close_popup(f.ui, LNV_VEC_AT(&f.ui->popups, LnvUiPopupEntry_, 0u)->content);
        tv_step(&f, 16);
    }
    /* The window comes back. */
    tv_window(&f, LNV_EVENT_WINDOW_FOCUS_LOST);
    f.caret = lnv_rect(0.0f, 0.0f, 0.0f, 0.0f);
    tv_window(&f, LNV_EVENT_WINDOW_FOCUS_GAINED);
    LNV_CHECK_NEAR(f.caret.x, flat.x + 50.0f, 0.01f);
    LNV_CHECK_NEAR(f.caret.y, flat.y + 30.0f, 0.01f);
    /* Turned over to a form: the first field there gets the focus while the card stands on its edge. */
    lnv_node_destroy(f.ui, c.button[4]);
    lnv_node_destroy(f.ui, c.button[5]);
    field = tv_add(&f, c.back, LNV_WIDGET_TEXT_FIELD, 60.0f, 24.0f);
    tv_place(&f, field, 10.0f, 45.0f);
    tv_step(&f, 16);
    LNV_CHECK_OK(lnv_node_animate_to(f.ui, c.tilt, LNV_PROP_ROTATE_Y, &over, 300 * LNV_NS_PER_MS, lnv_easing_preset(LNV_EASE_EASE_IN_OUT), NULL));
    tv_set(&f, c.tilt, LNV_PROP_ROTATE_Y, over);
    for (i = 0; i < 40; ++i) tv_step(&f, 16);
    LNV_CHECK_EQ_U64(lnv_ui_focused(f.ui).id, field.id);
    TV_CARET_IN(&f, field);
    /* A menu at a button. */
    tv_set(&f, c.tilt, LNV_PROP_ROTATE_Y, tv_float(0.0f));
    tv_set(&f, c.tilt, LNV_PROP_TRANSFORM, tv_move(0.0f, 0.0f));
    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_BUTTON, &pop));
    tv_set(&f, pop, LNV_PROP_WIDTH, tv_len(40.0f));
    d.content = pop;
    d.anchor = c.button[1];
    LNV_CHECK_OK(lnv_ui_open_popup(f.ui, &d));
    tv_step(&f, 16);
    now = lnv_node_window_bounds(f.ui, pop);
    at = tv_seen(&f, c.button[1]);
    LNV_CHECK_NEAR(now.x, at.x, 0.01f);
    LNV_CHECK_NEAR(now.y, at.y + at.h, 0.01f);
    for (i = 0; i < 2; ++i) {
        if (i == 0) tv_set(&f, c.tilt, LNV_PROP_ROTATE_Y, tv_float(50.0f));
        else tv_set(&f, c.page, LNV_PROP_TRANSFORM, tv_move(-50.0f, 20.0f));
        tv_step(&f, 16);
        now = lnv_node_window_bounds(f.ui, pop);
        at = tv_seen(&f, c.button[1]);
        LNV_CHECK_NEAR(now.x, at.x, 0.51f);   /* on whole pixels */
        LNV_CHECK_NEAR(now.y, at.y + at.h, 0.51f);
    }
    lnv_node_destroy(f.ui, pop);
    tv_close(&f);
}

/* What a screen reader hears of the letters is where they are seen, as the box around them. */
static void test_text_places(void)
{
    TvFx_ f;
    TvCard_ c;
    LnvNode at[2];
    int i, k;
    LnvRect flat[2][2];
    uint32_t letter[2] = {0u, 0u};
    LNV_REQUIRE(tv_open(&f, false));
    tv_card(&f, &c);
    at[0] = tv_add(&f, c.front, LNV_WIDGET_TEXT_FIELD, 60.0f, 24.0f);
    at[1] = tv_add(&f, c.front, LNV_WIDGET_TEXT, 60.0f, 20.0f);
    for (i = 0; i < 2; ++i) {
        const LnvValue text = lnv_value_string("abcdefgh", 8u);
        tv_place(&f, at[i], 10.0f + 80.0f * (float)i, 45.0f);
        tv_set(&f, at[i], LNV_PROP_TEXT, text);
    }
    for (k = 0; k < 2; ++k) {
        tv_set(&f, c.tilt, LNV_PROP_TRANSFORM, tv_move(k == 0 ? 0.0f : 70.0f, k == 0 ? 0.0f : 30.0f));
        tv_step(&f, 16);
        for (i = 0; i < 2; ++i) {
            const LnvSemanticId id = lnv_semantic_id_node(at[i]);
            LnvSemanticInfo info = lnv_semantic_info_init();
            LnvRect r[2];
            uint32_t n = 0u, off = 99u;
            memset(r, 0, sizeof(r));
            LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, id, &info));
            LNV_CHECK_OK(lnv_ui_semantic_text_rects(f.ui, id, 0u, 2u, r, 2u, &n));
            LNV_CHECK(n >= 1u && r[0].x >= info.bounds_dip.x && r[0].y >= info.bounds_dip.y - 0.01f && r[0].x < info.bounds_dip.x + info.bounds_dip.w);
            LNV_CHECK_OK(lnv_ui_semantic_text_hit_test(f.ui, id, lnv_vec2(info.bounds_dip.x + 30.0f, info.bounds_dip.y + 10.0f), &off));
            if (k == 0) {
                flat[i][0] = info.bounds_dip;
                flat[i][1] = r[0];
                letter[i] = off;
            } else {
                LNV_CHECK_NEAR(info.bounds_dip.x, flat[i][0].x + 70.0f, 0.01f);
                LNV_CHECK_NEAR(r[0].x, flat[i][1].x + 70.0f, 0.01f);
                LNV_CHECK_NEAR(r[0].y, flat[i][1].y + 30.0f, 0.01f);
                LNV_CHECK_EQ_U64(off, letter[i]);
            }
        }
    }
    tv_close(&f);
}

/* A finger beside a small button gets it, also through the perspective. */
static void test_small_buttons(void)
{
    static const float turn[4][3] = {{0.0f, 0.0f, 800.0f}, {0.0f, 60.0f, 800.0f}, {0.0f, 60.0f, 300.0f}, {35.0f, 45.0f, 300.0f}};
    uint32_t rng = 99u;
    int k, i;
    for (k = 0; k < 4; ++k) {
        TvFx_ f;
        TvCard_ c;
        LnvNode small;
        int clicks = 0, tried = 0, missed = 0;
        const float reach = k == 3 ? 12.0f : 17.0f;   /* the zone is a square of 44; there it is a diamond, and larger on one side */
        LNV_REQUIRE(tv_open(&f, false));
        tv_card(&f, &c);
        for (i = 0; i < 6; ++i) lnv_node_destroy(f.ui, c.button[i]);
        small = tv_add(&f, c.front, LNV_WIDGET_BUTTON, 14.0f, 14.0f);
        tv_set(&f, small, LNV_PROP_MIN_WIDTH, tv_len(0.0f));
        tv_set(&f, small, LNV_PROP_MIN_HEIGHT, tv_len(0.0f));
        LNV_CHECK_OK(lnv_node_on(f.ui, small, LNV_UI_EVENT_CLICK, 0u, tv_on_click, &clicks, NULL));
        tv_set(&f, c.tilt, LNV_PROP_ROTATE_X, tv_float(turn[k][0]));
        tv_set(&f, c.tilt, LNV_PROP_ROTATE_Y, tv_float(turn[k][1]));
        tv_set(&f, c.tilt, LNV_PROP_PERSPECTIVE, tv_float(turn[k][2]));
        for (i = 0; i < 120; ++i) {
            const int before = clicks;
            LnvRect at;
            LnvVec2 p;
            tv_place(&f, small, 20.0f + 110.0f * tv_rand(&rng), 20.0f + 80.0f * tv_rand(&rng));
            tv_step(&f, 600);
            at = tv_seen(&f, small);
            p = lnv_vec2(at.x + at.w * 0.5f + reach * (2.0f * tv_rand(&rng) - 1.0f), at.y + at.h * 0.5f + reach * (2.0f * tv_rand(&rng) - 1.0f));
            tv_pointer(&f, LNV_EVENT_POINTER_DOWN, p, LNV_POINTER_TOUCH);
            tv_pointer(&f, LNV_EVENT_POINTER_UP, p, LNV_POINTER_TOUCH);
            tried++;
            missed += clicks == before;
        }
        if (missed != 0) lnv_test_failf(__FILE__, __LINE__, "turn %d: %d of %d presses beside the button are lost", k, missed, tried);
        tv_close(&f);
    }
}

/* Leaning, a card is taken out of the UI and put back when the mouse is somewhere else. */
static void test_taken_out(void)
{
    TvFx_ f;
    TvCard_ c;
    LnvMat3 m;
    const LnvUiNode_ *n;
    int i;
    LNV_REQUIRE(tv_open(&f, false));
    tv_card(&f, &c);
    tv_set(&f, c.tilt, LNV_PROP_POINTER_TILT, tv_float(10.0f));
    tv_pointer(&f, LNV_EVENT_POINTER_MOVE, lnv_vec2(232.0f, 120.0f), LNV_POINTER_MOUSE);
    for (i = 0; i < 100 && lnv_ui_needs_frame(f.ui, NULL); ++i) tv_step(&f, 16);
    n = lnv_ui_get_node_(f.ui, c.tilt);
    LNV_CHECK(lnv_uireg_class_by_slot_(f.ui, n->class_slot)->project->matrix(f.ui, n, &m));
    tv_set(&f, c.front, LNV_PROP_WIDTH, tv_len(150.0f));   /* a layout alone changes nothing: the mouse is over it */
    for (i = 0; i < 40; ++i) tv_step(&f, 16);
    n = lnv_ui_get_node_(f.ui, c.tilt);
    LNV_CHECK(lnv_uireg_class_by_slot_(f.ui, n->class_slot)->project->matrix(f.ui, n, &m));
    LNV_CHECK_OK(lnv_node_detach(f.ui, c.tilt));
    tv_step(&f, 16);
    tv_pointer(&f, LNV_EVENT_POINTER_MOVE, lnv_vec2(5.0f, 5.0f), LNV_POINTER_MOUSE);
    LNV_CHECK_OK(lnv_node_append(f.ui, c.page, c.tilt));
    for (i = 0; i < 100 && lnv_ui_needs_frame(f.ui, NULL); ++i) tv_step(&f, 16);
    n = lnv_ui_get_node_(f.ui, c.tilt);
    LNV_CHECK(i < 60 && !lnv_uireg_class_by_slot_(f.ui, n->class_slot)->project->matrix(f.ui, n, &m));
    tv_close(&f);
}

static int tv_draws;

static void tv_count_draw(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    LNV_UNUSED(self);
    LNV_UNUSED(canvas);
    LNV_UNUSED(bounds);
    tv_draws++;
}

/* Views inside of each other: more than there are layers, and pictures of pictures. */
static void test_inside_each_other(void)
{
    TvFx_ f;
    LnvNode page, in, col[2], view[2], sv;
    LnvWidgetClassDesc cd = lnv_widget_class_desc_default();
    LnvWidgetCallbacks cb;
    LnvWidgetClassId counts = 0u;
    int i, k;
    float h;
    if (!tv_open(&f, true)) {
        tv_close(&f);
        return;
    }
    page = in = tv_add(&f, lnv_ui_root(f.ui), LNV_WIDGET_ABSOLUTE, 0.0f, 0.0f);
    for (i = 0; i < 12; ++i) {
        in = tv_add(&f, in, LNV_WIDGET_TILT_VIEW, 0.0f, 0.0f);
        tv_set(&f, in, LNV_PROP_ROTATE_Y, tv_float(0.5f));
    }
    tv_ground(&f, tv_add(&f, in, LNV_WIDGET_ABSOLUTE, 100.0f, 100.0f), lnv_color8(200u, 100u, 50u, 255u));
    tv_step(&f, 16);
    tv_draw(&f);
    LNV_CHECK_EQ_INT(tv_at(&f, 50, 50)[0], 200);
    lnv_node_destroy(f.ui, page);

    /* A view that is in what it shows and asks for its size, and two that show each other: they do not grow for ever. */
    for (k = 0; k < 3; ++k) {
        page = tv_add(&f, lnv_ui_root(f.ui), LNV_WIDGET_ABSOLUTE, 0.0f, 0.0f);
        for (i = 0; i < 2; ++i) {
            sv = tv_add(&f, page, LNV_WIDGET_SCROLL_VIEW, 150.0f, 200.0f);
            tv_place(&f, sv, 160.0f * (float)i, 0.0f);
            col[i] = tv_add(&f, sv, LNV_WIDGET_COLUMN, 0.0f, 0.0f);
            tv_ground(&f, tv_add(&f, col[i], LNV_WIDGET_ABSOLUTE, 50.0f, 20.0f), lnv_color8(10u, 200u, 10u, 255u));
            view[i] = tv_add(&f, col[i], LNV_WIDGET_MIRROR_VIEW, 0.0f, 0.0f);
        }
        LNV_CHECK_OK(lnv_mirror_view_set_source(f.ui, view[0], col[k == 0 ? 0 : 1]));
        LNV_CHECK_OK(lnv_mirror_view_set_source(f.ui, view[1], k == 2 ? view[0] : col[0]));
        for (i = 0; i < 30; ++i) {
            tv_step(&f, 16);
            tv_draw(&f);
        }
        h = lnv_node_bounds(f.ui, col[0]).h;
        if (h > 200.5f) lnv_test_failf(__FILE__, __LINE__, "round %d: the column is %g high after 30 frames", k, (double)h);
        LNV_CHECK(!lnv_ui_needs_frame(f.ui, NULL));
        lnv_node_destroy(f.ui, page);
    }

    /* Thumbnails of the page that they are on: the cost does not explode. */
    memset(&cb, 0, sizeof(cb));
    cb.size = (uint32_t)sizeof(cb);
    cb.draw = tv_count_draw;
    cd.name = "TvCounts";
    cd.callbacks = &cb;
    LNV_CHECK_OK(lnv_ui_register_widget(f.ui, &cd, &counts));
    page = tv_add(&f, lnv_ui_root(f.ui), LNV_WIDGET_ABSOLUTE, 0.0f, 0.0f);
    (void)tv_add(&f, page, counts, 10.0f, 10.0f);
    for (i = 0; i < 6; ++i) {
        in = tv_add(&f, page, LNV_WIDGET_MIRROR_VIEW, 40.0f, 30.0f);
        tv_place(&f, in, 50.0f * (float)i, 60.0f);
        LNV_CHECK_OK(lnv_mirror_view_set_source(f.ui, in, page));
    }
    tv_step(&f, 16);
    tv_draws = 0;
    tv_draw(&f);
    LNV_CHECK_EQ_INT(tv_draws, 1 + 6 + 6 * 5);   /* the page, a picture in each view, and one in each of those but itself */
    tv_close(&f);
}

/* The source slides to another place: the picture of it stays where it is. */
static void test_mirror_motion(void)
{
    TvFx_ f;
    LnvNode page, src, view;
    int i, x;
    if (!tv_open(&f, true)) {
        tv_close(&f);
        return;
    }
    LNV_CHECK_OK(lnv_ui_enable_motion(f.ui));
    page = tv_add(&f, lnv_ui_root(f.ui), LNV_WIDGET_ABSOLUTE, 0.0f, 0.0f);
    src = tv_add(&f, page, LNV_WIDGET_ABSOLUTE, 60.0f, 40.0f);
    tv_ground(&f, src, lnv_color8(0u, 200u, 0u, 255u));
    view = tv_add(&f, page, LNV_WIDGET_MIRROR_VIEW, 0.0f, 0.0f);
    tv_place(&f, view, 0.0f, 150.0f);
    LNV_CHECK_OK(lnv_mirror_view_set_source(f.ui, view, src));
    tv_set(&f, src, LNV_PROP_MOVE_MOTION, lnv_value_bool(true));
    for (i = 0; i < 4; ++i) {
        tv_step(&f, 16);
        tv_draw(&f);
    }
    tv_place(&f, src, 120.0f, 0.0f);
    for (i = 0; i < 6; ++i) {
        int green = 0;
        tv_step(&f, 16);
        tv_draw(&f);
        for (x = 0; x < 160; ++x) green += tv_at(&f, x, 170)[1] == 200u;
        LNV_CHECK_EQ_INT(green, 60);
    }
    LNV_CHECK_EQ_INT(tv_at(&f, 170, 20)[1], 0);   /* the source itself is still on its way */
    tv_close(&f);
}

/* The pointer stands still and the card turns under it. */
static void test_cursor(void)
{
    TvFx_ f;
    TvCard_ c;
    const LnvValue hand = lnv_value_enum(LNV_CURSOR_POINTER);
    LNV_REQUIRE(tv_open(&f, false));
    tv_card(&f, &c);
    tv_set(&f, c.front, LNV_PROP_CURSOR, hand);
    tv_pointer(&f, LNV_EVENT_POINTER_MOVE, lnv_vec2(160.0f, 120.0f), LNV_POINTER_MOUSE);
    tv_step(&f, 16);
    LNV_CHECK_EQ_INT((int)f.cursor, (int)LNV_CURSOR_POINTER);
    tv_set(&f, c.tilt, LNV_PROP_ROTATE_Y, tv_float(180.0f));
    tv_step(&f, 16);
    LNV_CHECK_EQ_INT((int)f.cursor, (int)LNV_CURSOR_DEFAULT);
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
    /* What counts for the source alone does not count: how it lies, how transparent it is, and that a scale has made a line of it. */
    v.u.transform = lnv_mat3_scale(0.0f, 1.0f);
    tv_set(&f, c.front, LNV_PROP_TRANSFORM, v);
    tv_set(&f, c.front, LNV_PROP_OPACITY, tv_float(0.5f));
    tv_step(&f, 16);
    tv_draw(&f);
    LNV_CHECK(tv_at(&f, 161, 239)[1] == 220u && tv_at(&f, 258, 121)[1] == 220u && tv_at(&f, 262, 121)[1] == 0u);
    tv_set(&f, c.front, LNV_PROP_OPACITY, tv_float(1.0f));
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
    LNV_CHECK_OK(lnv_mirror_view_set_source(f.ui, mirror, c.front));
    tv_step(&f, 16);
    tv_draw(&f);
    LNV_CHECK(tv_at(&f, 180, 170)[1] == 220u);
    LNV_CHECK_OK(lnv_node_detach(f.ui, c.front));   /* it is there, but nowhere to be seen */
    tv_step(&f, 16);
    tv_draw(&f);
    LNV_CHECK(tv_at(&f, 180, 170)[1] == 0u);
    LNV_CHECK_OK(lnv_mirror_view_set_source(f.ui, mirror, c.back));
    lnv_node_destroy(f.ui, c.back);
    tv_step(&f, 16);
    tv_draw(&f);
    LNV_CHECK_EQ_INT(lnv_mirror_view_set_source(f.ui, mirror, c.back), LNV_ERR_STALE_HANDLE);
    LNV_CHECK_OK(lnv_mirror_view_set_source(f.ui, mirror, lnv_ui_root(f.ui)));   /* with everything that is around it */
    tv_step(&f, 16);
    tv_draw(&f);
    tv_close(&f);
}

/* ---- What a second look at the review has left (batch 23) ---------------------------------- */

static LnvValue tv_ms(int ms)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_DURATION;
    v.u.duration_ns = ms * LNV_NS_PER_MS;
    return v;
}

/* From where to where there is something red (0) or blue (2) in the picture; [0] > [1]: nowhere. */
static void tv_extent(const TvFx_ *f, int ch, int out[2])
{
    int x, y;
    out[0] = TV_W;
    out[1] = -1;
    for (y = 0; y < TV_H; ++y) {
        for (x = 0; x < TV_W; ++x) {
            const uint8_t *p = tv_at(f, x, y);
            if (p[ch] < 60u || p[ch] < 2u * p[2 - ch]) continue;
            if (x < out[0]) out[0] = x;
            if (x > out[1]) out[1] = x;
        }
    }
}

/* What is seen at a pixel is what a press there meets, in views that are cut off, stuck, scrolled, in each other and over each other. */
static void test_seen_is_met(void)
{
    enum { PLAIN, CLIPPED, STUCK, TWICE, SCALED, OVER, SCROLLED, STUCK_IN_IT, CUT_BY_PARENT, FROM_BEHIND, KINDS };
    int k;
    for (k = 0; k < KINDS; ++k) {
        TvFx_ f;
        LnvNode page, host, tilt, other = {0u}, sv = {0u}, box[14];
        LnvColor8 col[14];
        const bool clips = k == CLIPPED || k == FROM_BEHIND, scrolls = k == SCROLLED || k == STUCK_IN_IT;
        int n = 0, i, x, y, bad = 0, seen = 0, view;
        if (!tv_open(&f, true)) {
            tv_close(&f);
            return;
        }
        page = host = tv_add(&f, lnv_ui_root(f.ui), LNV_WIDGET_ABSOLUTE, 0.0f, 0.0f);
        if (k == STUCK) {
            LnvNode col1;
            sv = tv_add(&f, page, LNV_WIDGET_SCROLL_VIEW, 280.0f, 200.0f);
            tv_place(&f, sv, 20.0f, 20.0f);
            col1 = tv_add(&f, sv, LNV_WIDGET_COLUMN, 0.0f, 0.0f);
            (void)tv_add(&f, col1, LNV_WIDGET_ABSOLUTE, 200.0f, 30.0f);
            tilt = tv_add(&f, col1, LNV_WIDGET_TILT_VIEW, 160.0f, 80.0f);
            tv_set(&f, tilt, LNV_PROP_STICKY, lnv_value_enum(LNV_PROP_STICKY_TOP));
            (void)tv_add(&f, col1, LNV_WIDGET_ABSOLUTE, 200.0f, 600.0f);
        } else {
            if (k == CUT_BY_PARENT) {
                host = tv_add(&f, page, LNV_WIDGET_ABSOLUTE, 120.0f, 90.0f);
                tv_place(&f, host, 90.0f, 60.0f);
                tv_set(&f, host, LNV_PROP_CLIP, lnv_value_bool(true));
            }
            tilt = tv_add(&f, host, LNV_WIDGET_TILT_VIEW, 160.0f, 120.0f);
            tv_place(&f, tilt, k == CUT_BY_PARENT ? -20.0f : 80.0f, k == CUT_BY_PARENT ? -10.0f : 60.0f);
        }
        tv_set(&f, tilt, LNV_PROP_PERSPECTIVE, tv_float(300.0f));
        tv_set(&f, tilt, LNV_PROP_ROTATE_Y, tv_float(k == SCALED ? 0.0f : k == FROM_BEHIND ? 215.0f : 45.0f));
        if (clips) tv_set(&f, tilt, LNV_PROP_CLIP, lnv_value_bool(true));
        if (k == SCALED) {
            LnvValue v = tv_move(0.0f, 0.0f);
            v.u.transform = lnv_mat3_mul(lnv_mat3_scale(1.3f, 0.8f), lnv_mat3_rotate(0.4f));
            tv_set(&f, tilt, LNV_PROP_ROTATE_X, tv_float(-50.0f));
            tv_set(&f, tilt, LNV_PROP_TRANSFORM, v);
        } else if (k == OVER) {
            other = tv_add(&f, page, LNV_WIDGET_TILT_VIEW, 160.0f, 120.0f);
            tv_place(&f, other, 120.0f, 80.0f);
            tv_set(&f, other, LNV_PROP_ROTATE_Y, tv_float(-50.0f));
            tv_set(&f, tilt, LNV_PROP_Z_INDEX, lnv_value_int(3));
            /* The view itself lies flat, and is met where its content has turned away: not if it is told so, as every container. */
            tv_set(&f, tilt, LNV_PROP_HIT_TEST_VISIBLE, lnv_value_bool(false));
        }
        for (view = 0; view < (k == OVER ? 2 : 1); ++view) {
            host = view == 0 ? tilt : other;
            if (k == TWICE) {
                host = tv_add(&f, host, LNV_WIDGET_TILT_VIEW, 160.0f, 120.0f);
                tv_set(&f, host, LNV_PROP_ROTATE_X, tv_float(40.0f));
            }
            if (k == FROM_BEHIND) (void)tv_add(&f, host, LNV_WIDGET_ABSOLUTE, 160.0f, 120.0f);
            if (scrolls) {
                LnvNode col1;
                sv = tv_add(&f, host, LNV_WIDGET_SCROLL_VIEW, 160.0f, 120.0f);
                col1 = tv_add(&f, sv, LNV_WIDGET_COLUMN, 0.0f, 0.0f);
                (void)tv_add(&f, col1, LNV_WIDGET_ABSOLUTE, 100.0f, 20.0f);
                for (i = 0; i < 5; ++i) {
                    box[n] = tv_add(&f, col1, LNV_WIDGET_ABSOLUTE, 130.0f - 10.0f * (float)i, 40.0f);
                    if (i == 0 && k == STUCK_IN_IT) tv_set(&f, box[n], LNV_PROP_STICKY, lnv_value_enum(LNV_PROP_STICKY_TOP));
                    n++;
                }
            } else {
                const LnvNode face = tv_add(&f, host, LNV_WIDGET_ABSOLUTE, clips ? 260.0f : 160.0f, k == STUCK ? 80.0f : 120.0f);
                box[n++] = face;
                for (i = 0; i < 5; ++i) {
                    box[n] = tv_add(&f, face, LNV_WIDGET_ABSOLUTE, 34.0f, 28.0f);
                    tv_place(&f, box[n], 8.0f + (float)(i % 3) * (clips ? 80.0f : 48.0f), 8.0f + (float)(i / 3) * 40.0f);
                    n++;
                }
            }
        }
        for (i = 0; i < n; ++i) {
            col[i] = lnv_color8((uint8_t)(40 + 15 * i), (uint8_t)(240 - 14 * i), (uint8_t)(60 + 37 * (i % 5)), 255u);
            tv_ground(&f, box[i], col[i]);
        }
        tv_step(&f, 16);
        if (sv.id != 0u) LNV_CHECK_OK(lnv_scroll_view_scroll_to(f.ui, sv, lnv_vec2(0.0f, k == STUCK ? 70.0f : 55.0f), false));
        for (i = 0; i < 30; ++i) tv_step(&f, 300);   /* scroll bars fade */
        tv_draw(&f);
        for (y = 1; y < TV_H - 1; y += 2) {
            for (x = 1; x < TV_W - 1; ++x) {
                const uint8_t *p = tv_at(&f, x, y);
                int is = -1, hit = -1;
                LnvNode h;
                if (memcmp(p, p + 4, 3u) != 0 || memcmp(p, p - 4, 3u) != 0 || memcmp(p, p + TV_PITCH, 3u) != 0 || memcmp(p, p - TV_PITCH, 3u) != 0) continue;
                for (i = 0; i < n; ++i) {
                    if (abs(p[0] - col[i].r) <= 2 && abs(p[1] - col[i].g) <= 2 && abs(p[2] - col[i].b) <= 2) is = i;
                }
                if (is < 0 && (p[0] | p[1] | p[2]) != 0u) continue;
                h = lnv_ui_hit_test(f.ui, lnv_vec2((float)x + 0.5f, (float)y + 0.5f));
                for (i = 0; i < n; ++i) hit = h.id == box[i].id ? i : hit;
                seen += is >= 0;
                if (is != hit && bad++ < 3) lnv_test_failf(__FILE__, __LINE__, "scene %d: at %d %d there is %d, a press meets %d", k, x, y, is, hit);
            }
        }
        LNV_CHECK(seen > 3000);
        tv_close(&f);
    }
}

/* What is behind the eye cannot be pressed, though the arithmetic has a place for it beyond the horizon. */
static void test_horizon(void)
{
    TvFx_ f;
    LnvNode page, tilt, face, button;
    int clicks = 0, x;
    LNV_REQUIRE(tv_open(&f, false));
    page = tv_add(&f, lnv_ui_root(f.ui), LNV_WIDGET_ABSOLUTE, 0.0f, 0.0f);
    tilt = tv_add(&f, page, LNV_WIDGET_TILT_VIEW, 320.0f, 120.0f);
    face = tv_add(&f, tilt, LNV_WIDGET_ABSOLUTE, 320.0f, 120.0f);
    button = tv_add(&f, face, LNV_WIDGET_BUTTON, 40.0f, 120.0f);   /* 120..160 to the left of the middle */
    LNV_CHECK_OK(lnv_node_on(f.ui, button, LNV_UI_EVENT_CLICK, 0u, tv_on_click, &clicks, NULL));
    tv_set(&f, tilt, LNV_PROP_ROTATE_Y, tv_float(80.0f));
    tv_set(&f, tilt, LNV_PROP_PERSPECTIVE, tv_float(100.0f));
    tv_step(&f, 16);
    for (x = 165; x < 320; x += 6) {
        tv_pointer(&f, LNV_EVENT_POINTER_DOWN, lnv_vec2((float)x, 60.0f), LNV_POINTER_MOUSE);
        tv_pointer(&f, LNV_EVENT_POINTER_UP, lnv_vec2((float)x, 60.0f), LNV_POINTER_MOUSE);
    }
    LNV_CHECK_EQ_INT(clicks, 0);
    tv_close(&f);
}

typedef struct TvOwn_ {
    int guard;
} TvOwn_;

static LnvResult tv_own_init(const LnvWidgetSelf *self)
{
    ((TvOwn_ *)self->state)->guard = 77;
    return LNV_OK;
}

static bool tv_own_event(const LnvWidgetSelf *self, LnvUiEvent *e)
{
    LNV_UNUSED(e);
    LNV_CHECK_EQ_INT(((TvOwn_ *)self->state)->guard, 77);
    return false;
}

/* `enterMotion` and `exitMotion` of what is on a card, and of the card: also of a derived class, which has no state any more then. */
static void test_leaving(void)
{
    LnvWidgetClassDesc d = lnv_widget_class_desc_default();
    LnvWidgetCallbacks cb;
    int k, i, was[2], now[2];
    memset(&cb, 0, sizeof(cb));
    cb.size = (uint32_t)sizeof(cb);
    cb.init = tv_own_init;
    cb.event = tv_own_event;
    d.name = "TvCard";
    d.base = "TiltView";
    d.content = LNV_CONTENT_MULTIPLE;
    d.callbacks = &cb;
    d.state_size = sizeof(TvOwn_);
    d.flags = LNV_WIDGET_CLASS_EXTENDS_BASE;
    for (k = 0; k < 5; ++k) {   /* the card, one of a derived class, what is on it, turned over, what slides in on it */
        TvFx_ f;
        LnvNode page, card, front, back;
        LnvWidgetClassId cls = LNV_WIDGET_TILT_VIEW;
        const LnvNode *goes;
        if (!tv_open(&f, true)) {
            tv_close(&f);
            return;
        }
        LNV_CHECK_OK(lnv_ui_enable_motion(f.ui));
        if (k == 1) LNV_CHECK_OK(lnv_ui_register_widget(f.ui, &d, &cls));
        page = tv_add(&f, lnv_ui_root(f.ui), LNV_WIDGET_ABSOLUTE, 0.0f, 0.0f);
        card = tv_add(&f, page, cls, 160.0f, 120.0f);
        tv_place(&f, card, 80.0f, 60.0f);
        front = tv_add(&f, card, LNV_WIDGET_ABSOLUTE, 160.0f, 120.0f);
        back = tv_add(&f, card, LNV_WIDGET_ABSOLUTE, 40.0f, 120.0f);
        tv_ground(&f, front, lnv_color8(200u, 0u, 0u, 255u));
        tv_ground(&f, back, lnv_color8(0u, 0u, 200u, 255u));
        goes = k < 2 ? &card : &front;
        tv_set(&f, *goes, LNV_PROP_EXIT_MOTION, lnv_value_flags(1u));   /* fade */
        tv_set(&f, back, LNV_PROP_ENTER_MOTION, lnv_value_flags(1u));
        tv_set(&f, *goes, LNV_PROP_MOTION_DURATION, tv_ms(200));
        tv_set(&f, back, LNV_PROP_MOTION_DURATION, tv_ms(200));
        if (k != 3) tv_set(&f, card, LNV_PROP_ROTATE_Y, tv_float(60.0f));
        if (k == 2) lnv_node_destroy(f.ui, back);
        for (i = 0; i < 20; ++i) tv_step(&f, 16);
        tv_draw(&f);
        tv_extent(&f, 0, was);
        LNV_CHECK(k == 3 ? was[0] == 80 && was[1] == 239 : was[0] > 100 && was[1] < 210);
        if (k == 3) {
            /* One side comes, the other one is gone: at once, and nothing of the front looks out beside the smaller back. */
            tv_set(&f, card, LNV_PROP_ROTATE_Y, tv_float(180.0f));
            tv_step(&f, 16);
            tv_draw(&f);
            tv_extent(&f, 0, now);
            LNV_CHECK(now[0] > now[1]);
            tv_extent(&f, 2, now);
            LNV_CHECK(now[1] - now[0] == 39 && tv_at(&f, (now[0] + now[1]) / 2, 120)[2] == 200u);
        } else if (k == 4) {
            /* It slides over the edge of what else is on the card: the layer has room for it. */
            const LnvNode wide = tv_add(&f, front, LNV_WIDGET_ABSOLUTE, 30.0f, 30.0f);
            int most = 0;
            tv_place(&f, wide, 130.0f, 40.0f);
            tv_ground(&f, wide, lnv_color8(0u, 200u, 0u, 255u));
            tv_set(&f, card, LNV_PROP_ROTATE_Y, tv_float(1.0f));
            tv_set(&f, wide, LNV_PROP_MOVE_MOTION, lnv_value_bool(true));
            for (i = 0; i < 4; ++i) tv_step(&f, 16);
            tv_place(&f, wide, 230.0f, 40.0f);
            for (i = 0; i < 60; ++i) {   /* a motion begins when it is drawn */
                tv_step(&f, 16);
                tv_draw(&f);
            }
            tv_place(&f, wide, 60.0f, 40.0f);   /* it is laid out inside, and seen outside */
            for (i = 0; i < 2; ++i) {
                int x;
                tv_step(&f, 16);
                tv_draw(&f);
                for (x = 200; x < TV_W; ++x) most = tv_at(&f, x, 115)[1] > 150u ? x : most;
            }
            LNV_CHECK(most > 290);
        } else {
            lnv_node_destroy(f.ui, *goes);
            for (i = 0; i < 4; ++i) {
                tv_step(&f, 16);
                tv_draw(&f);
                tv_extent(&f, 0, now);
                if (now[0] != was[0] || now[1] != was[1]) lnv_test_failf(__FILE__, __LINE__, "case %d, frame %d: %d..%d, before %d..%d", k, i, now[0], now[1], was[0], was[1]);
            }
        }
        for (i = 0; i < 100 && lnv_ui_needs_frame(f.ui, NULL); ++i) {
            tv_step(&f, 16);
            tv_draw(&f);
        }
        if (i == 100) lnv_test_failf(__FILE__, __LINE__, "case %d still wants frames", k);
        tv_close(&f);
    }
}

/* Other children than two, and the focus while they change. */
static void test_children(void)
{
    TvFx_ f;
    TvCard_ c;
    LnvNode more, first, lone;
    LNV_REQUIRE(tv_open(&f, false));
    tv_card(&f, &c);
    more = tv_add(&f, c.tilt, LNV_WIDGET_ABSOLUTE, 300.0f, 200.0f);
    tv_step(&f, 16);
    LNV_CHECK_NEAR(lnv_node_bounds(f.ui, c.tilt).w, 160.0f, 0.0f);   /* as large as the two sides; nobody sees the third */
    LNV_CHECK_NEAR(lnv_node_bounds(f.ui, c.tilt).h, 120.0f, 0.0f);
    lnv_node_destroy(f.ui, c.back);
    tv_step(&f, 16);
    LNV_CHECK_NEAR(lnv_node_bounds(f.ui, c.tilt).w, 300.0f, 0.0f);   /* now it is the back */
    lnv_node_destroy(f.ui, more);
    /* The back that has the focus becomes the third child: the focus goes to the one that is the back now. */
    c.back = tv_add(&f, c.tilt, LNV_WIDGET_ABSOLUTE, 160.0f, 120.0f);
    c.button[4] = tv_add(&f, c.back, LNV_WIDGET_BUTTON, 40.0f, 30.0f);
    tv_set(&f, c.tilt, LNV_PROP_ROTATE_Y, tv_float(180.0f));
    tv_step(&f, 16);
    LNV_CHECK_OK(lnv_node_focus(f.ui, c.button[4], LNV_FOCUS_TAB));
    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_ABSOLUTE, &first));
    LNV_CHECK_OK(lnv_node_insert_before(f.ui, c.tilt, first, c.front));
    tv_step(&f, 16);
    LNV_CHECK_EQ_U64(lnv_ui_focused(f.ui).id, c.button[0].id);
    lnv_node_destroy(f.ui, first);
    tv_step(&f, 16);
    LNV_CHECK_EQ_U64(lnv_ui_focused(f.ui).id, c.button[4].id);   /* and back */
    /* Turned over before there is a back. */
    lnv_node_destroy(f.ui, c.back);
    tv_step(&f, 16);
    LNV_CHECK_OK(lnv_node_focus(f.ui, c.button[1], LNV_FOCUS_TAB));
    c.back = tv_add(&f, c.tilt, LNV_WIDGET_ABSOLUTE, 160.0f, 120.0f);
    lone = tv_add(&f, c.back, LNV_WIDGET_BUTTON, 40.0f, 30.0f);
    tv_step(&f, 16);
    LNV_CHECK_EQ_U64(lnv_ui_focused(f.ui).id, lone.id);
    tv_close(&f);
}

/* It leans less when it is asked to, and not at all when there is to be less motion, while the mouse stands still. */
static void test_leans_less(void)
{
    TvFx_ f;
    TvCard_ c;
    LnvMat3 m;
    const LnvUiNode_ *n;
    const LnvUiProject_ *project;
    int i, k;
    if (!tv_open(&f, true)) {
        tv_close(&f);
        return;
    }
    tv_card(&f, &c);
    n = lnv_ui_get_node_(f.ui, c.tilt);
    project = lnv_uireg_class_by_slot_(f.ui, n->class_slot)->project;
    tv_set(&f, c.tilt, LNV_PROP_POINTER_TILT, tv_float(10.0f));
    tv_pointer(&f, LNV_EVENT_POINTER_MOVE, lnv_vec2(232.0f, 120.0f), LNV_POINTER_MOUSE);
    for (k = 0; k < 3; ++k) {
        if (k == 1) tv_set(&f, c.tilt, LNV_PROP_POINTER_TILT, tv_float(5.0f));
        if (k == 2) lnv_anim_driver_set_reduced_motion(f.ui->anim_driver, true);
        for (i = 0; i < 60 && (i == 0 || lnv_ui_needs_frame(f.ui, NULL)); ++i) {
            tv_step(&f, 16);
            tv_draw(&f);
        }
        LNV_CHECK(k < 2 ? i > 8 && i < 60 : i < 4);
        if (k == 2) LNV_CHECK(!project->matrix(f.ui, n, &m));
        else LNV_CHECK(project->matrix(f.ui, n, &m) && fabsf(m.m[0] - 80.0f * m.m[2] - cosf((k == 0 ? 9.0f : 4.5f) * 0.0174532925f)) < 1e-4f);
    }
    tv_pointer(&f, LNV_EVENT_POINTER_MOVE, lnv_vec2(90.0f, 70.0f), LNV_POINTER_MOUSE);
    for (i = 0; i < 5; ++i) {
        tv_step(&f, 16);
        tv_draw(&f);
    }
    LNV_CHECK(!project->matrix(f.ui, n, &m));
    tv_close(&f);
}

/* The keyboard on the screen and the arrow keys go by what is seen. */
static void test_keys(void)
{
    TvFx_ f;
    TvCard_ c;
    LnvNode field;
    LnvUiSafeInsets in = lnv_ui_safe_insets_default();
    LNV_REQUIRE(tv_open(&f, false));
    tv_card(&f, &c);
    field = tv_add(&f, c.front, LNV_WIDGET_TEXT_FIELD, 50.0f, 24.0f);
    tv_place(&f, field, 100.0f, 45.0f);   /* laid out at 105..129 in the window */
    tv_step(&f, 16);
    LNV_CHECK_OK(lnv_node_focus(f.ui, field, LNV_FOCUS_TAB));
    in.ime.bottom = 90.0f;   /* down to 150 there is room */
    in.ime_visible = true;
    LNV_CHECK_OK(lnv_ui_set_safe_insets(f.ui, &in));
    tv_step(&f, 16);
    LNV_CHECK_NEAR(f.ui->ime_pan_y, 0.0f, 0.0f);
    tv_set(&f, c.tilt, LNV_PROP_TRANSFORM, tv_move(0.0f, 70.0f));
    tv_step(&f, 16);
    tv_step(&f, 16);
    LNV_CHECK(f.ui->ime_pan_y < -30.0f);
    LNV_CHECK(f.caret.y + f.caret.h <= 150.0f);
    in.ime.bottom = 0.0f;
    in.ime_visible = false;
    LNV_CHECK_OK(lnv_ui_set_safe_insets(f.ui, &in));
    tv_set(&f, c.tilt, LNV_PROP_TRANSFORM, tv_move(0.0f, 0.0f));
    lnv_node_destroy(f.ui, field);
    tv_step(&f, 16);
    /* Upside down, what was above is below. */
    LNV_CHECK_OK(lnv_node_focus(f.ui, c.button[0], LNV_FOCUS_TAB));
    LNV_CHECK(lnv_ui_move_focus(f.ui, LNV_FOCUS_DOWN));
    LNV_CHECK_EQ_U64(lnv_ui_focused(f.ui).id, c.button[2].id);
    {
        LnvValue v = tv_move(0.0f, 0.0f);
        v.u.transform = lnv_mat3_rotate(3.14159265f);
        tv_set(&f, c.tilt, LNV_PROP_TRANSFORM, v);
    }
    tv_step(&f, 16);
    LNV_CHECK(lnv_ui_move_focus(f.ui, LNV_FOCUS_DOWN));
    LNV_CHECK_EQ_U64(lnv_ui_focused(f.ui).id, c.button[0].id);
    tv_close(&f);
}

/* Without a renderer nothing is ever drawn, and the size of the source is known all the same. */
static void test_mirror_size(void)
{
    TvFx_ f;
    LnvNode page, src, view;
    int i;
    LNV_REQUIRE(tv_open(&f, false));
    page = tv_add(&f, lnv_ui_root(f.ui), LNV_WIDGET_ABSOLUTE, 0.0f, 0.0f);
    view = tv_add(&f, page, LNV_WIDGET_MIRROR_VIEW, 0.0f, 0.0f);   /* measured before what it shows */
    src = tv_add(&f, page, LNV_WIDGET_ABSOLUTE, 60.0f, 40.0f);
    LNV_CHECK_OK(lnv_mirror_view_set_source(f.ui, view, src));
    for (i = 0; i < 2; ++i) {
        tv_step(&f, 16);
        tv_step(&f, 16);
        LNV_CHECK_NEAR(lnv_node_bounds(f.ui, view).w, i == 0 ? 60.0f : 90.0f, 0.0f);
        LNV_CHECK_NEAR(lnv_node_bounds(f.ui, view).h, 40.0f, 0.0f);
        LNV_CHECK(!lnv_ui_needs_frame(f.ui, NULL));
        tv_set(&f, src, LNV_PROP_WIDTH, tv_len(90.0f));
    }
    tv_close(&f);
}

/* The tabs of a TabView on a card: a screen reader that asks what is at the place where it has been told that a tab is hears of that tab. */
static void test_parts(void)
{
    TvFx_ f;
    LnvNode page, tilt, tabs;
    LnvSemanticId ids[16];
    uint32_t n, k;
    int i, found = 0;
    LNV_REQUIRE(tv_open(&f, false));
    page = tv_add(&f, lnv_ui_root(f.ui), LNV_WIDGET_ABSOLUTE, 0.0f, 0.0f);
    tilt = tv_add(&f, page, LNV_WIDGET_TILT_VIEW, 240.0f, 140.0f);
    tv_place(&f, tilt, 40.0f, 40.0f);
    tabs = tv_add(&f, tilt, LNV_WIDGET_TAB_VIEW, 240.0f, 140.0f);
    for (i = 0; i < 3; ++i) (void)tv_add(&f, tabs, LNV_WIDGET_PANEL, 0.0f, 0.0f);
    tv_set(&f, tilt, LNV_PROP_ROTATE_Y, tv_float(50.0f));
    tv_set(&f, tilt, LNV_PROP_PERSPECTIVE, tv_float(400.0f));
    tv_step(&f, 16);
    n = lnv_ui_semantic_children_ex(f.ui, lnv_semantic_id_node(tabs), ids, 16u);
    LNV_REQUIRE(n <= 16u);
    for (k = 0u; k < n; ++k) {
        LnvSemanticInfo info = lnv_semantic_info_init();
        LnvSemanticId hit;
        if (ids[k].sub_id == 0u) continue;
        LNV_CHECK_OK(lnv_ui_semantic_info(f.ui, ids[k], &info));
        hit = lnv_ui_semantic_hit_test(f.ui, lnv_vec2(info.bounds_dip.x + 0.5f * info.bounds_dip.w, info.bounds_dip.y + 0.5f * info.bounds_dip.h));
        LNV_CHECK_EQ_U64(hit.node.id, ids[k].node.id);
        LNV_CHECK_EQ_U64(hit.sub_id, ids[k].sub_id);
        found++;
    }
    LNV_CHECK_EQ_INT(found, 3);
    tv_close(&f);
}

/* A filter around a card that leans out of its box: the layer has room for it. And one whose texture is destroyed while it is in use. */
static void test_filter_around(void)
{
    TvFx_ f;
    TvCard_ c;
    uint8_t *plain;
    LnvFilterOp op = lnv_filter_saturate(1.0f);   /* changes nothing */
    LnvGpuTextureDesc td = lnv_gpu_texture_desc_default();
    LnvGpuTexture t = {0u};
    int i, wrong = 0;
    if (!tv_open(&f, true)) {
        tv_close(&f);
        return;
    }
    tv_card(&f, &c);
    tv_set(&f, c.tilt, LNV_PROP_ROTATE_Y, tv_float(50.0f));
    tv_set(&f, c.tilt, LNV_PROP_PERSPECTIVE, tv_float(120.0f));
    tv_step(&f, 16);
    tv_draw(&f);
    plain = (uint8_t *)malloc((size_t)TV_PITCH * TV_H);
    LNV_REQUIRE(plain != NULL);
    memcpy(plain, f.px, (size_t)TV_PITCH * TV_H);
    {   /* it does lean out of it */
        int out = 0;
        for (i = 0; i < TV_W; ++i) out += tv_at(&f, i, 55)[0] > 100u;
        LNV_CHECK(out > 10);
    }
    tv_set(&f, c.tilt, LNV_PROP_FILTER, lnv_value_filters(&op, 1u));
    tv_step(&f, 16);
    tv_draw(&f);
    for (i = 0; i < TV_PITCH * TV_H; ++i) wrong += abs((int)plain[i] - (int)f.px[i]) > 2;
    LNV_CHECK_EQ_INT(wrong, 0);
    /* The picture without the filter is better than none, and an error in every frame. */
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.width = 16u;
    td.height = 1u;
    td.usage = LNV_GPU_TEXTURE_SAMPLED | LNV_GPU_TEXTURE_RENDER_TARGET;
    LNV_CHECK_OK(lnv_gpu_texture_create(f.dev, &td, NULL, &t));
    op = lnv_filter_color_lut(t, LNV_FILTER_LUT_GRADIENT);
    for (i = 0; i < 2; ++i) tv_set(&f, c.tilt, i == 0 ? LNV_PROP_FILTER : LNV_PROP_BACKDROP_FILTER, lnv_value_filters(&op, 1u));
    tv_step(&f, 16);
    tv_draw(&f);
    lnv_gpu_texture_destroy(f.dev, t);
    for (i = 0; i < 2; ++i) {
        tv_step(&f, 16);
        tv_draw(&f);   /* checks lnv_ui_draw */
        LNV_CHECK(tv_at(&f, 160, 63)[0] == 200u);
    }
    free(plain);
    tv_close(&f);
}

LNV_TEST_SUITE(ui_tilt) = {
    {"ui.tilt.presses", test_tilt_presses},
    {"ui.tilt.sides", test_tilt_sides},
    {"ui.tilt.places", test_tilt_places},
    {"ui.tilt.pointer", test_tilt_pointer},
    {"ui.tilt.pixels", test_tilt_pixels},
    {"ui.tilt.mirror", test_mirror},
    {"ui.tilt.mirror_motion", test_mirror_motion},
    {"ui.tilt.cursor", test_cursor},
    {"ui.tilt.follow", test_follow},
    {"ui.tilt.text_places", test_text_places},
    {"ui.tilt.small_buttons", test_small_buttons},
    {"ui.tilt.taken_out", test_taken_out},
    {"ui.tilt.inside_each_other", test_inside_each_other},
    {"ui.tilt.seen_is_met", test_seen_is_met},
    {"ui.tilt.horizon", test_horizon},
    {"ui.tilt.leaving", test_leaving},
    {"ui.tilt.children", test_children},
    {"ui.tilt.leans_less", test_leans_less},
    {"ui.tilt.keys", test_keys},
    {"ui.tilt.mirror_size", test_mirror_size},
    {"ui.tilt.parts", test_parts},
    {"ui.tilt.filter_around", test_filter_around},
};
LNV_TEST_SUITE_COUNT(ui_tilt);
