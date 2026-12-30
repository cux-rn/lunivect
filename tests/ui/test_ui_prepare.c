/*
 * Lunivect UI tests - `prepare` of LnvWidgetCallbacks (T6-VAL-01, RFC-0024 section 5.3).
 * SPDX-License-Identifier: MIT
 *
 * A widget that renders into its own texture before the UI is drawn, and lets go of it when nobody has looked for a while.
 */
#include "ui_internal.h"
#include "ui_gpu.h"
#include "lnv_test.h"
#include "lunivect/core/memory.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

enum { PR_W = 200, PR_H = 100, PR_PITCH = 1024 };
#define PR_SEC (1000LL * LNV_NS_PER_MS)

typedef struct PrState_ {
    LnvGpuTexture tex;
    uint32_t w, h;
    uint32_t seen, left;         /* calls with and without `in_view` */
    uint32_t drawn;
    LnvWidgetPrepare last;
} PrState_;

typedef struct PrFx_ {
    LnvTrackingAllocator track;
    LnvContext *ctx;
    LnvGpuDevice *dev;
    LnvRender2D *r2d;
    LnvUi *ui;
    LnvGpuTexture tex;
    LnvGpuBuffer rb;
    uint8_t *px;
    int64_t now_ns;
    LnvNode page;
    LnvWidgetClassId cls;
} PrFx_;

static bool pr_again;            /* the next `prepare` asks for another frame */
static LnvResult pr_change;      /* what lnv_node_set said in there */
static uint32_t pr_live;         /* textures */

static LnvValue pr_len(float dip) { LnvValue v; memset(&v, 0, sizeof(v)); v.type = LNV_VALUE_LENGTH; v.u.length.value = dip; v.u.length.unit = LNV_UNIT_DP; return v; }
static LnvValue pr_enum(uint32_t e) { LnvValue v; memset(&v, 0, sizeof(v)); v.type = LNV_VALUE_ENUM; v.u.bits = e; return v; }

static void pr_let_go(LnvGpuDevice *dev, PrState_ *st)
{
    if (st->tex.id == 0u) return;
    lnv_gpu_texture_destroy(dev, st->tex);
    st->tex.id = 0u;
    --pr_live;
}

static void pr_fini(const LnvWidgetSelf *self)
{
    pr_let_go(lnv_r2d_device_(self->ui->render2d), (PrState_ *)self->state);
}

/* Red, in a command buffer of its own. */
static void pr_prepare(const LnvWidgetSelf *self, const LnvWidgetPrepare *info)
{
    PrState_ *st = (PrState_ *)self->state;
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuColorAttachment ca;
    LnvGpuRenderPassDesc rp;
    st->last = *info;
    if (!info->in_view) {
        ++st->left;
        pr_let_go(info->device, st);
        return;
    }
    ++st->seen;
    {
        const LnvValue v = pr_len(3.0f);
        pr_change = lnv_node_set(self->ui, self->node, LNV_PROP_WIDTH, &v);
    }
    if (pr_again) {
        pr_again = false;
        lnv_node_invalidate_render(self->ui, self->node);
    }
    if (st->tex.id == 0u) {
        LnvGpuTextureDesc td;
        memset(&td, 0, sizeof(td));
        td.size = (uint32_t)sizeof(td);
        td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
        td.width = st->w = (uint32_t)lroundf(info->bounds.w * info->content_scale);
        td.height = st->h = (uint32_t)lroundf(info->bounds.h * info->content_scale);
        td.mip_levels = td.sample_count = 1u;
        td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_SAMPLED;
        if (lnv_gpu_texture_create(info->device, &td, NULL, &st->tex) != LNV_OK) return;
        ++pr_live;
    }
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(info->device, &cmd) == LNV_OK);
    memset(&ca, 0, sizeof(ca));
    ca.texture = st->tex;
    ca.load = LNV_GPU_LOAD_CLEAR;
    ca.store = LNV_GPU_STORE_STORE;
    ca.clear[0] = ca.clear[3] = 1.0f;
    memset(&rp, 0, sizeof(rp));
    rp.size = (uint32_t)sizeof(rp);
    rp.color = &ca;
    rp.color_count = 1u;
    lnv_gpu_cmd_begin_render_pass(cmd, &rp);
    lnv_gpu_cmd_end_render_pass(cmd);
    LNV_CHECK_OK(lnv_gpu_submit(info->device, cmd));
}

