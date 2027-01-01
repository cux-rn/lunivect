/*
 * Lunivect UI tests: the cursor is always that of what is under the pointer now, or of what the pointer is held by (KI-2203,
 * RFC-0043 §18.2).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "test_synth_font.h"
#include "lunivect/ui.h"
#include "lunivect/ui_custom.h"
#include "lunivect/ui_drag.h"
#include "lunivect/ui_pro.h"
#include "lunivect/ui_widgets.h"
#include "ui_internal.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define CU_W 500.0f
#define CU_H 400.0f

typedef struct CuRig_ {
    LnvTrackingAllocator ta;
    LnvContext *ctx;
    LnvTextEngine *text;
    LnvFontCollection *fonts;
    uint8_t *ttf;
    LnvUi *ui;
    int64_t t;
    LnvNode board;
    LnvWidgetClassId pad;    /* a widget that chooses its cursor itself */
    LnvSystemCursor cursor;  /* what the host has been told */
    uint32_t calls;
} CuRig_;

/* The left half says one thing, the right half another; while it is held it is a third. */
static bool cu_pad_event_(const LnvWidgetSelf *self, LnvUiEvent *e)
{
    bool *held = (bool *)self->state;
    if (e->type == LNV_UI_EVENT_POINTER_DOWN) *held = true;
    if (e->type == LNV_UI_EVENT_POINTER_UP || e->type == LNV_UI_EVENT_POINTER_CANCEL) *held = false;
    if (e->type == LNV_UI_EVENT_POINTER_DOWN || e->type == LNV_UI_EVENT_POINTER_MOVE || e->type == LNV_UI_EVENT_POINTER_UP) {
        LnvSystemCursor c = e->position.x < 50.0f ? LNV_CURSOR_CROSSHAIR : LNV_CURSOR_MOVE;
        if (*held) c = e->position.x > 150.0f ? LNV_CURSOR_NOT_ALLOWED : LNV_CURSOR_WAIT;
        LNV_CHECK_OK(lnv_node_set_enum(self->ui, self->node, LNV_PROP_CURSOR, c));
    }
    return false;
}

static LnvResult cu_host_cursor_(void *user, LnvSystemCursor cursor)
{
    CuRig_ *g = (CuRig_ *)user;
    g->cursor = cursor;
    g->calls++;
    return LNV_OK;
}

static LnvNode cu_node_(CuRig_ *g, LnvNode parent, LnvWidgetClassId cls, float x, float y, float w, float h)
{
    LnvNode n = {0u};
    LNV_CHECK_OK(lnv_node_create(g->ui, cls, &n));
    LNV_CHECK_OK(lnv_node_append(g->ui, parent, n));
    if (lnv_node_eq(parent, g->board)) {
        LNV_CHECK_OK(lnv_node_set_length(g->ui, n, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(x)));
        LNV_CHECK_OK(lnv_node_set_length(g->ui, n, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(y)));
    }
    if (w > 0.0f) LNV_CHECK_OK(lnv_node_set_length(g->ui, n, LNV_PROP_WIDTH, lnv_length_dp(w)));
    if (h > 0.0f) LNV_CHECK_OK(lnv_node_set_length(g->ui, n, LNV_PROP_HEIGHT, lnv_length_dp(h)));
    return n;
}

static LnvNode cu_with_(CuRig_ *g, LnvNode n, LnvSystemCursor cursor)
{
    LNV_CHECK_OK(lnv_node_set_enum(g->ui, n, LNV_PROP_CURSOR, cursor));
    return n;
}

static bool cu_open_(CuRig_ *g)
{
    static LnvWidgetCallbacks cb;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvUiHostServices host;
    LnvWidgetClassDesc d = lnv_widget_class_desc_default();
    LnvFontSource source;
    LnvFontCollectionDesc fd;
    size_t ttf_size = 0u;
    memset(g, 0, sizeof(*g));
    memset(&host, 0, sizeof(host));
    host.size = (uint32_t)sizeof(host);
    host.user = g;
    host.set_cursor = cu_host_cursor_;
    ud.host = &host;
    lnv_tracking_allocator_init(&g->ta, NULL);
    cd.allocator = &g->ta.iface;
    g->t = 1000000000LL;
    g->cursor = LNV_CURSOR_COUNT;
    if (lnv_context_create(&cd, &g->ctx) != LNV_OK || lnv_text_engine_create(g->ctx, NULL, &g->text) != LNV_OK) return false;
    g->ttf = lnv_build_synth_multiscript_ttf("LnvTestSans", &ttf_size);
    if (g->ttf == NULL) return false;
    memset(&source, 0, sizeof(source));
    memset(&fd, 0, sizeof(fd));
    source.data = g->ttf;
    source.data_size = ttf_size;
    fd.size = (uint32_t)sizeof(fd);
    fd.sources = &source;
    fd.source_count = 1u;
    fd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
    if (lnv_font_collection_create(g->text, &fd, &g->fonts) != LNV_OK) return false;
    ud.text = g->text;
    ud.fonts = g->fonts;
    if (lnv_ui_create(g->ctx, &ud, &g->ui) != LNV_OK) return false;
    if (lnv_ui_register_builtin_widgets(g->ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO) != LNV_OK) {
        return false;
    }
    cb = lnv_widget_callbacks_init();
    cb.event = cu_pad_event_;
    d.name = "CuPad";
    d.base = "Control";
    d.callbacks = &cb;
    d.state_size = sizeof(bool);
    LNV_CHECK_OK(lnv_ui_register_widget(g->ui, &d, &g->pad));
    LNV_CHECK_OK(lnv_node_create(g->ui, LNV_WIDGET_ABSOLUTE, &g->board));
    LNV_CHECK_OK(lnv_node_append(g->ui, lnv_ui_root(g->ui), g->board));
    return true;
}

static void cu_close_(CuRig_ *g)
{
    LnvAllocStats st;
    lnv_ui_destroy(g->ui);
    lnv_font_collection_release(g->fonts);
    lnv_text_engine_destroy(g->text);
    free(g->ttf);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(g->ctx), 0u);
    lnv_context_destroy(g->ctx);
    lnv_tracking_allocator_stats(&g->ta, &st);
    LNV_CHECK_EQ_U64(st.live_bytes, 0u);
    lnv_tracking_allocator_destroy(&g->ta);
}

static void cu_frame_(CuRig_ *g)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    g->t += 16666667LL;
    fi.time_ns = g->t;
    fi.width = CU_W;
    fi.height = CU_H;
    LNV_CHECK_OK(lnv_ui_begin_frame(g->ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(g->ui));
}

static void cu_push_(CuRig_ *g, LnvEventType type, float x, float y)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.timestamp_ns = g->t;
    ev.u.pointer.pointer_id = 1u;
    ev.u.pointer.pointer_type = LNV_POINTER_MOUSE;
    ev.u.pointer.button = type == LNV_EVENT_POINTER_MOVE ? LNV_BUTTON_NONE : LNV_BUTTON_LEFT;
    ev.u.pointer.clicks = 1u;
    ev.u.pointer.x = x;
    ev.u.pointer.y = y;
    LNV_CHECK_OK(lnv_ui_push_event(g->ui, &ev));
}

/* One event, one frame: what the host knows after that is what counts. */
static LnvSystemCursor cu_send_(CuRig_ *g, LnvEventType type, float x, float y)
{
    cu_push_(g, type, x, y);
    cu_frame_(g);
    return g->cursor;
}

/* ==== The three that KI-2203 is about ======================================================== */

/* The cursor that a widget sets when it hears of a move is that of this move, not of the next one. */
static void test_same_move(void)
{
    CuRig_ g;
    LNV_REQUIRE(cu_open_(&g));
    (void)cu_node_(&g, g.board, g.pad, 0.0f, 0.0f, 100.0f, 100.0f);
    cu_frame_(&g);
    LNV_CHECK_EQ_INT(cu_send_(&g, LNV_EVENT_POINTER_MOVE, 10.0f, 10.0f), LNV_CURSOR_CROSSHAIR);
    LNV_CHECK_EQ_INT(cu_send_(&g, LNV_EVENT_POINTER_MOVE, 80.0f, 10.0f), LNV_CURSOR_MOVE);
    LNV_CHECK_EQ_INT(cu_send_(&g, LNV_EVENT_POINTER_MOVE, 20.0f, 10.0f), LNV_CURSOR_CROSSHAIR);
    LNV_CHECK_EQ_INT(cu_send_(&g, LNV_EVENT_POINTER_MOVE, 200.0f, 10.0f), LNV_CURSOR_DEFAULT);
    LNV_CHECK_EQ_U64(g.calls, 4u); /* never told twice, nor anything in between */
    cu_close_(&g);
}

