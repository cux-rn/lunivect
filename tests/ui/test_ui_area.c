/*
 * Lunivect UI tests: ScrollArea, the base of widgets that an application writes and that scroll what they draw (RFC-0043 §4).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lunivect/gpu.h"
#include "lunivect/render2d.h"
#include "lunivect/ui.h"
#include "lunivect/ui_custom.h"
#include "lunivect/ui_drag.h"
#include "lunivect/ui_widgets.h"
#include "ui_internal.h"

#include <float.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define AR_FRAME 16666667LL
#define AR_MS 1000000LL
#define AR_ROW 20.0f
#define AR_MAGIC 0x51C0A5EDu

/* ==== A widget with rows ===================================================================== */

/* What the test says and hears; the widget points to it. */
typedef struct ArSays_ {
    LnvScrollContent c;       /* area.w 0: all of the box but `left` and `top` */
    float left, top;          /* room for headers that do not scroll */
    double aspect;            /* > 0: the height is this times the width of the view */
    LnvNode child;            /* a child of the widget, at `child_rect` of the content */
    LnvRect child_rect;
    const LnvUiDragDesc *start_drag; /* in onDragPrepare */
    double letters;           /* > 0: the height is `letters` / the width of the view, in whole rows */
    uint32_t touch_drag;      /* for the left half of the widget */
    bool guess;               /* say first that there is nothing, and then what there is */
    bool follow;              /* select with the pointer, and follow it */
    uint64_t pointer;
    bool aside;               /* in each onScroll up or down it goes a pixel to the right by itself */
    LnvUiEventType destroy;   /* in this event, `victim` */
    LnvNode victim;
    LnvUiEventType handles;   /* `event` returns true for this one */
    uint32_t zooms;           /* with Ctrl and the wheel */
    /* heard */
    uint32_t arranges, sets, heard[64];
    LnvScrollEventArgs last;
    double moved_y;
    LnvRect view;             /* of the last set_content */
    LnvScrollState drawn;     /* when it was drawn */
    LnvVec2 drag_at;
    uint32_t selected;        /* how often the selection has been set */
} ArSays_;

static ArSays_ *g_ar_says; /* of the widgets that are created now */

typedef struct ArState_ {
    uint32_t magic;
    ArSays_ *says;
    double zoom;
} ArState_;

typedef struct ArKidState_ {
    uint64_t magic[5];
    uint32_t scrolls;
} ArKidState_;

static LnvResult ar_init_(const LnvWidgetSelf *self)
{
    ArState_ *s = (ArState_ *)self->state;
    LNV_CHECK_EQ_U64(s->magic, 0u);
    s->magic = AR_MAGIC;
    s->says = g_ar_says;
    s->zoom = 1.0;
    return LNV_OK;
}

static void ar_fini_(const LnvWidgetSelf *self)
{
    LNV_CHECK_EQ_U64(((ArState_ *)self->state)->magic, AR_MAGIC);
}

static LnvMeasureResult ar_measure_(const LnvWidgetSelf *self, LnvConstraints c)
{
    LnvMeasureResult r;
    const LnvNode child = lnv_node_first_child(self->ui, self->node);
    if (child.id != 0u) { /* as large as its place is, or as it wants to be */
        LnvConstraints room = c;
        room.min_width = room.min_height = 0.0f;
        room.max_width = room.max_height = 1000.0f;
        (void)lnv_widget_measure_child(self, child, room);
    }
    r.size = lnv_vec2(c.min_width, c.min_height);
    r.baseline = NAN;
    return r;
}

static void ar_arrange_(const LnvWidgetSelf *self, LnvRect box)
{
    ArState_ *s = (ArState_ *)self->state;
    ArSays_ *y = s->says;
    LnvScrollContent c = y->c;
    int i;
    LNV_CHECK_EQ_U64(s->magic, AR_MAGIC);
    y->arranges++;
    if (!(c.area.w > 0.0f)) {
        c.area = lnv_rect(box.x + y->left, box.y + y->top, fmaxf(0.0f, box.w - y->left), fmaxf(0.0f, box.h - y->top));
    }
    c.width *= s->zoom;
    c.height *= s->zoom;
    if (y->guess) {
        LnvScrollContent none = c;
        none.width = none.height = 0.0;
        LNV_CHECK_OK(lnv_scroll_area_set_content(self->ui, self->node, &none, NULL));
    }
    for (i = 0; i < 8; ++i) { /* until the width that the text was laid out in is the one that there is */
        const float w = i == 0 ? c.area.w : y->view.w;
        if (y->aspect > 0.0) c.height = y->aspect * (double)w;
        if (y->letters > 0.0) c.height = ceil(y->letters / fmax((double)w, 1.0)) * (double)AR_ROW;
        y->sets++;
        LNV_CHECK_OK(lnv_scroll_area_set_content(self->ui, self->node, &c, &y->view));
        if (!(y->letters > 0.0 || y->aspect > 0.0) || y->view.w == w) break;
    }
    LNV_CHECK(i < 3);
    if (y->child.id != 0u) {
        LnvScrollState sc = lnv_scroll_state_init();
        LNV_CHECK_OK(lnv_scroll_area_state(self->ui, self->node, &sc));
        lnv_widget_arrange_child(self, y->child, lnv_rect(sc.view.x + (float)((double)y->child_rect.x - sc.x),
                                                          sc.view.y + (float)((double)y->child_rect.y - sc.y), y->child_rect.w, y->child_rect.h));
    }
}

static void ar_draw_(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    /* Stripes: every row has the color that its number says, whatever that is. */
    ArState_ *s = (ArState_ *)self->state;
    LnvScrollState sc = lnv_scroll_state_init();
    double row;
    LNV_UNUSED(bounds);
    LNV_CHECK_OK(lnv_scroll_area_state(self->ui, self->node, &sc));
    s->says->drawn = sc;
    lnv_canvas_push_clip_rect(canvas, sc.view);
    for (row = floor(sc.y / (double)AR_ROW); row * (double)AR_ROW - sc.y < (double)sc.view.h; row += 1.0) {
        const double k = row - floor(row / 5.0) * 5.0;
        LnvPaint p = lnv_paint_solid(lnv_color8((uint8_t)(40.0 + k * 40.0), (uint8_t)(200.0 - k * 30.0), 90u, 255u));
        const float y = sc.view.y + (float)(row * (double)AR_ROW - sc.y);
        lnv_canvas_fill_rect(canvas, lnv_rect(sc.view.x, y, sc.view.w, 8.0f), &p); /* whole pixels at 150 and 175 % */
    }
    lnv_canvas_pop(canvas);
}

static bool ar_event_(const LnvWidgetSelf *self, LnvUiEvent *e)
{
    ArState_ *s = (ArState_ *)self->state;
    ArSays_ *y = s->says;
    LNV_CHECK_EQ_U64(s->magic, AR_MAGIC);
    if (e->type < LNV_ARRAY_COUNT(y->heard)) y->heard[e->type]++;
    if (e->type == LNV_UI_EVENT_SCROLL && e->target.id == self->node.id) {
        y->last = *(const LnvScrollEventArgs *)e->args;
        y->moved_y += (double)y->last.delta.y;
        if (y->follow) y->selected++;
        if (y->aside && y->last.delta.y != 0.0f) {
            LnvScrollState sc = lnv_scroll_state_init();
            LNV_CHECK_OK(lnv_scroll_area_state(self->ui, self->node, &sc));
            LNV_CHECK_OK(lnv_scroll_area_scroll_to(self->ui, self->node, sc.pos_x + 1.0, NAN, false));
        }
    }
    if (e->type == LNV_UI_EVENT_POINTER_DOWN && y->follow) {
        LNV_CHECK_OK(lnv_node_capture_pointer(self->ui, self->node, e->input->u.pointer.pointer_id));
        y->pointer = e->input->u.pointer.pointer_id;
    }
    if (e->type == LNV_UI_EVENT_POINTER_MOVE && y->follow && e->input->u.pointer.pointer_id == y->pointer &&
        lnv_uiev_has_captured_(self->ui, self->node, y->pointer)) {
        y->drag_at = e->position;
        LNV_CHECK_OK(lnv_scroll_area_follow_pointer(self->ui, self->node, e));
    }
    if (e->type == LNV_UI_EVENT_POINTER_WHEEL && (e->input->u.pointer.mods & LNV_MOD_CTRL) != 0u) {
        /* The zoom of RFC-0043 §11.3: what is under the pointer stays there. */
        LnvScrollState sc = lnv_scroll_state_init();
        LnvScrollContent c = y->c;
        double at, second;
        LNV_CHECK_OK(lnv_scroll_area_state(self->ui, self->node, &sc));
        at = (double)(e->position.y - sc.view.y);
        second = (sc.y + at) / s->zoom;
        s->zoom *= 2.0;
        y->zooms++;
        c.width *= s->zoom;
        c.height *= s->zoom;
        c.area = lnv_rect(y->left, y->top, lnv_node_bounds(self->ui, self->node).w - y->left,
                          lnv_node_bounds(self->ui, self->node).h - y->top);
        LNV_CHECK_OK(lnv_scroll_area_set_content(self->ui, self->node, &c, NULL));
        LNV_CHECK_OK(lnv_scroll_area_scroll_to(self->ui, self->node, NAN, second * s->zoom - at, false));
        return true;
    }
    if (e->type == LNV_UI_EVENT_DRAG_PREPARE && y->start_drag != NULL) {
        LNV_CHECK_OK(lnv_ui_start_drag(self->ui, self->node, y->start_drag));
        return true;
    }
    if (y->destroy != 0u && e->type == y->destroy) {
        y->destroy = 0u;
        lnv_node_destroy(self->ui, y->victim);
        return false;
    }
    return y->handles != 0u && e->type == y->handles;
}

static uint32_t ar_touch_drag_(const LnvWidgetSelf *self, LnvVec2 at)
{
    const ArState_ *s = (const ArState_ *)self->state;
    LNV_CHECK_EQ_U64(s->magic, AR_MAGIC);
    return at.x < lnv_node_bounds(self->ui, self->node).w * 0.5f ? s->says->touch_drag : 0u;
}

static const LnvWidgetCallbacks g_ar_cb = {
    .size = (uint32_t)sizeof(LnvWidgetCallbacks),
    .init = ar_init_,
    .fini = ar_fini_,
    .measure = ar_measure_,
    .arrange = ar_arrange_,
    .draw = ar_draw_,
    .event = ar_event_,
    .touch_drag = ar_touch_drag_,
};

static LnvResult ar_kid_init_(const LnvWidgetSelf *self)
{
    ArKidState_ *k = (ArKidState_ *)self->state;
    size_t i;
    for (i = 0u; i < LNV_ARRAY_COUNT(k->magic); ++i) {
        LNV_CHECK_EQ_U64(k->magic[i], 0u);
        k->magic[i] = AR_MAGIC + i;
    }
    return LNV_OK;
}

static void ar_kid_check_(const LnvWidgetSelf *self)
{
    const ArKidState_ *k = (const ArKidState_ *)self->state;
    size_t i;
    for (i = 0u; i < LNV_ARRAY_COUNT(k->magic); ++i) LNV_CHECK_EQ_U64(k->magic[i], AR_MAGIC + i);
}

static bool ar_kid_event_(const LnvWidgetSelf *self, LnvUiEvent *e)
{
    ar_kid_check_(self);
    if (e->type == LNV_UI_EVENT_SCROLL) ((ArKidState_ *)self->state)->scrolls++;
    return false;
}

static const LnvWidgetCallbacks g_ar_kid_cb = {
    .size = (uint32_t)sizeof(LnvWidgetCallbacks),
    .init = ar_kid_init_,
    .fini = ar_kid_check_,
    .event = ar_kid_event_,
};

static LnvWidgetClassId ar_class_(LnvUi *ui)
{
    LnvWidgetClassDesc d = lnv_widget_class_desc_default();
    LnvWidgetClassId id = 0u;
    LnvResult r = lnv_ui_register_widget_scroll_area(ui);
    LNV_CHECK(r == LNV_OK || r == LNV_ERR_ALREADY_EXISTS);
    d.name = "ArArea";
    d.base = "ScrollArea"; /* no flag: a ScrollArea is always extended */
    d.focusable = true;
    d.content = LNV_CONTENT_MULTIPLE;
    d.callbacks = &g_ar_cb;
    d.state_size = sizeof(ArState_);
    LNV_CHECK_OK(lnv_ui_register_widget(ui, &d, &id));
    return id;
}

static LnvWidgetClassId ar_kid_class_(LnvUi *ui)
{
    LnvWidgetClassDesc d = lnv_widget_class_desc_default();
    LnvWidgetClassId id = 0u;
    d.name = "ArKid";
    d.base = "ArArea";
    d.focusable = true;
    d.content = LNV_CONTENT_MULTIPLE;
    d.callbacks = &g_ar_kid_cb;
    d.state_size = sizeof(ArKidState_);
    LNV_CHECK_OK(lnv_ui_register_widget(ui, &d, &id));
    return id;
}

/* ==== A UI with one of them ================================================================== */

typedef struct ArList_ {
    LnvListModel base;
    LnvListModelVtbl vtbl;
    uint32_t count;
} ArList_;

typedef struct ArGpu_ {
    LnvGpuDevice *dev; /* NULL: not drawn */
    LnvRender2D *r2d;
    LnvGpuTexture tex;
    LnvGpuBuffer rb;
} ArGpu_;

static bool ar_gpu_open_(ArGpu_ *d, LnvContext *ctx);
static void ar_gpu_close_(ArGpu_ *d);

typedef struct ArRig_ {
    ArGpu_ gpu;
    LnvTrackingAllocator ta;
    LnvContext *ctx;
    LnvUi *ui;
    int64_t t;
    float w, h, scale;
    LnvWidgetClassId area, kid;
    LnvNode node;
    ArSays_ says;
    ArList_ list;
    uint32_t events;    /* onScroll of `node`, from outside */
    double moved;
} ArRig_;

static void ar_on_scroll_(LnvUi *ui, LnvUiEvent *e, void *user)
{
    ArRig_ *g = (ArRig_ *)user;
    LNV_UNUSED(ui);
    if (e->target.id != g->node.id) return;
    g->events++;
    g->moved += (double)((const LnvScrollEventArgs *)e->args)->delta.y;
}

static bool ar_open_all_(ArRig_ *g, float w, float h, bool drawn)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvUiDesc ud = lnv_ui_desc_default();
    memset(g, 0, sizeof(*g));
    lnv_tracking_allocator_init(&g->ta, NULL);
    cd.allocator = &g->ta.iface;
    cd.flags |= LNV_CONTEXT_CHECK_THREAD;
    g->w = w;
    g->h = h;
    g->scale = 1.0f;
    g->t = 1000 * AR_MS;
    g->says.c = lnv_scroll_content_default();
    if (lnv_context_create(&cd, &g->ctx) != LNV_OK) return false;
    if (drawn && ar_gpu_open_(&g->gpu, g->ctx)) ud.render2d = g->gpu.r2d;
    if (lnv_ui_create(g->ctx, &ud, &g->ui) != LNV_OK) return false;
    if (lnv_ui_register_builtin_widgets(g->ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED) != LNV_OK) return false;
    g->area = ar_class_(g->ui);
    g->kid = ar_kid_class_(g->ui);
    return g->area != 0u && g->kid != 0u;
}

static bool ar_open_(ArRig_ *g, float w, float h)
{
    return ar_open_all_(g, w, h, false);
}

static void ar_close_(ArRig_ *g)
{
    LnvAllocStats st;
    if (g->list.count > 0u && lnv_ui_get_node_(g->ui, g->node) != NULL) LNV_CHECK_OK(lnv_list_view_set_model(g->ui, g->node, NULL));
    lnv_ui_destroy(g->ui);
    if (g->gpu.dev != NULL) ar_gpu_close_(&g->gpu);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(g->ctx), 0u);
    lnv_context_destroy(g->ctx);
    lnv_tracking_allocator_stats(&g->ta, &st);
    LNV_CHECK_EQ_U64(st.live_bytes, 0u);
    lnv_tracking_allocator_destroy(&g->ta);
}

static void ar_frame_(ArRig_ *g, int64_t dt)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    g->t += dt;
    fi.time_ns = g->t;
    fi.width = g->w;
    fi.height = g->h;
    fi.content_scale = g->scale;
    LNV_CHECK_OK(lnv_ui_begin_frame(g->ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(g->ui));
}

/* As if something of the widget had changed that its layout depends on. */
static void ar_dirty_(ArRig_ *g)
{
    lnv_ui_mark_node_dirty_handle_(g->ui, g->node, LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
}

static void ar_again_(ArRig_ *g)
{
    ar_dirty_(g);
    ar_frame_(g, AR_FRAME);
}

static int ar_settle_(ArRig_ *g)
{
    int i;
    for (i = 0; i < 2000; ++i) {
        int64_t deadline = INT64_MAX;
        if (!lnv_ui_needs_frame(g->ui, &deadline)) return i;
        ar_frame_(g, AR_FRAME);
    }
    LNV_CHECK(false);
    return i;
}

static void ar_size_(ArRig_ *g, LnvNode n, float w, float h)
{
    LNV_CHECK_OK(lnv_node_set_length(g->ui, n, LNV_PROP_WIDTH, lnv_length_dp(w)));
    LNV_CHECK_OK(lnv_node_set_length(g->ui, n, LNV_PROP_HEIGHT, lnv_length_dp(h)));
    LNV_CHECK_OK(lnv_node_set_enum(g->ui, n, LNV_PROP_H_ALIGN, LNV_PROP_H_ALIGN_START));
    LNV_CHECK_OK(lnv_node_set_enum(g->ui, n, LNV_PROP_V_ALIGN, LNV_PROP_V_ALIGN_START));
}

static LnvResult ar_thickness_(ArRig_ *g, LnvNode n, LnvPropId prop, LnvThickness t)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_THICKNESS;
    v.u.thickness = t;
    return lnv_node_set(g->ui, n, prop, &v);
}

/* Without the border and the round corners that a ScrollArea has by itself: for numbers and pictures that are easy. */
static void ar_bare_(ArRig_ *g, LnvNode n)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_CORNER_RADII;
    LNV_CHECK_OK(lnv_node_set(g->ui, n, LNV_PROP_CORNER_RADIUS, &v));
    LNV_CHECK_OK(ar_thickness_(g, n, LNV_PROP_BORDER_THICKNESS, lnv_thickness(0.0f, 0.0f, 0.0f, 0.0f)));
}

/* A node of `cls` in the root. */
static LnvNode ar_make_(ArRig_ *g, LnvWidgetClassId cls, float w, float h)
{
    LnvNode n = {0u};
    g_ar_says = &g->says;
    LNV_CHECK_OK(lnv_node_create(g->ui, cls, &n));
    ar_size_(g, n, w, h);
    if (lnv_ui_kind_(g->ui, lnv_ui_get_node_(g->ui, n)) == LNV_WIDGET_SCROLL_AREA) ar_bare_(g, n);
    LNV_CHECK_OK(lnv_node_append(g->ui, lnv_ui_root(g->ui), n));
    return n;
}

/* The one that the test is about, with content of cw x ch. Its bars ask for no frames. */
static void ar_area_(ArRig_ *g, LnvWidgetClassId cls, float w, float h, double cw, double ch)
{
    g->says.c.width = cw;
    g->says.c.height = ch;
    g->node = ar_make_(g, cls, w, h);
    LNV_CHECK_OK(lnv_node_set_enum(g->ui, g->node, LNV_PROP_SCROLL_BAR_VISIBILITY, LNV_PROP_SCROLL_BAR_VISIBILITY_NEVER));
    LNV_CHECK_OK(lnv_node_set_bool(g->ui, g->node, LNV_PROP_SMOOTH_SCROLL, true));
    LNV_CHECK_OK(lnv_node_on(g->ui, g->node, LNV_UI_EVENT_SCROLL, 0u, ar_on_scroll_, g, NULL));
}

static uint32_t ar_list_count_(const LnvListModel *m)
{
    return ((const ArList_ *)m)->count;
}

static uint64_t ar_list_key_(const LnvListModel *m, uint32_t index)
{
    LNV_UNUSED(m);
    return 1u + (uint64_t)index;
}

static LnvResult ar_list_subscribe_(LnvListModel *m, LnvListModelChangedFn fn, void *user, uint64_t *out_token)
{
    LNV_UNUSED(m);
    LNV_UNUSED(fn);
    LNV_UNUSED(user);
    *out_token = 1u;
    return LNV_OK;
}

static void ar_list_unsubscribe_(LnvListModel *m, uint64_t token)
{
    LNV_UNUSED(m);
    LNV_UNUSED(token);
}

static LnvResult ar_row_create_(LnvUi *ui, uint32_t view_type, void *user, LnvNode *out_item)
{
    LNV_UNUSED(view_type);
    LNV_UNUSED(user);
    return lnv_node_create(ui, LNV_WIDGET_STACK, out_item);
}

static void ar_row_bind_(LnvUi *ui, LnvNode item, const LnvListModel *m, uint32_t index, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(item);
    LNV_UNUSED(m);
    LNV_UNUSED(index);
    LNV_UNUSED(user);
}

/* A ListView with as many rows as go into `ch`, instead. */
static void ar_list_(ArRig_ *g, float w, float h, double ch)
{
    LnvListViewDelegate del = lnv_list_view_delegate_default();
    ArList_ *l = &g->list;
    l->vtbl.size = (uint32_t)sizeof(l->vtbl);
    l->vtbl.count = ar_list_count_;
    l->vtbl.item_key = ar_list_key_;
    l->vtbl.subscribe = ar_list_subscribe_;
    l->vtbl.unsubscribe = ar_list_unsubscribe_;
    l->base.vtbl = &l->vtbl;
    l->count = (uint32_t)(ch / (double)AR_ROW);
    del.create_item = ar_row_create_;
    del.bind_item = ar_row_bind_;
    g->node = ar_make_(g, LNV_WIDGET_LIST_VIEW, w, h);
    LNV_CHECK_OK(lnv_node_set_float(g->ui, g->node, LNV_PROP_ITEM_EXTENT, AR_ROW));
    LNV_CHECK_OK(lnv_node_set_bool(g->ui, g->node, LNV_PROP_SMOOTH_SCROLL, true));
    LNV_CHECK_OK(lnv_list_view_set_delegate(g->ui, g->node, &del));
    LNV_CHECK_OK(lnv_list_view_set_model(g->ui, g->node, &l->base));
    LNV_CHECK_OK(lnv_node_on(g->ui, g->node, LNV_UI_EVENT_SCROLL, 0u, ar_on_scroll_, g, NULL));
}

static LnvScrollState ar_state_(const ArRig_ *g)
{
    LnvScrollState s = lnv_scroll_state_init();
    LNV_CHECK_OK(lnv_scroll_area_state(g->ui, g->node, &s));
    return s;
}

