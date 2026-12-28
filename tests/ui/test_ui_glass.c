/*
 * Lunivect UI tests - GlassView (T6-FX-10, RFC-0054 §3).
 * SPDX-License-Identifier: MIT
 *
 * What the control draws is compared with the same glass drawn by hand on the same picture.
 */
#include "ui_internal.h"
#include "lnv_test.h"
#include "lunivect/core/color_ops.h"
#include "lunivect/render2d_effects.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

enum { GV_W = 320, GV_H = 200, GV_PITCH = 1280 };

typedef struct GvFx_ {
    LnvContext *ctx;
    LnvGpuDevice *dev;
    LnvRender2D *r2d;
    LnvUi *ui;
    LnvGpuTexture tex;
    LnvGpuBuffer rb;
    uint8_t *px;
    int64_t now_ns;
    LnvNode page;
} GvFx_;

static LnvValue gv_float(float f) { LnvValue v; memset(&v, 0, sizeof(v)); v.type = LNV_VALUE_FLOAT; v.u.f = f; return v; }
static LnvValue gv_len(float dip) { LnvValue v; memset(&v, 0, sizeof(v)); v.type = LNV_VALUE_LENGTH; v.u.length.value = dip; v.u.length.unit = LNV_UNIT_DP; return v; }
static LnvValue gv_radius(float r) { LnvValue v; memset(&v, 0, sizeof(v)); v.type = LNV_VALUE_CORNER_RADII; v.u.radii = lnv_corner_radii(r); return v; }

static void gv_set(GvFx_ *f, LnvNode n, LnvPropId id, LnvValue v) { LNV_CHECK_OK(lnv_node_set(f->ui, n, id, &v)); }

static LnvNode gv_add(GvFx_ *f, LnvNode parent, LnvWidgetClassId cls, LnvRect at)
{
    LnvNode n = {0u};
    LNV_CHECK_OK(lnv_node_create(f->ui, cls, &n));
    if (at.w > 0.0f) gv_set(f, n, LNV_PROP_WIDTH, gv_len(at.w));
    if (at.h > 0.0f) gv_set(f, n, LNV_PROP_HEIGHT, gv_len(at.h));
    gv_set(f, n, LNV_PROP_ABSOLUTE_LEFT, gv_len(at.x));
    gv_set(f, n, LNV_PROP_ABSOLUTE_TOP, gv_len(at.y));
    LNV_CHECK_OK(lnv_node_append(f->ui, parent, n));
    return n;
}

static void gv_ground(GvFx_ *f, LnvNode n, LnvColor8 c) { gv_set(f, n, LNV_PROP_BACKGROUND, lnv_value_brush(lnv_paint_solid(c))); }

static bool gv_tall;                       /* the picture is 600 high, and not the same everywhere */

/* Something behind the glass: stripes from black to white. */
static void gv_scenery(LnvCanvas *c)
{
    int i;
    for (i = 0; i < 20; ++i) {
        const LnvPaint p = lnv_paint_solid(lnv_color8((uint8_t)(i * 13), (uint8_t)(i % 3 * 120), (uint8_t)(255 - i * 12), 255u));
        lnv_canvas_fill_rect(c, lnv_rect((float)i * 16.0f, 0.0f, 16.0f, gv_tall ? 600.0f : (float)GV_H), &p);
    }
    for (i = 0; gv_tall && i < 20; ++i) {
        const LnvPaint p = lnv_paint_solid(lnv_color8((uint8_t)(250 - i * 12), (uint8_t)(i * 12), 60u, 255u));
        lnv_canvas_fill_rect(c, lnv_rect(0.0f, 30.0f * (float)i, (float)GV_W, 9.0f), &p);
    }
}

static void gv_canvas(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    LNV_UNUSED(self);
    LNV_UNUSED(bounds);
    gv_scenery(canvas);
}

static bool gv_open(GvFx_ *f, bool gpu)
{
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvWidgetClassDesc cd = lnv_widget_class_desc_default();
    LnvWidgetCallbacks cb;
    LnvWidgetClassId scene = 0u;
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
        td.width = GV_W;
        td.height = GV_H;
        td.mip_levels = td.sample_count = 1u;
        td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
        memset(&bd, 0, sizeof(bd));
        bd.size = (uint32_t)sizeof(bd);
        bd.byte_size = (uint64_t)GV_PITCH * GV_H;
        bd.usage = LNV_GPU_BUFFER_COPY_DST;
        bd.memory = LNV_GPU_MEMORY_READBACK;
        if (lnv_gpu_texture_create(f->dev, &td, NULL, &f->tex) != LNV_OK || lnv_gpu_buffer_create(f->dev, &bd, NULL, &f->rb) != LNV_OK) return false;
        f->px = (uint8_t *)calloc(GV_PITCH, GV_H);
        if (f->px == NULL) return false;
        ud.render2d = f->r2d;
    }
#else
    if (gpu) return false;
#endif
    if (lnv_ui_create(f->ctx, &ud, &f->ui) != LNV_OK) return false;
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(f->ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC));
    LNV_CHECK_OK(lnv_ui_register_widget_glass_view(f->ui));
    memset(&cb, 0, sizeof(cb));
    cb.size = (uint32_t)sizeof(cb);
    cb.draw = gv_canvas;
    cd.name = "GvScene";
    cd.callbacks = &cb;
    LNV_CHECK_OK(lnv_ui_register_widget(f->ui, &cd, &scene));
    f->page = gv_add(f, lnv_ui_root(f->ui), LNV_WIDGET_ABSOLUTE, lnv_rect(0.0f, 0.0f, 0.0f, 0.0f));
    (void)gv_add(f, f->page, scene, lnv_rect(0.0f, 0.0f, (float)GV_W, (float)GV_H));
    return true;
}

static void gv_close(GvFx_ *f)
{
    if (f->ui != NULL) lnv_ui_destroy(f->ui);
    free(f->px);
    if (f->rb.id != 0u) lnv_gpu_buffer_destroy(f->dev, f->rb);
    if (f->tex.id != 0u) lnv_gpu_texture_destroy(f->dev, f->tex);
    if (f->r2d != NULL) lnv_render2d_destroy(f->r2d);
    if (f->dev != NULL) lnv_gpu_device_destroy(f->dev);
    lnv_context_destroy(f->ctx);
}

static void gv_step(GvFx_ *f, int ms)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    f->now_ns += ms * LNV_NS_PER_MS;
    fi.width = (float)GV_W;
    fi.height = (float)GV_H;
    fi.time_ns = f->now_ns;
    LNV_CHECK_OK(lnv_ui_begin_frame(f->ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(f->ui));
}

typedef struct GvByHand_ {
    LnvCanvasGlass g[4];
    LnvGlassShape shapes[4][8];
    LnvRect clip[4];                       /* of the glass; without a width: none */
    LnvFilterOp ops[3];
    uint32_t count;
    float scrolled;                        /* what is behind it is higher up, in `view` */
    LnvRect view;
} GvByHand_;