/* While a button is down it is the widget that was pressed that says which cursor, wherever the pointer goes. */
static void test_while_held(void)
{
    CuRig_ g;
    LNV_REQUIRE(cu_open_(&g));
    (void)cu_node_(&g, g.board, g.pad, 0.0f, 0.0f, 100.0f, 100.0f);
    (void)cu_with_(&g, cu_node_(&g, g.board, LNV_WIDGET_BUTTON, 100.0f, 0.0f, 300.0f, 100.0f), LNV_CURSOR_POINTER);
    cu_frame_(&g);
    LNV_CHECK_EQ_INT(cu_send_(&g, LNV_EVENT_POINTER_MOVE, 120.0f, 10.0f), LNV_CURSOR_POINTER);
    LNV_CHECK_EQ_INT(cu_send_(&g, LNV_EVENT_POINTER_MOVE, 80.0f, 10.0f), LNV_CURSOR_MOVE);
    LNV_CHECK_EQ_INT(cu_send_(&g, LNV_EVENT_POINTER_DOWN, 80.0f, 10.0f), LNV_CURSOR_WAIT);
    LNV_CHECK_EQ_INT(cu_send_(&g, LNV_EVENT_POINTER_MOVE, 82.0f, 10.0f), LNV_CURSOR_WAIT);
    LNV_CHECK_EQ_INT(cu_send_(&g, LNV_EVENT_POINTER_MOVE, 120.0f, 10.0f), LNV_CURSOR_WAIT);
    LNV_CHECK_EQ_INT(cu_send_(&g, LNV_EVENT_POINTER_MOVE, 180.0f, 10.0f), LNV_CURSOR_NOT_ALLOWED);
    LNV_CHECK_EQ_INT(cu_send_(&g, LNV_EVENT_POINTER_MOVE, 120.0f, 10.0f), LNV_CURSOR_WAIT);
    LNV_CHECK_EQ_INT(cu_send_(&g, LNV_EVENT_POINTER_UP, 120.0f, 10.0f), LNV_CURSOR_POINTER); /* let go over the button */
    LNV_CHECK_EQ_INT(cu_send_(&g, LNV_EVENT_POINTER_DOWN, 120.0f, 10.0f), LNV_CURSOR_POINTER);
    LNV_CHECK_EQ_INT(cu_send_(&g, LNV_EVENT_POINTER_MOVE, 20.0f, 10.0f), LNV_CURSOR_POINTER); /* the button is held now */
    LNV_CHECK_EQ_INT(cu_send_(&g, LNV_EVENT_POINTER_UP, 20.0f, 10.0f), LNV_CURSOR_MOVE);      /* what the pad has said last */
    cu_close_(&g);
}

/* Something else than the pointer has changed. */
static void test_pointer_rests(void)
{
    CuRig_ g;
    LnvNode outer, inner;
    int64_t deadline = 0;
    uint32_t calls;
    LNV_REQUIRE(cu_open_(&g));
    outer = cu_node_(&g, g.board, LNV_WIDGET_PANEL, 0.0f, 0.0f, 100.0f, 100.0f);
    inner = cu_node_(&g, outer, LNV_WIDGET_PANEL, 0.0f, 0.0f, 100.0f, 100.0f);
    cu_frame_(&g);
    LNV_CHECK_EQ_INT(cu_send_(&g, LNV_EVENT_POINTER_MOVE, 10.0f, 10.0f), LNV_CURSOR_DEFAULT);
    (void)cu_with_(&g, inner, LNV_CURSOR_WAIT);
    LNV_CHECK(lnv_ui_needs_frame(g.ui, &deadline));
    cu_frame_(&g);
    LNV_CHECK_EQ_INT(g.cursor, LNV_CURSOR_WAIT);
    (void)cu_with_(&g, inner, LNV_CURSOR_DEFAULT); /* then it is that of what is around it */
    (void)cu_with_(&g, outer, LNV_CURSOR_TEXT);
    cu_frame_(&g);
    LNV_CHECK_EQ_INT(g.cursor, LNV_CURSOR_TEXT);
    calls = g.calls;
    cu_frame_(&g);
    lnv_node_invalidate_layout(g.ui, inner);
    cu_frame_(&g);
    LNV_CHECK_EQ_U64(g.calls, calls); /* nobody is told what is so already */
    /* The same while a button is down. */
    LNV_CHECK_EQ_INT(cu_send_(&g, LNV_EVENT_POINTER_DOWN, 10.0f, 10.0f), LNV_CURSOR_TEXT);
    LNV_CHECK_EQ_INT(cu_send_(&g, LNV_EVENT_POINTER_MOVE, 300.0f, 10.0f), LNV_CURSOR_TEXT);
    (void)cu_with_(&g, inner, LNV_CURSOR_MOVE);
    cu_frame_(&g);
    LNV_CHECK_EQ_INT(g.cursor, LNV_CURSOR_MOVE);
    cu_close_(&g);
}

/* ==== What else can be under a pointer that rests ============================================ */

static void test_content_goes_by(void)
{
    CuRig_ g;
    LnvNode view, col;
    LNV_REQUIRE(cu_open_(&g));
    view = cu_node_(&g, g.board, LNV_WIDGET_SCROLL_VIEW, 0.0f, 0.0f, 100.0f, 100.0f);
    LNV_CHECK_OK(lnv_node_set_bool(g.ui, view, LNV_PROP_SMOOTH_SCROLL, false));
    col = cu_node_(&g, view, LNV_WIDGET_COLUMN, 0.0f, 0.0f, 80.0f, 0.0f);
    (void)cu_with_(&g, cu_node_(&g, col, LNV_WIDGET_PANEL, 0.0f, 0.0f, 80.0f, 200.0f), LNV_CURSOR_TEXT);
    (void)cu_with_(&g, cu_node_(&g, col, LNV_WIDGET_PANEL, 0.0f, 0.0f, 80.0f, 200.0f), LNV_CURSOR_MOVE);
    cu_frame_(&g);
    LNV_CHECK_EQ_INT(cu_send_(&g, LNV_EVENT_POINTER_MOVE, 10.0f, 50.0f), LNV_CURSOR_TEXT);
    LNV_CHECK_OK(lnv_scroll_view_scroll_to(g.ui, view, lnv_vec2(0.0f, 180.0f), false));
    cu_frame_(&g);
    LNV_CHECK_EQ_INT(g.cursor, LNV_CURSOR_MOVE);
    /* Not below a pointer that has gone. */
    LNV_CHECK_EQ_INT(cu_send_(&g, LNV_EVENT_WINDOW_POINTER_LEAVE, 0.0f, 0.0f), LNV_CURSOR_DEFAULT);
    LNV_CHECK_OK(lnv_scroll_view_scroll_to(g.ui, view, lnv_vec2(0.0f, 0.0f), false));
    cu_frame_(&g);
    LNV_CHECK_EQ_INT(g.cursor, LNV_CURSOR_DEFAULT);
    cu_close_(&g);
}

/* What is held goes away, or cannot be used any more. */
/* A widget that is a circle of `r` around its middle, and counts how often somebody asks for that. */
typedef struct CuRound_ {
    float r;
} CuRound_;

static uint32_t g_cu_asked;

static bool cu_round_hit_(const LnvWidgetSelf *self, LnvVec2 at)
{
    const LnvRect box = lnv_node_window_bounds(self->ui, self->node);
    const float dx = at.x - box.w * 0.5f, dy = at.y - box.h * 0.5f, r = ((const CuRound_ *)self->state)->r;
    g_cu_asked++;
    return dx * dx + dy * dy <= r * r;
}

static LnvWidgetClassId cu_round_class_(CuRig_ *g)
{
    LnvWidgetCallbacks cb = lnv_widget_callbacks_init();
    LnvWidgetClassDesc d = lnv_widget_class_desc_default();
    LnvWidgetClassId cls = 0u;
    cb.hit_test = cu_round_hit_;
    d.name = "CuRound";
    d.base = "Control";
    d.callbacks = &cb;
    d.state_size = sizeof(CuRound_);
    LNV_CHECK_OK(lnv_ui_register_widget(g->ui, &d, &cls));
    return cls;
}

static void cu_round_to_(CuRig_ *g, LnvNode n, float r)
{
    void *state = NULL;
    LNV_CHECK_OK(lnv_node_widget_state(g->ui, n, lnv_node_widget(g->ui, n), &state));
    if (state != NULL) ((CuRound_ *)state)->r = r;
    lnv_node_invalidate_render(g->ui, n);
}

/* With thousands of nodes it takes a while to find what is under the pointer, so nobody looks for it because something else is
 * animated. */
static void test_nothing_has_moved(void)
{
    CuRig_ g;
    LnvNode round, other;
    int i;
    LNV_REQUIRE(cu_open_(&g));
    round = cu_with_(&g, cu_node_(&g, g.board, cu_round_class_(&g), 0.0f, 0.0f, 100.0f, 100.0f), LNV_CURSOR_MOVE);
    other = cu_node_(&g, g.board, LNV_WIDGET_PANEL, 200.0f, 0.0f, 100.0f, 100.0f);
    cu_round_to_(&g, round, 50.0f);
    cu_frame_(&g);
    LNV_CHECK_EQ_INT(cu_send_(&g, LNV_EVENT_POINTER_MOVE, 50.0f, 20.0f), LNV_CURSOR_MOVE);
    cu_frame_(&g);
    g_cu_asked = 0u;
    for (i = 0; i < 20; ++i) {
        LNV_CHECK_OK(lnv_node_set_float(g.ui, other, LNV_PROP_OPACITY, 0.3f + 0.02f * (float)i));
        lnv_node_invalidate_render(g.ui, other);
        cu_frame_(&g);
    }
    LNV_CHECK_EQ_U64(g_cu_asked, 0u);
    (void)cu_with_(&g, round, LNV_CURSOR_WAIT); /* it is another cursor all the same */
    cu_frame_(&g);
    LNV_CHECK_EQ_INT(g.cursor, LNV_CURSOR_WAIT);
    cu_round_to_(&g, round, 10.0f); /* the pointer is beside it now */
    cu_frame_(&g);
    LNV_CHECK_EQ_INT(g.cursor, LNV_CURSOR_DEFAULT);
    LNV_CHECK(g_cu_asked > 0u);
    cu_close_(&g);
}