static void ar_wheel_(ArRig_ *g, float x, float y, float dx, float dy, uint32_t flags, LnvKeyMods mods)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_POINTER_WHEEL;
    ev.timestamp_ns = g->t;
    ev.u.pointer.x = x;
    ev.u.pointer.y = y;
    ev.u.pointer.wheel_x = dx;
    ev.u.pointer.wheel_y = dy;
    ev.u.pointer.wheel_flags = flags;
    ev.u.pointer.mods = mods;
    ev.u.pointer.wheel_unit_dip = (flags & LNV_WHEEL_PRECISE) != 0u ? 1.0f : 48.0f;
    LNV_CHECK_OK(lnv_ui_push_event(g->ui, &ev));
}

static void ar_push_(ArRig_ *g, LnvEventType type, LnvPointerType pointer, float x, float y, LnvKeyMods mods, int64_t time_ns)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.timestamp_ns = time_ns;
    ev.u.pointer.pointer_type = pointer;
    ev.u.pointer.pointer_id = pointer == LNV_POINTER_TOUCH ? 7u : 0u;
    ev.u.pointer.button = type == LNV_EVENT_POINTER_MOVE ? LNV_BUTTON_NONE : LNV_BUTTON_LEFT;
    ev.u.pointer.buttons = type == LNV_EVENT_POINTER_UP ? 0u : LNV_BUTTON_MASK(LNV_BUTTON_LEFT);
    ev.u.pointer.clicks = 1u;
    ev.u.pointer.mods = mods;
    ev.u.pointer.x = x;
    ev.u.pointer.y = y;
    LNV_CHECK_OK(lnv_ui_push_event(g->ui, &ev));
}

#define AR_DOWN LNV_EVENT_POINTER_DOWN
#define AR_MOVE LNV_EVENT_POINTER_MOVE
#define AR_UP LNV_EVENT_POINTER_UP

/* One event of a finger, and the frame `dt` after the last one, at the same time. */
static void ar_finger_(ArRig_ *g, LnvEventType type, float x, float y, int64_t dt)
{
    ar_push_(g, type, LNV_POINTER_TOUCH, x, y, 0u, g->t + dt);
    ar_frame_(g, dt);
}

static void ar_mouse_(ArRig_ *g, LnvEventType type, float x, float y, int64_t dt)
{
    ar_push_(g, type, LNV_POINTER_MOUSE, x, y, 0u, g->t + dt);
    ar_frame_(g, dt);
}

/* ==== The same as a ListView ================================================================= */

typedef struct ArLooks_ {
    LnvUiScrollRange_ range;
    LnvUiScrollBars_ bars;
    LnvVec2 over;
    uint32_t events, fades;
    double moved;
    float shown;
    bool frame;
} ArLooks_;

static ArLooks_ ar_looks_(const ArRig_ *g)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(g->ui, g->node);
    const LnvUiClassHooks_ *hooks = lnv_uireg_class_by_slot_(g->ui, n->class_slot)->hooks;
    int64_t deadline = INT64_MAX;
    ArLooks_ l;
    memset(&l, 0, sizeof(l));
    hooks->scroll_range(g->ui, n, &l.range);
    hooks->scroll_bars(g->ui, n, &l.bars);
    l.over = lnv_uiscroll_over_(g->ui, g->node);
    l.events = g->events;
    l.moved = g->moved;
    l.fades = (uint32_t)g->ui->bar_fades.count;
    l.frame = lnv_ui_needs_frame(g->ui, &deadline);
    return l;
}

/* The two look the same. `io_late`: for how many frames the bars of only one have shown: at 150 % the list may still move by the
 * error of a float, which begins the time after which they fade anew. */
static bool ar_same_(const ArRig_ *a, const ArRig_ *b, const char *what, int step, int *io_late)
{
    const ArLooks_ x = ar_looks_(a), y = ar_looks_(b);
    bool same;
    *io_late = x.fades == y.fades ? 0 : *io_late + 1;
    same = fabs(x.range.back[1] - y.range.back[1]) < 1e-3 && /* the list moves by floats */
                      fabs(x.range.forward[1] - y.range.forward[1]) < 1e-3 &&
                      x.over.y == y.over.y && x.bars.shown[1] == y.bars.shown[1] && x.bars.overlay == y.bars.overlay &&
                      x.bars.view[1] == y.bars.view[1] && memcmp(&x.bars.area[1], &y.bars.area[1], sizeof(LnvRect)) == 0 &&
                      x.events == y.events && fabs(x.moved - y.moved) < 1e-3 && *io_late < 3 &&
                      (!x.frame || y.frame); /* the list may want one for new rows */
    if (!same) {
        printf("%s, step %d: at %.4f of %.4f, over %.3f, bar %d %d [%.1f %.1f %.1f %.1f] of %.1f, %u events %.3f, %u fades, %d\n"
               "  the list: %.4f of %.4f, over %.3f, bar %d %d [%.1f %.1f %.1f %.1f] of %.1f, %u events %.3f, %u fades, %d\n",
               what, step, x.range.back[1], x.range.back[1] + x.range.forward[1], (double)x.over.y, x.bars.shown[1], x.bars.overlay,
               (double)x.bars.area[1].x, (double)x.bars.area[1].y, (double)x.bars.area[1].w, (double)x.bars.area[1].h, x.bars.view[1],
               x.events, x.moved, x.fades, x.frame, y.range.back[1], y.range.back[1] + y.range.forward[1], (double)y.over.y,
               y.bars.shown[1], y.bars.overlay, (double)y.bars.area[1].x, (double)y.bars.area[1].y, (double)y.bars.area[1].w,
               (double)y.bars.area[1].h, y.bars.view[1], y.events, y.moved, y.fades, y.frame);
        LNV_CHECK(false);
    }
    return same;
}

typedef struct ArStep_ {
    char kind;       /* 'w' wheel by x notches, 'p' precise by x DIP, 'd' 'm' 'u' the mouse, 'D' 'M' 'U' a finger, '.' x frames,
                      * 's' with Shift down */
    float x, y;
} ArStep_;

static void ar_run_(const char *what, const ArStep_ *steps, size_t count, double height, bool overlay, bool smooth, float scale)
{
    static ArRig_ r[2];
    size_t i;
    int k, frames, f, late = 0;
    bool same = true;
    char name[96];
    snprintf(name, sizeof(name), "%s, %s, %s, %.0f%%", what, overlay ? "overlay" : "classic", smooth ? "smooth" : "steps",
             (double)scale * 100.0);
    for (k = 0; k < 2; ++k) {
        LNV_REQUIRE(ar_open_(&r[k], 300.0f, 300.0f));
        r[k].scale = scale;
        if (k == 0) ar_area_(&r[k], r[k].kid, 200.0f, 210.0f, 0.0, height);
        else ar_list_(&r[k], 200.0f, 210.0f, height);
        LNV_CHECK_OK(lnv_node_set_enum(r[k].ui, r[k].node, LNV_PROP_SCROLL_BAR_VISIBILITY, LNV_PROP_SCROLL_BAR_VISIBILITY_AUTO));
        LNV_CHECK_OK(lnv_node_set_enum(r[k].ui, r[k].node, LNV_PROP_SCROLL_BAR_STYLE,
                                       overlay ? LNV_PROP_SCROLL_BAR_STYLE_OVERLAY : LNV_PROP_SCROLL_BAR_STYLE_CLASSIC));
        LNV_CHECK_OK(lnv_node_set_bool(r[k].ui, r[k].node, LNV_PROP_SMOOTH_SCROLL, smooth));
        LNV_CHECK_OK(ar_thickness_(&r[k], r[k].node, LNV_PROP_BORDER_THICKNESS, lnv_thickness(0.0f, 0.0f, 0.0f, 0.0f)));
        ar_frame_(&r[k], AR_FRAME);
        ar_frame_(&r[k], AR_FRAME);
    }
    same = ar_same_(&r[0], &r[1], name, -1, &late);
    for (i = 0u; i < count && same; ++i) {
        static const char kinds[] = "dmuDMUs";
        const ArStep_ s = steps[i];
        const char *at = strchr(kinds, s.kind);
        frames = s.kind == '.' ? (int)s.x : 1;
        for (k = 0; k < 2; ++k) {
            ArRig_ *g = &r[k];
            const int64_t t = g->t + AR_FRAME;
            if (s.kind == 'w') ar_wheel_(g, 20.0f, 20.0f, 0.0f, s.x, 0u, 0u);
            if (s.kind == 'p') ar_wheel_(g, 20.0f, 20.0f, 0.0f, s.x, LNV_WHEEL_PRECISE, 0u);
            if (at != NULL) {
                static const LnvEventType types[3] = {LNV_EVENT_POINTER_DOWN, LNV_EVENT_POINTER_MOVE, LNV_EVENT_POINTER_UP};
                const int j = (int)(at - kinds);
                ar_push_(g, types[j % 3], j >= 3 && j < 6 ? LNV_POINTER_TOUCH : LNV_POINTER_MOUSE, s.x, s.y, j == 6 ? LNV_MOD_SHIFT : 0u, t);
            }
        }
        for (f = 0; f < frames && same; ++f) {
            ar_frame_(&r[0], AR_FRAME);
            ar_frame_(&r[1], AR_FRAME);
            same = ar_same_(&r[0], &r[1], name, (int)i, &late);
        }
    }
    for (k = 0; k < 2; ++k) ar_close_(&r[k]);
}

static void ar_runs_(const char *what, const ArStep_ *steps, size_t count, double height)
{
    int how;
    for (how = 0; how < 4; ++how) {
        ar_run_(what, steps, count, height, (how & 1) != 0, (how & 2) != 0, 1.0f);
        if (lnv_test_current_failed()) return;
    }
    ar_run_(what, steps, count, height, true, true, 1.5f);
    ar_run_(what, steps, count, height, false, true, 1.75f);
}

static void test_area_wheel_like_a_list(void)
{
    static const ArStep_ notches[] = {{'w', -1.0f, 0.0f}, {'.', 4.0f, 0.0f}, {'w', -1.0f, 0.0f}, {'w', -3.0f, 0.0f}, {'.', 40.0f, 0.0f},
                                      {'w', 2.0f, 0.0f},  {'.', 3.0f, 0.0f}, {'w', -9.0f, 0.0f}, {'.', 70.0f, 0.0f}, {'w', 90.0f, 0.0f},
                                      {'.', 90.0f, 0.0f}, {'w', 1.0f, 0.0f}, {'.', 2.0f, 0.0f},  {'w', -300.0f, 0.0f}, {'.', 90.0f, 0.0f}};
    static const ArStep_ fingers[] = {{'p', -3.0f, 0.0f}, {'p', -7.5f, 0.0f}, {'p', -40.0f, 0.0f}, {'w', -2.0f, 0.0f}, {'.', 3.0f, 0.0f},
                                      {'p', 5.0f, 0.0f},  {'.', 30.0f, 0.0f}, {'p', -5000.0f, 0.0f}, {'p', -1.0f, 0.0f}, {'p', 0.3f, 0.0f},
                                      {'p', 0.3f, 0.0f},  {'p', 0.3f, 0.0f},  {'.', 60.0f, 0.0f}};
    ar_runs_("notches", notches, LNV_ARRAY_COUNT(notches), 2000.0);
    ar_runs_("touchpad", fingers, LNV_ARRAY_COUNT(fingers), 2000.0);
    ar_runs_("it fits", notches, LNV_ARRAY_COUNT(notches), 200.0);
    ar_runs_("almost fits", notches, LNV_ARRAY_COUNT(notches), 220.0);
}

static void test_area_bar_like_a_list(void)
{
    static const ArStep_ drag[] = {{'m', 196.0f, 8.0f},  {'.', 12.0f, 0.0f},   {'d', 196.0f, 10.0f}, {'m', 196.0f, 30.0f}, {'m', 190.0f, 77.0f},
                                   {'m', 90.0f, 300.0f}, {'m', 196.0f, 150.0f}, {'u', 196.0f, 150.0f}, {'.', 30.0f, 0.0f},   {'m', 20.0f, 20.0f},
                                   {'.', 80.0f, 0.0f}};
    static const ArStep_ page[] = {{'m', 196.0f, 180.0f}, {'.', 12.0f, 0.0f}, {'d', 196.0f, 180.0f}, {'.', 10.0f, 0.0f}, {'u', 196.0f, 180.0f},
                                   {'.', 40.0f, 0.0f},    {'d', 196.0f, 190.0f}, {'.', 120.0f, 0.0f}, {'u', 196.0f, 190.0f},
                                   {'s', 196.0f, 100.0f}, {'m', 196.0f, 120.0f}, {'u', 196.0f, 120.0f}, {'w', -1.0f, 0.0f}, {'.', 1.0f, 0.0f},
                                   {'d', 196.0f, 120.0f}, {'.', 5.0f, 0.0f}, {'u', 196.0f, 120.0f}, {'.', 70.0f, 0.0f}};
    ar_runs_("the thumb", drag, LNV_ARRAY_COUNT(drag), 2000.0);
    ar_runs_("paging", page, LNV_ARRAY_COUNT(page), 2000.0);
}

static void test_area_finger_like_a_list(void)
{
    static const ArStep_ fling[] = {{'D', 100.0f, 180.0f}, {'M', 101.0f, 170.0f}, {'M', 102.0f, 140.0f}, {'M', 102.0f, 100.0f}, {'M', 100.0f, 60.0f},
                                    {'U', 100.0f, 40.0f},  {'.', 30.0f, 0.0f},    {'D', 100.0f, 100.0f}, {'.', 3.0f, 0.0f},     {'U', 100.0f, 100.0f},
                                    {'.', 5.0f, 0.0f},     {'D', 100.0f, 20.0f},  {'M', 100.0f, 60.0f},  {'M', 100.0f, 160.0f}, {'U', 100.0f, 200.0f},
                                    {'.', 200.0f, 0.0f}};
    static const ArStep_ pull[] = {{'D', 100.0f, 20.0f},  {'M', 100.0f, 60.0f},  {'M', 100.0f, 160.0f}, {'M', 100.0f, 205.0f}, {'.', 10.0f, 0.0f},
                                   {'M', 100.0f, 150.0f}, {'M', 100.0f, 40.0f},  {'M', 100.0f, 170.0f}, {'U', 100.0f, 170.0f}, {'.', 60.0f, 0.0f}};
    ar_runs_("a fling", fling, LNV_ARRAY_COUNT(fling), 2000.0);
    ar_runs_("a fling to the end", fling, LNV_ARRAY_COUNT(fling), 400.0);
    ar_runs_("pulled over the start", pull, LNV_ARRAY_COUNT(pull), 2000.0);
}

/* ==== Very large content ===================================================================== */

/* With each step of a pixel all of it moves by a pixel: at the start, in the middle and at the end. */
static void ar_far_(double height, float scale)
{
    static ArRig_ g;
    const double px = 1.0 / (double)scale;
    int place, i;
    LNV_REQUIRE(ar_open_(&g, 300.0f, 300.0f));
    g.scale = scale;
    ar_area_(&g, g.area, 200.0f, 200.0f, 0.0, height);
    LNV_CHECK_OK(lnv_node_set_enum(g.ui, g.node, LNV_PROP_SCROLL_BAR_VISIBILITY, LNV_PROP_SCROLL_BAR_VISIBILITY_ALWAYS));
    ar_frame_(&g, AR_FRAME);
    for (place = 0; place < 3; ++place) {
        const double to = place == 0 ? 0.0 : (place == 1 ? height * 0.5 : INFINITY);
        const double way = place == 2 ? -px : px;
        double row, was, start;
        LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, to, false));
        start = ar_state_(&g).pos_y;
        LNV_CHECK(start == (place == 2 ? height - 200.0 : to));
        row = floor(start / (double)AR_ROW) + 3.0;
        was = row * (double)AR_ROW - ar_state_(&g).y;
        for (i = 1; i <= 700; ++i) {
            LnvScrollState s;
            double at;
            ar_wheel_(&g, 20.0f, 20.0f, 0.0f, (float)-way, LNV_WHEEL_PRECISE, 0u);
            ar_frame_(&g, AR_FRAME);
            s = ar_state_(&g);
            at = row * (double)AR_ROW - s.y;
            if (fabs((was - at) * (double)scale - (place == 2 ? -1.0 : 1.0)) > 0.01 || fabs((s.pos_y - start - way * (double)i) * (double)scale) > 0.02) {
                printf("%g at %.0f%%, place %d, step %d: from %.6f to %.6f pixels, %.6f off\n", height, (double)scale * 100.0, place, i,
                       was * (double)scale, at * (double)scale, (s.pos_y - start - way * (double)i) * (double)scale);
                LNV_CHECK(false);
                break;
            }
            was = at;
        }
    }
    /* The thumb goes to the very end and the very start. */
    ar_mouse_(&g, AR_DOWN, 196.0f, 30.0f, AR_FRAME); /* pages up, or does nothing */
    ar_mouse_(&g, AR_UP, 196.0f, 30.0f, AR_FRAME);
    LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, 0.0, false));
    ar_frame_(&g, AR_FRAME);
    ar_mouse_(&g, AR_DOWN, 196.0f, 6.0f, AR_FRAME);
    ar_mouse_(&g, AR_MOVE, 196.0f, 100.0f, AR_FRAME);
    LNV_CHECK_NEAR(ar_state_(&g).pos_y / height, 94.0 / 160.0, 1e-3); /* of the way that the thumb has */
    ar_mouse_(&g, AR_MOVE, 196.0f, 250.0f, AR_FRAME);
    LNV_CHECK(ar_state_(&g).pos_y == height - 200.0);
    ar_mouse_(&g, AR_MOVE, 196.0f, -50.0f, AR_FRAME);
    LNV_CHECK(ar_state_(&g).pos_y == 0.0);
    ar_mouse_(&g, AR_UP, 196.0f, -50.0f, AR_FRAME);
    /* From one end to the other, smoothly: it gets there, exactly. */
    LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, INFINITY, true));
    LNV_CHECK(ar_state_(&g).pos_y == 0.0);
    ar_frame_(&g, AR_FRAME);
    LNV_CHECK(ar_state_(&g).pos_y > 0.0 && ar_state_(&g).pos_y < height * 0.5);
    LNV_CHECK(ar_settle_(&g) < 120);
    LNV_CHECK(ar_state_(&g).pos_y == height - 200.0);
    ar_close_(&g);
}

static void test_area_far(void)
{
    static const float scales[] = {1.0f, 1.5f, 1.75f};
    size_t i;
    for (i = 0u; i < LNV_ARRAY_COUNT(scales); ++i) {
        ar_far_(1e12, scales[i]);
        ar_far_(1e13, scales[i]);
    }
}

/* ==== Drawn ================================================================================== */

#define AR_PX 400u

static uint32_t ar_px_[4][AR_PX][AR_PX];

/* Larger than this is refused (1e30): the steps of a double are so large there that a motion would not always get to its end. */
static void test_area_largest(void)
{
    static const float scales[] = {1.0f, 1.25f, 1.5f};
    static const double begins[] = {-1e30, 0.0, 1e30};
    int i, k;
    for (i = 0; i < 9; ++i) {
        static ArRig_ g;
        const double y = begins[i / 3];
        LnvScrollState st;
        LNV_REQUIRE(ar_open_(&g, 300.0f, 300.0f));
        g.scale = scales[i % 3];
        ar_area_(&g, g.area, 200.0f, 200.0f, 0.0, 1e30);
        g.says.c.y = y;
        ar_again_(&g);
        for (k = 0; k < 4; ++k) {
            const double to = k == 0 ? y + 1e30 / 3.0 : (k == 1 ? y + 5e29 : (k == 2 ? (double)INFINITY : y));
            LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, to, true));
            LNV_CHECK(ar_settle_(&g) < 1000);
            st = ar_state_(&g);
            LNV_CHECK(isfinite(st.y) && fabs(st.pos_y - fmin(to, st.max_y)) <= 1e15);
        }
        ar_close_(&g);
    }
}

/* A motion ends in time, and where it should, also far from 0 and with short frames (KI-2148). */
static void test_area_always_ends(void)
{
    static const struct { double at; float scale; int64_t frame_ns; } K[] = {
        {1e15, 3.0f, 16666667LL}, {1e18, 1.25f, 16666667LL}, {1e15, 1.25f, 4166667LL}, /* never did with fused arithmetic */
        {4.1e13, 1.25f, 1000000LL}, {5e12, 10.0f, 1000000LL}, {8.6e29, 3.0f, 1000000LL} /* nor these with any */
    };
    unsigned i, k;
    for (i = 0u; i < LNV_ARRAY_COUNT(K); ++i) {
        static ArRig_ g;
        unsigned hangs = 0u;
        double off = 0.0;
        LNV_REQUIRE(ar_open_(&g, 300.0f, 300.0f));
        g.scale = K[i].scale;
        ar_area_(&g, g.area, 200.0f, 200.0f, 0.0, 1e30);
        ar_again_(&g);
        for (k = 0u; k < 40u; ++k) {
            const double to = K[i].at * (1.0 + 0.0037 * k) + 13.37 * k;
            const double from = to - (k % 2u != 0u ? 1.0 : -1.0) * fmax(300.0 + 7.0 * k, to * 3e-15);
            int64_t ns = 0, deadline = INT64_MAX;
            LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, from, false));
            ar_frame_(&g, K[i].frame_ns);
            LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, to, true));
            for (; lnv_ui_needs_frame(g.ui, &deadline) && ns < 3000000000LL; ns += K[i].frame_ns) ar_frame_(&g, K[i].frame_ns);
            if (ns >= 3000000000LL) ++hangs;
            off = fmax(off, fabs(ar_state_(&g).pos_y - to) / fmax(1.0, to * 4e-16));
        }
        if (hangs != 0u || off > 1.0) printf("%g, %g, %d ns: %u never end, %g off\n", K[i].at, (double)K[i].scale, (int)K[i].frame_ns, hangs, off);
        LNV_CHECK(hangs == 0u && off <= 1.0);
        ar_close_(&g);
    }
}

static bool ar_gpu_open_(ArGpu_ *d, LnvContext *ctx)
{
    LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
    LnvGpuTextureDesc td;
    LnvGpuBufferDesc bd;
    memset(d, 0, sizeof(*d));
    gd.backend = LNV_GPU_BACKEND_AUTO;
    if (lnv_gpu_device_create(ctx, &gd, &d->dev) != LNV_OK) d->dev = NULL;
    if (d->dev == NULL || lnv_render2d_create(d->dev, NULL, &d->r2d) != LNV_OK) { /* this machine cannot draw */
        if (d->dev != NULL) lnv_gpu_device_destroy(d->dev);
        d->dev = NULL;
        return false;
    }
    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.width = td.height = AR_PX;
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    LNV_CHECK_OK(lnv_gpu_texture_create(d->dev, &td, NULL, &d->tex));
    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = (uint64_t)AR_PX * 2048u;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    LNV_CHECK_OK(lnv_gpu_buffer_create(d->dev, &bd, NULL, &d->rb));
    return true;
}

static void ar_gpu_close_(ArGpu_ *d)
{
    lnv_gpu_buffer_destroy(d->dev, d->rb);
    lnv_gpu_texture_destroy(d->dev, d->tex);
    lnv_render2d_destroy(d->r2d);
    lnv_gpu_device_destroy(d->dev);
}