static void pr_draw_cb(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    PrState_ *st = (PrState_ *)self->state;
    ++st->drawn;
    if (st->tex.id != 0u) lnv_canvas_draw_texture(canvas, st->tex, NULL, bounds, lnv_color8(255u, 255u, 255u, 255u), LNV_CANVAS_SAMPLING_LINEAR);
}

static PrState_ *pr_state(const PrFx_ *f, LnvNode n) { return (PrState_ *)lnv_ui_get_node_(f->ui, n)->widget_state; }
static void pr_set(PrFx_ *f, LnvNode n, LnvPropId id, LnvValue v) { LNV_CHECK_OK(lnv_node_set(f->ui, n, id, &v)); }

static LnvNode pr_add(PrFx_ *f, LnvNode parent, LnvWidgetClassId cls, LnvRect at)
{
    LnvNode n = {0u};
    LNV_CHECK_OK(lnv_node_create(f->ui, cls, &n));
    if (at.w > 0.0f) pr_set(f, n, LNV_PROP_WIDTH, pr_len(at.w));
    if (at.h > 0.0f) pr_set(f, n, LNV_PROP_HEIGHT, pr_len(at.h));
    if (parent.id == 0u) return n;
    LNV_CHECK_OK(lnv_node_append(f->ui, parent, n));
    if (parent.id == f->page.id) {
        pr_set(f, n, LNV_PROP_ABSOLUTE_LEFT, pr_len(at.x));
        pr_set(f, n, LNV_PROP_ABSOLUTE_TOP, pr_len(at.y));
    }
    return n;
}

static bool pr_open(PrFx_ *f)
{
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvContextDesc xd = lnv_context_desc_default();
    LnvWidgetClassDesc cd = lnv_widget_class_desc_default();
    static LnvWidgetCallbacks cb;
    LnvGpuDeviceDesc dd = ui_test_gpu_desc();
    LnvGpuTextureDesc td;
    LnvGpuBufferDesc bd;
    memset(f, 0, sizeof(*f));
    pr_live = 0u;
    pr_again = false;
    f->now_ns = PR_SEC;
    LNV_CHECK_OK(lnv_tracking_allocator_init(&f->track, NULL));
    xd.allocator = &f->track.iface;
    if (lnv_context_create(&xd, &f->ctx) != LNV_OK) return false;
    if (lnv_gpu_device_create(f->ctx, &dd, &f->dev) != LNV_OK || lnv_render2d_create(f->dev, NULL, &f->r2d) != LNV_OK) {
        return false; /* nothing here can draw */
    }
    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.width = PR_W;
    td.height = PR_H;
    td.mip_levels = td.sample_count = 1u;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = (uint64_t)PR_PITCH * PR_H;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    LNV_CHECK_OK(lnv_gpu_texture_create(f->dev, &td, NULL, &f->tex));
    LNV_CHECK_OK(lnv_gpu_buffer_create(f->dev, &bd, NULL, &f->rb));
    f->px = (uint8_t *)calloc(PR_PITCH, PR_H);
    ud.render2d = f->r2d;
    LNV_CHECK(f->px != NULL);
    LNV_CHECK_OK(lnv_ui_create(f->ctx, &ud, &f->ui));
    if (f->px == NULL || f->ui == NULL) return false;
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(f->ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC));
    cb = lnv_widget_callbacks_init();
    cb.fini = pr_fini;
    cb.draw = pr_draw_cb;
    cb.prepare = pr_prepare;
    cd.name = "Rendered";
    cd.callbacks = &cb;
    cd.state_size = sizeof(PrState_);
    LNV_CHECK_OK(lnv_ui_register_widget(f->ui, &cd, &f->cls));
    f->page = pr_add(f, lnv_ui_root(f->ui), LNV_WIDGET_ABSOLUTE, lnv_rect(0.0f, 0.0f, 0.0f, 0.0f));
    return true;
}

static void pr_close(PrFx_ *f)
{
    if (f->ui != NULL) lnv_ui_destroy(f->ui);
    LNV_CHECK_EQ_U64(pr_live, 0u);
    free(f->px);
    if (f->rb.id != 0u) lnv_gpu_buffer_destroy(f->dev, f->rb);
    if (f->tex.id != 0u) lnv_gpu_texture_destroy(f->dev, f->tex);
    if (f->r2d != NULL) lnv_render2d_destroy(f->r2d);
    if (f->dev != NULL) lnv_gpu_device_destroy(f->dev);
    if (f->ctx != NULL) lnv_context_destroy(f->ctx);
    lnv_tracking_allocator_destroy(&f->track);
}

