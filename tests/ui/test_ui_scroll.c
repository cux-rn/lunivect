/*
 * Lunivect UI tests: how content moves when the wheel or an animated scroll function sends it, and scrollbars
 * (RFC-0037 §3 and §4).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lunivect/ui.h"
#include "lunivect/ui_pro.h"
#include "lunivect/ui_widgets.h"
#include "ui_derived.h"
#include "ui_internal.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#define SC_FRAME_60 16666667LL
#define SC_FRAME_144 6944444LL
#define SC_VIEW_W 200.0f
#define SC_VIEW_H 200.0f
#define SC_NOWHERE (-1.0e6f)

typedef struct ScAlloc_ {
    uint32_t calls;
} ScAlloc_;

static void *sc_alloc_(void *user, size_t size, size_t align)
{
    ((ScAlloc_ *)user)->calls++;
    return lnv_alloc(lnv_default_allocator(), size, align);
}

static void *sc_realloc_(void *user, void *ptr, size_t old_size, size_t new_size, size_t align)
{
    ((ScAlloc_ *)user)->calls++;
    return lnv_realloc(lnv_default_allocator(), ptr, old_size, new_size, align);
}

static void sc_free_(void *user, void *ptr, size_t size, size_t align)
{
    LNV_UNUSED(user);
    lnv_free(lnv_default_allocator(), ptr, size, align);
}

typedef struct ScRig_ {
    ScAlloc_ mem;
    LnvAllocator alloc;
    LnvContext *ctx;
    LnvUi *ui;
    LnvNode view;     /* a ScrollView of 200 x 200 at the top left */
    LnvNode content;  /* a Column as tall as asked for */
    LnvNode stop_at;  /* what sc_on_scroll_ acts on */
    int act;          /* 1: scroll_to(0), 2: destroy the view, in the first onScroll; 3: put the offset into the store, in each */
    LnvStore *store;
    int64_t t;
    float scale;
    uint32_t events;
    float moved;      /* sum of the deltas */
    float last;       /* the last offset that was reported */
} ScRig_;

static void sc_on_scroll_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    ScRig_ *g = (ScRig_ *)user;
    const LnvScrollEventArgs *sa = (const LnvScrollEventArgs *)ev->args;
    int act = g->act;
    g->events++;
    g->moved += sa->delta.y;
    g->last = sa->offset.y;
    g->act = 0;
    if (act == 1) LNV_CHECK_OK(lnv_scroll_view_scroll_to(ui, g->stop_at, lnv_vec2(0.0f, 0.0f), false));
    if (act == 2) lnv_node_destroy(ui, g->stop_at);
    if (act == 3) { /* every time: the way back of a binding, made by hand */
        LnvValue v;
        memset(&v, 0, sizeof(v));
        v.type = LNV_VALUE_POINT;
        v.u.vec2 = sa->offset;
        LNV_CHECK_OK(lnv_store_set(g->store, "offset", &v));
        g->act = act;
    }
}

static void sc_frame_(ScRig_ *g, int64_t dt)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    g->t += dt;
    fi.time_ns = g->t;
    fi.width = 400.0f;
    fi.height = 300.0f;
    fi.content_scale = g->scale;
    LNV_CHECK_OK(lnv_ui_begin_frame(g->ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(g->ui));
}

static bool sc_open_(ScRig_ *g, float content_h)
{
    LnvContextDesc cd = lnv_context_desc_default();
    memset(g, 0, sizeof(*g));
    g->alloc = lnv_allocator_init();
    g->alloc.alloc = sc_alloc_;
    g->alloc.realloc = sc_realloc_;
    g->alloc.free = sc_free_;
    g->alloc.user = &g->mem;
    cd.allocator = &g->alloc;
    g->scale = 1.0f;
    g->t = 1000000000LL;
    if (lnv_context_create(&cd, &g->ctx) != LNV_OK) return false;
    if (lnv_ui_create(g->ctx, NULL, &g->ui) != LNV_OK) return false;
    if (lnv_ui_register_builtin_widgets(g->ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED) != LNV_OK) {
        return false;
    }
    LNV_CHECK_OK(lnv_node_create(g->ui, LNV_WIDGET_SCROLL_VIEW, &g->view));
    LNV_CHECK_OK(lnv_node_set_length(g->ui, g->view, LNV_PROP_WIDTH, lnv_length_dp(SC_VIEW_W)));
    LNV_CHECK_OK(lnv_node_set_length(g->ui, g->view, LNV_PROP_HEIGHT, lnv_length_dp(SC_VIEW_H)));
    LNV_CHECK_OK(lnv_node_set_enum(g->ui, g->view, LNV_PROP_H_ALIGN, 1u));
    LNV_CHECK_OK(lnv_node_set_enum(g->ui, g->view, LNV_PROP_V_ALIGN, 1u));
    LNV_CHECK_OK(lnv_node_set_bool(g->ui, g->view, LNV_PROP_SMOOTH_SCROLL, true));
    /* Overlay bars ask for frames of their own while they fade. */
    LNV_CHECK_OK(lnv_node_set_enum(g->ui, g->view, LNV_PROP_SCROLL_BAR_STYLE, LNV_PROP_SCROLL_BAR_STYLE_CLASSIC));
    LNV_CHECK_OK(lnv_node_create(g->ui, LNV_WIDGET_COLUMN, &g->content));
    LNV_CHECK_OK(lnv_node_set_length(g->ui, g->content, LNV_PROP_HEIGHT, lnv_length_dp(content_h)));
    LNV_CHECK_OK(lnv_node_append(g->ui, g->view, g->content));
    LNV_CHECK_OK(lnv_node_append(g->ui, lnv_ui_root(g->ui), g->view));
    LNV_CHECK_OK(lnv_node_on(g->ui, g->view, LNV_UI_EVENT_SCROLL, 0u, sc_on_scroll_, g, NULL));
    g->stop_at = g->view;
    sc_frame_(g, 0);
    return true;
}

static void sc_close_(ScRig_ *g)
{
    lnv_ui_destroy(g->ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(g->ctx), 0u);
    lnv_context_destroy(g->ctx);
}

static float sc_at_(const ScRig_ *g, LnvNode node)
{
    LnvValue v;
    LNV_CHECK_OK(lnv_node_get(g->ui, node, LNV_PROP_SCROLL_OFFSET, &v));
    return v.u.vec2.y;
}

/* `y` notches, negative = down, for the next frame. 48 DIP each. */
static void sc_wheel_(ScRig_ *g, float y, uint32_t flags)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_POINTER_WHEEL;
    ev.timestamp_ns = g->t;
    ev.u.pointer.x = 20.0f;
    ev.u.pointer.y = 20.0f;
    ev.u.pointer.wheel_y = y;
    ev.u.pointer.wheel_flags = flags;
    ev.u.pointer.wheel_unit_dip = (flags & LNV_WHEEL_PRECISE) != 0u ? 1.0f : 48.0f;
    LNV_CHECK_OK(lnv_ui_push_event(g->ui, &ev));
}

static void sc_key_(ScRig_ *g, LnvKey key)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_KEY_DOWN;
    ev.timestamp_ns = g->t;
    ev.u.key.key = key;
    LNV_CHECK_OK(lnv_ui_push_event(g->ui, &ev));
}

/* Frames until nothing moves any more. */
static int sc_settle_(ScRig_ *g, int64_t dt)
{
    int64_t deadline;
    int n = 0;
    do {
        sc_frame_(g, dt);
        n++;
    } while (n < 1000 && lnv_ui_needs_frame(g->ui, &deadline));
    LNV_CHECK(n < 1000);
    return n;
}

/* One notch: every frame gets closer, none goes too far, and it ends exactly where it should. */
static void test_wheel_glides(void)
{
    ScRig_ g;
    float prev = 0.0f;
    int64_t deadline;
    int i, frames = 0;

    LNV_REQUIRE(sc_open_(&g, 1000.0f));
    LNV_CHECK(!lnv_ui_needs_frame(g.ui, &deadline));
    sc_wheel_(&g, -1.0f, 0u);
    for (i = 0; i < 60; ++i) {
        float at;
        sc_frame_(&g, SC_FRAME_60);
        at = sc_at_(&g, g.view);
        if (i == 0) LNV_CHECK(at > 0.0f && at < 24.0f); /* not a frame late, and not a jump */
        LNV_CHECK(at >= prev && at <= 48.0f);
        LNV_CHECK(at == floorf(at));
        LNV_CHECK_EQ_INT((int)g.events, (at > prev ? 1 : 0));
        LNV_CHECK_NEAR(g.moved, at > prev ? at - prev : 0.0f, 1e-3f);
        g.events = 0u;
        g.moved = 0.0f;
        prev = at;
        if (!lnv_ui_needs_frame(g.ui, &deadline)) break;
        frames++;
    }
    LNV_CHECK_NEAR(prev, 48.0f, 0.0f);
    LNV_CHECK(frames >= 6 && frames <= 24); /* 0.1 s to 0.4 s */
    sc_close_(&g);
}

/* The path does not depend on how often it is looked at. */
static void test_same_path_at_60_and_144_hz(void)
{
    static ScRig_ a, b;
    int i, j;
    LNV_REQUIRE(sc_open_(&a, 100000.0f));
    LNV_REQUIRE(sc_open_(&b, 100000.0f));
    a.scale = b.scale = 8.0f; /* rounding to pixels hides less */
    sc_frame_(&a, 0);
    sc_frame_(&b, 0);
    for (i = 0; i < 40; ++i) {
        if (i == 0 || i == 3 || i == 5 || i == 20) {
            sc_wheel_(&a, i == 20 ? 2.0f : -1.0f, 0u);
            sc_wheel_(&b, i == 20 ? 2.0f : -1.0f, 0u);
        }
        /* The same event is seen first by frames at the same time, then come more frames in between. */
        sc_frame_(&a, 0);
        sc_frame_(&b, 0);
        sc_frame_(&a, 5 * SC_FRAME_144);
        for (j = 0; j < 5; ++j) sc_frame_(&b, SC_FRAME_144);
        LNV_CHECK_NEAR(sc_at_(&a, a.view), sc_at_(&b, b.view), 0.26f);
    }
    LNV_CHECK_NEAR(sc_at_(&a, a.view), 48.0f, 0.0f);
    LNV_CHECK_NEAR(sc_at_(&b, b.view), 48.0f, 0.0f);
    sc_close_(&a);
    sc_close_(&b);
}

/* More notches while it is moving: all of them count, and the speed does not drop in between. */
static void test_more_notches_keep_the_speed(void)
{
    ScRig_ g;
    float at[9];
    int i;
    LNV_REQUIRE(sc_open_(&g, 100000.0f));
    sc_wheel_(&g, -1.0f, 0u);
    at[0] = 0.0f;
    for (i = 1; i < 9; ++i) {
        if (i == 4) sc_wheel_(&g, -1.0f, 0u);
        sc_frame_(&g, SC_FRAME_60);
        at[i] = sc_at_(&g, g.view);
    }
    LNV_CHECK(at[4] - at[3] > at[3] - at[2]);
    (void)sc_settle_(&g, SC_FRAME_60);
    LNV_CHECK_NEAR(sc_at_(&g, g.view), 96.0f, 0.0f);

    /* Back again before it has arrived: it turns round and ends where the sum of the notches is. */
    sc_wheel_(&g, -2.0f, 0u);
    for (i = 0; i < 4; ++i) sc_frame_(&g, SC_FRAME_60);
    sc_wheel_(&g, 3.0f, 0u);
    (void)sc_settle_(&g, SC_FRAME_60);
    LNV_CHECK_NEAR(sc_at_(&g, g.view), 48.0f, 0.0f);
    sc_close_(&g);
}

/* Turning round close to the end: the speed must not carry the content past it. */
static void test_never_past_the_end(void)
{
    ScRig_ g;
    int i;
    LNV_REQUIRE(sc_open_(&g, 400.0f)); /* 200 to scroll */
    g.scale = 1.5f;
    LNV_CHECK_OK(lnv_scroll_view_scroll_to(g.ui, g.view, lnv_vec2(0.0f, 100.0f), false));
    sc_wheel_(&g, -8.0f, 0u);
    for (i = 0; i < 7; ++i) sc_frame_(&g, SC_FRAME_60);
    LNV_CHECK(sc_at_(&g, g.view) > 150.0f);
    sc_wheel_(&g, 0.1f, 0u);
    for (i = 0; i < 40; ++i) {
        float px;
        sc_frame_(&g, SC_FRAME_144);
        px = sc_at_(&g, g.view) * 1.5f;
        LNV_CHECK(sc_at_(&g, g.view) <= 200.0f);
        if (i < 5) LNV_CHECK_NEAR(px, floorf(px + 0.5f), 1e-3f); /* whole pixels on the way */
    }
    LNV_CHECK_NEAR(sc_at_(&g, g.view), 195.2f, 1e-3f); /* the end, then 4.8 back */
    sc_close_(&g);
}

/* A touchpad moves the content by what it says, at once, and takes over from the wheel. */
static void test_touchpad_is_direct(void)
{
    ScRig_ g;
    float at;
    int64_t deadline;
    LNV_REQUIRE(sc_open_(&g, 1000.0f));
    sc_wheel_(&g, -10.0f, LNV_WHEEL_PRECISE);
    sc_wheel_(&g, -7.0f, LNV_WHEEL_PRECISE);
    sc_frame_(&g, SC_FRAME_60);
    LNV_CHECK_NEAR(sc_at_(&g, g.view), 17.0f, 0.0f);
    LNV_CHECK_EQ_INT((int)g.events, 1);
    LNV_CHECK_NEAR(g.moved, 17.0f, 0.0f);
    LNV_CHECK(!lnv_ui_needs_frame(g.ui, &deadline));

    sc_wheel_(&g, -1.0f, 0u);
    sc_frame_(&g, SC_FRAME_60);
    sc_frame_(&g, SC_FRAME_60);
    at = sc_at_(&g, g.view);
    LNV_CHECK(at > 17.0f && at < 65.0f);
    sc_wheel_(&g, -2.0f, LNV_WHEEL_PRECISE);
    sc_frame_(&g, SC_FRAME_60);
    LNV_CHECK_NEAR(sc_at_(&g, g.view), at + 2.0f, 0.0f);
    LNV_CHECK(!lnv_ui_needs_frame(g.ui, &deadline));
    sc_close_(&g);
}

/* An app can turn it off, and it is off while the system wants less motion. */
static void test_direct_without_smooth_scroll(void)
{
    ScRig_ g;
    LnvAnimDriver *driver;
    LNV_REQUIRE(sc_open_(&g, 1000.0f));
    LNV_CHECK_OK(lnv_node_set_bool(g.ui, g.view, LNV_PROP_SMOOTH_SCROLL, false));
    sc_wheel_(&g, -1.0f, 0u);
    sc_wheel_(&g, -1.0f, 0u);
    sc_frame_(&g, SC_FRAME_60);
    LNV_CHECK_NEAR(sc_at_(&g, g.view), 96.0f, 0.0f);
    LNV_CHECK_EQ_INT((int)g.events, 1);

    LNV_CHECK_OK(lnv_node_set_bool(g.ui, g.view, LNV_PROP_SMOOTH_SCROLL, true));
    driver = lnv_ui_anim_driver(g.ui);
    LNV_REQUIRE(driver != NULL);
    lnv_anim_driver_set_reduced_motion(driver, true);
    sc_wheel_(&g, 1.0f, 0u);
    sc_frame_(&g, SC_FRAME_60);
    LNV_CHECK_NEAR(sc_at_(&g, g.view), 48.0f, 0.0f);
    LNV_CHECK_OK(lnv_scroll_view_scroll_to(g.ui, g.view, lnv_vec2(0.0f, 0.0f), true));
    LNV_CHECK_NEAR(sc_at_(&g, g.view), 0.0f, 0.0f);
    sc_close_(&g);
}

/* The inner view keeps the wheel until its target is at the end, not until it is seen there. */
static void test_outer_view_waits_for_the_target(void)
{
    ScRig_ g;
    LnvNode outer = {0}, col = {0}, rest = {0};
    LNV_REQUIRE(sc_open_(&g, 248.0f)); /* 48 to scroll: one notch */
    LNV_CHECK_OK(lnv_node_create(g.ui, LNV_WIDGET_SCROLL_VIEW, &outer));
    LNV_CHECK_OK(lnv_node_set_bool(g.ui, outer, LNV_PROP_SMOOTH_SCROLL, false));
    LNV_CHECK_OK(lnv_node_create(g.ui, LNV_WIDGET_COLUMN, &col));
    LNV_CHECK_OK(lnv_node_create(g.ui, LNV_WIDGET_STACK, &rest));
    LNV_CHECK_OK(lnv_node_set_length(g.ui, rest, LNV_PROP_HEIGHT, lnv_length_dp(1000.0f)));
    LNV_CHECK_OK(lnv_node_detach(g.ui, g.view));
    LNV_CHECK_OK(lnv_node_append(g.ui, col, g.view));
    LNV_CHECK_OK(lnv_node_append(g.ui, col, rest));
    LNV_CHECK_OK(lnv_node_append(g.ui, outer, col));
    LNV_CHECK_OK(lnv_node_append(g.ui, lnv_ui_root(g.ui), outer));
    sc_frame_(&g, SC_FRAME_60);

    sc_wheel_(&g, -0.5f, 0u);
    sc_frame_(&g, SC_FRAME_60);
    sc_wheel_(&g, -0.5f, 0u);
    sc_frame_(&g, SC_FRAME_60);
    LNV_CHECK(sc_at_(&g, g.view) > 0.0f && sc_at_(&g, g.view) < 40.0f);
    LNV_CHECK_NEAR(sc_at_(&g, outer), 0.0f, 0.0f);
    sc_wheel_(&g, -0.25f, 0u);
    sc_frame_(&g, SC_FRAME_60);
    LNV_CHECK(sc_at_(&g, g.view) < 48.0f);
    LNV_CHECK_NEAR(sc_at_(&g, outer), 12.0f, 0.0f);
    (void)sc_settle_(&g, SC_FRAME_60);
    LNV_CHECK_NEAR(sc_at_(&g, g.view), 48.0f, 0.0f);
    LNV_CHECK_NEAR(sc_at_(&g, outer), 12.0f, 0.0f);
    sc_close_(&g);
}