/* What changes the shape or the place of a node and needs no layout. */
static void test_moved_without_layout(void)
{
    CuRig_ g;
    LnvNode outer, inner;
    LnvValue v;
    LNV_REQUIRE(cu_open_(&g));
    outer = cu_node_(&g, g.board, LNV_WIDGET_ABSOLUTE, 0.0f, 0.0f, 100.0f, 100.0f);
    inner = cu_with_(&g, cu_node_(&g, outer, LNV_WIDGET_STACK, 0.0f, 0.0f, 200.0f, 50.0f), LNV_CURSOR_MOVE);
    cu_frame_(&g);
    LNV_CHECK_EQ_INT(cu_send_(&g, LNV_EVENT_POINTER_MOVE, 150.0f, 20.0f), LNV_CURSOR_MOVE); /* it sticks out */
    LNV_CHECK_OK(lnv_node_set_bool(g.ui, outer, LNV_PROP_CLIP, true));
    cu_frame_(&g);
    LNV_CHECK_EQ_INT(g.cursor, LNV_CURSOR_DEFAULT);
    LNV_CHECK_OK(lnv_node_clear(g.ui, outer, LNV_PROP_CLIP));
    cu_frame_(&g);
    LNV_CHECK_EQ_INT(g.cursor, LNV_CURSOR_MOVE);
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_TRANSFORM;
    v.u.transform = lnv_mat3_scale(0.5f, 1.0f); /* around its middle: from 50 to 150 */
    LNV_CHECK_EQ_INT(cu_send_(&g, LNV_EVENT_POINTER_MOVE, 140.0f, 20.0f), LNV_CURSOR_MOVE);
    LNV_CHECK_OK(lnv_node_set(g.ui, inner, LNV_PROP_TRANSFORM, &v));
    cu_frame_(&g);
    LNV_CHECK_EQ_INT(g.cursor, LNV_CURSOR_MOVE);
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_POINT; /* around its left edge: from 0 to 100 */
    LNV_CHECK_OK(lnv_node_set(g.ui, inner, LNV_PROP_TRANSFORM_ORIGIN, &v));
    cu_frame_(&g);
    LNV_CHECK_EQ_INT(g.cursor, LNV_CURSOR_DEFAULT);
    LNV_CHECK_OK(lnv_node_clear(g.ui, inner, LNV_PROP_TRANSFORM));
    cu_frame_(&g);
    LNV_CHECK_EQ_INT(g.cursor, LNV_CURSOR_MOVE);
    LNV_CHECK_OK(lnv_node_set_bool(g.ui, inner, LNV_PROP_HIT_TEST_VISIBLE, false));
    cu_frame_(&g);
    LNV_CHECK_EQ_INT(g.cursor, LNV_CURSOR_DEFAULT);
    cu_close_(&g);
}

/* A bar that floats over the content is in the way of it only while it is seen. */
static void test_bar_fades(void)
{
    CuRig_ g;
    LnvNode view;
    int i;
    LNV_REQUIRE(cu_open_(&g));
    view = cu_node_(&g, g.board, LNV_WIDGET_SCROLL_VIEW, 0.0f, 0.0f, 100.0f, 100.0f);
    LNV_CHECK_OK(lnv_node_set_bool(g.ui, view, LNV_PROP_SMOOTH_SCROLL, false));
    LNV_CHECK_OK(lnv_node_set_enum(g.ui, view, LNV_PROP_SCROLL_BAR_STYLE, LNV_PROP_SCROLL_BAR_STYLE_OVERLAY));
    (void)cu_with_(&g, cu_node_(&g, view, LNV_WIDGET_PANEL, 0.0f, 0.0f, 100.0f, 400.0f), LNV_CURSOR_TEXT);
    cu_frame_(&g);
    (void)cu_send_(&g, LNV_EVENT_POINTER_MOVE, 95.0f, 50.0f);
    for (i = 0; i < 400; ++i) cu_frame_(&g);
    LNV_CHECK_EQ_INT(g.cursor, LNV_CURSOR_TEXT);
    LNV_CHECK_OK(lnv_scroll_view_scroll_to(g.ui, view, lnv_vec2(0.0f, 10.0f), false));
    for (i = 0; i < 20; ++i) cu_frame_(&g);
    LNV_CHECK_EQ_INT(g.cursor, LNV_CURSOR_DEFAULT);
    for (i = 0; i < 400; ++i) cu_frame_(&g);
    LNV_CHECK_EQ_INT(g.cursor, LNV_CURSOR_TEXT);
    cu_close_(&g);
}

/* The same point of another window is another place. */
static void test_other_window(void)
{
    CuRig_ g;
    LnvUiViewportMetrics m = lnv_ui_viewport_metrics_default();
    LnvViewportId other = 0u;
    LnvNode panel;
    LnvEvent ev;
    LNV_REQUIRE(cu_open_(&g));
    (void)cu_with_(&g, cu_node_(&g, g.board, LNV_WIDGET_PANEL, 0.0f, 0.0f, 100.0f, 100.0f), LNV_CURSOR_TEXT);
    LNV_CHECK_OK(lnv_node_create(g.ui, LNV_WIDGET_PANEL, &panel));
    (void)cu_with_(&g, panel, LNV_CURSOR_WAIT);
    m.width = 200.0f;
    m.height = 150.0f;
    LNV_REQUIRE(lnv_ui_viewport_create_(g.ui, panel, "Two", lnv_rect(0.0f, 0.0f, 200.0f, 150.0f), &m, &other) == LNV_OK);
    cu_frame_(&g);
    LNV_CHECK_EQ_INT(cu_send_(&g, LNV_EVENT_POINTER_MOVE, 10.0f, 10.0f), LNV_CURSOR_TEXT);
    cu_frame_(&g);
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_POINTER_MOVE;
    ev.timestamp_ns = g.t;
    ev.u.pointer.pointer_id = 1u;
    ev.u.pointer.pointer_type = LNV_POINTER_MOUSE;
    ev.u.pointer.x = ev.u.pointer.y = 10.0f;
    LNV_CHECK_OK(lnv_ui_push_event_viewport(g.ui, other, &ev));
    cu_frame_(&g);
    LNV_CHECK_EQ_INT(g.cursor, LNV_CURSOR_WAIT);
    LNV_CHECK_EQ_INT(cu_send_(&g, LNV_EVENT_POINTER_MOVE, 10.0f, 10.0f), LNV_CURSOR_TEXT);
    LNV_CHECK_OK(lnv_ui_viewport_destroy_(g.ui, other, false));
    cu_close_(&g);
}

static size_t cu_text_len_(const CuRig_ *g, LnvNode n)
{
    size_t len = 0u;
    return lnv_node_get_string(g->ui, n, LNV_PROP_TEXT, &len) != NULL ? len : 0u;
}

/* Selected text that is dragged (RFC-0040 §8.4): the drag says which cursor, wherever the pointer goes; before and after it that of what
 * is there counts, in the same update and without another move. */