/* One frame, `ms` after the last one; with `draw` the viewport is drawn too. */
static void pr_frame_of(PrFx_ *f, LnvViewportId viewport, int ms, bool draw)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    LnvRender2DTarget rt;
    LnvCanvas *canvas = NULL;
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuTextureRegion reg;
    f->now_ns += ms * LNV_NS_PER_MS;
    fi.width = (float)PR_W;
    fi.height = (float)PR_H;
    fi.time_ns = f->now_ns;
    LNV_CHECK_OK(lnv_ui_begin_frame(f->ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(f->ui));
    if (!draw) return;
    LNV_REQUIRE(lnv_gpu_begin_frame(f->dev, NULL) == LNV_OK);
    memset(&rt, 0, sizeof(rt));
    rt.size = (uint32_t)sizeof(rt);
    rt.texture = f->tex;
    rt.load = LNV_GPU_LOAD_CLEAR;
    rt.clear_color = lnv_color8(0u, 0u, 0u, 255u);
    rt.content_scale = 1.0f;
    LNV_REQUIRE(lnv_render2d_begin(f->r2d, &rt, &canvas) == LNV_OK);
    LNV_CHECK_OK(lnv_ui_draw_viewport(f->ui, viewport, canvas));
    LNV_CHECK_OK(lnv_render2d_end(f->r2d, canvas, NULL));
    memset(&reg, 0, sizeof(reg));
    reg.width = PR_W;
    reg.height = PR_H;
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f->dev, &cmd) == LNV_OK);
    lnv_gpu_cmd_copy_texture_to_buffer(cmd, f->tex, &reg, f->rb, 0u, PR_PITCH);
    LNV_REQUIRE(lnv_gpu_submit(f->dev, cmd) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_end_frame(f->dev) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_wait_idle(f->dev) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_buffer_read(f->dev, f->rb, 0u, f->px, (uint64_t)PR_PITCH * PR_H) == LNV_OK);
}

static void pr_frame(PrFx_ *f, int ms) { pr_frame_of(f, LNV_VIEWPORT_MAIN, ms, true); }

static bool pr_red_at(const PrFx_ *f, int x, int y)
{
    const uint8_t *p = f->px + (size_t)y * PR_PITCH + (size_t)x * 4u;
    return p[0] == 255u && p[1] == 0u && p[2] == 0u;
}

/* Whether there was a call with `in_view` in the frame that comes now. */
static bool pr_seen_now(PrFx_ *f, LnvNode n)
{
    const uint32_t before = pr_state(f, n)->seen;
    pr_frame(f, 16);
    LNV_CHECK(pr_state(f, n)->seen <= before + 1u);
    return pr_state(f, n)->seen != before;
}

/* What it renders is in the same frame. */
static void test_prepare_comes_first(void)
{
    PrFx_ f;
    LnvNode n;
    PrState_ *st;
    int64_t due = 0;
    if (!pr_open(&f)) { pr_close(&f); return; }
    n = pr_add(&f, f.page, f.cls, lnv_rect(20.0f, 10.0f, 60.0f, 40.0f));
    pr_frame(&f, 0);
    st = pr_state(&f, n);
    LNV_CHECK(pr_red_at(&f, 21, 11) && pr_red_at(&f, 78, 48));
    LNV_CHECK(!pr_red_at(&f, 18, 11) && !pr_red_at(&f, 82, 48));
    LNV_CHECK_EQ_U64(st->seen, 1u);
    LNV_CHECK_EQ_U64(st->drawn, 1u);
    LNV_CHECK_EQ_U64(st->last.size, sizeof(LnvWidgetPrepare));
    LNV_CHECK(st->last.device == f.dev && st->last.content_scale == 1.0f);
    LNV_CHECK(st->last.bounds.x == 0.0f && st->last.bounds.w == 60.0f && st->last.bounds.h == 40.0f);

    /* As in `draw` the UI only reads, and one can ask for another frame. */
    LNV_CHECK_EQ_INT(pr_change, LNV_ERR_PRECONDITION);
    LNV_CHECK(!lnv_ui_needs_frame(f.ui, &due));
    pr_again = true;
    pr_frame(&f, 16);
    LNV_CHECK(lnv_ui_needs_frame(f.ui, &due));
    pr_frame(&f, 16);
    LNV_CHECK(!lnv_ui_needs_frame(f.ui, &due));
    LNV_CHECK_EQ_U64(st->seen, 3u);
    pr_close(&f);
}

