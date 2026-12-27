/*
 * Lunivect UI tests: a ScrollArea whose content can be zoomed (RFC-0043 §18.1).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lunivect/ui.h"
#include "lunivect/ui_custom.h"
#include "lunivect/ui_drag.h"
#include "lunivect/ui_widgets.h"
#include "ui_internal.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ZM_FRAME 16666667LL
#define ZM_MS 1000000LL
#define ZM_STEP 1.2 /* a notch of the wheel */

/* ==== The widget ============================================================================= */

typedef struct ZmSays_ {
    LnvZoomContent c;         /* area.w 0: all of the box but `left` and `top` */
    float left, top;          /* a ruler */
    bool plain;               /* lnv_scroll_area_set_content instead */
    LnvNode child;            /* a child of the widget, at `child_rect` of the content */
    LnvRect child_rect;
    LnvUiEventType handles;   /* `event` returns true for this one */
    bool holds;               /* it captures the pointer when it is pressed */
    bool pulls;               /* while it holds the pointer the content becomes wider */
    LnvUiEventType destroy;   /* in this event, `victim` */
    LnvNode victim;
    bool counters;            /* it scrolls by itself in SCROLL, once */
    /* heard */
    uint32_t arranges, draws, heard[64];
    double told_zoom, told_x; /* what there was in the last SCROLL */
    LnvScrollEventArgs last;
    LnvVec2 sum;
    LnvResult set;
    LnvRect view;
} ZmSays_;

typedef struct ZmState_ {
    ZmSays_ *says;
} ZmState_;

static ZmSays_ *g_zm_says;

static LnvResult zm_init_(const LnvWidgetSelf *self)
{
    ((ZmState_ *)self->state)->says = g_zm_says;
    return LNV_OK;
}

static LnvMeasureResult zm_measure_(const LnvWidgetSelf *self, LnvConstraints c)
{
    LnvMeasureResult r;
    const LnvNode child = lnv_node_first_child(self->ui, self->node);
    if (child.id != 0u) (void)lnv_widget_measure_child(self, child, c);
    r.size = lnv_vec2(c.min_width, c.min_height);
    r.baseline = NAN;
    return r;
}

static void zm_arrange_(const LnvWidgetSelf *self, LnvRect box)
{
    ZmSays_ *y = ((ZmState_ *)self->state)->says;
    LnvZoomContent c = y->c;
    y->arranges++;
    if (!(c.area.w > 0.0f)) {
        c.area = lnv_rect(box.x + y->left, box.y + y->top, fmaxf(0.0f, box.w - y->left), fmaxf(0.0f, box.h - y->top));
    }
    if (y->plain) {
        LnvScrollContent s = lnv_scroll_content_default();
        s.area = c.area;
        s.x = c.x;
        s.y = c.y;
        s.width = c.width;
        s.height = c.height;
        y->set = lnv_scroll_area_set_content(self->ui, self->node, &s, &y->view);
    } else {
        y->set = lnv_scroll_area_set_zoom_content(self->ui, self->node, &c, &y->view);
    }
    if (y->child.id != 0u) {
        LnvZoomState z = lnv_zoom_state_init();
        LNV_CHECK_OK(lnv_scroll_area_zoom_state(self->ui, self->node, &z));
        lnv_widget_arrange_child(self, y->child, lnv_zoom_rect(&z, (double)y->child_rect.x, (double)y->child_rect.y, (double)y->child_rect.w,
                                                               (double)y->child_rect.h));
    }
}

static bool zm_event_(const LnvWidgetSelf *self, LnvUiEvent *e)
{
    ZmSays_ *y = ((ZmState_ *)self->state)->says;
    if (e->type < LNV_ARRAY_COUNT(y->heard)) y->heard[e->type]++;
    if (e->type == LNV_UI_EVENT_SCROLL && e->target.id == self->node.id) {
        LnvZoomState z = lnv_zoom_state_init();
        LNV_CHECK_OK(lnv_scroll_area_zoom_state(self->ui, self->node, &z));
        y->told_zoom = z.zoom_x;
        y->told_x = z.x;
        y->last = *(const LnvScrollEventArgs *)e->args;
        y->sum.x += y->last.delta.x;
        y->sum.y += y->last.delta.y;
        if (y->counters) {
            y->counters = false;
            LNV_CHECK_OK(lnv_scroll_area_scroll_to(self->ui, self->node, 7.0, 9.0, false));
        }
    }
    if (e->type == LNV_UI_EVENT_POINTER_DOWN && y->holds) {
        LNV_CHECK_OK(lnv_node_capture_pointer(self->ui, self->node, e->input->u.pointer.pointer_id));
        return true;
    }
    if (e->type == LNV_UI_EVENT_POINTER_MOVE && y->pulls && e->input->u.pointer.buttons != 0u) {
        LnvZoomState z = lnv_zoom_state_init();
        double x, unused;
        LNV_CHECK_OK(lnv_scroll_area_zoom_state(self->ui, self->node, &z));
        lnv_zoom_from_view(&z, e->position, &x, &unused);
        if (x > y->c.x + y->c.width) y->c.width = x - y->c.x;
        lnv_node_invalidate_layout(self->ui, self->node);
    }
    if (y->destroy != 0u && e->type == y->destroy) {
        y->destroy = 0u;
        lnv_node_destroy(self->ui, y->victim);
        return false;
    }
    return y->handles != 0u && e->type == y->handles;
}

static const LnvWidgetCallbacks g_zm_cb = {
    .size = (uint32_t)sizeof(LnvWidgetCallbacks),
    .init = zm_init_,
    .measure = zm_measure_,
    .arrange = zm_arrange_,
    .event = zm_event_,
};

static const LnvWidgetCallbacks g_zm_quiet_cb = { /* a widget without `event` */
    .size = (uint32_t)sizeof(LnvWidgetCallbacks),
    .init = zm_init_,
    .measure = zm_measure_,
    .arrange = zm_arrange_,
};

/* ==== A UI with one of them ================================================================== */

typedef struct ZmRig_ {
    LnvTrackingAllocator ta;
    LnvContext *ctx;
    LnvUi *ui;
    int64_t t;
    float w, h, scale;
    LnvWidgetClassId cls, quiet;
    LnvNode node;
    ZmSays_ says, *other;      /* what a second one says, while it is made */
    LnvSystemCursor cursor;
    uint32_t buttons;          /* that are down */
    LnvPointerType kind;       /* 0: a mouse */
    uint32_t keys, moves, presses, cancels, clicks; /* what the root hears, if nobody has handled it */
    double px;                 /* a pixel, DIP */
} ZmRig_;

static LnvResult zm_host_cursor_(void *user, LnvSystemCursor cursor)
{
    ((ZmRig_ *)user)->cursor = cursor;
    return LNV_OK;
}

static void zm_on_(LnvUi *ui, LnvUiEvent *e, void *user)
{
    ZmRig_ *g = (ZmRig_ *)user;
    LNV_UNUSED(ui);
    if (e->type == LNV_UI_EVENT_KEY_DOWN) g->keys++;
    if (e->type == LNV_UI_EVENT_POINTER_MOVE) g->moves++;
    if (e->type == LNV_UI_EVENT_POINTER_DOWN) g->presses++;
    if (e->type == LNV_UI_EVENT_POINTER_CANCEL) g->cancels++;
    if (e->type == LNV_UI_EVENT_CLICK) g->clicks++;
}

static bool zm_open_(ZmRig_ *g)
{
    static const LnvUiEventType types[] = {LNV_UI_EVENT_KEY_DOWN, LNV_UI_EVENT_POINTER_MOVE, LNV_UI_EVENT_POINTER_DOWN,
                                           LNV_UI_EVENT_POINTER_CANCEL, LNV_UI_EVENT_CLICK};
    LnvContextDesc cd = lnv_context_desc_default();
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvUiHostServices host;
    LnvWidgetClassDesc d = lnv_widget_class_desc_default();
    uint32_t i;
    memset(g, 0, sizeof(*g));
    memset(&host, 0, sizeof(host));
    host.size = (uint32_t)sizeof(host);
    host.user = g;
    host.set_cursor = zm_host_cursor_;
    ud.host = &host;
    lnv_tracking_allocator_init(&g->ta, NULL);
    cd.allocator = &g->ta.iface;
    cd.flags |= LNV_CONTEXT_CHECK_THREAD;
    g->w = 600.0f;
    g->h = 400.0f;
    g->scale = 1.0f;
    g->t = 1000 * ZM_MS;
    g->says.c = lnv_zoom_content_default();
    if (lnv_context_create(&cd, &g->ctx) != LNV_OK) return false;
    if (lnv_ui_create(g->ctx, &ud, &g->ui) != LNV_OK) return false;
    if (lnv_ui_register_builtin_widgets(g->ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED) != LNV_OK) return false;
    if (lnv_ui_register_widget_scroll_area(g->ui) == LNV_ERR_OUT_OF_MEMORY) return false;
    d.name = "ZmArea";
    d.base = "ScrollArea";
    d.focusable = true;
    d.content = LNV_CONTENT_MULTIPLE;
    d.callbacks = &g_zm_cb;
    d.state_size = sizeof(ZmState_);
    LNV_CHECK_OK(lnv_ui_register_widget(g->ui, &d, &g->cls));
    d.name = "ZmQuiet";
    d.callbacks = &g_zm_quiet_cb;
    LNV_CHECK_OK(lnv_ui_register_widget(g->ui, &d, &g->quiet));
    for (i = 0u; i < LNV_ARRAY_COUNT(types); ++i) {
        LNV_CHECK_OK(lnv_node_on(g->ui, lnv_ui_root(g->ui), types[i], 0u, zm_on_, g, NULL));
    }
    return true;
}

static void zm_close_(ZmRig_ *g)
{
    LnvAllocStats st;
    lnv_ui_destroy(g->ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(g->ctx), 0u);
    lnv_context_destroy(g->ctx);
    lnv_tracking_allocator_stats(&g->ta, &st);
    LNV_CHECK_EQ_U64(st.live_bytes, 0u);
    lnv_tracking_allocator_destroy(&g->ta);
}

static void zm_frame_(ZmRig_ *g, int64_t dt)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    g->t += dt;
    g->px = 1.0 / (double)g->scale;
    fi.time_ns = g->t;
    fi.width = g->w;
    fi.height = g->h;
    fi.content_scale = g->scale;
    LNV_CHECK_OK(lnv_ui_begin_frame(g->ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(g->ui));
}

/* Until nothing moves any more. Returns how many frames that has taken. */
static int zm_settle_(ZmRig_ *g)
{
    int i;
    for (i = 0; i < 1000; ++i) {
        int64_t deadline = INT64_MAX;
        if (!lnv_ui_needs_frame(g->ui, &deadline)) return i;
        zm_frame_(g, ZM_FRAME);
    }
    LNV_CHECK(false);
    return i;
}

static void zm_place_(ZmRig_ *g, LnvNode n, float w, float h)
{
    LnvValue v;
    LNV_CHECK_OK(lnv_node_set_length(g->ui, n, LNV_PROP_WIDTH, lnv_length_dp(w)));
    LNV_CHECK_OK(lnv_node_set_length(g->ui, n, LNV_PROP_HEIGHT, lnv_length_dp(h)));
    LNV_CHECK_OK(lnv_node_set_enum(g->ui, n, LNV_PROP_H_ALIGN, LNV_PROP_H_ALIGN_START));
    LNV_CHECK_OK(lnv_node_set_enum(g->ui, n, LNV_PROP_V_ALIGN, LNV_PROP_V_ALIGN_START));
    memset(&v, 0, sizeof(v)); /* neither a border nor round corners: the numbers are easier */
    v.type = LNV_VALUE_THICKNESS;
    LNV_CHECK_OK(lnv_node_set(g->ui, n, LNV_PROP_BORDER_THICKNESS, &v));
}

/* A widget of `cls` in `parent`, w x h; its bars take no room and ask for no frames. */
static LnvNode zm_make_(ZmRig_ *g, LnvNode parent, LnvWidgetClassId cls, float w, float h)
{
    LnvNode n = {0u};
    g_zm_says = g->other != NULL ? g->other : &g->says;
    LNV_CHECK_OK(lnv_node_create(g->ui, cls, &n));
    zm_place_(g, n, w, h);
    if (lnv_ui_kind_(g->ui, lnv_ui_get_node_(g->ui, n)) == LNV_WIDGET_SCROLL_AREA) {
        LNV_CHECK_OK(lnv_node_set_enum(g->ui, n, LNV_PROP_SCROLL_BAR_VISIBILITY, LNV_PROP_SCROLL_BAR_VISIBILITY_NEVER));
        LNV_CHECK_OK(lnv_node_set_bool(g->ui, n, LNV_PROP_SMOOTH_SCROLL, true));
    }
    LNV_CHECK_OK(lnv_node_append(g->ui, parent, n));
    return n;
}

/* The one that the test is about: 400 x 300 with this content and these ends, in both directions. */
static bool zm_begin_(ZmRig_ *g, double x, double y, double w, double h, LnvZoomEnds ends)
{
    if (!zm_open_(g)) return false;
    g->says.c.x = x;
    g->says.c.y = y;
    g->says.c.width = w;
    g->says.c.height = h;
    g->says.c.ends_x = g->says.c.ends_y = ends;
    g->node = zm_make_(g, lnv_ui_root(g->ui), g->cls, 400.0f, 300.0f);
    return true;
}

static LnvZoomState zm_state_(const ZmRig_ *g)
{
    LnvZoomState z = lnv_zoom_state_init();
    LNV_CHECK_OK(lnv_scroll_area_zoom_state(g->ui, g->node, &z));
    return z;
}

static LnvScrollState zm_scroll_(const ZmRig_ *g)
{
    LnvScrollState s = lnv_scroll_state_init();
    LNV_CHECK_OK(lnv_scroll_area_state(g->ui, g->node, &s));
    return s;
}

static void zm_wheel_(ZmRig_ *g, float x, float y, float dx, float dy, uint32_t flags, LnvKeyMods mods)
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

static void zm_button_(ZmRig_ *g, LnvEventType type, LnvPointerButton button, float x, float y)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    if (type == LNV_EVENT_POINTER_DOWN) g->buttons |= LNV_BUTTON_MASK(button);
    if (type == LNV_EVENT_POINTER_UP) g->buttons &= ~LNV_BUTTON_MASK(button);
    ev.type = type;
    ev.timestamp_ns = g->t;
    ev.u.pointer.pointer_type = g->kind;
    ev.u.pointer.button = button;
    ev.u.pointer.buttons = g->buttons;
    ev.u.pointer.clicks = button != LNV_BUTTON_NONE ? 1u : 0u;
    ev.u.pointer.x = x;
    ev.u.pointer.y = y;
    LNV_CHECK_OK(lnv_ui_push_event(g->ui, &ev));
}

static void zm_down_(ZmRig_ *g, LnvPointerButton b, float x, float y) { zm_button_(g, LNV_EVENT_POINTER_DOWN, b, x, y); }
static void zm_up_(ZmRig_ *g, LnvPointerButton b, float x, float y) { zm_button_(g, LNV_EVENT_POINTER_UP, b, x, y); }
static void zm_move_(ZmRig_ *g, float x, float y) { zm_button_(g, LNV_EVENT_POINTER_MOVE, LNV_BUTTON_NONE, x, y); }

static void zm_key_(ZmRig_ *g, LnvEventType type, LnvKey key)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.timestamp_ns = g->t;
    ev.u.key.key = key;
    LNV_CHECK_OK(lnv_ui_push_event(g->ui, &ev));
}

static void zm_window_(ZmRig_ *g, bool focused)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = focused ? LNV_EVENT_WINDOW_FOCUS_GAINED : LNV_EVENT_WINDOW_FOCUS_LOST;
    ev.timestamp_ns = g->t;
    LNV_CHECK_OK(lnv_ui_push_event(g->ui, &ev));
}

static void zm_pinch_(ZmRig_ *g, LnvGesturePhase phase, float x, float y, float scale)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_GESTURE_PINCH;
    ev.timestamp_ns = g->t;
    ev.u.gesture.phase = phase;
    ev.u.gesture.finger_count = 2u;
    ev.u.gesture.center_x = x;
    ev.u.gesture.center_y = y;
    ev.u.gesture.scale = scale;
    LNV_CHECK_OK(lnv_ui_push_event(g->ui, &ev));
}

static void zm_finger_(ZmRig_ *g, LnvEventType type, uint64_t id, float x, float y)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.timestamp_ns = g->t;
    ev.u.pointer.pointer_type = LNV_POINTER_TOUCH;
    ev.u.pointer.pointer_id = id;
    ev.u.pointer.button = type == LNV_EVENT_POINTER_MOVE ? LNV_BUTTON_NONE : LNV_BUTTON_LEFT;
    ev.u.pointer.buttons = type == LNV_EVENT_POINTER_UP ? 0u : LNV_BUTTON_MASK(LNV_BUTTON_LEFT);
    ev.u.pointer.clicks = 1u;
    ev.u.pointer.x = x;
    ev.u.pointer.y = y;
    LNV_CHECK_OK(lnv_ui_push_event(g->ui, &ev));
}

typedef struct ZmPoint_ {
    double x, y;
} ZmPoint_;

/* The content that is seen at a point of the widget. */
static ZmPoint_ zm_under_(const ZmRig_ *g, float x, float y)
{
    const LnvZoomState z = zm_state_(g);
    ZmPoint_ p;
    lnv_zoom_from_view(&z, lnv_vec2(x, y), &p.x, &p.y);
    return p;
}

/* How far, in pixels, a point of the content is from where it has to be. */
static double zm_off_(const ZmRig_ *g, ZmPoint_ p, float x, float y)
{
    const LnvZoomState z = zm_state_(g);
    const double dx = (double)z.view.x + (p.x - z.x) * z.zoom_x - (double)x, dy = (double)z.view.y + (p.y - z.y) * z.zoom_y - (double)y;
    return fmax(fabs(dx), fabs(dy)) * (double)g->scale;
}

#define ZM_NEAR(a, b, eps) LNV_CHECK(fabs((a) - (b)) <= (eps))

/* ==== What it has to be ====================================================================== */

/* Written from RFC-0043 §18.1, and not from the code: a point of the content, and a factor. */
typedef struct ZmModel_ {
    const LnvZoomContent *c;
    double zoom[2], pos[2];   /* DIP at the corner of the view, exactly */
    double view[2];
} ZmModel_;

static LnvZoomEnds zm_ends_(const ZmModel_ *m, int a) { return a == 0 ? m->c->ends_x : m->c->ends_y; }

/* Where the content may go on axis `a`, beginning at `from`. */
static void zm_range_(const ZmModel_ *m, int a, double from, double *lo, double *hi)
{
    const double begin = (a == 0 ? m->c->x : m->c->y) * m->zoom[a], size = (a == 0 ? m->c->width : m->c->height) * m->zoom[a];
    const double view = m->view[a];
    switch (zm_ends_(m, a)) {
    case LNV_ZOOM_ENDS_HARD:
        *lo = begin;
        *hi = begin + fmax(0.0, size - view);
        break;
    case LNV_ZOOM_ENDS_CENTER:
        *lo = size < view ? begin - (view - size) / 2.0 : begin;
        *hi = size < view ? *lo : begin + size - view;
        break;
    case LNV_ZOOM_ENDS_FREE: {
        const double seen = size < 48.0 ? size : 48.0; /* so much stays in view */
        *lo = begin + seen - view;
        *hi = begin + size - seen;
        if (from < *lo) *lo = from; /* a zoom has brought it there: it does not jump back */
        if (from > *hi) *hi = from;
        break;
    }
    default:
        *lo = -INFINITY;
        *hi = INFINITY;
        break;
    }
}

static void zm_model_shift_(ZmModel_ *m, double dx, double dy)
{
    int a;
    for (a = 0; a < 2; ++a) {
        double lo, hi;
        zm_range_(m, a, m->pos[a], &lo, &hi);
        m->pos[a] = fmin(fmax(m->pos[a] + (a == 0 ? dx : dy), lo), hi);
    }
}

/* Only ends that are never seen limit a zoom. */
static void zm_model_ends_(ZmModel_ *m)
{
    int a;
    for (a = 0; a < 2; ++a) {
        double lo, hi;
        if (zm_ends_(m, a) >= LNV_ZOOM_ENDS_FREE) continue;
        zm_range_(m, a, m->pos[a], &lo, &hi);
        m->pos[a] = fmin(fmax(m->pos[a], lo), hi);
    }
}

static void zm_model_zoom_(ZmModel_ *m, double x, double y, double by)
{
    const double at[2] = {x, y};
    double f = fmin(by, fmin(m->c->max_zoom / m->zoom[0], m->c->max_zoom / m->zoom[1]));
    int a;
    f = fmax(f, fmax(m->c->min_zoom / m->zoom[0], m->c->min_zoom / m->zoom[1]));
    for (a = 0; a < 2; ++a) {
        const double point = (m->pos[a] + at[a]) / m->zoom[a];
        m->zoom[a] *= f;
        m->pos[a] = point * m->zoom[a] - at[a];
    }
    zm_model_ends_(m);
}

static void zm_model_center_(ZmModel_ *m, double x, double y, double zoom)
{
    const double p[2] = {x, y};
    int a;
    for (a = 0; a < 2; ++a) {
        m->zoom[a] = fmin(fmax(zoom, m->c->min_zoom), m->c->max_zoom);
        m->pos[a] = p[a] * m->zoom[a] - m->view[a] / 2.0;
    }
    zm_model_ends_(m);
}

/* What is drawn is not further than half a pixel from what the model says, and the zoom is the same. */
static bool zm_model_is_(const ZmRig_ *g, const ZmModel_ *m)
{
    const LnvZoomState z = zm_state_(g);
    const double dx = (z.x * z.zoom_x - m->pos[0]) * (double)g->scale, dy = (z.y * z.zoom_y - m->pos[1]) * (double)g->scale;
    const double room = 0.5 + 1e-6 + 1e-12 * fmax(fabs(m->pos[0]), fabs(m->pos[1]));
    const bool ok = fabs(z.zoom_x / m->zoom[0] - 1.0) < 1e-9 && fabs(z.zoom_y / m->zoom[1] - 1.0) < 1e-9 && fabs(dx) <= room && fabs(dy) <= room;
    if (!ok) {
        printf("zoom %.17g (%.17g), %.17g (%.17g); off by %.9g, %.9g pixels\n", z.zoom_x, m->zoom[0], z.zoom_y, m->zoom[1], dx, dy);
    }
    return ok;
}

static ZmModel_ zm_model_(const ZmRig_ *g)
{
    const LnvScrollState s = zm_scroll_(g);
    const LnvZoomState z = zm_state_(g);
    ZmModel_ m;
    m.c = &g->says.c;
    m.zoom[0] = z.zoom_x;
    m.zoom[1] = z.zoom_y;
    m.pos[0] = s.pos_x;
    m.pos[1] = s.pos_y;
    m.view[0] = (double)z.view.w;
    m.view[1] = (double)z.view.h;
    return m;
}

static uint32_t zm_random_(uint32_t *io)
{
    uint32_t v = *io;
    v ^= v << 13;
    v ^= v >> 17;
    v ^= v << 5;
    return *io = v;
}

static float zm_between_(uint32_t *io, float lo, float hi)
{
    return lo + (hi - lo) * (float)(zm_random_(io) % 10001u) / 10000.0f;
}

/* ==== Tests ================================================================================== */

/* The wheel: 1.2 for a notch, smoothly, and the point under the pointer does not move at any time. */
static void test_zoom_wheel(void)
{
    static ZmRig_ g;
    static const float scales[] = {1.0f, 1.25f, 1.5f, 1.75f, 2.0f};
    uint32_t i;
    for (i = 0u; i < LNV_ARRAY_COUNT(scales); ++i) {
        ZmPoint_ p;
        double last = 1.0;
        int k, frames = 0;
        LNV_REQUIRE(zm_begin_(&g, -300.0, 100.0, 1700.0, 900.0, LNV_ZOOM_ENDS_FREE));
        g.says.c.flags |= LNV_ZOOM_WHEEL;
        g.scale = scales[i];
        zm_frame_(&g, ZM_FRAME);
        LNV_CHECK(zm_state_(&g).zoom_x == 1.0 && zm_state_(&g).zoom_y == 1.0 && !zm_state_(&g).moving);
        LNV_CHECK(g.says.set == LNV_OK && g.says.view.w == 400.0f && zm_state_(&g).view.h == 300.0f);
        p = zm_under_(&g, 311.3f, 77.7f);
        zm_wheel_(&g, 311.3f, 77.7f, 0.0f, 1.0f, 0u, 0u);
        for (k = 0; k < 60; ++k) {
            LnvZoomState z;
            zm_frame_(&g, 8 * ZM_MS);
            z = zm_state_(&g);
            LNV_CHECK(zm_off_(&g, p, 311.3f, 77.7f) <= 1.0); /* the pointer was not on a whole pixel at the beginning either */
            LNV_CHECK(z.zoom_x >= last && z.zoom_x == z.zoom_y);
            last = z.zoom_x;
            if (z.moving) frames++;
        }
        LNV_CHECK(frames > 15 && frames < 45);
        ZM_NEAR(last, ZM_STEP, 1e-12);
        LNV_CHECK_EQ_INT(zm_settle_(&g), 0);
        /* Two notches on the way: twice as far, and back again. */
        zm_wheel_(&g, 50.0f, 50.0f, 0.0f, 1.0f, 0u, 0u);
        zm_frame_(&g, ZM_FRAME);
        zm_frame_(&g, ZM_FRAME);
        LNV_CHECK(zm_state_(&g).zoom_x > 1.2 && zm_state_(&g).zoom_x < 1.44);
        zm_wheel_(&g, 200.0f, 90.0f, 0.0f, 1.0f, 0u, 0u);
        (void)zm_settle_(&g);
        ZM_NEAR(zm_state_(&g).zoom_x, ZM_STEP * ZM_STEP * ZM_STEP, 1e-9);
        zm_wheel_(&g, 200.0f, 90.0f, 0.0f, -3.0f, 0u, 0u);
        (void)zm_settle_(&g);
        ZM_NEAR(zm_state_(&g).zoom_x, 1.0, 1e-9);
        zm_close_(&g);
    }
}

/* Everything that a user can do, in any order, and the application as well: after each one it is where the definition says, to half a
 * pixel. The model is never told where the content is, so errors would add up. */
