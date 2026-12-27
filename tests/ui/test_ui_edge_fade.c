/*
 * Lunivect UI tests - scroll widget edgeFade & lnv_scroll_area_push_view (T6-FX-06, RFC-0029 §5.4).
 * SPDX-License-Identifier: MIT
 */
#include "ui_internal.h"
#include "ui_derived.h"
#include "lnv_test.h"
#include "test_synth_font.h"
#include "lunivect/core/thread.h"
#include "lunivect/ui_custom.h"
#include "lunivect/ui_pro.h"
#include "lunivect/ui_widgets.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define EF_W 192u
#define EF_H 144u
#define EF_FRAME_NS 16666667LL

static const LnvColor8 EF_BLACK = {0u, 0u, 0u, 255u};
static const LnvColor8 EF_BG    = {24u, 36u, 52u, 255u};
static const LnvColor8 EF_FG    = {240u, 180u, 60u, 255u};
static const LnvColor8 EF_BDR   = {200u, 40u, 90u, 255u};
static const LnvColor8 EF_WHITE = {255u, 255u, 255u, 255u};

typedef struct EfRig {
    LnvTrackingAllocator tracker;
    LnvContext *ctx;
    LnvGpuDevice *dev;
    LnvRender2D *r2d;
    LnvGpuTexture tex;
    LnvGpuBuffer rb;
    LnvTextEngine *te;
    LnvFontCollection *fc;
    void *ttf;
    LnvUi *ui;
    LnvNode page;
    int64_t now;
    LnvRender2DStats st;
    unsigned char px[EF_W * EF_H * 4u];
} EfRig;

static void ef_close(EfRig *r)
{
    if (r->ui != NULL) lnv_ui_destroy(r->ui);
    if (r->fc != NULL) lnv_font_collection_release(r->fc);
    if (r->te != NULL) lnv_text_engine_destroy(r->te);
    free(r->ttf);
    if (r->dev != NULL) {
        (void)lnv_gpu_wait_idle(r->dev);
        if (r->rb.id != 0u) lnv_gpu_buffer_destroy(r->dev, r->rb);
        if (r->tex.id != 0u) lnv_gpu_texture_destroy(r->dev, r->tex);
        if (r->r2d != NULL) lnv_render2d_destroy(r->r2d);
        lnv_gpu_device_destroy(r->dev);
    }
    if (r->ctx != NULL) {
        LNV_CHECK_EQ_U64(lnv_context_live_objects(r->ctx), 0u);
        lnv_context_destroy(r->ctx);
    }
    lnv_tracking_allocator_destroy(&r->tracker);
}

static bool ef_open(EfRig *r, bool gpu, bool with_text)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvValue v;
    memset(r, 0, sizeof(*r));
    r->now = 1000LL * LNV_NS_PER_MS;
    lnv_tracking_allocator_init(&r->tracker, lnv_default_allocator());
    cd.allocator = &r->tracker.iface;
    cd.flags |= LNV_CONTEXT_CHECK_THREAD;
    if (lnv_context_create(&cd, &r->ctx) != LNV_OK) {
        lnv_test_failf(__FILE__, __LINE__, "context");
        return false;
    }
    if (gpu) {
        LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
        LnvGpuTextureDesc td = lnv_gpu_texture_desc_default();
        LnvGpuBufferDesc bd;
        gd.backend = LNV_GPU_BACKEND_AUTO;
        gd.flags = LNV_GPU_DEVICE_SOFTWARE;
        if (lnv_gpu_device_create(r->ctx, &gd, &r->dev) != LNV_OK) {
            printf("  SKIP: no software GPU device\n");
            r->dev = NULL;
            ef_close(r);
            return false;
        }
        td.width = EF_W;
        td.height = EF_H;
        td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
        td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
        memset(&bd, 0, sizeof(bd));
        bd.size = (uint32_t)sizeof(bd);
        bd.byte_size = (uint64_t)EF_W * 4u * EF_H;
        bd.usage = LNV_GPU_BUFFER_COPY_DST;
        bd.memory = LNV_GPU_MEMORY_READBACK;
        LNV_CHECK_OK(lnv_render2d_create(r->dev, NULL, &r->r2d));
        LNV_CHECK_OK(lnv_gpu_texture_create(r->dev, &td, NULL, &r->tex));
        LNV_CHECK_OK(lnv_gpu_buffer_create(r->dev, &bd, NULL, &r->rb));
        ud.render2d = r->r2d;
    }
    if (with_text) {
        LnvFontSource src;
        LnvFontCollectionDesc fcd;
        memset(&src, 0, sizeof(src));
        memset(&fcd, 0, sizeof(fcd));
        LNV_CHECK_OK(lnv_text_engine_create(r->ctx, NULL, &r->te));
        r->ttf = lnv_build_synth_multiscript_ttf("LnvTestSans", &src.data_size);
        src.data = (const uint8_t *)r->ttf;
        fcd.size = (uint32_t)sizeof(fcd);
        fcd.sources = &src;
        fcd.source_count = 1u;
        fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
        LNV_CHECK_OK(lnv_font_collection_create(r->te, &fcd, &r->fc));
        ud.text = r->te;
        ud.fonts = r->fc;
    }
    LNV_CHECK_OK(lnv_ui_create(r->ctx, &ud, &r->ui));
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(r->ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO));
    LNV_CHECK_OK(lnv_ui_register_widget_scroll_area(r->ui));
    v = lnv_value_brush(lnv_paint_solid(EF_BLACK));
    LNV_CHECK_OK(lnv_node_set(r->ui, lnv_ui_root(r->ui), LNV_PROP_BACKGROUND, &v));
    LNV_CHECK_OK(lnv_node_create(r->ui, LNV_WIDGET_ABSOLUTE, &r->page));
    LNV_CHECK_OK(lnv_node_append(r->ui, lnv_ui_root(r->ui), r->page));
    return true;
}

static void ef_step(EfRig *r, int64_t dt_ns)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    r->now += dt_ns;
    fi.width = (float)EF_W;
    fi.height = (float)EF_H;
    fi.content_scale = 1.0f;
    fi.time_ns = r->now;
    LNV_CHECK_OK(lnv_ui_begin_frame(r->ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(r->ui));
}

static void ef_draw_impl(EfRig *r, bool partial, LnvRect clip, uint64_t *out_draw_allocs)
{
    LnvRender2DTarget rt;
    LnvCanvas *c = NULL;
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuTextureRegion reg;
    LnvAllocStats a0, a1;
    ef_step(r, EF_FRAME_NS);
    memset(&rt, 0, sizeof(rt));
    rt.size = (uint32_t)sizeof(rt);
    rt.texture = r->tex;
    rt.content_scale = 1.0f;
    rt.load = partial ? LNV_GPU_LOAD_LOAD : LNV_GPU_LOAD_CLEAR;
    rt.clear_color = EF_BLACK;
    LNV_CHECK_OK(lnv_gpu_begin_frame(r->dev, NULL));
    LNV_CHECK_OK(lnv_render2d_begin(r->r2d, &rt, &c));
    if (partial) lnv_canvas_push_clip_rect(c, clip);
    lnv_tracking_allocator_stats(&r->tracker, &a0);
    LNV_CHECK_OK(lnv_ui_draw(r->ui, c));
    lnv_tracking_allocator_stats(&r->tracker, &a1);
    if (out_draw_allocs != NULL) *out_draw_allocs = a1.total_count - a0.total_count;
    if (partial) lnv_canvas_pop(c);
    LNV_CHECK_OK(lnv_render2d_end(r->r2d, c, NULL));
    r->st = lnv_render2d_stats_init();
    lnv_render2d_stats(r->r2d, &r->st);
    LNV_CHECK_OK(lnv_gpu_acquire_command_buffer(r->dev, &cmd));
    memset(&reg, 0, sizeof(reg));
    reg.width = EF_W;
    reg.height = EF_H;
    lnv_gpu_cmd_copy_texture_to_buffer(cmd, r->tex, &reg, r->rb, 0u, EF_W * 4u);
    LNV_CHECK_OK(lnv_gpu_submit(r->dev, cmd));
    LNV_CHECK_OK(lnv_gpu_end_frame(r->dev));
    LNV_CHECK_OK(lnv_gpu_wait_idle(r->dev));
    LNV_CHECK_OK(lnv_gpu_buffer_read(r->dev, r->rb, 0u, r->px, sizeof(r->px)));
}

static void ef_render(EfRig *r)
{
    ef_draw_impl(r, false, lnv_rect(0.0f, 0.0f, 0.0f, 0.0f), NULL);
}

static void ef_render_partial(EfRig *r, LnvRect clip)
{
    ef_draw_impl(r, true, clip, NULL);
}

static void ef_place(LnvUi *ui, LnvNode n, float x, float y, float w, float h)
{
    LNV_CHECK_OK(lnv_node_set_length(ui, n, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(x)));
    LNV_CHECK_OK(lnv_node_set_length(ui, n, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(y)));
    LNV_CHECK_OK(lnv_node_set_length(ui, n, LNV_PROP_WIDTH, lnv_length_dp(w)));
    LNV_CHECK_OK(lnv_node_set_length(ui, n, LNV_PROP_HEIGHT, lnv_length_dp(h)));
}

static void ef_set_bg(LnvUi *ui, LnvNode n, LnvColor8 c)
{
    LnvValue v = lnv_value_brush(lnv_paint_solid(c));
    LNV_CHECK_OK(lnv_node_set(ui, n, LNV_PROP_BACKGROUND, &v));
}

static void ef_set_border(LnvUi *ui, LnvNode n, float thick, LnvColor8 c)
{
    LnvValue bt = lnv_value_thickness(lnv_thickness_all(thick));
    LnvValue bc = lnv_value_brush(lnv_paint_solid(c));
    LNV_CHECK_OK(lnv_node_set(ui, n, LNV_PROP_BORDER_THICKNESS, &bt));
    LNV_CHECK_OK(lnv_node_set(ui, n, LNV_PROP_BORDER_BRUSH, &bc));
}

static void ef_set_scroll(LnvUi *ui, LnvNode n, float x, float y)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_POINT;
    v.u.vec2 = lnv_vec2(x, y);
    LNV_CHECK_OK(lnv_node_set(ui, n, LNV_PROP_SCROLL_OFFSET, &v));
}

static const unsigned char *ef_at(const unsigned char *buf, int x, int y)
{
    return &buf[((uint32_t)y * EF_W + (uint32_t)x) * 4u];
}

static void ef_check_ratio(const unsigned char *faded, const unsigned char *plain, LnvColor8 bg,
                           int x, int y, double ratio, int tol, const char *what)
{
    const unsigned char *f = ef_at(faded, x, y);
    const unsigned char *p = ef_at(plain, x, y);
    int er = (int)floor((double)bg.r * (1.0 - ratio) + (double)p[0] * ratio + 0.5);
    int eg = (int)floor((double)bg.g * (1.0 - ratio) + (double)p[1] * ratio + 0.5);
    int eb = (int)floor((double)bg.b * (1.0 - ratio) + (double)p[2] * ratio + 0.5);
    if (ratio < 0.95 &&
        abs((int)p[0] - (int)bg.r) + abs((int)p[1] - (int)bg.g) + abs((int)p[2] - (int)bg.b) < 30) {
        lnv_test_failf(__FILE__, __LINE__,
                       "%s at (%d,%d): vacuous fade check: plain=(%d,%d,%d) too close to bg=(%d,%d,%d)",
                       what, x, y, p[0], p[1], p[2], bg.r, bg.g, bg.b);
        return;
    }
    if (abs((int)f[0] - er) > tol || abs((int)f[1] - eg) > tol || abs((int)f[2] - eb) > tol) {
        lnv_test_failf(__FILE__, __LINE__,
                       "%s at (%d,%d): got (%d,%d,%d), expected (%d,%d,%d) +/- %d (plain=(%d,%d,%d) bg=(%d,%d,%d) r=%.3f)",
                       what, x, y, f[0], f[1], f[2], er, eg, eb, tol, p[0], p[1], p[2], bg.r, bg.g, bg.b, ratio);
    }
}

static void ef_check_same_px(const unsigned char *a, const unsigned char *b, int x, int y, const char *what)
{
    const unsigned char *pa = ef_at(a, x, y);
    const unsigned char *pb = ef_at(b, x, y);
    if (pa[0] != pb[0] || pa[1] != pb[1] || pa[2] != pb[2] || pa[3] != pb[3]) {
        lnv_test_failf(__FILE__, __LINE__, "%s at (%d,%d): (%d,%d,%d,%d) != (%d,%d,%d,%d)",
                       what, x, y, pa[0], pa[1], pa[2], pa[3], pb[0], pb[1], pb[2], pb[3]);
    }
}

static void ef_touch_ev(EfRig *r, LnvEventType type, uint64_t id, float x, float y)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.timestamp_ns = r->now + EF_FRAME_NS;
    ev.u.pointer.pointer_type = LNV_POINTER_TOUCH;
    ev.u.pointer.pointer_id = id;
    ev.u.pointer.button = type == LNV_EVENT_POINTER_MOVE ? LNV_BUTTON_NONE : LNV_BUTTON_LEFT;
    ev.u.pointer.buttons = type == LNV_EVENT_POINTER_UP ? 0u : LNV_BUTTON_MASK(LNV_BUTTON_LEFT);
    ev.u.pointer.clicks = 1u;
    ev.u.pointer.pressure = 0.5f;
    ev.u.pointer.x = x;
    ev.u.pointer.y = y;
    LNV_CHECK_OK(lnv_ui_push_event(r->ui, &ev));
}