static void ar_draw_ui_(ArRig_ *g, uint32_t (*out)[AR_PX])
{
    const ArGpu_ *d = &g->gpu;
    static unsigned char raw[AR_PX * 2048u];
    LnvRender2DTarget rt;
    LnvCanvas *canvas = NULL;
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuTextureRegion reg;
    uint32_t y;
    memset(&rt, 0, sizeof(rt));
    rt.size = (uint32_t)sizeof(rt);
    rt.texture = d->tex;
    rt.content_scale = g->scale;
    rt.load = LNV_GPU_LOAD_CLEAR;
    rt.clear_color = lnv_color8(0u, 0u, 0u, 255u);
    LNV_CHECK_OK(lnv_gpu_begin_frame(d->dev, NULL));
    LNV_CHECK_OK(lnv_render2d_begin(d->r2d, &rt, &canvas));
    LNV_CHECK_OK(lnv_ui_draw(g->ui, canvas));
    LNV_CHECK_OK(lnv_render2d_end(d->r2d, canvas, NULL));
    LNV_CHECK_OK(lnv_gpu_end_frame(d->dev));
    LNV_CHECK_OK(lnv_gpu_begin_frame(d->dev, NULL));
    LNV_CHECK_OK(lnv_gpu_acquire_command_buffer(d->dev, &cmd));
    memset(&reg, 0, sizeof(reg));
    reg.width = reg.height = AR_PX;
    lnv_gpu_cmd_copy_texture_to_buffer(cmd, d->tex, &reg, d->rb, 0u, 2048u);
    LNV_CHECK_OK(lnv_gpu_submit(d->dev, cmd));
    LNV_CHECK_OK(lnv_gpu_end_frame(d->dev));
    LNV_CHECK_OK(lnv_gpu_wait_idle(d->dev));
    LNV_CHECK_OK(lnv_gpu_buffer_read(d->dev, d->rb, 0u, raw, sizeof(raw)));
    for (y = 0u; y < AR_PX; ++y) memcpy(out[y], raw + y * 2048u, sizeof(out[y]));
}

/* Pixels that are not the same; a device that draws in software may round a colour in another way somewhere else. */
static int ar_differ_(uint32_t (*a)[AR_PX], uint32_t (*b)[AR_PX], uint32_t down)
{
    int n = 0, i;
    uint32_t x, y;
    for (y = 0u; y + down < AR_PX; ++y) {
        for (x = 0u; x < AR_PX; ++x) {
            bool other = false;
            for (i = 0; i < 32; i += 8) other = other || abs((int)(a[y + down][x] >> i & 0xFFu) - (int)(b[y][x] >> i & 0xFFu)) > 2;
            n += other ? 1 : 0;
        }
    }
    return n;
}

/* Rows look the same wherever they are, and a pixel further each pixel has moved by one. */
static void test_area_far_is_drawn(void)
{
    static const float scales[] = {1.0f, 1.5f, 1.75f};
    static const double heights[] = {1e12, 1e13};
    size_t i, k;
    int place;
    for (i = 0u; i < LNV_ARRAY_COUNT(scales); ++i) {
        for (k = 0u; k < LNV_ARRAY_COUNT(heights); ++k) {
            static ArRig_ g;
            const double px = 1.0 / (double)scales[i];
            LNV_REQUIRE(ar_open_all_(&g, (float)AR_PX, (float)AR_PX, true));
            if (g.gpu.dev == NULL) {
                ar_close_(&g);
                return;
            }
            g.scale = scales[i];
            /* As large as the texture, so that nothing but the rows is in it. */
            ar_area_(&g, g.area, (float)AR_PX, (float)AR_PX, 0.0, heights[k]);
            for (place = 0; place < 3; ++place) {
                const double to = place == 0 ? 0.0 : (place == 1 ? heights[k] * 0.5 : heights[k] - 1000.0);
                LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, to, false));
                ar_frame_(&g, AR_FRAME);
                ar_draw_ui_(&g, ar_px_[place == 0 ? 0 : 1]);
                LNV_CHECK(ar_px_[0][5][5] != ar_px_[0][(uint32_t)(15.0f * scales[i])][5]); /* there are rows */
                if (place > 0) LNV_CHECK_EQ_INT(ar_differ_(ar_px_[0], ar_px_[1], 0u), 0);
                LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, to + px, false));
                ar_frame_(&g, AR_FRAME);
                ar_draw_ui_(&g, ar_px_[2]);
                LNV_CHECK_EQ_INT(ar_differ_(ar_px_[0], ar_px_[2], 1u), 0);
            }
            ar_close_(&g);
        }
    }
}

/* ==== Where the content begins and ends ====================================================== */

static void test_area_origin(void)
{
    static ArRig_ g;
    LnvScrollState s;
    double target;
    int i;
    LNV_REQUIRE(ar_open_(&g, 300.0f, 300.0f));
    ar_area_(&g, g.area, 200.0f, 200.0f, 1000.0, 1000.0);
    g.says.c.x = -500.0;
    g.says.c.y = -300.0;
    ar_frame_(&g, AR_FRAME);
    s = ar_state_(&g);
    LNV_CHECK(s.min_x == -500.0 && s.max_x == 300.0 && s.min_y == -300.0 && s.max_y == 500.0);
    LNV_CHECK(s.pos_x == 0.0 && s.pos_y == 0.0); /* 0 is in there: it stays there */
    LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, -1000.0, 1000.0, false));
    s = ar_state_(&g);
    LNV_CHECK(s.pos_x == -500.0 && s.pos_y == 500.0 && s.x == -500.0 && s.y == 500.0);
    LNV_CHECK_EQ_U64(g.events, 1u);
    LNV_CHECK_NEAR(g.says.last.offset.x, -500.0f, 0.0f);
    LNV_CHECK_NEAR(g.says.last.delta.y, 500.0f, 0.0f);
    LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, -300.0, 450.0, false));
    LNV_CHECK_NEAR(g.says.last.delta.x, 200.0f, 0.0f);
    LNV_CHECK_NEAR(g.says.last.delta.y, -50.0f, 0.0f);
    LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, -500.0, 500.0, false));
    g.events = 1u;
    /* The first node is dragged further out: nothing moves. */
    g.says.c.x = -700.0;
    g.says.c.width = 1200.0;
    LNV_CHECK_OK(lnv_node_set_float(g.ui, g.node, LNV_PROP_OPACITY, 0.5f));
    ar_again_(&g);
    s = ar_state_(&g);
    LNV_CHECK(s.pos_x == -500.0 && s.min_x == -700.0 && s.max_x == 300.0);
    LNV_CHECK_EQ_U64(g.events, 1u);

    /* A terminal throws its oldest lines away while the content glides: the motion goes on to the same line. */
    g.says.c = lnv_scroll_content_default();
    g.says.c.height = 100000.0;
    LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, 0.0, false));
    ar_again_(&g);
    LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, 50000.0, false));
    ar_wheel_(&g, 20.0f, 20.0f, 0.0f, -3.0f, 0u, 0u);
    target = 50144.0;
    for (i = 0; i < 60; ++i) {
        const double before = ar_state_(&g).y;
        double after;
        if (i % 3 == 2) {
            g.says.c.y += 1000.0;
            g.says.c.height -= 1000.0;
            LNV_CHECK_OK(lnv_scroll_area_set_content(g.ui, g.node, &g.says.c, NULL)); /* area 0: `arrange` says the rest */
            LNV_CHECK(ar_state_(&g).y == before);
        }
        ar_frame_(&g, AR_FRAME);
        after = ar_state_(&g).y;
        LNV_CHECK(after >= before && after <= target);
        LNV_CHECK(after == floor(after));
        if (i == 1) LNV_CHECK(after > 50000.0 && after < target);
    }
    LNV_CHECK(ar_state_(&g).pos_y == target);
    /* What the view shows has been thrown away. */
    g.says.c.y = 80000.0;
    g.says.c.height = 5000.0;
    ar_again_(&g);
    LNV_CHECK(ar_state_(&g).pos_y == 80000.0);
    /* Shorter: at the end. Empty: nowhere to go. */
    LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, INFINITY, false));
    g.says.c.height = 1000.0;
    g.events = 0u;
    ar_again_(&g);
    LNV_CHECK(ar_state_(&g).pos_y == 80800.0);
    g.says.c.height = 0.0;
    ar_again_(&g);
    s = ar_state_(&g);
    LNV_CHECK(s.pos_y == 80000.0 && s.min_y == s.max_y);
    LNV_CHECK_EQ_U64(g.events, 0u); /* that is not scrolling */
    /* It begins between two pixels: from there the wheel goes to a whole one, and back to the beginning, not beside it. */
    g.scale = 1.5f;
    g.says.c.y = -100.3;
    g.says.c.height = 1000.0;
    ar_again_(&g);
    LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, -INFINITY, false));
    LNV_CHECK(ar_state_(&g).pos_y == -100.3);
    ar_wheel_(&g, 20.0f, 20.0f, 0.0f, -1.0f, 0u, 0u);
    for (i = 0; i < 5; ++i) {
        ar_frame_(&g, AR_FRAME);
        s = ar_state_(&g);
        LNV_CHECK(s.pos_y > -100.3);
        LNV_CHECK_NEAR(s.pos_y * 1.5, floor(s.pos_y * 1.5 + 0.5), 1e-6);
    }
    (void)ar_settle_(&g);
    ar_wheel_(&g, 20.0f, 20.0f, 0.0f, 5.0f, 0u, 0u);
    (void)ar_settle_(&g);
    LNV_CHECK(ar_state_(&g).pos_y == -100.3);
    ar_close_(&g);
}

static void ar_grow_(ArRig_ *g, double by)
{
    g->says.c.height += by;
    ar_dirty_(g);
    ar_frame_(g, AR_FRAME);
}

static void test_area_sticks_to_the_end(void)
{
    static ArRig_ g;
    double left;
    int i;
    LNV_REQUIRE(ar_open_(&g, 300.0f, 300.0f));
    ar_area_(&g, g.area, 200.0f, 200.0f, 1000.0, 1000.0);
    g.says.c.flags = LNV_SCROLL_STICK_BOTTOM;
    ar_frame_(&g, AR_FRAME);
    LNV_CHECK(ar_state_(&g).pos_y == 800.0); /* it begins there */
    LNV_CHECK(ar_state_(&g).pos_x == 0.0);
    ar_grow_(&g, 100.0);
    LNV_CHECK(ar_state_(&g).pos_y == 900.0);
    g.says.c.y += 60.0; /* old lines go, new ones come */
    ar_grow_(&g, 10.0);
    LNV_CHECK(ar_state_(&g).pos_y == 970.0);
    /* The view changes, too. */
    ar_size_(&g, g.node, 200.0f, 150.0f);
    ar_frame_(&g, AR_FRAME);
    LNV_CHECK(ar_state_(&g).pos_y == 1020.0);
    ar_size_(&g, g.node, 200.0f, 200.0f);
    ar_frame_(&g, AR_FRAME);
    LNV_CHECK(ar_state_(&g).pos_y == 970.0);
    /* Twice in one event. */
    g.says.c.height += 30.0;
    g.says.c.area = lnv_rect(0.0f, 0.0f, 200.0f, 200.0f);
    LNV_CHECK_OK(lnv_scroll_area_set_content(g.ui, g.node, &g.says.c, NULL));
    g.says.c.height += 30.0;
    LNV_CHECK_OK(lnv_scroll_area_set_content(g.ui, g.node, &g.says.c, NULL));
    LNV_CHECK(ar_state_(&g).pos_y == 1030.0);
    ar_frame_(&g, AR_FRAME);
    LNV_CHECK(ar_state_(&g).pos_y == 1030.0);

    /* Not when somebody reads further up. */
    ar_wheel_(&g, 20.0f, 20.0f, 0.0f, 1.0f, 0u, 0u);
    for (i = 0; i < 40; ++i) {
        ar_grow_(&g, 25.0);
        LNV_CHECK(ar_state_(&g).pos_y <= 1030.0);
    }
    LNV_CHECK(ar_state_(&g).pos_y == 982.0);
    /* On the way to the end, which goes away: it follows, and stays there. */
    LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, INFINITY, true));
    for (i = 0; i < 3; ++i) ar_frame_(&g, AR_FRAME);
    left = ar_state_(&g).max_y - ar_state_(&g).pos_y;
    LNV_CHECK(left > 10.0);
    g.says.c.height += 300.0;
    LNV_CHECK_OK(lnv_scroll_area_set_content(g.ui, g.node, &g.says.c, NULL));
    LNV_CHECK_NEAR(ar_state_(&g).max_y - ar_state_(&g).pos_y, left, 1e-6); /* as far as before */
    for (i = 0; i < 60; ++i) ar_grow_(&g, 7.0);
    LNV_CHECK(ar_state_(&g).pos_y == ar_state_(&g).max_y);
    ar_grow_(&g, 500.0);
    LNV_CHECK(ar_state_(&g).pos_y == ar_state_(&g).max_y);
    /* The same with the wheel. */
    LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, ar_state_(&g).max_y - 150.0, false));
    ar_wheel_(&g, 20.0f, 20.0f, 0.0f, -4.0f, 0u, 0u);
    for (i = 0; i < 60; ++i) ar_grow_(&g, 7.0);
    LNV_CHECK(ar_state_(&g).pos_y == ar_state_(&g).max_y);
    /* Not if it goes somewhere before the end. */
    LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, 500.0, false));
    LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, 700.0, true));
    for (i = 0; i < 60; ++i) ar_grow_(&g, 7.0);
    LNV_CHECK(ar_state_(&g).pos_y == 700.0);
    /* What fits is at its end. */
    g.says.c.height = 50.0;
    ar_grow_(&g, 0.0);
    LNV_CHECK(ar_state_(&g).pos_y == ar_state_(&g).min_y);
    ar_grow_(&g, 1000.0);
    LNV_CHECK(ar_state_(&g).pos_y == ar_state_(&g).max_y && ar_state_(&g).max_y > ar_state_(&g).min_y);
    /* Sideways, and without the flag not at all. */
    g.says.c.flags = LNV_SCROLL_STICK_RIGHT;
    LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, INFINITY, NAN, false));
    g.says.c.width += 40.0;
    ar_grow_(&g, 100.0);
    LNV_CHECK(ar_state_(&g).pos_x == 840.0 && ar_state_(&g).pos_y == ar_state_(&g).max_y - 100.0);
    ar_close_(&g);
}

/* ==== In `arrange` =========================================================================== */

static void test_area_bar_takes_room(void)
{
    static ArRig_ g;
    LnvScrollState s;
    int aspect;
    LNV_REQUIRE(ar_open_(&g, 300.0f, 300.0f));
    ar_area_(&g, g.area, 200.0f, 200.0f, 0.0, 0.0);
    LNV_CHECK_OK(lnv_node_set_enum(g.ui, g.node, LNV_PROP_SCROLL_BAR_VISIBILITY, LNV_PROP_SCROLL_BAR_VISIBILITY_AUTO));
    LNV_CHECK_OK(lnv_node_set_enum(g.ui, g.node, LNV_PROP_SCROLL_BAR_STYLE, LNV_PROP_SCROLL_BAR_STYLE_CLASSIC));
    /* Ten rows just fit; eleven do not, and then there is less room for each. */
    g.says.letters = 2000.0;
    ar_frame_(&g, AR_FRAME);
    LNV_CHECK_EQ_U64(g.says.sets, 1u);
    LNV_CHECK_NEAR(g.says.view.w, 200.0f, 0.0f);
    g.says.letters = 2100.0;
    ar_again_(&g);
    LNV_CHECK_EQ_U64(g.says.sets, 3u);
    LNV_CHECK_NEAR(g.says.view.w, 192.0f, 0.0f);
    LNV_CHECK(ar_state_(&g).max_y == 20.0);
    /* The position does not suffer from the first guess, which is too short. */
    g.says.letters = 100000.0;
    ar_again_(&g);
    LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, 1e9, false));
    s = ar_state_(&g);
    LNV_CHECK(s.pos_y == ceil(100000.0 / 192.0) * 20.0 - 200.0);
    ar_again_(&g);
    LNV_CHECK(ar_state_(&g).pos_y == s.pos_y);
    /* A picture that is less high when it is less wide: with the bar it fits, without it does not. */
    g.says.letters = 0.0;
    for (aspect = 0; aspect < 2; ++aspect) {
        LnvRect view = lnv_rect(0.0f, 0.0f, 0.0f, 0.0f);
        const uint32_t before = g.says.sets;
        g.says.aspect = aspect == 0 ? 1.02 : 0.99;
        ar_dirty_(&g);
        ar_frame_(&g, AR_FRAME);
        LNV_CHECK_EQ_U64(g.says.sets - before, aspect == 0 ? 2u : 1u);
        view = g.says.view;
        LNV_CHECK_NEAR(view.w, aspect == 0 ? 192.0f : 200.0f, 0.0f);
    }
    g.says.aspect = 0.0;
    /* One bar needs the other. */
    g.says.c.width = 201.0;
    g.says.c.height = 195.0;
    ar_again_(&g);
    LNV_CHECK(g.says.view.w == 192.0f && g.says.view.h == 192.0f);
    s = ar_state_(&g);
    LNV_CHECK(s.max_x == 9.0 && s.max_y == 3.0);
    /* The corner between them is free, and they are as round as the widget is. */
    {
        ArLooks_ l;
        LnvValue v;
        memset(&v, 0, sizeof(v));
        v.type = LNV_VALUE_CORNER_RADII;
        v.u.radii = lnv_corner_radii(5.0f);
        LNV_CHECK_OK(lnv_node_set(g.ui, g.node, LNV_PROP_CORNER_RADIUS, &v));
        l = ar_looks_(&g);
        LNV_CHECK(l.bars.shown[0] && l.bars.shown[1] && !l.bars.overlay);
        LNV_CHECK(l.bars.area[0].w == 192.0f && l.bars.area[0].h == 200.0f);
        LNV_CHECK(l.bars.area[1].w == 200.0f && l.bars.area[1].h == 192.0f);
        LNV_CHECK(l.bars.view[0] == 192.0 && l.bars.view[1] == 192.0);
        LNV_CHECK(memcmp(&l.bars.outline, &v.u.radii, sizeof(v.u.radii)) == 0);
    }
    /* Children end where the bars begin. */
    {
        const LnvUiNode_ *n = lnv_ui_get_node_(g.ui, g.node);
        LnvRect area = lnv_rect(0.0f, 0.0f, 0.0f, 0.0f);
        LNV_CHECK(lnv_uireg_class_by_slot_(g.ui, n->class_slot)->hooks->child_area(g.ui, n, &area));
        LNV_CHECK(area.w == 192.0f && area.h == 192.0f);
    }
    /* The one at the side needs the one below: 195 fit without it. */
    g.says.c.width = 195.0;
    g.says.c.height = 500.0;
    ar_again_(&g);
    LNV_CHECK(ar_state_(&g).max_x == 3.0 && ar_state_(&g).max_y == 308.0);
    /* What floats over both sides counts on both. */
    LNV_CHECK_OK(lnv_node_set_enum(g.ui, g.node, LNV_PROP_SCROLL_BAR_STYLE, LNV_PROP_SCROLL_BAR_STYLE_OVERLAY));
    LNV_CHECK_OK(ar_thickness_(&g, g.node, LNV_PROP_CONTENT_INSETS, lnv_thickness(20.0f, 25.0f, 20.0f, 25.0f)));
    g.says.c.width = 170.0;
    g.says.c.height = 170.0;
    ar_again_(&g);
    LNV_CHECK(ar_looks_(&g).bars.shown[0] && ar_looks_(&g).bars.shown[1]);
    LNV_CHECK(ar_state_(&g).max_x == 10.0 && ar_state_(&g).max_y == 20.0);
    LNV_CHECK_OK(ar_thickness_(&g, g.node, LNV_PROP_CONTENT_INSETS, lnv_thickness(0.0f, 0.0f, 0.0f, 0.0f)));
    LNV_CHECK_OK(lnv_node_set_enum(g.ui, g.node, LNV_PROP_SCROLL_BAR_STYLE, LNV_PROP_SCROLL_BAR_STYLE_CLASSIC));
    /* A first guess that there is nothing to scroll: the position is not lost, in no direction. */
    g.says.c.width = 900.0;
    g.says.c.height = 800.0;
    ar_again_(&g);
    LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, 300.0, 400.0, false));
    g.says.guess = true;
    ar_again_(&g);
    s = ar_state_(&g);
    LNV_CHECK(s.pos_x == 300.0 && s.pos_y == 400.0);
    LNV_CHECK(s.max_x == 900.0 - 192.0 && s.max_y == 800.0 - 192.0);
    ar_close_(&g);
}

/* A finger pulls the content away from its beginning, along one axis: it is drawn there, and the position stays. */
static void test_area_pulled_beyond(void)
{
    static ArRig_ g;
    LnvScrollState s;
    LnvVec2 over;
    int a;
    for (a = 0; a < 2; ++a) {
        LNV_REQUIRE(ar_open_(&g, 300.0f, 300.0f));
        ar_area_(&g, g.area, 200.0f, 200.0f, 1000.0, 1000.0);
        ar_frame_(&g, AR_FRAME);
        ar_finger_(&g, AR_DOWN, 50.0f, 50.0f, AR_FRAME);
        ar_finger_(&g, AR_MOVE, a == 0 ? 80.0f : 50.0f, a == 0 ? 50.0f : 80.0f, AR_FRAME);
        ar_finger_(&g, AR_MOVE, a == 0 ? 130.0f : 50.0f, a == 0 ? 50.0f : 130.0f, AR_FRAME);
        s = ar_state_(&g);
        over = lnv_uiscroll_over_(g.ui, g.node);
        LNV_CHECK(s.pos_x == 0.0 && s.pos_y == 0.0);
        LNV_CHECK(a == 0 ? s.x < -5.0 && s.x == (double)over.x && s.y == 0.0 : s.y < -5.0 && s.y == (double)over.y && s.x == 0.0);
        ar_finger_(&g, AR_UP, a == 0 ? 130.0f : 50.0f, a == 0 ? 50.0f : 130.0f, AR_FRAME);
        (void)ar_settle_(&g);
        s = ar_state_(&g);
        LNV_CHECK(s.x == 0.0 && s.y == 0.0);
        ar_close_(&g);
    }
}