static void zm_anything_(uint32_t seed, LnvZoomEnds ends, double x, double y, double w, double h)
{
    static ZmRig_ g;
    static const float scales[] = {1.0f, 1.25f, 1.5f, 1.75f, 2.0f};
    ZmModel_ m;
    uint32_t r = seed, i;
    LNV_REQUIRE(zm_begin_(&g, x, y, w, h, ends));
    g.says.c.min_zoom = 0.05;
    g.says.c.max_zoom = 64.0;
    LNV_CHECK_OK(lnv_node_focus(g.ui, g.node, LNV_FOCUS_PROGRAM));
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK_OK(lnv_node_focus(g.ui, g.node, LNV_FOCUS_PROGRAM));
    m = zm_model_(&g);
    for (i = 0u; i < 400u; ++i) {
        const float px = zm_between_(&r, 0.0f, m.view[0] > 1.0 ? (float)m.view[0] - 1.0f : 0.0f);
        const float py = zm_between_(&r, 0.0f, m.view[1] > 1.0 ? (float)m.view[1] - 1.0f : 0.0f);
        const float tx = zm_between_(&r, -500.0f, 900.0f) + 0.55f, ty = zm_between_(&r, -500.0f, 900.0f) + 0.55f;
        const float by = zm_between_(&r, 0.05f, 2.0f) * ((zm_random_(&r) & 1u) != 0u ? 1.0f : -1.0f); /* less than 0.01 DIP is no movement */
        const uint32_t what = zm_random_(&r) % 14u, more = 1u + zm_random_(&r) % 4u, flag = zm_random_(&r) % 2u;
        uint32_t k;
        switch (what) {
        case 0: /* a notch or two */
            zm_wheel_(&g, px, py, 0.0f, (float)more - 2.5f > 0.0f ? 1.0f : -1.0f, 0u, LNV_MOD_CTRL);
            zm_model_zoom_(&m, (double)px, (double)py, (float)more - 2.5f > 0.0f ? ZM_STEP : 1.0 / ZM_STEP);
            break;
        case 1: /* a touchpad in Windows: a unit of 1 DIP here, so 48 are a notch */
            for (k = 0u; k < more; ++k) {
                zm_wheel_(&g, px, py, 0.0f, by * 20.0f, LNV_WHEEL_PRECISE, LNV_MOD_CTRL);
                zm_model_zoom_(&m, (double)px, (double)py, pow(ZM_STEP, (double)(by * 20.0f) * (double)(1.0f / 48.0f)));
                zm_frame_(&g, 10 * ZM_MS);
            }
            break;
        case 2: { /* one elsewhere, and the fingers move at the same time */
            float cx = px, cy = py;
            zm_pinch_(&g, LNV_GESTURE_BEGIN, px, py, 1.0f);
            for (k = 0u; k < more; ++k) {
                const float nx = zm_between_(&r, 0.0f, 100.0f), ny = zm_between_(&r, 0.0f, 100.0f), f = 1.0f + by * 0.1f;
                zm_pinch_(&g, LNV_GESTURE_UPDATE, nx, ny, f);
                if (flag != 0u) zm_frame_(&g, ZM_FRAME);
                zm_model_zoom_(&m, (double)cx, (double)cy, (double)f);
                zm_model_shift_(&m, (double)cx - (double)nx, (double)cy - (double)ny);
                cx = nx;
                cy = ny;
            }
            zm_pinch_(&g, flag != 0u ? LNV_GESTURE_END : LNV_GESTURE_CANCEL, cx, cy, 1.0f);
            break;
        }
        case 3:
        case 4: { /* the middle button, or the left one with Space: what is held stays under the pointer as far as it can */
            const LnvPointerButton button = what == 3u ? LNV_BUTTON_MIDDLE : LNV_BUTTON_LEFT;
            const double hx = (m.pos[0] + (double)px) / m.zoom[0], hy = (m.pos[1] + (double)py) / m.zoom[1];
            if (what == 4u) zm_key_(&g, LNV_EVENT_KEY_DOWN, LNV_KEY_SPACE);
            zm_down_(&g, button, px, py);
            for (k = 0u; k <= more; ++k) {
                const float qx = k == more ? tx : zm_between_(&r, -500.0f, 900.0f), qy = k == more ? ty : zm_between_(&r, -500.0f, 900.0f);
                zm_move_(&g, qx, qy);
                if (flag != 0u) zm_frame_(&g, ZM_FRAME);
                zm_model_shift_(&m, hx * m.zoom[0] - (double)qx - m.pos[0], hy * m.zoom[1] - (double)qy - m.pos[1]);
            }
            zm_up_(&g, button, tx, ty);
            if (what == 4u) zm_key_(&g, LNV_EVENT_KEY_UP, LNV_KEY_SPACE);
            break;
        }
        case 5: /* two fingers on a touchpad scroll */
            zm_wheel_(&g, px, py, -tx * 0.1f, ty * 0.1f, LNV_WHEEL_PRECISE, 0u);
            zm_model_shift_(&m, (double)(-tx * 0.1f), (double)-(ty * 0.1f));
            break;
        case 6:
            LNV_CHECK_OK(lnv_scroll_area_zoom_by(g.ui, g.node, lnv_vec2(px, py), 1.0 + (double)by * 0.4, 1.0 + (double)by * 0.4, flag != 0u));
            zm_model_zoom_(&m, (double)px, (double)py, 1.0 + (double)by * 0.4);
            break;
        case 7: { /* a point of what is in view to the middle */
            const double cx = (m.pos[0] + (double)px) / m.zoom[0], cy = (m.pos[1] + (double)py) / m.zoom[1], f = exp((double)by);
            LNV_CHECK_OK(lnv_scroll_area_zoom_to(g.ui, g.node, cx, cy, f, f, flag != 0u));
            zm_model_center_(&m, cx, cy, f);
            break;
        }
        case 8: { /* a part of it */
            const double pw = (double)more * 40.0, ph = (double)more * 25.0, cx = x + (double)px, cy = y + (double)py;
            const double f = fmin(1.0, fmin((m.view[0] - 48.0) / pw, (m.view[1] - 48.0) / ph));
            LNV_CHECK_OK(lnv_scroll_area_zoom_to_show(g.ui, g.node, cx, cy, pw, ph, flag != 0u));
            if (m.view[0] >= 96.0 && m.view[1] >= 96.0) zm_model_center_(&m, cx + pw / 2.0, cy + ph / 2.0, f);
            else { /* too little room for the edge: as the header says nothing of it, take what there is */
                (void)zm_settle_(&g);
                m = zm_model_(&g);
            }
            break;
        }
        case 9: /* another size: what is in the corner stays there */
            zm_place_(&g, g.node, zm_between_(&r, 100.0f, 500.0f), zm_between_(&r, 100.0f, 390.0f));
            zm_frame_(&g, ZM_FRAME);
            m.view[0] = (double)zm_state_(&g).view.w;
            m.view[1] = (double)zm_state_(&g).view.h;
            zm_model_ends_(&m);
            break;
        case 10: { /* another window: the size in DIP is about the same */
            g.scale = scales[more];
            zm_frame_(&g, ZM_FRAME);
            m.view[0] = (double)zm_state_(&g).view.w;
            m.view[1] = (double)zm_state_(&g).view.h;
            zm_model_ends_(&m);
            break;
        }
        case 11: /* other content: what is there stays where it is */
            g.says.c.x = x - (double)more * 10.0;
            g.says.c.width = w + (double)more * 25.0;
            g.says.c.y = y + (double)more * 5.0;
            lnv_node_invalidate_layout(g.ui, g.node);
            zm_frame_(&g, ZM_FRAME);
            zm_model_ends_(&m);
            break;
        case 12: /* the other wheel, and with Shift */
            zm_wheel_(&g, px, py, 0.0f, by, LNV_WHEEL_PRECISE, LNV_MOD_SHIFT);
            zm_model_shift_(&m, -(double)by, 0.0);
            break;
        default: { /* it scrolls smoothly, and before that is over somebody zooms: from where it is then */
            zm_wheel_(&g, px, py, 0.0f, by, 0u, 0u);
            zm_frame_(&g, ZM_FRAME);
            zm_frame_(&g, ZM_FRAME);
            m = zm_model_(&g);
            LNV_CHECK_OK(lnv_scroll_area_zoom_by(g.ui, g.node, lnv_vec2(px, py), ZM_STEP, ZM_STEP, true));
            zm_model_zoom_(&m, (double)px, (double)py, ZM_STEP);
            break;
        }
        }
        (void)zm_settle_(&g);
        LNV_CHECK(g.says.set == LNV_OK);
        if (!zm_model_is_(&g, &m)) {
            printf("seed %u, ends %u, step %u: %u\n", (unsigned)seed, (unsigned)ends, (unsigned)i, (unsigned)what);
            LNV_CHECK(false);
            break;
        }
        LNV_CHECK(!zm_state_(&g).moving && !zm_state_(&g).panning);
    }
    zm_close_(&g);
}

static void test_zoom_anything(void)
{
    uint32_t seed;
    for (seed = 1u; seed <= 6u; ++seed) {
        zm_anything_(seed * 7919u, LNV_ZOOM_ENDS_HARD, -200.0, 40.0, 900.0, 700.0);
        zm_anything_(seed * 104729u, LNV_ZOOM_ENDS_CENTER, 0.0, 0.0, 640.0, 480.0);
        zm_anything_(seed * 1299709u, LNV_ZOOM_ENDS_FREE, -500.0, -300.0, 1500.0, 800.0);
        zm_anything_(seed * 15485863u, LNV_ZOOM_ENDS_NONE, 0.0, 0.0, 1000.0, 1000.0);
    }
}

/* The same far away from 0, where a float knows nothing any more. */
static void test_zoom_far_away(void)
{
    uint32_t seed;
    for (seed = 1u; seed <= 4u; ++seed) {
        zm_anything_(seed * 7927u, LNV_ZOOM_ENDS_FREE, 1e9, -2e9, 1500.0, 800.0);
        zm_anything_(seed * 7933u, LNV_ZOOM_ENDS_HARD, 1e9, -2e9, 1500.0, 800.0);
        zm_anything_(seed * 7937u, LNV_ZOOM_ENDS_NONE, 1e9, -2e9, 1500.0, 800.0);
    }
}

/* What each kind of end does. */
static void test_zoom_ends(void)
{
    static ZmRig_ g;
    LnvZoomState z;
    ZmPoint_ p;
    /* As with a text: smaller content is at its beginning, and larger content leaves no gap. */
    LNV_REQUIRE(zm_begin_(&g, 10.0, 20.0, 1000.0, 1000.0, LNV_ZOOM_ENDS_HARD));
    zm_frame_(&g, ZM_FRAME);
    z = zm_state_(&g);
    LNV_CHECK(z.x == 10.0 && z.y == 20.0);
    zm_wheel_(&g, 390.0f, 290.0f, 0.0f, -8.0f, 0u, LNV_MOD_CTRL);
    (void)zm_settle_(&g);
    z = zm_state_(&g);
    LNV_CHECK(z.zoom_x < 0.3 && fabs(z.x * z.zoom_x - 10.0 * z.zoom_x) <= 0.5);
    zm_wheel_(&g, 390.0f, 290.0f, 0.0f, 12.0f, 0u, LNV_MOD_CTRL);
    (void)zm_settle_(&g);
    zm_down_(&g, LNV_BUTTON_MIDDLE, 200.0f, 100.0f);
    zm_move_(&g, -9999.0f, -9999.0f);
    zm_up_(&g, LNV_BUTTON_MIDDLE, -9999.0f, -9999.0f);
    (void)zm_settle_(&g);
    z = zm_state_(&g);
    ZM_NEAR((1010.0 - z.x) * z.zoom_x, 400.0, 0.5);
    ZM_NEAR((1020.0 - z.y) * z.zoom_y, 300.0, 0.5);
    /* A picture: smaller content is in the middle. */
    g.says.c.ends_x = g.says.c.ends_y = LNV_ZOOM_ENDS_CENTER;
    LNV_CHECK_OK(lnv_scroll_area_zoom_to(g.ui, g.node, NAN, NAN, 0.1, 0.1, false));
    lnv_node_invalidate_layout(g.ui, g.node);
    (void)zm_settle_(&g);
    z = zm_state_(&g);
    ZM_NEAR((510.0 - z.x) * z.zoom_x, 200.0, 0.5);
    ZM_NEAR((520.0 - z.y) * z.zoom_y, 150.0, 0.5);
    LNV_CHECK(zm_scroll_(&g).min_x == zm_scroll_(&g).max_x);
    zm_down_(&g, LNV_BUTTON_MIDDLE, 200.0f, 100.0f);
    zm_move_(&g, 300.0f, 200.0f);
    zm_up_(&g, LNV_BUTTON_MIDDLE, 300.0f, 200.0f);
    (void)zm_settle_(&g);
    LNV_CHECK(zm_state_(&g).x == z.x && zm_state_(&g).y == z.y);
    /* A graph: moved as far as it goes, 48 DIP of it are in view. */
    g.says.c.ends_x = g.says.c.ends_y = LNV_ZOOM_ENDS_FREE;
    LNV_CHECK_OK(lnv_scroll_area_zoom_to(g.ui, g.node, NAN, NAN, 1.0, 1.0, false));
    lnv_node_invalidate_layout(g.ui, g.node);
    (void)zm_settle_(&g);
    zm_down_(&g, LNV_BUTTON_MIDDLE, 200.0f, 100.0f);
    zm_move_(&g, 9999.0f, -9999.0f);
    zm_up_(&g, LNV_BUTTON_MIDDLE, 9999.0f, -9999.0f);
    (void)zm_settle_(&g);
    z = zm_state_(&g);
    LNV_CHECK(10.0 - z.x == 400.0 - 48.0 && 1020.0 - z.y == 48.0);
    /* A zoom around a point beside it takes it out of view. It cannot go further, but it can come back. */
    p = zm_under_(&g, 5.0f, 290.0f);
    LNV_CHECK_OK(lnv_scroll_area_zoom_by(g.ui, g.node, lnv_vec2(5.0f, 290.0f), 4.0, 4.0, false));
    (void)zm_settle_(&g);
    LNV_CHECK(zm_off_(&g, p, 5.0f, 290.0f) <= 0.5 + 1e-6);
    z = zm_state_(&g);
    LNV_CHECK((10.0 - z.x) * z.zoom_x > 1000.0 && (1020.0 - z.y) * z.zoom_y < 0.0);
    zm_down_(&g, LNV_BUTTON_MIDDLE, 200.0f, 100.0f);
    zm_move_(&g, 210.0f, 90.0f);
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK(zm_state_(&g).x == z.x && zm_state_(&g).y == z.y);
    zm_move_(&g, 100.0f, 150.0f);
    zm_frame_(&g, ZM_FRAME);
    ZM_NEAR((zm_state_(&g).x - z.x) * z.zoom_x, 100.0, 1e-6);
    ZM_NEAR((zm_state_(&g).y - z.y) * z.zoom_y, -50.0, 1e-6);
    zm_move_(&g, 120.0f, 130.0f); /* and now it is a little closer: not back again */
    zm_frame_(&g, ZM_FRAME);
    ZM_NEAR((zm_state_(&g).x - z.x) * z.zoom_x, 100.0, 1e-6);
    ZM_NEAR((zm_state_(&g).y - z.y) * z.zoom_y, -50.0, 1e-6);
    zm_up_(&g, LNV_BUTTON_MIDDLE, 120.0f, 130.0f);
    (void)zm_settle_(&g);
    /* A map has none. */
    g.says.c.ends_x = g.says.c.ends_y = LNV_ZOOM_ENDS_NONE;
    lnv_node_invalidate_layout(g.ui, g.node);
    zm_frame_(&g, ZM_FRAME);
    z = zm_state_(&g);
    zm_wheel_(&g, 100.0f, 100.0f, -9000.0f, 9000.0f, LNV_WHEEL_PRECISE, 0u);
    (void)zm_settle_(&g);
    ZM_NEAR((zm_state_(&g).x - z.x) * z.zoom_x, -9000.0, 1e-6);
    ZM_NEAR((zm_state_(&g).y - z.y) * z.zoom_y, -9000.0, 1e-6);
    LNV_CHECK(zm_scroll_(&g).min_x == -INFINITY && zm_scroll_(&g).max_y == INFINITY);
    zm_close_(&g);
}

/* What the scroll bar shows: how long it is, and where. */
static void zm_bar_(const ZmRig_ *g, int a, double *out_part, double *out_at)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(g->ui, g->node);
    const LnvUiClassHooks_ *hooks = lnv_uireg_class_by_slot_(g->ui, n->class_slot)->hooks;
    LnvUiScrollBars_ bars;
    LnvUiScrollRange_ range;
    double all;
    memset(&bars, 0, sizeof(bars));
    memset(&range, 0, sizeof(range));
    hooks->scroll_bars(g->ui, n, &bars);
    hooks->scroll_range(g->ui, n, &range);
    LNV_CHECK(bars.shown[a]);
    all = range.back[a] + range.forward[a] - fabs(bars.beyond[a]); /* as ui_scrollbar.c does it */
    *out_part = bars.view[a] / (all + bars.view[a]);
    *out_at = fmin(range.back[a], all) / all;
}

static void test_zoom_bar(void)
{
    static ZmRig_ g;
    double part, at, now, there, last;
    int i;
    LNV_REQUIRE(zm_begin_(&g, 0.0, 0.0, 1000.0, 600.0, LNV_ZOOM_ENDS_FREE));
    LNV_CHECK_OK(lnv_node_set_enum(g.ui, g.node, LNV_PROP_SCROLL_BAR_VISIBILITY, LNV_PROP_SCROLL_BAR_VISIBILITY_AUTO));
    LNV_CHECK_OK(lnv_node_set_enum(g.ui, g.node, LNV_PROP_SCROLL_BAR_STYLE, LNV_PROP_SCROLL_BAR_STYLE_CLASSIC));
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK(zm_state_(&g).view.w == 400.0f - lnv_scroll_area_bar_width(g.ui, g.node));
    zm_bar_(&g, 0, &part, &at);
    last = 2.0;
    for (i = 0; i < 40; ++i) { /* moving it changes nothing but the place */
        zm_wheel_(&g, 100.0f, 100.0f, i == 0 ? -400.0f : 50.0f, 0.0f, LNV_WHEEL_PRECISE, 0u);
        (void)zm_settle_(&g);
        zm_bar_(&g, 0, &now, &there);
        ZM_NEAR(now, part, 1e-12);
        LNV_CHECK(i == 0 ? there == 0.0 : there >= last);
        last = there;
    }
    LNV_CHECK(last == 1.0);
    /* A zoom has taken it out of view: the thumb stays at the end, and is as long as ever. */
    LNV_CHECK_OK(lnv_scroll_area_zoom_by(g.ui, g.node, lnv_vec2(300.0f, 100.0f), 2.0, 2.0, false));
    (void)zm_settle_(&g);
    LNV_CHECK(zm_scroll_(&g).pos_x == zm_scroll_(&g).max_x);
    zm_bar_(&g, 0, &part, &at);
    LNV_CHECK(at == 1.0);
    { /* so a press on its first pixel is not one beside it, which would scroll */
        const float w = zm_state_(&g).view.w, x = w * (float)(1.0 - part) + 1.0f;
        const double pos = zm_scroll_(&g).pos_x;
        zm_move_(&g, x, 295.0f);
        zm_down_(&g, LNV_BUTTON_LEFT, x, 295.0f);
        zm_frame_(&g, ZM_FRAME);
        LNV_CHECK(zm_scroll_(&g).pos_x == pos);
        zm_up_(&g, LNV_BUTTON_LEFT, x, 295.0f);
        (void)zm_settle_(&g);
        LNV_CHECK(zm_scroll_(&g).pos_x == pos);
        zm_move_(&g, x - 4.0f, 295.0f);
        zm_down_(&g, LNV_BUTTON_LEFT, x - 4.0f, 295.0f);
        zm_up_(&g, LNV_BUTTON_LEFT, x - 4.0f, 295.0f);
        (void)zm_settle_(&g);
        LNV_CHECK(zm_scroll_(&g).pos_x < pos);
    }
    LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, 500.0, NAN, false));
    zm_bar_(&g, 0, &now, &at);
    ZM_NEAR(now, part, 1e-12);
    /* The thumb takes it back to where the thumb is, at once. */
    LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, INFINITY, NAN, false));
    LNV_CHECK_OK(lnv_scroll_area_zoom_by(g.ui, g.node, lnv_vec2(300.0f, 100.0f), 2.0, 2.0, false));
    (void)zm_settle_(&g);
    LNV_CHECK(zm_scroll_(&g).pos_x > 4000.0 - 48.0 + 100.0);
    zm_move_(&g, 380.0f, 295.0f);
    zm_down_(&g, LNV_BUTTON_LEFT, 380.0f, 295.0f);
    zm_move_(&g, 379.0f, 295.0f);
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK(zm_scroll_(&g).pos_x < 4000.0 - 48.0 && zm_scroll_(&g).pos_x > 3800.0);
    zm_up_(&g, LNV_BUTTON_LEFT, 379.0f, 295.0f);
    (void)zm_settle_(&g);
    /* A map has no bar, whatever the property says. */
    g.says.c.ends_x = g.says.c.ends_y = LNV_ZOOM_ENDS_NONE;
    LNV_CHECK_OK(lnv_node_set_enum(g.ui, g.node, LNV_PROP_SCROLL_BAR_VISIBILITY, LNV_PROP_SCROLL_BAR_VISIBILITY_ALWAYS));
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK(zm_state_(&g).view.w == 400.0f && zm_state_(&g).view.h == 300.0f);
    zm_close_(&g);
}

/* Who gets what first. */
static void test_zoom_who(void)
{
    static ZmRig_ g;
    LnvZoomState z;
    uint32_t moves, downs;
    LNV_REQUIRE(zm_begin_(&g, 0.0, 0.0, 1000.0, 600.0, LNV_ZOOM_ENDS_FREE));
    g.says.c.flags |= LNV_ZOOM_WHEEL;
    zm_frame_(&g, ZM_FRAME);
    /* The wheel comes to the class first. */
    g.says.handles = LNV_UI_EVENT_POINTER_WHEEL;
    zm_wheel_(&g, 100.0f, 100.0f, 0.0f, 1.0f, 0u, 0u);
    (void)zm_settle_(&g);
    LNV_CHECK(g.says.heard[LNV_UI_EVENT_POINTER_WHEEL] == 1u && zm_state_(&g).zoom_x == 1.0);
    g.says.handles = 0u;
    /* With Shift it scrolls sideways, and on a touchpad it scrolls. */
    zm_wheel_(&g, 100.0f, 100.0f, 0.0f, -1.0f, 0u, LNV_MOD_SHIFT);
    (void)zm_settle_(&g);
    LNV_CHECK(zm_state_(&g).zoom_x == 1.0 && zm_state_(&g).x == 48.0 && zm_state_(&g).y == 0.0);
    zm_wheel_(&g, 100.0f, 100.0f, 0.0f, -30.0f, LNV_WHEEL_PRECISE, 0u);
    (void)zm_settle_(&g);
    LNV_CHECK(zm_state_(&g).zoom_x == 1.0 && zm_state_(&g).y == 30.0);
    zm_wheel_(&g, 100.0f, 100.0f, 0.0f, 1.0f, 0u, LNV_MOD_SUPER);
    (void)zm_settle_(&g);
    ZM_NEAR(zm_state_(&g).zoom_x, 1.2, 1e-12);
    /* The middle button does not come to the class, nor what follows it. */
    zm_move_(&g, 100.0f, 100.0f);
    zm_frame_(&g, ZM_FRAME);
    memset(g.says.heard, 0, sizeof(g.says.heard));
    g.moves = 0u;
    z = zm_state_(&g);
    zm_down_(&g, LNV_BUTTON_MIDDLE, 100.0f, 100.0f);
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK(zm_state_(&g).panning && g.cursor == LNV_CURSOR_GRABBING);
    zm_move_(&g, 90.0f, 120.0f);
    zm_frame_(&g, ZM_FRAME);
    zm_down_(&g, LNV_BUTTON_RIGHT, 90.0f, 120.0f); /* another button does nothing in the meantime */
    zm_up_(&g, LNV_BUTTON_RIGHT, 90.0f, 120.0f);
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK(zm_state_(&g).panning);
    ZM_NEAR((zm_state_(&g).x - z.x) * 1.2, 10.0, 1e-9);
    ZM_NEAR((zm_state_(&g).y - z.y) * 1.2, -20.0, 1e-9);
    zm_up_(&g, LNV_BUTTON_MIDDLE, 90.0f, 120.0f);
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK(!zm_state_(&g).panning && g.cursor == LNV_CURSOR_DEFAULT);
    LNV_CHECK_EQ_U64(g.says.heard[LNV_UI_EVENT_POINTER_DOWN] + g.says.heard[LNV_UI_EVENT_POINTER_MOVE] + g.says.heard[LNV_UI_EVENT_POINTER_UP] +
                     g.says.heard[LNV_UI_EVENT_POINTER_CANCEL] + g.says.heard[LNV_UI_EVENT_CLICK], 0u);
    LNV_CHECK(g.moves == 0u && g.presses == 0u && g.clicks == 0u);
    /* The class drags something: the middle button is not taken from it, and the wheel zooms all the same. */
    g.says.holds = true;
    zm_down_(&g, LNV_BUTTON_LEFT, 100.0f, 100.0f);
    zm_move_(&g, 130.0f, 100.0f);
    zm_frame_(&g, ZM_FRAME);
    downs = g.says.heard[LNV_UI_EVENT_POINTER_DOWN];
    zm_down_(&g, LNV_BUTTON_MIDDLE, 130.0f, 100.0f);
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK(!zm_state_(&g).panning && g.says.heard[LNV_UI_EVENT_POINTER_DOWN] == downs + 1u);
    zm_up_(&g, LNV_BUTTON_MIDDLE, 130.0f, 100.0f);
    zm_down_(&g, LNV_BUTTON_LEFT, 130.0f, 100.0f);
    zm_frame_(&g, ZM_FRAME);
    memset(g.says.heard, 0, sizeof(g.says.heard));
    zm_wheel_(&g, 130.0f, 100.0f, 0.0f, 1.0f, 0u, 0u);
    (void)zm_settle_(&g);
    ZM_NEAR(zm_state_(&g).zoom_x, 1.44, 1e-9);
    LNV_CHECK(g.says.heard[LNV_UI_EVENT_SCROLL] > 3u);
    ZM_NEAR(g.says.told_zoom, 1.44, 1e-9);
    moves = g.says.heard[LNV_UI_EVENT_POINTER_MOVE];
    zm_move_(&g, 140.0f, 100.0f);
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK(g.says.heard[LNV_UI_EVENT_POINTER_MOVE] == moves + 1u);
    zm_up_(&g, LNV_BUTTON_LEFT, 140.0f, 100.0f);
    zm_frame_(&g, ZM_FRAME);
    /* A ruler is not a part of what is moved. */
    g.says.holds = false;
    g.says.top = 40.0f;
    lnv_node_invalidate_layout(g.ui, g.node);
    zm_frame_(&g, ZM_FRAME);
    zm_down_(&g, LNV_BUTTON_MIDDLE, 100.0f, 20.0f);
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK(!zm_state_(&g).panning);
    zm_up_(&g, LNV_BUTTON_MIDDLE, 100.0f, 20.0f);
    /* Without the flags nothing of it. */
    g.says.c.flags = LNV_ZOOM_X | LNV_ZOOM_Y;
    lnv_node_invalidate_layout(g.ui, g.node);
    (void)zm_settle_(&g);
    z = zm_state_(&g);
    zm_down_(&g, LNV_BUTTON_MIDDLE, 100.0f, 100.0f);
    zm_move_(&g, 150.0f, 100.0f);
    zm_up_(&g, LNV_BUTTON_MIDDLE, 150.0f, 100.0f);
    zm_wheel_(&g, 100.0f, 100.0f, 0.0f, 1.0f, 0u, LNV_MOD_CTRL);
    zm_pinch_(&g, LNV_GESTURE_BEGIN, 100.0f, 100.0f, 1.0f);
    zm_pinch_(&g, LNV_GESTURE_UPDATE, 100.0f, 100.0f, 2.0f);
    zm_pinch_(&g, LNV_GESTURE_END, 100.0f, 100.0f, 1.0f);
    (void)zm_settle_(&g);
    LNV_CHECK(zm_state_(&g).zoom_x == z.zoom_x && zm_state_(&g).x == z.x);
    zm_close_(&g);
}

/* Everything that ends moving with a button: the content stays where it is, the cursor is what it was, and the class hears nothing,
 * neither then nor of what follows. */