/* scroll_to(animate) uses the same motion and raises onScroll; anything direct ends it. */
static void test_functions_and_property(void)
{
    ScRig_ g;
    LnvValue v;
    int64_t deadline;
    float at;

    LNV_REQUIRE(sc_open_(&g, 1000.0f));
    LNV_CHECK_OK(lnv_node_set_bool(g.ui, g.view, LNV_PROP_SMOOTH_SCROLL, false)); /* that is for the wheel */
    g.t += 5000000000LL; /* nothing has been drawn for a while: that time does not count */
    LNV_CHECK_OK(lnv_scroll_view_scroll_to(g.ui, g.view, lnv_vec2(0.0f, 300.0f), true));
    LNV_CHECK(lnv_ui_needs_frame(g.ui, &deadline));
    LNV_CHECK_NEAR(sc_at_(&g, g.view), 0.0f, 0.0f);
    sc_frame_(&g, SC_FRAME_60);
    LNV_CHECK(sc_at_(&g, g.view) > 0.0f && sc_at_(&g, g.view) < 100.0f);
    (void)sc_settle_(&g, SC_FRAME_60);
    LNV_CHECK_NEAR(sc_at_(&g, g.view), 300.0f, 0.0f);
    LNV_CHECK(g.events >= 6u);
    LNV_CHECK_NEAR(g.moved, 300.0f, 1e-3f);
    LNV_CHECK_NEAR(g.last, 300.0f, 0.0f);

    LNV_CHECK_OK(lnv_scroll_view_scroll_to(g.ui, g.view, lnv_vec2(0.0f, 0.0f), true));
    sc_frame_(&g, SC_FRAME_60);
    sc_frame_(&g, SC_FRAME_60);
    LNV_CHECK_OK(lnv_scroll_view_scroll_to(g.ui, g.view, lnv_vec2(0.0f, 500.0f), false));
    LNV_CHECK_NEAR(sc_at_(&g, g.view), 500.0f, 0.0f);
    sc_frame_(&g, SC_FRAME_60);
    LNV_CHECK_NEAR(sc_at_(&g, g.view), 500.0f, 0.0f);
    LNV_CHECK(!lnv_ui_needs_frame(g.ui, &deadline));

    /* The property written by the app: the same, but without onScroll. */
    LNV_CHECK_OK(lnv_scroll_view_scroll_to(g.ui, g.view, lnv_vec2(0.0f, 0.0f), true));
    sc_frame_(&g, SC_FRAME_60);
    g.events = 0u;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_POINT;
    v.u.vec2 = lnv_vec2(0.0f, 200.0f);
    LNV_CHECK_OK(lnv_node_set(g.ui, g.view, LNV_PROP_SCROLL_OFFSET, &v));
    sc_frame_(&g, SC_FRAME_60);
    LNV_CHECK_NEAR(sc_at_(&g, g.view), 200.0f, 0.0f);
    LNV_CHECK_EQ_INT((int)g.events, 0);
    LNV_CHECK(!lnv_ui_needs_frame(g.ui, &deadline));

    /* The app animates the property itself when the wheel comes: it goes on from there. */
    v.u.vec2 = lnv_vec2(0.0f, 600.0f);
    LNV_CHECK_OK(lnv_node_animate_to(g.ui, g.view, LNV_PROP_SCROLL_OFFSET, &v, 1000000000LL,
                                     lnv_easing_preset(LNV_EASE_LINEAR), NULL));
    sc_frame_(&g, 100000000LL);
    sc_frame_(&g, 400000000LL);
    at = sc_at_(&g, g.view);
    LNV_CHECK(at > 300.0f && at < 500.0f);
    sc_wheel_(&g, -1.0f, 0u);
    sc_frame_(&g, 0);
    LNV_CHECK_NEAR(sc_at_(&g, g.view), at + 48.0f, 0.01f);
    (void)sc_settle_(&g, SC_FRAME_60);
    LNV_CHECK_NEAR(sc_at_(&g, g.view), at + 48.0f, 0.01f);
    sc_close_(&g);
}

/* What a two-way binding sends back is what the motion has written, and no reason to stop. */
static void test_two_way_binding_does_not_stop_it(void)
{
    ScRig_ g;
    LnvStore *store = NULL;
    LnvStoreDesc sd = lnv_store_desc_default();
    LnvBindingDesc bd = lnv_binding_desc_default();
    LnvValue v;
    LNV_REQUIRE(sc_open_(&g, 1000.0f));
    LNV_REQUIRE(lnv_store_create(g.ctx, &sd, &store) == LNV_OK);
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_POINT;
    LNV_CHECK_OK(lnv_store_set(store, "offset", &v));
    bd.model = lnv_store_model(store);
    bd.path = "offset";
    bd.mode = LNV_BINDING_TWO_WAY;
    LNV_CHECK_OK(lnv_node_bind(g.ui, g.view, LNV_PROP_SCROLL_OFFSET, &bd, NULL));
    sc_frame_(&g, SC_FRAME_60);
    sc_wheel_(&g, -2.0f, 0u);
    (void)sc_settle_(&g, SC_FRAME_60);
    LNV_CHECK_NEAR(sc_at_(&g, g.view), 96.0f, 0.0f);
    LNV_CHECK_OK(lnv_store_get(store, "offset", &v));
    LNV_CHECK_NEAR(v.u.vec2.y, 96.0f, 0.0f);
    /* The model itself changing is. */
    sc_wheel_(&g, -2.0f, 0u);
    sc_frame_(&g, SC_FRAME_60);
    v.u.vec2 = lnv_vec2(0.0f, 10.0f);
    LNV_CHECK_OK(lnv_store_set(store, "offset", &v));
    (void)sc_settle_(&g, SC_FRAME_60);
    LNV_CHECK_NEAR(sc_at_(&g, g.view), 10.0f, 0.0f);

    /* A binding from the model only, and an app that stores what onScroll tells. */
    LNV_CHECK_OK(lnv_node_clear(g.ui, g.view, LNV_PROP_SCROLL_OFFSET));
    bd.mode = LNV_BINDING_ONE_WAY;
    LNV_CHECK_OK(lnv_node_bind(g.ui, g.view, LNV_PROP_SCROLL_OFFSET, &bd, NULL));
    sc_frame_(&g, SC_FRAME_60);
    LNV_CHECK_NEAR(sc_at_(&g, g.view), 10.0f, 0.0f);
    g.store = store;
    g.act = 3;
    sc_wheel_(&g, -2.0f, 0u);
    (void)sc_settle_(&g, SC_FRAME_60);
    LNV_CHECK_NEAR(sc_at_(&g, g.view), 106.0f, 0.0f);
    lnv_ui_destroy(g.ui);
    lnv_store_destroy(store);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(g.ctx), 0u);
    lnv_context_destroy(g.ctx);
}

/* Handlers of onScroll may scroll themselves, or take the view away. */
static void test_handlers_may_interfere(void)
{
    ScRig_ g;
    int64_t deadline;
    LNV_REQUIRE(sc_open_(&g, 1000.0f));
    sc_wheel_(&g, -2.0f, 0u);
    sc_frame_(&g, SC_FRAME_60);
    g.act = 1;
    sc_frame_(&g, SC_FRAME_60);
    LNV_CHECK_NEAR(sc_at_(&g, g.view), 0.0f, 0.0f);
    sc_frame_(&g, SC_FRAME_60);
    LNV_CHECK_NEAR(sc_at_(&g, g.view), 0.0f, 0.0f);
    LNV_CHECK(!lnv_ui_needs_frame(g.ui, &deadline));

    sc_wheel_(&g, -2.0f, 0u);
    g.act = 2;
    (void)sc_settle_(&g, SC_FRAME_60);
    LNV_CHECK(!lnv_node_is_valid(g.ui, g.view));
    LNV_CHECK(!lnv_ui_needs_frame(g.ui, &deadline));

    /* The same while a node is brought into view, which goes on to the views around. */
    sc_close_(&g);
    LNV_REQUIRE(sc_open_(&g, 1000.0f));
    {
        LnvNode outer = {0}, col = {0}, space = {0}, above = {0}, leaf = {0};
        LNV_CHECK_OK(lnv_node_create(g.ui, LNV_WIDGET_SCROLL_VIEW, &outer));
        LNV_CHECK_OK(lnv_node_create(g.ui, LNV_WIDGET_STACK, &leaf));
        LNV_CHECK_OK(lnv_node_set_length(g.ui, leaf, LNV_PROP_HEIGHT, lnv_length_dp(20.0f)));
        LNV_CHECK_OK(lnv_node_create(g.ui, LNV_WIDGET_STACK, &space));
        LNV_CHECK_OK(lnv_node_set_length(g.ui, space, LNV_PROP_HEIGHT, lnv_length_dp(700.0f)));
        LNV_CHECK_OK(lnv_node_append(g.ui, g.content, space));
        LNV_CHECK_OK(lnv_node_append(g.ui, g.content, leaf));
        LNV_CHECK_OK(lnv_node_detach(g.ui, g.view));
        LNV_CHECK_OK(lnv_node_create(g.ui, LNV_WIDGET_COLUMN, &col));
        LNV_CHECK_OK(lnv_node_create(g.ui, LNV_WIDGET_STACK, &above));
        LNV_CHECK_OK(lnv_node_set_length(g.ui, above, LNV_PROP_HEIGHT, lnv_length_dp(500.0f)));
        LNV_CHECK_OK(lnv_node_append(g.ui, col, above));
        LNV_CHECK_OK(lnv_node_append(g.ui, col, g.view));
        LNV_CHECK_OK(lnv_node_append(g.ui, outer, col));
        LNV_CHECK_OK(lnv_node_append(g.ui, lnv_ui_root(g.ui), outer));
        sc_frame_(&g, SC_FRAME_60);
        g.act = 2;
        (void)lnv_node_scroll_into_view(g.ui, leaf, false);
        LNV_CHECK(!lnv_node_is_valid(g.ui, g.view));
        LNV_CHECK_NEAR(sc_at_(&g, outer), 400.0f, 0.5f);
        sc_frame_(&g, SC_FRAME_60);
    }

    /* Destroyed by something else in the middle. */
    sc_close_(&g);
    LNV_REQUIRE(sc_open_(&g, 1000.0f));
    sc_wheel_(&g, -2.0f, 0u);
    sc_frame_(&g, SC_FRAME_60);
    lnv_node_destroy(g.ui, g.view);
    (void)sc_settle_(&g, SC_FRAME_60);
    LNV_CHECK(!lnv_ui_needs_frame(g.ui, &deadline));
    sc_close_(&g);
}

/* The content gets shorter on the way: it stops at the new end and does not ask for frames for ever. */
static void test_content_gets_shorter(void)
{
    ScRig_ g;
    uint32_t calls;
    int i;
    LNV_REQUIRE(sc_open_(&g, 1000.0f));
    LNV_CHECK_OK(lnv_scroll_view_scroll_to(g.ui, g.view, lnv_vec2(0.0f, 800.0f), true));
    for (i = 0; i < 5; ++i) sc_frame_(&g, SC_FRAME_60);
    LNV_CHECK_OK(lnv_node_set_length(g.ui, g.content, LNV_PROP_HEIGHT, lnv_length_dp(700.0f)));
    (void)sc_settle_(&g, SC_FRAME_60);
    LNV_CHECK_NEAR(lnv_node_window_bounds(g.ui, g.content).y, -500.0f, 0.0f);
    sc_wheel_(&g, 1.0f, 0u);
    (void)sc_settle_(&g, SC_FRAME_60);
    LNV_CHECK_NEAR(lnv_node_window_bounds(g.ui, g.content).y, -452.0f, 0.0f);

    /* No frame of a motion allocates. */
    for (i = 0; i < 4; ++i) {
        sc_wheel_(&g, i < 2 ? 3.0f : -3.0f, 0u);
        (void)sc_settle_(&g, SC_FRAME_60);
    }
    calls = g.mem.calls;
    for (i = 0; i < 4; ++i) {
        sc_wheel_(&g, i < 2 ? 3.0f : -3.0f, 0u);
        (void)sc_settle_(&g, SC_FRAME_60);
    }
    LNV_CHECK_EQ_INT((int)(g.mem.calls - calls), 0);
    sc_close_(&g);
}

/* ==== ListView ================================================================================ */

typedef struct ScList_ {
    LnvListModel base;
    uint32_t count;
    uint32_t above;   /* rows that were added before the first one */
    LnvListModelChangedFn changed;
    void *changed_user;
} ScList_;

static uint32_t sc_list_count_(const LnvListModel *m)
{
    return ((const ScList_ *)m)->count;
}

static uint64_t sc_list_key_(const LnvListModel *m, uint32_t index)
{
    return 1000u + (uint64_t)index - ((const ScList_ *)m)->above;
}

static LnvResult sc_list_subscribe_(LnvListModel *m, LnvListModelChangedFn fn, void *user, uint64_t *out_token)
{
    ScList_ *l = (ScList_ *)m;
    l->changed = fn;
    l->changed_user = user;
    *out_token = 1u;
    return LNV_OK;
}

static void sc_list_unsubscribe_(LnvListModel *m, uint64_t token)
{
    LNV_UNUSED(token);
    ((ScList_ *)m)->changed = NULL;
}

static LnvResult sc_row_create_(LnvUi *ui, uint32_t view_type, void *user, LnvNode *out_item)
{
    LNV_UNUSED(view_type);
    LNV_UNUSED(user);
    return lnv_node_create(ui, LNV_WIDGET_STACK, out_item);
}

/* Row heights between 20 and 116; the list thinks that all are 32. */
static float sc_row_height_(uint32_t id)
{
    return 20.0f + (float)((id * 7u) % 25u) * 4.0f;
}

/* `user`: NULL, or the height that all rows have. */
static void sc_row_bind_(LnvUi *ui, LnvNode item, const LnvListModel *m, uint32_t index, void *user)
{
    uint32_t id = (uint32_t)sc_list_key_(m, index);
    float h = user != NULL ? *(const float *)user : sc_row_height_(id);
    (void)lnv_node_set_length(ui, item, LNV_PROP_HEIGHT, lnv_length_dp(h));
    lnv_node_set_user(ui, item, (void *)(uintptr_t)id);
}

/* Where the row that began as number `row` is shown, from the top of the list; SC_NOWHERE if it is not. */
static float sc_row_top_(const ScRig_ *g, LnvNode list, uint32_t row)
{
    LnvNode c = lnv_node_first_child(g->ui, list);
    while (c.id != 0u) {
        if (lnv_node_user(g->ui, c) == (void *)(uintptr_t)(1000u + row)) {
            return lnv_node_window_bounds(g->ui, c).y - lnv_node_window_bounds(g->ui, list).y;
        }
        c = lnv_node_next_sibling(g->ui, c);
    }
    return SC_NOWHERE;
}

typedef struct ScListRig_ {
    ScRig_ g;
    ScList_ model;
    LnvListModelVtbl vtbl;
    LnvNode list;
    float row_h;
} ScListRig_;

/* A list of `count` rows, 400 x 300; row_h 0: each has another height. */
static bool sc_list_open_(ScListRig_ *l, uint32_t count, float estimate, float row_h)
{
    LnvListViewDelegate del = lnv_list_view_delegate_default();
    memset(l, 0, sizeof(*l));
    l->vtbl.size = (uint32_t)sizeof(l->vtbl);
    l->vtbl.count = sc_list_count_;
    l->vtbl.item_key = sc_list_key_;
    l->vtbl.subscribe = sc_list_subscribe_;
    l->vtbl.unsubscribe = sc_list_unsubscribe_;
    l->model.base.vtbl = &l->vtbl;
    l->model.count = count;
    l->row_h = row_h;
    del.create_item = sc_row_create_;
    del.bind_item = sc_row_bind_;
    del.user = row_h > 0.0f ? &l->row_h : NULL;
    if (!sc_open_(&l->g, 100.0f)) return false;
    lnv_node_destroy(l->g.ui, l->g.view);
    LNV_CHECK_OK(lnv_node_create(l->g.ui, LNV_WIDGET_LIST_VIEW, &l->list));
    LNV_CHECK_OK(lnv_node_set_float(l->g.ui, l->list, LNV_PROP_ESTIMATED_ITEM_EXTENT, estimate));
    LNV_CHECK_OK(lnv_node_set_bool(l->g.ui, l->list, LNV_PROP_SMOOTH_SCROLL, true));
    LNV_CHECK_OK(lnv_node_append(l->g.ui, lnv_ui_root(l->g.ui), l->list));
    LNV_CHECK_OK(lnv_list_view_set_delegate(l->g.ui, l->list, &del));
    LNV_CHECK_OK(lnv_list_view_set_model(l->g.ui, l->list, &l->model.base));
    return true;
}

static void sc_list_close_(ScListRig_ *l)
{
    LNV_CHECK_OK(lnv_list_view_set_model(l->g.ui, l->list, NULL));
    sc_close_(&l->g);
}

static LnvResult sc_offset_(ScRig_ *g, LnvNode node, float x, float y)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_POINT;
    v.u.vec2 = lnv_vec2(x, y);
    return lnv_node_set(g->ui, node, LNV_PROP_SCROLL_OFFSET, &v);
}

/* Rows that are smaller than was guessed: the row that was asked for is there in the end, however it is aligned. */
static void test_list_arrives_at_smaller_rows(void)
{
    static const struct { float estimate, h; } k[] = {{80.0f, 40.0f}, {32.0f, 20.0f}, {120.0f, 28.0f}, {32.0f, 60.0f}};
    size_t c;
    uint32_t row, align, animate;
    for (c = 0u; c < sizeof(k) / sizeof(k[0]); ++c) {
        for (align = 0u; align <= LNV_LIST_SCROLL_END; ++align) {
            for (animate = 0u; animate < 2u; ++animate) {
                for (row = 20u; row < 960u; row += 187u) {
                    ScListRig_ l;
                    float at, want = align == LNV_LIST_SCROLL_START  ? 0.0f
                                     : align == LNV_LIST_SCROLL_CENTER ? 150.0f - 0.5f * k[c].h
                                                                       : 300.0f - k[c].h;
                    LNV_REQUIRE(sc_list_open_(&l, 1000u, k[c].estimate, k[c].h));
                    sc_frame_(&l.g, SC_FRAME_60);
                    LNV_CHECK_OK(lnv_list_view_scroll_to_index(l.g.ui, l.list, row, (LnvListScrollAlign)align, animate != 0u));
                    (void)sc_settle_(&l.g, SC_FRAME_60);
                    at = sc_row_top_(&l.g, l.list, row);
                    if (align == LNV_LIST_SCROLL_NEAREST) {
                        LNV_CHECK(at >= -1.0f && at + k[c].h <= 301.0f);
                    } else {
                        LNV_CHECK_NEAR(at, want, 1.0f);
                    }
                    if (!(fabsf(at - want) <= 1.0f) && align != LNV_LIST_SCROLL_NEAREST) {
                        (void)printf("  guess %.0f, height %.0f, align %u, row %u, animate %u\n", (double)k[c].estimate,
                                     (double)k[c].h, align, row, animate);
                    }
                    sc_list_close_(&l);
                }
            }
        }
    }
}