/* A pointer far outside; a display with 1.5 pixels per DIP; and the application goes elsewhere meanwhile. */
static void test_area_follows_far(void)
{
    static ArRig_ g;
    double was;
    int i;
    LNV_REQUIRE(ar_open_(&g, 600.0f, 600.0f));
    g.scale = 1.5f;
    ar_area_(&g, g.area, 200.0f, 200.0f, 1000.0, 1e6);
    g.says.follow = true;
    ar_frame_(&g, AR_FRAME);
    ar_mouse_(&g, AR_DOWN, 100.0f, 100.0f, AR_FRAME);
    ar_mouse_(&g, AR_MOVE, 100.0f, 213.0f, AR_FRAME);
    was = ar_state_(&g).pos_y;
    for (i = 0; i < 60; ++i) {
        double at;
        ar_frame_(&g, AR_FRAME);
        at = ar_state_(&g).pos_y * 1.5;
        LNV_CHECK_NEAR(at, floor(at + 0.5), 1e-6);
    }
    LNV_CHECK_NEAR(ar_state_(&g).pos_y - was, 372.0, 1.5);
    /* A widget that scrolls in onScroll itself: no time counts twice, and none is lost. */
    g.says.aside = true;
    was = ar_state_(&g).pos_y;
    for (i = 0; i < 60; ++i) ar_frame_(&g, AR_FRAME);
    LNV_CHECK_NEAR(ar_state_(&g).pos_y - was, 372.0, 1.5);
    LNV_CHECK(ar_state_(&g).pos_x > 39.0);
    g.says.aside = false;
    ar_mouse_(&g, AR_MOVE, 100.0f, 590.0f, AR_FRAME); /* not faster than 2400 */
    was = ar_state_(&g).pos_y;
    for (i = 0; i < 60; ++i) ar_frame_(&g, AR_FRAME);
    LNV_CHECK_NEAR(ar_state_(&g).pos_y - was, 2400.0, 5.0);
    /* Somebody presses a key that goes to a line: it goes there, and then on from there. */
    ar_mouse_(&g, AR_MOVE, 100.0f, 201.0f, AR_FRAME);
    LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, 50000.0, true));
    for (i = 0; i < 60; ++i) ar_frame_(&g, AR_FRAME);
    LNV_CHECK(ar_state_(&g).pos_y >= 49990.0 && ar_state_(&g).pos_y < 50090.0);
    was = ar_state_(&g).pos_y;
    for (i = 0; i < 60; ++i) ar_frame_(&g, AR_FRAME);
    LNV_CHECK_NEAR(ar_state_(&g).pos_y - was, 84.0, 1.5);
    ar_mouse_(&g, AR_UP, 100.0f, 201.0f, AR_FRAME);
    LNV_CHECK(ar_settle_(&g) <= 1);
    ar_close_(&g);
}

/* A class that never says what it has to scroll. */
static void test_area_says_nothing(void)
{
    static ArRig_ g;
    LnvWidgetClassDesc d = lnv_widget_class_desc_default();
    LnvWidgetClassId id = 0u;
    LnvScrollState s;
    LnvSemanticInfo info = lnv_semantic_info_init();
    const double by[2] = {10.0, 10.0};
    LnvRect area = lnv_rect(1.0f, 2.0f, 3.0f, 4.0f);
    const LnvUiNode_ *n;
    const LnvUiClassHooks_ *hooks;
    LnvValue v;
    LNV_REQUIRE(ar_open_(&g, 300.0f, 300.0f));
    d.name = "Quiet";
    d.base = "ScrollArea";
    d.content = LNV_CONTENT_MULTIPLE;
    LNV_CHECK_OK(lnv_ui_register_widget(g.ui, &d, &id));
    g.node = ar_make_(&g, id, 200.0f, 200.0f);
    LNV_CHECK_OK(lnv_node_on(g.ui, g.node, LNV_UI_EVENT_SCROLL, 0u, ar_on_scroll_, &g, NULL));
    ar_frame_(&g, AR_FRAME);
    LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, 10.0, 10.0, false));
    LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, 10.0, 10.0, true));
    ar_wheel_(&g, 20.0f, 20.0f, 0.0f, -1.0f, 0u, 0u);
    ar_finger_(&g, AR_DOWN, 100.0f, 180.0f, AR_FRAME);
    ar_finger_(&g, AR_MOVE, 100.0f, 80.0f, AR_FRAME);
    ar_finger_(&g, AR_UP, 100.0f, 80.0f, AR_FRAME);
    ar_mouse_(&g, AR_DOWN, 196.0f, 100.0f, AR_FRAME);
    ar_mouse_(&g, AR_UP, 196.0f, 100.0f, AR_FRAME);
    n = lnv_ui_get_node_(g.ui, g.node);
    hooks = lnv_uireg_class_by_slot_(g.ui, n->class_slot)->hooks;
    LNV_CHECK(!hooks->child_area(g.ui, n, &area));
    LNV_CHECK(area.x == 1.0f && area.y == 2.0f && area.w == 3.0f && area.h == 4.0f);
    hooks->scroll_by(g.ui, g.node, by);
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_POINT;
    v.u.vec2 = lnv_vec2(50.0f, 50.0f);
    LNV_CHECK_OK(lnv_ui_semantic_info(g.ui, lnv_semantic_id_node(g.node), &info));
    LNV_CHECK((info.base.actions & LNV_SEM_ACTION_SCROLL) == 0u);
    LNV_CHECK_EQ_INT(lnv_ui_semantic_action_ex(g.ui, lnv_semantic_id_node(g.node), LNV_SEM_ACTION_SCROLL, &v), LNV_ERR_UNSUPPORTED);
    LNV_CHECK(ar_settle_(&g) < 100);
    s = ar_state_(&g);
    LNV_CHECK(s.pos_x == 0.0 && s.pos_y == 0.0 && s.max_x == 0.0 && s.max_y == 0.0 && s.view.w == 0.0f);
    LNV_CHECK_EQ_U64(g.events, 0u);
    ar_close_(&g);
}

/* contentInsets: the view goes under them, the position does not. */
static void test_area_insets(void)
{
    static ArRig_ g;
    LnvScrollState s;
    LnvUiScrollBars_ bars;
    int overlay;
    for (overlay = 0; overlay < 2; ++overlay) {
        const float room = overlay ? 0.0f : 8.0f;
        LNV_REQUIRE(ar_open_(&g, 300.0f, 300.0f));
        ar_area_(&g, g.area, 200.0f, 200.0f, 0.0, 1000.0);
        g.says.top = 10.0f;
        g.says.left = 40.0f;
        LNV_CHECK_OK(lnv_node_set_enum(g.ui, g.node, LNV_PROP_SCROLL_BAR_VISIBILITY, LNV_PROP_SCROLL_BAR_VISIBILITY_AUTO));
        LNV_CHECK_OK(lnv_node_set_enum(g.ui, g.node, LNV_PROP_SCROLL_BAR_STYLE,
                                       overlay ? LNV_PROP_SCROLL_BAR_STYLE_OVERLAY : LNV_PROP_SCROLL_BAR_STYLE_CLASSIC));
        LNV_CHECK_OK(ar_thickness_(&g, g.node, LNV_PROP_CONTENT_INSETS, lnv_thickness(0.0f, 30.0f, 0.0f, 20.0f)));
        ar_frame_(&g, AR_FRAME);
        s = ar_state_(&g);
        LNV_CHECK(s.view.x == 40.0f && s.view.y == 10.0f && s.view.w == 160.0f - room && s.view.h == 190.0f);
        LNV_CHECK(s.pos_y == 0.0 && s.y == -30.0 && s.max_y == 1000.0 + 50.0 - 190.0);
        memset(&bars, 0, sizeof(bars));
        lnv_uireg_class_by_id_(g.ui, g.area)->hooks->scroll_bars(g.ui, lnv_ui_get_node_(g.ui, g.node), &bars);
        LNV_CHECK(bars.area[1].x == 40.0f && bars.area[1].w == 160.0f && bars.area[1].y == 40.0f && bars.area[1].h == 140.0f);
        LNV_CHECK(bars.view[1] == 140.0 && bars.shown[1] && !bars.shown[0]);
        /* As little as needed, clear of the insets. */
        LNV_CHECK_OK(lnv_scroll_area_reveal(g.ui, g.node, NAN, 139.0, 0.0, 20.0, LNV_LIST_SCROLL_NEAREST, false));
        LNV_CHECK(ar_state_(&g).pos_y == 19.0);
        LNV_CHECK_OK(lnv_scroll_area_reveal(g.ui, g.node, NAN, 5.0, 0.0, 20.0, LNV_LIST_SCROLL_NEAREST, false));
        LNV_CHECK(ar_state_(&g).pos_y == 5.0 && ar_state_(&g).y == -25.0);
        LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, INFINITY, false));
        LNV_CHECK(1000.0 - ar_state_(&g).y == 170.0); /* the last row ends above the inset at the bottom */
        /* A bar that is further in than the edge has content on both sides, and is something to come out from under as well. */
        LNV_CHECK_OK(ar_thickness_(&g, g.node, LNV_PROP_CONTENT_INSETS, lnv_thickness(0.0f, 0.0f, 50.0f, 0.0f)));
        ar_frame_(&g, AR_FRAME);
        s = ar_state_(&g);
        LNV_CHECK(s.view.w == 160.0f);
        g.says.c.width = 160.0;
        ar_dirty_(&g);
        ar_frame_(&g, AR_FRAME);
        LNV_CHECK(ar_state_(&g).max_x == (overlay ? 50.0 : 58.0));
        ar_close_(&g);
    }
}

/* What is asked for before the first layout is there from the first frame on. */
static void test_area_before_the_first_layout(void)
{
    static ArRig_ g;
    LnvScrollState s;
    int how;
    for (how = 0; how < 8; ++how) {
        double want = 0.0;
        LNV_REQUIRE(ar_open_(&g, 300.0f, 300.0f));
        ar_area_(&g, how == 7 ? g.kid : g.area, 200.0f, 200.0f, 500.0, 1000.0);
        s = ar_state_(&g);
        LNV_CHECK(s.view.w == 0.0f && s.pos_y == 0.0 && s.max_y == 0.0 && s.size == sizeof(s));
        switch (how) {
        case 0: LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, 300.0, false)); want = 300.0; break;
        case 1: LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, INFINITY, true)); want = 800.0; break;
        case 2: LNV_CHECK_OK(lnv_scroll_area_reveal(g.ui, g.node, NAN, 600.0, 0.0, 20.0, LNV_LIST_SCROLL_END, false)); want = 420.0; break;
        case 3: LNV_CHECK_OK(lnv_scroll_area_reveal(g.ui, g.node, NAN, 600.0, 0.0, 20.0, LNV_LIST_SCROLL_CENTER, false)); want = 510.0; break;
        case 4: /* the last word counts, on each axis */
            LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, 40.0, 300.0, false));
            LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, 200.0, false));
            want = 200.0;
            break;
        case 5: /* before the end that it would stay at */
            g.says.c.flags = LNV_SCROLL_STICK_BOTTOM;
            LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, 100.0, false));
            want = 100.0;
            break;
        case 6: /* the height is only known when the bar is there: the first guess is not the end */
            LNV_CHECK_OK(lnv_node_set_enum(g.ui, g.node, LNV_PROP_SCROLL_BAR_VISIBILITY, LNV_PROP_SCROLL_BAR_VISIBILITY_AUTO));
            LNV_CHECK_OK(lnv_node_set_enum(g.ui, g.node, LNV_PROP_SCROLL_BAR_STYLE, LNV_PROP_SCROLL_BAR_STYLE_CLASSIC));
            g.says.c.width = 0.0;
            g.says.letters = 100000.0;
            LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, INFINITY, false));
            want = ceil(100000.0 / 192.0) * 20.0 - 200.0;
            break;
        default: /* what `init`, or the application, has said of the content already */
            LNV_CHECK_OK(lnv_scroll_area_set_content(g.ui, g.node, &g.says.c, NULL));
            LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, 640.0, false));
            LNV_CHECK(ar_state_(&g).pos_y == 640.0);
            want = 640.0;
            break;
        }
        LNV_CHECK(how == 7 || g.events == 0u);
        g.events = 0u;
        ar_frame_(&g, AR_FRAME);
        if (ar_state_(&g).pos_y != want) printf("%d: %f instead of %f\n", how, ar_state_(&g).pos_y, want);
        LNV_CHECK(ar_state_(&g).pos_y == want);
        LNV_CHECK(ar_state_(&g).pos_x == (how == 4 ? 40.0 : 0.0));
        LNV_CHECK_EQ_U64(g.events, 0u);
        /* It has been done then, and not once more. */
        LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, 0.0, 10.0, false));
        ar_dirty_(&g);
        ar_frame_(&g, AR_FRAME);
        LNV_CHECK(ar_state_(&g).pos_y == 10.0);
        ar_close_(&g);
    }
}

/* ==== Scrolling to something ================================================================= */

static void test_area_reveal(void)
{
    static ArRig_ g;
    int animate;
    LNV_REQUIRE(ar_open_(&g, 300.0f, 300.0f));
    ar_area_(&g, g.area, 200.0f, 200.0f, 1000.0, 1000.0);
    ar_frame_(&g, AR_FRAME);
    for (animate = 0; animate < 2; ++animate) {
#define AR_SHOWS(x, y, w, h, align, to_x, to_y)                                                              \
    do {                                                                                                     \
        LnvScrollState s_;                                                                                   \
        LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, 400.0, 400.0, false));                          \
        LNV_CHECK_OK(lnv_scroll_area_reveal(g.ui, g.node, x, y, w, h, align, animate != 0));                 \
        if (animate == 0) ar_frame_(&g, AR_FRAME);                                                           \
        else (void)ar_settle_(&g);                                                                           \
        s_ = ar_state_(&g);                                                                                  \
        if (s_.pos_x != (to_x) || s_.pos_y != (to_y)) {                                                      \
            printf("line %d: %f, %f\n", __LINE__, s_.pos_x, s_.pos_y);                                       \
            LNV_CHECK(false);                                                                                \
        }                                                                                                    \
    } while (0)
        AR_SHOWS(NAN, 450.0, 0.0, 20.0, LNV_LIST_SCROLL_NEAREST, 400.0, 400.0);
        AR_SHOWS(NAN, 390.0, 0.0, 20.0, LNV_LIST_SCROLL_NEAREST, 400.0, 390.0);
        AR_SHOWS(NAN, 590.0, 0.0, 20.0, LNV_LIST_SCROLL_NEAREST, 400.0, 410.0);
        AR_SHOWS(590.0, 390.0, 20.0, 20.0, LNV_LIST_SCROLL_NEAREST, 410.0, 390.0);
        AR_SHOWS(NAN, 450.0, 0.0, 20.0, LNV_LIST_SCROLL_START, 400.0, 450.0);
        AR_SHOWS(NAN, 450.0, 0.0, 20.0, LNV_LIST_SCROLL_CENTER, 400.0, 360.0);
        AR_SHOWS(NAN, 450.0, 0.0, 20.0, LNV_LIST_SCROLL_END, 400.0, 270.0);
        AR_SHOWS(450.0, NAN, 20.0, 0.0, LNV_LIST_SCROLL_END, 270.0, 400.0);
        /* Larger than the view: the beginning of it. */
        AR_SHOWS(NAN, 300.0, 0.0, 500.0, LNV_LIST_SCROLL_NEAREST, 400.0, 300.0);
        AR_SHOWS(NAN, 450.0, 0.0, 300.0, LNV_LIST_SCROLL_END, 400.0, 450.0);
        AR_SHOWS(NAN, 450.0, 0.0, 300.0, LNV_LIST_SCROLL_CENTER, 400.0, 450.0);
        /* Limited to what there is; `width` of an axis that is left alone does not matter. */
        AR_SHOWS(NAN, 995.0, NAN, 20.0, LNV_LIST_SCROLL_START, 400.0, 800.0);
        AR_SHOWS(-50.0, NAN, 20.0, -1.0, LNV_LIST_SCROLL_CENTER, 0.0, 400.0);
        AR_SHOWS(NAN, INFINITY, 0.0, 0.0, LNV_LIST_SCROLL_NEAREST, 400.0, 800.0);
        AR_SHOWS(NAN, -INFINITY, 0.0, 0.0, LNV_LIST_SCROLL_END, 400.0, 0.0);
        AR_SHOWS(NAN, NAN, 0.0, 0.0, LNV_LIST_SCROLL_END, 400.0, 400.0);
#undef AR_SHOWS
    }
    /* What is in view ends a glide that would take it out of there. */
    LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, 0.0, false));
    ar_wheel_(&g, 20.0f, 20.0f, 0.0f, -10.0f, 0u, 0u);
    ar_frame_(&g, AR_FRAME);
    ar_frame_(&g, AR_FRAME);
    {
        const double at = ar_state_(&g).pos_y;
        LNV_CHECK(at > 0.0 && at < 400.0);
        LNV_CHECK_OK(lnv_scroll_area_reveal(g.ui, g.node, NAN, at + 10.0, 0.0, 20.0, LNV_LIST_SCROLL_NEAREST, false));
        (void)ar_settle_(&g);
        LNV_CHECK(ar_state_(&g).pos_y == at);
    }
    ar_close_(&g);
}

/* A NaN leaves an axis alone, also one that moves: a playhead goes on while somebody scrolls through the tracks. */
static void test_area_axes_apart(void)
{
    static ArRig_ g;
    int how, i;
    for (how = 0; how < 4; ++how) { /* the same, but sideways while the application scrolls up and down */
        double x, y;
        LNV_REQUIRE(ar_open_(&g, 300.0f, 300.0f));
        ar_area_(&g, g.area, 200.0f, 200.0f, 5000.0, 5000.0);
        ar_frame_(&g, AR_FRAME);
        if ((how & 2) != 0) LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, 144.0, NAN, true));
        else ar_wheel_(&g, 20.0f, 20.0f, 3.0f, 0.0f, 0u, 0u);
        for (i = 0; i < 80; ++i) {
            ar_frame_(&g, AR_FRAME);
            if (i < 40) LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, 5.0 * (double)i, (how & 1) != 0));
        }
        x = ar_state_(&g).pos_x;
        y = ar_state_(&g).pos_y;
        if (x != 144.0 || y != 195.0) printf("sideways %d: %f, %f\n", how, x, y);
        LNV_CHECK(x == 144.0 && y == 195.0);
        ar_close_(&g);
    }
    for (how = 0; how < 4; ++how) { /* 1: scroll_to with a motion, 2: the other axis has one with a goal */
        LNV_REQUIRE(ar_open_(&g, 300.0f, 300.0f));
        ar_area_(&g, g.area, 200.0f, 200.0f, 5000.0, 5000.0);
        ar_frame_(&g, AR_FRAME);
        if ((how & 2) != 0) LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, 144.0, true));
        else ar_wheel_(&g, 20.0f, 20.0f, 0.0f, -3.0f, 0u, 0u);
        for (i = 0; i < 80; ++i) {
            ar_frame_(&g, AR_FRAME);
            if (i < 40) LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, 5.0 * (double)i, NAN, (how & 1) != 0));
            if (i == 5) LNV_CHECK(ar_state_(&g).pos_y > 0.0 && ar_state_(&g).pos_y < 144.0);
            if (i == 5 && (how & 1) == 0) LNV_CHECK(ar_state_(&g).pos_x == 25.0);
        }
        if (ar_state_(&g).pos_y != 144.0 || ar_state_(&g).pos_x != 195.0) printf("%d: %f, %f\n", how, ar_state_(&g).pos_x, ar_state_(&g).pos_y);
        LNV_CHECK(ar_state_(&g).pos_y == 144.0 && ar_state_(&g).pos_x == 195.0);
        LNV_CHECK_EQ_INT(ar_settle_(&g), 0);
        ar_close_(&g);
    }
    /* What asks for nothing disturbs nothing. */
    for (how = 0; how < 2; ++how) {
        LNV_REQUIRE(ar_open_(&g, 300.0f, 300.0f));
        ar_area_(&g, g.area, 200.0f, 200.0f, 5000.0, 5000.0);
        ar_frame_(&g, AR_FRAME);
        ar_wheel_(&g, 20.0f, 20.0f, 0.0f, -3.0f, 0u, 0u);
        ar_frame_(&g, AR_FRAME);
        ar_frame_(&g, AR_FRAME);
        LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, NAN, how != 0));
        LNV_CHECK(ar_state_(&g).pos_y > 0.0 && ar_state_(&g).pos_y < 144.0);
        LNV_CHECK(ar_settle_(&g) > 3);
        LNV_CHECK(ar_state_(&g).pos_y == 144.0);
        ar_close_(&g);
    }
    /* Without smooth motion there is none, but the position is the same. */
    LNV_REQUIRE(ar_open_(&g, 300.0f, 300.0f));
    ar_area_(&g, g.area, 200.0f, 200.0f, 5000.0, 5000.0);
    ar_frame_(&g, AR_FRAME);
    lnv_anim_driver_set_reduced_motion(lnv_ui_anim_driver(g.ui), true);
    LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, 30.0, 480.0, true));
    LNV_CHECK(ar_state_(&g).pos_x == 30.0 && ar_state_(&g).pos_y == 480.0);
    LNV_CHECK_EQ_U64(g.events, 1u);
    LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, 30.0, 480.0, false));
    LNV_CHECK_EQ_U64(g.events, 1u); /* nothing has moved */
    ar_close_(&g);
}

/* ==== Fingers ================================================================================ */

/* The code of a widget that selects with the mouse selects with a finger: it hears of a tap and of a finger that rests, and of
 * nothing that scrolls. Whether there is enough to scroll makes no difference. */
static void test_area_finger_taps_and_holds(void)
{
    static ArRig_ g;
    int fits, i;
    for (fits = 0; fits < 2; ++fits) {
        const uint32_t *heard = g.says.heard;
        LNV_REQUIRE(ar_open_(&g, 300.0f, 300.0f));
        ar_area_(&g, fits != 0 ? g.kid : g.area, 200.0f, 200.0f, 0.0, fits != 0 ? 100.0 : 1000.0);
        g.says.follow = true;
        ar_frame_(&g, AR_FRAME);
        /* A tap: all at once, when it is over. */
        ar_finger_(&g, AR_DOWN, 100.0f, 100.0f, AR_FRAME);
        ar_finger_(&g, AR_MOVE, 101.0f, 101.0f, AR_FRAME);
        LNV_CHECK_EQ_U64(heard[LNV_UI_EVENT_POINTER_DOWN], 0u);
        ar_finger_(&g, AR_UP, 101.0f, 101.0f, AR_FRAME);
        LNV_CHECK_EQ_U64(heard[LNV_UI_EVENT_POINTER_DOWN], 1u);
        LNV_CHECK_EQ_U64(heard[LNV_UI_EVENT_POINTER_UP], 1u);
        LNV_CHECK_EQ_U64(heard[LNV_UI_EVENT_CLICK], 1u);
        (void)ar_settle_(&g);
        /* A drag at once: that scrolls, or would. */
        memset(g.says.heard, 0, sizeof(g.says.heard));
        ar_finger_(&g, AR_DOWN, 100.0f, 150.0f, AR_FRAME);
        for (i = 1; i <= 10; ++i) ar_finger_(&g, AR_MOVE, 100.0f, 150.0f - 10.0f * (float)i, AR_FRAME);
        LNV_CHECK_EQ_U64(heard[LNV_UI_EVENT_POINTER_DOWN], 0u);
        LNV_CHECK_EQ_U64(heard[LNV_UI_EVENT_POINTER_MOVE], 0u);
        LNV_CHECK_EQ_U64(heard[LNV_UI_EVENT_LONG_PRESS], 0u);
        LNV_CHECK(fits != 0 ? ar_state_(&g).pos_y == 0.0 : ar_state_(&g).pos_y > 80.0);
        ar_finger_(&g, AR_UP, 100.0f, 50.0f, 200 * AR_MS);
        LNV_CHECK_EQ_U64(heard[LNV_UI_EVENT_POINTER_UP] + heard[LNV_UI_EVENT_CLICK], 0u);
        (void)ar_settle_(&g);
        /* It rests for half a second, and then selects. */
        LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, 0.0, false));
        g.events = 0u;
        ar_finger_(&g, AR_DOWN, 100.0f, 150.0f, AR_FRAME);
        ar_frame_(&g, 300 * AR_MS);
        LNV_CHECK_EQ_U64(heard[LNV_UI_EVENT_POINTER_DOWN], 0u);
        ar_frame_(&g, 300 * AR_MS);
        LNV_CHECK_EQ_U64(heard[LNV_UI_EVENT_POINTER_DOWN], 1u);
        LNV_CHECK_EQ_U64(heard[LNV_UI_EVENT_LONG_PRESS], 1u);
        for (i = 1; i <= 10; ++i) ar_finger_(&g, AR_MOVE, 100.0f, 150.0f - 10.0f * (float)i, AR_FRAME);
        LNV_CHECK_EQ_U64(heard[LNV_UI_EVENT_POINTER_MOVE], 10u);
        LNV_CHECK_NEAR(g.says.drag_at.y, 50.0f, 0.0f);
        LNV_CHECK_EQ_U64(g.events, 0u);
        ar_finger_(&g, AR_UP, 100.0f, 50.0f, AR_FRAME);
        LNV_CHECK_EQ_U64(heard[LNV_UI_EVENT_POINTER_UP], 1u);
        ar_close_(&g);
    }
}

