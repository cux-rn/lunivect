/*
 * Lunivect UI tests: fingers. Scrolling with one, whose drag it is, touch targets, pinch, rotate and swipe (RFC-0025 §8).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lunivect/ui.h"
#include "lunivect/ui_drag.h"
#include "lunivect/ui_pro.h"
#include "lunivect/ui_widgets.h"
#include "lunivect/gpu.h"
#include "lunivect/render2d.h"
#include "lunivect/text.h"
#include "test_synth_font.h"
#include "ui_derived.h"
#include "ui_internal.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TT_MS 1000000LL
#define TT_FRAME_60 16666667LL
#define TT_FRAME_144 6944444LL
#define TT_DECAY 3.2
#define TT_OMEGA (6.283185307179586 / 0.18)
#define TT_NOWHERE (-1.0e6f)
#define TT_LOG 256u

typedef struct TtAlloc_ {
    uint32_t calls;
} TtAlloc_;

static void *tt_alloc_(void *user, size_t size, size_t align)
{
    ((TtAlloc_ *)user)->calls++;
    return lnv_alloc(lnv_default_allocator(), size, align);
}

static void *tt_realloc_(void *user, void *ptr, size_t old_size, size_t new_size, size_t align)
{
    ((TtAlloc_ *)user)->calls++;
    return lnv_realloc(lnv_default_allocator(), ptr, old_size, new_size, align);
}

static void tt_free_(void *user, void *ptr, size_t size, size_t align)
{
    LNV_UNUSED(user);
    lnv_free(lnv_default_allocator(), ptr, size, align);
}

/* What a handler has heard. */
typedef struct TtHeard_ {
    LnvUiEventType type;
    uint64_t node;      /* whose handler it was */
    LnvVec2 at;
    LnvGesturePhase phase;
    uint32_t fingers;
    LnvVec2 center;
    float by, total;
    LnvSwipeDirection direction;
    LnvVec2 velocity;
} TtHeard_;

#define TT_PX 200u /* a drawn UI is as large as this */

typedef struct TtRig_ {
    TtAlloc_ mem;
    LnvTextEngine *text;     /* these only with tt_open_drawn_ */
    LnvFontCollection *fonts;
    uint8_t *ttf;
    LnvGpuDevice *dev;
    LnvRender2D *r2d;
    LnvGpuTexture tex;
    LnvAllocator alloc;
    LnvContext *ctx;
    LnvUi *ui;
    int64_t t;          /* of the last frame */
    float w, h, scale;
    TtHeard_ log[TT_LOG];
    uint32_t heard, mods;
    LnvUiEventType handle; /* handlers mark this one as handled */
} TtRig_;

static TtRig_ tt_;

static bool tt_open_all_(float w, float h, bool drawn)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvUiDesc ud = lnv_ui_desc_default();
    memset(&tt_, 0, sizeof(tt_));
    tt_.mods = LNV_MOD_ALT; /* a key that changes nothing, to see that it gets through */
    tt_.alloc = lnv_allocator_init();
    tt_.alloc.alloc = tt_alloc_;
    tt_.alloc.realloc = tt_realloc_;
    tt_.alloc.free = tt_free_;
    tt_.alloc.user = &tt_.mem;
    cd.allocator = &tt_.alloc;
    tt_.w = w;
    tt_.h = h;
    tt_.scale = 1.0f;
    tt_.t = 1000 * TT_MS;
    if (lnv_context_create(&cd, &tt_.ctx) != LNV_OK) return false;
    if (drawn) {
        LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
        LnvGpuTextureDesc td;
        LnvFontSource src;
        LnvFontCollectionDesc fcd;
        size_t size = 0u;
        gd.backend = LNV_GPU_BACKEND_AUTO;
        if (lnv_gpu_device_create(tt_.ctx, &gd, &tt_.dev) != LNV_OK) tt_.dev = NULL;
        if (tt_.dev == NULL || lnv_render2d_create(tt_.dev, NULL, &tt_.r2d) != LNV_OK) { /* this machine cannot draw */
            if (tt_.dev != NULL) lnv_gpu_device_destroy(tt_.dev);
            lnv_context_destroy(tt_.ctx);
            return false;
        }
        memset(&td, 0, sizeof(td));
        td.size = (uint32_t)sizeof(td);
        td.width = td.height = TT_PX;
        td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
        td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
        LNV_CHECK_OK(lnv_gpu_texture_create(tt_.dev, &td, NULL, &tt_.tex));
        LNV_CHECK_OK(lnv_text_engine_create(tt_.ctx, NULL, &tt_.text));
        tt_.ttf = lnv_build_synth_multiscript_ttf("LnvTestSans", &size);
        memset(&src, 0, sizeof(src));
        memset(&fcd, 0, sizeof(fcd));
        src.data = tt_.ttf;
        src.data_size = size;
        fcd.size = (uint32_t)sizeof(fcd);
        fcd.sources = &src;
        fcd.source_count = 1u;
        fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
        LNV_CHECK_OK(lnv_font_collection_create(tt_.text, &fcd, &tt_.fonts));
        ud.text = tt_.text;
        ud.fonts = tt_.fonts;
        ud.render2d = tt_.r2d;
    }
    if (lnv_ui_create(tt_.ctx, &ud, &tt_.ui) != LNV_OK) return false;
    return lnv_ui_register_builtin_widgets(tt_.ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO) == LNV_OK &&
           lnv_ui_register_widget_color_picker(tt_.ui) == LNV_OK;
}

static bool tt_open_(float w, float h)
{
    return tt_open_all_(w, h, false);
}

static void tt_close_(void)
{
    lnv_ui_destroy(tt_.ui);
    if (tt_.dev != NULL) {
        lnv_gpu_texture_destroy(tt_.dev, tt_.tex);
        lnv_render2d_destroy(tt_.r2d);
        lnv_gpu_device_destroy(tt_.dev);
        lnv_font_collection_release(tt_.fonts);
        lnv_text_engine_destroy(tt_.text);
        free(tt_.ttf);
    }
    LNV_CHECK_EQ_U64(lnv_context_live_objects(tt_.ctx), 0u);
    lnv_context_destroy(tt_.ctx);
}

static void tt_frame_(int64_t dt)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    tt_.t += dt;
    fi.time_ns = tt_.t;
    fi.width = tt_.w;
    fi.height = tt_.h;
    fi.content_scale = tt_.scale;
    LNV_CHECK_OK(lnv_ui_begin_frame(tt_.ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(tt_.ui));
}

/* Frames until nothing asks for one; how many. */
static int tt_settle_(void)
{
    int i;
    for (i = 0; i < 2000; ++i) {
        int64_t deadline = INT64_MAX;
        if (!lnv_ui_needs_frame(tt_.ui, &deadline)) return i;
        tt_frame_(TT_FRAME_60);
    }
    LNV_CHECK(false);
    return i;
}

static void tt_push_(LnvEventType type, uint64_t id, float x, float y, int64_t time_ns)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.timestamp_ns = time_ns;
    ev.u.pointer.pointer_type = LNV_POINTER_TOUCH;
    ev.u.pointer.pointer_id = id;
    ev.u.pointer.button = type == LNV_EVENT_POINTER_MOVE ? LNV_BUTTON_NONE : LNV_BUTTON_LEFT;
    ev.u.pointer.buttons = type == LNV_EVENT_POINTER_UP ? 0u : LNV_BUTTON_MASK(LNV_BUTTON_LEFT);
    ev.u.pointer.clicks = 1u;
    ev.u.pointer.mods = tt_.mods;
    ev.u.pointer.pressure = 0.5f;
    ev.u.pointer.x = x;
    ev.u.pointer.y = y;
    LNV_CHECK_OK(lnv_ui_push_event(tt_.ui, &ev));
}

/* One event, and the frame `dt` after the last one, at the same time. */
static void tt_do_(LnvEventType type, uint64_t id, float x, float y, int64_t dt)
{
    tt_push_(type, id, x, y, tt_.t + dt);
    tt_frame_(dt);
}

#define TT_DOWN LNV_EVENT_POINTER_DOWN
#define TT_MOVE LNV_EVENT_POINTER_MOVE
#define TT_UP LNV_EVENT_POINTER_UP

/* Down at `from` and in `n` steps of `dt` each to `to`; not lifted. */
static void tt_drag_(uint64_t id, LnvVec2 from, LnvVec2 to, int n, int64_t dt)
{
    int i;
    tt_do_(TT_DOWN, id, from.x, from.y, dt);
    for (i = 1; i <= n; ++i) {
        const float s = (float)i / (float)n;
        tt_do_(TT_MOVE, id, from.x + (to.x - from.x) * s, from.y + (to.y - from.y) * s, dt);
    }
}

static void tt_tap_(float x, float y)
{
    tt_do_(TT_DOWN, 1u, x, y, 10 * TT_MS);
    tt_do_(TT_UP, 1u, x, y, 50 * TT_MS);
}

static void tt_hear_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    TtHeard_ *h = &tt_.log[tt_.heard < TT_LOG ? tt_.heard : TT_LOG - 1u];
    LNV_UNUSED(ui);
    LNV_UNUSED(user);
    memset(h, 0, sizeof(*h));
    h->type = ev->type;
    h->node = ev->current.id;
    h->at = ev->position;
    if (ev->type == LNV_UI_EVENT_POINTER_DOWN && ev->input->u.pointer.pointer_type == LNV_POINTER_TOUCH) {
        /* As it came, also when it is told late. */
        LNV_CHECK_EQ_U64(ev->input->type, LNV_EVENT_POINTER_DOWN);
        LNV_CHECK_EQ_U64(ev->input->u.pointer.button, LNV_BUTTON_LEFT);
        LNV_CHECK_EQ_U64(ev->input->u.pointer.buttons, LNV_BUTTON_MASK(LNV_BUTTON_LEFT));
        LNV_CHECK_EQ_U64(ev->input->u.pointer.clicks, 1u);
        LNV_CHECK_EQ_U64(ev->input->u.pointer.mods, tt_.mods);
        LNV_CHECK_NEAR(ev->input->u.pointer.pressure, 0.5f, 0.0f);
    }
    if (ev->type == LNV_UI_EVENT_LONG_PRESS || ev->type == LNV_UI_EVENT_CLICK) {
        const LnvClickEventArgs *a = (const LnvClickEventArgs *)ev->args;
        LNV_CHECK_EQ_U64(a->button, LNV_BUTTON_LEFT);
        LNV_CHECK_EQ_U64(a->clicks, 1u);
        LNV_CHECK_EQ_U64(a->mods, tt_.mods);
    }
    if (ev->type == LNV_UI_EVENT_POINTER_CANCEL && ev->input != NULL) {
        LNV_CHECK_EQ_U64(ev->input->type, LNV_EVENT_POINTER_CANCEL);
        LNV_CHECK_NEAR(ev->input->u.pointer.x - ev->position.x, lnv_node_window_bounds(ui, ev->current).x, 0.01f);
        LNV_CHECK_NEAR(ev->input->u.pointer.y - ev->position.y, lnv_node_window_bounds(ui, ev->current).y, 0.01f);
    }
    if (ev->type == LNV_UI_EVENT_DRAG_START || ev->type == LNV_UI_EVENT_DRAG_MOVE || ev->type == LNV_UI_EVENT_DRAG_END) {
        const LnvDragEventArgs *a = (const LnvDragEventArgs *)ev->args;
        LNV_CHECK_EQ_U64(a->pointer_type, LNV_POINTER_TOUCH);
        if (ev->input != NULL) LNV_CHECK_EQ_U64(a->pointer_id, ev->input->u.pointer.pointer_id);
        LNV_CHECK_NEAR(a->current.x - a->start.x, a->delta.x, 0.0f);
        LNV_CHECK_NEAR(a->current.y - a->start.y, a->delta.y, 0.0f);
        LNV_CHECK_NEAR(a->current.x - ev->position.x, lnv_node_window_bounds(ui, ev->current).x, 0.01f);
        LNV_CHECK_NEAR(a->current.y - ev->position.y, lnv_node_window_bounds(ui, ev->current).y, 0.01f);
    }
    if (ev->type == LNV_UI_EVENT_PINCH) {
        const LnvPinchEventArgs *a = (const LnvPinchEventArgs *)ev->args;
        h->phase = a->phase;
        h->fingers = a->finger_count;
        h->center = a->center;
        h->by = a->scale;
        h->total = a->total_scale;
    } else if (ev->type == LNV_UI_EVENT_ROTATE) {
        const LnvRotateEventArgs *a = (const LnvRotateEventArgs *)ev->args;
        h->phase = a->phase;
        h->fingers = a->finger_count;
        h->center = a->center;
        h->by = a->rotation_rad;
        h->total = a->total_rad;
    } else if (ev->type == LNV_UI_EVENT_SCROLL) {
        h->center = ((const LnvScrollEventArgs *)ev->args)->offset;
    } else if (ev->type == LNV_UI_EVENT_SWIPE) {
        const LnvSwipeEventArgs *a = (const LnvSwipeEventArgs *)ev->args;
        h->direction = a->direction;
        h->fingers = a->finger_count;
        h->center = a->center;
        h->velocity = a->velocity;
    }
    tt_.heard++;
    if (tt_.handle == ev->type) ev->handled = true;
}

static void tt_listen_(LnvNode node, LnvUiEventType type)
{
    LNV_CHECK_OK(lnv_node_on(tt_.ui, node, type, 0u, tt_hear_, NULL, NULL));
}

/* What a finger has done to a control. */
static void tt_listen_gestures_(LnvNode node)
{
    static const LnvUiEventType types[] = {LNV_UI_EVENT_CLICK,     LNV_UI_EVENT_LONG_PRESS, LNV_UI_EVENT_DRAG_START,
                                           LNV_UI_EVENT_DRAG_MOVE, LNV_UI_EVENT_DRAG_END,   LNV_UI_EVENT_SWIPE};
    uint32_t i;
    for (i = 0u; i < sizeof(types) / sizeof(types[0]); ++i) tt_listen_(node, types[i]);
}

/* What it does itself. A node below what scrolls that listens to this gets it at once. */
static void tt_listen_pointer_(LnvNode node)
{
    static const LnvUiEventType types[] = {LNV_UI_EVENT_POINTER_DOWN, LNV_UI_EVENT_POINTER_MOVE, LNV_UI_EVENT_POINTER_UP,
                                           LNV_UI_EVENT_POINTER_CANCEL};
    uint32_t i;
    for (i = 0u; i < sizeof(types) / sizeof(types[0]); ++i) tt_listen_(node, types[i]);
}

/* All of it at `node`; the pointer in a way that does not change when it is told. */
static void tt_listen_all_(LnvNode node)
{
    tt_listen_gestures_(node);
    tt_listen_pointer_(lnv_ui_root(tt_.ui));
}

static uint32_t tt_count_(LnvUiEventType type)
{
    uint32_t i, n = 0u;
    for (i = 0u; i < tt_.heard && i < TT_LOG; ++i) n += tt_.log[i].type == type ? 1u : 0u;
    return n;
}

static const TtHeard_ *tt_last_(LnvUiEventType type)
{
    static TtHeard_ nothing;
    uint32_t i = tt_.heard < TT_LOG ? tt_.heard : TT_LOG;
    while (i > 0u) {
        if (tt_.log[--i].type == type) return &tt_.log[i];
    }
    return &nothing;
}

/* What was heard is this, in this order; 0 ends the list. */
static bool tt_heard_(const LnvUiEventType *types)
{
    uint32_t i;
    for (i = 0u; types[i] != 0u; ++i) {
        if (i >= tt_.heard || tt_.log[i].type != types[i]) return false;
    }
    return i == tt_.heard;
}

static LnvNode tt_node_(LnvWidgetClassId id, LnvNode parent, float w, float h)
{
    LnvNode n = {0u};
    LNV_CHECK_OK(lnv_node_create(tt_.ui, id, &n));
    if (w >= 0.0f) {
        LNV_CHECK_OK(lnv_node_set_length(tt_.ui, n, LNV_PROP_WIDTH, lnv_length_dp(w)));
        LNV_CHECK_OK(lnv_node_set_enum(tt_.ui, n, LNV_PROP_H_ALIGN, LNV_PROP_H_ALIGN_START));
    }
    if (h >= 0.0f) {
        LNV_CHECK_OK(lnv_node_set_length(tt_.ui, n, LNV_PROP_HEIGHT, lnv_length_dp(h)));
        LNV_CHECK_OK(lnv_node_set_enum(tt_.ui, n, LNV_PROP_V_ALIGN, LNV_PROP_V_ALIGN_START));
    }
    LNV_CHECK_OK(lnv_node_append(tt_.ui, parent, n));
    return n;
}

/* A ScrollView of w x h with one Column of cw x ch in it. Its bars ask for no frames. */
static LnvNode tt_view_(LnvNode parent, float w, float h, float cw, float ch, LnvNode *out_content)
{
    LnvNode v = tt_node_(LNV_WIDGET_SCROLL_VIEW, parent, w, h), c = tt_node_(LNV_WIDGET_COLUMN, v, cw, ch);
    LNV_CHECK_OK(lnv_node_set_enum(tt_.ui, v, LNV_PROP_SCROLL_X, cw > w ? LNV_PROP_SCROLL_X_AUTO : LNV_PROP_SCROLL_X_NONE));
    LNV_CHECK_OK(lnv_node_set_enum(tt_.ui, v, LNV_PROP_SCROLL_BAR_STYLE, LNV_PROP_SCROLL_BAR_STYLE_CLASSIC));
    if (out_content != NULL) *out_content = c;
    return v;
}

static LnvVec2 tt_at_(LnvNode view)
{
    LnvValue v;
    LNV_CHECK_OK(lnv_node_get(tt_.ui, view, LNV_PROP_SCROLL_OFFSET, &v));
    return v.u.vec2;
}

static float tt_top_(LnvNode n)
{
    return lnv_node_window_bounds(tt_.ui, n).y;
}

/* ==== Dragging, gliding, the ends ============================================================ */

static void test_touch_drag_scrolls(void)
{
    static const LnvUiEventType drag[] = {LNV_UI_EVENT_DRAG_START, LNV_UI_EVENT_DRAG_END, 0u};
    LnvNode view, content, button;
    LNV_REQUIRE(tt_open_(400.0f, 300.0f));
    view = tt_view_(lnv_ui_root(tt_.ui), 200.0f, 200.0f, 200.0f, 1000.0f, &content);
    button = tt_node_(LNV_WIDGET_BUTTON, content, 200.0f, 400.0f);
    tt_listen_all_(button);
    tt_listen_(view, LNV_UI_EVENT_SCROLL);
    tt_frame_(0);

    tt_do_(TT_DOWN, 1u, 100.0f, 150.0f, 10 * TT_MS);
    LNV_CHECK((lnv_node_states(tt_.ui, button) & LNV_STATE_PRESSED) != 0u); /* it can be seen at once */
    LNV_CHECK_EQ_U64(tt_.heard, 0u);                                        /* and heard later */
    tt_do_(TT_MOVE, 1u, 100.0f, 142.5f, 10 * TT_MS);
    LNV_CHECK_NEAR(tt_at_(view).y, 0.0f, 0.0f);
    LNV_CHECK_EQ_U64(tt_.heard, 0u);
    tt_do_(TT_MOVE, 1u, 100.0f, 130.0f, 10 * TT_MS); /* 20, of which 8 were needed to be sure */
    LNV_CHECK_NEAR(tt_at_(view).y, 12.0f, 0.01f);
    LNV_CHECK((lnv_node_states(tt_.ui, button) & (LNV_STATE_PRESSED | LNV_STATE_HOVER)) == 0u);
    LNV_CHECK_EQ_U64(tt_count_(LNV_UI_EVENT_SCROLL), 1u);
    tt_do_(TT_MOVE, 1u, 60.0f, 100.0f, 10 * TT_MS); /* sideways as well: that does not count any more */
    LNV_CHECK_NEAR(tt_at_(view).y, 42.0f, 0.01f);
    LNV_CHECK_NEAR(tt_at_(view).x, 0.0f, 0.0f);
    tt_do_(TT_MOVE, 1u, 60.0f, 120.0f, 10 * TT_MS); /* and back */
    LNV_CHECK_NEAR(tt_at_(view).y, 22.0f, 0.01f);
    /* Several events in a frame are one step. */
    tt_push_(TT_MOVE, 1u, 60.0f, 110.0f, tt_.t + 3 * TT_MS);
    tt_push_(TT_MOVE, 1u, 60.0f, 90.0f, tt_.t + 6 * TT_MS);
    tt_frame_(10 * TT_MS);
    LNV_CHECK_NEAR(tt_at_(view).y, 52.0f, 0.01f);
    LNV_CHECK_EQ_U64(tt_count_(LNV_UI_EVENT_SCROLL), 4u);
    /* It rests: nothing is drawn, and nothing asks for frames. */
    LNV_CHECK_EQ_INT(tt_settle_(), 0);
    tt_do_(TT_UP, 1u, 60.0f, 90.0f, 200 * TT_MS);
    LNV_CHECK_EQ_INT(tt_settle_(), 0);
    LNV_CHECK_NEAR(tt_at_(view).y, 52.0f, 0.01f);
    LNV_CHECK_EQ_U64(tt_count_(LNV_UI_EVENT_SCROLL), 4u);
    /* The button has heard of a drag, and that it is over: no press, no click. */
    {
        uint32_t i, n = 0u;
        for (i = 0u; i < tt_.heard; ++i) {
            if (tt_.log[i].type == LNV_UI_EVENT_SCROLL) continue;
            tt_.log[n++] = tt_.log[i];
        }
        tt_.heard = n;
        LNV_CHECK(tt_heard_(drag));
    }
    tt_close_();
}

/* A finger that does not move is a click like that of a mouse, only later. */
static void test_touch_tap_is_a_click(void)
{
    static const LnvUiEventType click[] = {LNV_UI_EVENT_POINTER_DOWN, LNV_UI_EVENT_POINTER_UP, LNV_UI_EVENT_CLICK, 0u};
    LnvNode content, button;
    LNV_REQUIRE(tt_open_(400.0f, 300.0f));
    (void)tt_view_(lnv_ui_root(tt_.ui), 200.0f, 200.0f, 200.0f, 1000.0f, &content);
    button = tt_node_(LNV_WIDGET_BUTTON, content, 100.0f, 40.0f);
    LNV_CHECK_OK(lnv_node_set_bool(tt_.ui, button, LNV_PROP_FOCUSABLE, true));
    tt_listen_all_(button);
    tt_frame_(0);
    tt_do_(TT_DOWN, 1u, 95.0f, 20.0f, 10 * TT_MS);
    LNV_CHECK_EQ_U64(lnv_ui_focused(tt_.ui).id, 0u);
    tt_do_(TT_MOVE, 1u, 101.0f, 22.0f, 10 * TT_MS); /* off the button, but not a drag */
    tt_do_(TT_UP, 1u, 102.0f, 22.0f, 10 * TT_MS);
    LNV_CHECK(tt_heard_(click));
    LNV_CHECK_NEAR(tt_.log[0].at.x, 95.0f, 0.0f); /* all where it began */
    LNV_CHECK_NEAR(tt_.log[2].at.x, 95.0f, 0.0f);
    LNV_CHECK_EQ_U64(lnv_ui_focused(tt_.ui).id, button.id);
    LNV_CHECK((lnv_node_states(tt_.ui, button) & (LNV_STATE_PRESSED | LNV_STATE_HOVER)) == 0u); /* no finger, nothing over it */
    {   /* What is in a control gives it the focus, and nothing takes it away. */
        LnvNode inside = tt_node_(LNV_WIDGET_PANEL, button, 20.0f, 20.0f);
        tt_frame_(TT_FRAME_60);
        LNV_CHECK_OK(lnv_node_focus(tt_.ui, (LnvNode){0u}, LNV_FOCUS_PROGRAM));
        tt_tap_(lnv_node_window_bounds(tt_.ui, inside).x + 10.0f, lnv_node_window_bounds(tt_.ui, inside).y + 10.0f);
        LNV_CHECK_EQ_U64(lnv_ui_focused(tt_.ui).id, button.id);
        tt_tap_(100.0f, 190.0f);
        LNV_CHECK_EQ_U64(lnv_ui_focused(tt_.ui).id, 0u);
        lnv_node_destroy(tt_.ui, inside);
        tt_frame_(TT_FRAME_60);
    }
    /* Both in one update. */
    tt_.heard = 0u;
    tt_push_(TT_DOWN, 1u, 50.0f, 20.0f, tt_.t + 1 * TT_MS);
    tt_push_(TT_UP, 1u, 50.0f, 20.0f, tt_.t + 9 * TT_MS);
    tt_frame_(16 * TT_MS);
    LNV_CHECK(tt_heard_(click));
    LNV_CHECK(tt_settle_() < 20); /* the colours of the button */
    /* Where nothing scrolls it is the same, but the button hears where the finger is. */
    button = tt_node_(LNV_WIDGET_BUTTON, lnv_ui_root(tt_.ui), 100.0f, 40.0f);
    tt_listen_gestures_(button);
    tt_frame_(TT_FRAME_60);
    tt_.heard = 0u;
    tt_do_(TT_DOWN, 1u, 95.0f, 20.0f, 10 * TT_MS);
    tt_do_(TT_UP, 1u, 102.0f, 20.0f, 10 * TT_MS);
    LNV_CHECK(tt_heard_(click));
    LNV_CHECK_NEAR(tt_.log[1].at.x, 102.0f, 0.0f);
    tt_.heard = 0u;
    tt_do_(TT_DOWN, 1u, 95.0f, 20.0f, 10 * TT_MS);
    tt_do_(TT_UP, 1u, 104.0f, 20.0f, 10 * TT_MS); /* further than 8, without a move before that */
    LNV_CHECK_EQ_U64(tt_count_(LNV_UI_EVENT_CLICK), 0u);
    tt_close_();
}

/* The speed of the finger, then speed * exp(-3.2 t), the same at every frame rate. */
static void test_touch_glide_curve(void)
{
    static const int64_t rate[2] = {TT_FRAME_60, TT_FRAME_144};
    int r;
    for (r = 0; r < 2; ++r) {
        const double v = 1000.0;
        LnvNode view;
        float from;
        int64_t t0;
        int i, frames = 0;
        LNV_REQUIRE(tt_open_(400.0f, 300.0f));
        view = tt_view_(lnv_ui_root(tt_.ui), 200.0f, 200.0f, 200.0f, 5000.0f, NULL);
        tt_frame_(0);
        tt_drag_(1u, lnv_vec2(100.0f, 190.0f), lnv_vec2(100.0f, 50.0f), 14, 10 * TT_MS); /* 10 DIP in 10 ms */
        from = tt_at_(view).y;
        LNV_CHECK_NEAR(from, 132.0f, 0.01f);
        t0 = tt_.t;
        tt_push_(TT_UP, 1u, 100.0f, 50.0f, tt_.t);
        for (i = 0; i < 3000; ++i) {
            const double stop = log(v / 12.0) / TT_DECAY;
            int64_t deadline = INT64_MAX;
            tt_frame_(i == 0 ? 0 : rate[r]);
            {
                const double now = 0.008 + (double)(tt_.t - t0) * 1e-9;
                LNV_CHECK_NEAR(tt_at_(view).y, from + v / TT_DECAY * (1.0 - exp(-TT_DECAY * fmin(now, stop))), 1.01);
            }
            frames++;
            if (!lnv_ui_needs_frame(tt_.ui, &deadline)) break;
        }
        LNV_CHECK_NEAR(tt_at_(view).y, from + (v - 12.0) / TT_DECAY, 1.0);
        LNV_CHECK_NEAR((double)frames * (double)rate[r] * 1e-9, log(v / 12.0) / TT_DECAY, 0.04);
        LNV_CHECK_NEAR(tt_at_(view).y, floorf(tt_at_(view).y), 0.0); /* on a whole pixel */
        LNV_CHECK_EQ_INT(tt_settle_(), 0);
        tt_close_();
    }
}

/* DIP that a glide begins with, per second, after moving by `step` every `dt`, and lifting the finger `rest` later. */
static float tt_glide_speed_(float step, int n, int64_t dt, int64_t rest)
{
    LnvNode view;
    float from, by;
    if (!tt_open_(400.0f, 3000.0f)) {
        LNV_CHECK(false);
        return 0.0f;
    }
    view = tt_view_(lnv_ui_root(tt_.ui), 200.0f, 3000.0f, 200.0f, 90000.0f, NULL);
    tt_frame_(0);
    tt_drag_(1u, lnv_vec2(100.0f, 2900.0f), lnv_vec2(100.0f, 2900.0f - step * (float)n), n, dt);
    if (rest > 0) tt_frame_(rest);
    tt_push_(TT_UP, 1u, 100.0f, 2900.0f - step * (float)n, rest < 0 ? tt_.t + rest : tt_.t);
    from = tt_at_(view).y;
    tt_frame_(0);
    by = tt_at_(view).y - from;
    tt_close_();
    return (float)(by / ((1.0 - exp(-TT_DECAY * 0.008)) / TT_DECAY));
}

static void test_touch_speed(void)
{
    LNV_CHECK_NEAR(tt_glide_speed_(16.0f, 40, 8 * TT_MS, -300 * TT_MS), 2000.0f, 70.0f); /* a time that goes back is no time */
    LNV_CHECK_NEAR(tt_glide_speed_(5.0f, 20, 10 * TT_MS, 0), 500.0f, 70.0f);
    LNV_CHECK_NEAR(tt_glide_speed_(16.0f, 40, 8 * TT_MS, 0), 2000.0f, 70.0f);
    LNV_CHECK_NEAR(tt_glide_speed_(16.0f, 120, 2 * TT_MS, 0), 6000.0f, 70.0f); /* 8000: that is too fast */
    LNV_CHECK_NEAR(tt_glide_speed_(16.0f, 40, 8 * TT_MS, 50 * TT_MS), 1000.0f, 90.0f); /* half of the last 100 ms it rested */
    LNV_CHECK_NEAR(tt_glide_speed_(16.0f, 40, 8 * TT_MS, 120 * TT_MS), 0.0f, 0.0f);
    LNV_CHECK_NEAR(tt_glide_speed_(0.1f, 200, 10 * TT_MS, 0), 0.0f, 0.0f); /* 10: that is standing still */
}

/* Times that say nothing: the same one, none, and backwards. */
static void test_touch_strange_times(void)
{
    static const int64_t step[5] = {0, -5 * TT_MS, 1, INT64_MIN / 16, INT64_MAX / 16};
    int s, i;
    for (s = 0; s < 5; ++s) {
        LnvNode view;
        int64_t t;
        LnvVec2 at;
        LNV_REQUIRE(tt_open_(400.0f, 300.0f));
        view = tt_view_(lnv_ui_root(tt_.ui), 200.0f, 200.0f, 200.0f, 5000.0f, NULL);
        tt_frame_(0);
        t = s >= 3 ? 0 : tt_.t;
        tt_push_(TT_DOWN, 1u, 100.0f, 190.0f, t);
        for (i = 1; i <= 7; ++i) {
            t += step[s];
            tt_push_(TT_MOVE, 1u, 100.0f, 190.0f - 20.0f * (float)i, t);
            tt_frame_(TT_FRAME_60);
        }
        LNV_CHECK_NEAR(tt_at_(view).y, 132.0f, 0.01f);
        tt_push_(TT_UP, 1u, 100.0f, 50.0f, t);
        (void)tt_settle_();
        at = tt_at_(view);
        LNV_CHECK(isfinite(at.y) && at.y >= 132.0f && at.y <= 132.0f + 6000.0f / 3.2f);
        if (s < 3) LNV_CHECK_NEAR(at.y, 132.0f, 0.01f);
        /* Further away than a float can count. */
        tt_push_(TT_DOWN, 1u, 100.0f, 100.0f, tt_.t);
        tt_push_(TT_MOVE, 1u, 1.0e30f, -1.0e30f, tt_.t);
        tt_push_(TT_MOVE, 1u, 100.0f, 90.0f, tt_.t);
        tt_push_(TT_UP, 1u, 100.0f, 90.0f, tt_.t);
        tt_frame_(TT_FRAME_60);
        (void)tt_settle_();
        LNV_CHECK_NEAR(tt_at_(view).y, at.y + 2.0f, 1.0f);
        /* A place that is none. */
        tt_push_(TT_DOWN, 1u, 100.0f, 100.0f, tt_.t);
        tt_push_(TT_MOVE, 1u, 100.0f, 60.0f, tt_.t);
        tt_push_(TT_MOVE, 1u, NAN, INFINITY, tt_.t);
        tt_push_(TT_DOWN, 2u, NAN, NAN, tt_.t);
        tt_push_(TT_UP, 1u, INFINITY, NAN, tt_.t + TT_MS);
        tt_frame_(TT_FRAME_60);
        LNV_CHECK(isfinite(tt_.ui->last_pointer_pos.x) && isfinite(tt_.ui->last_pointer_pos.y));
        (void)tt_settle_();
        LNV_CHECK(isfinite(tt_at_(view).y));
        tt_close_();
    }
}

static float tt_rubber_(float raw, float room)
{
    return (1.0f - 1.0f / (raw * 0.55f / room + 1.0f)) * room;
}

/* Beyond the end the content follows more and more slowly, and comes back. scrollOffset says nothing of it. */
static void test_touch_over_the_end(void)
{
    int end;
    for (end = 0; end < 2; ++end) {
        const float dir = end == 0 ? 1.0f : -1.0f, limit = end == 0 ? 0.0f : 800.0f;
        LnvNode view, content;
        double x;
        int i;
        LNV_REQUIRE(tt_open_(400.0f, 600.0f));
        view = tt_view_(lnv_ui_root(tt_.ui), 200.0f, 200.0f, 200.0f, 1000.0f, &content);
        tt_listen_(view, LNV_UI_EVENT_SCROLL);
        tt_frame_(0);
        LNV_CHECK_OK(lnv_scroll_view_scroll_to(tt_.ui, view, lnv_vec2(0.0f, limit), false));
        tt_frame_(TT_FRAME_60);
        tt_.heard = 0u;
        tt_do_(TT_DOWN, 1u, 100.0f, 100.0f, 10 * TT_MS);
        tt_do_(TT_MOVE, 1u, 100.0f, 100.0f + dir * 58.0f, 10 * TT_MS);
        LNV_CHECK_NEAR(tt_top_(content), -limit + dir * roundf(tt_rubber_(50.0f, 200.0f)), 0.01f);
        tt_do_(TT_MOVE, 1u, 100.0f, 100.0f + dir * 208.0f, 10 * TT_MS);
        LNV_CHECK_NEAR(tt_top_(content), -limit + dir * roundf(tt_rubber_(200.0f, 200.0f)), 0.01f);
        tt_do_(TT_MOVE, 1u, 100.0f, 100.0f + dir * 5008.0f, 10 * TT_MS); /* never as far as the view is high */
        LNV_CHECK(dir * (tt_top_(content) + limit) < 200.0f);
        tt_do_(TT_MOVE, 1u, 100.0f, 100.0f + dir * 108.0f, 10 * TT_MS); /* the same way back */
        LNV_CHECK_NEAR(tt_top_(content), -limit + dir * roundf(tt_rubber_(100.0f, 200.0f)), 0.01f);
        LNV_CHECK_NEAR(tt_at_(view).y, limit, 0.0f);
        LNV_CHECK_EQ_INT(tt_settle_(), 0);
        /* It is let go: the critically damped spring of the wheel. */
        tt_push_(TT_UP, 1u, 100.0f, 100.0f + dir * 108.0f, tt_.t + 200 * TT_MS);
        x = tt_rubber_(100.0f, 200.0f);
        for (i = 0; i < 20; ++i) {
            const double t = 0.008 + (double)i * 0.016;
            tt_frame_(i == 0 ? 200 * TT_MS : 16 * TT_MS);
            LNV_CHECK_NEAR(dir * (tt_top_(content) + limit), x * (1.0 + TT_OMEGA * t) * exp(-TT_OMEGA * t), 1.01);
            LNV_CHECK_NEAR(tt_at_(view).y, limit, 0.0f);
        }
        LNV_CHECK(tt_settle_() < 20);
        LNV_CHECK_NEAR(tt_top_(content), -limit, 0.0f);
        LNV_CHECK_EQ_U64(tt_.heard, 0u); /* no onScroll: it has not scrolled */
        /* Let go a little beyond the end, but on the way back: it goes through and on in the content. */
        tt_do_(TT_DOWN, 1u, 100.0f, 100.0f, 10 * TT_MS);
        tt_do_(TT_MOVE, 1u, 100.0f, 100.0f + dir * 68.0f, 10 * TT_MS); /* 60 out */
        tt_do_(TT_MOVE, 1u, 100.0f, 100.0f + dir * 68.0f, 200 * TT_MS);
        tt_do_(TT_MOVE, 1u, 100.0f, 100.0f + dir * 40.0f, 15 * TT_MS);
        tt_do_(TT_MOVE, 1u, 100.0f, 100.0f + dir * 12.0f, 15 * TT_MS); /* 4 */
        LNV_CHECK_NEAR(tt_at_(view).y, limit, 0.0f);
        tt_do_(TT_UP, 1u, 100.0f, 100.0f + dir * 12.0f, 0);
        (void)tt_settle_();
        /* 1867 DIP/s, seen as 1004; 2.3 ms later the spring has it back with 856, and from there on it glides. */
        LNV_CHECK_NEAR(fabsf(tt_at_(view).y - limit), (856.0 - 12.0) / TT_DECAY, 1.5);
        LNV_CHECK_NEAR(tt_top_(content), -tt_at_(view).y, 0.0f);
        tt_close_();
    }
}