/* Pull with a held finger from (x0,y0) to (x1,y1) without releasing so overscroll stays active. */
static void ef_touch_hold_pull(EfRig *r, uint64_t id, float x0, float y0, float x1, float y1)
{
    int i;
    ef_touch_ev(r, LNV_EVENT_POINTER_DOWN, id, x0, y0);
    ef_step(r, EF_FRAME_NS);
    for (i = 1; i <= 4; ++i) {
        float t = (float)i / 4.0f;
        ef_touch_ev(r, LNV_EVENT_POINTER_MOVE, id, x0 + (x1 - x0) * t, y0 + (y1 - y0) * t);
        ef_step(r, EF_FRAME_NS);
    }
}

static void ef_touch_release(EfRig *r, uint64_t id, float x, float y)
{
    ef_touch_ev(r, LNV_EVENT_POINTER_UP, id, x, y);
    ef_step(r, EF_FRAME_NS);
}

/* ==== Shared models & custom ScrollArea class ================================================= */

typedef struct EfListModel {
    LnvListModel base;
    uint32_t count;
} EfListModel;

static uint32_t ef_lm_count(const LnvListModel *m) { return ((const EfListModel *)m)->count; }
static LnvResult ef_lm_sub(LnvListModel *m, LnvListModelChangedFn fn, void *u, uint64_t *tok)
{
    LNV_UNUSED(m); LNV_UNUSED(fn); LNV_UNUSED(u);
    if (tok != NULL) *tok = 1u;
    return LNV_OK;
}
static void ef_lm_unsub(LnvListModel *m, uint64_t tok) { LNV_UNUSED(m); LNV_UNUSED(tok); }
static const LnvListModelVtbl g_ef_lm_vtbl = {
    (uint32_t)sizeof(LnvListModelVtbl), ef_lm_count, NULL, NULL, NULL, ef_lm_sub, ef_lm_unsub
};

static LnvResult ef_lv_create(LnvUi *ui, uint32_t vt, void *u, LnvNode *out)
{
    LNV_UNUSED(vt); LNV_UNUSED(u);
    return lnv_node_create(ui, LNV_WIDGET_PANEL, out);
}

static void ef_lv_bind(LnvUi *ui, LnvNode item, const LnvListModel *m, uint32_t idx, void *u)
{
    const LnvColor8 *col = (const LnvColor8 *)u;
    LNV_UNUSED(m); LNV_UNUSED(idx);
    ef_set_bg(ui, item, col != NULL ? *col : EF_FG);
}

typedef struct EfTreeModel {
    LnvTreeModel base;
    uint32_t count;
} EfTreeModel;

static uint32_t ef_tm_cc(const LnvTreeModel *m, uint64_t pid)
{
    return pid == 0ull ? ((const EfTreeModel *)m)->count : 0u;
}
static uint64_t ef_tm_cid(const LnvTreeModel *m, uint64_t pid, uint32_t i)
{
    LNV_UNUSED(m); LNV_UNUSED(pid);
    return (uint64_t)i + 1ull;
}
static bool ef_tm_has(const LnvTreeModel *m, uint64_t nid) { LNV_UNUSED(m); LNV_UNUSED(nid); return false; }
static uint32_t ef_tm_vt(const LnvTreeModel *m, uint64_t nid) { LNV_UNUSED(m); LNV_UNUSED(nid); return 0u; }
static LnvResult ef_tm_sub(LnvTreeModel *m, LnvTreeModelChangedFn fn, void *u, uint64_t *tok)
{
    LNV_UNUSED(m); LNV_UNUSED(fn); LNV_UNUSED(u);
    if (tok != NULL) *tok = 1u;
    return LNV_OK;
}
static void ef_tm_unsub(LnvTreeModel *m, uint64_t tok) { LNV_UNUSED(m); LNV_UNUSED(tok); }
static const LnvTreeModelVtbl g_ef_tm_vtbl = {
    (uint32_t)sizeof(LnvTreeModelVtbl), ef_tm_cc, ef_tm_cid, ef_tm_has, ef_tm_vt, ef_tm_sub, ef_tm_unsub
};

static void ef_tv_bind(LnvUi *ui, LnvNode item, const LnvTreeModel *m, uint64_t nid,
                       uint32_t depth, bool exp, bool has_c, void *u)
{
    LNV_UNUSED(m); LNV_UNUSED(nid); LNV_UNUSED(depth); LNV_UNUSED(exp); LNV_UNUSED(has_c); LNV_UNUSED(u);
    LNV_CHECK_OK(lnv_node_set_length(ui, item, LNV_PROP_WIDTH, lnv_length(100.0f, LNV_UNIT_PERCENT)));
    LNV_CHECK_OK(lnv_node_set_length(ui, item, LNV_PROP_HEIGHT, lnv_length(100.0f, LNV_UNIT_PERCENT)));
    ef_set_bg(ui, item, EF_FG);
}

static LnvResult ef_tb_create(LnvUi *ui, uint32_t col_id, void *u, LnvNode *out)
{
    LNV_UNUSED(col_id); LNV_UNUSED(u);
    return lnv_node_create(ui, LNV_WIDGET_PANEL, out);
}

static void ef_tb_bind(LnvUi *ui, LnvNode cell, const LnvListModel *m, uint32_t row, uint32_t col_id, void *u)
{
    LNV_UNUSED(m); LNV_UNUSED(row); LNV_UNUSED(col_id); LNV_UNUSED(u);
    LNV_CHECK_OK(lnv_node_set_length(ui, cell, LNV_PROP_WIDTH, lnv_length(100.0f, LNV_UNIT_PERCENT)));
    LNV_CHECK_OK(lnv_node_set_length(ui, cell, LNV_PROP_HEIGHT, lnv_length(100.0f, LNV_UNIT_PERCENT)));
    ef_set_bg(ui, cell, EF_FG);
}

/* Custom ScrollArea widget for testing lnv_scroll_area_push_view & render-only invalidation. */
typedef struct EfAreaState {
    double content_w, content_h;
    float header_h;
    uint32_t measures, arranges, draws;
    LnvColor8 fill;
    bool use_push_view;
} EfAreaState;

static LnvMeasureResult ef_area_measure(const LnvWidgetSelf *self, LnvConstraints c)
{
    EfAreaState *s = (EfAreaState *)self->state;
    LnvMeasureResult m;
    s->measures++;
    m.size = lnv_vec2(isfinite(c.max_width) ? c.max_width : 100.0f, isfinite(c.max_height) ? c.max_height : 100.0f);
    m.baseline = NAN;
    return m;
}

static void ef_area_arrange(const LnvWidgetSelf *self, LnvRect box)
{
    EfAreaState *s = (EfAreaState *)self->state;
    LnvScrollContent sc = lnv_scroll_content_default();
    s->arranges++;
    sc.area = lnv_rect(box.x, box.y + s->header_h, box.w, fmaxf(0.0f, box.h - s->header_h));
    sc.width = s->content_w;
    sc.height = s->content_h;
    LNV_CHECK_OK(lnv_scroll_area_set_content(self->ui, self->node, &sc, NULL));
}

static void ef_area_draw(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    EfAreaState *s = (EfAreaState *)self->state;
    LnvScrollState st = lnv_scroll_state_init();
    LnvPaint fp = lnv_paint_solid(s->fill.a != 0u ? s->fill : EF_FG);
    s->draws++;
    if (s->header_h > 0.0f) {
        LnvPaint hp = lnv_paint_solid(EF_BDR);
        lnv_canvas_fill_rect(canvas, lnv_rect(1.0f, 1.0f, fmaxf(0.0f, bounds.w - 2.0f), s->header_h), &hp);
    }
    if (lnv_scroll_area_state(self->ui, self->node, &st) != LNV_OK) return;
    if (s->use_push_view) {
        LNV_CHECK_OK(lnv_scroll_area_push_view(self->ui, self->node, canvas));
    } else {
        lnv_canvas_push_clip_rect(canvas, st.view);
    }
    lnv_canvas_fill_rect(canvas, lnv_rect(st.view.x - (float)st.x, st.view.y - (float)st.y,
                                          (float)s->content_w, (float)s->content_h), &fp);
    lnv_canvas_pop(canvas);
}

static LnvWidgetClassId ef_register_area(LnvUi *ui)
{
    LnvWidgetCallbacks cb = lnv_widget_callbacks_init();
    LnvWidgetClassDesc d = lnv_widget_class_desc_default();
    LnvWidgetClassId cid = 0u;
    if (lnv_ui_find_widget(ui, "EfTestScrollArea", &cid) == LNV_OK) return cid;
    cb.measure = ef_area_measure;
    cb.arrange = ef_area_arrange;
    cb.draw = ef_area_draw;
    d.name = "EfTestScrollArea";
    d.base = "ScrollArea";
    d.semantic_role = LNV_ROLE_SCROLL_VIEW;
    d.focusable = true;
    d.callbacks = &cb;
    d.state_size = sizeof(EfAreaState);
    d.state_align = LNV_ALIGNOF(EfAreaState);
    LNV_CHECK_OK(lnv_ui_register_widget(ui, &d, &cid));
    return cid;
}

/* ==== 1. Property metadata, errors, animation, binding, style, render-only ==================== */