/* What the class says it drags itself is dragged at once; everything else scrolls. */
static void test_area_touch_drag(void)
{
    static ArRig_ g;
    uint32_t axes;
    int kid, side, way, i;
    for (axes = 0u; axes < 8u; ++axes) { /* what is none of the two directions does not count */
        for (kid = 0; kid < 2; ++kid) {
            for (side = 0; side < 2; ++side) {
                for (way = 0; way < 2; ++way) {
                    const float x = side == 0 ? 80.0f : 180.0f;
                    const bool mine = side == 0 && (axes & (1u << way)) != 0u;
                    LnvScrollState s;
                    LNV_REQUIRE(ar_open_(&g, 300.0f, 300.0f));
                    ar_area_(&g, kid != 0 ? g.kid : g.area, 200.0f, 200.0f, 1000.0, 1000.0);
                    g.says.touch_drag = axes;
                    ar_frame_(&g, AR_FRAME);
                    ar_finger_(&g, AR_DOWN, x, 180.0f, AR_FRAME);
                    LNV_CHECK_EQ_U64(g.says.heard[LNV_UI_EVENT_POINTER_DOWN], 0u); /* it could still be a tap */
                    for (i = 1; i <= 6; ++i) {
                        ar_finger_(&g, AR_MOVE, way == 0 ? x - 10.0f * (float)i : x, way == 0 ? 180.0f : 180.0f - 10.0f * (float)i, AR_FRAME);
                    }
                    s = ar_state_(&g);
                    LNV_CHECK_EQ_U64(g.says.heard[LNV_UI_EVENT_POINTER_DOWN], mine ? 1u : 0u);
                    LNV_CHECK_EQ_INT(g.says.heard[LNV_UI_EVENT_POINTER_MOVE] >= 4u, mine);
                    LNV_CHECK_EQ_INT((way == 0 ? s.pos_x : s.pos_y) > 30.0, !mine);
                    LNV_CHECK(!mine || (s.pos_x == 0.0 && s.pos_y == 0.0));
                    ar_finger_(&g, AR_UP, x, 100.0f, AR_FRAME);
                    LNV_CHECK_EQ_U64(g.says.heard[LNV_UI_EVENT_POINTER_UP], mine ? 1u : 0u);
                    ar_close_(&g);
                }
            }
        }
    }
}

/* The same for a widget that does not scroll, inside of one that does. */
static void test_area_touch_drag_in_a_view(void)
{
    static ArRig_ g;
    LnvWidgetCallbacks cb = g_ar_cb;
    LnvWidgetClassDesc d = lnv_widget_class_desc_default();
    LnvWidgetClassId id = 0u;
    LnvNode view = {0u}, col = {0u}, knob = {0u};
    int side, i;
    LNV_REQUIRE(ar_open_(&g, 300.0f, 300.0f));
    cb.arrange = NULL;
    cb.draw = NULL;
    d.name = "ArKnob";
    d.base = "Panel";
    d.callbacks = &cb;
    d.state_size = sizeof(ArState_);
    LNV_CHECK_OK(lnv_ui_register_widget(g.ui, &d, &id));
    view = ar_make_(&g, LNV_WIDGET_SCROLL_VIEW, 200.0f, 200.0f);
    LNV_CHECK_OK(lnv_node_create(g.ui, LNV_WIDGET_COLUMN, &col));
    ar_size_(&g, col, 200.0f, 1000.0f);
    LNV_CHECK_OK(lnv_node_append(g.ui, view, col));
    LNV_CHECK_OK(lnv_node_create(g.ui, id, &knob));
    ar_size_(&g, knob, 200.0f, 150.0f);
    LNV_CHECK_OK(lnv_node_append(g.ui, col, knob));
    g.says.touch_drag = LNV_TOUCH_DRAG_X | LNV_TOUCH_DRAG_Y;
    ar_frame_(&g, AR_FRAME);
    for (side = 0; side < 2; ++side) {
        LnvValue v;
        memset(g.says.heard, 0, sizeof(g.says.heard));
        ar_finger_(&g, AR_DOWN, side == 0 ? 50.0f : 150.0f, 140.0f, AR_FRAME);
        LNV_CHECK_EQ_U64(g.says.heard[LNV_UI_EVENT_POINTER_DOWN], 1u); /* a canvas draws at once */
        for (i = 1; i <= 6; ++i) ar_finger_(&g, AR_MOVE, side == 0 ? 50.0f : 150.0f, 140.0f - 10.0f * (float)i, AR_FRAME);
        LNV_CHECK_OK(lnv_node_get(g.ui, view, LNV_PROP_SCROLL_OFFSET, &v));
        LNV_CHECK_EQ_INT(v.u.vec2.y > 30.0f, side == 1);
        LNV_CHECK_EQ_U64(g.says.heard[LNV_UI_EVENT_POINTER_CANCEL], side == 1 ? 1u : 0u);
        ar_finger_(&g, AR_UP, 50.0f, 80.0f, AR_FRAME);
        (void)ar_settle_(&g);
        LNV_CHECK_OK(lnv_scroll_view_scroll_to(g.ui, view, lnv_vec2(0.0f, 0.0f), false));
        ar_frame_(&g, AR_FRAME);
    }
    ar_close_(&g);
}

/* Two fingers: the class gets the pinch in its `event`, like one that extends nothing. */
static void test_area_pinch(void)
{
    static ArRig_ g;
    int wants, i;
    for (wants = 0; wants < 2; ++wants) {
        LnvEvent ev;
        LNV_REQUIRE(ar_open_(&g, 300.0f, 300.0f));
        ar_area_(&g, g.kid, 200.0f, 200.0f, 1000.0, 1000.0);
        g.says.handles = wants != 0 ? LNV_UI_EVENT_PINCH : 0u;
        ar_frame_(&g, AR_FRAME);
        ar_finger_(&g, AR_DOWN, 100.0f, 90.0f, AR_FRAME);
        memset(&ev, 0, sizeof(ev));
        ev.u.pointer.pointer_type = LNV_POINTER_TOUCH;
        ev.u.pointer.pointer_id = 8u;
        ev.u.pointer.button = LNV_BUTTON_LEFT;
        ev.u.pointer.buttons = LNV_BUTTON_MASK(LNV_BUTTON_LEFT);
        ev.u.pointer.x = 100.0f;
        for (i = 0; i < 8; ++i) {
            ev.type = i == 0 ? LNV_EVENT_POINTER_DOWN : LNV_EVENT_POINTER_MOVE;
            ev.timestamp_ns = g.t + AR_FRAME;
            ev.u.pointer.y = 110.0f + 8.0f * (float)i;
            LNV_CHECK_OK(lnv_ui_push_event(g.ui, &ev));
            ar_frame_(&g, AR_FRAME);
        }
        LNV_CHECK_EQ_INT(g.says.heard[LNV_UI_EVENT_PINCH] > 3u, wants != 0);
        LNV_CHECK_EQ_INT(ar_state_(&g).pos_y > 0.0 || lnv_uiscroll_over_(g.ui, g.node).y != 0.0f, wants == 0);
        ar_close_(&g);
    }
}

/* ==== The wheel ============================================================================== */

static LnvVec2 ar_rolls_(ArRig_ *g, float dx, float dy, uint32_t flags, LnvKeyMods mods)
{
    LnvScrollState a, b;
    LNV_CHECK_OK(lnv_scroll_area_scroll_to(g->ui, g->node, 1000.0, 1000.0, false));
    ar_frame_(g, AR_FRAME);
    a = ar_state_(g);
    ar_wheel_(g, 20.0f, 20.0f, dx, dy, flags, mods);
    (void)ar_settle_(g);
    ar_frame_(g, AR_FRAME);
    (void)ar_settle_(g);
    b = ar_state_(g);
    return lnv_vec2((float)(b.pos_x - a.pos_x), (float)(b.pos_y - a.pos_y));
}

#define AR_ROLLS(dx, dy, flags, mods, to_x, to_y)                                              \
    do {                                                                                       \
        const LnvVec2 by_ = ar_rolls_(&g, dx, dy, flags, mods);                                \
        if (fabsf(by_.x - (to_x)) > 1e-3f || fabsf(by_.y - (to_y)) > 1e-3f) {                  \
            printf("line %d: by %.3f, %.3f\n", __LINE__, (double)by_.x, (double)by_.y);        \
            LNV_CHECK(false);                                                                  \
        }                                                                                      \
    } while (0)

static void test_area_wheel_directions(void)
{
    static ArRig_ g;
    LNV_REQUIRE(ar_open_(&g, 300.0f, 300.0f));
    ar_area_(&g, g.area, 200.0f, 100.0f, 5000.0, 5000.0);
    ar_frame_(&g, AR_FRAME);
    AR_ROLLS(0.0f, -1.0f, 0u, 0u, 0.0f, 48.0f);
    AR_ROLLS(0.0f, -1.0f, 0u, LNV_MOD_SHIFT, 48.0f, 0.0f);
    AR_ROLLS(1.0f, 0.0f, 0u, 0u, 48.0f, 0.0f);
    AR_ROLLS(7.0f, -9.0f, LNV_WHEEL_PRECISE, 0u, 7.0f, 9.0f);
    AR_ROLLS(0.0f, -9.0f, 0u, 0u, 0.0f, 90.0f); /* no more than most of the view at once */
    /* Sideways: the wheel, not the fingers on a touchpad. */
    g.says.c.flags = LNV_SCROLL_WHEEL_SIDEWAYS;
    ar_again_(&g);
    AR_ROLLS(0.0f, -1.0f, 0u, 0u, 48.0f, 0.0f);
    AR_ROLLS(0.0f, -1.0f, 0u, LNV_MOD_SHIFT, 0.0f, 48.0f);
    AR_ROLLS(1.0f, 0.0f, 0u, LNV_MOD_SHIFT, 0.0f, 48.0f); /* macOS turns it itself with Shift down */
    AR_ROLLS(1.0f, 0.0f, 0u, 0u, 48.0f, 0.0f);
    AR_ROLLS(7.0f, -9.0f, LNV_WHEEL_PRECISE, 0u, 7.0f, 9.0f);
    AR_ROLLS(0.0f, -9.0f, LNV_WHEEL_PRECISE, 0u, 0.0f, 9.0f);
    AR_ROLLS(0.0f, -9.0f, 0u, 0u, 180.0f, 0.0f);
    AR_ROLLS(0.0f, -9.0f, 0u, LNV_MOD_SHIFT, 0.0f, 90.0f);
    /* Nothing but sideways to go. */
    g.says.c.flags = 0u;
    g.says.c.height = 50.0;
    ar_again_(&g);
    AR_ROLLS(0.0f, -1.0f, 0u, 0u, 48.0f, 0.0f);
    AR_ROLLS(0.0f, -9.0f, LNV_WHEEL_PRECISE, 0u, 9.0f, 0.0f);
    AR_ROLLS(0.0f, -9.0f, 0u, 0u, 180.0f, 0.0f);
    /* Nothing but up and down. */
    g.says.c.height = 5000.0;
    g.says.c.width = 50.0;
    ar_again_(&g);
    AR_ROLLS(1.0f, 0.0f, 0u, 0u, 0.0f, 0.0f);
    AR_ROLLS(7.0f, -9.0f, LNV_WHEEL_PRECISE, 0u, 0.0f, 9.0f);
    /* The widget comes first. */
    g.says.handles = LNV_UI_EVENT_POINTER_WHEEL;
    AR_ROLLS(0.0f, -1.0f, 0u, 0u, 0.0f, 0.0f);
    ar_close_(&g);
}

/* Ctrl and the wheel, as in RFC-0043 §11.3: what is under the pointer stays there, in every frame. */
static void test_area_zooms(void)
{
    static ArRig_ g;
    LnvScrollState s;
    int i;
    double under;
    LNV_REQUIRE(ar_open_(&g, 300.0f, 300.0f));
    ar_area_(&g, g.kid, 200.0f, 200.0f, 0.0, 1000.0);
    g.says.top = 30.0f;
    ar_frame_(&g, AR_FRAME);
    LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, 300.0, false));
    ar_frame_(&g, AR_FRAME);
    under = 300.0 + (110.0 - 30.0);
    for (i = 0; i < 10; ++i) {
        ar_wheel_(&g, 20.0f, 110.0f, 0.0f, 1.0f, 0u, LNV_MOD_CTRL);
        ar_frame_(&g, AR_FRAME);
        under *= 2.0;
        s = ar_state_(&g);
        LNV_CHECK_NEAR(s.y + (110.0 - 30.0), under, 0.0);
        LNV_CHECK_EQ_INT(ar_settle_(&g), 0);
    }
    LNV_CHECK_EQ_U64(g.says.zooms, 10u);
    ar_close_(&g);
}

/* The view of the area is itself only seen in part: what is around it scrolls as well, by what is still missing then. And a child
 * that is under the header is not there. */
static void test_area_into_view_through_both(void)
{
    static ArRig_ g;
    LnvNode outer = {0u}, col = {0u}, tail = {0u}, child = {0u};
    LnvRect r;
    int animate;
    for (animate = 0; animate < 2; ++animate) {
        LNV_REQUIRE(ar_open_(&g, 600.0f, 600.0f));
        outer = ar_make_(&g, LNV_WIDGET_SCROLL_VIEW, 250.0f, 100.0f);
        LNV_CHECK_OK(lnv_node_set_enum(g.ui, outer, LNV_PROP_SCROLL_X, LNV_PROP_SCROLL_X_AUTO));
        ar_area_(&g, g.area, 400.0f, 300.0f, 1000.0, 1000.0);
        LNV_CHECK_OK(lnv_node_create(g.ui, LNV_WIDGET_COLUMN, &col)); /* with more beside and below: the end is not the place */
        LNV_CHECK_OK(lnv_node_append(g.ui, outer, col));
        LNV_CHECK_OK(lnv_node_append(g.ui, col, g.node));
        LNV_CHECK_OK(lnv_node_create(g.ui, LNV_WIDGET_COLUMN, &tail));
        ar_size_(&g, tail, 900.0f, 800.0f);
        LNV_CHECK_OK(lnv_node_append(g.ui, col, tail));
        LNV_CHECK_OK(lnv_node_create(g.ui, LNV_WIDGET_TEXT_FIELD, &child));
        LNV_CHECK_OK(lnv_node_append(g.ui, g.node, child));
        g.says.child = child;
        g.says.child_rect = lnv_rect(700.0f, 900.0f, 100.0f, 30.0f);
        ar_frame_(&g, AR_FRAME);
        LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, 50.0, 60.0, false));
        ar_frame_(&g, AR_FRAME);
        LNV_CHECK_OK(lnv_node_scroll_into_view(g.ui, child, animate != 0));
        ar_frame_(&g, AR_FRAME);
        (void)ar_settle_(&g);
        LNV_CHECK(ar_state_(&g).pos_x == 400.0 && ar_state_(&g).pos_y == 630.0);
        r = lnv_node_window_bounds(g.ui, child);
        if (r.x != 150.0f || r.y != 70.0f) printf("%d: at %f, %f\n", animate, (double)r.x, (double)r.y);
        LNV_CHECK(r.x == 150.0f && r.y == 70.0f);
        LNV_CHECK_EQ_U64(lnv_ui_hit_test(g.ui, lnv_vec2(200.0f, 85.0f)).id, child.id);
        ar_close_(&g);
    }
    LNV_REQUIRE(ar_open_(&g, 300.0f, 300.0f));
    ar_area_(&g, g.area, 200.0f, 200.0f, 200.0, 1000.0);
    g.says.top = 20.0f;
    LNV_CHECK_OK(lnv_node_create(g.ui, LNV_WIDGET_TEXT_FIELD, &child));
    LNV_CHECK_OK(lnv_node_append(g.ui, g.node, child));
    g.says.child = child;
    g.says.child_rect = lnv_rect(0.0f, 0.0f, 100.0f, 60.0f);
    ar_frame_(&g, AR_FRAME);
    LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, 30.0, false));
    ar_frame_(&g, AR_FRAME);
    LNV_CHECK_EQ_U64(lnv_ui_hit_test(g.ui, lnv_vec2(50.0f, 25.0f)).id, child.id);
    LNV_CHECK_EQ_U64(lnv_ui_hit_test(g.ui, lnv_vec2(50.0f, 15.0f)).id, g.node.id);
    ar_close_(&g);
}

/* A ScrollView inside gets the wheel first, and what is around the area when that is at its end. */
static void test_area_nested(void)
{
    static ArRig_ g;
    LnvNode outer = {0u}, col = {0u}, inner = {0u}, tall = {0u};
    LnvValue v;
    LNV_REQUIRE(ar_open_(&g, 300.0f, 300.0f));
    outer = ar_make_(&g, LNV_WIDGET_SCROLL_VIEW, 250.0f, 250.0f);
    LNV_CHECK_OK(lnv_node_create(g.ui, LNV_WIDGET_COLUMN, &col));
    LNV_CHECK_OK(lnv_node_append(g.ui, outer, col));
    ar_area_(&g, g.area, 200.0f, 200.0f, 0.0, 300.0);
    LNV_CHECK_OK(lnv_node_append(g.ui, col, g.node));
    LNV_CHECK_OK(lnv_node_create(g.ui, LNV_WIDGET_COLUMN, &tall));
    ar_size_(&g, tall, 10.0f, 500.0f);
    LNV_CHECK_OK(lnv_node_append(g.ui, col, tall));
    LNV_CHECK_OK(lnv_node_create(g.ui, LNV_WIDGET_SCROLL_VIEW, &inner));
    LNV_CHECK_OK(lnv_node_create(g.ui, LNV_WIDGET_COLUMN, &tall));
    ar_size_(&g, tall, 10.0f, 130.0f);
    LNV_CHECK_OK(lnv_node_append(g.ui, inner, tall));
    LNV_CHECK_OK(lnv_node_append(g.ui, g.node, inner));
    g.says.child = inner;
    g.says.child_rect = lnv_rect(0.0, 0.0, 100.0f, 100.0f);
    ar_frame_(&g, AR_FRAME);
    /* 30 of the inner one, then the area, then the outer one. */
    ar_wheel_(&g, 20.0f, 20.0f, 0.0f, -30.0f, LNV_WHEEL_PRECISE, 0u);
    ar_frame_(&g, AR_FRAME);
    LNV_CHECK_OK(lnv_node_get(g.ui, inner, LNV_PROP_SCROLL_OFFSET, &v));
    LNV_CHECK_NEAR(v.u.vec2.y, 30.0f, 0.0f);
    LNV_CHECK(ar_state_(&g).pos_y == 0.0);
    LNV_CHECK_EQ_U64(g.events, 0u);
    LNV_CHECK_EQ_U64(g.says.heard[LNV_UI_EVENT_SCROLL], 1u); /* that of the inner one comes by */
    ar_wheel_(&g, 20.0f, 20.0f, 0.0f, -40.0f, LNV_WHEEL_PRECISE, 0u);
    ar_frame_(&g, AR_FRAME);
    LNV_CHECK(ar_state_(&g).pos_y == 40.0);
    LNV_CHECK_NEAR(lnv_node_bounds(g.ui, inner).y, -40.0f, 0.0f); /* children move along */
    ar_wheel_(&g, 150.0f, 20.0f, 0.0f, -400.0f, LNV_WHEEL_PRECISE, 0u);
    ar_frame_(&g, AR_FRAME);
    LNV_CHECK(ar_state_(&g).pos_y == 100.0);
    LNV_CHECK_OK(lnv_node_get(g.ui, outer, LNV_PROP_SCROLL_OFFSET, &v));
    LNV_CHECK_NEAR(v.u.vec2.y, 0.0f, 0.0f);
    ar_wheel_(&g, 150.0f, 20.0f, 0.0f, -25.0f, LNV_WHEEL_PRECISE, 0u);
    ar_frame_(&g, AR_FRAME);
    LNV_CHECK_OK(lnv_node_get(g.ui, outer, LNV_PROP_SCROLL_OFFSET, &v));
    LNV_CHECK_NEAR(v.u.vec2.y, 25.0f, 0.0f);
    ar_close_(&g);
}