/* A jump far away, to rows that have not been measured: the list is where it was sent to, not further down by as much as
 * the rows there turn out to be higher. */
static void test_list_jumps_far(void)
{
    ScListRig_ l;
    LnvValue v;
    uint32_t from;
    for (from = 0u; from < 2u; ++from) {
        LNV_REQUIRE(sc_list_open_(&l, 2000u, 32.0f, 0.0f)); /* it has a border of 1 */
        LNV_CHECK_OK(lnv_list_view_scroll_to_index(l.g.ui, l.list, 1000u, LNV_LIST_SCROLL_START, false));
        (void)sc_settle_(&l.g, SC_FRAME_60);
        if (from == 1u) { /* and from there to a place where no row is known yet */
            float at, y = 32.0f * 400.0f + 5.0f, bottom = 1.0f;
            uint32_t i;
            LNV_CHECK_OK(sc_offset_(&l.g, l.list, 0.0f, y));
            (void)sc_settle_(&l.g, SC_FRAME_60);
            LNV_CHECK_OK(lnv_node_get(l.g.ui, l.list, LNV_PROP_SCROLL_OFFSET, &v));
            LNV_CHECK_NEAR(v.u.vec2.y, y, 0.0f);
            for (i = 380u; i < 410u; ++i) { /* without a gap */
                at = sc_row_top_(&l.g, l.list, i);
                if (at == SC_NOWHERE || at + sc_row_height_(1000u + i) <= 1.0f || at >= 299.0f) continue;
                LNV_CHECK(at <= bottom + 0.51f);
                bottom = at + sc_row_height_(1000u + i);
            }
            LNV_CHECK(bottom >= 299.0f);
        }
        LNV_CHECK_OK(sc_offset_(&l.g, l.list, 0.0f, 0.0f));
        sc_frame_(&l.g, SC_FRAME_60);
        LNV_CHECK_NEAR(sc_row_top_(&l.g, l.list, 0u), 1.0f, 0.0f);
        (void)sc_settle_(&l.g, SC_FRAME_60);
        LNV_CHECK_NEAR(sc_row_top_(&l.g, l.list, 0u), 1.0f, 0.0f);
        LNV_CHECK_OK(lnv_node_get(l.g.ui, l.list, LNV_PROP_SCROLL_OFFSET, &v));
        LNV_CHECK_NEAR(v.u.vec2.y, 0.0f, 0.0f);
        sc_list_close_(&l);
    }
}

typedef struct ScLast_ {
    uint32_t events;
    uint32_t at;  /* the event that is the last one of the motion */
    int act;      /* 1: writes the offset 0; 2: another motion, to row 3 */
    float after;  /* the offset behind that event */
} ScLast_;

static void sc_on_last_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    ScLast_ *s = (ScLast_ *)user;
    LnvValue v;
    if (++s->events != s->at) return;
    if (s->act == 1) {
        memset(&v, 0, sizeof(v));
        v.type = LNV_VALUE_POINT;
        LNV_CHECK_OK(lnv_node_set(ui, ev->current, LNV_PROP_SCROLL_OFFSET, &v));
    } else if (s->act == 2) {
        LNV_CHECK_OK(lnv_list_view_scroll_to_index(ui, ev->current, 3u, LNV_LIST_SCROLL_START, true));
    }
}

/* The list has just arrived, and a handler wants it to be elsewhere: that counts, not the row of before. */
static void test_list_handler_at_the_end(void)
{
    ScLast_ s;
    int act;
    memset(&s, 0, sizeof(s));
    for (act = 0; act < 3; ++act) {
        ScListRig_ l;
        float at;
        int n;
        s.at = s.events; /* counted without a handler that does something */
        s.events = 0u;
        s.act = act;
        LNV_REQUIRE(sc_list_open_(&l, 1000u, 80.0f, 40.0f));
        LNV_CHECK_OK(lnv_node_on(l.g.ui, l.list, LNV_UI_EVENT_SCROLL, 0u, sc_on_last_, &s, NULL));
        sc_frame_(&l.g, SC_FRAME_60);
        LNV_CHECK_OK(lnv_list_view_scroll_to_index(l.g.ui, l.list, 500u, LNV_LIST_SCROLL_START, true));
        for (n = 0; n < 200 && s.events < (act == 0 ? UINT32_MAX : s.at); ++n) sc_frame_(&l.g, SC_FRAME_60);
        at = sc_at_(&l.g, l.list);
        if (act == 1) {
            LNV_CHECK_NEAR(at, 0.0f, 0.0f);
        } else if (act == 2) {
            LNV_CHECK(at > 1000.0f); /* it goes back, and does not jump */
        }
        (void)sc_settle_(&l.g, SC_FRAME_60);
        if (act == 0) LNV_CHECK_NEAR(sc_row_top_(&l.g, l.list, 500u), 0.0f, 1.0f);
        if (act == 1) LNV_CHECK_NEAR(sc_at_(&l.g, l.list), 0.0f, 0.0f);
        if (act == 2) LNV_CHECK_NEAR(sc_row_top_(&l.g, l.list, 3u), 0.0f, 1.0f);
        sc_list_close_(&l);
    }
}

/* Rows that are much smaller than was guessed fill the list all the same, and then it is quiet. */
static void test_list_has_no_gap(void)
{
    static const struct { float estimate, h; } k[] = {{80.0f, 28.0f}, {200.0f, 28.0f}, {32.0f, 20.0f}};
    size_t c;
    for (c = 0u; c < sizeof(k) / sizeof(k[0]); ++c) {
        ScListRig_ l;
        uint32_t row;
        float end = 0.0f;
        LNV_REQUIRE(sc_list_open_(&l, 1000u, k[c].estimate, k[c].h));
        LNV_CHECK(sc_settle_(&l.g, SC_FRAME_60) < 20);
        LNV_CHECK_OK(sc_offset_(&l.g, l.list, 0.0f, 3000.0f));
        LNV_CHECK(sc_settle_(&l.g, SC_FRAME_60) < 20);
        for (row = 0u; row < 1000u; ++row) end = fmaxf(end, sc_row_top_(&l.g, l.list, row) + k[c].h);
        LNV_CHECK(end >= 300.0f && end < 5000.0f);

        /* As far as it goes: the last row is at the bottom, inside the border. */
        LNV_CHECK_OK(sc_offset_(&l.g, l.list, 0.0f, 1e6f));
        LNV_CHECK(sc_settle_(&l.g, SC_FRAME_60) < 20);
        LNV_CHECK_NEAR(sc_row_top_(&l.g, l.list, 999u) + k[c].h, 299.0f, 1.1f);

        /* Back by leaps, over rows that have not been measured; the view is full at its start, too. */
        for (row = 0u; row < 12u; ++row) {
            uint32_t i;
            float top = 1e9f;
            LNV_CHECK_OK(sc_offset_(&l.g, l.list, 0.0f, sc_at_(&l.g, l.list) - 777.0f));
            LNV_CHECK(sc_settle_(&l.g, SC_FRAME_60) < 20);
            for (i = 0u; i < 1000u; ++i) {
                float t = sc_row_top_(&l.g, l.list, i);
                if (t + k[c].h > 1.5f && t < top) top = t;
            }
            LNV_CHECK(top <= 1.5f);
        }
        sc_list_close_(&l);
    }
}

/* More rows fit than are laid out at a time. The rest stays empty, but the window comes to rest. */
static void test_list_of_tiny_rows_rests(void)
{
    ScListRig_ l;
    LNV_REQUIRE(sc_list_open_(&l, 9000u, 32.0f, 1.0f));
    LNV_CHECK_OK(lnv_node_set_length(l.g.ui, l.list, LNV_PROP_HEIGHT, lnv_length_dp(3000.0f)));
    LNV_CHECK_OK(lnv_node_set_length(l.g.ui, l.list, LNV_PROP_MIN_HEIGHT, lnv_length_dp(3000.0f)));
    LNV_CHECK(sc_settle_(&l.g, SC_FRAME_60) < 200);
    LNV_CHECK_NEAR(lnv_node_window_bounds(l.g.ui, l.list).h, 3000.0f, 0.0f);
    sc_list_close_(&l);
}

/* Other data, and the wheel has not come to rest: the new rows are shown from where the list is told to be. */
static void test_new_model_stops_the_motion(void)
{
    ScListRig_ l;
    ScList_ other;
    float at;
    LNV_REQUIRE(sc_list_open_(&l, 400u, 32.0f, 28.0f));
    sc_frame_(&l.g, SC_FRAME_60);
    sc_wheel_(&l.g, -9.0f, 0u);
    sc_frame_(&l.g, SC_FRAME_60);
    sc_frame_(&l.g, SC_FRAME_60);
    other = l.model;
    other.changed = NULL;
    LNV_CHECK_OK(lnv_list_view_set_model(l.g.ui, l.list, &other.base));
    at = sc_at_(&l.g, l.list);
    (void)sc_settle_(&l.g, SC_FRAME_60);
    LNV_CHECK_NEAR(sc_at_(&l.g, l.list), at, 0.0f);
    sc_list_close_(&l);
}

/* Both ways at once: the way that is longer is gone to its end as well. */
static void test_diagonal_wheel(void)
{
    ScRig_ g;
    LnvEvent ev;
    LnvValue v;
    LNV_REQUIRE(sc_open_(&g, 230.0f)); /* 30 to go down, 1000 to the right */
    LNV_CHECK_OK(lnv_node_set_enum(g.ui, g.view, LNV_PROP_SCROLL_X, LNV_PROP_SCROLL_X_AUTO));
    LNV_CHECK_OK(lnv_node_set_length(g.ui, g.content, LNV_PROP_WIDTH, lnv_length_dp(1200.0f)));
    sc_frame_(&g, SC_FRAME_60);
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_POINTER_WHEEL;
    ev.timestamp_ns = g.t;
    ev.u.pointer.x = 20.0f;
    ev.u.pointer.y = 20.0f;
    ev.u.pointer.wheel_x = 3.0f;
    ev.u.pointer.wheel_y = -0.1f;
    ev.u.pointer.wheel_unit_dip = 48.0f;
    LNV_CHECK_OK(lnv_ui_push_event(g.ui, &ev));
    (void)sc_settle_(&g, SC_FRAME_60);
    LNV_CHECK_OK(lnv_node_get(g.ui, g.view, LNV_PROP_SCROLL_OFFSET, &v));
    LNV_CHECK_NEAR(v.u.vec2.x, 144.0f, 0.01f);
    LNV_CHECK_NEAR(v.u.vec2.y, 4.8f, 0.5f);

    /* What is not a number is no movement. */
    ev.u.pointer.wheel_x = NAN;
    ev.u.pointer.wheel_y = -1.0f;
    LNV_CHECK_OK(lnv_ui_push_event(g.ui, &ev));
    ev.u.pointer.wheel_x = 0.0f;
    ev.u.pointer.wheel_y = NAN;
    LNV_CHECK_OK(lnv_ui_push_event(g.ui, &ev));
    ev.u.pointer.wheel_y = INFINITY;
    LNV_CHECK_OK(lnv_ui_push_event(g.ui, &ev));
    (void)sc_settle_(&g, SC_FRAME_60);
    LNV_CHECK_OK(lnv_node_get(g.ui, g.view, LNV_PROP_SCROLL_OFFSET, &v));
    LNV_CHECK_NEAR(v.u.vec2.x, 144.0f, 0.01f);
    LNV_CHECK_NEAR(v.u.vec2.y, 4.8f, 0.5f);
    sc_close_(&g);
}

/* A list that goes sideways: a page is as wide as the list, not as high. */
static void test_horizontal_list_page(void)
{
    ScListRig_ l;
    LnvValue v;
    LNV_REQUIRE(sc_list_open_(&l, 400u, 32.0f, 28.0f));
    LNV_CHECK_OK(lnv_node_set_enum(l.g.ui, l.list, LNV_PROP_ORIENTATION, LNV_PROP_ORIENTATION_HORIZONTAL));
    LNV_CHECK_OK(lnv_node_set_float(l.g.ui, l.list, LNV_PROP_ITEM_EXTENT, 50.0f));
    LNV_CHECK_OK(lnv_node_set_length(l.g.ui, l.list, LNV_PROP_HEIGHT, lnv_length_dp(60.0f)));
    LNV_CHECK_OK(lnv_node_set_enum(l.g.ui, l.list, LNV_PROP_V_ALIGN, 1u));
    sc_frame_(&l.g, SC_FRAME_60);
    sc_wheel_(&l.g, -4.0f, 0u);
    (void)sc_settle_(&l.g, SC_FRAME_60);
    LNV_CHECK_OK(lnv_node_get(l.g.ui, l.list, LNV_PROP_SCROLL_OFFSET, &v));
    LNV_CHECK_NEAR(v.u.vec2.x, 192.0f, 0.01f);
    sc_wheel_(&l.g, -40.0f, 0u);
    (void)sc_settle_(&l.g, SC_FRAME_60);
    LNV_CHECK_OK(lnv_node_get(l.g.ui, l.list, LNV_PROP_SCROLL_OFFSET, &v));
    LNV_CHECK_NEAR(v.u.vec2.x, 192.0f + 360.0f, 3.0f);
    sc_list_close_(&l);
}

/* A position that is set again is no movement, and onScroll is not raised. */
static void test_no_event_without_movement(void)
{
    ScRig_ g;
    LNV_REQUIRE(sc_open_(&g, 1000.0f));
    LNV_CHECK_OK(lnv_scroll_view_scroll_to(g.ui, g.view, lnv_vec2(0.0f, 120.0f), false));
    LNV_CHECK_EQ_U64(g.events, 1u);
    LNV_CHECK_OK(lnv_scroll_view_scroll_to(g.ui, g.view, lnv_vec2(0.0f, 120.0f), false));
    LNV_CHECK_OK(lnv_scroll_view_scroll_to(g.ui, g.view, lnv_vec2(0.0f, 5000.0f), false));
    LNV_CHECK_EQ_U64(g.events, 2u);
    LNV_CHECK_OK(lnv_scroll_view_scroll_to(g.ui, g.view, lnv_vec2(0.0f, 6000.0f), false)); /* at the end already */
    (void)sc_settle_(&g, SC_FRAME_60);
    LNV_CHECK_EQ_U64(g.events, 2u);
    sc_close_(&g);
}

/* What the app writes counts, also after a key or a function that had nothing to move. */
static void test_list_offset_after_a_key(void)
{
    int k;
    for (k = 0; k < 3; ++k) {
        ScListRig_ l;
        LNV_REQUIRE(sc_list_open_(&l, 400u, 32.0f, 0.0f));
        LNV_CHECK_OK(lnv_node_focus(l.g.ui, l.list, LNV_FOCUS_TAB));
        (void)sc_settle_(&l.g, SC_FRAME_60);
        if (k == 0) sc_key_(&l.g, LNV_KEY_DOWN);
        if (k == 1) sc_key_(&l.g, LNV_KEY_UP);
        if (k == 2) LNV_CHECK_OK(lnv_list_view_scroll_to_index(l.g.ui, l.list, 2u, LNV_LIST_SCROLL_NEAREST, false));
        (void)sc_settle_(&l.g, SC_FRAME_60);
        LNV_CHECK_NEAR(sc_at_(&l.g, l.list), 0.0f, 0.0f);
        LNV_CHECK_OK(sc_offset_(&l.g, l.list, 0.0f, 2000.0f));
        (void)sc_settle_(&l.g, SC_FRAME_60);
        LNV_CHECK_NEAR(sc_at_(&l.g, l.list), 2000.0f, 200.0f); /* rows above are measured on the way */
        sc_list_close_(&l);
    }
}

/* A page that has just been made may be told where to scroll before it has been laid out. */
static void test_scroll_before_the_first_layout(void)
{
    ScRig_ g;
    ScListRig_ l;
    LnvNode view = {0}, tall = {0};
    uint32_t i;
    LNV_REQUIRE(sc_open_(&g, 1000.0f));
    LNV_CHECK_OK(lnv_node_create(g.ui, LNV_WIDGET_SCROLL_VIEW, &view));
    LNV_CHECK_OK(lnv_node_create(g.ui, LNV_WIDGET_COLUMN, &tall));
    LNV_CHECK_OK(lnv_node_set_length(g.ui, tall, LNV_PROP_HEIGHT, lnv_length_dp(3000.0f)));
    LNV_CHECK_OK(lnv_node_append(g.ui, view, tall));
    LNV_CHECK_OK(lnv_node_append(g.ui, lnv_ui_root(g.ui), view));
    LNV_CHECK_OK(lnv_scroll_view_scroll_to(g.ui, view, lnv_vec2(0.0f, 500.0f), true));
    (void)sc_settle_(&g, SC_FRAME_60);
    LNV_CHECK_NEAR(sc_at_(&g, view), 500.0f, 0.0f);
    sc_close_(&g);

    LNV_REQUIRE(sc_list_open_(&l, 400u, 32.0f, 28.0f));
    LNV_CHECK_OK(lnv_list_view_scroll_to_index(l.g.ui, l.list, 100u, LNV_LIST_SCROLL_START, true));
    (void)sc_settle_(&l.g, SC_FRAME_60);
    LNV_CHECK_NEAR(sc_row_top_(&l.g, l.list, 100u), 0.0f, 1.0f);
    sc_list_close_(&l);

    /* The list does not know how high it is, so it cannot know either where the middle or the end is. */
    for (i = 0u; i < 8u; ++i) {
        static const LnvListScrollAlign align[4] = {LNV_LIST_SCROLL_START, LNV_LIST_SCROLL_CENTER, LNV_LIST_SCROLL_END,
                                                    LNV_LIST_SCROLL_NEAREST};
        static const float at[3] = {0.0f, 136.0f, 272.0f}; /* of a row of 28 in 300 */
        LNV_REQUIRE(sc_list_open_(&l, 400u, 28.0f, 28.0f));
        LNV_CHECK_OK(lnv_node_set_float(l.g.ui, l.list, LNV_PROP_ITEM_EXTENT, 28.0f));
        LNV_CHECK_OK(lnv_list_view_scroll_to_index(l.g.ui, l.list, 100u, align[i / 2u], i % 2u == 0u));
        (void)sc_settle_(&l.g, SC_FRAME_60);
        if (i < 6u) {
            LNV_CHECK_NEAR(sc_row_top_(&l.g, l.list, 100u), at[i / 2u], 1.0f);
        } else { /* wherever it can be seen */
            LNV_CHECK(sc_row_top_(&l.g, l.list, 100u) >= 0.0f && sc_row_top_(&l.g, l.list, 100u) <= 272.0f);
        }
        sc_list_close_(&l);
    }
}