static void test_zoom_pan_ends(void)
{
    enum { RELEASE, ESCAPE, BLUR, DISABLE, HIDE, TAKEN, DESTROY, DESTROY_IN_SCROLL, REMOVE, PLAIN, WAYS };
    static ZmRig_ g;
    int way;
    for (way = 0; way < WAYS; ++way) {
        LnvZoomState z;
        LnvNode other;
        const bool gone = way == DESTROY || way == DESTROY_IN_SCROLL;
        LNV_REQUIRE(zm_begin_(&g, 0.0, 0.0, 1000.0, 600.0, LNV_ZOOM_ENDS_FREE));
        other = zm_make_(&g, lnv_ui_root(g.ui), LNV_WIDGET_BUTTON, 40.0f, 30.0f);
        LNV_CHECK_OK(lnv_node_set_enum(g.ui, other, LNV_PROP_H_ALIGN, LNV_PROP_H_ALIGN_END));
        LNV_CHECK_OK(lnv_node_set_enum(g.ui, g.node, LNV_PROP_CURSOR, LNV_CURSOR_CROSSHAIR));
        zm_window_(&g, true);
        zm_frame_(&g, ZM_FRAME);
        zm_move_(&g, 100.0f, 100.0f);
        zm_frame_(&g, ZM_FRAME);
        LNV_CHECK(g.cursor == LNV_CURSOR_CROSSHAIR);
        LNV_CHECK_OK(lnv_node_focus(g.ui, g.node, LNV_FOCUS_PROGRAM));
        zm_down_(&g, LNV_BUTTON_MIDDLE, 100.0f, 100.0f);
        zm_move_(&g, 80.0f, 90.0f);
        zm_frame_(&g, ZM_FRAME);
        LNV_CHECK(g.cursor == LNV_CURSOR_GRABBING && zm_state_(&g).panning);
        z = zm_state_(&g);
        memset(g.says.heard, 0, sizeof(g.says.heard));
        g.moves = g.keys = 0u;
        switch (way) {
        case RELEASE: zm_up_(&g, LNV_BUTTON_MIDDLE, 80.0f, 90.0f); break;
        case ESCAPE:
            zm_key_(&g, LNV_EVENT_KEY_DOWN, LNV_KEY_ESCAPE);
            zm_key_(&g, LNV_EVENT_KEY_UP, LNV_KEY_ESCAPE);
            break;
        case BLUR: zm_window_(&g, false); break;
        case DISABLE: LNV_CHECK_OK(lnv_node_set_bool(g.ui, g.node, LNV_PROP_ENABLED, false)); break;
        case HIDE: LNV_CHECK_OK(lnv_node_set_enum(g.ui, g.node, LNV_PROP_VISIBILITY, LNV_PROP_VISIBILITY_HIDDEN)); break;
        case TAKEN: LNV_CHECK_OK(lnv_node_capture_pointer(g.ui, other, 0u)); break;
        case DESTROY: lnv_node_destroy(g.ui, g.node); break;
        case DESTROY_IN_SCROLL:
            g.says.victim = g.node;
            g.says.destroy = LNV_UI_EVENT_SCROLL;
            zm_move_(&g, 70.0f, 90.0f);
            break;
        case REMOVE: LNV_CHECK_OK(lnv_node_detach(g.ui, g.node)); break;
        case PLAIN: /* it has become a widget that cannot be zoomed */
            g.says.plain = true;
            lnv_node_invalidate_layout(g.ui, g.node);
            zm_frame_(&g, ZM_FRAME);
            break;
        default: break;
        }
        zm_frame_(&g, ZM_FRAME);
        if (!gone) {
            LNV_CHECK(!zm_state_(&g).panning);
            LNV_CHECK(zm_state_(&g).x == z.x && zm_state_(&g).y == z.y);
        }
        if (way == RELEASE || way == ESCAPE || way == PLAIN) LNV_CHECK_EQ_INT(g.cursor, LNV_CURSOR_CROSSHAIR);
        else LNV_CHECK_EQ_INT(g.cursor, LNV_CURSOR_DEFAULT);
        if (way == ESCAPE) LNV_CHECK(g.keys == 0u && g.says.heard[LNV_UI_EVENT_KEY_DOWN] == 0u);
        if (way == DISABLE) LNV_CHECK_OK(lnv_node_set_bool(g.ui, g.node, LNV_PROP_ENABLED, true));
        if (way == HIDE) LNV_CHECK_OK(lnv_node_set_enum(g.ui, g.node, LNV_PROP_VISIBILITY, LNV_PROP_VISIBILITY_VISIBLE));
        if (way == BLUR) zm_window_(&g, true);
        zm_frame_(&g, ZM_FRAME);
        if (way != RELEASE && way != TAKEN) { /* the button is still down */
            zm_move_(&g, 60.0f, 90.0f);
            zm_frame_(&g, ZM_FRAME);
            if (way != BLUR) LNV_CHECK_EQ_U64(g.says.heard[LNV_UI_EVENT_POINTER_MOVE] + g.moves, 0u);
            zm_up_(&g, LNV_BUTTON_MIDDLE, 60.0f, 90.0f);
            zm_frame_(&g, ZM_FRAME);
            if (way != BLUR) LNV_CHECK_EQ_U64(g.says.heard[LNV_UI_EVENT_POINTER_UP], 0u);
        }
        LNV_CHECK_EQ_U64(g.says.heard[LNV_UI_EVENT_POINTER_CANCEL] + g.says.heard[LNV_UI_EVENT_POINTER_DOWN], 0u);
        if (way == TAKEN) {
            zm_move_(&g, 60.0f, 90.0f);
            zm_up_(&g, LNV_BUTTON_MIDDLE, 60.0f, 90.0f);
            zm_frame_(&g, ZM_FRAME);
        }
        if (!gone && way != REMOVE && way != PLAIN) { /* and it can be done again */
            zm_down_(&g, LNV_BUTTON_MIDDLE, 100.0f, 100.0f);
            zm_move_(&g, 95.0f, 100.0f);
            zm_frame_(&g, ZM_FRAME);
            LNV_CHECK(zm_state_(&g).panning);
            ZM_NEAR(zm_state_(&g).x - z.x, 5.0, 1e-9);
            zm_up_(&g, LNV_BUTTON_MIDDLE, 95.0f, 100.0f);
            zm_frame_(&g, ZM_FRAME);
            zm_move_(&g, 90.0f, 100.0f);
            zm_frame_(&g, ZM_FRAME);
            LNV_CHECK(g.says.heard[LNV_UI_EVENT_POINTER_MOVE] > 0u && g.cursor == LNV_CURSOR_CROSSHAIR);
        } else {
            zm_move_(&g, 50.0f, 90.0f);
            zm_frame_(&g, ZM_FRAME);
            LNV_CHECK(gone || way == REMOVE ? g.moves == 1u : g.says.heard[LNV_UI_EVENT_POINTER_MOVE] == 1u);
        }
        (void)zm_settle_(&g);
        if (way == REMOVE) lnv_node_destroy(g.ui, g.node);
        zm_close_(&g);
    }
}

/* Space: for as long as it is held, and only if the widget itself has the focus. It stays a key like any other. */
static void test_zoom_space(void)
{
    static ZmRig_ g;
    LnvNode field;
    double x;
    LNV_REQUIRE(zm_begin_(&g, 0.0, 0.0, 1000.0, 600.0, LNV_ZOOM_ENDS_FREE));
    field = zm_make_(&g, g.node, LNV_WIDGET_TEXT_FIELD, 80.0f, 30.0f);
    g.says.child = field;
    g.says.child_rect = lnv_rect(200.0f, 200.0f, 80.0f, 30.0f);
    zm_window_(&g, true);
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK_OK(lnv_node_focus(g.ui, g.node, LNV_FOCUS_PROGRAM));
    zm_move_(&g, 100.0f, 100.0f);
    zm_key_(&g, LNV_EVENT_KEY_DOWN, LNV_KEY_SPACE);
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK(g.cursor == LNV_CURSOR_GRAB);
    LNV_CHECK_EQ_U64(g.keys, 1u); /* a shortcut of the application still gets it */
    LNV_CHECK_EQ_U64(g.says.heard[LNV_UI_EVENT_KEY_DOWN], 1u);
    zm_move_(&g, 550.0f, 100.0f); /* beside it */
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK(g.cursor == LNV_CURSOR_DEFAULT);
    zm_move_(&g, 100.0f, 100.0f);
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK(g.cursor == LNV_CURSOR_GRAB);
    zm_finger_(&g, LNV_EVENT_POINTER_DOWN, 7u, 150.0f, 100.0f); /* a finger is no button: it scrolls or taps as ever */
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK(!zm_state_(&g).panning);
    zm_finger_(&g, LNV_EVENT_POINTER_UP, 7u, 150.0f, 100.0f);
    zm_move_(&g, 100.0f, 100.0f);
    zm_frame_(&g, ZM_FRAME);
    g.says.heard[LNV_UI_EVENT_POINTER_DOWN] = g.says.heard[LNV_UI_EVENT_POINTER_UP] = 0u;
    zm_down_(&g, LNV_BUTTON_LEFT, 100.0f, 100.0f);
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK(g.cursor == LNV_CURSOR_GRABBING && g.says.heard[LNV_UI_EVENT_POINTER_DOWN] == 0u);
    zm_key_(&g, LNV_EVENT_KEY_UP, LNV_KEY_SPACE); /* first the key: the button still holds it */
    zm_move_(&g, 60.0f, 100.0f);
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK(g.cursor == LNV_CURSOR_GRABBING && zm_state_(&g).x == 40.0);
    zm_up_(&g, LNV_BUTTON_LEFT, 60.0f, 100.0f);
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK(g.cursor == LNV_CURSOR_DEFAULT && g.says.heard[LNV_UI_EVENT_POINTER_UP] == 0u);
    zm_down_(&g, LNV_BUTTON_LEFT, 60.0f, 100.0f);
    zm_up_(&g, LNV_BUTTON_LEFT, 60.0f, 100.0f);
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK_EQ_U64(g.says.heard[LNV_UI_EVENT_POINTER_DOWN], 1u);
    /* Also over what is in it. */
    zm_key_(&g, LNV_EVENT_KEY_DOWN, LNV_KEY_SPACE);
    zm_move_(&g, 200.0f, 215.0f);
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK(g.cursor == LNV_CURSOR_GRAB);
    zm_down_(&g, LNV_BUTTON_LEFT, 200.0f, 215.0f);
    zm_move_(&g, 210.0f, 215.0f);
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK(zm_state_(&g).x == 30.0 && lnv_node_eq(lnv_ui_focused(g.ui), g.node));
    /* Escape ends it, and the key is still down. */
    zm_key_(&g, LNV_EVENT_KEY_DOWN, LNV_KEY_ESCAPE);
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK(!zm_state_(&g).panning && g.cursor == LNV_CURSOR_GRAB);
    zm_up_(&g, LNV_BUTTON_LEFT, 210.0f, 215.0f);
    /* The window has lost the focus: nobody says that the key goes up. */
    zm_window_(&g, false);
    zm_frame_(&g, ZM_FRAME);
    zm_window_(&g, true);
    zm_move_(&g, 100.0f, 100.0f);
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK(g.cursor == LNV_CURSOR_DEFAULT && lnv_node_eq(lnv_ui_focused(g.ui), g.node));
    memset(g.says.heard, 0, sizeof(g.says.heard));
    zm_down_(&g, LNV_BUTTON_LEFT, 100.0f, 100.0f);
    zm_up_(&g, LNV_BUTTON_LEFT, 100.0f, 100.0f);
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK_EQ_U64(g.says.heard[LNV_UI_EVENT_POINTER_DOWN], 1u);
    /* Somebody types a space into the field. */
    LNV_CHECK_OK(lnv_node_focus(g.ui, field, LNV_FOCUS_PROGRAM));
    zm_key_(&g, LNV_EVENT_KEY_DOWN, LNV_KEY_SPACE);
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK(g.cursor == LNV_CURSOR_DEFAULT);
    zm_key_(&g, LNV_EVENT_KEY_UP, LNV_KEY_SPACE);
    /* The focus goes elsewhere while the key is down. */
    LNV_CHECK_OK(lnv_node_focus(g.ui, g.node, LNV_FOCUS_PROGRAM));
    zm_key_(&g, LNV_EVENT_KEY_DOWN, LNV_KEY_SPACE);
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK(g.cursor == LNV_CURSOR_GRAB);
    LNV_CHECK_OK(lnv_node_focus(g.ui, field, LNV_FOCUS_PROGRAM));
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK(g.cursor == LNV_CURSOR_DEFAULT);
    zm_key_(&g, LNV_EVENT_KEY_UP, LNV_KEY_SPACE);
    /* A class that wants the key keeps it. */
    LNV_CHECK_OK(lnv_node_focus(g.ui, g.node, LNV_FOCUS_PROGRAM));
    g.says.handles = LNV_UI_EVENT_KEY_DOWN;
    zm_key_(&g, LNV_EVENT_KEY_DOWN, LNV_KEY_SPACE);
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK(g.cursor == LNV_CURSOR_DEFAULT);
    zm_key_(&g, LNV_EVENT_KEY_UP, LNV_KEY_SPACE);
    g.says.handles = 0u;
    /* The middle button works over the field as well, which keeps the focus. */
    LNV_CHECK_OK(lnv_node_focus(g.ui, field, LNV_FOCUS_PROGRAM));
    x = zm_state_(&g).x;
    zm_down_(&g, LNV_BUTTON_MIDDLE, 200.0f, 215.0f);
    zm_move_(&g, 190.0f, 215.0f);
    zm_up_(&g, LNV_BUTTON_MIDDLE, 190.0f, 215.0f);
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK(zm_state_(&g).x == x + 10.0 && lnv_node_eq(lnv_ui_focused(g.ui), field));
    zm_close_(&g);
}

/* LNV_ZOOM_LEFT_DRAG: a map. A click is a click, and a drag moves it from the first pixel on. */
static void test_zoom_left_drag(void)
{
    static ZmRig_ g;
    LnvZoomState z;
    LNV_REQUIRE(zm_begin_(&g, 0.0, 0.0, 1000.0, 600.0, LNV_ZOOM_ENDS_NONE));
    g.says.c.flags |= LNV_ZOOM_LEFT_DRAG;
    LNV_CHECK_OK(lnv_node_set_enum(g.ui, g.node, LNV_PROP_CURSOR, LNV_CURSOR_GRAB));
    zm_move_(&g, 100.0f, 100.0f);
    zm_frame_(&g, ZM_FRAME);
    zm_move_(&g, 101.0f, 100.0f);
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK(g.cursor == LNV_CURSOR_GRAB);
    zm_down_(&g, LNV_BUTTON_LEFT, 100.0f, 100.0f);
    zm_move_(&g, 101.0f, 101.0f);
    zm_up_(&g, LNV_BUTTON_LEFT, 101.0f, 101.0f);
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK(g.clicks == 1u && g.presses == 1u && zm_state_(&g).x == 0.0 && g.cancels == 0u);
    zm_down_(&g, LNV_BUTTON_LEFT, 100.0f, 100.0f);
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK(!zm_state_(&g).panning);
    zm_move_(&g, 80.0f, 130.0f);
    zm_frame_(&g, ZM_FRAME);
    z = zm_state_(&g);
    LNV_CHECK(z.panning && z.x == 20.0 && z.y == -30.0 && g.cursor == LNV_CURSOR_GRABBING);
    LNV_CHECK_EQ_U64(g.cancels, 1u); /* who has heard of the press hears that it was none */
    LNV_CHECK(g.says.heard[LNV_UI_EVENT_DRAG_START] == 1u && g.says.heard[LNV_UI_EVENT_DRAG_END] == 1u); /* it was asked first */
    zm_up_(&g, LNV_BUTTON_LEFT, 80.0f, 130.0f);
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK(g.clicks == 1u && g.cursor == LNV_CURSOR_GRAB && !zm_state_(&g).panning);
    LNV_CHECK((lnv_ui_get_node_(g.ui, g.node)->states & LNV_STATE_PRESSED) == 0u);
    /* The class wants the press: it is its own. */
    g.says.holds = true;
    zm_down_(&g, LNV_BUTTON_LEFT, 100.0f, 100.0f);
    zm_move_(&g, 50.0f, 100.0f);
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK(!zm_state_(&g).panning && zm_state_(&g).x == 20.0 && g.says.heard[LNV_UI_EVENT_DRAG_START] == 2u);
    zm_up_(&g, LNV_BUTTON_LEFT, 50.0f, 100.0f);
    zm_frame_(&g, ZM_FRAME);
    g.says.holds = false;
    /* The other button in between: it was not a drag. */
    zm_down_(&g, LNV_BUTTON_LEFT, 100.0f, 100.0f);
    zm_down_(&g, LNV_BUTTON_RIGHT, 100.0f, 100.0f);
    zm_move_(&g, 50.0f, 100.0f);
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK(!zm_state_(&g).panning && zm_state_(&g).x == 20.0);
    zm_up_(&g, LNV_BUTTON_RIGHT, 50.0f, 100.0f);
    zm_up_(&g, LNV_BUTTON_LEFT, 50.0f, 100.0f);
    zm_frame_(&g, ZM_FRAME);
    /* Beside the view, where the class has a ruler: that does not hold the content. */
    g.says.left = 60.0f;
    lnv_node_invalidate_layout(g.ui, g.node);
    zm_frame_(&g, ZM_FRAME);
    zm_down_(&g, LNV_BUTTON_LEFT, 30.0f, 100.0f);
    zm_move_(&g, 10.0f, 100.0f);
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK(!zm_state_(&g).panning && zm_state_(&g).x == 20.0);
    zm_up_(&g, LNV_BUTTON_LEFT, 10.0f, 100.0f);
    g.says.left = 0.0f;
    lnv_node_invalidate_layout(g.ui, g.node);
    zm_frame_(&g, ZM_FRAME);
    /* It was a long press, and somebody has opened a menu for that. */
    g.says.handles = LNV_UI_EVENT_LONG_PRESS;
    g.kind = LNV_POINTER_PEN;
    zm_down_(&g, LNV_BUTTON_LEFT, 100.0f, 100.0f);
    zm_frame_(&g, ZM_FRAME);
    zm_frame_(&g, 1000 * ZM_MS);
    LNV_CHECK_EQ_U64(g.says.heard[LNV_UI_EVENT_LONG_PRESS], 1u);
    zm_move_(&g, 50.0f, 100.0f);
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK(!zm_state_(&g).panning && zm_state_(&g).x == 20.0);
    zm_up_(&g, LNV_BUTTON_LEFT, 50.0f, 100.0f);
    zm_frame_(&g, ZM_FRAME);
    g.says.handles = 0u;
    g.kind = LNV_POINTER_MOUSE;
    /* The application has given the pointer to another node. */
    zm_down_(&g, LNV_BUTTON_LEFT, 100.0f, 100.0f);
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK_OK(lnv_node_capture_pointer(g.ui, lnv_ui_root(g.ui), 0u));
    zm_move_(&g, 50.0f, 100.0f);
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK(!zm_state_(&g).panning && zm_state_(&g).x == 20.0);
    zm_up_(&g, LNV_BUTTON_LEFT, 50.0f, 100.0f);
    zm_frame_(&g, ZM_FRAME);
    /* A handler that hears of the end of the press destroys it. */
    g.says.victim = g.node;
    g.says.destroy = LNV_UI_EVENT_POINTER_CANCEL;
    zm_down_(&g, LNV_BUTTON_LEFT, 100.0f, 100.0f);
    zm_move_(&g, 50.0f, 100.0f);
    zm_move_(&g, 40.0f, 100.0f);
    zm_up_(&g, LNV_BUTTON_LEFT, 40.0f, 100.0f);
    zm_frame_(&g, ZM_FRAME);
    (void)zm_settle_(&g);
    LNV_CHECK(lnv_ui_get_node_(g.ui, g.node) == NULL);
    zm_close_(&g);
}

/* On the screen: one finger moves it both ways at once and lets it glide, two zoom it. */
static void test_zoom_fingers(void)
{
    static ZmRig_ g;
    LnvZoomState z, now;
    ZmPoint_ p;
    int i, which;
    for (which = 0; which < 2; ++which) { /* also a class that has no `event` */
        LNV_REQUIRE(zm_begin_(&g, 0.0, 0.0, 2000.0, 1500.0, LNV_ZOOM_ENDS_FREE));
        if (which == 1) {
            lnv_node_destroy(g.ui, g.node);
            g.node = zm_make_(&g, lnv_ui_root(g.ui), g.quiet, 400.0f, 300.0f);
        }
        zm_frame_(&g, ZM_FRAME);
        LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, 700.0, 600.0, false));
        zm_frame_(&g, ZM_FRAME);
        zm_finger_(&g, LNV_EVENT_POINTER_DOWN, 7u, 200.0f, 150.0f);
        zm_frame_(&g, ZM_FRAME);
        for (i = 1; i <= 10; ++i) {
            zm_finger_(&g, LNV_EVENT_POINTER_MOVE, 7u, 200.0f - (float)i * 9.0f, 150.0f - (float)i * 6.0f);
            zm_frame_(&g, ZM_FRAME);
        }
        z = zm_state_(&g);
        LNV_CHECK(z.x > 770.0 && z.x <= 790.0 && z.y > 645.0 && z.y <= 660.0);
        ZM_NEAR((z.x - 700.0) / (z.y - 600.0), 1.5, 0.1);
        zm_finger_(&g, LNV_EVENT_POINTER_UP, 7u, 110.0f, 90.0f);
        zm_frame_(&g, ZM_FRAME);
        (void)zm_settle_(&g);
        now = zm_state_(&g);
        LNV_CHECK(now.x > z.x + 50.0 && now.y > z.y + 30.0); /* in the same direction */
        ZM_NEAR((now.x - z.x) / (now.y - z.y), 1.5, 0.15);
        /* Two fingers: what is between them stays there. */
        zm_finger_(&g, LNV_EVENT_POINTER_DOWN, 7u, 150.0f, 150.0f);
        zm_finger_(&g, LNV_EVENT_POINTER_DOWN, 8u, 250.0f, 150.0f);
        zm_frame_(&g, ZM_FRAME);
        zm_finger_(&g, LNV_EVENT_POINTER_MOVE, 7u, 130.0f, 150.0f);
        zm_finger_(&g, LNV_EVENT_POINTER_MOVE, 8u, 270.0f, 150.0f);
        zm_frame_(&g, ZM_FRAME); /* it begins here: nothing jumps by what it took to be sure */
        z = zm_state_(&g);
        LNV_CHECK(z.moving);
        p = zm_under_(&g, 200.0f, 150.0f);
        for (i = 1; i <= 10; ++i) {
            const float at = 200.0f + (float)i * 3.0f;
            zm_finger_(&g, LNV_EVENT_POINTER_MOVE, 7u, at - 70.0f - (float)i * 7.0f, 150.0f + (float)i);
            zm_finger_(&g, LNV_EVENT_POINTER_MOVE, 8u, at + 70.0f + (float)i * 7.0f, 150.0f + (float)i);
            zm_frame_(&g, ZM_FRAME);
            LNV_CHECK(zm_off_(&g, p, at, 150.0f + (float)i) <= 0.5 + 1e-3);
        }
        now = zm_state_(&g);
        ZM_NEAR(now.zoom_x / z.zoom_x, 2.0, 1e-4);
        LNV_CHECK(now.zoom_x == now.zoom_y);
        zm_finger_(&g, LNV_EVENT_POINTER_UP, 8u, 370.0f, 160.0f);
        zm_finger_(&g, LNV_EVENT_POINTER_MOVE, 7u, 0.0f, 0.0f); /* the one that is left does nothing any more */
        zm_frame_(&g, ZM_FRAME);
        zm_finger_(&g, LNV_EVENT_POINTER_UP, 7u, 0.0f, 0.0f);
        (void)zm_settle_(&g);
        LNV_CHECK(!zm_state_(&g).moving && zm_state_(&g).zoom_x == now.zoom_x);
        LNV_CHECK(zm_off_(&g, p, 230.0f, 160.0f) <= 0.5 + 1e-3);
        zm_close_(&g);
    }
    /* All of it is in view: a finger scrolls what is around it, or nothing. */
    LNV_REQUIRE(zm_begin_(&g, 0.0, 0.0, 200.0, 100.0, LNV_ZOOM_ENDS_HARD));
    zm_frame_(&g, ZM_FRAME);
    zm_finger_(&g, LNV_EVENT_POINTER_DOWN, 7u, 100.0f, 100.0f);
    zm_finger_(&g, LNV_EVENT_POINTER_MOVE, 7u, 50.0f, 50.0f);
    zm_frame_(&g, ZM_FRAME);
    zm_finger_(&g, LNV_EVENT_POINTER_UP, 7u, 50.0f, 50.0f);
    (void)zm_settle_(&g);
    LNV_CHECK(zm_state_(&g).x == 0.0 && zm_state_(&g).y == 0.0);
    zm_close_(&g);
}

/* The three commands. */
static void test_zoom_commands(void)
{
    static ZmRig_ g;
    LnvZoomState z;
    ZmPoint_ p;
    LNV_REQUIRE(zm_begin_(&g, 0.0, 0.0, 2000.0, 1500.0, LNV_ZOOM_ENDS_NONE));
    zm_frame_(&g, ZM_FRAME);
    p = zm_under_(&g, 200.0f, 150.0f);
    LNV_CHECK_OK(lnv_scroll_area_zoom_by(g.ui, g.node, lnv_vec2(NAN, NAN), 2.0, 2.0, false));
    z = zm_state_(&g); /* at once: nobody has to wait for a frame */
    LNV_CHECK(z.zoom_x == 2.0 && z.zoom_y == 2.0 && !z.moving);
    LNV_CHECK(zm_off_(&g, p, 200.0f, 150.0f) <= 0.5);
    LNV_CHECK_OK(lnv_scroll_area_zoom_by(g.ui, g.node, lnv_vec2(0.0f, 0.0f), 1.5, 1.0, false)); /* one axis */
    LNV_CHECK(zm_state_(&g).zoom_x == 3.0 && zm_state_(&g).zoom_y == 2.0 && zm_state_(&g).y == z.y);
    LNV_CHECK_OK(lnv_scroll_area_zoom_by(g.ui, g.node, lnv_vec2(0.0f, 0.0f), 100.0, 100.0, false)); /* both stop with the first one */
    ZM_NEAR(zm_state_(&g).zoom_x, 10.0, 1e-12);
    ZM_NEAR(zm_state_(&g).zoom_y, 20.0 / 3.0, 1e-12);
    LNV_CHECK_OK(lnv_scroll_area_zoom_by(g.ui, g.node, lnv_vec2(0.0f, 0.0f), 1.0, 100.0, false));
    ZM_NEAR(zm_state_(&g).zoom_y, 10.0, 1e-12);
    g.says.heard[LNV_UI_EVENT_SCROLL] = 0u;
    LNV_CHECK_OK(lnv_scroll_area_zoom_by(g.ui, g.node, lnv_vec2(33.0f, 0.0f), 1.2, 1.2, true)); /* it is at the end */
    LNV_CHECK(!zm_state_(&g).moving && g.says.heard[LNV_UI_EVENT_SCROLL] == 0u);
    zm_frame_(&g, 500 * ZM_MS);
    LNV_CHECK_OK(lnv_scroll_area_zoom_to(g.ui, g.node, 123.0, 456.0, 4.0, NAN, false));
    z = zm_state_(&g);
    LNV_CHECK(z.zoom_x == 4.0 && z.zoom_y == 10.0);
    p.x = 123.0;
    p.y = 456.0;
    LNV_CHECK(zm_off_(&g, p, 200.0f, 150.0f) <= 0.5);
    zm_frame_(&g, 500 * ZM_MS);
    LNV_CHECK_OK(lnv_scroll_area_zoom_to(g.ui, g.node, NAN, NAN, 1000.0, 0.0001, false)); /* the same point, and the limits */
    LNV_CHECK(zm_state_(&g).zoom_x == 10.0 && zm_state_(&g).zoom_y == 0.1);
    LNV_CHECK(zm_off_(&g, p, 200.0f, 150.0f) <= 1.0);
    /* All of it: 24 DIP on each side, and not larger than fit_zoom. */
    zm_frame_(&g, 500 * ZM_MS);
    LNV_CHECK_OK(lnv_scroll_area_zoom_to(g.ui, g.node, NAN, NAN, 1.0, 1.0, false));
    zm_frame_(&g, 500 * ZM_MS);
    LNV_CHECK_OK(lnv_scroll_area_zoom_to_show(g.ui, g.node, NAN, NAN, NAN, NAN, false));
    z = zm_state_(&g);
    ZM_NEAR(z.zoom_x, 252.0 / 1500.0, 1e-12);
    p.x = 1000.0;
    p.y = 750.0;
    LNV_CHECK(z.zoom_x == z.zoom_y && zm_off_(&g, p, 200.0f, 150.0f) <= 0.5);
    zm_frame_(&g, 500 * ZM_MS);
    LNV_CHECK_OK(lnv_scroll_area_zoom_to_show(g.ui, g.node, 990.0, 740.0, 20.0, 20.0, false));
    ZM_NEAR(zm_state_(&g).zoom_x, 1.0, 1e-12);
    LNV_CHECK(zm_off_(&g, p, 200.0f, 150.0f) <= 0.5);
    zm_frame_(&g, 500 * ZM_MS);
    g.says.c.fit_zoom = 4.0;
    lnv_node_invalidate_layout(g.ui, g.node);
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK_OK(lnv_scroll_area_zoom_to_show(g.ui, g.node, 990.0, 740.0, 0.0, 0.0, true)); /* a point */
    LNV_CHECK(zm_state_(&g).moving && zm_state_(&g).zoom_x < 1.001);
    (void)zm_settle_(&g);
    ZM_NEAR(zm_state_(&g).zoom_x, 4.0, 1e-12);
    p.x = 990.0;
    p.y = 740.0;
    LNV_CHECK(zm_off_(&g, p, 200.0f, 150.0f) <= 0.5);
    zm_close_(&g);
}

/* Before there is a layout they are kept. */
static void test_zoom_before_the_first_layout(void)
{
    static ZmRig_ g;
    LnvZoomState z;
    ZmPoint_ p = {300.0, 200.0};
    int i;
    for (i = 0; i < 6; ++i) {
        LNV_REQUIRE(zm_begin_(&g, 0.0, 0.0, 2000.0, 1500.0, LNV_ZOOM_ENDS_FREE));
        if (i != 5) g.says.c.flags |= LNV_ZOOM_STICK_FIT;
        if (i == 0) LNV_CHECK_OK(lnv_scroll_area_zoom_to(g.ui, g.node, 300.0, 200.0, 3.0, 3.0, true));
        if (i == 1) LNV_CHECK_OK(lnv_scroll_area_zoom_to_show(g.ui, g.node, 100.0, 100.0, 400.0, 200.0, true));
        if (i == 2) LNV_CHECK_OK(lnv_scroll_area_zoom_by(g.ui, g.node, lnv_vec2(NAN, NAN), 2.0, 2.0, true));
        if (i == 3) {
            LNV_CHECK_OK(lnv_scroll_area_zoom_to_show(g.ui, g.node, NAN, NAN, NAN, NAN, true));
            LNV_CHECK_OK(lnv_scroll_area_zoom_to(g.ui, g.node, 300.0, 200.0, NAN, NAN, true)); /* the last one counts */
            LNV_CHECK_OK(lnv_scroll_area_zoom_by(g.ui, g.node, lnv_vec2(NAN, NAN), 1e9, 1e9, true));
        }
        if (i == 4) LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, 40.0, 30.0, true));
        z = zm_state_(&g);
        LNV_CHECK(z.x == 0.0 && z.view.w == 0.0f && z.to_view.m[0] == 1.0f);
        zm_frame_(&g, ZM_FRAME);
        z = zm_state_(&g);
        LNV_CHECK(!z.moving);
        switch (i) {
        case 0: LNV_CHECK(z.zoom_x == 3.0 && zm_off_(&g, p, 200.0f, 150.0f) <= 0.5); break;
        case 1: ZM_NEAR(z.zoom_x, 352.0 / 400.0, 1e-12); LNV_CHECK(zm_off_(&g, p, 200.0f, 150.0f) <= 0.5); break;
        case 2: LNV_CHECK(z.zoom_x == 2.0 && z.x == 0.0); break;
        case 3: LNV_CHECK(z.zoom_x == 10.0 && zm_off_(&g, p, 200.0f, 150.0f) <= 0.5); break;
        case 4: LNV_CHECK(z.zoom_x == 1.0 && z.x == 40.0 && z.y == 30.0); break;
        default: LNV_CHECK(z.zoom_x == 1.0 && z.x == 0.0 && z.y == 0.0); break;
        }
        lnv_node_invalidate_layout(g.ui, g.node);
        zm_frame_(&g, ZM_FRAME);
        LNV_CHECK(zm_state_(&g).x == z.x && zm_state_(&g).zoom_x == z.zoom_x); /* and only once */
        zm_close_(&g);
    }
}