static void test_property_and_errors(void)
{
    EfRig r;
    LnvPropId pid = 0u;
    LnvPropertyInfo info;
    LnvWidgetClassId area_cid;
    LnvNode sv, lv, tv, tb, ta, sa, panel, btn, pg, cp;
    LnvValue v;
    LnvStore *store = NULL;
    LnvTheme *th = NULL;
    LnvThemeDesc td = lnv_theme_desc_default();
    LnvStyleSetter set[2];
    LnvStyleRule rules[2];
    EfAreaState *as = NULL;
    void *raw_st = NULL;
    uint32_t m0, a0;

    LNV_REQUIRE(ef_open(&r, false, false));

    /* Metadata & ID 183 */
    LNV_CHECK_OK(lnv_ui_find_property(r.ui, "edgeFade", &pid));
    LNV_CHECK_EQ_INT(pid, 183u);
    LNV_CHECK_EQ_INT(pid, LNV_PROP_EDGE_FADE);
    LNV_CHECK_OK(lnv_ui_property_info(r.ui, LNV_PROP_EDGE_FADE, &info));
    LNV_CHECK_EQ_INT(info.type, LNV_VALUE_FLOAT);
    LNV_CHECK_NEAR(info.default_value.u.f, 0.0f, 1e-6f);
    LNV_CHECK_NEAR(info.min_value, 0.0f, 1e-6f);
    LNV_CHECK_EQ_INT(info.flags, LNV_PROP_AFFECTS_RENDER | LNV_PROP_BINDABLE | LNV_PROP_ANIMATABLE);

    area_cid = ef_register_area(r.ui);
    LNV_CHECK_OK(lnv_node_create(r.ui, LNV_WIDGET_SCROLL_VIEW, &sv));
    LNV_CHECK_OK(lnv_node_create(r.ui, LNV_WIDGET_LIST_VIEW, &lv));
    LNV_CHECK_OK(lnv_node_create(r.ui, LNV_WIDGET_TREE_VIEW, &tv));
    LNV_CHECK_OK(lnv_node_create(r.ui, LNV_WIDGET_TABLE_VIEW, &tb));
    LNV_CHECK_OK(lnv_node_create(r.ui, LNV_WIDGET_TEXT_AREA, &ta));
    LNV_CHECK_OK(lnv_node_create(r.ui, area_cid, &sa));
    LNV_CHECK_OK(lnv_node_create(r.ui, LNV_WIDGET_PANEL, &panel));
    LNV_CHECK_OK(lnv_node_create(r.ui, LNV_WIDGET_BUTTON, &btn));
    LNV_CHECK_OK(lnv_node_create(r.ui, LNV_WIDGET_PROPERTY_GRID, &pg));
    LNV_CHECK_OK(lnv_node_create(r.ui, LNV_WIDGET_COMMAND_PALETTE, &cp));

    /* Supported on all 6 widgets & derived classes. */
    {
        const LnvNode six[6] = {sv, lv, tv, tb, ta, sa};
        int i;
        for (i = 0; i < 6; ++i) {
            LNV_CHECK_NEAR(lnv_node_get_float(r.ui, six[i], LNV_PROP_EDGE_FADE), 0.0f, 1e-6f);
            LNV_CHECK_OK(lnv_node_set_float(r.ui, six[i], LNV_PROP_EDGE_FADE, 16.0f));
            LNV_CHECK_NEAR(lnv_node_get_float(r.ui, six[i], LNV_PROP_EDGE_FADE), 16.0f, 1e-6f);
        }
    }
    /* Not on non-scroll or excluded widgets. */
    LNV_CHECK_EQ_INT(lnv_node_set_float(r.ui, panel, LNV_PROP_EDGE_FADE, 10.0f), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_node_set_float(r.ui, btn, LNV_PROP_EDGE_FADE, 10.0f), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_node_set_float(r.ui, pg, LNV_PROP_EDGE_FADE, 10.0f), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_node_set_float(r.ui, cp, LNV_PROP_EDGE_FADE, 10.0f), LNV_ERR_INVALID_ARGUMENT);

    /* Derived classes inherit edgeFade. */
    {
        LnvWidgetClassId dlv_cid = lnv_test_derived_class(r.ui, LNV_WIDGET_LIST_VIEW);
        LnvNode dlv = {0u};
        LNV_CHECK_OK(lnv_node_create(r.ui, dlv_cid, &dlv));
        LNV_CHECK_OK(lnv_node_set_float(r.ui, dlv, LNV_PROP_EDGE_FADE, 22.0f));
        LNV_CHECK_NEAR(lnv_node_get_float(r.ui, dlv, LNV_PROP_EDGE_FADE), 22.0f, 1e-6f);
        lnv_node_destroy(r.ui, dlv);
    }

    /* Validation errors: negative, NaN, +/-Inf, wrong type leave previous value intact. */
    LNV_CHECK_OK(lnv_node_set_float(r.ui, sv, LNV_PROP_EDGE_FADE, 12.0f));
    {
        const float bad[5] = {-1.0f, -0.001f, (float)NAN, (float)INFINITY, -(float)INFINITY};
        int i;
        for (i = 0; i < 5; ++i) {
            LNV_CHECK_EQ_INT(lnv_node_set_float(r.ui, sv, LNV_PROP_EDGE_FADE, bad[i]), LNV_ERR_INVALID_ARGUMENT);
            LNV_CHECK(lnv_context_last_error(r.ctx) != NULL && lnv_context_last_error(r.ctx)[0] != '\0');
            LNV_CHECK_NEAR(lnv_node_get_float(r.ui, sv, LNV_PROP_EDGE_FADE), 12.0f, 1e-6f);
        }
        v = lnv_value_int(10);
        LNV_CHECK_EQ_INT(lnv_node_set(r.ui, sv, LNV_PROP_EDGE_FADE, &v), LNV_ERR_INVALID_ARGUMENT);
    }

    /* Changing edgeFade marks ONLY render dirty, never triggers measure or arrange! */
    LNV_CHECK_OK(lnv_node_append(r.ui, r.page, sa));
    ef_place(r.ui, sa, 0.0f, 0.0f, 100.0f, 80.0f);
    LNV_CHECK_OK(lnv_node_widget_state(r.ui, sa, area_cid, &raw_st));
    as = (EfAreaState *)raw_st;
    as->content_w = 200.0;
    as->content_h = 200.0;
    ef_step(&r, EF_FRAME_NS);
    m0 = as->measures;
    a0 = as->arranges;
    LNV_CHECK(m0 > 0u && a0 > 0u);
    LNV_CHECK_OK(lnv_node_set_float(r.ui, sa, LNV_PROP_EDGE_FADE, 28.0f));
    {
        const LnvUiNode_ *sn = lnv_ui_get_node_(r.ui, sa);
        LNV_CHECK((sn->dirty & LNV_UI_DIRTY_RENDER) != 0u);
        LNV_CHECK((sn->dirty & (LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE)) == 0u);
    }
    ef_step(&r, EF_FRAME_NS);
    LNV_CHECK_EQ_INT(as->measures, m0);
    LNV_CHECK_EQ_INT(as->arranges, a0);

    /* Animation */
    LNV_CHECK_OK(lnv_node_append(r.ui, r.page, sv));
    LNV_CHECK_OK(lnv_node_set_float(r.ui, sv, LNV_PROP_EDGE_FADE, 0.0f));
    ef_step(&r, EF_FRAME_NS);
    v = lnv_value_float(40.0f);
    LNV_CHECK_OK(lnv_node_animate_to(r.ui, sv, LNV_PROP_EDGE_FADE, &v, 100LL * LNV_NS_PER_MS,
                                     lnv_easing_preset(LNV_EASE_LINEAR), NULL));
    ef_step(&r, 0);
    ef_step(&r, 50LL * LNV_NS_PER_MS);
    LNV_CHECK_NEAR(lnv_node_get_float(r.ui, sv, LNV_PROP_EDGE_FADE), 20.0f, 0.5f);
    ef_step(&r, 40LL * LNV_NS_PER_MS);
    LNV_CHECK_NEAR(lnv_node_get_float(r.ui, sv, LNV_PROP_EDGE_FADE), 36.0f, 0.5f);
    ef_step(&r, 20LL * LNV_NS_PER_MS);
    LNV_CHECK_NEAR(lnv_node_get_float(r.ui, sv, LNV_PROP_EDGE_FADE), 0.0f, 0.1f);

    /* Binding */
    LNV_CHECK_OK(lnv_store_create(r.ctx, NULL, &store));
    v = lnv_value_float(18.0f);
    LNV_CHECK_OK(lnv_store_set(store, "fade", &v));
    LNV_CHECK_OK(lnv_node_append(r.ui, r.page, lv));
    {
        LnvBindingDesc bd = lnv_binding_desc_default();
        bd.model = lnv_store_model(store);
        bd.path = "fade";
        LNV_CHECK_OK(lnv_node_bind(r.ui, lv, LNV_PROP_EDGE_FADE, &bd, NULL));
    }
    ef_step(&r, EF_FRAME_NS);
    LNV_CHECK_NEAR(lnv_node_get_float(r.ui, lv, LNV_PROP_EDGE_FADE), 18.0f, 1e-4f);
    v = lnv_value_float(30.0f);
    LNV_CHECK_OK(lnv_store_set(store, "fade", &v));
    ef_step(&r, EF_FRAME_NS);
    LNV_CHECK_NEAR(lnv_node_get_float(r.ui, lv, LNV_PROP_EDGE_FADE), 30.0f, 1e-4f);

    /* Style & Theme */
    memset(set, 0, sizeof(set));
    memset(rules, 0, sizeof(rules));
    set[0].property = "edgeFade";
    set[0].value = lnv_value_float(14.0f);
    set[1].property = "edgeFade";
    set[1].value = lnv_value_float(26.0f);
    rules[0].widget = "ScrollView";
    rules[0].setters = &set[0];
    rules[0].setter_count = 1u;
    rules[1].style_class = "faded";
    rules[1].setters = &set[1];
    rules[1].setter_count = 1u;
    td.rules = rules;
    td.rule_count = 2u;
    LNV_CHECK_OK(lnv_theme_create(r.ctx, &td, &th));
    LNV_CHECK_OK(lnv_ui_set_theme(r.ui, th));
    LNV_CHECK_OK(lnv_node_clear(r.ui, sv, LNV_PROP_EDGE_FADE));
    ef_step(&r, EF_FRAME_NS);
    LNV_CHECK_NEAR(lnv_node_get_float(r.ui, sv, LNV_PROP_EDGE_FADE), 14.0f, 1e-4f);
    LNV_CHECK_OK(lnv_node_add_class(r.ui, sv, "faded"));
    ef_step(&r, EF_FRAME_NS);
    LNV_CHECK_NEAR(lnv_node_get_float(r.ui, sv, LNV_PROP_EDGE_FADE), 26.0f, 1e-4f);

    lnv_theme_release(th);
    lnv_node_destroy(r.ui, lv);
    lnv_store_destroy(store);
    lnv_node_destroy(r.ui, tv);
    lnv_node_destroy(r.ui, tb);
    lnv_node_destroy(r.ui, ta);
    lnv_node_destroy(r.ui, panel);
    lnv_node_destroy(r.ui, btn);
    lnv_node_destroy(r.ui, pg);
    lnv_node_destroy(r.ui, cp);
    ef_close(&r);
}

/* ==== 2. ScrollView: both axes, ends, fits, partial, overscroll, insets, chrome, derived ====== */

static void test_scroll_view(void)
{
    static EfRig r;
    static unsigned char plain[EF_W * EF_H * 4u];
    LnvNode sv, content;
    LnvValue v;
    if (!ef_open(&r, true, false)) return;

    /* 120 x 100 ScrollView at (20, 20), 2px border, classic scrollbars, 240 x 200 child. */
    LNV_CHECK_OK(lnv_node_create(r.ui, LNV_WIDGET_SCROLL_VIEW, &sv));
    LNV_CHECK_OK(lnv_node_append(r.ui, r.page, sv));
    ef_place(r.ui, sv, 20.0f, 20.0f, 120.0f, 100.0f);
    ef_set_bg(r.ui, sv, EF_BG);
    ef_set_border(r.ui, sv, 2.0f, EF_BDR);
    LNV_CHECK_OK(lnv_node_set_enum(r.ui, sv, LNV_PROP_SCROLL_X, 1u));
    LNV_CHECK_OK(lnv_node_set_enum(r.ui, sv, LNV_PROP_SCROLL_Y, 1u));
    LNV_CHECK_OK(lnv_node_set_enum(r.ui, sv, LNV_PROP_SCROLL_BAR_STYLE, LNV_PROP_SCROLL_BAR_STYLE_CLASSIC));

    LNV_CHECK_OK(lnv_node_create(r.ui, LNV_WIDGET_PANEL, &content));
    LNV_CHECK_OK(lnv_node_set_length(r.ui, content, LNV_PROP_WIDTH, lnv_length_dp(240.0f)));
    LNV_CHECK_OK(lnv_node_set_length(r.ui, content, LNV_PROP_HEIGHT, lnv_length_dp(200.0f)));
    ef_set_bg(r.ui, content, EF_FG);
    LNV_CHECK_OK(lnv_node_append(r.ui, sv, content));

    /* Middle: scroll = (40, 40), fade = 20 -> all 4 sides fade 20 DIP inside [22..130) x [22..110).
     * Classic scrollbars take 8 DIP on right and bottom: view inner = [22..130) x [22..110). */
    ef_set_scroll(r.ui, sv, 40.0f, 40.0f);
    LNV_CHECK_OK(lnv_node_set_float(r.ui, sv, LNV_PROP_EDGE_FADE, 0.0f));
    ef_render(&r);
    memcpy(plain, r.px, sizeof(plain));
    LNV_CHECK_EQ_U64(r.st.layers, 0u);

    LNV_CHECK_OK(lnv_node_set_float(r.ui, sv, LNV_PROP_EDGE_FADE, 20.0f));
    ef_render(&r);
    LNV_CHECK_EQ_U64(r.st.layers, 1u);

    /* Center (72, 62): full opacity */
    ef_check_ratio(r.px, plain, EF_BG, 72, 62, 1.0, 2, "sv mid center");
    /* Top edge at y=22 + 10 -> ratio = 10.5/20 */
    ef_check_ratio(r.px, plain, EF_BG, 72, 32, 10.5 / 20.0, 4, "sv mid top");
    /* Bottom edge at y=110 - 10 = 100 -> dist = 110 - 100.5 = 9.5 */
    ef_check_ratio(r.px, plain, EF_BG, 72, 100, 9.5 / 20.0, 4, "sv mid bottom");
    /* Left edge at x=22 + 10 = 32 -> dist = 10.5 */
    ef_check_ratio(r.px, plain, EF_BG, 32, 62, 10.5 / 20.0, 4, "sv mid left");
    /* Right edge at x=130 - 10 = 120 -> dist = 130 - 120.5 = 9.5 */
    ef_check_ratio(r.px, plain, EF_BG, 120, 62, 9.5 / 20.0, 4, "sv mid right");
    /* Top-left corner (32, 32): multiplied! */
    ef_check_ratio(r.px, plain, EF_BG, 32, 32, (10.5 / 20.0) * (10.5 / 20.0), 4, "sv mid corner");
    /* Border stays crisp EF_BDR (never faded!) and classic scrollbar untouched! */
    LNV_CHECK_EQ_INT(ef_at(r.px, 20, 62)[0], EF_BDR.r);
    LNV_CHECK_EQ_INT(ef_at(r.px, 20, 62)[1], EF_BDR.g);
    LNV_CHECK_EQ_INT(ef_at(r.px, 20, 62)[2], EF_BDR.b);
    LNV_CHECK_EQ_INT(ef_at(r.px, 72, 20)[0], EF_BDR.r);
    LNV_CHECK_EQ_INT(ef_at(r.px, 72, 20)[1], EF_BDR.g);
    LNV_CHECK_EQ_INT(ef_at(r.px, 72, 20)[2], EF_BDR.b);
    ef_check_same_px(r.px, plain, 134, 62, "sv v scrollbar");
    ef_check_same_px(r.px, plain, 72, 114, "sv h scrollbar");

    /* Start (0, 0): top & left = 0 (full opacity!), bottom & right fade! */
    ef_set_scroll(r.ui, sv, 0.0f, 0.0f);
    LNV_CHECK_OK(lnv_node_set_float(r.ui, sv, LNV_PROP_EDGE_FADE, 0.0f));
    ef_render(&r);
    memcpy(plain, r.px, sizeof(plain));
    LNV_CHECK_OK(lnv_node_set_float(r.ui, sv, LNV_PROP_EDGE_FADE, 20.0f));
    ef_render(&r);
    ef_check_ratio(r.px, plain, EF_BG, 72, 24, 1.0, 2, "sv start top unfaded");
    ef_check_ratio(r.px, plain, EF_BG, 24, 62, 1.0, 2, "sv start left unfaded");
    ef_check_ratio(r.px, plain, EF_BG, 72, 100, 9.5 / 20.0, 4, "sv start bottom faded");
    ef_check_ratio(r.px, plain, EF_BG, 120, 62, 9.5 / 20.0, 4, "sv start right faded");
    ef_check_same_px(r.px, plain, 20, 62, "sv start left border");
    ef_check_same_px(r.px, plain, 72, 20, "sv start top border");

    /* Partial distance: scroll=(0, 8) -> top fade width is 8 (< 20). At y=26 -> dist=4.5/8! */
    ef_set_scroll(r.ui, sv, 0.0f, 8.0f);
    ef_render(&r);
    ef_check_ratio(r.px, plain, EF_BG, 72, 26, 4.5 / 8.0, 4, "sv partial top");
    ef_check_ratio(r.px, plain, EF_BG, 72, 32, 1.0, 2, "sv partial past width");

    /* End (max, max): bottom & right = 0, top & left fade! */
    ef_set_scroll(r.ui, sv, 500.0f, 500.0f);
    LNV_CHECK_OK(lnv_node_set_float(r.ui, sv, LNV_PROP_EDGE_FADE, 0.0f));
    ef_render(&r);
    memcpy(plain, r.px, sizeof(plain));
    LNV_CHECK_OK(lnv_node_set_float(r.ui, sv, LNV_PROP_EDGE_FADE, 20.0f));
    ef_render(&r);
    ef_check_ratio(r.px, plain, EF_BG, 72, 32, 10.5 / 20.0, 4, "sv end top faded");
    ef_check_ratio(r.px, plain, EF_BG, 32, 62, 10.5 / 20.0, 4, "sv end left faded");
    ef_check_ratio(r.px, plain, EF_BG, 72, 101, 1.0, 2, "sv end bottom unfaded");
    ef_check_ratio(r.px, plain, EF_BG, 121, 62, 1.0, 2, "sv end right unfaded");

    /* Touch overscroll at top (0,0): pull down -> over.y < 0 -> top fade = 0, bottom fades! */
    ef_set_scroll(r.ui, sv, 0.0f, 0.0f);
    ef_render(&r);
    ef_touch_hold_pull(&r, 1u, 70.0f, 40.0f, 70.0f, 90.0f);
    LNV_CHECK(lnv_uiscroll_over_(r.ui, sv).y < -1.0f);
    {
        LnvInsets w = lnv_uiscroll_edge_fade_(r.ui, lnv_ui_get_node_(r.ui, sv));
        LNV_CHECK_NEAR(w.top, 0.0f, 1e-5f);
        LNV_CHECK(w.bottom > 10.0f);
    }
    ef_touch_release(&r, 1u, 70.0f, 90.0f);
    /* Overscroll at bottom: pull up -> over.y > 0 -> bottom fade = 0! */
    ef_set_scroll(r.ui, sv, 0.0f, 500.0f);
    ef_render(&r);
    ef_touch_hold_pull(&r, 2u, 70.0f, 80.0f, 70.0f, 30.0f);
    LNV_CHECK(lnv_uiscroll_over_(r.ui, sv).y > 1.0f);
    {
        LnvInsets w = lnv_uiscroll_edge_fade_(r.ui, lnv_ui_get_node_(r.ui, sv));
        LNV_CHECK_NEAR(w.bottom, 0.0f, 1e-5f);
        LNV_CHECK(w.top > 10.0f);
    }
    ef_touch_release(&r, 2u, 70.0f, 30.0f);

    /* contentInsets: fade stays at viewport clip edge, NOT shifted to contentInsets! */
    LNV_CHECK_OK(lnv_node_set_enum(r.ui, sv, LNV_PROP_SCROLL_X, 0u));
    LNV_CHECK_OK(lnv_node_set_enum(r.ui, sv, LNV_PROP_SCROLL_BAR_STYLE, LNV_PROP_SCROLL_BAR_STYLE_OVERLAY));
    v = lnv_value_thickness(lnv_thickness(0.0f, 24.0f, 0.0f, 24.0f));
    LNV_CHECK_OK(lnv_node_set(r.ui, sv, LNV_PROP_CONTENT_INSETS, &v));
    ef_set_scroll(r.ui, sv, 0.0f, 60.0f);
    LNV_CHECK_OK(lnv_node_set_float(r.ui, sv, LNV_PROP_EDGE_FADE, 0.0f));
    ef_render(&r);
    memcpy(plain, r.px, sizeof(plain));
    LNV_CHECK_OK(lnv_node_set_float(r.ui, sv, LNV_PROP_EDGE_FADE, 20.0f));
    ef_render(&r);
    /* At y = 22 + 10 = 32 (inside top contentInset!): faded by 10.5/20; at y = 50 (past 22+20): full opacity! */
    ef_check_ratio(r.px, plain, EF_BG, 72, 32, 10.5 / 20.0, 4, "sv contentInsets top edge");
    ef_check_ratio(r.px, plain, EF_BG, 72, 50, 1.0, 2, "sv contentInsets inside not shifted");

    /* Content fits -> 0 layers, identical to unfaded! */
    v = lnv_value_thickness(lnv_thickness_all(0.0f));
    LNV_CHECK_OK(lnv_node_set(r.ui, sv, LNV_PROP_CONTENT_INSETS, &v));
    LNV_CHECK_OK(lnv_node_set_length(r.ui, content, LNV_PROP_WIDTH, lnv_length_dp(60.0f)));
    LNV_CHECK_OK(lnv_node_set_length(r.ui, content, LNV_PROP_HEIGHT, lnv_length_dp(60.0f)));
    ef_render(&r);
    LNV_CHECK_EQ_U64(r.st.layers, 0u);

    ef_close(&r);
}