static void test_touch_glide_into_the_end(void)
{
    LnvNode view, content;
    float most = 0.0f;
    int i;
    LNV_REQUIRE(tt_open_(400.0f, 300.0f));
    view = tt_view_(lnv_ui_root(tt_.ui), 200.0f, 200.0f, 200.0f, 600.0f, &content);
    tt_frame_(0);
    tt_drag_(1u, lnv_vec2(100.0f, 190.0f), lnv_vec2(100.0f, 50.0f), 7, 10 * TT_MS); /* 2000 DIP/s, 268 left */
    tt_push_(TT_UP, 1u, 100.0f, 50.0f, tt_.t);
    for (i = 0; i < 400; ++i) {
        int64_t deadline = INT64_MAX;
        float beyond;
        tt_frame_(i == 0 ? 0 : 5 * TT_MS);
        beyond = -tt_top_(content) - 400.0f;
        LNV_CHECK(tt_at_(view).y <= 400.0f);
        if (beyond > most) most = beyond;
        if (!lnv_ui_needs_frame(tt_.ui, &deadline)) break;
    }
    /* It arrives with what the way has left of its speed, and a spring lets it go speed / (omega e) far. */
    LNV_CHECK_NEAR(most, (2000.0 - 3.2 * 268.0) / (TT_OMEGA * 2.718281828), 1.5);
    LNV_CHECK_NEAR(tt_at_(view).y, 400.0f, 0.0f);
    LNV_CHECK_NEAR(tt_top_(content), -400.0f, 0.0f);
    LNV_CHECK(i < 400);

    /* Pulled beyond the end and thrown back: it goes on into the content. */
    tt_do_(TT_DOWN, 1u, 100.0f, 190.0f, 100 * TT_MS);
    tt_do_(TT_MOVE, 1u, 100.0f, 20.0f, 10 * TT_MS);
    LNV_CHECK(-tt_top_(content) > 440.0f);
    for (i = 1; i <= 10; ++i) tt_do_(TT_MOVE, 1u, 100.0f, 20.0f + (float)i * 14.0f, 10 * TT_MS);
    LNV_CHECK_NEAR(-tt_top_(content), 400.0f + roundf(tt_rubber_(22.0f, 200.0f)), 0.01f);
    tt_do_(TT_UP, 1u, 100.0f, 160.0f, 0);
    (void)tt_settle_();
    LNV_CHECK(tt_at_(view).y > 370.0f && tt_at_(view).y < 390.0f);
    LNV_CHECK_NEAR(tt_top_(content), -tt_at_(view).y, 0.0f);
    tt_close_();
}

static void test_touch_reduced_motion(void)
{
    LnvNode view, content;
    float from;
    LNV_REQUIRE(tt_open_(400.0f, 600.0f));
    view = tt_view_(lnv_ui_root(tt_.ui), 200.0f, 200.0f, 200.0f, 5000.0f, &content);
    lnv_anim_driver_set_reduced_motion(lnv_ui_anim_driver(tt_.ui), true);
    tt_frame_(0);
    tt_do_(TT_DOWN, 1u, 100.0f, 50.0f, 10 * TT_MS);
    tt_do_(TT_MOVE, 1u, 100.0f, 150.0f, 10 * TT_MS);
    LNV_CHECK_NEAR(tt_top_(content), 0.0f, 0.0f); /* never beyond the end */
    tt_do_(TT_UP, 1u, 100.0f, 150.0f, 200 * TT_MS);
    LNV_CHECK_EQ_INT(tt_settle_(), 0);
    tt_drag_(1u, lnv_vec2(100.0f, 190.0f), lnv_vec2(100.0f, 50.0f), 14, 10 * TT_MS);
    from = tt_at_(view).y;
    LNV_CHECK_NEAR(from, 132.0f, 0.01f);
    tt_do_(TT_UP, 1u, 100.0f, 50.0f, 0);
    (void)tt_settle_();
    LNV_CHECK_NEAR(tt_at_(view).y - from, (1000.0 - 12.0) / (4.0 * TT_DECAY), 1.0); /* a quarter of the way */
    tt_drag_(1u, lnv_vec2(100.0f, 190.0f), lnv_vec2(100.0f, 50.0f), 7, 10 * TT_MS); /* and it ends where the content does */
    LNV_CHECK_OK(lnv_node_set_length(tt_.ui, content, LNV_PROP_HEIGHT, lnv_length_dp(ceilf(tt_at_(view).y) + 220.0f)));
    tt_do_(TT_UP, 1u, 100.0f, 50.0f, 0);
    LNV_CHECK(tt_settle_() < 5);
    LNV_CHECK_NEAR(lnv_node_window_bounds(tt_.ui, content).y + lnv_node_window_bounds(tt_.ui, content).h, 200.0f, 0.01f);
    LNV_CHECK_OK(lnv_node_set_length(tt_.ui, content, LNV_PROP_HEIGHT, lnv_length_dp(5000.0f)));
    /* It is asked for while the content is out there. */
    lnv_anim_driver_set_reduced_motion(lnv_ui_anim_driver(tt_.ui), false);
    LNV_CHECK_OK(lnv_scroll_view_scroll_to(tt_.ui, view, lnv_vec2(0.0f, 0.0f), false));
    tt_do_(TT_DOWN, 1u, 100.0f, 50.0f, 10 * TT_MS);
    tt_do_(TT_MOVE, 1u, 100.0f, 150.0f, 10 * TT_MS);
    LNV_CHECK(tt_top_(content) > 20.0f);
    lnv_anim_driver_set_reduced_motion(lnv_ui_anim_driver(tt_.ui), true);
    tt_do_(TT_UP, 1u, 100.0f, 150.0f, 200 * TT_MS);
    LNV_CHECK_NEAR(tt_top_(content), 0.0f, 0.0f);
    LNV_CHECK_EQ_INT(tt_settle_(), 0);
    tt_close_();
}

/* The finger stops what glides. If it does nothing else, that was all: no click. */
static void test_touch_press_stops_the_glide(void)
{
    LnvNode view, content, button;
    float at;
    LNV_REQUIRE(tt_open_(400.0f, 300.0f));
    view = tt_view_(lnv_ui_root(tt_.ui), 200.0f, 200.0f, 200.0f, 5000.0f, &content);
    button = tt_node_(LNV_WIDGET_BUTTON, content, 200.0f, 5000.0f);
    tt_listen_all_(button);
    tt_frame_(0);
    tt_drag_(1u, lnv_vec2(100.0f, 190.0f), lnv_vec2(100.0f, 50.0f), 7, 10 * TT_MS);
    tt_do_(TT_UP, 1u, 100.0f, 50.0f, 0);
    tt_frame_(TT_FRAME_60);
    tt_frame_(TT_FRAME_60);
    tt_.heard = 0u;
    tt_do_(TT_DOWN, 1u, 100.0f, 100.0f, TT_FRAME_60);
    at = tt_at_(view).y;
    LNV_CHECK((lnv_node_states(tt_.ui, button) & LNV_STATE_PRESSED) == 0u);
    LNV_CHECK_EQ_INT(tt_settle_(), 0);
    tt_frame_(700 * TT_MS); /* not a long press either */
    tt_do_(TT_UP, 1u, 101.0f, 100.0f, 50 * TT_MS);
    LNV_CHECK_EQ_INT(tt_settle_(), 0);
    LNV_CHECK_NEAR(tt_at_(view).y, at, 0.0f);
    LNV_CHECK_EQ_U64(tt_.heard, 0u);
    tt_tap_(100.0f, 100.0f); /* the next one is a click */
    LNV_CHECK_EQ_U64(tt_count_(LNV_UI_EVENT_CLICK), 1u);

    /* Or it goes on scrolling, also from beyond the end. */
    LNV_CHECK_OK(lnv_scroll_view_scroll_to(tt_.ui, view, lnv_vec2(0.0f, 0.0f), false));
    tt_do_(TT_DOWN, 1u, 100.0f, 50.0f, 10 * TT_MS);
    tt_do_(TT_MOVE, 1u, 100.0f, 158.0f, 10 * TT_MS);
    tt_do_(TT_UP, 1u, 100.0f, 158.0f, 200 * TT_MS);
    tt_frame_(20 * TT_MS);
    at = tt_top_(content);
    LNV_CHECK(at > 5.0f && at < 42.0f);
    tt_do_(TT_DOWN, 1u, 100.0f, 100.0f, 0);
    LNV_CHECK_EQ_INT(tt_settle_(), 0);
    LNV_CHECK_NEAR(tt_top_(content), at, 1.0f); /* held where it is */
    tt_do_(TT_MOVE, 1u, 100.0f, 120.0f, 10 * TT_MS);
    LNV_CHECK(tt_top_(content) > at);
    tt_do_(TT_MOVE, 1u, 100.0f, 0.0f, 10 * TT_MS);
    LNV_CHECK(tt_at_(view).y > 30.0f);
    tt_do_(TT_UP, 1u, 100.0f, 0.0f, 200 * TT_MS);
    LNV_CHECK_EQ_INT(tt_settle_(), 0);
    /* Held beyond the end and let go without having moved: it comes back. */
    LNV_CHECK_OK(lnv_scroll_view_scroll_to(tt_.ui, view, lnv_vec2(0.0f, 0.0f), false));
    tt_do_(TT_DOWN, 1u, 100.0f, 50.0f, 10 * TT_MS);
    tt_do_(TT_MOVE, 1u, 100.0f, 158.0f, 10 * TT_MS);
    tt_do_(TT_UP, 1u, 100.0f, 158.0f, 200 * TT_MS);
    tt_do_(TT_DOWN, 1u, 100.0f, 100.0f, 0);
    LNV_CHECK(tt_top_(content) > 20.0f);
    tt_do_(TT_UP, 1u, 100.0f, 100.0f, 20 * TT_MS);
    (void)tt_settle_();
    LNV_CHECK_NEAR(tt_top_(content), 0.0f, 0.0f);
    tt_close_();
}

/* The wheel, a function and the property take over from the finger, and nothing stays out there. */
static void test_touch_others_take_over(void)
{
    LnvNode view, content;
    LnvEvent ev;
    LnvValue v;
    int how;
    for (how = 0; how < 4; ++how) {
        LNV_REQUIRE(tt_open_(400.0f, 300.0f));
        view = tt_view_(lnv_ui_root(tt_.ui), 200.0f, 200.0f, 200.0f, 5000.0f, &content);
        LNV_CHECK_OK(lnv_node_set_bool(tt_.ui, view, LNV_PROP_SMOOTH_SCROLL, true));
        tt_frame_(0);
        tt_do_(TT_DOWN, 1u, 100.0f, 50.0f, 10 * TT_MS);
        tt_do_(TT_MOVE, 1u, 100.0f, 158.0f, 10 * TT_MS);
        LNV_CHECK(tt_top_(content) > 40.0f);
        if (how >= 2) tt_do_(TT_UP, 1u, 100.0f, 158.0f, 200 * TT_MS);
        if (how == 0 || how == 2) {
            memset(&ev, 0, sizeof(ev));
            ev.type = LNV_EVENT_POINTER_WHEEL;
            ev.timestamp_ns = tt_.t;
            ev.u.pointer.x = 100.0f;
            ev.u.pointer.y = 100.0f;
            ev.u.pointer.wheel_y = -1.0f;
            LNV_CHECK_OK(lnv_ui_push_event(tt_.ui, &ev));
        } else if (how == 1) {
            LNV_CHECK_OK(lnv_scroll_view_scroll_to(tt_.ui, view, lnv_vec2(0.0f, 48.0f), true));
        } else {
            memset(&v, 0, sizeof(v));
            v.type = LNV_VALUE_POINT;
            v.u.vec2 = lnv_vec2(0.0f, 48.0f);
            LNV_CHECK_OK(lnv_node_set(tt_.ui, view, LNV_PROP_SCROLL_OFFSET, &v));
        }
        (void)tt_settle_();
        LNV_CHECK_NEAR(tt_at_(view).y, 48.0f, 0.01f);
        LNV_CHECK_NEAR(tt_top_(content), -48.0f, 0.01f);
        if (how < 2) { /* the finger is still there and goes on */
            tt_do_(TT_MOVE, 1u, 100.0f, 148.0f, 10 * TT_MS);
            LNV_CHECK_NEAR(tt_at_(view).y, 58.0f, 0.01f);
            tt_do_(TT_UP, 1u, 100.0f, 148.0f, 200 * TT_MS);
        }
        LNV_CHECK_EQ_INT(tt_settle_(), 0);
        tt_close_();
    }
}

/* ==== Whose drag it is ======================================================================= */

static void test_touch_nested(void)
{
    LnvNode outer, inner, page, in_page;
    LNV_REQUIRE(tt_open_(400.0f, 400.0f));
    outer = tt_view_(lnv_ui_root(tt_.ui), 300.0f, 300.0f, 300.0f, 1000.0f, &page);
    inner = tt_view_(page, 300.0f, 200.0f, 300.0f, 260.0f, &in_page);
    tt_frame_(0);
    /* The inner one first, as long as it can, and beyond that; the outer one does not get the rest of the drag. */
    tt_do_(TT_DOWN, 1u, 100.0f, 190.0f, 10 * TT_MS);
    tt_do_(TT_MOVE, 1u, 100.0f, 172.0f, 10 * TT_MS);
    tt_do_(TT_MOVE, 1u, 100.0f, 22.0f, 10 * TT_MS);
    LNV_CHECK_NEAR(tt_at_(inner).y, 60.0f, 0.01f);
    LNV_CHECK_NEAR(tt_at_(outer).y, 0.0f, 0.0f);
    LNV_CHECK(tt_top_(in_page) < -61.0f);
    tt_do_(TT_UP, 1u, 100.0f, 22.0f, 0); /* fast: also what is left of the speed stays inside */
    (void)tt_settle_();
    LNV_CHECK_NEAR(tt_at_(outer).y, 0.0f, 0.0f);
    LNV_CHECK_NEAR(tt_top_(in_page), -60.0f, 0.0f);
    /* It is at its end: the next drag is for the outer one. */
    tt_do_(TT_DOWN, 1u, 100.0f, 190.0f, 10 * TT_MS);
    tt_do_(TT_MOVE, 1u, 100.0f, 162.0f, 10 * TT_MS);
    LNV_CHECK_NEAR(tt_at_(inner).y, 60.0f, 0.0f);
    LNV_CHECK_NEAR(tt_at_(outer).y, 20.0f, 0.01f);
    tt_do_(TT_UP, 1u, 100.0f, 162.0f, 200 * TT_MS);
    /* And the other way the inner one again. */
    tt_do_(TT_DOWN, 1u, 100.0f, 100.0f, 10 * TT_MS);
    tt_do_(TT_MOVE, 1u, 100.0f, 118.0f, 10 * TT_MS);
    LNV_CHECK_NEAR(tt_at_(inner).y, 50.0f, 0.01f);
    tt_do_(TT_UP, 1u, 100.0f, 118.0f, 200 * TT_MS);
    /* Both at the end: the inner one is pulled over it. */
    LNV_CHECK_OK(lnv_scroll_view_scroll_to(tt_.ui, inner, lnv_vec2(0.0f, 0.0f), false));
    LNV_CHECK_OK(lnv_scroll_view_scroll_to(tt_.ui, outer, lnv_vec2(0.0f, 0.0f), false));
    tt_frame_(TT_FRAME_60);
    tt_do_(TT_DOWN, 1u, 100.0f, 50.0f, 10 * TT_MS);
    tt_do_(TT_MOVE, 1u, 100.0f, 108.0f, 10 * TT_MS);
    LNV_CHECK_NEAR(tt_top_(page), 0.0f, 0.0f);
    LNV_CHECK_NEAR(tt_top_(in_page), roundf(tt_rubber_(50.0f, 200.0f)), 0.01f);
    tt_do_(TT_UP, 1u, 100.0f, 108.0f, 0);
    (void)tt_settle_();
    /* An inner view whose content fits is not there for a finger. */
    LNV_CHECK_OK(lnv_node_set_length(tt_.ui, in_page, LNV_PROP_HEIGHT, lnv_length_dp(100.0f)));
    tt_frame_(TT_FRAME_60);
    tt_do_(TT_DOWN, 1u, 100.0f, 100.0f, 10 * TT_MS);
    tt_do_(TT_MOVE, 1u, 100.0f, 158.0f, 10 * TT_MS);
    LNV_CHECK(tt_top_(page) > 10.0f);
    LNV_CHECK_NEAR(tt_top_(in_page), tt_top_(page), 0.0f);
    tt_do_(TT_UP, 1u, 100.0f, 158.0f, 0);
    (void)tt_settle_();
    tt_close_();
}

/* The longer axis decides, once and for all; a view that does not scroll that way leaves it to the next one. */
static void test_touch_axes(void)
{
    LnvNode outer, inner, page, free_view;
    LNV_REQUIRE(tt_open_(800.0f, 400.0f));
    outer = tt_view_(lnv_ui_root(tt_.ui), 300.0f, 300.0f, 300.0f, 1000.0f, &page);
    inner = tt_view_(page, 300.0f, 200.0f, 1000.0f, 400.0f, NULL);
    LNV_CHECK_OK(lnv_node_set_enum(tt_.ui, inner, LNV_PROP_SCROLL_Y, LNV_PROP_SCROLL_Y_NONE));
    tt_frame_(0);
    tt_do_(TT_DOWN, 1u, 200.0f, 100.0f, 10 * TT_MS);
    tt_do_(TT_MOVE, 1u, 170.0f, 75.0f, 10 * TT_MS); /* 30, 25 */
    LNV_CHECK(tt_at_(inner).x > 20.0f && tt_at_(inner).x < 24.01f);
    tt_do_(TT_MOVE, 1u, 170.0f, 0.0f, 10 * TT_MS);
    LNV_CHECK(tt_at_(inner).x > 20.0f && tt_at_(inner).x < 24.01f);
    LNV_CHECK_NEAR(tt_at_(outer).y, 0.0f, 0.0f);
    tt_do_(TT_UP, 1u, 170.0f, 0.0f, 200 * TT_MS);
    tt_do_(TT_DOWN, 1u, 200.0f, 100.0f, 10 * TT_MS);
    tt_do_(TT_MOVE, 1u, 175.0f, 70.0f, 10 * TT_MS); /* 25, 30 */
    LNV_CHECK(tt_at_(inner).x < 24.01f);
    LNV_CHECK(tt_at_(outer).y > 20.0f);
    tt_do_(TT_UP, 1u, 175.0f, 70.0f, 200 * TT_MS);
    /* One that goes both ways goes one way at a time as well. */
    lnv_node_destroy(tt_.ui, outer);
    free_view = tt_view_(lnv_ui_root(tt_.ui), 300.0f, 300.0f, 2000.0f, 2000.0f, NULL);
    tt_frame_(TT_FRAME_60);
    tt_do_(TT_DOWN, 1u, 200.0f, 200.0f, 10 * TT_MS);
    tt_do_(TT_MOVE, 1u, 172.0f, 200.0f, 10 * TT_MS);
    tt_do_(TT_MOVE, 1u, 152.0f, 100.0f, 10 * TT_MS);
    LNV_CHECK_NEAR(tt_at_(free_view).x, 40.0f, 0.01f);
    LNV_CHECK_NEAR(tt_at_(free_view).y, 0.0f, 0.0f);
    tt_do_(TT_UP, 1u, 152.0f, 100.0f, 200 * TT_MS);
    /* Turned by a quarter: the axes are those of the view. */
    {
        LnvValue v;
        const float s = 1.0f, c = 0.0f;
        memset(&v, 0, sizeof(v));
        v.type = LNV_VALUE_TRANSFORM;
        v.u.transform = lnv_mat3_identity();
        v.u.transform.m[0] = c;
        v.u.transform.m[1] = s;
        v.u.transform.m[3] = -s;
        v.u.transform.m[4] = c;
        LNV_CHECK_OK(lnv_node_set(tt_.ui, free_view, LNV_PROP_TRANSFORM, &v));
    }
    LNV_CHECK_OK(lnv_scroll_view_scroll_to(tt_.ui, free_view, lnv_vec2(0.0f, 0.0f), false));
    tt_frame_(TT_FRAME_60);
    tt_do_(TT_DOWN, 1u, 100.0f, 150.0f, 10 * TT_MS);
    tt_do_(TT_MOVE, 1u, 128.0f, 150.0f, 10 * TT_MS); /* to the right: that is up in the view */
    LNV_CHECK_NEAR(tt_at_(free_view).x, 0.0f, 0.0f);
    LNV_CHECK_NEAR(tt_at_(free_view).y, 20.0f, 0.01f);
    tt_do_(TT_UP, 1u, 128.0f, 150.0f, 200 * TT_MS);
    tt_close_();
}

static float tt_float_(LnvNode n, LnvPropId p)
{
    LnvValue v;
    LNV_CHECK_OK(lnv_node_get(tt_.ui, n, p, &v));
    return v.type == LNV_VALUE_FLOAT ? v.u.f : -1.0f;
}

/* Widgets that follow a finger on their own axis keep it; on the other one the page scrolls and they do nothing. */
static void test_touch_widgets_on_their_axis(void)
{
    LnvNode view, content, slider, split, field, picker, a, b;
    LnvValue v;
    LnvRect r;
    float was;
    LNV_REQUIRE(tt_open_(400.0f, 400.0f));
    view = tt_view_(lnv_ui_root(tt_.ui), 300.0f, 300.0f, 300.0f, 2000.0f, &content);
    slider = tt_node_(LNV_WIDGET_SLIDER, content, 300.0f, 30.0f);
    LNV_CHECK_OK(lnv_node_set_float(tt_.ui, slider, LNV_PROP_MAX, 100.0f));
    split = tt_node_(LNV_WIDGET_SPLIT_VIEW, content, 300.0f, 60.0f);
    a = tt_node_(LNV_WIDGET_PANEL, split, -1.0f, -1.0f);
    b = tt_node_(LNV_WIDGET_PANEL, split, -1.0f, -1.0f);
    field = tt_node_(LNV_WIDGET_TEXT_FIELD, content, 300.0f, 30.0f);
    LNV_CHECK_OK(lnv_node_set_string(tt_.ui, field, LNV_PROP_TEXT, "one two three four five six"));
    picker = tt_node_(LNV_WIDGET_COLOR_PICKER, content, 240.0f, -1.0f);
    tt_frame_(0);
    tt_frame_(TT_FRAME_60);

    /* Slider: nothing at the press, all of it with the drag. */
    tt_do_(TT_DOWN, 1u, 100.0f, 15.0f, 10 * TT_MS);
    LNV_CHECK_NEAR(tt_float_(slider, LNV_PROP_VALUE), 0.0f, 0.0f);
    tt_do_(TT_MOVE, 1u, 103.0f, 45.0f, 10 * TT_MS);
    LNV_CHECK_NEAR(tt_at_(view).y, 0.0f, 0.0f); /* over the start */
    tt_do_(TT_MOVE, 1u, 103.0f, -30.0f, 10 * TT_MS);
    LNV_CHECK(tt_at_(view).y > 20.0f);
    LNV_CHECK_NEAR(tt_float_(slider, LNV_PROP_VALUE), 0.0f, 0.0f);
    tt_do_(TT_UP, 1u, 103.0f, -30.0f, 200 * TT_MS);
    LNV_CHECK_OK(lnv_scroll_view_scroll_to(tt_.ui, view, lnv_vec2(0.0f, 0.0f), false));
    (void)tt_settle_();
    tt_do_(TT_DOWN, 1u, 100.0f, 15.0f, 10 * TT_MS);
    tt_do_(TT_MOVE, 1u, 150.0f, 25.0f, 10 * TT_MS);
    LNV_CHECK_NEAR(tt_float_(slider, LNV_PROP_VALUE), 50.0f, 3.0f);
    tt_do_(TT_MOVE, 1u, 200.0f, -200.0f, 10 * TT_MS); /* it stays the slider's */
    LNV_CHECK_NEAR(tt_float_(slider, LNV_PROP_VALUE), 67.0f, 3.0f);
    LNV_CHECK_NEAR(tt_at_(view).y, 0.0f, 0.0f);
    tt_do_(TT_UP, 1u, 200.0f, -200.0f, 10 * TT_MS);
    tt_tap_(30.0f, 15.0f); /* and a tap goes there */
    LNV_CHECK_NEAR(tt_float_(slider, LNV_PROP_VALUE), 8.0f, 4.0f);
    LNV_CHECK_EQ_INT(tt_settle_(), 0);

    /* The splitter */
    r = lnv_node_window_bounds(tt_.ui, a);
    was = r.w;
    tt_do_(TT_DOWN, 1u, r.x + r.w + 1.0f, r.y + 30.0f, 10 * TT_MS);
    tt_do_(TT_MOVE, 1u, r.x + r.w + 41.0f, r.y + 30.0f, 10 * TT_MS);
    tt_do_(TT_UP, 1u, r.x + r.w + 41.0f, r.y + 30.0f, 10 * TT_MS);
    tt_frame_(TT_FRAME_60);
    LNV_CHECK_NEAR(lnv_node_window_bounds(tt_.ui, a).w, was + 40.0f, 1.5f);
    r = lnv_node_window_bounds(tt_.ui, a);
    tt_do_(TT_DOWN, 1u, r.x + r.w + 1.0f, r.y + 50.0f, 10 * TT_MS);
    tt_do_(TT_MOVE, 1u, r.x + r.w + 11.0f, r.y + 10.0f, 10 * TT_MS);
    LNV_CHECK(tt_at_(view).y > 20.0f);
    tt_do_(TT_UP, 1u, r.x + r.w + 11.0f, r.y + 10.0f, 200 * TT_MS);
    LNV_CHECK_NEAR(lnv_node_window_bounds(tt_.ui, a).w, r.w, 0.0f);
    LNV_CHECK_OK(lnv_scroll_view_scroll_to(tt_.ui, view, lnv_vec2(0.0f, 0.0f), false));
    (void)tt_settle_();
    LNV_UNUSED(b);

    /* TextField: along the text it selects, across it the page scrolls and the field does not get the focus. */
    r = lnv_node_window_bounds(tt_.ui, field);
    tt_do_(TT_DOWN, 1u, r.x + 100.0f, r.y + 15.0f, 10 * TT_MS);
    tt_do_(TT_MOVE, 1u, r.x + 100.0f, r.y - 25.0f, 10 * TT_MS);
    tt_do_(TT_UP, 1u, r.x + 100.0f, r.y - 25.0f, 200 * TT_MS);
    LNV_CHECK(tt_at_(view).y > 20.0f);
    LNV_CHECK(lnv_ui_focused(tt_.ui).id != field.id);
    LNV_CHECK_OK(lnv_scroll_view_scroll_to(tt_.ui, view, lnv_vec2(0.0f, 0.0f), false));
    (void)tt_settle_();
    tt_do_(TT_DOWN, 1u, r.x + 100.0f, r.y + 15.0f, 10 * TT_MS);
    tt_do_(TT_MOVE, 1u, r.x + 20.0f, r.y + 15.0f, 10 * TT_MS);
    tt_do_(TT_UP, 1u, r.x + 20.0f, r.y + 15.0f, 10 * TT_MS);
    LNV_CHECK_EQ_U64(lnv_ui_focused(tt_.ui).id, field.id);
    LNV_CHECK_NEAR(tt_at_(view).y, 0.0f, 0.0f);

    /* The plane of a ColorPicker follows both ways. */
    r = lnv_node_window_bounds(tt_.ui, picker);
    LNV_CHECK_OK(lnv_node_get(tt_.ui, picker, LNV_PROP_COLOR, &v));
    tt_do_(TT_DOWN, 1u, r.x + 100.0f, r.y + 80.0f, 10 * TT_MS);
    tt_do_(TT_MOVE, 1u, r.x + 100.0f, r.y + 30.0f, 10 * TT_MS);
    LNV_CHECK_NEAR(tt_at_(view).y, 0.0f, 0.0f);
    {
        LnvValue now;
        LNV_CHECK_OK(lnv_node_get(tt_.ui, picker, LNV_PROP_COLOR, &now));
        LNV_CHECK(memcmp(&now.u.color, &v.u.color, sizeof(v.u.color)) != 0);
    }
    tt_do_(TT_UP, 1u, r.x + 100.0f, r.y + 30.0f, 10 * TT_MS);
    tt_close_();
}

/* An application that wants the drag says so in onDragStart, and one that draws where the finger is captures the pointer. */
static void tt_capture_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LNV_UNUSED(user);
    if (ev->input != NULL) LNV_CHECK_OK(lnv_node_capture_pointer(ui, ev->current, ev->input->u.pointer.pointer_id));
}

static void test_touch_application_keeps_the_drag(void)
{
    static const LnvUiEventType kept[] = {LNV_UI_EVENT_DRAG_START, LNV_UI_EVENT_DRAG_MOVE, LNV_UI_EVENT_DRAG_END, 0u};
    static const LnvUiEventType told[] = {LNV_UI_EVENT_POINTER_DOWN, LNV_UI_EVENT_DRAG_START, LNV_UI_EVENT_POINTER_CANCEL,
                                          LNV_UI_EVENT_DRAG_END, 0u};
    static const LnvUiEventType mine[] = {LNV_UI_EVENT_POINTER_DOWN, LNV_UI_EVENT_DRAG_START, LNV_UI_EVENT_POINTER_MOVE,
                                          LNV_UI_EVENT_DRAG_MOVE, LNV_UI_EVENT_POINTER_MOVE, LNV_UI_EVENT_POINTER_UP,
                                          LNV_UI_EVENT_DRAG_END, 0u};
    LnvNode view, content, spot;
    int turn;
    for (turn = 0; turn < 4; ++turn) {
        LNV_REQUIRE(tt_open_(400.0f, 300.0f));
        view = tt_view_(lnv_ui_root(tt_.ui), 200.0f, 200.0f, 200.0f, 1000.0f, &content);
        spot = tt_node_(LNV_WIDGET_PANEL, content, 200.0f, 200.0f);
        if (turn == 0 || turn == 3) {
            tt_listen_(spot, LNV_UI_EVENT_DRAG_START);
            tt_listen_(spot, LNV_UI_EVENT_DRAG_MOVE);
            tt_listen_(spot, LNV_UI_EVENT_DRAG_END);
            tt_listen_(spot, LNV_UI_EVENT_SWIPE);
            tt_listen_(spot, LNV_UI_EVENT_CLICK);
            if (turn == 0) tt_.handle = LNV_UI_EVENT_DRAG_START;
        } else {
            tt_listen_gestures_(spot);
            tt_listen_pointer_(spot);
            if (turn == 2) LNV_CHECK_OK(lnv_node_on(tt_.ui, spot, LNV_UI_EVENT_POINTER_DOWN, 0u, tt_capture_, NULL, NULL));
        }
        tt_frame_(0);
        tt_do_(TT_DOWN, 1u, 100.0f, 150.0f, 10 * TT_MS);
        LNV_CHECK_EQ_U64(tt_count_(LNV_UI_EVENT_POINTER_DOWN), turn == 1 || turn == 2 ? 1u : 0u); /* it draws: at once */
        tt_do_(TT_MOVE, 1u, 100.0f, 130.0f, 10 * TT_MS);
        tt_do_(TT_MOVE, 1u, 100.0f, 110.0f, 10 * TT_MS);
        LNV_CHECK_NEAR(tt_at_(view).y, turn == 1 || turn == 3 ? 32.0f : 0.0f, 0.01f);
        tt_do_(TT_UP, 1u, 100.0f, 110.0f, 200 * TT_MS);
        if (turn == 0) {
            LNV_CHECK(tt_heard_(kept));
            tt_.heard = 0u;
            tt_drag_(1u, lnv_vec2(100.0f, 150.0f), lnv_vec2(100.0f, 110.0f), 2, 10 * TT_MS);
            tt_do_(LNV_EVENT_POINTER_CANCEL, 1u, 100.0f, 110.0f, 10 * TT_MS);
            LNV_CHECK(tt_heard_(kept));
        }
        if (turn == 1) LNV_CHECK(tt_heard_(told));
        if (turn == 2) LNV_CHECK(tt_heard_(mine));
        if (turn == 3) LNV_CHECK_EQ_U64(tt_.heard, 2u); /* START and END */
        LNV_CHECK_EQ_INT(tt_settle_(), 0);
        tt_close_();
    }
}

/* The system says that a finger is lifted, but not where. */
static void test_touch_lifted_nowhere(void)
{
    LnvNode spot;
    LNV_REQUIRE(tt_open_(400.0f, 300.0f));
    spot = tt_node_(LNV_WIDGET_PANEL, lnv_ui_root(tt_.ui), 200.0f, 200.0f);
    tt_listen_gestures_(spot);
    tt_listen_pointer_(spot);
    tt_frame_(0);
    tt_do_(TT_DOWN, 1u, 60.0f, 50.0f, 10 * TT_MS);
    tt_do_(TT_UP, 1u, NAN, 50.0f, 10 * TT_MS);
    LNV_CHECK_EQ_U64(tt_count_(LNV_UI_EVENT_CLICK), 1u);
    LNV_CHECK_NEAR(tt_last_(LNV_UI_EVENT_POINTER_UP)->at.x, 60.0f, 0.0f);
    LNV_CHECK_NEAR(tt_last_(LNV_UI_EVENT_POINTER_UP)->at.y, 50.0f, 0.0f);
    tt_do_(TT_UP, 1u, NAN, NAN, 10 * TT_MS); /* and there was none */
    LNV_CHECK_EQ_U64(tt_count_(LNV_UI_EVENT_POINTER_UP), 1u);
    tt_close_();
}

/* Nothing takes the drag: the node hears of a drag, but of no press. */
static void test_touch_nobody_takes_it(void)
{
    static const LnvUiEventType drag[] = {LNV_UI_EVENT_DRAG_START, LNV_UI_EVENT_DRAG_MOVE, LNV_UI_EVENT_DRAG_END, 0u};
    LnvNode view, content, button;
    LNV_REQUIRE(tt_open_(400.0f, 300.0f));
    view = tt_view_(lnv_ui_root(tt_.ui), 200.0f, 200.0f, 200.0f, 1000.0f, &content);
    button = tt_node_(LNV_WIDGET_BUTTON, content, 200.0f, 200.0f);
    tt_listen_all_(button);
    tt_frame_(0);
    tt_do_(TT_DOWN, 1u, 150.0f, 100.0f, 10 * TT_MS);
    tt_do_(TT_MOVE, 1u, 120.0f, 100.0f, 200 * TT_MS);
    tt_do_(TT_MOVE, 1u, 110.0f, 100.0f, 200 * TT_MS);
    tt_do_(TT_UP, 1u, 110.0f, 100.0f, 200 * TT_MS);
    LNV_CHECK(tt_heard_(drag));
    LNV_CHECK_NEAR(tt_at_(view).y, 0.0f, 0.0f);
    LNV_CHECK((lnv_node_states(tt_.ui, button) & LNV_STATE_PRESSED) == 0u);
    tt_close_();
}

/* What the finger is on goes away: whoever has heard of the press hears that it is over, and nobody else does. */
static void test_touch_what_it_is_on_goes(void)
{
    uint32_t told;
    for (told = 0u; told < 2u; ++told) {
        LnvNode content, button;
        LNV_REQUIRE(tt_open_(400.0f, 300.0f));
        (void)tt_view_(lnv_ui_root(tt_.ui), 200.0f, 200.0f, 200.0f, 1000.0f, &content);
        button = tt_node_(LNV_WIDGET_BUTTON, content, 200.0f, 200.0f);
        tt_listen_gestures_(button);
        if (told != 0u) tt_listen_pointer_(button);
        tt_frame_(0);
        tt_do_(TT_DOWN, 1u, 150.0f, 100.0f, 10 * TT_MS);
        tt_do_(TT_MOVE, 1u, 120.0f, 100.0f, 200 * TT_MS);
        LNV_CHECK_EQ_U64(tt_count_(LNV_UI_EVENT_POINTER_DOWN), told);
        LNV_CHECK_EQ_U64(tt_count_(LNV_UI_EVENT_DRAG_START), 1u);
        if (told == 0u) tt_listen_(button, LNV_UI_EVENT_POINTER_CANCEL); /* any sooner, and it would be told of the press */
        LNV_CHECK_OK(lnv_node_detach(tt_.ui, button));
        LNV_CHECK_EQ_U64(tt_count_(LNV_UI_EVENT_DRAG_END), 1u);
        lnv_node_destroy(tt_.ui, button);
        tt_do_(TT_UP, 1u, 120.0f, 100.0f, 10 * TT_MS);
        LNV_CHECK_EQ_U64(tt_count_(LNV_UI_EVENT_POINTER_CANCEL), told);
        LNV_CHECK_EQ_U64(tt_count_(LNV_UI_EVENT_DRAG_END), 1u);
        tt_close_();
    }
}

/* A class of the application on top of a ScrollView, which does something of its own with the pointer after a long press. The view
 * never holds it, so it is the class that does, and it keeps it. */
static uint32_t g_tt_moves;
static bool tt_holds_(const LnvWidgetSelf *self, LnvUiEvent *event)
{
    if (event->type == LNV_UI_EVENT_POINTER_DOWN) {
        LNV_CHECK_OK(lnv_node_capture_pointer(self->ui, self->node, event->input->u.pointer.pointer_id));
        return true;
    }
    if (event->type == LNV_UI_EVENT_POINTER_MOVE) g_tt_moves++;
    return false;
}