static void test_text_is_dragged(void)
{
    static const LnvTextRange all = {0u, UINT32_MAX};
    CuRig_ g;
    LnvNode field, area;
    LnvEvent ev;
    int i;
    LNV_REQUIRE(cu_open_(&g));
    LNV_CHECK_OK(lnv_ui_enable_drag_drop(g.ui, NULL));
    field = cu_node_(&g, g.board, LNV_WIDGET_TEXT_FIELD, 0.0f, 0.0f, 200.0f, 30.0f);
    area = cu_node_(&g, g.board, LNV_WIDGET_TEXT_AREA, 0.0f, 100.0f, 200.0f, 100.0f);
    (void)cu_with_(&g, cu_node_(&g, g.board, LNV_WIDGET_PANEL, 250.0f, 0.0f, 100.0f, 100.0f), LNV_CURSOR_WAIT);
    LNV_CHECK_OK(lnv_node_set_string(g.ui, field, LNV_PROP_TEXT, "aaaaaaaaaaaa"));
    LNV_CHECK_OK(lnv_text_field_set_selection(g.ui, field, all));
    cu_frame_(&g);
    cu_frame_(&g);
    LNV_CHECK_EQ_INT(cu_send_(&g, LNV_EVENT_POINTER_MOVE, 20.0f, 15.0f), LNV_CURSOR_TEXT);
    LNV_CHECK_EQ_INT(cu_send_(&g, LNV_EVENT_POINTER_DOWN, 20.0f, 15.0f), LNV_CURSOR_TEXT);
    LNV_CHECK_EQ_INT(cu_send_(&g, LNV_EVENT_POINTER_MOVE, 21.0f, 15.0f), LNV_CURSOR_TEXT); /* not a drag yet */
    LNV_CHECK_EQ_INT(cu_send_(&g, LNV_EVENT_POINTER_MOVE, 60.0f, 60.0f), LNV_CURSOR_DEFAULT);
    LNV_CHECK_EQ_U64(cu_text_len_(&g, field), 12u);
    LNV_CHECK_EQ_INT(cu_send_(&g, LNV_EVENT_POINTER_MOVE, 300.0f, 50.0f), LNV_CURSOR_DEFAULT); /* not that of the panel */
    LNV_CHECK_EQ_INT(cu_send_(&g, LNV_EVENT_POINTER_MOVE, 60.0f, 120.0f), LNV_CURSOR_DEFAULT);
    for (i = 0; i < 5; ++i) cu_frame_(&g);
    LNV_CHECK_EQ_INT(g.cursor, LNV_CURSOR_DEFAULT);
    LNV_CHECK_EQ_INT(cu_send_(&g, LNV_EVENT_POINTER_UP, 60.0f, 120.0f), LNV_CURSOR_TEXT); /* over the area, which has the text now */
    LNV_CHECK_EQ_U64(cu_text_len_(&g, area), 12u);
    LNV_CHECK_EQ_U64(cu_text_len_(&g, field), 0u);
    /* Out of the area, and Escape over the panel. */
    LNV_CHECK_OK(lnv_text_area_set_selection(g.ui, area, all));
    cu_frame_(&g);
    LNV_CHECK_EQ_INT(cu_send_(&g, LNV_EVENT_POINTER_MOVE, 20.0f, 110.0f), LNV_CURSOR_TEXT);
    LNV_CHECK_EQ_INT(cu_send_(&g, LNV_EVENT_POINTER_DOWN, 20.0f, 110.0f), LNV_CURSOR_TEXT);
    LNV_CHECK_EQ_INT(cu_send_(&g, LNV_EVENT_POINTER_MOVE, 80.0f, 80.0f), LNV_CURSOR_DEFAULT);
    LNV_CHECK_EQ_INT(cu_send_(&g, LNV_EVENT_POINTER_MOVE, 300.0f, 50.0f), LNV_CURSOR_DEFAULT);
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_KEY_DOWN;
    ev.timestamp_ns = g.t;
    ev.u.key.key = LNV_KEY_ESCAPE;
    LNV_CHECK_OK(lnv_ui_push_event(g.ui, &ev));
    cu_frame_(&g);
    LNV_CHECK_EQ_INT(g.cursor, LNV_CURSOR_DEFAULT); /* the rest of this press goes to nobody */
    LNV_CHECK_EQ_INT(cu_send_(&g, LNV_EVENT_POINTER_UP, 300.0f, 50.0f), LNV_CURSOR_WAIT);
    LNV_CHECK_EQ_U64(cu_text_len_(&g, area), 12u);
    LNV_CHECK_EQ_INT(cu_send_(&g, LNV_EVENT_POINTER_MOVE, 60.0f, 15.0f), LNV_CURSOR_TEXT);
    cu_close_(&g);
}

static uint32_t cu_random_(uint32_t *io)
{
    *io ^= *io << 13;
    *io ^= *io >> 17;
    *io ^= *io << 5;
    return *io;
}

/* Whatever changes: after each update it is that of what the pointer would hit now. */
static void test_anything_moves(void)
{
    static const LnvWidgetClassId kinds[] = {LNV_WIDGET_ABSOLUTE, LNV_WIDGET_STACK};
    uint32_t seed;
    for (seed = 1u; seed <= 12u; ++seed) {
        CuRig_ g;
        LnvNode n[12], round, popup = {0u}, away = {0u};
        uint32_t rnd = seed * 2654435761u, i;
        int step, seen = 0;
        LNV_REQUIRE(cu_open_(&g));
        for (i = 0u; i < LNV_ARRAY_COUNT(n); ++i) {
            const LnvNode parent = i == 3u ? n[2] : (i > 3u && cu_random_(&rnd) % 2u == 0u ? n[i % 2u] : g.board); /* 3 is what 2 scrolls */
            const LnvWidgetClassId cls = i == 2u ? LNV_WIDGET_SCROLL_VIEW : kinds[i % 2u];
            n[i] = cu_node_(&g, parent, cls, (float)(cu_random_(&rnd) % 200u), (float)(cu_random_(&rnd) % 150u), 200.0f, i >= 3u ? 260.0f : 160.0f);
        }
        round = cu_node_(&g, g.board, cu_round_class_(&g), 60.0f, 60.0f, 100.0f, 100.0f);
        cu_round_to_(&g, round, 30.0f);
        cu_frame_(&g);
        (void)cu_send_(&g, LNV_EVENT_POINTER_MOVE, 110.0f, 110.0f);
        for (step = 0; step < 400; ++step) {
            const LnvNode at = n[cu_random_(&rnd) % LNV_ARRAY_COUNT(n)];
            const uint32_t what = cu_random_(&rnd) % 22u, k = cu_random_(&rnd) % 2u;
            const float a = (float)(cu_random_(&rnd) % 200u), b = (float)(cu_random_(&rnd) % 200u);
            LnvValue v;
            memset(&v, 0, sizeof(v));
            switch (what) {
            case 0u:
                v.type = LNV_VALUE_TRANSFORM;
                v.u.transform = lnv_mat3_translate(a - 100.0f, b - 100.0f);
                LNV_CHECK_OK(lnv_node_set(g.ui, at, LNV_PROP_TRANSFORM, &v));
                break;
            case 1u: LNV_CHECK_OK(lnv_node_clear(g.ui, at, LNV_PROP_TRANSFORM)); break;
            case 2u: LNV_CHECK_OK(lnv_node_set_bool(g.ui, at, LNV_PROP_CLIP, k != 0u)); break;
            case 3u: LNV_CHECK_OK(lnv_node_set_int(g.ui, at, LNV_PROP_Z_INDEX, (int32_t)(a / 40.0f))); break;
            case 4u: LNV_CHECK_OK(lnv_node_set_bool(g.ui, at, LNV_PROP_HIT_TEST_VISIBLE, k != 0u)); break;
            case 5u: LNV_CHECK_OK(lnv_node_set_enum(g.ui, at, LNV_PROP_VISIBILITY, k != 0u ? LNV_PROP_VISIBILITY_VISIBLE : LNV_PROP_VISIBILITY_HIDDEN)); break;
            case 6u: LNV_CHECK_OK(lnv_node_set_bool(g.ui, at, LNV_PROP_ENABLED, k != 0u)); break;
            case 7u: LNV_CHECK_OK(lnv_node_set_length(g.ui, at, LNV_PROP_WIDTH, lnv_length_dp(a + 10.0f))); break;
            case 8u: LNV_CHECK_OK(lnv_node_set_length(g.ui, at, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(a))); break;
            case 9u: cu_round_to_(&g, round, a * 0.4f); break;
            case 10u: LNV_CHECK_OK(lnv_scroll_view_scroll_to(g.ui, n[2], lnv_vec2(0.0f, b), k != 0u)); break;
            case 11u:
                if (lnv_ui_get_node_(g.ui, popup) == NULL) {
                    LnvPopupDesc d = lnv_popup_desc_default();
                    LNV_CHECK_OK(lnv_node_create(g.ui, LNV_WIDGET_PANEL, &popup));
                    LNV_CHECK_OK(lnv_node_set_length(g.ui, popup, LNV_PROP_WIDTH, lnv_length_dp(120.0f)));
                    LNV_CHECK_OK(lnv_node_set_length(g.ui, popup, LNV_PROP_HEIGHT, lnv_length_dp(120.0f)));
                    d.content = popup;
                    d.anchor = n[0];
                    d.offset = lnv_vec2(a - 100.0f, b - 200.0f);
                    d.flags |= LNV_POPUP_NO_FOCUS;
                    LNV_CHECK_OK(lnv_ui_open_popup(g.ui, &d));
                } else {
                    lnv_ui_close_popup(g.ui, popup);
                    if (k != 0u) cu_frame_(&g);
                    lnv_node_destroy(g.ui, popup);
                    popup.id = 0u;
                }
                break;
            case 12u:
                if (away.id == 0u && lnv_node_eq(lnv_node_parent(g.ui, n[11]), g.board)) {
                    away = n[11];
                    lnv_node_detach(g.ui, away);
                } else if (away.id != 0u) {
                    LNV_CHECK_OK(lnv_node_append(g.ui, g.board, away));
                    away.id = 0u;
                }
                break;
            case 13u: (void)cu_send_(&g, LNV_EVENT_POINTER_MOVE, a, b); break;
            case 14u: LNV_CHECK_OK(lnv_node_set_float(g.ui, at, LNV_PROP_OPACITY, a / 200.0f)); break;
            case 15u: g.t += (int64_t)(a * 1e7f); break; /* the bars go away */
            case 16u:
                v.type = LNV_VALUE_POINT;
                v.u.vec2 = lnv_vec2(a / 200.0f, b / 200.0f);
                LNV_CHECK_OK(lnv_node_set(g.ui, at, LNV_PROP_TRANSFORM_ORIGIN, &v));
                break;
            case 17u:
                v.type = LNV_VALUE_TRANSFORM;
                v.u.transform = lnv_mat3_scale(0.3f + a / 100.0f, 0.3f + b / 100.0f);
                LNV_CHECK_OK(lnv_node_set(g.ui, at, LNV_PROP_TRANSFORM, &v));
                break;
            default: break; /* time goes by */
            }
            cu_frame_(&g);
            if (g.ui->hovered_node.id != 0u) {
                const LnvNode is = lnv_ui_hit_test(g.ui, g.ui->last_pointer_pos);
                seen++;
                LNV_CHECK_EQ_U64(g.ui->cursor_at.id, is.id);
            }
        }
        LNV_CHECK(seen > 200);
        if (away.id != 0u) lnv_node_destroy(g.ui, away);
        if (popup.id != 0u) lnv_node_destroy(g.ui, popup);
        cu_close_(&g);
    }
}