/* lnv_node_scroll_into_view and the on-screen keyboard take a ScrollArea for something that scrolls. */
static void test_area_child_into_view(void)
{
    static ArRig_ g;
    LnvNode child = {0u};
    static ArSays_ quiet;
    LnvNode other = {0u};
    LnvUiSafeInsets in = lnv_ui_safe_insets_default();
    LnvScrollState s = lnv_scroll_state_init();
    LnvRect r;
    int animate;
    LNV_REQUIRE(ar_open_(&g, 300.0f, 300.0f));
    ar_area_(&g, g.area, 200.0f, 280.0f, 400.0, 1000.0);
    g.says.top = 20.0f;
    g.says.left = 30.0f;
    LNV_CHECK_OK(ar_thickness_(&g, g.node, LNV_PROP_MARGIN, lnv_thickness(10.0f, 5.0f, 0.0f, 0.0f)));
    memset(&quiet, 0, sizeof(quiet));
    quiet.c = lnv_scroll_content_default();
    quiet.c.height = 1000.0;
    g_ar_says = &quiet;
    LNV_CHECK_OK(lnv_node_create(g.ui, g.area, &other));
    ar_bare_(&g, other);
    ar_size_(&g, other, 100.0f, 100.0f);
    LNV_CHECK_OK(lnv_node_append(g.ui, lnv_ui_root(g.ui), other));
    LNV_CHECK_OK(lnv_node_create(g.ui, LNV_WIDGET_TEXT_FIELD, &child));
    LNV_CHECK_OK(lnv_node_append(g.ui, g.node, child));
    g.says.child = child;
    g.says.child_rect = lnv_rect(250.0f, 600.0f, 100.0f, 30.0f);
    ar_frame_(&g, AR_FRAME);
    for (animate = 0; animate < 2; ++animate) {
        LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, 0.0, 0.0, false));
        ar_frame_(&g, AR_FRAME);
        LNV_CHECK_OK(lnv_node_scroll_into_view(g.ui, child, animate != 0));
        LNV_CHECK_EQ_INT(ar_state_(&g).pos_y == 370.0, animate == 0);
        ar_frame_(&g, AR_FRAME);
        (void)ar_settle_(&g);
        LNV_CHECK(ar_state_(&g).pos_x == 180.0 && ar_state_(&g).pos_y == 370.0);
        r = lnv_node_bounds(g.ui, child);
        LNV_CHECK(r.x == 100.0f && r.y == 250.0f);
    }
    LNV_CHECK_OK(lnv_node_scroll_into_view(g.ui, child, false));
    LNV_CHECK(ar_state_(&g).pos_y == 370.0);

    /* The keyboard covers the lower half: there is that much more to scroll, until it is gone again. */
    LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, 720.0, false));
    g.says.child_rect.y = 960.0f;
    LNV_CHECK_OK(lnv_node_focus(g.ui, child, LNV_FOCUS_PROGRAM));
    ar_again_(&g);
    ar_again_(&g);
    LNV_CHECK(ar_state_(&g).pos_y == 720.0);
    in.ime = lnv_thickness(0.0f, 0.0f, 0.0f, 150.0f);
    in.ime_visible = true;
    LNV_CHECK_OK(lnv_ui_set_safe_insets(g.ui, &in));
    ar_frame_(&g, AR_FRAME);
    ar_frame_(&g, AR_FRAME);
    LNV_CHECK(ar_state_(&g).max_y == 740.0 + 150.0);
    LNV_CHECK_OK(lnv_scroll_area_state(g.ui, other, &s));
    LNV_CHECK(s.max_y == 900.0); /* the other one has no more than before */
    r = lnv_node_window_bounds(g.ui, child);
    LNV_CHECK(r.y + r.h <= 300.0f - 150.0f + 30.0f && r.y > 20.0f);
    LNV_CHECK(ar_state_(&g).pos_y > 740.0);
    in = lnv_ui_safe_insets_default();
    LNV_CHECK_OK(lnv_ui_set_safe_insets(g.ui, &in));
    ar_frame_(&g, AR_FRAME);
    ar_frame_(&g, AR_FRAME);
    LNV_CHECK(ar_state_(&g).pos_y == 740.0 && ar_state_(&g).max_y == 740.0);
    ar_close_(&g);
}

/* ==== Following the pointer ================================================================== */

static void test_area_follows_the_pointer(void)
{
    static ArRig_ g;
    double slow, fast, was;
    uint32_t selected;
    int touch, i;
    int64_t deadline;
    for (touch = 0; touch < 2; ++touch) {
#define AR_AT(type, x, y, dt) (touch != 0 ? ar_finger_(&g, type, x, y, dt) : ar_mouse_(&g, type, x, y, dt))
        LNV_REQUIRE(ar_open_(&g, 600.0f, 600.0f));
        ar_area_(&g, touch != 0 ? g.kid : g.area, 200.0f, 200.0f, 1000.0, 10000.0);
        g.says.top = 20.0f;
        g.says.follow = true;
        lnv_anim_driver_set_reduced_motion(lnv_ui_anim_driver(g.ui), touch != 0); /* that is no decoration */
        ar_frame_(&g, AR_FRAME);
        AR_AT(AR_DOWN, 100.0f, 100.0f, AR_FRAME);
        if (touch != 0) ar_frame_(&g, 600 * AR_MS);
        AR_AT(AR_MOVE, 100.0f, 180.0f, AR_FRAME);
        LNV_CHECK_EQ_INT(ar_settle_(&g), 0); /* inside nothing happens */
        LNV_CHECK_EQ_U64(g.says.selected, 0u);
        /* 13 below, 6.2 in a frame: it goes on without a further move, in whole pixels, and the class hears of each step. */
        AR_AT(AR_MOVE, 100.0f, 213.0f, AR_FRAME);
        was = ar_state_(&g).pos_y;
        g.events = 0u;
        selected = g.says.selected;
        for (i = 0; i < 60; ++i) {
            LNV_CHECK(lnv_ui_needs_frame(g.ui, &deadline));
            ar_frame_(&g, AR_FRAME);
            LNV_CHECK(ar_state_(&g).pos_y == floor(ar_state_(&g).pos_y));
        }
        slow = ar_state_(&g).pos_y - was;
        LNV_CHECK_NEAR(slow, 372.0, 1.5); /* 60 and 24 for each DIP, in a second */
        LNV_CHECK(ar_state_(&g).pos_x == 0.0);
        LNV_CHECK_EQ_U64(g.says.selected - selected, g.events);
        LNV_CHECK(g.events >= 59u);
        /* Further out: faster. */
        AR_AT(AR_MOVE, 100.0f, 250.0f, AR_FRAME);
        was = ar_state_(&g).pos_y;
        for (i = 0; i < 60; ++i) ar_frame_(&g, AR_FRAME);
        fast = ar_state_(&g).pos_y - was;
        LNV_CHECK_NEAR(fast, 1260.0, 2.0);
        /* After a while without a frame there is no jump. */
        was = ar_state_(&g).pos_y;
        ar_frame_(&g, 5000 * AR_MS);
        LNV_CHECK_NEAR(ar_state_(&g).pos_y - was, 126.0, 1.0);
        /* Above it, where the header is, and to the right. */
        AR_AT(AR_MOVE, 230.0f, 10.0f, AR_FRAME);
        was = ar_state_(&g).pos_y;
        ar_frame_(&g, 100 * AR_MS);
        LNV_CHECK_NEAR(ar_state_(&g).pos_y - was, -30.0, 1.0);
        LNV_CHECK_NEAR(ar_state_(&g).pos_x, 78.0 + 13.0, 2.0);
        AR_AT(AR_MOVE, 213.0f, 100.0f, AR_FRAME); /* 6.2 in a frame, sideways */
        was = ar_state_(&g).pos_x;
        for (i = 0; i < 60; ++i) ar_frame_(&g, AR_FRAME);
        LNV_CHECK_NEAR(ar_state_(&g).pos_x - was, 372.0, 1.5);
        /* Inside for a while, and out again: that begins anew. */
        AR_AT(AR_MOVE, 100.0f, 100.0f, AR_FRAME);
        (void)ar_settle_(&g);
        ar_frame_(&g, 1000 * AR_MS);
        was = ar_state_(&g).pos_x;
        AR_AT(AR_MOVE, 213.0f, 100.0f, AR_FRAME);
        LNV_CHECK_NEAR(ar_state_(&g).pos_x - was, 6.0, 1.5);
        AR_AT(AR_MOVE, 230.0f, 10.0f, AR_FRAME);
        /* The wheel meanwhile: then it goes on. */
        ar_wheel_(&g, 100.0f, 100.0f, 0.0f, 1.0f, 0u, 0u);
        for (i = 0; i < 60; ++i) ar_frame_(&g, AR_FRAME);
        LNV_CHECK(lnv_ui_needs_frame(g.ui, &deadline));
        /* Nor does an application that scrolls sideways in every frame stop it. */
        was = ar_state_(&g).pos_y;
        for (i = 0; i < 30; ++i) {
            LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, (double)(100 + i), ar_state_(&g).pos_y, false));
            ar_frame_(&g, AR_FRAME);
        }
        LNV_CHECK_NEAR(was - ar_state_(&g).pos_y, 150.0, 5.5);
        /* Back inside: it stops there. */
        AR_AT(AR_MOVE, 100.0f, 100.0f, AR_FRAME);
        was = ar_state_(&g).pos_y;
        LNV_CHECK(ar_settle_(&g) <= 1);
        LNV_CHECK(ar_state_(&g).pos_y == was);
        /* To the end, where nothing asks for frames any more. */
        LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, 0.0, INFINITY, false));
        LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, ar_state_(&g).max_y - 50.0, false));
        AR_AT(AR_MOVE, 100.0f, 300.0f, AR_FRAME);
        LNV_CHECK(ar_settle_(&g) < 10);
        LNV_CHECK(ar_state_(&g).pos_y == ar_state_(&g).max_y);
        /* Released out there: not a pixel further. */
        AR_AT(AR_MOVE, 100.0f, -100.0f, AR_FRAME);
        ar_frame_(&g, AR_FRAME);
        LNV_CHECK(ar_state_(&g).pos_y < ar_state_(&g).max_y);
        was = ar_state_(&g).pos_y;
        AR_AT(AR_UP, 100.0f, -100.0f, AR_FRAME);
        LNV_CHECK(ar_settle_(&g) <= 1);
        LNV_CHECK(ar_state_(&g).pos_y == was);
        /* Up to the beginning, which is not at 0. */
        g.says.c.y = -500.0;
        ar_dirty_(&g);
        LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, 0.0, false));
        ar_frame_(&g, AR_FRAME);
        LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, -450.0, false));
        AR_AT(AR_DOWN, 100.0f, 100.0f, AR_FRAME);
        if (touch != 0) ar_frame_(&g, 600 * AR_MS);
        AR_AT(AR_MOVE, 100.0f, -100.0f, AR_FRAME);
        LNV_CHECK(ar_settle_(&g) < 10);
        LNV_CHECK(ar_state_(&g).pos_y == -500.0);
        AR_AT(AR_UP, 100.0f, -100.0f, AR_FRAME);
        ar_close_(&g);
#undef AR_AT
    }
}

static void test_area_follow_wrongly(void)
{
    static ArRig_ g;
    LnvUiEvent e;
    LnvEvent in;
    LnvNode other;
    LNV_REQUIRE(ar_open_(&g, 300.0f, 300.0f));
    ar_area_(&g, g.area, 200.0f, 200.0f, 0.0, 1000.0);
    other = ar_make_(&g, LNV_WIDGET_STACK, 10.0f, 10.0f);
    ar_frame_(&g, AR_FRAME);
    memset(&e, 0, sizeof(e));
    memset(&in, 0, sizeof(in));
    in.type = LNV_EVENT_POINTER_MOVE;
    e.type = LNV_UI_EVENT_POINTER_MOVE;
    e.input = &in;
    e.target = e.current = g.node;
    e.position = lnv_vec2(10.0f, 500.0f);
    LNV_CHECK_EQ_INT(lnv_scroll_area_follow_pointer(g.ui, g.node, &e), LNV_ERR_PRECONDITION); /* not captured */
    LNV_CHECK(strstr(lnv_context_last_error(g.ctx), "captured") != NULL);
    LNV_CHECK_EQ_INT(lnv_scroll_area_follow_pointer(g.ui, g.node, NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_scroll_area_follow_pointer(NULL, g.node, &e), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_scroll_area_follow_pointer(g.ui, other, &e), LNV_ERR_INVALID_ARGUMENT);
    e.current = other;
    LNV_CHECK_EQ_INT(lnv_scroll_area_follow_pointer(g.ui, g.node, &e), LNV_ERR_INVALID_ARGUMENT);
    e.current = g.node;
    e.type = LNV_UI_EVENT_KEY_DOWN;
    LNV_CHECK_EQ_INT(lnv_scroll_area_follow_pointer(g.ui, g.node, &e), LNV_ERR_INVALID_ARGUMENT);
    e.type = LNV_UI_EVENT_POINTER_MOVE;
    e.input = NULL;
    LNV_CHECK_EQ_INT(lnv_scroll_area_follow_pointer(g.ui, g.node, &e), LNV_ERR_INVALID_ARGUMENT);
    e.input = &in;
    e.position.y = NAN;
    LNV_CHECK_EQ_INT(lnv_scroll_area_follow_pointer(g.ui, g.node, &e), LNV_ERR_INVALID_ARGUMENT);
    e.position.y = 500.0f;
    e.type = LNV_UI_EVENT_POINTER_UP; /* ends it, and that is right in any case */
    LNV_CHECK_OK(lnv_scroll_area_follow_pointer(g.ui, g.node, &e));
    lnv_node_destroy(g.ui, g.node);
    LNV_CHECK_EQ_INT(lnv_scroll_area_follow_pointer(g.ui, g.node, &e), LNV_ERR_STALE_HANDLE);
    ar_close_(&g);
}

/* Something is dragged to the edge of the widget: it scrolls like a list. */
static void test_area_scrolls_under_a_drag(void)
{
    static ArRig_ g;
    LnvUiDragDesc d;
    double was;
    int i;
    LNV_REQUIRE(ar_open_(&g, 300.0f, 300.0f));
    ar_area_(&g, g.area, 200.0f, 200.0f, 0.0, 5000.0);
    LNV_CHECK_OK(lnv_ui_enable_drag_drop(g.ui, NULL));
    ar_frame_(&g, AR_FRAME);
    d = lnv_ui_drag_desc_default();
    d.flags = LNV_UI_DRAG_STAY_INSIDE | LNV_UI_DRAG_NO_PREVIEW;
    d.allowed = LNV_DRAG_ACTION_MOVE;
    d.local_type = "row";
    d.local = &g;
    g.says.start_drag = &d;
    ar_mouse_(&g, AR_DOWN, 100.0f, 100.0f, AR_FRAME);
    ar_mouse_(&g, AR_MOVE, 100.0f, 130.0f, AR_FRAME);
    LNV_CHECK(g.ui->drag != NULL && g.ui->drag->has_pointer);
    ar_mouse_(&g, AR_MOVE, 100.0f, 199.0f, AR_FRAME);
    was = ar_state_(&g).pos_y;
    for (i = 0; i < 30; ++i) ar_frame_(&g, AR_FRAME);
    LNV_CHECK(ar_state_(&g).pos_y - was > 400.0);
    ar_mouse_(&g, AR_UP, 100.0f, 199.0f, AR_FRAME);
    was = ar_state_(&g).pos_y;
    (void)ar_settle_(&g);
    LNV_CHECK(ar_state_(&g).pos_y == was);
    ar_close_(&g);
}

/* ==== A screen reader ======================================================================== */

static uint32_t ar_virtual_(const LnvWidgetSelf *self, uint32_t *out_sub_ids, uint32_t max)
{
    LnvScrollState s = lnv_scroll_state_init();
    uint32_t i, first;
    LNV_CHECK_OK(lnv_scroll_area_state(self->ui, self->node, &s));
    first = (uint32_t)(s.pos_y / (double)AR_ROW) + 1u;
    for (i = 0u; i < 10u && i < max; ++i) out_sub_ids[i] = first + i;
    return 10u;
}

static float g_ar_percent; /* >= 0: the class says it itself */

static LnvResult ar_info_(const LnvWidgetSelf *self, uint32_t sub_id, LnvSemanticInfo *io)
{
    LNV_UNUSED(self);
    if (sub_id != 0u) io->base.role = LNV_ROLE_LIST_ITEM;
    else if (g_ar_percent >= 0.0f) io->scroll_v_percent = g_ar_percent;
    return LNV_OK;
}

typedef struct ArTold_ {
    LnvNode node;
    uint32_t structure, value;
} ArTold_;

static void ar_observe_(LnvUi *ui, const LnvSemanticEvent *events, uint32_t count, void *user)
{
    ArTold_ *t = (ArTold_ *)user;
    uint32_t i;
    LNV_UNUSED(ui);
    for (i = 0u; i < count; ++i) {
        if (events[i].id.node.id != t->node.id) continue;
        t->structure += events[i].kind == LNV_SEM_EVENT_STRUCTURE_CHANGED ? 1u : 0u;
        t->value += events[i].kind == LNV_SEM_EVENT_VALUE_CHANGED ? 1u : 0u;
    }
}

/* What contentInsets keep free is not where a child is shown, nor does it count as being further on. */
static void test_area_child_into_view_with_insets(void)
{
    static ArRig_ g;
    LnvNode child = {0u};
    LnvRect at;
    LNV_REQUIRE(ar_open_(&g, 300.0f, 300.0f));
    ar_area_(&g, g.area, 200.0f, 200.0f, 1000.0, 1000.0);
    LNV_CHECK_OK(ar_thickness_(&g, g.node, LNV_PROP_CONTENT_INSETS, lnv_thickness(20.0f, 30.0f, 0.0f, 0.0f)));
    LNV_CHECK_OK(lnv_node_create(g.ui, LNV_WIDGET_STACK, &child));
    LNV_CHECK_OK(lnv_node_append(g.ui, g.node, child));
    g.says.child = child;
    g.says.child_rect = lnv_rect(500.0f, 700.0f, 60.0f, 30.0f);
    ar_frame_(&g, AR_FRAME);
    LNV_CHECK_OK(lnv_node_scroll_into_view(g.ui, child, false));
    LNV_CHECK(ar_state_(&g).pos_x == 380.0 && ar_state_(&g).pos_y == 560.0);
    ar_frame_(&g, AR_FRAME);
    at = lnv_node_window_bounds(g.ui, child);
    LNV_CHECK(at.x == 140.0f && at.y == 170.0f); /* at the right and at the bottom */
    g.says.child_rect = lnv_rect(100.0f, 200.0f, 60.0f, 30.0f);
    ar_dirty_(&g);
    ar_frame_(&g, AR_FRAME);
    LNV_CHECK_OK(lnv_node_scroll_into_view(g.ui, child, false));
    ar_frame_(&g, AR_FRAME);
    at = lnv_node_window_bounds(g.ui, child);
    LNV_CHECK(at.x == 20.0f && at.y == 30.0f); /* clear of the insets */
    ar_close_(&g);
}

/* A screen reader says -1 for the direction that it means to leave alone. */
static void test_area_semantics_one_axis(void)
{
    static ArRig_ g;
    LnvValue v;
    LNV_REQUIRE(ar_open_(&g, 300.0f, 300.0f));
    ar_area_(&g, g.area, 200.0f, 200.0f, 1000.0, 1000.0);
    ar_frame_(&g, AR_FRAME);
    LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, 100.0, 40.0, false));
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_POINT;
    v.u.vec2 = lnv_vec2(-1.0f, 50.0f);
    LNV_CHECK_OK(lnv_ui_semantic_action_ex(g.ui, lnv_semantic_id_node(g.node), LNV_SEM_ACTION_SCROLL, &v));
    LNV_CHECK(ar_state_(&g).pos_x == 100.0 && ar_state_(&g).pos_y == 400.0);
    v.u.vec2 = lnv_vec2(25.0f, -1.0f);
    LNV_CHECK_OK(lnv_ui_semantic_action_ex(g.ui, lnv_semantic_id_node(g.node), LNV_SEM_ACTION_SCROLL, &v));
    LNV_CHECK(ar_state_(&g).pos_x == 200.0 && ar_state_(&g).pos_y == 400.0);
    ar_close_(&g);
}

static void test_area_semantics(void)
{
    static ArRig_ g;
    LnvWidgetCallbacks cb = lnv_widget_callbacks_init();
    LnvWidgetClassDesc d = lnv_widget_class_desc_default();
    LnvWidgetClassId id = 0u;
    LnvSemanticInfo info;
    LnvSemanticId self;
    LnvValue v;
    ArTold_ told;
    int i;
    LNV_REQUIRE(ar_open_(&g, 300.0f, 300.0f));
    cb.semantic_virtual_children = ar_virtual_;
    cb.semantic_info = ar_info_;
    d.name = "ArRows";
    d.semantic_role = LNV_ROLE_SCROLL_VIEW; /* that is not inherited */
    d.base = "ArKid";
    d.callbacks = &cb;
    LNV_CHECK_OK(lnv_ui_register_widget(g.ui, &d, &id));
    g_ar_percent = -1.0f;
    ar_area_(&g, id, 200.0f, 200.0f, 0.0, 1000.0);
    self = lnv_semantic_id_node(g.node);
    memset(&told, 0, sizeof(told));
    told.node = g.node;
    LNV_CHECK_OK(lnv_ui_set_semantic_observer(g.ui, ar_observe_, &told));
    ar_frame_(&g, AR_FRAME);
    info = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(g.ui, self, &info));
    LNV_CHECK_EQ_U64(info.base.role, LNV_ROLE_SCROLL_VIEW);
    LNV_CHECK(info.scroll_h_percent == -1.0f && info.scroll_h_view_percent == 100.0f);
    LNV_CHECK(info.scroll_v_percent == 0.0f && info.scroll_v_view_percent == 20.0f);
    LNV_CHECK((info.base.actions & LNV_SEM_ACTION_SCROLL) != 0u);
    /* The action. */
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_POINT;
    v.u.vec2 = lnv_vec2(-1.0f, 50.0f);
    memset(&told.structure, 0, 2u * sizeof(uint32_t));
    LNV_CHECK_OK(lnv_ui_semantic_action_ex(g.ui, self, LNV_SEM_ACTION_SCROLL, &v));
    LNV_CHECK(ar_state_(&g).pos_y == 400.0);
    v.u.vec2.y = 1000.0f;
    LNV_CHECK_OK(lnv_ui_semantic_action_ex(g.ui, self, LNV_SEM_ACTION_SCROLL, &v));
    LNV_CHECK(ar_state_(&g).pos_y == 800.0);
    /* Of the way that there is, wherever that begins. */
    g.says.c.y = -500.0;
    ar_dirty_(&g);
    ar_frame_(&g, AR_FRAME);
    v.u.vec2.y = 25.0f;
    LNV_CHECK_OK(lnv_ui_semantic_action_ex(g.ui, self, LNV_SEM_ACTION_SCROLL, &v));
    LNV_CHECK(ar_state_(&g).pos_y == -300.0);
    info = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(g.ui, self, &info));
    LNV_CHECK(info.scroll_v_percent == 25.0f && info.scroll_v_view_percent == 20.0f);
    g.says.c.y = 0.0;
    ar_dirty_(&g);
    ar_frame_(&g, AR_FRAME);
    v.u.vec2.y = 100.0f;
    LNV_CHECK_OK(lnv_ui_semantic_action_ex(g.ui, self, LNV_SEM_ACTION_SCROLL, &v));
    LNV_CHECK(ar_state_(&g).pos_y == 800.0);
    v.u.vec2.y = NAN;
    LNV_CHECK_EQ_INT(lnv_ui_semantic_action_ex(g.ui, self, LNV_SEM_ACTION_SCROLL, &v), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_ui_semantic_action_ex(g.ui, self, LNV_SEM_ACTION_SCROLL, NULL), LNV_ERR_INVALID_ARGUMENT);
    ar_frame_(&g, AR_FRAME);
    LNV_CHECK(told.structure >= 1u && told.value >= 1u);
    info = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(g.ui, self, &info));
    LNV_CHECK(info.scroll_v_percent == 100.0f);
    /* What the class says itself stays. */
    g_ar_percent = 12.0f;
    LNV_CHECK_OK(lnv_ui_semantic_info(g.ui, self, &info));
    LNV_CHECK(info.scroll_v_percent == 12.0f && info.scroll_v_view_percent == 100.0f);
    g_ar_percent = -1.0f;
    /* The rows that are in view are told once, when it has come to rest: after the wheel, a finger and the thumb. */
    LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, 0.0, false));
    ar_frame_(&g, AR_FRAME);
    told.structure = 0u;
    ar_wheel_(&g, 20.0f, 20.0f, 0.0f, -3.0f, 0u, 0u);
    for (i = 0; i < 5; ++i) ar_frame_(&g, AR_FRAME);
    LNV_CHECK(ar_state_(&g).pos_y > 0.0);
    LNV_CHECK_EQ_U64(told.structure, 0u);
    (void)ar_settle_(&g);
    ar_frame_(&g, AR_FRAME);
    LNV_CHECK_EQ_U64(told.structure, 1u);
    ar_finger_(&g, AR_DOWN, 100.0f, 180.0f, AR_FRAME);
    for (i = 1; i <= 10; ++i) ar_finger_(&g, AR_MOVE, 100.0f, 180.0f - 10.0f * (float)i, AR_FRAME);
    for (i = 0; i < 20; ++i) ar_frame_(&g, AR_FRAME);
    LNV_CHECK_EQ_U64(told.structure, 1u); /* it is still held */
    ar_finger_(&g, AR_UP, 100.0f, 80.0f, AR_FRAME);
    (void)ar_settle_(&g);
    ar_frame_(&g, AR_FRAME);
    LNV_CHECK_EQ_U64(told.structure, 2u);
    LNV_CHECK_OK(lnv_node_set_enum(g.ui, g.node, LNV_PROP_SCROLL_BAR_VISIBILITY, LNV_PROP_SCROLL_BAR_VISIBILITY_AUTO));
    LNV_CHECK_OK(lnv_node_set_enum(g.ui, g.node, LNV_PROP_SCROLL_BAR_STYLE, LNV_PROP_SCROLL_BAR_STYLE_CLASSIC));
    LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, 0.0, false));
    ar_frame_(&g, AR_FRAME);
    ar_frame_(&g, AR_FRAME);
    told.structure = 0u;
    ar_mouse_(&g, AR_DOWN, 196.0f, 10.0f, AR_FRAME);
    for (i = 1; i <= 10; ++i) ar_mouse_(&g, AR_MOVE, 196.0f, 10.0f + 5.0f * (float)i, AR_FRAME);
    LNV_CHECK(ar_state_(&g).pos_y > 100.0);
    LNV_CHECK_EQ_U64(told.structure, 0u);
    ar_mouse_(&g, AR_UP, 196.0f, 60.0f, AR_FRAME);
    ar_frame_(&g, AR_FRAME);
    LNV_CHECK_EQ_U64(told.structure, 1u);
    ar_mouse_(&g, AR_DOWN, 196.0f, 60.0f, AR_FRAME); /* held, but not moved */
    ar_mouse_(&g, AR_UP, 196.0f, 60.0f, AR_FRAME);
    ar_frame_(&g, AR_FRAME);
    LNV_CHECK_EQ_U64(told.structure, 1u);
    LNV_CHECK_OK(lnv_ui_set_semantic_observer(g.ui, NULL, NULL));
    ar_close_(&g);
}