static void test_touch_extended_view_holds(void)
{
    static LnvWidgetCallbacks cb;
    LnvWidgetClassDesc d = lnv_widget_class_desc_default();
    LnvWidgetClassId id = 0u;
    LnvNode view, content;
    int i;
    LNV_REQUIRE(tt_open_(400.0f, 300.0f));
    cb = lnv_widget_callbacks_init();
    cb.event = tt_holds_;
    d.name = "Holds";
    d.base = "ScrollView";
    d.content = LNV_CONTENT_SINGLE;
    d.callbacks = &cb;
    d.flags = LNV_WIDGET_CLASS_EXTENDS_BASE;
    LNV_REQUIRE(lnv_ui_register_widget(tt_.ui, &d, &id) == LNV_OK);
    view = tt_node_(id, lnv_ui_root(tt_.ui), 200.0f, 200.0f);
    content = tt_node_(LNV_WIDGET_COLUMN, view, 200.0f, 1000.0f);
    LNV_CHECK(lnv_node_is_valid(tt_.ui, content));
    tt_frame_(0);
    g_tt_moves = 0u;
    tt_drag_(1u, lnv_vec2(100.0f, 150.0f), lnv_vec2(100.0f, 100.0f), 5, 10 * TT_MS);
    tt_do_(TT_UP, 1u, 100.0f, 100.0f, 200 * TT_MS);
    LNV_CHECK_NEAR(tt_at_(view).y, 42.0f, 0.01f); /* like any other */
    LNV_CHECK_EQ_U64(g_tt_moves, 0u);
    tt_do_(TT_DOWN, 1u, 100.0f, 150.0f, 10 * TT_MS);
    tt_frame_(520 * TT_MS);
    for (i = 1; i <= 5; ++i) tt_do_(TT_MOVE, 1u, 100.0f, 150.0f - 10.0f * (float)i, 10 * TT_MS);
    tt_do_(TT_UP, 1u, 100.0f, 100.0f, 200 * TT_MS);
    LNV_CHECK_NEAR(tt_at_(view).y, 42.0f, 0.01f);
    LNV_CHECK_EQ_U64(g_tt_moves, 5u);
    tt_close_();
}

static void test_touch_long_press(void)
{
    static const LnvUiEventType rest[] = {LNV_UI_EVENT_POINTER_DOWN, LNV_UI_EVENT_LONG_PRESS, 0u};
    LnvNode view, content, button;
    int64_t deadline, t0;
    LNV_REQUIRE(tt_open_(400.0f, 300.0f));
    view = tt_view_(lnv_ui_root(tt_.ui), 200.0f, 200.0f, 200.0f, 1000.0f, &content);
    button = tt_node_(LNV_WIDGET_BUTTON, content, 200.0f, 200.0f);
    tt_listen_all_(button);
    tt_frame_(0);
    tt_do_(TT_DOWN, 1u, 100.0f, 100.0f, 10 * TT_MS);
    t0 = tt_.t;
    (void)tt_settle_();
    deadline = INT64_MAX;
    LNV_CHECK(!lnv_ui_needs_frame(tt_.ui, &deadline));
    LNV_CHECK_EQ_INT(deadline, t0 + 500 * TT_MS);
    tt_frame_(t0 + 499 * TT_MS - tt_.t);
    LNV_CHECK_EQ_U64(tt_.heard, 0u);
    tt_frame_(1 * TT_MS);
    LNV_CHECK(tt_heard_(rest));
    /* Nobody has done anything for it: a drag scrolls all the same. */
    tt_do_(TT_MOVE, 1u, 100.0f, 80.0f, 10 * TT_MS);
    LNV_CHECK_NEAR(tt_at_(view).y, 12.0f, 0.01f);
    LNV_CHECK_EQ_U64(tt_count_(LNV_UI_EVENT_POINTER_CANCEL), 1u);
    tt_do_(TT_UP, 1u, 100.0f, 80.0f, 200 * TT_MS);
    LNV_CHECK_EQ_U64(tt_count_(LNV_UI_EVENT_CLICK), 0u);

    /* Somebody has: it does not. */
    tt_.heard = 0u;
    tt_.handle = LNV_UI_EVENT_LONG_PRESS;
    tt_do_(TT_DOWN, 1u, 100.0f, 100.0f, 10 * TT_MS);
    tt_frame_(500 * TT_MS);
    tt_do_(TT_MOVE, 1u, 100.0f, 60.0f, 10 * TT_MS);
    tt_do_(TT_UP, 1u, 100.0f, 60.0f, 200 * TT_MS);
    LNV_CHECK_NEAR(tt_at_(view).y, 12.0f, 0.01f);
    LNV_CHECK_EQ_U64(tt_count_(LNV_UI_EVENT_DRAG_END), 1u);
    LNV_CHECK_EQ_U64(tt_count_(LNV_UI_EVENT_POINTER_UP), 1u);
    tt_.handle = 0u;

    /* The frame is late: what counts is when the finger did it. */
    tt_.heard = 0u;
    tt_do_(TT_DOWN, 1u, 100.0f, 100.0f, 10 * TT_MS);
    tt_push_(TT_MOVE, 1u, 100.0f, 80.0f, tt_.t + 100 * TT_MS);
    tt_frame_(800 * TT_MS);
    LNV_CHECK_EQ_U64(tt_count_(LNV_UI_EVENT_LONG_PRESS), 0u);
    LNV_CHECK_NEAR(tt_at_(view).y, 24.0f, 0.01f);
    tt_do_(TT_UP, 1u, 100.0f, 80.0f, 200 * TT_MS);
    tt_.heard = 0u;
    tt_do_(TT_DOWN, 1u, 100.0f, 100.0f, 10 * TT_MS);
    tt_push_(TT_MOVE, 1u, 100.0f, 80.0f, tt_.t + 600 * TT_MS); /* it had rested before that */
    tt_frame_(800 * TT_MS);
    LNV_CHECK_EQ_U64(tt_count_(LNV_UI_EVENT_LONG_PRESS), 1u);
    tt_do_(TT_UP, 1u, 100.0f, 80.0f, 200 * TT_MS);
    tt_.heard = 0u;
    tt_do_(TT_DOWN, 1u, 100.0f, 100.0f, 10 * TT_MS);
    tt_push_(TT_UP, 1u, 100.0f, 100.0f, tt_.t + 100 * TT_MS);
    tt_frame_(800 * TT_MS);
    LNV_CHECK_EQ_U64(tt_count_(LNV_UI_EVENT_LONG_PRESS), 0u);
    LNV_CHECK_EQ_U64(tt_count_(LNV_UI_EVENT_CLICK), 1u);
    tt_close_();
}

static LnvTextRange tt_selection_(LnvNode node)
{
    LnvSemanticInfo info;
    LnvTextRange r = {0u, 0u};
    memset(&info, 0, sizeof(info));
    info.size = (uint32_t)sizeof(info);
    LNV_CHECK_OK(lnv_ui_semantic_info(tt_.ui, lnv_semantic_id_node(node), &info));
    if (info.has_text_selection) {
        r.start_byte = info.text_sel_start;
        r.end_byte = info.text_sel_end;
    }
    return r;
}

/* A finger scrolls a TextArea; it selects after it has rested, by words. */
static void test_touch_text_area(void)
{
    static char text[4096];
    LnvNode area, field;
    LnvTextRange sel;
    uint32_t i, n = 0u;
    int turn;
    for (i = 0u; i < 100u; ++i) {
        const int wrote = snprintf(text + n, sizeof(text) - n, "word%02u and more\n", i);
        LNV_REQUIRE(wrote > 0 && (size_t)wrote < sizeof(text) - n);
        n += (uint32_t)wrote;
    }
    LNV_REQUIRE(tt_open_(400.0f, 300.0f));
    area = tt_node_(LNV_WIDGET_TEXT_AREA, lnv_ui_root(tt_.ui), 300.0f, 200.0f);
    LNV_CHECK_OK(lnv_node_set_string(tt_.ui, area, LNV_PROP_TEXT, text));
    tt_listen_(area, LNV_UI_EVENT_LONG_PRESS);
    tt_listen_(area, LNV_UI_EVENT_SCROLL);
    tt_listen_(area, LNV_UI_EVENT_SELECTION_CHANGE);
    tt_frame_(0);
    tt_frame_(TT_FRAME_60);
    tt_do_(TT_DOWN, 1u, 30.0f, 150.0f, 10 * TT_MS);
    LNV_CHECK_EQ_U64(lnv_ui_focused(tt_.ui).id, 0u);
    tt_do_(TT_MOVE, 1u, 60.0f, 82.0f, 10 * TT_MS);
    LNV_CHECK_NEAR(tt_last_(LNV_UI_EVENT_SCROLL)->center.y, 61.0f, 3.0f);
    tt_do_(TT_UP, 1u, 60.0f, 82.0f, 200 * TT_MS);
    sel = tt_selection_(area);
    LNV_CHECK_EQ_U64(sel.start_byte, sel.end_byte);
    LNV_CHECK_EQ_U64(lnv_ui_focused(tt_.ui).id, 0u); /* no keyboard */
    tt_drag_(1u, lnv_vec2(60.0f, 82.0f), lnv_vec2(60.0f, 180.0f), 2, 10 * TT_MS);
    tt_do_(TT_UP, 1u, 60.0f, 180.0f, 200 * TT_MS);
    (void)tt_settle_();
    LNV_CHECK_NEAR(tt_last_(LNV_UI_EVENT_SCROLL)->center.y, 0.0f, 0.0f);
    tt_.heard = 0u;

    for (turn = 0; turn < 2; ++turn) { /* one that has nothing to scroll waits as well */
        if (turn == 1) LNV_CHECK_OK(lnv_node_set_string(tt_.ui, area, LNV_PROP_TEXT, "word00 and more\nword01 and more"));
        tt_frame_(TT_FRAME_60);
        tt_.heard = 0u;
        tt_do_(TT_DOWN, 1u, 20.0f, 16.0f, 10 * TT_MS);
        tt_frame_(500 * TT_MS);
        LNV_CHECK_EQ_U64(tt_count_(LNV_UI_EVENT_LONG_PRESS), 1u); /* the application may show a menu */
        LNV_CHECK_EQ_U64(lnv_ui_focused(tt_.ui).id, area.id);
        LNV_CHECK_EQ_U64(tt_count_(LNV_UI_EVENT_SELECTION_CHANGE), 2u); /* the caret with the press, and then the word */
        sel = tt_selection_(area);
        LNV_CHECK_EQ_U64(sel.start_byte, 0u);
        LNV_CHECK_EQ_U64(sel.end_byte, 6u);
        tt_do_(TT_MOVE, 1u, 20.0f, 40.0f, 10 * TT_MS); /* the next line */
        LNV_CHECK_EQ_U64(tt_count_(LNV_UI_EVENT_SCROLL), 0u);
        sel = tt_selection_(area);
        LNV_CHECK_EQ_U64(sel.start_byte, 0u);
        LNV_CHECK_EQ_U64(sel.end_byte, 22u);
        tt_do_(TT_UP, 1u, 20.0f, 40.0f, 10 * TT_MS);
    }
    lnv_node_destroy(tt_.ui, area);

    /* In a field that is not in anything that scrolls, a drag selects at once, as before. */
    field = tt_node_(LNV_WIDGET_TEXT_FIELD, lnv_ui_root(tt_.ui), 300.0f, 30.0f);
    LNV_CHECK_OK(lnv_node_set_string(tt_.ui, field, LNV_PROP_TEXT, "word00 and more"));
    tt_frame_(TT_FRAME_60);
    tt_do_(TT_DOWN, 1u, 20.0f, 15.0f, 10 * TT_MS);
    LNV_CHECK_EQ_U64(lnv_ui_focused(tt_.ui).id, field.id);
    tt_frame_(500 * TT_MS);
    sel = tt_selection_(field);
    LNV_CHECK_EQ_U64(sel.start_byte, 0u);
    LNV_CHECK_EQ_U64(sel.end_byte, 6u);
    tt_do_(TT_UP, 1u, 20.0f, 15.0f, 10 * TT_MS);
    tt_close_();
}

/* ==== Two fingers ============================================================================ */

static void test_touch_second_finger(void)
{
    LnvNode view, content, button, outside;
    LNV_REQUIRE(tt_open_(400.0f, 300.0f));
    view = tt_view_(lnv_ui_root(tt_.ui), 200.0f, 200.0f, 200.0f, 1000.0f, &content);
    button = tt_node_(LNV_WIDGET_BUTTON, content, 200.0f, 1000.0f);
    outside = tt_node_(LNV_WIDGET_BUTTON, lnv_ui_root(tt_.ui), 100.0f, 40.0f);
    {
        LnvValue v;
        memset(&v, 0, sizeof(v));
        v.type = LNV_VALUE_THICKNESS;
        v.u.thickness = lnv_thickness(250.0f, 0.0f, 0.0f, 0.0f);
        LNV_CHECK_OK(lnv_node_set(tt_.ui, outside, LNV_PROP_MARGIN, &v));
    }
    tt_listen_all_(button);
    tt_listen_(outside, LNV_UI_EVENT_CLICK);
    tt_frame_(0);
    tt_drag_(1u, lnv_vec2(100.0f, 150.0f), lnv_vec2(100.0f, 122.0f), 2, 10 * TT_MS);
    LNV_CHECK_NEAR(tt_at_(view).y, 20.0f, 0.01f);
    tt_.heard = 0u;
    /* Nobody wants two fingers here: the second one changes nothing, and does nothing. */
    tt_do_(TT_DOWN, 2u, 50.0f, 50.0f, 10 * TT_MS);
    tt_do_(TT_MOVE, 2u, 50.0f, 90.0f, 10 * TT_MS);
    LNV_CHECK_NEAR(tt_at_(view).y, 20.0f, 0.01f);
    tt_do_(TT_MOVE, 1u, 100.0f, 112.0f, 10 * TT_MS);
    LNV_CHECK_NEAR(tt_at_(view).y, 30.0f, 0.01f);
    tt_do_(TT_UP, 2u, 50.0f, 90.0f, 10 * TT_MS);
    LNV_CHECK_NEAR(tt_at_(view).y, 30.0f, 0.01f);
    tt_do_(TT_MOVE, 1u, 100.0f, 102.0f, 10 * TT_MS);
    LNV_CHECK_NEAR(tt_at_(view).y, 40.0f, 0.01f);
    LNV_CHECK_EQ_U64(tt_.heard, 0u);
    /* Elsewhere it is a finger like any other. */
    tt_do_(TT_DOWN, 2u, 300.0f, 20.0f, 10 * TT_MS);
    tt_do_(TT_UP, 2u, 300.0f, 20.0f, 10 * TT_MS);
    LNV_CHECK_EQ_U64(tt_count_(LNV_UI_EVENT_CLICK), 1u);
    tt_do_(TT_UP, 1u, 100.0f, 102.0f, 200 * TT_MS);
    /* Both down before either moves: the first that does has the content. */
    tt_.heard = 0u;
    tt_do_(TT_DOWN, 1u, 100.0f, 150.0f, 10 * TT_MS);
    tt_do_(TT_DOWN, 2u, 50.0f, 150.0f, 10 * TT_MS);
    tt_do_(TT_MOVE, 2u, 50.0f, 132.0f, 10 * TT_MS);
    LNV_CHECK_NEAR(tt_at_(view).y, 50.0f, 0.01f);
    tt_do_(TT_MOVE, 1u, 100.0f, 100.0f, 10 * TT_MS);
    LNV_CHECK_NEAR(tt_at_(view).y, 50.0f, 0.01f);
    tt_do_(TT_UP, 1u, 100.0f, 100.0f, 10 * TT_MS);
    tt_do_(TT_UP, 2u, 50.0f, 132.0f, 200 * TT_MS);
    LNV_CHECK_EQ_U64(tt_count_(LNV_UI_EVENT_CLICK), 0u);
    LNV_CHECK_EQ_U64(tt_count_(LNV_UI_EVENT_SWIPE), 0u);
    LNV_CHECK_EQ_INT(tt_settle_(), 0);
    tt_close_();
}

static LnvNode tt_photo_(float x, float y, float w, float h)
{
    LnvNode n = tt_node_(LNV_WIDGET_PANEL, lnv_ui_root(tt_.ui), w, h);
    LnvValue v;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_THICKNESS;
    v.u.thickness = lnv_thickness(x, y, 0.0f, 0.0f);
    LNV_CHECK_OK(lnv_node_set(tt_.ui, n, LNV_PROP_MARGIN, &v));
    return n;
}

static void test_touch_pinch(void)
{
    LnvNode photo;
    const TtHeard_ *h;
    LNV_REQUIRE(tt_open_(600.0f, 400.0f));
    photo = tt_photo_(100.0f, 50.0f, 400.0f, 300.0f);
    tt_listen_(photo, LNV_UI_EVENT_PINCH);
    tt_listen_(photo, LNV_UI_EVENT_ROTATE);
    tt_frame_(0);
    tt_do_(TT_DOWN, 1u, 200.0f, 200.0f, 10 * TT_MS);
    tt_do_(TT_DOWN, 2u, 400.0f, 200.0f, 10 * TT_MS);
    tt_do_(TT_MOVE, 2u, 404.0f, 200.0f, 10 * TT_MS); /* 4 DIP and 2 %: not yet */
    LNV_CHECK_EQ_U64(tt_.heard, 0u);
    tt_do_(TT_MOVE, 2u, 420.0f, 200.0f, 10 * TT_MS);
    LNV_CHECK_EQ_U64(tt_.heard, 1u);
    h = &tt_.log[0];
    LNV_CHECK_EQ_U64(h->type, LNV_UI_EVENT_PINCH);
    LNV_CHECK_EQ_U64(h->phase, LNV_GESTURE_BEGIN);
    LNV_CHECK_EQ_U64(h->fingers, 2u);
    LNV_CHECK_NEAR(h->by, 1.0f, 0.0f);
    LNV_CHECK_NEAR(h->total, 1.0f, 0.0f);
    LNV_CHECK_NEAR(h->center.x, 210.0f, 0.01f); /* 310 in the window */
    LNV_CHECK_NEAR(h->center.y, 150.0f, 0.01f);
    LNV_CHECK_NEAR(h->at.x, 210.0f, 0.01f);
    tt_do_(TT_MOVE, 2u, 530.0f, 200.0f, 10 * TT_MS); /* 220 -> 330 */
    h = &tt_.log[1];
    LNV_CHECK_EQ_U64(h->phase, LNV_GESTURE_UPDATE);
    LNV_CHECK_NEAR(h->by, 1.5f, 1e-4f);
    LNV_CHECK_NEAR(h->total, 1.5f, 1e-4f);
    LNV_CHECK_NEAR(h->center.x, 265.0f, 0.01f);
    tt_do_(TT_MOVE, 1u, 310.0f, 200.0f, 10 * TT_MS); /* 330 -> 220 */
    h = &tt_.log[2];
    LNV_CHECK_NEAR(h->by, 2.0f / 3.0f, 1e-4f);
    LNV_CHECK_NEAR(h->total, 1.0f, 1e-4f);
    /* Both in one frame, side by side: only the centre has moved. */
    tt_push_(TT_MOVE, 1u, 310.0f, 220.0f, tt_.t + TT_MS);
    tt_push_(TT_MOVE, 2u, 530.0f, 220.0f, tt_.t + TT_MS);
    tt_frame_(10 * TT_MS);
    LNV_CHECK_EQ_U64(tt_.heard, 4u);
    h = &tt_.log[3];
    LNV_CHECK_NEAR(h->by, 1.0f, 1e-4f);
    LNV_CHECK_NEAR(h->center.x, 320.0f, 0.01f);
    LNV_CHECK_NEAR(h->center.y, 170.0f, 0.01f);
    tt_frame_(10 * TT_MS); /* nothing new */
    LNV_CHECK_EQ_U64(tt_.heard, 4u);
    LNV_CHECK_EQ_INT(tt_settle_(), 0);
    tt_do_(TT_UP, 1u, 310.0f, 220.0f, 10 * TT_MS);
    LNV_CHECK_EQ_U64(tt_.heard, 5u);
    LNV_CHECK_EQ_U64(tt_.log[4].phase, LNV_GESTURE_END);
    LNV_CHECK_NEAR(tt_.log[4].total, 1.0f, 1e-4f);
    LNV_CHECK_NEAR(tt_.log[4].by, 1.0f, 0.0f);
    /* Two that do nothing are no gesture, and the next two can be one. */
    tt_do_(TT_UP, 2u, 520.0f, 220.0f, 10 * TT_MS);
    tt_do_(TT_DOWN, 1u, 200.0f, 200.0f, 10 * TT_MS);
    tt_do_(TT_DOWN, 2u, 400.0f, 200.0f, 10 * TT_MS);
    tt_do_(TT_UP, 1u, 200.0f, 200.0f, 10 * TT_MS);
    tt_do_(TT_UP, 2u, 400.0f, 200.0f, 10 * TT_MS);
    LNV_CHECK_EQ_U64(tt_.heard, 5u);
    tt_do_(TT_DOWN, 1u, 300.0f, 220.0f, 10 * TT_MS);
    tt_do_(TT_DOWN, 2u, 480.0f, 220.0f, 10 * TT_MS);
    tt_do_(TT_MOVE, 2u, 460.0f, 220.0f, 10 * TT_MS);
    tt_do_(TT_UP, 1u, 300.0f, 220.0f, 10 * TT_MS);
    LNV_CHECK_EQ_U64(tt_.heard, 7u);
    tt_.heard = 5u;
    /* The finger that stays does nothing, until another one comes down with it. */
    tt_do_(TT_MOVE, 2u, 400.0f, 220.0f, 10 * TT_MS);
    LNV_CHECK_EQ_U64(tt_.heard, 5u);
    tt_do_(TT_DOWN, 3u, 200.0f, 220.0f, 10 * TT_MS);
    tt_do_(TT_MOVE, 3u, 180.0f, 220.0f, 10 * TT_MS);
    LNV_CHECK_EQ_U64(tt_.heard, 6u);
    LNV_CHECK_EQ_U64(tt_.log[5].phase, LNV_GESTURE_BEGIN);
    LNV_CHECK_NEAR(tt_.log[5].total, 1.0f, 0.0f);
    /* The system takes one of them. */
    tt_do_(LNV_EVENT_POINTER_CANCEL, 2u, 400.0f, 220.0f, 10 * TT_MS);
    LNV_CHECK_EQ_U64(tt_.heard, 7u);
    LNV_CHECK_EQ_U64(tt_.log[6].phase, LNV_GESTURE_CANCEL);
    tt_do_(TT_UP, 3u, 180.0f, 220.0f, 10 * TT_MS);
    LNV_CHECK_EQ_U64(tt_.heard, 7u);
    LNV_CHECK_EQ_INT(tt_settle_(), 0);
    tt_close_();
}

static void test_touch_rotate(void)
{
    LnvNode photo;
    float total = 0.0f;
    int i;
    uint32_t k;
    LNV_REQUIRE(tt_open_(600.0f, 400.0f));
    photo = tt_photo_(0.0f, 0.0f, 600.0f, 400.0f);
    tt_listen_(photo, LNV_UI_EVENT_PINCH);
    tt_listen_(photo, LNV_UI_EVENT_ROTATE);
    tt_frame_(0);
    tt_do_(TT_DOWN, 1u, 300.0f, 200.0f, 10 * TT_MS);
    tt_do_(TT_DOWN, 2u, 400.0f, 200.0f, 10 * TT_MS);
    tt_do_(TT_MOVE, 2u, 300.0f + 100.0f * cosf(0.04f), 200.0f - 100.0f * sinf(0.04f), 10 * TT_MS);
    LNV_CHECK_EQ_U64(tt_.heard, 0u);
    /* One and a half turns to the left, in steps of 0.1. */
    for (i = 1; i <= 94; ++i) {
        const float a = 0.1f * (float)i;
        tt_do_(TT_MOVE, 2u, 300.0f + 100.0f * cosf(a), 200.0f - 100.0f * sinf(a), 10 * TT_MS);
    }
    LNV_CHECK_EQ_U64(tt_count_(LNV_UI_EVENT_PINCH), 0u);
    LNV_CHECK_EQ_U64(tt_.heard, 94u);
    LNV_CHECK_EQ_U64(tt_.log[0].type, LNV_UI_EVENT_ROTATE);
    LNV_CHECK_EQ_U64(tt_.log[0].phase, LNV_GESTURE_BEGIN);
    LNV_CHECK_NEAR(tt_.log[0].by, 0.0f, 0.0f);
    for (k = 1u; k < 94u; ++k) {
        LNV_CHECK_EQ_U64(tt_.log[k].phase, LNV_GESTURE_UPDATE);
        LNV_CHECK_NEAR(tt_.log[k].by, 0.1f, 1e-3f);
        total += tt_.log[k].by;
        LNV_CHECK_NEAR(tt_.log[k].total, total, 1e-3f);
    }
    LNV_CHECK_NEAR(total, 9.3f, 0.01f); /* it does not begin again after a turn */
    /* Pinching at the same time. */
    tt_do_(TT_MOVE, 2u, 300.0f + 150.0f * cosf(9.4f), 200.0f - 150.0f * sinf(9.4f), 10 * TT_MS);
    LNV_CHECK_EQ_U64(tt_count_(LNV_UI_EVENT_PINCH), 1u);
    LNV_CHECK_EQ_U64(tt_last_(LNV_UI_EVENT_PINCH)->phase, LNV_GESTURE_BEGIN);
    /* The window loses the focus: both are taken back. */
    {
        LnvEvent ev;
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_WINDOW_FOCUS_LOST;
        ev.timestamp_ns = tt_.t;
        LNV_CHECK_OK(lnv_ui_push_event(tt_.ui, &ev));
        tt_frame_(10 * TT_MS);
    }
    LNV_CHECK_EQ_U64(tt_last_(LNV_UI_EVENT_PINCH)->phase, LNV_GESTURE_CANCEL);
    LNV_CHECK_EQ_U64(tt_last_(LNV_UI_EVENT_ROTATE)->phase, LNV_GESTURE_CANCEL);
    LNV_CHECK_EQ_INT(tt_settle_(), 0);
    /* The next one begins at 0 again. A third finger that is taken back is not one of the two; and what one of them does with
     * the event that says that it is lifted counts. */
    tt_.heard = 0u;
    tt_do_(TT_DOWN, 1u, 300.0f, 200.0f, 10 * TT_MS);
    tt_do_(TT_DOWN, 2u, 400.0f, 200.0f, 10 * TT_MS);
    tt_do_(TT_MOVE, 2u, 300.0f + 100.0f * cosf(0.2f), 200.0f - 100.0f * sinf(0.2f), 10 * TT_MS);
    LNV_CHECK_EQ_U64(tt_.heard, 1u);
    LNV_CHECK_NEAR(tt_.log[0].total, 0.0f, 0.0f);
    tt_do_(TT_DOWN, 3u, 500.0f, 300.0f, 10 * TT_MS);
    tt_do_(LNV_EVENT_POINTER_CANCEL, 3u, 500.0f, 300.0f, 10 * TT_MS);
    LNV_CHECK_EQ_U64(tt_.heard, 1u);
    tt_do_(TT_UP, 2u, 300.0f + 100.0f * cosf(0.3f), 200.0f - 100.0f * sinf(0.3f), 10 * TT_MS);
    LNV_CHECK_EQ_U64(tt_.heard, 3u);
    LNV_CHECK_EQ_U64(tt_.log[1].phase, LNV_GESTURE_UPDATE);
    LNV_CHECK_NEAR(tt_.log[1].by, 0.1f, 1e-3f);
    LNV_CHECK_EQ_U64(tt_.log[2].phase, LNV_GESTURE_END);
    LNV_CHECK_NEAR(tt_.log[2].total, 0.1f, 1e-3f);
    tt_do_(TT_UP, 1u, 300.0f, 200.0f, 10 * TT_MS);
    tt_close_();
}

/* A handler for two fingers takes them away from what the first one scrolls (§8.2, 5). */
static void test_touch_pinch_takes_the_scroll(void)
{
    LnvNode view, content, photo;
    float at;
    int turn;
    for (turn = 0; turn < 2; ++turn) {
        LNV_REQUIRE(tt_open_(400.0f, 400.0f));
        view = tt_view_(lnv_ui_root(tt_.ui), 300.0f, 300.0f, 300.0f, 1000.0f, &content);
        photo = tt_node_(LNV_WIDGET_PANEL, content, 300.0f, 800.0f);
        LNV_CHECK_OK(lnv_node_on(tt_.ui, turn == 0 ? photo : view, LNV_UI_EVENT_PINCH, turn == 0 ? 0u : LNV_HANDLER_PREVIEW, tt_hear_,
                                 NULL, NULL));
        tt_listen_(photo, LNV_UI_EVENT_CLICK);
        tt_listen_(photo, LNV_UI_EVENT_DRAG_START);
        tt_listen_(photo, LNV_UI_EVENT_DRAG_END);
        tt_frame_(0);
        tt_drag_(1u, lnv_vec2(100.0f, 250.0f), lnv_vec2(100.0f, 222.0f), 2, 10 * TT_MS); /* one finger scrolls */
        at = tt_at_(view).y;
        LNV_CHECK_NEAR(at, 20.0f, 0.01f);
        tt_do_(TT_DOWN, 2u, 200.0f, 222.0f, 10 * TT_MS);
        tt_do_(TT_MOVE, 1u, 100.0f, 200.0f, 10 * TT_MS); /* it has stopped, also before the pinch begins */
        LNV_CHECK_NEAR(tt_at_(view).y, at, 0.0f);
        tt_do_(TT_MOVE, 2u, 260.0f, 222.0f, 10 * TT_MS);
        LNV_CHECK(tt_count_(LNV_UI_EVENT_PINCH) >= 1u);
        tt_do_(TT_UP, 2u, 260.0f, 222.0f, 10 * TT_MS);
        LNV_CHECK_EQ_U64(tt_last_(LNV_UI_EVENT_PINCH)->phase, LNV_GESTURE_END);
        tt_do_(TT_MOVE, 1u, 100.0f, 100.0f, 10 * TT_MS); /* and what is left of it does not go on */
        tt_do_(TT_UP, 1u, 100.0f, 100.0f, 10 * TT_MS);
        LNV_CHECK_EQ_INT(tt_settle_(), 0);
        LNV_CHECK_NEAR(tt_at_(view).y, at, 0.0f);
        LNV_CHECK_EQ_U64(tt_count_(LNV_UI_EVENT_CLICK), 0u);
        LNV_CHECK_EQ_U64(tt_count_(LNV_UI_EVENT_DRAG_START), tt_count_(LNV_UI_EVENT_DRAG_END));

        /* Two that move side by side are neither a pinch nor a scroll, and then do not jump. */
        tt_.heard = 0u;
        tt_do_(TT_DOWN, 1u, 100.0f, 250.0f, 10 * TT_MS);
        tt_do_(TT_DOWN, 2u, 200.0f, 250.0f, 10 * TT_MS);
        tt_push_(TT_MOVE, 1u, 100.0f, 200.0f, tt_.t);
        tt_push_(TT_MOVE, 2u, 200.0f, 200.0f, tt_.t);
        tt_frame_(10 * TT_MS);
        LNV_CHECK_EQ_U64(tt_.heard, 0u);
        LNV_CHECK_NEAR(tt_at_(view).y, at, 0.0f);
        tt_do_(TT_UP, 2u, 200.0f, 200.0f, 10 * TT_MS);
        tt_do_(TT_MOVE, 1u, 100.0f, 190.0f, 10 * TT_MS);
        LNV_CHECK(tt_at_(view).y <= at + 60.0f);
        tt_do_(TT_UP, 1u, 100.0f, 190.0f, 200 * TT_MS);
        LNV_CHECK_EQ_U64(tt_count_(LNV_UI_EVENT_CLICK), 0u);
        tt_close_();
    }
}

/* The node goes away in the middle of it: those around it still hear of the end. */
static void tt_destroy_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LNV_UNUSED(ev);
    lnv_node_destroy(ui, *(const LnvNode *)user);
}

static void test_touch_pinch_target_leaves(void)
{
    static LnvNode photo;
    LnvNode page;
    int turn;
    for (turn = 0; turn < 2; ++turn) {
        LNV_REQUIRE(tt_open_(400.0f, 400.0f));
        page = tt_photo_(0.0f, 0.0f, 400.0f, 400.0f);
        photo = tt_node_(LNV_WIDGET_PANEL, page, 400.0f, 400.0f);
        tt_listen_(page, LNV_UI_EVENT_PINCH);
        if (turn == 1) LNV_CHECK_OK(lnv_node_on(tt_.ui, photo, LNV_UI_EVENT_PINCH, 0u, tt_destroy_, &photo, NULL));
        tt_frame_(0);
        tt_do_(TT_DOWN, 1u, 100.0f, 200.0f, 10 * TT_MS);
        tt_do_(TT_DOWN, 2u, 200.0f, 200.0f, 10 * TT_MS);
        tt_do_(TT_MOVE, 2u, 220.0f, 200.0f, 10 * TT_MS); /* turn 1: BEGIN destroys it */
        if (turn == 0) lnv_node_destroy(tt_.ui, photo);
        tt_do_(TT_MOVE, 2u, 260.0f, 200.0f, 10 * TT_MS);
        tt_do_(TT_UP, 2u, 260.0f, 200.0f, 10 * TT_MS);
        LNV_CHECK_EQ_U64(tt_count_(LNV_UI_EVENT_PINCH), 3u);
        LNV_CHECK_EQ_U64(tt_last_(LNV_UI_EVENT_PINCH)->phase, LNV_GESTURE_END);
        tt_do_(TT_UP, 1u, 100.0f, 200.0f, 10 * TT_MS);
        LNV_CHECK_EQ_INT(tt_settle_(), 0);
        tt_close_();
    }
}

/* Each node hears of the centre in its own coordinates, on the way down and on the way up. What was told of a press before the
 * gesture is taken back, where the finger is. */
static void test_touch_pinch_on_the_way(void)
{
    LnvNode outer, inner;
    LNV_REQUIRE(tt_open_(600.0f, 400.0f));
    outer = tt_photo_(100.0f, 50.0f, 400.0f, 300.0f);
    inner = tt_node_(LNV_WIDGET_PANEL, outer, 300.0f, 300.0f);
    LNV_CHECK_OK(lnv_node_set(tt_.ui, inner, LNV_PROP_MARGIN,
                              &(LnvValue){.type = LNV_VALUE_THICKNESS, .u.thickness = {50.0f, 0.0f, 0.0f, 0.0f}}));
    LNV_CHECK_OK(lnv_node_on(tt_.ui, outer, LNV_UI_EVENT_PINCH, LNV_HANDLER_PREVIEW, tt_hear_, NULL, NULL));
    tt_listen_(inner, LNV_UI_EVENT_PINCH);
    tt_listen_(outer, LNV_UI_EVENT_PINCH);
    tt_frame_(0);
    tt_do_(TT_DOWN, 1u, 200.0f, 200.0f, 10 * TT_MS);
    tt_do_(TT_DOWN, 2u, 300.0f, 200.0f, 10 * TT_MS);
    tt_listen_pointer_(inner);
    tt_do_(TT_MOVE, 2u, 320.0f, 200.0f, 10 * TT_MS); /* the centre is at 260 */
    LNV_CHECK_EQ_U64(tt_count_(LNV_UI_EVENT_PINCH), 3u);
    LNV_CHECK_EQ_U64(tt_count_(LNV_UI_EVENT_POINTER_CANCEL), 2u);
    {
        uint32_t i, n = 0u, c = 0u;
        const float left = lnv_node_window_bounds(tt_.ui, inner).x;
        const float at[3] = {160.0f, 260.0f - left, 160.0f}, finger[2] = {200.0f - left, 320.0f - left};
        for (i = 0u; i < tt_.heard; ++i) {
            if (tt_.log[i].type == LNV_UI_EVENT_PINCH && n < 3u) LNV_CHECK_NEAR(tt_.log[i].center.x, at[n++], 0.01f);
            if (tt_.log[i].type == LNV_UI_EVENT_POINTER_CANCEL && c < 2u) LNV_CHECK_NEAR(tt_.log[i].at.x, finger[c++], 0.01f);
        }
    }
    tt_do_(TT_UP, 1u, 200.0f, 200.0f, 10 * TT_MS);
    tt_do_(TT_UP, 2u, 320.0f, 200.0f, 10 * TT_MS);
    /* The same when it is turned only. */
    tt_listen_(outer, LNV_UI_EVENT_ROTATE);
    tt_.heard = 0u;
    tt_do_(TT_DOWN, 1u, 200.0f, 200.0f, 10 * TT_MS);
    tt_do_(TT_DOWN, 2u, 300.0f, 200.0f, 10 * TT_MS);
    tt_do_(TT_MOVE, 2u, 200.0f + 100.0f * cosf(0.3f), 200.0f + 100.0f * sinf(0.3f), 10 * TT_MS);
    LNV_CHECK_EQ_U64(tt_count_(LNV_UI_EVENT_PINCH), 0u);
    LNV_CHECK_EQ_U64(tt_count_(LNV_UI_EVENT_ROTATE), 1u);
    LNV_CHECK_EQ_U64(tt_count_(LNV_UI_EVENT_POINTER_CANCEL), 2u);
    tt_close_();
}