/* Something is brought into view while the wheel still moves the content: it does not slide out again. */
static void test_into_view_ends_the_glide(void)
{
    ScRig_ g;
    LnvNode above = {0}, button = {0};
    float y;
    LNV_REQUIRE(sc_open_(&g, 2000.0f));
    LNV_CHECK_OK(lnv_node_create(g.ui, LNV_WIDGET_STACK, &above));
    LNV_CHECK_OK(lnv_node_set_length(g.ui, above, LNV_PROP_HEIGHT, lnv_length_dp(100.0f)));
    LNV_CHECK_OK(lnv_node_append(g.ui, g.content, above));
    LNV_CHECK_OK(lnv_node_create(g.ui, LNV_WIDGET_STACK, &button));
    LNV_CHECK_OK(lnv_node_set_length(g.ui, button, LNV_PROP_HEIGHT, lnv_length_dp(30.0f)));
    LNV_CHECK_OK(lnv_node_append(g.ui, g.content, button));
    sc_frame_(&g, SC_FRAME_60);
    sc_wheel_(&g, -9.0f, 0u); /* 180 DIP: the button would leave the view at the top */
    sc_frame_(&g, SC_FRAME_60);
    y = lnv_node_window_bounds(g.ui, button).y;
    LNV_CHECK(y > 10.0f && y < 99.0f);
    LNV_CHECK_OK(lnv_node_scroll_into_view(g.ui, button, false));
    (void)sc_settle_(&g, SC_FRAME_60);
    LNV_CHECK_NEAR(lnv_node_window_bounds(g.ui, button).y, y, 0.0f);
    sc_close_(&g);
}

static void test_list_finds_a_row_of_unknown_height(void)
{
    static LnvListModelVtbl vtbl;
    ScRig_ g;
    ScList_ model;
    LnvListViewDelegate del = lnv_list_view_delegate_default();
    LnvNode list = {0};
    LnvListChange ch;
    float before, after;

    vtbl.size = (uint32_t)sizeof(vtbl);
    vtbl.count = sc_list_count_;
    vtbl.item_key = sc_list_key_;
    vtbl.subscribe = sc_list_subscribe_;
    vtbl.unsubscribe = sc_list_unsubscribe_;
    memset(&model, 0, sizeof(model));
    model.base.vtbl = &vtbl;
    model.count = 400u;
    del.create_item = sc_row_create_;
    del.bind_item = sc_row_bind_;

    LNV_REQUIRE(sc_open_(&g, 100.0f));
    lnv_node_destroy(g.ui, g.view);
    LNV_CHECK_OK(lnv_node_create(g.ui, LNV_WIDGET_LIST_VIEW, &list));
    LNV_CHECK_OK(lnv_node_set_float(g.ui, list, LNV_PROP_ESTIMATED_ITEM_EXTENT, 32.0f));
    LNV_CHECK_OK(lnv_node_set_bool(g.ui, list, LNV_PROP_SMOOTH_SCROLL, true));
    LNV_CHECK_OK(lnv_node_append(g.ui, lnv_ui_root(g.ui), list));
    LNV_CHECK_OK(lnv_list_view_set_delegate(g.ui, list, &del));
    LNV_CHECK_OK(lnv_list_view_set_model(g.ui, list, &model.base));
    sc_frame_(&g, SC_FRAME_60);

    LNV_CHECK_OK(lnv_list_view_scroll_to_index(g.ui, list, 60u, LNV_LIST_SCROLL_START, true));
    sc_frame_(&g, SC_FRAME_60);
    LNV_CHECK(sc_row_top_(&g, list, 0u) != SC_NOWHERE); /* it is not there at once */
    (void)sc_settle_(&g, SC_FRAME_60);
    LNV_CHECK_NEAR(sc_row_top_(&g, list, 60u), 0.0f, 1.0f);

    LNV_CHECK_OK(lnv_list_view_scroll_to_index(g.ui, list, 20u, LNV_LIST_SCROLL_END, true));
    (void)sc_settle_(&g, SC_FRAME_60);
    LNV_CHECK_NEAR(sc_row_top_(&g, list, 20u) + sc_row_height_(1020u), 300.0f, 1.0f);

    /* Rows are added above while the wheel moves the list: what is seen goes on moving as if nothing had happened. */
    (void)sc_settle_(&g, SC_FRAME_60);
    before = sc_row_top_(&g, list, 20u);
    sc_wheel_(&g, -1.0f, 0u);
    sc_frame_(&g, SC_FRAME_60);
    model.count += 3u;
    model.above += 3u;
    memset(&ch, 0, sizeof(ch));
    ch.kind = LNV_LIST_CHANGE_INSERT;
    ch.index = 0u;
    ch.count = 3u;
    LNV_REQUIRE(model.changed != NULL);
    model.changed(model.changed_user, &ch);
    (void)sc_settle_(&g, SC_FRAME_60);
    after = sc_row_top_(&g, list, 20u);
    LNV_CHECK_NEAR(before - after, 48.0f, 1.0f);

    /* A key takes over at once. */
    LNV_CHECK_OK(lnv_node_focus(g.ui, list, LNV_FOCUS_POINTER));
    sc_wheel_(&g, -9.0f, 0u);
    sc_frame_(&g, SC_FRAME_60);
    sc_key_(&g, LNV_KEY_HOME);
    sc_frame_(&g, SC_FRAME_60);
    LNV_CHECK_NEAR(sc_at_(&g, list), 0.0f, 0.0f);
    sc_frame_(&g, SC_FRAME_60);
    LNV_CHECK_NEAR(sc_at_(&g, list), 0.0f, 0.0f);

    /* Without a motion the row has to be found just the same. */
    sc_key_(&g, LNV_KEY_END);
    (void)sc_settle_(&g, SC_FRAME_60);
    LNV_CHECK_NEAR(sc_row_top_(&g, list, 399u) + sc_row_height_(1399u), 300.0f, 1.0f);
    LNV_CHECK_OK(lnv_list_view_scroll_to_index(g.ui, list, 203u, LNV_LIST_SCROLL_START, false));
    (void)sc_settle_(&g, SC_FRAME_60);
    LNV_CHECK_NEAR(sc_row_top_(&g, list, 200u), 0.0f, 1.0f);
    LNV_CHECK_OK(lnv_list_view_scroll_to_index(g.ui, list, 103u, LNV_LIST_SCROLL_CENTER, false));
    (void)sc_settle_(&g, SC_FRAME_60);
    LNV_CHECK_NEAR(sc_row_top_(&g, list, 100u) + 0.5f * sc_row_height_(1100u), 150.0f, 1.0f);
    LNV_CHECK_OK(lnv_list_view_set_model(g.ui, list, NULL));
    sc_close_(&g);
}

/* ==== Scrollbars ============================================================================= */

static uint32_t sb_button_ = LNV_BUTTON_LEFT;
static LnvPointerType sb_type_ = LNV_POINTER_MOUSE;
static uint64_t sb_id_ = 1u;
static void sb_pointer_(ScRig_ *g, LnvEventType type, float x, float y, LnvKeyMods mods)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.timestamp_ns = g->t;
    ev.u.pointer.pointer_id = sb_id_;
    ev.u.pointer.pointer_type = sb_type_;
    ev.u.pointer.x = x;
    ev.u.pointer.y = y;
    ev.u.pointer.mods = mods;
    ev.u.pointer.button = type == LNV_EVENT_POINTER_MOVE ? LNV_BUTTON_NONE : sb_button_;
    ev.u.pointer.clicks = 1u;
    LNV_CHECK_OK(lnv_ui_push_event(g->ui, &ev));
}

static bool sb_over_view_(const ScRig_ *g, float x, float y)
{
    return lnv_node_eq(lnv_ui_hit_test(g->ui, lnv_vec2(x, y)), g->view);
}

/* How long nothing has to be drawn from now on; -1: a frame is needed at once. */
static int64_t sb_idle_for_(const ScRig_ *g)
{
    int64_t deadline = 0;
    if (lnv_ui_needs_frame(g->ui, &deadline)) return -1;
    return deadline == INT64_MAX ? INT64_MAX : deadline - g->t;
}

/* An overlay bar is not there until it is used, stays for 0.7 s, and leaves nothing behind. */
static void test_ui_scroll_bar_comes_and_goes(void)
{
    ScRig_ g;
    int n;
    LNV_REQUIRE(sc_open_(&g, 1000.0f));
    LNV_CHECK_OK(lnv_node_set_enum(g.ui, g.view, LNV_PROP_SCROLL_BAR_STYLE, LNV_PROP_SCROLL_BAR_STYLE_OVERLAY));
    sc_frame_(&g, SC_FRAME_60);
    LNV_CHECK_NEAR(lnv_node_window_bounds(g.ui, g.content).w, SC_VIEW_W, 0.0f);
    LNV_CHECK(!sb_over_view_(&g, 195.0f, 20.0f)); /* the content is hit */
    LNV_CHECK(sb_idle_for_(&g) == INT64_MAX);

    sb_pointer_(&g, LNV_EVENT_POINTER_MOVE, 50.0f, 50.0f, 0u);
    for (n = 0; n < 20 && (sc_frame_(&g, SC_FRAME_60), sb_idle_for_(&g) < 0); n++) continue;
    LNV_CHECK(n >= 4 && n <= 8); /* 0.1 s */
    LNV_CHECK(sb_over_view_(&g, 195.0f, 20.0f));
    LNV_CHECK(sb_over_view_(&g, 189.0f, 190.0f));
    LNV_CHECK(!sb_over_view_(&g, 187.0f, 20.0f));
    LNV_CHECK(sb_idle_for_(&g) > 500000000LL && sb_idle_for_(&g) <= 700000000LL);

    /* Moving on: it stays, and a pointer that only moves costs no frames. */
    sc_frame_(&g, 500000000LL);
    sb_pointer_(&g, LNV_EVENT_POINTER_MOVE, 60.0f, 50.0f, 0u);
    sc_frame_(&g, SC_FRAME_60);
    LNV_CHECK(sb_idle_for_(&g) > 690000000LL && sb_idle_for_(&g) <= 700000000LL);

    /* At the bar it does not go away. */
    sb_pointer_(&g, LNV_EVENT_POINTER_MOVE, 195.0f, 50.0f, 0u);
    for (n = 0; n < 20 && (sc_frame_(&g, SC_FRAME_60), sb_idle_for_(&g) < 0); n++) continue;
    LNV_CHECK(n < 20);
    LNV_CHECK(sb_idle_for_(&g) == INT64_MAX);
    sc_frame_(&g, 5000000000LL);
    LNV_CHECK(sb_over_view_(&g, 195.0f, 20.0f));

    /* Out of the view: 0.7 s, then a quarter of a second to fade. */
    sb_pointer_(&g, LNV_EVENT_POINTER_MOVE, 300.0f, 50.0f, 0u);
    for (n = 0; n < 20 && (sc_frame_(&g, SC_FRAME_60), sb_idle_for_(&g) < 0); n++) continue;
    LNV_CHECK(n < 20);
    LNV_CHECK(sb_idle_for_(&g) > 0 && sb_idle_for_(&g) <= 700000000LL);
    sc_frame_(&g, sb_idle_for_(&g));
    for (n = 0; n < 40 && (sc_frame_(&g, SC_FRAME_60), sb_idle_for_(&g) < 0); n++) continue;
    LNV_CHECK(n >= 10 && n <= 18);
    LNV_CHECK(!sb_over_view_(&g, 195.0f, 20.0f));
    LNV_CHECK(sb_idle_for_(&g) == INT64_MAX);

    /* Scrolling shows it as well; so does an app that sets the offset. */
    sc_wheel_(&g, -1.0f, 0u);
    sc_frame_(&g, SC_FRAME_60);
    sc_frame_(&g, SC_FRAME_60);
    LNV_CHECK(sb_over_view_(&g, 195.0f, 20.0f));
    (void)sc_settle_(&g, SC_FRAME_60);
    sc_frame_(&g, 2000000000LL);
    sc_frame_(&g, 2000000000LL);
    LNV_CHECK(!sb_over_view_(&g, 195.0f, 20.0f));
    {
        LnvValue v;
        memset(&v, 0, sizeof(v));
        v.type = LNV_VALUE_POINT;
        v.u.vec2 = lnv_vec2(0.0f, 300.0f);
        LNV_CHECK_OK(lnv_node_set(g.ui, g.view, LNV_PROP_SCROLL_OFFSET, &v));
    }
    sc_frame_(&g, SC_FRAME_60);
    LNV_CHECK(sb_over_view_(&g, 195.0f, 20.0f));
    lnv_node_destroy(g.ui, g.view);
    sc_frame_(&g, SC_FRAME_60);
    LNV_CHECK(sb_idle_for_(&g) == INT64_MAX); /* no frames for a bar that is gone */
    sc_close_(&g);
}

/* The thumb follows the pointer; the track pages towards it, and stops there. */
static void test_ui_scroll_bar_drag_and_page(void)
{
    ScRig_ g;
    float at, was;
    int i;
    LNV_REQUIRE(sc_open_(&g, 1000.0f)); /* 800 to go; a thumb of 40 on a track of 200 */
    LNV_CHECK_NEAR(lnv_node_window_bounds(g.ui, g.content).w, SC_VIEW_W - 8.0f, 0.0f); /* the bar has its own room */
    LNV_CHECK(sb_over_view_(&g, 196.0f, 100.0f));

    sb_pointer_(&g, LNV_EVENT_POINTER_DOWN, 196.0f, 10.0f, 0u);
    sb_pointer_(&g, LNV_EVENT_POINTER_MOVE, 196.0f, 50.0f, 0u);
    sc_frame_(&g, SC_FRAME_60);
    LNV_CHECK_NEAR(sc_at_(&g, g.view), 200.0f, 0.5f);
    sb_pointer_(&g, LNV_EVENT_POINTER_MOVE, 350.0f, 280.0f, 0u); /* beyond the end, and outside */
    sc_frame_(&g, SC_FRAME_60);
    LNV_CHECK_NEAR(sc_at_(&g, g.view), 800.0f, 0.0f);
    sb_pointer_(&g, LNV_EVENT_POINTER_MOVE, 196.0f, 30.0f, 0u);
    sb_pointer_(&g, LNV_EVENT_POINTER_UP, 196.0f, 30.0f, 0u);
    sb_pointer_(&g, LNV_EVENT_POINTER_MOVE, 196.0f, 150.0f, 0u);
    sc_frame_(&g, SC_FRAME_60);
    LNV_CHECK_NEAR(sc_at_(&g, g.view), 100.0f, 0.5f);

    /* A short click: one page, which is a little less than what is visible, and it glides. */
    sb_pointer_(&g, LNV_EVENT_POINTER_DOWN, 196.0f, 150.0f, 0u);
    sb_pointer_(&g, LNV_EVENT_POINTER_UP, 196.0f, 150.0f, 0u);
    sc_frame_(&g, SC_FRAME_60);
    at = sc_at_(&g, g.view);
    LNV_CHECK(at > 100.0f && at < 200.0f);
    (void)sc_settle_(&g, SC_FRAME_60);
    LNV_CHECK_NEAR(sc_at_(&g, g.view), 280.0f, 0.5f);

    /* Held: nothing more for 0.4 s, then on until the thumb (at 640: 160 to 200) is below the pointer. */
    sb_pointer_(&g, LNV_EVENT_POINTER_DOWN, 196.0f, 165.0f, 0u);
    for (i = 0; i < 20; i++) sc_frame_(&g, SC_FRAME_60);
    LNV_CHECK_NEAR(sc_at_(&g, g.view), 460.0f, 1.0f);
    for (i = 0; i < 60; i++) sc_frame_(&g, SC_FRAME_60);
    LNV_CHECK_NEAR(sc_at_(&g, g.view), 640.0f, 0.5f);
    was = sc_at_(&g, g.view);
    for (i = 0; i < 60; i++) sc_frame_(&g, SC_FRAME_60);
    LNV_CHECK_NEAR(sc_at_(&g, g.view), was, 0.0f);
    sb_pointer_(&g, LNV_EVENT_POINTER_MOVE, 196.0f, 199.0f, 0u); /* on, as the button is still down */
    LNV_CHECK_NEAR(sc_at_(&g, g.view), was, 0.0f);
    sb_pointer_(&g, LNV_EVENT_POINTER_UP, 196.0f, 199.0f, 0u);
    (void)sc_settle_(&g, SC_FRAME_60);
    LNV_CHECK(sb_idle_for_(&g) == INT64_MAX);

    /* Back, and with Shift straight to the pointer, where the thumb is then held. */
    sb_pointer_(&g, LNV_EVENT_POINTER_DOWN, 196.0f, 100.0f, LNV_MOD_SHIFT);
    sc_frame_(&g, SC_FRAME_60);
    LNV_CHECK_NEAR(sc_at_(&g, g.view), 400.0f, 0.5f);
    sb_pointer_(&g, LNV_EVENT_POINTER_MOVE, 196.0f, 80.0f, 0u);
    sc_frame_(&g, SC_FRAME_60);
    LNV_CHECK_NEAR(sc_at_(&g, g.view), 300.0f, 0.5f);
    sb_pointer_(&g, LNV_EVENT_POINTER_UP, 196.0f, 80.0f, 0u);
    sb_pointer_(&g, LNV_EVENT_POINTER_DOWN, 196.0f, 2.0f, 0u);
    sb_pointer_(&g, LNV_EVENT_POINTER_UP, 196.0f, 2.0f, 0u);
    (void)sc_settle_(&g, SC_FRAME_60);
    LNV_CHECK_NEAR(sc_at_(&g, g.view), 120.0f, 0.5f);

    /* A handler destroys the view while its thumb is dragged; so does something else. */
    sb_pointer_(&g, LNV_EVENT_POINTER_DOWN, 196.0f, 40.0f, 0u);
    sc_frame_(&g, SC_FRAME_60);
    g.act = 2;
    sb_pointer_(&g, LNV_EVENT_POINTER_MOVE, 196.0f, 90.0f, 0u);
    sc_frame_(&g, SC_FRAME_60);
    LNV_CHECK(!lnv_node_is_valid(g.ui, g.view));
    sb_pointer_(&g, LNV_EVENT_POINTER_UP, 196.0f, 90.0f, 0u);
    (void)sc_settle_(&g, SC_FRAME_60);
    LNV_CHECK(sb_idle_for_(&g) == INT64_MAX);
    sc_close_(&g);

    LNV_REQUIRE(sc_open_(&g, 1000.0f));
    sb_pointer_(&g, LNV_EVENT_POINTER_DOWN, 196.0f, 150.0f, 0u);
    sc_frame_(&g, SC_FRAME_60);
    lnv_node_destroy(g.ui, g.view);
    for (i = 0; i < 60; i++) sc_frame_(&g, SC_FRAME_60);
    LNV_CHECK(sb_idle_for_(&g) == INT64_MAX);
    sc_close_(&g);

    LNV_REQUIRE(sc_open_(&g, 100000.0f));
    /* The thumb is never smaller than 24, or nobody could take it: half of the 176 that are left is half of the way. */
    sb_pointer_(&g, LNV_EVENT_POINTER_DOWN, 196.0f, 20.0f, 0u);
    sb_pointer_(&g, LNV_EVENT_POINTER_MOVE, 196.0f, 108.0f, 0u);
    sc_frame_(&g, SC_FRAME_60);
    LNV_CHECK_NEAR(sc_at_(&g, g.view), 49900.0f, 1.0f);
    sb_pointer_(&g, LNV_EVENT_POINTER_MOVE, 196.0f, 20.0f, 0u);
    sb_pointer_(&g, LNV_EVENT_POINTER_UP, 196.0f, 20.0f, 0u);
    sc_frame_(&g, SC_FRAME_60);
    LNV_CHECK_NEAR(sc_at_(&g, g.view), 0.0f, 0.0f);

    /* Only the left button. */
    sb_button_ = LNV_BUTTON_RIGHT;
    sb_pointer_(&g, LNV_EVENT_POINTER_DOWN, 196.0f, 150.0f, 0u);
    sb_pointer_(&g, LNV_EVENT_POINTER_UP, 196.0f, 150.0f, 0u);
    sb_button_ = LNV_BUTTON_LEFT;
    (void)sc_settle_(&g, SC_FRAME_60);
    LNV_CHECK_NEAR(sc_at_(&g, g.view), 0.0f, 0.0f);

    /* Held for 1.3 s: a page at once, and after 0.4 s one every 0.08 s. */
    sb_pointer_(&g, LNV_EVENT_POINTER_DOWN, 196.0f, 150.0f, 0u);
    for (i = 0; i < 80; i++) sc_frame_(&g, SC_FRAME_60);
    sb_pointer_(&g, LNV_EVENT_POINTER_UP, 196.0f, 150.0f, 0u);
    (void)sc_settle_(&g, SC_FRAME_60);
    LNV_CHECK(sc_at_(&g, g.view) >= 9.0f * 180.0f && sc_at_(&g, g.view) <= 13.0f * 180.0f);
    LNV_CHECK_OK(lnv_scroll_view_scroll_to(g.ui, g.view, lnv_vec2(0.0f, 0.0f), false));
    sc_frame_(&g, SC_FRAME_60);

    /* The thumb is taken while the wheel still moves the content: it is held where it is. */
    sc_wheel_(&g, -9.0f, 0u);
    sc_frame_(&g, SC_FRAME_60);
    sc_frame_(&g, SC_FRAME_60);
    at = sc_at_(&g, g.view);
    LNV_CHECK(at > 0.0f && at < 150.0f);
    sb_pointer_(&g, LNV_EVENT_POINTER_DOWN, 196.0f, 10.0f, 0u);
    (void)sc_settle_(&g, SC_FRAME_60);
    LNV_CHECK_NEAR(sc_at_(&g, g.view), at, 0.0f);
    sb_pointer_(&g, LNV_EVENT_POINTER_UP, 196.0f, 10.0f, 0u);

    /* Taken out of the tree with the button down: it does not page on by itself. */
    sb_pointer_(&g, LNV_EVENT_POINTER_DOWN, 196.0f, 150.0f, 0u);
    sc_frame_(&g, SC_FRAME_60);
    LNV_CHECK_OK(lnv_node_detach(g.ui, g.view));
    LNV_CHECK_OK(lnv_node_append(g.ui, lnv_ui_root(g.ui), g.view));
    (void)sc_settle_(&g, SC_FRAME_60);
    at = sc_at_(&g, g.view);
    for (i = 0; i < 60; i++) sc_frame_(&g, SC_FRAME_60);
    LNV_CHECK_NEAR(sc_at_(&g, g.view), at, 0.0f);
    sc_close_(&g);
}