/* ==== 3. ListView: vertical, horizontal, single layer, selection, focus ring, derived ========= */

static void test_list_view(void)
{
    static EfRig r;
    static unsigned char plain[EF_W * EF_H * 4u];
    EfListModel lm;
    LnvListViewDelegate del = lnv_list_view_delegate_default();
    LnvNode lv;
    uint32_t sel_idx = 4u;
    if (!ef_open(&r, true, false)) return;

    lm.base.vtbl = &g_ef_lm_vtbl;
    lm.count = 20u;
    del.create_item = ef_lv_create;
    del.bind_item = ef_lv_bind;
    del.user = NULL;

    LNV_CHECK_OK(lnv_node_create(r.ui, LNV_WIDGET_LIST_VIEW, &lv));
    LNV_CHECK_OK(lnv_node_append(r.ui, r.page, lv));
    ef_place(r.ui, lv, 16.0f, 16.0f, 120.0f, 100.0f);
    ef_set_bg(r.ui, lv, EF_BG);
    ef_set_border(r.ui, lv, 2.0f, EF_BDR);
    LNV_CHECK_OK(lnv_node_set_float(r.ui, lv, LNV_PROP_ITEM_EXTENT, 20.0f));
    LNV_CHECK_OK(lnv_node_set_enum(r.ui, lv, LNV_PROP_SCROLL_BAR_STYLE, LNV_PROP_SCROLL_BAR_STYLE_CLASSIC));
    LNV_CHECK_OK(lnv_list_view_set_delegate(r.ui, lv, &del));
    LNV_CHECK_OK(lnv_list_view_set_model(r.ui, lv, &lm.base));
    LNV_CHECK_OK(lnv_list_view_set_selection(r.ui, lv, &sel_idx, 1u));
    LNV_CHECK_OK(lnv_node_focus(r.ui, lv, LNV_FOCUS_TAB));

    /* Vertical middle: scroll_y = 60, inner = [18..134) x [18..114), classic vbar at right. */
    ef_set_scroll(r.ui, lv, 0.0f, 60.0f);
    LNV_CHECK_OK(lnv_node_set_float(r.ui, lv, LNV_PROP_EDGE_FADE, 0.0f));
    ef_render(&r);
    memcpy(plain, r.px, sizeof(plain));
    LNV_CHECK_EQ_U64(r.st.layers, 0u);

    LNV_CHECK_OK(lnv_node_set_float(r.ui, lv, LNV_PROP_EDGE_FADE, 20.0f));
    ef_render(&r);
    LNV_CHECK_EQ_U64(r.st.layers, 1u); /* ONE layer for both selection & row children! */

    /* Center (60, 66) full, top (60, 28) ratio = 10.5/20, bottom (60, 104) ratio = 9.5/20. */
    ef_check_ratio(r.px, plain, EF_BG, 60, 66, 1.0, 2, "lv v mid center");
    ef_check_ratio(r.px, plain, EF_BG, 60, 28, 10.5 / 20.0, 4, "lv v mid top");
    ef_check_ratio(r.px, plain, EF_BG, 60, 104, 9.5 / 20.0, 4, "lv v mid bottom");
    /* Border, focus ring, scrollbar untouched! */
    ef_check_same_px(r.px, plain, 16, 66, "lv left border/focus");
    ef_check_same_px(r.px, plain, 128, 66, "lv v scrollbar");

    /* Start (0): top unfaded, bottom faded; End (max): top faded, bottom unfaded. */
    ef_set_scroll(r.ui, lv, 0.0f, 0.0f);
    LNV_CHECK_OK(lnv_node_set_float(r.ui, lv, LNV_PROP_EDGE_FADE, 0.0f));
    ef_render(&r);
    memcpy(plain, r.px, sizeof(plain));
    LNV_CHECK_OK(lnv_node_set_float(r.ui, lv, LNV_PROP_EDGE_FADE, 20.0f));
    ef_render(&r);
    ef_check_ratio(r.px, plain, EF_BG, 60, 21, 1.0, 2, "lv start top unfaded");
    ef_check_ratio(r.px, plain, EF_BG, 60, 104, 9.5 / 20.0, 4, "lv start bottom faded");

    /* End (max): top faded, bottom unfaded. */
    ef_set_scroll(r.ui, lv, 0.0f, 500.0f);
    LNV_CHECK_OK(lnv_node_set_float(r.ui, lv, LNV_PROP_EDGE_FADE, 0.0f));
    ef_render(&r);
    memcpy(plain, r.px, sizeof(plain));
    LNV_CHECK_OK(lnv_node_set_float(r.ui, lv, LNV_PROP_EDGE_FADE, 20.0f));
    ef_render(&r);
    ef_check_ratio(r.px, plain, EF_BG, 60, 28, 10.5 / 20.0, 4, "lv end top faded");
    ef_check_ratio(r.px, plain, EF_BG, 60, 111, 1.0, 2, "lv end bottom unfaded");

    /* Overscroll at top -> top fade = 0. */
    ef_set_scroll(r.ui, lv, 0.0f, 0.0f);
    ef_render(&r);
    ef_touch_hold_pull(&r, 1u, 60.0f, 35.0f, 60.0f, 85.0f);
    LNV_CHECK(lnv_uiscroll_over_(r.ui, lv).y < -1.0f);
    LNV_CHECK_NEAR(lnv_uiscroll_edge_fade_(r.ui, lnv_ui_get_node_(r.ui, lv)).top, 0.0f, 1e-5f);
    ef_touch_release(&r, 1u, 60.0f, 85.0f);

    /* Horizontal ListView: middle fades left & right, NOT top & bottom! */
    LNV_CHECK_OK(lnv_node_set_enum(r.ui, lv, LNV_PROP_ORIENTATION, 0u));
    ef_set_scroll(r.ui, lv, 60.0f, 0.0f);
    LNV_CHECK_OK(lnv_node_set_float(r.ui, lv, LNV_PROP_EDGE_FADE, 0.0f));
    ef_render(&r);
    memcpy(plain, r.px, sizeof(plain));
    LNV_CHECK_OK(lnv_node_set_float(r.ui, lv, LNV_PROP_EDGE_FADE, 20.0f));
    ef_render(&r);
    LNV_CHECK_EQ_U64(r.st.layers, 1u);
    ef_check_ratio(r.px, plain, EF_BG, 76, 56, 1.0, 2, "lv h mid center");
    ef_check_ratio(r.px, plain, EF_BG, 28, 56, 10.5 / 20.0, 4, "lv h mid left");
    ef_check_ratio(r.px, plain, EF_BG, 124, 56, 9.5 / 20.0, 4, "lv h mid right");
    ef_check_same_px(r.px, plain, 76, 108, "lv h scrollbar");

    /* Fits -> 0 layers. */
    lm.count = 2u;
    LNV_CHECK_OK(lnv_list_view_set_model(r.ui, lv, &lm.base));
    ef_render(&r);
    LNV_CHECK_EQ_U64(r.st.layers, 0u);

    LNV_CHECK_OK(lnv_list_view_set_model(r.ui, lv, NULL));
    ef_close(&r);
}

/* ==== 4. TreeView: single layer, border/focus ring untouched, RTL, overscroll ================= */