/* The application lets go of one finger; and two fingers that have nothing in common are not a pair. */
static void test_touch_pinch_without_a_pair(void)
{
    LnvNode page, dialog;
    LnvPopupDesc pd = lnv_popup_desc_default();
    LnvRect r;
    LNV_REQUIRE(tt_open_(600.0f, 400.0f));
    page = tt_photo_(0.0f, 0.0f, 600.0f, 400.0f);
    tt_listen_(page, LNV_UI_EVENT_PINCH);
    tt_frame_(0);
    tt_do_(TT_DOWN, 1u, 100.0f, 200.0f, 10 * TT_MS);
    tt_do_(TT_DOWN, 2u, 200.0f, 200.0f, 10 * TT_MS);
    tt_do_(TT_MOVE, 2u, 220.0f, 200.0f, 10 * TT_MS);
    lnv_ui_release_pointer(tt_.ui, 1u);
    tt_do_(TT_MOVE, 2u, 260.0f, 200.0f, 10 * TT_MS);
    LNV_CHECK_EQ_U64(tt_count_(LNV_UI_EVENT_PINCH), 2u);
    LNV_CHECK_EQ_U64(tt_last_(LNV_UI_EVENT_PINCH)->phase, LNV_GESTURE_CANCEL);
    tt_do_(TT_UP, 2u, 260.0f, 200.0f, 10 * TT_MS);
    LNV_CHECK_EQ_INT(tt_settle_(), 0);

    LNV_CHECK_OK(lnv_node_create(tt_.ui, LNV_WIDGET_PANEL, &dialog));
    LNV_CHECK_OK(lnv_node_set_length(tt_.ui, dialog, LNV_PROP_WIDTH, lnv_length_dp(100.0f)));
    LNV_CHECK_OK(lnv_node_set_length(tt_.ui, dialog, LNV_PROP_HEIGHT, lnv_length_dp(100.0f)));
    tt_listen_(dialog, LNV_UI_EVENT_PINCH);
    pd.content = dialog;
    pd.placement = LNV_POPUP_CENTER;
    LNV_CHECK_OK(lnv_ui_open_popup(tt_.ui, &pd));
    tt_frame_(TT_FRAME_60);
    r = lnv_node_window_bounds(tt_.ui, dialog);
    tt_.heard = 0u;
    tt_do_(TT_DOWN, 1u, r.x + 50.0f, r.y + 50.0f, 10 * TT_MS);
    tt_do_(TT_DOWN, 2u, 20.0f, 200.0f, 10 * TT_MS);
    tt_do_(TT_MOVE, 2u, 90.0f, 200.0f, 10 * TT_MS);
    LNV_CHECK_EQ_U64(tt_.heard, 0u);
    tt_do_(TT_UP, 1u, r.x + 50.0f, r.y + 50.0f, 10 * TT_MS);
    tt_do_(TT_UP, 2u, 90.0f, 200.0f, 10 * TT_MS);
    lnv_ui_close_popup(tt_.ui, dialog);
    lnv_node_destroy(tt_.ui, dialog);
    tt_close_();
}

/* What a touchpad reports is the same events. */
static void tt_pad_(LnvEventType type, LnvGesturePhase phase, float x, float y, float by)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.timestamp_ns = tt_.t;
    ev.u.gesture.phase = phase;
    ev.u.gesture.finger_count = 2u;
    ev.u.gesture.center_x = x;
    ev.u.gesture.center_y = y;
    ev.u.gesture.scale = type == LNV_EVENT_GESTURE_PINCH ? by : 1.0f;
    ev.u.gesture.rotation_rad = type == LNV_EVENT_GESTURE_ROTATE ? by : 0.0f;
    if (type == LNV_EVENT_GESTURE_SWIPE) {
        ev.u.gesture.direction = (LnvSwipeDirection)by;
        ev.u.gesture.velocity_x = -700.0f;
    }
    LNV_CHECK_OK(lnv_ui_push_event(tt_.ui, &ev));
}

static void test_touch_touchpad(void)
{
    LnvNode photo;
    uint32_t k;
    int i;
    LNV_REQUIRE(tt_open_(600.0f, 400.0f));
    photo = tt_photo_(100.0f, 0.0f, 400.0f, 400.0f);
    tt_listen_(photo, LNV_UI_EVENT_PINCH);
    tt_listen_(photo, LNV_UI_EVENT_ROTATE);
    tt_listen_(photo, LNV_UI_EVENT_SWIPE);
    tt_frame_(0);
    tt_pad_(LNV_EVENT_GESTURE_PINCH, LNV_GESTURE_BEGIN, 300.0f, 100.0f, 1.0f);
    tt_pad_(LNV_EVENT_GESTURE_PINCH, LNV_GESTURE_UPDATE, 300.0f, 100.0f, 2.0f);
    tt_pad_(LNV_EVENT_GESTURE_PINCH, LNV_GESTURE_UPDATE, 300.0f, 100.0f, NAN);
    tt_pad_(LNV_EVENT_GESTURE_PINCH, LNV_GESTURE_UPDATE, 300.0f, 100.0f, 0.0f);
    tt_pad_(LNV_EVENT_GESTURE_ROTATE, LNV_GESTURE_BEGIN, 300.0f, 100.0f, 0.0f);
    tt_pad_(LNV_EVENT_GESTURE_PINCH, LNV_GESTURE_UPDATE, 20.0f, 100.0f, 0.75f); /* it stays with what it began on */
    tt_pad_(LNV_EVENT_GESTURE_ROTATE, LNV_GESTURE_UPDATE, 300.0f, 100.0f, 0.5f);
    tt_pad_(LNV_EVENT_GESTURE_PINCH, LNV_GESTURE_END, 300.0f, 100.0f, 1.0f);
    tt_pad_(LNV_EVENT_GESTURE_ROTATE, LNV_GESTURE_UPDATE, 300.0f, 100.0f, 0.25f);
    tt_pad_(LNV_EVENT_GESTURE_ROTATE, LNV_GESTURE_CANCEL, 300.0f, 100.0f, 0.0f);
    tt_pad_(LNV_EVENT_GESTURE_PINCH, LNV_GESTURE_END, 300.0f, 100.0f, 1.0f); /* there is none */
    tt_pad_(LNV_EVENT_GESTURE_PINCH, 7u, 300.0f, 100.0f, 1.0f);
    tt_frame_(TT_FRAME_60);
    LNV_CHECK_EQ_U64(tt_.heard, 8u);
    LNV_CHECK_EQ_U64(tt_.log[0].phase, LNV_GESTURE_BEGIN);
    LNV_CHECK_NEAR(tt_.log[0].center.x, 200.0f, 0.01f);
    LNV_CHECK_NEAR(tt_.log[1].by, 2.0f, 0.0f);
    LNV_CHECK_NEAR(tt_.log[1].total, 2.0f, 0.0f);
    LNV_CHECK_EQ_U64(tt_.log[2].type, LNV_UI_EVENT_ROTATE);
    LNV_CHECK_NEAR(tt_.log[3].total, 1.5f, 0.0f);
    LNV_CHECK_NEAR(tt_.log[4].total, 0.5f, 0.0f);
    LNV_CHECK_EQ_U64(tt_.log[5].phase, LNV_GESTURE_END);
    LNV_CHECK_NEAR(tt_.log[5].total, 1.5f, 0.0f);
    LNV_CHECK_NEAR(tt_.log[6].total, 0.75f, 0.0f);
    LNV_CHECK_EQ_U64(tt_.log[7].phase, LNV_GESTURE_CANCEL);
    for (k = 0u; k < 8u; ++k) LNV_CHECK_EQ_U64(tt_.log[k].fingers, 2u);
    /* However far it goes, it stays a number. */
    for (i = 0; i < 300; ++i) {
        tt_pad_(LNV_EVENT_GESTURE_PINCH, LNV_GESTURE_UPDATE, 300.0f, 100.0f, i < 150 ? 4.0f : 0.0625f);
        tt_pad_(LNV_EVENT_GESTURE_ROTATE, LNV_GESTURE_UPDATE, 300.0f, 100.0f, 3.0e38f);
        tt_.heard = 0u;
        tt_frame_(TT_FRAME_60);
        for (k = 0u; k < tt_.heard; ++k) {
            LNV_CHECK(isfinite(tt_.log[k].total) && (tt_.log[k].type == LNV_UI_EVENT_ROTATE || tt_.log[k].total > 0.0f));
        }
    }
    tt_pad_(LNV_EVENT_GESTURE_PINCH, LNV_GESTURE_CANCEL, 300.0f, 100.0f, 1.0f);
    tt_pad_(LNV_EVENT_GESTURE_ROTATE, LNV_GESTURE_CANCEL, 300.0f, 100.0f, 0.0f);
    tt_frame_(TT_FRAME_60);
    /* No END: the next BEGIN takes the first one back. No BEGIN: the first UPDATE is it. */
    tt_.heard = 0u;
    tt_pad_(LNV_EVENT_GESTURE_PINCH, LNV_GESTURE_UPDATE, 300.0f, 100.0f, 1.25f);
    tt_pad_(LNV_EVENT_GESTURE_PINCH, LNV_GESTURE_BEGIN, 300.0f, 100.0f, 1.0f);
    tt_pad_(LNV_EVENT_GESTURE_PINCH, LNV_GESTURE_END, 300.0f, 100.0f, 1.0f);
    tt_pad_(LNV_EVENT_GESTURE_SWIPE, 0u, 300.0f, 100.0f, 1.0f);
    tt_pad_(LNV_EVENT_GESTURE_SWIPE, 0u, 300.0f, 100.0f, 9.0f);
    tt_frame_(TT_FRAME_60);
    LNV_CHECK_EQ_U64(tt_.heard, 5u);
    LNV_CHECK_EQ_U64(tt_.log[0].phase, LNV_GESTURE_BEGIN);
    LNV_CHECK_NEAR(tt_.log[0].total, 1.0f, 0.0f);
    LNV_CHECK_EQ_U64(tt_.log[1].phase, LNV_GESTURE_CANCEL);
    LNV_CHECK_EQ_U64(tt_.log[2].phase, LNV_GESTURE_BEGIN);
    LNV_CHECK_EQ_U64(tt_.log[3].phase, LNV_GESTURE_END);
    LNV_CHECK_EQ_U64(tt_.log[4].direction, LNV_SWIPE_LEFT);
    LNV_CHECK_NEAR(tt_.log[4].velocity.x, -700.0f, 0.0f);
    LNV_CHECK_NEAR(tt_.log[4].center.x, 200.0f, 0.01f);
    tt_.heard = 0u;
    tt_pad_(LNV_EVENT_GESTURE_PINCH, LNV_GESTURE_BEGIN, 300.0f, 100.0f, 1.0f);
    {
        LnvEvent ev;
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_WINDOW_FOCUS_LOST;
        ev.timestamp_ns = tt_.t;
        LNV_CHECK_OK(lnv_ui_push_event(tt_.ui, &ev));
    }
    tt_frame_(TT_FRAME_60);
    LNV_CHECK_EQ_U64(tt_.heard, 2u);
    LNV_CHECK_EQ_U64(tt_.log[1].phase, LNV_GESTURE_CANCEL);
    tt_close_();
}

/* A widget of the application gets the events without a handler. It is asked with BEGIN whether it wants them. */
typedef struct TtMap_ {
    uint32_t pinches;
} TtMap_;

static bool tt_map_wants_;

static bool tt_map_event_(const LnvWidgetSelf *self, LnvUiEvent *ev)
{
    if (ev->type != LNV_UI_EVENT_PINCH) return false;
    ((TtMap_ *)self->state)->pinches++;
    return tt_map_wants_;
}

static void test_touch_custom_widget_pinch(void)
{
    LnvWidgetClassDesc desc;
    LnvWidgetCallbacks cb = lnv_widget_callbacks_init();
    LnvWidgetClassId id = 0u;
    LnvNode view, content, map;
    void *state = NULL;
    int turn;
    for (turn = 0; turn < 2; ++turn) {
        LNV_REQUIRE(tt_open_(400.0f, 400.0f));
        tt_map_wants_ = turn == 0;
        cb.event = tt_map_event_;
        memset(&desc, 0, sizeof(desc));
        desc.size = (uint32_t)sizeof(desc);
        desc.name = "Map";
        desc.callbacks = &cb;
        desc.state_size = sizeof(TtMap_);
        desc.state_align = LNV_ALIGNOF(TtMap_);
        LNV_REQUIRE(lnv_ui_register_widget(tt_.ui, &desc, &id) == LNV_OK);
        view = tt_view_(lnv_ui_root(tt_.ui), 300.0f, 300.0f, 300.0f, 1000.0f, &content);
        map = tt_node_(id, content, 300.0f, 800.0f);
        tt_frame_(0);
        LNV_REQUIRE(lnv_node_widget_state(tt_.ui, map, id, &state) == LNV_OK);
        tt_drag_(1u, lnv_vec2(100.0f, 250.0f), lnv_vec2(100.0f, 222.0f), 2, 10 * TT_MS);
        LNV_CHECK_NEAR(tt_at_(view).y, 20.0f, 0.01f);
        tt_do_(TT_DOWN, 2u, 200.0f, 222.0f, 10 * TT_MS);
        tt_do_(TT_MOVE, 2u, 260.0f, 222.0f, 10 * TT_MS);
        LNV_CHECK_EQ_U64(((TtMap_ *)state)->pinches, 1u);
        tt_do_(TT_MOVE, 1u, 100.0f, 212.0f, 10 * TT_MS);
        LNV_CHECK_EQ_U64(((TtMap_ *)state)->pinches, turn == 0 ? 2u : 1u);
        LNV_CHECK_NEAR(tt_at_(view).y, turn == 0 ? 20.0f : 30.0f, 0.01f);
        tt_do_(TT_UP, 1u, 100.0f, 212.0f, 200 * TT_MS);
        tt_do_(TT_UP, 2u, 260.0f, 222.0f, 10 * TT_MS);
        LNV_CHECK_EQ_U64(((TtMap_ *)state)->pinches, turn == 0 ? 3u : 1u);
        LNV_CHECK_EQ_INT(tt_settle_(), 0);
        tt_close_();
    }
}

/* ==== Swipe ================================================================================== */

/* From (300, 200) by `d`, in `ms`, with 5 moves. */
static LnvSwipeDirection tt_swipe_(LnvNode heard_by, LnvVec2 d, int ms)
{
    LNV_UNUSED(heard_by);
    tt_.heard = 0u;
    tt_frame_(1000 * TT_MS);
    tt_drag_(1u, lnv_vec2(300.0f, 200.0f), lnv_vec2(300.0f + d.x, 200.0f + d.y), 5, (int64_t)ms * TT_MS / 5);
    tt_do_(TT_UP, 1u, 300.0f + d.x, 200.0f + d.y, 0);
    LNV_CHECK(tt_count_(LNV_UI_EVENT_SWIPE) <= 1u);
    return tt_last_(LNV_UI_EVENT_SWIPE)->direction;
}

static void test_touch_swipe(void)
{
    LnvNode page, view, slider;
    LNV_REQUIRE(tt_open_(600.0f, 400.0f));
    page = tt_photo_(0.0f, 0.0f, 600.0f, 400.0f);
    tt_listen_(page, LNV_UI_EVENT_SWIPE);
    tt_listen_(page, LNV_UI_EVENT_DRAG_START);
    tt_frame_(0);
    LNV_CHECK_EQ_U64(tt_swipe_(page, lnv_vec2(-100.0f, 10.0f), 100), LNV_SWIPE_LEFT);
    LNV_CHECK_NEAR(tt_last_(LNV_UI_EVENT_SWIPE)->velocity.x, -1000.0f, 5.0f);
    LNV_CHECK_NEAR(tt_last_(LNV_UI_EVENT_SWIPE)->center.x, 200.0f, 0.01f);
    LNV_CHECK_EQ_U64(tt_last_(LNV_UI_EVENT_SWIPE)->fingers, 1u);
    LNV_CHECK_EQ_U64(tt_swipe_(page, lnv_vec2(100.0f, 10.0f), 100), LNV_SWIPE_RIGHT);
    LNV_CHECK_EQ_U64(tt_swipe_(page, lnv_vec2(10.0f, -100.0f), 100), LNV_SWIPE_UP);
    LNV_CHECK_EQ_U64(tt_swipe_(page, lnv_vec2(10.0f, 100.0f), 100), LNV_SWIPE_DOWN);
    LNV_CHECK_EQ_U64(tt_swipe_(page, lnv_vec2(-35.0f, 0.0f), 50), LNV_SWIPE_NONE);   /* too short */
    LNV_CHECK_EQ_U64(tt_swipe_(page, lnv_vec2(-37.0f, 0.0f), 50), LNV_SWIPE_LEFT);
    LNV_CHECK_EQ_U64(tt_swipe_(page, lnv_vec2(-100.0f, 0.0f), 345), LNV_SWIPE_NONE); /* too slow */
    LNV_CHECK_EQ_U64(tt_swipe_(page, lnv_vec2(-200.0f, 0.0f), 345), LNV_SWIPE_LEFT);
    LNV_CHECK_EQ_U64(tt_swipe_(page, lnv_vec2(-200.0f, 0.0f), 360), LNV_SWIPE_NONE); /* too long */
    LNV_CHECK_EQ_U64(tt_swipe_(page, lnv_vec2(-100.0f, 35.0f), 100), LNV_SWIPE_NONE); /* too slanted */
    LNV_CHECK_EQ_U64(tt_swipe_(page, lnv_vec2(-100.0f, 32.0f), 100), LNV_SWIPE_LEFT);
    tt_.handle = LNV_UI_EVENT_DRAG_START; /* the application drags with it */
    LNV_CHECK_EQ_U64(tt_swipe_(page, lnv_vec2(-100.0f, 10.0f), 100), LNV_SWIPE_NONE);
    tt_.handle = 0u;
    /* Another finger was down in the meantime. */
    tt_.heard = 0u;
    tt_do_(TT_DOWN, 2u, 500.0f, 300.0f, 10 * TT_MS);
    tt_drag_(1u, lnv_vec2(300.0f, 200.0f), lnv_vec2(200.0f, 200.0f), 5, 20 * TT_MS);
    tt_do_(TT_UP, 1u, 200.0f, 200.0f, 0);
    tt_do_(TT_UP, 2u, 500.0f, 300.0f, 10 * TT_MS);
    LNV_CHECK_EQ_U64(tt_count_(LNV_UI_EVENT_SWIPE), 0u);
    tt_do_(TT_DOWN, 1u, 300.0f, 200.0f, 10 * TT_MS); /* and is gone again before the first one moves */
    tt_do_(TT_DOWN, 2u, 500.0f, 300.0f, 10 * TT_MS);
    tt_do_(TT_UP, 2u, 500.0f, 300.0f, 10 * TT_MS);
    tt_do_(TT_MOVE, 1u, 250.0f, 200.0f, 20 * TT_MS);
    tt_do_(TT_MOVE, 1u, 200.0f, 200.0f, 20 * TT_MS);
    tt_do_(TT_UP, 1u, 200.0f, 200.0f, 0);
    LNV_CHECK_EQ_U64(tt_count_(LNV_UI_EVENT_SWIPE), 0u);

    /* What scrolls does not swipe; the other way it does. */
    view = tt_view_(page, 600.0f, 400.0f, 600.0f, 2000.0f, NULL);
    tt_frame_(TT_FRAME_60);
    LNV_CHECK_EQ_U64(tt_swipe_(page, lnv_vec2(0.0f, -100.0f), 100), LNV_SWIPE_NONE);
    LNV_CHECK(tt_at_(view).y > 80.0f);
    LNV_CHECK_OK(lnv_node_set_bool(tt_.ui, view, LNV_PROP_ENABLED, true));
    (void)tt_settle_();
    LNV_CHECK_EQ_U64(tt_swipe_(page, lnv_vec2(-100.0f, 0.0f), 100), LNV_SWIPE_LEFT);
    lnv_node_destroy(tt_.ui, view);
    slider = tt_node_(LNV_WIDGET_SLIDER, page, 600.0f, 400.0f);
    tt_frame_(TT_FRAME_60);
    LNV_CHECK_EQ_U64(tt_swipe_(page, lnv_vec2(-100.0f, 0.0f), 100), LNV_SWIPE_NONE);
    LNV_UNUSED(slider);
    /* DOWN and UP in one update, far apart. */
    lnv_node_destroy(tt_.ui, slider);
    view = tt_view_(page, 600.0f, 400.0f, 600.0f, 2000.0f, NULL);
    tt_frame_(TT_FRAME_60);
    tt_.heard = 0u;
    tt_push_(TT_DOWN, 1u, 300.0f, 200.0f, tt_.t);
    tt_push_(TT_UP, 1u, 200.0f, 200.0f, tt_.t + 60 * TT_MS);
    tt_frame_(100 * TT_MS);
    LNV_CHECK_EQ_U64(tt_last_(LNV_UI_EVENT_SWIPE)->direction, LNV_SWIPE_LEFT);
    tt_close_();
}

/* ==== Touch targets ========================================================================== */

static LnvNode tt_small_(LnvWidgetClassId id, LnvNode parent, float x, float y, float w, float h)
{
    LnvNode n = tt_node_(id, parent, w, h);
    LnvValue v;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_THICKNESS;
    v.u.thickness = lnv_thickness(x, y, 0.0f, 0.0f);
    LNV_CHECK_OK(lnv_node_set(tt_.ui, n, LNV_PROP_MARGIN, &v));
    LNV_CHECK_OK(lnv_node_set_length(tt_.ui, n, LNV_PROP_MIN_HEIGHT, lnv_length_dp(0.0f)));
    tt_listen_(n, LNV_UI_EVENT_CLICK);
    return n;
}

static uint64_t tt_tapped_(float x, float y)
{
    tt_.heard = 0u;
    tt_tap_(x, y);
    LNV_CHECK(tt_.heard <= 1u);
    return tt_.heard > 0u ? tt_.log[0].node : 0u;
}

static void test_touch_targets(void)
{
    LnvNode page, a, b, clip, inside, off, over, view;
    LNV_REQUIRE(tt_open_(600.0f, 600.0f));
    page = tt_node_(LNV_WIDGET_STACK, lnv_ui_root(tt_.ui), 600.0f, 600.0f);
    a = tt_small_(LNV_WIDGET_BUTTON, page, 100.0f, 100.0f, 20.0f, 20.0f);
    b = tt_small_(LNV_WIDGET_BUTTON, page, 140.0f, 95.0f, 60.0f, 30.0f);
    tt_frame_(0);
    /* 48 x 48 around it: 14 on each side. */
    LNV_CHECK_EQ_U64(tt_tapped_(110.0f, 110.0f), a.id);
    LNV_CHECK_EQ_U64(tt_tapped_(87.0f, 110.0f), a.id);
    LNV_CHECK_EQ_U64(tt_tapped_(85.0f, 110.0f), 0u);
    LNV_CHECK_EQ_U64(tt_tapped_(87.0f, 87.0f), a.id);
    LNV_CHECK_EQ_U64(tt_tapped_(110.0f, 135.0f), 0u);
    /* One that is large enough grows in the other direction only: 60 x 30 is 60 x 48. */
    LNV_CHECK_EQ_U64(tt_tapped_(170.0f, 87.0f), b.id);
    LNV_CHECK_EQ_U64(tt_tapped_(170.0f, 85.0f), 0u);
    LNV_CHECK_EQ_U64(tt_tapped_(202.0f, 110.0f), 0u);
    /* What is under the finger comes first, then the nearest edge. */
    LNV_CHECK_EQ_U64(tt_tapped_(141.0f, 110.0f), b.id);
    LNV_CHECK_EQ_U64(tt_tapped_(128.0f, 110.0f), a.id);
    LNV_CHECK_EQ_U64(tt_tapped_(134.5f, 110.0f), 0u); /* 14.5 from one, and 60 is enough for the other */
    LNV_CHECK_EQ_U64(tt_.heard, 0u);
    /* The mouse does not get any of this. */
    {
        LnvEvent ev;
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_POINTER_DOWN;
        ev.timestamp_ns = tt_.t;
        ev.u.pointer.button = LNV_BUTTON_LEFT;
        ev.u.pointer.x = 90.0f;
        ev.u.pointer.y = 110.0f;
        LNV_CHECK_OK(lnv_ui_push_event(tt_.ui, &ev));
        ev.type = LNV_EVENT_POINTER_UP;
        LNV_CHECK_OK(lnv_ui_push_event(tt_.ui, &ev));
        tt_frame_(TT_FRAME_60);
        LNV_CHECK_EQ_U64(tt_.heard, 0u);
    }
    /* One that is drawn at another size: 40 x 80 is 20 x 20 here. */
    over = tt_small_(LNV_WIDGET_BUTTON, page, 300.0f, 300.0f, 40.0f, 80.0f);
    LNV_CHECK_OK(lnv_node_set(tt_.ui, over, LNV_PROP_TRANSFORM_ORIGIN, &(LnvValue){.type = LNV_VALUE_POINT, .u.vec2 = {0.0f, 0.0f}}));
    LNV_CHECK_OK(lnv_node_set(tt_.ui, over, LNV_PROP_TRANSFORM,
                              &(LnvValue){.type = LNV_VALUE_TRANSFORM, .u.transform = lnv_mat3_scale(0.5f, 0.25f)}));
    tt_listen_(over, LNV_UI_EVENT_POINTER_DOWN);
    tt_frame_(TT_FRAME_60);
    tt_.heard = 0u;
    tt_tap_(310.0f, 284.0f); /* 14 on each side, as for any other of this size */
    tt_tap_(284.0f, 310.0f);
    LNV_CHECK_EQ_U64(tt_.heard, 0u);
    tt_do_(TT_DOWN, 1u, 290.0f, 290.0f, 10 * TT_MS);
    tt_do_(TT_UP, 1u, 290.0f, 290.0f, 10 * TT_MS);
    tt_do_(TT_DOWN, 1u, 322.0f, 323.0f, 10 * TT_MS);
    tt_do_(TT_UP, 1u, 322.0f, 323.0f, 10 * TT_MS);
    LNV_CHECK_EQ_U64(tt_count_(LNV_UI_EVENT_POINTER_DOWN), 2u);
    LNV_CHECK_EQ_U64(tt_.log[0].type, LNV_UI_EVENT_POINTER_DOWN);
    LNV_CHECK_NEAR(tt_.log[0].at.x, 0.5f, 0.01f);
    LNV_CHECK_NEAR(tt_.log[0].at.y, 0.5f, 0.01f);
    LNV_CHECK_NEAR(tt_last_(LNV_UI_EVENT_POINTER_DOWN)->at.x, 39.5f, 0.01f);
    LNV_CHECK_NEAR(tt_last_(LNV_UI_EVENT_POINTER_DOWN)->at.y, 79.5f, 0.01f);
    /* 160 x 160: large enough, although it is only 40 x 40 for itself. */
    LNV_CHECK_OK(lnv_node_set(tt_.ui, over, LNV_PROP_TRANSFORM,
                              &(LnvValue){.type = LNV_VALUE_TRANSFORM, .u.transform = lnv_mat3_scale(4.0f, 2.0f)}));
    tt_frame_(TT_FRAME_60);
    tt_.heard = 0u;
    tt_tap_(298.0f, 400.0f);
    LNV_CHECK_EQ_U64(tt_.heard, 0u);
    tt_tap_(302.0f, 400.0f);
    LNV_CHECK_EQ_U64(tt_count_(LNV_UI_EVENT_CLICK), 1u);
    lnv_node_destroy(tt_.ui, over);
    tt_.heard = 0u;
    /* A quarter turn: 40 x 20 is 20 x 40, from (310, 290) on. */
    over = tt_small_(LNV_WIDGET_BUTTON, page, 300.0f, 300.0f, 40.0f, 20.0f);
    LNV_CHECK_OK(lnv_node_set(tt_.ui, over, LNV_PROP_TRANSFORM_ORIGIN, &(LnvValue){.type = LNV_VALUE_POINT, .u.vec2 = {0.5f, 0.5f}}));
    LNV_CHECK_OK(lnv_node_set(tt_.ui, over, LNV_PROP_TRANSFORM,
                              &(LnvValue){.type = LNV_VALUE_TRANSFORM, .u.transform = lnv_mat3_rotate(1.57079633f)}));
    tt_listen_(over, LNV_UI_EVENT_POINTER_DOWN);
    tt_frame_(TT_FRAME_60);
    tt_.heard = 0u;
    tt_tap_(294.0f, 300.0f); /* 14 beside it, 4 above and below */
    tt_tap_(320.0f, 284.0f);
    LNV_CHECK_EQ_U64(tt_.heard, 0u);
    tt_tap_(300.0f, 288.0f);
    LNV_CHECK_EQ_U64(tt_count_(LNV_UI_EVENT_POINTER_DOWN), 1u);
    LNV_CHECK_NEAR(tt_last_(LNV_UI_EVENT_POINTER_DOWN)->at.x, 0.5f, 0.01f);
    LNV_CHECK_NEAR(tt_last_(LNV_UI_EVENT_POINTER_DOWN)->at.y, 19.5f, 0.01f);
    lnv_node_destroy(tt_.ui, over);
    tt_.heard = 0u;
    /* A widget that does something itself counts without any handler. */
    over = tt_node_(LNV_WIDGET_CHECK_BOX, page, 20.0f, 20.0f);
    LNV_CHECK_OK(lnv_node_set(tt_.ui, over, LNV_PROP_MARGIN,
                              &(LnvValue){.type = LNV_VALUE_THICKNESS, .u.thickness = {300.0f, 200.0f, 0.0f, 0.0f}}));
    tt_frame_(TT_FRAME_60);
    LNV_CHECK_NEAR(lnv_node_window_bounds(tt_.ui, over).x, 300.0f, 0.0f);
    LNV_CHECK_NEAR(lnv_node_window_bounds(tt_.ui, over).w, 20.0f, 0.0f);
    tt_tap_(290.0f, 210.0f);
    {
        LnvValue v;
        LNV_CHECK_OK(lnv_node_get(tt_.ui, over, LNV_PROP_CHECKED, &v));
        LNV_CHECK(v.type == LNV_VALUE_BOOL ? v.u.b : v.u.i != 0);
    }
    /* Two at the same distance: the upper one. */
    off = tt_small_(LNV_WIDGET_BUTTON, page, 300.0f, 100.0f, 20.0f, 20.0f);
    over = tt_small_(LNV_WIDGET_BUTTON, page, 340.0f, 100.0f, 20.0f, 20.0f);
    tt_frame_(TT_FRAME_60);
    LNV_CHECK_EQ_U64(tt_tapped_(330.0f, 110.0f), over.id);
    LNV_CHECK_OK(lnv_node_set_int(tt_.ui, off, LNV_PROP_Z_INDEX, 1));
    tt_frame_(TT_FRAME_60);
    LNV_CHECK_EQ_U64(tt_tapped_(330.0f, 110.0f), off.id);
    LNV_CHECK_EQ_U64(tt_tapped_(331.0f, 110.0f), over.id); /* but nearer is nearer */
    /* A finger on a control that is disabled means that one. */
    LNV_CHECK_OK(lnv_node_set_bool(tt_.ui, b, LNV_PROP_ENABLED, false));
    LNV_CHECK_OK(lnv_node_set(tt_.ui, b, LNV_PROP_MARGIN,
                              &(LnvValue){.type = LNV_VALUE_THICKNESS, .u.thickness = {125.0f, 95.0f, 0.0f, 0.0f}}));
    tt_frame_(TT_FRAME_60);
    LNV_CHECK_EQ_U64(tt_tapped_(128.0f, 110.0f), 0u);
    LNV_CHECK_EQ_U64(tt_tapped_(92.0f, 110.0f), a.id);

    /* It is on the control all the time, as far beside the finger as at the press. */
    tt_listen_(a, LNV_UI_EVENT_DRAG_MOVE);
    tt_listen_(a, LNV_UI_EVENT_DRAG_END);
    tt_.heard = 0u;
    tt_do_(TT_DOWN, 1u, 92.0f, 92.0f, 10 * TT_MS);
    tt_do_(TT_MOVE, 1u, 112.0f, 92.0f, 10 * TT_MS);
    tt_do_(TT_MOVE, 1u, 122.0f, 82.0f, 10 * TT_MS);
    tt_do_(TT_UP, 1u, 122.0f, 82.0f, 10 * TT_MS);
    LNV_CHECK_EQ_U64(tt_.heard, 2u);
    LNV_CHECK_NEAR(tt_.log[0].at.x, 30.5f, 0.01f);
    LNV_CHECK_NEAR(tt_.log[0].at.y, -9.5f, 0.01f);
    LNV_CHECK_NEAR(tt_.log[1].at.x, 30.5f, 0.01f);
    LNV_CHECK_NEAR(tt_.log[1].at.y, -9.5f, 0.01f);
    tt_listen_(a, LNV_UI_EVENT_POINTER_CANCEL); /* tt_hear_ compares the place with that in `input` */
    tt_.heard = 0u;
    tt_do_(TT_DOWN, 1u, 92.0f, 92.0f, 10 * TT_MS);
    tt_do_(LNV_EVENT_POINTER_CANCEL, 1u, 92.0f, 92.0f, 10 * TT_MS);
    LNV_CHECK_EQ_U64(tt_.heard, 1u);
    LNV_CHECK_NEAR(tt_.log[0].at.x, 0.5f, 0.01f);

    /* Not through the edge of what cuts it off. */
    clip = tt_small_(LNV_WIDGET_STACK, page, 100.0f, 300.0f, 100.0f, 60.0f);
    LNV_CHECK_OK(lnv_node_set_bool(tt_.ui, clip, LNV_PROP_CLIP, true));
    lnv_node_destroy(tt_.ui, clip);
    clip = tt_node_(LNV_WIDGET_STACK, page, 100.0f, 60.0f);
    LNV_CHECK_OK(lnv_node_set(tt_.ui, clip, LNV_PROP_MARGIN,
                              &(LnvValue){.type = LNV_VALUE_THICKNESS, .u.thickness = {100.0f, 300.0f, 0.0f, 0.0f}}));
    LNV_CHECK_OK(lnv_node_set_bool(tt_.ui, clip, LNV_PROP_CLIP, true));
    inside = tt_small_(LNV_WIDGET_BUTTON, clip, 0.0f, 20.0f, 20.0f, 20.0f);
    tt_frame_(TT_FRAME_60);
    LNV_CHECK_EQ_U64(tt_tapped_(95.0f, 330.0f), 0u);
    LNV_CHECK_EQ_U64(tt_tapped_(125.0f, 330.0f), inside.id);
    /* Nor out of a view that it is scrolled out of. */
    view = tt_view_(page, 200.0f, 100.0f, 200.0f, 500.0f, NULL);
    LNV_CHECK_OK(lnv_node_set(tt_.ui, view, LNV_PROP_MARGIN,
                              &(LnvValue){.type = LNV_VALUE_THICKNESS, .u.thickness = {300.0f, 300.0f, 0.0f, 0.0f}}));
    inside = tt_small_(LNV_WIDGET_BUTTON, lnv_node_first_child(tt_.ui, view), 50.0f, 0.0f, 20.0f, 20.0f);
    tt_frame_(TT_FRAME_60);
    LNV_CHECK_EQ_U64(tt_tapped_(360.0f, 330.0f), inside.id);
    LNV_CHECK_EQ_U64(tt_tapped_(360.0f, 295.0f), 0u);
    LNV_CHECK_OK(lnv_scroll_view_scroll_to(tt_.ui, view, lnv_vec2(0.0f, 21.0f), false));
    tt_frame_(TT_FRAME_60);
    LNV_CHECK_EQ_U64(tt_tapped_(360.0f, 302.0f), 0u);
    LNV_CHECK(tt_settle_() < 20);
    tt_close_();
}