/* ==== Deriving =============================================================================== */

/* Nobody has to write a flag: with code and a state of its own, and once more on top of that, it scrolls, and nobody writes into
 * the state of somebody else (ar_kid_check_, ar_fini_ look at that). */
static void test_area_extends_without_a_flag(void)
{
    static ArRig_ g;
    int which;
    for (which = 0; which < 4; ++which) {
        LnvWidgetClassDesc d = lnv_widget_class_desc_default();
        LnvWidgetClassId id = 0u;
        const LnvUiClassEntry_ *c;
        LNV_REQUIRE(ar_open_(&g, 300.0f, 300.0f));
        id = which == 0 ? g.area : g.kid;
        if (which >= 2) { /* only another default; and with the flag it is the same */
            d.name = "ArPlain";
            d.base = "ArKid";
            d.flags = which == 3 ? LNV_WIDGET_CLASS_EXTENDS_BASE : 0u;
            LNV_CHECK_OK(lnv_ui_register_widget(g.ui, &d, &id));
        }
        c = lnv_uireg_class_by_id_(g.ui, id);
        LNV_CHECK(c->extends && c->kind == LNV_WIDGET_SCROLL_AREA);
        LNV_CHECK_EQ_U64(c->levels, (which == 0 ? 4u : (which == 1 ? 5u : 6u))); /* Node, Control and ScrollArea count, too */
        ar_area_(&g, id, 200.0f, 200.0f, 0.0, 1000.0);
        ar_frame_(&g, AR_FRAME);
        ar_wheel_(&g, 20.0f, 20.0f, 0.0f, -1.0f, 0u, 0u);
        (void)ar_settle_(&g);
        ar_frame_(&g, AR_FRAME);
        (void)ar_settle_(&g);
        LNV_CHECK(ar_state_(&g).pos_y == 48.0);
        {
            const ArState_ *own = (const ArState_ *)lnv_ui_state_(lnv_ui_get_node_(g.ui, g.node), lnv_uireg_class_by_id_(g.ui, g.area));
            LNV_CHECK(own != NULL && own->magic == AR_MAGIC && own->says == &g.says);
            LNV_CHECK((uintptr_t)own % LNV_ALIGNOF(ArState_) == 0u);
        }
        if (which != 0) {
            const ArKidState_ *own = (const ArKidState_ *)lnv_ui_state_(lnv_ui_get_node_(g.ui, g.node), lnv_uireg_class_by_id_(g.ui, g.kid));
            LNV_CHECK_EQ_U64(own->scrolls, g.events);
            LNV_CHECK(own->scrolls > 3u);
        }
        ar_close_(&g);
    }
    /* The base itself is nothing to be created, and it has to be there. */
    {
        LnvContext *ctx = NULL;
        LnvUi *ui = NULL;
        LnvNode n = {0u};
        LnvWidgetClassDesc d = lnv_widget_class_desc_default();
        LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
        LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
        LNV_CHECK_OK(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO));
        d.name = "Mine";
        d.base = "ScrollArea";
        d.callbacks = &g_ar_cb;
        d.state_size = sizeof(ArState_);
        LNV_CHECK(lnv_ui_register_widget(ui, &d, NULL) != LNV_OK);
        LNV_CHECK(strstr(lnv_context_last_error(ctx), "lnv_ui_register_widget_scroll_area") != NULL);
        LNV_CHECK_OK(lnv_ui_register_widget_scroll_area(ui));
        LNV_CHECK_EQ_INT(lnv_ui_register_widget_scroll_area(ui), LNV_ERR_ALREADY_EXISTS);
        LNV_CHECK(lnv_node_create(ui, LNV_WIDGET_SCROLL_AREA, &n) != LNV_OK);
        lnv_ui_destroy(ui);
        lnv_context_destroy(ctx);
    }
}

/* The class destroys its node, or what that is in, in the middle of everything. */
static void test_area_destroys_itself(void)
{
    static ArRig_ g;
    int parent, kid, how, i;
    for (parent = 0; parent < 2; ++parent) {
        for (kid = 0; kid < 2; ++kid) {
            for (how = 0; how < 9; ++how) {
                LnvNode box;
                LnvWidgetSelf self;
                LnvResult r;
                LnvValue v;
                LNV_REQUIRE(ar_open_(&g, 300.0f, 300.0f));
                box = ar_make_(&g, LNV_WIDGET_STACK, 250.0f, 250.0f);
                ar_area_(&g, kid != 0 ? g.kid : g.area, 200.0f, 200.0f, 1000.0, 1000.0);
                LNV_CHECK_OK(lnv_node_append(g.ui, box, g.node));
                LNV_CHECK_OK(lnv_node_set_enum(g.ui, g.node, LNV_PROP_SCROLL_BAR_VISIBILITY, LNV_PROP_SCROLL_BAR_VISIBILITY_ALWAYS));
                g.says.victim = parent != 0 ? box : g.node;
                g.says.follow = how == 5;
                ar_frame_(&g, AR_FRAME);
                g.says.destroy = how < 7 ? LNV_UI_EVENT_SCROLL : how == 7 ? LNV_UI_EVENT_POINTER_WHEEL : LNV_UI_EVENT_TIMER;
                switch (how) {
                case 0:
                    r = lnv_scroll_area_scroll_to(g.ui, g.node, NAN, 100.0, false);
                    LNV_CHECK_EQ_INT(r, LNV_ERR_STALE_HANDLE);
                    break;
                case 1:
                    r = lnv_scroll_area_reveal(g.ui, g.node, NAN, 500.0, 0.0, 10.0, LNV_LIST_SCROLL_CENTER, false);
                    LNV_CHECK_EQ_INT(r, LNV_ERR_STALE_HANDLE);
                    break;
                case 2: ar_wheel_(&g, 20.0f, 20.0f, 0.0f, -1.0f, 0u, 0u); break;
                case 3: /* the thumb */
                    ar_mouse_(&g, AR_DOWN, 196.0f, 10.0f, AR_FRAME);
                    ar_mouse_(&g, AR_MOVE, 196.0f, 60.0f, AR_FRAME);
                    break;
                case 4: /* a finger */
                    ar_finger_(&g, AR_DOWN, 100.0f, 180.0f, AR_FRAME);
                    for (i = 1; i <= 5; ++i) ar_finger_(&g, AR_MOVE, 100.0f, 180.0f - 10.0f * (float)i, AR_FRAME);
                    break;
                case 5: /* the pointer, which it follows */
                    ar_mouse_(&g, AR_DOWN, 100.0f, 100.0f, AR_FRAME);
                    ar_mouse_(&g, AR_MOVE, 100.0f, 290.0f, AR_FRAME);
                    break;
                case 6: /* a screen reader */
                    memset(&v, 0, sizeof(v));
                    v.type = LNV_VALUE_POINT;
                    v.u.vec2 = lnv_vec2(0.0f, 50.0f);
                    (void)lnv_ui_semantic_action_ex(g.ui, lnv_semantic_id_node(g.node), LNV_SEM_ACTION_SCROLL, &v);
                    break;
                case 7: /* the wheel, before it is the turn of the ScrollArea */
                    ar_wheel_(&g, 20.0f, 20.0f, 0.0f, -1.0f, 0u, 0u);
                    break;
                default: /* a timer, in the middle of a motion */
                    ar_wheel_(&g, 20.0f, 20.0f, 0.0f, -4.0f, 0u, 0u);
                    memset(&self, 0, sizeof(self));
                    self.ui = g.ui;
                    self.node = g.node;
                    lnv_widget_request_timer(&self, g.t + 3 * AR_FRAME);
                    ar_frame_(&g, AR_FRAME);
                    ar_frame_(&g, AR_FRAME);
                    LNV_CHECK(ar_state_(&g).y > 0.0 && ar_state_(&g).y < 100.0);
                    break;
                }
                for (i = 0; i < 5; ++i) ar_frame_(&g, AR_FRAME);
                if (lnv_node_is_valid(g.ui, g.node)) printf("%d %d %d\n", parent, kid, how);
                LNV_CHECK(!lnv_node_is_valid(g.ui, g.node));
                LNV_CHECK_EQ_INT(lnv_scroll_area_scroll_to(g.ui, g.node, 0.0, 0.0, false), LNV_ERR_STALE_HANDLE);
                LNV_CHECK_EQ_INT(lnv_scroll_area_set_content(g.ui, g.node, &g.says.c, NULL), LNV_ERR_STALE_HANDLE);
                (void)ar_settle_(&g);
                ar_close_(&g);
            }
        }
    }
}

/* ==== When, and with what ==================================================================== */

typedef enum ArWhen_ {
    AR_WHEN_INIT, AR_WHEN_EVENT, AR_WHEN_CHANGED, AR_WHEN_TIMER, /* any time */
    AR_WHEN_MEASURE, AR_WHEN_ARRANGE, AR_WHEN_ARRANGE_OTHER, AR_WHEN_DRAW, AR_WHEN_SEMANTICS, AR_WHEN_INFO, AR_WHEN_CHILDREN,
    AR_WHEN_TOUCH, AR_WHEN_HIT,
    AR_WHENS
} ArWhen_;

static uint32_t g_ar_when[AR_WHENS];
static LnvNode g_ar_other; /* another ScrollArea, whose turn it is not */

static void ar_try_all_(const LnvWidgetSelf *self, ArWhen_ when)
{
    const bool any = when <= AR_WHEN_TIMER || when == AR_WHEN_HIT;
    const bool content = any || when == AR_WHEN_ARRANGE;
    LnvNode node = when == AR_WHEN_ARRANGE_OTHER ? g_ar_other : self->node;
    LnvScrollContent c = lnv_scroll_content_default();
    LnvScrollState before = lnv_scroll_state_init(), after = lnv_scroll_state_init();
    LnvRect view = lnv_rect(1.0f, 2.0f, 3.0f, 4.0f);
    LnvUiEvent e;
    LnvEvent in;
    LnvResult r;
    g_ar_when[when]++;
    c.area = lnv_rect(0.0f, 0.0f, 100.0f, 100.0f);
    c.height = 1000.0 + (double)g_ar_when[when];
    LNV_CHECK_OK(lnv_scroll_area_state(self->ui, node, &before));
    r = lnv_scroll_area_set_content(self->ui, node, &c, &view);
    if (r != (content ? LNV_OK : LNV_ERR_PRECONDITION)) printf("set_content, when %d: %d\n", (int)when, (int)r);
    LNV_CHECK_EQ_INT(r, content ? LNV_OK : LNV_ERR_PRECONDITION);
    LNV_CHECK(content || (view.x == 0.0f && view.w == 0.0f));
    if (content) LNV_CHECK_OK(lnv_scroll_area_state(self->ui, node, &before));
    r = lnv_scroll_area_scroll_to(self->ui, node, NAN, before.pos_y > 0.0 ? 0.0 : 100.0, false);
    LNV_CHECK_EQ_INT(r, any ? LNV_OK : LNV_ERR_PRECONDITION);
    r = lnv_scroll_area_reveal(self->ui, node, NAN, before.pos_y, 0.0, 1.0, LNV_LIST_SCROLL_START, false);
    LNV_CHECK_EQ_INT(r, any ? LNV_OK : LNV_ERR_PRECONDITION);
    memset(&in, 0, sizeof(in));
    memset(&e, 0, sizeof(e));
    e.type = LNV_UI_EVENT_POINTER_UP;
    e.input = &in;
    e.current = node;
    r = lnv_scroll_area_follow_pointer(self->ui, node, &e);
    LNV_CHECK_EQ_INT(r, any ? LNV_OK : LNV_ERR_PRECONDITION);
    LNV_CHECK_OK(lnv_scroll_area_state(self->ui, node, &after));
    LNV_CHECK(memcmp(&before, &after, sizeof(before)) == 0);
}

static LnvResult ar_when_init_(const LnvWidgetSelf *self)
{
    ar_try_all_(self, AR_WHEN_INIT);
    return LNV_OK;
}
static LnvMeasureResult ar_when_measure_(const LnvWidgetSelf *self, LnvConstraints c)
{
    ar_try_all_(self, AR_WHEN_MEASURE);
    return ar_measure_(self, c);
}
static void ar_when_arrange_(const LnvWidgetSelf *self, LnvRect box)
{
    LNV_UNUSED(box);
    ar_try_all_(self, AR_WHEN_ARRANGE);
    if (g_ar_other.id != 0u && g_ar_other.id != self->node.id) ar_try_all_(self, AR_WHEN_ARRANGE_OTHER);
}
static void ar_when_draw_(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    LNV_UNUSED(canvas);
    LNV_UNUSED(bounds);
    ar_try_all_(self, AR_WHEN_DRAW);
}
static bool ar_when_event_(const LnvWidgetSelf *self, LnvUiEvent *e)
{
    if (e->type == LNV_UI_EVENT_TIMER) ar_try_all_(self, AR_WHEN_TIMER);
    if (e->type == LNV_UI_EVENT_POINTER_UP) {
        ar_try_all_(self, AR_WHEN_EVENT);
        lnv_widget_request_timer(self, self->ui->frame.time_ns + AR_MS);
    }
    return false;
}
static void ar_when_semantics_(const LnvWidgetSelf *self, LnvSemantics *out)
{
    LNV_UNUSED(out);
    ar_try_all_(self, AR_WHEN_SEMANTICS);
}
static void ar_when_changed_(const LnvWidgetSelf *self, LnvPropId prop)
{
    if (prop == LNV_PROP_Z_INDEX) ar_try_all_(self, AR_WHEN_CHANGED);
}
static bool ar_when_hit_(const LnvWidgetSelf *self, LnvVec2 at)
{
    LNV_UNUSED(at);
    ar_try_all_(self, AR_WHEN_HIT);
    return true;
}
static uint32_t ar_when_children_(const LnvWidgetSelf *self, uint32_t *out, uint32_t max)
{
    LNV_UNUSED(out);
    LNV_UNUSED(max);
    ar_try_all_(self, AR_WHEN_CHILDREN);
    return 0u;
}
static LnvResult ar_when_info_(const LnvWidgetSelf *self, uint32_t sub_id, LnvSemanticInfo *io)
{
    LNV_UNUSED(sub_id);
    LNV_UNUSED(io);
    ar_try_all_(self, AR_WHEN_INFO);
    return LNV_OK;
}
static uint32_t ar_when_touch_(const LnvWidgetSelf *self, LnvVec2 at)
{
    LNV_UNUSED(at);
    ar_try_all_(self, AR_WHEN_TOUCH);
    return 0u;
}

typedef struct ArThread_ {
    ArRig_ *g;
    LnvResult r[5];
} ArThread_;

static void ar_thread_(void *arg)
{
    ArThread_ *a = (ArThread_ *)arg;
    LnvScrollContent c = lnv_scroll_content_default();
    LnvScrollState s = lnv_scroll_state_init();
    LnvUiEvent e;
    memset(&e, 0, sizeof(e));
    a->r[0] = lnv_scroll_area_set_content(a->g->ui, a->g->node, &c, NULL);
    a->r[1] = lnv_scroll_area_state(a->g->ui, a->g->node, &s);
    a->r[2] = lnv_scroll_area_scroll_to(a->g->ui, a->g->node, 0.0, 0.0, false);
    a->r[3] = lnv_scroll_area_reveal(a->g->ui, a->g->node, 0.0, 0.0, 0.0, 0.0, LNV_LIST_SCROLL_START, false);
    a->r[4] = lnv_scroll_area_follow_pointer(a->g->ui, a->g->node, &e);
}

/* The table of RFC-0043 §3.3: what is not allowed says so, and changes nothing. */
static void test_area_when(void)
{
    static ArRig_ g;
    static LnvWidgetCallbacks cb;
    LnvWidgetClassDesc d = lnv_widget_class_desc_default();
    LnvWidgetClassId id = 0u;
    LnvSemanticInfo info = lnv_semantic_info_init();
    LnvSemanticId ids[4];
    ArThread_ t;
    LnvThread *th = NULL;
    int i;
    LNV_REQUIRE(ar_open_all_(&g, 300.0f, 300.0f, true));
    memset(g_ar_when, 0, sizeof(g_ar_when));
    g_ar_other.id = 0u;
    cb = lnv_widget_callbacks_init();
    cb.init = ar_when_init_;
    cb.measure = ar_when_measure_;
    cb.arrange = ar_when_arrange_;
    cb.draw = ar_when_draw_;
    cb.event = ar_when_event_;
    cb.semantics = ar_when_semantics_;
    cb.property_changed = ar_when_changed_;
    cb.hit_test = ar_when_hit_;
    cb.semantic_virtual_children = ar_when_children_;
    cb.semantic_info = ar_when_info_;
    cb.touch_drag = ar_when_touch_;
    d.name = "ArWhen";
    d.base = "ScrollArea";
    d.callbacks = &cb;
    d.state_size = 8u;
    LNV_CHECK_OK(lnv_ui_register_widget(g.ui, &d, &id));
    g_ar_other = ar_make_(&g, id, 100.0f, 100.0f);
    g.node = ar_make_(&g, id, 100.0f, 100.0f);
    ar_frame_(&g, AR_FRAME);
    LNV_CHECK_OK(lnv_node_set_float(g.ui, g.node, LNV_PROP_OPACITY, 0.9f));
    LNV_CHECK_OK(lnv_node_set_int(g.ui, g.node, LNV_PROP_Z_INDEX, 1));
    ar_finger_(&g, AR_DOWN, 20.0f, 20.0f, AR_FRAME);
    ar_finger_(&g, AR_UP, 20.0f, 20.0f, AR_FRAME);
    for (i = 0; i < 5; ++i) ar_frame_(&g, AR_FRAME);
    LNV_CHECK_OK(lnv_ui_semantic_info(g.ui, lnv_semantic_id_node(g.node), &info));
    (void)lnv_ui_semantic_children_ex(g.ui, lnv_semantic_id_node(g.node), ids, 4u);
    if (g.gpu.dev != NULL) ar_draw_ui_(&g, ar_px_[0]);
    for (i = 0; i < AR_WHENS; ++i) {
        if (g_ar_when[i] == 0u && (i != AR_WHEN_DRAW || g.gpu.dev != NULL)) {
            printf("nothing was tried when %d\n", i);
            LNV_CHECK(false);
        }
    }
    memset(&t, 0, sizeof(t));
    t.g = &g;
    LNV_REQUIRE(lnv_thread_create(NULL, ar_thread_, &t, "area", &th) == LNV_OK);
    lnv_thread_join(th);
    for (i = 0; i < 5; ++i) LNV_CHECK_EQ_INT(t.r[i], LNV_ERR_WRONG_THREAD);
    ar_close_(&g);
}

