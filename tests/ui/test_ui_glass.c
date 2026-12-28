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

/* Something behind the glass: stripes from black to white. */
static void gv_scenery(LnvCanvas *c)
{
    int i;
    for (i = 0; i < 20; ++i) {
        const LnvPaint p = lnv_paint_solid(lnv_color8((uint8_t)(i * 13), (uint8_t)(i % 3 * 120), (uint8_t)(255 - i * 12), 255u));
        lnv_canvas_fill_rect(c, lnv_rect((float)i * 16.0f, 0.0f, 16.0f, (float)GV_H), &p);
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
    LnvFilterOp ops[3];
    uint32_t count;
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
        gv_scenery(canvas);
        for (i = 0u; i < hand->count; ++i) lnv_canvas_draw_glass(canvas, &hand->g[i]);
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

LNV_TEST_SUITE(ui_glass) = {
    {"ui.glass.one", test_glass_one},
    {"ui.glass.group", test_glass_group},
    {"ui.glass.pointer", test_glass_pointer},
    {"ui.glass.opaque", test_glass_opaque},
    {"ui.glass.legible", test_glass_legible},
};
LNV_TEST_SUITE_COUNT(ui_glass);