/* The UI, or what is drawn by hand. */
static void gv_draw(GvFx_ *f, const GvByHand_ *hand)
{
    LnvRender2DTarget rt;
    LnvCanvas *canvas = NULL;
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuTextureRegion reg;
    uint32_t i;
    LNV_REQUIRE(lnv_gpu_begin_frame(f->dev, NULL) == LNV_OK);
    memset(&rt, 0, sizeof(rt));
    rt.size = (uint32_t)sizeof(rt);
    rt.texture = f->tex;
    rt.load = LNV_GPU_LOAD_CLEAR;
    rt.clear_color = lnv_color8(0u, 0u, 0u, 255u);
    rt.content_scale = 1.0f;
    rt.time_ns = f->now_ns;
    LNV_REQUIRE(lnv_render2d_begin(f->r2d, &rt, &canvas) == LNV_OK);
    if (hand == NULL) {
        LNV_CHECK_OK(lnv_ui_draw(f->ui, canvas));
    } else {
        if (hand->view.w > 0.0f) {
            const LnvMat3 up = lnv_mat3_translate(hand->view.x, hand->view.y - hand->scrolled);
            lnv_canvas_push_clip_rect(canvas, hand->view);
            lnv_canvas_push_transform(canvas, &up);
        }
        gv_scenery(canvas);
        if (hand->view.w > 0.0f) {
            lnv_canvas_pop(canvas);
            lnv_canvas_pop(canvas);
        }
        for (i = 0u; i < hand->count; ++i) {
            if (hand->clip[i].w > 0.0f) lnv_canvas_push_clip_rect(canvas, hand->clip[i]);
            lnv_canvas_draw_glass(canvas, &hand->g[i]);
            if (hand->clip[i].w > 0.0f) lnv_canvas_pop(canvas);
        }
    }
    LNV_CHECK_OK(lnv_render2d_end(f->r2d, canvas, NULL));
    memset(&reg, 0, sizeof(reg));
    reg.width = GV_W;
    reg.height = GV_H;
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f->dev, &cmd) == LNV_OK);
    lnv_gpu_cmd_copy_texture_to_buffer(cmd, f->tex, &reg, f->rb, 0u, GV_PITCH);
    LNV_REQUIRE(lnv_gpu_submit(f->dev, cmd) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_end_frame(f->dev) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_wait_idle(f->dev) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_buffer_read(f->dev, f->rb, 0u, f->px, (uint64_t)GV_PITCH * GV_H) == LNV_OK);
}

static const uint8_t *gv_at(const GvFx_ *f, int x, int y) { return f->px + (size_t)y * GV_PITCH + (size_t)x * 4u; }

static const LnvColor8 gv_tint = {30u, 40u, 60u, 90u};

/* One more call of lnv_canvas_draw_glass, as the control does it for white text and `gv_tint`. */
static void gv_hand(GvByHand_ *h, const LnvRect *at, uint32_t count, float radius, float bevel, float merge)
{
    LnvCanvasGlass *g = &h->g[h->count];
    const float most = lnv_canvas_glass_default().bevel;
    uint32_t i;
    *g = lnv_canvas_glass_default();
    for (i = 0u; i < count; ++i) {
        h->shapes[h->count][i].rect = at[i];
        h->shapes[h->count][i].radii = lnv_corner_radii(radius);
    }
    h->ops[0] = lnv_filter_blur(6.0f);
    h->ops[1] = lnv_filter_saturate(1.3f);
    h->ops[2] = lnv_effect_legible(lnv_color8(255u, 255u, 255u, 255u), lnv_color8(gv_tint.r, gv_tint.g, gv_tint.b, 255u), 4.5f);
    g->shapes = h->shapes[h->count];
    g->shape_count = count;
    g->filters = h->ops;
    g->filter_count = 3u;
    g->tint = gv_tint;
    g->merge = merge;
    g->depth *= bevel / most;
    g->bevel = bevel;
    h->count++;
}

static void gv_compare(GvFx_ *f, const GvByHand_ *hand, const char *what)
{
    uint8_t *got = (uint8_t *)malloc((size_t)GV_PITCH * GV_H);
    int i, wrong = 0, most = 0;
    LNV_REQUIRE(got != NULL);
    gv_step(f, 16);
    gv_draw(f, NULL);
    memcpy(got, f->px, (size_t)GV_PITCH * GV_H);
    gv_draw(f, hand);
    for (i = 0; i < GV_PITCH * GV_H; ++i) {
        const int d = abs((int)got[i] - (int)f->px[i]);
        wrong += d > 1;
        if (d > most) most = d;
    }
    if (wrong > 0) lnv_test_failf(__FILE__, __LINE__, "%s: %d numbers differ, up to %d", what, wrong, most);
    free(got);
}

static LnvNode gv_glass(GvFx_ *f, LnvNode parent, LnvRect at, float radius)
{
    const LnvNode n = gv_add(f, parent, LNV_WIDGET_GLASS_VIEW, at);
    LnvValue white;
    memset(&white, 0, sizeof(white));
    white.type = LNV_VALUE_COLOR;
    white.u.color = lnv_color8(255u, 255u, 255u, 255u);
    gv_ground(f, n, gv_tint);
    gv_set(f, n, LNV_PROP_FOREGROUND, white);
    gv_set(f, n, LNV_PROP_CORNER_RADIUS, gv_radius(radius));
    return n;
}