/* Both bars, each with room of its own: the one for x is needed only because of the one for y. */
static void test_ui_scroll_bar_both_axes(void)
{
    ScRig_ g;
    LnvRect b;
    LNV_REQUIRE(sc_open_(&g, 400.0f));
    LNV_CHECK_OK(lnv_node_set_enum(g.ui, g.view, LNV_PROP_SCROLL_X, LNV_PROP_SCROLL_X_AUTO));
    LNV_CHECK_OK(lnv_node_set_length(g.ui, g.content, LNV_PROP_WIDTH, lnv_length_dp(196.0f)));
    sc_frame_(&g, SC_FRAME_60);
    LNV_CHECK(sb_over_view_(&g, 196.0f, 100.0f));
    LNV_CHECK(sb_over_view_(&g, 100.0f, 196.0f));
    b = lnv_node_window_bounds(g.ui, g.content);
    LNV_CHECK_NEAR(b.w, 196.0f, 0.0f);
    /* To the ends: the last row and column are beside the bars, not under them. */
    sb_pointer_(&g, LNV_EVENT_POINTER_DOWN, 10.0f, 196.0f, 0u);
    sb_pointer_(&g, LNV_EVENT_POINTER_MOVE, 199.0f, 196.0f, 0u);
    sb_pointer_(&g, LNV_EVENT_POINTER_UP, 199.0f, 196.0f, 0u);
    sb_pointer_(&g, LNV_EVENT_POINTER_DOWN, 196.0f, 10.0f, 0u);
    sb_pointer_(&g, LNV_EVENT_POINTER_MOVE, 196.0f, 199.0f, 0u);
    sb_pointer_(&g, LNV_EVENT_POINTER_UP, 196.0f, 199.0f, 0u);
    sc_frame_(&g, SC_FRAME_60);
    b = lnv_node_window_bounds(g.ui, g.content);
    LNV_CHECK_NEAR(b.x + b.w, 192.0f, 0.01f);
    LNV_CHECK_NEAR(b.y + b.h, 192.0f, 0.01f);

    /* No bars when everything fits; `always` keeps the one it is set for. */
    LNV_CHECK_OK(lnv_node_set_length(g.ui, g.content, LNV_PROP_WIDTH, lnv_length_dp(200.0f)));
    LNV_CHECK_OK(lnv_node_set_length(g.ui, g.content, LNV_PROP_HEIGHT, lnv_length_dp(200.0f)));
    sc_frame_(&g, SC_FRAME_60);
    LNV_CHECK(!sb_over_view_(&g, 196.0f, 100.0f));
    LNV_CHECK(!sb_over_view_(&g, 100.0f, 196.0f));
    LNV_CHECK_OK(lnv_node_clear(g.ui, g.content, LNV_PROP_WIDTH));
    LNV_CHECK_OK(lnv_node_set_enum(g.ui, g.view, LNV_PROP_SCROLL_X, LNV_PROP_SCROLL_X_NONE));
    LNV_CHECK_OK(lnv_node_set_enum(g.ui, g.view, LNV_PROP_SCROLL_Y, LNV_PROP_SCROLL_Y_ALWAYS));
    sc_frame_(&g, SC_FRAME_60);
    LNV_CHECK(sb_over_view_(&g, 196.0f, 100.0f));
    LNV_CHECK(!sb_over_view_(&g, 100.0f, 196.0f));
    LNV_CHECK_NEAR(lnv_node_window_bounds(g.ui, g.content).w, 192.0f, 0.0f);
    sc_close_(&g);
}

/* The view is under the pointer in its padding as well, so ask for the bar itself. */
static bool sb_on_bar_(const ScRig_ *g, float x, float y)
{
    return lnv_uisb_hit_(g->ui, lnv_ui_get_node_(g->ui, g->view), lnv_vec2(x, y));
}

/* With padding, bars above the content are at the border, not at the edge of the content. */
static void test_ui_scroll_bar_in_the_padding(void)
{
    ScRig_ g;
    LnvValue v;
    int i;
    LNV_REQUIRE(sc_open_(&g, 1000.0f));
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_THICKNESS;
    v.u.thickness = lnv_thickness(20.0f, 20.0f, 20.0f, 20.0f);
    LNV_CHECK_OK(lnv_node_set(g.ui, g.view, LNV_PROP_PADDING, &v));
    v.u.thickness = lnv_thickness(2.0f, 2.0f, 2.0f, 2.0f);
    LNV_CHECK_OK(lnv_node_set(g.ui, g.view, LNV_PROP_BORDER_THICKNESS, &v));
    LNV_CHECK_OK(lnv_node_set_enum(g.ui, g.view, LNV_PROP_SCROLL_BAR_STYLE, LNV_PROP_SCROLL_BAR_STYLE_OVERLAY));
    sc_frame_(&g, SC_FRAME_60);
    sb_pointer_(&g, LNV_EVENT_POINTER_MOVE, 100.0f, 100.0f, 0u); /* the bar appears */
    for (i = 0; i < 20; i++) sc_frame_(&g, SC_FRAME_60);
    LNV_CHECK(sb_on_bar_(&g, 196.0f, 100.0f));
    LNV_CHECK(!sb_on_bar_(&g, 172.0f, 100.0f));
    LNV_CHECK_NEAR(lnv_node_window_bounds(g.ui, g.content).w, 156.0f, 0.0f);
    v.u.thickness = lnv_thickness_all(10.0f); /* and not on the border */
    LNV_CHECK_OK(lnv_node_set(g.ui, g.view, LNV_PROP_BORDER_THICKNESS, &v));
    sc_frame_(&g, SC_FRAME_60);
    LNV_CHECK(!sb_on_bar_(&g, 196.0f, 100.0f));
    LNV_CHECK(sb_on_bar_(&g, 186.0f, 100.0f));
    v.u.thickness = lnv_thickness_all(2.0f);
    LNV_CHECK_OK(lnv_node_set(g.ui, g.view, LNV_PROP_BORDER_THICKNESS, &v));
    /* A bar with room of its own is beside the content. */
    LNV_CHECK_OK(lnv_node_set_enum(g.ui, g.view, LNV_PROP_SCROLL_BAR_STYLE, LNV_PROP_SCROLL_BAR_STYLE_CLASSIC));
    sc_frame_(&g, SC_FRAME_60);
    LNV_CHECK(sb_on_bar_(&g, 174.0f, 100.0f));
    LNV_CHECK_NEAR(lnv_node_window_bounds(g.ui, g.content).w, 148.0f, 0.0f);
    sc_close_(&g);
}

static void sb_count_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    ++*(uint32_t *)user;
}

/* What else may happen while a thumb is dragged. */
static void test_ui_scroll_bar_drag_goes_on(void)
{
    ScRig_ g;
    uint32_t clicks = 0u;
    int i;
    LNV_REQUIRE(sc_open_(&g, 1000.0f));
    LNV_CHECK_OK(lnv_node_on(g.ui, lnv_ui_root(g.ui), LNV_UI_EVENT_CLICK, 0u, sb_count_, &clicks, NULL));
    LNV_CHECK_OK(lnv_node_on(g.ui, lnv_ui_root(g.ui), LNV_UI_EVENT_DRAG_START, 0u, sb_count_, &clicks, NULL));
    sb_pointer_(&g, LNV_EVENT_POINTER_DOWN, 196.0f, 10.0f, 0u);
    sb_pointer_(&g, LNV_EVENT_POINTER_MOVE, 196.0f, 100.0f, 0u);
    sc_frame_(&g, SC_FRAME_60);
    LNV_CHECK_NEAR(sc_at_(&g, g.view), 90.0f / 160.0f * 800.0f, 0.5f);
    LNV_CHECK((lnv_node_states(g.ui, g.view) & LNV_STATE_PRESSED) == 0u);

    /* Another button. */
    sb_button_ = LNV_BUTTON_RIGHT;
    sb_pointer_(&g, LNV_EVENT_POINTER_DOWN, 100.0f, 100.0f, 0u);
    sb_pointer_(&g, LNV_EVENT_POINTER_UP, 100.0f, 100.0f, 0u);
    sb_button_ = LNV_BUTTON_LEFT;
    sc_frame_(&g, SC_FRAME_60);
    sb_pointer_(&g, LNV_EVENT_POINTER_MOVE, 196.0f, 50.0f, 0u);
    sc_frame_(&g, SC_FRAME_60);
    LNV_CHECK_NEAR(sc_at_(&g, g.view), 200.0f, 0.5f);

    /* More content: the thumb is smaller, and still under the pointer; the end is where the track ends. */
    LNV_CHECK_OK(lnv_node_set_length(g.ui, g.content, LNV_PROP_HEIGHT, lnv_length_dp(2000.0f)));
    sc_frame_(&g, SC_FRAME_60);
    sb_pointer_(&g, LNV_EVENT_POINTER_MOVE, 196.0f, 98.0f, 0u);
    sc_frame_(&g, SC_FRAME_60);
    LNV_CHECK_NEAR(sc_at_(&g, g.view), 900.0f, 0.5f);
    sb_pointer_(&g, LNV_EVENT_POINTER_MOVE, 196.0f, 190.0f, 0u);
    sc_frame_(&g, SC_FRAME_60);
    LNV_CHECK_NEAR(sc_at_(&g, g.view), 1800.0f, 0.0f);
    sb_pointer_(&g, LNV_EVENT_POINTER_UP, 196.0f, 190.0f, 0u);
    sc_frame_(&g, SC_FRAME_60);
    LNV_CHECK_EQ_U64(clicks, 0u);
    sb_pointer_(&g, LNV_EVENT_POINTER_DOWN, 100.0f, 100.0f, 0u);
    sb_pointer_(&g, LNV_EVENT_POINTER_UP, 100.0f, 100.0f, 0u);
    sc_frame_(&g, SC_FRAME_60);
    LNV_CHECK_EQ_U64(clicks, 1u);

    /* Let go beside the bar: it does not wait for the pointer to move before it fades. */
    LNV_CHECK_OK(lnv_node_set_enum(g.ui, g.view, LNV_PROP_SCROLL_BAR_STYLE, LNV_PROP_SCROLL_BAR_STYLE_OVERLAY));
    sb_pointer_(&g, LNV_EVENT_POINTER_MOVE, 100.0f, 100.0f, 0u);
    for (i = 0; i < 20; i++) sc_frame_(&g, SC_FRAME_60);
    sb_pointer_(&g, LNV_EVENT_POINTER_MOVE, 196.0f, 190.0f, 0u);
    sc_frame_(&g, SC_FRAME_60);
    sb_pointer_(&g, LNV_EVENT_POINTER_DOWN, 196.0f, 190.0f, 0u);
    sb_pointer_(&g, LNV_EVENT_POINTER_MOVE, 100.0f, 150.0f, 0u);
    sc_frame_(&g, SC_FRAME_60);
    LNV_CHECK(sc_at_(&g, g.view) < 1500.0f);
    sb_pointer_(&g, LNV_EVENT_POINTER_UP, 100.0f, 150.0f, 0u);
    for (i = 0; i < 120; i++) sc_frame_(&g, SC_FRAME_60);
    LNV_CHECK(sb_idle_for_(&g) == INT64_MAX);
    LNV_CHECK(!sb_over_view_(&g, 196.0f, 190.0f));
    sc_close_(&g);
}

/* The thumb is taken near its end, and then becomes shorter than what was above the pointer. */
static void test_ui_scroll_bar_thumb_gets_short(void)
{
    static const float heights[3] = {400.0f, 3000.0f, 30000.0f};
    int i;
    for (i = 0; i < 3; i++) {
        ScRig_ g;
        LNV_REQUIRE(sc_open_(&g, 300.0f));
        sb_pointer_(&g, LNV_EVENT_POINTER_DOWN, 196.0f, 128.0f, 0u);
        sb_pointer_(&g, LNV_EVENT_POINTER_MOVE, 196.0f, 129.0f, 0u);
        sc_frame_(&g, SC_FRAME_60);
        LNV_CHECK(sc_at_(&g, g.view) < 5.0f);
        LNV_CHECK_OK(lnv_node_set_length(g.ui, g.content, LNV_PROP_HEIGHT, lnv_length_dp(heights[i])));
        sc_frame_(&g, SC_FRAME_60);
        sb_pointer_(&g, LNV_EVENT_POINTER_MOVE, 196.0f, 200.0f, 0u);
        sc_frame_(&g, SC_FRAME_60);
        LNV_CHECK_NEAR(sc_at_(&g, g.view), heights[i] - 200.0f, 0.0f);
        sb_pointer_(&g, LNV_EVENT_POINTER_UP, 196.0f, 200.0f, 0u);
        sc_close_(&g);
    }
}

/* Whatever presses on a bar, and also where two of them meet: no click, no long press, nothing that looks pressed. */
static void test_ui_scroll_bar_takes_every_press(void)
{
    static const uint32_t buttons[3] = {LNV_BUTTON_LEFT, LNV_BUTTON_RIGHT, LNV_BUTTON_MIDDLE};
    ScRig_ g;
    uint32_t clicks = 0u;
    int i;
    LNV_REQUIRE(sc_open_(&g, 1000.0f));
    LNV_CHECK_OK(lnv_node_set_enum(g.ui, g.view, LNV_PROP_SCROLL_X, LNV_PROP_SCROLL_X_AUTO));
    LNV_CHECK_OK(lnv_node_set_length(g.ui, g.content, LNV_PROP_WIDTH, lnv_length_dp(900.0f)));
    LNV_CHECK_OK(lnv_node_on(g.ui, lnv_ui_root(g.ui), LNV_UI_EVENT_CLICK, 0u, sb_count_, &clicks, NULL));
    LNV_CHECK_OK(lnv_node_on(g.ui, lnv_ui_root(g.ui), LNV_UI_EVENT_LONG_PRESS, 0u, sb_count_, &clicks, NULL));
    sc_frame_(&g, SC_FRAME_60);
    for (i = 0; i < 6; i++) {
        float y = i < 3 ? 150.0f : 196.0f; /* the bar at the right, the corner */
        sb_button_ = buttons[i % 3];
        sb_pointer_(&g, LNV_EVENT_POINTER_DOWN, 196.0f, y, 0u);
        LNV_CHECK_OK(lnv_ui_update(g.ui));
        LNV_CHECK((lnv_node_states(g.ui, g.view) & LNV_STATE_PRESSED) == 0u);
        LNV_CHECK((lnv_node_states(g.ui, lnv_ui_root(g.ui)) & LNV_STATE_PRESSED) == 0u);
        sb_pointer_(&g, LNV_EVENT_POINTER_UP, 196.0f, y, 0u);
        (void)sc_settle_(&g, SC_FRAME_60);
    }
    sb_button_ = LNV_BUTTON_LEFT;

    /* A finger on the bar that the mouse drags. */
    sb_pointer_(&g, LNV_EVENT_POINTER_DOWN, 196.0f, 30.0f, 0u);
    sb_type_ = LNV_POINTER_TOUCH;
    sb_id_ = 7u;
    sb_pointer_(&g, LNV_EVENT_POINTER_DOWN, 196.0f, 150.0f, 0u);
    for (i = 0; i < 90; i++) sc_frame_(&g, SC_FRAME_60);
    sb_pointer_(&g, LNV_EVENT_POINTER_UP, 196.0f, 150.0f, 0u);
    sb_pointer_(&g, LNV_EVENT_POINTER_DOWN, 196.0f, 150.0f, 0u);
    sb_pointer_(&g, LNV_EVENT_POINTER_UP, 196.0f, 150.0f, 0u);
    sb_type_ = LNV_POINTER_MOUSE;
    sb_id_ = 1u;
    sb_pointer_(&g, LNV_EVENT_POINTER_UP, 196.0f, 30.0f, 0u);
    sc_frame_(&g, SC_FRAME_60);
    LNV_CHECK_EQ_U64(clicks, 0u);
    sc_close_(&g);
}