static void test_touch_targets_of_popups_and_parts(void)
{
    LnvNode page, below, dialog, button, slider, split, a, box;
    LnvPopupDesc pd = lnv_popup_desc_default();
    LnvValue v;
    LnvRect r;
    float was;
    LNV_REQUIRE(tt_open_(600.0f, 600.0f));
    page = tt_node_(LNV_WIDGET_STACK, lnv_ui_root(tt_.ui), 600.0f, 600.0f);
    below = tt_small_(LNV_WIDGET_BUTTON, page, 300.0f, 200.0f, 20.0f, 20.0f);
    tt_frame_(0);
    LNV_CHECK_EQ_U64(tt_tapped_(295.0f, 210.0f), below.id);
    /* Behind a modal popup there is nothing. */
    LNV_CHECK_OK(lnv_node_create(tt_.ui, LNV_WIDGET_STACK, &dialog));
    LNV_CHECK_OK(lnv_node_set_length(tt_.ui, dialog, LNV_PROP_WIDTH, lnv_length_dp(200.0f)));
    LNV_CHECK_OK(lnv_node_set_length(tt_.ui, dialog, LNV_PROP_HEIGHT, lnv_length_dp(200.0f)));
    button = tt_small_(LNV_WIDGET_BUTTON, dialog, 100.0f, 100.0f, 20.0f, 20.0f);
    pd.content = dialog;
    pd.anchor = page;
    pd.placement = LNV_POPUP_CENTER;
    pd.flags = LNV_POPUP_MODAL;
    LNV_CHECK_OK(lnv_ui_open_popup(tt_.ui, &pd));
    tt_frame_(TT_FRAME_60);
    r = lnv_node_window_bounds(tt_.ui, button);
    LNV_CHECK_EQ_U64(tt_tapped_(r.x - 5.0f, r.y + 10.0f), button.id);
    LNV_CHECK_EQ_U64(tt_tapped_(295.0f, 195.0f), 0u);
    lnv_ui_close_popup(tt_.ui, dialog);
    lnv_node_destroy(tt_.ui, dialog);
    tt_frame_(TT_FRAME_60);

    /* A thin slider and a thin splitter can be taken from beside them, and dragged like that. */
    slider = tt_node_(LNV_WIDGET_SLIDER, page, 200.0f, 16.0f);
    LNV_CHECK_OK(lnv_node_set_float(tt_.ui, slider, LNV_PROP_MAX, 100.0f));
    split = tt_node_(LNV_WIDGET_SPLIT_VIEW, page, 400.0f, 100.0f);
    LNV_CHECK_OK(lnv_node_set(tt_.ui, split, LNV_PROP_MARGIN,
                              &(LnvValue){.type = LNV_VALUE_THICKNESS, .u.thickness = {0.0f, 400.0f, 0.0f, 0.0f}}));
    a = tt_node_(LNV_WIDGET_PANEL, split, -1.0f, -1.0f);
    (void)tt_node_(LNV_WIDGET_PANEL, split, -1.0f, -1.0f);
    tt_frame_(TT_FRAME_60);
    tt_frame_(TT_FRAME_60);
    tt_do_(TT_DOWN, 1u, 100.0f, 26.0f, 10 * TT_MS);
    LNV_CHECK_NEAR(tt_float_(slider, LNV_PROP_VALUE), 50.0f, 2.0f);
    tt_do_(TT_MOVE, 1u, 150.0f, 40.0f, 10 * TT_MS);
    LNV_CHECK_NEAR(tt_float_(slider, LNV_PROP_VALUE), 77.0f, 3.0f);
    tt_do_(TT_UP, 1u, 150.0f, 40.0f, 10 * TT_MS);
    r = lnv_node_window_bounds(tt_.ui, a);
    was = r.w;
    tt_do_(TT_DOWN, 1u, r.x + r.w - 15.0f, 450.0f, 10 * TT_MS);
    tt_do_(TT_MOVE, 1u, r.x + r.w - 65.0f, 450.0f, 10 * TT_MS);
    tt_do_(TT_UP, 1u, r.x + r.w - 65.0f, 450.0f, 10 * TT_MS);
    tt_frame_(TT_FRAME_60);
    LNV_CHECK_NEAR(lnv_node_window_bounds(tt_.ui, a).w, was - 50.0f, 3.0f);
    LNV_CHECK_EQ_INT(tt_settle_(), 0);

    /* Lifted beside a small box after a little movement: it is still a click on it. */
    box = tt_small_(LNV_WIDGET_CHECK_BOX, page, 500.0f, 300.0f, 20.0f, 20.0f);
    tt_frame_(TT_FRAME_60);
    tt_do_(TT_DOWN, 1u, 495.0f, 310.0f, 10 * TT_MS);
    tt_do_(TT_UP, 1u, 489.0f, 312.0f, 10 * TT_MS);
    LNV_CHECK_OK(lnv_node_get(tt_.ui, box, LNV_PROP_CHECKED, &v));
    LNV_CHECK_EQ_INT(v.u.i, 1);
    tt_close_();
}

/* ==== All widgets that scroll ================================================================ */

typedef struct TtList_ {
    LnvListModel base;
    LnvListModelVtbl vtbl;
    uint32_t count;
    float row_h; /* 0: each has another height */
} TtList_;

static TtList_ tt_list_;

static uint32_t tt_list_count_(const LnvListModel *m)
{
    return ((const TtList_ *)m)->count;
}

static uint64_t tt_list_key_(const LnvListModel *m, uint32_t index)
{
    LNV_UNUSED(m);
    return 1u + (uint64_t)index;
}

static LnvResult tt_list_subscribe_(LnvListModel *m, LnvListModelChangedFn fn, void *user, uint64_t *out_token)
{
    LNV_UNUSED(m);
    LNV_UNUSED(fn);
    LNV_UNUSED(user);
    *out_token = 1u;
    return LNV_OK;
}

static void tt_list_unsubscribe_(LnvListModel *m, uint64_t token)
{
    LNV_UNUSED(m);
    LNV_UNUSED(token);
}

static LnvResult tt_row_create_(LnvUi *ui, uint32_t view_type, void *user, LnvNode *out_item)
{
    LNV_UNUSED(view_type);
    LNV_UNUSED(user);
    return lnv_node_create(ui, LNV_WIDGET_STACK, out_item);
}

static void tt_row_bind_(LnvUi *ui, LnvNode item, const LnvListModel *m, uint32_t index, void *user)
{
    const TtList_ *l = (const TtList_ *)m;
    LNV_UNUSED(user);
    (void)lnv_node_set_length(ui, item, LNV_PROP_HEIGHT, lnv_length_dp(l->row_h > 0.0f ? l->row_h : 20.0f + (float)(index * 7u % 25u) * 4.0f));
    lnv_node_set_user(ui, item, (void *)((uintptr_t)index + 1u));
}

static LnvNode tt_make_list_(float w, float h, uint32_t count, float estimate, float row_h)
{
    LnvListViewDelegate del = lnv_list_view_delegate_default();
    LnvNode list = tt_node_(LNV_WIDGET_LIST_VIEW, lnv_ui_root(tt_.ui), w, h);
    memset(&tt_list_, 0, sizeof(tt_list_));
    tt_list_.vtbl.size = (uint32_t)sizeof(tt_list_.vtbl);
    tt_list_.vtbl.count = tt_list_count_;
    tt_list_.vtbl.item_key = tt_list_key_;
    tt_list_.vtbl.subscribe = tt_list_subscribe_;
    tt_list_.vtbl.unsubscribe = tt_list_unsubscribe_;
    tt_list_.base.vtbl = &tt_list_.vtbl;
    tt_list_.count = count;
    tt_list_.row_h = row_h;
    del.create_item = tt_row_create_;
    del.bind_item = tt_row_bind_;
    LNV_CHECK_OK(lnv_node_set_float(tt_.ui, list, LNV_PROP_ESTIMATED_ITEM_EXTENT, estimate));
    LNV_CHECK_OK(lnv_node_set_enum(tt_.ui, list, LNV_PROP_SCROLL_BAR_VISIBILITY, LNV_PROP_SCROLL_BAR_VISIBILITY_NEVER));
    LNV_CHECK_OK(lnv_list_view_set_delegate(tt_.ui, list, &del));
    LNV_CHECK_OK(lnv_list_view_set_model(tt_.ui, list, &tt_list_.base));
    return list;
}

/* Where row `row` is in the list; TT_NOWHERE if it is not shown. */
static LnvVec2 tt_row_at_(LnvNode list, uint32_t row)
{
    LnvNode c = lnv_node_first_child(tt_.ui, list);
    while (c.id != 0u) {
        if (lnv_node_user(tt_.ui, c) == (void *)((uintptr_t)row + 1u)) {
            const LnvRect r = lnv_node_window_bounds(tt_.ui, c), l = lnv_node_window_bounds(tt_.ui, list);
            return lnv_vec2(r.x - l.x, r.y - l.y);
        }
        c = lnv_node_next_sibling(tt_.ui, c);
    }
    return lnv_vec2(TT_NOWHERE, TT_NOWHERE);
}

static void test_touch_lists(void)
{
    LnvNode list;
    float before, moved = 0.0f, last;
    uint32_t row;
    int i;
    /* A drag does not select, a tap does. */
    LNV_REQUIRE(tt_open_(400.0f, 400.0f));
    list = tt_make_list_(200.0f, 200.0f, 1000u, 40.0f, 40.0f);
    LNV_CHECK_OK(lnv_node_set_enum(tt_.ui, list, LNV_PROP_SELECTION_MODE, LNV_PROP_SELECTION_MODE_SINGLE));
    tt_frame_(0);
    tt_frame_(TT_FRAME_60);
    before = tt_row_at_(list, 3u).y;
    tt_drag_(1u, lnv_vec2(100.0f, 150.0f), lnv_vec2(100.0f, 102.0f), 4, 10 * TT_MS);
    LNV_CHECK_NEAR(tt_row_at_(list, 3u).y, before - 40.0f, 0.01f);
    tt_do_(TT_UP, 1u, 100.0f, 102.0f, 200 * TT_MS);
    LNV_CHECK_EQ_U64(lnv_list_view_selected_count(tt_.ui, list), 0u);
    tt_tap_(100.0f, 100.0f);
    LNV_CHECK_EQ_U64(lnv_list_view_selected_count(tt_.ui, list), 1u);
    /* Over the start: the rows, not the offset. */
    LNV_CHECK_OK(lnv_list_view_scroll_to_index(tt_.ui, list, 0u, LNV_LIST_SCROLL_START, false));
    (void)tt_settle_();
    before = tt_row_at_(list, 0u).y;
    tt_do_(TT_DOWN, 1u, 100.0f, 50.0f, 10 * TT_MS);
    tt_do_(TT_MOVE, 1u, 100.0f, 108.0f, 10 * TT_MS);
    LNV_CHECK_NEAR(tt_row_at_(list, 0u).y, before + roundf(tt_rubber_(50.0f, 200.0f)), 0.01f);
    LNV_CHECK_NEAR(tt_at_(list).y, 0.0f, 0.0f);
    tt_do_(TT_UP, 1u, 100.0f, 108.0f, 0);
    (void)tt_settle_();
    LNV_CHECK_NEAR(tt_row_at_(list, 0u).y, before, 0.0f);
    tt_close_();

    /* Rows whose heights are found out on the way: what is seen moves as the finger did, and glides on without a jump. */
    LNV_REQUIRE(tt_open_(400.0f, 400.0f));
    list = tt_make_list_(200.0f, 400.0f, 1000u, 32.0f, 0.0f);
    tt_frame_(0);
    tt_frame_(TT_FRAME_60);
    row = 3u;
    before = tt_row_at_(list, row).y;
    tt_drag_(1u, lnv_vec2(100.0f, 390.0f), lnv_vec2(100.0f, 250.0f), 14, 10 * TT_MS);
    LNV_CHECK_NEAR(tt_row_at_(list, row).y, before - 132.0f, 1.0f);
    tt_push_(TT_UP, 1u, 100.0f, 250.0f, tt_.t);
    last = 0.0f;
    for (i = 0; i < 300; ++i) {
        int64_t deadline = INT64_MAX;
        uint32_t seen = row;
        float a, b;
        while (seen < 1000u && tt_row_at_(list, seen).y < 100.0f) seen++;
        LNV_REQUIRE(seen < 1000u);
        a = tt_row_at_(list, seen).y;
        tt_frame_(TT_FRAME_60);
        b = tt_row_at_(list, seen).y;
        LNV_REQUIRE(b != TT_NOWHERE);
        LNV_CHECK(a - b >= -0.01f);
        if (i >= 2) LNV_CHECK_NEAR(a - b, last, 1.0f); /* slower and slower */
        last = a - b;
        moved += a - b;
        row = seen > 4u ? seen - 4u : 0u;
        if (!lnv_ui_needs_frame(tt_.ui, &deadline)) break;
    }
    LNV_CHECK_NEAR(moved, (1000.0 - 12.0) / TT_DECAY, 2.0);
    tt_close_();

    /* Ten million rows, near the end. */
    LNV_REQUIRE(tt_open_(400.0f, 400.0f));
    list = tt_make_list_(200.0f, 400.0f, 10000000u, 40.0f, 40.0f);
    tt_frame_(0);
    LNV_CHECK_OK(lnv_list_view_scroll_to_index(tt_.ui, list, 9000000u, LNV_LIST_SCROLL_START, false));
    (void)tt_settle_();
    before = tt_row_at_(list, 9000003u).y;
    LNV_REQUIRE(before != TT_NOWHERE);
    tt_drag_(1u, lnv_vec2(100.0f, 300.0f), lnv_vec2(100.0f, 252.0f), 4, 10 * TT_MS);
    LNV_CHECK_NEAR(tt_row_at_(list, 9000003u).y, before - 40.0f, 0.5f);
    tt_do_(TT_UP, 1u, 100.0f, 252.0f, 200 * TT_MS);
    tt_drag_(1u, lnv_vec2(100.0f, 390.0f), lnv_vec2(100.0f, 90.0f), 5, 10 * TT_MS); /* the fastest glide */
    tt_do_(TT_UP, 1u, 100.0f, 90.0f, 0);
    (void)tt_settle_();
    for (row = 9000000u; row < 9000200u && tt_row_at_(list, row).y < 0.0f; ++row) {}
    LNV_CHECK_NEAR((double)row, 9000000.0 + (40.0 + 292.0 + 5988.0 / TT_DECAY) / 40.0, 2.0);
    tt_close_();
}

static void test_touch_lists_sideways_and_grid(void)
{
    LnvNode list;
    LnvVec2 before, now;
    int turn;
    for (turn = 0; turn < 3; ++turn) {
        LNV_REQUIRE(tt_open_(400.0f, 400.0f));
        list = tt_make_list_(300.0f, 300.0f, 1000u, 60.0f, 60.0f);
        if (turn == 0) LNV_CHECK_OK(lnv_node_set_enum(tt_.ui, list, LNV_PROP_ORIENTATION, LNV_PROP_ORIENTATION_HORIZONTAL));
        if (turn >= 1) {
            LNV_CHECK_OK(lnv_node_set_float(tt_.ui, list, LNV_PROP_MIN_TILE_EXTENT, 70.0f));
        }
        if (turn == 2) LNV_CHECK_OK(lnv_node_set_enum(tt_.ui, list, LNV_PROP_DIRECTION, 2u));
        tt_frame_(0);
        tt_frame_(TT_FRAME_60);
        before = tt_row_at_(list, 0u);
        LNV_REQUIRE(before.x != TT_NOWHERE);
        if (turn == 0) {
            tt_drag_(1u, lnv_vec2(200.0f, 150.0f), lnv_vec2(172.0f, 150.0f), 2, 10 * TT_MS);
            now = tt_row_at_(list, 0u);
            LNV_CHECK_NEAR(now.x, before.x - 20.0f, 0.01f);
            LNV_CHECK_NEAR(now.y, before.y, 0.0f);
            tt_do_(TT_UP, 1u, 172.0f, 150.0f, 200 * TT_MS);
            tt_drag_(1u, lnv_vec2(200.0f, 150.0f), lnv_vec2(200.0f, 120.0f), 2, 10 * TT_MS); /* not its axis */
            LNV_CHECK_NEAR(tt_row_at_(list, 0u).x, before.x - 20.0f, 0.01f);
            tt_do_(TT_UP, 1u, 200.0f, 120.0f, 200 * TT_MS);
            tt_drag_(1u, lnv_vec2(100.0f, 150.0f), lnv_vec2(178.0f, 150.0f), 2, 10 * TT_MS); /* 50 beyond the start */
            LNV_CHECK_NEAR(tt_row_at_(list, 0u).x, before.x + roundf(tt_rubber_(50.0f, 300.0f)), 1.01f);
            tt_do_(TT_UP, 1u, 178.0f, 150.0f, 200 * TT_MS);
        } else {
            tt_drag_(1u, lnv_vec2(150.0f, 200.0f), lnv_vec2(150.0f, 172.0f), 2, 10 * TT_MS);
            now = tt_row_at_(list, 0u);
            LNV_CHECK_NEAR(now.x, before.x, 0.0f);
            LNV_CHECK_NEAR(now.y, before.y - 20.0f, 0.01f);
            tt_do_(TT_UP, 1u, 150.0f, 172.0f, 200 * TT_MS);
        }
        (void)tt_settle_();
        tt_close_();
    }
}

static LnvResult tt_cell_create_(LnvUi *ui, uint32_t column_id, void *user, LnvNode *out_node)
{
    LNV_UNUSED(column_id);
    LNV_UNUSED(user);
    return lnv_node_create(ui, LNV_WIDGET_STACK, out_node);
}

static void tt_cell_bind_(LnvUi *ui, LnvNode cell, const LnvListModel *m, uint32_t row, uint32_t column_id, void *user)
{
    LNV_UNUSED(m);
    LNV_UNUSED(user);
    lnv_node_set_user(ui, cell, (void *)((uintptr_t)row * 10u + column_id));
}

static LnvVec2 tt_cell_at_(LnvNode table, uintptr_t cell)
{
    LnvNode c = lnv_node_first_child(tt_.ui, table);
    while (c.id != 0u) {
        if (lnv_node_user(tt_.ui, c) == (void *)cell) {
            const LnvRect r = lnv_node_window_bounds(tt_.ui, c);
            return lnv_vec2(r.x, r.y);
        }
        c = lnv_node_next_sibling(tt_.ui, c);
    }
    return lnv_vec2(TT_NOWHERE, TT_NOWHERE);
}

/* A table goes both ways, and in a right-to-left one the end is at the left: the cells follow the finger all the same. */
static void test_touch_table(void)
{
    LnvTableColumnDesc cols[4];
    LnvTableCellDelegate del = lnv_table_cell_delegate_default();
    LnvNode table;
    LnvVec2 was, now;
    uint32_t i, total = 0u;
    int rtl;
    for (rtl = 0; rtl < 2; ++rtl) {
        const float to_end = rtl == 0 ? -1.0f : 1.0f; /* of a finger */
        LNV_REQUIRE(tt_open_(400.0f, 400.0f));
        memset(&tt_list_, 0, sizeof(tt_list_));
        tt_list_.vtbl.size = (uint32_t)sizeof(tt_list_.vtbl);
        tt_list_.vtbl.count = tt_list_count_;
        tt_list_.vtbl.item_key = tt_list_key_;
        tt_list_.vtbl.subscribe = tt_list_subscribe_;
        tt_list_.vtbl.unsubscribe = tt_list_unsubscribe_;
        tt_list_.base.vtbl = &tt_list_.vtbl;
        tt_list_.count = 500u;
        for (i = 0u; i < 4u; ++i) {
            cols[i] = lnv_table_column_desc_default();
            cols[i].column_id = i + 1u;
            cols[i].title_utf8 = "Column";
            cols[i].width_dip = 200.0f;
            cols[i].sortable = true;
        }
        del.create_cell = tt_cell_create_;
        del.bind_cell = tt_cell_bind_;
        table = tt_node_(LNV_WIDGET_TABLE_VIEW, lnv_ui_root(tt_.ui), 300.0f, 300.0f);
        if (rtl == 1) LNV_CHECK_OK(lnv_node_set_enum(tt_.ui, table, LNV_PROP_DIRECTION, 2u));
        LNV_CHECK_OK(lnv_table_view_set_columns(tt_.ui, table, cols, 4u));
        LNV_CHECK_OK(lnv_table_view_set_delegate(tt_.ui, table, &del));
        LNV_CHECK_OK(lnv_table_view_set_model(tt_.ui, table, &tt_list_.base));
        tt_frame_(0);
        tt_frame_(TT_FRAME_60);
        was = tt_cell_at_(table, 41u); /* row 4, column 1 */
        LNV_REQUIRE(was.x != TT_NOWHERE);
        tt_drag_(1u, lnv_vec2(150.0f, 200.0f), lnv_vec2(150.0f, 172.0f), 2, 10 * TT_MS);
        now = tt_cell_at_(table, 41u);
        LNV_CHECK_NEAR(now.y, was.y - 20.0f, 0.01f);
        LNV_CHECK_NEAR(now.x, was.x, 0.0f);
        tt_do_(TT_UP, 1u, 150.0f, 172.0f, 200 * TT_MS);
        tt_drag_(1u, lnv_vec2(150.0f, 200.0f), lnv_vec2(150.0f + to_end * 38.0f, 200.0f), 2, 10 * TT_MS);
        now = tt_cell_at_(table, 41u);
        LNV_CHECK_NEAR(now.x, was.x + to_end * 30.0f, 0.01f);
        LNV_CHECK_NEAR(tt_at_(table).x, 30.0f, 0.01f);
        tt_do_(TT_UP, 1u, 150.0f + to_end * 38.0f, 200.0f, 200 * TT_MS);
        tt_drag_(1u, lnv_vec2(150.0f, 200.0f), lnv_vec2(150.0f - to_end * 88.0f, 200.0f), 2, 10 * TT_MS); /* 50 beyond the start */
        LNV_CHECK_NEAR(tt_cell_at_(table, 41u).x, was.x - to_end * roundf(tt_rubber_(50.0f, 300.0f)), 1.01f);
        tt_do_(TT_UP, 1u, 150.0f - to_end * 88.0f, 200.0f, 0);
        (void)tt_settle_();
        LNV_CHECK_NEAR(tt_cell_at_(table, 41u).x, was.x, 0.0f);
        /* The speed goes the same way. */
        tt_drag_(1u, lnv_vec2(150.0f, 200.0f), lnv_vec2(150.0f + to_end * 100.0f, 200.0f), 5, 10 * TT_MS);
        tt_do_(TT_UP, 1u, 150.0f + to_end * 100.0f, 200.0f, 0);
        (void)tt_settle_();
        LNV_CHECK(tt_at_(table).x > 300.0f);
        LNV_CHECK_OK(lnv_table_view_get_selected_rows(tt_.ui, table, NULL, 0u, &total));
        LNV_CHECK_EQ_U64(total, 0u);
        /* At the header a finger moves the columns. */
        tt_drag_(1u, lnv_vec2(150.0f, 15.0f), lnv_vec2(150.0f - to_end * 100.0f, 15.0f), 5, 10 * TT_MS);
        now.x = tt_at_(table).x;
        tt_do_(LNV_EVENT_POINTER_CANCEL, 1u, 150.0f, 15.0f, 10 * TT_MS);
        LNV_CHECK_NEAR(tt_at_(table).x, now.x, 0.0f);
        LNV_CHECK_OK(lnv_table_view_set_model(tt_.ui, table, NULL));
        tt_close_();
    }
}

static uint32_t tt_tree_child_count_(const LnvTreeModel *m, uint64_t parent)
{
    LNV_UNUSED(m);
    return parent == 0u ? 100u : (parent <= 100u ? 3u : 0u);
}

static uint64_t tt_tree_child_id_(const LnvTreeModel *m, uint64_t parent, uint32_t i)
{
    LNV_UNUSED(m);
    return parent == 0u ? 1u + i : parent * 1000u + i;
}

static bool tt_tree_has_children_(const LnvTreeModel *m, uint64_t id)
{
    LNV_UNUSED(m);
    return id <= 100u;
}

static void tt_tree_bind_(LnvUi *ui, LnvNode item, const LnvTreeModel *m, uint64_t id, uint32_t depth, bool expanded,
                          bool has_children, void *user)
{
    LNV_UNUSED(m);
    LNV_UNUSED(depth);
    LNV_UNUSED(expanded);
    LNV_UNUSED(has_children);
    LNV_UNUSED(user);
    lnv_node_set_user(ui, item, (void *)(uintptr_t)id);
}

static void test_touch_tree(void)
{
    static LnvTreeModelVtbl vtbl;
    static LnvTreeModel model;
    LnvTreeViewDelegate del = lnv_tree_view_delegate_default();
    LnvNode tree;
    LnvVec2 was;
    uint32_t total = 0u;
    bool open = false;
    LNV_REQUIRE(tt_open_(400.0f, 400.0f));
    vtbl.size = (uint32_t)sizeof(vtbl);
    vtbl.child_count = tt_tree_child_count_;
    vtbl.child_id = tt_tree_child_id_;
    vtbl.has_children = tt_tree_has_children_;
    model.vtbl = &vtbl;
    del.create_item = tt_row_create_;
    del.bind_item = tt_tree_bind_;
    tree = tt_node_(LNV_WIDGET_TREE_VIEW, lnv_ui_root(tt_.ui), 300.0f, 300.0f);
    LNV_CHECK_OK(lnv_tree_view_set_delegate(tt_.ui, tree, &del));
    LNV_CHECK_OK(lnv_tree_view_set_model(tt_.ui, tree, &model));
    tt_frame_(0);
    tt_frame_(TT_FRAME_60);
    was = tt_cell_at_(tree, 5u);
    LNV_REQUIRE(was.x != TT_NOWHERE);
    tt_drag_(1u, lnv_vec2(150.0f, 200.0f), lnv_vec2(150.0f, 172.0f), 2, 10 * TT_MS);
    LNV_CHECK_NEAR(tt_cell_at_(tree, 5u).y, was.y - 20.0f, 0.01f);
    tt_do_(TT_UP, 1u, 150.0f, 172.0f, 200 * TT_MS);
    tt_drag_(1u, lnv_vec2(150.0f, 200.0f), lnv_vec2(150.0f, 278.0f), 2, 10 * TT_MS);
    LNV_CHECK_NEAR(tt_cell_at_(tree, 5u).y, was.y + roundf(tt_rubber_(50.0f, 300.0f)), 1.01f);
    tt_do_(TT_UP, 1u, 150.0f, 278.0f, 200 * TT_MS);
    (void)tt_settle_();
    LNV_CHECK_NEAR(tt_cell_at_(tree, 5u).y, was.y, 0.0f);
    LNV_CHECK_OK(lnv_tree_view_get_selected(tt_.ui, tree, NULL, 0u, &total));
    LNV_CHECK_EQ_U64(total, 0u);
    /* The arrow is 48 wide for a finger, in its own row. It begins 6 from the left and is 20 wide for a mouse. */
    tt_tap_(38.0f, was.y + 14.0f);
    LNV_CHECK_OK(lnv_tree_view_is_expanded(tt_.ui, tree, 5u, &open));
    LNV_CHECK(open);
    tt_tap_(42.0f, was.y + 14.0f);
    LNV_CHECK_OK(lnv_tree_view_is_expanded(tt_.ui, tree, 5u, &open));
    LNV_CHECK(open);
    LNV_CHECK_OK(lnv_tree_view_set_model(tt_.ui, tree, NULL));
    tt_close_();
}

typedef struct TtProps_ {
    LnvPropertySource base;
    float value[40];
} TtProps_;

static uint32_t tt_props_count_(const LnvPropertySource *s)
{
    LNV_UNUSED(s);
    return 40u;
}

static LnvResult tt_props_describe_(const LnvPropertySource *s, uint32_t i, LnvPropertyEntry *out)
{
    LNV_UNUSED(s);
    *out = lnv_property_entry_default();
    out->id = i + 1u;
    out->name_utf8 = "value";
    out->type = LNV_VALUE_FLOAT;
    out->max_value = 1.0f;
    return LNV_OK;
}

static LnvResult tt_props_get_(const LnvPropertySource *s, uint32_t id, LnvValue *out)
{
    *out = lnv_value_float(((const TtProps_ *)s)->value[id - 1u]);
    return LNV_OK;
}

static LnvResult tt_props_set_(LnvPropertySource *s, uint32_t id, const LnvValue *v)
{
    ((TtProps_ *)s)->value[id - 1u] = v->u.f;
    return LNV_OK;
}

static void test_touch_property_grid(void)
{
    static const LnvPropertySourceVtbl vtbl = {(uint32_t)sizeof(LnvPropertySourceVtbl), tt_props_count_, tt_props_describe_,
                                               tt_props_get_, tt_props_set_};
    static TtProps_ props;
    LnvNode grid;
    uint32_t i, open_id = 0u, open_row = 0u;
    LNV_REQUIRE(tt_open_(400.0f, 400.0f));
    memset(&props, 0, sizeof(props));
    props.base.vtbl = &vtbl;
    grid = tt_node_(LNV_WIDGET_PROPERTY_GRID, lnv_ui_root(tt_.ui), 300.0f, 300.0f);
    LNV_CHECK_OK(lnv_property_grid_set_source(tt_.ui, grid, &props.base));
    tt_frame_(0);
    tt_frame_(TT_FRAME_60);
    tt_drag_(1u, lnv_vec2(250.0f, 150.0f), lnv_vec2(250.0f, 122.0f), 2, 10 * TT_MS); /* it begins on a value */
    LNV_CHECK_NEAR(tt_at_(grid).y, 20.0f, 0.01f);
    tt_do_(TT_UP, 1u, 250.0f, 122.0f, 200 * TT_MS);
    for (i = 0u; i < 40u; ++i) LNV_CHECK_NEAR(props.value[i], 0.0f, 0.0f);
    LNV_CHECK(!lnv_wpg_active_editor_for_test_(tt_.ui, grid, &open_id, &open_row));
    LNV_CHECK_NEAR(lnv_uiscroll_over_(tt_.ui, grid).y, 0.0f, 0.0f);
    tt_drag_(1u, lnv_vec2(250.0f, 100.0f), lnv_vec2(250.0f, 178.0f), 2, 10 * TT_MS);
    LNV_CHECK(lnv_uiscroll_over_(tt_.ui, grid).y < -20.0f);
    tt_do_(TT_UP, 1u, 250.0f, 178.0f, 200 * TT_MS);
    (void)tt_settle_();
    LNV_CHECK_NEAR(lnv_uiscroll_over_(tt_.ui, grid).y, 0.0f, 0.0f);
    LNV_CHECK_OK(lnv_property_grid_set_source(tt_.ui, grid, NULL));
    tt_close_();
}

static uint32_t tt_px_[3][TT_PX][TT_PX];

static void tt_draw_(uint32_t (*out)[TT_PX])
{
    LnvRender2DTarget rt;
    LnvCanvas *canvas = NULL;
    LnvGpuBufferDesc bd;
    LnvGpuBuffer rb = {0};
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuTextureRegion reg;
    static unsigned char raw[TT_PX * 1024u];
    uint32_t y;
    memset(&rt, 0, sizeof(rt));
    rt.size = (uint32_t)sizeof(rt);
    rt.texture = tt_.tex;
    rt.content_scale = 1.0f;
    rt.load = LNV_GPU_LOAD_CLEAR;
    rt.clear_color = lnv_color8(0u, 0u, 0u, 255u);
    LNV_CHECK_OK(lnv_gpu_begin_frame(tt_.dev, NULL));
    LNV_CHECK_OK(lnv_render2d_begin(tt_.r2d, &rt, &canvas));
    LNV_CHECK_OK(lnv_ui_draw(tt_.ui, canvas));
    LNV_CHECK_OK(lnv_render2d_end(tt_.r2d, canvas, NULL));
    LNV_CHECK_OK(lnv_gpu_end_frame(tt_.dev));
    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = sizeof(raw);
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    LNV_CHECK_OK(lnv_gpu_buffer_create(tt_.dev, &bd, NULL, &rb));
    LNV_CHECK_OK(lnv_gpu_begin_frame(tt_.dev, NULL));
    LNV_CHECK_OK(lnv_gpu_acquire_command_buffer(tt_.dev, &cmd));
    memset(&reg, 0, sizeof(reg));
    reg.width = reg.height = TT_PX;
    lnv_gpu_cmd_copy_texture_to_buffer(cmd, tt_.tex, &reg, rb, 0u, 1024u);
    LNV_CHECK_OK(lnv_gpu_submit(tt_.dev, cmd));
    LNV_CHECK_OK(lnv_gpu_end_frame(tt_.dev));
    LNV_CHECK_OK(lnv_gpu_wait_idle(tt_.dev));
    LNV_CHECK_OK(lnv_gpu_buffer_read(tt_.dev, rb, 0u, raw, sizeof(raw)));
    lnv_gpu_buffer_destroy(tt_.dev, rb);
    for (y = 0u; y < TT_PX; ++y) memcpy(out[y], raw + y * 1024u, sizeof(out[y]));
}

/* A device that draws in software may round the same colour in another way when it is somewhere else. */
static bool tt_px_differs_(uint32_t a, uint32_t b)
{
    int i;
    for (i = 0; i < 32; i += 8) {
        if (abs((int)(a >> i & 0xFFu) - (int)(b >> i & 0xFFu)) > 2) return true;
    }
    return false;
}

/* What these widgets draw themselves, text and rows, is beyond the end as well. */
static void test_touch_over_the_end_is_drawn(void)
{
    static const LnvPropertySourceVtbl pv = {(uint32_t)sizeof(LnvPropertySourceVtbl), tt_props_count_, tt_props_describe_,
                                             tt_props_get_, tt_props_set_};
    static LnvTreeModelVtbl tv;
    static LnvTreeModel tree;
    static TtProps_ props;
    int kind;
    for (kind = 0; kind < 5; ++kind) { /* a table goes sideways, too */
        const bool x_axis = kind == 4;
        LnvNode n;
        LnvVec2 over;
        uint32_t x, y, kx, ky, drawn = 0u, wrong = 0u;
        if (!tt_open_all_((float)TT_PX, (float)TT_PX, true)) return;
        n = tt_node_(kind == 0   ? LNV_WIDGET_TEXT_AREA
                     : kind == 1 ? LNV_WIDGET_TREE_VIEW
                     : kind == 2 ? LNV_WIDGET_PROPERTY_GRID
                                 : LNV_WIDGET_TABLE_VIEW,
                     lnv_ui_root(tt_.ui), (float)TT_PX, (float)TT_PX);
        LNV_CHECK_OK(lnv_node_set_enum(tt_.ui, n, LNV_PROP_SCROLL_BAR_VISIBILITY, LNV_PROP_SCROLL_BAR_VISIBILITY_NEVER));
        LNV_CHECK_OK(lnv_node_set_string(tt_.ui, n, LNV_PROP_FONT_FAMILY, "LnvTestSans"));
        if (kind == 0) {
            LNV_CHECK_OK(lnv_node_set_string(tt_.ui, n, LNV_PROP_TEXT, "AB\nBA\nA\nB\nAA\nBB\nAB\nBA\nA\nB\nAA\nBB\nAB\nBA\nA\nB\nAA\nBB"));
        } else if (kind == 1) {
            LnvTreeViewDelegate del = lnv_tree_view_delegate_default();
            tv.size = (uint32_t)sizeof(tv);
            tv.child_count = tt_tree_child_count_;
            tv.child_id = tt_tree_child_id_;
            tv.has_children = tt_tree_has_children_;
            tree.vtbl = &tv;
            del.create_item = tt_row_create_;
            del.bind_item = tt_tree_bind_;
            LNV_CHECK_OK(lnv_tree_view_set_delegate(tt_.ui, n, &del));
            LNV_CHECK_OK(lnv_tree_view_set_model(tt_.ui, n, &tree));
            LNV_CHECK_OK(lnv_tree_view_select_node(tt_.ui, n, 4u, true));
        } else if (kind == 2) {
            memset(&props, 0, sizeof(props));
            props.base.vtbl = &pv;
            LNV_CHECK_OK(lnv_property_grid_set_source(tt_.ui, n, &props.base));
        } else {
            LnvTableColumnDesc cols[3];
            LnvTableCellDelegate del = lnv_table_cell_delegate_default();
            memset(&tt_list_, 0, sizeof(tt_list_));
            tt_list_.vtbl.size = (uint32_t)sizeof(tt_list_.vtbl);
            tt_list_.vtbl.count = tt_list_count_;
            tt_list_.vtbl.item_key = tt_list_key_;
            tt_list_.vtbl.subscribe = tt_list_subscribe_;
            tt_list_.vtbl.unsubscribe = tt_list_unsubscribe_;
            tt_list_.base.vtbl = &tt_list_.vtbl;
            tt_list_.count = 100u;
            for (x = 0u; x < 3u; ++x) {
                cols[x] = lnv_table_column_desc_default();
                cols[x].column_id = x + 1u;
                cols[x].title_utf8 = "AB";
                cols[x].width_dip = 100.0f;
            }
            del.create_cell = tt_cell_create_;
            del.bind_cell = tt_cell_bind_;
            LNV_CHECK_OK(lnv_table_view_set_columns(tt_.ui, n, cols, 3u));
            LNV_CHECK_OK(lnv_table_view_set_delegate(tt_.ui, n, &del));
            LNV_CHECK_OK(lnv_table_view_set_model(tt_.ui, n, &tt_list_.base));
            LNV_CHECK_OK(lnv_table_view_set_selected_row(tt_.ui, n, 1u, true));
        }
        tt_frame_(0);
        (void)tt_settle_();
        tt_draw_(tt_px_[0]);
        tt_do_(TT_DOWN, 1u, 100.0f, 150.0f, 10 * TT_MS);
        tt_do_(TT_MOVE, 1u, x_axis ? 158.0f : 100.0f, x_axis ? 150.0f : 208.0f, 10 * TT_MS); /* 50 beyond the start */
        (void)tt_settle_();
        over = lnv_uiscroll_over_(tt_.ui, n);
        kx = (uint32_t)-over.x;
        ky = (uint32_t)-over.y;
        LNV_CHECK_EQ_U64(x_axis ? kx : ky, (uint32_t)roundf(tt_rubber_(50.0f, 200.0f)));
        LNV_CHECK_EQ_U64(x_axis ? ky : kx, 0u);
        tt_draw_(tt_px_[1]);
        for (y = 80u; y < (kind == 2 ? 150u : 190u); ++y) { /* the header of a table and what a grid says below the rows stay */
            for (x = x_axis ? 60u : 12u; x < 190u; ++x) {
                drawn += tt_px_[0][y][x] != tt_px_[0][195][195] ? 1u : 0u;
                wrong += tt_px_differs_(tt_px_[1][y][x], tt_px_[0][y - ky][x - kx]) ? 1u : 0u;
            }
        }
        LNV_CHECK(drawn > 20u);
        LNV_CHECK_EQ_U64(wrong, 0u);
        if (x_axis) { /* what the header says moves with the columns */
            for (wrong = 0u, y = 4u; y < 24u; ++y) {
                for (x = 60u; x < 190u; ++x) wrong += tt_px_differs_(tt_px_[1][y][x], tt_px_[0][y][x - kx]) ? 1u : 0u;
            }
            LNV_CHECK_EQ_U64(wrong, 0u);
        }
        tt_do_(TT_UP, 1u, x_axis ? 158.0f : 100.0f, x_axis ? 150.0f : 208.0f, 200 * TT_MS);
        (void)tt_settle_();
        tt_draw_(tt_px_[2]);
        LNV_CHECK(memcmp(tt_px_[2], tt_px_[0], sizeof(tt_px_[0])) == 0);
        if (kind == 1) LNV_CHECK_OK(lnv_tree_view_set_model(tt_.ui, n, NULL));
        if (kind == 2) LNV_CHECK_OK(lnv_property_grid_set_source(tt_.ui, n, NULL));
        if (kind >= 3) LNV_CHECK_OK(lnv_table_view_set_model(tt_.ui, n, NULL));
        tt_close_();
    }
}