static void test_held_and_gone(void)
{
    CuRig_ g;
    int way;
    for (way = 0; way < 4; ++way) {
        LnvNode pad, below;
        LNV_REQUIRE(cu_open_(&g));
        below = cu_with_(&g, cu_node_(&g, g.board, LNV_WIDGET_PANEL, 0.0f, 0.0f, 100.0f, 100.0f), LNV_CURSOR_PROGRESS);
        pad = cu_node_(&g, g.board, g.pad, 0.0f, 0.0f, 100.0f, 100.0f);
        cu_frame_(&g);
        LNV_CHECK_EQ_INT(cu_send_(&g, LNV_EVENT_POINTER_MOVE, 10.0f, 10.0f), LNV_CURSOR_CROSSHAIR);
        LNV_CHECK_EQ_INT(cu_send_(&g, LNV_EVENT_POINTER_DOWN, 10.0f, 10.0f), LNV_CURSOR_WAIT);
        LNV_CHECK_EQ_INT(cu_send_(&g, LNV_EVENT_POINTER_MOVE, 20.0f, 10.0f), LNV_CURSOR_WAIT);
        if (way == 0) lnv_node_destroy(g.ui, pad);
        if (way == 1) LNV_CHECK_OK(lnv_node_set_enum(g.ui, pad, LNV_PROP_VISIBILITY, LNV_PROP_VISIBILITY_COLLAPSED));
        if (way == 2) cu_push_(&g, LNV_EVENT_WINDOW_FOCUS_LOST, 0.0f, 0.0f);
        if (way == 3) lnv_ui_release_pointer(g.ui, 1u);
        cu_frame_(&g);
        cu_frame_(&g);
        LNV_CHECK_EQ_INT(g.cursor, way == 2 ? LNV_CURSOR_DEFAULT : way == 3 ? LNV_CURSOR_WAIT : LNV_CURSOR_PROGRESS);
        LNV_CHECK_EQ_INT(cu_send_(&g, LNV_EVENT_POINTER_MOVE, 21.0f, 10.0f),
                         way == 2 ? LNV_CURSOR_CROSSHAIR : way == 3 ? LNV_CURSOR_WAIT : LNV_CURSOR_PROGRESS);
        LNV_UNUSED(below);
        cu_close_(&g);
    }
}

/* A scroll bar has the arrow, over the text below it and also while its thumb is dragged past the text. */
static void test_bar_is_dragged(void)
{
    CuRig_ g;
    LnvNode ta;
    LNV_REQUIRE(cu_open_(&g));
    ta = cu_node_(&g, g.board, LNV_WIDGET_TEXT_AREA, 0.0f, 0.0f, 200.0f, 80.0f);
    LNV_CHECK_OK(lnv_node_set_string(g.ui, ta, LNV_PROP_TEXT, "a\nb\nc\nd\ne\nf\ng\nh\ni\nj\nk\nl"));
    LNV_CHECK_OK(lnv_node_set_enum(g.ui, ta, LNV_PROP_SCROLL_BAR_STYLE, LNV_PROP_SCROLL_BAR_STYLE_CLASSIC));
    cu_frame_(&g);
    LNV_CHECK_EQ_INT(cu_send_(&g, LNV_EVENT_POINTER_MOVE, 50.0f, 40.0f), LNV_CURSOR_TEXT);
    LNV_CHECK_EQ_INT(cu_send_(&g, LNV_EVENT_POINTER_MOVE, 196.0f, 10.0f), LNV_CURSOR_DEFAULT);
    LNV_CHECK_EQ_INT(cu_send_(&g, LNV_EVENT_POINTER_DOWN, 196.0f, 10.0f), LNV_CURSOR_DEFAULT);
    LNV_CHECK_EQ_INT(cu_send_(&g, LNV_EVENT_POINTER_MOVE, 196.0f, 30.0f), LNV_CURSOR_DEFAULT);
    LNV_CHECK_EQ_INT(cu_send_(&g, LNV_EVENT_POINTER_MOVE, 50.0f, 40.0f), LNV_CURSOR_DEFAULT);
    LNV_CHECK_EQ_INT(cu_send_(&g, LNV_EVENT_POINTER_UP, 50.0f, 40.0f), LNV_CURSOR_TEXT);
    cu_close_(&g);
}

/* A button that is held is dragged over a splitter: that is not what the user moves. */
static void test_held_past_a_splitter(void)
{
    CuRig_ g;
    LnvNode sv, page[2], button;
    int i;
    LNV_REQUIRE(cu_open_(&g));
    sv = cu_node_(&g, g.board, LNV_WIDGET_SPLIT_VIEW, 0.0f, 0.0f, 204.0f, 100.0f);
    for (i = 0; i < 2; ++i) {
        page[i] = cu_node_(&g, sv, LNV_WIDGET_COLUMN, 0.0f, 0.0f, 0.0f, 0.0f);
        LNV_CHECK_OK(lnv_node_set_length(g.ui, page[i], LNV_PROP_SPLIT_VIEW_SIZE, lnv_length_fill(1.0f)));
    }
    button = cu_node_(&g, page[0], LNV_WIDGET_BUTTON, 0.0f, 0.0f, 50.0f, 40.0f);
    LNV_UNUSED(button);
    cu_frame_(&g);
    LNV_CHECK_EQ_INT(cu_send_(&g, LNV_EVENT_POINTER_MOVE, 102.0f, 20.0f), LNV_CURSOR_RESIZE_EW);
    LNV_CHECK_EQ_INT(cu_send_(&g, LNV_EVENT_POINTER_MOVE, 20.0f, 20.0f), LNV_CURSOR_DEFAULT);
    (void)cu_send_(&g, LNV_EVENT_POINTER_DOWN, 20.0f, 20.0f);
    LNV_CHECK_EQ_INT(cu_send_(&g, LNV_EVENT_POINTER_MOVE, 80.0f, 20.0f), LNV_CURSOR_DEFAULT);
    LNV_CHECK_EQ_INT(cu_send_(&g, LNV_EVENT_POINTER_MOVE, 102.0f, 20.0f), LNV_CURSOR_DEFAULT);
    LNV_CHECK_EQ_INT(cu_send_(&g, LNV_EVENT_POINTER_UP, 102.0f, 20.0f), LNV_CURSOR_RESIZE_EW);
    cu_close_(&g);
}

/* ==== The built-in controls ================================================================== */

typedef struct CuCase_ {
    const char *what;
    LnvWidgetClassId cls;
    float w, h;
    float x, y;                 /* where it is pressed */
    LnvSystemCursor over, held; /* before that, and while it is dragged */
    LnvSystemCursor beside;     /* and over what is beside it */
} CuCase_;

#define CU_ARROW LNV_CURSOR_DEFAULT
#define CU_TEXT LNV_CURSOR_TEXT
#define CU_EW LNV_CURSOR_RESIZE_EW