/* LNV_ZOOM_STICK_FIT: all of it is in view until somebody wants something else. */
static void test_zoom_stick_fit(void)
{
    static ZmRig_ g;
    LnvZoomState z;
    int bar;
    for (bar = 0; bar < 2; ++bar) {
        LNV_REQUIRE(zm_begin_(&g, -100.0, 0.0, 2000.0, 1000.0, bar == 0 ? LNV_ZOOM_ENDS_FREE : LNV_ZOOM_ENDS_HARD));
        g.says.c.flags |= LNV_ZOOM_STICK_FIT | LNV_ZOOM_WHEEL;
        LNV_CHECK_OK(lnv_node_set_enum(g.ui, g.node, LNV_PROP_SCROLL_BAR_VISIBILITY, LNV_PROP_SCROLL_BAR_VISIBILITY_AUTO));
        LNV_CHECK_OK(lnv_node_set_enum(g.ui, g.node, LNV_PROP_SCROLL_BAR_STYLE, LNV_PROP_SCROLL_BAR_STYLE_CLASSIC));
        zm_frame_(&g, ZM_FRAME);
        z = zm_state_(&g);
        LNV_CHECK(bar == 0 ? z.view.w < 400.0f : z.view.w == 400.0f); /* what fits needs no bar, unless it can be moved away */
        ZM_NEAR(z.zoom_x, ((double)z.view.w - 48.0) / 2000.0, 1e-12);
        LNV_CHECK(g.says.heard[LNV_UI_EVENT_SCROLL] == 0u && lnv_ui_needs_frame(g.ui, NULL));
        zm_frame_(&g, ZM_FRAME); /* and this is said in the next frame */
        LNV_CHECK(g.says.heard[LNV_UI_EVENT_SCROLL] == 1u && g.says.told_zoom == z.zoom_x);
        (void)zm_settle_(&g);
        LNV_CHECK_EQ_U64(g.says.heard[LNV_UI_EVENT_SCROLL], 1u);
        zm_place_(&g, g.node, 500.0f, 350.0f);
        zm_frame_(&g, ZM_FRAME);
        z = zm_state_(&g);
        ZM_NEAR(z.zoom_x, ((double)z.view.w - 48.0) / 2000.0, 1e-12);
        g.says.c.width = 3000.0;
        lnv_node_invalidate_layout(g.ui, g.node);
        zm_frame_(&g, ZM_FRAME);
        ZM_NEAR(zm_state_(&g).zoom_x, ((double)z.view.w - 48.0) / 3000.0, 1e-12);
        /* The class pulls a part of it out: what is under the pointer must not run away from it. */
        g.says.holds = g.says.pulls = true;
        zm_down_(&g, LNV_BUTTON_LEFT, 300.0f, 100.0f);
        zm_move_(&g, 490.0f - (bar == 0 ? lnv_scroll_area_bar_width(g.ui, g.node) : 0.0f), 100.0f);
        zm_frame_(&g, ZM_FRAME);
        z = zm_state_(&g);
        LNV_CHECK(g.says.c.width > 3050.0);
        zm_frame_(&g, ZM_FRAME);
        zm_move_(&g, 489.0f - (bar == 0 ? lnv_scroll_area_bar_width(g.ui, g.node) : 0.0f), 100.0f);
        zm_frame_(&g, ZM_FRAME);
        LNV_CHECK(zm_state_(&g).zoom_x == z.zoom_x && zm_state_(&g).x == z.x && g.says.c.width < 4000.0);
        zm_up_(&g, LNV_BUTTON_LEFT, 489.0f, 100.0f);
        (void)zm_settle_(&g);
        LNV_CHECK(zm_state_(&g).zoom_x == z.zoom_x);
        g.says.holds = g.says.pulls = false;
        /* Showing all of it begins that again, also on the way there. */
        LNV_CHECK_OK(lnv_scroll_area_zoom_to_show(g.ui, g.node, NAN, NAN, NAN, NAN, true));
        LNV_CHECK(zm_state_(&g).moving);
        (void)zm_settle_(&g);
        z = zm_state_(&g);
        ZM_NEAR(z.zoom_x, ((double)z.view.w - 48.0) / g.says.c.width, 1e-9);
        zm_place_(&g, g.node, 400.0f, 300.0f);
        zm_frame_(&g, ZM_FRAME);
        z = zm_state_(&g);
        ZM_NEAR(z.zoom_x, ((double)z.view.w - 48.0) / g.says.c.width, 1e-9);
        (void)zm_settle_(&g);
        /* The wheel ends it, and so does scrolling. */
        if (bar == 0) zm_wheel_(&g, 100.0f, 100.0f, 30.0f, 0.0f, LNV_WHEEL_PRECISE, 0u);
        else zm_wheel_(&g, 100.0f, 100.0f, 0.0f, 1.0f, 0u, 0u);
        (void)zm_settle_(&g);
        z = zm_state_(&g);
        zm_place_(&g, g.node, 380.0f, 350.0f);
        (void)zm_settle_(&g);
        LNV_CHECK(zm_state_(&g).zoom_x == z.zoom_x && zm_state_(&g).x == z.x);
        zm_close_(&g);
    }
}

/* What a handler hears, and that changes in `arrange` are told in the next frame. */
static void test_zoom_says_so(void)
{
    static ZmRig_ g;
    LnvZoomState z;
    LNV_REQUIRE(zm_begin_(&g, 0.0, 0.0, 2000.0, 1500.0, LNV_ZOOM_ENDS_HARD));
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK_EQ_INT(zm_settle_(&g), 0);
    LNV_CHECK_EQ_U64(g.says.heard[LNV_UI_EVENT_SCROLL], 0u); /* it is where it was, at the size that it had */
    LNV_CHECK_OK(lnv_scroll_area_zoom_to(g.ui, g.node, 1000.0, 700.0, 4.0, 4.0, false));
    z = zm_state_(&g);
    LNV_CHECK(g.says.heard[LNV_UI_EVENT_SCROLL] == 1u && g.says.told_zoom == 4.0 && g.says.told_x == z.x);
    LNV_CHECK((double)g.says.last.offset.x == 3800.0 && (double)g.says.last.delta.x == 3800.0);
    /* The limits are others now. */
    g.says.c.max_zoom = 2.0;
    lnv_node_invalidate_layout(g.ui, g.node);
    zm_frame_(&g, ZM_FRAME);
    z = zm_state_(&g);
    LNV_CHECK(z.zoom_x == 2.0 && z.x == 900.0 && z.y == 625.0); /* around the middle */
    LNV_CHECK(g.says.heard[LNV_UI_EVENT_SCROLL] == 1u && lnv_ui_needs_frame(g.ui, NULL));
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK(g.says.heard[LNV_UI_EVENT_SCROLL] == 2u && g.says.told_zoom == 2.0);
    LNV_CHECK(!lnv_ui_needs_frame(g.ui, NULL));
    /* There is less of it: it has to move. */
    g.says.c.width = 1000.0;
    lnv_node_invalidate_layout(g.ui, g.node);
    (void)zm_settle_(&g);
    LNV_CHECK(g.says.heard[LNV_UI_EVENT_SCROLL] == 3u && zm_state_(&g).x == 800.0);
    ZM_NEAR((double)g.says.sum.x, 1600.0, 1e-3); /* what has been said is where it is */
    ZM_NEAR((double)g.says.sum.y, 1250.0, 1e-3);
    /* A handler that scrolls in its turn, in the middle of a zoom: that ends there. */
    g.says.counters = true;
    LNV_CHECK_OK(lnv_scroll_area_zoom_to(g.ui, g.node, NAN, NAN, 1.0, 1.0, true));
    (void)zm_settle_(&g);
    LNV_CHECK(zm_scroll_(&g).pos_x == 7.0 && zm_scroll_(&g).pos_y == 9.0 && zm_state_(&g).zoom_x > 1.5);
    zm_close_(&g);
}

/* The end of a zoom cannot be seen: it gets slower and slower, and then it is on whole pixels without a jump. */
static void test_zoom_comes_to_rest(void)
{
    static ZmRig_ g;
    static const float scales[] = {1.0f, 1.5f};
    uint32_t i;
    for (i = 0u; i < 24u; ++i) {
        const float x = 37.0f + (float)i * 13.7f, y = 21.0f + (float)i * 9.1f;
        const ZmPoint_ far = {613.0, 402.0};
        LnvVec2 last = {0.0f, 0.0f};
        double before = 1e9, end = 1e9;
        int k;
        bool resting = false;
        LNV_REQUIRE(zm_begin_(&g, 0.0, 0.0, 2000.0, 1500.0, i % 3u == 0u ? LNV_ZOOM_ENDS_HARD : LNV_ZOOM_ENDS_FREE));
        g.scale = scales[i % 2u];
        zm_frame_(&g, ZM_FRAME);
        LNV_CHECK_OK(lnv_scroll_area_zoom_to(g.ui, g.node, 600.3, 400.7, 1.0, 1.0, false));
        zm_frame_(&g, 500 * ZM_MS);
        if (i % 4u == 3u) { /* two fingers that are lifted */
            zm_pinch_(&g, LNV_GESTURE_BEGIN, x, y, 1.0f);
            zm_pinch_(&g, LNV_GESTURE_UPDATE, x + 0.3f, y, 1.17f);
            zm_frame_(&g, 8 * ZM_MS);
            zm_pinch_(&g, LNV_GESTURE_END, x + 0.3f, y, 1.0f);
        } else {
            zm_wheel_(&g, x, y, 0.0f, i % 2u == 0u ? 1.0f : -1.0f, 0u, LNV_MOD_CTRL);
        }
        for (k = 0; k < 80; ++k) {
            LnvZoomState z;
            LnvVec2 at;
            double moved;
            zm_frame_(&g, 8 * ZM_MS);
            z = zm_state_(&g);
            at = lnv_zoom_to_view(&z, far.x, far.y);
            moved = fmax(fabs((double)(at.x - last.x)), fabs((double)(at.y - last.y))) * (double)g.scale;
            if (k > 8) LNV_CHECK(moved <= before + 0.05); /* slower and slower */
            if (k > 0 && !z.moving && !resting) end = moved;
            resting = !z.moving;
            before = moved;
            last = at;
        }
        LNV_CHECK(resting && end <= 0.08); /* pixels, in the frame in which it comes to rest */
        { /* on a whole pixel */
            const LnvZoomState z = zm_state_(&g);
            const double at = z.x * z.zoom_x * (double)g.scale;
            ZM_NEAR(at, floor(at + 0.5), 1e-6);
        }
        zm_close_(&g);
    }
    /* A little in each frame, as with a slider: nothing trembles, although it is done at once. */
    LNV_REQUIRE(zm_begin_(&g, 0.0, 0.0, 2000.0, 1500.0, LNV_ZOOM_ENDS_FREE));
    zm_frame_(&g, ZM_FRAME);
    {
        const ZmPoint_ p = zm_under_(&g, 200.0f, 150.0f);
        double was = 0.0;
        for (i = 0u; i < 60u; ++i) {
            LnvZoomState z;
            double off;
            LNV_CHECK_OK(lnv_scroll_area_zoom_by(g.ui, g.node, lnv_vec2(200.0f, 150.0f), 1.013, 1.013, false));
            zm_frame_(&g, ZM_FRAME);
            z = zm_state_(&g);
            off = (p.x - z.x) * z.zoom_x - 200.0;
            LNV_CHECK(fabs(off) <= 0.5 + 1e-6);
            if (i > 1u) LNV_CHECK(fabs(off - was) < 0.2); /* on whole pixels it would be up to 1 */
            was = off;
        }
        (void)zm_settle_(&g);
        LNV_CHECK(zm_off_(&g, p, 200.0f, 150.0f) <= 0.5 + 1e-6);
    }
    zm_close_(&g);
}

/* What the rest of the UI hears of a zoom: the bars are seen, and a screen reader is told once that others are in view, at the end. */
typedef struct ZmTold_ {
    LnvNode node;
    uint32_t structure;
} ZmTold_;

static void zm_observe_(LnvUi *ui, const LnvSemanticEvent *events, uint32_t count, void *user)
{
    ZmTold_ *t = (ZmTold_ *)user;
    uint32_t i;
    LNV_UNUSED(ui);
    for (i = 0u; i < count; ++i) {
        if (events[i].id.node.id == t->node.id && events[i].kind == LNV_SEM_EVENT_STRUCTURE_CHANGED) t->structure++;
    }
}

static uint32_t zm_parts_(const LnvWidgetSelf *self, uint32_t *out_ids, uint32_t max)
{
    LNV_UNUSED(self);
    if (max > 0u) out_ids[0] = 1u;
    return 1u;
}

static void test_zoom_is_heard(void)
{
    static ZmRig_ g;
    LnvWidgetCallbacks cb = lnv_widget_callbacks_init();
    LnvWidgetClassDesc d = lnv_widget_class_desc_default();
    LnvWidgetClassId parts = 0u;
    ZmTold_ told;
    int i;
    LNV_REQUIRE(zm_open_(&g));
    g.says.c.width = 2000.0;
    g.says.c.height = 1500.0;
    g.says.c.ends_x = g.says.c.ends_y = LNV_ZOOM_ENDS_FREE;
    cb.semantic_virtual_children = zm_parts_;
    d.name = "ZmParts";
    d.base = "ZmArea";
    d.callbacks = &cb;
    LNV_CHECK_OK(lnv_ui_register_widget(g.ui, &d, &parts));
    g.node = zm_make_(&g, lnv_ui_root(g.ui), parts, 400.0f, 300.0f);
    LNV_CHECK_OK(lnv_node_set_enum(g.ui, g.node, LNV_PROP_SCROLL_BAR_VISIBILITY, LNV_PROP_SCROLL_BAR_VISIBILITY_AUTO));
    LNV_CHECK_OK(lnv_node_set_enum(g.ui, g.node, LNV_PROP_SCROLL_BAR_STYLE, LNV_PROP_SCROLL_BAR_STYLE_OVERLAY));
    zm_frame_(&g, ZM_FRAME);
    zm_frame_(&g, 3000 * ZM_MS); /* and the bars go away */
    (void)zm_settle_(&g);
    LNV_CHECK_EQ_U64(g.ui->bar_fades.count, 0u);
    memset(&told, 0, sizeof(told));
    told.node = g.node;
    LNV_CHECK_OK(lnv_ui_set_semantic_observer(g.ui, zm_observe_, &told));
    zm_frame_(&g, ZM_FRAME);
    told.structure = 0u;
    zm_wheel_(&g, 200.0f, 150.0f, 0.0f, 1.0f, 0u, LNV_MOD_CTRL);
    for (i = 0; i < 5; ++i) zm_frame_(&g, ZM_FRAME);
    LNV_CHECK(zm_state_(&g).moving);
    LNV_CHECK_EQ_U64(told.structure, 0u);
    LNV_CHECK_EQ_U64(g.ui->bar_fades.count, 1u);
    (void)zm_settle_(&g);
    LNV_CHECK_EQ_U64(told.structure, 1u);
    zm_down_(&g, LNV_BUTTON_MIDDLE, 200.0f, 150.0f);
    for (i = 1; i < 5; ++i) {
        zm_move_(&g, 200.0f + 10.0f * (float)i, 150.0f);
        zm_frame_(&g, ZM_FRAME);
    }
    LNV_CHECK_EQ_U64(told.structure, 1u);
    zm_up_(&g, LNV_BUTTON_MIDDLE, 240.0f, 150.0f);
    (void)zm_settle_(&g);
    LNV_CHECK_EQ_U64(told.structure, 2u);
    LNV_CHECK_OK(lnv_ui_set_semantic_observer(g.ui, NULL, NULL));
    zm_close_(&g);
}

/* Position and zoom go along one straight line to where it ends, also if an end of the content is in the way of what was asked for. */
static void test_zoom_straight(void)
{
    static ZmRig_ g;
    LnvZoomState z;
    double from, goal;
    int i, waits, seen;
    for (waits = 0; waits < 2; ++waits) {
        LNV_REQUIRE(zm_begin_(&g, 0.0, 0.0, 2000.0, 1500.0, LNV_ZOOM_ENDS_HARD));
        zm_frame_(&g, ZM_FRAME);
        LNV_CHECK_OK(lnv_scroll_area_zoom_to(g.ui, g.node, 1000.0, 700.0, 1.0, 1.0, false));
        zm_frame_(&g, 500 * ZM_MS);
        from = zm_scroll_(&g).pos_x;
        goal = 2000.0 * 3.0 - 400.0;
        if (waits != 0) lnv_node_invalidate_layout(g.ui, g.node); /* the next layout begins it */
        LNV_CHECK_OK(lnv_scroll_area_zoom_to(g.ui, g.node, 2000.0, 700.0, 3.0, 3.0, true));
        for (i = 0, seen = 0; i < 60; ++i) {
            double part;
            zm_frame_(&g, 8 * ZM_MS);
            z = zm_state_(&g);
            part = (z.zoom_x - 1.0) / 2.0;
            if (part <= 0.02 || part >= 0.98) continue;
            ZM_NEAR(zm_scroll_(&g).pos_x, from + (goal - from) * part, 1e-6);
            seen++;
        }
        LNV_CHECK(seen > 5);
        (void)zm_settle_(&g);
        ZM_NEAR(zm_scroll_(&g).pos_x, goal, 1e-9);
        zm_close_(&g);
    }
}

/* The application has another document, and wants to see all of it, or a part, before the class has said what there is now. */
static void test_zoom_other_content(void)
{
    static ZmRig_ g;
    static const double other[4] = {10000.0, -7000.0, 3000.0, 1500.0};
    LnvZoomState z;
    ZmPoint_ middle = {11500.0, -6250.0}, part = {12900.0, -5600.0};
    double fit, before;
    int i;
    for (i = 0; i < 10; ++i) {
        const bool animate = i == 4 || i == 5;
        LNV_REQUIRE(zm_begin_(&g, 0.0, 0.0, 1000.0, 500.0, i == 3 ? LNV_ZOOM_ENDS_HARD : LNV_ZOOM_ENDS_FREE));
        zm_frame_(&g, ZM_FRAME);
        (void)zm_settle_(&g);
        g.says.heard[LNV_UI_EVENT_SCROLL] = 0u;
        before = zm_state_(&g).zoom_x;
        g.says.c.x = other[0];
        g.says.c.y = other[1];
        g.says.c.width = other[2];
        g.says.c.height = other[3];
        fit = 352.0 / other[2];
        lnv_node_invalidate_layout(g.ui, g.node);
        if (i == 5) LNV_CHECK_OK(lnv_node_set_bool(g.ui, g.node, LNV_PROP_SMOOTH_SCROLL, false));
        if (i == 6) LNV_CHECK_OK(lnv_scroll_area_zoom_to(g.ui, g.node, NAN, NAN, 5.0, 5.0, true)); /* it was on its way */
        if (i == 6) zm_frame_(&g, 8 * ZM_MS);
        if (i == 6) lnv_node_invalidate_layout(g.ui, g.node);
        if (i == 1 || i == 3 || i == 8) LNV_CHECK_OK(lnv_scroll_area_zoom_to(g.ui, g.node, part.x, part.y, 1.0, 1.0, false));
        else LNV_CHECK_OK(lnv_scroll_area_zoom_to_show(g.ui, g.node, NAN, NAN, NAN, NAN, animate));
        if (i == 2) LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, 40.0, 30.0, false)); /* the last one counts */
        if (i == 7) LNV_CHECK_OK(lnv_scroll_area_zoom_to(g.ui, g.node, part.x, part.y, 0.5, 0.5, false));
        if (i == 9) LNV_CHECK_OK(lnv_scroll_area_zoom_by(g.ui, g.node, lnv_vec2(0.0f, 0.0f), 2.0, 2.0, true));
        if (i == 8) LNV_CHECK_OK(lnv_scroll_area_zoom_by(g.ui, g.node, lnv_vec2(NAN, NAN), 3.0, 3.0, false));
        zm_frame_(&g, ZM_FRAME);
        z = zm_state_(&g);
        LNV_CHECK_EQ_INT(z.moving, i == 4 || i == 9); /* smoothly, if that was asked for */
        if (i == 4) LNV_CHECK(z.zoom_x != fit);
        if (i == 9) LNV_CHECK(z.zoom_x >= before);
        (void)zm_settle_(&g);
        z = zm_state_(&g);
        switch (i) {
        case 0: case 4: case 5: case 6:
            ZM_NEAR(z.zoom_x, fit, 1e-9);
            LNV_CHECK(zm_off_(&g, middle, 200.0f, 150.0f) <= 0.5);
            break;
        case 1: LNV_CHECK(z.zoom_x == 1.0 && zm_off_(&g, part, 200.0f, 150.0f) <= 0.5); break;
        case 2: LNV_CHECK(z.zoom_x == before); break;
        case 9: ZM_NEAR(z.zoom_x, 2.0 * before, 1e-12); break;
        case 3: LNV_CHECK(z.zoom_x == 1.0 && z.x == 12600.0 && z.y == -5800.0); break; /* the end of what is there now */
        case 7: LNV_CHECK(z.zoom_x == 0.5 && zm_off_(&g, part, 200.0f, 150.0f) <= 0.5); break;
        default: LNV_CHECK(z.zoom_x == 3.0 && zm_off_(&g, part, 200.0f, 150.0f) <= 0.5); break;
        }
        if (i != 4 && i != 6 && i != 9) LNV_CHECK(g.says.heard[LNV_UI_EVENT_SCROLL] <= 2u && g.says.heard[LNV_UI_EVENT_SCROLL] >= 1u);
        g.says.c.width *= 1.5;
        lnv_node_invalidate_layout(g.ui, g.node);
        zm_frame_(&g, ZM_FRAME);
        LNV_CHECK(zm_state_(&g).x == z.x && zm_state_(&g).zoom_x == z.zoom_x); /* and only once */
        zm_close_(&g);
    }
}

/* A command that zooms around another place, while a button holds the content: that goes on from where the content is then. */
static void test_zoom_elsewhere_while_held(void)
{
    static ZmRig_ g;
    ZmPoint_ p;
    LNV_REQUIRE(zm_begin_(&g, 0.0, 0.0, 2000.0, 1500.0, LNV_ZOOM_ENDS_FREE));
    zm_frame_(&g, ZM_FRAME);
    zm_down_(&g, LNV_BUTTON_MIDDLE, 200.0f, 150.0f);
    zm_move_(&g, 210.0f, 150.0f);
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK(zm_state_(&g).panning);
    LNV_CHECK_OK(lnv_scroll_area_zoom_by(g.ui, g.node, lnv_vec2(0.0f, 0.0f), 2.0, 2.0, false));
    zm_frame_(&g, ZM_FRAME);
    p = zm_under_(&g, 210.0f, 150.0f);
    zm_move_(&g, 230.0f, 160.0f);
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK(zm_off_(&g, p, 230.0f, 160.0f) <= 1.0);
    LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, zm_scroll_(&g).pos_x + 300.0, NAN, false)); /* the same if somebody scrolls */
    zm_frame_(&g, ZM_FRAME);
    p = zm_under_(&g, 230.0f, 160.0f);
    zm_move_(&g, 250.0f, 170.0f);
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK(zm_off_(&g, p, 250.0f, 170.0f) <= 1.0);
    zm_up_(&g, LNV_BUTTON_MIDDLE, 250.0f, 170.0f);
    (void)zm_settle_(&g);
    LNV_CHECK(zm_off_(&g, p, 250.0f, 170.0f) <= 1.0);
    /* What scrolls by itself stands still as soon as the button holds it. */
    LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, zm_scroll_(&g).pos_x + 900.0, NAN, true));
    zm_frame_(&g, ZM_FRAME);
    zm_frame_(&g, ZM_FRAME);
    zm_down_(&g, LNV_BUTTON_MIDDLE, 200.0f, 150.0f);
    zm_frame_(&g, ZM_FRAME);
    p = zm_under_(&g, 200.0f, 150.0f);
    zm_frame_(&g, 100 * ZM_MS);
    LNV_CHECK(zm_off_(&g, p, 200.0f, 150.0f) <= 0.001);
    zm_up_(&g, LNV_BUTTON_MIDDLE, 200.0f, 150.0f);
    zm_close_(&g);
}

/* Escape ends it, and what is left of the press goes to nobody. If its end is lost, the next move finds that out. */
static void test_zoom_release_is_lost(void)
{
    static ZmRig_ g;
    uint32_t moves;
    LNV_REQUIRE(zm_begin_(&g, 0.0, 0.0, 2000.0, 1500.0, LNV_ZOOM_ENDS_FREE));
    zm_frame_(&g, ZM_FRAME);
    zm_down_(&g, LNV_BUTTON_MIDDLE, 200.0f, 150.0f);
    zm_move_(&g, 220.0f, 150.0f);
    zm_frame_(&g, ZM_FRAME);
    zm_key_(&g, LNV_EVENT_KEY_DOWN, LNV_KEY_ESCAPE);
    zm_key_(&g, LNV_EVENT_KEY_UP, LNV_KEY_ESCAPE);
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK(!zm_state_(&g).panning);
    moves = g.moves;
    zm_move_(&g, 230.0f, 150.0f);
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK_EQ_U64(g.moves, moves);
    g.buttons = 0u;
    zm_move_(&g, 240.0f, 150.0f);
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK_EQ_U64(g.moves, moves + 1u);
    zm_close_(&g);
}

/* It is let go further on than the last move has said, and beside the widget: the content goes there, too, and what is there is hovered. */
static void test_zoom_let_go_elsewhere(void)
{
    static ZmRig_ g;
    ZmPoint_ p;
    LNV_REQUIRE(zm_begin_(&g, 0.0, 0.0, 2000.0, 1500.0, LNV_ZOOM_ENDS_FREE));
    zm_frame_(&g, ZM_FRAME);
    zm_move_(&g, 200.0f, 150.0f);
    zm_down_(&g, LNV_BUTTON_MIDDLE, 200.0f, 150.0f);
    zm_move_(&g, 220.0f, 150.0f);
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK(g.ui->hovered_node.id == g.node.id);
    p = zm_under_(&g, 220.0f, 150.0f);
    zm_up_(&g, LNV_BUTTON_MIDDLE, 450.0f, 170.0f);
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK(zm_off_(&g, p, 450.0f, 170.0f) <= 1.0);
    LNV_CHECK(g.ui->hovered_node.id != g.node.id);
    zm_close_(&g);
}

/* The class says less while a zoom goes further than that: it stops there, and does not come back to it. */
static void test_zoom_other_limits(void)
{
    static ZmRig_ g;
    int i;
    LNV_REQUIRE(zm_begin_(&g, 0.0, 0.0, 2000.0, 1500.0, LNV_ZOOM_ENDS_FREE));
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK_OK(lnv_scroll_area_zoom_to(g.ui, g.node, NAN, NAN, 8.0, 8.0, true));
    for (i = 0; i < 30 && zm_state_(&g).zoom_x < 3.0; ++i) zm_frame_(&g, 8 * ZM_MS);
    LNV_CHECK(zm_state_(&g).moving);
    g.says.c.max_zoom = 2.0;
    lnv_node_invalidate_layout(g.ui, g.node);
    zm_frame_(&g, 8 * ZM_MS);
    LNV_CHECK(!zm_state_(&g).moving && zm_state_(&g).zoom_x == 2.0);
    zm_frame_(&g, 8 * ZM_MS);
    LNV_CHECK(zm_state_(&g).zoom_x == 2.0);
    zm_close_(&g);
}