/* A list of choices and a long menu: a flick does not choose. */
static void test_touch_combo_box_and_menu(void)
{
    static const char *const names[] = {"0",  "1",  "2",  "3",  "4",  "5",  "6",  "7",  "8",  "9",  "10", "11", "12", "13", "14",
                                        "15", "16", "17", "18", "19", "20", "21", "22", "23", "24", "25", "26", "27", "28", "29"};
    LnvNode combo, menu, item, first = {0u};
    LnvPopupDesc pd = lnv_popup_desc_default();
    LnvValue v;
    LnvRect r;
    LnvNode popup;
    float was;
    int i;
    LNV_REQUIRE(tt_open_(400.0f, 400.0f));
    combo = tt_node_(LNV_WIDGET_COMBO_BOX, lnv_ui_root(tt_.ui), 200.0f, 32.0f);
    LNV_CHECK_OK(lnv_combo_box_set_items(tt_.ui, combo, names, 30u));
    tt_frame_(0);
    tt_tap_(100.0f, 16.0f);
    tt_frame_(TT_FRAME_60);
    LNV_CHECK_EQ_U64(tt_.ui->popups.count, 1u);
    popup = LNV_VEC_AT(&tt_.ui->popups, LnvUiPopupEntry_, 0u)->content;
    r = lnv_node_window_bounds(tt_.ui, popup);
    LNV_CHECK_OK(lnv_node_get(tt_.ui, combo, LNV_PROP_SELECTED_INDEX, &v));
    LNV_CHECK_EQ_INT(v.u.i, -1);
    tt_drag_(1u, lnv_vec2(r.x + 50.0f, r.y + r.h - 20.0f), lnv_vec2(r.x + 50.0f, r.y + r.h - 80.0f), 6, 10 * TT_MS);
    tt_do_(TT_UP, 1u, r.x + 50.0f, r.y + r.h - 80.0f, 0);
    (void)tt_settle_();
    LNV_CHECK_EQ_U64(tt_.ui->popups.count, 1u);
    LNV_CHECK_OK(lnv_node_get(tt_.ui, combo, LNV_PROP_SELECTED_INDEX, &v));
    LNV_CHECK_EQ_INT(v.u.i, -1);
    tt_tap_(r.x + 50.0f, r.y + 60.0f);
    LNV_CHECK_OK(lnv_node_get(tt_.ui, combo, LNV_PROP_SELECTED_INDEX, &v));
    LNV_CHECK(v.u.i > 3);
    LNV_CHECK_EQ_U64(tt_.ui->popups.count, 0u);
    /* Open again, and a tap on the box closes it: it does not open it once more. */
    tt_tap_(100.0f, 16.0f);
    tt_frame_(TT_FRAME_60);
    LNV_CHECK_EQ_U64(tt_.ui->popups.count, 1u);
    tt_tap_(100.0f, 16.0f);
    tt_frame_(TT_FRAME_60);
    LNV_CHECK_EQ_U64(tt_.ui->popups.count, 0u);
    /* The same where the box is in something that scrolls, and the press waits. */
    lnv_node_destroy(tt_.ui, combo);
    {
        LnvNode content;
        (void)tt_view_(lnv_ui_root(tt_.ui), 300.0f, 300.0f, 300.0f, 1000.0f, &content);
        combo = tt_node_(LNV_WIDGET_COMBO_BOX, content, 200.0f, 32.0f);
        LNV_CHECK_OK(lnv_combo_box_set_items(tt_.ui, combo, names, 30u));
    }
    tt_frame_(TT_FRAME_60);
    tt_do_(TT_DOWN, 1u, 100.0f, 16.0f, 10 * TT_MS);
    LNV_CHECK_EQ_U64(tt_.ui->popups.count, 0u);
    tt_do_(TT_UP, 1u, 100.0f, 16.0f, 10 * TT_MS);
    LNV_CHECK_EQ_U64(tt_.ui->popups.count, 1u);
    tt_tap_(100.0f, 16.0f);
    tt_frame_(TT_FRAME_60);
    LNV_CHECK_EQ_U64(tt_.ui->popups.count, 0u);
    lnv_node_destroy(tt_.ui, combo);

    /* Menu */
    LNV_CHECK_OK(lnv_node_create(tt_.ui, LNV_WIDGET_MENU, &menu));
    for (i = 0; i < 40; ++i) {
        LNV_CHECK_OK(lnv_node_create(tt_.ui, LNV_WIDGET_MENU_ITEM, &item));
        LNV_CHECK_OK(lnv_node_set_string(tt_.ui, item, LNV_PROP_TEXT, "Item"));
        LNV_CHECK_OK(lnv_node_append(tt_.ui, menu, item));
        tt_listen_(item, LNV_UI_EVENT_CLICK);
        if (i == 0) first = item;
    }
    pd.content = menu;
    pd.anchor = lnv_ui_root(tt_.ui);
    pd.flags = LNV_POPUP_LIGHT_DISMISS;
    LNV_CHECK_OK(lnv_ui_open_popup(tt_.ui, &pd));
    tt_frame_(TT_FRAME_60);
    tt_frame_(TT_FRAME_60);
    r = lnv_node_window_bounds(tt_.ui, menu);
    was = tt_top_(first);
    tt_.heard = 0u;
    tt_drag_(1u, lnv_vec2(r.x + 20.0f, 300.0f), lnv_vec2(r.x + 20.0f, 252.0f), 4, 10 * TT_MS);
    LNV_CHECK_NEAR(tt_top_(first), was - 40.0f, 0.01f);
    tt_do_(TT_UP, 1u, r.x + 20.0f, 252.0f, 200 * TT_MS);
    tt_drag_(1u, lnv_vec2(r.x + 20.0f, 100.0f), lnv_vec2(r.x + 20.0f, 198.0f), 4, 10 * TT_MS); /* 50 beyond the start */
    LNV_CHECK(tt_top_(first) > was + 20.0f);
    tt_do_(TT_UP, 1u, r.x + 20.0f, 198.0f, 200 * TT_MS);
    (void)tt_settle_();
    LNV_CHECK_NEAR(tt_top_(first), was, 0.0f);
    LNV_CHECK_EQ_U64(tt_.heard, 0u);
    LNV_CHECK_EQ_U64(tt_.ui->popups.count, 1u);
    tt_tap_(r.x + 20.0f, 200.0f);
    LNV_CHECK_EQ_U64(tt_.heard, 1u);
    lnv_ui_close_popup(tt_.ui, menu);
    lnv_node_destroy(tt_.ui, menu);
    tt_close_();
}

/* ==== Interruptions ========================================================================== */

static void test_touch_interruptions(void)
{
    LnvNode view, content, button;
    LnvEvent ev;
    int how;
    for (how = 0; how < 7; ++how) {
        LNV_REQUIRE(tt_open_(400.0f, 300.0f));
        view = tt_view_(lnv_ui_root(tt_.ui), 200.0f, 200.0f, 200.0f, 1000.0f, &content);
        button = tt_node_(LNV_WIDGET_BUTTON, content, 200.0f, 1000.0f);
        tt_listen_all_(button);
        tt_frame_(0);
        tt_do_(TT_DOWN, 1u, 100.0f, 50.0f, 10 * TT_MS);
        tt_do_(TT_MOVE, 1u, 100.0f, 158.0f, 10 * TT_MS); /* beyond the start */
        LNV_CHECK(tt_top_(content) > 40.0f);
        memset(&ev, 0, sizeof(ev));
        ev.timestamp_ns = tt_.t;
        switch (how) {
        case 0: tt_do_(LNV_EVENT_POINTER_CANCEL, 1u, 100.0f, 158.0f, 10 * TT_MS); break;
        case 1:
            ev.type = LNV_EVENT_WINDOW_FOCUS_LOST;
            LNV_CHECK_OK(lnv_ui_push_event(tt_.ui, &ev));
            break;
        case 2: lnv_ui_release_pointer(tt_.ui, 1u); break;
        case 3: LNV_CHECK_OK(lnv_node_set_bool(tt_.ui, view, LNV_PROP_ENABLED, false)); break;
        case 4: LNV_CHECK_OK(lnv_node_detach(tt_.ui, view)); break;
        case 5: lnv_node_destroy(tt_.ui, view); break;
        default: /* pressed again without having been lifted: a press like any other */
            tt_.heard = 0u;
            tt_do_(TT_DOWN, 1u, 100.0f, 100.0f, 200 * TT_MS);
            tt_do_(TT_UP, 1u, 100.0f, 100.0f, 10 * TT_MS);
            break;
        }
        tt_frame_(TT_FRAME_60);
        (void)tt_settle_();
        if (how < 4 || how == 6) {
            LNV_CHECK_NEAR(tt_top_(content), 0.0f, 0.0f);
            LNV_CHECK_NEAR(tt_at_(view).y, 0.0f, 0.0f);
        }
        if (how != 2) tt_do_(TT_MOVE, 1u, 100.0f, 60.0f, 10 * TT_MS);
        if (how < 4) LNV_CHECK_NEAR(tt_at_(view).y, 0.0f, 0.0f);
        tt_do_(TT_UP, 1u, 100.0f, 60.0f, 10 * TT_MS);
        LNV_CHECK(tt_settle_() < 20);
        LNV_CHECK_EQ_U64(tt_count_(LNV_UI_EVENT_CLICK), 0u);
        if (how == 4) lnv_node_destroy(tt_.ui, view);
        tt_close_();
    }
    /* While the press waits: nobody has heard of it, so there is nothing to take back. */
    for (how = 0; how < 3; ++how) {
        LNV_REQUIRE(tt_open_(400.0f, 300.0f));
        view = tt_view_(lnv_ui_root(tt_.ui), 200.0f, 200.0f, 200.0f, 1000.0f, &content);
        button = tt_node_(LNV_WIDGET_BUTTON, content, 200.0f, 1000.0f);
        tt_listen_all_(button);
        tt_frame_(0);
        tt_do_(TT_DOWN, 1u, 100.0f, 50.0f, 10 * TT_MS);
        if (how == 0) tt_do_(LNV_EVENT_POINTER_CANCEL, 1u, 100.0f, 50.0f, 10 * TT_MS);
        if (how == 0) LNV_CHECK((lnv_node_states(tt_.ui, button) & (LNV_STATE_PRESSED | LNV_STATE_HOVER)) == 0u);
        if (how == 1) {
            memset(&ev, 0, sizeof(ev));
            ev.type = LNV_EVENT_WINDOW_FOCUS_LOST;
            LNV_CHECK_OK(lnv_ui_push_event(tt_.ui, &ev));
            tt_frame_(TT_FRAME_60);
        }
        if (how == 2) { /* the row is made again under the finger: it is no click any more, but it can still scroll */
            lnv_node_destroy(tt_.ui, button);
            tt_frame_(TT_FRAME_60);
            tt_do_(TT_MOVE, 1u, 100.0f, 30.0f, 10 * TT_MS);
            LNV_CHECK_NEAR(tt_at_(view).y, 12.0f, 0.01f);
        }
        LNV_CHECK_EQ_U64(tt_.heard, 0u);
        tt_do_(TT_UP, 1u, 100.0f, 50.0f, 10 * TT_MS);
        LNV_CHECK_EQ_U64(tt_count_(LNV_UI_EVENT_CLICK), 0u);
        if (how < 2) LNV_CHECK((lnv_node_states(tt_.ui, button) & (LNV_STATE_PRESSED | LNV_STATE_HOVER)) == 0u);
        (void)tt_settle_();
        tt_close_();
    }
}

static void test_touch_many_fingers(void)
{
    LnvNode view, content, button;
    uint32_t i;
    LNV_REQUIRE(tt_open_(400.0f, 300.0f));
    view = tt_view_(lnv_ui_root(tt_.ui), 200.0f, 200.0f, 200.0f, 1000.0f, &content);
    button = tt_node_(LNV_WIDGET_BUTTON, content, 200.0f, 1000.0f);
    tt_listen_(button, LNV_UI_EVENT_CLICK);
    tt_frame_(0);
    for (i = 1u; i <= 20u; ++i) tt_do_(TT_DOWN, i, 10.0f * (float)(i % 15u) + 5.0f, 100.0f, TT_MS);
    for (i = 1u; i <= 20u; ++i) tt_do_(TT_MOVE, i, 10.0f * (float)(i % 15u) + 5.0f, 60.0f, TT_MS);
    LNV_CHECK_NEAR(tt_at_(view).y, 32.0f, 0.01f);
    for (i = 1u; i <= 20u; ++i) tt_do_(TT_UP, i, 10.0f * (float)(i % 15u) + 5.0f, 60.0f, 20 * TT_MS);
    (void)tt_settle_();
    for (i = 0u; i < LNV_UI_MAX_ACTIVE_POINTERS; ++i) LNV_CHECK(!tt_.ui->pointers[i].active);
    LNV_CHECK((lnv_node_states(tt_.ui, button) & LNV_STATE_PRESSED) == 0u);
    /* One more than we can keep in mind cannot wait for anything: it is told at once. */
    tt_listen_(lnv_ui_root(tt_.ui), LNV_UI_EVENT_POINTER_DOWN);
    for (i = 1u; i <= LNV_UI_MAX_ACTIVE_POINTERS; ++i) tt_do_(TT_DOWN, i, 300.0f, 100.0f, TT_MS);
    LNV_CHECK_EQ_U64(tt_count_(LNV_UI_EVENT_POINTER_DOWN), LNV_UI_MAX_ACTIVE_POINTERS);
    tt_do_(TT_DOWN, 99u, 100.0f, 100.0f, TT_MS);
    LNV_CHECK_EQ_U64(tt_count_(LNV_UI_EVENT_POINTER_DOWN), LNV_UI_MAX_ACTIVE_POINTERS + 1u);
    tt_close_();
}

/* A control that has captured the finger lets go of it when it hears that the press is over. That finger scrolls or pinches by
 * then, and goes on. */
static void tt_let_go_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LNV_UNUSED(user);
    if (ev->input != NULL) lnv_ui_release_pointer(ui, ev->input->u.pointer.pointer_id);
}

static void test_touch_controls_let_go(void)
{
    static const LnvWidgetClassId ids[] = {LNV_WIDGET_BUTTON,    LNV_WIDGET_SLIDER,    LNV_WIDGET_SPLIT_VIEW,
                                           LNV_WIDGET_TEXT_FIELD, LNV_WIDGET_TEXT_AREA, LNV_WIDGET_PANEL};
    uint32_t k;
    int i;
    for (k = 0u; k < sizeof(ids) / sizeof(ids[0]); ++k) {
        const bool own = ids[k] == LNV_WIDGET_PANEL; /* of the application */
        LnvNode view, content, n;
        /* It rests, so that the control has the press, and then it scrolls. */
        if (ids[k] != LNV_WIDGET_TEXT_FIELD && ids[k] != LNV_WIDGET_TEXT_AREA) { /* these select after a long press */
            LNV_REQUIRE(tt_open_(400.0f, 300.0f));
            view = tt_view_(lnv_ui_root(tt_.ui), 200.0f, 200.0f, 200.0f, 1000.0f, &content);
            n = tt_node_(ids[k], content, 200.0f, 180.0f);
            if (ids[k] == LNV_WIDGET_SPLIT_VIEW) {
                (void)tt_node_(LNV_WIDGET_PANEL, n, -1.0f, -1.0f);
                (void)tt_node_(LNV_WIDGET_PANEL, n, -1.0f, -1.0f);
            }
            if (own) {
                tt_listen_(n, LNV_UI_EVENT_POINTER_DOWN);
                LNV_CHECK_OK(lnv_node_on(tt_.ui, n, LNV_UI_EVENT_POINTER_CANCEL, 0u, tt_let_go_, NULL, NULL));
            }
            tt_frame_(0);
            tt_do_(TT_DOWN, 1u, 100.0f, 170.0f, 10 * TT_MS);
            tt_frame_(520 * TT_MS);
            for (i = 1; i <= 10; ++i) tt_do_(TT_MOVE, 1u, 100.0f, 170.0f - 10.0f * (float)i, 10 * TT_MS);
            LNV_CHECK_NEAR(tt_at_(view).y, 92.0f, 0.01f);
            tt_do_(TT_UP, 1u, 100.0f, 70.0f, 200 * TT_MS);
            (void)tt_settle_();
            tt_close_();
        }
        /* Two fingers on it, and something around it that is for pinching. */
        LNV_REQUIRE(tt_open_(400.0f, 300.0f));
        content = tt_node_(LNV_WIDGET_STACK, lnv_ui_root(tt_.ui), 400.0f, 300.0f);
        n = tt_node_(ids[k], content, 200.0f, 200.0f);
        tt_listen_(content, LNV_UI_EVENT_PINCH);
        if (own) {
            LNV_CHECK_OK(lnv_node_on(tt_.ui, n, LNV_UI_EVENT_POINTER_DOWN, 0u, tt_capture_, NULL, NULL));
            LNV_CHECK_OK(lnv_node_on(tt_.ui, n, LNV_UI_EVENT_POINTER_UP, 0u, tt_let_go_, NULL, NULL));
            LNV_CHECK_OK(lnv_node_on(tt_.ui, n, LNV_UI_EVENT_POINTER_CANCEL, 0u, tt_let_go_, NULL, NULL));
        }
        tt_frame_(0);
        tt_do_(TT_DOWN, 1u, 60.0f, 60.0f, 10 * TT_MS);
        tt_do_(TT_DOWN, 2u, 120.0f, 60.0f, 10 * TT_MS);
        for (i = 1; i <= 5; ++i) tt_do_(TT_MOVE, 2u, 120.0f + 6.0f * (float)i, 60.0f, 10 * TT_MS);
        tt_do_(TT_UP, 1u, 60.0f, 60.0f, 10 * TT_MS);
        tt_do_(TT_UP, 2u, 150.0f, 60.0f, 10 * TT_MS);
        LNV_CHECK_EQ_U64(tt_count_(LNV_UI_EVENT_PINCH), 6u); /* BEGIN, four times UPDATE, END */
        LNV_CHECK_EQ_U64(tt_last_(LNV_UI_EVENT_PINCH)->phase, LNV_GESTURE_END);
        LNV_CHECK_NEAR(tt_last_(LNV_UI_EVENT_PINCH)->total, 90.0f / 66.0f, 0.001f);
        (void)tt_settle_();
        tt_close_();
    }
}

/* A function scrolls while a finger has the content, and goes on when that is lifted. */
static void test_touch_lifted_while_others_scroll(void)
{
    LnvNode view, content;
    int turn;
    for (turn = 0; turn < 2; ++turn) {
        LNV_REQUIRE(tt_open_(400.0f, 300.0f));
        view = tt_view_(lnv_ui_root(tt_.ui), 200.0f, 200.0f, 200.0f, 2000.0f, &content);
        tt_frame_(0);
        tt_drag_(1u, lnv_vec2(100.0f, 190.0f), lnv_vec2(100.0f, 40.0f), 3, 10 * TT_MS);
        if (turn == 1) { /* it stops a glide */
            tt_do_(TT_UP, 1u, 100.0f, 40.0f, 10 * TT_MS);
            tt_frame_(TT_FRAME_60);
            tt_do_(TT_DOWN, 1u, 100.0f, 40.0f, 10 * TT_MS);
        }
        LNV_CHECK_OK(lnv_scroll_view_scroll_to(tt_.ui, view, lnv_vec2(0.0f, 1000.0f), true));
        tt_frame_(TT_FRAME_60);
        tt_frame_(TT_FRAME_60);
        LNV_CHECK(tt_at_(view).y > 200.0f && tt_at_(view).y < 900.0f);
        tt_do_(TT_UP, 1u, 100.0f, 40.0f, 10 * TT_MS);
        (void)tt_settle_();
        LNV_CHECK_NEAR(tt_at_(view).y, 1000.0f, 0.01f);
        tt_close_();
    }
}

static LnvNode tt_goes_;

static void tt_leave_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LNV_UNUSED(ev);
    if (*(const bool *)user) {
        LNV_CHECK_OK(lnv_node_detach(ui, tt_goes_));
    } else {
        lnv_node_destroy(ui, tt_goes_);
    }
}

/* A finger stops content on its way back from beyond its end, and is lost before it can let go of it. */
static void test_touch_stopped_beyond_the_end(void)
{
    LnvNode view, content;
    uint32_t i;
    int turn;
    for (turn = 0; turn < 4; ++turn) { /* 3: the slider stays, and has the finger */
        const bool detach = turn == 1;
        LNV_REQUIRE(tt_open_(400.0f, 300.0f));
        view = tt_view_(lnv_ui_root(tt_.ui), 200.0f, 200.0f, 200.0f, 1000.0f, &content);
        tt_goes_ = tt_node_(LNV_WIDGET_SLIDER, content, 200.0f, 150.0f);
        if (turn < 2) {
            LNV_CHECK_OK(lnv_node_on(tt_.ui, lnv_ui_root(tt_.ui), LNV_UI_EVENT_POINTER_DOWN, LNV_HANDLER_HANDLED_TOO, tt_leave_,
                                     (void *)(uintptr_t)&detach, NULL));
        }
        tt_frame_(0);
        if (turn == 2) { /* all but one place for a finger */
            for (i = 2u; i <= LNV_UI_MAX_ACTIVE_POINTERS; ++i) tt_do_(TT_DOWN, i, 300.0f, 100.0f, TT_MS);
        }
        tt_drag_(1u, lnv_vec2(100.0f, 50.0f), lnv_vec2(100.0f, 180.0f), 5, 10 * TT_MS);
        tt_do_(TT_UP, 1u, 100.0f, 180.0f, 0);
        if (turn == 2) tt_do_(TT_DOWN, 98u, 300.0f, 100.0f, TT_MS);
        else tt_frame_(TT_FRAME_60);
        LNV_CHECK(lnv_uiscroll_over_(tt_.ui, view).y < -20.0f);
        tt_do_(TT_DOWN, 1u, 100.0f, 90.0f, 10 * TT_MS);
        for (i = 1u; i <= 4u; ++i) tt_do_(TT_MOVE, 1u, 100.0f + 10.0f * (float)i, 90.0f, 10 * TT_MS); /* along the slider */
        if (turn == 3) { /* it does not wait for the finger to be lifted */
            (void)tt_settle_();
            LNV_CHECK_NEAR(lnv_uiscroll_over_(tt_.ui, view).y, 0.0f, 0.0f);
        }
        tt_do_(TT_UP, 1u, 140.0f, 90.0f, 10 * TT_MS);
        if (turn < 2) LNV_CHECK(detach == lnv_node_is_valid(tt_.ui, tt_goes_));
        if (turn == 2) {
            for (i = 2u; i <= LNV_UI_MAX_ACTIVE_POINTERS; ++i) tt_do_(TT_UP, i, 300.0f, 100.0f, TT_MS);
            tt_do_(TT_UP, 98u, 300.0f, 100.0f, TT_MS);
        }
        (void)tt_settle_();
        LNV_CHECK_NEAR(lnv_uiscroll_over_(tt_.ui, view).y, 0.0f, 0.0f);
        if (detach) lnv_node_destroy(tt_.ui, tt_goes_);
        tt_close_();
    }
}

static void test_touch_no_memory_when_steady(void)
{
    LnvNode view, content, photo;
    uint32_t calls;
    int turn, i;
    LNV_REQUIRE(tt_open_(400.0f, 400.0f));
    view = tt_view_(lnv_ui_root(tt_.ui), 300.0f, 300.0f, 300.0f, 100000.0f, &content);
    photo = tt_node_(LNV_WIDGET_PANEL, content, 300.0f, 100000.0f);
    LNV_CHECK_OK(lnv_node_on(tt_.ui, photo, LNV_UI_EVENT_ROTATE, 0u, tt_hear_, NULL, NULL));
    tt_frame_(0);
    calls = 0u;
    for (turn = 0; turn < 6; ++turn) {
        if (turn == 3) calls = tt_.mem.calls;
        tt_drag_(1u, lnv_vec2(100.0f, 290.0f), lnv_vec2(100.0f, 50.0f), 8, 10 * TT_MS);
        tt_do_(TT_UP, 1u, 100.0f, 50.0f, 0);
        for (i = 0; i < 30; ++i) tt_frame_(TT_FRAME_60);
        tt_do_(TT_DOWN, 1u, 100.0f, 100.0f, TT_MS);
        tt_do_(TT_DOWN, 2u, 200.0f, 100.0f, TT_MS);
        for (i = 0; i < 10; ++i) tt_do_(TT_MOVE, 2u, 200.0f, 100.0f + 10.0f * (float)i, TT_MS);
        tt_do_(TT_UP, 2u, 200.0f, 200.0f, TT_MS);
        tt_do_(TT_UP, 1u, 100.0f, 100.0f, TT_MS);
        (void)tt_settle_();
        tt_.heard = 0u;
    }
    LNV_CHECK_EQ_U64(tt_.mem.calls, calls);
    LNV_CHECK(tt_at_(view).y > 1000.0f);
    tt_close_();
}

/* A pen does what it did: it rests, and that is a long press; it moves, and nothing scrolls. */
static void test_touch_pen_is_no_finger(void)
{
    LnvNode view, content, button;
    LnvEvent ev;
    LNV_REQUIRE(tt_open_(400.0f, 300.0f));
    view = tt_view_(lnv_ui_root(tt_.ui), 200.0f, 200.0f, 200.0f, 1000.0f, &content);
    button = tt_node_(LNV_WIDGET_BUTTON, content, 200.0f, 1000.0f);
    tt_listen_(button, LNV_UI_EVENT_LONG_PRESS);
    tt_listen_(lnv_ui_root(tt_.ui), LNV_UI_EVENT_POINTER_DOWN);
    tt_frame_(0);
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_POINTER_DOWN;
    ev.timestamp_ns = tt_.t;
    ev.u.pointer.pointer_type = LNV_POINTER_PEN;
    ev.u.pointer.pointer_id = 9u;
    ev.u.pointer.button = LNV_BUTTON_LEFT;
    ev.u.pointer.clicks = 1u;
    ev.u.pointer.mods = tt_.mods;
    ev.u.pointer.x = ev.u.pointer.y = 150.0f;
    LNV_CHECK_OK(lnv_ui_push_event(tt_.ui, &ev));
    tt_frame_(TT_FRAME_60);
    LNV_CHECK_EQ_U64(tt_count_(LNV_UI_EVENT_POINTER_DOWN), 1u);
    tt_frame_(500 * TT_MS);
    LNV_CHECK_EQ_U64(tt_count_(LNV_UI_EVENT_LONG_PRESS), 1u);
    ev.type = LNV_EVENT_POINTER_MOVE;
    ev.u.pointer.y = 50.0f;
    LNV_CHECK_OK(lnv_ui_push_event(tt_.ui, &ev));
    tt_frame_(TT_FRAME_60);
    LNV_CHECK_NEAR(tt_at_(view).y, 0.0f, 0.0f);
    ev.type = LNV_EVENT_POINTER_UP;
    LNV_CHECK_OK(lnv_ui_push_event(tt_.ui, &ev));
    tt_frame_(TT_FRAME_60);
    LNV_CHECK_NEAR(tt_at_(view).y, 0.0f, 0.0f);
    tt_close_();
}

/* The bar at the edge still belongs to itself, also when the content glides below it. */
static void test_touch_scroll_bar(void)
{
    LnvNode view;
    float at;
    LNV_REQUIRE(tt_open_(400.0f, 300.0f));
    view = tt_view_(lnv_ui_root(tt_.ui), 200.0f, 200.0f, 180.0f, 1000.0f, NULL);
    tt_frame_(0);
    tt_drag_(1u, lnv_vec2(196.0f, 20.0f), lnv_vec2(196.0f, 60.0f), 2, 10 * TT_MS);
    LNV_CHECK_NEAR(tt_at_(view).y, 200.0f, 1.0f); /* 40 of a track of 200, for 1000 */
    tt_do_(TT_UP, 1u, 196.0f, 60.0f, 0);
    LNV_CHECK_EQ_INT(tt_settle_(), 0);
    tt_drag_(1u, lnv_vec2(100.0f, 190.0f), lnv_vec2(100.0f, 150.0f), 4, 10 * TT_MS);
    tt_do_(TT_UP, 1u, 100.0f, 150.0f, 0);
    tt_frame_(TT_FRAME_60);
    LNV_CHECK(tt_at_(view).y > 240.0f);
    tt_do_(TT_DOWN, 1u, 196.0f, 65.0f, 10 * TT_MS); /* the thumb, while it glides */
    at = tt_at_(view).y;
    LNV_CHECK_EQ_INT(tt_settle_(), 0);
    LNV_CHECK_NEAR(tt_at_(view).y, at, 0.0f);
    tt_do_(TT_UP, 1u, 196.0f, 65.0f, 10 * TT_MS);
    tt_close_();
}

/* The tabs of a TabView and the splitters of a DockSpace are thin; what is in them is not touched instead. */
static void test_touch_tabs_and_docks(void)
{
    LnvNode page, tabs, body[2], dock, panel[2];
    LnvSemanticId ids[8];
    LnvSemanticInfo info;
    LnvValue v;
    LnvRect r;
    float was;
    uint32_t i, n;
    LNV_REQUIRE(tt_open_(600.0f, 700.0f));
    page = tt_node_(LNV_WIDGET_STACK, lnv_ui_root(tt_.ui), 600.0f, 700.0f);
    tabs = tt_node_(LNV_WIDGET_TAB_VIEW, page, 300.0f, 200.0f);
    LNV_CHECK_OK(lnv_node_set(tt_.ui, tabs, LNV_PROP_MARGIN,
                              &(LnvValue){.type = LNV_VALUE_THICKNESS, .u.thickness = {0.0f, 50.0f, 0.0f, 0.0f}}));
    for (i = 0u; i < 2u; ++i) {
        body[i] = tt_node_(LNV_WIDGET_PANEL, tabs, -1.0f, -1.0f);
        LNV_CHECK_OK(lnv_node_set_string(tt_.ui, body[i], LNV_PROP_TAB_VIEW_TITLE, i == 0u ? "One" : "Two"));
    }
    dock = tt_node_(LNV_WIDGET_DOCK_SPACE, page, 600.0f, 300.0f);
    LNV_CHECK_OK(lnv_node_set(tt_.ui, dock, LNV_PROP_MARGIN,
                              &(LnvValue){.type = LNV_VALUE_THICKNESS, .u.thickness = {0.0f, 350.0f, 0.0f, 0.0f}}));
    for (i = 0u; i < 2u; ++i) {
        LnvDockPanelDesc d = lnv_dock_panel_desc_default();
        LNV_CHECK_OK(lnv_node_create(tt_.ui, LNV_WIDGET_PANEL, &panel[i]));
        d.panel_id = i == 0u ? "a" : "b";
        d.content = panel[i];
        LNV_CHECK_OK(lnv_dock_space_add_panel(tt_.ui, dock, &d, i == 0u ? NULL : "a", i == 0u ? LNV_DOCK_DROP_CENTER : LNV_DOCK_DROP_LEFT, 0.5f));
    }
    tt_frame_(0);
    tt_frame_(TT_FRAME_60);
    /* Above the second tab, outside of the TabView: the bar is lower than 48. */
    n = lnv_ui_semantic_children_ex(tt_.ui, lnv_semantic_id_node(tabs), ids, 8u);
    memset(&info, 0, sizeof(info));
    for (i = 0u; i < n && i < 8u; ++i) {
        info.size = (uint32_t)sizeof(info);
        LNV_CHECK_OK(lnv_ui_semantic_info(tt_.ui, ids[i], &info));
        if (info.base.name != NULL && strcmp(info.base.name, "Two") == 0) break;
    }
    LNV_REQUIRE(i < n && info.bounds_dip.h < 47.0f && info.bounds_dip.w > 0.0f);
    r = info.bounds_dip;
    tt_tap_(r.x + r.w * 0.5f, 50.0f - (48.0f - r.h) * 0.5f + 1.0f);
    LNV_CHECK_OK(lnv_node_get(tt_.ui, tabs, LNV_PROP_SELECTED_INDEX, &v));
    LNV_CHECK_EQ_INT(v.u.i, 1);
    /* Panel b is at the left. */
    r = lnv_node_window_bounds(tt_.ui, panel[1]);
    was = r.w;
    LNV_REQUIRE(r.w > 100.0f && r.w < 400.0f);
    tt_do_(TT_DOWN, 1u, r.x + r.w - 15.0f, 500.0f, 10 * TT_MS);
    tt_do_(TT_MOVE, 1u, r.x + r.w - 65.0f, 520.0f, 10 * TT_MS);
    tt_do_(TT_UP, 1u, r.x + r.w - 65.0f, 520.0f, 10 * TT_MS);
    tt_frame_(TT_FRAME_60);
    LNV_CHECK_NEAR(lnv_node_window_bounds(tt_.ui, panel[1]).w, was - 50.0f, 4.0f);
    r = lnv_node_window_bounds(tt_.ui, panel[1]); /* in the middle of it there is nothing to drag */
    tt_do_(TT_DOWN, 1u, r.x + r.w * 0.5f, 500.0f, 10 * TT_MS);
    tt_do_(TT_MOVE, 1u, r.x + r.w * 0.5f + 40.0f, 500.0f, 10 * TT_MS);
    tt_do_(TT_UP, 1u, r.x + r.w * 0.5f + 40.0f, 500.0f, 10 * TT_MS);
    tt_frame_(TT_FRAME_60);
    LNV_CHECK_NEAR(lnv_node_window_bounds(tt_.ui, panel[1]).w, r.w, 0.0f);
    tt_close_();
}

/* A window of its own: the finger is there, and so is what is near it. */
static void test_touch_second_viewport(void)
{
    LnvUiViewportMetrics m;
    LnvViewportId viewport = 0u;
    LnvNode tool, button, below;
    LnvEvent ev;
    int i;
    LNV_REQUIRE(tt_open_(600.0f, 400.0f));
    below = tt_small_(LNV_WIDGET_BUTTON, tt_node_(LNV_WIDGET_STACK, lnv_ui_root(tt_.ui), 600.0f, 400.0f), 50.0f, 50.0f, 60.0f, 60.0f);
    LNV_REQUIRE(lnv_node_create(tt_.ui, LNV_WIDGET_STACK, &tool) == LNV_OK);
    button = tt_small_(LNV_WIDGET_BUTTON, tool, 50.0f, 50.0f, 20.0f, 20.0f);
    m = lnv_ui_viewport_metrics_default();
    m.width = 200.0f;
    m.height = 150.0f;
    m.content_scale = 1.0f;
    LNV_REQUIRE(lnv_ui_viewport_create_(tt_.ui, tool, "Tool", lnv_rect(0.0f, 0.0f, 200.0f, 150.0f), &m, &viewport) == LNV_OK);
    tt_frame_(0);
    for (i = 0; i < 2; ++i) {
        memset(&ev, 0, sizeof(ev));
        ev.type = i == 0 ? TT_DOWN : TT_UP;
        ev.timestamp_ns = tt_.t;
        ev.u.pointer.pointer_type = LNV_POINTER_TOUCH;
        ev.u.pointer.pointer_id = 1u;
        ev.u.pointer.button = LNV_BUTTON_LEFT;
        ev.u.pointer.clicks = 1u;
        ev.u.pointer.mods = tt_.mods;
        ev.u.pointer.x = 40.0f;
        ev.u.pointer.y = 60.0f;
        LNV_CHECK_OK(lnv_ui_push_event_viewport(tt_.ui, viewport, &ev));
        tt_frame_(TT_FRAME_60);
    }
    LNV_CHECK_EQ_U64(tt_.heard, 1u);
    LNV_CHECK_EQ_U64(tt_.log[0].node, button.id);
    LNV_UNUSED(below);
    LNV_CHECK_OK(lnv_ui_viewport_destroy_(tt_.ui, viewport, false));
    tt_close_();
}

/* Dragging a file: the second finger does not touch the drag, and it cannot scroll with it. */
static void tt_start_drag_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LnvUiDragDesc desc = lnv_ui_drag_desc_default();
    LNV_UNUSED(user);
    desc.text = "text";
    LNV_CHECK_OK(lnv_ui_start_drag(ui, ev->current, &desc));
    ev->handled = true;
}