/* This is what the handoff of T5-UI-15 shows as a table. */
static const CuCase_ cu_cases_[] = {
    {"Button", LNV_WIDGET_BUTTON, 200.0f, 40.0f, 50.0f, 20.0f, CU_ARROW, CU_ARROW, CU_ARROW},
    {"CheckBox", LNV_WIDGET_CHECK_BOX, 200.0f, 40.0f, 10.0f, 20.0f, CU_ARROW, CU_ARROW, CU_ARROW},
    {"RadioButton", LNV_WIDGET_RADIO_BUTTON, 200.0f, 40.0f, 10.0f, 20.0f, CU_ARROW, CU_ARROW, CU_ARROW},
    {"Switch", LNV_WIDGET_SWITCH, 200.0f, 40.0f, 10.0f, 20.0f, CU_ARROW, CU_ARROW, CU_ARROW},
    {"Slider", LNV_WIDGET_SLIDER, 200.0f, 40.0f, 50.0f, 20.0f, CU_ARROW, CU_ARROW, CU_ARROW},
    {"TextField", LNV_WIDGET_TEXT_FIELD, 200.0f, 40.0f, 50.0f, 20.0f, CU_TEXT, CU_TEXT, CU_TEXT},
    {"TextArea", LNV_WIDGET_TEXT_AREA, 200.0f, 100.0f, 50.0f, 20.0f, CU_TEXT, CU_TEXT, CU_TEXT},
    {"SpinBox, the number", LNV_WIDGET_SPIN_BOX, 200.0f, 40.0f, 50.0f, 20.0f, CU_ARROW, CU_ARROW, CU_ARROW},
    {"SpinBox, a button", LNV_WIDGET_SPIN_BOX, 200.0f, 40.0f, 192.0f, 10.0f, CU_ARROW, CU_ARROW, CU_ARROW},
    {"ComboBox", LNV_WIDGET_COMBO_BOX, 200.0f, 40.0f, 50.0f, 20.0f, CU_ARROW, CU_ARROW, CU_ARROW},
    {"RichText, a link", LNV_WIDGET_RICH_TEXT, 200.0f, 40.0f, 5.0f, 10.0f, LNV_CURSOR_POINTER, LNV_CURSOR_POINTER, CU_TEXT},
    {"RichText, the text", LNV_WIDGET_RICH_TEXT, 200.0f, 40.0f, 120.0f, 10.0f, CU_TEXT, CU_TEXT, CU_TEXT},
    {"TableView, an edge", LNV_WIDGET_TABLE_VIEW, 300.0f, 100.0f, 100.0f, 10.0f, CU_EW, CU_EW, CU_EW},
    {"TableView, a header", LNV_WIDGET_TABLE_VIEW, 300.0f, 100.0f, 50.0f, 10.0f, CU_ARROW, CU_ARROW, CU_ARROW},
    {"SplitView, the splitter", LNV_WIDGET_SPLIT_VIEW, 204.0f, 100.0f, 102.0f, 10.0f, CU_EW, CU_EW, CU_EW},
    {"SplitView, a page", LNV_WIDGET_SPLIT_VIEW, 204.0f, 100.0f, 50.0f, 10.0f, CU_ARROW, CU_ARROW, CU_ARROW},
    {"DockSpace, a splitter", LNV_WIDGET_DOCK_SPACE, 204.0f, 100.0f, 102.0f, 60.0f, CU_EW, CU_EW, CU_EW},
    {"DockSpace, a tab", LNV_WIDGET_DOCK_SPACE, 204.0f, 100.0f, 20.0f, 10.0f, CU_ARROW, CU_ARROW, LNV_CURSOR_NOT_ALLOWED},
    {"PropertyGrid, the divider", LNV_WIDGET_PROPERTY_GRID, 300.0f, 100.0f, -1.0f, 40.0f, CU_EW, CU_EW, CU_EW},
    {"PropertyGrid, a row", LNV_WIDGET_PROPERTY_GRID, 300.0f, 100.0f, 10.0f, 40.0f, CU_ARROW, CU_ARROW, CU_ARROW},
    {"ListView", LNV_WIDGET_LIST_VIEW, 200.0f, 100.0f, 50.0f, 20.0f, CU_ARROW, CU_ARROW, CU_ARROW},
    {"TreeView", LNV_WIDGET_TREE_VIEW, 200.0f, 100.0f, 50.0f, 20.0f, CU_ARROW, CU_ARROW, CU_ARROW},
    {"TabView", LNV_WIDGET_TAB_VIEW, 200.0f, 100.0f, 20.0f, 10.0f, CU_ARROW, CU_ARROW, CU_ARROW},
    {"ScrollView", LNV_WIDGET_SCROLL_VIEW, 200.0f, 100.0f, 20.0f, 10.0f, CU_ARROW, CU_ARROW, CU_ARROW},
};

static LnvPropertySource *cu_fill_(CuRig_ *g, LnvNode n, LnvWidgetClassId cls)
{
    uint32_t i;
    LnvPropertySource *src = NULL;
    if (cls == LNV_WIDGET_SPLIT_VIEW) {
        for (i = 0u; i < 2u; ++i) {
            const LnvNode page = cu_node_(g, n, LNV_WIDGET_PANEL, 0.0f, 0.0f, 0.0f, 0.0f);
            LNV_CHECK_OK(lnv_node_set_length(g->ui, page, LNV_PROP_SPLIT_VIEW_SIZE, lnv_length_fill(1.0f)));
        }
    } else if (cls == LNV_WIDGET_TABLE_VIEW) {
        LnvTableColumnDesc cols[2];
        for (i = 0u; i < 2u; ++i) {
            cols[i] = lnv_table_column_desc_default();
            cols[i].column_id = i + 1u;
            cols[i].title_utf8 = i == 0u ? "One" : "Two";
            cols[i].width_dip = 100.0f;
            cols[i].resizable = true;
        }
        LNV_CHECK_OK(lnv_table_view_set_columns(g->ui, n, cols, 2u));
    } else if (cls == LNV_WIDGET_DOCK_SPACE) {
        static const char *const ids[2] = {"a", "b"};
        for (i = 0u; i < 2u; ++i) {
            LnvDockPanelDesc d = lnv_dock_panel_desc_default();
            d.panel_id = ids[i];
            d.title_utf8 = "Panel";
            LNV_CHECK_OK(lnv_node_create(g->ui, LNV_WIDGET_PANEL, &d.content));
            LNV_CHECK_OK(lnv_dock_space_add_panel(g->ui, n, &d, i == 0u ? NULL : ids[0], i == 0u ? LNV_DOCK_DROP_CENTER : LNV_DOCK_DROP_RIGHT, 0.5f));
        }
    } else if (cls == LNV_WIDGET_PROPERTY_GRID) {
        LNV_CHECK_OK(lnv_property_source_from_ui_node(g->ui, g->board, &src));
        LNV_CHECK_OK(lnv_property_grid_set_source(g->ui, n, src));
    } else if (cls == LNV_WIDGET_RICH_TEXT) {
        LnvRichTextSpan spans[2];
        memset(spans, 0, sizeof(spans));
        spans[0].text_utf8 = "link link";
        spans[0].text_len = 9u;
        spans[0].link_id = 7u;
        spans[1].text_utf8 = " and text and text and text";
        spans[1].text_len = 27u;
        LNV_CHECK_OK(lnv_rich_text_set_spans(g->ui, n, spans, 2u));
    } else if (cls == LNV_WIDGET_TAB_VIEW) {
        for (i = 0u; i < 2u; ++i) (void)cu_node_(g, n, LNV_WIDGET_PANEL, 0.0f, 0.0f, 0.0f, 0.0f);
    }
    return src;
}

/* The place of the divider depends on the text: where the cursor says so. */
static float cu_divider_(CuRig_ *g, float y, float w)
{
    float x;
    for (x = 20.0f; x < w - 20.0f; x += 1.0f) {
        if (cu_send_(g, LNV_EVENT_POINTER_MOVE, x, y) == CU_EW) return x + 1.0f;
    }
    lnv_test_failf(__FILE__, __LINE__, "no divider");
    return 0.0f;
}

static void test_built_in(void)
{
    size_t i;
    for (i = 0u; i < sizeof(cu_cases_) / sizeof(cu_cases_[0]); ++i) {
        const CuCase_ *c = &cu_cases_[i];
        LnvSystemCursor over, at, beside, after;
        LnvPropertySource *src;
        CuRig_ g;
        LnvNode n;
        float x = c->x;
        LNV_REQUIRE(cu_open_(&g));
        (void)cu_with_(&g, cu_node_(&g, g.board, LNV_WIDGET_PANEL, 0.0f, 0.0f, CU_W, CU_H), LNV_CURSOR_CROSSHAIR);
        n = cu_node_(&g, g.board, c->cls, 0.0f, 0.0f, c->w, c->h);
        src = cu_fill_(&g, n, c->cls);
        /* Around it, so that the cursor of what is below does not come through what has none of its own. */
        cu_frame_(&g);
        cu_frame_(&g);
        if (x < 0.0f) x = cu_divider_(&g, c->y, c->w);
        over = cu_send_(&g, LNV_EVENT_POINTER_MOVE, x, c->y);
        (void)cu_send_(&g, LNV_EVENT_POINTER_DOWN, x, c->y);
        (void)cu_send_(&g, LNV_EVENT_POINTER_MOVE, x + 4.0f, c->y);
        at = cu_send_(&g, LNV_EVENT_POINTER_MOVE, x + 8.0f, c->y);
        beside = cu_send_(&g, LNV_EVENT_POINTER_MOVE, 450.0f, 350.0f);
        after = cu_send_(&g, LNV_EVENT_POINTER_UP, 450.0f, 350.0f);
        if (over != c->over || at != c->held || beside != c->beside || after != LNV_CURSOR_CROSSHAIR) {
            lnv_test_failf(__FILE__, __LINE__, "%s: over it %u, held %u, held beside it %u, let go there %u", c->what, (unsigned)over,
                           (unsigned)at, (unsigned)beside, (unsigned)after);
        }
        if (src != NULL) {
            LNV_CHECK_OK(lnv_property_grid_set_source(g.ui, n, NULL));
            lnv_property_source_destroy(src);
        }
        cu_close_(&g);
    }
}