static void test_tree_view(void)
{
    static EfRig r;
    static unsigned char plain[EF_W * EF_H * 4u];
    EfTreeModel tm;
    LnvTreeViewDelegate del = lnv_tree_view_delegate_default();
    LnvNode tv;
    LnvColor8 tv_bg;
    if (!ef_open(&r, true, false)) return;

    tm.base.vtbl = &g_ef_tm_vtbl;
    tm.count = 20u;
    del.create_item = ef_lv_create;
    del.bind_item = ef_tv_bind;

    LNV_CHECK_OK(lnv_node_create(r.ui, LNV_WIDGET_TREE_VIEW, &tv));
    LNV_CHECK_OK(lnv_node_append(r.ui, r.page, tv));
    ef_place(r.ui, tv, 16.0f, 16.0f, 120.0f, 100.0f);
    LNV_CHECK_OK(lnv_node_set_float(r.ui, tv, LNV_PROP_ITEM_EXTENT, 20.0f));
    LNV_CHECK_OK(lnv_node_set_enum(r.ui, tv, LNV_PROP_SCROLL_BAR_STYLE, LNV_PROP_SCROLL_BAR_STYLE_CLASSIC));
    LNV_CHECK_OK(lnv_tree_view_set_delegate(r.ui, tv, &del));
    LNV_CHECK_OK(lnv_tree_view_set_model(r.ui, tv, &tm.base));
    LNV_CHECK_OK(lnv_node_focus(r.ui, tv, LNV_FOCUS_TAB));

    /* Middle: scroll_y = 60. TreeView fills its own surface bg + 1px border (inner y=[17..115)). */
    ef_set_scroll(r.ui, tv, 0.0f, 60.0f);
    LNV_CHECK_OK(lnv_node_set_float(r.ui, tv, LNV_PROP_EDGE_FADE, 0.0f));
    ef_render(&r);
    memcpy(plain, r.px, sizeof(plain));
    LNV_CHECK_EQ_U64(r.st.layers, 0u);
    /* Sample TreeView background from an untouched border-adjacent or known token color. */
    tv_bg = lnv_color8(0xFAu, 0xFBu, 0xFCu, 255u);

    LNV_CHECK_OK(lnv_node_set_float(r.ui, tv, LNV_PROP_EDGE_FADE, 20.0f));
    ef_render(&r);
    LNV_CHECK_EQ_U64(r.st.layers, 1u);
    LNV_CHECK_EQ_INT(lnv_wtv_last_focus_ring_mode_for_test_(r.ui, tv), 2u);

    /* From the edges of the box, y=16 and y=116; the border is drawn over the rows. Center (60, 66) full, top (60, 27) 11.5/20,
     * bottom (60, 105) 10.5/20. */
    ef_check_ratio(r.px, plain, tv_bg, 60, 66, 1.0, 2, "tv mid center");
    ef_check_ratio(r.px, plain, tv_bg, 60, 27, 11.5 / 20.0, 5, "tv mid top");
    ef_check_ratio(r.px, plain, tv_bg, 60, 105, 10.5 / 20.0, 5, "tv mid bottom");
    /* 1px border, outer focus ring, and classic scrollbar untouched! */
    ef_check_same_px(r.px, plain, 16, 66, "tv left border");
    ef_check_same_px(r.px, plain, 60, 16, "tv top border");
    ef_check_same_px(r.px, plain, 128, 66, "tv scrollbar");

    /* Start: top unfaded; End: bottom unfaded. */
    ef_set_scroll(r.ui, tv, 0.0f, 0.0f);
    LNV_CHECK_OK(lnv_node_set_float(r.ui, tv, LNV_PROP_EDGE_FADE, 0.0f));
    ef_render(&r);
    memcpy(plain, r.px, sizeof(plain));
    LNV_CHECK_OK(lnv_node_set_float(r.ui, tv, LNV_PROP_EDGE_FADE, 20.0f));
    ef_render(&r);
    ef_check_ratio(r.px, plain, tv_bg, 60, 22, 1.0, 2, "tv start top unfaded");
    ef_check_ratio(r.px, plain, tv_bg, 60, 105, 10.5 / 20.0, 5, "tv start bottom faded");

    /* RTL vertical still fades top/bottom cleanly. */
    LNV_CHECK_OK(lnv_node_set_enum(r.ui, tv, LNV_PROP_DIRECTION, 2u));
    ef_set_scroll(r.ui, tv, 0.0f, 60.0f);
    ef_render(&r);
    LNV_CHECK_EQ_U64(r.st.layers, 1u);

    /* Overscroll at top -> top = 0. */
    ef_set_scroll(r.ui, tv, 0.0f, 0.0f);
    ef_render(&r);
    ef_touch_hold_pull(&r, 1u, 60.0f, 35.0f, 60.0f, 85.0f);
    LNV_CHECK(lnv_uiscroll_over_(r.ui, tv).y < -1.0f);
    LNV_CHECK_NEAR(lnv_uiscroll_edge_fade_(r.ui, lnv_ui_get_node_(r.ui, tv)).top, 0.0f, 1e-5f);
    ef_touch_release(&r, 1u, 60.0f, 85.0f);

    LNV_CHECK_OK(lnv_tree_view_set_model(r.ui, tv, NULL));
    ef_close(&r);
}

/* ==== 5. TableView: both axes, sticky header crisp, RTL swaps left/right, overscroll ========== */

static void test_table_view(void)
{
    static EfRig r;
    static unsigned char plain[EF_W * EF_H * 4u];
    EfListModel lm;
    LnvTableColumnDesc cols[3];
    LnvTableCellDelegate del = lnv_table_cell_delegate_default();
    LnvNode tb;
    int i, x, y;
    LnvColor8 tb_bg = lnv_color8(0xFAu, 0xFBu, 0xFCu, 255u);
    if (!ef_open(&r, true, true)) return;

    lm.base.vtbl = &g_ef_lm_vtbl;
    lm.count = 20u;
    for (i = 0; i < 3; ++i) {
        cols[i] = lnv_table_column_desc_default();
        cols[i].column_id = (uint32_t)(i + 1);
        cols[i].title_utf8 = i == 0 ? "A" : i == 1 ? "B" : "C";
        cols[i].width_dip = 100.0f;
    }
    del.create_cell = ef_tb_create;
    del.bind_cell = ef_tb_bind;

    LNV_CHECK_OK(lnv_node_create(r.ui, LNV_WIDGET_TABLE_VIEW, &tb));
    LNV_CHECK_OK(lnv_node_append(r.ui, r.page, tb));
    ef_place(r.ui, tb, 12.0f, 10.0f, 140.0f, 120.0f);
    LNV_CHECK_OK(lnv_node_set_float(r.ui, tb, LNV_PROP_ROW_HEIGHT, 20.0f));
    LNV_CHECK_OK(lnv_node_set_float(r.ui, tb, LNV_PROP_HEADER_HEIGHT, 24.0f));
    LNV_CHECK_OK(lnv_node_set_enum(r.ui, tb, LNV_PROP_SCROLL_BAR_STYLE, LNV_PROP_SCROLL_BAR_STYLE_CLASSIC));
    LNV_CHECK_OK(lnv_table_view_set_columns(r.ui, tb, cols, 3u));
    LNV_CHECK_OK(lnv_table_view_set_delegate(r.ui, tb, &del));
    LNV_CHECK_OK(lnv_table_view_set_model(r.ui, tb, &lm.base));
    LNV_CHECK_OK(lnv_node_focus(r.ui, tb, LNV_FOCUS_TAB));

    /* LTR middle: scroll = (60, 60).
     * Body fade rect = [13..138) x [34..115) (1px border left, 24px header top, 14px classic bars right/bottom + 1px border). */
    ef_set_scroll(r.ui, tb, 60.0f, 60.0f);
    LNV_CHECK_OK(lnv_node_set_float(r.ui, tb, LNV_PROP_EDGE_FADE, 0.0f));
    ef_render(&r);
    memcpy(plain, r.px, sizeof(plain));
    LNV_CHECK_EQ_U64(r.st.layers, 0u);

    LNV_CHECK_OK(lnv_node_set_float(r.ui, tb, LNV_PROP_EDGE_FADE, 20.0f));
    ef_render(&r);
    LNV_CHECK_EQ_U64(r.st.layers, 1u);
    LNV_CHECK_EQ_INT(lnv_wtb_last_focus_ring_mode_for_test_(r.ui, tb), 2u);

    /* ENTIRE sticky header row [13..150) x [11..33) MUST be pixel-for-pixel identical to unfaded! */
    for (y = 11; y < 33; ++y) {
        for (x = 13; x < 150; ++x) {
            ef_check_same_px(r.px, plain, x, y, "tb sticky header");
        }
    }
    /* Top border, left border, scrollbars identical! */
    ef_check_same_px(r.px, plain, 12, 60, "tb left border");
    ef_check_same_px(r.px, plain, 144, 60, "tb v scrollbar");
    ef_check_same_px(r.px, plain, 70, 122, "tb h scrollbar");

    /* Body content fades on top (below header at y=34), bottom, left, right! */
    {
        const LnvInsets w = lnv_uiscroll_edge_fade_(r.ui, lnv_ui_get_node_(r.ui, tb));
        LNV_CHECK_NEAR(w.left, 20.0f, 1e-4f);
        LNV_CHECK_NEAR(w.right, 20.0f, 1e-4f);
        LNV_CHECK_NEAR(w.top, 20.0f, 1e-4f);
        LNV_CHECK_NEAR(w.bottom, 20.0f, 1e-4f);
    }
    /* Sample an interior cell pixel near top of body (y=34+8=42, x=75) vs unfaded. */
    ef_check_ratio(r.px, plain, tb_bg, 75, 42, 8.5 / 20.0, 6, "tb body top faded");
    ef_check_ratio(r.px, plain, tb_bg, 75, 74, 1.0, 2, "tb body center full");

    /* RTL: direction = 2 -> scroll_x = 0 is RIGHT-aligned start (right=0, left=20); scroll_x = max is LEFT end (left=0, right=20)! */
    LNV_CHECK_OK(lnv_node_set_enum(r.ui, tb, LNV_PROP_DIRECTION, 2u));
    ef_set_scroll(r.ui, tb, 0.0f, 60.0f);
    ef_render(&r);
    {
        const LnvInsets w = lnv_uiscroll_edge_fade_(r.ui, lnv_ui_get_node_(r.ui, tb));
        LNV_CHECK_NEAR(w.right, 0.0f, 1e-5f);
        LNV_CHECK_NEAR(w.left, 20.0f, 1e-4f);
    }
    /* RTL pixel check at scroll_x=0: right body edge unfaded, left body edge faded! */
    LNV_CHECK_OK(lnv_node_set_float(r.ui, tb, LNV_PROP_EDGE_FADE, 0.0f));
    ef_render(&r);
    memcpy(plain, r.px, sizeof(plain));
    LNV_CHECK_OK(lnv_node_set_float(r.ui, tb, LNV_PROP_EDGE_FADE, 20.0f));
    ef_render(&r);
    /* Right edge near x=130 (inside cell, y=74) is unfaded; left edge near x=22 (inside cell, y=74) is faded! */
    ef_check_ratio(r.px, plain, tb_bg, 130, 74, 1.0, 3, "tb rtl start right unfaded");
    ef_check_ratio(r.px, plain, tb_bg, 22, 74, 9.5 / 20.0, 6, "tb rtl start left faded");

    /* RTL scrolled to max left: left = 0, right = 20! */
    ef_set_scroll(r.ui, tb, 500.0f, 60.0f);
    ef_render(&r);
    {
        const LnvInsets w = lnv_uiscroll_edge_fade_(r.ui, lnv_ui_get_node_(r.ui, tb));
        LNV_CHECK_NEAR(w.left, 0.0f, 1e-5f);
        LNV_CHECK_NEAR(w.right, 20.0f, 1e-4f);
    }

    /* RTL overscroll past right start (pull finger left at scroll_x=0) -> right stays 0! */
    ef_set_scroll(r.ui, tb, 0.0f, 60.0f);
    ef_render(&r);
    ef_touch_hold_pull(&r, 1u, 100.0f, 70.0f, 40.0f, 70.0f);
    LNV_CHECK(lnv_uiscroll_over_(r.ui, tb).x < -1.0f);
    {
        const LnvInsets w = lnv_uiscroll_edge_fade_(r.ui, lnv_ui_get_node_(r.ui, tb));
        LNV_CHECK_NEAR(w.right, 0.0f, 1e-5f);
        LNV_CHECK_NEAR(w.left, 20.0f, 1e-4f);
    }
    ef_touch_release(&r, 1u, 40.0f, 70.0f);

    LNV_CHECK_OK(lnv_table_view_set_model(r.ui, tb, NULL));
    ef_close(&r);
}

/* ==== 6. TextArea: vertical & horizontal, start/mid/end, overscroll, chrome untouched ========= */