static void test_touch_drag_and_drop(void)
{
    LnvNode view, content, item;
    LNV_REQUIRE(tt_open_(400.0f, 300.0f));
    LNV_CHECK_OK(lnv_ui_enable_drag_drop(tt_.ui, NULL));
    view = tt_view_(lnv_ui_root(tt_.ui), 200.0f, 200.0f, 200.0f, 1000.0f, &content);
    item = tt_node_(LNV_WIDGET_PANEL, content, 200.0f, 1000.0f);
    LNV_CHECK_OK(lnv_node_on(tt_.ui, item, LNV_UI_EVENT_DRAG_PREPARE, 0u, tt_start_drag_, NULL, NULL));
    tt_listen_(item, LNV_UI_EVENT_DRAG_FINISH);
    tt_frame_(0);
    /* It moves before it has rested: that scrolls. */
    tt_drag_(1u, lnv_vec2(100.0f, 150.0f), lnv_vec2(100.0f, 122.0f), 2, 10 * TT_MS);
    LNV_CHECK_NEAR(tt_at_(view).y, 20.0f, 0.01f);
    LNV_CHECK(!tt_.ui->drag->has_pointer);
    tt_do_(TT_UP, 1u, 100.0f, 122.0f, 200 * TT_MS);
    /* It rests first: that drags. */
    tt_do_(TT_DOWN, 1u, 100.0f, 150.0f, 10 * TT_MS);
    tt_frame_(500 * TT_MS);
    LNV_CHECK(tt_.ui->drag->has_pointer);
    tt_do_(TT_MOVE, 1u, 100.0f, 110.0f, 10 * TT_MS);
    tt_do_(TT_DOWN, 2u, 50.0f, 150.0f, 10 * TT_MS);
    LNV_CHECK(tt_.ui->drag->has_pointer);
    tt_do_(TT_UP, 2u, 50.0f, 150.0f, 10 * TT_MS);
    LNV_CHECK(tt_.ui->drag->has_pointer);
    LNV_CHECK_NEAR(tt_at_(view).y, 20.0f, 0.01f);
    LNV_CHECK_EQ_U64(tt_count_(LNV_UI_EVENT_DRAG_FINISH), 0u);
    tt_do_(TT_UP, 1u, 100.0f, 110.0f, 10 * TT_MS);
    LNV_CHECK_EQ_U64(tt_count_(LNV_UI_EVENT_DRAG_FINISH), 1u);
    (void)tt_settle_();
    tt_close_();
}

/* One finger scrolls when another one lifts something: from then on only the drag moves anything. */
static void test_touch_drag_ends_other_pans(void)
{
    LnvNode page, view, item;
    LNV_REQUIRE(tt_open_(400.0f, 300.0f));
    LNV_CHECK_OK(lnv_ui_enable_drag_drop(tt_.ui, NULL));
    page = tt_node_(LNV_WIDGET_STACK, lnv_ui_root(tt_.ui), 400.0f, 300.0f);
    view = tt_view_(page, 200.0f, 200.0f, 200.0f, 1000.0f, NULL);
    item = tt_small_(LNV_WIDGET_PANEL, page, 250.0f, 50.0f, 100.0f, 100.0f);
    LNV_CHECK_OK(lnv_node_on(tt_.ui, item, LNV_UI_EVENT_DRAG_PREPARE, 0u, tt_start_drag_, NULL, NULL));
    tt_frame_(0);
    tt_drag_(1u, lnv_vec2(100.0f, 100.0f), lnv_vec2(100.0f, 158.0f), 2, 10 * TT_MS); /* 50 beyond the start */
    LNV_CHECK(lnv_uiscroll_over_(tt_.ui, view).y < -20.0f);
    tt_do_(TT_DOWN, 2u, 300.0f, 100.0f, 10 * TT_MS);
    tt_frame_(500 * TT_MS);
    LNV_REQUIRE(tt_.ui->drag->has_pointer);
    tt_do_(TT_MOVE, 1u, 100.0f, 40.0f, 10 * TT_MS); /* that would have scrolled by 60 */
    (void)tt_settle_();
    LNV_CHECK_NEAR(tt_at_(view).y, 0.0f, 0.0f);
    LNV_CHECK_NEAR(lnv_uiscroll_over_(tt_.ui, view).y, 0.0f, 0.0f); /* and it has gone back */
    tt_do_(TT_UP, 2u, 300.0f, 100.0f, 10 * TT_MS);
    tt_do_(TT_MOVE, 1u, 100.0f, 20.0f, 10 * TT_MS); /* nor does it go on after that */
    tt_do_(TT_UP, 1u, 100.0f, 20.0f, 10 * TT_MS);
    (void)tt_settle_();
    LNV_CHECK_NEAR(tt_at_(view).y, 0.0f, 0.0f);
    tt_drag_(1u, lnv_vec2(100.0f, 150.0f), lnv_vec2(100.0f, 122.0f), 2, 10 * TT_MS);
    LNV_CHECK_NEAR(tt_at_(view).y, 20.0f, 0.01f);
    tt_close_();
}

/* canReorder: a finger that rests lifts a row. One that moves before that scrolls, and so does one that has stopped a glide. */
static void test_touch_reorder_rows(void)
{
    static LnvTreeModelVtbl vtbl;
    static LnvTreeModel model;
    LnvTreeViewDelegate del = lnv_tree_view_delegate_default();
    LnvNode tree;
    float at, last;
    int i;
    LNV_REQUIRE(tt_open_(400.0f, 400.0f));
    LNV_CHECK_OK(lnv_ui_enable_drag_drop(tt_.ui, NULL));
    vtbl.size = (uint32_t)sizeof(vtbl);
    vtbl.child_count = tt_tree_child_count_;
    vtbl.child_id = tt_tree_child_id_;
    vtbl.has_children = tt_tree_has_children_;
    model.vtbl = &vtbl;
    del.create_item = tt_row_create_;
    del.bind_item = tt_tree_bind_;
    tree = tt_node_(LNV_WIDGET_TREE_VIEW, lnv_ui_root(tt_.ui), 300.0f, 300.0f);
    LNV_CHECK_OK(lnv_tree_view_set_delegate(tt_.ui, tree, &del));
    LNV_CHECK_OK(lnv_tree_view_set_model(tt_.ui, tree, &model));
    LNV_CHECK_OK(lnv_node_set_bool(tt_.ui, tree, LNV_PROP_CAN_REORDER, true));
    tt_listen_(tree, LNV_UI_EVENT_DROP);
    tt_frame_(0);
    tt_frame_(TT_FRAME_60);

    tt_drag_(1u, lnv_vec2(150.0f, 200.0f), lnv_vec2(150.0f, 172.0f), 2, 10 * TT_MS);
    LNV_CHECK_NEAR(tt_at_(tree).y, 20.0f, 0.01f);
    tt_frame_(600 * TT_MS); /* resting now does not lift anything */
    LNV_CHECK(!tt_.ui->drag->has_pointer);
    tt_do_(TT_UP, 1u, 150.0f, 172.0f, 10 * TT_MS);
    (void)tt_settle_();

    tt_drag_(1u, lnv_vec2(150.0f, 280.0f), lnv_vec2(150.0f, 200.0f), 4, 10 * TT_MS);
    tt_do_(TT_UP, 1u, 150.0f, 200.0f, 0);
    tt_frame_(TT_FRAME_60);
    tt_frame_(TT_FRAME_60);
    LNV_CHECK(lnv_uiscroll_glides_(tt_.ui, tree));
    tt_do_(TT_DOWN, 1u, 150.0f, 200.0f, TT_MS);
    at = tt_at_(tree).y;
    tt_frame_(600 * TT_MS);
    LNV_CHECK(!tt_.ui->drag->has_pointer);
    LNV_CHECK_NEAR(tt_at_(tree).y, at, 0.0f);
    tt_do_(TT_UP, 1u, 150.0f, 200.0f, 10 * TT_MS);
    (void)tt_settle_();

    LNV_CHECK_OK(lnv_node_set(tt_.ui, tree, LNV_PROP_SCROLL_OFFSET,
                              &(LnvValue){.type = LNV_VALUE_POINT, .u.vec2 = {0.0f, 2300.0f}}));
    tt_frame_(TT_FRAME_60);
    tt_do_(TT_DOWN, 1u, 150.0f, 150.0f, 10 * TT_MS);
    tt_frame_(500 * TT_MS);
    LNV_REQUIRE(tt_.ui->drag->has_pointer);
    LNV_CHECK_EQ_U64(tt_.ui->drag->rows_of.id, tree.id);
    LNV_CHECK_NEAR(tt_at_(tree).y, 2300.0f, 0.0f);
    /* At the lower edge it scrolls, up to the end and not beyond that. */
    tt_do_(TT_MOVE, 1u, 150.0f, 296.0f, 10 * TT_MS);
    last = tt_at_(tree).y;
    for (i = 0; i < 1200; ++i) {
        tt_frame_(TT_FRAME_60);
        at = tt_at_(tree).y;
        LNV_CHECK(at >= last);
        LNV_CHECK_NEAR(lnv_uiscroll_over_(tt_.ui, tree).y, 0.0f, 0.0f);
        last = at;
    }
    LNV_CHECK(last > 2400.0f && last < 2700.0f); /* 100 rows of 28 */
    LNV_CHECK_EQ_INT(tt_settle_(), 0);
    tt_do_(TT_MOVE, 1u, 150.0f, 150.0f, 10 * TT_MS);
    LNV_CHECK_EQ_U64(tt_.heard, 0u);
    tt_do_(TT_UP, 1u, 150.0f, 150.0f, 10 * TT_MS);
    LNV_CHECK_EQ_U64(tt_count_(LNV_UI_EVENT_DROP), 1u);
    (void)tt_settle_();
    LNV_CHECK_NEAR(tt_at_(tree).y, last, 0.0f);
    LNV_CHECK_OK(lnv_tree_view_set_model(tt_.ui, tree, NULL));
    tt_close_();
}

/* The same for tabs, on a page that scrolls. */
static void test_touch_reorder_tabs(void)
{
    LnvNode view, content, tabs;
    LnvRect r, closing;
    LnvValue v;
    int turn;
    uint32_t i;
    LNV_REQUIRE(tt_open_(400.0f, 300.0f));
    LNV_CHECK_OK(lnv_ui_enable_drag_drop(tt_.ui, NULL));
    view = tt_view_(lnv_ui_root(tt_.ui), 400.0f, 300.0f, 400.0f, 1000.0f, &content);
    tabs = tt_node_(LNV_WIDGET_TAB_VIEW, content, 360.0f, 200.0f); /* all four fit: bar does not scroll */
    for (i = 0u; i < 4u; ++i) {
        LnvNode page = tt_node_(LNV_WIDGET_PANEL, tabs, -1.0f, -1.0f);
        LNV_CHECK_OK(lnv_node_set_string(tt_.ui, page, LNV_PROP_TAB_VIEW_TITLE, "Page"));
        LNV_CHECK_OK(lnv_node_set_bool(tt_.ui, page, LNV_PROP_TAB_VIEW_CLOSABLE, true));
    }
    LNV_CHECK_OK(lnv_node_set_bool(tt_.ui, tabs, LNV_PROP_CAN_REORDER, true));
    tt_listen_(tabs, LNV_UI_EVENT_TAB_CHANGE);
    tt_listen_(tabs, LNV_UI_EVENT_TAB_CLOSE_REQUESTED);
    tt_listen_(tabs, LNV_UI_EVENT_DROP);
    tt_frame_(0);
    tt_frame_(TT_FRAME_60);
    LNV_REQUIRE(lnv_wtab_tab_rects_for_test_(tt_.ui, tabs, 2u, NULL, &closing) && closing.w > 0.0f);

    for (turn = 0; turn < 2; ++turn) { /* the second time the TabView is told of the press at once */
        float was = tt_at_(view).y;
        const LnvVec2 at = lnv_vec2(closing.x + closing.w * 0.5f, closing.y + closing.h * 0.5f - was);
        if (turn == 1) {
            tt_listen_(tabs, LNV_UI_EVENT_POINTER_DOWN);
            tt_listen_(tabs, LNV_UI_EVENT_POINTER_CANCEL);
        }
        tt_.heard = 0u;
        tt_drag_(1u, at, lnv_vec2(at.x, at.y - 13.0f), 2, 10 * TT_MS);
        LNV_CHECK_NEAR(tt_at_(view).y, was + 5.0f, 0.01f);
        tt_do_(TT_UP, 1u, at.x, at.y - 13.0f, 200 * TT_MS);
        (void)tt_settle_();
        LNV_CHECK_EQ_U64(tt_count_(LNV_UI_EVENT_TAB_CLOSE_REQUESTED), 0u);
        LNV_CHECK_EQ_U64(tt_count_(LNV_UI_EVENT_POINTER_CANCEL), (uint32_t)turn);
        LNV_CHECK_EQ_U64(tt_count_(LNV_UI_EVENT_DROP), 0u);
        LNV_CHECK_OK(lnv_node_get(tt_.ui, tabs, LNV_PROP_SELECTED_INDEX, &v));
        LNV_CHECK_EQ_INT(v.u.i, 0);
    }
    tt_close_();

    LNV_REQUIRE(tt_open_(400.0f, 300.0f));
    LNV_CHECK_OK(lnv_ui_enable_drag_drop(tt_.ui, NULL));
    view = tt_view_(lnv_ui_root(tt_.ui), 400.0f, 300.0f, 400.0f, 1000.0f, &content);
    tabs = tt_node_(LNV_WIDGET_TAB_VIEW, content, 150.0f, 200.0f); /* there is no room for all of them */
    for (i = 0u; i < 12u; ++i) {
        LnvNode page = tt_node_(LNV_WIDGET_PANEL, tabs, -1.0f, -1.0f);
        LNV_CHECK_OK(lnv_node_set_string(tt_.ui, page, LNV_PROP_TAB_VIEW_TITLE, "Page"));
    }
    LNV_CHECK_OK(lnv_node_set_bool(tt_.ui, tabs, LNV_PROP_CAN_REORDER, true));
    tt_listen_(tabs, LNV_UI_EVENT_DROP);
    tt_listen_(tabs, LNV_UI_EVENT_TAB_CHANGE);
    tt_frame_(0);
    tt_frame_(TT_FRAME_60);
    LNV_REQUIRE(lnv_wtab_drawn_rect_for_test_(tt_.ui, tabs, 1u, &r));
    /* To the side, before it has rested: neither the page nor the bar goes there, and the tab stays where it is. */
    tt_drag_(1u, lnv_vec2(r.x + r.w * 0.5f, r.y + 10.0f), lnv_vec2(r.x + r.w * 0.5f + 40.0f, r.y + 10.0f), 2, 10 * TT_MS);
    LNV_CHECK(!tt_.ui->drag->has_pointer);
    tt_do_(TT_UP, 1u, r.x + r.w * 0.5f + 40.0f, r.y + 10.0f, 10 * TT_MS);
    LNV_CHECK_EQ_U64(tt_count_(LNV_UI_EVENT_DROP), 0u);
    LNV_REQUIRE(lnv_wtab_drawn_rect_for_test_(tt_.ui, tabs, 1u, &r));
    tt_.heard = 0u;
    tt_do_(TT_DOWN, 1u, r.x + r.w * 0.5f, r.y + 10.0f, 10 * TT_MS);
    tt_frame_(500 * TT_MS);
    LNV_REQUIRE(tt_.ui->drag->has_pointer);
    LNV_CHECK_EQ_U64(tt_.ui->drag->rows_of.id, tabs.id);
    /* At the end of the bar that scrolls, and the page does not. */
    tt_do_(TT_MOVE, 1u, 148.0f, r.y + 10.0f, 10 * TT_MS);
    for (i = 0u; i < 600u; ++i) tt_frame_(TT_FRAME_60);
    LNV_REQUIRE(lnv_wtab_drawn_rect_for_test_(tt_.ui, tabs, 11u, &closing));
    LNV_CHECK(closing.x + closing.w <= 151.0f); /* the last one has come into view */
    LNV_CHECK_NEAR(tt_at_(view).y, 0.0f, 0.0f);
    LNV_CHECK_EQ_INT(tt_settle_(), 0);
    tt_do_(TT_UP, 1u, 148.0f, r.y + 10.0f, 10 * TT_MS);
    LNV_CHECK_EQ_U64(tt_count_(LNV_UI_EVENT_DROP), 1u);
    (void)tt_settle_();
    LNV_CHECK_NEAR(tt_at_(view).y, 0.0f, 0.0f);
    tt_close_();
}

/* The keyboard is open, and the user looks at another part of the form: the field below it may stay there. */
static void test_touch_with_the_keyboard_open(void)
{
    LnvUiSafeInsets in = lnv_ui_safe_insets_default();
    LnvNode view, content, first, second;
    float at;
    LNV_REQUIRE(tt_open_(300.0f, 600.0f));
    view = tt_view_(lnv_ui_root(tt_.ui), 300.0f, 600.0f, 300.0f, 2000.0f, &content);
    (void)tt_node_(LNV_WIDGET_PANEL, content, 300.0f, 500.0f);
    first = tt_node_(LNV_WIDGET_TEXT_FIELD, content, 300.0f, 40.0f);
    second = tt_node_(LNV_WIDGET_TEXT_FIELD, content, 300.0f, 40.0f);
    tt_frame_(0);
    LNV_CHECK_OK(lnv_node_focus(tt_.ui, first, LNV_FOCUS_POINTER));
    in.ime.bottom = 300.0f;
    in.ime_visible = true;
    LNV_CHECK_OK(lnv_ui_set_safe_insets(tt_.ui, &in));
    tt_frame_(TT_FRAME_60);
    tt_frame_(TT_FRAME_60);
    at = tt_at_(view).y;
    LNV_CHECK(at > 200.0f);
    tt_drag_(1u, lnv_vec2(100.0f, 50.0f), lnv_vec2(100.0f, 178.0f), 4, 10 * TT_MS);
    LNV_CHECK_NEAR(tt_at_(view).y, at - 120.0f, 0.5f);
    tt_do_(TT_UP, 1u, 100.0f, 178.0f, 200 * TT_MS);
    tt_frame_(TT_FRAME_60);
    LNV_CHECK_NEAR(tt_at_(view).y, at - 120.0f, 0.5f);
    /* Another field: that one is shown. */
    LNV_CHECK_OK(lnv_node_focus(tt_.ui, second, LNV_FOCUS_POINTER));
    tt_frame_(TT_FRAME_60);
    tt_frame_(TT_FRAME_60);
    LNV_CHECK_NEAR(tt_at_(view).y, at + 40.0f, 1.0f);
    tt_close_();
}

/* Nothing around the field scrolls: the keyboard moves the whole tree. The parts of a widget are where they are seen. */
static void test_touch_with_the_tree_moved(void)
{
    LnvUiSafeInsets in = lnv_ui_safe_insets_default();
    LnvNode column, view, content, slider, field, small;
    LNV_REQUIRE(tt_open_(300.0f, 600.0f));
    column = tt_node_(LNV_WIDGET_COLUMN, lnv_ui_root(tt_.ui), 300.0f, 600.0f);
    view = tt_view_(column, 300.0f, 500.0f, 300.0f, 2000.0f, &content);
    (void)tt_node_(LNV_WIDGET_PANEL, content, 300.0f, 400.0f);
    slider = tt_node_(LNV_WIDGET_SLIDER, content, 300.0f, 60.0f);
    LNV_CHECK_OK(lnv_node_set_float(tt_.ui, slider, LNV_PROP_MAX, 100.0f));
    field = tt_node_(LNV_WIDGET_TEXT_FIELD, column, 300.0f, 40.0f);
    small = tt_small_(LNV_WIDGET_BUTTON, column, 100.0f, 20.0f, 20.0f, 20.0f);
    tt_frame_(0);
    LNV_CHECK_OK(lnv_node_focus(tt_.ui, field, LNV_FOCUS_POINTER));
    in.ime.bottom = 300.0f;
    in.ime_visible = true;
    LNV_CHECK_OK(lnv_ui_set_safe_insets(tt_.ui, &in));
    tt_frame_(TT_FRAME_60);
    tt_frame_(TT_FRAME_60);
    LNV_REQUIRE(tt_.ui->ime_pan_y < -200.0f);
    LNV_CHECK_EQ_U64(tt_tapped_(95.0f, 570.0f + tt_.ui->ime_pan_y), small.id); /* the button has the focus now: all goes back */
    LNV_CHECK_OK(lnv_node_focus(tt_.ui, field, LNV_FOCUS_POINTER));
    tt_frame_(TT_FRAME_60);
    tt_frame_(TT_FRAME_60);
    LNV_REQUIRE(tt_.ui->ime_pan_y < -200.0f);
    tt_drag_(1u, lnv_vec2(100.0f, 430.0f + tt_.ui->ime_pan_y), lnv_vec2(200.0f, 440.0f + tt_.ui->ime_pan_y), 4, 10 * TT_MS);
    LNV_CHECK_NEAR(tt_float_(slider, LNV_PROP_VALUE), 67.0f, 3.0f);
    LNV_CHECK_NEAR(tt_at_(view).y, 0.0f, 0.0f);
    tt_do_(TT_UP, 1u, 200.0f, 440.0f + tt_.ui->ime_pan_y, 10 * TT_MS);
    tt_close_();
}

/* A widget that asks for the insets in its `draw`, and nowhere else: what it draws goes with the keyboard, frame by frame. */
static float tt_drawn_high_;
static uint32_t tt_drawn_times_;

static void tt_draws_by_insets_(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    LnvUiSafeInsets in = lnv_ui_safe_insets_default();
    LNV_UNUSED(canvas);
    LNV_UNUSED(bounds);
    LNV_CHECK_OK(lnv_ui_get_safe_insets(self->ui, &in));
    tt_drawn_high_ = in.ime.bottom;
    tt_drawn_times_++;
}

static void test_touch_draws_by_the_insets(void)
{
    static const LnvSafeAreaMode mode[2] = {LNV_SAFE_AREA_AUTO, LNV_SAFE_AREA_MANUAL};
    uint32_t m, i;
    for (m = 0u; m < 2u; ++m) {
        LnvUiSafeInsets in = lnv_ui_safe_insets_default();
        LnvWidgetClassDesc d = lnv_widget_class_desc_default();
        LnvWidgetCallbacks cb = lnv_widget_callbacks_init();
        LnvWidgetClassId id = 0u;
        LnvNode view, content;
        if (!tt_open_all_((float)TT_PX, (float)TT_PX, true)) return;
        d.name = "DrawsByInsets";
        cb.draw = tt_draws_by_insets_;
        d.callbacks = &cb;
        LNV_CHECK_OK(lnv_ui_register_widget(tt_.ui, &d, &id));
        LNV_CHECK_OK(lnv_ui_set_safe_area_mode(tt_.ui, mode[m]));
        view = tt_view_(lnv_ui_root(tt_.ui), 200.0f, 200.0f, 200.0f, 600.0f, &content);
        LNV_CHECK(lnv_node_is_valid(tt_.ui, view));
        LNV_CHECK_OK(lnv_node_set_float(tt_.ui, content, LNV_PROP_OPACITY, 0.5f));    /* drawn through a layer */
        (void)tt_node_(id, content, 50.0f, 50.0f);
        tt_frame_(0);
        tt_frame_(TT_FRAME_60);
        tt_draw_(tt_px_[0]);
        LNV_CHECK_NEAR(tt_drawn_high_, 0.0f, 0.0f);
        for (i = 1u; i <= 3u; ++i) {
            const uint32_t before = tt_drawn_times_;
            in.ime.bottom = 30.0f * (float)i;
            in.ime_visible = true;
            LNV_CHECK_OK(lnv_ui_set_safe_insets(tt_.ui, &in));
            LNV_CHECK(lnv_ui_needs_frame(tt_.ui, NULL));
            tt_frame_(TT_FRAME_60);
            tt_draw_(tt_px_[0]);
            LNV_CHECK(tt_drawn_times_ > before);
            LNV_CHECK_NEAR(tt_drawn_high_, 30.0f * (float)i, 0.0f);
        }
        tt_close_();
    }
}

/* Names in a layout file, and what the functions of an application can do with them. */
/* ==== More of whose drag it is ================================================================ */

typedef struct TtCanvas_ {
    LnvUiEventType types[16];
    uint32_t count;
} TtCanvas_;

static bool tt_canvas_captures_;

static bool tt_canvas_event_(const LnvWidgetSelf *self, LnvUiEvent *ev)
{
    TtCanvas_ *st = (TtCanvas_ *)self->state;
    if (ev->type != LNV_UI_EVENT_POINTER_DOWN && ev->type != LNV_UI_EVENT_POINTER_MOVE && ev->type != LNV_UI_EVENT_POINTER_UP &&
        ev->type != LNV_UI_EVENT_POINTER_CANCEL) {
        return false;
    }
    if (st->count < 16u) st->types[st->count++] = ev->type;
    if (ev->type == LNV_UI_EVENT_POINTER_DOWN && tt_canvas_captures_) {
        LNV_CHECK_OK(lnv_node_capture_pointer(self->ui, self->node, ev->input->u.pointer.pointer_id));
    }
    return false;
}

/* A widget class of the application is told at once; the drag is its own only if it captures the pointer. */
static void test_touch_custom_widget_at_once(void)
{
    LnvWidgetClassDesc desc;
    LnvWidgetCallbacks cb = lnv_widget_callbacks_init();
    LnvWidgetClassId id = 0u;
    LnvNode view, content, canvas;
    void *state = NULL;
    const TtCanvas_ *st;
    int turn;
    for (turn = 0; turn < 2; ++turn) {
        LNV_REQUIRE(tt_open_(400.0f, 400.0f));
        tt_canvas_captures_ = turn == 1;
        cb.event = tt_canvas_event_;
        memset(&desc, 0, sizeof(desc));
        desc.size = (uint32_t)sizeof(desc);
        desc.name = "TtCanvas";
        desc.callbacks = &cb;
        desc.state_size = sizeof(TtCanvas_);
        desc.state_align = LNV_ALIGNOF(TtCanvas_);
        LNV_REQUIRE(lnv_ui_register_widget(tt_.ui, &desc, &id) == LNV_OK);
        view = tt_view_(lnv_ui_root(tt_.ui), 300.0f, 300.0f, 300.0f, 1000.0f, &content);
        canvas = tt_node_(id, content, 300.0f, 800.0f);
        tt_frame_(0);
        LNV_REQUIRE(lnv_node_widget_state(tt_.ui, canvas, id, &state) == LNV_OK);
        st = (const TtCanvas_ *)state;
        tt_do_(TT_DOWN, 1u, 100.0f, 250.0f, 10 * TT_MS);
        LNV_CHECK_EQ_U64(st->count, 1u);
        LNV_CHECK_EQ_U64(st->types[0], LNV_UI_EVENT_POINTER_DOWN);
        tt_do_(TT_MOVE, 1u, 100.0f, 222.0f, 10 * TT_MS);
        LNV_CHECK_EQ_U64(st->count, 2u);
        LNV_CHECK_EQ_U64(st->types[1], turn == 0 ? LNV_UI_EVENT_POINTER_CANCEL : LNV_UI_EVENT_POINTER_MOVE);
        LNV_CHECK_NEAR(tt_at_(view).y, turn == 0 ? 20.0f : 0.0f, 0.01f);
        tt_do_(TT_UP, 1u, 100.0f, 222.0f, 200 * TT_MS);
        LNV_CHECK_EQ_U64(st->count, turn == 0 ? 2u : 3u);
        LNV_CHECK_EQ_INT(tt_settle_(), 0);
        tt_close_();
    }
}

static void test_touch_more_axes(void)
{
    LnvNode view, content, slider, split, a, area, outer, inner, in_page, page, small, cover;
    LnvTextRange sel;
    LnvRect r;
    float was;

    /* Upright: along itself it is the slider's, across it is what scrolls. */
    LNV_REQUIRE(tt_open_(400.0f, 400.0f));
    view = tt_view_(lnv_ui_root(tt_.ui), 300.0f, 300.0f, 1000.0f, 1000.0f, &content);
    slider = tt_node_(LNV_WIDGET_SLIDER, content, 40.0f, 160.0f);
    LNV_CHECK_OK(lnv_node_set_enum(tt_.ui, slider, LNV_PROP_ORIENTATION, LNV_PROP_ORIENTATION_VERTICAL));
    LNV_CHECK_OK(lnv_node_set_float(tt_.ui, slider, LNV_PROP_MAX, 100.0f));
    split = tt_node_(LNV_WIDGET_SPLIT_VIEW, content, 280.0f, 200.0f);
    LNV_CHECK_OK(lnv_node_set_enum(tt_.ui, split, LNV_PROP_ORIENTATION, LNV_PROP_ORIENTATION_VERTICAL));
    a = tt_node_(LNV_WIDGET_PANEL, split, -1.0f, -1.0f);
    (void)tt_node_(LNV_WIDGET_PANEL, split, -1.0f, -1.0f);
    tt_frame_(0);
    tt_frame_(TT_FRAME_60);
    tt_drag_(1u, lnv_vec2(20.0f, 130.0f), lnv_vec2(20.0f, 30.0f), 4, 10 * TT_MS);
    tt_do_(TT_UP, 1u, 20.0f, 30.0f, 200 * TT_MS);
    LNV_CHECK_NEAR(tt_at_(view).y, 0.0f, 0.0f);
    LNV_CHECK(tt_float_(slider, LNV_PROP_VALUE) > 50.0f);
    was = tt_float_(slider, LNV_PROP_VALUE);
    r = lnv_node_window_bounds(tt_.ui, a);
    tt_drag_(1u, lnv_vec2(150.0f, r.y + r.h + 1.0f), lnv_vec2(150.0f, r.y + r.h + 21.0f), 4, 10 * TT_MS);
    tt_do_(TT_UP, 1u, 150.0f, r.y + r.h + 21.0f, 200 * TT_MS);
    tt_frame_(TT_FRAME_60);
    LNV_CHECK_NEAR(tt_at_(view).y, 0.0f, 0.0f);
    LNV_CHECK_NEAR(lnv_node_window_bounds(tt_.ui, a).h, r.h + 20.0f, 1.5f);
    tt_drag_(1u, lnv_vec2(35.0f, 150.0f), lnv_vec2(7.0f, 150.0f), 2, 10 * TT_MS);
    tt_do_(TT_UP, 1u, 7.0f, 150.0f, 200 * TT_MS);
    LNV_CHECK_NEAR(tt_at_(view).x, 20.0f, 0.01f);
    LNV_CHECK_NEAR(tt_float_(slider, LNV_PROP_VALUE), was, 0.0f);
    tt_close_();

    /* A TextArea that has nothing to scroll does not select with a drag either. */
    LNV_REQUIRE(tt_open_(400.0f, 300.0f));
    area = tt_node_(LNV_WIDGET_TEXT_AREA, lnv_ui_root(tt_.ui), 300.0f, 200.0f);
    LNV_CHECK_OK(lnv_node_set_string(tt_.ui, area, LNV_PROP_TEXT, "word00 and more\nword01 and more"));
    tt_frame_(0);
    tt_frame_(TT_FRAME_60);
    tt_drag_(1u, lnv_vec2(20.0f, 16.0f), lnv_vec2(90.0f, 16.0f), 4, 10 * TT_MS);
    tt_do_(TT_UP, 1u, 90.0f, 16.0f, 200 * TT_MS);
    sel = tt_selection_(area);
    LNV_CHECK_EQ_U64(sel.start_byte, sel.end_byte);
    tt_close_();

    /* What scrolls and is caught on its way back from beyond its end has the next drag that way too, not what is around it. */
    LNV_REQUIRE(tt_open_(400.0f, 400.0f));
    outer = tt_view_(lnv_ui_root(tt_.ui), 300.0f, 300.0f, 300.0f, 1000.0f, &page);
    inner = tt_view_(page, 300.0f, 200.0f, 300.0f, 260.0f, &in_page);
    tt_listen_(inner, LNV_UI_EVENT_DRAG_END);
    tt_listen_(outer, LNV_UI_EVENT_DRAG_END);
    tt_listen_(lnv_ui_root(tt_.ui), LNV_UI_EVENT_DRAG_END);
    tt_frame_(0);
    tt_drag_(1u, lnv_vec2(100.0f, 190.0f), lnv_vec2(100.0f, 22.0f), 4, 10 * TT_MS);
    LNV_CHECK_EQ_U64(tt_.heard, 1u); /* DRAG_END goes as far as DRAG_START: up to what scrolls */
    LNV_CHECK_EQ_U64(tt_.log[0].node, inner.id);
    tt_do_(TT_UP, 1u, 100.0f, 22.0f, 200 * TT_MS);
    tt_frame_(TT_FRAME_60);
    LNV_CHECK(lnv_uiscroll_over_(tt_.ui, inner).y > 10.0f);
    tt_drag_(1u, lnv_vec2(100.0f, 190.0f), lnv_vec2(100.0f, 150.0f), 2, 10 * TT_MS);
    LNV_CHECK_NEAR(tt_at_(outer).y, 0.0f, 0.0f);
    LNV_CHECK(lnv_uiscroll_over_(tt_.ui, inner).y > 10.0f);
    tt_do_(TT_UP, 1u, 100.0f, 150.0f, 200 * TT_MS);
    (void)tt_settle_();
    tt_close_();

    /* What lies over a small control hides the zone around that as well. */
    LNV_REQUIRE(tt_open_(400.0f, 400.0f));
    page = tt_node_(LNV_WIDGET_STACK, lnv_ui_root(tt_.ui), 400.0f, 400.0f);
    small = tt_small_(LNV_WIDGET_BUTTON, page, 100.0f, 100.0f, 20.0f, 20.0f);
    tt_frame_(0);
    LNV_CHECK_EQ_U64(tt_tapped_(128.0f, 110.0f), small.id);
    cover = tt_node_(LNV_WIDGET_PANEL, page, 60.0f, 60.0f);
    {
        LnvValue v;
        memset(&v, 0, sizeof(v));
        v.type = LNV_VALUE_THICKNESS;
        v.u.thickness = lnv_thickness(90.0f, 90.0f, 0.0f, 0.0f);
        LNV_CHECK_OK(lnv_node_set(tt_.ui, cover, LNV_PROP_MARGIN, &v));
    }
    tt_frame_(TT_FRAME_60);
    LNV_CHECK_EQ_U64(tt_tapped_(128.0f, 110.0f), 0u);
    tt_close_();
}

/* The way there was long enough, but the finger came back at the end; and what was pressed has gone meanwhile. */
static void test_touch_no_swipe_no_click(void)
{
    LnvNode page, view, content, button;
    LNV_REQUIRE(tt_open_(600.0f, 400.0f));
    page = tt_photo_(0.0f, 0.0f, 600.0f, 400.0f);
    tt_listen_(page, LNV_UI_EVENT_SWIPE);
    tt_frame_(0);
    tt_do_(TT_DOWN, 1u, 100.0f, 200.0f, 10 * TT_MS);
    tt_do_(TT_MOVE, 1u, 300.0f, 200.0f, 100 * TT_MS);
    tt_do_(TT_MOVE, 1u, 240.0f, 200.0f, 60 * TT_MS);
    tt_do_(TT_MOVE, 1u, 180.0f, 200.0f, 30 * TT_MS);
    tt_do_(TT_UP, 1u, 180.0f, 200.0f, 0);
    LNV_CHECK_EQ_U64(tt_.heard, 0u);
    tt_close_();

    LNV_REQUIRE(tt_open_(400.0f, 300.0f));
    view = tt_view_(lnv_ui_root(tt_.ui), 200.0f, 200.0f, 200.0f, 1000.0f, &content);
    button = tt_node_(LNV_WIDGET_BUTTON, content, 200.0f, 400.0f);
    tt_listen_(content, LNV_UI_EVENT_CLICK);
    tt_frame_(0);
    tt_do_(TT_DOWN, 1u, 100.0f, 150.0f, 10 * TT_MS);
    lnv_node_destroy(tt_.ui, button);
    button = tt_node_(LNV_WIDGET_BUTTON, content, 200.0f, 400.0f); /* another one is there now */
    tt_frame_(TT_FRAME_60);
    tt_do_(TT_UP, 1u, 100.0f, 150.0f, 10 * TT_MS);
    LNV_CHECK_EQ_U64(tt_.heard, 0u);
    tt_do_(TT_DOWN, 1u, 100.0f, 150.0f, 10 * TT_MS); /* and it can still scroll */
    lnv_node_destroy(tt_.ui, button);
    tt_frame_(TT_FRAME_60);
    tt_do_(TT_MOVE, 1u, 100.0f, 122.0f, 10 * TT_MS);
    LNV_CHECK_NEAR(tt_at_(view).y, 20.0f, 0.01f);
    tt_do_(TT_UP, 1u, 100.0f, 122.0f, 200 * TT_MS);
    LNV_CHECK_EQ_U64(tt_.heard, 0u);
    tt_close_();
}

static void test_touch_event_names(void)
{
    static const char *const names[3] = {"onPinch", "onRotate", "onSwipe"};
    LnvUiEventType type = 0u;
    uint32_t i;
    LNV_REQUIRE(tt_open_(400.0f, 300.0f));
    for (i = 0u; i < 3u; ++i) {
        LNV_CHECK_OK(lnv_ui_find_event(tt_.ui, names[i], &type));
        LNV_CHECK_EQ_U64(type, LNV_UI_EVENT_PINCH + i);
        tt_listen_(lnv_ui_root(tt_.ui), type);
    }
    {
        LnvPinchEventArgs a;
        memset(&a, 0, sizeof(a));
        a.center = lnv_vec2(3.0f, 4.0f);
        a.scale = a.total_scale = 2.0f;
        LNV_CHECK_OK(lnv_ui_dispatch(tt_.ui, lnv_ui_root(tt_.ui), LNV_UI_EVENT_PINCH, &a));
        LNV_CHECK_EQ_U64(tt_.heard, 1u);
        LNV_CHECK_NEAR(tt_.log[0].center.x, 3.0f, 0.0f); /* as it was given */
    }
    LNV_CHECK(strcmp(lnv_event_type_name(LNV_EVENT_GESTURE_PINCH), "GESTURE_PINCH") == 0);
    LNV_CHECK(strcmp(lnv_event_type_name(LNV_EVENT_GESTURE_ROTATE), "GESTURE_ROTATE") == 0);
    LNV_CHECK(strcmp(lnv_event_type_name(LNV_EVENT_GESTURE_SWIPE), "GESTURE_SWIPE") == 0);
    LNV_CHECK_EQ_U64(sizeof(LnvEvent), 72u);
    LNV_CHECK_EQ_U64(sizeof(LnvGestureEventData), 36u);
    tt_close_();
}