/* A menu is closed with Escape, or by choosing something: the pointer has not moved, and is over something else. */
static void test_popup_goes(void)
{
    int how;
    for (how = 0; how < 4; ++how) { /* 3: a modal one, and the pointer is beside it */
        CuRig_ g;
        LnvPopupDesc pd = lnv_popup_desc_default();
        LnvNode menu;
        LNV_REQUIRE(cu_open_(&g));
        (void)cu_with_(&g, cu_node_(&g, g.board, LNV_WIDGET_PANEL, 0.0f, 0.0f, CU_W, CU_H), LNV_CURSOR_TEXT);
        LNV_CHECK_OK(lnv_node_create(g.ui, LNV_WIDGET_PANEL, &menu));
        LNV_CHECK_OK(lnv_node_set_length(g.ui, menu, LNV_PROP_WIDTH, lnv_length_dp(200.0f)));
        LNV_CHECK_OK(lnv_node_set_length(g.ui, menu, LNV_PROP_HEIGHT, lnv_length_dp(100.0f)));
        (void)cu_with_(&g, menu, LNV_CURSOR_POINTER);
        pd.content = menu;
        pd.placement = LNV_POPUP_CENTER;
        if (how == 3) pd.flags |= LNV_POPUP_MODAL;
        cu_frame_(&g);
        LNV_CHECK_EQ_INT(cu_send_(&g, LNV_EVENT_POINTER_MOVE, CU_W / 2.0f, CU_H / 2.0f), LNV_CURSOR_TEXT);
        LNV_CHECK_OK(lnv_ui_open_popup(g.ui, &pd));
        cu_frame_(&g);
        LNV_CHECK_EQ_INT(g.cursor, LNV_CURSOR_POINTER);
        if (how == 1 || how == 2) LNV_CHECK_EQ_INT(cu_send_(&g, LNV_EVENT_POINTER_MOVE, CU_W / 2.0f + 1.0f, CU_H / 2.0f), LNV_CURSOR_POINTER);
        if (how == 3) LNV_CHECK_EQ_INT(cu_send_(&g, LNV_EVENT_POINTER_MOVE, 5.0f, 5.0f), LNV_CURSOR_DEFAULT);
        lnv_ui_close_popup(g.ui, menu);
        if (how == 2) lnv_node_destroy(g.ui, menu);
        cu_frame_(&g);
        LNV_CHECK_EQ_INT(g.cursor, LNV_CURSOR_TEXT);
        LNV_CHECK_EQ_INT(cu_send_(&g, LNV_EVENT_WINDOW_POINTER_LEAVE, 0.0f, 0.0f), LNV_CURSOR_DEFAULT);
        if (how != 2) lnv_node_destroy(g.ui, menu);
        cu_close_(&g);
    }
}

/* A bar comes to a pointer that rests, over a view that has a cursor itself. */
static void test_bar_comes(void)
{
    CuRig_ g;
    LnvNode view;
    int i;
    LNV_REQUIRE(cu_open_(&g));
    view = cu_with_(&g, cu_node_(&g, g.board, LNV_WIDGET_SCROLL_VIEW, 0.0f, 0.0f, 100.0f, 100.0f), LNV_CURSOR_TEXT);
    LNV_CHECK_OK(lnv_node_set_bool(g.ui, view, LNV_PROP_SMOOTH_SCROLL, false));
    LNV_CHECK_OK(lnv_node_set_enum(g.ui, view, LNV_PROP_SCROLL_BAR_STYLE, LNV_PROP_SCROLL_BAR_STYLE_OVERLAY));
    (void)cu_node_(&g, view, LNV_WIDGET_PANEL, 0.0f, 0.0f, 100.0f, 400.0f);
    cu_frame_(&g);
    (void)cu_send_(&g, LNV_EVENT_POINTER_MOVE, 95.0f, 50.0f);
    for (i = 0; i < 20; ++i) cu_frame_(&g);
    LNV_CHECK_EQ_INT(g.cursor, LNV_CURSOR_DEFAULT);
    cu_close_(&g);
}

/* A finger holds something, and the mouse moves elsewhere: the cursor is that of what is under the mouse. */
static void test_finger_holds(void)
{
    CuRig_ g;
    LnvEvent ev;
    LNV_REQUIRE(cu_open_(&g));
    (void)cu_with_(&g, cu_node_(&g, g.board, LNV_WIDGET_PANEL, 0.0f, 0.0f, 100.0f, 100.0f), LNV_CURSOR_MOVE);
    (void)cu_with_(&g, cu_node_(&g, g.board, LNV_WIDGET_PANEL, 200.0f, 0.0f, 100.0f, 100.0f), LNV_CURSOR_TEXT);
    cu_frame_(&g);
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_POINTER_DOWN;
    ev.timestamp_ns = g.t;
    ev.u.pointer.pointer_id = 9u;
    ev.u.pointer.pointer_type = LNV_POINTER_TOUCH;
    ev.u.pointer.button = LNV_BUTTON_LEFT;
    ev.u.pointer.buttons = LNV_BUTTON_MASK(LNV_BUTTON_LEFT);
    ev.u.pointer.clicks = 1u;
    ev.u.pointer.x = ev.u.pointer.y = 50.0f;
    LNV_CHECK_OK(lnv_ui_push_event(g.ui, &ev));
    cu_frame_(&g);
    LNV_CHECK_EQ_INT(cu_send_(&g, LNV_EVENT_POINTER_MOVE, 250.0f, 50.0f), LNV_CURSOR_TEXT);
    LNV_CHECK_EQ_INT(cu_send_(&g, LNV_EVENT_POINTER_MOVE, 350.0f, 50.0f), LNV_CURSOR_DEFAULT);
    ev.type = LNV_EVENT_POINTER_MOVE;
    ev.u.pointer.x = 250.0f;
    LNV_CHECK_OK(lnv_ui_push_event(g.ui, &ev));
    ev.type = LNV_EVENT_POINTER_UP;
    ev.u.pointer.buttons = 0u;
    LNV_CHECK_OK(lnv_ui_push_event(g.ui, &ev));
    cu_frame_(&g);
    LNV_CHECK_EQ_INT(g.cursor, LNV_CURSOR_DEFAULT); /* nothing rests where the finger was */
    cu_close_(&g);
}

static void cu_begins_drag_(LnvUi *ui, LnvUiEvent *e, void *user)
{
    LnvUiDragDesc d = lnv_ui_drag_desc_default();
    LNV_UNUSED(user);
    d.allowed = LNV_DRAG_ACTION_MOVE;
    d.flags = LNV_UI_DRAG_STAY_INSIDE;
    LNV_CHECK_OK(lnv_ui_start_drag(ui, e->current, &d));
}

/* A drag has been cancelled, and the button is still down: the arrow, until the pointer moves. Also when it had not moved yet. */
static void test_drag_is_cancelled(void)
{
    int moved;
    for (moved = 0; moved < 2; ++moved) {
        CuRig_ g;
        LnvNode n;
        LNV_REQUIRE(cu_open_(&g));
        LNV_CHECK_OK(lnv_ui_enable_drag_drop(g.ui, NULL));
        n = cu_with_(&g, cu_node_(&g, g.board, LNV_WIDGET_PANEL, 0.0f, 0.0f, CU_W, CU_H), LNV_CURSOR_TEXT);
        LNV_CHECK_OK(lnv_node_on(g.ui, n, LNV_UI_EVENT_DRAG_PREPARE, 0u, cu_begins_drag_, NULL, NULL));
        cu_frame_(&g);
        LNV_CHECK_EQ_INT(cu_send_(&g, LNV_EVENT_POINTER_DOWN, 100.0f, 100.0f), LNV_CURSOR_TEXT);
        (void)cu_send_(&g, LNV_EVENT_POINTER_MOVE, 120.0f, 100.0f);
        LNV_CHECK(g.ui->drag->has_pointer);
        if (moved != 0) (void)cu_send_(&g, LNV_EVENT_POINTER_MOVE, 130.0f, 100.0f);
        LNV_CHECK_OK(lnv_ui_cancel_drag(g.ui));
        cu_frame_(&g);
        LNV_CHECK_EQ_INT(g.cursor, LNV_CURSOR_DEFAULT);
        (void)cu_send_(&g, LNV_EVENT_POINTER_UP, 130.0f, 100.0f);
        LNV_CHECK_EQ_INT(cu_send_(&g, LNV_EVENT_POINTER_MOVE, 131.0f, 100.0f), LNV_CURSOR_TEXT);
        cu_close_(&g);
    }
}

/* A link is one from the first pixel of its first letter to the last pixel of its last, and nothing beside it is. */
static void test_all_of_a_link(void)
{
    CuRig_ g;
    LnvRichTextSpan spans[5];
    LnvNode text;
    LnvRect box;
    float x, letter;
    uint32_t i;
    LNV_REQUIRE(cu_open_(&g));
    text = cu_node_(&g, g.board, LNV_WIDGET_RICH_TEXT, 0.0f, 0.0f, 0.0f, 0.0f);
    memset(spans, 0, sizeof(spans));
    for (i = 0u; i < LNV_ARRAY_COUNT(spans); ++i) { /* AA AA AA AA AA: the second and the third are links, and the last */
        spans[i].text_utf8 = "AA";
        spans[i].text_len = 2u;
        spans[i].link_id = i == 1u || i == 2u || i == 4u ? i : 0u;
    }
    LNV_CHECK_OK(lnv_rich_text_set_spans(g.ui, text, spans, LNV_ARRAY_COUNT(spans)));
    cu_frame_(&g);
    cu_frame_(&g);
    box = lnv_node_window_bounds(g.ui, text);
    letter = box.w / 10.0f;
    LNV_REQUIRE(letter > 4.0f);
    for (x = 0.5f; x < box.w; x += 1.0f) {
        const float at = x / letter;
        const bool link = (at > 2.0f && at < 6.0f) || at > 8.0f;
        const bool edge = fabsf(x - 2.0f * letter) < 0.6f || fabsf(x - 6.0f * letter) < 0.6f || fabsf(x - 8.0f * letter) < 0.6f || box.w - x < 0.6f;
        const LnvSystemCursor c = cu_send_(&g, LNV_EVENT_POINTER_MOVE, box.x + x, box.y + box.h * 0.5f);
        if (!edge) LNV_CHECK_EQ_INT(c == LNV_CURSOR_POINTER, link);
    }
    cu_close_(&g);
}