static void test_text_area(void)
{
    static EfRig r;
    static unsigned char plain[EF_W * EF_H * 4u];
    LnvNode ta;
    char buf[1024];
    int i, diff_top = 0, diff_mid = 0;
    size_t pos = 0u;
    if (!ef_open(&r, true, true)) return;

    for (i = 0; i < 24; ++i) {
        char line[40];
        const int n = snprintf(line, sizeof(line), "Line %02d MMMMMMMMMMMMMMMMMMMMMMMM\n", i);
        LNV_REQUIRE(n > 0 && (size_t)n < sizeof(line) && pos + (size_t)n <= sizeof(buf));
        memcpy(buf + pos, line, (size_t)n);
        pos += (size_t)n;
    }
    LNV_CHECK_OK(lnv_node_create(r.ui, LNV_WIDGET_TEXT_AREA, &ta));
    LNV_CHECK_OK(lnv_node_append(r.ui, r.page, ta));
    ef_place(r.ui, ta, 12.0f, 12.0f, 140.0f, 100.0f);
    LNV_CHECK_OK(lnv_node_set_bool(r.ui, ta, LNV_PROP_WORD_WRAP, false));
    LNV_CHECK_OK(lnv_node_set_enum(r.ui, ta, LNV_PROP_SCROLL_BAR_STYLE, LNV_PROP_SCROLL_BAR_STYLE_CLASSIC));
    LNV_CHECK_OK(lnv_text_area_set_text(r.ui, ta, buf, pos));
    LNV_CHECK_OK(lnv_node_focus(r.ui, ta, LNV_FOCUS_TAB));
    ef_render(&r);

    /* Scroll to middle (both x and y via scroll_by hook / line). */
    LNV_CHECK_OK(lnv_text_area_scroll_to_line(r.ui, ta, 8u));
    {
        const LnvUiNode_ *n = lnv_ui_get_node_(r.ui, ta);
        const LnvUiClassEntry_ *cls = lnv_uireg_class_by_slot_(r.ui, n->class_slot);
        const double d[2] = {40.0, 0.0};
        cls->hooks->scroll_by(r.ui, ta, d);
    }
    LNV_CHECK_OK(lnv_node_set_float(r.ui, ta, LNV_PROP_EDGE_FADE, 0.0f));
    ef_render(&r);
    memcpy(plain, r.px, sizeof(plain));
    LNV_CHECK_EQ_U64(r.st.layers, 0u);

    LNV_CHECK_OK(lnv_node_set_float(r.ui, ta, LNV_PROP_EDGE_FADE, 20.0f));
    ef_render(&r);
    LNV_CHECK_EQ_U64(r.st.layers, 1u);
    {
        const LnvInsets w = lnv_uiscroll_edge_fade_(r.ui, lnv_ui_get_node_(r.ui, ta));
        LNV_CHECK_NEAR(w.top, 20.0f, 1e-4f);
        LNV_CHECK_NEAR(w.bottom, 20.0f, 1e-4f);
        LNV_CHECK_NEAR(w.left, 20.0f, 1e-4f);
        LNV_CHECK_NEAR(w.right, 20.0f, 1e-4f);
    }
    /* Border and focus ring untouched! */
    ef_check_same_px(r.px, plain, 12, 50, "ta left border");
    ef_check_same_px(r.px, plain, 70, 12, "ta top border");
    ef_check_same_px(r.px, plain, 145, 50, "ta v scrollbar");

    /* Top fade band [18..36) has visibly faded glyph pixels; middle [50..65) matches plain! */
    {
        int x, y;
        for (y = 18; y < 34; ++y) {
            for (x = 40; x < 110; ++x) {
                const unsigned char *f = ef_at(r.px, x, y), *p = ef_at(plain, x, y);
                if (abs((int)f[0] - (int)p[0]) > 5) diff_top++;
            }
        }
        for (y = 50; y < 65; ++y) {
            for (x = 45; x < 100; ++x) {
                const unsigned char *f = ef_at(r.px, x, y), *p = ef_at(plain, x, y);
                if (abs((int)f[0] - (int)p[0]) > 2) diff_mid++;
            }
        }
        LNV_CHECK(diff_top > 10);
        LNV_CHECK_EQ_INT(diff_mid, 0);
    }

    /* Start (line 0, x=0): top & left = 0, bottom & right fade; Overscroll at top -> top = 0. */
    LNV_CHECK_OK(lnv_text_area_scroll_to_line(r.ui, ta, 0u));
    {
        const LnvUiNode_ *n = lnv_ui_get_node_(r.ui, ta);
        const LnvUiClassEntry_ *cls = lnv_uireg_class_by_slot_(r.ui, n->class_slot);
        const double d[2] = {-400.0, 0.0};
        cls->hooks->scroll_by(r.ui, ta, d);
    }
    ef_render(&r);
    {
        const LnvInsets w = lnv_uiscroll_edge_fade_(r.ui, lnv_ui_get_node_(r.ui, ta));
        LNV_CHECK_NEAR(w.top, 0.0f, 1e-5f);
        LNV_CHECK_NEAR(w.left, 0.0f, 1e-5f);
        LNV_CHECK_NEAR(w.bottom, 20.0f, 1e-4f);
        LNV_CHECK_NEAR(w.right, 20.0f, 1e-4f);
    }
    ef_touch_hold_pull(&r, 1u, 70.0f, 35.0f, 70.0f, 85.0f);
    LNV_CHECK(lnv_uiscroll_over_(r.ui, ta).y < -1.0f);
    LNV_CHECK_NEAR(lnv_uiscroll_edge_fade_(r.ui, lnv_ui_get_node_(r.ui, ta)).top, 0.0f, 1e-5f);
    ef_touch_release(&r, 1u, 70.0f, 85.0f);

    /* Short text fits -> 0 layers, all widths 0. */
    LNV_CHECK_OK(lnv_text_area_set_text(r.ui, ta, "Hi", 2u));
    ef_render(&r);
    LNV_CHECK_EQ_U64(r.st.layers, 0u);

    ef_close(&r);
}

/* ==== 7. ScrollArea & lnv_scroll_area_push_view (4 failure modes + custom draw) =============== */

typedef struct EfThreadArg {
    const LnvUi *ui;
    LnvNode node;
    LnvCanvas *canvas;
    LnvResult res;
} EfThreadArg;

static void ef_wrong_thread_fn(void *user)
{
    EfThreadArg *a = (EfThreadArg *)user;
    a->res = lnv_scroll_area_push_view(a->ui, a->node, a->canvas);
}

static void test_scroll_area_and_api(void)
{
    static EfRig r;
    static unsigned char plain[EF_W * EF_H * 4u];
    LnvWidgetClassId area_cid;
    LnvNode sa, panel, stale;
    EfAreaState *as = NULL;
    void *raw_st = NULL;
    if (!ef_open(&r, true, false)) return;

    area_cid = ef_register_area(r.ui);
    LNV_CHECK_OK(lnv_node_create(r.ui, area_cid, &sa));
    LNV_CHECK_OK(lnv_node_append(r.ui, r.page, sa));
    ef_place(r.ui, sa, 16.0f, 16.0f, 120.0f, 104.0f);
    ef_set_bg(r.ui, sa, EF_BG);
    ef_set_border(r.ui, sa, 1.0f, EF_BDR);
    LNV_CHECK_OK(lnv_node_set_enum(r.ui, sa, LNV_PROP_SCROLL_BAR_STYLE, LNV_PROP_SCROLL_BAR_STYLE_CLASSIC));
    LNV_CHECK_OK(lnv_node_widget_state(r.ui, sa, area_cid, &raw_st));
    as = (EfAreaState *)raw_st;
    as->content_w = 260.0;
    as->content_h = 260.0;
    as->header_h = 16.0f;
    as->fill = EF_FG;
    as->use_push_view = true;

    LNV_CHECK_OK(lnv_scroll_area_scroll_to(r.ui, sa, 50.0, 50.0, false));
    LNV_CHECK_OK(lnv_node_set_float(r.ui, sa, LNV_PROP_EDGE_FADE, 0.0f));
    ef_render(&r);
    memcpy(plain, r.px, sizeof(plain));
    LNV_CHECK_EQ_U64(r.st.layers, 0u);

    LNV_CHECK_OK(lnv_node_set_float(r.ui, sa, LNV_PROP_EDGE_FADE, 20.0f));
    ef_render(&r);
    LNV_CHECK_EQ_U64(r.st.layers, 1u);

    /* View begins below 1px border + 16px custom header = y=33, left=17, right=127 (minus 1px+8px bar), bottom=111. */
    ef_check_ratio(r.px, plain, EF_BG, 68, 68, 1.0, 2, "sa mid center");
    ef_check_ratio(r.px, plain, EF_BG, 68, 43, 10.5 / 20.0, 4, "sa mid top");
    ef_check_ratio(r.px, plain, EF_BG, 68, 101, 9.5 / 20.0, 4, "sa mid bottom");
    ef_check_ratio(r.px, plain, EF_BG, 27, 68, 10.5 / 20.0, 4, "sa mid left");
    ef_check_ratio(r.px, plain, EF_BG, 117, 68, 9.5 / 20.0, 4, "sa mid right");
    /* Custom header outside view, border, and classic scrollbars untouched! */
    ef_check_same_px(r.px, plain, 68, 24, "sa custom header");
    ef_check_same_px(r.px, plain, 16, 68, "sa left border");
    ef_check_same_px(r.px, plain, 131, 68, "sa v scrollbar");

    /* Start (0,0) -> top & left unfaded, bottom & right faded. */
    LNV_CHECK_OK(lnv_scroll_area_scroll_to(r.ui, sa, 0.0, 0.0, false));
    LNV_CHECK_OK(lnv_node_set_float(r.ui, sa, LNV_PROP_EDGE_FADE, 0.0f));
    ef_render(&r);
    memcpy(plain, r.px, sizeof(plain));
    LNV_CHECK_OK(lnv_node_set_float(r.ui, sa, LNV_PROP_EDGE_FADE, 20.0f));
    ef_render(&r);
    ef_check_ratio(r.px, plain, EF_BG, 68, 36, 1.0, 2, "sa start top unfaded");
    ef_check_ratio(r.px, plain, EF_BG, 20, 68, 1.0, 2, "sa start left unfaded");
    ef_check_ratio(r.px, plain, EF_BG, 68, 101, 9.5 / 20.0, 4, "sa start bottom faded");

    /* Overscroll at top -> top fade = 0. */
    ef_touch_hold_pull(&r, 1u, 68.0f, 50.0f, 68.0f, 95.0f);
    LNV_CHECK(lnv_uiscroll_over_(r.ui, sa).y < -1.0f);
    LNV_CHECK_NEAR(lnv_uiscroll_edge_fade_(r.ui, lnv_ui_get_node_(r.ui, sa)).top, 0.0f, 1e-5f);
    ef_touch_release(&r, 1u, 68.0f, 95.0f);

    /* All 4 failure modes of lnv_scroll_area_push_view push NOTHING onto canvas! */
    LNV_CHECK_OK(lnv_node_create(r.ui, LNV_WIDGET_PANEL, &panel));
    LNV_CHECK_OK(lnv_node_create(r.ui, LNV_WIDGET_PANEL, &stale));
    lnv_node_destroy(r.ui, stale);
    {
        LnvRender2DTarget rt;
        LnvCanvas *c = NULL;
        LnvThread *thr = NULL;
        EfThreadArg arg;
        memset(&rt, 0, sizeof(rt));
        rt.size = (uint32_t)sizeof(rt);
        rt.texture = r.tex;
        rt.content_scale = 1.0f;
        rt.load = LNV_GPU_LOAD_CLEAR;
        rt.clear_color = EF_BLACK;
        LNV_CHECK_OK(lnv_gpu_begin_frame(r.dev, NULL));
        LNV_CHECK_OK(lnv_render2d_begin(r.r2d, &rt, &c));

        /* 1. NULL ui / NULL canvas -> INVALID_ARGUMENT */
        LNV_CHECK_EQ_INT(lnv_scroll_area_push_view(NULL, sa, c), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_scroll_area_push_view(r.ui, sa, NULL), LNV_ERR_INVALID_ARGUMENT);
        /* 2. Stale handle -> STALE_HANDLE */
        LNV_CHECK_EQ_INT(lnv_scroll_area_push_view(r.ui, stale, c), LNV_ERR_STALE_HANDLE);
        /* 3. Non-ScrollArea node -> INVALID_ARGUMENT */
        LNV_CHECK_EQ_INT(lnv_scroll_area_push_view(r.ui, panel, c), LNV_ERR_INVALID_ARGUMENT);
        /* 4. Wrong thread -> WRONG_THREAD */
        arg.ui = r.ui;
        arg.node = sa;
        arg.canvas = c;
        arg.res = LNV_OK;
        LNV_CHECK_OK(lnv_thread_create(lnv_default_allocator(), ef_wrong_thread_fn, &arg, "ef_thr", &thr));
        lnv_thread_join(thr);
        LNV_CHECK_EQ_INT(arg.res, LNV_ERR_WRONG_THREAD);

        /* Canvas push/pop stack must still be 100% clean and empty! */
        LNV_CHECK_EQ_INT(lnv_canvas_error(c), LNV_OK);
        LNV_CHECK_OK(lnv_render2d_end(r.r2d, c, NULL));
        LNV_CHECK_OK(lnv_gpu_end_frame(r.dev));
        LNV_CHECK_OK(lnv_gpu_wait_idle(r.dev));
    }

    lnv_node_destroy(r.ui, panel);
    ef_close(&r);
}

/* ==== 8. Zero widths = identical commands, layers, allocations, and pixels ==================== */