/* KI-1269: touch_drag is read-only; mutations inside it must be refused with LNV_ERR_PRECONDITION
 * and must not destroy the widget or corrupt inactive pointer slots. */
static struct {
    uint32_t calls;
    uint32_t fini_calls;
    LnvResult set_res;
    LnvResult detach_res;
    bool destroy_on_second;
} g_tt_ro_drag_;

static uint32_t tt_ro_touch_drag_(const LnvWidgetSelf *self, LnvVec2 at)
{
    LNV_UNUSED(at);
    g_tt_ro_drag_.calls++;
    g_tt_ro_drag_.set_res = lnv_node_set_float(self->ui, self->node, LNV_PROP_OPACITY, 0.5f);
    if (g_tt_ro_drag_.destroy_on_second && g_tt_ro_drag_.calls >= 2u) {
        g_tt_ro_drag_.detach_res = lnv_node_detach(self->ui, self->node);
        lnv_node_destroy(self->ui, self->node);
    }
    return 0u;
}

static void tt_ro_touch_fini_(const LnvWidgetSelf *self)
{
    LNV_UNUSED(self);
    g_tt_ro_drag_.fini_calls++;
}

static void test_touch_drag_read_only(void)
{
    LnvWidgetClassDesc desc = lnv_widget_class_desc_default();
    LnvWidgetCallbacks cb = lnv_widget_callbacks_init();
    LnvWidgetClassId id = 0u;
    LnvNode box;
    uint32_t i;

    LNV_REQUIRE(tt_open_(400.0f, 300.0f));
    memset(&g_tt_ro_drag_, 0, sizeof(g_tt_ro_drag_));
    g_tt_ro_drag_.destroy_on_second = true;
    cb.touch_drag = tt_ro_touch_drag_;
    cb.fini = tt_ro_touch_fini_;
    desc.name = "RoTouchDrag";
    desc.callbacks = &cb;
    LNV_REQUIRE(lnv_ui_register_widget(tt_.ui, &desc, &id) == LNV_OK);
    box = tt_node_(id, lnv_ui_root(tt_.ui), 200.0f, 200.0f);
    tt_frame_(0);

    tt_do_(TT_DOWN, 1u, 100.0f, 100.0f, 10 * TT_MS);
    tt_do_(TT_MOVE, 1u, 100.0f, 130.0f, 10 * TT_MS);
    tt_do_(TT_UP, 1u, 100.0f, 130.0f, 10 * TT_MS);

    LNV_CHECK(g_tt_ro_drag_.calls >= 2u);
    LNV_CHECK_EQ_INT(g_tt_ro_drag_.set_res, LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_INT(g_tt_ro_drag_.detach_res, LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_U64(g_tt_ro_drag_.fini_calls, 0u);
    LNV_CHECK(lnv_ui_get_node_(tt_.ui, box) != NULL);
    LNV_CHECK_NEAR(lnv_node_get_float(tt_.ui, box, LNV_PROP_OPACITY), 1.0f, 1e-4f);
    for (i = 0u; i < LNV_UI_MAX_ACTIVE_POINTERS; ++i) {
        LNV_CHECK(tt_.ui->pointers[i].active || !tt_.ui->pointers[i].dragging);
    }

    tt_close_();
}

/* KI-1271: Refusing one of PINCH/ROTATE on an unsubscribed custom widget must not kill the other;
 * give up only once both are refused or fingers leave, and let an outer container still receive it. */
typedef struct TtTwoState_ {
    bool want_pinch;
    bool want_rotate;
    uint32_t pinches;
    uint32_t rotates;
} TtTwoState_;

static bool tt_two_event_(const LnvWidgetSelf *self, LnvUiEvent *ev)
{
    TtTwoState_ *s = (TtTwoState_ *)self->state;
    if (ev->type == LNV_UI_EVENT_PINCH) {
        s->pinches++;
        return s->want_pinch;
    }
    if (ev->type == LNV_UI_EVENT_ROTATE) {
        s->rotates++;
        return s->want_rotate;
    }
    return false;
}

static void test_touch_pinch_rotate_refuse_one_keeps_other(void)
{
    LnvWidgetClassDesc desc = lnv_widget_class_desc_default();
    LnvWidgetCallbacks cb = lnv_widget_callbacks_init();
    LnvWidgetClassId cid = 0u;
    void *st = NULL, *ost = NULL;

    /* 1. Widget wants only PINCH: rotate past 0.05 rad first, then spread fingers -> must still pinch. */
    LNV_REQUIRE(tt_open_(500.0f, 500.0f));
    cb.event = tt_two_event_;
    desc.name = "TwoGest";
    desc.content = LNV_CONTENT_MULTIPLE;
    desc.callbacks = &cb;
    desc.state_size = sizeof(TtTwoState_);
    desc.state_align = LNV_ALIGNOF(TtTwoState_);
    LNV_REQUIRE(lnv_ui_register_widget(tt_.ui, &desc, &cid) == LNV_OK);
    {
        LnvNode w = tt_node_(cid, lnv_ui_root(tt_.ui), 400.0f, 400.0f);
        TtTwoState_ *s;
        tt_frame_(0);
        LNV_REQUIRE(lnv_node_widget_state(tt_.ui, w, cid, &st) == LNV_OK);
        s = (TtTwoState_ *)st;
        s->want_pinch = true;
        s->want_rotate = false;
        tt_do_(TT_DOWN, 1u, 150.0f, 200.0f, 10 * TT_MS);
        tt_do_(TT_DOWN, 2u, 250.0f, 200.0f, 10 * TT_MS);
        /* Pure rotation (~0.1 rad, dist ~100.5 DIP <= 4 DIP change). */
        tt_do_(TT_MOVE, 2u, 249.5f, 190.0f, 10 * TT_MS);
        LNV_CHECK_EQ_U64(s->rotates, 1u);
        LNV_CHECK_EQ_U64(s->pinches, 0u);
        /* Now spread fingers by 60 DIP -> PINCH BEGIN + UPDATE + END. */
        tt_do_(TT_MOVE, 2u, 310.0f, 190.0f, 10 * TT_MS);
        tt_do_(TT_MOVE, 2u, 340.0f, 190.0f, 10 * TT_MS);
        tt_do_(TT_UP, 2u, 340.0f, 190.0f, 10 * TT_MS);
        tt_do_(TT_UP, 1u, 150.0f, 200.0f, 10 * TT_MS);
        LNV_CHECK_EQ_U64(s->pinches, 3u);
        LNV_CHECK_EQ_U64(s->rotates, 1u); /* refused ROTATE not re-sent */
    }
    tt_close_();

    /* 2. Widget wants only ROTATE: spread fingers first (refuses PINCH), then rotate -> must still rotate. */
    LNV_REQUIRE(tt_open_(500.0f, 500.0f));
    LNV_REQUIRE(lnv_ui_register_widget(tt_.ui, &desc, &cid) == LNV_OK);
    {
        LnvNode w = tt_node_(cid, lnv_ui_root(tt_.ui), 400.0f, 400.0f);
        TtTwoState_ *s;
        tt_frame_(0);
        LNV_REQUIRE(lnv_node_widget_state(tt_.ui, w, cid, &st) == LNV_OK);
        s = (TtTwoState_ *)st;
        s->want_pinch = false;
        s->want_rotate = true;
        tt_do_(TT_DOWN, 1u, 150.0f, 200.0f, 10 * TT_MS);
        tt_do_(TT_DOWN, 2u, 250.0f, 200.0f, 10 * TT_MS);
        tt_do_(TT_MOVE, 2u, 310.0f, 200.0f, 10 * TT_MS); /* refuses PINCH */
        LNV_CHECK_EQ_U64(s->pinches, 1u);
        LNV_CHECK_EQ_U64(s->rotates, 0u);
        tt_do_(TT_MOVE, 2u, 305.0f, 160.0f, 10 * TT_MS); /* rotates -> BEGIN */
        tt_do_(TT_MOVE, 2u, 295.0f, 130.0f, 10 * TT_MS); /* UPDATE */
        tt_do_(TT_UP, 2u, 295.0f, 130.0f, 10 * TT_MS);   /* END */
        tt_do_(TT_UP, 1u, 150.0f, 200.0f, 10 * TT_MS);
        LNV_CHECK_EQ_U64(s->rotates, 3u);
        LNV_CHECK_EQ_U64(s->pinches, 1u);
    }
    tt_close_();

    /* 3. Inner widget refuses both; outer custom container wants PINCH -> outer still receives PINCH
     * after ROTATE is refused first; and if outer also refuses both, target is dropped after both refuse. */
    LNV_REQUIRE(tt_open_(500.0f, 500.0f));
    LNV_REQUIRE(lnv_ui_register_widget(tt_.ui, &desc, &cid) == LNV_OK);
    {
        LnvNode outer = tt_node_(cid, lnv_ui_root(tt_.ui), 400.0f, 400.0f);
        LnvNode inner = tt_node_(cid, outer, 400.0f, 400.0f);
        TtTwoState_ *os, *is;
        tt_frame_(0);
        LNV_REQUIRE(lnv_node_widget_state(tt_.ui, outer, cid, &ost) == LNV_OK);
        LNV_REQUIRE(lnv_node_widget_state(tt_.ui, inner, cid, &st) == LNV_OK);
        os = (TtTwoState_ *)ost;
        is = (TtTwoState_ *)st;
        os->want_pinch = true;
        os->want_rotate = false;
        is->want_pinch = false;
        is->want_rotate = false;
        tt_do_(TT_DOWN, 1u, 150.0f, 200.0f, 10 * TT_MS);
        tt_do_(TT_DOWN, 2u, 250.0f, 200.0f, 10 * TT_MS);
        tt_do_(TT_MOVE, 2u, 249.5f, 190.0f, 10 * TT_MS); /* ROTATE refused by both */
        tt_do_(TT_MOVE, 2u, 310.0f, 190.0f, 10 * TT_MS); /* PINCH bubbles to outer */
        tt_do_(TT_UP, 2u, 310.0f, 190.0f, 10 * TT_MS);
        tt_do_(TT_UP, 1u, 150.0f, 200.0f, 10 * TT_MS);
        LNV_CHECK_EQ_U64(os->pinches, 2u); /* BEGIN + END */
        LNV_CHECK_EQ_U64(is->pinches, 2u);

        /* Both refuse both -> dropped once both refused; later movement sends no more events. */
        os->want_pinch = false;
        os->pinches = os->rotates = is->pinches = is->rotates = 0u;
        tt_do_(TT_DOWN, 1u, 150.0f, 200.0f, 10 * TT_MS);
        tt_do_(TT_DOWN, 2u, 250.0f, 200.0f, 10 * TT_MS);
        tt_do_(TT_MOVE, 2u, 249.5f, 190.0f, 10 * TT_MS); /* ROTATE refused */
        tt_do_(TT_MOVE, 2u, 310.0f, 190.0f, 10 * TT_MS); /* PINCH refused -> dropped */
        LNV_CHECK_EQ_U64(tt_.ui->pinch[0].target.id, 0u);
        tt_do_(TT_MOVE, 2u, 350.0f, 160.0f, 10 * TT_MS);
        tt_do_(TT_UP, 2u, 350.0f, 160.0f, 10 * TT_MS);
        tt_do_(TT_UP, 1u, 150.0f, 200.0f, 10 * TT_MS);
        LNV_CHECK_EQ_U64(os->pinches, 1u);
        LNV_CHECK_EQ_U64(os->rotates, 1u);
    }
    tt_close_();
}

/* KI-1275: When a child under an active touch pointer is removed (destroyed or detached) while an
 * ancestor holds capture (TOLD_ mode), tr->touch.hit must move to old_parent so two-finger gestures
 * and ancestor scrolling still work. */
static void tt_cap_on_down_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LnvNode *owner = (LnvNode *)user;
    if (ev->type == LNV_UI_EVENT_POINTER_DOWN && ev->input != NULL) {
        (void)lnv_node_capture_pointer(ui, *owner, ev->input->u.pointer.pointer_id);
    }
}

static void test_touch_child_removed_moves_touch_hit_to_parent(void)
{
    int mode;
    for (mode = 0; mode < 2; ++mode) {
        LnvNode p, c;
        LNV_REQUIRE(tt_open_(500.0f, 500.0f));
        p = tt_node_(LNV_WIDGET_STACK, lnv_ui_root(tt_.ui), 400.0f, 400.0f);
        c = tt_node_(LNV_WIDGET_PANEL, p, 400.0f, 400.0f);
        tt_listen_(p, LNV_UI_EVENT_PINCH);
        LNV_CHECK_OK(lnv_node_on(tt_.ui, p, LNV_UI_EVENT_POINTER_DOWN, 0u, tt_cap_on_down_, &p, NULL));
        tt_frame_(0);

        tt_.heard = 0u;
        tt_do_(TT_DOWN, 1u, 150.0f, 200.0f, 10 * TT_MS);
        if (mode == 0) {
            lnv_node_destroy(tt_.ui, c);
        } else {
            LNV_CHECK_OK(lnv_node_detach(tt_.ui, c));
        }
        tt_do_(TT_DOWN, 2u, 250.0f, 200.0f, 10 * TT_MS);
        tt_do_(TT_MOVE, 2u, 320.0f, 200.0f, 10 * TT_MS);
        tt_do_(TT_UP, 2u, 320.0f, 200.0f, 10 * TT_MS);
        tt_do_(TT_UP, 1u, 150.0f, 200.0f, 10 * TT_MS);
        LNV_CHECK(tt_count_(LNV_UI_EVENT_PINCH) >= 2u);

        if (mode == 1) lnv_node_destroy(tt_.ui, c);
        tt_close_();
    }
}

/* KI-2141: touch-dragging an overflowing TabView tab bar scrolls it without bounce and without scrolling from the page body. */
static void test_touch_tab_bar_scroll(void)
{
    /* 1. Horizontal LTR: drag left scrolls tabs, momentum glides and stops at ends without bounce, tap selects, body drag does not scroll bar. */
    {
        LnvNode view, content, tabs;
        LnvRect r0_before, r0_after, r0_back;
        uint32_t i;
        LNV_REQUIRE(tt_open_(320.0f, 300.0f));
        view = tt_view_(lnv_ui_root(tt_.ui), 320.0f, 300.0f, 320.0f, 900.0f, &content);
        tabs = tt_node_(LNV_WIDGET_TAB_VIEW, content, 200.0f, 200.0f);
        for (i = 0u; i < 10u; ++i) {
            LnvNode page = tt_node_(LNV_WIDGET_PANEL, tabs, -1.0f, -1.0f);
            char buf[16];
            snprintf(buf, sizeof(buf), "Tab %u", (unsigned)i);
            LNV_CHECK_OK(lnv_node_set_string(tt_.ui, page, LNV_PROP_TAB_VIEW_TITLE, buf));
        }
        tt_frame_(0);
        tt_frame_(TT_FRAME_60);
        LNV_REQUIRE(lnv_wtab_drawn_rect_for_test_(tt_.ui, tabs, 0u, &r0_before));

        /* Drag left along the tab bar -> tab 0 moves left, selection stays 0. */
        tt_drag_(1u, lnv_vec2(150.0f, 16.0f), lnv_vec2(70.0f, 16.0f), 4, 16 * TT_MS);
        tt_do_(TT_UP, 1u, 70.0f, 16.0f, 16 * TT_MS);
        (void)tt_settle_();
        LNV_REQUIRE(lnv_wtab_drawn_rect_for_test_(tt_.ui, tabs, 0u, &r0_after));
        LNV_CHECK(r0_after.x < r0_before.x - 40.0f);
        LNV_CHECK_EQ_INT(lnv_node_get_int(tt_.ui, tabs, LNV_PROP_SELECTED_INDEX), 0);
        /* No overscroll bounce offset on TabView. */
        LNV_CHECK_NEAR(lnv_uiscroll_over_(tt_.ui, tabs).x, 0.0f, 0.001f);

        /* Drag far right past start -> clamps cleanly at start with zero overscroll. */
        tt_drag_(2u, lnv_vec2(40.0f, 16.0f), lnv_vec2(260.0f, 16.0f), 6, 10 * TT_MS);
        LNV_CHECK_NEAR(lnv_uiscroll_over_(tt_.ui, tabs).x, 0.0f, 0.001f);
        tt_do_(TT_UP, 2u, 260.0f, 16.0f, 10 * TT_MS);
        (void)tt_settle_();
        LNV_REQUIRE(lnv_wtab_drawn_rect_for_test_(tt_.ui, tabs, 0u, &r0_back));
        LNV_CHECK_NEAR(r0_back.x, r0_before.x, 1.0f);
        LNV_CHECK_NEAR(lnv_uiscroll_over_(tt_.ui, tabs).x, 0.0f, 0.001f);

        /* Tap on tab 1 without dragging -> selects tab 1. */
        {
            LnvRect r1;
            LNV_REQUIRE(lnv_wtab_drawn_rect_for_test_(tt_.ui, tabs, 1u, &r1));
            tt_do_(TT_DOWN, 3u, r1.x + r1.w * 0.5f, 16.0f, 10 * TT_MS);
            tt_do_(TT_UP, 3u, r1.x + r1.w * 0.5f, 16.0f, 20 * TT_MS);
            tt_frame_(TT_FRAME_60);
            LNV_CHECK_EQ_INT(lnv_node_get_int(tt_.ui, tabs, LNV_PROP_SELECTED_INDEX), 1);
        }

        /* Dragging inside the page body (y = 120) must scroll the outer ScrollView, NOT the tab bar. */
        LNV_REQUIRE(lnv_wtab_drawn_rect_for_test_(tt_.ui, tabs, 0u, &r0_before));
        tt_drag_(4u, lnv_vec2(100.0f, 140.0f), lnv_vec2(100.0f, 60.0f), 4, 16 * TT_MS);
        tt_do_(TT_UP, 4u, 100.0f, 60.0f, 16 * TT_MS);
        (void)tt_settle_();
        LNV_CHECK(tt_at_(view).y > 30.0f);
        LNV_REQUIRE(lnv_wtab_drawn_rect_for_test_(tt_.ui, tabs, 0u, &r0_after));
        LNV_CHECK_NEAR(r0_after.x, r0_before.x, 0.5f);
        tt_close_();
    }

    /* 2. Vertical tab bar and RTL horizontal tab bar both pan with a finger. */
    {
        uint32_t mode;
        for (mode = 0u; mode < 2u; ++mode) {
            LnvNode tabs;
            LnvRect before, after;
            uint32_t i;
            LNV_REQUIRE(tt_open_(300.0f, 200.0f));
            tabs = tt_node_(LNV_WIDGET_TAB_VIEW, lnv_ui_root(tt_.ui), 300.0f, 200.0f);
            for (i = 0u; i < 10u; ++i) {
                LnvNode page = tt_node_(LNV_WIDGET_PANEL, tabs, -1.0f, -1.0f);
                LNV_CHECK_OK(lnv_node_set_string(tt_.ui, page, LNV_PROP_TAB_VIEW_TITLE, "LongTab"));
            }
            if (mode == 0u) {
                LNV_CHECK_OK(lnv_node_set_enum(tt_.ui, tabs, LNV_PROP_TAB_PLACEMENT, 2u));
            } else {
                LNV_CHECK_OK(lnv_node_set_enum(tt_.ui, tabs, LNV_PROP_DIRECTION, 2u));
            }
            tt_frame_(0);
            tt_frame_(TT_FRAME_60);
            LNV_REQUIRE(lnv_wtab_drawn_rect_for_test_(tt_.ui, tabs, 0u, &before));
            if (mode == 0u) {
                tt_drag_(1u, lnv_vec2(60.0f, 150.0f), lnv_vec2(60.0f, 70.0f), 4, 16 * TT_MS);
                tt_do_(TT_UP, 1u, 60.0f, 70.0f, 16 * TT_MS);
            } else {
                /* KI-317: RTL tab 0 starts flush on the right; dragging right reveals tabs to the left. */
                tt_drag_(1u, lnv_vec2(100.0f, 16.0f), lnv_vec2(200.0f, 16.0f), 4, 16 * TT_MS);
                tt_do_(TT_UP, 1u, 200.0f, 16.0f, 16 * TT_MS);
            }
            (void)tt_settle_();
            LNV_REQUIRE(lnv_wtab_drawn_rect_for_test_(tt_.ui, tabs, 0u, &after));
            if (mode == 0u) {
                LNV_CHECK(after.y < before.y - 30.0f);
            } else {
                LNV_CHECK(after.x > before.x + 30.0f);
            }
            tt_close_();
        }
    }

    /* 3. With canReorder enabled: quick finger drag left pans the bar without lifting; tap while gliding stops the glide. */
    {
        LnvNode tabs;
        LnvRect r0_before, r0_after;
        uint32_t i;
        LNV_REQUIRE(tt_open_(320.0f, 200.0f));
        LNV_CHECK_OK(lnv_ui_enable_drag_drop(tt_.ui, NULL));
        tabs = tt_node_(LNV_WIDGET_TAB_VIEW, lnv_ui_root(tt_.ui), 200.0f, 200.0f);
        for (i = 0u; i < 10u; ++i) {
            LnvNode page = tt_node_(LNV_WIDGET_PANEL, tabs, -1.0f, -1.0f);
            LNV_CHECK_OK(lnv_node_set_string(tt_.ui, page, LNV_PROP_TAB_VIEW_TITLE, "Tab"));
        }
        LNV_CHECK_OK(lnv_node_set_bool(tt_.ui, tabs, LNV_PROP_CAN_REORDER, true));
        tt_frame_(0);
        tt_frame_(TT_FRAME_60);
        LNV_REQUIRE(lnv_wtab_drawn_rect_for_test_(tt_.ui, tabs, 0u, &r0_before));
        tt_drag_(1u, lnv_vec2(160.0f, 16.0f), lnv_vec2(60.0f, 16.0f), 4, 10 * TT_MS);
        LNV_CHECK(!tt_.ui->drag->has_pointer);
        tt_do_(TT_UP, 1u, 60.0f, 16.0f, 0);
        tt_frame_(TT_FRAME_60);
        LNV_CHECK(lnv_uiscroll_glides_(tt_.ui, tabs));
        tt_do_(TT_DOWN, 2u, 100.0f, 16.0f, TT_MS);
        tt_frame_(600 * TT_MS);
        LNV_CHECK(!tt_.ui->drag->has_pointer);
        tt_do_(TT_UP, 2u, 100.0f, 16.0f, 10 * TT_MS);
        (void)tt_settle_();
        LNV_REQUIRE(lnv_wtab_drawn_rect_for_test_(tt_.ui, tabs, 0u, &r0_after));
        LNV_CHECK(r0_after.x < r0_before.x - 50.0f);
        tt_close_();
    }
}

/* KI-2151: an unclaimed, unstarted custom-widget pair must yield when a new pair has an onPinch/onRotate handler. */
static void test_touch_unclaimed_custom_pair_yields_to_pinch(void)
{
    LnvWidgetClassDesc desc;
    LnvWidgetCallbacks cb = lnv_widget_callbacks_init();
    LnvWidgetClassId map_id = 0u;
    LnvNode map, photo;
    LnvValue mv;
    void *state = NULL;
    int turn;

    /* Turn 0: Map does not start/claim pinch -> 3rd finger on child photo forms (2, 3) and pinches photo.
     * Turn 1: Map already started and claimed pinch -> 3rd finger on photo must NOT steal it. */
    for (turn = 0; turn < 2; ++turn) {
        LNV_REQUIRE(tt_open_(600.0f, 300.0f));
        tt_map_wants_ = (turn == 1);
        cb.event = tt_map_event_;
        memset(&desc, 0, sizeof(desc));
        desc.size = (uint32_t)sizeof(desc);
        desc.name = "Ki2151Map";
        desc.content = LNV_CONTENT_MULTIPLE;
        desc.callbacks = &cb;
        desc.state_size = sizeof(TtMap_);
        desc.state_align = LNV_ALIGNOF(TtMap_);
        LNV_REQUIRE(lnv_ui_register_widget(tt_.ui, &desc, &map_id) == LNV_OK);

        map = tt_node_(map_id, lnv_ui_root(tt_.ui), 600.0f, 300.0f);
        photo = tt_node_(LNV_WIDGET_PANEL, map, 300.0f, 300.0f);
        memset(&mv, 0, sizeof(mv));
        mv.type = LNV_VALUE_THICKNESS;
        mv.u.thickness = lnv_thickness(300.0f, 0.0f, 0.0f, 0.0f);
        LNV_CHECK_OK(lnv_node_set(tt_.ui, photo, LNV_PROP_MARGIN, &mv));
        tt_listen_(photo, LNV_UI_EVENT_PINCH);
        tt_frame_(0);
        LNV_REQUIRE(lnv_node_widget_state(tt_.ui, map, map_id, &state) == LNV_OK);

        /* Finger 1 on Map (left), finger 2 on photo (right) -> common ancestor is Map (custom, unasked). */
        tt_do_(TT_DOWN, 1u, 100.0f, 150.0f, 10 * TT_MS);
        tt_do_(TT_DOWN, 2u, 400.0f, 150.0f, 10 * TT_MS);
        if (turn == 1) {
            /* Start and claim the pinch on Map first. */
            tt_do_(TT_MOVE, 1u, 60.0f, 150.0f, 10 * TT_MS);
            LNV_CHECK_EQ_U64(((TtMap_ *)state)->pinches, 1u);
        }
        /* Finger 3 lands on photo: pair (2, 3) has photo's onPinch handler. */
        tt_do_(TT_DOWN, 3u, 500.0f, 150.0f, 10 * TT_MS);
        tt_do_(TT_MOVE, 3u, 560.0f, 150.0f, 10 * TT_MS);
        if (turn == 0) {
            LNV_CHECK(tt_count_(LNV_UI_EVENT_PINCH) >= 1u);
            LNV_CHECK_EQ_U64(tt_last_(LNV_UI_EVENT_PINCH)->phase, LNV_GESTURE_BEGIN);
        } else {
            LNV_CHECK_EQ_U64(tt_count_(LNV_UI_EVENT_PINCH), 0u);
        }
        tt_do_(TT_UP, 3u, 560.0f, 150.0f, 10 * TT_MS);
        tt_do_(TT_UP, 2u, 400.0f, 150.0f, 10 * TT_MS);
        tt_do_(TT_UP, 1u, turn == 1 ? 60.0f : 100.0f, 150.0f, 10 * TT_MS);
        if (turn == 0) {
            LNV_CHECK_EQ_U64(tt_last_(LNV_UI_EVENT_PINCH)->phase, LNV_GESTURE_END);
        }
        LNV_CHECK_EQ_INT(tt_settle_(), 0);
        tt_close_();
    }
}

/* KI-2145: Closing a popup mid touchpad-pinch must forget the gesture instead of leaking
 * BEGIN-less UPDATE/CANCEL events to the layer beneath the popup. */
static void tt_close_popup_cb_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LNV_UNUSED(ev);
    lnv_ui_close_popup(ui, *(const LnvNode *)user);
}

static void test_touch_pad_pinch_popup_closes_forgets_gesture(void)
{
    int mode;
    for (mode = 0; mode < 3; ++mode) {
        LnvNode bg, pop = {0u}, inner;
        LnvPopupDesc pd = lnv_popup_desc_default();
        LnvRect pr;
        float cx, cy;
        uint32_t i;

        LNV_REQUIRE(tt_open_(400.0f, 400.0f));
        bg = tt_photo_(0.0f, 0.0f, 400.0f, 400.0f);
        tt_listen_(bg, LNV_UI_EVENT_PINCH);
        tt_listen_(bg, LNV_UI_EVENT_ROTATE);

        LNV_CHECK_OK(lnv_node_create(tt_.ui, LNV_WIDGET_PANEL, &pop));
        LNV_CHECK_OK(lnv_node_set_length(tt_.ui, pop, LNV_PROP_WIDTH, lnv_length_dp(120.0f)));
        LNV_CHECK_OK(lnv_node_set_length(tt_.ui, pop, LNV_PROP_HEIGHT, lnv_length_dp(120.0f)));
        inner = tt_node_(LNV_WIDGET_PANEL, pop, 120.0f, 120.0f);
        if (mode == 2) {
            LNV_CHECK_OK(lnv_node_on(tt_.ui, inner, LNV_UI_EVENT_PINCH, 0u, tt_close_popup_cb_, &pop, NULL));
        }
        pd.content = pop;
        pd.placement = LNV_POPUP_CENTER;
        LNV_CHECK_OK(lnv_ui_open_popup(tt_.ui, &pd));
        tt_frame_(TT_FRAME_60);
        pr = lnv_node_window_bounds(tt_.ui, pop);
        cx = pr.x + pr.w * 0.5f;
        cy = pr.y + pr.h * 0.5f;

        tt_.heard = 0u;
        tt_pad_(LNV_EVENT_GESTURE_PINCH, LNV_GESTURE_BEGIN, cx, cy, 1.0f);
        tt_frame_(TT_FRAME_60);
        LNV_CHECK_EQ_U64(tt_count_(LNV_UI_EVENT_PINCH), 0u); /* bg did not hear BEGIN */
        if (mode != 2) lnv_ui_close_popup(tt_.ui, pop);

        LNV_CHECK_EQ_U64(tt_.ui->pinch[1].target.id, 0u);
        LNV_CHECK(!tt_.ui->pinch[1].begun[0]);
        LNV_CHECK(!tt_.ui->pinch[1].begun[1]);

        if (mode == 0 || mode == 2) {
            /* ROTATE starts on bg, then stray PINCH CANCEL arrives -> bg must NOT get orphan PINCH CANCEL. */
            tt_pad_(LNV_EVENT_GESTURE_ROTATE, LNV_GESTURE_BEGIN, cx, cy, 0.0f);
            tt_pad_(LNV_EVENT_GESTURE_PINCH, LNV_GESTURE_CANCEL, cx, cy, 1.0f);
            tt_pad_(LNV_EVENT_GESTURE_ROTATE, LNV_GESTURE_END, cx, cy, 0.0f);
            tt_frame_(TT_FRAME_60);
            LNV_CHECK_EQ_U64(tt_count_(LNV_UI_EVENT_PINCH), 0u);
        } else {
            /* ROTATE starts on bg, then PINCH UPDATE + END arrive -> bg's first PINCH must be BEGIN, never UPDATE. */
            tt_pad_(LNV_EVENT_GESTURE_ROTATE, LNV_GESTURE_BEGIN, cx, cy, 0.0f);
            tt_pad_(LNV_EVENT_GESTURE_PINCH, LNV_GESTURE_UPDATE, cx, cy, 1.5f);
            tt_pad_(LNV_EVENT_GESTURE_PINCH, LNV_GESTURE_END, cx, cy, 1.0f);
            tt_pad_(LNV_EVENT_GESTURE_ROTATE, LNV_GESTURE_END, cx, cy, 0.0f);
            tt_frame_(TT_FRAME_60);
            LNV_CHECK_EQ_U64(tt_count_(LNV_UI_EVENT_PINCH), 2u);
            for (i = 0u; i < tt_.heard; ++i) {
                if (tt_.log[i].type == LNV_UI_EVENT_PINCH) {
                    LNV_CHECK_EQ_U64(tt_.log[i].phase, LNV_GESTURE_BEGIN);
                    break;
                }
            }
        }

        lnv_node_destroy(tt_.ui, pop);
        LNV_CHECK_EQ_INT(tt_settle_(), 0);
        tt_close_();
    }
}

LNV_TEST_SUITE(ui_touch) = {
    {"ui.touch.drag_scrolls", test_touch_drag_scrolls},
    {"ui.touch.tap_is_a_click", test_touch_tap_is_a_click},
    {"ui.touch.glide_curve", test_touch_glide_curve},
    {"ui.touch.speed", test_touch_speed},
    {"ui.touch.strange_times", test_touch_strange_times},
    {"ui.touch.over_the_end", test_touch_over_the_end},
    {"ui.touch.glide_into_the_end", test_touch_glide_into_the_end},
    {"ui.touch.reduced_motion", test_touch_reduced_motion},
    {"ui.touch.press_stops_the_glide", test_touch_press_stops_the_glide},
    {"ui.touch.others_take_over", test_touch_others_take_over},
    {"ui.touch.nested", test_touch_nested},
    {"ui.touch.axes", test_touch_axes},
    {"ui.touch.widgets_on_their_axis", test_touch_widgets_on_their_axis},
    {"ui.touch.application_keeps_the_drag", test_touch_application_keeps_the_drag},
    {"ui.touch.lifted_nowhere", test_touch_lifted_nowhere},
    {"ui.touch.nobody_takes_it", test_touch_nobody_takes_it},
    {"ui.touch.what_it_is_on_goes", test_touch_what_it_is_on_goes},
    {"ui.touch.long_press", test_touch_long_press},
    {"ui.touch.extended_view_holds", test_touch_extended_view_holds},
    {"ui.touch.text_area", test_touch_text_area},
    {"ui.touch.second_finger", test_touch_second_finger},
    {"ui.touch.pinch", test_touch_pinch},
    {"ui.touch.rotate", test_touch_rotate},
    {"ui.touch.pinch_takes_the_scroll", test_touch_pinch_takes_the_scroll},
    {"ui.touch.pinch_target_leaves", test_touch_pinch_target_leaves},
    {"ui.touch.pinch_on_the_way", test_touch_pinch_on_the_way},
    {"ui.touch.pinch_without_a_pair", test_touch_pinch_without_a_pair},
    {"ui.touch.touchpad", test_touch_touchpad},
    {"ui.touch.custom_widget_pinch", test_touch_custom_widget_pinch},
    {"ui.touch.swipe", test_touch_swipe},
    {"ui.touch.targets", test_touch_targets},
    {"ui.touch.targets_of_popups_and_parts", test_touch_targets_of_popups_and_parts},
    {"ui.touch.lists", test_touch_lists},
    {"ui.touch.lists_sideways_and_grid", test_touch_lists_sideways_and_grid},
    {"ui.touch.table", test_touch_table},
    {"ui.touch.tree", test_touch_tree},
    {"ui.touch.property_grid", test_touch_property_grid},
    {"ui.touch.over_the_end_is_drawn", test_touch_over_the_end_is_drawn},
    {"ui.touch.combo_box_and_menu", test_touch_combo_box_and_menu},
    {"ui.touch.interruptions", test_touch_interruptions},
    {"ui.touch.many_fingers", test_touch_many_fingers},
    {"ui.touch.controls_let_go", test_touch_controls_let_go},
    {"ui.touch.lifted_while_others_scroll", test_touch_lifted_while_others_scroll},
    {"ui.touch.stopped_beyond_the_end", test_touch_stopped_beyond_the_end},
    {"ui.touch.no_memory_when_steady", test_touch_no_memory_when_steady},
    {"ui.touch.pen_is_no_finger", test_touch_pen_is_no_finger},
    {"ui.touch.scroll_bar", test_touch_scroll_bar},
    {"ui.touch.tabs_and_docks", test_touch_tabs_and_docks},
    {"ui.touch.second_viewport", test_touch_second_viewport},
    {"ui.touch.drag_and_drop", test_touch_drag_and_drop},
    {"ui.touch.drag_ends_other_pans", test_touch_drag_ends_other_pans},
    {"ui.touch.reorder_rows", test_touch_reorder_rows},
    {"ui.touch.reorder_tabs", test_touch_reorder_tabs},
    {"ui.touch.with_the_keyboard_open", test_touch_with_the_keyboard_open},
    {"ui.touch.with_the_tree_moved", test_touch_with_the_tree_moved},
    {"ui.touch.draws_by_the_insets", test_touch_draws_by_the_insets},
    {"ui.touch.custom_widget_at_once", test_touch_custom_widget_at_once},
    {"ui.touch.more_axes", test_touch_more_axes},
    {"ui.touch.no_swipe_no_click", test_touch_no_swipe_no_click},
    {"ui.touch.event_names", test_touch_event_names},
    {"ui.touch.touch_drag_read_only", test_touch_drag_read_only},
    {"ui.touch.pinch_rotate_refuse_one_keeps_other", test_touch_pinch_rotate_refuse_one_keeps_other},
    {"ui.touch.child_removed_moves_touch_hit_to_parent", test_touch_child_removed_moves_touch_hit_to_parent},
    {"ui.touch.tab_bar_scroll", test_touch_tab_bar_scroll},
    {"ui.touch.unclaimed_custom_pair_yields_to_pinch", test_touch_unclaimed_custom_pair_yields_to_pinch},
    {"ui.touch.pad_pinch_popup_closes_forgets_gesture", test_touch_pad_pinch_popup_closes_forgets_gesture},
};
LNV_TEST_SUITE_COUNT(ui_touch);