/* Only what can be seen, and two seconds later the end of it. */
static void test_prepare_out_of_view(void)
{
    PrFx_ f;
    LnvNode n, box, scroll, tall, inside;
    LnvValue v;
    int64_t due = 0;
    uint32_t left;
    if (!pr_open(&f)) { pr_close(&f); return; }
    n = pr_add(&f, f.page, f.cls, lnv_rect(0.0f, 0.0f, 50.0f, 50.0f));
    pr_set(&f, n, LNV_PROP_VISIBILITY, pr_enum(1u));
    pr_frame(&f, 0);
    LNV_CHECK_EQ_U64(pr_state(&f, n)->seen, 0u);
    pr_frame(&f, 5000);
    LNV_CHECK_EQ_U64(pr_state(&f, n)->left, 0u);          /* it has never had anything */
    pr_set(&f, n, LNV_PROP_VISIBILITY, pr_enum(0u));
    LNV_CHECK(pr_seen_now(&f, n));
    LNV_CHECK_EQ_U64(pr_live, 1u);

    /* Out of sight for a moment: nothing happens. For two seconds: one call, without another frame that somebody has asked for. */
    pr_set(&f, n, LNV_PROP_VISIBILITY, pr_enum(1u));
    LNV_CHECK(!pr_seen_now(&f, n));
    LNV_CHECK(!lnv_ui_needs_frame(f.ui, &due));
    LNV_CHECK_EQ_INT(due - f.now_ns, 2 * PR_SEC - 16 * LNV_NS_PER_MS);
    pr_frame(&f, 1900);
    LNV_CHECK_EQ_U64(pr_state(&f, n)->left, 0u);
    pr_set(&f, n, LNV_PROP_VISIBILITY, pr_enum(0u));
    LNV_CHECK(pr_seen_now(&f, n));
    pr_frame(&f, 1000);
    LNV_CHECK_EQ_U64(pr_state(&f, n)->left, 0u);
    pr_set(&f, n, LNV_PROP_VISIBILITY, pr_enum(1u));
    pr_frame(&f, 16);
    pr_frame_of(&f, LNV_VIEWPORT_MAIN, 1990, false);
    LNV_CHECK_EQ_U64(pr_state(&f, n)->left, 1u);
    LNV_CHECK_EQ_U64(pr_live, 0u);
    pr_frame(&f, 9000);
    LNV_CHECK_EQ_U64(pr_state(&f, n)->left, 1u);
    LNV_CHECK(!lnv_ui_needs_frame(f.ui, &due) && due == INT64_MAX);
    pr_set(&f, n, LNV_PROP_VISIBILITY, pr_enum(0u));
    LNV_CHECK(pr_seen_now(&f, n));
    LNV_CHECK(pr_red_at(&f, 10, 10));

    /* Next to the window, and back by a transform. */
    pr_set(&f, n, LNV_PROP_ABSOLUTE_LEFT, pr_len(210.0f));
    LNV_CHECK(!pr_seen_now(&f, n));
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_TRANSFORM;
    v.u.transform = lnv_mat3_translate(-15.0f, 0.0f);
    pr_set(&f, n, LNV_PROP_TRANSFORM, v);
    LNV_CHECK(pr_seen_now(&f, n));
    LNV_CHECK(pr_red_at(&f, 198, 20));

    /* In something hidden; in something that cuts it off, and in the same without that. */
    box = pr_add(&f, f.page, LNV_WIDGET_STACK, lnv_rect(0.0f, 0.0f, 40.0f, 40.0f));
    inside = pr_add(&f, box, f.cls, lnv_rect(0.0f, 0.0f, 30.0f, 30.0f));
    LNV_CHECK(pr_seen_now(&f, inside));
    pr_set(&f, box, LNV_PROP_VISIBILITY, pr_enum(1u));
    LNV_CHECK(!pr_seen_now(&f, inside));
    pr_set(&f, box, LNV_PROP_VISIBILITY, pr_enum(0u));
    v.u.transform = lnv_mat3_translate(60.0f, 0.0f);
    pr_set(&f, inside, LNV_PROP_TRANSFORM, v);
    LNV_CHECK(pr_seen_now(&f, inside));
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_BOOL;
    v.u.b = true;
    pr_set(&f, box, LNV_PROP_CLIP, v);
    LNV_CHECK(!pr_seen_now(&f, inside));

    /* Out of the tree. It is not destroyed: it can come back. */
    left = pr_state(&f, inside)->left;
    LNV_CHECK_OK(lnv_node_detach(f.ui, box));
    LNV_CHECK(!pr_seen_now(&f, inside));
    pr_frame(&f, 2100);
    LNV_CHECK_EQ_U64(pr_state(&f, inside)->left, left + 1u);
    lnv_node_destroy(f.ui, box);

    /* Scrolled away. */
    scroll = pr_add(&f, f.page, LNV_WIDGET_SCROLL_VIEW, lnv_rect(0.0f, 0.0f, 100.0f, 80.0f));
    tall = pr_add(&f, scroll, LNV_WIDGET_STACK, lnv_rect(0.0f, 0.0f, 0.0f, 0.0f));
    inside = pr_add(&f, tall, f.cls, lnv_rect(0.0f, 0.0f, 50.0f, 50.0f));
    (void)pr_add(&f, tall, LNV_WIDGET_STACK, lnv_rect(0.0f, 0.0f, 50.0f, 900.0f));
    LNV_CHECK(pr_seen_now(&f, inside));
    LNV_CHECK_OK(lnv_scroll_view_scroll_to(f.ui, scroll, lnv_vec2(0.0f, 45.0f), false));
    LNV_CHECK(pr_seen_now(&f, inside));
    LNV_CHECK_OK(lnv_scroll_view_scroll_to(f.ui, scroll, lnv_vec2(0.0f, 60.0f), false));
    LNV_CHECK(!pr_seen_now(&f, inside));
    LNV_CHECK_OK(lnv_scroll_view_scroll_to(f.ui, scroll, lnv_vec2(0.0f, 0.0f), false));
    LNV_CHECK(pr_seen_now(&f, inside));

    /* In a popup. */
    {
        LnvPopupDesc pd = lnv_popup_desc_default();
        pd.content = pr_add(&f, f.page, LNV_WIDGET_STACK, lnv_rect(0.0f, 0.0f, 60.0f, 60.0f));
        LNV_CHECK_OK(lnv_node_detach(f.ui, pd.content));
        inside = pr_add(&f, pd.content, f.cls, lnv_rect(0.0f, 0.0f, 20.0f, 20.0f));
        LNV_CHECK(!pr_seen_now(&f, inside));
        pd.placement = LNV_POPUP_CENTER;
        LNV_CHECK_OK(lnv_ui_open_popup(f.ui, &pd));
        LNV_CHECK(pr_seen_now(&f, inside));
        lnv_ui_close_popup(f.ui, pd.content);
        LNV_CHECK(!pr_seen_now(&f, inside));
        lnv_node_destroy(f.ui, pd.content);
    }
    pr_close(&f);
}