static void test_zero_width_identical(void)
{
    static EfRig r;
    static unsigned char px_plain[EF_W * EF_H * 4u];
    LnvNode sv, content;
    LnvRender2DStats st_plain;
    uint64_t a_plain = 0u, a_zero = 0u, a_fits = 0u;
    if (!ef_open(&r, true, false)) return;

    LNV_CHECK_OK(lnv_node_create(r.ui, LNV_WIDGET_SCROLL_VIEW, &sv));
    LNV_CHECK_OK(lnv_node_append(r.ui, r.page, sv));
    ef_place(r.ui, sv, 10.0f, 10.0f, 100.0f, 80.0f);
    ef_set_bg(r.ui, sv, EF_BG);
    LNV_CHECK_OK(lnv_node_create(r.ui, LNV_WIDGET_PANEL, &content));
    LNV_CHECK_OK(lnv_node_set_length(r.ui, content, LNV_PROP_WIDTH, lnv_length_dp(100.0f)));
    LNV_CHECK_OK(lnv_node_set_length(r.ui, content, LNV_PROP_HEIGHT, lnv_length_dp(200.0f)));
    ef_set_bg(r.ui, content, EF_FG);
    LNV_CHECK_OK(lnv_node_append(r.ui, sv, content));
    ef_set_scroll(r.ui, sv, 0.0f, 40.0f);

    /* Warm up steady-state caches. */
    ef_render(&r);
    ef_draw_impl(&r, false, lnv_rect(0.0f, 0.0f, 0.0f, 0.0f), &a_plain);
    st_plain = r.st;
    memcpy(px_plain, r.px, sizeof(px_plain));

    /* Explicit edgeFade = 0: identical stats, allocs, and pixels. */
    LNV_CHECK_OK(lnv_node_set_float(r.ui, sv, LNV_PROP_EDGE_FADE, 0.0f));
    ef_draw_impl(&r, false, lnv_rect(0.0f, 0.0f, 0.0f, 0.0f), &a_zero);
    LNV_CHECK_EQ_U64(r.st.layers, st_plain.layers);
    LNV_CHECK_EQ_U64(r.st.batches, st_plain.batches);
    LNV_CHECK_EQ_U64(r.st.instances, st_plain.instances);
    LNV_CHECK_EQ_U64(r.st.path_triangles, st_plain.path_triangles);
    LNV_CHECK_EQ_U64(r.st.filter_passes, st_plain.filter_passes);
    LNV_CHECK_EQ_U64(a_zero, a_plain);
    LNV_CHECK_EQ_INT(memcmp(r.px, px_plain, sizeof(px_plain)), 0);

    /* Content fits with edgeFade = 24 -> computed widths all 0 -> identical to edgeFade = 0! */
    LNV_CHECK_OK(lnv_node_set_length(r.ui, content, LNV_PROP_HEIGHT, lnv_length_dp(60.0f)));
    LNV_CHECK_OK(lnv_node_set_float(r.ui, sv, LNV_PROP_EDGE_FADE, 0.0f));
    ef_render(&r);
    ef_draw_impl(&r, false, lnv_rect(0.0f, 0.0f, 0.0f, 0.0f), &a_plain);
    st_plain = r.st;
    memcpy(px_plain, r.px, sizeof(px_plain));

    LNV_CHECK_OK(lnv_node_set_float(r.ui, sv, LNV_PROP_EDGE_FADE, 24.0f));
    ef_draw_impl(&r, false, lnv_rect(0.0f, 0.0f, 0.0f, 0.0f), &a_fits);
    LNV_CHECK_EQ_U64(r.st.layers, 0u);
    LNV_CHECK_EQ_U64(r.st.batches, st_plain.batches);
    LNV_CHECK_EQ_U64(r.st.instances, st_plain.instances);
    LNV_CHECK_EQ_U64(a_fits, a_plain);
    LNV_CHECK_EQ_INT(memcmp(r.px, px_plain, sizeof(px_plain)), 0);

    /* Remaining 5 scroll widgets with edgeFade = 24 when content fits -> 0 layers, identical pixels & stats! */
    lnv_node_destroy(r.ui, sv);
    {
        EfListModel lm;
        EfTreeModel tm;
        LnvListViewDelegate ldel = lnv_list_view_delegate_default();
        LnvTreeViewDelegate tdel = lnv_tree_view_delegate_default();
        LnvTableCellDelegate bdel = lnv_table_cell_delegate_default();
        LnvTableColumnDesc col = lnv_table_column_desc_default();
        LnvWidgetClassId area_cid = ef_register_area(r.ui);
        LnvNode lv, tv, tb, ta, sa;
        void *raw_st = NULL;
        EfAreaState *as = NULL;
        lm.base.vtbl = &g_ef_lm_vtbl; lm.count = 2u;
        tm.base.vtbl = &g_ef_tm_vtbl; tm.count = 2u;
        ldel.create_item = ef_lv_create; ldel.bind_item = ef_lv_bind; ldel.user = NULL;
        tdel.create_item = ef_lv_create; tdel.bind_item = ef_tv_bind;
        bdel.create_cell = ef_tb_create; bdel.bind_cell = ef_tb_bind;
        col.column_id = 1u; col.title_utf8 = "A"; col.width_dip = 60.0f;

        LNV_CHECK_OK(lnv_node_create(r.ui, LNV_WIDGET_LIST_VIEW, &lv));
        LNV_CHECK_OK(lnv_node_append(r.ui, r.page, lv));
        ef_place(r.ui, lv, 4.0f, 4.0f, 80.0f, 60.0f);
        LNV_CHECK_OK(lnv_node_set_float(r.ui, lv, LNV_PROP_ITEM_EXTENT, 20.0f));
        LNV_CHECK_OK(lnv_list_view_set_delegate(r.ui, lv, &ldel));
        LNV_CHECK_OK(lnv_list_view_set_model(r.ui, lv, &lm.base));

        LNV_CHECK_OK(lnv_node_create(r.ui, LNV_WIDGET_TREE_VIEW, &tv));
        LNV_CHECK_OK(lnv_node_append(r.ui, r.page, tv));
        ef_place(r.ui, tv, 92.0f, 4.0f, 80.0f, 60.0f);
        LNV_CHECK_OK(lnv_node_set_float(r.ui, tv, LNV_PROP_ITEM_EXTENT, 20.0f));
        LNV_CHECK_OK(lnv_tree_view_set_delegate(r.ui, tv, &tdel));
        LNV_CHECK_OK(lnv_tree_view_set_model(r.ui, tv, &tm.base));

        LNV_CHECK_OK(lnv_node_create(r.ui, LNV_WIDGET_TABLE_VIEW, &tb));
        LNV_CHECK_OK(lnv_node_append(r.ui, r.page, tb));
        ef_place(r.ui, tb, 4.0f, 70.0f, 80.0f, 68.0f);
        LNV_CHECK_OK(lnv_node_set_float(r.ui, tb, LNV_PROP_ROW_HEIGHT, 16.0f));
        LNV_CHECK_OK(lnv_node_set_float(r.ui, tb, LNV_PROP_HEADER_HEIGHT, 20.0f));
        LNV_CHECK_OK(lnv_table_view_set_columns(r.ui, tb, &col, 1u));
        LNV_CHECK_OK(lnv_table_view_set_delegate(r.ui, tb, &bdel));
        LNV_CHECK_OK(lnv_table_view_set_model(r.ui, tb, &lm.base));

        LNV_CHECK_OK(lnv_node_create(r.ui, LNV_WIDGET_TEXT_AREA, &ta));
        LNV_CHECK_OK(lnv_node_append(r.ui, r.page, ta));
        ef_place(r.ui, ta, 92.0f, 70.0f, 44.0f, 68.0f);
        LNV_CHECK_OK(lnv_text_area_set_text(r.ui, ta, "Ok", 2u));

        LNV_CHECK_OK(lnv_node_create(r.ui, area_cid, &sa));
        LNV_CHECK_OK(lnv_node_append(r.ui, r.page, sa));
        ef_place(r.ui, sa, 142.0f, 70.0f, 44.0f, 68.0f);
        LNV_CHECK_OK(lnv_node_widget_state(r.ui, sa, area_cid, &raw_st));
        as = (EfAreaState *)raw_st;
        as->content_w = 20.0; as->content_h = 20.0; as->fill = EF_FG; as->use_push_view = true;

        ef_render(&r);
        ef_draw_impl(&r, false, lnv_rect(0.0f, 0.0f, 0.0f, 0.0f), &a_plain);
        st_plain = r.st;
        memcpy(px_plain, r.px, sizeof(px_plain));

        LNV_CHECK_OK(lnv_node_set_float(r.ui, lv, LNV_PROP_EDGE_FADE, 24.0f));
        LNV_CHECK_OK(lnv_node_set_float(r.ui, tv, LNV_PROP_EDGE_FADE, 24.0f));
        LNV_CHECK_OK(lnv_node_set_float(r.ui, tb, LNV_PROP_EDGE_FADE, 24.0f));
        LNV_CHECK_OK(lnv_node_set_float(r.ui, ta, LNV_PROP_EDGE_FADE, 24.0f));
        LNV_CHECK_OK(lnv_node_set_float(r.ui, sa, LNV_PROP_EDGE_FADE, 24.0f));
        ef_draw_impl(&r, false, lnv_rect(0.0f, 0.0f, 0.0f, 0.0f), &a_fits);
        LNV_CHECK_EQ_U64(r.st.layers, 0u);
        LNV_CHECK_EQ_U64(r.st.batches, st_plain.batches);
        LNV_CHECK_EQ_U64(r.st.instances, st_plain.instances);
        LNV_CHECK_EQ_U64(a_fits, a_plain);
        LNV_CHECK_EQ_INT(memcmp(r.px, px_plain, sizeof(px_plain)), 0);

        LNV_CHECK_OK(lnv_list_view_set_model(r.ui, lv, NULL));
        LNV_CHECK_OK(lnv_tree_view_set_model(r.ui, tv, NULL));
        LNV_CHECK_OK(lnv_table_view_set_model(r.ui, tb, NULL));
    }

    ef_close(&r);
}

/* ==== 9. Partial redraw matches full redraw pixel-for-pixel =================================== */

static void test_partial_redraw(void)
{
    static EfRig r;
    static unsigned char full_px[EF_W * EF_H * 4u];
    LnvNode sv, col, child;
    if (!ef_open(&r, true, false)) return;

    LNV_CHECK_OK(lnv_node_create(r.ui, LNV_WIDGET_SCROLL_VIEW, &sv));
    LNV_CHECK_OK(lnv_node_append(r.ui, r.page, sv));
    ef_place(r.ui, sv, 20.0f, 20.0f, 120.0f, 100.0f);
    ef_set_bg(r.ui, sv, EF_BG);
    LNV_CHECK_OK(lnv_node_set_enum(r.ui, sv, LNV_PROP_SCROLL_BAR_STYLE, LNV_PROP_SCROLL_BAR_STYLE_CLASSIC));
    LNV_CHECK_OK(lnv_node_set_float(r.ui, sv, LNV_PROP_EDGE_FADE, 24.0f));

    LNV_CHECK_OK(lnv_node_create(r.ui, LNV_WIDGET_ABSOLUTE, &col));
    LNV_CHECK_OK(lnv_node_set_length(r.ui, col, LNV_PROP_WIDTH, lnv_length_dp(120.0f)));
    LNV_CHECK_OK(lnv_node_set_length(r.ui, col, LNV_PROP_HEIGHT, lnv_length_dp(240.0f)));
    ef_set_bg(r.ui, col, EF_FG);
    LNV_CHECK_OK(lnv_node_append(r.ui, sv, col));

    LNV_CHECK_OK(lnv_node_create(r.ui, LNV_WIDGET_PANEL, &child));
    ef_place(r.ui, child, 20.0f, 36.0f, 60.0f, 30.0f);
    ef_set_bg(r.ui, child, EF_WHITE);
    LNV_CHECK_OK(lnv_node_append(r.ui, col, child));

    /* Case A: child inside faded top strip changes color; partial redraw overlaps faded edge. */
    ef_set_scroll(r.ui, sv, 0.0f, 40.0f);
    ef_render(&r);
    ef_set_bg(r.ui, child, lnv_color8(40u, 220u, 120u, 255u));
    /* Dirty rect covers the child at window (40, 16..46) intersected with ScrollView top strip! */
    ef_render_partial(&r, lnv_rect(35.0f, 20.0f, 70.0f, 32.0f));
    memcpy(full_px, r.px, sizeof(full_px));
    ef_render(&r);
    LNV_CHECK_EQ_INT(memcmp(full_px, r.px, sizeof(full_px)), 0);

    /* Case B: scroll from 0 (top unfaded!) to 24 (top faded!), redraw in two clipped strips -> no stale brightness! */
    ef_set_scroll(r.ui, sv, 0.0f, 0.0f);
    ef_render(&r);
    ef_set_scroll(r.ui, sv, 0.0f, 24.0f);
    ef_render_partial(&r, lnv_rect(20.0f, 20.0f, 120.0f, 30.0f));
    ef_render_partial(&r, lnv_rect(20.0f, 50.0f, 120.0f, 70.0f));
    memcpy(full_px, r.px, sizeof(full_px));
    ef_render(&r);
    LNV_CHECK_EQ_INT(memcmp(full_px, r.px, sizeof(full_px)), 0);

    ef_close(&r);
}

/* ==== 10. Hit-testing & accessibility unchanged while fading ================================== */

static void test_hit_and_a11y(void)
{
    EfRig r;
    EfListModel lm;
    LnvListViewDelegate del = lnv_list_view_delegate_default();
    LnvNode lv;
    LnvNode hit0_top, hit0_mid, hit1_top, hit1_mid;
    LnvSemanticInfo info0, info1;
    LnvNode ch0[16], ch1[16];
    uint32_t cnt0 = 0u, cnt1 = 0u;
    LNV_REQUIRE(ef_open(&r, false, false));

    lm.base.vtbl = &g_ef_lm_vtbl;
    lm.count = 20u;
    del.create_item = ef_lv_create;
    del.bind_item = ef_lv_bind;
    del.user = NULL;

    LNV_CHECK_OK(lnv_node_create(r.ui, LNV_WIDGET_LIST_VIEW, &lv));
    LNV_CHECK_OK(lnv_node_append(r.ui, r.page, lv));
    ef_place(r.ui, lv, 10.0f, 10.0f, 120.0f, 100.0f);
    LNV_CHECK_OK(lnv_node_set_float(r.ui, lv, LNV_PROP_ITEM_EXTENT, 20.0f));
    LNV_CHECK_OK(lnv_list_view_set_delegate(r.ui, lv, &del));
    LNV_CHECK_OK(lnv_list_view_set_model(r.ui, lv, &lm.base));
    ef_set_scroll(r.ui, lv, 0.0f, 60.0f);
    ef_step(&r, EF_FRAME_NS);

    hit0_top = lnv_ui_hit_test(r.ui, lnv_vec2(40.0f, 16.0f));
    hit0_mid = lnv_ui_hit_test(r.ui, lnv_vec2(40.0f, 60.0f));
    memset(&info0, 0, sizeof(info0));
    info0.size = (uint32_t)sizeof(info0);
    LNV_CHECK_OK(lnv_ui_semantic_info(r.ui, lnv_semantic_id_node(lv), &info0));
    cnt0 = lnv_ui_semantic_children(r.ui, lv, ch0, 16u);

    LNV_CHECK_OK(lnv_node_set_float(r.ui, lv, LNV_PROP_EDGE_FADE, 24.0f));
    ef_step(&r, EF_FRAME_NS);

    hit1_top = lnv_ui_hit_test(r.ui, lnv_vec2(40.0f, 16.0f));
    hit1_mid = lnv_ui_hit_test(r.ui, lnv_vec2(40.0f, 60.0f));
    memset(&info1, 0, sizeof(info1));
    info1.size = (uint32_t)sizeof(info1);
    LNV_CHECK_OK(lnv_ui_semantic_info(r.ui, lnv_semantic_id_node(lv), &info1));
    cnt1 = lnv_ui_semantic_children(r.ui, lv, ch1, 16u);

    LNV_CHECK(lnv_node_eq(hit0_top, hit1_top));
    LNV_CHECK(lnv_node_eq(hit0_mid, hit1_mid));
    LNV_CHECK_EQ_INT(info0.base.role, info1.base.role);
    LNV_CHECK_EQ_INT(info0.row_count, info1.row_count);
    LNV_CHECK_EQ_INT(cnt0, cnt1);
    LNV_CHECK(cnt0 > 0u);
    LNV_CHECK_EQ_INT(memcmp(ch0, ch1, (size_t)cnt0 * sizeof(LnvNode)), 0);

    LNV_CHECK_OK(lnv_list_view_set_model(r.ui, lv, NULL));
    ef_close(&r);
}