static void test_glass_one(void)
{
    GvFx_ f;
    GvByHand_ h;
    LnvNode n;
    LnvRect at = lnv_rect(40.0f, 30.0f, 200.0f, 80.0f);
    LnvCanvasGlass own = lnv_canvas_glass_default();
    LnvValue v;
    if (!gv_open(&f, true)) {
        gv_close(&f);
        return;
    }
    n = gv_glass(&f, f.page, at, 20.0f);
    memset(&h, 0, sizeof(h));
    gv_hand(&h, &at, 1u, 20.0f, 12.0f, 0.0f);
    gv_compare(&f, &h, "one piece");
    /* A flat one is thinner, and so is one with small corners. */
    gv_set(&f, n, LNV_PROP_HEIGHT, gv_len(28.0f));
    at.h = 28.0f;
    h.count = 0u;
    gv_hand(&h, &at, 1u, 20.0f, 7.0f, 0.0f);
    gv_compare(&f, &h, "a flat piece");
    gv_set(&f, n, LNV_PROP_CORNER_RADIUS, gv_radius(4.0f));
    h.count = 0u;
    gv_hand(&h, &at, 1u, 4.0f, 4.0f, 0.0f);
    gv_compare(&f, &h, "small corners");
    gv_set(&f, n, LNV_PROP_CORNER_RADIUS, gv_radius(14.0f));
    /* Numbers of its own, and none any more. */
    own.bevel = 5.0f;
    own.refraction = 1.2f;
    own.light = lnv_vec2(1.0f, 0.0f);
    LNV_CHECK_OK(lnv_glass_view_set_glass(f.ui, n, &own));
    h.count = 0u;
    gv_hand(&h, &at, 1u, 14.0f, 5.0f, 0.0f);
    h.g[0].depth = own.depth;
    h.g[0].refraction = 1.2f;
    h.g[0].light = own.light;
    gv_compare(&f, &h, "numbers of its own");
    LNV_CHECK_OK(lnv_glass_view_set_glass(f.ui, n, NULL));
    /* Filters of its own are taken as they are. */
    h.count = 0u;
    gv_hand(&h, &at, 1u, 14.0f, 7.0f, 0.0f);
    h.ops[0] = lnv_filter_blur(3.0f);
    h.g[0].filter_count = 1u;
    v = lnv_value_filters(h.ops, 1u);
    gv_set(&f, n, LNV_PROP_BACKDROP_FILTER, v);
    gv_compare(&f, &h, "filters of its own");
    own.refraction = 9.0f;
    LNV_CHECK_EQ_INT(lnv_glass_view_set_glass(f.ui, n, &own), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_glass_view_set_glass(f.ui, f.page, NULL), LNV_ERR_INVALID_ARGUMENT);
    lnv_node_destroy(f.ui, n);
    LNV_CHECK_EQ_INT(lnv_glass_view_set_glass(f.ui, n, NULL), LNV_ERR_STALE_HANDLE);
    gv_close(&f);
}

static void test_glass_group(void)
{
    GvFx_ f;
    GvByHand_ h;
    LnvNode group, row, n[12];
    LnvRect at[12];
    LnvValue v;
    int i;
    if (!gv_open(&f, true)) {
        gv_close(&f);
        return;
    }
    group = gv_add(&f, f.page, LNV_WIDGET_GLASS_VIEW, lnv_rect(10.0f, 10.0f, 300.0f, 180.0f));
    gv_set(&f, group, LNV_PROP_GLASS_GROUP, lnv_value_bool(true));
    gv_set(&f, group, LNV_PROP_GLASS_MERGE, gv_float(14.0f));
    /* Some levels between the group and its pieces, one of them scaled. */
    row = gv_add(&f, group, LNV_WIDGET_ABSOLUTE, lnv_rect(0.0f, 0.0f, 0.0f, 0.0f));
    for (i = 0; i < 3; ++i) n[i] = gv_glass(&f, row, lnv_rect(10.0f + 58.0f * (float)i, 20.0f, 50.0f, 50.0f), 20.0f);
    for (i = 0; i < 3; ++i) at[i] = lnv_rect(20.0f + 58.0f * (float)i, 30.0f, 50.0f, 50.0f);
    memset(&h, 0, sizeof(h));
    gv_hand(&h, at, 3u, 20.0f, 12.0f, 14.0f);
    gv_compare(&f, &h, "three in a group");
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_TRANSFORM;
    v.u.transform = lnv_mat3_scale(1.2f, 1.2f);   /* about its middle */
    gv_set(&f, n[1], LNV_PROP_TRANSFORM, v);
    h.count = 0u;
    at[1] = lnv_rect(73.0f, 25.0f, 60.0f, 60.0f);
    gv_hand(&h, at, 3u, 20.0f, 12.0f, 14.0f);
    h.shapes[0][1].radii = lnv_corner_radii(24.0f);
    gv_compare(&f, &h, "one of them larger");
    /* One that is hidden is none; one of another colour does not flow together with them. */
    gv_set(&f, n[1], LNV_PROP_VISIBILITY, lnv_value_enum(LNV_PROP_VISIBILITY_HIDDEN));
    gv_ground(&f, n[2], lnv_color8(gv_tint.r, gv_tint.g, gv_tint.b, 120u));
    h.count = 0u;
    gv_hand(&h, at, 1u, 20.0f, 12.0f, 14.0f);
    gv_hand(&h, at + 2, 1u, 20.0f, 12.0f, 14.0f);
    h.g[1].tint.a = 120u;
    gv_compare(&f, &h, "another colour");
    /* A piece that is turned draws itself. */
    gv_set(&f, n[1], LNV_PROP_VISIBILITY, lnv_value_enum(LNV_PROP_VISIBILITY_VISIBLE));
    v.u.transform = lnv_mat3_rotate(0.3f);
    gv_set(&f, n[1], LNV_PROP_TRANSFORM, v);
    gv_step(&f, 16);
    gv_draw(&f, NULL);
    LNV_CHECK(gv_at(&f, 103, 55)[2] < 190u);   /* in the middle of it: darker than the stripe behind */
    /* More than one call takes. */
    for (i = 0; i < 3; ++i) lnv_node_destroy(f.ui, n[i]);
    for (i = 0; i < 12; ++i) {
        at[i] = lnv_rect(20.0f + 24.0f * (float)(i % 6), 100.0f + 30.0f * (float)(i / 6), 20.0f, 24.0f);
        n[i] = gv_glass(&f, row, lnv_rect(at[i].x - 10.0f, at[i].y - 10.0f, 20.0f, 24.0f), 10.0f);
    }
    h.count = 0u;
    gv_hand(&h, at, 8u, 10.0f, 5.0f, 14.0f);
    gv_hand(&h, at + 8, 4u, 10.0f, 5.0f, 14.0f);
    gv_compare(&f, &h, "twelve pieces");
    gv_close(&f);
}

static int gv_clicks;

static void gv_on_click(LnvUi *ui, LnvUiEvent *e, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(e);
    LNV_UNUSED(user);
    gv_clicks++;
}

static void gv_pointer(GvFx_ *f, LnvEventType type, float x, float y)
{
    LnvEvent e;
    memset(&e, 0, sizeof(e));
    e.type = type;
    e.timestamp_ns = f->now_ns;
    e.u.pointer.pointer_id = 1u;
    e.u.pointer.pointer_type = LNV_POINTER_MOUSE;
    e.u.pointer.x = x;
    e.u.pointer.y = y;
    if (type != LNV_EVENT_POINTER_MOVE) e.u.pointer.button = LNV_BUTTON_LEFT;
    LNV_CHECK_OK(lnv_ui_push_event(f->ui, &e));
    gv_step(f, 1);
}