/* Each window has its own widgets, and what LnvApp does when one is minimized. */
static void test_prepare_two_windows(void)
{
    PrFx_ f;
    LnvNode here, other, there;
    LnvUiViewportMetrics m = lnv_ui_viewport_metrics_default();
    LnvViewportId vp = 0u;
    int64_t due = 0;
    if (!pr_open(&f)) { pr_close(&f); return; }
    here = pr_add(&f, f.page, f.cls, lnv_rect(0.0f, 0.0f, 50.0f, 50.0f));
    other = pr_add(&f, f.page, LNV_WIDGET_STACK, lnv_rect(0.0f, 60.0f, 80.0f, 30.0f));
    there = pr_add(&f, other, f.cls, lnv_rect(0.0f, 0.0f, 20.0f, 20.0f));
    m.width = 120.0f;
    m.height = 80.0f;
    m.content_scale = 2.0f;
    LNV_CHECK_OK(lnv_ui_viewport_create_(f.ui, other, "Other", lnv_rect(0.0f, 0.0f, 120.0f, 80.0f), &m, &vp));
    pr_frame(&f, 0);
    LNV_CHECK_EQ_U64(pr_state(&f, here)->seen, 1u);
    LNV_CHECK_EQ_U64(pr_state(&f, there)->seen, 0u);
    pr_again = true;
    pr_frame_of(&f, vp, 16, true);
    LNV_CHECK_EQ_U64(pr_state(&f, here)->seen, 1u);
    LNV_CHECK_EQ_U64(pr_state(&f, there)->seen, 1u);
    LNV_CHECK(pr_state(&f, there)->last.content_scale == 2.0f);
    LNV_CHECK(lnv_ui_needs_frame(f.ui, &due));

    lnv_ui_out_of_view_(NULL, vp);
    lnv_ui_out_of_view_(f.ui, vp);
    LNV_CHECK_EQ_U64(pr_state(&f, here)->left, 0u);
    LNV_CHECK_EQ_U64(pr_state(&f, there)->left, 1u);
    LNV_CHECK_EQ_U64(pr_live, 1u);
    lnv_ui_out_of_view_(f.ui, vp);
    LNV_CHECK_EQ_U64(pr_state(&f, there)->left, 1u);
    lnv_ui_out_of_view_(f.ui, LNV_VIEWPORT_MAIN);
    LNV_CHECK_EQ_U64(pr_state(&f, here)->left, 1u);
    pr_frame(&f, 16);
    LNV_CHECK_EQ_U64(pr_state(&f, here)->seen, 2u);
    pr_close(&f);
}

