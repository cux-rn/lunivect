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
    double letters;           /* > 0: the height is `letters` / the width of the view, in whole rows */
    uint32_t touch_drag;      /* for the left half of the widget */
    uint64_t follow;          /* follow this pointer */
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
    LNV_UNUSED(self);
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
    for (i = 0; i < 8; ++i) { /* until the width that the text was laid out in is the one that there is */
        const float w = i == 0 ? c.area.w : y->view.w;
        if (y->letters > 0.0) c.height = ceil(y->letters / (double)w) * (double)AR_ROW;
        y->sets++;
        LNV_CHECK_OK(lnv_scroll_area_set_content(self->ui, self->node, &c, &y->view));
        if (!(y->letters > 0.0) || y->view.w == w) break;
    }
    LNV_CHECK(i < 3);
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
        lnv_canvas_fill_rect(canvas, lnv_rect(sc.view.x, y, sc.view.w, AR_ROW * 0.5f), &p);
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
        if (y->follow != 0u) y->selected++;
    }
    if (e->type == LNV_UI_EVENT_POINTER_DOWN && y->follow != 0u) {
        LNV_CHECK_OK(lnv_node_capture_pointer(self->ui, self->node, e->input->u.pointer.pointer_id));
        y->follow = e->input->u.pointer.pointer_id;
    }
    if (e->type == LNV_UI_EVENT_POINTER_MOVE && y->follow != 0u && lnv_uiev_has_captured_(self->ui, self->node, y->follow)) {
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

typedef struct ArRig_ {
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

static bool ar_open_(ArRig_ *g, float w, float h)
{
    LnvContextDesc cd = lnv_context_desc_default();
    memset(g, 0, sizeof(*g));
    lnv_tracking_allocator_init(&g->ta, NULL);
    cd.allocator = &g->ta.iface;
    g->w = w;
    g->h = h;
    g->scale = 1.0f;
    g->t = 1000 * AR_MS;
    g->says.c = lnv_scroll_content_default();
    if (lnv_context_create(&cd, &g->ctx) != LNV_OK || lnv_ui_create(g->ctx, NULL, &g->ui) != LNV_OK) return false;
    if (lnv_ui_register_builtin_widgets(g->ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED) != LNV_OK) return false;
    g->area = ar_class_(g->ui);
    g->kid = ar_kid_class_(g->ui);
    return g->area != 0u && g->kid != 0u;
}

static void ar_close_(ArRig_ *g)
{
    LnvAllocStats st;
    if (g->list.count > 0u && lnv_ui_get_node_(g->ui, g->node) != NULL) LNV_CHECK_OK(lnv_list_view_set_model(g->ui, g->node, NULL));
    lnv_ui_destroy(g->ui);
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

/* A node of `cls` in the root. */
static LnvNode ar_make_(ArRig_ *g, LnvWidgetClassId cls, float w, float h)
{
    LnvNode n = {0u};
    g_ar_says = &g->says;
    LNV_CHECK_OK(lnv_node_create(g->ui, cls, &n));
    ar_size_(g, n, w, h);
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
        const ArStep_ s = steps[i];
        const char *at = strchr("dmuDMUs", s.kind);
        frames = s.kind == '.' ? (int)s.x : 1;
        for (k = 0; k < 2; ++k) {
            ArRig_ *g = &r[k];
            const int64_t t = g->t + AR_FRAME;
            if (s.kind == 'w') ar_wheel_(g, 20.0f, 20.0f, 0.0f, s.x, 0u, 0u);
            if (s.kind == 'p') ar_wheel_(g, 20.0f, 20.0f, 0.0f, s.x, LNV_WHEEL_PRECISE, 0u);
            if (at != NULL) {
                static const LnvEventType types[3] = {LNV_EVENT_POINTER_DOWN, LNV_EVENT_POINTER_MOVE, LNV_EVENT_POINTER_UP};
                const int j = (int)(at - "dmuDMUs");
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

LNV_TEST_SUITE(ui_area) = {
    {"ui.area.wheel_like_a_list", test_area_wheel_like_a_list},
    {"ui.area.bar_like_a_list", test_area_bar_like_a_list},
    {"ui.area.finger_like_a_list", test_area_finger_like_a_list},
};
LNV_TEST_SUITE_COUNT(ui_area);