/* The button was let go where nobody told us: the next press is one like any other. */
static void test_ui_scroll_bar_missed_release(void)
{
    ScRig_ g;
    uint32_t clicks = 0u;
    LNV_REQUIRE(sc_open_(&g, 1000.0f));
    LNV_CHECK_OK(lnv_node_on(g.ui, g.content, LNV_UI_EVENT_CLICK, 0u, sb_count_, &clicks, NULL));
    sb_pointer_(&g, LNV_EVENT_POINTER_DOWN, 196.0f, 10.0f, 0u);
    sb_pointer_(&g, LNV_EVENT_POINTER_MOVE, 196.0f, 50.0f, 0u);
    sc_frame_(&g, SC_FRAME_60);
    LNV_CHECK_NEAR(sc_at_(&g, g.view), 200.0f, 0.5f);
    sb_pointer_(&g, LNV_EVENT_POINTER_DOWN, 100.0f, 100.0f, 0u);
    sb_pointer_(&g, LNV_EVENT_POINTER_UP, 100.0f, 100.0f, 0u);
    sc_frame_(&g, SC_FRAME_60);
    LNV_CHECK_EQ_U64(clicks, 1u);
    sb_pointer_(&g, LNV_EVENT_POINTER_MOVE, 196.0f, 150.0f, 0u);
    sc_frame_(&g, SC_FRAME_60);
    LNV_CHECK_NEAR(sc_at_(&g, g.view), 200.0f, 0.5f);

    /* Also when it is on the bar again: the thumb is held where it is taken now. */
    sb_pointer_(&g, LNV_EVENT_POINTER_DOWN, 196.0f, 50.0f, 0u);
    sb_pointer_(&g, LNV_EVENT_POINTER_DOWN, 196.0f, 70.0f, 0u);
    sb_pointer_(&g, LNV_EVENT_POINTER_MOVE, 196.0f, 110.0f, 0u);
    sc_frame_(&g, SC_FRAME_60);
    LNV_CHECK_NEAR(sc_at_(&g, g.view), 400.0f, 0.5f);
    sb_pointer_(&g, LNV_EVENT_POINTER_UP, 196.0f, 110.0f, 0u);
    sc_close_(&g);
}

/* A pen hovers as a mouse does. A finger does not, and leaves nothing behind. */
static void test_ui_scroll_bar_pen_and_finger(void)
{
    ScRig_ g;
    int i;
    LNV_REQUIRE(sc_open_(&g, 1000.0f));
    LNV_CHECK_OK(lnv_node_set_enum(g.ui, g.view, LNV_PROP_SCROLL_BAR_STYLE, LNV_PROP_SCROLL_BAR_STYLE_OVERLAY));
    sc_frame_(&g, SC_FRAME_60);
    sb_type_ = LNV_POINTER_PEN;
    sb_pointer_(&g, LNV_EVENT_POINTER_MOVE, 100.0f, 100.0f, 0u);
    for (i = 0; i < 20; i++) sc_frame_(&g, SC_FRAME_60);
    sb_pointer_(&g, LNV_EVENT_POINTER_MOVE, 196.0f, 100.0f, 0u);
    sc_frame_(&g, SC_FRAME_60);
    LNV_CHECK_EQ_U64(g.ui->bar_hover.id, g.view.id);
    sb_pointer_(&g, LNV_EVENT_POINTER_MOVE, 100.0f, 100.0f, 0u);
    sc_frame_(&g, SC_FRAME_60);
    LNV_CHECK_EQ_U64(g.ui->bar_hover.id, 0u);

    sb_type_ = LNV_POINTER_TOUCH;
    sb_pointer_(&g, LNV_EVENT_POINTER_DOWN, 196.0f, 10.0f, 0u);
    sb_pointer_(&g, LNV_EVENT_POINTER_MOVE, 196.0f, 60.0f, 0u);
    sc_frame_(&g, SC_FRAME_60);
    LNV_CHECK(sc_at_(&g, g.view) > 100.0f);
    LNV_CHECK_EQ_U64(g.ui->bar_hover.id, 0u);
    sb_pointer_(&g, LNV_EVENT_POINTER_UP, 196.0f, 60.0f, 0u);
    sb_type_ = LNV_POINTER_MOUSE;
    for (i = 0; i < 120; i++) sc_frame_(&g, SC_FRAME_60);
    LNV_CHECK_EQ_U64(g.ui->bar_hover.id, 0u);
    LNV_CHECK(sb_idle_for_(&g) == INT64_MAX);
    LNV_CHECK(!sb_over_view_(&g, 196.0f, 60.0f));
    sc_close_(&g);
}

/* A view as wide as the page, whose bar is where the bar of the page is. */
static void test_ui_scroll_bar_inside_a_page(void)
{
    uint32_t turn;
    for (turn = 0u; turn < 4u; ++turn) {
        uint32_t style = (turn & 1u) != 0u ? LNV_PROP_SCROLL_BAR_STYLE_OVERLAY : LNV_PROP_SCROLL_BAR_STYLE_CLASSIC;
        ScRig_ g;
        LnvNode inner = {0u}, rows = {0u};
        int i;
        LNV_REQUIRE(sc_open_(&g, 1000.0f));
        LNV_CHECK_OK(lnv_node_set_enum(g.ui, g.view, LNV_PROP_SCROLL_BAR_STYLE, LNV_PROP_SCROLL_BAR_STYLE_OVERLAY));
        LNV_REQUIRE(lnv_node_create(g.ui, LNV_WIDGET_SCROLL_VIEW, &inner) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(g.ui, LNV_WIDGET_COLUMN, &rows) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_length(g.ui, inner, LNV_PROP_HEIGHT, lnv_length_dp(100.0f)));
        LNV_CHECK_OK(lnv_node_set_enum(g.ui, inner, LNV_PROP_SCROLL_BAR_STYLE, style));
        if (turn >= 2u) { /* children with a zIndex are asked in another way */
            LNV_CHECK_OK(lnv_node_set_int(g.ui, inner, LNV_PROP_Z_INDEX, 1));
            LNV_CHECK_OK(lnv_node_set_int(g.ui, g.content, LNV_PROP_Z_INDEX, 1));
        }
        LNV_CHECK_OK(lnv_node_set_length(g.ui, rows, LNV_PROP_HEIGHT, lnv_length_dp(400.0f)));
        LNV_CHECK_OK(lnv_node_append(g.ui, inner, rows));
        LNV_CHECK_OK(lnv_node_append(g.ui, g.content, inner));
        sc_frame_(&g, SC_FRAME_60);
        sb_pointer_(&g, LNV_EVENT_POINTER_MOVE, 100.0f, 50.0f, 0u);
        for (i = 0; i < 20; i++) sc_frame_(&g, SC_FRAME_60);
        LNV_CHECK(lnv_node_eq(lnv_ui_hit_test(g.ui, lnv_vec2(196.0f, 50.0f)), inner));
        LNV_CHECK(!sb_over_view_(&g, 196.0f, 150.0f)); /* the bar of the page would cover that of the view */

        /* It can be dragged, and only it is wide then. */
        sb_pointer_(&g, LNV_EVENT_POINTER_MOVE, 196.0f, 10.0f, 0u);
        sc_frame_(&g, SC_FRAME_60);
        LNV_CHECK_EQ_U64(g.ui->bar_hover.id, inner.id);
        sb_pointer_(&g, LNV_EVENT_POINTER_DOWN, 196.0f, 10.0f, 0u);
        sb_pointer_(&g, LNV_EVENT_POINTER_MOVE, 196.0f, 40.0f, 0u);
        sc_frame_(&g, SC_FRAME_60);
        LNV_CHECK(sc_at_(&g, inner) > 100.0f);
        LNV_CHECK_NEAR(sc_at_(&g, g.view), 0.0f, 0.0f);
        sb_pointer_(&g, LNV_EVENT_POINTER_UP, 196.0f, 40.0f, 0u);

        sb_pointer_(&g, LNV_EVENT_POINTER_MOVE, 190.0f, 150.0f, 0u);
        for (i = 0; i < 20; i++) sc_frame_(&g, SC_FRAME_60);
        sb_pointer_(&g, LNV_EVENT_POINTER_MOVE, 196.0f, 150.0f, 0u);
        sc_frame_(&g, SC_FRAME_60);
        LNV_CHECK_EQ_U64(g.ui->bar_hover.id, g.view.id);
        sb_pointer_(&g, LNV_EVENT_POINTER_DOWN, 196.0f, 150.0f, 0u);
        sb_pointer_(&g, LNV_EVENT_POINTER_UP, 196.0f, 150.0f, 0u);
        (void)sc_settle_(&g, SC_FRAME_60);
        LNV_CHECK_NEAR(sc_at_(&g, g.view), 180.0f, 0.5f);

        /* The page has just been scrolled, so that both bars are there: that of the view is the one that is hit. */
        LNV_CHECK_OK(lnv_scroll_view_scroll_to(g.ui, g.view, lnv_vec2(0.0f, 0.0f), false));
        sc_frame_(&g, SC_FRAME_60);
        sb_pointer_(&g, LNV_EVENT_POINTER_MOVE, 100.0f, 50.0f, 0u);
        for (i = 0; i < 10; i++) sc_frame_(&g, SC_FRAME_60);
        LNV_CHECK(sb_over_view_(&g, 196.0f, 150.0f));
        LNV_CHECK(lnv_node_eq(lnv_ui_hit_test(g.ui, lnv_vec2(196.0f, 50.0f)), inner));
        sc_close_(&g);
    }
}

/* What is brought into view is beside the bars, not under them. A second finger does not take a bar that is dragged. */
static void test_ui_scroll_bar_into_view(void)
{
    ScRig_ g;
    LnvNode spot = {0u};
    LnvValue v;
    LnvRect b;
    LnvEvent ev;
    float at;
    LNV_REQUIRE(sc_open_(&g, 1000.0f));
    LNV_CHECK_OK(lnv_node_set_enum(g.ui, g.view, LNV_PROP_SCROLL_BAR_STYLE, LNV_PROP_SCROLL_BAR_STYLE_CLASSIC));
    LNV_CHECK_OK(lnv_node_set_enum(g.ui, g.view, LNV_PROP_SCROLL_X, LNV_PROP_SCROLL_X_AUTO));
    LNV_CHECK_OK(lnv_node_set_length(g.ui, g.content, LNV_PROP_WIDTH, lnv_length_dp(900.0f)));
    LNV_REQUIRE(lnv_node_create(g.ui, LNV_WIDGET_COLUMN, &spot) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(g.ui, spot, LNV_PROP_WIDTH, lnv_length_dp(40.0f)));
    LNV_CHECK_OK(lnv_node_set_length(g.ui, spot, LNV_PROP_HEIGHT, lnv_length_dp(30.0f)));
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_THICKNESS;
    v.u.thickness = lnv_thickness(500.0f, 600.0f, 0.0f, 0.0f);
    LNV_CHECK_OK(lnv_node_set(g.ui, spot, LNV_PROP_MARGIN, &v));
    LNV_CHECK_OK(lnv_node_set_enum(g.ui, spot, LNV_PROP_H_ALIGN, LNV_PROP_H_ALIGN_START));
    LNV_CHECK_OK(lnv_node_append(g.ui, g.content, spot));
    sc_frame_(&g, SC_FRAME_60);
    LNV_CHECK_OK(lnv_node_scroll_into_view(g.ui, spot, false));
    (void)sc_settle_(&g, SC_FRAME_60);
    b = lnv_node_window_bounds(g.ui, spot);
    LNV_CHECK(b.x >= -0.5f && b.x + b.w <= 192.5f && b.y >= -0.5f && b.y + b.h <= 192.5f);

    LNV_CHECK_OK(lnv_scroll_view_scroll_to(g.ui, g.view, lnv_vec2(0.0f, 0.0f), false));
    sc_frame_(&g, SC_FRAME_60);
    sb_pointer_(&g, LNV_EVENT_POINTER_DOWN, 196.0f, 10.0f, 0u);
    sb_pointer_(&g, LNV_EVENT_POINTER_MOVE, 196.0f, 50.0f, 0u);
    sc_frame_(&g, SC_FRAME_60);
    at = sc_at_(&g, g.view);
    LNV_CHECK(at > 50.0f);
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_POINTER_DOWN;
    ev.timestamp_ns = g.t;
    ev.u.pointer.pointer_id = 7u;
    ev.u.pointer.pointer_type = LNV_POINTER_TOUCH;
    ev.u.pointer.button = LNV_BUTTON_LEFT;
    ev.u.pointer.x = 196.0f;
    ev.u.pointer.y = 150.0f;
    LNV_CHECK_OK(lnv_ui_push_event(g.ui, &ev));
    ev.type = LNV_EVENT_POINTER_UP;
    LNV_CHECK_OK(lnv_ui_push_event(g.ui, &ev));
    sc_frame_(&g, SC_FRAME_60);
    sb_pointer_(&g, LNV_EVENT_POINTER_MOVE, 196.0f, 30.0f, 0u);
    sc_frame_(&g, SC_FRAME_60);
    LNV_CHECK_NEAR(sc_at_(&g, g.view), at * 0.5f, 1.0f);
    sb_pointer_(&g, LNV_EVENT_POINTER_UP, 196.0f, 30.0f, 0u);
    sc_close_(&g);
}

/* `always` for one axis is not `always` for the other; a view that is disabled lets its bar go. */
static void test_ui_scroll_bar_always_and_disabled(void)
{
    ScRig_ g;
    float at;
    int i;
    LNV_REQUIRE(sc_open_(&g, 1000.0f));
    LNV_CHECK_OK(lnv_node_set_enum(g.ui, g.view, LNV_PROP_SCROLL_BAR_STYLE, LNV_PROP_SCROLL_BAR_STYLE_OVERLAY));
    LNV_CHECK_OK(lnv_node_set_enum(g.ui, g.view, LNV_PROP_SCROLL_X, LNV_PROP_SCROLL_X_AUTO));
    LNV_CHECK_OK(lnv_node_set_enum(g.ui, g.view, LNV_PROP_SCROLL_Y, LNV_PROP_SCROLL_Y_ALWAYS));
    LNV_CHECK_OK(lnv_node_set_length(g.ui, g.content, LNV_PROP_WIDTH, lnv_length_dp(600.0f)));
    sc_frame_(&g, SC_FRAME_60);
    LNV_CHECK(sb_over_view_(&g, 196.0f, 100.0f));
    LNV_CHECK(!sb_over_view_(&g, 100.0f, 196.0f));

    sb_pointer_(&g, LNV_EVENT_POINTER_MOVE, 196.0f, 10.0f, 0u);
    sc_frame_(&g, SC_FRAME_60);
    sb_pointer_(&g, LNV_EVENT_POINTER_DOWN, 196.0f, 10.0f, 0u);
    sb_pointer_(&g, LNV_EVENT_POINTER_MOVE, 196.0f, 60.0f, 0u);
    sc_frame_(&g, SC_FRAME_60);
    at = sc_at_(&g, g.view);
    LNV_CHECK(at > 100.0f);
    LNV_CHECK_OK(lnv_node_set_bool(g.ui, lnv_ui_root(g.ui), LNV_PROP_ENABLED, false));
    sc_frame_(&g, SC_FRAME_60);
    LNV_CHECK_EQ_U64(g.ui->bar_drag.node.id, 0u);
    LNV_CHECK_OK(lnv_node_set_bool(g.ui, lnv_ui_root(g.ui), LNV_PROP_ENABLED, true));
    sb_pointer_(&g, LNV_EVENT_POINTER_MOVE, 196.0f, 120.0f, 0u);
    sc_frame_(&g, SC_FRAME_60);
    LNV_CHECK_NEAR(sc_at_(&g, g.view), at, 0.0f);
    sb_pointer_(&g, LNV_EVENT_POINTER_UP, 100.0f, 120.0f, 0u);
    for (i = 0; i < 120; i++) sc_frame_(&g, SC_FRAME_60);
    LNV_CHECK(sb_idle_for_(&g) == INT64_MAX);
    sc_close_(&g);
}