/* The base has the callback, and gets its own state. */
static void test_prepare_of_the_base(void)
{
    PrFx_ f;
    LnvWidgetClassDesc cd = lnv_widget_class_desc_default();
    static LnvWidgetCallbacks cb;
    LnvWidgetClassId derived = 0u;
    LnvNode n;
    if (!pr_open(&f)) { pr_close(&f); return; }
    cb = lnv_widget_callbacks_init();
    cd.name = "RenderedToo";
    cd.base = "Rendered";
    cd.callbacks = &cb;
    cd.state_size = 40u;
    cd.flags = LNV_WIDGET_CLASS_EXTENDS_BASE;
    LNV_CHECK_OK(lnv_ui_register_widget(f.ui, &cd, &derived));
    n = pr_add(&f, f.page, derived, lnv_rect(10.0f, 10.0f, 30.0f, 30.0f));
    pr_frame(&f, 0);
    LNV_CHECK(pr_red_at(&f, 20, 20));
    lnv_node_destroy(f.ui, n);
    LNV_CHECK_EQ_U64(pr_live, 0u);
    pr_frame(&f, 16);
    LNV_CHECK(!pr_red_at(&f, 20, 20));
    pr_close(&f);
}

/* Nodes that come and go do not make the list longer, and a node without a place in it is not created. */
static void test_prepare_many(void)
{
    PrFx_ f;
    LnvNode keep, n = {0u};
    size_t most;
    uint32_t i, refused = 0u;
    if (!pr_open(&f)) { pr_close(&f); return; }
    keep = pr_add(&f, f.page, f.cls, lnv_rect(0.0f, 0.0f, 50.0f, 50.0f));
    for (i = 0u; i < 200u; ++i) {
        n = pr_add(&f, f.page, f.cls, lnv_rect(0.0f, 0.0f, 5.0f, 5.0f));
        lnv_node_destroy(f.ui, n);
    }
    most = f.ui->prepared.capacity;
    LNV_CHECK(most <= 16u);
    LNV_CHECK(pr_seen_now(&f, keep));
    for (i = 0u; i < 2u; ++i) {   /* full, then without the dead ones, and full again */
        (void)pr_add(&f, f.page, f.cls, lnv_rect(0.0f, 0.0f, 5.0f, 5.0f));
        while (f.ui->prepared.count < f.ui->prepared.capacity) (void)pr_add(&f, f.page, f.cls, lnv_rect(0.0f, 0.0f, 5.0f, 5.0f));
    }
    for (i = 0u; i < 8u; ++i) {
        LnvResult r;
        lnv_tracking_allocator_fail_after(&f.track, (int64_t)i);
        r = lnv_node_create(f.ui, f.cls, &n);
        lnv_tracking_allocator_fail_after(&f.track, -1);
        if (r == LNV_OK) break;
        LNV_CHECK_EQ_INT(r, LNV_ERR_OUT_OF_MEMORY);
        ++refused;
    }
    LNV_CHECK(refused >= 2u && i < 8u);
    LNV_CHECK(pr_seen_now(&f, keep));
    pr_close(&f);
}

LNV_TEST_SUITE(ui_prepare) = {
    {"ui.prepare.comes_first", test_prepare_comes_first},
    {"ui.prepare.out_of_view", test_prepare_out_of_view},
    {"ui.prepare.two_windows", test_prepare_two_windows},
    {"ui.prepare.of_the_base", test_prepare_of_the_base},
    {"ui.prepare.many", test_prepare_many},
};
LNV_TEST_SUITE_COUNT(ui_prepare);