/* A command before the first layout, and bars that come only with that zoom: the middle is that of the view between them. */
static void test_zoom_before_the_bars(void)
{
    static ZmRig_ g;
    LnvZoomState z;
    ZmPoint_ p = {100.0, 90.0};
    LNV_REQUIRE(zm_begin_(&g, 0.0, 0.0, 200.0, 180.0, LNV_ZOOM_ENDS_HARD));
    LNV_CHECK_OK(lnv_node_set_enum(g.ui, g.node, LNV_PROP_SCROLL_BAR_VISIBILITY, LNV_PROP_SCROLL_BAR_VISIBILITY_AUTO));
    LNV_CHECK_OK(lnv_node_set_enum(g.ui, g.node, LNV_PROP_SCROLL_BAR_STYLE, LNV_PROP_SCROLL_BAR_STYLE_CLASSIC));
    LNV_CHECK_OK(lnv_scroll_area_zoom_to(g.ui, g.node, p.x, p.y, 6.0, 6.0, false));
    zm_frame_(&g, ZM_FRAME);
    z = zm_state_(&g);
    LNV_CHECK(z.zoom_x == 6.0 && z.view.w < 400.0f && z.view.h < 300.0f);
    LNV_CHECK(zm_off_(&g, p, z.view.x + z.view.w * 0.5f, z.view.y + z.view.h * 0.5f) <= 0.51);
    zm_close_(&g);
}

/* One in the other: with Space the one is moved that has the focus, with the middle button the one that the pointer is over. */
static void test_zoom_nested_space(void)
{
    static ZmRig_ g;
    static ZmSays_ says;
    LnvNode inner, outer;
    int way;
    LNV_REQUIRE(zm_begin_(&g, 0.0, 0.0, 1000.0, 600.0, LNV_ZOOM_ENDS_FREE));
    zm_window_(&g, true);
    says = g.says;
    g.other = &says;
    outer = g.node;
    inner = zm_make_(&g, outer, g.cls, 100.0f, 100.0f);
    g.says.child = inner;
    g.says.child_rect = lnv_rect(100.0f, 100.0f, 200.0f, 150.0f);
    zm_frame_(&g, ZM_FRAME);
    for (way = 0; way < 3; ++way) {
        const LnvPointerButton button = way == 2 ? LNV_BUTTON_MIDDLE : LNV_BUTTON_LEFT;
        const LnvNode moved = way == 0 ? outer : inner;
        LnvZoomState z = lnv_zoom_state_init();
        LNV_CHECK_OK(lnv_node_focus(g.ui, way == 1 ? inner : outer, LNV_FOCUS_PROGRAM));
        zm_move_(&g, 150.0f, 150.0f);
        if (way != 2) zm_key_(&g, LNV_EVENT_KEY_DOWN, LNV_KEY_SPACE);
        zm_frame_(&g, ZM_FRAME);
        zm_down_(&g, button, 150.0f, 150.0f);
        zm_frame_(&g, ZM_FRAME);
        LNV_CHECK_OK(lnv_scroll_area_zoom_state(g.ui, moved, &z));
        LNV_CHECK(z.panning);
        LNV_CHECK_OK(lnv_scroll_area_zoom_state(g.ui, moved.id == inner.id ? outer : inner, &z));
        LNV_CHECK(!z.panning);
        zm_up_(&g, button, 150.0f, 150.0f);
        if (way != 2) zm_key_(&g, LNV_EVENT_KEY_UP, LNV_KEY_SPACE);
        zm_frame_(&g, ZM_FRAME);
    }
    zm_close_(&g);
}

/* On a scroll bar that lies over the content the button has nothing to hold. */
static void test_zoom_not_on_the_bar(void)
{
    static ZmRig_ g;
    int bar;
    LNV_REQUIRE(zm_begin_(&g, 0.0, 0.0, 2000.0, 1500.0, LNV_ZOOM_ENDS_FREE));
    LNV_CHECK_OK(lnv_node_set_enum(g.ui, g.node, LNV_PROP_SCROLL_BAR_VISIBILITY, LNV_PROP_SCROLL_BAR_VISIBILITY_ALWAYS));
    LNV_CHECK_OK(lnv_node_set_enum(g.ui, g.node, LNV_PROP_SCROLL_BAR_STYLE, LNV_PROP_SCROLL_BAR_STYLE_OVERLAY));
    zm_frame_(&g, ZM_FRAME);
    for (bar = 0; bar < 2; ++bar) {
        const float x = bar == 0 ? 200.0f : 397.0f;
        LNV_CHECK(lnv_rect_contains(zm_state_(&g).view, lnv_vec2(x, 150.0f)));
        zm_move_(&g, x, 150.0f);
        zm_frame_(&g, ZM_FRAME);
        zm_down_(&g, LNV_BUTTON_MIDDLE, x, 150.0f);
        zm_move_(&g, x - 10.0f, 150.0f);
        zm_frame_(&g, ZM_FRAME);
        LNV_CHECK_EQ_INT(zm_state_(&g).panning, bar == 0);
        zm_up_(&g, LNV_BUTTON_MIDDLE, x - 10.0f, 150.0f);
        zm_frame_(&g, ZM_FRAME);
    }
    zm_close_(&g);
}

/* Other content, and all of that smoothly into view: what scrolled before is over, and LNV_ZOOM_STICK_FIT begins at the end. */
static void test_zoom_smoothly_to_other_content(void)
{
    static ZmRig_ g;
    LnvZoomState z;
    LNV_REQUIRE(zm_begin_(&g, 0.0, 0.0, 1000.0, 500.0, LNV_ZOOM_ENDS_FREE));
    g.says.c.flags |= LNV_ZOOM_STICK_FIT;
    zm_frame_(&g, ZM_FRAME);
    (void)zm_settle_(&g);
    LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, 300.0, NAN, true)); /* does not fit any more, and is on its way */
    zm_frame_(&g, ZM_FRAME);
    g.says.c.width = 3000.0;
    lnv_node_invalidate_layout(g.ui, g.node);
    LNV_CHECK_OK(lnv_scroll_area_zoom_to_show(g.ui, g.node, NAN, NAN, NAN, NAN, true));
    zm_frame_(&g, 8 * ZM_MS);
    LNV_CHECK(zm_state_(&g).moving);
    lnv_node_invalidate_layout(g.ui, g.node);
    zm_frame_(&g, 8 * ZM_MS);
    z = zm_state_(&g);
    LNV_CHECK(z.moving && fabs(z.zoom_x - 352.0 / 3000.0) > 0.01);
    (void)zm_settle_(&g);
    ZM_NEAR(zm_state_(&g).zoom_x, 352.0 / 3000.0, 1e-9);
    g.says.c.width = 2000.0;
    lnv_node_invalidate_layout(g.ui, g.node);
    (void)zm_settle_(&g);
    ZM_NEAR(zm_state_(&g).zoom_x, 352.0 / 2000.0, 1e-9);
    /* The same at once, with a layout between them. */
    LNV_CHECK_OK(lnv_scroll_area_zoom_to(g.ui, g.node, NAN, NAN, 1.0, 1.0, false));
    (void)zm_settle_(&g);
    zm_frame_(&g, 500 * ZM_MS); /* two in a row would end with a motion */
    LNV_CHECK_OK(lnv_scroll_area_zoom_to_show(g.ui, g.node, NAN, NAN, NAN, NAN, false));
    LNV_CHECK(!zm_state_(&g).moving);
    (void)zm_settle_(&g);
    ZM_NEAR(zm_state_(&g).zoom_x, 352.0 / 2000.0, 1e-9);
    g.says.c.width = 4000.0;
    g.says.c.min_zoom = 0.01;
    lnv_node_invalidate_layout(g.ui, g.node);
    (void)zm_settle_(&g);
    ZM_NEAR(zm_state_(&g).zoom_x, 352.0 / 4000.0, 1e-9);
    zm_close_(&g);
}

/* One notch of the wheel after the other: the next one does not begin from a stand. */
static void test_zoom_goes_on(void)
{
    static ZmRig_ g;
    double a, b, c;
    int i;
    LNV_REQUIRE(zm_begin_(&g, 0.0, 0.0, 2000.0, 1500.0, LNV_ZOOM_ENDS_FREE));
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK_OK(lnv_scroll_area_zoom_to(g.ui, g.node, NAN, NAN, 4.0, 4.0, true));
    for (i = 0; i < 4; ++i) zm_frame_(&g, 8 * ZM_MS);
    a = zm_state_(&g).zoom_x;
    zm_frame_(&g, 8 * ZM_MS);
    b = zm_state_(&g).zoom_x;
    LNV_CHECK_OK(lnv_scroll_area_zoom_to(g.ui, g.node, NAN, NAN, 5.0, 5.0, true));
    zm_frame_(&g, 8 * ZM_MS);
    c = zm_state_(&g).zoom_x;
    LNV_CHECK(b > 1.05 * a && log(c / b) > 0.8 * log(b / a) && log(c / b) < 1.6 * log(b / a));
    zm_close_(&g);
}

/* The zoom grows by the same factor in the same time, so closer and away again look alike. */
static void test_zoom_evenly(void)
{
    static ZmRig_ g;
    double in[60];
    int way, i;
    for (way = 0; way < 2; ++way) {
        LNV_REQUIRE(zm_begin_(&g, 0.0, 0.0, 2000.0, 1500.0, LNV_ZOOM_ENDS_FREE));
        g.says.c.max_zoom = 100.0;
        zm_frame_(&g, ZM_FRAME);
        LNV_CHECK_OK(lnv_scroll_area_zoom_to(g.ui, g.node, 900.0, 700.0, way == 0 ? 1.0 : 16.0, way == 0 ? 1.0 : 16.0, false));
        zm_frame_(&g, 500 * ZM_MS);
        LNV_CHECK_OK(lnv_scroll_area_zoom_to(g.ui, g.node, 900.0, 700.0, way == 0 ? 16.0 : 1.0, way == 0 ? 16.0 : 1.0, true));
        for (i = 0; i < 60; ++i) {
            zm_frame_(&g, 8 * ZM_MS);
            if (way == 0) in[i] = zm_state_(&g).zoom_x;
            else ZM_NEAR(in[i] * zm_state_(&g).zoom_x, 16.0, 0.05);
        }
        zm_close_(&g);
    }
}

/* Another one the other way: it turns around smoothly, however small the way back is. */
static void test_zoom_turns_around(void)
{
    static ZmRig_ g;
    double from, to, first;
    int i;
    LNV_REQUIRE(zm_begin_(&g, 0.0, 0.0, 2000.0, 1500.0, LNV_ZOOM_ENDS_FREE));
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK_OK(lnv_scroll_area_zoom_to(g.ui, g.node, NAN, NAN, 8.0, 8.0, true));
    for (i = 0; i < 5; ++i) zm_frame_(&g, 8 * ZM_MS);
    from = zm_state_(&g).zoom_x;
    LNV_CHECK(from > 1.5 && from < 7.0);
    to = from * 0.98;
    LNV_CHECK_OK(lnv_scroll_area_zoom_to(g.ui, g.node, NAN, NAN, to, to, true));
    zm_frame_(&g, 8 * ZM_MS);
    first = zm_state_(&g).zoom_x;
    LNV_CHECK(first < from && first > from + (to - from) * 0.5);
    (void)zm_settle_(&g);
    ZM_NEAR(zm_state_(&g).zoom_x, to, 1e-12);
    zm_close_(&g);
}

/* A finger has let the content glide: a zoom ends that, and what was under the point stays there. */
static void test_zoom_in_a_glide(void)
{
    static ZmRig_ g;
    ZmPoint_ p;
    int i;
    LNV_REQUIRE(zm_begin_(&g, 0.0, 0.0, 4000.0, 4000.0, LNV_ZOOM_ENDS_FREE));
    zm_frame_(&g, ZM_FRAME);
    zm_finger_(&g, LNV_EVENT_POINTER_DOWN, 7u, 300.0f, 250.0f);
    for (i = 1; i <= 6; ++i) {
        zm_frame_(&g, 8 * ZM_MS);
        zm_finger_(&g, LNV_EVENT_POINTER_MOVE, 7u, 300.0f - 25.0f * (float)i, 250.0f);
    }
    zm_finger_(&g, LNV_EVENT_POINTER_UP, 7u, 150.0f, 250.0f);
    zm_frame_(&g, ZM_FRAME);
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK(lnv_uiscroll_glides_(g.ui, g.node));
    p = zm_under_(&g, 200.0f, 150.0f);
    LNV_CHECK_OK(lnv_scroll_area_zoom_by(g.ui, g.node, lnv_vec2(200.0f, 150.0f), 2.0, 2.0, false));
    (void)zm_settle_(&g);
    LNV_CHECK(zm_off_(&g, p, 200.0f, 150.0f) <= 1.0);
    zm_close_(&g);
}

/* All of it is in view until somebody zooms, also about the corner, where the position stays the same. */
static void test_zoom_fit_and_corner(void)
{
    static ZmRig_ g;
    double before;
    LNV_REQUIRE(zm_begin_(&g, 0.0, 0.0, 2000.0, 100.0, LNV_ZOOM_ENDS_HARD));
    g.says.c.flags |= LNV_ZOOM_STICK_FIT;
    g.says.c.fit_room = 0.0f;
    zm_frame_(&g, ZM_FRAME);
    (void)zm_settle_(&g);
    before = zm_state_(&g).zoom_x;
    ZM_NEAR(before, 0.2, 1e-12);
    LNV_CHECK(zm_scroll_(&g).pos_x == 0.0 && zm_scroll_(&g).pos_y == 0.0);
    LNV_CHECK_OK(lnv_scroll_area_zoom_by(g.ui, g.node, lnv_vec2(0.0f, 0.0f), 2.0, 2.0, false));
    lnv_node_invalidate_layout(g.ui, g.node);
    (void)zm_settle_(&g);
    ZM_NEAR(zm_state_(&g).zoom_x, 0.4, 1e-12);
    LNV_CHECK(zm_scroll_(&g).pos_x == 0.0);
    zm_close_(&g);
}

/* In a view that is not much larger than the room around a part, that room is less. */
static void test_zoom_small_view(void)
{
    static ZmRig_ g;
    LNV_REQUIRE(zm_open_(&g));
    g.says.c.width = g.says.c.height = 100.0;
    g.node = zm_make_(&g, lnv_ui_root(g.ui), g.cls, 60.0f, 60.0f);
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK_OK(lnv_scroll_area_zoom_to_show(g.ui, g.node, NAN, NAN, NAN, NAN, false));
    ZM_NEAR(zm_state_(&g).zoom_x, 0.3, 1e-12); /* half of the view, and not 12 of 60 */
    zm_close_(&g);
}

/* Without smooth scrolling, and with reduced motion, it is there at once. */
static void test_zoom_at_once(void)
{
    static ZmRig_ g;
    int i;
    for (i = 0; i < 2; ++i) {
        LNV_REQUIRE(zm_begin_(&g, 0.0, 0.0, 2000.0, 1500.0, LNV_ZOOM_ENDS_FREE));
        if (i == 0) LNV_CHECK_OK(lnv_node_set_bool(g.ui, g.node, LNV_PROP_SMOOTH_SCROLL, false));
        else lnv_anim_driver_set_reduced_motion(lnv_ui_anim_driver(g.ui), true);
        zm_frame_(&g, ZM_FRAME);
        zm_wheel_(&g, 200.0f, 150.0f, 0.0f, 2.0f, 0u, LNV_MOD_CTRL);
        zm_frame_(&g, ZM_FRAME);
        ZM_NEAR(zm_state_(&g).zoom_x, 1.44, 1e-12);
        LNV_CHECK(!zm_state_(&g).moving);
        zm_frame_(&g, 500 * ZM_MS);
        LNV_CHECK_OK(lnv_scroll_area_zoom_to(g.ui, g.node, 900.0, 900.0, 3.0, 3.0, true));
        LNV_CHECK(zm_state_(&g).zoom_x == 3.0);
        (void)zm_settle_(&g);
        zm_close_(&g);
    }
}

/* The first zoom of all is not one of several in a row, whatever the clock says; the next one is, and one much later is not. */
static void test_zoom_first_at_once(void)
{
    static const int64_t clocks[] = {0, 1000 * ZM_MS, INT64_MAX / 2, -1000 * ZM_MS};
    static ZmRig_ g;
    uint32_t i;
    for (i = 0u; i < LNV_ARRAY_COUNT(clocks); ++i) {
        const LnvVec2 at = {123.4f, 77.7f};
        LNV_REQUIRE(zm_begin_(&g, 0.0, 0.0, 2000.0, 1500.0, LNV_ZOOM_ENDS_FREE));
        g.t = clocks[i] - ZM_FRAME;
        zm_frame_(&g, ZM_FRAME);
        LNV_CHECK_OK(lnv_scroll_area_zoom_by(g.ui, g.node, at, 1.3, 1.3, false));
        LNV_CHECK(!zm_state_(&g).moving);
        zm_frame_(&g, 100 * ZM_MS);
        LNV_CHECK(!zm_state_(&g).moving);
        LNV_CHECK_OK(lnv_scroll_area_zoom_by(g.ui, g.node, at, 1.3, 1.3, false));
        LNV_CHECK(zm_state_(&g).moving && zm_state_(&g).zoom_x == 1.3 * 1.3);
        (void)zm_settle_(&g);
        zm_frame_(&g, 151 * ZM_MS);
        LNV_CHECK_OK(lnv_scroll_area_zoom_by(g.ui, g.node, at, 1.3, 1.3, false));
        LNV_CHECK(!zm_state_(&g).moving);
        zm_close_(&g);
    }
}

/* What scrolls goes on in DIP, and a command to scroll ends a zoom where it is. */
static void test_zoom_and_scrolling(void)
{
    static ZmRig_ g;
    LnvScrollState s;
    LnvZoomState z;
    ZmPoint_ p;
    int i;
    LNV_REQUIRE(zm_begin_(&g, 0.0, 0.0, 2000.0, 1500.0, LNV_ZOOM_ENDS_HARD));
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK_OK(lnv_scroll_area_zoom_to(g.ui, g.node, 0.0, 0.0, 2.0, 2.0, false));
    LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, 500.0 * 2.0, 300.0 * 2.0, false));
    z = zm_state_(&g);
    s = zm_scroll_(&g);
    LNV_CHECK(z.x == 500.0 && z.y == 300.0 && s.x == 1000.0 && s.max_x == 3600.0 && s.max_y == 2700.0);
    LNV_CHECK_OK(lnv_scroll_area_reveal(g.ui, g.node, 800.0 * 2.0, NAN, 10.0 * 2.0, 0.0, LNV_LIST_SCROLL_END, false));
    LNV_CHECK(zm_state_(&g).x == 610.0);
    /* In the middle of a zoom. */
    zm_frame_(&g, 500 * ZM_MS);
    LNV_CHECK_OK(lnv_scroll_area_zoom_by(g.ui, g.node, lnv_vec2(0.0f, 0.0f), 2.0, 2.0, true));
    for (i = 0; i < 4; ++i) zm_frame_(&g, ZM_FRAME);
    z = zm_state_(&g);
    LNV_CHECK(z.moving && z.zoom_x > 2.2 && z.zoom_x < 3.9);
    LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, 700.0 * z.zoom_x, NAN, false));
    (void)zm_settle_(&g);
    LNV_CHECK(zm_state_(&g).zoom_x == z.zoom_x);
    ZM_NEAR((zm_state_(&g).x - 700.0) * z.zoom_x, 0.0, 0.5 + 1e-6);
    /* The user scrolls while it zooms: both. */
    LNV_CHECK_OK(lnv_scroll_area_zoom_to(g.ui, g.node, 1000.0, 700.0, 1.0, 1.0, false));
    zm_frame_(&g, 500 * ZM_MS);
    p = zm_under_(&g, 100.0f, 100.0f);
    zm_wheel_(&g, 100.0f, 100.0f, 0.0f, 2.0f, 0u, LNV_MOD_CTRL);
    zm_frame_(&g, ZM_FRAME);
    zm_frame_(&g, ZM_FRAME);
    zm_wheel_(&g, 100.0f, 100.0f, 60.0f, -20.0f, LNV_WHEEL_PRECISE, 0u);
    zm_wheel_(&g, 100.0f, 100.0f, 0.0f, -1.0f, 0u, 0u);
    (void)zm_settle_(&g);
    ZM_NEAR(zm_state_(&g).zoom_x, 1.44, 1e-9);
    LNV_CHECK(zm_off_(&g, p, 40.0f, 100.0f - 20.0f - 48.0f) <= 1.0);
    /* And with a button: what is held stays under the pointer. */
    zm_frame_(&g, 500 * ZM_MS);
    p = zm_under_(&g, 150.0f, 120.0f);
    zm_down_(&g, LNV_BUTTON_MIDDLE, 150.0f, 120.0f);
    zm_wheel_(&g, 150.0f, 120.0f, 0.0f, 2.0f, 0u, LNV_MOD_CTRL);
    for (i = 1; i <= 20; ++i) {
        const float x = 150.0f + (float)i * 4.0f, y = 120.0f - (float)i;
        zm_move_(&g, x, y);
        zm_frame_(&g, ZM_FRAME);
        LNV_CHECK(zm_off_(&g, p, x, y) <= 0.5 + 1e-3);
        LNV_CHECK(zm_state_(&g).panning);
        if (i == 6) zm_wheel_(&g, x, y, 0.0f, -4.0f, 0u, LNV_MOD_CTRL);
    }
    zm_up_(&g, LNV_BUTTON_MIDDLE, 230.0f, 100.0f);
    (void)zm_settle_(&g);
    ZM_NEAR(zm_state_(&g).zoom_x, 1.0, 1e-9);
    LNV_CHECK(zm_off_(&g, p, 230.0f, 100.0f) <= 0.5 + 1e-3);
    /* Selecting beyond the edge: it follows the pointer, and the wheel zooms at the same time. */
    g.says.holds = true;
    zm_down_(&g, LNV_BUTTON_LEFT, 200.0f, 100.0f);
    zm_move_(&g, 500.0f, 100.0f);
    zm_frame_(&g, ZM_FRAME);
    {
        LnvUiEvent e;
        LnvEvent in;
        memset(&e, 0, sizeof(e));
        memset(&in, 0, sizeof(in));
        in.type = LNV_EVENT_POINTER_MOVE;
        e.type = LNV_UI_EVENT_POINTER_MOVE;
        e.input = &in;
        e.target = e.current = g.node;
        e.position = lnv_vec2(500.0f, 100.0f);
        LNV_CHECK_OK(lnv_scroll_area_follow_pointer(g.ui, g.node, &e));
    }
    z = zm_state_(&g);
    LNV_CHECK_OK(lnv_scroll_area_zoom_by(g.ui, g.node, lnv_vec2(0.0f, 0.0f), 2.0, 2.0, true));
    for (i = 0; i < 40; ++i) zm_frame_(&g, ZM_FRAME);
    ZM_NEAR(zm_state_(&g).zoom_x, 2.0, 1e-9);
    zm_up_(&g, LNV_BUTTON_LEFT, 500.0f, 100.0f);
    (void)zm_settle_(&g);
    zm_close_(&g);
}

/* A timeline: only the seconds are zoomed; the tracks scroll up and down. */
static void test_zoom_timeline(void)
{
    static ZmRig_ g;
    LnvZoomState z;
    LnvSemanticInfo info = lnv_semantic_info_init();
    LNV_REQUIRE(zm_begin_(&g, 0.0, 0.0, 600.0, 900.0, LNV_ZOOM_ENDS_HARD)); /* ten minutes, and tracks */
    g.says.c.flags = LNV_ZOOM_X | LNV_ZOOM_CTRL_WHEEL | LNV_ZOOM_PINCH | LNV_ZOOM_MIDDLE_DRAG;
    g.says.c.min_zoom = 0.5;
    g.says.c.max_zoom = 1000.0;
    g.says.c.min_zoom_y = g.says.c.max_zoom_y = 1.0;
    g.says.c.fit_zoom = 1000.0;
    g.says.left = 100.0f;
    g.says.top = 20.0f;
    zm_frame_(&g, ZM_FRAME);
    zm_wheel_(&g, 200.0f, 100.0f, 0.0f, 10.0f, 0u, LNV_MOD_CTRL);
    (void)zm_settle_(&g);
    z = zm_state_(&g);
    ZM_NEAR(z.zoom_x, pow(1.2, 10.0), 1e-9);
    LNV_CHECK(z.zoom_y == 1.0 && z.y == 0.0 && z.view.x == 100.0f && z.view.y == 20.0f);
    ZM_NEAR(z.x + 100.0 / z.zoom_x, 100.0, 0.5 / z.zoom_x + 1e-9);
    zm_wheel_(&g, 200.0f, 100.0f, 0.0f, -1.0f, 0u, 0u); /* the wheel scrolls the tracks */
    (void)zm_settle_(&g);
    LNV_CHECK(zm_state_(&g).y == 48.0);
    zm_pinch_(&g, LNV_GESTURE_BEGIN, 200.0f, 100.0f, 1.0f);
    zm_pinch_(&g, LNV_GESTURE_UPDATE, 200.0f, 100.0f, 2.0f);
    zm_pinch_(&g, LNV_GESTURE_END, 200.0f, 100.0f, 1.0f);
    (void)zm_settle_(&g);
    ZM_NEAR(zm_state_(&g).zoom_x, 2.0 * z.zoom_x, 1e-9);
    LNV_CHECK(zm_state_(&g).zoom_y == 1.0 && zm_state_(&g).y == 48.0);
    /* These seconds, and those tracks if they are not in view: no more than needed. */
    LNV_CHECK_OK(lnv_scroll_area_zoom_to_show(g.ui, g.node, 60.0, NAN, 12.0, NAN, false));
    z = zm_state_(&g);
    ZM_NEAR(z.zoom_x, (300.0 - 48.0) / 12.0, 1e-9);
    LNV_CHECK(z.zoom_y == 1.0 && z.y == 48.0);
    LNV_CHECK_OK(lnv_scroll_area_zoom_to_show(g.ui, g.node, 60.0, 400.0, 12.0, 30.0, false));
    LNV_CHECK(zm_state_(&g).y == 430.0 - 280.0);
    LNV_CHECK_OK(lnv_scroll_area_zoom_to_show(g.ui, g.node, NAN, 200.0, NAN, 30.0, false)); /* it is in view */
    LNV_CHECK(zm_state_(&g).y == 430.0 - 280.0 && zm_state_(&g).x == 0.0);
    LNV_CHECK_OK(lnv_scroll_area_zoom_to_show(g.ui, g.node, NAN, NAN, NAN, NAN, false)); /* of the tracks nothing is said */
    LNV_CHECK(zm_state_(&g).y == 430.0 - 280.0);
    ZM_NEAR(zm_state_(&g).zoom_x, 252.0 / 600.0 > 0.5 ? 252.0 / 600.0 : 0.5, 1e-12);
    /* A screen reader hears how far it is. */
    (void)zm_settle_(&g);
    LNV_CHECK_OK(lnv_ui_semantic_info(g.ui, lnv_semantic_id_node(g.node), &info));
    LNV_CHECK(info.scroll_h_percent < 0.0f || info.scroll_h_view_percent > 99.0f);
    ZM_NEAR((double)info.scroll_v_percent, 150.0 / (900.0 - 280.0) * 100.0, 0.01);
    zm_close_(&g);
    /* Of a graph, too: from one end of what it can be moved to to the other. Of a map nothing. */
    LNV_REQUIRE(zm_begin_(&g, 0.0, 0.0, 1000.0, 500.0, LNV_ZOOM_ENDS_FREE));
    g.says.c.ends_y = LNV_ZOOM_ENDS_NONE;
    zm_frame_(&g, ZM_FRAME);
    info = lnv_semantic_info_init();
    LNV_CHECK_OK(lnv_ui_semantic_info(g.ui, lnv_semantic_id_node(g.node), &info));
    ZM_NEAR((double)info.scroll_h_percent, 352.0 / 1304.0 * 100.0, 0.01);
    LNV_CHECK(info.scroll_v_percent < 0.0f);
    {
        LnvValue v;
        memset(&v, 0, sizeof(v));
        v.type = LNV_VALUE_POINT;
        v.u.vec2 = lnv_vec2(100.0f, 50.0f);
        LNV_CHECK_OK(lnv_ui_semantic_action_ex(g.ui, lnv_semantic_id_node(g.node), LNV_SEM_ACTION_SCROLL, &v));
        LNV_CHECK(zm_state_(&g).x == 952.0 && zm_state_(&g).y == 0.0);
        LNV_CHECK_OK(lnv_scroll_area_zoom_by(g.ui, g.node, lnv_vec2(300.0f, 0.0f), 2.0, 2.0, false)); /* out of view */
        info = lnv_semantic_info_init();
        LNV_CHECK_OK(lnv_ui_semantic_info(g.ui, lnv_semantic_id_node(g.node), &info));
        LNV_CHECK(info.scroll_h_percent == 100.0f);
        ZM_NEAR((double)info.scroll_h_view_percent, 400.0 / (2000.0 + 400.0 - 96.0 + 400.0) * 100.0, 0.01); /* of what it can be moved over */
        v.u.vec2.x = 0.0f;
        LNV_CHECK_OK(lnv_ui_semantic_action_ex(g.ui, lnv_semantic_id_node(g.node), LNV_SEM_ACTION_SCROLL, &v));
        LNV_CHECK(zm_scroll_(&g).pos_x == -352.0);
    }
    zm_close_(&g);
}