/* The pointer rests, and a link or a divider comes to it, or goes. */
static void test_parts_go_by(void)
{
    CuRig_ g;
    LnvRichTextSpan spans[2];
    LnvNode view, col, text, split, page[2];
    LnvRect box;
    uint32_t i;
    LNV_REQUIRE(cu_open_(&g));
    view = cu_node_(&g, g.board, LNV_WIDGET_SCROLL_VIEW, 0.0f, 0.0f, 200.0f, 60.0f);
    LNV_CHECK_OK(lnv_node_set_bool(g.ui, view, LNV_PROP_SMOOTH_SCROLL, false));
    col = cu_node_(&g, view, LNV_WIDGET_COLUMN, 0.0f, 0.0f, 180.0f, 0.0f);
    (void)cu_node_(&g, col, LNV_WIDGET_PANEL, 0.0f, 0.0f, 180.0f, 100.0f);
    text = cu_node_(&g, col, LNV_WIDGET_RICH_TEXT, 0.0f, 0.0f, 0.0f, 0.0f);
    (void)cu_node_(&g, col, LNV_WIDGET_PANEL, 0.0f, 0.0f, 180.0f, 300.0f);
    memset(spans, 0, sizeof(spans));
    spans[0].text_utf8 = "a link";
    spans[0].text_len = 6u;
    spans[0].link_id = 3u;
    spans[1].text_utf8 = " and more";
    spans[1].text_len = 9u;
    LNV_CHECK_OK(lnv_rich_text_set_spans(g.ui, text, spans, 2u));
    cu_frame_(&g);
    cu_frame_(&g);
    box = lnv_node_window_bounds(g.ui, text);
    LNV_CHECK_EQ_INT(cu_send_(&g, LNV_EVENT_POINTER_MOVE, box.x + 10.0f, 20.0f), LNV_CURSOR_DEFAULT);
    LNV_CHECK_OK(lnv_scroll_view_scroll_to(g.ui, view, lnv_vec2(0.0f, 100.0f + box.h * 0.5f - 20.0f), false));
    cu_frame_(&g);
    LNV_CHECK_EQ_INT(g.cursor, LNV_CURSOR_POINTER);
    /* The same place has another text now. */
    spans[0].link_id = 0u;
    LNV_CHECK_OK(lnv_rich_text_set_spans(g.ui, text, spans, 2u));
    cu_frame_(&g);
    LNV_CHECK(g.cursor != LNV_CURSOR_POINTER);
    spans[0].link_id = 3u;
    LNV_CHECK_OK(lnv_rich_text_set_spans(g.ui, text, spans, 2u));
    cu_frame_(&g);
    LNV_CHECK_EQ_INT(g.cursor, LNV_CURSOR_POINTER);
    LNV_CHECK_OK(lnv_node_set_bool(g.ui, text, LNV_PROP_ENABLED, false));
    cu_frame_(&g);
    LNV_CHECK(g.cursor != LNV_CURSOR_POINTER);
    LNV_CHECK_OK(lnv_node_set_bool(g.ui, text, LNV_PROP_ENABLED, true));
    LNV_CHECK_OK(lnv_scroll_view_scroll_to(g.ui, view, lnv_vec2(0.0f, 200.0f), false));
    cu_frame_(&g);
    LNV_CHECK_EQ_INT(g.cursor, LNV_CURSOR_DEFAULT);

    split = cu_node_(&g, g.board, LNV_WIDGET_SPLIT_VIEW, 0.0f, 80.0f, 200.0f, 40.0f);
    for (i = 0u; i < 2u; ++i) page[i] = cu_node_(&g, split, LNV_WIDGET_PANEL, 0.0f, 0.0f, 0.0f, 0.0f);
    LNV_CHECK_OK(lnv_node_set_length(g.ui, page[0], LNV_PROP_SPLIT_VIEW_SIZE, lnv_length_dp(60.0f)));
    LNV_CHECK_OK(lnv_node_set_length(g.ui, page[1], LNV_PROP_SPLIT_VIEW_SIZE, lnv_length_fill(1.0f)));
    cu_frame_(&g);
    LNV_CHECK_EQ_INT(cu_send_(&g, LNV_EVENT_POINTER_MOVE, 121.0f, 100.0f), LNV_CURSOR_DEFAULT);
    LNV_CHECK_OK(lnv_node_set_length(g.ui, page[0], LNV_PROP_SPLIT_VIEW_SIZE, lnv_length_dp(120.0f)));
    cu_frame_(&g);
    LNV_CHECK_EQ_INT(g.cursor, CU_EW);
    LNV_CHECK_OK(lnv_node_set_length(g.ui, page[0], LNV_PROP_SPLIT_VIEW_SIZE, lnv_length_dp(60.0f)));
    cu_frame_(&g);
    LNV_CHECK_EQ_INT(g.cursor, LNV_CURSOR_DEFAULT);
    cu_close_(&g);
}

/* The keyboard on the screen is there, and the caret goes to a line below it: everything moves up under a mouse that rests. That is
 * neither a layout nor another style. */
static void test_keyboard_pushes(void)
{
    CuRig_ g;
    LnvUiSafeInsets in = lnv_ui_safe_insets_default();
    LnvWidgetSelf self;
    LNV_REQUIRE(cu_open_(&g));
    (void)cu_with_(&g, cu_node_(&g, g.board, LNV_WIDGET_PANEL, 0.0f, 0.0f, CU_W, 200.0f), LNV_CURSOR_MOVE);
    (void)cu_with_(&g, cu_node_(&g, g.board, LNV_WIDGET_PANEL, 0.0f, 200.0f, CU_W, 150.0f), LNV_CURSOR_CROSSHAIR);
    memset(&self, 0, sizeof(self));
    self.ui = g.ui;
    self.node = cu_node_(&g, g.board, LNV_WIDGET_PANEL, 0.0f, 150.0f, 200.0f, 240.0f); /* a widget that has text, say */
    LNV_CHECK_OK(lnv_node_set_bool(g.ui, self.node, LNV_PROP_FOCUSABLE, true));
    in.ime.bottom = 200.0f;
    in.ime_visible = true;
    LNV_CHECK_OK(lnv_ui_set_safe_insets(g.ui, &in));
    cu_frame_(&g);
    LNV_CHECK_EQ_INT(cu_send_(&g, LNV_EVENT_POINTER_MOVE, 250.0f, 100.0f), LNV_CURSOR_MOVE);
    LNV_CHECK_OK(lnv_node_focus(g.ui, self.node, LNV_FOCUS_PROGRAM));
    lnv_widget_set_text_input(&self, true, lnv_rect(0.0f, 0.0f, 2.0f, 16.0f));
    cu_frame_(&g);
    cu_frame_(&g);
    LNV_CHECK(g.ui->ime_pan_y == 0.0f && g.cursor == LNV_CURSOR_MOVE);
    lnv_widget_set_text_input(&self, true, lnv_rect(0.0f, 200.0f, 2.0f, 16.0f));
    cu_frame_(&g);
    LNV_CHECK(g.ui->ime_pan_y < -110.0f && g.ui->ime_pan_y > -240.0f);
    LNV_CHECK_EQ_INT(g.cursor, LNV_CURSOR_CROSSHAIR);
    cu_close_(&g);
}

LNV_TEST_SUITE(ui_cursor) = {
    {"ui.cursor.finger_holds", test_finger_holds},
    {"ui.cursor.drag_is_cancelled", test_drag_is_cancelled},
    {"ui.cursor.all_of_a_link", test_all_of_a_link},
    {"ui.cursor.parts_go_by", test_parts_go_by},
    {"ui.cursor.keyboard_pushes", test_keyboard_pushes},
    {"ui.cursor.popup_goes", test_popup_goes},
    {"ui.cursor.bar_comes", test_bar_comes},
    {"ui.cursor.same_move", test_same_move},
    {"ui.cursor.while_held", test_while_held},
    {"ui.cursor.pointer_rests", test_pointer_rests},
    {"ui.cursor.content_goes_by", test_content_goes_by},
    {"ui.cursor.nothing_has_moved", test_nothing_has_moved},
    {"ui.cursor.moved_without_layout", test_moved_without_layout},
    {"ui.cursor.bar_fades", test_bar_fades},
    {"ui.cursor.other_window", test_other_window},
    {"ui.cursor.text_is_dragged", test_text_is_dragged},
    {"ui.cursor.anything_moves", test_anything_moves},
    {"ui.cursor.held_and_gone", test_held_and_gone},
    {"ui.cursor.bar_is_dragged", test_bar_is_dragged},
    {"ui.cursor.held_past_a_splitter", test_held_past_a_splitter},
    {"ui.cursor.built_in", test_built_in},
};
LNV_TEST_SUITE_COUNT(ui_cursor);