/* Clicks go through the empty places of a group, and the light follows the mouse and comes to rest. */
static void test_glass_pointer(void)
{
    GvFx_ f;
    LnvNode below, group, piece;
    int i;
    LNV_REQUIRE(gv_open(&f, false));
    gv_clicks = 0;
    below = gv_add(&f, f.page, LNV_WIDGET_BUTTON, lnv_rect(0.0f, 0.0f, 300.0f, 200.0f));
    LNV_CHECK_OK(lnv_node_on(f.ui, below, LNV_UI_EVENT_CLICK, 0u, gv_on_click, NULL, NULL));
    group = gv_add(&f, f.page, LNV_WIDGET_GLASS_VIEW, lnv_rect(0.0f, 0.0f, 300.0f, 200.0f));
    gv_set(&f, group, LNV_PROP_GLASS_GROUP, lnv_value_bool(true));
    piece = gv_glass(&f, gv_add(&f, group, LNV_WIDGET_ABSOLUTE, lnv_rect(0.0f, 0.0f, 0.0f, 0.0f)), lnv_rect(100.0f, 50.0f, 100.0f, 100.0f), 20.0f);
    gv_set(&f, lnv_node_parent(f.ui, piece), LNV_PROP_HIT_TEST_VISIBLE, lnv_value_bool(false));
    gv_step(&f, 16);
    gv_pointer(&f, LNV_EVENT_POINTER_DOWN, 20.0f, 20.0f);
    gv_pointer(&f, LNV_EVENT_POINTER_UP, 20.0f, 20.0f);
    LNV_CHECK_EQ_INT(gv_clicks, 1);
    gv_pointer(&f, LNV_EVENT_POINTER_DOWN, 150.0f, 100.0f);
    gv_pointer(&f, LNV_EVENT_POINTER_UP, 150.0f, 100.0f);
    LNV_CHECK_EQ_INT(gv_clicks, 1);
    gv_pointer(&f, LNV_EVENT_POINTER_MOVE, 190.0f, 100.0f);
    gv_step(&f, 16);
    LNV_CHECK(f.ui->late == NULL);   /* not asked for */
    gv_set(&f, group, LNV_PROP_GLASS_POINTER_LIGHT, lnv_value_bool(true));
    gv_pointer(&f, LNV_EVENT_POINTER_MOVE, 191.0f, 101.0f);
    LNV_CHECK(f.ui->late != NULL);
    for (i = 0; i < 200 && f.ui->late != NULL; ++i) gv_step(&f, 16);
    LNV_CHECK(i > 5 && i < 80);
    gv_pointer(&f, LNV_EVENT_POINTER_MOVE, 20.0f, 20.0f);
    LNV_CHECK(f.ui->late != NULL);
    for (i = 0; i < 200 && f.ui->late != NULL; ++i) gv_step(&f, 16);
    LNV_CHECK(i > 5 && i < 80 && !lnv_ui_needs_frame(f.ui, NULL));
    gv_close(&f);
}

/* Whoever wants less transparency gets a ground that nothing shines through, with a line around it, also in a group. */
static void test_glass_opaque(void)
{
    GvFx_ f;
    LnvNode group, piece;
    int k, x;
    if (!gv_open(&f, true)) {
        gv_close(&f);
        return;
    }
    group = gv_add(&f, f.page, LNV_WIDGET_GLASS_VIEW, lnv_rect(0.0f, 0.0f, 300.0f, 200.0f));
    piece = gv_glass(&f, group, lnv_rect(20.0f, 20.0f, 250.0f, 120.0f), 0.0f);
    LNV_CHECK_OK(lnv_ui_set_reduced_transparency(f.ui, true));
    for (k = 0; k < 2; ++k) {
        gv_set(&f, group, LNV_PROP_GLASS_GROUP, lnv_value_bool(k == 1));
        gv_step(&f, 16);
        gv_draw(&f, NULL);
        for (x = 24; x < 246; ++x) LNV_CHECK(memcmp(gv_at(&f, x, 60), gv_at(&f, 24, 60), 4u) == 0);
    }
    LNV_UNUSED(piece);
    gv_close(&f);
}

/* White text on whatever is behind: no pixel of the glass, but for the light on the rim, is too light for it. */
static void test_glass_legible(void)
{
    GvFx_ f;
    LnvNode n;
    int x, y, k;
    if (!gv_open(&f, true)) {
        gv_close(&f);
        return;
    }
    n = gv_glass(&f, f.page, lnv_rect(10.0f, 10.0f, 300.0f, 160.0f), 20.0f);
    for (k = 0; k < 2; ++k) {
        const float ratio = k == 0 ? 4.4f : 2.9f;
        int wrong = 0, varied = 0;
        if (k == 1) gv_set(&f, n, LNV_PROP_GLASS_STYLE, lnv_value_enum(LNV_PROP_GLASS_STYLE_CLEAR));
        gv_step(&f, 16);
        gv_draw(&f, NULL);
        for (y = 30; y < 150; ++y) {
            for (x = 30; x < 290; ++x) {
                const uint8_t *p = gv_at(&f, x, y);
                wrong += lnv_color_contrast_ratio(lnv_color8(255u, 255u, 255u, 255u), lnv_color8(p[0], p[1], p[2], 255u)) < ratio;
                varied += abs((int)p[2] - (int)gv_at(&f, 160, 90)[2]) > 12;
            }
        }
        LNV_CHECK_EQ_INT(wrong, 0);
        LNV_CHECK(varied > 2000);   /* and it is still glass */
    }
    gv_close(&f);
}