/* What is drawn: with floats from an origin that is near and does not change all the time. */
static void test_zoom_origin(void)
{
    static ZmRig_ g;
    static const double places[] = {0.0, 1e9, -2e9, 3e11};
    size_t i;
    for (i = 0u; i < LNV_ARRAY_COUNT(places); ++i) {
        const double base = places[i];
        LnvZoomState first;
        int k, others = 0;
        LNV_REQUIRE(zm_begin_(&g, base, -base, 5000.0, 5000.0, LNV_ZOOM_ENDS_FREE));
        g.scale = 1.5f;
        g.says.c.max_zoom = 64.0;
        zm_frame_(&g, ZM_FRAME);
        LNV_CHECK_OK(lnv_scroll_area_zoom_to(g.ui, g.node, base + 1234.5, -base + 2345.25, i == 3u ? 8.0 : 64.0, i == 3u ? 8.0 : 64.0, false));
        first = zm_state_(&g);
        for (k = 0; k < 100; ++k) {
            LnvZoomState z;
            double x, y;
            LnvVec2 want, got;
            zm_wheel_(&g, 100.0f, 100.0f, 10.0f, 5.0f, LNV_WHEEL_PRECISE, 0u);
            zm_frame_(&g, ZM_FRAME);
            z = zm_state_(&g);
            if (z.origin_x != first.origin_x || z.origin_y != first.origin_y) others++;
            first = z;
            x = z.x + 100.25 / z.zoom_x; /* something in view */
            y = z.y + 33.5 / z.zoom_y;
            want = lnv_zoom_to_view(&z, x, y);
            got = lnv_mat3_transform_point(z.to_view, lnv_vec2((float)(x - z.origin_x), (float)(y - z.origin_y)));
            ZM_NEAR((double)want.x, 100.25, 0.02);
            ZM_NEAR((double)want.y, 33.5, 0.02);
            ZM_NEAR((double)got.x, (double)want.x, 0.02);
            ZM_NEAR((double)got.y, (double)want.y, 0.02);
        }
        LNV_CHECK(others <= 3);
        zm_close_(&g);
    }
    { /* the helpers */
        LnvZoomState z = lnv_zoom_state_init();
        LnvRect r;
        double x, y;
        z.view = lnv_rect(10.0f, 20.0f, 100.0f, 50.0f);
        z.x = 5.0;
        z.y = -3.0;
        z.zoom_x = 2.0;
        z.zoom_y = 4.0;
        r = lnv_zoom_rect(&z, 6.0, -2.0, 3.0, 5.0);
        LNV_CHECK(r.x == 12.0f && r.y == 24.0f && r.w == 6.0f && r.h == 20.0f);
        lnv_zoom_from_view(&z, lnv_vec2(12.0f, 24.0f), &x, &y);
        LNV_CHECK(x == 6.0 && y == -2.0);
        LNV_CHECK(lnv_zoom_in_view(&z, 0.0, -3.0, 5.0, 1.0) && !lnv_zoom_in_view(&z, 0.0, -3.0, 4.9, 1.0));
        LNV_CHECK(lnv_zoom_in_view(&z, 55.0, 9.5, 5.0, 1.0) && !lnv_zoom_in_view(&z, 55.1, 0.0, 5.0, 1.0));
        LNV_CHECK(!lnv_zoom_in_view(&z, 6.0, 9.6, 5.0, 1.0) && !lnv_zoom_in_view(&z, 6.0, -5.0, 5.0, 1.9));
        LNV_CHECK(lnv_zoom_in_view(&z, -1e12, -1e12, 2e12, 2e12));
    }
}

/* In a page that scrolls, and with something in it that scrolls. */
static void test_zoom_nested(void)
{
    static ZmRig_ g;
    LnvNode page, tall, list, text;
    LnvValue v;
    LNV_REQUIRE(zm_begin_(&g, 0.0, 0.0, 1000.0, 600.0, LNV_ZOOM_ENDS_FREE));
    g.says.c.flags |= LNV_ZOOM_WHEEL;
    page = zm_make_(&g, lnv_ui_root(g.ui), LNV_WIDGET_SCROLL_VIEW, 500.0f, 200.0f);
    tall = lnv_node_first_child(g.ui, page);
    LNV_CHECK(tall.id == 0u);
    tall.id = 0u;
    LNV_CHECK_OK(lnv_node_detach(g.ui, g.node));
    LNV_CHECK_OK(lnv_node_append(g.ui, page, g.node)); /* 300 high, in 200 */
    list = zm_make_(&g, g.node, LNV_WIDGET_SCROLL_VIEW, 100.0f, 100.0f);
    text = zm_make_(&g, list, LNV_WIDGET_STACK, 90.0f, 400.0f);
    LNV_UNUSED(text);
    g.says.child = list;
    g.says.child_rect = lnv_rect(200.0f, 20.0f, 100.0f, 100.0f);
    zm_frame_(&g, ZM_FRAME);
    zm_frame_(&g, ZM_FRAME);
    zm_wheel_(&g, 50.0f, 50.0f, 0.0f, -1.0f, 0u, 0u); /* on the graph: it zooms, and the page stays */
    (void)zm_settle_(&g);
    ZM_NEAR(zm_state_(&g).zoom_x, 1.0 / 1.2, 1e-12);
    LNV_CHECK_OK(lnv_node_get(g.ui, page, LNV_PROP_SCROLL_OFFSET, &v));
    LNV_CHECK(v.u.vec2.y == 0.0f);
    zm_wheel_(&g, 50.0f, 50.0f, 0.0f, -60.0f, 0u, 0u); /* also at its limit */
    (void)zm_settle_(&g);
    zm_wheel_(&g, 50.0f, 50.0f, 0.0f, -1.0f, 0u, 0u);
    (void)zm_settle_(&g);
    LNV_CHECK(zm_state_(&g).zoom_x == 0.1);
    LNV_CHECK_OK(lnv_node_get(g.ui, page, LNV_PROP_SCROLL_OFFSET, &v));
    LNV_CHECK(v.u.vec2.y == 0.0f);
    LNV_CHECK_OK(lnv_scroll_area_zoom_to(g.ui, g.node, 200.0, 150.0, 1.0, 1.0, false));
    (void)zm_settle_(&g);
    zm_wheel_(&g, 250.0f, 70.0f, 0.0f, -1.0f, 0u, 0u); /* on the list in it: that scrolls */
    (void)zm_settle_(&g);
    LNV_CHECK(zm_state_(&g).zoom_x == 1.0);
    LNV_CHECK_OK(lnv_node_get(g.ui, list, LNV_PROP_SCROLL_OFFSET, &v));
    LNV_CHECK(v.u.vec2.y == 48.0f);
    zm_wheel_(&g, 250.0f, 70.0f, 0.0f, 1.0f, 0u, LNV_MOD_CTRL); /* and with Ctrl it zooms there as well */
    (void)zm_settle_(&g);
    ZM_NEAR(zm_state_(&g).zoom_x, 1.2, 1e-12);
    zm_down_(&g, LNV_BUTTON_MIDDLE, 250.0f, 70.0f);
    zm_move_(&g, 240.0f, 70.0f);
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK(zm_state_(&g).panning);
    zm_up_(&g, LNV_BUTTON_MIDDLE, 240.0f, 70.0f);
    (void)zm_settle_(&g);
    zm_close_(&g);
}

/* A widget that is not zoomed has a zoom of 1. */
static void test_zoom_plain(void)
{
    static ZmRig_ g;
    LnvZoomState z;
    LNV_REQUIRE(zm_begin_(&g, 100.0, 0.0, 1000.0, 600.0, LNV_ZOOM_ENDS_FREE));
    g.says.plain = true;
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK(g.ui->zoom == NULL);
    LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, 300.0, 50.0, false));
    z = zm_state_(&g);
    LNV_CHECK(z.zoom_x == 1.0 && z.zoom_y == 1.0 && z.x == 300.0 && z.y == 50.0 && !z.moving && !z.panning && z.view.w == 400.0f);
    LNV_CHECK(g.ui->zoom == NULL);
    zm_wheel_(&g, 100.0f, 100.0f, 0.0f, 1.0f, 0u, LNV_MOD_CTRL);
    (void)zm_settle_(&g);
    LNV_CHECK(zm_state_(&g).zoom_x == 1.0 && zm_state_(&g).y == 2.0);
    /* It becomes one that is, and back. */
    g.says.plain = false;
    lnv_node_invalidate_layout(g.ui, g.node);
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK_OK(lnv_scroll_area_zoom_by(g.ui, g.node, lnv_vec2(0.0f, 0.0f), 2.0, 2.0, true));
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK(zm_state_(&g).moving);
    g.says.plain = true;
    lnv_node_invalidate_layout(g.ui, g.node);
    (void)zm_settle_(&g);
    LNV_CHECK(zm_state_(&g).zoom_x == 1.0 && !zm_state_(&g).moving && zm_scroll_(&g).min_x == 100.0);
    LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, 9999.0, 50.0, false));
    LNV_CHECK(zm_state_(&g).x == 700.0);
    zm_close_(&g);
}