/* A class derived from ScrollView keeps its own state, and scrolls. (ui.derived runs the other tests with such classes.) */
static void test_ui_scroll_derived_class(void)
{
    ScRig_ g;
    LnvWidgetClassDesc d;
    LnvWidgetClassId id = 0u;
    LnvNode view = {0u}, child = {0u};
    LnvSemanticInfo si;
    LnvValue v;
    void *state = NULL;
    float top;
    static const unsigned char want[4] = {0xA5u, 0xA5u, 0xA5u, 0xA5u};
    LNV_REQUIRE(sc_open_(&g, 100.0f));
    memset(&d, 0, sizeof(d));
    d.size = (uint32_t)sizeof(d);
    d.name = "TestPanel";
    d.base = "ScrollView";
    d.content = LNV_CONTENT_SINGLE;
    d.state_size = 4u;
    d.state_align = 4u;
    d.flags = LNV_WIDGET_CLASS_EXTENDS_BASE;
    LNV_REQUIRE(lnv_ui_register_widget(g.ui, &d, &id) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(g.ui, id, &view) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(g.ui, LNV_WIDGET_COLUMN, &child) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(g.ui, child, LNV_PROP_HEIGHT, lnv_length_dp(500.0f)));
    LNV_CHECK_OK(lnv_node_append(g.ui, view, child));
    LNV_CHECK_OK(lnv_node_set_length(g.ui, view, LNV_PROP_HEIGHT, lnv_length_dp(100.0f)));
    LNV_CHECK_OK(lnv_node_append(g.ui, lnv_ui_root(g.ui), view));
    LNV_CHECK_OK(lnv_node_widget_state(g.ui, view, id, &state));
    LNV_REQUIRE(state != NULL);
    memcpy(state, want, sizeof(want));
    sc_frame_(&g, SC_FRAME_60);
    sc_frame_(&g, SC_FRAME_60);
    LNV_CHECK(memcmp(state, want, sizeof(want)) == 0);
    si = lnv_semantic_info_init(); /* reads what is in the state of a ScrollView */
    LNV_CHECK_OK(lnv_ui_semantic_info(g.ui, lnv_semantic_id_node(view), &si));
    LNV_CHECK((si.base.actions & LNV_SEM_ACTION_SCROLL) != 0u);
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_POINT;
    v.u.vec2 = lnv_vec2(-1.0f, 50.0f);
    top = lnv_node_window_bounds(g.ui, child).y;
    LNV_CHECK_OK(lnv_ui_semantic_action_ex(g.ui, lnv_semantic_id_node(view), LNV_SEM_ACTION_SCROLL, &v));
    sc_frame_(&g, SC_FRAME_60);
    LNV_CHECK_NEAR(lnv_node_window_bounds(g.ui, child).y, top - 200.0f, 0.0f);
    LNV_CHECK_OK(lnv_scroll_view_scroll_to(g.ui, view, lnv_vec2(0.0f, 30.0f), false));
    sc_frame_(&g, SC_FRAME_60);
    LNV_CHECK_NEAR(lnv_node_window_bounds(g.ui, child).y, top - 30.0f, 0.0f);
    LNV_CHECK_NEAR(lnv_node_window_bounds(g.ui, child).h, 500.0f, 0.0f);
    LNV_CHECK(lnv_node_window_bounds(g.ui, child).w > 0.0f);
    LNV_CHECK(memcmp(state, want, sizeof(want)) == 0);
    sc_close_(&g);
}

/* KI-1272: Scrollbar step must clamp negative dt across clock_generation jumps to 0 (no negative
 * thumb width / endless redraws) and saturate deadline additions near INT64_MAX without signed UB. */