/* A key: glass that the theme makes larger while it is pressed, in a group with one that stays as it is; and a colour for the mouse. */
static void test_glass_states(void)
{
    GvFx_ f;
    GvByHand_ h;
    LnvNode group, key, button;
    LnvStyleSetter set[4];
    LnvStyleRule rules[3];
    LnvThemeDesc td = lnv_theme_desc_default();
    LnvTheme *th = NULL;
    LnvRect at[2] = {{40.0f, 60.0f, 60.0f, 50.0f}, {110.0f, 60.0f, 60.0f, 50.0f}};
    LnvValue v;
    float before = 1.0f;
    int i, moved = 0;
    if (!gv_open(&f, true)) {
        gv_close(&f);
        return;
    }
    memset(set, 0, sizeof(set));
    memset(rules, 0, sizeof(rules));
    set[0].property = set[2].property = "transform";
    set[0].value.type = set[2].value.type = LNV_VALUE_TRANSFORM;
    set[0].value.u.transform = lnv_mat3_identity();
    set[2].value.u.transform = lnv_mat3_scale(1.12f, 1.12f);
    set[1].property = set[3].property = "background";
    set[1].value = lnv_value_brush(lnv_paint_solid(gv_tint));
    set[3].value = lnv_value_brush(lnv_paint_solid(lnv_color8(gv_tint.r, gv_tint.g, gv_tint.b, 150u)));
    for (i = 0; i < 4; ++i) set[i].transition_ns = 96 * LNV_NS_PER_MS;
    for (i = 0; i < 3; ++i) {
        rules[i].widget = "GlassView";
        rules[i].style_class = "key";
        rules[i].setter_count = 1u;
    }
    rules[0].setters = set;
    rules[0].setter_count = 2u;
    rules[1].setters = &set[3];
    rules[1].states = LNV_STATE_HOVER;
    rules[2].setters = &set[2];
    rules[2].states = LNV_STATE_PRESSED;
    td.rules = rules;
    td.rule_count = 3u;
    LNV_CHECK_OK(lnv_theme_create(f.ctx, &td, &th));
    LNV_CHECK_OK(lnv_ui_set_theme(f.ui, th));
    lnv_theme_release(th);
    group = gv_add(&f, f.page, LNV_WIDGET_GLASS_VIEW, lnv_rect(0.0f, 0.0f, 300.0f, 200.0f));
    gv_set(&f, group, LNV_PROP_GLASS_GROUP, lnv_value_bool(true));
    gv_set(&f, group, LNV_PROP_GLASS_MERGE, gv_float(16.0f));
    group = gv_add(&f, group, LNV_WIDGET_ABSOLUTE, lnv_rect(0.0f, 0.0f, 0.0f, 0.0f));
    key = gv_glass(&f, group, at[0], 20.0f);
    (void)gv_glass(&f, group, at[1], 20.0f);
    LNV_CHECK_OK(lnv_node_clear(f.ui, key, LNV_PROP_BACKGROUND));
    LNV_CHECK_OK(lnv_node_add_class(f.ui, key, "key"));
    button = gv_add(&f, key, LNV_WIDGET_BUTTON, lnv_rect(0.0f, 0.0f, 0.0f, 0.0f));   /* it takes the press; the glass around it shows it */
    LNV_UNUSED(button);
    memset(&h, 0, sizeof(h));
    gv_hand(&h, at, 2u, 20.0f, 12.0f, 16.0f);
    gv_compare(&f, &h, "at rest");
    /* The mouse over it: another colour is another glass, the two do not flow together any more. */
    gv_pointer(&f, LNV_EVENT_POINTER_MOVE, 70.0f, 85.0f);
    for (i = 0; i < 10; ++i) gv_step(&f, 16);
    h.count = 0u;
    gv_hand(&h, at, 1u, 20.0f, 12.0f, 16.0f);
    h.g[0].tint.a = 150u;
    gv_hand(&h, at + 1, 1u, 20.0f, 12.0f, 16.0f);
    gv_compare(&f, &h, "under the mouse");
    /* Pressed, it grows; what the group draws is what the key has in that frame. */
    rules[1].states = 0u;
    set[3].value = set[1].value;
    td.rule_count = 3u;
    LNV_CHECK_OK(lnv_theme_create(f.ctx, &td, &th));
    LNV_CHECK_OK(lnv_ui_set_theme(f.ui, th));
    lnv_theme_release(th);
    for (i = 0; i < 12; ++i) gv_step(&f, 16);
    gv_pointer(&f, LNV_EVENT_POINTER_DOWN, 70.0f, 85.0f);
    for (i = 0; i < 9; ++i) {
        LnvRect now[2];
        float k;
        gv_step(&f, 16);
        LNV_CHECK_OK(lnv_node_get(f.ui, key, LNV_PROP_TRANSFORM, &v));
        k = v.u.transform.m[0];
        LNV_CHECK(k >= before && k <= 1.1201f);
        moved += k > before && k < 1.119f;
        before = k;
        now[0] = lnv_rect(70.0f - 30.0f * k, 85.0f - 25.0f * k, 60.0f * k, 50.0f * k);
        now[1] = at[1];
        h.count = 0u;
        gv_hand(&h, now, 2u, 20.0f, 12.0f, 16.0f);
        h.shapes[0][0].radii = lnv_corner_radii(20.0f * k);
        f.now_ns -= 16 * LNV_NS_PER_MS;   /* gv_compare makes a step: to the same time */
        gv_compare(&f, &h, "pressed");
    }
    LNV_CHECK(moved >= 3 && before > 1.119f);
    gv_close(&f);
}

/* Glass on glass sees what is below it, and a group in a piece of another group is a group of its own. */
static void test_glass_nested(void)
{
    GvFx_ f;
    GvByHand_ h;
    LnvNode outer, inner, piece, n;
    LnvRect at[4] = {{20.0f, 20.0f, 240.0f, 140.0f}, {50.0f, 50.0f, 60.0f, 60.0f}, {118.0f, 50.0f, 60.0f, 60.0f}, {266.0f, 20.0f, 40.0f, 60.0f}};
    int k;
    if (!gv_open(&f, true)) {
        gv_close(&f);
        return;
    }
    outer = gv_glass(&f, f.page, at[0], 24.0f);
    n = gv_add(&f, outer, LNV_WIDGET_ABSOLUTE, lnv_rect(0.0f, 0.0f, 0.0f, 0.0f));
    piece = gv_glass(&f, n, lnv_rect(30.0f, 30.0f, 60.0f, 60.0f), 20.0f);
    memset(&h, 0, sizeof(h));
    gv_hand(&h, at, 1u, 24.0f, 12.0f, 0.0f);
    gv_hand(&h, at + 1, 1u, 20.0f, 12.0f, 0.0f);
    gv_compare(&f, &h, "one on another");
    lnv_node_destroy(f.ui, piece);
    lnv_node_destroy(f.ui, outer);
    for (k = 0; k < 2; ++k) {   /* the inner group in a piece of the outer one, and beside its pieces */
        LnvNode in;
        outer = gv_add(&f, f.page, LNV_WIDGET_GLASS_VIEW, lnv_rect(0.0f, 0.0f, 0.0f, 0.0f));
        gv_set(&f, outer, LNV_PROP_GLASS_GROUP, lnv_value_bool(true));
        gv_set(&f, outer, LNV_PROP_GLASS_MERGE, gv_float(10.0f));
        n = gv_add(&f, outer, LNV_WIDGET_ABSOLUTE, lnv_rect(0.0f, 0.0f, 0.0f, 0.0f));
        piece = gv_glass(&f, n, at[0], 24.0f);
        (void)gv_glass(&f, n, at[3], 20.0f);
        in = k == 0 ? gv_add(&f, piece, LNV_WIDGET_ABSOLUTE, lnv_rect(0.0f, 0.0f, 0.0f, 0.0f)) : n;
        inner = gv_add(&f, in, LNV_WIDGET_GLASS_VIEW, lnv_rect(0.0f, 0.0f, 200.0f, 120.0f));
        if (k == 1) {
            gv_set(&f, inner, LNV_PROP_ABSOLUTE_LEFT, gv_len(at[0].x));
            gv_set(&f, inner, LNV_PROP_ABSOLUTE_TOP, gv_len(at[0].y));
        }
        gv_set(&f, inner, LNV_PROP_GLASS_GROUP, lnv_value_bool(true));
        gv_set(&f, inner, LNV_PROP_GLASS_MERGE, gv_float(14.0f));
        n = gv_add(&f, inner, LNV_WIDGET_ABSOLUTE, lnv_rect(0.0f, 0.0f, 0.0f, 0.0f));
        (void)gv_glass(&f, n, lnv_rect(30.0f, 30.0f, 60.0f, 60.0f), 20.0f);
        (void)gv_glass(&f, n, lnv_rect(98.0f, 30.0f, 60.0f, 60.0f), 20.0f);
        memset(&h, 0, sizeof(h));
        gv_hand(&h, at, 2u, 24.0f, 10.0f, 10.0f);
        h.shapes[0][1].rect = at[3];
        h.shapes[0][1].radii = lnv_corner_radii(20.0f);
        gv_hand(&h, at + 1, 2u, 20.0f, 12.0f, 14.0f);
        gv_compare(&f, &h, k == 0 ? "a group in a piece" : "a group beside pieces");
        lnv_node_destroy(f.ui, outer);
    }
    gv_close(&f);
}