/* Nothing of a call that is refused is done. */
static void test_zoom_arguments(void)
{
    static ZmRig_ g;
    LnvZoomContent c;
    LnvZoomState z;
    LnvNode other;
    LnvRect view;
    int i;
    LNV_REQUIRE(zm_begin_(&g, 0.0, 0.0, 1000.0, 600.0, LNV_ZOOM_ENDS_FREE));
    other = zm_make_(&g, lnv_ui_root(g.ui), LNV_WIDGET_BUTTON, 40.0f, 30.0f);
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK_OK(lnv_scroll_area_zoom_to(g.ui, g.node, 200.0, 200.0, 2.0, 2.0, false));
    (void)zm_settle_(&g);
    z = zm_state_(&g);
    for (i = 0; i < 24; ++i) {
        c = g.says.c;
        c.area = lnv_rect(0.0f, 0.0f, 100.0f, 100.0f);
        switch (i) {
        case 0: c.size = 0u; break;
        case 1: c.size = 40u; break;
        case 2: c.flags |= 0x800u; break;
        case 3: c.flags |= 0x80000000u; break;
        case 4: c.area.x = NAN; break;
        case 5: c.area.w = -1.0f; break;
        case 6: c.area.h = INFINITY; break;
        case 7: c.x = NAN; break;
        case 8: c.y = -INFINITY; break;
        case 9: c.width = -1.0; break;
        case 10: c.height = NAN; break;
        case 11: c.width = 1e30; break; /* times 10 */
        case 12: c.ends_x = 4u; break;
        case 13: c.ends_y = 99u; break;
        case 14: c.min_zoom = 0.0; break;
        case 15: c.min_zoom = 20.0; break;
        case 16: c.max_zoom = INFINITY; break;
        case 17: c.max_zoom = NAN; break;
        case 18: c.min_zoom_y = -1.0; break;
        case 19: c.max_zoom_y = 0.01; break;
        case 20: c.fit_zoom = 0.0; break;
        case 21: c.fit_room = NAN; break;
        case 22: c.fit_room = -1.0f; break;
        default: c.min_zoom = NAN; break;
        }
        view = lnv_rect(1.0f, 1.0f, 1.0f, 1.0f);
        LNV_CHECK_EQ_INT(lnv_scroll_area_set_zoom_content(g.ui, g.node, &c, &view), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK(view.w == 0.0f && view.x == 0.0f);
        LNV_CHECK(zm_state_(&g).view.w == z.view.w && zm_state_(&g).x == z.x && zm_state_(&g).zoom_x == 2.0);
    }
    c = g.says.c;
    LNV_CHECK_EQ_INT(lnv_scroll_area_set_zoom_content(g.ui, other, &c, NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_scroll_area_set_zoom_content(NULL, g.node, &c, NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_scroll_area_set_zoom_content(g.ui, g.node, NULL, NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_scroll_area_zoom_state(g.ui, other, &z), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_scroll_area_zoom_state(g.ui, g.node, NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_scroll_area_zoom_state(NULL, g.node, &z), LNV_ERR_INVALID_ARGUMENT);
    z.size = 8u;
    LNV_CHECK_EQ_INT(lnv_scroll_area_zoom_state(g.ui, g.node, &z), LNV_ERR_INVALID_ARGUMENT);
    z = zm_state_(&g);
    LNV_CHECK_EQ_INT(lnv_scroll_area_zoom_by(g.ui, g.node, lnv_vec2(0.0f, 0.0f), 0.0, 1.0, false), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_scroll_area_zoom_by(g.ui, g.node, lnv_vec2(0.0f, 0.0f), 1.0, NAN, false), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_scroll_area_zoom_by(g.ui, g.node, lnv_vec2(INFINITY, 0.0f), 2.0, 2.0, false), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_scroll_area_zoom_by(g.ui, other, lnv_vec2(0.0f, 0.0f), 2.0, 2.0, false), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_scroll_area_zoom_by(NULL, g.node, lnv_vec2(0.0f, 0.0f), 2.0, 2.0, false), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_scroll_area_zoom_to(g.ui, g.node, INFINITY, 0.0, 1.0, 1.0, false), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_scroll_area_zoom_to(g.ui, g.node, 0.0, 0.0, 0.0, 1.0, false), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_scroll_area_zoom_to(g.ui, g.node, 0.0, 0.0, 1.0, INFINITY, false), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_scroll_area_zoom_to(NULL, g.node, 0.0, 0.0, 1.0, 1.0, false), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_scroll_area_zoom_to_show(g.ui, g.node, 0.0, 0.0, -1.0, 1.0, false), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_scroll_area_zoom_to_show(g.ui, g.node, 0.0, 0.0, INFINITY, 1.0, false), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_scroll_area_zoom_to_show(NULL, g.node, 0.0, 0.0, 1.0, 1.0, false), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(zm_state_(&g).x == z.x && zm_state_(&g).zoom_x == 2.0);
    { /* of a later version, with more behind it */
        struct {
            LnvZoomContent c;
            double more[8];
        } later;
        struct {
            LnvZoomState s;
            uint64_t more[4];
        } answer;
        memset(&later, 0x5A, sizeof(later));
        later.c = g.says.c;
        later.c.size = (uint32_t)sizeof(later);
        later.c.area = lnv_rect(0.0f, 0.0f, 400.0f, 300.0f);
        LNV_CHECK_OK(lnv_scroll_area_set_zoom_content(g.ui, g.node, &later.c, &view));
        LNV_CHECK(view.w == 400.0f);
        memset(&answer, 0x5A, sizeof(answer));
        answer.s.size = (uint32_t)sizeof(answer);
        LNV_CHECK_OK(lnv_scroll_area_zoom_state(g.ui, g.node, &answer.s));
        LNV_CHECK(answer.s.size == sizeof(answer) && answer.s.zoom_x == 2.0 && answer.more[0] == 0x5A5A5A5A5A5A5A5Aull);
    }
    lnv_node_destroy(g.ui, g.node);
    LNV_CHECK_EQ_INT(lnv_scroll_area_zoom_state(g.ui, g.node, &z), LNV_ERR_STALE_HANDLE);
    LNV_CHECK_EQ_INT(lnv_scroll_area_zoom_by(g.ui, g.node, lnv_vec2(0.0f, 0.0f), 2.0, 2.0, false), LNV_ERR_STALE_HANDLE);
    LNV_CHECK_EQ_INT(lnv_scroll_area_zoom_to(g.ui, g.node, 0.0, 0.0, 1.0, 1.0, false), LNV_ERR_STALE_HANDLE);
    zm_close_(&g);
}

static void test_zoom_out_of_memory(void)
{
    static ZmRig_ g;
    int fail;
    for (fail = 0; fail < 2; ++fail) { /* what all of them share, and what each one has */
        LnvZoomContent c;
        LnvRect view = {1.0f, 1.0f, 1.0f, 1.0f};
        LNV_REQUIRE(zm_begin_(&g, 0.0, 0.0, 1000.0, 600.0, LNV_ZOOM_ENDS_FREE));
        g.says.plain = true;
        zm_frame_(&g, ZM_FRAME);
        LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, 200.0, 100.0, false));
        c = g.says.c;
        c.area = lnv_rect(0.0f, 0.0f, 400.0f, 300.0f);
        lnv_tracking_allocator_fail_after(&g.ta, fail);
        LNV_CHECK_EQ_INT(lnv_scroll_area_set_zoom_content(g.ui, g.node, &c, &view), LNV_ERR_OUT_OF_MEMORY);
        lnv_tracking_allocator_fail_after(&g.ta, fail);
        LNV_CHECK_EQ_INT(lnv_scroll_area_zoom_by(g.ui, g.node, lnv_vec2(0.0f, 0.0f), 2.0, 2.0, false), fail == 0 ? LNV_ERR_OUT_OF_MEMORY : LNV_OK);
        lnv_tracking_allocator_fail_after(&g.ta, -1);
        LNV_CHECK(view.w == 0.0f && zm_state_(&g).x == 200.0 && zm_state_(&g).zoom_x == 1.0);
        zm_wheel_(&g, 100.0f, 100.0f, 0.0f, -10.0f, LNV_WHEEL_PRECISE, 0u);
        (void)zm_settle_(&g);
        LNV_CHECK(zm_state_(&g).y == 110.0);
        g.says.plain = false;
        lnv_node_invalidate_layout(g.ui, g.node);
        zm_frame_(&g, ZM_FRAME);
        LNV_CHECK(g.says.set == LNV_OK && zm_scroll_(&g).pos_x == 200.0);
        LNV_CHECK_OK(lnv_scroll_area_zoom_by(g.ui, g.node, lnv_vec2(0.0f, 0.0f), 2.0, 2.0, false));
        LNV_CHECK(zm_state_(&g).zoom_x == 2.0 * (fail == 0 ? 1.0 : 2.0));
        zm_close_(&g);
    }
}

/* A handler destroys it, or another one, wherever it hears of something. */
static void test_zoom_destroyed(void)
{
    static ZmRig_ g;
    int i;
    for (i = 0; i < 8; ++i) {
        LnvNode other;
        LNV_REQUIRE(zm_begin_(&g, 0.0, 0.0, 1000.0, 600.0, LNV_ZOOM_ENDS_FREE));
        other = zm_make_(&g, lnv_ui_root(g.ui), g.cls, 50.0f, 50.0f);
        zm_frame_(&g, ZM_FRAME);
        LNV_CHECK_OK(lnv_scroll_area_zoom_by(g.ui, other, lnv_vec2(0.0f, 0.0f), 3.0, 3.0, true));
        zm_frame_(&g, ZM_FRAME);
        g.says.victim = i % 2 == 0 ? g.node : other;
        g.says.destroy = LNV_UI_EVENT_SCROLL;
        switch (i / 2) {
        case 0: {
            const LnvResult r = lnv_scroll_area_zoom_to(g.ui, g.node, 10.0, 10.0, 2.0, 2.0, false);
            LNV_CHECK_EQ_INT(r, i % 2 == 0 ? LNV_ERR_STALE_HANDLE : LNV_OK);
            break;
        }
        case 1: LNV_CHECK_OK(lnv_scroll_area_zoom_to(g.ui, g.node, 10.0, 10.0, 2.0, 2.0, true)); break;
        case 2:
            zm_pinch_(&g, LNV_GESTURE_BEGIN, 100.0f, 100.0f, 1.0f);
            zm_pinch_(&g, LNV_GESTURE_UPDATE, 100.0f, 100.0f, 1.5f);
            zm_pinch_(&g, LNV_GESTURE_UPDATE, 100.0f, 100.0f, 1.5f);
            zm_pinch_(&g, LNV_GESTURE_END, 100.0f, 100.0f, 1.0f);
            break;
        default: zm_wheel_(&g, 100.0f, 100.0f, 0.0f, 5.0f, LNV_WHEEL_PRECISE, LNV_MOD_CTRL); break;
        }
        (void)zm_settle_(&g);
        LNV_CHECK(lnv_ui_get_node_(g.ui, g.says.victim) == NULL);
        LNV_CHECK(lnv_ui_get_node_(g.ui, i % 2 == 0 ? other : g.node) != NULL);
        zm_close_(&g);
    }
}

/* The window where the content is moved is closed while the button is down: the left button works in the others all the same. */
static void test_zoom_window_goes(void)
{
    static ZmRig_ g;
    int how;
    for (how = 0; how < 3; ++how) {
        LnvUiViewportMetrics m = lnv_ui_viewport_metrics_default();
        LnvViewportId other = 0u;
        LnvNode panel, away;
        LnvEvent ev;
        double x;
        LNV_REQUIRE(zm_begin_(&g, 0.0, 0.0, 1000.0, 600.0, LNV_ZOOM_ENDS_FREE));
        g.says.c.flags |= LNV_ZOOM_LEFT_DRAG;
        LNV_CHECK_OK(lnv_node_create(g.ui, LNV_WIDGET_PANEL, &panel));
        m.width = 400.0f;
        m.height = 300.0f;
        LNV_REQUIRE(lnv_ui_viewport_create_(g.ui, panel, "Two", lnv_rect(0.0f, 0.0f, 400.0f, 300.0f), &m, &other) == LNV_OK);
        away = zm_make_(&g, panel, g.cls, 400.0f, 300.0f);
        zm_frame_(&g, ZM_FRAME);
        zm_frame_(&g, ZM_FRAME);
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_POINTER_DOWN;
        ev.timestamp_ns = g.t;
        ev.u.pointer.button = how == 0 ? LNV_BUTTON_MIDDLE : LNV_BUTTON_LEFT;
        ev.u.pointer.buttons = LNV_BUTTON_MASK(ev.u.pointer.button);
        ev.u.pointer.clicks = 1u;
        ev.u.pointer.x = ev.u.pointer.y = 100.0f;
        LNV_CHECK_OK(lnv_ui_push_event_viewport(g.ui, other, &ev));
        ev.type = LNV_EVENT_POINTER_MOVE;
        ev.u.pointer.button = LNV_BUTTON_NONE;
        ev.u.pointer.x = 60.0f;
        if (how < 2) LNV_CHECK_OK(lnv_ui_push_event_viewport(g.ui, other, &ev));
        zm_frame_(&g, ZM_FRAME);
        if (how == 2) LNV_CHECK_OK(lnv_node_detach(g.ui, away)); /* it is pressed still, and nothing has moved yet */
        LNV_CHECK_OK(lnv_ui_viewport_destroy_(g.ui, other, false));
        lnv_node_destroy(g.ui, panel);
        zm_frame_(&g, ZM_FRAME);
        x = zm_state_(&g).x;
        zm_down_(&g, LNV_BUTTON_LEFT, 200.0f, 100.0f);
        zm_move_(&g, 150.0f, 100.0f);
        zm_frame_(&g, ZM_FRAME);
        LNV_CHECK(zm_state_(&g).x == x + 50.0);
        zm_up_(&g, LNV_BUTTON_LEFT, 150.0f, 100.0f);
        if (how == 2) lnv_node_destroy(g.ui, away);
        zm_close_(&g);
    }
}

/* lnv_ui_dispatch can be called with anything. */
static void test_zoom_odd_pinch(void)
{
    static ZmRig_ g;
    static const float scales[] = {NAN, 0.0f, -1.0f, INFINITY};
    LnvPinchEventArgs a;
    uint32_t i;
    LNV_REQUIRE(zm_begin_(&g, 0.0, 0.0, 1000.0, 600.0, LNV_ZOOM_ENDS_FREE));
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK_OK(lnv_ui_dispatch(g.ui, g.node, LNV_UI_EVENT_PINCH, NULL));
    memset(&a, 0, sizeof(a));
    a.phase = LNV_GESTURE_UPDATE;
    a.center = lnv_vec2(100.0f, 100.0f);
    for (i = 0u; i < LNV_ARRAY_COUNT(scales); ++i) {
        a.scale = scales[i];
        LNV_CHECK_OK(lnv_ui_dispatch(g.ui, g.node, LNV_UI_EVENT_PINCH, &a));
        LNV_CHECK(zm_state_(&g).zoom_x == 1.0 && zm_state_(&g).x == 0.0);
    }
    a.scale = 1.5f;
    a.center.x = NAN;
    LNV_CHECK_OK(lnv_ui_dispatch(g.ui, g.node, LNV_UI_EVENT_PINCH, &a));
    LNV_CHECK(zm_state_(&g).zoom_x == 1.0);
    zm_close_(&g);
}

/* An application that knows of two fingers in another way sends all of a pinch, over several frames. */
static void test_zoom_pinch_of_the_application(void)
{
    static ZmRig_ g;
    LnvPinchEventArgs a;
    int i;
    for (i = 0; i < 2; ++i) { /* 1: the class does not want it any more before the end */
        LNV_REQUIRE(zm_begin_(&g, 0.0, 0.0, 1000.0, 600.0, LNV_ZOOM_ENDS_NONE));
        zm_frame_(&g, ZM_FRAME);
        memset(&a, 0, sizeof(a));
        a.phase = LNV_GESTURE_BEGIN;
        a.scale = 1.0f;
        a.center = lnv_vec2(100.0f, 100.0f);
        LNV_CHECK_OK(lnv_ui_dispatch(g.ui, g.node, LNV_UI_EVENT_PINCH, &a));
        zm_frame_(&g, ZM_FRAME);
        a.phase = LNV_GESTURE_UPDATE;
        a.center = lnv_vec2(150.0f, 120.0f);
        LNV_CHECK_OK(lnv_ui_dispatch(g.ui, g.node, LNV_UI_EVENT_PINCH, &a));
        zm_frame_(&g, ZM_FRAME);
        LNV_CHECK(zm_state_(&g).x == -50.0 && zm_state_(&g).y == -20.0 && zm_state_(&g).moving);
        a.scale = 1.37f;
        LNV_CHECK_OK(lnv_ui_dispatch(g.ui, g.node, LNV_UI_EVENT_PINCH, &a));
        if (i == 1) {
            g.says.c.flags &= ~LNV_ZOOM_PINCH;
            lnv_node_invalidate_layout(g.ui, g.node);
        }
        zm_frame_(&g, ZM_FRAME);
        LNV_CHECK(zm_state_(&g).moving);
        a.phase = LNV_GESTURE_END;
        a.scale = 1.0f;
        LNV_CHECK_OK(lnv_ui_dispatch(g.ui, g.node, LNV_UI_EVENT_PINCH, &a));
        (void)zm_settle_(&g);
        LNV_CHECK(!zm_state_(&g).moving);
        ZM_NEAR(zm_state_(&g).zoom_x, (double)1.37f, 1e-9);
        zm_close_(&g);
    }
}

/* The class does not want two fingers any more while they are down: it comes to rest on whole pixels all the same. */
static void test_zoom_pinch_is_switched_off(void)
{
    static ZmRig_ g;
    LNV_REQUIRE(zm_begin_(&g, 0.0, 0.0, 1000.0, 600.0, LNV_ZOOM_ENDS_FREE));
    zm_frame_(&g, ZM_FRAME);
    zm_pinch_(&g, LNV_GESTURE_BEGIN, 100.0f, 100.0f, 1.0f);
    zm_pinch_(&g, LNV_GESTURE_UPDATE, 100.0f, 100.0f, 1.37f);
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK(zm_state_(&g).moving);
    g.says.c.flags &= ~LNV_ZOOM_PINCH;
    lnv_node_invalidate_layout(g.ui, g.node);
    zm_frame_(&g, ZM_FRAME);
    zm_pinch_(&g, LNV_GESTURE_END, 100.0f, 100.0f, 1.0f);
    (void)zm_settle_(&g);
    LNV_CHECK(!zm_state_(&g).moving);
    zm_close_(&g);
}

/* So far in one go that the zooms in between are lost in the sum. */
static void test_zoom_very_far(void)
{
    static ZmRig_ g;
    LNV_REQUIRE(zm_begin_(&g, 0.0, 0.0, 1000.0, 600.0, LNV_ZOOM_ENDS_HARD));
    g.says.c.min_zoom = 1e-9;
    g.says.c.max_zoom = 1e9;
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK_OK(lnv_scroll_area_zoom_to(g.ui, g.node, 0.0, 0.0, 1e-9, 1e-9, false));
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK_OK(lnv_scroll_area_zoom_to(g.ui, g.node, 500.0, 300.0, 1e9, 1e9, true));
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK(isfinite(zm_state_(&g).x) && isfinite(zm_state_(&g).y));
    (void)zm_settle_(&g);
    LNV_CHECK(zm_state_(&g).zoom_x == 1e9 && fabs(zm_state_(&g).x - 500.0) < 1.0);
    zm_close_(&g);
}

/* A part of the content is a node, and is pulled outwards: the content does not become smaller under the pointer. */
static void test_zoom_child_is_pulled(void)
{
    static ZmRig_ g;
    LNV_REQUIRE(zm_begin_(&g, 0.0, 0.0, 1000.0, 600.0, LNV_ZOOM_ENDS_FREE));
    g.says.c.flags |= LNV_ZOOM_STICK_FIT;
    LNV_CHECK_OK(lnv_node_create(g.ui, LNV_WIDGET_BUTTON, &g.says.child));
    LNV_CHECK_OK(lnv_node_append(g.ui, g.node, g.says.child));
    g.says.child_rect = lnv_rect(0.0f, 0.0f, 400.0f, 300.0f);
    zm_frame_(&g, ZM_FRAME);
    zm_frame_(&g, ZM_FRAME);
    (void)zm_settle_(&g);
    {
        const double zoom = zm_state_(&g).zoom_x;
        LNV_CHECK(zoom < 1.0);
        zm_down_(&g, LNV_BUTTON_LEFT, 100.0f, 100.0f);
        zm_frame_(&g, ZM_FRAME);
        g.says.c.width = 2000.0;
        lnv_node_invalidate_layout(g.ui, g.node);
        zm_frame_(&g, ZM_FRAME);
        LNV_CHECK(zm_state_(&g).zoom_x == zoom);
        zm_up_(&g, LNV_BUTTON_LEFT, 100.0f, 100.0f);
    }
    zm_close_(&g);
}

/* ==== Dragging with the left button asks first =============================================== */

typedef struct ZmAsks_ {
    LnvNode child, other;     /* `other`: what a handler destroys */
    int how;
    uint32_t prepares, starts, moves, ends, cancels, outside;
} ZmAsks_;

static void zm_asks_(LnvUi *ui, LnvUiEvent *e, void *user)
{
    ZmAsks_ *a = (ZmAsks_ *)user;
    if (e->type == LNV_UI_EVENT_DRAG_PREPARE) a->prepares++;
    if (e->type == LNV_UI_EVENT_DRAG_START) a->starts++;
    if (e->type == LNV_UI_EVENT_DRAG_MOVE) a->moves++;
    if (e->type == LNV_UI_EVENT_DRAG_END) a->ends++;
    if (e->type == LNV_UI_EVENT_POINTER_CANCEL) a->cancels++;
    if ((e->type == LNV_UI_EVENT_DRAG_PREPARE && a->how == 0) || (e->type == LNV_UI_EVENT_DRAG_START && a->how == 1)) {
        LnvUiDragDesc d = lnv_ui_drag_desc_default();
        d.allowed = LNV_DRAG_ACTION_MOVE;
        d.flags = LNV_UI_DRAG_STAY_INSIDE;
        LNV_CHECK_OK(lnv_ui_start_drag(ui, e->current, &d));
    }
    if (e->type == LNV_UI_EVENT_DRAG_START && a->how == 2) e->handled = true;
    if (e->type == LNV_UI_EVENT_DRAG_START && a->how == 3) LNV_CHECK_OK(lnv_node_capture_pointer(ui, e->current, 0u));
    if (e->type == LNV_UI_EVENT_DRAG_START && a->how == 5) lnv_node_destroy(ui, a->other);
    if (e->type == LNV_UI_EVENT_POINTER_CANCEL && a->how == 6) lnv_node_destroy(ui, a->other);
    if (e->type == LNV_UI_EVENT_POINTER_DOWN && a->how == 7) LNV_CHECK_OK(lnv_node_capture_pointer(ui, e->current, 0u));
}

static void zm_outside_(LnvUi *ui, LnvUiEvent *e, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(e);
    ((ZmAsks_ *)user)->outside++;
}

/* A pin on a map: who wants to drag what is under the pointer has it, and the map moves if nobody does. */
static void test_zoom_left_drag_asks(void)
{
    static const LnvUiEventType types[] = {LNV_UI_EVENT_DRAG_PREPARE, LNV_UI_EVENT_DRAG_START, LNV_UI_EVENT_DRAG_MOVE,
                                           LNV_UI_EVENT_DRAG_END, LNV_UI_EVENT_POINTER_CANCEL, LNV_UI_EVENT_POINTER_DOWN};
    static ZmRig_ g;
    int how; /* 0: starts a drag when it is asked; 1: in onDragStart; 2: handles that; 3: captures; 4: nothing; 5, 6: the map goes; 7: has
              * captured when it was pressed */
    for (how = 0; how < 8; ++how) {
        ZmAsks_ a;
        uint32_t i;
        memset(&a, 0, sizeof(a));
        a.how = how;
        LNV_REQUIRE(zm_begin_(&g, 0.0, 0.0, 1000.0, 600.0, LNV_ZOOM_ENDS_NONE));
        g.says.c.flags |= LNV_ZOOM_LEFT_DRAG;
        if (how != 2) LNV_CHECK_OK(lnv_ui_enable_drag_drop(g.ui, NULL));
        LNV_CHECK_OK(lnv_node_create(g.ui, LNV_WIDGET_PANEL, &a.child));
        LNV_CHECK_OK(lnv_node_append(g.ui, g.node, a.child));
        a.other = g.node;
        g.says.child = a.child;
        g.says.child_rect = lnv_rect(50.0f, 50.0f, 100.0f, 100.0f);
        for (i = 0u; i < LNV_ARRAY_COUNT(types); ++i) LNV_CHECK_OK(lnv_node_on(g.ui, a.child, types[i], 0u, zm_asks_, &a, NULL));
        LNV_CHECK_OK(lnv_node_on(g.ui, lnv_ui_root(g.ui), LNV_UI_EVENT_DRAG_START, 0u, zm_outside_, &a, NULL));
        zm_frame_(&g, ZM_FRAME);
        zm_down_(&g, LNV_BUTTON_LEFT, 100.0f, 100.0f);
        zm_move_(&g, 80.0f, 130.0f);
        zm_frame_(&g, ZM_FRAME);
        zm_move_(&g, 70.0f, 140.0f);
        zm_frame_(&g, ZM_FRAME);
        LNV_CHECK_EQ_U64(a.starts, how == 0 ? 0u : 1u);
        if (how != 2) LNV_CHECK_EQ_U64(a.prepares, 1u);
        if (how == 5 || how == 6) {
            LNV_CHECK(!lnv_node_is_valid(g.ui, g.node));
            zm_up_(&g, LNV_BUTTON_LEFT, 70.0f, 140.0f);
            zm_frame_(&g, ZM_FRAME);
            zm_close_(&g);
            continue;
        }
        if (how == 4) {
            LNV_CHECK(zm_state_(&g).panning && zm_state_(&g).x == 30.0 && zm_state_(&g).y == -40.0);
            LNV_CHECK(a.cancels == 1u && a.ends == 1u && a.moves == 0u); /* it was no click, and it is not dragged */
        } else {
            LNV_CHECK(!zm_state_(&g).panning && zm_state_(&g).x == 0.0 && zm_state_(&g).y == 0.0);
        }
        if (how == 0 || how == 1) LNV_CHECK(g.ui->drag->has_pointer);
        if (how == 2) LNV_CHECK(a.moves == 1u && a.cancels == 0u);
        LNV_CHECK_EQ_U64(a.outside, how == 7 ? 1u : 0u); /* the map has it, or the pin: nobody further out. 7: it was never the map's */
        zm_up_(&g, LNV_BUTTON_LEFT, 70.0f, 140.0f);
        zm_frame_(&g, ZM_FRAME);
        (void)zm_settle_(&g);
        if (how == 2) LNV_CHECK_EQ_U64(a.ends, 1u);
        LNV_CHECK(!zm_state_(&g).panning);
        /* And beside it the map can be moved. */
        a.how = 4;
        zm_down_(&g, LNV_BUTTON_LEFT, 300.0f, 250.0f);
        zm_move_(&g, 280.0f, 250.0f);
        zm_frame_(&g, ZM_FRAME);
        LNV_CHECK(zm_state_(&g).panning && zm_state_(&g).x == (how == 4 ? 50.0 : 20.0));
        zm_up_(&g, LNV_BUTTON_LEFT, 280.0f, 250.0f);
        zm_frame_(&g, ZM_FRAME);
        zm_close_(&g);
    }
}

/* A pen is held still on the map while the mouse drags something else: that is not about the map. */
static void test_zoom_other_pointer_drags(void)
{
    static ZmRig_ g;
    LnvEvent ev;
    LNV_REQUIRE(zm_begin_(&g, 0.0, 0.0, 1000.0, 600.0, LNV_ZOOM_ENDS_NONE));
    g.says.c.flags |= LNV_ZOOM_LEFT_DRAG;
    zm_frame_(&g, ZM_FRAME);
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_POINTER_DOWN;
    ev.timestamp_ns = g.t;
    ev.u.pointer.pointer_type = LNV_POINTER_PEN;
    ev.u.pointer.pointer_id = 5u;
    ev.u.pointer.button = LNV_BUTTON_LEFT;
    ev.u.pointer.buttons = LNV_BUTTON_MASK(LNV_BUTTON_LEFT);
    ev.u.pointer.clicks = 1u;
    ev.u.pointer.x = ev.u.pointer.y = 100.0f;
    LNV_CHECK_OK(lnv_ui_push_event(g.ui, &ev));
    zm_down_(&g, LNV_BUTTON_LEFT, 500.0f, 350.0f); /* beside it */
    zm_move_(&g, 450.0f, 350.0f);
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK(!zm_state_(&g).panning && g.says.heard[LNV_UI_EVENT_DRAG_START] == 0u);
    zm_up_(&g, LNV_BUTTON_LEFT, 450.0f, 350.0f);
    ev.type = LNV_EVENT_POINTER_MOVE;
    ev.u.pointer.button = LNV_BUTTON_NONE;
    ev.u.pointer.x = 60.0f;
    LNV_CHECK_OK(lnv_ui_push_event(g.ui, &ev));
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK(zm_state_(&g).panning && zm_state_(&g).x == 40.0); /* and the pen still can */
    ev.type = LNV_EVENT_POINTER_UP;
    ev.u.pointer.button = LNV_BUTTON_LEFT;
    ev.u.pointer.buttons = 0u;
    LNV_CHECK_OK(lnv_ui_push_event(g.ui, &ev));
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK(!zm_state_(&g).panning);
    zm_close_(&g);
}

/* A finger that comes down on it does not wait for anything: that would keep the mouse from moving it from then on. */
static void test_zoom_finger_then_mouse(void)
{
    static ZmRig_ g;
    LNV_REQUIRE(zm_begin_(&g, 0.0, 0.0, 1000.0, 600.0, LNV_ZOOM_ENDS_NONE));
    g.says.c.flags |= LNV_ZOOM_LEFT_DRAG;
    zm_frame_(&g, ZM_FRAME);
    zm_finger_(&g, LNV_EVENT_POINTER_DOWN, 7u, 200.0f, 150.0f);
    zm_frame_(&g, ZM_FRAME);
    zm_finger_(&g, LNV_EVENT_POINTER_UP, 7u, 200.0f, 150.0f);
    zm_frame_(&g, ZM_FRAME);
    zm_down_(&g, LNV_BUTTON_LEFT, 200.0f, 150.0f);
    zm_move_(&g, 160.0f, 150.0f);
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK(zm_state_(&g).panning && zm_state_(&g).x == 40.0);
    zm_up_(&g, LNV_BUTTON_LEFT, 160.0f, 150.0f);
    zm_frame_(&g, ZM_FRAME);
    zm_close_(&g);
}

/* Another window loses the focus: nothing has happened to the button that is held here. */
static void test_zoom_other_window_blurs(void)
{
    static ZmRig_ g;
    LnvUiViewportMetrics m = lnv_ui_viewport_metrics_default();
    LnvViewportId other = 0u;
    LnvNode panel;
    LnvEvent ev;
    LNV_REQUIRE(zm_begin_(&g, 0.0, 0.0, 1000.0, 600.0, LNV_ZOOM_ENDS_FREE));
    LNV_CHECK_OK(lnv_node_create(g.ui, LNV_WIDGET_PANEL, &panel));
    m.width = 400.0f;
    m.height = 300.0f;
    LNV_REQUIRE(lnv_ui_viewport_create_(g.ui, panel, "Two", lnv_rect(0.0f, 0.0f, 400.0f, 300.0f), &m, &other) == LNV_OK);
    zm_frame_(&g, ZM_FRAME);
    zm_down_(&g, LNV_BUTTON_MIDDLE, 200.0f, 150.0f);
    zm_move_(&g, 190.0f, 150.0f);
    zm_frame_(&g, ZM_FRAME);
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_WINDOW_FOCUS_LOST;
    ev.timestamp_ns = g.t;
    LNV_CHECK_OK(lnv_ui_push_event_viewport(g.ui, other, &ev));
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK(zm_state_(&g).panning);
    zm_move_(&g, 170.0f, 150.0f);
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK(zm_state_(&g).x == 30.0);
    zm_window_(&g, false); /* and this one */
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK(!zm_state_(&g).panning);
    LNV_CHECK_OK(lnv_ui_viewport_destroy_(g.ui, other, false));
    lnv_node_destroy(g.ui, panel);
    zm_close_(&g);
}

/* ==== The wheel ============================================================================== */

static uint32_t zm_two_(const LnvListModel *m)
{
    LNV_UNUSED(m);
    return 2u;
}

static uint64_t zm_two_key_(const LnvListModel *m, uint32_t index)
{
    LNV_UNUSED(m);
    return 1u + (uint64_t)index;
}

static LnvResult zm_two_subscribe_(LnvListModel *m, LnvListModelChangedFn fn, void *user, uint64_t *out_token)
{
    LNV_UNUSED(m);
    LNV_UNUSED(fn);
    LNV_UNUSED(user);
    *out_token = 1u;
    return LNV_OK;
}

static void zm_two_unsubscribe_(LnvListModel *m, uint64_t token)
{
    LNV_UNUSED(m);
    LNV_UNUSED(token);
}

static LnvResult zm_two_create_(LnvUi *ui, uint32_t view_type, void *user, LnvNode *out_item)
{
    LNV_UNUSED(view_type);
    LNV_UNUSED(user);
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_STACK, out_item));
    return lnv_node_set_length(ui, *out_item, LNV_PROP_WIDTH, lnv_length_dp(65.0f));
}

static void zm_two_bind_(LnvUi *ui, LnvNode item, const LnvListModel *m, uint32_t index, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(item);
    LNV_UNUSED(m);
    LNV_UNUSED(index);
    LNV_UNUSED(user);
}

/* A ListView that lies on its side, 100 wide with 130 in it. */
static LnvNode zm_side_list_(ZmRig_ *g)
{
    static LnvListModelVtbl vtbl;
    static LnvListModel model;
    LnvListViewDelegate del = lnv_list_view_delegate_default();
    const LnvNode list = zm_make_(g, g->node, LNV_WIDGET_LIST_VIEW, 100.0f, 100.0f);
    vtbl.size = (uint32_t)sizeof(vtbl);
    vtbl.count = zm_two_;
    vtbl.item_key = zm_two_key_;
    vtbl.subscribe = zm_two_subscribe_;
    vtbl.unsubscribe = zm_two_unsubscribe_;
    model.vtbl = &vtbl;
    del.create_item = zm_two_create_;
    del.bind_item = zm_two_bind_;
    LNV_CHECK_OK(lnv_node_set_float(g->ui, list, LNV_PROP_ESTIMATED_ITEM_EXTENT, 65.0f));
    LNV_CHECK_OK(lnv_node_set_enum(g->ui, list, LNV_PROP_SCROLL_BAR_VISIBILITY, LNV_PROP_SCROLL_BAR_VISIBILITY_NEVER));
    LNV_CHECK_OK(lnv_node_set_enum(g->ui, list, LNV_PROP_ORIENTATION, LNV_PROP_ORIENTATION_HORIZONTAL));
    LNV_CHECK_OK(lnv_list_view_set_delegate(g->ui, list, &del));
    LNV_CHECK_OK(lnv_list_view_set_model(g->ui, list, &model));
    return list;
}

/* The end of a list in it: who scrolls on there does not want to zoom, nor to move the canvas away from under the pointer. */
static void test_zoom_list_at_its_end(void)
{
    static ZmRig_ g;
    LnvNode page, list, inner;
    LnvValue v;
    LnvZoomState z;
    int what; /* 0: a list; 1: there is nothing to scroll in it; 2: only to the side, and the wheel does not do that; 3 to 5: areas; 6: a
              * list on its side, where the wheel turns as well */
    for (what = 0; what < 7; ++what) {
        static ZmSays_ other;
        const bool zooms = what == 1 || what == 2 || what == 5;
        LNV_REQUIRE(zm_begin_(&g, 0.0, 0.0, 1000.0, 600.0, LNV_ZOOM_ENDS_FREE));
        g.says.c.flags |= LNV_ZOOM_WHEEL;
        page = zm_make_(&g, lnv_ui_root(g.ui), LNV_WIDGET_SCROLL_VIEW, 500.0f, 200.0f);
        LNV_CHECK_OK(lnv_node_detach(g.ui, g.node));
        LNV_CHECK_OK(lnv_node_append(g.ui, page, g.node)); /* 300 high, in 200 */
        if (what < 3) {
            list = zm_make_(&g, g.node, LNV_WIDGET_SCROLL_VIEW, 100.0f, 100.0f);
            inner = zm_make_(&g, list, LNV_WIDGET_STACK, what == 2 ? 400.0f : 90.0f, what == 0 ? 130.0f : 90.0f);
            LNV_UNUSED(inner);
            if (what == 2) LNV_CHECK_OK(lnv_node_set_enum(g.ui, list, LNV_PROP_SCROLL_X, LNV_PROP_SCROLL_X_AUTO));
        } else if (what == 6) {
            list = zm_side_list_(&g);
        } else { /* 3: to the side, where a wheel turns by itself; 4: it always goes to the side; 5: it does, but there is only up and down */
            memset(&other, 0, sizeof(other));
            other.c = lnv_zoom_content_default();
            other.c.flags = what == 3 ? 0u : LNV_SCROLL_WHEEL_SIDEWAYS;
            other.c.ends_x = other.c.ends_y = LNV_ZOOM_ENDS_HARD;
            other.c.width = what == 5 ? 100.0 : 130.0;
            other.c.height = what == 3 ? 100.0 : 130.0;
            g.other = &other;
            list = zm_make_(&g, g.node, g.cls, 100.0f, 100.0f);
        }
        g.says.child = list;
        g.says.child_rect = lnv_rect(200.0f, 20.0f, 100.0f, 100.0f);
        zm_frame_(&g, ZM_FRAME);
        (void)zm_settle_(&g);
        if (!zooms) {
            zm_wheel_(&g, 250.0f, 70.0f, 0.0f, -1.0f, 0u, 0u); /* to the end */
            (void)zm_settle_(&g);
            LNV_CHECK_OK(lnv_node_get(g.ui, page, LNV_PROP_SCROLL_OFFSET, &v));
            LNV_CHECK(zm_state_(&g).zoom_x == 1.0 && v.u.vec2.y == 0.0f);
        }
        zm_wheel_(&g, 250.0f, 70.0f, 0.0f, -1.0f, 0u, 0u); /* and on */
        (void)zm_settle_(&g);
        z = zm_state_(&g);
        LNV_CHECK_OK(lnv_node_get(g.ui, page, LNV_PROP_SCROLL_OFFSET, &v));
        if (zooms) {
            ZM_NEAR(z.zoom_x, 1.0 / ZM_STEP, 1e-12);
            LNV_CHECK(v.u.vec2.y == 0.0f);
        } else {
            LNV_CHECK(z.zoom_x == 1.0 && z.x == 0.0 && z.y == 0.0);
            LNV_CHECK(v.u.vec2.y == 48.0f); /* what is around it all goes on */
            v.u.vec2.y = 0.0f;
            LNV_CHECK_OK(lnv_node_set(g.ui, page, LNV_PROP_SCROLL_OFFSET, &v));
            (void)zm_settle_(&g);
            zm_wheel_(&g, 250.0f, 70.0f, 0.0f, -1.0f, 0u, LNV_MOD_CTRL); /* with Ctrl it zooms everywhere */
            (void)zm_settle_(&g);
            ZM_NEAR(zm_state_(&g).zoom_x, 1.0 / ZM_STEP, 1e-12);
        }
        zm_close_(&g);
    }
}

/* A touchpad that says "120 DIP": that is not more than a notch. */
static void test_zoom_large_unit(void)
{
    static const float units[] = {24.0f, 48.0f, 120.0f};
    static ZmRig_ g;
    uint32_t i;
    for (i = 0u; i < LNV_ARRAY_COUNT(units); ++i) {
        LnvEvent ev;
        LNV_REQUIRE(zm_begin_(&g, 0.0, 0.0, 1000.0, 600.0, LNV_ZOOM_ENDS_FREE));
        zm_frame_(&g, ZM_FRAME);
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_POINTER_WHEEL;
        ev.timestamp_ns = g.t;
        ev.u.pointer.x = ev.u.pointer.y = 100.0f;
        ev.u.pointer.wheel_y = 1.0f;
        ev.u.pointer.wheel_flags = LNV_WHEEL_PRECISE;
        ev.u.pointer.wheel_unit_dip = units[i];
        ev.u.pointer.mods = LNV_MOD_CTRL;
        LNV_CHECK_OK(lnv_ui_push_event(g.ui, &ev));
        (void)zm_settle_(&g);
        ZM_NEAR(zm_state_(&g).zoom_x, i == 0u ? sqrt(ZM_STEP) : ZM_STEP, 1e-12);
        zm_close_(&g);
    }
}

/* ==== A map in something that can be dragged itself ========================================== */

static ZmRig_ *g_zm_row_of;

static uint32_t zm_one_(const LnvListModel *m)
{
    LNV_UNUSED(m);
    return 1u;
}

static LnvResult zm_map_create_(LnvUi *ui, uint32_t view_type, void *user, LnvNode *out_item)
{
    LNV_UNUSED(view_type);
    LNV_UNUSED(user);
    g_zm_says = &g_zm_row_of->says;
    LNV_CHECK_OK(lnv_node_create(ui, g_zm_row_of->cls, out_item));
    g_zm_row_of->node = *out_item;
    return lnv_node_set_length(ui, *out_item, LNV_PROP_HEIGHT, lnv_length_dp(300.0f));
}

/* Only what is in the map is asked first: a card that it is on, or a list whose rows can be moved, is dragged beside it. */
static void test_zoom_left_drag_in_a_card(void)
{
    static LnvListModelVtbl vtbl;
    static LnvListModel model;
    static ZmRig_ g;
    int how; /* 0: on a card; 1: a row of a list. Then the same without LNV_ZOOM_LEFT_DRAG */
    for (how = 0; how < 4; ++how) {
        const bool drags = how >= 2;
        ZmAsks_ a;
        LnvNode card;
        memset(&a, 0, sizeof(a));
        if ((how & 1) == 0) {
            LNV_REQUIRE(zm_begin_(&g, 0.0, 0.0, 1000.0, 600.0, LNV_ZOOM_ENDS_NONE));
            card = zm_make_(&g, lnv_ui_root(g.ui), LNV_WIDGET_STACK, 500.0f, 350.0f);
            LNV_CHECK_OK(lnv_node_append(g.ui, card, g.node));
            LNV_CHECK_OK(lnv_node_on(g.ui, card, LNV_UI_EVENT_DRAG_PREPARE, 0u, zm_asks_, &a, NULL)); /* a.how 0: it starts one */
        } else {
            LnvListViewDelegate del = lnv_list_view_delegate_default();
            LNV_REQUIRE(zm_open_(&g));
            g.says.c.width = 1000.0;
            g.says.c.height = 600.0;
            g.says.c.ends_x = g.says.c.ends_y = LNV_ZOOM_ENDS_NONE;
            g_zm_row_of = &g;
            vtbl.size = (uint32_t)sizeof(vtbl);
            vtbl.count = zm_one_;
            vtbl.item_key = zm_two_key_;
            vtbl.subscribe = zm_two_subscribe_;
            vtbl.unsubscribe = zm_two_unsubscribe_;
            model.vtbl = &vtbl;
            del.create_item = zm_map_create_;
            del.bind_item = zm_two_bind_;
            card = zm_make_(&g, lnv_ui_root(g.ui), LNV_WIDGET_LIST_VIEW, 500.0f, 350.0f);
            LNV_CHECK_OK(lnv_node_set_float(g.ui, card, LNV_PROP_ESTIMATED_ITEM_EXTENT, 300.0f));
            LNV_CHECK_OK(lnv_node_set_bool(g.ui, card, LNV_PROP_CAN_REORDER, true));
            LNV_CHECK_OK(lnv_list_view_set_delegate(g.ui, card, &del));
            LNV_CHECK_OK(lnv_list_view_set_model(g.ui, card, &model));
        }
        if (!drags) g.says.c.flags |= LNV_ZOOM_LEFT_DRAG;
        LNV_CHECK_OK(lnv_ui_enable_drag_drop(g.ui, NULL));
        zm_frame_(&g, ZM_FRAME);
        zm_frame_(&g, ZM_FRAME);
        zm_down_(&g, LNV_BUTTON_LEFT, 100.0f, 100.0f);
        zm_move_(&g, 80.0f, 130.0f);
        zm_frame_(&g, ZM_FRAME);
        LNV_CHECK_EQ_INT(zm_state_(&g).panning, !drags);
        LNV_CHECK_EQ_INT(g.ui->drag->has_pointer, drags);
        LNV_CHECK(drags ? zm_state_(&g).x == 0.0 : zm_state_(&g).x == 20.0 && zm_state_(&g).y == -30.0);
        zm_up_(&g, LNV_BUTTON_LEFT, 80.0f, 130.0f);
        zm_frame_(&g, ZM_FRAME);
        (void)zm_settle_(&g);
        zm_close_(&g);
    }
}

/* And the other way round: a list in the map whose rows can be moved. */
static void test_zoom_left_drag_a_row(void)
{
    static ZmRig_ g;
    LNV_REQUIRE(zm_begin_(&g, 0.0, 0.0, 1000.0, 600.0, LNV_ZOOM_ENDS_NONE));
    g.says.c.flags |= LNV_ZOOM_LEFT_DRAG;
    LNV_CHECK_OK(lnv_ui_enable_drag_drop(g.ui, NULL));
    g.says.child = zm_side_list_(&g);
    g.says.child_rect = lnv_rect(100.0f, 100.0f, 130.0f, 100.0f);
    LNV_CHECK_OK(lnv_node_set_bool(g.ui, g.says.child, LNV_PROP_CAN_REORDER, true));
    zm_frame_(&g, ZM_FRAME);
    zm_frame_(&g, ZM_FRAME);
    zm_down_(&g, LNV_BUTTON_LEFT, 120.0f, 150.0f);
    zm_move_(&g, 150.0f, 150.0f);
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK(!zm_state_(&g).panning && zm_state_(&g).x == 0.0 && g.ui->drag->has_pointer);
    zm_up_(&g, LNV_BUTTON_LEFT, 150.0f, 150.0f);
    zm_frame_(&g, ZM_FRAME);
    (void)zm_settle_(&g);
    zm_close_(&g);
}

/* ==== Numbers ================================================================================ */

/* Both axes by the same: they stop together, whichever is at its limit first. */
static void test_zoom_limit_of_either(void)
{
    static ZmRig_ g;
    int i;
    for (i = 0; i < 2; ++i) {
        LNV_REQUIRE(zm_begin_(&g, 0.0, 0.0, 1000.0, 600.0, LNV_ZOOM_ENDS_FREE));
        if (i == 0) {
            g.says.c.min_zoom_y = 0.5;
            g.says.c.max_zoom_y = 2.0;
        } else {
            g.says.c.min_zoom = 0.5;
            g.says.c.max_zoom = 2.0;
        }
        zm_frame_(&g, ZM_FRAME);
        LNV_CHECK_OK(lnv_scroll_area_zoom_by(g.ui, g.node, lnv_vec2(100.0f, 100.0f), 4.0, 4.0, false));
        LNV_CHECK(zm_state_(&g).zoom_x == 2.0 && zm_state_(&g).zoom_y == 2.0);
        LNV_CHECK_OK(lnv_scroll_area_zoom_by(g.ui, g.node, lnv_vec2(100.0f, 100.0f), 0.125, 0.125, false));
        LNV_CHECK(zm_state_(&g).zoom_x == 0.5 && zm_state_(&g).zoom_y == 0.5);
        zm_close_(&g);
    }
}

/* A timeline is zoomed only along its length: in equal times by equal factors, as anything else. */
static void test_zoom_one_axis_evenly(void)
{
    static ZmRig_ g;
    double in[60];
    int axis, way, i;
    for (axis = 0; axis < 2; ++axis) {
        for (way = 0; way < 2; ++way) {
            LNV_REQUIRE(zm_begin_(&g, 0.0, 0.0, 2000.0, 1500.0, LNV_ZOOM_ENDS_FREE));
            g.says.c.flags &= ~(axis == 0 ? LNV_ZOOM_Y : LNV_ZOOM_X);
            g.says.c.max_zoom = g.says.c.max_zoom_y = 100.0;
            zm_frame_(&g, ZM_FRAME);
            LNV_CHECK_OK(lnv_scroll_area_zoom_to(g.ui, g.node, NAN, NAN, axis == 0 && way != 0 ? 16.0 : NAN, axis != 0 && way != 0 ? 16.0 : NAN, false));
            (void)zm_settle_(&g);
            LNV_CHECK_OK(lnv_scroll_area_zoom_by(g.ui, g.node, lnv_vec2(NAN, NAN), axis != 0 ? 1.0 : way == 0 ? 16.0 : 1.0 / 16.0,
                                                 axis == 0 ? 1.0 : way == 0 ? 16.0 : 1.0 / 16.0, true));
            for (i = 0; i < 60; ++i) {
                double now;
                zm_frame_(&g, 8 * ZM_MS);
                now = axis == 0 ? zm_state_(&g).zoom_x : zm_state_(&g).zoom_y;
                if (way == 0) in[i] = now;
                else ZM_NEAR(in[i] * now, 16.0, 0.05);
            }
            zm_close_(&g);
        }
    }
}

/* Numbers that no content has are refused, and nothing changes; those that are just allowed do no harm. */
static void test_zoom_beyond_numbers(void)
{
    static const double bad[] = {1.1e30, -1.1e30, 1e300, -1e300, INFINITY, -INFINITY};
    static ZmRig_ g;
    uint32_t i;
    LNV_REQUIRE(zm_begin_(&g, 0.0, 0.0, 1000.0, 600.0, LNV_ZOOM_ENDS_NONE));
    zm_frame_(&g, ZM_FRAME);
    for (i = 0u; i < LNV_ARRAY_COUNT(bad); ++i) {
        const double b = bad[i];
        LNV_CHECK_EQ_INT(lnv_scroll_area_zoom_to(g.ui, g.node, b, 0.0, 1.0, 1.0, false), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_scroll_area_zoom_to(g.ui, g.node, 0.0, b, 1.0, 1.0, false), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_scroll_area_zoom_to(g.ui, g.node, 0.0, 0.0, b, 1.0, false), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_scroll_area_zoom_to(g.ui, g.node, 0.0, 0.0, 1.0, b, false), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_scroll_area_zoom_to_show(g.ui, g.node, b, 0.0, 10.0, 10.0, false), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_scroll_area_zoom_to_show(g.ui, g.node, 0.0, b, 10.0, 10.0, false), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_scroll_area_zoom_to_show(g.ui, g.node, 0.0, 0.0, b, 10.0, false), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_scroll_area_zoom_to_show(g.ui, g.node, 0.0, 0.0, 10.0, b, false), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_scroll_area_zoom_by(g.ui, g.node, lnv_vec2(0.0f, 0.0f), b, 1.0, false), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_scroll_area_zoom_by(g.ui, g.node, lnv_vec2(0.0f, 0.0f), 1.0, b, false), LNV_ERR_INVALID_ARGUMENT);
        if (fabs(b) < 1e38 || isinf(b)) {
            LNV_CHECK_EQ_INT(lnv_scroll_area_zoom_by(g.ui, g.node, lnv_vec2((float)b, 0.0f), 2.0, 2.0, false), LNV_ERR_INVALID_ARGUMENT);
            LNV_CHECK_EQ_INT(lnv_scroll_area_zoom_by(g.ui, g.node, lnv_vec2(0.0f, (float)b), 2.0, 2.0, false), LNV_ERR_INVALID_ARGUMENT);
        }
        LNV_CHECK(zm_state_(&g).zoom_x == 1.0 && zm_state_(&g).x == 0.0 && zm_state_(&g).y == 0.0);
    }
    LNV_CHECK_EQ_INT(lnv_scroll_area_zoom_to(g.ui, g.node, 0.0, 0.0, 1e-31, 1.0, false), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_scroll_area_zoom_by(g.ui, g.node, lnv_vec2(0.0f, 0.0f), 1e-31, 1.0, false), LNV_ERR_INVALID_ARGUMENT);
    for (i = 0u; i < 5u; ++i) { /* the limits of the content, too */
        const LnvZoomContent good = g.says.c;
        if (i == 0u) g.says.c.max_zoom = 1.1e30;
        if (i == 1u) g.says.c.max_zoom_y = INFINITY;
        if (i == 2u) g.says.c.min_zoom = 1e-31;
        if (i == 3u) g.says.c.min_zoom_y = 1e-31;
        if (i == 4u) g.says.c.fit_zoom = 1.1e30;
        lnv_node_invalidate_layout(g.ui, g.node);
        zm_frame_(&g, ZM_FRAME);
        LNV_CHECK_EQ_INT(g.says.set, LNV_ERR_INVALID_ARGUMENT);
        g.says.c = good;
    }
    g.says.c.min_zoom = g.says.c.min_zoom_y = 1e-30;
    g.says.c.max_zoom = g.says.c.max_zoom_y = 1e30;
    g.says.c.width = g.says.c.height = 1.0; /* the content at its largest is not beyond 1e30 either */
    lnv_node_invalidate_layout(g.ui, g.node);
    zm_frame_(&g, ZM_FRAME);
    LNV_CHECK_OK(g.says.set);
    for (i = 0u; i < 4u; ++i) {
        const double zoom = (i & 1u) != 0u ? 1e30 : 1e-30, at = (i & 2u) != 0u ? 1e30 : -1e30;
        LNV_CHECK_OK(lnv_scroll_area_zoom_to(g.ui, g.node, at, at, zoom, zoom, false));
        LNV_CHECK(isfinite(zm_state_(&g).x) && isfinite(zm_state_(&g).y) && zm_state_(&g).zoom_x == zoom);
        LNV_CHECK_OK(lnv_scroll_area_zoom_to_show(g.ui, g.node, at, at, 1e30, 1e30, true));
        zm_frame_(&g, ZM_FRAME);
        LNV_CHECK_OK(lnv_scroll_area_zoom_by(g.ui, g.node, lnv_vec2(1e30f * 0.99f, 0.0f), 1e30, 1e30, true));
        (void)zm_settle_(&g);
        LNV_CHECK(isfinite(zm_state_(&g).x) && isfinite(zm_state_(&g).y));
    }
    LNV_CHECK_OK(lnv_scroll_area_zoom_to(g.ui, g.node, 200.0, 150.0, 1.0, 1.0, false));
    LNV_CHECK(zm_state_(&g).zoom_x == 1.0 && zm_state_(&g).x == 0.0);
    zm_close_(&g);
}

/* The class has not changed to lnv_scroll_area_set_zoom_content yet: a command is kept until it does. */
static void test_zoom_before_the_change(void)
{
    static ZmRig_ g;
    int what;
    for (what = 0; what < 3; ++what) {
        LnvZoomState z;
        LNV_REQUIRE(zm_begin_(&g, 0.0, 0.0, 1000.0, 600.0, LNV_ZOOM_ENDS_FREE));
        g.says.plain = true;
        zm_frame_(&g, ZM_FRAME);
        if (what == 0) LNV_CHECK_OK(lnv_scroll_area_zoom_by(g.ui, g.node, lnv_vec2(NAN, NAN), 2.0, 2.0, true));
        if (what == 1) LNV_CHECK_OK(lnv_scroll_area_zoom_to(g.ui, g.node, 500.0, 300.0, 2.0, 2.0, true));
        if (what == 2) LNV_CHECK_OK(lnv_scroll_area_zoom_to_show(g.ui, g.node, NAN, NAN, NAN, NAN, true));
        (void)zm_settle_(&g);
        z = zm_state_(&g);
        LNV_CHECK(z.zoom_x == 1.0 && z.x == 0.0 && z.y == 0.0 && !z.moving);
        g.says.plain = false;
        lnv_node_invalidate_layout(g.ui, g.node);
        zm_frame_(&g, ZM_FRAME);
        (void)zm_settle_(&g);
        z = zm_state_(&g);
        ZM_NEAR(z.zoom_x, what == 2 ? 0.352 : 2.0, 1e-12);
        if (what == 1) LNV_CHECK(z.x == 400.0 && z.y == 225.0);
        zm_close_(&g);
    }
}

/* ==== Bars that come and go with a zoom ====================================================== */

/* A part is shown as large as there is room for once the bars are those of that zoom, and it is in the middle of that room. */
static void test_zoom_show_and_bars(void)
{
    static ZmRig_ g;
    int i;
    for (i = 0; i < 12; ++i) {
        const bool animate = (i & 1) != 0, waits = i >= 6;
        const int what = (i / 2) % 3; /* all of it: the bars go; a part of it, a place: they come */
        const ZmPoint_ middle = {300.0, 200.0}, all = {500.0, 300.0};
        LnvZoomState z;
        LNV_REQUIRE(zm_begin_(&g, 0.0, 0.0, 1000.0, 600.0, LNV_ZOOM_ENDS_HARD));
        LNV_CHECK_OK(lnv_node_set_enum(g.ui, g.node, LNV_PROP_SCROLL_BAR_VISIBILITY, LNV_PROP_SCROLL_BAR_VISIBILITY_AUTO));
        LNV_CHECK_OK(lnv_node_set_enum(g.ui, g.node, LNV_PROP_SCROLL_BAR_STYLE, LNV_PROP_SCROLL_BAR_STYLE_CLASSIC));
        zm_frame_(&g, ZM_FRAME);
        if (what != 0) LNV_CHECK_OK(lnv_scroll_area_zoom_to(g.ui, g.node, NAN, NAN, 0.25, 0.25, false));
        (void)zm_settle_(&g);
        LNV_CHECK(what == 0 ? zm_state_(&g).view.w < 400.0f : zm_state_(&g).view.w == 400.0f);
        if (waits) lnv_node_invalidate_layout(g.ui, g.node); /* it is kept for the layout */
        if (what == 0) LNV_CHECK_OK(lnv_scroll_area_zoom_to_show(g.ui, g.node, NAN, NAN, NAN, NAN, animate));
        if (what == 1) LNV_CHECK_OK(lnv_scroll_area_zoom_to_show(g.ui, g.node, 100.0, 100.0, 400.0, 200.0, animate));
        if (what == 2) LNV_CHECK_OK(lnv_scroll_area_zoom_to(g.ui, g.node, 300.0, 200.0, 2.0, 2.0, animate));
        zm_frame_(&g, ZM_FRAME);
        (void)zm_settle_(&g);
        z = zm_state_(&g);
        LNV_CHECK(what == 0 ? z.view.w == 400.0f && z.view.h == 300.0f : z.view.w < 400.0f && z.view.h < 300.0f);
        if (what == 0) ZM_NEAR(z.zoom_x, 352.0 / 1000.0, 1e-12);
        if (what == 1) ZM_NEAR(z.zoom_x, ((double)z.view.w - 48.0) / 400.0, 1e-12);
        LNV_CHECK(zm_off_(&g, what == 0 ? all : middle, z.view.x + z.view.w * 0.5f, z.view.y + z.view.h * 0.5f) <= (what == 0 ? 100.0 : 0.5));
        zm_close_(&g);
    }
}

/* What a command leaves as it is, is where it is now, with the bars that there are now. */
static void test_zoom_bars_and_the_rest(void)
{
    static ZmRig_ g;
    LnvZoomState z;
    int animate;
    for (animate = 0; animate < 2; ++animate) {
        ZmPoint_ middle;
        LNV_REQUIRE(zm_begin_(&g, 0.0, 0.0, 1000.0, 800.0, LNV_ZOOM_ENDS_HARD));
        LNV_CHECK_OK(lnv_node_set_enum(g.ui, g.node, LNV_PROP_SCROLL_BAR_VISIBILITY, LNV_PROP_SCROLL_BAR_VISIBILITY_AUTO));
        LNV_CHECK_OK(lnv_node_set_enum(g.ui, g.node, LNV_PROP_SCROLL_BAR_STYLE, LNV_PROP_SCROLL_BAR_STYLE_CLASSIC));
        zm_frame_(&g, ZM_FRAME);
        LNV_CHECK_OK(lnv_scroll_area_zoom_to(g.ui, g.node, 0.0, 0.0, 0.3, 0.3, false));
        (void)zm_settle_(&g);
        LNV_CHECK(zm_state_(&g).view.w == 400.0f);
        middle = zm_under_(&g, 200.0f, 150.0f);
        LNV_CHECK_OK(lnv_scroll_area_zoom_to(g.ui, g.node, NAN, NAN, 2.0, 2.0, animate != 0)); /* the bars come */
        zm_frame_(&g, ZM_FRAME);
        (void)zm_settle_(&g);
        z = zm_state_(&g);
        LNV_CHECK(z.view.w < 400.0f && z.view.h < 300.0f);
        LNV_CHECK(zm_off_(&g, middle, z.view.w * 0.5f, z.view.h * 0.5f) <= 0.5);
        zm_close_(&g);

        /* A timeline whose bar at the bottom goes with this: the track is in view without scrolling, so it does not scroll. */
        LNV_REQUIRE(zm_begin_(&g, 0.0, 0.0, 1000.0, 320.0, LNV_ZOOM_ENDS_HARD));
        g.says.c.flags &= ~LNV_ZOOM_Y;
        LNV_CHECK_OK(lnv_node_set_enum(g.ui, g.node, LNV_PROP_SCROLL_BAR_VISIBILITY, LNV_PROP_SCROLL_BAR_VISIBILITY_AUTO));
        LNV_CHECK_OK(lnv_node_set_enum(g.ui, g.node, LNV_PROP_SCROLL_BAR_STYLE, LNV_PROP_SCROLL_BAR_STYLE_CLASSIC));
        zm_frame_(&g, ZM_FRAME);
        LNV_CHECK(zm_state_(&g).view.h < 300.0f);
        LNV_CHECK_OK(lnv_scroll_area_zoom_to_show(g.ui, g.node, NAN, 290.0, NAN, 10.0, animate != 0));
        zm_frame_(&g, ZM_FRAME);
        (void)zm_settle_(&g);
        z = zm_state_(&g);
        LNV_CHECK(z.view.h == 300.0f && z.y == 0.0);
        zm_close_(&g);
    }
}

/* ==== Two fingers whose end does not come ==================================================== */

/* The widget is put somewhere else, or disabled, while two fingers zoom it: it comes to rest, on whole pixels. */
static void test_zoom_moved_in_a_pinch(void)
{
    static ZmRig_ g;
    int how; /* 0, 1: another parent; 2, 3: detached for a while; 4, 5: disabled. Odd: a touchpad */
    for (how = 0; how < 6; ++how) {
        LnvNode a, b;
        const bool pad = (how & 1) != 0;
        LNV_REQUIRE(zm_begin_(&g, 0.0, 0.0, 1000.0, 600.0, LNV_ZOOM_ENDS_FREE));
        LNV_CHECK_OK(lnv_node_detach(g.ui, g.node));
        a = zm_make_(&g, lnv_ui_root(g.ui), LNV_WIDGET_STACK, 500.0f, 350.0f);
        b = zm_make_(&g, lnv_ui_root(g.ui), LNV_WIDGET_STACK, 500.0f, 350.0f);
        LNV_CHECK_OK(lnv_node_append(g.ui, a, g.node));
        LNV_CHECK_OK(lnv_node_set_bool(g.ui, b, LNV_PROP_HIT_TEST_VISIBLE, false));
        zm_frame_(&g, ZM_FRAME);
        if (pad) {
            zm_pinch_(&g, LNV_GESTURE_BEGIN, 100.0f, 100.0f, 1.0f);
            zm_pinch_(&g, LNV_GESTURE_UPDATE, 100.0f, 100.0f, 1.37f);
        } else {
            zm_finger_(&g, LNV_EVENT_POINTER_DOWN, 7u, 100.0f, 100.0f);
            zm_finger_(&g, LNV_EVENT_POINTER_DOWN, 8u, 200.0f, 100.0f);
            zm_frame_(&g, ZM_FRAME);
            zm_finger_(&g, LNV_EVENT_POINTER_MOVE, 8u, 220.0f, 100.0f); /* now it is a gesture */
            zm_frame_(&g, ZM_FRAME);
            zm_finger_(&g, LNV_EVENT_POINTER_MOVE, 8u, 287.0f, 100.0f);
        }
        zm_frame_(&g, ZM_FRAME);
        LNV_CHECK(zm_state_(&g).moving && zm_state_(&g).zoom_x > 1.2);
        if (how < 2) LNV_CHECK_OK(lnv_node_append(g.ui, b, g.node));
        else if (how < 4) LNV_CHECK_OK(lnv_node_detach(g.ui, g.node));
        else LNV_CHECK_OK(lnv_node_set_bool(g.ui, g.node, LNV_PROP_ENABLED, false));
        zm_frame_(&g, ZM_FRAME);
        if (how == 2 || how == 3) {
            LNV_CHECK_OK(lnv_node_append(g.ui, b, g.node));
            zm_frame_(&g, ZM_FRAME);
        }
        if (pad) {
            zm_pinch_(&g, LNV_GESTURE_END, 100.0f, 100.0f, 1.0f);
        } else {
            zm_finger_(&g, LNV_EVENT_POINTER_UP, 7u, 100.0f, 100.0f);
            zm_finger_(&g, LNV_EVENT_POINTER_UP, 8u, 287.0f, 100.0f);
        }
        zm_frame_(&g, ZM_FRAME);
        (void)zm_settle_(&g);
        LNV_CHECK(!zm_state_(&g).moving && !lnv_ui_needs_frame(g.ui, NULL));
        {
            const LnvZoomState z = zm_state_(&g);
            const double at = (double)z.view.x + (0.0 - z.x) * z.zoom_x;
            ZM_NEAR(at, floor(at + 0.5), 1e-6);
        }
        zm_close_(&g);
    }
}

static void zm_begins_(LnvUi *ui, LnvUiEvent *event, void *user)
{
    const LnvUiDragDesc d = lnv_ui_drag_desc_default();
    LNV_CHECK_OK(lnv_ui_start_drag(ui, event->current, &d));
    ++*(uint32_t *)user;
}

/* A pin that begins a drag when it is asked: the drag hears of the button from then on. The map of another window can be moved after it. */
static void test_zoom_drag_elsewhere(void)
{
    static ZmRig_ g;
    int how;
    for (how = 0; how < 4; ++how) { /* 1, 3: it is cancelled; 2, 3: in onDragStart */
        LnvUiViewportMetrics m = lnv_ui_viewport_metrics_default();
        LnvViewportId other = 0u;
        LnvNode panel, away, first, pin;
        LnvEvent ev;
        uint32_t begun = 0u, i;
        LNV_REQUIRE(zm_begin_(&g, 0.0, 0.0, 1000.0, 600.0, LNV_ZOOM_ENDS_NONE));
        g.says.c.flags |= LNV_ZOOM_LEFT_DRAG;
        LNV_CHECK_OK(lnv_ui_enable_drag_drop(g.ui, NULL));
        LNV_CHECK_OK(lnv_node_create(g.ui, LNV_WIDGET_PANEL, &pin));
        LNV_CHECK_OK(lnv_node_append(g.ui, g.node, pin));
        g.says.child = pin;
        g.says.child_rect = lnv_rect(50.0f, 50.0f, 100.0f, 100.0f);
        LNV_CHECK_OK(lnv_node_on(g.ui, pin, how < 2 ? LNV_UI_EVENT_DRAG_PREPARE : LNV_UI_EVENT_DRAG_START, 0u, zm_begins_, &begun, NULL));
        LNV_CHECK_OK(lnv_node_create(g.ui, LNV_WIDGET_PANEL, &panel));
        m.width = 400.0f;
        m.height = 300.0f;
        LNV_REQUIRE(lnv_ui_viewport_create_(g.ui, panel, "Two", lnv_rect(0.0f, 0.0f, 400.0f, 300.0f), &m, &other) == LNV_OK);
        zm_frame_(&g, ZM_FRAME);
        zm_down_(&g, LNV_BUTTON_LEFT, 100.0f, 100.0f);
        zm_move_(&g, 130.0f, 130.0f);
        zm_frame_(&g, ZM_FRAME);
        LNV_CHECK_EQ_U64(begun, 1u);
        if ((how & 1) != 0) {
            memset(&ev, 0, sizeof(ev));
            ev.type = LNV_EVENT_KEY_DOWN;
            ev.timestamp_ns = g.t;
            ev.u.key.key = LNV_KEY_ESCAPE;
            LNV_CHECK_OK(lnv_ui_push_event(g.ui, &ev));
        }
        zm_up_(&g, LNV_BUTTON_LEFT, 130.0f, 130.0f);
        zm_frame_(&g, ZM_FRAME);
        (void)zm_settle_(&g);
        first = g.node;
        away = zm_make_(&g, panel, g.cls, 400.0f, 300.0f);
        zm_frame_(&g, ZM_FRAME);
        zm_frame_(&g, ZM_FRAME);
        g.node = away;
        for (i = 0u; i < 3u; ++i) {
            memset(&ev, 0, sizeof(ev));
            ev.type = i == 0u ? LNV_EVENT_POINTER_DOWN : i == 1u ? LNV_EVENT_POINTER_MOVE : LNV_EVENT_POINTER_UP;
            ev.timestamp_ns = g.t;
            ev.u.pointer.button = i == 1u ? LNV_BUTTON_NONE : LNV_BUTTON_LEFT;
            ev.u.pointer.buttons = i == 2u ? 0u : LNV_BUTTON_MASK(LNV_BUTTON_LEFT);
            ev.u.pointer.clicks = i == 0u ? 1u : 0u;
            ev.u.pointer.x = i == 0u ? 300.0f : 250.0f;
            ev.u.pointer.y = 200.0f;
            LNV_CHECK_OK(lnv_ui_push_event_viewport(g.ui, other, &ev));
            zm_frame_(&g, ZM_FRAME);
        }
        LNV_CHECK(zm_state_(&g).x == 50.0);
        g.node = first;
        LNV_CHECK_OK(lnv_ui_viewport_destroy_(g.ui, other, false));
        lnv_node_destroy(g.ui, panel);
        zm_close_(&g);
    }
}

/* From far in: the bars go and come with the zoom, and none of them covers what was asked for. */
static void test_zoom_show_beside_the_bars(void)
{
    static ZmRig_ g;
    int more;
    for (more = 0; more <= 40; more += 5) {
        LnvZoomState z;
        LNV_REQUIRE(zm_begin_(&g, 0.0, 0.0, 1000.0 + more, 750.0 + more, LNV_ZOOM_ENDS_HARD));
        g.says.c.fit_room = 0.0f;
        g.says.c.fit_zoom = 50.0;
        LNV_CHECK_OK(lnv_node_set_enum(g.ui, g.node, LNV_PROP_SCROLL_BAR_VISIBILITY, LNV_PROP_SCROLL_BAR_VISIBILITY_AUTO));
        LNV_CHECK_OK(lnv_node_set_enum(g.ui, g.node, LNV_PROP_SCROLL_BAR_STYLE, LNV_PROP_SCROLL_BAR_STYLE_CLASSIC));
        zm_frame_(&g, ZM_FRAME);
        LNV_CHECK_OK(lnv_scroll_area_zoom_to(g.ui, g.node, 500.0, 375.0, 3.0, 3.0, false));
        zm_frame_(&g, ZM_FRAME);
        zm_frame_(&g, ZM_FRAME);
        LNV_CHECK_OK(lnv_scroll_area_zoom_to_show(g.ui, g.node, 0.0, 0.0, 1000.0, 750.0, false));
        zm_frame_(&g, ZM_FRAME);
        zm_frame_(&g, ZM_FRAME);
        z = zm_state_(&g);
        LNV_CHECK((1000.0 - z.x) * z.zoom_x <= (double)z.view.w + 1.0 && (750.0 - z.y) * z.zoom_y <= (double)z.view.h + 1.0);
        zm_close_(&g);
    }
}

LNV_TEST_SUITE(ui_zoom) = {
    {"ui.zoom.drag_elsewhere", test_zoom_drag_elsewhere},
    {"ui.zoom.show_beside_the_bars", test_zoom_show_beside_the_bars},
    {"ui.zoom.left_drag_asks", test_zoom_left_drag_asks},
    {"ui.zoom.other_pointer_drags", test_zoom_other_pointer_drags},
    {"ui.zoom.left_drag_in_a_card", test_zoom_left_drag_in_a_card},
    {"ui.zoom.left_drag_a_row", test_zoom_left_drag_a_row},
    {"ui.zoom.finger_then_mouse", test_zoom_finger_then_mouse},
    {"ui.zoom.other_window_blurs", test_zoom_other_window_blurs},
    {"ui.zoom.list_at_its_end", test_zoom_list_at_its_end},
    {"ui.zoom.large_unit", test_zoom_large_unit},
    {"ui.zoom.limit_of_either", test_zoom_limit_of_either},
    {"ui.zoom.one_axis_evenly", test_zoom_one_axis_evenly},
    {"ui.zoom.beyond_numbers", test_zoom_beyond_numbers},
    {"ui.zoom.before_the_change", test_zoom_before_the_change},
    {"ui.zoom.show_and_bars", test_zoom_show_and_bars},
    {"ui.zoom.bars_and_the_rest", test_zoom_bars_and_the_rest},
    {"ui.zoom.moved_in_a_pinch", test_zoom_moved_in_a_pinch},
    {"ui.zoom.window_goes", test_zoom_window_goes},
    {"ui.zoom.odd_pinch", test_zoom_odd_pinch},
    {"ui.zoom.pinch_of_the_application", test_zoom_pinch_of_the_application},
    {"ui.zoom.pinch_is_switched_off", test_zoom_pinch_is_switched_off},
    {"ui.zoom.very_far", test_zoom_very_far},
    {"ui.zoom.child_is_pulled", test_zoom_child_is_pulled},
    {"ui.zoom.wheel", test_zoom_wheel},
    {"ui.zoom.anything", test_zoom_anything},
    {"ui.zoom.far_away", test_zoom_far_away},
    {"ui.zoom.ends", test_zoom_ends},
    {"ui.zoom.bar", test_zoom_bar},
    {"ui.zoom.who", test_zoom_who},
    {"ui.zoom.pan_ends", test_zoom_pan_ends},
    {"ui.zoom.space", test_zoom_space},
    {"ui.zoom.left_drag", test_zoom_left_drag},
    {"ui.zoom.fingers", test_zoom_fingers},
    {"ui.zoom.commands", test_zoom_commands},
    {"ui.zoom.before_the_first_layout", test_zoom_before_the_first_layout},
    {"ui.zoom.stick_fit", test_zoom_stick_fit},
    {"ui.zoom.says_so", test_zoom_says_so},
    {"ui.zoom.comes_to_rest", test_zoom_comes_to_rest},
    {"ui.zoom.is_heard", test_zoom_is_heard},
    {"ui.zoom.straight", test_zoom_straight},
    {"ui.zoom.other_content", test_zoom_other_content},
    {"ui.zoom.elsewhere_while_held", test_zoom_elsewhere_while_held},
    {"ui.zoom.goes_on", test_zoom_goes_on},
    {"ui.zoom.release_is_lost", test_zoom_release_is_lost},
    {"ui.zoom.let_go_elsewhere", test_zoom_let_go_elsewhere},
    {"ui.zoom.other_limits", test_zoom_other_limits},
    {"ui.zoom.before_the_bars", test_zoom_before_the_bars},
    {"ui.zoom.nested_space", test_zoom_nested_space},
    {"ui.zoom.not_on_the_bar", test_zoom_not_on_the_bar},
    {"ui.zoom.smoothly_to_other_content", test_zoom_smoothly_to_other_content},
    {"ui.zoom.evenly", test_zoom_evenly},
    {"ui.zoom.turns_around", test_zoom_turns_around},
    {"ui.zoom.in_a_glide", test_zoom_in_a_glide},
    {"ui.zoom.fit_and_corner", test_zoom_fit_and_corner},
    {"ui.zoom.small_view", test_zoom_small_view},
    {"ui.zoom.at_once", test_zoom_at_once},
    {"ui.zoom.first_at_once", test_zoom_first_at_once},
    {"ui.zoom.and_scrolling", test_zoom_and_scrolling},
    {"ui.zoom.timeline", test_zoom_timeline},
    {"ui.zoom.origin", test_zoom_origin},
    {"ui.zoom.nested", test_zoom_nested},
    {"ui.zoom.plain", test_zoom_plain},
    {"ui.zoom.arguments", test_zoom_arguments},
    {"ui.zoom.out_of_memory", test_zoom_out_of_memory},
    {"ui.zoom.destroyed", test_zoom_destroyed},
};
LNV_TEST_SUITE_COUNT(ui_zoom);