static void test_ui_scroll_bar_clock_jump_and_max_time(void)
{
    ScRig_ g;
    LnvUiFrameInfo fi;
    int i;

    /* 1. Clock generation jump backwards while overlay bar is mid-fade-in / widening. */
    LNV_REQUIRE(sc_open_(&g, 1000.0f));
    LNV_CHECK_OK(lnv_node_set_enum(g.ui, g.view, LNV_PROP_SCROLL_BAR_STYLE, LNV_PROP_SCROLL_BAR_STYLE_OVERLAY));
    fi = lnv_ui_frame_info_default();
    fi.width = 200.0f;
    fi.height = 200.0f;
    fi.content_scale = 1.0f;
    fi.clock_generation = 0u;
    fi.time_ns = INT64_C(100) * LNV_NS_PER_SEC;
    g.t = fi.time_ns;
    LNV_CHECK_OK(lnv_ui_begin_frame(g.ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(g.ui));

    /* Hover over scrollbar track so fade-in and widening are in progress (!settled). */
    sb_pointer_(&g, LNV_EVENT_POINTER_MOVE, 196.0f, 100.0f, 0u);
    fi.time_ns += SC_FRAME_60;
    g.t = fi.time_ns;
    LNV_CHECK_OK(lnv_ui_begin_frame(g.ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(g.ui));

    /* Jump backwards in time with a new clock_generation. */
    fi.clock_generation = 1u;
    fi.time_ns = LNV_NS_PER_SEC;
    g.t = fi.time_ns;
    LNV_CHECK_OK(lnv_ui_begin_frame(g.ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(g.ui));
    /* Stepping 60 frames (~1s) must settle cleanly while hovered (negative dt would diverge for ~99s). */
    for (i = 0; i < 60; ++i) {
        fi.time_ns += SC_FRAME_60;
        g.t = fi.time_ns;
        LNV_CHECK_OK(lnv_ui_begin_frame(g.ui, &fi));
        LNV_CHECK_OK(lnv_ui_update(g.ui));
    }
    LNV_CHECK(sb_over_view_(&g, 196.0f, 100.0f));
    LNV_CHECK(!lnv_ui_needs_frame(g.ui, NULL));
    sc_close_(&g);

    /* 2. Timestamps near INT64_MAX must saturate deadline additions without signed overflow UB. */
    LNV_REQUIRE(sc_open_(&g, 1000.0f));
    LNV_CHECK_OK(lnv_node_set_enum(g.ui, g.view, LNV_PROP_SCROLL_BAR_STYLE, LNV_PROP_SCROLL_BAR_STYLE_OVERLAY));
    fi = lnv_ui_frame_info_default();
    fi.width = 200.0f;
    fi.height = 200.0f;
    fi.content_scale = 1.0f;
    fi.clock_generation = 1u;
    fi.time_ns = INT64_MAX - 1000;
    g.t = fi.time_ns;
    LNV_CHECK_OK(lnv_ui_begin_frame(g.ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(g.ui));
    sb_pointer_(&g, LNV_EVENT_POINTER_MOVE, 196.0f, 150.0f, 0u);
    fi.time_ns = INT64_MAX - 700;
    g.t = fi.time_ns;
    LNV_CHECK_OK(lnv_ui_begin_frame(g.ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(g.ui));
    sb_pointer_(&g, LNV_EVENT_POINTER_DOWN, 196.0f, 150.0f, 0u);
    fi.time_ns = INT64_MAX - 500;
    g.t = fi.time_ns;
    LNV_CHECK_OK(lnv_ui_begin_frame(g.ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(g.ui));
    LNV_CHECK_EQ_U64(g.ui->bar_drag.node.id, g.view.id);
    LNV_CHECK(g.ui->bar_drag.page_at_ns == INT64_MAX);
    /* Advancing to INT64_MAX hits the repeat branch (now >= page_at_ns) without signed overflow. */
    fi.time_ns = INT64_MAX;
    g.t = fi.time_ns;
    LNV_CHECK_OK(lnv_ui_begin_frame(g.ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(g.ui));
    LNV_CHECK(g.ui->bar_drag.page_at_ns == INT64_MAX);
    sb_pointer_(&g, LNV_EVENT_POINTER_UP, 196.0f, 150.0f, 0u);
    LNV_CHECK_OK(lnv_ui_begin_frame(g.ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(g.ui));
    sc_close_(&g);
}

/* KI-322: lnv_scroll_view_scroll_to while content is pending layout defers clamping until layout,
 * and yields to any user/manual scroll that happens in between. */
static void test_scroll_to_while_content_grows(void)
{
    ScRig_ g;
    LnvRect cb;

    LNV_REQUIRE(sc_open_(&g, 2000.0f));
    LNV_CHECK_OK(lnv_scroll_view_scroll_to(g.ui, g.view, lnv_vec2(0.0f, 500.0f), false));
    sc_frame_(&g, SC_FRAME_60);
    LNV_CHECK_NEAR(sc_at_(&g, g.view), 500.0f, 0.5f);

    /* 1. Content grows 2000 -> 4000 (max 3800) and app immediately scrolls to 3500 before layout. */
    LNV_CHECK_OK(lnv_node_set_length(g.ui, g.content, LNV_PROP_HEIGHT, lnv_length_dp(4000.0f)));
    LNV_CHECK_OK(lnv_scroll_view_scroll_to(g.ui, g.view, lnv_vec2(0.0f, 3500.0f), false));
    sc_frame_(&g, SC_FRAME_60);
    LNV_CHECK_NEAR(sc_at_(&g, g.view), 3500.0f, 0.5f);
    cb = lnv_node_window_bounds(g.ui, g.content);
    LNV_CHECK_NEAR(cb.y, -3500.0f, 1.0f);

    /* 2. Target above new max (4500 - 200 = 4300) is clamped after layout. */
    LNV_CHECK_OK(lnv_node_set_length(g.ui, g.content, LNV_PROP_HEIGHT, lnv_length_dp(4500.0f)));
    LNV_CHECK_OK(lnv_scroll_view_scroll_to(g.ui, g.view, lnv_vec2(0.0f, 9999.0f), false));
    sc_frame_(&g, SC_FRAME_60);
    LNV_CHECK_NEAR(sc_at_(&g, g.view), 4300.0f, 0.5f);

    /* 3. Animated scroll_to while content grows animates to the new target after layout. */
    LNV_CHECK_OK(lnv_node_set_length(g.ui, g.content, LNV_PROP_HEIGHT, lnv_length_dp(6000.0f)));
    LNV_CHECK_OK(lnv_scroll_view_scroll_to(g.ui, g.view, lnv_vec2(0.0f, 5500.0f), true));
    (void)sc_settle_(&g, SC_FRAME_60);
    LNV_CHECK_NEAR(sc_at_(&g, g.view), 5500.0f, 1.0f);

    /* 4. User scrolls via wheel between scroll_to and layout: user scroll wins over pending target. */
    LNV_CHECK_OK(lnv_node_set_length(g.ui, g.content, LNV_PROP_HEIGHT, lnv_length_dp(8000.0f)));
    LNV_CHECK_OK(lnv_scroll_view_scroll_to(g.ui, g.view, lnv_vec2(0.0f, 7500.0f), false));
    sc_wheel_(&g, 2.0f, 0u); /* scroll up from 5500 */
    (void)sc_settle_(&g, SC_FRAME_60);
    LNV_CHECK(sc_at_(&g, g.view) < 5500.0f);

    /* 5. Direct LNV_PROP_SCROLL_OFFSET write between scroll_to and layout also wins. */
    LNV_CHECK_OK(lnv_node_set_length(g.ui, g.content, LNV_PROP_HEIGHT, lnv_length_dp(9000.0f)));
    LNV_CHECK_OK(lnv_scroll_view_scroll_to(g.ui, g.view, lnv_vec2(0.0f, 8500.0f), false));
    LNV_CHECK_OK(sc_offset_(&g, g.view, 0.0f, 100.0f));
    sc_frame_(&g, SC_FRAME_60);
    LNV_CHECK_NEAR(sc_at_(&g, g.view), 100.0f, 0.5f);

    sc_close_(&g);
}

/* KI-354: ListView with an estimate far from actual row heights must use measured average and settle quickly. */
static void test_list_far_off_estimate_settles_fast(void)
{
    static const struct { float estimate, h; } cases[] = {
        {200.0f, 28.0f},
        {10000.0f, 20.0f},
        {500.0f, 5.0f},
    };
    size_t c;
    int pre;
    for (c = 0u; c < sizeof(cases) / sizeof(cases[0]); ++c) {
        for (pre = 0; pre < 2; ++pre) {
            static const uint32_t targets[2] = {500u, 999u};
            size_t ti;
            for (ti = 0u; ti < 2u; ++ti) {
                ScListRig_ l;
                int frames;
                float at, want = 300.0f - cases[c].h;
                LNV_REQUIRE(sc_list_open_(&l, 1000u, cases[c].estimate, cases[c].h));
                if (pre == 1) sc_frame_(&l.g, SC_FRAME_60);
                LNV_CHECK_OK(lnv_list_view_scroll_to_index(l.g.ui, l.list, targets[ti], LNV_LIST_SCROLL_END, false));
                frames = sc_settle_(&l.g, SC_FRAME_60);
                at = sc_row_top_(&l.g, l.list, targets[ti]);
                LNV_CHECK(frames <= 12);
                LNV_CHECK_NEAR(at, want, 1.0f);
                sc_list_close_(&l);
            }
        }
    }
    /* Initial settle from top when estimate is huge (10000 vs 20, 500 vs 5) must also be fast. */
    for (c = 1u; c < sizeof(cases) / sizeof(cases[0]); ++c) {
        ScListRig_ l;
        int frames;
        LNV_REQUIRE(sc_list_open_(&l, 1000u, cases[c].estimate, cases[c].h));
        frames = sc_settle_(&l.g, SC_FRAME_60);
        LNV_CHECK(frames <= 12);
        LNV_CHECK_NEAR(sc_row_top_(&l.g, l.list, 0u), 1.0f, 1.0f);
        sc_list_close_(&l);
    }
    /* Heterogeneous row heights (20..116, mean 68) with far-off estimate 200 -> exact END alignment. */
    {
        ScListRig_ l;
        int frames;
        float h999 = sc_row_height_(1000u + 999u);
        LNV_REQUIRE(sc_list_open_(&l, 1000u, 200.0f, 0.0f));
        sc_frame_(&l.g, SC_FRAME_60);
        LNV_CHECK_OK(lnv_list_view_scroll_to_index(l.g.ui, l.list, 999u, LNV_LIST_SCROLL_END, false));
        frames = sc_settle_(&l.g, SC_FRAME_60);
        LNV_CHECK(frames <= 12);
        LNV_CHECK_NEAR(sc_row_top_(&l.g, l.list, 999u), 300.0f - h999, 1.5f);
        sc_list_close_(&l);
    }
}

/* ==== Million-row smooth scroll (KI-051) ====================================================== */

typedef struct ScMillionTree_ {
    LnvTreeModel base;
    uint32_t count;
} ScMillionTree_;

static uint32_t sc_mtree_child_count_(const LnvTreeModel *m, uint64_t parent_id)
{
    return parent_id == LNV_TREE_ROOT_ID ? ((const ScMillionTree_ *)m)->count : 0u;
}

static uint64_t sc_mtree_child_id_(const LnvTreeModel *m, uint64_t parent_id, uint32_t child_index)
{
    LNV_UNUSED(m);
    return parent_id == LNV_TREE_ROOT_ID ? (uint64_t)child_index + 1ull : 0ull;
}

static bool sc_mtree_has_children_(const LnvTreeModel *m, uint64_t node_id)
{
    LNV_UNUSED(m);
    return node_id == LNV_TREE_ROOT_ID;
}

static LnvResult sc_mtree_create_item_(LnvUi *ui, uint32_t view_type, void *user, LnvNode *out_node)
{
    LNV_UNUSED(view_type);
    LNV_UNUSED(user);
    return lnv_node_create(ui, LNV_WIDGET_STACK, out_node);
}

static void sc_mtree_bind_item_(LnvUi *ui, LnvNode item_node, const LnvTreeModel *model,
                                uint64_t node_id, uint32_t depth, bool expanded, bool has_children, void *user)
{
    LNV_UNUSED(model);
    LNV_UNUSED(depth);
    LNV_UNUSED(expanded);
    LNV_UNUSED(has_children);
    LNV_UNUSED(user);
    lnv_node_set_user(ui, item_node, (void *)(uintptr_t)node_id);
}

static LnvResult sc_mtable_create_cell_(LnvUi *ui, uint32_t column_id, void *user, LnvNode *out_cell)
{
    LNV_UNUSED(column_id);
    LNV_UNUSED(user);
    return lnv_node_create(ui, LNV_WIDGET_STACK, out_cell);
}

static void sc_mtable_bind_cell_(LnvUi *ui, LnvNode cell_node, const LnvListModel *model,
                                 uint32_t row_index, uint32_t column_id, void *user)
{
    LNV_UNUSED(model);
    LNV_UNUSED(column_id);
    LNV_UNUSED(user);
    lnv_node_set_user(ui, cell_node, (void *)(uintptr_t)(1000u + row_index));
}

/* Measure rendered Y of a bound row/cell whose user pointer equals `tag`, relative to `container`. */
static float sc_tagged_child_y_(const ScRig_ *g, LnvNode container, uintptr_t tag)
{
    LnvNode c = lnv_node_first_child(g->ui, container);
    float base_y = lnv_node_window_bounds(g->ui, container).y;
    while (c.id != 0u) {
        if (lnv_node_user(g->ui, c) == (void *)tag) {
            return lnv_node_window_bounds(g->ui, c).y - base_y;
        }
        c = lnv_node_next_sibling(g->ui, c);
    }
    return SC_NOWHERE;
}

static void sc_wheel_at_(ScRig_ *g, float x, float y, float dy)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_POINTER_WHEEL;
    ev.timestamp_ns = g->t;
    ev.u.pointer.x = x;
    ev.u.pointer.y = y;
    ev.u.pointer.wheel_y = dy;
    LNV_CHECK_OK(lnv_ui_push_event(g->ui, &ev));
}

/* KI-051: smooth scroll near the end of 1,000,000 rows (y ~ 2.8e7, where float ULP = 2 DIP) must stay
 * monotonic with < 1 DIP step error against the small-offset spring trajectory in ListView, TableView, TreeView. */
static void test_million_rows_smooth(void)
{
    enum { NROWS = 1000000u, ANCHOR_ROW = 999900u, MAX_FRAMES = 64 };
    float ref_disp[MAX_FRAMES];
    int ref_frames = 0, k;

    /* 1. Capture exact small-offset reference trajectory for 1 wheel notch (+48 DIP) at scale 1.0. */
    {
        ScListRig_ l;
        float y0;
        int64_t deadline;
        LNV_REQUIRE(sc_list_open_(&l, 1000u, 28.0f, 28.0f));
        LNV_CHECK_OK(lnv_node_set_float(l.g.ui, l.list, LNV_PROP_ITEM_EXTENT, 28.0f));
        LNV_CHECK_OK(lnv_node_set_enum(l.g.ui, l.list, LNV_PROP_SCROLL_BAR_STYLE, LNV_PROP_SCROLL_BAR_STYLE_CLASSIC));
        sc_frame_(&l.g, SC_FRAME_60);
        LNV_CHECK_OK(lnv_list_view_scroll_to_index(l.g.ui, l.list, 100u, LNV_LIST_SCROLL_START, false));
        sc_frame_(&l.g, SC_FRAME_60);
        y0 = sc_row_top_(&l.g, l.list, 104u);
        LNV_REQUIRE(y0 > 80.0f && y0 < 160.0f);
        sc_wheel_at_(&l.g, 100.0f, 100.0f, -1.0f);
        for (k = 0; k < MAX_FRAMES; ++k) {
            float yk;
            sc_frame_(&l.g, SC_FRAME_60);
            yk = sc_row_top_(&l.g, l.list, 104u);
            LNV_REQUIRE(yk > SC_NOWHERE + 1.0f);
            ref_disp[k] = y0 - yk;
            ref_frames = k + 1;
            if (!lnv_ui_needs_frame(l.g.ui, &deadline)) break;
        }
        LNV_CHECK(ref_frames >= 6 && ref_frames < MAX_FRAMES);
        LNV_CHECK_NEAR(ref_disp[ref_frames - 1], 48.0f, 0.01f);
        sc_list_close_(&l);
    }

    /* 2. ListView: 1,000,000 rows near end, with two-way scrollOffset binding + wheel and scroll_to_index(animate=true). */
    {
        ScListRig_ l;
        LnvStore *store = NULL;
        LnvBindingDesc bd = lnv_binding_desc_default();
        LnvValue init_v;
        float y0, prev_disp = 0.0f;
        int64_t deadline;
        LNV_REQUIRE(sc_list_open_(&l, NROWS, 28.0f, 28.0f));
        LNV_CHECK_OK(lnv_node_set_float(l.g.ui, l.list, LNV_PROP_ITEM_EXTENT, 28.0f));
        LNV_CHECK_OK(lnv_node_set_enum(l.g.ui, l.list, LNV_PROP_SCROLL_BAR_STYLE, LNV_PROP_SCROLL_BAR_STYLE_CLASSIC));
        LNV_CHECK_OK(lnv_store_create(l.g.ctx, NULL, &store));
        memset(&init_v, 0, sizeof(init_v));
        init_v.type = LNV_VALUE_POINT;
        init_v.u.vec2 = lnv_vec2(0.0f, (float)((double)ANCHOR_ROW * 28.0));
        LNV_CHECK_OK(lnv_store_set(store, "off", &init_v));
        bd.model = lnv_store_model(store);
        bd.path = "off";
        bd.mode = LNV_BINDING_TWO_WAY;
        LNV_CHECK_OK(lnv_node_bind(l.g.ui, l.list, LNV_PROP_SCROLL_OFFSET, &bd, NULL));
        sc_frame_(&l.g, SC_FRAME_60);
        y0 = sc_row_top_(&l.g, l.list, ANCHOR_ROW + 4u);
        LNV_REQUIRE(y0 > 80.0f && y0 < 160.0f);

        /* Wheel smooth scroll with two-way binding echoing rounded float back every frame. */
        sc_wheel_at_(&l.g, 100.0f, 100.0f, -1.0f);
        for (k = 0; k < MAX_FRAMES; ++k) {
            float yk, disp, ref_d = k < ref_frames ? ref_disp[k] : ref_disp[ref_frames - 1];
            float ref_step = k == 0 ? ref_d : (ref_d - (k - 1 < ref_frames ? ref_disp[k - 1] : ref_disp[ref_frames - 1]));
            sc_frame_(&l.g, SC_FRAME_60);
            /* Force a store echo of the rounded float value (simulating external two-way binding refresh). */
            {
                LnvValue cur_v;
                LNV_CHECK_OK(lnv_store_get(store, "off", &cur_v));
                LNV_CHECK_OK(lnv_node_set(l.g.ui, l.list, LNV_PROP_SCROLL_OFFSET, &cur_v));
            }
            yk = sc_row_top_(&l.g, l.list, ANCHOR_ROW + 4u);
            LNV_REQUIRE(yk > SC_NOWHERE + 1.0f);
            disp = y0 - yk;
            LNV_CHECK(disp >= prev_disp - 1e-4f);
            LNV_CHECK_NEAR(disp, ref_d, 0.99f);
            LNV_CHECK_NEAR(disp - prev_disp, ref_step, 0.99f);
            prev_disp = disp;
            if (!lnv_ui_needs_frame(l.g.ui, &deadline)) break;
        }
        LNV_CHECK_NEAR(prev_disp, 48.0f, 0.5f);

        /* Animated scroll_to_index near the end (+3 rows = +84 DIP). */
        y0 = sc_row_top_(&l.g, l.list, ANCHOR_ROW + 6u);
        prev_disp = 0.0f;
        LNV_CHECK_OK(lnv_list_view_scroll_to_index(l.g.ui, l.list, ANCHOR_ROW + 5u, LNV_LIST_SCROLL_START, true));
        for (k = 0; k < MAX_FRAMES; ++k) {
            float yk, disp;
            sc_frame_(&l.g, SC_FRAME_60);
            yk = sc_row_top_(&l.g, l.list, ANCHOR_ROW + 6u);
            LNV_REQUIRE(yk > SC_NOWHERE + 1.0f);
            disp = y0 - yk;
            LNV_CHECK(disp >= prev_disp - 1e-4f);
            prev_disp = disp;
            if (!lnv_ui_needs_frame(l.g.ui, &deadline)) break;
        }
        LNV_CHECK_NEAR(sc_row_top_(&l.g, l.list, ANCHOR_ROW + 5u), 1.0f, 1.0f);
        LNV_CHECK_OK(lnv_list_view_set_model(l.g.ui, l.list, NULL));
        lnv_ui_destroy(l.g.ui);
        lnv_store_destroy(store);
        LNV_CHECK_EQ_U64(lnv_context_live_objects(l.g.ctx), 0u);
        lnv_context_destroy(l.g.ctx);
    }

    /* 3. TableView: 1,000,000 rows near end (even 28 DIP and odd 29 DIP row heights). */
    {
        ScRig_ g;
        ScList_ model;
        LnvListModelVtbl mvtbl;
        LnvTableColumnDesc col = lnv_table_column_desc_default();
        LnvTableCellDelegate del = lnv_table_cell_delegate_default();
        LnvNode tv;
        float y0, prev_disp = 0.0f, y_next;
        int64_t deadline;
        col.column_id = 1u;
        col.title_utf8 = "Col";
        col.width_dip = 200.0f;
        LNV_REQUIRE(sc_open_(&g, 100.0f));
        LNV_CHECK_OK(lnv_ui_register_builtin_widgets(g.ui, LNV_WIDGETS_PRO));
        lnv_node_destroy(g.ui, g.view);

        memset(&mvtbl, 0, sizeof(mvtbl));
        memset(&model, 0, sizeof(model));
        mvtbl.size = (uint32_t)sizeof(mvtbl);
        mvtbl.count = sc_list_count_;
        mvtbl.item_key = sc_list_key_;
        mvtbl.subscribe = sc_list_subscribe_;
        mvtbl.unsubscribe = sc_list_unsubscribe_;
        model.base.vtbl = &mvtbl;
        model.count = NROWS;
        del.create_cell = sc_mtable_create_cell_;
        del.bind_cell = sc_mtable_bind_cell_;

        LNV_CHECK_OK(lnv_node_create(g.ui, LNV_WIDGET_TABLE_VIEW, &tv));
        LNV_CHECK_OK(lnv_node_set_length(g.ui, tv, LNV_PROP_WIDTH, lnv_length_dp(400.0f)));
        LNV_CHECK_OK(lnv_node_set_length(g.ui, tv, LNV_PROP_HEIGHT, lnv_length_dp(300.0f)));
        LNV_CHECK_OK(lnv_node_set_float(g.ui, tv, LNV_PROP_ROW_HEIGHT, 28.0f));
        LNV_CHECK_OK(lnv_node_set_bool(g.ui, tv, LNV_PROP_SMOOTH_SCROLL, true));
        LNV_CHECK_OK(lnv_node_set_enum(g.ui, tv, LNV_PROP_SCROLL_BAR_STYLE, LNV_PROP_SCROLL_BAR_STYLE_CLASSIC));
        LNV_CHECK_OK(lnv_node_append(g.ui, lnv_ui_root(g.ui), tv));
        LNV_CHECK_OK(lnv_table_view_set_columns(g.ui, tv, &col, 1u));
        LNV_CHECK_OK(lnv_table_view_set_delegate(g.ui, tv, &del));
        LNV_CHECK_OK(lnv_table_view_set_model(g.ui, tv, &model.base));
        LNV_CHECK_OK(sc_offset_(&g, tv, 0.0f, (float)((double)ANCHOR_ROW * 28.0)));
        sc_frame_(&g, SC_FRAME_60);

        y0 = sc_tagged_child_y_(&g, tv, (uintptr_t)(1000u + ANCHOR_ROW + 4u));
        LNV_REQUIRE(y0 > 80.0f && y0 < 200.0f);
        sc_wheel_at_(&g, 100.0f, 100.0f, -1.0f);
        for (k = 0; k < MAX_FRAMES; ++k) {
            float yk, disp, ref_d = k < ref_frames ? ref_disp[k] : ref_disp[ref_frames - 1];
            float ref_step = k == 0 ? ref_d : (ref_d - (k - 1 < ref_frames ? ref_disp[k - 1] : ref_disp[ref_frames - 1]));
            sc_frame_(&g, SC_FRAME_60);
            yk = sc_tagged_child_y_(&g, tv, (uintptr_t)(1000u + ANCHOR_ROW + 4u));
            LNV_REQUIRE(yk > SC_NOWHERE + 1.0f);
            disp = y0 - yk;
            LNV_CHECK(disp >= prev_disp - 1e-4f);
            LNV_CHECK_NEAR(disp, ref_d, 0.99f);
            LNV_CHECK_NEAR(disp - prev_disp, ref_step, 0.99f);
            prev_disp = disp;
            if (!lnv_ui_needs_frame(g.ui, &deadline)) break;
        }
        LNV_CHECK_NEAR(prev_disp, 48.0f, 0.5f);

        /* Odd row height (29 DIP): adjacent rows near 1M must stay exactly 29 DIP apart without float ULP drift. */
        LNV_CHECK_OK(lnv_node_set_float(g.ui, tv, LNV_PROP_ROW_HEIGHT, 29.0f));
        LNV_CHECK_OK(sc_offset_(&g, tv, 0.0f, (float)((double)ANCHOR_ROW * 29.0)));
        sc_frame_(&g, SC_FRAME_60);
        y0 = sc_tagged_child_y_(&g, tv, (uintptr_t)(1000u + ANCHOR_ROW + 4u));
        y_next = sc_tagged_child_y_(&g, tv, (uintptr_t)(1000u + ANCHOR_ROW + 5u));
        LNV_CHECK_NEAR(y_next - y0, 29.0f, 0.01f);

        LNV_CHECK_OK(lnv_table_view_set_model(g.ui, tv, NULL));
        sc_close_(&g);
    }

    /* 4. TreeView: 1,000,000 visible rows near end (even 28 DIP and odd 29 DIP item extents). */
    {
        ScRig_ g;
        ScMillionTree_ model;
        LnvTreeModelVtbl tvtbl;
        LnvTreeViewDelegate del = lnv_tree_view_delegate_default();
        LnvNode tree;
        float y0, prev_disp = 0.0f, y_next;
        int64_t deadline;
        LNV_REQUIRE(sc_open_(&g, 100.0f));
        LNV_CHECK_OK(lnv_ui_register_builtin_widgets(g.ui, LNV_WIDGETS_PRO));
        lnv_node_destroy(g.ui, g.view);

        memset(&tvtbl, 0, sizeof(tvtbl));
        memset(&model, 0, sizeof(model));
        tvtbl.size = (uint32_t)sizeof(tvtbl);
        tvtbl.child_count = sc_mtree_child_count_;
        tvtbl.child_id = sc_mtree_child_id_;
        tvtbl.has_children = sc_mtree_has_children_;
        model.base.vtbl = &tvtbl;
        model.count = NROWS;
        del.create_item = sc_mtree_create_item_;
        del.bind_item = sc_mtree_bind_item_;

        LNV_CHECK_OK(lnv_node_create(g.ui, LNV_WIDGET_TREE_VIEW, &tree));
        LNV_CHECK_OK(lnv_node_set_length(g.ui, tree, LNV_PROP_WIDTH, lnv_length_dp(400.0f)));
        LNV_CHECK_OK(lnv_node_set_length(g.ui, tree, LNV_PROP_HEIGHT, lnv_length_dp(300.0f)));
        LNV_CHECK_OK(lnv_node_set_float(g.ui, tree, LNV_PROP_ITEM_EXTENT, 28.0f));
        LNV_CHECK_OK(lnv_node_set_bool(g.ui, tree, LNV_PROP_SMOOTH_SCROLL, true));
        LNV_CHECK_OK(lnv_node_set_enum(g.ui, tree, LNV_PROP_SCROLL_BAR_STYLE, LNV_PROP_SCROLL_BAR_STYLE_CLASSIC));
        LNV_CHECK_OK(lnv_node_append(g.ui, lnv_ui_root(g.ui), tree));
        LNV_CHECK_OK(lnv_tree_view_set_delegate(g.ui, tree, &del));
        LNV_CHECK_OK(lnv_tree_view_set_model(g.ui, tree, &model.base));
        LNV_CHECK_OK(sc_offset_(&g, tree, 0.0f, (float)((double)ANCHOR_ROW * 28.0)));
        sc_frame_(&g, SC_FRAME_60);

        y0 = sc_tagged_child_y_(&g, tree, (uintptr_t)(ANCHOR_ROW + 5u));
        LNV_REQUIRE(y0 > 80.0f && y0 < 200.0f);
        sc_wheel_at_(&g, 100.0f, 100.0f, -1.0f);
        for (k = 0; k < MAX_FRAMES; ++k) {
            float yk, disp, ref_d = k < ref_frames ? ref_disp[k] : ref_disp[ref_frames - 1];
            float ref_step = k == 0 ? ref_d : (ref_d - (k - 1 < ref_frames ? ref_disp[k - 1] : ref_disp[ref_frames - 1]));
            sc_frame_(&g, SC_FRAME_60);
            yk = sc_tagged_child_y_(&g, tree, (uintptr_t)(ANCHOR_ROW + 5u));
            LNV_REQUIRE(yk > SC_NOWHERE + 1.0f);
            disp = y0 - yk;
            LNV_CHECK(disp >= prev_disp - 1e-4f);
            LNV_CHECK_NEAR(disp, ref_d, 0.99f);
            LNV_CHECK_NEAR(disp - prev_disp, ref_step, 0.99f);
            prev_disp = disp;
            if (!lnv_ui_needs_frame(g.ui, &deadline)) break;
        }
        LNV_CHECK_NEAR(prev_disp, 48.0f, 0.5f);

        /* Odd item extent (29 DIP): adjacent rows near 1M must stay exactly 29 DIP apart without float ULP drift. */
        LNV_CHECK_OK(lnv_node_set_float(g.ui, tree, LNV_PROP_ITEM_EXTENT, 29.0f));
        LNV_CHECK_OK(sc_offset_(&g, tree, 0.0f, (float)((double)ANCHOR_ROW * 29.0)));
        sc_frame_(&g, SC_FRAME_60);
        y0 = sc_tagged_child_y_(&g, tree, (uintptr_t)(ANCHOR_ROW + 5u));
        y_next = sc_tagged_child_y_(&g, tree, (uintptr_t)(ANCHOR_ROW + 6u));
        LNV_CHECK_NEAR(y_next - y0, 29.0f, 0.01f);

        LNV_CHECK_OK(lnv_tree_view_set_model(g.ui, tree, NULL));
        sc_close_(&g);
    }
}

LNV_TEST_SUITE(ui_scroll) = {
    {"ui.scroll.wheel_glides", test_wheel_glides},
    {"ui.scroll.same_path_at_60_and_144_hz", test_same_path_at_60_and_144_hz},
    {"ui.scroll.more_notches_keep_the_speed", test_more_notches_keep_the_speed},
    {"ui.scroll.never_past_the_end", test_never_past_the_end},
    {"ui.scroll.touchpad_is_direct", test_touchpad_is_direct},
    {"ui.scroll.direct_without_smooth_scroll", test_direct_without_smooth_scroll},
    {"ui.scroll.outer_view_waits_for_the_target", test_outer_view_waits_for_the_target},
    {"ui.scroll.functions_and_property", test_functions_and_property},
    {"ui.scroll.two_way_binding_does_not_stop_it", test_two_way_binding_does_not_stop_it},
    {"ui.scroll.handlers_may_interfere", test_handlers_may_interfere},
    {"ui.scroll.content_gets_shorter", test_content_gets_shorter},
    {"ui.scroll.list_finds_a_row_of_unknown_height", test_list_finds_a_row_of_unknown_height},
    {"ui.scroll.list_arrives_at_smaller_rows", test_list_arrives_at_smaller_rows},
    {"ui.scroll.list_handler_at_the_end", test_list_handler_at_the_end},
    {"ui.scroll.list_has_no_gap", test_list_has_no_gap},
    {"ui.scroll.list_of_tiny_rows_rests", test_list_of_tiny_rows_rests},
    {"ui.scroll.new_model_stops_the_motion", test_new_model_stops_the_motion},
    {"ui.scroll.diagonal_wheel", test_diagonal_wheel},
    {"ui.scroll.horizontal_list_page", test_horizontal_list_page},
    {"ui.scroll.no_event_without_movement", test_no_event_without_movement},
    {"ui.scroll.list_offset_after_a_key", test_list_offset_after_a_key},
    {"ui.scroll.before_the_first_layout", test_scroll_before_the_first_layout},
    {"ui.scroll.into_view_ends_the_glide", test_into_view_ends_the_glide},
    {"ui.scroll.list_jumps_far", test_list_jumps_far},
    {"ui.scroll.bar_comes_and_goes", test_ui_scroll_bar_comes_and_goes},
    {"ui.scroll.bar_drag_and_page", test_ui_scroll_bar_drag_and_page},
    {"ui.scroll.bar_both_axes", test_ui_scroll_bar_both_axes},
    {"ui.scroll.bar_in_the_padding", test_ui_scroll_bar_in_the_padding},
    {"ui.scroll.bar_drag_goes_on", test_ui_scroll_bar_drag_goes_on},
    {"ui.scroll.bar_thumb_gets_short", test_ui_scroll_bar_thumb_gets_short},
    {"ui.scroll.bar_takes_every_press", test_ui_scroll_bar_takes_every_press},
    {"ui.scroll.bar_missed_release", test_ui_scroll_bar_missed_release},
    {"ui.scroll.bar_pen_and_finger", test_ui_scroll_bar_pen_and_finger},
    {"ui.scroll.bar_inside_a_page", test_ui_scroll_bar_inside_a_page},
    {"ui.scroll.bar_into_view", test_ui_scroll_bar_into_view},
    {"ui.scroll.bar_always_and_disabled", test_ui_scroll_bar_always_and_disabled},
    {"ui.scroll.derived_class", test_ui_scroll_derived_class},
    {"ui.scroll.bar_clock_jump_and_max_time", test_ui_scroll_bar_clock_jump_and_max_time},
    {"ui.scroll.scroll_to_while_content_grows", test_scroll_to_while_content_grows},
    {"ui.scroll.list_far_off_estimate_settles_fast", test_list_far_off_estimate_settles_fast},
    {"ui.scroll.million_rows_smooth", test_million_rows_smooth},
};
LNV_TEST_SUITE_COUNT(ui_scroll);