/* Glass in what scrolls is cut off at its edge and joins as before; glass over it shows what is there now. */
static void test_glass_scroll(void)
{
    static const LnvRect view = {20.0f, 20.0f, 280.0f, 160.0f};
    int k, i;
    for (k = 0; k < 4; ++k) {   /* a piece in it, a group in it, a group around it, a piece over it */
        GvFx_ f;
        GvByHand_ h;
        LnvNode sv, in, on, group = {0u};
        LnvRect at[2] = {{50.0f, 60.0f, 100.0f, 50.0f}, {160.0f, 60.0f, 100.0f, 50.0f}};
        const float to[3] = {0.0f, 33.0f, 72.0f};
        if (!gv_open(&f, true)) {
            gv_close(&f);
            return;
        }
        gv_tall = k == 3;
        gv_ground(&f, f.page, lnv_color8(0u, 0u, 0u, 255u));
        on = f.page;
        if (k == 2) {
            group = gv_add(&f, f.page, LNV_WIDGET_GLASS_VIEW, lnv_rect(0.0f, 0.0f, (float)GV_W, (float)GV_H));
            on = gv_add(&f, group, LNV_WIDGET_ABSOLUTE, lnv_rect(0.0f, 0.0f, 0.0f, 0.0f));
        }
        sv = gv_add(&f, on, LNV_WIDGET_SCROLL_VIEW, view);
        in = gv_add(&f, sv, LNV_WIDGET_ABSOLUTE, lnv_rect(0.0f, 0.0f, 280.0f, 600.0f));
        if (k == 3) {
            const LnvNode scene = lnv_node_first_child(f.ui, f.page);
            LNV_CHECK_OK(lnv_node_detach(f.ui, scene));
            gv_set(&f, scene, LNV_PROP_HEIGHT, gv_len(600.0f));
            LNV_CHECK_OK(lnv_node_append(f.ui, in, scene));
            (void)gv_glass(&f, f.page, lnv_rect(at[0].x, at[0].y, 210.0f, 50.0f), 20.0f);
        } else {
            if (k == 1) {
                group = gv_add(&f, in, LNV_WIDGET_GLASS_VIEW, lnv_rect(0.0f, 0.0f, 280.0f, 600.0f));
                in = gv_add(&f, group, LNV_WIDGET_ABSOLUTE, lnv_rect(0.0f, 0.0f, 0.0f, 0.0f));
            }
            if (group.id != 0u) {
                gv_set(&f, group, LNV_PROP_GLASS_GROUP, lnv_value_bool(true));
                gv_set(&f, group, LNV_PROP_GLASS_MERGE, gv_float(16.0f));
            }
            for (i = 0; i < 2; ++i) (void)gv_glass(&f, in, lnv_rect(at[i].x - view.x, at[i].y - view.y, 100.0f, 50.0f), 20.0f);
        }
        for (i = 0; i < 3; ++i) {
            LnvRect now[2] = {at[0], at[1]};
            int j;
            LNV_CHECK_OK(lnv_scroll_view_scroll_to(f.ui, sv, lnv_vec2(0.0f, to[i]), false));
            for (j = 0; j < 20; ++j) gv_step(&f, 300);   /* the bars fade */
            memset(&h, 0, sizeof(h));
            if (k != 3) now[0].y = now[1].y = at[0].y - to[i];
            if (k == 3) {
                now[0].w = 210.0f;
                h.view = view;
                h.scrolled = to[i];
                gv_hand(&h, now, 1u, 20.0f, 12.0f, 0.0f);
            } else if (k == 1) {
                gv_hand(&h, now, 2u, 20.0f, 12.0f, 16.0f);
                h.clip[0] = view;
            } else {
                for (j = 0; j < 2; ++j) {
                    gv_hand(&h, now + j, 1u, 20.0f, 12.0f, 0.0f);
                    h.clip[j] = view;
                }
            }
            gv_compare(&f, &h, k == 0 ? "a piece that scrolls" : k == 1 ? "a group that scrolls" : k == 2 ? "scrolling in a group" : "over what scrolls");
        }
        gv_tall = false;
        gv_close(&f);
    }
}

/* `glassMerge` runs from one value to another, and nothing is drawn for it afterwards. */
static void test_glass_merge(void)
{
    GvFx_ f;
    GvByHand_ h;
    LnvNode group, on;
    const LnvRect at[2] = {{40.0f, 60.0f, 70.0f, 60.0f}, {122.0f, 60.0f, 70.0f, 60.0f}};
    LnvValue to = gv_float(30.0f), v;
    float before = 0.0f;
    int i, between = 0;
    if (!gv_open(&f, true)) {
        gv_close(&f);
        return;
    }
    group = gv_add(&f, f.page, LNV_WIDGET_GLASS_VIEW, lnv_rect(0.0f, 0.0f, 300.0f, 200.0f));
    gv_set(&f, group, LNV_PROP_GLASS_GROUP, lnv_value_bool(true));
    on = gv_add(&f, group, LNV_WIDGET_ABSOLUTE, lnv_rect(0.0f, 0.0f, 0.0f, 0.0f));
    for (i = 0; i < 2; ++i) (void)gv_glass(&f, on, at[i], 20.0f);
    gv_step(&f, 16);
    LNV_CHECK_OK(lnv_node_animate_to(f.ui, group, LNV_PROP_GLASS_MERGE, &to, 128 * LNV_NS_PER_MS, lnv_easing_preset(LNV_EASE_LINEAR), NULL));
    gv_set(&f, group, LNV_PROP_GLASS_MERGE, to);
    for (i = 0; i < 12; ++i) {
        gv_step(&f, 16);
        LNV_CHECK_OK(lnv_node_get(f.ui, group, LNV_PROP_GLASS_MERGE, &v));
        LNV_CHECK(v.u.f >= before);
        between += v.u.f > before && v.u.f < 30.0f;
        before = v.u.f;
        memset(&h, 0, sizeof(h));
        gv_hand(&h, at, 2u, 20.0f, 12.0f, v.u.f);
        f.now_ns -= 16 * LNV_NS_PER_MS;
        gv_compare(&f, &h, "while it flows together");
    }
    LNV_CHECK(between >= 5 && before == 30.0f && !lnv_ui_needs_frame(f.ui, NULL));
    gv_close(&f);
}

