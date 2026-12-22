/*
 * Lunivect UI tests: how content moves when the wheel or an animated scroll function sends it, and scrollbars
 * (RFC-0037 §3 and §4).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lunivect/ui.h"
#include "lunivect/ui_widgets.h"

#include <math.h>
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

static void sc_row_bind_(LnvUi *ui, LnvNode item, const LnvListModel *m, uint32_t index, void *user)
{
    uint32_t id = (uint32_t)sc_list_key_(m, index);
    LNV_UNUSED(user);
    (void)lnv_node_set_length(ui, item, LNV_PROP_HEIGHT, lnv_length_dp(sc_row_height_(id)));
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

static void sb_pointer_(ScRig_ *g, LnvEventType type, float x, float y, LnvKeyMods mods)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.timestamp_ns = g->t;
    ev.u.pointer.pointer_id = 1u;
    ev.u.pointer.x = x;
    ev.u.pointer.y = y;
    ev.u.pointer.mods = mods;
    ev.u.pointer.button = type == LNV_EVENT_POINTER_MOVE ? LNV_BUTTON_NONE : LNV_BUTTON_LEFT;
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

    /* Taken out of the tree with the button down: it does not page on by itself. */
    LNV_REQUIRE(sc_open_(&g, 100000.0f));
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
    {"ui.scroll.bar_comes_and_goes", test_ui_scroll_bar_comes_and_goes},
    {"ui.scroll.bar_drag_and_page", test_ui_scroll_bar_drag_and_page},
    {"ui.scroll.bar_both_axes", test_ui_scroll_bar_both_axes},
};
LNV_TEST_SUITE_COUNT(ui_scroll);