static void test_area_arguments(void)
{
    static ArRig_ g;
    LnvNode other;
    LnvScrollContent c;
    LnvScrollState s;
    LnvRect view;
    int i;
    LNV_REQUIRE(ar_open_(&g, 300.0f, 300.0f));
    ar_area_(&g, g.area, 200.0f, 200.0f, 100.0, 1000.0);
    other = ar_make_(&g, LNV_WIDGET_LIST_VIEW, 10.0f, 10.0f);
    ar_frame_(&g, AR_FRAME);
    LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, 50.0, false));
    for (i = 0; i < 17; ++i) {
        view = lnv_rect(1.0f, 1.0f, 1.0f, 1.0f);
        c = lnv_scroll_content_default();
        c.area = lnv_rect(0.0f, 0.0f, 100.0f, 100.0f);
        c.width = c.height = 10.0;
        switch (i) {
        case 0: c.width = -1.0; break;
        case 1: c.height = -1.0; break;
        case 2: c.width = INFINITY; break;
        case 3: c.height = NAN; break;
        case 4: c.x = NAN; break;
        case 5: c.y = INFINITY; break;
        case 6: c.area.x = NAN; break;
        case 7: c.area.y = -INFINITY; break;
        case 8: c.area.w = -1.0f; break;
        case 9: c.area.h = NAN; break;
        case 10: c.x = -1.01e30; break;
        case 11: c.height = 1.01e30; break;
        case 12: c.size = 0u; break;
        case 13: c.size = LNV_SIZE_THROUGH(LnvScrollContent, height) - 1u; break;
        case 14: c.area.h = -1.0f; break;
        case 15: c.flags = 8u; break;
        default: c.area.w = INFINITY; break;
        }
        LNV_CHECK_EQ_INT(lnv_scroll_area_set_content(g.ui, g.node, &c, &view), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK(view.x == 0.0f && view.y == 0.0f && view.w == 0.0f && view.h == 0.0f);
        LNV_CHECK(ar_state_(&g).pos_y == 50.0 && ar_state_(&g).max_y == 800.0);
    }
    c = lnv_scroll_content_default();
    LNV_CHECK_EQ_INT(lnv_scroll_area_set_content(NULL, g.node, &c, NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_scroll_area_set_content(g.ui, g.node, NULL, &view), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_scroll_area_set_content(g.ui, other, &c, NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(strstr(lnv_context_last_error(g.ctx), "ScrollArea") != NULL);
    s = lnv_scroll_state_init();
    LNV_CHECK_EQ_INT(lnv_scroll_area_state(NULL, g.node, &s), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_scroll_area_state(g.ui, g.node, NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_scroll_area_state(g.ui, other, &s), LNV_ERR_INVALID_ARGUMENT);
    s.size = 8u;
    LNV_CHECK_EQ_INT(lnv_scroll_area_state(g.ui, g.node, &s), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(s.max_y == 0.0);
    { /* what a later version may have more is not looked at */
        struct {
            LnvScrollContent c;
            double more[32];
        } later;
        memset(&later, 0x5A, sizeof(later));
        later.c = lnv_scroll_content_default();
        later.c.size = (uint32_t)sizeof(later);
        later.c.area = lnv_rect(0.0f, 0.0f, 200.0f, 200.0f);
        later.c.height = 1000.0;
        LNV_CHECK_OK(lnv_scroll_area_set_content(g.ui, g.node, &later.c, NULL));
        LNV_CHECK(ar_state_(&g).max_y == 800.0);
    }
    { /* one of a later version, with more behind it */
        struct {
            LnvScrollState s;
            uint64_t more[4];
        } later;
        memset(&later, 0x5A, sizeof(later));
        later.s.size = (uint32_t)sizeof(later);
        LNV_CHECK_OK(lnv_scroll_area_state(g.ui, g.node, &later.s));
        LNV_CHECK(later.s.size == sizeof(later) && later.s.max_y == 800.0);
        LNV_CHECK(later.more[0] == 0x5A5A5A5A5A5A5A5Aull && later.more[3] == 0x5A5A5A5A5A5A5A5Aull);
    }
    LNV_CHECK_EQ_INT(lnv_scroll_area_scroll_to(NULL, g.node, 0.0, 0.0, false), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_scroll_area_scroll_to(g.ui, other, 0.0, 0.0, false), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_scroll_area_reveal(g.ui, g.node, 0.0, 0.0, 1.0, -1.0, LNV_LIST_SCROLL_START, false), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_scroll_area_reveal(g.ui, g.node, 0.0, 0.0, INFINITY, 1.0, LNV_LIST_SCROLL_START, false), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_scroll_area_reveal(g.ui, g.node, 0.0, 0.0, 1.0, 1.0, 4u, false), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(ar_state_(&g).pos_y == 50.0);
    lnv_node_destroy(g.ui, g.node);
    LNV_CHECK_EQ_INT(lnv_scroll_area_state(g.ui, g.node, &s), LNV_ERR_STALE_HANDLE);
    ar_close_(&g);
}

/* Without memory for a motion it moves at once, or says so. */
static void test_area_out_of_memory(void)
{
    static ArRig_ g;
    LnvUiEvent e;
    LnvEvent in;
    LNV_REQUIRE(ar_open_(&g, 300.0f, 300.0f));
    ar_area_(&g, g.area, 200.0f, 200.0f, 0.0, 1000.0);
    ar_frame_(&g, AR_FRAME);
    lnv_tracking_allocator_fail_after(&g.ta, 0);
    LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, 100.0, true));
    LNV_CHECK(ar_state_(&g).pos_y == 100.0);
    lnv_tracking_allocator_fail_after(&g.ta, -1);
    ar_mouse_(&g, AR_DOWN, 100.0f, 100.0f, AR_FRAME);
    memset(&e, 0, sizeof(e));
    memset(&in, 0, sizeof(in));
    in.type = LNV_EVENT_POINTER_MOVE;
    e.type = LNV_UI_EVENT_POINTER_MOVE;
    e.input = &in;
    e.target = e.current = g.node;
    e.position = lnv_vec2(10.0f, 250.0f);
    lnv_tracking_allocator_fail_after(&g.ta, 0);
    LNV_CHECK_EQ_INT(lnv_scroll_area_follow_pointer(g.ui, g.node, &e), LNV_ERR_OUT_OF_MEMORY);
    lnv_tracking_allocator_fail_after(&g.ta, -1);
    ar_frame_(&g, AR_FRAME);
    LNV_CHECK(ar_state_(&g).pos_y == 100.0);
    LNV_CHECK_OK(lnv_scroll_area_follow_pointer(g.ui, g.node, &e));
    ar_frame_(&g, AR_FRAME);
    LNV_CHECK(ar_state_(&g).pos_y > 100.0);
    ar_mouse_(&g, AR_UP, 100.0f, 100.0f, AR_FRAME);
    ar_close_(&g);
}

/* What is said out of a layout counts at once; and the widget is arranged and drawn with it. */
static void test_area_said_out_of_layout(void)
{
    static ArRig_ g;
    LnvScrollContent c;
    LnvRect view;
    int64_t deadline = INT64_MAX;
    uint32_t arranges;
    LNV_REQUIRE(ar_open_(&g, 300.0f, 300.0f));
    ar_area_(&g, g.area, 200.0f, 200.0f, 100.0, 1000.0);
    ar_frame_(&g, AR_FRAME);
    LNV_CHECK(ar_settle_(&g) < 100);
    LNV_CHECK(!lnv_ui_needs_frame(g.ui, &deadline));
    arranges = g.says.arranges;
    g.says.c.height = 3000.0;
    c = g.says.c;
    c.area = lnv_rect(0.0f, 0.0f, 200.0f, 200.0f);
    LNV_CHECK_OK(lnv_scroll_area_set_content(g.ui, g.node, &c, &view));
    LNV_CHECK_NEAR(ar_state_(&g).max_y, 2800.0, 1e-9);
    LNV_CHECK_EQ_U64(g.says.arranges, arranges);
    LNV_CHECK(lnv_ui_needs_frame(g.ui, &deadline));
    ar_frame_(&g, AR_FRAME);
    LNV_CHECK(g.says.arranges > arranges);
    LNV_CHECK_NEAR(ar_state_(&g).max_y, 2800.0, 1e-9);
    ar_close_(&g);
}

/* ==== Anything at all ======================================================================== */

#ifndef AR_SEEDS
#define AR_SEEDS 24
#endif

static uint32_t g_ar_seed;

static uint32_t ar_rnd_(uint32_t below)
{
    g_ar_seed = g_ar_seed * 1664525u + 1013904223u;
    return (g_ar_seed >> 8) % below;
}

static double ar_some_(double height)
{
    switch (ar_rnd_(8u)) {
    case 0: return NAN;
    case 1: return INFINITY;
    case 2: return -INFINITY;
    case 3: return height;
    case 4: return height * 0.5;
    case 5: return 0.0;
    default: return (double)ar_rnd_(3000u) - 700.0;
    }
}

static bool ar_sound_(const ArRig_ *g, int seed, int step)
{
    const LnvScrollState s = ar_state_(g);
    const double scale = (double)lnv_ui_effective_content_scale_(g->ui, g->node); /* that of the last frame */
    int64_t deadline = INT64_MAX;
    const LnvVec2 over = lnv_uiscroll_over_(g->ui, g->node);
    bool ok = isfinite(s.x) && isfinite(s.y) && s.min_x <= s.max_x && s.min_y <= s.max_y && s.pos_x >= s.min_x && s.pos_x <= s.max_x &&
              s.pos_y >= s.min_y && s.pos_y <= s.max_y && s.view.w >= 0.0f && s.view.h >= 0.0f;
    ok = ok && fabs(s.x * scale - floor(s.x * scale + 0.5)) < 0.01 && fabs(s.y * scale - floor(s.y * scale + 0.5)) < 0.01;
    ok = ok && (lnv_ui_needs_frame(g->ui, &deadline) || g->ui->pointers[0].active || g->ui->pointers[1].active || (over.x == 0.0f && over.y == 0.0f));
    if (!ok) {
        printf("seed %d, step %d: at %f %f in %f %f .. %f %f, position %f %f, over %f %f\n", seed, step, s.x, s.y, s.min_x, s.min_y, s.max_x,
               s.max_y, s.pos_x, s.pos_y, (double)over.x, (double)over.y);
        LNV_CHECK(false);
    }
    return ok;
}

/* Whatever happens in whatever order: it is where it can be, on whole pixels, it comes to rest, and nothing is left behind. */
static void test_area_anything(void)
{
    static const float scales[] = {1.0f, 1.25f, 1.5f, 1.75f, 2.0f};
    static ArRig_ g;
    int seed, step;
    for (seed = 1; seed <= AR_SEEDS; ++seed) {
        bool finger = false, mouse = false, ok = true;
        LnvNode child = {0u};
        g_ar_seed = (uint32_t)seed * 7919u;
        LNV_REQUIRE(ar_open_(&g, 300.0f, 300.0f));
        ar_area_(&g, ar_rnd_(2u) != 0u ? g.kid : g.area, 200.0f, 200.0f, 1000.0, 1000.0);
        LNV_CHECK_OK(lnv_node_set_enum(g.ui, g.node, LNV_PROP_SCROLL_BAR_VISIBILITY, ar_rnd_(3u)));
        LNV_CHECK_OK(lnv_node_create(g.ui, LNV_WIDGET_TEXT_FIELD, &child));
        LNV_CHECK_OK(lnv_node_append(g.ui, g.node, child));
        g.says.child = child;
        g.says.child_rect = lnv_rect(50.0f, 700.0f, 60.0f, 30.0f);
        for (step = 0; step < 400 && ok; ++step) {
            const float x = (float)ar_rnd_(300u), y = (float)ar_rnd_(300u);
            const double at_x = ar_some_(g.says.c.width), at_y = ar_some_(g.says.c.height);
            LnvUiSafeInsets in = lnv_ui_safe_insets_default();
            LnvValue v;
            switch (ar_rnd_(28u)) {
            case 0: ar_wheel_(&g, x, y, 0.0f, (float)ar_rnd_(9u) - 4.0f, 0u, ar_rnd_(4u) == 0u ? LNV_MOD_SHIFT : 0u); break;
            case 1: ar_wheel_(&g, x, y, (float)ar_rnd_(99u) - 49.0f, (float)ar_rnd_(99u) - 49.3f, LNV_WHEEL_PRECISE, 0u); break;
            case 2: case 3:
                ar_push_(&g, finger ? AR_UP : AR_DOWN, LNV_POINTER_TOUCH, x, y, 0u, g.t);
                finger = !finger;
                break;
            case 4: case 5: case 6: case 7:
                if (finger) ar_push_(&g, AR_MOVE, LNV_POINTER_TOUCH, x, y, 0u, g.t);
                if (mouse) ar_push_(&g, AR_MOVE, LNV_POINTER_MOUSE, y, x, 0u, g.t);
                break;
            case 8: case 9:
                ar_push_(&g, mouse ? AR_UP : AR_DOWN, LNV_POINTER_MOUSE, ar_rnd_(2u) != 0u ? 196.0f : x, y, 0u, g.t);
                mouse = !mouse;
                break;
            case 10: g.says.c.height = ar_rnd_(4u) == 0u ? 1e13 : (double)ar_rnd_(3000u); ar_dirty_(&g); break;
            case 11: g.says.c.width = (double)ar_rnd_(3000u); ar_dirty_(&g); break;
            case 12: g.says.c.x = (double)ar_rnd_(500u) - 300.0; g.says.c.y = (double)ar_rnd_(5000u) / 7.0 - 300.0; ar_dirty_(&g); break;
            case 13: g.says.c.flags = ar_rnd_(8u); ar_dirty_(&g); break;
            case 14: LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, at_x, at_y, ar_rnd_(2u) != 0u)); break;
            case 15: LNV_CHECK_OK(lnv_scroll_area_reveal(g.ui, g.node, at_x, at_y, (double)ar_rnd_(400u), (double)ar_rnd_(400u), ar_rnd_(4u), ar_rnd_(2u) != 0u)); break;
            case 16: ar_size_(&g, g.node, (float)ar_rnd_(250u), (float)ar_rnd_(250u)); break;
            case 17: LNV_CHECK_OK(lnv_node_set_enum(g.ui, g.node, LNV_PROP_SCROLL_BAR_VISIBILITY, ar_rnd_(3u))); break;
            case 18: LNV_CHECK_OK(lnv_node_set_enum(g.ui, g.node, LNV_PROP_SCROLL_BAR_STYLE, ar_rnd_(3u))); break;
            case 19: LNV_CHECK_OK(ar_thickness_(&g, g.node, LNV_PROP_CONTENT_INSETS, lnv_thickness((float)ar_rnd_(2u) * 7.3f, (float)ar_rnd_(60u), (float)ar_rnd_(2u) * 20.0f, 0.0f))); break;
            case 20: g.scale = scales[ar_rnd_(5u)]; break;
            case 21: lnv_anim_driver_set_reduced_motion(lnv_ui_anim_driver(g.ui), ar_rnd_(3u) == 0u); break;
            case 22: LNV_CHECK_OK(lnv_node_scroll_into_view(g.ui, child, ar_rnd_(2u) != 0u)); break;
            case 23: g.says.follow = !g.says.follow; g.says.top = (float)ar_rnd_(40u); break;
            case 24:
                if (ar_rnd_(2u) != 0u) LNV_CHECK_OK(lnv_node_focus(g.ui, child, LNV_FOCUS_PROGRAM));
                in.ime.bottom = (float)ar_rnd_(200u);
                in.ime_visible = ar_rnd_(2u) != 0u;
                LNV_CHECK_OK(lnv_ui_set_safe_insets(g.ui, &in));
                break;
            case 25:
                memset(&v, 0, sizeof(v));
                v.type = LNV_VALUE_POINT;
                v.u.vec2 = lnv_vec2((float)ar_rnd_(120u) - 10.0f, (float)ar_rnd_(120u) - 10.0f);
                (void)lnv_ui_semantic_action_ex(g.ui, lnv_semantic_id_node(g.node), LNV_SEM_ACTION_SCROLL, &v);
                break;
            case 26: g.says.touch_drag = ar_rnd_(4u); break;
            default: g.says.letters = ar_rnd_(3u) == 0u ? (double)ar_rnd_(20000u) : 0.0; ar_dirty_(&g); break;
            }
            ok = ar_sound_(&g, seed, step);
            if (ar_rnd_(3u) != 0u) ar_frame_(&g, (int64_t)ar_rnd_(40u) * AR_MS);
            ok = ok && ar_sound_(&g, seed, step);
        }
        if (finger) ar_push_(&g, AR_UP, LNV_POINTER_TOUCH, 10.0f, 10.0f, 0u, g.t);
        if (mouse) ar_push_(&g, AR_UP, LNV_POINTER_MOUSE, 290.0f, 290.0f, 0u, g.t);
        ar_frame_(&g, AR_FRAME);
        LNV_CHECK(ar_settle_(&g) < 1000);
        (void)ar_sound_(&g, seed, step);
        ar_close_(&g);
        if (!ok) break;
    }
}

/* KI-1273: area components beyond 1e30 (and oversized row_height even when row_count == 0) must
 * be rejected with LNV_ERR_INVALID_ARGUMENT rather than flowing into float overflow / NaN. */
static void test_area_area_and_empty_row_limits(void)
{
    static ArRig_ g;
    LnvScrollContent c;
    LnvRect view;
    int i;

    LNV_REQUIRE(ar_open_(&g, 300.0f, 300.0f));
    ar_area_(&g, g.area, 200.0f, 200.0f, 100.0, 1000.0);
    ar_frame_(&g, AR_FRAME);
    LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, 40.0, false));

    for (i = 0; i < 6; ++i) {
        view = lnv_rect(1.0f, 1.0f, 1.0f, 1.0f);
        c = lnv_scroll_content_default();
        c.area = lnv_rect(0.0f, 0.0f, 100.0f, 100.0f);
        c.width = c.height = 100.0;
        switch (i) {
        case 0: c.area.x = 2e38f; break;
        case 1: c.area.y = -1.01e30f; break;
        case 2: c.area.w = 2e38f; break;
        case 3: c.area.h = 2e38f; break;
        case 4: c.area = lnv_rect(0.0f, 2e38f, 100.0f, 2e38f); break;
        default:
            c.row_height = 1e40;
            c.row_count = 0u;
            break;
        }
        LNV_CHECK_EQ_INT(lnv_scroll_area_set_content(g.ui, g.node, &c, &view), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK(view.x == 0.0f && view.y == 0.0f && view.w == 0.0f && view.h == 0.0f);
        LNV_CHECK(ar_state_(&g).pos_y == 40.0);
    }

    ar_close_(&g);
}

/* KI-1274: When follow_pointer cannot advance pos (e.g. beyond 2^53 double precision where pos + step == pos),
 * treat the axis as having reached its end and stop requesting further frames instead of spinning forever. */
static void test_area_follow_stops_when_pos_stalls(void)
{
    static const struct {
        double extent;
        double pos;
        float move_y;
    } cases[] = {
        {2e16, 9007199254740992.0, 201.0f},   /* 2^53, ULP = 2.0, small step 1 DIP */
        {1e18, 576460752303423488.0, 590.0f}, /* 2^59, ULP = 128.0, max-speed step ~38 DIP */
    };
    size_t k;
    for (k = 0u; k < LNV_ARRAY_COUNT(cases); ++k) {
        static ArRig_ g;
        int i;
        LNV_REQUIRE(ar_open_(&g, 600.0f, 600.0f));
        ar_area_(&g, g.area, 200.0f, 200.0f, 1000.0, cases[k].extent);
        LNV_CHECK_OK(lnv_node_set_enum(g.ui, g.node, LNV_PROP_SCROLL_BAR_VISIBILITY, LNV_PROP_SCROLL_BAR_VISIBILITY_NEVER));
        g.says.follow = true;
        ar_frame_(&g, AR_FRAME);
        LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, cases[k].pos, false));
        ar_frame_(&g, AR_FRAME);
        ar_mouse_(&g, AR_DOWN, 100.0f, 100.0f, AR_FRAME);
        ar_mouse_(&g, AR_MOVE, 100.0f, cases[k].move_y, AR_FRAME);
        for (i = 0; i < 30; ++i) ar_frame_(&g, AR_FRAME);
        LNV_CHECK(!lnv_ui_needs_frame(g.ui, NULL));
        ar_mouse_(&g, AR_UP, 100.0f, cases[k].move_y, AR_FRAME);
        ar_close_(&g);
    }
}

/* KI-1279: Re-registering ScrollArea under OOM must check thread and already-registered before
 * allocating its default theme rules, returning LNV_ERR_ALREADY_EXISTS with zero allocations. */
static void test_area_register_already_exists_under_oom(void)
{
    static ArRig_ g;
    LnvAllocStats before, after;
    LNV_REQUIRE(ar_open_(&g, 200.0f, 200.0f));
    lnv_tracking_allocator_stats(&g.ta, &before);
    lnv_tracking_allocator_fail_after(&g.ta, 0);
    LNV_CHECK_EQ_INT(lnv_ui_register_widget_scroll_area(g.ui), LNV_ERR_ALREADY_EXISTS);
    lnv_tracking_allocator_fail_after(&g.ta, -1);
    lnv_tracking_allocator_stats(&g.ta, &after);
    LNV_CHECK_EQ_U64(after.total_count, before.total_count);
    LNV_CHECK_EQ_U64(after.failed_count, before.failed_count);
    ar_close_(&g);
}

LNV_TEST_SUITE(ui_area) = {
    {"ui.area.wheel_like_a_list", test_area_wheel_like_a_list},
    {"ui.area.bar_like_a_list", test_area_bar_like_a_list},
    {"ui.area.finger_like_a_list", test_area_finger_like_a_list},
    {"ui.area.far", test_area_far},
    {"ui.area.largest", test_area_largest},
    {"ui.area.always_ends", test_area_always_ends},
    {"ui.area.far_is_drawn", test_area_far_is_drawn},
    {"ui.area.origin", test_area_origin},
    {"ui.area.sticks_to_the_end", test_area_sticks_to_the_end},
    {"ui.area.bar_takes_room", test_area_bar_takes_room},
    {"ui.area.says_nothing", test_area_says_nothing},
    {"ui.area.insets", test_area_insets},
    {"ui.area.before_the_first_layout", test_area_before_the_first_layout},
    {"ui.area.reveal", test_area_reveal},
    {"ui.area.axes_apart", test_area_axes_apart},
    {"ui.area.finger_taps_and_holds", test_area_finger_taps_and_holds},
    {"ui.area.touch_drag", test_area_touch_drag},
    {"ui.area.touch_drag_in_a_view", test_area_touch_drag_in_a_view},
    {"ui.area.pinch", test_area_pinch},
    {"ui.area.wheel_directions", test_area_wheel_directions},
    {"ui.area.zooms", test_area_zooms},
    {"ui.area.nested", test_area_nested},
    {"ui.area.child_into_view", test_area_child_into_view},
    {"ui.area.follows_the_pointer", test_area_follows_the_pointer},
    {"ui.area.follows_far", test_area_follows_far},
    {"ui.area.pulled_beyond", test_area_pulled_beyond},
    {"ui.area.into_view_through_both", test_area_into_view_through_both},
    {"ui.area.follow_wrongly", test_area_follow_wrongly},
    {"ui.area.scrolls_under_a_drag", test_area_scrolls_under_a_drag},
    {"ui.area.child_into_view_with_insets", test_area_child_into_view_with_insets},
    {"ui.area.semantics", test_area_semantics},
    {"ui.area.semantics_one_axis", test_area_semantics_one_axis},
    {"ui.area.extends_without_a_flag", test_area_extends_without_a_flag},
    {"ui.area.destroys_itself", test_area_destroys_itself},
    {"ui.area.when", test_area_when},
    {"ui.area.arguments", test_area_arguments},
    {"ui.area.out_of_memory", test_area_out_of_memory},
    {"ui.area.said_out_of_layout", test_area_said_out_of_layout},
    {"ui.area.anything", test_area_anything},
    {"ui.area.area_and_empty_row_limits", test_area_area_and_empty_row_limits},
    {"ui.area.follow_stops_when_pos_stalls", test_area_follow_stops_when_pos_stalls},
    {"ui.area.register_already_exists_under_oom", test_area_register_already_exists_under_oom},
};
LNV_TEST_SUITE_COUNT(ui_area);