/* What leaves stays the glass it was: pieces of a group together, one of a derived class, which has no state any more by then. */
static void test_glass_leaving(void)
{
    int k;
    for (k = 0; k < 4; ++k) {   /* a group, a piece, a piece of a derived class, one in a group */
        GvFx_ f;
        LnvWidgetClassDesc d = lnv_widget_class_desc_default();
        LnvWidgetClassId cls = LNV_WIDGET_GLASS_VIEW;
        LnvWidgetCallbacks cb;
        LnvNode group = {0u}, on, goes;
        LnvValue ms;
        uint8_t was[3][4];
        const int x[3] = {70, 115, 160};
        int i, j;
        if (!gv_open(&f, true)) {
            gv_close(&f);
            return;
        }
        LNV_CHECK_OK(lnv_ui_enable_motion(f.ui));
        memset(&cb, 0, sizeof(cb));
        cb.size = (uint32_t)sizeof(cb);
        d.name = "GvPane";
        d.base = "GlassView";
        d.content = LNV_CONTENT_MULTIPLE;
        d.callbacks = &cb;
        d.flags = LNV_WIDGET_CLASS_EXTENDS_BASE;
        if (k == 2) LNV_CHECK_OK(lnv_ui_register_widget(f.ui, &d, &cls));
        on = gv_add(&f, f.page, LNV_WIDGET_ABSOLUTE, lnv_rect(0.0f, 0.0f, 0.0f, 0.0f));   /* what leaves is drawn below what is beside it */
        if (k == 0 || k == 3) {
            group = gv_add(&f, on, LNV_WIDGET_GLASS_VIEW, lnv_rect(0.0f, 0.0f, 300.0f, 200.0f));
            gv_set(&f, group, LNV_PROP_GLASS_GROUP, lnv_value_bool(true));
            gv_set(&f, group, LNV_PROP_GLASS_MERGE, gv_float(30.0f));
            on = gv_add(&f, group, LNV_WIDGET_ABSOLUTE, lnv_rect(0.0f, 0.0f, 0.0f, 0.0f));
            goes = gv_glass(&f, on, lnv_rect(40.0f, 60.0f, 70.0f, 70.0f), 20.0f);
            (void)gv_glass(&f, on, lnv_rect(120.0f, 60.0f, 70.0f, 70.0f), 20.0f);
            if (k == 0) goes = group;
        } else {
            goes = gv_add(&f, on, cls, lnv_rect(40.0f, 60.0f, 150.0f, 70.0f));
            gv_ground(&f, goes, gv_tint);
            gv_set(&f, goes, LNV_PROP_CORNER_RADIUS, gv_radius(20.0f));
        }
        memset(&ms, 0, sizeof(ms));
        ms.type = LNV_VALUE_DURATION;
        ms.u.duration_ns = 3000 * LNV_NS_PER_MS;
        gv_set(&f, goes, LNV_PROP_EXIT_MOTION, lnv_value_flags(1u));   /* fade */
        gv_set(&f, goes, LNV_PROP_MOTION_DURATION, ms);
        for (i = 0; i < 3; ++i) gv_step(&f, 16);
        gv_draw(&f, NULL);
        for (i = 0; i < 3; ++i) memcpy(was[i], gv_at(&f, x[i], 95), 4u);
        lnv_node_destroy(f.ui, goes);
        for (j = 0; j < 4; ++j) {
            gv_step(&f, 16);
            gv_draw(&f, NULL);
            for (i = 0; i < 3; ++i) {
                const uint8_t *p = gv_at(&f, x[i], 95);
                const int d0 = abs((int)p[0] - (int)was[i][0]) + abs((int)p[1] - (int)was[i][1]) + abs((int)p[2] - (int)was[i][2]);
                if (k == 3 && i == 1) continue;   /* the neck goes with it */
                if (d0 > 12) {
                    lnv_test_failf(__FILE__, __LINE__, "case %d, frame %d, x %d: %d %d %d, before %d %d %d", k, j, x[i], p[0], p[1], p[2], was[i][0], was[i][1], was[i][2]);
                }
            }
        }
        gv_close(&f);
    }
}

/* What two pieces need to be one, a mirror of one of them, and a texture that has gone. */
static void test_glass_alike(void)
{
    GvFx_ f;
    GvByHand_ h;
    LnvNode group, on, n[2], mirror;
    LnvRect at[2] = {{20.0f, 20.0f, 70.0f, 60.0f}, {98.0f, 20.0f, 70.0f, 60.0f}};
    LnvRect shown = {200.0f, 110.0f, 70.0f, 60.0f};
    LnvFilterOp two[2][2];
    LnvGpuTextureDesc td;
    LnvGpuTexture map;
    LnvValue v;
    int i;
    if (!gv_open(&f, true)) {
        gv_close(&f);
        return;
    }
    group = gv_add(&f, f.page, LNV_WIDGET_GLASS_VIEW, lnv_rect(0.0f, 0.0f, 300.0f, 200.0f));
    gv_set(&f, group, LNV_PROP_GLASS_GROUP, lnv_value_bool(true));
    gv_set(&f, group, LNV_PROP_GLASS_MERGE, gv_float(14.0f));
    on = gv_add(&f, group, LNV_WIDGET_ABSOLUTE, lnv_rect(0.0f, 0.0f, 0.0f, 0.0f));
    for (i = 0; i < 2; ++i) n[i] = gv_glass(&f, on, at[i], 20.0f);
    /* The same filters, written twice. */
    for (i = 0; i < 2; ++i) {
        two[i][0] = lnv_filter_blur(3.0f);
        two[i][1] = lnv_filter_saturate(1.6f);
        v = lnv_value_filters(two[i], 2u);
        gv_set(&f, n[i], LNV_PROP_BACKDROP_FILTER, v);
    }
    memset(&h, 0, sizeof(h));
    gv_hand(&h, at, 2u, 20.0f, 12.0f, 14.0f);
    h.ops[0] = two[0][0];
    h.ops[1] = two[0][1];
    h.g[0].filter_count = 2u;
    gv_compare(&f, &h, "the same filters twice");
    for (i = 0; i < 2; ++i) LNV_CHECK_OK(lnv_node_clear(f.ui, n[i], LNV_PROP_BACKDROP_FILTER));
    /* A mirror of one piece shows glass, though its group is not in the picture. */
    LNV_CHECK_OK(lnv_ui_register_widget_mirror_view(f.ui));
    mirror = gv_add(&f, f.page, LNV_WIDGET_MIRROR_VIEW, shown);
    LNV_CHECK_OK(lnv_mirror_view_set_source(f.ui, mirror, n[0]));
    h.count = 0u;
    gv_hand(&h, at, 2u, 20.0f, 12.0f, 14.0f);
    gv_hand(&h, &shown, 1u, 20.0f, 12.0f, 0.0f);
    h.clip[1] = shown;
    gv_step(&f, 16);
    gv_compare(&f, &h, "a mirror of a piece");
    lnv_node_destroy(f.ui, mirror);
    /* The texture of a filter goes: the glass of the theme. */
    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.width = td.height = td.mip_levels = td.sample_count = 1u;
    td.usage = LNV_GPU_TEXTURE_SAMPLED;
    LNV_CHECK_OK(lnv_gpu_texture_create(f.dev, &td, NULL, &map));
    two[0][0] = lnv_effect_displace(map, 5.0f, 5.0f);
    v = lnv_value_filters(two[0], 1u);
    for (i = 0; i < 2; ++i) gv_set(&f, n[i], LNV_PROP_BACKDROP_FILTER, v);
    lnv_gpu_texture_destroy(f.dev, map);
    h.count = 0u;
    gv_hand(&h, at, 2u, 20.0f, 12.0f, 14.0f);
    gv_compare(&f, &h, "without its texture");
    gv_close(&f);
}