/* ==== 11. Padding, a `draw` of one's own, and the border ====================================== */

enum { EF_LIST = 0, EF_TREE, EF_TABLE, EF_ROWS };

static const LnvColor8 EF_THIN = {60u, 200u, 120u, 90u};

static void ef_own_draw(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    LnvPaint p = lnv_paint_solid(EF_BDR);
    LNV_UNUSED(self);
    lnv_canvas_fill_rect(canvas, bounds, &p);
}

static LnvWidgetClassId ef_register_own_draw(LnvUi *ui, const char *base)
{
    LnvWidgetCallbacks cb = lnv_widget_callbacks_init();
    LnvWidgetClassDesc d = lnv_widget_class_desc_default();
    LnvWidgetClassId id = 0u;
    cb.draw = ef_own_draw;
    d.name = "EfOwnDraw";
    d.base = base;
    d.focusable = true;
    d.semantic_role = LNV_ROLE_LIST;
    d.callbacks = &cb;
    d.flags = LNV_WIDGET_CLASS_EXTENDS_BASE;
    LNV_CHECK_OK(lnv_ui_register_widget(ui, &d, &id));
    return id;
}

static void ef_rows_tree_bind(LnvUi *ui, LnvNode item, const LnvTreeModel *m, uint64_t nid, uint32_t depth, bool exp, bool has_c, void *u)
{
    ef_tv_bind(ui, item, m, nid, depth, exp, has_c, u);
    ef_set_bg(ui, item, *(const LnvColor8 *)u);
}

static void ef_rows_cell_bind(LnvUi *ui, LnvNode cell, const LnvListModel *m, uint32_t row, uint32_t col_id, void *u)
{
    ef_tb_bind(ui, cell, m, row, col_id, u);
    ef_set_bg(ui, cell, *(const LnvColor8 *)u);
}

/* 40 rows of 20 DIP, each full of `color`, in a box of 140 x 120 at (20, 12), with row 4 selected. */
static LnvNode ef_rows_make(EfRig *r, int kind, LnvWidgetClassId cls, const LnvColor8 *color)
{
    static EfListModel lm;
    static EfTreeModel tm;
    const uint32_t row = 4u;
    LnvNode n = {0u};
    lm.base.vtbl = &g_ef_lm_vtbl;
    lm.count = 40u;
    tm.base.vtbl = &g_ef_tm_vtbl;
    tm.count = 40u;
    LNV_CHECK_OK(lnv_node_create(r->ui, cls, &n));
    LNV_CHECK_OK(lnv_node_append(r->ui, r->page, n));
    ef_place(r->ui, n, 20.0f, 12.0f, 140.0f, 120.0f);
    LNV_CHECK_OK(lnv_node_set_float(r->ui, n, kind == EF_TABLE ? LNV_PROP_ROW_HEIGHT : LNV_PROP_ITEM_EXTENT, 20.0f));
    if (kind == EF_LIST) {
        LnvListViewDelegate d = lnv_list_view_delegate_default();
        d.create_item = ef_lv_create;
        d.bind_item = ef_lv_bind;
        d.user = (void *)(uintptr_t)color;
        LNV_CHECK_OK(lnv_list_view_set_delegate(r->ui, n, &d));
        LNV_CHECK_OK(lnv_list_view_set_model(r->ui, n, &lm.base));
        LNV_CHECK_OK(lnv_list_view_set_selection(r->ui, n, &row, 1u));
    } else if (kind == EF_TREE) {
        LnvTreeViewDelegate d = lnv_tree_view_delegate_default();
        d.create_item = ef_lv_create;
        d.bind_item = ef_rows_tree_bind;
        d.user = (void *)(uintptr_t)color;
        LNV_CHECK_OK(lnv_tree_view_set_delegate(r->ui, n, &d));
        LNV_CHECK_OK(lnv_tree_view_set_model(r->ui, n, &tm.base));
        LNV_CHECK_OK(lnv_tree_view_select_node(r->ui, n, (uint64_t)row + 1u, true));
    } else {
        LnvTableCellDelegate d = lnv_table_cell_delegate_default();
        LnvTableColumnDesc col = lnv_table_column_desc_default();
        col.column_id = 1u;
        col.title_utf8 = "A";
        col.width_dip = 400.0f;
        d.create_cell = ef_tb_create;
        d.bind_cell = ef_rows_cell_bind;
        d.user = (void *)(uintptr_t)color;
        LNV_CHECK_OK(lnv_node_set_float(r->ui, n, LNV_PROP_HEADER_HEIGHT, 20.0f));
        LNV_CHECK_OK(lnv_table_view_set_columns(r->ui, n, &col, 1u));
        LNV_CHECK_OK(lnv_table_view_set_delegate(r->ui, n, &d));
        LNV_CHECK_OK(lnv_table_view_set_model(r->ui, n, &lm.base));
        LNV_CHECK_OK(lnv_table_view_set_selected_row(r->ui, n, row, true));
    }
    return n;
}

static void ef_rows_drop(EfRig *r, int kind, LnvNode n)
{
    if (kind == EF_LIST) LNV_CHECK_OK(lnv_list_view_set_model(r->ui, n, NULL));
    else if (kind == EF_TREE) LNV_CHECK_OK(lnv_tree_view_set_model(r->ui, n, NULL));
    else LNV_CHECK_OK(lnv_table_view_set_model(r->ui, n, NULL));
}

static const char *const g_ef_rows_name[EF_ROWS] = {"ListView", "TreeView", "TableView"};
static const LnvWidgetClassId g_ef_rows_class[EF_ROWS] = {LNV_WIDGET_LIST_VIEW, LNV_WIDGET_TREE_VIEW, LNV_WIDGET_TABLE_VIEW};

/* The rows run through the padding up to the border, and fade there: not where the padding begins. */
static void test_padding(void)
{
    static EfRig r;
    static unsigned char plain[EF_W * EF_H * 4u];
    int kind;
    for (kind = 0; kind < EF_TABLE; ++kind) {
        const LnvColor8 bg = kind == EF_LIST ? EF_BG : lnv_color8(0xFAu, 0xFBu, 0xFCu, 255u);
        LnvValue pad = lnv_value_thickness(lnv_thickness_all(14.0f));
        const int border = kind == EF_LIST ? 1 : 0;   /* that of a TreeView is only drawn, above the rows */
        LnvNode n;
        int y;
        if (!ef_open(&r, true, false)) return;
        n = ef_rows_make(&r, kind, g_ef_rows_class[kind], &EF_FG);
        if (kind == EF_LIST) ef_set_bg(r.ui, n, EF_BG);
        LNV_CHECK_OK(lnv_node_set(r.ui, n, LNV_PROP_PADDING, &pad));
        ef_step(&r, EF_FRAME_NS);
        ef_set_scroll(r.ui, n, 0.0f, 250.0f);
        ef_render(&r);
        memcpy(plain, r.px, sizeof(plain));
        LNV_CHECK_OK(lnv_node_set_float(r.ui, n, LNV_PROP_EDGE_FADE, 20.0f));
        ef_render(&r);
        for (y = 2; y < 30; ++y) {
            const unsigned char *p = ef_at(plain, 90, 12 + y);
            if (p[0] != EF_FG.r || p[1] != EF_FG.g || p[2] != EF_FG.b) continue;   /* the line between two rows */
            ef_check_ratio(r.px, plain, bg, 90, 12 + y, fmin(1.0, ((double)(y - border) + 0.5) / 20.0), 4, g_ef_rows_name[kind]);
        }
        LNV_CHECK_EQ_INT(ef_at(plain, 90, 12 + 6)[0], EF_FG.r);   /* there is a row in the padding */
        ef_rows_drop(&r, kind, n);
        ef_close(&r);
    }
}

/* A class with its own `draw` has nothing of what its base class draws: no selection, stripes, border or focus. */
static void test_own_draw(void)
{
    static EfRig r;
    int kind, fade, x;
    for (kind = 0; kind < EF_ROWS; ++kind) {
        for (fade = 0; fade < 2; ++fade) {
            const int first = kind == EF_TABLE ? 12 + 20 : 12;   /* of the rows */
            const unsigned char *a;
            LnvNode n;
            int row;
            if (!ef_open(&r, true, true)) return;
            n = ef_rows_make(&r, kind, ef_register_own_draw(r.ui, g_ef_rows_name[kind]), &EF_THIN);
            LNV_CHECK_OK(lnv_node_focus(r.ui, n, LNV_FOCUS_TAB));
            if (fade) LNV_CHECK_OK(lnv_node_set_float(r.ui, n, LNV_PROP_EDGE_FADE, 6.0f));
            ef_set_scroll(r.ui, n, 0.0f, 40.0f);   /* row 4 is the third that is seen */
            ef_render(&r);
            /* Through what is on them the rows look alike, the selected one as well. */
            a = ef_at(r.px, 90, first + 20 + 7);
            for (row = 2; row < 4; ++row) LNV_CHECK_EQ_INT(memcmp(ef_at(r.px, 90, first + row * 20 + 7), a, 4u), 0);
            LNV_CHECK(abs((int)a[0] - (60 * 90 + (int)EF_BDR.r * 165) / 255) <= 2);
            /* The header is that of the class too. */
            for (x = 21; kind == EF_TABLE && x < 159; ++x) LNV_CHECK_EQ_INT(ef_at(r.px, x, 12)[0], EF_BDR.r);
            ef_rows_drop(&r, kind, n);
            ef_close(&r);
        }
    }
}

/* The border of TreeView and TableView is above the rows, with and without a fade. */
static void test_border_over_rows(void)
{
    static EfRig r;
    int kind, fade;
    for (kind = EF_TREE; kind < EF_ROWS; ++kind) {
        for (fade = 0; fade < 2; ++fade) {
            LnvNode n;
            LnvColor8 border;
            LnvValue v;
            int y;
            if (!ef_open(&r, true, true)) return;
            n = ef_rows_make(&r, kind, g_ef_rows_class[kind], &EF_FG);
            if (fade) LNV_CHECK_OK(lnv_node_set_float(r.ui, n, LNV_PROP_EDGE_FADE, 20.0f));
            ef_set_scroll(r.ui, n, 30.0f, 250.0f);
            ef_render(&r);
            LNV_CHECK_OK(lnv_node_theme_token(r.ui, n, "color.border", &v));
            border = v.type == LNV_VALUE_COLOR ? v.u.color : v.u.brush.color;
            for (y = 40; y < 120; ++y) {
                const unsigned char *p = ef_at(r.px, 20, y);
                LNV_CHECK(abs((int)p[0] - (int)border.r) <= 1 && abs((int)p[1] - (int)border.g) <= 1 && abs((int)p[2] - (int)border.b) <= 1);
            }
            ef_rows_drop(&r, kind, n);
            ef_close(&r);
        }
    }
}

LNV_TEST_SUITE(ui_edge_fade) = {
    {"ui.edge_fade.property_and_errors", test_property_and_errors},
    {"ui.edge_fade.scroll_view", test_scroll_view},
    {"ui.edge_fade.list_view", test_list_view},
    {"ui.edge_fade.tree_view", test_tree_view},
    {"ui.edge_fade.table_view", test_table_view},
    {"ui.edge_fade.text_area", test_text_area},
    {"ui.edge_fade.scroll_area_and_api", test_scroll_area_and_api},
    {"ui.edge_fade.zero_width_identical", test_zero_width_identical},
    {"ui.edge_fade.partial_redraw", test_partial_redraw},
    {"ui.edge_fade.hit_and_a11y", test_hit_and_a11y},
    {"ui.edge_fade.padding", test_padding},
    {"ui.edge_fade.own_draw", test_own_draw},
    {"ui.edge_fade.border_over_rows", test_border_over_rows},
};
LNV_TEST_SUITE_COUNT(ui_edge_fade);