/* The light goes back without the mouse: motion is switched off, or the glass is somewhere else for a while. */
static void test_glass_light_back(void)
{
    GvFx_ f;
    GvByHand_ h;
    LnvRect at = {40.0f, 30.0f, 200.0f, 80.0f};
    int k, i;
    for (k = 0; k < 2; ++k) {
        LnvNode n;
        if (!gv_open(&f, true)) {
            gv_close(&f);
            return;
        }
        n = gv_glass(&f, f.page, at, 20.0f);
        gv_set(&f, n, LNV_PROP_GLASS_POINTER_LIGHT, lnv_value_bool(true));
        gv_step(&f, 16);
        gv_pointer(&f, LNV_EVENT_POINTER_MOVE, 220.0f, 90.0f);
        for (i = 0; i < 100; ++i) gv_step(&f, 16);
        gv_draw(&f, NULL);
        i = gv_at(&f, 120, 31)[1];
        memset(&h, 0, sizeof(h));
        gv_hand(&h, &at, 1u, 20.0f, 12.0f, 0.0f);
        gv_draw(&f, &h);
        LNV_CHECK(abs(i - (int)gv_at(&f, 120, 31)[1]) > 4);   /* the upper rim is not lit as it is without the mouse */
        if (k == 0) {
            lnv_anim_driver_set_reduced_motion(f.ui->anim_driver, true);
            f.ui->less_motion = true;
            gv_step(&f, 16);
            gv_draw(&f, NULL);
        } else {
            LNV_CHECK_OK(lnv_node_detach(f.ui, n));
            gv_step(&f, 16);
            gv_pointer(&f, LNV_EVENT_POINTER_MOVE, 5.0f, 190.0f);
            LNV_CHECK_OK(lnv_node_append(f.ui, f.page, n));
        }
        for (i = 0; i < 100; ++i) gv_step(&f, 16);
        gv_compare(&f, &h, k == 0 ? "motion off" : "back again");
        gv_close(&f);
    }
}

/* The window has a ground of its own (§4): what the theme gives the root is not drawn, what the application gives it is. */
static void test_glass_window_ground(void)
{
    static const uint8_t none[4] = {0u, 0u, 0u, 255u};   /* what the picture is cleared with */
    LnvTheme *dark = NULL;
    LnvNode root;
    GvFx_ f;
    LNV_CHECK_EQ_INT(lnv_ui_set_window_ground(NULL, true), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(!lnv_ui_window_ground(NULL));
    if (!gv_open(&f, true)) {
        gv_close(&f);
        return;
    }
    root = lnv_ui_root(f.ui);
    lnv_node_destroy(f.ui, f.page);
    gv_step(&f, 16);
    gv_draw(&f, NULL);
    LNV_CHECK(gv_at(&f, 160, 100)[0] > 200u && !lnv_ui_window_ground(f.ui));
    gv_step(&f, 1000);
    LNV_CHECK(!lnv_ui_needs_frame(f.ui, NULL));

    LNV_CHECK_OK(lnv_ui_set_window_ground(f.ui, true));
    LNV_CHECK(lnv_ui_window_ground(f.ui) && lnv_ui_needs_frame(f.ui, NULL));
    gv_step(&f, 16);
    gv_draw(&f, NULL);
    LNV_CHECK(memcmp(gv_at(&f, 160, 100), none, 4u) == 0);
    LNV_REQUIRE(lnv_theme_create_builtin(f.ctx, LNV_BUILTIN_THEME_DARK, NULL, &dark) == LNV_OK);
    LNV_CHECK_OK(lnv_ui_set_theme(f.ui, dark));
    lnv_theme_release(dark);
    gv_step(&f, 16);
    gv_draw(&f, NULL);
    LNV_CHECK(memcmp(gv_at(&f, 160, 100), none, 4u) == 0);

    gv_ground(&f, root, lnv_color8(200u, 40u, 20u, 255u));
    gv_step(&f, 16);
    gv_draw(&f, NULL);
    LNV_CHECK(gv_at(&f, 160, 100)[0] > 195u && gv_at(&f, 160, 100)[2] < 25u);
    LNV_CHECK_OK(lnv_node_clear(f.ui, root, LNV_PROP_BACKGROUND));
    gv_step(&f, 16);
    gv_draw(&f, NULL);
    LNV_CHECK(memcmp(gv_at(&f, 160, 100), none, 4u) == 0);

    LNV_CHECK_OK(lnv_ui_set_window_ground(f.ui, false));
    gv_step(&f, 16);
    gv_draw(&f, NULL);
    LNV_CHECK(memcmp(gv_at(&f, 160, 100), none, 4u) != 0);
    gv_close(&f);
}

LNV_TEST_SUITE(ui_glass) = {
    {"ui.glass.window_ground", test_glass_window_ground},
    {"ui.glass.one", test_glass_one},
    {"ui.glass.group", test_glass_group},
    {"ui.glass.pointer", test_glass_pointer},
    {"ui.glass.opaque", test_glass_opaque},
    {"ui.glass.legible", test_glass_legible},
    {"ui.glass.states", test_glass_states},
    {"ui.glass.nested", test_glass_nested},
    {"ui.glass.scroll", test_glass_scroll},
    {"ui.glass.merge", test_glass_merge},
    {"ui.glass.leaving", test_glass_leaving},
    {"ui.glass.alike", test_glass_alike},
    {"ui.glass.light_back", test_glass_light_back},
};
LNV_TEST_SUITE_COUNT(ui_glass);
